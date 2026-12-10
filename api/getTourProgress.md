# POST /api/getTourProgress

Return one character's guided-tour progress rows. Requires authentication and
character ownership.

## Request

```json
{
  "character_id": 1
}
```

| Field | Type | Required | Description |
|---|---|---|---|
| character_id | integer | Yes | Character whose tour progress is read |

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "tours": [
      {
        "tour_id": "td_first_steps",
        "tour_version": 2,
        "status": "completed",
        "last_step_index": 7,
        "first_seen_at": 1760000000,
        "updated_at": 1760000100
      }
    ]
  }
}
```

| Field | Type | Description |
|---|---|---|
| tours | array | Progress rows, ordered by tour ID |
| tours[].tour_id | string | Catalog tour ID |
| tours[].tour_version | integer | Last recorded tour version |
| tours[].status | string | `started`, `completed`, or `skipped` |
| tours[].last_step_index | integer | Last authored step index reached |
| tours[].first_seen_at | integer | Unix timestamp of the first progress write |
| tours[].updated_at | integer | Unix timestamp of the last accepted progress write |

## Errors

```json
{ "error": "character_id required" }
```

```json
{ "error": "Character does not belong to this user" }
```

## Notes

- No row means the character has never started that tour.
- A new catalog version re-arms auto-start even when a terminal row exists.
- A same-version `started` row is not terminal: reloading during an in-progress
  tour re-arms auto-start and restarts it from step 1. Only `completed` and
  `skipped` rows suppress auto-start for the current version.
- Replay does not erase `completed` or `skipped`.
