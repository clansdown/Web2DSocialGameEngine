import type { Button } from '../../../SimpleGame/ui/src/lib/button';
import type { Column } from '../../../SimpleGame/ui/src/lib/layout';
import type { Text } from '../../../SimpleGame/ui/src/lib/gameclasses';
import type { TourRect } from '../../../SimpleGame/ui/src/lib/tour/tour-types';
import type { tour_target_registry } from '../../lib/tours/tour_targets';

/** Live TD targets used to bind semantic tour IDs. */
export type td_tour_target_source = {
  board_width: number;
  board_height: number;
  spawn_area: TourRect | null;
  destination_area: TourRect | null;
  wave_button: Button | null;
  help_button: Button | null;
  menu_button: Button | null;
  forfeit_button: Button | null;
  copper_readout: Text | null;
  lives_readout: Text | null;
  unit_picker: Column | null;
  tower_picker: Column | null;
  piece_buttons: ReadonlyMap<string, Button>;
};

/**
 * Registers every TD-owned target ID on the per-game registry.
 *
 * Static HUD IDs are registered directly. Piece buttons are registered as
 * composite families so config IDs such as `td.unit:swordsman` resolve from the
 * game-content piece ID.
 *
 * @param registry - Per-game tour target registry
 * @param targets - Live TD objects
 */
export function register_td_tour_targets(
  registry: tour_target_registry,
  targets: td_tour_target_source
): void {
  registry.register('td.board', () => ({
    kind: 'boardRect',
    rect: {
      x: 0,
      y: 0,
      width: targets.board_width,
      height: targets.board_height
    }
  }));

  const spawn_area = targets.spawn_area;
  if (spawn_area) {
    registry.register('td.spawn_area', () => ({
      kind: 'boardRect',
      rect: spawn_area
    }));
  }

  const destination_area = targets.destination_area;
  if (destination_area) {
    registry.register('td.destination_area', () => ({
      kind: 'boardRect',
      rect: destination_area
    }));
  }

  if (targets.wave_button) {
    registry.register('td.wave_button', () => targets.wave_button);
  }
  if (targets.help_button) {
    registry.register('td.help_button', () => targets.help_button);
  }
  if (targets.menu_button) {
    registry.register('td.menu_button', () => targets.menu_button);
  }
  if (targets.forfeit_button) {
    registry.register('td.forfeit_button', () => targets.forfeit_button);
  }
  if (targets.copper_readout) {
    registry.register('td.copper_readout', () => targets.copper_readout);
  }
  if (targets.lives_readout) {
    registry.register('td.lives_readout', () => targets.lives_readout);
  }
  if (targets.unit_picker) {
    registry.register('td.unit_picker', () => targets.unit_picker);
  }
  if (targets.tower_picker) {
    registry.register('td.tower_picker', () => targets.tower_picker);
  }

  registry.register_family('td.unit', id => targets.piece_buttons.get(id) ?? null);
  registry.register_family('td.tower', id => targets.piece_buttons.get(id) ?? null);
}
