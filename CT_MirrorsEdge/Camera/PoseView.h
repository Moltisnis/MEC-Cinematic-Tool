#pragma once
#include "CameraStructs.h"
#include "PoseViewMath.h"   // (the generic face, for PoseViewEyes.inl)

// GAME > Pose > See through its eyes (2026-12-01): the picture from a held pose's own eyes, looking where its head
// looks, as the pose moves. One more layer over the free camera: CameraManager::OnCameraUpdate puts the eyes' view
// into the camera's transform just before it's written to the game (Apply). The eyes come from the head the game
// draws this frame, read by the pose editor at the same hook after its held poses are handed (PoseViewEyes.inl:
// StartFrame, then Publish, Missed or Gone). The tick is in the Pose window, under Who (DrawTick). It starts off on
// every run (not in the config) and has no hotkey.
// Threads: the game's (StartFrame, Publish, Missed, Gone under the pose editor's lock; Apply under the camera's), the
// render thread (DrawTick, under the pose editor's lock). Its own lock is a leaf: nothing else is taken under it, and
// the log lines are written after it's let go. SeesThrough is an atomic read.
namespace pose_view
{
  // The held pose being edited, for the menu (PoseViewEyes.inl's PoseViewTick)
  struct Who
  {
    int Id;                  // its Held::Id (unique for each pose taken)
    char Label[64];
    bool HasHead;            // the kinematics found its Head on top of its neck (every human rig; not the bear mascot,
                             // the rat, drones, pigeons or crowd walkers: refused)
  };

  // What PoseViewEyes.inl read of the target this frame (the game's thread, after the held poses are handed)
  struct Seen
  {
    int Id;
    __int64 Entity;
    char const* Label;
    float Head[8];           // its Head bone's world entry in its slot: the pose the game draws this frame
    float HeadLocal[8];      // and its local entry (the diagnostics' 30 Hz step watch)
    float FaceGaze[3];       // the face's way and the eyes' middle in the head's own frame (KinRig's; else the
    float FaceMiddle[3];     // generic ones, PoseViewMath.h)
    bool Estimated;          // the generic ones: no eye bones
    bool Faith;
    bool Aside;              // a replay records or plays: it poses it now (the pose steps aside), seen as it has it
    bool Refused;            // another override holds its pose slot (a replay's or a Dash ghost's): seen as that has it
    bool LooksAtCamera;      // its Look at is The camera (left out while it's seen through: PoseMotion.inl)
    bool HeadGlides;         // its Head is in the game's reduced frame-blend list (it glides at any distance)
    bool Dragged;            // its own bones are dragged on the picture (a dot, a ring, its Look at point) with a mouse
                             // button held: the eyes wait where they were (the drags go by the view: with the view
                             // moving with the head they would run away)
  };

  // Why the view stopped (Gone)
  enum GoneWhy { Gone_Released, Gone_LetGo, Gone_NoHead, Gone_WindowClosed };

  // The tick, the button to switch to the pose being edited, the near plane's slider and the line saying how it
  // goes; active: the pose being edited (null: none). Render thread, under the pose editor's lock.
  void DrawTick(Who const* active);

  // Each frame on the game's thread, first: last frame's "seen through" ends (Apply says it again), the menu's
  // request is taken; the target's Held::Id, or -1 while the tick is off
  int StartFrame();
  // The target's head this frame (a head that isn't a rotation counts as not read)
  void Publish(Seen const& seen);
  // Its head couldn't be read this frame: the last eyes are kept a few frames, then the free camera's view
  void Missed(int id, char const* why);
  // It's gone, being let go or has no head: the tick goes off, with the reason in the menu and CT.log
  void Gone(int id, int why);

  // The camera's hook, between ApplyGameSpeed and WriteToGameCamera, with the free camera on (under its m_Mutex):
  // while ticked, camera.Transform is the eyes' view; the camera's Position / Rotation are held where they were while
  // no track plays and it doesn't orbit (moves made meanwhile show nowhere); the render view's near plane is raised
  // only when the wanted one is past the game's. followed: what the free camera follows (FOLLOW tab), its transform
  // this frame (CameraManager's m_AttachNow), null when it follows nothing: the hold is then kept in its frame, so the
  // shot goes along with it. True when the view is the eyes'.
  bool Apply(__int64 pRenderView, Camera& camera, bool trackPlaying, bool faithWholeBody, bool smoothAnimations,
    DirectX::XMFLOAT4X4 const* followed = nullptr);

  // That held pose's eyes were the view in the frame before (its Look at the camera is left out: it would chase
  // itself). Any thread.
  bool SeesThrough(int heldId);

  // The eyes were the view at the last Apply and the tick is still on (the camera's dolly zoom waits meanwhile: it
  // would go by the hidden free camera). Any thread.
  bool EyesAreTheView();
}
