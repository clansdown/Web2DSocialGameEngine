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
error instead of synthesizing enemies. Early waves are single-mob only;
multi-mob candidate groups start at wave 5 and may only choose from that wave's
low-level mob pool (higher-tier non-low-level mobs stay in solo groups).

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
- From wave 5 onward, **every low-level group** uses `"each"`, so low-level
  enemies arrive from all spawn points. Low-level is wave-relative:
  `dire_rat`/`wolf` from wave 1, `great_wolf` from wave 4 (when `matted_wolf`
  debuts), `boar` from wave 6 (when `triboar` debuts), and `matted_wolf` itself
  from wave 8 (when it becomes a high-volume regular stream member). `triboar`
  and `dire_wolf` remain solo heavy groups.

### Wave progression and support rules

Difficulty template `1` (the "easy"/general template used by Great Wolf Marche
levels 10–25) freezes waves 1–2 and the accepted retimed wave-3 snapshot (same
roster/counts/intervals, streams retimed so there is no trailing dire-rat spawn
run), and rewrites waves 4–13:

- Introduction order in the general template: `matted_wolf` first appears on
  wave 4 with wide intro spacing (`interval_ms` ≥ 10000 ms), `triboar` first
  on wave 6 (`interval_ms` ≥ 12000 ms), and `dire_wolf` first on wave 7; each
  continues to appear through wave 13. `mob_unlocks` thresholds are unchanged
  and still gate availability by character progress.
- Hard per-mob interval floors (ms) are `dire_rat` 650, `wolf` 800,
  `great_wolf` 550, `boar` 1000, `matted_wolf` 1200, `triboar` 2000,
  `dire_wolf` 3000; no group may declare `interval_ms` below its floor.
  There are no interval-monotonicity or group-size monotonicity requirements.
- Bounty saturation: from wave 4 onward the **minimum** nominal wave bounty
  (conservative over random ranges) must reach the 1000 per-wave cap for every
  modeled spawn-point count. Waves 5+ must likewise hit the cap on both 2- and
  3-spawn-point maps. Nominal bounty above the cap is expected and fine; the
  server's actual payout is still clamped to `round_gold_limit`. Waves 1–3 are
  not required to reach the cap.
- Overlapping tier tracks (waves 5–13): wolves are near-continuous across the
  wave; great wolves start shortly after the first wolf and have almost as many
  spawns and similar alive coverage; boars arrive a little later and overlap
  both, with sustained wolf + great-wolf + boar triad coverage and at least
  three concurrent low-level types for most of the wave. The tracks carry
  through and escalate to wave 13. `matted_wolf`, once low-level at wave 8,
  appears in large numbers across the whole wave using many groups/lanes while
  respecting its interval floor.
- Variety in low-level runs: from wave 5, multi-mob candidate groups mix the
  wave's low-level pool, every low-level mob appears in at least two distinct
  groups and in at least one mixed-candidate group, and tougher wave-relative
  low-level mobs (ordered by toughness) appear in at least as many distinct
  template groups as weaker ones. Wave 13 keeps its escalation block.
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
- Board composition and tails: no top-tier-only board seconds; no interior
  low-diversity lull over 3 s (a stretch with fewer than two distinct alive mob
  types, or fewer than three distinct alive mob types, within the spawn
  schedule) for waves 3–13; from wave 4 no trailing single-type or low-tier-only
  tail over 3 s and no trailing rat-only stretch over 3 s; wave 3 specifically
  has no trailing dire-rat spawn run over 3 s and its existing streams are
  retimed to remove low-diversity lulls while keeping its roster, counts, and
  intervals unchanged; the last heavy spawn is at least 5 s before wave end.
- Concurrency and pacing: from wave 4, max spawn-free gap ≤3 s (first spawn
  ≤2 s, first non-rat ≤20 s), rat-only stretches ≤15 s, low-level lane gaps
  ≤8 s, at least 20 s of ≥4 concurrent mob types, and at least 15 s of
  `wolf`+`great_wolf`+`boar` overlap.

`tools/td_wave_progression_check.py` verifies the frozen wave 1/2/3 snapshots,
introduction waves/continuity/intro spacing, wave-relative low-level `"each"`
modes, wave-relative multi-mob grouping rules, floors, bounty-cap saturation
for every spawn-point count, low-level appearance variety, overlapping-track
coverage/overlap targets, matted-wolf volume at W8+, low-diversity lull limits
(<2 and <3 alive types ≤3 s for waves 3–13), and sampled effective-lifetime
support/board/pacing/tail/concurrency coverage for both 2- and 3-spawn-point
Great Wolf maps (enemy lifetimes use a 2000 px reference path × 0.5 kill-zone
fraction). It supports `--template-path` for fixture testing, is
DB/network-free, and is run from the repository root.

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
