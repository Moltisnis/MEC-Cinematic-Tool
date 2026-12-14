// The Timeline's Animation rows (2026-12-01, Sequencer 2c.1; their state: PoseAnimRow.inl, their math: AnimSections.h).
// Included at the end of PoseEditor.cpp, outside its namespace: the rows' work in that namespace (opened again here),
// then pose_editor's calls for the Timeline window.
//
// Each frame (KeepHeld, the game thread, under g_Mutex) a row on with a section makes its pose at the camera track's
// time (g_ClipTrackTime, as the keyframes on that clock take it; with none given, the time it was given last): the
// sections playing then (and the one held after its end), each sampled by its own slot (a ClipPlay fitted to this
// skeleton, made by MakeClipPose as the Pose window's clip is: started where the section before it left the Hips and
// faced as it left them (ChainAnimRow), the first where the pose taken stands), mixed by their weights with the pose
// taken's (MixBone: the
// translations by weight, the turns summed on one side and normalized). That pose is the base under the edits and the
// keyframes (BaseOf), in place of the Pose window's clip, which waits meanwhile (KeepHeld doesn't advance it).

#include <locale.h>

namespace
{
  unsigned g_AnimSerial = 0;                 // the rows' Undo steps' serials (all rows: a newer step, a bigger one)

  unsigned NextAnimSerial()
  {
    if (++g_AnimSerial == 0)
      ++g_AnimSerial;
    return g_AnimSerial;
  }

  // A new section's Id (2c.1.1): never 0 (a new one's, SetAnimSections), nor one on the row (its counter wrapping
  // after 4 billion: the 64 sections at most are passed over)
  unsigned NewAnimId(AnimRow& a)
  {
    for (;;)
    {
      unsigned id = a.NextId++;
      bool used = id == 0;
      for (size_t k = 0; k < a.Sections.size() && !used; ++k)
        used = a.Sections[k].Spec.Id == id;
      if (!used)
        return id;
    }
  }

  bool AnimDrives(Held const& h)
  {
    return h.Anim.Drives && h.Anim.LocalOk;
  }

  bool AnimRowOn(Held const& h)
  {
    return h.Anim.On && !h.Anim.Sections.empty();
  }

  // (the review of 2c.1) the Pose window's clip on and playing, not waiting for the row: what "a clip plays" means for
  // the bones' grab, the hand-over check and the summary (a waiting clip keeps its On and Playing for when it's back)
  bool ClipLive(Held const& h)
  {
    return h.Clip.On && h.Clip.Playing && !AnimRowOn(h);
  }

  // (the review of 2c.1) the "+" list's clips, by their place in the list it last made (its generation in the keys):
  // never a clip read later at a freed one's address
  std::vector<std::weak_ptr<pose_clips::Clip const>> g_AnimChoiceClips;
  unsigned g_AnimChoiceGen = 0;
  const size_t MaxOrphanSteps = 8;           // Undo steps holding a game clip no longer on the row or the Pose window,
                                             // kept at most this far back (its bytes count in the live budget)

  // A clip a row's sections wait for, by its key (one read at a time, g_ClipLoad)
  struct AnimRead
  {
    int HeldId = 0;
    std::string Key;
    bool Game = false;
    std::string Why;                         // what its sections say (set on them when it changes)
  };
  std::vector<AnimRead> g_AnimReads;
  ULONGLONG g_AnimReadsLookAt = 0;           // the reads all wait for the game's list: looked at again from then

  std::string AnimClipName(pose_clips::Clip const* clip)
  {
    if (!clip)
      return "(no clip)";
    return clip->FromGame ? clip->Take : clip->File;
  }

  // A clip key as shown: a file's name; a game clip's name from "game:<bank>:<id>:<name>[#n]" as "<name>[ #n]"
  std::string AnimKeyLabel(std::string const& key, bool game)
  {
    if (!game)
      return key;
    size_t at = 0;
    for (int k = 0; k < 3 && at != std::string::npos; ++k)
      at = key.find(':', k == 0 ? 0 : at + 1);
    std::string name = at == std::string::npos ? key : key.substr(at + 1);
    size_t hash = name.find_last_of('#');
    if (hash != std::string::npos && hash + 1 < name.size() &&
      name.find_first_not_of("0123456789", hash + 1) == std::string::npos)
      name = name.substr(0, hash) + " #" + name.substr(hash + 1);
    return name;
  }

  // A section's read-only spec fields from its clip (none yet: from its key, its length the longest end offset it had)
  void FillAnimInfo(AnimRun& run)
  {
    run.Spec.Name = run.Clip ? AnimClipName(run.Clip.get()) : AnimKeyLabel(run.ClipKey, run.FromGame);
    if (!run.Clip)
      run.KnownLength = (std::max)(run.KnownLength, (std::max)(run.Spec.S.ClipTo, 0.0));
    run.Spec.ClipLength = run.Clip ? run.Clip->Length() : run.KnownLength;
    run.Spec.FromGame = run.Clip ? run.Clip->FromGame : run.FromGame;
  }

  void ClearAnimRow(Held& h)
  {
    AnimRow& a = h.Anim;
    a.Sections.clear();
    a.Slots.clear();
    a.Undo.clear();
    a.Redo.clear();
    a.StashFor = 0;
    a.StashRedo.clear();
    a.StashOldest.clear();
    a.DominantId = 0;
    a.DominantRun = 0;
    a.Jumped = false;
    a.LastLook.clear();
    a.LastLookOk = false;
    a.ChainOk = false;
    a.ChainUsable.clear();
    g_AnimReads.erase(std::remove_if(g_AnimReads.begin(), g_AnimReads.end(), [&h](AnimRead const& r)
      { return r.HeldId == h.Id; }), g_AnimReads.end());
    a.On = true;
    a.Time = 0.0;
    a.TimeOk = false;
    a.Drives = a.Moving = a.LocalOk = false;
    ++a.Revision;
  }

  // A step of the row's Undo: its sections as they are now (Redo emptied: a new change). What that lets go (Redo, the
  // oldest steps) is kept aside until the next step, for AnimDropStep. The oldest steps go too while one more than
  // MaxOrphanSteps back holds a game clip no longer on the row or the Pose window (the review of 2c.1: their bytes
  // count in game_anims' live budget, and nothing shown would say what holds them). With voices: a step of the
  // character's Voices row instead (its sections as they are now).
  void PushAnimStep(Held& h, unsigned serial, bool voices = false)
  {
    AnimRow& a = h.Anim;
    AnimStep step;
    step.Serial = serial;
    if (voices)
    {
      step.HasVoices = true;
      step.Voices = SnapVoices(h);
    }
    else
    {
      step.Sections = a.Sections;
      step.On = a.On;
    }
    a.StashFor = serial;
    a.StashRedo = std::move(a.Redo);
    a.Redo.clear();
    a.StashOldest.clear();
    a.Undo.push_back(std::move(step));
    size_t drop = a.Undo.size() > MaxAnimSteps ? a.Undo.size() - MaxAnimSteps : 0;
    // (a game clip still held where it shows: any posed character's clip or row; the second review of 2c.1: dropping
    // steps would free nothing then)
    auto shown = [&](pose_clips::Clip const* clip)
    {
      for (int i = 0; i < MaxHeld; ++i)
      {
        Held const& g = g_Held[i];
        if (!g.Used || g.Restoring)
          continue;
        if (g.Clip.Clip.get() == clip)
          return true;
        for (AnimRun const& now : g.Anim.Sections)
          if (now.Clip.get() == clip)
            return true;
      }
      return false;
    };
    auto orphan = [&](AnimStep const& s)
    {
      for (AnimRun const& run : s.Sections)
        if (run.Clip && run.Clip->FromGame && !shown(run.Clip.get()))
          return true;
      return false;
    };
    for (size_t k = 0; k + MaxOrphanSteps < a.Undo.size(); ++k)
      if (orphan(a.Undo[k]))
        drop = (std::max)(drop, k + 1);
    for (size_t k = 0; k < drop; ++k)
      a.StashOldest.push_back(std::move(a.Undo[k]));
    a.Undo.erase(a.Undo.begin(), a.Undo.begin() + (std::ptrdiff_t)drop);
  }

  // A section's slot: its clip fitted to this skeleton once (another slot's fit of the same clip copied, else FitTo for
  // a file's clip, FitLocal for a game clip, as KeepClipLoad and KeepGameClipLoad do), made when first asked for and
  // again when its clip changed (an Undo). Its Usable and Why kept on the section.
  ClipPlay* AnimSlotPlay(Held& h, AnimRun& run)
  {
    AnimRow& a = h.Anim;
    if (!run.Clip)
    {
      run.Spec.Usable = false;
      std::string const& why = run.ClipWhy.empty() ? std::string("its clip isn't read") : run.ClipWhy;
      if (run.Spec.Why != why)
        run.Spec.Why = why;
      return nullptr;
    }
    size_t at = a.Slots.size();
    for (size_t k = 0; k < a.Slots.size(); ++k)
      if (a.Slots[k].Id == run.Spec.Id)
      {
        at = k;
        break;
      }
    if (at == a.Slots.size())
    {
      a.Slots.push_back(AnimSlot());
      a.Slots.back().Id = run.Spec.Id;
    }
    if (!a.Slots[at].Play || a.Slots[at].Play->Clip != run.Clip)
    {
      // (about 55 KB: not had, the section plays as nothing and says so; tried again next frame)
      std::unique_ptr<ClipPlay> play;
      try
      {
        play.reset(new ClipPlay());
      }
      catch (...)
      {
        play.reset();
      }
      if (!play)
      {
        a.Slots[at].Play.reset();
        run.Spec.Usable = false;
        run.Spec.Why = "there was no memory for its clip's pose";
        return nullptr;
      }
      play->Clip = run.Clip;
      ClipPlay const* same = nullptr;
      for (size_t k = 0; k < a.Slots.size() && !same; ++k)
        if (k != at && a.Slots[k].Play && a.Slots[k].Play->Clip == run.Clip)
          same = a.Slots[k].Play.get();
      if (same)
        play->Fit = same->Fit;
      else
      {
        pose_skeletons::Skeleton const& s = pose_skeleton_live::At(h.Skeleton);
        if (run.Clip->FromGame)
        {
          if (run.Clip->Game)
            pose_game_clips::FitLocal(*run.Clip->Game, h.Bones, s.Names, s.Parents, h.Root, h.InHeld, h.Face, play->Fit,
              h.Label, h.Base);
        }
        else
          pose_clips::FitTo(*run.Clip, s.Asset, h.Asset, h.Bones, s.Names, s.Parents, &h.Base[0][0], play->Fit);
        util::log::Write("Pose: %s 0x%I64X: the Animation row's %s fitted: %s", h.Label, h.Entity,
          AnimClipName(run.Clip.get()).c_str(), play->Fit.Report.c_str());
      }
      play->On = play->Fit.Ok;
      play->Playing = false;
      play->Loop = false;
      play->Clock = ClipTrackTime;
      play->TravelYawOk = false;
      play->TravelShift[0] = play->TravelShift[1] = 0.f;
      play->LocalOk = false;
      a.Slots[at].Play = std::move(play);
    }
    ClipPlay* c = a.Slots[at].Play.get();
    run.Spec.Usable = c->Clip && c->Fit.Ok;
    // (set only when it changes: this runs each frame for each section; the camera session's check of 2c.1)
    char const* why = run.Spec.Usable ? "" : (c->Fit.Report.empty() ? "its clip doesn't fit this skeleton" :
      c->Fit.Report.c_str());
    if (run.Spec.Why != why)
      run.Spec.Why = why;
    return c;
  }

  // The slots as the sections are: a deleted section's gone, each section's made (fitted once)
  void SyncAnimSlots(Held& h)
  {
    AnimRow& a = h.Anim;
    a.Slots.erase(std::remove_if(a.Slots.begin(), a.Slots.end(), [&a](AnimSlot const& slot)
    {
      for (AnimRun const& run : a.Sections)
        if (run.Spec.Id == slot.Id)
          return false;
      return true;
    }), a.Slots.end());
    for (AnimRun& run : a.Sections)
      AnimSlotPlay(h, run);
  }

  // A slot set for a section at a clip time: its Hips, a game clip's lengths and face, faced as the pose taken's Hips
  // (FaceClip) turned by its ChainYaw, its Hips across the ground at its ChainPlace (not chained: where the pose taken
  // has them). Its travel turned about its clip's start by the heading now, with no shift kept from frames before (the
  // same time, the same place, however the playhead got there)
  void PlaceAnimSlot(Held& h, AnimRun const& run, ClipPlay& c, double clipTime)
  {
    c.TravelYawOk = false;
    c.TravelShift[0] = c.TravelShift[1] = 0.f;
    c.Time = clipTime;
    c.Loop = false;
    c.On = c.Fit.Ok;
    c.Hips = run.Spec.Hips == ClipTravel ? ClipTravel : ClipStay;
    c.Lengths = run.Lengths;
    c.FaceFromClip = run.FaceFromClip >= 0 ? run.FaceFromClip != 0 : c.Fit.FaceMoves;
    FaceClip(h, c);
    if (run.Chained && run.ChainYaw != 0.f)
    {
      float turn[4] = { 0.f, sinf(run.ChainYaw * 0.5f), 0.f, cosf(run.ChainYaw * 0.5f) }, faced[4];
      QMul(turn, c.Facing, faced);
      QNorm(faced);
      memcpy(c.Facing, faced, sizeof(faced));
    }
    if (h.Root >= 0)
    {
      c.Anchor[0] = run.Chained ? run.ChainPlace[0] : h.Base[h.Root][0];
      c.Anchor[1] = run.Chained ? run.ChainPlace[1] : h.Base[h.Root][2];
    }
  }

  // A slot's pose at a clip time (MakeClipPose: a file's or a game clip's). False: none (its clip doesn't fit)
  bool AnimSlotPose(Held& h, AnimRun& run, double clipTime, ClipPlay*& out)
  {
    out = AnimSlotPlay(h, run);
    if (!out || !out->Clip || !out->Fit.Ok)
      return false;
    PlaceAnimSlot(h, run, *out, clipTime);
    MakeClipPose(h, *out);
    return out->LocalOk;
  }

  float WrapAngle(float a)
  {
    const float pi = 3.14159265f;
    if (!std::isfinite(a))
      return 0.f;
    a = fmodf(a, 2.f * pi);
    return a > pi ? a - 2.f * pi : (a < -pi ? a + 2.f * pi : a);
  }

  // (2c.1.1) what a mix shows, part by part (AnimLook): its sections' clips and settings at their clip times; a part
  // whose clip doesn't fit shows the pose taken (as KeepAnimRow mixes it: the second review). Returns the pose taken's
  // weight
  double LookOf(Held const& h, anim_sections::Mix const& m, std::vector<AnimLook>& out)
  {
    AnimRow const& a = h.Anim;
    out.clear();
    double base = m.BaseWeight;
    for (anim_sections::Part const& p : m.Parts)
    {
      if (p.Index < 0 || p.Index >= (int)a.Sections.size() || !a.Sections[(size_t)p.Index].Spec.Usable)
      {
        base += p.Weight;
        continue;
      }
      AnimRun const& run = a.Sections[(size_t)p.Index];
      AnimLook look;
      look.Clip = run.Clip.get();
      look.Hips = run.Spec.Hips;
      // (where it starts from the pose taken's Hips: a split's second part, chained to its first, starts where it does;
      // the pose taken moved moves every start alike)
      bool from = run.Chained && h.Root >= 0;
      look.Place[0] = from ? run.ChainPlace[0] - h.Base[h.Root][0] : 0.f;
      look.Place[1] = from ? run.ChainPlace[1] - h.Base[h.Root][2] : 0.f;
      look.Yaw = run.Chained ? run.ChainYaw : 0.f;
      look.Lengths = run.Lengths;
      look.FaceFromClip = run.FaceFromClip;
      look.ClipTime = p.ClipTime;
      look.Rate = run.Spec.S.Rate;
      look.Weight = p.Weight;
      out.push_back(look);
    }
    return base;
  }

  bool LookAlike(AnimLook const& x, AnimLook const& y, double step)
  {
    double room = 1e-3 + step * (std::max)(x.Rate, y.Rate) * 1.01;
    // (starts within a mm and 1e-4 radians: worked out apart, a split's two parts differ by rounding)
    auto within = [](float p, float q) { return fabsf(p - q) <= 1e-3f + 1e-6f * (std::max)(fabsf(p), fabsf(q)); };
    return x.Clip == y.Clip && x.Hips == y.Hips && within(x.Place[0], y.Place[0]) && within(x.Place[1], y.Place[1]) &&
      fabsf(WrapAngle(x.Yaw - y.Yaw)) <= 1e-4f && x.Lengths == y.Lengths && x.FaceFromClip == y.FaceFromClip &&
      fabs(x.ClipTime - y.ClipTime) <= room;
  }

  // How much of what's shown changed from one look to the other, step track s apart (each look with the pose taken's
  // weight; both summing to 1): 1 less what they share. Parts alike on each side pooled (the same pose shown by
  // two sections at 0.3 + 0.7 and 0.7 + 0.3 is no change: the second review), shared at the lesser weight; and the
  // pose taken's
  double LookChange(std::vector<AnimLook> const& a, double baseA, std::vector<AnimLook> const& b, double baseB,
    double step)
  {
    double shared = (std::min)(baseA, baseB);
    bool usedA[MaxAnimSections + 1] = {}, usedB[MaxAnimSections + 1] = {};
    size_t na = (std::min)(a.size(), MaxAnimSections + 1), nb = (std::min)(b.size(), MaxAnimSections + 1);
    for (size_t i = 0; i < na; ++i)
    {
      if (usedA[i])
        continue;
      usedA[i] = true;
      double wa = a[i].Weight, wb = 0.0;
      for (size_t j = i + 1; j < na; ++j)
        if (!usedA[j] && LookAlike(a[i], a[j], 0.0))
        {
          usedA[j] = true;
          wa += a[j].Weight;
        }
      for (size_t k = 0; k < nb; ++k)
        if (!usedB[k] && LookAlike(a[i], b[k], step))
        {
          usedB[k] = true;
          wb += b[k].Weight;
        }
      shared += (std::min)(wa, wb);
    }
    return 1.0 - shared;
  }

  // The way a hips turn faces across the ground along its local axis (radians about up); false when that axis stands
  // too steep to say
  bool YawAlong(float const* q, float const* axis, float& yaw)
  {
    float v[3];
    QRot(q, axis, v);
    if (!(v[0] * v[0] + v[2] * v[2] >= 0.25f))
      return false;
    yaw = atan2f(v[0], v[2]);
    return true;
  }

  // Each section's start: its Hips across the ground where the section before it (starting before it, ending last) has
  // them then, turned so its Hips face as that one's then (Stay or Travel). Else (the first, or a clip that can't be
  // posed or doesn't move the Hips) where the pose taken stands. Cached until the sections, their fit or the pose
  // taken's Hips change (after SyncAnimSlots).
  void ChainAnimRow(Held& h)
  {
    AnimRow& a = h.Anim;
    size_t n = a.Sections.size();
    float root[FloatsPerBone + 4] = {};
    if (h.Root >= 0)
    {
      memcpy(root, h.Base[h.Root], FloatsPerBone * sizeof(float));
      memcpy(root + FloatsPerBone, h.Turn[h.Root], 4 * sizeof(float));
    }
    bool same = a.ChainOk && a.ChainRevision == a.Revision && a.ChainUsable.size() == n &&
      memcmp(root, a.ChainRoot, sizeof(root)) == 0;
    for (size_t k = 0; k < n && same; ++k)
      same = a.ChainUsable[k] == a.Sections[k].Spec.Usable;
    if (same)
      return;
    for (AnimRun& run : a.Sections)
    {
      run.Chained = false;
      run.ChainPlace[0] = run.ChainPlace[1] = 0.f;
      run.ChainYaw = 0.f;
    }
    int r = h.Root;
    static std::vector<anim_sections::Section> specs;
    static std::vector<size_t> order;
    specs.clear();
    order.clear();
    for (size_t k = 0; k < n; ++k)
    {
      specs.push_back(a.Sections[k].Spec.S);
      order.push_back(k);
    }
    std::sort(order.begin(), order.end(), [](size_t x, size_t y) { return anim_sections::Before(specs, x, y); });
    for (size_t o = 0; o < n && r >= 0; ++o)
    {
      size_t i = order[o], j = n;
      for (size_t k = 0; k < n; ++k)
        if (k != i && anim_sections::Before(specs, k, i) && (j == n || anim_sections::EndsBefore(specs, j, k)))
          j = k;
      if (j == n)
        continue;
      AnimRun& before = a.Sections[j];
      AnimRun& run = a.Sections[i];
      double at = specs[i].Start;
      ClipPlay* c = nullptr;
      if (!AnimSlotPose(h, before, anim_sections::ClipTimeAt(specs[j], at), c))
        continue;
      float place[2] = { c->Local[r][0], c->Local[r][2] }, now[4];
      memcpy(now, c->Local[r] + 4, sizeof(now));
      bool faced = c->Fit.TargetHips == r;
      // (posed unturned first: its Hips' facing at its start)
      run.Chained = true;
      ClipPlay* mine = nullptr;
      double from = anim_sections::ClipTimeAt(specs[i], at);
      if (!AnimSlotPose(h, run, from, mine) || mine->Fit.TargetHips != r || !std::isfinite(place[0]) ||
        !std::isfinite(place[1]))
      {
        run.Chained = false;
        continue;
      }
      float yaw = before.ChainYaw;
      if (faced)
      {
        // (along the Hips' axis lying flattest in both: the turn that faces its Hips as the one before's)
        float const* then = mine->Local[r] + 4;
        float axes[2][3] = { { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f } }, flattest = -1.f, mineYaw = 0.f, beforeYaw = 0.f;
        int axis = 0;
        for (int k = 0; k < 2; ++k)
        {
          float v[3], w[3];
          QRot(then, axes[k], v);
          QRot(now, axes[k], w);
          float flat = (std::min)(v[0] * v[0] + v[2] * v[2], w[0] * w[0] + w[2] * w[2]);
          if (flat > flattest)
          {
            flattest = flat;
            axis = k;
          }
        }
        if (YawAlong(then, axes[axis], mineYaw) && YawAlong(now, axes[axis], beforeYaw))
          yaw = beforeYaw - mineYaw;
      }
      run.ChainYaw = WrapAngle(yaw);
      if (run.ChainYaw != 0.f && !AnimSlotPose(h, run, from, mine))
      {
        run.Chained = false;
        run.ChainYaw = 0.f;
        continue;
      }
      for (int k = 0; k < 2; ++k)
      {
        float v = place[k] - mine->Local[r][k * 2];
        run.ChainPlace[k] = std::isfinite(v) ? (std::max)(-10000.f, (std::min)(10000.f, v)) : 0.f;
      }
    }
    a.ChainOk = true;
    a.ChainRevision = a.Revision;
    a.ChainUsable.resize(n);
    for (size_t k = 0; k < n; ++k)
      a.ChainUsable[k] = a.Sections[k].Spec.Usable;
    memcpy(a.ChainRoot, root, sizeof(root));
  }

  bool KeepAnimRow(Held& h)
  {
    AnimRow& a = h.Anim;
    a.Moving = false;
    a.Jumped = false;
    a.Drives = a.On && !a.Sections.empty();
    if (!a.Slots.empty() || !a.Sections.empty())
      SyncAnimSlots(h);
    if (!a.Drives)
    {
      // (the time given kept while the row doesn't drive: the Pose window's Add uses it)
      if (g_ClipTrackTime >= 0.0 && std::isfinite(g_ClipTrackTime))
      {
        a.Time = g_ClipTrackTime;
        a.TimeOk = true;
      }
      a.LocalOk = false;
      a.LastLookOk = false;
      return false;
    }
    ChainAnimRow(h);
    double t = g_ClipTrackTime >= 0.0 && std::isfinite(g_ClipTrackTime) ? g_ClipTrackTime : a.Time;
    double was = a.Time;
    a.Moving = a.TimeOk && t != a.Time;
    a.Time = t;
    a.TimeOk = true;
    static std::vector<anim_sections::Section> specs;
    static std::vector<anim_sections::Ease> eases;
    static anim_sections::Mix mix;
    specs.clear();
    for (AnimRun const& run : a.Sections)
      specs.push_back(run.Spec.S);
    anim_sections::Eases(specs, eases);
    anim_sections::Evaluate(specs, eases, t, mix);
    // (the heaviest section and the run it's in: for the tests and the log)
    a.DominantId = 0;
    a.DominantRun = 0;
    double heaviest = 0.0;
    for (anim_sections::Part const& p : mix.Parts)
      if (p.Weight > heaviest && p.Index >= 0 && p.Index < (int)specs.size())
      {
        heaviest = p.Weight;
        anim_sections::Section const& s = specs[(size_t)p.Index];
        double span = anim_sections::Span(s);
        double u = p.Held ? s.Length : anim_sections::Clamp(t - s.Start, 0.0, s.Length);
        a.DominantId = a.Sections[(size_t)p.Index].Spec.Id;
        a.DominantRun = span > 0.0 ? (long long)std::floor((s.Phase + u * s.Rate) / span * (1.0 - 1e-12)) : 0;
      }
    // Jumped (2c.1.1): what it shows now against last frame
    {
      static std::vector<AnimLook> look;
      double base = LookOf(h, mix, look);
      double step = fabs(t - was);
      if (a.LastLookOk)
        a.Jumped = LookChange(a.LastLook, a.LastLookBase, look, base, step) >= (std::max)(AnimJumpLook, 4.0 * step);
      a.LastLook.swap(look);
      a.LastLookBase = base;
      a.LastLookOk = true;
    }
    // (each part's pose, or the pose taken's (Play null), heaviest first: MixBone sums them in that order, so sorted
    // here once, not for each bone; 2c.1.1)
    struct Use
    {
      ClipPlay* Play;
      double Weight;
    };
    Use uses[MaxAnimSections + 1];
    int count = 0;
    double base = mix.BaseWeight;
    for (anim_sections::Part const& p : mix.Parts)
    {
      ClipPlay* c = nullptr;
      if (p.Index < 0 || p.Index >= (int)a.Sections.size() || count >= (int)MaxAnimSections ||
        !AnimSlotPose(h, a.Sections[(size_t)p.Index], p.ClipTime, c))
      {
        base += p.Weight;   // (a section whose clip doesn't fit: as nothing, the pose taken in its place)
        continue;
      }
      uses[count].Play = c;
      uses[count].Weight = p.Weight;
      ++count;
    }
    if (base > 0.0 || count == 0)
    {
      uses[count].Play = nullptr;
      uses[count].Weight = count == 0 ? 1.0 : base;
      ++count;
    }
    for (int k = 1; k < count; ++k)
    {
      Use use = uses[k];
      int at = k;
      while (at > 0 && uses[at - 1].Weight < use.Weight)
      {
        uses[at] = uses[at - 1];
        --at;
      }
      uses[at] = use;
    }
    float const* poses[MaxAnimSections + 1];
    double w[MaxAnimSections + 1];
    for (int k = 0; k < count; ++k)
      w[k] = uses[k].Weight;
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n];
      for (int k = 0; k < count; ++k)
        poses[k] = uses[k].Play ? uses[k].Play->Local[i] : h.Base[i];
      anim_sections::MixBone(poses, w, count, a.Local[i]);
      a.Local[i][3] = 1.f;   // (as every local the editor hands: the game's blend takes it as the bone's scale)
    }
    a.LocalOk = true;
    return true;
  }

  // A section of a clip read, at track time at, one run of it long (a still frame: 2 s), at the rate's size (below 0:
  // reversed); its Undo step's serial given (0: a new one). Its Id (0: not added: no clip, or the row full).
  unsigned AddAnimRun(Held& h, std::shared_ptr<pose_clips::Clip const> const& clip, double at, int hips, double rate,
    int lengths, int faceFromClip, unsigned serial)
  {
    AnimRow& a = h.Anim;
    if (!clip || a.Sections.size() >= MaxAnimSections)
      return 0;
    if (!std::isfinite(at))
      at = a.Time;
    if (!std::isfinite(rate) || fabs(rate) < anim_sections::MinRate)
      rate = 1.0;
    // (within the rates a section takes before its length is worked out from it: one run long; the camera session's
    // check of 2c.1)
    rate = rate < 0.0 ? -anim_sections::Clamp(-rate, anim_sections::MinRate, anim_sections::MaxRate) :
      anim_sections::Clamp(rate, anim_sections::MinRate, anim_sections::MaxRate);
    PushAnimStep(h, serial ? serial : NextAnimSerial());
    AnimRun run;
    run.Clip = clip;
    run.Lengths = lengths;
    run.FaceFromClip = faceFromClip;
    run.Spec.Id = NewAnimId(a);
    run.ClipKey = clip->File;
    run.FromGame = clip->FromGame;
    double length = clip->Length();
    if (!std::isfinite(length) || length < 0.0)
      length = 0.0;
    anim_sections::Section& s = run.Spec.S;
    s.Start = at;
    s.ClipFrom = 0.0;
    s.ClipTo = length;
    s.Rate = fabs(rate);
    s.Reverse = rate < 0.0;
    s.Length = length > 0.0 ? length / s.Rate : 2.0;
    anim_sections::Sanitize(s, length);
    run.Spec.Hips = hips == ClipTravel ? ClipTravel : ClipStay;
    FillAnimInfo(run);
    a.Sections.push_back(run);
    ++a.Revision;
    util::log::Write("Pose: %s 0x%I64X: %s on its Animation row at %.3f s", h.Label, h.Entity, run.Spec.Name.c_str(),
      at);
    return run.Spec.Id;
  }

  Held* HeldById(int heldId)
  {
    for (int i = 0; i < MaxHeld; ++i)
      if (g_Held[i].Used && !g_Held[i].Restoring && g_Held[i].Id == heldId)
        return &g_Held[i];
    return nullptr;
  }


  // ---- The row in a keyframes file: "animrow on|off", then an "animsection" line per section

  _locale_t AnimNumberLocale()
  {
    static _locale_t locale = _create_locale(LC_NUMERIC, "C");
    return locale;
  }

  // A clip key that reads back as written (no control character, no space at either end); a file's is a name alone
  bool AnimKeyReadable(std::string const& key, bool game)
  {
    if (key.empty() || key.front() == ' ' || key.front() == '\t' || key.back() == ' ' || key.back() == '\t')
      return false;
    for (char c : key)
    {
      unsigned char u = (unsigned char)c;
      if (u < 32 || u == 127 || (!game && (c == '\\' || c == '/' || c == ':')))
        return false;
    }
    return true;
  }

  // One a file can hold too (written only so; a file's line is read as before)
  bool AnimKeyWritable(std::string const& key, bool game)
  {
    if (!AnimKeyReadable(key, game))
      return false;
    if (!game)
    {
      // (not a folder's name nor a device's: ".", "..", a name ending in a dot, CON, PRN, AUX, NUL, COM1 - 9, LPT1 - 9
      // with or without an extension)
      if (key.back() == '.')
        return false;
      std::string stem = key.substr(0, key.find('.'));
      for (char& c : stem)
        if (c >= 'a' && c <= 'z')
          c = (char)(c - 'a' + 'A');
      if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL")
        return false;
      if (stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && stem[3] >= '1' &&
        stem[3] <= '9')
        return false;
    }
    return true;
  }

  const int AnimLineNumbers = 19;            // an animsection line's numbers, before its clip's kind and key

  // A section's line (false: it can't be written, its clip's key)
  bool AnimRunLine(AnimRun const& run, std::string& line)
  {
    anim_sections::Section const& s = run.Spec.S;
    // (a section from the game's list still waiting for its clip: its list values after the numbers, which older
    // builds pass over)
    char listed[96] = "";
    if (run.ListClipTo >= 0.0)
      _snprintf_s_l(listed, sizeof(listed), _TRUNCATE, "%.17g %.17g %.17g ", AnimNumberLocale(), run.ListClipTo,
        run.ListLength, run.ListRate);
    char text[1024];
    int n = _snprintf_s_l(text, sizeof(text), _TRUNCATE, "animsection %.17g %.17g %.17g %.17g %.17g %.17g %d %.17g "
      "%d %.17g %d %.17g %d %d %d %.9g %.9g %d %d %s%s ", AnimNumberLocale(), s.Start, s.Length, s.ClipFrom, s.ClipTo,
      s.Phase, s.Rate, s.Reverse ? 1 : 0, s.Weight, s.AutoEaseIn ? 1 : 0, s.EaseIn, s.AutoEaseOut ? 1 : 0, s.EaseOut,
      s.EaseShape, s.Finished, run.Spec.Hips, (double)run.Spec.Match[0], (double)run.Spec.Match[1], run.Lengths,
      run.FaceFromClip, listed, run.FromGame ? "game" : "file");
    line = n < 0 ? std::string() : std::string(text) + run.ClipKey;
    return n >= 0 && AnimKeyWritable(run.ClipKey, run.FromGame) && line.size() < 1023;
  }

  int AnimRowLines(Held const& h, std::vector<std::string>& out)
  {
    AnimRow const& a = h.Anim;
    out.push_back(a.On ? "animrow on" : "animrow off");   // (with no section too: a file without the row is older)
    int skipped = 0;
    for (AnimRun const& run : a.Sections)
    {
      std::string line;
      if (!AnimRunLine(run, line))
      {
        ++skipped;
        continue;
      }
      out.push_back(line);
    }
    return skipped;
  }

  // Whether two lists of sections write the same lines, in order (one that can't be written: not the same)
  bool AnimRunsSame(std::vector<AnimRun> const& x, std::vector<AnimRun> const& y)
  {
    if (x.size() != y.size())
      return false;
    for (size_t k = 0; k < x.size(); ++k)
    {
      std::string a, b;
      if (!AnimRunLine(x[k], a) || !AnimRunLine(y[k], b) || a != b)
        return false;
    }
    return true;
  }

  // A section from its line (its numbers checked; Sanitize'd, by its end offset until its clip is read)
  bool AnimSectionFromLine(std::string const& line, AnimRun& run)
  {
    if (line.compare(0, 11, "animsection") != 0)
      return false;
    char const* p = line.c_str() + 11;
    double v[AnimLineNumbers];
    for (int k = 0; k < AnimLineNumbers; ++k)
    {
      if (*p != ' ' && *p != '\t')
        return false;
      while (*p == ' ' || *p == '\t')
        ++p;
      char* end = nullptr;
      v[k] = _strtod_l(p, &end, AnimNumberLocale());
      if (end == p || !std::isfinite(v[k]))
        return false;
      p = end;
    }
    auto whole = [&](int k, int lo, int hi) { return v[k] == std::floor(v[k]) && v[k] >= lo && v[k] <= hi; };
    if (!whole(6, 0, 1) || !whole(8, 0, 1) || !whole(10, 0, 1) || !whole(12, 0, anim_sections::ShapeCount - 1) ||
      !whole(13, 0, anim_sections::FinishCount - 1) || !whole(14, ClipStay, ClipTravel) || !whole(17, 0, 2) ||
      !whole(18, -1, 1))
      return false;
    // (numbers a later build adds after these are passed over, up to the clip's kind; 3a's first three: the list's
    // values of a section waiting for its clip)
    double more[3] = {};
    int moreCount = 0;
    for (;;)
    {
      if (*p != ' ' && *p != '\t')
        return false;
      while (*p == ' ' || *p == '\t')
        ++p;
      if ((std::strncmp(p, "file", 4) == 0 || std::strncmp(p, "game", 4) == 0) && (p[4] == ' ' || p[4] == '\t'))
        break;
      char* end = nullptr;
      double value = _strtod_l(p, &end, AnimNumberLocale());
      if (end == p)
        return false;
      if (moreCount < 3)
        more[moreCount] = value;
      ++moreCount;
      p = end;
    }
    bool game = std::strncmp(p, "game", 4) == 0;   // (the loop stopped at "file" or "game", then a space or tab)
    p += 4;
    while (*p == ' ' || *p == '\t')
      ++p;
    std::string key = p;
    if (!AnimKeyReadable(key, game))
      return false;
    anim_sections::Section& s = run.Spec.S;
    s.Start = v[0];
    s.Length = v[1];
    s.ClipFrom = v[2];
    s.ClipTo = v[3];
    s.Phase = v[4];
    s.Rate = v[5];
    s.Reverse = v[6] != 0.0;
    s.Weight = v[7];
    s.AutoEaseIn = v[8] != 0.0;
    s.EaseIn = v[9];
    s.AutoEaseOut = v[10] != 0.0;
    s.EaseOut = v[11];
    s.EaseShape = (int)v[12];
    s.Finished = (int)v[13];
    anim_sections::Sanitize(s, (std::max)(s.ClipTo, 0.0));
    run.Spec.Hips = (int)v[14];
    for (int k = 0; k < 2; ++k)
      run.Spec.Match[k] = (float)(std::max)(-10000.0, (std::min)(10000.0, v[15 + k]));
    run.Lengths = (int)v[17];
    run.FaceFromClip = (int)v[18];
    run.ClipKey = key;
    run.FromGame = game;
    if (game && moreCount >= 3 && std::isfinite(more[0]) && more[0] >= 0.0 && std::isfinite(more[1]) &&
      more[1] > 0.0 && std::isfinite(more[2]) && more[2] > 0.0)
    {
      run.ListClipTo = more[0];
      run.ListLength = more[1];
      run.ListRate = more[2];
    }
    return true;
  }

  // A clip read already (on any posed character, its Pose window or its row) by its key
  std::shared_ptr<pose_clips::Clip const> AnimClipByKey(std::string const& key, bool game)
  {
    for (int i = 0; i < MaxHeld; ++i)
    {
      Held const& g = g_Held[i];
      if (!g.Used || g.Restoring)
        continue;
      if (g.Clip.Clip && g.Clip.Clip->FromGame == game && g.Clip.Clip->File == key)
        return g.Clip.Clip;
      for (AnimRun const& run : g.Anim.Sections)
        if (run.Clip && run.Clip->FromGame == game && run.Clip->File == key)
          return run.Clip;
    }
    return nullptr;
  }

  // Each run of a row and its history (Undo, Redo, the stashed ones)
  template <typename F> void ForEachAnimRun(AnimRow& a, F f)
  {
    for (AnimRun& run : a.Sections)
      f(run, true);
    for (std::vector<AnimStep>* steps : { &a.Undo, &a.Redo, &a.StashRedo, &a.StashOldest })
      for (AnimStep& step : *steps)
        for (AnimRun& run : step.Sections)
          f(run, false);
  }

  // A section on this posed character's row waits for this clip (one in its Undo or Redo only: queued when it's back)
  bool AnimWaits(Held const& h, std::string const& key, bool game)
  {
    for (AnimRun const& run : h.Anim.Sections)
      if (run.Reading && run.FromGame == game && run.ClipKey == key)
        return true;
    return false;
  }

  // The waiting sections' reason, on every posed character's row
  void AnimWaitWhy(std::string const& key, bool game, std::string const& why)
  {
    for (int i = 0; i < MaxHeld; ++i)
    {
      if (!g_Held[i].Used || g_Held[i].Restoring)
        continue;
      for (AnimRun& run : g_Held[i].Anim.Sections)
        if (run.Reading && run.FromGame == game && run.ClipKey == key)
          run.ClipWhy = why;
    }
  }

  // A section added from the game's list taking its clip: the list's length misses a looping clip's last frame, so its
  // whole clip, one run long, unless trimmed, sized or sped up meanwhile; the list's values forgotten
  void AnimListedEnd(AnimRun& run, pose_clips::Clip const& clip)
  {
    if (run.ListClipTo < 0.0)
      return;
    anim_sections::Section& s = run.Spec.S;
    double length = clip.Length();
    if (s.ClipFrom == 0.0 && s.ClipTo == run.ListClipTo && std::isfinite(length) && length > s.ClipTo)
    {
      bool oneRun = s.Length == run.ListLength && s.Rate == run.ListRate;
      s.ClipTo = length;
      if (oneRun)
        s.Length = length / s.Rate;
    }
    run.ListClipTo = -1.0;
  }

  // A key's read landed: the sections waiting for it take its clip or why not; read, so do those whose read failed
  // (in the rows' history too, so an Undo doesn't bring "no clip" back)
  int AnimKeyRead(std::string const& key, bool game, std::shared_ptr<pose_clips::Clip const> const& clip,
    std::string const& error)
  {
    int filled = 0;
    for (int i = 0; i < MaxHeld; ++i)
    {
      Held& g = g_Held[i];
      if (!g.Used || g.Restoring)
        continue;
      bool changed = false;
      ForEachAnimRun(g.Anim, [&](AnimRun& run, bool shown)
      {
        if (run.Clip || (!run.Reading && !clip) || run.FromGame != game || run.ClipKey != key)
          return;
        run.Reading = false;
        if (clip)
        {
          run.Clip = clip;
          AnimListedEnd(run, *clip);
          anim_sections::Sanitize(run.Spec.S, clip->Length());
          run.ClipWhy.clear();
        }
        else
          run.ClipWhy = error;
        FillAnimInfo(run);
        changed = changed || shown;
        filled += shown ? 1 : 0;
      });
      if (changed)
        ++g.Anim.Revision;
    }
    g_AnimReads.erase(std::remove_if(g_AnimReads.begin(), g_AnimReads.end(), [&](AnimRead const& r)
      { return r.Game == game && r.Key == key; }), g_AnimReads.end());
    if (clip)
      util::log::Write("Pose: %s read for %d Animation row section%s", AnimKeyLabel(key, game).c_str(), filled,
        filled == 1 ? "" : "s");
    else
      util::log::Warning("Pose: %s not read for the Animation rows: %s", AnimKeyLabel(key, game).c_str(),
        error.c_str());
    return filled;
  }

  // The row's sections whose read failed (id 0: all of them) wait for their clip again; how many
  int AnimAskAgain(AnimRow& a, unsigned id)
  {
    int asked = 0;
    for (AnimRun& run : a.Sections)
    {
      if ((id != 0 && run.Spec.Id != id) || run.Clip || run.Reading || run.ClipKey.empty())
        continue;
      run.Reading = true;
      run.ClipWhy = "its clip " + AnimKeyLabel(run.ClipKey, run.FromGame) + " is waiting to be read";
      FillAnimInfo(run);
      ++asked;
    }
    if (asked > 0)
      ++a.Revision;   // (KeepAnimReads queues them)
    return asked;
  }

  bool AnimRowFromLines(Held& h, std::vector<std::string> const& lines, std::string& said)
  {
    said.clear();
    bool any = false, on = true, onRead = false;
    int bad = 0, over = 0, other = 0;
    std::vector<AnimRun> runs;
    for (std::string const& line : lines)
    {
      auto starts = [&](char const* word, size_t n)
      { return line.compare(0, n, word) == 0 && (line.size() == n || line[n] == ' ' || line[n] == '\t'); };
      if (starts("animrow", 7))
      {
        // (its first word; words a later build adds after it are passed over)
        size_t from = line.find_first_not_of(" \t", 7);
        size_t to = from == std::string::npos ? from : line.find_first_of(" \t", from);
        std::string first = from == std::string::npos ? std::string() : line.substr(from, to == std::string::npos ?
          to : to - from);
        if (first == "on" || first == "off")
        {
          any = true;
          onRead = true;
          on = first == "on";
        }
        else
          ++other;
        continue;
      }
      if (starts("animvoices", 10) || starts("animvoice", 9))
        continue;   // (the Voices row's: VoiceRowFromLines)
      if (!starts("animsection", 11))
      {
        ++other;   // (another build's anim line)
        continue;
      }
      any = true;
      AnimRun run;
      if (!AnimSectionFromLine(line, run))
        ++bad;
      else if (runs.size() >= MaxAnimSections)
        ++over;
      else
        runs.push_back(std::move(run));
    }
    auto notes = [&]
    {
      if (bad)
        said += ", " + std::to_string(bad) + (bad == 1 ? " line not understood" : " lines not understood");
      if (over)
        said += ", " + std::to_string(over) + " past the row's 64";
      if (other)
        said += ", " + std::to_string(other) + (other == 1 ? " line of a later build's skipped" :
          " lines of a later build's skipped");
    };
    // (no section read but a later build's lines: they may be its sections, so the row is kept)
    if (!any || (runs.empty() && bad == 0 && other > 0))
    {
      if (other)
      {
        said = "; its Animation row is as it was";
        notes();
        util::log::Warning("Pose: %s 0x%I64X: a keyframes file's %d anim line%s of a later build's skipped, the row "
          "kept", h.Label, h.Entity, other, other == 1 ? "" : "s");
      }
      return false;
    }
    if (bad > 0 && runs.empty())
    {
      said = "; its Animation row's section lines weren't understood (a later build's?): the row is as it was";
      if (other)
        said += ", " + std::to_string(other) + (other == 1 ? " line of a later build's skipped" :
          " lines of a later build's skipped");
      util::log::Warning("Pose: %s 0x%I64X: a keyframes file's %d Animation row line%s not understood, the row kept",
        h.Label, h.Entity, bad, bad == 1 ? "" : "s");
      return false;
    }
    AnimRow& a = h.Anim;
    if (!onRead)
      on = a.On;   // (no "animrow on" or "off" understood: on or off as it is)
    if (runs.empty() && a.Sections.empty() && a.On == on)
    {
      notes();
      return true;   // (nothing changes: no step)
    }
    if (a.On == on && AnimRunsSame(a.Sections, runs))
    {
      // (the row as it was: no step, its sections' ids and picks kept; those whose read failed are read again)
      int again = AnimAskAgain(a, 0);
      said = "; its Animation row as it was";
      if (again)
        said += ", " + std::to_string(again) + (again == 1 ? " section's clip read again" :
          " sections' clips read again");
      notes();
      return true;
    }
    PushAnimStep(h, NextAnimSerial());
    a.Undo.back().HasOn = true;
    int waiting = 0;
    for (AnimRun& run : runs)
    {
      run.Spec.Id = NewAnimId(a);
      run.Clip = AnimClipByKey(run.ClipKey, run.FromGame);
      if (run.Clip)
      {
        AnimListedEnd(run, *run.Clip);
        anim_sections::Sanitize(run.Spec.S, run.Clip->Length());
      }
      else
      {
        run.Reading = true;
        run.ClipWhy = "its clip " + AnimKeyLabel(run.ClipKey, run.FromGame) + " is waiting to be read";
        ++waiting;
      }
      FillAnimInfo(run);
    }
    size_t count = runs.size(), before = a.Sections.size();
    a.Sections.swap(runs);
    a.On = on;
    ++a.Revision;   // (KeepAnimReads queues the reads its sections wait for)
    char text[200];
    if (count == 0 && before > 0)
      _snprintf_s(text, sizeof(text), _TRUNCATE, "; its Animation row emptied (the file has none; Undo on the Timeline "
        "puts it back)%s", a.On ? "" : " (off)");
    else
      _snprintf_s(text, sizeof(text), _TRUNCATE, "; its Animation row: %d section%s%s", (int)count, count == 1 ? "" :
        "s", a.On ? "" : " (off)");
    said = text;
    if (waiting)
      said += ", " + std::to_string(waiting) + (waiting == 1 ? " waits for its clip to be read" :
        " wait for their clips to be read");
    notes();
    util::log::Write("Pose: %s 0x%I64X: loaded with a keyframes file%s", h.Label, h.Entity, said.c_str());
    return true;
  }

  // A file's name (UTF-8) as a wide name
  std::wstring AnimWideOf(std::string const& text)
  {
    int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0);
    std::wstring w(n > 0 ? (size_t)n : 0, L'\0');
    if (n > 0)
      MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), &w[0], n);
    return w;
  }

  // A game clip's row in a list, by its key: the rows of the anim id in it (a hex part between colons) checked whole
  bool AnimGameRow(game_anims::Index const& list, std::string const& key, uint32_t& row)
  {
    std::vector<uint32_t> ids;
    for (size_t at = key.find(':'); at != std::string::npos; at = key.find(':', at + 1))
    {
      size_t next = key.find(':', at + 1);
      if (next == std::string::npos)
        break;
      size_t n = next - at - 1;
      if (n == 0 || n > 8 || key.find_first_not_of("0123456789abcdef", at + 1) < next)
        continue;
      ids.push_back((uint32_t)std::strtoul(key.substr(at + 1, n).c_str(), nullptr, 16));
    }
    for (uint32_t r = 0; r < list.File.RowCount() && !ids.empty(); ++r)
      if (std::find(ids.begin(), ids.end(), list.File.Row(r).AnimId) != ids.end() && GameClipFile(list, r) == key)
      {
        row = r;
        return true;
      }
    return false;
  }

  // Its sections' reason, set when it changes
  void AnimReadSays(AnimRead& r, std::string const& why)
  {
    if (r.Why == why)
      return;
    r.Why = why;
    AnimWaitWhy(r.Key, r.Game, why);
  }

  void KeepAnimReads()
  {
    // (a read for each clip a row's sections wait for: a loaded row's, or ones an Undo brought back; one newly queued
    // looks at once, not after the wait)
    for (int i = 0; i < MaxHeld; ++i)
    {
      Held& h = g_Held[i];
      if (!h.Used || h.Restoring || h.Anim.ReadsRevision == h.Anim.Revision)
        continue;
      h.Anim.ReadsRevision = h.Anim.Revision;
      for (AnimRun& run : h.Anim.Sections)
      {
        if (!run.Reading)
          continue;
        bool there = false;
        for (AnimRead const& r : g_AnimReads)
          if (r.Game == run.FromGame && r.Key == run.ClipKey)
          {
            there = there || r.HeldId == h.Id;
            if (!r.Why.empty())
              run.ClipWhy = r.Why;   // (as the read's other sections say, on any posed character's row)
          }
        if (there)
          continue;
        AnimRead r;
        r.HeldId = h.Id;
        r.Key = run.ClipKey;
        r.Game = run.FromGame;
        g_AnimReads.push_back(r);
        g_AnimReadsLookAt = 0;
      }
    }
    if (g_AnimReads.empty() || g_ClipLoad || GetTickCount64() < g_AnimReadsLookAt)
      return;
    g_AnimReadsLookAt = 0;
    for (size_t k = 0; k < g_AnimReads.size(); ++k)
    {
      Held* h = HeldById(g_AnimReads[k].HeldId);
      if (!h || !AnimWaits(*h, g_AnimReads[k].Key, g_AnimReads[k].Game))
      {
        // (no longer waited for: its posed character let go, or its sections deleted)
        g_AnimReads.erase(g_AnimReads.begin() + (std::ptrdiff_t)k--);
        continue;
      }
      AnimRead& r = g_AnimReads[k];
      std::string key = r.Key, label = AnimKeyLabel(r.Key, r.Game);
      if (std::shared_ptr<pose_clips::Clip const> clip = AnimClipByKey(key, r.Game))
      {
        AnimKeyRead(key, r.Game, clip, std::string());
        return;
      }
      if (!r.Game)
      {
        AnimReadSays(r, "its clip " + label + " is being read");
        StartClipLoad(*h, AnimWideOf(key), false, 0.0, 0, key);
        return;
      }
      game_anims::Touch();
      game_anims::State s = game_anims::Get();
      if (s.List && s.List->File.Loaded())
      {
        uint32_t row = 0;
        if (!AnimGameRow(*s.List, key, row))
        {
          AnimKeyRead(key, true, nullptr, label + " isn't in the Game animations list");
          return;
        }
        AnimReadSays(r, "its clip " + label + " is being read");
        StartGameClipLoad(*h, s.List, row, key);
        return;
      }
      if (s.Now == game_anims::Now::Loading || s.Now == game_anims::Now::Checking || s.Now == game_anims::Now::Building)
      {
        AnimReadSays(r, "its clip " + label + " waits for the Game animations list");
        continue;   // (a file's read may go first)
      }
      AnimKeyRead(key, true, nullptr, label + " can't be read: the game's animations aren't listed (the Pose "
        "window's Game animations tab lists them)");
      return;
    }
    g_AnimReadsLookAt = GetTickCount64() + 250;   // (all wait for the game's list)
  }


  // A clip asked for while another was being read: read next, before the rows' (KeepClipAsk); one kept
  struct ClipAsk
  {
    int HeldId = 0;
    std::wstring File;                       // a file's (none: a game clip's, its list and row)
    std::shared_ptr<game_anims::Index const> List;
    uint32_t Row = 0;
    bool ForRow = false;                     // a section of its Animation row at RowAt (AddAnimSection)
    double RowAt = 0.0;
    unsigned RowSerial = 0;
    std::string Label;                       // as said
  };
  std::unique_ptr<ClipAsk> g_ClipAsk;

  enum AskAnswer { Ask_Started, Ask_Next, Ask_Already, Ask_Refused };

  // A clip asked for: read now if none is being read, else next (one waits: another ask is refused); message: what was
  // done, or why not
  AskAnswer AskClipLoad(Held const& h, ClipAsk const& ask, std::string& message)
  {
    bool game = ask.List != nullptr;
    if (!g_ClipLoad)
    {
      if (game)
        StartGameClipLoad(h, ask.List, ask.Row);
      else
        StartClipLoad(h, ask.File, ask.ForRow, ask.RowAt, ask.RowSerial);
      message = g_ClipMessage;
      return Ask_Started;
    }
    // (the same asked again, a double-click: it's being read, or waits; a row's at the same time only)
    ClipLoad const& now = *g_ClipLoad;   // (these set before its thread started, never changed: read without its lock)
    auto same = [&](int heldId, bool forRow, double rowAt, bool fromGame,
      std::shared_ptr<game_anims::Index const> const& list, uint32_t row, std::string const& label)
    {
      return heldId == h.Id && forRow == ask.ForRow && (!forRow || rowAt == ask.RowAt) && fromGame == game &&
        (game ? list == ask.List && row == ask.Row : label == ask.Label);
    };
    if (now.Key.empty() && same(now.HeldId, now.ForRow, now.RowAt, now.FromGame, now.List, now.Row, now.File))
    {
      // (the Pose window's clip asked for again while another waits next for it: this one, the last asked, stays)
      if (g_ClipAsk && !ask.ForRow && !g_ClipAsk->ForRow && g_ClipAsk->HeldId == h.Id)
      {
        message = ask.Label + " is being read; " + g_ClipAsk->Label + " doesn't wait to be read any more.";
        g_ClipAsk.reset();
        return Ask_Already;
      }
      message = ask.Label + " is being read already.";
      return Ask_Already;
    }
    if (g_ClipAsk && same(g_ClipAsk->HeldId, g_ClipAsk->ForRow, g_ClipAsk->RowAt, g_ClipAsk->List != nullptr,
      g_ClipAsk->List, g_ClipAsk->Row, g_ClipAsk->Label))
    {
      message = ask.Label + " waits to be read already: it's read once " + now.File + " is.";
      return Ask_Already;
    }
    if (g_ClipAsk)
    {
      message = g_ClipAsk->Label + " waits to be read: pick " + ask.Label + " again once it's read.";
      return Ask_Refused;
    }
    g_ClipAsk.reset(new ClipAsk(ask));
    g_ClipAsk->HeldId = h.Id;
    message = ask.Label + " is read once " + now.File + (now.Key.empty() && !now.ForRow ? std::string() :
      std::string(" (for an Animation row)")) + " is.";
    return Ask_Next;
  }

  // The Pose window's Clip and Game animations tabs: a clip clicked (said in g_ClipMessage)
  void AskFileClip(Held const& h, std::wstring const& file)
  {
    ClipAsk ask;
    ask.File = file;
    ask.Label = Utf8Of(file);
    std::string message;
    if (AskClipLoad(h, ask, message) != Ask_Started)
      _snprintf_s(g_ClipMessage, sizeof(g_ClipMessage), _TRUNCATE, "%s", message.c_str());
  }

  void AskGameClip(Held const& h, std::shared_ptr<game_anims::Index const> const& list, uint32_t row)
  {
    if (!list || row >= list->File.RowCount())
      return;
    ClipAsk ask;
    ask.List = list;
    ask.Row = row;
    ask.Label = game_anims_texts::Label(*list, row);
    std::string message;
    if (AskClipLoad(h, ask, message) != Ask_Started)
      _snprintf_s(g_ClipMessage, sizeof(g_ClipMessage), _TRUNCATE, "%s", message.c_str());
  }

  // The clip asked for while another was read: read now, its posed character still posed (Update, before the rows')
  void KeepClipAsk()
  {
    if (!g_ClipAsk || g_ClipLoad)
      return;
    std::unique_ptr<ClipAsk> ask = std::move(g_ClipAsk);
    for (int i = 0; i < MaxHeld; ++i)
      if (g_Held[i].Used && !g_Held[i].Restoring && g_Held[i].Id == ask->HeldId)
      {
        if (ask->List)
          StartGameClipLoad(g_Held[i], ask->List, ask->Row);
        else
          StartClipLoad(g_Held[i], ask->File, ask->ForRow, ask->RowAt, ask->RowSerial);
        return;
      }
    _snprintf_s(g_ClipMessage, sizeof(g_ClipMessage), _TRUNCATE, "%s wasn't read: its posed character was let go",
      ask->Label.c_str());
  }


  // TimelineRows' Animation row of a held pose (under g_Mutex): its sections (their Usable and Why as their slots
  // last found), from the first's start to the last's end, its Undo's and Redo's newest steps, a clip being read for it
  void AnimRowOf(Held const& h, std::string const& name, pose_editor::TimelineRow& row)
  {
    AnimRow const& a = h.Anim;
    row.What = pose_editor::TimelineRow::Animation;
    row.HeldId = h.Id;
    row.Name = name + ": Animation";
    row.On = a.On;
    row.Revision = a.Revision;
    row.UndoTop = a.Undo.empty() ? 0u : a.Undo.back().Serial;
    row.RedoTop = a.Redo.empty() ? 0u : a.Redo.back().Serial;
    row.UndoTopVoices = !a.Undo.empty() && a.Undo.back().HasVoices;
    row.RedoTopVoices = !a.Redo.empty() && a.Redo.back().HasVoices;
    row.Sections.reserve(a.Sections.size());
    double first = 0.0, last = 0.0;
    for (size_t k = 0; k < a.Sections.size(); ++k)
    {
      anim_sections::Section const& s = a.Sections[k].Spec.S;
      if (k == 0 || s.Start < first)
        first = s.Start;
      if (k == 0 || anim_sections::End(s) > last)
        last = anim_sections::End(s);
      row.Sections.push_back(a.Sections[k].Spec);
      row.Sections.back().Reading = a.Sections[k].Reading;
      row.Sections.back().HasClip = a.Sections[k].Clip != nullptr;
    }
    row.Start = first;
    row.Length = last - first;
    row.Period = 0.0;
    if (g_ClipLoad && g_ClipLoad->ForRow && g_ClipLoad->HeldId == h.Id)
      row.Reading = g_ClipLoad->File;   // (set before its thread started, never changed: read without its lock)
  }

  // The time shown as the Timeline shows a time in its notes (seconds, 2 decimals)
  std::string AnimTimeText(double t)
  {
    char text[48];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f s", t);
    return text;
  }
}

// ---- pose_editor's calls for the Timeline window (the render thread, each under g_Mutex)

bool pose_editor::SetAnimSections(int heldId, unsigned& revision, std::vector<AnimSpec> const& sections, bool undo,
  unsigned* serial)
{
  if (serial)
    *serial = 0;
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  AnimRow& a = held->Anim;
  if (revision != 0 && revision != a.Revision)
  {
    revision = a.Revision;
    return false;
  }
  if (sections.size() > MaxAnimSections)
    return false;
  // (each kept one once, by its Id; a new one's clip from CopyOf's; checked before anything changes)
  std::vector<AnimRun> next;
  next.reserve(sections.size());
  std::set<unsigned> ids;
  for (AnimSpec const& spec : sections)
  {
    unsigned from = spec.Id != 0 ? spec.Id : spec.CopyOf;
    AnimRun const* source = nullptr;
    for (AnimRun const& run : a.Sections)
      if (run.Spec.Id == from)
        source = &run;
    if (!source || (spec.Id != 0 && !ids.insert(spec.Id).second))
      return false;
    AnimRun run = *source;
    run.Spec.S = spec.S;
    run.Spec.Hips = spec.Hips == ClipTravel ? ClipTravel : ClipStay;
    for (int k = 0; k < 2; ++k)
      run.Spec.Match[k] = std::isfinite(spec.Match[k]) ? (std::max)(-10000.f, (std::min)(10000.f, spec.Match[k])) : 0.f;
    run.Spec.Id = spec.Id;   // (0: given one below)
    anim_sections::Sanitize(run.Spec.S, run.Clip ? run.Clip->Length() : run.Spec.ClipLength);
    FillAnimInfo(run);
    next.push_back(std::move(run));
  }
  // (a section split or copied, and its copies, are no longer the clip as listed: none takes the list's end)
  std::set<unsigned> copied;
  for (AnimSpec const& spec : sections)
    if (spec.Id == 0)
      copied.insert(spec.CopyOf);
  for (AnimRun& run : next)
    if (run.Spec.Id == 0 || copied.count(run.Spec.Id))
      run.ListClipTo = -1.0;
  for (AnimRun& run : next)
    if (run.Spec.Id == 0)
      run.Spec.Id = NewAnimId(a);
  if (undo)
  {
    unsigned made = NextAnimSerial();
    PushAnimStep(*held, made);
    if (serial)
      *serial = made;
  }
  a.Sections.swap(next);
  ++a.Revision;
  revision = a.Revision;
  return true;
}

bool pose_editor::AnimUndo(int heldId, unsigned serial, bool redo)
{
  if (!Available() || serial == 0)
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  AnimRow& a = held->Anim;
  std::vector<AnimStep>& from = redo ? a.Redo : a.Undo;
  std::vector<AnimStep>& to = redo ? a.Undo : a.Redo;
  if (from.empty() || from.back().Serial != serial)
    return false;
  AnimStep step = std::move(from.back());
  from.pop_back();
  AnimStep now;
  now.Serial = step.Serial;
  if (step.HasVoices)
  {
    now.HasVoices = true;
    now.Voices = SnapVoices(*held);
  }
  else
  {
    now.Sections = a.Sections;
    now.HasOn = step.HasOn;
    now.On = a.On;
  }
  to.push_back(std::move(now));
  if (to.size() > MaxAnimSteps)
    to.erase(to.begin());
  a.StashFor = 0;   // (what the last push let go is gone for good now)
  a.StashRedo.clear();
  a.StashOldest.clear();
  if (step.HasVoices)
  {
    PutVoicesBack(*held, step.Voices);
    return true;
  }
  a.Sections = std::move(step.Sections);
  if (step.HasOn)
    a.On = step.On;
  ++a.Revision;
  return true;
}

bool pose_editor::AnimDropStep(int heldId, unsigned serial, unsigned revision)
{
  if (!Available() || serial == 0)
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  AnimRow& a = held->Anim;
  if (a.Undo.empty() || a.Undo.back().Serial != serial)
    return false;
  // a voice step: the Voices row's revision is the one given
  bool voices = a.Undo.back().HasVoices;
  if ((voices ? held->Voices.Revision : a.Revision) != revision)
    return false;
  if (voices)
    PutVoicesBack(*held, a.Undo.back().Voices);
  else
  {
    if (a.Undo.back().HasOn)
      a.On = a.Undo.back().On;
    a.Sections = std::move(a.Undo.back().Sections);
  }
  a.Undo.pop_back();
  // (the review of 2c.1: what its push let go back too: Redo, the oldest steps)
  if (a.StashFor == serial)
  {
    a.Redo = std::move(a.StashRedo);
    a.Undo.insert(a.Undo.begin(), std::make_move_iterator(a.StashOldest.begin()),
      std::make_move_iterator(a.StashOldest.end()));
  }
  a.StashFor = 0;
  a.StashRedo.clear();
  a.StashOldest.clear();
  if (!voices)
    ++a.Revision;
  return true;
}

bool pose_editor::SetAnimRowOn(int heldId, bool on)
{
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  held->Anim.On = on;
  return true;
}

bool pose_editor::AnimChoices(int heldId, std::vector<AnimChoice>& out)
{
  out.clear();
  if (!Available())
    return false;
  // (the folder read before the pose's lock: the game thread doesn't wait on the disk; the review of 2c.1)
  std::vector<std::wstring> files;
  ListClipFilesInto(files);
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (!HeldById(heldId))
    return false;
  // The clips read now, each once (the first posed character holding it named), by their place in this list
  if (++g_AnimChoiceGen == 0)
    ++g_AnimChoiceGen;
  g_AnimChoiceClips.clear();
  std::set<pose_clips::Clip const*> seen;
  auto offer = [&](std::shared_ptr<pose_clips::Clip const> const& clip, Held const& g)
  {
    if (!clip || !seen.insert(clip.get()).second)
      return;
    AnimChoice choice;
    choice.Name = AnimClipName(clip.get());
    char key[48];
    _snprintf_s(key, sizeof(key), _TRUNCATE, "clip:%u:%u", g_AnimChoiceGen, (unsigned)g_AnimChoiceClips.size());
    g_AnimChoiceClips.push_back(clip);
    choice.Key = key;
    std::string label(g.Label, strnlen(g.Label, sizeof(g.Label)));
    choice.Note = std::string(clip->FromGame ? "the game's own, " : "") + "read, on " +
      (label.empty() ? "a pose" : label);
    choice.FromGame = clip->FromGame;
    out.push_back(choice);
  };
  for (int i = 0; i < MaxHeld; ++i)
  {
    Held const& g = g_Held[i];
    if (!g.Used || g.Restoring)
      continue;
    offer(g.Clip.Clip, g);
    for (AnimRun const& run : g.Anim.Sections)
      offer(run.Clip, g);
  }
  // The Animations folder's files (as the Clip tab lists them)
  for (std::wstring const& file : files)
  {
    AnimChoice choice;
    choice.Name = Utf8Of(file);
    choice.Key = "file:" + choice.Name;
    choice.Note = "a file in Cinematic Tools\\Animations, read when picked";
    choice.File = true;
    out.push_back(choice);
  }
  return true;
}

bool pose_editor::GameAnimChoices(int heldId, std::string const& filter, int group, bool showGrey, uint32_t first,
  uint32_t count, GameAnimPage& out)
{
  out = GameAnimPage();
  if (!Available())
    return false;
  // (the game's list looked at before the pose's lock: the first look in a session starts its loader)
  game_anims::Touch();
  game_anims::State s = game_anims::Get();
  std::shared_ptr<game_anims::Index const> list = s.List && s.List->File.Loaded() ? s.List : nullptr;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  Held const& h = *held;
  out.State = game_anims_texts::StateLine(s);
  if (!list)
  {
    using game_anims::Now;
    if (s.Now == Now::None || s.Now == Now::Stopped || s.Now == Now::Failed)
      out.State += (out.State.empty() ? "" : " ") + std::string("The Pose window's Game animations tab reads them.");
    return true;
  }
  game_anims::Index const& l = *list;
  GameListShown& g = g_TimelineGameList;
  if (group < 0 || group > game_anims_format::GroupCount)
    group = 0;
  ShowGameList(g, h, list, filter.c_str(), group, showGrey);
  out.Listed = true;
  out.Total = (uint32_t)g.Rows.size();
  out.Groups = g.GroupItems;
  out.Under = showGrey ? game_anims_texts::Under((int)g.Rows.size(), (int)l.File.RowCount(), g.GreyedListed, true,
    h.Label) : game_anims_texts::Under((int)g.Rows.size(), (int)l.File.RowCount(), g.GreyedHidden, false, h.Label);
  if (count > 200)
    count = 200;
  for (uint32_t k = first; k < g.Rows.size() && k - first < count; ++k)
  {
    uint32_t r = g.Rows[k];
    game_anims_format::RowRec const& row = l.File.Row(r);
    GameAnimChoice choice;
    choice.Name = game_anims_texts::Label(l, r);
    choice.Key = GameClipFile(l, r);
    choice.LengthText = game_anims_texts::Length(row);
    choice.Length = game_anims_texts::SinglePose(row) || !(row.Fps > 0.f) || !std::isfinite(row.Fps) ? 0.0 :
      row.EndFrame / (double)row.Fps;
    choice.Greyed = g.Greyed[k] != 0;
    if (choice.Greyed)
      choice.Why = game_anims_texts::Grey(l, r, h.Label, g.Matched[r]);
    choice.Tip = GameRowTip(g, h, l, r);
    out.Rows.push_back(std::move(choice));
  }
  return true;
}

bool pose_editor::AddAnimSection(int heldId, std::string const& key, double at, std::string& message, unsigned* serial)
{
  if (serial)
    *serial = 0;
  message.clear();
  if (!Available())
    return false;
  // (a file's: the folder read before the pose's lock; a game clip's: the game's list)
  std::vector<std::wstring> files;
  bool isFile = key.compare(0, 5, "file:") == 0, isGame = key.compare(0, 5, "game:") == 0;
  if (isFile)
    ListClipFilesInto(files);
  std::shared_ptr<game_anims::Index const> list;
  if (isGame)
  {
    game_anims::Touch();
    game_anims::State s = game_anims::Get();
    if (s.List && s.List->File.Loaded())
      list = s.List;
  }
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
  {
    message = "That posed character isn't posed any more.";
    return false;
  }
  Held& h = *held;
  if (!std::isfinite(at))
    at = h.Anim.Time;
  if (h.Anim.Sections.size() >= MaxAnimSections)
  {
    message = "This Animation row is full (64 sections).";
    return false;
  }
  // A clip read already: added at once, as the Pose window has it on this character when it's that clip there (its
  // Hips and a game clip's lengths and face), else as another section of it has them, else the defaults
  auto addRead = [&](std::shared_ptr<pose_clips::Clip const> const& clip)
  {
    int hips = ClipStay, lengths = pose_game_clips::LengthsBodyFaceClip, face = -1;
    if (h.Clip.Clip == clip)
    {
      hips = h.Clip.Hips;
      lengths = h.Clip.Lengths;
      face = h.Clip.FaceFromClip ? 1 : 0;
    }
    else
      for (AnimRun const& run : h.Anim.Sections)
        if (run.Clip == clip)
        {
          hips = run.Spec.Hips;
          lengths = run.Lengths;
          face = run.FaceFromClip;
          break;
        }
    unsigned made = NextAnimSerial();
    if (!AddAnimRun(h, clip, at, hips, 1.0, lengths, face, made))
    {
      message = "It couldn't be added.";
      return false;
    }
    if (serial)
      *serial = made;
    message = "Added " + AnimClipName(clip.get()) + " at " + AnimTimeText(at) + ".";
    return true;
  };
  if (key.compare(0, 5, "clip:") == 0)
  {
    // (by its place in the list AnimChoices last made: that list's, and still read)
    unsigned gen = 0, index = 0;
    std::shared_ptr<pose_clips::Clip const> clip;
    if (sscanf_s(key.c_str() + 5, "%u:%u", &gen, &index) == 2 && gen == g_AnimChoiceGen &&
      index < g_AnimChoiceClips.size())
      clip = g_AnimChoiceClips[index].lock();
    if (!clip)
    {
      message = "That clip isn't read any more (the character it was on was let go, or it was taken off), or the list "
        "changed: pick it again.";
      return false;
    }
    return addRead(clip);
  }
  if (isGame)
  {
    std::string label = AnimKeyLabel(key, true);
    uint32_t row = 0;
    bool listed = list && AnimGameRow(*list, key, row);
    // (one that can't play on this body: why, as its greyed row says, read already or not)
    if (listed)
    {
      GameListShown& g = g_TimelineGameList;
      std::string filter = g.Filter;
      ShowGameList(g, h, list, filter.c_str(), g.Group < 0 ? 0 : g.Group, g.Grey);
      std::string why = game_anims_texts::Grey(*list, row, h.Label, g.Matched[row]);
      if (!why.empty())
      {
        message = label + ": " + why;
        return false;
      }
    }
    // A clip read already: this character's own copy first (its Hips, lengths and face as the Pose window has them),
    // else another's
    std::shared_ptr<pose_clips::Clip const> read;
    if (h.Clip.Clip && h.Clip.Clip->FromGame && h.Clip.Clip->File == key)
      read = h.Clip.Clip;
    for (AnimRun const& run : h.Anim.Sections)
      if (!read && run.Clip && run.Clip->FromGame && run.Clip->File == key)
        read = run.Clip;
    if (!read)
      read = AnimClipByKey(key, true);
    if (read)
      return addRead(read);
    if (!listed)
    {
      message = list ? label + " isn't in the Game animations list any more: pick it again." : label + " can't be "
        "added: the game's animations aren't listed.";
      return false;
    }
    // A section waiting for its clip, at its length in the list (KeepAnimReads reads it)
    game_anims_format::RowRec const& r = list->File.Row(row);
    double length = game_anims_texts::SinglePose(r) || !(r.Fps > 0.f) || !std::isfinite(r.Fps) ? 0.0 :
      r.EndFrame / (double)r.Fps;
    AnimRow& a = h.Anim;
    unsigned made = NextAnimSerial();
    PushAnimStep(h, made);
    AnimRun run;
    run.Spec.Id = NewAnimId(a);
    run.ClipKey = key;
    run.FromGame = true;
    run.Reading = true;
    run.Lengths = pose_game_clips::LengthsBodyFaceClip;
    run.FaceFromClip = -1;
    anim_sections::Section& s = run.Spec.S;
    s.Start = at;
    s.ClipFrom = 0.0;
    s.ClipTo = length;
    s.Length = length > 0.0 ? length : 2.0;
    anim_sections::Sanitize(s, length);
    run.Spec.Hips = ClipStay;
    run.KnownLength = length;
    run.ListClipTo = s.ClipTo;
    run.ListLength = s.Length;
    run.ListRate = s.Rate;
    run.ClipWhy = "its clip " + label + " is waiting to be read";
    FillAnimInfo(run);
    a.Sections.push_back(run);
    ++a.Revision;   // (KeepAnimReads queues its read)
    if (serial)
      *serial = made;
    message = "Added " + label + " at " + AnimTimeText(at) + ": it plays once its clip is read.";
    util::log::Write("Pose: %s 0x%I64X: %s on its Animation row at %.3f s (its clip waits to be read)", h.Label,
      h.Entity, label.c_str(), at);
    return true;
  }
  if (isFile)
  {
    std::string name = key.substr(5);
    std::wstring const* file = nullptr;
    for (std::wstring const& f : files)
      if (Utf8Of(f) == name)
      {
        file = &f;
        break;
      }
    if (!file)
    {
      message = name + " isn't in Cinematic Tools\\Animations any more.";
      return false;
    }
    unsigned made = NextAnimSerial();
    ClipAsk ask;
    ask.File = *file;
    ask.ForRow = true;
    ask.RowAt = at;
    ask.RowSerial = made;
    ask.Label = name;
    std::string said;
    AskAnswer answer = AskClipLoad(h, ask, said);
    if (answer == Ask_Refused)
    {
      message = said;
      return false;
    }
    if (answer == Ask_Already)
    {
      message = name + " is asked for at " + AnimTimeText(at) + " already: it's added there once it's read.";
      return false;
    }
    if (serial)
      *serial = made;
    message = answer == Ask_Started ? "Reading " + name + ": it's added at " + AnimTimeText(at) + " once it's read." :
      said + " It's added at " + AnimTimeText(at) + " then.";
    return true;
  }
  message = "Nothing to add.";
  return false;
}

bool pose_editor::AnimReadAgain(int heldId, unsigned id, std::string& message)
{
  message.clear();
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
  {
    message = "That posed character isn't posed any more.";
    return false;
  }
  AnimRun const* run = nullptr;
  for (AnimRun const& r : held->Anim.Sections)
    if (id != 0 && r.Spec.Id == id)
      run = &r;
  if (id != 0 && !run)
  {
    message = "That section isn't on the row any more.";
    return false;
  }
  int asked = AnimAskAgain(held->Anim, id);
  if (asked == 0)
  {
    message = "Nothing to read again: " + (run ? run->Spec.Name + "'s clip is" : std::string("the row's clips are")) +
      " read, or being read, now.";
    return false;
  }
  message = run ? "Reading the clip of " + run->Spec.Name + " again." : "Reading " + std::to_string(asked) +
    (asked == 1 ? " section's clip again." : " sections' clips again.");
  util::log::Write("Pose: %s 0x%I64X: the clips of %d Animation row section%s read again", held->Label, held->Entity,
    asked, asked == 1 ? "" : "s");
  return true;
}
