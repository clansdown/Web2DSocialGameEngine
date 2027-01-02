# `/api/tdRound`

Manages tower defense round lifecycle — creates a new game session or completes one.

**Authentication:** Required

## Request — Kickoff (no session_id)

```json
{
    "character_id": 1,
    "mini_game": "tower_defense",
    "level_id": 1
}
```

## Response — Kickoff

```json
{
    "status": "ok",
    "data": {
        "session_id": 1,
        "character_id": 1,
        "mini_game": "tower_defense",
        "level_id": 1,
        "difficulty": 1,
        "round_number": 1,
        "total_rounds": 1,
        "lives": 1,
        "gold": 100,
        "round_gold_limit": 1000,
        "placements": [],
        "cost_suffix": "c",
        "ui_theme": {
            "ink": { "...": "..." },
            "surfaces": { "...": "..." }
        },
        "spawn_schedule": [
            {
                "enemy_id": "dire_rat",
                "count": 6,
                "interval_ms": 1900,
                "initial_delay_ms": 1500
            },
            {
                "enemy_id": "wolf",
                "count": 3,
                "interval_ms": 1900,
                "initial_delay_ms": 3400
            }
        ],
        "map_metadata": { ... },
        "mobs": { ... },
        "towers": { ... },
        "units": { ... },
        "piece_order": [
            "swordsman",
            "shortbow_archer",
            "longbow_archer",
            "single_archer_tower",
            "alchemist",
            "three_archer_tower",
            "ballista"
        ]
    }
}
```

### Spawn schedule and wave count

Tower Defense wave content is resolved per level:

1. If the level's spawn-schedule file (`schedule_file` or
   `baron_schedule_file`) has authored enemy `rounds` with at least one spawn
   entry, those rounds are returned verbatim and the authored round count
   becomes `total_rounds`.
2. Otherwise, including when the schedule file or level key is missing, missing
   or empty `rounds`, or only empty rounds, the server generates the requested
   wave from `tower_defense/wave_templates.json` using the level's `difficulty`,
   the character's completed Tower Defense count for mob unlocks, and the map's
   spawn points.
3. On the general-template path, `total_rounds` stays at the matching
   `mini_games.json` `levels[]` / `baron_levels[]` positive integer `rounds`
   value (baron levels 10–25 use 10). The schedule file's `display_name_key` is
   still returned.

Great Wolf Marche levels 10–25 author no enemies and therefore use the general
template while retaining their zero reward and completion-bonus overrides.

General-template schedule entries include `spawn_point_id` when the map has
spawn points. A template group with `spawn_point_mode: "each"` expands into one
entry per map spawn point with the same `enemy_id` and independently sampled
`count`, `interval_ms`, and `initial_delay_ms`; its lanes get distinct spawn
points. A group with an explicit `spawn_point` selector (positive 1-based
index, or `"first"` / `"last"` / `"shortest"` / `"longest"`) emits one entry on
that resolved spawn point; it is resolved server-side against the map and
cannot be combined with `"each"`. Other groups emit one entry and are assigned
to the least-used spawn point for that generated round (`priority` only breaks
ties), so simultaneous streams spread across spawn points. Authored schedule
entries keep existing `spawn_point_id` values; missing ids receive the same
biased assignment. Every generated template entry also includes optional
`interval_ms_min` / `interval_ms_max` bounds alongside the numeric fallback
`interval_ms`. The client samples each inter-spawn gap independently and
uniformly (inclusive) from those bounds after the fixed `initial_delay_ms`;
entries without valid bounds (authored schedules and older stored sessions) use
`interval_ms` as a fixed cadence. The server still resolves `interval_ms` for
backward compatibility; schedule entry JSON remains additive.

### Starting gold

The `gold` value in the kickoff response is resolved per new session:

1. The matching `levels[]` or `baron_levels[]` entry's `starting_gold`, if present.
2. `tower_defense.starting_gold` from `mini_games.json`.
3. Fallback `100`.

`level_id: 0` (ongoing/custom games) uses the `tower_defense.starting_gold`
default. Existing active sessions keep the gold already stored on the session.

Current campaign values: Wolf Marche levels 1–5 start with `100`; levels 6–9,
ongoing games, and the baron challenge start with `120`.

### Per-wave gold limit

`round_gold_limit` is the maximum *gross* bounty the server will pay in one
wave. It is resolved when the session is created and stored on the session, so
a config reload cannot change an active game:

1. The matching `levels[]` or `baron_levels[]` entry's `round_gold_limit`.
2. `tower_defense.round_gold_limit` from `mini_games.json`.
3. Fallback `1000`.

`level_id: 0` (ongoing/custom games) uses the mini-game default. The value is
returned on kickoff, resume, wave advance, and game-over responses. The client
stops increasing the copper readout once the wave's bounty reaches the limit.

### Gold model

- The client projects the HUD as
  `max(0, wave_start_gold + min(earned_this_wave, round_gold_limit) - placement_cost + refund)`.
- Placement cost/refund is the exact diff between the server's wave-start
  `placements` snapshot and the current placement set. New placements cost the
  full level-1 price; a valid `becomes` upgrade costs
  `upgrade_cost[old_level]`; a removed placement refunds **80%** of its
  level-1 cost; moving a placement is free.
- On a won wave the server recomputes earnings from the stored spawn schedule
  plus escaped enemies and the `spawn_on_death` tree, then caps the gross sum at
  `round_gold_limit`. The client counts the same rewards (including death
  spawns) in real time.
- On resume the wave restarts from the server's stored wave-start gold/lives.
  Only placements persist (OPFS); gold, lives, and kills do not. Restored
  in-wave placements are charged by the same diff.
- Loss/forfeit does not persist copper across attempts; the next attempt starts
  at wave 1 with the level's starting gold.

### Picker order

`piece_order` is a flat array of unit/tower ids in introduction order, derived
from `unit_unlocks.json` (`starting` first, then milestones sorted by required
completed-level count, file order breaking ties). It is included on both kickoff
and resume responses. The client renders each picker column top-to-bottom from
this order — oldest piece at the top, newest at the bottom — after filtering to
the unlocked catalogs it received. Missing payloads fall back to catalog order.

### Cost suffix

`cost_suffix` comes from `tower_defense.cost_suffix` in `mini_games.json`
(currently `c`). The client renders each picker's level-1 cost as
`<cost><suffix>` in the button's top-right corner; the value is unchanged and
the suffix is display-only.

### UI theme

`ui_theme` is the Tower Defense-scoped HUD text theme from
`tower_defense/ui_theme.json`. It is included on both kickoff and resume
responses. The client resolves semantic ink roles for the copper readout, lives
readout, picker/context/start/forfeit/help labels, and the manually drawn cost
badge.

Effect dimensions are **canvas units**, not CSS pixels. Tower Defense renders
to a fixed virtual canvas and scales the whole canvas with CSS, so text effects
scale naturally and are not part of browser-resize relayout. Affordable cost
badges use the same `money` ink as the copper readout; unaffordable badges switch
to the configured `danger` ink and also receive the red button tint. The
player-facing currency is copper, not gold. Missing or malformed theme data falls
back to a readable built-in theme.

## Request — Complete Round

```json
{
    "session_id": 1,
    "character_id": 1,
    "request_id": "td-advance-9d8c...",
    "lives_lost": 2,
    "leaked_enemies": { "dire_rat": 2 },
    "despawned_enemies": { "dire_rat": 1 },
    "placements": [
        { "id": "p_1", "config_id": "swordsman", "x": 700, "y": 400, "level": 0 }
    ]
}
```

| Field | Type | Required | Description |
|-------|------|----------|-------------|
| `session_id` | int | yes | Session ID from kickoff |
| `character_id` | int | yes | Must match the session's character |
| `request_id` | string | no | Idempotency id for this completion; retries reuse it |
| `lives_lost` | int | yes | Enemies that reached endpoints **this wave** |
| `leaked_enemies` | object | no | Escaped counts by enemy id, used by the server's reward tree |
| `despawned_enemies` | object | no | Safety-despawned counts by enemy id (off-board or unrecoverable route failure); pays no bounty, spawns no death children, and does not affect lives |
| `placements` | array | no | Current placements; each row carries `id`, `config_id`, `x`, `y`, and `level` |

The server ignores a client-supplied `gold_earned`; it recomputes the bounty
from the session's schedule and persisted limit. Killed counts are
`spawned - leaked_enemies - despawned_enemies` (clamped at zero), then the
`spawn_on_death` tree is expanded from killed counts only. If present,
`lives_lost` must be an integer, `leaked_enemies` and `despawned_enemies` must
be objects, and `placements` must be an array; a JSON `null` for any of them is
treated as absent (missing `despawned_enemies` is compatible with older
clients). The request is rejected when a placement is grossly invalid (unknown
config, out of bounds, inside a map exclusion zone or path corridor, or
overlapping another placement).

If `request_id` matches the session's last applied completion and a stored
response exists, the server returns that exact response and does **not** advance
the wave or grant rewards again. The client reuses one request id for the entire
logical report (including auth/transport retries); a new action gets a new id.

## Response — Complete Round (game over)

```json
{
    "status": "ok",
    "data": {
        "session_id": 1,
        "game_over": true,
        "won": true,
        "lives": 1,
        "gold": 115,
        "round_gold_limit": 1000,
        "placements": [
            { "id": "p_1", "config_id": "swordsman", "x": 700, "y": 400, "level": 0 }
        ],
        "score": 125,
        "rewards": { "gold": 10, "grain": 5, "silver_pence": 3 },
        "completion_bonus": { "gold": 0, "wood": 0, "grain": 0 },
        "unspent_copper_bonus": {
            "unspent_copper": 1450,
            "copper_per_penny": 400,
            "base_bonus_pence": 3,
            "bonus_pence": 3
        },
        "completed": true,
        "new_best_score": 125,
        "times_played": 1,
        "all_levels_done": false,
        "base_unlocked": false,
        "game_phase": "initial_mission",
        "land_patent_earned": false,
        "baron_right_earned": false
    }
}
```

Campaign rewards resolve from the quest file first (`levels.<id>.reward`, then
`default_level_reward`), falling back to `mini_games.json`; the one-time
`completion_bonus` resolves from the quest file then `mini_games.json`. Rewards
are credited to the fiefdom only on first completion; replays return
`rewards: {}` and pay nothing. See `server/docs/mini_game_rewards.md`.

Tower Defense reward entries and ongoing `size_options` entries may carry an
optional `unspent_copper_bonus` map keyed by difficulty (`"1"` easy, `"2"`
medium, `"3"` hard) with copper-per-penny rates (initial values 600/400/200).
The server computes the final unspent copper from its own `gold` calculation
(no request field) and, when the effective config permits a rate for the
session difficulty, returns an optional `unspent_copper_bonus` breakdown with
`unspent_copper`, `copper_per_penny`, `base_bonus_pence`, `bonus_pence`, and
(for ongoing rewards) `pool_multiplier`. The breakdown is present even when
`bonus_pence` is 0, and absent when no bonus is permitted. On a winning eligible
completion the bonus is credited as `silver_pence` and included in `rewards`;
ongoing rewards apply the reward-pool multiplier to the bonus with the base
reward, and campaign rewards pay on first completion only. Retrying a completion
with the same `request_id` returns the stored response (including the breakdown)
without paying twice.

## Error Responses

| Error | Scenario |
|-------|----------|
| `"character_id required"` | Missing character_id |
| `"mini_game required for new session"` | No session_id and no mini_game |
| `"level_id required for new session"` | No session_id and no level_id |
| `"Session not found or already completed"` | Invalid session_id |
| `"Session does not belong to this character"` | character_id mismatch |
| `"Already in a mini-game: ..."` | Character already playing another mini-game |
| `"Failed to process round: ..."` | Internal error |
| `"Failed to start TD session: ..."` | Internal error |

## Notes

- This endpoint replaces the need for separate `startMiniGame`/`endMiniGame` calls for tower defense
- The kickoff payload includes only unlocked units/towers. `unit_unlocks.json` controls the starting set and milestone rewards; see `server/docs/tower_defense_units.md`. On completion that earns both a Land Patent and new unlocks, the client displays the Land Patent overlay first, then the King's Message unlock overlay, then results.
- The spawn schedule is generated server-side based on difficulty from mini_games.json
- The client creates the lives readout only when the level begins with more than one life. Adding lives to a level that started with none is unsupported.
- On game completion, the server automatically handles phase transitions and unlock milestones
- Map metadata is loaded from `config/tower_defense/maps/` if the level specifies a map
- Resume responses include `resumed: true`, the stored `round_gold_limit`, the session's wave-start `placements` snapshot, and the map snapshot captured at kickoff
- Wave-advance responses include the next `spawn_schedule`, `round_gold_limit`, and the submitted `placements` (now the next wave's start snapshot)
- Completion `request_id` replay is idempotent; a retry returns the same response data without advancing twice
