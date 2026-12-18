# POST /api/getTourCatalog

Return the guided-tour catalog from `game/config/tours.json`. Public endpoint —
no authentication required.

The catalog defines tour identity, version, auto-start policy, step order, text
IDs, target descriptors, and optional theme/camera settings. Target IDs are
resolved by the client tour engine; the server only validates catalog structure
and serves it.

## Request

```json
{
  "game": "tower_defense"
}
```

| Field | Type | Required | Description |
|---|---|---|---|
| game | string | No | Filter to one game ID (for example `tower_defense`). Omit for all tours. |

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "tours": [
      {
        "id": "td_first_steps",
        "game": "tower_defense",
        "version": 2,
        "priority": 100,
        "auto_start": true,
        "pause": false,
        "close_on_escape": false,
        "controls": {
          "skip": false,
          "labels": {
            "back": "ui_tour_back",
            "next": "ui_tour_next",
            "finish": "ui_tour_finish"
          }
        },
        "steps": [
          {
            "id": "intro",
            "text_id": "tour_td_first_steps_intro",
            "placement": "center",
            "interaction": "blocked",
            "keyboard": "tour"
          }
        ]
      }
    ]
  }
}
```

A level-scoped tour adds `level_ids`:

```json
{
  "id": "wd_first_furrow",
  "game": "weeding",
  "version": 1,
  "level_ids": [1]
}
```

Target descriptors in a step are one of:

```json
{ "kind": "target_id", "id": "td.wave_button" }
{ "kind": "board_rect", "rect": { "x": 0, "y": 0, "width": 100, "height": 100 } }
{ "kind": "screen_rect", "rect": { "x": 0, "y": 0, "width": 100, "height": 100 } }
```

## Notes

- Config reloads are all-or-nothing. A bad `tours.json` aborts the reload and
  leaves the previous catalog active.
- The client preflights every `target_id` against its per-game registry and
  every step/control `text_id` through the text system before auto-starting.
- `controls.labels` values are text IDs, not literal button text; the client
  resolves them through the text system.
- `level_ids` is optional. When present, the tour auto-starts only on those
  level IDs; when absent, it applies to every level of its game. The client
  filters before auto-start and manual replay.
- `rearm_on_version` is optional (default `true`). When `false`, a terminal
  progress row suppresses the tour regardless of `version`, so a content bump
  never re-shows it; a `started` row still re-arms an interrupted run.
- Rectangle targets are game geometry and do not use the target-ID registry.
- A step may set `advance_on_action` (currently `"tool_action_complete"`) instead
  of `advance_on_target_press`: the card waits for the game to signal that the
  action finished, so the next step is not shown while an animation plays. Such
  a step requires a target and keeps a manual Next control as an escape.
- `game/config/tours.json` is validated by `tools/check_configs.py`.
