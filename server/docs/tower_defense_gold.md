# Tower Defense Gold Model

Tower Defense copper is a **per-wave** economy, not a level-wide wallet. This
document covers the configurable wave bounty cap, the client projection, the
server's completion calculation, placement costs/refunds, and resume behavior.

## Per-wave bounty cap

The server pays a gross bounty for enemies killed in one wave, capped at
`tower_defense.round_gold_limit` (or a per-level override). The limit is
resolved once at kickoff and stored on `game_sessions.round_gold_limit`; a
config reload never changes an active session.

Resolution order:

1. `tower_defense.levels[].round_gold_limit` or
   `tower_defense.baron_levels[].round_gold_limit` for the matching level id.
2. `tower_defense.round_gold_limit`.
3. Fallback `1000`.

`level_id: 0` (ongoing/custom games) uses the top-level value. The resolved
value is returned as `round_gold_limit` on kickoff, resume, wave advance, and
game-over responses.

## Client projection

The client never sends gold. It projects the HUD from the server's wave-start
state and the exact placement diff:

```text
current = max(0,
    wave_start_gold
    + min(earned_this_wave, round_gold_limit)
    - placement_cost
    + refund)
```

- `wave_start_gold` is the server's session `gold` at wave start.
- `earned_this_wave` is in-memory only. Every kill (including a death-spawn
  child) adds its `reward_gold`; the total clamps at `round_gold_limit` and
  stops silently.
- Spending does not create new bounty headroom. The cap is on earnings, not on
  the running balance.
- The pure implementation lives in
  `client/src/minigames/tower_defense/wave_gold.ts`.

## Placement costs and refunds

The placement baseline is the server's `game_sessions.placements` snapshot for
the current wave. The client sends the current set at completion; the server
diffs it with `server/TDGoldCalculator.cpp`.

| Case | Cost |
| --- | --- |
| New placement id | Full `cost[0].gold` of the config |
| Existing id, valid `becomes` transition | `upgrade_cost[old_level].gold` |
| Existing id, other config change | Full new config cost |
| Existing id, same config (move/unchanged) | No cost |
| Removed id | Refund `floor(cost[0].gold * 0.8)` |

The refund rate is **80%** on both sides. The wave-end placements become the
next wave's baseline.

## Completion bounty

Completion field parsing is null-safe. Request ids, counts, placements, persisted
placements, pinned map JSON, and placement/map fields use
`server/JsonHelpers.hpp`; a config `"becomes": null` means "no upgrade" and
falls back to the full new placement cost rather than throwing.

Completion reports are idempotent. The client sends a stable `request_id` and
the server stores the successful response in `game_sessions.last_td_response`
alongside `last_td_request_id`. A retry with the same id returns that response
without advancing the wave or granting rewards again.

The map used at kickoff is pinned in `game_sessions.map_json`; resume and
completion validation use that snapshot rather than re-resolving a possibly
changed config, including custom/ongoing and baron sessions.

At wave completion the server ignores a client-supplied `gold_earned` and
computes the bounty from:

- the stored spawn schedule (`count` per enemy id);
- the client's `leaked_enemies` map (enemies that reached an exit) and
  `despawned_enemies` map (enemies neutrally removed by the off-board /
  unrecoverable-route safety net);
- `killed = clamp(spawned - leaked - despawned, 0)` per enemy id (counts are
  never negative; missing/null `despawned_enemies` is treated as `{}`);
- the mob config's `spawn_on_death` tree, resolved to a fixed point from
  killed counts only (despawned mobs pay no bounty and spawn no death
  children);
- each killed mob's `reward_gold`.

The gross sum is clamped at the session's `round_gold_limit`. On a won wave in
normal Tower Defense (one life) no enemy escapes, so the tree is exact and the
client's real-time total matches. A loss/forfeit does not persist copper, so
its result is not used for progression.

## Resume and persistence

Resume restarts the current wave from the beginning:

- `roundStartGold`, `roundGoldLimit`, and lives come from the server session.
- `wave_start placements` come from `game_sessions.placements`.
- The client restores its current placement set from OPFS
  (`td_placements`) and charges in-wave placements with the exact diff.
- Gold, lives, and per-kill state are **not** stored.
- Placement ids are monotonic: restore reserves `max(restored_id) + 100`, and
  every wave end advances the block by `100`.

Fresh attempts clear saved placements. Loss/forfeit also clears them; copper
does not carry across maps or attempts, and the next attempt begins at wave 1
with the level's `starting_gold`.

## Basic server sanity

The server validates new/moved placements against the same client geometry:

- config id exists in the tower/unit catalogs;
- board bounds (1400×780 board units);
- normalized map exclusion zones scaled to board units;
- sampled path corridor with the config's `path_clearance` or the derived
  buffer;
- pairwise overlap using each config's `exclusion_radius`;
- visual centre converted to the configured logical anchor.

This is basic integrity checking, not a full anti-cheat simulation.
