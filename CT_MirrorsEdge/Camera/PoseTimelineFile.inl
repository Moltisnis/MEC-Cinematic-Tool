// The Timeline file's posed characters, gathered and put on (included at PoseEditor.cpp's end, outside its namespace)

namespace
{
  // Something of its own on the Timeline: keyframes, an edited bone, an Animation or a Voices section
  bool HasTimelineWork(Held const& h)
  {
    if (!h.Keys.Channels.empty() || !h.Anim.Sections.empty() || !h.Voices.Sections.empty())
      return true;
    for (int n = 0; n < h.Count; ++n)
      if (IsEdited(h, (int)h.List[n]))
        return true;
    return false;
  }

  // A label as a keyframes file holds it (no space at either end)
  std::string FileLabelOf(char const* label)
  {
    std::string s = label;
    size_t first = s.find_first_not_of(" \t"), last = s.find_last_not_of(" \t");
    return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
  }
}

bool pose_editor::TimelineCharacters(std::vector<pose_keys::File>& out, bool quiet, std::vector<int>* ids)
{
  out.clear();
  if (ids)
    ids->clear();
  if (!Available())
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (int i = 0; i < MaxHeld; ++i)
  {
    Held const& h = g_Held[i];
    if (!h.Used || h.Restoring || !HasTimelineWork(h))
      continue;
    out.emplace_back();
    KeysFileOf(h, out.back(), quiet);
    if (ids)
      ids->push_back(h.Id);
  }
  return true;
}

int pose_editor::PutTimelineCharacters(std::vector<pose_keys::File> const& files, bool overOwn, std::string& said,
  std::vector<int>* ids)
{
  said.clear();
  if (ids)
    ids->assign(files.size(), 0);
  if (files.empty())
    return 0;
  std::string count = std::to_string(files.size()) + (files.size() == 1 ? " posed character" : " posed characters");
  char const* werent = files.size() == 1 ? " wasn't" : " weren't";
  if (!Available())
  {
    said = "; its " + count + werent + " loaded (GAME > Pose isn't available)";
    return 0;
  }
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (g_Drag.On || g_Move.On || g_Move.Pending)
  {
    said = "; its " + count + werent + " loaded: a bone was held (let go of it, then load again)";
    return 0;
  }
  // Each file's character: the same name and body, else the same body (one with nothing of its own first)
  std::vector<int> to(files.size(), -1);
  bool taken[MaxHeld] = {};
  auto canTake = [&](int i) { return g_Held[i].Used && !g_Held[i].Restoring && !taken[i]; };
  for (size_t f = 0; f < files.size(); ++f)
    for (int i = 0; i < MaxHeld && to[f] < 0; ++i)
      if (canTake(i) && FileLabelOf(g_Held[i].Label) == files[f].Label && files[f].Skeleton == g_Held[i].Asset)
      {
        to[f] = i;
        taken[i] = true;
      }
  for (int busyToo = 0; busyToo < 2; ++busyToo)
    for (size_t f = 0; f < files.size(); ++f)
      for (int i = 0; i < MaxHeld && to[f] < 0; ++i)
        if (canTake(i) && !files[f].Skeleton.empty() && files[f].Skeleton == g_Held[i].Asset &&
          (busyToo || !HasTimelineWork(g_Held[i])))
        {
          to[f] = i;
          taken[i] = true;
        }
  std::string put, own, missing;
  int putCount = 0;
  auto add = [](std::string& list, std::string const& name) { list += (list.empty() ? "" : ", ") + name; };
  for (size_t f = 0; f < files.size(); ++f)
  {
    std::string name = files[f].Label.empty() ? std::string("one with no name") : files[f].Label;
    if (to[f] < 0)
    {
      add(missing, name);
      continue;
    }
    Held& h = g_Held[to[f]];
    std::string label = FileLabelOf(h.Label);
    if (!overOwn && HasTimelineWork(h))
    {
      add(own, label);
      continue;
    }
    LoadKeysFile(h, files[f], "the Timeline's file", "a Timeline file");
    h.KeysFile.clear();   // (Save asks after a load: a loaded file isn't written over by mistake)
    ++putCount;
    if (ids)
      (*ids)[f] = h.Id;
    add(put, label == name ? label : label + " (" + name + "'s)");
  }
  if (!put.empty())
    said += "; posed characters: " + put + " (Undo: the Pose window's for their keyframes, the Timeline's for their "
      "rows)";
  if (!own.empty())
    said += "; kept their own: " + own + " (Load > Only the posed characters in the Timeline window puts the file's "
      "on them)";
  if (!missing.empty())
    said += "; not posed now: " + missing + " (pose them, then Load > Only the posed characters in the Timeline window)";
  util::log::Write("Pose: a Timeline file's %d characters: put on %s; kept their own %s; not posed %s",
    (int)files.size(), put.empty() ? "none" : put.c_str(), own.empty() ? "none" : own.c_str(), missing.empty() ?
    "none" : missing.c_str());
  return putCount;
}
