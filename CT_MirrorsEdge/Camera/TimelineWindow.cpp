#include "TimelineWindow.h"
#include "TrackPlayer.h"
#include "PoseEditor.h"
#include "GameVoices.h"
#include "../Main.h"
#include "../Util/Util.h"
#include "../imgui/imgui.h"
#include "../imgui/imgui_internal.h"
#include "../Util/ImGuiEXT.h"
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

// See TimelineWindow.h. ImGui 1.61 here (its checks end the game when broken; the rules in the memory notes): no
// Push before a Begin with its Pop after it (every push here is popped before the next Begin or End); a drag's end
// is the mouse button's state, not a hover test; one draw list holds at most 65,535 vertices (the keys stop drawing
// at 60,000, and close ones are thinned); the right-click menu is opened at the window's own level.
namespace timeline
{
  namespace
  {
    const double MinSpan = 0.1;            // s shown across, at most zoomed in
    const double MaxSpan = 1100000.0;      // and out: a whole track (its last keyframe a million seconds at most)
    const double MaxLength = 1000000.0;    // (a longer one, typed in a camera's Properties, is shown to here)
    const unsigned long long PreviewHoldMs = 1000;
    const int SnapRates[] = { 0, 24, 25, 30, 50, 60 };
    const char* const SnapNames[] = { "Off", "24 a second", "25 a second", "30 a second", "50 a second",
      "60 a second" };
    const char* const MoveNames[Interpolation_Count] = { "Smooth", "Linear", "Ease in and out", "Hold" };

    // ---- The window's state (the render thread; the playhead's time and the preview's stamps are read by others)
    bool g_Open = false;
    std::atomic<double> g_Time{ 0.0 };                  // the playhead: s of the track's time
    std::atomic<unsigned long long> g_PreviewAt{ 0 };   // GetTickCount64 of the last frame it previewed (0: none)
    std::atomic<int> g_PreviewFrame{ -100 };            // ImGui's frame count then
    std::atomic<unsigned long long> g_HoldsKeysAt{ 0 }; // GetTickCount64 of the last frame it held the track's keys
    std::atomic<unsigned long long> g_DeleteHeldAt{ 0 }; // ... it held Delete (HoldsDeleteKey)
    std::atomic<unsigned long long> g_CtrlHeldAt{ 0 };   // ... it held Ctrl (HoldsCtrl)
    std::atomic<unsigned long long> g_CtrlUsedAt{ 0 };   // ... it held a Ctrl used here
    bool g_CtrlClaim = false;           // Ctrl taken here until let go (HoldsCtrl; the keys' claim: 300 ms unless used)
    bool g_CtrlWasDown = false;         // Ctrl down in the frame before
    bool g_CtrlClaimUsed = false;       // began on an edge or Ctrl used here since (else dropped after 300 ms)
    unsigned long long g_CtrlClaimAt = 0;   // when the claim began
    unsigned long long g_LastDrawnAt = 0;   // GetTickCount64 of the last frame drawn (the menu shown)
    double g_ViewStart = -0.5;                          // s at the keys' left edge
    double g_ViewSpan = 12.0;                           // s across
    bool g_ViewFitted = false;
    int g_Snap = 3;                                      // SnapRates' index (30 a second)
    bool g_Later = false;                                // dragged keyframes take the later ones with them

    // The selection: camera keyframes by index, of that track while it had that many (else none); as a map over the
    // keyframes too (g_Picked: the long loops look a key up there, not in the list)
    std::vector<int> g_Selected;
    int g_SelectedTrack = -1;
    int g_SelectedCount = -1;
    std::vector<char> g_Picked;

    // The rows of what else runs on the camera track's clock (read-only; under the camera's): the posed characters'
    // keyframes, their clips and voices (pose_editor::TimelineRows), the replay (CameraManager::TimelineReplay)
    std::vector<pose_editor::TimelineRow> g_PoseRows;
    ReplayRow g_Replay;
    // All the rows scroll as one list: the first row shown, the wheel's part of a row, where the bar's thumb is held
    int g_RowScroll = 0;
    float g_WheelRows = 0.f, g_ScrollGrab = 0.f;
    enum ShowRow { Show_None, Show_Cuts, Show_Looks, Show_Light };
    int g_ShowRow = Show_None;          // a row just added, to come in sight
    // Posed characters on the track's clock follow the playhead (PoseTrackTime): the window open, drawn last with its
    // track holding two keyframes or more; kept while the menu is hidden (it isn't drawn then; review 1). It holds
    // their time from the moment it opens (2a.1, the user's choice: "Timeline holds it"); closed, it gives none:
    // keyframes stay where they are, a clip or voice on the track's time goes back to its Start (no track playing)
    std::atomic<bool> g_PosesFollow{ false };
    // (2a.1, 2a.2) Kept at a time the playhead isn't at (g_KeptAt) until the playhead is moved: where a shot sequence
    // left them while this window followed, or where they were when the playhead was clamped into a shorter track
    // while it gave them its time (the user's "Keep them in place", 2a.2). g_KeptTrack: where that time goes back on
    // the playhead (PoseTrackTime, the game thread), once the track shown can show it: a sequence's first shot's on
    // its own track (its camera's places are that track's); a clamped playhead's on any track long enough
    // (KeptAnyTrack); a later shot's never (KeptNoTrack: it counts the shots before it, which no one ruler has).
    // Cleared by a move, a followed track, and the window closed or folded; it lasts while the window gives no time
    // (the camera off, its track under two keyframes)
    const int KeptNoTrack = -1, KeptAnyTrack = -2;
    std::atomic<bool> g_Kept{ false };
    std::atomic<double> g_KeptAt{ -1.0 };
    std::atomic<int> g_KeptTrack{ KeptNoTrack };
    // (2a.1) it gives posed characters its time now (it follows, the camera on, a row on the track's clock). Said
    // once a showing of the window (opened or unfolded), the first time that starts with no track playing, as they go
    // to the playhead then; never over a note of the window's own still shown (said once that one has gone)
    bool g_TakesPoses = false;
    bool g_TakeSaid = false, g_TakeToSay = false;
    // (2a.3) the ImGui frame the window last showed what's kept for posed characters, and its words (the offline tests
    // read them)
    int g_KeptCueFrame = -100;
    std::string g_KeptCueText;
    // (2a.1, 2a.2) the playhead's stores, whether posed characters follow (g_PosesFollow) and their hold, one at a
    // time: the game thread's PoseTrackTime (all of it), FollowTrackTime and SequencePlays; the render thread's moves,
    // its own stores, SetOpen and SetFollow. Held for a few atomic loads and stores only; the only calls inside it are
    // KeptWhy (atomic loads) and std::isfinite, both pure (the camera manager's lock may be held around it, never taken
    // inside it)
    std::mutex g_PlayheadMutex;
    // (1a.3) the track's keys let go by a click outside this window and its own popups (the right-click menu, the Snap
    // list), held again by a click on them: kept here, ImGui's own focus never changed
    // (1a.2's FocusWindow(NULL) could leave a navigation request with no window, and the next ItemAdd crashed); the
    // notes that had no room, for the canvas's tooltip
    bool g_KeysLetGo = false;
    std::string g_NotesInTip;

    // What the mouse holds
    enum Hold { Hold_None, Hold_Scrub, Hold_KeyPending, Hold_Keys, Hold_Marquee, Hold_Pan, Hold_ViewMove,
      Hold_ViewLeft, Hold_ViewRight, Hold_Section, Hold_Cut, Hold_Look, Hold_Light, Hold_Voice, Hold_Value };
    int g_Hold = Hold_None;
    ImVec2 g_Press;
    double g_PressTime = 0.0;           // the time under the press
    int g_PressKey = -1;                // the keyframe pressed (and whether Shift was held)
    bool g_PressShift = false;
    float g_GrabTime = 0.f;             // the key grabbed: its time at the press
    double g_PressViewStart = 0.0, g_PressViewSpan = 0.0;
    double g_PressWholeStart = 0.0, g_PressWholeEnd = 1.0;   // the view bar's ends at the press (held while dragged)
    double g_DragMove = 0.0;            // the move a key drag made (s)
    int g_DrawnFrame = -100;            // ImGui's frame count, and GetTickCount64, the last time the window was drawn
    unsigned long long g_DrawnAt = 0;

    // Undo / Redo: the track player's undo steps by serial, with what each did (those made elsewhere: SeeSteps)
    std::map<unsigned, std::string> g_Made;
    std::string g_Note;
    int g_FileBusy = -1;          // the file's Busy() at the last look
    unsigned long long g_NoteAt = 0;
    bool g_NoteDone = false;      // it says what was done (or only tells): never drawn over the rows
    bool g_NoteOver = false;      // it's drawn over the rows (no room under them): gone at the next click
    ImVec2 g_NoteOver0, g_NoteOver1;   // ... where: a click there does nothing else
    // Hover tips: off, the Timeline shows none (the offline tests turn them on)
    bool g_Tips = false;

    // The edited camera's Properties, a window of its own (it stays open while the camera is flown)
    bool g_CamProps = false, g_CamPropsFront = false, g_CamPropsTop = false;
    ImVec2 g_WinPos, g_WinSize;   // the Timeline's, the last frame it was drawn
    int g_NameClicked = -1, g_NameKey = -1;   // the camera whose name or row the last click was on, its keyframe there
    int g_PlusClicked = -1;       // the camera whose "+" the last click was on, the mouse still there (at g_PlusAt)
    ImVec2 g_PlusAt;
    bool g_PressOpens = false;    // a keyframe pressed twice: its Properties when let go with no drag

    // The right-click menu: asked for this frame, opened at the window's level; its choice, done next frame. Closed
    // when the track or its keyframes change under it.
    bool g_MenuAsked = false;
    int g_MenuKey = -1;
    int g_MenuTrack = -1, g_MenuCount = -1;
    int g_MenuSetMove = -1;
    bool g_MenuDelete = false;
    bool g_MenuPlayhead = false;

    // The last frame's places (the offline harness aims its clicks with them)
    struct Geometry
    {
      ImVec2 C0, C1, B0, B1;     // the canvas, the view's bar
      float K0 = 0.f, K1 = 0.f;  // the keys' area across
      float RowsTop = 0.f, RowHeight = 0.f;
      ImVec2 S0, S1, T0, T1;     // the rows' scroll bar, its thumb
    };
    Geometry g_Geo;

    // ---- (2c.1) The Animation rows (pose_editor's, one under each posed character): the sections picked, what the
    // mouse holds of one, their menus. Sections are edited through pose_editor's calls (each under the pose's own lock,
    // never inside the camera manager's); a drag works from its row as it was at the press (its revision: a change
    // from elsewhere ends it), one Undo step for the whole drag
    struct SecPick
    {
      int Held = 0;
      unsigned Id = 0;
      bool Voice = false;               // a section of its Voices row (their Ids are that row's own)
    };
    std::vector<SecPick> g_SecPicks;
    enum SecZone { Zone_None, Zone_Body, Zone_Start, Zone_End, Zone_EaseIn, Zone_EaseOut };
    int g_SecZone = Zone_None;          // what of the section the mouse holds (Hold_Section)
    bool g_SecRate = false;             // an edge held with Ctrl: the play rate
    bool g_SecFirstLoop = false;        // its start held with Shift: its first run's start (UE5's First Loop Start)
    unsigned long long g_KeysUsedAt = 0;     // GetTickCount64 of the window's last Delete of sections, Ctrl+Z, Ctrl+Y
    bool g_KeysKept = false;            // its Delete of sections, Undo or Redo the last thing done here (until a click)
    bool g_SecUnpick = false;           // Shift + a picked section's start: one less if let go with no drag
    unsigned long long g_LastEditAt = 0;     // the newest change made here (either kind; not an Undo or Redo)
    int g_SecRevealHeld = 0;            // a row whose Undo / Redo this window just did (its new top is older, not new)
    unsigned g_PropsRevision = 0;       // the row's revision after the Properties popup's own last change
    unsigned long long g_SecEditBefore = 0;   // g_LastEditAt before the held section's drag made its step (a step
                                              // dropped, taken back or come back where it began, isn't a change)
    unsigned long long g_CamEditBefore = 0;   // the same for a keyframe drag here
    std::string g_SplitLabel;           // the section menu's Split item as last drawn (the offline tests read it)
    std::vector<int> g_SeenRows;        // the Animation rows (their posed characters) met since the window was shown
    std::map<unsigned, std::string> g_SecPending;   // a file's Add asked for here, by its step's serial: made once read
    int g_PickNewestHeld = 0;           // a row whose newest section is picked next (just added)
    bool g_SecMoved = false;            // a body pressed: dragged yet
    bool g_SecShift = false;
    int g_SecHeld = 0;                  // its row's posed character
    unsigned g_SecId = 0;
    unsigned g_SecRevision = 0;         // the row's revision the drag works from (then after each of its own edits)
    double g_SecGrab = 0.0;             // the time held at the press (its start, an end, an ease's end)
    std::vector<pose_editor::AnimSpec> g_SecPressed;   // the row's sections at the press
    std::vector<pose_editor::AnimSpec> g_SecLast;      // as the drag last made them
    unsigned g_SecSerial = 0;           // the drag's Undo step (0: nothing changed yet)
    std::string g_SecDrag;              // what the drag shows by the mouse
    // Undo / Redo across the camera's keyframes and the Animation rows: when each step was made (or first seen at its
    // row's top), when this window undid it (the camera's and the rows' serials are counted apart); what the window's
    // section steps did
    unsigned long long g_EditCount = 0;
    std::map<unsigned, unsigned long long> g_MadeOrder, g_CamUndone, g_SecOrder, g_SecUndone;
    std::map<unsigned, std::string> g_SecMade;
    // The menus: a section's or its row's (Id 0), the "+" list, a section's properties
    bool g_SecMenuAsked = false;
    int g_SecMenuHeld = 0;
    bool g_KeysMenuAsked = false;   // a posed character's keyframes row's menu, for its HeldId
    int g_KeysMenuHeld = 0;
    unsigned g_SecMenuId = 0;
    bool g_AddAsked = false;
    int g_AddHeld = 0;
    std::vector<pose_editor::AnimChoice> g_AddChoices;
    bool g_PropsAsked = false;
    int g_PropsHeld = 0;
    unsigned g_PropsId = 0;
    bool g_PropsStepped = false;        // a property's change made a step while its widget is held: the widget's
                                        // further changes (a slider dragged, a number typed) go in that step
    const size_t MaxOrders = 4096;      // (the maps above kept to this many, the oldest serials forgotten first)

    // ---- An Animation row's lanes (opened by its arrow): a value of each section, under the row
    enum Lane { Lane_Row, Lane_Travel, Lane_Weight, Lane_Rate, Lane_Eases, Lane_Count };
    const char* const LaneNames[Lane_Count] = { "", "Travel", "Weight", "Play rate", "Eases" };
    struct Extra
    {
      int Pose = -1;                    // g_PoseRows' index (-1: the replay, a camera's or the cuts')
      int Lane = Lane_Row;
      int Camera = -1;                  // another camera's row: its track
      bool Cuts = false;                // the Camera cuts row
      bool Looks = false;               // the Looks row
      int LookLayer = -1;               // (Looks) a layer under it: its section (-1: the row itself)
      int Light = -1;                   // a Timeline light's row (its index), or one of its lanes
      int LightLane = 0;                // (LightLane: 0 its row)
    };
    std::vector<int> g_LanesOpen;       // the posed characters whose Animation row has its lanes open
    int g_PropsOnly = Lane_Row;         // the Properties popup shows one lane's values (Lane_Row: all of them)
    // The "+" list: its tab (0 Custom animations, 1 Game animations) and the game list's search, group and greyed tick
    int g_AddTab = 0;
    char g_AddFilter[96] = "";
    int g_AddGroup = 0;
    bool g_AddGrey = false;
    std::string g_AddWhy;               // why a game animation picked wasn't added (said in the list)
    std::string g_ListDetail;           // what the list's row last under the mouse is, shown under it

    // ---- The Voices rows (pose_editor's, under a posed character's Animation row once it has a voice section):
    // a section held (moved, trimmed) works from its row as it was at the press, one Undo step for the whole drag; the
    // steps are on the character's Animation row's Undo, so the toolbar's Undo takes them as that row's
    enum VoiceZone { VZone_None, VZone_Body, VZone_Start, VZone_End };
    int g_VoiceZone = VZone_None;
    bool g_VoiceMoved = false, g_VoiceShift = false;
    int g_VoiceHeld = 0;
    unsigned g_VoiceId = 0;
    unsigned g_VoiceRevision = 0;
    double g_VoiceGrab = 0.0;
    std::vector<pose_editor::VoiceSpec> g_VoicePressed, g_VoiceLast;
    unsigned g_VoiceSerial = 0;
    unsigned long long g_VoiceEditBefore = 0;
    std::string g_VoiceDrag;
    bool g_VoiceMenuAsked = false;
    int g_VoiceMenuHeld = 0;
    unsigned g_VoiceMenuId = 0;
    bool g_VoicePropsAsked = false;
    int g_VoicePropsHeld = 0;
    unsigned g_VoicePropsId = 0;
    bool g_VoicePropsStepped = false;
    unsigned g_VoicePropsRevision = 0;
    std::vector<std::string> g_VoiceFiles;   // the "+" list's Voices tab (read when it opens)
    bool g_VoiceGame = false;                // that tab shows the game's own lines (GameVoices.h), else your files
    char g_VoiceFilter[96] = "";             // the game lines' search
    std::shared_ptr<game_voices::List const> g_VoiceList;   // the list g_VoiceShown was found in, and for which words
    std::string g_VoiceShownFor;
    std::vector<uint32_t> g_VoiceShown;
    pose_editor::VoiceKinds g_VoiceKinds;
    SecPick g_PickNewestVoice;               // a voice section just added: picked next
    unsigned g_Clicks = 0;                   // clicks seen here (a line made later is picked only with none since)

    // ---- Several cameras on the Timeline's one clock, and the Camera cuts row (which camera is seen when)
    struct CutDrag
    {
      int Index = -1;                       // the cut whose start is held (the cuts' count: their end)
      TrackPlayer::CutsState Pressed, Now;  // the cuts at the press, and as the drag makes them
      double Grab = 0.0;                    // the time held at the press
      bool Moved = false;
    };
    CutDrag g_CutDrag;
    bool g_AddMenuAsked = false;            // the toolbar's Add
    bool g_CutMenuAsked = false;
    int g_CutMenu = -1;                     // the cut its menu is for (-1: the row's)
    TrackPlayer::CutsState g_CutMenuCuts;   // the cuts it was opened on (it closes when they change)
    bool g_CutAddAsked = false;             // the row's "+": a camera's cut (the first from 0 s, else at the playhead)
    int g_CameraExtras = 0;                 // the other rows before the pose rows (cuts, cameras, looks, lights)

    // ---- The Looks row (Looks.h): a drag is previewed while held and set as one step when let go
    enum LookZone { Look_None, Look_Body, Look_Start, Look_End, Look_EaseIn, Look_EaseOut };
    struct LookDrag
    {
      int Index = -1, Zone = Look_None;
      TrackPlayer::LooksState Pressed, Now;
      double Grab = 0.0;                     // the time held at the press
      bool Moved = false;
    };
    LookDrag g_LookDrag;
    bool g_LookLayersOpen = true;            // the row's layers shown under it (folded: its sections on the row)
    bool g_LookMenuAsked = false;
    int g_LookMenu = -1;                     // the section its menu is for (-1: the row's)
    TrackPlayer::LooksState g_LookMenuLooks; // the row it was opened on (it closes when the row changes)
    bool g_LookPropsAsked = false;
    int g_LookProps = -1;                    // the section Properties edits
    int g_LookPropsFrame = -1;               // the frame it was opened in (the row read before it may be older)
    TrackPlayer::LooksState g_LookPropsSeen; // the row as last set here (changed elsewhere: it closes)
    TrackPlayer::LooksState g_LookPropsNow;  // as edited (set when no value is held)
    int g_CutsSetFrame = -100;              // the frame this window last changed the cuts in

    // ---- The Timeline's lights (TimelineLights.h): a row each, its lanes, a key's drag set as one step when let go
    // (the height fog's lanes after the lights')
    enum LightLane { LLane_Row, LLane_Brightness, LLane_Color, LLane_Radius, LLane_Size, LLane_Cone, LLane_Soft,
      LLane_Shadow, LLane_Switches, LLane_X, LLane_Y, LLane_Z, LLane_Turn, LLane_Tilt, LLane_FogDensity,
      LLane_FogFalloff, LLane_FogHeight, LLane_FogColor, LLane_FogOpacity, LLane_FogStart, LLane_FogCutoff,
      LLane_Fog2Density, LLane_Fog2Falloff, LLane_Fog2Height, LLane_SunExponent, LLane_SunStart, LLane_SunColor,
      LLane_VolDistribution, LLane_VolAlbedo, LLane_VolEmissive, LLane_VolExtinction, LLane_VolDistance,
      LLane_VolAmbient, LLane_VolSun, LLane_VolLamp, LLane_Count };
    // (short enough for the names column; the long ones in the lane's tip)
    const char* const LightLaneNames[LLane_Count] = { "", "Brightness", "Color", "Light radius", "Size", "Cone width",
      "Soft edge", "Shadow", "Switches", "Position X", "Position Y", "Position Z", "Turn", "Tilt", "Density", "Falloff",
      "Height", "Color", "Max opacity", "Start", "Cutoff", "2nd density", "2nd falloff", "2nd height", "Sun power",
      "Sun start", "Sun color", "Distribution", "Albedo", "Emissive", "Extinction", "Vol distance", "Vol ambient",
      "Vol sun", "Vol lamps" };
    const char* const LightLaneLongNames[LLane_Count] = { "", "Brightness", "Color", "Light radius", "Size", "Cone width",
      "Soft edge", "Shadow strength", "On, shadows, shape", "Position X", "Position Y", "Position Z", "Turn", "Tilt",
      "Fog density", "Fog height falloff", "Fog height", "Fog inscattering color", "Fog max opacity",
      "Start distance", "Fog cutoff distance", "Second fog density", "Second fog height falloff",
      "Second fog height offset", "Directional inscattering exponent", "Directional inscattering start distance",
      "Directional inscattering color", "Volumetric scattering distribution", "Volumetric albedo",
      "Volumetric emissive", "Volumetric extinction scale", "Volumetric view distance",
      "Volumetric scattering of the inscattering color", "Volumetric scattering of the sun",
      "Volumetric scattering of the game's lamps" };
    struct LightDrag
    {
      int Light = -1, Key = -1, NowKey = -1;   // (NowKey: the held key's index in Now)
      TrackPlayer::LightsState Pressed, Now;
      double Grab = 0.0;                     // the key's time at the press
      bool Moved = false;
    };
    LightDrag g_LightDrag;
    std::vector<int> g_LightLanesOpen;       // the lights (by id) whose lanes are open
    bool g_LightMenuAsked = false;
    int g_LightMenu = -1, g_LightMenuKey = -1;        // the light its menu is for, and its key (-1: the row's)
    TrackPlayer::LightsState g_LightMenuSeen;         // the lights it was opened on (it closes when they change)
    bool g_LightPropsAsked = false;
    int g_LightProps = -1, g_LightPropsKey = -1;      // the light and key Properties edits
    int g_LightPropsFrame = -1;
    TrackPlayer::LightsState g_LightPropsSeen;        // as last set here (changed elsewhere: it closes)
    TrackPlayer::LightsState g_LightPropsNow;         // as edited (set when no value is held)

    // ---- The value boxes by the rows' names: the edited camera's values and an open light's, at the playhead; dragged
    // sideways or typed in (a click), set on the key there, else on one put in there
    struct ValueBox
    {
      int Light = 0, Row = -1;          // the light's Uid (0: the edited camera), its TimelineChannel or LightLane
      ImVec2 P0, P1;
      float Value = 0.f;
      bool Has = false;                 // a number there (a light's color or switches: none)
    };
    std::vector<ValueBox> g_Boxes;      // as drawn last, top to bottom
    TrackPlayer::TimelineValues g_Values;
    struct ValueEdit
    {
      int Light = 0, Row = -1, Track = -1;
      double Time = 0.0;
      double Raw = 0.0;                 // as dragged, not rounded
      float Start = 0.f, Last = 0.f;    // at the press; the last one set
      float Turn[3] = { 0.f, 0.f, 0.f };   // the camera's pitch, yaw and roll at the press
      unsigned Step = 0;                // its undo step, once made
      int Key = -1;
      bool Moved = false, Added = false;
      std::string Name;                 // the camera a keyframe was put in
      unsigned long long EditBefore = 0;   // g_LastEditAt before its step
      bool Shown = false;               // View: the free camera and the game's clock before its first change showed
      Camera View;
      TrackPlayer::LightsState Pressed, Now;
    };
    ValueEdit g_Value;                  // the one held (Hold_Value)
    struct ValueTyping
    {
      bool On = false, Seen = false;    // (Seen: the field has taken the keyboard)
      int Frames = 0;
      ValueEdit At;
      char Text[32] = "", Was[32] = "";
    };
    ValueTyping g_Typing;
    int g_KeyPutIn = -1;                // the frame a value's change last put a keyframe in
    int g_TypeNextLight = 0, g_TypeNextRow = -1;      // Tab: the box typed in next (-1: none)
    int g_TypeNextStep = 0;                           // ... looked for after (1) or before (-1) that one (0: found)
    // The camera edited: its position and turn lanes shown (switched at a frame's start: its keys read with them)
    bool g_CameraLanesOpen = false, g_CameraLanesSwitch = false;
    bool g_CamMenuAsked = false;
    int g_CamMenuTrack = -1;                 // the camera its menu is for, its name, and how many there were
    std::string g_CamMenuName;
    size_t g_CamMenuCount = 0;
    double g_GoToKeyAt = -1.0;               // a keyframe added away from the playhead: the playhead there next frame

    bool LanesOpen(int held)
    {
      return std::find(g_LanesOpen.begin(), g_LanesOpen.end(), held) != g_LanesOpen.end();
    }

    template <typename T> void Bound(std::map<unsigned, T>& m)
    {
      while (m.size() > MaxOrders)
        m.erase(m.begin());
    }

    void Say(std::string const& text)
    {
      // (at most 400 bytes, cut at a letter's start: the notes stay within the draw list's vertices)
      size_t n = text.size();
      if (n > 400)
      {
        n = 397;
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80)
          --n;
      }
      g_Note = n < text.size() ? text.substr(0, n) + "..." : text;
      g_NoteAt = GetTickCount64();
      g_NoteDone = false;
    }

    void Done(std::string const& text)
    {
      Say(text);
      g_NoteDone = true;
    }

    void Tip(char const* text)
    {
      if (g_Tips)
        ImGui::ItemTooltip(text);
    }

    // Ctrl down, read as Shift is (io.KeyCtrl follows GetKeyState, which this thread may not)
    bool CtrlDown()
    {
      return ImGui::GetIO().KeyCtrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    }

    bool ShiftDown()
    {
      return ImGui::GetIO().KeyShift || (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    }

    bool AltDown()
    {
      return ImGui::GetIO().KeyAlt || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    }

    void Journal(unsigned serial, char const* what)
    {
      if (serial != 0)
      {
        g_Made[serial] = what;
        g_MadeOrder[serial] = ++g_EditCount;   // (2c.1)
        g_LastEditAt = g_EditCount;
        Bound(g_MadeOrder);
      }
    }

    // What the window sees of the camera track (copied under the camera manager's lock)
    struct View
    {
      bool CameraOn = false, Playing = false, Paused = false, Sequence = false;
      int Track = -1;
      std::string Name;
      std::vector<TrackPlayer::TimelineKey> Keys;
      double Time = 0.0;          // the track's time while it plays (the cuts' clock while they play)
      double Length = 0.0;        // the Timeline's (the cuts' end too, with them on)
      double TrackLength = 0.0;   // the selected track's own
      bool LockFov = false, LockTime = false, LockSpeed = false, LockShake = false, LockBlur = false;
      bool Dragging = false;
      std::vector<unsigned> Undo, Redo;   // the player's undo steps' serials, oldest first
      std::vector<TrackPlayer::TimelineCamera> Cameras;   // every track
      TrackPlayer::CutsState Cuts;
      bool CutsPlaying = false;
      TrackPlayer::LooksState Looks;
      TrackPlayer::LightsState Lights;
      TrackPlayer::FileState File;   // Save / Load's state
    };

    // Steps made, undone or redone elsewhere (a camera's Properties, the track's keys, a dot dragged on the drawn path,
    // a file loaded) take their place in the window's Undo and Redo as they're seen
    void SeeSteps(View const& v)
    {
      auto order = [](std::map<unsigned, unsigned long long> const& m, unsigned serial)
      {
        auto at = m.find(serial);
        return at == m.end() ? 0ull : at->second;
      };
      for (unsigned serial : v.Undo)
      {
        unsigned long long made = order(g_MadeOrder, serial), undone = order(g_CamUndone, serial);
        if (made > undone)
          continue;
        g_MadeOrder[serial] = ++g_EditCount;
        if (made == 0 && undone == 0)
          g_LastEditAt = g_EditCount;   // (a change; else one redone)
        g_Made.emplace(serial, "the last change");
      }
      for (unsigned serial : v.Redo)
        if (order(g_CamUndone, serial) <= order(g_MadeOrder, serial))
        {
          g_CamUndone[serial] = ++g_EditCount;
          g_Made.emplace(serial, "the last change");
        }
      Bound(g_MadeOrder);
      Bound(g_CamUndone);
      Bound(g_Made);
    }

    void Look(TrackPlayer& player, bool cameraOn, View& v)
    {
      // a load's answer taken first (its tracks are then this frame's); a save or load that ends said in the note
      bool fileWasBusy = g_FileBusy >= 0 || track_files::Busy() >= 0;
      player.TimelineFileState(v.File);
      g_FileBusy = v.File.Busy;
      if (fileWasBusy && v.File.Busy < 0 && !v.File.Note.empty())
        Say(v.File.Note);
      v.CameraOn = cameraOn;
      v.Playing = player.IsPlaying();
      v.Paused = player.IsPaused();
      v.Sequence = player.IsSequencePlaying();
      v.Track = player.GetSelectedTrackIndex();
      v.Name = player.GetTrackName();
      player.TimelineKeys(v.Keys, g_CameraLanesOpen);
      v.CutsPlaying = player.IsCutsPlaying();
      v.Time = v.CutsPlaying ? player.GetSequenceTime() : player.GetPlaybackTime();
      v.Length = v.CutsPlaying ? player.GetCutsEnd() : player.GetTimelineLength();   // (steady over the cuts)
      v.TrackLength = player.GetTrackLength();
      player.TimelineCameras(v.Cameras);
      player.TimelineCuts(v.Cuts);
      player.TimelineLooks(v.Looks);
      player.TimelineLights(v.Lights);
      v.LockFov = player.IsFovLocked();
      v.LockTime = player.IsTimeOfDayLocked();
      v.LockSpeed = player.IsGameSpeedLocked();
      v.LockShake = player.IsShakeLocked();
      v.LockBlur = player.IsMotionBlurLocked();
      v.Dragging = player.TimelineDragging();
      player.UndoSerials(v.Undo, v.Redo);
      // (a drag's step, once made: kept as the window's at once, as the drag may end by itself)
      Journal(player.TimelineDragSerial(), "Move keyframes");
    }

    // What this frame asks of the track player (done in one call under its lock), with the track as it was seen: the
    // edits are refused if it changed between the two (a hotkey on the game thread)
    struct Ask
    {
      int Track = -1, Count = -1;
      bool Seek = false;
      double SeekTo = 0.0;
      bool Play = false, Stop = false, Pause = false;
      bool DragBegin = false;
      std::vector<int> DragKeys;
      bool DragTo = false;
      double DragMove = 0.0;
      bool DragEnd = false, DragCancel = false;
      int SetMove = -1;
      bool Delete = false;
      std::vector<int> EditKeys;
      unsigned Undo = 0, Redo = 0;   // the step's serial
      int SelectTrack = -1;          // another camera made the one edited
      int File = -1;                 // track_files::Kind_* asked
      bool FileCharactersOnly = false;
    };

    std::string MadeWhat(unsigned serial)
    {
      auto at = g_Made.find(serial);
      return at == g_Made.end() ? std::string("the change") : at->second;
    }

    bool SameCuts(TrackPlayer::CutsState const& a, TrackPlayer::CutsState const& b);

    void Apply(TrackPlayer& player, bool cameraOn, Ask const& a)
    {
      bool same = player.GetSelectedTrackIndex() == a.Track && player.GetNodeCount() == a.Count;
      const char* changed = "The track changed just then (a key, or its Properties): nothing was done.";
      if (a.DragCancel)
      {
        player.TimelineDragCancel();
        g_LastEditAt = g_CamEditBefore;   // (2c.1: taken back: no change)
      }
      if (a.DragBegin)
      {
        g_CamEditBefore = g_LastEditAt;   // (2c.1)
        if (!same)
          Say(changed);
        else if (!player.TimelineDragBegin(a.DragKeys, g_Later))
        {
          if (player.IsPlaying())
            Say("Stop the track to move keyframes.");
          else
            Say("The first keyframe stays at 0 s (the track starts with it): drag the others.");
        }
        g_DragMove = 0.0;
      }
      if (a.DragTo && player.TimelineDragging())
        g_DragMove = player.TimelineDragTo(a.DragMove);
      if (a.DragEnd)
      {
        unsigned made = player.TimelineDragEnd();
        if (made == 0)
          g_LastEditAt = g_CamEditBefore;   // (2c.1: it changed nothing: no change)
        Journal(made, "Move keyframes");
      }
      if (a.SetMove >= 0)
      {
        if (player.IsPlaying())
          Say("Stop the track to change its keyframes.");
        else if (!same)
          Say(changed);
        else
          Journal(player.TimelineSetMove(a.EditKeys, a.SetMove), "Change how keyframes move");
      }
      if (a.Delete)
      {
        if (player.IsPlaying())
          Say("Stop the track to delete keyframes.");
        else if (!same)
          Say(changed);
        else
        {
          bool first = std::find(a.EditKeys.begin(), a.EditKeys.end(), 0) != a.EditKeys.end();
          Journal(player.TimelineDelete(a.EditKeys), "Delete keyframes");
          if (first)
            Say("The first keyframe isn't deleted here (the track's other keyframes would all move earlier): the "
              "camera's Properties delete it.");
          g_Selected.clear();
        }
      }
      TrackPlayer::CutsState cutsBefore;
      if (a.Undo != 0 || a.Redo != 0)
        player.TimelineCuts(cutsBefore);
      if (a.Undo != 0)
      {
        if (player.IsPlaying())
          Say("Stop the track to undo.");
        else if (player.UndoIfTop(a.Undo))
        {
          g_CamUndone[a.Undo] = ++g_EditCount;   // (2c.1)
          Bound(g_CamUndone);
          Done("Undone: " + MadeWhat(a.Undo) + ".");
          g_Selected.clear();
        }
        else
          Say("Not undone: the track changed just then.");
      }
      if (a.Redo != 0)
      {
        if (player.IsPlaying())
          Say("Stop the track to redo.");
        else if (player.RedoIfTop(a.Redo))
        {
          g_MadeOrder[a.Redo] = ++g_EditCount;   // (2c.1: the newest again)
          Bound(g_MadeOrder);
          Done("Redone: " + MadeWhat(a.Redo) + ".");
          g_Selected.clear();
        }
        else
          Say("Not redone: the track changed just then.");
      }
      if (a.Undo != 0 || a.Redo != 0)
      {
        TrackPlayer::CutsState cutsAfter;
        player.TimelineCuts(cutsAfter);
        if (!SameCuts(cutsBefore, cutsAfter))
          g_CutsSetFrame = ImGui::GetFrameCount();   // (the cut's camera at the playhead edited next frame)
      }
      if (a.SelectTrack >= 0 && a.SelectTrack != player.GetSelectedTrackIndex() &&
        !player.TimelineSelectTrack(a.SelectTrack))
        Say(player.IsPlaying() ? "Stop the track to edit another camera." : "That camera is gone.");
      if (a.Stop && player.IsPlaying())
        player.Stop();
      // (only into a track still playing, and not a shot sequence: its playhead isn't this one)
      if (a.Seek && player.IsPlaying() && !player.IsSequencePlaying())
        player.Seek(a.SeekTo);
      // (the camera still on: its key, on the tools' own thread, may have turned it off since the first look)
      if (a.Play && cameraOn && !player.IsPlaying())
      {
        // With the camera cuts on: they play from the playhead
        TrackPlayer::CutsState cuts;
        player.TimelineCuts(cuts);
        std::string why;
        if (cuts.Row && cuts.On && !cuts.Cuts.empty())
        {
          if (!player.PlayCuts(a.SeekTo, why))
            Say("The camera cuts can't play: " + why + ".");
        }
        else
        {
          // From the playhead: Seek starts a stopped track there, paused; then it carries on
          player.Seek(a.SeekTo);
          if (player.IsPaused())
            player.TogglePause();
        }
      }
      if (a.Pause && player.IsPlaying())
        player.TogglePause();
      if (a.File >= 0 && !player.TimelineAskFile(a.File, a.FileCharactersOnly))
      {
        TrackPlayer::FileState state;
        player.TimelineFileState(state);
        Say(state.Note);
      }
      else if (a.File >= 0 && !player.TimelineSaveWhy().empty())
        Say(player.TimelineSaveWhy());
    }

    template <typename F> void WithPlayer(F&& f)
    {
      g_mainHandle->GetCameraManager()->WithTrackPlayer(f);
    }

    // ---- The camera cuts' helpers

    // The same cuts, to the bit (the track player refuses -0 as a change of +0)
    bool SameCuts(TrackPlayer::CutsState const& a, TrackPlayer::CutsState const& b)
    {
      if (a.Row != b.Row || a.On != b.On || a.Cuts.size() != b.Cuts.size() || memcmp(&a.End, &b.End, sizeof(float)))
        return false;
      for (size_t k = 0; k < a.Cuts.size(); ++k)
        if (a.Cuts[k].Track != b.Cuts[k].Track || memcmp(&a.Cuts[k].Start, &b.Cuts[k].Start, sizeof(float)))
          return false;
      return true;
    }

    // Whether the track player takes these cuts as they are (SanitizeCuts changes nothing in them)
    bool CutsValid(TrackPlayer::CutsState const& c, int tracks)
    {
      TrackPlayer::CutsState checked = c;
      track_files::Notes notes;
      track_files::SanitizeCuts(checked.Row, checked.On, checked.Cuts, checked.End, tracks, notes);
      return notes.CutsFixed == 0 && SameCuts(checked, c);
    }

    // The cut seen at a time: its index (before the first, the first; past the end, the last; -1: no cuts)
    int CutSeenAt(TrackPlayer::CutsState const& c, double t)
    {
      if (c.Cuts.empty())
        return -1;
      auto after = std::upper_bound(c.Cuts.begin(), c.Cuts.end(), t,
        [](double time, track_files::Cut const& cut) { return time < (double)cut.Start; });
      int k = (int)(after - c.Cuts.begin()) - 1;
      return k < 0 ? 0 : k;
    }

    double CutEnd(TrackPlayer::CutsState const& c, size_t k)
    {
      return k + 1 < c.Cuts.size() ? (double)c.Cuts[k + 1].Start : (double)c.End;
    }

    // A cut's start (index under the cuts' count) or the cuts' end (index = their count) put at t: kept MinCutGap from
    // the ones beside it as SanitizeCuts counts it (in floats), at 0 s or later, +0 (never -0)
    float CutPlace(TrackPlayer::CutsState const& c, int index, double t)
    {
      int n = (int)c.Cuts.size();
      float gap = track_files::MinCutGap;
      float low = index == 0 ? 0.f : c.Cuts[(size_t)index - 1].Start + gap;
      float next = index >= n ? track_files::MaxTime : index + 1 < n ? c.Cuts[(size_t)index + 1].Start : c.End;
      double high = index >= n ? (double)next : (double)next - (double)gap;
      double want = std::isfinite(t) ? t : 0.0;
      float s = (float)(want < (double)low ? (double)low : (want > high ? high : want));
      // (the one after it, or the end, at least MinCutGap after it in floats: a few steps of the last bit at most)
      for (int step = 0; index < n && s > low && s + gap > next && step < 64; ++step)
        s = std::nextafter(s, -FLT_MAX);
      if (s < low)
        s = low;
      if (s == 0.f)
        s = 0.f;   // (-0 as +0)
      return s;
    }

    // Adds a cut of track at the playhead (the first from 0 s); false, with why, where it can't go
    bool CutAdded(TrackPlayer::CutsState const& c, int track, double at, double cameraLength, int tracks,
      TrackPlayer::CutsState& next, std::string& why)
    {
      next = c;
      next.Row = true;
      track_files::Cut cut;
      cut.Track = track;
      if (c.Cuts.size() >= (size_t)track_files::MaxCuts)
      {
        why = "The Timeline holds 1000 camera cuts at most.";
        return false;
      }
      if (c.Cuts.empty())
      {
        next.Cuts.assign(1, cut);
        next.End = CutPlace(next, 1, (std::max)(cameraLength, 1.0));
      }
      else
      {
        double t = std::isfinite(at) && at > 0.0 ? at : 0.0;
        cut.Start = (float)t;
        if (cut.Start == 0.f)
          cut.Start = 0.f;
        if (t >= (double)c.End)
        {
          next.Cuts.push_back(cut);
          next.End = (float)(std::min)(t + (std::max)(cameraLength - t, 1.0), (double)track_files::MaxTime);
        }
        else
          next.Cuts.insert(std::upper_bound(next.Cuts.begin(), next.Cuts.end(), cut.Start,
            [](float time, track_files::Cut const& each) { return time < each.Start; }), cut);
      }
      if (!CutsValid(next, tracks))
      {
        why = "A cut can't go there: it would be within 0.1 s of another cut's start or the cuts' end. Move the "
          "playhead.";
        return false;
      }
      return true;
    }

    // The cuts set (seen: as read; a change since then refuses it): one step of the track player's, said by the
    // toolbar's Undo. Said why not when refused
    bool SetCutsNow(TrackPlayer::CutsState const& seen, TrackPlayer::CutsState const& next, char const* what)
    {
      unsigned serial = 0;
      bool playing = false, changed = false;
      WithPlayer([&](TrackPlayer& player, bool)
      {
        TrackPlayer::CutsState now;
        player.TimelineCuts(now);
        playing = player.IsPlaying();
        changed = !SameCuts(now, seen);
        if (!playing && !changed)
          serial = player.TimelineSetCuts(next);
      });
      if (playing)
        Say("Stop the track to change the camera cuts.");
      else if (changed)
        Say("The camera cuts changed just then (a camera deleted, or a file loaded): nothing was done.");
      else if (serial == 0)
        Say("The camera cuts weren't changed (as they were, a cut within 0.1 s of another, or a keyframe drag going "
          "on).");
      else
        g_CutsSetFrame = ImGui::GetFrameCount();
      Journal(serial, what);
      return serial != 0;
    }

    // ---- The Looks row's helpers
    bool SameLooks(TrackPlayer::LooksState const& a, TrackPlayer::LooksState const& b)
    {
      return a.Row == b.Row && a.On == b.On && looks::SameSections(a.Sections, b.Sections);
    }

    // The looks set as one Undo step, the preview let go (refused, said, when they changed since seen)
    bool SetLooksNow(TrackPlayer::LooksState const& seen, TrackPlayer::LooksState const& next, char const* what)
    {
      unsigned serial = 0;
      bool playing = false, changed = false;
      WithPlayer([&](TrackPlayer& player, bool)
      {
        TrackPlayer::LooksState now;
        player.TimelineLooks(now);
        playing = player.IsPlaying();
        changed = !SameLooks(now, seen);
        if (!playing && !changed)
          serial = player.TimelineSetLooks(next);
        player.TimelineLooksPreview(nullptr);
      });
      if (playing)
        Say("Stop the track to change the looks.");
      else if (changed)
        Say("The looks changed just then (an Undo, or a file loaded): nothing was done.");
      else if (serial == 0)
        Say("The looks weren't changed (as they were, or a keyframe drag going on).");
      Journal(serial, what);
      return serial != 0;
    }

    void PreviewLooks(TrackPlayer::LooksState const* state)
    {
      WithPlayer([&](TrackPlayer& player, bool) { player.TimelineLooksPreview(state); });
    }

    // A new section at a time: 5 s, its eases 0.5 s; no values yet (its Properties pick the effects)
    looks::Section NewLook(double t)
    {
      looks::Section s;
      s.Start = (float)(std::max)(0.0, (std::min)(t, (double)looks::MaxTime));
      if (s.Start == 0.f)
        s.Start = 0.f;
      s.Length = 5.f;
      s.EaseIn = s.EaseOut = 0.5f;
      return s;
    }

    void OpenLookProps(TrackPlayer::LooksState const& seen, int k)
    {
      g_LookPropsAsked = true;
      g_LookProps = k;
      g_LookPropsFrame = ImGui::GetFrameCount();
      g_LookPropsSeen = seen;
      g_LookPropsNow = seen;
    }

    // "+": a new section at a time, on a layer of its own on top (its Properties open, to pick its effects)
    void AddLookAt(TrackPlayer::LooksState const& seen, double t)
    {
      if ((int)seen.Sections.size() >= looks::MaxSections)
      {
        Say("The Looks row holds 1000 sections at most.");
        return;
      }
      TrackPlayer::LooksState next = seen;
      next.Sections.push_back(NewLook(t));
      if (SetLooksNow(seen, next, "Add a look section"))
      {
        OpenLookProps(next, (int)next.Sections.size() - 1);
        Done("Added a look on a layer of its own, on top: tick the effects it changes in its Properties (open). The "
          "upper layer wins where looks overlap; its menu moves it up or down.");
      }
    }

    // A section's effects by name (its weight when under 1)
    std::string LookName(looks::Section const& s)
    {
      std::string name;
      for (int e = 0; e < looks::EffectCount; ++e)
        if (looks::ChangesEffect(s, e))
          name += (name.empty() ? "" : ", ") + std::string(looks::Effects[e].Label);
      if (name.empty())
        name = "(no effects yet)";
      if (s.Weight < 1.f)
      {
        char weight[32];
        _snprintf_s(weight, sizeof(weight), _TRUNCATE, " (%.0f %%)", (double)s.Weight * 100.0);
        name += weight;
      }
      return name;
    }

    // A field's value now (VISUALS' under the looks), else its default: false when it's the default
    bool LookValueNow(int field, float out[3])
    {
      if (g_mainHandle->GetVisualsManager()->ReadLookNow(field, out))
        return true;
      for (int i = 0; i < 3; ++i)
        out[i] = i < looks::Fields[field].Floats ? looks::Fields[field].Default[i] : 0.f;
      return false;
    }

    // A look value's widget, as VISUALS draws its fields (three linked values as their mean)
    void LookValueWidget(looks::Value& value)
    {
      looks::Field const& d = looks::Fields[value.Field];
      float* x = value.V;
      if (d.Ui == looks::UiLinked)
      {
        float mean = (x[0] + x[1] + x[2]) / 3.f, was = mean;
        if (ImGui::DragFloat(d.Label, &mean, d.Speed, d.Min, d.Max, "%.3f"))
          for (int i = 0; i < 3; ++i)
            x[i] = (std::max)(d.Min, (std::min)(d.Max, x[i] + mean - was));
      }
      else if (d.Ui == looks::UiColor)
        ImGui::ColorEdit3(d.Label, x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_NoTooltip);
      else if (d.Floats == 1)
        ImGui::DragFloat(d.Label, x, d.Speed, d.Min, d.Max, "%.3f");
      else if (d.Floats == 2)
        ImGui::DragFloat2(d.Label, x, d.Speed, d.Min, d.Max, "%.3f");
      else
        ImGui::DragFloat3(d.Label, x, d.Speed, d.Min, d.Max, "%.3f");
    }

    // A look section's Properties' edit set as one step (its section brought into the rules; its layer stays)
    void SetLookProps()
    {
      int k = g_LookProps;
      if (k < 0 || k >= (int)g_LookPropsNow.Sections.size() || SameLooks(g_LookPropsNow, g_LookPropsSeen))
        return;
      TrackPlayer::LooksState next = g_LookPropsNow;
      looks::SanitizeSection(next.Sections[(size_t)k]);
      if (SameLooks(next, g_LookPropsSeen))
        PreviewLooks(nullptr);
      else if (SetLooksNow(g_LookPropsSeen, next, "Change a look section"))
        g_LookPropsSeen = next;
      g_LookPropsNow = g_LookPropsSeen;
    }

    // ---- The lights' helpers
    bool SameLightsState(TrackPlayer::LightsState const& a, TrackPlayer::LightsState const& b)
    {
      return tl_lights::SameLights(a.Lights, b.Lights);
    }

    // The lights set as one step from seen (a change since, or a key the rules drop, refuses it; said why)
    bool SetLightsNow(TrackPlayer::LightsState const& seen, TrackPlayer::LightsState const& next, char const* what)
    {
      TrackPlayer::LightsState fixed = next;
      tl_lights::SanitizeLights(fixed.Lights);
      bool dropped = fixed.Lights.size() != next.Lights.size();
      for (size_t i = 0; i < fixed.Lights.size() && !dropped; ++i)
        dropped = fixed.Lights[i].Keys.size() != next.Lights[i].Keys.size();
      unsigned serial = 0;
      bool playing = false, changed = false;
      WithPlayer([&](TrackPlayer& player, bool)
      {
        TrackPlayer::LightsState now;
        player.TimelineLights(now);
        playing = player.IsPlaying();
        changed = !SameLightsState(now, seen);
        if (!playing && !changed && !dropped)
          serial = player.TimelineSetLights(fixed);
        player.TimelineLightsPreview(nullptr);
      });
      if (playing)
        Say("Stop the track to change the lights.");
      else if (changed)
        Say("The lights changed just then (an Undo, or a file loaded): nothing was done.");
      else if (dropped)
        Say("A light's keys are 0.01 s apart at least: nothing was done.");
      else if (serial == 0)
        Say("The lights weren't changed (as they were, or a keyframe drag going on).");
      Journal(serial, what);
      return serial != 0;
    }

    void PreviewLights(TrackPlayer::LightsState const* state)
    {
      WithPlayer([&](TrackPlayer& player, bool) { player.TimelineLightsPreview(state); });
    }

    std::string LightName(tl_lights::Light const& l)
    {
      if (l.Type == tl_lights::Fog)
        return tl_lights::TypeName(l.Type);
      return std::string(tl_lights::TypeName(l.Type)) + " " + std::to_string(l.Uid);
    }

    // Its name on its row (the names column is narrow)
    std::string LightRowName(tl_lights::Light const& l)
    {
      if (l.Type == tl_lights::Fog)
        return tl_lights::TypeName(l.Type);
      return std::string(l.Type == tl_lights::Spot ? "Spot " : "Sphere ") + std::to_string(l.Uid);
    }

    // "light" or "fog", in what's said
    char const* LightWord(tl_lights::Light const& l)
    {
      return l.Type == tl_lights::Fog ? "fog" : "light";
    }

    // The lanes a kind shows (a sphere no cone, soft edge or aim; the fog its own and its switch)
    bool LaneShown(int type, int lane)
    {
      if (type == tl_lights::Fog)
        return lane == LLane_Switches || lane >= LLane_FogDensity;
      return lane < LLane_FogDensity && (type == tl_lights::Spot || (lane != LLane_Cone && lane != LLane_Soft &&
        lane != LLane_Turn && lane != LLane_Tilt));
    }

    // A light's lanes (the fog's volumetric ones while a key has it on)
    bool LightLaneShown(tl_lights::Light const& l, int lane)
    {
      return LaneShown(l.Type, lane) && (lane < LLane_VolDistribution || std::any_of(l.Keys.begin(), l.Keys.end(),
        [](tl_lights::Key const& k) { return k.S.Volumetric; }));
    }

    // A color lane's color (a light's from its temperature too); false: not one
    bool LaneColour(tl_lights::State const& s, int lane, float out[3])
    {
      float const* c = lane == LLane_Color ? s.Color : lane == LLane_FogColor ? s.FogColor : lane == LLane_SunColor ?
        s.SunColor : lane == LLane_VolAlbedo ? s.VolAlbedo : lane == LLane_VolEmissive ? s.VolEmissive : nullptr;
      if (!c)
        return false;
      std::memcpy(out, c, sizeof(float) * 3);
      if (lane == LLane_Color && s.Kelvin > 0)
        LightManager::ColorOfTemperature(s.Kelvin, out);
      return true;
    }

    // A lane's value as its name shows it
    std::string LightLaneValue(tl_lights::State const& s, int lane)
    {
      char text[64] = "";
      float turn = 0.f, tilt = 0.f;
      switch (lane)
      {
      case LLane_Brightness: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.0f lm", (double)s.Lumens); break;
      case LLane_Color:
        if (s.Kelvin > 0)
          _snprintf_s(text, sizeof(text), _TRUNCATE, "%d K", s.Kelvin);
        else
          _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f %.2f %.2f", (double)s.Color[0], (double)s.Color[1],
            (double)s.Color[2]);
        break;
      case LLane_Radius: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f m", (double)s.Radius); break;
      case LLane_Size: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f m", (double)s.Size); break;
      case LLane_Cone: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.0f deg", (double)s.Cone); break;
      case LLane_Soft: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.0f %%", (double)s.Soft * 100.0); break;
      case LLane_Shadow: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.Shadow); break;
      case LLane_Switches:
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%s%s%s%s", s.On ? "on" : "off", s.Shadows ? ", shadows" : "",
          s.Shape ? ", shape" : "", s.Volumetric ? ", volumetric" : "");
        break;
      case LLane_X: case LLane_Y: case LLane_Z:
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f", (double)s.Place[lane - LLane_X]);
        break;
      case LLane_Turn: case LLane_Tilt:
        tl_lights::TurnTiltOf(s.Aim, turn, tilt);
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%.0f deg", (double)(lane == LLane_Turn ? turn : tilt));
        break;
      case LLane_FogDensity: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.4g", (double)s.FogDensity); break;
      case LLane_FogFalloff: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.4g", (double)s.FogFalloff); break;
      case LLane_FogHeight: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.FogHeight); break;
      case LLane_FogColor: case LLane_SunColor: case LLane_VolAlbedo: case LLane_VolEmissive:
      {
        float const* c = lane == LLane_FogColor ? s.FogColor : lane == LLane_SunColor ? s.SunColor :
          lane == LLane_VolAlbedo ? s.VolAlbedo : s.VolEmissive;
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f %.2f %.2f", (double)c[0], (double)c[1], (double)c[2]);
        break;
      }
      case LLane_FogOpacity: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.FogOpacity); break;
      case LLane_FogStart: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.FogStart); break;
      case LLane_FogCutoff:
        if (s.FogCutoff > 0.f)
          _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.FogCutoff);
        else
          _snprintf_s(text, sizeof(text), _TRUNCATE, "none");
        break;
      case LLane_Fog2Density: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.4g", (double)s.Fog2Density); break;
      case LLane_Fog2Falloff: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.4g", (double)s.Fog2Falloff); break;
      case LLane_Fog2Height: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.Fog2Height); break;
      case LLane_SunExponent: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f", (double)s.SunExponent); break;
      case LLane_SunStart: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.SunStart); break;
      case LLane_VolDistribution: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.VolDistribution); break;
      case LLane_VolExtinction: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.VolExtinction); break;
      case LLane_VolDistance: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.1f m", (double)s.VolViewDistance); break;
      case LLane_VolAmbient: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.VolAmbient); break;
      case LLane_VolSun: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.VolSun); break;
      case LLane_VolLamp: _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", (double)s.VolLamp); break;
      default: break;
      }
      return text;
    }

    // A lane's number (false: none, a picked color or the switches)
    bool LightLaneNumber(tl_lights::State const& s, int lane, float& out)
    {
      float turn = 0.f, tilt = 0.f;
      switch (lane)
      {
      case LLane_Brightness: out = s.Lumens; return true;
      case LLane_Color: out = (float)s.Kelvin; return s.Kelvin > 0;
      case LLane_Radius: out = s.Radius; return true;
      case LLane_Size: out = s.Size; return true;
      case LLane_Cone: out = s.Cone; return true;
      case LLane_Soft: out = s.Soft; return true;
      case LLane_Shadow: out = s.Shadow; return true;
      case LLane_X: case LLane_Y: case LLane_Z: out = s.Place[lane - LLane_X]; return true;
      case LLane_Turn: case LLane_Tilt:
        tl_lights::TurnTiltOf(s.Aim, turn, tilt);
        out = lane == LLane_Turn ? turn : tilt;
        return true;
      case LLane_FogDensity: out = s.FogDensity; return true;
      case LLane_FogFalloff: out = s.FogFalloff; return true;
      case LLane_FogHeight: out = s.FogHeight; return true;
      case LLane_FogOpacity: out = s.FogOpacity; return true;
      case LLane_FogStart: out = s.FogStart; return true;
      case LLane_FogCutoff: out = s.FogCutoff; return true;
      case LLane_Fog2Density: out = s.Fog2Density; return true;
      case LLane_Fog2Falloff: out = s.Fog2Falloff; return true;
      case LLane_Fog2Height: out = s.Fog2Height; return true;
      case LLane_SunExponent: out = s.SunExponent; return true;
      case LLane_SunStart: out = s.SunStart; return true;
      case LLane_VolDistribution: out = s.VolDistribution; return true;
      case LLane_VolExtinction: out = s.VolExtinction; return true;
      case LLane_VolDistance: out = s.VolViewDistance; return true;
      case LLane_VolAmbient: out = s.VolAmbient; return true;
      case LLane_VolSun: out = s.VolSun; return true;
      case LLane_VolLamp: out = s.VolLamp; return true;
      default: return false;
      }
    }

    void SetLightLaneNumber(tl_lights::State& s, int lane, float value)
    {
      float turn = 0.f, tilt = 0.f;
      switch (lane)
      {
      case LLane_Brightness: s.Lumens = value; break;
      case LLane_Color: s.Kelvin = (int)(std::max)((float)tl_lights::MinKelvin, (std::min)((float)tl_lights::MaxKelvin,
        std::round(value))); break;
      case LLane_Radius: s.Radius = value; break;
      case LLane_Size: s.Size = value; break;
      case LLane_Cone: s.Cone = value; break;
      case LLane_Soft: s.Soft = value; break;
      case LLane_Shadow: s.Shadow = value; break;
      case LLane_X: case LLane_Y: case LLane_Z: s.Place[lane - LLane_X] = value; break;
      case LLane_Turn: case LLane_Tilt:
        tl_lights::TurnTiltOf(s.Aim, turn, tilt);
        if (lane == LLane_Turn)
          turn = tl_lights::WrapTurn(value);
        else
          tilt = (std::max)(-90.f, (std::min)(90.f, value));
        tl_lights::AimOf(turn, tilt, s.Aim);
        break;
      case LLane_FogDensity: s.FogDensity = value; break;
      case LLane_FogFalloff: s.FogFalloff = value; break;
      case LLane_FogHeight: s.FogHeight = value; break;
      case LLane_FogOpacity: s.FogOpacity = value; break;
      case LLane_FogStart: s.FogStart = value; break;
      case LLane_FogCutoff: s.FogCutoff = value; break;
      case LLane_Fog2Density: s.Fog2Density = value; break;
      case LLane_Fog2Falloff: s.Fog2Falloff = value; break;
      case LLane_Fog2Height: s.Fog2Height = value; break;
      case LLane_SunExponent: s.SunExponent = value; break;
      case LLane_SunStart: s.SunStart = value; break;
      case LLane_VolDistribution: s.VolDistribution = value; break;
      case LLane_VolExtinction: s.VolExtinction = value; break;
      case LLane_VolDistance: s.VolViewDistance = value; break;
      case LLane_VolAmbient: s.VolAmbient = value; break;
      case LLane_VolSun: s.VolSun = value; break;
      case LLane_VolLamp: s.VolLamp = value; break;
      default: break;
      }
      tl_lights::SanitizeState(s);
    }

    bool LightLanesOpen(int uid)
    {
      return std::find(g_LightLanesOpen.begin(), g_LightLanesOpen.end(), uid) != g_LightLanesOpen.end();
    }

    // A time as a key's (in range, never -0)
    float LightKeyTime(double t)
    {
      float time = (float)(std::max)(0.0, (std::min)(t, (double)tl_lights::MaxTime));
      return time == 0.f ? 0.f : time;
    }

    // A time a light's key (other than skip) is nearer than the keys' gap to, else -1
    int LightKeyNear(tl_lights::Light const& l, float time, int skip)
    {
      for (size_t k = 0; k < l.Keys.size(); ++k)
      {
        float other = l.Keys[k].Time;
        if ((int)k != skip && (std::max)(time, other) - (std::min)(time, other) < tl_lights::MinKeyGap)
          return (int)k;
      }
      return -1;
    }

    // A key put back in time order after its time changed: its index then
    int SortLightKeys(tl_lights::Light& l, int key)
    {
      if (key < 0 || key >= (int)l.Keys.size())
        return key;
      tl_lights::Key moved = l.Keys[(size_t)key];
      l.Keys.erase(l.Keys.begin() + key);
      auto at = std::upper_bound(l.Keys.begin(), l.Keys.end(), moved.Time, [](float t, tl_lights::Key const& k)
        { return t < k.Time; });
      return (int)(l.Keys.insert(at, moved) - l.Keys.begin());
    }

    void OpenLightProps(TrackPlayer::LightsState const& seen, int light, int key)
    {
      g_LightPropsAsked = true;
      g_LightProps = light;
      g_LightPropsKey = key;
      g_LightPropsFrame = ImGui::GetFrameCount();
      g_LightPropsSeen = seen;
      g_LightPropsNow = seen;
    }

    // "+ Add > Light": a light with one key at the playhead, placed from the camera's view, its Properties open
    void AddLight(int type, double t)
    {
      TrackPlayer::LightsState seen;
      bool playing = false, on = false;
      int uid = 0;
      Camera view;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn,
        Camera const& camera)
      {
        player.TimelineLights(seen);
        playing = player.IsPlaying();
        on = cameraOn;
        view = camera;
        if (!playing && on && (int)seen.Lights.size() < tl_lights::MaxLights)
          uid = player.TimelineNewLightUid();
      });
      if (playing)
      {
        Say("Stop the track to add a light.");
        return;
      }
      if (!on)
      {
        Say("Turn the camera on (" + g_mainHandle->GetInputSystem()->GetKeyName(Action::ToggleCamera) + ") to add a "
          "light at its view.");
        return;
      }
      if (uid == 0)
      {
        Say(tl_lights::FogIndex(seen.Lights) >= 0 ? "The Timeline holds 63 lights at most besides its height fog." :
          "The Timeline holds 64 lights at most.");
        return;
      }
      tl_lights::Light l;
      l.Uid = uid;
      l.Type = type == tl_lights::Spot ? tl_lights::Spot : tl_lights::Sphere;
      tl_lights::Key k;
      k.Time = LightKeyTime(t);
      // (the camera looks down -row 2)
      for (int i = 0; i < 3; ++i)
      {
        k.S.Aim[i] = -view.Transform.m[2][i];
        k.S.Place[i] = view.Transform.m[3][i] + (l.Type == tl_lights::Spot ? 0.f : k.S.Aim[i] * 2.f);
      }
      if (l.Type == tl_lights::Spot)
      {
        k.S.Lumens = 1500.f;
        k.S.Radius = 10.f;
      }
      tl_lights::SanitizeState(k.S);
      l.Keys.push_back(k);
      TrackPlayer::LightsState next = seen;
      next.Lights.push_back(l);
      if (SetLightsNow(seen, next, l.Type == tl_lights::Spot ? "Add a spot light" : "Add a sphere light"))
      {
        g_ShowRow = Show_Light;
        OpenLightProps(next, (int)next.Lights.size() - 1, 0);
        Done("Added " + LightName(l) + (l.Type == tl_lights::Spot ? " at the camera, shining where it looks" :
          " 2 m in front of the camera") + ", with a key at the playhead (its Properties open). Its \"+\" adds a key at "
          "the playhead; its arrow shows each value over time. It shows on the Timeline's clock: the camera on, this "
          "track with two keyframes or more (or the camera cuts on), and a track playing or this window open.");
      }
    }

    // "+ Add > Exponential height fog": the Timeline's fog (one at most) with a key at the playhead, its height the
    // camera's, its Properties open
    void AddFog(double t)
    {
      TrackPlayer::LightsState seen;
      bool playing = false, on = false;
      int uid = 0;
      Camera view;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn,
        Camera const& camera)
      {
        player.TimelineLights(seen);
        playing = player.IsPlaying();
        on = cameraOn;
        view = camera;
        if (!playing && on && (int)seen.Lights.size() < tl_lights::MaxLights && tl_lights::FogIndex(seen.Lights) < 0)
          uid = player.TimelineNewLightUid();
      });
      if (playing)
      {
        Say("Stop the track to add the height fog.");
        return;
      }
      if (!on)
      {
        Say("Turn the camera on (" + g_mainHandle->GetInputSystem()->GetKeyName(Action::ToggleCamera) + ") to add the "
          "height fog at its height.");
        return;
      }
      if (tl_lights::FogIndex(seen.Lights) >= 0)
      {
        Say("The Timeline has its height fog already (one at most).");
        return;
      }
      if (uid == 0)
      {
        Say("The Timeline holds 64 lights at most, the height fog one of them.");
        return;
      }
      tl_lights::Light l;
      l.Uid = uid;
      l.Type = tl_lights::Fog;
      tl_lights::Key k;
      k.Time = LightKeyTime(t);
      k.S.FogHeight = view.Transform.m[3][1];
      tl_lights::SanitizeState(k.S);
      l.Keys.push_back(k);
      TrackPlayer::LightsState next = seen;
      next.Lights.push_back(l);
      if (SetLightsNow(seen, next, "Add the height fog"))
      {
        g_ShowRow = Show_Light;
        OpenLightProps(next, (int)next.Lights.size() - 1, 0);
        Done("Added the height fog (Unreal's exponential height fog, its settings and defaults) at the camera's height, "
          "with a key at the playhead (its Properties open). Its \"+\" adds a key at the playhead; its arrow shows "
          "each value over time. It shows on the Timeline's clock, as the lights do.");
      }
    }

    // The camera's place and where it looks (false: the camera is off)
    bool CameraView(float place[3], float aim[3])
    {
      bool on = false;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer&, bool cameraOn, Camera const& camera)
      {
        on = cameraOn;
        for (int i = 0; i < 3; ++i)
        {
          place[i] = camera.Transform.m[3][i];
          aim[i] = -camera.Transform.m[2][i];
        }
      });
      return on;
    }

    // The height fog key's Properties: Unreal's settings by its names (the caller previews a value held, sets the rest);
    // not a key's (VISUALS): without its On
    void FogProps(tl_lights::State& s, bool cameraOn, bool forKey = true)
    {
      int colorFlags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_NoTooltip;
      if (forKey)
      {
        ImGui::Checkbox("On", &s.On);
        Tip("Off: no fog from this key to the next.");
      }
      ImGui::SliderFloat("Fog density", &s.FogDensity, 0.f, 0.1f, "%.4f", 2.f);
      Tip("How thick it is at its height (Unreal's number, 0.02 its default). Ctrl+click to type more.");
      ImGui::SliderFloat("Fog height falloff", &s.FogFalloff, tl_lights::MinFogFalloff, 2.f, "%.3f", 2.f);
      Tip("How fast it thins going up (Unreal's number): at 0.2 it halves every 50 m.");
      ImGui::DragFloat("Fog height (m)", &s.FogHeight, 0.1f, -tl_lights::MaxPlace, tl_lights::MaxPlace, "%.1f");
      Tip("The world height its density is at: thicker below, thinner above.");
      if (!cameraOn)
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
      bool toCamera = ImGui::Button("At the camera's height###TlFogToCam");
      if (!cameraOn)
        ImGui::PopStyleVar();
      Tip(cameraOn ? "Its height the camera's." : "Turn the camera on first.");
      float place[3], aim[3];
      if (toCamera && cameraOn && CameraView(place, aim))
        s.FogHeight = place[1];
      ImGui::ColorEdit3("Fog inscattering color", s.FogColor, colorFlags);
      Tip("Its color, as seen.");
      ImGui::SliderFloat("Fog max opacity", &s.FogOpacity, 0.f, 1.f, "%.2f");
      Tip("The most it hides: 1 all of what's far, less lets the rest through.");
      ImGui::DragFloat("Start distance (m)", &s.FogStart, 0.5f, 0.f, tl_lights::MaxFogDistance, "%.1f");
      Tip("No fog nearer than this.");
      ImGui::DragFloat("Fog cutoff distance (m)", &s.FogCutoff, 1.f, 0.f, tl_lights::MaxFogDistance, "%.1f");
      Tip("No fog on what's farther than this, the sky too (0: none).");
      ImGui::Separator();
      ImGui::TextDisabled("Second fog");
      ImGui::SliderFloat("Fog density##TlFog2", &s.Fog2Density, 0.f, 0.1f, "%.4f", 2.f);
      Tip("A second layer's density (0: none).");
      ImGui::SliderFloat("Fog height falloff##TlFog2", &s.Fog2Falloff, tl_lights::MinFogFalloff, 2.f, "%.3f", 2.f);
      ImGui::DragFloat("Fog height offset (m)##TlFog2", &s.Fog2Height, 0.1f, -tl_lights::MaxPlace, tl_lights::MaxPlace,
        "%.1f");
      Tip("Its height over the fog's.");
      ImGui::Separator();
      ImGui::TextDisabled("Directional inscattering (a glow round the game's sun)");
      ImGui::SliderFloat("Exponent##TlFogSun", &s.SunExponent, 2.f, 64.f, "%.1f", 2.f);
      Tip("How tight the glow is round the sun: more, smaller.");
      ImGui::DragFloat("Start distance (m)##TlFogSun", &s.SunStart, 0.5f, 0.f, tl_lights::MaxFogDistance, "%.1f");
      Tip("No glow from the fog nearer than this.");
      ImGui::ColorEdit3("Color##TlFogSun", s.SunColor, colorFlags);
      Tip("The glow's color (black: none).");
      ImGui::Separator();
      ImGui::Checkbox("Volumetric fog", &s.Volumetric);
      Tip(forKey ? "Unreal's volumetric fog near the camera, from the start distance to its View distance (the height fog "
        "goes on from there): lit by the inscattering color, the game's sun and its lamps. Off: none from this key to "
        "the next." : "Unreal's volumetric fog near the camera, from the start distance to its View distance (the "
        "height fog goes on from there): lit by the inscattering color, the game's sun and its lamps.");
      if (!s.Volumetric)
        return;
      ImGui::SliderFloat("Scattering distribution##TlVol", &s.VolDistribution, -tl_lights::MaxVolDistribution,
        tl_lights::MaxVolDistribution, "%.2f");
      Tip("Above 0 it's brighter looking toward a light, below 0 looking away (Unreal's 0.2).");
      ImGui::ColorEdit3("Albedo##TlVol", s.VolAlbedo, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoTooltip);
      Tip("How much of the light reaching it it scatters, per color.");
      ImGui::ColorEdit3("Emissive##TlVol", s.VolEmissive, colorFlags);
      Tip("Light it gives off itself, per m (black: none).");
      ImGui::SliderFloat("Extinction scale##TlVol", &s.VolExtinction, 0.f, 10.f, "%.2f", 2.f);
      Tip("Its thickness: the height fog's density x this. Ctrl+click to type more.");
      ImGui::DragFloat("View distance (m)##TlVol", &s.VolViewDistance, 0.5f, tl_lights::MinVolViewDistance, 1000.f,
        "%.1f");
      Tip("Volumetric up to here; the height fog goes on from it. Nearer, finer.");
      ImGui::SliderFloat("Ambient scattering##TlVol", &s.VolAmbient, 0.f, 4.f, "%.2f");
      Tip("How much the inscattering color lights it (0: only the sun and the lamps).");
      ImGui::SliderFloat("Sun scattering##TlVol", &s.VolSun, 0.f, 4.f, "%.2f");
      Tip("How much the game's sun lights it (Unreal's Volumetric Scattering Intensity; no shadows).");
      ImGui::SliderFloat("Lamp scattering##TlVol", &s.VolLamp, 0.f, 4.f, "%.2f");
      Tip("How much the game's lamps light it, through the game's own light volume (switched on while used: the game "
        "builds its renderer again then, a hitch). 0: left off.");
    }

    // A key put in at time as the light is there: its index
    int PutLightKey(tl_lights::Light& l, float time)
    {
      tl_lights::Key k;
      k.Time = time;
      k.S = tl_lights::StateAt(l, time, &LightManager::ColorOfTemperature);
      tl_lights::SanitizeState(k.S);
      auto after = std::upper_bound(l.Keys.begin(), l.Keys.end(), time, [](float x, tl_lights::Key const& e)
        { return x < e.Time; });
      k.Ease = after == l.Keys.begin() ? true : (after - 1)->Ease;
      int index = (int)(after - l.Keys.begin());
      l.Keys.insert(after, k);
      return index;
    }

    // A light's "+": a key at the playhead as the light is there (a key already there: its Properties open, false)
    bool AddLightKey(TrackPlayer::LightsState const& seen, int light, double t)
    {
      if (light < 0 || light >= (int)seen.Lights.size())
        return false;
      tl_lights::Light const& l = seen.Lights[(size_t)light];
      float time = LightKeyTime(t);
      int there = LightKeyNear(l, time, -1);
      if (there >= 0)
      {
        OpenLightProps(seen, light, there);
        return false;
      }
      if ((int)l.Keys.size() >= tl_lights::MaxKeys)
      {
        Say(std::string("A ") + LightWord(l) + " holds 1000 keys at most.");
        return false;
      }
      TrackPlayer::LightsState next = seen;
      int index = PutLightKey(next.Lights[(size_t)light], time);
      if (!SetLightsNow(seen, next, (std::string("Add a ") + LightWord(l) + " key").c_str()))
        return false;
      OpenLightProps(next, light, index);
      return true;
    }

    // A light key's Properties' edit set as one step (its key put back in time order; onto another key: refused)
    void SetLightProps()
    {
      int i = g_LightProps, k = g_LightPropsKey;
      if (i < 0 || i >= (int)g_LightPropsNow.Lights.size() || k < 0 ||
        k >= (int)g_LightPropsNow.Lights[(size_t)i].Keys.size() || SameLightsState(g_LightPropsNow, g_LightPropsSeen))
        return;
      TrackPlayer::LightsState next = g_LightPropsNow;
      tl_lights::Light& l = next.Lights[(size_t)i];
      l.Keys[(size_t)k].Time = LightKeyTime(l.Keys[(size_t)k].Time);
      tl_lights::SanitizeState(l.Keys[(size_t)k].S);
      int placed = k;
      if (LightKeyNear(l, l.Keys[(size_t)k].Time, k) < 0)
        placed = SortLightKeys(l, k);
      else
      {
        Say("A light's keys are 0.01 s apart at least: its time wasn't changed.");
        l.Keys[(size_t)k].Time = g_LightPropsSeen.Lights[(size_t)i].Keys[(size_t)k].Time;
      }
      if (SameLightsState(next, g_LightPropsSeen))
        PreviewLights(nullptr);
      else if (SetLightsNow(g_LightPropsSeen, next, (std::string("Change a ") + LightWord(l) + " key").c_str()))
      {
        g_LightPropsSeen = next;
        g_LightPropsKey = placed;
      }
      g_LightPropsNow = g_LightPropsSeen;
    }

    // "+ Add > Camera": a new camera track with a keyframe at the camera's view now, the one edited (not an Undo step)
    void AddCamera()
    {
      std::string name;
      bool playing = false, on = false, added = false;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn,
        Camera const& camera)
      {
        playing = player.IsPlaying();
        on = cameraOn;
        if (!playing && on)
          added = player.TimelineAddCamera(camera, name);
      });
      if (added)
      {
        g_RowScroll = 0;   // (the one edited is at the top)
        Done("Added " + name + " with its first keyframe at the camera's view now. Move the camera and click the \"+\" by "
          "its name for the next keyframe. A double click on its name opens its Properties.");
      }
      else if (playing)
        Say("Stop the track to add a camera.");
      else if (!on)
        Say("Turn the camera on (" + g_mainHandle->GetInputSystem()->GetKeyName(Action::ToggleCamera) + ") to add a "
          "camera at its view.");
      else
        Say("No room for another camera: the tools hold 1000 tracks and 100,000 keyframes at most.");
    }

    bool Selected(int index)
    {
      return std::find(g_Selected.begin(), g_Selected.end(), index) != g_Selected.end();
    }

    void MapPicked(int count)
    {
      g_Picked.assign((size_t)(count > 0 ? count : 0), 0);
      for (int i : g_Selected)
        if (i >= 0 && i < count)
          g_Picked[(size_t)i] = 1;
    }

    bool IsPicked(int index)
    {
      return index >= 0 && index < (int)g_Picked.size() && g_Picked[(size_t)index] != 0;
    }

    // A time as "12.34 s", "1:02.50" or "1:00:02.50" with 0-2 decimals (compact: "12.3s"), rounded first (so never
    // "60.00 s" or "1:60")
    void TimeText(double t, char* text, size_t size, int decimals = 2, bool compact = false)
    {
      if (!(t >= 0.0))
        t = 0.0;   // (NaN too)
      if (t > 1e12)
      {
        _snprintf_s(text, size, _TRUNCATE, "%.3g s", t);
        return;
      }
      long long scale = decimals >= 2 ? 100 : (decimals == 1 ? 10 : 1);
      long long units = std::llround(t * (double)scale);
      long long whole = units / scale, part = units % scale;
      char fraction[8] = "";
      if (decimals > 0)
        _snprintf_s(fraction, sizeof(fraction), _TRUNCATE, ".%0*lld", decimals >= 2 ? 2 : 1, part);
      if (whole < 60)
        _snprintf_s(text, size, _TRUNCATE, compact ? "%lld%ss" : "%lld%s s", whole, fraction);
      else if (whole < 3600)
        _snprintf_s(text, size, _TRUNCATE, "%lld:%02lld%s", whole / 60, whole % 60, fraction);
      else
        _snprintf_s(text, size, _TRUNCATE, "%lld:%02lld:%02lld%s", whole / 3600, (whole / 60) % 60, whole % 60,
          fraction);
    }

    double Clamp(double value, double low, double high)
    {
      return value < low ? low : (value > high ? high : value);
    }

    // The camera's view now as a keyframe of a camera's track (made the one edited): at a time (set into the keyframe
    // there; add: never, after the last one then), or after its last keyframe (follow: the playhead goes to it next
    // frame)
    void KeyAtPlayhead(int track, double time, bool after, bool follow, bool add)
    {
      std::string name;
      bool playing = false, on = false, dragging = false, picked = false, updated = false;
      int index = -1;
      unsigned made = 0;
      double at = 0.0;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn,
        Camera const& camera)
      {
        playing = player.IsPlaying();
        on = cameraOn;
        dragging = player.TimelineDragging();
        if (playing || !on || dragging)
          return;
        bool other = track != player.GetSelectedTrackIndex();
        picked = !other || player.TimelineSelectTrack(track);
        if (!picked)
          return;
        if (other)
          g_RowScroll = 0;
        name = player.GetTrackName();
        made = player.TimelineKeyAt(camera, time, after, index, updated, add);
        if (index >= 0 && index < (int)player.GetNodes().size())
          at = player.GetNodes()[(size_t)index].TimeStamp;
      });
      char when[48];
      TimeText(at, when, sizeof(when));
      std::string key = "keyframe " + std::to_string(index + 1) + " of " + name + " (" + when + ")";
      if (playing)
        Say("Stop the track to add or set a keyframe.");
      else if (!on)
        Say("Turn the camera on (" + g_mainHandle->GetInputSystem()->GetKeyName(Action::ToggleCamera) + ") to add or "
          "set a keyframe.");
      else if (dragging)
        Say("Let go of the keyframes first.");
      else if (!picked)
        Say("That camera is gone.");
      else if (made != 0)
      {
        Journal(made, updated ? "Set a keyframe from the camera" : "Add a keyframe");
        follow = follow && !updated && fabs(at - time) > 1e-4;
        Done(updated ? "Set " + key + " to the camera's view now." : "Added " + key + " at the camera's view now" +
          (follow ? ": the playhead is there." : "."));
        if (follow)
          g_GoToKeyAt = at;
      }
      else if (updated)
        Say("The camera's view now is " + key + "'s already.");
      else
        Say("No keyframe added to " + name + ": the tools hold 100,000 keyframes at most, and a keyframe needs 0.05 s "
          "from the next.");
    }

    // ---- The value boxes' edits
    char const* const ValueNames[TrackPlayer::Channel_Count] = { "Position X", "Position Y", "Position Z", "Pitch", "Yaw",
      "Roll", "Field of view", "Time of day", "Game speed", "Shake", "Motion blur" };

    char const* ValueName(int light, int row)
    {
      return light != 0 ? LightLaneNames[row] : ValueNames[row];
    }

    // How a value is dragged (by each pixel), its ends (none: both 0), its decimals, its unit
    struct ValueRule
    {
      double Speed = 0.01, Low = 0.0, High = 0.0;
      int Decimals = 2;
      char const* Unit = "";
    };

    ValueRule RuleOf(int light, int row, double value)
    {
      if (light != 0)
        switch (row)
        {
        case LLane_Brightness: return { (std::max)(1.0, fabs(value) * 0.01), 0.0, tl_lights::MaxLumens, 0, " lm" };
        case LLane_Color: return { 10.0, (double)tl_lights::MinKelvin, (double)tl_lights::MaxKelvin, 0, " K" };
        case LLane_Radius: return { (std::max)(0.01, fabs(value) * 0.01), tl_lights::MinRadius, tl_lights::MaxRadius, 2,
          " m" };
        case LLane_Size: return { 0.01, 0.0, tl_lights::MaxSize, 2, " m" };
        case LLane_Cone: return { 0.25, tl_lights::MinCone, tl_lights::MaxCone, 1 };
        case LLane_Soft: return { 0.005, 0.0, 1.0, 2 };
        case LLane_Shadow: return { 0.005, 0.0, 1.0, 2 };
        case LLane_Turn: return { 0.25, 0.0, 0.0, 1 };
        case LLane_Tilt: return { 0.25, -90.0, 90.0, 1 };
        case LLane_FogDensity: case LLane_Fog2Density: return { 0.0005, 0.0, tl_lights::MaxFogDensity, 4 };
        case LLane_FogFalloff: case LLane_Fog2Falloff:
          return { 0.005, tl_lights::MinFogFalloff, tl_lights::MaxFogFalloff, 3 };
        case LLane_FogHeight: case LLane_Fog2Height: return { 0.1, -tl_lights::MaxPlace, tl_lights::MaxPlace, 1, " m" };
        case LLane_FogOpacity: return { 0.005, 0.0, 1.0, 2 };
        case LLane_FogStart: case LLane_FogCutoff: case LLane_SunStart:
          return { 0.5, 0.0, tl_lights::MaxFogDistance, 1, " m" };
        case LLane_SunExponent: return { 0.05, tl_lights::MinSunExponent, tl_lights::MaxSunExponent, 1 };
        case LLane_VolDistribution:
          return { 0.005, -tl_lights::MaxVolDistribution, tl_lights::MaxVolDistribution, 2 };
        case LLane_VolExtinction: return { 0.01, 0.0, tl_lights::MaxVolExtinction, 2 };
        case LLane_VolDistance: return { 0.5, tl_lights::MinVolViewDistance, tl_lights::MaxFogDistance, 1, " m" };
        case LLane_VolAmbient: case LLane_VolSun: case LLane_VolLamp:
          return { 0.01, 0.0, tl_lights::MaxVolScattering, 2 };
        default: return { 0.01, -tl_lights::MaxPlace, tl_lights::MaxPlace, 2 };
        }
      switch (row)
      {
      case TrackPlayer::Channel_Pitch: return { 0.25, -90.0, 90.0, 1 };
      case TrackPlayer::Channel_Yaw: case TrackPlayer::Channel_Roll: return { 0.25, 0.0, 0.0, 1 };
      case TrackPlayer::Channel_Fov: return { 0.1, 5.0, 150.0, 1 };
      case TrackPlayer::Channel_Time: return { 60.0, 0.0, 0.0, 0 };
      case TrackPlayer::Channel_Speed: return { 0.01, GameSpeedMin, GameSpeedMax, 2, "x" };
      case TrackPlayer::Channel_Shake: return { 0.005, 0.0, 1.0, 2 };
      case TrackPlayer::Channel_Blur: return { 0.01, 0.0, 10.0, 2 };
      default: return { 0.05, -track_files::MaxPlace, track_files::MaxPlace, 2 };
      }
    }

    float RoundValue(double value, int decimals)
    {
      double scale = std::pow(10.0, (double)(std::min)((std::max)(decimals, 0), 6));
      double rounded = std::round(value * scale) / scale;
      return (float)(rounded == 0.0 ? 0.0 : rounded);
    }

    bool IsClock(int light, int row)
    {
      return light == 0 && row == TrackPlayer::Channel_Time;
    }

    // (fewer: so many decimals less)
    void ValueText(int light, int row, float value, char* out, size_t size, bool unit, int fewer = 0)
    {
      ValueRule rule = RuleOf(light, row, value);
      rule.Decimals = (std::max)(0, rule.Decimals - fewer);
      if (IsClock(light, row))
        _snprintf_s(out, size, _TRUNCATE, "%02d:%02d", (int)(value / 3600.f) % 24, (int)(value / 60.f) % 60);
      else
        _snprintf_s(out, size, _TRUNCATE, "%.*f%s", rule.Decimals, (double)RoundValue(value, rule.Decimals),
          unit ? rule.Unit : "");
    }

    // A typed value (a clock: 14:30, 14:30:20, or hours as 14.5)
    bool ReadValue(int light, int row, char const* text, float& value)
    {
      char* end = nullptr;
      double v = strtod(text, &end);
      if (end == text || !std::isfinite(v))
        return false;
      if (IsClock(light, row))
      {
        v *= 3600.0;
        double part = 60.0;
        while (*end == ':' && part >= 1.0)
        {
          char const* from = end + 1;
          double more = strtod(from, &end);
          if (end == from || !(more >= 0.0 && more < 60.0))
            return false;
          v += more * part;
          part /= 60.0;
        }
        if (!(v >= 0.0 && v <= 86400.0))
          return false;
      }
      while (*end == ' ')
        ++end;
      if (*end != 0)
        return false;
      ValueRule rule = RuleOf(light, row, v);
      if (rule.High > rule.Low)
        v = Clamp(v, rule.Low, rule.High);
      value = (float)v;
      return std::isfinite(value);
    }

    // Numbers, a clock's colon; a comma is a point
    int ValueChar(ImGuiTextEditCallbackData* data)
    {
      if (data->EventChar == ',')
        data->EventChar = '.';
      ImWchar c = data->EventChar;
      return (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == ':' || c == ' ' ? 0 : 1;
    }

    ValueBox const* BoxOf(int light, int row)
    {
      for (ValueBox const& box : g_Boxes)
        if (box.Light == light && box.Row == row)
          return &box;
      return nullptr;
    }

    // The mouse is on the box being typed in
    bool OverTyping()
    {
      ValueBox const* box = g_Typing.On ? BoxOf(g_Typing.At.Light, g_Typing.At.Row) : nullptr;
      ImVec2 m = ImGui::GetIO().MousePos;
      return box && m.x >= box->P0.x && m.x < box->P1.x && m.y >= box->P0.y && m.y < box->P1.y;
    }

    std::string AddedKey(std::string const& where, double time)
    {
      char at[48];
      TimeText(time, at, sizeof(at));
      return "Added " + where + " at " + at + " (a key keeps every value there).";
    }

    // A box's value taken hold of (or typed in): false, and said why, when it can't be changed now
    bool HoldValue(ValueBox const& box, View const& v, double now, ValueEdit& e)
    {
      if (v.Playing)
      {
        Say("Stop the track to change a value.");
        return false;
      }
      e = ValueEdit();
      e.Light = box.Light;
      e.Row = box.Row;
      e.Track = v.Track;
      e.Time = now;
      e.Raw = e.Start = e.Last = box.Value;
      if (box.Light != 0)
      {
        e.Pressed = e.Now = v.Lights;
        for (size_t i = 0; i < v.Lights.Lights.size() && !box.Has; ++i)
          if (v.Lights.Lights[i].Uid == box.Light && AddLightKey(v.Lights, (int)i, now))   // (a color or the switches:
            Done(AddedKey(v.Lights.Lights[i].Type == tl_lights::Fog ? std::string("a key to the height fog") :   // the
              "a key to light " + std::to_string(box.Light), now));                                 // key's Properties)
        return box.Has;
      }
      // (a value typed in may just have been set: as they are now)
      WithPlayer([&](TrackPlayer& player, bool) { player.TimelineValuesAt(now, g_Values); });
      e.Raw = e.Start = e.Last = g_Values.V[box.Row];
      if (!g_Values.Any)
        Say("Add a keyframe first: the \"+\" by the camera's name.");
      else if (!box.Has)
        Say(std::string("No ") + (box.Row == TrackPlayer::Channel_Time ? "time of day" : box.Row ==
          TrackPlayer::Channel_Speed ? "game speed" : "shake") + " is kept here: \"Set from camera\" in the keyframe's "
          "Properties gives it one.");
      std::memcpy(e.Turn, &g_Values.V[TrackPlayer::Channel_Pitch], sizeof(e.Turn));
      return box.Has;
    }

    // Its step ended, or taken back (cancel, or nothing changed): true if it stays
    bool EndStep(ValueEdit& e, bool cancel)
    {
      bool kept = false;
      WithPlayer([&](TrackPlayer& player, bool)
      {
        bool top = player.UndoTopSerial() == e.Step;
        kept = player.TimelineValueEnd(e.Step, cancel);
        if (top && !kept)
        {
          g_LastEditAt = e.EditBefore;   // (no change after all: a Redo still waits)
          e.Step = 0;
        }
      });
      return kept;
    }

    // The free camera and the game's clock as they were before it was changed
    void PutViewBack(ValueEdit const& e)
    {
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn, Camera& camera)
      {
        if (!e.Shown || !cameraOn || player.IsPlaying())
          return;
        if (e.Row == TrackPlayer::Channel_Time && e.View.TimeOfDay >= 0.f)
          g_mainHandle->GetVisualsManager()->SetTimeOfDay(e.View.TimeOfDay);
        else if (e.Row <= TrackPlayer::Channel_Fov && !player.PreviewOnPath())
        {
          camera.Position = e.View.Position;
          camera.Rotation = e.View.Rotation;
          camera.FieldOfView = e.View.FieldOfView;
        }
      });
    }

    // It set to value, seen at once (a light's: previewed, set at its end); back at its start: nothing changed
    void SetValue(ValueEdit& e, float value)
    {
      if (value == e.Start && e.Light != 0)
      {
        e.Now = e.Pressed;
        e.Added = false;
        PreviewLights(nullptr);
        return;
      }
      if (value == e.Start && (e.Step == 0 || (!EndStep(e, true) && e.Step == 0)))
      {
        if (e.Shown && !e.Added)
          g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn, Camera& camera)
          {
            if (cameraOn)
              player.TimelineShowValue(e.Key, e.Row, camera);
          });
        e.Added = false;
        return;
      }
      if (e.Light != 0)
      {
        TrackPlayer::LightsState next = e.Pressed;
        auto l = std::find_if(next.Lights.begin(), next.Lights.end(), [&](tl_lights::Light const& x)
          { return x.Uid == e.Light; });
        if (l == next.Lights.end())
          return;
        float time = LightKeyTime(e.Time);
        int k = LightKeyNear(*l, time, -1);
        e.Added = k < 0;
        if (k < 0 && (int)l->Keys.size() >= tl_lights::MaxKeys)
        {
          Say(std::string("A ") + LightWord(*l) + " holds 1000 keys at most.");
          return;
        }
        if (k < 0)
          k = PutLightKey(*l, time);
        SetLightLaneNumber(l->Keys[(size_t)k].S, e.Row, value);
        e.Now = next;
        PreviewLights(&e.Now);
        return;
      }
      unsigned made = 0;
      int index = -1, result = TrackPlayer::Value_Busy;
      bool added = false;
      g_mainHandle->GetCameraManager()->WithTrackPlayerCamera([&](TrackPlayer& player, bool cameraOn, Camera& camera)
      {
        if (player.GetSelectedTrackIndex() != e.Track || (e.Step != 0 && player.UndoTopSerial() != e.Step))
          return;
        made = player.TimelineSetValue(e.Row, e.Time, value, e.Turn, e.Step, index, added, result);
        if (added)
          e.Name = player.GetTrackName();
        if (made != 0 && cameraOn)
        {
          if (!e.Shown)
            e.View = camera;
          e.Shown = true;
          player.TimelineShowValue(index, e.Row, camera);
        }
      });
      if (made != 0)
      {
        if (e.Step == 0)
        {
          e.EditBefore = g_LastEditAt;
          Journal(made, (std::string("Change ") + ValueName(0, e.Row)).c_str());
        }
        e.Step = made;
        e.Key = index;
        e.Added = e.Added || added;
      }
      else if (result == TrackPlayer::Value_Busy)
        Say("The track changed or plays: the value wasn't set.");
      else if (result == TrackPlayer::Value_Round)
        Say("Between these keyframes the camera goes round a point: move the playhead to a keyframe to change its values.");
      else if (result == TrackPlayer::Value_Far)
        Say("An orbit keyframe stays 0.3 to 5000 m from its point, 85 degrees up or down at most.");
      else if (result == TrackPlayer::Value_NoRoom)
        Say("No keyframe added: the tools hold 100,000 keyframes at most, and one needs room in time.");
    }

    // Its end: one Undo step, or none (put back, or as it was)
    void EndValue(ValueEdit& e, bool cancel)
    {
      bool kept = false;
      std::string where;
      if (e.Light != 0)
      {
        if (cancel || SameLightsState(e.Pressed, e.Now))
          PreviewLights(nullptr);
        else
        {
          bool fog = std::any_of(e.Now.Lights.begin(), e.Now.Lights.end(), [&](tl_lights::Light const& l)
            { return l.Uid == e.Light && l.Type == tl_lights::Fog; });
          kept = SetLightsNow(e.Pressed, e.Now, (std::string(fog ? "Change the fog's " : "Change a light's ") +
            ValueName(e.Light, e.Row)).c_str());
        }
        {
          bool fog = std::any_of(e.Now.Lights.begin(), e.Now.Lights.end(), [&](tl_lights::Light const& l)
            { return l.Uid == e.Light && l.Type == tl_lights::Fog; });
          where = fog ? std::string("a key to the height fog") : "a key to light " + std::to_string(e.Light);
        }
      }
      else
      {
        kept = e.Step != 0 && EndStep(e, cancel);
        if (!kept && e.Step == 0)
          PutViewBack(e);
        where = "keyframe " + std::to_string(e.Key + 1) + " to " + e.Name;
        if (kept && e.Added)
          g_KeyPutIn = ImGui::GetFrameCount();
      }
      if (kept && e.Added)
        Done(AddedKey(where, e.Time));
      e = ValueEdit();
    }

    void TypeValue(ValueEdit const& at, float value)
    {
      g_Typing = ValueTyping();
      g_Typing.On = true;
      g_Typing.At = at;
      ValueText(at.Light, at.Row, value, g_Typing.Text, sizeof(g_Typing.Text), false);
      std::memcpy(g_Typing.Was, g_Typing.Text, sizeof(g_Typing.Was));
    }

    // What was typed set, or said why not
    void SetTyped()
    {
      ValueTyping& t = g_Typing;
      t.On = false;
      float value = 0.f;
      if (!t.Text[0] || strcmp(t.Text, t.Was) == 0)
        return;
      if (ReadValue(t.At.Light, t.At.Row, t.Text, value))
      {
        SetValue(t.At, value);
        EndValue(t.At, false);
      }
      else
        Say(std::string("\"") + t.Text + (IsClock(t.At.Light, t.At.Row) ? "\" isn't a time: type it as 14:30." :
          "\" isn't a number."));
    }

    // The box being typed in (the window's first item: a click elsewhere ends it, then does its own thing). Enter, Tab
    // (on to the next box; Shift: the one before) or a click sets it, Escape leaves it as it was.
    void DrawTyping()
    {
      ValueTyping& t = g_Typing;
      ValueBox const* box = BoxOf(t.At.Light, t.At.Row);
      if (!box || ImGui::GetFrameCount() - g_DrawnFrame > 1)
      {
        t.On = false;
        return;
      }
      float font = ImGui::GetFontSize();
      ImVec2 cursor = ImGui::GetCursorScreenPos();
      ImGui::SetCursorScreenPos(box->P0);
      ImGui::PushItemWidth(box->P1.x - box->P0.x);
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(font * 0.25f, (box->P1.y - box->P0.y - font) * 0.5f));
      ImGui::PushID(t.At.Light);
      ImGui::PushID(t.At.Row);
      if (++t.Frames == 1)
        ImGui::SetKeyboardFocusHere();
      ImGui::InputText("##TlValue", t.Text, sizeof(t.Text), ImGuiInputTextFlags_AutoSelectAll |
        ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackCharFilter, &ValueChar);
      bool active = ImGui::IsItemActive();
      ImGui::PopID();
      ImGui::PopID();
      ImGui::PopStyleVar();
      ImGui::PopItemWidth();
      ImGui::SetCursorScreenPos(cursor);
      t.Seen = t.Seen || active;
      bool tab = active && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Tab), false);
      if (!tab && (active || (!t.Seen && t.Frames < 4)))
        return;
      SetTyped();
      if (!tab)
        return;
      g_TypeNextStep = ShiftDown() ? -1 : 1;
      g_TypeNextLight = box->Light;
      g_TypeNextRow = box->Row;
    }

    // The edited camera's Properties shown, in front; key: that keyframe opened in its list (-1: at the top)
    void OpenCamProps(int key)
    {
      g_CamProps = g_CamPropsFront = true;
      g_CamPropsTop = key < 0;
      WithPlayer([&](TrackPlayer& player, bool)
      {
        if (key < 0)
          player.DropOpenPicked();
        else if (key < player.GetNodeCount())
        {
          player.PickKeyframe(-1);
          player.PickKeyframe(key);
        }
      });
    }

    // The edited camera's Properties (drawn before the Timeline: a value being typed there ends at a click before the
    // Timeline acts on it)
    void DrawCamProps()
    {
      if (!g_CamProps)
        return;
      std::string name;
      WithPlayer([&](TrackPlayer& player, bool) { name = player.GetTrackName(); });
      float font = ImGui::GetFontSize(), gap = font * 0.4f;
      ImVec2 display = ImGui::GetIO().DisplaySize;
      // (first shown above the Timeline, else under it, else at the display's right)
      ImVec2 size(font * 34.f, (std::min)(font * 30.f, display.y * 0.8f));
      ImVec2 at((std::max)(0.f, (std::min)(g_WinPos.x, display.x - size.x)), g_WinPos.y - gap - size.y);
      if (at.y < 0.f)
        at.y = g_WinPos.y + g_WinSize.y + gap;
      if (at.y + size.y > display.y)
        at = ImVec2((std::max)(0.f, display.x - size.x), 0.f);
      ImGui::SetNextWindowPos(at, ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSizeConstraints(ImVec2(font * 28.f, font * 8.f), ImVec2(FLT_MAX, FLT_MAX));
      if (g_CamPropsFront)
      {
        ImGui::SetNextWindowCollapsed(false);
        ImGui::SetNextWindowFocus();
        g_CamPropsFront = false;
      }
      if (ImGui::Begin((name + ": Properties###CtCameraProps").c_str(), &g_CamProps,
          ImGuiWindowFlags_HorizontalScrollbar))
      {
        if (g_CamPropsTop)
          ImGui::SetScrollY(0.f);
        g_CamPropsTop = false;
        // (the press that set a typed value put a keyframe in: the row under it may be another keyframe's now)
        if (g_KeyPutIn == ImGui::GetFrameCount() && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
          ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::GetIO().MousePos.y >= ImGui::GetWindowPos().y +
          ImGui::GetFrameHeight())
          ImGui::GetIO().MouseClicked[0] = ImGui::GetIO().MouseDoubleClicked[0] = false;
        ImGui::PushItemWidth(font * 13.f);
        g_mainHandle->GetCameraManager()->DrawTrackProperties();
        ImGui::PopItemWidth();
      }
      ImGui::End();
    }

    // A "+" list's row: all of it one item, its name cut before its length at the right
    bool ListRow(std::string const& name, std::string const& length)
    {
      ImVec2 at = ImGui::GetCursorScreenPos();
      float right = at.x + ImGui::GetContentRegionAvailWidth() - ImGui::CalcTextSize(length.c_str()).x;
      const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text), dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_BLACK_TRANS);
      bool clicked = ImGui::Selectable(name.c_str());
      ImGui::PopStyleColor();
      ImDrawList* draw = ImGui::GetWindowDrawList();
      float gap = length.empty() ? 0.f : ImGui::GetStyle().ItemSpacing.x;
      draw->PushClipRect(ImVec2(at.x, -FLT_MAX), ImVec2(right - gap, FLT_MAX), true);
      draw->AddText(at, text, name.c_str(), ImGui::FindRenderedTextEnd(name.c_str()));
      draw->PopClipRect();
      draw->AddText(ImVec2(right, at.y), dim, length.c_str());
      return clicked;
    }

    // Under a "+" list: what its row under the mouse is (the last one's kept, the room always there)
    void ListDetail(std::string const& text)
    {
      float font = ImGui::GetFontSize();
      if (g_Tips)
      {
        if (text.empty())
          return;
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(font * 28.f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
        return;
      }
      std::string was = g_ListDetail;
      if (!text.empty())
      {
        g_ListDetail = text;
        for (size_t at = g_ListDetail.find("\n\n"); at != std::string::npos; at = g_ListDetail.find("\n\n"))
          g_ListDetail.erase(at, 1);
      }
      ImGui::BeginChild("##TlListDetail", ImVec2(font * 26.f, ImGui::GetTextLineHeight() * 5.f), false);
      if (g_ListDetail != was)
        ImGui::SetScrollY(0.f);
      ImGui::PushTextWrapPos(0.f);
      ImGui::TextUnformatted(g_ListDetail.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndChild();
    }

    // The canvas's tooltip (not an item's hover), wrapped as the tools' ItemTooltip wraps
    void CanvasTip(std::string const& text)
    {
      ImGui::BeginTooltip();
      ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.f);
      ImGui::TextUnformatted(text.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }

    // (2c.1) A pose row on the track's clock now: it follows it (an Animation row: on, with a section)
    bool OnClock(pose_editor::TimelineRow const& row)
    {
      return row.On && (row.What != pose_editor::TimelineRow::Animation || !row.Sections.empty());
    }

    // (2a.1, 2a.2) Why posed characters are kept at a time the playhead isn't at: pose_editor::TrackKept. KeptNot when
    // they aren't, or when the track shown (shownTrack, shownLength long) can take that time: it's about to be put on
    // the playhead. Atomic loads only (PoseTrackTime calls it under the playhead's lock)
    int KeptWhy(int shownTrack, double shownLength)
    {
      double at = g_KeptAt.load();
      int track = g_KeptTrack.load();
      if (!g_Kept.load() || !(at >= 0.0))
        return pose_editor::KeptNot;
      if (track == KeptNoTrack)
        return pose_editor::KeptLaterShot;
      if (track != KeptAnyTrack && track != shownTrack)
        return pose_editor::KeptOtherTrack;
      return at <= shownLength && at <= MaxLength ? pose_editor::KeptNot : pose_editor::KeptPastEnd;
    }

    // (2a.1, 2a.2, 2a.3) Why posed characters aren't at the playhead (kept), for the canvas's notes: said whenever
    // this window is shown and something is kept, so the playhead is never put back unsaid. With the camera on, its
    // track two keyframes or more (g_PosesFollow) and a row on the track's clock: as they're kept now; else as the time
    // kept for them, with what its return to the playhead waits for. Empty when nothing is kept, when it goes on the
    // playhead now, and for a later shot's time with no row on the track's clock (it never goes on the playhead)
    std::string KeptNote(int shownTrack, double shownLength, bool cameraOn)
    {
      double at = g_KeptAt.load();
      if (!g_Open || !g_Kept.load() || !(at >= 0.0))
        return std::string();
      bool follows = g_PosesFollow.load();
      bool rowsOn = std::any_of(g_PoseRows.begin(), g_PoseRows.end(), OnClock);
      int why = KeptWhy(shownTrack, shownLength);
      bool sequence = g_KeptTrack.load() != KeptAnyTrack;
      if (why == pose_editor::KeptNot && cameraOn && follows)
        return std::string();   // (it goes on the playhead now)
      if (why == pose_editor::KeptLaterShot && !rowsOn)
        return std::string();
      char shown[48];
      TimeText(at, shown, sizeof(shown));
      if (cameraOn && follows && rowsOn)
      {
        std::string left = std::string("Posed characters on the track's clock stay where the shot sequence left them, "
          "at ") + shown;
        if (why == pose_editor::KeptLaterShot)
          return left + " of its time, until you move the playhead: that time counts the shots before the one it "
            "stopped on, which this track's ruler doesn't have.";
        if (why == pose_editor::KeptOtherTrack)
          return left + ", until you move the playhead: that time is on another track's ruler (showing that track, if "
            "it still runs that long, puts the playhead there).";
        if (sequence)
          return left + ", until you move the playhead: this track ends before that time now (running that long again, "
            "it takes the playhead there).";
        return std::string("Posed characters on the track's clock stay at ") + shown + ", where they were, until you "
          "move the playhead: this track ends before that time (a track long enough, with two keyframes or more, "
          "shown, puts the playhead back there).";
      }
      std::string kept = std::string(shown) + (sequence ? ", where a shot sequence stopped, is kept for posed "
        "characters on the track's clock" : ", where posed characters on the track's clock were, is kept for them") +
        " until you move the playhead: ";
      if (why == pose_editor::KeptLaterShot)
        return kept + "that time counts the shots before the one it stopped on, which this track's ruler doesn't have.";
      if (why == pose_editor::KeptNot)
        return kept + (!cameraOn && !follows ? "with the camera on and two keyframes or more on this track" :
          !cameraOn ? "with the camera on" : "once this track has two keyframes or more") + ", the playhead is put "
          "there.";
      if (why == pose_editor::KeptOtherTrack)
        return kept + "that time is on another track's ruler (showing that track, if it still runs that long, puts the "
          "playhead there, with the camera on).";
      if (sequence)
        return kept + "this track ends before that time now (running that long again, with two keyframes or more and "
          "the camera on, it takes the playhead there).";
      return kept + "this track ends before that time (a track long enough, shown, with two keyframes or more and the "
        "camera on, puts the playhead back there).";
    }

    // (2a.1) the render thread's own stores of the playhead (following a playing track; within the track shown): only
    // if it's still the time read before (a follow or hand-off the game thread made since isn't undone). (2a.2)
    // Clamped into a shorter track while it gives posed characters its time (they follow it, the camera on, a row on
    // the track's clock: g_TakesPoses, the frame before's): they're kept at the time they had (unless kept already),
    // until the playhead is moved or a track long enough is shown (the user's "Keep them in place"). With none on the
    // track's clock, no hold: nothing would explain the playhead put back later. Not past MaxLength (2a.3: no track
    // could take that time back)
    void StorePlayhead(double before, double now, bool clamped, bool cameraOn)
    {
      std::lock_guard<std::mutex> lock(g_PlayheadMutex);
      if (g_Time.load() != before)
        return;
      if (clamped && cameraOn && g_TakesPoses && g_PosesFollow.load() && !g_Kept.load() && before <= MaxLength)
      {
        g_KeptAt = before;
        g_KeptTrack = KeptAnyTrack;
        g_Kept = true;
      }
      g_Time = now;
    }

    // (2a.1) no longer kept (the window opened)
    void LeaveKept()
    {
      std::lock_guard<std::mutex> lock(g_PlayheadMutex);
      g_Kept = false;
    }

    // (2a.2) whether posed characters follow this window, set under the playhead's lock (PoseTrackTime reads it under
    // it); leave: no longer kept either (the window closed or folded)
    void SetFollow(bool follow, bool leave)
    {
      std::lock_guard<std::mutex> lock(g_PlayheadMutex);
      g_PosesFollow = follow;
      if (leave)
        g_Kept = false;
    }

    // ---- (2c.1) The Animation rows' helpers

    pose_editor::TimelineRow const* KeysRowFor(int held)
    {
      for (pose_editor::TimelineRow const& row : g_PoseRows)
        if (row.What == pose_editor::TimelineRow::Keys && row.HeldId == held)
          return &row;
      return nullptr;
    }

    // A posed character's keyframes on a clock that isn't the track's (shown from 0 s, not following it)
    bool OwnClock(pose_editor::TimelineRow const& row)
    {
      return row.What == pose_editor::TimelineRow::Keys && row.Clock != pose_keys::Clock_Track && !row.ByClip;
    }

    std::string ClockWord(int clock)
    {
      return clock == pose_keys::Clock_Game ? "game time" : clock == pose_keys::Clock_Real ? "real time" :
        clock == pose_keys::Clock_Clip ? "the clip's time" : "the track's time";
    }

    pose_editor::TimelineRow const* AnimRowFor(int held)
    {
      for (pose_editor::TimelineRow const& row : g_PoseRows)
        if (row.What == pose_editor::TimelineRow::Animation && row.HeldId == held)
          return &row;
      return nullptr;
    }

    int SpecIndex(std::vector<pose_editor::AnimSpec> const& specs, unsigned id)
    {
      for (size_t k = 0; k < specs.size(); ++k)
        if (specs[k].Id == id)
          return (int)k;
      return -1;
    }

    bool SecPicked(int held, unsigned id)
    {
      for (SecPick const& p : g_SecPicks)
        if (!p.Voice && p.Held == held && p.Id == id)
          return true;
      return false;
    }

    // ---- The Voices rows' helpers

    pose_editor::TimelineRow const* VoiceRowFor(int held)
    {
      for (pose_editor::TimelineRow const& row : g_PoseRows)
        if (row.What == pose_editor::TimelineRow::VoiceSections && row.HeldId == held)
          return &row;
      return nullptr;
    }

    int VoiceIndex(std::vector<pose_editor::VoiceSpec> const& specs, unsigned id)
    {
      for (size_t k = 0; k < specs.size(); ++k)
        if (specs[k].Id == id)
          return (int)k;
      return -1;
    }

    bool VoicePicked(int held, unsigned id)
    {
      for (SecPick const& p : g_SecPicks)
        if (p.Voice && p.Held == held && p.Id == id)
          return true;
      return false;
    }

    // A section as the row shows it: its length (one not read yet: VoiceUnreadLength)
    double VoiceShownLength(pose_editor::VoiceSpec const& s)
    {
      return s.Length > 0.0 ? s.Length : pose_editor::VoiceUnreadLength;
    }

    bool SameVoice(pose_editor::VoiceSpec const& a, pose_editor::VoiceSpec const& b)
    {
      return a.Id == b.Id && a.Start == b.Start && a.In == b.In && a.Length == b.Length && a.Heard == b.Heard &&
        a.Volume == b.Volume && a.Jaw == b.Jaw && a.Lips == b.Lips && a.Closure == b.Closure &&
        a.Smoothing == b.Smoothing && a.Lead == b.Lead && a.Life == b.Life && a.Blinks == b.Blinks &&
        a.Brows == b.Brows && a.Head == b.Head && a.Eyes == b.Eyes && a.LookAway == b.LookAway &&
        a.HoldGaze == b.HoldGaze && a.Take == b.Take && a.Feel == b.Feel && a.FeelStrength == b.FeelStrength &&
        a.FeelFollow == b.FeelFollow && a.FeelComes == b.FeelComes && a.FeelUneven == b.FeelUneven &&
        a.FeelLeftStronger == b.FeelLeftStronger && a.FeelAuto == b.FeelAuto && a.FeelSure == b.FeelSure;
    }

    bool SameVoices(std::vector<pose_editor::VoiceSpec> const& a, std::vector<pose_editor::VoiceSpec> const& b)
    {
      if (a.size() != b.size())
        return false;
      for (size_t k = 0; k < a.size(); ++k)
        if (!SameVoice(a[k], b[k]))
          return false;
      return true;
    }

    // A posed character's Voices row's name from its Animation row's ("X: Animation" to "X: Voices")
    std::string VoicesName(std::string const& animName)
    {
      const std::string tail = ": Animation";
      if (animName.size() >= tail.size() && animName.compare(animName.size() - tail.size(), tail.size(), tail) == 0)
        return animName.substr(0, animName.size() - tail.size()) + ": Voices";
      return animName + " (Voices)";
    }

    void SecMade(unsigned serial, std::string const& what)
    {
      if (serial == 0)
        return;
      g_SecOrder[serial] = ++g_EditCount;
      g_LastEditAt = g_EditCount;
      g_SecMade[serial] = what;
      Bound(g_SecOrder);
      Bound(g_SecMade);
    }

    std::string SecWhat(unsigned serial)
    {
      auto at = g_SecMade.find(serial);
      return at == g_SecMade.end() ? std::string("a change to its sections") : at->second;
    }

    bool SameSection(anim_sections::Section const& a, anim_sections::Section const& b)
    {
      return a.Start == b.Start && a.Length == b.Length && a.ClipFrom == b.ClipFrom && a.ClipTo == b.ClipTo &&
        a.Phase == b.Phase && a.Rate == b.Rate && a.Reverse == b.Reverse && a.Weight == b.Weight &&
        a.AutoEaseIn == b.AutoEaseIn && a.AutoEaseOut == b.AutoEaseOut && a.EaseIn == b.EaseIn &&
        a.EaseOut == b.EaseOut && a.EaseShape == b.EaseShape && a.Finished == b.Finished;
    }

    bool SameSpecs(std::vector<pose_editor::AnimSpec> const& a, std::vector<pose_editor::AnimSpec> const& b)
    {
      if (a.size() != b.size())
        return false;
      for (size_t k = 0; k < a.size(); ++k)
        if (a[k].Id != b[k].Id || a[k].CopyOf != b[k].CopyOf || !SameSection(a[k].S, b[k].S) ||
          a[k].Hips != b[k].Hips || a[k].Match[0] != b[k].Match[0] || a[k].Match[1] != b[k].Match[1])
          return false;
      return true;
    }

    // A row's sections replaced (its revision as read): one Undo step, what it did kept for the toolbar's tips; said
    // when the row changed just then. True: done
    bool SetRow(int held, unsigned revision, std::vector<pose_editor::AnimSpec> const& specs, std::string const& what)
    {
      unsigned serial = 0;
      if (!pose_editor::SetAnimSections(held, revision, specs, true, &serial))
      {
        Say("The Animation row changed just then (the Pose window, or a clip read for it): nothing was done.");
        return false;
      }
      SecMade(serial, what);
      return true;
    }

    // A Voices row's sections replaced (its revision as read): one Undo step; said when the row changed just then
    bool SetVoices(int held, unsigned revision, std::vector<pose_editor::VoiceSpec> const& specs, std::string const& what)
    {
      unsigned serial = 0;
      if (!pose_editor::SetVoiceSections(held, revision, specs, true, &serial))
      {
        Say("The Voices row changed just then (the Pose window's Voice tab, or a file read for it): nothing was done.");
        return false;
      }
      SecMade(serial, what);
      return true;
    }

    // The sections picked deleted, each row in one step (a Voices row's too)
    void DeletePicked()
    {
      std::vector<int> rows;
      for (SecPick const& p : g_SecPicks)
        if (std::find(rows.begin(), rows.end(), p.Held) == rows.end())
          rows.push_back(p.Held);
      for (int held : rows)
      {
        pose_editor::TimelineRow const* row = AnimRowFor(held);
        if (!row)
          continue;
        std::vector<pose_editor::AnimSpec> next;
        size_t gone = 0;
        for (pose_editor::AnimSpec const& spec : row->Sections)
          if (SecPicked(held, spec.Id))
            ++gone;
          else
            next.push_back(spec);
        if (gone > 0)
          SetRow(held, row->Revision, next, gone == 1 ? "Delete a section" : "Delete sections");
      }
      for (int held : rows)
      {
        pose_editor::TimelineRow const* row = VoiceRowFor(held);
        if (!row)
          continue;
        std::vector<pose_editor::VoiceSpec> next;
        size_t gone = 0;
        for (pose_editor::VoiceSpec const& spec : row->Voices)
          if (VoicePicked(held, spec.Id))
            ++gone;
          else
            next.push_back(spec);
        if (gone > 0)
          SetVoices(held, row->Revision, next, gone == 1 ? "Delete a voice" : "Delete voices");
      }
      if (!g_SecPicks.empty())
      {
        g_KeysUsedAt = GetTickCount64();   // (the track's keys still wait a moment: a key read on its own thread)
        g_KeysKept = true;
      }
      g_SecPicks.clear();
    }

    // BeginPopup for the window's own menus and lists: one grown past the display's bottom scrolls, past its right it
    // goes left
    bool BeginOwn(char const* id)
    {
      ImGuiContext& g = *GImGui;
      int level = g.CurrentPopupStack.Size;
      ImGuiWindow* open = level < g.OpenPopupStack.Size && g.OpenPopupStack[level].PopupId == ImGui::GetID(id) ?
        g.OpenPopupStack[level].Window : nullptr;
      ImVec2 most = g.IO.DisplaySize;
      bool placed = open && open->HiddenFrames == 0;
      if (placed)
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(FLT_MAX, (std::max)(ImGui::GetFontSize() * 8.f,
          most.y - open->Pos.y)));
      if (!ImGui::BeginPopup(id, ImGuiWindowFlags_HorizontalScrollbar))
        return false;
      // (not under a held slider: its value would jump)
      if (placed && !ImGui::IsAnyItemActive() && open->Pos.x + open->Size.x > most.x)
        open->PosFloat.x = (std::max)(0.f, most.x - open->Size.x);
      if (placed && !ImGui::IsAnyItemActive() && open->Pos.y + open->Size.y > most.y)
        open->PosFloat.y = (std::max)(0.f, most.y - open->Size.y);
      return true;
    }

    // One of the window's own menus or lists is open (inside its Begin)
    bool OwnPopupOpen()
    {
      for (char const* id : { "##TlKeyMenu", "##TlCamMenu", "##TlAnimMenu", "##TlAnimAdd", "##TlAnimProps",
          "Snap###TlSnap", "##TlLoadMenu", "##TlAdd", "##TlCutMenu", "##TlCutAdd", "##TlLookMenu", "##TlLookProps",
          "##TlLightMenu", "##TlLightProps", "##TlVoiceMenu", "##TlVoiceProps", "##TlKeysMenu" })
        if (ImGui::IsPopupOpen(id))
          return true;
      return false;
    }

    // The window's Delete deletes the sections picked: in front, nothing held or typed, its keys not let go, none of
    // its own menus or lists open (inside its Begin)
    bool DeleteActs()
    {
      return !g_SecPicks.empty() && g_Hold == Hold_None && !g_KeysLetGo &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !ImGui::IsAnyItemActive() && !OwnPopupOpen();
    }
  }

  void EndTyping()
  {
    ImGuiIO const& io = ImGui::GetIO();
    if (!g_Typing.On || !g_Typing.Seen || !(io.MouseClicked[0] || io.MouseClicked[1]) ||
      ImGui::GetFrameCount() - g_DrawnFrame > 1)
      return;
    ValueBox const* box = BoxOf(g_Typing.At.Light, g_Typing.At.Row);
    ImGuiWindow const* over = ImGui::GetCurrentContext()->HoveredRootWindow;
    bool on = over && over == ImGui::FindWindowByName("Timeline###CtTimeline") && OverTyping();
    if (box && !on)
    {
      SetTyped();
      if (io.MouseClicked[0])
        ImGui::ClearActiveID();   // (else a title bar or the picture misses the press)
    }
  }

  void SetOpen(bool open)
  {
    bool opened = open && !g_Open;
    g_Open = open;
    // (2a.1: opened or closed: they're no longer kept; closed, they don't follow it)
    if (!open)
      SetFollow(false, true);
    else if (opened)
      LeaveKept();
  }

  bool IsOpen()
  {
    return g_Open;
  }

  bool PreviewTime(double& time)
  {
    unsigned long long at = g_PreviewAt.load();
    if (at == 0 || GetTickCount64() - at > PreviewHoldMs)
      return false;
    time = g_Time.load();
    return true;
  }

  bool PreviewDrawn(double& time)
  {
    int drawn = g_PreviewFrame.load(), now = ImGui::GetFrameCount();
    if (now - drawn < 0 || now - drawn > 1)
      return false;
    time = g_Time.load();
    return true;
  }

  bool HoldsTrackKeys()
  {
    unsigned long long at = g_HoldsKeysAt.load();
    return at != 0 && GetTickCount64() - at <= 250;
  }

  bool HoldsDeleteKey()
  {
    unsigned long long at = g_DeleteHeldAt.load();
    return at != 0 && GetTickCount64() - at <= 250;
  }

  bool HoldsCtrl()
  {
    // (one used here, let go: 300 ms more, while Move down eases out)
    bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    unsigned long long at = down ? g_CtrlHeldAt.load() : g_CtrlUsedAt.load();
    return at != 0 && GetTickCount64() - at <= (down ? 250ull : 300ull);
  }

  void FogSettings(tl_lights::State& s)
  {
    float place[3], aim[3];
    bool tips = g_Tips;
    g_Tips = true;
    FogProps(s, CameraView(place, aim), false);
    g_Tips = tips;
  }

  double PoseTrackTime(int shownTrack, double shownLength, int& kept)
  {
    kept = pose_editor::KeptNot;
    // (2a.2: all of it under the playhead's lock: a hold and its clamp, closing and its release, are seen together; a
    // move the render thread makes is before the hand-off (none then) or after it (it stays))
    std::lock_guard<std::mutex> lock(g_PlayheadMutex);
    if (!g_PosesFollow.load())
      return -1.0;
    // (2a.1, 2a.2) kept at a time the playhead isn't at: put on the playhead, once, as soon as the track shown can
    // take it; else that time, and why
    double at = g_KeptAt.load();
    if (g_Kept.load() && at >= 0.0)
    {
      int why = KeptWhy(shownTrack, shownLength);
      if (why != pose_editor::KeptNot)
      {
        kept = why;
        return at;
      }
      g_Kept = false;
      g_Time = at;
    }
    double time = g_Time.load();
    return time >= 0.0 ? time : -1.0;
  }

  void FollowTrackTime(double time)
  {
    std::lock_guard<std::mutex> lock(g_PlayheadMutex);
    if (g_PosesFollow.load() && std::isfinite(time) && time >= 0.0)
    {
      g_Kept = false;
      g_Time = time;
    }
  }

  void SequencePlays(double time, double shotTime, int shotTrack)
  {
    std::lock_guard<std::mutex> lock(g_PlayheadMutex);
    // (not followed now (closed, folded, or the track under two keyframes): showing it again gives them the
    // playhead's time at once, as opening it does)
    if (!g_PosesFollow.load() || !std::isfinite(time) || time < 0.0 || time > MaxLength)
    {
      g_Kept = false;   // (2a.3: past MaxLength, no track could take that time back)
      return;
    }
    g_KeptAt = time;
    // (the same time in the shot it's on: its first one, nothing before it counted; that shot's track can show it)
    g_KeptTrack = time == shotTime ? shotTrack : KeptNoTrack;
    g_Kept = true;
  }

  void DrawWindow()
  {
    if (!g_Open)
    {
      g_PreviewAt = 0;
      g_PreviewFrame = -100;
      g_HoldsKeysAt = 0;
      g_DeleteHeldAt = 0;
      g_CtrlHeldAt = 0;
      g_CtrlClaim = false;
      g_KeysKept = false;
      g_CtrlWasDown = CtrlDown();   // (a Ctrl down when it's back isn't one gone down here)
      SetFollow(false, true);
      g_TakesPoses = g_TakeSaid = g_TakeToSay = false;
      g_KeysLetGo = false;   // (1a.4: closed, by its X or the CAMERA tab's button: opened again, it holds its keys)
      g_SeenRows.clear();    // (2c.1)
      g_FileBusy = -1;
      g_CamProps = false;
      g_Typing.On = false;
      return;
    }
    DrawCamProps();
    ImGuiIO& io = ImGui::GetIO();
    ImGuiStyle const& style = ImGui::GetStyle();
    float font = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(font * 60.f, font * 22.f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(font * 36.f, font * 12.f), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::Begin("Timeline###CtTimeline", &g_Open, ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse))
    {
      ImGui::End();
      g_PreviewAt = 0;
      g_PreviewFrame = -100;
      g_HoldsKeysAt = 0;
      g_DeleteHeldAt = 0;
      g_CtrlHeldAt = 0;
      g_CtrlClaim = false;
      g_KeysKept = false;
      g_CtrlWasDown = CtrlDown();   // (a Ctrl down when it's back isn't one gone down here)
      SetFollow(false, true);
      g_TakesPoses = g_TakeSaid = g_TakeToSay = false;
      g_SeenRows.clear();    // (2c.1)
      g_FileBusy = -1;
      g_Typing.On = false;
      return;
    }

    g_WinPos = ImGui::GetWindowPos();
    g_WinSize = ImGui::GetWindowSize();
    // A value being typed in: the window's first item, drawn over the rest
    bool typing = g_Typing.On;
    if (typing)
    {
      ImGui::GetWindowDrawList()->ChannelsSplit(2);
      ImGui::GetWindowDrawList()->ChannelsSetCurrent(1);
      DrawTyping();
      ImGui::GetWindowDrawList()->ChannelsSetCurrent(0);
    }

    // ---- What there is (under the camera manager's lock, copied)
    double timeBeforeLook = g_Time.load();   // (2a.1)
    if (g_CameraLanesSwitch)
    {
      g_CameraLanesOpen = !g_CameraLanesOpen;
      g_CameraLanesSwitch = false;
    }
    View v;
    WithPlayer([&](TrackPlayer& player, bool cameraOn) { Look(player, cameraOn, v); });
    if (!v.Dragging)
      SeeSteps(v);
    int count = (int)v.Keys.size();
    // the game's voice lines made since they were picked, each added where it was picked (before this frame's rows)
    // once nothing is held or typed and no menu of this window is open
    if (io.MouseClicked[0] || io.MouseClicked[1])
      ++g_Clicks;
    game_voices::Made made;
    while (g_Hold == Hold_None && !ImGui::IsAnyItemActive() && !OwnPopupOpen() && game_voices::TakeMade(made))
    {
      std::string said;
      unsigned serial = 0, id = 0;
      if (!made.Ok)
        Say(made.File + " couldn't be made: " + made.Why);
      else if (pose_editor::AddVoiceSection(made.HeldId, made.File, made.At, said, &serial, &id))
      {
        SecMade(serial, "Add " + made.File);
        if (made.Tag == g_Clicks)
          g_PickNewestVoice = SecPick{ made.HeldId, id, true };
        Done(said.empty() ? "Added " + made.File + "." : said);
      }
      else
        Say(made.File + " was made but not added: " + (said.empty() ? std::string("its character isn't posed now.") : said));
    }
    // (what else runs on the track's clock: the pose's lock, then the camera manager's, each alone)
    if (!pose_editor::TimelineRows(g_PoseRows))
      g_PoseRows.clear();
    g_mainHandle->GetCameraManager()->TimelineReplay(g_Replay);
    // (2c.1) the sections picked that are still there; each Animation row's newest step's order, made elsewhere (the
    // Pose window's Add to the Timeline, a clip read for it) as first seen here
    auto keepPicks = [&]()
    {
      g_SecPicks.erase(std::remove_if(g_SecPicks.begin(), g_SecPicks.end(), [](SecPick const& p)
      {
        if (p.Voice)
        {
          pose_editor::TimelineRow const* row = VoiceRowFor(p.Held);
          return !row || VoiceIndex(row->Voices, p.Id) < 0;
        }
        pose_editor::TimelineRow const* row = AnimRowFor(p.Held);
        return !row || SpecIndex(row->Sections, p.Id) < 0;
      }), g_SecPicks.end());
      // (a row's newest step not seen yet: a file's Add this window asked for, landed now: made now (and picked); one
      // this window's own Undo showed, or on a row met just now (the window opened): an old step, 0; else one made
      // elsewhere (the Pose window's Add to the Timeline): the newest, and a change; the reviews of 2c.1)
      for (pose_editor::TimelineRow const& row : g_PoseRows)
      {
        if (row.What != pose_editor::TimelineRow::Animation)
          continue;
        bool met = std::find(g_SeenRows.begin(), g_SeenRows.end(), row.HeldId) != g_SeenRows.end();
        if (!met)
          g_SeenRows.push_back(row.HeldId);
        if (row.UndoTop == 0 || g_SecOrder.count(row.UndoTop))
          continue;
        auto pending = g_SecPending.find(row.UndoTop);
        if (pending != g_SecPending.end())
        {
          SecMade(row.UndoTop, pending->second);
          g_SecPending.erase(pending);
          g_PickNewestHeld = row.HeldId;
        }
        else if (row.HeldId == g_SecRevealHeld || !met)
          g_SecOrder[row.UndoTop] = 0;
        else
        {
          g_SecOrder[row.UndoTop] = ++g_EditCount;
          g_LastEditAt = g_EditCount;
        }
        Bound(g_SecOrder);
      }
      // (the section just added picked, as UE5 picks what it adds: Ctrl+Z here then takes it back)
      if (g_PickNewestHeld != 0)
      {
        pose_editor::TimelineRow const* row = AnimRowFor(g_PickNewestHeld);
        if (row && !row->Sections.empty())
        {
          g_SecPicks.assign(1, SecPick{ g_PickNewestHeld, row->Sections.back().Id });
          g_Selected.clear();
        }
        g_PickNewestHeld = 0;
      }
      // and a voice section just added
      if (g_PickNewestVoice.Held != 0)
      {
        pose_editor::TimelineRow const* row = VoiceRowFor(g_PickNewestVoice.Held);
        if (row && VoiceIndex(row->Voices, g_PickNewestVoice.Id) >= 0)
        {
          g_SecPicks.assign(1, g_PickNewestVoice);
          g_Selected.clear();
        }
        g_PickNewestVoice = SecPick();
      }
    };
    keepPicks();
    bool secChanged = false;   // (a section edited this frame: the rows read again before they're drawn)
    // The selection belongs to that track while it has that many keyframes (else another change made it others')
    if (v.Track != g_SelectedTrack || count != g_SelectedCount)
    {
      g_Selected.clear();
      g_SelectedTrack = v.Track;
      g_SelectedCount = count;
    }
    // (1a.3) The track's keys: let go by a click outside this window and its own popups, held again by a click on them
    // (worked out at the end, once they're drawn: ownPopupHovered)
    bool ownPopupHovered = false;
    // (a length the view can show: a typed one past a million seconds is shown to there)
    double length = std::isfinite(v.Length) && v.Length > 0.0 ? (std::min)(v.Length, MaxLength) : 0.0;
    double fitStart = -length * 0.03 - 0.1;
    double fitSpan = Clamp(length * 1.06 + 0.2, 1.0, MaxSpan);
    // The playhead follows a playing track; else it previews, within the track
    double now = timeBeforeLook;
    if (v.Playing && !v.Sequence)
      now = v.Time;
    if (!(now >= 0.0))
      now = 0.0;
    bool clamped = !v.Playing && now > length;
    if (clamped)
      now = length;
    // (2a.1: not over a follow or hand-off the game thread made since; 2a.2: clamped, posed characters kept at the
    // time they had)
    StorePlayhead(timeBeforeLook, now, clamped, v.CameraOn);
    if (!g_ViewFitted && length > 0.0)
    {
      g_ViewStart = fitStart;
      g_ViewSpan = fitSpan;
      g_ViewFitted = true;
    }

    Ask a;
    a.Track = v.Track;
    a.Count = count;
    // The right-click menu's choice of the frame before
    if (g_MenuSetMove >= 0 || g_MenuDelete)
    {
      a.SetMove = g_MenuSetMove;
      a.Delete = g_MenuDelete;
      a.EditKeys = g_Selected;
      g_MenuSetMove = -1;
      g_MenuDelete = false;
    }
    // (the playhead moved: into a track playing, it's sought there; never into a shot sequence playing, whose time
    // isn't this one)
    bool playheadMoved = false;   // (with the camera cuts on, the cut's camera there is the one edited)
    auto goTo = [&](double t)
    {
      playheadMoved = true;
      now = Clamp(t, 0.0, length);
      {
        // (2a.1: a move takes posed characters from where they were kept; under the playhead's lock, so the game
        // thread's hand-off (PoseTrackTime) comes before it or not at all)
        std::lock_guard<std::mutex> lock(g_PlayheadMutex);
        g_Kept = false;
        g_Time = now;
      }
      if (v.Playing && !v.Sequence)
      {
        a.Seek = true;
        a.SeekTo = now;
      }
    };
    if (g_MenuPlayhead && g_MenuKey >= 0 && g_MenuKey < count)
      goTo(v.Keys[(size_t)g_MenuKey].Time);
    g_MenuPlayhead = false;

    // ---- The toolbar: the transport, the time, Undo / Redo, the snap, the view
    float alpha = style.Alpha * 0.4f;
    // (why: said at a click while it can't be pressed)
    auto button = [&](char const* label, bool can, char const* tip, char const* why = nullptr)
    {
      if (!can)
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
      bool pressed = ImGui::Button(label);
      if (!can)
        ImGui::PopStyleVar();
      if (tip)
        Tip(tip);
      if (pressed && !can && why)
        Say(why);
      return pressed && can;
    };
    char const* sequencePlays = v.Sequence ? "The shot sequence plays: stop it to move the playhead." : nullptr;
    char const* noKeys = v.Sequence ? sequencePlays : "No keyframes yet.";
    // (the toolbar's next group on this line when it fits, else on the next: a narrow window wraps it)
    float toolbarRight = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    auto nextTo = [&](float width, float gap)
    {
      if (ImGui::GetItemRectMax().x + gap + width <= toolbarRight)
        ImGui::SameLine(0.f, gap);
    };
    auto buttonWidth = [&](char const* label)
    {
      return ImGui::CalcTextSize(label, nullptr, true).x + style.FramePadding.x * 2.f;
    };
    bool moveable = !v.Sequence;   // (the playhead: not while a shot sequence plays)
    // The camera cuts on: Play plays them (each cut's camera needs a keyframe)
    bool cutsOn = v.Cuts.Row && v.Cuts.On && !v.Cuts.Cuts.empty();
    if (g_GoToKeyAt >= 0.0 && moveable && !cutsOn && !v.Playing)
      goTo(g_GoToKeyAt);
    g_GoToKeyAt = -1.0;
    std::string cutsBlocked;
    for (track_files::Cut const& cut : v.Cuts.Cuts)
      if (cutsBlocked.empty() && (cut.Track < 0 || cut.Track >= (int)v.Cameras.size() ||
        v.Cameras[(size_t)cut.Track].Times.empty()))
        cutsBlocked = cut.Track >= 0 && cut.Track < (int)v.Cameras.size() ? v.Cameras[(size_t)cut.Track].Name : "?";
    bool canPlay = v.CameraOn && !v.Sequence && (cutsOn ? cutsBlocked.empty() : count >= 2);
    // Add: a camera, the Camera cuts row, the Looks row, a light, a character
    if (button("+ Add###TlAddMenu", true, "Adds to the Timeline: a camera (a new camera track at the camera's view "
        "now), the Camera cuts row (which camera is seen when), the Looks row (the VISUALS effects changed for a "
        "time), or a light keyed over time; Character opens the Pose window's list of the game's characters."))
      g_AddMenuAsked = true;
    nextTo(buttonWidth("|<"), style.ItemSpacing.x);
    if (button("|<", moveable, "To the start.", sequencePlays))
      goTo(0.0);
    ImGui::SameLine();
    if (button("<", moveable && count > 0, "To the keyframe before the playhead.", noKeys))
    {
      double before = -1.0;
      for (auto const& k : v.Keys)
        if (k.Time < now - 1e-4)
          before = k.Time;
      if (before >= 0.0)
        goTo(before);
    }
    ImGui::SameLine();
    // (its tip by what it does now: Stop while something plays; else why Play can't, or what it does)
    std::string cameraKey = g_mainHandle->GetInputSystem()->GetKeyName(Action::ToggleCamera);
    std::string playTip = v.Playing ? std::string(v.Sequence ? "Stops the shot sequence." : v.CutsPlaying ?
      "Stops the camera cuts." : "Stops the track.") : cutsOn ? (!v.CameraOn ? "Turn the camera on (" + cameraKey +
      ") to play the camera cuts." : !cutsBlocked.empty() ? cutsBlocked + " has no keyframe: the camera cuts can't play "
      "(the Camera cuts row's tick turns them off)." : std::string("Plays the camera cuts from the playhead (from the "
      "start when the playhead is at their end): each cut's camera in turn, on the Timeline's one clock; a replay "
      "playing along goes to the same moment.")) :
      !v.CameraOn ? (count < 2 ? "The track needs two keyframes, and the camera on (" + cameraKey + "), to play." :
      "Turn the camera on (" + cameraKey + ") to play the track.") : count < 2 ?
      std::string("The track needs two keyframes to play.") : std::string("Plays this track from the playhead (from "
      "the start when the playhead is at the end; not the shot sequence); the camera follows it, and a replay playing "
      "along goes to the same moment.");
    if (button(v.Playing ? "Stop###TlPlay" : "Play###TlPlay", v.Playing || canPlay, playTip.c_str(), playTip.c_str()))
    {
      if (v.Playing)
        a.Stop = true;
      else
      {
        a.Play = true;
        a.SeekTo = now >= v.Length - 1e-6 ? 0.0 : now;
      }
    }
    ImGui::SameLine();
    if (button(v.Paused ? "Resume###TlPause" : "Pause###TlPause", v.Playing, "Holds the track where it is (the "
        "camera stays on that moment), or carries on.", "Nothing plays."))
      a.Pause = true;
    ImGui::SameLine();
    if (button(">", moveable && count > 0, "To the keyframe after the playhead.", noKeys))
    {
      for (auto const& k : v.Keys)
        if (k.Time > now + 1e-4)
        {
          goTo(k.Time);
          break;
        }
    }
    ImGui::SameLine();
    if (button(">|", moveable, "To the end.", sequencePlays))
      goTo(length);
    char nowText[48], lengthText[48], timeLine[112];
    TimeText(now, nowText, sizeof(nowText));
    TimeText(v.Length, lengthText, sizeof(lengthText));
    _snprintf_s(timeLine, sizeof(timeLine), _TRUNCATE, "%s / %s", nowText, lengthText);
    // (in a room of its own width, so the groups after it don't shift while it plays)
    float timeWidth = ImGui::CalcTextSize(timeLine).x;
    float timeRoom = (std::max)(timeWidth, ImGui::CalcTextSize("0:00.00 / 0:00.00").x);
    nextTo(timeRoom, style.ItemSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(timeLine);
    if (timeRoom > timeWidth)
    {
      ImGui::SameLine(0.f, 0.f);
      ImGui::Dummy(ImVec2(timeRoom - timeWidth, 1.f));
    }
    // Undo / Redo: the newest step, wherever it was made (SeeSteps)
    unsigned undoTop = v.Undo.empty() ? 0u : v.Undo.back();
    unsigned redoTop = v.Redo.empty() ? 0u : v.Redo.back();
    bool canUndo = undoTop != 0 && !v.Playing && !v.Dragging;
    bool canRedo = redoTop != 0 && !v.Playing && !v.Dragging;
    std::string undoKey = g_mainHandle->GetInputSystem()->GetKeyName(Action::Track_Undo);
    std::string redoKey = g_mainHandle->GetInputSystem()->GetKeyName(Action::Track_Redo);
    std::string undoTip = canUndo ? "Undoes: " + MadeWhat(undoTop) + "." : v.Playing && undoTop != 0 ?
      std::string("Stop the track to undo.") : std::string("Nothing to undo.");
    std::string redoTip = canRedo ? "Redoes: " + MadeWhat(redoTop) + "." : v.Playing && redoTop != 0 ?
      std::string("Stop the track to redo.") : std::string("Nothing to redo.");
    // (2c.1) the Animation rows' newest steps (any: made here, or by the Pose window's Add to the Timeline): the newest
    // of them against the camera's, by when each was made (Redo: by when this window undid each); none while a section
    // is held
    int secUndoHeld = 0, secRedoHeld = 0;
    unsigned secUndo = 0, secRedo = 0;
    unsigned long long secUndoAt = 0, secRedoAt = 0;
    std::string secUndoRow, secRedoRow;
    bool secUndoVoices = false, secRedoVoices = false;   // a step of its Voices row
    for (pose_editor::TimelineRow const& row : g_PoseRows)
    {
      if (row.What != pose_editor::TimelineRow::Animation)
        continue;
      if (row.UndoTop != 0)
      {
        unsigned long long at = g_SecOrder.count(row.UndoTop) ? g_SecOrder[row.UndoTop] : 0;
        if (secUndo == 0 || at > secUndoAt)
        {
          secUndo = row.UndoTop;
          secUndoAt = at;
          secUndoHeld = row.HeldId;
          secUndoVoices = row.UndoTopVoices;
          secUndoRow = secUndoVoices ? VoicesName(row.Name) : row.Name;
        }
      }
      if (row.RedoTop != 0)
      {
        unsigned long long at = g_SecUndone.count(row.RedoTop) ? g_SecUndone[row.RedoTop] : 0;
        if (secRedo == 0 || at > secRedoAt)
        {
          secRedo = row.RedoTop;
          secRedoAt = at;
          secRedoHeld = row.HeldId;
          secRedoVoices = row.RedoTopVoices;
          secRedoRow = secRedoVoices ? VoicesName(row.Name) : row.Name;
        }
      }
    }
    bool secHeld = g_Hold == Hold_Section || g_Hold == Hold_Voice;
    // (the review of 2c.1) against the newest camera step, anywhere in the player's Undo (and the one undone last, in
    // its Redo): a row's older step waits while that one can't be undone now (a track playing), the button then off
    unsigned long long camUndoAt = 0, camRedoAt = 0;
    for (unsigned serial : v.Undo)
      if (g_MadeOrder.count(serial))
        camUndoAt = (std::max)(camUndoAt, g_MadeOrder[serial]);
    for (unsigned serial : v.Redo)
      if (g_CamUndone.count(serial))
        camRedoAt = (std::max)(camRedoAt, g_CamUndone[serial]);
    bool undoSec = secUndo != 0 && !secHeld && (camUndoAt == 0 || secUndoAt > camUndoAt);
    // (Redo: only what was undone after the newest change of either kind, as one history would have it)
    bool redoSec = secRedo != 0 && !secHeld && (camRedoAt == 0 || secRedoAt > camRedoAt) && secRedoAt > g_LastEditAt;
    if (canRedo && g_CamUndone.count(redoTop) && g_CamUndone[redoTop] < g_LastEditAt)
    {
      canRedo = false;
      redoTip = "A change was made after that was undone: nothing to redo.";
    }
    if (undoSec)
      undoTip = std::string(secUndoVoices ? "Undoes the Voices row's last change: " : "Undoes the Animation row's last "
        "change: ") + SecWhat(secUndo) + " (" + secUndoRow + ").";
    if (redoSec)
      redoTip = "Redoes: " + SecWhat(secRedo) + " (" + secRedoRow + ").";
    float gap = font * 1.2f;
    // (kept after its Delete of sections, Undo or Redo: until a click, another window in front, a let go or a gap)
    if (io.MouseClicked[0] || io.MouseClicked[1] || io.MouseClicked[2] || g_KeysLetGo ||
      !ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || GetTickCount64() - g_LastDrawnAt > 250)
      g_KeysKept = false;
    // Ctrl+Z / Ctrl+Y here, as the buttons, while this window holds the track's keys: the track's own Undo / Redo keys
    // wait then, so nothing is done twice (Shift and Alt read as Ctrl is)
    bool keysHere = HoldsTrackKeys() && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      !ImGui::IsAnyItemActive() && CtrlDown() && !io.KeyShift && !io.KeyAlt &&
      (GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0 && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0;
    bool ctrlZ = keysHere && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Z), false);
    bool ctrlY = keysHere && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Y), false);
    if (ctrlZ || ctrlY)
      g_KeysUsedAt = GetTickCount64();   // (the track's keys still wait a moment, as after Delete)
    nextTo(buttonWidth("Undo") + style.ItemSpacing.x + buttonWidth("Redo"), gap);
    if (button("Undo###TlUndo", canUndo || undoSec, undoTip.c_str(), undoTip.c_str()) ||
      (ctrlZ && (canUndo || undoSec)))
    {
      g_KeysKept = true;
      if (!undoSec)
        a.Undo = undoTop;
      else if (pose_editor::AnimUndo(secUndoHeld, secUndo, false))
      {
        g_SecUndone[secUndo] = ++g_EditCount;
        g_SecRevealHeld = secUndoHeld;
        Bound(g_SecUndone);
        Done("Undone: " + SecWhat(secUndo) + ".");
        secChanged = true;
      }
      else
        Say(secUndoVoices ? "Not undone: the Voices row changed just then." :
          "Not undone: the Animation row changed just then.");
    }
    ImGui::SameLine();
    if (button("Redo###TlRedo", canRedo || redoSec, redoTip.c_str(), redoTip.c_str()) ||
      (ctrlY && (canRedo || redoSec)))
    {
      g_KeysKept = true;
      if (!redoSec)
        a.Redo = redoTop;
      else if (pose_editor::AnimUndo(secRedoHeld, secRedo, true))
      {
        g_SecOrder[secRedo] = ++g_EditCount;
        g_SecRevealHeld = secRedoHeld;
        Bound(g_SecOrder);
        Done("Redone: " + SecWhat(secRedo) + ".");
        secChanged = true;
      }
      else
        Say(secRedoVoices ? "Not redone: the Voices row changed just then." :
          "Not redone: the Animation row changed just then.");
    }
    nextTo(font * 7.5f + style.ItemInnerSpacing.x + ImGui::CalcTextSize("Snap").x, gap);
    ImGui::PushItemWidth(font * 7.5f);
    // (as ImGui::Combo draws it, with the list's hover seen: a click on it is on this window's own; 1a.3)
    const int snapCount = (int)(sizeof(SnapNames) / sizeof(SnapNames[0]));
    if (ImGui::BeginCombo("Snap###TlSnap", SnapNames[g_Snap >= 0 && g_Snap < snapCount ? g_Snap : 0]))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      for (int k = 0; k < snapCount; ++k)
      {
        ImGui::PushID((void*)(intptr_t)k);
        if (ImGui::Selectable(SnapNames[k], g_Snap == k))
          g_Snap = k;
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
    ImGui::PopItemWidth();
    Tip("Dragged keyframes and the playhead land on whole frames at this rate, and come to other "
      "keyframes and the playhead when near. Off: they go where they're put.");
    nextTo(ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize("Later ones follow").x,
      style.ItemSpacing.x);
    ImGui::Checkbox("Later ones follow###TlLater", &g_Later);
    Tip("A dragged keyframe takes every keyframe after it along, so the times between them stay.");
    nextTo(buttonWidth("Fit") + buttonWidth("-") + buttonWidth("+") + style.ItemSpacing.x * 2.f, style.ItemSpacing.x);
    if (button("Fit###TlFit", true, "Shows the whole track."))
    {
      g_ViewStart = fitStart;
      g_ViewSpan = fitSpan;
    }
    ImGui::SameLine();
    bool zoomOut = button("-###TlZoomOut", g_ViewSpan < MaxSpan, "Shows more of the time.",
      "That's the most time it shows.");
    ImGui::SameLine();
    bool zoomIn = button("+###TlZoomIn", g_ViewSpan > MinSpan, "Shows less of the time, nearer.",
      "That's as near as it goes.");
    // the Timeline's one file: the CAMERA tab's Save / Save as / Load (the same file, one at a time)
    TrackPlayer::FileState const& file = v.File;
    std::string fileBusy = file.Busy == track_files::Kind_Load && file.Answered ? "The file is read: it's loaded once "
      "the track is stopped and nothing is being changed (a field, or a dot dragged).\n\n" : file.Busy >= 0 &&
      file.Working ? std::string(file.Busy == track_files::Kind_Load ? "Reading the file...\n\n" : "Saving...\n\n") :
      file.Busy >= 0 ? "The file window is open: pick a file there (if it isn't in front, it's behind the game: "
      "Alt+Tab to it).\n\n" : std::string();
    std::string fileWhy = fileBusy.substr(0, fileBusy.find('\n'));
    char const* holds = "the whole Timeline (every camera track, the shot sequence, the Keyframe options, the camera cuts, "
      "the Looks row, the lights, and each posed character's keyframes, Animation and Voices rows)";
    nextTo(buttonWidth("Save...") + buttonWidth("Save as...") + buttonWidth("Load...") + style.ItemSpacing.x * 2.f, gap);
    std::string saveTip = fileBusy + "Saves " + holds + (file.SaveName.empty() ? std::string(" in a file you pick "
      "(Cinematic Tools\\Tracks to start with).") : " into " + file.SaveName + " again.");
    if (button(file.SaveName.empty() ? "Save...###TlSave" : "Save###TlSave", file.Busy < 0, saveTip.c_str(),
        fileWhy.c_str()))
      a.File = file.SaveName.empty() ? track_files::Kind_SaveAs : track_files::Kind_Save;
    ImGui::SameLine();
    std::string saveAsTip = fileBusy + "Saves " + holds + " in a file you pick; Save writes into that file from then "
      "on.";
    if (button("Save as...###TlSaveAs", file.Busy < 0, saveAsTip.c_str(), fileWhy.c_str()))
      a.File = track_files::Kind_SaveAs;
    ImGui::SameLine();
    std::string loadTip = fileBusy + (file.Playing ? "Stop the track to load.\n\n" : "") + "Everything: a saved "
      "file's camera tracks, cuts, looks and lights as the CAMERA tab's Load (in place of the empty first track, else "
      "added after these), and its posed characters on the posed ones they name, else on one with the same body (one "
      "with keyframes, edited bones or rows of its own keeps them). Only the posed characters: the file's posed "
      "characters alone, put over what they have.";
    if (button("Load...###TlLoad", file.Busy < 0 && !file.Playing, loadTip.c_str(), file.Busy < 0 ?
        "Stop the track to load." : fileWhy.c_str()))
      ImGui::OpenPopup("##TlLoadMenu");
    if (BeginOwn("##TlLoadMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      if (ImGui::MenuItem("Everything...###TlLoadAll"))
        a.File = track_files::Kind_Load;
      Tip("The file's camera tracks, cuts, looks, lights and posed characters.");
      if (ImGui::MenuItem("Only the posed characters...###TlLoadPosed"))
      {
        a.File = track_files::Kind_Load;
        a.FileCharactersOnly = true;
      }
      Tip("Each posed character in the file put on the posed one with the same name and body (else "
        "one with the same body), over its keyframes and rows (Undo puts them back: the Pose window's for keyframes, "
        "the Timeline's for rows). Nothing of the cameras, cuts, looks or lights.");
      ImGui::EndPopup();
    }
    // (2a.3; 2c.1, the check of 2a.3) what's kept for posed characters on the track's clock, always in sight (the
    // canvas's rows can leave its notes no room): drawn in the canvas's top-left cell, over the rows' names, so it
    // never takes a toolbar line and the canvas never jumps; "Kept at" and the time, true whatever holds it (the camera
    // off, a track under two keyframes, no row on the clock); its tooltip the kept note's why. Not while a track plays
    std::string keptWhy = !v.Playing ? KeptNote(v.Track, v.Length, v.CameraOn) : std::string();

    // ---- The canvas: the names, the ruler, the rows; under it the view's bar (the canvas gives way first)
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float barHeight = font * 0.9f;
    float canvasHeight = (std::max)(font * 2.5f, avail.y - barHeight - style.ItemSpacing.y);
    float scrollWidth = (float)(int)(font * 0.8f);   // (the rows' scroll bar's room, kept while they all fit)
    ImGui::InvisibleButton("##TlCanvas", ImVec2((std::max)(font * 10.f, avail.x) - scrollWidth, canvasHeight));
    bool canvasHovered = ImGui::IsItemHovered() && !OverTyping();   // (the field typed in is over it)
    ImVec2 c0 = ImGui::GetItemRectMin(), c1 = ImGui::GetItemRectMax();
    ImGui::SameLine(0.f, 0.f);
    ImGui::InvisibleButton("##TlScroll", ImVec2(scrollWidth, canvasHeight));
    bool scrollHovered = ImGui::IsItemHovered(), scrollHeld = ImGui::IsItemActive();
    bool scrollPressed = ImGui::IsItemClicked(0);
    float scrollRight = ImGui::GetItemRectMax().x;
    ImGui::InvisibleButton("##TlView", ImVec2((std::max)(font * 10.f, avail.x), barHeight));
    bool barHovered = ImGui::IsItemHovered();
    ImVec2 b0 = ImGui::GetItemRectMin(), b1 = ImGui::GetItemRectMax();

    // The rows' names, each value's box beside its name
    const char* const rowNames[] = { "", "Field of view", "Time of day", "Game speed", "Shake", "Motion blur",
      "Position X", "Position Y", "Position Z", "Pitch", "Yaw", "Roll" };
    float boxWidth = ImGui::CalcTextSize("-0000.00").x + font * 0.5f, labels = 0.f;
    for (char const* name : rowNames)
      labels = (std::max)(labels, font * (name[0] == 'P' ? 1.6f : 0.9f) + ImGui::CalcTextSize(name).x);
    for (char const* name : LightLaneNames)
      labels = (std::max)(labels, font * 1.9f + ImGui::CalcTextSize(name).x);
    float namesWidth = labels + font * 0.4f + boxWidth + font * 0.7f;
    float rulerHeight = font * 1.5f;
    float rowHeight = font * 1.4f;
    float k0 = c0.x + namesWidth, k1 = c1.x - font * 0.5f;   // the keys' area across
    float keysWidth = (std::max)(1.f, k1 - k0);
    float rowsTop = c0.y + rulerHeight;
    g_Geo = { c0, c1, b0, b1, k0, k1, rowsTop, rowHeight, ImVec2(c1.x + 2.f, rowsTop), ImVec2(scrollRight, c1.y) };

    // The rows: the track, then a row of values for each thing its keyframes set (the ones ticked)
    enum RowKind { Row_Keys, Row_Fov, Row_Time, Row_Speed, Row_Shake, Row_Blur, Row_X, Row_Y, Row_Z, Row_Pitch, Row_Yaw,
      Row_Roll };
    std::vector<int> rows = { Row_Keys };
    // (its lanes, opened by its arrow: where each keyframe is and how it's turned)
    if (g_CameraLanesOpen)
      for (int lane = Row_X; lane <= Row_Roll; ++lane)
        rows.push_back(lane);
    if (v.LockFov) rows.push_back(Row_Fov);
    if (v.LockTime && !util::IsMecmpLoaded()) rows.push_back(Row_Time);   // (MECMP keeps the clock)
    if (v.LockSpeed) rows.push_back(Row_Speed);
    if (v.LockShake) rows.push_back(Row_Shake);
    if (v.LockBlur) rows.push_back(Row_Blur);
    // The other rows under the camera's: the cuts, other cameras, pose rows (with open lanes), then the replay's
    std::vector<Extra> extras;
    int extraCount = 0;
    const int cameraRows = (int)rows.size();
    // The whole rows that fit (one at least); a row's top, another row's, the camera's rows' bottom (as scrolled)
    const int rowsFit = (std::max)(1, (int)((c1.y - rowsTop) / rowHeight));
    auto rowY = [&](int row) { return rowsTop + rowHeight * (float)(row - g_RowScroll); };
    auto extraY = [&](int index) { return rowY(cameraRows + index); };
    auto rowsBottom = [&]() { return (std::min)(c1.y, rowY(cameraRows)); };
    auto scrollMost = [&]() { return (std::max)(0, cameraRows + extraCount - rowsFit); };
    auto scrollTo = [&](int row) { g_RowScroll = (std::max)(0, (std::min)(row, scrollMost())); };
    auto listExtras = [&]()
    {
      extras.clear();
      g_LanesOpen.erase(std::remove_if(g_LanesOpen.begin(), g_LanesOpen.end(), [](int held)
        { return AnimRowFor(held) == nullptr; }), g_LanesOpen.end());
      if (v.Cuts.Row)
      {
        Extra e;
        e.Cuts = true;
        extras.push_back(e);
      }
      for (size_t t = 0; t < v.Cameras.size(); ++t)
        if ((int)t != v.Track)
        {
          Extra e;
          e.Camera = (int)t;
          extras.push_back(e);
        }
      if (v.Looks.Row)
      {
        Extra e;
        e.Looks = true;
        extras.push_back(e);
        // (its layers, the top one, the last section, first)
        if (g_LookLayersOpen)
          for (size_t k = v.Looks.Sections.size(); k-- > 0;)
          {
            e.LookLayer = (int)k;
            extras.push_back(e);
          }
      }
      g_LightLanesOpen.erase(std::remove_if(g_LightLanesOpen.begin(), g_LightLanesOpen.end(), [&](int uid)
        { return std::none_of(v.Lights.Lights.begin(), v.Lights.Lights.end(), [uid](tl_lights::Light const& l)
          { return l.Uid == uid; }); }), g_LightLanesOpen.end());
      for (size_t i = 0; i < v.Lights.Lights.size(); ++i)
      {
        Extra e;
        e.Light = (int)i;
        extras.push_back(e);
        tl_lights::Light const& l = v.Lights.Lights[i];
        if (LightLanesOpen(l.Uid))
          for (int lane = LLane_Brightness; lane < LLane_Count; ++lane)
            if (LightLaneShown(l, lane))
            {
              e.LightLane = lane;
              extras.push_back(e);
            }
      }
      g_CameraExtras = (int)extras.size();
      for (size_t p = 0; p < g_PoseRows.size(); ++p)
      {
        Extra e;
        e.Pose = (int)p;
        extras.push_back(e);
        if (g_PoseRows[p].What == pose_editor::TimelineRow::Animation && LanesOpen(g_PoseRows[p].HeldId))
          for (int lane = Lane_Travel; lane < Lane_Count; ++lane)
          {
            e.Lane = lane;
            extras.push_back(e);
          }
      }
      if (g_Replay.Has)
        extras.push_back(Extra());
      extraCount = (int)extras.size();
      scrollTo(g_RowScroll);   // (within them)
    };
    listExtras();
    // (an other row's pose row, null for the replay's; its lane)
    auto poseAt = [&](int index) -> pose_editor::TimelineRow const*
    {
      if (index < 0 || index >= (int)extras.size())
        return nullptr;
      int p = extras[(size_t)index].Pose;
      return p >= 0 && p < (int)g_PoseRows.size() ? &g_PoseRows[(size_t)p] : nullptr;
    };
    auto laneAt = [&](int index)
    {
      return index >= 0 && index < (int)extras.size() ? extras[(size_t)index].Lane : (int)Lane_Row;
    };
    // The Camera cuts row; another camera's row (its track, else -1)
    auto cutsAt = [&](int index)
    {
      return index >= 0 && index < (int)extras.size() && extras[(size_t)index].Cuts;
    };
    auto cameraAt = [&](int index)
    {
      int t = index >= 0 && index < (int)extras.size() ? extras[(size_t)index].Camera : -1;
      return t >= 0 && t < (int)v.Cameras.size() ? t : -1;
    };
    // The Looks row or one of its layers; a layer's section (else -1)
    auto looksAt = [&](int index)
    {
      return index >= 0 && index < (int)extras.size() && extras[(size_t)index].Looks;
    };
    auto lookLayerAt = [&](int index)
    {
      int k = looksAt(index) ? extras[(size_t)index].LookLayer : -1;
      return k >= 0 && k < (int)v.Looks.Sections.size() ? k : -1;
    };
    // A light's row or lane: the light's index (else -1), its lane
    auto lightAt = [&](int index)
    {
      int i = index >= 0 && index < (int)extras.size() ? extras[(size_t)index].Light : -1;
      return i >= 0 && i < (int)v.Lights.Lights.size() ? i : -1;
    };
    auto lightLaneAt = [&](int index)
    {
      return index >= 0 && index < (int)extras.size() ? extras[(size_t)index].LightLane : (int)LLane_Row;
    };
    // The replay's row (the one not a pose's, a camera's, the cuts', the looks' or a light's)
    auto replayAt = [&](int index)
    {
      return index >= 0 && index < (int)extras.size() && extras[(size_t)index].Pose < 0 && !extras[(size_t)index].Cuts &&
        extras[(size_t)index].Camera < 0 && !extras[(size_t)index].Looks && extras[(size_t)index].Light < 0;
    };
    // (the bottom of the last row shown, the camera's or the others')
    auto extraBottom = [&]() { return (std::min)(c1.y, extraY(extraCount)); };

    auto xOf = [&](double t) { return k0 + (float)((t - g_ViewStart) / g_ViewSpan) * keysWidth; };
    auto timeOf = [&](float x) { return g_ViewStart + (double)(x - k0) / keysWidth * g_ViewSpan; };
    float reach = font * 0.6f;
    // An other row's runs in the view: Count of them, n from First, a run at Start + n x Period (Period 0: the one run,
    // n 0). A looping one's only where they reach the track's time (they never play before 0 s); Bright: the first that
    // does (the one playing at 0 s, or after it). More than 200 in the view, or numbers past exact whole steps: Dense,
    // shown as one stretch (review 1: a counted loop never stalls on a huge typed start)
    struct Runs
    {
      bool Any = false, Dense = false;
      double First = 0.0, Bright = 0.0;
      int Count = 0;
    };
    auto runsOf = [&](double start, double runLength, double period)
    {
      Runs r;
      double lo = g_ViewStart, hi = g_ViewStart + g_ViewSpan;
      if (!(runLength > 0.0) || !std::isfinite(start) || !std::isfinite(runLength))
        return r;
      if (!(period > 0.0) || !std::isfinite(period))
      {
        r.Any = start < hi && start + runLength > lo;
        r.Count = r.Any ? 1 : 0;
        return r;
      }
      double from = (std::max)(lo, 0.0);
      if (!(hi > from))
        return r;
      r.First = std::floor((from - start - runLength) / period) + 1.0;
      double last = std::ceil((hi - start) / period) - 1.0;
      r.Bright = std::floor((0.0 - start - runLength) / period) + 1.0;
      r.Any = std::isfinite(r.First) && std::isfinite(last) && last >= r.First;
      r.Dense = r.Any && (last - r.First >= 200.0 || fabs(r.First) > 1e12 || fabs(last) > 1e12);
      r.Count = !r.Any ? 0 : r.Dense ? 1 : (int)(last - r.First) + 1;
      if (r.Dense)
      {
        // (as one stretch: from the first's start, Count 1, its length the whole of it)
        r.Bright = -1.0e300;
        r.First = (std::max)(from, start + r.First * period);
      }
      return r;
    };

    // The keyframe under the mouse: on the rows, the nearest across within reach
    int hoverKey = -1;
    ImVec2 m = io.MousePos;

    // The rows' scroll bar: its thumb dragged, or a press beside it (the thumb goes there)
    float thumbRoom = (std::max)(1.f, c1.y - rowsTop), thumbLength = thumbRoom, thumbTop = rowsTop;
    auto placeThumb = [&]()
    {
      thumbLength = (std::max)((std::min)(font, thumbRoom * 0.5f), thumbRoom * (float)rowsFit /
        (float)(std::max)(rowsFit, cameraRows + extraCount));
      thumbTop = rowsTop + (thumbRoom - thumbLength) * (float)g_RowScroll / (float)(std::max)(1, scrollMost());
    };
    placeThumb();
    // (not from the corner beside the ruler)
    if (scrollPressed)
      g_ScrollGrab = m.y < rowsTop ? -1.f : m.y >= thumbTop && m.y < thumbTop + thumbLength ? m.y - thumbTop :
        thumbLength * 0.5f;
    if (scrollHeld && g_ScrollGrab >= 0.f && scrollMost() > 0 && thumbRoom > thumbLength)
      scrollTo((int)std::lround(Clamp((m.y - g_ScrollGrab - rowsTop) / (thumbRoom - thumbLength), 0.0, 1.0) *
        (double)scrollMost()));

    // The row under the mouse (the camera's first; -1: none)
    int hoverRow = canvasHovered && m.y >= rowsTop && m.y < extraBottom() ? g_RowScroll + (int)((m.y - rowsTop) /
      rowHeight) : -1;
    if (hoverRow >= 0 && hoverRow < cameraRows && m.x >= k0 - reach && m.x <= k1 + reach)
    {
      float best = reach;
      for (int i = 0; i < count; ++i)
      {
        float d = fabsf(xOf(v.Keys[(size_t)i].Time) - m.x);
        if (d <= best)
        {
          best = d;
          hoverKey = i;
        }
      }
    }

    // On the other rows: which (its index: the pose rows', then the replay's), and a pose's keyframe within reach (any
    // run's: its time in the track's)
    int hoverExtra = -1;
    bool hoverExtraHit = false;
    double hoverExtraKey = 0.0, hoverExtraOwn = 0.0;   // (Own: in its own run, for a row on its own clock)
    if (hoverRow >= cameraRows && hoverRow < cameraRows + extraCount)
    {
      hoverExtra = hoverRow - cameraRows;
      if (poseAt(hoverExtra) && laneAt(hoverExtra) == Lane_Row && m.x >= k0 - reach && m.x <= k1 + reach)
      {
        pose_editor::TimelineRow const& row = *poseAt(hoverExtra);
        Runs r = runsOf(row.Start, row.Length, row.Period);
        if (row.What == pose_editor::TimelineRow::Keys && r.Any && !r.Dense)
        {
          float best = reach;
          double tLo = timeOf(m.x - reach), tHi = timeOf(m.x + reach);
          for (int k = 0; k < r.Count; ++k)
          {
            double n = r.First + (double)k;
            double runShift = row.Period > 0.0 ? n * row.Period : 0.0;
            auto at = std::lower_bound(row.KeyTimes.begin(), row.KeyTimes.end(), tLo - runShift);
            for (; at != row.KeyTimes.end() && *at <= tHi - runShift; ++at)
            {
              float d = fabsf(xOf(*at + runShift) - m.x);
              if (d <= best)
              {
                best = d;
                hoverExtraKey = *at + runShift;
                hoverExtraOwn = *at;
                hoverExtraHit = true;
              }
            }
          }
        }
      }
    }

    // (2c.1) On an Animation row: its "+" (by its name), its name, or the section under the mouse (the later in the
    // row's order on top) and its part: the top corners' ease handles, the edges (Ctrl: the play rate), the body; else
    // its empty part
    const ImU32 animColour = IM_COL32(235, 120, 175, 255);
    float plusWidth = ImGui::CalcTextSize("+").x + font * 0.6f;
    struct SecHover
    {
      int Held = 0;
      unsigned Id = 0;
      int Zone = Zone_None;
      bool Row = false, Name = false, Plus = false;
      bool Arrow = false;                 // the arrow that opens its lanes
      int Lane = Lane_Row;                // on one of its lanes (Id: the section whose value it is)
      double At = 0.0, Grab = 0.0;
    };
    SecHover hs;
    if (poseAt(hoverExtra) && poseAt(hoverExtra)->What == pose_editor::TimelineRow::Animation)
    {
      pose_editor::TimelineRow const& row = *poseAt(hoverExtra);
      float y0 = extraY(hoverExtra), y1 = y0 + rowHeight;
      hs.Held = row.HeldId;
      hs.Lane = laneAt(hoverExtra);
      if (m.x < k0 - font * 0.3f)
      {
        hs.Name = true;
        hs.Plus = hs.Lane == Lane_Row && m.x >= k0 - font * 0.3f - plusWidth;
        hs.Arrow = hs.Lane == Lane_Row && m.x < c0.x + font * 0.8f;
      }
      else if (hs.Lane != Lane_Row && m.x >= k0 - reach && m.x <= k1 + reach)
      {
        // A lane: the section whose box is under the mouse (the later in the row's order on top)
        hs.Row = true;
        hs.At = timeOf(m.x);
        for (size_t k = row.Sections.size(); k-- > 0;)
        {
          anim_sections::Section const& s = row.Sections[k].S;
          float x0 = xOf(s.Start), x1 = (std::max)(x0 + 1.f, xOf(anim_sections::End(s)));
          if (m.x >= x0 && m.x <= x1)
          {
            hs.Id = row.Sections[k].Id;
            break;
          }
        }
      }
      else if (m.x >= k0 - reach && m.x <= k1 + reach)
      {
        hs.Row = true;
        hs.At = timeOf(m.x);
        std::vector<anim_sections::Section> specs;
        for (pose_editor::AnimSpec const& spec : row.Sections)
          specs.push_back(spec.S);
        std::vector<anim_sections::Ease> eases;
        anim_sections::Eases(specs, eases);
        float edge = font * 0.35f, top = y0 + 2.f, bottom = y1 - 2.f;
        bool upper = m.y < top + (bottom - top) * 0.4f;
        // (an edge or an ease handle first, any section's, the later on top: in a crossfade the earlier one's end is
        // under the later one's body; then a body)
        for (int pass = 0; pass < 2 && hs.Id == 0; ++pass)
          for (size_t k = specs.size(); k-- > 0;)
          {
            anim_sections::Section const& s = specs[k];
            double end = anim_sections::End(s);
            float x0 = xOf(s.Start), x1 = xOf(end);
            if (m.x < x0 - edge || m.x > x1 + edge)
              continue;
            float xi = xOf(s.Start + eases[k].In), xo = xOf(end - eases[k].Out);
            int zone = Zone_None;
            double grab = s.Start;
            // (an ease handle at its own edge (no ease yet) from that edge's own side, as the edges; the second review)
            if (upper && fabsf(m.x - xi) <= edge && (eases[k].In > 0.0 || m.x >= xi - 1.f))
            {
              zone = Zone_EaseIn;
              grab = s.Start + eases[k].In;
            }
            else if (upper && fabsf(m.x - xo) <= edge && (eases[k].Out > 0.0 || m.x <= xo + 1.f))
            {
              zone = Zone_EaseOut;
              grab = end - eases[k].Out;
            }
            // (a start from its own side, an end from its own: where one ends and the next starts, the side the mouse
            // is on picks; the review of 2c.1)
            else if (fabsf(m.x - x0) <= edge && m.x >= x0 - 1.f)
              zone = Zone_Start;
            else if (fabsf(m.x - x1) <= edge && m.x <= x1 + 1.f)
            {
              zone = Zone_End;
              grab = end;
            }
            else if (pass == 1 && m.x >= x0 && m.x <= x1)
              zone = Zone_Body;
            if (zone == Zone_None)
              continue;
            hs.Id = row.Sections[k].Id;
            hs.Zone = zone;
            hs.Grab = grab;
            break;
          }
      }
      // (what a drag does there: sideways on an edge, along the ease's slope on an ease handle, any way on a body)
      if (hs.Zone == Zone_Start || hs.Zone == Zone_End)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      else if (hs.Zone == Zone_EaseIn)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
      else if (hs.Zone == Zone_EaseOut)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
      else if (hs.Zone == Zone_Body)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    // On a Voices row: its "+" (by its name), its name, or a section's edge (one read: the trims) or body (the
    // later starting on top, an edge first), else its empty part
    struct VoiceHover
    {
      int Held = 0;
      unsigned Id = 0;
      int Zone = VZone_None;
      bool Row = false, Name = false, Plus = false;
      double Grab = 0.0;
    };
    VoiceHover vh;
    if (poseAt(hoverExtra) && poseAt(hoverExtra)->What == pose_editor::TimelineRow::VoiceSections)
    {
      pose_editor::TimelineRow const& row = *poseAt(hoverExtra);
      vh.Held = row.HeldId;
      if (m.x < k0 - font * 0.3f)
      {
        vh.Name = true;
        vh.Plus = m.x >= k0 - font * 0.3f - plusWidth;
      }
      else if (m.x >= k0 - reach && m.x <= k1 + reach)
      {
        vh.Row = true;
        float edge = font * 0.35f;
        for (int pass = 0; pass < 2 && vh.Id == 0; ++pass)
          for (size_t k = row.Voices.size(); k-- > 0;)
          {
            pose_editor::VoiceSpec const& s = row.Voices[k];
            double end = s.Start + VoiceShownLength(s);
            float x0 = xOf(s.Start), x1 = xOf(end);
            if (m.x < x0 - edge || m.x > x1 + edge)
              continue;
            bool read = s.SoundLength > 0.0;
            int zone = VZone_None;
            double grab = s.Start;
            if (read && fabsf(m.x - x0) <= edge && m.x >= x0 - 1.f)
              zone = VZone_Start;
            else if (read && fabsf(m.x - x1) <= edge && m.x <= x1 + 1.f)
            {
              zone = VZone_End;
              grab = end;
            }
            else if (pass == 1 && m.x >= x0 && m.x <= x1)
              zone = VZone_Body;
            if (zone == VZone_None)
              continue;
            vh.Id = s.Id;
            vh.Zone = zone;
            vh.Grab = grab;
            break;
          }
        if (vh.Zone == VZone_Start || vh.Zone == VZone_End)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (vh.Zone == VZone_Body)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
      }
    }

    // What's under the mouse on the Camera cuts row
    enum CutZone { Cut_None, Cut_Start, Cut_End, Cut_Body };
    struct CutHover
    {
      bool Row = false, Tick = false, Plus = false, Name = false;
      int Zone = Cut_None;
      int Index = -1;
    };
    CutHover ch;
    if (cutsAt(hoverExtra))
    {
      std::vector<track_files::Cut> const& cuts = v.Cuts.Cuts;
      if (m.x < k0 - font * 0.3f)
      {
        ch.Tick = m.x < c0.x + font * 1.1f;
        ch.Plus = !ch.Tick && m.x >= k0 - font * 0.3f - plusWidth;
        ch.Name = !ch.Tick && !ch.Plus;
      }
      else if (m.x >= k0 - reach && m.x <= k1 + reach)
      {
        ch.Row = true;
        float edge = font * 0.35f, best = edge + 1.f;
        // (the nearest start or end within reach; at the same distance the later one: the end over the last start)
        for (size_t k = 0; k <= cuts.size() && !cuts.empty(); ++k)
        {
          float d = fabsf(m.x - xOf(k < cuts.size() ? (double)cuts[k].Start : (double)v.Cuts.End));
          if (d <= edge && d <= best)
          {
            best = d;
            ch.Zone = k < cuts.size() ? Cut_Start : Cut_End;
            ch.Index = (int)k;
          }
        }
        double at = timeOf(m.x);
        if (ch.Zone == Cut_None && !cuts.empty() && at >= (double)cuts[0].Start && at < (double)v.Cuts.End)
        {
          ch.Zone = Cut_Body;
          ch.Index = CutSeenAt(v.Cuts, at);
        }
        if (ch.Zone == Cut_Start || ch.Zone == Cut_End)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      }
    }

    // On the Looks row: its tick, its "+", its name, or a section's ease handle (its upper part), edge or body (as
    // an Animation row's: an edge or a handle first, the later section on top), or its empty part
    struct LookHover
    {
      bool Row = false, Tick = false, Arrow = false, Plus = false, Name = false;
      int Layer = -1;                        // over a layer: its section
      int Zone = Look_None;
      int Index = -1;
      double Grab = 0.0;
    };
    LookHover lh;
    if (looksAt(hoverExtra))
    {
      std::vector<looks::Section> const& ls = v.Looks.Sections;
      float y0 = extraY(hoverExtra), y1 = y0 + rowHeight;
      lh.Layer = lookLayerAt(hoverExtra);
      if (m.x < k0 - font * 0.3f)
      {
        // (a layer's name stands for its section: its menu, a double click its Properties)
        if (lh.Layer >= 0)
        {
          lh.Name = true;
          lh.Index = lh.Layer;
        }
        else
        {
          lh.Tick = m.x < c0.x + font * 1.1f;
          lh.Arrow = !lh.Tick && m.x < c0.x + font * 1.8f;
          lh.Plus = !lh.Tick && !lh.Arrow && m.x >= k0 - font * 0.3f - plusWidth;
          lh.Name = !lh.Tick && !lh.Arrow && !lh.Plus;
        }
      }
      else if (m.x >= k0 - reach && m.x <= k1 + reach)
      {
        lh.Row = true;
        float edge = font * 0.35f, top = y0 + 2.f, bottom = y1 - 2.f;
        bool upper = m.y < top + (bottom - top) * 0.4f;
        // (a layer: its own section; the row: every section when folded, none when its layers show)
        for (int pass = 0; pass < 2 && lh.Index < 0 && (lh.Layer >= 0 || !g_LookLayersOpen); ++pass)
          for (size_t k = ls.size(); k-- > 0;)
          {
            if (lh.Layer >= 0 && (int)k != lh.Layer)
              continue;
            looks::Section const& s = ls[k];
            double end = (double)looks::End(s);
            float x0 = xOf(s.Start), x1 = xOf(end);
            if (m.x < x0 - edge || m.x > x1 + edge)
              continue;
            float xi = xOf((double)s.Start + s.EaseIn), xo = xOf(end - s.EaseOut);
            int zone = Look_None;
            double grab = s.Start;
            if (upper && fabsf(m.x - xi) <= edge && (s.EaseIn > 0.f || m.x >= xi - 1.f))
            {
              zone = Look_EaseIn;
              grab = (double)s.Start + s.EaseIn;
            }
            else if (upper && fabsf(m.x - xo) <= edge && (s.EaseOut > 0.f || m.x <= xo + 1.f))
            {
              zone = Look_EaseOut;
              grab = end - s.EaseOut;
            }
            else if (fabsf(m.x - x0) <= edge && m.x >= x0 - 1.f)
              zone = Look_Start;
            else if (fabsf(m.x - x1) <= edge && m.x <= x1 + 1.f)
            {
              zone = Look_End;
              grab = end;
            }
            else if (pass == 1 && m.x >= x0 && m.x <= x1)
              zone = Look_Body;
            if (zone == Look_None)
              continue;
            lh.Index = (int)k;
            lh.Zone = zone;
            lh.Grab = grab;
            break;
          }
        // (as on the Animation rows: sideways on an edge, along the ease's slope on an ease handle, any way on a body)
        if (lh.Zone == Look_Start || lh.Zone == Look_End)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (lh.Zone == Look_EaseIn)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
        else if (lh.Zone == Look_EaseOut)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        else if (lh.Zone == Look_Body)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
      }
    }

    // On a light's row or lanes: its tick, arrow, "+", name, or the nearest key within reach
    struct LightHover
    {
      int Light = -1, Lane = LLane_Row;
      bool Row = false, Tick = false, Arrow = false, Plus = false, Name = false;
      int Key = -1;
    };
    LightHover lih;
    if (lightAt(hoverExtra) >= 0)
    {
      lih.Light = lightAt(hoverExtra);
      lih.Lane = lightLaneAt(hoverExtra);
      std::vector<tl_lights::Key> const& keys = v.Lights.Lights[(size_t)lih.Light].Keys;
      if (m.x < k0 - font * 0.3f)
      {
        if (lih.Lane == LLane_Row)
        {
          lih.Tick = m.x < c0.x + font * 1.1f;
          lih.Arrow = !lih.Tick && m.x < c0.x + font * 1.8f;
          lih.Plus = !lih.Tick && !lih.Arrow && m.x >= k0 - font * 0.3f - plusWidth;
        }
        lih.Name = !lih.Tick && !lih.Arrow && !lih.Plus;
      }
      else if (m.x >= k0 - reach && m.x <= k1 + reach)
      {
        lih.Row = true;
        float best = reach;
        for (size_t k = 0; k < keys.size(); ++k)
        {
          float d = fabsf(xOf(keys[k].Time) - m.x);
          if (d <= best)
          {
            best = d;
            lih.Key = (int)k;
          }
        }
        if (lih.Key >= 0)
          ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      }
    }

    // On a camera's name (the one edited, its row at the top, or another's): its arrow (the one edited's lanes), its
    // "+", its name
    struct CamHover
    {
      int Track = -1;
      bool Arrow = false, Key = false, Name = false;
    };
    CamHover cmh;
    if (canvasHovered && m.x < k0 - font * 0.3f)
    {
      bool top = hoverRow == 0;
      int other = cameraAt(hoverExtra);
      if (top || other >= 0)
      {
        cmh.Track = top ? v.Track : other;
        cmh.Arrow = top && m.x < c0.x + font * 0.9f;
        cmh.Key = !cmh.Arrow && m.x >= k0 - font * 0.3f - plusWidth;
        cmh.Name = !cmh.Arrow && !cmh.Key;
      }
    }
    // (a camera's "+" clicked: its row goes to the top, and its "+" stays under the mouse until that moves or scrolls)
    if (g_PlusClicked != v.Track || !canvasHovered || io.MouseWheel != 0.f || fabsf(m.x - g_PlusAt.x) > 6.f ||
      fabsf(m.y - g_PlusAt.y) > 6.f)
      g_PlusClicked = -1;
    if (g_PlusClicked >= 0)
    {
      cmh.Track = g_PlusClicked;
      cmh.Key = true;
      cmh.Arrow = cmh.Name = false;
    }
    // On a value's box (as drawn last)
    int overBox = -1;
    for (size_t i = 0; i < g_Boxes.size() && canvasHovered && g_PlusClicked < 0; ++i)
      if (m.x >= g_Boxes[i].P0.x && m.x < g_Boxes[i].P1.x && m.y >= g_Boxes[i].P0.y && m.y < g_Boxes[i].P1.y)
        overBox = (int)i;
    if ((overBox >= 0 && g_Boxes[(size_t)overBox].Has && g_Hold == Hold_None) || g_Hold == Hold_Value)
      ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);

    // The view's bar: the whole length (the track as Fit shows it, the playhead and the view), the part shown as a
    // box; its middle dragged pans, its ends zoom (on the bar's scale as it was at the press)
    double wholeStart = (std::min)(fitStart, g_ViewStart);
    double wholeEnd = (std::max)((std::max)(fitStart + fitSpan, now), g_ViewStart + g_ViewSpan);
    if (g_Hold == Hold_ViewMove || g_Hold == Hold_ViewLeft || g_Hold == Hold_ViewRight)
    {
      wholeStart = g_PressWholeStart;
      wholeEnd = g_PressWholeEnd;
    }
    double wholeSpan = (std::max)(1e-9, wholeEnd - wholeStart);
    float barWidth = (std::max)(1.f, b1.x - b0.x);
    auto barX = [&](double t) { return b0.x + (float)((t - wholeStart) / wholeSpan) * barWidth; };

    // ---- The mouse
    // (a hold going on when the window wasn't drawn for a while, the menu closed in the middle of it (F5): it ends
    // there, before the mouse is read again; a key drag keeps the move it made, as when let go)
    {
      int frame = ImGui::GetFrameCount();
      unsigned long long drawnNow = GetTickCount64();
      bool away = g_DrawnAt != 0 && (frame - g_DrawnFrame > 1 || drawnNow - g_DrawnAt > 1000);
      g_DrawnFrame = frame;
      g_DrawnAt = drawnNow;
      if (away && g_Hold != Hold_None)
      {
        if (g_Hold == Hold_Keys)
          a.DragEnd = true;
        if (g_Hold == Hold_Look)
          PreviewLooks(nullptr);
        if (g_Hold == Hold_Light)
          PreviewLights(nullptr);
        if (g_Hold == Hold_Value)
        {
          g_Value.Shown = false;   // (the camera may have been flown since)
          EndValue(g_Value, false);
        }
        g_Hold = Hold_None;
      }
    }
    // (1a.4: a click while this window holds the mouse (a key drag, a pan, its view bar), as a right click ending a
    // key drag outside it, isn't a click outside: the keys stay held)
    const int holdAtStart = g_Hold;
    // (Shift as the other tools read it too: the menu's thread may not follow GetKeyState)
    bool shift = io.KeyShift || (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool clicked = canvasHovered && (io.MouseClicked[0] || io.MouseClicked[1]);
    bool onNote = g_NoteOver && clicked && m.x >= g_NoteOver0.x && m.x < g_NoteOver1.x && m.y >= g_NoteOver0.y &&
      m.y < g_NoteOver1.y;
    // (said just now: a double click's second press leaves it)
    if (g_NoteOver && clicked && GetTickCount64() - g_NoteAt >= 400)
      g_Note.clear();
    if (onNote)
      g_NameClicked = g_PlusClicked = -1;
    g_NoteOver = false;
    if (g_Hold == Hold_None && !v.Dragging && !onNote)
    {
      if (canvasHovered && io.MouseClicked[0])
      {
        g_Press = m;
        g_PressOpens = false;
        // (a double click on another camera's name or row is on that camera twice: the first click moved its row)
        int nameAgain = io.MouseDoubleClicked[0] ? g_NameClicked : -1, keyAgain = g_NameKey, plusAgain = g_PlusClicked;
        g_NameClicked = g_NameKey = g_PlusClicked = -1;
        if (nameAgain >= 0)
        {
          if (nameAgain == v.Track)
          {
            OpenCamProps(keyAgain < count ? keyAgain : -1);
            if (keyAgain >= 0 && keyAgain < count)
              g_Selected.assign(1, keyAgain);
          }
          else if (v.Playing)
            Say("Stop the track to edit another camera.");
        }
        else if (overBox >= 0)
        {
          // A value's box: dragged sideways, or typed in when let go with no drag
          if (HoldValue(g_Boxes[(size_t)overBox], v, now, g_Value))
            g_Hold = Hold_Value;
        }
        else if (m.y < rowsTop && m.x >= k0 - reach)
        {
          if (moveable)
            g_Hold = Hold_Scrub;
          else
            Say("The shot sequence plays: stop it to move the playhead.");
        }
        else if (m.y < rowsTop && !keptWhy.empty())
          Say(keptWhy);   // (the time kept for posed characters, in the top-left cell)
        else if (cmh.Track >= 0)
        {
          // A camera's name: its arrow shows or folds the one edited's lanes, its "+" adds a keyframe at the camera's
          // view (at the playhead; on a keyframe there, or with Shift, after the last one), its name makes it the one
          // edited (a double click: its Properties)
          g_SecPicks.clear();
          if (cmh.Name)
            g_NameClicked = cmh.Track;
          if (cmh.Arrow)
            g_CameraLanesSwitch = true;
          else if (cmh.Key)
          {
            g_PlusClicked = cmh.Track != v.Track || cmh.Track == plusAgain ? cmh.Track : -1;
            g_PlusAt = m;
            if (cmh.Track != v.Track || g_KeyPutIn != ImGui::GetFrameCount())   // (a typed value just put one in here)
              KeyAtPlayhead(cmh.Track, now, shift, moveable && !cutsOn, true);
          }
          else if (cmh.Track != v.Track)
          {
            if (v.Playing)
              Say("Stop the track to edit another camera.");
            else
            {
              a.SelectTrack = cmh.Track;
              g_RowScroll = 0;
            }
          }
        }
        else if (ch.Tick || ch.Plus || ch.Name || ch.Row)
        {
          // The Camera cuts row: its tick, its "+" (the cameras), or a start or the end held to drag
          g_SecPicks.clear();
          g_Selected.clear();
          if (ch.Tick)
          {
            TrackPlayer::CutsState next = v.Cuts;
            next.On = !next.On;
            if (SetCutsNow(v.Cuts, next, next.On ? "Turn the camera cuts on" : "Turn the camera cuts off"))
              Done(next.On ? (next.Cuts.empty() ? "The camera cuts are on: the row's \"+\" adds the first cut, from "
                "0 s." :
                "The camera cuts are on: Play plays them, and the playhead shows the cut's camera.") :
                "The camera cuts are off: Play plays the camera edited (its cuts stay on the row).");
          }
          else if (ch.Plus)
            g_CutAddAsked = true;
          else if (ch.Zone == Cut_Start || ch.Zone == Cut_End)
          {
            if (v.Playing)
              Say("Stop the track to change the camera cuts.");
            else
            {
              g_Hold = Hold_Cut;
              g_CutDrag = CutDrag();
              g_CutDrag.Index = ch.Index;
              g_CutDrag.Pressed = v.Cuts;
              g_CutDrag.Now = v.Cuts;
              g_CutDrag.Grab = ch.Index < (int)v.Cuts.Cuts.size() ? (double)v.Cuts.Cuts[(size_t)ch.Index].Start :
                (double)v.Cuts.End;
              g_PressTime = timeOf(m.x);
            }
          }
        }
        else if (lh.Tick || lh.Arrow || lh.Plus || lh.Name || lh.Row)
        {
          // The Looks row: its tick turns them on or off, its arrow shows or folds its layers, its "+" adds a section
          // at the playhead, a double click on a section (or a layer's name) opens its Properties, a section's part is
          // held (its drag moves, trims or eases it)
          g_SecPicks.clear();
          g_Selected.clear();
          if (lh.Tick)
          {
            TrackPlayer::LooksState next = v.Looks;
            next.On = !next.On;
            if (SetLooksNow(v.Looks, next, next.On ? "Turn the looks on" : "Turn the looks off"))
              Done(next.On ? (next.Sections.empty() ? "The looks are on: the row's \"+\" adds a section at the playhead." :
                "The looks are on: each section changes the VISUALS effects it holds for its length.") :
                "The looks are off: the VISUALS effects are as set there (the sections stay on the row).");
          }
          else if (lh.Arrow)
            g_LookLayersOpen = !g_LookLayersOpen;
          else if (lh.Plus)
            AddLookAt(v.Looks, now);
          else if (lh.Index >= 0 && io.MouseDoubleClicked[0])
            OpenLookProps(v.Looks, lh.Index);
          else if (lh.Zone != Look_None)
          {
            if (v.Playing)
              Say("Stop the track to change the looks.");
            else
            {
              g_Hold = Hold_Look;
              g_LookDrag = LookDrag();
              g_LookDrag.Index = lh.Index;
              g_LookDrag.Zone = lh.Zone;
              g_LookDrag.Pressed = v.Looks;
              g_LookDrag.Now = v.Looks;
              g_LookDrag.Grab = lh.Grab;
              g_PressTime = timeOf(m.x);
            }
          }
        }
        else if (lih.Light >= 0 && (lih.Tick || lih.Arrow || lih.Plus || lih.Name || lih.Row))
        {
          // A light's row: its tick, its arrow, its "+", a key's double click (Properties) or its drag
          g_SecPicks.clear();
          g_Selected.clear();
          tl_lights::Light const& l = v.Lights.Lights[(size_t)lih.Light];
          if (lih.Tick)
          {
            TrackPlayer::LightsState next = v.Lights;
            next.Lights[(size_t)lih.Light].On = !l.On;
            SetLightsNow(v.Lights, next, (std::string(l.Type == tl_lights::Fog ? "Turn the " : "Turn a ") + LightWord(l) + (l.On ? " off" :
              " on")).c_str());
          }
          else if (lih.Arrow)
          {
            auto at = std::find(g_LightLanesOpen.begin(), g_LightLanesOpen.end(), l.Uid);
            if (at != g_LightLanesOpen.end())
              g_LightLanesOpen.erase(at);
            else
              g_LightLanesOpen.push_back(l.Uid);
          }
          else if (lih.Plus)
            AddLightKey(v.Lights, lih.Light, now);
          else if (lih.Key >= 0 && io.MouseDoubleClicked[0])
            OpenLightProps(v.Lights, lih.Light, lih.Key);
          else if (lih.Key >= 0)
          {
            if (v.Playing)
              Say("Stop the track to change the lights.");
            else
            {
              g_Hold = Hold_Light;
              g_LightDrag = LightDrag();
              g_LightDrag.Light = lih.Light;
              g_LightDrag.Key = lih.Key;
              g_LightDrag.Pressed = v.Lights;
              g_LightDrag.Now = v.Lights;
              g_LightDrag.Grab = (double)l.Keys[(size_t)lih.Key].Time;
              g_PressTime = timeOf(m.x);
            }
          }
        }
        else if (cameraAt(hoverExtra) >= 0)
        {
          // Another camera's row: that camera the one edited (its rows at the top; a double click: its Properties, at
          // the keyframe under the mouse)
          g_SecPicks.clear();
          g_NameClicked = cameraAt(hoverExtra);
          std::vector<float> const& times = v.Cameras[(size_t)g_NameClicked].Times;
          for (size_t i = 0; i < times.size(); ++i)
          {
            float off = fabsf(xOf(times[i]) - m.x);
            if (off <= reach && (g_NameKey < 0 || off < fabsf(xOf(times[(size_t)g_NameKey]) - m.x)))
              g_NameKey = (int)i;
          }
          if (v.Playing)
            Say("Stop the track to edit another camera.");
          else
          {
            a.SelectTrack = cameraAt(hoverExtra);
            g_RowScroll = 0;
          }
        }
        else if (vh.Plus || vh.Name || vh.Row)
        {
          // a Voices row: its "+" (the "+" list's Voices), a double click on a section opens its Properties, a
          // section picked (Shift: one more or less) and held (moved, trimmed), its empty part or name: nothing picked
          g_Selected.clear();
          if (vh.Plus)
          {
            g_AddAsked = true;
            g_AddHeld = vh.Held;
            g_AddTab = 2;
          }
          else if (vh.Id != 0 && io.MouseDoubleClicked[0])
          {
            g_SecPicks.assign(1, SecPick{ vh.Held, vh.Id, true });
            g_VoicePropsAsked = true;
            g_VoicePropsHeld = vh.Held;
            g_VoicePropsId = vh.Id;
          }
          else if (vh.Id != 0)
          {
            pose_editor::TimelineRow const* row = VoiceRowFor(vh.Held);
            bool hold = true;
            if (shift)
            {
              auto at = std::find_if(g_SecPicks.begin(), g_SecPicks.end(), [&](SecPick const& p)
                { return p.Voice && p.Held == vh.Held && p.Id == vh.Id; });
              if (at != g_SecPicks.end())
              {
                g_SecPicks.erase(at);
                hold = false;
              }
              else
                g_SecPicks.push_back(SecPick{ vh.Held, vh.Id, true });
            }
            else if (!VoicePicked(vh.Held, vh.Id))
              g_SecPicks.assign(1, SecPick{ vh.Held, vh.Id, true });
            if (hold && row)
            {
              g_Hold = Hold_Voice;
              g_VoiceHeld = vh.Held;
              g_VoiceId = vh.Id;
              g_VoiceZone = vh.Zone;
              g_VoiceShift = shift;
              g_VoiceMoved = false;
              g_VoiceRevision = row->Revision;
              g_VoicePressed = row->Voices;
              g_VoiceLast = g_VoicePressed;
              g_VoiceSerial = 0;
              g_VoiceGrab = vh.Grab;
              g_VoiceDrag.clear();
              g_PressTime = timeOf(m.x);
            }
          }
          else
            g_SecPicks.clear();
        }
        else if (hs.Plus)
        {
          // (2c.1) an Animation row's "+": its list
          g_AddAsked = true;
          g_AddHeld = hs.Held;
        }
        else if (hs.Arrow)
        {
          // Its lanes opened or closed
          auto at = std::find(g_LanesOpen.begin(), g_LanesOpen.end(), hs.Held);
          if (at != g_LanesOpen.end())
            g_LanesOpen.erase(at);
          else
            g_LanesOpen.push_back(hs.Held);
        }
        else if (hs.Lane != Lane_Row && hs.Id != 0)
        {
          // A section's value on a lane (it picked): Travel switched; else its Properties, that value alone
          g_SecPicks.assign(1, SecPick{ hs.Held, hs.Id });
          g_Selected.clear();
          pose_editor::TimelineRow const* row = AnimRowFor(hs.Held);
          int index = row ? SpecIndex(row->Sections, hs.Id) : -1;
          if (index >= 0 && hs.Lane == Lane_Travel)
          {
            std::vector<pose_editor::AnimSpec> next = row->Sections;
            int& hips = next[(size_t)index].Hips;
            hips = hips == 1 ? 0 : 1;
            if (SetRow(hs.Held, row->Revision, next, hips == 1 ? "Make a section follow its clip's travel" :
              "Keep a section in place"))
              secChanged = true;
          }
          else if (index >= 0)
          {
            g_PropsAsked = true;
            g_PropsHeld = hs.Held;
            g_PropsId = hs.Id;
            g_PropsOnly = hs.Lane;
          }
        }
        else if (hs.Id != 0)
        {
          // (2c.1) a section: picked (Shift: one more or less); held: moved (the body), trimmed (an edge; Ctrl: its
          // play rate), an ease (a top corner)
          pose_editor::TimelineRow const* row = AnimRowFor(hs.Held);
          g_Selected.clear();
          bool hold = true;
          // (Shift: one more or less picked. On its start (2c.1.1): one more, held, a drag trims its first run (UE5's
          // Shift on that edge); a picked one stays held for that drag and is one less if let go without it)
          bool unpick = false;
          if (shift)
          {
            auto at = std::find_if(g_SecPicks.begin(), g_SecPicks.end(), [&](SecPick const& p)
              { return !p.Voice && p.Held == hs.Held && p.Id == hs.Id; });
            if (at != g_SecPicks.end() && hs.Zone == Zone_Start)
              unpick = true;
            else if (at != g_SecPicks.end())
            {
              g_SecPicks.erase(at);
              hold = false;
            }
            else
              g_SecPicks.push_back(SecPick{ hs.Held, hs.Id });
          }
          else if (!SecPicked(hs.Held, hs.Id))
            g_SecPicks.assign(1, SecPick{ hs.Held, hs.Id });
          if (hold && row)
          {
            g_Hold = Hold_Section;
            g_SecHeld = hs.Held;
            g_SecId = hs.Id;
            g_SecZone = hs.Zone;
            g_SecRate = CtrlDown() && (hs.Zone == Zone_Start || hs.Zone == Zone_End);
            g_SecFirstLoop = shift && !g_SecRate && hs.Zone == Zone_Start;
            g_SecShift = shift;
            g_SecUnpick = unpick;
            g_SecMoved = false;
            g_SecRevision = row->Revision;
            g_SecPressed = row->Sections;
            g_SecLast = g_SecPressed;
            g_SecSerial = 0;
            g_SecGrab = hs.Grab;
            g_SecDrag.clear();
            g_PressTime = timeOf(m.x);
          }
        }
        else if (hs.Row || hs.Name)
        {
          // (2c.1) an Animation row's empty part or its name: nothing picked
          g_SecPicks.clear();
          g_Selected.clear();
        }
        else if (hoverExtraHit)
        {
          // (a posed character's keyframe: the playhead there, within the track; the Pose window edits it)
          if (moveable)
            goTo(hoverExtraKey);
          else
            Say("The shot sequence plays: stop it to move the playhead.");
        }
        else if (hoverKey >= 0)
        {
          g_SecPicks.clear();   // (2c.1)
          if (shift)
          {
            auto at = std::find(g_Selected.begin(), g_Selected.end(), hoverKey);
            if (at != g_Selected.end())
              g_Selected.erase(at);
            else
              g_Selected.push_back(hoverKey);
          }
          else if (!Selected(hoverKey))
            g_Selected.assign(1, hoverKey);
          g_Hold = Selected(hoverKey) ? Hold_KeyPending : Hold_None;
          g_PressKey = hoverKey;
          g_PressShift = shift;
          g_PressOpens = io.MouseDoubleClicked[0] && !shift;
          g_GrabTime = v.Keys[(size_t)hoverKey].Time;
          g_PressTime = timeOf(m.x);
        }
        else if (m.x >= k0 - reach)
          g_Hold = Hold_Marquee;
      }
      else if (canvasHovered && io.MouseClicked[2])
      {
        g_Hold = Hold_Pan;
        g_Press = m;
        g_PressViewStart = g_ViewStart;
      }
      else if (canvasHovered && io.MouseClicked[1] && (ch.Tick || ch.Plus || ch.Name || ch.Row))
      {
        // A cut's menu (the end: the last cut's), or the row's
        g_SecPicks.clear();
        g_Selected.clear();
        g_CutMenuAsked = true;
        g_CutMenu = ch.Zone == Cut_None ? -1 : (std::min)(ch.Index, (int)v.Cuts.Cuts.size() - 1);
        g_CutMenuCuts = v.Cuts;
      }
      else if (canvasHovered && io.MouseClicked[1] && (lh.Tick || lh.Arrow || lh.Plus || lh.Name || lh.Row))
      {
        // A look section's menu, or the row's
        g_SecPicks.clear();
        g_Selected.clear();
        g_LookMenuAsked = true;
        g_LookMenu = lh.Index;
        g_LookMenuLooks = v.Looks;
      }
      else if (canvasHovered && io.MouseClicked[1] && lih.Light >= 0 && (lih.Tick || lih.Arrow || lih.Plus ||
        lih.Name || lih.Row))
      {
        // A light key's menu, or its row's
        g_SecPicks.clear();
        g_Selected.clear();
        g_LightMenuAsked = true;
        g_LightMenu = lih.Light;
        g_LightMenuKey = lih.Key;
        g_LightMenuSeen = v.Lights;
      }
      else if (canvasHovered && io.MouseClicked[1] && (vh.Id != 0 || vh.Row || vh.Name))
      {
        // a voice section's menu (it picked), or its row's
        if (vh.Id != 0 && !VoicePicked(vh.Held, vh.Id))
        {
          g_SecPicks.assign(1, SecPick{ vh.Held, vh.Id, true });
          g_Selected.clear();
        }
        g_VoiceMenuAsked = true;
        g_VoiceMenuHeld = vh.Held;
        g_VoiceMenuId = vh.Id;
      }
      else if (canvasHovered && io.MouseClicked[1] && (hs.Id != 0 || hs.Row || hs.Name))
      {
        // (2c.1) a section's menu (it picked), or its row's
        if (hs.Id != 0 && !SecPicked(hs.Held, hs.Id))
        {
          g_SecPicks.assign(1, SecPick{ hs.Held, hs.Id });
          g_Selected.clear();
        }
        g_SecMenuAsked = true;
        g_SecMenuHeld = hs.Held;
        g_SecMenuId = hs.Id;
      }
      else if (canvasHovered && io.MouseClicked[1] && hoverExtra >= 0 && poseAt(hoverExtra) &&
        poseAt(hoverExtra)->What == pose_editor::TimelineRow::Keys)
      {
        // a posed character's keyframes: their row's menu
        g_SecPicks.clear();
        g_Selected.clear();
        g_KeysMenuAsked = true;
        g_KeysMenuHeld = poseAt(hoverExtra)->HeldId;
      }
      else if (canvasHovered && io.MouseClicked[1] && hoverKey >= 0)
      {
        g_SecPicks.clear();   // (2c.1, the review: a keyframe's menu: the sections no longer picked)
        if (!Selected(hoverKey))
          g_Selected.assign(1, hoverKey);
        g_MenuAsked = true;
        g_MenuKey = hoverKey;
        g_MenuTrack = v.Track;
        g_MenuCount = count;
      }
      else if (canvasHovered && io.MouseClicked[1] && (cmh.Track >= 0 || cameraAt(hoverExtra) >= 0 ||
        (hoverRow >= 0 && hoverRow < cameraRows)))
      {
        // A camera's menu (the one edited's: its rows away from a keyframe too)
        g_SecPicks.clear();
        g_CamMenuAsked = true;
        g_CamMenuTrack = cmh.Track >= 0 ? cmh.Track : cameraAt(hoverExtra) >= 0 ? cameraAt(hoverExtra) : v.Track;
        g_CamMenuCount = v.Cameras.size();
        g_CamMenuName = g_CamMenuTrack >= 0 && g_CamMenuTrack < (int)v.Cameras.size() ?
          v.Cameras[(size_t)g_CamMenuTrack].Name : std::string();
      }
      else if (barHovered && io.MouseClicked[0])
      {
        float boxLeft = barX(g_ViewStart), boxRight = barX(g_ViewStart + g_ViewSpan);
        float edge = font * 0.4f;
        g_Hold = fabsf(m.x - boxLeft) <= edge ? Hold_ViewLeft : (fabsf(m.x - boxRight) <= edge ? Hold_ViewRight :
          Hold_ViewMove);
        g_Press = m;
        g_PressViewStart = g_ViewStart;
        g_PressViewSpan = g_ViewSpan;
        g_PressWholeStart = wholeStart;
        g_PressWholeEnd = wholeEnd;
      }
    }
    // (the picked keyframes as a map, for the loops below)
    MapPicked(count);
    int lastPicked = -1;
    for (int i : g_Selected)
      lastPicked = (std::max)(lastPicked, i);
    // A time snapped: to a keyframe or the playhead when near (not those moving: the picked ones, and with Later ones
    // follow every one after them), else to the frames' grid
    auto snapTime = [&](double t, bool keysMove)
    {
      int rate = SnapRates[g_Snap];
      if (rate <= 0)
        return t;   // (Off: where it's put)
      float x = xOf(t);
      double best = t;
      float bestDistance = reach;
      auto consider = [&](double candidate)
      {
        float d = fabsf(xOf(candidate) - x);
        if (d < bestDistance)
        {
          bestDistance = d;
          best = candidate;
        }
      };
      if (keysMove)
        consider(now);
      for (int i = 0; i < count; ++i)
        if (!keysMove || (!IsPicked(i) && !(g_Later && i > lastPicked)))
          consider(v.Keys[(size_t)i].Time);
      // (the Animation rows' sections' starts and ends, the Voices rows' too)
      for (pose_editor::TimelineRow const& row : g_PoseRows)
        if (row.What == pose_editor::TimelineRow::Animation)
          for (pose_editor::AnimSpec const& spec : row.Sections)
          {
            consider(spec.S.Start);
            consider(anim_sections::End(spec.S));
          }
        else if (row.What == pose_editor::TimelineRow::VoiceSections)
          for (pose_editor::VoiceSpec const& spec : row.Voices)
          {
            consider(spec.Start);
            consider(spec.Start + VoiceShownLength(spec));
          }
      if (bestDistance < reach)
        return best;
      return std::round(t * rate) / rate;
    };

    // A right click during a key drag puts them back
    if ((g_Hold == Hold_Keys || g_Hold == Hold_KeyPending) && io.MouseClicked[1])
    {
      if (g_Hold == Hold_Keys)
        a.DragCancel = true;
      g_Hold = Hold_None;
    }
    if (g_Hold == Hold_Scrub)
    {
      if (io.MouseDown[0] && moveable)
        goTo(snapTime(Clamp(timeOf(m.x), 0.0, length), false));
      else
        g_Hold = Hold_None;
    }
    else if (g_Hold == Hold_KeyPending)
    {
      if (!io.MouseDown[0])
      {
        // (a click on one of the picked keyframes, not dragged: that one alone is picked; Shift toggled it instead)
        if (!g_PressShift && Selected(g_PressKey))
          g_Selected.assign(1, g_PressKey);
        if (g_PressOpens && g_PressKey >= 0 && g_PressKey < count)
          OpenCamProps(g_PressKey);
        g_Hold = Hold_None;
      }
      else if (fabsf(m.x - g_Press.x) > 3.f)
      {
        a.DragBegin = true;
        a.DragKeys = g_Selected;
        g_Hold = Hold_Keys;
      }
    }
    if (g_Hold == Hold_Keys)
    {
      if (io.MouseDown[0])
      {
        double target = snapTime(g_GrabTime + (timeOf(m.x) - g_PressTime), true);
        a.DragTo = true;
        a.DragMove = target - g_GrabTime;
      }
      else
      {
        a.DragEnd = true;
        g_Hold = Hold_None;
      }
    }
    else if (g_Hold == Hold_Marquee && !io.MouseDown[0])
    {
      g_Hold = Hold_None;
      float x0 = (std::min)(g_Press.x, m.x), x1 = (std::max)(g_Press.x, m.x);
      float y0 = (std::min)(g_Press.y, m.y), y1 = (std::max)(g_Press.y, m.y);
      g_SecPicks.clear();   // (2c.1: a box picks keyframes only; the sections picked no longer are)
      if (!shift)
        g_Selected.clear();   // (a click on nothing: none picked; a box: those in it)
      MapPicked(count);
      if ((x1 - x0 >= 3.f || y1 - y0 >= 3.f) && g_RowScroll < cameraRows && y1 >= rowsTop && y0 <= rowsBottom())
        for (int i = 0; i < count; ++i)
        {
          float x = xOf(v.Keys[(size_t)i].Time);
          if (x >= x0 && x <= x1 && !IsPicked(i))
          {
            g_Selected.push_back(i);
            g_Picked[(size_t)i] = 1;
          }
        }
    }
    else if (g_Hold == Hold_Pan)
    {
      if (io.MouseDown[2])
        g_ViewStart = g_PressViewStart - (double)(m.x - g_Press.x) / keysWidth * g_ViewSpan;
      else
        g_Hold = Hold_None;
    }
    if (g_Hold == Hold_ViewMove || g_Hold == Hold_ViewLeft || g_Hold == Hold_ViewRight)
    {
      if (!io.MouseDown[0])
        g_Hold = Hold_None;
      else
      {
        double moved = (double)(m.x - g_Press.x) / barWidth * (g_PressWholeEnd - g_PressWholeStart);
        double pressEnd = g_PressViewStart + g_PressViewSpan;
        if (g_Hold == Hold_ViewMove)
          g_ViewStart = Clamp(g_PressViewStart + moved, g_PressWholeStart,
            (std::max)(g_PressWholeStart, g_PressWholeEnd - g_ViewSpan));
        else if (g_Hold == Hold_ViewLeft)
        {
          double start = Clamp(g_PressViewStart + moved, g_PressWholeStart, pressEnd - MinSpan);
          g_ViewSpan = Clamp(pressEnd - start, MinSpan, MaxSpan);
          g_ViewStart = pressEnd - g_ViewSpan;
        }
        else
          g_ViewSpan = Clamp((std::min)(g_PressViewSpan + moved, g_PressWholeEnd - g_PressViewStart), MinSpan, MaxSpan);
      }
    }

    // A cut's start or the cuts' end dragged: set as one step when let go; a right click takes it back
    std::string cutDragText;
    if (g_Hold == Hold_Cut)
    {
      int n = (int)g_CutDrag.Pressed.Cuts.size();
      bool changed = !SameCuts(v.Cuts, g_CutDrag.Pressed);
      if (io.MouseClicked[1] || changed || v.Playing || g_CutDrag.Index < 0 || g_CutDrag.Index > n)
      {
        if (changed && !io.MouseClicked[1])
          Say("The camera cuts changed just then (a camera deleted, or a file loaded): the drag ended.");
        else if (v.Playing && !io.MouseClicked[1])
          Say("A track plays: the drag ended (the cuts as they were).");
        g_Hold = Hold_None;
        g_CutDrag = CutDrag();
      }
      else if (!io.MouseDown[0])
      {
        if (g_CutDrag.Moved && !SameCuts(g_CutDrag.Now, g_CutDrag.Pressed))
          SetCutsNow(g_CutDrag.Pressed, g_CutDrag.Now, g_CutDrag.Index == n ? "Move the camera cuts' end" :
            "Move a camera cut");
        g_Hold = Hold_None;
        g_CutDrag = CutDrag();
      }
      else
      {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (!g_CutDrag.Moved && fabsf(m.x - g_Press.x) > 3.f)
          g_CutDrag.Moved = true;
        if (g_CutDrag.Moved)
        {
          // (snapped as keyframes are: to the playhead, the camera edited's keyframes, the other cuts' starts and the
          // end, when near; else to the frames)
          auto snapCut = [&](double t)
          {
            int rate = SnapRates[g_Snap];
            if (rate <= 0 || !std::isfinite(t))
              return t;
            float x = xOf(t);
            double best = t;
            float bestDistance = reach;
            auto consider = [&](double candidate)
            {
              float d = fabsf(xOf(candidate) - x);
              if (d < bestDistance)
              {
                bestDistance = d;
                best = candidate;
              }
            };
            consider(now);
            for (int i = 0; i < count; ++i)
              consider(v.Keys[(size_t)i].Time);
            for (int k = 0; k <= n; ++k)
              if (k != g_CutDrag.Index && (k < n || n > 0))
                consider(k < n ? (double)g_CutDrag.Pressed.Cuts[(size_t)k].Start : (double)g_CutDrag.Pressed.End);
            if (bestDistance < reach)
              return best;
            return std::round(t * rate) / rate;
          };
          double target = snapCut(g_CutDrag.Grab + (timeOf(m.x) - g_PressTime));
          float placed = CutPlace(g_CutDrag.Pressed, g_CutDrag.Index, target);
          g_CutDrag.Now = g_CutDrag.Pressed;
          if (g_CutDrag.Index < n)
            g_CutDrag.Now.Cuts[(size_t)g_CutDrag.Index].Start = placed;
          else
            g_CutDrag.Now.End = placed;
          char at[48];
          TimeText(placed, at, sizeof(at));
          cutDragText = at;
        }
      }
    }

    // A look section held: moved, trimmed or eased from the row as it was at the press (the game shows it as
    // dragged), set when let go as one step. A right click, the row changed elsewhere, or a track playing takes it back
    std::string lookDragText;
    if (g_Hold == Hold_Look)
    {
      int n = (int)g_LookDrag.Pressed.Sections.size();
      bool changed = !SameLooks(v.Looks, g_LookDrag.Pressed);
      if (io.MouseClicked[1] || changed || v.Playing || g_LookDrag.Index < 0 || g_LookDrag.Index >= n)
      {
        if (changed && !io.MouseClicked[1])
          Say("The looks changed just then (an Undo, or a file loaded): the drag ended.");
        else if (v.Playing && !io.MouseClicked[1])
          Say("A track plays: the drag ended (the looks as they were).");
        PreviewLooks(nullptr);
        g_Hold = Hold_None;
        g_LookDrag = LookDrag();
      }
      else if (!io.MouseDown[0])
      {
        if (g_LookDrag.Moved && !SameLooks(g_LookDrag.Now, g_LookDrag.Pressed))
        {
          int zone = g_LookDrag.Zone;
          SetLooksNow(g_LookDrag.Pressed, g_LookDrag.Now, zone == Look_Body ? "Move a look section" : zone == Look_EaseIn ||
            zone == Look_EaseOut ? "Change a look section's ease" : "Trim a look section");
        }
        else
          PreviewLooks(nullptr);
        g_Hold = Hold_None;
        g_LookDrag = LookDrag();
      }
      else
      {
        ImGui::SetMouseCursor(g_LookDrag.Zone == Look_Body ? ImGuiMouseCursor_ResizeAll : g_LookDrag.Zone == Look_EaseIn ?
          ImGuiMouseCursor_ResizeNESW : g_LookDrag.Zone == Look_EaseOut ? ImGuiMouseCursor_ResizeNWSE :
          ImGuiMouseCursor_ResizeEW);
        if (!g_LookDrag.Moved && fabsf(m.x - g_Press.x) > 3.f)
          g_LookDrag.Moved = true;
        if (g_LookDrag.Moved)
        {
          int k = g_LookDrag.Index;
          // (snapped as keyframes are: to the playhead, the camera edited's keyframes, the Animation rows' sections and
          // the other look sections' starts and ends, when near; else to the frames)
          auto snapLook = [&](double t)
          {
            int rate = SnapRates[g_Snap];
            if (rate <= 0 || !std::isfinite(t))
              return t;
            float x = xOf(t);
            double best = t;
            float bestDistance = reach;
            auto consider = [&](double candidate)
            {
              float d = fabsf(xOf(candidate) - x);
              if (d < bestDistance)
              {
                bestDistance = d;
                best = candidate;
              }
            };
            consider(now);
            for (int i = 0; i < count; ++i)
              consider(v.Keys[(size_t)i].Time);
            for (pose_editor::TimelineRow const& row : g_PoseRows)
              if (row.What == pose_editor::TimelineRow::Animation)
                for (pose_editor::AnimSpec const& spec : row.Sections)
                {
                  consider(spec.S.Start);
                  consider(anim_sections::End(spec.S));
                }
            for (int j = 0; j < n; ++j)
              if (j != k)
              {
                consider(g_LookDrag.Pressed.Sections[(size_t)j].Start);
                consider(looks::End(g_LookDrag.Pressed.Sections[(size_t)j]));
              }
            if (bestDistance < reach)
              return best;
            return std::round(t * rate) / rate;
          };
          looks::Section const& was = g_LookDrag.Pressed.Sections[(size_t)k];
          looks::Section s = was;
          double target = snapLook(g_LookDrag.Grab + (timeOf(m.x) - g_PressTime));
          double end = (double)looks::End(was);
          char shown[64];
          switch (g_LookDrag.Zone)
          {
          case Look_Body:
            s.Start = (float)Clamp(target, 0.0, (double)looks::MaxTime);
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%+.2f s", (double)s.Start - (double)was.Start);
            break;
          case Look_Start:
          {
            // (its end stays)
            double start = Clamp(target, 0.0, end - (double)looks::MinLength);
            s.Start = (float)start;
            s.Length = (float)(end - start);
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%.2f s long", (double)s.Length);
            break;
          }
          case Look_End:
            s.Length = (float)Clamp(target - (double)was.Start, (double)looks::MinLength, (double)looks::MaxTime);
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%.2f s long", (double)s.Length);
            break;
          case Look_EaseIn:
            s.EaseIn = (float)Clamp(target - (double)was.Start, 0.0, (double)was.Length - (double)was.EaseOut);
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "ease in %.2f s", (double)s.EaseIn);
            break;
          default:
            s.EaseOut = (float)Clamp(end - target, 0.0, (double)was.Length - (double)was.EaseIn);
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "ease out %.2f s", (double)s.EaseOut);
            break;
          }
          looks::SanitizeSection(s);
          g_LookDrag.Now = g_LookDrag.Pressed;
          g_LookDrag.Now.Sections[(size_t)k] = s;
          PreviewLooks(&g_LookDrag.Now);
          lookDragText = shown;
        }
      }
    }

    // A value's box held: changed as it's dragged (Shift: ten times as fast, Alt: a hundredth), one step when let go (a
    // right click: taken back); let go with no drag: typed in
    if (g_Hold == Hold_Value)
    {
      bool gone = v.Playing || (g_Value.Light == 0 && v.Track != g_Value.Track);
      if (io.MouseClicked[1] || gone)
      {
        EndValue(g_Value, !gone);
        g_Hold = Hold_None;
      }
      else if (!io.MouseDown[0])
      {
        if (g_Value.Moved)
          EndValue(g_Value, false);
        else
          TypeValue(g_Value, g_Value.Last);
        g_Hold = Hold_None;
      }
      else if (!g_Value.Moved)
        g_Value.Moved = fabsf(m.x - g_Press.x) > 3.f;
      else if (io.MouseDelta.x != 0.f)
      {
        ValueRule rule = RuleOf(g_Value.Light, g_Value.Row, g_Value.Raw);
        g_Value.Raw += io.MouseDelta.x * rule.Speed * (shift ? 10.0 : AltDown() ? 0.01 : 1.0);
        if (rule.High > rule.Low)
          g_Value.Raw = Clamp(g_Value.Raw, rule.Low, rule.High);
        float value = RoundValue(g_Value.Raw, rule.Decimals);
        if (value != RoundValue(g_Value.Last, rule.Decimals))
        {
          if (value == RoundValue(g_Value.Start, rule.Decimals))
            value = g_Value.Start;
          g_Value.Last = value;
          SetValue(g_Value, value);
        }
      }
      // (a preview lasts a moment: shown as long as it's held)
      if (g_Hold == Hold_Value && g_Value.Light != 0 && !SameLightsState(g_Value.Pressed, g_Value.Now))
        PreviewLights(&g_Value.Now);
    }

    // A light's key held: previewed where dragged, set as one step when let go (right click or a change: taken back)
    std::string lightDragText;
    if (g_Hold == Hold_Light)
    {
      int i = g_LightDrag.Light, k = g_LightDrag.Key;
      bool changed = !SameLightsState(v.Lights, g_LightDrag.Pressed);
      bool gone = i < 0 || i >= (int)g_LightDrag.Pressed.Lights.size() || k < 0 ||
        k >= (int)g_LightDrag.Pressed.Lights[(size_t)i].Keys.size();
      if (io.MouseClicked[1] || changed || v.Playing || gone)
      {
        if (changed && !io.MouseClicked[1])
          Say("The lights changed just then (an Undo, or a file loaded): the drag ended.");
        else if (v.Playing && !io.MouseClicked[1])
          Say("A track plays: the drag ended (the lights as they were).");
        PreviewLights(nullptr);
        g_Hold = Hold_None;
        g_LightDrag = LightDrag();
      }
      else if (!io.MouseDown[0])
      {
        if (g_LightDrag.Moved && !SameLightsState(g_LightDrag.Now, g_LightDrag.Pressed))
          SetLightsNow(g_LightDrag.Pressed, g_LightDrag.Now, g_LightDrag.Light >= 0 && g_LightDrag.Light <
            (int)g_LightDrag.Pressed.Lights.size() && g_LightDrag.Pressed.Lights[(size_t)g_LightDrag.Light].Type ==
            tl_lights::Fog ? "Move a fog key" : "Move a light key");
        else
          PreviewLights(nullptr);
        g_Hold = Hold_None;
        g_LightDrag = LightDrag();
      }
      else
      {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (!g_LightDrag.Moved && fabsf(m.x - g_Press.x) > 3.f)
          g_LightDrag.Moved = true;
        if (g_LightDrag.Moved)
        {
          // (snapped to the playhead, the camera's keyframes and other lights' keys when near; else to the frames)
          auto snapKey = [&](double t)
          {
            int rate = SnapRates[g_Snap];
            if (rate <= 0 || !std::isfinite(t))
              return t;
            float x = xOf(t);
            double best = t;
            float bestDistance = reach;
            auto consider = [&](double candidate)
            {
              float d = fabsf(xOf(candidate) - x);
              if (d < bestDistance)
              {
                bestDistance = d;
                best = candidate;
              }
            };
            consider(now);
            for (int c = 0; c < count; ++c)
              consider(v.Keys[(size_t)c].Time);
            for (size_t j = 0; j < g_LightDrag.Pressed.Lights.size(); ++j)
              if ((int)j != i)
                for (tl_lights::Key const& key : g_LightDrag.Pressed.Lights[j].Keys)
                  consider(key.Time);
            if (bestDistance < reach)
              return best;
            return std::round(t * rate) / rate;
          };
          tl_lights::Light const& was = g_LightDrag.Pressed.Lights[(size_t)i];
          float time = LightKeyTime(snapKey(g_LightDrag.Grab + (timeOf(m.x) - g_PressTime)));
          g_LightDrag.Now = g_LightDrag.Pressed;
          char shown[64];
          g_LightDrag.NowKey = k;
          if (LightKeyNear(was, time, k) >= 0)
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "another key is there");
          else
          {
            tl_lights::Light& l = g_LightDrag.Now.Lights[(size_t)i];
            l.Keys[(size_t)k].Time = time;
            g_LightDrag.NowKey = SortLightKeys(l, k);
            TimeText(time, shown, sizeof(shown));
          }
          PreviewLights(&g_LightDrag.Now);
          lightDragText = shown;
        }
      }
    }

    // (2c.1) A section held: its row made from the sections as they were at the press, each frame the mouse moved it;
    // the drag's first change one Undo step. A right click takes it back; let go, it ends (a click with no drag on a
    // picked section: that one alone picked)
    if (g_Hold == Hold_Section)
    {
      pose_editor::TimelineRow const* row = AnimRowFor(g_SecHeld);
      int index = SpecIndex(g_SecPressed, g_SecId);
      if (!row || index < 0 || io.MouseClicked[1])
      {
        if (g_SecSerial != 0 && row && pose_editor::AnimDropStep(g_SecHeld, g_SecSerial, g_SecRevision))
        {
          g_SecRevealHeld = g_SecHeld;
          g_LastEditAt = g_SecEditBefore;   // (no change after all: a Redo still waits)
          g_SecOrder.erase(g_SecSerial);
          g_SecMade.erase(g_SecSerial);
          secChanged = true;
        }
        g_SecSerial = 0;
        g_Hold = Hold_None;
      }
      else if (!io.MouseDown[0])
      {
        if (!g_SecMoved && !g_SecShift && SecPicked(g_SecHeld, g_SecId))
          g_SecPicks.assign(1, SecPick{ g_SecHeld, g_SecId });
        if (!g_SecMoved && g_SecUnpick)
          g_SecPicks.erase(std::remove_if(g_SecPicks.begin(), g_SecPicks.end(), [](SecPick const& p)
            { return !p.Voice && p.Held == g_SecHeld && p.Id == g_SecId; }), g_SecPicks.end());
        // (a drag that ended where it began: its step dropped, nothing to undo; the review of 2c.1)
        if (g_SecSerial != 0 && SameSpecs(g_SecLast, g_SecPressed) &&
          pose_editor::AnimDropStep(g_SecHeld, g_SecSerial, g_SecRevision))
        {
          g_SecRevealHeld = g_SecHeld;
          g_LastEditAt = g_SecEditBefore;
          g_SecOrder.erase(g_SecSerial);
          g_SecMade.erase(g_SecSerial);
          secChanged = true;
        }
        g_SecSerial = 0;
        g_Hold = Hold_None;
      }
      else
      {
        // (every part waits for 3 px of the mouse: a click alone changes nothing; the review of 2c.1)
        if (!g_SecMoved && fabsf(m.x - g_Press.x) > 3.f)
          g_SecMoved = true;
        if (g_SecMoved)
        {
          // A time snapped as keyframes are: to the playhead, a keyframe, another section's start or end (not the
          // ones moving), when near; else to the frames
          auto snapSec = [&](double t)
          {
            int rate = SnapRates[g_Snap];
            if (rate <= 0 || !std::isfinite(t))
              return t;
            float x = xOf(t);
            double best = t;
            float bestDistance = reach;
            auto consider = [&](double candidate)
            {
              float d = fabsf(xOf(candidate) - x);
              if (d < bestDistance)
              {
                bestDistance = d;
                best = candidate;
              }
            };
            consider(now);
            for (int i = 0; i < count; ++i)
              consider(v.Keys[(size_t)i].Time);
            for (pose_editor::TimelineRow const& other : g_PoseRows)
            {
              if (other.What == pose_editor::TimelineRow::VoiceSections)
                for (pose_editor::VoiceSpec const& spec : other.Voices)
                {
                  consider(spec.Start);
                  consider(spec.Start + VoiceShownLength(spec));
                }
              if (other.What != pose_editor::TimelineRow::Animation)
                continue;
              bool mine = other.HeldId == g_SecHeld;
              std::vector<pose_editor::AnimSpec> const& specs = mine ? g_SecPressed : other.Sections;
              for (pose_editor::AnimSpec const& spec : specs)
              {
                if (mine && (spec.Id == g_SecId || (g_SecZone == Zone_Body && SecPicked(g_SecHeld, spec.Id))))
                  continue;
                consider(spec.S.Start);
                consider(anim_sections::End(spec.S));
              }
            }
            if (bestDistance < reach)
              return best;
            return std::round(t * rate) / rate;
          };
          std::vector<pose_editor::AnimSpec> next = g_SecPressed;
          anim_sections::Section const& was = g_SecPressed[(size_t)index].S;
          anim_sections::Section& s = next[(size_t)index].S;
          double target = snapSec(g_SecGrab + (timeOf(m.x) - g_PressTime));
          std::string what;
          char shown[64];
          switch (g_SecZone)
          {
          case Zone_Body:
          {
            double moved = target - was.Start;
            size_t movedHere = 0;
            for (size_t k = 0; k < next.size(); ++k)
              if (k == (size_t)index || SecPicked(g_SecHeld, next[k].Id))
              {
                // (the one dragged on the snap itself, to the bit)
                next[k].S.Start = k == (size_t)index ? target : g_SecPressed[k].S.Start + moved;
                ++movedHere;
              }
            what = movedHere > 1 ? "Move sections" : "Move a section";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%+.2f s", moved);
            break;
          }
          case Zone_Start:
            if (g_SecRate)
              anim_sections::RateByStart(s, target);
            else if (g_SecFirstLoop)
              anim_sections::TrimFirstLoop(s, g_SecPressed[(size_t)index].ClipLength, target);
            else
              anim_sections::TrimStart(s, g_SecPressed[(size_t)index].ClipLength, target);
            what = g_SecRate ? "Change a section's play rate" : g_SecFirstLoop ? "Trim a section's first run" :
              "Trim a section";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, g_SecRate ? "x%.2f" : "%.2f s long",
              g_SecRate ? s.Rate : s.Length);
            break;
          case Zone_End:
            if (g_SecRate)
              anim_sections::RateByEnd(s, target);
            else
              anim_sections::TrimEnd(s, target);
            what = g_SecRate ? "Change a section's play rate" : "Trim a section";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, g_SecRate ? "x%.2f" : "%.2f s long",
              g_SecRate ? s.Rate : s.Length);
            break;
          case Zone_EaseIn:
            anim_sections::SetEaseIn(s, target - was.Start);
            what = "Ease a section in";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "ease in %.2f s", s.EaseIn);
            break;
          default:
            anim_sections::SetEaseOut(s, anim_sections::End(was) - target);
            what = "Ease a section out";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "ease out %.2f s", s.EaseOut);
            break;
          }
          g_SecDrag = shown;
          if (!SameSpecs(next, g_SecLast))
          {
            unsigned serial = 0;
            if (pose_editor::SetAnimSections(g_SecHeld, g_SecRevision, next, g_SecSerial == 0, &serial))
            {
              if (serial != 0)
              {
                g_SecSerial = serial;
                g_SecEditBefore = g_LastEditAt;
                SecMade(serial, what);
              }
              g_SecLast = next;
              secChanged = true;
            }
            else
            {
              Say("The Animation row changed just then (the Pose window, or a clip read for it): the drag ended.");
              g_Hold = Hold_None;
            }
          }
        }
      }
    }
    // A voice section held: as an Animation row's section (its row from the sections at the press, the drag's
    // first change one Undo step; a right click takes it back). The body moves it (and the others picked on its row);
    // its start edge trims its sound's start (its end stays); its end edge trims its end (within its sound)
    if (g_Hold == Hold_Voice)
    {
      pose_editor::TimelineRow const* row = VoiceRowFor(g_VoiceHeld);
      int index = VoiceIndex(g_VoicePressed, g_VoiceId);
      auto dropStep = [&]()
      {
        if (g_VoiceSerial != 0 && pose_editor::AnimDropStep(g_VoiceHeld, g_VoiceSerial, g_VoiceRevision))
        {
          g_SecRevealHeld = g_VoiceHeld;
          g_LastEditAt = g_VoiceEditBefore;   // (no change after all: a Redo still waits)
          g_SecOrder.erase(g_VoiceSerial);
          g_SecMade.erase(g_VoiceSerial);
          secChanged = true;
        }
      };
      if (!row || index < 0 || io.MouseClicked[1])
      {
        if (row)
          dropStep();
        g_VoiceSerial = 0;
        g_Hold = Hold_None;
      }
      else if (!io.MouseDown[0])
      {
        if (!g_VoiceMoved && !g_VoiceShift && VoicePicked(g_VoiceHeld, g_VoiceId))
          g_SecPicks.assign(1, SecPick{ g_VoiceHeld, g_VoiceId, true });
        // (a drag that ended where it began: its step dropped)
        if (SameVoices(g_VoiceLast, g_VoicePressed))
          dropStep();
        g_VoiceSerial = 0;
        g_Hold = Hold_None;
      }
      else
      {
        if (!g_VoiceMoved && fabsf(m.x - g_Press.x) > 3.f)
          g_VoiceMoved = true;
        if (g_VoiceMoved)
        {
          // (snapped as a section of an Animation row is: the playhead, a keyframe, another section's start or end,
          // not the ones moving)
          auto snapVoice = [&](double t)
          {
            int rate = SnapRates[g_Snap];
            if (rate <= 0 || !std::isfinite(t))
              return t;
            float x = xOf(t);
            double best = t;
            float bestDistance = reach;
            auto consider = [&](double candidate)
            {
              float d = fabsf(xOf(candidate) - x);
              if (d < bestDistance)
              {
                bestDistance = d;
                best = candidate;
              }
            };
            consider(now);
            for (int i = 0; i < count; ++i)
              consider(v.Keys[(size_t)i].Time);
            for (pose_editor::TimelineRow const& other : g_PoseRows)
            {
              if (other.What == pose_editor::TimelineRow::Animation)
                for (pose_editor::AnimSpec const& spec : other.Sections)
                {
                  consider(spec.S.Start);
                  consider(anim_sections::End(spec.S));
                }
              if (other.What != pose_editor::TimelineRow::VoiceSections)
                continue;
              bool mine = other.HeldId == g_VoiceHeld;
              std::vector<pose_editor::VoiceSpec> const& specs = mine ? g_VoicePressed : other.Voices;
              for (pose_editor::VoiceSpec const& spec : specs)
              {
                if (mine && (spec.Id == g_VoiceId || (g_VoiceZone == VZone_Body && VoicePicked(g_VoiceHeld, spec.Id))))
                  continue;
                consider(spec.Start);
                consider(spec.Start + VoiceShownLength(spec));
              }
            }
            if (bestDistance < reach)
              return best;
            return std::round(t * rate) / rate;
          };
          std::vector<pose_editor::VoiceSpec> next = g_VoicePressed;
          pose_editor::VoiceSpec const& was = g_VoicePressed[(size_t)index];
          pose_editor::VoiceSpec& s = next[(size_t)index];
          double target = snapVoice(g_VoiceGrab + (timeOf(m.x) - g_PressTime));
          std::string what;
          char shown[64];
          double least = pose_editor::VoiceMinLength;
          if (g_VoiceZone == VZone_Start && was.SoundLength > 0.0)
          {
            // (its start and its sound's start move together: from its sound's own start to its end less the least)
            double d = Clamp(target - was.Start, -was.In, (std::max)(0.0, was.Length - least));
            s.Start = was.Start + d;
            s.In = was.In + d;
            s.Length = was.Length - d;
            what = "Trim a voice";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%.2f s long", s.Length);
          }
          else if (g_VoiceZone == VZone_End && was.SoundLength > 0.0)
          {
            s.Length = Clamp(target - was.Start, (std::min)(least, was.SoundLength - was.In),
              (std::max)(0.0, was.SoundLength - was.In));
            what = "Trim a voice";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%.2f s long", s.Length);
          }
          else
          {
            double moved = target - was.Start;
            size_t movedHere = 0;
            for (size_t k = 0; k < next.size(); ++k)
              if (k == (size_t)index || VoicePicked(g_VoiceHeld, next[k].Id))
              {
                next[k].Start = k == (size_t)index ? target : g_VoicePressed[k].Start + moved;
                ++movedHere;
              }
            what = movedHere > 1 ? "Move voices" : "Move a voice";
            _snprintf_s(shown, sizeof(shown), _TRUNCATE, "%+.2f s", moved);
          }
          g_VoiceDrag = shown;
          if (!SameVoices(next, g_VoiceLast))
          {
            unsigned serial = 0;
            if (pose_editor::SetVoiceSections(g_VoiceHeld, g_VoiceRevision, next, g_VoiceSerial == 0, &serial))
            {
              if (serial != 0)
              {
                g_VoiceSerial = serial;
                g_VoiceEditBefore = g_LastEditAt;
                SecMade(serial, what);
              }
              g_VoiceLast = next;
              secChanged = true;
            }
            else
            {
              Say("The Voices row changed just then (the Pose window's Voice tab, or a file read for it): the drag "
                "ended.");
              g_Hold = Hold_None;
            }
          }
        }
      }
    }
    // Delete: the sections picked
    if (DeleteActs() && ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Delete), false))
    {
      DeletePicked();
      secChanged = true;
    }

    // The wheel over the rows scrolls them, three a step (not while one's box is typed in: it stays in sight); with Ctrl,
    // or over the ruler or the view's bar, it zooms about the mouse; with Shift it pans
    bool barHeld = g_Hold == Hold_ViewMove || g_Hold == Hold_ViewLeft || g_Hold == Hold_ViewRight;
    // (the keys' own state: io's may stay down on this thread)
    bool wheelCtrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, wheelShift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool overCanvas = canvasHovered || (scrollHovered && !scrollHeld);
    if ((canvasHovered || scrollHovered) && m.y >= rowsTop && g_Hold == Hold_None && !wheelShift && !wheelCtrl)
    {
      if (io.MouseWheel != 0.f && !g_Typing.On && !scrollHeld)
      {
        g_WheelRows -= io.MouseWheel * (float)(std::min)(3, (std::max)(1, rowsFit - 1));
        int whole = (int)g_WheelRows;
        g_WheelRows -= (float)whole;
        scrollTo(g_RowScroll + whole);
      }
    }
    else if ((overCanvas || barHovered) && io.MouseWheel != 0.f && !barHeld && g_Hold != Hold_Pan &&
      g_Hold != Hold_Section && g_Hold != Hold_Cut && g_Hold != Hold_Look && g_Hold != Hold_Light &&
      g_Hold != Hold_Voice && g_Hold != Hold_Value)
    {
      if (wheelShift)
        g_ViewStart -= io.MouseWheel * g_ViewSpan * 0.15;
      else
      {
        double pivot = canvasHovered && m.x >= k0 && m.x <= k1 ? timeOf(m.x) : now;
        double span = Clamp(g_ViewSpan * std::pow(0.85, (double)io.MouseWheel), MinSpan, MaxSpan);
        g_ViewStart = pivot - (pivot - g_ViewStart) * span / g_ViewSpan;
        g_ViewSpan = span;
      }
    }
    if (zoomIn || zoomOut)
    {
      double span = Clamp(g_ViewSpan * (zoomIn ? 0.7 : 1.0 / 0.7), MinSpan, MaxSpan);
      g_ViewStart = now - (now - g_ViewStart) * span / g_ViewSpan;
      g_ViewSpan = span;
    }
    if (!std::isfinite(g_ViewStart) || !std::isfinite(g_ViewSpan))
    {
      g_ViewStart = fitStart;
      g_ViewSpan = fitSpan;
    }
    g_ViewSpan = Clamp(g_ViewSpan, MinSpan, MaxSpan);
    g_ViewStart = Clamp(g_ViewStart, -MaxSpan, 2.0 * MaxLength);

    // (2c.1) the Animation rows as this frame's edits left them
    if (secChanged)
    {
      if (!pose_editor::TimelineRows(g_PoseRows))
        g_PoseRows.clear();
      keepPicks();
      listExtras();
    }
    g_SecRevealHeld = 0;

    // The cuts on and the playhead moved (or the cuts changed), not playing: the cut's camera there is edited
    bool cutsJustSet = g_CutsSetFrame == ImGui::GetFrameCount() - 1;
    if ((playheadMoved || cutsJustSet) && cutsOn && !v.Playing && a.SelectTrack < 0)
    {
      int k = CutSeenAt(v.Cuts, now);
      if (k >= 0 && v.Cuts.Cuts[(size_t)k].Track < (int)v.Cameras.size())
        a.SelectTrack = v.Cuts.Cuts[(size_t)k].Track;
    }

    // ---- The edits, then what there is now (one call under the lock)
    double timeBeforeSecondLook = g_Time.load();   // (2a.1)
    WithPlayer([&](TrackPlayer& player, bool cameraOn)
    {
      Apply(player, cameraOn, a);
      Look(player, cameraOn, v);
      player.TimelineValuesAt(v.Playing && !v.Sequence ? v.Time : now, g_Values);
    });
    count = (int)v.Keys.size();
    {
      // (another camera edited, the cuts changed: the rows again, the one under the mouse found in them)
      bool hadHover = hoverExtra >= 0 && hoverExtra < (int)extras.size();
      Extra hovered = hadHover ? extras[(size_t)hoverExtra] : Extra();
      listExtras();
      hoverExtra = -1;
      for (int index = 0; index < extraCount && hadHover; ++index)
      {
        Extra const& e = extras[(size_t)index];
        if (e.Pose == hovered.Pose && e.Lane == hovered.Lane && e.Camera == hovered.Camera && e.Cuts == hovered.Cuts &&
          e.Looks == hovered.Looks && e.LookLayer == hovered.LookLayer && e.Light == hovered.Light &&
          e.LightLane == hovered.LightLane)
        {
          hoverExtra = index;
          break;
        }
      }
      for (int index = 0; index < extraCount && g_ShowRow != Show_None; ++index)
        if (g_ShowRow == Show_Cuts ? cutsAt(index) : g_ShowRow == Show_Looks ? looksAt(index) : lightAt(index) >= 0 &&
          lightAt(index) == (int)v.Lights.Lights.size() - 1)
        {
          int row = cameraRows + index;
          scrollTo((std::max)((std::min)(g_RowScroll, row), row - rowsFit + 1));
          g_ShowRow = Show_None;
        }
      g_ShowRow = Show_None;
      placeThumb();
    }
    // (another track, or other keyframes: the selection was of those; a hotkey on the game thread may do it between
    // the two looks)
    if (v.Track != g_SelectedTrack || count != g_SelectedCount)
    {
      g_Selected.clear();
      g_SelectedTrack = v.Track;
      g_SelectedCount = count;
    }
    MapPicked(count);
    // (the steps this window made that are gone from the player's Undo and Redo: forgotten)
    for (auto at = g_Made.begin(); at != g_Made.end();)
    {
      bool kept = std::find(v.Undo.begin(), v.Undo.end(), at->first) != v.Undo.end() ||
        std::find(v.Redo.begin(), v.Redo.end(), at->first) != v.Redo.end();
      if (!kept)
      {
        g_MadeOrder.erase(at->first);   // (2c.1)
        g_CamUndone.erase(at->first);
      }
      at = kept ? std::next(at) : g_Made.erase(at);
    }
    length = std::isfinite(v.Length) && v.Length > 0.0 ? (std::min)(v.Length, MaxLength) : 0.0;
    if (v.Playing && !v.Sequence)
    {
      now = v.Time;
      StorePlayhead(timeBeforeSecondLook, now, false, v.CameraOn);   // (2a.1: as above)
    }
    else if (!v.Playing && timeBeforeSecondLook > length)
    {
      // (2a.2) this window's own edits shortened its track (a delete, down to one keyframe too; a drag; its Undo or
      // Redo): clamped now, while posed characters still follow it, so they're kept as when it's shortened elsewhere
      now = length;
      StorePlayhead(timeBeforeSecondLook, now, true, v.CameraOn);
    }
    // Previews while drawn with no track playing and one to play (the game thread and the camera's overlay read it)
    bool previewing = !v.Playing && count >= 2;
    // The Timeline's clock runs with two keyframes on the camera edited, or with the camera cuts on
    cutsOn = v.Cuts.Row && v.Cuts.On && !v.Cuts.Cuts.empty();
    bool clockRuns = count >= 2 || cutsOn;
    bool follow = g_Open && clockRuns;   // (not in the frame its X closed it)
    SetFollow(follow, false);
    // (2a.1) said the first time a showing of the window gives posed characters its time with no track playing
    // (opened, unfolded; else the camera turned on, the track's second keyframe, a row put on the track's clock): they
    // go to the playhead then. Not over a note of its own still shown: once that one has gone.
    bool takes = follow && v.CameraOn && std::any_of(g_PoseRows.begin(), g_PoseRows.end(), OnClock);
    if (takes && !g_TakesPoses && !v.Playing && !g_Kept.load() && !g_TakeSaid)
      g_TakeToSay = true;
    if (!takes)
      g_TakeToSay = false;
    if (g_TakeToSay && (g_Note.empty() || GetTickCount64() - g_NoteAt >= 8000))
    {
      Done("Posed characters on the track's clock follow this playhead while this window is shown with the camera on "
        "(a shot sequence playing gives them its own time). Closed, keyframes and Animation rows on that clock stay "
        "where they are; clips and voices on it go back to where they are with no track playing.");
      g_TakeToSay = false;
      g_TakeSaid = true;
    }
    g_TakesPoses = takes;
    g_PreviewAt = previewing ? (unsigned long long)GetTickCount64() : 0ull;
    g_PreviewFrame = previewing ? ImGui::GetFrameCount() : -100;
    // The track's delete, undo and redo keys wait while this window (its popups too) is in front with picks, a moment
    // after its Delete, Ctrl+Z or Ctrl+Y, or after its Delete, Undo or Redo with the mouse over it (HoldsTrackKeys)
    bool overWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
      ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    bool holdsKeys = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      (!g_Selected.empty() || !g_SecPicks.empty() || GetTickCount64() - g_KeysUsedAt < 250 ||
      (g_KeysKept && overWindow)) && !g_KeysLetGo;
    g_HoldsKeysAt = holdsKeys ? (unsigned long long)GetTickCount64() : 0ull;
    // Delete is the tools' Freeze time key too (by default): that waits while Delete would delete sections here, and a
    // moment after (HoldsDeleteKey)
    bool holdsDelete = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !g_KeysLetGo &&
      (DeleteActs() || GetTickCount64() - g_KeysUsedAt < 250);
    g_DeleteHeldAt = holdsDelete ? (unsigned long long)GetTickCount64() : 0ull;
    // Ctrl is the camera's Move down key too: taken here (HoldsCtrl) on a section's edge, in a play-rate drag, or gone
    // down then (until let go) or with the mouse over the rows, or over the window with the keys held (300 ms, or until
    // let go once Ctrl is used here: the wheel's zoom, Ctrl+Z / Ctrl+Y, the mouse on an edge, a play-rate drag); Ctrl+Z
    // / Ctrl+Y and the zoom here take it too; not drawn a while: none went down here
    unsigned long long drawnAt = GetTickCount64();
    bool ctrl = CtrlDown();
    if (drawnAt - g_LastDrawnAt > 250)
    {
      g_CtrlWasDown = ctrl;
      g_CtrlClaim = false;
    }
    g_LastDrawnAt = drawnAt;
    bool holdsCtrl = (canvasHovered && g_Hold == Hold_None && (hs.Zone == Zone_Start || hs.Zone == Zone_End)) ||
      (g_Hold == Hold_Section && g_SecRate);
    // (not on a camera's "+", where the last keyframe left the mouse; nor playing: Ctrl is manual play's back key)
    bool ctrlHere = (holdsKeys && overWindow) || (!v.Playing && !cmh.Key && (overCanvas || barHovered));
    bool ctrlZoom = wheelCtrl && io.MouseWheel != 0.f && (overCanvas || barHovered);
    // (ended by the key's own state too: io.KeyCtrl may not follow it on this thread)
    if (!ctrl || (GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0)
      g_CtrlClaim = false;
    else if (!g_CtrlWasDown && (holdsCtrl || ctrlHere))
    {
      g_CtrlClaim = true;
      g_CtrlClaimUsed = holdsCtrl;
      g_CtrlClaimAt = drawnAt;
    }
    if (ctrlZoom || (ctrl && (ctrlZ || ctrlY)))
    {
      g_CtrlClaim = true;
      g_CtrlClaimUsed = true;
    }
    if (g_CtrlClaim && holdsCtrl)
      g_CtrlClaimUsed = true;
    if (g_CtrlClaim && !g_CtrlClaimUsed && drawnAt - g_CtrlClaimAt > 300)
      g_CtrlClaim = false;
    g_CtrlWasDown = ctrl;
    g_CtrlHeldAt = holdsCtrl || g_CtrlClaim ? drawnAt : 0ull;
    if (g_CtrlClaim && g_CtrlClaimUsed)
      g_CtrlUsedAt = drawnAt;

    // ---- Drawing
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImFont* textFont = ImGui::GetFont();
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const ImU32 line = ImGui::GetColorU32(ImGuiCol_Border);
    const ImU32 stripe = IM_COL32(255, 255, 255, 10);
    const ImU32 keyColour = IM_COL32(255, 205, 60, 255);     // as the drawn path's dots
    const ImU32 orbitColour = IM_COL32(120, 230, 215, 255);
    const ImU32 shadow = IM_COL32(0, 0, 0, 200);
    const ImU32 playhead = IM_COL32(245, 245, 245, 255);
    const ImU32 red = IM_COL32(212, 42, 42, 255);
    const ImU32 poseColour = IM_COL32(255, 150, 60, 255);     // the other rows': the pose's own orange,
    const ImU32 clipColour = IM_COL32(170, 140, 255, 255);    // a clip, a voice, the replay
    const ImU32 voiceColour = IM_COL32(110, 220, 120, 255);
    const ImU32 replayColour = IM_COL32(120, 180, 255, 255);
    const ImU32 cutColour = IM_COL32(90, 200, 240, 255);       // the camera cuts
    const ImU32 lookColour = IM_COL32(215, 215, 95, 255);      // the looks
    const ImU32 lightColour = IM_COL32(255, 235, 175, 255);    // the lights
    auto extraColour = [&](int index)
    {
      if (cutsAt(index))
        return cutColour;
      if (looksAt(index))
        return lookColour;
      if (lightAt(index) >= 0)
        return lightColour;
      if (cameraAt(index) >= 0)
        return keyColour;
      if (!poseAt(index))
        return replayColour;
      int what = poseAt(index)->What;
      return what == pose_editor::TimelineRow::Keys ? poseColour : what == pose_editor::TimelineRow::Clip ? clipColour :
        what == pose_editor::TimelineRow::Animation ? animColour : voiceColour;
    };
    char label[96];
    const ImU32 axisColours[3] = { IM_COL32(235, 105, 95, 255), IM_COL32(110, 215, 110, 255),
      IM_COL32(105, 160, 245, 255) };
    const int rowChannels[] = { -1, TrackPlayer::Channel_Fov, TrackPlayer::Channel_Time, TrackPlayer::Channel_Speed,
      TrackPlayer::Channel_Shake, TrackPlayer::Channel_Blur, TrackPlayer::Channel_X, TrackPlayer::Channel_Y,
      TrackPlayer::Channel_Z, TrackPlayer::Channel_Pitch, TrackPlayer::Channel_Yaw, TrackPlayer::Channel_Roll };
    // The edited camera's value on a row, and a light's on a lane: whether there's a number
    auto cameraValue = [&](int kind, float& value)
    {
      value = g_Values.V[rowChannels[kind]];
      return g_Values.Any && (kind == Row_Speed ? value > 0.f : (kind != Row_Time && kind != Row_Shake) ||
        value >= 0.f);
    };
    auto lightValue = [&](int li, int lane, tl_lights::State& s, float& value)
    {
      tl_lights::Light const* shown = &v.Lights.Lights[(size_t)li];
      if (g_Hold == Hold_Value && g_Value.Light == shown->Uid && li < (int)g_Value.Now.Lights.size())
        shown = &g_Value.Now.Lights[(size_t)li];
      int there = LightKeyNear(*shown, LightKeyTime(now), -1);
      s = there >= 0 && !v.Playing ? shown->Keys[(size_t)there].S : tl_lights::StateAt(*shown, now,
        &LightManager::ColorOfTemperature);
      return LightLaneNumber(s, lane, value);
    };
    // (Tab in a box: the next number down, or up, its row brought in sight)
    if (g_TypeNextStep != 0)
    {
      struct ValueRow { int Light, Row, At; bool Has; };
      std::vector<ValueRow> all;
      float value = 0.f;
      for (int r = 1; r < cameraRows; ++r)
      {
        bool has = cameraValue(rows[(size_t)r], value);
        all.push_back({ 0, rowChannels[rows[(size_t)r]], r, has });
      }
      for (int index = 0; index < extraCount; ++index)
        if (lightAt(index) >= 0 && lightLaneAt(index) != LLane_Row)
        {
          tl_lights::State s;
          bool has = lightValue(lightAt(index), lightLaneAt(index), s, value);
          all.push_back({ v.Lights.Lights[(size_t)lightAt(index)].Uid, lightLaneAt(index), cameraRows + index, has });
        }
      int at = 0, last = (int)all.size();
      while (at < last && (all[(size_t)at].Light != g_TypeNextLight || all[(size_t)at].Row != g_TypeNextRow))
        ++at;
      if (at < last)
        do
          at += g_TypeNextStep;
        while (at >= 0 && at < last && !all[(size_t)at].Has);
      g_TypeNextRow = -1;
      if (at >= 0 && at < last)
      {
        ValueRow const& next = all[(size_t)at];
        g_TypeNextLight = next.Light;
        g_TypeNextRow = next.Row;
        scrollTo((std::max)((std::min)(g_RowScroll, next.At), next.At - rowsFit + 1));
        placeThumb();
      }
      g_TypeNextStep = 0;
    }

    // A value's box at its row's name (swatch: a light's picked color); kept for the mouse when it's whole
    g_Boxes.clear();
    auto valueBox = [&](float y0, int light, int row, float value, bool has, char const* none, ImU32 swatch)
    {
      ValueBox box;
      box.Light = light;
      box.Row = row;
      box.P0 = ImVec2(k0 - font * 0.7f - boxWidth, y0 + 2.f);
      box.P1 = ImVec2(k0 - font * 0.7f, y0 + rowHeight - 2.f);
      box.Value = value;
      box.Has = has;
      bool held = g_Hold == Hold_Value && g_Value.Light == light && g_Value.Row == row;
      bool whole = box.P1.y <= c1.y;
      bool over = held || (g_Hold == Hold_None && canvasHovered && whole && m.x >= box.P0.x && m.x < box.P1.x &&
        m.y >= box.P0.y && m.y < box.P1.y);
      draw->AddRectFilled(box.P0, box.P1, swatch ? swatch : ImGui::GetColorU32(held ? ImGuiCol_FrameBgActive : over ?
        ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 2.f);
      char shown[48] = "";
      if (has)
      {
        ValueText(light, row, value, shown, sizeof(shown), true);
        for (int fewer = 0; fewer < 3 && ImGui::CalcTextSize(shown).x > boxWidth - font * 0.4f; ++fewer)
          ValueText(light, row, value, shown, sizeof(shown), false, fewer);
      }
      else
        strncpy_s(shown, none, _TRUNCATE);
      // (still too long: its end as "..")
      if (ImGui::CalcTextSize(shown).x > boxWidth - font * 0.4f)
      {
        size_t length = strlen(shown);
        while (length > 1 && ImGui::CalcTextSize(shown, shown + length).x + ImGui::CalcTextSize("..").x > boxWidth -
          font * 0.4f)
          --length;
        strncpy_s(shown + length, sizeof(shown) - length, "..", _TRUNCATE);
      }
      draw->PushClipRect(box.P0, box.P1, true);
      draw->AddText(ImVec2(box.P0.x + font * 0.25f, y0 + (rowHeight - font) * 0.5f), has && !v.Playing ? text : dim,
        shown);
      draw->PopClipRect();
      if (whole)
        g_Boxes.push_back(box);
    };

    draw->PushClipRect(c0, c1, true);
    // The ruler: a step that leaves room for its labels
    static const double steps[] = { 0.05, 0.1, 0.2, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0,
      600.0, 1800.0, 3600.0, 7200.0, 21600.0, 43200.0, 86400.0, 172800.0, 432000.0 };
    double step = steps[sizeof(steps) / sizeof(steps[0]) - 1];
    for (double s : steps)
      if ((float)(s / g_ViewSpan) * keysWidth >= font * 4.5f)
      {
        step = s;
        break;
      }
    double tenths = step * 10.0;
    int decimals = step >= 1.0 ? 0 : (fabs(tenths - std::round(tenths)) < 1e-9 ? 1 : 2);
    draw->AddLine(ImVec2(c0.x, rowsTop - 1.f), ImVec2(c1.x, rowsTop - 1.f), line);
    draw->PushClipRect(ImVec2(k0 - font * 0.5f, c0.y), ImVec2(c1.x, c1.y), true);
    long long firstStep = (long long)std::floor(g_ViewStart / step);
    for (int n = 0; n < 400; ++n)
    {
      double t = (double)(firstStep + n) * step;
      if (t > g_ViewStart + g_ViewSpan)
        break;
      if (t < -1e-9)
        continue;
      float x = xOf(t);
      draw->AddLine(ImVec2(x, rowsTop - font * 0.45f), ImVec2(x, rowsTop - 1.f), dim);
      TimeText(t, label, sizeof(label), decimals, true);
      draw->AddText(ImVec2(x + 2.f, c0.y + font * 0.1f), dim, label);
    }
    draw->PopClipRect();

    // (2a.3, 2c.1) the time kept for posed characters, in the top-left cell
    g_KeptCueText.clear();
    if (!keptWhy.empty())
    {
      char keptAt[48];
      TimeText(g_KeptAt.load(), keptAt, sizeof(keptAt));
      g_KeptCueText = std::string("Kept at ") + keptAt;
      // (2c.1.1: a narrow cell, a wide font: "Kept" and the time, else the time alone)
      float room = k0 - font * 0.6f - (c0.x + font * 0.3f);
      if (ImGui::CalcTextSize(g_KeptCueText.c_str()).x > room)
        g_KeptCueText = std::string("Kept ") + keptAt;
      if (ImGui::CalcTextSize(g_KeptCueText.c_str()).x > room)
        g_KeptCueText = keptAt;
      draw->PushClipRect(ImVec2(c0.x, c0.y), ImVec2(k0 - font * 0.6f, rowsTop), true);
      draw->AddText(ImVec2(c0.x + font * 0.3f, c0.y + (rulerHeight - font) * 0.5f), IM_COL32(255, 204, 51, 255),
        g_KeptCueText.c_str());
      draw->PopClipRect();
      g_KeptCueFrame = ImGui::GetFrameCount();
    }

    // The rows: names on the left (each value's box beside its own), keys on the right
    // (a camera's "+", lit under the mouse)
    auto keyButton = [&](float y0, float y1, bool over)
    {
      float bx1 = k0 - font * 0.3f, bx0 = bx1 - plusWidth;
      if (over)
        draw->AddRectFilled(ImVec2(bx0, y0 + 2.f), ImVec2(bx1 - 1.f, y1 - 2.f),
          ImGui::GetColorU32(ImGuiCol_ButtonHovered), 2.f);
      draw->AddText(ImVec2(bx0 + font * 0.3f, y0 + (rowHeight - font) * 0.5f), over ? text : keyColour, "+");
    };
    for (size_t r = (size_t)g_RowScroll; r < rows.size(); ++r)
    {
      float y0 = rowY((int)r), y1 = y0 + rowHeight;
      if (y0 >= c1.y)
        break;
      if (r % 2 == 0)
        draw->AddRectFilled(ImVec2(c0.x, y0), ImVec2(c1.x, (std::min)(y1, c1.y)), stripe);
      float ty = y0 + (rowHeight - font) * 0.5f;
      if (rows[r] == Row_Keys)
      {
        // Its arrow (its lanes), its name, its "+"
        float cy = (y0 + y1) * 0.5f, side = font * 0.22f, ax = c0.x + font * 0.45f;
        ImU32 arrow = cmh.Arrow ? text : keyColour;
        if (g_CameraLanesOpen)
          draw->AddTriangleFilled(ImVec2(ax - side * 1.3f, cy - side * 0.7f), ImVec2(ax + side * 1.3f, cy - side * 0.7f),
            ImVec2(ax, cy + side * 1.1f), arrow);
        else
          draw->AddTriangleFilled(ImVec2(ax - side * 0.7f, cy - side * 1.3f), ImVec2(ax + side * 1.1f, cy),
            ImVec2(ax - side * 0.7f, cy + side * 1.3f), arrow);
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(k0 - font * 0.3f - plusWidth, y1), true);
        draw->AddText(ImVec2(c0.x + font * 0.9f, ty), text, v.Name.c_str());
        draw->PopClipRect();
        keyButton(y0, (std::min)(y1, c1.y), cmh.Key && cmh.Track == v.Track);
      }
      else
      {
        draw->AddText(ImVec2(c0.x + (rows[r] >= Row_X ? font * 1.6f : font * 0.9f), ty), dim, rowNames[rows[r]]);
        float value = 0.f;
        bool has = cameraValue(rows[r], value);
        valueBox(y0, 0, rowChannels[rows[r]], value, has, "-", 0);
      }
    }
    const int firstExtra = (std::max)(0, g_RowScroll - cameraRows);
    for (int index = firstExtra; index < extraCount; ++index)
    {
      float y0 = extraY(index), y1 = y0 + rowHeight;
      if (y0 >= c1.y)
        break;
      if ((cameraRows + index) % 2 == 0)
        draw->AddRectFilled(ImVec2(c0.x, y0), ImVec2(c1.x, (std::min)(y1, c1.y)), stripe);
      float ty = y0 + (rowHeight - font) * 0.5f;
      float cy = (y0 + y1) * 0.5f;
      if (cutsAt(index))
      {
        // The Camera cuts row: its tick (on: they play and preview), its name, its "+"
        float bx0 = c0.x + font * 0.25f, by0 = cy - font * 0.3f, box = font * 0.6f;
        draw->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), ImGui::GetColorU32(ch.Tick ?
          ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 2.f);
        draw->AddRect(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), ch.Tick ? text : line, 2.f);
        if (v.Cuts.On)
          draw->AddRectFilled(ImVec2(bx0 + box * 0.25f, by0 + box * 0.25f), ImVec2(bx0 + box * 0.75f,
            by0 + box * 0.75f), cutColour, 1.f);
        float nameRight = k0 - font * 0.3f - plusWidth;
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(nameRight, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 1.1f, ty), v.Cuts.On ? text : dim, "Camera cuts");
        draw->PopClipRect();
        if (ch.Plus)
          draw->AddRectFilled(ImVec2(nameRight, y0 + 2.f), ImVec2(k0 - font * 0.3f - 1.f, y1 - 2.f),
            ImGui::GetColorU32(ImGuiCol_ButtonHovered), 2.f);
        draw->AddText(ImVec2(nameRight + font * 0.3f, ty), ch.Plus ? text : cutColour, "+");
        continue;
      }
      if (looksAt(index) && lookLayerAt(index) >= 0)
      {
        // A layer: its look's effects indented under the row's name (the top layer wins)
        int k = lookLayerAt(index);
        bool over = lh.Layer == k && lh.Name;
        std::string name = LookName(v.Looks.Sections[(size_t)k]);
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(k0 - font * 0.3f, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 1.9f, ty), over ? text : dim, name.c_str());
        draw->PopClipRect();
        continue;
      }
      if (looksAt(index))
      {
        // The Looks row: its tick (on: its sections change the VISUALS effects), its arrow (its layers), its name,
        // its "+"
        float side = font * 0.22f, ax = c0.x + font * 1.45f;
        ImU32 arrow = lh.Arrow ? text : lookColour;
        if (g_LookLayersOpen)
          draw->AddTriangleFilled(ImVec2(ax - side * 1.3f, cy - side * 0.7f), ImVec2(ax + side * 1.3f, cy - side * 0.7f),
            ImVec2(ax, cy + side * 1.1f), arrow);
        else
          draw->AddTriangleFilled(ImVec2(ax - side * 0.7f, cy - side * 1.3f), ImVec2(ax + side * 1.1f, cy),
            ImVec2(ax - side * 0.7f, cy + side * 1.3f), arrow);
        float bx0 = c0.x + font * 0.25f, by0 = cy - font * 0.3f, box = font * 0.6f;
        draw->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), ImGui::GetColorU32(lh.Tick ?
          ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 2.f);
        draw->AddRect(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), lh.Tick ? text : line, 2.f);
        if (v.Looks.On)
          draw->AddRectFilled(ImVec2(bx0 + box * 0.25f, by0 + box * 0.25f), ImVec2(bx0 + box * 0.75f,
            by0 + box * 0.75f), lookColour, 1.f);
        float nameRight = k0 - font * 0.3f - plusWidth;
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(nameRight, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 1.9f, ty), v.Looks.On ? text : dim, "Looks");
        draw->PopClipRect();
        if (lh.Plus)
          draw->AddRectFilled(ImVec2(nameRight, y0 + 2.f), ImVec2(k0 - font * 0.3f - 1.f, y1 - 2.f),
            ImGui::GetColorU32(ImGuiCol_ButtonHovered), 2.f);
        draw->AddText(ImVec2(nameRight + font * 0.3f, ty), lh.Plus ? text : lookColour, "+");
        continue;
      }
      if (lightAt(index) >= 0)
      {
        int li = lightAt(index), lane = lightLaneAt(index);
        tl_lights::Light const& l = v.Lights.Lights[(size_t)li];
        if (lane != LLane_Row)
        {
          // A lane: its name indented under its light's, its value at the playhead
          draw->AddText(ImVec2(c0.x + font * 1.9f, ty), dim, LightLaneNames[lane]);
          tl_lights::State s;
          float value = 0.f;
          bool has = lightValue(li, lane, s, value);
          ImU32 swatch = 0;
          float c[3];
          if (!has && LaneColour(s, lane, c))
          {
            float most = (std::max)(1e-6f, (std::max)(c[0], (std::max)(c[1], c[2])));
            swatch = IM_COL32((int)(c[0] / most * 255.f), (int)(c[1] / most * 255.f), (int)(c[2] / most * 255.f), 255);
          }
          valueBox(y0, l.Uid, lane, value, has, swatch ? "" : LightLaneValue(s, lane).c_str(), swatch);
          continue;
        }
        // A light's row: its tick (on: it lights), its arrow (its lanes), its name, its "+"
        bool overRow = lih.Light == li;
        float bx0 = c0.x + font * 0.25f, by0 = cy - font * 0.3f, box = font * 0.6f;
        draw->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), ImGui::GetColorU32(overRow && lih.Tick ?
          ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 2.f);
        draw->AddRect(ImVec2(bx0, by0), ImVec2(bx0 + box, by0 + box), overRow && lih.Tick ? text : line, 2.f);
        if (l.On)
          draw->AddRectFilled(ImVec2(bx0 + box * 0.25f, by0 + box * 0.25f), ImVec2(bx0 + box * 0.75f,
            by0 + box * 0.75f), lightColour, 1.f);
        float side = font * 0.22f, ax = c0.x + font * 1.45f;
        ImU32 arrow = overRow && lih.Arrow ? text : lightColour;
        if (LightLanesOpen(l.Uid))
          draw->AddTriangleFilled(ImVec2(ax - side * 1.3f, cy - side * 0.7f), ImVec2(ax + side * 1.3f, cy - side * 0.7f),
            ImVec2(ax, cy + side * 1.1f), arrow);
        else
          draw->AddTriangleFilled(ImVec2(ax - side * 0.7f, cy - side * 1.3f), ImVec2(ax + side * 1.1f, cy),
            ImVec2(ax - side * 0.7f, cy + side * 1.3f), arrow);
        float nameRight = k0 - font * 0.3f - plusWidth;
        std::string name = LightRowName(l);
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(nameRight, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 1.9f, ty), l.On ? text : dim, name.c_str());
        draw->PopClipRect();
        if (overRow && lih.Plus)
          draw->AddRectFilled(ImVec2(nameRight, y0 + 2.f), ImVec2(k0 - font * 0.3f - 1.f, y1 - 2.f),
            ImGui::GetColorU32(ImGuiCol_ButtonHovered), 2.f);
        draw->AddText(ImVec2(nameRight + font * 0.3f, ty), overRow && lih.Plus ? text : lightColour, "+");
        continue;
      }
      if (cameraAt(index) >= 0)
      {
        // Another camera: a key's diamond, its name (a click makes it the one edited), its "+"
        float ax = c0.x + font * 0.4f, side = font * 0.26f;
        ImVec2 q[4] = { ImVec2(ax, cy - side), ImVec2(ax + side, cy), ImVec2(ax, cy + side), ImVec2(ax - side, cy) };
        draw->AddConvexPolyFilled(q, 4, (keyColour & 0x00FFFFFFu) | (170u << 24));
        bool over = cmh.Name && cmh.Track == cameraAt(index);
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(k0 - font * 0.3f - plusWidth, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 0.9f, ty), over ? text : dim,
          v.Cameras[(size_t)cameraAt(index)].Name.c_str());
        draw->PopClipRect();
        keyButton(y0, (std::min)(y1, c1.y), cmh.Key && cmh.Track == cameraAt(index));
        continue;
      }
      pose_editor::TimelineRow const* poseRow = poseAt(index);
      int lane = laneAt(index);
      bool anim = poseRow && poseRow->What == pose_editor::TimelineRow::Animation;
      bool voices = poseRow && poseRow->What == pose_editor::TimelineRow::VoiceSections;
      if (poseRow && lane != Lane_Row)
      {
        // A lane: its name, indented under its row's
        draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(k0 - font * 0.3f, (std::min)(y1, c1.y)), true);
        draw->AddText(ImVec2(c0.x + font * 1.6f, ty), dim, LaneNames[lane]);
        draw->PopClipRect();
        continue;
      }
      if (poseRow)
        _snprintf_s(label, sizeof(label), _TRUNCATE, "%s%s%s", poseRow->What == pose_editor::TimelineRow::Keys ?
          "Pose: " : "", poseRow->Name.c_str(), (anim || voices) && !poseRow->On ? " (off)" : OwnClock(*poseRow) ?
          (" (" + ClockWord(poseRow->Clock) + ")").c_str() : "");
      else
        _snprintf_s(label, sizeof(label), _TRUNCATE, "Replay");
      // (its colour, as its bar's, then its name; an Animation row's as the arrow that opens its lanes)
      float side = font * 0.22f, ax = c0.x + font * 0.4f;
      if (anim)
      {
        ImU32 arrow = hs.Arrow && hs.Held == poseRow->HeldId ? text : extraColour(index);
        if (LanesOpen(poseRow->HeldId))
          draw->AddTriangleFilled(ImVec2(ax - side * 1.3f, cy - side * 0.7f), ImVec2(ax + side * 1.3f, cy - side * 0.7f),
            ImVec2(ax, cy + side * 1.1f), arrow);
        else
          draw->AddTriangleFilled(ImVec2(ax - side * 0.7f, cy - side * 1.3f), ImVec2(ax + side * 1.1f, cy),
            ImVec2(ax - side * 0.7f, cy + side * 1.3f), arrow);
      }
      else
        draw->AddRectFilled(ImVec2(ax - side, cy - side), ImVec2(ax + side, cy + side), extraColour(index));
      // (an Animation row's or a Voices row's "+" at the names' right, its name before it)
      bool plus = anim || voices;
      float nameRight = k0 - font * 0.3f - (plus ? plusWidth : 0.f);
      draw->PushClipRect(ImVec2(c0.x, y0), ImVec2(nameRight, (std::min)(y1, c1.y)), true);
      draw->AddText(ImVec2(c0.x + font * 0.9f, ty), dim, label);
      draw->PopClipRect();
      if (plus)
      {
        bool over = voices ? vh.Plus && vh.Held == poseRow->HeldId : hs.Plus && hs.Held == poseRow->HeldId;
        if (over)
          draw->AddRectFilled(ImVec2(nameRight, y0 + 2.f), ImVec2(k0 - font * 0.3f - 1.f, y1 - 2.f),
            ImGui::GetColorU32(ImGuiCol_ButtonHovered), 2.f);
        draw->AddText(ImVec2(nameRight + font * 0.3f, ty), over ? text : voices ? voiceColour : animColour, "+");
      }
    }
    // (Tab in a box: the next one typed in, its value as it is now)
    if (ValueBox const* box = g_TypeNextRow >= 0 ? BoxOf(g_TypeNextLight, g_TypeNextRow) : nullptr)
    {
      ValueEdit next;
      if (HoldValue(*box, v, now, next))
        TypeValue(next, next.Last);
    }
    g_TypeNextRow = -1;
    draw->AddLine(ImVec2(k0 - font * 0.3f, rowsTop), ImVec2(k0 - font * 0.3f, extraBottom()), line);

    draw->PushClipRect(ImVec2(k0 - reach, rowsTop), ImVec2(c1.x, c1.y), true);
    if (count > 0 && g_RowScroll < cameraRows)
    {
      // The track's span, faint, under its keys (their row scrolled off: only their dots)
      float ky = rowY(0) + rowHeight * 0.5f;
      const bool keysRow = g_RowScroll == 0;
      const size_t firstLane = (size_t)(std::max)(1, g_RowScroll);
      if (keysRow)
        draw->AddRectFilled(ImVec2(xOf(0.0), ky - font * 0.18f), ImVec2(xOf(v.Keys.back().Time), ky + font * 0.18f),
          IM_COL32(255, 205, 60, 45));
      float r = font * 0.32f;
      float lastX = -1e9f;
      bool lastPickedDrawn = false;
      // (under it, each value's keys as dots on a line)
      auto dotColour = [&](int row) { return row >= Row_X ? axisColours[(row - Row_X) % 3] : keyColour; };
      float lineLeft = (std::max)(k0 - reach, xOf(v.Keys.front().Time)), lineRight = (std::min)(k1 + reach,
        xOf(v.Keys.back().Time));
      for (size_t row = firstLane; row < rows.size() && lineRight > lineLeft; ++row)
      {
        float vy = rowY((int)row) + rowHeight * 0.5f;
        draw->AddLine(ImVec2(lineLeft, vy), ImVec2(lineRight, vy), (dotColour(rows[row]) & 0x00FFFFFFu) | (90u << 24));
      }
      // (very many in view: small squares, a quarter of a dot's vertices)
      float marks = (float)std::count_if(v.Keys.begin(), v.Keys.end(), [&](TrackPlayer::TimelineKey const& k)
        { float x = xOf(k.Time); return x >= k0 - reach && x <= k1 + reach; });
      marks = (std::min)(marks, (k1 - k0 + reach * 2.f) / (font * 0.33f));
      bool dots = marks * (float)(rows.size() - 1) <= 500.f;
      for (int i = 0; i < count; ++i)
      {
        if (draw->VtxBuffer.Size > 60000)
          break;   // (the draw list's limit: a track this long is shown in part)
        TrackPlayer::TimelineKey const& k = v.Keys[(size_t)i];
        float x = xOf(k.Time);
        if (x < k0 - reach || x > k1 + reach)
          continue;
        bool picked = IsPicked(i);
        // (keys nearer than a third of a letter to the one drawn last: one mark for them; a picked one marks its
        // place when the last mark there wasn't picked)
        if (x - lastX < font * 0.33f && !(picked && !lastPickedDrawn))
          continue;
        lastX = x;
        lastPickedDrawn = picked;
        if (keysRow)
        {
          ImVec2 p[4] = { ImVec2(x, ky - r), ImVec2(x + r, ky), ImVec2(x, ky + r), ImVec2(x - r, ky) };
          draw->AddConvexPolyFilled(p, 4, k.Orbit ? orbitColour : keyColour);
          draw->AddPolyline(p, 4, picked ? playhead : shadow, true, picked ? 2.f : 1.f);
        }
        for (size_t row = firstLane; row < rows.size(); ++row)
        {
          float vy = rowY((int)row) + rowHeight * 0.5f;
          if (vy >= c1.y)
            break;
          // (none where the keyframe keeps no such value)
          if ((rows[row] == Row_Time && k.TimeOfDay < 0.f) || (rows[row] == Row_Speed && k.GameSpeed < 0.f) ||
            (rows[row] == Row_Shake && k.Shake < 0.f))
            continue;
          ImU32 c = picked ? text : dotColour(rows[row]);
          float half = font * (picked ? 0.25f : 0.2f);
          if (dots)
            draw->AddCircleFilled(ImVec2(x, vy), half, c, 8);
          else
            draw->AddRectFilled(ImVec2(x - half * 0.7f, vy - half * 0.7f), ImVec2(x + half * 0.7f, vy + half * 0.7f), c);
        }
      }
    }
    // The other rows: a bar for each run of it in the view (the run it starts with brighter; when it loops, its
    // repeats; more than 200 there: one stretch), a pose's keyframes as small diamonds (thinned as the camera's, each
    // run's), the replay's place while it plays; read-only
    {
      auto faint = [](ImU32 c, int alpha) { return (c & 0x00FFFFFFu) | ((ImU32)alpha << 24); };
      bool full = false;
      for (int index = firstExtra; index < extraCount && !full; ++index)
      {
        if (draw->VtxBuffer.Size > 60000)
          break;
        float y0 = extraY(index), y1 = y0 + rowHeight;
        if (y0 >= c1.y)
          break;
        float cy = (y0 + y1) * 0.5f;
        if (cutsAt(index))
        {
          // A box per cut with its camera's name, grips at its start and the cuts' end; boxes within 2 px thinned
          TrackPlayer::CutsState const& cs = g_Hold == Hold_Cut && g_CutDrag.Moved ? g_CutDrag.Now : v.Cuts;
          std::vector<track_files::Cut> const& cuts = cs.Cuts;
          int seen = cs.On ? CutSeenAt(cs, now) : -1;
          float top = y0 + 2.f, bottom = y1 - 2.f;
          double viewEnd = g_ViewStart + g_ViewSpan;
          auto clampX = [&](float x) { return (std::max)(k0 - reach, (std::min)(k1 + reach, x)); };
          int held = g_Hold == Hold_Cut ? g_CutDrag.Index : -1;
          auto lit = [&](int k, int zone)
          {
            return held == k || (g_Hold == Hold_None && ch.Zone == zone && ch.Index == k);
          };
          float lastX = -1e9f;
          for (size_t k = 0; k < cuts.size(); ++k)
          {
            if (draw->VtxBuffer.Size > 56000)
            {
              full = true;
              break;
            }
            double s = cuts[k].Start, e = CutEnd(cs, k);
            if (e < g_ViewStart || s > viewEnd)
              continue;
            float x0 = clampX(xOf(s)), x1 = clampX(xOf(e));
            bool bright = (int)k == seen;
            if (x0 - lastX < 2.f && !bright)
              continue;
            lastX = x0;
            if (x1 < x0 + 1.f)
              x1 = x0 + 1.f;
            bool over = g_Hold == Hold_None && ch.Index == (int)k && ch.Zone != Cut_None;
            draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), faint(cutColour, !cs.On ? 30 : bright ? 120 :
              over ? 80 : 55), 2.f);
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), faint(cutColour, !cs.On ? 90 : bright ? 255 : 170), 2.f,
              ImDrawCornerFlags_All, bright ? 2.f : 1.f);
            bool gripped = x1 - x0 >= font * 1.5f;
            if (gripped)
            {
              float gy0 = cy - font * 0.28f, gy1 = cy + font * 0.28f;
              for (int side = 0; side < 2; ++side)
              {
                bool atEnd = side == 1;
                if (atEnd && k + 1 != cuts.size())
                  continue;   // (a cut's end is the next one's start: its grip is that one's)
                if (!(atEnd ? xOf(e) <= k1 + reach : xOf(s) >= k0 - reach))
                  continue;
                bool on = atEnd ? lit((int)cuts.size(), Cut_End) : lit((int)k, Cut_Start);
                ImU32 grip = faint(text, !cs.On ? 60 : on ? 255 : 130);
                float edge = font * 0.35f;   // (inside the hit test's reach)
                float in[2] = { (std::max)(edge * 0.35f, 1.5f), (std::min)(edge * 0.8f, edge - 1.25f) };
                for (int g = 0; g < 2; ++g)
                {
                  float gx = atEnd ? x1 - in[g] : x0 + in[g];
                  draw->AddLine(ImVec2(gx, gy0), ImVec2(gx, gy1), grip, on ? 1.5f : 1.f);
                }
              }
            }
            if (x1 - x0 > font * 1.5f)
            {
              int track = cuts[k].Track;
              char const* name = track >= 0 && track < (int)v.Cameras.size() ? v.Cameras[(size_t)track].Name.c_str() :
                "?";
              float nameX = (std::max)(x0, k0) + font * 0.3f + (gripped ? font * 0.3f : 0.f);
              float gripRoom = gripped ? (std::max)(7.f, font * 0.28f + 2.f) : 0.f;
              draw->PushClipRect(ImVec2(x0 + 2.f, top), ImVec2((std::max)(x0 + 2.f, x1 - 2.f - gripRoom), bottom), true);
              draw->AddText(ImVec2(nameX, cy - font * 0.5f), cs.On ? (bright ? text : dim) : dim, name);
              draw->PopClipRect();
            }
          }
          if (cuts.empty() && draw->VtxBuffer.Size < 56000)
            draw->AddText(ImVec2(k0 + font * 0.3f, cy - font * 0.5f), dim, "+ (by its name): the first cut, from 0 s");
          continue;
        }
        if (looksAt(index))
        {
          // A box per section with its eases, grips and handles: a layer's own, or (folded) every one on the row, the
          // top layer last (one adding nothing drawn: skipped)
          bool dragged = g_Hold == Hold_Look && g_LookDrag.Moved;
          int held = g_Hold == Hold_Look ? g_LookDrag.Index : -1;
          int layer = lookLayerAt(index);
          TrackPlayer::LooksState const& ls = dragged ? g_LookDrag.Now : v.Looks;
          if (layer < 0 && g_LookLayersOpen)
          {
            if (ls.Sections.empty() && draw->VtxBuffer.Size < 56000)
              draw->AddText(ImVec2(k0 + font * 0.3f, cy - font * 0.5f), dim, "+ (by its name): a look section at the "
                "playhead");
            continue;
          }
          float top = y0 + 2.f, bottom = y1 - 2.f;
          double viewEnd = g_ViewStart + g_ViewSpan;
          auto clampX = [&](float x) { return (std::max)(k0 - reach, (std::min)(k1 + reach, x)); };
          auto lit = [&](int k, int zone)
          {
            return (held == k && g_LookDrag.Zone == zone) || (g_Hold == Hold_None && lh.Index == k && lh.Zone == zone);
          };
          // (folded: a box within 2 px at both ends of the one drawn above it adds nothing: left out)
          static std::vector<char> skip;
          skip.assign(ls.Sections.size(), 0);
          if (layer < 0)
          {
            float aboveX0 = -1e9f, aboveX1 = -1e9f;
            for (size_t k = ls.Sections.size(); k-- > 0;)
            {
              looks::Section const& s = ls.Sections[k];
              double end = (double)looks::End(s);
              if (end < g_ViewStart || (double)s.Start > viewEnd)
                continue;
              float x0 = clampX(xOf(s.Start)), x1 = clampX(xOf(end));
              bool bright = ls.On && now >= (double)s.Start && now < end;
              if (fabsf(x0 - aboveX0) < 2.f && fabsf(x1 - aboveX1) < 2.f && !bright && (int)k != held)
                skip[k] = 1;
              else
              {
                aboveX0 = x0;
                aboveX1 = x1;
              }
            }
          }
          for (size_t k = 0; k < ls.Sections.size(); ++k)
          {
            if (draw->VtxBuffer.Size > 56000)
            {
              full = true;
              break;
            }
            if ((layer >= 0 && (int)k != layer) || skip[k])
              continue;
            looks::Section const& s = ls.Sections[k];
            double end = (double)looks::End(s);
            if (end < g_ViewStart || (double)s.Start > viewEnd)
              continue;
            float x0 = clampX(xOf(s.Start)), x1 = clampX(xOf(end));
            bool bright = ls.On && now >= (double)s.Start && now < end;
            if (x1 < x0 + 1.f)
              x1 = x0 + 1.f;
            bool over = (int)k == held || (g_Hold == Hold_None && lh.Index == (int)k);
            int fill = !ls.On ? 25 : 30 + (int)(70.f * s.Weight) + (over ? 25 : 0);
            draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), faint(lookColour, fill), 2.f);
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), faint(lookColour, !ls.On ? 90 : bright ? 255 : 170), 2.f,
              ImDrawCornerFlags_All, bright ? 2.f : 1.f);
            for (int side = 0; side < 2; ++side)
            {
              double ease = side == 0 ? s.EaseIn : s.EaseOut;
              if (!(ease > 0.0))
                continue;
              ImVec2 points[9];
              for (int j = 0; j <= 8; ++j)
              {
                double f = (double)j / 8.0;
                double at = side == 0 ? (double)s.Start + ease * f : end - ease * f;
                double w = f * f * (3.0 - 2.0 * f);
                points[j] = ImVec2(clampX(xOf(at)), bottom - (bottom - top) * (float)w);
              }
              draw->AddPolyline(points, 9, faint(text, ls.On ? 170 : 70), false, 1.f);
            }
            bool gripped = x1 - x0 >= font * 1.5f;
            bool startShown = xOf(s.Start) >= k0 - reach, endShown = xOf(end) <= k1 + reach;
            if (gripped)
            {
              // (below the ease handles' band and inside the trim reach: a drag on a grip always trims)
              float edge = font * 0.35f;
              float gy0 = (std::max)(cy - font * 0.28f, top + (bottom - top) * 0.4f + 1.f), gy1 = cy + font * 0.28f;
              for (int side = 0; side < 2; ++side)
              {
                if (!(side == 0 ? startShown : endShown))
                  continue;
                bool on = lit((int)k, side == 0 ? Look_Start : Look_End);
                ImU32 grip = faint(text, !ls.On ? 60 : on ? 255 : 130);
                float in[2] = { (std::max)(edge * 0.35f, 1.5f), (std::min)(edge * 0.8f, edge - 1.25f) };
                for (int g = 0; g < 2; ++g)
                {
                  float gx = side == 0 ? x0 + in[g] : x1 - in[g];
                  draw->AddLine(ImVec2(gx, gy0), ImVec2(gx, gy1), grip, on ? 1.5f : 1.f);
                }
              }
              float r = font * 0.22f;
              for (int side = 0; side < 2; ++side)
              {
                double ease = side == 0 ? s.EaseIn : s.EaseOut;
                float hx = side == 0 ? xOf((double)s.Start + ease) : xOf(end - ease);
                if (hx < k0 - reach || hx > k1 + reach)
                  continue;
                bool on = lit((int)k, side == 0 ? Look_EaseIn : Look_EaseOut);
                ImU32 handle = faint(text, !ls.On ? 60 : on ? 255 : 150);
                if (ease > 0.0)
                  draw->AddTriangleFilled(ImVec2(hx - r, top), ImVec2(hx + r, top), ImVec2(hx, top + r * 1.2f), handle);
                else if (side == 0)
                  draw->AddTriangleFilled(ImVec2(hx, top), ImVec2(hx + r * 1.4f, top), ImVec2(hx, top + r * 1.4f),
                    handle);
                else
                  draw->AddTriangleFilled(ImVec2(hx - r * 1.4f, top), ImVec2(hx, top), ImVec2(hx, top + r * 1.4f),
                    handle);
              }
            }
            float nameX = (std::max)(x0, k0) + font * 0.3f + (gripped && startShown && x0 >= k0 ? font * 0.3f : 0.f);
            float nameEnd = x1 - 2.f - (gripped && endShown ? (std::max)(7.f, font * 0.28f + 2.f) : 0.f);
            if (nameEnd > nameX)
            {
              std::string name = LookName(s);
              draw->PushClipRect(ImVec2(x0 + 2.f, top), ImVec2(nameEnd, bottom), true);
              draw->AddText(ImVec2(nameX, cy - font * 0.5f), ls.On && bright ? text : dim, name.c_str());
              draw->PopClipRect();
            }
          }
          if (ls.Sections.empty() && draw->VtxBuffer.Size < 56000)
            draw->AddText(ImVec2(k0 + font * 0.3f, cy - font * 0.5f), dim, "+ (by its name): a look section at the "
              "playhead");
          continue;
        }
        if (lightAt(index) >= 0)
        {
          // A light's row: its keys as diamonds (filled: eased); a lane: its value every 5 px, its keys as ticks
          int li = lightAt(index), lane = lightLaneAt(index);
          bool dragged = g_Hold == Hold_Light && g_LightDrag.Moved && g_LightDrag.Light == li;
          TrackPlayer::LightsState const& lsNow = dragged ? g_LightDrag.Now : g_Hold == Hold_Value &&
            g_Value.Light != 0 ? g_Value.Now : v.Lights;
          if (li >= (int)lsNow.Lights.size())
            continue;
          tl_lights::Light const& l = lsNow.Lights[(size_t)li];
          std::vector<tl_lights::Key> const& keys = l.Keys;
          int heldKey = g_Hold == Hold_Light && g_LightDrag.Light == li ? (dragged ? g_LightDrag.NowKey :
            g_LightDrag.Key) : -1;
          float top = y0 + 3.f, bottom = y1 - 3.f;
          int on = l.On ? 255 : 110;
          float keyGap = font * 0.33f;
          auto firstShown = [&]()
          {
            float from = (float)timeOf(k0 - reach);
            return (size_t)(std::lower_bound(keys.begin(), keys.end(), from, [](tl_lights::Key const& k, float t)
              { return k.Time < t; }) - keys.begin());
          };
          if (lane == LLane_Row)
          {
            if (!keys.empty())
            {
              float sx0 = (std::max)(k0 - reach, xOf(keys.front().Time)), sx1 = (std::min)(k1 + reach,
                xOf(keys.back().Time));
              if (sx1 > sx0)
                draw->AddRectFilled(ImVec2(sx0, cy - font * 0.15f), ImVec2(sx1, cy + font * 0.15f),
                  faint(lightColour, l.On ? 45 : 20));
            }
            float rk = font * 0.27f, lastX = -1e9f;
            for (size_t k = firstShown(); k < keys.size(); ++k)
            {
              if (draw->VtxBuffer.Size > 60000)
              {
                full = true;
                break;
              }
              float x = xOf(keys[k].Time);
              if (x > k1 + reach)
                break;
              bool over = (int)k == heldKey || (g_Hold == Hold_None && lih.Light == li && lih.Key == (int)k);
              if (x - lastX < keyGap && !over)
                continue;
              lastX = x;
              ImVec2 q[4] = { ImVec2(x, cy - rk), ImVec2(x + rk, cy), ImVec2(x, cy + rk), ImVec2(x - rk, cy) };
              ImU32 c = over ? text : faint(keys[k].S.On ? lightColour : dim, (std::min)(on, keys[k].S.On ? 230 : 160));
              if (keys[k].Ease)
              {
                draw->AddConvexPolyFilled(q, 4, c);
                draw->AddPolyline(q, 4, shadow, true, 1.f);
              }
              else
                draw->AddPolyline(q, 4, c, true, 1.5f);
            }
            if (keys.size() == 1 && draw->VtxBuffer.Size < 56000)
              draw->AddText(ImVec2((std::max)(k0, xOf(keys[0].Time)) + font * 0.6f, cy - font * 0.5f), dim,
                "+ (by its name): a key at the playhead");
            continue;
          }
          // (a lane: its samples)
          int samples = (std::max)(2, (std::min)(1000, (int)(keysWidth / 5.f) + 1));
          auto sampleX = [&](int j) { return k0 + keysWidth * (float)j / (float)(samples - 1); };
          void (*kelvin)(int, float[3]) = lane == LLane_Color ? &LightManager::ColorOfTemperature : nullptr;
          std::vector<tl_lights::State> states((size_t)samples);
          for (int j = 0; j < samples; ++j)
            states[(size_t)j] = tl_lights::StateAt(l, timeOf(sampleX(j)), kelvin);
          if (draw->VtxBuffer.Size > 52000)
          {
            full = true;
            break;
          }
          if (lane == LLane_Color || lane == LLane_FogColor || lane == LLane_SunColor || lane == LLane_VolAlbedo ||
            lane == LLane_VolEmissive)
          {
            // (each run of one colour a box, its brightest part as 1)
            auto colourOf = [&](tl_lights::State const& s)
            {
              float c[3] = { 0.f, 0.f, 0.f };
              LaneColour(s, lane, c);
              float most = (std::max)(c[0], (std::max)(c[1], c[2]));
              float scale = most > 0.f ? 255.f / most : 0.f;
              return IM_COL32((int)(c[0] * scale), (int)(c[1] * scale), (int)(c[2] * scale), on);
            };
            int runStart = 0;
            ImU32 runColour = colourOf(states[0]);
            for (int j = 1; j < samples; ++j)
            {
              ImU32 c = colourOf(states[(size_t)j]);
              if (c == runColour && j + 1 < samples)
                continue;
              draw->AddRectFilled(ImVec2(sampleX(runStart), top), ImVec2(sampleX(j), bottom), runColour);
              runStart = j;
              runColour = c;
            }
          }
          else if (lane == LLane_Switches)
          {
            // (on, shadows and shape: a bar each where it's set, top to bottom; the fog's on and volumetric)
            bool fog = l.Type == tl_lights::Fog;
            int bars = fog ? 2 : 3;
            float third = (bottom - top) / (float)bars;
            for (int b = 0; b < bars; ++b)
            {
              auto set = [&](tl_lights::State const& s)
                { return b == 0 ? s.On : fog ? s.Volumetric : b == 1 ? s.Shadows : s.Shape; };
              float by0 = top + third * (float)b + 1.f, by1 = top + third * (float)(b + 1) - 1.f;
              int runStart = -1;
              for (int j = 0; j < samples; ++j)
              {
                bool isSet = set(states[(size_t)j]) && j + 1 < samples;
                if (isSet && runStart < 0)
                  runStart = j;
                else if (!isSet && runStart >= 0)
                {
                  draw->AddRectFilled(ImVec2(sampleX(runStart), by0), ImVec2(sampleX(j), by1),
                    faint(b == 0 ? lightColour : b == 1 ? dim : animColour, on == 255 ? 200 : 90));
                  runStart = -1;
                }
              }
            }
          }
          else
          {
            // (a curve from its least to its most over the keys; one value throughout: a line midway)
            ImU32 curve = faint(lane >= LLane_X && lane <= LLane_Z ? axisColours[lane - LLane_X] : lightColour, on);
            float value = 0.f, lo = FLT_MAX, hi = -FLT_MAX;
            for (tl_lights::Key const& key : keys)
            {
              LightLaneNumber(key.S, lane, value);
              lo = (std::min)(lo, value);
              hi = (std::max)(hi, value);
            }
            auto yOf = [&](float at)
            {
              float f = hi - lo > 1e-6f ? (at - lo) / (hi - lo) : 0.5f;
              f = (std::max)(0.f, (std::min)(1.f, f));
              return bottom - (bottom - top) * f;
            };
            std::vector<ImVec2> points((size_t)samples);
            for (int j = 0; j < samples; ++j)
            {
              LightLaneNumber(states[(size_t)j], lane, value);
              points[(size_t)j] = ImVec2(sampleX(j), yOf(value));
            }
            draw->AddPolyline(points.data(), samples, curve, false, 1.f);
            // (its keys' values as dots)
            float lastX = -1e9f, r = font * 0.12f;
            for (size_t k = firstShown(); k < keys.size(); ++k)
            {
              if (draw->VtxBuffer.Size > 60000)
              {
                full = true;
                break;
              }
              float x = xOf(keys[k].Time);
              if (x > k1 + reach)
                break;
              if (x - lastX < keyGap && (int)k != heldKey)
                continue;
              lastX = x;
              LightLaneNumber(keys[k].S, lane, value);
              float y = yOf(value);
              draw->AddRectFilled(ImVec2(x - r, y - r), ImVec2(x + r, y + r), (int)k == heldKey ? text : curve);
            }
            continue;
          }
          // (the keys as ticks)
          float lastX = -1e9f;
          for (size_t k = firstShown(); k < keys.size(); ++k)
          {
            if (draw->VtxBuffer.Size > 60000)
            {
              full = true;
              break;
            }
            float x = xOf(keys[k].Time);
            if (x > k1 + reach)
              break;
            if (x - lastX < keyGap && (int)k != heldKey)
              continue;
            lastX = x;
            draw->AddLine(ImVec2(x, top - 1.f), ImVec2(x, bottom + 1.f), (int)k == heldKey ? text : shadow, 1.f);
          }
          continue;
        }
        if (cameraAt(index) >= 0)
        {
          // Another camera: its span faint and its keyframes as small diamonds (thinned as a pose's)
          std::vector<float> const& keys = v.Cameras[(size_t)cameraAt(index)].Times;
          if (!keys.empty())
          {
            float sx0 = (std::max)(k0 - reach, xOf(0.0)), sx1 = (std::min)(k1 + reach, xOf(keys.back()));
            if (sx1 > sx0)
              draw->AddRectFilled(ImVec2(sx0, cy - font * 0.15f), ImVec2(sx1, cy + font * 0.15f),
                faint(keyColour, 30));
            float rk = font * 0.24f, keyGap = font * 0.33f, lastX = -1e9f;
            size_t i = (size_t)(std::lower_bound(keys.begin(), keys.end(), (float)timeOf(k0 - reach)) - keys.begin());
            while (i < keys.size())
            {
              if (draw->VtxBuffer.Size > 60000)
              {
                full = true;
                break;
              }
              float x = xOf(keys[i]);
              if (x > k1 + reach)
                break;
              if (x - lastX < keyGap)
              {
                size_t next = (size_t)(std::lower_bound(keys.begin() + (std::ptrdiff_t)i, keys.end(),
                  (float)timeOf(lastX + keyGap)) - keys.begin());
                i = (std::max)(i + 1, next);
                continue;
              }
              lastX = x;
              ImVec2 q[4] = { ImVec2(x, cy - rk), ImVec2(x + rk, cy), ImVec2(x, cy + rk), ImVec2(x - rk, cy) };
              draw->AddConvexPolyFilled(q, 4, faint(keyColour, 150));
              draw->AddPolyline(q, 4, shadow, true, 1.f);
              ++i;
            }
          }
          continue;
        }
        pose_editor::TimelineRow const* poseRow = poseAt(index);
        bool pose = poseRow != nullptr;
        int lane = laneAt(index);
        if (pose && lane != Lane_Row)
        {
          // A lane: each section's value in a box as long as the section (the weight also as its fill's height)
          pose_editor::TimelineRow const& row = *poseRow;
          std::vector<anim_sections::Section> specs;
          for (pose_editor::AnimSpec const& spec : row.Sections)
            specs.push_back(spec.S);
          std::vector<anim_sections::Ease> eases;
          anim_sections::Eases(specs, eases);
          float top = y0 + 3.f, bottom = y1 - 3.f;
          double viewEnd = g_ViewStart + g_ViewSpan;
          for (size_t k = 0; k < specs.size(); ++k)
          {
            if (draw->VtxBuffer.Size > 56000)
            {
              full = true;
              break;
            }
            pose_editor::AnimSpec const& spec = row.Sections[k];
            anim_sections::Section const& s = specs[k];
            double end = anim_sections::End(s);
            if (end < g_ViewStart || s.Start > viewEnd)
              continue;
            float x0 = (std::max)(k0 - reach, (std::min)(k1 + reach, xOf(s.Start)));
            float x1 = (std::max)(k0 - reach, (std::min)(k1 + reach, xOf(end)));
            if (x1 < x0 + 1.f)
              x1 = x0 + 1.f;
            bool over = hs.Lane == lane && hs.Held == row.HeldId && hs.Id == spec.Id;
            bool picked = SecPicked(row.HeldId, spec.Id);
            int laneAlpha = !row.On ? 25 : over ? 90 : 55;
            if (lane == Lane_Weight)
            {
              float wy = bottom - (bottom - top) * (float)Clamp(s.Weight, 0.0, 1.0);
              draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), faint(animColour, laneAlpha / 2), 2.f);
              if (wy < bottom)
                draw->AddRectFilled(ImVec2(x0, wy), ImVec2(x1, bottom), faint(animColour, laneAlpha + 30), 2.f);
            }
            else
              draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), faint(animColour, laneAlpha), 2.f);
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), picked ? playhead : faint(animColour, row.On ? 150 : 70),
              2.f, ImDrawCornerFlags_All, picked ? 2.f : 1.f);
            char value[96];
            if (lane == Lane_Travel)
              _snprintf_s(value, sizeof(value), _TRUNCATE, "%s", spec.Hips == 1 ? "Follows its travel" :
                "Stays in place");
            else if (lane == Lane_Weight)
              _snprintf_s(value, sizeof(value), _TRUNCATE, "%.2f", s.Weight);
            else if (lane == Lane_Rate)
              _snprintf_s(value, sizeof(value), _TRUNCATE, "x%.2f%s", s.Rate, s.Reverse ? " reversed" : "");
            else
              _snprintf_s(value, sizeof(value), _TRUNCATE, "in %.2f s%s, out %.2f s%s", eases[k].In,
                s.AutoEaseIn ? " (Auto)" : "", eases[k].Out, s.AutoEaseOut ? " (Auto)" : "");
            draw->PushClipRect(ImVec2(x0 + 2.f, top), ImVec2(x1 - 2.f, bottom), true);
            draw->AddText(ImVec2((std::max)(x0, k0) + font * 0.3f, cy - font * 0.5f), row.On ? (over ? text : dim) :
              dim, value);
            draw->PopClipRect();
          }
          continue;
        }
        if (pose && poseRow->What == pose_editor::TimelineRow::Animation)
        {
          // (2c.1) its sections: a box each (its name inside, with its rate and reversed), notches where it loops, its
          // eases as curves from its edge's foot to full, the picked ones outlined white, one not played red (its clip
          // doesn't fit, or isn't read); faint while the row is off. Empty: what its "+" does, or the clip being read.
          // Grips inside both ends and a handle on each top corner where its ease ends, brighter under the mouse
          pose_editor::TimelineRow const& row = *poseRow;
          std::vector<anim_sections::Section> specs;
          for (pose_editor::AnimSpec const& spec : row.Sections)
            specs.push_back(spec.S);
          std::vector<anim_sections::Ease> eases;
          anim_sections::Eases(specs, eases);
          float top = y0 + 2.f, bottom = y1 - 2.f;
          double viewEnd = g_ViewStart + g_ViewSpan;
          std::vector<double> loops;
          auto clampX = [&](float x) { return (std::max)(k0 - reach, (std::min)(k1 + reach, x)); };
          // (the draw list's limit: a section starts only under 56,000 vertices and its notches stop at 57,500, so one
          // section (at most about 1,500 more: its box, eases and name) leaves the notes and the playhead their room;
          // the review of 2c.1)
          for (size_t k = 0; k < specs.size() && !full; ++k)
          {
            if (draw->VtxBuffer.Size > 56000)
            {
              full = true;
              break;
            }
            pose_editor::AnimSpec const& spec = row.Sections[k];
            anim_sections::Section const& s = specs[k];
            double end = anim_sections::End(s);
            if (end < g_ViewStart || s.Start > viewEnd)
              continue;
            float x0 = clampX(xOf(s.Start)), x1 = clampX(xOf(end));
            if (x1 < x0 + 1.f)
              x1 = x0 + 1.f;
            bool picked = SecPicked(row.HeldId, spec.Id);
            draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom),
              faint(animColour, !row.On ? 30 : (spec.Usable ? 95 : 45)), 2.f);
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), picked ? playhead : (spec.Usable ? faint(animColour,
              !row.On ? 90 : 210) : red), 2.f, ImDrawCornerFlags_All, picked ? 2.f : 1.f);
            anim_sections::LoopsIn(s, timeOf(k0 - reach), timeOf(k1 + reach), loops, 400);
            float lastNotch = -1e9f;
            for (double at : loops)
            {
              float x = xOf(at);
              if (x - lastNotch < 2.f)
                continue;   // (closer than 2 px: one notch for them)
              if (draw->VtxBuffer.Size > 57500)
                break;
              lastNotch = x;
              draw->AddLine(ImVec2(x, bottom - font * 0.35f), ImVec2(x, bottom), faint(text, 160));
            }
            // (its eases: from 0 at its edge's foot to its weight at the top)
            for (int side = 0; side < 2; ++side)
            {
              double ease = side == 0 ? eases[k].In : eases[k].Out;
              if (!(ease > 0.0))
                continue;
              ImVec2 points[9];
              for (int j = 0; j <= 8; ++j)
              {
                double f = (double)j / 8.0;
                double at = side == 0 ? s.Start + ease * f : end - ease * f;
                double w = anim_sections::ShapeAt(side == 0 ? eases[k].InShape : eases[k].OutShape, f);
                points[j] = ImVec2(clampX(xOf(at)), bottom - (bottom - top) * (float)w);
              }
              draw->AddPolyline(points, 9, faint(text, row.On ? 170 : 70), false, 1.f);
            }
            char name[160];
            _snprintf_s(name, sizeof(name), _TRUNCATE, "%s%s%s", spec.Name.c_str(), s.Reverse ? " (reversed)" : "",
              spec.Reading ? " (reading)" : !spec.HasClip ? " (no clip)" : spec.Usable ? "" : " (doesn't fit)");
            if (s.Rate != 1.0)
            {
              char rate[24];
              _snprintf_s(rate, sizeof(rate), _TRUNCATE, " x%.2f", s.Rate);
              strncat_s(name, sizeof(name), rate, _TRUNCATE);
            }
            // Grips inside each end in view (a drag trims), a handle where each ease ends (a drag eases)
            bool gripped = x1 - x0 >= font * 1.5f;
            bool startShown = xOf(s.Start) >= k0 - reach, endShown = xOf(end) <= k1 + reach;
            bool overThis = hs.Held == row.HeldId && hs.Id == spec.Id && hs.Lane == Lane_Row;
            if (gripped)
            {
              // (below the ease handles' band and inside the trim reach: a drag on a grip always trims)
              float edge = font * 0.35f;
              float gy0 = (std::max)(cy - font * 0.28f, top + (bottom - top) * 0.4f + 1.f), gy1 = cy + font * 0.28f;
              for (int side = 0; side < 2; ++side)
              {
                if (!(side == 0 ? startShown : endShown))
                  continue;
                bool lit = overThis && hs.Zone == (side == 0 ? Zone_Start : Zone_End);
                ImU32 grip = faint(text, !row.On ? 60 : lit ? 255 : 130);
                float in[2] = { (std::max)(edge * 0.35f, 1.5f), (std::min)(edge * 0.8f, edge - 1.25f) };
                for (int g = 0; g < 2; ++g)
                {
                  float gx = side == 0 ? x0 + in[g] : x1 - in[g];
                  draw->AddLine(ImVec2(gx, gy0), ImVec2(gx, gy1), grip, lit ? 1.5f : 1.f);
                }
              }
              float r = font * 0.22f;
              for (int side = 0; side < 2; ++side)
              {
                double ease = side == 0 ? eases[k].In : eases[k].Out;
                float hx = side == 0 ? xOf(s.Start + ease) : xOf(end - ease);
                if (hx < k0 - reach || hx > k1 + reach)
                  continue;
                bool lit = overThis && hs.Zone == (side == 0 ? Zone_EaseIn : Zone_EaseOut);
                ImU32 handle = faint(text, !row.On ? 60 : lit ? 255 : 150);
                if (ease > 0.0)
                  draw->AddTriangleFilled(ImVec2(hx - r, top), ImVec2(hx + r, top), ImVec2(hx, top + r * 1.2f), handle);
                else if (side == 0)
                  draw->AddTriangleFilled(ImVec2(hx, top), ImVec2(hx + r * 1.4f, top), ImVec2(hx, top + r * 1.4f),
                    handle);
                else
                  draw->AddTriangleFilled(ImVec2(hx - r * 1.4f, top), ImVec2(hx, top), ImVec2(hx, top + r * 1.4f),
                    handle);
              }
            }
            float nameX = (std::max)(x0, k0) + font * 0.3f + (gripped && startShown && x0 >= k0 ? font * 0.3f : 0.f);
            float nameEnd = x1 - 2.f - (gripped && endShown ? (std::max)(7.f, font * 0.28f + 2.f) : 0.f);
            draw->PushClipRect(ImVec2(x0 + 2.f, top), ImVec2((std::max)(x0 + 2.f, nameEnd), bottom), true);
            draw->AddText(ImVec2(nameX, cy - font * 0.5f), row.On ? text : dim, name);
            draw->PopClipRect();
          }
          if (specs.empty() && draw->VtxBuffer.Size < 56000)   // (2c.1.1: as a section's start)
          {
            std::string hint = !row.Reading.empty() ? "Reading " + row.Reading + "..." :
              std::string("+ (by its name): an animation at the playhead");
            draw->AddText(ImVec2(k0 + font * 0.3f, cy - font * 0.5f), dim, hint.c_str());
          }
          continue;
        }
        if (pose && poseRow->What == pose_editor::TimelineRow::VoiceSections)
        {
          // its sections: a box each from its start for its length (one not read yet: VoiceUnreadLength), its
          // file's name and feeling inside, the one playing brighter, the picked ones outlined white, one that couldn't
          // be read red; faint while the row is off. Grips inside both ends of a read one (a drag trims)
          pose_editor::TimelineRow const& row = *poseRow;
          if (g_VoiceKinds.Feelings.empty())
            pose_editor::VoiceKindsOf(g_VoiceKinds);
          float top = y0 + 2.f, bottom = y1 - 2.f;
          double viewEnd = g_ViewStart + g_ViewSpan;
          auto clampX = [&](float x) { return (std::max)(k0 - reach, (std::min)(k1 + reach, x)); };
          for (pose_editor::VoiceSpec const& spec : row.Voices)
          {
            if (draw->VtxBuffer.Size > 56000)
            {
              full = true;
              break;
            }
            double end = spec.Start + VoiceShownLength(spec);
            if (end < g_ViewStart || spec.Start > viewEnd)
              continue;
            float x0 = clampX(xOf(spec.Start)), x1 = clampX(xOf(end));
            if (x1 < x0 + 1.f)
              x1 = x0 + 1.f;
            bool read = spec.SoundLength > 0.0;
            bool failed = !read && !spec.Reading;
            bool picked = VoicePicked(row.HeldId, spec.Id);
            draw->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom),
              faint(voiceColour, !row.On ? 30 : !read ? 45 : spec.Live ? 140 : 90), 2.f);
            draw->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), picked ? playhead : failed ? red :
              faint(voiceColour, !row.On ? 90 : 210), 2.f, ImDrawCornerFlags_All, picked ? 2.f : 1.f);
            std::string name = spec.File;
            if (spec.Reading)
              name += " (reading)";
            else if (failed)
              name += " (couldn't be read)";
            if (spec.FeelAuto)
              name += ", feeling from the voice";
            else if (spec.Feel >= 0 && spec.Feel < (int)g_VoiceKinds.Feelings.size())
              name += ", " + g_VoiceKinds.Feelings[(size_t)spec.Feel];
            if (!spec.Heard)
              name += " (not heard)";
            bool gripped = read && x1 - x0 >= font * 1.5f;
            bool startShown = xOf(spec.Start) >= k0 - reach, endShown = xOf(end) <= k1 + reach;
            if (gripped)
            {
              float edge = font * 0.35f;
              float gy0 = cy - font * 0.28f, gy1 = cy + font * 0.28f;
              for (int side = 0; side < 2; ++side)
              {
                if (!(side == 0 ? startShown : endShown))
                  continue;
                int zone = side == 0 ? VZone_Start : VZone_End;
                bool lit = g_Hold == Hold_Voice ? g_VoiceHeld == row.HeldId && g_VoiceId == spec.Id &&
                  g_VoiceZone == zone : vh.Held == row.HeldId && vh.Id == spec.Id && vh.Zone == zone;
                ImU32 grip = faint(text, !row.On ? 60 : lit ? 255 : 130);
                float in[2] = { (std::max)(edge * 0.35f, 1.5f), (std::min)(edge * 0.8f, edge - 1.25f) };
                for (int g = 0; g < 2; ++g)
                {
                  float gx = side == 0 ? x0 + in[g] : x1 - in[g];
                  draw->AddLine(ImVec2(gx, gy0), ImVec2(gx, gy1), grip, lit ? 1.5f : 1.f);
                }
              }
            }
            float nameX = (std::max)(x0, k0) + font * 0.3f + (gripped && startShown && x0 >= k0 ? font * 0.3f : 0.f);
            float nameEnd = x1 - 2.f - (gripped && endShown ? (std::max)(7.f, font * 0.28f + 2.f) : 0.f);
            draw->PushClipRect(ImVec2(x0 + 2.f, top), ImVec2((std::max)(x0 + 2.f, nameEnd), bottom), true);
            draw->AddText(ImVec2(nameX, cy - font * 0.5f), row.On ? text : dim, name.c_str());
            draw->PopClipRect();
          }
          continue;
        }
        pose_editor::TimelineRow replay;
        replay.Length = g_Replay.Length;
        replay.Period = g_Replay.Loop ? g_Replay.Length : 0.0;
        replay.On = g_Replay.Along;
        pose_editor::TimelineRow const& row = pose ? *poseRow : replay;
        ImU32 colour = extraColour(index);
        int runAlpha = row.On ? 90 : 40;
        Runs r = runsOf(row.Start, row.Length, row.Period);
        auto bar = [&](double from, double to, int a)
        {
          float x0 = (std::max)(k0 - reach, xOf(from)), x1 = (std::min)(k1 + reach, xOf(to));
          if (x1 > x0)
            draw->AddRectFilled(ImVec2(x0, cy - font * 0.2f), ImVec2(x1, cy + font * 0.2f), faint(colour, a));
        };
        if (r.Any && r.Dense)
          bar(r.First, g_ViewStart + g_ViewSpan, runAlpha / 2);
        else
          for (int k = 0; k < r.Count; ++k)
          {
            double n = r.First + (double)k;
            double s = row.Start + (row.Period > 0.0 ? n * row.Period : 0.0);
            bar(s, s + row.Length, n == r.Bright ? runAlpha : runAlpha / 2);
          }
        if (pose && row.What == pose_editor::TimelineRow::Keys && r.Any && !r.Dense && !row.KeyTimes.empty())
        {
          std::vector<double> const& keys = row.KeyTimes;
          float rk = font * 0.24f, keyGap = font * 0.33f, lastX = -1e9f;
          for (int k = 0; k < r.Count && !full; ++k)
          {
            double n = r.First + (double)k;
            double runShift = row.Period > 0.0 ? n * row.Period : 0.0;
            size_t i = (size_t)(std::lower_bound(keys.begin(), keys.end(), timeOf(k0 - reach) - runShift) -
              keys.begin());
            while (i < keys.size())
            {
              if (draw->VtxBuffer.Size > 60000)
              {
                full = true;   // (the draw list's limit: shown in part)
                break;
              }
              float x = xOf(keys[i] + runShift);
              if (x > k1 + reach)
                break;
              if (x - lastX < keyGap)
              {
                // (thinned: on to the first a gap past the one drawn last)
                size_t next = (size_t)(std::lower_bound(keys.begin() + (std::ptrdiff_t)i, keys.end(),
                  timeOf(lastX + keyGap) - runShift) - keys.begin());
                i = (std::max)(i + 1, next);
                continue;
              }
              lastX = x;
              ImVec2 q[4] = { ImVec2(x, cy - rk), ImVec2(x + rk, cy), ImVec2(x, cy + rk), ImVec2(x - rk, cy) };
              draw->AddConvexPolyFilled(q, 4, faint(colour, !row.On ? 110 : (n == r.Bright ? 255 : 170)));
              draw->AddPolyline(q, 4, shadow, true, 1.f);
              ++i;
            }
          }
        }
        // (its place only while it plays along: on its own, its time isn't the track's)
        if (!pose && g_Replay.Playing && g_Replay.Along && std::isfinite(g_Replay.Now))
        {
          float x = xOf(g_Replay.Now);
          if (x >= k0 - reach && x <= k1 + reach)
            draw->AddLine(ImVec2(x, y0 + 2.f), ImVec2(x, y1 - 2.f), replayColour, 2.f);
        }
      }
    }
    // A marquee being drawn
    if (g_Hold == Hold_Marquee)
    {
      ImVec2 a0((std::min)(g_Press.x, m.x), (std::min)(g_Press.y, m.y));
      ImVec2 a1((std::max)(g_Press.x, m.x), (std::max)(g_Press.y, m.y));
      draw->AddRectFilled(a0, a1, IM_COL32(255, 255, 255, 25));
      draw->AddRect(a0, a1, IM_COL32(255, 255, 255, 140));
    }
    draw->PopClipRect();

    // The playhead
    draw->PushClipRect(ImVec2(k0 - font * 0.6f, c0.y), ImVec2(c1.x, c1.y), true);
    float px = xOf(now);
    draw->AddLine(ImVec2(px, c0.y + font * 0.2f), ImVec2(px, c1.y), playhead, 1.5f);
    draw->AddTriangleFilled(ImVec2(px - font * 0.35f, rowsTop - font * 0.55f),
      ImVec2(px + font * 0.35f, rowsTop - font * 0.55f), ImVec2(px, rowsTop), red);
    draw->PopClipRect();

    // Notes at the canvas's bottom (wrapped), only in the room under the last row: what was said, the shot sequence
    // playing, the camera off, the track's keys held. With no room there, why a click did nothing is drawn over the
    // rows (gone at a click), the others left out (with the tips on: in the canvas's).
    float noteLeft = (std::min)(k0, c0.x + font * 9.f);   // (no boxes under the last row)
    float bottom = c1.y - font * 0.2f;
    float noteTop = extraBottom() + font * 0.15f;   // (under the other rows too)
    g_NotesInTip.clear();
    auto note = [&](std::string const& what, ImU32 colour, bool said)
    {
      float left = noteLeft, wrap = (std::max)(font * 8.f, c1.x - left - font);
      ImVec2 size = textFont->CalcTextSizeA(font, FLT_MAX, wrap, what.c_str());
      bool room = draw->VtxBuffer.Size + 4 * (int)what.size() + 8 <= 64000;
      bool under = bottom - size.y - 2.f >= noteTop, over = said && !under && !g_Tips && !g_NoteDone;
      if (!room || (!under && !over))
      {
        g_NotesInTip += (g_NotesInTip.empty() ? "" : "\n\n") + what;
        return;
      }
      if (over)
      {
        left = k0;
        wrap = (std::max)(font * 8.f, c1.x - left - font);
        size = textFont->CalcTextSizeA(font, FLT_MAX, wrap, what.c_str());
      }
      ImVec2 at(said ? (std::max)(left, c1.x - size.x - font * 0.5f) : left, (std::max)(c0.y + 2.f, bottom - size.y));
      draw->AddRectFilled(ImVec2(at.x - 4.f, at.y - 2.f), ImVec2(at.x + size.x + 4.f, at.y + size.y + 2.f),
        IM_COL32(0, 0, 0, 190));
      draw->AddText(textFont, font, at, colour, what.c_str(), nullptr, wrap);
      bottom = at.y - font * 0.3f;
      if (over)
      {
        g_NoteOver = true;
        g_NoteOver0 = ImVec2(at.x - 4.f, at.y - 2.f);
        g_NoteOver1 = ImVec2(at.x + size.x + 4.f, at.y + size.y + 2.f);
      }
    };
    if (!g_Note.empty() && GetTickCount64() - g_NoteAt < 8000)
      note(g_Note, text, true);
    if (v.Sequence)
      note("The shot sequence plays: the timeline shows its track, not the sequence's time.", dim, false);
    else if (!v.Playing)
    {
      // (2a.1, 2a.2, 2a.3) why posed characters aren't at the playhead, or what's kept for them (the toolbar shows
      // the time kept too, its tooltip this same why, for when no note has room)
      std::string why = KeptNote(v.Track, v.Length, v.CameraOn);
      if (!why.empty())
        note(why, dim, false);
    }
    if (!v.CameraOn && count >= 2 && !v.Playing)
      note("Turn the camera on (" + cameraKey + ") to see the playhead's camera on the drawn path.", dim, false);
    // (2c.1) Animation rows with sections that this playhead doesn't move now
    bool animRows = std::any_of(g_PoseRows.begin(), g_PoseRows.end(), [](pose_editor::TimelineRow const& row)
      { return row.What == pose_editor::TimelineRow::Animation && row.On && !row.Sections.empty(); });
    if (animRows && !v.Playing && !v.Sequence && (!v.CameraOn || !clockRuns))
      note(std::string("The Animation rows follow this playhead with ") + (!v.CameraOn ? "the camera on (" + cameraKey +
        ")" : std::string()) + (!v.CameraOn && !clockRuns ? " and " : "") + (!clockRuns ? "two keyframes or more on this "
        "track (or the camera cuts on)" : "") + ", as keyframes on the track's clock do; until then each stays at the "
        "time it had.", dim, false);
    // The Looks row's sections, which the view doesn't show now
    bool lookRow = v.Looks.Row && v.Looks.On && !v.Looks.Sections.empty();
    if (lookRow && !v.Playing && !v.Sequence && (!v.CameraOn || !clockRuns))
      note(std::string("The Looks row changes the view with ") + (!v.CameraOn ? "the camera on (" + cameraKey + ")" :
        std::string()) + (!v.CameraOn && !clockRuns ? " and " : "") + (!clockRuns ? "two keyframes or more on this "
        "track (or the camera cuts on)" : "") + ", on the Timeline's clock (the window open); until then it changes nothing.", dim, false);
    bool lightsOn = std::any_of(v.Lights.Lights.begin(), v.Lights.Lights.end(), [](tl_lights::Light const& l)
      { return l.On && l.Type != tl_lights::Fog; });
    bool fogOn = std::any_of(v.Lights.Lights.begin(), v.Lights.Lights.end(), [](tl_lights::Light const& l)
      { return l.On && l.Type == tl_lights::Fog; });
    if ((lightsOn || fogOn) && !v.Playing && !v.Sequence && (!v.CameraOn || !clockRuns))
      note(std::string(!fogOn ? "The Timeline's lights light with " : !lightsOn ? "The Timeline's fog shows with " :
        "The Timeline's lights and fog show with ") + (!v.CameraOn ? "the camera on (" + cameraKey + ")" :
        std::string()) + (!v.CameraOn && !clockRuns ? " and " : "") + (!clockRuns ? "two keyframes or more on this "
        "track (or the camera cuts on)" : "") + ", on the Timeline's clock (the window open); until then " +
        (!fogOn ? "they're dark." : !lightsOn ? "it isn't drawn." : "they're dark and it isn't drawn."), dim, false);
    if (holdsKeys && v.CameraOn)
    {
      // (Move down waits as Ctrl goes down here only when it's on Ctrl, as CameraManager has it)
      int down = g_mainHandle->GetInputSystem()->GetKeyboardBinding(Action::Camera_Down);
      auto isCtrl = [](int key) { return key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL; };
      bool downOnCtrl = isCtrl(down & 0xFF) || isCtrl(down >> 8);
      note("The track's keys " + g_mainHandle->GetInputSystem()->GetKeyName(Action::Track_DeleteNode) + ", " + undoKey +
        " and " + redoKey + (!g_Selected.empty() ? " wait while keyframes are picked here." : !g_SecPicks.empty() ?
        (DeleteActs() ? " wait while sections are picked here (Delete deletes them; Freeze time waits if it's on "
        "Delete)." : " wait while sections are picked here.") : g_KeysKept && overWindow ? " wait after this window's "
        "Delete of sections, Undo or Redo, with the mouse over it, until a click." : " wait a moment after this "
        "window's Delete, Ctrl+Z or Ctrl+Y.") + " Ctrl+Z and Ctrl+Y here undo and redo the newest changes" +
        (downOnCtrl ? "; Move down (" + g_mainHandle->GetInputSystem()->GetKeyName(Action::Camera_Down) + ") waits a "
        "moment here." : std::string(".")), dim, false);
    }
    else if (holdsDelete && !g_SecPicks.empty() && !v.CameraOn)
      note("Delete deletes the sections picked here (Freeze time waits if it's on Delete).", dim, false);
    draw->PopClipRect();

    // The rows' scroll bar, with more rows than fit
    g_Geo.T0 = ImVec2(g_Geo.S0.x, thumbTop);
    g_Geo.T1 = ImVec2(g_Geo.S1.x, thumbTop + thumbLength);
    if (scrollMost() > 0)
    {
      draw->AddRectFilled(g_Geo.S0, g_Geo.S1, ImGui::GetColorU32(ImGuiCol_ScrollbarBg));
      draw->AddRectFilled(g_Geo.T0, g_Geo.T1, ImGui::GetColorU32(scrollHeld ? ImGuiCol_ScrollbarGrabActive :
        scrollHovered ? ImGuiCol_ScrollbarGrabHovered : ImGuiCol_ScrollbarGrab), 2.f);
    }

    // The view's bar
    float boxLeft = barX(g_ViewStart), boxRight = barX(g_ViewStart + g_ViewSpan);
    draw->AddRectFilled(b0, b1, ImGui::GetColorU32(ImGuiCol_FrameBg));
    if (length > 0.0)
      draw->AddRectFilled(ImVec2(barX(0.0), b0.y + 2.f), ImVec2(barX(length), b1.y - 2.f), IM_COL32(255, 205, 60, 60));
    float left = (float)Clamp(boxLeft, b0.x, b1.x);
    float right = (float)Clamp((std::max)(boxLeft + 2.f, boxRight), b0.x, b1.x);
    draw->AddRectFilled(ImVec2(left, b0.y), ImVec2((std::max)(left + 1.f, right), b1.y),
      ImGui::GetColorU32(ImGuiCol_Button));
    draw->AddRectFilled(ImVec2(left, b0.y), ImVec2((std::min)(right, left + font * 0.3f), b1.y),
      ImGui::GetColorU32(ImGuiCol_ButtonActive));
    draw->AddRectFilled(ImVec2((std::max)(left, right - font * 0.3f), b0.y), ImVec2(right, b1.y),
      ImGui::GetColorU32(ImGuiCol_ButtonActive));
    float bx = barX(now);
    draw->AddLine(ImVec2(bx, b0.y), ImVec2(bx, b1.y), playhead);

    // Hints: what's under the mouse, then the notes that had no room (the canvas's tooltip; with g_Tips only)
    std::string canvasTip;
    bool tips = g_Tips && canvasHovered && g_Hold == Hold_None;
    if (tips && hoverKey >= 0 && hoverKey < count)
    {
      TrackPlayer::TimelineKey const& k = v.Keys[(size_t)hoverKey];
      char at[48];
      TimeText(k.Time, at, sizeof(at));
      if (hoverKey + 1 == count)
        _snprintf_s(label, sizeof(label), _TRUNCATE, "Keyframe %d at %s, the last%s", hoverKey + 1, at,
          k.Orbit ? " (round its point)" : "");
      else
        _snprintf_s(label, sizeof(label), _TRUNCATE, "Keyframe %d at %s, then %s%s", hoverKey + 1, at,
          MoveNames[k.Move >= 0 && k.Move < Interpolation_Count ? k.Move : 0], k.Orbit ? " (round its point)" : "");
      canvasTip = label;
    }
    // (a camera's "+")
    auto keyTip = [&](bool edited)
    {
      std::string tip = std::string("Adds a keyframe at the camera's view now: at the playhead; on a keyframe there, or "
        "with Shift, after the last one") + (cutsOn ? "" : " (the playhead goes there)") + "." + (edited ? "" :
        " This camera becomes the one edited.") + " A step the "
        "toolbar's Undo takes back. Right-click: more.";
      if (v.Playing)
        tip += " Stop the track first.";
      else if (!v.CameraOn)
        tip += " Turn the camera on first.";
      return tip;
    };
    // The camera edited's rows' names: its arrow, its name, its "+"; its lanes
    if (tips && hoverKey < 0 && hoverRow >= 0 && hoverRow < cameraRows && m.x < k0 - font * 0.3f)
    {
      int kind = rows[(size_t)hoverRow];
      if (cmh.Arrow)
        canvasTip = g_CameraLanesOpen ? "Click: hide its position and turn lanes." : "Click: show its position and "
          "turn lanes (where each keyframe is and how it's turned, under its row).";
      else if (cmh.Key)
        canvasTip = keyTip(true);
      else if (cmh.Name)
        canvasTip = v.Name + ": the camera edited (its keyframes on this row, its values on the rows under it). Double "
          "click: its Properties. Right-click: more.";
      else if (kind >= Row_X && kind <= Row_Z)
        canvasTip = "Where each keyframe is (metres, as the camera's Properties show its Position).";
      else if (kind >= Row_Pitch && kind <= Row_Roll)
        canvasTip = "How each keyframe is turned (degrees, as the camera's Properties show it).";
    }
    if (tips && hoverExtra >= 0 && hoverKey < 0)
    {
      // (a time that may be before the track's start: "-1.50 s")
      auto signedText = [](double t, char* out, size_t size)
      {
        char shown[48];
        TimeText(fabs(t), shown, sizeof(shown));
        _snprintf_s(out, size, _TRUNCATE, "%s%s", t <= -0.005 ? "-" : "", shown);
      };
      char from[56], to[56], every[56];
      std::string tip;
      pose_editor::TimelineRow const* tipRow = poseAt(hoverExtra);
      if (cutsAt(hoverExtra))
      {
        std::vector<track_files::Cut> const& cuts = v.Cuts.Cuts;
        auto cameraName = [&](int track)
        {
          return track >= 0 && track < (int)v.Cameras.size() ? v.Cameras[(size_t)track].Name : std::string("?");
        };
        int k = ch.Index;
        if (ch.Tick)
          tip = v.Cuts.On && cuts.empty() ? "The camera cuts are on, with no cuts yet: the \"+\" by its name adds the "
            "first, from 0 s; until then Play plays the camera edited. Click: off." : v.Cuts.On ?
            "The camera cuts are on: Play plays them from the playhead, and moving the playhead makes "
            "the cut's camera there the one edited. Click: off (Play plays the camera edited; the cuts stay)." :
            "The camera cuts are off: Play plays the camera edited. Click: on (Play plays the cuts, and the playhead "
            "shows the cut's camera).";
        else if (ch.Plus)
          tip = v.Cuts.Cuts.empty() ? "Adds the first cut: pick its camera. It's seen from 0 s to its last keyframe "
            "(1 s at least)." : "Adds a cut at the playhead: pick its camera. It's seen from there to the next cut (or, "
            "past the cuts' end, as long as its keyframes run).";
        else if ((ch.Zone == Cut_Start || ch.Zone == Cut_Body) && k >= 0 && k < (int)cuts.size())
        {
          TimeText(cuts[(size_t)k].Start, from, sizeof(from));
          TimeText(CutEnd(v.Cuts, (size_t)k), to, sizeof(to));
          tip = "Cut " + std::to_string(k + 1) + ": " + cameraName(cuts[(size_t)k].Track) + ", seen from " + from +
            " to " + to + (v.Cuts.On && CutSeenAt(v.Cuts, now) == k ? " (at the playhead)" : "") + ". " +
            (ch.Zone == Cut_Start ? (k == 0 ? "Drag: moves where it starts (it's the first: before it, its camera is "
            "seen from 0 s too)." : "Drag: moves where it starts (the cut before ends there); 0.1 s at least from the "
            "cuts beside it.") : std::string("Drag its start (its left edge) or the cuts' end to move them.")) +
            " Right-click: its camera, Split at the playhead, Delete.";
        }
        else if (ch.Zone == Cut_End && !cuts.empty())
        {
          TimeText(v.Cuts.End, to, sizeof(to));
          tip = std::string("The cuts' end, ") + to + ": the last cut (" + cameraName(cuts.back().Track) + ") is seen to "
            "here, and the cuts play to here. Drag: moves it (0.1 s at least after the last cut's start).";
        }
        else
        {
          TimeText(v.Cuts.End, to, sizeof(to));
          tip = cuts.empty() ? std::string("Camera cuts: which camera is seen when, as Unreal's Camera Cuts track. No "
            "cuts yet: the \"+\" by its name adds the first, from 0 s.") :
            "Camera cuts: which camera is seen when, as Unreal's Camera Cuts track: " + std::to_string(cuts.size()) +
            (cuts.size() == 1 ? " cut" : " cuts") +
            " to " + to + (v.Cuts.On ? std::string(", on: Play plays them from the playhead, and moving the playhead "
            "makes the cut's camera there the one edited.") : std::string(", off (the tick turns them on).")) +
            " Every change here is a step the toolbar's Undo takes back (deleting a camera clears Undo).";
          tip += " Right-click: more.";
        }
      }
      else if (looksAt(hoverExtra))
      {
        std::vector<looks::Section> const& ls = v.Looks.Sections;
        int k = lh.Index;
        if (lh.Tick)
          tip = v.Looks.On ? "The looks are on: each section changes the VISUALS effects it holds for its length, eased "
            "in and out, over what VISUALS sets. Click: off (the effects as VISUALS sets them; the sections stay)." :
            "The looks are off: the VISUALS effects are as set there. Click: on.";
        else if (lh.Arrow)
          tip = g_LookLayersOpen ? "Folds the layers: every look on this row." : "Shows each look on a layer of its own "
            "under this row (the upper layer wins where looks overlap).";
        else if (lh.Plus)
          tip = "Adds a look section at the playhead (5 s), on a layer of its own on top, and opens its Properties: tick "
            "the effects it changes.";
        else if (k >= 0 && k < (int)ls.size())
        {
          looks::Section const& s = ls[(size_t)k];
          TimeText(s.Start, from, sizeof(from));
          TimeText(looks::End(s), to, sizeof(to));
          char eases[96];
          _snprintf_s(eases, sizeof(eases), _TRUNCATE, " (eases in %.2f s, out %.2f s; weight %.0f %%). ",
            (double)s.EaseIn, (double)s.EaseOut, (double)s.Weight * 100.0);
          tip = "Look section " + std::to_string(k + 1) + ": " + LookName(s) + ", " + from + " to " + to + eases +
            (lh.Zone == Look_Start ? "Drag: trims its start (its end stays)." : lh.Zone == Look_End ?
            "Drag: trims its end." : lh.Zone == Look_EaseIn ? "Drag: its ease in (how long it takes to come in)." :
            lh.Zone == Look_EaseOut ? "Drag: its ease out." : lh.Name ? "Double-click: its Properties." :
            "Drag: moves it. Double-click: its Properties.") + " Where looks overlap, the upper layer wins. "
            "Right-click: Properties, Split, Move up or down a layer, Delete.";
        }
        else
          tip = ls.empty() ? std::string("Looks: sections that change the VISUALS effects (color correction, depth of "
            "field, grain, vignette, exposure, motion blur...) for their length only. No section yet: the \"+\" by "
            "its name adds one at the playhead.") : "Looks: " + std::to_string(ls.size()) + (ls.size() == 1 ?
            " section" : " sections") + (v.Looks.On ? ", on" : ", off (the tick turns them on)") + ". Outside its "
            "sections nothing is changed. Every change here is a step the toolbar's Undo takes back. Right-click: more.";
      }
      else if (lightAt(hoverExtra) >= 0)
      {
        tl_lights::Light const& l = v.Lights.Lights[(size_t)lightAt(hoverExtra)];
        int k = lih.Key;
        if (lih.Tick)
          tip = l.On ? LightName(l) + " is on. Click: off (it stays on the row)." : LightName(l) + " is off. Click: on.";
        else if (lih.Arrow)
          tip = LightLanesOpen(l.Uid) ? std::string("Hides its lanes.") : l.Type == tl_lights::Fog ?
            std::string("Shows its lanes: each value over time (on, density, falloff, height, colour, max opacity, start "
            "and cutoff distances, the second fog's, the glow round the sun's), its keys on each.") :
            std::string("Shows its lanes: each value "
            "over time (brightness, colour, light radius, size, ") + (l.Type == tl_lights::Spot ? "cone width, soft edge, "
            : "") + "shadow strength, its switches (on, shadows, shape), place" + (l.Type == tl_lights::Spot ? " and aim" :
            "") + "), its keys on each.";
        else if (lih.Plus)
          tip = std::string("Adds a key at the playhead with the ") + LightWord(l) + " as it is there, and opens its "
            "Properties.";
        else if (k >= 0 && k < (int)l.Keys.size())
        {
          tl_lights::Key const& key = l.Keys[(size_t)k];
          TimeText(key.Time, from, sizeof(from));
          tip = LightName(l) + ", key " + std::to_string(k + 1) + " at " + from + ": " + (l.Type == tl_lights::Fog ?
            "density " + LightLaneValue(key.S, LLane_FogDensity) + ", height " + LightLaneValue(key.S, LLane_FogHeight) +
            (key.S.Volumetric ? ", volumetric" : "") :
            LightLaneValue(key.S, LLane_Brightness) + ", " + LightLaneValue(key.S, LLane_Color) + ", reach " +
            LightLaneValue(key.S, LLane_Radius)) + (key.S.On ? "" : ", off") + (k + 1 < (int)l.Keys.size() ?
            (key.Ease ? "; eased to the next key" : "; to the next key at an even pace") : "") + ". Drag: moves it. "
            "Double-click: its Properties. Right-click: more.";
        }
        else if (lih.Name && lih.Lane != LLane_Row)
          tip = LightName(l) + ", " + (l.Type == tl_lights::Fog && lih.Lane == LLane_Switches ? "On, volumetric" :
            LightLaneLongNames[lih.Lane]) + " at the playhead: " + LightLaneValue(
            tl_lights::StateAt(l, now, &LightManager::ColorOfTemperature), lih.Lane) + ". Its keys are the " +
            LightWord(l) + "'s (the same on its row and each lane); the lane shows the value over time.";
        else
        {
          tip = LightName(l) + ": " + std::to_string(l.Keys.size()) + (l.Keys.size() == 1 ? " key" : " keys") +
            (l.On ? "" : ", off (the tick turns it on)") + ". Before its first key and after its last it stays as there; "
            "between two it goes from one to the next. It shows on the Timeline's clock: the camera on, this track with "
            "two keyframes or more (or the camera cuts on), and a track playing or this window open. Every change here "
            "is a step the toolbar's Undo takes back. Right-click: more.";
        }
      }
      else if (cameraAt(hoverExtra) >= 0 && cmh.Key)
        tip = keyTip(false);
      else if (cameraAt(hoverExtra) >= 0)
      {
        TrackPlayer::TimelineCamera const& cam = v.Cameras[(size_t)cameraAt(hoverExtra)];
        if (cam.Times.empty())
          tip = cam.Name + ": a camera with no keyframe.";
        else
        {
          TimeText(cam.Times.back(), to, sizeof(to));
          tip = cam.Name + ": a camera, " + std::to_string(cam.Times.size()) + (cam.Times.size() == 1 ? " keyframe" :
            " keyframes") + " (0 s to " + to + ").";
        }
        tip += v.Playing ? " Stop the track to edit it." : " Click: it's the camera edited (its keyframes and values "
          "in the rows at the top). Double click: its Properties.";
        if (cutsOn && !v.Playing)
          tip += " With the camera cuts on, moving the playhead makes the cut's camera there the one edited again.";
        tip += " Right-click: more.";
      }
      else if (tipRow && tipRow->What == pose_editor::TimelineRow::Animation)
      {
        // (2c.1)
        pose_editor::TimelineRow const& row = *tipRow;
        int index = hs.Id != 0 ? SpecIndex(row.Sections, hs.Id) : -1;
        if (hs.Plus)
          tip = "Adds an animation to " + row.Name + " at the playhead: Custom animations (your files in Cinematic "
            "Tools\\Animations, read when picked, and clips read already) or Game animations (the game's own list, "
            "searched by name).";
        else if (hs.Arrow)
          tip = std::string(LanesOpen(row.HeldId) ? "Closes" : "Opens") + " its lanes under the row: each section's "
            "Travel (stay in place, or follow its clip's travel), Weight, Play rate and Eases. A click on a Travel "
            "value switches it; on the others it opens them in Properties.";
        else if (hs.Lane != Lane_Row)
        {
          // A lane: the value under the mouse, or what the lane is
          int lane = hs.Lane;
          if (index >= 0)
          {
            pose_editor::AnimSpec const& spec = row.Sections[(size_t)index];
            anim_sections::Section const& s = spec.S;
            char about[300];
            if (lane == Lane_Travel)
              _snprintf_s(about, sizeof(about), _TRUNCATE, "%s %s. Click: it %s.", spec.Name.c_str(), spec.Hips == 1 ?
                "follows its clip's travel (its hips go across the ground as the clip's do)" : "stays in place (its "
                "hips only go up and down)", spec.Hips == 1 ? "stays in place" : "follows its clip's travel");
            else if (lane == Lane_Weight)
              _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: weight %.2f (below 1 it blends with what's under it). "
                "Click: its weight.", spec.Name.c_str(), s.Weight);
            else if (lane == Lane_Rate)
              _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: plays at x%.2f%s. Click: its play rate.",
                spec.Name.c_str(), s.Rate, s.Reverse ? ", reversed" : "");
            else
            {
              std::vector<anim_sections::Section> specs;
              for (pose_editor::AnimSpec const& each : row.Sections)
                specs.push_back(each.S);
              std::vector<anim_sections::Ease> eases;
              anim_sections::Eases(specs, eases);
              _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: eases in over %.2f s%s, out over %.2f s%s. Click: its "
                "eases.", spec.Name.c_str(), eases[(size_t)index].In, s.AutoEaseIn ? " (Auto: its crossfade)" : "",
                eases[(size_t)index].Out, s.AutoEaseOut ? " (Auto: its crossfade)" : "");
            }
            tip = std::string(about) + " Right-click: its menu.";
          }
          else
            tip = lane == Lane_Travel ? "Travel: each section's hips stay in place (only up and down) or follow its "
              "clip's travel across the ground. Click a section's value to switch it." : lane == Lane_Weight ?
              "Weight: each section's weight (its fill's height); below 1 it blends with what's under it. Click a "
              "section's value to set it in Properties." : lane == Lane_Rate ? "Play rate: each section's clip "
              "seconds a second (reversed: from its end back). Click a section's value to set it in Properties." :
              "Eases: each section's ease in and out (Auto: over its crossfade with a section it overlaps). Click a "
              "section's value to set them in Properties.";
        }
        else if (index >= 0)
        {
          pose_editor::AnimSpec const& spec = row.Sections[(size_t)index];
          anim_sections::Section const& s = spec.S;
          std::vector<anim_sections::Section> specs;
          for (pose_editor::AnimSpec const& each : row.Sections)
            specs.push_back(each.S);
          std::vector<anim_sections::Ease> eases;
          anim_sections::Eases(specs, eases);
          anim_sections::Ease const& e = eases[(size_t)index];
          char about[400];
          signedText(s.Start, from, sizeof(from));
          signedText(anim_sections::End(s), to, sizeof(to));
          double runs = anim_sections::RunLength(s) > 0.0 ? (s.Phase / (s.ClipTo - s.ClipFrom) + s.Length /
            anim_sections::RunLength(s)) : 1.0;
          _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: %s to %s of the camera track's time; its clip from "
            "%.2f to "
            "%.2f s%s at x%.2f%s (%.2f runs), weight %.2f; ease in %.2f s%s, ease out %.2f s%s; then %s.",
            spec.Name.c_str(), from, to, s.ClipFrom, s.ClipTo, s.Reverse ? ", reversed," : "", s.Rate,
            spec.Hips == 1 ? ", its hips following its travel" : "", runs, s.Weight, e.In,
            s.AutoEaseIn ? " (Auto)" : "", e.Out, s.AutoEaseOut ? " (Auto)" : "",
            e.Out > 0.0 ? "what's under it (it eases out)" : s.Finished == anim_sections::FinishHold ?
            "its last frame held" : "back to the pose");
          tip = about;
          if (!spec.Usable)
            tip += (spec.HasClip ? " Its clip doesn't fit this skeleton: " : " Not played: ") + spec.Why +
              (!spec.Why.empty() && spec.Why.back() == '.' ? "" : ".");
          if (!spec.HasClip && !spec.Reading)
            tip += " Right-click: Read its clip again.";
          tip += hs.Zone == Zone_EaseIn ? " Drag: its ease in (then set by hand; Properties: Auto again)." :
            hs.Zone == Zone_EaseOut ? " Drag: its ease out (then set by hand; Properties: Auto again)." :
            hs.Zone == Zone_Start ? " Drag: trims its start (with Ctrl: its play rate, its end staying; with Shift: "
            "its first run, the runs after it staying). Shift + click: picks one more or less." :
            hs.Zone == Zone_End ? " Drag: trims its end; past its clip's end it loops (with Ctrl: its play rate, its "
            "start staying)." : " Drag: moves it (the picked ones on this row; over another section's end, the two "
            "crossfade over the overlap); Shift + click: picks one more or less; right-click: more; Delete deletes the "
            "picked ones.";
        }
        else
        {
          tip = row.Name + ": " + std::to_string(row.Sections.size()) + (row.Sections.size() == 1 ? " section" :
            " sections") + " (clips on this character in the camera track's time, as Unreal's Animation track: two "
            "that overlap at their ends crossfade over the overlap; one wholly inside another mixes with it by its "
            "weight). With a section and on, it makes this character's pose under its "
            "edits and keyframes (the Pose window's clip waits), at this playhead's time with the camera on and the "
            "track two keyframes or more (as keyframes on the track's clock; a shot sequence playing gives it its own "
            "time); else at the time it had. The \"+\" by "
            "its name adds a clip at the playhead, the arrow before its name opens its lanes (each section's travel, "
            "weight, play rate and eases); right-click: more." + (row.On ? "" : " It's off: the pose is as with no "
            "section.");
        }
      }
      else if (tipRow && tipRow->What == pose_editor::TimelineRow::VoiceSections)
      {
        pose_editor::TimelineRow const& row = *tipRow;
        int index = vh.Id != 0 ? VoiceIndex(row.Voices, vh.Id) : -1;
        if (vh.Plus)
        {
          std::string who = row.Name;
          const std::string tail = ": Voices";
          if (who.size() > tail.size() && who.compare(who.size() - tail.size(), tail.size(), tail) == 0)
            who.erase(who.size() - tail.size());
          tip = "Adds a voice said by " + who + " at the playhead: Voices (your sound files in Cinematic "
            "Tools\\Voices, read when picked).";
        }
        else if (index >= 0)
        {
          pose_editor::VoiceSpec const& spec = row.Voices[(size_t)index];
          char about[400];
          signedText(spec.Start, from, sizeof(from));
          signedText(spec.Start + VoiceShownLength(spec), to, sizeof(to));
          if (spec.SoundLength > 0.0)
            _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: %s to %s of the camera track's time; its sound from "
              "%.2f to %.2f s (of %.2f s)%s.", spec.File.c_str(), from, to, spec.In, spec.In + spec.Length,
              spec.SoundLength, spec.Live ? "; playing now" : "");
          else
            _snprintf_s(about, sizeof(about), _TRUNCATE, "%s: from %s of the camera track's time; %s", spec.File.c_str(),
              from, spec.Reading ? "its file is being read (its length once read)." : "");
          tip = about;
          if (spec.SoundLength <= 0.0 && !spec.Reading)
            tip += "it couldn't be read" + (spec.Why.empty() ? std::string(".") : ": " + spec.Why +
              (spec.Why.back() == '.' ? "" : ".")) + " Right-click: Read it again.";
          if (spec.FeelAuto)
            tip += " Its feeling comes from the voice.";
          else if (spec.Feel >= 0 && spec.Feel < (int)g_VoiceKinds.Feelings.size())
            tip += " Its feeling: " + g_VoiceKinds.Feelings[(size_t)spec.Feel] + ".";
          if (!spec.HasFace)
            tip += " This character has no face a feeling can be laid on: only its mouth moves.";
          tip += vh.Zone == VZone_Start ? " Drag: trims its start (its sound's start with it); Shift + click: picks "
            "one more or less." : vh.Zone == VZone_End ? " Drag: trims its end." : " Drag: moves it (the picked ones "
            "on this row); double-click: its Properties (its mouth, face and feeling); Shift + click: picks one more "
            "or less; right-click: more; Delete deletes the picked ones.";
        }
        else
          tip = row.Name + ": " + std::to_string(row.Voices.size()) + (row.Voices.size() == 1 ? " section" :
            " sections") + " (sound files said by this character in the camera track's time: the one under the "
            "playhead plays, its mouth and face moving with it, as the Pose window's Voice tab does; where two "
            "overlap, the later starting). The \"+\" by its name adds a voice at the playhead; right-click: more." +
            (row.On ? "" : " It's off: no section plays (the Voice tab's own voice plays as with none).");
      }
      else if (tipRow)
      {
        pose_editor::TimelineRow const& row = *tipRow;
        Runs r = runsOf(row.Start, row.Length, row.Period);
        bool keys = row.What == pose_editor::TimelineRow::Keys;
        if (OwnClock(row))
        {
          signedText(hoverExtraOwn, from, sizeof(from));
          signedText(row.Length, to, sizeof(to));
          tip = row.Name + (hoverExtraHit ? ": a keyframe at " + std::string(from) + " of its own time" :
            ": its keyframes, 0 s to " + std::string(to)) + " (" + ClockWord(row.Clock) + ", the Pose window's Clock), "
            "shown from the Timeline's 0 s: they don't follow the Timeline" + (row.Period > 0.0 ? " (they loop)" : "") +
            "." + (hoverExtraHit && moveable ? " Click: the Timeline's playhead there (their own time stays)." : "") +
            " Right click: Play on the Timeline's clock.";
        }
        else if (hoverExtraHit)
        {
          signedText(hoverExtraKey, from, sizeof(from));
          tip = row.Name + ": a keyframe at " + from + " of the camera track's time. " + (!moveable ? "The shot "
            "sequence plays: stop it to move the playhead here" : hoverExtraKey >= 0.0 && hoverExtraKey <= length ?
            "Click: the playhead there" : "Click: the playhead to the track's nearer end (it stays within the track)") +
            "; the Pose window edits the keyframes.";
        }
        else
        {
          signedText(row.Start, from, sizeof(from));
          signedText(row.Start + row.Length, to, sizeof(to));
          signedText(row.Period, every, sizeof(every));
          tip = row.Name + (keys ? ": its keyframes, " : row.What == pose_editor::TimelineRow::Clip ? ": its clip, " :
            ": its voice, ") + from + " to " + to + " of the camera track's time" + (row.ByClip ? " through its clip (" +
            ClockWord(row.Clock) + ", the Pose window's Clock)" : "") + (row.Start < 0.0 ? " (begun before "
            "the track)" : "") + (row.Period > 0.0 ? std::string(", again every ") + every + " (it loops)" : "") +
            (row.On ? "." : "; it doesn't follow the track now.") + (keys && r.Dense ? " Zoom in to see the "
            "keyframes." : "") + " The Pose window sets it" + (!row.On ? std::string(".") : std::string("; while this "
            "window is open its playhead holds its time (the camera on, the track two keyframes or more): closed, ") +
            (keys ? (row.ByClip ? "they follow their clip back to its Start." : "they stay where they are.") :
            row.What == pose_editor::TimelineRow::Clip ? "it goes back to its "
            "Start." : row.ByKeys ? "it stays with its keyframes." : "it goes back to where it is at the track's "
            "start."));
        }
      }
      else
      {
        signedText(g_Replay.Length, to, sizeof(to));
        tip = std::string("The replay (REPLAY tab): ") + to + " of the camera track's time" + (g_Replay.Loop ?
          " (it loops)" : "") + (g_Replay.GameTime ? " (near: it follows the game's time, which isn't the track's "
          "now)" : "") + (g_Replay.Along ? ", played along with the camera track." : ": it doesn't play along with "
          "the camera track (REPLAY tab > Play along with the camera track).");
      }
      if (scrollMost() > 0)
        tip += " The wheel scrolls the rows (" + std::to_string(cameraRows + extraCount) + " rows).";
      canvasTip = tip;
    }
    // (2a.3, 2c.1) over the time kept: why
    if (tips && !keptWhy.empty() && m.x < k0 - font * 0.6f && m.y < rowsTop)
      canvasTip = keptWhy;
    if (tips && !g_NotesInTip.empty())
      canvasTip += (canvasTip.empty() ? "" : "\n\n") + g_NotesInTip;
    if (!canvasTip.empty())
      CanvasTip(canvasTip);
    if (g_Hold == Hold_Keys && v.Dragging)
    {
      char moved[48];
      _snprintf_s(moved, sizeof(moved), _TRUNCATE, "%+.2f s", g_DragMove);
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, moved);
    }
    if (g_Hold == Hold_Section && !g_SecDrag.empty())
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, g_SecDrag.c_str());   // (2c.1)
    if (g_Hold == Hold_Voice && !g_VoiceDrag.empty())
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, g_VoiceDrag.c_str());
    if (g_Hold == Hold_Cut && !cutDragText.empty())
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, cutDragText.c_str());
    if (g_Hold == Hold_Look && !lookDragText.empty())
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, lookDragText.c_str());
    if (g_Hold == Hold_Light && !lightDragText.empty())
      draw->AddText(ImVec2(m.x + font, m.y - font * 1.2f), text, lightDragText.c_str());

    // ---- The right-click menu (opened at the window's level: the canvas is an item of it); closed when the track or
    // its keyframes changed under it (its keyframe would be another)
    if (g_MenuAsked)
    {
      ImGui::OpenPopup("##TlKeyMenu");
      g_MenuAsked = false;
    }
    if (BeginOwn("##TlKeyMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      if (v.Track != g_MenuTrack || count != g_MenuCount)
        ImGui::CloseCurrentPopup();
      else
      {
        int picked = (int)g_Selected.size();
        if (picked <= 1 && g_MenuKey >= 0 && g_MenuKey < count)
        {
          char at[48];
          TimeText(v.Keys[(size_t)g_MenuKey].Time, at, sizeof(at));
          ImGui::Text("Keyframe %d, %s", g_MenuKey + 1, at);
        }
        else
          ImGui::Text("%d keyframes", picked);
        ImGui::Separator();
        bool onlyLast = g_Selected.size() == 1 && g_Selected[0] == count - 1;
        ImGui::TextDisabled(onlyLast ? "Move to the next: (the last: nothing follows)" : "Move to the next:");
        int same = -1;
        for (int i : g_Selected)
          if (i >= 0 && i < count)
            same = same == -1 ? v.Keys[(size_t)i].Move : (same == v.Keys[(size_t)i].Move ? same : -2);
        for (int kind = 0; kind < Interpolation_Count; ++kind)
          if (ImGui::MenuItem(MoveNames[kind], nullptr, same == kind && !onlyLast, !v.Playing && !onlyLast))
            g_MenuSetMove = kind;
        ImGui::Separator();
        bool one = picked <= 1 && g_MenuKey >= 0 && g_MenuKey < count;
        if (one)
        {
          if (ImGui::MenuItem(v.Playing ? "Set it to the camera's view (stop the track first)###TlKeySet" : !v.CameraOn ?
              "Set it to the camera's view (turn the camera on first)###TlKeySet" :
              "Set it to the camera's view###TlKeySet", nullptr, false, v.CameraOn && !v.Playing))
            KeyAtPlayhead(v.Track, v.Keys[(size_t)g_MenuKey].Time, false, false, false);
          if (ImGui::MenuItem("Properties...###TlKeyProps"))
            OpenCamProps(g_MenuKey);
        }
        if (ImGui::MenuItem("Put the playhead here", nullptr, false, g_MenuKey >= 0 && g_MenuKey < count && moveable))
          g_MenuPlayhead = true;
        bool onlyFirst = g_Selected.size() == 1 && g_Selected[0] == 0;
        if (ImGui::MenuItem(onlyFirst ? "Delete (the first: in its Properties)" : "Delete", nullptr, false,
            !v.Playing && !onlyFirst))
          g_MenuDelete = true;
      }
      ImGui::EndPopup();
    }

    // ---- A camera's menu: its Properties, a keyframe from the camera's view now, the one edited's lanes (closed when
    // it's gone)
    if (g_CamMenuAsked)
    {
      ImGui::OpenPopup("##TlCamMenu");
      g_CamMenuAsked = false;
    }
    if (BeginOwn("##TlCamMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      int t = g_CamMenuTrack;
      if (t < 0 || t >= (int)v.Cameras.size() || v.Cameras.size() != g_CamMenuCount ||
        v.Cameras[(size_t)t].Name != g_CamMenuName)
        ImGui::CloseCurrentPopup();
      else
      {
        ImGui::TextUnformatted(v.Cameras[(size_t)t].Name.c_str());
        ImGui::Separator();
        bool edited = t == v.Track;
        if (ImGui::MenuItem(edited || !v.Playing ? "Properties...###TlCamProps" :
            "Properties... (stop the track first)###TlCamProps", nullptr, false, edited || !v.Playing))
        {
          if (!edited)
          {
            WithPlayer([&](TrackPlayer& player, bool) { player.TimelineSelectTrack(t); });
            g_RowScroll = 0;
          }
          OpenCamProps(-1);
        }
        ImGui::Separator();
        bool can = v.CameraOn && !v.Playing;
        std::string why = v.Playing ? " (stop the track first)" : !v.CameraOn ? " (turn the camera on first)" : "";
        // (on a keyframe at the playhead: that one set, as TimelineKeyAt finds it)
        int there = -1;
        std::vector<float> const& times = v.Cameras[(size_t)t].Times;
        for (size_t i = 0; i < times.size(); ++i)
        {
          double off = fabs((double)times[i] - now);
          if (off < TrackPlayer::KeyReach && (there < 0 || off < fabs((double)times[(size_t)there] - now)))
            there = (int)i;
        }
        std::string item = (there >= 0 ? "Set keyframe " + std::to_string(there + 1) + " to the camera's view" :
          std::string("Add a keyframe at the playhead")) + why + "###TlCamKeyAt";
        if (ImGui::MenuItem(item.c_str(), nullptr, false, can) && can)
          KeyAtPlayhead(t, now, false, false, false);
        Tip("A keyframe at the playhead from the camera's view now; on a keyframe there, that one set to "
          "it (its time and how it moves on kept).");
        item = "Add a keyframe after the end" + why + "###TlCamKeyAfter";
        if (ImGui::MenuItem(item.c_str(), nullptr, false, can) && can)
          KeyAtPlayhead(t, now, true, moveable && !cutsOn, true);
        Tip(cutsOn ? "A new keyframe from the camera's view now, after the last one (by the camera's "
          "Properties > Keyframe options > Time between new keyframes)." : "A new keyframe from the camera's view now, "
          "after the last one (by the camera's Properties > Keyframe options > Time between new keyframes); the playhead "
          "goes there.");
        ImGui::Separator();
        if (ImGui::MenuItem(edited ? "Position and turn lanes###TlCamLanes" :
            "Position and turn lanes (edit this camera first)###TlCamLanes", nullptr, edited && g_CameraLanesOpen,
            edited) && edited)
          g_CameraLanesSwitch = true;
        Tip("Under the camera's row: where each keyframe is and how it's turned.");
      }
      ImGui::EndPopup();
    }

    // ---- The toolbar's Add: a camera, the Camera cuts row, the Looks row, a light, a character (a disabled item says
    // why in its label: it gets no tip)
    if (g_AddMenuAsked)
    {
      ImGui::OpenPopup("##TlAdd");
      g_AddMenuAsked = false;
    }
    if (BeginOwn("##TlAdd"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      ImGui::TextDisabled("Add to the Timeline");
      ImGui::Separator();
      bool canCamera = v.CameraOn && !v.Playing;
      if (ImGui::MenuItem(canCamera ? "Camera###TlAddCamera" : v.Playing ? "Camera (stop the track first)###TlAddCamera" :
          "Camera (turn the camera on first)###TlAddCamera", nullptr, false, canCamera))
        AddCamera();
      Tip("A new camera: a camera track with its first keyframe at the camera's view now, the one edited "
        "(its keyframes and values in the rows at the top). Several cameras share the Timeline's clock; the Camera cuts "
        "row says which one is seen when.");
      bool canCuts = !v.Cuts.Row && !v.Playing;
      if (ImGui::MenuItem(v.Cuts.Row ? "Camera cuts (on the Timeline)###TlAddCuts" : v.Playing ?
          "Camera cuts (stop the track first)###TlAddCuts" : "Camera cuts###TlAddCuts", nullptr, v.Cuts.Row, canCuts) &&
        canCuts)
      {
        // (on, with one cut: the camera edited from 0 s to its last keyframe, 1 s at least)
        TrackPlayer::CutsState next;
        next.Row = true;
        next.On = true;
        if (v.Track >= 0 && v.Track < (int)v.Cameras.size())
        {
          track_files::Cut first;
          first.Track = v.Track;
          next.Cuts.push_back(first);
          next.End = CutPlace(next, 1, (std::max)(v.TrackLength, 1.0));
        }
        if (SetCutsNow(v.Cuts, next, "Add the Camera cuts row"))
        {
          g_ShowRow = Show_Cuts;
          char end[48];
          TimeText(next.End, end, sizeof(end));
          Done(next.Cuts.empty() ? std::string("Added the Camera cuts row (on): its \"+\" adds the first cut, from "
            "0 s.") : "Added the Camera cuts row (on) with one cut: " + v.Name + " from 0 s to " + end + ". Its \"+\" "
            "adds another camera's cut at the playhead; drag a cut's start or the end to move it; right-click a cut "
            "for its camera, Split and Delete.");
        }
      }
      Tip("The Camera cuts row: which camera is seen when, as Unreal's Camera Cuts track. With it on, "
        "Play plays the cuts, each camera in turn.");
      bool canLooks = !v.Looks.Row && !v.Playing;
      if (ImGui::MenuItem(v.Looks.Row ? "Looks (on the Timeline)###TlAddLooks" : v.Playing ?
          "Looks (stop the track first)###TlAddLooks" : "Looks###TlAddLooks", nullptr, v.Looks.Row, canLooks) && canLooks)
      {
        // (on, with a section at the playhead: its Properties open to pick its effects)
        TrackPlayer::LooksState next;
        next.Row = true;
        next.On = true;
        next.Sections.push_back(NewLook(now));
        if (SetLooksNow(v.Looks, next, "Add the Looks row"))
        {
          g_ShowRow = Show_Looks;
          OpenLookProps(next, 0);
          Done("Added the Looks row (on) with a section at the playhead: tick the effects it changes in its Properties "
            "(open). Its \"+\" adds another; drag a section's edges to trim it, its top corners for its eases.");
        }
      }
      Tip("The Looks row: sections that change the VISUALS effects (color correction, depth of field, "
        "grain, vignette, exposure and bloom, chromatic aberration, lens distortion, distance blur, motion blur) for "
        "their length only, eased in and out, each with a weight.");
      bool lightsFull = (int)v.Lights.Lights.size() >= tl_lights::MaxLights;
      bool canLight = v.CameraOn && !v.Playing && !lightsFull;
      char const* lightWhy = v.Playing ? " (stop the track first)" : !v.CameraOn ? " (turn the camera on first)" :
        !lightsFull ? "" : tl_lights::FogIndex(v.Lights.Lights) >= 0 ? " (63 at most besides the height fog)" :
        " (64 at most)";
      for (int type = tl_lights::Sphere; type <= tl_lights::Spot; ++type)
      {
        std::string item = std::string(type == tl_lights::Spot ? "Spot light" : "Sphere light") + lightWhy +
          (type == tl_lights::Spot ? "###TlAddSpot" : "###TlAddSphere");
        if (ImGui::MenuItem(item.c_str(), nullptr, false, canLight) && canLight)
          AddLight(type, now);
        Tip(type == tl_lights::Spot ? "A spot light of the Timeline's own at the camera, shining where it "
          "looks, with a key at the playhead: its brightness, colour, reach, cone, shadows, place and aim keyed over "
          "time on its row." : "A sphere light of the Timeline's own 2 m in front of the camera, with a key at the "
          "playhead: its brightness, colour, reach, size, shadows and place keyed over time on its row.");
      }
      bool hasFog = tl_lights::FogIndex(v.Lights.Lights) >= 0;
      bool canFog = canLight && !hasFog;
      std::string fogItem = std::string("Exponential height fog") + (hasFog ? " (there's one)" : lightWhy) +
        "###TlAddFog";
      if (ImGui::MenuItem(fogItem.c_str(), nullptr, false, canFog) && canFog)
        AddFog(now);
      Tip("Unreal's exponential height fog, drawn by the tools over the game's picture: thick low down and thinning "
        "with height, its density, falloff, colour, opacity, distances, a second fog and a glow round the game's sun "
        "keyed over time on its row.");
      ImGui::Separator();
      if (ImGui::MenuItem("Character...###TlAddCharacter"))
      {
        if (pose_editor::ShowSpawnList())
          Done("The Pose window is open at \"Spawn a character from the game\": spawn one there with \"Take its pose\" "
            "ticked (or take one near the camera), and its Animation row shows here; its \"+\" adds animations.");
        else
          Say("The Pose window is open; it says why posing isn't available now.");
      }
      Tip("A character from the game: opens the Pose window at its list of the game's characters to "
        "spawn. A character the Pose window takes (spawned, or one near the camera) gets its Animation row here.");
      ImGui::EndPopup();
    }

    // ---- A camera cut's menu, or the Camera cuts row's: closed when the cuts change under it
    if (g_CutMenuAsked)
    {
      ImGui::OpenPopup("##TlCutMenu");
      g_CutMenuAsked = false;
    }
    if (BeginOwn("##TlCutMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      std::vector<track_files::Cut> const& cuts = v.Cuts.Cuts;
      int k = g_CutMenu;
      if (!v.Cuts.Row || !SameCuts(v.Cuts, g_CutMenuCuts) || k >= (int)cuts.size())
        ImGui::CloseCurrentPopup();
      else
      {
        bool can = !v.Playing;
        if (!can)
          ImGui::TextDisabled("Stop the track to change the camera cuts.");
        if (k >= 0)
        {
          track_files::Cut const& cut = cuts[(size_t)k];
          char s[48], e[48];
          TimeText(cut.Start, s, sizeof(s));
          TimeText(CutEnd(v.Cuts, (size_t)k), e, sizeof(e));
          ImGui::Text("Cut %d: %s to %s", k + 1, s, e);
          ImGui::Separator();
          ImGui::TextDisabled("Its camera:");
          int pick = -1;
          bool boxed = v.Cameras.size() > 14;
          if (boxed)
            ImGui::BeginChild("##TlCutToList", ImVec2(font * 16.f, font * 14.f), true,
              ImGuiWindowFlags_HorizontalScrollbar);
          for (size_t t = 0; t < v.Cameras.size(); ++t)
          {
            std::string item = v.Cameras[t].Name + "###TlCutTo" + std::to_string(t);
            if (ImGui::MenuItem(item.c_str(), nullptr, (int)t == cut.Track, can && (int)t != cut.Track))
              pick = (int)t;
          }
          if (boxed)
            ImGui::EndChild();
          if (pick >= 0 && can)
          {
            TrackPlayer::CutsState next = v.Cuts;
            next.Cuts[(size_t)k].Track = pick;
            if (SetCutsNow(v.Cuts, next, "Change a cut's camera"))
              Done("Cut " + std::to_string(k + 1) + " shows " + v.Cameras[(size_t)pick].Name + " now.");
            ImGui::CloseCurrentPopup();
          }
          ImGui::Separator();
          // (only with the playhead inside it, 0.1 s from its start and end)
          TrackPlayer::CutsState split;
          std::string why;
          bool inside = now > (double)cut.Start && now < CutEnd(v.Cuts, (size_t)k);
          bool canSplit = inside && can && CutAdded(v.Cuts, cut.Track, now, 0.0, (int)v.Cameras.size(), split, why);
          char const* splitLabel = !inside ? "Split at the playhead (it isn't in this cut)###TlCutSplit" :
            cuts.size() >= (size_t)track_files::MaxCuts ? "Split at the playhead (1000 cuts at most)###TlCutSplit" :
            can && !canSplit ? "Split at the playhead (0.1 s at least from its start and end)###TlCutSplit" :
            "Split at the playhead###TlCutSplit";
          if (ImGui::MenuItem(splitLabel, nullptr, false, canSplit) && canSplit)
          {
            if (SetCutsNow(v.Cuts, split, "Split a camera cut"))
              Done("Split cut " + std::to_string(k + 1) + " at the playhead: right-click the second part to give it "
                "another camera.");
          }
          if (ImGui::MenuItem("Delete###TlCutDelete", nullptr, false, can) && can)
          {
            // (the cut before runs on over its time; a first cut's start goes to the one after it)
            TrackPlayer::CutsState next = v.Cuts;
            float start = next.Cuts[(size_t)k].Start;
            next.Cuts.erase(next.Cuts.begin() + k);
            if (k == 0 && !next.Cuts.empty())
              next.Cuts[0].Start = start;
            if (next.Cuts.empty())
              next.End = 0.f;
            if (SetCutsNow(v.Cuts, next, "Delete a camera cut"))
              Done(next.Cuts.empty() ? std::string("Deleted the last cut: the row's \"+\" adds a first cut again, "
                "from 0 s.") :
                "Deleted cut " + std::to_string(k + 1) + (k == 0 ? ": the one after it starts at its start." :
                ": the one before it runs on over its time."));
          }
          ImGui::Separator();
        }
        else
        {
          ImGui::Text("Camera cuts");
          ImGui::Separator();
        }
        if (ImGui::MenuItem(v.Cuts.Cuts.empty() ? "Add the first cut (from 0 s)...###TlCutAddItem" :
            "Add a cut at the playhead...###TlCutAddItem", nullptr, false, can) && can)
          g_CutAddAsked = true;
        if (ImGui::MenuItem(v.Cuts.On ? "Turn the camera cuts off###TlCutOn" : "Turn the camera cuts on###TlCutOn",
            nullptr, false, can) && can)
        {
          TrackPlayer::CutsState next = v.Cuts;
          next.On = !next.On;
          if (SetCutsNow(v.Cuts, next, next.On ? "Turn the camera cuts on" : "Turn the camera cuts off"))
            Done(next.On ? "The camera cuts are on." : "The camera cuts are off: Play plays the camera edited.");
        }
        if (ImGui::MenuItem("Remove the Camera cuts row###TlCutRemove", nullptr, false, can) && can)
        {
          if (SetCutsNow(v.Cuts, TrackPlayer::CutsState(), "Remove the Camera cuts row"))
            Done("Removed the Camera cuts row: the toolbar's Undo puts it back, with its cuts (until a camera is deleted: "
              "that clears Undo).");
        }
      }
      ImGui::EndPopup();
    }

    // ---- The Camera cuts row's "+": a camera's cut (the first from 0 s, else at the playhead)
    if (g_CutAddAsked)
    {
      ImGui::OpenPopup("##TlCutAdd");
      g_CutAddAsked = false;
    }
    if (BeginOwn("##TlCutAdd"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      if (!v.Cuts.Row)
        ImGui::CloseCurrentPopup();
      else
      {
        char at[48];
        TimeText(now, at, sizeof(at));
        bool firstCut = v.Cuts.Cuts.empty();
        if (firstCut)
          ImGui::Text("The first cut, from 0 s: its camera");
        else
          ImGui::Text("A cut at %s: its camera", at);
        ImGui::Separator();
        bool can = !v.Playing;
        if (!can)
          ImGui::TextDisabled("Stop the track to change the camera cuts.");
        int pick = -1;
        bool boxed = v.Cameras.size() > 14;
        if (boxed)
          ImGui::BeginChild("##TlCutAddList", ImVec2(font * 16.f, font * 14.f), true,
            ImGuiWindowFlags_HorizontalScrollbar);
        for (size_t t = 0; t < v.Cameras.size(); ++t)
        {
          std::string item = v.Cameras[t].Name + "###TlCutCam" + std::to_string(t);
          if (ImGui::MenuItem(item.c_str(), nullptr, false, can) && can)
            pick = (int)t;
        }
        if (boxed)
          ImGui::EndChild();
        if (pick >= 0)
        {
          TrackPlayer::CutsState next;
          std::string why;
          std::vector<float> const& keys = v.Cameras[(size_t)pick].Times;
          if (!CutAdded(v.Cuts, pick, now, keys.empty() ? 0.0 : (double)keys.back(), (int)v.Cameras.size(), next, why))
            Say(why);
          else if (SetCutsNow(v.Cuts, next, "Add a camera cut"))
          {
            char end[48];
            TimeText(next.End, end, sizeof(end));
            Done((firstCut ? "Added the first cut: " + v.Cameras[(size_t)pick].Name + " from 0 s to " + end : "Added a cut "
              "of " + v.Cameras[(size_t)pick].Name + " at " + at) + (v.Cuts.On ? "." : " (the camera cuts are off: the "
              "row's tick turns them on)."));
          }
          ImGui::CloseCurrentPopup();
        }
      }
      ImGui::EndPopup();
    }

    // ---- A posed character's keyframes row's menu: on the Timeline's clock, or put there. Closes when it's gone
    if (g_KeysMenuAsked)
    {
      ImGui::OpenPopup("##TlKeysMenu");
      g_KeysMenuAsked = false;
    }
    if (BeginOwn("##TlKeysMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = KeysRowFor(g_KeysMenuHeld);
      if (!row)
        ImGui::CloseCurrentPopup();
      else
      {
        ImGui::Text("%s: its keyframes", row->Name.c_str());
        ImGui::Separator();
        bool own = OwnClock(*row);
        std::string name = row->Name;
        if (ImGui::MenuItem(own ? "Play on the Timeline's clock###TlKeysToTrack" : row->ByClip ?
            "On its clip's clock, following the Timeline###TlKeysToTrack" : "On the Timeline's clock###TlKeysToTrack",
            nullptr, false, own) && own)
        {
          if (pose_editor::KeysToTrack(g_KeysMenuHeld))
            Done(name + "'s keyframes play on the Timeline's clock now, from its 0 s at speed 1 (the Pose window's "
              "Clock and Begins at change them).");
          else
            Say("That posed character isn't posed any more, or has no keyframes.");
        }
      }
      ImGui::EndPopup();
    }

    // ---- (2c.1) An Animation row's menus. Each closes when its row (or section) is gone
    if (g_SecMenuAsked)
    {
      ImGui::OpenPopup("##TlAnimMenu");
      g_SecMenuAsked = false;
    }
    if (BeginOwn("##TlAnimMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = AnimRowFor(g_SecMenuHeld);
      int index = row && g_SecMenuId != 0 ? SpecIndex(row->Sections, g_SecMenuId) : -1;
      if (!row || (g_SecMenuId != 0 && index < 0))
        ImGui::CloseCurrentPopup();
      else
      {
        if (index >= 0)
        {
          pose_editor::AnimSpec const& spec = row->Sections[(size_t)index];
          anim_sections::Section const& s = spec.S;
          ImGui::Text("%s", spec.Name.c_str());
          ImGui::Separator();
          if (ImGui::MenuItem("Properties..."))
          {
            g_PropsAsked = true;
            g_PropsHeld = g_SecMenuHeld;
            g_PropsId = g_SecMenuId;
            g_PropsOnly = Lane_Row;
          }
          // (the review of 2c.1: only where a split keeps what the row shows, on a row with room; said why not)
          anim_sections::Section before, after;
          std::vector<anim_sections::Section> rowSpecs;
          for (pose_editor::AnimSpec const& each : row->Sections)
            rowSpecs.push_back(each.S);
          std::vector<anim_sections::Ease> rowEases;
          anim_sections::Eases(rowSpecs, rowEases);
          bool inside = anim_sections::Split(s, now, before, after, rowEases[(size_t)index].Out);
          bool roomy = row->Sections.size() < pose_editor::AnimMaxSections;
          int why = inside ? anim_sections::SplitCheck(rowSpecs, rowEases, (size_t)index, now) :
            (int)anim_sections::SplitOutside;
          bool keeps = why == anim_sections::SplitOk;
          bool canSplit = inside && roomy && keeps;
          char const* splitLabel = !inside ? "Split at the playhead (it isn't inside it)" : !roomy ?
            "Split at the playhead (the row is full: 64 sections)" : why == anim_sections::SplitUnderShows ?
            "Split at the playhead (not where what's under it shows)" : !keeps ?
            "Split at the playhead (not in an ease, a crossfade or another section)" : "Split at the playhead";
          g_SplitLabel = splitLabel;
          if (ImGui::MenuItem(splitLabel, nullptr, false, canSplit) && canSplit)
          {
            std::vector<pose_editor::AnimSpec> next = row->Sections;
            pose_editor::AnimSpec second = spec;
            next[(size_t)index].S = before;
            second.Id = 0;
            second.CopyOf = spec.Id;
            second.S = after;
            next.insert(next.begin() + index + 1, second);
            SetRow(g_SecMenuHeld, row->Revision, next, "Split a section");
          }
          bool canSize = anim_sections::RunLength(s) > 0.0;
          if (ImGui::MenuItem("Auto size (one run of its clip)", nullptr, false, canSize) && canSize)
          {
            std::vector<pose_editor::AnimSpec> next = row->Sections;
            anim_sections::AutoSize(next[(size_t)index].S);
            SetRow(g_SecMenuHeld, row->Revision, next, "Auto size a section");
          }
          if (!spec.HasClip && !spec.Reading && ImGui::MenuItem("Read its clip again"))
          {
            std::string said;
            bool read = pose_editor::AnimReadAgain(g_SecMenuHeld, g_SecMenuId, said);
            if (!said.empty())
              (read ? Done : Say)(said);
          }
          ImGui::Separator();
          if (ImGui::MenuItem(g_SecPicks.size() > 1 ? "Delete the picked sections" : "Delete"))
            DeletePicked();
          ImGui::Separator();
        }
        else
        {
          ImGui::Text("%s", row->Name.c_str());
          ImGui::Separator();
        }
        if (ImGui::MenuItem("Add an animation at the playhead..."))
        {
          g_AddAsked = true;
          g_AddHeld = g_SecMenuHeld;
          if (g_AddTab == 2)
            g_AddTab = 0;
        }
        if (ImGui::MenuItem("Add a voice at the playhead..."))
        {
          g_AddAsked = true;
          g_AddHeld = g_SecMenuHeld;
          g_AddTab = 2;
        }
        if (ImGui::MenuItem(row->On ? "Turn this row off" : "Turn this row on"))
        {
          bool on = !row->On;
          if (pose_editor::SetAnimRowOn(g_SecMenuHeld, on))
            Done(row->Name + (on ? " is on." : " is off: the pose is as with no section (its sections stay)."));
        }
      }
      ImGui::EndPopup();
    }
    if (g_AddAsked)
    {
      pose_editor::AnimChoices(g_AddHeld, g_AddChoices);
      pose_editor::VoiceChoices(g_AddHeld, g_VoiceFiles);
      ImGui::OpenPopup("##TlAnimAdd");
      g_AddAsked = false;
      g_AddWhy.clear();
      g_ListDetail.clear();
    }
    if (BeginOwn("##TlAnimAdd"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = AnimRowFor(g_AddHeld);
      if (!row)
        ImGui::CloseCurrentPopup();
      else
      {
        char at[48];
        TimeText(now, at, sizeof(at));
        if (g_AddTab < 0 || g_AddTab > 2)
          g_AddTab = 0;
        ImGui::Text("Add to %s at %s", g_AddTab == 2 ? VoicesName(row->Name).c_str() : row->Name.c_str(), at);
        // Its three lists as tabs: the user's own clips, the game's, and the voices
        for (int tab = 0; tab < 3; ++tab)
        {
          if (tab > 0)
            ImGui::SameLine();
          bool on = g_AddTab == tab;
          if (on)
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
          bool pressed = ImGui::Button(tab == 0 ? "Custom animations###TlAddCustom" : tab == 1 ?
            "Game animations###TlAddGame" : "Voices###TlAddVoices");
          if (on)
            ImGui::PopStyleColor();
          Tip(tab == 0 ? "Your own clips: .fbx and .anim files in Cinematic Tools\\Animations (read "
            "when picked), and clips read already on a posed character." : tab == 1 ? "The game's own animations, as "
            "the Pose window's Game animations tab lists them: added at once at their length, their clip read after "
            "(the section says reading until then)." : "Sound files said by this character on its Voices row (under "
            "its Animation row): your files in Cinematic Tools\\Voices (.wav, .mp3, ... as the Pose window's Voice tab "
            "takes them), read when picked, or the game's own voice lines (Game lines); its mouth, face and feeling "
            "move with it.");
          if (pressed && g_AddTab != tab)
          {
            g_AddTab = tab;
            g_AddWhy.clear();
            g_ListDetail.clear();
          }
        }
        ImGui::Separator();
        bool picked = false;
        if (g_AddTab == 0)
        {
          // (the game's own clips read already are in Game animations)
          size_t custom = 0;
          for (pose_editor::AnimChoice const& choice : g_AddChoices)
            custom += choice.FromGame ? 0 : 1;
          if (custom == 0)
          {
            ImGui::PushTextWrapPos(font * 24.f);
            ImGui::TextDisabled("No clips of your own yet: put .fbx or .anim files in Cinematic Tools\\Animations, "
              "then pick them here. The game's own are in Game animations.");
            ImGui::PopTextWrapPos();
          }
          // (a long list in a box of its own, scrolled)
          bool boxed = custom > 14;
          if (boxed)
            ImGui::BeginChild("##TlAnimAddList", ImVec2(font * 22.f, font * 18.f), false,
              ImGuiWindowFlags_HorizontalScrollbar);
          bool files = false, any = false;
          for (size_t k = 0; k < g_AddChoices.size() && !picked; ++k)
          {
            pose_editor::AnimChoice const& choice = g_AddChoices[k];
            if (choice.FromGame)
              continue;
            if (choice.File && !files)
            {
              if (any)
                ImGui::Separator();
              ImGui::TextDisabled("Files (read when picked):");
              files = true;
            }
            any = true;
            // (its id by its place in the list: ###TlAdd0, ###TlAdd1, ...)
            std::string item = choice.Name + "###TlAdd" + std::to_string(k);
            if (ImGui::Selectable(item.c_str()))
            {
              std::string said;
              unsigned serial = 0;
              bool added = pose_editor::AddAnimSection(g_AddHeld, choice.Key, now, said, &serial);
              // (a file's step lands once it's read: its order, and its pick, then; one that never lands is no change)
              if (choice.File)
              {
                if (serial != 0)
                  g_SecPending[serial] = "Add " + choice.Name;
                Bound(g_SecPending);
              }
              else
              {
                SecMade(serial, "Add " + choice.Name);
                if (added)
                  g_PickNewestHeld = g_AddHeld;
              }
              if (!said.empty())
                (added && !choice.File ? Done : Say)(said);   // (a file is only being read yet)
              picked = true;
            }
            Tip(choice.Note.c_str());
          }
          if (boxed)
            ImGui::EndChild();
        }
        else if (g_AddTab == 2)
        {
          // Your sound files or the game's lines (GameVoices.h): one picked is a section at the playhead
          if (ImGui::RadioButton("Your files###TlVoiceMine", !g_VoiceGame) && g_VoiceGame)
          {
            g_VoiceGame = false;
            g_AddWhy.clear();
          }
          Tip("Your sound files in Cinematic Tools\\Voices (the game's lines made before are there too, "
            "named \"Game - ...\").");
          ImGui::SameLine();
          if (ImGui::RadioButton("Game lines###TlVoiceGame", g_VoiceGame) && !g_VoiceGame)
          {
            g_VoiceGame = true;
            g_AddWhy.clear();
          }
          Tip("The game's own voice lines (English), read from the game's files outside the game by "
            "Cinematic Tools\\GameVoices\\GameVoicesHelper.exe. A picked one is made into \"Game - <its name>.wav\" in "
            "Cinematic Tools\\Voices (about a second), then added where it was picked.");
          if (!g_VoiceGame)
          {
            if (g_VoiceFiles.empty())
            {
              ImGui::PushTextWrapPos(font * 24.f);
              ImGui::TextDisabled("No voices yet: put sound files in Cinematic Tools\\Voices (as the Pose window's Voice "
                "tab takes them), then pick them here, or pick one of the game's lines.");
              ImGui::PopTextWrapPos();
            }
            bool boxed = g_VoiceFiles.size() > 14;
            if (boxed)
              ImGui::BeginChild("##TlVoiceAddList", ImVec2(font * 22.f, font * 18.f), false,
                ImGuiWindowFlags_HorizontalScrollbar);
            for (size_t k = 0; k < g_VoiceFiles.size() && !picked; ++k)
            {
              std::string item = g_VoiceFiles[k] + "###TlAddVoice" + std::to_string(k);
              if (!ImGui::Selectable(item.c_str()))
                continue;
              std::string said;
              unsigned serial = 0, id = 0;
              if (pose_editor::AddVoiceSection(g_AddHeld, g_VoiceFiles[k], now, said, &serial, &id))
              {
                SecMade(serial, "Add " + g_VoiceFiles[k]);
                g_PickNewestVoice = SecPick{ g_AddHeld, id, true };
                if (!said.empty())
                  Done(said);
                picked = true;
              }
              else
              {
                g_AddWhy = said.empty() ? g_VoiceFiles[k] + " couldn't be added." : said;
                Say(g_AddWhy);   // (the menu closes on a pick outside the list's box)
              }
            }
            if (boxed)
              ImGui::EndChild();
          }
          else
          {
            game_voices::Touch();
            game_voices::State gs = game_voices::Get();
            bool busy = gs.What == game_voices::Now::Listing || gs.What == game_voices::Now::Reading;
            ImGui::PushTextWrapPos(font * 24.f);
            if (gs.What == game_voices::Now::Failed)
              ImGui::TextColored(ImVec4(1.f, 0.75f, 0.3f, 1.f), "%s", gs.Message.c_str());
            else if (busy)
              ImGui::TextDisabled("Reading the game's voice lines, outside the game...");
            else if (!gs.Lines)
              ImGui::TextDisabled("The game's voice lines aren't listed yet: Cinematic Tools\\GameVoices\\"
                "GameVoicesHelper.exe reads them from the game's files, outside the game (a few seconds).");
            ImGui::PopTextWrapPos();
            if (!busy)
            {
              if (ImGui::Button(gs.Lines ? "Read them again###TlVoiceRead" : "Read the game's voice lines###TlVoiceRead"))
              {
                game_voices::StartListing();
                g_AddWhy.clear();
              }
              Tip("Reads the list of the game's voice lines from the game's files (again after the game "
                "was updated).");
            }
            if (gs.Lines)
            {
              if (!busy)
                ImGui::SameLine();
              ImGui::PushItemWidth(font * 12.f);
              if (ImGui::InputText("Search###TlVoiceSearch", g_VoiceFilter, sizeof(g_VoiceFilter)))
                g_AddWhy.clear();
              ImGui::PopItemWidth();
              Tip("Words the line's name or its subtitle must all hold (any case), with spaces between.");
              if (g_VoiceList != gs.Lines || g_VoiceShownFor != g_VoiceFilter)
              {
                g_VoiceList = gs.Lines;
                g_VoiceShownFor = g_VoiceFilter;
                game_voices::Find(*gs.Lines, g_VoiceShownFor, g_VoiceShown);
              }
              ImGui::TextDisabled("%u of the game's %u lines", (unsigned)g_VoiceShown.size(),
                (unsigned)gs.Lines->Lines.size());
              std::string tipText;
              ImGui::BeginChild("##TlVoiceGameList", ImVec2(font * 26.f, font * 16.f), true);
              ImGuiListClipper clipper((int)g_VoiceShown.size(), ImGui::GetTextLineHeightWithSpacing());
              while (clipper.Step())
                for (int j = clipper.DisplayStart; j < clipper.DisplayEnd && !picked; ++j)
                {
                  game_voices::Line const& line = gs.Lines->Lines[g_VoiceShown[j]];
                  // (its file's name without "Game - " and ".wav": ParseList takes only such names)
                  std::string label = line.File.substr(7, line.File.size() - 11);
                  char length[32];
                  _snprintf_s(length, sizeof(length), _TRUNCATE, "%.1f s", line.Seconds);
                  ImGui::PushID(j);
                  bool clicked = ListRow(label, length);
                  bool hovered = ImGui::IsItemHovered();
                  ImGui::PopID();
                  if (hovered)
                    tipText = (line.Text.empty() ? std::string("(no subtitle)") : line.Text) + "\n\n" + line.Name +
                      (line.Variations > 1 ? ", take " + std::to_string(line.Variation) + " of " +
                      std::to_string(line.Variations) : std::string()) + (line.Channels == 2 ? ", stereo" : "");
                  if (!clicked)
                    continue;
                  std::string why;
                  game_voices::Ask ask = game_voices::Want(line, g_AddHeld, now, why, g_Clicks);
                  if (ask == game_voices::Ask::Refused)
                  {
                    g_AddWhy = why;
                    continue;
                  }
                  if (ask == game_voices::Ask::Queued)
                  {
                    Say("Making " + line.File + " from the game's files: it's added at " + std::string(at) +
                      " once made.");
                    g_SecPicks.clear();
                    picked = true;
                    continue;
                  }
                  std::string said;
                  unsigned serial = 0, id = 0;
                  if (pose_editor::AddVoiceSection(g_AddHeld, line.File, now, said, &serial, &id))
                  {
                    SecMade(serial, "Add " + line.File);
                    g_PickNewestVoice = SecPick{ g_AddHeld, id, true };
                    if (!said.empty())
                      Done(said);
                    picked = true;
                  }
                  else
                    g_AddWhy = said.empty() ? line.File + " couldn't be added." : said;
                }
              ImGui::EndChild();
              ListDetail(tipText);
            }
            if (!gs.Making.empty())
            {
              std::string making = "Making " + gs.Making + (gs.Waiting ? " (" + std::to_string(gs.Waiting) +
                " more waiting)" : std::string()) + "...";
              ImGui::PushTextWrapPos(font * 24.f);
              ImGui::TextDisabled("%s", making.c_str());
              ImGui::PopTextWrapPos();
            }
          }
          if (!g_AddWhy.empty())
          {
            ImGui::PushTextWrapPos(font * 24.f);
            ImGui::TextColored(ImVec4(1.f, 0.75f, 0.3f, 1.f), "%s", g_AddWhy.c_str());
            ImGui::PopTextWrapPos();
          }
        }
        else
        {
          // The game's list: searched, by group, greyed ones only when asked; rows in view read a page at a time
          pose_editor::GameAnimPage page;
          pose_editor::GameAnimChoices(g_AddHeld, g_AddFilter, g_AddGroup, g_AddGrey, 0, 0, page);
          if (!page.Listed)
          {
            ImGui::PushTextWrapPos(font * 24.f);
            ImGui::TextDisabled("%s", page.State.empty() ? "The game's animations aren't listed." : page.State.c_str());
            ImGui::PopTextWrapPos();
          }
          else
          {
            ImGui::PushItemWidth(font * 10.f);
            if (ImGui::InputText("Search###TlAddSearch", g_AddFilter, sizeof(g_AddFilter)))
              g_AddWhy.clear();   // (the reason was for a row the list may no longer show)
            ImGui::PopItemWidth();
            Tip("Words the names must all hold (any case), with spaces between.");
            ImGui::SameLine();
            if (ImGui::Checkbox("Show greyed###TlAddGrey", &g_AddGrey))
              g_AddWhy.clear();
            Tip("Lists the ones that can't play on this character too, greyed (a click on one says "
              "why).");
            std::vector<char const*> items;
            for (std::string const& item : page.Groups)
              items.push_back(item.c_str());
            if (g_AddGroup < 0 || g_AddGroup >= (int)items.size())
              g_AddGroup = 0;
            int group = g_AddGroup;
            ImGui::PushItemWidth(font * 16.f);
            // (ImGui 1.61's Combo answers true on a click on the item already picked: only a new one counts)
            if (!items.empty() && ImGui::Combo("Group###TlAddGroup", &group, items.data(), (int)items.size()) &&
              group != g_AddGroup)
            {
              g_AddGroup = group;
              g_AddWhy.clear();
            }
            ImGui::PopItemWidth();
            if (!page.State.empty())
            {
              ImGui::PushTextWrapPos(font * 24.f);
              ImGui::TextDisabled("%s", page.State.c_str());
              ImGui::PopTextWrapPos();
            }
            std::string tipText;
            ImGui::BeginChild("##TlAddGameList", ImVec2(font * 24.f, font * 16.f), true);
            ImGuiListClipper clipper((int)page.Total, ImGui::GetTextLineHeightWithSpacing());
            while (clipper.Step())
            {
              pose_editor::GameAnimPage shown;
              if (clipper.DisplayEnd > clipper.DisplayStart)
                pose_editor::GameAnimChoices(g_AddHeld, g_AddFilter, g_AddGroup, g_AddGrey,
                  (uint32_t)clipper.DisplayStart, (uint32_t)(clipper.DisplayEnd - clipper.DisplayStart), shown);
              for (size_t j = 0; j < shown.Rows.size() && !picked; ++j)
              {
                pose_editor::GameAnimChoice const& choice = shown.Rows[j];
                ImGui::PushID(clipper.DisplayStart + (int)j);
                if (choice.Greyed)
                  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                bool clicked = ListRow(choice.Name, choice.LengthText);
                bool hovered = ImGui::IsItemHovered();
                if (choice.Greyed)
                  ImGui::PopStyleColor();
                ImGui::PopID();
                if (hovered)
                  tipText = choice.Greyed ? choice.Why + "\n\n" + choice.Tip : choice.Tip;
                if (!clicked)
                  continue;
                if (choice.Greyed)
                {
                  g_AddWhy = choice.Name + ": " + choice.Why;
                  continue;
                }
                std::string said;
                unsigned serial = 0;
                if (pose_editor::AddAnimSection(g_AddHeld, choice.Key, now, said, &serial))
                {
                  SecMade(serial, "Add " + choice.Name);
                  g_PickNewestHeld = g_AddHeld;
                  if (!said.empty())
                    Done(said);
                  picked = true;
                }
                else
                  g_AddWhy = said.empty() ? choice.Name + " couldn't be added." : said;
              }
            }
            ImGui::EndChild();
            ListDetail(tipText);
            ImGui::PushTextWrapPos(font * 24.f);
            if (!g_AddWhy.empty())
              ImGui::TextColored(ImVec4(1.f, 0.75f, 0.3f, 1.f), "%s", g_AddWhy.c_str());
            ImGui::TextDisabled("%s", page.Under.c_str());
            ImGui::PopTextWrapPos();
          }
        }
        // (one size for every tab: as high as its longest, or the display, so a tab or a list read moves nothing)
        float oneLine = ImGui::GetTextLineHeight(), most = (std::min)(ImGui::GetTextLineHeightWithSpacing() * 6.f +
          ImGui::GetFrameHeightWithSpacing() * 3.f + font * 16.f + oneLine * 5.f, io.DisplaySize.y - oneLine -
          (style.DisplaySafeAreaPadding.y + style.WindowPadding.y) * 2.f);
        float left = most - (ImGui::GetCursorScreenPos().y - ImGui::GetWindowPos().y - ImGui::GetCursorStartPos().y);
        if (left > 0.f)
          ImGui::Dummy(ImVec2(font * 26.f, left));
        // (a pick in a boxed list doesn't close the popup by itself: its box isn't the popup's own window)
        if (picked)
          ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }
    if (g_PropsAsked)
    {
      ImGui::OpenPopup("##TlAnimProps");
      g_PropsAsked = false;
      g_PropsStepped = false;
    }
    if (BeginOwn("##TlAnimProps"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = AnimRowFor(g_PropsHeld);
      int index = row ? SpecIndex(row->Sections, g_PropsId) : -1;
      if (index < 0)
        ImGui::CloseCurrentPopup();
      else
      {
        pose_editor::AnimSpec spec = row->Sections[(size_t)index];
        anim_sections::Section& s = spec.S;
        bool changed = false;
        ImGui::Text("%s", spec.Name.c_str());
        if (spec.HasClip)
          ImGui::TextDisabled("Its clip: %.2f s long%s", spec.ClipLength, spec.FromGame ? ", one of the game's own" :
            "");
        else
          ImGui::TextDisabled("Its clip: not read%s", spec.FromGame ? " (one of the game's own)" : "");
        if (!spec.Usable)
        {
          ImGui::PushTextWrapPos(font * 24.f);
          ImGui::TextColored(ImVec4(1.f, 0.4f, 0.4f, 1.f), spec.HasClip ? "It doesn't fit this skeleton: %s" :
            "Not played: %s", spec.Why.c_str());
          ImGui::PopTextWrapPos();
        }
        ImGui::PushItemWidth(font * 8.f);
        // (a typed number applies with Enter, not each key: a half-typed one isn't clamped into the others; the review
        // of 2c.1. Its - and + apply at once)
        ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
        // (from a lane, that lane's values alone)
        int only = g_PropsOnly > Lane_Row && g_PropsOnly < Lane_Count ? g_PropsOnly : (int)Lane_Row;
        bool all = only == Lane_Row;
        if (all)
        {
          changed |= ImGui::InputDouble("Start (track s)", &s.Start, 0.1, 1.0, "%.3f", enter);
          changed |= ImGui::InputDouble("Length (track s)", &s.Length, 0.1, 1.0, "%.3f", enter);
          changed |= ImGui::InputDouble("Start offset (clip s)", &s.ClipFrom, 0.1, 1.0, "%.3f", enter);
          changed |= ImGui::InputDouble("End offset (clip s)", &s.ClipTo, 0.1, 1.0, "%.3f", enter);
          changed |= ImGui::InputDouble("First run starts at (clip s in)", &s.Phase, 0.1, 1.0, "%.3f", enter);
        }
        if (all || only == Lane_Rate)
        {
          changed |= ImGui::InputDouble("Play rate", &s.Rate, 0.05, 0.25, "%.3f", enter);
          changed |= ImGui::Checkbox("Reverse", &s.Reverse);
        }
        if (all || only == Lane_Weight)
        {
          float weight = (float)s.Weight;
          if (ImGui::SliderFloat("Weight", &weight, 0.f, 1.f, "%.2f"))
          {
            s.Weight = weight;
            changed = true;
          }
          Tip("Below 1 it blends with what's under it (the pose taken, or the last frame of a section "
            "before it that holds it).");
        }
        if (all || only == Lane_Eases)
        {
          changed |= ImGui::Checkbox("Ease in: Auto (its crossfade)", &s.AutoEaseIn);
          if (!s.AutoEaseIn)
            changed |= ImGui::InputDouble("Ease in (s)", &s.EaseIn, 0.05, 0.25, "%.3f", enter);
          changed |= ImGui::Checkbox("Ease out: Auto (its crossfade)", &s.AutoEaseOut);
          if (!s.AutoEaseOut)
            changed |= ImGui::InputDouble("Ease out (s)", &s.EaseOut, 0.05, 0.25, "%.3f", enter);
          const char* shapes[] = { "Linear", "Smooth", "Sine" };
          changed |= ImGui::Combo("Ease shape", &s.EaseShape, shapes, 3);
        }
        if (all || only == Lane_Travel)
        {
          const char* hips[] = { "Stay in place (only up and down)", "Follow the clip's travel" };
          changed |= ImGui::Combo("Hips", &spec.Hips, hips, 2);
          Tip("Its travel (the Travel lane): the hips stay in place, going only up and down, or follow "
            "the clip's travel across the ground. Either way it starts where the section before it left her, facing "
            "the way she faced then.");
        }
        if (all)
        {
          const char* finished[] = { "Hold its last frame", "Back to the pose" };
          changed |= ImGui::Combo("When finished", &s.Finished, finished, 2);
          Tip("For an end with no ease out. With one (set, or Auto into a crossfade) it fades to what's "
            "under it: an earlier section's held frame, or the pose taken.");
        }
        ImGui::PopItemWidth();
        if (!all && ImGui::SmallButton("All its properties###TlPropsAll"))
        {
          // (opened again, so they're placed whole)
          g_PropsOnly = Lane_Row;
          g_PropsAsked = true;
          ImGui::CloseCurrentPopup();
        }
        if (changed)
        {
          std::vector<pose_editor::AnimSpec> next = row->Sections;
          next[(size_t)index] = spec;
          // (a held widget's further changes go in its step only while the row is as that step left it: its own
          // revision, not the row's as read this frame; the review of 2c.1)
          unsigned revision = g_PropsStepped ? g_PropsRevision : row->Revision;
          unsigned serial = 0;
          if (pose_editor::SetAnimSections(g_PropsHeld, revision, next, !g_PropsStepped, &serial))
          {
            SecMade(serial, "Change a section's properties");
            g_PropsStepped = true;
            g_PropsRevision = revision;
          }
          else
          {
            Say("The Animation row changed just then (the Pose window, or a clip read for it): nothing was done.");
            g_PropsStepped = false;
          }
        }
        // (nothing held: the next change is a step of its own; a checkbox's click changes it as it's let go)
        if (!ImGui::IsAnyItemActive())
          g_PropsStepped = false;
      }
      ImGui::EndPopup();
    }

    // ---- A Voices row's menus. Each closes when its row (or section) is gone
    if (g_VoiceMenuAsked)
    {
      ImGui::OpenPopup("##TlVoiceMenu");
      g_VoiceMenuAsked = false;
    }
    if (BeginOwn("##TlVoiceMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = VoiceRowFor(g_VoiceMenuHeld);
      int index = row && g_VoiceMenuId != 0 ? VoiceIndex(row->Voices, g_VoiceMenuId) : -1;
      if (!row || (g_VoiceMenuId != 0 && index < 0))
        ImGui::CloseCurrentPopup();
      else
      {
        if (index >= 0)
        {
          pose_editor::VoiceSpec const& spec = row->Voices[(size_t)index];
          ImGui::Text("%s", spec.File.c_str());
          ImGui::Separator();
          if (ImGui::MenuItem("Properties..."))
          {
            g_VoicePropsAsked = true;
            g_VoicePropsHeld = g_VoiceMenuHeld;
            g_VoicePropsId = g_VoiceMenuId;
          }
          if (!(spec.SoundLength > 0.0) && !spec.Reading && ImGui::MenuItem("Read it again"))
          {
            std::string said;
            bool read = pose_editor::VoiceReadAgain(g_VoiceMenuHeld, g_VoiceMenuId, said);
            if (!said.empty())
              (read ? Done : Say)(said);
          }
          ImGui::Separator();
          if (ImGui::MenuItem(g_SecPicks.size() > 1 ? "Delete the picked sections" : "Delete"))
            DeletePicked();
          ImGui::Separator();
        }
        else
        {
          ImGui::Text("%s", row->Name.c_str());
          ImGui::Separator();
        }
        if (ImGui::MenuItem("Add a voice at the playhead..."))
        {
          g_AddAsked = true;
          g_AddHeld = g_VoiceMenuHeld;
          g_AddTab = 2;
        }
        if (ImGui::MenuItem(row->On ? "Turn this row off" : "Turn this row on"))
        {
          bool on = !row->On;
          if (pose_editor::SetVoiceRowOn(g_VoiceMenuHeld, on))
            Done(row->Name + (on ? " is on." : " is off: no section plays (its sections stay; the Voice tab's own "
              "voice plays as with none)."));
        }
      }
      ImGui::EndPopup();
    }
    // A voice section's Properties: its times, its sound and mouth, its feeling and living face (as the Pose window's
    // Voice tab sets them); a held widget's changes one Undo step
    if (g_VoicePropsAsked)
    {
      ImGui::OpenPopup("##TlVoiceProps");
      g_VoicePropsAsked = false;
      g_VoicePropsStepped = false;
    }
    if (BeginOwn("##TlVoiceProps"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      pose_editor::TimelineRow const* row = VoiceRowFor(g_VoicePropsHeld);
      int index = row ? VoiceIndex(row->Voices, g_VoicePropsId) : -1;
      if (index < 0)
        ImGui::CloseCurrentPopup();
      else
      {
        if (g_VoiceKinds.Feelings.empty())
          pose_editor::VoiceKindsOf(g_VoiceKinds);
        pose_editor::VoiceSpec spec = row->Voices[(size_t)index];
        bool read = spec.SoundLength > 0.0;
        bool changed = false;
        ImGui::Text("%s", spec.File.c_str());
        if (read)
          ImGui::TextDisabled("Its sound: %.2f s long%s", spec.SoundLength, spec.Live ? " (playing now)" : "");
        else if (spec.Reading)
          ImGui::TextDisabled("Its file is being read.");
        else
        {
          ImGui::PushTextWrapPos(font * 24.f);
          ImGui::TextColored(ImVec4(1.f, 0.4f, 0.4f, 1.f), "It couldn't be read: %s", spec.Why.c_str());
          ImGui::PopTextWrapPos();
        }
        ImGui::PushItemWidth(font * 8.f);
        // (a typed number applies with Enter; its - and + at once)
        ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
        changed |= ImGui::InputDouble("Start (track s)", &spec.Start, 0.1, 1.0, "%.3f", enter);
        if (read)
        {
          changed |= ImGui::InputDouble("Begins in its sound at (s)", &spec.In, 0.1, 1.0, "%.3f", enter);
          Tip("Its sound's start trimmed off: it plays from this far in.");
          changed |= ImGui::InputDouble("Length (s)", &spec.Length, 0.1, 1.0, "%.3f", enter);
          Tip("How long it plays: at most its sound's length less where it begins.");
        }
        ImGui::PopItemWidth();
        ImGui::Separator();
        ImGui::PushItemWidth(font * 10.f);
        changed |= ImGui::Checkbox("The sound is heard", &spec.Heard);
        Tip("Off: only the face moves with it.");
        changed |= ImGui::SliderFloat("Volume", &spec.Volume, 0.f, 2.f, "%.2f");
        changed |= ImGui::SliderFloat("Mouth opening", &spec.Jaw, 0.f, 2.f, "%.2f");
        Tip("How far the jaw opens with the voice (1: about 9 degrees on the loudest open vowels).");
        changed |= ImGui::SliderFloat("Lip shapes", &spec.Lips, 0.f, 2.f, "%.2f");
        Tip("How much the lips and the mouth's corners take the shapes heard in the sound (0: only the "
          "jaw moves).");
        changed |= ImGui::SliderFloat("Lip closing", &spec.Closure, 0.f, 2.f, "%.2f");
        Tip("How much the mouth shuts where a p, b or m is heard (0: left out).");
        changed |= ImGui::SliderFloat("Mouth smoothing", &spec.Smoothing, 0.f, 2.f, "%.2f");
        Tip("How smoothly the mouth goes from one shape to the next (0: quicker and harder; 2: softer).");
        changed |= ImGui::SliderFloat("Mouth ahead by (s)", &spec.Lead, -g_VoiceKinds.MaxLead, g_VoiceKinds.MaxLead,
          "%.2f");
        Tip("The mouth moves this much before its sound is heard.");
        ImGui::Separator();
        // Its feeling: picked, or read from the voice
        std::vector<char const*> feelings(1, "None");
        for (std::string const& name : g_VoiceKinds.Feelings)
          feelings.push_back(name.c_str());
        int feel = spec.Feel >= 0 && spec.Feel < (int)g_VoiceKinds.Feelings.size() ? spec.Feel + 1 : 0;
        int feelWas = feel;
        // (ImGui 1.61's Combo answers true on a click on the item already picked: only a new one counts)
        if (ImGui::Combo("Feeling", &feel, feelings.data(), (int)feelings.size()) && feel != feelWas)
        {
          spec.Feel = feel - 1;
          changed = true;
        }
        if (!spec.HasFace)
        {
          ImGui::PushTextWrapPos(font * 24.f);
          ImGui::TextColored(ImVec4(1.f, 0.75f, 0.3f, 1.f), "This character has no face a feeling can be laid on: only "
            "its mouth moves.");
          ImGui::PopTextWrapPos();
        }
        else
        {
          changed |= ImGui::Checkbox("From the voice", &spec.FeelAuto);
          Tip("Its feeling read from the voice itself, as the Pose window's Voice tab > From the voice "
            "reads it.");
          if (spec.FeelAuto)
            changed |= ImGui::SliderFloat("Sureness needed", &spec.FeelSure, g_VoiceKinds.SureLeast,
              g_VoiceKinds.SureMost, "%.2f");
          if (spec.Feel >= 0 || spec.FeelAuto)
          {
            changed |= ImGui::SliderFloat("Strength", &spec.FeelStrength, 0.f, 2.f, "%.2f");
            changed |= ImGui::SliderFloat("Follows the voice", &spec.FeelFollow, 0.f, 1.f, "%.2f");
            changed |= ImGui::SliderFloat("Smile comes and goes", &spec.FeelComes, 0.f, 1.f, "%.2f");
            changed |= ImGui::SliderFloat("Uneven", &spec.FeelUneven, 0.f, 0.3f, "%.2f");
            if (spec.FeelUneven > 0.f)
              changed |= ImGui::Checkbox("Its left stronger", &spec.FeelLeftStronger);
          }
        }
        ImGui::Separator();
        changed |= ImGui::Checkbox("A living face", &spec.Life);
        Tip("The eyes, blinks, brows, breathing and the head moving with the voice.");
        if (spec.Life)
        {
          changed |= ImGui::SliderFloat("Blinks", &spec.Blinks, 0.f, 1.f, "%.2f");
          changed |= ImGui::SliderFloat("Brows", &spec.Brows, 0.f, 2.f, "%.2f");
          changed |= ImGui::SliderFloat("Head", &spec.Head, 0.f, 2.f, "%.2f");
          changed |= ImGui::SliderFloat("Eyes", &spec.Eyes, 0.f, 1.f, "%.2f");
          changed |= ImGui::SliderFloat("Looks away", &spec.LookAway, 0.f, 2.f, "%.2f");
          changed |= ImGui::Checkbox("Eyes hold their target", &spec.HoldGaze);
          changed |= ImGui::SliderInt("Take", &spec.Take, 1, 99);
        }
        ImGui::PopItemWidth();
        if (changed)
        {
          std::vector<pose_editor::VoiceSpec> next = row->Voices;
          next[(size_t)index] = spec;
          // (a held widget's further changes go in its step only while the row is as that step left it)
          unsigned revision = g_VoicePropsStepped ? g_VoicePropsRevision : row->Revision;
          unsigned serial = 0;
          if (pose_editor::SetVoiceSections(g_VoicePropsHeld, revision, next, !g_VoicePropsStepped, &serial))
          {
            SecMade(serial, "Change a voice's properties");
            g_VoicePropsStepped = true;
            g_VoicePropsRevision = revision;
          }
          else
          {
            Say("The Voices row changed just then (the Pose window's Voice tab, or a file read for it): nothing was "
              "done.");
            g_VoicePropsStepped = false;
          }
        }
        if (!ImGui::IsAnyItemActive())
          g_VoicePropsStepped = false;
      }
      ImGui::EndPopup();
    }

    // ---- A look section's menu, or the Looks row's: closed when the row changes under it
    if (g_LookMenuAsked)
    {
      ImGui::OpenPopup("##TlLookMenu");
      g_LookMenuAsked = false;
    }
    if (BeginOwn("##TlLookMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      std::vector<looks::Section> const& ls = v.Looks.Sections;
      int k = g_LookMenu;
      if (!v.Looks.Row || !SameLooks(v.Looks, g_LookMenuLooks) || k >= (int)ls.size())
        ImGui::CloseCurrentPopup();
      else
      {
        bool can = !v.Playing;
        if (!can)
          ImGui::TextDisabled("Stop the track to change the looks.");
        if (k >= 0)
        {
          looks::Section const& s = ls[(size_t)k];
          char from[48], to[48];
          TimeText(s.Start, from, sizeof(from));
          TimeText(looks::End(s), to, sizeof(to));
          ImGui::Text("Look section %d: %s to %s", k + 1, from, to);
          ImGui::TextDisabled("%s", LookName(s).c_str());
          ImGui::Separator();
          if (ImGui::MenuItem("Properties...###TlLookPropsItem", nullptr, false, can) && can)
            OpenLookProps(v.Looks, k);
          // (where it's at full strength, 0.1 s in from its ends: each part keeps its own ease, so nothing changes; its
          // second part on a layer right above it, under the same layers)
          double end = (double)looks::End(s);
          bool inside = now >= (double)s.Start + (std::max)((double)s.EaseIn, (double)looks::MinLength) &&
            now <= end - (std::max)((double)s.EaseOut, (double)looks::MinLength);
          bool room = (int)ls.size() < looks::MaxSections;
          bool canSplit = inside && room && can;
          char const* splitLabel = !inside ? "Split at the playhead (only where it's at full strength)###TlLookSplit" :
            !room ? "Split at the playhead (1000 sections at most)###TlLookSplit" : "Split at the playhead###TlLookSplit";
          if (ImGui::MenuItem(splitLabel, nullptr, false, canSplit) && canSplit)
          {
            TrackPlayer::LooksState next = v.Looks;
            looks::Section first = s, second = s;
            float at = (float)now;
            first.Length = at - s.Start;
            first.EaseOut = 0.f;
            second.Start = at;
            second.Length = looks::End(s) - at;
            second.EaseIn = 0.f;
            looks::SanitizeSection(first);
            looks::SanitizeSection(second);
            next.Sections[(size_t)k] = first;
            next.Sections.insert(next.Sections.begin() + k + 1, second);
            if (SetLooksNow(v.Looks, next, "Split a look section"))
              Done("Split look section " + std::to_string(k + 1) + " at the playhead: its second part is on a layer "
                "right above it; each part's Properties change it alone.");
          }
          // (the upper layer wins where looks overlap: a swap with the layer above or under it)
          bool canUp = can && k + 1 < (int)ls.size(), canDown = can && k > 0;
          if (ImGui::MenuItem("Move up a layer###TlLookUp", nullptr, false, canUp) && canUp)
          {
            TrackPlayer::LooksState next = v.Looks;
            std::swap(next.Sections[(size_t)k], next.Sections[(size_t)k + 1]);
            if (SetLooksNow(v.Looks, next, "Move a look up a layer"))
              Done("Moved the look up a layer: it wins over the one now under it.");
          }
          if (ImGui::MenuItem("Move down a layer###TlLookDown", nullptr, false, canDown) && canDown)
          {
            TrackPlayer::LooksState next = v.Looks;
            std::swap(next.Sections[(size_t)k], next.Sections[(size_t)k - 1]);
            if (SetLooksNow(v.Looks, next, "Move a look down a layer"))
              Done("Moved the look down a layer: the one now above it wins over it.");
          }
          if (ImGui::MenuItem("Delete###TlLookDelete", nullptr, false, can) && can)
          {
            TrackPlayer::LooksState next = v.Looks;
            next.Sections.erase(next.Sections.begin() + k);
            if (SetLooksNow(v.Looks, next, "Delete a look section"))
              Done("Deleted look section " + std::to_string(k + 1) + ".");
          }
          ImGui::Separator();
        }
        else
        {
          ImGui::Text("Looks");
          ImGui::Separator();
        }
        if (ImGui::MenuItem("Add a section at the playhead###TlLookAddItem", nullptr, false, can) && can)
          AddLookAt(v.Looks, now);
        if (ImGui::MenuItem(v.Looks.On ? "Turn the looks off###TlLookOn" : "Turn the looks on###TlLookOn", nullptr, false,
            can) && can)
        {
          TrackPlayer::LooksState next = v.Looks;
          next.On = !next.On;
          if (SetLooksNow(v.Looks, next, next.On ? "Turn the looks on" : "Turn the looks off"))
            Done(next.On ? "The looks are on." : "The looks are off: the VISUALS effects are as set there.");
        }
        if (ImGui::MenuItem("Remove the Looks row###TlLookRemove", nullptr, false, can) && can)
        {
          if (SetLooksNow(v.Looks, TrackPlayer::LooksState(), "Remove the Looks row"))
            Done("Removed the Looks row: the toolbar's Undo puts it back, with its sections (until a camera is deleted: "
              "that clears Undo).");
        }
      }
      ImGui::EndPopup();
    }

    // ---- A look section's Properties (a held value previewed, set as one step when let go)
    if (g_LookPropsAsked)
    {
      ImGui::OpenPopup("##TlLookProps");
      g_LookPropsAsked = false;
    }
    if (BeginOwn("##TlLookProps"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
      int k = g_LookProps;
      bool fresh = ImGui::GetFrameCount() == g_LookPropsFrame;   // (the row read at the frame's start is older)
      if ((!fresh && !SameLooks(v.Looks, g_LookPropsSeen)) || k < 0 || k >= (int)g_LookPropsNow.Sections.size())
      {
        PreviewLooks(nullptr);
        g_LookProps = -1;
        ImGui::CloseCurrentPopup();
      }
      else
      {
        looks::Section& s = g_LookPropsNow.Sections[(size_t)k];
        char from[48], to[48];
        TimeText(s.Start, from, sizeof(from));
        TimeText(looks::End(s), to, sizeof(to));
        ImGui::Text("Look section %d: %s to %s", k + 1, from, to);
        if (v.Playing)
        {
          ImGui::TextDisabled("%s", LookName(s).c_str());
          ImGui::TextDisabled("Stop the track to change the looks.");
        }
        else
        {
          ImGui::PushItemWidth(font * 8.f);
          ImGuiInputTextFlags enter = ImGuiInputTextFlags_EnterReturnsTrue;
          ImGui::InputFloat("Start (s)", &s.Start, 0.1f, 1.f, 3, enter);
          ImGui::InputFloat("Length (s)", &s.Length, 0.1f, 1.f, 3, enter);
          ImGui::InputFloat("Ease in (s)", &s.EaseIn, 0.05f, 0.25f, 3, enter);
          Tip("How long it takes to come in, smoothly, from nothing to its weight.");
          ImGui::InputFloat("Ease out (s)", &s.EaseOut, 0.05f, 0.25f, 3, enter);
          ImGui::SliderFloat("Weight", &s.Weight, 0.f, 1.f, "%.2f");
          Tip("How much of its values it gives: 1 all of them; below 1 it blends with what's under it "
            "(VISUALS' values, or an earlier section's).");
          ImGui::PopItemWidth();
          ImGui::Separator();
          ImGui::TextDisabled("The effects it changes (the others as VISUALS sets them):");
          ImGui::BeginChild("##TlLookFx", ImVec2(font * 26.f, font * 17.f), false,
            ImGuiWindowFlags_HorizontalScrollbar);
          int addEffect = -1, dropEffect = -1, addField = -1, dropField = -1;
          for (int e = 0; e < looks::EffectCount; ++e)
          {
            looks::Effect const& effect = looks::Effects[e];
            bool has = looks::ChangesEffect(s, e), tick = has;
            // (the fog only on a section that has it: to untick)
            if (e == looks::EffFog && !has)
              continue;
            ImGui::PushID(e);
            if (ImGui::Checkbox(effect.Label, &tick))
              (tick ? addEffect : dropEffect) = e;
            Tip(effect.Tip);
            if (has)
            {
              ImGui::Indent();
              ImGui::PushItemWidth(font * 12.f);
              for (int f = 0; f < looks::FieldCount; ++f)
              {
                if (looks::Fields[f].Effect != e)
                  continue;
                ImGui::PushID(f);
                int at = -1;
                for (size_t i = 0; i < s.Values.size(); ++i)
                  if (s.Values[i].Field == f)
                    at = (int)i;
                bool use = at >= 0;
                if (ImGui::Checkbox("##TlLookUse", &use))
                  (use ? addField : dropField) = f;
                ImGui::SameLine();
                if (at >= 0)
                  LookValueWidget(s.Values[(size_t)at]);
                else
                  ImGui::TextDisabled("%s (as VISUALS sets it)", looks::Fields[f].Label);
                ImGui::PopID();
              }
              ImGui::PopItemWidth();
              if (effect.Block == looks::BlockState)
              {
                if (ImGui::SmallButton("Take from VISUALS now"))
                  for (looks::Value& value : s.Values)
                    if (looks::Fields[value.Field].Effect == e)
                      LookValueNow(value.Field, value.V);
                Tip("Its values as VISUALS sets them now (under the looks); with the effect off there, its "
                  "defaults.");
              }
              ImGui::Unindent();
            }
            ImGui::PopID();
          }
          ImGui::EndChild();
          // (ticked: VISUALS' value now, motion blur's and an off effect's their defaults; unticked: as VISUALS sets it)
          auto addValue = [&](int f)
          {
            looks::Value value;
            value.Field = f;
            LookValueNow(f, value.V);
            auto at = std::lower_bound(s.Values.begin(), s.Values.end(), f, [](looks::Value const& x, int field)
              { return x.Field < field; });
            if (at == s.Values.end() || at->Field != f)
              s.Values.insert(at, value);
          };
          auto dropValues = [&](int effect, int field)
          {
            s.Values.erase(std::remove_if(s.Values.begin(), s.Values.end(), [&](looks::Value const& x)
              { return x.Field == field || looks::Fields[x.Field].Effect == effect; }), s.Values.end());
          };
          if (addEffect >= 0)
            for (int f = 0; f < looks::FieldCount; ++f)
              if (looks::Fields[f].Effect == addEffect)
                addValue(f);
          if (dropEffect >= 0)
            dropValues(dropEffect, -1);
          if (addField >= 0)
            addValue(addField);
          if (dropField >= 0)
            dropValues(-1, dropField);
          if (!ImGui::IsAnyItemActive())
            SetLookProps();
          else if (!SameLooks(g_LookPropsNow, g_LookPropsSeen))
            PreviewLooks(&g_LookPropsNow);
        }
      }
      ImGui::EndPopup();
    }
    else if (g_LookProps >= 0)
    {
      // (closed with an edit not yet set, a value typed into a drag box: set as left)
      SetLookProps();
      g_LookProps = -1;
    }

    // ---- A light key's menu, or its row's: closed when the lights change under it
    if (g_LightMenuAsked)
    {
      ImGui::OpenPopup("##TlLightMenu");
      g_LightMenuAsked = false;
    }
    if (BeginOwn("##TlLightMenu"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered();
      int i = g_LightMenu, k = g_LightMenuKey;
      if (!SameLightsState(v.Lights, g_LightMenuSeen) || i < 0 || i >= (int)v.Lights.Lights.size() ||
        k >= (int)v.Lights.Lights[(size_t)i].Keys.size())
        ImGui::CloseCurrentPopup();
      else
      {
        tl_lights::Light const& l = v.Lights.Lights[(size_t)i];
        bool can = !v.Playing;
        if (!can)
          ImGui::TextDisabled("Stop the track to change the lights.");
        if (k >= 0)
        {
          tl_lights::Key const& key = l.Keys[(size_t)k];
          char at[48];
          TimeText(key.Time, at, sizeof(at));
          ImGui::Text("%s, key %d at %s", LightName(l).c_str(), k + 1, at);
          ImGui::Separator();
          if (ImGui::MenuItem("Properties...###TlLightPropsItem", nullptr, false, can) && can)
            OpenLightProps(v.Lights, i, k);
          if (ImGui::MenuItem("Eased to the next key###TlLightEase", nullptr, key.Ease, can) && can)
          {
            TrackPlayer::LightsState next = v.Lights;
            next.Lights[(size_t)i].Keys[(size_t)k].Ease = !key.Ease;
            SetLightsNow(v.Lights, next, (std::string(key.Ease ? "A " : "Ease a ") + LightWord(l) + (key.Ease ?
              " key at an even pace" : " key")).c_str());
          }
          Tip((std::string("Ticked: from this key to the next the ") + LightWord(l) + " changes slowly at both ends; "
            "else at an even pace.").c_str());
          bool canDelete = can && l.Keys.size() > 1;
          std::string deleteItem = l.Keys.size() > 1 ? std::string("Delete the key###TlLightDeleteKey") :
            std::string("Delete the key (its only one: remove the ") + LightWord(l) + ")###TlLightDeleteKey";
          if (ImGui::MenuItem(deleteItem.c_str(), nullptr, false, canDelete) && canDelete)
          {
            TrackPlayer::LightsState next = v.Lights;
            std::vector<tl_lights::Key>& keys = next.Lights[(size_t)i].Keys;
            keys.erase(keys.begin() + k);
            if (SetLightsNow(v.Lights, next, (std::string("Delete a ") + LightWord(l) + " key").c_str()))
              Done("Deleted key " + std::to_string(k + 1) + " of " + LightName(l) + ".");
          }
          ImGui::Separator();
        }
        else
        {
          ImGui::Text("%s", LightName(l).c_str());
          ImGui::Separator();
        }
        if (ImGui::MenuItem("Add a key at the playhead###TlLightAddKey", nullptr, false, can) && can)
          AddLightKey(v.Lights, i, now);
        if (ImGui::MenuItem(l.On ? "Turn it off###TlLightOn" : "Turn it on###TlLightOn", nullptr, false, can) && can)
        {
          TrackPlayer::LightsState next = v.Lights;
          next.Lights[(size_t)i].On = !l.On;
          SetLightsNow(v.Lights, next, (std::string("Turn a ") + LightWord(l) + (l.On ? " off" : " on")).c_str());
        }
        if (ImGui::MenuItem(LightLanesOpen(l.Uid) ? "Hide its lanes###TlLightLanes" : "Show its lanes###TlLightLanes"))
        {
          auto at = std::find(g_LightLanesOpen.begin(), g_LightLanesOpen.end(), l.Uid);
          if (at != g_LightLanesOpen.end())
            g_LightLanesOpen.erase(at);
          else
            g_LightLanesOpen.push_back(l.Uid);
        }
        bool fog = l.Type == tl_lights::Fog;
        if (ImGui::MenuItem(fog ? "Remove the fog###TlLightRemove" : "Remove the light###TlLightRemove", nullptr, false,
            can) && can)
        {
          TrackPlayer::LightsState next = v.Lights;
          next.Lights.erase(next.Lights.begin() + i);
          if (SetLightsNow(v.Lights, next, fog ? "Remove the height fog" : "Remove a light"))
            Done("Removed " + (fog ? std::string("the height fog") : LightName(l)) + ": the toolbar's Undo puts it back "
              "(until a camera is deleted: that clears "
              "Undo).");
        }
      }
      ImGui::EndPopup();
    }

    // ---- A light key's Properties: a value held is previewed, set as one step when let go
    if (g_LightPropsAsked)
    {
      ImGui::OpenPopup("##TlLightProps");
      g_LightPropsAsked = false;
    }
    if (BeginOwn("##TlLightProps"))
    {
      ownPopupHovered = ownPopupHovered || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
      int i = g_LightProps, k = g_LightPropsKey;
      bool fresh = ImGui::GetFrameCount() == g_LightPropsFrame;   // (the lights read at the frame's start are older)
      if ((!fresh && !SameLightsState(v.Lights, g_LightPropsSeen)) || i < 0 || i >= (int)g_LightPropsNow.Lights.size() ||
        k < 0 || k >= (int)g_LightPropsNow.Lights[(size_t)i].Keys.size())
      {
        PreviewLights(nullptr);
        g_LightProps = -1;
        ImGui::CloseCurrentPopup();
      }
      else
      {
        tl_lights::Light& l = g_LightPropsNow.Lights[(size_t)i];
        tl_lights::Key& key = l.Keys[(size_t)k];
        tl_lights::State& s = key.S;
        bool spot = l.Type == tl_lights::Spot;
        char at[48];
        TimeText(key.Time, at, sizeof(at));
        ImGui::Text("%s, key %d of %d at %s", LightName(l).c_str(), k + 1, (int)l.Keys.size(), at);
        if (v.Playing)
          ImGui::TextDisabled("Stop the track to change the lights.");
        else
        {
          ImGui::PushItemWidth(font * 10.f);
          ImGui::InputFloat("Time (s)", &key.Time, 0.1f, 1.f, 3, ImGuiInputTextFlags_EnterReturnsTrue);
          ImGui::Checkbox("Eased to the next key", &key.Ease);
          Tip((std::string("Ticked: from this key to the next the ") + LightWord(l) + " changes slowly at both ends; "
            "else at an even pace.").c_str());
          ImGui::Separator();
          if (l.Type == tl_lights::Fog)
            FogProps(s, v.CameraOn);
          else
          {
            ImGui::Checkbox("On", &s.On);
            Tip("Off: dark from this key to the next.");
            ImGui::SameLine();
            ImGui::Checkbox("Shadows", &s.Shadows);
            Tip("It casts shadows (each costs frame time).");
            ImGui::SameLine();
            ImGui::Checkbox("Show its shape", &s.Shape);
            Tip("Its ball or disc seen glowing (its Size), as the game's emissive lamps.");
            bool byKelvin = s.Kelvin > 0;
            if (ImGui::Checkbox("By temperature", &byKelvin))
            {
              if (byKelvin)
                s.Kelvin = 2700;
              else
              {
                LightManager::ColorOfTemperature(s.Kelvin, s.Color);
                s.Kelvin = 0;
              }
            }
            Tip("Its colour from a temperature (2700 K a warm bulb, 6500 K daylight), else picked.");
            if (s.Kelvin > 0)
              ImGui::SliderInt("Temperature (K)", &s.Kelvin, tl_lights::MinKelvin, tl_lights::MaxKelvin);
            else
              ImGui::ColorEdit3("Color", s.Color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR |
                ImGuiColorEditFlags_NoTooltip);
            ImGui::SliderFloat("Brightness (lm)", &s.Lumens, 0.f, 100000.f, "%.0f", 4.f);
            Tip("Lumens: all the light it gives (a household bulb is about 800). Ctrl+click to type more; "
              "daylight takes tens of thousands to show.");
            ImGui::SliderFloat("Light radius (m)", &s.Radius, tl_lights::MinRadius, 100.f, "%.2f", 3.f);
            Tip("How far it reaches.");
            ImGui::SliderFloat("Size (m)", &s.Size, 0.f, tl_lights::MaxSize, "%.2f", 2.f);
            Tip(spot ? "Its disc's radius: bigger gives softer highlights and shadows." :
              "Its ball's radius: bigger gives softer highlights and shadows.");
            if (spot)
            {
              ImGui::SliderFloat("Cone (deg)", &s.Cone, tl_lights::MinCone, tl_lights::MaxCone, "%.0f");
              Tip("The whole cone's width.");
              ImGui::SliderFloat("Soft edge", &s.Soft, 0.f, 1.f, "%.2f");
              Tip("How much of the cone fades out toward its edge: 0 a hard edge, 1 a fade from the middle.");
            }
            ImGui::SliderFloat("Shadow strength", &s.Shadow, 0.f, 1.f, "%.2f");
            Tip("How dark its shadows are, with Shadows ticked.");
            ImGui::Separator();
            ImGui::DragFloat3("Place", s.Place, 0.01f, -tl_lights::MaxPlace, tl_lights::MaxPlace, "%.2f");
            float place[3], aim[3];
            bool cameraOn = v.CameraOn;
            if (button("To the camera###TlLightToCam", cameraOn, cameraOn ? "Puts it where the camera is." :
                "Turn the camera on first.", "Turn the camera on first.") && CameraView(place, aim))
              std::memcpy(s.Place, place, sizeof(place));
            ImGui::SameLine();
            if (button("In front of the camera###TlLightAhead", cameraOn, cameraOn ?
                "Puts it 2 m in front of the camera." : "Turn the camera on first.", "Turn the camera on first.") &&
              CameraView(place, aim))
              for (int c = 0; c < 3; ++c)
                s.Place[c] = place[c] + aim[c] * 2.f;
            if (spot)
            {
              float turn = 0.f, tilt = 0.f;
              tl_lights::TurnTiltOf(s.Aim, turn, tilt);
              // (no ends: past 180 it goes on from -180)
              bool aimed = ImGui::DragFloat("Turn (deg)", &turn, 0.5f, 0.f, 0.f, "%.1f");
              turn = tl_lights::WrapTurn(turn);
              Tip("Where it shines, round: 0 along the world's -z.");
              aimed = ImGui::DragFloat("Tilt (deg)", &tilt, 0.5f, -90.f, 90.f, "%.1f") || aimed;
              Tip("Up (more) or down (less) from level.");
              if (aimed)
                tl_lights::AimOf(turn, tilt, s.Aim);
              if (button("Aim like the camera###TlLightAim", cameraOn, cameraOn ? "It shines where the camera looks." :
                  "Turn the camera on first.", "Turn the camera on first.") && CameraView(place, aim))
                std::memcpy(s.Aim, aim, sizeof(aim));
            }
          }
          ImGui::PopItemWidth();
          if (!ImGui::IsAnyItemActive())
            SetLightProps();
          else if (!SameLightsState(g_LightPropsNow, g_LightPropsSeen))
            PreviewLights(&g_LightPropsNow);
        }
      }
      ImGui::EndPopup();
    }
    else if (g_LightProps >= 0)
    {
      // (closed with an edit not yet set: set as left)
      SetLightProps();
      g_LightProps = -1;
    }

    // (1a.3) a click outside this window and its own popups lets the track's keys go, at once (the hold's stamp
    // cleared); one on them (the canvas, a keyframe, a button, the menu, the list) holds them again. A click that only
    // closes the menu or the list over this window is on it (blocked by the popup: still this window's)
    // (1a.4) not a click that ended this window's own hold, nor one in the frame it appears (ImGui doesn't know yet
    // that it's under the mouse: the hovered window is the frame before's)
    if ((io.MouseClicked[0] || io.MouseClicked[1]) && holdAtStart == Hold_None && !ImGui::IsWindowAppearing())
      g_KeysLetGo = !(ownPopupHovered || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
        ImGuiHoveredFlags_AllowWhenBlockedByPopup | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem));
    if (g_KeysLetGo)
    {
      g_HoldsKeysAt = 0;
      g_DeleteHeldAt = 0;   // (2c.1.1, its review: let go at once too)
    }

    if (typing)
      ImGui::GetWindowDrawList()->ChannelsMerge();
    // (the field takes the keyboard a frame or two late: no hotkey meanwhile)
    if (g_Typing.On || g_Hold == Hold_Value)
      ImGui::CaptureKeyboardFromApp(true);
    ImGui::End();
  }
}
