#pragma once

// Every character spawn template the Pose window can show (2026-11-22): the game's 92 minus Faith's 4 and the 2
// runner projections, read offline from its patched data (Spawn_All_2026-11-22: catalog_2026-11-22.tsv, checked
// row by row, the checker's corrections applied by make_catalog.py, which writes this file: edit those, not this).
// Group: where its spawners live, so whether the Pose window can have one made now (Research_Pose_Editor section 40).
// A zone row's zones are its zone streamer's bundle names (props), each with a point inside it from one of its
// spawners' places in the data; the zone is found by name at run time (PoseZones.h).
namespace pose_spawn_catalog
{
  enum Group { Group_Always, Group_District, Group_Zone, Group_ZoneOnce, Group_OpenWorld, Group_Story, Group_Mission,
    Group_Proxy };
  struct ZonePoint
  {
    char const* Zone;
    float X, Y, Z;
  };
  const int MaxZones = 13;
  struct Entry
  {
    char const* Name;     // the template as the game names it (matched case-insensitively)
    char const* Label;
    char const* Kind;
    int Group;
    char const* Reuse;    // again / once N / game (the game spawns its own) / unknown
    char const* Home;
    char const* Spawners; // how many in the data
    char const* Why;
    int ZoneCount;
    ZonePoint Zones[MaxZones];
    char const* NoTake;   // a made-once, open-world or story kind not taken by the Pose window: why (null: taken;
                          // none since 2026-11-23)
    char const* AsKind;   // a look-alike: the offered kind made in its place (Entries[].Name), null none
    char const* AsKindDiff;   // ... how their templates differ in the data
    char const* TakeNote; // a taken kind's warnings (null none)
    unsigned NeedHash;    // a story kind that comes only once this progression flag (playerprogressiondata's
    int NeedMin;          // NameHash) reads NeedMin or more: NeedText says why not (NeedHash 0: none). Aline:
    char const* NeedText; // her sub-level streams in with Plastic's place only then [read in data]
    int World;            // a mission kind the Pose window spawns by bringing its mission's world in (route W,
    int WorldSpawner;     // 2026-11-23): its Worlds[] row and that world's spawner of it (Worlds[].Spawners); -1 none
    int Lone;             // a kind whose bundle the Pose window loads by itself (2026-11-29, route T): its Lones[]
    int LoneAlt;          // row, and the one its spawns load when that row has a parent; -1 none
  };
  const Entry Entries[] = {
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", "Enforcer 01", "KSEC", Group_Always, "again", "the city-alert heli drop (taken as always loaded; seen live 10-27 and 11-22); also the district city alerts; also 18 one-shot spawners in zone 55 (Shard building)", "161",
      "2 spawners of the city-alert heli-drop group (cityalert/cityalert) make it with MaxCount -1 and no auto-spawn; the group gave stand-in #4 on 11-22 and is taken as always loaded (StreamIn, no StreamOut, always-true trigger) (inferred). Its one-shot spawners in zone 55 (MaxCount 1) are never asked: a spawn from one could use up its one spawn (whether that's kept across loads isn't known).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer02", "Enforcer 02", "KSEC", Group_Always, "again", "the city-alert heli drop (taken as always loaded; seen live 10-27 and 11-22); also the district city alerts", "143",
      "2 spawners of the city-alert heli-drop group (cityalert/cityalert) make it with MaxCount -1 and no auto-spawn; the group gave stand-in #4 on 11-22 and is taken as always loaded (StreamIn, no StreamOut, always-true trigger) (inferred).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "Protector", "KSEC", Group_Always, "again", "the city-alert heli drop (taken as always loaded; seen live 10-27 and 11-22); also the district city alerts; also 2 one-shot spawners in zone 55 (Shard building); also as Template2 (index 2) of 566 district city-alert spawners", "701",
      "4 spawners of the city-alert heli-drop group (cityalert/cityalert) make it with MaxCount -1 and no auto-spawn; the group gave stand-in #4 on 11-22 and is taken as always loaded (StreamIn, no StreamOut, always-true trigger) (inferred). Its one-shot spawners in zone 55 (MaxCount 1) are never asked: a spawn from one could use up its one spawn (whether that's kept across loads isn't known).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Sentinel", "Sentinel", "KSEC", Group_Always, "once 4", "the city-alert heli drop (taken as always loaded; seen live 10-27 and 11-22)", "28",
      "4 spawners of the city-alert heli-drop group (cityalert/cityalert) make it, MaxCount 1 each and no auto-spawn: each makes one only (whether that's kept across loads isn't known), so none of them is asked. It's made by one of the same heli drop's Protector spawners (MaxCount -1, the same body) with its template lent from memory (from one of those Sentinel spawners, in the same sub-level) while it lives (inferred).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 5, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer_Lowsense", "Enforcer (low sensing)", "KSEC", Group_District, "again", "the district city alerts: anchor, downtown, rezoning, theview, trainstation (while Faith is in that district); also 1 one-shot spawner in zone 55 (Shard building) (trainstation's alert also needs 2 mission statuses)", "419",
      "392 spawners in the city alerts make it with MaxCount -1 and no auto-spawn; the alerts stream in by Faith-based area triggers while she is in the district. Its one-shot spawners in zone 55 (MaxCount 1) are never asked: a spawn from one could use up its one spawn (whether that's kept across loads isn't known).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_ShockProtector", "Shock Protector", "KSEC", Group_District, "again", "the district city alerts: anchor, downtown, rezoning, theview, trainstation (while Faith is in that district); also 1 one-shot spawner in zone 55 (Shard building) (trainstation's alert also needs 2 mission statuses)", "619",
      "Template3 of 566 monster-closet, ambush-group and respawn-group spawners in the city alerts (MaxCount -1), used when the game sets their SpawnTemplateIndex to 3 through a SyncedInt; the alerts stream in by Faith-based area triggers while she is in the district. Its one-shot spawners in zone 55 (MaxCount 1) are never asked: a spawn from one could use up its one spawn (whether that's kept across loads isn't known).",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_SubProtector", "SubProtector", "KSEC", Group_District, "again", "the district city alerts: anchor, downtown, rezoning, theview, trainstation (while Faith is in that district) (trainstation's alert also needs 2 mission statuses)", "310",
      "283 spawners in the city alerts make it with MaxCount -1 and no auto-spawn; the alerts stream in by Faith-based area triggers while she is in the district. (Template of switchable spawners: made while the game's SyncedInt leaves SpawnTemplateIndex at 1; at 2 or 3 they make Protector or ShockProtector instead)",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_SubProtector_V02", "SubProtector v02", "KSEC", Group_District, "again", "the district city alerts: anchor, downtown, rezoning, theview (while Faith is in that district)", "98",
      "87 spawners in the city alerts make it with MaxCount -1 and no auto-spawn; the alerts stream in by Faith-based area triggers while she is in the district. (Template of switchable spawners: made while the game's SyncedInt leaves SpawnTemplateIndex at 1; at 2 or 3 they make Protector or ShockProtector instead)",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_SubProtector_V03", "SubProtector v03", "KSEC", Group_District, "again", "the district city alerts: anchor, downtown, rezoning, theview, trainstation (while Faith is in that district) (trainstation's alert also needs 2 mission statuses)", "223",
      "196 spawners in the city alerts make it with MaxCount -1 and no auto-spawn; the alerts stream in by Faith-based area triggers while she is in the district. (Template of switchable spawners: made while the game's SyncedInt leaves SpawnTemplateIndex at 1; at 2 or 3 they make Protector or ShockProtector instead)",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_Balc", "Black November man (balcony)", "Black November", Group_Zone, "again", "Black November HQ, zone 595 (props)", "2",
      "The placed Black November character prefabs give this look to their citizen-switch spawners (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 2 spawners, made again while the zone is loaded. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -347.3f, -46.3f, 712.3f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_Balc", "Black November woman (balcony)", "Black November", Group_Zone, "again", "Black November HQ, zone 595 (props)", "4",
      "The placed Black November character prefabs give this look to their citizen-switch spawners (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 4 spawners, made again while the zone is loaded. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -347.3f, -46.3f, 712.3f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Construction_Worker_Balc", "Construction worker (balcony)", "civilian", Group_Zone, "again", "citizen spots in 2 zones (props)", "82",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 6 spawners, made again while the zone is loaded.",
      2, { { "194", 114.1f, 55.0f, 95.6f }, { "201", 117.8f, 55.0f, 88.0f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_ErrorTemplate", "Error template (man)", "civilian", Group_Zone, "again", "citizen spawners left without a look in zones 155, 210, 211, 234, 241, 591, 650 (props)", "70 (66 if the gen4 Kingdom copy is the live one)",
      "The citizen-switch spawners' data default (spec_male body); in these zones no look is fed into this slot, and whether the game then makes this template or nothing is unknown (inferred). Free roam brings zone 591 in (seen in game 2026-11-22).",
      7, { { "155", -229.5f, 61.1f, 82.2f }, { "210", -256.0f, 11.6f, 38.4f }, { "211", -283.8f, 0.1f, 36.3f }, { "234", -463.4f, 48.8f, 273.3f }, { "241", -265.9f, 67.5f, 400.9f }, { "591", -194.5f, -173.5f, 957.5f }, { "650", -309.7f, 58.1f, 177.0f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_ErrorTemplate", "Error template (woman)", "civilian", Group_Zone, "again", "citizen spawners left without a look in zones 194, 201, 432, 477, 591 (props)", "148 (144 if the gen4 Kingdom copy is the live one)",
      "The citizen-switch spawners' data default (spec_female body); in these zones no look is fed into this slot, and whether the game then makes this template or nothing is unknown (inferred). Free roam brings zone 591 in (seen in game 2026-11-22).",
      5, { { "194", 114.1f, 55.0f, 95.6f }, { "201", 117.8f, 55.0f, 88.0f }, { "432", 527.8f, 58.9f, 51.0f }, { "477", 431.7f, 61.9f, 94.6f }, { "591", -194.5f, -173.5f, 957.5f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Heels_ErrorTemplate", "Error template (woman, heels)", "civilian", Group_Zone, "again", "citizen spawners left without a look in zones 194, 201, 432, 477, 591 (props)", "148 (144 if the gen4 Kingdom copy is the live one)",
      "The citizen-switch spawners' data default (spec_femaleheels body); in these zones no look is fed into this slot, and whether the game then makes this template or nothing is unknown (inferred). Free roam brings zone 591 in (seen in game 2026-11-22).",
      5, { { "194", 114.1f, 55.0f, 95.6f }, { "201", 117.8f, 55.0f, 88.0f }, { "432", 527.8f, 58.9f, 51.0f }, { "477", 431.7f, 61.9f, 94.6f }, { "591", -194.5f, -173.5f, 957.5f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste_Balc", "High-caste man (balcony)", "civilian", Group_Zone, "again", "citizen spots in 13 zones (props)", "40",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 40 spawners, made again while the zone is loaded.",
      13, { { "134", 1119.7f, 79.4f, -13.9f }, { "423", 579.2f, 71.3f, 62.2f }, { "430", 600.0f, 80.3f, -15.3f }, { "432", 534.9f, 58.9f, 52.5f }, { "441", 416.9f, 82.4f, 154.7f }, { "443", 446.1f, 65.1f, 142.6f }, { "448", 968.3f, 72.3f, 37.1f }, { "477", 431.7f, 61.9f, 94.6f }, { "655", 1203.7f, 57.4f, -99.2f }, { "658", 1256.4f, 43.5f, -161.3f }, { "659", 1142.1f, 64.3f, -186.1f }, { "699", 220.0f, 89.6f, 473.0f }, { "738", 391.5f, 63.8f, 476.9f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste_Balc", "High-caste woman (balcony)", "civilian", Group_Zone, "again", "citizen spots in 12 zones (props)", "72",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 72 spawners, made again while the zone is loaded.",
      12, { { "134", 1119.7f, 79.4f, -13.9f }, { "423", 579.2f, 71.3f, 62.2f }, { "430", 600.0f, 80.3f, -15.3f }, { "432", 534.9f, 58.9f, 52.5f }, { "441", 416.9f, 82.4f, 154.7f }, { "443", 446.1f, 65.1f, 142.6f }, { "448", 968.3f, 72.3f, 37.1f }, { "655", 1203.7f, 57.4f, -99.2f }, { "658", 1256.4f, 43.5f, -161.3f }, { "659", 1142.1f, 64.3f, -186.1f }, { "699", 220.0f, 89.6f, 473.0f }, { "738", 394.3f, 63.8f, 480.8f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_LowCaste_Balc", "Low-caste man (balcony)", "civilian", Group_Zone, "again", "citizen spots in 10 zones (props)", "48",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 48 spawners, made again while the zone is loaded.",
      10, { { "137", -458.3f, 52.5f, 337.4f }, { "155", -227.6f, 0.2f, 106.4f }, { "156", -335.6f, 55.4f, 352.5f }, { "208", -285.6f, 69.4f, 130.9f }, { "210", -281.2f, 0.1f, 33.2f }, { "211", -244.3f, 49.6f, 65.7f }, { "234", -465.8f, 45.0f, 286.7f }, { "238", -360.3f, 52.5f, 361.6f }, { "241", -263.1f, 65.9f, 401.4f }, { "650", -312.5f, 58.1f, 176.4f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_LowCaste_Balc", "Low-caste woman (balcony)", "civilian", Group_Zone, "again", "citizen spots in 10 zones (props)", "124",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 124 spawners, made again while the zone is loaded.",
      10, { { "137", -458.3f, 52.5f, 337.4f }, { "155", -229.5f, 61.1f, 82.2f }, { "156", -335.6f, 55.4f, 352.5f }, { "208", -285.6f, 69.4f, 130.9f }, { "210", -281.2f, 0.1f, 33.2f }, { "211", -283.8f, 0.1f, 36.3f }, { "234", -465.8f, 45.0f, 286.7f }, { "238", -360.3f, 52.5f, 361.6f }, { "241", -265.9f, 67.5f, 400.9f }, { "650", -312.5f, 58.1f, 176.4f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_MidCaste_Balc", "Mid-caste man (balcony)", "civilian", Group_Zone, "again", "citizen spots in 4 zones (props); also the anchorarea2 sub-level", "22",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 20 spawners, made again while the zone is loaded.",
      4, { { "150", -60.7f, 53.7f, 118.7f }, { "186", -88.8f, 58.5f, 107.8f }, { "189", -36.1f, 59.2f, 120.1f }, { "432", 527.8f, 58.9f, 51.0f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_MidCaste_Balc", "Mid-caste woman (balcony)", "civilian", Group_Zone, "again", "citizen spots in 8 zones (props); also the anchorarea2 sub-level", "60",
      "The zone feeds this look into the citizen-switch spawners of its idle prefabs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 56 spawners, made again while the zone is loaded.",
      8, { { "150", -60.7f, 53.7f, 118.7f }, { "186", -88.8f, 58.5f, 107.8f }, { "189", -36.1f, 59.2f, 120.1f }, { "234", -463.4f, 48.8f, 273.3f }, { "241", -261.6f, 63.1f, 398.2f }, { "432", 541.0f, 61.5f, 35.3f }, { "650", -309.7f, 58.1f, 177.0f }, { "738", 391.5f, 63.8f, 476.9f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Prisoner_Male_Balc", "Prisoner man (balcony)", "civilian", Group_Zone, "again", "the Kingdom cell rooms, zone 591 (props, 56 MB)", "52",
      "The placed cell-room prefabs give this look to their citizen-switch spawners (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 52 spawners, made again while the zone is loaded. Free roam brings zone 591 in (seen in game 2026-11-22).",
      1, { { "591", -190.7f, -165.9f, 959.1f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Prisoner_Balc", "Prisoner woman (balcony)", "civilian", Group_Zone, "again", "the Kingdom cell rooms, zone 591 (props, 56 MB)", "76",
      "The placed cell-room prefabs give this look to their citizen-switch spawners (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 76 spawners, made again while the zone is loaded. Free roam brings zone 591 in (seen in game 2026-11-22).",
      1, { { "591", -189.1f, -169.5f, 954.4f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_Balc", "Scientist man (balcony)", "civilian", Group_Zone, "again", "zone 183 (props); also the Kingdom rooms (pf_emproom) in zone 591 (props, 56 MB)", "10",
      "Zone 183 feeds this look into the citizen-switch spawners of its idle prefabs, and the Kingdom pf_emproom prefabs in zone 591 give it to theirs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 10 spawners, made again while the zone is loaded. Free roam brings zone 591 in (seen in game 2026-11-22).",
      2, { { "183", -31.6f, 65.6f, 54.6f }, { "591", -102.9f, -172.9f, 891.1f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Scientist_Balc", "Scientist woman (balcony)", "civilian", Group_Zone, "again", "zone 183 (props); also the Kingdom rooms (pf_emproom) in zone 591 (props, 56 MB)", "20",
      "Zone 183 feeds this look into the citizen-switch spawners of its idle prefabs, and the Kingdom pf_emproom prefabs in zone 591 give it to theirs (aicitizen body, MaxCount -1, one at a time, no auto-spawn): 20 spawners, made again while the zone is loaded. Free roam brings zone 591 in (seen in game 2026-11-22).",
      2, { { "183", -31.6f, 65.6f, 54.6f }, { "591", -102.9f, -172.9f, 891.1f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Aline_Prisoner", "Aline (prisoner)", "story", Group_ZoneOnce, "game", "the Kingdom, zone 591 (props, 56 MB)", "1",
      "1 spawner in the Kingdom's cell-room prefab (placed twice at the same spot, groupable and gen4 copy, counted once), MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Free roam brings zone 591 in (seen in game 2026-11-22).",
      1, { { "591", -193.7f, -162.0f, 954.9f } }, nullptr,
      nullptr, nullptr, "Aline (prisoner) is a story person; taking her isn't tested in game. Her cell-room spawner's Visible comes from a story channel in the data, so the game may not make her in free roam (the take then ends when its wait does). Two copies of her spawner stand at one spot in the data (which one the game uses isn't known). Her cell's prefab holds timelines, so their animation may take her back to her cell. Her zone 591 is the heaviest (53.5 MB).",
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", "Black November 01 (man)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props); also dt OM area01, dt OM area02, dt OM area07", "10",
      "1 spawner in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -300.7f, -46.0f, 756.5f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01_Gun", "Black November 01 (man, gun)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props)", "2",
      "2 spawners in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -322.1f, -46.3f, 779.4f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02_Gun", "Black November 02 (woman, gun)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zones 595/596 (props)", "2",
      "2 spawners in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      2, { { "595", -297.5f, -46.0f, 755.3f }, { "596", -274.1f, -41.4f, 724.6f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_03", "Black November 03 (man)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props)", "1",
      "1 spawner in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -301.3f, -46.0f, 755.8f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03_Gun", "Black November 03 (woman, gun)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props)", "2",
      "2 spawners in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -322.3f, -46.3f, 781.0f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_04", "Black November 04 (man)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props)", "1",
      "1 spawner in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -292.4f, -46.0f, 758.2f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_04", "Black November 04 (woman)", "Black November", Group_ZoneOnce, "game", "Black November HQ, zone 595 (props)", "1",
      "1 spawner in Black November character prefabs, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work. Whether free roam can stream zones 595 / 596 in at all is untested.",
      1, { { "595", -299.2f, -46.0f, 754.2f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", "Runner 02 (man)", "runner", Group_ZoneOnce, "game", "a safehouse in zone 625 (props); also dt OM area01, LairCharacters, PreBITG ambient characters", "9",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "625", -423.2f, 9.8f, 803.8f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_03", "Runner 03 (man)", "runner", Group_ZoneOnce, "game", "a safehouse in zone 642 (props); also dt OM area02, PreBITG ambient characters", "4",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "642", -171.7f, 68.1f, -40.0f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_03", "Runner 03 (woman)", "runner", Group_ZoneOnce, "game", "a safehouse in zone 237 (props); also anc OM area02, LairCharacters", "4",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "237", -522.5f, 62.9f, 232.4f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_04", "Runner 04 (woman)", "runner", Group_ZoneOnce, "game", "a safehouse in zone 673 (props)", "1",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "673", 1146.1f, 90.0f, -370.7f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_05", "Runner 05 (woman)", "runner", Group_ZoneOnce, "game", "a safehouse in zone 423 (props); also anc OM area03, LairCharacters", "3",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "423", 610.1f, 85.7f, 75.8f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Vendor", "Vendor (woman)", "civilian", Group_ZoneOnce, "game", "a safehouse in zone 134 (props)", "1",
      "1 spawner in a safehouse prefab, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the zone loads, so Spawn finds no room and only taking the game's NPC would work.",
      1, { { "134", 1116.2f, 89.6f, -0.7f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", "Black November 02 (man)", "Black November", Group_OpenWorld, "game", "open-world sets: ct OM underground, dt OM area07, dt OM trainstation, vw OM area04 (Dt trainstation is story-gated)", "5",
      "5 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", "Black November 02 (woman)", "Black November", Group_OpenWorld, "game", "open-world sets: dt OM area01, dt OM area02, dt OM area06, dt OM trainstation (Dt trainstation is story-gated)", "6",
      "5 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03", "Black November 03 (woman)", "Black November", Group_OpenWorld, "game", "open-world sets: ct OM dreams, dt OM area02", "3",
      "2 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", "Dogen henchman 01", "other", Group_OpenWorld, "game", "open-world sets: anc OM area01, anc OM area02, anc OM area03, ct OM area04, ct OM dreams", "6",
      "6 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Dogen_Henchwoman", "Dogen henchwoman", "other", Group_OpenWorld, "game", "open-world sets: anc OM area02, dt OM area02, dt OM area03; also the story hub dogenhenchmen", "4",
      "3 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste01", "High-caste man 01", "civilian", Group_OpenWorld, "game", "open-world sets: anc OM area02, dt OM area05, vw OM area04", "3",
      "3 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste02", "High-caste man 02", "civilian", Group_OpenWorld, "game", "open-world sets: anc OM area01, anc OM area03, dt OM trainstation, vw OM area03 (Dt trainstation is story-gated)", "4",
      "4 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", "High-caste man 03", "civilian", Group_OpenWorld, "game", "open-world sets: anc OM area01, ct OM dreams, dt OM area02, vw OM area03, vw OM area04", "5",
      "5 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste01", "High-caste woman 01", "civilian", Group_OpenWorld, "game", "open-world sets: anc OM area01transition, vw OM area02, vw OM area03", "3",
      "3 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste02", "High-caste woman 02", "civilian", Group_OpenWorld, "game", "open-world sets: vw OM area03", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste03", "High-caste woman 03", "civilian", Group_OpenWorld, "game", "open-world sets: dt OM area02, dt OM area07, vw OM area04", "3",
      "3 spawners, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_MidCaste01", "Mid-caste man 01", "civilian", Group_OpenWorld, "game", "open-world sets: dt OM area07", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_MidCaste_01", "Mid-caste woman 01", "civilian", Group_OpenWorld, "game", "open-world sets: dt OM area06", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_MidCaste_02", "Mid-caste woman 02", "civilian", Group_OpenWorld, "game", "open-world sets: dt OM trainstation (Dt trainstation is story-gated)", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Noah", "Noah", "story", Group_OpenWorld, "game", "open-world sets: LairCharacters (story-gated)", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as LairCharacters streams in by its layer56 camera trigger, which a story-progress flag enables, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", "Runner 01 (man)", "runner", Group_OpenWorld, "unknown", "open-world sets: LairCharacters, PreBITG ambient characters", "5",
      "2 spawners: the LairCharacters copy is spawned by the set's AutoStart delay 1 s after it streams in; the PreBITG copy has room for one Spawn until PreBITG's own camera trigger (enabled by 2 mission statuses) spawns it. LairCharacters streams by a layer56 camera trigger enabled by a story flag; PreBITG streams in on the BirdmansRouteApproach sub-level's state and out on OldFriendsBriefing / BirdmansRoute.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_02", "Runner 02 (woman)", "runner", Group_OpenWorld, "game", "open-world sets: anc OM area03, LairCharacters", "3",
      "3 spawners: 2 in anc OM area03 (MaxCount 1, InitialAutoSpawn) and 1 in LairCharacters (no InitialAutoSpawn, but the set's AutoStart delay sends it Spawn 1 s after the set streams in, so no room is left); only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", "Scientist 01 (man)", "civilian", Group_OpenWorld, "game", "open-world sets: anc OM area02 (11 of its 12 spawners are in missions)", "12",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_02", "Scientist 02 (man)", "civilian", Group_OpenWorld, "game", "open-world sets: dt OM area07", "1",
      "1 spawner, MaxCount 1 with InitialAutoSpawn: the game spawns its own as the set streams in by its camera trigger, so only taking the game's NPC would work.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Aline", "Aline", "story", Group_Story, "game", "the story hub aline (story-gated)", "1",
      "One spawner in the aline sub-level, which comes with Plastic's place: Plastic's layer56 camera trigger #30 (Enabled = not installing, no story flag) streams it in at its OnEnter if Kingdom Debriefing's status is then above 0 (and not installing), and out at its OnLeave; MaxCount 1 with InitialAutoSpawn: the game spawns its own.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      1554920481u, 1, "Aline doesn't come: the game brings her in with Plastic only after Kingdom Debriefing (this save hasn't done it)", -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Beatrix", "Beatrix", "story", Group_Story, "game", "the hub beatrix (camera trigger, enabled once installed; no story flag in the data)", "1",
      "One spawner in the beatrix hub sub-level, streamed by its layer56 camera trigger (#18, Enabled = not installing, no story flag), MaxCount 1 with InitialAutoSpawn: the game spawns its own.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Birdman", "Birdman", "story", Group_Story, "unknown", "the hub birdman (camera trigger, enabled once installed; his spawn is story-conditioned inside the hub)", "1",
      "One spawner in the birdman hub, streamed by its layer56 camera trigger (Enabled = not installing); MaxCount 1, no InitialAutoSpawn, but the hub sends it Spawn when a mission status and two progression flags agree, after which there is no room.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", "Icarus (collision)", "story", Group_Story, "unknown", "the story hub icarus (story-gated)", "1",
      "One spawner in the icarus hub sub-level, streamed by 11 layer56 camera triggers, one per range of his story state; MaxCount 1 with no auto-spawn: the hub's own logic sends it Spawn at his states 1-17 only (at 7-8, 14, 15-16 and 17 when that state's part of the hub streams in), after which there is no room.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", "Nomad", "story", Group_Story, "game", "the story hub nomad (story-gated)", "1",
      "One spawner in the nomad hub sub-level, streamed by a layer56 trigger that story-progress flags switch, MaxCount 1 with InitialAutoSpawn: the game spawns its own.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Plastic", "Plastic", "story", Group_Story, "game", "the hub plastic (camera trigger, enabled once installed; no story flag in the data)", "1",
      "One spawner in the plastic hub sub-level, streamed by its layer56 camera trigger (#30, Enabled = not installing, no story flag), MaxCount 1 with InitialAutoSpawn: the game spawns its own.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Rebecca", "Rebecca", "story", Group_Story, "game", "the story hub rebecca (story-gated)", "2",
      "One spawner in the rebecca hub sub-level, streamed by a layer56 trigger that story-progress flags switch, MaxCount 1 with InitialAutoSpawn: the game spawns its own.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Cat", "Cat", "story", Group_Mission, "once 4", "the missions Savant Extraordinaire Meeting Plastic, The Meta Grid Briefing, The Shard, Vive La Resistance", "4",
      "Only spawners in sub-levels linked to those missions (savantextraordinairemeetingplastic/savantextraordinairemeetingplastic, themetagridbriefing, theshard, vivelaresistance); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 3, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Construction_Worker_01", "Construction worker 01", "civilian", Group_Mission, "once 8", "the mission Benefactor", "8",
      "Only spawners in sub-levels linked to those missions (benefactor); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 9, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_defaultHP", "Echo (default health)", "Echo", Group_Mission, "again", "the mission Release", "3",
      "Only spawners in sub-levels linked to those missions (release); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 12, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_lowHP", "Echo (low health)", "Echo", Group_Mission, "again", "the mission Release", "2",
      "Only spawners in sub-levels linked to those missions (release); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 13, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_mediumHP", "Echo (medium health)", "Echo", Group_Mission, "again", "the mission Release", "10",
      "Only spawners in sub-levels linked to those missions (release); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 14, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_EnforcerDistant", "Enforcer (distant)", "KSEC", Group_Mission, "again", "the mission Savant Extraordinaire", "2",
      "Only spawners in sub-levels linked to those missions (savantextraordinaireallcom/savantextraordinaireallcom); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", "Its template is Enforcer 01's in the game's data but for its name.", nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_EnforcerDummy_LightHelmet_1HP", "Enforcer dummy (light helmet, 1 HP)", "dummy", Group_Mission, "again", "the mission Back in the Game", "14",
      "Only spawners in sub-levels linked to those missions (backinthegame); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 8, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_Cutscene_Enforcer_Baton", "Enforcer with baton (cutscene)", "KSEC", Group_Mission, "once 1", "the mission Release", "1",
      "Only spawners in sub-levels linked to those missions (release); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", "Its template differs from Enforcer 01's only in its weapon: a baton, where Enforcer 01 has an automatic gun (the one made has the gun).", nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Gabriel", "Gabriel", "story", Group_Mission, "once 1", "the mission The Shard", "1",
      "Only spawners in sub-levels linked to those missions (theshard); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 10, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_LowCaste_02", "Low-caste man 02", "civilian", Group_Mission, "once 2", "the missions OW Opp DtPh2 05, Old Friends", "2",
      "Only spawners in sub-levels linked to those missions (oldfriends/oldfriends, owph2dtoppmiss05/owph2dtoppmiss05); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 4, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_OmnistatAgent", "Omnistat agent", "Omnistat", Group_Mission, "again", "the mission Back in the Game", "1",
      "Only spawners in sub-levels linked to those missions (backinthegame); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 7, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector_NoHelmet", "Protector (no helmet)", "KSEC", Group_Mission, "once 1", "the mission Encroachment", "1",
      "Only spawners in sub-levels linked to those missions (encroachment); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 0, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector_NoHelmet_NoBaton", "Protector (no helmet, no baton)", "KSEC", Group_Mission, "once 1", "the mission Break And Entry", "1",
      "Only spawners in sub-levels linked to those missions (breakandentry); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 6, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_ProtectorDummy", "Protector dummy", "dummy", Group_Mission, "once 1", "the mission Drone Works", "1",
      "Only spawners in sub-levels linked to those missions (droneworks); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, 0, 1, -1, -1 },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Scientist_01", "Scientist 01 (woman)", "civilian", Group_Mission, "again", "the missions Back in the Game, Drone Works", "7",
      "Only spawners in sub-levels linked to those missions (backinthegame, droneworks); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, 0, 0, -1, -1 },
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_SubProtector_V0_HighHP", "SubProtector v0 (high health)", "KSEC", Group_Mission, "once 3", "the mission Release", "3",
      "Only spawners in sub-levels linked to those missions (release); the main level's streaming logic has no StreamIn for them.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_SubProtector_V03", "Its template has SubProtector v03's look and baton; it differs in its HealthOverride (4, v03's -1) and 3 melee timings (AttackIdleCooldownTime 0.5 / 0.01, OpportunityAttackRange 6 / 3, ShiftDistrctionCooldownTime 3.5 / 1, its / v03's).", nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Birdman_Sat", "Birdman (sitting)", "story", Group_Proxy, "unknown", "on Birdman at his place, by his habitat's own look entity (#253)", "0",
      "No spawner anywhere in the data makes this template (not as Template, Template2/3 or a fed look), and its cutscene proxies' Template isn't read by the game, so the game isn't seen to spawn it. Its look, C_Birdman_Sat, is put on the game's own Birdman by his habitat's own look entity (#253), which links to his place's spawner.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus", "Icarus", "story", Group_Proxy, "unknown", "cutscenes only", "0",
      "No spawner anywhere in the data makes this template (not as Template, Template2/3 or a fed look), and its cutscene proxies' Template isn't read by the game, so the game isn't seen to spawn it.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 1, 2 },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Injected_Collision", "Icarus (injected, collision)", "story", Group_Proxy, "unknown", "on Icarus at his place, by his hub's own look entity (#21)", "0",
      "No spawner anywhere in the data makes this template (not as Template, Template2/3 or a fed look), and its cutscene proxies' Template isn't read by the game, so the game isn't seen to spawn it. Its look, C_Icarus_Injected_Collision, is put on the game's own Icarus by his hub's own look entity (#21), which links to his place's spawner.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_NoGlasses", "Icarus (no glasses)", "story", Group_Proxy, "unknown", "cutscenes only", "0",
      "No spawner anywhere in the data makes this template (not as Template, Template2/3 or a fed look), and its cutscene proxies' Template isn't read by the game, so the game isn't seen to spawn it.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      nullptr, nullptr, nullptr,
      0u, 0, nullptr, -1, -1, 11, -1 },
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector_NoBaton", "Protector (no baton)", "KSEC", Group_Proxy, "unknown", "cutscenes only", "0",
      "No spawner anywhere in the data makes this template (not as Template, Template2/3 or a fed look), and its cutscene proxies' Template isn't read by the game, so the game isn't seen to spawn it.",
      0, { { nullptr, 0.f, 0.f, 0.f } }, nullptr,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "Its template differs from Protector's in its weapon (none, where Protector has a baton: the one made has it) and 2 melee timings.", nullptr,
      0u, 0, nullptr, -1, -1, -1, -1 },
  };
  const int Count = (int)(sizeof(Entries) / sizeof(Entries[0]));

  // The missions' worlds the Pose window brings in for their kinds (2026-11-23, route W: Flicker_NotOffered_2026-11-23
  // design_notoffered.md section 4; replay_assetlog's "The Pose window's mission world" does it), each re-read from the
  // patched data by make_catalog.py (check_world). Mission: its mission's name (its mission entity's, as
  // replay_assetlog::MissionNow.Name has it; it ends with an s: the texts write "Drone Works' world"). Bundle: its
  // SubLevel's bundle (MiB its size). Min, Max, Reach: its
  // player triggers' shapes (Mission_Audit_2026-11-03 mission_triggers.json: 16 shapes, their places' box and the
  // biggest reach around them; one more, pf_unsafearea, whose place the audit couldn't read). Sphere, Radius, Padding:
  // its mission's StreamingSphere (a PamPaddedSphereData). Templates: its spawners' (the spawner fence keeps only
  // these). Spawners: its spawner of each kind the Pose window spawns from it (its index in the world's logic layer, its
  // place in the data), each the only one of its kind in the world.
  struct WorldSpawner
  {
    char const* Template;   // as Entries[].Name
    int Index;
    float X, Y, Z;
  };
  const int MaxWorldTemplates = 8, MaxWorldSpawners = 4;
  struct MissionWorld
  {
    char const* Mission;
    char const* Bundle;
    float MiB;
    float Min[3], Max[3];
    float Reach;
    float Sphere[3];
    float Radius, Padding;
    int TemplateCount;
    char const* Templates[MaxWorldTemplates];
    int SpawnerCount;
    WorldSpawner Spawners[MaxWorldSpawners];
  };
  const MissionWorld Worlds[] = {
    { "Drone Works", "Levels/SP/SP_MainCity/DroneWorks", 20.64f, { -641.5f, 52.7f, 263.4f }, { -293.7f, 107.6f, 343.0f }, 12.6f,
      { -627.9f, 63.8f, 294.2f }, 50.0f, 10.0f,
      5, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_ProtectorDummy", "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer02", "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Scientist_01", "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01" },
      2, { { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Scientist_01", 58, -615.7f, 65.4f, 323.4f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_ProtectorDummy", 76, -618.8f, 75.7f, 322.8f } } },
  };
  const int WorldCount = (int)(sizeof(Worlds) / sizeof(Worlds[0]));

  // The looks the game shows only on its own hub person, dressed by its own look entity (2026-11-29, design A of
  // NotOffered_Decompile_2026-11-29: r3, its skeptic, design_a\a1_flags.py, a4_ant.py; make_catalog.py's check_looks()
  // re-reads each row in the patched data): Kind (a Group_Proxy entry, its template not seen spawned by the game) is had by
  // taking TakeKind's person as Take does (route H) and sending the game's Apply to the look's own
  // ServerCustomizeCharacterEntity (its data's Flags EntityFlags, its CCD named Ccd, Parts groups of one VisualUnlockAsset
  // each), which dresses the last character of the spawner its "Characters" link reaches (that spawner's data Flags
  // SpawnerFlags). His own look goes back by BackFlags' entity (BackCcd), or, BackFlags 0, by a cleared copy of the look
  // his spawn gave him (BackCcd, BackParts groups: his customization's + 0x5D0) through the game's applyCustomization.
  // Entity and Note: words for the texts; Tip: the line's tooltip.
  struct GameLook
  {
    char const* Kind;
    char const* TakeKind;
    unsigned EntityFlags;
    char const* Ccd;
    int Parts;
    unsigned SpawnerFlags;
    unsigned BackFlags;
    char const* BackCcd;
    int BackParts;
    char const* Entity;
    char const* Note;
    char const* Tip;
  };
  const GameLook Looks[] = {
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Birdman_Sat", "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Birdman", 1679457680u, "C_Birdman_Sat", 5, 1744005001u, 1709333441u, "C_Birdman", 6, "his habitat's #253", "his habitat's own look",
      "This look: the game shows it only on its own Birdman, dressed by his habitat's own look entity (#253: C_Birdman_Sat, his sitting clothes) when his sitting loop starts: the habitat picks that loop at every start at his story states 2 and over, on one of three random choices at state 0 (whether that pick varies between spawns isn't known), and never at 1 (the habitat doesn't start then); at 3 his place makes nobody. Take brings his place in and takes him as Birdman's Take does (below), then sends #253 the game's own Apply on the server's update, the call the game makes. It dresses the last character of his spawner, so it's sent only when that's him, his player link is 0 and no mission runs (read again right before it's sent); if he wears it already, nothing is sent. Only his clothes change: his animation and AI stay his (sitting clothes on a standing man may look wrong). Remove puts his own clothes back with #254 (C_Birdman, the habitat's own) if the tools dressed him, then gives him back; while a mission runs, it does that once the missions allow it, while he lives; if it can't be done (see CT.log), he keeps this look until his place loads him again. While he sits, the habitat sends #253 again each time his sitting loop starts (his parts are rebuilt then; cloth and hair likely restart, not seen in game); a new Birdman (his place loading again) is dressed as the habitat chooses. Nothing is written to the story or the save. Not tried in game." },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Injected_Collision", "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", 1686310740u, "C_Icarus_Injected_Collision", 8, 1712725768u, 0u, "C_Icarus_Collision", 8, "his hub's #21", "his hub's own look",
      "This look: the game shows it only on its own Icarus, dressed by his hub's own look entity (#21: C_Icarus_Injected_Collision, his injured head) when he spawns at his story states 15-16, or while Kingdom's mission status reads above 0 and Kingdom Debriefing's doesn't (what those values mean isn't read). Take brings his place in and takes him as Icarus (collision)'s Take does (below), then sends #21 the game's own Apply on the server's update, the call the game makes. It dresses the last character of his spawner, so it's sent only when that's him, his player link is 0 and no mission runs (read again right before it's sent); if he wears it already, nothing is sent. Remove puts his own look back if the tools dressed him: no entity of the game's does that, so the tools hand the game's applyCustomization a copy of the look the game gave him at his spawn (C_Icarus_Collision) set to clear his parts first (its ClearVisualState is 0 in the data); while a mission runs, that's done once the missions allow it, while he lives; with [Pose] LookBackByCopy = false in config.ini, or if it can't be done (see CT.log), he keeps this look until his place loads him again. Only a new spawn runs #21 again. Nothing is written to the story or the save. Not tried in game." },
  };
  const int LookCount = (int)(sizeof(Looks) / sizeof(Looks[0]));

  // The character sets the Pose window knows (2026-11-22; the story places 2026-11-23), in Util/Hooks.cpp's
  // order, row by row (util::hooks::CharacterSetMode(Flags) must give each row's Mode): each a sub-level streamed by
  // one camera area trigger (pf_cameraareatrigger: OnEnter -> StreamIn, OnLeave -> StreamOut), told by its prefab
  // reference's Flags. Rows 0-15: the 16 *_OM_Characters sets (layer62); 16: Dt_OM_Characters_Trainstation
  // (layer62 #50); 17: LairCharacters (layer56 #54); 18-37: layer56's story places, Nomad's and Icarus's with one
  // trigger for each range of his story state (5 and 11) [read in data: make_catalog.py checks each row's trigger,
  // its OnEnter and its Enabled]. Mode: Mode_Hold, its trigger may be held in (util::hooks::WantCharacterSet);
  // Mode_Enable, the tools may also switch it on when the story has it off (util::hooks::EnableCharacterSet, behind
  // the Pose window's story-wrong tick; only the 4 rows the design keeps); 0, neither: row 30, Icarus (layer56 #10),
  // is never held, as its trigger's OnLeave goes into Back in the Game's world (its LetGoMission, below), and a
  // hold could send it either way: at the let-go (unless the game's own test has the trigger in then) and, while
  // held in, at the Disable the trigger gets when his state leaves 5-6 (its prefab's FireOnLeaveWhenDisable is 1
  // [read in data: design_notoffered.md; not checked by make_catalog.py]). MiB: its bundle in the patched data (0 for
  // the layer56 hub rows, 18-37: their group's MiB counts). Group: its index in Groups. State*: the progression flag
  // its trigger's Enabled reads (StateHash, playerprogressiondata's NameHash; 0 none the tools read: on once
  // installed, or Trainstation's 3 mission statuses): on when it is in [StateMin, StateMax] (StateNot: when it
  // isn't). Every trigger's Enabled also needs the game's streaming install not running (layer63's "Installing":
  // false on a fully installed PC game [inferred]; seen so in game for its groups 6 and 15, whose triggers read on).
  // Guard*: letting this place go makes the game write the story when GuardHash reads GuardBad (Plastic's place,
  // when it streams out, sets her state to 0 at 3; layer56 #58's OnLeave sets Icarus's to 0 at 8) [read in data:
  // make_catalog.py checks the writes a CompareInt makes straight from a row's OnLeave or from its own sub-level's
  // OnStreamedOut on the main level, and finds only these two; other paths aren't checked]. LetGoMission: the
  // mission whose world this row's trigger's OnLeave also sends an event into, by its MissionName as
  // Groups[].Missions and story_reads::StoryPlaceClear spell it (null none):
  //   Plastic (layer56 #30): Grid Node Anchor (its SubLevel, anchorgridnode);
  //   Icarus (layer56 #10): Back in the Game (its SubLevel, backinthegame), as data only (never held: Mode 0)
  // [read in data: make_catalog.py finds the mission whose SubLevel or PreMissionSubLevel that sub-level is, one of
  // the group's Missions]. What the event does in that world isn't checked by make_catalog.py: the design read that
  // in Back in the Game's it goes on to a progression flag write, while that world is in (design_notoffered.md).
  enum { Mode_Hold = 1, Mode_Enable = 2 };   // (the same values as util::hooks::Set_Hold / Set_Enable)
  struct CharacterSet
  {
    char const* Name;       // as Util/Hooks.cpp's
    char const* Label;      // for the menu
    unsigned Flags;
    float MiB;
    int Mode;
    int Group;
    unsigned StateHash;
    int StateMin, StateMax;
    bool StateNot;
    unsigned GuardHash;
    int GuardBad;
    char const* LetGoMission;
  };
  const CharacterSet Sets[] = {
    { "Anc_OM_Characters_Area01", "Anc_Area01", 1889497971u, 5.6f, Mode_Hold, 0, 0u, 0, 0, false, 0u, 0, nullptr },   // 0: on once installed
    { "Anc_OM_Characters_Area01Transition", "Anc_Area01Transition", 1885546653u, 3.2f, Mode_Hold, 1, 0u, 0, 0, false, 0u, 0, nullptr },   // 1: on once installed
    { "Anc_OM_Characters_Area02", "Anc_Area02", 1906753191u, 12.5f, Mode_Hold, 2, 0u, 0, 0, false, 0u, 0, nullptr },   // 2: on once installed
    { "Anc_OM_Characters_Area03", "Anc_Area03", 1896857975u, 9.0f, Mode_Hold, 3, 0u, 0, 0, false, 0u, 0, nullptr },   // 3: on once installed
    { "Ct_OM_Characters_Area04", "Ct_Area04", 1883221567u, 3.5f, Mode_Hold, 4, 0u, 0, 0, false, 0u, 0, nullptr },   // 4: on once installed
    { "Ct_OM_Characters_Dreams", "Ct_Dreams", 1894915654u, 8.4f, Mode_Hold, 5, 0u, 0, 0, false, 0u, 0, nullptr },   // 5: on once installed
    { "Ct_OM_Characters_Underground", "Ct_Underground", 1884281234u, 3.2f, Mode_Hold, 6, 0u, 0, 0, false, 0u, 0, nullptr },   // 6: on once installed
    { "Dt_OM_Characters_Area01", "Dt_Area01", 1910792875u, 8.8f, Mode_Hold, 7, 0u, 0, 0, false, 0u, 0, nullptr },   // 7: on once installed
    { "Dt_OM_Characters_Area02", "Dt_Area02", 1908637562u, 18.3f, Mode_Hold, 8, 0u, 0, 0, false, 0u, 0, nullptr },   // 8: on once installed
    { "Dt_OM_Characters_Area03", "Dt_Area03", 1888384940u, 4.0f, Mode_Hold, 9, 0u, 0, 0, false, 0u, 0, nullptr },   // 9: on once installed
    { "Dt_OM_Characters_Area05", "Dt_Area05", 1882384459u, 2.6f, Mode_Hold, 10, 0u, 0, 0, false, 0u, 0, nullptr },   // 10: on once installed
    { "Dt_OM_Characters_Area06", "Dt_Area06", 1888532368u, 5.0f, Mode_Hold, 11, 0u, 0, 0, false, 0u, 0, nullptr },   // 11: on once installed
    { "Dt_OM_Characters_Area07", "Dt_Area07", 1907259120u, 10.7f, Mode_Hold, 12, 0u, 0, 0, false, 0u, 0, nullptr },   // 12: on once installed
    { "Vw_OM_Characters_Area02", "Vw_Area02", 1897073337u, 3.2f, Mode_Hold, 13, 0u, 0, 0, false, 0u, 0, nullptr },   // 13: on once installed
    { "Vw_OM_Characters_Area03", "Vw_Area03", 1887674111u, 5.7f, Mode_Hold, 14, 0u, 0, 0, false, 0u, 0, nullptr },   // 14: on once installed
    { "Vw_OM_Characters_Area04", "Vw_Area04", 1891827893u, 9.0f, Mode_Hold, 15, 0u, 0, 0, false, 0u, 0, nullptr },   // 15: on once installed
    { "Dt_OM_Characters_Trainstation", "Dt_Trainstation", 1885760662u, 8.8f, Mode_Hold, 16, 0u, 0, 0, false, 0u, 0, nullptr },   // 16: on by 3 mission statuses
    { "LairCharacters", "LairCharacters", 1908926603u, 31.4f, Mode_Hold | Mode_Enable, 17, 1015417434u, 0, 0, false, 0u, 0, nullptr },   // 17: on at TrainstationStates_TrainstationRaidVersion 0; may be switched on
    { "Beatrix (layer56 #18)", "Beatrix's place", 1911424812u, 0.0f, Mode_Hold, 18, 0u, 0, 0, false, 0u, 0, nullptr },   // 18: on once installed
    { "Birdman (layer56 #41)", "Birdman's place", 1879658593u, 0.0f, Mode_Hold, 19, 0u, 0, 0, false, 0u, 0, nullptr },   // 19: on once installed
    { "Plastic (layer56 #30)", "Plastic's place", 1909231939u, 0.0f, Mode_Hold, 20, 0u, 0, 0, false, 3892623300u, 3, "Grid Node Anchor" },   // 20: on once installed; letting it go sets CharacterState_Plastic to 0 at 3; its OnLeave also sends an event into Grid Node Anchor's world
    { "Rebecca (layer56 #13)", "Rebecca's place", 1899340825u, 0.0f, Mode_Hold | Mode_Enable, 21, 1418020325u, 3, 3, true, 0u, 0, nullptr },   // 21: on while CharacterState_Rebecca isn't 3; may be switched on
    { "Nomad (layer56 #87)", "Nomad's place (#87)", 1912355798u, 0.0f, Mode_Hold | Mode_Enable, 22, 1913967133u, 0, 1, false, 0u, 0, nullptr },   // 22: on at CharacterState_Nomad 0-1; may be switched on
    { "Nomad (layer56 #33)", "Nomad's place (#33)", 1898801225u, 0.0f, Mode_Hold, 22, 1913967133u, 2, 3, false, 0u, 0, nullptr },   // 23: on at CharacterState_Nomad 2-3
    { "Nomad (layer56 #85)", "Nomad's place (#85)", 1895728851u, 0.0f, Mode_Hold, 22, 1913967133u, 4, 5, false, 0u, 0, nullptr },   // 24: on at CharacterState_Nomad 4-5
    { "Nomad (layer56 #28)", "Nomad's place (#28)", 1886531901u, 0.0f, Mode_Hold, 22, 1913967133u, 6, 7, false, 0u, 0, nullptr },   // 25: on at CharacterState_Nomad 6-7
    { "Nomad (layer56 #71)", "Nomad's place (#71)", 1888308916u, 0.0f, Mode_Hold, 22, 1913967133u, 8, 8, false, 0u, 0, nullptr },   // 26: on at CharacterState_Nomad 8
    { "Icarus (layer56 #1)", "Icarus's place (#1)", 1903305216u, 0.0f, Mode_Hold | Mode_Enable, 23, 3236233931u, 1, 1, false, 0u, 0, nullptr },   // 27: on at CharacterState_Icarus 1; may be switched on
    { "Icarus (layer56 #46)", "Icarus's place (#46)", 1884744304u, 0.0f, Mode_Hold, 23, 3236233931u, 2, 2, false, 0u, 0, nullptr },   // 28: on at CharacterState_Icarus 2
    { "Icarus (layer56 #27)", "Icarus's place (#27)", 1889593913u, 0.0f, Mode_Hold, 23, 3236233931u, 3, 4, false, 0u, 0, nullptr },   // 29: on at CharacterState_Icarus 3-4
    { "Icarus (layer56 #10)", "Icarus's place (#10)", 1899901463u, 0.0f, 0, 23, 3236233931u, 5, 6, false, 0u, 0, "Back in the Game" },   // 30: on at CharacterState_Icarus 5-6; its OnLeave also sends an event into Back in the Game's world; never held
    { "Icarus (layer56 #58)", "Icarus's place (#58)", 1893510553u, 0.0f, Mode_Hold, 23, 3236233931u, 7, 8, false, 3236233931u, 8, nullptr },   // 31: on at CharacterState_Icarus 7-8; letting it go sets CharacterState_Icarus to 0 at 8
    { "Icarus (layer56 #15)", "Icarus's place (#15)", 1890834970u, 0.0f, Mode_Hold, 23, 3236233931u, 9, 10, false, 0u, 0, nullptr },   // 32: on at CharacterState_Icarus 9-10
    { "Icarus (layer56 #22)", "Icarus's place (#22)", 1902572080u, 0.0f, Mode_Hold, 23, 3236233931u, 11, 11, false, 0u, 0, nullptr },   // 33: on at CharacterState_Icarus 11
    { "Icarus (layer56 #26)", "Icarus's place (#26)", 1904181817u, 0.0f, Mode_Hold, 23, 3236233931u, 12, 13, false, 0u, 0, nullptr },   // 34: on at CharacterState_Icarus 12-13
    { "Icarus (layer56 #25)", "Icarus's place (#25)", 1895540275u, 0.0f, Mode_Hold, 23, 3236233931u, 14, 14, false, 0u, 0, nullptr },   // 35: on at CharacterState_Icarus 14
    { "Icarus (layer56 #91)", "Icarus's place (#91)", 1895091426u, 0.0f, Mode_Hold, 23, 3236233931u, 15, 16, false, 0u, 0, nullptr },   // 36: on at CharacterState_Icarus 15-16
    { "Icarus (layer56 #74)", "Icarus's place (#74)", 1884737727u, 0.0f, Mode_Hold, 23, 3236233931u, 17, 17, false, 0u, 0, nullptr },   // 37: on at CharacterState_Icarus 17
  };
  const int SetCount = (int)(sizeof(Sets) / sizeof(Sets[0]));

  // The groups of Sets: a group is one sub-level, however many rows stream it (its rows are together; its first is
  // the one Homes name). MiB: its sub-level's bundle (Icarus: his hub's own; Extra says what the part his story
  // state streams in adds). Story: a story place (the layer56 hubs and the Lair), where the story guards apply.
  // Check: a test of the place's own logic, so that a take its place makes nobody for fails at once:
  // Check_Birdman, his place makes him when Birdman's Route is done (its GoldCompleted or SceneDone flag > 0) and his
  // state isn't 3; Check_IcarusMade, Icarus's makes him only at his states 1-17 [read in data: the hubs' logic, as
  // the readers dumped it 2026-11-23]. Missions: the missions linked to the place (the main level's links to its
  // sub-level and the users of its people's spawn events, as the hubs reader listed them), by their MissionName
  // (story_reads::StoryPlaceClear's list; each checked by make_catalog.py against playerprogressiondata's missions).
  // Extra: a text for the menu, or null.
  enum { Check_None, Check_Birdman, Check_IcarusMade };
  struct SetGroup
  {
    char const* Name;
    char const* Label;
    float MiB;
    bool Story;
    int Check;
    char const* const* Missions;
    int MissionCount;
    char const* Extra;
  };
  char const* const Missions_Lair[] = { "Savant Extraordinaire Briefing", "Benefactor Lair Briefing", "Benefactor Dogen Briefing" };
  char const* const Missions_Beatrix[] = { "Exit Strategy" };
  char const* const Missions_Birdman[] = { "Birdman's Delivery", "Two Pigeons With One Stone" };
  char const* const Missions_Plastic[] = { "Caught in the Web Briefing", "The Meta Grid Briefing", "Grid Node Anchor", "Benefactor Lair Briefing" };
  char const* const Missions_Rebecca[] = { "Top of the World Briefing", "Encroachment", "Vive La Resistance Briefing" };
  char const* const Missions_Nomad[] = { "Break And Entry Briefing", "Drone Works Briefing", "Mischief Maker", "Drone Works", "Old Friends Briefing", "Break And Entry" };
  char const* const Missions_Icarus[] = { "Release", "Back in the Game", "Savant Extraordinaire Getting Magrope", "Fly Trap", "Vive La Resistance", "Kingdom" };
  const SetGroup Groups[] = {
    { "Anc_Area01", "set Anc_Area01", 5.6f, false, Check_None, nullptr, 0, nullptr },   // 0
    { "Anc_Area01Transition", "set Anc_Area01Transition", 3.2f, false, Check_None, nullptr, 0, nullptr },   // 1
    { "Anc_Area02", "set Anc_Area02", 12.5f, false, Check_None, nullptr, 0, nullptr },   // 2
    { "Anc_Area03", "set Anc_Area03", 9.0f, false, Check_None, nullptr, 0, nullptr },   // 3
    { "Ct_Area04", "set Ct_Area04", 3.5f, false, Check_None, nullptr, 0, nullptr },   // 4
    { "Ct_Dreams", "set Ct_Dreams", 8.4f, false, Check_None, nullptr, 0, nullptr },   // 5
    { "Ct_Underground", "set Ct_Underground", 3.2f, false, Check_None, nullptr, 0, nullptr },   // 6
    { "Dt_Area01", "set Dt_Area01", 8.8f, false, Check_None, nullptr, 0, nullptr },   // 7
    { "Dt_Area02", "set Dt_Area02", 18.3f, false, Check_None, nullptr, 0, nullptr },   // 8
    { "Dt_Area03", "set Dt_Area03", 4.0f, false, Check_None, nullptr, 0, nullptr },   // 9
    { "Dt_Area05", "set Dt_Area05", 2.6f, false, Check_None, nullptr, 0, nullptr },   // 10
    { "Dt_Area06", "set Dt_Area06", 5.0f, false, Check_None, nullptr, 0, nullptr },   // 11
    { "Dt_Area07", "set Dt_Area07", 10.7f, false, Check_None, nullptr, 0, nullptr },   // 12
    { "Vw_Area02", "set Vw_Area02", 3.2f, false, Check_None, nullptr, 0, nullptr },   // 13
    { "Vw_Area03", "set Vw_Area03", 5.7f, false, Check_None, nullptr, 0, nullptr },   // 14
    { "Vw_Area04", "set Vw_Area04", 9.0f, false, Check_None, nullptr, 0, nullptr },   // 15
    { "Trainstation", "Dt_Trainstation", 8.8f, false, Check_None, nullptr, 0, nullptr },   // 16
    { "Lair", "LairCharacters", 31.4f, true, Check_None, Missions_Lair, 3, nullptr },   // 17
    { "Beatrix", "Beatrix's place", 3.1f, true, Check_None, Missions_Beatrix, 1, nullptr },   // 18
    { "Birdman", "Birdman's place", 34.3f, true, Check_Birdman, Missions_Birdman, 2, nullptr },   // 19
    { "Plastic", "Plastic's place", 25.7f, true, Check_None, Missions_Plastic, 4, "+7.9 MB with Aline" },   // 20
    { "Rebecca", "Rebecca's place", 22.2f, true, Check_None, Missions_Rebecca, 3, nullptr },   // 21
    { "Nomad", "Nomad's place", 11.6f, true, Check_None, Missions_Nomad, 6, nullptr },   // 22
    { "Icarus", "Icarus's place", 10.4f, true, Check_IcarusMade, Missions_Icarus, 6, "+0.4 / 17.9 / 33.7 / 17.9 MB with his story state's part (7-8 / 14 / 15-16 / 17)" },   // 23
  };
  const int GroupCount = (int)(sizeof(Groups) / sizeof(Groups[0]));

  // The story places' sub-levels: a plain spawn never asks a spawner one of them holds (SpawnerRulesNow's story).
  // The story groups' (Groups[].Story), Aline's (with Plastic's place) and Icarus's parts, each as its bundle names
  // it and the SubWorldData holding a spawner there is named (case aside)
  char const* const StoryBundles[] = {
    "levels/sp/sp_maincity/laircharacters/laircharacters",
    "levels/sp/sp_maincity/beatrix/beatrix",
    "levels/sp/sp_maincity/birdman/birdman",
    "levels/sp/sp_maincity/plastic/plastic",
    "levels/sp/sp_maincity/rebecca/rebecca",
    "levels/sp/sp_maincity/nomad/nomad",
    "levels/sp/sp_maincity/icarus/icarus",
    "levels/sp/sp_maincity/aline/aline",
    "levels/sp/sp_maincity/icarus/icarussavantextraordinaire/icarussavantextraordinaire",
    "levels/sp/sp_maincity/icarus/icarusblacknovemberhq/icarusblacknovemberhq",
    "levels/sp/sp_maincity/icarus/icarusplasticlair/icarusplasticlair",
    "levels/sp/sp_maincity/icarus/icarusrunnerslair/icarusrunnerslair",
  };
  const int StoryBundleCount = (int)(sizeof(StoryBundles) / sizeof(StoryBundles[0]));

  // The kinds whose bundle the Pose window loads by itself (route T; make_catalog.py's check_lones() re-reads each row
  // in the patched data; PoseLone.h). Template: the kind (Entries[].Name); Label: a name for the texts; FileGuid: its
  // template's partition (its ebx file's guid, as the bundle's registry keys it); Bundle: its
  // SubWorldReferenceObjectData's BundleName (heap 3 / 0 KB / grow 1); Parent: its parent's BundleName ("" the Game
  // compartment); MiB, UncMiB: its size stored and uncompressed; Chunks: its chunk count; Missions:
  // story_reads::StoryPlaceClear's list for it. DonorTemplate, DonorBody, Donors: the city alert's heli-drop spawners
  // its template is lent to (each one's data Template, its place, data + 0x50; DonorTemplate is Donors[0]'s). Weapon:
  // its template's weapon is every donor template's. Tip: its line's tooltip.
  struct LoneDonor
  {
    char const* Template;
    int Instance;         // its #N in pf_helilandanddeploy, for the log only (not its SpawnTemplateIndex: 1 on all)
    float X, Y, Z;
  };
  const int MaxLoneDonors = 4;
  // Loads over this many MB need more commit left and a quieter job queue
  const float BigLoneMiB = 64.0f;
  struct LoneKind
  {
    char const* Template;
    char const* Label;
    unsigned char FileGuid[16];
    char const* Bundle;
    char const* Parent;
    float MiB, UncMiB;
    char const* const* Missions;
    int MissionCount;
    char const* DonorTemplate;
    char const* DonorBody;
    int DonorCount;
    LoneDonor Donors[MaxLoneDonors];
    bool Weapon;
    char const* Why;
    char const* Tip;
    bool InMemory;        // its template is the game's own, in memory: no bundle; lent from a live spawner of it
                          // in the heli drop's sub-level (pose_lone::AskInMemory)
    char const* DonorWord;            // the donors' kind for the texts
    char const* OwnBody;              // the body its own spawners (Icarus: his cutscene proxies) use
    bool NeverRun;                    // made on DonorBody, not OwnBody: a pairing the game never runs
    int Chunks;
    char const* const* AlsoIn;        // other rows' bundles holding its template: a load of one serves it
    int AlsoInCount;
    char const* LendTip;              // its tooltip's second part, the donor set's (nullptr: none)
    bool Cloth;                       // its look has cloth made for another skeleton than the one it gets
    bool KeepForWeapon;               // its weapon, only in its bundle, can be left in the world
    int LendBody;                     // OwnBody is lent with the template from this [Pose] OwnBodies on (0: never)
    unsigned char BodyGuid[16];       // OwnBody's file guid, as the registry keys it (LendBody 0: zeros)
  };
  char const* const LendTipProtector = "It is made by one of the city alert's four heli-drop Protector spawners (MaxCount -1), its template (and its own body, where it has one) lent to it; they also make the plain Protectors. While all four are lent, the next of another kind takes over one of them and those made stay; while plain Protectors hold them, it waits. Its spawn sets off that spawner's OnSpawned links. A heli drop of the game's own there makes its plain ones: what's lent is put back first, and yours stays. What was lent is put back once its character goes at the latest, and the bundle let go 3-6 s after the last one made from it (its line says when it is kept longer). As far as read, a save made while it lives doesn't keep it. Not while a mission runs, starts or stops, at a loading screen, while Faith is dead or loading, or while the replay holds bundles. No lifetime count is used up; nothing is written to the story.";
  char const* const LendTipEnforcer = "It is made by one of the city alert's four heli-drop Enforcer spawners (MaxCount -1), its template (and its own body, where it has one) lent while it lives; they also make the plain Enforcers, so while all four have one out the next of another kind waits, with nothing loaded. Its spawn sets off that spawner's OnSpawned links. A heli drop of the game's own there makes its plain ones: what's lent is put back first, and yours stays. What was lent is put back once its character goes at the latest, and the bundle let go 3-6 s after the last one made from it (its line says when it is kept longer). As far as read, a save made while it lives doesn't keep it. Not while a mission runs, starts or stops, at a loading screen, while Faith is dead or loading, or while the replay holds bundles. No lifetime count is used up; nothing is written to the story.";
  char const* const Missions_Lone0[] = { "Encroachment" };
  char const* const AlsoIn_Lone1[] = { "Levels/SP/SP_MainCity/SavantExtraordinaireGetRope/SavantExtraordinaireGetRope2", "Levels/SP/SP_MainCity/BackInTheGame", "Levels/SP/SP_MainCity/Release" };
  char const* const Missions_Lone2[] = { "Savant Extraordinaire Getting Magrope" };
  char const* const AlsoIn_Lone2[] = { "Levels/SP/SP_MainCity/BackInTheGame", "Levels/SP/SP_MainCity/Release" };
  char const* const Missions_Lone3[] = { "Savant Extraordinaire Meeting Plastic" };
  char const* const AlsoIn_Lone3[] = { "Levels/SP/SP_MainCity/TheShard" };
  char const* const Missions_Lone4[] = { "Old Friends" };
  char const* const Missions_Lone6[] = { "Break And Entry" };
  char const* const Missions_Lone7[] = { "Back in the Game" };
  char const* const Missions_Lone8[] = { "Back in the Game" };
  char const* const Missions_Lone9[] = { "Benefactor" };
  char const* const Missions_Lone10[] = { "The Shard" };
  char const* const Missions_Lone11[] = { "Kingdom" };
  char const* const AlsoIn_Lone11[] = { "Levels/SP/SP_MainCity/Release" };
  char const* const Missions_Lone12[] = { "Release" };
  char const* const Missions_Lone13[] = { "Release" };
  char const* const Missions_Lone14[] = { "Release" };
  const LoneKind Lones[] = {
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector_NoHelmet", "Encroachment",
      { 0xC6, 0xA3, 0x7B, 0x58, 0x62, 0x01, 0x1A, 0x49, 0xAF, 0xE1, 0x09, 0xD1, 0xC1, 0xF2, 0xBB, 0xE6 },
      "Levels/SP/SP_MainCity/Encroachment", "", 39.51f, 41.98f, Missions_Lone0, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      true, nullptr,
      "Encroachment's own Protector without the helmet: its look and its melee timings; the same baton, body and voice as Protector. Its bundle (Levels/SP/SP_MainCity/Encroachment, 39.5 MB, 42.0 MB unpacked) is loaded by itself (no mission world is made). Waits with under 2 GB of Windows' commit left, as every spawn does. Made in game once (12-01, an earlier build): in after 0.2 s, made and placed; its look not checked by eye yet. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/aimelee/aimelee", false, 342, nullptr, 0,
      LendTipProtector, false, false, 0,
      { 0 } },   // 0: Protector (no helmet) (4 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus", "Icarus's hub part (his states 7-8)",
      { 0x17, 0xB6, 0x03, 0x39, 0xAF, 0x81, 0xBA, 0x42, 0x9A, 0xC9, 0x6D, 0x60, 0xC4, 0xEB, 0xD8, 0x5F },
      "Levels/SP/SP_MainCity/Icarus/IcarusSavantExtraordinaire/IcarusSavantExtraordinaire", "Levels/SP/SP_MainCity/Icarus/Icarus", 0.38f, 0.49f, Missions_Icarus, 6,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Icarus as the story shows him, on the body his cutscenes use (ainpc): passive and unarmed. Its bundle is then kept till the level is reloaded or left. Spawn loads Getting Magrope's bundle (Levels/SP/SP_MainCity/SavantExtraordinaireGetRope/SavantExtraordinaireGetRope2, 10.8 MB, 13.1 MB unpacked) by itself (no mission world is made); his hub part (0.4 MB) only by the Diagnostics test, while his hub is in. If the tools hold BackInTheGame or Release, that is used: nothing is loaded. Waits with under 2 GB of Windows' commit left, as every spawn does. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc", false, 0, AlsoIn_Lone1, 3,
      LendTipProtector, false, false, 2,
      { 0x64, 0x04, 0x54, 0xC5, 0xBC, 0x7D, 0xD1, 0x4C, 0xAA, 0x71, 0x26, 0x09, 0xD6, 0x72, 0xA3, 0x74 } },   // 1: Icarus (7 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus", "Savant Extraordinaire Getting Magrope",
      { 0x17, 0xB6, 0x03, 0x39, 0xAF, 0x81, 0xBA, 0x42, 0x9A, 0xC9, 0x6D, 0x60, 0xC4, 0xEB, 0xD8, 0x5F },
      "Levels/SP/SP_MainCity/SavantExtraordinaireGetRope/SavantExtraordinaireGetRope2", "", 10.79f, 13.08f, Missions_Lone2, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Icarus as the story shows him, on the body his cutscenes use (ainpc): passive and unarmed. Its bundle is then kept till the level is reloaded or left. Spawn loads Getting Magrope's bundle (Levels/SP/SP_MainCity/SavantExtraordinaireGetRope/SavantExtraordinaireGetRope2, 10.8 MB, 13.1 MB unpacked) by itself (no mission world is made); his hub part (0.4 MB) only by the Diagnostics test, while his hub is in. If the tools hold BackInTheGame or Release, that is used: nothing is loaded. Waits with under 2 GB of Windows' commit left, as every spawn does. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc", false, 121, AlsoIn_Lone2, 2,
      LendTipProtector, false, false, 2,
      { 0x64, 0x04, 0x54, 0xC5, 0xBC, 0x7D, 0xD1, 0x4C, 0xAA, 0x71, 0x26, 0x09, 0xD6, 0x72, 0xA3, 0x74 } },   // 2: Icarus (7 look parts)
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Cat", "Savant Extraordinaire Meeting Plastic",
      { 0xE7, 0xFA, 0x6C, 0x59, 0x5F, 0x3F, 0xF8, 0x4E, 0x90, 0xA3, 0x66, 0xE4, 0xB5, 0xFC, 0x3C, 0x12 },
      "Levels/SP/SP_MainCity/SavantExtraordinaireMeetingPlastic/SavantExtraordinaireMeetingPlastic", "", 10.14f, 12.48f, Missions_Lone3, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Cat (Plastic's scene), on her own body (ainpc_spec_female): passive and unarmed, as in her mission. Its bundle is then kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/SavantExtraordinaireMeetingPlastic/SavantExtraordinaireMeetingPlastic, 10.1 MB, 12.5 MB unpacked) is loaded by itself (no mission world is made). If the tools hold TheShard, that is used: nothing is loaded. Waits with under 2 GB of Windows' commit left, as every spawn does. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc_spec_female", false, 66, AlsoIn_Lone3, 1,
      LendTipProtector, false, false, 1,
      { 0xC6, 0x79, 0xA6, 0x2B, 0x96, 0xF2, 0xF1, 0x41, 0x96, 0x34, 0xAB, 0xEC, 0x24, 0x11, 0xD5, 0xE4 } },   // 3: Cat (7 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_LowCaste_02", "Old Friends",
      { 0xB7, 0xA3, 0xF7, 0xC8, 0x02, 0x4C, 0xE2, 0x48, 0x87, 0x6B, 0x96, 0x9F, 0x2F, 0xC7, 0xCC, 0x4D },
      "Levels/SP/SP_MainCity/OldFriends/OldFriends", "", 27.65f, 29.90f, Missions_Lone4, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Old Friends' man, on his own body (ainpc): passive and unarmed, as in his mission. Its bundle is then kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/OldFriends/OldFriends, 27.6 MB, 29.9 MB unpacked) is loaded by itself (no mission world is made). Waits with under 2 GB of Windows' commit left, as every spawn does. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc", false, 319, nullptr, 0,
      LendTipProtector, false, false, 2,
      { 0x64, 0x04, 0x54, 0xC5, 0xBC, 0x7D, 0xD1, 0x4C, 0xAA, 0x71, 0x26, 0x09, 0xD6, 0x72, 0xA3, 0x74 } },   // 4: Low-caste man 02 (1 look parts)
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Sentinel", "the heli drop's own (from memory)",
      { 0x5D, 0x3E, 0x31, 0xC1, 0x7C, 0xD1, 0x31, 0x43, 0xA8, 0xFB, 0xE9, 0x0C, 0xB3, 0x7E, 0x5A, 0x1D },
      "", "", 0.00f, 0.00f, nullptr, 0,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Sentinel is made by one of the city alert's four heli-drop Protector spawners (MaxCount -1, the same body) with Sentinel's template lent to it, from memory: the template is the one the same heli drop's four Sentinel spawners make (MaxCount 1 each, one spawn each: none of them is asked), taken from one of them in the same sub-level; it's in the city level's own bundle. No bundle is loaded. Those four Protector spawners also make the plain Protectors and the kinds whose bundle is loaded: while all four are lent, the next kind takes one over, if no plain one holds it. The first of its source spawner or its donor the game destroys puts the lend back and takes it out, as does a loading screen or a mission; the game's window closing takes it out, the lend put back as its character goes if the server still updates. Its Spawn sets off what a plain Protector's from that spawner does (its OnSpawned and its links in the heli drop's prefab). A heli drop of the game's own there makes its own Protector: the template is put back first. Remove takes it out; the template is put back once its character is gone. As far as read, a save made while it lives doesn't keep it. No lifetime count is used up (the spawner's saved SpawnCount still goes up by one, as for any spawn); the tools write nothing to the story. Not while a mission runs, starts or stops, at a loading screen, or while Faith is dead or loading. The window lists it with the kinds whose bundle is loaded on Spawn, as \"already in memory\" (\"Spawn it from memory\"): nothing is loaded, and no Diagnostics bundle test is offered. Made and taken out in game (12-08) without a crash. This way of making it is new: back up your saves first.", true,
      "Protector", "characters/aimelee/aimelee", false, 0, nullptr, 0,
      nullptr, false, false, 0,
      { 0 } },   // 5: Sentinel (1 look parts)
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector_NoHelmet_NoBaton", "Break And Entry",
      { 0x3E, 0x42, 0x1A, 0x1B, 0x98, 0x72, 0x6F, 0x44, 0xAA, 0x92, 0x1A, 0xCA, 0x1B, 0xFA, 0xB7, 0x49 },
      "Levels/SP/SP_MainCity/BreakAndEntry", "", 15.79f, 16.93f, Missions_Lone6, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Break And Entry's Protector without helmet or baton, made by the game only on ainpc_spec_enemy (a body that doesn't fight); here on the Protector's body (aimelee), where it fights; whether it shows a baton isn't known. Its bundle (Levels/SP/SP_MainCity/BreakAndEntry, 15.8 MB, 16.9 MB unpacked) is loaded by itself (no mission world is made). Waits with under 2 GB of Windows' commit left, as every spawn does. Not tried in game. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc_spec_enemy", true, 194, nullptr, 0,
      LendTipProtector, false, false, 0,
      { 0 } },   // 6: Protector (no helmet, no baton) (4 look parts)
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_OmnistatAgent", "Back in the Game",
      { 0xD5, 0x3E, 0xAD, 0xA6, 0x7B, 0x25, 0xDB, 0x42, 0xBD, 0x27, 0xF5, 0xBA, 0x0E, 0xFC, 0x29, 0x97 },
      "Levels/SP/SP_MainCity/BackInTheGame", "", 133.11f, 145.06f, Missions_Lone7, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Back in the Game's Omnistat agent (Sentinel AI, a knife, 8 HP), made by the game only on ainpc_spec_enemy (scripted); here on the Protector's body (aimelee), where it fights. Its bundle (Levels/SP/SP_MainCity/BackInTheGame, 133.1 MB, 145.1 MB unpacked) is loaded by itself (no mission world is made). One load serves Enforcer dummy (light helmet, 1 HP), Icarus too. A big load: refused under 4.3 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 1212 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Made and taken out in game (12-08) without a crash. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc_spec_enemy", true, 1212, nullptr, 0,
      LendTipProtector, false, false, 0,
      { 0 } },   // 7: Omnistat agent (3 look parts)
    { "characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_EnforcerDummy_LightHelmet_1HP", "Back in the Game",
      { 0x01, 0xD0, 0x27, 0x3B, 0xE4, 0x32, 0x83, 0x40, 0xA4, 0x2F, 0x2F, 0x2C, 0x92, 0xBD, 0xDE, 0x1C },
      "Levels/SP/SP_MainCity/BackInTheGame", "", 133.11f, 145.06f, Missions_Lone8, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", "characters/airanged/airanged", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", 1, 2.149f, 0.095f, 0.480f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer02", 3, -3.271f, 0.000f, -0.030f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer02", 6, 2.149f, 0.095f, -0.418f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIRanged_Enforcer01", 9, -3.290f, 0.000f, 1.006f } },
      true, nullptr,
      "Back in the Game's training dummy (RangedDummy AI, the Enforcers' gun, 1 HP), made by the game only on ainpc_spec_enemy; here on the Enforcers' body (airanged): whether it stands still or shoots isn't known. Its bundle (Levels/SP/SP_MainCity/BackInTheGame, 133.1 MB, 145.1 MB unpacked) is loaded by itself (no mission world is made). One load serves Icarus, Omnistat agent too. A big load: refused under 4.3 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 1212 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game. This way of making it is new: back up your saves first.", false,
      "Enforcer", "characters/ainpc/ainpc_spec_enemy", true, 1212, nullptr, 0,
      LendTipEnforcer, false, false, 0,
      { 0 } },   // 8: Enforcer dummy (light helmet, 1 HP) (3 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Construction_Worker_01", "Benefactor",
      { 0x06, 0x73, 0xD1, 0xCE, 0x99, 0x75, 0x66, 0x4B, 0x8C, 0x40, 0xB6, 0xD7, 0xD3, 0x21, 0x6D, 0x4B },
      "Levels/SP/SP_MainCity/Benefactor", "", 107.02f, 143.04f, Missions_Lone9, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Benefactor's worker, on his own body (ainpc): passive and unarmed, as in his mission. Its bundle is then kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/Benefactor, 107.0 MB, 143.0 MB unpacked) is loaded by itself (no mission world is made). A big load: refused under 4.3 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 873 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc", false, 873, nullptr, 0,
      LendTipProtector, false, false, 2,
      { 0x64, 0x04, 0x54, 0xC5, 0xBC, 0x7D, 0xD1, 0x4C, 0xAA, 0x71, 0x26, 0x09, 0xD6, 0x72, 0xA3, 0x74 } },   // 9: Construction worker 01 (8 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Gabriel", "The Shard",
      { 0xA5, 0xCA, 0xAA, 0xF8, 0x1C, 0x7C, 0x97, 0x40, 0x8B, 0x1D, 0x93, 0xF2, 0xFC, 0x5E, 0x6B, 0xE2 },
      "Levels/SP/SP_MainCity/TheShard", "", 131.05f, 144.18f, Missions_Lone10, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Gabriel (The Shard), on his own body (ainpc_spec_male): passive and unarmed, as in his mission. Its bundle is then kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/TheShard, 131.1 MB, 144.2 MB unpacked) is loaded by itself (no mission world is made). One load serves Cat too. A big load: refused under 4.3 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 907 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc_spec_male", false, 907, nullptr, 0,
      LendTipProtector, false, false, 2,
      { 0x82, 0x34, 0x42, 0xE1, 0xA1, 0xF1, 0x88, 0x4A, 0xB5, 0x7A, 0xD2, 0x43, 0x7B, 0x03, 0x75, 0x3B } },   // 10: Gabriel (5 look parts)
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_NoGlasses", "Kingdom",
      { 0x5C, 0x43, 0x66, 0xC5, 0xDB, 0xCD, 0x55, 0x4F, 0xB8, 0xD0, 0xD2, 0x69, 0x2B, 0x01, 0x7D, 0x13 },
      "Levels/SP/SP_MainCity/Kingdom", "", 84.93f, 90.19f, Missions_Lone11, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Icarus without glasses, on the body his cutscenes use (ainpc): passive and unarmed. Its bundle is then kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/Kingdom, 84.9 MB, 90.2 MB unpacked) is loaded by itself (no mission world is made). If the tools hold Release, that is used: nothing is loaded. A big load: refused under 4.2 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 781 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game on its own body. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/ainpc/ainpc", false, 781, AlsoIn_Lone11, 1,
      LendTipProtector, false, false, 2,
      { 0x64, 0x04, 0x54, 0xC5, 0xBC, 0x7D, 0xD1, 0x4C, 0xAA, 0x71, 0x26, 0x09, 0xD6, 0x72, 0xA3, 0x74 } },   // 11: Icarus (no glasses) (6 look parts)
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_defaultHP", "Release",
      { 0x46, 0x9C, 0xDE, 0xFF, 0x14, 0xEF, 0xC0, 0x44, 0x97, 0xF2, 0x7B, 0x0A, 0xCC, 0x83, 0xF0, 0x0E },
      "Levels/SP/SP_MainCity/Release", "", 352.77f, 405.32f, Missions_Lone12, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Release's Echo (its baton, 3 HP), made by the game only on aimelee_echo; here on the Protector's body (aimelee): it may deal real damage (its own body's only melee setting deals 0); its template has no voice labels (what this body does with none isn't known); Echo's effects and 120 s corpse are missing. Its baton is only in Release and may stay after it dies: the bundle is kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/Release, 352.8 MB, 405.3 MB unpacked) is loaded by itself (no mission world is made). One load serves Echo (low health), Echo (medium health), Icarus, Icarus (no glasses) too. A big load: refused under 4.8 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 2619 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/aimelee/aimelee_echo", true, 2619, nullptr, 0,
      LendTipProtector, false, true, 0,
      { 0 } },   // 12: Echo (default health) (3 look parts)
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_lowHP", "Release",
      { 0x1A, 0xD6, 0xCC, 0xEB, 0x3B, 0xD7, 0x27, 0x40, 0xB4, 0xB1, 0xC3, 0xDA, 0x60, 0xF8, 0x54, 0xA1 },
      "Levels/SP/SP_MainCity/Release", "", 352.77f, 405.32f, Missions_Lone13, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Release's Echo (its baton, 1 HP), made by the game only on aimelee_echo; here on the Protector's body (aimelee): it may deal real damage (its own body's only melee setting deals 0); its template has no voice labels (what this body does with none isn't known); Echo's effects and 120 s corpse are missing. Its baton is only in Release and may stay after it dies: the bundle is kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/Release, 352.8 MB, 405.3 MB unpacked) is loaded by itself (no mission world is made). One load serves Echo (default health), Echo (medium health), Icarus, Icarus (no glasses) too. A big load: refused under 4.8 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 2619 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Not tried in game. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/aimelee/aimelee_echo", true, 2619, nullptr, 0,
      LendTipProtector, false, true, 0,
      { 0 } },   // 13: Echo (low health) (3 look parts)
    { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Echo_mediumHP", "Release",
      { 0x25, 0x9C, 0x0F, 0xA5, 0xD9, 0x0C, 0x20, 0x4D, 0x97, 0xB3, 0xE4, 0xA8, 0xE0, 0xBF, 0x43, 0x5F },
      "Levels/SP/SP_MainCity/Release", "", 352.77f, 405.32f, Missions_Lone14, 1,
      "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", "characters/aimelee/aimelee", 4,
      { { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 4, -3.265f, 0.000f, 3.894f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 8, 2.426f, 0.000f, 3.614f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 10, -3.274f, 0.000f, 2.875f }, { "Characters/SpawnTemplates/Enemy/SpawnTemplate_AIMelee_Protector", 13, 2.388f, 0.000f, 2.675f } },
      false, nullptr,
      "Release's Echo (its baton, 2 HP), made by the game only on aimelee_echo; here on the Protector's body (aimelee): it may deal real damage (its own body's only melee setting deals 0); its template has no voice labels (what this body does with none isn't known); Echo's effects and 120 s corpse are missing. Its baton is only in Release and may stay after it dies: the bundle is kept till the level is reloaded or left. Its bundle (Levels/SP/SP_MainCity/Release, 352.8 MB, 405.3 MB unpacked) is loaded by itself (no mission world is made). One load serves Echo (default health), Echo (low health), Icarus, Icarus (no glasses) too. A big load: refused under 4.8 GB of Windows' commit left (4 GB plus twice unpacked); it waits up to 60 s for the job queue under a quarter; its time isn't known (largest tried before 12-06: 39.5 MB, 0.2 s). Its 2619 chunks could fill the game's job queue (1024; a full one hung the game on 10-25): asked only with the tools' guard for a full one in, which held when the game filled it (at most 38 jobs over it); the game itself has loaded it with the guard in, only the tools' load is untried. Made and taken out in game (12-08) without a crash. This way of making it is new: back up your saves first.", false,
      "Protector", "characters/aimelee/aimelee_echo", true, 2619, nullptr, 0,
      LendTipProtector, false, true, 0,
      { 0 } },   // 14: Echo (medium health) (3 look parts)
  };
  const int LoneCount = (int)(sizeof(Lones) / sizeof(Lones[0]));

  // Every placed spawner of the made-once, open-world and story kinds in the data (the patched data's scan): a
  // props zone's (Home_Zone: Zone its bundle name), a character set's (Home_Set: Set its index in Sets, a story
  // place's its group's first row; Aline's is Plastic's place's, as hers streams in with it) or another
  // sub-level's (Home_Other: a mission's; Sub its name), at its place in the data; and Nomad's and Icarus's hubs'
  // AlternateSpawn places (Home_Set): his spawner's own and the ones the hub's teleports move him to, by his story
  // state (Nomad 5, Icarus 13). A taken one is told by the nearest of its kind's homes. MiB: the zone's or set's
  // bundle (a set home's: its group's, Aline's with hers added; 0 other).
  enum HomeKind { Home_Zone, Home_Set, Home_Other };
  struct TakeHome
  {
    char const* Template;   // as Entries[].Name
    int Kind;
    char const* Zone;
    int Set;
    char const* Sub;
    float X, Y, Z;
    float MiB;
  };
  const TakeHome Homes[] = {
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Aline", Home_Set, nullptr, 20, "aline", 427.3f, 85.4f, 388.4f, 33.6f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Aline_Prisoner", Home_Zone, "591", -1, "centralcityprops_zs_zs_591", -193.7f, -162.0f, 954.9f, 53.5f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Aline_Prisoner", Home_Zone, "591", -1, "centralcityprops_zs_zs_591", -193.7f, -162.0f, 954.9f, 53.5f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Beatrix", Home_Set, nullptr, 18, "beatrix", 1096.4f, 69.1f, -20.8f, 3.1f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Other, nullptr, -1, "flytrap", -300.0f, -46.0f, 754.0f, 0.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Set, nullptr, 7, "dt_om_characters_area01", -173.2f, 66.6f, 427.1f, 8.8f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Set, nullptr, 8, "dt_om_characters_area02", -514.4f, 53.6f, 329.0f, 18.3f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Set, nullptr, 11, "dt_om_characters_area06", -174.1f, 65.5f, 14.8f, 5.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Set, nullptr, 11, "dt_om_characters_area06", -99.9f, 45.8f, -2.9f, 5.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02", Home_Set, nullptr, 16, "dt_om_characters_trainstation", -30.1f, 40.4f, 609.9f, 8.8f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02_Gun", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -297.4f, -46.0f, 755.3f, 28.9f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_02_Gun", Home_Zone, "596", -1, "centralcityprops_zs_zs_596", -274.1f, -41.4f, 724.6f, 15.2f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03", Home_Other, nullptr, -1, "flytrap", -299.7f, -45.9f, 755.2f, 0.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03", Home_Set, nullptr, 5, "ct_om_characters_dreams", -488.1f, 59.7f, 471.7f, 8.4f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03", Home_Set, nullptr, 8, "dt_om_characters_area02", -565.4f, 65.2f, 323.4f, 18.3f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03_Gun", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -322.3f, -46.3f, 781.0f, 28.9f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_03_Gun", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -297.9f, -45.9f, 756.3f, 28.9f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Black_November_04", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -299.2f, -46.0f, 754.2f, 28.9f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Dogen_Henchwoman", Home_Other, nullptr, -1, "dogenhenchmen", 2.5f, 61.4f, 210.9f, 0.0f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Dogen_Henchwoman", Home_Set, nullptr, 2, "anc_om_characters_area02", 381.1f, 74.4f, 208.9f, 12.5f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Dogen_Henchwoman", Home_Set, nullptr, 8, "dt_om_characters_area02", -511.7f, 60.2f, 227.1f, 18.3f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Dogen_Henchwoman", Home_Set, nullptr, 9, "dt_om_characters_area03", -353.9f, 70.4f, 158.4f, 4.0f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste01", Home_Set, nullptr, 1, "anc_om_characters_area01transition", 222.9f, 53.8f, 485.7f, 3.2f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste01", Home_Set, nullptr, 13, "vw_om_characters_area02", 790.2f, 39.7f, -294.4f, 3.2f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste01", Home_Set, nullptr, 14, "vw_om_characters_area03", 853.0f, 69.1f, -79.1f, 5.7f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste02", Home_Set, nullptr, 14, "vw_om_characters_area03", 726.7f, 71.2f, -151.4f, 5.7f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste03", Home_Set, nullptr, 8, "dt_om_characters_area02", -542.8f, 57.5f, 336.6f, 18.3f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste03", Home_Set, nullptr, 12, "dt_om_characters_area07", 164.7f, 61.5f, 37.5f, 10.7f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_HighCaste03", Home_Set, nullptr, 15, "vw_om_characters_area04", 1201.8f, 54.4f, -276.2f, 9.0f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_MidCaste_01", Home_Set, nullptr, 11, "dt_om_characters_area06", -153.1f, 61.4f, 49.6f, 5.0f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_MidCaste_02", Home_Set, nullptr, 16, "dt_om_characters_trainstation", 5.8f, 57.5f, 229.3f, 8.8f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Plastic", Home_Set, nullptr, 20, "plastic", 426.2f, 85.5f, 396.9f, 25.7f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Rebecca", Home_Other, nullptr, -1, "vivelaresistance", -307.9f, 9.8f, 747.9f, 0.0f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Rebecca", Home_Set, nullptr, 21, "rebecca", -308.9f, -45.7f, 744.0f, 22.2f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_02", Home_Set, nullptr, 3, "anc_om_characters_area03", 528.8f, 64.0f, 56.1f, 9.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_02", Home_Set, nullptr, 3, "anc_om_characters_area03", 575.0f, 73.0f, 23.5f, 9.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_02", Home_Set, nullptr, 17, "laircharacters", -11.3f, 69.2f, 311.1f, 31.4f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_03", Home_Other, nullptr, -1, "caughtintheweb", 258.9f, 80.6f, 497.5f, 0.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_03", Home_Set, nullptr, 2, "anc_om_characters_area02", 213.3f, 79.4f, 250.5f, 12.5f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_03", Home_Set, nullptr, 17, "laircharacters", -9.8f, 69.2f, 311.4f, 31.4f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_03", Home_Zone, "237", -1, "centralcityprops_zs_zs_237", -522.5f, 62.9f, 232.4f, 26.4f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_04", Home_Zone, "673", -1, "centralcityprops_zs_zs_673", 1146.1f, 90.0f, -370.7f, 22.7f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_05", Home_Set, nullptr, 3, "anc_om_characters_area03", 386.3f, 62.0f, 88.6f, 9.0f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_05", Home_Set, nullptr, 17, "laircharacters", -14.6f, 69.2f, 312.3f, 31.4f },
    { "Characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Runner_05", Home_Zone, "423", -1, "centralcityprops_zs_zs_423", 610.1f, 85.7f, 75.8f, 23.4f },
    { "characters/SpawnTemplates/Female/SpawnTemplate_AIFemale_Vendor", Home_Zone, "134", -1, "centralcityprops_zs_zs_134", 1116.2f, 89.6f, -0.7f, 24.3f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Birdman", Home_Set, nullptr, 19, "birdman", 47.9f, 82.2f, -17.1f, 34.3f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "sanctuary", -269.1f, -41.5f, 715.6f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "vivelaresistance", -308.6f, 9.8f, 748.8f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "vivelaresistance", -307.1f, 9.8f, 750.5f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "vivelaresistance", -306.8f, 9.8f, 747.2f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "vivelaresistance", -306.2f, 9.8f, 749.6f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Other, nullptr, -1, "vivelaresistance", -305.4f, 9.8f, 748.5f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Set, nullptr, 7, "dt_om_characters_area01", -236.4f, 64.0f, 403.4f, 8.8f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Set, nullptr, 8, "dt_om_characters_area02", -374.6f, 39.7f, 204.4f, 18.3f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Set, nullptr, 12, "dt_om_characters_area07", 139.3f, 55.0f, 79.6f, 10.7f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -300.7f, -46.0f, 756.5f, 28.9f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01_Gun", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -322.1f, -46.3f, 779.5f, 28.9f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_01_Gun", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -302.9f, -46.0f, 759.5f, 28.9f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", Home_Set, nullptr, 6, "ct_om_characters_underground", -318.9f, -46.0f, 762.0f, 3.2f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", Home_Set, nullptr, 6, "ct_om_characters_underground", -291.4f, -46.0f, 753.6f, 3.2f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", Home_Set, nullptr, 12, "dt_om_characters_area07", -4.3f, 53.8f, -18.2f, 10.7f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", Home_Set, nullptr, 16, "dt_om_characters_trainstation", -75.0f, 52.2f, 303.3f, 8.8f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_02", Home_Set, nullptr, 15, "vw_om_characters_area04", 1197.2f, 56.6f, -355.8f, 9.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_03", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -301.3f, -46.0f, 755.8f, 28.9f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Black_November_04", Home_Zone, "595", -1, "centralcityprops_zs_zs_595", -292.4f, -46.0f, 758.2f, 28.9f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 0, "anc_om_characters_area01", 306.2f, 70.0f, 472.6f, 5.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 2, "anc_om_characters_area02", 179.9f, 76.8f, 280.4f, 12.5f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 2, "anc_om_characters_area02", 299.0f, 69.2f, 363.5f, 12.5f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 3, "anc_om_characters_area03", 455.4f, 71.9f, 174.3f, 9.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 4, "ct_om_characters_area04", -392.4f, 9.8f, 727.9f, 3.5f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_DogenHenchman_01", Home_Set, nullptr, 5, "ct_om_characters_dreams", -448.8f, 66.3f, 473.4f, 8.4f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste01", Home_Set, nullptr, 2, "anc_om_characters_area02", 331.4f, 72.5f, 183.1f, 12.5f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste01", Home_Set, nullptr, 10, "dt_om_characters_area05", -268.5f, -0.1f, 38.4f, 2.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste01", Home_Set, nullptr, 15, "vw_om_characters_area04", 1143.5f, 58.9f, -210.0f, 9.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste02", Home_Set, nullptr, 0, "anc_om_characters_area01", 406.8f, 67.4f, 470.3f, 5.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste02", Home_Set, nullptr, 3, "anc_om_characters_area03", 570.2f, 65.4f, 23.8f, 9.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste02", Home_Set, nullptr, 16, "dt_om_characters_trainstation", -16.5f, 43.5f, 589.4f, 8.8f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste02", Home_Set, nullptr, 14, "vw_om_characters_area03", 725.7f, 87.7f, -96.9f, 5.7f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", Home_Set, nullptr, 0, "anc_om_characters_area01", 391.1f, 91.0f, 535.3f, 5.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", Home_Set, nullptr, 5, "ct_om_characters_dreams", -402.3f, 54.6f, 494.2f, 8.4f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", Home_Set, nullptr, 8, "dt_om_characters_area02", -459.1f, 56.5f, 280.7f, 18.3f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", Home_Set, nullptr, 14, "vw_om_characters_area03", 897.2f, 77.4f, -66.7f, 5.7f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_HighCaste03", Home_Set, nullptr, 15, "vw_om_characters_area04", 1162.7f, 58.9f, -273.1f, 9.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -461.7f, -10.8f, 805.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -310.4f, -45.6f, 750.2f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -256.3f, 58.0f, 83.2f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -203.7f, -35.1f, 672.5f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -162.7f, 65.4f, -29.1f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -41.8f, 48.0f, 320.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -31.1f, 30.7f, 836.2f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -18.9f, 69.3f, 282.3f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", -4.3f, 48.0f, 335.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 39.1f, 27.7f, 882.8f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 102.1f, -0.3f, 1130.2f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 111.4f, -0.2f, 1167.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 111.4f, -0.1f, 1167.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 112.6f, -0.3f, 1161.0f, 10.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Icarus_Collision", Home_Set, nullptr, 27, "icarus", 426.7f, 85.4f, 398.6f, 10.4f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_MidCaste01", Home_Set, nullptr, 12, "dt_om_characters_area07", -29.5f, 61.4f, 11.1f, 10.7f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Noah", Home_Set, nullptr, 17, "laircharacters", -33.7f, 69.2f, 289.1f, 31.4f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -525.8f, 62.9f, 229.8f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -394.1f, 75.2f, 360.2f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -268.2f, 54.1f, 373.2f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -102.9f, 62.1f, 203.7f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -102.9f, 62.1f, 203.7f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -102.9f, 62.1f, 203.7f, 11.6f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Nomad", Home_Set, nullptr, 22, "nomad", -85.0f, 60.0f, 52.1f, 11.6f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", Home_Other, nullptr, -1, "owph3dtoppmiss06", -437.4f, 41.1f, 197.8f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", Home_Other, nullptr, -1, "owph4ancoppmiss07", 346.8f, 63.3f, 500.1f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", Home_Other, nullptr, -1, "owph5ancoppmiss06", 565.2f, 66.6f, 65.2f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", Home_Other, nullptr, -1, "prebitgambientcharacters", 62.5f, 52.7f, 67.0f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_01", Home_Set, nullptr, 17, "laircharacters", -12.6f, 69.2f, 308.3f, 31.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "owph2dtoppmiss01", -89.8f, 54.9f, 18.7f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "owph4ancoppmiss04", 395.0f, 60.1f, 283.6f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "owph5ancoppmiss05", 432.7f, 81.1f, 182.4f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "prebitgambientcharacters", 65.0f, 62.9f, 25.0f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "release", 81.6f, 6.0f, 1171.0f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Other, nullptr, -1, "release", 106.0f, -0.3f, 1185.7f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Set, nullptr, 7, "dt_om_characters_area01", -199.4f, 54.5f, 270.4f, 8.8f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Set, nullptr, 17, "laircharacters", -12.9f, 69.3f, 309.5f, 31.4f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_02", Home_Zone, "625", -1, "centralcityprops_zs_zs_625", -423.2f, 9.8f, 803.8f, 3.5f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_03", Home_Other, nullptr, -1, "owph4ancoppmiss03", 290.8f, 61.4f, 241.4f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_03", Home_Other, nullptr, -1, "prebitgambientcharacters", 63.7f, 52.7f, 67.6f, 0.0f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_03", Home_Set, nullptr, 8, "dt_om_characters_area02", -369.4f, 49.6f, 335.7f, 18.3f },
    { "Characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Runner_03", Home_Zone, "642", -1, "centralcityprops_zs_zs_642", -171.7f, 68.1f, -40.0f, 21.4f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -215.0f, 41.0f, -153.4f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -208.9f, 0.6f, -145.9f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -203.8f, 158.7f, -163.6f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -200.1f, 35.8f, -143.8f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -188.9f, 51.2f, -166.9f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -185.3f, 76.8f, -158.3f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -184.5f, 76.8f, -156.9f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -174.5f, 87.0f, -137.3f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -170.0f, 138.2f, -129.6f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "backinthegame", -164.1f, 51.2f, -133.6f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Other, nullptr, -1, "droneworks", -614.7f, 65.4f, 322.3f, 0.0f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_01", Home_Set, nullptr, 2, "anc_om_characters_area02", 288.8f, 79.1f, 143.1f, 12.5f },
    { "characters/SpawnTemplates/Male/SpawnTemplate_AIMale_Scientist_02", Home_Set, nullptr, 12, "dt_om_characters_area07", 179.2f, 60.2f, -77.5f, 10.7f },
  };
  const int HomeCount = (int)(sizeof(Homes) / sizeof(Homes[0]));
}
