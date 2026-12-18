import type { Button } from '../../SimpleGame/ui/src/lib/button';
import type { GameObject } from '../../SimpleGame/ui/src/lib/gameclasses';
import type { Column } from '../../SimpleGame/ui/src/lib/layout';
import type { tour_target_registry } from '../lib/tours/tour_targets';

/**
 * Live manor objects used to bind semantic tour IDs.
 *
 * Every field is read at resolve time, never captured once, because the manor
 * rebuilds its board objects whenever a construction tier changes
 * (`renderBuildings()` in ManorMenu).
 */
export type manor_tour_target_source = {
  board_width: number;
  board_height: number;
  hud_column: Column | null;
  build_palette: Column | null;
  build_button: Button | null;
  economy_button: Button | null;
  production_button: Button | null;
  retinue_button: Button | null;
  reeve_button: Button | null;
  main_button: Button | null;
  build_buttons: ReadonlyMap<string, Button>;
  /** Resolved on demand: the manor object is recreated by `renderBuildings()`. */
  manor_house: () => GameObject | null;
};

/**
 * Registers every manor-owned tour target ID on the per-game registry.
 *
 * Static HUD IDs are registered directly. Palette buttons are registered as the
 * composite family `manor.building:<type_id>` so authored tours can name a
 * concrete building type.
 *
 * @param registry - Per-game tour target registry
 * @param targets - Live manor objects
 */
export function register_manor_tour_targets(
  registry: tour_target_registry,
  targets: manor_tour_target_source
): void {
  registry.register('manor.board', () => ({
    kind: 'boardRect',
    rect: {
      x: 0,
      y: 0,
      width: targets.board_width,
      height: targets.board_height
    }
  }));

  registry.register('manor.manor_house', () => targets.manor_house());

  if (targets.hud_column) {
    registry.register('manor.hud', () => targets.hud_column);
  }
  if (targets.build_palette) {
    registry.register('manor.build_palette', () => targets.build_palette);
  }
  if (targets.build_button) {
    registry.register('manor.build_button', () => targets.build_button);
  }
  if (targets.economy_button) {
    registry.register('manor.economy_button', () => targets.economy_button);
  }
  if (targets.production_button) {
    registry.register('manor.production_button', () => targets.production_button);
  }
  if (targets.retinue_button) {
    registry.register('manor.retinue_button', () => targets.retinue_button);
  }
  if (targets.reeve_button) {
    registry.register('manor.reeve_button', () => targets.reeve_button);
  }
  if (targets.main_button) {
    registry.register('manor.main_button', () => targets.main_button);
  }

  registry.register_family('manor.building', type_id =>
    targets.build_buttons.get(type_id) ?? null);
}
