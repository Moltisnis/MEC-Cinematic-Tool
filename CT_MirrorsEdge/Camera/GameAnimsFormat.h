#pragma once
// The Game animations cache: the layout of index.bin and clips.bin in <game>\Cinematic Tools\GameAnimations.
// Written by GameAnimsHelper.exe from the game's own files on the user's PC; read by the tools' DLL (Pose window,
// Game animations tab). Shared by the DLL, the helper and the tests: C++14, no Windows headers.
// Little-endian, packed, every size checked below. CRC-32 is zlib's (reflected 0xEDB88320, init and xorout
// 0xFFFFFFFF), so Python's zlib.crc32 gives the same value. Sections are 16-aligned; strings are UTF-8, 0-terminated.
// Nothing of the game's is in this file: only the cache's own layout.
#include <cstddef>
#include <cstdint>

namespace game_anims_format
{
  const uint32_t FormatVersion = 1;
  const uint32_t DecoderVersion = 1;            // 1: RAW, FRAM, DCT, VBR (CURV not read)
  const uint32_t NoString = 0xFFFFFFFFu;
  const uint16_t NameUnnamed = 0x3FFF;

  // One u16 per blob channel in a row's list: bits 0-13 the joint name id (into Names), bits 14-15 the role.
  enum ListBits : uint16_t
  {
    NameMask = 0x3FFF,
    RoleTurn = 0x0000,        // a quat on "<joint>.q"
    RoleMove = 0x4000,        // a vec3 on "<joint>.t"
    RoleNotPlayed = 0x8000,   // a quat or vec3 on any other slot (".s" scale, or not a joint)
    RoleMask = 0xC000
  };

  enum Status : uint8_t
  {
    StatusPlayable = 0,
    StatusNotYetCurv = 1,
    StatusNoData = 2,
    StatusBankFailed = 3,
    StatusDecodeFailed = 4,
    StatusUnnamed = 5,        // no turn channel could be named
    StatusEmpty = 6           // no turn channel at all (only weights, scales or other)
  };

  enum Kind : uint32_t
  {
    KindAdditive = 1,         // Modes & 4
    KindLoopFlag = 2,         // Modes & 8
    KindDialog = 4,           // name starts "VO_"
    KindFirstPerson = 8,      // name ends "_1p"
    KindTravels = 16,         // an AITrajectory.q or .t channel moves
    KindSinglePose = 32,      // FRAM, Keys == 1, or no moving channel
    KindOddTimeScale = 64,    // (FPS, TimeScale) neither (30, 0.5) nor (60, 1)
    KindTicksTrim = 128,      // NumTicks*TimeScale == EndFrame - TrimOffset (within 0.01), != EndFrame
    KindTicksOther = 256,     // NumTicks*TimeScale differs from both
    KindTrimmed = 512,        // TrimOffset != 0
    KindCycle = 1024,
    KindSomeUnnamed = 2048
  };

  enum Codec : uint32_t
  {
    CodecRaw = 0x52415720,    // "RAW "
    CodecDct = 0x44435420,    // "DCT "
    CodecVbr = 0x56425220,    // "VBR "
    CodecFram = 0x4652414D,   // "FRAM"
    CodecCurv = 0x43555256    // "CURV"
  };

  // The tools' own groups, guessed from the clips' names (the game doesn't group them). Defined in GameAnimsCache.cpp.
  const int GroupCount = 18;
  extern char const* const GroupNames[GroupCount];
  uint32_t GroupsOf(char const* name);   // bit g set for GroupNames[g]; "Other" (the last) when no other matches

  uint32_t Crc32(void const* data, size_t bytes, uint32_t crc = 0);   // crc: a previous result, to continue

#pragma pack(push, 1)
  struct IndexHeader                      // 128 B at 0 of index.bin
  {
    char Magic[8];                        // "MECGAI1\0"
    uint32_t FormatVersion, DecoderVersion;
    uint64_t BuildId, ClipsBytes, MadeAt; // BuildId == clips.bin's; MadeAt: FILETIME, UTC
    uint32_t FileBytes;
    uint32_t StringsOffset, StringsBytes, NamesOffset, NamesCount, BanksOffset, BanksCount,
             StampsOffset, StampsCount, RowsOffset, RowsCount, ListsOffset, ListsCount;
    uint32_t DataRoot, ToolsVersion;      // string offsets ("" = the game folder)
    uint32_t PlayableRows, BodyCrc;       // BodyCrc: bytes [128, FileBytes)
    uint8_t Reserved[16];
    uint32_t HeaderCrc;                   // bytes [0, 124)
  };

  struct BankRec                          // 64 B
  {
    uint32_t Name, Bundle;                // string offsets
    uint8_t Sha1[20];
    uint8_t Side;                         // 0 Data, 1 Patch
    uint8_t Status;                       // 0 read, 1 failed, 2 stub, 3 skipped
    uint8_t FailKind;                     // 0 none, 1 sharing, 2 missing, 3 blockkind, 4 sizes, 5 gd, 6 io, 7 other
    uint8_t Reserved0;
    uint64_t OriginalSize;
    uint32_t Why, Anims, Controllers, ReadMs;   // Why: string offset (or NoString)
    uint8_t Reserved[8];
  };

  struct StampRec                         // 32 B
  {
    uint32_t Path, Reserved0;             // string offset; relative to the game folder when under it
    uint64_t Size, LastWrite, Reserved1;  // LastWrite: FILETIME
  };

  struct RowRec                           // 128 B, one per ClipControllerAsset
  {
    uint32_t Name, Controller, Target, Why;     // string offsets: anim __name, controller __name, Target's __name (or NoString), why (or NoString)
    uint16_t Bank, AnimBank;                    // indices into Banks; AnimBank 0xFFFF: none
    uint32_t ControllerId, AnimId, Codec;
    uint8_t AntRef[8];                          // the export table's hash (a diagnostic only)
    uint8_t Status, Duplicate;                  // Duplicate: 0 unique, else 1, 2, ... among rows of the same name
    uint16_t EndFrame;
    uint32_t Keys, Kinds, Groups;
    float Fps, TimeScale, NumTicks, TickOffset, TrimOffset, Distance;
    uint32_t Modes;
    uint32_t ListStart;                         // index into Lists: ListCount u16 entries, the blob's channels in order
    uint16_t Turns, MovingTurns, Moves, MovingMoves, NotPlayed, Unnamed, ListCount, FloatsDropped;
    uint64_t DataOffset;                        // into clips.bin (0: no blob)
    uint32_t DataBytes, DataCrc;
    float WorstQuat;                            // the largest | |q| - 1 | seen before normalising
    uint32_t AnimSerial;
  };

  struct ClipsHeader                      // 64 B at 0 of clips.bin
  {
    char Magic[8];                        // "MECGAD1\0"
    uint32_t FormatVersion, DecoderVersion;
    uint64_t BuildId, FileBytes;
    uint32_t Blobs;
    uint8_t Reserved[24];
    uint32_t HeaderCrc;                   // bytes [0, 60)
  };

  struct BlobHeader                       // 32 B at a row's DataOffset
  {
    uint32_t Magic;                       // BlobMagic
    uint32_t AnimSerial, Keys;
    uint16_t Quats, Vecs, MovingQuats, MovingVecs;
    uint32_t RowFloats;                   // 4 MovingQuats + 3 MovingVecs
    uint32_t ConstFloats;                 // 4 (Quats - MovingQuats) + 3 (Vecs - MovingVecs)
    uint32_t Reserved;
  };

  struct BlobChannel                      // 8 B
  {
    uint8_t Kind;                         // 0 quat, 1 vec3
    uint8_t Moving;                       // 1: Offset is its column in a key row; 0: Offset is its first float in Const
    uint16_t Reserved;
    uint32_t Offset;
  };
#pragma pack(pop)

  const uint32_t BlobMagic = 0x314C4347u; // "GCL1"

  // Blob layout, after the BlobHeader:
  //   1. BlobChannel[Quats + Vecs], quats first;
  //   2. u16 KeyTimes[Keys] (frames), padded to 4 bytes;
  //   3. f32 Const[ConstFloats]: turns xyzw, moves xyz;
  //   4. f32 Rows[Keys * RowFloats], key-major;
  //   5. u32 Crc of everything from Magic up to this field.
  // Blob bytes = 32 + 8C + 4 ceil(Keys/2) + 4 ConstFloats + 4 Keys RowFloats + 4, with C = Quats + Vecs.
  inline uint64_t BlobBytes(uint32_t keys, uint32_t channels, uint32_t constFloats, uint32_t rowFloats)
  {
    return 32ull + 8ull * channels + 4ull * ((keys + 1ull) / 2ull) + 4ull * constFloats + 4ull * keys * rowFloats + 4ull;
  }

  static_assert(sizeof(IndexHeader) == 128, "IndexHeader is 128 bytes");
  static_assert(sizeof(BankRec) == 64, "BankRec is 64 bytes");
  static_assert(sizeof(StampRec) == 32, "StampRec is 32 bytes");
  static_assert(sizeof(RowRec) == 128, "RowRec is 128 bytes");
  static_assert(sizeof(ClipsHeader) == 64, "ClipsHeader is 64 bytes");
  static_assert(sizeof(BlobHeader) == 32, "BlobHeader is 32 bytes");
  static_assert(sizeof(BlobChannel) == 8, "BlobChannel is 8 bytes");
  static_assert(offsetof(IndexHeader, HeaderCrc) == 124, "IndexHeader's CRC at 124");
  static_assert(offsetof(ClipsHeader, HeaderCrc) == 60, "ClipsHeader's CRC at 60");
}
