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
      "path_snap_distance": 60,
      "width": 66,
      "height": 71,
      "image_file": "swordsman.png",
      "default_targeting": "closest"
    }
  }
}
```

Tower entries use the same piece shape in `towers.json`.

### `path_snap_distance`

Optional non-negative number in board units.

- `0` or absent disables near-path snapping.
- A positive value is the engage distance: while a drag is within this distance
  of a path centerline, the unit snaps to the closest legal offset on the
  nearest side of that path.
- The release distance is `1.25 × path_snap_distance`, so the unit detaches
  normally when pulled away.
- The snap offset is derived from existing placement rules:
  `max(30, exclusion_radius / 2) + 1` board units from the path centerline.
  It is not separately configured.
- Snapping applies to palette drag and release, click-to-place, and repositioning
  an already-placed unit.
- A candidate must pass the normal board, exclusion-zone, path-corridor, and
  other-piece checks. If the nearest side is blocked, the opposite side is tried;
  if neither is valid, no snap is applied.
- Snapped coordinates are persisted exactly like any other placement. Saved
  placements are restored at their stored coordinates and are not re-snapped.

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
- starting unit/tower ids exist;
- milestone ids are unique;
- milestone conditions use `levels_completed` with a positive count;
- reward unit/tower ids exist.

`tools/check_text_meta.py` covers the `ui_unit_<id>` unlock text.
