# Mini-game rewards

Mini-game rewards come from three places:

1. **Campaign quest files** — per-quest overrides.
2. **`game/config/mini_games.json`** — the default campaign reward table.
3. **Ongoing configs** — regular/replay silver rewards.

## Campaign quest overrides

Tower-defense quests live in `game/config/tower_defense/spawn_schedules/`.
Weeding/Assarting quests live in `game/config/weeding/`.

Each quest file may define:

```json
{
  "display_name_key": "campaign_wolf_marche",
  "default_level_reward": { "gold": 0, "grain": 0 },
  "completion_bonus": {
    "base_unlock": true,
    "resources": { "gold": 0, "wood": 0, "grain": 0 }
  },
  "levels": {
    "1": {
      "reward": { "gold": 0, "grain": 0 }
    }
  }
}
```

Precedence for a campaign level reward:

1. `levels.<id>.reward` in the quest file.
2. `default_level_reward` in the quest file.
3. `mini_games.json` `levels[]` / `baron_levels[]` reward.

Precedence for the one-time completion bonus:

1. Quest `completion_bonus`.
2. `mini_games.json` `completion_bonus`.

An explicit zero map is still an override; it does not fall through to the
default table. Omitting the quest fields keeps the `mini_games.json` behavior.

## Tower Defense spawn schedule fallback

A Tower Defense quest level may author enemy waves in `levels.<id>.rounds` or
omit them. A level authors enemies only when `rounds` is an array containing at
least one spawn entry; missing `rounds`, `rounds: []`, or all-empty rounds all
mean "use the general wave template". The server still reads the quest file's
display name and reward overrides in that case. The general generator uses
`tower_defense/wave_templates.json` with the level's `difficulty` and the
character's completed-level count for mob unlocks, while the total wave count
comes from the matching `mini_games.json` `levels[]` / `baron_levels[]`
`rounds` field. Great Wolf Marche levels 10–25 use this default so its schedule
file carries only metadata and zero reward overrides.

`wave_templates.json` is authoritative: the server has no internal TD mob
fallback. Missing or invalid template data makes the wave generation return an
error instead of synthesizing enemies. Template groups must keep early waves
single-mob; multi-mob groups start at wave 5 using only low-tier mobs for that
wave (`dire_rat`/`wolf`/`great_wolf` at waves 5–6, adding `boar` from wave 7),
while higher-tier mobs stay on solo groups.

### Wave progression and support rules

Difficulty template `1` (the "easy"/general template used by Great Wolf Marche
levels 10–25) keeps wave 1 and wave 2 frozen and follows the Wolf Marche
level 9 progression from wave 3 onward:

- Every unit type's within-group `interval_ms` is non-increasing across waves
  down to a hard floor; after hitting the floor, progression continues through
  group size and overlapping streams.
- Every unit type's typical group size is non-decreasing across waves. Stream
  counts drop late (larger groups, fewer streams) to stay under the per-wave
  bounty cap.
- Hard interval floors (ms): `dire_rat` 650, `wolf` 800, `great_wolf` 550,
  `boar` 1000, `matted_wolf` 1200, `triboar` 2000, `dire_wolf` 3000. No group
  may declare `interval_ms` below its unit's floor.
- `great_wolf` is a regular/support mob from wave 4 (fast-spaced overlapping
  streams) rather than a spaced heavy. `boar` progresses from clustered single
  groups (wave 3) to small spaced groups (wave 4), large groups (wave 5), then
  mass streams with shrinking intervals.
- Proportional support: every heavy spawn must have lower-tier units alive on
  the board — `boar` needs `dire_rat` plus `wolf` or `great_wolf`;
  `matted_wolf` needs `dire_rat` plus `boar` or `great_wolf`; `triboar` needs
  `dire_rat`, `matted_wolf` or `boar`, and `great_wolf` or `wolf`; `dire_wolf`
  needs `dire_rat`, one of `triboar`/`matted_wolf`/`boar`, `great_wolf`, and
  `wolf`. Light streams cover the whole wave; late waves start heavies inside
  the later rat stream. No board second may contain only heavy enemies
  (`boar`, `matted_wolf`, `triboar`, `dire_wolf`).
- Waves get longer each step (roughly 90s at wave 3 to ~208s at wave 13) and
  median bounty rises smoothly while staying below the 1000 per-wave cap.
  Wave 13 keeps its escalation block.

`tools/td_wave_progression_check.py` verifies the frozen wave 1/2 snapshots,
grouping rules, floors, per-unit progression, duration/bounty pacing, and
sampled support/board coverage (enemy lifetimes assume a conservative 1600 px
reference path). It is DB/network-free and takes about 7 seconds at the default
2000 samples/wave.

## Current campaign content

All four campaign quest files configure zero level rewards and zero completion
bonuses:

- `tower_defense/spawn_schedules/wolf_marche.json`
- `tower_defense/spawn_schedules/great_wolf_marche.json`
- `weeding/wildlands_marche.json`
- `weeding/great_wildlands_marche.json`

Regular/replay mini-game events continue to use
`tower_defense/ongoing.json`, `weeding/ongoing.json`, and
`economy.json.reward_pools`.

## Payout rules

- Campaign rewards are credited only on the **first completion** of a level.
  The `mini_game_progress.completed` flag is checked before the progression
  update, so a server-side replay returns `rewards: {}` and pays nothing.
- The server allows a replay (the client is responsible for locking completed
  campaign levels); first-completion gating prevents reward farming.
- Completion bonuses are awarded only during the one-time phase transition:
  `initial_mission -> land_patent` or `baron_track -> baron_right`.
- Rewards are credited to the character's fiefdom through
  `FiefdomFetcher::updateFiefdomResources`. Pre-manor rewards are not banked;
  keep pre-manor quest rewards at zero.
- In-match currency (`mobs.json.reward_gold`, Tower Defense gold) is a separate
  system and is never used for these rewards.
- Ongoing mode already credits its silver pool via `apply_ongoing_reward`; do
  not credit it a second time as a campaign reward.
- Weeding ongoing boards are generated per tile count. Its base reward is
  `max(1, tile_count / tiles_per_reward_pence)` plus the configured difficulty
  coefficient; the selected generated `board_option` supplies the tile count.

## Client display

`client/src/minigames/MiniGameContainer.svelte` filters reward and completion
bonus entries to positive amounts and hides the whole Rewards block when
nothing positive remains. The `Completion bonus` label is
`ui_minigame_completion_bonus`.

Completed campaign levels are not clickable in the campaign grids, and a
manually entered `#/game/<game>/<level>` URL is redirected back to the task
page when that level is already completed.
