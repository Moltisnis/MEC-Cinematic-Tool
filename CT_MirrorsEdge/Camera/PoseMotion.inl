// The Pose window's layers over the pose as it's handed to the game each frame (MakeHandedPose, from KeepHeld):
// what the keyframes' playing adds (loose timing, follow-through, feet that stay put between keys), the roll and
// twist bones following their drivers, and the look. Included whole inside PoseEditor.cpp's anonymous namespace,
// after PoseKinematics.inl. Game thread, under g_Mutex (the motion trail and ghost poses' PlaceAt / PoseAt: the
// menu's, under it too).
//
// 2026-11-16, the user: "We also need to expand the kinematic system feels to basic and movements are robotic", then
// "do all" (suggestions 3, 4, 7, 8, 9 here). None of these change the pose as edited (h.Turn, h.Move: what the dots,
// the rings, Undo and the keyframes have); they're laid over it like the idle movement: the dots don't show them.

  const float LooseSecondsPerStep = 0.04f;    // loose timing at 1: each joint above the spine's first this much later
  const float KeyStillTurn = 0.5f * KinPi / 180.f, KeyStillMove = 0.001f;   // a bone's keys this near are the same
  const float RightLateSeconds = 0.08f;       // loose timing at 1, Left and right a little apart: the right arm this much more
  const double LooseShareMost = 0.25;         // a bone's delay: at most this share of the time between its keys around it
  const double LooseCapGrowth = 0.5;          // ... that most growing this much a second away from them (no jump at a key)
  const double BreathSeconds = 4.0;           // a breath (a loop: a whole number of them, none under 2.5 s)
  const double BreathIn = 0.4;                // the share of a breath taken breathing in
  const float BreathChestDegrees = 3.f;       // Breathing at 1: the spine's bend back from out to in (the neck and head
  const float BreathShoulderDegrees = 3.f;    // turned back as much), and each collarbone's rise
  const double DriftHz = 0.25, DriftHz2 = 0.6;   // Drift's two noises (the second half as much)
  const float DriftStillSpeed = 90.f * KinPi / 180.f;   // radians a second: a bone its keys turn this fast drifts none
  const float MotionFadeSeconds = 0.25f;      // the playing layers fade in and out this fast (real time)
  const double DriftSpeedSeconds = 0.01;      // drift: a bone's keyed turning speed measured over this much of the keys' time
  const float FootStillDistance = 0.03f;      // m: a foot this near its place at the keys either side (and turned
  const float FootStillTurn = 10.f * KinPi / 180.f;   // less than this) is meant to stand: it's kept there between them
  const double FootLockShortest = 0.05;       // s: keys nearer than this aren't a stand
  const double FootLockEase = 0.15;           // s: the lock eases in after a stand's first key and out before its last
  const float LookFadeSeconds = 0.3f;
  const float MaxLookYaw = 70.f * KinPi / 180.f;      // the most the chest, neck and head turn about up to look,
  const float MaxLookPitch = 40.f * KinPi / 180.f;    // and up or down
  const float LookEase = 0.12f;                       // s: the look's turn follows the place this smoothly
  const float LookBehindFrom = 110.f * KinPi / 180.f; // a place this far round off the face's way: the look fades out,
  const float LookBehindTo = 150.f * KinPi / 180.f;   // gone at this (no swing from side to side behind the head)
  const float MaxEyeTurn = 35.f * KinPi / 180.f;      // the eyes' most from the face's way (the game's own limit)
  const double SpringStep = 1.0 / 240.0;              // s: follow-through's springs are stepped this finely

  // ---- Poses at other times: the keyframes sampled (no layers) ----

  // A bone's edit at a keyframe time: its keys there (laid: keyframes laid in over h.Keys for some bones, the changes
  // that will be keyframed, KinTrail; &h.TailKeys, &h.FootKeys: those alone, the layers' keys as they settle or stop,
  // Foot lock's as last read; null: h.Keys alone), or the edit it has now (no keys)
  void EditAtIn(Held const& h, pose_keys::Anim const* laid, int bone, double time, float* turn, float* move)
  {
    bool own = laid == &h.TailKeys || laid == &h.FootKeys;
    pose_keys::Anim const& keys = own ? *laid : h.Keys;
    pose_keys::Channel const* c = nullptr;
    if (own || h.Keys.On)
    {
      c = laid ? pose_keys::Find(*laid, bone) : nullptr;
      if (!c && !own)
        c = pose_keys::Find(h.Keys, bone);
    }
    if (!c || !pose_keys::Sample(*c, time, turn, move, keys.Loop ? keys.Length : 0.0))
    {
      memcpy(turn, h.Turn[bone], 4 * sizeof(float));
      memcpy(move, h.Move[bone], 3 * sizeof(float));
    }
    QNorm(turn);
    float limit = MoveLimit(h, bone);
    for (int k = 0; k < 3; ++k)
      move[k] = !std::isfinite(move[k]) ? 0.f : (move[k] < -limit ? -limit : (move[k] > limit ? limit : move[k]));
  }

  void EditAt(Held const& h, int bone, double time, float* turn, float* move)
  {
    EditAtIn(h, nullptr, bone, time, turn, move);
  }

  void LocalFrom(Held const& h, int bone, float const* turn, float const* move, float* out)
  {
    float const* base = BaseOf(h, bone);
    memcpy(out, base, FloatsPerBone * sizeof(float));
    for (int k = 0; k < 3; ++k)
      out[k] += move[k];
    out[3] = 1.f;
    QMul(turn, base + 4, out + 4);
    QNorm(out + 4);
  }

  // A bone's pose at a keyframe time, from the held root down (frame: the held root's parent's; laid: as EditAtIn)
  void PlaceAtIn(Held const& h, pose_keys::Anim const* laid, int bone, double time, float const* frame, float* out)
  {
    int path[64];
    int count = 0;
    for (int i = bone; i >= 0 && i < h.Bones && count < 64 && h.InHeld[i]; i = h.Parents[i])
    {
      path[count++] = i;
      if (i == h.Root)
        break;
    }
    float world[FloatsPerBone];
    memcpy(world, frame, sizeof(world));
    for (int n = count - 1; n >= 0; --n)
    {
      float turn[4], move[3], local[FloatsPerBone], next[FloatsPerBone];
      EditAtIn(h, laid, path[n], time, turn, move);
      LocalFrom(h, path[n], turn, move, local);
      Compose(world, local, next);
      memcpy(world, next, sizeof(world));
    }
    memcpy(out, world, sizeof(world));
  }

  void PlaceAt(Held const& h, int bone, double time, float const* frame, float* out)
  {
    PlaceAtIn(h, nullptr, bone, time, frame, out);
  }

  // A bone's pose as edited now (h.Turn, h.Move: no keys, layers or idle movement), from the held root down (frame: as
  // PlaceAtIn)
  void PlaceEdited(Held const& h, int bone, float const* frame, float* out)
  {
    int path[64];
    int count = 0;
    for (int i = bone; i >= 0 && i < h.Bones && count < 64 && h.InHeld[i]; i = h.Parents[i])
    {
      path[count++] = i;
      if (i == h.Root)
        break;
    }
    float world[FloatsPerBone];
    memcpy(world, frame, sizeof(world));
    for (int n = count - 1; n >= 0; --n)
    {
      float local[FloatsPerBone], next[FloatsPerBone];
      EditedLocal(h, path[n], local);
      Compose(world, local, next);
      memcpy(world, next, sizeof(world));
    }
    memcpy(out, world, sizeof(world));
  }

  // Every held bone's pose at a keyframe time (frame: the held root's parent's; laid: as EditAtIn)
  void PoseAtIn(Held const& h, pose_keys::Anim const* laid, double time, float const* frame, float (*out)[FloatsPerBone])
  {
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n], p = h.Parents[i];
      float turn[4], move[3], local[FloatsPerBone];
      EditAtIn(h, laid, i, time, turn, move);
      LocalFrom(h, i, turn, move, local);
      Compose(i == h.Root || p < 0 || !h.InHeld[p] ? frame : out[p], local, out[i]);
    }
  }

  // ---- The handed locals' own world poses ----

  // The held bones' poses from these locals, from frame (the held root's parent's)
  void ComposeLocals(Held const& h, float (*locals)[FloatsPerBone], float const* frame, float (*out)[FloatsPerBone])
  {
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n], p = h.Parents[i];
      Compose(i == h.Root || p < 0 || !h.InHeld[p] ? frame : out[p], locals[i], out[i]);
    }
  }

  // A handed local turned by q in the world (about its own place; world: from these locals)
  void TurnLocal(Held const& h, int bone, float const* q, float (*locals)[FloatsPerBone], float (*world)[FloatsPerBone],
    float const* frame)
  {
    int p = h.Parents[bone];
    float parent[4];
    memcpy(parent, (bone == h.Root || p < 0 || !h.InHeld[p] ? frame : world[p]) + 4, sizeof(parent));
    QNorm(parent);
    float inverse[4], a[4], b[4], c[4];
    QConj(parent, inverse);
    QMul(inverse, q, a);
    QMul(a, parent, b);
    QMul(b, locals[bone] + 4, c);
    QNorm(c);
    memcpy(locals[bone] + 4, c, sizeof(c));
  }

  // ---- The layers ----

  // The layers' time: the playhead; while a play's end settles, past where it ended, and where they stopped once
  // stopped (KeepKeys, StopLayers)
  double LayerTime(Held const& h)
  {
    return h.KeysTailOn ? h.KeysTailAt + h.KeysTail : h.Keys.Time;
  }

  // The layers loop with their keyframes (while a play's end settles or they stop: the keys as they were; a play's end
  // didn't loop)
  bool LayersLoop(Held const& h)
  {
    pose_keys::Anim const& keys = h.KeysTailOn ? h.TailKeys : h.Keys;
    return keys.Loop && keys.Length > 0.0;
  }

  // The keyframes' Length the layers read (no keys left: the one they read last, KeepKeys)
  double LayersKeysLength(Held const& h)
  {
    return h.KeysTailOn ? h.TailKeys.Length : (h.Keys.Channels.empty() ? h.LayersLength : h.Keys.Length);
  }

  // The keyframes' time is the Timeline window's playhead previewing or a paused track's (dragged, not played): a
  // scrub, not a play
  bool KeysScrubbed(Held const& h)
  {
    return (g_TrackPreview || g_TrackPaused) && (h.Keys.Clock == pose_keys::Clock_Track ||
      (h.Keys.Clock == pose_keys::Clock_Clip && h.Clip.Clock == ClipTrackTime));
  }

  // A foot, its leg or the Hips has a change not keyframed yet
  bool FeetEdited(Held const& h)
  {
    for (int l = Limb_LeftLeg; l <= Limb_RightLeg; ++l)
      for (int i = h.Kin.Limbs[l].End; i >= 0 && i < h.Bones && h.InHeld[i]; i = i == h.Root ? -1 : h.Parents[i])
        if (KeyRefDiffers(h, i))
          return true;
    return false;
  }

  // 1 while the keyframes' time moves (played, not scrubbed) or a play's end settles, eased to 0 when it stops (real
  // time); the springs start afresh at 0. A play under stopped layers waits for them to fade, then starts afresh
  void UpdateMotionWeight(Held& h)
  {
    bool moving = (!h.KeysTailOn && h.Keys.On && PlayingKeys(h) && h.KeysTimeMoved && !KeysScrubbed(h)) ||
      (h.KeysTailOn && !h.KeysTailFrozen && h.KeysDt > 0.0);
    h.MotionRising = moving;
    float step = (float)g_ClipRealDt / MotionFadeSeconds;
    float weight = h.MotionWeight + (moving ? step : -step);
    h.MotionWeight = !(weight > 0.f) ? 0.f : (weight > 1.f ? 1.f : weight);
    if (h.MotionWeight <= 0.f)
    {
      for (int i = 0; i < h.Bones; ++i)
        h.SpringOk[i] = false;
      h.KeysTailOn = false;
    }
    if (!h.KeysTailOn && !h.TailKeys.Channels.empty())
      h.TailKeys = pose_keys::Anim();
    // Foot lock's own (FootLock): the same while the keys play (the layers stopping doesn't take it: an edit eases a
    // foot's stand itself), and in while the track holds them (its playhead dragged, paused, Time-lapse: the feet as in
    // a play) unless a change to the feet waits to be keyframed (shown as made)
    bool footIn = h.Keys.On && !h.Keys.Channels.empty() && ((PlayingKeys(h) && h.KeysTimeMoved) ||
      (h.Keys.Clock == pose_keys::Clock_Track && KeysScrubbed(h) && !FeetEdited(h)));
    float foot = h.FootWeight + (footIn ? step : -step), footBefore = h.FootWeight;
    h.FootWeight = !(foot > 0.f) ? 0.f : (foot > 1.f ? 1.f : foot);
    h.FootFading = h.FootWeight != footBefore;
  }

  // The upper body's parts (soft stops, drift)
  enum { Part_None = 0, Part_Spine, Part_Neck, Part_Head, Part_Collar, Part_UpperArm, Part_ForeArm, Part_Hand, Part_Finger };
  int PartOf(Held const& h, int bone)
  {
    KinRig const& k = h.Kin;
    if (k.Steps[bone] == 0 || h.Face[bone] || h.Helper[bone])
      return Part_None;
    if (h.Finger[bone])
      return Part_Finger;
    if (bone == k.Head)
      return Part_Head;
    int arm = k.Arm[bone];
    if (arm >= 0)
    {
      KinLimb const& l = k.Limbs[arm];
      return bone == l.End ? Part_Hand : bone == l.Mid ? Part_ForeArm : bone == l.Upper ? Part_UpperArm :
        bone == l.Collar ? Part_Collar : Part_None;
    }
    for (int n = 0; n < k.NeckCount; ++n)
      if (bone == k.Neck[n])
        return Part_Neck;
    for (int n = 1; n < k.SpineCount; ++n)
      if (bone == k.Spine[n])
        return Part_Spine;
    return Part_None;
  }

  bool KeysAround(Held const& h, pose_keys::Anim const& keys, int bone, double t, double& before, double& after);

  // Any of the playing layers asked for (Soft stops, Loose timing, Breathing, Drift): only then is a hand that stays
  // put kept there
  bool LayersAsked()
  {
    return g_SoftStops > 0.f || g_LooseTiming > 0.f || g_Breathing > 0.f || g_Drift > 0.f;
  }

  // A hand that stays put while its body moves (on a rail, on a wall): in the same place at the keyframes either side
  // of the playhead (past the last: its last two), a bone above it keyed differently there. Its arm keeps its time and
  // stops dead (no loose timing, no soft stop) and HandLock keeps it there. An arm that only holds its pose isn't one
  // (it settles).
  bool ArmStill(Held const& h, int limb)
  {
    KinLimb const& l = h.Kin.Limbs[limb];
    if (l.Upper < 0 || l.End < 0)
      return false;
    double t = h.Keys.Time, last = -1.0;
    for (int i = l.End; i >= 0 && i < h.Bones && h.InHeld[i]; i = h.Parents[i])
    {
      pose_keys::Channel const* c = pose_keys::Find(h.Keys, i);
      if (c && !c->Keys.empty())
        last = (std::max)(last, c->Keys.back().Time);
      if (i == h.Root)
        break;
    }
    if (last >= 0.0 && t >= last)
      t = last - 2.0 * pose_keys::TimeEpsilon;
    double t0 = 0.0, t1 = 0.0;
    if (!KeysAround(h, h.Keys, l.End, t, t0, t1))
      return false;
    float frame[FloatsPerBone] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f }, a[FloatsPerBone], b[FloatsPerBone];
    PlaceAt(h, l.End, t0, frame, a);
    PlaceAt(h, l.End, t1, frame, b);
    if (Distance3(a, b) > FootStillDistance ||
        fabsf(a[4] * b[4] + a[5] * b[5] + a[6] * b[6] + a[7] * b[7]) < cosf(0.5f * FootStillTurn))
      return false;
    for (int i = h.Parents[l.End]; i >= 0 && i < h.Bones && h.InHeld[i]; i = h.Parents[i])
    {
      pose_keys::Channel const* c = pose_keys::Find(h.Keys, i);
      float q0[4], m0[3], q1[4], m1[3];
      if (c && pose_keys::Sample(*c, t0, q0, m0) && pose_keys::Sample(*c, t1, q1, m1) &&
          (fabsf(q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3]) < cosf(0.5f * KeyStillTurn) ||
           Distance3(m0, m1) > KeyStillMove))
        return true;
      if (i == h.Root)
        break;
    }
    return false;
  }

  const int CarrySegUnknown = -3;

  // The key at or before t in a channel (-1: before its first)
  int SegmentAt(pose_keys::Channel const& c, double t)
  {
    std::vector<pose_keys::Key>::const_iterator it = std::upper_bound(c.Keys.begin(), c.Keys.end(), t,
      [](double value, pose_keys::Key const& key) { return value < key.Time; });
    return (int)(it - c.Keys.begin()) - 1;
  }

  // Keys s and s + 1 a move: not a Hold, not the same (within StillTurn and StillMove, as soft stops' rests)
  bool MoveSegment(pose_keys::Channel const& c, int s)
  {
    if (s < 0 || s + 1 >= (int)c.Keys.size() || c.Keys[(size_t)s].Ease == pose_keys::Ease_Hold)
      return false;
    pose_keys::Key const& a = c.Keys[(size_t)s];
    pose_keys::Key const& b = c.Keys[(size_t)s + 1];
    double dot = fabs((double)a.Turn[0] * b.Turn[0] + (double)a.Turn[1] * b.Turn[1] + (double)a.Turn[2] * b.Turn[2] +
      (double)a.Turn[3] * b.Turn[3]);
    if (dot < cos(0.5 * pose_keys::StillTurn))
      return true;
    for (int n = 0; n < 3; ++n)
      if (fabs((double)a.Move[n] - b.Move[n]) > pose_keys::StillMove)
        return true;
    return false;
  }

  // Soft stops: a part's carry past its stops and how soon it settles (Soft stops at 0.5: the hands carry 1.2 times
  // their segment's speed and settle quickest, the spine 0.4 and slowest); half on a bone follow-through springs (it
  // overshoots by itself); none over a clip or the Animation row. The whole carry: LooseLocal lays it in a move at a
  // time, as the layers fade and as a hand stays put.
  void FeelOf(Held const& h, int bone, pose_keys::Feel& feel)
  {
    feel = pose_keys::Feel();
    feel.MoveToo = true;
    if (!(g_SoftStops > 0.f) || h.Clip.On || AnimRowOn(h))
      return;
    static const float Carry[] = { 0.f, 0.4f, 0.6f, 0.8f, 0.6f, 0.9f, 1.f, 1.2f, 1.2f };
    static const float Settle[] = { 0.1f, 0.14f, 0.11f, 0.1f, 0.12f, 0.11f, 0.09f, 0.07f, 0.06f };
    int part = PartOf(h, bone);
    float carry = Carry[part] * 2.f * g_SoftStops;
    KinRig const& k = h.Kin;
    if (g_FollowThrough > 0.f && std::find(k.Sprung, k.Sprung + k.SprungCount, bone) != k.Sprung + k.SprungCount)
      carry *= 0.5f;
    feel.Carry = carry;
    feel.Settle = Settle[part];
  }

  // Loose timing's most delay for a bone at the layers' time t: a share of the time between its keys around t, growing
  // by LooseCapGrowth a second away from them. length: the loop's (0: not looped), the keys one before and after count
  // too, so its ends get the same
  double LooseCap(pose_keys::Channel const& c, double t, double length)
  {
    double most = 1e9;
    int copies = length > 0.0 ? 1 : 0;
    for (size_t n = 1; n < c.Keys.size(); ++n)
      for (int copy = -copies; copy <= copies; ++copy)
      {
        double from = c.Keys[n - 1].Time, to = c.Keys[n].Time, at = t + copy * length;
        double away = at < from ? from - at : (at > to ? at - to : 0.0);
        most = (std::min)(most, LooseShareMost * (to - from) + LooseCapGrowth * away);
      }
    return most;
  }

  // Loose timing: a bone of the upper body from its keyframes a moment before the playhead, more the farther it is
  // from the spine's first bone (the chest leads, the head and arms come a little later, the hands later still; the
  // legs and the Hips never: the feet stay on their keys), the right arm a little more (SidesApart); not the face, nor
  // an arm whose hand stays put (ArmLooseShare). With the soft stops' settle (FeelOf), laid in a move at a time: a move
  // under way as the layers start keeps none, so nothing runs back. Looped or not eased as Loop changes
  // (LoopLifeWeight). A play's end settling, or the layers stopped mid-play (keys off, keyframes changed): from the
  // keys as they were (TailKeys), what the layers add to them there laid over the pose as it is (an edit, a new time
  // or a play shows at once; what they add fades with them). fade: the layers' weight over the last frame's while they
  // fade. False: not for this bone now.
  bool LooseLocal(Held& h, int bone, float* local, float* turn, float fade)
  {
    KinRig const& k = h.Kin;
    double delayBefore = h.LooseDelay[bone], mostBefore = h.LooseMost[bone];
    h.LooseDelay[bone] = 0.0;
    h.LooseMost[bone] = -1.0;
    if (!(h.MotionWeight > 0.f) || (!h.Keys.On && !h.KeysTailOn) || k.Steps[bone] == 0)
      return false;
    pose_keys::Channel const* c = pose_keys::Find(h.KeysTailOn ? h.TailKeys : h.Keys, bone);
    if (!c)
    {
      h.CarrySeg[bone] = CarrySegUnknown;
      h.CarryNow[bone] = 0.f;
      return false;
    }
    int arm = k.Arm[bone];
    float free = arm >= 0 ? 1.f - h.ArmStillWeight[arm] : 1.f;
    float share = arm >= 0 ? h.ArmLooseShare[arm] : h.LooseShare;
    pose_keys::Feel feel;
    FeelOf(h, bone, feel);
    double delay = 0.0;
    if (g_LooseTiming > 0.f && !h.Face[bone] && share > 0.f)
    {
      double whole = LooseSecondsPerStep * k.Steps[bone] + (g_SidesApart && arm == Limb_RightArm ? RightLateSeconds :
        0.f), step = LooseCapGrowth * h.KeysDt;
      double most = (std::min)(whole, LooseCap(*c, LayerTime(h), LayersLoop(h) ? LayersKeysLength(h) : 0.0));
      if (mostBefore >= 0.0)   // (Loop ticked or unticked mid-play: eased to the new cap)
        most = (std::max)(mostBefore - step, (std::min)(mostBefore + step, most));
      // Past the end of its last move: no later till it's there and settled (it gets there at its keys' speed)
      int stop = (int)c->Keys.size() - 1;
      while (stop > 0 && !MoveSegment(*c, stop - 1))
        --stop;
      double last = stop < 0 ? 0.0 : c->Keys[(size_t)stop].Time, at = LayerTime(h);
      double settle = h.CarryNow[bone] > 0.f ? 4.0 * feel.Settle : 0.0;
      if (LayersLoop(h))   // (no longer than lets its whole delay be back by the loop's end, for the first move)
        settle = (std::max)(0.0, (std::min)(settle, LayersKeysLength(h) - last - delayBefore -
          (g_LooseTiming * whole * share - delayBefore) / LooseCapGrowth));
      if (at > last && at - h.KeysDt - delayBefore < last + settle)
        most = (std::min)(most, delayBefore / share);
      h.LooseMost[bone] = most;
      delay = (std::min)(g_LooseTiming * whole, most) * share;
      delay = (std::min)(delay, delayBefore + h.KeysDt);   // (no faster than the time: the bone never runs back)
      h.LooseDelay[bone] = delay;
    }
    bool loop = LayersLoop(h);
    double length = (h.KeysTailOn ? h.TailKeys : h.Keys).Length;
    // (a time on the keys: wrapped as they loop, a loop's end kept as its end; wrapped past a play's end: its end)
    auto timeIn = [&](double at, bool wrap)
    {
      if (wrap && at > length)
        return h.KeysTailOn ? length : fmod(at, length);
      if (wrap && at < 0.0)
        return fmod(at, length) + length;
      return at < 0.0 ? 0.0 : at;
    };
    double t = timeIn(LayerTime(h) - delay, loop);
    // The carry: what it was (none as the layers start), all of it from the start of a move, fading with the layers;
    // less as the hand stays put
    int seg = SegmentAt(*c, t);
    if (h.CarrySeg[bone] == CarrySegUnknown)
      h.CarrySeg[bone] = SegmentAt(*c, t - h.KeysDt - 1e-9);   // (a move that starts this frame gets it all)
    bool fresh = seg != h.CarrySeg[bone] && MoveSegment(*c, seg);
    float carry = fresh ? feel.Carry * (h.MotionRising ? 1.f : h.MotionWeight) : h.CarryNow[bone] * fade;
    carry = (std::min)(carry, feel.Carry);
    h.CarryNow[bone] = carry;
    h.CarrySeg[bone] = seg;
    // (shown as its share of what the whole carry adds: the same fade each frame, past the carry's own caps)
    float shown = feel.Carry > 0.f ? carry / feel.Carry * free : 0.f;
    if (!(delay > 0.0) && !(shown > 0.f))
      return false;
    if (!(shown > 0.f))
      feel.Carry = 0.f;
    double now = LayerTime(h), raw = now - delay;
    auto sampleAt = [&](bool looping, float* q, float* m)
    {
      double at = timeIn(raw, looping || (loop && h.KeysWrapped));   // (not looped: wrapped as the playhead did)
      if (!pose_keys::SampleFeel(*c, at, q, m, looping ? length : 0.0, feel))
        return false;
      QNorm(q);
      if (shown > 0.f && shown < 1.f)
      {
        pose_keys::Feel plain = feel;
        plain.Carry = 0.f;
        float plainTurn[4], plainMove[3], blended[4];
        if (pose_keys::SampleFeel(*c, at, plainTurn, plainMove, looping ? length : 0.0, plain))
        {
          QNorm(plainTurn);
          QSlerp(plainTurn, q, shown, blended);
          QNorm(blended);
          memcpy(q, blended, sizeof(blended));
          for (int n = 0; n < 3; ++n)
            m[n] = plainMove[n] + (m[n] - plainMove[n]) * shown;
        }
      }
      return true;
    };
    // (a loop's last key keeps no room to settle: the two eased as Loop changes, no jump)
    float looped = length > 0.0 ? (h.LoopLifeWeight > 1.f ? 1.f : (h.LoopLifeWeight > 0.f ? h.LoopLifeWeight : 0.f)) : 0.f;
    float move[3];
    if (!sampleAt(looped >= 1.f, turn, move))
      return false;
    if (looped > 0.f && looped < 1.f)
    {
      float loopTurn[4], loopMove[3], blended[4];
      if (sampleAt(true, loopTurn, loopMove))
      {
        QSlerp(turn, loopTurn, looped, blended);
        QNorm(blended);
        memcpy(turn, blended, sizeof(blended));
        for (int n = 0; n < 3; ++n)
          move[n] += (loopMove[n] - move[n]) * looped;
      }
    }
    if (h.KeysTailOn)
    {
      // (the keys there as the pose was made from them: what the layers add, turned in the parent's frame)
      float plainTurn[4], plainMove[3], inverse[4], added[4], edit[4];
      if (pose_keys::Sample(*c, now, plainTurn, plainMove, h.TailKeys.Loop ? length : 0.0))
      {
        QNorm(plainTurn);
        QConj(plainTurn, inverse);
        QMul(turn, inverse, added);
        QNorm(added);
        memcpy(edit, h.Turn[bone], sizeof(edit));
        QNorm(edit);
        QMul(added, edit, turn);
        QNorm(turn);
        for (int n = 0; n < 3; ++n)
          move[n] = h.Move[bone][n] + (move[n] - plainMove[n]);
      }
    }
    float limit = MoveLimit(h, bone);
    for (int k = 0; k < 3; ++k)
      move[k] = !std::isfinite(move[k]) ? 0.f : (move[k] < -limit ? -limit : (move[k] > limit ? limit : move[k]));
    LocalFrom(h, bone, turn, move, local);
    return true;
  }

  // The roll and twist bones follow their drivers (2026-11-16, laid last: after the feet, the look and the springs, so
  // they follow those too): an elbow or knee roll takes its forearm's or shin's whole turn (the game keeps them so),
  // Faith's twist bones their share of their driver's turn about their own X (her rules, as the clips have them). A
  // driver's turn: its edit as laid (turns: h.Turn, or loose timing's sample) with what the layers added to it since
  // (before: the locals before the layers). With "Roll and twist bones follow".
  void HelpersFollow(Held const& h, float (*locals)[FloatsPerBone], float (*before)[FloatsPerBone], float (*turns)[4])
  {
    KinRig const& k = h.Kin;
    auto driverTurn = [&](int d, float* out)
    {
      float inverse[4], added[4];
      QConj(before[d] + 4, inverse);
      QMul(locals[d] + 4, inverse, added);   // local = added x before (each layer turns a local in its parent's frame)
      QNorm(added);
      QMul(added, turns[d], out);
      QNorm(out);
    };
    for (int r = 0; r < k.RollCount; ++r)
    {
      int roll = k.Rolls[r][0], d = k.Rolls[r][1];
      float t[4], q[4];
      driverTurn(d, t);
      if (QIsIdentity(t))
        continue;
      QMul(t, locals[roll] + 4, q);
      QNorm(q);
      memcpy(locals[roll] + 4, q, sizeof(q));
    }
    for (int i = 0; i < k.TwistCount; ++i)
    {
      KinTwist const& rule = k.Twists[i];
      float t[4];
      driverTurn(rule.Driver, t);
      if (QIsIdentity(t))
        continue;
      // The driver's turn in its own frame (base^-1 x turn x base), its twist as the rule measures it
      float const* base = BaseOf(h, rule.Driver) + 4;
      float inverse[4], a[4], q[4];
      QConj(base, inverse);
      QMul(inverse, t, a);
      QMul(a, base, q);
      QNorm(q);
      float x = q[0], y = q[1], z = q[2], w = q[3], angle;
      if (rule.Kind == 0)
        angle = 2.f * atan2f(w < 0.f ? -x : x, fabsf(w));
      else if (rule.Kind == 1)
        angle = atan2f(2.f * (y * z + x * w), 1.f - 2.f * (x * x + y * y));
      else
        angle = atan2f(2.f * (x * w - y * z), 1.f - 2.f * (x * x + y * y));
      float half = 0.5f * rule.Share * angle, turn[4] = { sinf(half), 0.f, 0.f, cosf(half) }, out[4];
      QMul(locals[rule.Bone] + 4, turn, out);
      QNorm(out);
      memcpy(locals[rule.Bone] + 4, out, sizeof(out));
    }
  }

  // The latest key time at or before t, and the first after it, in keys, of the bones that place a bone (it and those
  // above it to the held root). False: none on a side, or they're nearer than FootLockShortest.
  bool KeysAround(Held const& h, pose_keys::Anim const& keys, int bone, double t, double& before, double& after)
  {
    bool b = false, a = false;
    for (int i = bone; i >= 0 && i < h.Bones && h.InHeld[i]; i = h.Parents[i])
    {
      pose_keys::Channel const* c = pose_keys::Find(keys, i);
      if (c && !c->Keys.empty())
      {
        std::vector<pose_keys::Key>::const_iterator it = std::upper_bound(c->Keys.begin(), c->Keys.end(), t,
          [](double value, pose_keys::Key const& key) { return value < key.Time; });
        if (it != c->Keys.begin())
        {
          double k0 = (it - 1)->Time;
          if (!b || k0 > before)
            before = k0;
          b = true;
        }
        if (it != c->Keys.end())
        {
          double k1 = it->Time;
          if (!a || k1 < after)
            after = k1;
          a = true;
        }
      }
      if (i == h.Root)
        break;
    }
    return a && b && after - before > FootLockShortest;
  }

  // A foot's stand at t in keys (laid: as PlaceAtIn): a foot as good as still at the keys either side of t
  // (FootStillDistance, FootStillTurn: it's meant to stand), its place and turn on the line between those two; how far
  // it's in (0: none): eased in after the first key and out before the second (FootLockEase: what else moves the foot,
  // the idle movement, doesn't jump at the keys) unless the stretch before or after stands too (a foot standing over
  // several keys doesn't dip at them). ramps: 1 eased in at t, 2 eased out
  float FootStand(Held const& h, pose_keys::Anim const& keys, pose_keys::Anim const* laid, int foot, double t,
    float const* frame, float* place, float* turn, int* ramps = nullptr)
  {
    double t0 = 0.0, t1 = 0.0;
    if (!KeysAround(h, keys, foot, t, t0, t1) || !(t >= t0 && t <= t1))
      return 0.f;
    float a[FloatsPerBone], b[FloatsPerBone];
    PlaceAtIn(h, laid, foot, t0, frame, a);
    PlaceAtIn(h, laid, foot, t1, frame, b);
    float dot = fabsf(a[4] * b[4] + a[5] * b[5] + a[6] * b[6] + a[7] * b[7]);
    if (Distance3(a, b) > FootStillDistance || dot < cosf(0.5f * FootStillTurn))
      return 0.f;
    float s = (float)((t - t0) / (t1 - t0));
    for (int k = 0; k < 3; ++k)
      place[k] = a[k] + (b[k] - a[k]) * s;
    QSlerp(a + 4, b + 4, s, turn);
    auto stands = [&](double at)
    {
      double s0 = 0.0, s1 = 0.0;
      if (!KeysAround(h, keys, foot, at, s0, s1))
        return false;
      float p0[FloatsPerBone], p1[FloatsPerBone];
      PlaceAtIn(h, laid, foot, s0, frame, p0);
      PlaceAtIn(h, laid, foot, s1, frame, p1);
      return Distance3(p0, p1) <= FootStillDistance &&
        fabsf(p0[4] * p1[4] + p0[5] * p1[5] + p0[6] * p1[6] + p0[7] * p1[7]) >= cosf(0.5f * FootStillTurn);
    };
    double ease = (std::min)(FootLockEase, 0.25 * (t1 - t0));
    auto ramp = [&](double gone)
    {
      double e = gone / ease;
      return e >= 1.0 ? 1.0 : (e <= 0.0 ? 0.0 : e * e * (3.0 - 2.0 * e));
    };
    bool start = t - t0 < ease && !stands(t0 - 2.0 * pose_keys::TimeEpsilon);
    bool end = t1 - t < ease && !stands(t1 + 2.0 * pose_keys::TimeEpsilon);
    if (ramps)
      *ramps = (start ? 1 : 0) + (end ? 2 : 0);
    return (float)(std::min)(start ? ramp(t - t0) : 1.0, end ? ramp(t1 - t) : 1.0);
  }

  // How far a foot's ease from an edit has come (FootBlend, eased): 0 as it was shown, 1 done (or none)
  float FootEased(Held const& h, int leg)
  {
    float x = h.FootBlend[leg];
    return !(x < 1.f) ? 1.f : (x > 0.f ? x * x * (3.f - 2.f * x) : 0.f);
  }

  // A foot's stand eased from the one an edit moved it from (FootFrom*; FootFromIn under 0: only its share, by
  // FootFromShare); share: the stand's in, then the lock's share of the stand (FootWeight with it)
  void FootFromBlend(Held const& h, int leg, float& share, float* place, float* turn)
  {
    share = share > 0.f ? h.FootWeight * share : 0.f;
    float s = FootEased(h, leg);
    if (!(s < 1.f))
      return;
    if (h.FootFromIn[leg] < 0.f)
    {
      if (share > 0.f)
        share = (std::max)(0.f, (std::min)(1.f, share + h.FootFromShare[leg] * (1.f - s)));
      return;
    }
    float from = h.FootFromIn[leg] * (1.f - s), to = share * s, sum = from + to;
    if (from > 0.f)
    {
      for (int k = 0; k < 3; ++k)
        place[k] = (h.FootFromPlace[leg][k] * from + (to > 0.f ? place[k] * to : 0.f)) / sum;
      float q[4];
      if (to > 0.f)
        QSlerp(h.FootFromTurn[leg], turn, to / sum, q);
      else
        memcpy(q, h.FootFromTurn[leg], sizeof(q));
      memcpy(turn, q, sizeof(q));
    }
    share = sum;
  }

  // Feet stay put between keys while the keyframes play or the track holds them: a foot that stands (FootStand) is kept
  // on its stand's line, its leg bent to it (its own bend plane kept, the knee's limits), by FootWeight
  // (UpdateMotionWeight); not with a clip on (the pose under the keys moves). An edit that moves where a foot
  // stands, or starts or ends its stand, eases it from the stand as shown (MotionFadeSeconds), to its end even as
  // FootWeight runs out; an edit whose keys move the foot but not its stand while that runs eases on from the foot as
  // shown. A keyframe dragged on the Pose timeline (KeysDragRevision): the foot goes with the pose at once; as the drag
  // starts or ends a stand or its ease in or out, what the lock's share changes by there eases out over it. A
  // time set between frames (Undo of a load, the Pose timeline, a frame step) or dragged on the track shows at once,
  // the foot with the pose (a running ease ends). Keys off or all removed: what it added to the keys as last read, over
  // the foot as edited now (the idle movement still held off), fading.
  void FootLock(Held& h, float (*locals)[FloatsPerBone], float const* frame, float (*world)[FloatsPerBone])
  {
    bool live = h.Keys.On && !h.Keys.Channels.empty();
    bool easing = h.FootBlend[0] < 1.f || h.FootBlend[1] < 1.f;
    if (!g_FootLock || !(h.FootWeight > 0.f || easing) || h.Clip.On || AnimRowOn(h) || (!live && !h.FootKeysOk))
    {
      if (h.FootKeysOk)
        h.FootKeys = pose_keys::Anim();
      h.FootKeysOk = h.FootRawOk[0] = h.FootRawOk[1] = false;
      h.FootBlend[0] = h.FootBlend[1] = 1.f;
      return;
    }
    bool changed = live && (!h.FootKeysOk || h.Keys.Revision != h.FootRevision);
    bool dragged = h.Keys.Revision == h.KeysDragRevision;
    bool atOnce = live && h.FootKeysOk && (h.FootTime != h.KeysTimeBefore || (KeysScrubbed(h) && h.KeysTimeMoved));
    if (atOnce)
      h.FootBlend[0] = h.FootBlend[1] = 1.f;
    bool wasRead = changed && h.FootKeysOk && !atOnce;   // (FootKeys: the keys before the change)
    if (live)
      h.FootTime = h.Keys.Time;
    double t = h.FootTime;
    pose_keys::Anim const& keys = live ? h.Keys : h.FootKeys;
    pose_keys::Anim const* laid = live ? nullptr : &h.FootKeys;
    float step = (float)g_ClipRealDt / MotionFadeSeconds;
    for (int l = Limb_LeftLeg; l <= Limb_RightLeg; ++l)
    {
      KinLimb const& limb = h.Kin.Limbs[l];
      int leg = l - Limb_LeftLeg;
      if (limb.Upper < 0)
      {
        h.FootRawOk[leg] = false;
        continue;
      }
      float place[3] = { 0.f, 0.f, 0.f }, turn[4] = { 0.f, 0.f, 0.f, 1.f };
      float was[3] = { 0.f, 0.f, 0.f }, wasTurn[4] = { 0.f, 0.f, 0.f, 1.f }, wasShare = 0.f;
      int ramps = 0, wasRamps = 0;
      float in = FootStand(h, keys, laid, limb.End, t, frame, place, turn, &ramps), loose = 0.f, keptGap = 0.f;
      bool started = false, shareOnly = false, stays = false;
      if (in > 0.f && !live)
      {
        float keyed[FloatsPerBone], edited[FloatsPerBone], inverse[4], add[4];
        PlaceAtIn(h, laid, limb.End, t, frame, keyed);
        PlaceEdited(h, limb.End, frame, edited);
        QNorm(keyed + 4);
        QNorm(edited + 4);
        for (int k = 0; k < 3; ++k)
          place[k] = edited[k] + (place[k] - keyed[k]);
        QConj(keyed + 4, inverse);
        QMul(turn, inverse, add);
        QMul(add, edited + 4, turn);
        QNorm(turn);
      }
      if (wasRead)
      {
        float wasIn = FootStand(h, h.FootKeys, &h.FootKeys, limb.End, t, frame, was, wasTurn, &wasRamps);
        bool moved = dragged ? (wasIn > 0.f) != (in > 0.f) || wasRamps != ramps : fabsf(wasIn - in) > 1e-4f ||
          (in > 0.f && (Distance3(was, place) > 1e-4f || fabsf(wasTurn[0] * turn[0] + wasTurn[1] * turn[1] +
          wasTurn[2] * turn[2] + wasTurn[3] * turn[3]) < 0.999999f));
        if (moved)
        {
          stays = dragged && wasIn > 0.f && in > 0.f;
          FootFromBlend(h, leg, wasIn, was, wasTurn);   // (from the stand as shown, its share)
          started = true;
          shareOnly = dragged;
          wasShare = h.FootRawOk[leg] ? wasIn : 0.f;
          loose = 1.f - wasIn;
          keptGap = 1.f - FootEased(h, leg);
          h.FootFromIn[leg] = dragged ? -1.f : wasIn;
          h.FootFromShare[leg] = stays ? wasShare - h.FootWeight * in : 0.f;
          memcpy(h.FootFromPlace[leg], was, sizeof(was));
          memcpy(h.FootFromTurn[leg], wasTurn, sizeof(wasTurn));
          h.FootBlend[leg] = 0.f;
        }
      }
      float weight = in;
      FootFromBlend(h, leg, weight, place, turn);
      float left = 1.f - FootEased(h, leg);
      if (h.FootBlend[leg] < 1.f)
        h.FootBlend[leg] = (std::min)(1.f, h.FootBlend[leg] + step);
      if (!(weight > 0.f) && !(left > 0.f))
      {
        h.FootRawOk[leg] = false;
        continue;
      }
      ComposeLocals(h, locals, frame, world);
      if (wasRead && !dragged && !started && left > 0.f && h.FootRawOk[leg])
      {
        float a[FloatsPerBone], b[FloatsPerBone];   // (the foot in the keys before and after: not the idle or the play)
        PlaceAtIn(h, &h.FootKeys, limb.End, t, frame, a);
        PlaceAtIn(h, nullptr, limb.End, t, frame, b);
        QNorm(a + 4);
        QNorm(b + 4);
        if (Distance3(a, b) > 1e-4f || fabsf(a[4] * b[4] + a[5] * b[5] + a[6] * b[6] + a[7] * b[7]) < 0.999999f)
        {
          started = true;   // (the share the lock doesn't hold, after what's left of the ease's; from the stand as shown)
          loose = 1.f - weight;
          keptGap = left;
          left = 1.f;
          h.FootFromIn[leg] = weight;
          memcpy(h.FootFromPlace[leg], place, sizeof(place));
          memcpy(h.FootFromTurn[leg], turn, sizeof(turn));
          h.FootBlend[leg] = (std::min)(1.f, step);
        }
      }
      if (started)
      {
        // What the edit moved the foot by where the lock didn't hold it (the rest of the leg's change, from the foot
        // before its lock last frame): eased out with the stand too, so the foot doesn't jump. shareOnly: what the
        // lock added to the foot over what it adds now (the keys' own movement shows at once; stays: the stand goes on,
        // what the lock held of it stays there)
        float const identity[4] = { 0.f, 0.f, 0.f, 1.f };
        float const* rawWas = h.FootRawOk[leg] && !stays ? h.FootRaw[leg] : world[limb.End];
        float kept[4], part[4];
        if (keptGap > 0.f)
          QSlerp(identity, h.FootGapTurn[leg], keptGap, kept);
        else
          memcpy(kept, identity, sizeof(kept));
        for (int k = 0; k < 3; ++k)
          h.FootGap[leg][k] = h.FootGap[leg][k] * keptGap + (shareOnly ? (was[k] - rawWas[k]) * wasShare -
            (place[k] - world[limb.End][k]) * weight : (rawWas[k] - world[limb.End][k]) * loose);
        // (the turn shown before over the one shown now, each with the lock's share of the stand)
        float before[4], raw[4], wasShown[4], shown[4], inverse[4];
        memcpy(before, rawWas + 4, sizeof(before));
        memcpy(raw, world[limb.End] + 4, sizeof(raw));
        QNorm(before);
        QNorm(raw);
        QSlerp(before, shareOnly ? wasTurn : turn, shareOnly ? wasShare : 1.f - loose, wasShown);
        QSlerp(raw, turn, shareOnly ? weight : 1.f - loose, shown);
        if (shareOnly)
        {
          float added[4];
          QConj(before, inverse);
          QMul(wasShown, inverse, added);
          QMul(added, raw, wasShown);
        }
        QConj(shown, inverse);
        QMul(wasShown, inverse, part);
        QNorm(part);
        QMul(kept, part, h.FootGapTurn[leg]);
        QNorm(h.FootGapTurn[leg]);
      }
      memcpy(h.FootRaw[leg], world[limb.End], sizeof(h.FootRaw[leg]));
      h.FootRawOk[leg] = true;
      float now[4];
      memcpy(now, world[limb.End] + 4, sizeof(now));
      QNorm(now);
      float target[3], targetTurn[4];
      for (int k = 0; k < 3; ++k)
        target[k] = world[limb.End][k] + (place[k] - world[limb.End][k]) * weight + h.FootGap[leg][k] * left;
      QSlerp(now, turn, weight, targetTurn);
      if (left > 0.f)
      {
        float const identity[4] = { 0.f, 0.f, 0.f, 1.f };
        float gap[4], q[4];
        QSlerp(identity, h.FootGapTurn[leg], left, gap);
        QMul(gap, targetTurn, q);
        QNorm(q);
        memcpy(targetTurn, q, sizeof(q));
      }
      if (Distance3(world[limb.End], target) > HoldSlack)
      {
        float hinge[3];
        bool hingeOk = g_JointHinges && LimbHingeWorld(limb, world, hinge);
        LimbSolve solve;
        SolveTwo(world[limb.Upper], world[limb.Mid], world[limb.End], target, hingeOk ? hinge : nullptr, false,
          g_JointHinges, solve);
        TurnLocal(h, limb.Upper, solve.TurnA, locals, world, frame);
        ComposeLocals(h, locals, frame, world);
        TurnLocal(h, limb.Mid, solve.TurnB, locals, world, frame);
        ComposeLocals(h, locals, frame, world);
      }
      float inverse[4], q[4];
      memcpy(now, world[limb.End] + 4, sizeof(now));
      QNorm(now);
      QConj(now, inverse);
      QMul(targetTurn, inverse, q);
      QNorm(q);
      TurnLocal(h, limb.End, q, locals, world, frame);
    }
    if (changed)
    {
      h.FootKeys = h.Keys;
      h.FootRevision = h.Keys.Revision;
      h.FootKeysOk = true;
    }
  }

  // A hand that stays put (ArmStill, by ArmStillWeight) kept at its keyed place and turn while the layers move the body
  // above it (the spine's loose timing and soft stops, breathing, drift, the springs): its arm bent to it as FootLock
  // bends a leg; not with a clip on (the pose under the keys moves). While a play's end settles or the layers stop: the
  // hand as edited now, as it fades.
  void HandLock(Held& h, float (*locals)[FloatsPerBone], float const* frame, float (*world)[FloatsPerBone])
  {
    if (!(h.MotionWeight > 0.f) || h.Clip.On || AnimRowOn(h))
      return;
    for (int l = Limb_LeftArm; l <= Limb_RightArm; ++l)
    {
      KinLimb const& limb = h.Kin.Limbs[l];
      float weight = h.MotionWeight * h.ArmStillWeight[l];
      if (!(weight > 0.f) || limb.Upper < 0 || limb.Mid < 0 || limb.End < 0)
        continue;
      float place[FloatsPerBone];
      if (h.KeysTailOn)
        PlaceEdited(h, limb.End, frame, place);
      else
        PlaceAt(h, limb.End, h.Keys.Time, frame, place);
      ComposeLocals(h, locals, frame, world);
      float target[3], targetTurn[4], now[4];
      for (int k = 0; k < 3; ++k)
        target[k] = world[limb.End][k] + (place[k] - world[limb.End][k]) * weight;
      memcpy(now, world[limb.End] + 4, sizeof(now));
      QNorm(now);
      QNorm(place + 4);
      QSlerp(now, place + 4, weight, targetTurn);
      if (Distance3(world[limb.End], target) > HoldSlack)
      {
        float hinge[3];
        bool hingeOk = g_JointHinges && LimbHingeWorld(limb, world, hinge);
        LimbSolve solve;
        SolveTwo(world[limb.Upper], world[limb.Mid], world[limb.End], target, hingeOk ? hinge : nullptr, false,
          g_JointHinges, solve);
        TurnLocal(h, limb.Upper, solve.TurnA, locals, world, frame);
        ComposeLocals(h, locals, frame, world);
        TurnLocal(h, limb.Mid, solve.TurnB, locals, world, frame);
        ComposeLocals(h, locals, frame, world);
      }
      float inverse[4], q[4];
      memcpy(now, world[limb.End] + 4, sizeof(now));
      QNorm(now);
      QConj(now, inverse);
      QMul(targetTurn, inverse, q);
      QNorm(q);
      TurnLocal(h, limb.End, q, locals, world, frame);
    }
  }

  // The way the eyes look in world (each eye to its iris, the eyes' middle): false without eyes
  bool EyesGaze(Held const& h, float (*world)[FloatsPerBone], float* middle, float* gaze)
  {
    KinRig const& k = h.Kin;
    if (k.EyeCount <= 0)
      return false;
    middle[0] = middle[1] = middle[2] = gaze[0] = gaze[1] = gaze[2] = 0.f;
    for (int e = 0; e < k.EyeCount; ++e)
    {
      float g[3] = { world[k.Iris[e]][0] - world[k.Eye[e]][0], world[k.Iris[e]][1] - world[k.Eye[e]][1],
        world[k.Iris[e]][2] - world[k.Eye[e]][2] };
      Normalize3(g);
      for (int i = 0; i < 3; ++i)
      {
        gaze[i] += g[i];
        middle[i] += world[k.Eye[e]][i] / (float)k.EyeCount;
      }
    }
    if (Length3(gaze) < 1e-5f)
      return false;
    Normalize3(gaze);
    return true;
  }

  // The face's own way and the eyes' middle in world, from the head (the rig's FaceGaze, FaceMiddle): false without
  // them
  bool FaceNow(Held const& h, float (*world)[FloatsPerBone], float* middle, float* facing)
  {
    KinRig const& k = h.Kin;
    if (!k.FaceOk || k.Head < 0)
      return false;
    float q[4], t[3];
    memcpy(q, world[k.Head] + 4, sizeof(q));
    QNorm(q);
    QRot(q, k.FaceGaze, facing);
    Normalize3(facing);
    QRot(q, k.FaceMiddle, t);
    for (int i = 0; i < 3; ++i)
      middle[i] = world[k.Head][i] + t[i];
    return true;
  }

  // Look_Point's place at first: 1.5 m in front of the face as posed (needs the pose's world)
  void PlaceLookPoint(Held& h)
  {
    static float w[MaxBones][FloatsPerBone];
    if (!h.WorldOk)
      return;
    ComposeHeld(h, w);
    float middle[3], facing[3];
    if (!FaceNow(h, w, middle, facing))
      return;
    for (int k = 0; k < 3; ++k)
      h.LookPoint[k] = middle[k] + facing[k] * 1.5f;
    h.LookPointOk = true;
  }

  // Look at: the chest, the neck and the head turned a share each towards the place (Amount: how much of the way they
  // take), then the eyes to it. The turn is measured from the face's own way (the head's: FaceNow) in the pose before
  // the voice (plain: before), so a voice's nods and glances ride on top of it: a yaw about the character's up (at
  // most MaxLookYaw) and a pitch across it (MaxLookPitch), eased (LookEase) so a moving camera or point doesn't jump
  // it; a place behind (LookBehindFrom - LookBehindTo off the face's way) fades the turn and the eyes out instead of
  // swinging them from one side to the other. The eyes: each at the place alone, or with a voice moving the eyes both
  // by one turn (its glances kept), at most MaxEyeTurn from the face's way. Every frame from the pose as it is, so it
  // keeps looking while the body moves. Needs the world (worldOk): the camera and the point are places in it.
  void LookAt(Held& h, float (*locals)[FloatsPerBone], float (*plain)[FloatsPerBone], float const* frame,
    float (*world)[FloatsPerBone], bool worldOk)
  {
    KinRig const& k = h.Kin;
    bool can = k.FaceOk && k.EyeCount > 0 && k.Head >= 0 && worldOk;
    if (can && h.LookMode == Look_Point && !h.LookPointOk)
    {
      // (placed where the world first is known: 1.5 m in front of the face)
      float middle[3], facing[3];
      ComposeLocals(h, plain, frame, world);
      if (FaceNow(h, world, middle, facing))
      {
        for (int i = 0; i < 3; ++i)
          h.LookPoint[i] = middle[i] + facing[i] * 1.5f;
        h.LookPointOk = true;
      }
    }
    float target[3];
    bool targetOk = false;
    if (can && h.LookMode == Look_Camera && !pose_view::SeesThrough(h.Id))   // (seen through: the camera is its eyes)
    {
      std::lock_guard<std::mutex> lock(g_ViewMutex);
      if (g_View.Ok)
      {
        target[0] = g_View.T[12];
        target[1] = g_View.T[13];
        target[2] = g_View.T[14];
        targetOk = true;
      }
    }
    else if (can && h.LookMode == Look_Point && h.LookPointOk)
    {
      memcpy(target, h.LookPoint, sizeof(target));
      targetOk = true;
    }
    if (targetOk)
    {
      memcpy(h.LookTarget, target, sizeof(target));
      h.LookTargetOk = true;
    }
    float step = (float)g_ClipRealDt / LookFadeSeconds;
    float weight = h.LookWeight + (targetOk ? step : -step);
    h.LookWeight = !(weight > 0.f) ? 0.f : (weight > 1.f ? 1.f : weight);
    if (!(h.LookWeight > 0.f) || !can || !h.LookTargetOk)
    {
      h.LookAngleOk = false;
      return;
    }
    memcpy(target, h.LookTarget, sizeof(target));
    // The face's way before the voice, and the character's up (the held root's parent's Y: the rest pose's up)
    float middle[3], facing[3], up[3], y[3] = { 0.f, 1.f, 0.f };
    ComposeLocals(h, plain, frame, world);
    if (!FaceNow(h, world, middle, facing))
      return;
    QRot(frame + 4, y, up);
    Normalize3(up);
    float want[3] = { target[0] - middle[0], target[1] - middle[1], target[2] - middle[2] };
    if (Length3(want) < 0.05f)
      return;
    Normalize3(want);
    float fu = facing[0] * up[0] + facing[1] * up[1] + facing[2] * up[2];
    float wu = want[0] * up[0] + want[1] * up[1] + want[2] * up[2];
    float fh[3] = { facing[0] - up[0] * fu, facing[1] - up[1] * fu, facing[2] - up[2] * fu };
    float wh[3] = { want[0] - up[0] * wu, want[1] - up[1] * wu, want[2] - up[2] * wu };
    if (Length3(fh) < 0.1f)
      return;   // (the face straight up or down: no way to turn about up from)
    float yaw = 0.f;
    if (Length3(wh) > 1e-4f)
    {
      float c[3];
      Cross(fh, wh, c);
      yaw = atan2f(c[0] * up[0] + c[1] * up[1] + c[2] * up[2], fh[0] * wh[0] + fh[1] * wh[1] + fh[2] * wh[2]);
    }
    float pitch = asinf(wu > 1.f ? 1.f : (wu < -1.f ? -1.f : wu)) - asinf(fu > 1.f ? 1.f : (fu < -1.f ? -1.f : fu));
    float off = fabsf(yaw);
    float ahead = off <= LookBehindFrom ? 1.f : (off >= LookBehindTo ? 0.f :
      (LookBehindTo - off) / (LookBehindTo - LookBehindFrom));
    yaw = yaw > MaxLookYaw ? MaxLookYaw : (yaw < -MaxLookYaw ? -MaxLookYaw : yaw);
    pitch = pitch > MaxLookPitch ? MaxLookPitch : (pitch < -MaxLookPitch ? -MaxLookPitch : pitch);
    yaw *= ahead;
    pitch *= ahead;
    if (!h.LookAngleOk)
    {
      h.LookYaw = yaw;
      h.LookPitch = pitch;
      h.LookAngleOk = true;
    }
    else
    {
      float ease = 1.f - expf(-(float)g_ClipRealDt / LookEase);
      h.LookYaw += (yaw - h.LookYaw) * ease;
      h.LookPitch += (pitch - h.LookPitch) * ease;
    }
    // The whole turn: about up by the yaw, then about the turned face's side by the pitch
    float qYaw[4], turned[3], side[3], qPitch[4], whole[4];
    QAxis(up, h.LookYaw, qYaw);
    QRot(qYaw, facing, turned);
    Cross(turned, up, side);
    if (Length3(side) < 1e-4f)
      return;
    Normalize3(side);
    QAxis(side, h.LookPitch, qPitch);
    QMul(qPitch, qYaw, whole);
    QNorm(whole);
    // The chain's shares (the head most), times Amount and the fade (a turn's direction is the same about any place:
    // the face turns by all the shares together)
    int bones[MaxKinChain * 2 + 1];
    float shares[MaxKinChain * 2 + 1];
    int count = 0;
    if (k.SpineCount > 0)
    {
      bones[count] = k.Spine[k.SpineCount - 1];
      shares[count++] = 0.12f;
    }
    for (int n = 0; n < k.NeckCount; ++n)
    {
      bones[count] = k.Neck[n];
      shares[count++] = 0.33f / (float)k.NeckCount;
    }
    bones[count] = k.Head;
    shares[count++] = 0.55f;
    float amount = !(h.LookAmount > 0.f) ? 0.f : (h.LookAmount > 1.f ? 1.f : h.LookAmount);
    float body = amount * h.LookWeight, all = 0.f;
    ComposeLocals(h, locals, frame, world);
    for (int n = 0; n < count; ++n)
    {
      float part[4];
      QPow(whole, shares[n] * body, part);
      all += shares[n] * body;
      TurnLocal(h, bones[n], part, locals, world, frame);
      ComposeLocals(h, locals, frame, world);
    }
    // The face's way now (before the voice, turned by the chain), and where the eyes are to look
    float bodyTurn[4], faceNow[3];
    QPow(whole, all, bodyTurn);
    QRot(bodyTurn, facing, faceNow);
    Normalize3(faceNow);
    auto limited = [&](float* way)
    {
      // way (unit) kept within MaxEyeTurn of the face's way
      float a = (float)acos((std::max)(-1.f, (std::min)(1.f, faceNow[0] * way[0] + faceNow[1] * way[1] +
        faceNow[2] * way[2])));
      if (a > MaxEyeTurn)
      {
        float q[4], r[4], back[3];
        FromTo(faceNow, way, q);
        QPow(q, MaxEyeTurn / a, r);
        QRot(r, faceNow, back);
        memcpy(way, back, 3 * sizeof(float));
      }
    };
    float eyes = h.LookWeight * ahead;
    bool voiceEyes = h.Voice.Sound && h.Voice.On && h.Voice.EyesNow;
    if (voiceEyes)
    {
      // Both eyes by the turn that takes the face's way to the place (the voice's glances about it kept)
      float eyesMiddle[3], gaze[3];
      if (!EyesGaze(h, world, eyesMiddle, gaze))
        return;
      float way[3] = { target[0] - eyesMiddle[0], target[1] - eyesMiddle[1], target[2] - eyesMiddle[2] };
      if (Length3(way) < 1e-4f)
        return;
      Normalize3(way);
      limited(way);
      float turn[4];
      FromTo(faceNow, way, turn);
      QPow(turn, eyes, turn);
      for (int e = 0; e < k.EyeCount; ++e)
        TurnLocal(h, k.Eye[e], turn, locals, world, frame);
      return;
    }
    for (int e = 0; e < k.EyeCount; ++e)
    {
      float g[3] = { world[k.Iris[e]][0] - world[k.Eye[e]][0], world[k.Iris[e]][1] - world[k.Eye[e]][1],
        world[k.Iris[e]][2] - world[k.Eye[e]][2] };
      float to[3] = { target[0] - world[k.Eye[e]][0], target[1] - world[k.Eye[e]][1], target[2] - world[k.Eye[e]][2] };
      if (Length3(g) < 1e-6f || Length3(to) < 1e-4f)
        continue;
      Normalize3(g);
      Normalize3(to);
      limited(to);
      float turn[4];
      FromTo(g, to, turn);
      QPow(turn, eyes, turn);
      TurnLocal(h, k.Eye[e], turn, locals, world, frame);
    }
  }

  // Drift's noise: about -1 to 1, smooth, cells a second; on a loop a whole number of cells a loop (no jump at the wrap)
  float DriftGradient(unsigned seed, long long cell)
  {
    unsigned v = seed * 0x9E3779B1u ^ (unsigned)cell * 0x85EBCA77u ^ (unsigned)(cell >> 32) * 0xC2B2AE3Du;
    v ^= v >> 15;
    v *= 0x2C1B3C6Du;
    v ^= v >> 12;
    v *= 0x297A2D39u;
    v ^= v >> 15;
    return (float)(v & 0xFFFFu) / 32767.5f - 1.f;
  }
  float DriftNoise(unsigned seed, double t, double length, bool loop, double hz)
  {
    double cells = loop ? (std::max)(1.0, floor(length * hz + 0.5)) : 0.0;
    // (each its own place in the noise: a short loop's one cell isn't one rhythm for the whole body)
    double phase = (DriftGradient(seed ^ 0x2545F491u, 0) + 1.0) * 0.5 * (loop ? cells : 1.0);
    double x = (loop ? t / length * cells : t * hz) + phase;
    double cell = floor(x);
    float f = (float)(x - cell);
    long long c0 = (long long)cell, c1 = c0 + 1;
    if (loop)
    {
      long long n = (long long)cells;
      c0 = ((c0 % n) + n) % n;
      c1 = ((c1 % n) + n) % n;
    }
    float fade = f * f * f * (f * (f * 6.f - 15.f) + 10.f);
    return 2.f * (DriftGradient(seed, c0) * f * (1.f - fade) + DriftGradient(seed, c1) * (f - 1.f) * fade);
  }

  // Alive in holds: while the keyframes play (and a play's end settles), the spine bends back a little with each breath
  // and the collarbones rise, the neck and head turned back as much (the face keeps its way); the upper body drifts a
  // little, less where its keys turn it fast. Both repeat with a loop. Not over a clip or the Animation row; no
  // breathing with Idle movement in or while a voice's living face plays (they breathe already: eased out by
  // IdleWeight, VoiceBreathWeight), half the drift with Idle movement in.
  void AddLife(Held const& h, float (*locals)[FloatsPerBone], float const* frame, float (*world)[FloatsPerBone])
  {
    KinRig const& k = h.Kin;
    if (!(h.MotionWeight > 0.f) || h.Clip.On || AnimRowOn(h) || k.SpineCount == 0)
      return;
    auto unit = [](float x) { return !(x > 0.f) ? 0.f : (x > 1.f ? 1.f : x); };
    float idle = h.IdleActive ? unit(h.IdleWeight) : 0.f;
    float breath = unit(g_Breathing) * h.MotionWeight * (1.f - idle) * (1.f - unit(h.VoiceBreathWeight));
    float drift = unit(g_Drift) * h.MotionWeight * (1.f - 0.5f * idle);
    if (!(breath > 0.f) && !(drift > 0.f))
      return;
    double t = LayerTime(h), length = LayersKeysLength(h);
    bool loop = LayersLoop(h);
    float looped = length > 0.0 ? unit(h.LoopLifeWeight) : 0.f;   // (the loop's rhythm, eased as Loop changes)
    auto ease = [](float x) { x = x < 0.f ? 0.f : (x > 1.f ? 1.f : x); return x * x * x * (x * (x * 6.f - 15.f) + 10.f); };
    double loopPeriod = BreathSeconds;
    float loopFit = 0.f;
    if (looped > 0.f)
    {
      double n = floor(length / BreathSeconds + 0.5);
      loopPeriod = length / (n < 1.0 ? 1.0 : n);
      loopFit = ease((float)(loopPeriod - 2.5));
    }
    float fit = 1.f - looped + looped * loopFit;
    float middle[3], facing[3], y[3] = { 0.f, 1.f, 0.f }, up[3], side[3];
    QRot(frame + 4, y, up);
    if (breath > 0.f && fit > 0.f)
      ComposeLocals(h, locals, frame, world);
    if (breath > 0.f && fit > 0.f && FaceNow(h, world, middle, facing))
    {
      Cross(facing, up, side);
      if (Length3(side) > 0.1f)
      {
        Normalize3(side);
        auto breathIn = [&](double period, double at)
        {
          double x = fmod(at, period) / period;
          if (x < 0.0)
            x += 1.0;
          return x < BreathIn ? ease((float)(x / BreathIn)) : 1.f - ease((float)((x - BreathIn) / (1.0 - BreathIn)));
        };
        float shape = (looped < 1.f ? (1.f - looped) * (breathIn(BreathSeconds, t + h.LifeWrapped) - 0.5f) : 0.f) +
          (looped > 0.f && loopFit > 0.f ? looped * loopFit * (breathIn(loopPeriod, t) - 0.5f) : 0.f);
        float amount = breath * shape;   // (the pose as keyed: half a breath in)
        float chest = amount * BreathChestDegrees * KinPi / 180.f, q[4];
        float shares = 0.f;
        for (int n = 1; n < k.SpineCount; ++n)
          shares += (float)n;
        for (int n = 1; n < k.SpineCount; ++n)
        {
          QAxis(side, chest * (float)n / shares, q);
          TurnLocal(h, k.Spine[n], q, locals, world, frame);
        }
        if (shares > 0.f && k.Head >= 0)
        {
          for (int n = 0; n < k.NeckCount; ++n)
          {
            QAxis(side, -chest * 0.4f / (float)k.NeckCount, q);
            TurnLocal(h, k.Neck[n], q, locals, world, frame);
          }
          QAxis(side, -chest * (k.NeckCount > 0 ? 0.6f : 1.f), q);
          TurnLocal(h, k.Head, q, locals, world, frame);
        }
        for (int l = Limb_LeftArm; l <= Limb_RightArm; ++l)
        {
          KinLimb const& limb = k.Limbs[l];
          if (limb.Collar < 0 || limb.Upper < 0)
            continue;
          float d[3] = { world[limb.Upper][0] - world[limb.Collar][0], world[limb.Upper][1] - world[limb.Collar][1],
            world[limb.Upper][2] - world[limb.Collar][2] }, axis[3];
          Cross(d, up, axis);
          if (Length3(axis) < 1e-4f)
            continue;
          Normalize3(axis);
          QAxis(axis, amount * BreathShoulderDegrees * KinPi / 180.f, q);
          TurnLocal(h, limb.Collar, q, locals, world, frame);
        }
      }
    }
    if (!(drift > 0.f))
      return;
    // The most each part drifts at Drift 1, in degrees
    static const float Most[] = { 0.f, 0.6f, 0.6f, 1.f, 0.6f, 1.f, 0.8f, 1.4f, 1.2f };
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n];
      float most = Most[PartOf(h, i)];
      if (!(most > 0.f))
        continue;
      float still = 1.f;
      if (pose_keys::Channel const* c = pose_keys::Find(h.KeysTailOn ? h.TailKeys : h.Keys, i))
      {
        // (over the next moment, the one before at a loop's end: the wrap isn't counted; a Hold holds, its step at
        // the next key isn't counted either)
        float a[4], b[4], m[3];
        double t0 = t, t1 = t + DriftSpeedSeconds;
        if (loop && t1 > length)
        {
          t0 = t - DriftSpeedSeconds;
          t1 = t;
        }
        int s = SegmentAt(*c, t0);
        bool holds = s >= 0 && s < (int)c->Keys.size() && c->Keys[(size_t)s].Ease == pose_keys::Ease_Hold;
        if (!holds && pose_keys::Sample(*c, t0, a, m, loop ? length : 0.0) &&
            pose_keys::Sample(*c, t1, b, m, loop ? length : 0.0))
        {
          float inverse[4], d[4];
          QConj(a, inverse);
          QMul(b, inverse, d);
          float sine = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
          float speed = 2.f * atan2f(sine, fabsf(d[3])) / (float)DriftSpeedSeconds;
          still = speed >= DriftStillSpeed ? 0.f : 1.f - speed / DriftStillSpeed;
        }
      }
      float amount = drift * still * most * KinPi / 180.f;
      if (!(amount > 0.f))
        continue;
      float v[3];
      for (int axis = 0; axis < 3; ++axis)
      {
        unsigned seed = (unsigned)i * 3u + (unsigned)axis;
        auto noise = [&](bool looping)
        {
          double at = looping ? t : t + h.LifeWrapped;
          return (DriftNoise(seed, at, length, looping, DriftHz) + 0.5f * DriftNoise(seed ^ 0x5bd1e995u, at, length,
            looping, DriftHz2)) / 1.5f;
        };
        float n = looped < 1.f ? (1.f - looped) * noise(false) : 0.f;
        if (looped > 0.f)
          n += looped * noise(true);
        v[axis] = amount * n;
      }
      float q[4], out[4];
      QExp(v, q);
      QMul(q, locals[i] + 4, out);
      QNorm(out);
      memcpy(locals[i] + 4, out, sizeof(out));
    }
  }

  // Follow-through: while the keyframes play, the arms (upper arm, forearm, hand) and the head lag behind where the
  // keys put them and settle, each on a spring about where its parent carries it (in the character's frame, so the game
  // moving the character doesn't swing them); stepped by the keyframes' own time (slow keys: slow springs); each joint
  // at most a little off. The head is left to a voice that moves it. Amount (g_FollowThrough): softer and further.
  void FollowThrough(Held& h, float (*locals)[FloatsPerBone], float (*world)[FloatsPerBone])
  {
    KinRig const& k = h.Kin;
    if (!(g_FollowThrough > 0.f) || !(h.MotionWeight > 0.f) || k.SprungCount <= 0)
    {
      for (int n = 0; n < k.SprungCount; ++n)
        h.SpringOk[k.Sprung[n]] = false;
      return;
    }
    float f = g_FollowThrough > 1.f ? 1.f : g_FollowThrough;
    float omega = 2.f * KinPi * (3.5f - 1.5f * f);     // 3.5 Hz at a little, 2 Hz at 1
    float zeta = 0.65f - 0.3f * f;                     // damped well at a little, an overshoot at 1
    float stiff = omega * omega, damp = 2.f * zeta * omega;
    float cap = (8.f + 12.f * f) * KinPi / 180.f;      // the most a joint lags its parent's carrying
    bool stopped = h.KeysTailOn && h.KeysTailFrozen;   // (each joint keeps its lag as it was while the layers fade)
    double dt = h.KeysDt < 0.0 ? 0.0 : (h.KeysDt > 0.1 ? 0.1 : h.KeysDt);
    int steps = dt > 0.0 ? (int)ceil(dt / SpringStep) : 0;
    float sub = steps > 0 ? (float)(dt / steps) : 0.f;
    bool voiceHead = h.Voice.Sound && h.Voice.On && (h.Voice.LifeHeadNow || h.Voice.FeelNow);
    float identity[FloatsPerBone] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f };
    ComposeLocals(h, locals, identity, world);
    for (int n = 0; n < k.SprungCount; ++n)
    {
      int b = k.Sprung[n], p = h.Parents[b];
      if (b == k.Head && voiceHead)
      {
        h.SpringOk[b] = false;
        continue;
      }
      float want[4];
      memcpy(want, world[b] + 4, sizeof(want));
      QNorm(want);
      float* s = h.SpringTurn[b];
      float* v = h.SpringSpin[b];
      if (!h.SpringOk[b])
      {
        memcpy(s, want, sizeof(want));
        memcpy(h.SpringWant[b], want, sizeof(want));
        v[0] = v[1] = v[2] = 0.f;
        h.SpringOk[b] = true;
        continue;
      }
      if (stopped)
      {
        float inverse[4], lag[4], next[4];
        QConj(h.SpringWant[b], inverse);
        QMul(s, inverse, lag);
        QMul(lag, want, next);
        QNorm(next);
        memcpy(s, next, sizeof(next));
        v[0] = v[1] = v[2] = 0.f;
      }
      memcpy(h.SpringWant[b], want, sizeof(want));
      for (int i = 0; i < steps && !stopped; ++i)
      {
        float inverse[4], d[4], e[3];
        QConj(s, inverse);
        QMul(want, inverse, d);
        QLog(d, e);
        for (int c = 0; c < 3; ++c)
          v[c] += (stiff * e[c] - damp * v[c]) * sub;
        float spin[3] = { v[0] * sub, v[1] * sub, v[2] * sub }, r[4], next[4];
        QExp(spin, r);
        QMul(r, s, next);
        QNorm(next);
        memcpy(s, next, sizeof(next));
      }
      // At most cap off where its parent carries it (the speed kept with it: no swing back from past the cap)
      float inverse[4], off[4];
      QConj(want, inverse);
      QMul(s, inverse, off);
      float angle = TurnAngle(off);
      if (angle > cap)
      {
        float back[4];
        QSlerp(want, s, cap / angle, back);
        memcpy(s, back, sizeof(back));
        float shrink = cap / angle;
        for (int c = 0; c < 3; ++c)
          v[c] *= shrink;
      }
      float shown[4], parent[4], parentInverse[4], local[4];
      QSlerp(want, s, h.MotionWeight, shown);
      memcpy(parent, (b == h.Root || p < 0 || !h.InHeld[p] ? identity : world[p]) + 4, sizeof(parent));
      QNorm(parent);
      QConj(parent, parentInverse);
      QMul(parentInverse, shown, local);
      QNorm(local);
      memcpy(locals[b] + 4, local, sizeof(local));
      ComposeLocals(h, locals, identity, world);
    }
  }

  // This frame's locals to hand: the pose as edited (with loose timing, a keyed bone of the upper body from its
  // keyframes a moment before), the idle movement and the voice over it (AddIdle, AddVoice, as before), then the feet
  // kept between keys, the look and the follow-through, and last the roll and twist bones; into buffer (the override's
  // order) and h.Handed, and h.World's held bones from them when worldOk (h.World's other bones are this frame's
  // game's).
  void MakeHandedPose(Held& h, float* buffer, bool worldOk)
  {
    static float locals[MaxBones][FloatsPerBone], plain[MaxBones][FloatsPerBone], before[MaxBones][FloatsPerBone];
    static float turns[MaxBones][4], world[MaxBones][FloatsPerBone];
    float weightBefore = h.MotionWeight;
    UpdateMotionWeight(h);
    // A hand that stays put: its arm's weight eased (real time; set at once as the layers start; kept while stopped
    // layers fade)
    float armStep = (float)g_ClipRealDt / MotionFadeSeconds;
    bool stopped = h.KeysTailOn && h.KeysTailFrozen;
    for (int l = Limb_LeftArm; l <= Limb_RightArm && !stopped; ++l)
    {
      bool still = LayersAsked() && h.MotionWeight > 0.f && h.Keys.On && h.Kin.Found && !h.Clip.On && !AnimRowOn(h) &&
        ArmStill(h, l);
      float want = still ? 1.f : 0.f, w = h.ArmStillWeight[l];
      w = !(weightBefore > 0.f) ? want : (w < want ? (std::min)(want, w + armStep) : (std::max)(want, w - armStep));
      h.ArmStillWeight[l] = !(w > 0.f) ? 0.f : (w > 1.f ? 1.f : w);
    }
    // A voice whose living face breathes (it plays, within its trim and its sound): the keyframes' breathing eased out
    // the same way
    VoicePlay const& v = h.Voice;
    bool voiceBreathes = v.Sound && v.On && v.Life && v.LifeRig.Ok && v.Moving && v.Time >= v.From &&
      v.Time < (v.To >= 0.0 ? v.To : v.Sound->Seconds);
    float breathWant = voiceBreathes ? 1.f : 0.f, bw = h.VoiceBreathWeight;
    bw = !(weightBefore > 0.f) ? breathWant : (bw < breathWant ? (std::min)(breathWant, bw + armStep) :
      (std::max)(breathWant, bw - armStep));
    h.VoiceBreathWeight = !(bw > 0.f) ? 0.f : (bw > 1.f ? 1.f : bw);
    // Loose timing's share: with the weight (falling in step with it), but growing no faster than the keyframes' time
    // over the longest delay, so as a play starts a part waits for its delay instead of running back (any Speed)
    float fade = h.MotionRising ? 1.f : (weightBefore > 0.f ? h.MotionWeight / weightBefore : 0.f);
    pose_keys::Anim const& source = h.KeysTailOn ? h.TailKeys : h.Keys;
    int steps = 0;
    for (size_t c = 0; c < source.Channels.size(); ++c)
    {
      int b = source.Channels[c].Bone;
      if (b >= 0 && b < h.Bones && !h.Face[b])
        steps = (std::max)(steps, (int)h.Kin.Steps[b]);
    }
    double longest = (double)g_LooseTiming * (LooseSecondsPerStep * steps + (g_SidesApart ? RightLateSeconds : 0.f));
    float share = !(weightBefore > 0.f) ? 0.f : h.LooseShare;
    if (!(weightBefore > 0.f))
      for (int b = 0; b < MaxBones; ++b)
      {
        h.CarrySeg[b] = CarrySegUnknown;
        h.CarryNow[b] = 0.f;
        h.LooseDelay[b] = 0.0;
        h.LooseMost[b] = -1.0;
      }
    if (h.CarryRevision != source.Revision)
    {
      // (a key added or removed moves the keys' numbers: each bone's found again, its carry kept)
      h.CarryRevision = source.Revision;
      for (int b = 0; b < MaxBones; ++b)
        h.CarrySeg[b] = CarrySegUnknown;
    }
    share = longest > 0.0 ? (std::min)(h.MotionWeight, share * fade + (float)(h.KeysDt / longest)) : h.MotionWeight;
    h.LooseShare = !(share > 0.f) ? 0.f : share;
    // Each arm's share (none while its hand stays put) grows no faster either: a hand letting go doesn't run back
    for (int l = Limb_LeftArm; l <= Limb_RightArm; ++l)
    {
      float want = h.LooseShare * (1.f - h.ArmStillWeight[l]), s = !(weightBefore > 0.f) ? 0.f : h.ArmLooseShare[l];
      s = !(want > s) || !(longest > 0.0) ? want : (std::min)(want, s + (float)(h.KeysDt / longest));
      h.ArmLooseShare[l] = !(s > 0.f) ? 0.f : s;
    }
    // The layers' loop rhythm eased as Loop changes (set at once as the layers start; as they fade, at least in step
    // with their weight: they end on the keys as they are)
    float loopWant = LayersLoop(h) ? 1.f : 0.f, lw = h.LoopLifeWeight;
    if (!(weightBefore > 0.f))
      lw = loopWant;
    else
    {
      float eased = lw < loopWant ? (std::min)(loopWant, lw + armStep) : (std::max)(loopWant, lw - armStep);
      float withWeight = h.MotionRising ? eased : loopWant + (lw - loopWant) * fade;
      lw = fabsf(withWeight - loopWant) < fabsf(eased - loopWant) ? withWeight : eased;
    }
    h.LoopLifeWeight = !(lw > 0.f) ? 0.f : (lw > 1.f ? 1.f : lw);
    if (!(weightBefore > 0.f) || !(h.LoopLifeWeight < 1.f))
      h.LifeWrapped = 0.0;
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n];
      if (!LooseLocal(h, i, locals[i], turns[i], fade))
      {
        EditedLocal(h, i, locals[i]);
        memcpy(turns[i], h.Turn[i], sizeof(turns[i]));
      }
      AddIdle(h, i, locals[i]);
      memcpy(plain[i], locals[i], sizeof(plain[i]));   // (before the voice: the look measures from it)
      AddVoice(h, i, locals[i]);
    }
    if (h.Kin.Found)
    {
      for (int n = 0; n < h.Count; ++n)
      {
        int i = (int)h.List[n];
        memcpy(before[i], locals[i], sizeof(before[i]));
      }
      // The frame the held root hangs from: this frame's game's (the world), else none (the character's own frame)
      float frame[FloatsPerBone] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f };
      bool frameOk = false;
      int p = h.Root >= 0 && h.Root < h.Bones ? h.Parents[h.Root] : -1;
      if (worldOk && p >= 0)
      {
        float const* f = h.World[p];
        float length = sqrtf(f[4] * f[4] + f[5] * f[5] + f[6] * f[6] + f[7] * f[7]);
        if (length > 0.5f && length < 1.5f && std::isfinite(f[0] + f[1] + f[2]))
        {
          memcpy(frame, f, sizeof(frame));
          QNorm(frame + 4);
          frameOk = true;
        }
      }
      AddLife(h, locals, frame, world);
      FootLock(h, locals, frame, world);
      LookAt(h, locals, plain, frame, world, frameOk);
      FollowThrough(h, locals, world);
      HandLock(h, locals, frame, world);
      if (g_HelpersFollow)
        HelpersFollow(h, locals, before, turns);
    }
    for (int n = 0; n < h.Count; ++n)
    {
      int i = (int)h.List[n], p = h.Parents[i];
      memcpy(buffer + n * FloatsPerBone, locals[i], FloatsPerBone * sizeof(float));
      memcpy(h.Handed[i], locals[i], FloatsPerBone * sizeof(float));
      if (worldOk && p >= 0)
        Compose(h.World[p], locals[i], h.World[i]);
    }
  }

  // ---- On the picture (DrawOverlay, the menu's thread) ----

  const int TrailSteps = 64;                  // the motion trail's points over the keyframes' length
  const int TrailDots = 120;                  // its keyframe dots at most

  // The held root's parent's world pose (h.World: this frame's game's); false if it isn't one
  bool HeldFrame(Held const& h, float* frame)
  {
    int p = h.Root >= 0 && h.Root < h.Bones ? h.Parents[h.Root] : -1;
    if (p < 0)
      return false;
    float const* f = h.World[p];
    float length = sqrtf(f[4] * f[4] + f[5] * f[5] + f[6] * f[6] + f[7] * f[7]);
    if (!(length > 0.5f && length < 1.5f) || !std::isfinite(f[0] + f[1] + f[2]))
      return false;
    memcpy(frame, f, FloatsPerBone * sizeof(float));
    QNorm(frame + 4);
    return true;
  }

  // ---- The picked bone's path over the keyframes, its dots dragged (2026-11-16, the user: "make it so that you are
  // able to move the dotted orange nodes of the movement"): DrawOverlay takes a dot like the bone's own, with the
  // playhead put at the dot's time first; let go after a drag, the change is keyframed there (KeyTrailDrag) ----

  struct TrailDot
  {
    double Time;
    float Place[3];
    ImVec2 At;                  // on the picture
    bool Shown;
  };
  struct KinTrail
  {
    bool Ok = false;            // shown: the bone is moved by keyframes (its own, or a bone's above it)
    int Bone = -1;
    float Frame[FloatsPerBone]; // the held root's parent's (HeldFrame)
    double Length = 0.0;        // the line's span
    pose_keys::Anim Laid;       // the channels of the bones whose changes will be keyframed at the playhead, with the
    bool LaidOk = false;        // keys they'll get laid in as they'll be made (MakeTrail's willKey); for the path and the
                                // ghost poses; not made (LaidOk false) when nothing will be keyframed
    std::vector<TrailDot> Dots; // one a keyframe time, thinned evenly to TrailDots
  };

  pose_keys::Anim const* LaidOf(KinTrail const& t)
  {
    return t.LaidOk ? &t.Laid : nullptr;
  }

  // Whether a bone's edit isn't as in a snapshot of the pose
  bool BoneDiffersFrom(Held const& h, Snapshot const& s, int bone)
  {
    if (s.Turns.size() != (size_t)h.Bones * 4 || s.Moves.size() != (size_t)h.Bones * 3)
      return true;
    for (int k = 0; k < 4; ++k)
      if (fabsf(h.Turn[bone][k] - s.Turns[(size_t)bone * 4 + k]) > 1e-6f)
        return true;
    for (int k = 0; k < 3; ++k)
      if (fabsf(h.Move[bone][k] - s.Moves[(size_t)bone * 3 + k]) > 1e-6f)
        return true;
    return false;
  }

  // A path dot pressed at a looping keyframes' end (0 s or their Length): the other end's time (-1: none). There the
  // drag is keyframed too for each bone that was the same at both ends, so the loop stays seamless (the two ends' dots
  // are one place on the path then).
  double LoopOtherEnd(Held const& h, double time)
  {
    if (!h.Keys.Loop || !(h.Keys.Length > pose_keys::TimeEpsilon))
      return -1.0;
    if (fabs(time) <= pose_keys::TimeEpsilon)
      return h.Keys.Length;
    if (fabs(time - h.Keys.Length) <= pose_keys::TimeEpsilon)
      return 0.0;
    return -1.0;
  }

  // Whether a bone's keyed edit is the same at two times (h.Keys as they are; a bone without keys always)
  bool SameEditAt(Held const& h, int bone, double a, double b)
  {
    float ta[4], ma[3], tb[4], mb[3];
    EditAt(h, bone, a, ta, ma);
    EditAt(h, bone, b, tb, mb);
    float dot = ta[0] * tb[0] + ta[1] * tb[1] + ta[2] * tb[2] + ta[3] * tb[3];
    if (fabsf(dot) < 1.f - 1e-6f)
      return false;
    for (int k = 0; k < 3; ++k)
      if (fabsf(ma[k] - mb[k]) > 1e-5f)
        return false;
    return true;
  }

  // The picked bone's path (bone: -1 none) as keyed (no layers), and where its dots are on the picture; none with a
  // clip on (the pose under the keys moves with it). willKey: the changes not keyframed yet will be keyframed at the
  // playhead (auto key, or a dragged path's dot let go): laid in as they'll be made (KeyBone; mirror >= 0: also at that
  // loop end, KeyTrailDrag), so the path, its dragged dot and the ghost poses follow a drag (only: just the bones
  // changed since this snapshot; null: all of them). The dots' times are the keyframes' own (and the playhead's when a
  // bone of the path is laid in): the hollow holds laid in don't add dots until they're made, so the dots don't change
  // under a drag. keepPlayhead: a dot at the playhead's time even where the dots are thinned (the one dragged).
  void MakeTrail(Held const& h, View const& view, int bone, bool willKey, Snapshot const* only, double mirror,
    bool keepPlayhead, KinTrail& out)
  {
    out.Ok = false;
    out.Bone = bone;
    out.Dots.clear();
    out.LaidOk = false;
    if (!h.WorldOk || !h.Keys.On || h.Keys.Channels.empty() || h.Clip.On || AnimRowOn(h) || !HeldFrame(h, out.Frame))
      return;
    std::vector<int> mirroredBones;   // the bones laid in at the loop's other end too
    if (willKey && (g_ShowTrail || g_ShowGhosts))
    {
      int laid[MaxBones];
      bool mirrored[MaxBones];
      int count = 0;
      for (int n = 0; n < h.Count && count < MaxBones; ++n)
      {
        int b = (int)h.List[n];
        if (KeyRefDiffers(h, b) && (!only || BoneDiffersFrom(h, *only, b)))
        {
          mirrored[count] = mirror >= 0.0 && SameEditAt(h, b, h.Keys.Time, mirror);
          laid[count++] = b;
        }
      }
      if (count > 0)
      {
        out.Laid.Channels.clear();
        out.Laid.On = true;
        out.Laid.Loop = h.Keys.Loop;
        out.Laid.Length = h.Keys.Length;
        out.Laid.Time = h.Keys.Time;
        for (int k = 0; k < count; ++k)
        {
          pose_keys::Channel const* c = pose_keys::Find(h.Keys, laid[k]);
          if (c)
            out.Laid.Channels.push_back(*c);
        }
        std::sort(out.Laid.Channels.begin(), out.Laid.Channels.end(),
          [](pose_keys::Channel const& a, pose_keys::Channel const& b) { return a.Bone < b.Bone; });
        for (int k = 0; k < count; ++k)
        {
          KeyBoneIn(h, h.Keys, out.Laid, laid[k]);
          if (mirrored[k] && pose_keys::SetKey(out.Laid, laid[k], mirror, h.Turn[laid[k]], h.Move[laid[k]], -1) >= 0)
            mirroredBones.push_back(laid[k]);
        }
        out.LaidOk = true;
      }
    }
    if (!g_ShowTrail || bone < 0 || bone >= h.Bones || !h.InHeld[bone])
      return;
    int chain[64];
    int count = 0;
    for (int i = bone; i >= 0 && i < h.Bones && h.InHeld[i] && count < 64; i = h.Parents[i])
    {
      chain[count++] = i;
      if (i == h.Root)
        break;
    }
    std::vector<double> times;
    bool chainLaid = false, chainMirrored = false;
    for (int n = 0; n < count; ++n)
    {
      pose_keys::Channel const* c = pose_keys::Find(h.Keys, chain[n]);
      if (c)
        for (pose_keys::Key const& key : c->Keys)
          times.push_back(key.Time);
      if (out.LaidOk && pose_keys::Find(out.Laid, chain[n]))
        chainLaid = true;
      if (std::find(mirroredBones.begin(), mirroredBones.end(), chain[n]) != mirroredBones.end())
        chainMirrored = true;
    }
    if (chainLaid)
      times.push_back(h.Keys.Time);
    if (chainMirrored)
      times.push_back(mirror);   // (the second review: only when a bone of the path will be keyframed there)
    if (times.empty())
      return;   // nothing above it has keyframes: it doesn't move
    std::sort(times.begin(), times.end());
    out.Length = h.Keys.Length > 0.0 && std::isfinite(h.Keys.Length) ? h.Keys.Length : times.back();
    // (thinned evenly: ImGui 1.61's draw list takes 64k vertices, and a file can have thousands of keys)
    times.erase(std::unique(times.begin(), times.end(), [](double a, double b)
      { return b - a <= pose_keys::TimeEpsilon; }), times.end());
    size_t stride = times.size() > (size_t)TrailDots ? (times.size() + TrailDots - 1) / TrailDots : 1;
    bool playheadDot = false;
    auto addDot = [&](double t)
    {
      TrailDot d;
      d.Time = t;
      float place[FloatsPerBone], x = 0.f, y = 0.f;
      PlaceAtIn(h, LaidOf(out), bone, t, out.Frame, place);
      memcpy(d.Place, place, sizeof(d.Place));
      d.Shown = ToScreen(view, place, x, y);
      d.At = ImVec2(x, y);
      out.Dots.push_back(d);
      if (fabs(t - h.Keys.Time) <= pose_keys::TimeEpsilon)
        playheadDot = true;
    };
    for (size_t n = 0; n < times.size(); n += stride)
      addDot(times[n]);
    if (keepPlayhead && !playheadDot)
      for (double t : times)
        if (fabs(t - h.Keys.Time) <= pose_keys::TimeEpsilon)
        {
          addDot(t);
          break;
        }
    out.Ok = true;
  }

  // The pinned hands' and feet's squares
  void DrawKinPins(Held const& h, View const& view, ImDrawList* draw, float fontSize)
  {
    float frame[FloatsPerBone];
    if (!h.WorldOk || !HeldFrame(h, frame))
      return;
    static float w[MaxBones][FloatsPerBone];
    bool composed = false;
    for (int l = 0; l < LimbCount; ++l)
    {
      KinLimb const& limb = h.Kin.Limbs[l];
      if (!h.Pins[l].On || limb.End < 0)
        continue;
      if (!composed)
      {
        ComposeHeld(h, w);
        composed = true;
      }
      // Where it holds; or, moved by something else since its last hold (Undo, a reset, the keyframes), where its
      // end is now: the next edit takes it from there (StartHold)
      float now[3], t[3], place[3];
      PinLocal(h, l, w, now);
      float const* at = Distance3(now, h.Pins[l].Seen) > PinMovedBy ? now : h.Pins[l].Place;
      QRot(frame + 4, at, t);
      for (int k = 0; k < 3; ++k)
        place[k] = frame[k] + t[k];
      float x, y;
      if (!ToScreen(view, place, x, y))
        continue;
      float half = fontSize * 0.42f;
      draw->AddRect(ImVec2(x - half - 1.f, y - half - 1.f), ImVec2(x + half + 1.f, y + half + 1.f), IM_COL32(0, 0, 0, 160),
        0.f, 0, 4.f);
      draw->AddRect(ImVec2(x - half, y - half), ImVec2(x + half, y + half), IM_COL32(255, 90, 210, 235), 0.f, 0, 2.f);
    }
  }

  // The ghost poses (g_ShowGhosts, as keyed, with what will be keyframed laid in) and the picked bone's path
  // (MakeTrail's; hot: its dot under the cursor or being dragged, -1 none: drawn bigger, ringed)
  void DrawKinTrail(Held const& h, View const& view, ImDrawList* draw, float fontSize, KinTrail const& trail, int hot)
  {
    float frame[FloatsPerBone];
    if (!h.WorldOk || !HeldFrame(h, frame))
      return;
    bool keysUsable = h.Keys.On && !h.Keys.Channels.empty() && !h.Clip.On && !AnimRowOn(h);   // (2c.1: nor the row)
    if (!keysUsable)
      return;
    if (g_ShowGhosts)
    {
      static float ghost[MaxBones][FloatsPerBone];
      double times[2] = { 0.0, 0.0 };
      bool have[2] = { pose_keys::KeyTimeBefore(h.Keys, h.Keys.Time, times[0]),
        pose_keys::KeyTimeAfter(h.Keys, h.Keys.Time, times[1]) };
      const ImU32 colours[2] = { IM_COL32(110, 160, 255, 150), IM_COL32(110, 255, 160, 150) };
      for (int side = 0; side < 2; ++side)
      {
        if (!have[side])
          continue;
        PoseAtIn(h, LaidOf(trail), times[side], frame, ghost);
        for (int n = 0; n < h.Count; ++n)
        {
          int i = (int)h.List[n], p = h.Parents[i];
          if (p < 0 || !h.InHeld[p] || h.Face[i] || h.Finger[i] || h.Helper[i])
            continue;
          float ax, ay, bx, by;
          if (ToScreen(view, ghost[p], ax, ay) && ToScreen(view, ghost[i], bx, by))
            draw->AddLine(ImVec2(ax, ay), ImVec2(bx, by), colours[side], 1.5f);
        }
      }
    }
    if (!trail.Ok || trail.Bone < 0 || trail.Bone >= h.Bones)
      return;
    ImVec2 before(0.f, 0.f);
    bool beforeOk = false;
    for (int s = 0; s <= TrailSteps; ++s)
    {
      float place[FloatsPerBone], x = 0.f, y = 0.f;
      PlaceAtIn(h, LaidOf(trail), trail.Bone, trail.Length * s / TrailSteps, trail.Frame, place);
      bool ok = ToScreen(view, place, x, y);
      if (ok && beforeOk)
      {
        draw->AddLine(before, ImVec2(x, y), IM_COL32(0, 0, 0, 120), 3.5f);
        draw->AddLine(before, ImVec2(x, y), IM_COL32(255, 170, 60, 200), 2.f);
      }
      before = ImVec2(x, y);
      beforeOk = ok;
    }
    for (size_t n = 0; n < trail.Dots.size(); ++n)
    {
      TrailDot const& d = trail.Dots[n];
      if (!d.Shown)
        continue;
      bool isHot = (int)n == hot;
      float size = fontSize * (isHot ? 0.24f : 0.16f);
      draw->AddCircleFilled(d.At, size + 1.f, IM_COL32(0, 0, 0, 160), 12);
      draw->AddCircleFilled(d.At, size, IM_COL32(255, 170, 60, 240), 12);
      if (isHot)
        draw->AddCircle(d.At, size + fontSize * 0.14f, IM_COL32(255, 255, 255, 220), 16, 2.f);
    }
  }

  // Why a dot of bone's path can't be taken now (null: it can): the playhead can't go to its time (the camera track
  // holds the keyframes' time, their Track clock; past their Length: SetPlayhead would stop short), or (Auto key off)
  // going there would drop a change not keyframed yet of a bone with keyframes (KeepKeys puts such a bone back to its
  // keys when the time moves, as the timeline's own click does; here a click meant for a ring nearby would do it). At
  // the playhead's own time (Auto key off): not while a bone of the path with keyframes (the bone or one above it) has
  // such a change: the dot is where its keys put the bone, the bone isn't (the second review, 2026-11-16: a drag from
  // the dot then keyframed the bones it bent but left that change, so the bone went elsewhere once the time moved).
  char const* TrailRefusal(Held const& h, int bone, double time)
  {
    bool autoKeys = g_AutoKey && KeysCurrent(h);   // (SetPlayhead's CommitAutoKey / KeyTrailDrag keyframe them all)
    if (fabs(time - h.Keys.Time) <= pose_keys::TimeEpsilon)
    {
      if (!autoKeys)
        for (int i = bone, n = 0; i >= 0 && i < h.Bones && h.InHeld[i] && n < 64; i = h.Parents[i], ++n)
        {
          if (KeyRefDiffers(h, i) && pose_keys::Find(h.Keys, i) != nullptr)
            return "a bone of this path has a change not keyframed yet: Keyframe it or Undo it first";
          if (i == h.Root)
            break;
        }
      return nullptr;
    }
    if (TrackHoldsTime(h) && h.Keys.Playing)
      return "the camera track holds the time";
    if (!std::isfinite(time) || time < 0.0 || !(h.Keys.Length > 0.0) || time > h.Keys.Length)
      return "past the keyframes' Length";
    if (!autoKeys)
      for (int n = 0; n < h.Count; ++n)
      {
        int b = (int)h.List[n];
        if (KeyRefDiffers(h, b) && pose_keys::Find(h.Keys, b) != nullptr)
          return "a change isn't keyframed yet: Keyframe it or Undo it first";
      }
    return nullptr;
  }

  // A path's dot let go after a drag: what the drag changed keyframed at the playhead (the dot's time) at once, as
  // auto key would; with Auto key off too, then only the bones the drag changed (pressed: the pose when it was
  // pressed). The path is the keyframes': a dot that didn't keep its new place would take the drag back. mirror >= 0
  // (LoopOtherEnd): each of those bones that was the same at both of a loop's ends keyframed there the same. One Undo
  // step with the drag: auto key's merge (PushKeyUndo), and with Auto key off into the drag's own step too while it's
  // the last one (only the drag's bones are keyframed then: none of an older change goes with them).
  void KeyTrailDrag(Held& h, Snapshot const& pressed, double mirror)
  {
    if (!h.Keys.On || PlayingKeys(h) || !KeysCurrent(h))
      return;
    int bones[MaxBones];
    bool mirrored[MaxBones];
    int count = 0;
    for (int n = 0; n < h.Count && count < MaxBones; ++n)
    {
      int b = (int)h.List[n];
      if (KeyRefDiffers(h, b) && (g_AutoKey || BoneDiffersFrom(h, pressed, b)))
      {
        mirrored[count] = mirror >= 0.0 && SameEditAt(h, b, h.Keys.Time, mirror);
        bones[count++] = b;
      }
    }
    if (count == 0)
      return;
    if (!g_AutoKey && !h.History.empty())
    {
      HistoryStep const& last = h.History.back();
      if (last.Pose.Turns == pressed.Turns && last.Pose.Moves == pressed.Moves && last.Length == h.Keys.Length &&
          SameKeys(last.Keys, h.Keys.Channels))
        h.HistoryHasKeys = true;
    }
    KeyBones(h, bones, count, g_AutoKey, true);
    int mirrors = 0;
    for (int k = 0; k < count; ++k)
      if (mirrored[k] && pose_keys::SetKey(h.Keys, bones[k], mirror, h.Turn[bones[k]], h.Move[bones[k]], -1) >= 0)
        ++mirrors;
    if (mirrors > 0)
    {
      KeysMatchPose(h);
      size_t used = strlen(g_KeyNote);
      _snprintf_s(g_KeyNote + used, sizeof(g_KeyNote) - used, _TRUNCATE, "; at %.2f s too (the loop's other end: %d %s)",
        mirror, mirrors, mirrors == 1 ? "bone" : "bones");
    }
  }
