# `/api/weedingStart`

Starts a weeding (assarting) session. During the campaign (`level_id > 0`) the
level config determines difficulty, map, allowed plants/tools, and level
placements. In ongoing mode (`level_id: 0`) the difficulty and board shape are
chosen by the player from server-generated `board_options` and validated
against the server's configs.

**Authentication:** Required

## Request

### Campaign level

```json
{
  "auth": { "username": "player1", "token": "existing-token" },
  "character_id": 1,
  "level_id": 3
}
```

### Ongoing mode

```json
{
  "auth": { "username": "player1", "token": "existing-token" },
  "character_id": 1,
  "level_id": 0,
  "difficulty": 2,
  "grid_cols": 5,
  "grid_rows": 4
}
```

- `difficulty`: one of `difficulty_options` in `game/config/weeding/ongoing.json` (default 1)
- `grid_cols` / `grid_rows`: one of the generated `board_options` returned by
  `/api/getMiniGameConfig` for weeding. Both are required.

If the difficulty or board shape is not offered, the server rejects the request
(`"Invalid difficulty for ongoing weeding"` / `"Invalid board size for ongoing
weeding"`).

Campaign level definitions may also specify `board` (exact or base shape),
`rock_probability`, explicit `rocks`, and explicit `initial_plants`. Procedural
rocks are generated at session start when `rocks` is omitted.

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "session_id": 42,
    "character_id": 1,
    "level_id": 0,
    "board": [],
    "grid_cols": 5,
    "grid_rows": 4,
    "rock_image_file": "rocks.webp",
    "rock_sprite": {
      "render_width": 192,
      "render_height": 192,
      "overlap_x": 30,
      "overlap_y": 30
    },
    "round": 1,
    "actions_remaining": 2,
    "equipped_tool": "sickle",
    "par": 9,
    "won": false,
    "score": 0,
    "available_tools": [],
    "available_plants": [],
    "available_specials": [],
    "map_metadata": {},
    "message": "Weeding session started",
    "message_id": "wd_session_started"
  }
}
```

### Error

```json
{ "status": "ok", "error": "Invalid difficulty or grid size for ongoing weeding" }
```

### Notes

- `message_id` is the localization key for the status message
  (`wd_session_started` for a new session, `wd_session_resumed` for a resumed
  session). Clients should render the localized text for `message_id` rather
  than displaying the legacy English `message` field.
- Weeding turn/forfeit responses use the same `message` / `message_id` pair
  when they carry a visible status (for example `wd_all_land_cleared` and
  `wd_forfeit_status`).
- `grid_cols` / `grid_rows` are required and authoritative. There is no
  `grid_size` field.
- The chosen difficulty and generated board (dimensions, rocks, plants) are
  stored in the session and used to compute the silver reward when the session
  is won. Ongoing rewards use the board tile count.
- `rock_image_file` is the configured rock sprite filename under
  `/images/weeding/rocks/`; an empty string means the client uses the
  grey-circle fallback.
- `rock_sprite` carries the rock's authored frame
  (`render_width`, `render_height`, `overlap_x`, `overlap_y`). The client
  stretches the image into `cell + 2 × overlap × (cell / render)`, which is the
  same box a plant sprite occupies; it is never aspect-fit. Always present with
  the session so a resumed session can draw the board exactly like a fresh one.
- A session can be resumed with `weedingStart` while one is active. Resume uses
  the persisted dimensions and never re-generates rocks or plants.
