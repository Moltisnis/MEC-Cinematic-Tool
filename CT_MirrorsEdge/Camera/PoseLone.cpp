#include "PoseLone.h"
#include "PoseSpawn.h"          // (pose_spawn::Quitting)
#include "PoseSpawnCatalog.h"
#include "ReplayAssetLog.h"   // (util::hooks::JobQueueNow, LastTimeJumpAt: declared there)
#include "ReplayBundles.h"
#include "StoryReads.h"
#include "../Main.h"
#include "../Util/Util.h"
#include "../Visuals/Weather.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

// See PoseLone.h. Everything below the game's code was read in GameImage_2026-11-15\game_image.bin (design B section 2-3,
// r2 sections 1-7, their skeptics; every byte string re-read by the build's tools\lone_bytes.py, with the tools' hooks
// taken out of the image and with them in). Its internals are in pose_lone's own unnamed namespace (spawn_test compiles
// this file in one unit with PoseSpawn.cpp).
namespace pose_lone
{
  namespace
  {
    // ---- The game's code
    // The bundle loader (ReplayBundles.cpp's own reads, copied with its byte checks: its Expected[] but the loader's
    // update, 0x143155700, which ReplayBundles hooks before this runs: replay_bundles::Available() says those bytes were
    // as known before the hook went on; the design B skeptic's MUST)
    const __int64 LoaderRequestRva = 0x3151660, LoaderReleaseRva = 0x3155310, LoaderIsInRva = 0x314B8F0;
    const __int64 RequestMakeRva = 0x3140950, StringFreeRva = 0x2A3D730, LockRva = 0x2A9F970, UnlockRva = 0x2AA1840;
    const __int64 UpdateCallRva = 0x2A2D797, CompartmentTableRva = 0x237DEB8;
    // A bundle's key (0x14314B440: the name's lower-case djb2 XOR its kind's salt; rcx not used, no lock); the loader's
    // loads in flight (+ 0x1A21C, its cap of 2 at 0x143156016); the registry pump's call after the loader's update
    // (0x1432F63D9) and its event-1 branch (0x143138E35: a bundle's network registry registered there); the network
    // writer's path that writes nothing for an object no registry has (0x143138B12); the network registry's check
    // 0x143122D20(registry, object): the object's compartment, 0xBBD none (it takes the registry's lock itself)
    const __int64 KeyRva = 0x314B440, InFlightCapRva = 0x3156016, PumpCallRva = 0x32F63D9, PumpEventRva = 0x3138E35;
    const __int64 WriterNoWriteRva = 0x3138B12, RegisteredRva = 0x3122D20, NetRegistryRva = 0x21054B0;
    const int LoaderLockOffset = 0x10, LoadsInFlightOffset = 0x1A21C;
    // The request (0x143140950 makes it: + 8 kind, + 0xC heap type, + 0x10 its initial size in KB, + 0x14 grow, + 0x18,
    // + 0x1C its parent compartment, + 0x30 -1 from the make, + 0x34 its priority; its string at + 0x28 let go after)
    const int RequestBytes = 0x40;
    const int ReqKind = 0x08, ReqHeapType = 0x0C, ReqSize = 0x10, ReqGrow = 0x14, ReqValue18 = 0x18, ReqParent = 0x1C,
      ReqString = 0x28, ReqPriority = 0x34;
    const int KindSubLevel = 1;          // compartments 4..2003 (never 2: the network registry skips 2005..3004)
    const int HeapParent = 3;            // the SubWorldReferenceObjectData's BundleHeap (3 / 0 KB / grow 1 for every row)
    const BYTE SubLevelPriority = 0xFE;  // the SubLevelPreload's
    const unsigned short GameCompartment = 3, NoCompartment = 0xBBD;
    const unsigned Compartments = 3005;
    const int CompartmentNameOffset = 0x70, CompartmentRegistryOffset = 0x68;
    // A compartment's partition registry (ReplayAssetLog.cpp's, proven 10-28): its vtable holds the by-guid lookup
    // 0x142AEB5E0 (checked as a value, never called), its buckets + 0x130, their count + 0x138; a node + 0 its guid's
    // address, + 8 its record, + 0x10 the next; a guid's bucket (Data1 + Data2 + Data3) modulo the count; a record's
    // objects at + 0x20 (the template first in file order [inferred]: each is checked)
    const __int64 RegistryGuidLookupRva = 0x2AEB5E0;
    const int RegistryBucketsOffset = 0x130, RegistryCountOffset = 0x138, RecordObjectsOffset = 0x20, MaxRecordObjects = 8;
    // PamCharacterSpawnTemplateData (its vtable, whose slot 0 is lea rax, [its TypeInfo]; ret: class 0x6F8): its name +
    // 0x10, its look + 0x18, its weapon (WeaponBlueprint) + 0x68; PamCustomizeCharacterData (class 0x78D): its
    // VisualGroups + 0x18 (a count before them), each group's picks the same; a pick a VisualUnlockAsset (0x713) by its
    // vtable, compared as a value (review FINAL 3: no pick's own code is run to ask its type). [read in image: the getType
    // leaf of the TypeInfo 0x14281E990 is 0x1446C04D0 alone, and the one 8-byte slot holding it is 0x141B860A0]
    const __int64 TemplateVTableRva = 0x1C88320, TemplateSlot0Rva = 0x47509D0, TemplateTypeRva = 0x286B650;
    const __int64 CcdVTableRva = 0x1C883E0, CcdSlot0Rva = 0x4750A20, CcdTypeRva = 0x286B5F0, VisualUnlockTypeRva = 0x281E990;
    const __int64 VisualUnlockVTableRva = 0x1B860A0, VisualUnlockSlot0Rva = 0x46C04D0;
    const unsigned TemplateClass = 0x6F8, CcdClass = 0x78D, VisualUnlockClass = 0x713;
    const int TypeInfoClassOffset = 0x28, AssetNameOffset = 0x10, TemplateLookOffset = 0x18, TemplateWeaponOffset = 0x68;
    const int CcdGroupsOffset = 0x18, MaxGroups = 32, MaxPicks = 64;
    // The parts the game knows (the unlock map: [0x1424AA1C8], its anchor + 0x280C8, its root + 0x280D8; a node + 0 right,
    // + 8 left (a smaller key), its key (the unlock) + 0x20, its index (a u16) + 0x28; 64 deep at most)
    const __int64 UnlockMapRva = 0x24AA1C8;
    const int UnlockAnchorOffset = 0x280C8, UnlockRootOffset = 0x280D8, UnlockKeyOffset = 0x20, UnlockIndexOffset = 0x28;
    // A spawner (Util/Hooks.cpp's reads, copied): its vtable, on + 0x2A4, its data + 0x30, its owner + 0x28, its spawn
    // state bits + 0x108 (0x08 a spawn on its way, 0x10 its auto-spawn cancelled), its MaxCount cell + 0x270 and its at
    // once cell + 0x280 (a link + 0, the value's address + 8; a link's + 0x1C bit 0x40: its value then), its characters
    // [+ 0x148, + 0x150), those it let go [+ 0x250, + 0x258) (tokens, each one's [0] the character + 8). Its data: its
    // Blueprint (the body) + 0x18, its BlueprintTransform's place + 0x50, AutoSpawn
    // + 0x17F, Template + 0x198, Template2 + 0x1A0, Template3 + 0x1A8. The getters slot 40 reads them by (a context from
    // the owner, 0x143149080; the index's 0x1446BF3C0, the Template's 0x1446BF4E0, AutoSpawn's 0x1446BD7D0, each filling
    // a cell: + 0 a property connection, + 8 the default; the cell reader 0x142A424B0)
    const __int64 SpawnerVTableRva = 0x1C4B388, SpawnContextRva = 0x3149080, IndexGetterRva = 0x46BF3C0;
    const __int64 TemplateGetterRva = 0x46BF4E0, AutoSpawnGetterRva = 0x46BD7D0, CellReadRva = 0x2A424B0;
    const int SpawnerOnOffset = 0x2A4, SpawnerDataOffset = 0x30, SpawnerOwnerOffset = 0x28, SpawnerFlagsOffset = 0x108;
    const int MaxCountCellOffset = 0x270, AtOnceCellOffset = 0x280, ListBegin = 0x148, WeakBegin = 0x250;
    const int TokenCharacter = 8;
    const __int64 WeakWalkRva = 0x338B294;   // a spawner's walk of those it let go: a token's [0] less TokenCharacter
    const int DataBodyOffset = 0x18, DataPlaceOffset = 0x50, DataAutoSpawnOffset = 0x17F, DataTemplateOffset = 0x198;
    const int DataTemplate2Offset = 0x1A0, DataTemplate3Offset = 0x1A8;
    const BYTE SpawnOnWayBits = 0x18;
    // The body a spawn uses: the spawner's slot 39 (0x143386490(spawner, two outs): a property connection's blueprint, 0
    // none), else its data's + 0x18, read at that spawn. The network writer sends a character's body only where it isn't
    // the data's own then (0x143490559); with none sent the client uses the data's (0x14348DC59): a lent body stays at
    // least till the client copy is there. A blueprint's object + 0x40, the object's AI kind + 0xB8 (3 a character's). A
    // character's real blueprint (0x143149B30): its bus + 0x28, the bus's + 0x60, that one's + 0xB8 [read in image]
    const __int64 SpawnBodyRva = 0x3386490, SpawnBodyHashRva = 0x33864B9, SpawnBodyCallRva = 0x3390B4E;
    const __int64 SpawnBodyReadRva = 0x3390B6E, ClientBodyRva = 0x348DC59, WriterBodyRva = 0x3490559;
    const int SpawnBodySlot = 39, BlueprintObjectOffset = 0x40, ObjectAiKindOffset = 0xB8, NpcAiKind = 3;
    const int CharacterBusOffset = 0x28, BusMadeOffset = 0x60, MadeBlueprintOffset = 0xB8;
    // A client copy's skeleton (PoseEditor.cpp's reads): its body, that one's pose, its manager: the skeleton asset, its bones
    const int ClientBodyOffset = 0x248, BodyPoseOffset = 0x158, PoseManagerOffset = 0x1B8, ManagerBonesOffset = 0x08;
    const float DonorPlaceSlack = 0.1f;   // m on each axis (make_catalog.py reads the places from the data)
    // A client copy's first network read asks its client spawner's slot 27, which reads the data's Template and body and puts
    // the copy in its list (+ 0xB0); only then that spawner is stored in the copy (+ 0x108). Its data is the server's
    // [read in image]
    const int ClientSpawnerOffset = 0x108, ClientListBegin = 0xB0;

    struct Code
    {
      __int64 Rva;
      BYTE Bytes[32];
      size_t Size;
    };
    const Code Codes[] = {
      { LoaderRequestRva, { 0x48, 0x89, 0x4C, 0x24, 0x08, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41 }, 16 },
      { LoaderReleaseRva, { 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89 }, 16 },
      { LoaderIsInRva, { 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF }, 16 },
      { RequestMakeRva, { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCB, 0x48, 0x89, 0x11, 0x44, 0x89, 0x41, 0x08, 0x48 }, 16 },
      { StringFreeRva, { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x19, 0x48, 0x8D, 0x05, 0x0D, 0xF9, 0x71, 0xFF, 0x48 }, 16 },
      { LockRva, { 0xFF, 0x25, 0x82, 0x57, 0xD7, 0x01 }, 6 },
      { UnlockRva, { 0xFF, 0x25, 0xFA, 0x38, 0xD7, 0x01 }, 6 },
      { UpdateCallRva, { 0xE8, 0x64, 0x7F, 0x72, 0x00 }, 5 },
      { KeyRva, { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x0F, 0xB6, 0x0A, 0xBB, 0x0F, 0xA2, 0xC3, 0x90, 0x45, 0x85, 0xC9, 0x8D, 0x9B,
        0xF6, 0x72, 0x3C, 0x6F, 0x74, 0x26, 0x31, 0xC9, 0x41, 0x8D, 0x41, 0xBF, 0x48 }, 32 },
      { InFlightCapRva, { 0x41, 0x83, 0xBC, 0x24, 0x1C, 0xA2, 0x01, 0x00, 0x02, 0x0F, 0x84 }, 11 },
      { PumpCallRva, { 0x48, 0x8D, 0x0D, 0xD0, 0xF0, 0xE0, 0xFE, 0xE8, 0x1B, 0x2A, 0xE4, 0xFF }, 12 },
      { PumpEventRva, { 0x83, 0xFB, 0x01, 0x75, 0x28 }, 5 },
      { WriterNoWriteRva, { 0x49, 0x8D, 0x46, 0x30, 0x48, 0x39, 0xC3, 0x75, 0x11, 0x30, 0xC0 }, 11 },
      { RegisteredRva, { 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x5C, 0x24,
        0x48, 0x48, 0x89, 0x74, 0x24, 0x50, 0x48, 0x89, 0xD3, 0x48, 0x89, 0xCF, 0x48, 0x8D }, 32 },
      { WeakWalkRva, { 0x48, 0x8B, 0x08, 0x48, 0x85, 0xC9, 0x74, 0x0F, 0x48, 0x83, 0xC1, 0xF8 }, 12 },
      // the spawners' getters (Util/Hooks.cpp's TemplateGetterBytes, IndexGetterBytes, SpawnContextBytes,
      // AutoSpawnGetterBytes) and the cell reader
      { TemplateGetterRva, { 0x53, 0x48, 0x83, 0xEC, 0x30, 0x31, 0xC0, 0x4D, 0x89, 0xC2, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x02, 0x48,
        0x89, 0x42, 0x08, 0x48, 0x8D, 0x81, 0x98, 0x01, 0x00, 0x00 }, 27 },
      { IndexGetterRva, { 0x53, 0x48, 0x83, 0xEC, 0x30, 0x31, 0xC0, 0x4D, 0x89, 0xC2, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x02, 0x48,
        0x89, 0x42, 0x08, 0x48, 0x8D, 0x81, 0xB0, 0x01, 0x00, 0x00 }, 27 },
      { SpawnContextRva, { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x41, 0x34, 0x48, 0x89, 0xD3, 0xC1, 0xE8, 0x1B, 0x83, 0xE0, 0x01,
        0x74, 0x12 }, 19 },
      { AutoSpawnGetterRva, { 0x53, 0x48, 0x83, 0xEC, 0x30, 0x31, 0xC0, 0x4D, 0x89, 0xC2, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x02, 0x48,
        0x89, 0x42, 0x08, 0x48, 0x8D, 0x81, 0x7F, 0x01, 0x00, 0x00 }, 27 },
      { CellReadRva, { 0x48, 0x8B, 0x01, 0x48, 0x85, 0xC0, 0x74, 0x0E, 0xF6, 0x40, 0x1C, 0x40, 0x74, 0x08, 0x48, 0x8B, 0x00, 0xC3 },
        18 },
      { SpawnBodyRva, { 0x49, 0x89, 0xE3, 0x57, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x49, 0xC7, 0x43, 0x88, 0xFE, 0xFF, 0xFF,
        0xFF, 0x49, 0x89, 0x5B, 0x08, 0x4C, 0x89, 0xC3, 0x48, 0x89, 0xD7, 0x4C, 0x8B, 0x49 }, 32 },
      { SpawnBodyHashRva, { 0xC7, 0x44, 0x24, 0x40, 0x3F, 0xDE, 0xB9, 0x84 }, 8 },
      { SpawnBodyCallRva, { 0xFF, 0x90, 0x38, 0x01, 0x00, 0x00 }, 6 },
      { SpawnBodyReadRva, { 0x48, 0x8B, 0xBD, 0xD0, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x7F, 0x18, 0x48, 0x8B, 0x18, 0x48, 0x85, 0xFF },
        17 },
      { ClientBodyRva, { 0x48, 0x8B, 0x47, 0x10, 0x48, 0x8B, 0x48, 0x18, 0x48, 0x89, 0x4F, 0x18 }, 12 },
      { WriterBodyRva, { 0x48, 0x39, 0xC6, 0x74, 0x04 }, 5 },
    };

    // The hand-over's own (not as known: only that is off)
    const Code LinkCode = { 0x320EEF4, { 0x48, 0x8D, 0x97, 0x38, 0xFF, 0xFF, 0xFF, 0x4C, 0x8B, 0x00, 0x48, 0x89, 0xC1, 0x48, 0x89,
      0xC3, 0x41, 0xFF, 0x90, 0xD8, 0x00, 0x00, 0x00, 0x84, 0xC0, 0x74, 0x04, 0x48, 0x89, 0x5F, 0x40 }, 31 };

    // The level, as the game's main loop reads it (0x142A2D55F): Main's server (+ 0x48), its level + 0xC0; Main's client
    // (+ 0x50), its level + 0x90. Each is cleared once that side's entities are destroyed at an unload, set by the next
    // level; the server's goes first. Its unload (+ 0x61: asked) then polls the bundle loader (0x143344F5F) till every
    // bundle but the pinned ones is out, loading screen or not [read in image]
    const __int64 MainRva = 0x2142A48;
    const int MainServerOffset = 0x48, MainClientOffset = 0x50, ServerLevelOffset = 0xC0, ClientLevelOffset = 0x90;
    const int ServerUnloadOffset = 0x61;
    const Code LevelCodes[] = {
      { 0x2A2D55F, { 0x48, 0x8B, 0x46, 0x48, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x4C, 0x39, 0xA8, 0xC0, 0x00, 0x00, 0x00, 0x75, 0x0D,
        0x48, 0x8B, 0x46, 0x50, 0x4C, 0x39, 0xA8, 0x90, 0x00, 0x00, 0x00 }, 29 },
      { 0x3344ECF, { 0x80, 0x7B, 0x61, 0x00, 0x0F, 0x84, 0x11, 0x01, 0x00, 0x00, 0x48, 0x83, 0xBB, 0xC0, 0x00, 0x00, 0x00, 0x00 },
        18 },
      { 0x3344F4F, { 0x80, 0xBB, 0xB4, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84, 0x09, 0x01, 0x00, 0x00, 0x48, 0x89, 0xE9, 0xE8, 0x5C,
        0xC6, 0xE0, 0xFF }, 21 },
    };
    // The loader's bundles by key (0x143155310's walk): the tree's end + 0x48, its root + 0x58; a node + 0 its larger
    // side, + 8 its smaller, its key + 0x20, its count + 0x3C
    const int LoaderEndOffset = 0x48, LoaderRootOffset = 0x58, NodeKeyOffset = 0x20, NodeCountOffset = 0x3C;

    // ---- What this does
    const int FenceKey = 0x5054;                 // (the Pose window's keys: route W's mission world fence is 0x5057)
    const ULONGLONG LoaderBusyMs = 10000;        // the game's own loads in flight waited for at most this long
    const ULONGLONG InWithinMs = 45000;          // not in this long after its ask: let go
    const ULONGLONG RegisterWaitMs = 2000;       // its registry's pump runs after the loader's update: its find retried
    const ULONGLONG CheckEveryMs = 1000;         // the 1 s re-checks (in, registered, the commit, the job queue, missions,
                                                 // the lent spawner's data shared: review FINAL 3)
    const ULONGLONG TestHoldMs = 5000;           // a Diagnostics test let go this long after it's in and checked
    const ULONGLONG WorldGoingMs = 1000;         // weather::WorldGoing this long before the release
    const ULONGLONG WorldGoingLastsMs = 10000;   // ... still known this long after it (the weather keeps off for 15 s)
    const ULONGLONG UnseenMs = 5000;             // no level left: one not seen destroyed waited for at most this long
    const ULONGLONG LostKeyMs = 2000;            // ... a lost one's count let go this long after the game's own went
    // The game's server still updating this long after WM_CLOSE with no WM_DESTROY, and pose_spawn not quitting (a blind
    // close: its 30 s): the close taken as cancelled, bundles asked for again (review FINAL 3; a quit that works ends the
    // game in about 5 s, Main.cpp's hang watch notes)
    const ULONGLONG QuitCancelMs = 10000;
    // After a known client copy's destructor; after a server destructor when its client copy isn't known [read in log:
    // the 11-24 playthrough log, a client destructor within 0.005-0.063 s of its server one in 123 of 124; the spawner
    // destructor on the server's update thread, this file's lend's thread, in 46,328 of 46,328]
    const ULONGLONG ClientAfterMs = 2000;
    const ULONGLONG ClientUnknownMs = 5000;
    // A client copy the menu named (its nearest new one: it may be another's) waited for at most this long after the
    // server copy's destructor; then the put-back goes on, said (review B1)
    const ULONGLONG ClientBoundMs = 10000;
    const ULONGLONG ClientWaitMs = 5000;         // a lent body's early put-back waits this long at most for a client copy
    const ULONGLONG ClientKnownMs = 1000;        // the game's own ask of a lent spawner: its client copies known this long
    const ULONGLONG SkeletonWaitMs = 5000;       // a client copy's skeleton, for the log: looked for this long
    const ULONGLONG DropQuietMs = 60000;         // no hand-over this long after the game's last ask of a heli-drop seat
    const ULONGLONG KeptLogEveryMs = 10000;
    const ULONGLONG AfterReadMs = 10000;         // the story flags read again this long after the release
    const int MaxAfter = 4;                      // releases whose after-read is still due (more: the oldest dropped, said)
    const unsigned long long CommitFloor = 1ull << 30;   // 1 GiB of Windows' commit left (GameAnims.h's way of reading it)
    const unsigned long long BigCommitFloor = 4ull << 30;   // ... for a load over BigLoneMiB
    const int ManyChunks = 512;                  // half the game's job queue's room
    const size_t MaxOver = 64;                   // entries over kept for their spawns' texts
    const int NoRow = -1;

    typedef int(__fastcall* tLoaderRequest)(__int64, void*);
    typedef int(__fastcall* tLoaderRelease)(__int64, int);
    typedef bool(__fastcall* tLoaderIsIn)(__int64, int, unsigned short*, __int64*);
    typedef void*(__fastcall* tRequestMake)(void*, char const*, int);
    typedef void(__fastcall* tStringFree)(void*);
    typedef void(__fastcall* tLock)(void*);
    typedef int(__fastcall* tKey)(__int64, char const*, int);
    typedef __int64(__fastcall* tRegistered)(__int64, __int64);
    typedef __int64(__fastcall* tSpawnContext)(__int64, void*);
    typedef __int64(__fastcall* tGetter)(__int64, void*, void*);
    typedef __int64(__fastcall* tCellRead)(void*);
    typedef __int64(__fastcall* tSpawnBody)(__int64, __int64*, __int64*);
    tLoaderRequest g_Request = nullptr;
    tLoaderRelease g_Release = nullptr;
    tLoaderIsIn g_IsIn = nullptr;
    tRequestMake g_RequestMake = nullptr;
    tStringFree g_StringFree = nullptr;
    tLock g_Lock = nullptr, g_Unlock = nullptr;
    tKey g_Key = nullptr;
    tRegistered g_Registered = nullptr;
    tSpawnContext g_SpawnContext = nullptr;
    tGetter g_IndexGetter = nullptr, g_TemplateGetter = nullptr, g_AutoSpawnGetter = nullptr;
    tCellRead g_CellRead = nullptr;
    tSpawnBody g_SpawnBody = nullptr;
    std::atomic<int> g_OwnBodies{ 2 };         // [Pose] OwnBodies: 0 none, 1 Cat, 2 all six
    std::atomic<bool> g_OwnBodyKeep{ true };   // [Pose] OwnBodyKeep
    std::atomic<bool> g_HandOver{ true };      // [Pose] HandOver
    bool g_LinkCode = false;                   // LinkCode as known
    // (the clock and the commit read, the tests' to replace)
    ULONGLONG(WINAPI* g_Clock)() = GetTickCount64;
    unsigned long long CommitLeftNow()
    {
      MEMORYSTATUSEX m{};
      m.dwLength = sizeof(m);
      return GlobalMemoryStatusEx(&m) ? m.ullAvailPageFile : ~0ull;
    }
    unsigned long long (*g_CommitLeft)() = CommitLeftNow;
    ULONGLONG Now()
    {
      return g_Clock();
    }
    // The time from a stamp to now; a stamp later than now counts as now (0). Another thread can stamp after this one read
    // now: the window's WM_CLOSE (g_QuitAt), the characters' destructors (lock-free), an ask (CreatedAt); now - stamp on
    // these unsigned times then wrapped to about 1.8e19 ms (review of FINAL 3.1)
    ULONGLONG Since(ULONGLONG now, ULONGLONG stamp)
    {
      return now > stamp ? now - stamp : 0;
    }

    bool g_Available = false;
    char g_Why[200] = "Not checked yet";

    // ---- Lock-free lists for the destructors: 64 slots a chunk, added under g_Mutex and never freed; a slot is taken, set
    // and given back under g_Mutex. Its Key: an address, with GoneBit once its destructor was seen (Gone: when)
    const __int64 GoneBit = (__int64)(1ull << 63);
    const int ChunkSlots = 64;
    struct Slot
    {
      std::atomic<__int64> Key{ 0 };
      std::atomic<ULONGLONG> Gone{ 0 };
      bool Used = false;
    };
    struct Chunk
    {
      Slot Slots[ChunkSlots];
      std::atomic<Chunk*> Next{ nullptr };
    };
    struct SlotList
    {
      Chunk First;
      std::atomic<int> Used{ 0 };
    };
    SlotList g_Characters;     // the tools' own characters (server and client copies) and the watched ones
    SlotList g_LoneSpawners;   // the donors lent to and the in-memory rows' sources
    Chunk* NewChunk()
    {
      return new (std::nothrow) Chunk;
    }
    Chunk* (*g_NewChunk)() = NewChunk;   // (the tests' to replace)
    __int64 KeyOf(Slot const* s)
    {
      return s ? s->Key.load() & ~GoneBit : 0;
    }
    // When its destructor was seen, 0 not yet
    ULONGLONG GoneAt(Slot const* s)
    {
      return s && (s->Key.load() & GoneBit) ? s->Gone.load() : 0;
    }
    // Under g_Mutex: a free slot set to key (0: set later), nullptr out of memory
    Slot* TakeSlot(SlotList& list, __int64 key)
    {
      for (Chunk* c = &list.First; c; c = c->Next.load())
      {
        for (Slot& s : c->Slots)
          if (!s.Used)
          {
            s.Used = true;
            list.Used.fetch_add(1);
            s.Key.store(key);
            return &s;
          }
        if (!c->Next.load())
          c->Next.store(g_NewChunk());
      }
      return nullptr;
    }
    void GiveSlot(SlotList& list, Slot*& s)
    {
      if (!s)
        return;
      s->Key.store(0);
      s->Used = false;
      list.Used.fetch_sub(1);
      s = nullptr;
    }
    // A destructor's (any thread, lock-free): every slot of that address marked gone; whether there was one
    bool MarkGone(SlotList& list, __int64 key, ULONGLONG now)
    {
      bool found = false;
      if (list.Used.load() > 0)
        for (Chunk* c = &list.First; c; c = c->Next.load())
          for (Slot& s : c->Slots)
            if (s.Key.load() == key)
            {
              __int64 expected = key;
              s.Gone.store(now);
              found = s.Key.compare_exchange_strong(expected, key | GoneBit) || found;
            }
      return found;
    }

    // ---- The bundles held (and the in-memory rows' templates), each with what uses it
    // One of its kinds (a Lones row), found in the bundle and checked; a later one's failure ends only its own spawns
    enum { Kind_Checking, Kind_Ready, Kind_Failed };
    struct KindIn
    {
      int Lone = NoRow;
      int State = Kind_Checking;
      char Why[300] = "";
      ULONGLONG From = 0;                     // checked since (retried for RegisterWaitMs)
      __int64 Template = 0, Look = 0, Weapon = 0;
      __int64 Body = 0;                       // its own body (a LendBody row's), 0 not found
      bool Stop = false;                      // its own mission's world came in: only its spawns to be taken out
      char StopWhy[300] = "";
    };
    // A pose_spawn spawn that uses it
    struct User
    {
      int Spawn, Kind;
    };
    // A donor spawner a kind's template is or was lent to. NotLive: read as not live, its destructor not seen; Stop: its
    // spawns to be taken out; Unsure: one ended unmade on it, so a late one may be that one's
    struct LendRec
    {
      int Id = 0, Kind = 0, Spawn = 0;        // (Spawn: the one it was lent for)
      bool On = false, Foreign = false, SpawnerGone = false, NotLive = false, Stop = false, Unsure = false, Told = false;
      char StopWhy[200] = "";
      __int64 Spawner = 0, Data = 0, Was = 0, LentT = 0;
      __int64 WasBody = 0, LentBody = 0;      // the data's body and the lent one (LentBody 0: only the template is lent)
      bool ForeignBody = false;               // (Foreign: the template's field)
      bool LevelOver = false;                 // no level was seen since it was lent
      char Due[300] = "";                     // put back once its client copies are known (PutBackOrWait): how
      ULONGLONG DueAt = 0;                    // ... since
      ULONGLONG RetryAt = 0;                  // over, a field of it still reading the lent value: tried again since
      ULONGLONG SharingAt = 0;                // its data's sharing last read (every CheckEveryMs)
      Slot* Donor = nullptr;
      int Made = 0, Seen = 0;                 // the tools' own made from it, the characters watched
      int Seat = 0;                           // the donor's #N in the heli drop's prefab
      int Others = 0;                         // what other lends made there, still listed when it was lent
      bool OthersTold = false;
      // Kept till a loading screen that starts after the lend's end, and its donor destroyed, or till no level is left
      // (LevelGone). Unwatched: another spawner shared its data, or one made from it couldn't be watched (no more are made of
      // the bundle); else for the kind's weapon, which can be left in the world (KeepForWeapon), or for its own body (OwnBodyKeep)
      bool Keep = false, Unwatched = false, LoadScreenSeen = false, NoScreenSeen = false;
    };
    // A spawn's character from a lend, asked or made (its slots taken before the ask). Over: its spawn ended or was removed
    struct Own
    {
      int Spawn = 0, Lend = 0, StandIn = 0;
      Slot* Server = nullptr;
      Slot* Client = nullptr;
      bool ClientLooked = false, ClientBoundTold = false, Over = false;
      ULONGLONG ClientAt = 0;                 // when its client copy was looked for
      ULONGLONG LinkedAt = 0;                 // its client copy seen linked to the lent spawner's data since
      ULONGLONG SkeletonFrom = 0;             // its client copy's skeleton looked for since, for the log (0: not)
      char Why[160] = "";
    };
    // A character seen in a lent spawner's lists. Absent: its address seen missing from them since (listed again after its
    // destructor: another character). Watched_Before: there before the lend
    enum { Watched_Untold, Watched_Own, Watched_Games, Watched_Before };
    struct Watched
    {
      Slot* At;
      int Kind, Lend;
      bool Absent;
      ULONGLONG Seen;                         // when it was first seen
    };
    struct Entry
    {
      int Handle = 0;
      int Lone = NoRow, Alt = NoRow, Row = NoRow;   // Lones rows (Row: the one asked for)
      bool Test = false;
      int Spawn = 0;                          // the first asker's pose_spawn id (0 a test)
      int State = 0;
      char Why[300] = "";
      bool UserGone = false;                  // no spawn uses it (a test's: 5 s after it's in, or its failure)
      char UserWhy[160] = "";
      bool Stop = false;                      // its spawns to be taken out (StopWhy)
      char StopWhy[300] = "";
      bool Asking = false;                    // the loader's update is between its locks asking for it
      int Key = 0;
      unsigned short Parent = 0, Compartment = 0;
      ULONGLONG CreatedAt = 0, WaitFrom = 0, AskedAt = 0, InAt = 0, ReadyAt = 0, CheckedAt = 0, MissionsAt = 0, KeptLogAt = 0;
      unsigned long long CommitNeed = 0, CommitAtAsk = ~0ull;
      int Loads = 0, Behind = 0;              // (Behind: the handle of the tools' load it waits for)
      // The game's job queue: at its ask (-1 not read), its most since, its room, the peak logged (LogQueueRise)
      int QueueAtAsk = -1, QueuePeak = -1, QueueRoom = 0, QueueLogged = -1;
      bool Ready = false, MissionsUnread = false, DonorTold = false;   // (DonorTold: a test's, TestDonor)
      std::vector<User> Users;
      std::vector<KindIn> Kinds;              // (0: the row asked for)
      std::vector<LendRec> Lends;
      std::vector<Own> Owns;
      std::vector<Watched> Watch;
      // the release
      ULONGLONG ReleaseAt = 0;                // the loader lets its key go at or after this (0: not asked)
      bool WorldGoingSent = false, Released = false;
      int LostKey = 0;                        // Lost: its key then, its count maybe still there (LetLostGo)
      bool ReleaseHeld = false;               // due while the game quit, its WorldGoing sent: sent again before its release
      ULONGLONG ReleasedAt = 0;
      int BeforeStatus[story_reads::StoryFlagCount] = {};
      int BeforeValue[story_reads::StoryFlagCount] = {};
      // An in-memory row's (AskInMemory), no key or bundle: its source spawner (heli-drop Sentinel), data, innermost
      // SubWorldData (a donor must share it), place, name; SourceGone: destructor seen or read not live (SourceAt)
      bool InMemory = false;
      __int64 Source = 0, SourceData = 0, SourceHolder = 0;
      float SourcePlace[3] = {};
      char SourceName[160] = "";
      bool SourceGone = false;
      ULONGLONG SourceAt = 0;
      Slot* SourceSlot = nullptr;
      Entry() = default;
      Entry(Entry const&) = delete;
      Entry& operator=(Entry const&) = delete;
    };
    // Under g_Mutex, a leaf: no other lock and no game call while it's held, but the guarded reads and the compare-exchange
    // on the lent field. Those over are kept for their spawns' texts (the last MaxOver)
    std::mutex g_Mutex;
    std::vector<std::unique_ptr<Entry>> g_Entries;
    std::vector<__int64> g_Unfence;           // spawners put back, their fence to be dropped by the server's thread
    int g_NextHandle = 0, g_NextLend = 0;
    float g_LargestMiB = 0.f;                 // this session's largest load
    double g_LargestSec = 0.0;
    ULONGLONG g_QuitAt = 0;
    ULONGLONG g_DropAt = 0;                   // the game's last ask of a heli-drop seat
    bool g_QuitLogged = false;
    int g_Level = pose_lone::Level_Unread;    // at the loader's last update (Level_...)
    ULONGLONG g_NoLevelAt = 0;                // ... no level on either side since, 0 one is in or not read
    // The after-reads of the ones let go (under g_Mutex; done on the server's thread: the story flags are read there),
    // each AfterReadMs after its release; one slot each (review B1: a second release within 10 s no longer overwrites
    // the first's)
    struct After
    {
      bool Pending;
      ULONGLONG At;
      char Label[96];
      int BeforeStatus[story_reads::StoryFlagCount];
      int BeforeValue[story_reads::StoryFlagCount];
    };
    After g_After[MaxAfter] = {};
    void ClearAfter()
    {
      for (After& a : g_After)
        a = After{};
    }

    // ---- Guarded reads (no objects to unwind in here)
    bool ReadRaw(void* out, __int64 at, size_t size)
    {
      __try
      {
        if (at < 0x10000)
          return false;
        memcpy(out, (void const*)at, size);
        return true;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return false;
      }
    }
    __int64 Q(__int64 at)
    {
      __int64 v = 0;
      return ReadRaw(&v, at, sizeof(v)) ? v : 0;
    }
    unsigned D(__int64 at)
    {
      unsigned v = 0;
      return ReadRaw(&v, at, sizeof(v)) ? v : 0;
    }
    unsigned W(__int64 at)
    {
      unsigned short v = 0;
      return ReadRaw(&v, at, sizeof(v)) ? v : 0;
    }
    // A string's printable ASCII ("" not read)
    void Text(__int64 at, char* out, size_t size)
    {
      out[0] = 0;
      if (size < 2 || at < 0x10000 || !ReadRaw(out, at, size - 1))
      {
        out[0] = 0;
        return;
      }
      out[size - 1] = 0;
      for (size_t i = 0; i < size && out[i]; ++i)
        if ((unsigned char)out[i] < 32 || (unsigned char)out[i] > 126)
        {
          out[i] = 0;
          break;
        }
    }
    // A string read byte by byte up to its NUL (or size - 1, or a byte that isn't printable ASCII), as Util/Hooks.cpp's
    // ReadAssetName reads names: one that ends near an unreadable page is read whole; one that runs into it reads ""
    // (review B1: Text's one copy of size - 1 bytes read such a name as "")
    void TextBytes(__int64 at, char* out, size_t size)
    {
      out[0] = 0;
      if (size < 2 || at < 0x10000)
        return;
      size_t n = 0;
      __try
      {
        for (; n + 1 < size; ++n)
        {
          unsigned char c = *(unsigned char const*)(at + (__int64)n);
          if (c < 32 || c > 126)
            break;
          out[n] = (char)c;
        }
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        n = 0;
      }
      out[n] = 0;
    }
    // An asset's name (its + 0x10), "" not read
    void AssetName(__int64 asset, char* out, size_t size)
    {
      TextBytes(asset >= 0x10000 ? Q(asset + AssetNameOffset) : 0, out, size);
    }
    char const* LastPart(char const* name)
    {
      char const* slash = strrchr(name, '/');
      return slash ? slash + 1 : name;
    }
    // The compare-exchange on a lent field: what it read (the old value), or with ok false a fault
    __int64 Swap(__int64 at, __int64 value, __int64 expected, bool& ok)
    {
      ok = false;
      __try
      {
        __int64 got = InterlockedCompareExchange64((LONG64 volatile*)at, value, expected);
        ok = true;
        return got;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return 0;
      }
    }
    // A lent field put back by Swap, only over its lent value; Tried false: nothing lent there, or it read another value
    // before (foreign) and still does
    struct FieldBack
    {
      bool Tried = false, Ok = false, Done = false;
      __int64 Got = 0;
    };
    FieldBack PutFieldBack(__int64 at, __int64 was, __int64 lent, bool foreign)
    {
      FieldBack b;
      b.Tried = lent && (!foreign || Q(at) == lent);
      b.Got = b.Tried ? Swap(at, was, lent, b.Ok) : 0;
      b.Done = b.Tried && b.Ok && b.Got == lent;
      return b;
    }
    // A lend's fields put back: the body first, as the lend wrote the template first (between the two a donor has the kind's
    // template on its own body, never its template, or none, on the lent one)
    struct FieldsBack
    {
      FieldBack Body, Template;
    };
    FieldsBack PutFieldsBack(LendRec const& l)
    {
      FieldsBack b;
      b.Body = PutFieldBack(l.Data + DataBodyOffset, l.WasBody, l.LentBody, l.ForeignBody);
      b.Template = PutFieldBack(l.Data + DataTemplateOffset, l.Was, l.LentT, l.Foreign);
      return b;
    }
    // A lend's fields written: 0 both, 1 its template not, 2 its body not (its template then swapped back); got, ok: that
    // field's Swap
    enum { Lent_Both, Lent_NoTemplate, Lent_NoBody };
    int LendFields(LendRec const& l, __int64& got, bool& ok)
    {
      got = Swap(l.Data + DataTemplateOffset, l.LentT, l.Was, ok);
      if (!ok || got != l.Was)
        return Lent_NoTemplate;
      if (!l.LentBody)
        return Lent_Both;
      got = Swap(l.Data + DataBodyOffset, l.LentBody, l.WasBody, ok);
      if (ok && got == l.WasBody)
        return Lent_Both;
      PutFieldBack(l.Data + DataTemplateOffset, l.Was, l.LentT, false);
      return Lent_NoBody;
    }
    // Whether a field of a lend that's over still reads what was lent (not read: no). Not once its level went, nor
    // with its bundle and its donor both gone: what's at those addresses then may be another's
    bool StillLent(Entry const& e, LendRec const& l)
    {
      return !l.On && !l.LevelOver && (e.Key || !l.SpawnerGone) && (Q(l.Data + DataTemplateOffset) == l.LentT || (l.LentBody &&
        Q(l.Data + DataBodyOffset) == l.LentBody));
    }
    // What a put-back did to the lent body, for the lines ("" none lent)
    void BodyWords(LendRec const& l, FieldBack const& b, char* out, size_t size)
    {
      char name[128], lent[128];
      out[0] = 0;
      if (!l.LentBody)
        return;
      AssetName(Q(l.Data + DataBodyOffset), name, sizeof(name));
      AssetName(l.LentBody, lent, sizeof(lent));
      if (b.Done)
        _snprintf_s(out, size, _TRUNCATE, "; its body (data + 0x18) put back before it: 0x%I64X swapped back for 0x%I64X (%s), "
          "it now reads %s", l.WasBody, l.LentBody, lent[0] ? LastPart(lent) : "?", name[0] ? LastPart(name) : "?");
      else if (!b.Tried)
        strncpy_s(out, size, "; its body (data + 0x18) left as it is (it read another value)", _TRUNCATE);
      else if (!b.Ok)
        strncpy_s(out, size, "; its body (data + 0x18) couldn't be written (a fault)", _TRUNCATE);
      else
        _snprintf_s(out, size, _TRUNCATE, "; its body (data + 0x18) NOT put back (it read 0x%I64X, not the lent 0x%I64X)", b.Got,
          l.LentBody);
    }
    // A spawner's characters (on the server's thread, where the lists change), its list's or (weak) those it let go, at most
    // `most` written; null out: how many it lists. -1 not read (over 4096 in it: a bad read)
    int ReadList(__int64 spawner, bool weak, __int64* out, int most)
    {
      __try
      {
        __int64 const* begin = *(__int64 const* const*)(spawner + (weak ? WeakBegin : ListBegin));
        __int64 const* end = *(__int64 const* const*)(spawner + (weak ? WeakBegin : ListBegin) + 8);
        if (end < begin || end - begin > 4096 || (begin == nullptr) != (end == nullptr))
          return -1;
        if (!out)
          return (int)(end - begin);
        int n = 0;
        for (__int64 const* at = begin; at < end && n < most; ++at)
        {
          __int64 c = weak ? (*at ? *(__int64 const*)*at : 0) : *at;
          if (c)
            out[n++] = weak ? c - TokenCharacter : c;
        }
        return n;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return -1;
      }
    }
    // ... all of them, added to out; false not read
    bool AddList(__int64 spawner, bool weak, std::vector<__int64>& out)
    {
      int all = ReadList(spawner, weak, nullptr, 0);
      if (all <= 0)
        return all == 0;
      size_t first = out.size();
      out.resize(first + all);
      int n = ReadList(spawner, weak, out.data() + first, all);
      out.resize(first + (n > 0 ? n : 0));
      return n >= 0;
    }

    bool CodeIs(Code const& code)
    {
      BYTE here[32] = {};
      return code.Size <= sizeof(here) && ReadRaw(here, (__int64)g_gameHandle + code.Rva, code.Size) &&
        !memcmp(here, code.Bytes, code.Size);
    }
    std::atomic<int> g_LevelCode{ -1 };   // -1 not checked yet, 0 not as known, 1 as known
    // The level now (Level_...)
    int ReadLevel()
    {
      if (g_LevelCode.load() < 0)
        g_LevelCode.store(std::all_of(std::begin(LevelCodes), std::end(LevelCodes), CodeIs));
      __int64 main = g_LevelCode.load() == 1 ? Q((__int64)g_gameHandle + MainRva) : 0, server = 0, client = 0;
      __int64 serverLevel = 0, clientLevel = 0;
      BYTE asked = 0;
      if (!main || !ReadRaw(&server, main + MainServerOffset, 8) || !ReadRaw(&client, main + MainClientOffset, 8) ||
          (server && (!ReadRaw(&serverLevel, server + ServerLevelOffset, 8) || !ReadRaw(&asked, server + ServerUnloadOffset, 1))) ||
          (client && !ReadRaw(&clientLevel, client + ClientLevelOffset, 8)))
        return pose_lone::Level_Unread;
      return (serverLevel ? pose_lone::Level_Server : 0) | (clientLevel ? pose_lone::Level_Client : 0) |
        (asked ? pose_lone::Level_Unloading : 0);
    }
    int (*g_ReadLevel)() = ReadLevel;   // (the tests' to replace)
    // No level on either side
    bool NoLevel(int level)
    {
      return level >= 0 && !(level & (pose_lone::Level_Server | pose_lone::Level_Client));
    }
    // A bundle's count in the loader (its lock held), 0 it isn't there, -1 not read
    int CountNow(__int64 loader, int key)
    {
      g_Lock((void*)(loader + LoaderLockOffset));
      __int64 end = loader + LoaderEndOffset, node = 0, found = end;
      int count = 0, at = 0;
      bool read = ReadRaw(&node, loader + LoaderRootOffset, 8);
      for (int depth = 0; read && node; ++depth)
      {
        read = depth < 64 && ReadRaw(&at, node + NodeKeyOffset, 4);
        found = at >= key ? node : found;
        read = read && ReadRaw(&node, node + (at >= key ? 8 : 0), 8);
      }
      if (read && found != end)
        read = ReadRaw(&at, found + NodeKeyOffset, 4) && (at != key || ReadRaw(&count, found + NodeCountOffset, 4));
      g_Unlock((void*)(loader + LoaderLockOffset));
      return read ? count : -1;
    }
    // A vtable's slot 0 at that address, and it the getType leaf (lea rax, [rel]; ret) of a TypeInfo of that class: 0, or
    // the address of what isn't so
    __int64 TypeKnown(__int64 vtableRva, __int64 slot0Rva, __int64 typeRva, unsigned cls)
    {
      __int64 base = (__int64)g_gameHandle;
      if (Q(base + vtableRva) != base + slot0Rva)
        return 0x140000000ll + vtableRva;
      BYTE leaf[8] = {};
      if (!ReadRaw(leaf, base + slot0Rva, sizeof(leaf)) || leaf[0] != 0x48 || leaf[1] != 0x8D || leaf[2] != 0x05 || leaf[7] != 0xC3)
        return 0x140000000ll + slot0Rva;
      int rel = 0;
      memcpy(&rel, leaf + 3, 4);
      if (slot0Rva + 7 + rel != typeRva || W(base + typeRva + TypeInfoClassOffset) != cls)
        return 0x140000000ll + typeRva;
      return 0;
    }
    __int64 CodeKnown()
    {
      for (Code const& c : Codes)
        if (!CodeIs(c))
          return 0x140000000ll + c.Rva;
      for (Code const& c : LevelCodes)
        if (!CodeIs(c))
          return 0x140000000ll + c.Rva;
      __int64 bad = TypeKnown(TemplateVTableRva, TemplateSlot0Rva, TemplateTypeRva, TemplateClass);
      if (!bad)
        bad = TypeKnown(CcdVTableRva, CcdSlot0Rva, CcdTypeRva, CcdClass);
      if (!bad)
        bad = TypeKnown(VisualUnlockVTableRva, VisualUnlockSlot0Rva, VisualUnlockTypeRva, VisualUnlockClass);
      return bad;
    }

    pose_spawn_catalog::LoneKind const* Kind(int row)
    {
      return row >= 0 && row < pose_spawn_catalog::LoneCount ? &pose_spawn_catalog::Lones[row] : nullptr;
    }
    char const* LabelOf(int row)
    {
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      return k ? k->Label : "?";
    }
    bool Big(int row)
    {
      return Kind(row) && Kind(row)->MiB > pose_spawn_catalog::BigLoneMiB;
    }
    int ChunksOf(int row)
    {
      return Kind(row) ? Kind(row)->Chunks : 0;
    }
    char const* ShortTemplate(int row)
    {
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      if (!k)
        return "?";
      char const* s = LastPart(k->Template);
      return _strnicmp(s, "SpawnTemplate_", 14) == 0 && s[14] ? s + 14 : s;
    }
    // "spawn #3 (AIMelee_Protector_NoHelmet)" / "bundle test (...)" for the lines: the first asker, another user once it's gone
    void Who(Entry const& e, char* out, size_t size)
    {
      int row = e.Row >= 0 ? e.Row : e.Lone, spawn = e.Spawn;
      if (!e.Users.empty() && std::none_of(e.Users.begin(), e.Users.end(), [&e](User const& u) { return u.Spawn == e.Spawn; }))
      {
        spawn = e.Users[0].Spawn;
        row = e.Kinds[e.Users[0].Kind].Lone;
      }
      if (e.Test)
        _snprintf_s(out, size, _TRUNCATE, "bundle test (%s)", ShortTemplate(row));
      else
        _snprintf_s(out, size, _TRUNCATE, "spawn #%d (%s)", spawn, ShortTemplate(row));
    }
    // ... a spawn of one of its kinds
    void Who(Entry const& e, int spawn, int kind, char* out, size_t size)
    {
      _snprintf_s(out, size, _TRUNCATE, "spawn #%d (%s)", spawn, kind >= 0 && kind < (int)e.Kinds.size() ?
        ShortTemplate(e.Kinds[kind].Lone) : "?");
    }
    void SetWhy(char* to, size_t size, char const* format, ...)
    {
      va_list args;
      va_start(args, format);
      _vsnprintf_s(to, size, _TRUNCATE, format, args);
      va_end(args);
    }
    // (a refusal's words, and false / 0)
    bool No(char* why, size_t size, char const* format, ...)
    {
      if (why && size)
      {
        va_list args;
        va_start(args, format);
        _vsnprintf_s(why, size, _TRUNCATE, format, args);
        va_end(args);
      }
      return false;
    }
    // Whether a row's kind is made on its own body now ([Pose] OwnBodies)
    bool LendsBody(int row)
    {
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      return k && k->LendBody && g_OwnBodies.load() >= k->LendBody;
    }
    // A spawner's slot 39 as its spawn calls it: the blueprint a property connection gives it, 0 none; false if it faulted
    bool CallSpawnBody(__int64 spawner, __int64* blueprint)
    {
      alignas(16) __int64 bus[2] = {};
      alignas(16) __int64 value[2] = {};
      __try
      {
        *blueprint = g_SpawnBody(spawner, bus, value);
        return true;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return false;
      }
    }
    // The getters slot 40 reads a spawner's data by (a context from its owner each): its index's cell, its Template's,
    // its AutoSpawn's, and the index's value; false if they faulted
    bool CallGetters(__int64 owner, __int64 data, __int64* cell, __int64* cell2, __int64* cell3, int* index)
    {
      alignas(16) BYTE context[0x40] = {};
      alignas(16) BYTE context2[0x40] = {};
      alignas(16) BYTE context3[0x40] = {};
      __try
      {
        g_SpawnContext(owner, context);
        __int64 at = g_IndexGetter(data, cell, context);
        int const* value = (int const*)g_CellRead((void*)at);
        *index = value ? *value : 0;
        g_SpawnContext(owner, context2);
        g_TemplateGetter(data, cell2, context2);
        g_SpawnContext(owner, context3);
        g_AutoSpawnGetter(data, cell3, context3);
        return true;
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return false;
      }
    }
    // ---- Under g_Mutex: the entries and what's in them
    Entry* EntryOf(int handle)
    {
      for (std::unique_ptr<Entry>& e : g_Entries)
        if (handle && e->Handle == handle)
          return e.get();
      return nullptr;
    }
    User* UserOf(Entry& e, int spawn)
    {
      for (User& u : e.Users)
        if (u.Spawn == spawn)
          return &u;
      return nullptr;
    }
    Own* OwnOf(Entry& e, int spawn)
    {
      for (Own& o : e.Owns)
        if (o.Spawn == spawn)
          return &o;
      return nullptr;
    }
    LendRec* LendOf(Entry& e, int id)
    {
      for (LendRec& l : e.Lends)
        if (l.Id == id)
          return &l;
      return nullptr;
    }
    bool AnyLendOn(Entry const& e)
    {
      for (LendRec const& l : e.Lends)
        if (l.On)
          return true;
      return false;
    }
    bool AnyMade(Entry const& e)
    {
      for (Own const& o : e.Owns)
        if (KeyOf(o.Server))
          return true;
      return false;
    }
    // The tools' own live character at that address
    bool OwnLive(Entry const& e, __int64 character)
    {
      for (Own const& o : e.Owns)
        if (KeyOf(o.Server) == character && !GoneAt(o.Server))
          return true;
      return false;
    }
    void GiveOwn(Own& o)
    {
      GiveSlot(g_Characters, o.Server);
      GiveSlot(g_Characters, o.Client);
    }

    // ---- The watch (under g_Mutex; the destructors only mark)
    // Kept till the level unloads; a loading screen up now doesn't count for it (NoScreenSeen false: one that starts later
    // does). rearm (a sharer found; the lend over): one kept already is armed again, a loading screen seen before now not
    // counted, as what the sharer or the lent spawner made from the lent template is behind only a later one
    void Keep(LendRec& l, bool rearm = false)
    {
      if (l.Keep && !rearm)
        return;
      l.Keep = true;
      l.LoadScreenSeen = false;
      l.NoScreenSeen = !util::hooks::LoadScreenShown();
    }
    // One of a lent spawner's characters seen: a new slot, or nothing for one watched already. One whose destructor was seen
    // stays gone while it's still listed (the list may drop it after its destructor [not read]); but once its address was
    // seen missing from the lists (Absent, ScanDonor), or is a live one of the tools' own, that address is a new character
    // the allocator put there: watched again. Not caught: an address dropped, freed, given to a new character of the game's
    // and listed again between two scans of the server's update [not expected]. before: there before the lend
    void Watch(Entry& e, LendRec& l, __int64 character, bool before = false)
    {
      bool own = OwnLive(e, character);
      for (Watched& w : e.Watch)
        if (w.Lend == l.Id && KeyOf(w.At) == character)
        {
          if (!GoneAt(w.At) || (!w.Absent && !own))
            return;
          if (!own)
          {
            char who[160];
            Who(e, l.Spawn, l.Kind, who, sizeof(who));
            util::log::Warning("Pose: %s: a new character 0x%I64X in the lent spawner's list, at the address of one %s that "
              "went%s: watched (the bundle stays in till it's gone too)", who, character, w.Kind == Watched_Before ?
              "there before the lend" : "made from it", w.Kind == Watched_Own ? " (the tools' own one)" : "");
          }
          w.Absent = false;
          w.Kind = own ? Watched_Own : Watched_Untold;
          w.Seen = Now();
          w.At->Key.store(character);
          ++l.Seen;
          return;
        }
      Slot* slot = TakeSlot(g_Characters, character);
      if (!slot)
      {
        if (!l.Unwatched)
        {
          l.Unwatched = true;
          Keep(l);
          char who[160];
          Who(e, l.Spawn, l.Kind, who, sizeof(who));
          util::log::Warning("Pose: %s: a character made from the lent spawner couldn't be watched (out of memory): its bundle "
            "is kept till the level is reloaded or left; said once", who);
        }
        return;
      }
      e.Watch.push_back({ slot, before ? Watched_Before : own ? Watched_Own : Watched_Untold, l.Id, false, Now() });
      l.Seen += !before;
    }
    // Every one of the lend's own known: what else it makes is the game's
    bool Settled(Entry const& e, LendRec const& l)
    {
      for (Own const& o : e.Owns)
        if (o.Lend == l.Id && !KeyOf(o.Server))
          return false;
      return l.Made > 0 && !l.Unsure;
    }
    // The characters made from the lends told: the game's own ones said once each (while one of the tools' own isn't known
    // yet, one may be its stand-in's: not told)
    void TellWatched(Entry& e)
    {
      for (Watched& w : e.Watch)
      {
        if (w.Kind != Watched_Untold)
          continue;
        __int64 c = KeyOf(w.At);
        LendRec* l = LendOf(e, w.Lend);
        if (OwnLive(e, c))
          w.Kind = Watched_Own;
        else if (l && Settled(e, *l))
        {
          w.Kind = Watched_Games;
          char who[160];
          Who(e, l->Spawn, l->Kind, who, sizeof(who));
          util::log::Warning("Pose: %s: the game made the %s 0x%I64X from the lent spawner itself: the bundle stays in till it's "
            "gone too", who, ShortTemplate(e.Kinds[l->Kind].Lone), c);
        }
      }
    }
    // The watched ones not gone yet (of one lend, of those not told; 0 and false: all), and when the last of them went (but
    // the tools' own: OwnGone has its own wait)
    int WatchAlive(Entry const& e, ULONGLONG* lastGone = nullptr, int lend = 0, bool untold = false)
    {
      int alive = 0;
      ULONGLONG last = 0;
      for (Watched const& w : e.Watch)
      {
        if (w.Kind == Watched_Before || (lend && w.Lend != lend) || (untold && w.Kind != Watched_Untold))
          continue;
        ULONGLONG gone = GoneAt(w.At);
        if (!gone)
          ++alive;
        else if (gone > last && w.Kind != Watched_Own)
          last = gone;
      }
      if (lastGone)
        *lastGone = last;
      return alive;
    }
    // One of the tools' own gone, its client copy's destructor seen too (or, not known, ClientUnknownMs after its server's;
    // known but its destructor not seen: ClientBoundMs after its server's, bounded true); wait: also ClientAfterMs after a
    // known client's (the release's); none made: true
    bool OwnGone(Own const& o, ULONGLONG now, bool wait, bool* bounded = nullptr)
    {
      if (bounded)
        *bounded = false;
      if (!KeyOf(o.Server))
        return true;
      ULONGLONG server = GoneAt(o.Server);
      if (!server)
        return false;
      // (the destructors stamp on their own threads, maybe after now was read: Since)
      if (KeyOf(o.Client))
      {
        ULONGLONG client = GoneAt(o.Client);
        if (client)
          return !wait || Since(now, client) >= ClientAfterMs;
        if (Since(now, server) < ClientBoundMs)
          return false;
        if (bounded)
          *bounded = true;
        return true;
      }
      return Since(now, server) >= ClientUnknownMs;
    }

    bool Over(int state)
    {
      return state == pose_lone::Bundle_Gone || state == pose_lone::Bundle_Failed || state == pose_lone::Bundle_Lost;
    }
    bool Finished(Entry const& e)
    {
      return Over(e.State) && !e.Key && !e.ReleaseAt && !e.Asking && !AnyLendOn(e);
    }
    // Its load asked of the game's loader and not in (or let go) yet
    bool Loading(Entry const& e)
    {
      return e.Asking || (e.Key && !e.InAt && !e.Released);
    }
    Entry const* LoadingNow()
    {
      for (std::unique_ptr<Entry> const& e : g_Entries)
        if (Loading(*e))
          return e.get();
      return nullptr;
    }
    // Nothing of the tools' made of it is left or on its way (one whose spawn still uses it counts till it's told), and
    // nothing else made from its lent spawners
    bool NothingMade(Entry& e, ULONGLONG now)
    {
      if (AnyLendOn(e) || WatchAlive(e) > 0)
        return false;
      for (Own const& o : e.Owns)
        if (KeyOf(o.Server) && (!OwnGone(o, now, false) || UserOf(e, o.Spawn)))
          return false;
      return true;
    }
    // A lend that's over left its value in its donor's data (a write that failed, or another value there meanwhile): its
    // bundle isn't let go, as the donor's next spawn would read it (the level not read: but while the game quits)
    bool Unreturned(Entry const& e)
    {
      return std::any_of(e.Lends.begin(), e.Lends.end(), [&e](LendRec const& l) { return StillLent(e, l); }) &&
        !(g_Level < 0 && pose_spawn::Quitting());
    }
    // Over for good: its slots given back, its lists emptied
    void Close(Entry& e)
    {
      for (Own& o : e.Owns)
        GiveOwn(o);
      for (Watched& w : e.Watch)
        GiveSlot(g_Characters, w.At);
      for (LendRec& l : e.Lends)
        GiveSlot(g_LoneSpawners, l.Donor);
      GiveSlot(g_LoneSpawners, e.SourceSlot);
      e.Owns.clear();
      e.Watch.clear();
      e.Lends.clear();
    }
    // What's done with forgotten: the own ones gone long enough, the watched ones gone 5 s and off their lists, and the
    // finished entries' lists; the last MaxOver finished entries kept
    void Tidy(ULONGLONG now)
    {
      size_t over = 0;
      for (std::unique_ptr<Entry>& at : g_Entries)
      {
        Entry& e = *at;
        if (Finished(e) && e.Users.empty())
        {
          // (a lost one's key is still to be looked at, LetLostGo, and its lends' fields, RetryPutBack)
          if (e.LostKey)
            continue;
          Close(e);
          ++over;
          continue;
        }
        e.Owns.erase(std::remove_if(e.Owns.begin(), e.Owns.end(), [&](Own& o) {
          bool done = !UserOf(e, o.Spawn) && (KeyOf(o.Server) ? OwnGone(o, now, true) : o.Over &&
            !WatchAlive(e, nullptr, o.Lend, true));
          if (done)
            GiveOwn(o);
          return done; }), e.Owns.end());
        e.Watch.erase(std::remove_if(e.Watch.begin(), e.Watch.end(), [&](Watched& w) {
          LendRec* l = LendOf(e, w.Lend);
          ULONGLONG gone = GoneAt(w.At);
          bool on = l && l->On;
          bool done = (gone && Since(now, gone) > ClientUnknownMs && (w.Absent || !on)) || (w.Kind == Watched_Before && !on);
          if (done)
            GiveSlot(g_Characters, w.At);
          return done; }), e.Watch.end());
      }
      over -= (std::min)(over, MaxOver);
      g_Entries.erase(std::remove_if(g_Entries.begin(), g_Entries.end(), [&over](std::unique_ptr<Entry> const& e) {
        bool goes = over && Finished(*e) && e->Users.empty() && !e->LostKey;
        over -= goes;
        return goes; }), g_Entries.end());
    }
    // (the level not read: a weapon's or a body's keep ends with its donor, as no unload would be seen)
    bool KeepHolds(LendRec const& l)
    {
      return l.Keep && !(l.SpawnerGone && (l.LoadScreenSeen || (g_Level < 0 && !l.Unwatched)));
    }
    // Held for a kept lend now: its loading screen and its donor spawner's destruction not both seen yet, its release not
    // under way (the menu's words: BundleInfo::KeepToUnload, KeptToUnload)
    bool KeptForUnload(Entry const& e)
    {
      return e.Key && !e.ReleaseAt && !e.Released && std::any_of(e.Lends.begin(), e.Lends.end(), KeepHolds);
    }
    // One of its lends was kept as not all made from it are watched: no more are made of it
    bool NotAllWatched(Entry const& e)
    {
      return std::any_of(e.Lends.begin(), e.Lends.end(), [](LendRec const& l) { return l.Unwatched; });
    }
    // Only kept (its weapon, its own body): no spawn uses it, nothing lent, nothing to take out
    bool Resting(Entry const& e)
    {
      return e.State == pose_lone::Bundle_In && e.Users.empty() && !e.Test && !AnyLendOn(e) && KeptForUnload(e) &&
        !NotAllWatched(e);
    }
    // What a kept one (KeptForUnload) still waits for besides the characters made from it, by what isn't seen yet (the
    // menu's words). While lent, a screen seen doesn't count: the lend's end arms the check again (Keep)
    char const* KeptTill(Entry const& e)
    {
      bool screen = false, donor = false;
      for (LendRec const& l : e.Lends)
        if (KeepHolds(l))
        {
          screen = screen || !l.LoadScreenSeen || l.On;
          donor = donor || !l.SpawnerGone;
        }
      return !screen ? "its donor spawner is destroyed" : !donor ? "a loading screen" :
        "the level is reloaded or left";
    }

    // The key let go by the loader at its next update (inside: the bundle was in, so weather's world going first and
    // WorldGoingMs later); nothing asked yet: gone now. visible: the state it shows meanwhile
    void ScheduleRelease(Entry& e, ULONGLONG now, int visible)
    {
      if (e.ReleaseAt || e.Released)
        return;
      if (!e.Key)
      {
        if (e.State == pose_lone::Bundle_Waiting)
          e.State = visible == pose_lone::Bundle_Failed ? pose_lone::Bundle_Failed : pose_lone::Bundle_Gone;
        return;
      }
      bool inside = e.State == pose_lone::Bundle_Checking || e.State == pose_lone::Bundle_In ||
        (e.State == pose_lone::Bundle_Failed && e.InAt);
      if (inside)
      {
        if (!e.WorldGoingSent)
          weather::WorldGoing("the Pose window's lone bundle");
        e.WorldGoingSent = true;
        e.ReleaseAt = now + WorldGoingMs;
      }
      else
        e.ReleaseAt = now ? now : 1;
      e.State = visible;
    }
    // An end before it could be used: failed with why, let go at once (not in) or after WorldGoingMs
    void FailEntry(Entry& e, ULONGLONG now, char const* why, bool warn = true)
    {
      if (Over(e.State))
        return;
      strncpy_s(e.Why, why, _TRUNCATE);
      char who[160];
      Who(e, who, sizeof(who));
      if (warn)
        util::log::Warning("Pose: bundle '%s' (%s): %s", LabelOf(e.Row >= 0 ? e.Row : e.Lone), who, why);
      e.UserGone = e.UserGone || e.Test;
      int was = e.State;
      e.State = pose_lone::Bundle_Failed;
      if (was == pose_lone::Bundle_Waiting || !e.Key)
        return;
      if (was == pose_lone::Bundle_Checking || was == pose_lone::Bundle_In)
      {
        // (in, nothing made of it: the normal order, which waits for nothing then)
        if (!AnyLendOn(e) && !AnyMade(e) && !WatchAlive(e) && !Unreturned(e))
        {
          if (!e.WorldGoingSent)
            weather::WorldGoing("the Pose window's lone bundle");
          e.WorldGoingSent = true;
          e.ReleaseAt = now + WorldGoingMs;
        }
        return;
      }
      e.ReleaseAt = now ? now : 1;
    }

    // Its release when its order allows it (no spawn uses it; no lend on; the tools' own characters' destructors and the 2 s
    // after each known client copy's; every watched one's destructor and 5 s after the last; its kept lends' waits over;
    // nothing lent left in a donor's data)
    void MaybeRelease(Entry& e, ULONGLONG now)
    {
      if (e.ReleaseAt || e.Released || !e.UserGone || e.Asking)
        return;
      auto left = [&e, now] {
        for (Own const& o : e.Owns)
          if (!OwnGone(o, now, true))
            return true;
        ULONGLONG lastGone = 0;
        return WatchAlive(e, &lastGone) > 0 || (lastGone && Since(now, lastGone) < ClientUnknownMs);
      };
      // An in-memory row's end (no key): nothing to let go
      if (e.InMemory)
      {
        if (e.State != pose_lone::Bundle_In || AnyLendOn(e) || left() || Unreturned(e))
          return;
        e.State = pose_lone::Bundle_Gone;
        e.Released = true;
        e.ReleasedAt = now;
        SetWhy(e.Why, sizeof(e.Why), "Its lend is over (its template the game's own, in memory: nothing to let go)");
        char who[160];
        Who(e, who, sizeof(who));
        util::log::Write("Pose: %s: over (its template the heli drop's own, in memory: nothing let go; %s)", who,
          e.UserWhy[0] ? e.UserWhy : "its spawn ended");
        return;
      }
      if (e.State == pose_lone::Bundle_Waiting)
      {
        e.State = pose_lone::Bundle_Gone;
        SetWhy(e.Why, sizeof(e.Why), "Not asked for (%s)", e.UserWhy[0] ? e.UserWhy : "let go before the loader asked for it");
        return;
      }
      if (e.State == pose_lone::Bundle_Asked)
      {
        // (not in yet: at once, the job queue's case of 10-25)
        ScheduleRelease(e, now, pose_lone::Bundle_Failed);
        if (!e.Why[0])
          SetWhy(e.Why, sizeof(e.Why), "Let go before it was in (%s)", e.UserWhy[0] ? e.UserWhy : "its spawn ended");
        return;
      }
      if (!e.Key || AnyLendOn(e) || left() || std::any_of(e.Lends.begin(), e.Lends.end(), KeepHolds) || Unreturned(e))
        return;
      ScheduleRelease(e, now, e.State == pose_lone::Bundle_Failed ? pose_lone::Bundle_Failed : pose_lone::Bundle_Going);
    }

    void PutBack(Entry& e, LendRec& l, char const* how, bool handOver = false);
    // No level on either side (since g_NoLevelAt): all made from it was destroyed with it, so what holds it is over and it's
    // let go WorldGoingMs later; one whose destructor wasn't seen is waited for UnseenMs. An in-memory row holds no bundle
    void LevelGone(Entry& e, ULONGLONG now)
    {
      if (e.InMemory || e.ReleaseAt || e.Released || !e.Key)
        return;
      if (e.State == pose_lone::Bundle_Asked)
      {
        FailEntry(e, now, "the level was unloaded while it loaded: let go");
        return;
      }
      bool unseen = WatchAlive(e) > 0 || std::any_of(e.Owns.begin(), e.Owns.end(), [](Own const& o) {
        return (KeyOf(o.Server) && !GoneAt(o.Server)) || (KeyOf(o.Client) && !GoneAt(o.Client)); });
      if (unseen && Since(now, g_NoLevelAt) < UnseenMs)
        return;
      for (LendRec& l : e.Lends)
        if (l.On)
        {
          l.SpawnerGone = l.NotLive = true;
          PutBack(e, l, "the level was unloaded");
        }
      e.UserGone = true;
      if (!e.UserWhy[0])
        strcpy_s(e.UserWhy, "the level was unloaded");
      if (!e.Stop)
      {
        e.Stop = true;
        strcpy_s(e.StopWhy, "The level was unloaded: its bundle let go");
      }
      char who[160];
      Who(e, who, sizeof(who));
      if (unseen)
        util::log::Warning("Pose: bundle '%s' (%s): the level is unloaded, but one made from it wasn't seen destroyed in %.0f s: "
          "let go all the same (the game's unload waits for it)", LabelOf(e.Row), who, UnseenMs / 1000.0);
      else
        util::log::Write("Pose: bundle '%s' (%s): the level is unloaded, nothing made from it left: let go in %.0f s (the game's "
          "unload waits for it)", LabelOf(e.Row), who, WorldGoingMs / 1000.0);
      ScheduleRelease(e, now, e.State == pose_lone::Bundle_Failed ? pose_lone::Bundle_Failed : pose_lone::Bundle_Going);
    }

    // A lend's fields put back (but over a value that isn't the lent one, or a spawner the game destroyed: left as it is),
    // the lend over; its fence dropped by the server's thread (Unfence; not if it's lent again by then). how: the line's words. Its spawner read as not
    // live, its destructor not seen yet (NotLive): put back by the same guarded compare-exchange all the same, as its data
    // outlives it (it lives in the city alert's partition) and a later spawner on that data would make from the lent
    // template; the exchange writes only over the lent value
    void PutBack(Entry& e, LendRec& l, char const* how, bool handOver)
    {
      if (!l.On)
        return;
      char who[160];
      Who(e, l.Spawn, l.Kind, who, sizeof(who));
      char now198[128] = "";
      char result[260], body[420] = "";
      char const* notLive = l.NotLive ? "its spawner read as not live, its destructor not seen: " : "";
      bool written = false;
      if (l.SpawnerGone && !l.NotLive)
        strcpy_s(result, "nothing written (its spawner was destroyed: put back then)");
      else
      {
        FieldsBack back = PutFieldsBack(l);
        written = back.Template.Done;
        AssetName(Q(l.Data + DataTemplateOffset), now198, sizeof(now198));
        BodyWords(l, back.Body, body, sizeof(body));
        if (!back.Template.Tried)
          _snprintf_s(result, sizeof(result), _TRUNCATE, "%snothing written (the field read another value)", notLive);
        else if (!back.Template.Ok)
          _snprintf_s(result, sizeof(result), _TRUNCATE, "%sits field couldn't be written (a fault%s)", notLive,
            l.NotLive ? ": its data gone?" : "");
        else if (!written)
          _snprintf_s(result, sizeof(result), _TRUNCATE, "%sthe field read 0x%I64X, not the lent 0x%I64X", notLive,
            back.Template.Got, l.LentT);
        else
          _snprintf_s(result, sizeof(result), _TRUNCATE, "%s%s0x%I64X swapped back for 0x%I64X; its spawner's data now reads %s",
            notLive, l.NotLive ? "its data's field put back all the same: " : "", l.Was, l.LentT, now198[0] ? LastPart(now198) :
            "(a name that can't be read)");
      }
      util::log::Write("Pose: %s: the Template %s, %s: %s%s; fence %s", who, written ? "put back" : "left as it is", how,
        result, body, handOver ? "kept" : "dropped");
      l.On = false;
      l.Due[0] = 0;
      if (l.Keep)
        Keep(l, true);   // (all made from the lent template is made by now: only a screen after now counts)
      g_Unfence.push_back(l.Spawner);
    }

    // The lent spawner's characters now, those it let go with them, into the watch (server thread, plain reads); a watched
    // address missing from both lists (read whole) marked absent (Watch)
    void ScanDonor(Entry& e, LendRec& l)
    {
      std::vector<__int64> list;
      if (!AddList(l.Spawner, false, list))
        return;
      if (AddList(l.Spawner, true, list))
        for (Watched& w : e.Watch)
          if (w.Lend == l.Id && std::find(list.begin(), list.end(), KeyOf(w.At)) == list.end())
            w.Absent = true;
      for (__int64 c : list)
        Watch(e, l, c);
    }
    // Whether a character of that lend, seen less than ClientWaitMs ago, has no client copy known for that long (its server
    // one destroyed or not: its client copy may still be made)
    bool ClientPending(Entry const& e, LendRec const& l, ULONGLONG now, ULONGLONG knownMs = 0)
    {
      for (Watched const& w : e.Watch)
      {
        if (w.Lend != l.Id || w.Kind == Watched_Before || Since(now, w.Seen) >= ClientWaitMs)
          continue;
        bool known = std::any_of(e.Owns.begin(), e.Owns.end(), [&w, now, knownMs](Own const& o) {
          return KeyOf(o.Server) == KeyOf(w.At) && KeyOf(o.Client) && Since(now, o.ClientAt) >= knownMs; });
        if (!known)
          return true;
      }
      return false;
    }
    // A lend's early end: put back now, or with a lent body and a client copy still on its way at a later update (Due;
    // ServerUpdate): that copy would take the donor's own body from the data
    void PutBackOrWait(Entry& e, LendRec& l, char const* how, ULONGLONG now)
    {
      if (!l.LentBody || !ClientPending(e, l, now) || (l.Due[0] && Since(now, l.DueAt) >= ClientWaitMs))
      {
        PutBack(e, l, how);
        return;
      }
      if (l.Due[0])
        return;
      strncpy_s(l.Due, how, _TRUNCATE);
      l.DueAt = now;
      char who[160];
      Who(e, l.Spawn, l.Kind, who, sizeof(who));
      util::log::Write("Pose: %s: %s: its template and body are put back once its client copy is known (%.0f s at most)", who,
        l.Due, ClientWaitMs / 1000.0);
    }
    // Every lend put back (kind: that kind's, -1 all), at once or (wait) as PutBackOrWait does
    void PutBackAll(Entry& e, char const* how, ULONGLONG now, bool wait, int kind = -1)
    {
      for (LendRec& l : e.Lends)
        if (l.On && !l.SpawnerGone && (kind < 0 || l.Kind == kind))
        {
          ScanDonor(e, l);
          TellWatched(e);
          if (wait)
            PutBackOrWait(e, l, how, now);
          else
            PutBack(e, l, how);
        }
    }

    // ---- A kind's bundle
    char const* BundleOf(int row)
    {
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      return k && !k->InMemory && k->Bundle ? k->Bundle : "";
    }
    bool SameBundle(int a, int b)
    {
      return BundleOf(a)[0] && !_stricmp(BundleOf(a), BundleOf(b));
    }
    // Whether row held's bundle has that row's template: its own, the one its spawns load, or another that holds it too
    bool Serves(int held, int lone)
    {
      if (SameBundle(held, lone) || SameBundle(held, pose_lone::LoadRow(lone)))
        return true;
      pose_spawn_catalog::LoneKind const* k = Kind(lone);
      for (int i = 0; k && i < k->AlsoInCount; ++i)
        if (!_stricmp(BundleOf(held), k->AlsoIn[i]))
          return true;
      return false;
    }
    // That row's kind in it, by its template (two rows may have one), -1 none
    int KindOf(Entry const& e, int lone)
    {
      for (int i = 0; i < (int)e.Kinds.size(); ++i)
        if (Kind(lone) && Kind(e.Kinds[i].Lone) && !_stricmp(Kind(lone)->Template, Kind(e.Kinds[i].Lone)->Template))
          return i;
      return -1;
    }
    bool KindUsed(Entry const& e, int kind)
    {
      return std::any_of(e.Users.begin(), e.Users.end(), [kind](User const& u) { return u.Kind == kind; });
    }
    // Whether one more spawn of that row can use it: In and checked, none of its lends kept for what isn't watched, that
    // kind's spawns not being taken out
    bool Joinable(Entry const& e, int lone)
    {
      pose_spawn_catalog::LoneKind const* k = Kind(lone);
      if (!k || e.Test || e.State != pose_lone::Bundle_In || !e.Ready || e.Stop || e.ReleaseAt || e.Released ||
          NotAllWatched(e) || !(k->InMemory ? e.InMemory && e.Lone == lone && !e.SourceGone : Serves(e.Row, lone)))
        return false;
      int kind = KindOf(e, lone);
      return kind < 0 || !e.Kinds[kind].Stop || !KindUsed(e, kind);
    }
    // The entry that holds (or asks for) that row's bundle, or its other row's
    Entry* Holding(int lone, int alt)
    {
      for (std::unique_ptr<Entry>& at : g_Entries)
      {
        Entry const& e = *at;
        if (Finished(e))
          continue;
        for (int mine : { e.Row >= 0 ? e.Row : e.Lone, e.Row >= 0 ? NoRow : e.Alt })
          if (SameBundle(mine, lone) || SameBundle(mine, alt))
            return at.get();
      }
      return nullptr;
    }
    // Its MaxCountSimultaneously (its own cell's, or its set connection's), -1 not read or no limit
    int AtOnceOf(__int64 spawner)
    {
      __int64 link = Q(spawner + AtOnceCellOffset);
      __int64 valueAt = link && (D(link + 0x1C) & 0x40) ? Q(link) : Q(spawner + AtOnceCellOffset + 8);
      return valueAt ? (int)D(valueAt) : -1;
    }
    // Whether a lend takes one more: on and not ending, its fields the lent ones, its spawner on with no spawn on its way and
    // room at once
    bool LendTakes(LendRec const& l, char* why, size_t size)
    {
      if (!l.On || l.Stop || l.Foreign || l.ForeignBody || l.Due[0] || l.SpawnerGone)
        return No(why, size, "its lend is over");
      BYTE on = 0, flags = 0;
      if (!ReadRaw(&on, l.Spawner + SpawnerOnOffset, 1) || !on)
        return No(why, size, "it isn't on");
      if (Q(l.Data + DataTemplateOffset) != l.LentT)
        return No(why, size, "its Template isn't the lent one now");
      if (l.LentBody && Q(l.Data + DataBodyOffset) != l.LentBody)
        return No(why, size, "its body isn't the lent one now");
      if (!ReadRaw(&flags, l.Spawner + SpawnerFlagsOffset, 1) || (flags & SpawnOnWayBits))
        return No(why, size, "a spawn of the game's is on its way, or its auto-spawn is cancelled (its state bits %02X)", flags);
      int atOnce = AtOnceOf(l.Spawner), alive = ReadList(l.Spawner, false, nullptr, 0);
      if (alive < 0)
        return No(why, size, "its characters can't be read");
      if (atOnce >= 0 && alive >= atOnce)
        return No(why, size, "it has %d characters now, all its MaxCountSimultaneously allows", alive);
      return true;
    }

    // ---- The hand-over: a lent spawner put back and lent to another kind while what it made lives on
    bool HandsOver()
    {
      return g_HandOver.load() && g_LinkCode;
    }
    // A seat of a heli drop's, by its place in the drop's prefab
    bool DonorPlace(__int64 spawner)
    {
      float at[3];
      if (!ReadRaw(at, Q(spawner + SpawnerDataOffset) + DataPlaceOffset, sizeof(at)))
        return false;
      for (pose_spawn_catalog::LoneKind const& k : pose_spawn_catalog::Lones)
        for (int d = 0; d < k.DonorCount && d < pose_spawn_catalog::MaxLoneDonors; ++d)
          if (fabsf(at[0] - k.Donors[d].X) <= DonorPlaceSlack && fabsf(at[1] - k.Donors[d].Y) <= DonorPlaceSlack &&
              fabsf(at[2] - k.Donors[d].Z) <= DonorPlaceSlack)
            return true;
      return false;
    }
    __int64 ClientSpawnerOf(Own const& o)
    {
      return KeyOf(o.Client) && !GoneAt(o.Client) ? Q(KeyOf(o.Client) + ClientSpawnerOffset) : 0;
    }
    // Its client copy seen linked to its lent spawner's data, said once
    void Link(Entry& e, Own& o, ULONGLONG now)
    {
      LendRec const* l = LendOf(e, o.Lend);
      __int64 from = !o.LinkedAt && l && g_LinkCode ? ClientSpawnerOf(o) : 0;
      if (!from || Q(from + SpawnerDataOffset) != l->Data)
        return;
      o.LinkedAt = now ? now : 1;
      char who[160];
      Who(e, o.Spawn, l->Kind, who, sizeof(who));
      util::log::Write("Pose: %s: its client copy 0x%I64X is linked to its spawner's data 0x%I64X (%.1f s after it was found)", who,
        KeyOf(o.Client), l->Data, Since(now, o.ClientAt) / 1000.0);
    }
    // Made, and both its copies done with what its spawner's data reads
    bool Done(Own const& o, ULONGLONG now)
    {
      if (!KeyOf(o.Server) || GoneAt(o.Server))
        return KeyOf(o.Server) && OwnGone(o, now, false);
      return o.LinkedAt && !GoneAt(o.Client) && Since(now, o.LinkedAt) >= ClientKnownMs;
    }
    // Whether the game's last heli drop is over
    bool DropOver(ULONGLONG now, char* why, size_t size)
    {
      return !g_DropAt || Since(now, g_DropAt) >= DropQuietMs || No(why, size, "the game's heli drop began %.0f s ago",
        Since(now, g_DropAt) / 1000.0);
    }
    // Whether a spawner's data may be another kind's with its characters there: each the tools' own and done, its client copy
    // in the client spawner's list and no other one's match
    bool OnlyDone(__int64 spawner, ULONGLONG now, char* why, size_t size)
    {
      if (!HandsOver())
        return No(why, size, "");
      if (!DropOver(now, why, size))
        return false;
      std::vector<__int64> list, clients, linked;
      if (!AddList(spawner, false, list))
        return No(why, size, "its characters can't be read");
      for (std::unique_ptr<Entry> const& e : g_Entries)
        for (LendRec const& l : e->Lends)
          for (Own const& o : e->Owns)
          {
            if (l.Spawner != spawner || l.SpawnerGone || o.Lend != l.Id)
              continue;
            if (!KeyOf(o.Server))
              return No(why, size, "one is still being made there");
            if (!Done(o, now))
              return No(why, size, "the client copy of the last one made there isn't known for %.0f s yet", ClientKnownMs / 1000.0);
            // (a gone one's address may be another character's by now)
            auto at = GoneAt(o.Server) ? list.end() : std::find(list.begin(), list.end(), KeyOf(o.Server));
            if (at == list.end())
              continue;
            list.erase(at);
            clients.push_back(KeyOf(o.Client));
          }
      if (!list.empty())
        return No(why, size, "it has %d the tools didn't make of a lent template", (int)list.size());
      for (__int64 client : clients)
      {
        __int64 from = Q(client + ClientSpawnerOffset), begin = Q(from + ClientListBegin), end = Q(from + ClientListBegin + 8);
        linked.assign(begin && end > begin && end - begin <= 4096 * 8 ? (size_t)(end - begin) / 8 : 0, 0);
        if (linked.empty() || !ReadRaw(linked.data(), begin, linked.size() * 8) || Q(from + SpawnerDataOffset) !=
            Q(spawner + SpawnerDataOffset) || std::find(linked.begin(), linked.end(), client) == linked.end() ||
            std::count(clients.begin(), clients.end(), client) != 1)
          return No(why, size, "the client copy 0x%I64X matched to one made there isn't in its client spawner's list, or is "
            "matched twice", client);
      }
      return true;
    }
    // Whether a lent spawner may be put back for another kind now
    bool HandOverReady(Entry const& e, LendRec const& l, ULONGLONG now, char* why, size_t size)
    {
      if (!LendTakes(l, why, size))
        return false;
      if (e.Stop || e.Kinds[l.Kind].Stop)
        return No(why, size, "its spawns are being taken out");
      if (l.Unsure || l.Unwatched || std::any_of(e.Watch.begin(), e.Watch.end(), [&l](Watched const& w) {
            return w.Lend == l.Id && (w.Kind == Watched_Untold || w.Kind == Watched_Games) && !GoneAt(w.At); }))
        return No(why, size, "one made of it may be the game's, or isn't known");
      return OnlyDone(l.Spawner, now, why, size);
    }
    // Once a lend, its own one linked: what was made before it on the same spawner and lives still, with its body and client
    // copy
    void TellOthers(Entry& e, LendRec& l, ULONGLONG now)
    {
      if (!l.Others || l.OthersTold || std::none_of(e.Owns.begin(), e.Owns.end(), [&l, now](Own const& o) {
            return o.Lend == l.Id && !GoneAt(o.Server) && Done(o, now); }))
        return;
      l.OthersTold = true;
      char who[160], text[1200] = "";
      bool lost = false;
      for (std::unique_ptr<Entry> const& other : g_Entries)
        for (LendRec const& before : other->Lends)
          for (Own const& o : other->Owns)
          {
            if (before.Spawner != l.Spawner || before.Id >= l.Id || o.Lend != before.Id || !KeyOf(o.Server) || GoneAt(o.Server))
              continue;
            char body[128];
            Who(*other, o.Spawn, before.Kind, who, sizeof(who));
            AssetName(Q(Q(Q(KeyOf(o.Server) + CharacterBusOffset) + BusMadeOffset) + MadeBlueprintOffset), body, sizeof(body));
            size_t used = strlen(text);
            lost = lost || GoneAt(o.Client);
            _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE, "; %s 0x%I64X on %s, its client copy 0x%I64X %s", who,
              KeyOf(o.Server), body[0] ? LastPart(body) : "(not read)", KeyOf(o.Client), GoneAt(o.Client) ? "GONE" :
              ClientSpawnerOf(o) ? "linked" : "not linked now");
          }
      Who(e, l.Spawn, l.Kind, who, sizeof(who));
      (lost ? util::log::Warning : util::log::Write)("Pose: %s: the spawner 0x%I64X (the heli drop's #%d) was handed over; made "
        "there before and still out%s", who, l.Spawner, l.Seat, text[0] ? text : ": none");
    }

    // The one a spawn of that row joins: first one whose lent spawner takes one more of it (lent), nullptr none
    Entry* ToJoin(int lone, bool& lent)
    {
      Entry* first = nullptr;
      lent = false;
      for (std::unique_ptr<Entry>& e : g_Entries)
        if (Joinable(*e, lone))
        {
          char why[200];
          int kind = KindOf(*e, lone);
          for (LendRec const& l : e->Lends)
            if (l.Kind == kind && LendTakes(l, why, sizeof(why)))
            {
              lent = true;
              return e.get();
            }
          first = first ? first : e.get();
        }
      return first;
    }
    // A spawn's character from a lend, its slots taken before the ask; false out of memory
    bool AddOwn(Entry& e, int spawn, int lend)
    {
      Own o;
      o.Spawn = spawn;
      o.Lend = lend;
      o.Server = TakeSlot(g_Characters, 0);
      o.Client = TakeSlot(g_Characters, 0);
      if (!o.Server || !o.Client)
      {
        GiveOwn(o);
        return false;
      }
      // (a retry: its ended ask's)
      e.Owns.erase(std::remove_if(e.Owns.begin(), e.Owns.end(), [spawn](Own& old) {
        if (old.Spawn == spawn)
          GiveOwn(old);
        return old.Spawn == spawn; }), e.Owns.end());
      e.Owns.push_back(o);
      return true;
    }

    // The missions' why for a lone bundle: StoryPlaceClear's, its story-person words cut off
    void MissionWords(char const* why, char* out, size_t size)
    {
      strncpy_s(out, size, why, _TRUNCATE);
      static char const* const Tails[] = { ": story people", ": that mission is linked to this place" };
      for (char const* tail : Tails)
        if (char* at = strstr(out, tail))
          *at = 0;
    }

    // Under g_Mutex: the story flags against the snapshot of the ask, 10 s after each release (server thread)
    // ... one release's slot
    void AfterReadOne(After& slot, ULONGLONG now)
    {
      if (!slot.Pending || now < slot.At || util::hooks::LoadScreenShown())
        return;
      slot.Pending = false;
      char changes[1200] = "";
      int changed = 0, unread = 0;
      for (int i = 0; i < story_reads::StoryFlagCount; ++i)
      {
        int value = 0;
        int status = story_reads::ReadFlag(story_reads::StoryFlagHash(i), &value);
        int bs = slot.BeforeStatus[i], bv = slot.BeforeValue[i];
        bool was = bs == story_reads::Read_Value || bs == story_reads::Read_Absent;
        bool is = status == story_reads::Read_Value || status == story_reads::Read_Absent;
        if (!was || !is)
        {
          ++unread;
          continue;
        }
        if (bs == status && (status == story_reads::Read_Absent || bv == value))
          continue;
        char a[24], b[24];
        if (bs == story_reads::Read_Absent)
          strcpy_s(a, "absent");
        else
          sprintf_s(a, "%d", bv);
        if (status == story_reads::Read_Absent)
          strcpy_s(b, "absent");
        else
          sprintf_s(b, "%d", value);
        size_t used = strlen(changes);
        _snprintf_s(changes + used, sizeof(changes) - used, _TRUNCATE, "%s%s %s -> %s", changed ? ", " : "",
          story_reads::StoryFlagName(i), a, b);
        ++changed;
      }
      if (changed)
        util::log::Warning("Progression (read only) %.0f s after the lone bundle %s was let go: CHANGED since it was asked "
          "for: %s (%d not compared)", AfterReadMs / 1000.0, slot.Label, changes, unread);
      else if (unread >= story_reads::StoryFlagCount)
        util::log::Write("Progression (read only) %.0f s after the lone bundle %s was let go: the %d story flags the tools "
          "read: not compared (none of them read both when it was asked for and now)", AfterReadMs / 1000.0, slot.Label,
          story_reads::StoryFlagCount);
      else
        util::log::Write("Progression (read only) %.0f s after the lone bundle %s was let go: the %d story flags the tools "
          "read: unchanged since it was asked for%s", AfterReadMs / 1000.0, slot.Label,
          story_reads::StoryFlagCount - unread, unread ? " (some not read then or now)" : "");
    }
    void AfterRead(ULONGLONG now)
    {
      for (After& a : g_After)
        AfterReadOne(a, now);
    }

    // Under g_Mutex: how far a load of many chunks raised the game's job queue, in CT.log once for each peak of it
    void LogQueueRise(Entry& e)
    {
      int chunks = ChunksOf(e.Row);
      if (e.QueueAtAsk < 0 || e.QueueRoom <= 0 || chunks < e.QueueRoom / 2 || e.QueuePeak <= e.QueueLogged)
        return;
      e.QueueLogged = e.QueuePeak;
      int rise = (std::max)(0, e.QueuePeak - e.QueueAtAsk);
      util::log::Write("Pose: bundle '%s' (%d chunks): the game's job queue (%d) rose by %d at most while it loaded (%.2f a "
        "chunk)", BundleOf(e.Row), chunks, e.QueueRoom, rise, (float)rise / chunks);
    }

    // ---- The loader's side (the game's main thread)

    // The loader's loads in flight (+ 0x1A21C, read under its lock), -1 not read
    int LoadsInFlight(__int64 loader)
    {
      g_Lock((void*)(loader + LoaderLockOffset));
      unsigned v = 0;
      bool ok = ReadRaw(&v, loader + LoadsInFlightOffset, sizeof(v));
      g_Unlock((void*)(loader + LoaderLockOffset));
      return ok ? (int)v : -1;
    }
    // A compartment's bundle name (its table entry's + 0x70), "" none
    void CompartmentName(unsigned c, char* out, size_t size)
    {
      out[0] = 0;
      if (c >= Compartments)
        return;
      __int64 entry = Q((__int64)g_gameHandle + CompartmentTableRva + (__int64)c * 8);
      Text(entry ? Q(entry + CompartmentNameOffset) : 0, out, size);
    }
    // A parent's compartment by its bundle name (case-blind), and the loader's entry for that name in with it: true
    bool ParentIn(__int64 loader, char const* name, unsigned short& compartment)
    {
      unsigned found = NoCompartment;
      for (unsigned c = 0; c < Compartments && found == NoCompartment; ++c)
      {
        char n[160];
        CompartmentName(c, n, sizeof(n));
        if (n[0] && !_stricmp(n, name))
          found = c;
      }
      if (found == NoCompartment)
        return false;
      int key = g_Key(0, name, KindSubLevel);
      unsigned short c = NoCompartment;
      __int64 heap = 0;
      if (!key || !g_IsIn(loader, key, &c, &heap) || c != found)
        return false;
      compartment = (unsigned short)found;
      return true;
    }

    struct Found
    {
      __int64 Registry, Record, Template, Look, Weapon, Body;
      int Item, Parts;
      __int64 Unlocks[MaxPicks];
    };
    // A file's record in a partition registry by its guid, 0 not there
    __int64 RecordOf(__int64 registry, unsigned char const* guid)
    {
      __int64 buckets = Q(registry + RegistryBucketsOffset);
      unsigned count = D(registry + RegistryCountOffset);
      if (!buckets || !count || count > (1u << 22))
        return 0;
      unsigned d1 = 0;
      unsigned short d2 = 0, d3 = 0;
      memcpy(&d1, guid, 4);
      memcpy(&d2, guid + 4, 2);
      memcpy(&d3, guid + 6, 2);
      unsigned bucket = (d1 + d2 + d3) % count;
      __int64 node = Q(buckets + (__int64)bucket * 8);
      for (int steps = 0; node && steps < 256; ++steps, node = Q(node + 0x10))
      {
        BYTE key[16];
        if (ReadRaw(key, Q(node), sizeof(key)) && !memcmp(key, guid, 16))
          return Q(node + 8);
      }
      return 0;
    }
    // Its template in compartment c's registry by its file guid, checked: "" found, else why not (main thread)
    void Find(pose_spawn_catalog::LoneKind const& k, unsigned c, Found& f, char* why, size_t size)
    {
      f = Found{};
      why[0] = 0;
      __int64 base = (__int64)g_gameHandle;
      __int64 entry = Q(base + CompartmentTableRva + (__int64)c * 8);
      f.Registry = entry ? Q(entry + CompartmentRegistryOffset) : 0;
      __int64 vtable = f.Registry ? Q(f.Registry) : 0;
      bool lookup = false;
      for (int s = 0; s < 32 && vtable && !lookup; ++s)
        lookup = Q(vtable + s * 8) == base + RegistryGuidLookupRva;
      if (!lookup)
      {
        _snprintf_s(why, size, _TRUNCATE, "its compartment %u's partition registry isn't as the tools know it", c);
        return;
      }
      __int64 buckets = Q(f.Registry + RegistryBucketsOffset);
      unsigned count = D(f.Registry + RegistryCountOffset);
      if (!buckets || !count || count > (1u << 22))
      {
        _snprintf_s(why, size, _TRUNCATE, "its compartment %u's partition registry has no buckets (%u)", c, count);
        return;
      }
      f.Record = RecordOf(f.Registry, k.FileGuid);
      if (!f.Record)
      {
        _snprintf_s(why, size, _TRUNCATE, "its template's partition isn't in its compartment %u's registry", c);
        return;
      }
      __int64 objects = Q(f.Record + RecordObjectsOffset);
      for (int i = 0; i < MaxRecordObjects && objects && !f.Template; ++i)
      {
        __int64 o = Q(objects + 8 * (__int64)i);
        char name[160];
        AssetName(o, name, sizeof(name));
        if (o && Q(o) == base + TemplateVTableRva && name[0] && !_stricmp(name, k.Template))
        {
          f.Template = o;
          f.Item = i;
        }
      }
      if (!f.Template)
      {
        _snprintf_s(why, size, _TRUNCATE, "its partition's first %d objects hold no PamCharacterSpawnTemplateData named %s",
          MaxRecordObjects, LastPart(k.Template));
        return;
      }
      f.Look = Q(f.Template + TemplateLookOffset);
      f.Weapon = Q(f.Template + TemplateWeaponOffset);
      if (!f.Look || Q(f.Look) != base + CcdVTableRva)
      {
        _snprintf_s(why, size, _TRUNCATE, "its template's look (0x%I64X) isn't a PamCustomizeCharacterData", f.Look);
        return;
      }
      if (k.Weapon && !f.Weapon)
      {
        strncpy_s(why, size, "its template has no weapon, where the catalog says it has one", _TRUNCATE);
        return;
      }
      __int64 groups = Q(f.Look + CcdGroupsOffset);
      unsigned n = groups ? D(groups - 4) : 0;
      if (n < 1 || n > (unsigned)MaxGroups)
      {
        _snprintf_s(why, size, _TRUNCATE, "its look's groups aren't as the tools know them (%u)", n);
        return;
      }
      for (unsigned g = 0; g < n; ++g)
      {
        __int64 picks = Q(groups + 8 * (__int64)g);
        unsigned m = picks ? D(picks - 4) : 0;
        if (m < 1 || m > 8)
        {
          _snprintf_s(why, size, _TRUNCATE, "its look's group %u has %u picks", g, m);
          return;
        }
        for (unsigned p = 0; p < m; ++p)
        {
          // (its vtable compared, the VisualUnlockAsset's checked by CodeKnown as the template's and the look's: nothing
          // of the pick's is run)
          __int64 unlock = Q(picks + 8 * (__int64)p);
          if (!unlock || Q(unlock) != base + VisualUnlockVTableRva || f.Parts >= MaxPicks)
          {
            _snprintf_s(why, size, _TRUNCATE, "its look's group %u pick %u isn't a VisualUnlockAsset", g, p);
            return;
          }
          f.Unlocks[f.Parts++] = unlock;
        }
      }
    }
    // An unlock's index in the game's parts list (0 not there, -1 the map not read)
    int UnlockIndex(__int64 unlock)
    {
      __int64 holder = Q((__int64)g_gameHandle + UnlockMapRva);
      if (!holder)
        return -1;
      __int64 anchor = holder + UnlockAnchorOffset;
      __int64 node = Q(holder + UnlockRootOffset);
      for (int depth = 0; node && node != anchor && depth < 64; ++depth)
      {
        unsigned __int64 key = (unsigned __int64)Q(node + UnlockKeyOffset);
        if ((unsigned __int64)unlock < key)
          node = Q(node + 8);
        else if ((unsigned __int64)unlock > key)
          node = Q(node + 0);
        else
          return (int)W(node + UnlockIndexOffset);
      }
      return 0;
    }
    unsigned Registered(__int64 object)
    {
      if (!object)
        return NoCompartment;
      __int64 r = 0;
      __try
      {
        r = g_Registered((__int64)g_gameHandle + NetRegistryRva, object);
      }
      __except (EXCEPTION_EXECUTE_HANDLER)
      {
        return NoCompartment;
      }
      return (unsigned)(r & 0xFFFF);
    }
    // A LendBody row's own body, in the same registry as its template (after Find): "" found (f.Body), else why not
    void FindBody(pose_spawn_catalog::LoneKind const& k, unsigned c, Found& f, char* why, size_t size)
    {
      why[0] = 0;
      __int64 record = RecordOf(f.Registry, k.BodyGuid), objects = record ? Q(record + RecordObjectsOffset) : 0, body = 0;
      for (int i = 0; i < MaxRecordObjects && objects && !body; ++i)
      {
        __int64 o = Q(objects + 8 * (__int64)i);
        char name[160];
        AssetName(o, name, sizeof(name));
        if (name[0] && !_stricmp(name, k.OwnBody))
          body = o;
      }
      unsigned reg = body ? Registered(body) : NoCompartment;
      if (!record)
        _snprintf_s(why, size, _TRUNCATE, "its body's partition (%s) isn't in its compartment %u's registry", LastPart(k.OwnBody),
          c);
      else if (!body)
        _snprintf_s(why, size, _TRUNCATE, "its body's partition's first %d objects hold none named %s", MaxRecordObjects,
          LastPart(k.OwnBody));
      else if (Q(body + BlueprintObjectOffset) < 0x10000)
        _snprintf_s(why, size, _TRUNCATE, "its body %s (0x%I64X) has no object", LastPart(k.OwnBody), body);
      else if (reg != c)
        _snprintf_s(why, size, _TRUNCATE, "its body %s isn't registered with the game's network registry (%u, not %u)",
          LastPart(k.OwnBody), reg, c);
      else
        f.Body = body;
    }
  }
}

// ---- The API

void pose_lone::Init()
{
  g_Available = false;
  __int64 bad = CodeKnown();
  if (bad)
    _snprintf_s(g_Why, sizeof(g_Why), _TRUNCATE, "The game's bundle loader, registry or level code isn't what the tools "
      "know (at 0x%I64X)", bad);
  else if (!replay_bundles::Available())
    strcpy_s(g_Why, "The game's bundle loader isn't hooked (see CT.log: Replay bundles)");
  else
  {
    __int64 base = (__int64)g_gameHandle;
    g_Request = (tLoaderRequest)(base + LoaderRequestRva);
    g_Release = (tLoaderRelease)(base + LoaderReleaseRva);
    g_IsIn = (tLoaderIsIn)(base + LoaderIsInRva);
    g_RequestMake = (tRequestMake)(base + RequestMakeRva);
    g_StringFree = (tStringFree)(base + StringFreeRva);
    g_Lock = (tLock)(base + LockRva);
    g_Unlock = (tLock)(base + UnlockRva);
    g_Key = (tKey)(base + KeyRva);
    g_Registered = (tRegistered)(base + RegisteredRva);
    g_SpawnContext = (tSpawnContext)(base + SpawnContextRva);
    g_IndexGetter = (tGetter)(base + IndexGetterRva);
    g_TemplateGetter = (tGetter)(base + TemplateGetterRva);
    g_AutoSpawnGetter = (tGetter)(base + AutoSpawnGetterRva);
    g_CellRead = (tCellRead)(base + CellReadRva);
    g_SpawnBody = (tSpawnBody)(base + SpawnBodyRva);
    g_Available = true;
    g_Why[0] = 0;
    g_LinkCode = CodeIs(LinkCode);
    if (!g_LinkCode)
      util::log::Warning("Pose: lone bundles: the client characters' link to their spawner isn't what the tools know (at "
        "0x%I64X): a lent spawner isn't handed over to another kind", 0x140000000ll + LinkCode.Rva);
  }
  int bundles = 0, donors = 0, inMemory = 0;
  for (int k = 0; k < pose_spawn_catalog::LoneCount; ++k)
  {
    inMemory += pose_spawn_catalog::Lones[k].InMemory;
    bundles += !pose_spawn_catalog::Lones[k].InMemory;
    donors += !pose_spawn_catalog::Lones[k].InMemory && pose_spawn_catalog::Lones[k].DonorCount > 0;
  }
  if (g_Available)
    util::log::Write("Pose: lone bundles: the game's bundle loader and registry code are as read: a spawn template's bundle "
      "can be loaded by itself (%d kinds, %d of them with a donor spawner; %d kind%s made from memory, no bundle)", bundles,
      donors, inMemory, inMemory == 1 ? "" : "s");
  else
    util::log::Warning("Pose: lone bundles: %s: no bundle is loaded by itself", g_Why);
}

void pose_lone::SetOwnBodies(int which)
{
  g_OwnBodies.store(which);
}

void pose_lone::SetOwnBodyKeep(bool keep)
{
  g_OwnBodyKeep.store(keep);
}

void pose_lone::SetHandOver(bool on)
{
  g_HandOver.store(on);
}

bool pose_lone::OwnBody(int lone)
{
  return LendsBody(lone);
}

char const* pose_lone::KeptWhy(int lone)
{
  pose_spawn_catalog::LoneKind const* k = Kind(lone);
  return k && k->KeepForWeapon ? "its weapon may be left in the world" : LendsBody(lone) && g_OwnBodyKeep.load() ?
    "it was made on its own body, which is in that bundle" : nullptr;
}

bool pose_lone::Available()
{
  return g_Available;
}

char const* pose_lone::WhyUnavailable()
{
  return g_Why;
}

char const* pose_lone::WhyNoLend()
{
  // (the characters' destructors are the lend's only word that its own character and the watched ones went: without
  // them its template would stay lent, the game's heli drops made from it, its bundle held to the end; review FINAL 3)
  if (!util::hooks::CharacterDtorsHooked())
    return "The characters' destructors aren't hooked (see CT.log): a lent template couldn't be put back when its "
      "character goes";
  return nullptr;
}

int pose_lone::AskBundle(int lone, int alt, bool test, int spawn, int const* beforeStatus, int const* beforeValue, char* why,
  size_t whySize)
{
#define refuse(...) (No(why, whySize, __VA_ARGS__), 0)
  if (!g_Available)
    return refuse("%s", g_Why);
  pose_spawn_catalog::LoneKind const* k = Kind(lone);
  pose_spawn_catalog::LoneKind const* a = alt >= 0 ? Kind(alt) : nullptr;
  if (!k || (alt >= 0 && !a))
    return refuse("That kind's bundle isn't one the tools load by itself");
  if (!test && k->DonorCount <= 0)
    return refuse("That kind has no spawner its template can be lent to: only its bundle's test is offered");
  // (a spawn lends its template: only with the destructors' hooks in; the Diagnostics test makes no character)
  if (!test)
    if (char const* no = WhyNoLend())
      return refuse("%s", no);
  int recorded = 0, held = 0, in = 0;
  replay_bundles::Status(recorded, held, in);
  if (held > 0)
    return refuse("The replay holds %d bundles now: one of its own is loaded only while it holds none", held);
  // (Windows' commit: 1 GiB left after it, 4 for a big one, plus twice its size)
  float unc = (std::max)(k->UncMiB, a ? a->UncMiB : 0.f);
  unsigned long long left = g_CommitLeft();
  bool big = Big(lone) || Big(alt);
  unsigned long long need = (big ? BigCommitFloor : CommitFloor) + (unsigned long long)(2.0 * unc * 1048576.0);
  if (left != ~0ull && left < need && big)
    return refuse("Windows' commit left is %.2f GB: a load over %.0f MB (%.1f MB) is asked only with %.2f GB or more left "
      "(4 GB plus twice its unpacked size)", left / 1073741824.0, pose_spawn_catalog::BigLoneMiB, (std::max)(k->MiB, a ?
      a->MiB : 0.f), need / 1073741824.0);
  if (left != ~0ull && left < need)
    return refuse("Windows' commit left is %.2f GB: a bundle of %.1f MB is loaded only with %.2f GB or more left", left /
      1073741824.0, unc, need / 1073741824.0);
  // Many chunks only with the tools' hook for a full job queue in
  int chunks = (std::max)(ChunksOf(lone), ChunksOf(alt));
  if (chunks > ManyChunks && !util::hooks::JobQueueGuardOn())
    return refuse("The tools' guard for a full game job queue isn't in (see CT.log): a load of %d chunks could hang the game: "
      "not asked", chunks);
  ULONGLONG now = Now();
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (test)
    for (std::unique_ptr<Entry> const& e : g_Entries)
      if (!Finished(*e))
        return refuse("%s (%s): one at a time", e->InMemory ? "One made from memory by the tools (no bundle) is in the level "
          "already" : "A bundle of the tools' own is loaded or being let go already", LabelOf(e->Row >= 0 ? e->Row : e->Lone));
  // (the key is the name's: never asked for while another entry has it)
  if (test ? Holding(lone, alt) : Holding(LoadRow(lone), NoRow))
  {
    refuse("Its bundle is held already and no more are made of it now");
    return -1;
  }
  std::unique_ptr<Entry> made(new Entry);
  Entry& e = *made;
  e.Handle = ++g_NextHandle;
  e.Lone = lone;
  e.Alt = a ? alt : NoRow;
  e.Test = test;
  e.Spawn = spawn;
  e.State = Bundle_Waiting;
  e.CreatedAt = e.WaitFrom = e.AskedAt = now;
  e.CommitNeed = need;
  e.Kinds.resize(1);
  e.Kinds[0].Lone = lone;
  if (!test)
    e.Users.push_back({ spawn, 0 });
  for (int i = 0; i < story_reads::StoryFlagCount; ++i)
  {
    e.BeforeStatus[i] = beforeStatus ? beforeStatus[i] : story_reads::Read_NotChecked;
    e.BeforeValue[i] = beforeValue ? beforeValue[i] : 0;
  }
  g_Entries.push_back(std::move(made));
  if (why && whySize)
    why[0] = 0;
  return e.Handle;
#undef refuse
}

int pose_lone::JoinBundle(int lone, int spawn)
{
  if (!g_Available || WhyNoLend())
    return 0;
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (g_QuitAt)
    return 0;
  bool lent = false;
  Entry* at = ToJoin(lone, lent);
  if (!at)
    return 0;
  Entry& e = *at;
  int kind = KindOf(e, lone);
  if (kind < 0)
  {
    kind = (int)e.Kinds.size();
    e.Kinds.push_back(KindIn());
    e.Kinds[kind].Lone = lone;
    e.Kinds[kind].From = Now();
  }
  else if (e.Kinds[kind].State == Kind_Failed)
  {
    e.Kinds[kind].State = Kind_Checking;
    e.Kinds[kind].From = Now();
  }
  e.Kinds[kind].Stop = false;
  if (!UserOf(e, spawn))
    e.Users.push_back({ spawn, kind });
  e.UserGone = false;
  char who[160];
  Who(e, spawn, kind, who, sizeof(who));
  util::log::Write("Pose: %s: uses the %s held already (%s; %d spawn%s use%s it now)", who, e.InMemory ? "template from "
    "memory" : "bundle", LabelOf(e.Row), (int)e.Users.size(), e.Users.size() == 1 ? "" : "s", e.Users.size() == 1 ? "s" :
    "");
  return e.Handle;
}

// (see PoseLone.h) Its source: a live spawner with the row's Template (a PamCharacterSpawnTemplateData with a look),
// held by a .../cityalert/cityalert SubWorldData (the heli drop's [read in data]) holding a donor place's spawner too
int pose_lone::AskInMemory(int lone, int spawn, int const* beforeStatus, int const* beforeValue, char* why, size_t whySize)
{
#define refuse(...) (No(why, whySize, __VA_ARGS__), 0)
  if (!g_Available)
    return refuse("%s", g_Why);
  pose_spawn_catalog::LoneKind const* k = Kind(lone);
  if (!k || !k->InMemory || k->DonorCount <= 0 || !k->DonorTemplate)
    return refuse("That kind isn't one the tools make from memory");
  if (char const* no = WhyNoLend())
    return refuse("%s", no);
  if (util::hooks::LoadScreenShown())
    return refuse("Not at a loading screen");
  // (the hooks' reads, outside this file's lock. Copies of the heli drop's prefab share their spawners' places: up to
  // 16 at each donor place and 32 of its template, so more copies than the data's four don't hide the right ones)
  __int64 base = (__int64)g_gameHandle;
  const int MostAtPlace = 16, MostSources = 32;
  __int64 holders[pose_spawn_catalog::MaxLoneDonors * MostAtPlace] = {};
  int holderCount = 0;
  for (int d = 0; d < k->DonorCount && d < pose_spawn_catalog::MaxLoneDonors; ++d)
  {
    float place[3] = { k->Donors[d].X, k->Donors[d].Y, k->Donors[d].Z };
    util::hooks::SpawnerHit donors[MostAtPlace];
    int n = util::hooks::LiveSpawnersMatching(nullptr, place, DonorPlaceSlack, donors, MostAtPlace);
    for (int i = 0; i < n && holderCount < (int)_countof(holders); ++i)
    {
      // (its own template, or lent another now)
      char name[160];
      AssetName(donors[i].Template, name, sizeof(name));
      if (donors[i].Holder && (!_stricmp(name, k->DonorTemplate) || util::hooks::IsInFence(FenceKey, donors[i].Spawner)))
        holders[holderCount++] = donors[i].Holder;
    }
  }
  util::hooks::SpawnerHit hits[MostSources];
  int found = util::hooks::LiveSpawnersMatching(k->Template, nullptr, 0.f, hits, MostSources);
  int inDrop = 0;
  util::hooks::SpawnerHit const* source = nullptr;
  __int64 look = 0, weapon = 0;
  for (int i = 0; i < found && !source; ++i)
  {
    if (util::hooks::IsInFence(FenceKey, hits[i].Spawner))
      continue;   // (a donor lent that template)
    char const* name = hits[i].HolderName;
    size_t length = strlen(name);
    const char tail[] = "cityalert/cityalert";
    if (length < sizeof(tail) - 1 || _stricmp(name + length - (sizeof(tail) - 1), tail))
      continue;
    ++inDrop;
    bool donorThere = false;
    for (int h = 0; h < holderCount && !donorThere; ++h)
      donorThere = holders[h] == hits[i].Holder;
    char tname[160];
    AssetName(hits[i].Template, tname, sizeof(tname));
    __int64 l = Q(hits[i].Template + TemplateLookOffset);
    if (!donorThere || Q(hits[i].Template) != base + TemplateVTableRva || _stricmp(tname, k->Template) || !l ||
        Q(l) != base + CcdVTableRva)
      continue;
    source = &hits[i];
    look = l;
    weapon = Q(hits[i].Template + TemplateWeaponOffset);
  }
  if (!source)
    return refuse(!found ? "No spawner of its template is in the level now: its template is taken from the city alert's "
      "heli drop's own (that drop's sub-level isn't in?)" : !inDrop ? "None of its template's %d spawners in the level now "
      "is the city alert's heli drop's" : "None of its template's %d spawners in the city alert's heli drop shares a "
      "sub-level with a heli-drop Protector spawner the tools may lend to, or its template isn't as the tools know it",
      !inDrop ? found : inDrop);
  ULONGLONG now = Now();
  int handle = 0;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (g_QuitAt)
      return refuse("The game's window was asked to close");
    std::unique_ptr<Entry> made(new Entry);
    Entry& e = *made;
    e.SourceSlot = TakeSlot(g_LoneSpawners, source->Spawner);
    if (!e.SourceSlot)
      return refuse("Its template's source spawner can't be watched (out of memory)");
    e.Handle = ++g_NextHandle;
    e.Lone = e.Row = lone;
    e.Spawn = spawn;
    e.InMemory = true;
    e.State = Bundle_In;
    e.Ready = true;
    e.Kinds.resize(1);
    e.Kinds[0].Lone = lone;
    e.Kinds[0].State = Kind_Ready;
    e.Kinds[0].Template = source->Template;
    e.Kinds[0].Look = look;
    e.Kinds[0].Weapon = weapon;
    e.Users.push_back({ spawn, 0 });
    e.Source = source->Spawner;
    e.SourceData = source->Data;
    e.SourceHolder = source->Holder;
    memcpy(e.SourcePlace, source->Place, sizeof(e.SourcePlace));
    strncpy_s(e.SourceName, source->HolderName, _TRUNCATE);
    e.CreatedAt = e.AskedAt = e.InAt = e.ReadyAt = e.CheckedAt = e.SourceAt = now;
    for (int i = 0; i < story_reads::StoryFlagCount; ++i)
    {
      e.BeforeStatus[i] = beforeStatus ? beforeStatus[i] : story_reads::Read_NotChecked;
      e.BeforeValue[i] = beforeValue ? beforeValue[i] : 0;
    }
    char who[160];
    Who(e, who, sizeof(who));
    util::log::Write("Pose: %s: its template from memory (no bundle): 0x%I64X (%s, look 0x%I64X, weapon 0x%I64X) of the "
      "spawner 0x%I64X in %s (data 0x%I64X, place %.2f %.2f %.2f; %d of its template's %d spawners in the heli drop); lent "
      "only to a heli-drop Protector spawner of that sub-level (0x%I64X), its source watched till the lend ends", who,
      source->Template, LastPart(k->Template), look, weapon, e.Source, e.SourceName, source->Data, e.SourcePlace[0],
      e.SourcePlace[1], e.SourcePlace[2], inDrop, found, e.SourceHolder);
    handle = e.Handle;
    g_Entries.push_back(std::move(made));
  }
  // (read again after its slot was set above: hSpawnerDtor takes a spawner out of the list before SpawnerGoing, so either a
  // destructor from here on finds it there, or it reads gone now and the entry ends, nothing lent)
  util::hooks::SpawnerHit again{};
  bool live = util::hooks::LiveSpawnerHit(source->Spawner, again) && again.Data == source->Data &&
    again.Template == source->Template;
  if (!live)
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    Entry* e = EntryOf(handle);
    if (e)
    {
      e->State = Bundle_Gone;
      e->Released = e->UserGone = e->SourceGone = true;
      e->ReleasedAt = now;
      e->Users.clear();
      SetWhy(e->Why, sizeof(e->Why), "Its template's source spawner went as it was chosen");
      char who[160];
      Who(*e, who, sizeof(who));
      util::log::Write("Pose: %s: its template's source spawner 0x%I64X isn't a live spawner any more (read again after it "
        "was chosen): over, nothing lent", who, source->Spawner);
      Close(*e);
    }
    return refuse("Its template's source spawner (the heli drop's own) went as it was chosen: asked again, it may find "
      "another");
  }
  if (why && whySize)
    why[0] = 0;
  return handle;
#undef refuse
}

bool pose_lone::BundleNow(int handle, BundleInfo& out, int spawn)
{
  out = BundleInfo{};
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* at = EntryOf(handle);
  if (!at)
    return false;
  Entry& e = *at;
  ULONGLONG now = Now();
  User const* user = UserOf(e, spawn);
  Own const* own = OwnOf(e, spawn);
  LendRec const* lend = own ? LendOf(e, own->Lend) : nullptr;
  KindIn const& kind = e.Kinds[user ? user->Kind : lend ? lend->Kind : 0];
  out.State = e.State;
  out.Row = e.Row >= 0 ? e.Row : e.Test ? e.Lone : LoadRow(e.Lone);
  out.Compartment = e.Compartment;
  out.Template = kind.Template;
  out.Look = kind.Look;
  out.Weapon = kind.Weapon;
  out.Loads = e.Loads;
  if (Entry* behind = EntryOf(e.Behind))
    strncpy_s(out.Behind, LabelOf(behind->Row >= 0 ? behind->Row : behind->Lone), _TRUNCATE);
  ULONGLONG from = e.State == Bundle_Checking || e.State == Bundle_In ? e.InAt : e.AskedAt;
  out.Seconds = from && now >= from ? (now - from) / 1000.0 : 0.0;
  out.Stop = e.Stop || kind.Stop || (lend && lend->Stop);
  strncpy_s(out.StopWhy, !e.Stop && kind.Stop ? kind.StopWhy : e.Stop || !lend ? e.StopWhy : lend->StopWhy, _TRUNCATE);
  out.Lent = AnyLendOn(e);
  out.Watched = WatchAlive(e);
  out.Users = (int)e.Users.size();
  out.KeepToUnload = KeptForUnload(e);
  out.KeptTill = out.KeepToUnload ? KeptTill(e) : nullptr;
  out.NotAllWatched = NotAllWatched(e);
  out.LargestMiB = g_LargestMiB;
  out.LargestSec = g_LargestSec;
  strncpy_s(out.Why, e.Why, _TRUNCATE);
  out.InMemory = e.InMemory;
  // (In: only once its kind's find and checks passed; before that it reads Checking, its kind's failure Failed)
  if (e.State == Bundle_In && (!e.Ready || kind.State == Kind_Checking))
    out.State = Bundle_Checking;
  else if (e.State == Bundle_In && kind.State == Kind_Failed)
  {
    out.State = Bundle_Failed;
    strncpy_s(out.Why, kind.Why, _TRUNCATE);
  }
  return true;
}

void pose_lone::ReleaseBundle(int handle, int spawn, char const* why)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  if (!e || !UserOf(*e, spawn))
    return;
  e->Users.erase(std::remove_if(e->Users.begin(), e->Users.end(), [spawn](User const& u) { return u.Spawn == spawn; }),
    e->Users.end());
  if (Own* o = OwnOf(*e, spawn))
  {
    o->Over = true;
    strncpy_s(o->Why, why ? why : "", _TRUNCATE);
    LendRec* l = LendOf(*e, o->Lend);
    if (l && !KeyOf(o->Server))
      l->Unsure = true;
  }
  if (!e->Users.empty() || e->UserGone)
    return;
  e->UserGone = true;
  strncpy_s(e->UserWhy, why ? why : "", _TRUNCATE);
  MaybeRelease(*e, Now());
}

namespace pose_lone
{
  namespace
  {
    // Whether a page can be written as it is; protect: how it's protected
    bool Writable(__int64 at, unsigned& protect)
    {
      MEMORY_BASIC_INFORMATION mbi{};
      bool read = VirtualQuery((void const*)at, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT;
      protect = (unsigned)mbi.Protect;
      return read && (mbi.Protect == PAGE_READWRITE || mbi.Protect == PAGE_EXECUTE_READWRITE);
    }
    // The checks of a spawner a body may be lent to as well: slot 39 as known and giving none, its field's page writable;
    // body (0 not compared): one of the same types as its own, its AI kind a character's
    bool BodyChecks(__int64 spawner, __int64 body, DonorRead& out, char* why, size_t whySize)
    {
      __int64 base = (__int64)g_gameHandle, given = 0;
      if (Q(Q(spawner) + SpawnBodySlot * 8) != base + SpawnBodyRva)
        return No(why, whySize, "its slot 39 (its body's property connection) isn't as the tools know it");
      if (!CallSpawnBody(spawner, &given))
        return No(why, whySize, "its slot 39 (its body's property connection) faulted");
      out.GivenBody = given;
      if (given)
        return No(why, whySize, "its body comes from a property connection (0x%I64X)", given);
      if (!Writable(out.Data + DataBodyOffset, out.BodyPage))
        return No(why, whySize, "its body's page isn't writable (protection %08X)", out.BodyPage);
      __int64 object = Q(out.Blueprint + BlueprintObjectOffset), own = body ? Q(body + BlueprintObjectOffset) : 0;
      if (body && (!Q(body) || Q(body) != Q(out.Blueprint)))
        return No(why, whySize, "the kind's body isn't of the same type as its own");
      if (body && (!Q(own) || Q(own) != Q(object) || D(own + ObjectAiKindOffset) != NpcAiKind))
        return No(why, whySize, "the kind's body's object isn't as its own (its AI kind %u)", D(own + ObjectAiKindOffset));
      out.LendBody = body;
      return true;
    }
    // The checks of a spawner its row's template may be lent to. holder: the sub-level it must be in (0 any); weapon: the
    // template's, compared with its own template's (null not compared); body: BodyChecks' too, for that one (null: no body is
    // lent)
    bool DonorChecks(int row, __int64 spawner, __int64 sourceHolder, __int64 const* weapon, __int64 const* body, DonorRead& out,
      char* why, size_t whySize)
    {
      out = DonorRead{};
      out.Spawner = spawner;
#define no(...) No(why, whySize, __VA_ARGS__)
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      if (!k || k->DonorCount <= 0 || !k->DonorTemplate || !k->DonorBody)
        return no("its kind has no donor");
      __int64 base = (__int64)g_gameHandle;
      if (spawner < 0x10000 || Q(spawner) != base + SpawnerVTableRva)
        return no("not a character spawner as the tools know them");
      BYTE on = 0;
      if (!ReadRaw(&on, spawner + SpawnerOnOffset, 1) || !on)
        return no("it isn't on");
      __int64 data = Q(spawner + SpawnerDataOffset);
      out.Data = data;
      if (data < 0x10000)
        return no("its data can't be read");
      out.Blueprint = Q(data + DataBodyOffset);
      AssetName(out.Blueprint, out.Body, sizeof(out.Body));
      if (_stricmp(out.Body, k->DonorBody))
        return no("its body is %s, not %s", out.Body[0] ? out.Body : "(not read)", k->DonorBody);
      // One of the known places (its BlueprintTransform's, data + 0x50), with that place's template
      if (!ReadRaw(out.Place, data + DataPlaceOffset, sizeof(out.Place)))
        return no("its place can't be read");
      pose_spawn_catalog::LoneDonor const* known = nullptr;
      for (int d = 0; d < k->DonorCount && d < pose_spawn_catalog::MaxLoneDonors && !known; ++d)
        if (fabsf(out.Place[0] - k->Donors[d].X) <= DonorPlaceSlack && fabsf(out.Place[1] - k->Donors[d].Y) <= DonorPlaceSlack &&
            fabsf(out.Place[2] - k->Donors[d].Z) <= DonorPlaceSlack)
          known = &k->Donors[d];
      if (!known)
        return no("its place %.2f %.2f %.2f isn't one of the known donors'", out.Place[0], out.Place[1], out.Place[2]);
      out.Instance = known->Instance;
      out.Template = Q(data + DataTemplateOffset);
      AssetName(out.Template, out.Name, sizeof(out.Name));
      if (_stricmp(out.Name, known->Template))
        return no("its data's Template is %s, not %s (lent already?)", out.Name[0] ? LastPart(out.Name) : "(not read)",
          LastPart(known->Template));
      if (Q(data + DataTemplate2Offset) || Q(data + DataTemplate3Offset))
        return no("its data has a Template2 or Template3");
      // The getters slot 40 reads them by: no property connection on the index (0 or 1), on Template (its default the
      // data's own) or on AutoSpawn
      __int64 owner = Q(spawner + SpawnerOwnerOffset);
      if (owner < 0x10000)
        return no("its owner can't be read");
      alignas(16) __int64 cell[4] = {};
      alignas(16) __int64 cell2[4] = {};
      alignas(16) __int64 cell3[4] = {};
      int index = -1;
      if (!CallGetters(owner, data, cell, cell2, cell3, &index))
        return no("its getters faulted");
      out.Index = index;
      if (cell[0])
        return no("its SpawnTemplateIndex has a property connection");
      if (index != 0 && index != 1)
        return no("its SpawnTemplateIndex is %d (Template2/3)", index);
      if (cell2[0])
        return no("its Template has a property connection (the field's value isn't what it makes)");
      if (cell2[1] != out.Template)
        return no("its Template's cell reads 0x%I64X, not its data's 0x%I64X", cell2[1], out.Template);
      BYTE autoSpawn = 1;
      if (!ReadRaw(&autoSpawn, data + DataAutoSpawnOffset, 1) || autoSpawn)
        return no("its AutoSpawn is on");
      if (cell3[0])
        return no("its AutoSpawn has a property connection");
      // MaxCount: no link, below 0 (no lifetime limit); its at-once limit with room for one; nothing on its way
      __int64 link = Q(spawner + MaxCountCellOffset);
      __int64 valueAt = Q(spawner + MaxCountCellOffset + 8);
      int maxCount = valueAt ? (int)D(valueAt) : 0;
      out.MaxCount = maxCount;
      if (link)
        return no("its MaxCount has a property connection");
      if (!valueAt || maxCount >= 0)
        return no("its MaxCount is %d (a lifetime limit: one of its spawns would be used up)", maxCount);
      if (AtOnceOf(spawner) == 0)
        return no("its MaxCountSimultaneously is 0 (no room)");
      BYTE flags = 0;
      if (!ReadRaw(&flags, spawner + SpawnerFlagsOffset, 1) || (flags & SpawnOnWayBits))
        return no("a spawn of the game's is on its way, or its auto-spawn is cancelled (its state bits %02X)", flags);
      int alive = ReadList(spawner, false, nullptr, 0), atOnce = AtOnceOf(spawner);
      out.Out = alive > 0;
      bool shared = alive > 0 && (atOnce < 0 || alive < atOnce);
      if (shared)
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        shared = OnlyDone(spawner, Now(), nullptr, 0);
      }
      if (alive != 0 && !shared)
        return no(alive < 0 ? "its characters can't be read" : "it has %d character%s now", alive, alive == 1 ? "" : "s");
      // The city alert's own copy of the heli drop: its innermost SubWorldData named .../cityalert/cityalert (the prefab is
      // in Flytrap's and The Shard's mission worlds too [read in data], and the places are blueprint-relative)
      util::hooks::SpawnerHit hit{};
      if (util::hooks::LiveSpawnerHit(spawner, hit))
        out.Holder = hit.Holder;
      {
        const char tail[] = "cityalert/cityalert";
        size_t length = strlen(hit.HolderName);
        if (!out.Holder || length < sizeof(tail) - 1 || _stricmp(hit.HolderName + length - (sizeof(tail) - 1), tail))
          return no("it isn't the city alert's own (its SubWorldData %s)", hit.HolderName[0] ? hit.HolderName : "not read");
      }
      // An in-memory row's: in its template's source's sub-level (its innermost SubWorldData the same)
      if (sourceHolder && out.Holder != sourceHolder)
        return no("it isn't in its template's source's sub-level (its SubWorldData 0x%I64X, the source's 0x%I64X)", out.Holder,
          sourceHolder);
      // The same weapon as its own template's
      if (weapon && k->Weapon && Q(out.Template + TemplateWeaponOffset) != *weapon)
        return no("its template's weapon isn't the lone template's");
      unsigned protect = 0;
      if (!Writable(data + DataTemplateOffset, protect))
        return no("its Template's page isn't writable (protection %08X)", protect);
      if (body && !BodyChecks(spawner, *body, out, why, whySize))
        return false;
#undef no
      why[0] = 0;
      return true;
    }

    // Under g_Mutex: the kind one of its spawns lends now: its bundle in, the kind checked, nothing stopped; nullptr not
    KindIn* LendableKind(Entry* e, int spawn)
    {
      User* user = e ? UserOf(*e, spawn) : nullptr;
      if (!user || e->State != Bundle_In || !e->Ready || e->UserGone || e->Stop || e->Kinds[user->Kind].Stop ||
          e->Kinds[user->Kind].State != Kind_Ready)
        return nullptr;
      return &e->Kinds[user->Kind];
    }
    const char AtLoadScreen[] = "a loading screen is up (its sub-level may go)";
    // Under g_Mutex: a spawn's ask of a lend isn't over (one at a time)
    bool Lending(Entry& e, int spawn)
    {
      Own const* o = OwnOf(e, spawn);
      LendRec const* l = o ? LendOf(e, o->Lend) : nullptr;
      return l && l->On && !o->Over;
    }
  }
}

bool pose_lone::DonorFree(int lone, __int64 spawner, char* why, size_t whySize, bool* busy)
{
  DonorRead read;
  const __int64 noBody = 0;
  bool ok = DonorChecks(lone, spawner, 0, nullptr, LendsBody(lone) ? &noBody : nullptr, read, why, whySize);
  if (busy)
    *busy = read.Out;
  return ok;
}

bool pose_lone::CheckDonor(int handle, int spawn, __int64 spawner, DonorRead& out, char* why, size_t whySize)
{
  out = DonorRead{};
  __int64 weapon = 0, sourceHolder = 0, body = 0;
  int row = NoRow;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    Entry* e = EntryOf(handle);
    KindIn const* kind = LendableKind(e, spawn);
    if (!kind)
      return No(why, whySize, "its bundle isn't in and checked");
    weapon = kind->Weapon;
    row = kind->Lone;
    body = kind->Body;
    sourceHolder = e->InMemory ? e->SourceHolder : 0;
  }
  // (never on the donor's own body instead)
  bool lends = LendsBody(row);
  if (lends && !body)
    return No(why, whySize, "its own body wasn't found in its bundle");
  return DonorChecks(row, spawner, sourceHolder, &weapon, lends ? &body : nullptr, out, why, whySize);
}

namespace pose_lone
{
  namespace
  {
    // The server's thread: the spawners put back since let out of the fence (one lent again since stays in it)
    void Unfence()
    {
      std::vector<__int64> due;
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        due.swap(g_Unfence);
        for (std::unique_ptr<Entry> const& e : g_Entries)
          for (LendRec const& l : e->Lends)
            if (l.On)
              due.erase(std::remove(due.begin(), due.end(), l.Spawner), due.end());
      }
      for (__int64 spawner : due)
        util::hooks::UnfenceOneSpawner(FenceKey, spawner);
    }
  }
}

bool pose_lone::Lend(int handle, int spawn, DonorRead const& donor, char* why, size_t whySize)
{
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    Entry* e = EntryOf(handle);
    if (!LendableKind(e, spawn))
      return No(why, whySize, "its bundle isn't in and checked");
    if (Lending(*e, spawn))
      return No(why, whySize, "its template is lent for it already");
    if (util::hooks::LoadScreenShown())
      return No(why, whySize, AtLoadScreen);
  }
  // (fenced alone: the only live spawner of its data object; the fence's lock, not this file's. Its life's readers of the
  // field: the server's slot 40 at the spawn, its T + 0x54 reader; the client's spawner reads its own data's Template for
  // the client copy [inferred: one process, the same data object; whether the client spawners share it isn't read]: in
  // game, the client copy without the helmet is the check)
  int sharing = util::hooks::FenceOneSpawner(FenceKey, donor.Spawner);
  if (sharing != 1)
  {
    util::hooks::UnfenceOneSpawner(FenceKey, donor.Spawner);
    return sharing < 0 ? No(why, whySize, "it isn't a live spawner now (or no fence is left for it)") :
      No(why, whySize, "its data object is used by %d live spawners", sharing);
  }
  std::vector<__int64> before;
  AddList(donor.Spawner, false, before);
  int others = (int)before.size();
  AddList(donor.Spawner, true, before);
  bool lent = false;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    Entry* at = EntryOf(handle);
    KindIn const* kind = LendableKind(at, spawn);
    if (!kind)
      No(why, whySize, "its bundle went while it was being lent");
    else
    {
      Entry& e = *at;
      // (the lends over that nothing needs any more)
      e.Lends.erase(std::remove_if(e.Lends.begin(), e.Lends.end(), [&e](LendRec& l) {
        bool done = !l.On && !l.Keep && !StillLent(e, l) && std::none_of(e.Owns.begin(), e.Owns.end(), [&l](Own const& o) {
          return o.Lend == l.Id; });
        if (done)
          GiveSlot(g_LoneSpawners, l.Donor);
        return done; }), e.Lends.end());
      LendRec made;
      made.Id = ++g_NextLend;
      made.Kind = (int)(kind - e.Kinds.data());
      made.Spawn = spawn;
      made.Spawner = donor.Spawner;
      made.Data = donor.Data;
      made.Was = donor.Template;
      made.LentT = kind->Template;
      made.WasBody = donor.Blueprint;
      made.LentBody = donor.LendBody;
      made.Seat = donor.Instance;
      made.Others = others;
      made.SharingAt = Now();   // (its sharing read just now: the next re-check CheckEveryMs on)
      made.Donor = TakeSlot(g_LoneSpawners, donor.Spawner);
      e.Lends.push_back(made);
      LendRec& l = e.Lends.back();
      for (__int64 c : before)
        Watch(e, l, c, true);
      bool ok = false, room = l.Donor && !l.Unwatched && AddOwn(e, spawn, l.Id);
      __int64 got = 0;
      // (its body the one CheckDonor checked, and lent as [Pose] OwnBodies says now)
      bool same = LendsBody(kind->Lone) ? l.LentBody && l.LentBody == kind->Body : !l.LentBody;
      int wrote = room && same ? LendFields(l, got, ok) : Lent_NoTemplate;
      lent = room && same && wrote == Lent_Both;
      if (lent)
      {
        l.On = true;
        char who[160];
        Who(e, spawn, l.Kind, who, sizeof(who));
        char stay[48] = "";
        if (others)
          sprintf_s(stay, "; %d made there before stay%s", others, others == 1 ? "s" : "");
        // (the sharing counts only the spawners the tools noted: those made since the spawner hook went in)
        util::log::Write("Pose: %s: its template lent to the spawner 0x%I64X (data 0x%I64X: %s, body %s, MaxCount %d, "
          "AutoSpawn 0, index %d, no property connection, no Template2/3, data used by 1 of the spawners the tools noted, "
          "place %.2f %.2f %.2f the heli drop's #%d; fenced): 0x%I64X swapped for 0x%I64X%s", who, donor.Spawner, donor.Data,
          LastPart(donor.Name), donor.Body, donor.MaxCount, donor.Index, donor.Place[0], donor.Place[1], donor.Place[2],
          donor.Instance, l.LentT, l.Was, stay);
        if (l.LentBody)
        {
          char body[128], kindT[128];
          AssetName(Q(l.Data + DataBodyOffset), body, sizeof(body));
          AssetName(Q(l.Data + DataTemplateOffset), kindT, sizeof(kindT));
          util::log::Write("Pose: %s: its own body lent too: data + 0x18 was 0x%I64X (%s), now 0x%I64X (%s); data + 0x198 was "
            "0x%I64X (%s), now 0x%I64X (%s); slot 39 gave 0x%I64X", who, l.WasBody, LastPart(donor.Body),
            Q(l.Data + DataBodyOffset), body[0] ? LastPart(body) : "?", l.Was, LastPart(donor.Name),
            Q(l.Data + DataTemplateOffset), kindT[0] ? LastPart(kindT) : "?", donor.GivenBody);
        }
        if (Kind(kind->Lone)->KeepForWeapon)
        {
          char weapon[128];
          AssetName(kind->Weapon, weapon, sizeof(weapon));
          Keep(l);
          util::log::Write("Pose: %s: its weapon %s is only in this bundle and can be left in the world: the bundle is kept till "
            "the level is reloaded or left (a loading screen with the donor 0x%I64X destroyed, or no level)", who, weapon[0] ?
            LastPart(weapon) : "(its name not read)", donor.Spawner);
        }
        else if (l.LentBody && g_OwnBodyKeep.load())
        {
          Keep(l);
          util::log::Write("Pose: %s: made on its own body, which is in this bundle with its skeleton, animations and sounds: the "
            "bundle is kept till the level is reloaded or left (a loading screen with the donor 0x%I64X destroyed, or no level)",
            who, donor.Spawner);
        }
        why[0] = 0;
      }
      else
      {
        if (!room)
          No(why, whySize, "its characters couldn't be watched (out of memory)");
        else if (!same)
          No(why, whySize, "its own body changed under the lend");
        else if (wrote == Lent_NoBody && ok)
          No(why, whySize, "its data's body changed under the lend (it read 0x%I64X, not 0x%I64X)", got, donor.Blueprint);
        else if (wrote == Lent_NoBody)
          No(why, whySize, "its data's body couldn't be written (a fault)");
        else if (ok)
          No(why, whySize, "its Template changed under the lend (it read 0x%I64X, not 0x%I64X)", got, donor.Template);
        else
          No(why, whySize, "its Template couldn't be written (a fault)");
        int id = l.Id;
        e.Owns.erase(std::remove_if(e.Owns.begin(), e.Owns.end(), [id](Own& o) {
          if (o.Lend == id)
            GiveOwn(o);
          return o.Lend == id; }), e.Owns.end());
        e.Watch.erase(std::remove_if(e.Watch.begin(), e.Watch.end(), [id](Watched& w) {
          if (w.Lend == id)
            GiveSlot(g_Characters, w.At);
          return !w.At; }), e.Watch.end());
        // (its template not swapped back: the record stays, for its retries and the release's gate)
        if (wrote != Lent_NoBody || !StillLent(e, l))
        {
          GiveSlot(g_LoneSpawners, l.Donor);
          e.Lends.pop_back();
        }
      }
    }
  }
  if (!lent)
    util::hooks::UnfenceOneSpawner(FenceKey, donor.Spawner);
  return lent;
}

__int64 pose_lone::LentTo(int handle, int spawn, int index)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  KindIn const* kind = LendableKind(e, spawn);
  if (kind)
    for (LendRec const& l : e->Lends)
      if (l.On && l.Kind == (int)(kind - e->Kinds.data()) && index-- == 0)
        return l.Spawner;
  return 0;
}

bool pose_lone::JoinLend(int handle, int spawn, __int64 spawner, char* why, size_t whySize)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  KindIn const* kind = LendableKind(e, spawn);
  if (kind && Lending(*e, spawn))
    return No(why, whySize, "its template is lent for it already");
  if (util::hooks::LoadScreenShown())
    return No(why, whySize, AtLoadScreen);
  if (kind)
    for (LendRec const& l : e->Lends)
      if (l.On && l.Spawner == spawner && l.Kind == (int)(kind - e->Kinds.data()))
      {
        if (!LendTakes(l, why, whySize))
          return false;
        if (!AddOwn(*e, spawn, l.Id))
          return No(why, whySize, "its character couldn't be watched (out of memory)");
        char who[160];
        Who(*e, spawn, l.Kind, who, sizeof(who));
        util::log::Write("Pose: %s: one more of the lent spawner 0x%I64X", who, spawner);
        why[0] = 0;
        return true;
      }
  return No(why, whySize, "its template isn't lent to it now");
}

std::vector<__int64> pose_lone::HandOvers(int lone, char* why, size_t whySize)
{
  struct Ready
  {
    int Order, Lend;
    __int64 Spawner;
  };
  std::vector<Ready> ready;
  std::vector<__int64> out;
  why[0] = 0;
  pose_spawn_catalog::LoneKind const* k = Kind(lone);
  if (!HandsOver() || !k || k->DonorCount <= 0)
    return out;
  std::lock_guard<std::mutex> lock(g_Mutex);
  ULONGLONG now = Now();
  for (std::unique_ptr<Entry> const& e : g_Entries)
    for (LendRec const& l : e->Lends)
    {
      pose_spawn_catalog::LoneKind const& lent = *Kind(e->Kinds[l.Kind].Lone);
      if (!l.On || strcmp(lent.DonorWord, k->DonorWord) || !_stricmp(lent.Template, k->Template) ||
          !HandOverReady(*e, l, now, why, whySize))
        continue;
      // (first one whose characters are leaving. Then by the seat: at a city heli drop, which fills #8 and #13 of these, the
      // VTOL takes each seat's newest one with the Protectors' body: an own-body kind to #4 / #10, another to #8 / #13)
      bool leaving = std::all_of(e->Owns.begin(), e->Owns.end(), [&l](Own const& o) { return o.Lend != l.Id || o.Over ||
        GoneAt(o.Server); });
      bool filled = l.Seat == 8 || l.Seat == 13;
      ready.push_back({ (leaving ? 0 : 2) + (LendsBody(lone) == filled), l.Id, l.Spawner });
    }
  std::sort(ready.begin(), ready.end(), [](Ready const& a, Ready const& b) { return a.Order != b.Order ? a.Order < b.Order :
    a.Lend < b.Lend; });
  for (Ready const& r : ready)
    out.push_back(r.Spawner);
  // (the drop put every lend back)
  if (out.empty() && !why[0])
    DropOver(now, why, whySize);
  return out;
}

bool pose_lone::HandOver(int handle, int spawn, __int64 spawner, char* why, size_t whySize)
{
  util::hooks::SpawnerHit hit{};
  util::hooks::LiveSpawnerHit(spawner, hit);
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* to = EntryOf(handle);
  KindIn const* kind = LendableKind(to, spawn);
  if (!kind)
    return No(why, whySize, "its bundle isn't in and checked");
  if (Lending(*to, spawn))
    return No(why, whySize, "its template is lent for it already");
  if (util::hooks::LoadScreenShown())
    return No(why, whySize, AtLoadScreen);
  if (LendsBody(kind->Lone) && !kind->Body)
    return No(why, whySize, "its own body wasn't found in its bundle");
  if (to->InMemory && hit.Holder != to->SourceHolder)
    return No(why, whySize, "it isn't in its template's source's sub-level");
  for (std::unique_ptr<Entry>& e : g_Entries)
    for (LendRec& l : e->Lends)
    {
      if (!l.On || l.Spawner != spawner)
        continue;
      if (Kind(kind->Lone)->Weapon && Q(l.Was + TemplateWeaponOffset) != kind->Weapon)
        return No(why, whySize, "its template's weapon isn't the lone template's");
      ScanDonor(*e, l);
      TellWatched(*e);
      if (!HandOverReady(*e, l, Now(), why, whySize))
        return false;
      char who[160], how[260];
      Who(*to, spawn, (int)(kind - to->Kinds.data()), who, sizeof(who));
      _snprintf_s(how, sizeof(how), _TRUNCATE, "handed over to %s, what it made stays", who);
      PutBack(*e, l, how, true);
      return !StillLent(*e, l) || No(why, whySize, "its data still reads what was lent");
    }
  return No(why, whySize, "it isn't lent now");
}

int pose_lone::LivingAt(__int64 spawner)
{
  return ReadList(spawner, false, nullptr, 0);
}

void pose_lone::LendAsked(int handle, int spawn, int standIn)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  if (Own* o = e ? OwnOf(*e, spawn) : nullptr)
    o->StandIn = standIn;
}

void pose_lone::SpawnMade(int handle, int spawn, __int64 server)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  Own* o = e ? OwnOf(*e, spawn) : nullptr;
  if (!o || !server)
    return;
  o->Server->Key.store(server);
  LendRec* l = LendOf(*e, o->Lend);
  if (l)
    ++l->Made;
  if (l && l->On)
    Watch(*e, *l, server);
  TellWatched(*e);
  if (l && l->LentBody)
  {
    // (its real blueprint, as the network writer reads it)
    char who[160], name[128];
    Who(*e, spawn, l->Kind, who, sizeof(who));
    __int64 made = Q(Q(Q(server + CharacterBusOffset) + BusMadeOffset) + MadeBlueprintOffset);
    AssetName(made, name, sizeof(name));
    util::log::Write("Pose: %s: its server character 0x%I64X is made on 0x%I64X (%s): %s", who, server, made, name[0] ?
      LastPart(name) : "its name not read", !made ? "its body not read" : made == l->LentBody ? "its own body" : "NOT the lent "
      "body");
  }
}

void pose_lone::SpawnClient(int handle, int spawn, __int64 client)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  Own* o = e ? OwnOf(*e, spawn) : nullptr;
  LendRec const* l = o ? LendOf(*e, o->Lend) : nullptr;
  // (one not found may be found later, by the Take button: only one linked to the spawner's data)
  if (!o || (o->ClientLooked && (!HandsOver() || !client || !l || KeyOf(o->Client) || GoneAt(o->Server) ||
      Q(Q(client + ClientSpawnerOffset) + SpawnerDataOffset) != l->Data)))
    return;
  o->Client->Key.store(client);
  o->ClientLooked = true;
  o->ClientAt = Now();
  if (client && l && l->LentBody)
    o->SkeletonFrom = o->ClientAt;
}

void pose_lone::EndLend(int handle, int spawn, char const* reason)
{
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    Entry* at = EntryOf(handle);
    Own* own = at ? OwnOf(*at, spawn) : nullptr;
    LendRec* l = own ? LendOf(*at, own->Lend) : nullptr;
    if (!l || !l->On)
      return;
    Entry& e = *at;
    // (a character made from it meanwhile, a late one of the stand-in's own or the game's: watched, it keeps the bundle
    // in; told as the game's only once the tools' own are known)
    if (!l->SpawnerGone)
      ScanDonor(e, *l);
    TellWatched(e);
    bool made = KeyOf(own->Server) != 0;
    int alive = WatchAlive(e, nullptr, l->Id, true), others = 0;
    for (Own const& o : e.Owns)
      others += o.Lend == l->Id && o.Spawn != spawn;
    if (!made)
    {
      l->Unsure = l->Unsure || alive > 0 || others > 0;
      GiveOwn(*own);
      e.Owns.erase(e.Owns.begin() + (own - e.Owns.data()));
    }
    else
      own->Over = true;
    if (others)
    {
      char who[160];
      Who(e, spawn, l->Kind, who, sizeof(who));
      util::log::Write("Pose: %s: its ask of the lent spawner 0x%I64X ended (%s): the template stays lent for %d other%s", who,
        l->Spawner, reason ? reason : "no character came of it", others, others == 1 ? "" : "s");
    }
    else
    {
      char how[300], count[16] = "one", kept[48] = "";
      if (alive > 1)
        sprintf_s(count, "%d", alive);
      if (!e.InMemory)
        sprintf_s(kept, ": its bundle kept till %s gone", alive == 1 ? "it's" : "they're");
      if (alive > 0 && !made)
        _snprintf_s(how, sizeof(how), _TRUNCATE, "its lend ended (%s; %s made from the lent spawner (its stand-in's own or the "
          "game's) still in the level%s)", reason ? reason : "no character came of it", count, kept);
      else
        _snprintf_s(how, sizeof(how), _TRUNCATE, "its lend ended (%s)", reason ? reason : "no character came of it");
      PutBackOrWait(e, *l, how, Now());
    }
    MaybeRelease(e, Now());
  }
  Unfence();
}

void pose_lone::LendOver(int handle, int spawn, char const* why)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry* e = EntryOf(handle);
  Own* o = e ? OwnOf(*e, spawn) : nullptr;
  LendRec const* l = o ? LendOf(*e, o->Lend) : nullptr;
  if (!l || !l->On || o->Over)
    return;
  o->Over = true;
  strncpy_s(o->Why, why ? why : "", _TRUNCATE);
}

bool pose_lone::WatchOrphan(__int64 spawner, __int64 character)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  bool lent = false;
  for (std::unique_ptr<Entry>& e : g_Entries)
    for (LendRec& l : e->Lends)
      if (l.On && l.Spawner == spawner)
      {
        Watch(*e, l, character);
        lent = true;
      }
  return lent;
}

namespace pose_lone
{
  namespace
  {
    // Under g_Mutex: a lend put back once each of its own characters is done: made and destroyed, or its spawn ended before it
    // was known and nothing not told is left of the lent spawner's (one of those may be its late one)
    void EndLendWhenDone(Entry& e, LendRec& l, ULONGLONG now)
    {
      char who[160], how[300];
      int untold = WatchAlive(e, nullptr, l.Id, true);
      bool done = true, anyMade = false, over = false;
      Own const* last = nullptr;
      char const* end = "let go";
      for (Own& o : e.Owns)
      {
        if (o.Lend != l.Id)
          continue;
        if (!KeyOf(o.Server))
        {
          over = over || o.Over;
          done = done && o.Over && !untold;
          end = o.Why[0] ? o.Why : end;
          continue;
        }
        anyMade = true;
        bool bounded = false, gone = OwnGone(o, now, false, &bounded);
        done = done && gone;
        if (gone && bounded && !o.ClientBoundTold)
        {
          // (a named client copy not seen destroyed within ClientBoundMs of the server copy: put back all the same, said)
          o.ClientBoundTold = true;
          Who(e, o.Spawn, l.Kind, who, sizeof(who));
          util::log::Warning("Pose: %s: its client copy 0x%I64X (the Pose window's match) wasn't seen destroyed within %.0f s of "
            "its server copy: its Template is put back all the same (another client copy matched?)", who, KeyOf(o.Client),
            ClientBoundMs / 1000.0);
        }
        if (gone && (!last || GoneAt(o.Server) > GoneAt(last->Server)))
          last = &o;
      }
      if (!done)
      {
        if (over && untold && !l.Told)
        {
          l.Told = true;
          Who(e, l.Spawn, l.Kind, who, sizeof(who));
          char count[16] = "one";
          if (untold > 1)
            sprintf_s(count, "%d", untold);
          util::log::Write("Pose: %s: its spawn ended before its character was known: the Template is put back once the %s made "
            "from the lent spawner (its stand-in's own or the game's) %s gone", who, count, untold == 1 ? "is" : "are");
        }
        return;
      }
      if (last)
        _snprintf_s(how, sizeof(how), _TRUNCATE, "%.1f s after its character went (server %s, client %s)", Since(now,
          GoneAt(last->Server)) / 1000.0, "destroyed", !KeyOf(last->Client) ? "not known" : GoneAt(last->Client) ? "destroyed" :
          "not seen destroyed");
      else if (l.Seen && !anyMade)
      {
        char count[16] = "one";
        if (l.Seen > 1)
          sprintf_s(count, "%d", l.Seen);
        _snprintf_s(how, sizeof(how), _TRUNCATE, "its lend ended (its spawn ended before its character was known; the %s made "
          "from the lent spawner (its stand-in's own or the game's) gone: %s)", count, end);
      }
      else
        _snprintf_s(how, sizeof(how), _TRUNCATE, "its lend ended (its spawn ended with no character made: %s)", end);
      PutBackOrWait(e, l, how, now);
    }
    // Under g_Mutex: a lend that's over but left its value in its donor's data: put back every second till it's gone, but not
    // while that data is lent again
    void RetryPutBack(Entry& e, LendRec& l, ULONGLONG now)
    {
      if ((l.RetryAt && Since(now, l.RetryAt) < CheckEveryMs) || !StillLent(e, l))
        return;
      for (std::unique_ptr<Entry> const& other : g_Entries)
        for (LendRec const& o : other->Lends)
          if (o.On && o.Data == l.Data)
            return;
      bool first = !l.RetryAt;
      l.RetryAt = now ? now : 1;
      FieldsBack back = PutFieldsBack(l);
      auto words = [](FieldBack const& b) {
        return b.Done ? "put back now" : b.Tried && !b.Ok ? "not written (a fault)" : "not the lent one"; };
      if (!first && !back.Body.Done && !back.Template.Done)
        return;
      char who[160];
      Who(e, l.Spawn, l.Kind, who, sizeof(who));
      util::log::Warning("Pose: %s: its lend is over, but the donor's data 0x%I64X still read what was lent: the Template %s, the "
        "body %s%s", who, l.Data, words(back.Template), l.LentBody ? words(back.Body) : "not lent", StillLent(e, l) ?
        ": tried again every second" : "");
    }
    // Under g_Mutex: the skeleton of a client copy made on a lent body, in CT.log once
    void LogSkeleton(Entry& e, Own& o, ULONGLONG now)
    {
      if (!o.SkeletonFrom)
        return;
      bool late = Since(now, o.SkeletonFrom) >= SkeletonWaitMs;
      __int64 manager = GoneAt(o.Client) ? 0 : Q(Q(Q(KeyOf(o.Client) + ClientBodyOffset) + BodyPoseOffset) + PoseManagerOffset);
      char name[128], who[160];
      AssetName(Q(manager), name, sizeof(name));
      unsigned bones = name[0] ? D(manager + ManagerBonesOffset) : 0;
      if (!bones && !late && !GoneAt(o.Client))
        return;
      o.SkeletonFrom = 0;
      LendRec const* l = LendOf(e, o.Lend);
      Who(e, o.Spawn, l ? l->Kind : -1, who, sizeof(who));
      if (bones)
        util::log::Write("Pose: %s: its client copy 0x%I64X has the skeleton %s, %u bones", who, KeyOf(o.Client), LastPart(name),
          bones);
      else
        util::log::Write("Pose: %s: its client copy 0x%I64X's skeleton wasn't read (%s)", who, KeyOf(o.Client), late ?
          "not there in time" : "it went first");
    }

    // The missions of an entry's rows, read every second while it's asked for or in (the hooks' reads, outside the lock): its
    // bundle's (Kind -1), then each kind's that joined it, by itself
    struct LoneMissions
    {
      int Handle, Kind;
      std::vector<int> Rows;
      int Clear;
      char Why[300];
    };
    void ReadMissions(LoneMissions& m)
    {
      for (size_t r = 0; r < m.Rows.size() && m.Clear != 0; ++r)
        if (pose_spawn_catalog::LoneKind const* k = Kind(m.Rows[r]))
        {
          char why[300] = "";
          int c = story_reads::StoryPlaceClear(k->Missions, k->MissionCount, why, sizeof(why));
          if (c == 0 || (c < 0 && m.Clear > 0))
          {
            m.Clear = c;
            MissionWords(why, m.Why, sizeof(m.Why));
          }
        }
    }
    // (the server's thread, outside the lock) A LendBody row's Diagnostics test, once its bundle is checked: what a lend of
    // its body would meet on a free donor, read off it (nothing is lent)
    struct BodyTest
    {
      int Row;
      __int64 Body;
    };
    void TestDonor(BodyTest const& t)
    {
      pose_spawn_catalog::LoneKind const& k = *Kind(t.Row);
      char why[200] = "none is in the level now";
      DonorRead read;
      bool free = false;
      for (int d = 0; d < k.DonorCount && d < pose_spawn_catalog::MaxLoneDonors && !free; ++d)
      {
        float place[3] = { k.Donors[d].X, k.Donors[d].Y, k.Donors[d].Z };
        util::hooks::SpawnerHit hits[8];
        int found = util::hooks::LiveSpawnersMatching(k.Donors[d].Template, place, DonorPlaceSlack, hits, 8);
        for (int i = 0; i < found && i < 8 && !free; ++i)
          free = DonorChecks(t.Row, hits[i].Spawner, 0, nullptr, nullptr, read, why, sizeof(why));
      }
      if (!free)
      {
        util::log::Write("Pose: bundle test (%s): no free heli-drop %s spawner to read now (%s)", ShortTemplate(t.Row), k.DonorWord,
          why);
        return;
      }
      bool good = BodyChecks(read.Spawner, t.Body, read, why, sizeof(why));
      __int64 object = Q(read.Blueprint + BlueprintObjectOffset);
      util::log::Write("Pose: bundle test (%s): the free donor 0x%I64X (the heli drop's #%d, data 0x%I64X): slot 39 gave 0x%I64X; "
        "its data + 0x18 names 0x%I64X (%s; its object 0x%I64X, AI kind %u), the page's protection %08X: %s%s", ShortTemplate(t.Row),
        read.Spawner, read.Instance, read.Data, read.GivenBody, read.Blueprint, LastPart(read.Body), object,
        D(object + ObjectAiKindOffset), read.BodyPage, good ? "a body can be lent to it" : "NO body can be lent to it: ", good ? "" :
        why);
    }
    const char NotWhileMission[] = "Not while a mission runs, starts or stops, or while its world is in: %s";
  }
}

void pose_lone::ServerUpdate()
{
  if (!g_Available)
    return;
  ULONGLONG now = Now();
  // What's read outside the lock, every CheckEveryMs: each lent spawner's data shared now (each read takes the spawners'
  // mutex and reads every noted spawner's data), each in-memory row's source still that very live spawner with the same
  // data and Template (a backstop to its destructor's SpawnerGoing), each entry's rows' missions
  struct Sharing
  {
    int Handle, Lend;
    __int64 Spawner;
    int Count;
  };
  struct Source
  {
    int Handle;
    __int64 Spawner, Data, Template;
    bool Live;
  };
  std::vector<Sharing> sharing;
  std::vector<Source> sources;
  std::vector<LoneMissions> missions;
  std::vector<BodyTest> tests;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    for (std::unique_ptr<Entry>& at : g_Entries)
    {
      Entry& e = *at;
      if (Finished(e))
        continue;
      if (e.Test && e.Ready && !e.DonorTold && Kind(e.Row) && Kind(e.Row)->LendBody)
      {
        e.DonorTold = true;
        tests.push_back({ e.Row, e.Kinds[0].Body });
      }
      for (LendRec& l : e.Lends)
        if (l.On && !l.SpawnerGone && now - l.SharingAt >= CheckEveryMs)
        {
          l.SharingAt = now;
          sharing.push_back({ e.Handle, l.Id, l.Spawner, 1 });
        }
      if (e.InMemory && !e.SourceGone && now - e.SourceAt >= CheckEveryMs)
      {
        e.SourceAt = now;
        sources.push_back({ e.Handle, e.Source, e.SourceData, e.Kinds[0].Template, true });
      }
      if (!e.Stop && !Over(e.State) && e.State != Bundle_Going && now - e.MissionsAt >= CheckEveryMs)
      {
        e.MissionsAt = now;
        LoneMissions m = { e.Handle, -1, { e.Kinds[0].Lone }, 1, "" };
        if (e.Row < 0)
          m.Rows.push_back(e.Alt);
        missions.push_back(m);
        for (int i = 1; i < (int)e.Kinds.size(); ++i)
          if (KindUsed(e, i) && !e.Kinds[i].Stop)
            missions.push_back({ e.Handle, i, { e.Kinds[i].Lone, AltRow(e.Kinds[i].Lone) }, 1, "" });
      }
    }
  }
  for (Sharing& s : sharing)
    s.Count = util::hooks::SpawnersSharingData(s.Spawner);
  for (Source& s : sources)
  {
    util::hooks::SpawnerHit hit{};
    s.Live = util::hooks::LiveSpawnerHit(s.Spawner, hit) && hit.Data == s.Data && hit.Template == s.Template;
  }
  for (LoneMissions& m : missions)
    ReadMissions(m);
  for (BodyTest const& t : tests)
    TestDonor(t);
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    // (the window's close cancelled: the game's server still updates QuitCancelMs after WM_CLOSE and no WM_DESTROY came;
    // its spawns were taken out at the close and stay so, but bundles may be asked for again. WM_CLOSE may have come on
    // the window's thread after now was read: Since; pose_spawn's cancel first)
    if (g_QuitAt && !g_QuitLogged && Since(now, g_QuitAt) >= QuitCancelMs && !pose_spawn::Quitting())
    {
      util::log::Write("Pose: lone bundles: the game still runs %.0f s after its window was asked to close, and the window "
        "wasn't closed: the close taken as cancelled (a bundle may be asked for again)", Since(now, g_QuitAt) / 1000.0);
      g_QuitAt = 0;
    }
    for (std::unique_ptr<Entry>& at : g_Entries)
    {
      Entry& e = *at;
      for (LendRec& l : e.Lends)
        RetryPutBack(e, l, now);
      if (Finished(e))
        continue;
      char who[160];
      Who(e, who, sizeof(who));
      for (Own& o : e.Owns)
      {
        LogSkeleton(e, o, now);
        Link(e, o, now);
      }
      for (LendRec& l : e.Lends)
        if (l.On)
          TellOthers(e, l, now);
      // An in-memory row's Stop (no key): its source read as not live with its destructor not seen (the lends put back
      // now), or a loading screen (its sub-level may go): its spawns taken out
      if (e.InMemory)
      {
        for (Source const& s : sources)
          if (s.Handle == e.Handle && !s.Live && !e.SourceGone)
          {
            e.SourceGone = true;
            util::log::Warning("Pose: %s: its template's source spawner 0x%I64X isn't a live spawner any more and its "
              "destructor wasn't seen: its lend ends now", who, s.Spawner);
            PutBackAll(e, "its template's source spawner isn't live any more", now, false);
            if (!e.Stop)
            {
              e.Stop = true;
              strcpy_s(e.StopWhy, "Its template's source (the heli drop's own spawner of it) went: taken out");
            }
          }
        if (!e.Stop && util::hooks::LoadScreenShown())
        {
          e.Stop = true;
          strcpy_s(e.StopWhy, "A loading screen came: taken out (its template is lent from memory to a spawner of the heli "
            "drop's sub-level, which may go)");
          util::log::Write("Pose: %s: %s", who, e.StopWhy);
          PutBackAll(e, "a loading screen came", now, false);
        }
      }
      for (LendRec& l : e.Lends)
      {
        if (!l.On || l.SpawnerGone)
          continue;
        char whoLent[160];
        Who(e, l.Spawn, l.Kind, whoLent, sizeof(whoLent));
        int count = 1;
        for (Sharing const& s : sharing)
          if (s.Lend == l.Id)
            count = s.Count;
        if (count > 1 && !l.Stop)
        {
          // (read every CheckEveryMs: the other spawner may have made characters from the lent template since the read
          // before, and only the lent spawner's own lists are watched: its bundle kept till the level unloads)
          char how[200];
          _snprintf_s(how, sizeof(how), _TRUNCATE, "another live spawner shares its data object now (%d)", count);
          util::log::Warning("Pose: %s: %s: its lend ends at once; its bundle is kept till the level is reloaded or "
            "left: characters that spawner may have made from the lent template since the read a second before aren't "
            "watched", whoLent, how);
          l.Unwatched = true;
          Keep(l, true);
          ScanDonor(e, l);
          TellWatched(e);
          PutBackOrWait(e, l, how, now);
          l.Stop = true;
          SetWhy(l.StopWhy, sizeof(l.StopWhy), "Another live spawner shares the lent spawner's data object now (%d): taken out",
            count);
        }
        else if (count < 1)
        {
          // (not a live spawner, its destructor not seen: hSpawnerDtor between taking it out of the tools' list and its
          // call of SpawnerGoing, on another thread, most likely. Its data outlives it: its field put back by PutBack's
          // guarded compare-exchange, which writes only over the lent value, before the bundle can go)
          util::log::Warning("Pose: %s: the lent spawner 0x%I64X isn't a live spawner any more and its destructor wasn't seen: "
            "its data's Template is put back if it still reads the lent value (the next line says how)", whoLent, l.Spawner);
          l.SpawnerGone = true;
          l.NotLive = true;
          PutBack(e, l, "its spawner isn't live any more");
        }
        else
        {
          __int64 field = 0;
          if (ReadRaw(&field, l.Data + DataTemplateOffset, sizeof(field)) && field != l.LentT && !l.Foreign)
          {
            l.Foreign = true;
            util::log::Warning("Pose: %s: the lent Template reads 0x%I64X, not 0x%I64X: left as it is", whoLent, field, l.LentT);
          }
          if (l.LentBody && ReadRaw(&field, l.Data + DataBodyOffset, sizeof(field)) && field != l.LentBody && !l.ForeignBody)
          {
            l.ForeignBody = true;
            util::log::Warning("Pose: %s: the lent body reads 0x%I64X, not 0x%I64X: left as it is", whoLent, field, l.LentBody);
          }
          ScanDonor(e, l);
        }
      }
      // The tools' own told once known, the others once all the tools' own of their lend are
      TellWatched(e);
      for (LendRec& l : e.Lends)
        if (l.On && l.Due[0])
          PutBackOrWait(e, l, l.Due, now);
        else if (l.On)
          EndLendWhenDone(e, l, now);
      // (put back before by another way: its release isn't held for that client copy either)
      for (Own& o : e.Owns)
      {
        bool bounded = false;
        if (!o.ClientBoundTold && OwnGone(o, now, true, &bounded) && bounded)
        {
          o.ClientBoundTold = true;
          util::log::Warning("Pose: %s: its client copy 0x%I64X (the Pose window's match) wasn't seen destroyed within %.0f s of "
            "its server copy: its bundle's release isn't held for it (another client copy matched?)", who, KeyOf(o.Client),
            ClientBoundMs / 1000.0);
        }
      }
      // (only kept: what stopped its last spawns is over with them)
      if (Resting(e))
        e.Stop = false;
      // The missions: a mission runs, starts or stops, or its bundle's world is in: its spawns taken out (nothing of the
      // game's held through a mission); a test let go. The world in of a kind that joined it: only that kind's spawns (a
      // mission that runs was its bundle's answer already)
      for (LoneMissions const& m : missions)
        if (m.Handle == e.Handle && m.Kind >= 0)
        {
          if (m.Clear != 0 || e.Stop || e.Kinds[m.Kind].Stop || !KindUsed(e, m.Kind))
            continue;
          KindIn& kind = e.Kinds[m.Kind];
          kind.Stop = true;
          SetWhy(kind.StopWhy, sizeof(kind.StopWhy), NotWhileMission, m.Why);
          util::log::Write("Pose: bundle '%s': %s: %s (its others stay)", LabelOf(e.Row), ShortTemplate(kind.Lone), kind.StopWhy);
          PutBackAll(e, "its own mission's world is in", now, true, m.Kind);
        }
        else if (m.Handle == e.Handle && m.Clear == 0 && !e.Stop && !Resting(e))
        {
          e.Stop = true;
          SetWhy(e.StopWhy, sizeof(e.StopWhy), NotWhileMission, m.Why);
          util::log::Write("Pose: %s: %s", who, e.StopWhy);
          PutBackAll(e, "a mission, or its world", now, true);
          if (e.Test)
          {
            e.UserGone = true;
            strncpy_s(e.UserWhy, "a mission", _TRUNCATE);
          }
        }
        else if (m.Handle == e.Handle && m.Clear < 0 && !e.MissionsUnread)
        {
          e.MissionsUnread = true;
          util::log::Write("Pose: %s: the missions can't be read now (%s): kept (read again every second)", who, m.Why);
        }
      // (a bundle's stop found by the loader's update or the window's close: its lends put back here, where the spawners'
      // lists are read)
      if (e.Stop && !e.InMemory)
        PutBackAll(e, "its spawns are taken out", now, true);
      // Kept for characters made from it: said every 10 s
      if (e.UserGone && e.Key && !e.ReleaseAt && (AnyLendOn(e) || WatchAlive(e) > 0) && now - e.KeptLogAt >= KeptLogEveryMs)
      {
        e.KeptLogAt = now;
        util::log::Write("Pose: %s: its bundle kept: %d made while lent still in the level%s", who, WatchAlive(e),
          AnyLendOn(e) ? " (its template still lent: its own character's destructors not seen yet)" : "");
      }
      MaybeRelease(e, now);
    }
    Tidy(now);
    AfterRead(now);
  }
  Unfence();
}

namespace pose_lone
{
  namespace
  {
    // One due release made by the game's loader (its key taken as let go whatever it answers), its after-read set up
    void ReleaseNow(__int64 loader, int handle, int key, ULONGLONG now)
    {
      int result = g_Release(loader, key);
      std::lock_guard<std::mutex> lock(g_Mutex);
      Entry* at = EntryOf(handle);
      if (!at || at->Key != key)
        return;
      Entry& e = *at;
      char who[160];
      Who(e, who, sizeof(who));
      util::log::Write("Pose: bundle '%s' let go (key %08X)%s (%s)%s", LabelOf(e.Row), (unsigned)key, result ? "" :
        ": the game's loader didn't have it any more", who, g_QuitAt ? "; after the game's window was asked to close" : "");
      e.Key = 0;
      e.ReleaseAt = 0;
      e.Released = true;
      e.ReleasedAt = now;
      if (e.State == Bundle_Going || e.State == Bundle_In || e.State == Bundle_Checking)
      {
        e.State = Bundle_Gone;
        strcpy_s(e.Why, "Its bundle let go");
      }
      // (let go with its level: no story of it to read again)
      if (NoLevel(g_Level))
        return;
      // (its after-read 10 s later, on the server's thread: a free slot, else the one due first dropped, said)
      After* slot = nullptr;
      for (After& a : g_After)
        if (!a.Pending && !slot)
          slot = &a;
      if (!slot)
      {
        slot = &g_After[0];
        for (After& a : g_After)
          if (a.At < slot->At)
            slot = &a;
        util::log::Warning("Pose: the after-read of the lone bundle %s dropped: more than %d were let go within %.0f s", slot->Label,
          MaxAfter, AfterReadMs / 1000.0);
      }
      slot->Pending = true;
      slot->At = now + AfterReadMs;
      _snprintf_s(slot->Label, sizeof(slot->Label), _TRUNCATE, "%s (%s)", LabelOf(e.Row), who);
      memcpy(slot->BeforeStatus, e.BeforeStatus, sizeof(slot->BeforeStatus));
      memcpy(slot->BeforeValue, e.BeforeValue, sizeof(slot->BeforeValue));
    }
    // A release held back while the game quit: the weather told again (it keeps off the world's sounds for 15 s only), its
    // release WorldGoingMs later; not in any more: its key forgotten, as AfterLoaderUpdate's lost one
    void ReleaseHeld(__int64 loader, int handle, int key, unsigned short compartment, ULONGLONG now)
    {
      unsigned short c = NoCompartment;
      __int64 heap = 0;
      bool in = g_IsIn(loader, key, &c, &heap) && c == compartment;
      std::lock_guard<std::mutex> lock(g_Mutex);
      Entry* e = EntryOf(handle);
      if (!e || e->Key != key || !e->ReleaseHeld)
        return;
      e->ReleaseHeld = false;
      if (in)
      {
        weather::WorldGoing("the Pose window's lone bundle");
        e->ReleaseAt = now + WorldGoingMs;
        return;
      }
      util::log::Warning("Pose: bundle '%s' isn't in any more after its release was held back (its key forgotten, not let "
        "go)", LabelOf(e->Row));
      e->LostKey = key;
      e->Key = 0;
      e->ReleaseAt = 0;
      e->State = Bundle_Lost;
      strcpy_s(e->Why, "Its bundle isn't in any more (lost: see CT.log)");
    }
    // No level left for LostKeyMs, the game's own releases made: a lost one whose count is still in the loader let go once
    void LetLostGo(__int64 loader, int handle, int key)
    {
      int count = CountNow(loader, key), result = count > 0 ? g_Release(loader, key) : 0;
      std::lock_guard<std::mutex> lock(g_Mutex);
      Entry* e = EntryOf(handle);
      if (e)
        e->LostKey = 0;
      if (count)
        util::log::Warning("Pose: bundle '%s', lost before, %s (key %08X, its count %d; the game's unload waits for it)", e ?
          LabelOf(e->Row) : "?", result ? "was still in the game's loader with no level left: let go" : "isn't let go",
          (unsigned)key, count);
    }
    // Asked for: the loader not busy with its own (+ 0x1A21C 0, read under its lock: waited for LoaderBusyMs, as a big load
    // waits for a quiet job queue), its parent in (a test's child; else its other row), then the request as the game makes
    // it for that sub-level (its entry is marked Asking till end)
    void AskNow(__int64 loader, int handle, int lone, int alt, bool test, unsigned long long need, ULONGLONG now)
    {
      auto end = [handle, now](char const* why) {
        std::lock_guard<std::mutex> lock(g_Mutex);
        Entry* e = EntryOf(handle);
        if (!e)
          return;
        e->Asking = false;
        if (why[0])
          FailEntry(*e, now, why);
        if (e->UserGone)
          MaybeRelease(*e, now);
      };
      char why[300] = "";
      int loads = LoadsInFlight(loader);
      bool late = false, gone = true;
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (Entry* e = EntryOf(handle))
        {
          e->Loads = loads;
          gone = e->UserGone;
          // (an ask on the server's thread may have made this entry after now was read: Since)
          late = Since(now, e->WaitFrom) >= LoaderBusyMs;
        }
      }
      if (gone)
      {
        end("");
        return;
      }
      if (loads != 0)
      {
        if (loads < 0)
          strcpy_s(why, "the game's loader's loads in flight couldn't be read: not asked");
        else if (late)
          _snprintf_s(why, sizeof(why), _TRUNCATE, "the game's loader is busy with %d loads of its own (%.0f s): not asked", loads,
            LoaderBusyMs / 1000.0);
        end(why);
        return;
      }
      // (the job queue again: the game's own loads may have filled it since its ask)
      int jobs = 0, room = 0;
      bool quiet = util::hooks::JobQueueNow(jobs, room);
      if ((Big(lone) || Big(alt)) && (!quiet || jobs >= room / 4))
      {
        if (late && !quiet)
          strcpy_s(why, "the game's job queue couldn't be read: not asked");
        else if (late)
          _snprintf_s(why, sizeof(why), _TRUNCATE, "the game's job queue holds %d of %d jobs (%.0f s): its big load not asked",
            jobs, room, LoaderBusyMs / 1000.0);
        end(why);
        return;
      }
      // (the commit again: another load of the tools' own may have come in since its ask)
      unsigned long long left = g_CommitLeft();
      if (left != ~0ull && left < need)
      {
        _snprintf_s(why, sizeof(why), _TRUNCATE, "Windows' commit left is %.2f GB, under the %.2f GB it needs: not asked", left /
          1073741824.0, need / 1073741824.0);
        end(why);
        return;
      }
      pose_spawn_catalog::LoneKind const* k = Kind(lone);
      unsigned short parent = GameCompartment;
      int row = lone;
      char chose[300] = "";
      if (k->Parent && k->Parent[0])
      {
        unsigned short c = NoCompartment;
        pose_spawn_catalog::LoneKind const* a = Kind(alt);
        unsigned short ac = GameCompartment;
        if ((test || !a) && ParentIn(loader, k->Parent, c))
          parent = c;
        else if (a && a->Parent && a->Parent[0] && !ParentIn(loader, a->Parent, ac))
          _snprintf_s(why, sizeof(why), _TRUNCATE, "neither its parent '%s' nor its other bundle's '%s' is in: not asked",
            k->Parent, a->Parent);
        else if (a)
        {
          row = alt;
          parent = ac;
          _snprintf_s(chose, sizeof(chose), _TRUNCATE, test ? "; its parent '%s' isn't in: its other bundle asked for instead" :
            "; a spawn loads its other bundle (the load tried in game; a held child bundle keeps its parent in)", k->Parent);
        }
        else
          _snprintf_s(why, sizeof(why), _TRUNCATE, "its parent '%s' isn't in: not asked (the loader may start a child before its "
            "parent)", k->Parent);
        if (why[0])
        {
          end(why);
          return;
        }
      }
      pose_spawn_catalog::LoneKind const* r = Kind(row);
      alignas(16) BYTE request[RequestBytes] = {};
      g_RequestMake(request, r->Bundle, KindSubLevel);
      *(int*)(request + ReqKind) = KindSubLevel;
      *(int*)(request + ReqHeapType) = HeapParent;
      *(unsigned*)(request + ReqSize) = 0;
      *(int*)(request + ReqGrow) = 1;
      *(int*)(request + ReqValue18) = 0;
      *(unsigned short*)(request + ReqParent) = parent;
      *(BYTE*)(request + ReqPriority) = SubLevelPriority;
      int key = g_Request(loader, request);
      g_StringFree(request + ReqString);
      left = g_CommitLeft();
      bool queueRead = util::hooks::JobQueueNow(jobs, room);
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (Entry* e = EntryOf(handle))
        {
          e->Row = e->Kinds[0].Lone = row;
          if (key)
          {
            char parentName[160];
            CompartmentName(parent, parentName, sizeof(parentName));
            e->Key = key;
            e->Parent = parent;
            e->AskedAt = now;
            e->State = Bundle_Asked;
            e->CommitAtAsk = left;
            e->QueueAtAsk = e->QueuePeak = queueRead ? jobs : -1;
            e->QueueRoom = queueRead ? room : 0;
            char who[160];
            Who(*e, who, sizeof(who));
            util::log::Write("Pose: bundle '%s' asked for by itself (key %08X, kind %d, heap %d/0 KB/grow 1, parent compartment "
              "%u '%s', priority 0x%02X; %.1f MB; the game's loads in flight 0; commit left %.2f GB) for the %s%s", r->Bundle,
              (unsigned)key, KindSubLevel, HeapParent, parent, parentName, SubLevelPriority, r->MiB, left == ~0ull ? -1.0 :
              left / 1073741824.0, who, chose);
          }
        }
      }
      // (its asker gone meanwhile: let go at the next update)
      end(key ? "" : "the game's loader refused its request (key 0): not asked");
    }

    // A kind's template found in its bundle's own registry and checked: the game's network registry knows it and its look,
    // its parts are in the game's parts list, its own body (a LendBody row's) is there too. 1 ready (f), 0 not (why), -1
    // asked again next update (its registry's pump runs after the loader's update), till RegisterWaitMs after from. test: a
    // Diagnostics test's, which needs no body where it loads a bundle no spawn does (a row with a parent)
    int CheckKind(int lone, char const* bundle, unsigned short compartment, ULONGLONG now, ULONGLONG from, bool test, Found& f,
      char* why, size_t size)
    {
      pose_spawn_catalog::LoneKind const& k = *Kind(lone);
      Find(k, compartment, f, why, size);
      unsigned regT = NoCompartment, regLook = NoCompartment;
      int missing = -1;
      if (!why[0])
      {
        regT = Registered(f.Template);
        regLook = Registered(f.Look);
        for (int i = 0; i < f.Parts && missing < 0; ++i)
          if (UnlockIndex(f.Unlocks[i]) <= 0)
            missing = i;
      }
      if (!why[0] && regT != compartment)
        _snprintf_s(why, size, _TRUNCATE, "its template isn't registered with the game's network registry (%u, not %u)", regT,
          compartment);
      else if (!why[0] && regLook == NoCompartment)
        strncpy_s(why, size, "its look isn't registered with the game's network registry", _TRUNCATE);
      else if (!why[0] && missing >= 0)
      {
        char name[96];
        AssetName(f.Unlocks[missing], name, sizeof(name));
        _snprintf_s(why, size, _TRUNCATE, "its look's part %d (%s) isn't in the game's parts list", missing, name[0] ?
          LastPart(name) : "?");
      }
      char noBody[200] = "";
      if (!why[0] && k.LendBody)
        FindBody(k, compartment, f, noBody, sizeof(noBody));
      if (noBody[0] && LendsBody(lone) && !(test && k.Parent && k.Parent[0]))
        strncpy_s(why, size, noBody, _TRUNCATE);
      if (why[0])
        return Since(now, from) < RegisterWaitMs ? -1 : 0;
      util::log::Write("Pose: bundle '%s': %s found (registry 0x%I64X, record 0x%I64X, item %d, 0x%I64X); its look 0x%I64X; "
        "weapon 0x%I64X; registered: template in %u, look in %u; its %d look parts known to the network", bundle,
        LastPart(k.Template), f.Registry, f.Record, f.Item, f.Template, f.Look, f.Weapon, regT, regLook, f.Parts);
      __int64 object = f.Body ? Q(f.Body + BlueprintObjectOffset) : 0;
      if (f.Body)
        util::log::Write("Pose: bundle '%s': its own body %s found (0x%I64X, its object 0x%I64X, AI kind %u; registered in %u)%s",
          bundle, LastPart(k.OwnBody), f.Body, object, D(object + ObjectAiKindOffset), compartment, LendsBody(lone) ? "" :
          "; not used: [Pose] OwnBodies");
      else if (noBody[0])
        util::log::Write("Pose: bundle '%s': no own body for %s here (%s): %s", bundle, LastPart(k.Template), noBody,
          LendsBody(lone) ? "only tested, a spawn loads another bundle" : "not needed ([Pose] OwnBodies)");
      return 1;
    }
    // Under g_Mutex: what CheckKind found, kept
    void KindFound(KindIn& kind, Found const& f)
    {
      kind.Template = f.Template;
      kind.Look = f.Look;
      kind.Weapon = f.Weapon;
      kind.Body = f.Body;
      kind.State = Kind_Ready;
    }
  }
}

void pose_lone::BeforeLoaderUpdate(__int64 loader)
{
  if (!g_Available || !loader)
    return;
  ULONGLONG now = Now();
  struct Due
  {
    int Handle, Key;
    bool Held;
    unsigned short Compartment;
  };
  std::vector<Due> due, lost;
  int ask = 0, askRow = NoRow, askAlt = NoRow;
  bool askTest = false;
  unsigned long long need = 0;
  // (the server's update doesn't run during the loader's, and the client's is this thread's)
  int level = g_ReadLevel();
  bool quitting = pose_spawn::Quitting();
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_Level = level;
    g_NoLevelAt = !NoLevel(level) ? 0 : g_NoLevelAt ? g_NoLevelAt : now ? now : 1;
    Entry const* loading = LoadingNow();
    for (std::unique_ptr<Entry>& at : g_Entries)
    {
      Entry& e = *at;
      for (LendRec& l : e.Lends)
        l.LevelOver = l.LevelOver || g_NoLevelAt;
      if (g_NoLevelAt)
        LevelGone(e, now);
      // (not a key another of the tools' own holds: the count is that one's, its own release lets it go)
      if (e.LostKey && (level == Level_Unloading || (quitting && NoLevel(level))) && Since(now, g_NoLevelAt) >= LostKeyMs &&
          std::none_of(g_Entries.begin(), g_Entries.end(), [&e](std::unique_ptr<Entry> const& o) {
            return o->Key == e.LostKey && !o->Released; }))
        lost.push_back({ e.Handle, e.LostKey, false, 0 });
      // (while the game quits its release waits for the level's unload; the level not read: for its donors' destruction.
      // Made too if the close is taken as cancelled. A field that reads what was lent again holds it too)
      if (e.Key && e.ReleaseAt && now >= e.ReleaseAt && !e.Released)
      {
        bool wait = Unreturned(e) || (quitting && (level < 0 ? std::any_of(e.Lends.begin(), e.Lends.end(),
          [](LendRec const& l) { return !l.SpawnerGone; }) : !g_NoLevelAt));
        if (wait)
          e.ReleaseHeld = e.WorldGoingSent;
        else
          due.push_back({ e.Handle, e.Key, e.ReleaseHeld && !(quitting && now - e.ReleaseAt < WorldGoingLastsMs),
            e.Compartment });
      }
      else if (e.State != Bundle_Waiting)
        continue;
      else if (e.UserGone)
        MaybeRelease(e, now);
      else if (level >= 0 && !(level & Level_Server))
        FailEntry(e, now, "the level was unloaded before it was asked for: not asked");
      else if (util::hooks::LoadScreenShown())
        FailEntry(e, now, "a loading screen came before it was asked for: not asked");
      else if (g_QuitAt)
        FailEntry(e, now, "the game's window was asked to close: not asked");
      else if (quitting)
        FailEntry(e, now, "the game is quitting: not asked");
      else if (loading || ask)
      {
        // (one load of the tools' own at a time: that wait isn't the game's loader's)
        e.Behind = loading ? loading->Handle : ask;
        e.WaitFrom = now;
      }
      else
      {
        e.Behind = 0;
        ask = e.Handle;
        askRow = e.Lone;
        askAlt = e.Alt;
        askTest = e.Test;
        need = e.CommitNeed;
      }
    }
    if (!due.empty())
      ask = 0;
    if (Entry* e = EntryOf(ask))
      e->Asking = true;
  }
  for (Due const& d : lost)
    LetLostGo(loader, d.Handle, d.Key);
  for (Due const& d : due)
    if (d.Held)
      ReleaseHeld(loader, d.Handle, d.Key, d.Compartment, now);
    else
      ReleaseNow(loader, d.Handle, d.Key, now);
  if (ask)
    AskNow(loader, ask, askRow, askAlt, askTest, need, now);
}

namespace pose_lone
{
  namespace
  {
    // One bundle asked for or in, after the game's loader's update: its is-in poll, its find and checks, the 1 s re-checks
    void AfterOne(__int64 loader, int handle, ULONGLONG now)
    {
      int state = Bundle_None, key = 0, row = NoRow;
      unsigned short compartment = 0;
      ULONGLONG inAt = 0;
      bool checkDue = false, test = false;
      // (its kinds: those Ready have their template re-checked, those Checking are found and checked)
      std::vector<KindIn> kinds;
      {
        std::lock_guard<std::mutex> lock(g_Mutex);
        Entry* e = EntryOf(handle);
        if (!e || !e->Key || e->ReleaseAt)
          return;
        state = e->State;
        key = e->Key;
        row = e->Row;
        compartment = e->Compartment;
        inAt = e->InAt;
        test = e->Test;
        checkDue = now - e->CheckedAt >= CheckEveryMs;
        if (checkDue)
          e->CheckedAt = now;
        if (state == Bundle_In && (checkDue || std::any_of(e->Kinds.begin(), e->Kinds.end(), [](KindIn const& k) {
            return k.State == Kind_Checking; })))
          kinds = e->Kinds;
      }
      pose_spawn_catalog::LoneKind const* k = Kind(row);
      if (!k)
        return;
      bool loading = util::hooks::LoadScreenShown();
      // The job queue while it loads and is checked, read at each update (a burst can be over by the next second)
      int queue = -1, room = 0;
      bool queueRead = (state == Bundle_Asked || state == Bundle_Checking) && util::hooks::JobQueueNow(queue, room);
      auto queuePeak = [&](Entry& e) {
        if (queueRead)
        {
          e.QueuePeak = (std::max)(e.QueuePeak, queue);
          e.QueueRoom = room;
        }
      };
      if (state == Bundle_Asked)
      {
        unsigned short c = NoCompartment;
        __int64 heap = 0;
        bool in = g_IsIn(loader, key, &c, &heap);
        unsigned long long left = checkDue || in ? g_CommitLeft() : ~0ull;
        std::lock_guard<std::mutex> lock(g_Mutex);
        Entry* at = EntryOf(handle);
        if (!at || at->Key != key || at->State != Bundle_Asked || at->ReleaseAt)
          return;
        Entry& e = *at;
        char why[200];
        queuePeak(e);
        if (in)
        {
          e.State = Bundle_Checking;
          e.InAt = e.CheckedAt = now;
          e.Compartment = c;
          double seconds = (now - e.AskedAt) / 1000.0;
          util::log::Write("Pose: bundle '%s' in (compartment %u) after %.1f s (job queue %d at its ask, peak %d of %d; commit left "
            "%.2f GB at its ask, %.2f GB now)", k->Bundle, c, seconds, e.QueueAtAsk, e.QueuePeak, e.QueueRoom,
            e.CommitAtAsk == ~0ull ? -1.0 : e.CommitAtAsk / 1073741824.0, left == ~0ull ? -1.0 : left / 1073741824.0);
          LogQueueRise(e);
          if (k->MiB > g_LargestMiB)
          {
            g_LargestMiB = k->MiB;
            g_LargestSec = seconds;
          }
        }
        else if (loading)
          FailEntry(e, now, "a loading screen came while it loaded: let go");
        else if (g_QuitAt)
          FailEntry(e, now, "the game's window was asked to close while it loaded: let go");
        else if (now - e.AskedAt >= InWithinMs)
        {
          _snprintf_s(why, sizeof(why), _TRUNCATE, "not in within %.0f s of its ask: let go", InWithinMs / 1000.0);
          FailEntry(e, now, why);
        }
        else if (left != ~0ull && left < CommitFloor)
        {
          _snprintf_s(why, sizeof(why), _TRUNCATE, "Windows' commit left fell to %.2f GB while it loaded: let go",
            left / 1073741824.0);
          FailEntry(e, now, why);
        }
        else if (queueRead && queue > room / 2 && !util::hooks::JobQueueGuardOn())
        {
          _snprintf_s(why, sizeof(why), _TRUNCATE, "the game's job queue holds %d of %d jobs (more than half; peak %d) while it "
            "loads, and the tools' guard for a full one isn't in: let go", queue, room, e.QueuePeak);
          LogQueueRise(e);
          FailEntry(e, now, why);
        }
        return;
      }
      if (state == Bundle_Checking)
      {
        Found f;
        char why[300];
        int found = CheckKind(row, k->Bundle, compartment, now, inAt, test, f, why, sizeof(why));
        std::lock_guard<std::mutex> lock(g_Mutex);
        Entry* e = EntryOf(handle);
        if (!e || e->Key != key || e->State != Bundle_Checking || e->ReleaseAt)
          return;
        queuePeak(*e);
        if (found < 0)
          return;
        LogQueueRise(*e);
        if (!found)
        {
          char line[400];
          _snprintf_s(line, sizeof(line), _TRUNCATE, "is in but %s: let go (none is made)", why);
          FailEntry(*e, now, line);
          return;
        }
        KindFound(e->Kinds[0], f);
        e->State = Bundle_In;
        e->Ready = true;
        e->ReadyAt = now;
        return;
      }
      if (state != Bundle_In && state != Bundle_Failed && state != Bundle_Going)
        return;
      // The kinds that joined later, each found and checked; one that fails ends only its own spawns
      for (size_t i = 0; i < kinds.size(); ++i)
      {
        if (kinds[i].State != Kind_Checking)
          continue;
        Found f;
        char why[300];
        int found = CheckKind(kinds[i].Lone, k->Bundle, compartment, now, kinds[i].From, false, f, why, sizeof(why));
        std::lock_guard<std::mutex> lock(g_Mutex);
        Entry* e = EntryOf(handle);
        if (found < 0 || !e || e->Key != key || i >= e->Kinds.size() || e->Kinds[i].State != Kind_Checking)
          continue;
        if (found)
          KindFound(e->Kinds[i], f);
        else
        {
          e->Kinds[i].State = Kind_Failed;
          SetWhy(e->Kinds[i].Why, sizeof(e->Kinds[i].Why), "Its bundle is in but %s: none is made", why);
          util::log::Warning("Pose: bundle '%s': %s: %s (its others stay)", k->Bundle, ShortTemplate(kinds[i].Lone), why);
        }
      }
      // In: re-checked every second (still in, its kinds' templates still registered in its compartment: else lost, its key
      // forgotten without a release, as the key is the name's and a release could take the game's own count of it); the
      // commit; a loading screen; a test's 5 s
      bool in = true;
      unsigned reg = compartment;
      if (checkDue && state == Bundle_In)
      {
        unsigned short c = NoCompartment;
        __int64 heap = 0;
        in = g_IsIn(loader, key, &c, &heap) && c == compartment;
        for (KindIn const& kind : kinds)
          if (kind.State == Kind_Ready && reg == compartment)
            reg = Registered(kind.Template);
      }
      unsigned long long left = checkDue ? g_CommitLeft() : ~0ull;
      std::lock_guard<std::mutex> lock(g_Mutex);
      Entry* at = EntryOf(handle);
      if (!at || at->Key != key || at->ReleaseAt)
        return;
      Entry& e = *at;
      // (a kept lend's loading screen: only one seen while it's kept, read again under the lock, as the server's thread keeps
      // it under the lock and may have done so after the read above. Nor one that was up already then: only one up after a
      // time with none up, NoScreenSeen)
      for (LendRec& l : e.Lends)
        if (l.Keep && !l.LoadScreenSeen)
        {
          if (!util::hooks::LoadScreenShown())
            l.NoScreenSeen = true;
          else if (l.NoScreenSeen && (l.Unwatched || !WatchAlive(e, nullptr, l.Id)))
            l.LoadScreenSeen = true;   // (a weapon's: one up once those that had it are gone)
        }
      if (state == Bundle_In && (!in || reg != compartment))
      {
        util::log::Warning("Pose: bundle '%s' isn't in any more (%s; its key forgotten, not let go)", k->Bundle, !in ? "the "
          "loader doesn't have it in" : "its template isn't registered in its compartment now");
        e.LostKey = key;
        e.Key = 0;
        e.State = Bundle_Lost;
        strcpy_s(e.Why, "Its bundle isn't in any more (lost: see CT.log)");
        e.Stop = true;
        strcpy_s(e.StopWhy, "Its bundle went under it: the take-out may fail");
        e.UserGone = e.UserGone || e.Test;
        // (its templates' memory may be gone: every lent field put back at once, whatever else is made from it)
        PutBackAll(e, "its bundle was lost", now, false);
        return;
      }
      bool none = NothingMade(e, now);
      if (state == Bundle_In && left != ~0ull && left < CommitFloor && !e.Stop && !Resting(e))
      {
        e.Stop = true;
        SetWhy(e.StopWhy, sizeof(e.StopWhy), "Windows' commit left fell to %.2f GB: taken out", left / 1073741824.0);
        util::log::Warning("Pose: bundle '%s': commit left fell to %.2f GB: %s", k->Bundle, left / 1073741824.0,
          KeptForUnload(e) ? "its spawns taken out, the bundle still kept till the level is reloaded or left" : none ?
          "let go" : "its spawn taken out, the bundle let go after it");
        if (e.Test)
          e.UserGone = true;
      }
      // (what its bundle does then is said by its spawn's ended line, from BundleInfo: kept till a loading screen, or let go
      // once nothing made from it is left)
      if (state == Bundle_In && g_QuitAt && !e.Stop && !Resting(e))
      {
        e.Stop = true;
        strcpy_s(e.StopWhy, "The game's window was asked to close: taken out");
        if (e.Test)
          e.UserGone = true;
      }
      // A loading screen: an in one with nothing made of it let go (WorldGoing, 1 s; a spawn still choosing its donor fails
      // with that); with characters nothing forced
      if (loading && none && state == Bundle_In && !e.UserGone)
      {
        e.UserGone = true;
        strncpy_s(e.UserWhy, "a loading screen", _TRUNCATE);
        if (!e.Stop)
        {
          e.Stop = true;
          strcpy_s(e.StopWhy, "A loading screen came before anything was made of its bundle: let go");
        }
        util::log::Write("Pose: bundle '%s': a loading screen with nothing made of it: let go", k->Bundle);
      }
      // (the game quits, the level not read: every spawner it was lent to destroyed ends its spawns' use of it)
      if (g_Level < 0 && !e.UserGone && !e.Lends.empty() && pose_spawn::Quitting() && std::all_of(e.Lends.begin(),
          e.Lends.end(), [](LendRec const& l) { return l.SpawnerGone; }))
        e.UserGone = true;
      // A test: let go 5 s after it was checked
      if (e.Test && state == Bundle_In && e.Ready && !e.UserGone && now - e.ReadyAt >= TestHoldMs)
      {
        e.UserGone = true;
        strncpy_s(e.UserWhy, "its test is done", _TRUNCATE);
      }
      MaybeRelease(e, now);
    }
  }
}

void pose_lone::AfterLoaderUpdate(__int64 loader)
{
  if (!g_Available || !loader)
    return;
  ULONGLONG now = Now();
  std::vector<int> handles;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    for (std::unique_ptr<Entry> const& e : g_Entries)
      if (e->Key && !e->ReleaseAt)
        handles.push_back(e->Handle);
  }
  for (int handle : handles)
    AfterOne(loader, handle, now);
}

void pose_lone::SpawnerGoing(__int64 spawner)
{
  ULONGLONG stamp = Now();
  if (!spawner || !MarkGone(g_LoneSpawners, spawner, stamp ? stamp : 1))
    return;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (std::unique_ptr<Entry>& at : g_Entries)
  {
    Entry& e = *at;
    char who[160];
    // An in-memory row's source being destroyed: its lends put back first, before its destructor goes on; its spawns
    // taken out
    if (e.InMemory && e.Source == spawner && e.SourceSlot && !e.SourceGone)
    {
      Who(e, who, sizeof(who));
      bool any = false;
      for (LendRec& l : e.Lends)
      {
        if (!l.On)
          continue;
        any = true;
        // (an in-memory row's lend has no body: its template alone)
        FieldBack back = l.SpawnerGone ? FieldBack() : PutFieldsBack(l).Template;
        util::log::Write("Pose: %s: its template's source spawner 0x%I64X is being destroyed by the game: %s (thread %u)", who,
          spawner, l.SpawnerGone ? "its donor was destroyed before" : !back.Tried ? "the donor's Template left as it is (it read "
          "another value)" : !back.Ok ? "the donor's Template couldn't be written (a fault)" : back.Done ? "the donor's "
          "Template put back first" : "the donor's Template NOT put back (it read another value)", GetCurrentThreadId());
        l.On = false;
        g_Unfence.push_back(l.Spawner);
      }
      if (!any)
        util::log::Write("Pose: %s: its template's source spawner 0x%I64X is being destroyed by the game: nothing lent now "
          "(thread %u)", who, spawner, GetCurrentThreadId());
      e.SourceGone = true;
      if (!e.Stop)
      {
        e.Stop = true;
        strcpy_s(e.StopWhy, "Its template's source (the heli drop's own spawner of it) was destroyed by the game: taken out");
      }
    }
    for (LendRec& l : e.Lends)
    {
      if (l.Spawner != spawner || (l.SpawnerGone && !l.NotLive) || !l.Donor)
        continue;
      Who(e, l.Spawn, l.Kind, who, sizeof(who));
      if (l.On)
      {
        FieldsBack back = PutFieldsBack(l);
        char body[420];
        BodyWords(l, back.Body, body, sizeof(body));
        util::log::Write("Pose: %s: the lent spawner 0x%I64X is being destroyed by the game: its Template %s%s (thread %u)", who,
          spawner, !back.Template.Tried ? "left as it is (it read another value)" : !back.Template.Ok ? "couldn't be written (a "
          "fault)" : back.Template.Done ? "put back first" : "NOT put back (it read another value)", body, GetCurrentThreadId());
        l.On = false;
        l.Due[0] = 0;
        if (l.Keep)
          Keep(l, true);   // (as PutBack's: only a screen after the lend's end counts)
        g_Unfence.push_back(l.Spawner);
      }
      else
        util::log::Write("Pose: %s: the spawner 0x%I64X its template was lent to is destroyed by the game (%s; thread %u)", who,
          spawner, l.NotLive ? "its data's field handled when it read as not live before (that line says how)" :
          "put back before", GetCurrentThreadId());
      l.SpawnerGone = true;
      GiveSlot(g_LoneSpawners, l.Donor);
      // (an in-memory row's donor: its sub-level going, the source's with it [inferred]: its spawns taken out too)
      if (e.InMemory && !e.Stop && !Finished(e))
      {
        e.Stop = true;
        SetWhy(e.StopWhy, sizeof(e.StopWhy), "Its template's donor (a heli drop's %s spawner) was destroyed by the game: taken "
          "out", Kind(e.Lone)->DonorWord);
        PutBackAll(e, "another donor of it was destroyed", stamp, false);
      }
    }
  }
}

bool pose_lone::GameSpawns(__int64 spawner, bool canWait, bool toolsAsk)
{
  bool drop = spawner && !toolsAsk && DonorPlace(spawner);
  if (!spawner || (!drop && g_LoneSpawners.Used.load() <= 0))
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  ULONGLONG now = Now();
  if (drop)
    g_DropAt = now ? now : 1;
  // (a spawn of the tools' on its way from that lend)
  auto onItsWay = [](Entry const& e, LendRec const& l) {
    return std::any_of(e.Owns.begin(), e.Owns.end(), [&l](Own const& o) { return o.Lend == l.Id && !o.Over && !KeyOf(o.Server); }); };
  for (std::unique_ptr<Entry> const& e : g_Entries)
    for (LendRec const& l : e->Lends)
      if (l.On && l.Spawner == spawner && onItsWay(*e, l))
        return false;   // (the tools' own ask)
  bool wait = false;
  __int64 owner = Q(spawner + SpawnerOwnerOffset);
  for (std::unique_ptr<Entry>& at : g_Entries)
    for (LendRec& l : at->Lends)
    {
      if (!l.On || (l.Spawner != spawner && (toolsAsk || !l.LentBody || !owner || Q(l.Spawner + SpawnerOwnerOffset) != owner ||
          onItsWay(*at, l))))
        continue;
      ScanDonor(*at, l);
      TellWatched(*at);
      if (l.Spawner != spawner)
        PutBackOrWait(*at, l, "a heli drop of the game's began at its spawner", now);
      else if (canWait && ClientPending(*at, l, now, ClientKnownMs))
        wait = true;
      else
        PutBack(*at, l, "the game asked its spawner for one of its own");
    }
  return wait;
}

void pose_lone::CharacterDestroyed(__int64 entity)
{
  if (!entity)
    return;
  ULONGLONG now = Now();
  MarkGone(g_Characters, entity, now ? now : 1);
}

void pose_lone::QuitAsked(bool windowClosing)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  ULONGLONG now = Now();
  if (!windowClosing)
  {
    g_QuitAt = now ? now : 1;
    for (std::unique_ptr<Entry>& at : g_Entries)
    {
      Entry& e = *at;
      if (Finished(e))
        continue;
      // (what its bundle does then: its spawn's ended line says, as AfterLoaderUpdate's same line)
      if (!e.Stop && !Resting(e))
      {
        e.Stop = true;
        strcpy_s(e.StopWhy, "The game's window was asked to close: taken out");
      }
      if (e.Test)
        e.UserGone = true;
      char who[160];
      Who(e, who, sizeof(who));
      util::log::Write("Pose: lone %s '%s' (%s): the game's window was asked to close: %s", e.InMemory ? "spawn" : "bundle",
        LabelOf(e.Row >= 0 ? e.Row : e.Lone), who, e.InMemory ? "its spawn taken out (its template from memory: no bundle to "
        "let go; the lend put back as its character goes, or with none made once nothing made from the lent spawner is left, "
        "if the server still updates)" : e.Test && e.Key ? "the one release is made by the loader's update (while the "
        "game quits, once its level is unloaded)" : e.Key && e.UserGone ? "its spawn had ended: its bundle let go by its own "
        "order (while the game quits, once its level is unloaded)" : e.Key ? "its spawn taken out; its bundle kept while the "
        "close stands (let go once its level is unloaded, or if the close is taken as cancelled)" : "not asked yet: not asked");
      MaybeRelease(e, now);
    }
    return;
  }
  if (g_QuitLogged)
    return;
  g_QuitLogged = true;
  // (those still held or let go since the close; of the others only the last)
  for (std::unique_ptr<Entry> const& at : g_Entries)
  {
    Entry const& e = *at;
    bool since = e.Released && g_QuitAt && e.ReleasedAt >= g_QuitAt;
    if (Finished(e) && !since && &at != &g_Entries.back())
      continue;
    char who[160];
    Who(e, who, sizeof(who));
    if (e.Released)
      util::log::Write("Pose: lone bundle '%s' (%s) at the window's close: let go before it closed (%.1f s after the window was "
        "asked to close)", LabelOf(e.Row), who, since ? (e.ReleasedAt - g_QuitAt) / 1000.0 : 0.0);
    else if (e.Key)
      util::log::Warning("Pose: lone bundle '%s' (%s) at the window's close: still held (key %08X; %s): the game's unload "
        "waits for it", LabelOf(e.Row), who, (unsigned)e.Key, AnyLendOn(e) ? "its template still lent" :
        WatchAlive(e) || AnyMade(e) ? "characters made from it still in the level" : "its release not made yet");
    else if (e.InMemory)
      util::log::Write("Pose: '%s' (%s) at the window's close: its template the heli drop's own, in memory: no bundle held%s",
        LabelOf(e.Row), who, AnyLendOn(e) ? "; its template still lent (its donor's field put back only by its own order, or "
        "not at all if the game's unload comes first)" : "");
    else
      util::log::Write("Pose: lone bundle '%s' (%s) at the window's close: none held", LabelOf(e.Row >= 0 ? e.Row : e.Lone), who);
  }
}

int pose_lone::LevelNow()
{
  return g_ReadLevel();
}

bool pose_lone::Busy()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (std::unique_ptr<Entry> const& e : g_Entries)
    if (!Finished(*e))
      return true;
  return false;
}

bool pose_lone::LoadInFlight()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  return LoadingNow() != nullptr;
}

int pose_lone::DonorsLent(int lone)
{
  int lent = 0;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (std::unique_ptr<Entry> const& e : g_Entries)
    for (LendRec const& l : e->Lends)
      lent += l.On && Kind(lone) && !strcmp(Kind(e->Kinds[l.Kind].Lone)->DonorWord, Kind(lone)->DonorWord);
  return lent;
}

int pose_lone::AltRow(int lone)
{
  for (int i = 0; i < pose_spawn_catalog::Count; ++i)
    if (lone >= 0 && pose_spawn_catalog::Entries[i].Lone == lone)
      return pose_spawn_catalog::Entries[i].LoneAlt;
  return NoRow;
}

int pose_lone::LoadRow(int lone)
{
  pose_spawn_catalog::LoneKind const* k = Kind(lone);
  int alt = k && k->Parent && k->Parent[0] ? AltRow(lone) : NoRow;
  return Kind(alt) ? alt : lone;
}

bool pose_lone::JoinableNow(int lone, char const** label)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (std::unique_ptr<Entry> const& e : g_Entries)
    if (BundleOf(lone)[0] && Joinable(*e, lone))
    {
      if (label)
        *label = LabelOf(e->Row);
      return true;
    }
  return false;
}

bool pose_lone::NoQueueGuard(int lone)
{
  return ChunksOf(LoadRow(lone)) > ManyChunks && !util::hooks::JobQueueGuardOn();
}

bool pose_lone::KeptToUnload(int lone, char const** till)
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  Entry const* e = Holding(LoadRow(lone), NoRow);
  bool kept = e && KeptForUnload(*e) && NotAllWatched(*e) && std::none_of(g_Entries.begin(), g_Entries.end(),
    [lone](std::unique_ptr<Entry> const& o) { return Joinable(*o, lone); });
  if (till)
    *till = kept ? KeptTill(*e) : nullptr;
  return kept;
}

int pose_lone::RowNow(int lone, char* text, size_t size)
{
  text[0] = 0;
  std::lock_guard<std::mutex> lock(g_Mutex);
  bool lent = false;
  if (ToJoin(lone, lent))
    return lent ? Row_Lent : Row_Join;
  if (Entry const* e = Holding(LoadRow(lone), NoRow))
  {
    if (KeptForUnload(*e) && NotAllWatched(*e))
      _snprintf_s(text, size, _TRUNCATE, "Its bundle is kept till %s: no more are made of it before", KeptTill(*e));
    else if (!e->Test && !e->UserGone && !e->Stop && !e->Ready && !Over(e->State))
      strncpy_s(text, size, "Its bundle is being loaded: it's used once it's in", _TRUNCATE);
    else
      _snprintf_s(text, size, _TRUNCATE, "%s: it's asked for again after that", e->Test ? "A bundle test holds its bundle" :
        e->UserGone || Over(e->State) ? "Its bundle is being let go" : !e->Stop && NotAllWatched(*e) ? "No more are made of its "
        "bundle till its others are gone" : "The ones made of its bundle are being taken out");
    return Row_Held;
  }
  Entry const* loading = LoadingNow();
  if (loading && BundleOf(lone)[0])
  {
    _snprintf_s(text, size, _TRUNCATE, "Its bundle loads after %s's: one bundle loads at a time (the game's loader keeps room "
      "for its own)", LabelOf(loading->Row >= 0 ? loading->Row : loading->Lone));
    return Row_Loading;
  }
  return Row_Ask;
}

void pose_lone::StatusText(char* out, size_t size)
{
  if (!size)
    return;
  out[0] = 0;
  std::lock_guard<std::mutex> lock(g_Mutex);
  // (a test's while it's held, else the newest one held, else the last)
  Entry const* shown = nullptr;
  int held = 0;
  for (std::unique_ptr<Entry> const& e : g_Entries)
  {
    bool live = !Finished(*e);
    held += live;
    if (!shown || Finished(*shown) || (live && !shown->Test))
      shown = e.get();
  }
  if (!shown)
    return;
  Entry const& e = *shown;
  ULONGLONG now = Now();
  int row = e.Row >= 0 ? e.Row : e.Lone;
  char who[160];
  Who(e, who, sizeof(who));
  pose_spawn_catalog::LoneKind const* k = Kind(row);
  float mib = k ? k->MiB : 0.f;
  switch (e.State)
  {
  case Bundle_Waiting:
    _snprintf_s(out, size, _TRUNCATE, "%s: waiting for the game's loader (its own loads: %d)", who, e.Loads);
    break;
  case Bundle_Asked:
    _snprintf_s(out, size, _TRUNCATE, "%s: loading its bundle %s (%.1f MB, %.0f s)", who, LabelOf(row), mib,
      (now - e.AskedAt) / 1000.0);
    break;
  case Bundle_Checking:
    _snprintf_s(out, size, _TRUNCATE, "%s: its bundle is in: checking its template", who);
    break;
  case Bundle_In:
    if (e.InMemory)
      _snprintf_s(out, size, _TRUNCATE, "%s: its template from memory (the heli drop's own)%s", who, AnyLendOn(e) ?
        ", lent" : "");
    else if (!e.Ready)
      _snprintf_s(out, size, _TRUNCATE, "%s: its bundle is in: checking its template", who);
    else if (e.ReleaseAt)
      _snprintf_s(out, size, _TRUNCATE, "%s: its bundle is being let go", who);
    else if (e.Test)
      _snprintf_s(out, size, _TRUNCATE, "%s: in, its template and look found and checked (see CT.log): let go in %.0f s", who,
        e.ReadyAt + TestHoldMs > now ? (e.ReadyAt + TestHoldMs - now) / 1000.0 : 0.0);
    else
    {
      // (kept: worded by what it still waits for, the characters made from it with them - "or more": a sharer's, or those
      // that couldn't be watched, aren't counted)
      char kept[200] = "";
      if (KeptForUnload(e))
      {
        int alive = WatchAlive(e);
        char left[64] = "";
        if (alive)
          sprintf_s(left, " and nothing made from it is left (%d%s left)", alive, NotAllWatched(e) ? " or more" : "");
        _snprintf_s(kept, sizeof(kept), _TRUNCATE, ", kept till %s%s", KeptTill(e), left);
      }
      bool body = std::any_of(e.Lends.begin(), e.Lends.end(), [](LendRec const& l) { return l.On && l.LentBody; });
      _snprintf_s(out, size, _TRUNCATE, "%s: its bundle is in%s%s", who, body ? ", its template and body lent" : AnyLendOn(e) ?
        ", its template lent" : "", kept);
    }
    break;
  case Bundle_Going:
    _snprintf_s(out, size, _TRUNCATE, "%s: its bundle is being let go", who);
    break;
  case Bundle_Gone:
    _snprintf_s(out, size, _TRUNCATE, "%s: %s", who, e.Why[0] ? e.Why : "its bundle let go");
    break;
  case Bundle_Failed:
  case Bundle_Lost:
    _snprintf_s(out, size, _TRUNCATE, "%s: %s%s", who, e.Why, e.Key ? " (its release follows)" : "");
    break;
  default:
    break;
  }
  if (held > 1)
  {
    size_t used = strlen(out);
    _snprintf_s(out + used, size - used, _TRUNCATE, " (%d held in all)", held);
  }
}
