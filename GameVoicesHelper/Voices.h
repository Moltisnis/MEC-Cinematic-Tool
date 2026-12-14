#pragma once
// GameVoicesHelper: the list of the game's voice lines (one row per English or not-localized variation of each
// SoundWaveAsset under me_sound/vo/, with its subtitle text from the game's loc database), and the reading of one
// line's sound stream from its chunk. Read-only on the game's files.
#include "Sb.h"
#include "Cas.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace voices
{
  struct Row
  {
    std::string Key;             // the wave's instance GUID (32 hex digits) "." its variation index
    std::string File;            // the sound file's name: "Game - <name>[ #n].wav"
    std::string Name;            // the wave's ebx name (me_sound/vo/...)
    std::string Category;        // the name's third part (missions, auto, ...)
    uint32_t Variation = 0, Variations = 0;   // its number in its language (from 1), of how many
    uint32_t Channels = 0;
    double Seconds = 0;          // its first segment's length, as the wave says it (the stream a decode reads)
    std::string Chunk;           // its chunk's sha1 (40 lower-case hex digits)
    uint32_t At = 0;             // its sound stream's offset in the chunk
    std::string Text;            // its subtitles, " | " between them ("" none; "?" for an id the database lacks)
    uint32_t Index = 0;          // its variation index in the wave (Key's)
    std::string Guid;            // the wave's instance GUID (Key's first part)
  };

  struct ListStats
  {
    uint32_t Superbundles = 0, Waves = 0, NotWaves = 0, Damaged = 0, NoChunk = 0, OtherLanguages = 0;
    uint32_t WithText = 0, MissingTexts = 0, Renamed = 0, MoreSegments = 0;
  };

  typedef std::function<void(std::string const&)> Log;

  // Every row, in name order (byte order), each wave's variations in order. A wave that doesn't read is left out
  // with a log line (Damaged). false: the game's files couldn't be listed or read (why).
  bool BuildList(sb::Roots const& r, std::vector<Row>& rows, ListStats& st, Log const& log, std::string& why,
    bool* sharing = nullptr);

  // list.tsv's bytes: "MECGVH1\tlist\t1\tEnglish\t<rows>", then a row a line, tab-separated: key, file, name,
  // category, variation, variations, channels, seconds (%.3f), chunk, at, text
  std::string ListText(std::vector<Row> const& rows);
  const char ListMagic[] = "MECGVH1";

  // The chunk's logical size (a whole entry's block sizes added up); false when it is a patch or not there
  bool LogicalSize(cas::Catalog const& c, cas::Sha1 const& sha, uint64_t& size, std::string& why);

  // The sound stream at at in the chunk, from its header block to its end block (the chunk read only that far)
  bool ReadStream(cas::Catalog const& c, cas::Sha1 const& sha, uint64_t at, std::vector<uint8_t>& out,
    cas::Fail& fail, std::string& why);
  const size_t MaxStreamBytes = 64u << 20;

  // The game's text id hash: h = 0xFFFFFFFF; h = h * 33 + byte, over the id in upper case
  uint32_t TextIdHash(std::string const& id);
  // A loc text's bytes as UTF-8, by the histogram chunk's table (bytes under 0x80 as they are)
  std::string LocText(uint8_t const* raw, size_t n, std::vector<uint16_t> const& table);

  bool ParseSha(std::string const& hex, cas::Sha1& s);
}
