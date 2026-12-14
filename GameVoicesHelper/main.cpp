// GameVoicesHelper.exe: lists the game's voice lines and makes a sound file of one, from the game's files, outside the
// game, for the tools' Timeline ("+" > Voices > Game lines). Started by the tools' DLL at idle priority in a job of its
// own, or by hand. Read-only on the game's files; writes only to --out and --to.
//
//   GameVoicesHelper.exe list --game "<game folder>" --data "<data root, or empty>" --out "<out folder>"
//   GameVoicesHelper.exe decode --game "<game folder>" --data "<data root, or empty>" --out "<out folder>"
//       --chunk <sha1> --at <offset> --to "<full path of the .wav>"
//   GameVoicesHelper.exe dev-check --game "<game folder>" [--data "<data root>"] --out "<out folder>" [--every <n>]
//   GameVoicesHelper.exe dev-mp3 --game "<game folder>" [--data "<data root>"] --chunk <sha1> --at <offset> --to <file>
// Exit codes: 0 ok; 1 error (result.txt in --out says why); 2 bad arguments; 3 another run holds --out's helper.lock.
#include "Sb.h"
#include "Cas.h"
#include "Voices.h"
#include "Audio.h"
#include "../CT_MirrorsEdge/Camera/VoiceDecode.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

namespace
{
  const int ExitOk = 0, ExitError = 1, ExitBadArgs = 2, ExitLocked = 3;
  const unsigned long long LogCap = 1u << 20;   // helper.log is started again past 1 MB

  struct Args
  {
    std::wstring Command, Game, Data, Out, Chunk, At, To;
    bool HasData = false;
    unsigned Every = 1;
  };

  std::wstring g_Out;
  std::wstring g_Game;

  void Write(DWORD which, std::string const& s)
  {
    HANDLE h = GetStdHandle(which);
    if (!h || h == INVALID_HANDLE_VALUE || s.empty())
      return;
    DWORD mode = 0, n = 0;
    if (GetConsoleMode(h, &mode))
    {
      std::wstring w = sb::Wide(s);
      WriteConsoleW(h, w.data(), (DWORD)w.size(), &n, nullptr);
    }
    else
      WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr);
  }

  void Log(std::string const& line)
  {
    Write(STD_OUTPUT_HANDLE, line + "\n");
    if (g_Out.empty())
      return;
    std::wstring path = sb::Join(g_Out, L"helper.log");
    WIN32_FILE_ATTRIBUTE_DATA a;
    bool restart = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) &&
      (((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow) > LogCap;
    HANDLE h = CreateFileW(path.c_str(), restart ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
      restart ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::string s = sb::Fmt("%04u-%02u-%02u %02u:%02u:%02u ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond) + line + "\r\n";
    DWORD n = 0;
    WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr);
    CloseHandle(h);
  }

  // A file written whole: <path>.tmp, then renamed over path
  bool WriteWhole(std::wstring const& path, void const* data, size_t bytes, std::string& why)
  {
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
      why = sb::Fmt("couldn't be written (error %lu)", GetLastError());
      return false;
    }
    char const* p = (char const*)data;
    size_t left = bytes;
    bool ok = true;
    while (left > 0 && ok)
    {
      DWORD n = 0, ask = left > (1u << 30) ? (1u << 30) : (DWORD)left;
      ok = WriteFile(h, p, ask, &n, nullptr) && n == ask;
      p += n;
      left -= n;
    }
    DWORD error = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok)
    {
      DeleteFileW(tmp.c_str());
      why = sb::Fmt("couldn't be written (error %lu)", error);
      return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
      error = GetLastError();
      DeleteFileW(tmp.c_str());
      why = sb::Fmt("couldn't be put in place (error %lu)", error);
      return false;
    }
    return true;
  }

  void Result(std::string const& line)
  {
    if (g_Out.empty())
      return;
    std::string s = std::string(voices::ListMagic) + " " + line + "\n", why;
    if (!WriteWhole(sb::Join(g_Out, L"result.txt"), s.data(), s.size(), why))
      Write(STD_ERROR_HANDLE, "result.txt " + why + "\n");
  }

  int Fail(char const* word, std::string const& text)
  {
    std::string t = text;
    for (char& c : t)
      if (c == '\n' || c == '\r')
        c = ' ';
    Result(std::string("error ") + word + " " + t);
    Log(std::string("error ") + word + ": " + t);
    return ExitError;
  }

  bool ParseArgs(int argc, wchar_t** argv, Args& a, std::string& why)
  {
    if (argc < 2)
    {
      why = "no command";
      return false;
    }
    a.Command = argv[1];
    for (int k = 2; k < argc; ++k)
    {
      std::wstring s = argv[k];
      auto value = [&](std::wstring& v)
      {
        if (k + 1 >= argc)
          return false;
        v = argv[++k];
        return true;
      };
      std::wstring every;
      bool ok = s == L"--game" ? value(a.Game) : s == L"--data" ? (a.HasData = true, value(a.Data)) :
        s == L"--out" ? value(a.Out) : s == L"--chunk" ? value(a.Chunk) : s == L"--at" ? value(a.At) :
        s == L"--to" ? value(a.To) : s == L"--every" ? value(every) : false;
      if (!ok)
      {
        why = "an argument it doesn't take: " + sb::Utf8(s);
        return false;
      }
      if (!every.empty())
        a.Every = (unsigned)wcstoul(every.c_str(), nullptr, 10);
    }
    if (a.Every == 0)
      a.Every = 1;
    if (a.Game.empty())
    {
      why = "no --game";
      return false;
    }
    bool needOut = a.Command == L"list" || a.Command == L"decode" || a.Command == L"dev-check";
    if (needOut && a.Out.empty())
    {
      why = "no --out";
      return false;
    }
    bool needLine = a.Command == L"decode" || a.Command == L"dev-mp3";
    if (needLine && (a.Chunk.empty() || a.At.empty() || a.To.empty()))
    {
      why = "no --chunk, --at or --to";
      return false;
    }
    if (!needOut && !needLine && a.Command != L"dev-check")
    {
      why = "a command it doesn't know: " + sb::Utf8(a.Command);
      return false;
    }
    return true;
  }

  bool ParseAt(std::wstring const& s, uint64_t& v)
  {
    if (s.empty() || s.size() > 12)
      return false;
    v = 0;
    for (wchar_t c : s)
    {
      if (c < L'0' || c > L'9')
        return false;
      v = v * 10 + (uint64_t)(c - L'0');
    }
    return true;
  }

  char const* WordOf(cas::Fail f)
  {
    return f == cas::Fail::Sharing ? "sharing" : f == cas::Fail::Missing ? "missing" : f == cas::Fail::Memory ? "memory" :
      f == cas::Fail::Io ? "io" : "data";
  }

  // One line's samples (interleaved), its channels and rate, by its stream's codec. mp3Temp: where an EALayer3
  // line's rebuilt MPEG frames are written for Windows' decoder (deleted after).
  bool DecodeLine(cas::Catalog const& cat, cas::Sha1 const& sha, uint64_t at, std::wstring const& mp3Temp,
    std::vector<int16_t>& pcm, audio::SpsHeader& h, uint32_t& lead, char const*& word, std::string& why)
  {
    lead = 0;
    std::vector<uint8_t> stream;
    cas::Fail fail;
    word = "data";
    if (!voices::ReadStream(cat, sha, at, stream, fail, why))
    {
      word = WordOf(fail);
      return false;
    }
    std::vector<audio::SpsBlock> blocks;
    if (!audio::ParseSps(stream.data(), stream.size(), h, blocks, why))
      return false;
    if (h.Codec == audio::Xas1)
      return audio::DecodeXas(h, stream.data(), blocks, pcm, why);
    if (h.Codec != audio::EaLayer3v2Pcm)
    {
      word = "codec";
      why = std::string("its sound is ") + audio::CodecName(h.Codec) + ", which the tools don't read";
      return false;
    }
    std::vector<uint8_t> mp3;
    std::vector<int16_t> stored;
    audio::Eal3Stats st;
    if (!audio::RebuildEal3(h, stream.data(), blocks, mp3, stored, st, why))
      return false;
    if (!st.PcmFirst || !st.ModesZero || st.PcmSamples > h.Samples)
    {
      word = "codec";
      why = "its EALayer3 stream stores PCM in a way the tools don't read (not only at its start)";
      return false;
    }
    std::string w;
    if (!WriteWhole(mp3Temp, mp3.data(), mp3.size(), w))
    {
      word = "io";
      why = "the rebuilt MPEG frames " + w;
      return false;
    }
    voice_decode::Sound s;
    std::string e;
    bool ok = voice_decode::DecodeAs(mp3Temp, 3600.0, voice_decode::AskPcm16, false, s, e);
    DeleteFileW(mp3Temp.c_str());
    if (!ok)
    {
      word = "mpeg";
      why = "Windows' MP3 decoder didn't read its rebuilt frames (" + e + ")";
      return false;
    }
    size_t ch = h.Channels;
    if ((uint32_t)s.Rate != h.Rate || (size_t)s.Channels != ch)
    {
      word = "mpeg";
      why = sb::Fmt("Windows' MP3 decoder gave %d Hz, %d channels; the stream says %u Hz, %u", s.Rate, s.Channels, h.Rate, h.Channels);
      return false;
    }
    // Windows' decoder takes its delay (528 samples measured) off the start; the stored samples line up with the
    // decoder's output as it comes, before that (research: the seam's step is a normal one only there)
    uint64_t full = (uint64_t)st.MpegFrames * 1152, got = s.Pcm.size() / ch, p = st.PcmSamples;
    if (got > full || full - got > p || full < h.Samples)
    {
      word = "mpeg";
      why = sb::Fmt("Windows' MP3 decoder gave %llu samples for %u MPEG frames; the stream says %u",
        (unsigned long long)got, st.MpegFrames, h.Samples);
      return false;
    }
    lead = (uint32_t)(full - got);
    // (the stream's stored samples first: the MPEG decode of those is the decoder's warm-up)
    pcm.assign((size_t)h.Samples * ch, 0);
    std::copy(stored.begin(), stored.end(), pcm.begin());
    for (uint64_t t = p; t < h.Samples; ++t)
      for (size_t c = 0; c < ch; ++c)
        pcm[(size_t)t * ch + c] = s.Pcm[(size_t)(t - lead) * ch + c];
    return true;
  }

  int RunList(Args const& a, sb::Roots const& r)
  {
    ULONGLONG t0 = GetTickCount64();
    std::vector<voices::Row> rows;
    voices::ListStats st;
    std::string why;
    bool sharing = false;
    if (!voices::BuildList(r, rows, st, Log, why, &sharing))
      return Fail(sharing ? "sharing" : "list", why);
    if (rows.empty())
      return Fail("list", sb::Fmt("no line was found that reads (%u damaged)", st.Damaged));
    std::string text = voices::ListText(rows), w;
    if (!WriteWhole(sb::Join(g_Out, L"list.tsv"), text.data(), text.size(), w))
      return Fail("io", "list.tsv " + w);
    double seconds = 0;
    for (voices::Row const& row : rows)
      seconds += row.Seconds;
    Log(sb::Fmt("list: %zu lines (%u with subtitles, %u subtitle ids not in the database), %u waves, %u not waves, %u "
      "damaged, %u without a chunk, %u renamed by their folder, %u of more segments (the first listed), %u superbundles, %.1f s",
      rows.size(), st.WithText, st.MissingTexts, st.Waves, st.NotWaves, st.Damaged, st.NoChunk, st.Renamed, st.MoreSegments, st.Superbundles,
      (GetTickCount64() - t0) / 1000.0));
    Result(sb::Fmt("ok list %zu %u %.0f", rows.size(), st.WithText, seconds));
    (void)a;
    return ExitOk;
  }

  int RunDecode(Args const& a, sb::Roots const& r)
  {
    cas::Sha1 sha;
    uint64_t at = 0;
    if (!voices::ParseSha(sb::Utf8(a.Chunk), sha) || !ParseAt(a.At, at))
      return Fail("args", "--chunk or --at isn't a number the list gives");
    std::wstring to = sb::FullPath(a.To);
    if (to.size() < 5 || CompareStringOrdinal(to.c_str() + to.size() - 4, 4, L".wav", 4, TRUE) != CSTR_EQUAL)
      return Fail("args", "--to isn't a .wav file");
    std::string why;
    bool sharing = false;
    cas::Catalog cat;
    if (!cat.Load(r, std::vector<cas::Sha1>{ sha }, why, &sharing))
      return Fail(sharing ? "sharing" : "catalog", why);
    std::vector<int16_t> pcm;
    audio::SpsHeader h;
    char const* word = "data";
    uint32_t lead = 0;
    if (!DecodeLine(cat, sha, at, sb::Join(g_Out, L"decode.mp3"), pcm, h, lead, word, why))
      return Fail(word, why);
    std::vector<uint8_t> wav = audio::WavBytes(pcm, h.Channels, h.Rate);
    std::string w;
    if (!WriteWhole(to, wav.data(), wav.size(), w))
      return Fail("io", "the sound file " + w);
    Log(sb::Fmt("decode: %s at %llu: %u samples, %u channels, %u Hz, %s (decoder delay %u)", sha.Hex().c_str(),
      (unsigned long long)at, h.Samples, h.Channels, h.Rate, audio::CodecName(h.Codec), lead));
    Result(sb::Fmt("ok decode %u %u %u %s", h.Samples, h.Channels, h.Rate, audio::CodecName(h.Codec)));
    return ExitOk;
  }

  // Every k-th line decoded in memory (nothing written but the temporary MPEG file): counts by codec, failures
  int RunCheck(Args const& a, sb::Roots const& r)
  {
    std::vector<voices::Row> rows;
    voices::ListStats st;
    std::string why;
    if (!voices::BuildList(r, rows, st, Log, why))
      return Fail("list", why);
    std::vector<cas::Sha1> wanted;
    for (voices::Row const& row : rows)
    {
      cas::Sha1 s;
      if (voices::ParseSha(row.Chunk, s))
        wanted.push_back(s);
    }
    cas::Catalog cat;
    if (!cat.Load(r, wanted, why))
      return Fail("catalog", why);
    unsigned xas = 0, eal3 = 0, failed = 0, offBy = 0;
    double worst = 0;
    for (size_t k = 0; k < rows.size(); k += a.Every)
    {
      voices::Row const& row = rows[k];
      cas::Sha1 s;
      voices::ParseSha(row.Chunk, s);
      std::vector<int16_t> pcm;
      audio::SpsHeader h;
      char const* word = "data";
      uint32_t lead = 0;
      if (!DecodeLine(cat, s, row.At, sb::Join(g_Out, L"decode.mp3"), pcm, h, lead, word, why))
      {
        ++failed;
        Log(sb::Fmt("check: %s %s: %s %s", row.Name.c_str(), row.Key.c_str(), word, why.c_str()));
        continue;
      }
      (h.Codec == audio::Xas1 ? xas : eal3) += 1;
      double secs = h.Rate ? (double)h.Samples / h.Rate : 0;
      double d = secs > row.Seconds ? secs - row.Seconds : row.Seconds - secs;
      if (d > worst)
        worst = d;
      if (d > 0.05)
        ++offBy;
      if (h.Channels != row.Channels)
        Log(sb::Fmt("check: %s %s: %u channels, the list says %u", row.Name.c_str(), row.Key.c_str(), h.Channels, row.Channels));
    }
    Log(sb::Fmt("check: %zu lines listed; decoded %u XAS, %u EALayer3, %u failed; length vs the list: %u off by more than "
      "0.05 s, worst %.3f s", rows.size(), xas, eal3, failed, offBy, worst));
    Result(sb::Fmt("ok check %u %u %u %u %.3f", xas, eal3, failed, offBy, worst));
    return failed ? ExitError : ExitOk;
  }

  int RunMp3(Args const& a, sb::Roots const& r)
  {
    cas::Sha1 sha;
    uint64_t at = 0;
    if (!voices::ParseSha(sb::Utf8(a.Chunk), sha) || !ParseAt(a.At, at))
      return Fail("args", "--chunk or --at isn't a number the list gives");
    std::string why;
    cas::Catalog cat;
    if (!cat.Load(r, std::vector<cas::Sha1>{ sha }, why))
      return Fail("catalog", why);
    std::vector<uint8_t> stream, mp3;
    std::vector<int16_t> stored;
    cas::Fail fail;
    audio::SpsHeader h;
    std::vector<audio::SpsBlock> blocks;
    audio::Eal3Stats st;
    if (!voices::ReadStream(cat, sha, at, stream, fail, why) || !audio::ParseSps(stream.data(), stream.size(), h, blocks, why) ||
      !audio::RebuildEal3(h, stream.data(), blocks, mp3, stored, st, why))
      return Fail("data", why);
    std::string w;
    if (!WriteWhole(sb::FullPath(a.To), mp3.data(), mp3.size(), w))
      return Fail("io", w);
    Log(sb::Fmt("dev-mp3: %u frames, %u granules, %u MPEG frames, %u PCM frames (%u samples), most main %u, most back %u, "
      "pcm first %d, modes zero %d", st.Frames, st.Granules, st.MpegFrames, st.PcmFrames, st.PcmSamples, st.MostMainBytes,
      st.MostBack, st.PcmFirst ? 1 : 0, st.ModesZero ? 1 : 0));
    return ExitOk;
  }
}

int wmain(int argc, wchar_t** argv)
{
  Args a;
  std::string why;
  if (!ParseArgs(argc, argv, a, why))
  {
    Write(STD_ERROR_HANDLE, "GameVoicesHelper: " + why + "\n");
    return ExitBadArgs;
  }
  HANDLE lock = INVALID_HANDLE_VALUE;
  if (!a.Out.empty())
  {
    g_Out = sb::FullPath(a.Out);
    CreateDirectoryW(g_Out.c_str(), nullptr);
    lock = CreateFileW(sb::Join(g_Out, L"helper.lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock == INVALID_HANDLE_VALUE)
    {
      Write(STD_ERROR_HANDLE, "GameVoicesHelper: another run holds helper.lock\n");
      g_Out.clear();
      return ExitLocked;
    }
  }
  int code = ExitError;
  try
  {
    sb::Roots r;
    g_Game = sb::FullPath(a.Game);
    if (!sb::FindRoots(a.Game, a.HasData ? a.Data : std::wstring(), r, why))
      code = Fail("game", why);
    else if (a.Command == L"list")
      code = RunList(a, r);
    else if (a.Command == L"decode")
      code = RunDecode(a, r);
    else if (a.Command == L"dev-check")
      code = RunCheck(a, r);
    else
      code = RunMp3(a, r);
  }
  catch (std::bad_alloc const&)
  {
    code = Fail("memory", "out of memory");
  }
  if (lock != INVALID_HANDLE_VALUE)
    CloseHandle(lock);
  return code;
}
