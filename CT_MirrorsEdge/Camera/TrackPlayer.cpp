#include "TrackPlayer.h"
#include "TrackFiles.h"
#include "TimelineWindow.h"
#include "PoseEditor.h"
#include "../Main.h"
#include "../Visuals/HeightFog.h"
#include "../Visuals/VolumetricFog.h"
#include "../Visuals/VisualsFog.h"
#include "../Util/Util.h"
#include "../imgui/imgui.h"
#include "../Util/ImGuiEXT.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

using namespace DirectX;

namespace
{
  const float g_minSegmentDuration = TrackPlayer::KeyReach;
  const size_t MaxUndoSteps = 100;

  // Pitch / yaw / roll in degrees, matching XMQuaternionRotationRollPitchYaw
  // (roll, then pitch, then yaw). The camera looks down -Z, so positive pitch
  // looks up and positive yaw turns left.
  void QuaternionToAngles(XMFLOAT4 const& rotation, float angles[3])
  {
    XMFLOAT4X4 m;
    XMStoreFloat4x4(&m, XMMatrixRotationQuaternion(XMLoadFloat4(&rotation)));

    float sinPitch = -m._32;
    if (sinPitch > 1.f) sinPitch = 1.f;
    if (sinPitch < -1.f) sinPitch = -1.f;

    float pitch = asinf(sinPitch);
    float yaw, roll;
    if (cosf(pitch) > 0.0001f)
    {
      yaw = atan2f(m._31, m._33);
      roll = atan2f(m._12, m._22);
    }
    else
    {
      yaw = atan2f(-m._13, m._11);
      roll = 0;
    }

    angles[0] = XMConvertToDegrees(pitch);
    angles[1] = XMConvertToDegrees(yaw);
    angles[2] = XMConvertToDegrees(roll);
  }

  XMFLOAT4 AnglesToQuaternion(float const angles[3])
  {
    XMFLOAT4 rotation;
    XMStoreFloat4(&rotation, XMQuaternionRotationRollPitchYaw(
      XMConvertToRadians(angles[0]), XMConvertToRadians(angles[1]), XMConvertToRadians(angles[2])));
    return rotation;
  }

  const char* g_interpolationNames[Interpolation_Count] = { "Smooth", "Linear", "Ease in/out (bezier)", "Hold" };

  // Cubic Hermite from p1 to p2. Tangents come from the neighbouring keyframes
  // in units per second (a Catmull-Rom spline that knows the keyframe times),
  // then get limited to 3x the segment's own slope. That limit is what stops
  // two keyframes at the same spot from swinging out and back when a third one
  // is added elsewhere: a segment that doesn't move gets zero tangents.
  XMVECTOR ClampedHermite(XMVECTOR const& p0, XMVECTOR const& p1, XMVECTOR const& p2, XMVECTOR const& p3,
    float t0, float t1, float t2, float t3, float s)
  {
    float duration = t2 - t1;
    float length = XMVectorGetX(XMVector4Length(p2 - p1));
    if (length < 1e-6f || duration <= 0.f)
      return p1;

    XMVECTOR m1 = (p2 - p0) / (t2 - t0);
    XMVECTOR m2 = (p3 - p1) / (t3 - t1);

    float limit = 3.f * length / duration;
    float m1Length = XMVectorGetX(XMVector4Length(m1));
    float m2Length = XMVectorGetX(XMVector4Length(m2));
    if (m1Length > limit) m1 = m1 * (limit / m1Length);
    if (m2Length > limit) m2 = m2 * (limit / m2Length);

    float s2 = s * s;
    float s3 = s2 * s;
    float h00 = 2.f * s3 - 3.f * s2 + 1.f;
    float h10 = s3 - 2.f * s2 + s;
    float h01 = -2.f * s3 + 3.f * s2;
    float h11 = s3 - s2;

    return p1 * h00 + m1 * (h10 * duration) + p2 * h01 + m2 * (h11 * duration);
  }

  // The tangents ClampedHermite gives the two ends of the segment p1 -> p2
  // (units per second): zero when the segment doesn't move
  void AutoTangents(XMVECTOR const& p0, XMVECTOR const& p1, XMVECTOR const& p2, XMVECTOR const& p3,
    float t0, float t1, float t2, float t3, XMVECTOR& m1, XMVECTOR& m2)
  {
    m1 = m2 = XMVectorZero();
    float duration = t2 - t1;
    float length = XMVectorGetX(XMVector4Length(p2 - p1));
    if (length < 1e-6f || duration <= 0.f)
      return;

    m1 = (p2 - p0) / (t2 - t0);
    m2 = (p3 - p1) / (t3 - t1);

    float limit = 3.f * length / duration;
    float m1Length = XMVectorGetX(XMVector4Length(m1));
    float m2Length = XMVectorGetX(XMVector4Length(m2));
    if (m1Length > limit) m1 = m1 * (limit / m1Length);
    if (m2Length > limit) m2 = m2 * (limit / m2Length);
  }

  // A Smooth or Ease in/out segment's place at s (0 - 1, its eased time) when
  // n1 or n2 has handles set by hand: the cubic Bezier from n1 through n1's
  // way-out handle and n2's way-in handle to n2. An end without handles gets
  // its automatic tangent's (a Hermite tangent m is the Bezier handle
  // m * duration / 3), so it joins the automatic curve on that side. Two
  // keyframes at the same place hold still between them, as the automatic
  // curve does (a duplicated keyframe doesn't loop out on its handles).
  XMVECTOR HandledPosition(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
    CatmullRomNode const& n3, float s)
  {
    XMVECTOR p1 = XMLoadFloat3(&n1.Position);
    XMVECTOR p2 = XMLoadFloat3(&n2.Position);
    float duration = n2.TimeStamp - n1.TimeStamp;
    if (duration <= 0.f || XMVectorGetX(XMVector3Length(p2 - p1)) < 1e-6f)
      return p1;
    XMVECTOR m1, m2;
    AutoTangents(XMLoadFloat3(&n0.Position), p1, p2, XMLoadFloat3(&n3.Position), n0.TimeStamp, n1.TimeStamp,
      n2.TimeStamp, n3.TimeStamp, m1, m2);
    XMVECTOR b1 = n1.Handles ? p1 + XMLoadFloat3(&n1.HandleOut) : p1 + m1 * (duration / 3.f);
    XMVECTOR b2 = n2.Handles ? p2 + XMLoadFloat3(&n2.HandleIn) : p2 - m2 * (duration / 3.f);
    float u = 1.f - s;
    return p1 * (u * u * u) + b1 * (3.f * u * u * s) + b2 * (3.f * u * s * s) + p2 * (s * s * s);
  }

  // A Smooth or Ease in/out segment's place at s, as it plays and as its
  // path is drawn: the automatic curve (exactly as before handles existed),
  // or the Bezier through the handles set by hand
  XMVECTOR CurvePosition(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
    CatmullRomNode const& n3, float s)
  {
    if (n1.Handles || n2.Handles)
      return HandledPosition(n0, n1, n2, n3, s);
    return ClampedHermite(XMLoadFloat3(&n0.Position), XMLoadFloat3(&n1.Position), XMLoadFloat3(&n2.Position),
      XMLoadFloat3(&n3.Position), n0.TimeStamp, n1.TimeStamp, n2.TimeStamp, n3.TimeStamp, s);
  }

  // The segment from nodes[i] to the next, with the neighbours the curve uses
  // (the ends stand in for missing ones)
  struct SegmentNodes
  {
    CatmullRomNode const& n0;
    CatmullRomNode const& n1;
    CatmullRomNode const& n2;
    CatmullRomNode const& n3;
  };
  SegmentNodes Segment(std::vector<CatmullRomNode> const& nodes, size_t i)
  {
    CatmullRomNode const& n1 = nodes[i];
    CatmullRomNode const& n2 = nodes[i + 1];
    return { i > 0 ? nodes[i - 1] : n1, n1, n2, i + 2 < nodes.size() ? nodes[i + 2] : n2 };
  }

  // The handles nodes[i]'s automatic curve has on each side (see
  // HandledPosition), for when its handles are first set by hand, so the
  // curve stays as it was until they're moved
  void AutomaticHandles(std::vector<CatmullRomNode> const& nodes, size_t i, XMFLOAT3& in, XMFLOAT3& out)
  {
    in = out = XMFLOAT3(0.f, 0.f, 0.f);
    XMVECTOR m1, m2;
    if (i + 1 < nodes.size())
    {
      SegmentNodes s = Segment(nodes, i);
      AutoTangents(XMLoadFloat3(&s.n0.Position), XMLoadFloat3(&s.n1.Position), XMLoadFloat3(&s.n2.Position),
        XMLoadFloat3(&s.n3.Position), s.n0.TimeStamp, s.n1.TimeStamp, s.n2.TimeStamp, s.n3.TimeStamp, m1, m2);
      XMStoreFloat3(&out, m1 * ((s.n2.TimeStamp - s.n1.TimeStamp) / 3.f));
    }
    if (i > 0 && i < nodes.size())
    {
      SegmentNodes s = Segment(nodes, i - 1);
      AutoTangents(XMLoadFloat3(&s.n0.Position), XMLoadFloat3(&s.n1.Position), XMLoadFloat3(&s.n2.Position),
        XMLoadFloat3(&s.n3.Position), s.n0.TimeStamp, s.n1.TimeStamp, s.n2.TimeStamp, s.n3.TimeStamp, m1, m2);
      XMStoreFloat3(&in, m2 * (-(s.n2.TimeStamp - s.n1.TimeStamp) / 3.f));
    }
  }

  // A keyframe goes in at time between nodes[i] and nodes[i + 1]: the
  // handles set by hand at those two ends are shortened to their part of the
  // segment, in proportion to its time (as splitting a Bezier curve shortens
  // them), so the curve doesn't swing out past the new keyframe
  void ShortenHandlesForInsert(std::vector<CatmullRomNode>& nodes, size_t i, float time)
  {
    if (i + 1 >= nodes.size())
      return;
    float duration = nodes[i + 1].TimeStamp - nodes[i].TimeStamp;
    if (!(duration > 0.f))
      return;
    float before = (time - nodes[i].TimeStamp) / duration;
    before = before < 0.f ? 0.f : (before > 1.f ? 1.f : before);
    if (nodes[i].Handles)
      XMStoreFloat3(&nodes[i].HandleOut, XMLoadFloat3(&nodes[i].HandleOut) * before);
    if (nodes[i + 1].Handles)
      XMStoreFloat3(&nodes[i + 1].HandleIn, XMLoadFloat3(&nodes[i + 1].HandleIn) * (1.f - before));
  }

  bool CurvedInterpolation(int interpolation)
  {
    return interpolation == Interpolation_Smooth || interpolation == Interpolation_EaseInOut;
  }

  // CSS-style cubic-bezier(0.42, 0, 0.58, 1): starts and ends at zero speed
  float BezierEaseInOut(float x)
  {
    const float x1 = 0.42f, x2 = 0.58f;
    float t = x;
    for (int i = 0; i < 8; ++i)
    {
      float u = 1.f - t;
      float bx = 3.f * u * u * t * x1 + 3.f * u * t * t * x2 + t * t * t;
      float dbx = 3.f * u * u * x1 + 6.f * u * t * (x2 - x1) + 3.f * t * t * (1.f - x2);
      if (fabsf(dbx) < 1e-6f) break;
      t -= (bx - x) / dbx;
      if (t < 0.f) t = 0.f;
      if (t > 1.f) t = 1.f;
    }
    float u = 1.f - t;
    return 3.f * u * t * t + t * t * t;
  }

  const float g_daySeconds = 86400.f;

  // How far the clock moves from one keyframe's time of day to the next:
  // forward (through midnight if needed), or backward when asked
  float ClockStep(float from, float to, bool backward)
  {
    float step = fmodf(to - from, g_daySeconds);
    if (step < 0) step += g_daySeconds;
    if (backward && step > 0) step -= g_daySeconds;
    return step;
  }

  float WrapTimeOfDay(float seconds)
  {
    seconds = fmodf(seconds, g_daySeconds);
    return seconds < 0 ? seconds + g_daySeconds : seconds;
  }

  void FormatTimeOfDay(float seconds, char* buffer, size_t size)
  {
    int s = (int)WrapTimeOfDay(seconds);
    sprintf_s(buffer, size, "%02d:%02d", s / 3600, (s / 60) % 60);
  }

  // q and -q are the same rotation. Keep neighbouring nodes in the same
  // hemisphere so the spline doesn't spin the long way around.
  void FixRotationSigns(std::vector<CatmullRomNode>& nodes)
  {
    for (size_t i = 1; i < nodes.size(); ++i)
    {
      XMVECTOR qPrevious = XMLoadFloat4(&nodes[i - 1].Rotation);
      XMVECTOR qCurrent = XMLoadFloat4(&nodes[i].Rotation);
      if (XMVectorGetX(XMQuaternionDot(qPrevious, qCurrent)) < 0)
        XMStoreFloat4(&nodes[i].Rotation, XMVectorNegate(qCurrent));
    }
  }

  bool SameNode(CatmullRomNode const& a, CatmullRomNode const& b)
  {
    return a.Position.x == b.Position.x && a.Position.y == b.Position.y && a.Position.z == b.Position.z &&
      a.Rotation.x == b.Rotation.x && a.Rotation.y == b.Rotation.y && a.Rotation.z == b.Rotation.z &&
      a.Rotation.w == b.Rotation.w && a.FieldOfView == b.FieldOfView && a.TimeStamp == b.TimeStamp &&
      a.Interpolation == b.Interpolation && a.MotionBlur == b.MotionBlur && a.TimeOfDay == b.TimeOfDay &&
      a.TimeOfDayBackward == b.TimeOfDayBackward && a.Orbit == b.Orbit && a.OrbitYaw == b.OrbitYaw &&
      a.OrbitPitch == b.OrbitPitch && a.OrbitDistance == b.OrbitDistance && a.Shake == b.Shake &&
      a.GameSpeed == b.GameSpeed && a.Handles == b.Handles && a.HandlesFree == b.HandlesFree &&
      a.HandleIn.x == b.HandleIn.x && a.HandleIn.y == b.HandleIn.y && a.HandleIn.z == b.HandleIn.z &&
      a.HandleOut.x == b.HandleOut.x && a.HandleOut.y == b.HandleOut.y && a.HandleOut.z == b.HandleOut.z &&
      a.OrbitWay == b.OrbitWay && a.OrbitTurns == b.OrbitTurns && a.OrbitLift == b.OrbitLift &&
      a.OrbitBulge == b.OrbitBulge && a.OrbitFocusSet == b.OrbitFocusSet && a.OrbitFocus.x == b.OrbitFocus.x &&
      a.OrbitFocus.y == b.OrbitFocus.y && a.OrbitFocus.z == b.OrbitFocus.z &&
      a.OrbitView.x == b.OrbitView.x && a.OrbitView.y == b.OrbitView.y && a.OrbitView.z == b.OrbitView.z &&
      a.OrbitView.w == b.OrbitView.w;
  }

  bool SameNodes(std::vector<CatmullRomNode> const& a, std::vector<CatmullRomNode> const& b)
  {
    if (a.size() != b.size())
      return false;
    for (size_t i = 0; i < a.size(); ++i)
      if (!SameNode(a[i], b[i]))
        return false;
    return true;
  }

  // The shake strength at mu between n1 and n2 (as the field of view goes),
  // -1 when either has none
  float InterpolateShake(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
    CatmullRomNode const& n3, float mu)
  {
    if (n1.Shake < 0.f || n2.Shake < 0.f)
      return -1.f;
    if (n1.Interpolation == Interpolation_Hold)
      return n1.Shake;
    if (n1.Interpolation == Interpolation_Linear)
      return n1.Shake + (n2.Shake - n1.Shake) * mu;
    CatmullRomNode const& m0 = (&n0 != &n1 && n0.Shake >= 0.f) ? n0 : n1;
    CatmullRomNode const& m3 = (&n3 != &n2 && n3.Shake >= 0.f) ? n3 : n2;
    float s = (n1.Interpolation == Interpolation_EaseInOut) ? BezierEaseInOut(mu) : mu;
    float shake = XMVectorGetX(ClampedHermite(XMVectorReplicate(m0.Shake), XMVectorReplicate(n1.Shake),
      XMVectorReplicate(n2.Shake), XMVectorReplicate(m3.Shake), m0.TimeStamp, n1.TimeStamp, n2.TimeStamp, m3.TimeStamp, s));
    return shake < 0.f ? 0.f : (shake > 1.f ? 1.f : shake);
  }

  // The game speed at mu between n1 and n2, as the shake goes; -1 when
  // either has none
  float InterpolateGameSpeed(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
    CatmullRomNode const& n3, float mu)
  {
    if (!(n1.GameSpeed > 0.f) || !(n2.GameSpeed > 0.f))
      return -1.f;
    if (n1.Interpolation == Interpolation_Hold)
      return n1.GameSpeed;
    float speed;
    if (n1.Interpolation == Interpolation_Linear)
      speed = n1.GameSpeed + (n2.GameSpeed - n1.GameSpeed) * mu;
    else
    {
      CatmullRomNode const& m0 = (&n0 != &n1 && n0.GameSpeed > 0.f) ? n0 : n1;
      CatmullRomNode const& m3 = (&n3 != &n2 && n3.GameSpeed > 0.f) ? n3 : n2;
      float s = (n1.Interpolation == Interpolation_EaseInOut) ? BezierEaseInOut(mu) : mu;
      speed = XMVectorGetX(ClampedHermite(XMVectorReplicate(m0.GameSpeed), XMVectorReplicate(n1.GameSpeed),
        XMVectorReplicate(n2.GameSpeed), XMVectorReplicate(m3.GameSpeed), m0.TimeStamp, n1.TimeStamp, n2.TimeStamp,
        m3.TimeStamp, s));
    }
    return speed < GameSpeedMin ? GameSpeedMin : (speed > GameSpeedMax ? GameSpeedMax : speed);
  }

  // The keyframes' game speed at a time, the way PlayForward finds it
  // (fallback where they have none)
  float NodesGameSpeedAt(std::vector<CatmullRomNode> const& nodes, double time, float fallback)
  {
    if (nodes.size() < 2)
      return fallback;
    float speed;
    if (time <= 0)
      speed = nodes.front().GameSpeed;
    else if (time >= nodes.back().TimeStamp)
      speed = nodes.back().GameSpeed;
    else
    {
      size_t i = 0;
      while (i + 2 < nodes.size() && time >= nodes[i + 1].TimeStamp)
        ++i;
      CatmullRomNode const& n1 = nodes[i];
      CatmullRomNode const& n2 = nodes[i + 1];
      CatmullRomNode const& n0 = i > 0 ? nodes[i - 1] : n1;
      CatmullRomNode const& n3 = i + 2 < nodes.size() ? nodes[i + 2] : n2;
      speed = InterpolateGameSpeed(n0, n1, n2, n3, (float)((time - n1.TimeStamp) / (n2.TimeStamp - n1.TimeStamp)));
    }
    return speed > 0.f ? speed : fallback;
  }

  bool IsOrbitKeyframe(CatmullRomNode const& node)
  {
    return node.Orbit && node.OrbitDistance > 0.f;
  }

  // How far round (radians of yaw) the track goes from orbit keyframe n1 to
  // n2: the shorter way (OrbitWay 0, as before), or the way n1 says, with its
  // whole turns more
  float OrbitStep(CatmullRomNode const& n1, CatmullRomNode const& n2)
  {
    float step = XMScalarModAngle(n2.OrbitYaw - n1.OrbitYaw);
    if (n1.OrbitWay == 0)
      return step;
    if (n1.OrbitWay > 0 && step < 0.f)
      step += XM_2PI;
    else if (n1.OrbitWay < 0 && step > 0.f)
      step -= XM_2PI;
    int turns = n1.OrbitTurns > 0 ? n1.OrbitTurns : 0;
    return step + (n1.OrbitWay > 0 ? 1.f : -1.f) * XM_2PI * (float)turns;
  }

  // The least distance from the focus an arc's bulge takes it to (a bulge
  // in further than that is held there, not through the focus)
  const float OrbitBulgeLeast = 0.05f;

  // An arc's bulge at s (0 - 1 along it): out by n1's bulge in the middle,
  // none at the keyframes; distance as the arc has it there without it
  float BulgedDistance(CatmullRomNode const& n1, float distance, float s)
  {
    if (n1.OrbitBulge == 0.f)
      return distance;
    distance += n1.OrbitBulge * sinf(XM_PI * s);
    return distance < OrbitBulgeLeast ? OrbitBulgeLeast : distance;
  }

  // Where round the focus at mu between two orbit keyframes n1 and n2,
  // interpolated as the segment is (Hold, Linear, or smooth / eased with its
  // neighbours when they're orbit keyframes too, else as at the track's
  // ends). The yaw goes from each keyframe to the next the way it has (see
  // OrbitStep), the pitch rises by its lift in the middle and the distance by
  // its bulge, and the own view (OrbitView) turns from n1's to n2's. The point
  // it goes round goes from n1's to n2's the same way (OrbitFocus; set when
  // both have one, as their copies made by LiveSegment all do).
  // out.Orbit is false when n1 and n2 aren't both orbit keyframes.
  void InterpolateOrbit(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
    CatmullRomNode const& n3, float mu, CatmullRomNode& out)
  {
    out.Orbit = IsOrbitKeyframe(n1) && IsOrbitKeyframe(n2);
    if (!out.Orbit)
      return;
    out.OrbitFocusSet = n1.OrbitFocusSet && n2.OrbitFocusSet;
    auto pivot = [&](float t)
    {
      XMStoreFloat3(&out.OrbitFocus, XMVectorLerp(XMLoadFloat3(&n1.OrbitFocus), XMLoadFloat3(&n2.OrbitFocus), t));
    };
    // The own view: none when neither has one (exactly, as before views existed)
    auto view = [&](float t)
    {
      if (IsPlainOrbitView(n1.OrbitView) && IsPlainOrbitView(n2.OrbitView))
        out.OrbitView = XMFLOAT4(0.f, 0.f, 0.f, 1.f);
      else
        XMStoreFloat4(&out.OrbitView, XMQuaternionNormalize(XMQuaternionSlerp(XMLoadFloat4(&n1.OrbitView),
          XMLoadFloat4(&n2.OrbitView), t)));
    };
    bool has0 = &n0 != &n1 && IsOrbitKeyframe(n0);
    bool has3 = &n3 != &n2 && IsOrbitKeyframe(n3);
    CatmullRomNode const& m0 = has0 ? n0 : n1;
    CatmullRomNode const& m3 = has3 ? n3 : n2;
    float y1 = n1.OrbitYaw;
    float y2 = y1 + OrbitStep(n1, n2);
    float y0 = has0 ? y1 - OrbitStep(n0, n1) : y1;
    float y3 = has3 ? y2 + OrbitStep(n2, n3) : y2;

    if (n1.Interpolation == Interpolation_Hold)
    {
      out.OrbitYaw = n1.OrbitYaw;
      out.OrbitPitch = n1.OrbitPitch;
      out.OrbitDistance = n1.OrbitDistance;
      out.OrbitView = n1.OrbitView;
      pivot(0.f);
      return;
    }
    if (n1.Interpolation == Interpolation_Linear)
    {
      pivot(mu);
      out.OrbitYaw = y1 + (y2 - y1) * mu;
      out.OrbitPitch = n1.OrbitPitch + (n2.OrbitPitch - n1.OrbitPitch) * mu;
      if (n1.OrbitLift != 0.f)
        out.OrbitPitch += n1.OrbitLift * sinf(XM_PI * mu);
      out.OrbitDistance = BulgedDistance(n1, n1.OrbitDistance + (n2.OrbitDistance - n1.OrbitDistance) * mu, mu);
      view(mu);
      return;
    }
    float s = (n1.Interpolation == Interpolation_EaseInOut) ? BezierEaseInOut(mu) : mu;
    pivot(s);
    float t0 = m0.TimeStamp, t1 = n1.TimeStamp, t2 = n2.TimeStamp, t3 = m3.TimeStamp;
    auto hermite = [&](float a, float b, float c, float d)
    {
      return XMVectorGetX(ClampedHermite(XMVectorReplicate(a), XMVectorReplicate(b), XMVectorReplicate(c),
        XMVectorReplicate(d), t0, t1, t2, t3, s));
    };
    out.OrbitYaw = hermite(y0, y1, y2, y3);
    out.OrbitPitch = hermite(m0.OrbitPitch, n1.OrbitPitch, n2.OrbitPitch, m3.OrbitPitch);
    if (n1.OrbitLift != 0.f)
      out.OrbitPitch += n1.OrbitLift * sinf(XM_PI * s);
    out.OrbitDistance = BulgedDistance(n1, hermite(m0.OrbitDistance, n1.OrbitDistance, n2.OrbitDistance,
      m3.OrbitDistance), s);
    view(s);
  }

  // The camera at direction from the focus (OrbitDirection), looking at it, level
  XMVECTOR LookAtFocus(XMVECTOR direction)
  {
    // Rows right, up and back: the camera looks down -back, at the focus
    XMVECTOR back = XMVector3Normalize(direction);
    XMVECTOR right = XMVector3Cross(XMVectorSet(0.f, 1.f, 0.f, 0.f), back);
    if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-8f)
      right = XMVectorSet(1.f, 0.f, 0.f, 0.f);   // straight above or below
    right = XMVector3Normalize(right);
    XMVECTOR up = XMVector3Cross(back, right);
    XMMATRIX rows(right, up, back, XMVectorSet(0.f, 0.f, 0.f, 1.f));
    return XMQuaternionNormalize(XMQuaternionRotationMatrix(rows));
  }

  // An orbit keyframe's view at direction from the focus: its own view
  // (OrbitView) on top of looking at the focus
  XMVECTOR OrbitViewAt(CatmullRomNode const& node, XMVECTOR direction)
  {
    XMVECTOR look = LookAtFocus(direction);
    if (IsPlainOrbitView(node.OrbitView))
      return look;
    return XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&node.OrbitView), look));
  }

  // An orbit keyframe that can be placed: round its own point
  // (CatmullRomNode::OrbitFocus), or, without one, round the focus where it is
  // (liveFocus; null: none, then it can't)
  bool Placeable(CatmullRomNode const& node, XMFLOAT3 const* liveFocus)
  {
    return IsOrbitKeyframe(node) && (node.OrbitFocusSet || liveFocus);
  }

  // A placeable orbit keyframe (a copy, or one being moved) in terms of the
  // point it goes round: one without its own gets the focus where it is now,
  // its yaw taken from the heading the circle turns with (liveBaseYaw) to the
  // world's, as one with its own has it
  void NormalizeOrbit(CatmullRomNode& node, XMFLOAT3 const* liveFocus, float liveBaseYaw)
  {
    if (node.OrbitFocusSet || !liveFocus)
      return;
    node.OrbitFocus = *liveFocus;
    node.OrbitYaw = XMScalarModAngle(node.OrbitYaw + liveBaseYaw);
    node.OrbitFocusSet = true;
  }

  // Where a normalized orbit keyframe (or what InterpolateOrbit gives between
  // two) is: round its point
  XMVECTOR OrbitPlaceOf(CatmullRomNode const& node)
  {
    return XMLoadFloat3(&node.OrbitFocus) + OrbitDirection(node.OrbitYaw, node.OrbitPitch) * node.OrbitDistance;
  }

  // A normalized orbit keyframe where it is: round its point, at its place
  // round it, with its own view there (as CameraManager places the camera
  // between orbit keyframes)
  void PlaceRoundFocus(CatmullRomNode& node)
  {
    XMVECTOR direction = OrbitDirection(node.OrbitYaw, node.OrbitPitch);
    XMStoreFloat3(&node.Position, XMLoadFloat3(&node.OrbitFocus) + direction * node.OrbitDistance);
    XMStoreFloat4(&node.Rotation, OrbitViewAt(node, direction));
  }

  // A keyframe that isn't an orbit keyframe (or can't be placed), next to one:
  // where it is round the point the move goes round (its own place exactly,
  // as yaw from the world's heading, pitch and distance), so the move
  // between them goes round it too. Its rotation stays its own.
  void MakePolar(CatmullRomNode& node, XMFLOAT3 const& pivot)
  {
    XMFLOAT3 offset;
    XMStoreFloat3(&offset, XMLoadFloat3(&node.Position) - XMLoadFloat3(&pivot));
    float distance = sqrtf(offset.x * offset.x + offset.y * offset.y + offset.z * offset.z);
    node.Orbit = true;
    node.OrbitFocus = pivot;
    node.OrbitFocusSet = true;
    node.OrbitYaw = offset.x * offset.x + offset.z * offset.z > 1e-8f ? XMScalarModAngle(atan2f(offset.x, offset.z)) : 0.f;
    float sine = distance > 1e-4f ? offset.y / distance : 0.f;
    node.OrbitPitch = asinf(sine < -1.f ? -1.f : (sine > 1.f ? 1.f : sine));
    node.OrbitDistance = distance > 1e-4f ? distance : 1e-4f;
  }

  // A segment's keyframes (p0 - p3, as Segment has them) as they play: the
  // placeable orbit keyframes round their points (NormalizeOrbit,
  // PlaceRoundFocus), in copies in live (an end standing in for a missing
  // neighbour stays the same keyframe), their rotations kept in one
  // hemisphere as FixRotationSigns keeps the keyframes'. When an end is one,
  // the move goes round its point (the first end's, else the second's), so
  // the others are taken as where they are round that (MakePolar). False, and
  // the pointers left alone, when none of them can be placed.
  bool LiveSegment(CatmullRomNode const*& p0, CatmullRomNode const*& p1, CatmullRomNode const*& p2,
    CatmullRomNode const*& p3, CatmullRomNode (&live)[4], XMFLOAT3 const* liveFocus, float liveBaseYaw)
  {
    if (!Placeable(*p0, liveFocus) && !Placeable(*p1, liveFocus) && !Placeable(*p2, liveFocus) && !Placeable(*p3, liveFocus))
      return false;
    bool same0 = p0 == p1, same3 = p3 == p2;
    bool round1 = Placeable(*p1, liveFocus), round2 = Placeable(*p2, liveFocus);
    live[0] = *p0;
    live[1] = *p1;
    live[2] = *p2;
    live[3] = *p3;
    bool placed[4];
    for (int k = 0; k < 4; ++k)
    {
      placed[k] = Placeable(live[k], liveFocus);
      if (placed[k])
      {
        NormalizeOrbit(live[k], liveFocus, liveBaseYaw);
        PlaceRoundFocus(live[k]);
      }
    }
    if (round1 || round2)
    {
      XMFLOAT3 pivot = round1 ? live[1].OrbitFocus : live[2].OrbitFocus;
      for (int k = 0; k < 4; ++k)
        if (!placed[k])
          MakePolar(live[k], pivot);
    }
    for (int k = 1; k < 4; ++k)
    {
      XMVECTOR q = XMLoadFloat4(&live[k].Rotation);
      if (XMVectorGetX(XMQuaternionDot(XMLoadFloat4(&live[k - 1].Rotation), q)) < 0.f)
        XMStoreFloat4(&live[k].Rotation, XMVectorNegate(q));
    }
    p1 = &live[1];
    p2 = &live[2];
    p0 = same0 ? &live[1] : &live[0];
    p3 = same3 ? &live[2] : &live[3];
    return true;
  }

  // Same position, rotation and FOV (within a centimetre / a few hundredths
  // of a degree), so the camera holds still between the two
  bool IsSameView(CatmullRomNode const& a, CatmullRomNode const& b)
  {
    float distance = XMVectorGetX(XMVector3Length(XMLoadFloat3(&a.Position) - XMLoadFloat3(&b.Position)));
    float dot = fabsf(XMVectorGetX(XMQuaternionDot(XMLoadFloat4(&a.Rotation), XMLoadFloat4(&b.Rotation))));
    return distance < 0.01f && dot > 0.9999999f && fabsf(a.FieldOfView - b.FieldOfView) < 0.01f;
  }
}

TrackPlayer::TrackPlayer() :
  m_IsPlaying(false),
  m_LockRotation(true),
  m_LockFieldOfView(true),
  m_ManualPlay(false),
  m_PlaybackSpeed(1.0f),
  m_DefaultDuration(3.0f),
  m_DefaultInterpolation(Interpolation_Smooth),
  m_CurrentNode(0),
  m_CurrentTime(0),
  m_SelectedTrack(0),
  m_RunningId(2)
{
  m_Tracks.emplace_back("Track #1");
  UpdateNameList();
  m_AutosaveCheckAt = GetTickCount64() + AutosaveEveryMs;
}

TrackPlayer::~TrackPlayer()
{

}

CatmullRomNode TrackPlayer::NodeFromCamera(Camera const& camera)
{
  CatmullRomNode node;
  node.FieldOfView = camera.FieldOfView;
  node.Rotation = camera.Rotation;
  node.Position = camera.Position;
  node.TimeStamp = 0;
  node.Interpolation = m_DefaultInterpolation;
  node.MotionBlur = !(camera.MotionBlur > 0.f) ? 0.f : (camera.MotionBlur > 10.f ? 10.f : camera.MotionBlur);
  node.TimeOfDay = camera.TimeOfDay;
  node.Orbit = camera.Orbiting && camera.OrbitDistance > 0.f;
  // (round the focus where it was: see CatmullRomNode::OrbitFocus)
  node.OrbitFocusSet = node.Orbit;
  node.OrbitFocus = camera.OrbitFocus;
  node.OrbitYaw = camera.OrbitYaw;
  node.OrbitPitch = camera.OrbitPitch;
  node.OrbitDistance = node.Orbit ? camera.OrbitDistance : 0.f;
  node.Shake = camera.ShakeStrength < 0.f ? 0.f : (camera.ShakeStrength > 1.f ? 1.f : camera.ShakeStrength);
  node.GameSpeed = !(camera.GameSpeed > GameSpeedMin) ? GameSpeedMin :
    (camera.GameSpeed > GameSpeedMax ? GameSpeedMax : camera.GameSpeed);
  return node;
}

CatmullRomNode TrackPlayer::NodeSetFromCamera(CatmullRomNode const& node, Camera const& camera)
{
  CatmullRomNode now = NodeFromCamera(camera);
  now.TimeStamp = node.TimeStamp;
  now.Interpolation = node.Interpolation;
  now.TimeOfDayBackward = node.TimeOfDayBackward;
  if (now.TimeOfDay < 0)
    now.TimeOfDay = node.TimeOfDay;
  now.Handles = node.Handles;
  now.HandlesFree = node.HandlesFree;
  now.HandleIn = node.HandleIn;
  now.HandleOut = node.HandleOut;
  now.OrbitWay = node.OrbitWay;
  now.OrbitTurns = node.OrbitTurns;
  now.OrbitLift = node.OrbitLift;
  now.OrbitBulge = node.OrbitBulge;
  return now;
}

void TrackPlayer::CreateNode(Camera const& camera)
{
  if (m_IsPlaying) return;

  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  PushUndo();

  CatmullRomNode newNode = NodeFromCamera(camera);

  if (!nodes.empty())
  {
    CatmullRomNode const& lastNode = nodes.back();
    newNode.TimeStamp = lastNode.TimeStamp + m_DefaultDuration;

    // q and -q are the same rotation. Keep neighbouring nodes in the same
    // hemisphere so the spline doesn't spin the long way around.
    XMVECTOR qLast = XMLoadFloat4(&lastNode.Rotation);
    XMVECTOR qNew = XMLoadFloat4(&newNode.Rotation);
    if (XMVectorGetX(XMQuaternionDot(qLast, qNew)) < 0)
      XMStoreFloat4(&newNode.Rotation, XMVectorNegate(qNew));
  }

  nodes.push_back(newNode);
  SyncShadow();
  util::log::Write("Node created, total nodes: %d%s", (int)nodes.size(),
    newNode.Orbit ? " (made orbiting: to and from other orbit keyframes the track goes round the point it was made round)" : "");
  if (nodes.size() >= 2 && IsSameView(nodes[nodes.size() - 2], newNode))
    util::log::Warning("Keyframe %d is the same view as the one before it, the camera holds still between them", (int)nodes.size());
}

void TrackPlayer::DeleteNode()
{
  if (m_IsPlaying) return;

  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() == 0) return;

  PushUndo();
  nodes.pop_back();
  SyncShadow();
  util::log::Write("Deleted node, remaining nodes %d", (int)nodes.size());
}

void TrackPlayer::PushUndo()
{
  m_Undo.push_back({ m_SelectedTrack, m_Tracks[m_SelectedTrack].Nodes, m_NextSerial++ });
  if (m_Undo.size() > MaxUndoSteps)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
}

void TrackPlayer::SyncShadow()
{
  m_Shadow = m_Tracks[m_SelectedTrack].Nodes;
  m_ShadowTrack = m_SelectedTrack;
  m_Changing = false;
}

void TrackPlayer::NoteChanges()
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  // Another track picked: nothing changed
  if (m_ShadowTrack != m_SelectedTrack)
  {
    SyncShadow();
    return;
  }
  if (!SameNodes(nodes, m_Shadow))
  {
    if (!m_Changing)
    {
      m_Undo.push_back({ m_SelectedTrack, m_Shadow, m_NextSerial++ });   // as it was before the change
      if (m_Undo.size() > MaxUndoSteps)
        m_Undo.erase(m_Undo.begin());
      m_Redo.clear();
      m_Changing = true;
    }
    m_Shadow = nodes;
  }
  if (!ImGui::IsAnyItemActive())
    m_Changing = false;
}

bool TrackPlayer::Undo()
{
  if (m_IsPlaying || m_Undo.empty())
    return false;
  UndoStep step = std::move(m_Undo.back());
  m_Undo.pop_back();
  if (step.IsCuts)
  {
    UndoStep back{ -1, {}, step.Serial, true, m_CutsNow };
    m_Redo.push_back(std::move(back));
    m_CutsNow = std::move(step.Cuts);
    util::log::Write("Camera cuts: undone (%d cuts)", (int)m_CutsNow.Cuts.size());
    return true;
  }
  if (step.IsLooks)
  {
    m_Redo.push_back(LooksStep(step.Serial, m_LooksNow));
    m_LooksNow = std::move(step.Looks);
    util::log::Write("Looks: undone (%d sections)", (int)m_LooksNow.Sections.size());
    return true;
  }
  if (step.IsLights)
  {
    m_Redo.push_back(LightsStep(step.Serial, m_LightsNow));
    m_LightsNow = std::move(step.Lights);
    util::log::Write("Timeline lights: undone (%d lights)", (int)m_LightsNow.Lights.size());
    return true;
  }
  if (step.Track < 0 || step.Track >= (int)m_Tracks.size())
    return false;
  m_Redo.push_back({ step.Track, m_Tracks[step.Track].Nodes, step.Serial });
  m_Tracks[step.Track].Nodes = std::move(step.Nodes);
  m_SelectedTrack = step.Track;
  SyncShadow();
  EndPathDrag();   // a drag on the path going on carries on from these, as a step of its own
  util::log::Write("Track: undone (%s, %d keyframes)", m_Tracks[step.Track].Name.c_str(), (int)m_Tracks[step.Track].Nodes.size());
  return true;
}

bool TrackPlayer::Redo()
{
  if (m_IsPlaying || m_Redo.empty())
    return false;
  UndoStep step = std::move(m_Redo.back());
  m_Redo.pop_back();
  if (step.IsCuts)
  {
    UndoStep back{ -1, {}, step.Serial, true, m_CutsNow };
    m_Undo.push_back(std::move(back));
    m_CutsNow = std::move(step.Cuts);
    util::log::Write("Camera cuts: redone (%d cuts)", (int)m_CutsNow.Cuts.size());
    return true;
  }
  if (step.IsLooks)
  {
    m_Undo.push_back(LooksStep(step.Serial, m_LooksNow));
    m_LooksNow = std::move(step.Looks);
    util::log::Write("Looks: redone (%d sections)", (int)m_LooksNow.Sections.size());
    return true;
  }
  if (step.IsLights)
  {
    m_Undo.push_back(LightsStep(step.Serial, m_LightsNow));
    m_LightsNow = std::move(step.Lights);
    util::log::Write("Timeline lights: redone (%d lights)", (int)m_LightsNow.Lights.size());
    return true;
  }
  if (step.Track < 0 || step.Track >= (int)m_Tracks.size())
    return false;
  m_Undo.push_back({ step.Track, m_Tracks[step.Track].Nodes, step.Serial });
  m_Tracks[step.Track].Nodes = std::move(step.Nodes);
  m_SelectedTrack = step.Track;
  SyncShadow();
  EndPathDrag();
  util::log::Write("Track: redone (%s, %d keyframes)", m_Tracks[step.Track].Name.c_str(), (int)m_Tracks[step.Track].Nodes.size());
  return true;
}

void TrackPlayer::PlaySequence()
{
  if (m_IsPlaying)
  {
    Stop();
    return;
  }
  size_t pos = 0;
  while (pos < m_Sequence.size() && (m_Sequence[pos] < 0 || m_Sequence[pos] >= (int)m_Tracks.size() ||
      m_Tracks[m_Sequence[pos]].Nodes.size() < 2))
    ++pos;
  if (pos >= m_Sequence.size())
  {
    util::log::Warning("The shot sequence has no track with 2 keyframes or more");
    return;
  }
  m_SequencePos = pos;
  m_SelectedTrack = m_Sequence[pos];
  m_SequencePlaying = true;
  m_CutsPlaying = false;
  m_SequenceOffset = 0.0;
  m_Cut = false;
  m_IsPlaying = true;
  m_IsPaused = false;
  m_CurrentTime = 0;
  m_CurrentNode = 0;
  util::log::Write("Playing the shot sequence (%d shots), shot %d: %s", (int)m_Sequence.size(), (int)pos + 1,
    m_Tracks[m_SelectedTrack].Name.c_str());
}

bool TrackPlayer::NextShot(double endTime)
{
  double over = m_CurrentTime - endTime;
  for (size_t pos = m_SequencePos + 1; pos < m_Sequence.size(); ++pos)
  {
    int track = m_Sequence[pos];
    if (track < 0 || track >= (int)m_Tracks.size() || m_Tracks[track].Nodes.size() < 2)
      continue;
    m_SequenceOffset += endTime;
    m_SequencePos = pos;
    m_SelectedTrack = track;
    m_CurrentTime = over > 0.0 ? over : 0.0;
    m_CurrentNode = 0;
    m_Cut = true;
    util::log::Write("Shot sequence: cut to shot %d, %s", (int)pos + 1, m_Tracks[track].Name.c_str());
    return true;
  }
  m_SequencePlaying = false;
  return false;
}

bool TrackPlayer::TakeCut()
{
  bool cut = m_Cut;
  m_Cut = false;
  return cut;
}

void TrackPlayer::Toggle()
{
  if (m_IsPlaying)
  {
    Stop();
    return;
  }
  if (m_SequenceOnKey && !m_Sequence.empty())
  {
    PlaySequence();
    return;
  }
  // The Timeline's camera cuts, when its row is on with cuts (from 0 s, as a track plays from its start)
  if (m_CutsNow.Row && m_CutsNow.On && !m_CutsNow.Cuts.empty())
  {
    std::string why;
    if (!PlayCuts(0.0, why))
      util::log::Warning("Can't play the camera cuts: %s", why.c_str());
    return;
  }

  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() <= 1)
  {
    util::log::Warning("Can't play a camera track with less than 2 nodes");
    return;
  }

  m_IsPlaying = true;
  m_IsPaused = false;
  m_SequencePlaying = false;
  m_CutsPlaying = false;
  m_CurrentTime = 0;
  m_CurrentNode = 0;
  util::log::Write("Playing %s, %.2f seconds", m_Tracks[m_SelectedTrack].Name.c_str(), nodes.back().TimeStamp / m_PlaybackSpeed);
}

void TrackPlayer::Stop()
{
  if (!m_IsPlaying) return;

  m_IsPlaying = false;
  m_IsPaused = false;
  m_SequencePlaying = false;
  m_CutsPlaying = false;
  util::log::Write("Track stopped");
}

void TrackPlayer::TogglePause()
{
  if (!m_IsPlaying) return;

  m_IsPaused = !m_IsPaused;
  util::log::Write("Track %s at %.2f s", m_IsPaused ? "paused" : "resumed", m_CurrentTime);
}

void TrackPlayer::Seek(double time)
{
  // The cuts playing: their clock (the camera of the cut there is taken at the next PlayForward)
  if (m_IsPlaying && m_CutsPlaying)
  {
    m_CutsTime = !(time > 0.0) ? 0.0 : time > (double)m_CutsNow.End ? (double)m_CutsNow.End : time;
    m_Sought = true;
    m_SoughtTime = m_CutsTime;
    m_SoughtCuts = true;
    m_SoughtSequence = false;
    return;
  }
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() < 2)
    return;
  double endTime = nodes.back().TimeStamp;
  m_CurrentTime = time < 0 ? 0 : time > endTime ? endTime : time;
  if (!m_IsPlaying)
  {
    // PlayForward finds the segment from the time, from either side
    m_IsPlaying = true;
    m_IsPaused = true;
    m_SequencePlaying = false;
    m_CutsPlaying = false;
    m_CurrentNode = 0;
    util::log::Write("Playing %s from %.2f s, paused", m_Tracks[m_SelectedTrack].Name.c_str(), m_CurrentTime);
  }
  m_Sought = true;
  m_SoughtTime = m_CurrentTime + (m_SequencePlaying ? m_SequenceOffset : 0.0);
  m_SoughtTrack = m_SelectedTrack;
  m_SoughtLocal = m_CurrentTime;
  m_SoughtSequence = m_SequencePlaying;
  m_SoughtSequencePos = m_SequencePos;
  m_SoughtCuts = false;
}

bool TrackPlayer::TakeSeek(double& time, double& gameTime, float sliderSpeed)
{
  if (!m_Sought)
    return false;
  m_Sought = false;
  time = m_SoughtTime;
  if (m_SoughtCuts)
  {
    gameTime = CutsGameTimeAt(m_SoughtTime, sliderSpeed);
    return true;
  }
  // A sequence's earlier shots (the ones it plays: 2 keyframes or more), then this one
  gameTime = 0.0;
  if (m_SoughtSequence)
    for (size_t pos = 0; pos < m_SoughtSequencePos && pos < m_Sequence.size(); ++pos)
    {
      int track = m_Sequence[pos];
      if (track >= 0 && track < (int)m_Tracks.size() && m_Tracks[track].Nodes.size() >= 2)
        gameTime += GameTimeAt(track, m_Tracks[track].Nodes.back().TimeStamp, sliderSpeed);
    }
  gameTime += GameTimeAt(m_SoughtTrack, m_SoughtLocal, sliderSpeed);
  return true;
}

// The game speed summed over the track's time (240 steps a second, at most
// 4000), as the camera manager uses it while the track plays (see
// CameraManager::GameSpeedNow)
double TrackPlayer::GameTimeAt(int track, double time, float sliderSpeed)
{
  if (time <= 0.0)
    return 0.0;
  if (!m_LockGameSpeed || track < 0 || track >= (int)m_Tracks.size() || m_Tracks[track].Nodes.size() < 2)
    return time * sliderSpeed;
  std::vector<CatmullRomNode> const& nodes = m_Tracks[track].Nodes;
  int steps = (int)std::ceil(time * 240.0);
  steps = steps < 1 ? 1 : (steps > 4000 ? 4000 : steps);
  double step = time / steps, sum = 0.0;
  for (int i = 0; i < steps; ++i)
    sum += NodesGameSpeedAt(nodes, (i + 0.5) * step, sliderSpeed);
  return sum * step;
}

double TrackPlayer::GameTimeBetween(int track, double from, double to, float sliderSpeed, int steps)
{
  if (!(to > from))
    return 0.0;
  if (!m_LockGameSpeed || track < 0 || track >= (int)m_Tracks.size() || m_Tracks[track].Nodes.size() < 2)
    return (to - from) * sliderSpeed;
  std::vector<CatmullRomNode> const& nodes = m_Tracks[track].Nodes;
  steps = steps < 1 ? 1 : steps;
  double step = (to - from) / steps, sum = 0.0;
  for (int i = 0; i < steps; ++i)
    sum += NodesGameSpeedAt(nodes, from + (i + 0.5) * step, sliderSpeed);
  return sum * step;
}

// The track at time (seconds of track time) between n1 and n2 (n0 and n3
// their neighbours, or the ends standing in for them), as it plays
static CatmullRomNode InterpolateNodes(CatmullRomNode const& n0, CatmullRomNode const& n1, CatmullRomNode const& n2,
  CatmullRomNode const& n3, double time)
{
  float mu = (float)((time - n1.TimeStamp) / (n2.TimeStamp - n1.TimeStamp));

  CatmullRomNode resultNode;
  resultNode.TimeStamp = (float)time;

  // Time of day, unwrapped around n1 so it moves the way the clock runs
  // (u2 can be past 86400 or below 0). Only between two recorded times.
  bool hasTimeOfDay = n1.TimeOfDay >= 0 && n2.TimeOfDay >= 0;
  float u1 = n1.TimeOfDay;
  float u2 = hasTimeOfDay ? u1 + ClockStep(n1.TimeOfDay, n2.TimeOfDay, n1.TimeOfDayBackward) : u1;
  float u0 = (hasTimeOfDay && &n0 != &n1 && n0.TimeOfDay >= 0) ? u1 - ClockStep(n0.TimeOfDay, n1.TimeOfDay, n0.TimeOfDayBackward) : u1;
  float u3 = (hasTimeOfDay && &n3 != &n2 && n3.TimeOfDay >= 0) ? u2 + ClockStep(n2.TimeOfDay, n3.TimeOfDay, n2.TimeOfDayBackward) : u2;
  resultNode.TimeOfDay = hasTimeOfDay ? n1.TimeOfDay : -1.f;
  // Between two orbit keyframes: where round the focus (see CatmullRomNode::Orbit)
  InterpolateOrbit(n0, n1, n2, n3, mu, resultNode);
  resultNode.Shake = InterpolateShake(n0, n1, n2, n3, mu);
  resultNode.GameSpeed = InterpolateGameSpeed(n0, n1, n2, n3, mu);

  if (n1.Interpolation == Interpolation_Hold)
  {
    resultNode.Position = n1.Position;
    resultNode.Rotation = n1.Rotation;
    resultNode.FieldOfView = n1.FieldOfView;
    resultNode.MotionBlur = n1.MotionBlur;
    return resultNode;
  }

  XMVECTOR qRot1 = XMLoadFloat4(&n1.Rotation);
  XMVECTOR qRot2 = XMLoadFloat4(&n2.Rotation);
  XMVECTOR vPos1 = XMLoadFloat3(&n1.Position);
  XMVECTOR vPos2 = XMLoadFloat3(&n2.Position);

  if (n1.Interpolation == Interpolation_Linear)
  {
    XMStoreFloat3(&resultNode.Position, XMVectorLerp(vPos1, vPos2, mu));
    XMStoreFloat4(&resultNode.Rotation, XMQuaternionSlerp(qRot1, qRot2, mu));
    resultNode.FieldOfView = n1.FieldOfView + (n2.FieldOfView - n1.FieldOfView) * mu;
    resultNode.MotionBlur = n1.MotionBlur + (n2.MotionBlur - n1.MotionBlur) * mu;
    if (hasTimeOfDay)
      resultNode.TimeOfDay = WrapTimeOfDay(u1 + (u2 - u1) * mu);
    return resultNode;
  }

  // Smooth, optionally with the timing eased in and out of the keyframes
  float s = (n1.Interpolation == Interpolation_EaseInOut) ? BezierEaseInOut(mu) : mu;

  XMVECTOR qRot0 = XMLoadFloat4(&n0.Rotation);
  XMVECTOR qRot3 = XMLoadFloat4(&n3.Rotation);

  float t0 = n0.TimeStamp, t1 = n1.TimeStamp, t2 = n2.TimeStamp, t3 = n3.TimeStamp;

  // The place: the automatic curve, or the one through handles set by hand
  XMVECTOR resultPos = CurvePosition(n0, n1, n2, n3, s);
  XMVECTOR resultRot = ClampedHermite(qRot0, qRot1, qRot2, qRot3, t0, t1, t2, t3, s);
  XMVECTOR resultFov = ClampedHermite(XMVectorReplicate(n0.FieldOfView), XMVectorReplicate(n1.FieldOfView),
    XMVectorReplicate(n2.FieldOfView), XMVectorReplicate(n3.FieldOfView), t0, t1, t2, t3, s);
  XMVECTOR resultBlur = ClampedHermite(XMVectorReplicate(n0.MotionBlur), XMVectorReplicate(n1.MotionBlur),
    XMVectorReplicate(n2.MotionBlur), XMVectorReplicate(n3.MotionBlur), t0, t1, t2, t3, s);

  XMStoreFloat3(&resultNode.Position, resultPos);
  XMStoreFloat4(&resultNode.Rotation, XMQuaternionNormalize(resultRot));
  resultNode.FieldOfView = XMVectorGetX(resultFov);
  resultNode.MotionBlur = XMVectorGetX(resultBlur);

  if (hasTimeOfDay)
  {
    XMVECTOR resultTime = ClampedHermite(XMVectorReplicate(u0), XMVectorReplicate(u1),
      XMVectorReplicate(u2), XMVectorReplicate(u3), t0, t1, t2, t3, s);
    resultNode.TimeOfDay = WrapTimeOfDay(XMVectorGetX(resultTime));
  }

  return resultNode;
}

// The track at time (seconds of track time), in the segment that starts at
// nodes[segment], as it plays. With a focus (liveFocus), orbit keyframes
// are round it where it is now (see LiveSegment), and a move between an
// orbit keyframe and one that isn't goes round it too: from the orbit
// keyframe's place to the other's own, turning from the orbit keyframe's
// view there (OrbitViewAt) to the other's own. Between two orbit keyframes, out.Orbit says to
// place it round the focus (CameraManager::UpdateCamera does).
static CatmullRomNode InterpolateSegment(std::vector<CatmullRomNode> const& nodes, unsigned int segment, double time,
  XMFLOAT3 const* liveFocus, float liveBaseYaw)
{
  CatmullRomNode const* p1 = &nodes[segment];
  CatmullRomNode const* p2 = &nodes[segment + 1];
  CatmullRomNode const* p0 = segment > 0 ? &nodes[segment - 1] : p1;
  CatmullRomNode const* p3 = segment + 2 < nodes.size() ? &nodes[segment + 2] : p2;
  CatmullRomNode live[4];
  bool placed = LiveSegment(p0, p1, p2, p3, live, liveFocus, liveBaseYaw);
  CatmullRomNode result = InterpolateNodes(*p0, *p1, *p2, *p3, time);

  bool orbit1 = Placeable(nodes[segment], liveFocus), orbit2 = Placeable(nodes[segment + 1], liveFocus);
  if (placed && orbit1 != orbit2)
  {
    // A Hold stays on its first keyframe as it is (placed or its own)
    if (p1->Interpolation != Interpolation_Hold && result.Orbit && result.OrbitFocusSet)
    {
      float mu = (float)((time - p1->TimeStamp) / (p2->TimeStamp - p1->TimeStamp));
      float s = p1->Interpolation == Interpolation_EaseInOut ? BezierEaseInOut(mu) : mu;
      // (round the orbit keyframe's point: the other end was taken round it, MakePolar)
      XMVECTOR direction = OrbitDirection(result.OrbitYaw, result.OrbitPitch);
      XMStoreFloat3(&result.Position, XMLoadFloat3(&result.OrbitFocus) + direction * result.OrbitDistance);
      // From the orbit keyframe's view to the other's, gently at both ends
      float toOwn = s * s * (3.f - 2.f * s);
      if (orbit2)
        toOwn = 1.f - toOwn;
      XMVECTOR own = XMLoadFloat4(&(orbit1 ? p2 : p1)->Rotation);
      XMVECTOR orbitView = OrbitViewAt(*(orbit1 ? p1 : p2), direction);
      XMStoreFloat4(&result.Rotation, XMQuaternionNormalize(XMQuaternionSlerp(orbitView, own, toOwn)));
    }
    result.Orbit = false;   // placed here
  }
  return result;
}

double TrackPlayer::TimeStep(double dt, bool ignoreManual)
{
  if (!m_ManualPlay || ignoreManual)
    return dt * m_PlaybackSpeed;
  InputSystem* pInput = g_mainHandle->GetInputSystem();
  // (Move down waits while a light's dot or the Timeline takes Ctrl and it's on Ctrl, as the camera's)
  float down = pInput->GetActionState(Action::Camera_Down);
  int downKey = pInput->GetKeyboardBinding(Action::Camera_Down);
  auto isCtrl = [](int key) { return key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL; };
  if (down > 0.f && (isCtrl(downKey & 0xFF) || isCtrl(downKey >> 8)) &&
    (g_mainHandle->GetLightManager()->HoldsCtrl() || timeline::HoldsCtrl()))
    down = 0.f;
  float input = pInput->GetActionState(Action::Camera_Up) - down;
  // Quadratic response that keeps the direction, so it can go backwards too
  return dt * input * std::fabs(input) * m_PlaybackSpeed;
}

CatmullRomNode TrackPlayer::SampleSelected(double time)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.empty())
    return CatmullRomNode();
  XMFLOAT3 const* liveFocus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
  double endTime = nodes.back().TimeStamp;
  m_CurrentTime = !(time > 0.0) ? 0.0 : time > endTime ? endTime : time;
  // (at an end, or its one keyframe: that keyframe, an orbit one round its point as the segment from it starts)
  bool front = nodes.size() < 2 || m_CurrentTime <= 0.0;
  if (front || m_CurrentTime >= endTime)
  {
    m_CurrentNode = front ? 0u : (unsigned int)nodes.size() - 2;
    CatmullRomNode end = front ? nodes.front() : nodes.back();
    end.Orbit = Placeable(end, liveFocus);
    if (end.Orbit)
      NormalizeOrbit(end, liveFocus, m_LiveBaseYaw);
    return end;
  }
  unsigned int lastSegment = (unsigned int)nodes.size() - 2;
  if (m_CurrentNode > lastSegment)
    m_CurrentNode = lastSegment;
  while (m_CurrentNode < lastSegment && m_CurrentTime >= nodes[m_CurrentNode + 1].TimeStamp)
    m_CurrentNode++;
  while (m_CurrentNode > 0 && m_CurrentTime < nodes[m_CurrentNode].TimeStamp)
    m_CurrentNode--;
  return InterpolateSegment(nodes, m_CurrentNode, m_CurrentTime, liveFocus, m_LiveBaseYaw);
}

CatmullRomNode TrackPlayer::PlayForward(double dt, bool ignoreManual /* = false */)
{
  // The camera cuts: the camera of the cut at their clock's time; at their end they stop as a track does
  if (m_CutsPlaying)
  {
    std::vector<track_files::Cut> const& cuts = m_CutsNow.Cuts;
    if (cuts.empty())
    {
      m_IsPlaying = false;
      m_IsPaused = false;
      m_CutsPlaying = false;
      return SampleSelected(m_CutsTime);
    }
    if (!m_IsPaused)
      m_CutsTime += TimeStep(dt, ignoreManual);
    double end = m_CutsNow.End;
    if (!(m_CutsTime > 0.0))
      m_CutsTime = 0.0;
    if (m_CutsTime >= end)
    {
      m_CutsTime = end;
      if (!m_ManualPlay && !m_IsPaused)
      {
        m_IsPlaying = false;
        m_IsPaused = false;
        m_CutsPlaying = false;
        util::log::Write("Camera cuts finished");
      }
    }
    int k = CutAt(m_CutsTime);
    int track = cuts[(size_t)(k < 0 ? 0 : k)].Track;
    if (track >= 0 && track < (int)m_Tracks.size() && track != m_SelectedTrack)
    {
      m_SelectedTrack = track;
      m_CurrentNode = 0;
      m_Cut = true;
      util::log::Write("Camera cuts: cut to %s at %.2f s", m_Tracks[track].Name.c_str(), m_CutsTime);
    }
    return SampleSelected(m_CutsTime);
  }

  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() < 2)
  {
    m_IsPlaying = false;
    m_IsPaused = false;
    return nodes.empty() ? CatmullRomNode() : nodes[0];
  }

  // If manual play is enabled, time is moved with the Up/Down
  // actions (triggers on a gamepad). IgnoreManual is for previews.
  // Paused, it stays where it is and the camera holds on that frame.
  if (!m_IsPaused)
    m_CurrentTime += TimeStep(dt, ignoreManual);

  // Clamp to the ends of the track
  double endTime = nodes.back().TimeStamp;
  // At the ends, an orbit keyframe is round its point (or, without one, the
  // focus where it is now while there's one), as the segment from it starts
  // (see LiveSegment)
  XMFLOAT3 const* liveFocus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
  if (m_CurrentTime <= 0)
  {
    m_CurrentTime = 0;
    m_CurrentNode = 0;
    CatmullRomNode front = nodes.front();
    front.Orbit = Placeable(front, liveFocus);
    if (front.Orbit)
      NormalizeOrbit(front, liveFocus, m_LiveBaseYaw);
    return front;
  }

  if (m_CurrentTime >= endTime)
  {
    if (m_SequencePlaying && !m_ManualPlay && !m_IsPaused && NextShot(endTime))
      return PlayForward(0.0, true);
    m_CurrentTime = endTime;
    m_CurrentNode = (unsigned int)nodes.size() - 2;
    // Paused (sent to the end with the slider) it holds the last frame
    if (!m_ManualPlay && !m_IsPaused)
    {
      m_IsPlaying = false;
      m_IsPaused = false;
      util::log::Write("Track finished");
    }
    CatmullRomNode back = nodes.back();
    back.Orbit = Placeable(back, liveFocus);
    if (back.Orbit)
      NormalizeOrbit(back, liveFocus, m_LiveBaseYaw);
    return back;
  }

  // Move to the segment that contains the current time
  unsigned int lastSegment = (unsigned int)nodes.size() - 2;
  if (m_CurrentNode > lastSegment)
    m_CurrentNode = lastSegment;

  while (m_CurrentNode < lastSegment && m_CurrentTime >= nodes[m_CurrentNode + 1].TimeStamp)
    m_CurrentNode++;

  while (m_CurrentNode > 0 && m_CurrentTime < nodes[m_CurrentNode].TimeStamp)
    m_CurrentNode--;

  return InterpolateSegment(nodes, m_CurrentNode, m_CurrentTime, m_LiveFocusOk ? &m_LiveFocus : nullptr, m_LiveBaseYaw);
}

// CAMERA > Camera tracks: the Timeline's button, Save / Load, the play row, the shot sequence (the cameras and their
// keyframes are in the Timeline: DrawProperties)
void TrackPlayer::DrawUI(bool cameraEnabled)
{
  InputSystem* pInput = g_mainHandle->GetInputSystem();
  float fontSize = ImGui::GetFontSize();
  char label[256];

  // (before the keyframes are looked at: a load adds tracks)
  DrawFileRow();

  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  float trackLength = nodes.empty() ? 0.f : nodes.back().TimeStamp;

  if (IsSequencePlaying())
    ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.45f, 1.f), "Shot sequence: shot %d of %d", (int)m_SequencePos + 1,
      (int)m_Sequence.size());
  if (IsCutsPlaying())
    ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.45f, 1.f), "The Timeline's camera cuts: cut %d of %d, %.1f / %.1f s",
      (std::max)(0, CutAt(m_CutsTime)) + 1, (int)m_CutsNow.Cuts.size(), m_CutsTime, (double)m_CutsNow.End);

  // Play / stop and where the track is (the cuts: the camera edited follows them, any keyframe count)
  bool cutsPlaying = IsCutsPlaying();
  if (cameraEnabled && (nodes.size() >= 2 || cutsPlaying))
  {
    sprintf_s(label, "%s  (%s)###PlayTrack", m_IsPlaying ? "Stop" : "Play", pInput->GetKeyName(Action::Track_Play).c_str());
    if (ImGui::Button(label, ImVec2(fontSize * 8.f, 0)))
      Toggle();
    ImGui::SameLine();
    // Pause / resume, always there so the row doesn't move, faint until a track plays
    bool canPause = m_IsPlaying;
    if (!canPause)
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
    if (ImGui::Button(IsPaused() ? "Resume###PauseTrack" : "Pause###PauseTrack", ImVec2(fontSize * 5.f, 0)) && canPause)
      TogglePause();
    if (!canPause)
      ImGui::PopStyleVar();
    if (canPause)
      ImGui::ItemTooltip(IsPaused() ? "Carries on playing from here."
        : "Holds the track where it is: the camera stays on this frame until Resume (Stop ends the track).");
    ImGui::SameLine();
    // Where the track is (the cuts' clock while they play); dragged, it goes there
    float shownLength = cutsPlaying ? m_CutsNow.End : trackLength;
    float shownTime = (float)(cutsPlaying ? m_CutsTime : m_IsPlaying ? m_CurrentTime : 0.0);
    char format[64];
    sprintf_s(format, "%%.2f / %.2f s%s", shownLength, IsPaused() ? "  (paused)" : "");
    ImGui::PushItemWidth(-1);
    if (ImGui::SliderFloat("##TrackPosition", &shownTime, 0.f, shownLength, format))
      Seek(shownTime);
    ImGui::PopItemWidth();
    ImGui::ItemTooltip("Drag to go to any moment of the track. A stopped track starts there, paused: Resume "
      "plays on from there. A replay playing along with the track (REPLAY) goes to the same moment.");
  }

  ImGui::SliderFloat("Playback speed", &m_PlaybackSpeed, 0.1f, 4.f, "%.2fx");
  // A value typed in (Ctrl+click) isn't held to the slider's range: at 0 or
  // below the track would never move on, or run backwards and never end
  if (!(m_PlaybackSpeed >= 0.1f))
    m_PlaybackSpeed = 0.1f;
  ImGui::HelpMarker("1x plays the keyframes at their own times. At 0.5x the track takes twice as long.");

  ImGui::PushTextWrapPos(0.f);
  ImGui::TextDisabled(cameraEnabled ? "The cameras and their keyframes are in the Timeline: the \"+\" by a camera's name "
    "adds a keyframe, a double click on its name opens its Properties." :
    "Turn the camera on to add keyframes and play tracks.");
  ImGui::PopTextWrapPos();

  DrawSequenceUI(cameraEnabled);
  // (Properties closed while a field was being changed)
  if (!ImGui::IsAnyItemActive())
    m_Changing = false;
}

// The edited camera's Properties in the Timeline window: its name, its keyframes, the Keyframe options
void TrackPlayer::DrawProperties(Camera& camera, bool cameraEnabled)
{
  InputSystem* pInput = g_mainHandle->GetInputSystem();
  float fontSize = ImGui::GetFontSize();
  char label[256];
  // Changes made outside Properties since (the hotkeys) are their own steps already
  if (m_ShadowTrack != m_SelectedTrack)
    SyncShadow();
  // (a field being typed in is one camera's: another picked gets its own)
  ImGui::PushID(m_SelectedTrack);

  char name[64];
  strncpy_s(name, m_Tracks[m_SelectedTrack].Name.c_str(), _TRUNCATE);
  bool typed = ImGui::InputText("Name", name, sizeof(name), ImGuiInputTextFlags_AutoSelectAll | (m_IsPlaying ?
    ImGuiInputTextFlags_ReadOnly : 0));
  if (m_NameTrack != m_SelectedTrack || (!typed && !ImGui::IsItemActive()))
  {
    m_NameBefore = m_Tracks[m_SelectedTrack].Name;
    m_NameTrack = m_SelectedTrack;
  }
  // (erased whole: the name it had)
  if (typed && !m_IsPlaying)
  {
    m_Tracks[m_SelectedTrack].Name = name[0] ? std::string(name) : m_NameBefore;
    UpdateNameList();
  }
  if (m_Tracks.size() > 1 && !m_IsPlaying)
  {
    ImGui::SameLine();
    if (ImGui::ConfirmButton("Delete camera"))
    {
      DeleteTrack();
      SyncShadow();
    }
  }
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;

  // Adding and removing keyframes
  if (!cameraEnabled)
  {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("Turn the camera on (%s) to add keyframes.", pInput->GetKeyName(Action::ToggleCamera).c_str());
    ImGui::PopTextWrapPos();
  }
  else if (!m_IsPlaying)
  {
    sprintf_s(label, "Add keyframe  (%s)###AddKeyframe", pInput->GetKeyName(Action::Track_CreateNode).c_str());
    if (ImGui::Button(label))
      CreateNode(camera);
    ImGui::SameLine();
    sprintf_s(label, "Delete last  (%s)###DeleteKeyframe", pInput->GetKeyName(Action::Track_DeleteNode).c_str());
    if (ImGui::Button(label))
      DeleteNode();
    if (!nodes.empty())
    {
      ImGui::SameLine();
      if (ImGui::ConfirmButton("Clear all"))
        nodes.clear();
    }
  }

  // The keyframes, as a red bar like the menu tabs so the list is easy to
  // find, with one tinted row per keyframe. The one playing is brighter.
  int deleteIndex = -1;
  int moveFrom = -1, moveTo = -1;
  int insertAfter = -1;
  CatmullRomNode insertNode;
  const ImVec4 red = ImGui::GetStyleColorVec4(ImGuiCol_Button);
  const ImVec4 redLight = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
  const ImVec4 redBright = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
  auto withAlpha = [](ImVec4 color, float alpha) { color.w = alpha; return color; };

  ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
  sprintf_s(label, "KEYFRAMES    %d###TrackKeyframes", (int)nodes.size());
  ImGui::PushStyleColor(ImGuiCol_Header, red);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, redLight);
  ImGui::PushStyleColor(ImGuiCol_HeaderActive, redBright);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, ImGui::GetStyle().FramePadding.y * 1.8f));
  if (m_OpenPicked >= 0 && m_OpenPicked == GetPickedKeyframe())
    ImGui::SetNextTreeNodeOpen(true);
  bool showKeyframes = ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(3);

  if (showKeyframes && nodes.empty())
  {
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("No keyframes yet. Turn the camera on, fly to the first shot and press %s (or Add keyframe).",
      pInput->GetKeyName(Action::Track_CreateNode).c_str());
    ImGui::PopTextWrapPos();
  }

  for (size_t i = 0; showKeyframes && i < nodes.size(); ++i)
  {
    CatmullRomNode& node = nodes[i];

    ImGui::PushID((int)i);
    const char* interpolationName = (i + 1 < nodes.size() && node.Interpolation >= 0 && node.Interpolation < Interpolation_Count)
      ? g_interpolationNames[node.Interpolation] : "last keyframe";
    bool sameView = i > 0 && IsSameView(nodes[i - 1], node);
    bool playingThis = m_IsPlaying && i == m_CurrentNode;
    // Picked on the drawn path or the Timeline: brighter, and opened and scrolled to once
    bool pickedThis = (int)i == GetPickedKeyframe();
    bool openThis = pickedThis && m_OpenPicked == (int)i;
    if (openThis)
      ImGui::SetNextTreeNodeOpen(true);
    if (m_OpenPicked == (int)i)
      m_OpenPicked = -1;
    char timeOfDay[16] = "";
    if (m_LockTimeOfDay && node.TimeOfDay >= 0)
    {
      timeOfDay[0] = ' '; timeOfDay[1] = ' '; timeOfDay[2] = ' '; timeOfDay[3] = ' ';
      FormatTimeOfDay(node.TimeOfDay, timeOfDay + 4, sizeof(timeOfDay) - 4);
    }
    ImGui::PushStyleColor(ImGuiCol_Header, playingThis ? withAlpha(redBright, 0.9f) :
      (pickedThis ? withAlpha(redLight, 0.7f) : withAlpha(red, 0.35f)));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, withAlpha(redLight, playingThis ? 1.f : 0.6f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, redBright);
    bool open = ImGui::TreeNodeEx("##Keyframe", ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_AllowItemOverlap,
      "%s%d    %.2f s    %s%s%s%s", playingThis ? "> Keyframe " : "Keyframe ", (int)i + 1,
      node.TimeStamp, interpolationName, timeOfDay, sameView ? "    (same view)" : "",
      pickedThis ? "    (picked)" : "");
    ImGui::PopStyleColor(3);
    if (openThis)
      ImGui::SetScrollHere(0.f);

    // Move up / down, at the right end of the row. Both are always there (faint
    // when there's nowhere to move) so they line up from row to row.
    if (!m_IsPlaying && nodes.size() > 1)
    {
      float arrowSize = ImGui::GetFrameHeight();
      ImGui::SameLine(ImGui::GetWindowContentRegionMax().x + ImGui::GetScrollX() - arrowSize * 2.f);
      if (ImGui::MoveArrowButton("##Up", ImGuiDir_Up, i > 0))
      {
        moveFrom = (int)i;
        moveTo = (int)i - 1;
      }
      ImGui::SameLine(0.f, 0.f);
      if (ImGui::MoveArrowButton("##Down", ImGuiDir_Down, i + 1 < nodes.size()))
      {
        moveFrom = (int)i;
        moveTo = (int)i + 1;
      }
    }

    if (open)
    {
      if (m_IsPlaying)
        ImGui::TextDisabled("Stop the track to edit keyframes");
      else
      {
        ImGui::PushItemWidth(fontSize * 15.f);

        // Going round the focus. Any keyframe can be ticked: its place round
        // the focus and the ways round to the orbit keyframes beside it are
        // worked out on the game thread (CameraManager::ProcessOrbitRequests)
        {
          bool canTick = cameraEnabled && m_OrbitFocusKnown;
          bool ticked = node.Orbit;
          if (!canTick)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.4f);
          if (ImGui::Checkbox("Orbit keyframe", &ticked) && canTick)
          {
            node.Orbit = ticked;
            // Ticked: worked out again from where it is now (a place kept from
            // an earlier tick, or from when it was made, would move it)
            if (ticked)
              node.OrbitDistance = 0.f;
          }
          if (!canTick)
            ImGui::PopStyleVar();
          if (!canTick && !node.Orbit)
            ImGui::TextDisabled(cameraEnabled ? "No focus to go round: Faith, or what the camera follows (FOLLOW)."
              : "Turn the camera on to tick it.");
          if (IsOrbitKeyframe(node))
          {
            ImGui::TextDisabled("%.0f" UI_DEG " round, %.0f" UI_DEG " up, %.1f m from its point", XMConvertToDegrees(node.OrbitYaw),
              XMConvertToDegrees(node.OrbitPitch), node.OrbitDistance);
            // Its own view, or looking at the focus as made while circling
            if (!IsPlainOrbitView(node.OrbitView))
            {
              if (ImGui::Button("Look at its point"))
                node.OrbitView = XMFLOAT4(0.f, 0.f, 0.f, 1.f);
            }
          }
          else if (node.Orbit)
          {
            ImGui::TextDisabled("Working out where round the focus it is...");
            // Once for it (again if the last try was dropped: the track played, another was picked)
            bool queued = false;
            for (OrbitRequest const& request : m_OrbitRequests)
              queued |= request.Track == m_SelectedTrack && request.Keyframe == (int)i && request.Ticked;
            if (!queued && canTick)
              m_OrbitRequests.push_back({ m_SelectedTrack, (int)i, true });
          }
          // The way round to the next, as it plays, when that move goes round
          // a point (this keyframe or the next is an orbit keyframe: round its
          // own point, else round the focus where it is)
          if (IsOrbitSegment((int)i) && (m_LiveFocusOk || Placeable(node, nullptr) || Placeable(nodes[i + 1], nullptr)))
          {
            char way[320];
            int turns = node.OrbitWay != 0 && node.OrbitTurns > 0 ? node.OrbitTurns : 0;
            char turnsText[48] = "", liftText[64] = "", bulgeText[96] = "";
            if (turns > 0)
              sprintf_s(turnsText, ", %d whole turn%s more", turns, turns > 1 ? "s" : "");
            if (node.OrbitLift != 0.f)
              _snprintf_s(liftText, sizeof(liftText), _TRUNCATE, ", %s %.0f" UI_DEG " in the middle",
                node.OrbitLift > 0.f ? "rising" : "dipping",
                fabsf(XMConvertToDegrees(node.OrbitLift)));
            if (node.OrbitBulge != 0.f)
              _snprintf_s(bulgeText, sizeof(bulgeText), _TRUNCATE, ", %.1f m %s its point in the middle",
                fabsf(node.OrbitBulge),
                node.OrbitBulge > 0.f ? "further from" : "nearer");
            float step = OrbitStepWith((int)i, node.OrbitWay, node.OrbitTurns, m_LiveFocusOk ? &m_LiveFocus : nullptr,
              m_LiveBaseYaw);
            sprintf_s(way, "To keyframe %d, round its point: %s, %.0f" UI_DEG " round%s%s%s", (int)i + 2,
              node.OrbitWay == 0 ? "the shorter way" : (node.OrbitWay > 0 ? "round to the right" : "round to the left"),
              fabsf(XMConvertToDegrees(step)), turnsText, liftText, bulgeText);
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s", way);
            ImGui::PopTextWrapPos();
            if (cameraEnabled && m_OrbitFocusKnown)
            {
              if (ImGui::Button("Find the best way round"))
                m_OrbitRequests.push_back({ m_SelectedTrack, (int)i, false });
            }
            // Its arch as dragged on the drawn path, back to the plain arc
            if (node.OrbitLift != 0.f || node.OrbitBulge != 0.f)
            {
              if (cameraEnabled && m_OrbitFocusKnown)
                ImGui::SameLine();
              if (ImGui::Button("Flatten the arch"))
              {
                node.OrbitLift = 0.f;
                node.OrbitBulge = 0.f;
              }
            }
          }
          // What the last search found here
          if (m_OrbitNotesTrack == m_SelectedTrack && m_OrbitNotesCount == (int)nodes.size())
          {
            auto note = m_OrbitNotes.find((int)i);
            if (note != m_OrbitNotes.end() && !note->second.empty())
            {
              ImGui::PushTextWrapPos(0.f);
              ImGui::TextDisabled("%s", note->second.c_str());
              ImGui::PopTextWrapPos();
            }
          }
        }

        // While one of these is being changed the camera shows the keyframe
        // live (with the preview on the path, the preview does: the camera stays)
        bool preview = false;
        preview |= ImGui::DragFloat3("Position", &node.Position.x, 0.05f, 0, 0, "%.2f");
        preview |= ImGui::IsItemActive();

        float angles[3];
        QuaternionToAngles(node.Rotation, angles);
        if (ImGui::DragFloat3("Pitch / yaw / roll", angles, 0.25f, 0, 0, "%.1f" UI_DEG))
        {
          node.Rotation = AnglesToQuaternion(angles);
          FixRotationSigns(nodes);
          preview = true;
        }
        preview |= ImGui::IsItemActive();

        // Values typed in (Ctrl+click) aren't held to the ranges, so they are here
        preview |= ImGui::DragFloat("Field of view", &node.FieldOfView, 0.1f, 5.f, 150.f, "%.1f" UI_DEG);
        preview |= ImGui::IsItemActive();
        if (!(node.FieldOfView >= 5.f)) node.FieldOfView = 5.f;
        if (node.FieldOfView > 150.f) node.FieldOfView = 150.f;
        if (node.Shake >= 0.f)
        {
          ImGui::SliderFloat("Hand-held shake", &node.Shake, 0.f, 1.f, "%.2f");
          if (!(node.Shake >= 0.f)) node.Shake = 0.f;
          if (node.Shake > 1.f) node.Shake = 1.f;
        }
        if (node.GameSpeed > 0.f)
        {
          bool speedChanged = ImGui::SliderFloat("Game speed##Keyframe", &node.GameSpeed, GameSpeedMin, GameSpeedMax,
            "%.2fx", 2.f);
          if (!(node.GameSpeed >= GameSpeedMin)) node.GameSpeed = GameSpeedMin;
          if (node.GameSpeed > GameSpeedMax) node.GameSpeed = GameSpeedMax;
          // Changing a keyframe's game speed means the track should use it, so
          // the game speed channel goes on by itself, as the time of day's does
          // (2026-11-06, the user: "Check if game speed keyframes actually
          // work": off, every keyframe's speed was left out without a word)
          if (speedChanged && !m_LockGameSpeed)
          {
            m_LockGameSpeed = true;
            g_mainHandle->OnConfigChanged();
            util::log::Write("The track now sets the game speed");
          }
          if (!m_LockGameSpeed)
            ImGui::TextDisabled("Not used now: Keyframe options > Game speed is off.");
        }
        ImGui::DragFloat("Motion blur", &node.MotionBlur, 0.01f, 0.f, 10.f, "%.2f");
        if (!(node.MotionBlur >= 0.f)) node.MotionBlur = 0.f;
        if (node.MotionBlur > 10.f) node.MotionBlur = 10.f;

        if (node.TimeOfDay >= 0 && util::IsMecmpLoaded())
          ImGui::TextDisabled("Time of day: disabled while MECMP is open (it syncs the time of day)");
        else if (node.TimeOfDay >= 0)
        {
          char clock[16];
          FormatTimeOfDay(node.TimeOfDay, clock, sizeof(clock));
          bool timeChanged = ImGui::SliderFloat("Time of day", &node.TimeOfDay, 0.f, 86399.f, clock);
          bool timeActive = ImGui::IsItemActive();
          // Typed in, it can be anything: below 0 the keyframe would count as
          // having no time of day at all, so it's taken round the clock
          if (timeChanged)
            node.TimeOfDay = WrapTimeOfDay(node.TimeOfDay);

          // Changing a keyframe's time means the track should use it, so
          // the time of day channel goes on by itself
          if (timeChanged && !m_LockTimeOfDay)
          {
            m_LockTimeOfDay = true;
            util::log::Write("The track now sets the time of day");
          }
          // And the game shows it live while it's being changed
          if ((timeChanged || timeActive) && cameraEnabled)
            g_mainHandle->GetVisualsManager()->SetTimeOfDay(node.TimeOfDay);

          ImGui::Checkbox("Track sets the time of day", &m_LockTimeOfDay);
          if (i + 1 < nodes.size())
          {
            ImGui::Checkbox("Clock runs backwards to the next", &node.TimeOfDayBackward);
          }
        }
        else if (camera.TimeOfDay >= 0)
        {
          if (ImGui::Button("Use the current time of day"))
            node.TimeOfDay = camera.TimeOfDay;
        }

        // Edit the time to the next node, later nodes move with it
        if (i + 1 < nodes.size())
        {
          ImGui::Combo("Move to the next", &node.Interpolation, g_interpolationNames, Interpolation_Count);

          float currentDuration = nodes[i + 1].TimeStamp - node.TimeStamp;
          float duration = currentDuration;
          if (ImGui::InputFloat("Seconds to the next", &duration, 0.1f, 1.f, 2))
          {
            if (duration < g_minSegmentDuration)
              duration = g_minSegmentDuration;

            float delta = duration - currentDuration;
            for (size_t j = i + 1; j < nodes.size(); ++j)
              nodes[j].TimeStamp += delta;
          }
        }

        // The path's curve round it: automatic, or its handles as dragged on
        // the drawn path
        if (node.Handles)
        {
          if (i > 0)
            ImGui::DragFloat3("Handle in", &node.HandleIn.x, 0.05f, 0, 0, "%.2f");
          if (i + 1 < nodes.size())
            ImGui::DragFloat3("Handle out", &node.HandleOut.x, 0.05f, 0, 0, "%.2f");
          ImGui::Checkbox("Handles move on their own", &node.HandlesFree);
          if (ImGui::Button("Automatic curve"))
          {
            node.Handles = false;
            node.HandlesFree = false;
            node.HandleIn = XMFLOAT3(0.f, 0.f, 0.f);
            node.HandleOut = XMFLOAT3(0.f, 0.f, 0.f);
          }
        }
        else
        {
          ImGui::PushTextWrapPos(0.f);
          ImGui::TextDisabled("Curve: automatic. To shape it, click this keyframe on the drawn path (CAMERA > Show "
            "the track's path) and drag its handles.");
          ImGui::PopTextWrapPos();
        }
        ImGui::PopItemWidth();

        if (preview && cameraEnabled && m_PreviewOnPath)
        {
          m_PreviewHeld = true;
          m_PreviewHeldTime = node.TimeStamp;
        }
        else if (preview && cameraEnabled)
        {
          camera.Position = node.Position;
          camera.Rotation = node.Rotation;
          camera.FieldOfView = node.FieldOfView;
        }

        if (cameraEnabled)
        {
          if (ImGui::Button("Go to"))
          {
            camera.Position = node.Position;
            camera.Rotation = node.Rotation;
            camera.FieldOfView = node.FieldOfView;
            camera.MotionBlur = node.MotionBlur;
            if (m_LockTimeOfDay && node.TimeOfDay >= 0)
            {
              camera.TimeOfDay = node.TimeOfDay;
              g_mainHandle->GetVisualsManager()->SetTimeOfDay(node.TimeOfDay);
            }
          }
          ImGui::SameLine();
          if (ImGui::Button("Set from camera"))
          {
            node = NodeSetFromCamera(node, camera);
            FixRotationSigns(nodes);
          }
          ImGui::SameLine();
          if (ImGui::Button("Insert view after"))
          {
            insertAfter = (int)i;
            insertNode = NodeFromCamera(camera);
          }
          ImGui::SameLine();
        }
        if (ImGui::Button("Duplicate"))
        {
          insertAfter = (int)i;
          insertNode = node;
        }
        ImGui::SameLine();
        if (ImGui::Button("Delete"))
          deleteIndex = (int)i;
      }
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
  if (showKeyframes)
    ImGui::TreePop();

  if (moveFrom >= 0 && moveTo >= 0 && moveTo < (int)nodes.size() && !m_IsPlaying)
  {
    // The shots change order, the timing doesn't: the two keyframes swap
    // everything except their times
    std::swap(nodes[moveFrom], nodes[moveTo]);
    std::swap(nodes[moveFrom].TimeStamp, nodes[moveTo].TimeStamp);
    FixRotationSigns(nodes);
    util::log::Write("Moved keyframe %d %s", moveFrom + 1, moveTo < moveFrom ? "up" : "down");
  }
  else if (insertAfter >= 0 && insertAfter < (int)nodes.size() && !m_IsPlaying)
  {
    // Halfway to the next keyframe, with room made when that's too close;
    // after the last, the time between new keyframes
    size_t at = (size_t)insertAfter;
    float time = nodes[at].TimeStamp + m_DefaultDuration;
    if (at + 1 < nodes.size())
    {
      if (nodes[at + 1].TimeStamp - nodes[at].TimeStamp < 2.f * g_minSegmentDuration)
        for (size_t j = at + 1; j < nodes.size(); ++j)
          nodes[j].TimeStamp += 2.f * g_minSegmentDuration;
      time = (nodes[at].TimeStamp + nodes[at + 1].TimeStamp) * 0.5f;
      ShortenHandlesForInsert(nodes, at, time);
    }
    insertNode.TimeStamp = time;
    nodes.insert(nodes.begin() + at + 1, insertNode);
    FixRotationSigns(nodes);
    util::log::Write("Keyframe %d added after keyframe %d, at %.2f s", (int)at + 2, (int)at + 1, time);
  }
  else if (deleteIndex >= 0)
  {
    nodes.erase(nodes.begin() + deleteIndex);
    // Playback starts at 0, keep the first keyframe there
    if (!nodes.empty())
    {
      float start = nodes[0].TimeStamp;
      for (CatmullRomNode& node : nodes)
        node.TimeStamp -= start;
    }
    FixRotationSigns(nodes);
    util::log::Write("Deleted keyframe %d, remaining %d", deleteIndex + 1, (int)nodes.size());
  }

  ImGui::PopID();
  if (ImGui::TreeNode("Keyframe options"))
  {
    ImGui::TextDisabled("Keyframes set the camera's position and its:");
    ImGui::Checkbox("Rotation", &m_LockRotation);
    ImGui::SameLine();
    ImGui::Checkbox("Field of view", &m_LockFieldOfView);
    ImGui::SameLine();
    ImGui::Checkbox("Motion blur", &m_LockMotionBlur);
    ImGui::SameLine();
    if (util::IsMecmpLoaded())
      ImGui::TextDisabled("(Time of day: disabled, MECMP syncs it)");
    else
      ImGui::Checkbox("Time of day", &m_LockTimeOfDay);

    ImGui::Checkbox("Hand-held shake##LockShake", &m_LockShake);

    // (kept in the config: CameraManager's TrackSetsGameSpeed)
    if (ImGui::Checkbox("Game speed##LockGameSpeed", &m_LockGameSpeed))
      g_mainHandle->OnConfigChanged();

    ImGui::Checkbox("Play manually", &m_ManualPlay);

    ImGui::InputFloat("Time between new keyframes", &m_DefaultDuration, 0.5f, 1.f, 2);
    if (m_DefaultDuration < g_minSegmentDuration)
      m_DefaultDuration = g_minSegmentDuration;

    ImGui::Combo("New keyframes move", &m_DefaultInterpolation, g_interpolationNames, Interpolation_Count);
    ImGui::SameLine();
    if (ImGui::Button("Apply to all") && !m_IsPlaying)
    {
      for (CatmullRomNode& node : nodes)
        node.Interpolation = m_DefaultInterpolation;
    }
    ImGui::TreePop();
  }

  NoteChanges();
}

int TrackPlayer::GetStreamingPoints(XMFLOAT3* points, int max, float spacing)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  int count = 0;
  auto add = [&](XMVECTOR point)
  {
    // Keyframes at the same spot need only one
    if (count > 0 && XMVectorGetX(XMVector3Length(point - XMLoadFloat3(&points[count - 1]))) < 1.f)
      return;
    if (count < max)
      XMStoreFloat3(&points[count++], point);
  };

  for (size_t i = 0; i < nodes.size() && count < max; ++i)
  {
    XMVECTOR a = XMLoadFloat3(&nodes[i].Position);
    add(a);
    if (i + 1 < nodes.size())
    {
      XMVECTOR b = XMLoadFloat3(&nodes[i + 1].Position);
      SegmentNodes segment = Segment(nodes, i);
      if ((segment.n1.Handles || segment.n2.Handles) && CurvedInterpolation(segment.n1.Interpolation))
      {
        // Handles set by hand can take the curve far off the straight line:
        // points along the curve itself (its length from 32 steps)
        float length = 0.f;
        XMVECTOR last = a;
        for (int k = 1; k <= 32; ++k)
        {
          XMVECTOR point = CurvePosition(segment.n0, segment.n1, segment.n2, segment.n3, k / 32.f);
          length += XMVectorGetX(XMVector3Length(point - last));
          last = point;
        }
        int steps = (int)(length / spacing);
        for (int k = 1; k <= steps && count < max; ++k)
          add(CurvePosition(segment.n0, segment.n1, segment.n2, segment.n3, (float)k / (steps + 1)));
        continue;
      }
      // Straight lines are close enough, zones are much bigger than the curve
      int steps = (int)(XMVectorGetX(XMVector3Length(b - a)) / spacing);
      for (int k = 1; k <= steps && count < max; ++k)
        add(XMVectorLerp(a, b, (float)k / (steps + 1)));
    }
  }
  return count;
}

bool TrackPlayer::SampleAt(double time, CatmullRomNode& out)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() < 2)
    return false;
  double end = nodes.back().TimeStamp;
  if (time < 0.0)
    time = 0.0;
  if (time > end)
    time = end;
  unsigned int segment = 0;
  while (segment + 2 < nodes.size() && time >= nodes[segment + 1].TimeStamp)
    ++segment;
  if (!(nodes[segment + 1].TimeStamp > nodes[segment].TimeStamp))
    return false;
  // Next to an orbit keyframe that can be placed, it goes round its point: not
  // a place of its own between them
  XMFLOAT3 const* liveFocus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
  if (Placeable(nodes[segment], liveFocus) || Placeable(nodes[segment + 1], liveFocus))
    return false;
  out = InterpolateSegment(nodes, segment, time, nullptr, 0.f);
  return !out.Orbit;
}

// As PlayForward gives it: the ends' own, else the segment's (the time of day
// doesn't depend on orbits or the focus, InterpolateNodes); while the cuts play, the camera of the cut there (before
// the first cut, the first's; one keyframe, its own)
bool TrackPlayer::TimeOfDayAt(double time, float& clock)
{
  int track = m_SelectedTrack;
  bool cuts = IsCutsPlaying() && !m_CutsNow.Cuts.empty();
  if (cuts)
  {
    int k = CutAt(time);
    int cut = m_CutsNow.Cuts[(size_t)(k < 0 ? 0 : k)].Track;
    if (cut >= 0 && cut < (int)m_Tracks.size())
      track = cut;
  }
  std::vector<CatmullRomNode> const& nodes = m_Tracks[track].Nodes;
  clock = -1.f;
  if (cuts && nodes.size() == 1)
  {
    clock = nodes[0].TimeOfDay;
    return clock >= 0.f;
  }
  if (nodes.size() < 2)
    return false;
  double end = nodes.back().TimeStamp;
  if (time <= 0.0)
    clock = nodes.front().TimeOfDay;
  else if (time >= end)
    clock = nodes.back().TimeOfDay;
  else
  {
    unsigned int segment = 0;
    while (segment + 2 < nodes.size() && time >= nodes[segment + 1].TimeStamp)
      ++segment;
    if (!(nodes[segment + 1].TimeStamp > nodes[segment].TimeStamp))
      return false;
    CatmullRomNode const& n1 = nodes[segment];
    CatmullRomNode const& n2 = nodes[segment + 1];
    CatmullRomNode const& n0 = segment > 0 ? nodes[segment - 1] : n1;
    CatmullRomNode const& n3 = segment + 2 < nodes.size() ? nodes[segment + 2] : n2;
    clock = InterpolateNodes(n0, n1, n2, n3, time).TimeOfDay;
  }
  return clock >= 0.f;
}

int TrackPlayer::InsertNodes(std::vector<std::pair<double, XMFLOAT3>> const& inserts)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || inserts.empty() || nodes.size() < 2)
    return 0;
  // Made from the keyframes as they are, then put in together (one undo step)
  std::vector<CatmullRomNode> made;
  for (auto const& insert : inserts)
  {
    double time = insert.first;
    size_t i = 0;
    while (i + 2 < nodes.size() && time >= nodes[i + 1].TimeStamp)
      ++i;
    // Not on top of a keyframe, nor in a cut (Hold) or round a focus
    if (time - nodes[i].TimeStamp < MinInsertGap || nodes[i + 1].TimeStamp - time < MinInsertGap ||
        nodes[i].Interpolation == Interpolation_Hold)
      continue;
    CatmullRomNode node;
    if (!SampleAt(time, node))
      continue;
    node.Position = insert.second;
    node.TimeStamp = (float)time;
    node.Interpolation = nodes[i].Interpolation;
    node.TimeOfDayBackward = nodes[i].TimeOfDayBackward;
    node.Orbit = false;
    node.OrbitFocusSet = false;
    node.OrbitDistance = 0.f;
    made.push_back(node);
  }
  if (made.empty())
    return 0;
  PushUndo();
  for (CatmullRomNode const& node : made)
  {
    auto at = std::upper_bound(nodes.begin(), nodes.end(), node.TimeStamp,
      [](float t, CatmullRomNode const& n) { return t < n.TimeStamp; });
    if (at != nodes.begin() && at != nodes.end())
      ShortenHandlesForInsert(nodes, (size_t)(at - nodes.begin()) - 1, node.TimeStamp);
    nodes.insert(at, node);
  }
  FixRotationSigns(nodes);
  SyncShadow();
  return (int)made.size();
}

int TrackPlayer::GetPathPoints(XMFLOAT3* points, bool* breaks, int max, int perSegment, XMFLOAT3 const* focus,
  float baseYaw, bool* keys)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (perSegment < 1)
    perSegment = 1;
  int count = 0;
  bool cut = false;
  bool keyNext = false;   // (the next point is a keyframe's own: keys[])
  auto add = [&](XMVECTOR point)
  {
    if (count >= max)
      return;
    XMStoreFloat3(&points[count], point);
    breaks[count] = count == 0 || cut;
    if (keys)
      keys[count] = keyNext;
    cut = false;
    keyNext = false;
    ++count;
  };
  // Each segment as PlayForward plays it (its position only), orbit
  // keyframes round their points (or, without one, the focus where it is)
  for (size_t i = 0; i + 1 < nodes.size() && count < max; ++i)
  {
    CatmullRomNode const* p1 = &nodes[i];
    CatmullRomNode const* p2 = &nodes[i + 1];
    CatmullRomNode const* p0 = i > 0 ? &nodes[i - 1] : p1;
    CatmullRomNode const* p3 = i + 2 < nodes.size() ? &nodes[i + 2] : p2;
    CatmullRomNode live[4];
    LiveSegment(p0, p1, p2, p3, live, focus, baseYaw);
    CatmullRomNode const& n1 = *p1;
    CatmullRomNode const& n2 = *p2;
    CatmullRomNode const& n0 = *p0;
    CatmullRomNode const& n3 = *p3;
    XMVECTOR vPos1 = XMLoadFloat3(&n1.Position);
    XMVECTOR vPos2 = XMLoadFloat3(&n2.Position);
    CatmullRomNode orbit;
    keyNext = true;   // (each segment's first point: its keyframe)
    if (n1.Interpolation == Interpolation_Hold)
    {
      InterpolateOrbit(n0, n1, n2, n3, 0.f, orbit);
      add(orbit.Orbit && orbit.OrbitFocusSet ? OrbitPlaceOf(orbit) : vPos1);
      cut = true;
      continue;
    }
    // Handles set by hand can bend it more sharply: more points along it
    int steps = (n1.Handles || n2.Handles) ? perSegment * 3 : perSegment;
    for (int k = 0; k < steps; ++k)
    {
      float mu = (float)k / steps;
      InterpolateOrbit(n0, n1, n2, n3, mu, orbit);
      if (orbit.Orbit && orbit.OrbitFocusSet)
        add(OrbitPlaceOf(orbit));
      else if (n1.Interpolation == Interpolation_Linear)
        add(XMVectorLerp(vPos1, vPos2, mu));
      else
      {
        float s = (n1.Interpolation == Interpolation_EaseInOut) ? BezierEaseInOut(mu) : mu;
        add(CurvePosition(n0, n1, n2, n3, s));
      }
    }
  }
  if (!nodes.empty())
  {
    CatmullRomNode last = nodes.back();
    bool orbit = Placeable(last, focus);
    if (orbit)
      NormalizeOrbit(last, focus, baseYaw);
    keyNext = true;
    add(orbit ? OrbitPlaceOf(last) : XMLoadFloat3(&last.Position));
  }
  return count;
}

bool TrackPlayer::GetOrbitPivot(int index, XMFLOAT3 const* focus, float baseYaw, XMFLOAT3& pivot)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (index < 0 || index >= (int)nodes.size() || !Placeable(nodes[index], focus))
    return false;
  CatmullRomNode node = nodes[index];
  NormalizeOrbit(node, focus, baseYaw);
  pivot = node.OrbitFocus;
  return true;
}

bool TrackPlayer::GetKeyframePlace(int index, XMFLOAT3 const* focus, float baseYaw, XMFLOAT3& place)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (index < 0 || index >= (int)nodes.size())
    return false;
  CatmullRomNode node = nodes[index];
  if (Placeable(node, focus))
  {
    NormalizeOrbit(node, focus, baseYaw);
    PlaceRoundFocus(node);
  }
  place = node.Position;
  return true;
}

bool TrackPlayer::SegmentPivot(int index, XMFLOAT3 const* focus, float baseYaw, XMFLOAT3& pivot)
{
  // As LiveSegment takes it: its first end's point, else its second's
  return GetOrbitPivot(index, focus, baseYaw, pivot) || GetOrbitPivot(index + 1, focus, baseYaw, pivot);
}

int TrackPlayer::GetKeyframePoints(XMFLOAT3* points, int max, XMFLOAT3 const* focus, float baseYaw, bool* roundFocus,
  XMFLOAT4* rotations, float* fieldsOfView)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  int count = 0;
  for (size_t i = 0; i < nodes.size() && count < max; ++i)
  {
    // An orbit keyframe round its point (or, without one, the focus where it
    // is), with its view there (as it plays)
    CatmullRomNode const& node = nodes[i];
    bool orbit = Placeable(node, focus);
    if (roundFocus)
      roundFocus[count] = orbit;
    if (fieldsOfView)
      fieldsOfView[count] = node.FieldOfView;
    if (orbit)
    {
      CatmullRomNode placed = node;
      NormalizeOrbit(placed, focus, baseYaw);
      PlaceRoundFocus(placed);
      points[count] = placed.Position;
      if (rotations)
        rotations[count] = placed.Rotation;
    }
    else
    {
      points[count] = node.Position;
      if (rotations)
        rotations[count] = node.Rotation;
    }
    ++count;
  }
  return count;
}

bool TrackPlayer::SetOrbitKeyframePlace(int index, float yaw, float pitch, float distance, XMFLOAT3 const* focus,
  float baseYaw)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size() || !Placeable(nodes[index], focus) || !(distance > 0.f))
    return false;
  StepPathDrag();
  CatmullRomNode& node = nodes[index];
  // (one without a point of its own gets the focus where it is now, kept)
  NormalizeOrbit(node, focus, baseYaw);
  node.OrbitYaw = XMScalarModAngle(yaw);
  node.OrbitPitch = pitch;
  node.OrbitDistance = distance;
  // (its own view, OrbitView, stays: it turns with it round its point)
  PlaceRoundFocus(node);
  FixRotationSigns(nodes);
  SyncShadow();
  return true;
}

bool TrackPlayer::GetOrbitArch(int index, XMFLOAT3 const* focus, float baseYaw, XMFLOAT3& place, float& yaw,
  float& pitch, float& distance, XMFLOAT3& pivot)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (!IsOrbitSegment(index))
    return false;
  // The segment round its point as it plays (copies: see LiveSegment)
  CatmullRomNode const* p1 = &nodes[index];
  CatmullRomNode const* p2 = &nodes[index + 1];
  CatmullRomNode const* p0 = index > 0 ? &nodes[index - 1] : p1;
  CatmullRomNode const* p3 = index + 2 < (int)nodes.size() ? &nodes[index + 2] : p2;
  CatmullRomNode live[4];
  if (!LiveSegment(p0, p1, p2, p3, live, focus, baseYaw))
    return false;
  CatmullRomNode middle;
  InterpolateOrbit(*p0, *p1, *p2, *p3, 0.5f, middle);
  if (!middle.Orbit || !middle.OrbitFocusSet)
    return false;
  XMStoreFloat3(&place, OrbitPlaceOf(middle));
  // The plain arc's middle: the same with no rise and no bulge (a first
  // keyframe standing in for a missing one before it stays the same one)
  CatmullRomNode plain = *p1;
  plain.OrbitLift = 0.f;
  plain.OrbitBulge = 0.f;
  CatmullRomNode flat;
  InterpolateOrbit(p0 == p1 ? plain : *p0, plain, *p2, *p3, 0.5f, flat);
  // (its heading from the world's, round its point there)
  yaw = flat.OrbitYaw;
  pitch = flat.OrbitPitch;
  distance = flat.OrbitDistance;
  pivot = flat.OrbitFocus;
  return true;
}

bool TrackPlayer::SetOrbitArch(int index, float lift, float bulge, XMFLOAT3 const* focus, float baseYaw,
  float minDistance, float maxPitch)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || !IsOrbitSegment(index))
    return false;
  CatmullRomNode const* p1 = &nodes[index];
  CatmullRomNode const* p2 = &nodes[index + 1];
  CatmullRomNode const* p0 = index > 0 ? &nodes[index - 1] : p1;
  CatmullRomNode const* p3 = index + 2 < (int)nodes.size() ? &nodes[index + 2] : p2;
  CatmullRomNode live[4];
  if (!LiveSegment(p0, p1, p2, p3, live, focus, baseYaw))
    return false;
  // Along the arc with a rise and bulge tried: the nearest it comes to the
  // focus and the furthest from level (the rise moves only the pitch, the
  // bulge only the distance)
  const int Steps = 32;
  auto extremes = [&](float tryLift, float tryBulge, float& nearest, float& steepest)
  {
    CatmullRomNode trial = *p1;
    trial.OrbitLift = tryLift;
    trial.OrbitBulge = tryBulge;
    nearest = 1e9f;
    steepest = 0.f;
    CatmullRomNode at;
    for (int k = 0; k <= Steps; ++k)
    {
      InterpolateOrbit(p0 == p1 ? trial : *p0, trial, *p2, *p3, (float)k / Steps, at);
      nearest = (std::min)(nearest, at.OrbitDistance);
      steepest = (std::max)(steepest, fabsf(at.OrbitPitch));
    }
  };
  // The plain arc's own: an end nearer or steeper than the limits keeps
  // that much allowed
  float plainNearest, plainSteepest;
  extremes(0.f, 0.f, plainNearest, plainSteepest);
  float least = (std::min)(minDistance, plainNearest);
  float most = (std::max)(maxPitch, plainSteepest);
  // Each eased back towards none (halving the gap 12 times) as far as needed
  float nearest, steepest;
  extremes(lift, 0.f, nearest, steepest);
  if (steepest > most)
  {
    float lo = 0.f, hi = 1.f;
    for (int i = 0; i < 12; ++i)
    {
      float mid = (lo + hi) * 0.5f;
      extremes(lift * mid, 0.f, nearest, steepest);
      (steepest > most ? hi : lo) = mid;
    }
    lift *= lo;
  }
  extremes(0.f, bulge, nearest, steepest);
  if (nearest < least)
  {
    float lo = 0.f, hi = 1.f;
    for (int i = 0; i < 12; ++i)
    {
      float mid = (lo + hi) * 0.5f;
      extremes(0.f, bulge * mid, nearest, steepest);
      (nearest < least ? hi : lo) = mid;
    }
    bulge *= lo;
  }
  StepPathDrag();
  nodes[index].OrbitLift = lift;
  nodes[index].OrbitBulge = bulge;
  SyncShadow();
  return true;
}

bool TrackPlayer::DeleteKeyframe(int index)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return false;
  PushUndo();
  nodes.erase(nodes.begin() + index);
  // (as the list's Delete: playback starts at 0, the first keyframe kept there)
  if (!nodes.empty())
  {
    float start = nodes[0].TimeStamp;
    for (CatmullRomNode& node : nodes)
      node.TimeStamp -= start;
  }
  FixRotationSigns(nodes);
  SyncShadow();
  util::log::Write("Track: keyframe %d deleted on the drawn path, remaining %d", index + 1, (int)nodes.size());
  return true;
}

bool TrackPlayer::ResetKeyframeHandles(int index)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size() || !nodes[index].Handles)
    return false;
  PushUndo();
  CatmullRomNode& node = nodes[index];
  node.Handles = false;
  node.HandlesFree = false;
  node.HandleIn = XMFLOAT3(0.f, 0.f, 0.f);
  node.HandleOut = XMFLOAT3(0.f, 0.f, 0.f);
  SyncShadow();
  return true;
}

bool TrackPlayer::TakePreviewHold(double& time)
{
  if (!m_PreviewHeld)
    return false;
  m_PreviewHeld = false;
  time = m_PreviewHeldTime;
  return true;
}

bool TrackPlayer::PreviewAt(double time, XMFLOAT3 const* focus, float baseYaw, XMFLOAT3& place, XMFLOAT4& rotation,
  float& fieldOfView)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.size() < 2)
    return false;
  // As PlayForward has it: an end keyframe as it is (an orbit one round its
  // point), else the segment there
  CatmullRomNode at;
  if (time <= 0.0 || time >= nodes.back().TimeStamp)
  {
    at = time <= 0.0 ? nodes.front() : nodes.back();
    at.Orbit = Placeable(at, focus);
    if (at.Orbit)
      NormalizeOrbit(at, focus, baseYaw);
  }
  else
  {
    unsigned int segment = 0;
    while (segment + 2 < nodes.size() && time >= nodes[segment + 1].TimeStamp)
      ++segment;
    at = InterpolateSegment(nodes, segment, time, focus, baseYaw);
  }
  // Round its point, looking at it with its own view on top (as
  // CameraManager places the camera; one that can't be placed, as kept)
  if (at.Orbit && at.OrbitFocusSet)
  {
    XMVECTOR direction = OrbitDirection(at.OrbitYaw, at.OrbitPitch);
    XMStoreFloat3(&place, XMLoadFloat3(&at.OrbitFocus) + direction * at.OrbitDistance);
    XMStoreFloat4(&rotation, OrbitViewAt(at, direction));
  }
  else
  {
    place = at.Position;
    rotation = at.Rotation;
  }
  fieldOfView = at.FieldOfView;
  return true;
}

void TrackPlayer::GoToKeyframe(int index, Camera& camera, XMFLOAT3 const* focus, float baseYaw)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return;
  CatmullRomNode node = nodes[index];
  if (Placeable(node, focus))
  {
    NormalizeOrbit(node, focus, baseYaw);
    PlaceRoundFocus(node);
  }
  camera.Position = node.Position;
  camera.Rotation = node.Rotation;
  camera.FieldOfView = node.FieldOfView;
  camera.MotionBlur = node.MotionBlur;
  if (m_LockTimeOfDay && node.TimeOfDay >= 0)
  {
    camera.TimeOfDay = node.TimeOfDay;
    g_mainHandle->GetVisualsManager()->SetTimeOfDay(node.TimeOfDay);
  }
}

bool TrackPlayer::FlattenOrbitArch(int index)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size() ||
      (nodes[index].OrbitLift == 0.f && nodes[index].OrbitBulge == 0.f))
    return false;
  PushUndo();
  nodes[index].OrbitLift = 0.f;
  nodes[index].OrbitBulge = 0.f;
  SyncShadow();
  return true;
}

void TrackPlayer::BeginPathDrag()
{
  m_PathDragging = true;
  m_PathDragStepped = false;
  m_PathDragTrack = m_SelectedTrack;
  m_PathDragBefore = m_Tracks[m_SelectedTrack].Nodes;
}

bool TrackPlayer::EndPathDrag()
{
  bool changed = m_PathDragging && m_PathDragStepped;
  m_PathDragging = false;
  m_PathDragStepped = false;
  m_PathDragBefore.clear();
  return changed;
}

void TrackPlayer::StepPathDrag()
{
  // Undone, redone or another track since the drag began: a drag from here
  if (!m_PathDragging || m_PathDragTrack != m_SelectedTrack)
    BeginPathDrag();
  if (m_PathDragStepped)
    return;
  m_Undo.push_back({ m_PathDragTrack, m_PathDragBefore, m_NextSerial++ });   // as they were before the drag
  if (m_Undo.size() > MaxUndoSteps)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_PathDragStepped = true;
}

bool TrackPlayer::SetKeyframePosition(int index, XMFLOAT3 const& position)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return false;
  StepPathDrag();
  nodes[index].Position = position;
  SyncShadow();
  return true;
}

bool TrackPlayer::GetKeyframeHandles(int index, bool hasFocus, XMFLOAT3& in, XMFLOAT3& out, bool& hasIn, bool& hasOut)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  hasIn = hasOut = false;
  if (index < 0 || index >= (int)nodes.size())
    return false;
  // A side's handle shapes the path where that segment curves (Smooth or
  // Ease in/out), moves, and isn't drawn round a point (an orbit keyframe at
  // either end that can be placed: its own point, or the focus)
  auto round = [&](CatmullRomNode const& n) { return IsOrbitKeyframe(n) && (n.OrbitFocusSet || hasFocus); };
  auto shapes = [&](size_t a)
  {
    CatmullRomNode const& n1 = nodes[a];
    CatmullRomNode const& n2 = nodes[a + 1];
    if (!CurvedInterpolation(n1.Interpolation) || !(n2.TimeStamp > n1.TimeStamp) || round(n1) || round(n2))
      return false;
    return XMVectorGetX(XMVector3Length(XMLoadFloat3(&n2.Position) - XMLoadFloat3(&n1.Position))) >= 1e-6f;
  };
  hasOut = index + 1 < (int)nodes.size() && shapes((size_t)index);
  hasIn = index > 0 && shapes((size_t)index - 1);
  CatmullRomNode const& node = nodes[index];
  XMFLOAT3 handleIn = node.HandleIn, handleOut = node.HandleOut;
  if (!node.Handles)
    AutomaticHandles(nodes, (size_t)index, handleIn, handleOut);
  XMStoreFloat3(&in, XMLoadFloat3(&node.Position) + XMLoadFloat3(&handleIn));
  XMStoreFloat3(&out, XMLoadFloat3(&node.Position) + XMLoadFloat3(&handleOut));
  return hasIn || hasOut;
}

bool TrackPlayer::SetKeyframeHandle(int index, bool out, XMFLOAT3 const& place)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return false;
  StepPathDrag();
  CatmullRomNode& node = nodes[index];
  // The first time: the handles its automatic curve has, so only the one
  // dragged changes it
  if (!node.Handles)
  {
    XMFLOAT3 in, outHandle;
    AutomaticHandles(nodes, (size_t)index, in, outHandle);
    node.HandleIn = in;
    node.HandleOut = outHandle;
    node.Handles = true;
  }
  XMVECTOR offset = XMLoadFloat3(&place) - XMLoadFloat3(&node.Position);
  XMStoreFloat3(out ? &node.HandleOut : &node.HandleIn, offset);
  // The other one in line with it, its own length kept, so the path goes
  // smoothly through the keyframe (unless they're free: a corner)
  if (!node.HandlesFree)
  {
    XMFLOAT3& other = out ? node.HandleIn : node.HandleOut;
    float length = XMVectorGetX(XMVector3Length(XMLoadFloat3(&other)));
    float dragged = XMVectorGetX(XMVector3Length(offset));
    if (dragged > 1e-4f)
      XMStoreFloat3(&other, offset * (-length / dragged));
  }
  SyncShadow();
  return true;
}

int TrackPlayer::GetPickedKeyframe()
{
  // Another track, or keyframes added or deleted since: none (the number
  // would be another keyframe's now)
  if (m_PickedTrack != m_SelectedTrack || m_PickedCount != (int)m_Tracks[m_SelectedTrack].Nodes.size() ||
      m_PickedKeyframe >= m_PickedCount)
    return -1;
  return m_PickedKeyframe;
}

void TrackPlayer::PickKeyframe(int index)
{
  if (index >= 0 && index != GetPickedKeyframe())
    m_OpenPicked = index;
  m_PickedKeyframe = index;
  m_PickedTrack = m_SelectedTrack;
  m_PickedCount = (int)m_Tracks[m_SelectedTrack].Nodes.size();
}

bool TrackPlayer::TakeOrbitRequest(OrbitRequest& request)
{
  if (m_OrbitRequests.empty())
    return false;
  request = m_OrbitRequests.front();
  m_OrbitRequests.erase(m_OrbitRequests.begin());
  return true;
}

bool TrackPlayer::IsOrbitSegment(int index)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (index < 0 || index + 1 >= (int)nodes.size())
    return false;
  CatmullRomNode const& n1 = nodes[index];
  CatmullRomNode const& n2 = nodes[index + 1];
  return (IsOrbitKeyframe(n1) || IsOrbitKeyframe(n2)) && n1.Interpolation != Interpolation_Hold &&
    n2.TimeStamp > n1.TimeStamp;
}

bool TrackPlayer::SetOrbitPlace(int index, float yaw, float pitch, float distance, XMFLOAT3 const& pivot)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return false;
  CatmullRomNode& node = nodes[index];
  node.Orbit = true;
  // (round the focus where it is now, kept: see CatmullRomNode::OrbitFocus)
  node.OrbitFocus = pivot;
  node.OrbitFocusSet = true;
  node.OrbitYaw = yaw;
  node.OrbitPitch = pitch;
  node.OrbitDistance = distance;
  // Its own view kept: the turn from looking at its point there to it, so
  // OrbitViewAt gives its rotation back (view = OrbitView * looking at it)
  XMVECTOR look = LookAtFocus(OrbitDirection(yaw, pitch));
  XMVECTOR own = XMQuaternionNormalize(XMLoadFloat4(&node.Rotation));
  XMStoreFloat4(&node.OrbitView, XMQuaternionNormalize(XMQuaternionMultiply(own, XMQuaternionInverse(look))));
  SyncShadow();   // part of the tick's undo step
  return true;
}

void TrackPlayer::UntickOrbit(int index)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return;
  nodes[index].Orbit = false;
  SyncShadow();
}

float TrackPlayer::PathSweep(int index, XMFLOAT3 const& focus)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (index < 0 || index + 1 >= (int)nodes.size())
    return 0.f;
  SegmentNodes segment = Segment(nodes, index);
  // The angle round the focus' upright line, summed in small steps along the
  // path as it would go between the two places (its shape: an eased one's
  // eased time makes no difference to where it goes)
  float sweep = 0.f, last = 0.f;
  bool hasLast = false;
  for (int k = 0; k <= 64; ++k)
  {
    float mu = k / 64.f;
    XMVECTOR place;
    if (segment.n1.Interpolation == Interpolation_Hold)
      place = XMLoadFloat3(&segment.n1.Position);
    else if (segment.n1.Interpolation == Interpolation_Linear)
      place = XMVectorLerp(XMLoadFloat3(&segment.n1.Position), XMLoadFloat3(&segment.n2.Position), mu);
    else
      place = CurvePosition(segment.n0, segment.n1, segment.n2, segment.n3, mu);
    XMFLOAT3 at;
    XMStoreFloat3(&at, place);
    float dx = at.x - focus.x, dz = at.z - focus.z;
    if (dx * dx + dz * dz < 1e-6f)
      continue;   // right over or under it: no way round
    float angle = atan2f(dx, dz);   // as OrbitYaw is measured (CameraManager::OrbitFocus)
    if (hasLast)
      sweep += XMScalarModAngle(angle - last);
    last = angle;
    hasLast = true;
  }
  return sweep;
}

float TrackPlayer::OrbitStepWith(int index, int way, int turns, XMFLOAT3 const* focus, float baseYaw)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (index < 0 || index + 1 >= (int)nodes.size())
    return 0.f;
  // An end that isn't an orbit keyframe: where it is round the other's point
  CatmullRomNode const* p1 = &nodes[index];
  CatmullRomNode const* p2 = &nodes[index + 1];
  CatmullRomNode const* p0 = index > 0 ? &nodes[index - 1] : p1;
  CatmullRomNode const* p3 = index + 2 < (int)nodes.size() ? &nodes[index + 2] : p2;
  CatmullRomNode live[4];
  LiveSegment(p0, p1, p2, p3, live, focus, baseYaw);
  CatmullRomNode n1 = *p1;
  n1.OrbitWay = way;
  n1.OrbitTurns = turns;
  return OrbitStep(n1, *p2);
}

int TrackPlayer::OrbitArcPoints(int index, int way, int turns, float lift, XMFLOAT3 const* focus, float baseYaw,
  XMFLOAT3* points, int max)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (max < 2 || !IsOrbitSegment(index))
    return 0;
  // The segment as it would be with that way, round its point as it plays
  // (copies: see LiveSegment), its first keyframe with the way tried
  CatmullRomNode const* p1 = &nodes[index];
  CatmullRomNode const* p2 = &nodes[index + 1];
  CatmullRomNode const* n0 = index > 0 ? &nodes[index - 1] : p1;
  CatmullRomNode const* n3 = index + 2 < (int)nodes.size() ? &nodes[index + 2] : p2;
  CatmullRomNode live[4];
  if (!LiveSegment(n0, p1, p2, n3, live, focus, baseYaw))
    return 0;
  CatmullRomNode& n1 = live[1];   // p1 is it
  n1.OrbitWay = way;
  n1.OrbitTurns = turns;
  n1.OrbitLift = lift;
  CatmullRomNode const& n2 = *p2;
  // About one point every 0.75 m along it (its length from the ends' and the
  // lift's), at least 8 steps
  float distance = (n1.OrbitDistance + n2.OrbitDistance) * 0.5f;
  float pitch = (n1.OrbitPitch + n2.OrbitPitch) * 0.5f;
  float length = fabsf(OrbitStep(n1, n2)) * distance * cosf(pitch) + fabsf(n2.OrbitPitch - n1.OrbitPitch) * distance +
    2.f * fabsf(lift) * distance + fabsf(n2.OrbitDistance - n1.OrbitDistance) + 2.f * fabsf(n1.OrbitBulge);
  int steps = (int)ceilf(length / 0.75f);
  steps = steps < 8 ? 8 : (steps > max - 1 ? max - 1 : steps);
  CatmullRomNode orbit;
  for (int k = 0; k <= steps; ++k)
  {
    InterpolateOrbit(*n0, n1, n2, *n3, (float)k / steps, orbit);
    if (!orbit.Orbit || !orbit.OrbitFocusSet)
      return 0;
    XMStoreFloat3(&points[k], OrbitPlaceOf(orbit));
  }
  return steps + 1;
}

bool TrackPlayer::SetOrbitWay(int index, int way, int turns, float lift, bool ownStep)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return false;
  CatmullRomNode& node = nodes[index];
  if (node.OrbitWay == way && node.OrbitTurns == turns && node.OrbitLift == lift)
    return true;
  if (ownStep)
    PushUndo();
  node.OrbitWay = way;
  node.OrbitTurns = turns;
  node.OrbitLift = lift;
  SyncShadow();
  return true;
}

void TrackPlayer::SetOrbitNote(int index, std::string const& note)
{
  int count = (int)m_Tracks[m_SelectedTrack].Nodes.size();
  if (m_OrbitNotesTrack != m_SelectedTrack || m_OrbitNotesCount != count)
  {
    m_OrbitNotes.clear();
    m_OrbitNotesTrack = m_SelectedTrack;
    m_OrbitNotesCount = count;
  }
  m_OrbitNotes[index] = note;
}

void TrackPlayer::DrawSequenceUI(bool cameraEnabled)
{
  // A red bar like KEYFRAMES', with a tinted row for each shot (the shot
  // playing brighter), so it's as easy to find
  float fontSize = ImGui::GetFontSize();
  const ImVec4 red = ImGui::GetStyleColorVec4(ImGuiCol_Button);
  const ImVec4 redLight = ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered);
  const ImVec4 redBright = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
  auto withAlpha = [](ImVec4 color, float alpha) { color.w = alpha; return color; };

  ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
  char header[64];
  sprintf_s(header, "SHOT SEQUENCE    %d###ShotSequence", (int)m_Sequence.size());
  ImGui::PushStyleColor(ImGuiCol_Header, red);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, redLight);
  ImGui::PushStyleColor(ImGuiCol_HeaderActive, redBright);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, ImGui::GetStyle().FramePadding.y * 1.8f));
  bool open = ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_Framed);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(3);
  if (!open)
    return;

  ImGui::PushTextWrapPos(0.f);
  ImGui::TextDisabled(m_Sequence.empty()
    ? "No shots yet. Add a shot, then pick its track from its list. The tracks play one after the other, cutting "
      "from each to the next; a replay playing along with the track goes on through the cuts."
    : "The tracks play one after the other, cutting from each to the next. A replay playing along with the track "
      "goes on through the cuts.");
  ImGui::PopTextWrapPos();
  int moveFrom = -1, moveTo = -1, removeAt = -1;
  for (size_t k = 0; k < m_Sequence.size(); ++k)
  {
    ImGui::PushID((int)k);
    int track = m_Sequence[k];
    bool valid = track >= 0 && track < (int)m_Tracks.size();
    std::vector<CatmullRomNode> const* shot = valid ? &m_Tracks[track].Nodes : nullptr;
    bool playingThis = IsSequencePlaying() && k == m_SequencePos;

    // The row's tint, as a keyframe's (drawn here: a framed tree row would
    // show an arrow, and a shot has nothing to open)
    ImVec2 rowMin = ImGui::GetCursorScreenPos();
    ImVec2 rowMax(rowMin.x + ImGui::GetContentRegionAvailWidth(), rowMin.y + ImGui::GetFrameHeight());
    if (ImGui::IsRectVisible(rowMin, rowMax))
      ImGui::GetWindowDrawList()->AddRectFilled(rowMin, rowMax,
      ImGui::GetColorU32(playingThis ? withAlpha(redBright, 0.9f) : withAlpha(red, 0.35f)), ImGui::GetStyle().FrameRounding);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().FramePadding.x);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%sShot %d", playingThis ? "> " : "", (int)k + 1);

    // Its track, picked from the list (while nothing plays), and its length;
    // the list at the same place on every row (from the row's start, past "> Shot 10")
    ImGui::SameLine(rowMin.x - ImGui::GetWindowPos().x + ImGui::GetScrollX() + fontSize * 6.f);
    if (!m_IsPlaying)
    {
      int choice = valid ? track : -1;
      ImGui::PushItemWidth(fontSize * 9.f);
      if (ImGui::Combo("##ShotTrack", &choice, m_TrackNames.data(), (int)m_TrackNames.size()) && choice >= 0 &&
          choice < (int)m_Tracks.size())
        m_Sequence[k] = choice;
      ImGui::PopItemWidth();
    }
    else
      ImGui::TextUnformatted(valid ? m_Tracks[track].Name.c_str() : "(a deleted track)");
    ImGui::SameLine();
    if (!valid)
      ImGui::TextDisabled("skipped");
    else if (shot->size() < 2)
      ImGui::TextDisabled("skipped: fewer than 2 keyframes");
    else
      ImGui::TextDisabled("%.1f s", shot->back().TimeStamp);

    // Move up / down and remove, at the row's right end, as a keyframe's arrows
    if (!m_IsPlaying)
    {
      float arrowSize = ImGui::GetFrameHeight();
      ImGui::SameLine(ImGui::GetWindowContentRegionMax().x + ImGui::GetScrollX() - arrowSize * 3.f);
      if (ImGui::MoveArrowButton("##Up", ImGuiDir_Up, k > 0))
      {
        moveFrom = (int)k;
        moveTo = (int)k - 1;
      }
      ImGui::SameLine(0.f, 0.f);
      if (ImGui::MoveArrowButton("##Down", ImGuiDir_Down, k + 1 < m_Sequence.size()))
      {
        moveFrom = (int)k;
        moveTo = (int)k + 1;
      }
      ImGui::SameLine(0.f, 0.f);
      if (ImGui::Button("x##RemoveShot", ImVec2(arrowSize, arrowSize)))
        removeAt = (int)k;
      ImGui::ItemTooltip("Takes this shot out of the sequence (the track stays).");
    }
    ImGui::PopID();
  }
  if (moveFrom >= 0 && moveTo >= 0 && moveTo < (int)m_Sequence.size())
    std::swap(m_Sequence[moveFrom], m_Sequence[moveTo]);
  else if (removeAt >= 0)
    m_Sequence.erase(m_Sequence.begin() + removeAt);

  if (!m_IsPlaying)
  {
    // The next track after the last shot's (round to the first after the
    // last track); the first track for the first shot
    if (ImGui::Button("Add a shot"))
    {
      int next = 0;
      if (!m_Sequence.empty() && m_Sequence.back() >= 0 && m_Sequence.back() < (int)m_Tracks.size())
        next = (m_Sequence.back() + 1) % (int)m_Tracks.size();
      m_Sequence.push_back(next);
    }
    ImGui::ItemTooltip("Adds a shot with the next track after the last shot's. Pick another track for any shot from "
      "its list (a track can be in it more than once).");
    if (!m_Sequence.empty())
    {
      ImGui::SameLine();
      if (ImGui::ConfirmButton("Clear##Sequence"))
        m_Sequence.clear();
    }
  }
  if (cameraEnabled && !m_Sequence.empty())
  {
    if (ImGui::Button(IsSequencePlaying() ? "Stop the sequence" : (m_IsPlaying ? "Stop the track" : "Play the sequence")))
      PlaySequence();
    ImGui::SameLine();
  }
  ImGui::Checkbox("The play key plays the sequence", &m_SequenceOnKey);
  ImGui::HelpMarker("With this ticked (and shots in the sequence), the track's play key plays the whole sequence "
    "instead of the camera edited in the Timeline.");
  ImGui::TreePop();
}

void TrackPlayer::CreateTrack()
{
  if (m_IsPlaying) return;

  m_Tracks.emplace_back("Track #" + std::to_string(m_RunningId++));
  m_SelectedTrack = (int)m_Tracks.size() - 1;

  UpdateNameList();
}

void TrackPlayer::DeleteTrack()
{
  if (m_IsPlaying || m_Tracks.size() <= 1) return;
  int deleted = m_SelectedTrack;
  m_Tracks.erase(m_Tracks.begin() + m_SelectedTrack);
  if (m_SelectedTrack >= (int)m_Tracks.size())
    m_SelectedTrack -= 1;
  // The other tracks' places moved: the steps can't be undone any more, and
  // the sequence's shots of it go
  m_Undo.clear();
  m_Redo.clear();
  m_ShadowTrack = -1;
  for (size_t k = 0; k < m_Sequence.size();)
  {
    if (m_Sequence[k] == deleted)
      m_Sequence.erase(m_Sequence.begin() + k);
    else
    {
      if (m_Sequence[k] > deleted)
        --m_Sequence[k];
      ++k;
    }
  }
  // Its camera cuts go: the cut before runs on over their time; a first cut's start goes to the next one
  std::vector<track_files::Cut>& cuts = m_CutsNow.Cuts;
  for (size_t k = 0; k < cuts.size();)
  {
    if (cuts[k].Track == deleted)
    {
      if (k == 0 && cuts.size() > 1)
        cuts[1].Start = cuts[0].Start;
      cuts.erase(cuts.begin() + k);
    }
    else
    {
      if (cuts[k].Track > deleted)
        --cuts[k].Track;
      ++k;
    }
  }
  // (as the rules want them: past MaxTime a cut may now have to move back, and the end with it)
  track_files::Notes notes;
  track_files::SanitizeCuts(m_CutsNow.Row, m_CutsNow.On, m_CutsNow.Cuts, m_CutsNow.End, (int)m_Tracks.size(), notes);

  UpdateNameList();
}

void TrackPlayer::UpdateNameList()
{
  // Must be rebuilt whenever m_Tracks changes, the strings can move
  m_TrackNames.clear();
  for (auto& track : m_Tracks)
    m_TrackNames.push_back(track.Name.c_str());
}

// ---- Save / Save as / Load and the autosave (TrackFiles.cpp; 2026-11-30, Research_Sequencer_UX_2026-11-30.md Phase 0:
// camera tracks lived in memory only before and were lost when the game closed)

namespace
{
  // Two cuts states the same, to the bit (a load or an autosave compares them)
  bool SameCuts(bool row, bool on, std::vector<track_files::Cut> const& cuts, float end, TrackPlayer::CutsState const& b)
  {
    if (row != b.Row || on != b.On || cuts.size() != b.Cuts.size() || std::memcmp(&end, &b.End, sizeof(float)) != 0)
      return false;
    for (size_t k = 0; k < cuts.size(); ++k)
      if (cuts[k].Track != b.Cuts[k].Track || std::memcmp(&cuts[k].Start, &b.Cuts[k].Start, sizeof(float)) != 0)
        return false;
    return true;
  }
}

std::shared_ptr<track_files::File> TrackPlayer::MakeFile(std::vector<pose_keys::File>* characters)
{
  auto file = std::make_shared<track_files::File>();
  if (characters)
    file->Characters = std::move(*characters);
  else
  {
    std::vector<int> ids;
    pose_editor::TimelineCharacters(file->Characters, false, &ids);
    m_MadeHolds.clear();
    for (size_t i = 0; i < file->Characters.size(); ++i)
      m_MadeHolds.push_back({ file->Characters[i].Label, ids[i] });
  }
  file->Tracks.reserve(m_Tracks.size());
  for (CameraTrack const& track : m_Tracks)
  {
    track_files::Track saved;
    saved.Name = track.Name;
    saved.Nodes = track.Nodes;
    file->Tracks.push_back(std::move(saved));
  }
  for (int shot : m_Sequence)
    if (shot >= 0 && shot < (int)m_Tracks.size())
      file->Shots.push_back(shot);
  file->Selected = m_SelectedTrack;
  track_files::Options& o = file->Opts;
  o.LockRotation = m_LockRotation;
  o.LockFieldOfView = m_LockFieldOfView;
  o.LockMotionBlur = m_LockMotionBlur;
  o.LockTimeOfDay = m_LockTimeOfDay;
  o.LockShake = m_LockShake;
  o.LockGameSpeed = m_LockGameSpeed;
  o.PlaybackSpeed = m_PlaybackSpeed;
  o.DefaultDuration = m_DefaultDuration;
  o.DefaultInterpolation = m_DefaultInterpolation;
  o.SequenceOnKey = m_SequenceOnKey;
  file->HasOptions = true;
  file->CutsRow = m_CutsNow.Row;
  file->CutsOn = m_CutsNow.On;
  file->Cuts = m_CutsNow.Cuts;
  file->CutsEnd = m_CutsNow.End;
  file->LooksRow = m_LooksNow.Row;
  file->LooksOn = m_LooksNow.On;
  file->Looks = m_LooksNow.Sections;
  file->Lights = m_LightsNow.Lights;
  return file;
}

std::string TrackPlayer::SaveWouldLose() const
{
  std::string names;
  for (FileCharacter const& held : m_SaveHolds)
  {
    bool here = false;
    for (FileCharacter const& now : m_MadeHolds)
      here = here || (held.Id != 0 && held.Id == now.Id);
    if (!here)
      names += (names.empty() ? "" : ", ") + (held.Label.empty() ? std::string("one with no name") : held.Label);
  }
  if (names.empty())
    return names;
  return track_files::FileNameOf(m_SaveTarget) + " also holds work that isn't on a posed character now (" + names +
    "): saving into it would lose that, so Save asks for another file. To put it back: pose them, then the "
    "Timeline window's Load > Only the posed characters (puts the file's others back too).";
}

void TrackPlayer::SaveFileLoaded(std::wstring const& path, std::vector<pose_keys::File> const& characters,
  std::vector<int> const& ids)
{
  if (_wcsicmp(path.c_str(), m_SaveTarget.c_str()) != 0)
    return;
  std::vector<FileCharacter> holds;
  for (size_t i = 0; i < characters.size(); ++i)
  {
    FileCharacter one{ characters[i].Label, ids[i] };
    // (not put on anyone: whoever held it before may still)
    if (ids[i] == 0 && i < m_SaveHolds.size() && m_SaveHolds[i].Label == one.Label &&
      std::find(ids.begin(), ids.end(), m_SaveHolds[i].Id) == ids.end())
      one.Id = m_SaveHolds[i].Id;
    holds.push_back(one);
  }
  m_SaveHolds.swap(holds);
}

bool TrackPlayer::SameAsFile(track_files::File const& file)
{
  if (file.Tracks.size() != m_Tracks.size() || file.Selected != m_SelectedTrack)
    return false;
  for (size_t t = 0; t < m_Tracks.size(); ++t)
    if (file.Tracks[t].Name != m_Tracks[t].Name || !SameNodes(file.Tracks[t].Nodes, m_Tracks[t].Nodes))
      return false;
  std::vector<int> shots;
  for (int shot : m_Sequence)
    if (shot >= 0 && shot < (int)m_Tracks.size())
      shots.push_back(shot);
  track_files::Options const& o = file.Opts;
  return shots == file.Shots && o.LockRotation == m_LockRotation && o.LockFieldOfView == m_LockFieldOfView &&
    o.LockMotionBlur == m_LockMotionBlur && o.LockTimeOfDay == m_LockTimeOfDay && o.LockShake == m_LockShake &&
    o.LockGameSpeed == m_LockGameSpeed && o.PlaybackSpeed == m_PlaybackSpeed &&
    o.DefaultDuration == m_DefaultDuration && o.DefaultInterpolation == m_DefaultInterpolation &&
    o.SequenceOnKey == m_SequenceOnKey && SameCuts(file.CutsRow, file.CutsOn, file.Cuts, file.CutsEnd, m_CutsNow) &&
    file.LooksRow == m_LooksNow.Row && file.LooksOn == m_LooksNow.On &&
    looks::SameSections(file.Looks, m_LooksNow.Sections) && tl_lights::SameLights(file.Lights, m_LightsNow.Lights, false);
}

void TrackPlayer::AutosaveTick()
{
  // A save's answer here too (the game thread, menu or no menu): a file picked by Save as is saved at once, even when
  // the CAMERA tab isn't drawn then (the review, 2026-11-30: picked behind the game with the menu closed, it waited,
  // and was lost at quitting). Tracks read wait for the menu (a load's answer needs it: TakeFileAnswer).
  track_files::Answer answer;
  if (track_files::TakeAnswer(answer, false))
    HandleFileAnswer(answer);

  bool ok = false;
  std::string name, error;
  if (track_files::TakeAutosaveResult(ok, name, error))
  {
    if (!ok)
    {
      m_AutosaveLast.reset();   // (tried again at the next check)
      if (!m_AutosaveFailing || error != m_AutosaveError)
        util::log::Warning("Camera tracks: the autosave couldn't be written: %s", error.c_str());
      m_AutosaveFailing = true;
      m_AutosaveError = error;
    }
    else
    {
      if (m_AutosaveFailing)
        util::log::Write("Camera tracks: the autosave was written again (%s)", name.c_str());
      else if (!m_AutosaveSaid)
        util::log::Write("Camera tracks: autosaved in Cinematic Tools\\Tracks\\%s (every %u s after a change; the "
          "autosaves of the newest %d game runs are kept, counting this one)", name.c_str(), AutosaveEveryMs / 1000,
          track_files::KeepAutosaves);
      m_AutosaveSaid = true;
      m_AutosaveFailing = false;
      m_AutosaveError.clear();
      m_AutosaveName = name;
    }
  }
  // (an earlier run's newest tracks found beside its autosave and recovered: said under the file buttons, on a line
  // of their own (not over what a Save or Load said), until the next Save or Load; Load named only for what it reads;
  // 0.4)
  std::string recovered;
  int loadable = 0, unloadable = 0;
  if (track_files::TakeRecovered(recovered, &loadable, &unloadable))
  {
    std::string where = loadable == 0 ? std::string(" (Cinematic Tools\\Tracks).") : unloadable == 0 ?
      std::string(". Load reads ") + (loadable == 1 ? "it" : "them") + " (Cinematic Tools\\Tracks)." :
      std::string(". Load reads the others (Cinematic Tools\\Tracks).");
    m_RecoveredNote += (m_RecoveredNote.empty() ? "" : " ") + std::string("What an earlier run's autosave left behind "
      "(it couldn't take the autosave's place then): ") + recovered + where;
  }
  unsigned long long now = GetTickCount64();
  if (now < m_AutosaveCheckAt)
    return;
  m_AutosaveCheckAt = now + AutosaveEveryMs;
  // (a failure: said in CT.log once a kind, its numbers aside; its last copy forgotten, so the next check tries again
  // even when the tracks go back to what it holds, as the write thread's failure does)
  auto fail = [&](std::string const& error)
  {
    auto kind = [](std::string const& text) { return text.substr(0, text.find('(')); };
    if (!m_AutosaveFailing || kind(error) != kind(m_AutosaveError))
      util::log::Warning("Camera tracks: the autosave couldn't be written: %s", error.c_str());
    m_AutosaveFailing = true;
    m_AutosaveError = error;
    m_AutosaveLast.reset();
  };
  // the posed characters with something on the Timeline, as a file holds them (copied under the pose's lock)
  std::vector<pose_keys::File> characters;
  try
  {
    pose_editor::TimelineCharacters(characters, true);
  }
  catch (std::exception const&)
  {
    fail("there wasn't the memory to copy the posed characters for it");
    return;
  }
  // (none with no keyframe and no posed character's animation: an empty start or a still)
  int keys = 0;
  for (CameraTrack const& track : m_Tracks)
    keys += (int)track.Nodes.size();
  // (keyframes at more than one time or a row's section, as the pose's own autosave; edited bones alone are a still)
  auto animated = [](pose_keys::File const& f)
  {
    double first = 1e300, last = -1e300;
    for (pose_keys::FileBone const& b : f.Bones)
      for (pose_keys::Key const& k : b.Keys)
      {
        first = (std::min)(first, k.Time);
        last = (std::max)(last, k.Time);
      }
    if (last - first > pose_keys::TimeEpsilon)
      return true;
    for (std::string const& line : f.Extra)
      if (line.compare(0, 12, "animsection ") == 0 || line.compare(0, 10, "animvoice ") == 0)
        return true;
    return false;
  };
  if (keys == 0 && std::none_of(characters.begin(), characters.end(), animated))
  {
    // (nothing left to autosave: a failure said before no longer stands)
    m_AutosaveFailing = false;
    m_AutosaveError.clear();
    return;
  }
  // Past what a file holds: no copy made and no thread started for a write sure to fail (said once; the review,
  // 2026-11-30)
  if ((int)m_Tracks.size() > track_files::MaxTracks || keys > track_files::MaxKeys)
  {
    char why[160];
    _snprintf_s(why, sizeof(why), _TRUNCATE, "there are more tracks or keyframes than a file holds (%d and %d; "
      "at most %d and %d)", (int)m_Tracks.size(), keys, track_files::MaxTracks, track_files::MaxKeys);
    fail(why);
    return;
  }
  // (the compare and the copy are made here, on the game thread: out of memory, it's said and tried again at the next
  // check)
  try
  {
    if (m_AutosaveLast && SameAsFile(*m_AutosaveLast) &&
      track_files::SameCharacters(m_AutosaveLast->Characters, characters))
      return;
    std::shared_ptr<track_files::File> file = MakeFile(&characters);
    if (track_files::Autosave(file))
      m_AutosaveLast = file;
  }
  catch (std::exception const&)
  {
    fail("there wasn't the memory to copy the tracks for it");
  }
}

bool TrackPlayer::IsUntouchedStart()
{
  if (m_Tracks.size() != 1 || !m_Tracks[0].Nodes.empty() || !m_Sequence.empty() || !m_Undo.empty() ||
      !m_Redo.empty() || m_CutsNow.Row || m_LooksNow.Row || !m_LightsNow.Lights.empty())
    return false;
  // (its own name, "Track #" and a number, nothing else: a renamed track is the user's)
  std::string const& name = m_Tracks[0].Name;
  if (name.size() <= 7 || name.compare(0, 7, "Track #") != 0)
    return false;
  for (size_t i = 7; i < name.size(); ++i)
    if (name[i] < '0' || name[i] > '9')
      return false;
  return true;
}

std::string TrackPlayer::UniqueTrackName(std::string const& name, std::set<std::string>& taken)
{
  std::string unique = name;
  for (int k = 2; taken.count(unique) && k < 100000; ++k)
  {
    char suffix[16];
    sprintf_s(suffix, " (%d)", k);
    // (within the Name box's 63 bytes, cut on a UTF-8 character's start)
    std::string base = name;
    size_t room = (size_t)track_files::MaxNameBytes - strlen(suffix);
    if (base.size() > room)
    {
      size_t end = room;
      while (end > 0 && ((unsigned char)base[end] & 0xC0) == 0x80)
        --end;
      base.resize(end);
    }
    unique = base + suffix;
  }
  taken.insert(unique);
  return unique;
}

bool TrackPlayer::AddFromFile(track_files::File& file, track_files::Notes const& notes, std::wstring const& path,
  std::string& said)
{
  char text[512];
  bool replace = IsUntouchedStart();
  int keysNow = 0;
  for (CameraTrack const& track : m_Tracks)
    keysNow += (int)track.Nodes.size();
  int keys = track_files::KeyCount(file);
  int tracksAfter = (replace ? 0 : (int)m_Tracks.size()) + (int)file.Tracks.size();
  int keysAfter = (replace ? 0 : keysNow) + keys;
  if (tracksAfter > track_files::MaxTracks || keysAfter > track_files::MaxKeys)
  {
    sprintf_s(text, "nothing was added: with it there would be %d tracks and %d keyframes (at most %d and %d)",
      tracksAfter, keysAfter, track_files::MaxTracks, track_files::MaxKeys);
    said = text;
    return false;
  }

  int first = replace ? 0 : (int)m_Tracks.size();
  if (replace)
  {
    m_Tracks.clear();
    m_Undo.clear();
    m_Redo.clear();
    m_PickedKeyframe = -1;
    m_PickedTrack = -1;
    m_OpenPicked = -1;
    m_OrbitNotes.clear();
    m_OrbitNotesTrack = -1;
    m_OrbitRequests.clear();
  }
  // The names: as saved when the file takes the start's place (the tools let tracks share a name: renamed, Save
  // would write other names into the file; the review, 2026-11-30); added after the user's, each made unique, counted
  // and said
  std::set<std::string> taken;
  for (CameraTrack const& track : m_Tracks)
    taken.insert(track.Name);
  std::set<std::string> const yours = taken;
  std::map<std::string, int> inFile;   // (the file's own names, how many times each)
  for (track_files::Track const& track : file.Tracks)
    ++inFile[track.Name];
  std::string added;
  // (renamed: a name one of the user's tracks has; one the file has twice or more; else one another track has, a name
  // this load gave)
  int renamedYours = 0, renamedFile = 0, renamedOther = 0;
  for (track_files::Track& track : file.Tracks)
  {
    std::string name = replace ? track.Name : UniqueTrackName(track.Name, taken);
    if (name != track.Name)
      ++(yours.count(track.Name) ? renamedYours : inFile[track.Name] > 1 ? renamedFile : renamedOther);
    m_Tracks.emplace_back(name);
    m_Tracks.back().Nodes = std::move(track.Nodes);
    FixRotationSigns(m_Tracks.back().Nodes);
    // (Track #N names: new tracks are numbered on after them)
    int number = 0;
    char rest = 0;
    if (sscanf_s(name.c_str(), "Track #%d%c", &number, &rest, 1) == 1 && number >= m_RunningId && number < 1000000)
      m_RunningId = number + 1;
    if (!replace && (m_Tracks.size() - (size_t)first) <= 3)
      added += (added.empty() ? "" : ", ") + name;
  }
  int shotsAdded = 0, shotsLeft = 0;
  for (int shot : file.Shots)
  {
    if ((int)m_Sequence.size() < track_files::MaxShots)
    {
      m_Sequence.push_back(first + shot);
      ++shotsAdded;
    }
    else
      ++shotsLeft;
  }
  // The file's camera cuts: taken when there are none here (added: one undo step); else yours stay, said
  bool cutsTaken = false, cutsLeft = false;
  if (file.CutsRow)
  {
    if (replace || !m_CutsNow.Row || m_CutsNow.Cuts.empty())
    {
      CutsState loaded;
      loaded.Row = true;
      loaded.On = file.CutsOn;
      for (track_files::Cut c : file.Cuts)
      {
        c.Track += first;
        loaded.Cuts.push_back(c);
      }
      loaded.End = file.CutsEnd;
      if (!replace)
      {
        m_Undo.push_back({ -1, {}, m_NextSerial++, true, m_CutsNow });
        if (m_Undo.size() > MaxUndoSteps)
          m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
      }
      m_CutsNow = std::move(loaded);
      cutsTaken = true;
    }
    else
      cutsLeft = true;
  }
  // Its Looks row likewise: taken when there's none here (in place of the start, no Looks row or an empty one); else
  // yours stays
  bool looksTaken = false, looksLeft = false;
  if (file.LooksRow)
  {
    if (replace || !m_LooksNow.Row || m_LooksNow.Sections.empty())
    {
      LooksState loaded;
      loaded.Row = true;
      loaded.On = file.LooksOn;
      loaded.Sections = file.Looks;
      if (!replace)
      {
        m_Undo.push_back(LooksStep(m_NextSerial++, m_LooksNow));
        if (m_Undo.size() > MaxUndoSteps)
          m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
      }
      m_LooksNow = std::move(loaded);
      looksTaken = true;
    }
    else
      looksLeft = true;
  }
  // Its lights: added after the Timeline's with new ids (in place of the start, the only ones), one undo step; past
  // MaxLights left out, its height fog too where the Timeline has one
  int lightsTaken = 0, lightsLeft = 0;
  bool fogLeft = false, fogTaken = false, fogFull = false;
  if (!file.Lights.empty())
  {
    LightsState loaded = m_LightsNow;
    for (tl_lights::Light l : file.Lights)
    {
      if (l.Type == tl_lights::Fog && tl_lights::FogIndex(loaded.Lights) >= 0)
      {
        fogLeft = true;
        continue;
      }
      if ((int)loaded.Lights.size() >= tl_lights::MaxLights)
      {
        ++lightsLeft;
        fogFull = fogFull || l.Type == tl_lights::Fog;
        continue;
      }
      l.Uid = m_LightsNextUid++;
      fogTaken = fogTaken || l.Type == tl_lights::Fog;
      loaded.Lights.push_back(std::move(l));
      ++lightsTaken;
    }
    if (lightsTaken > 0)
    {
      if (!replace)
      {
        m_Undo.push_back(LightsStep(m_NextSerial++, m_LightsNow));
        if (m_Undo.size() > MaxUndoSteps)
          m_Undo.erase(m_Undo.begin());
        m_Redo.clear();
      }
      m_LightsNow = std::move(loaded);
    }
  }
  // its posed characters, each on the posed one it names (one with something of its own keeps it, said)
  std::string charactersSaid;
  std::vector<int> charactersOn;
  int charactersPut = pose_editor::PutTimelineCharacters(file.Characters, false, charactersSaid, &charactersOn);
  if (replace)
  {
    // (a load in place of the start is the user's project now: its track picked; Save's file further down)
    m_SelectedTrack = file.Selected >= 0 && file.Selected < (int)m_Tracks.size() ? file.Selected : 0;
    m_CurrentTime = 0;
    m_CurrentNode = 0;
  }
  UpdateNameList();
  SyncShadow();

  int count = (int)file.Tracks.size();
  sprintf_s(text, "%d track%s (%d keyframe%s)", count, count == 1 ? "" : "s", keys, keys == 1 ? "" : "s");
  said = text;
  if (!replace)
    said += ", added after yours: " + added + (count > 3 ? ", ..." : "") + " (click one's row in the Timeline to edit it)";
  if (shotsAdded > 0)
  {
    sprintf_s(text, "; %d shot%s added to the shot sequence", shotsAdded, shotsAdded == 1 ? "" : "s");
    said += text;
  }
  if (shotsLeft > 0)
  {
    sprintf_s(text, "; %d shot%s left out (at most %d)", shotsLeft, shotsLeft == 1 ? "" : "s", track_files::MaxShots);
    said += text;
  }
  if (cutsTaken)
  {
    int cuts = (int)m_CutsNow.Cuts.size();
    sprintf_s(text, "; the Timeline's camera cuts (%d cut%s)", cuts, cuts == 1 ? "" : "s");
    said += text;
  }
  if (cutsLeft)
    said += "; its camera cuts weren't loaded (the Timeline's own kept)";
  if (looksTaken)
  {
    int sections = (int)m_LooksNow.Sections.size();
    sprintf_s(text, "; the Timeline's Looks row (%d section%s)", sections, sections == 1 ? "" : "s");
    said += text;
  }
  if (looksLeft)
    said += "; its Looks row wasn't loaded (the Timeline's own kept)";
  if (lightsTaken - (fogTaken ? 1 : 0) > 0)
  {
    int lights = lightsTaken - (fogTaken ? 1 : 0);
    sprintf_s(text, "; %d Timeline light%s%s", lights, lights == 1 ? "" : "s", replace ? "" : " added after yours");
    said += text;
  }
  if (fogTaken)
    said += "; its height fog";
  if (lightsLeft > 0)
  {
    sprintf_s(text, "; %d of its lights left out%s (the Timeline holds %d at most)", lightsLeft, !fogFull ? "" :
      lightsLeft == 1 ? ": its height fog" : ", its height fog one of them", tl_lights::MaxLights);
    said += text;
  }
  if (fogLeft)
    said += "; its height fog left out (the Timeline has one)";
  said += charactersSaid;
  if (notes.CharactersLeft > 0)
    said += "; " + std::to_string(notes.CharactersLeft) + (notes.CharactersLeft == 1 ? " posed character" :
      " posed characters") + " in it couldn't be read: " + notes.CharactersLeftWhy;

  // The Keyframe options as saved: set when the file takes the start's place (they're how its tracks play); with the
  // user's own tracks there, theirs are kept and the differences said
  bool optionKept = false;   // an option of the file's that couldn't be set (MECMP): saving would write it otherwise
  if (file.HasOptions)
  {
    track_files::Options const& o = file.Opts;
    std::string differ;
    bool mecmp = util::IsMecmpLoaded();
    auto option = [&](bool& mine, bool saved, char const* name, bool settable)
    {
      if (mine == saved)
        return;
      if (replace && settable)
        mine = saved;
      differ += differ.empty() ? "" : ", ";
      differ += name;
      differ += saved ? " on" : " off";
      if (replace && !settable)
      {
        differ += " (not set: MECMP syncs the time of day)";
        optionKept = true;
      }
    };
    bool gameSpeedWas = m_LockGameSpeed;
    option(m_LockRotation, o.LockRotation, "Rotation", true);
    option(m_LockFieldOfView, o.LockFieldOfView, "Field of view", true);
    option(m_LockMotionBlur, o.LockMotionBlur, "Motion blur", true);
    option(m_LockTimeOfDay, o.LockTimeOfDay, "Time of day", !mecmp);
    option(m_LockShake, o.LockShake, "Hand-held shake", true);
    option(m_LockGameSpeed, o.LockGameSpeed, "Game speed", true);
    option(m_SequenceOnKey, o.SequenceOnKey, "The play key plays the sequence", true);
    if (m_PlaybackSpeed != o.PlaybackSpeed)
    {
      sprintf_s(text, "%sPlayback speed %.2fx", differ.empty() ? "" : ", ", o.PlaybackSpeed);
      differ += text;
      if (replace)
        m_PlaybackSpeed = o.PlaybackSpeed;
    }
    if (m_DefaultDuration != o.DefaultDuration)
    {
      sprintf_s(text, "%sTime between new keyframes %.2f s", differ.empty() ? "" : ", ", o.DefaultDuration);
      differ += text;
      if (replace)
        m_DefaultDuration = o.DefaultDuration;
    }
    if (m_DefaultInterpolation != o.DefaultInterpolation)
    {
      differ += differ.empty() ? "" : ", ";
      differ += "New keyframes move ";
      differ += g_interpolationNames[o.DefaultInterpolation];
      if (replace)
        m_DefaultInterpolation = o.DefaultInterpolation;
    }
    if (m_LockGameSpeed != gameSpeedWas)
      g_mainHandle->OnConfigChanged();   // (kept in the config: CameraManager's TrackSetsGameSpeed)
    if (!differ.empty())
      said += (replace ? "; Keyframe options set as saved: " : "; it was saved with other Keyframe options (yours "
        "kept): ") + differ;
  }

  // What the read changed or skipped
  auto count2 = [&](int n, char const* one, char const* many)
  {
    if (n <= 0)
      return;
    sprintf_s(text, "; %d %s", n, n == 1 ? one : many);
    said += text;
  };
  count2(notes.ValuesFixed, "value out of range brought into range", "values out of range brought into range");
  count2(notes.TimesMoved, "keyframe moved to be 0.001 s after the one before",
    "keyframes moved to be 0.001 s after the ones before");
  count2(notes.TracksRebased, "track moved to start at 0 s", "tracks moved to start at 0 s");
  count2(notes.NamesCut, "name cut to fit 63 bytes", "names cut to fit 63 bytes");
  count2(renamedYours, "name made unique with a number (one of yours has it)",
    "names made unique with a number (yours have them)");
  count2(renamedFile, "name made unique with a number (the file has it twice)",
    "names made unique with a number (the file has them more than once)");
  count2(renamedOther, "name made unique with a number (another track has it)",
    "names made unique with a number (other tracks have them)");
  count2(notes.ShotsDropped, "shot left out (naming no track, or past 1000)",
    "shots left out (naming no track, or past 1000)");
  if (cutsTaken)
    count2(notes.CutsFixed, "fix to its camera cuts (a cut naming no track or past 1000 left out, one too near the one "
      "before moved after it, or a time brought into range)", "fixes to its camera cuts (cuts naming no track or past "
      "1000 left out, ones too near the one before moved after it, or times brought into range)");
  else if (!file.CutsRow)
    count2(notes.CutsFixed, "cut line left out (the file has no 'cuts' line)",
      "cut lines left out (the file has no 'cuts' line)");
  if (looksTaken)
    count2(notes.LooksFixed, "fix to its Looks row (a section past 1000 or a value twice left out, a value brought into "
      "range, or the sections or values put in order)", "fixes to its Looks row (sections past 1000 or values twice left "
      "out, values brought into range, or the sections or values put in order)");
  else if (!file.LooksRow)
    count2(notes.LooksFixed, "look line left out (the file has no 'looks' line)",
      "look lines left out (the file has no 'looks' line)");
  if (lightsTaken > 0 || lightsLeft == 0)
    count2(notes.LightsFixed, "fix to its lights (a light, key or value left out, brought into range or put in order)",
      "fixes to its lights (lights, keys or values left out, brought into range or put in order)");
  int unknown = notes.UnknownWords + notes.UnknownLines;
  count2(unknown, "thing this version doesn't know skipped (a later version's?)",
    "things this version doesn't know skipped (a later version's?)");

  // Save's file: the file loaded in place of the start, when saving into it changes nothing of it: not when the read
  // skipped something (a later version's), brought anything into range or moved it (a later version's wider ranges,
  // or a hand edit), an option couldn't be set (MECMP), or it's an autosave (the reviews, 2026-11-30): saving would
  // write those over the file. Then Save asks for a file, said.
  if (replace)
  {
    // and when a posed character of it wasn't put on (not posed now, its own kept, or unreadable): saving would
    // leave it out
    bool changed = unknown > 0 || notes.ValuesFixed > 0 || notes.TimesMoved > 0 || notes.TracksRebased > 0 ||
      notes.NamesCut > 0 || notes.ShotsDropped > 0 || shotsLeft > 0 || renamedYours + renamedFile + renamedOther > 0 ||
      notes.CutsFixed > 0 || notes.LooksFixed > 0 || notes.LightsFixed > 0 || lightsLeft > 0 ||
      notes.CharactersLeft > 0 || charactersPut < (int)file.Characters.size();
    bool autosave = track_files::IsAutosaveName(path);
    m_SaveTarget = !changed && !optionKept && !autosave ? path : std::wstring();
    if (autosave)
      said += "; Save asks for a file of your own (an autosave is never written by hand)";
    else if (changed || optionKept)
      said += "; Save asks for a file (saving into this one would change it: what's said above)";
  }
  SaveFileLoaded(path, file.Characters, charactersOn);
  return true;
}

bool TrackPlayer::AskFile(int kind, std::wstring const& path, bool charactersOnly)
{
  m_RecoveredNote.clear();   // (0.4: the recovered tracks' note stays until the next Save or Load)
  m_SaveWhy.clear();
  std::shared_ptr<track_files::File const> data;
  std::wstring into;
  if (kind == track_files::Kind_Save)
  {
    into = !path.empty() ? path : m_SaveTarget;
    if (into.empty())
      return false;
    try
    {
      data = MakeFile();
      if (path.empty())
        m_SaveWhy = SaveWouldLose();
    }
    catch (std::exception const&)
    {
      m_FileNote = "There wasn't the memory to copy the tracks for saving: nothing saved.";
      m_FileNoteIsError = true;
      return false;
    }
    if (!m_SaveWhy.empty())
    {
      kind = track_files::Kind_SaveAs;
      into.clear();
      data.reset();
    }
  }
  std::wstring folder, name;
  std::wstring const& known = !m_SaveTarget.empty() ? m_SaveTarget : m_LoadedFrom;
  size_t slash = known.find_last_of(L"\\/");
  if (slash != std::wstring::npos)
    folder = known.substr(0, slash);
  if (folder.empty())
    folder = track_files::TracksFolder();
  // The window's name: Save's file (saved by hand, or loaded in place of the start; never an autosave), else a new one
  if (kind == track_files::Kind_SaveAs)
  {
    size_t at = m_SaveTarget.find_last_of(L"\\/");
    if (!m_SaveTarget.empty() && !track_files::IsAutosaveName(m_SaveTarget))
    {
      name = at == std::wstring::npos ? m_SaveTarget : m_SaveTarget.substr(at + 1);
      // (another name, so Save's file isn't written over by just pressing Save in the window)
      size_t dot = name.find_last_of(L'.');
      if (!m_SaveWhy.empty())
        name.insert(dot == std::wstring::npos ? name.size() : dot, L" 2");
    }
    else
      name = L"camera tracks.camtracks";
  }
  if (!track_files::Ask(kind, folder, name, into, data))
  {
    m_SaveWhy.clear();
    m_FileNote = "That can't be done just now (a file is being saved or loaded already, or no thread could be made "
      "for it).";
    m_FileNoteIsError = true;
    return false;
  }
  if (kind == track_files::Kind_Save)
  {
    m_SavingHolds.swap(m_MadeHolds);
    m_FileNote = "Saving into " + track_files::FileNameOf(into) + "...";
    m_FileNoteIsError = false;
  }
  if (kind == track_files::Kind_Load)
    m_LoadCharactersOnly = charactersOnly;
  return true;
}

void TrackPlayer::TakeFileAnswer()
{
  // (tracks read wait while a track plays or something is held: a field, a dot on the drawn path)
  bool takeLoad = !m_IsPlaying && !m_PathDragging && !m_TimelineDrag && !ImGui::IsAnyItemActive();
  track_files::Answer answer;
  if (track_files::TakeAnswer(answer, takeLoad))
    HandleFileAnswer(answer);
}

void TrackPlayer::HandleFileAnswer(track_files::Answer& answer)
{
  // (the file's name alone: no one's folders in CT.log or the note; built as strings: a name or an error has no
  // fixed length, and sprintf_s ends the game on a text too long for its buffer)
  std::string name = track_files::FileNameOf(answer.Path);
  bool save = answer.Kind != track_files::Kind_Load;
  bool charactersOnly = !save && m_LoadCharactersOnly;   // (the next Load asks again)
  if (!save)
    m_LoadCharactersOnly = false;
  std::string what = save ? "saved" : "loaded";
  // (a failure is drawn orange under the buttons, as the autosave's: the review of 2026-11-30 found a failed Save in
  // the same grey as a done one)
  m_FileNoteIsError = !answer.Error.empty();
  if (!answer.Error.empty() && answer.Path.empty())
    m_FileNote = "Nothing was " + what + ": " + answer.Error + ".";
  else if (!answer.Error.empty())
  {
    m_FileNote = save ? "The tracks couldn't be saved in " + name + ": " + answer.Error + "." :
      name + " couldn't be loaded: " + answer.Error + ".";
    util::log::Warning(save ? "Camera tracks: couldn't be saved in %s: %s" : "Camera tracks: %s couldn't be loaded: %s",
      name.c_str(), answer.Error.c_str());
  }
  else if (answer.Path.empty())
    m_FileNote = "The file window was closed: nothing " + what + "." + (m_SaveWhy.empty() ? "" : " " + m_SaveWhy);
  else if (answer.Kind == track_files::Kind_SaveAs)
  {
    // The file picked: the tracks saved into it as they are now (not as they were when the window opened: they may
    // have changed meanwhile, the game goes on behind it)
    std::shared_ptr<track_files::File> data;
    try
    {
      data = MakeFile();
    }
    catch (std::exception const&)
    {
      data.reset();
    }
    if (!data)
    {
      m_FileNote = name + " was picked, but there wasn't the memory to copy the tracks for it: nothing saved.";
      m_FileNoteIsError = true;
    }
    else if (!track_files::Ask(track_files::Kind_Save, std::wstring(), std::wstring(), answer.Path, data))
    {
      m_FileNote = name + " was picked, but its saving couldn't be started (no thread for it): nothing saved.";
      m_FileNoteIsError = true;
    }
    else
    {
      m_SavingHolds.swap(m_MadeHolds);
      m_FileNote = "Saving into " + name + "...";
    }
  }
  else if (save)
  {
    char counts[160];
    sprintf_s(counts, "%d track%s (%d keyframe%s)", answer.Tracks, answer.Tracks == 1 ? "" : "s", answer.Keys,
      answer.Keys == 1 ? "" : "s");
    m_FileNote = std::string("Saved ") + counts;
    if (answer.Characters > 0)
      m_FileNote += " and " + std::to_string(answer.Characters) + (answer.Characters == 1 ? " posed character" :
        " posed characters");
    m_FileNote += " in " + name + ".";
    if (answer.Said.CharactersLeft > 0)
    {
      m_FileNote += " " + std::to_string(answer.Said.CharactersLeft) + (answer.Said.CharactersLeft == 1 ?
        " posed character left out: " : " posed characters left out: ") + answer.Said.CharactersLeftWhy + ".";
      m_FileNoteIsError = true;
    }
    int fixed = answer.Said.ValuesFixed + answer.Said.TimesMoved;
    if (fixed > 0)
    {
      sprintf_s(counts, " %d value%s out of range (typed past a slider's end?) %s saved within range.", fixed,
        fixed == 1 ? "" : "s", fixed == 1 ? "was" : "were");
      m_FileNote += counts;
    }
    if (answer.Said.ShotsDropped > 0)
    {
      sprintf_s(counts, " %d shot%s past %d left out.", answer.Said.ShotsDropped, answer.Said.ShotsDropped == 1 ? "" :
        "s", track_files::MaxShots);
      m_FileNote += counts;
    }
    if (answer.Said.NamesCut > 0)
    {
      sprintf_s(counts, " %d name%s cut to fit 63 bytes.", answer.Said.NamesCut, answer.Said.NamesCut == 1 ? "" : "s");
      m_FileNote += counts;
    }
    util::log::Write("Camera tracks: saved in %s (%d tracks, %d keyframes)", name.c_str(), answer.Tracks, answer.Keys);
    m_SaveTarget = answer.Path;
    m_SaveHolds.swap(m_SavingHolds);
  }
  else if (charactersOnly)
  {
    // the file's posed characters alone, each over what its character has (Undo puts it back)
    m_LoadedFrom = answer.Path;
    std::vector<pose_keys::File> const& characters = answer.Loaded.Characters;
    std::string said;
    std::vector<int> on;
    int put = pose_editor::PutTimelineCharacters(characters, true, said, &on);
    SaveFileLoaded(answer.Path, characters, on);
    if (characters.empty() && answer.Said.CharactersLeft == 0)
      m_FileNote = name + " holds no posed characters: nothing loaded.";
    else
      m_FileNote = name + ": " + (said.size() > 2 ? said.substr(2) : std::string("nothing loaded")) + ".";
    if (answer.Said.CharactersLeft > 0)
      m_FileNote += " " + std::to_string(answer.Said.CharactersLeft) + (answer.Said.CharactersLeft == 1 ?
        " posed character in it couldn't be read: " : " posed characters in it couldn't be read: ") +
        answer.Said.CharactersLeftWhy + ".";
    m_FileNoteIsError = put == 0;
    util::log::Write("Camera tracks: %s: the posed characters loaded (%d of %d)", name.c_str(), put,
      (int)characters.size());
  }
  else
  {
    std::string said;
    bool added = AddFromFile(answer.Loaded, answer.Said, answer.Path, said);
    if (added)
      m_LoadedFrom = answer.Path;
    m_FileNote = added ? "Loaded " + name + ": " + said + "." : name + " wasn't loaded: " + said + ".";
    m_FileNoteIsError = !added;
    util::log::Write("Camera tracks: %s %s: %s", added ? "loaded" : "not loaded", name.c_str(), said.c_str());
  }
}

void TrackPlayer::DrawFileRow()
{
  TakeFileAnswer();
  int busy = track_files::Busy();
  bool canAsk = busy < 0;
  bool canLoad = canAsk && !m_IsPlaying;
  if (ImGui::Button(timeline::IsOpen() ? "Close the Timeline###TimelineOpen" : "Open the Timeline###TimelineOpen",
      ImVec2(ImGui::GetFontSize() * 12.f, 0)))
    timeline::SetOpen(!timeline::IsOpen());
  ImGui::ItemTooltip("The Timeline window: the cameras with their keyframes and Properties, the camera cuts, the looks, "
    "the lights and the posed characters' animations and voices, on one time ruler.");

  float alpha = ImGui::GetStyle().Alpha * 0.4f;
  auto button = [&](char const* label, bool can)
  {
    // (faint while it can't be pressed, as Pause is; its push and pop round the one button)
    if (!can)
      ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    bool pressed = ImGui::Button(label) && can;
    if (!can)
      ImGui::PopStyleVar();
    return pressed;
  };

  // Save: into the file last saved by hand, named on the button; none yet: the file window, as Save as
  std::string target = m_SaveTarget.empty() ? std::string() : track_files::FileNameOf(m_SaveTarget);
  std::string shown = target;
  if (shown.size() > 28)
  {
    size_t end = 25;
    while (end > 0 && ((unsigned char)shown[end] & 0xC0) == 0x80)
      --end;
    shown = shown.substr(0, end) + "...";
  }
  // (a "##" in the name would end the label's shown part there: ImGui takes the rest as the id)
  for (size_t at = shown.find("##"); at != std::string::npos; at = shown.find("##", at + 2))
    shown.replace(at, 2, "# #");
  if (!shown.empty() && shown.back() == '#')
    shown += ' ';   // (else its last '#' and the id's "###" would make "##")
  std::string label = target.empty() ? std::string("Save...###SaveTrackFile") : "Save: " + shown + "###SaveTrackFile";
  if (button(label.c_str(), canAsk))
    AskFile(target.empty() ? track_files::Kind_SaveAs : track_files::Kind_Save);
  std::string tip = target.empty() ? std::string("Saves every track, the shot sequence, the Keyframe options, the "
    "Timeline's rows and each posed character's keyframes and rows in a file you pick (Cinematic Tools\\Tracks to "
    "start with).") : "Saves every track, the shot sequence, the Keyframe options, the Timeline's rows and each posed "
    "character's keyframes and rows into " + target + " again.";
  ImGui::ItemTooltip(tip.c_str());
  ImGui::SameLine();
  if (button("Save as...##TrackFile", canAsk))
    AskFile(track_files::Kind_SaveAs);
  ImGui::ItemTooltip("Saves every track, the shot sequence, the Keyframe options, the Timeline's rows and each posed "
    "character's keyframes and rows in a file you pick; Save writes into that file from then on.");
  ImGui::SameLine();
  if (button("Load...##TrackFile", canLoad))
    AskFile(track_files::Kind_Load);
  char loadTip[1024];
  sprintf_s(loadTip, "%sLoads a saved file's tracks with its shot sequence: in place of the empty first track when "
    "nothing else was made yet (then with the file's Keyframe options, and Save writes into it), else added after "
    "these. Its posed characters go on the posed ones they name, else on one with the same body (one with keyframes, "
    "edited bones or rows of its own keeps them; the Timeline window's Load can put them over).\n\nEvery %u s after a "
    "change the tracks are also kept by themselves in Cinematic Tools\\Tracks, a file for each run of the game "
    "(autosave <run> <date> <time>.camtracks; those of the newest %d runs are kept, counting this one).",
    m_IsPlaying ? "Stop the track to load tracks.\n\n" : "", AutosaveEveryMs / 1000, track_files::KeepAutosaves);
  ImGui::ItemTooltip(loadTip);

  ImGui::PushTextWrapPos(0.f);
  if (busy == track_files::Kind_Load && track_files::Answered())
    ImGui::TextDisabled("The file is read: its tracks are added once the track is stopped and nothing is being "
      "changed (a field, or a dot dragged).");
  else if (busy == track_files::Kind_Save)
    ImGui::TextDisabled("Saving...");
  else if (busy >= 0 && track_files::Working())
    ImGui::TextDisabled(busy == track_files::Kind_Load ? "Reading the file..." : "Saving...");
  else if (busy >= 0)
    ImGui::TextDisabled("%s%sThe file window is open: pick a file there (if it isn't in front, it's behind the game: "
      "Alt+Tab to it).", m_SaveWhy.c_str(), m_SaveWhy.empty() ? "" : " ");
  else if (!m_FileNote.empty() && m_FileNoteIsError)
    ImGui::TextColored(ImVec4(1.f, 0.6f, 0.2f, 1.f), "%s", m_FileNote.c_str());
  else if (!m_FileNote.empty())
    ImGui::TextDisabled("%s", m_FileNote.c_str());
  if (!m_RecoveredNote.empty())
    ImGui::TextDisabled("%s", m_RecoveredNote.c_str());
  if (m_AutosaveFailing)
    ImGui::TextColored(ImVec4(1.f, 0.6f, 0.2f, 1.f), "The autosave couldn't be written: %s.", m_AutosaveError.c_str());
  ImGui::PopTextWrapPos();
}

void TrackPlayer::TimelineFileState(FileState& state)
{
  TakeFileAnswer();
  state.Busy = track_files::Busy();
  state.Answered = track_files::Answered();
  state.Working = track_files::Working();
  state.Playing = m_IsPlaying;
  state.SaveName = m_SaveTarget.empty() ? std::string() : track_files::FileNameOf(m_SaveTarget);
  state.Note = m_FileNote;
  state.NoteIsError = m_FileNoteIsError;
}

// ---- The Timeline window's view and edits (TimelineWindow.cpp; 2026-11-30, Research_Sequencer_UX_2026-11-30.md
// Phase 1a)

void TrackPlayer::TimelineKeys(std::vector<TimelineKey>& keys, bool turns) const
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  keys.resize(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    CatmullRomNode const& n = nodes[i];
    float turn[3] = { 0.f, 0.f, 0.f };
    if (turns)
      QuaternionToAngles(n.Rotation, turn);
    keys[i] = { n.TimeStamp, n.FieldOfView, n.TimeOfDay, n.GameSpeed, n.Shake, n.MotionBlur, n.Interpolation, n.Orbit,
      { n.Position.x, n.Position.y, n.Position.z }, { turn[0], turn[1], turn[2] } };
  }
}

unsigned TrackPlayer::TimelineKeyAt(Camera const& camera, double time, bool after, int& index, bool& updated, bool add)
{
  index = -1;
  updated = false;
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || m_TimelineDrag)
    return 0;
  if (!(time > 0.0))
    time = 0.0;
  // The keyframe there: the nearest within g_minSegmentDuration, set from the view
  int at = -1;
  for (size_t i = 0; i < nodes.size() && !after; ++i)
  {
    double gap = fabs((double)nodes[i].TimeStamp - time);
    if (gap < g_minSegmentDuration && (at < 0 || gap < fabs((double)nodes[(size_t)at].TimeStamp - time)))
      at = (int)i;
  }
  if (at >= 0 && add)
  {
    after = true;
    at = -1;
  }
  if (at >= 0)
  {
    std::vector<CatmullRomNode> next = nodes;
    next[(size_t)at] = NodeSetFromCamera(nodes[(size_t)at], camera);
    FixRotationSigns(next);
    index = at;
    updated = true;
    if (SameNodes(next, nodes))
      return 0;
    PushUndo();
    unsigned serial = UndoTopSerial();
    nodes = std::move(next);
    SyncShadow();
    util::log::Write("Timeline: keyframe %d of %s set from the camera (%.2f s)", at + 1,
      m_Tracks[m_SelectedTrack].Name.c_str(), nodes[(size_t)at].TimeStamp);
    return serial;
  }
  // Else a new one there (an empty track's at 0 s; after: the time between new keyframes after the last)
  size_t keys = 0;
  for (CameraTrack const& track : m_Tracks)
    keys += track.Nodes.size();
  if (keys >= (size_t)track_files::MaxKeys)
    return 0;
  CatmullRomNode node = NodeFromCamera(camera);
  size_t place = nodes.size();
  if (nodes.empty())
    node.TimeStamp = 0.f;
  else if (after || time > (double)nodes.back().TimeStamp)
  {
    double t = after ? (double)nodes.back().TimeStamp + (std::max)((double)m_DefaultDuration,
      (double)g_minSegmentDuration) : time;
    node.TimeStamp = (float)t;
    // (no room as floats this late on)
    if (!std::isfinite(node.TimeStamp) || !(node.TimeStamp - nodes.back().TimeStamp >= g_minSegmentDuration * 0.5f))
      return 0;
  }
  else
  {
    place = (size_t)(std::upper_bound(nodes.begin(), nodes.end(), time, [](double t, CatmullRomNode const& n)
      { return t < (double)n.TimeStamp; }) - nodes.begin());
    node.TimeStamp = (float)time;
    // (before the first keyframe, or no room between two as floats: none)
    if (place == 0 || place >= nodes.size() || !(node.TimeStamp > nodes[place - 1].TimeStamp) ||
      !(node.TimeStamp < nodes[place].TimeStamp))
      return 0;
  }
  PushUndo();
  unsigned serial = UndoTopSerial();
  if (place > 0 && place < nodes.size())
    ShortenHandlesForInsert(nodes, place - 1, node.TimeStamp);
  nodes.insert(nodes.begin() + (std::ptrdiff_t)place, node);
  FixRotationSigns(nodes);
  // (the picked keyframe and its orbit notes may be other keyframes now)
  m_PickedKeyframe = -1;
  m_OrbitNotes.clear();
  m_OrbitNotesTrack = -1;
  SyncShadow();
  index = (int)place;
  util::log::Write("Timeline: keyframe %d of %s added at the camera's view (%.2f s), %d keyframes", (int)place + 1,
    m_Tracks[m_SelectedTrack].Name.c_str(), node.TimeStamp, (int)nodes.size());
  return serial;
}

bool TrackPlayer::NodeAtTime(double time, bool keys, CatmullRomNode& node, int& key, bool& round) const
{
  key = -1;
  round = false;
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (nodes.empty())
    return false;
  if (!(time > 0.0))
    time = 0.0;
  XMFLOAT3 const* focus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
  for (size_t i = 0; i < nodes.size() && keys; ++i)
  {
    double gap = fabs((double)nodes[i].TimeStamp - time);
    if (gap < g_minSegmentDuration && (key < 0 || gap < fabs((double)nodes[(size_t)key].TimeStamp - time)))
      key = (int)i;
  }
  size_t segment = 0;
  while (segment + 2 < nodes.size() && time >= nodes[segment + 1].TimeStamp)
    ++segment;
  bool end = key >= 0 || nodes.size() < 2 || time >= nodes.back().TimeStamp || time <= nodes.front().TimeStamp ||
    !(nodes[segment + 1].TimeStamp > nodes[segment].TimeStamp);
  bool hold = !end && nodes[segment].Interpolation == Interpolation_Hold;
  if (end || hold)
  {
    node = key >= 0 ? nodes[(size_t)key] : hold ? nodes[segment] : time >= nodes.back().TimeStamp ? nodes.back() :
      nodes.front();
    if (Placeable(node, focus))
    {
      NormalizeOrbit(node, focus, m_LiveBaseYaw);
      PlaceRoundFocus(node);
    }
    if (hold)
    {
      CatmullRomNode at = InterpolateSegment(nodes, (unsigned int)segment, time, focus, m_LiveBaseYaw);
      node.TimeOfDay = at.TimeOfDay;
      node.GameSpeed = at.GameSpeed;
      node.Shake = at.Shake;
    }
    return true;
  }
  node = InterpolateSegment(nodes, (unsigned int)segment, time, focus, m_LiveBaseYaw);
  if (node.Orbit && node.OrbitFocusSet)
    PlaceRoundFocus(node);
  node.Interpolation = nodes[segment].Interpolation;
  node.TimeOfDayBackward = nodes[segment].TimeOfDayBackward;
  round = IsOrbitKeyframe(nodes[segment]) || IsOrbitKeyframe(nodes[segment + 1]);
  return true;
}

void TrackPlayer::TimelineValuesAt(double time, TimelineValues& values) const
{
  values = TimelineValues();
  CatmullRomNode node;
  bool round = false;
  values.Any = NodeAtTime(time, !m_IsPlaying, node, values.Key, round);
  if (!values.Any)
    return;
  values.V[Channel_X] = node.Position.x;
  values.V[Channel_Y] = node.Position.y;
  values.V[Channel_Z] = node.Position.z;
  QuaternionToAngles(node.Rotation, &values.V[Channel_Pitch]);
  values.V[Channel_Fov] = node.FieldOfView;
  values.V[Channel_Time] = node.TimeOfDay;
  values.V[Channel_Speed] = node.GameSpeed;
  values.V[Channel_Shake] = node.Shake;
  values.V[Channel_Blur] = (std::max)(0.f, node.MotionBlur);   // (a Smooth curve can dip under its keyframes)
}

unsigned TrackPlayer::TimelineSetValue(int channel, double time, float value, float const turn[3], unsigned step,
  int& index, bool& added, int& result)
{
  index = -1;
  added = false;
  result = Value_Busy;
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || m_TimelineDrag || channel < 0 || channel >= Channel_Count || !std::isfinite(value))
    return 0;
  if (!(time > 0.0))
    time = 0.0;
  CatmullRomNode at;
  bool round = false;
  result = Value_NoKey;
  if (!NodeAtTime(time, true, at, index, round))
    return 0;
  result = Value_Round;
  if (index < 0 && round)
    return 0;
  auto within = [](float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); };
  // (a keyframe there keeps the point it goes round unless its place or view is what's set)
  XMFLOAT3 const* focus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
  bool orbit = channel <= Channel_Roll && Placeable(at, focus);
  CatmullRomNode node = index >= 0 && !orbit ? nodes[(size_t)index] : at;
  result = Value_None;
  if ((channel == Channel_Time && !(node.TimeOfDay >= 0.f)) || (channel == Channel_Speed && !(node.GameSpeed > 0.f)) ||
    (channel == Channel_Shake && !(node.Shake >= 0.f)))
    return 0;
  if (channel <= Channel_Z)
  {
    (&node.Position.x)[channel] = within(value, -track_files::MaxPlace, track_files::MaxPlace);
    if (orbit)
    {
      // Round its point at the new place, its own view turning with it; within what a dot's drag allows
      // (CameraManager's OrbitMinDistance, OrbitMaxDistance, OrbitMaxPitch), or no further out than it was
      CatmullRomNode moved = node;
      MakePolar(moved, node.OrbitFocus);
      result = Value_Far;
      if ((moved.OrbitDistance < 0.3f && moved.OrbitDistance < node.OrbitDistance) ||
        (moved.OrbitDistance > 5000.f && moved.OrbitDistance > node.OrbitDistance) ||
        (fabsf(moved.OrbitPitch) > 1.4835f && fabsf(moved.OrbitPitch) > fabsf(node.OrbitPitch)))
        return 0;
      node = moved;
      PlaceRoundFocus(node);
    }
  }
  else if (channel <= Channel_Roll)
  {
    float angles[3] = { turn[0], turn[1], turn[2] };
    angles[channel - Channel_Pitch] = channel == Channel_Pitch ? within(value, -90.f, 90.f) : fmodf(value, 360.f);
    node.Rotation = AnglesToQuaternion(angles);
    if (orbit)
    {
      XMVECTOR look = LookAtFocus(OrbitDirection(node.OrbitYaw, node.OrbitPitch));
      XMStoreFloat4(&node.OrbitView, XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&node.Rotation),
        XMQuaternionInverse(look))));
    }
  }
  else if (channel == Channel_Fov)
    node.FieldOfView = within(value, 5.f, 150.f);
  else if (channel == Channel_Time)
    node.TimeOfDay = WrapTimeOfDay(value);
  else if (channel == Channel_Speed)
    node.GameSpeed = within(value, GameSpeedMin, GameSpeedMax);
  else if (channel == Channel_Shake)
    node.Shake = within(value, 0.f, 1.f);
  else
    node.MotionBlur = within(value, 0.f, 10.f);

  std::vector<CatmullRomNode> next = nodes;
  if (index >= 0)
  {
    next[(size_t)index] = node;
    FixRotationSigns(next);
    result = Value_Same;
    if (SameNodes(next, nodes))
      return 0;
  }
  else
  {
    size_t keys = 0;
    for (CameraTrack const& track : m_Tracks)
      keys += track.Nodes.size();
    size_t place = (size_t)(std::upper_bound(nodes.begin(), nodes.end(), time, [](double t, CatmullRomNode const& n)
      { return t < (double)n.TimeStamp; }) - nodes.begin());
    node.TimeStamp = (float)time;
    result = Value_NoRoom;
    // (no room as floats this late on)
    if (keys >= (size_t)track_files::MaxKeys || !std::isfinite(node.TimeStamp) || place == 0 ||
      !(node.TimeStamp > next[place - 1].TimeStamp) || (place < next.size() && !(node.TimeStamp < next[place].TimeStamp)))
      return 0;
    // (a Smooth curve can run past its ends: a clock past them would go round the whole day to get there)
    if (place < nodes.size() && channel != Channel_Time && node.TimeOfDay >= 0.f)
    {
      CatmullRomNode const& from = nodes[place - 1];
      CatmullRomNode const& to = nodes[place];
      if (fabsf(ClockStep(from.TimeOfDay, node.TimeOfDay, from.TimeOfDayBackward)) >
        fabsf(ClockStep(from.TimeOfDay, to.TimeOfDay, from.TimeOfDayBackward)))
        node.TimeOfDay = node.TimeStamp - from.TimeStamp < to.TimeStamp - node.TimeStamp ? from.TimeOfDay : to.TimeOfDay;
    }
    node.MotionBlur = within(node.MotionBlur, 0.f, 10.f);
    node.FieldOfView = within(node.FieldOfView, 5.f, 150.f);
    node.Handles = node.HandlesFree = false;
    node.HandleIn = node.HandleOut = XMFLOAT3(0.f, 0.f, 0.f);
    if (place < next.size())
      ShortenHandlesForInsert(next, place - 1, node.TimeStamp);
    if (IsOrbitKeyframe(node))
    {
      // From an orbit keyframe to its copy (a Hold, or past the last): no turns or arch on the way; in a Hold the copy
      // keeps those to the next
      CatmullRomNode& before = next[place - 1];
      before.OrbitWay = before.OrbitTurns = 0;
      before.OrbitLift = before.OrbitBulge = 0.f;
      if (place == next.size())
      {
        node.OrbitWay = node.OrbitTurns = 0;
        node.OrbitLift = node.OrbitBulge = 0.f;
      }
    }
    else
    {
      node.Orbit = node.OrbitFocusSet = false;
      node.OrbitDistance = 0.f;
    }
    next.insert(next.begin() + (std::ptrdiff_t)place, node);
    FixRotationSigns(next);
    index = (int)place;
    added = true;
  }
  if (step == 0 || UndoTopSerial() != step || m_Undo.back().Track != m_SelectedTrack)
  {
    // (the Redo steps it clears and the oldest Undo step the cap drops: put back if it's taken back)
    m_ValueRedo = std::move(m_Redo);
    m_ValueFront.clear();
    if (m_Undo.size() >= MaxUndoSteps)
      m_ValueFront.push_back(m_Undo.front());
    m_ValuePicked = GetPickedKeyframe();
    PushUndo();
    m_ValueStep = UndoTopSerial();
  }
  nodes = std::move(next);
  if (added)
  {
    // (the picked keyframe and its orbit notes may be other keyframes now)
    m_PickedKeyframe = -1;
    m_OrbitNotes.clear();
    m_OrbitNotesTrack = -1;
    util::log::Write("Timeline: keyframe %d of %s added for a value (%.2f s), %d keyframes", index + 1,
      m_Tracks[m_SelectedTrack].Name.c_str(), nodes[(size_t)index].TimeStamp, (int)nodes.size());
  }
  SyncShadow();
  result = Value_Set;
  return UndoTopSerial();
}

bool TrackPlayer::TimelineValueEnd(unsigned step, bool cancel)
{
  std::vector<UndoStep> redo = std::move(m_ValueRedo), front = std::move(m_ValueFront);
  m_ValueRedo.clear();
  m_ValueFront.clear();
  bool own = m_ValueStep == step;
  m_ValueStep = 0;
  if (step == 0 || UndoTopSerial() != step)
    return false;
  UndoStep& top = m_Undo.back();
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (top.Track != m_SelectedTrack || (!cancel && !SameNodes(top.Nodes, nodes)))
    return true;
  nodes = std::move(top.Nodes);
  m_Undo.pop_back();
  if (own)
  {
    m_Undo.insert(m_Undo.begin(), front.begin(), front.end());
    m_Redo = std::move(redo);
    if (m_PickedKeyframe < 0)
      m_PickedKeyframe = m_ValuePicked;
  }
  SyncShadow();
  return false;
}

void TrackPlayer::TimelineShowValue(int index, int channel, Camera& camera)
{
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || index < 0 || index >= (int)nodes.size())
    return;
  CatmullRomNode node = nodes[(size_t)index];
  if (channel == Channel_Time)
    g_mainHandle->GetVisualsManager()->SetTimeOfDay(node.TimeOfDay);
  else if (channel <= Channel_Fov && m_PreviewOnPath)
  {
    m_PreviewHeld = true;
    m_PreviewHeldTime = node.TimeStamp;
  }
  else if (channel <= Channel_Fov)
  {
    XMFLOAT3 const* focus = m_LiveFocusOk ? &m_LiveFocus : nullptr;
    if (Placeable(node, focus))
    {
      NormalizeOrbit(node, focus, m_LiveBaseYaw);
      PlaceRoundFocus(node);
    }
    camera.Position = node.Position;
    camera.Rotation = node.Rotation;
    camera.FieldOfView = node.FieldOfView;
  }
}

bool TrackPlayer::UndoIfTop(unsigned serial)
{
  if (serial == 0 || UndoTopSerial() != serial)
    return false;
  return Undo();
}

bool TrackPlayer::RedoIfTop(unsigned serial)
{
  if (serial == 0 || RedoTopSerial() != serial)
    return false;
  return Redo();
}

void TrackPlayer::UndoSerials(std::vector<unsigned>& undo, std::vector<unsigned>& redo) const
{
  undo.clear();
  redo.clear();
  // (while a Timeline drag's step holds the oldest Undo step and the Redo steps aside, they're listed as there: they
  // come back if the drag changes nothing)
  if (m_TimelineDragHadFront)
    undo.push_back(m_TimelineDragFront.Serial);
  // (a value box's drag: the same)
  bool value = m_ValueStep != 0 && UndoTopSerial() == m_ValueStep;
  for (size_t i = 0; i < m_ValueFront.size() && value; ++i)
    undo.push_back(m_ValueFront[i].Serial);
  for (UndoStep const& step : m_Undo)
    undo.push_back(step.Serial);
  for (UndoStep const& step : m_TimelineDragRedo)
    redo.push_back(step.Serial);
  for (size_t i = 0; i < m_ValueRedo.size() && value; ++i)
    redo.push_back(m_ValueRedo[i].Serial);
  for (UndoStep const& step : m_Redo)
    redo.push_back(step.Serial);
}

bool TrackPlayer::TimelineDragBegin(std::vector<int> const& indices, bool later)
{
  TimelineDragCancel();
  std::vector<CatmullRomNode> const& nodes = m_Tracks[m_SelectedTrack].Nodes;
  int count = (int)nodes.size();
  if (m_IsPlaying || count < 2)
    return false;
  // The keyframes moved: those given (not the first: the track starts at 0 s), and with later all after the last
  std::vector<bool> moved((size_t)count, false);
  int last = -1;
  for (int i : indices)
    if (i >= 1 && i < count)
    {
      moved[(size_t)i] = true;
      last = (std::max)(last, i);
    }
  if (last < 0)
    return false;
  if (later)
    for (int i = last + 1; i < count; ++i)
      moved[(size_t)i] = true;
  // How far they can go: each run of moved keyframes stays g_minSegmentDuration from the keyframes around it (the
  // order kept); the last keyframe at most a million seconds
  double low = -1e30, high = 1e30;
  for (int i = 1; i < count; ++i)
  {
    if (!moved[(size_t)i])
      continue;
    if (!moved[(size_t)i - 1])
      low = (std::max)(low, ((double)nodes[(size_t)i - 1].TimeStamp + g_minSegmentDuration) - nodes[(size_t)i].TimeStamp);
    if (i + 1 < count && !moved[(size_t)i + 1])
      high = (std::min)(high, ((double)nodes[(size_t)i + 1].TimeStamp - g_minSegmentDuration) - nodes[(size_t)i].TimeStamp);
    if (i + 1 == count)
      high = (std::min)(high, 1000000.0 - nodes[(size_t)i].TimeStamp);
  }
  if (low > 0.0)
    low = 0.0;   // (keyframes already nearer than that: no move makes them more so, none forces them apart)
  if (high < 0.0)
    high = 0.0;
  m_TimelineDrag = true;
  m_TimelineDragStepped = false;
  m_TimelineDragTrack = m_SelectedTrack;
  m_TimelineDragSerial = 0;
  m_TimelineDragRedo.clear();
  m_TimelineDragHadFront = false;
  m_TimelineDragBefore = nodes;
  m_TimelineDragMoved.clear();
  m_TimelineDragMask.assign((size_t)count, 0);
  m_TimelineDragEdges.clear();
  for (int i = 0; i < count; ++i)
    if (moved[(size_t)i])
    {
      m_TimelineDragMoved.push_back(i);
      m_TimelineDragMask[(size_t)i] = 1;
    }
  for (int i = 1; i < count; ++i)
    if (moved[(size_t)i] != moved[(size_t)i - 1])
      m_TimelineDragEdges.push_back(i);   // (a moved keyframe beside one not moved: the pair i - 1, i)
  m_TimelineDragLow = low;
  m_TimelineDragHigh = high;
  return true;
}

double TrackPlayer::TimelineDragTo(double move)
{
  if (!m_TimelineDrag)
    return 0.0;
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  std::vector<CatmullRomNode> const& before = m_TimelineDragBefore;
  // Something else changed the track meanwhile: the drag ends where it is (its step, if made, stays)
  bool stepGone = m_TimelineDragStepped && UndoTopSerial() != m_TimelineDragSerial;
  if (m_IsPlaying || m_SelectedTrack != m_TimelineDragTrack || nodes.size() != before.size() || stepGone ||
      (!m_TimelineDragStepped && !SameNodes(nodes, before)))
  {
    TimelineDragEnd();
    return 0.0;
  }
  if (!(move == move))
    move = 0.0;
  move = move < m_TimelineDragLow ? m_TimelineDragLow : (move > m_TimelineDragHigh ? m_TimelineDragHigh : move);

  // The moved keyframes' times (the others are as they were: nothing else changed the track, see above), checked as
  // floats: each after the one before it, and two that were g_minSegmentDuration or more apart still so (the reviews,
  // 2026-11-30). Past about 16,000 s a float's step is coarse:
  // - a moved keyframe beside one not moved can round nearer it: the move is made smaller, to the largest found by
  //   halves that keeps them (the nearer the move to 0, the farther they stay: halving finds it);
  // - keyframes moved together keep their gap to within a float step (their times shift alike), so that step's room is
  //   allowed; when one would round onto the one before (a gap less than a step there), the move is nudged by float
  //   steps toward 0 to where they stay apart (halving there would jump about: rounding isn't steady in the move).
  std::vector<char> const& mask = m_TimelineDragMask;
  auto timeAt = [&](size_t i, double m)
  {
    return mask[i] ? (float)((double)before[i].TimeStamp + m) : before[i].TimeStamp;
  };
  auto place = [&](double m)
  {
    for (int i : m_TimelineDragMoved)
      nodes[(size_t)i].TimeStamp = timeAt((size_t)i, m);
  };
  auto stepAt = [](float time)
  {
    float a = fabsf(time);
    return (double)nextafterf(a, FLT_MAX) - a;
  };
  // A moved keyframe beside one not moved (the edges): rising, and g_minSegmentDuration apart when they were
  auto edgesFit = [&](double m)
  {
    for (int e : m_TimelineDragEdges)
    {
      size_t i = (size_t)e;
      double gap = (double)timeAt(i, m) - timeAt(i - 1, m);
      double was = (double)before[i].TimeStamp - before[i - 1].TimeStamp;
      if (!(gap > 0.0) || (was >= g_minSegmentDuration && gap < g_minSegmentDuration - 1e-6))
        return false;
    }
    return true;
  };
  // Keyframes moved together (as placed): rising, and as far apart as they were or g_minSegmentDuration, to within
  // the float step there
  auto togetherFit = [&]()
  {
    for (int k : m_TimelineDragMoved)
    {
      size_t i = (size_t)k;
      if (i == 0 || !mask[i - 1])
        continue;
      double gap = (double)nodes[i].TimeStamp - nodes[i - 1].TimeStamp;
      double was = (double)before[i].TimeStamp - before[i - 1].TimeStamp;
      if (!(gap > 0.0) || gap < (std::min)(was, (double)g_minSegmentDuration) - 2.0 * stepAt(nodes[i].TimeStamp))
        return false;
    }
    return true;
  };
  if (move != 0.0 && !edgesFit(move))
  {
    double good = 0.0, bad = move;
    for (int k = 0; k < 48; ++k)
    {
      double middle = (good + bad) * 0.5;
      if (edgesFit(middle))
        good = middle;
      else
        bad = middle;
    }
    move = good;
  }
  place(move);
  if (move != 0.0 && !togetherFit())
  {
    // (nudged toward 0 by quarters of the largest moved time's float step there, up to 16 steps: a whole step would
    // round them alike again; else no move)
    float largest = 0.f;
    for (int i : m_TimelineDragMoved)
      largest = (std::max)(largest, fabsf(nodes[(size_t)i].TimeStamp));
    double unit = stepAt(largest), toward = move > 0.0 ? -1.0 : 1.0;
    double found = 0.0;
    for (int k = 1; k <= 64; ++k)
    {
      double m = move + toward * unit * 0.25 * k;
      if ((m > 0.0) != (move > 0.0))
        break;
      place(m);
      if (edgesFit(m) && togetherFit())
      {
        found = m;
        break;
      }
    }
    move = found;
    place(move);
  }

  // Its undo step, made by its first change: the Redo steps that clears, and the oldest Undo step the cap drops, are
  // kept to be put back if the drag changes nothing in the end (TimelineDragEnd, TimelineDragCancel)
  if (move != 0.0 && !m_TimelineDragStepped)
  {
    m_TimelineDragSerial = m_NextSerial++;
    m_TimelineDragRedo = std::move(m_Redo);
    m_Redo.clear();
    m_Undo.push_back({ m_TimelineDragTrack, before, m_TimelineDragSerial });   // as they were
    m_TimelineDragHadFront = false;
    if (m_Undo.size() > MaxUndoSteps)
    {
      m_TimelineDragFront = std::move(m_Undo.front());
      m_TimelineDragHadFront = true;
      m_Undo.erase(m_Undo.begin());
    }
    m_TimelineDragStepped = true;
  }
  // (the menu's copy, as SyncShadow keeps it: only the moved times changed)
  if (m_ShadowTrack == m_SelectedTrack && m_Shadow.size() == nodes.size())
  {
    for (int i : m_TimelineDragMoved)
      m_Shadow[(size_t)i].TimeStamp = nodes[(size_t)i].TimeStamp;
    m_Changing = false;
  }
  else
    SyncShadow();
  return move;
}

void TrackPlayer::TimelineDragUnstep()
{
  // (its step was the newest and is taken back: the Undo and Redo steps as they were before it)
  m_Undo.pop_back();
  if (m_TimelineDragHadFront)
    m_Undo.insert(m_Undo.begin(), std::move(m_TimelineDragFront));
  m_Redo = std::move(m_TimelineDragRedo);
  m_TimelineDragRedo.clear();
  m_TimelineDragHadFront = false;
}

unsigned TrackPlayer::TimelineDragEnd()
{
  if (!m_TimelineDrag)
    return 0;
  m_TimelineDrag = false;
  unsigned serial = m_TimelineDragStepped ? m_TimelineDragSerial : 0u;
  // Ended where it began: its step goes (nothing changed)
  if (serial != 0 && m_TimelineDragTrack == m_SelectedTrack &&
      SameNodes(m_Tracks[m_SelectedTrack].Nodes, m_TimelineDragBefore) && UndoTopSerial() == serial)
  {
    TimelineDragUnstep();
    serial = 0;
  }
  m_TimelineDragStepped = false;
  m_TimelineDragBefore.clear();
  m_TimelineDragMoved.clear();
  m_TimelineDragMask.clear();
  m_TimelineDragEdges.clear();
  m_TimelineDragRedo.clear();
  m_TimelineDragHadFront = false;
  // (said only while the move stands: something else may have undone it or changed the track meanwhile)
  if (serial != 0 && m_TimelineDragTrack == m_SelectedTrack && UndoTopSerial() == serial)
    util::log::Write("Track: keyframes moved on the timeline (%s)", m_Tracks[m_SelectedTrack].Name.c_str());
  return serial;
}

void TrackPlayer::TimelineDragCancel()
{
  if (!m_TimelineDrag)
    return;
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_TimelineDragStepped && m_SelectedTrack == m_TimelineDragTrack && nodes.size() == m_TimelineDragBefore.size() &&
      UndoTopSerial() == m_TimelineDragSerial)
  {
    nodes = m_TimelineDragBefore;
    TimelineDragUnstep();
    SyncShadow();
  }
  m_TimelineDrag = false;
  m_TimelineDragStepped = false;
  m_TimelineDragBefore.clear();
  m_TimelineDragMoved.clear();
  m_TimelineDragMask.clear();
  m_TimelineDragEdges.clear();
  m_TimelineDragRedo.clear();
  m_TimelineDragHadFront = false;
}

unsigned TrackPlayer::TimelineSetMove(std::vector<int> const& indices, int interpolation)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || m_TimelineDrag || interpolation < 0 || interpolation >= Interpolation_Count)
    return 0;
  bool any = false;
  for (int i : indices)
    if (i >= 0 && i < (int)nodes.size() && nodes[(size_t)i].Interpolation != interpolation)
      any = true;
  if (!any)
    return 0;
  PushUndo();
  unsigned serial = UndoTopSerial();
  for (int i : indices)
    if (i >= 0 && i < (int)nodes.size())
      nodes[(size_t)i].Interpolation = interpolation;
  SyncShadow();
  return serial;
}

unsigned TrackPlayer::TimelineDelete(std::vector<int> const& indices)
{
  std::vector<CatmullRomNode>& nodes = m_Tracks[m_SelectedTrack].Nodes;
  if (m_IsPlaying || m_TimelineDrag)
    return 0;
  std::vector<int> gone;
  for (int i : indices)
    if (i >= 1 && i < (int)nodes.size())
      gone.push_back(i);
  std::sort(gone.begin(), gone.end());
  gone.erase(std::unique(gone.begin(), gone.end()), gone.end());
  if (gone.empty())
    return 0;
  PushUndo();
  unsigned serial = UndoTopSerial();
  // (in one pass: the kept ones moved up in their order; erasing each would move every one after it each time)
  std::vector<char> drop(nodes.size(), 0);
  for (int i : gone)
    drop[(size_t)i] = 1;
  size_t keep = 0;
  for (size_t i = 0; i < nodes.size(); ++i)
    if (!drop[i])
    {
      if (keep != i)
        nodes[keep] = std::move(nodes[i]);
      ++keep;
    }
  nodes.resize(keep);
  FixRotationSigns(nodes);
  // (the picked keyframe and its orbit notes may be other keyframes now)
  m_PickedKeyframe = -1;
  m_OrbitNotes.clear();
  m_OrbitNotesTrack = -1;
  SyncShadow();
  util::log::Write("Track: %d keyframe%s deleted on the timeline, remaining %d", (int)gone.size(),
    gone.size() == 1 ? "" : "s", (int)nodes.size());
  return serial;
}

// ---- Several cameras and the Camera cuts row

void TrackPlayer::TimelineCameras(std::vector<TimelineCamera>& cameras) const
{
  cameras.resize(m_Tracks.size());
  for (size_t t = 0; t < m_Tracks.size(); ++t)
  {
    cameras[t].Name = m_Tracks[t].Name;
    cameras[t].Times.clear();
    for (CatmullRomNode const& node : m_Tracks[t].Nodes)
      cameras[t].Times.push_back(node.TimeStamp);
  }
}

bool TrackPlayer::TimelineSelectTrack(int index)
{
  if (m_IsPlaying || index < 0 || index >= (int)m_Tracks.size())
    return false;
  if (index == m_SelectedTrack)
    return true;
  m_SelectedTrack = index;
  m_CurrentTime = 0;
  m_CurrentNode = 0;
  SyncShadow();
  return true;
}

bool TrackPlayer::TimelineAddCamera(Camera const& camera, std::string& name)
{
  name.clear();
  int keys = 0;
  for (CameraTrack const& track : m_Tracks)
    keys += (int)track.Nodes.size();
  if (m_IsPlaying || (int)m_Tracks.size() >= track_files::MaxTracks || keys >= track_files::MaxKeys)
    return false;
  std::set<std::string> taken;
  for (CameraTrack const& track : m_Tracks)
    taken.insert(track.Name);
  for (int n = 1; name.empty(); ++n)
    if (!taken.count("Camera " + std::to_string(n)))
      name = "Camera " + std::to_string(n);
  m_Tracks.emplace_back(name);
  m_Tracks.back().Nodes.push_back(NodeFromCamera(camera));
  m_SelectedTrack = (int)m_Tracks.size() - 1;
  m_CurrentTime = 0;
  m_CurrentNode = 0;
  UpdateNameList();
  SyncShadow();
  util::log::Write("Timeline: added %s (a camera track, its keyframe at the camera's view)", name.c_str());
  return true;
}

unsigned TrackPlayer::TimelineSetCuts(CutsState const& state)
{
  // (not under a Timeline drag of keyframes: its step must stay the newest)
  if (m_IsPlaying || m_TimelineDrag)
    return 0;
  CutsState checked = state;
  track_files::Notes notes;
  track_files::SanitizeCuts(checked.Row, checked.On, checked.Cuts, checked.End, (int)m_Tracks.size(), notes);
  if (notes.CutsFixed != 0 || !SameCuts(state.Row, state.On, state.Cuts, state.End, checked) ||
    SameCuts(state.Row, state.On, state.Cuts, state.End, m_CutsNow))
    return 0;
  unsigned serial = m_NextSerial++;
  m_Undo.push_back({ -1, {}, serial, true, m_CutsNow });
  if (m_Undo.size() > MaxUndoSteps)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_CutsNow = state;
  return serial;
}

unsigned TrackPlayer::TimelineSetLooks(LooksState const& state)
{
  if (m_IsPlaying || m_TimelineDrag)
    return 0;
  LooksState checked = state;
  int fixes = looks::SanitizeLooks(checked.Row, checked.On, checked.Sections);
  bool same = state.Row == m_LooksNow.Row && state.On == m_LooksNow.On &&
    looks::SameSections(state.Sections, m_LooksNow.Sections);
  if (fixes != 0 || same)
    return 0;
  unsigned serial = m_NextSerial++;
  m_Undo.push_back(LooksStep(serial, m_LooksNow));
  if (m_Undo.size() > MaxUndoSteps)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_LooksNow = state;
  m_LooksPreviewed = false;
  return serial;
}

void TrackPlayer::TimelineLooksPreview(LooksState const* state)
{
  m_LooksPreviewed = state != nullptr;
  if (state)
  {
    m_LooksPreview = *state;
    looks::SanitizeLooks(m_LooksPreview.Row, m_LooksPreview.On, m_LooksPreview.Sections);   // (a value typed past its range)
    m_LooksPreviewTick = GetTickCount64();
  }
}

void TrackPlayer::LookMixAt(double time, looks::Mix& mix)
{
  if (m_LooksPreviewed && GetTickCount64() - m_LooksPreviewTick > LooksPreviewMs)
    m_LooksPreviewed = false;
  LooksState const& state = m_LooksPreviewed ? m_LooksPreview : m_LooksNow;
  if (!state.Row || !state.On || !(time >= 0.0))
  {
    mix.Clear();
    return;
  }
  looks::MixAt(state.Sections, time, mix);
}

unsigned TrackPlayer::TimelineSetLights(LightsState const& state)
{
  if (m_IsPlaying || m_TimelineDrag)
    return 0;
  std::vector<tl_lights::Light> checked = state.Lights;
  if (tl_lights::SanitizeLights(checked) != 0 || tl_lights::SameLights(state.Lights, m_LightsNow.Lights))
    return 0;
  std::set<int> uids;
  for (tl_lights::Light const& l : state.Lights)
    if (l.Uid <= 0 || l.Uid >= m_LightsNextUid || !uids.insert(l.Uid).second)
      return 0;
  unsigned serial = m_NextSerial++;
  m_Undo.push_back(LightsStep(serial, m_LightsNow));
  if (m_Undo.size() > MaxUndoSteps)
    m_Undo.erase(m_Undo.begin());
  m_Redo.clear();
  m_LightsNow = state;
  m_LightsPreviewed = false;
  return serial;
}

void TrackPlayer::TimelineLightsPreview(LightsState const* state)
{
  m_LightsPreviewed = state != nullptr;
  if (state)
  {
    m_LightsPreview = *state;
    tl_lights::SanitizeLights(m_LightsPreview.Lights);   // (a value typed past its range)
    m_LightsPreviewTick = GetTickCount64();
  }
}

void TrackPlayer::DriveLights(double time)
{
  if (m_LightsPreviewed && GetTickCount64() - m_LightsPreviewTick > LooksPreviewMs)
    m_LightsPreviewed = false;
  LightsState const& state = m_LightsPreviewed ? m_LightsPreview : m_LightsNow;
  // The height fog to its pass, its volumetric part to its own: the Timeline's with a time and its row on (none while
  // off at this time), else VISUALS's (none while off)
  int fog = tl_lights::FogIndex(state.Lights);
  heightfog::Params fogNow;
  volfog::Settings volNow;
  bool volOn = false;
  bool timelineFog = fog >= 0 && time >= 0.0 && state.Lights[(size_t)fog].On;
  visfog::NoteTimelineDrives(timelineFog);
  tl_lights::State s;
  bool fogOn = timelineFog ? (s = tl_lights::StateAt(state.Lights[(size_t)fog], time, nullptr)).On : visfog::Get(s);
  if (fogOn)
  {
    fogNow.Density = s.FogDensity;
    fogNow.Falloff = s.FogFalloff;
    fogNow.Height = s.FogHeight;
    fogNow.MaxOpacity = s.FogOpacity;
    fogNow.Start = s.FogStart;
    fogNow.Cutoff = s.FogCutoff;
    fogNow.Density2 = s.Fog2Density;
    fogNow.Falloff2 = s.Fog2Falloff;
    fogNow.Height2 = s.Fog2Height;
    fogNow.SunExponent = s.SunExponent;
    fogNow.SunStart = s.SunStart;
    std::memcpy(fogNow.Color, s.FogColor, sizeof(fogNow.Color));
    std::memcpy(fogNow.SunColor, s.SunColor, sizeof(fogNow.SunColor));
    volOn = fogOn && s.Volumetric;
    volNow.Distribution = s.VolDistribution;
    std::memcpy(volNow.Albedo, s.VolAlbedo, sizeof(volNow.Albedo));
    std::memcpy(volNow.Emissive, s.VolEmissive, sizeof(volNow.Emissive));
    volNow.ExtinctionScale = s.VolExtinction;
    volNow.ViewDistance = s.VolViewDistance;
    volNow.AmbientScattering = s.VolAmbient;
    volNow.SunScattering = s.VolSun;
    volNow.LampScattering = s.VolLamp;
  }
  volfog::Set(volOn ? &fogNow : nullptr, volOn ? &volNow : nullptr);
  // (with it drawing, the height fog from its View distance on; its own start while that part can't draw)
  if (volOn && volfog::CanDraw())
    fogNow.Start = (std::max)(fogNow.Start, volNow.ViewDistance);
  heightfog::Set(fogOn ? &fogNow : nullptr);
  LightManager* manager = g_mainHandle->GetLightManager();
  unsigned long long now = GetTickCount64();
  int sends = 0;
  // (a light gone from here, or of another kind under its id: its fixed light removed, within the budget)
  for (size_t i = 0; i < m_LightsSent.size() && sends < MaxLightSends;)
  {
    bool kept = false;
    for (tl_lights::Light const& l : state.Lights)
      kept |= l.Uid == m_LightsSent[i].Uid && l.Type == m_LightsSent[i].Type;
    if (kept)
    {
      ++i;
      continue;
    }
    manager->RemoveFixedLight(m_LightsSent[i].Id);
    m_LightsSent.erase(m_LightsSent.begin() + (std::ptrdiff_t)i);
    ++sends;
  }
  // (each light's last refusal, forgotten after LightRetryMs or once the light is gone)
  for (size_t i = 0; i < m_LightsTried.size();)
  {
    bool listed = false;
    for (tl_lights::Light const& l : state.Lights)
      listed |= l.Uid == m_LightsTried[i].first;
    if (listed && now - m_LightsTried[i].second < LightRetryMs)
      ++i;
    else
      m_LightsTried.erase(m_LightsTried.begin() + (std::ptrdiff_t)i);
  }
  auto tried = [&](int uid, bool mark)
  {
    for (auto& t : m_LightsTried)
      if (t.first == uid)
      {
        if (mark)
          t.second = now;
        return true;
      }
    if (mark)
      m_LightsTried.push_back({ uid, now });
    return false;
  };
  size_t count = state.Lights.size();
  size_t j = 0;
  for (; j < count && sends < MaxLightSends; ++j)
  {
    tl_lights::Light const& l = state.Lights[(m_LightsTurn + j) % count];
    if (l.Type == tl_lights::Fog)
      continue;
    tl_lights::State want = tl_lights::StateAt(l, time >= 0.0 ? time : 0.0, &LightManager::ColorOfTemperature);
    if (!(time >= 0.0) || !l.On)
      want.On = false;
    LightSent* sent = nullptr;
    for (LightSent& s : m_LightsSent)
      if (s.Uid == l.Uid)
        sent = &s;
    if (!sent)
    {
      // (made once it's lit; none made: tried again after LightRetryMs)
      if (!want.On || tried(l.Uid, false))
        continue;
      float rows[16];
      tl_lights::Rows(want, rows);
      int id = manager->AddFixedLight(l.Type == tl_lights::Spot ? LightManager::Spot : LightManager::Sphere, rows,
        want.Kelvin > 0 ? nullptr : want.Color, want.Kelvin, want.Lumens, want.Radius);
      ++sends;
      if (id == 0)
      {
        tried(l.Uid, true);
        continue;
      }
      LightSent made;
      made.Uid = l.Uid;
      made.Type = l.Type;
      made.Id = id;
      m_LightsSent.push_back(made);
      sent = &m_LightsSent.back();
    }
    else
    {
      // (unchanged, off as it was, or sent too lately: nothing now; sent again each LightRetryMs anyway, so one the
      // manager no longer has is made again)
      bool due = now - sent->SentAt >= LightRetryMs;
      if ((!due && (tl_lights::SameState(sent->Sent, want) || (!want.On && !sent->Sent.On))) ||
        now - sent->SentAt < LightSendMs)
        continue;
      ++sends;
    }
    LightManager::FixedLightSettings s;
    tl_lights::Rows(want, s.Rows);
    std::memcpy(s.Color, want.Color, sizeof(s.Color));
    s.TemperatureK = want.Kelvin;
    s.Intensity = want.Lumens;
    s.AttenuationRadius = want.Radius;
    s.Size = want.Size;
    s.OuterAngle = want.Cone;
    s.InnerAngle = want.Cone * (1.f - want.Soft);
    s.ShadowDimmer = want.Shadow;
    s.CastShadows = want.Shadows;
    s.EmissiveShape = want.Shape;
    s.On = want.On;
    if (!manager->SetFixedLight(sent->Id, s))
    {
      // (not the manager's any more, e.g. the game couldn't update it: made again after LightRetryMs)
      tried(sent->Uid, true);
      m_LightsSent.erase(m_LightsSent.begin() + (sent - m_LightsSent.data()));
      continue;
    }
    sent->Sent = want;
    sent->SentAt = now;
  }
  // (the next frame goes on from the light after the last one looked at)
  m_LightsTurn = count > 0 ? (m_LightsTurn + j) % count : 0;
}

bool TrackPlayer::PlayCuts(double from, std::string& why)
{
  why.clear();
  std::vector<track_files::Cut> const& cuts = m_CutsNow.Cuts;
  if (m_IsPlaying)
  {
    why = "a track plays";
    return false;
  }
  if (!m_CutsNow.Row || !m_CutsNow.On || cuts.empty())
  {
    why = "there are no camera cuts on (the Timeline's Camera cuts row)";
    return false;
  }
  for (track_files::Cut const& cut : cuts)
    if (cut.Track < 0 || cut.Track >= (int)m_Tracks.size() || m_Tracks[cut.Track].Nodes.empty())
    {
      why = cut.Track >= 0 && cut.Track < (int)m_Tracks.size() ? m_Tracks[cut.Track].Name + " has no keyframe" :
        std::string("a cut names no camera");
      return false;
    }
  double end = m_CutsNow.End;
  double time = std::isfinite(from) && from > 0.0 ? from : 0.0;
  if (time >= end)
    time = 0.0;
  int k = CutAt(time);
  m_SelectedTrack = cuts[(size_t)(k < 0 ? 0 : k)].Track;
  m_IsPlaying = true;
  m_IsPaused = false;
  m_SequencePlaying = false;
  m_CutsPlaying = true;
  m_CutsTime = time;
  m_CurrentTime = 0;
  m_CurrentNode = 0;
  m_Cut = false;
  // (a replay along goes to the same time, as Seek sends it)
  m_Sought = true;
  m_SoughtTime = time;
  m_SoughtCuts = true;
  m_SoughtSequence = false;
  util::log::Write("Playing the Timeline's camera cuts (%d cuts, %.2f s) from %.2f s: %s", (int)cuts.size(), end, time,
    m_Tracks[m_SelectedTrack].Name.c_str());
  return true;
}

float TrackPlayer::GetTimelineLength()
{
  float length = GetTrackLength();
  if (m_CutsNow.Row && m_CutsNow.On && !m_CutsNow.Cuts.empty() && m_CutsNow.End > length)
    length = m_CutsNow.End;
  return length;
}

int TrackPlayer::CutAt(double time) const
{
  std::vector<track_files::Cut> const& cuts = m_CutsNow.Cuts;
  auto after = std::upper_bound(cuts.begin(), cuts.end(), time,
    [](double t, track_files::Cut const& cut) { return t < (double)cut.Start; });
  return (int)(after - cuts.begin()) - 1;
}

double TrackPlayer::CutsGameTimeAt(double time, float sliderSpeed)
{
  std::vector<track_files::Cut> const& cuts = m_CutsNow.Cuts;
  if (!(time > 0.0))
    return 0.0;
  if (cuts.empty())
    return time * sliderSpeed;
  // (each cut's stretch as its camera plays it, summed: 240 steps a second, at most 4000 plus one a cut)
  double perSecond = (std::min)(240.0, 4000.0 / time);
  auto gameTime = [&](int track, double from, double to)
  {
    std::vector<CatmullRomNode> const& nodes = m_Tracks[track].Nodes;
    if (nodes.size() == 1 && m_LockGameSpeed && nodes[0].GameSpeed > 0.f)
      return (to - from) * nodes[0].GameSpeed;
    double steps = std::ceil((to - from) * perSecond);
    return GameTimeBetween(track, from, to, sliderSpeed, steps < 1.0 ? 1 : (steps > 4000.0 ? 4000 : (int)steps));
  };
  double sum = 0.0;
  for (size_t k = 0; k < cuts.size(); ++k)
  {
    int track = cuts[k].Track;
    if (track < 0 || track >= (int)m_Tracks.size())
      continue;
    // (before the first cut, its camera; the last runs on)
    double from = k == 0 ? 0.0 : (double)cuts[k].Start;
    double to = k + 1 < cuts.size() ? (double)cuts[k + 1].Start : time;
    if (to > time)
      to = time;
    if (to <= from)
      break;
    sum += gameTime(track, from, to);
  }
  return sum;
}
