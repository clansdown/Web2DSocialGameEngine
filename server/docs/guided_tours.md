# Guided Tours

Ravenest builds guided tours on top of SimpleGame's tour primitive. SimpleGame
receives live objects and rectangles; Ravenest owns the catalog, target IDs,
text loading, progress, and auto-start policy.

## Layering

- **SimpleGame** — `startTour`, `TourOverlay`, target/card/camera rendering.
- **Ravenest client tour engine** — target-ID registry, catalog/progress loading,
  config-to-`TourStep` translation, auto-start/replay.
- **Game data** — `game/config/tours.json` and `game/text/<lang>/tour_*.txt`.
- **Server** — serves the catalog and stores per-character progress.

No SimpleGame files are modified.

## Catalog

The catalog lives at `game/config/tours.json` and is loaded by
`GameConfigCache` as `tours.json`. It participates in SIGHUP reloads and is not
included in `getAllConfigs`; it is served by `getTourCatalog`.

```json
{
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
      "theme": {
        "accent_color": "#d8b46a",
        "dim_color": "rgba(8, 10, 14, 0.45)"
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
```

Fields:

- `id` — lowercase snake_case, globally unique.
- `game` — owning game ID.
- `version` — positive integer; bumping it re-arms auto-start (unless
  `rearm_on_version` is false).
- `rearm_on_version` — optional boolean, default `true`. When `false`, a
  terminal progress row suppresses the tour regardless of `version`, so a
  content bump never makes a finished player watch it again; a `started` row
  still re-arms. Use it for true one-shot onboarding.
- `priority` — higher starts first when more than one tour is eligible, and it
  is the replay order for the Tour button (highest wins).
- `auto_start` — whether the tour may start without a click. `false` marks a
  tour the game starts itself; it never auto-starts, and
  `GuidedTourHost.start_tour_once()` suppresses it once its current version has
  a terminal progress row (`completed`/`skipped`).
- `level_ids` — optional positive level IDs. When present, the tour is eligible
  only on those levels; absent means every level of the game. The client filters
  before auto-start and manual replay, so level mapping stays in game data.
- `pause` — passed to SimpleGame.
- `close_on_escape` — passed to SimpleGame; defaults true. All current tours
  disable it so there is no hidden skip path.
- `controls` — optional SimpleGame control visibility and button labels. Label
  values are text IDs resolved through the text system; `skip: false` removes
  the Skip button.
- `theme` — optional game-data settings: colors, card styling,
  `dim_color`, `read_only_highlight`, and pointer motion defaults.
- `camera` — optional camera defaults.
- `steps` — non-empty authored step array.

Step fields:

- `id`, `text_id`
- `target`
- `placement`, `interaction`, `keyboard`, `target_bounds`
- `advance_on_target_press`, `advance_on_camera_settled`, `advance_on_action`
  (mapped to SimpleGame's `completion: "host"`)
- `highlight`, `pointer`, `dim`, `dim_color`, `camera`
- `controls` — optional per-step control overrides (including label text IDs)

`pointer` is opt-in: omit it or set it to `false` for no pointer, use `true` for
the theme defaults, or supply an object with `style`, `color`, `width`, `size`,
`motion`, and `motion_duration_ms`.

`interaction` values:

| Value | Spotlight hole | Canvas input | Card input | Target press advances |
|---|---|---|---|---|
| `blocked` | no | blocked | yes | no |
| `blocked-target` | yes | blocked, including the hole | yes | no |
| `target` | yes | target is click-through; rest blocked | yes | yes by default |
| `passthrough` | yes | game remains interactive | yes | yes by default |

`blocked-target` requires a target; without one it falls back to `blocked`.
Use it for read-only highlights. Use `target` only when the player must click
the highlighted object.

Target descriptors:

```json
{ "kind": "target_id", "id": "td.wave_button" }
{ "kind": "board_rect", "rect": { "x": 0, "y": 0, "width": 100, "height": 100 } }
{ "kind": "screen_rect", "rect": { "x": 0, "y": 0, "width": 100, "height": 100 } }
```

Prefer `board_rect` for game areas. `screen_rect` is canvas-size-dependent and
is intended only for special host geometry.

## Contrast and read-only styling

All Ravenest tours use:

```json
"dim_color": "rgba(8, 10, 14, 0.45)"
```

The lighter dim keeps the board, path, and HUD context visible while the
spotlight hole and ring preserve the focus. The tour card has its own opaque
surface, so card readability does not depend on the dim opacity.

`dim` is visual only: it does not select an interaction mode. Setting
`dim: false` removes the dimmer (and therefore the spotlight hole) while an
explicit `interaction` still blocks input. Suspending a tour removes the entire
surface, dim included.

SimpleGame's read-only ring defaults are muted, thin, and unanimated. Ravenest
does not override `theme.read_only_highlight`; the derived color comes from the
theme's `card_muted_text_color` (`#b8ad9b`).

Pointers are opt-in. Ravenest enables them only on steps where the player is
meant to act on the highlighted object:

- Tower Defense: `picker`, `placement_area`, `wave_button`, `help`.
- Assarter: `first_cut`.

Informational targets and all read-only Assarter targets have no pointer.

## Target IDs

The Ravenest client engine owns target IDs because it creates the buttons and
widgets. Game data references those IDs; SimpleGame never sees them.

Grammar:

```text
game.category[:instance]
```

Tower Defense IDs:

```text
td.board
td.spawn_area
td.destination_area
td.wave_button
td.help_button
td.menu_button
td.forfeit_button
td.copper_readout
td.lives_readout
td.unit_picker
td.tower_picker
td.unit:<unit_id>
td.tower:<tower_id>
```

Weeding IDs:

```text
wd.board
wd.entry_edge
wd.round_status
wd.actions_status
wd.forfeit_button
wd.finish_button
wd.tour_button
wd.first_weed
wd.tool:<tool_id>
wd.crop:<crop_id>
wd.cell:<x>_<y>
```

Manor IDs:

```text
manor.board
manor.manor_house
manor.hud
manor.build_palette
manor.build_button
manor.economy_button
manor.production_button
manor.retinue_button
manor.reeve_button
manor.main_button
manor.building:<building_type_id>
```

The manor house and every HUD/palette object are resolved on demand, so a
`renderBuildings()` rebuild cannot leave a stale reference in the registry.
Manor tour steps are read-only (`blocked-target`) because the manor cannot be
driven by a tour: panels are DOM cards and the build palette starts hidden.

Static IDs are registered directly. Composite families are registered with
`register_family`; the suffix is a game-content ID from the Weeding tool/crop
catalog or a cell coordinate pair. The registry is per game instance and is
cleared on teardown.

The client preflights every `target_id` before auto-starting. A missing text ID
or target ID blocks auto-start and logs the content error.

`wd.finish_button` is used by the win-screen tour. `wd.forfeit_button` maps to
the same button and remains a valid target ID, though no current tour uses it.

## Progress

`character_tour_progress` stores one row per character/tour. See
`server/tables/character_tour_progress.md`.

Status precedence:

```text
started < skipped < completed
```

`tour_version` is monotonic. A new version re-arms auto-start; a terminal row
does not get downgraded by replay.

Client policy:

- mark `started` when the tour opens;
- mark `completed`/`skipped` at terminal callbacks;
- auto-start when no row exists, the row version is older, or the row is a
  same-version `started` row;
- reloading or reopening the game during a tour re-arms auto-start and restarts
  the tour from step 1; there is no mid-tour resume;
- only `completed`/`skipped` rows suppress auto-start for the current version;
- a tour with `rearm_on_version: false` is suppressed by any terminal row, no
  matter the version; only `started` re-arms it;
- always allow manual replay;
- progress writes are best-effort and never block gameplay.

## Server API

- `getTourCatalog` — public catalog (optional `game` filter).
- `getTourProgress` — authenticated per-character rows.
- `updateTourProgress` — authenticated, catalog-validated status/version update.

The server validates character ownership, status, catalog tour ID, catalog
version bound, and step index. It cannot validate that a target ID is registered
in a client game instance; that is the client preflight's job.

## Client files

```text
client/src/lib/tours/tour_types.ts
client/src/lib/tours/tour_catalog.ts
client/src/lib/tours/tour_auto_start.ts
client/src/lib/tours/tour_progress.ts
client/src/lib/tours/tour_targets.ts
client/src/lib/tours/tour_engine.ts
client/src/components/GuidedTourHost.svelte
client/src/minigames/tower_defense/td_tour_targets.ts
client/src/minigames/weeding/wd_tour_targets.ts
client/src/manor/manor_tour_targets.ts
```

`GuidedTourHost` is generic. It mounts `TourOverlay`, loads catalog/progress,
filters by `level_id`, runs auto-start, exposes `start_tour()` for game replay
controls, and exposes `has_tour_for_level()` for showing/hiding the replay
button.

## Tower Defense

The TD canvas and tour overlay are wrapped in a canvas-sized relative container.
`register_td_tour_targets` binds the TD HUD/pickers and piece families after the
HUD is created. The host becomes ready after engine setup. Auto-start is allowed
only while the game is in the placement phase (`!roundStarted`).

`td_first_steps` disables the Skip button and Escape skip, and uses
`ui_tour_back` / `ui_tour_next` / `ui_tour_finish` for localized control labels.
Its step order is intro → spawn approach → path exit/failure warning → copper
and the per-wave bounty cap → unit picker → placement → wave button → Help.
The target steps use `passthrough` because the HUD and placement area remain
usable. Pointers are enabled only on the unit picker, placement area, wave
button, and Help; the spawn, destination, and copper steps are informational.

The spawn and destination highlights are semantic targets, not hardcoded
coordinates: `td.spawn_area` covers the primary spawn and first path segment,
and `td.destination_area` covers the primary end point and final path segment.
Both are derived from the active map's normalized metadata, padded by
`PATH_BUFFER_RADIUS`, and clamped to the board. This keeps the tour correct on
every TD map, including level 1 (`map_10`).

The old OPFS `td_intro_seen` gate is removed for TD. The first tour now owns
first-time onboarding.

## Assarter / Weeding

The Weeding canvas is wrapped in a canvas-sized relative container. After the
board, toolbar, HUD, and live targets are created, `register_wd_tour_targets`
binds the board, entry edge, status readouts, Forfeit/Finish button, Tour
button, tool/crop families, cell family, and the dynamic `wd.first_weed`
resolver. `GuidedTourHost` is then marked ready.

There are nine level-scoped tours, `wd_first_furrow` through `wd_sunn_hemp`.
Each uses `level_ids: [N]`; levels 10–25 have no tour. `wd_first_furrow` closes
on the `par` card, which explains par and notes that clearing the last weed
seeds the field with a cover crop. Skip is disabled and
Escape does not skip on every Assarter tour. Level 1 contains the only
interactive step: `first_cut` uses `target`, opts into a pointer, and highlights
`wd.first_weed`. It does not advance on the press that starts the cut; it sets
`advance_on_action: "tool_action_complete"`, which the tour engine maps to
SimpleGame's `completion: "host"`. The step keeps its Next control as a manual
escape, so a rejected completion cannot dead-end the tour, and uses a lighter
per-step `dim_color` so the spotlight hole and ring still cue the target before
the press. The remaining target steps use `blocked-target`: the spotlight hole is
visible, but all canvas input, including the hole, is blocked. Intro steps use
`blocked` and have no target.

`first_cut` also has an **action window**. `WeedingGame` calls the host's
`begin_action()` immediately before the tool animation, which suspends the whole
overlay (`suspendTour(true)`), and `complete_action()` when the animation and
board update finish, which resumes the overlay and completes the host step with
`completeTourStep(stepKey)`. Suspension removes the dimmer, card, controls, input
shield, and pointer, so the swing and the cleared line are fully unobstructed.
Because suspension releases canvas input, the game gates cells, tool and crop
buttons, Forfeit, and the Tour button on one `is_input_locked()` predicate
(`turnPending || won || isToolAnimating`). A rejected completion leaves the step
in place with Next available and logs one warning; there is no retry.

`advance_on_action` is host-driven and mutually exclusive with
`advance_on_target_press`; it requires a target. A host step that also hides the
Next control has no automatic or manual advance path, which the config linter
reports as a warning.

### Win-screen tour

`wd_first_harvest` is a separate, non-auto, single-step tour
(`auto_start: false`, `priority: 50`, `level_ids: [1]`). `WeedingGame` starts it
from the level-1 win branch with `GuidedTourHost.start_tour_once()`, after
ending any active tour. The step highlights `wd.finish_button` with
`interaction: "target"` and `target_bounds: "hitbox"`, so the player can press
the Finished button through the spotlight; pressing it both claims the hyde and
completes the tour. `handleGameWon()` also finishes the tour before navigation,
so completion is recorded even if the page unmounts first. The tour appears once
per version: a terminal progress row suppresses it, a `started` row re-arms it.

Because the win screen also shows the outro card, the harvest step uses
`placement: "left"` so the tour card does not collide with the top-centre
outro.

The Tour button replays the current level's tour and is hidden when no eligible
tour exists. The global OPFS `wd_intro_seen` gate and the per-level
`text_intro` modal are removed from Wildlands levels; `wd_intro_*` and
`wd_weeding_intro` are retired legacy text and are no longer referenced by
gameplay.

The Assarter codex text must stay aligned with `plants.json` and `tools.json`;
the tool/weed descriptions were corrected alongside the tours.

## Manor

The manor screen (`client/src/components/ManorMenu.svelte`, hub activity
`#/activity/manor`) is not a `MiniGameContainer` minigame, but it owns a
SimpleGame canvas, so it mounts the same host:

```svelte
<GuidedTourHost
  canvas={canvasEl}
  character_id={$currentCharacter?.id ?? null}
  game="manor"
  target_registry={tour_registry}
  definition_id="manor_first_steps"
  ready={tour_ready}
  on_tour_started={handle_tour_started}
/>
```

`register_manor_tour_targets` (in `client/src/manor/manor_tour_targets.ts`) is
called from `setupGame()` after the HUD columns and palette buttons exist.
Every target is a resolver, including the manor house, because
`renderBuildings()` destroys and recreates board objects whenever a construction
tier changes.

### Onboarding gates

The manor has two sequential gates, both one-shot per character:

1. **Story card.** `player_game_state.manor_intro_seen` (server), dismissed via
   `/api/acknowledgeManorIntro`. The card body is `manor_intro` with
   `ui_manor_intro_title` / `ui_manor_intro_begin`.
2. **Guided tour.** `manor_first_steps`, which starts only when the story card
   is dismissed **and** the manor house has finished building
   (`fiefdomData.manor_level >= 1`). `tour_ready` is derived from both, so the
   host's single auto-start attempt happens when the second gate opens — which
   may be up to a minute after the screen opens, when the construction poll
   reports completion.

The tour sets `rearm_on_version: false`, so it is never re-shown after a
content bump. There is no replay control; the tour is documentation-grade
onboarding, not a reference.

### Read-only by design

`manor_first_steps` has seven steps: intro card, manor house, HUD column, Build,
Economy, Production, Reeve. Every targeted step is `blocked-target` with no
pointer. The tour cannot open a panel (panels are Bootstrap DOM cards) and the
build palette starts hidden, so no step depends on game state the tour cannot
guarantee. `on_tour_started` closes any open panel, clears the building card,
and exits placement before the first card renders.

## Validation

- `tools/check_configs.py` validates `tours.json`, including `level_ids`, target
  ID syntax, step text IDs, control-label text IDs, text-file existence, rect
  values, enums, `blocked-target` targets, pointer motion, dim colors, read-only
  highlight options, and duplicate IDs.
- `tools/check_text_meta.py` validates step text context.
- `tools/tours_smoke.sh` covers catalog/progress API behavior, including the
  non-auto `wd_first_harvest` entry.
- `tools/tour_auto_start_test.mjs` (wired into `npm run check`) covers the
  no-row/version/started/terminal auto-start matrix and the
  `should_show_tour_once` matrix for event-started tours.
- `tools/tour_areas_test.mjs` (wired into `npm run check`) covers the TD
  spawn/destination bounds, padding, board-edge clamping, and missing-map
  fallbacks.
- `tools/tour_config_test.mjs` (wired into `npm run check`) covers the
  read-only Assarter interaction policy, pointer opt-ins, the `0.45` tour dim,
  the deferred `first_cut` advance and its light dim, the `par` closing card,
  the win-screen `wd_first_harvest` shape, and the Wildlands rock debut level.
- `tools/assarter_text_test.mjs` (wired into `npm run check`) rejects combat
  and weapon vocabulary in `wd_*` and `tour_wd_*` English text, and asserts the
  sickle and par cards carry their mechanic lines.
- Manual checks cover target resolution, board rectangles, auto-start, reload
  re-arm, replay, version re-arm, mid-wave resume, resize, and teardown.
