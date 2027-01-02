# Tower Defense Units and Unlocks

Tower Defense unit/tower catalogs live in `game/config/tower_defense/`:

- `units.json` — soldier/unit definitions
- `towers.json` — tower definitions
- `unit_unlocks.json` — starting entitlements and milestone rewards

The server forwards the unlocked piece entries to the client in the TD kickoff
response. The client renders the picker from that filtered catalog, so a unit
that is not unlocked simply has no button.

## Picker column order

Picker buttons are ordered by introduction order, top = oldest and bottom =
newest within each column. The source of truth is `unit_unlocks.json`:
`starting.units`/`starting.towers` first, then each milestone sorted by its
required completed-level count (file order breaks ties), taking reward units
then towers. The server sends this flat id list as `piece_order` on kickoff and
resume; the client orders the pieces it received by that list and appends any
unlisted catalog ids in catalog order (or uses catalog order when the field is
absent). This matters because the JSON catalogs are objects whose keys are
serialized alphabetically, so object key order cannot carry the unlock sequence.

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

### Placed-unit dragging

Dragging an already-placed unit preserves the pointer's grab offset from the
unit's logical foot (the configured anchor): the grabbed point stays under the
pointer while the drag moves. The logical foot is the single placement point —
the sprite centre is always derived from it through the piece anchor, and the
range/validity circle, exclusion checks, and path snap all use that same foot.
Releasing commits the displayed candidate without reinterpreting the pointer or
resolving a fresh snap; an invalid candidate restores the original centre.

The grab offset is captured when SimpleGame's drag threshold engages (the engine
does not expose the mouse-down point), so the piece does not jump at drag start.
New-unit placement still treats the pointer as the foot. This anchor distinction
matters for non-snapping tall units such as the longbowman, whose foot sits well
below the sprite centre.

### Display size

`width` and `height` are the sprite's displayed board-unit dimensions and do not
affect placement collision (which uses `exclusion_radius` / `path_clearance`).
They should preserve the source image's aspect ratio. The human soldier figures
render at roughly 70–72 board units tall; archer sprites are taller only because
their bows extend above their heads. The alchemist uses `37 × 71` (371 × 707
source aspect) so its full-height figure matches the other soldiers rather than
rendering oversized.

### Ballista

The ballista is a slow single-target siege tower, not an area-damage piece:

- `cost`: `500` copper; `upgrade_cost`: `100`
- `damage`: `[150, 225]` — level 1 one-shots a boar (68 HP) and a matted wolf
  (144 HP)
- `attack_rate`: `0.3` — one shot every ~3.33 seconds
- `range`: `420`
- `area_of_effect`: `false`
- `projectile_id`: `ballista_bolt` (`speed: 800` in `projectiles.json`,
  reusing `war_arrow.png`); longbow still uses `war_arrow` at `speed: 650`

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
  overlay using its `ui_unit_<id>` or `ui_tower_<id>` text key. On a completion
  that also earns the Land Patent, the client shows the Land Patent overlay
  first, then the unlock overlay, then the results card.

## Mob sprite anchors (`mobs.json`)

Tower Defense mobs use the same normalized anchor convention as placed pieces,
but with a mob-specific default:

```json
"anchor": { "x": 0.5, "y": 0.9 }
```

- `(0, 0)` is the top-left of the sprite rectangle and `(1, 1)` is the
  bottom-right. The default is bottom-centre lifted 10% of the sprite's height
  above the very bottom; placed units/towers keep their `{ "x": 0.5, "y": 1.0 }`
  default.
- The anchor is the mob's logical path point (`e.x` / `e.y`). Movement,
  waypoints, range/target selection, projectile aim/intercept, AoE centres,
  death-child spawn points, and the off-board sweep continue to use that point.
  The combat hitbox remains the authored `width × height` centred there.
- SimpleGame draws sprites centred on `obj.x / obj.y` and rotates/reflects them
  around that centre. To keep the anchor on the path through turns and
  reflections without modifying SimpleGame, the client transparently pads each
  mob image at load time so the configured anchor becomes the padded image
  centre. The visible art keeps its configured `width × height`; only the
  class's draw dimensions include the transparent padding. The raw sprite's
  `forward_vector` / `sprite_up_vector` frame is unchanged.
- If image loading or padding fails, the mob falls back to the original centred
  image (or a transparent placeholder) so the game loop never stalls waiting for
  a mob class to become loaded.
- Mob classes use a 15° SimpleGame reflection deadband
  (`defaultSpriteReflectionHysteresisDeg`) instead of the engine's 6° default,
  so side-view sprites moving near-vertically do not flip horizontally on small
  left/right track drift.
- `spawn_death_children` spacing uses the authored mob width, not the padded draw
  width.

## Validation

`tools/check_configs.py` validates:

- catalog root objects and entry shapes;
- `path_snap_distance` is a non-negative finite number;
- `anchor` is an object with finite `x`/`y` values in `[0, 1]` (units, towers,
  and mobs);
- `path_clearance` is a non-negative finite number;
- `projectile_id` / `projectile_ids` reference existing entries in
  `projectiles.json`;
- starting unit/tower ids exist;
- milestone ids are unique;
- milestone conditions use `levels_completed` with a positive count;
- reward unit/tower ids exist.

`tools/check_text_meta.py` covers the `ui_unit_<id>` unlock text.
