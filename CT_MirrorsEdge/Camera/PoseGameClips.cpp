#include "PoseGameClips.h"
#include "PoseRest.h"
#include "PoseSkeletons.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

// See PoseGameClips.h. Written from the cache's own layout (GameAnimsFormat.h) and the game's time-to-key rules as read
// in its code (GameAnims_2026-11-25 design section 7.1); nothing of the game's is in this file.
namespace pose_game_clips
{
  void (*OnFree)(size_t bytes) = nullptr;
}

pose_game_clips::Data::~Data()
{
  if (Counted && OnFree)
    OnFree(Counted);
}

namespace
{
  using pose_game_clips::Data;

  // ---- Small maths in single precision, as the Pose code's (x y z w; a * b; v turned as q v q*) ----
  void QMul(float const* a, float const* b, float* out)
  {
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x; out[1] = y; out[2] = z; out[3] = w;
  }
  void QRot(float const* q, float const* v, float* out)
  {
    float c1[3] = { q[1] * v[2] - q[2] * v[1], q[2] * v[0] - q[0] * v[2], q[0] * v[1] - q[1] * v[0] };
    float c2[3] = { q[1] * c1[2] - q[2] * c1[1], q[2] * c1[0] - q[0] * c1[2], q[0] * c1[1] - q[1] * c1[0] };
    for (int k = 0; k < 3; ++k)
      out[k] = v[k] + 2.f * q[3] * c1[k] + 2.f * c2[k];
  }
  void QConj(float const* q, float* out)
  {
    out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
  }
  // Unit length; the identity for one that isn't a rotation
  void QNorm(float* q)
  {
    float length = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(length > 1e-6f) || !std::isfinite(length))
    {
      q[0] = q[1] = q[2] = 0.f;
      q[3] = 1.f;
      return;
    }
    for (int k = 0; k < 4; ++k)
      q[k] /= length;
  }

  // The largest size a blob's value may have (FromBlob): far over any turn or move of the game's clips, far under
  // what overflows single precision in SampleLocal's sums
  const float MaxValue = 1e6f;

  float Apart(float const* a, float const* b)
  {
    float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return sqrtf(x * x + y * y + z * z);
  }

  // An eye's turn within what an eye can do: its look (+Y, the face's front; +X up) at most 35 degrees off straight ahead,
  // 20 upwards (the iris goes under the lid), back to straight ahead from 60 to 90 (no eye's look: the clips aim the eyes
  // behind the head too)
  void LimitEye(float* q)
  {
    const float Pi = 3.14159265f, Aside = Pi * 35.f / 180.f, Up = Pi * 20.f / 180.f, Far = Pi / 3.f, None = Pi / 2.f;
    float front[3] = { 0.f, 1.f, 0.f }, look[3];
    QRot(q, front, look);
    float off = acosf(look[1] < -1.f ? -1.f : look[1] > 1.f ? 1.f : look[1]);
    float across = sqrtf(look[0] * look[0] + look[2] * look[2]);
    float up = across > 1e-6f && look[0] > 0.f ? look[0] / across : 0.f;
    float most = 1.f / sqrtf(up * up / (Up * Up) + (1.f - up * up) / (Aside * Aside));
    if (!(off > most))
      return;
    float half = 0.5f * (off - (off < Far ? most : off < None ? most * (None - off) / (None - Far) : 0.f));
    float back[4] = { 1.f, 0.f, 0.f, 0.f }, turned[4];
    if (across > 1e-6f)
    {
      back[0] = -look[2] / across * sinf(half);
      back[2] = look[0] / across * sinf(half);
      back[3] = cosf(half);
    }
    QMul(back, q, turned);
    QNorm(turned);
    memcpy(q, turned, sizeof(turned));
  }

  // A channel's floats at a key
  float const* ValueAt(Data const& d, Data::Channel const& c, uint32_t key)
  {
    if (c.At < 0)
      return d.Const + ~c.At;
    if (key >= d.Keys)
      key = d.Keys ? d.Keys - 1 : 0;
    return d.Rows + (size_t)key * d.RowFloats + (size_t)c.At;
  }

  std::string Format(char const* format, ...)
  {
    char text[300];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    return text;
  }

  // The blob's checks and its channels (FromBlob): false and why at the first that fails
  bool Parse(Data& d, game_anims_format::RowRec const& row, uint16_t const* list,
    char const* (*nameOf)(void* user, uint16_t id), void* user, std::string& why)
  {
    using namespace game_anims_format;
    std::vector<char> const& blob = d.Blob;
    size_t size = blob.size();
    if (size < sizeof(BlobHeader) + 4)
    {
      why = Format("its data is cut short (%zu bytes)", size);
      return false;
    }
    if (size != row.DataBytes)
    {
      why = Format("its data is %zu bytes, not the %u its row says", size, row.DataBytes);
      return false;
    }
    char const* p = blob.data();
    if ((uintptr_t)p % 4)
    {
      why = "its data isn't aligned in memory";
      return false;
    }
    BlobHeader h;
    memcpy(&h, p, sizeof(h));
    if (h.Magic != BlobMagic)
    {
      why = Format("it isn't a clip's data (its mark is 0x%08X)", h.Magic);
      return false;
    }
    if (h.AnimSerial != row.AnimSerial)
    {
      why = Format("its data is another clip's (serial %u, not %u)", h.AnimSerial, row.AnimSerial);
      return false;
    }
    if (h.Keys != row.Keys)
    {
      why = Format("its data has %u keys, not the %u its row says", h.Keys, row.Keys);
      return false;
    }
    if (h.Keys < 1)
    {
      why = "its data has no keys";
      return false;
    }
    uint32_t channels = (uint32_t)h.Quats + h.Vecs;
    if (channels != row.ListCount)
    {
      why = Format("its data has %u channels, not the %u its list has", channels, (unsigned)row.ListCount);
      return false;
    }
    if (h.MovingQuats > h.Quats || h.MovingVecs > h.Vecs ||
        h.RowFloats != 4u * h.MovingQuats + 3u * h.MovingVecs ||
        h.ConstFloats != 4u * (h.Quats - h.MovingQuats) + 3u * (h.Vecs - h.MovingVecs))
    {
      why = "its channel counts don't add up";
      return false;
    }
    uint64_t expected = BlobBytes(h.Keys, channels, h.ConstFloats, h.RowFloats);
    if (expected != size)
    {
      why = Format("its data is %zu bytes, where its counts make %llu", size, (unsigned long long)expected);
      return false;
    }
    if (!(row.Fps > 0.f) || !std::isfinite(row.Fps))
    {
      why = Format("its frame rate (%g) can't be played", (double)row.Fps);
      return false;
    }
    size_t channelsAt = sizeof(BlobHeader);
    size_t timesAt = channelsAt + 8u * channels;
    size_t constAt = timesAt + 4u * ((h.Keys + 1u) / 2u);
    size_t rowsAt = constAt + 4u * (size_t)h.ConstFloats;
    // The channels: quats first, each in range
    std::vector<BlobChannel> ch(channels);
    if (channels)
      memcpy(ch.data(), p + channelsAt, 8u * channels);
    uint32_t movingQuats = 0, movingVecs = 0;
    // (each float of a key row and of Const one channel's: with the counts above they tile both exactly, so a place
    // read as anything but a float's index shows)
    std::vector<char> rowUsed(h.RowFloats, 0), constUsed(h.ConstFloats, 0);
    for (uint32_t k = 0; k < channels; ++k)
    {
      BlobChannel const& c = ch[k];
      uint8_t kind = k < h.Quats ? 0 : 1;
      if (c.Kind != kind)
      {
        why = Format("its channel %u is a %s where a %s is due", k, c.Kind == 0 ? "turn" : c.Kind == 1 ? "move" :
          "channel of no known kind", kind == 0 ? "turn" : "move");
        return false;
      }
      if (c.Moving > 1)
      {
        why = Format("its channel %u is marked neither moving nor constant", k);
        return false;
      }
      uint32_t width = kind == 0 ? 4u : 3u;
      uint64_t end = (uint64_t)c.Offset + width;
      if (end > (c.Moving ? h.RowFloats : h.ConstFloats))
      {
        why = Format("its channel %u's place (%u) is out of range", k, c.Offset);
        return false;
      }
      std::vector<char>& used = c.Moving ? rowUsed : constUsed;
      for (uint32_t j = 0; j < width; ++j)
      {
        if (used[c.Offset + j])
        {
          why = Format("its channel %u's place (%u) overlaps another channel's", k, c.Offset);
          return false;
        }
        used[c.Offset + j] = 1;
      }
      if (c.Moving)
        ++(kind == 0 ? movingQuats : movingVecs);
    }
    if (movingQuats != h.MovingQuats || movingVecs != h.MovingVecs)
    {
      why = "its moving channels aren't the number its header says";
      return false;
    }
    // The key times: rising from 0 to the last frame. (2026-11-29) A single pose's one key is at 0 whatever its last
    // frame: the cache's single-frame clips (FRAM) have one key at frame 0 and an EndFrame of 0 or 1 (1 on 40 of 48)
    uint16_t const* times = reinterpret_cast<uint16_t const*>(p + timesAt);
    if (times[0] != 0 || (h.Keys > 1 && times[h.Keys - 1] != row.EndFrame))
    {
      why = Format("its key times run from %u to %u, not from 0 to its last frame %u", (unsigned)times[0],
        (unsigned)times[h.Keys - 1], (unsigned)row.EndFrame);
      return false;
    }
    for (uint32_t k = 1; k < h.Keys; ++k)
      if (times[k] <= times[k - 1])
      {
        why = Format("its key times don't rise at key %u (%u after %u)", k, (unsigned)times[k], (unsigned)times[k - 1]);
        return false;
      }
    // Every value a number, and of a size a turn or a move can have. (2026-11-29) Without the size check, finite moves
    // near the float limit made infinite and NaN locals (their straight blend and the root's sums overflow); the
    // largest value in the game's clips is about 4.4e4 (a move, in metres), and stored turns are unit
    float const* values = reinterpret_cast<float const*>(p + constAt);
    size_t floats = (size_t)h.ConstFloats + (size_t)h.Keys * h.RowFloats;
    for (size_t k = 0; k < floats; ++k)
    {
      if (!std::isfinite(values[k]))
      {
        why = Format("its value %zu isn't a number", k);
        return false;
      }
      if (fabsf(values[k]) > MaxValue)
      {
        why = Format("its value %zu (%g) is too big for a turn or a move", k, (double)values[k]);
        return false;
      }
    }
    // The list: each channel's name and role
    if (channels && (!list || !nameOf))
    {
      why = "its channels' list is missing";
      return false;
    }
    d.Turns.clear();
    d.Moves.clear();
    d.AnyMoving = false;
    for (uint32_t k = 0; k < channels; ++k)
    {
      uint16_t role = (uint16_t)(list[k] & RoleMask), id = (uint16_t)(list[k] & NameMask);
      if (role != RoleTurn && role != RoleMove && role != RoleNotPlayed)
      {
        why = Format("its channel %u's role in the list (0x%04X) isn't known", k, (unsigned)role);
        return false;
      }
      if ((role == RoleTurn && ch[k].Kind != 0) || (role == RoleMove && ch[k].Kind != 1))
      {
        why = Format("its channel %u's role in the list isn't its kind", k);
        return false;
      }
      if (role == RoleNotPlayed || id == NameUnnamed)
        continue;
      char const* name = nameOf(user, id);
      if (!name)
      {
        why = Format("its channel %u's name (%u) isn't in the list", k, (unsigned)id);
        return false;
      }
      Data::Channel c;
      c.Name = name;
      c.Moving = ch[k].Moving != 0;
      c.At = c.Moving ? (int32_t)ch[k].Offset : ~(int32_t)ch[k].Offset;
      d.AnyMoving |= c.Moving;
      (role == RoleTurn ? d.Turns : d.Moves).push_back(c);
    }
    d.Keys = h.Keys;
    d.EndFrame = row.EndFrame;
    d.Cycle = (row.Kinds & KindCycle) != 0;
    d.Fps = row.Fps;
    d.KeyTimes = times;
    d.Const = values;
    d.Rows = reinterpret_cast<float const*>(p + rowsAt);
    d.RowFloats = h.RowFloats;
    return true;
  }
}

std::shared_ptr<pose_game_clips::Data const> pose_game_clips::FromBlob(std::vector<char>&& blob,
  game_anims_format::RowRec const& row, uint16_t const* list, char const* (*nameOf)(void* user, uint16_t id), void* user,
  size_t counted, std::string& why)
{
  std::shared_ptr<Data> d;
  try
  {
    d = std::make_shared<Data>();
  }
  catch (...)
  {
    std::vector<char>().swap(blob);
    if (counted && OnFree)
      OnFree(counted);
    try { why = "out of memory"; } catch (...) {}
    return nullptr;
  }
  // From here the Data holds the count: a failure lets it go, and its destructor hands the count back
  d->Counted = counted;
  d->Blob = std::move(blob);
  try
  {
    if (!Parse(*d, row, list, nameOf, user, why))
      return nullptr;
  }
  catch (...)
  {
    try { why = "out of memory"; } catch (...) {}
    return nullptr;
  }
  return d;
}

void pose_game_clips::KeysAt(Data const& d, double frame, uint32_t& a, uint32_t& b, float& frac)
{
  a = b = 0;
  frac = 0.f;
  uint32_t n = d.Keys;
  uint16_t const* kt = d.KeyTimes;
  if (!n || !kt)
    return;
  if (!std::isfinite(frame))
    frame = 0.0;
  // The last key at or before a whole frame (key 0 is at 0)
  auto last = [&](int whole) -> uint32_t
  {
    uint32_t lo = 0, hi = n - 1;
    while (lo < hi)
    {
      uint32_t mid = (lo + hi + 1) / 2;
      if ((int)kt[mid] <= whole)
        lo = mid;
      else
        hi = mid - 1;
    }
    return lo;
  };
  if (!d.Cycle)
  {
    float f = (float)frame;
    if (0.f > f)
      return;
    if (f >= (float)kt[n - 1])
    {
      a = b = n - 1;
      return;
    }
    int whole = (int)floorf(f);
    a = last(whole);
    b = a + 1;
    frac = (f - (float)kt[a]) / (float)((int)kt[b] - (int)kt[a]);
    return;
  }
  // Cycle: wrapped into [0, EndFrame + 1) as the game does it (a whole number of lengths added below 0, the whole
  // frames taken modulo the length above it, the fraction kept)
  int length = (int)d.EndFrame + 1;
  if (fabs(frame) >= 8388608.0)   // (far out: brought near first, where single precision still has fractions)
  {
    frame = fmod(frame, (double)length);
    if (frame < 0.0)
      frame += length;
  }
  float f = (float)frame;
  int whole = (int)floorf(f);
  if (0.f > f)
  {
    f += (float)((1 - whole / length) * length);
    whole = (int)floorf(f);
  }
  if (whole >= length)
  {
    float part = f - (float)whole;
    whole %= length;
    f = (float)whole + part;
  }
  a = last(whole);
  b = a + 1;
  if (b >= n)
  {
    b = 0;
    frac = f - (float)whole;
    return;
  }
  frac = (f - (float)kt[a]) / (float)((int)kt[b] - (int)kt[a]);
}

void pose_game_clips::Turn(Data const& d, Data::Channel const& c, uint32_t a, uint32_t b, float frac, float q[4])
{
  float const* qa = ValueAt(d, c, a);
  if (c.At < 0 || a == b || frac == 0.f)
  {
    memcpy(q, qa, 4 * sizeof(float));
    QNorm(q);
    return;
  }
  float const* qb = ValueAt(d, c, b);
  float dot = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
  float sign = dot < 0.f ? -1.f : 1.f;
  for (int k = 0; k < 4; ++k)
    q[k] = qa[k] + (sign * qb[k] - qa[k]) * frac;
  QNorm(q);
}

void pose_game_clips::Move(Data const& d, Data::Channel const& c, uint32_t a, uint32_t b, float frac, float t[3])
{
  float const* ta = ValueAt(d, c, a);
  if (c.At < 0 || a == b || frac == 0.f)
  {
    memcpy(t, ta, 3 * sizeof(float));
    return;
  }
  float const* tb = ValueAt(d, c, b);
  for (int k = 0; k < 3; ++k)
    t[k] = ta[k] + (tb[k] - ta[k]) * frac;
}

bool pose_game_clips::SameFace(float const* leftA, float const* rightA, float const* leftB, float const* rightB)
{
  const float Near = 0.0003f;   // (the closest two characters' eyes are 0.39 mm apart)
  return Apart(leftA, leftB) < Near && Apart(rightA, rightB) < Near;
}

float const* pose_game_clips::RestPlace(int rest, char const* bone)
{
  if (rest < 0 || rest >= pose_rest::RestCount || !bone)
    return nullptr;
  pose_rest::Rest const& r = pose_rest::Rests[rest];
  for (pose_skeletons::Skeleton const& s : pose_skeletons::Skeletons)
    if (s.Bones == r.Bones && !strcmp(s.Asset, r.Fits))
      for (int i = 0; i < s.Bones; ++i)
        if (!strcmp(s.Names[i], bone))
          return r.LocalT[i];
  return nullptr;
}

int pose_game_clips::RestFace(float const* leftEye, float const* rightEye)
{
  const float Near = 0.0001f;
  for (int r = 0; r < pose_rest::RestCount; ++r)
  {
    float const* left = RestPlace(r, "LeftEye");
    float const* right = RestPlace(r, "RightEye");
    if (left && right && Apart(left, leftEye) < Near && Apart(right, rightEye) < Near)
      return r;
  }
  return -1;
}

void pose_game_clips::TurnLid(float const* q, float const* arm, float* t)
{
  float turned[3];
  QRot(q, arm, turned);
  for (int k = 0; k < 3; ++k)
    t[k] += turned[k] - arm[k];
}

namespace
{
  // The key where bones turn least, all of them together (a face bone's turn at rest is none)
  uint32_t LeastTurned(Data const& d, pose_clips::Fit const& fit, short const* bones, int count)
  {
    uint32_t least = 0;
    float most = -1.f;
    for (uint32_t k = 0; k < d.Keys; ++k)
    {
      float w = 0.f;
      for (int n = 0; n < count; ++n)
        if (bones[n] >= 0 && fit.TurnChannel[bones[n]] >= 0)
        {
          float const* q = ValueAt(d, d.Turns[fit.TurnChannel[bones[n]]], k);
          w += q[3] * q[3] / (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] + 1e-30f);
        }
      if (w > most)
      {
        most = w;
        least = k;
      }
    }
    return least;
  }

  // FitLocal's face (its channels found): the clip's and the body's faces told by their eyes; another's clip gets each
  // face bone's way from its place on the clip's face at rest (a known face's, else at the key where it turns least; the
  // lids one key) to its place on the body's (a known face's, else the pose taken's, the clip's turn then on top of its)
  void FitFace(Data const& d, int bones, char const* const* names, bool const* held, bool const* face,
    float const (*base)[8], pose_clips::Fit& fit)
  {
    static char const* const Eyes[2] = { "LeftEye", "RightEye" };
    static char const* const Lids[4] = { "LeftUpEyelid", "LeftLowEyelid", "RightUpEyelid", "RightLowEyelid" };
    // (the clips without the eyes' places are Faith's, the first rest pose)
    float const* clipEye[2] = { pose_game_clips::RestPlace(0, Eyes[0]), pose_game_clips::RestPlace(0, Eyes[1]) };
    bool moves = false;
    for (int i = 0; i < bones; ++i)
    {
      if (!face[i] || (held && !held[i]) || !names[i])
        continue;
      moves |= fit.MoveChannel[i] >= 0;
      for (int k = 0; k < 4; ++k)
        if (!strcmp(names[i], Lids[k]))
          fit.Lid[k] = (short)i;
      for (int k = 0; k < 2; ++k)
        if (!strcmp(names[i], Eyes[k]))
        {
          fit.Eye[k] = (short)i;
          if (fit.MoveChannel[i] >= 0)
            clipEye[k] = ValueAt(d, d.Moves[fit.MoveChannel[i]], 0);
        }
    }
    if (!moves || fit.Eye[0] < 0 || fit.Eye[1] < 0)
      return;
    float const* bodyEye[2] = { base[fit.Eye[0]], base[fit.Eye[1]] };
    if (!clipEye[0] || !clipEye[1])
      return;
    int from = pose_game_clips::RestFace(clipEye[0], clipEye[1]);
    int to = pose_game_clips::RestFace(bodyEye[0], bodyEye[1]);
    bool same = pose_game_clips::SameFace(clipEye[0], clipEye[1], bodyEye[0], bodyEye[1]);
    // (some of the Protector's clips have his eyes but other lids; a face's own poses move a lower lid 4.4 mm at most)
    for (int lid : { fit.Lid[1], fit.Lid[3] })
      if (to < 0 && lid >= 0 && fit.MoveChannel[lid] >= 0)
        same &= Apart(ValueAt(d, d.Moves[fit.MoveChannel[lid]], 0), base[lid]) < 0.008f;
    if (same)
      return;
    fit.FaceOther = true;
    fit.FaceKnown = from >= 0;
    uint32_t open = LeastTurned(d, fit, fit.Lid, 4);
    for (int i = 0; i < bones; ++i)
    {
      short turn = fit.TurnChannel[i], move = fit.MoveChannel[i];
      if (!face[i] || (turn < 0 && move < 0))
        continue;
      if (to < 0 && i != fit.Eye[0] && i != fit.Eye[1])
        memcpy(fit.RestLocalQ[i], base[i] + 4, sizeof(fit.RestLocalQ[i]));
      if (move < 0)
        continue;
      float const* there = pose_game_clips::RestPlace(from, names[i]);
      if (!there)
      {
        short bone = (short)i;
        bool lid = std::find(fit.Lid, fit.Lid + 4, bone) != fit.Lid + 4;
        there = ValueAt(d, d.Moves[move], lid ? open : LeastTurned(d, fit, &bone, 1));
      }
      float const* here = pose_game_clips::RestPlace(to, names[i]);
      if (!here)
        here = base[i];
      for (int k = 0; k < 3; ++k)
        fit.RestLocalT[i][k] = here[k] - there[k];
    }
    for (int n = 0; n < 2; ++n)
      for (int k = 0; k < 3; ++k)
        fit.RestLocalT[fit.Eye[n]][k] = bodyEye[n][k] - clipEye[n][k];
  }
}

bool pose_game_clips::FitLocal(Data const& d, int bones, char const* const* names, short const* parents, int root,
  bool const* held, bool const* face, pose_clips::Fit& fit, char const* label, float const (*base)[8])
{
  using namespace pose_clips;
  fit = Fit();
  for (int i = 0; i < MaxBones; ++i)
  {
    fit.Source[i] = fit.Follows[i] = fit.TwistOf[i] = -1;
    fit.TurnChannel[i] = fit.MoveChannel[i] = -1;
    fit.Use[i] = UseTaken;
    fit.TwistKind[i] = 0;
    fit.TwistShare[i] = 0.f;
    for (int k = 0; k < 3; ++k)
      fit.Align[i][k] = fit.FollowTurn[i][k] = fit.RestLocalQ[i][k] = fit.RestLocalT[i][k] = 0.f;
    fit.Align[i][3] = fit.FollowTurn[i][3] = fit.RestLocalQ[i][3] = 1.f;
  }
  fit.Local = true;
  fit.HipsScale = 1.f;
  fit.RestHipsY = 0.f;
  fit.ClipTurns = (int)d.Turns.size();
  std::string body = label && *label ? label : "the body";
  if (bones > MaxBones)
  {
    fit.Report = "its skeleton is too big";
    return false;
  }
  if (bones <= 0 || !names)
  {
    fit.Report = "its skeleton has no bones";
    return false;
  }
  auto channel = [&](std::vector<Data::Channel> const& list, char const* name) -> short
  {
    if (!name)
      return -1;
    for (size_t k = 0; k < list.size() && k < 0x7FFF; ++k)
      if (list[k].Name == name)
        return (short)k;
    return -1;
  };
  int heldCount = 0;
  std::vector<char> turnOfBone(d.Turns.size(), 0);
  for (int i = 0; i < bones; ++i)
  {
    short t = channel(d.Turns, names[i]);
    if (t >= 0)
      turnOfBone[t] = 1;   // (a bone of the skeleton's, held or not: the body's own)
    if (held && !held[i])
      continue;
    ++heldCount;
    short m = channel(d.Moves, names[i]);
    fit.TurnChannel[i] = t;
    fit.MoveChannel[i] = m;
    if (t < 0 && m < 0)
      continue;
    fit.Use[i] = UseLocal;
    if (t >= 0)
      ++fit.Driven;
    bool isFace = face && face[i];
    if (isFace)
    {
      fit.FaceDriven = true;
      if ((t >= 0 && d.Turns[t].Moving) || (m >= 0 && d.Moves[m].Moving))
        fit.FaceMoves = true;
    }
  }
  if (root >= 0 && root < bones && (fit.TurnChannel[root] >= 0 || fit.MoveChannel[root] >= 0))
  {
    fit.TargetHips = root;
    int p = parents ? parents[root] : -1;
    if (p >= 0 && p < bones)
    {
      fit.ParentTurn = channel(d.Turns, names[p]);
      fit.ParentMove = channel(d.Moves, names[p]);
    }
    if (fit.TurnChannel[root] >= 0)
      Turn(d, d.Turns[fit.TurnChannel[root]], 0, 0, 0.f, fit.RestHipsQ);
  }
  if (face && base)
    FitFace(d, bones, names, held, face, base, fit);
  // The clip's turns of bones the skeleton hasn't (its placement bones, the root's parent among them, are its own:
  // not held, or played through the root, but not another body's)
  std::string missing;
  int listed = 0;
  for (size_t k = 0; k < d.Turns.size(); ++k)
  {
    if (turnOfBone[k])
      continue;
    ++fit.Unmatched;
    if (listed < 10)
      missing += (listed ? ", " : "") + d.Turns[k].Name;
    else if (listed == 10)
      missing += ", ...";
    ++listed;
  }
  fit.Ok = fit.Driven > 0;
  fit.Report = Format("%d of %s's %d held bones turn as the clip has them; %d of the clip's %d turned bones aren't %s's",
    fit.Driven, body.c_str(), heldCount, fit.Unmatched, fit.ClipTurns, body.c_str());
  if (!missing.empty())
    fit.Report += ": " + missing;
  return fit.Ok;
}

namespace
{
  // A face bone of another face's clip on the body's face (SampleLocal; out: its local in the pose taken)
  void OtherFaceBone(Data const& d, pose_clips::Fit const& fit, int bone, uint32_t a, uint32_t b, float frac, float* out)
  {
    short turn = fit.TurnChannel[bone], move = fit.MoveChannel[bone];
    bool eye = bone == fit.Eye[0] || bone == fit.Eye[1];
    if (!eye && !fit.FaceKnown && !(turn >= 0 && d.Turns[turn].Moving) && !(move >= 0 && d.Moves[move].Moving))
      return;
    float q[4] = { 0.f, 0.f, 0.f, 1.f };
    if (turn >= 0)
    {
      pose_game_clips::Turn(d, d.Turns[turn], a, b, frac, q);
      QMul(q, fit.RestLocalQ[bone], out + 4);
      QNorm(out + 4);
    }
    if (eye)
      LimitEye(out + 4);
    if (move < 0)
      return;
    pose_game_clips::Move(d, d.Moves[move], a, b, frac, out);
    for (int k = 0; k < 3; ++k)
      out[k] += fit.RestLocalT[bone][k];
    for (int n = 0; n < 4; ++n)
      if (bone == fit.Lid[n])
      {
        float const* ofLid = fit.RestLocalT[bone];
        float const* ofEye = fit.RestLocalT[fit.Eye[n / 2]];
        float arm[3] = { ofLid[0] - ofEye[0], ofLid[1] - ofEye[1], ofLid[2] - ofEye[2] };
        pose_game_clips::TurnLid(q, arm, out);
      }
  }
}

void pose_game_clips::SampleLocal(Data const& d, pose_clips::Fit const& fit, double seconds, int lengths, bool faceFromClip,
  int count, unsigned int const* list, int root, bool const* face, float const (*base)[8], float (*local)[8],
  float hipsMove[3])
{
  using namespace pose_clips;
  uint32_t a = 0, b = 0;
  float frac = 0.f;
  KeysAt(d, seconds * (double)d.Fps, a, b, frac);
  hipsMove[0] = hipsMove[1] = hipsMove[2] = 0.f;
  if (root >= 0 && root < MaxBones)
    hipsMove[1] = base[root][1];
  for (int n = 0; n < count; ++n)
  {
    int i = (int)list[n];
    if (i < 0 || i >= MaxBones)
      continue;
    float* out = local[i];
    memcpy(out, base[i], 8 * sizeof(float));
    if (fit.Use[i] != UseLocal)
      continue;
    short turn = fit.TurnChannel[i], move = fit.MoveChannel[i];
    if (i == root && fit.TargetHips == root)
    {
      // The root: its own turn and move carried by its parent's (the trajectory's), from the parent's key 0
      float a0q[4] = { 0.f, 0.f, 0.f, 1.f }, atq[4] = { 0.f, 0.f, 0.f, 1.f }, a0t[3] = { 0.f, 0.f, 0.f },
        att[3] = { 0.f, 0.f, 0.f }, htq[4], htt[3], h0t[3];
      if (fit.ParentTurn >= 0 && fit.ParentTurn < (int)d.Turns.size())
      {
        Turn(d, d.Turns[fit.ParentTurn], 0, 0, 0.f, a0q);
        Turn(d, d.Turns[fit.ParentTurn], a, b, frac, atq);
      }
      if (fit.ParentMove >= 0 && fit.ParentMove < (int)d.Moves.size())
      {
        Move(d, d.Moves[fit.ParentMove], 0, 0, 0.f, a0t);
        Move(d, d.Moves[fit.ParentMove], a, b, frac, att);
      }
      if (turn >= 0 && turn < (int)d.Turns.size())
        Turn(d, d.Turns[turn], a, b, frac, htq);
      else
        memcpy(htq, fit.RestHipsQ, sizeof(htq));   // (no turn of its own: upright, as its key 0 is taken to be)
      if (move >= 0 && move < (int)d.Moves.size())
      {
        Move(d, d.Moves[move], a, b, frac, htt);
        Move(d, d.Moves[move], 0, 0, 0.f, h0t);
      }
      else
      {
        memcpy(htt, base[i], sizeof(htt));
        memcpy(h0t, base[i], sizeof(h0t));
      }
      float inverse[4], q[4], r[4], carried[3], sum[3], t[3];
      QConj(a0q, inverse);
      QMul(inverse, atq, q);
      QMul(q, htq, r);
      QNorm(r);
      QRot(atq, htt, carried);
      for (int k = 0; k < 3; ++k)
        sum[k] = att[k] + carried[k] - a0t[k];
      QRot(inverse, sum, t);
      memcpy(out, t, sizeof(t));
      memcpy(out + 4, r, sizeof(r));
      hipsMove[0] = t[0] - h0t[0];
      hipsMove[1] = t[1];
      hipsMove[2] = t[2] - h0t[2];
      continue;
    }
    bool isFace = face && face[i];
    if (isFace && !faceFromClip)
      continue;
    if (isFace && fit.FaceOther && lengths == LengthsBodyFaceClip)
    {
      OtherFaceBone(d, fit, i, a, b, frac, out);
      continue;
    }
    if (turn >= 0 && turn < (int)d.Turns.size())
    {
      Turn(d, d.Turns[turn], a, b, frac, out + 4);
      if (isFace && lengths == LengthsBodyFaceClip && (i == fit.Eye[0] || i == fit.Eye[1]))
        LimitEye(out + 4);
    }
    if (move < 0 || move >= (int)d.Moves.size())
      continue;
    float t[3];
    if (isFace)
    {
      Move(d, d.Moves[move], a, b, frac, t);
      if (lengths == LengthsBodyFaceFromTaken)
      {
        float t0[3];
        Move(d, d.Moves[move], 0, 0, 0.f, t0);
        for (int k = 0; k < 3; ++k)
          out[k] = base[i][k] + (t[k] - t0[k]);
      }
      else
        memcpy(out, t, sizeof(t));
    }
    else if (lengths == LengthsClip)
    {
      Move(d, d.Moves[move], a, b, frac, t);
      memcpy(out, t, sizeof(t));
    }
  }
}
