# `game_sessions`

One row per active or finished mini-game session. Tower Defense stores its
per-wave state here; the client never owns the authoritative gold or lives.

## Schema

| Column | Type | Notes |
| --- | --- | --- |
| `id` | `BIGINT` identity | Primary key |
| `character_id` | `BIGINT` | `characters.id`, cascades on delete |
| `mini_game` | `TEXT` | e.g. `tower_defense` |
| `level_id` | `INTEGER` | Campaign/baron level, or `0` for ongoing/custom |
| `started_at` | `BIGINT` | Unix seconds |
| `last_activity` | `BIGINT` | Unix seconds |
| `total_rounds` | `INTEGER` | Waves in the level |
| `current_round` | `INTEGER` | Zero-based completed-wave count |
| `difficulty` | `INTEGER` | Level difficulty |
| `lives` | `INTEGER` | Lives remaining |
| `gold` | `INTEGER` | Copper at the current wave start |
| `round_gold_limit` | `INTEGER NOT NULL DEFAULT 1000` | Per-wave gross bounty cap, resolved at kickoff |
| `state` | `TEXT` | `active`, `won`, `lost`, `interrupted`, `abandoned` |
| `current_spawn_schedule` | `TEXT` | JSON schedule for the current wave |
| `placements` | `TEXT NOT NULL DEFAULT '[]'` | JSON wave-start placement snapshot |
| `last_td_request_id` | `TEXT NOT NULL DEFAULT ''` | Last applied TD completion idempotency id |
| `last_td_response` | `TEXT NOT NULL DEFAULT ''` | Serialized successful TD completion response |
| `map_json` | `TEXT NOT NULL DEFAULT ''` | Exact normalized map metadata captured at kickoff |

Index: `game_sessions_character_idx (character_id)`.

## Used by

- `server/PlayerStateDB.cpp` — create/read/update.
- `server/main.cpp` (`handleTDRound`) — kickoff, resume, completion, wave
  advance, and game-over responses.
- `server/TDGoldCalculator.cpp` — placement diff against `placements`.
- `server/TDPlacementValidator.cpp` — gross placement sanity for new/moved
  pieces.

## Notes

- `round_gold_limit` is fixed when the session is created; changing
  `mini_games.json` or reloading config does not alter an active session.
- `gold` and `lives` are the authoritative wave-start values. The client
  projects the HUD from them and does not persist its in-wave gold/lives.
- `placements` rows carry `id`, `config_id`, `x`, `y`, and optionally `level`.
  They are the visual sprite centres used by the client.
- On wave completion the submitted placements replace this snapshot, becoming
  the next wave's cost baseline.
- Loss/forfeit ends the session; the next attempt creates a new row at wave 1.
- `last_td_request_id` + `last_td_response` make completion reports replay-safe:
  a retry with the same id returns the stored response without advancing again.
- `map_json` pins the exact map used at kickoff, including custom/ongoing and
  baron levels, so resume and completion validation do not depend on a later
  config lookup.
- `game` migration `0002` adds `round_gold_limit`; migration `0003` adds the
  idempotency and map snapshot columns.
