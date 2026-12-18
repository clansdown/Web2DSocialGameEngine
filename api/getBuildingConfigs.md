# POST /api/getBuildingConfigs

Get building type configurations for the manor system. **Requires authentication.** No parameters other than `auth`.

## Request

```json
{
  "auth": { "username": "player_one", "token": "<session token>" }
}
```

No required or optional parameters.

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "home_base": {
      "width": 5,
      "height": 5,
      "max_level": 10,
      "can_build_outside_wall": true,
      "display_name": "Manor House",
      "image": "/images/manor/buildings/manor_house_1.png",
      "construction_image": "/images/manor/buildings/manor_house_1-construction.png",
      "level_images": [
        "/images/manor/buildings/manor_house_1.png",
        "/images/manor/buildings/manor_house_2.png",
        "/images/manor/buildings/manor_house_3.png",
        "/images/manor/buildings/manor_house_4.webp",
        "/images/manor/buildings/manor_house_5.webp",
        "/images/manor/buildings/manor_house_5.webp",
        "/images/manor/buildings/manor_house_5.webp",
        "/images/manor/buildings/manor_house_5.webp",
        "/images/manor/buildings/manor_house_5.webp",
        "/images/manor/buildings/manor_house_5.webp"
      ],
      "level_construction_images": [
        "/images/manor/buildings/manor_house_1-construction.png",
        "/images/manor/buildings/manor_house_2-construction.webp",
        "/images/manor/buildings/manor_house_3-construction.webp",
        "/images/manor/buildings/manor_house_4-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp",
        "/images/manor/buildings/manor_house_5-construction.webp"
      ],
      "construction_times": [60, 20, 40, 120, 300, 900, 1800, 3600, 7200, 14400],
      "costs": { "gold": 0, "wood": 0 },
      "min_manor_level": 1
    },
    "villein": {
      "width": 3,
      "height": 3,
      "max_level": 5,
      "display_name": "Peasant Cottage",
      "image": "/images/manor/buildings/peasant.png",
      "construction_image": "/images/manor/buildings/peasant-construction.png",
      "construction_times": [30, 35, 50, 70, 90],
      "costs": { "gold": 40, "wood": 20 },
      "min_manor_level": 1
    },
    "build_order": ["road", "woodcutter", "peasant", "wood_hewer", "collier", "blacksmith", "miller", "bloomery", "chapel"]
  }
}
```

### Behavior

- Image fields are resolved server-side on every request against the mounted content image root and always present:
  - `image` / `level_images[]`: completed art per level (index 0 = level 1, length `max_level`). Config `level_images` entries are explicit paths or `null`; a `null`/omitted level inherits the nearest lower explicit image, ultimately `image`. Levels beyond the authored/drawn art inherit the highest available lower level (e.g. `home_base` levels 6–10 resolve to the level-5 image).
  - `construction_image` / `level_construction_images[]`: construction art per target level. An explicit config `construction_image` is the level-1 override and fallback. Otherwise construction art is detected from the completed path as `<stem>-construction.<any supported extension>` (source extension first, then `.png`, `.webp`, `.jpg`, `.jpeg`, `.avif`). A distinct higher-level completed image checks its derived candidate first and falls back to the previous level's resolved construction image; a missing level-1 construction falls back to the completed image. Adding a construction file on disk is reflected on the next config fetch without SIGHUP.
- `costs` is an object with level-1 costs for `gold`, `wood`, `beams`, `boards`, `iron`, `ironwork`, `silver_pence`, ... keys (whichever exist; `stone` was removed from the game)
- `min_manor_level` is extracted from `prerequisites[0].manor_level`, defaults to 1
- `arable_acres` is present on every building type (the acres it claims; 0 if the config omits it). A building may only be placed when the fiefdom has ≥ this many acres available.
- `forest_acres` is present on every building type (off-map forest acres claimed by the wood producers: woodcutter 80 / coppicer 60 / timber_hauler 70; 0 otherwise). A wood producer may only be placed when the fiefdom has ≥ this many forest acres available.
- `class` is present on every building type (its definitive grouping — e.g. `peasant` for villein/freeholder/yeoman, `flourmill` for miller/windmill/watermill; empty string if unset).
- `exclusive_group` is present on every building type (the mutually-exclusive group id — at most one building from the group may exist; empty string if the type is not in a group). The client uses it to hide the other members of an occupied group from the build palette.
- `build_order` is an array of building type IDs from `game/config/manor_ui.json`. It governs the **order** of the build-palette buttons in the UI only — the client still applies its own display filters (manor level, `display_name`/`image` presence, exclusive-group occupancy, affordability, prerequisites, `max_per_fiefdom`, arable land). Level-locked and exclusive-group-conflicting types are **hidden** (not greyed); affordability/prerequisite/`max_per_fiefdom` still grey out. Type IDs not listed sort after every listed one (stable). Omitted/invalid `build_order` returns an empty array and the client falls back to alphabetical order.
- The full building type config from `fiefdom_building_types.json` is included (per-day production fields, daily_cost, modifiers, etc.), including `road_tiles`/`road_tiles_canonical` for road auto-tiling and `road_morale` for morale sources.
- **`descriptions` internal notes are stripped** server-side — the config's `descriptions` arrays (formal in-config design notes) never appear in this response.
- Road config example:
  ```json
  "road": {
    "width": 1, "height": 1, "max_level": 1,
    "display_name": "Road",
    "image": "/images/manor/buildings/road_four_way.png",
    "silver_pence_cost": [1],
    "construction_times": [0],
    "costs": { "silver_pence": 1 },
    "min_manor_level": 1,
    "road_tiles": { "straight": "...", "corner": "...", "three_way": "...", "four_way": "..." },
    "road_tiles_canonical": { "straight": ["e", "w"], "corner": ["n", "e"], "three_way": ["n", "e", "w"] }
  }
  ```

### Error

- Missing/invalid `auth` → `needs_auth` response (same as other authenticated endpoints).
- No config-data errors — this is a config query with no parameters.
