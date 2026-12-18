# character_tour_progress Table

Per-character guided-tour progress/version state. A row exists once a character
has started a catalog tour. Progress is independent of game sessions and mini-game
progress.

## Schema

```sql
CREATE TABLE character_tour_progress (
    character_id BIGINT NOT NULL REFERENCES characters(id) ON DELETE CASCADE,
    tour_id TEXT NOT NULL,
    tour_version INTEGER NOT NULL,
    status TEXT NOT NULL,
    last_step_index INTEGER NOT NULL DEFAULT 0,
    first_seen_at BIGINT NOT NULL,
    updated_at BIGINT NOT NULL,
    PRIMARY KEY (character_id, tour_id),
    CHECK (tour_version > 0),
    CHECK (last_step_index >= 0),
    CHECK (status IN ('started', 'completed', 'skipped'))
);
CREATE INDEX character_tour_progress_character_idx
    ON character_tour_progress (character_id);
```

## Fields

| Field | Type | Purpose |
|---|---|---|
| character_id | BIGINT | Owning character (`characters.id`) |
| tour_id | TEXT | Catalog ID from `game/config/tours.json` |
| tour_version | INTEGER | Last recorded catalog version |
| status | TEXT | `started`, `completed`, or `skipped` |
| last_step_index | INTEGER | Last authored step index reached |
| first_seen_at | BIGINT | Unix timestamp of the first progress write |
| updated_at | BIGINT | Unix timestamp of the last accepted write |

## Merge rules

`tour_progress::upsert_tour_progress` applies these rules in one upsert:

- a higher `tour_version` always wins;
- a lower version cannot overwrite newer progress;
- for the same version, status precedence is
  `started < skipped < completed`;
- `first_seen_at` is never changed after insert;
- `last_step_index` follows the accepted version/status update.

The client auto-starts a tour when there is no row, the stored `tour_version`
is older than the current catalog version, or the stored row is a same-version
`started` row. A new catalog version therefore re-arms the tour, and reloading
during an in-progress tour restarts it from step 1. Only `completed`/`skipped`
rows suppress auto-start for the current version. A tour authored with
`rearm_on_version: false` (`manor_first_steps`) is a true one-shot: any terminal
row suppresses it regardless of version. Replay is always available
and does not clear a terminal row.

## Relationships

- Many-to-one with `characters` via `character_id` (`ON DELETE CASCADE`).
- No foreign key to the catalog; `tours.json` is versioned content, not a table.

## Migration

The table is in the baseline schema and is added to existing databases by game
migration `4` (`game-tour-progress`).
