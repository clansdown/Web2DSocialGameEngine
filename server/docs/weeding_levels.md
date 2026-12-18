# Weeding / Assarter Level Generation

Status: implemented for N×M boards and procedural rocks.

## Files

| File | Purpose |
|---|---|
| `game/config/weeding/board.json` | Global board-generation settings. |
| `game/config/weeding/maps/*.json` | Map image + normalized live-area rectangle. |
| `game/config/weeding/wildlands_marche.json` | Campaign levels 1–9. |
| `game/config/weeding/great_wildlands_marche.json` | Baron levels 10–25. |
| `game/config/weeding/ongoing.json` | Ongoing-mode difficulty and generated board rules. |

## Current campaign maps

Wildlands-Marche levels 1–9 use `map_1`–`map_9` in order. Great Wildlands-Marche
levels 10–25 cycle through `map_10`, then `map_1`–`map_10` again.

The initial campaign keeps the default 4×4 board through level 7, uses 5×4 at
level 8, and 5×5 at level 9. Later campaign levels default to 4×4. Ongoing mode
uses `map_1.json` unless `ongoing.json` specifies another `map`.

Procedural rocks debut at Wildlands level 8. Levels 1–7 explicitly set
`"rock_probability": 0`; level 8 is the first level to use the board default
(`0.08`). This keeps the tutorial levels focused on the tools, weeds, and crop
mechanics introduced through level 7.

## Map

```json
{
  "id": "map_1",
  "image_file": "map_1.png",
  "grid_bounds": { "x": 0.182, "y": 0.16, "width": 0.589, "height": 0.77 }
}
```

`grid_bounds` is normalized to the client's 1600×900 virtual canvas. The map
owns the live-area aspect ratio. It does not contain a fixed grid size, plants,
or rocks.

## Board settings

```json
{
  "aspect_ratio_tolerance": 0.30,
  "min_grid_dimension": 3,
  "max_grid_dimension": 12,
  "default_rock_probability": 0.08,
  "min_open_bottom_cells": 2,
  "rock_image_file": "rocks.webp",
  "rock_sprite": {
    "render_width": 192,
    "render_height": 192,
    "overlap_x": 30,
    "overlap_y": 30
  },
  "campaign_board": {
    "base_cols": 4,
    "base_rows": 4,
    "max_col_delta": 0,
    "max_row_delta": 0
  }
}
```

A candidate `cols × rows` is valid when:

```text
live_aspect = (grid_bounds.width * 1600) / (grid_bounds.height * 900)
abs((cols / rows) / live_aspect - 1) <= aspect_ratio_tolerance
```

The client uses square cells: `cell_size = min(live_width / cols, live_height /
rows)` and centers the smaller axis.

`rock_image_file` is optional. When set, it names a sprite under
`images/weeding/rocks/`; when empty or missing, the client draws the grey-circle
fallback.

`rock_sprite` sizes that sprite. It carries the same four authored-frame fields
as a plant sprite (`game/config/weeding/plants.json`), and it is required
whenever `rock_image_file` is set — a `rock_sprite` without an image is dead
config and the linter warns about it.

Board sprites are **stretched** into an explicit box rather than aspect-fit, so
a sprite's drawn size is:

```text
box_w = cell_size + 2 * overlap_x * (cell_size / render_width)
box_h = cell_size + 2 * overlap_y * (cell_size / render_height)
```

The shipped `192/192/30/30` yields `1.3125 × cell_size`, the same box the
standard plants use. That overhang (about 16% per side) is deliberate: it is why
a one-cell plant or rock reads as filling a square instead of sitting inset.
`client/src/minigames/weeding/sprite_box.ts` owns this formula and both the
plant and rock draw paths call it, so they cannot drift apart. Art is authored
trimmed to its alpha bounds, so no per-image margin correction is applied.

## Level definition fields

Every campaign level requires `map` and `difficulty`. Optional generation fields:

| Field | Type | Meaning |
|---|---|---|
| `board` | object | Exact `grid_cols`/`grid_rows`, or `base_cols`/`base_rows` plus `max_col_delta`/`max_row_delta`. |
| `rock_probability` | number 0..1 | Overrides the global default. |
| `rocks` | `[{x,y}]` | Authored rocks. When present, procedural rocks are not generated. |
| `initial_plants` | `[{x,y,plant}]` | Authored starting plants. Other non-rock cells use random eligible weeds. |

Wildlands levels 1–9 no longer set `text_intro`; their first-time onboarding is
provided by the level-scoped `tour_wd_*` guided tours. `text_outro` is still
served after a win. `text_intro` remains supported by the API for other content.

If `board` is omitted, `campaign_board` is used. Campaign shape is chosen
deterministically from the level id, so a level keeps its shape between plays.

## Rock generation

1. Resolve dimensions.
2. Apply authored rocks, or generate rocks per cell from `rock_probability`.
3. For procedural rocks, each candidate is accepted only if it preserves the
   invariant that every non-rock cell is reachable from a non-rock bottom-row
   cell and at least `min_open_bottom_cells` bottom cells remain open. Rejected
   candidates are skipped.
4. Apply authored plants.
5. Fill remaining non-rock cells with eligible weeds.

Authored rocks are strict: an invalid authored layout is rejected rather than
silently repaired. Rocks are permanent, non-targetable, non-plantable, and block
spread.

Wildlands levels 1–7 set `rock_probability: 0`, so no procedural rocks are
generated there. A level override is resolved before the board default, so
existing sessions are unaffected; only fresh sessions use the new rule.

Two operational notes follow from that:

- The level override is read from the config snapshot. Editing
  `weeding/wildlands_marche.json` on disk changes nothing until the server
  reloads (SIGHUP) or restarts.
- A board is generated once per session and persisted. Resuming a session keeps
  its rocks, so an early-level rock survives a config change until the session
  ends.

Baron levels (10–25) and ongoing mode set no `rock_probability` override and
therefore inherit the board default (`0.08`). Bottom-row rocks are legal
wherever rocks are generated; only `min_open_bottom_cells` and bottom-row
reachability constrain them.

The server logs the resolved generation for each kickoff:

```
[weeding] level=<id> rock_probability=<p> rocks=<count> min_open_bottom=<n>
```

## Ongoing board options

`ongoing.json` may define `board_generation` with the same base/delta shape as a
level board. The server generates valid `board_options` for
`/api/getMiniGameConfig`; each option carries `grid_cols`, `grid_rows`,
`tile_count`, and `reward_pence`.

Weeding reward uses the generated option's tile count:

```text
base_pence = max(1, tile_count / tiles_per_reward_pence)
```

## Validation

`tools/check_configs.py` validates board settings, map bounds, level shape
rules, explicit rock/plant placement, and explicit-rock reachability. Runtime
generation repairs procedural rocks; it never repairs invalid authored layouts.
