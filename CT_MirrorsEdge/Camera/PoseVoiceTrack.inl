// The Timeline's Voices rows (their state: PoseVoiceRow.inl). Included at the end of
// PoseEditor.cpp after PoseAnimTrack.inl, outside its namespace: the rows' work in that namespace (opened again here),
// then pose_editor's calls for the Timeline window.
//
// Each frame before KeepVoice (under g_Mutex) the section under the track's time is swapped into Held::Voice

namespace
{
  // A voice section's read waiting its turn (one read at a time, g_VoiceLoad)
  struct VoiceRead
  {
    int HeldId = 0;
    unsigned Id = 0;
  };
  std::vector<VoiceRead> g_VoiceReads;

  const double VoiceUnreadLength = pose_editor::VoiceUnreadLength;   // a section not read yet is shown this long (s)

  unsigned NewVoiceId(VoiceRow& r)
  {
    for (;;)
    {
      unsigned id = r.NextId++;
      bool used = id == 0;
      for (size_t k = 0; k < r.Sections.size() && !used; ++k)
        used = r.Sections[k].Spec.Id == id;
      if (!used)
        return id;
    }
  }

  int VoiceIndex(VoiceRow const& r, unsigned id)
  {
    for (size_t k = 0; k < r.Sections.size(); ++k)
      if (r.Sections[k].Spec.Id == id)
        return (int)k;
    return -1;
  }

  // A section's voice wherever it is now
  VoicePlay& PlayOf(Held& h, size_t k)
  {
    return (int)k == h.Voices.Live ? h.Voice : h.Voices.Sections[k].Play;
  }
  VoicePlay const& PlayOf(Held const& h, size_t k)
  {
    return (int)k == h.Voices.Live ? h.Voice : h.Voices.Sections[k].Play;
  }

  VoicePlay const& TabVoice(Held const& h)
  {
    return h.Voices.Live >= 0 ? h.Voices.Base : h.Voice;
  }

  VoiceRun const* LiveSection(Held const& h)
  {
    int k = h.Voices.Live;
    return k >= 0 && k < (int)h.Voices.Sections.size() ? &h.Voices.Sections[(size_t)k] : nullptr;
  }

  // The settings a voice has, as a spec has them
  void SettingsOf(VoicePlay const& v, pose_editor::VoiceSpec& s)
  {
    s.Heard = v.Heard;
    s.Volume = v.Volume;
    s.Jaw = v.Jaw;
    s.Lips = v.Lips;
    s.Closure = v.Closure;
    s.Smoothing = v.Smoothing;
    s.Lead = v.Lead;
    s.Life = v.Life;
    s.Blinks = v.Blinks;
    s.Brows = v.Brows;
    s.Head = v.Head;
    s.Eyes = v.Eyes;
    s.LookAway = v.LookAway;
    s.HoldGaze = v.HoldGaze;
    s.Take = v.Take;
    s.Feel = v.Feel;
    s.FeelStrength = v.FeelStrength;
    s.FeelFollow = v.FeelFollow;
    s.FeelComes = v.FeelComes;
    s.FeelUneven = v.FeelUneven;
    s.FeelLeftStronger = v.FeelLeftStronger;
    s.FeelAuto = v.FeelAuto;
    s.FeelSure = v.FeelSure;
  }

  bool SameSettings(pose_editor::VoiceSpec const& a, pose_editor::VoiceSpec const& b)
  {
    return a.Heard == b.Heard && a.Volume == b.Volume && a.Jaw == b.Jaw && a.Lips == b.Lips && a.Closure == b.Closure &&
      a.Smoothing == b.Smoothing && a.Lead == b.Lead && a.Life == b.Life && a.Blinks == b.Blinks && a.Brows == b.Brows &&
      a.Head == b.Head && a.Eyes == b.Eyes && a.LookAway == b.LookAway && a.HoldGaze == b.HoldGaze && a.Take == b.Take &&
      a.Feel == b.Feel && a.FeelStrength == b.FeelStrength && a.FeelFollow == b.FeelFollow &&
      a.FeelComes == b.FeelComes && a.FeelUneven == b.FeelUneven && a.FeelLeftStronger == b.FeelLeftStronger &&
      a.FeelAuto == b.FeelAuto && a.FeelSure == b.FeelSure;
  }

  // The settings within the Voice tab's ranges: the ones KeepVoice holds within exactly as it does (else a section in
  // Held::Voice would differ from its spec every frame), the others within the tab's sliders
  void SanitizeSettings(pose_editor::VoiceSpec& s)
  {
    auto within = [](float x, float most) { return !(x > 0.f) ? 0.f : (x > most ? most : x); };
    auto between = [](float x, float least, float most) { return !(x >= least) ? least : (x > most ? most : x); };
    s.Volume = within(s.Volume, 2.f);
    s.Jaw = within(s.Jaw, 2.f);
    s.Lips = within(s.Lips, 2.f);
    s.Closure = within(s.Closure, 2.f);
    s.Smoothing = within(s.Smoothing, 2.f);
    s.Lead = !(s.Lead == s.Lead) ? 0.f : between(s.Lead, -MaxVoiceLead, MaxVoiceLead);
    s.Blinks = within(s.Blinks, 1.f);
    s.Brows = within(s.Brows, 2.f);
    s.Head = within(s.Head, 2.f);
    s.Eyes = within(s.Eyes, 1.f);
    s.LookAway = within(s.LookAway, 2.f);
    s.Take = s.Take < 1 ? 1 : (s.Take > 99 ? 99 : s.Take);
    if (!(s.Feel >= -1 && s.Feel < voice_feel::FeelingCount))
      s.Feel = -1;
    s.FeelStrength = within(s.FeelStrength, 2.f);
    s.FeelFollow = within(s.FeelFollow, 1.f);
    s.FeelComes = within(s.FeelComes, 1.f);
    s.FeelUneven = within(s.FeelUneven, 0.3f);
    s.FeelSure = between(s.FeelSure, voice_emotion::SureLeast, voice_emotion::SureMost);
  }

  // Its times made ones it can take: its start within +- VoiceMaxStart; with its sound's length known, its trim and
  // length within the sound (VoiceMinLength at least, where the sound has that much after its trim)
  void SanitizeTimes(pose_editor::VoiceSpec& s)
  {
    auto finite = [](double x) { return std::isfinite(x) ? x : 0.0; };
    s.Start = (std::max)(-VoiceMaxStart, (std::min)(VoiceMaxStart, finite(s.Start)));
    s.In = (std::max)(0.0, finite(s.In));
    s.Length = (std::max)(0.0, finite(s.Length));
    double sound = s.SoundLength;
    if (!(sound > 0.0))
    {
      s.In = (std::min)(s.In, VoiceMaxStart);
      s.Length = (std::min)(s.Length, VoiceMaxStart);
      return;
    }
    s.In = (std::min)(s.In, (std::max)(0.0, sound - VoiceMinLength));
    double left = sound - s.In;
    s.Length = (std::max)((std::min)(VoiceMinLength, left), (std::min)(s.Length, left));
  }

  // A spec's settings into a voice
  void PutSettings(pose_editor::VoiceSpec const& s, VoicePlay& v)
  {
    // (a new take or looks away: its living face made again once they rest, as the tab's sliders have it)
    if (v.Take != s.Take || v.LookAway != s.LookAway)
      v.AliveWantedAt = GetTickCount64();
    v.Heard = s.Heard;
    v.Volume = s.Volume;
    v.Jaw = s.Jaw;
    v.Lips = s.Lips;
    v.Closure = s.Closure;
    v.Smoothing = s.Smoothing;
    v.Lead = s.Lead;
    v.Life = s.Life;
    v.Blinks = s.Blinks;
    v.Brows = s.Brows;
    v.Head = s.Head;
    v.Eyes = s.Eyes;
    v.LookAway = s.LookAway;
    v.HoldGaze = s.HoldGaze;
    v.Take = s.Take;
    v.Feel = s.Feel;
    v.FeelStrength = s.FeelStrength;
    v.FeelFollow = s.FeelFollow;
    v.FeelComes = s.FeelComes;
    v.FeelUneven = s.FeelUneven;
    v.FeelLeftStronger = s.FeelLeftStronger;
    v.FeelAuto = s.FeelAuto;
    v.FeelSure = s.FeelSure;
  }

  // A spec's settings and times into a section's voice: on the track's clock from its start, its trim
  void SettingsInto(pose_editor::VoiceSpec const& s, VoicePlay& v)
  {
    PutSettings(s, v);
    v.On = true;
    v.Playing = false;
    v.Loop = false;
    v.Clock = VoiceTrackTime;
    v.Start = s.Start - s.In;
    v.From = s.In;
    v.To = s.In + s.Length;
  }

  void CloseVoicePlayer(VoicePlay& v)
  {
    if (v.Player >= 0)
      voice_player::Close(v.Player);
    v.Player = -1;
  }

  // A trimmed copy's cut ends faded as voice::Load fades a sound's own (2 ms in, 5 ms out): the player plays a
  // sound's end as it is
  void FadeTrimmed(std::vector<short>& pcm, int rate, size_t channels, bool start, bool end)
  {
    size_t moments = pcm.size() / channels, in = (size_t)(rate * 0.002), out = (size_t)(rate * 0.005);
    if (!in || !out || moments < (in + out) * 2)
      return;
    for (size_t m = 0; m < in && start; ++m)
      for (size_t c = 0; c < channels; ++c)
      {
        short& s = pcm[m * channels + c];
        s = (short)lrintf((float)s * (float)m / (float)in);
      }
    for (size_t m = 0; m < out && end; ++m)
      for (size_t c = 0; c < channels; ++c)
      {
        short& s = pcm[(moments - 1 - m) * channels + c];
        s = (short)lrintf((float)s * (float)m / (float)out);
      }
  }

  // A section's open player on another sound or trim than its own now: closed
  void CloseStalePlayer(VoiceRun& run, VoicePlay& v)
  {
    if (v.Player >= 0 && (run.PlayerOf != v.Sound || run.PlayerFrom != run.Spec.In ||
      run.PlayerTo != run.Spec.In + run.Spec.Length))
      CloseVoicePlayer(v);
  }

  // A section's player opened on the part of its sound it plays (the whole sound when untrimmed; else a copy of that
  // part, kept while its trim stays); one open on another sound or trim opened again. Its position is the voice's time
  // less From.
  void OpenSectionPlayer(VoiceRun& run, VoicePlay& v)
  {
    voice::Sound const* sound = v.Sound.get();
    double from = run.Spec.In, to = run.Spec.In + run.Spec.Length;
    CloseStalePlayer(run, v);
    if (v.Player >= 0 || !sound || !sound->Pcm || sound->Channels <= 0 || sound->Rate <= 0)
      return;
    size_t channels = (size_t)sound->Channels;
    size_t frames = sound->Pcm->size() / channels;
    size_t f0 = (size_t)(std::max)(0.0, (std::min)((double)frames, std::floor(from * sound->Rate)));
    size_t f1 = (size_t)(std::max)((double)f0, (std::min)((double)frames, std::ceil(to * sound->Rate)));
    std::shared_ptr<std::vector<short> const> pcm = sound->Pcm;
    if (f0 > 0 || f1 < frames)
    {
      if (!run.Trimmed || run.TrimmedOf != v.Sound || run.TrimmedFrom != from || run.TrimmedTo != to)
      {
        std::shared_ptr<std::vector<short>> part;
        try
        {
          part = std::make_shared<std::vector<short>>(sound->Pcm->begin() + (std::ptrdiff_t)(f0 * channels),
            sound->Pcm->begin() + (std::ptrdiff_t)(f1 * channels));
        }
        catch (...)
        {
          part.reset();
        }
        if (!part)
          return;
        FadeTrimmed(*part, sound->Rate, channels, f0 > 0, f1 < frames);
        run.Trimmed = part;
        run.TrimmedOf = v.Sound;
        run.TrimmedFrom = from;
        run.TrimmedTo = to;
      }
      pcm = run.Trimmed;
    }
    if (pcm->empty())
      return;
    v.Player = voice_player::Open(pcm, sound->Rate, sound->Channels);
    run.PlayerOf = v.Sound;
    run.PlayerFrom = from;
    run.PlayerTo = to;
  }

  // The section in Held::Voice back in its row (its player closed), the tab's own voice back in Held::Voice
  void ParkVoices(Held& h)
  {
    VoiceRow& r = h.Voices;
    if (r.Live < 0)
      return;
    CloseVoicePlayer(h.Voice);
    std::swap(h.Voice, r.Sections[(size_t)r.Live].Play);
    std::swap(h.Voice, r.Base);
    r.Live = -1;
    h.Voice.WasOn = false;   // (its pace taken again: it stood meanwhile)
  }

  // A section into Held::Voice (none there now): the tab's own voice waits in the row, its sound stopped. Its player
  // (a primed one kept) is opened by KeepVoiceRow while the track moves.
  void GoLive(Held& h, size_t k)
  {
    VoiceRow& r = h.Voices;
    if (h.Voice.Player >= 0)
      voice_player::Want(h.Voice.Player, false, h.Voice.Time - h.Voice.From, h.Voice.Rate, h.Voice.Volume,
        g_ClipCounterSeconds);
    std::swap(h.Voice, r.Base);
    std::swap(h.Voice, r.Sections[k].Play);
    r.Live = (int)k;
    VoicePlay& v = h.Voice;
    v.WasOn = false;
    v.Paced = false;
    CloseStalePlayer(r.Sections[k], v);
  }

  // A sound set up on a section as the Voice tab's read sets one up (PutVoice), in Held::Voice for it (what's there
  // waits in the section's place meanwhile: a section playing goes on); its spec's settings and times after, its
  // player closed (opened while it plays). Its length: the sound's when it had none.
  void SetUpSection(Held& h, size_t k, std::shared_ptr<voice::Sound const> const& sound, std::string const& file)
  {
    VoiceRow& r = h.Voices;
    if (r.Live == (int)k)
      ParkVoices(h);
    std::swap(h.Voice, r.Sections[k].Play);
    PutVoice(h, sound, file, false);
    std::swap(h.Voice, r.Sections[k].Play);
    VoiceRun& run = r.Sections[k];
    VoicePlay& v = run.Play;
    CloseVoicePlayer(v);
    run.Spec.SoundLength = sound->Seconds > 0.0 && std::isfinite(sound->Seconds) ? sound->Seconds : 0.0;
    run.Spec.Reading = false;
    run.Spec.Why.clear();
    if (!(run.Spec.Length > 0.0))
      run.Spec.Length = run.Spec.SoundLength - run.Spec.In;
    SanitizeTimes(run.Spec);
    SanitizeSettings(run.Spec);
    SettingsInto(run.Spec, v);
    // (its face starts with the feeling picked as it is, not blended in from none, as the tab's read has it)
    for (int f = 0; f <= voice_feel::FeelingCount; ++f)
      v.FeelWeights[f] = f == (v.Feel >= 0 && v.Feel < voice_feel::FeelingCount ? v.Feel + 1 : 0) ? 1.f : 0.f;
    v.FeelStrengthNow = v.FeelStrength;
    run.Trimmed.reset();
    run.TrimmedOf.reset();
    ++r.Revision;
  }

  // A sound for section k that the row holds already (another section's, or the tab's own voice's, of the same file):
  // set up from it, no read
  bool ShareVoiceSound(Held& h, size_t k)
  {
    VoiceRow& r = h.Voices;
    std::string const& file = r.Sections[k].Spec.File;
    std::shared_ptr<voice::Sound const> sound;
    for (size_t j = 0; j < r.Sections.size() && !sound; ++j)
      if (j != k && PlayOf(h, j).Sound && PlayOf(h, j).Sound->File == file)
        sound = PlayOf(h, j).Sound;
    if (!sound && TabVoice(h).Sound && TabVoice(h).Sound->File == file)
      sound = TabVoice(h).Sound;
    if (!sound)
      return false;
    SetUpSection(h, k, sound, file);
    return true;
  }

  void VoiceSectionRead(Held& h, unsigned id, std::shared_ptr<voice::Sound const> const& sound,
    std::string const& error, std::string const& file)
  {
    VoiceRow& r = h.Voices;
    int k = VoiceIndex(r, id);
    if (k < 0)
    {
      util::log::Write("Pose: voice %s on %s 0x%I64X: read for a Timeline section deleted meanwhile", file.c_str(),
        h.Label, h.Entity);
      return;
    }
    VoiceRun& run = r.Sections[(size_t)k];
    if (!run.Spec.Reading)
      return;   // (set up meanwhile from a sound the row had)
    if (!sound)
    {
      run.Spec.Reading = false;
      run.Spec.Why = error.empty() ? std::string("it couldn't be read") : error;
      ++r.Revision;
      return;
    }
    SetUpSection(h, (size_t)k, sound, file);
  }

  void KeepVoiceReads()
  {
    while (!g_VoiceLoad && !g_VoiceReads.empty())
    {
      VoiceRead next = g_VoiceReads.front();
      g_VoiceReads.erase(g_VoiceReads.begin());
      Held* h = HeldById(next.HeldId);
      int k = h ? VoiceIndex(h->Voices, next.Id) : -1;
      if (k < 0 || !h->Voices.Sections[(size_t)k].Spec.Reading)
        continue;
      if (ShareVoiceSound(*h, (size_t)k))
        continue;
      StartVoiceLoad(*h, AnimWideOf(h->Voices.Sections[(size_t)k].Spec.File), next.Id);
    }
  }

  void QueueVoiceRead(int heldId, unsigned id)
  {
    for (VoiceRead const& r : g_VoiceReads)
      if (r.HeldId == heldId && r.Id == id)
        return;
    VoiceRead read;
    read.HeldId = heldId;
    read.Id = id;
    g_VoiceReads.push_back(read);
  }

  void ClearVoiceRow(Held& h)
  {
    VoiceRow& r = h.Voices;
    ParkVoices(h);
    for (VoiceRun& run : r.Sections)
    {
      CloseVoicePlayer(run.Play);
      voice_emotion::Cancel(run.Play.Emotion);
    }
    r.Sections.clear();
    r.Base = VoicePlay();
    r.On = true;
    ++r.Revision;
    g_VoiceReads.erase(std::remove_if(g_VoiceReads.begin(), g_VoiceReads.end(), [&h](VoiceRead const& read)
      { return read.HeldId == h.Id; }), g_VoiceReads.end());
  }

  void KeepVoiceRow(Held& h)
  {
    VoiceRow& r = h.Voices;
    // (the Voice tab's change to the section in Held::Voice: its spec follows, a change of the row with no Undo step;
    // a value typed past a slider's range held within it, as the row keeps it)
    if (r.Live >= 0)
    {
      pose_editor::VoiceSpec& spec = r.Sections[(size_t)r.Live].Spec;
      pose_editor::VoiceSpec now = spec;
      SettingsOf(h.Voice, now);
      SanitizeSettings(now);
      if (!SameSettings(now, spec))
      {
        spec = now;
        ++r.Revision;
      }
      PutSettings(spec, h.Voice);
    }
    if (r.Sections.empty())
      return;
    // (no Timeline time: none live, as the lights and looks)
    bool timed = g_ClipTrackTime >= 0.0;
    double t = timed ? g_ClipTrackTime : 0.0;
    int want = -1;
    for (size_t k = 0; k < r.Sections.size() && r.On && timed; ++k)
    {
      pose_editor::VoiceSpec const& s = r.Sections[k].Spec;
      if (PlayOf(h, k).Sound && s.Length > 0.0 && t >= s.Start && t < s.Start + s.Length &&
        (want < 0 || s.Start >= r.Sections[(size_t)want].Spec.Start))
        want = (int)k;
    }
    if (want != r.Live)
    {
      ParkVoices(h);
      if (want >= 0)
        GoLive(h, (size_t)want);
    }
    // (the one in Held::Voice heard only while the track moves: its player opened then, again if an open failed; none
    // made while it stands, so a trim dragged there copies nothing)
    bool moving = h.KeyTrackMoving && !(g_TrackPreview || g_TrackPaused);
    if (r.Live >= 0 && moving)
      OpenSectionPlayer(r.Sections[(size_t)r.Live], h.Voice);
    // The ones starting within VoiceRunIn while the track moves: their players asked for from before their start;
    // any other not in Held::Voice: its player closed. Their feeling's reading begun before they play.
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      if ((int)k == r.Live)
        continue;
      VoiceRun& run = r.Sections[k];
      VoicePlay& v = run.Play;
      pose_editor::VoiceSpec const& s = run.Spec;
      if (r.On && moving && timed && v.Sound && s.Length > 0.0 && t < s.Start && t >= s.Start - VoiceRunIn)
      {
        OpenSectionPlayer(run, v);
        if (v.Player >= 0)
          voice_player::Want(v.Player, v.Heard, t - s.Start, 1.f, v.Volume, g_ClipCounterSeconds);
      }
      else
        CloseVoicePlayer(v);
      if (v.FeelAuto && !v.Emotion && v.FeelRig.Ok && !v.EmotionStretches.empty() && voice_emotion::Available())
        v.Emotion = voice_emotion::Start(v.Sound, v.EmotionStretches);
    }
  }

  // ---- Undo: the row's sections as a step keeps them, and put back from one

  std::vector<VoiceSnap> SnapVoices(Held const& h)
  {
    std::vector<VoiceSnap> out;
    VoiceRow const& r = h.Voices;
    out.reserve(r.Sections.size());
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      VoiceSnap snap;
      snap.Spec = r.Sections[k].Spec;
      SettingsOf(PlayOf(h, k), snap.Spec);
      SanitizeSettings(snap.Spec);
      snap.Sound = PlayOf(h, k).Sound;
      out.push_back(std::move(snap));
    }
    return out;
  }

  // The sections as a step had them: each still on the row kept (its voice, its sound), its spec put back; one gone
  // set up again from the step's sound (or read again, if it was waiting); the others deleted
  void PutVoicesBack(Held& h, std::vector<VoiceSnap> const& snaps)
  {
    VoiceRow& r = h.Voices;
    ParkVoices(h);
    std::vector<VoiceRun> next;
    next.reserve(snaps.size());
    std::vector<bool> taken(r.Sections.size(), false);
    std::vector<size_t> made;
    for (VoiceSnap const& snap : snaps)
    {
      int k = VoiceIndex(r, snap.Spec.Id);
      if (k >= 0 && !taken[(size_t)k])
      {
        taken[(size_t)k] = true;
        next.push_back(std::move(r.Sections[(size_t)k]));
        VoiceRun& run = next.back();
        pose_editor::VoiceSpec spec = snap.Spec;
        if (!(snap.Spec.SoundLength > 0.0) && run.Spec.SoundLength > 0.0)
        {
          spec.In = run.Spec.In;   // (the step was made before its sound was read: the times its read gave kept)
          spec.Length = run.Spec.Length;
        }
        spec.File = run.Spec.File;
        spec.SoundLength = run.Spec.SoundLength;
        spec.Reading = run.Spec.Reading;
        spec.Why = run.Spec.Why;
        run.Spec = spec;
        SanitizeTimes(run.Spec);
        SettingsInto(run.Spec, run.Play);
      }
      else
      {
        VoiceRun run;
        run.Spec = snap.Spec;
        SettingsInto(run.Spec, run.Play);
        next.push_back(std::move(run));
        made.push_back(next.size() - 1);
      }
    }
    for (size_t k = 0; k < r.Sections.size(); ++k)
      if (!taken[k])
      {
        CloseVoicePlayer(r.Sections[k].Play);
        voice_emotion::Cancel(r.Sections[k].Play.Emotion);
      }
    r.Sections.swap(next);
    for (size_t k : made)
    {
      VoiceRun& run = r.Sections[k];
      std::shared_ptr<voice::Sound const> sound = snaps[k].Sound;
      if (sound)
      {
        run.Spec.Reading = true;   // (SetUpSection clears it)
        SetUpSection(h, k, sound, run.Spec.File);
      }
      else if (run.Spec.Reading)
        QueueVoiceRead(h.Id, run.Spec.Id);
    }
    ++r.Revision;
  }

  void VoiceRowOf(Held const& h, std::string const& name, pose_editor::TimelineRow& row)
  {
    VoiceRow const& r = h.Voices;
    row.What = pose_editor::TimelineRow::VoiceSections;
    row.HeldId = h.Id;
    row.Name = name + ": Voices";
    row.On = r.On;
    row.Revision = r.Revision;
    row.Voices.reserve(r.Sections.size());
    double first = 0.0, last = 0.0;
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      pose_editor::VoiceSpec spec = r.Sections[k].Spec;
      VoicePlay const& v = PlayOf(h, k);
      if ((int)k == r.Live)
      {
        SettingsOf(v, spec);
        SanitizeSettings(spec);
      }
      spec.Live = (int)k == r.Live;
      spec.HasFace = !v.Sound || v.FeelRig.Ok;
      double length = spec.Length > 0.0 ? spec.Length : VoiceUnreadLength;
      if (k == 0 || spec.Start < first)
        first = spec.Start;
      if (k == 0 || spec.Start + length > last)
        last = spec.Start + length;
      row.Voices.push_back(std::move(spec));
    }
    row.Start = first;
    row.Length = last - first;
    row.Period = 0.0;
  }

  // A file's name as Cinematic Tools\Voices lists it: no folder, no control character
  bool VoiceFileName(std::string const& file)
  {
    if (file.empty() || file == "." || file == "..")
      return false;
    for (char c : file)
      if ((unsigned char)c < 32 || c == '\\' || c == '/' || c == ':')
        return false;
    return true;
  }

  // ---- The row in a keyframes file: "animvoices on|off", then an "animvoice" line per section: its times and
  // settings as word=value (a later build's words passed over), its feeling by name, then "file" and its file's name

  // A section's line (false: it can't be written, its file's name)
  bool VoiceRunLine(pose_editor::VoiceSpec const& s, std::string& line)
  {
    char const* feel = s.Feel >= 0 && s.Feel < voice_feel::FeelingCount ? voice_feel::Presets[s.Feel].Name : "none";
    char text[1024];
    int n = _snprintf_s_l(text, sizeof(text), _TRUNCATE, "animvoice start=%.17g in=%.17g length=%.17g heard=%d "
      "volume=%.9g jaw=%.9g lips=%.9g closure=%.9g smoothing=%.9g lead=%.9g life=%d blinks=%.9g brows=%.9g head=%.9g "
      "eyes=%.9g lookaway=%.9g holdgaze=%d take=%d feel=%s strength=%.9g follow=%.9g comes=%.9g uneven=%.9g "
      "leftstronger=%d auto=%d sure=%.9g file ", AnimNumberLocale(), s.Start, s.In, s.Length, s.Heard ? 1 : 0,
      (double)s.Volume, (double)s.Jaw, (double)s.Lips, (double)s.Closure, (double)s.Smoothing, (double)s.Lead,
      s.Life ? 1 : 0, (double)s.Blinks, (double)s.Brows, (double)s.Head, (double)s.Eyes, (double)s.LookAway,
      s.HoldGaze ? 1 : 0, s.Take, feel, (double)s.FeelStrength, (double)s.FeelFollow, (double)s.FeelComes,
      (double)s.FeelUneven, s.FeelLeftStronger ? 1 : 0, s.FeelAuto ? 1 : 0, (double)s.FeelSure);
    line = n < 0 ? std::string() : std::string(text) + s.File;
    return n >= 0 && AnimKeyWritable(s.File, false) && line.size() < 1023;
  }

  int VoiceRowLines(Held const& h, std::vector<std::string>& out)
  {
    VoiceRow const& r = h.Voices;
    out.push_back(r.On ? "animvoices on" : "animvoices off");   // (with no section too, as the Animation row's)
    int skipped = 0;
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      pose_editor::VoiceSpec spec = r.Sections[k].Spec;
      SettingsOf(PlayOf(h, k), spec);
      SanitizeSettings(spec);
      std::string line;
      if (!VoiceRunLine(spec, line))
      {
        ++skipped;
        continue;
      }
      out.push_back(line);
    }
    return skipped;
  }

  // A section from its line, the Voice tab's starting settings for words it hasn't (false: not understood); unknown:
  // a later build's words (or feeling) passed over
  bool VoiceSectionFromLine(std::string const& line, pose_editor::VoiceSpec& s, int& unknown)
  {
    if (line.compare(0, 9, "animvoice") != 0 || (line.size() > 9 && line[9] != ' ' && line[9] != '\t'))
      return false;
    s = pose_editor::VoiceSpec();
    SettingsOf(VoicePlay(), s);
    bool hasStart = false;
    char const* p = line.c_str() + 9;
    for (;;)
    {
      while (*p == ' ' || *p == '\t')
        ++p;
      char const* word = p;
      while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '=')
        ++p;
      std::string key(word, p);
      if (key.empty())
        return false;
      if (*p != '=')
      {
        // (the file's word, then its name to the line's end)
        if (key != "file" || (*p != ' ' && *p != '\t'))
          return false;
        while (*p == ' ' || *p == '\t')
          ++p;
        s.File = p;
        if (!hasStart || !AnimKeyReadable(s.File, false))
          return false;
        SanitizeSettings(s);
        SanitizeTimes(s);
        return true;
      }
      ++p;
      char const* from = p;
      while (*p != '\0' && *p != ' ' && *p != '\t')
        ++p;
      std::string value(from, p);
      auto number = [&](double& out)
      {
        char* end = nullptr;
        out = value.empty() ? 0.0 : _strtod_l(value.c_str(), &end, AnimNumberLocale());
        return !value.empty() && end == value.c_str() + value.size() && std::isfinite(out);
      };
      auto flag = [&](bool& out)
      {
        if (value != "0" && value != "1")
          return false;
        out = value == "1";
        return true;
      };
      double x = 0.0;
      float* f = key == "volume" ? &s.Volume : key == "jaw" ? &s.Jaw : key == "lips" ? &s.Lips : key == "closure" ?
        &s.Closure : key == "smoothing" ? &s.Smoothing : key == "lead" ? &s.Lead : key == "blinks" ? &s.Blinks :
        key == "brows" ? &s.Brows : key == "head" ? &s.Head : key == "eyes" ? &s.Eyes : key == "lookaway" ?
        &s.LookAway : key == "strength" ? &s.FeelStrength : key == "follow" ? &s.FeelFollow : key == "comes" ?
        &s.FeelComes : key == "uneven" ? &s.FeelUneven : key == "sure" ? &s.FeelSure : nullptr;
      double* d = key == "start" ? &s.Start : key == "in" ? &s.In : key == "length" ? &s.Length : nullptr;
      bool* b = key == "heard" ? &s.Heard : key == "life" ? &s.Life : key == "holdgaze" ? &s.HoldGaze :
        key == "leftstronger" ? &s.FeelLeftStronger : key == "auto" ? &s.FeelAuto : nullptr;
      if (f || d)
      {
        if (!number(x))
          return false;
        if (f)
          *f = (float)(std::max)(-1e30, (std::min)(1e30, x));
        else
          *d = x;
        hasStart |= d == &s.Start;
      }
      else if (b)
      {
        if (!flag(*b))
          return false;
      }
      else if (key == "take")
      {
        if (!number(x) || x != std::floor(x))
          return false;
        s.Take = (int)(std::max)(-1e6, (std::min)(1e6, x));
      }
      else if (key == "feel")
      {
        s.Feel = -1;
        bool known = value == "none";
        for (int i = 0; i < voice_feel::FeelingCount && !known; ++i)
          if (value == voice_feel::Presets[i].Name)
          {
            s.Feel = i;
            known = true;
          }
        if (!known)
          ++unknown;
      }
      else
        ++unknown;
    }
  }

  // Each section's settings and times the same, in order, and the same file (none counted as read or not)
  bool VoiceRunsSame(std::vector<pose_editor::VoiceSpec> const& x, std::vector<pose_editor::VoiceSpec> const& y)
  {
    if (x.size() != y.size())
      return false;
    for (size_t k = 0; k < x.size(); ++k)
      if (x[k].File != y[k].File || x[k].Start != y[k].Start || x[k].In != y[k].In || x[k].Length != y[k].Length ||
        !SameSettings(x[k], y[k]))
        return false;
    return true;
  }

  bool VoiceRowFromLines(Held& h, std::vector<std::string> const& lines, std::string& said)
  {
    said.clear();
    bool any = false, on = true, onRead = false;
    int bad = 0, over = 0, unknown = 0;
    std::vector<pose_editor::VoiceSpec> specs;
    for (std::string const& line : lines)
    {
      auto starts = [&](char const* word, size_t n)
      { return line.compare(0, n, word) == 0 && (line.size() == n || line[n] == ' ' || line[n] == '\t'); };
      if (starts("animvoices", 10))
      {
        size_t from = line.find_first_not_of(" \t", 10);
        size_t to = from == std::string::npos ? from : line.find_first_of(" \t", from);
        std::string first = from == std::string::npos ? std::string() : line.substr(from, to == std::string::npos ?
          to : to - from);
        any = true;
        if (first == "on" || first == "off")
        {
          onRead = true;
          on = first == "on";
        }
        else
          ++unknown;
        continue;
      }
      if (!starts("animvoice", 9))
        continue;
      any = true;
      pose_editor::VoiceSpec spec;
      if (!VoiceSectionFromLine(line, spec, unknown))
        ++bad;
      else if (specs.size() >= pose_editor::VoiceMaxSections)
        ++over;
      else
        specs.push_back(std::move(spec));
    }
    auto notes = [&]
    {
      if (bad)
        said += ", " + std::to_string(bad) + (bad == 1 ? " voice line not understood" : " voice lines not understood");
      if (over)
        said += ", " + std::to_string(over) + " voice section" + (over == 1 ? "" : "s") + " past the row's " +
          std::to_string(pose_editor::VoiceMaxSections);
      if (unknown)
        said += ", " + std::to_string(unknown) + (unknown == 1 ? " voice setting of a later build's skipped" :
          " voice settings of a later build's skipped");
    };
    if (!any)
      return false;   // (a file from before the Voices row was saved: the row as it was)
    if (bad > 0 && specs.empty())
    {
      said = "; its Voices row's lines weren't understood (a later build's?): the row is as it was";
      notes();
      util::log::Warning("Pose: %s 0x%I64X: a keyframes file's %d Voices row line%s not understood, the row kept",
        h.Label, h.Entity, bad, bad == 1 ? "" : "s");
      return false;
    }
    VoiceRow& r = h.Voices;
    if (!onRead)
      on = r.On;
    std::stable_sort(specs.begin(), specs.end(), [](pose_editor::VoiceSpec const& a, pose_editor::VoiceSpec const& b)
      { return a.Start < b.Start; });
    std::vector<pose_editor::VoiceSpec> now;
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      pose_editor::VoiceSpec spec = r.Sections[k].Spec;
      SettingsOf(PlayOf(h, k), spec);
      SanitizeSettings(spec);
      now.push_back(spec);
    }
    if (r.On == on && VoiceRunsSame(now, specs))
    {
      if (!specs.empty())
        said = "; its Voices row as it was";
      notes();
      return true;   // (nothing changes: no step)
    }
    PushAnimStep(h, NextAnimSerial(), true);
    // (the sounds the row holds now, by file: a section of the same file set up from it, not read again)
    std::vector<std::shared_ptr<voice::Sound const>> sounds;
    for (size_t k = 0; k < r.Sections.size(); ++k)
      if (PlayOf(h, k).Sound)
        sounds.push_back(PlayOf(h, k).Sound);
    if (TabVoice(h).Sound)
      sounds.push_back(TabVoice(h).Sound);
    ParkVoices(h);
    for (VoiceRun& run : r.Sections)
    {
      CloseVoicePlayer(run.Play);
      voice_emotion::Cancel(run.Play.Emotion);
    }
    g_VoiceReads.erase(std::remove_if(g_VoiceReads.begin(), g_VoiceReads.end(), [&h](VoiceRead const& read)
      { return read.HeldId == h.Id; }), g_VoiceReads.end());
    size_t before = r.Sections.size();
    r.Sections.clear();
    // (new ids, past the old ones': an Undo step's sections are matched by id)
    for (pose_editor::VoiceSpec const& spec : specs)
    {
      VoiceRun run;
      run.Spec = spec;
      run.Spec.Id = NewVoiceId(r);
      run.Spec.Reading = true;
      run.Spec.SoundLength = 0.0;
      run.Spec.Why.clear();
      SettingsInto(run.Spec, run.Play);
      r.Sections.push_back(std::move(run));
    }
    r.On = on;
    ++r.Revision;
    int waiting = 0;
    for (size_t k = 0; k < r.Sections.size(); ++k)
    {
      std::shared_ptr<voice::Sound const> sound;
      for (auto const& s : sounds)
        if (s->File == r.Sections[k].Spec.File)
          sound = s;
      if (sound)
        SetUpSection(h, k, sound, r.Sections[k].Spec.File);
      else if (!ShareVoiceSound(h, k))
      {
        QueueVoiceRead(h.Id, r.Sections[k].Spec.Id);
        ++waiting;
      }
    }
    size_t count = r.Sections.size();
    char text[200];
    if (count == 0 && before > 0)
      _snprintf_s(text, sizeof(text), _TRUNCATE, "; its Voices row emptied (the file has none; Undo on the Timeline puts "
        "it back)%s", r.On ? "" : " (off)");
    else
      _snprintf_s(text, sizeof(text), _TRUNCATE, "; its Voices row: %d section%s%s", (int)count, count == 1 ? "" : "s",
        r.On ? "" : " (off)");
    said = text;
    if (waiting)
      said += ", " + std::to_string(waiting) + (waiting == 1 ? " voice file being read" : " voice files being read");
    notes();
    util::log::Write("Pose: %s 0x%I64X: its Voices row loaded with a keyframes file%s", h.Label, h.Entity,
      said.c_str());
    return true;
  }
}

// ---- pose_editor's calls for the Timeline window (the render thread, each under g_Mutex)

bool pose_editor::VoiceChoices(int heldId, std::vector<std::string>& files)
{
  files.clear();
  if (!Available())
    return false;
  // (the folder read before the pose's lock: the game thread doesn't wait on the disk)
  std::vector<std::wstring> found;
  ListVoiceFilesInto(found);
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (!HeldById(heldId))
    return false;
  for (std::wstring const& file : found)
    files.push_back(Utf8Of(file));
  return true;
}

bool pose_editor::AddVoiceSection(int heldId, std::string const& file, double at, std::string& message,
  unsigned* serial, unsigned* id)
{
  if (serial)
    *serial = 0;
  if (id)
    *id = 0;
  message.clear();
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  VoiceRow& r = held->Voices;
  if (r.Sections.size() >= VoiceMaxSections)
  {
    message = "The Voices row is full (" + std::to_string(VoiceMaxSections) + " sections).";
    return false;
  }
  if (!VoiceFileName(file))
  {
    message = "Not a file of Cinematic Tools\\Voices: " + file;
    return false;
  }
  unsigned made = NextAnimSerial();
  PushAnimStep(*held, made, true);
  VoiceRun run;
  SettingsOf(VoicePlay(), run.Spec);   // (the Voice tab's own starting settings)
  run.Spec.Take = 1 + (held->Id > 0 ? (held->Id - 1) % 99 : 0);   // (two characters given the same line: their own takes)
  run.Spec.Id = NewVoiceId(r);
  run.Spec.File = file;
  run.Spec.Start = at;
  run.Spec.Reading = true;
  SanitizeTimes(run.Spec);
  SanitizeSettings(run.Spec);
  SettingsInto(run.Spec, run.Play);
  size_t k = 0;
  while (k < r.Sections.size() && r.Sections[k].Spec.Start <= run.Spec.Start)
    ++k;
  unsigned newId = run.Spec.Id;
  r.Sections.insert(r.Sections.begin() + (std::ptrdiff_t)k, std::move(run));
  if (r.Live >= (int)k)
    ++r.Live;   // (the one playing goes on)
  ++r.Revision;
  bool shared = ShareVoiceSound(*held, k);
  if (!shared)
    QueueVoiceRead(heldId, newId);
  if (serial)
    *serial = made;
  if (id)
    *id = newId;
  message = "Added " + file + " at " + AnimTimeText(r.Sections[k].Spec.Start) + (shared ? "." : " (reading it).");
  return true;
}

bool pose_editor::SetVoiceSections(int heldId, unsigned& revision, std::vector<VoiceSpec> const& sections, bool undo,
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
  VoiceRow& r = held->Voices;
  if (revision != 0 && revision != r.Revision)
  {
    revision = r.Revision;
    return false;
  }
  if (sections.size() > VoiceMaxSections)
    return false;
  // (each kept one once, by its Id; checked before anything changes)
  std::set<unsigned> ids;
  for (VoiceSpec const& spec : sections)
    if (VoiceIndex(r, spec.Id) < 0 || !ids.insert(spec.Id).second)
      return false;
  if (undo)
  {
    unsigned made = NextAnimSerial();
    PushAnimStep(*held, made, true);
    if (serial)
      *serial = made;
  }
  // A spec as the row takes it: its row-owned fields kept, one not read yet keeping its times (the sound's, once read)
  auto taken = [&](VoiceSpec const& spec, VoiceSpec const& was)
  {
    VoiceSpec s = spec;
    s.File = was.File;
    s.SoundLength = was.SoundLength;
    s.Reading = was.Reading;
    s.Why = was.Why;
    s.Live = false;
    s.HasFace = was.HasFace;
    if (!(s.SoundLength > 0.0))
    {
      s.In = was.In;
      s.Length = was.Length;
    }
    SanitizeTimes(s);
    SanitizeSettings(s);
    return s;
  };
  // (the section playing stays in Held::Voice when its times don't change: its sound isn't started again)
  unsigned liveId = 0;
  if (r.Live >= 0)
  {
    VoiceSpec const& was = r.Sections[(size_t)r.Live].Spec;
    for (VoiceSpec const& spec : sections)
      if (spec.Id == was.Id)
      {
        VoiceSpec s = taken(spec, was);
        if (s.Start == was.Start && s.In == was.In && s.Length == was.Length)
          liveId = was.Id;
      }
  }
  if (liveId == 0)
    ParkVoices(*held);
  std::vector<VoiceRun> next;
  next.reserve(sections.size());
  std::vector<bool> kept(r.Sections.size(), false);
  for (VoiceSpec const& spec : sections)
  {
    size_t k = (size_t)VoiceIndex(r, spec.Id);
    kept[k] = true;
    next.push_back(std::move(r.Sections[k]));
    VoiceRun& run = next.back();
    run.Spec = taken(spec, run.Spec);
    if (run.Spec.Id == liveId)
      PutSettings(run.Spec, held->Voice);
    else
      SettingsInto(run.Spec, run.Play);
  }
  for (size_t k = 0; k < r.Sections.size(); ++k)
    if (!kept[k])
    {
      CloseVoicePlayer(r.Sections[k].Play);
      voice_emotion::Cancel(r.Sections[k].Play.Emotion);
    }
  std::stable_sort(next.begin(), next.end(), [](VoiceRun const& a, VoiceRun const& b)
    { return a.Spec.Start < b.Spec.Start; });
  r.Sections.swap(next);
  r.Live = liveId != 0 ? VoiceIndex(r, liveId) : -1;
  ++r.Revision;
  revision = r.Revision;
  return true;
}

bool pose_editor::SetVoiceRowOn(int heldId, bool on)
{
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  held->Voices.On = on;
  return true;
}

bool pose_editor::VoiceReadAgain(int heldId, unsigned id, std::string& message)
{
  message.clear();
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  Held* held = HeldById(heldId);
  if (!held)
    return false;
  VoiceRow& r = held->Voices;
  int asked = 0;
  for (size_t k = 0; k < r.Sections.size(); ++k)
  {
    VoiceRun& run = r.Sections[k];
    if ((id != 0 && run.Spec.Id != id) || PlayOf(*held, k).Sound || run.Spec.Reading)
      continue;
    run.Spec.Reading = true;
    run.Spec.Why.clear();
    QueueVoiceRead(heldId, run.Spec.Id);
    ++asked;
  }
  if (asked == 0)
  {
    message = "Nothing to read again.";
    return false;
  }
  ++r.Revision;
  message = asked == 1 ? "Reading it again." : "Reading " + std::to_string(asked) + " sections again.";
  return true;
}

void pose_editor::VoiceKindsOf(VoiceKinds& out)
{
  out.Feelings.clear();
  for (int f = 0; f < voice_feel::FeelingCount; ++f)
    out.Feelings.push_back(voice_feel::Presets[f].Name);
  out.SureLeast = voice_emotion::SureLeast;
  out.SureMost = voice_emotion::SureMost;
  out.MaxLead = MaxVoiceLead;
}
