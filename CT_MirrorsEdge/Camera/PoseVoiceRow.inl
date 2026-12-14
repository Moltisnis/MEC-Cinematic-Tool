// A held pose's Voices row: sections of sound files on the track's clock, the one playing in Held::Voice (g_Mutex)

  const double VoiceMinLength = pose_editor::VoiceMinLength;   // a section's shortest (s)
  const double VoiceMaxStart = 100000.0;     // a section's start within +- this (track s)

  // A section as the row keeps it
  struct VoiceRun
  {
    pose_editor::VoiceSpec Spec;             // (its File, SoundLength, Reading, Why and HasFace kept current here)
    VoicePlay Play;                          // its voice (an empty one while it's the one in Held::Voice)
    // Its player's sound when trimmed: the part it plays (made when its player opens, kept for that trim)
    std::shared_ptr<std::vector<short> const> Trimmed;
    std::shared_ptr<voice::Sound const> TrimmedOf;
    double TrimmedFrom = 0.0, TrimmedTo = 0.0;
    // The sound and trim its open player plays (an edit since: opened again)
    std::shared_ptr<voice::Sound const> PlayerOf;
    double PlayerFrom = 0.0, PlayerTo = 0.0;
  };

  struct VoiceRow
  {
    std::vector<VoiceRun> Sections;          // by start (the order sections starting together were added in)
    int Live = -1;                           // the one in Held::Voice now (-1: none: the Voice tab's own voice is there)
    VoicePlay Base;                          // the Voice tab's own voice while a section is in Held::Voice (else empty)
    bool On = true;                          // off: no section plays
    unsigned NextId = 1;
    unsigned Revision = 1;                   // changes with each change of its sections
  };

  struct Held;
  // PoseVoiceTrack.inl
  void KeepVoiceRow(Held& h);                // KeepHeld, each frame before KeepVoice (the game thread)
  void ParkVoices(Held& h);                  // the section in Held::Voice back in its row, the tab's own voice back
  void ClearVoiceRow(Held& h);               // taken, let go: no sections (their players closed, their readings
                                             // stopped), the tab's own voice in Held::Voice
  void VoiceSectionRead(Held& h, unsigned id, std::shared_ptr<voice::Sound const> const& sound,
    std::string const& error, std::string const& file);   // KeepVoiceLoad: a section's file read (null: error says why)
  void KeepVoiceReads();                     // Update, each frame: the next section waiting for its file's read
  void VoiceRowOf(Held const& h, std::string const& name, pose_editor::TimelineRow& row);   // TimelineRows' row
  VoicePlay const& TabVoice(Held const& h);  // the Voice tab's own voice (in Held::Voice, or waiting in the row)
  VoiceRun const* LiveSection(Held const& h);   // the section in Held::Voice (null: none)
  std::vector<VoiceSnap> SnapVoices(Held const& h);   // the sections as an Undo step keeps them
  void PutVoicesBack(Held& h, std::vector<VoiceSnap> const& snaps);   // and put back from one
  // the row as a keyframes file's anim lines (returns how many sections couldn't be written: their file's name),
  // and back (one Voices step when it changes; false: the file has no Voices row, or its lines weren't understood)
  int VoiceRowLines(Held const& h, std::vector<std::string>& out);
  bool VoiceRowFromLines(Held& h, std::vector<std::string> const& lines, std::string& said);
