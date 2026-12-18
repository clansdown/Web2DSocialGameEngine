# Assarter of the Wildlands — Game Design

**Status:** v1 design reference. Implemented mechanics noted; tuning and par remain open.

**Sibling docs:**
- `docs/mini_game_rewards.md` — campaign vs ongoing reward precedence.
- `server/tables/weeding_sessions.md` — persisted session shape.
- `api/weedingStart.md` — start/resume API.
- `api/estimateOngoingRewards.md` — ongoing reward preview.
- `game/text/en/wd_*.txt` — player-facing rules, codex, and story text.

**Doc conflicts:** none. Player-facing copy remains authoritative for tone; this
document is the design-intent reference for mechanics and tuning.

## 1. Terms

| Term | Meaning |
|---|---|
| **Map** | A background image plus a normalized live-area rectangle (`grid_bounds`). The map owns the live-area aspect ratio. It does not contain plants, rocks, or a fixed grid size. |
| **Board config** | Assarter-wide generation rules: aspect tolerance, dimension bounds, default rock probability, minimum open bottom cells. |
| **Level definition** | Campaign config entry: map, difficulty, allowed tools/weeds/crops, optional board-shape rule, rock probability, optional explicit placements, text ids. |
| **Level instance** | A generated board for one playthrough: chosen `cols × rows`, rocks, initial plants. |
| **Session** | The persisted level instance plus round/action/progress state. |
| **Board option** | A selectable `cols × rows` shape for ongoing mode, with a tile count and reward. |

The map owns live-area geometry and aspect. The level definition owns rules and
placement parameters. The session owns generated state.

## 2. Player fantasy and pillars

The player is an **Assarter**: a settler clearing wild land into arable ground
for a future manor. The fantasy is methodical, physical labour under pressure
from the land itself — not combat heroics.

Pillars:

1. **Make a path.** You can only fight weeds you can reach from the front.
2. **Hold what you clear.** Crops convert temporary cleared ground into durable
   access and stop the interior being retaken.
3. **Bet on the land.** Weeds spread differently; you can leave ground open to
   shape a future sweep, or seal it before it turns against you.
4. **Relaxed optimization.** There is no hard fail state. Pressure comes from
   par, score, and the satisfaction of a clean, efficient clearance.

## 3. Core loop

A level is a turn-based grid puzzle.

- The board starts full of weeds.
- The player has **two actions per turn**.
- An action is: use the equipped tool on an accessible weed, switch tools, or
  plant a smother crop.
- When actions are spent, weeds spread into empty ground and a new round starts.
- The level is won when no non-rock cell contains a weed.
- There is no timer and no hard defeat. The player can forfeit.

The real decision space is not “which tool clears this weed.” It is:

- which part of the frontier to open;
- where a crop is worth an action;
- when to leave ground open for a future same-type sweep;
- when to spend a turn switching tools instead of clearing;
- how much risk to take with spreading.

## 4. The frontier

Accessibility is the central constraint.

- The bottom row is the entry edge.
- Empty and smothered cells are traversable.
- A weed is targetable only when adjacent to an accessible cell.
- Therefore the player is always fighting the **front**, not the whole board.

On small boards the front is short and forgiving. On larger boards the front
gets wider; crops and sweeps are what keep it manageable. Rocks create
chokepoints, which make a few crops enough to hold a corridor.

This is why rocks are terrain, not decoration: they shape the front.

## 5. Tools and weeds

Each tool has a damage profile against each weed. Some tools also sweep: when
they clear a weed, they clear the longer contiguous run of that same weed type in
the row or column.

The intended experience:

- every weed has a preferred tool;
- switching tools has a cost, so a mixed board is not free;
- sweeps reward planning and board shaping, not just correct matching;
- a tool that is excellent against one weed may be a poor general choice.

Tool switching and the weed matrix must remain legible. If the codex and the
config disagree, the design collapses into guesswork.

### Tool sprite frames

Tool sprites declare their raw-art frame in `game/config/weeding/tools.json`:

- `forward_vector` — the direction the raw art faces, in image space;
- `sprite_up_vector` — the raw art's up direction, perpendicular to forward.

Tool animation objects are drawn with `spriteAlignmentMode = "rotate"`. A swung
tool is a rigid body, so only rotation is correct. SimpleGame's `head-up` mode
mirrors a sprite mid-arc (`ctx.scale(1, -1)`) when its rotated up vector crosses
the orbit's outward normal; for a sickle that flips which side of the blade
leads, and the tool appears to swing backwards. Tools are never mirrored.

Authored frames: sickle, scythe, axe, and mattock face `+y` with up `-x` (the
tool lies on its side, head to the left); the billhook faces `-x` with up `-y`
(upright, facing left). Redrawing art means updating both vectors — the config
linter rejects a missing, zero-length, or non-perpendicular frame, and rejects
the retired `animation_forward_vector`.

Known risk: with mirroring gone, a tool drawn for one handedness can read as
back-handed when swung from the opposite side of a cell. Fix that with the art
or the arc's `facing`, never by re-enabling reflection.

## 6. Crops

Smother crops are the defensive layer.

- Rye is a permanent seal on one cell.
- Sunn hemp is intended to have a spreading/cover identity (implementation
  follow-up).
- Crops prevent weeds from retaking cleared ground and keep the access path
  open.
- Crops are not required by the win condition, but they are how a competent
  player makes a large board tractable.

The key decision is **where** to anchor the front, not whether to paint every
cell. Chokepoints, rocks, and map shape make some crop placements worth far more
than others.

## 7. Spread as a bet

Spread is deliberately stochastic. The player should be able to reason about
odds without being able to forecast the exact next board.

Design rules:

- Spread probability is weighted by adjacent weeds.
- The fastest or most common adjacent type can dominate a cell's odds, but it
  is not a deterministic “strongest wins” rule.
- Odds depend only on visible board state; no hidden modifiers.
- Par and score must tolerate variance.
- The codex should make per-type spread rates legible.

The intended strategy is “shaping a bet”: leave a gap near a type you want,
let it spread, then sweep the resulting line. Crops are how you close a bet you
no longer want open.

## 8. Patches

Patches should be **emergent**, not generated by default.

- The base board is mostly free placement.
- Rare generated seed colonies can make a board feel like a place.
- Most useful patches should come from the player leaving ground open and
  steering spread.
- All-patch generation would look artificial and make sweeps too easy.

## 9. Par and score

Par is the optimization target.

- Par means **a competent clear**, not the theoretical optimum.
- A par that assumes perfect play or perfect luck is wrong for this game.
- Score should reward efficient clearance, including crop and switch costs.
- Variance means par may need to be a band or expected-value target.
- Campaign rewards and ongoing silver should eventually reflect efficiency;
  today they do not.

**Open follow-up (WD-1):** replace the current estimator with a credible
competent-clear model. Until then, do not treat par as a balance signal.

## 10. Maps, live areas, and N×M boards

A map is an image and a live-area rectangle. The client subdivides that live
area into a `cols × rows` grid of square cells:

```text
cell_size = min(live_width / cols, live_height / rows)
```

The grid is centered; the smaller axis gets margins. There are no rectangular
cells.

The chosen grid must fit the map's live-area aspect within a global tolerance.
This lets a square live area host 4×4 or 5×5, while a wide live area hosts
8×4. Campaign levels are fixed. Ongoing mode offers generated board options so
the player can choose how much challenge and session length they want.

Larger boards are non-linearly harder because tile count, front width, and
spread opportunities all grow. The player's size choice is therefore a
challenge choice.

## 11. Procedural rocks

Rocks are generated at level-start time, not authored into the map.

- Global default rock probability; per-level/ongoing override.
- Procedural rocks debut at Wildlands level 8. Levels 1–7 explicitly disable
  them so the tutorial sequence can introduce tools, weeds, and crops first.
- Rocks are permanent, non-targetable, non-plantable, and block spread.
- Rocks may appear on the bottom row, but generation must leave the configured
  minimum number of bottom-entry cells open.
- Every non-rock cell must remain reachable from the bottom through non-rock
  cells.
- If a random layout violates those invariants, the generator repairs it by
  opening bottom cells and removing rocks on minimum-cost paths into isolated
  regions.
- Authored explicit rocks are strict; invalid layouts are rejected.

Rocks are rendered as an optional sprite with a grey-circle fallback. The
sprite is sized exactly like a plant: `board.json` declares a `rock_sprite`
authored frame (`render_width`, `render_height`, `overlap_x`, `overlap_y`), and
the client stretches the art into `cell + 2 × overlap × (cell / render)` — the
same box a plant occupies, never aspect-fit. Art is authored trimmed to its
alpha bounds. Plant and rock sizing share one function
(`client/src/minigames/weeding/sprite_box.ts`) so they cannot diverge.

## 12. Explicit placements

Campaign configs may specify exact rocks and initial plants. These are
exceptions for authored puzzles, not the default content pipeline.

Generation is the default because the game needs many boards without dozens of
hand-authored layouts:

- campaign configs define rules, shape targets, and probabilities;
- the server generates the instance at play time;
- ongoing mode generates board options from the map and base shape.

## 13. Campaign and ongoing

### Campaign

- Onboarding is delivered by level-scoped guided tours (`wd_first_furrow`
  through `wd_sunn_hemp`) rather than modal intro text.
- The Wildlands-Marche: levels 1–9, ending in the Land Patent.
- The Great Wildlands Marche: levels 10–25, ending in the right to found a
  barony.
- Campaign shape is fixed per level. Rocks (from level 8) and plants vary per
  play.
- The initial campaign keeps 4×4 through level 7, opens to 5×4 at level 8, and
  finishes at 5×5 at level 9. Later campaign levels default to 4×4.
- Campaign rewards are configured in the quest files; currently zeroed.

### Ongoing

- Available after the campaign tracks.
- The player chooses a generated board shape and difficulty.
- Rewards are silver from the shared ongoing pool, with diminishing returns.
- Before a manor exists, rewards are display-only.

## 14. Content strategy

- Keep maps as art + live-area rectangles.
- Use shape rules and rock probability to produce variety.
- Save explicit placements for tutorial or special levels.
- Tune rock probability and aspect tolerance with playtesting, not intuition.
- Do not add new weed types when a new map constraint would create more
  interesting decisions.

## 15. Explicitly deferred

- **WD-1:** replace par with the competent-clear model and score bands.
- **WD-2:** verify that spread is weighted by all adjacent weeds.
- Sunn hemp’s intended spreading/cover behaviour.
- Multiple rock types.
- Rectangular cells.
- More map art and hand-authored campaign layouts.
- Reward tuning tied to par/efficiency.
- Bestiary mobile/Escape fixes (shared Tower Defense TODOs in `TODO.md`).

## 16. Decision log

1. **Relaxed optimization, not survival.** No hard fail state; par and score
   provide pressure. — Keeps the game about planning rather than reaction.
2. **Crops secure ground and access.** Crops are the main answer to the front
   being retaken. — This is the observed playtest behaviour and the core
   tactical layer.
3. **Spread is stochastic with transparent odds.** No exact next-turn forecast.
   — Preserves betting and replayability without making luck opaque.
4. **Patches are emergent.** Generated boards are mostly free placement, with
   rare seed colonies. — Avoids artificial-looking boards and free sweeps.
5. **Maps own live-area aspect; levels choose the subdivision.** — Lets one map
   support several board shapes while keeping art authored.
6. **Rocks are generated per level.** — Avoids multiplying map art and gives
   topology variety.
7. **Rocks may touch the bottom row but cannot choke it.** — Allows interesting
   entry shapes without unwinnable or degenerate boards.
8. **Generation is the default; explicit placements are exceptions.** — The
   content budget cannot support dozens of hand-authored layouts.
9. **Rocks debut at level 8, not level 1.** — Levels 1–7 are the teaching
   sequence; each introduces a tool, weed, or crop, and a rock can make an
   instruction impossible to demonstrate.
10. **Tool sprites rotate and never mirror.** — A swung tool is a rigid body.
    Reflection flips which side of the blade leads, so the tool reads as
    travelling backwards partway through an arc.
