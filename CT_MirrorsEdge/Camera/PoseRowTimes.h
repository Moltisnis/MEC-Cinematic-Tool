#pragma once
// Where a posed character's keyframes on their clip's clock fall on the camera track's time while the clip plays on
// it (pose_editor::TimelineRows): clip time = its TrackStart + track time x its Speed (PoseEditor.cpp's AdvanceClip),
// keys time = their Start + clip time x their Speed (pose_keys::Advance), each wrapped into 0 - its length while it
// loops, else held at its ends
#include <algorithm>
#include <cmath>
#include <vector>

namespace pose_rows
{
  // The clip's run on the track (start: where its time is 0 going forwards, its length going backwards; period: > 0
  // while it loops, a run every period) and the keys' times in it (track s from the run's start, sorted; past most an
  // even share of them). False: a speed 0 (or not a number), a length not above 0: nothing moves, no row.
  inline bool KeysThroughClip(double clipTrackStart, double clipSpeed, double clipLength, bool clipLoop,
    double keysStart, double keysSpeed, double keysLength, bool keysLoop, std::vector<double> const& keyTimes,
    size_t most, double& start, double& length, double& period, std::vector<double>& offsets)
  {
    offsets.clear();
    if (!std::isfinite(clipSpeed) || std::fabs(clipSpeed) <= 1e-6 || !std::isfinite(keysSpeed) ||
      std::fabs(keysSpeed) <= 1e-6 || !std::isfinite(clipLength) || !(clipLength > 0.0) ||
      !std::isfinite(keysLength) || !(keysLength > 0.0) || !std::isfinite(clipTrackStart) || !std::isfinite(keysStart))
      return false;
    length = clipLength / std::fabs(clipSpeed);
    period = clipLoop ? length : 0.0;
    start = clipSpeed > 0.0 ? -clipTrackStart / clipSpeed : (clipTrackStart - clipLength) / -clipSpeed;
    // (a key k where the keys' time comes to it: Start + clip time x Speed = k + laps x their length, a lap at a time
    // while they loop, the clip's time within 0 - its length; a key past their length is never reached)
    double lo = (std::min)(0.0, keysSpeed * clipLength), hi = (std::max)(0.0, keysSpeed * clipLength);
    double first = keysLoop ? std::ceil((lo + keysStart - keysLength) / keysLength) : 0.0;
    double last = keysLoop ? std::floor((hi + keysStart) / keysLength) : 0.0;
    double keys = (double)keyTimes.size(), total = (last - first + 1.0) * keys;
    if (keyTimes.empty() || most == 0 || !std::isfinite(total) || total < 1.0)
      return true;
    // (the passes in the run, key by key: the laps that bring it within lo - hi of their Start)
    double inRun = 0.0;
    for (double k : keyTimes)
    {
      if (!(k >= 0.0 && k <= keysLength))
        continue;
      double from = std::ceil((lo + keysStart - k) / keysLength), to = std::floor((hi + keysStart - k) / keysLength);
      if (!keysLoop)
        from = (std::max)(from, 0.0), to = (std::min)(to, 0.0);
      inRun += (std::max)(0.0, to - from + 1.0);
    }
    double stride = (std::max)(1.0, std::ceil(inRun / (double)most));
    for (double e = 0.0; e < total; e += stride)
    {
      double k = keyTimes[(size_t)std::fmod(e, keys)];
      if (!(k >= 0.0 && k <= keysLength))
        continue;
      double clip = (k + (first + std::floor(e / keys)) * keysLength - keysStart) / keysSpeed;
      if (clip >= 0.0 && clip <= clipLength)
        offsets.push_back(clipSpeed > 0.0 ? clip / clipSpeed : (clipLength - clip) / -clipSpeed);
    }
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end(), [](double a, double b) { return b - a <= 1e-9; }),
      offsets.end());
    if (offsets.size() > most)
    {
      std::vector<double> kept;
      for (size_t i = 0; i < most; ++i)
        kept.push_back(offsets[i * offsets.size() / most]);
      offsets.swap(kept);
    }
    return true;
  }
}
