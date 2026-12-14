#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "GameAnimsFormat.h"
#include "PoseClips.h"

// GAME > Pose > Game animations: the player of the game's own clips (one blob of clips.bin, read by game_anims, see
// GameAnimsFormat.h), with no retargeting: a clip turns (and may move) each held bone by the bone's name, as parent-local
// values in the pose override's own form. Pure code: no Windows, no ufbx, no ImGui (the tests compile it alone).
// Quaternions are x y z w, multiplied as the Pose code does (Hamilton: a * b turns by b, then by a; a vector v turns
// as q v q*; a bone's model turn = its parent's x its local). A bone's local is 8 floats: translation x y z, its 4th
// float (the scale, never played), then its turn x y z w.
namespace pose_game_clips
{
  // One clip, read from its blob. Only the channels the player plays are listed: a joint's turn (".q") and its move
  // (".t"), named; scales, weights and unnamed channels stay in the blob unread.
  struct Data
  {
    std::vector<char> Blob;               // the blob as read (the pointers below point into it)
    uint32_t Keys = 0;
    uint16_t EndFrame = 0;                // the last key's frame (a single pose: its row's, any; its one key is at 0)
    bool Cycle = false;                   // the clip wraps from its last key to its first
    float Fps = 30.f;                     // its controller's frame rate
    uint16_t const* KeyTimes = nullptr;   // Keys frames, rising, [0] = 0, [Keys - 1] = EndFrame (but a single pose's)
    float const* Const = nullptr;         // the constant channels' values (turns x y z w, moves x y z)
    float const* Rows = nullptr;          // Keys rows of RowFloats: the moving channels' values, key by key
    uint32_t RowFloats = 0;
    struct Channel
    {
      std::string Name;                   // the joint's name
      bool Moving;
      int32_t At;                         // >= 0: its first column in a key row; < 0: ~(its first float in Const)
    };
    std::vector<Channel> Turns, Moves;    // the played channels, in the blob's order
    bool AnyMoving = false;               // a played channel moves
    size_t Counted = 0;                   // the bytes counted against the live budget (handed to OnFree when it goes)
    Data() = default;
    Data(Data const&) = delete;           // (the pointers point into its own Blob)
    Data& operator=(Data const&) = delete;
    ~Data();
  };

  // Called by ~Data with Counted when Counted isn't 0 (set by game_anims: the live game clips' budget). May be null.
  extern void (*OnFree)(size_t bytes);

  // A clip from its blob (every byte from BlobHeader to its CRC) and its index row and list (row.ListCount entries,
  // one per blob channel: the name id and the role). nameOf(user, id) gives a joint's name (null if there is none).
  // It takes over `counted`: on success the Data holds it; on any failure it has been handed to OnFree before this
  // returns. Never throws. Null, and why, if the blob isn't usable.
  std::shared_ptr<Data const> FromBlob(std::vector<char>&& blob, game_anims_format::RowRec const& row, uint16_t const* list,
    char const* (*nameOf)(void* user, uint16_t id), void* user, size_t counted, std::string& why);

  // The keys a frame lies between, by the game's own rules (its RAW and DCT time-to-key code; its VBR one gives the
  // same pairs): not Cycle, before the start (0, 0, 0), from the last key on (N-1, N-1, 0), else a = the last key at or
  // before floor(frame), b = a + 1, frac = (frame - KT[a]) / (KT[b] - KT[a]); Cycle: the frame wrapped into
  // [0, EndFrame + 1) and from the last key on b = 0, frac = frame - floor(frame). In single precision, as the game.
  // A frame that isn't a number counts as 0.
  void KeysAt(Data const& d, double frame, uint32_t& a, uint32_t& b, float& frac);
  // A turn channel between two keys: nlerp (b's sign flipped when the two point apart), normalised
  void Turn(Data const& d, Data::Channel const& c, uint32_t a, uint32_t b, float frac, float q[4]);
  // A move channel between two keys (straight)
  void Move(Data const& d, Data::Channel const& c, uint32_t a, uint32_t b, float frac, float t[3]);

  // Bone lengths (the Pose window's Bone lengths combo): which of the clip's moves play
  enum Lengths
  {
    LengthsBodyFaceClip = 0,              // the body's own lengths; the face's moves the clip's, another face's fitted
    LengthsBodyFaceFromTaken = 1,         // the body's own lengths; the face's moves the clip's change from its key 0,
                                          // on the pose taken's
    LengthsClip = 2                       // every move as the clip has it
  };

  // The clip on a held body: per held bone (held[i]; null: every bone) its turn and move channels by name, Use
  // UseLocal where it has either; the root (root, the held root) driven when it has a channel of its own, its parent's
  // channels (AITrajectory's on people) the root's placement; RestHipsQ the root's key-0 turn (RestHipsY 0). face[i]
  // (may be null): a face bone. Ok: at least one held bone turns. ClipTurns: the clip's turns; Unmatched: those of no
  // bone of the skeleton (names[0..bones), held or not: its placement bones are its own). Report: one line, with label
  // (the body's name; null: "the body"). False (and Report) if it can't play.
  // base (the pose taken's locals; null: every clip's face counts as the body's): a clip whose eyes don't sit where the
  // body's do (or its lids) was made on another face (fit.FaceOther). A character's face is its own, not its skeleton's.
  bool FitLocal(Data const& d, int bones, char const* const* names, short const* parents, int root,
    bool const* held, bool const* face, pose_clips::Fit& fit, char const* label = nullptr,
    float const (*base)[8] = nullptr);

  // A face known by its eyes' places (parent-local, metres): the same one
  bool SameFace(float const* leftA, float const* rightA, float const* leftB, float const* rightB);
  // The rest pose (pose_rest::Rests) whose face it is, or -1; a bone's place there (null: not one of its bones)
  int RestFace(float const* leftEye, float const* rightEye);
  float const* RestPlace(int rest, char const* bone);
  // A lid's place on an eye from one it sits on otherwise: t (its place by its own move) turned by q about the eye, arm
  // being how far it sits from where it sat on the other
  void TurnLid(float const* q, float const* arm, float* t);

  // The clip at a time (seconds) as locals, for the held bones list[0..count): a bone the clip has gets its turn (its
  // own, else the pose taken's) and its move as `lengths` says (else the pose taken's); a face bone keeps the pose
  // taken's unless faceFromClip; any other the pose taken's local (base). With LengthsBodyFaceClip (and FitLocal's base)
  // the eyes look at most 35 degrees off straight ahead (20 upwards), and another face's clip
  // (fit.FaceOther) gives each face bone the clip's change from that face's rest, on the body's face; from a face that
  // isn't known only the eyes and the bones that move in the clip, the rest the pose taken's (a still bone's change
  // can't be told from that face's shape). The root (when the Fit drives it), with A its
  // parent's channels and H its own (the pose taken's move where it has none):
  //   R.q = conj(A0.q) At.q Ht.q, R.t = rot(conj(A0.q), At.t + rot(At.q, Ht.t) - A0.t)   (key 0: R = H0)
  // its local turn R.q (the facing is the caller's), its local translation R.t, and
  //   hipsMove = (R.t.x - H0.t.x, R.t.y, R.t.z - H0.t.z)                                  (key 0: (0, H0.y, 0)).
  // A root the Fit doesn't drive keeps the pose taken's local and hipsMove = (0, its height, 0). Scales never play.
  void SampleLocal(Data const& d, pose_clips::Fit const& fit, double seconds, int lengths, bool faceFromClip,
    int count, unsigned int const* list, int root, bool const* face, float const (*base)[8], float (*local)[8],
    float hipsMove[3]);
}
