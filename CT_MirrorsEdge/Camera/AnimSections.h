#pragma once

// The Timeline's Animation rows (2026-12-01, Sequencer 2c.1; the user: "add a animation tab under posed models so
// they can crossfade animations play different animations under the same timeline", "just like in unreal engine 5
// sequence player"): the sections of clips on a posed character's row, in the camera track's time, as UE5's Animation
// track has them (Epic's docs, read 2026-12-01: cinematic-animation-track-in-unreal-engine and
// motion-blending-tools-in-unreal-engine): a section plays its clip from a start offset to an end offset at a play
// rate, forwards or reversed, looping when it lasts longer than one run; two sections overlapping on the row blend
// over the overlap (an automatic ease out of the first and ease in of the second); a section's eases can be set by
// hand, and its weight blends it with what's under it.
//
// Pure math, no game code: a section's clip time at a track time, the weights of the sections and of what's under
// them, the mix of parent-local bones, and the edits the Timeline makes (split, auto size, trims, the play rate by
// an edge). PoseAnimTrack.inl uses it on held poses; the offline tests use it as it is.
#include <cmath>
#include <vector>

namespace anim_sections
{
  // An ease's shape. Each is symmetric (At(x) + At(1 - x) == 1), so a crossfade's ease out and ease in, over the same
  // time with the same shape, sum to 1 all through it
  enum Shape { ShapeLinear = 0, ShapeSmooth = 1, ShapeSine = 2, ShapeCount = 3 };
  // After a section's end: its last frame held (under what comes after it, until another section ends), or the pose
  // taken (UE5's When Finished: Keep State / Restore State)
  enum Finish { FinishHold = 0, FinishPose = 1, FinishCount = 2 };

  const double MinLength = 0.01;        // a section's shortest (track s)
  const double MaxTime = 1.0e6;         // |Start|, Length and the eases at most (track s)
  const double MinRate = 0.01, MaxRate = 100.0;
  const double MinSpan = 0.001;         // a run's shortest (clip s), for a clip that has a length

  struct Section
  {
    double Start = 0.0;          // track s where it begins
    double Length = 1.0;         // track s it lasts
    double ClipFrom = 0.0;       // the start offset: clip s where each run begins
    double ClipTo = 0.0;         // the end offset: clip s where each run ends (ClipFrom to the clip's length)
    double Phase = 0.0;          // the first run starts this far into a run (clip s, from 0 to below the run's span;
                                 // UE5's First Loop Start offset; a split's second part starts where the first ended)
    double Rate = 1.0;           // clip s per track s
    bool Reverse = false;        // each run from ClipTo back to ClipFrom
    double Weight = 1.0;         // 0 - 1
    bool AutoEaseIn = true;      // ease in over the overlap with the section before it (none: 0)
    bool AutoEaseOut = true;     // ease out over the overlap with the section after it (none: 0)
    double EaseIn = 0.0, EaseOut = 0.0;   // track s, when not Auto
    int EaseShape = ShapeSmooth; // its ease in's and ease out's (in a crossfade, the one before it eases out with this)
    int Finished = FinishHold;
  };

  inline double End(Section const& s)
  {
    return s.Start + s.Length;
  }

  inline double Span(Section const& s)
  {
    return s.ClipTo - s.ClipFrom;
  }

  // The track s one run lasts (0: a clip with no length, a still frame)
  inline double RunLength(Section const& s)
  {
    double span = Span(s);
    return span > 0.0 && s.Rate > 0.0 ? span / s.Rate : 0.0;
  }

  // Before in the row's order: starts first, or at the same time and earlier in the row
  inline bool Before(std::vector<Section> const& s, size_t a, size_t b)
  {
    return s[a].Start < s[b].Start || (s[a].Start == s[b].Start && a < b);
  }

  inline double Clamp(double v, double lo, double hi)
  {
    return v < lo ? lo : (v > hi ? hi : v);
  }

  // Every number made one a section can take, on a clip clipLength s long (a field that isn't finite: its default)
  inline void Sanitize(Section& s, double clipLength)
  {
    Section d;
    if (!std::isfinite(clipLength) || clipLength < 0.0)
      clipLength = 0.0;
    auto finite = [](double& v, double fallback)
    {
      if (!std::isfinite(v))
        v = fallback;
    };
    finite(s.Start, d.Start);
    finite(s.Length, d.Length);
    finite(s.ClipFrom, 0.0);
    finite(s.ClipTo, clipLength);
    finite(s.Phase, 0.0);
    finite(s.Rate, d.Rate);
    finite(s.Weight, d.Weight);
    finite(s.EaseIn, 0.0);
    finite(s.EaseOut, 0.0);
    s.Start = Clamp(s.Start, -MaxTime, MaxTime);
    s.Length = Clamp(s.Length, MinLength, MaxTime);
    s.ClipFrom = Clamp(s.ClipFrom, 0.0, clipLength);
    s.ClipTo = Clamp(s.ClipTo, s.ClipFrom, clipLength);
    if (clipLength > 0.0 && s.ClipTo - s.ClipFrom < MinSpan)
    {
      // (a run keeps a little of the clip: from the end offset back, or from the start offset on)
      double span = MinSpan < clipLength ? MinSpan : clipLength;
      if (s.ClipFrom + span <= clipLength)
        s.ClipTo = s.ClipFrom + span;
      else
      {
        s.ClipFrom = clipLength - span;
        s.ClipTo = clipLength;
      }
    }
    double span = Span(s);
    s.Phase = span > 0.0 ? Clamp(s.Phase, 0.0, span) : 0.0;
    if (span > 0.0 && s.Phase >= span)
      s.Phase = 0.0;
    s.Rate = Clamp(s.Rate, MinRate, MaxRate);
    s.Weight = Clamp(s.Weight, 0.0, 1.0);
    // (an ease within its section: a trim that shortens it shortens a longer ease too)
    s.EaseIn = Clamp(s.EaseIn, 0.0, s.Length);
    s.EaseOut = Clamp(s.EaseOut, 0.0, s.Length);
    if (s.EaseShape < 0 || s.EaseShape >= ShapeCount)
      s.EaseShape = d.EaseShape;
    if (s.Finished < 0 || s.Finished >= FinishCount)
      s.Finished = d.Finished;
  }

  // How far into its run (clip s, 0 to the span) the section is u track s after its start (u within 0 - Length). At
  // its end exactly on a run's end: that run's last frame, not the next one's first
  inline double RunAt(Section const& s, double u)
  {
    double span = Span(s);
    if (!(span > 0.0))
      return 0.0;
    double p = s.Phase + u * s.Rate;
    double f = std::fmod(p, span);
    if (f < 0.0)
      f += span;
    if (u >= s.Length && p > 0.0 && f <= span * 1e-9)
      f = span;
    return f > span ? span : f;
  }

  // The clip s it shows at track time t (before its start: its first frame; after its end: its last)
  inline double ClipTimeAt(Section const& s, double t)
  {
    double u = Clamp(t - s.Start, 0.0, s.Length);
    double f = RunAt(s, u);
    return s.Reverse ? s.ClipTo - f : s.ClipFrom + f;
  }

  // The track times from from to to where a run ends inside it (where it loops: UE5's notches), in order, at most max
  // of them; none for a still frame
  inline void LoopsIn(Section const& s, double from, double to, std::vector<double>& out, size_t max)
  {
    out.clear();
    double span = Span(s);
    if (!(span > 0.0) || !(s.Rate > 0.0) || !std::isfinite(from) || !std::isfinite(to))
      return;
    // (the first run's end at or after from: run k ends at u = (k x span - Phase) / Rate, k from 1)
    double k = std::floor(((from - s.Start) * s.Rate + s.Phase) / span);
    if (!(k >= 1.0))
      k = 1.0;
    for (; out.size() < max; k += 1.0)
    {
      double u = (k * span - s.Phase) / s.Rate;
      double at = s.Start + u;
      if (!(u < s.Length) || at > to)
        break;
      if (u > 0.0 && at >= from)
        out.push_back(at);
    }
  }

  // The shape's value at x (0 - 1)
  inline double ShapeAt(int shape, double x)
  {
    x = Clamp(x, 0.0, 1.0);
    if (shape == ShapeSmooth)
      return x * x * (3.0 - 2.0 * x);
    if (shape == ShapeSine)
      return 0.5 - 0.5 * std::cos(x * 3.14159265358979323846);
    return x;
  }

  // A section's eases as they play: set by hand, or (Auto) the overlap with the section before / after it
  struct Ease
  {
    double In = 0.0, Out = 0.0;   // track s
    int InShape = ShapeSmooth, OutShape = ShapeSmooth;
  };

  // a before b by more than rounding (a start or an end a bit off another's after a trim or a snap counts as on it)
  inline bool WellBefore(double a, double b)
  {
    return b - a > 1e-9 * (1.0 + std::fabs(b));
  }

  // The automatic eases: j before k on the row, k starting inside j and ending at or after j's end: they overlap from
  // k's start to j's end, and that's a crossfade: k eases in over it (its Auto ease in), j eases out over it (its Auto
  // ease out) with k's shape, so the two sum to the pair's weights there. The longest such overlap of each. A section
  // wholly inside another isn't a crossfade: no automatic ease (they mix by their weights).
  inline void Eases(std::vector<Section> const& s, std::vector<Ease>& out)
  {
    size_t n = s.size();
    out.assign(n, Ease());
    // (on the stack for a row's 64: no allocation each frame; the second review of 2c.1.1)
    double inLocal[64], outLocal[64];
    int shapeLocal[64];
    std::vector<double> inMore, outMore;
    std::vector<int> shapeMore;
    double* autoIn = inLocal;
    double* autoOut = outLocal;
    int* outShape = shapeLocal;
    if (n > 64)
    {
      inMore.resize(n);
      outMore.resize(n);
      shapeMore.resize(n);
      autoIn = inMore.data();
      autoOut = outMore.data();
      outShape = shapeMore.data();
    }
    for (size_t i = 0; i < n; ++i)
    {
      autoIn[i] = autoOut[i] = 0.0;
      outShape[i] = -1;
    }
    for (size_t j = 0; j < n; ++j)
      for (size_t k = 0; k < n; ++k)
      {
        if (j == k || !Before(s, j, k))
          continue;
        double endJ = End(s[j]);
        if (!WellBefore(s[k].Start, endJ) || WellBefore(End(s[k]), endJ))
          continue;
        double overlap = endJ - s[k].Start;
        if (overlap > autoIn[k])
          autoIn[k] = overlap;
        if (overlap > autoOut[j])
        {
          autoOut[j] = overlap;
          outShape[j] = s[k].EaseShape;
        }
      }
    for (size_t i = 0; i < n; ++i)
    {
      Ease& e = out[i];
      e.InShape = e.OutShape = s[i].EaseShape;
      e.In = s[i].AutoEaseIn ? autoIn[i] : s[i].EaseIn;
      e.Out = s[i].AutoEaseOut ? autoOut[i] : s[i].EaseOut;
      if (s[i].AutoEaseOut && outShape[i] >= 0)
        e.OutShape = outShape[i];
    }
  }

  // A section's weight at track t, within its time (Start to End): its Weight, times its ease in's value, times its
  // ease out's
  inline double WeightAt(Section const& s, Ease const& e, double t)
  {
    double w = s.Weight;
    if (e.In > 0.0)
      w *= ShapeAt(e.InShape, (t - s.Start) / e.In);
    if (e.Out > 0.0)
      w *= ShapeAt(e.OutShape, (End(s) - t) / e.Out);
    return w;
  }

  // What the row shows at a track time: sections at their clip times with weights, and the pose taken's weight; all
  // the weights sum to 1
  struct Part
  {
    int Index = -1;        // the section
    double ClipTime = 0.0;
    double Weight = 0.0;
    bool Held = false;     // its last frame, held after its end (under what plays), not playing
  };
  struct Mix
  {
    std::vector<Part> Parts;
    double BaseWeight = 1.0;   // the pose taken's
    int Held = -1;             // the heaviest held part's section (its index), else -1
  };

  // (the row's order of ending: a ended before b, or at the same time, within rounding, and earlier in the row)
  inline bool EndsBefore(std::vector<Section> const& s, size_t a, size_t b)
  {
    double ea = End(s[a]), eb = End(s[b]);
    return WellBefore(ea, eb) || (!WellBefore(eb, ea) && Before(s, a, b));
  }

  // What's under the sections playing at t (2c.1.1; the camera session's check of 2c.1: only the section that ended
  // last was looked at, so a section easing out over an earlier one's held frame ended on the pose taken, a jump): the
  // sections ended by then (End at or before t, within rounding), in the order they ended, each changing what's under:
  //   - one of Weight 0, or easing out as it played: as it was (it faded to it);
  //   - one holding its last frame (Hold): that frame at its Weight over what was under it (the rest of it);
  //   - one going back (When finished: the pose): the pose taken.
  // Before any ended: the pose taken. Its held frames appended to parts (Held, the weights they show at when nothing
  // plays), the pose taken's weight in base: they sum to 1. A held frame under MinHeld goes to the pose taken (the
  // review of 2c.1.1: a chain of lighter holds kept every one, each a clip pose made each frame, down to 1e-20).
  const double MinHeld = 1e-4;
  inline void UnderAt(std::vector<Section> const& s, std::vector<Ease> const& eases, double t, std::vector<Part>& parts,
    double& base)
  {
    size_t first = parts.size();
    base = 1.0;
    // (the ended ones that change it, in the order they ended: an insertion; on the stack for a row's 64, the
    // review of 2c.1.1: no allocation each frame)
    int local[64];
    std::vector<int> more;
    int* order = local;
    if (s.size() > 64)
    {
      more.resize(s.size());
      order = more.data();
    }
    size_t count = 0;
    for (size_t i = 0; i < s.size(); ++i)
    {
      if (WellBefore(t, End(s[i])) || !(s[i].Weight > 0.0) || eases[i].Out > 0.0)
        continue;
      size_t at = count++;
      while (at > 0 && EndsBefore(s, i, (size_t)order[at - 1]))
      {
        order[at] = order[at - 1];
        --at;
      }
      order[at] = (int)i;
    }
    for (size_t n = 0; n < count; ++n)
    {
      int i = order[n];
      Section const& x = s[(size_t)i];
      if (x.Finished != FinishHold)
      {
        parts.resize(first);
        base = 1.0;
        continue;
      }
      double keep = 1.0 - x.Weight;
      if (keep > 0.0)
      {
        for (size_t k = first; k < parts.size(); ++k)
          parts[k].Weight *= keep;
        base *= keep;
      }
      else
      {
        parts.resize(first);
        base = 0.0;
      }
      Part p;
      p.Index = i;
      p.ClipTime = ClipTimeAt(x, End(x));
      p.Weight = x.Weight;
      p.Held = true;
      parts.push_back(p);
    }
    // (one under MinHeld: the pose taken's)
    size_t kept = first;
    for (size_t k = first; k < parts.size(); ++k)
      if (parts[k].Weight >= MinHeld)
        parts[kept++] = parts[k];
      else
        base += parts[k].Weight;
    parts.resize(kept);
  }

  // The sections playing at t (Start <= t < End, within rounding) by their weights. Their weights summing to 1 or more
  // (within 1e-9): those, made to sum to 1. Less: the rest goes to what's under them (UnderAt), each held frame and the
  // pose taken at its share of it. Nothing playing: what's under.
  inline void Evaluate(std::vector<Section> const& s, std::vector<Ease> const& eases, double t, Mix& out)
  {
    out.Parts.clear();
    out.BaseWeight = 0.0;
    out.Held = -1;
    double total = 0.0;
    // (one easing out plays to its exact end: its ease runs there, and UnderAt passes it over)
    for (size_t i = 0; i < s.size(); ++i)
      if (!WellBefore(t, s[i].Start) && (eases[i].Out > 0.0 ? t < End(s[i]) : WellBefore(t, End(s[i]))))
      {
        double w = WeightAt(s[i], eases[i], t);
        if (w > 0.0)
        {
          Part p;
          p.Index = (int)i;
          p.ClipTime = ClipTimeAt(s[i], t);
          p.Weight = w;
          out.Parts.push_back(p);
          total += w;
        }
      }
    // (a crossfade's two sum to 1 but for rounding: nothing under them shows; the camera session's check of 2c.1)
    if (total >= 1.0 - 1e-9)
    {
      for (Part& p : out.Parts)
        p.Weight /= total;
      return;
    }
    double rest = 1.0 - total;
    size_t first = out.Parts.size();
    double base = 1.0;
    UnderAt(s, eases, t, out.Parts, base);
    double heaviest = 0.0;
    for (size_t k = first; k < out.Parts.size(); ++k)
    {
      out.Parts[k].Weight *= rest;
      if (out.Parts[k].Weight > heaviest)
      {
        heaviest = out.Parts[k].Weight;
        out.Held = out.Parts[k].Index;
      }
    }
    out.BaseWeight = rest * base;
  }

  // One bone's local (8 floats: x, y, z, the 4th (1), then its turn x, y, z, w) from count poses by their weights
  // (summing to 1): the first 4 floats by their weights; the turns summed heaviest first (on a tie, in the order
  // given), each on the side of the sum so far (q and -q are the same turn), and normalized. (2c.1.1; the camera
  // session's check of 2c.1: each on the heaviest's side jumped as soon as the heaviest changed among 3 turns spread
  // over 180 degrees.) It still jumps where the sum so far is 180 degrees of turn from the next pose (their dot
  // crosses 0): 3 turns at -91, 0, +91 degrees crossfading at Weight 0.8 over the middle one, at the midpoint (the
  // review of 2c.1.1). All weights 0 or less: the first pose's. Given heaviest first, the order costs nothing more.
  inline void MixBone(float const* const* poses, double const* weights, int count, float* out)
  {
    if (count <= 0)
      return;
    int local[128];
    std::vector<int> more;
    int* order = local;
    if (count > 128)
    {
      more.resize((size_t)count);
      order = more.data();
    }
    int n = 0;
    for (int k = 0; k < count; ++k)
    {
      if (!(weights[k] > 0.0))
        continue;
      int at = n;
      while (at > 0 && weights[order[at - 1]] < weights[k])
      {
        order[at] = order[at - 1];
        --at;
      }
      order[at] = k;
      ++n;
    }
    if (n == 0)
    {
      for (int c = 0; c < 8; ++c)
        out[c] = poses[0][c];
      return;
    }
    double t[4] = { 0.0, 0.0, 0.0, 0.0 }, q[4] = { 0.0, 0.0, 0.0, 0.0 };
    for (int j = 0; j < n; ++j)
    {
      double w = weights[order[j]];
      float const* p = poses[order[j]];
      for (int c = 0; c < 4; ++c)
        t[c] += w * (double)p[c];
      double dot = 0.0;
      for (int c = 0; c < 4; ++c)
        dot += q[c] * (double)p[4 + c];
      double side = dot < 0.0 ? -w : w;
      for (int c = 0; c < 4; ++c)
        q[c] += side * (double)p[4 + c];
    }
    float const* ref = poses[order[0]] + 4;
    double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int c = 0; c < 4; ++c)
    {
      out[c] = (float)t[c];
      out[4 + c] = length > 1e-12 ? (float)(q[c] / length) : ref[c];
    }
  }

  // ---- The Timeline's edits (each, given a section Sanitize keeps as it is, leaves one it keeps as it is: its start
  // and length within MaxTime, its eases within it; the camera session's check of 2c.1 found the rate edits and the
  // end's didn't, 2c.1.1)

  // (its eases within its length, as Sanitize has them)
  inline void KeepEases(Section& s)
  {
    s.EaseIn = Clamp(s.EaseIn, 0.0, s.Length);
    s.EaseOut = Clamp(s.EaseOut, 0.0, s.Length);
  }

  // Split at t: the part before t and the part after it, the second's first run where the first part ended; no ease at
  // the cut (the first part's ease out and the second's ease in Auto: none unless another section overlaps there). The
  // first part ends as the whole did (When finished), unless what's under the second part can show: its Weight below
  // 1, or an ease out as it plays (outPlayed: Eases' Out; below 0, its own set one: a crossfade into a section whose
  // weight with it sums under 1 shows what's under too; the second review of 2c.1): then back to the pose. That keeps
  // the look only where the pose taken is all that's under it there (SplitCheck says where). False when either part
  // would be shorter than MinLength.
  inline bool Split(Section const& s, double t, Section& before, Section& after, double outPlayed = -1.0)
  {
    if (!(t - s.Start >= MinLength) || !(End(s) - t >= MinLength))
      return false;
    before = s;
    after = s;
    before.Length = t - s.Start;
    // (the second part where the first ends, to the last bit; its end the whole's, or a bit before where rounding
    // can't reach it)
    after.Start = End(before);
    after.Length = End(s) - after.Start;
    for (int k = 0; k < 4 && End(after) > End(s); ++k)
      after.Length = std::nextafter(after.Length, 0.0);
    if (!(after.Length >= MinLength))
      return false;
    double span = Span(s);
    if (span > 0.0)
    {
      double f = std::fmod(s.Phase + before.Length * s.Rate, span);
      if (f < 0.0)
        f += span;
      after.Phase = f < span ? f : 0.0;
    }
    before.AutoEaseOut = true;
    before.EaseOut = 0.0;
    double easedOut = outPlayed >= 0.0 ? outPlayed : (!s.AutoEaseOut ? s.EaseOut : 0.0);
    before.Finished = s.Weight < 1.0 || easedOut > 0.0 ? FinishPose : s.Finished;
    after.AutoEaseIn = true;
    after.EaseIn = 0.0;
    // (an ease no longer than its part, as Sanitize has it)
    KeepEases(before);
    KeepEases(after);
    return true;
  }

  // Where splitting section i of a row at t keeps what the row shows, or why not
  enum SplitWhy
  {
    SplitOk = 0,
    SplitOutside = 1,      // not inside it (each part MinLength at least)
    SplitInEase = 2,       // in its ease in or ease out (as played)
    SplitByOther = 3,      // another section of the row starts, plays or ends there
    SplitUnderShows = 4,   // what's under it can show (Weight below 1, or an ease out) and isn't the pose taken there
    SplitWhyCount = 5
  };

  // t inside it, where its own weight is flat (past its ease in, before its ease out: eases as played, Eases), no other
  // section of the row starting, playing or ending there (a cut inside a crossfade, or by another section, would change
  // the pairs), and (2c.1.1; the camera session's check of 2c.1) where what's under it can show (UnderAt): the first
  // part's end changes what's under from t on: its frame held, or the pose taken, so it has to be the pose taken there
  // already (Split sends the first part back to the pose then). A Weight-0 one changes nothing under.
  inline int SplitCheck(std::vector<Section> const& s, std::vector<Ease> const& e, size_t i, double t)
  {
    if (i >= s.size() || i >= e.size())
      return SplitOutside;
    Section before, after;
    if (!Split(s[i], t, before, after, e[i].Out))
      return SplitOutside;
    if (t < s[i].Start + e[i].In || t > End(s[i]) - e[i].Out)
      return SplitInEase;
    for (size_t k = 0; k < s.size(); ++k)
      if (k != i && s[k].Start <= t && t <= End(s[k]))
        return SplitByOther;
    if (s[i].Weight > 0.0 && (s[i].Weight < 1.0 || e[i].Out > 0.0))
    {
      std::vector<Part> under;
      double base = 1.0;
      UnderAt(s, e, t, under, base);
      if (!under.empty())
        return SplitUnderShows;
    }
    return SplitOk;
  }

  inline bool SplitKeepsLook(std::vector<Section> const& s, std::vector<Ease> const& e, size_t i, double t)
  {
    return SplitCheck(s, e, i, t) == SplitOk;
  }

  // One run of its clip from where its first run starts (UE5's Auto Size); a still frame keeps its length
  inline void AutoSize(Section& s)
  {
    double span = Span(s);
    if (span > 0.0 && s.Rate > 0.0)
      s.Length = Clamp((span - s.Phase) / s.Rate, MinLength, MaxTime);
    KeepEases(s);
  }

  // (2c.1.1; the camera session's check of 2c.1) how far a start may move with the end staying: the start within
  // MaxTime of 0, the length from MinLength to MaxTime. Clamped before anything else is worked out from it (Sanitize
  // clamping each on its own afterwards moved the end)
  inline double StartMove(Section const& s, double d)
  {
    double end = End(s);
    double lo = (std::fmax)(-MaxTime - s.Start, end - MaxTime - s.Start);
    double hi = (std::fmin)(s.Length - MinLength, MaxTime - s.Start);
    if (!(lo <= 0.0))
      lo = 0.0;
    if (!(hi >= 0.0))
      hi = 0.0;
    return Clamp(d, lo, hi);
  }

  // Its start dragged to start, its end where it was: the start offset moves with it (the end offset, reversed), as
  // UE5's left edge does: what plays at the new start is what played there. Kept within the clip (clipLength s), a run
  // of at least MinSpan longer than Phase, and MinLength long.
  inline void TrimStart(Section& s, double clipLength, double start)
  {
    if (!std::isfinite(start))
      return;
    double end = End(s);
    double d = StartMove(s, start - s.Start);
    double span = Span(s);
    if (span > 0.0)
    {
      // (the run's start may move on until the run is MinSpan longer than Phase, and back to the clip's start / end)
      double most = (span - s.Phase - MinSpan) / s.Rate;
      double least = -(s.Reverse ? clipLength - s.ClipTo : s.ClipFrom) / s.Rate;
      d = (std::fmin)(d, (std::fmax)(most, 0.0));
      d = (std::fmax)(d, (std::fmin)(least, 0.0));
      if (s.Reverse)
        s.ClipTo -= d * s.Rate;
      else
        s.ClipFrom += d * s.Rate;
    }
    s.Start = d == start - s.Start ? start : s.Start + d;
    s.Length = end - s.Start;
    Sanitize(s, clipLength);
  }

  // Its start dragged to start with Shift (UE5's First Loop Start offset): only where its first run starts moves
  // (Phase, wrapped within a run), so every run after the first stays whole and what plays at any time stays where it
  // was; past a notch too, either way. MinLength kept. A still frame: as TrimStart.
  inline void TrimFirstLoop(Section& s, double clipLength, double start)
  {
    if (!std::isfinite(start))
      return;
    double span = Span(s);
    if (!(span > 0.0))
    {
      TrimStart(s, clipLength, start);
      return;
    }
    double end = End(s);
    double d = StartMove(s, start - s.Start);
    double f = std::fmod(s.Phase + d * s.Rate, span);
    if (f < 0.0)
      f += span;
    s.Phase = f < span ? f : 0.0;
    s.Start = d == start - s.Start ? start : s.Start + d;
    s.Length = end - s.Start;
    Sanitize(s, clipLength);
  }

  // Its end dragged to end: shorter, or longer (past its run's end it loops, UE5's right edge)
  inline void TrimEnd(Section& s, double end)
  {
    if (!std::isfinite(end))
      return;
    s.Length = Clamp(end - s.Start, MinLength, MaxTime);
    KeepEases(s);
  }

  // An edge dragged with Ctrl (UE5): the play rate changes so the same part of the clip fills the new length; the
  // other edge stays. Within MinRate - MaxRate (the length then as the rate gives it, within its bounds).
  inline void RateByEnd(Section& s, double end)
  {
    if (!std::isfinite(end))
      return;
    double length = Clamp(end - s.Start, MinLength, MaxTime);
    double clip = s.Length * s.Rate;   // the clip s it plays
    double rate = Clamp(clip / length, MinRate, MaxRate);
    s.Rate = rate;
    s.Length = Clamp(clip / rate, MinLength, MaxTime);
    KeepEases(s);
  }

  // (2c.1.1; the camera session's check of 2c.1: the start within MaxTime of 0 as well, the end staying)
  inline void RateByStart(Section& s, double start)
  {
    if (!std::isfinite(start))
      return;
    double end = End(s);
    double lo = (std::fmax)(MinLength, end - MaxTime), hi = (std::fmin)(MaxTime, end + MaxTime);
    if (!(hi >= lo))
      return;
    double length = Clamp(end - start, lo, hi);
    double clip = s.Length * s.Rate;
    double rate = Clamp(clip / length, MinRate, MaxRate);
    s.Rate = rate;
    s.Length = Clamp(clip / rate, lo, hi);
    s.Start = Clamp(end - s.Length, -MaxTime, MaxTime);
    s.Length = Clamp(end - s.Start, MinLength, MaxTime);
    KeepEases(s);
  }

  // An ease's length set by hand (its corner dragged): Auto off, within the section
  inline void SetEaseIn(Section& s, double length)
  {
    if (!std::isfinite(length))
      return;
    s.AutoEaseIn = false;
    s.EaseIn = Clamp(length, 0.0, s.Length);
  }

  inline void SetEaseOut(Section& s, double length)
  {
    if (!std::isfinite(length))
      return;
    s.AutoEaseOut = false;
    s.EaseOut = Clamp(length, 0.0, s.Length);
  }
}
