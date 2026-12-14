// GameAnimsHelper: the end of a reading (the DOF map, names and roles, controller -> animation, rows). See Rows.h.
#include "Rows.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>

namespace rows
{
  namespace gaf = game_anims_format;

  namespace detail
  {
    std::map<uint16_t, std::string>* DofMapForTests = nullptr;
  }

  namespace
  {
    const uint32_t MainBit = 0x80000u;     // an animation id with bit 19: in the main bank (design 4.6)
    const uint16_t NoBank = 0xFFFFu;

    std::string Fmt(char const* fmt, ...)
    {
      char buf[1024];
      va_list a;
      va_start(a, fmt);
      int n = vsnprintf(buf, sizeof buf, fmt, a);
      va_end(a);
      if (n < 0)
        return std::string();
      return std::string(buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
    }

    bool EndsWith(std::string const& s, char const* tail)
    {
      const size_t n = strlen(tail);
      return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
    }

    bool StartsWith(std::string const& s, char const* head)
    {
      const size_t n = strlen(head);
      return s.size() >= n && s.compare(0, n, head) == 0;
    }

    void Candidate(DofMap& m, uint16_t id, std::string const& name)
    {
      ++m.Candidates;
      auto c = m.Conflicts.find(id);
      if (c != m.Conflicts.end())
      {
        c->second.insert(name);
        return;
      }
      auto it = m.Names.find(id);
      if (it == m.Names.end())
      {
        m.Names.emplace(id, name);
        return;
      }
      if (it->second != name)
      {
        std::set<std::string>& both = m.Conflicts[id];
        both.insert(it->second);
        both.insert(name);
        m.Names.erase(it);
      }
    }

    // An animation's channels named once (when the first row that plays it is made): its list in the index, counts.
    struct Named
    {
      bool Done = false, Failed = false;
      std::string Why;
      uint32_t ListStart = 0;
      uint16_t ListCount = 0;
      uint32_t Turns = 0, MovingTurns = 0, Moves = 0, MovingMoves = 0, NotPlayed = 0, Unnamed = 0, UnnamedQuats = 0;
      uint32_t Moving = 0, Travels = 0;
    };

    uint16_t Clamp16(uint32_t v) { return v > 0xFFFFu ? (uint16_t)0xFFFFu : (uint16_t)v; }
  }

  std::string JointOf(std::string const& slot)
  {
    if (EndsWith(slot, ".q") || EndsWith(slot, ".t"))
      return slot.substr(0, slot.size() - 2);
    return slot;
  }

  void AddRigs(Bank const& b, DofMap& m)
  {
    for (Rig const& r : b.Rigs)
    {
      ++m.Rigs;
      const uint32_t ids = (uint32_t)r.DofIds.size();
      for (size_t k = 0; k < r.Sets.size(); ++k)
      {
        const uint32_t start = k < r.SetStarts.size() ? r.SetStarts[k] : 65535u;
        if (start == 65535u)
        {
          ++m.EmptySets;
          continue;
        }
        uint32_t end = ids;
        for (size_t n = k + 1; n < r.SetStarts.size(); ++n)
          if (r.SetStarts[n] != 65535u)
          {
            end = r.SetStarts[n];
            break;
          }
        if (end > ids)
          end = ids;
        auto layout = b.Layouts.find(r.Sets[k]);
        for (uint32_t j = 0; start + j < end; ++j)
        {
          const uint16_t id = r.DofIds[start + j];
          if (id == 65535u)
          {
            ++m.EmptySlots;
            continue;
          }
          if (layout == b.Layouts.end())
            ++m.NotLayout;
          else if (j < layout->second.size())
            Candidate(m, id, layout->second[j].Name);
          else
            ++m.PastLayout;
        }
      }
    }
  }

  void Finish(std::vector<Bank>& banks, game_anims_cache::IndexWriter& w, Summary& s, std::vector<std::string>& log,
    std::vector<std::string>& warnings)
  {
    const size_t count = banks.size();
    size_t main = count;
    for (size_t i = 0; i < count && main == count; ++i)
      if (banks[i].Main)
        main = i;

    // ---- the DOF maps: the level banks' rigs; a map of its own for any other bank with rigs
    DofMap global;
    uint32_t levelBanks = 0;
    for (Bank const& b : banks)
      if (b.Level)
      {
        AddRigs(b, global);
        ++levelBanks;
      }
    std::vector<std::unique_ptr<DofMap>> local(count);
    for (size_t i = 0; i < count; ++i)
      if (!banks[i].Level && !banks[i].Rigs.empty())
      {
        local[i].reset(new DofMap());
        AddRigs(banks[i], *local[i]);
        ++s.LocalMaps;
        uint32_t shared = 0, same = 0;
        for (auto const& kv : local[i]->Names)
        {
          auto g = global.Names.find(kv.first);
          if (g != global.Names.end())
          {
            ++shared;
            same += g->second == kv.second;
          }
        }
        log.push_back(Fmt("bank %s has rigs of its own: its clips' channels are named by them (%u rigs, %zu DOF ids; "
          "%u of them are in the level banks' map too, %u with the same name)", banks[i].Short.c_str(), local[i]->Rigs,
          local[i]->Names.size(), shared, same));
        for (auto const& kv : local[i]->Conflicts)
          warnings.push_back(Fmt("warning: bank %s: DOF id %u is named twice differently (%zu names): left unnamed",
            banks[i].Short.c_str(), kv.first, kv.second.size()));
      }
    for (auto const& kv : global.Conflicts)
    {
      std::string names;
      for (auto const& n : kv.second)
        names += (names.empty() ? "" : ", ") + n;
      warnings.push_back(Fmt("warning: DOF id %u is named twice differently (%s): left unnamed", kv.first, names.c_str()));
    }
    {
      std::set<std::string> slots;
      for (auto const& kv : global.Names)
        slots.insert(kv.second);
      s.SlotNames = (uint32_t)slots.size();
    }
    s.DofIds = (uint32_t)global.Names.size();
    s.DofConflicts = (uint32_t)global.Conflicts.size();
    log.push_back(Fmt("DOF map: %u ids named from %u rigs of %u level banks (%u slot names), %u ids named twice differently "
      "(left unnamed); %u empty sets, %u empty slots, %u ids past their layout's slots, %u in sets that aren't layouts",
      s.DofIds, global.Rigs, levelBanks, s.SlotNames, s.DofConflicts, global.EmptySets, global.EmptySlots, global.PastLayout,
      global.NotLayout));
    if (detail::DofMapForTests)
    {
      detail::DofMapForTests->clear();
      for (auto const& kv : global.Names)
        (*detail::DofMapForTests)[kv.first] = kv.second;
    }

    // ---- the sub-level union: animation id -> the banks that hold it (not the level banks, not those with rigs of
    // their own); and whether a sub-level bank failed (an id not found may be in it)
    std::unordered_map<uint32_t, std::vector<uint32_t>> sub;
    size_t subFailed = count;
    for (size_t i = 0; i < count; ++i)
    {
      Bank const& b = banks[i];
      if (b.Level || local[i])
        continue;
      if (b.Status == BankFailed && subFailed == count)
        subFailed = i;
      for (auto const& kv : b.AnimAt)
        sub[kv.first].push_back((uint32_t)i);
    }

    // ---- the banks, in the order given
    for (Bank const& b : banks)
    {
      game_anims_format::BankRec r = {};
      r.Name = w.String(b.Name);
      r.Bundle = w.String(b.Bundle);
      memcpy(r.Sha1, b.Sha1.data(), 20);
      r.Side = b.Side;
      r.Status = b.Status;
      r.FailKind = b.Fail;
      r.OriginalSize = b.OriginalSize;
      r.Why = b.Why.empty() ? gaf::NoString : w.String(b.Why);
      r.Anims = b.AnimAssets;
      r.Controllers = (uint32_t)b.Controllers.size();
      r.ReadMs = b.ReadMs;
      w.Bank(r);
      for (Anim const& a : b.Anims)
        ++s.AnimsByCodec[a.Codec];
    }

    // ---- an animation's channels: its ChannelToDofAsset (its own bank's, else the main bank's), each DOF id's name
    std::vector<std::vector<Named>> named(count);
    for (size_t i = 0; i < count; ++i)
      named[i].resize(banks[i].Anims.size());
    std::vector<uint16_t> entries;
    auto nameAnim = [&](size_t bi, uint32_t ai) -> Named&
    {
      Named& n = named[bi][ai];
      if (n.Done)
        return n;
      n.Done = true;
      Anim const& a = banks[bi].Anims[ai];
      if (a.State != AnimState::Decoded)
        return n;
      std::vector<uint16_t> const* ids = nullptr;
      auto own = banks[bi].C2d.find(a.C2d);
      if (own != banks[bi].C2d.end())
        ids = &own->second;
      else if (main < count && main != bi && !local[bi])
      {
        auto m = banks[main].C2d.find(a.C2d);
        if (m != banks[main].C2d.end())
          ids = &m->second;
      }
      if (!ids)
      {
        n.Failed = true;
        n.Why = Fmt("its channel map 0x%x isn't in its bank or the main bank", a.C2d);
        return n;
      }
      const uint32_t dofs = (uint32_t)ids->size();
      if (a.DofsExact && dofs != a.DofsWanted)
        n.Why = Fmt("its channel map has %u DOFs, not %u", dofs, a.DofsWanted);
      else if (!a.DofsExact && a.DofsWanted > dofs)
        n.Why = Fmt("its channel map points past its %u DOFs", dofs);
      for (size_t c = 0; c < a.Channels.size() && n.Why.empty(); ++c)
        if (a.Channels[c].DofIndex >= dofs)
          n.Why = Fmt("its channel map points past its %u DOFs", dofs);
      if (!n.Why.empty())
      {
        n.Failed = true;
        return n;
      }
      DofMap const& map = local[bi] ? *local[bi] : global;
      entries.clear();
      for (Channel const& c : a.Channels)
      {
        const uint16_t dof = (*ids)[c.DofIndex];
        auto it = map.Names.find(dof);
        if (it == map.Names.end())
        {
          entries.push_back((uint16_t)(gaf::RoleNotPlayed | gaf::NameUnnamed));
          ++n.Unnamed;
          n.UnnamedQuats += c.Kind == 0;
        }
        else
        {
          std::string const& slot = it->second;
          if (c.Kind == 0 && EndsWith(slot, ".q"))
          {
            entries.push_back((uint16_t)(gaf::RoleTurn | (w.Name(JointOf(slot)) & gaf::NameMask)));
            ++n.Turns;
            n.MovingTurns += c.Moving;
          }
          else if (c.Kind == 1 && EndsWith(slot, ".t"))
          {
            entries.push_back((uint16_t)(gaf::RoleMove | (w.Name(JointOf(slot)) & gaf::NameMask)));
            ++n.Moves;
            n.MovingMoves += c.Moving;
          }
          else
          {
            entries.push_back((uint16_t)(gaf::RoleNotPlayed | (w.Name(slot) & gaf::NameMask)));
            ++n.NotPlayed;
          }
          if (c.Moving && (slot == "AITrajectory.q" || slot == "AITrajectory.t"))
            ++n.Travels;
        }
        n.Moving += c.Moving;
      }
      n.ListStart = w.List(entries);
      n.ListCount = Clamp16((uint32_t)entries.size());
      ++s.Lists;
      return n;
    };

    // ---- one row per controller
    std::vector<game_anims_format::RowRec> out;
    std::vector<std::string> rowNames;
    std::vector<std::pair<uint32_t, uint32_t>> rowOrder;   // (bank, controller id): the duplicates' order
    uint32_t lateFailuresLogged = 0;
    for (size_t bi = 0; bi < count; ++bi)
    {
      Bank const& b = banks[bi];
      for (Controller const& c : b.Controllers)
      {
        game_anims_format::RowRec r = {};
        r.Bank = (uint16_t)bi;
        r.AnimBank = NoBank;
        r.ControllerId = c.Id;
        r.AnimId = c.AnimCount ? c.Anim : 0;
        r.Fps = c.Fps;
        r.TimeScale = c.TimeScale;
        r.NumTicks = c.NumTicks;
        r.TickOffset = c.TickOffset;
        r.Distance = c.Distance;
        r.Modes = c.Modes;
        // the target's name: its own bank's, else the main bank's
        r.Target = gaf::NoString;
        if (c.Target)
        {
          auto t = b.Hierarchies.find(c.Target);
          if (t != b.Hierarchies.end())
            r.Target = w.String(t->second);
          else if (main < count && !local[bi])
          {
            auto m = banks[main].Hierarchies.find(c.Target);
            if (m != banks[main].Hierarchies.end())
              r.Target = w.String(m->second);
          }
        }
        auto e = b.Exports.find(c.Id);
        if (e != b.Exports.end())
          memcpy(r.AntRef, e->second.data(), 8);

        // its animation: its own bank; then bit 19: the main bank; else the sub-level banks' union
        size_t ab = count;
        uint32_t ai = 0;
        std::string why;
        size_t failedHome = count;   // a failed bank the animation may be in
        bool collision = false;
        if (c.AnimCount)
        {
          auto own = b.AnimAt.find(c.Anim);
          if (own != b.AnimAt.end())
          {
            ab = bi;
            ai = own->second;
          }
          else if (local[bi])
          {
            // a bank with rigs of its own: its ids are its own numbering
          }
          else if (c.Anim & MainBit)
          {
            if (main < count)
            {
              auto m = banks[main].AnimAt.find(c.Anim);
              if (m != banks[main].AnimAt.end())
              {
                ab = main;
                ai = m->second;
              }
              else if (banks[main].Status == BankFailed)
                failedHome = main;
            }
          }
          else
          {
            auto u = sub.find(c.Anim);
            if (u != sub.end() && u->second.size() == 1)
            {
              ab = u->second[0];
              ai = banks[ab].AnimAt.find(c.Anim)->second;
            }
            else if (u != sub.end())
            {
              collision = true;
              ++s.SubCollisions;
              std::string where;
              for (uint32_t k : u->second)
                where += (where.empty() ? "" : ", ") + banks[k].Short;
              warnings.push_back(Fmt("warning: controller 0x%x %s: its animation 0x%x is in %zu sub-level banks (%s): no data",
                c.Id, c.Name.c_str(), c.Anim, u->second.size(), where.c_str()));
            }
            else if (subFailed < count)
              failedHome = subFailed;
          }
        }
        Anim const* a = ab < count ? &banks[ab].Anims[ai] : nullptr;
        std::string const& name = a ? a->Name : c.Name;
        Named const* n = nullptr;
        uint8_t status;
        if (b.Status == BankFailed)
        {
          status = gaf::StatusBankFailed;
          why = b.Why;
        }
        else if (a && banks[ab].Status == BankFailed)
        {
          status = gaf::StatusBankFailed;
          why = banks[ab].Why;
        }
        else if (!c.Bad.empty())
        {
          status = gaf::StatusDecodeFailed;
          why = c.Bad;
        }
        else if (!a && failedHome < count)
        {
          status = gaf::StatusBankFailed;
          why = Fmt("its animation 0x%x may be in %s, which couldn't be read: %s", c.Anim, banks[failedHome].Short.c_str(),
            banks[failedHome].Why.c_str());
        }
        else if (!a)
        {
          status = gaf::StatusNoData;
          ++s.NoAnim;
          if (!c.AnimCount)
            why = "its controller lists no animation";
          else if (collision)
            why = Fmt("its animation 0x%x is in more than one sub-level bank", c.Anim);
          else
            why = Fmt("its animation 0x%x isn't in any bank read", c.Anim);
        }
        else if (a->State == AnimState::Curves)
          status = gaf::StatusNotYetCurv;
        else if (a->State == AnimState::Failed)
        {
          status = gaf::StatusDecodeFailed;
          why = a->Why;
        }
        else if (!(c.Fps > 0.f) || !std::isfinite(c.Fps))
        {
          // the DLL's player refuses a clip at this rate (pose_game_clips::FromBlob): not listed as one it can play
          status = gaf::StatusDecodeFailed;
          why = Fmt("its controller's frame rate (%g) can't be played", (double)c.Fps);
        }
        else
        {
          n = &nameAnim(ab, ai);
          if (n->Failed)
          {
            status = gaf::StatusDecodeFailed;
            why = n->Why;
            if (lateFailuresLogged++ < 50)
              warnings.push_back(Fmt("warning: %s 0x%x %s couldn't be decoded: %s", banks[ab].Short.c_str(), a->Id,
                a->Name.c_str(), n->Why.c_str()));
            ++s.LateFailures;
            n = nullptr;
          }
          else if (n->Turns)
            status = gaf::StatusPlayable;
          else if (n->UnnamedQuats)
            status = gaf::StatusUnnamed;
          else
            status = gaf::StatusEmpty;
        }

        uint32_t kinds = 0;
        if (c.Modes & 4)
          kinds |= gaf::KindAdditive;
        if (c.Modes & 8)
          kinds |= gaf::KindLoopFlag;
        if (StartsWith(name, "VO_"))
          kinds |= gaf::KindDialog;
        if (EndsWith(name, "_1p"))
          kinds |= gaf::KindFirstPerson;
        if (!((c.Fps == 30.f && c.TimeScale == 0.5f) || (c.Fps == 60.f && c.TimeScale == 1.f)))
          kinds |= gaf::KindOddTimeScale;
        if (a)
        {
          const double ticks = (double)c.NumTicks * (double)c.TimeScale, end = a->EndFrame, trim = a->TrimOffset;
          if (std::fabs(ticks - end) < 0.01)
          {
          }
          else if (std::fabs(ticks - (end - trim)) < 0.01)
            kinds |= gaf::KindTicksTrim;
          else
            kinds |= gaf::KindTicksOther;
          if (a->TrimOffset != 0.f)
            kinds |= gaf::KindTrimmed;
          if (a->Cycle)
            kinds |= gaf::KindCycle;
          if (a->Codec == gaf::CodecFram || a->Keys == 1)
            kinds |= gaf::KindSinglePose;
          if (n)
          {
            if (n->Moving == 0)
              kinds |= gaf::KindSinglePose;
            if (n->Travels)
              kinds |= gaf::KindTravels;
            if (n->Unnamed)
              kinds |= gaf::KindSomeUnnamed;
          }
          r.AnimBank = (uint16_t)ab;
          r.Codec = a->Codec;
          r.EndFrame = a->EndFrame;
          r.Keys = a->Keys;
          r.TrimOffset = a->TrimOffset;
          r.AnimSerial = a->Serial;
          if (a->State == AnimState::Decoded)
          {
            r.FloatsDropped = Clamp16(a->FloatsDropped);
            r.WorstQuat = a->WorstQuat;
          }
        }
        if (n)
        {
          r.ListStart = n->ListStart;
          r.ListCount = n->ListCount;
          r.Turns = Clamp16(n->Turns);
          r.MovingTurns = Clamp16(n->MovingTurns);
          r.Moves = Clamp16(n->Moves);
          r.MovingMoves = Clamp16(n->MovingMoves);
          r.NotPlayed = Clamp16(n->NotPlayed);
          r.Unnamed = Clamp16(n->Unnamed);
          r.DataOffset = a->DataOffset;
          r.DataBytes = a->DataBytes;
          r.DataCrc = a->DataCrc;
        }
        r.Status = status;
        r.Kinds = kinds;
        r.Groups = gaf::GroupsOf(name.c_str());
        r.Name = w.String(name);
        r.Controller = w.String(c.Name);
        r.Why = why.empty() ? gaf::NoString : w.String(why);

        ++s.Rows;
        ++s.ByStatus[status < 7 ? status : 6];
        if (status == gaf::StatusPlayable)
        {
          ++s.Playable;
          ++s.PlayableByCodec[r.Codec];
        }
        s.Additive += (kinds & gaf::KindAdditive) != 0;
        s.LoopFlag += (kinds & gaf::KindLoopFlag) != 0;
        s.OddTimeScale += (kinds & gaf::KindOddTimeScale) != 0;
        s.TicksTrim += (kinds & gaf::KindTicksTrim) != 0;
        s.TicksOther += (kinds & gaf::KindTicksOther) != 0;
        s.Travels += (kinds & gaf::KindTravels) != 0;
        s.SinglePose += (kinds & gaf::KindSinglePose) != 0;
        out.push_back(r);
        rowNames.push_back(name);
        rowOrder.push_back(std::make_pair((uint32_t)bi, c.Id));
      }
    }

    // ---- duplicate names: 1, 2, ... by (bank order, controller id)
    {
      std::map<std::string, std::vector<uint32_t>> byName;
      for (uint32_t i = 0; i < (uint32_t)out.size(); ++i)
        byName[rowNames[i]].push_back(i);
      for (auto& kv : byName)
      {
        if (kv.second.size() < 2)
          continue;
        std::vector<uint32_t>& v = kv.second;
        std::stable_sort(v.begin(), v.end(), [&](uint32_t x, uint32_t y) { return rowOrder[x] < rowOrder[y]; });
        ++s.DuplicateNames;
        s.DuplicateRows += (uint32_t)v.size();
        if (v.size() > 255)
          warnings.push_back(Fmt("warning: %zu rows are named %s: those after the 255th are all numbered 255", v.size(),
            kv.first.c_str()));
        for (size_t k = 0; k < v.size(); ++k)
          out[v[k]].Duplicate = (uint8_t)(k + 1 < 255 ? k + 1 : 255);
      }
    }
    for (auto const& r : out)
      w.Row(r);
  }
}
