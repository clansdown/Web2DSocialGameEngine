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

### Spawn-point streams (`spawn_point_mode`)

Wave-template groups support an optional `spawn_point_mode` field:

- absent / `"single"` (default): one schedule entry for the group.
- `"each"`: one stream per available map spawn point. The group's `mobs[]`
  choice is resolved once per group (all lanes share the enemy id), while each
  lane independently samples its own `count`, `interval_ms`, and
  `initial_delay_ms` from the group's ranges. This gives natural stagger and
  varied run lengths instead of identical simultaneous lanes; authors widen
  `initial_delay_ms` to control the spread. `count` is per lane. Every lane gets
  a distinct `spawn_point_id`; maps with 1/2/3 points emit 1/2/3 streams. Empty
  map spawn points emit one entry without an id (client falls back to the first
  point).
- Template spawn-point assignment is biased per generated round: single streams
  go to the least-used spawn point (ties resolved by `priority`-weighted
  random), and `"each"` lanes consume every spawn point once. Authored schedule
  entries keep any existing `spawn_point_id`; missing ids are filled with the
  same least-used bias. Escalation rounds reuse the same emitter, so recycled
  `"each"` groups expand and every escalated entry gets a spawn point.
- From wave 5 onward, **every low-level group** uses `"each"` (not just
  `dire_rat`), so low-level enemies arrive from all spawn points. Low-level is
  wave-relative: `dire_rat`/`wolf` from wave 1, `great_wolf` from wave 4 (when
  `matted_wolf` debuts), and `boar` from wave 6 (when `triboar` debuts).
  `matted_wolf`, `triboar`, and `dire_wolf` remain solo heavy groups.

### Wave progression and support rules

Difficulty template `1` (the "easy"/general template used by Great Wolf Marche
levels 10–25) freezes waves 1–3 and rewrites waves 4–13:

- Introduction order in the general template: `matted_wolf` first appears on
  wave 4 with wide intro spacing (`interval_ms` ≥ 10000 ms), `triboar` first
  on wave 6 (`interval_ms` ≥ 12000 ms), and `dire_wolf` first on wave 7; each
  continues to appear through wave 13. `mob_unlocks` thresholds are unchanged
  and still gate availability by character progress.
- Wave 4 sends denser, tighter boar groups and debuts `matted_wolf` as a few
  widely spaced wolves. Wave 5 has simultaneous `boar`, `great_wolf`, and `wolf`
  pressure with all low-level groups spanning every spawn point. Wave 6 removes
  the isolated late great-wolf run, moves `boar` into the low-level `each` set,
  and debuts spaced `triboar`s. Wave 7 debuts `dire_wolf`. Waves 7–13 share a
  stable allocation that keeps all spawn-point coverage, concurrency, support,
  and bounty-cap invariants.
- Every unit type's within-group `interval_ms` is non-increasing across waves;
  hard floors (ms) are `dire_rat` 650, `wolf` 800, `great_wolf` 550, `boar`
  1000, `matted_wolf` 1200, `triboar` 2000, `dire_wolf` 3000, and no group may
  declare `interval_ms` below its floor.
- Every unit type's typical effective group size is non-decreasing across waves
  (`"each"` groups count as per-lane count × 3 spawn points).
- Wave durations strictly increase (wave 3 ~90 s, wave 4 ~97.5 s, wave 5 118 s,
  wave 6 120 s, wave 7 122 s, waves 8–13 +0.1 s/step). Median bounty is
  non-decreasing and below the 1000 per-wave cap for **every** modeled
  spawn-point count (wave 4 476; wave 5 930 on 3-point / 668 on 2-point; wave 6
  940 / 676; waves 7–13 971 / 730). Wave 13 keeps its escalation block.
- Low-level lane coverage: from wave 5, low-level spawn windows on each spawn
  point have a worst gap of at most 8 s, and all low-level groups expand to all
  spawn points.
- Proportional support uses an effective-lifetime heuristic: alive windows use
  half the 2000 px reference crossing time (representing reaching a kill zone)
  rather than the full crossing time. Every heavy spawn must have lower-tier
  units alive on the board — `boar` needs `dire_rat` plus `wolf` or
  `great_wolf`; `matted_wolf` needs `dire_rat` plus `boar` or `great_wolf`;
  `triboar` needs `dire_rat`, `matted_wolf` or `boar`, and `great_wolf` or
  `wolf`; `dire_wolf` needs `dire_rat`, one of
  `triboar`/`matted_wolf`/`boar`, `great_wolf`, and `wolf`. On 2/3-point maps
  every heavy spawn also has at least two low-level streams alive on distinct
  spawn points.
- Board composition and tails (waves 5–13): no top-tier-only board seconds;
  no trailing single-type or low-tier-only tail over 3 s; the trailing rat-only
  stretch is ≤3 s; the wave may not end with a solitary lower-tier run; and the
  last heavy spawn is at least 5 s before wave end.
- Concurrency and pacing (waves 5–13): at least 20 s of simultaneous ≥4 distinct
  mob types, at least 15 s of overlapping `wolf`+`great_wolf`+`boar`, max
  spawn-free gap ≤3 s (first spawn ≤2 s, first non-rat ≤20 s), rat-only
  stretches ≤15 s.

`tools/td_wave_progression_check.py` verifies the frozen wave 1/2/3 snapshots,
introduction waves/continuity/intro spacing, low-level `"each"` modes, grouping
rules, floors, per-unit progression, duration and per-spawn-count bounty pacing,
and sampled effective-lifetime support/board/concurrency/tail/pacing coverage
for both 2- and 3-spawn-point Great Wolf maps (enemy lifetimes use a 2000 px
reference path × 0.5 kill-zone fraction). It supports `--template-path` for
fixture testing, is DB/network-free, and is run from the repository root.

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
