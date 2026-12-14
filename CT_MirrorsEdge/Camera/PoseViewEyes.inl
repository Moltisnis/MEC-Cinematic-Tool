// GAME > Pose > See through its eyes (2026-12-01, PoseView.h): a held pose's head as the game draws it, read each
// frame at the camera hook after the held poses are handed (pose_editor::Update), for the camera later in the same
// hook (pose_view::Apply); and the tick under Who. Included whole inside PoseEditor.cpp's anonymous namespace, after
// PoseMotion.inl. Game thread / the menu, under g_Mutex.
//
// The head is read from its slot's world pose: what the game built this frame, so what it draws (it rebuilt the world
// pose before every hook, 1336 of 1336: Research_Faith_Size_2026-11-03.md). h.World isn't used: by then it holds the
// pose handed for the next frame (MakeHandedPose), so the view would lead the body by a frame.
// The head is the kinematics' (FindKinRig: the Head on top of the neck; every human rig has it). A rig without one
// (the bear mascot, the rat, drones, pigeons, crowd walkers) is refused: their bones' axes aren't a face's.
// (fp1, after the camera session's check: the Pose window closed by its X unticks it; its own bones dragged on the
// picture keep its eyes where they were; a head that isn't on its neck in the slot is a miss, judged by its length
// as taken and as handed.)

  // A held pose's bone in its slot now: its world entry (drawn this frame), its local one, and its parent's world
  // entry (parent -1: none read). SlotOf wants the caller's __try (nothing here needs unwinding).
  bool PoseViewReadBone(Held const& h, int bone, int parent, float* world, float* local, float* parentWorld)
  {
    __try
    {
      LiveSlot slot{};
      if (!SlotOf(h.Animatable, h.Manager, slot) || slot.Handle != h.Handle || slot.Bones != h.Bones || bone < 0 ||
          bone >= slot.Bones || parent >= slot.Bones)
        return false;
      memcpy(world, slot.World + (size_t)bone * FloatsPerBone, FloatsPerBone * sizeof(float));
      memcpy(local, slot.Local + (size_t)bone * FloatsPerBone, FloatsPerBone * sizeof(float));
      if (parent >= 0)
        memcpy(parentWorld, slot.World + (size_t)parent * FloatsPerBone, FloatsPerBone * sizeof(float));
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // Its own bones dragged on the picture now (DrawOverlay's drags of this held pose: a dot or an arrow, the Shift
  // depth drag and the wheel with it, a ring, its Look at point) with a mouse button still held: the drags go by the
  // view, so its eyes wait meanwhile (the camera session's S3: a dragged dot that carries the head ran away, the view
  // moving with it). The button is read too: a drag the overlay hasn't ended yet (the menu hidden mid-drag) doesn't
  // keep them waiting once it's let go.
  bool PoseViewDragged(int index)
  {
    bool dragged = ((g_Move.Pending || g_Move.On) && g_Move.Held == index) || (g_Drag.On && g_Drag.Held == index) ||
      (g_LookDrag.On && g_LookDrag.Held == index);
    return dragged && MouseButtonDown();
  }

  // Each frame, after the held poses are handed: the target's head to pose_view (or why there's none)
  void PoseViewEyes()
  {
    int id = pose_view::StartFrame();
    if (id < 0)
      return;
    Held* target = nullptr;
    for (int i = 0; i < MaxHeld && !target; ++i)
      if (g_Held[i].Used && g_Held[i].Id == id)
        target = &g_Held[i];
    if (!target)
    {
      // (let go and gone, its body gone, or Faith new after a respawn or a level load: KeepHeld let it go)
      pose_view::Gone(id, pose_view::Gone_Released);
      return;
    }
    Held& h = *target;
    if (h.Restoring)
    {
      pose_view::Gone(id, pose_view::Gone_LetGo);
      return;
    }
    // The Pose window closed by its X (DrawWindow: g_WindowOpen false; the menu hidden leaves it true): off, said in
    // CT.log and on the window's line when it's opened again (the camera session's S4: left on, the view stayed the
    // eyes and the camera's keys seemed dead, with nothing saying why)
    if (!g_WindowOpen)
    {
      pose_view::Gone(id, pose_view::Gone_WindowClosed);
      return;
    }
    int head = h.Kin.Head;
    if (head < 0 || head >= h.Bones)
    {
      pose_view::Gone(id, pose_view::Gone_NoHead);
      return;
    }
    pose_view::Seen seen{};
    int neck = h.Parents[head];
    float neckWorld[FloatsPerBone] = {};
    if (!PoseViewReadBone(h, head, neck, seen.Head, seen.HeadLocal, neckWorld))
    {
      pose_view::Missed(id, "its pose slot couldn't be read");
      return;
    }
    // (a head not on its neck: a slot not built yet, every bone at one place, or garbage; the camera session's nit).
    // Judged by its length as taken and as the pose hands it now (EditedLocal: a clip's or an Animation row's, with its
    // Move), so a head the pose moves on purpose stays the eyes (fp1's review: by the taken length alone, a head
    // Free-moved 0.2 m was refused).
    if (neck >= 0)
    {
      float const* taken = h.Base[head];
      float handed[FloatsPerBone];
      EditedLocal(h, head, handed);
      float takenLength = sqrtf(taken[0] * taken[0] + taken[1] * taken[1] + taken[2] * taken[2]);
      float handedLength = sqrtf(handed[0] * handed[0] + handed[1] * handed[1] + handed[2] * handed[2]);
      if (!pose_view_math::HeadOnNeck(seen.Head, neckWorld, takenLength, handedLength))
      {
        pose_view::Missed(id, "its head isn't on its neck in its pose slot (not built yet?)");
        return;
      }
    }
    seen.Id = h.Id;
    seen.Entity = h.Entity;
    seen.Label = h.Label;
    // (its eyes' middle and the face's way in its head's frame, as FaceNow has them; no eye bones: the generic ones)
    seen.Estimated = !h.Kin.FaceOk;
    memcpy(seen.FaceGaze, h.Kin.FaceOk ? h.Kin.FaceGaze : pose_view_math::GenericFaceGaze, sizeof(seen.FaceGaze));
    memcpy(seen.FaceMiddle, h.Kin.FaceOk ? h.Kin.FaceMiddle : pose_view_math::GenericFaceMiddle,
      sizeof(seen.FaceMiddle));
    seen.Faith = h.Kind == Kind_Faith;
    // (a replay records or plays, or another override is in: what's drawn, so what's read, is theirs)
    seen.Aside = h.Aside;
    seen.Refused = h.Refused;
    seen.LooksAtCamera = h.LookMode == Look_Camera;
    seen.HeadGlides = h.ReducedCount >= 0 && h.InReduced[head];
    seen.Dragged = PoseViewDragged((int)(&h - g_Held));
    pose_view::Publish(seen);
  }

  // The tick under Who, for the pose being edited (null: none)
  void PoseViewTick(Held* active)
  {
    pose_view::Who who{};
    if (active)
    {
      who.Id = active->Id;
      strncpy_s(who.Label, active->Label, _TRUNCATE);
      who.HasHead = active->Kin.Head >= 0 && active->Kin.Head < active->Bones;
    }
    pose_view::DrawTick(active ? &who : nullptr);
  }
