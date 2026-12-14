#pragma once
// GameAnimsHelper: the game's clip codecs, decoded from an animation asset's fields (a gd::Object, read during
// gd::Visitor::OnObject): RAW, FRAM (one pose), DCT and VBR. CURV isn't decoded (its rotation form is unknown).
// Written from the format facts in the Game animations design (GameAnims_2026-11-25\design_round\final.md, 4.7), the
// research's decoders (antdata\animdecode.py, skeptic\s12_dct_try.py, vbr\vbr.py, ported 1:1) and the Python reference
// ref\ref_dump.py that the install tests compare with. The bases (DCT, VBR) are cosines computed here.
//
// Output (Clip): KeyTimes (frames), then the channels: every quat, then every vec3 (float channels are dropped and
// counted). Values are channel-major: a quat's Keys x 4 floats (x y z w), a vec3's Keys x 3 (x y z); a channel the
// codec holds constant is repeated for every key. Values are computed in double and stored as float; quats are
// checked for unit length (in double, from the float values), then normalised with Normalise. WorstQuat is the worst
// | |q| - 1 | before normalising, constants included.
//
// Channel order and DofIndex (an index into the asset's ChannelToDofAsset.DofIds):
//   RAW:  animated quats (k < QuatCount: MappingIndices[k]), constant quats (ConstData order: MappingIndices[Q+V+F+j]),
//         animated vec3s (MappingIndices[Q+j]), constant vec3s (MappingIndices[Q+V+F+CQ+j]);
//   FRAM: quats k, then vec3s Q + j (the DofIds order);
//   DCT:  quats i < NumQuats, then vec3s NumQuats + j;
//   VBR:  animated quats, constant quats, animated vec3s, constant vec3s, each by its ConstChanMap walk (Flags & 8:
//         animated channel j -> j).
// The DofIds count is checked by the caller (the ChannelToDofAsset may be in another bank or later in the stream):
// CheckDofs, with DofsWanted / DofsExact.
#include "Gd.h"
#include <cstdint>
#include <string>
#include <vector>

namespace decode
{
  enum ChannelKind : uint8_t { KindQuat = 0, KindVec3 = 1 };

  // Informational checks (the clip still decodes): Clip::Notes bits.
  enum Note : uint32_t
  {
    NoteKeyOrder = 1,       // RAW: its key times don't start at 0, rise and end on EndFrame (fatal for DCT and VBR)
    NoteQuatNorm = 2,       // FRAM: a quaternion more than 0.01 from unit length (4.7 gives FRAM no tolerance)
  };

  struct Clip
  {
    uint32_t Keys = 0;
    std::vector<uint16_t> KeyTimes;
    struct Channel { uint16_t DofIndex; uint8_t Kind; };
    std::vector<Channel> Channels;
    std::vector<float> Values;
    uint32_t FloatsDropped = 0;
    float WorstQuat = 0.f;
    bool Cycle = false;           // RAW and DCT have the field; FRAM and VBR don't (false)
    // Part 3a's additions
    uint32_t Codec = 0;           // its CodecType field
    uint16_t EndFrame = 0;
    float TrimOffset = 0.f;
    uint32_t Quats = 0, Vecs = 0; // Channels = Quats quats, then Vecs vec3s
    uint32_t DofsWanted = 0;      // the DofIds count it needs: exactly (DofsExact), or at least (RAW: its largest index + 1)
    bool DofsExact = false;
    uint32_t Notes = 0;
    void Clear();                 // empties it (keeping the vectors' memory for the next clip)
  };

  bool Raw(gd::Object const& a, Clip& o, std::string& why);
  bool Frame(gd::Object const& a, Clip& o, std::string& why);
  bool Dct(gd::Object const& a, Clip& o, std::string& why);
  bool Vbr(gd::Object const& a, Clip& o, std::string& why);
  // By the object's type name (RawAnimationAsset, FrameAnimationAsset, DctAnimationAsset, VbrAnimationAsset);
  // false for any other (CurveAnimationAsset: "clips stored as curves aren't read yet").
  bool Any(gd::Object const& a, Clip& o, std::string& why);

  // The DofIds count of the clip's ChannelToDofAsset against what the clip needs:
  // "its channel map has %u DOFs, not %u" (exact) or "its channel map points past its %u DOFs" (RAW).
  bool CheckDofs(Clip const& c, uint32_t dofCount, std::string& why);

  // q * (1 / sqrt(x x + y y + z z + w w)), in double, stored as float. The install tests normalise the reference's
  // quats with this same function.
  void Normalise(float q[4]);
  double QuatError(float const q[4]);   // | |q| - 1 |, in double

  // The pieces, for the tests.
  namespace detail
  {
    // DCT: one bit string read MSB-first from byte 0, bit 7; width-bit two's-complement values (width 0 -> 0).
    class MsbBits
    {
    public:
      MsbBits(uint8_t const* data, size_t bytes) : m_D(data), m_Bits((uint64_t)bytes * 8) {}
      bool Read(uint32_t width, int64_t& v);   // false past the end (nothing read); width <= 32
      uint64_t Used() const { return m_P; }
      uint64_t Bits() const { return m_Bits; }
    private:
      uint8_t const* m_D;
      uint64_t m_Bits, m_P = 0;
    };

    // VBR: a frame block's body (the bytes after its 3 header bytes), reversed, then read LSB-first: bit p is bit
    // (p & 7) of reversed byte p >> 3. Bits past the end read as 0 (and still count: Used() > Bits() then).
    class LsbReversedBits
    {
    public:
      LsbReversedBits(uint8_t const* body, size_t bytes) : m_D(body), m_N(bytes) {}
      uint32_t Read(uint32_t width);           // width <= 24
      uint64_t Used() const { return m_P; }
      uint64_t Bits() const { return (uint64_t)m_N * 8; }
    private:
      uint8_t const* m_D;
      size_t m_N;
      uint64_t m_P = 0;
    };

    // VBR key frames: Flags & 2: key k at frame k. Else the table's bytes alternate: entry i even, a run of e keys
    // on consecutive frames (then t += e - 1); entry i odd, a gap (t += e + 1); t starts at 0. Frames as int64 (a
    // damaged table can go below 0). count: the keys the table gives, also when it isn't N.
    void VbrKeyFrames(uint8_t const* table, size_t bytes, bool flag2, uint32_t n, std::vector<int64_t>& frames, uint64_t& count);
  }
}
