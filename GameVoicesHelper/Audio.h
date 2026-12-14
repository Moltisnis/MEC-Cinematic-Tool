#pragma once
// GameVoicesHelper: the game's sound streams (EA "SPS": a 0x48 header block, 0x44 data blocks, a 0x45 end block)
// and their codecs used by the voice lines: EA-XAS v1 (decoded here to 16-bit samples) and EALayer3 v2 "PCM"
// (rebuilt here into MPEG-1 Layer III frames plus the samples the stream stores as PCM). Ported from the research's
// readers (Research_3g\eaac.py, eal3.py); the XAS layout is FFmpeg's adpcm_ea_xas, the EALayer3 frame layout
// vgmstream's ealayer3.c (both read, not copied).
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace audio
{
  enum Codec : uint32_t { Xas1 = 4, EaLayer3v2Pcm = 6 };
  char const* CodecName(uint32_t codec);

  struct SpsHeader
  {
    uint32_t Version = 0, Codec = 0, Channels = 0, Rate = 0, Type = 0, Loop = 0, Samples = 0, HeaderBytes = 0;
  };
  struct SpsBlock { uint32_t Samples; size_t At, Bytes; };   // a data block's sample count and its payload's place

  // Where a stream starting at the buffer's first byte ends, as its bytes arrive: Step returns 1 when the end
  // block is in (End: the stream's bytes, the end block's 4 included), 0 when it needs more, -1 when the bytes
  // aren't a stream (why)
  class SpsScan
  {
  public:
    int Step(uint8_t const* d, size_t n, std::string& why);
    size_t End = 0;
  private:
    size_t m_P = 0;
    bool m_Head = false;
  };

  // The whole stream [d, d + n): its header and data blocks (false with why when it doesn't read)
  bool ParseSps(uint8_t const* d, size_t n, SpsHeader& h, std::vector<SpsBlock>& blocks, std::string& why);

  // EA-XAS v1: interleaved 16-bit samples, cut to the header's count (fewer in the blocks: false)
  bool DecodeXas(SpsHeader const& h, uint8_t const* d, std::vector<SpsBlock> const& blocks, std::vector<int16_t>& pcm,
    std::string& why);

  struct Eal3Stats
  {
    uint32_t Frames = 0, Granules = 0, MpegFrames = 0, PcmFrames = 0, PcmSamples = 0;
    uint32_t MostMainBytes = 0, MostBack = 0;
    bool PcmFirst = true;        // every frame with PCM comes before the first frame without
    bool ModesZero = true;       // every extended frame's offset mode and offset are 0
  };
  // EALayer3 v2: the MPEG-1 Layer III frames (320 kbps, the bit reservoir used) and the stored PCM samples
  // (interleaved, in the stream's order)
  bool RebuildEal3(SpsHeader const& h, uint8_t const* d, std::vector<SpsBlock> const& blocks, std::vector<uint8_t>& mp3,
    std::vector<int16_t>& stored, Eal3Stats& st, std::string& why);

  // A 16-bit PCM WAV file's bytes (44-byte header)
  std::vector<uint8_t> WavBytes(std::vector<int16_t> const& pcm, uint32_t channels, uint32_t rate);
}
