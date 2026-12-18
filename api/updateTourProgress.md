# POST /api/updateTourProgress

Record a guided-tour lifecycle transition for one character. Requires
authentication and character ownership.

## Request

```json
{
  "character_id": 1,
  "tour_id": "td_first_steps",
  "tour_version": 2,
  "status": "started",
  "last_step_index": 0
}
```

| Field | Type | Required | Description |
|---|---|---|---|
| character_id | integer | Yes | Character whose progress is updated |
| tour_id | string | Yes | Catalog tour ID |
| tour_version | integer | Yes | Version of the tour the client started |
| status | string | Yes | `started`, `completed`, or `skipped` |
| last_step_index | integer | No | Last authored step index; defaults to 0 |

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "tour": {
      "tour_id": "td_first_steps",
      "tour_version": 2,
      "status": "completed",
      "last_step_index": 7,
      "first_seen_at": 1760000000,
      "updated_at": 1760000100
    }
  }
}
```

`tour` is the row after precedence merging, not necessarily the incoming status.

## Merge rules

- `tour_version` is monotonic. A lower version cannot overwrite a higher one.
- For the same version, status precedence is `started < skipped < completed`.
- `first_seen_at` is retained from the first insert.
- A stale client may submit an older version; it cannot downgrade newer progress.
- A manual replay records `started` but does not downgrade a terminal row.

## Errors

```json
{ "error": "character_id, tour_id, tour_version, and status required" }
```

```json
{ "error": "invalid_tour_status" }
```

```json
{ "error": "Character does not belong to this user" }
```

```json
{ "error": "unknown_tour" }
```

```json
{ "error": "tour_version_mismatch" }
```

```json
{ "error": "invalid_step_index" }
```

## Notes

- `tour_id` must exist in the current `game/config/tours.json`.
- `tour_version` greater than the catalog version is rejected.
- `last_step_index` must be inside the tour's authored step range.
- A same-version `started` row is not terminal: the client re-arms auto-start
  after a reload. Only `completed` and `skipped` suppress auto-start for the
  current version.
- The server is version/policy agnostic: a tour authored with
  `rearm_on_version: false` is suppressed by any terminal row on the client,
  but this endpoint still accepts and stores the newer `tour_version`.
- Progress writes are best-effort on the client; a failure must not block the
  tour or gameplay.
