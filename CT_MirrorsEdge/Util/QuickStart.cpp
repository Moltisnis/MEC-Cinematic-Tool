#include "QuickStart.h"
#include "Util.h"
#include "../Main.h"
#include <Windows.h>
#include <atomic>
#include <cstring>

// See QuickStart.h. Everything the game is asked to do here is what it does itself: the intro movie is stopped by
// the message the game's own video entities send to stop a video (the UI system then ends it as at its natural
// end, and the loading screen goes on as when the movie ends); the key press is the key event the game's keyboard
// device builds from raw input, given to the same receiver on the same thread. Read offline in the decrypted game
// image (QuickStart_2026-11-22: the notes and tools), reviewed against it
// (every byte check and offset matched); not tried in game yet when written.
namespace
{
  // ---- The game's code and data, as RVAs from its image base ----
  // The client's game context (written once, at its creation 0x14319A180; never freed); its message manager's
  // handle is at + 0x10
  const __int64 ClientContextRva = 0x2401CB0;
  const int ContextManagerOffset = 0x10;
  // MessageManager_registerListener(handle, category, listener, realm): mov rcx, [rcx]; jmp short to its body.
  // It asks the listener its order (vtable slot 1) and ignores a duplicate; the dispatch calls vtable slot 0
  // (listener, message) with no manager lock held.
  const __int64 RegisterListenerRva = 0x2A3AD40;
  const __int64 RegisterBodyRva = 0x2A3AD50;
  // MessageManager_queueMessage(handle, message, delay in s): mov rcx, [rcx]; jmp to its body 0x142A3A4E0. It takes
  // the manager's lock; the client's update dispatches the message and then deletes it (its vtable slot 1, which
  // frees its String too).
  const __int64 PostMessageRva = 0x2A3AD30;
  const __int64 PostBodyRva = 0x2A3A4E0;
  // UINetworkStopVideoMessage's create(arena): 0x50 bytes, category UINetwork, type 0x26298765, its identifier (a
  // String, "No name") at + 0x48. The UI system's listener (registered on the client's manager, 0x14326A98E) finds
  // the slot of that name and ends it with 0x143272AB0, its natural-end stop, whether or not it may be skipped.
  const __int64 StopVideoCreateRva = 0x4661A60;
  const int StopVideoNameOffset = 0x48;
  // The arena the game passes for its own messages (PamServerProgressionInterfaceEntity's restart, 0x143A75317)
  const __int64 MessageArenaRva = 0x2361940;
  // String assign(string, chars, length)
  const __int64 StringAssignRva = 0x2A471F0;
  // The UI system [0x1424157F0] (PamUISystem, vtable 0x141CB63B0): its three video slots of 0x120 bytes at + 0xC0,
  // + 0x1E0 and + 0x300 (slot + 0x10 playing, + 0x20 its identifier, a char*), and the client at + 0x78
  const __int64 UISystemRva = 0x24157F0;
  const __int64 PamUISystemVtableRva = 0x1CB63B0;
  const int VideoSlots[3] = { 0xC0, 0x1E0, 0x300 };
  const int SlotPlayingOffset = 0x10;
  const int SlotNameOffset = 0x20;
  const int UISystemClientOffset = 0x78;
  // The client (vtable 0x141AFE820): its state at + 0x318 (ClientState 12 = Ingame)
  const __int64 ClientVtableRva = 0x1AFE820;
  const int ClientStateOffset = 0x318;
  const int ClientStateIngame = 12;
  // The keyboard device (0x2B8 bytes, vtable 0x141B13B88), kept in the game window's extra memory at 8, where its
  // window procedure 0x14324C100 reads it (GetWindowLongPtrA): + 8 its window, + 0x48 the input receiver (its vtable
  // + 0x90 takes each key event), + 0x2B6 the message mode (0, the default: keys come from raw input), + 0x1B7 the
  // keys' state by scan code (a down does |= 3, an up writes 4; the per-frame update 0x143248B40 copies each to
  // + 0xB8 and then keeps 1 for a held key, 0 after an up)
  const int WindowKeyboardIndex = 8;
  const __int64 KeyboardVtableRva = 0x1B13B88;
  const int KeyboardWindowOffset = 0x08;
  const int KeyboardReceiverOffset = 0x48;
  const int KeyboardMessageModeOffset = 0x2B6;
  const int KeyboardKeysOffset = 0x1B7;
  const int ReceiverKeyEventSlot = 0x90;
  const __int64 KeyboardWndProcRva = 0x324C100;
  // The raw keyboard's key event, built at 0x1437B9D89 from RAWKEYBOARD (the event at that function's rsp + 0x50,
  // + 4 and + 8 zeroed at its start) and given to the receiver at 0x1437B9FE8: + 0 kind 4, + 0x18 1 (a key),
  // + 0x20 VKey, + 0x24 modifiers | 0x8000 (from raw input), + 0x26 down, + 0x28 repeat 0, + 0x2A MakeCode
  // (| 0x80 for an E0 key)
  const __int64 RawKeyEventRva = 0x37B9D89;
  const __int64 KeyEventCallRva = 0x37B9FE8;

  // ---- The messages heard (category, type: djb2-xor hashes of the names, the game's own constants) ----
  const unsigned PamplonaCategory = 0x0DC84585;      // "Pamplona"
  const unsigned GamePausedType = 0xBBC34556;        // PamplonaGamePausedMessage, + 0x48 paused; sent on a change
  const int GamePausedFlagOffset = 0x48;             // only (0x143B16AE0)
  const unsigned RestartGameType = 0x04AEA817;       // PamplonaRestartGameMessage, + 0x30 its String
  const int RestartGameNameOffset = 0x30;
  const unsigned UISystemCategory = 0xF79E5F60;      // "PamUISystem"
  const unsigned IntroMovieDoneType = 0x8C10007D;    // PamUISystemIntroMovieDoneMessage (0x143B15AC9)
  const unsigned UINetworkCategory = 0x89062F07;     // "UINetwork"
  const unsigned PlayVideoType = 0xF573FE19;         // UINetworkPlayVideoMessage, + 0x58 its identifier
  const int PlayVideoNameOffset = 0x58;
  const unsigned StopVideoType = 0x26298765;         // UINetworkStopVideoMessage, + 0x48 its identifier
  const unsigned VideoDoneType = 0xC088313D;         // UINetworkVideoDoneMessage
  const unsigned NetworkCategory = 0xC67D277B;       // "Network"
  const unsigned PlayerSpawnedType = 0xCAB70D78;     // NetworkOnPlayerSpawnedMessage (ctor 0x144663AC0)
  const unsigned NotificationType = 0x8EC13D1D;      // NetworkPamUINotificationMessage (a popup shown)
  const unsigned NotificationAnswerType = 0xE3021E3E; // NetworkPamUINotificationResponseMessage (a popup answered)
  const unsigned AnyRealm = 0xFF;
  const int MessageCategoryOffset = 0x08;
  const int MessageTypeOffset = 0x0C;

  const char IntroMovieName[] = "loadscreen-intro-movie";
  const char NewGameRestart[] = "DeleteProgressionRestartGame";

  // ---- What it does, and its limits ----
  const ULONGLONG UpdateEveryMs = 30;
  const ULONGLONG GiveUpAfterMs = 5 * 60 * 1000;      // from the game's start
  const int MaxIntroStops = 3;
  const ULONGLONG IntroStopEveryMs = 1500;
  const ULONGLONG LoadWaitMs = 120 * 1000;           // the save's level loading, from the client leaving Ingame
  const ULONGLONG ScreenWaitMs = 20 * 1000;          // the continue screen coming, from the level being in
  const ULONGLONG PausedSettleMs = 500;              // the continue screen has been up this long before a key
  const ULONGLONG KeyEveryMs = 1500;                 // between one key's up and the next key
  const ULONGLONG KeyUpLatestMs = 1000;              // a key's up comes once the game took its down, or by then
  struct Key { WORD Vk; WORD Scan; char const* Name; };
  // The keys tried in turn on the continue screen, each once, until the game goes on
  const Key ContinueKeys[] = { { VK_RETURN, 0x1C, "Enter" }, { VK_SPACE, 0x39, "Space" }, { 'E', 0x12, "E" } };
  const int MaxContinuePresses = 6;

  bool g_On = false;
  bool g_Finished = false;
  ULONGLONG g_StartTick = 0;
  ULONGLONG g_LastUpdate = 0;
  int g_CodeKnown = -1;          // -1 not checked yet
  UINT g_KeyMessage = 0;         // the window message the key presses come by (RegisterWindowMessage)

  // ---- The listener (registered on the client's manager, once per category) ----
  struct Listener
  {
    void const* const* VTable;
    unsigned Category;
  };
  void __fastcall OnMessage(Listener* self, unsigned char const* message);
  unsigned __fastcall ListenerOrder(Listener*) { return 100; }
  void const* const g_ListenerVTable[2] = { (void const*)&OnMessage, (void const*)&ListenerOrder };
  Listener g_Listeners[4] = { { g_ListenerVTable, PamplonaCategory }, { g_ListenerVTable, UISystemCategory },
    { g_ListenerVTable, UINetworkCategory }, { g_ListenerVTable, NetworkCategory } };
  __int64 g_RegContext = 0, g_RegImpl = 0;

  // What the listener heard (on the thread that pumps the client's manager)
  std::atomic<int> g_Paused{ -1 };              // the last PamplonaGamePausedMessage: -1 none yet, 0, 1
  std::atomic<unsigned> g_UnpausedCount{ 0 };   // how many said 0
  std::atomic<unsigned> g_SpawnedCount{ 0 };
  std::atomic<bool> g_IntroDone{ false };
  std::atomic<bool> g_RestartHeard{ false };
  // In the order they came, for the camera hook's thread (the restarts re-arm the steps; the rest for the log)
  enum NoteKind { NotePaused = 1, NoteRestart, NoteIntroDone, NotePlayVideo, NoteStopVideo, NoteVideoDone, NoteSpawned,
    NotePopup, NotePopupAnswer };
  struct Note
  {
    int Kind;
    int Value;
    ULONGLONG Tick;
    char Name[64];
  };
  const int MaxNotes = 32;
  SRWLOCK g_NotesLock = SRWLOCK_INIT;
  Note g_Notes[MaxNotes];
  int g_NoteCount = 0;
  std::atomic<int> g_NotesDropped{ 0 };

  // The steps (the camera hook's thread)
  int g_IntroStops = 0;
  ULONGLONG g_LastIntroStop = 0;
  bool g_RestartArmed = false;      // a restart was heard: its load is the one followed
  bool g_FrontEndIn = false;        // the client was in Ingame (the front end) after the intro's end
  bool g_LeftIngame = false;        // the client left Ingame for the save's level
  ULONGLONG g_LeftAt = 0;
  bool g_CityIn = false;            // and was back in Ingame
  ULONGLONG g_CityInAt = 0;
  unsigned g_UnpausedAtCityIn = 0;
  unsigned g_SpawnedAtCityIn = 0;
  ULONGLONG g_PausedSince = 0;      // the continue screen (the game paused) seen since
  int g_Presses = 0;
  ULONGLONG g_LastKeyUp = 0;
  char const* g_LastKeyName = nullptr;
  bool g_WaitingFocusLogged = false;
  // The key held now (its up still to come)
  bool g_KeyDown = false;
  Key g_HeldKey{};
  ULONGLONG g_KeyDownAt = 0;
  std::atomic<bool> g_DownTaken{ false };   // the window's thread gave the game its down

  double SecondsSinceStart(ULONGLONG now) { return (now - g_StartTick) / 1000.0; }

  void CopyName(char* out, size_t size, char const* const* field)
  {
    out[0] = 0;
    __try
    {
      char const* s = *field;
      if (!s || (ULONG_PTR)s < 0x10000)
        return;
      size_t i = 0;
      for (; i + 1 < size && s[i]; ++i)
        out[i] = s[i];
      out[i] = 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      out[0] = 0;
    }
  }

  void AddNote(int kind, int value, char const* const* nameField)
  {
    Note n{};
    n.Kind = kind;
    n.Value = value;
    n.Tick = GetTickCount64();
    if (nameField)
      CopyName(n.Name, sizeof(n.Name), nameField);
    AcquireSRWLockExclusive(&g_NotesLock);
    if (g_NoteCount < MaxNotes)
      g_Notes[g_NoteCount++] = n;
    else
      g_NotesDropped.fetch_add(1);
    ReleaseSRWLockExclusive(&g_NotesLock);
  }

  void __fastcall OnMessage(Listener* self, unsigned char const* message)
  {
    if (!g_On || g_Finished)
      return;
    __try
    {
      unsigned category = *(unsigned const*)(message + MessageCategoryOffset);
      unsigned type = *(unsigned const*)(message + MessageTypeOffset);
      if (category != self->Category)
        return;
      if (category == PamplonaCategory)
      {
        if (type == GamePausedType)
        {
          int paused = message[GamePausedFlagOffset] ? 1 : 0;
          g_Paused.store(paused);
          if (!paused)
            g_UnpausedCount.fetch_add(1);
          AddNote(NotePaused, paused, nullptr);
        }
        else if (type == RestartGameType)
        {
          g_RestartHeard.store(true);
          AddNote(NoteRestart, 0, (char const* const*)(message + RestartGameNameOffset));
        }
      }
      else if (category == UISystemCategory)
      {
        if (type == IntroMovieDoneType)
        {
          g_IntroDone.store(true);
          AddNote(NoteIntroDone, 0, nullptr);
        }
      }
      else if (category == UINetworkCategory)
      {
        if (type == PlayVideoType)
          AddNote(NotePlayVideo, 0, (char const* const*)(message + PlayVideoNameOffset));
        else if (type == StopVideoType)
          AddNote(NoteStopVideo, 0, (char const* const*)(message + StopVideoNameOffset));
        else if (type == VideoDoneType)
          AddNote(NoteVideoDone, 0, nullptr);
      }
      else if (category == NetworkCategory)
      {
        if (type == PlayerSpawnedType)
        {
          g_SpawnedCount.fetch_add(1);
          AddNote(NoteSpawned, 0, nullptr);
        }
        else if (type == NotificationType)
          AddNote(NotePopup, 0, nullptr);
        else if (type == NotificationAnswerType)
          AddNote(NotePopupAnswer, 0, nullptr);
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  // ---- The game's code, checked against what was read ----
  bool Matches(__int64 rva, unsigned char const* bytes, size_t size)
  {
    __try
    {
      return !memcmp((unsigned char const*)g_gameHandle + rva, bytes, size);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool CheckCode()
  {
    static const unsigned char registerThunk[] = { 0x48, 0x8B, 0x09, 0xEB, 0x0B };
    static const unsigned char registerBody[] = { 0x89, 0x54, 0x24, 0x10, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56,
      0x41, 0x57 };
    static const unsigned char postThunk[] = { 0x48, 0x8B, 0x09, 0xE9, 0xA8, 0xF7, 0xFF, 0xFF };
    static const unsigned char postBody[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83,
      0xEC, 0x30 };
    static const unsigned char stopVideoCreate[] = {
      0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF,
      0x48, 0x89, 0xCA, 0xB9, 0x0F, 0xA2, 0x46, 0xC3, 0x8D, 0x89, 0x41, 0x5E, 0xB9, 0x3C, 0xE8, 0x3A, 0x56, 0x41, 0xFE,
      0x48, 0x89, 0xC3, 0x48, 0x89, 0x44, 0x24, 0x50, 0x48, 0x85, 0xC0, 0x74, 0x46, 0xBA, 0x0F, 0x05, 0x4E, 0xC3, 0x41,
      0xB9, 0xFF, 0x00, 0x00, 0x00, 0x41, 0xB8, 0x65, 0x87, 0x29, 0x26, 0x48, 0x89, 0xC1, 0x8D, 0x92, 0xF8, 0x29, 0xB8,
      0xC5, 0xE8, 0x2E, 0x30, 0xE1, 0xFE, 0x90, 0x48, 0x8D, 0x05, 0xCE, 0xEF, 0x4D, 0xFD, 0x48, 0x89, 0x03, 0x48, 0x8D,
      0x4B, 0x48, 0x41, 0xB8, 0x07, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x15, 0x3A, 0xF2, 0x4D, 0xFD, 0xE8, 0xBD, 0xEF, 0x3D,
      0xFE, 0x90, 0x48, 0x89, 0xD8, 0xEB, 0x02, 0x31, 0xC0, 0x48, 0x83, 0xC4, 0x30, 0x5B, 0xC3 };
    static const unsigned char stringAssign[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89,
      0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56 };
    static const unsigned char rawKeyEvent[] = {
      0x83, 0xF8, 0x01, 0x0F, 0x85, 0x6B, 0x02, 0x00, 0x00, 0x89, 0x44, 0x24, 0x68, 0xB9, 0x00, 0x80, 0x00, 0x00, 0x41,
      0x0F, 0xB6, 0xC6, 0x66, 0x09, 0xC8, 0x0F, 0xB6, 0x8D, 0xCA, 0x01, 0x00, 0x00, 0xC7, 0x44, 0x24, 0x50, 0x04, 0x00,
      0x00, 0x00, 0x66, 0x89, 0x44, 0x24, 0x74, 0x0F, 0xB6, 0xC1, 0x80, 0xE1, 0xFE, 0xF6, 0xD0, 0xC0, 0xE1, 0x06, 0x66,
      0x44, 0x89, 0x64, 0x24, 0x78, 0x24, 0x01, 0x0A, 0x8D, 0xC8, 0x01, 0x00, 0x00, 0x88, 0x44, 0x24, 0x76, 0x0F, 0xB7,
      0x85, 0xCE, 0x01, 0x00, 0x00, 0x88, 0x4C, 0x24, 0x7A, 0x89, 0x44, 0x24, 0x70, 0xE9, 0x01, 0x02, 0x00, 0x00 };
    static const unsigned char keyEventCall[] = { 0x48, 0x8B, 0x07, 0x48, 0x8D, 0x54, 0x24, 0x50, 0x48, 0x89, 0xF9, 0xFF,
      0x90, 0x90, 0x00, 0x00, 0x00 };
    // The keyboard's window procedure: its keyboard from GetWindowLongPtrA(window, 8) (the mov edx / lea edx pair)
    static const unsigned char keyboardWndProc[] = {
      0x53, 0x55, 0x56, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, 0x2B, 0x3B,
      0xED, 0xFE, 0x48, 0x31, 0xE0, 0x48, 0x89, 0x44, 0x24, 0x78, 0x41, 0x89, 0xD7, 0xBA, 0x0F, 0xA2, 0x90, 0xC3, 0x4C,
      0x89, 0xCE, 0x4C, 0x89, 0xC5, 0x49, 0x89, 0xCE, 0x8D, 0x92, 0xF9, 0x5D, 0x6F, 0x3C };
    struct Part { char const* Name; __int64 Rva; unsigned char const* Bytes; size_t Size; };
    const Part parts[] = {
      { "the message manager's listener registration", RegisterListenerRva, registerThunk, sizeof(registerThunk) },
      { "its body", RegisterBodyRva, registerBody, sizeof(registerBody) },
      { "the message manager's queued post", PostMessageRva, postThunk, sizeof(postThunk) },
      { "its body", PostBodyRva, postBody, sizeof(postBody) },
      { "the stop-video message's create", StopVideoCreateRva, stopVideoCreate, sizeof(stopVideoCreate) },
      { "the string assign", StringAssignRva, stringAssign, sizeof(stringAssign) },
      { "the raw keyboard's key event", RawKeyEventRva, rawKeyEvent, sizeof(rawKeyEvent) },
      { "the key event's receiver call", KeyEventCallRva, keyEventCall, sizeof(keyEventCall) },
      { "the keyboard's window procedure", KeyboardWndProcRva, keyboardWndProc, sizeof(keyboardWndProc) },
    };
    bool all = true;
    for (Part const& p : parts)
    {
      if (!Matches(p.Rva, p.Bytes, p.Size))
      {
        util::log::Warning("Quick start: the game's code at 0x%I64X (%s) isn't what the tools know: the quick start does "
          "nothing", 0x140000000 + p.Rva, p.Name);
        all = false;
      }
    }
    return all;
  }

  // ---- Reading the game ----
  __int64 ReadQ(__int64 address)
  {
    __try
    {
      return *(__int64 const*)address;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  __int64 UISystem()
  {
    __int64 base = (__int64)g_gameHandle;
    __int64 ui = ReadQ(base + UISystemRva);
    if (ui < 0x10000 || ReadQ(ui) != base + PamUISystemVtableRva)
      return 0;
    return ui;
  }

  // The client's state (-1: not known now)
  int ClientState()
  {
    __int64 ui = UISystem();
    if (!ui)
      return -1;
    __int64 client = ReadQ(ui + UISystemClientOffset);
    if (client < 0x10000 || ReadQ(client) != (__int64)g_gameHandle + ClientVtableRva)
      return -1;
    __try
    {
      return *(int const*)(client + ClientStateOffset);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // Whether the start-up intro movie is playing in one of the UI system's video slots
  bool IntroMoviePlaying()
  {
    __int64 ui = UISystem();
    if (!ui)
      return false;
    for (int slot : VideoSlots)
    {
      char name[sizeof(IntroMovieName) + 1];
      bool playing = false;
      __try
      {
        playing = *(unsigned char const*)(ui + slot + SlotPlayingOffset) != 0;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        playing = false;
      }
      if (!playing)
        continue;
      CopyName(name, sizeof(name), (char const* const*)(ui + slot + SlotNameOffset));
      if (!strcmp(name, IntroMovieName))
        return true;
    }
    return false;
  }

  // The game's keyboard device on its window, checked (0: not what the tools know)
  __int64 Keyboard(HWND window)
  {
    if (!window)
      return 0;
    __int64 keyboard = (__int64)GetWindowLongPtrA(window, WindowKeyboardIndex);
    __try
    {
      if (keyboard >= 0x10000 && *(__int64 const*)keyboard == (__int64)g_gameHandle + KeyboardVtableRva &&
        *(__int64 const*)(keyboard + KeyboardWindowOffset) == (__int64)window &&
        *(unsigned char const*)(keyboard + KeyboardMessageModeOffset) == 0)
        return keyboard;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return 0;
  }

  // A key's state in the game's keyboard (-1: not readable)
  int KeyState(WORD scan)
  {
    __int64 keyboard = Keyboard(g_gameHwnd);
    if (!keyboard || scan > 0xFF)
      return -1;
    __try
    {
      return *(unsigned char const*)(keyboard + KeyboardKeysOffset + scan);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return -1;
    }
  }

  // ---- Asking the game ----
  bool KeepListeners()
  {
    typedef unsigned char(__fastcall* tRegister)(__int64 handle, unsigned category, void* listener, unsigned realm);
    __int64 base = (__int64)g_gameHandle;
    __int64 context = ReadQ(base + ClientContextRva);
    if (context < 0x10000)
      return false;
    __int64 handle = context + ContextManagerOffset;
    __int64 impl = ReadQ(handle);
    if (impl < 0x10000)
      return false;
    if (context == g_RegContext && impl == g_RegImpl)
      return true;
    // (not under __try: a fault inside would leave the manager's lock held)
    for (Listener& l : g_Listeners)
      ((tRegister)(base + RegisterListenerRva))(handle, l.Category, &l, AnyRealm);
    g_RegContext = context;
    g_RegImpl = impl;
    util::log::Write("Quick start: listening on the client's message manager (0x%I64X)", impl);
    return true;
  }

  bool StopIntroMovie()
  {
    typedef void*(__fastcall* tCreate)(void* arena);
    typedef void(__fastcall* tAssign)(void* string, char const* chars, unsigned length);
    typedef void(__fastcall* tPost)(__int64 handle, void* message, float delay);
    __int64 base = (__int64)g_gameHandle;
    __int64 context = ReadQ(base + ClientContextRva);
    if (context < 0x10000 || ReadQ(context + ContextManagerOffset) < 0x10000)
      return false;
    void* message = ((tCreate)(base + StopVideoCreateRva))((void*)(base + MessageArenaRva));
    if (!message)
      return false;
    ((tAssign)(base + StringAssignRva))((unsigned char*)message + StopVideoNameOffset, IntroMovieName,
      (unsigned)strlen(IntroMovieName));
    ((tPost)(base + PostMessageRva))(context + ContextManagerOffset, message, 0.0f);
    return true;
  }

  // A key's down now; its up from ReleaseKey once the game's keyboard update has taken the down
  bool PressKey(Key const& key, ULONGLONG now)
  {
    HWND window = g_gameHwnd;
    if (!window || !g_KeyMessage || g_KeyDown)
      return false;
    g_DownTaken.store(false);
    if (!PostMessageW(window, g_KeyMessage, MAKEWPARAM(key.Vk, 1), key.Scan))
      return false;
    g_KeyDown = true;
    g_HeldKey = key;
    g_KeyDownAt = now;
    return true;
  }

  // The held key's up: once the window's thread gave the down and the game's per-frame keyboard update has seen it
  // (its state 1: held, no longer 'went down'), or if the key isn't held there any more, or after KeyUpLatestMs
  void ReleaseKey(ULONGLONG now)
  {
    if (!g_KeyDown)
      return;
    bool taken = g_DownTaken.load();
    int state = taken ? KeyState(g_HeldKey.Scan) : -1;
    bool seen = state >= 0 && (state & 1) && !(state & 2);
    bool notHeld = state == 0 || state == 4;
    bool late = now - g_KeyDownAt >= KeyUpLatestMs;
    if (!(taken && (seen || notHeld)) && !late)
      return;
    if (PostMessageW(g_gameHwnd, g_KeyMessage, MAKEWPARAM(g_HeldKey.Vk, 0), g_HeldKey.Scan) || late)
    {
      g_KeyDown = false;
      g_LastKeyUp = now;
      if (util::DiagnosticsOn())
        util::log::Write("Quick start (diagnostic): %s let go %.0f ms after its down (the game's key state %d%s)",
          g_HeldKey.Name, (double)(now - g_KeyDownAt), state, late && !seen ? ", by the time limit" : "");
    }
  }

  // The steps' tracking of a load, from the start again (a restart heard: its load is the one followed)
  void Rearm()
  {
    g_LeftIngame = false;
    g_LeftAt = 0;
    g_CityIn = false;
    g_CityInAt = 0;
    g_PausedSince = 0;
    g_Presses = 0;
    g_LastKeyName = nullptr;
    g_WaitingFocusLogged = false;
  }

  void Finish(char const* why)
  {
    g_Finished = true;
    util::log::Write("Quick start: done (%s); nothing more is done in this game start", why);
  }

  // The notes, in order: the restarts re-arm the steps (or end them for a new game); the rest are logged
  void TakeNotes()
  {
    Note notes[MaxNotes];
    AcquireSRWLockExclusive(&g_NotesLock);
    int count = g_NoteCount;
    memcpy(notes, g_Notes, sizeof(Note) * count);
    g_NoteCount = 0;
    ReleaseSRWLockExclusive(&g_NotesLock);
    for (int i = 0; i < count && !g_Finished; ++i)
    {
      Note const& n = notes[i];
      double at = SecondsSinceStart(n.Tick);
      switch (n.Kind)
      {
      case NoteIntroDone:
        util::log::Write("Quick start: the start-up intro movie is over (%.1f s after the game started)", at);
        break;
      case NoteRestart:
        util::log::Write("Quick start: the game restarted its level (PamplonaRestartGameMessage \"%s\", %.1f s)", n.Name,
          at);
        if (!strcmp(n.Name, NewGameRestart))
        {
          Finish("a new game was started: it's left alone");
          break;
        }
        Rearm();
        g_RestartArmed = true;
        break;
      default:
        if (!util::DiagnosticsOn())
          break;
        if (n.Kind == NotePaused)
          util::log::Write("Quick start (diagnostic): the game %s (PamplonaGamePausedMessage, %.1f s)",
            n.Value ? "paused" : "went on", at);
        else if (n.Kind == NotePlayVideo)
          util::log::Write("Quick start (diagnostic): a video was asked to play: \"%s\" (%.1f s)", n.Name, at);
        else if (n.Kind == NoteStopVideo)
          util::log::Write("Quick start (diagnostic): a video was asked to stop: \"%s\" (%.1f s)", n.Name, at);
        else if (n.Kind == NoteVideoDone)
          util::log::Write("Quick start (diagnostic): a video ended (%.1f s)", at);
        else if (n.Kind == NoteSpawned)
          util::log::Write("Quick start (diagnostic): a player spawned (NetworkOnPlayerSpawnedMessage, %.1f s)", at);
        else if (n.Kind == NotePopup)
          util::log::Write("Quick start (diagnostic): the game showed a popup (NetworkPamUINotificationMessage, %.1f s)",
            at);
        else if (n.Kind == NotePopupAnswer)
          util::log::Write("Quick start (diagnostic): a popup was answered (%.1f s)", at);
        break;
      }
    }
    int dropped = g_NotesDropped.exchange(0);
    if (dropped && util::DiagnosticsOn())
      util::log::Write("Quick start (diagnostic): %d of the messages heard weren't noted (too many at once)", dropped);
  }
}

void quick_start::Init(bool on)
{
  g_On = on;
  if (!on)
    return;
  g_StartTick = GetTickCount64();
  g_KeyMessage = RegisterWindowMessageW(L"CinematicTools.QuickStartKey");
  util::log::Write("Quick start on ([Debug] QuickStart = true, for testing): the start-up intro movie is ended as at its "
    "end, and the continue screen after the load gets a key press inside the game; it stops after %d minutes",
    (int)(GiveUpAfterMs / 60000));
  if (!g_KeyMessage)
    util::log::Warning("Quick start: no window message for its key presses (GetLastError %u): the continue screen is "
      "left to you", GetLastError());
}

bool quick_start::IsOn()
{
  return g_On;
}

void quick_start::ClientUpdate()
{
  if (!g_On || g_shutdown)
    return;
  ULONGLONG now = GetTickCount64();
  if (now - g_LastUpdate < UpdateEveryMs)
    return;
  g_LastUpdate = now;
  // A held key's up comes even after the steps are done
  ReleaseKey(now);
  if (g_Finished)
    return;

  if (g_CodeKnown < 0)
  {
    g_CodeKnown = CheckCode() ? 1 : 0;
    if (!g_CodeKnown)
    {
      Finish("the game's code isn't what it knows");
      return;
    }
  }
  if (!KeepListeners())
    return;
  TakeNotes();
  if (g_Finished)
    return;

  // The overall limit (a continue screen still waiting for the game's window says so)
  if (now - g_StartTick > GiveUpAfterMs)
  {
    Finish(g_PausedSince && !g_Presses ? "it ran out of time: the continue screen waited for the game's window to be "
      "in front" : "it ran out of time");
    return;
  }

  // 1. The start-up intro movie: ended once it's playing, until the game says it's over (at most MaxIntroStops)
  bool introDone = g_IntroDone.load();
  if (!introDone && !g_RestartHeard.load() && g_IntroStops < MaxIntroStops && now - g_LastIntroStop >= IntroStopEveryMs &&
    IntroMoviePlaying())
  {
    g_LastIntroStop = now;
    ++g_IntroStops;
    if (StopIntroMovie())
      util::log::Write("Quick start: the start-up intro movie \"%s\" asked to end, as at its end (%.1f s after the game "
        "started%s)", IntroMovieName, SecondsSinceStart(now), g_IntroStops > 1 ? ", again" : "");
    else
      util::log::Warning("Quick start: the intro movie's stop message couldn't be made (%.1f s)", SecondsSinceStart(now));
  }

  // 2. The save's level loading: after a restart was heard (the game's own continue), or after the front end was in
  // play once since the intro's end, the client leaves Ingame; then it comes back to it. (The intro can end while the
  // front end itself is still loading, so leaving Ingame after the intro alone isn't enough.)
  int state = ClientState();
  if (introDone && state == ClientStateIngame && !g_FrontEndIn)
    g_FrontEndIn = true;
  if ((g_RestartArmed || g_FrontEndIn) && !g_LeftIngame && state >= 0 && state != ClientStateIngame)
  {
    g_LeftIngame = true;
    g_LeftAt = now;
    util::log::Write("Quick start: the save's level is loading (client state %d, %.1f s)", state, SecondsSinceStart(now));
  }
  if (g_LeftIngame && !g_CityIn)
  {
    if (state == ClientStateIngame)
    {
      g_CityIn = true;
      g_CityInAt = now;
      g_UnpausedAtCityIn = g_UnpausedCount.load();
      g_SpawnedAtCityIn = g_SpawnedCount.load();
      util::log::Write("Quick start: the save's level is in (%.1f s); waiting for its continue screen",
        SecondsSinceStart(now));
    }
    else if (now - g_LeftAt > LoadWaitMs)
    {
      Finish("the level didn't finish loading in time");
      return;
    }
  }
  if (!g_CityIn)
    return;

  // 3. Its continue screen: the game paused. Any un-pause (or Faith's spawn) since the level was in means it went on;
  // until then a key while it's paused, then the next one KeyEveryMs after the last one's up
  bool wentOn = g_UnpausedCount.load() != g_UnpausedAtCityIn || g_SpawnedCount.load() != g_SpawnedAtCityIn;
  if (wentOn)
  {
    if (g_Presses > 0)
      util::log::Write("Quick start: in play %.1f s after the game started (the game went on after %s)",
        SecondsSinceStart(now), g_LastKeyName ? g_LastKeyName : "?");
    else
      util::log::Write("Quick start: in play %.1f s after the game started (the continue screen was passed without the "
        "quick start's key)", SecondsSinceStart(now));
    Finish("in play");
    return;
  }
  int paused = g_Paused.load();
  if (paused != 1)
  {
    if (!g_PausedSince && now - g_CityInAt > ScreenWaitMs)
      Finish("no continue screen came");
    return;
  }
  if (!g_PausedSince)
    g_PausedSince = now;
  if (now - g_PausedSince < PausedSettleMs || g_KeyDown || (g_Presses > 0 && now - g_LastKeyUp < KeyEveryMs))
    return;
  if (g_Presses >= MaxContinuePresses)
  {
    Finish("the continue screen didn't go on after its key presses: go on by hand");
    return;
  }
  // Only while the game's window is in front, as a real key would be
  if (GetForegroundWindow() != g_gameHwnd)
  {
    if (!g_WaitingFocusLogged)
      util::log::Write("Quick start: the continue screen waits for the game's window to be in front");
    g_WaitingFocusLogged = true;
    return;
  }
  Key const& key = ContinueKeys[g_Presses % (sizeof(ContinueKeys) / sizeof(ContinueKeys[0]))];
  if (PressKey(key, now))
  {
    ++g_Presses;
    g_LastKeyName = key.Name;
    util::log::Write("Quick start: the continue screen gets %s (%.1f s after the game started)", key.Name,
      SecondsSinceStart(now));
  }
}

bool quick_start::OnWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  if (!g_KeyMessage || msg != g_KeyMessage)
    return false;
  if (!g_On || g_CodeKnown != 1)
    return true;
  WORD vk = LOWORD(wParam);
  bool down = HIWORD(wParam) != 0;
  WORD scan = (WORD)lParam;
  __int64 keyboard = Keyboard(hwnd);
  __int64 receiver = 0;
  if (keyboard)
  {
    receiver = ReadQ(keyboard + KeyboardReceiverOffset);
    if (receiver < 0x10000 || ReadQ(receiver) < 0x10000)
      receiver = 0;
  }
  if (!receiver)
  {
    static bool s_logged = false;
    if (!s_logged)
      util::log::Warning("Quick start: the game's keyboard isn't what the tools know (0x%I64X on its window): no key was "
        "given", (__int64)GetWindowLongPtrA(hwnd, WindowKeyboardIndex));
    s_logged = true;
    return true;
  }
  // The event as the raw keyboard's (see RawKeyEventRva)
  alignas(16) unsigned char event[0x60] = {};
  *(int*)(event + 0x00) = 4;
  *(int*)(event + 0x18) = 1;
  *(int*)(event + 0x20) = vk;
  *(unsigned short*)(event + 0x24) = 0x8000;
  event[0x26] = down ? 1 : 0;
  *(unsigned short*)(event + 0x28) = 0;
  event[0x2A] = (unsigned char)scan;
  typedef void(__fastcall* tKeyEvent)(__int64 receiver, void* event);
  tKeyEvent keyEvent = *(tKeyEvent const*)(ReadQ(receiver) + ReceiverKeyEventSlot);
  keyEvent(receiver, event);
  if (down)
    g_DownTaken.store(true);
  return true;
}
