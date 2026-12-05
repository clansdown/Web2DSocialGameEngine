# Tower Defense Units and Unlocks

Tower Defense unit/tower catalogs live in `game/config/tower_defense/`:

- `units.json` — soldier/unit definitions
- `towers.json` — tower definitions
- `unit_unlocks.json` — starting entitlements and milestone rewards

The server forwards the unlocked piece entries to the client in the TD kickoff
response. The client renders the picker from that filtered catalog, so a unit
that is not unlocked simply has no button.

## `units.json` / `towers.json`

Each catalog is an object under its root key:

```json
{
  "format_version": "1.0",
  "units": {
    "swordsman": {
      "name": "Swordsman",
      "cost": [{ "gold": 50 }],
      "damage": [6, 8, 12],
      "attack_rate": 1.1,
      "range": 80,
      "exclusion_radius": 70,
      "path_snap_distance": 50,
      "anchor": { "x": 0.5, "y": 0.97 },
      "path_clearance": 34,
      "width": 66,
      "height": 71,
      "image_file": "swordsman.png",
      "default_targeting": "closest"
    }
  }
}
```

Tower entries use the same piece shape in `towers.json`.

### `anchor`

Optional normalized sprite anchor:

```json
"anchor": { "x": 0.5, "y": 1.0 }
```

- `(0, 0)` is the top-left of the displayed image and `(1, 1)` is the
  bottom-right.
- The anchor is the piece's logical placement/snap point. SimpleGame still
  draws the sprite centred on the object, so the client converts between the
  visual centre and the anchor.
- Default when absent: `{ "x": 0.5, "y": 1.0 }` (bottom-centre), which preserves
  the historical placement point.
- `x = 0.5` keeps the logical point horizontally centred.
- The swordsman uses `{ "x": 0.5, "y": 0.97 }`, putting its logical point about
  2.1 board units above the bottom of the 71-unit sprite (between the feet).

### `path_clearance`

Optional non-negative number in board units.

- The final distance from the path centreline used by both placement collision
  and near-path snapping.
- When absent, the value is derived:
  `max(30, exclusion_radius / 2) + 1` board units.
- An explicit value may be smaller than the nominal 30-unit path buffer, because
  the painted road is narrower than the collision corridor.
- The path collision check keeps a tiny floating-point tolerance so a candidate
  exactly at the configured clearance is legal; the snap point itself is the
  configured value.
- The swordsman uses `34` (down from the derived `36`). The alchemist keeps its
  derived `31`.

### `path_snap_distance`

Optional non-negative number in board units.

- `0` or absent disables near-path snapping.
- A positive value is the engage distance: while a drag is within this distance
  of a path centerline, the unit snaps to the closest legal offset on the side
  of the path where the pointer is.
- The release distance is `1.25 × path_snap_distance`, so the unit detaches
  normally when pulled away.
- The snap offset is `path_clearance` when configured, otherwise the derived
  value described above. It is not separately duplicated in the snap code.
- Snapping applies to palette drag and release, click-to-place, and repositioning
  an already-placed unit.
- A candidate must pass the normal board, exclusion-zone, path-corridor, and
  other-piece checks. Candidates are only generated on the pointer's side; the
  opposite side is never used as a fallback.
- If a dragged unit's pointer-side position is blocked, the unit stays at its
  last valid snap on that same side. It never crosses the path. A side switch
  happens only when the pointer is on the other side and that side has a valid
  candidate.
- New placements do not use sticky behavior: if the pointer-side position is
  blocked, no snap is applied.
- Snapped coordinates are persisted exactly like any other placement. Saved
  placements store the visual centre and are restored there; they are not
  re-snapped or re-anchored.

Currently enabled for:

- `swordsman`
- `alchemist`

## `unit_unlocks.json`

```json
{
  "starting": {
    "units": ["swordsman"],
    "towers": []
  },
  "milestones": [
    {
      "id": "1_complete",
      "condition": { "type": "levels_completed", "count": 1 },
      "reward": { "units": ["shortbow_archer"], "towers": [] }
    }
  ]
}
```

- `starting.units` / `starting.towers` are granted only when the character has no
  `td_player_unlocks` rows. There is no migration or backfill for existing
  characters.
- Milestone `condition.type` is currently `levels_completed`; `count` is the
  number of distinct completed TD levels.
- `reward.units` / `reward.towers` must reference real catalog ids.
- Each newly granted item is returned in `new_unlocks` and shown in the unlock
  overlay using its `ui_unit_<id>` or `ui_tower_<id>` text key.

## Validation

`tools/check_configs.py` validates:

- catalog root objects and entry shapes;
- `path_snap_distance` is a non-negative finite number;
- `anchor` is an object with finite `x`/`y` values in `[0, 1]`;
- `path_clearance` is a non-negative finite number;
- starting unit/tower ids exist;
- milestone ids are unique;
- milestone conditions use `levels_completed` with a positive count;
- reward unit/tower ids exist.

`tools/check_text_meta.py` covers the `ui_unit_<id>` unlock text.
