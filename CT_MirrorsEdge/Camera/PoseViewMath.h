#pragma once
#include <cmath>
#include <cstring>

// GAME > Pose > See through its eyes (2026-12-01): the view's maths, from a held pose's Head bone as the game draws it
// (PoseView.cpp; the head is read in PoseViewEyes.inl). No game, no menu: tested offline.
// Quaternions x y z w. A bone's world entry as the game has it (0x20): translation x y z, its 4th float (1), then its
// rotation. The Head's own frame on every human rig's rest pose (PoseRest.h): +X up (towards HeadEnd), +Y the face's
// front, +Z the character's left.
namespace pose_view_math
{
  // A face with no eye bones (the low-detail rigs: enemy_balc and the balc people): the eyes' middle and the face's way
  // in the Head's own frame. The middle is the five full rigs' rest average; each rig's own is at most 11.3 mm and 3.4
  // degrees off these (Faith, KrugerSec, man, woman in heels, woman).
  const float GenericFaceMiddle[3] = { 0.0434f, 0.0885f, 0.f };
  const float GenericFaceGaze[3] = { 0.f, 1.f, 0.f };
  // A head facing nearer its own up than about 6 degrees (sin) has no up to build the view on: refused
  const float MinUpAcross = 0.1045f;
  // The 30 Hz step watch (StepWatch): a still run longer than this many frames is a pause, not a step (8: a 240 fps
  // frame rate over the game's 30 Hz animation steps)
  const int MaxStillRun = 8;
  // m: a head farther than this from the world's origin on any axis isn't one (the game's levels are a few km across):
  // a slot holding garbage that is still finite (fp1, the camera session's check)
  const float MaxPlace = 100000.f;
  // A head built by the game is its bone's length from its neck: within a quarter of the shorter and four times the
  // longer of the length it was taken with and the one the pose hands now (a clip's bone lengths, a head moved on
  // purpose). An unbuilt slot (every bone at one place) isn't. Bones shorter than this can't be judged by (nothing
  // refused).
  const float LeastBoneLength = 0.01f;

  inline float Dot3(float const* a, float const* b)
  {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  }

  inline void Cross3(float const* a, float const* b, float* out)
  {
    float x = a[1] * b[2] - a[2] * b[1];
    float y = a[2] * b[0] - a[0] * b[2];
    float z = a[0] * b[1] - a[1] * b[0];
    out[0] = x;
    out[1] = y;
    out[2] = z;
  }

  // v turned by q (PoseEditor.cpp's QRot: q unit)
  inline void Rotate(float const* q, float const* v, float* out)
  {
    float c1[3] = { q[1] * v[2] - q[2] * v[1], q[2] * v[0] - q[0] * v[2], q[0] * v[1] - q[1] * v[0] };
    float c2[3] = { q[1] * c1[2] - q[2] * c1[1], q[2] * c1[0] - q[0] * c1[2], q[0] * c1[1] - q[1] * c1[0] };
    for (int k = 0; k < 3; ++k)
      out[k] = v[k] + 2.f * q[3] * c1[k] + 2.f * c2[k];
  }

  // The eyes' place, the way the face looks and the view's up, from the Head's world entry (head8) and the face's way
  // and eyes' middle in the head's own frame (KinRig's FaceGaze / FaceMiddle, as FaceNow uses them; else the Generic
  // ones above): facing = R(head) * faceGaze, eyes = head + R(head) * faceMiddle, up = the head's +X made square to
  // the facing (so the head's roll is the view's). False when the entry isn't a place and a rotation (not finite, its
  // place past MaxPlace, its quaternion's length outside 0.5 - 1.5) or the face looks along the head's own up.
  inline bool EyeFrame(float const* head8, float const* faceGaze, float const* faceMiddle, float* eyes, float* facing,
    float* up)
  {
    for (int k = 0; k < 8; ++k)
      if (!std::isfinite(head8[k]))
        return false;
    for (int k = 0; k < 3; ++k)
      if (!(fabsf(head8[k]) <= MaxPlace))
        return false;
    float q[4] = { head8[4], head8[5], head8[6], head8[7] };
    float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(length >= 0.5f && length <= 1.5f))
      return false;
    for (int k = 0; k < 4; ++k)
      q[k] /= length;
    static const float headUp[3] = { 1.f, 0.f, 0.f };
    float f[3], m[3], u[3];
    Rotate(q, faceGaze, f);
    float fLength = sqrtf(Dot3(f, f));
    if (!(fLength > 1e-4f) || !std::isfinite(fLength))
      return false;
    for (int k = 0; k < 3; ++k)
      f[k] /= fLength;
    Rotate(q, faceMiddle, m);
    Rotate(q, headUp, u);
    float along = Dot3(u, f);
    for (int k = 0; k < 3; ++k)
      u[k] -= f[k] * along;
    float uLength = sqrtf(Dot3(u, u));
    if (!(uLength >= MinUpAcross) || !std::isfinite(uLength))
      return false;
    for (int k = 0; k < 3; ++k)
    {
      facing[k] = f[k];
      up[k] = u[k] / uLength;
      eyes[k] = head8[k] + m[k];
    }
    return std::isfinite(eyes[0]) && std::isfinite(eyes[1]) && std::isfinite(eyes[2]);
  }

  // The head's world entry (head8) as far from its neck's (neck8) as its bone can be. Its two lengths (m): taken (its
  // local translation when taken) and handed (the one the pose hands now: a clip's or an Animation row's, with its
  // Move: Free move, the Move slider, keyframes). True from a quarter of the shorter to four times the longer (so a
  // head moved on purpose, and a replay's or a Dash ghost's own length, pass), or when neither is long enough to
  // judge by (a length not finite is left out). False for an unbuilt slot (head and neck at one place) or garbage
  // (not finite, far off).
  inline bool HeadOnNeck(float const* head8, float const* neck8, float taken, float handed)
  {
    bool takenOk = std::isfinite(taken) && taken >= 0.f, handedOk = std::isfinite(handed) && handed >= 0.f;
    if (!takenOk && !handedOk)
      return true;
    float shortest = !handedOk ? taken : (!takenOk ? handed : (taken < handed ? taken : handed));
    float longest = !handedOk ? taken : (!takenOk ? handed : (taken > handed ? taken : handed));
    if (!(longest >= LeastBoneLength))
      return true;
    float d[3] = { head8[0] - neck8[0], head8[1] - neck8[1], head8[2] - neck8[2] };
    float distance = sqrtf(Dot3(d, d));
    return distance >= shortest * 0.25f && distance <= longest * 4.f;
  }

  // The view's rows as the free camera's Transform and the render view have them: right (facing x up), up, back (it
  // looks along -back), the place; the 4th column 0 0 0 1. Level, they are LookRotation's (CameraManager.cpp).
  inline void ViewRows(float const* eyes, float const* facing, float const* up, float rows[4][4])
  {
    float right[3];
    Cross3(facing, up, right);
    for (int k = 0; k < 3; ++k)
    {
      rows[0][k] = right[k];
      rows[1][k] = up[k];
      rows[2][k] = -facing[k];
      rows[3][k] = eyes[k];
    }
    rows[0][3] = rows[1][3] = rows[2][3] = 0.f;
    rows[3][3] = 1.f;
  }

  // The near plane to write (m): only one wanted past the game's own (both finite, the wanted above 0). At or below
  // the game's, nothing is written and the game's stays.
  inline bool NearToWrite(float gameNear, float wanted, float& out)
  {
    if (!std::isfinite(gameNear) || !std::isfinite(wanted) || !(wanted > 0.f) || !(wanted > gameNear))
      return false;
    out = wanted;
    return true;
  }

  // How far the view moved (m) and turned (degrees: the larger of its back's and its up's turns) from rows a to b
  inline void RowsChange(float const a[4][4], float const b[4][4], float& moved, float& turned)
  {
    float d[3] = { b[3][0] - a[3][0], b[3][1] - a[3][1], b[3][2] - a[3][2] };
    moved = sqrtf(Dot3(d, d));
    float back = Dot3(a[2], b[2]), up = Dot3(a[1], b[1]);
    float least = back < up ? back : up;
    least = least > 1.f ? 1.f : (least < -1.f ? -1.f : least);
    turned = acosf(least) * 57.2957795f;
  }

  // The 30 Hz step watch (diagnostics): frames the head held still between two frames it moved. The game animates
  // characters 30 times a second; seen at a higher frame rate, a bone the frame blend doesn't glide holds each step
  // and jumps at the next (PoseEditor.cpp's HeldWeight). Gliding, it moves every frame (nothing counted); a still pose
  // never moves (nothing counted); stepping counts about as many still frames between moves as moves.
  struct StepWatch
  {
    int Moved = 0;            // frames it moved, since Clear
    int Between = 0;          // still frames in runs of 1 - MaxStillRun between two moves, since Clear
    int Run = 0;              // still frames since its last move (MaxStillRun + 1 at most)
    bool MovedOnce = false;   // it moved since Start

    void Start()
    {
      *this = StepWatch();
    }

    // The counts only (each diagnostic line); a run going on is kept
    void Clear()
    {
      Moved = Between = 0;
    }

    void Add(bool moved)
    {
      if (!moved)
      {
        if (MovedOnce && Run <= MaxStillRun)
          ++Run;
        return;
      }
      ++Moved;
      if (MovedOnce && Run >= 1 && Run <= MaxStillRun)
        Between += Run;
      Run = 0;
      MovedOnce = true;
    }
  };
}
