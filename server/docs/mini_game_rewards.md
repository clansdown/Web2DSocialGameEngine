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
  "default_unspent_copper_bonus": { "1": 600 },
  "completion_bonus": {
    "base_unlock": true,
    "resources": { "gold": 0, "wood": 0, "grain": 0 }
  },
  "levels": {
    "1": {
      "reward": { "gold": 0, "grain": 0 },
      "unspent_copper_bonus": { "1": 600 }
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

### Unspent copper bonus

Tower Defense reward entries may carry an optional `unspent_copper_bonus`
object keyed by difficulty (`"1"` = easy, `"2"` = medium, `"3"` = hard) with a
positive integer copper-per-penny rate:

```json
"unspent_copper_bonus": { "1": 600, "2": 400, "3": 200 }
```

Supported locations:

- `game/config/tower_defense/ongoing.json` each `size_options[]` entry (the
  reward-bearing entry; the initial 600/400/200 values are configured on all
  four TD sizes).
- `game/config/mini_games.json` Tower Defense `levels[]` / `baron_levels[]`
  entries (optional sibling of `reward`).
- Tower Defense spawn-schedule quest files: `levels.<id>.unspent_copper_bonus`
  and optional top-level `default_unspent_copper_bonus`.

Tower Defense campaign levels do not have a selectable difficulty rating;
every `tower_defense.levels[]` / `baron_levels[]` entry uses `difficulty: 1`.
Wolf Marche and Great Wolf Marche omit the bonus fields entirely, so they never
permit or display an unspent-copper bonus.

The bonus config is resolved from the **same reward source** as the base
reward; absence never falls through across quest and `mini_games.json` reward
sources:

1. If the quest file defines `levels.<id>.reward` or `default_level_reward`,
   the quest is the reward source: `levels.<id>.unspent_copper_bonus` wins over
   the quest's `default_unspent_copper_bonus`, and an omitted bonus means none.
2. Otherwise the matching `mini_games.json` level entry supplies both its
   `reward` and `unspent_copper_bonus`.
3. Ongoing games use the matching `size_options` entry and its
   `unspent_copper_bonus`.

Bonus calculation uses the server-authoritative final copper (`new_gold` from
`TDGoldCalculator`, returned as `gold`):

- `base_bonus_pence = floor(unspent_copper / copper_per_penny)`.
- Campaign (first completion only): the bonus is added to
  `rewards.silver_pence` and credited with the base reward. Replays and losses
  pay nothing.
- Ongoing (every win, when the base ongoing reward applies): the base reward
  consumes one reward-pool draw; the bonus is scaled by the same multiplier
  (`full 1.0`, `half 0.5`, `quarter 0.25`):
  `bonus_pence = floor(base_bonus_pence * multiplier)`, and
  `rewards.silver_pence = base_awarded + bonus_pence`. `silver_formatted`
  formats the combined total. Losses pay nothing.

The game-over response includes an optional breakdown whenever the effective
config permits a rate for the session difficulty, even when the player earned
0:

```json
"unspent_copper_bonus": {
  "unspent_copper": 1450,
  "copper_per_penny": 400,
  "base_bonus_pence": 3,
  "bonus_pence": 3,
  "pool_multiplier": 1.0
}
```

`pool_multiplier` is present for ongoing rewards (when the pool was consumed)
and omitted for campaign rewards. The field is absent when the config does not
permit a bonus for that difficulty, and the client hides the corresponding
lines. Ongoing reward estimates (`estimateOngoingRewards`) do not predict the
unspent-copper bonus because leftover copper cannot be known before play.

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

### Spawn-point streams and pinning (`spawn_point_mode`, `spawn_point`)

Wave-template groups support an optional `spawn_point_mode` field:

- absent / `"single"` (default): one schedule entry for the group.
- `"each"`: one stream per available map spawn point. The group's `mobs[]`
  choice is resolved once per group (all lanes share the enemy id), while each
  lane independently samples its own `count` and `initial_delay_ms` from the
  group's ranges. The group's `interval_ms` range is emitted as
  `interval_ms_min` / `interval_ms_max` on every template entry, and the client
  samples every inter-spawn gap independently and uniformly (inclusive) after
  the fixed `initial_delay_ms`, so cadence varies both within a run and across
  lanes. `interval_ms` remains the resolved legacy/fallback value. This gives
  natural stagger and varied run lengths instead of identical simultaneous
  lanes; authors widen `initial_delay_ms` to control the spread. `count` is per
  lane. Every lane gets a distinct `spawn_point_id`; maps with 1/2/3 points
  emit 1/2/3 streams. Empty map spawn points emit one entry without an id
  (client falls back to the first point).

Groups may also pin a single stream with an optional `spawn_point` field.
Accepted values are a positive 1-based integer or one of `"first"`, `"last"`,
`"shortest"`, `"longest"`:

- Integers map to the physical index in the map's `spawn_points` array; a
  number greater than the map's count clamps to the last point. `"first"` is
  index 1, `""last""` is the final point. Zero, negative, fractional, boolean,
  null, and unknown string values are invalid.
- `"shortest"` / `"longest"` measure the spawn point's `target_path_id` route:
  the spawn point's normalized `x`/`y` followed by the path's `waypoints`,
  summed as board-space segment lengths with the client board's `1400 × 780`
  units. Ties resolve to the lowest array index. Spawn points with unusable
  path geometry are ignored; if none have a usable length, `shortest` falls
  back to `first` and `longest` to `last`.
- `spawn_point` cannot be combined with `spawn_point_mode: "each"`: the
  selector means one pinned stream, while `"each"` means every spawn point. A
  group with `spawn_point` emits exactly one entry on the resolved point.
- A pinned selector ignores `priority` and least-used selection but still
  records its use in the round allocator, so later unpinned single streams
  balance around the pin.
- `spawn_point` is **route pinning**, not automatic non-overlap. Pinning timed
  runs to the same selector keeps them on the same route so their spawn-time
  separation carries toward the path merge. Pinning an early run to a long
  route and a later run to a short route can make them converge at the merge,
  concentrating enemies on the shared path; authors may pin runs to the same
  selector to avoid that or deliberately split them for pressure. Two pinned
  runs can still overlap if pinned to the same point and timing.
- Template spawn-point assignment is biased per generated round: unpinned
  single streams go to the least-used spawn point (ties resolved by
  `priority`-weighted random), pinned streams go to their resolved point, and
  `"each"` lanes consume every spawn point once. Authored schedule entries keep
  any existing `spawn_point_id`; missing ids are filled with the same
  least-used bias. Escalation rounds reuse the same emitter and map context, so
  recycled groups preserve `spawn_point` / expand `"each"` as configured and
  every escalated entry gets a spawn point.
- From wave 5 onward, every low-level group must either use `"each"` or declare
  an explicit `spawn_point`; plain automatic single mode is not allowed for
  those groups. Low-level is wave-relative for mixing:
  `dire_rat`/`wolf` from wave 1, `great_wolf` from wave 4 (when `matted_wolf`
  debuts), `boar` from wave 6 (when `triboar` debuts), and `matted_wolf` itself
  from wave 8 (when it becomes a high-volume regular stream member). Boar runs
  separately require `"each"` or an explicit `spawn_point` starting at wave 5,
  even though boar does not join the mixed low-level pool until wave 6.
  `triboar` and `dire_wolf` remain solo heavy groups.

### Wave progression and support rules

Difficulty template `1` (the "easy"/general template used by Great Wolf Marche
levels 10–25) freezes wave 1 and keeps the accepted compact wave-2 and wave-3
snapshots before rewriting waves 4–13:

- Wave 2 is a compact intro wave (schedule ~62 s): the two later `dire_rat`
  runs and the first `wolf` run use `spawn_point_mode: "each"` (expanded per
  map spawn point), the first wolf run starts at 2–4 s, and the boar run is
  three boars 10 s apart starting at ~30 s. Its roster/counts/intervals are
  otherwise unchanged.
- Wave 3 is compact (~74 s): all four `dire_rat` runs and the first/last wolf
  runs use `spawn_point_mode: "each"`; great-wolf runs are increased to 12–14
  and 15–17 and start at ~0 s and ~1 s; two single-mode boar runs of 8–10 at
  2800 ms start at ~8 s and ~49 s (≥15 s between runs). Streams are retimed to
  keep low-diversity lulls ≤3 s and remove any trailing rat spawn run.
- Wave 4 boars are **single-mode** (not `"each"`), so each boar run emits one
  stream; the second great-wolf run (`17–19`) is increased to keep the 2-point
  conservative minimum bounty at the 1000 cap. Wave 5 boars use `"each"`; wave
  5 is the first wave where boar runs expand across every spawn point.
- Introduction order in the general template: `matted_wolf` first appears on
  wave 4, `triboar` first on wave 6, and `dire_wolf` first on wave 7; each
  continues to appear through wave 13. There is no fixed introduction interval
  floor; modeled duration/tails and the sampled support checks judge the intro
  cadence. `triboar`'s W6 intro is a 6–8 total starting 20–30 s in, with the
  W6 retune rules below. `mob_unlocks` thresholds are unchanged and still gate
  availability by character progress.
- Modeled run arrivals (checker): run completion uses the worst-case initial
  delay and count, with the sum of the `count − 1` independent uniform interval
  draws approximated as normal by the central limit theorem. For each run,
  `mean = start_max + n·μ` and `σ = √(n·(gap_max − gap_min)²/12)`. The reported
  last arrival is `mean + 2σ`; a wave's modeled duration is the latest such
  arrival across its runs (lane expansion does not multiply the arrival time).
  W5–W13 duration and trailing single-type/low-tier tail checks use the modeled
  two-sigma values rather than maximum-interval arithmetic; sampled tail maxima
  remain report-only diagnostics. The checker reports `ArrMean`, `Arr2s`,
  `Gov`, and `Tail2s`; `--summary` prints only one compact wave table plus
  failures and defaults to one sample unless `--samples` is explicit,
  `--errors-only` prints only failures/pass, `--status` prints one OK/FAIL
  line per wave plus a global line, `--wave N` prints actionable grouped
  diagnostics (times, mobs, missing support, friendly layout names; no seeds or
  internal layout IDs) and simulates only that wave, and `--runs` adds the
  per-run calculation to full or summary output.
- W5–W13 cadence ladder: the main great-wolf and boar support streams tighten
  progressively instead of W5 being denser than later waves. W5 anchors great
  wolves at 1200 ms (all W5 great-wolf groups 1150–1250 ms) and boars at
  1500 ms (1450–1550 ms); the single-mob great-wolf/boar stream caps are
  1200/1500 W6, 1170/1450 W7, 1140/1400 W8, 1100/1350 W9, 1060/1300 W10,
  1020/1250 W11, 980/1180 W12, and 940/1100 W13. Backdrop counts rise so the
  streams keep covering the wave at the tighter cadence (e.g. W6 75 great
  wolves and 57 boars per lane; W13 95 and 78). Mixed low-level groups are
  also tightened where their member floors allow; floor conflicts can keep a
  mixed group slower than the pure-stream cap. W5–W13 expanded midpoint spawn
  rate (`Cnt/s`) must strictly rise each wave on every modeled layout.
- W5–W13 heavy-window support: great wolves and boars must each cover at least
  95% of the window from the first to the last heavy spawn (`boar`,
  `matted_wolf`, `triboar`, `dire_wolf`), with no effective-alive gap over 2 s.
  This is in addition to the per-heavy-instant composite support rule, so a
  support track cannot finish early and starve a later run.
- W5 retune: W5 joins the 85–95 s duration band, compresses wolf/rat/mixed
  timing into that window, moves matted wolves earlier inside the support
  window, and ends its low-level and top-tier tails together. W1/W2 are the
  accepted hand-edited snapshots; W3's frozen hash is unchanged.
- W6–W13 retune (about 90 s, checker band 85–95 s modeled): density is preserved or
  increased rather than thinned; duplicate mixed low-level group signatures
  are removed and the remaining mixed groups are scheduled for distinct
  transition/support roles. W6 `matted_wolf` starts 8–12 s in and sustains
  most of the wave (late-window effective-alive coverage ≥70% with no gap
  >4 s); W6 `triboar` totals 6–8 and first spawns 20–30 s in; W7 `triboar`
  totals ≥30 with no `"each"`; W8 is the first wave with a `triboar`
  `"each"` run and W8+ tri-boar totals strictly rise every wave. `dire_wolf`
  still debuts on W7; every W7+ wave except W10 has its first dire wolf
  20–30 s in, W8+ dire-wolf totals strictly escalate (minimum expanded totals
  4, 6, 9, 13, 18, 24 for W8–W13), and W10's three 9-unit dire-wolf runs start
  at 12/30/48 s with 3–4 s intervals (first spawn 12–30 s allowed for W10). Existing support, lull, tail, coverage, interval,
  and bounty rules still apply; the checker also reports expanded midpoint
  spawns/second (`Cnt/s`) and minimum tri-boar/dire-wolf totals per layout.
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
  has no trailing dire-rat spawn run over 3 s and its compact per-spawn/boar
  configuration is tuned to remove low-diversity lulls; the last heavy spawn
  is at least 5 s before wave end.
- Concurrency and pacing: from wave 4, max spawn-free gap ≤3 s (first spawn
  ≤2 s, first non-rat ≤20 s), rat-only stretches ≤15 s, low-level lane gaps
  ≤8 s, at least 20 s of ≥4 concurrent mob types, and at least 15 s of
  `wolf`+`great_wolf`+`boar` overlap.

`tools/td_wave_progression_check.py` verifies the wave 1/2/3 snapshots,
introduction waves/continuity (no fixed intro-spacing floor), modeled
two-sigma run arrivals used for duration/tails, wave-relative
low-level fan-out / pinning rules, wave-relative multi-mob grouping rules, the
W6–W13 duration/start/roster/each/escalation/no-duplicate-mixed-group retune
contract, W5–W13 cadence caps and strict density escalation, heavy-window
great-wolf/boar support coverage/gap limits, floors, bounty-cap
saturation for every modeled layout, low-level appearance variety,
overlapping-track coverage/overlap targets, W6 matted late-window coverage,
matted-wolf volume at W8+,
low-diversity lull limits (<2 and <3 alive types ≤3 s for waves 3–13), and
sampled effective-lifetime support/board/pacing/concurrency coverage for
the unique 2- and 3-spawn-point Great Wolf map layouts (layout identity is the
ordered point count plus shortest/longest route indices; enemy lifetimes use a
2000 px reference path × 0.5 kill-zone fraction). Per-lane cadence models the
client's independent gap sampling (each gap is drawn from `interval_ms` after
`initial_delay_ms`), including separate draws per `"each"` lane. Pinned groups
resolve to their fixed point; allocator balance is only checked for waves
without pins.
The checker cannot model merge-point arrival convergence from route length or
mob speed; it validates selector resolution and spawn-schedule coverage only.
It supports `--template-path` for fixture testing, is DB/network-free, and is
run from the repository root.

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
- In-match currency (`mobs.json.reward_gold`, Tower Defense copper) is a
  separate system and is never used for these rewards except through the
  explicit unspent-copper bonus conversion described above.
- Ongoing mode already credits its silver pool via `apply_ongoing_reward`; do
  not credit it a second time as a campaign reward. The unspent-copper bonus is
  included in that same single pool-scaled credit.
- Weeding ongoing boards are generated per tile count. Its base reward is
  `max(1, tile_count / tiles_per_reward_pence)` plus the configured difficulty
  coefficient; the selected generated `board_option` supplies the tile count.

## Client display

`client/src/minigames/MiniGameContainer.svelte` filters reward and completion
bonus entries to positive amounts and hides the whole Rewards block when
nothing positive remains. The `Completion bonus` label is
`ui_minigame_completion_bonus`.

When the response carries `unspent_copper_bonus`, the results Rewards block
also shows the final unspent copper, the unspent-copper bonus (formatted with
the existing silver formatter, including `+0d`), the copper-per-penny rate,
and an optional reward-pool note when `pool_multiplier < 1`. The breakdown is
shown even when the bonus is 0, because its presence means the config permits
a bonus; it is omitted entirely (and its lines are hidden) when the config does
not permit one. Its presence alone also makes the Rewards block visible, and
the total silver badge includes the awarded bonus because `rewards.silver_pence`
is the combined amount.

Completed campaign levels are not clickable in the campaign grids, and a
manually entered `#/game/<game>/<level>` URL is redirected back to the task
page when that level is already completed.
