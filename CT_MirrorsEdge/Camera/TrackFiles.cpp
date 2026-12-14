#include "TrackFiles.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include "../imgui/imgui.h"
#include "../Util/Util.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <io.h>
#include <locale.h>
#include <mutex>
#include <set>
#include <stdarg.h>
#include <thread>

// The camera tracks' file (see TrackFiles.h). One line a keyframe, its fields as word=value (numbers in the C locale,
// floats with 9 digits so each comes back bit for bit); a field at its version 1 default isn't written (time, place,
// turn, fov and move always are). A later version's words and lines are skipped when read, so fields can be added
// without breaking this reader; a later version's header is refused. The last line, "end", holds the counts: a file
// cut short is refused, not loaded short.
namespace track_files
{
  std::wstring (*g_WindowStub)(bool save, std::wstring const& folder, std::wstring const& name) = nullptr;

  namespace
  {
    const char* const Header = "# MEC Cinematic Tools camera tracks 1";
    const char* const HeaderStem = "# MEC Cinematic Tools camera tracks ";
    const char* const PoseHeaderStem = "# MEC Cinematic Tools pose keyframes";
    const char* const MoveWords[Interpolation_Count] = { "smooth", "linear", "ease", "hold" };
    const wchar_t* const FolderW = L"Cinematic Tools\\Tracks";

    // Every number in the C locale, whatever the process's is. Made once and never freed.
    _locale_t NumberLocale()
    {
      static _locale_t locale = _create_locale(LC_NUMERIC, "C");
      return locale;
    }

    void Append(std::string& text, char const* format, ...)
    {
      char buffer[512];
      va_list args;
      va_start(args, format);
      _locale_t locale = NumberLocale();
      int n = locale ? _vsnprintf_s_l(buffer, sizeof(buffer), _TRUNCATE, format, locale, args) :
        _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
      va_end(args);
      if (n > 0)
        text.append(buffer, (size_t)n);
    }

    bool Finite(float value)
    {
      return std::isfinite(value) != 0;
    }

    bool SameBits(float a, float b)
    {
      return std::memcmp(&a, &b, sizeof(float)) == 0;
    }

    void AddFloats(std::string& text, char const* word, float const* values, int count)
    {
      Append(text, " %s=%.9g", word, (double)values[0]);
      for (int i = 1; i < count; ++i)
        Append(text, ",%.9g", (double)values[i]);
    }

    void AddFloat(std::string& text, char const* word, float value)
    {
      AddFloats(text, word, &value, 1);
    }

    // (in double: in float, 1e30 squared is infinite, and a rotation divided by that becomes zero; the fuzz test)
    double Length4(float x, float y, float z, float w)
    {
      double dx = x, dy = y, dz = z, dw = w;
      return std::sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
    }

    // A name as kept: control characters made spaces, at most MaxNameBytes (cut on a UTF-8 character's start),
    // "Track" for none
    std::string CleanName(std::string const& name, bool& cut)
    {
      std::string out = name;
      for (char& c : out)
        if ((unsigned char)c < 0x20 || c == 0x7F)
          c = ' ';
      cut = false;
      if (out.size() > (size_t)MaxNameBytes)
      {
        size_t end = (size_t)MaxNameBytes;
        while (end > 0 && ((unsigned char)out[end] & 0xC0) == 0x80)
          --end;
        out.resize(end);
        cut = true;
      }
      bool blank = true;
      for (char c : out)
        if (c != ' ')
          blank = false;
      return blank ? std::string("Track") : out;
    }

    // ---- the values' ranges

    void Fix(float& v, float lo, float hi, float otherwise, Notes& notes)
    {
      if (!Finite(v))
        v = otherwise;
      else if (v < lo)
        v = lo;
      else if (v > hi)
        v = hi;
      else
        return;
      ++notes.ValuesFixed;
    }

    void FixPoint(DirectX::XMFLOAT3& p, float limit, Notes& notes)
    {
      Fix(p.x, -limit, limit, 0.f, notes);
      Fix(p.y, -limit, limit, 0.f, notes);
      Fix(p.z, -limit, limit, 0.f, notes);
    }

    // A rotation: unit (as the tools keep them, bit for bit); a broken or zero one the identity, one off by more than
    // 1e-3 (edited by hand) made unit
    void FixRotation(DirectX::XMFLOAT4& q, Notes& notes)
    {
      double length = Finite(q.x) && Finite(q.y) && Finite(q.z) && Finite(q.w) ? Length4(q.x, q.y, q.z, q.w) : 0.0;
      if (!(length > 1e-6) || !std::isfinite(length))
      {
        q = { 0.f, 0.f, 0.f, 1.f };
        ++notes.ValuesFixed;
      }
      else if (std::fabs(length - 1.0) > 1e-3)
      {
        q = { (float)(q.x / length), (float)(q.y / length), (float)(q.z / length), (float)(q.w / length) };
        ++notes.ValuesFixed;
      }
    }

    void FixInt(int& v, int lo, int hi, Notes& notes)
    {
      int fixed = v < lo ? lo : v > hi ? hi : v;
      if (fixed != v)
      {
        v = fixed;
        ++notes.ValuesFixed;
      }
    }

    // ---- writing

    void KeyLine(std::string& text, CatmullRomNode const& n, CatmullRomNode const& d)
    {
      Append(text, "key time=%.9g", (double)n.TimeStamp);
      float place[3] = { n.Position.x, n.Position.y, n.Position.z };
      AddFloats(text, "place", place, 3);
      float turn[4] = { n.Rotation.x, n.Rotation.y, n.Rotation.z, n.Rotation.w };
      AddFloats(text, "turn", turn, 4);
      AddFloat(text, "fov", n.FieldOfView);
      Append(text, " move=%s", MoveWords[n.Interpolation]);
      if (!SameBits(n.MotionBlur, d.MotionBlur))
        AddFloat(text, "blur", n.MotionBlur);
      if (!SameBits(n.TimeOfDay, d.TimeOfDay))
        AddFloat(text, "clock", n.TimeOfDay);
      if (n.TimeOfDayBackward != d.TimeOfDayBackward)
        Append(text, " backward=%d", n.TimeOfDayBackward ? 1 : 0);
      if (!SameBits(n.Shake, d.Shake))
        AddFloat(text, "shake", n.Shake);
      if (!SameBits(n.GameSpeed, d.GameSpeed))
        AddFloat(text, "speed", n.GameSpeed);
      if (n.Orbit != d.Orbit)
        Append(text, " orbit=%d", n.Orbit ? 1 : 0);
      if (!SameBits(n.OrbitYaw, d.OrbitYaw) || !SameBits(n.OrbitPitch, d.OrbitPitch) ||
          !SameBits(n.OrbitDistance, d.OrbitDistance))
      {
        float place3[3] = { n.OrbitYaw, n.OrbitPitch, n.OrbitDistance };
        AddFloats(text, "orbitplace", place3, 3);
      }
      if (n.OrbitFocusSet != d.OrbitFocusSet)
        Append(text, " focusset=%d", n.OrbitFocusSet ? 1 : 0);
      if (!SameBits(n.OrbitFocus.x, d.OrbitFocus.x) || !SameBits(n.OrbitFocus.y, d.OrbitFocus.y) ||
          !SameBits(n.OrbitFocus.z, d.OrbitFocus.z))
      {
        float focus[3] = { n.OrbitFocus.x, n.OrbitFocus.y, n.OrbitFocus.z };
        AddFloats(text, "focus", focus, 3);
      }
      if (!SameBits(n.OrbitView.x, d.OrbitView.x) || !SameBits(n.OrbitView.y, d.OrbitView.y) ||
          !SameBits(n.OrbitView.z, d.OrbitView.z) || !SameBits(n.OrbitView.w, d.OrbitView.w))
      {
        float view[4] = { n.OrbitView.x, n.OrbitView.y, n.OrbitView.z, n.OrbitView.w };
        AddFloats(text, "view", view, 4);
      }
      if (n.OrbitWay != d.OrbitWay)
        Append(text, " way=%d", n.OrbitWay);
      if (n.OrbitTurns != d.OrbitTurns)
        Append(text, " turns=%d", n.OrbitTurns);
      if (!SameBits(n.OrbitLift, d.OrbitLift))
        AddFloat(text, "lift", n.OrbitLift);
      if (!SameBits(n.OrbitBulge, d.OrbitBulge))
        AddFloat(text, "bulge", n.OrbitBulge);
      if (n.Handles != d.Handles)
        Append(text, " handles=%d", n.Handles ? 1 : 0);
      if (n.HandlesFree != d.HandlesFree)
        Append(text, " free=%d", n.HandlesFree ? 1 : 0);
      if (!SameBits(n.HandleIn.x, d.HandleIn.x) || !SameBits(n.HandleIn.y, d.HandleIn.y) ||
          !SameBits(n.HandleIn.z, d.HandleIn.z))
      {
        float in[3] = { n.HandleIn.x, n.HandleIn.y, n.HandleIn.z };
        AddFloats(text, "in", in, 3);
      }
      if (!SameBits(n.HandleOut.x, d.HandleOut.x) || !SameBits(n.HandleOut.y, d.HandleOut.y) ||
          !SameBits(n.HandleOut.z, d.HandleOut.z))
      {
        float out[3] = { n.HandleOut.x, n.HandleOut.y, n.HandleOut.z };
        AddFloats(text, "out", out, 3);
      }
      text += '\n';
    }

    // ---- reading

    bool IsSpace(char c)
    {
      return c == ' ' || c == '\t';
    }

    std::string Trimmed(std::string const& text)
    {
      size_t a = 0, b = text.size();
      while (a < b && IsSpace(text[a]))
        ++a;
      while (b > a && IsSpace(text[b - 1]))
        --b;
      return text.substr(a, b - a);
    }

    bool StartsWith(std::string const& text, char const* stem)
    {
      size_t n = std::strlen(stem);
      return text.size() >= n && text.compare(0, n, stem) == 0;
    }

    // count numbers, comma separated, nothing else, each finite and within a float's range once rounded
    bool ParseFloats(std::string const& value, float* out, int count)
    {
      char const* p = value.c_str();
      for (int i = 0; i < count; ++i)
      {
        if (i > 0)
        {
          if (*p != ',')
            return false;
          ++p;
        }
        if (*p == '\0' || IsSpace(*p) || *p == ',')
          return false;
        char* end = nullptr;
        _locale_t locale = NumberLocale();
        double d = locale ? _strtod_l(p, &end, locale) : std::strtod(p, &end);
        // (FLT_MAX written with 9 digits reads back a little above it, and rounds to it; from 2^128 - 2^103 up it
        // would round to infinity)
        const double FloatLimit = 3.4028235677973366e38;
        if (end == p || !std::isfinite(d) || !(std::fabs(d) < FloatLimit))
          return false;
        out[i] = (float)d;
        p = end;
      }
      return *p == '\0';
    }

    bool ParseInt(std::string const& text, int& out)
    {
      std::string value = Trimmed(text);
      if (value.empty() || value.size() > 11)
        return false;
      char* end = nullptr;
      long v = std::strtol(value.c_str(), &end, 10);
      if (end == value.c_str() || *end != '\0')
        return false;
      out = (int)v;
      return true;
    }

    bool ParseBool(std::string const& value, bool& out)
    {
      if (value == "0") { out = false; return true; }
      if (value == "1") { out = true; return true; }
      return false;
    }

    int MoveOf(std::string const& word)
    {
      for (int i = 0; i < Interpolation_Count; ++i)
        if (word == MoveWords[i])
          return i;
      return -1;
    }

    // The words of a line after its first: word=value each, split at spaces (a line is at most MaxLineBytes)
    std::vector<std::pair<std::string, std::string>> Fields(std::string const& rest, int& unknown)
    {
      std::vector<std::pair<std::string, std::string>> fields;
      size_t i = 0;
      while (i < rest.size())
      {
        while (i < rest.size() && IsSpace(rest[i]))
          ++i;
        if (i >= rest.size())
          break;
        size_t end = i;
        size_t eq = std::string::npos;
        while (end < rest.size() && !IsSpace(rest[end]))
        {
          if (rest[end] == '=' && eq == std::string::npos)
            eq = end;
          ++end;
        }
        // (the '=' looked for within the word only: a long line of words with none stays quick)
        if (eq == std::string::npos || eq == i)
          ++unknown;   // (not word=value: a later version's, or broken; skipped)
        else
          fields.emplace_back(rest.substr(i, eq - i), rest.substr(eq + 1, end - eq - 1));
        i = end;
      }
      return fields;
    }

    // A key line's fields into node (set to the version 1 defaults first); false with why when its text is broken
    bool ParseKey(std::string const& rest, CatmullRomNode& node, Notes& notes, std::string& why)
    {
      bool hasTime = false;
      int unknown = 0;
      for (auto const& f : Fields(rest, unknown))
      {
        std::string const& w = f.first;
        std::string const& v = f.second;
        float x[4] = { 0.f, 0.f, 0.f, 0.f };
        int n = 0;
        bool b = false;
        bool ok = true;
        if (w == "time")
        {
          ok = ParseFloats(v, x, 1);
          node.TimeStamp = x[0];
          hasTime = true;
        }
        else if (w == "place")
        {
          ok = ParseFloats(v, x, 3);
          node.Position = { x[0], x[1], x[2] };
        }
        else if (w == "turn")
        {
          ok = ParseFloats(v, x, 4);
          node.Rotation = { x[0], x[1], x[2], x[3] };
        }
        else if (w == "fov")
        {
          ok = ParseFloats(v, x, 1);
          node.FieldOfView = x[0];
        }
        else if (w == "move")
        {
          int move = MoveOf(v);
          if (move < 0)
            return why = "a keyframe's way to move to the next is one this version doesn't know (made by a later "
              "version?)", false;
          node.Interpolation = move;
        }
        else if (w == "blur")
        {
          ok = ParseFloats(v, x, 1);
          node.MotionBlur = x[0];
        }
        else if (w == "clock")
        {
          ok = ParseFloats(v, x, 1);
          node.TimeOfDay = x[0];
        }
        else if (w == "backward")
        {
          ok = ParseBool(v, b);
          node.TimeOfDayBackward = b;
        }
        else if (w == "shake")
        {
          ok = ParseFloats(v, x, 1);
          node.Shake = x[0];
        }
        else if (w == "speed")
        {
          ok = ParseFloats(v, x, 1);
          node.GameSpeed = x[0];
        }
        else if (w == "orbit")
        {
          ok = ParseBool(v, b);
          node.Orbit = b;
        }
        else if (w == "orbitplace")
        {
          ok = ParseFloats(v, x, 3);
          node.OrbitYaw = x[0];
          node.OrbitPitch = x[1];
          node.OrbitDistance = x[2];
        }
        else if (w == "focusset")
        {
          ok = ParseBool(v, b);
          node.OrbitFocusSet = b;
        }
        else if (w == "focus")
        {
          ok = ParseFloats(v, x, 3);
          node.OrbitFocus = { x[0], x[1], x[2] };
        }
        else if (w == "view")
        {
          ok = ParseFloats(v, x, 4);
          node.OrbitView = { x[0], x[1], x[2], x[3] };
        }
        else if (w == "way")
        {
          ok = ParseInt(v, n);
          node.OrbitWay = n;
        }
        else if (w == "turns")
        {
          ok = ParseInt(v, n);
          node.OrbitTurns = n;
        }
        else if (w == "lift")
        {
          ok = ParseFloats(v, x, 1);
          node.OrbitLift = x[0];
        }
        else if (w == "bulge")
        {
          ok = ParseFloats(v, x, 1);
          node.OrbitBulge = x[0];
        }
        else if (w == "handles")
        {
          ok = ParseBool(v, b);
          node.Handles = b;
        }
        else if (w == "free")
        {
          ok = ParseBool(v, b);
          node.HandlesFree = b;
        }
        else if (w == "in")
        {
          ok = ParseFloats(v, x, 3);
          node.HandleIn = { x[0], x[1], x[2] };
        }
        else if (w == "out")
        {
          ok = ParseFloats(v, x, 3);
          node.HandleOut = { x[0], x[1], x[2] };
        }
        else
          ++unknown;
        if (!ok)
          return why = "a keyframe's " + w + " isn't what it should be (numbers, or 0 / 1)", false;
      }
      notes.UnknownWords += unknown;
      if (!hasTime)
        return why = "a keyframe has no time", false;
      return true;
    }

    bool ParseOptions(std::string const& rest, Options& o, Notes& notes, std::string& why)
    {
      int unknown = 0;
      for (auto const& f : Fields(rest, unknown))
      {
        std::string const& w = f.first;
        std::string const& v = f.second;
        bool* lock = w == "rotation" ? &o.LockRotation : w == "fov" ? &o.LockFieldOfView : w == "blur" ?
          &o.LockMotionBlur : w == "timeofday" ? &o.LockTimeOfDay : w == "shake" ? &o.LockShake : w == "gamespeed" ?
          &o.LockGameSpeed : nullptr;
        float x[1] = { 0.f };
        if (lock)
        {
          if (!ParseBool(v, *lock))
            return why = "an option isn't 0 or 1", false;
        }
        else if (w == "playback")
        {
          if (!ParseFloats(v, x, 1))
            return why = "the playback speed isn't a number", false;
          o.PlaybackSpeed = x[0];
        }
        else if (w == "between")
        {
          if (!ParseFloats(v, x, 1))
            return why = "the time between new keyframes isn't a number", false;
          o.DefaultDuration = x[0];
        }
        else if (w == "newmove")
        {
          int move = MoveOf(v);
          if (move >= 0)
            o.DefaultInterpolation = move;
          else
            ++unknown;   // (a later version's way: the default kept; it only sets new keyframes' way)
        }
        else if (w == "playkey")
        {
          if (v == "track")
            o.SequenceOnKey = false;
          else if (v == "sequence")
            o.SequenceOnKey = true;
          else
            ++unknown;
        }
        else
          ++unknown;
      }
      notes.UnknownWords += unknown;
      return true;
    }

    // ---- files

    // The .tmp takes the old file's place in one step (MoveFileEx: the old one isn't deleted first, so nothing is lost
    // if it fails; a few tries a moment apart when a virus scanner or a sync program holds one of them just then), as
    // pose_keys does
    bool ReplaceWithTemporary(wchar_t const* temporary, wchar_t const* path)
    {
      DWORD there = GetFileAttributesW(path);
      if (there != INVALID_FILE_ATTRIBUTES && (there & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)))
        return false;
      for (int attempt = 0; attempt < 4; ++attempt)
      {
        if (attempt > 0)
          Sleep(25);
        if (MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
          return true;
        DWORD why = GetLastError();
        if (why != ERROR_SHARING_VIOLATION && why != ERROR_ACCESS_DENIED && why != ERROR_LOCK_VIOLATION)
          return false;
      }
      return false;
    }

    std::string Utf8Of(std::wstring const& w)
    {
      int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
      std::string s(n > 0 ? (size_t)n : 0, '\0');
      if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
      return s;
    }

    std::wstring FullPath(std::wstring const& relative)
    {
      wchar_t full[1024];
      DWORD length = GetFullPathNameW(relative.c_str(), (DWORD)(sizeof(full) / sizeof(full[0])), full, nullptr);
      return length > 0 && length < sizeof(full) / sizeof(full[0]) ? std::wstring(full) : relative;
    }

    std::wstring NameOf(std::wstring const& path)
    {
      size_t slash = path.find_last_of(L"\\/");
      return slash == std::wstring::npos ? path : path.substr(slash + 1);
    }

    // ---- the file window (the Pose window's, 2026-11-16, for this file's kind)

    struct AskState
    {
      std::mutex Mutex;
      bool Open = false;          // asked, its answer not taken yet
      bool Done = false;          // answered
      bool Working = false;       // the window closed (or none): the file being read or written
      int Kind = Kind_SaveAs;
      Answer Result;
      ULONGLONG QuietUntil = 0;   // the window closed with a mouse button down: its press isn't taken until then
    };
    AskState g_Ask;
    bool g_MouseQuiet = false;

    bool MouseButtonDown()
    {
      return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000) ||
        (GetAsyncKeyState(VK_MBUTTON) & 0x8000);
    }

    // OnFileOk comes as a file is picked, before the window closes: a mouse button down then (a double-click on a file)
    // quiets that press. The rest left to the window (E_NOTIMPL: its own way).
    class WindowEvents : public IFileDialogEvents
    {
      LONG m_Refs = 1;
    public:
      IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override
      {
        if (!out)
          return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IFileDialogEvents))
        {
          *out = static_cast<IFileDialogEvents*>(this);
          AddRef();
          return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
      }
      IFACEMETHODIMP_(ULONG) AddRef() override
      {
        return (ULONG)InterlockedIncrement(&m_Refs);
      }
      IFACEMETHODIMP_(ULONG) Release() override
      {
        LONG n = InterlockedDecrement(&m_Refs);
        if (n == 0)
          delete this;
        return (ULONG)n;
      }
      IFACEMETHODIMP OnFileOk(IFileDialog*) override
      {
        if (MouseButtonDown())
        {
          std::lock_guard<std::mutex> lock(g_Ask.Mutex);
          g_Ask.QuietUntil = GetTickCount64() + 1000;
        }
        return S_OK;
      }
      IFACEMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return E_NOTIMPL; }
      IFACEMETHODIMP OnFolderChange(IFileDialog*) override { return E_NOTIMPL; }
      IFACEMETHODIMP OnSelectionChange(IFileDialog*) override { return E_NOTIMPL; }
      IFACEMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE*) override { return E_NOTIMPL; }
      IFACEMETHODIMP OnTypeChange(IFileDialog*) override { return E_NOTIMPL; }
      IFACEMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE*) override { return E_NOTIMPL; }
    };

    // The window (Work's thread, COM's single-threaded apartment there): a file to save as (save) or to load, starting
    // in folder with name; "" when closed with no file (error: why, when it failed). No owner window: the game's
    // belongs to another thread (an owner there would tie the two threads' input together), so it can open behind the
    // game (Alt+Tab). FOS_NOCHANGEDIR: the tools find their own files from the game's folder as the current one.
    std::wstring ShowWindow(bool save, std::wstring const& folder, std::wstring const& name, std::string& error)
    {
      std::wstring chosen;
      HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
      IFileDialog* dialog = nullptr;
      HRESULT made = save ?
        CoCreateInstance(__uuidof(FileSaveDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)) :
        CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
      if (SUCCEEDED(made) && dialog)
      {
        COMDLG_FILTERSPEC types[] = { { L"Camera tracks (*.camtracks)", L"*.camtracks" }, { L"All files (*.*)", L"*.*" } };
        dialog->SetFileTypes(2, types);
        dialog->SetFileTypeIndex(1);
        dialog->SetDefaultExtension(L"camtracks");
        FILEOPENDIALOGOPTIONS options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options)))
          dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR |
            (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
        dialog->SetTitle(save ? L"Save the camera tracks (Cinematic Tools)" : L"Load camera tracks (Cinematic Tools)");
        IShellItem* start = nullptr;
        if (!folder.empty() && SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&start))) &&
            start)
        {
          dialog->SetFolder(start);
          start->Release();
        }
        if (!name.empty())
          dialog->SetFileName(name.c_str());
        WindowEvents* events = new WindowEvents();
        DWORD cookie = 0;
        bool advised = SUCCEEDED(dialog->Advise(events, &cookie));
        HRESULT shown = dialog->Show(nullptr);
        if (advised)
          dialog->Unadvise(cookie);
        events->Release();
        if (SUCCEEDED(shown))
        {
          IShellItem* item = nullptr;
          if (SUCCEEDED(dialog->GetResult(&item)) && item)
          {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
            {
              chosen = path;
              CoTaskMemFree(path);
            }
            item->Release();
          }
          if (chosen.empty())
            error = "the file window gave no file on the disk";
        }
        else if (shown != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        {
          char text[96];
          _snprintf_s(text, sizeof(text), _TRUNCATE, "the file window failed (0x%08X)", (unsigned)shown);
          error = text;
        }
        dialog->Release();
      }
      else
      {
        char text[96];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "the file window couldn't be made (0x%08X)", (unsigned)made);
        error = text;
      }
      if (SUCCEEDED(init))
        CoUninitialize();
      return chosen;
    }

    const char* const AutosaveNameRefused = "names starting \"autosave \" are kept for the autosaves: pick another";

    // The thread: the window (Save as, Load), then the file read (Load) or written (Save); the answer left in g_Ask.
    // (Nothing it does may end the game: a failure, out of memory too, becomes the answer's error.)
    void Work(int kind, std::wstring folder, std::wstring name, std::wstring path, std::shared_ptr<File const> data)
    {
      Answer answer;
      answer.Kind = kind;
      std::string error;
      try
      {
        if (kind != Kind_Save)
        {
          bool save = kind == Kind_SaveAs;
          if (g_WindowStub)
            path = g_WindowStub(save, folder, name);
          else
          {
            path = ShowWindow(save, folder, name, error);
            // (the buttons up by now: the game saw no press, or its press was quieted already; none to quiet later)
            if (!MouseButtonDown())
            {
              std::lock_guard<std::mutex> lock(g_Ask.Mutex);
              g_Ask.QuietUntil = 0;
            }
          }
        }
        {
          std::lock_guard<std::mutex> lock(g_Ask.Mutex);
          g_Ask.Working = true;
        }
        if (!path.empty() && error.empty())
        {
          if (kind == Kind_Load)
          {
            std::string text;
            if (ReadWholeFile(path, text, error))
              FromText(text, answer.Loaded, answer.Said, error);
          }
          else if (IsAutosaveName(path))
            error = AutosaveNameRefused;
          else if (kind == Kind_Save)
          {
            std::string text;
            if (!data)
              error = "nothing to save";
            else if (ToText(*data, text, answer.Said, error) && WriteFileAtomic(path, text, error))
            {
              answer.Tracks = (int)data->Tracks.size();
              answer.Keys = KeyCount(*data);
              answer.Characters = (int)data->Characters.size() - answer.Said.CharactersLeft;
            }
          }
          // (Save as: the path alone; TrackPlayer saves the tracks as they are now into it)
        }
      }
      catch (...)
      {
        error = "it failed (out of memory?)";
        answer.Loaded = File();
      }
      answer.Path = path;
      answer.Error = error;
      std::lock_guard<std::mutex> lock(g_Ask.Mutex);
      g_Ask.Result = std::move(answer);
      g_Ask.Done = true;
    }

    // ---- the autosave

    struct AutosaveState
    {
      std::mutex Mutex;
      bool Running = false;
      bool HasResult = false;
      bool Ok = false;
      std::string Error;
      std::wstring RunPath;       // this game run's autosave, once written
      std::wstring Claimed;       // its name, claimed (made empty) before the first write: kept for the next try when
                                  // that write fails, so a run claims one name only (the review, 2026-11-30)
      std::string Recovered;      // what an earlier run's .tmp became, for the CAMERA tab (TakeRecovered), once
      int RecoveredLoadable = 0;  // (0.4) of those, how many Load reads, and how many this version can't load
      int RecoveredUnloadable = 0;
    };
    AutosaveState g_Auto;

    // An autosave's own name, exactly: "autosave <run> <yyyy-mm-dd> <hh-mm-ss>[ (<n>)].camtracks" (a copy made of one,
    // "... - Copy.camtracks", isn't one, so it's never deleted); run: its number, the order of the game's runs
    bool GeneratedAutosave(std::wstring const& path, unsigned& run)
    {
      std::wstring name = NameOf(path);
      wchar_t const* p = name.c_str();
      if (_wcsnicmp(p, L"autosave ", 9) != 0)
        return false;
      p += 9;
      unsigned number = 0;
      int digits = 0;
      while (*p >= L'0' && *p <= L'9' && digits < 9)
      {
        number = number * 10 + (unsigned)(*p - L'0');
        ++p;
        ++digits;
      }
      if (digits == 0 || *p != L' ')
        return false;
      ++p;
      for (wchar_t const* shape = L"dddd-dd-dd dd-dd-dd"; *shape; ++shape, ++p)
        if (*shape == L'd' ? !(*p >= L'0' && *p <= L'9') : *p != *shape)
          return false;
      if (*p == L' ')
      {
        if (p[1] != L'(')
          return false;
        p += 2;
        int n = 0;
        while (*p >= L'0' && *p <= L'9' && n < 4)
        {
          ++p;
          ++n;
        }
        if (n == 0 || *p != L')')
          return false;
        ++p;
      }
      if (_wcsicmp(p, L".camtracks") != 0)
        return false;
      run = number;
      return true;
    }

    const unsigned MaxRun = 999999999;   // (9 digits: GeneratedAutosave reads no more)

    struct FoundAutosave
    {
      unsigned Run;
      std::wstring Path;
      bool Empty;                 // 0 bytes: a name claimed by a run that never wrote it (or is about to)
    };

    // The autosaves in the folder (their own names only), with their runs' numbers
    std::vector<FoundAutosave> FindAutosaves(std::wstring const& folder)
    {
      std::vector<FoundAutosave> found;
      WIN32_FIND_DATAW data;
      HANDLE find = FindFirstFileW((folder + L"\\autosave *.camtracks").c_str(), &data);
      if (find == INVALID_HANDLE_VALUE)
        return found;
      do
      {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
          continue;
        std::wstring path = folder + L"\\" + data.cFileName;
        unsigned run = 0;
        // (the pattern can match on a short name: each one checked by its own name)
        if (GeneratedAutosave(path, run))
          found.push_back({ run, path, data.nFileSizeHigh == 0 && data.nFileSizeLow == 0 });
      } while (FindNextFileW(find, &data));
      FindClose(find);
      return found;
    }

    // This run's autosave: the next run's number (one more than any there: the order needs no clock, this PC's can be
    // set back), the date and time to read; claimed (made, empty) so another game running at the same moment can't
    // take the same name (" (2)" and on then)
    std::wstring NewRunPath()
    {
      std::wstring folder = TracksFolder();
      unsigned run = 0;
      for (auto const& found : FindAutosaves(folder))
        if (found.Run >= run)
          run = found.Run < MaxRun ? found.Run + 1 : MaxRun;
      if (run == 0)
        run = 1;
      SYSTEMTIME now;
      GetLocalTime(&now);
      wchar_t stamp[96];
      swprintf_s(stamp, L"autosave %04u %04u-%02u-%02u %02u-%02u-%02u", run, (unsigned)now.wYear, (unsigned)now.wMonth,
        (unsigned)now.wDay, (unsigned)now.wHour, (unsigned)now.wMinute, (unsigned)now.wSecond);
      std::wstring path = folder + L"\\" + stamp + L".camtracks";
      // (a name its .tmp can't be made beside isn't claimed: the write says the path is too long, and nothing is left)
      if (path.size() + 32 >= MAX_PATH)
        return path;
      for (int k = 2; k < 1000; ++k)
      {
        HANDLE claim = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (claim != INVALID_HANDLE_VALUE)
        {
          CloseHandle(claim);
          break;
        }
        if (GetLastError() != ERROR_FILE_EXISTS)
          break;   // (the write says why)
        path = folder + L"\\" + stamp + L" (" + std::to_wstring(k) + L").camtracks";
      }
      return path;
    }

    // A write's .tmp left beside an autosave by another run of the game, named "<an autosave's own name>.<its process
    // id>.tmp", 10 minutes old or more (a fresh one may be another game's, writing now; this run's own is its write's).
    // WriteFileAtomic leaves one only after a whole write whose replace failed, so it holds that run's newest tracks.
    // It's read first, and then (the reviews, 2026-11-30):
    // - read whole: it takes its autosave's place (as its replace would have) when that autosave is one of those kept
    //   (kept: the paths PruneAutosaves keeps) and older, or gone; else it's kept as "<that name> (recovered).camtracks"
    //   (not an autosave's own name: never pruned; Load reads it);
    // - cut short (a crash in its write: FromText's cutShort): deleted;
    // - refused for another reason (a later version's, past the limits): kept as "(recovered)" too, for a version that
    //   reads it;
    // - not read now (held by a program, out of memory): left as it is, for a later run.
    // Any other name is left alone (a Save's .tmp is the user's). Each said in CT.log, by file name, with why; what was
    // kept or put in place is told to the CAMERA tab once (TakeRecovered).
    void PruneLeftTemporaries(std::vector<std::wstring> const& kept)
    {
      std::wstring folder = TracksFolder();
      std::wstring own = L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
      auto stamp = [](FILETIME const& f) { return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; };
      FILETIME nowFile;
      GetSystemTimeAsFileTime(&nowFile);
      unsigned long long now = stamp(nowFile);
      const unsigned long long Old = 10ull * 60ull * 10000000ull;   // (100 ns steps)
      std::vector<std::pair<std::wstring, unsigned long long>> left;   // (name, written)
      WIN32_FIND_DATAW data;
      HANDLE find = FindFirstFileW((folder + L"\\autosave *.camtracks.*.tmp").c_str(), &data);
      if (find == INVALID_HANDLE_VALUE)
        return;
      do
      {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
          continue;
        std::wstring name = data.cFileName;
        // (the pattern can match on a short name: each checked by its own name, "<name>.<digits>.tmp")
        if (name.size() < 6 || _wcsicmp(name.c_str() + name.size() - 4, L".tmp") != 0)
          continue;
        size_t end = name.size() - 4;
        size_t dot = name.find_last_of(L'.', end - 1);
        if (dot == std::wstring::npos || dot + 1 >= end || end - dot - 1 > 10)
          continue;
        bool digits = true;
        for (size_t i = dot + 1; i < end; ++i)
          digits = digits && name[i] >= L'0' && name[i] <= L'9';
        unsigned run = 0;
        if (!digits || _wcsicmp(name.c_str() + dot, own.c_str()) == 0 ||
            !GeneratedAutosave(folder + L"\\" + name.substr(0, dot), run))
          continue;
        unsigned long long written = stamp(data.ftLastWriteTime);
        if (written > now || now - written < Old)
          continue;
        left.push_back({ name, written });
      } while (FindNextFileW(find, &data));
      FindClose(find);

      std::string told;   // (for the CAMERA tab)
      int toldLoadable = 0, toldUnloadable = 0;
      for (auto const& one : left)
      {
        std::wstring const& name = one.first;
        std::wstring temporary = folder + L"\\" + name;
        size_t dot = name.find_last_of(L'.', name.size() - 5);
        std::wstring autosave = folder + L"\\" + name.substr(0, dot);
        std::string shown = FileNameOf(temporary);
        std::string text, error;
        File file;
        Notes notes;
        bool cutShort = false, readable = false, whole = false;
        try
        {
          readable = ReadWholeFile(temporary, text, error);
          whole = readable && FromText(text, file, notes, error, &cutShort);
        }
        catch (...)
        {
          util::log::Write("Camera tracks: %s, left by an earlier run, left as it is (there wasn't the memory to read "
            "it now)", shown.c_str());
          continue;
        }
        if (!readable)
        {
          util::log::Write("Camera tracks: %s, left by an earlier run, left as it is (%s now)", shown.c_str(),
            error.c_str());
          continue;
        }
        if (!whole && cutShort)
        {
          // (FromText's reason, said as a cut once: "it was cut short (...)", or the refusal a cut made)
          std::string why = error.compare(0, 16, "it was cut short") == 0 ? error : "it was cut short (" + error + ")";
          if (DeleteFileW(temporary.c_str()))
            util::log::Write("Camera tracks: %s, left by an earlier run, deleted: %s", shown.c_str(), why.c_str());
          else
            util::log::Write("Camera tracks: %s, left by an earlier run, was cut short, but couldn't be deleted (error "
              "%lu)", shown.c_str(), (unsigned long)GetLastError());
          continue;
        }
        // In its autosave's place: read whole, that autosave one of those kept and older, or gone
        bool isKept = false;
        for (std::wstring const& k : kept)
          isKept = isKept || _wcsicmp(k.c_str(), autosave.c_str()) == 0;
        WIN32_FILE_ATTRIBUTE_DATA there;
        bool autosaveThere = GetFileAttributesExW(autosave.c_str(), GetFileExInfoStandard, &there) != 0;
        bool newer = !autosaveThere || one.second > stamp(there.ftLastWriteTime);
        if (whole && newer && isKept &&
            MoveFileExW(temporary.c_str(), autosave.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
          util::log::Write("Camera tracks: the newest tracks of an earlier run, left in %s (its autosave couldn't be "
            "replaced then), now in %s", shown.c_str(), FileNameOf(autosave).c_str());
          told += (told.empty() ? "" : "; ") + std::string("put in ") + FileNameOf(autosave);
          ++toldLoadable;
          continue;
        }
        // Kept under a name of its own: "... (recovered).camtracks", " (recovered 2)" and on when taken
        bool later = !whole && error.find("made by a later version") != std::string::npos;
        std::string because = !whole ? "this version can't load it (" + error + ")" + (later ? "; kept for a later one" :
          "") :
          !isKept ? "its run's autosave isn't kept (the newest runs' are)" : !newer ? "its autosave there is newer" :
          "it couldn't take its autosave's place";
        std::wstring stem = autosave.substr(0, autosave.size() - 10);   // (without ".camtracks")
        bool done = false;
        DWORD failed = 0;
        for (int k = 1; k < 100 && !done; ++k)
        {
          std::wstring keptAs = stem + (k == 1 ? std::wstring(L" (recovered)") : L" (recovered " + std::to_wstring(k) +
            L")") + L".camtracks";
          if (MoveFileExW(temporary.c_str(), keptAs.c_str(), MOVEFILE_WRITE_THROUGH))
          {
            util::log::Write("Camera tracks: the tracks of an earlier run, left in %s, kept as %s (%s%s)",
              shown.c_str(), FileNameOf(keptAs).c_str(), because.c_str(), whole ? "; Load reads it" : "");
            told += (told.empty() ? "" : "; ") + std::string("kept as ") + FileNameOf(keptAs) + (whole ? "" : later ?
              " (this version can't load it; kept for a later one)" : " (this version can't load it)");
            ++(whole ? toldLoadable : toldUnloadable);
            done = true;
          }
          else
          {
            failed = GetLastError();
            if (failed != ERROR_ALREADY_EXISTS && failed != ERROR_FILE_EXISTS)
              break;
          }
        }
        if (!done)
          util::log::Write("Camera tracks: %s, left by an earlier run, left as it is (it couldn't be renamed: error %lu)",
            shown.c_str(), (unsigned long)failed);
      }
      if (!told.empty())
      {
        std::lock_guard<std::mutex> lock(g_Auto.Mutex);
        g_Auto.Recovered += (g_Auto.Recovered.empty() ? "" : "; ") + told;
        g_Auto.RecoveredLoadable += toldLoadable;
        g_Auto.RecoveredUnloadable += toldUnloadable;
      }
    }

    // The autosaves of the oldest runs deleted while there are more than KeepAutosaves (never keep). An empty one (a
    // name claimed by a run whose writes all failed) takes no kept place: deleted (a game claiming its name this moment
    // makes it again with its write). The .tmp files left by earlier runs are handled first, knowing which autosaves
    // stay (PruneLeftTemporaries: one whose autosave goes is kept as "(recovered)", never deleted with it).
    void PruneAutosaves(std::wstring const& keep)
    {
      std::vector<FoundAutosave> found = FindAutosaves(TracksFolder());
      std::vector<FoundAutosave> written, empties;
      for (FoundAutosave const& f : found)
      {
        if (_wcsicmp(f.Path.c_str(), keep.c_str()) == 0)
          continue;
        if (f.Empty)
        {
          DeleteFileW(f.Path.c_str());
          empties.push_back(f);
        }
        else
          written.push_back(f);
      }
      std::sort(written.begin(), written.end(), [](FoundAutosave const& a, FoundAutosave const& b)
        { return a.Run != b.Run ? a.Run > b.Run : a.Path > b.Path; });
      std::vector<std::wstring> kept = { keep };
      for (size_t i = 0; i < written.size() && i < (size_t)(KeepAutosaves - 1); ++i)
        kept.push_back(written[i].Path);
      // (0.4) an empty claim of a run as new as those kept (its writes all failed: its autosave was never written): its
      // name counts as kept, so a whole .tmp that run left takes it, as one of a kept autosave does
      for (FoundAutosave const& e : empties)
      {
        size_t newer = 0;
        for (FoundAutosave const& w : written)
          newer += w.Run > e.Run ? 1 : 0;
        if (newer < (size_t)(KeepAutosaves - 1))
          kept.push_back(e.Path);
      }
      PruneLeftTemporaries(kept);
      for (size_t i = (size_t)(KeepAutosaves - 1); i < written.size(); ++i)
        DeleteFileW(written[i].Path.c_str());
    }

    void AutosaveWork(std::shared_ptr<File const> data)
    {
      std::string error;
      bool ok = false;
      std::wstring path;
      try
      {
        std::string text;
        Notes notes;
        if (ToText(*data, text, notes, error))
        {
          std::wstring claimed;
          {
            std::lock_guard<std::mutex> lock(g_Auto.Mutex);
            path = g_Auto.RunPath;
            claimed = g_Auto.Claimed;
          }
          bool first = path.empty();
          if (first)
          {
            path = !claimed.empty() ? claimed : NewRunPath();
            std::lock_guard<std::mutex> lock(g_Auto.Mutex);
            g_Auto.Claimed = path;
          }
          ok = WriteFileAtomic(path, text, error);
          if (ok && first)
          {
            {
              std::lock_guard<std::mutex> lock(g_Auto.Mutex);
              g_Auto.RunPath = path;
              g_Auto.Claimed.clear();
            }
            PruneAutosaves(path);
          }
        }
      }
      catch (...)
      {
        ok = false;
        error = "it failed (out of memory?)";
      }
      std::lock_guard<std::mutex> lock(g_Auto.Mutex);
      g_Auto.Running = false;
      g_Auto.HasResult = true;
      g_Auto.Ok = ok;
      g_Auto.Error = error;
    }
  }

  CatmullRomNode V1Defaults()
  {
    CatmullRomNode d;
    d.Position = { 0.f, 0.f, 0.f };
    d.Rotation = { 0.f, 0.f, 0.f, 1.f };
    d.FieldOfView = 60.f;
    d.TimeStamp = 0.f;
    d.Interpolation = Interpolation_Smooth;
    d.MotionBlur = 0.5f;
    d.TimeOfDay = -1.f;
    d.TimeOfDayBackward = false;
    d.Orbit = false;
    d.OrbitYaw = 0.f;
    d.OrbitPitch = 0.f;
    d.OrbitDistance = 0.f;
    d.OrbitFocusSet = false;
    d.OrbitFocus = { 0.f, 0.f, 0.f };
    d.OrbitView = { 0.f, 0.f, 0.f, 1.f };
    d.OrbitWay = 0;
    d.OrbitTurns = 0;
    d.OrbitLift = 0.f;
    d.OrbitBulge = 0.f;
    d.Shake = -1.f;
    d.GameSpeed = -1.f;
    d.Handles = false;
    d.HandlesFree = false;
    d.HandleIn = { 0.f, 0.f, 0.f };
    d.HandleOut = { 0.f, 0.f, 0.f };
    return d;
  }

  void SanitizeNode(CatmullRomNode& n, Notes& notes)
  {
    FixPoint(n.Position, MaxPlace, notes);
    FixRotation(n.Rotation, notes);
    Fix(n.FieldOfView, 1.f, 179.f, 60.f, notes);
    FixInt(n.Interpolation, 0, Interpolation_Count - 1, notes);
    Fix(n.MotionBlur, 0.f, 10.f, 0.5f, notes);   // (the keyframe editor's range; the review, 2026-11-30)
    // The time of day: -1 none; else a clock, wrapped into 0 - 86400 s (a broken one none)
    if (!Finite(n.TimeOfDay))
    {
      n.TimeOfDay = -1.f;
      ++notes.ValuesFixed;
    }
    else if (n.TimeOfDay != -1.f && (n.TimeOfDay < 0.f || n.TimeOfDay > 86400.f))
    {
      double wrapped = std::fmod((double)n.TimeOfDay, 86400.0);
      if (wrapped < 0.0)
        wrapped += 86400.0;
      n.TimeOfDay = (float)wrapped;
      if (!(n.TimeOfDay >= 0.f && n.TimeOfDay <= 86400.f))
        n.TimeOfDay = 0.f;
      ++notes.ValuesFixed;
    }
    // Shake and game speed: -1 none (a broken or negative one none), else within their ranges
    if (!Finite(n.Shake) || (n.Shake < 0.f && n.Shake != -1.f))
    {
      n.Shake = -1.f;
      ++notes.ValuesFixed;
    }
    else if (n.Shake > 1.f)
    {
      n.Shake = 1.f;
      ++notes.ValuesFixed;
    }
    if (!Finite(n.GameSpeed) || (n.GameSpeed < 0.f && n.GameSpeed != -1.f))
    {
      n.GameSpeed = -1.f;
      ++notes.ValuesFixed;
    }
    else if (n.GameSpeed != -1.f)
      Fix(n.GameSpeed, GameSpeedMin, GameSpeedMax, -1.f, notes);
    Fix(n.OrbitYaw, -MaxAngle, MaxAngle, 0.f, notes);
    Fix(n.OrbitPitch, -MaxAngle, MaxAngle, 0.f, notes);
    Fix(n.OrbitDistance, 0.f, MaxOrbitDistance, 0.f, notes);
    FixPoint(n.OrbitFocus, MaxPlace, notes);
    FixRotation(n.OrbitView, notes);
    FixInt(n.OrbitWay, -1, 1, notes);
    FixInt(n.OrbitTurns, 0, 100, notes);
    Fix(n.OrbitLift, -MaxLift, MaxLift, 0.f, notes);
    Fix(n.OrbitBulge, -MaxBulge, MaxBulge, 0.f, notes);
    FixPoint(n.HandleIn, MaxPlace, notes);
    FixPoint(n.HandleOut, MaxPlace, notes);
  }

  void Sanitize(File& file, Notes& notes)
  {
    for (Track& track : file.Tracks)
    {
      bool cut = false;
      std::string name = CleanName(track.Name, cut);
      if (cut)
        ++notes.NamesCut;
      track.Name = name;
      std::vector<CatmullRomNode>& nodes = track.Nodes;
      for (CatmullRomNode& node : nodes)
        SanitizeNode(node, notes);
      if (nodes.empty())
        continue;
      // From 0 s (all moved by the first's time; a broken first one put at 0)
      float first = nodes[0].TimeStamp;
      if (!Finite(first) || first != 0.f)
      {
        if (Finite(first))
          for (CatmullRomNode& node : nodes)
            node.TimeStamp -= first;
        nodes[0].TimeStamp = 0.f;
        ++notes.TracksRebased;
      }
      else
        nodes[0].TimeStamp = 0.f;   // (-0 as +0: the same time)
      // Each at least MinGap after the one before (a broken one MinGap after it), and at most MaxTime unless the one
      // before already is: then MinGap after it (so a second pass changes nothing; near 1e6 s a float's step is
      // 0.0625 s, more than MinGap: then the next float up)
      for (size_t k = 1; k < nodes.size(); ++k)
      {
        float previous = nodes[k - 1].TimeStamp;
        float least = previous + MinGap;
        if (!(least > previous))
          least = std::nextafter(previous, FLT_MAX);
        float t = nodes[k].TimeStamp;
        if (!Finite(t))
        {
          t = least;
          ++notes.ValuesFixed;
        }
        else if (t > MaxTime && t > least)
        {
          t = MaxTime > least ? MaxTime : least;
          ++notes.ValuesFixed;
        }
        else if (t < least)
        {
          t = least;
          ++notes.TimesMoved;
        }
        nodes[k].TimeStamp = t;
      }
    }
    std::vector<int> shots;
    for (int shot : file.Shots)
    {
      if (shot >= 0 && shot < (int)file.Tracks.size() && (int)shots.size() < MaxShots)
        shots.push_back(shot);
      else
        ++notes.ShotsDropped;
    }
    file.Shots = shots;
    if (file.Selected < 0 || file.Selected >= (int)file.Tracks.size())
      file.Selected = 0;
    SanitizeCuts(file.CutsRow, file.CutsOn, file.Cuts, file.CutsEnd, (int)file.Tracks.size(), notes);
    notes.LooksFixed += looks::SanitizeLooks(file.LooksRow, file.LooksOn, file.Looks);
    notes.LightsFixed += tl_lights::SanitizeLights(file.Lights);
    Options& o = file.Opts;
    Fix(o.PlaybackSpeed, 0.1f, 4.f, 1.f, notes);
    Fix(o.DefaultDuration, 0.05f, 3600.f, 3.f, notes);
    FixInt(o.DefaultInterpolation, 0, Interpolation_Count - 1, notes);
  }

  void SanitizeCuts(bool& row, bool& on, std::vector<Cut>& cuts, float& end, int trackCount, Notes& notes)
  {
    if (!row)
    {
      notes.CutsFixed += (int)cuts.size();
      cuts.clear();
      on = false;
      end = 0.f;
      return;
    }
    // (as keyframe times: each MinCutGap after the one before, at most MaxTime unless the one before already is; a
    // second pass changes nothing)
    auto leastAfter = [](float previous)
    {
      float least = previous + MinCutGap;
      return least > previous ? least : std::nextafter(previous, FLT_MAX);
    };
    std::vector<Cut> kept;
    for (Cut const& c : cuts)
    {
      if (c.Track < 0 || c.Track >= trackCount || !Finite(c.Start) || (int)kept.size() >= MaxCuts)
      {
        ++notes.CutsFixed;
        continue;
      }
      Cut k = c;
      float least = kept.empty() ? 0.f : leastAfter(kept.back().Start);
      if (k.Start > MaxTime && k.Start > least)
      {
        k.Start = MaxTime > least ? MaxTime : least;
        ++notes.CutsFixed;
      }
      else if (k.Start < least)
      {
        k.Start = least;
        ++notes.CutsFixed;
      }
      if (k.Start == 0.f)
        k.Start = 0.f;   // (-0 as +0)
      kept.push_back(k);
    }
    cuts = kept;
    if (cuts.empty())
    {
      if (end != 0.f)
        ++notes.CutsFixed;
      end = 0.f;
      return;
    }
    float least = leastAfter(cuts.back().Start);
    if (!Finite(end) || end < least)
    {
      end = least;
      ++notes.CutsFixed;
    }
    else if (end > MaxTime && end > least)
    {
      end = MaxTime > least ? MaxTime : least;
      ++notes.CutsFixed;
    }
  }

  int KeyCount(File const& file)
  {
    int count = 0;
    for (Track const& track : file.Tracks)
      count += (int)track.Nodes.size();
    return count;
  }

  bool ToText(File const& source, std::string& text, Notes& notes, std::string& error)
  {
    text.clear();
    error.clear();
    char why[160];
    int keys = KeyCount(source);
    if (source.Tracks.empty() || (int)source.Tracks.size() > MaxTracks || keys > MaxKeys)
    {
      _snprintf_s(why, sizeof(why), _TRUNCATE, source.Tracks.empty() ? "there are no tracks to save" :
        "there are too many to save (%d tracks, %d keyframes: at most %d and %d)", (int)source.Tracks.size(), keys,
        MaxTracks, MaxKeys);
      error = why;
      return false;
    }
    File file = source;
    Sanitize(file, notes);
    CatmullRomNode const d = V1Defaults();
    Options const& o = file.Opts;
    Append(text, "%s\n", Header);
    text += "# Written by the MEC Cinematic Tools (CAMERA > Camera tracks > Save). A track line starts each track, its "
      "keyframes after it; times in seconds.\n";
    Append(text, "options rotation=%d fov=%d blur=%d timeofday=%d shake=%d gamespeed=%d playback=%.9g between=%.9g "
      "newmove=%s playkey=%s\n", o.LockRotation ? 1 : 0, o.LockFieldOfView ? 1 : 0, o.LockMotionBlur ? 1 : 0,
      o.LockTimeOfDay ? 1 : 0, o.LockShake ? 1 : 0, o.LockGameSpeed ? 1 : 0, (double)o.PlaybackSpeed,
      (double)o.DefaultDuration, MoveWords[o.DefaultInterpolation], o.SequenceOnKey ? "sequence" : "track");
    Append(text, "selected %d\n", file.Selected);
    for (Track const& track : file.Tracks)
    {
      text += "track ";
      text += track.Name;
      text += '\n';
      for (CatmullRomNode const& node : track.Nodes)
        KeyLine(text, node, d);
    }
    for (int shot : file.Shots)
      Append(text, "shot %d\n", shot);
    // (only with the row, so a file without it is written as before; older versions skip these lines and words)
    if (file.CutsRow)
    {
      Append(text, "cuts on=%d end=%.9g\n", file.CutsOn ? 1 : 0, (double)file.CutsEnd);
      for (Cut const& c : file.Cuts)
        Append(text, "cut start=%.9g track=%d\n", (double)c.Start, c.Track);
    }
    // (likewise only with the row; a value's floats comma separated)
    if (file.LooksRow)
    {
      Append(text, "looks on=%d\n", file.LooksOn ? 1 : 0);
      for (looks::Section const& s : file.Looks)
      {
        Append(text, "look start=%.9g length=%.9g in=%.9g out=%.9g weight=%.9g", (double)s.Start, (double)s.Length,
          (double)s.EaseIn, (double)s.EaseOut, (double)s.Weight);
        for (looks::Value const& v : s.Values)
        {
          looks::Field const& field = looks::Fields[v.Field];
          Append(text, " %s=%.9g", field.Key, (double)v.V[0]);
          for (int i = 1; i < field.Floats; ++i)
            Append(text, ",%.9g", (double)v.V[i]);
        }
        text += '\n';
      }
    }
    // (only with lights: a light line, then its keys; the height fog a fog line, then its keys, so an older build
    // skips it)
    int lightCount = 0, lightKeys = 0, fogCount = 0, fogKeys = 0;
    for (tl_lights::Light const& l : file.Lights)
    {
      if (l.Type == tl_lights::Fog)
      {
        Append(text, "fog on=%d\n", l.On ? 1 : 0);
        for (tl_lights::Key const& k : l.Keys)
        {
          tl_lights::State const& s = k.S;
          Append(text, "fogkey time=%.9g ease=%d on=%d density=%.9g falloff=%.9g height=%.9g color=%.9g,%.9g,%.9g "
            "opacity=%.9g start=%.9g cutoff=%.9g", (double)k.Time, k.Ease ? 1 : 0, s.On ? 1 : 0, (double)s.FogDensity,
            (double)s.FogFalloff, (double)s.FogHeight, (double)s.FogColor[0], (double)s.FogColor[1],
            (double)s.FogColor[2], (double)s.FogOpacity, (double)s.FogStart, (double)s.FogCutoff);
          Append(text, " density2=%.9g falloff2=%.9g height2=%.9g sunexponent=%.9g sunstart=%.9g "
            "suncolor=%.9g,%.9g,%.9g", (double)s.Fog2Density, (double)s.Fog2Falloff, (double)s.Fog2Height,
            (double)s.SunExponent, (double)s.SunStart, (double)s.SunColor[0], (double)s.SunColor[1],
            (double)s.SunColor[2]);
          Append(text, " volumetric=%d vdistribution=%.9g valbedo=%.9g,%.9g,%.9g vemissive=%.9g,%.9g,%.9g "
            "vextinction=%.9g vdistance=%.9g vambient=%.9g vsun=%.9g vlamp=%.9g\n", s.Volumetric ? 1 : 0,
            (double)s.VolDistribution, (double)s.VolAlbedo[0], (double)s.VolAlbedo[1], (double)s.VolAlbedo[2],
            (double)s.VolEmissive[0], (double)s.VolEmissive[1], (double)s.VolEmissive[2], (double)s.VolExtinction,
            (double)s.VolViewDistance, (double)s.VolAmbient, (double)s.VolSun, (double)s.VolLamp);
          ++fogKeys;
        }
        ++fogCount;
        continue;
      }
      ++lightCount;
      Append(text, "light type=%d on=%d\n", l.Type, l.On ? 1 : 0);
      for (tl_lights::Key const& k : l.Keys)
      {
        tl_lights::State const& s = k.S;
        Append(text, "lightkey time=%.9g ease=%d on=%d shadows=%d shape=%d place=%.9g,%.9g,%.9g aim=%.9g,%.9g,%.9g",
          (double)k.Time, k.Ease ? 1 : 0, s.On ? 1 : 0, s.Shadows ? 1 : 0, s.Shape ? 1 : 0, (double)s.Place[0],
          (double)s.Place[1], (double)s.Place[2], (double)s.Aim[0], (double)s.Aim[1], (double)s.Aim[2]);
        Append(text, " kelvin=%d color=%.9g,%.9g,%.9g lumens=%.9g radius=%.9g size=%.9g cone=%.9g soft=%.9g shadow=%.9g\n",
          s.Kelvin, (double)s.Color[0], (double)s.Color[1], (double)s.Color[2], (double)s.Lumens, (double)s.Radius,
          (double)s.Size, (double)s.Cone, (double)s.Soft, (double)s.Shadow);
        ++lightKeys;
      }
    }
    // a block a posed character: a character line, then its keyframes file's lines each after "pose "
    int characters = 0, poseLines = 0;
    for (pose_keys::File const& c : file.Characters)
    {
      std::vector<std::string> lines;
      std::string leftWhy;
      if (characters >= MaxCharacters)
        leftWhy = "past " + std::to_string(MaxCharacters);
      else if (pose_keys::ToLines(c, lines, leftWhy))
      {
        text += "character ";
        text += lines.size() > 1 && lines[1].compare(0, 6, "label ") == 0 ? lines[1].substr(6) : std::string();
        text += '\n';
        for (std::string const& line : lines)
        {
          text += "pose ";
          text += line;
          text += '\n';
        }
        ++characters;
        poseLines += (int)lines.size();
        continue;
      }
      ++notes.CharactersLeft;
      notes.CharactersLeftWhy += (notes.CharactersLeftWhy.empty() ? "" : "; ") + (c.Label.empty() ?
        std::string("one with no name") : c.Label) + ": " + leftWhy;
    }
    Append(text, "end tracks=%d keys=%d", (int)file.Tracks.size(), keys);
    if (file.CutsRow)
      Append(text, " cuts=%d", (int)file.Cuts.size());
    if (file.LooksRow)
      Append(text, " looks=%d", (int)file.Looks.size());
    if (lightCount > 0)
      Append(text, " lights=%d lightkeys=%d", lightCount, lightKeys);
    if (fogCount > 0)
      Append(text, " fogs=%d fogkeys=%d", fogCount, fogKeys);
    if (characters > 0)
      Append(text, " characters=%d poselines=%d", characters, poseLines);
    text += '\n';
    return true;
  }

  bool SameCharacters(std::vector<pose_keys::File> const& a, std::vector<pose_keys::File> const& b)
  {
    auto same = [](void const* x, void const* y, size_t n) { return std::memcmp(x, y, n) == 0; };
    if (a.size() != b.size())
      return false;
    for (size_t i = 0; i < a.size(); ++i)
    {
      pose_keys::File const& x = a[i];
      pose_keys::File const& y = b[i];
      if (x.Label != y.Label || x.Skeleton != y.Skeleton || x.Clip != y.Clip || x.OverClip != y.OverClip ||
        !same(&x.Length, &y.Length, sizeof(double)) || x.Loop != y.Loop || !same(&x.Speed, &y.Speed, sizeof(float)) ||
        x.Clock != y.Clock || !same(&x.Start, &y.Start, sizeof(double)) || x.Extra != y.Extra ||
        x.ExtraSkipped != y.ExtraSkipped || x.Bones.size() != y.Bones.size())
        return false;
      for (size_t n = 0; n < x.Bones.size(); ++n)
      {
        pose_keys::FileBone const& p = x.Bones[n];
        pose_keys::FileBone const& q = y.Bones[n];
        if (p.Name != q.Name || p.HasBase != q.HasBase || p.HasStatic != q.HasStatic || p.Keys.size() != q.Keys.size() ||
          !same(p.BaseQ, q.BaseQ, sizeof(p.BaseQ)) || !same(p.BaseT, q.BaseT, sizeof(p.BaseT)) ||
          !same(p.StaticTurn, q.StaticTurn, sizeof(p.StaticTurn)) || !same(p.StaticMove, q.StaticMove,
          sizeof(p.StaticMove)))
          return false;
        for (size_t k = 0; k < p.Keys.size(); ++k)
          if (!same(&p.Keys[k].Time, &q.Keys[k].Time, sizeof(double)) || !same(p.Keys[k].Turn, q.Keys[k].Turn,
            sizeof(p.Keys[k].Turn)) || !same(p.Keys[k].Move, q.Keys[k].Move, sizeof(p.Keys[k].Move)) ||
            p.Keys[k].Ease != q.Keys[k].Ease || p.Keys[k].Auto != q.Keys[k].Auto)
            return false;
      }
    }
    return true;
  }

  bool FromText(std::string const& text, File& out, Notes& notes, std::string& error, bool* cutShort)
  {
    error.clear();
    if (cutShort)
      *cutShort = false;
    // (cut short: refused on a last line with no line end after it, a write that stopped there; see the end too)
    bool unfinished = false;
    auto cut = [&]()
    {
      if (cutShort)
        *cutShort = true;
    };
    File file;
    Notes read;
    if (text.size() > MaxFileBytes)
    {
      error = "it's too big for a camera tracks file";
      return false;
    }
    int lineNumber = 0;
    bool headerSeen = false, endSeen = false, endUnfinished = false;
    int current = -1, keys = 0, endTracks = -1, endKeys = -1;
    std::vector<int> shots;
    // The camera cuts: the cuts line (the row), its cut lines, how many there were, the end line's count of them
    bool cutsRow = false, cutsOn = false;
    float cutsEnd = 0.f;
    std::vector<Cut> cuts;
    int cutLines = 0, endCuts = -1;
    // The Looks row likewise: its looks line, its look lines, the end line's count of them
    bool looksRow = false, looksOn = false;
    std::vector<looks::Section> lookSections;
    int lookLines = 0, endLooks = -1;
    // The lights: light lines, each one's key lines after it, the end line's counts of both
    std::vector<tl_lights::Light> lights;
    int lightLines = 0, lightKeyLines = 0, endLights = -1, endLightKeys = -1;
    bool lightSeen = false, lightKept = false;   // the last light line's light kept (past MaxLights: its keys dropped)
    // the height fog among them: fog lines, each one's key lines after it
    int fogLines = 0, fogKeyLines = 0, endFogs = -1, endFogKeys = -1;
    bool fogSeen = false, lastWasFog = false;   // (lightKept: the last light or fog line's)
    // the posed characters: character lines, each one's pose lines after it, the end line's counts of both
    std::vector<std::pair<std::string, std::vector<std::string>>> blocks;
    int characterLines = 0, poseLines = 0, endCharacters = -1, endPoseLines = -1;
    int selected = 0;
    char why[256];
    // (0.4) cut short only for what a write that stopped on that last line can leave there: a value that doesn't read
    // whole; never a line too long, more after the end line, past the limits or a keyframe before any track (a write
    // cut short never makes those)
    auto fail = [&](std::string const& what, bool cutCanDoIt)
    {
      _snprintf_s(why, sizeof(why), _TRUNCATE, "line %d: %s", lineNumber, what.c_str());
      error = why;
      if (unfinished && cutCanDoIt)
        cut();
      return false;
    };
    CatmullRomNode const defaults = V1Defaults();
    size_t at = 0;
    while (at < text.size())
    {
      size_t end = text.find('\n', at);
      if (end == std::string::npos)
        end = text.size();
      ++lineNumber;
      unfinished = end == text.size();   // (no line end after it: the text's last, unfinished)
      size_t next = end + 1;
      if (end - at > MaxLineBytes)
      {
        size_t lastText = text.find_last_not_of('\0');
        // (0.4.1) after the end line, zero bytes to the end are nothing: the text is whole without them
        if (endSeen && (lastText == std::string::npos || lastText < at))
          break;
        // (0.4.2) the last line, its non-zero part short enough for a line and zero bytes to the end (a write the disk
        // didn't get all of: a power cut keeps a file's size, not its text; its tail lost a page at a time, from
        // inside a line too): read without those zero bytes, as the unfinished last line, however many there are (as a
        // shorter run of them is, below): the rules after it decide whether the text is whole or cut short
        size_t textEnd = lastText == std::string::npos || lastText < at ? at : lastText + 1;
        if (!unfinished || textEnd - at > MaxLineBytes)
          return fail("the line is too long for a camera tracks file", false);
        end = textEnd;
        next = text.size();
      }
      std::string line = text.substr(at, end - at);
      at = next;
      // (0.4.1) the last line with no line end: its zero bytes at the end dropped (a write the disk didn't get all of)
      if (unfinished)
        while (!line.empty() && line.back() == '\0')
          line.pop_back();
      // (every CR at its end: a CRLF file turned to CRLF again has two; the review, 2026-11-30)
      while (!line.empty() && line.back() == '\r')
        line.pop_back();
      // (a UTF-8 mark at the start: a file saved by an editor)
      if (lineNumber == 1 && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB &&
          (unsigned char)line[2] == 0xBF)
        line.erase(0, 3);
      // (only the line's start trimmed: a track's name can end in spaces; the words' values trim their own)
      size_t first = 0;
      while (first < line.size() && IsSpace(line[first]))
        ++first;
      line.erase(0, first);
      if (!headerSeen)
      {
        line = Trimmed(line);
        if (line.empty())
          continue;
        // (0.4) only zero bytes where its first line should be: a write the disk never got (a power cut keeps the
        // file's size, not its text): cut short
        if (line.find_first_not_of('\0') == std::string::npos)
        {
          error = "it was cut short (it holds only zero bytes where its text should be: a write that never reached the "
            "disk)";
          cut();
          return false;
        }
        if (line == Header)
        {
          headerSeen = true;
          continue;
        }
        // (a later version: the stem, then a whole number past 1; anything else after the stem isn't the tools' own)
        if (StartsWith(line, HeaderStem))
        {
          std::string version = line.substr(std::strlen(HeaderStem));
          bool number = !version.empty() && version.size() <= 9;
          for (char c : version)
            number = number && c >= '0' && c <= '9';
          if (number && std::atoi(version.c_str()) > 1)
          {
            error = "it was made by a later version of the tools (camera tracks " + version + "), which this version "
              "can't read";
            return false;
          }
        }
        if (StartsWith(line, PoseHeaderStem))
        {
          error = "that's a pose keyframes file (Pose window > Load), not camera tracks";
          return false;
        }
        error = "it isn't a camera tracks file (its first line isn't the tools' own)";
        if (unfinished && std::string(Header).compare(0, line.size(), line) == 0)
        {
          error = "it was cut short (only part of its first line is there)";
          cut();
        }
        return false;
      }
      if (line.empty() || line[0] == '#')
        continue;
      if (endSeen)
        return fail("there's more after the end line", false);
      size_t space = line.find_first_of(" \t");
      std::string word = line.substr(0, space);
      std::string rest = space == std::string::npos ? std::string() : line.substr(space + 1);
      if (word == "track")
      {
        if ((int)file.Tracks.size() >= MaxTracks)
          return fail("more tracks than a file may hold", false);
        Track track;
        track.Name = rest;   // (cleaned by Sanitize)
        file.Tracks.push_back(std::move(track));
        current = (int)file.Tracks.size() - 1;
      }
      else if (word == "key")
      {
        if (current < 0)
          return fail("a keyframe before any track line", false);
        if (keys >= MaxKeys)
          return fail("more keyframes than a file may hold", false);
        CatmullRomNode node = defaults;
        std::string problem;
        if (!ParseKey(rest, node, read, problem))
          return fail(problem, true);
        file.Tracks[current].Nodes.push_back(node);
        ++keys;
      }
      else if (word == "options")
      {
        std::string problem;
        if (!ParseOptions(rest, file.Opts, read, problem))
          return fail(problem, true);
        file.HasOptions = true;
      }
      else if (word == "selected")
      {
        if (!ParseInt(rest, selected))
          return fail("selected isn't a whole number", true);
      }
      else if (word == "shot")
      {
        int shot = 0;
        if (!ParseInt(rest, shot))
          return fail("a shot isn't a whole number", true);
        if ((int)shots.size() <= MaxShots)
          shots.push_back(shot);
        else
          ++read.ShotsDropped;
      }
      else if (word == "cuts")
      {
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "on")
          {
            if (!ParseBool(f.second, cutsOn))
              return fail("the cuts line's on isn't 0 or 1", true);
          }
          else if (f.first == "end")
          {
            if (!ParseFloats(f.second, &cutsEnd, 1))
              return fail("the cuts line's end isn't a number", true);
          }
          else
            ++unknown;
        }
        read.UnknownWords += unknown;
        cutsRow = true;
      }
      else if (word == "cut")
      {
        Cut c;
        bool hasStart = false, hasTrack = false;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "start")
          {
            if (!ParseFloats(f.second, &c.Start, 1))
              return fail("a cut's start isn't a number", true);
            hasStart = true;
          }
          else if (f.first == "track")
          {
            if (!ParseInt(f.second, c.Track))
              return fail("a cut's track isn't a whole number", true);
            hasTrack = true;
          }
          else
            ++unknown;
        }
        if (!hasStart || !hasTrack)
          return fail("a cut line without its start and track", true);
        read.UnknownWords += unknown;
        ++cutLines;
        if ((int)cuts.size() < MaxCuts)
          cuts.push_back(c);
        else
          ++read.CutsFixed;
      }
      else if (word == "looks")
      {
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "on")
          {
            if (!ParseBool(f.second, looksOn))
              return fail("the looks line's on isn't 0 or 1", true);
          }
          else
            ++unknown;
        }
        read.UnknownWords += unknown;
        looksRow = true;
      }
      else if (word == "look")
      {
        looks::Section s;
        bool hasStart = false, hasLength = false;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          float* number = f.first == "start" ? &s.Start : f.first == "length" ? &s.Length : f.first == "in" ?
            &s.EaseIn : f.first == "out" ? &s.EaseOut : f.first == "weight" ? &s.Weight : nullptr;
          if (number)
          {
            if (!ParseFloats(f.second, number, 1))
              return fail("a look's " + f.first + " isn't a number", true);
            hasStart |= number == &s.Start;
            hasLength |= number == &s.Length;
            continue;
          }
          int field = -1;
          for (int k = 0; k < looks::FieldCount && field < 0; ++k)
            if (f.first == looks::Fields[k].Key)
              field = k;
          if (field < 0)
          {
            ++unknown;   // (a later version's effect: skipped, counted)
            continue;
          }
          looks::Value v;
          v.Field = field;
          if (!ParseFloats(f.second, v.V, looks::Fields[field].Floats))
            return fail("a look's " + f.first + " isn't " + (looks::Fields[field].Floats == 1 ? "a number" :
              std::to_string(looks::Fields[field].Floats) + " numbers"), true);
          s.Values.push_back(v);
        }
        if (!hasStart || !hasLength)
          return fail("a look line without its start and length", true);
        read.UnknownWords += unknown;
        ++lookLines;
        if ((int)lookSections.size() < looks::MaxSections)
          lookSections.push_back(s);
        else
          ++read.LooksFixed;
      }
      else if (word == "light")
      {
        tl_lights::Light l;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "type")
          {
            if (!ParseInt(f.second, l.Type))
              return fail("a light line's type isn't a whole number", true);
          }
          else if (f.first == "on")
          {
            if (!ParseBool(f.second, l.On))
              return fail("a light line's on isn't 0 or 1", true);
          }
          else
            ++unknown;
        }
        read.UnknownWords += unknown;
        ++lightLines;
        if (l.Type == tl_lights::Fog)
        {
          l.Type = tl_lights::Sphere;   // (a fog has its own 'fog' line)
          ++read.LightsFixed;
        }
        // (the light before with no key: dropped now, so it takes none of the MaxLights places)
        if (lightKept && lights.back().Keys.empty())
        {
          lights.pop_back();
          ++read.LightsFixed;
        }
        lightSeen = true;
        lastWasFog = false;
        lightKept = (int)lights.size() < tl_lights::MaxLights;
        if (lightKept)
          lights.push_back(l);
        else
          ++read.LightsFixed;
      }
      else if (word == "lightkey")
      {
        if (!lightSeen)
          return fail("a light key before any light line", false);
        tl_lights::Key k;
        tl_lights::State& s = k.S;
        bool hasTime = false;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          float* numbers = f.first == "time" ? &k.Time : f.first == "place" ? s.Place : f.first == "aim" ? s.Aim :
            f.first == "color" ? s.Color : f.first == "lumens" ? &s.Lumens : f.first == "radius" ? &s.Radius :
            f.first == "size" ? &s.Size : f.first == "cone" ? &s.Cone : f.first == "soft" ? &s.Soft :
            f.first == "shadow" ? &s.Shadow : nullptr;
          bool* flag = f.first == "ease" ? &k.Ease : f.first == "on" ? &s.On : f.first == "shadows" ? &s.Shadows :
            f.first == "shape" ? &s.Shape : nullptr;
          if (numbers)
          {
            int count = numbers == s.Place || numbers == s.Aim || numbers == s.Color ? 3 : 1;
            if (!ParseFloats(f.second, numbers, count))
              return fail("a light key's " + f.first + " isn't " + (count == 1 ? "a number" : "3 numbers"), true);
            hasTime |= numbers == &k.Time;
          }
          else if (flag)
          {
            if (!ParseBool(f.second, *flag))
              return fail("a light key's " + f.first + " isn't 0 or 1", true);
          }
          else if (f.first == "kelvin")
          {
            if (!ParseInt(f.second, s.Kelvin))
              return fail("a light key's kelvin isn't a whole number", true);
          }
          else
            ++unknown;   // (a later version's: skipped, counted)
        }
        if (!hasTime)
          return fail("a light key line without its time", true);
        read.UnknownWords += unknown;
        ++lightKeyLines;
        if (!lastWasFog && lightKept && (int)lights.back().Keys.size() < tl_lights::MaxKeys)   // (after a fog line: dropped)
          lights.back().Keys.push_back(k);
        else
          ++read.LightsFixed;
      }
      else if (word == "fog")
      {
        tl_lights::Light l;
        l.Type = tl_lights::Fog;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "on")
          {
            if (!ParseBool(f.second, l.On))
              return fail("a fog line's on isn't 0 or 1", true);
          }
          else
            ++unknown;
        }
        read.UnknownWords += unknown;
        ++fogLines;
        if (lightKept && lights.back().Keys.empty())
        {
          lights.pop_back();
          ++read.LightsFixed;
        }
        fogSeen = true;
        lastWasFog = true;
        lightKept = (int)lights.size() < tl_lights::MaxLights;
        if (lightKept)
          lights.push_back(l);
        else
          ++read.LightsFixed;
      }
      else if (word == "fogkey")
      {
        if (!fogSeen)
          return fail("a fog key before any fog line", false);
        tl_lights::Key k;
        tl_lights::State& s = k.S;
        bool hasTime = false;
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          float* numbers = f.first == "time" ? &k.Time : f.first == "density" ? &s.FogDensity : f.first == "falloff" ?
            &s.FogFalloff : f.first == "height" ? &s.FogHeight : f.first == "color" ? s.FogColor : f.first == "opacity" ?
            &s.FogOpacity : f.first == "start" ? &s.FogStart : f.first == "cutoff" ? &s.FogCutoff :
            f.first == "density2" ? &s.Fog2Density : f.first == "falloff2" ? &s.Fog2Falloff : f.first == "height2" ?
            &s.Fog2Height : f.first == "sunexponent" ? &s.SunExponent : f.first == "sunstart" ? &s.SunStart :
            f.first == "suncolor" ? s.SunColor : f.first == "vdistribution" ? &s.VolDistribution :
            f.first == "valbedo" ? s.VolAlbedo : f.first == "vemissive" ? s.VolEmissive : f.first == "vextinction" ?
            &s.VolExtinction : f.first == "vdistance" ? &s.VolViewDistance : f.first == "vambient" ? &s.VolAmbient :
            f.first == "vsun" ? &s.VolSun : f.first == "vlamp" ? &s.VolLamp : nullptr;
          bool* flag = f.first == "ease" ? &k.Ease : f.first == "on" ? &s.On : f.first == "volumetric" ? &s.Volumetric :
            nullptr;
          if (numbers)
          {
            int count = numbers == s.FogColor || numbers == s.SunColor || numbers == s.VolAlbedo ||
              numbers == s.VolEmissive ? 3 : 1;
            if (!ParseFloats(f.second, numbers, count))
              return fail("a fog key's " + f.first + " isn't " + (count == 1 ? "a number" : "3 numbers"), true);
            hasTime |= numbers == &k.Time;
          }
          else if (flag)
          {
            if (!ParseBool(f.second, *flag))
              return fail("a fog key's " + f.first + " isn't 0 or 1", true);
          }
          else
            ++unknown;   // (a later version's: skipped, counted)
        }
        if (!hasTime)
          return fail("a fog key line without its time", true);
        read.UnknownWords += unknown;
        ++fogKeyLines;
        if (lastWasFog && lightKept && (int)lights.back().Keys.size() < tl_lights::MaxKeys)
          lights.back().Keys.push_back(k);
        else
          ++read.LightsFixed;
      }
      else if (word == "character")
      {
        ++characterLines;
        blocks.emplace_back(rest, std::vector<std::string>());
      }
      else if (word == "pose")
      {
        if (blocks.empty())
          return fail("a pose line before any character line", false);
        ++poseLines;
        blocks.back().second.push_back(rest);
      }
      else if (word == "end")
      {
        int unknown = 0;
        for (auto const& f : Fields(rest, unknown))
        {
          if (f.first == "tracks")
          {
            if (!ParseInt(f.second, endTracks))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "keys")
          {
            if (!ParseInt(f.second, endKeys))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "cuts")
          {
            if (!ParseInt(f.second, endCuts))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "looks")
          {
            if (!ParseInt(f.second, endLooks))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "lights" || f.first == "lightkeys")
          {
            if (!ParseInt(f.second, f.first == "lights" ? endLights : endLightKeys))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "fogs" || f.first == "fogkeys")
          {
            if (!ParseInt(f.second, f.first == "fogs" ? endFogs : endFogKeys))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else if (f.first == "characters" || f.first == "poselines")
          {
            if (!ParseInt(f.second, f.first == "characters" ? endCharacters : endPoseLines))
              return fail("the end line's counts aren't whole numbers", true);
          }
          else
            ++unknown;   // (a later version's: counted, as any other)
        }
        read.UnknownWords += unknown;
        endSeen = true;
        endUnfinished = unfinished;
      }
      else
        ++read.UnknownLines;
    }
    if (!headerSeen)
    {
      // (0.4.2) nothing but blank lines once the last line's zero bytes were dropped: zero bytes, when it held any, are
      // a write that never reached the disk (a power cut keeps a file's size, not its text)
      error = text.find('\0') != std::string::npos ? "it was cut short (it holds only zero bytes where its text should "
        "be: a write that never reached the disk)" : "it's empty";
      cut();
      return false;
    }
    if (!endSeen)
    {
      error = "it was cut short (its end line is missing: written when the game closed, or copied only in part?)";
      cut();
      return false;
    }
    // (the cuts' count only when the end line has one: a file from an older build has none)
    if (endTracks != (int)file.Tracks.size() || endKeys != keys || (endCuts >= 0 && endCuts != cutLines) ||
      (endCuts < 0 && cutLines > 0) || (endLooks >= 0 && endLooks != lookLines) || (endLooks < 0 && lookLines > 0) ||
      (endLights >= 0 && endLights != lightLines) || (endLights < 0 && lightLines > 0) ||
      (endLightKeys >= 0 && endLightKeys != lightKeyLines) || (endLightKeys < 0 && lightKeyLines > 0) ||
      (endFogs >= 0 && endFogs != fogLines) || (endFogs < 0 && fogLines > 0) ||
      (endFogKeys >= 0 && endFogKeys != fogKeyLines) || (endFogKeys < 0 && fogKeyLines > 0) ||
      (endCharacters >= 0 && endCharacters != characterLines) || (endCharacters < 0 && characterLines > 0) ||
      (endPoseLines >= 0 && endPoseLines != poseLines) || (endPoseLines < 0 && poseLines > 0))
    {
      // (0.4) cut short only when the end line itself has no line end after it (a write that stopped in it); a whole
      // end line means the write finished, and the file was changed after
      if (endUnfinished)
      {
        error = "it was cut short or changed (its end line, the last, has no line end after it, and its counts "
          "aren't what it holds)";
        cut();
      }
      else
        error = "it was changed after it was written (its end line's counts aren't what it holds)";
      return false;
    }
    if (file.Tracks.empty())
    {
      error = "it holds no tracks";
      return false;
    }
    file.Shots = shots;
    file.Selected = selected;
    file.CutsRow = cutsRow;
    file.CutsOn = cutsOn;
    file.CutsEnd = cutsEnd;
    file.Cuts = std::move(cuts);
    file.LooksRow = looksRow;
    file.LooksOn = looksOn;
    file.Looks = std::move(lookSections);
    file.Lights = std::move(lights);
    // (each character's lines read as its keyframes file is; one that doesn't read is left out, named, the rest kept)
    for (auto const& block : blocks)
    {
      pose_keys::File character;
      std::string refused;
      if ((int)file.Characters.size() >= MaxCharacters)
        refused = "past " + std::to_string(MaxCharacters);
      else if (pose_keys::FromLines(block.second, character, refused))
      {
        file.Characters.push_back(std::move(character));
        continue;
      }
      std::string name = Trimmed(block.first);
      ++read.CharactersLeft;
      read.CharactersLeftWhy += (read.CharactersLeftWhy.empty() ? "" : "; ") + (name.empty() ?
        std::string("one with no name") : name) + " (" + refused + (refused.compare(0, 5, "past ") == 0 ? ")" :
        " in its keyframes)");
    }
    Sanitize(file, read);
    out = std::move(file);
    notes = read;
    return true;
  }

  bool WriteFileAtomic(std::wstring const& path, std::string const& text, std::string& error)
  {
    error.clear();
    if (path.empty())
    {
      error = "no file to write";
      return false;
    }
    // (a .tmp of this process's own: two games run at once never write into one)
    std::wstring temporary = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    if (temporary.size() >= MAX_PATH)
    {
      error = "the file's path is too long";
      return false;
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, temporary.c_str(), L"wb") != 0 || f == nullptr)
    {
      error = "the file can't be written there (the folder isn't there or can't be written to)";
      return false;
    }
    bool ok = text.empty() || std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (std::fflush(f) != 0)
      ok = false;
    // (on the disk before it takes the old file's place: a power cut can't leave the new name holding nothing)
    if (ok && _commit(_fileno(f)) != 0)
      ok = false;
    if (std::fclose(f) != 0)
      ok = false;
    if (!ok)
    {
      _wremove(temporary.c_str());
      error = "the file couldn't be written (is the disk full?)";
      return false;
    }
    if (!ReplaceWithTemporary(temporary.c_str(), path.c_str()))
    {
      error = "the file there can't be replaced (read-only, or held by another program; the new tracks are in a .tmp "
        "file beside it)";
      return false;
    }
    return true;
  }

  bool ReadWholeFile(std::wstring const& path, std::string& text, std::string& error)
  {
    error.clear();
    text.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || f == nullptr)
    {
      error = "the file can't be opened";
      return false;
    }
    bool ok = _fseeki64(f, 0, SEEK_END) == 0;
    __int64 size = ok ? _ftelli64(f) : -1;
    if (ok && (size < 0 || size > (__int64)MaxFileBytes))
    {
      std::fclose(f);
      error = size < 0 ? "the file can't be read" : "it's too big for a camera tracks file";
      return false;
    }
    ok = ok && _fseeki64(f, 0, SEEK_SET) == 0;
    if (ok && size > 0)
    {
      text.resize((size_t)size);
      ok = std::fread(&text[0], 1, (size_t)size, f) == (size_t)size;
    }
    std::fclose(f);
    if (!ok)
    {
      text.clear();
      error = "the file can't be read";
      return false;
    }
    return true;
  }

  std::wstring TracksFolder()
  {
    CreateDirectoryW(L"Cinematic Tools", nullptr);
    CreateDirectoryW(FolderW, nullptr);
    return FullPath(FolderW);
  }

  std::string FileNameOf(std::wstring const& path)
  {
    return Utf8Of(NameOf(path));
  }

  bool IsAutosaveName(std::wstring const& path)
  {
    std::wstring name = NameOf(path);
    const wchar_t* const stem = L"autosave ";
    const wchar_t* const ending = L".camtracks";
    size_t s = wcslen(stem), e = wcslen(ending);
    return name.size() >= s + e && _wcsnicmp(name.c_str(), stem, s) == 0 &&
      _wcsicmp(name.c_str() + name.size() - e, ending) == 0;
  }

  bool Ask(int kind, std::wstring const& folder, std::wstring const& name, std::wstring const& path,
    std::shared_ptr<File const> data)
  {
    {
      std::lock_guard<std::mutex> lock(g_Ask.Mutex);
      if (g_Ask.Open)
        return false;
      g_Ask.Open = true;
      g_Ask.Done = false;
      g_Ask.Working = false;
      g_Ask.Kind = kind;
      g_Ask.Result = Answer();
    }
    try
    {
      std::thread(Work, kind, folder, name, path, std::move(data)).detach();
    }
    catch (...)
    {
      std::lock_guard<std::mutex> lock(g_Ask.Mutex);
      g_Ask.Open = false;
      return false;
    }
    return true;
  }

  int Busy()
  {
    std::lock_guard<std::mutex> lock(g_Ask.Mutex);
    return g_Ask.Open ? g_Ask.Kind : -1;
  }

  bool Answered()
  {
    std::lock_guard<std::mutex> lock(g_Ask.Mutex);
    return g_Ask.Open && g_Ask.Done;
  }

  bool Working()
  {
    std::lock_guard<std::mutex> lock(g_Ask.Mutex);
    return g_Ask.Open && !g_Ask.Done && g_Ask.Working;
  }

  bool TakeAnswer(Answer& answer, bool takeLoad)
  {
    std::lock_guard<std::mutex> lock(g_Ask.Mutex);
    if (!g_Ask.Open || !g_Ask.Done)
      return false;
    // (only tracks read wait: a window closed with no file, or a file that couldn't be read, is said at once)
    if (g_Ask.Kind == Kind_Load && !takeLoad && g_Ask.Result.Error.empty() && !g_Ask.Result.Path.empty())
      return false;
    answer = std::move(g_Ask.Result);
    g_Ask.Result = Answer();
    g_Ask.Open = g_Ask.Done = false;
    return true;
  }

  // As the Pose window's (pose_editor::QuietMouse): the first press within 1 s of a file picked with a button down
  // isn't taken by anything on the menu's frame until the buttons are up. A press is seen by its button's down time
  // (0 on its first frame), which the Pose window's own quieting, called first, leaves alone.
  void QuietMouse()
  {
    ImGuiIO& io = ImGui::GetIO();
    bool pressed = false;
    for (int k = 0; k < 3; ++k)
      if (io.MouseDown[k] && io.MouseDownDuration[k] == 0.f)
        pressed = true;
    if (pressed)
    {
      std::lock_guard<std::mutex> lock(g_Ask.Mutex);
      if (g_Ask.QuietUntil != 0 && GetTickCount64() < g_Ask.QuietUntil)
        g_MouseQuiet = true;
      g_Ask.QuietUntil = 0;
    }
    if (!g_MouseQuiet)
      return;
    if (!io.MouseDown[0] && !io.MouseDown[1] && !io.MouseDown[2])
    {
      g_MouseQuiet = false;
      return;
    }
    for (int k = 0; k < 3; ++k)
    {
      io.MouseClicked[k] = false;
      io.MouseDoubleClicked[k] = false;
    }
  }

  bool Autosave(std::shared_ptr<File const> data)
  {
    if (!data)
      return false;
    {
      std::lock_guard<std::mutex> lock(g_Auto.Mutex);
      if (g_Auto.Running)
        return false;
      g_Auto.Running = true;
    }
    try
    {
      std::thread(AutosaveWork, std::move(data)).detach();
    }
    catch (...)
    {
      std::lock_guard<std::mutex> lock(g_Auto.Mutex);
      g_Auto.Running = false;
      return false;
    }
    return true;
  }

  bool TakeRecovered(std::string& said, int* loadable, int* unloadable)
  {
    std::lock_guard<std::mutex> lock(g_Auto.Mutex);
    if (g_Auto.Recovered.empty())
      return false;
    said = g_Auto.Recovered;
    if (loadable)
      *loadable = g_Auto.RecoveredLoadable;
    if (unloadable)
      *unloadable = g_Auto.RecoveredUnloadable;
    g_Auto.Recovered.clear();
    g_Auto.RecoveredLoadable = g_Auto.RecoveredUnloadable = 0;
    return true;
  }

  bool TakeAutosaveResult(bool& ok, std::string& name, std::string& error)
  {
    std::lock_guard<std::mutex> lock(g_Auto.Mutex);
    if (!g_Auto.HasResult)
      return false;
    g_Auto.HasResult = false;
    ok = g_Auto.Ok;
    error = g_Auto.Error;
    name = FileNameOf(g_Auto.RunPath);
    return true;
  }
}
