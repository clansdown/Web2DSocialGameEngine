# SimpleGame Changes Needed

## Assarter tour action window — implemented

The three capabilities Ravenest requested for the Assarter `first_cut` step are
implemented upstream (`d6163f0`, "Add tour suspension and host-driven step
completion"):

1. **Dim is visual only.** `TourStep.dim` no longer implies an interaction mode;
   an explicit `interaction` still blocks canvas input with the dimmer off.
2. **Host-driven step completion.** `TourStep.completion: "host"` disables
   target-press and camera-settled advancement, and the host completes the step
   with `completeTourStep(stepKey)` / `TourController.completeHostStep(stepKey)`.
3. **Overlay suspend and resume.** `suspendTour(freezeCamera?)` /
   `resumeTour()` hide the whole surface (dimmer, card, controls, shield,
   pointer) while the tour stays active, publishing `TourViewState.suspended`.

Ravenest uses them as follows:

- `game/config/tours.json` `first_cut` sets `advance_on_action:
  "tool_action_complete"`, which `tour_engine.ts` maps to `completion: "host"`.
- The step keeps a light `dim_color`, so its spotlight hole and ring still cue
  the target before the press.
- `WeedingGame` calls the host's `begin_action()` immediately before the tool
  animation, which suspends the overlay, and `complete_action()` when the
  animation and board update finish, which resumes and completes the step.
- Because suspension releases canvas input, the weeding game gates cells, tool
  and crop buttons, Forfeit, and the Tour button on a single `is_input_locked()`
  predicate.

## Sprite anchor/origin (requested)

**Request:** add a native per-game-object sprite anchor/origin offset
(`spriteAnchor: { x, y }`, normalized in the image rectangle) so `draw()`
places and rotates/reflects the sprite around a configured anchor rather than
always around the image centre.

**Current Ravenest workaround:** Tower Defense mob sprites are transparently
padded client-side in `mob_sprite_loader.ts` so the anchor becomes the padded
image centre; SimpleGame's existing rotated/reflected draw then pivots around
the anchor. No SimpleGame files are modified. A native origin would let
Ravenest drop the padding step.

## Previously requested

The earlier callback-type, transform-aware input-mapping, text-measurement,
wrapping-row, and HUD-inheritance requests are implemented in SimpleGame.
Ravenest now uses the native `setInputTransform()` path and the measured
`Row`/`Text` layout APIs directly.
