// The Timeline's Animation row of a held pose (2026-12-01, Sequencer 2c.1; the user: "add a animation tab under posed
// models so they can crossfade animations play different animations under the same timeline", "just like in unreal
// engine 5 sequence player"): its sections of clips in the camera track's time (pose_editor::AnimSpec; the math in
// AnimSections.h), each section's clip fitted to this skeleton in a slot of its own (a ClipPlay, as the Pose window's
// clip), and the row's mix of them. Included by PoseEditor.cpp inside its namespace, after ClipPlay; the functions are
// in PoseAnimTrack.inl (at the end of PoseEditor.cpp). Everything here is under g_Mutex.

  const size_t MaxAnimSections = pose_editor::AnimMaxSections;   // a row's most sections
  const size_t MaxAnimSteps = 64;            // a row's Undo steps kept (and Redo's)

  // A section as the row keeps it: its spec and its clip (a game clip's bytes count in game_anims' live budget while a
  // section, or an Undo step, holds it)
  struct AnimRun
  {
    pose_editor::AnimSpec Spec;              // (its Name, ClipLength, FromGame, Usable and Why kept current here)
    std::shared_ptr<pose_clips::Clip const> Clip;
    int Lengths = 0;                         // a game clip's Bone lengths (pose_game_clips::Lengths) and Face from the
    int FaceFromClip = -1;                   // clip (-1: as its fit has it), as the Pose window had them when added
    std::string ClipKey;                     // its clip's File (kept without the clip: saved, and read again by it)
    bool FromGame = false;                   // its clip is a game clip (ClipKey "game:...")
    bool Reading = false;                    // without its clip, waiting for it (g_AnimReads): loaded, or read again
    std::string ClipWhy;                     // no clip: why
    double KnownLength = 0.0;                // no clip: the length its clip has at least (its end offset when loaded)
    double ListClipTo = -1.0;                // added from the game's list before its clip was read (3a): the end
    double ListLength = 0.0;                 // offset, length and play rate it was given (the clip as listed, one
    double ListRate = 1.0;                   // run; -1: not)
    // Where it starts: its Hips across the ground and the turn about up added to its facing, from the section before
    // it (ChainAnimRow; not Chained: where the pose taken stands, faced as it)
    bool Chained = false;
    float ChainPlace[2] = { 0.f, 0.f };
    float ChainYaw = 0.f;
  };

  // A section's clip on this skeleton: fitted once (FitTo / FitLocal), its pose made at the time asked (MakeClipPose)
  struct AnimSlot
  {
    unsigned Id = 0;                         // the section's
    std::unique_ptr<ClipPlay> Play;          // (on the heap: a ClipPlay is about 55 KB)
  };

  // a part of what the row shows: what makes its pose (its section's clip, Hips, where it starts, a game
  // clip's lengths and face) at its clip time, at its weight (parts alike show the same pose: a split's two at its cut)
  struct AnimLook
  {
    void const* Clip = nullptr;
    int Hips = 0;
    float Place[2] = { 0.f, 0.f };           // where it starts from the pose taken's Hips and its turn (ChainYaw)
    float Yaw = 0.f;
    int Lengths = 0;
    int FaceFromClip = -1;
    double ClipTime = 0.0;
    double Rate = 1.0;                       // (its clip s per track s: how far its clip time moves in a step)
    double Weight = 0.0;
  };

  // a voice section as an Undo step keeps it: its spec and its sound (set up again from them when put back)
  struct VoiceSnap
  {
    pose_editor::VoiceSpec Spec;
    std::shared_ptr<voice::Sound const> Sound;
  };

  // A step of the row's Undo / Redo: its sections as they were; or, HasVoices, its character's voice sections
  struct AnimStep
  {
    unsigned Serial = 0;
    std::vector<AnimRun> Sections;
    bool HasOn = false;                      // a keyframes file's load: its Undo puts On back too
    bool On = true;
    bool HasVoices = false;
    std::vector<VoiceSnap> Voices;
  };

  struct AnimRow
  {
    std::vector<AnimRun> Sections;           // in the row's order (the order sections starting together play in)
    std::vector<AnimSlot> Slots;             // one per section (by Id), made when it first plays
    std::vector<AnimStep> Undo, Redo;        // oldest first
    // (the review of 2c.1) what the newest step's push let go: Redo, and the oldest Undo step (64 kept): put back if
    // that step is dropped (a drag taken back, or one that ended where it began); StashFor: its serial (0: none)
    unsigned StashFor = 0;
    std::vector<AnimStep> StashRedo, StashOldest;
    // (the review of 2c.1) this frame's heaviest section and its run (sections only; for the tests and the log)
    unsigned DominantId = 0;
    long long DominantRun = 0;
    // Jumped: the pose jumped this frame, for Faith's hair (2c.1.1, the camera session's check and its two reviews):
    // what the row shows (LastLook: last frame's; LastLookOk: it drove then) against this frame's, part by part, a
    // part alike with its clip time moved by no more than its rate times the step (1 ms more). A change of a tenth or
    // more (AnimJumpLook; more for a long step: 4 times the step in s, so a fade of 0.375 s or longer is never one)
    // is a jump: a hard cut, to or from the pose taken too, a loop or a hard start of a light section, a fade shorter
    // than a frame, an edit that changes what shows. Not an eased start or end, a crossfade, nor a split's cut.
    bool Jumped = false;
    std::vector<AnimLook> LastLook;
    double LastLookBase = 1.0;
    bool LastLookOk = false;
    bool On = true;                          // off: the pose as with no section; its sections stay
    unsigned NextId = 1;
    unsigned Revision = 1;                   // changes with each change of Sections (the Timeline's edits ask for it)
    unsigned ReadsRevision = 0;              // the Revision its waiting sections' reads were last queued at
    // What the sections' starts were worked out from (ChainAnimRow): the Revision, each section's Usable, the pose
    // taken's Hips and their turn
    bool ChainOk = false;
    unsigned ChainRevision = 0;
    std::vector<bool> ChainUsable;
    float ChainRoot[FloatsPerBone + 4] = {};
    double Time = 0.0;                       // the track time it was given last (it stays there with none given)
    bool TimeOk = false;
    bool Drives = false;                     // this frame: on with a section: its pose is the base (BaseOf), the
                                             // Pose window's clip waits
    bool Moving = false;                     // its time changed this frame
    bool LocalOk = false;
    float Local[MaxBones][FloatsPerBone];    // the row's pose this frame (the held bones)
  };

  // A keyframes file's clip when they were made over an Animation row (as a clip's file, or a game clip's key)
  const char* const AnimRowClipName = "timeline:animation-row";
  const double AnimJumpLook = 0.1;           // (2c.1.1) this much of what the row shows changing at once: a jump

  struct Held;
  // PoseAnimTrack.inl
  bool KeepAnimRow(Held& h);                 // KeepHeld, each frame (the game thread)
  void ClearAnimRow(Held& h);                // taken, let go: no sections, no steps, its time 0
  bool AnimDrives(Held const& h);            // its row's pose is the base this frame
  bool AnimRowOn(Held const& h);             // its row is on with a section (it drives from its next frame, if not yet)
  bool ClipLive(Held const& h);              // the Pose window's clip on and playing, and not waiting for the row
  void AnimRowOf(Held const& h, std::string const& name, pose_editor::TimelineRow& row);   // TimelineRows' row
  unsigned AddAnimRun(Held& h, std::shared_ptr<pose_clips::Clip const> const& clip, double at, int hips, double rate,
    int lengths, int faceFromClip, unsigned serial);   // a section of a clip read (0: not added)
  int AnimRowLines(Held const& h, std::vector<std::string>& out);   // the row as a keyframes file's anim lines (the
                                             // sections left out: their clip's key can't be written)
  bool AnimRowFromLines(Held& h, std::vector<std::string> const& lines, std::string& said);   // and back (one step,
                                             // none if it's the same; false: none in the file or understood, the row
                                             // left as it is)
  void KeepAnimReads();                      // Update, each frame: the next clip a row's sections wait for
  int AnimKeyRead(std::string const& key, bool game, std::shared_ptr<pose_clips::Clip const> const& clip,
    std::string const& error);               // a clip read for the rows by key (null: error says why); the shown
                                             // sections it went to
  void AskFileClip(Held const& h, std::wstring const& file);   // the Pose window's Clip tab: a file clicked
  void AskGameClip(Held const& h, std::shared_ptr<game_anims::Index const> const& list, uint32_t row);   // and its
                                             // Game animations tab: a clip clicked
  void KeepClipAsk();                        // Update, each frame: a clip asked for while another was read, read next
