import type { GameObject } from '../../../SimpleGame/ui/src/lib/gameclasses';
import type { Text } from '../../../SimpleGame/ui/src/lib/gameclasses';
import type { Button } from '../../../SimpleGame/ui/src/lib/button';
import type { TourRect } from '../../../SimpleGame/ui/src/lib/tour/tour-types';
import type { tour_target_registry } from '../../lib/tours/tour_targets';

/** Live Weeding cell fields used by tour targets. */
export type wd_tour_cell = GameObject & {
  gridX: number;
  gridY: number;
  plantType: string | null;
  isSmotherCrop: boolean;
  isBlocked: boolean;
  isAccessible: boolean;
};

/** Live Weeding targets used to bind semantic tour IDs. */
export type wd_tour_target_source = {
  board_width: number;
  board_height: number;
  grid_rect: TourRect;
  entry_rect: TourRect;
  round_text: Text | null;
  actions_text: Text | null;
  forfeit_button: Button | null;
  tour_button: Button | null;
  tool_buttons: ReadonlyMap<string, Button>;
  crop_buttons: ReadonlyMap<string, Button>;
  cells: readonly wd_tour_cell[];
};

/**
 * Finds the lowest accessible weed cell, preferring the leftmost cell on the
 * bottom-most row.
 *
 * @param cells - Live Weeding cells
 * @returns The first accessible weed, or null
 */
function find_first_accessible_weed(
  cells: readonly wd_tour_cell[]
): GameObject | null {
  let best: wd_tour_cell | null = null;
  for (const cell of cells) {
    if (cell.isBlocked || cell.isSmotherCrop || !cell.plantType ||
        !cell.isAccessible) {
      continue;
    }
    if (!best ||
        cell.gridY > best.gridY ||
        (cell.gridY === best.gridY && cell.gridX < best.gridX)) {
      best = cell;
    }
  }
  return best;
}

/**
 * Resolves a `x_y` cell instance to a live Weeding cell.
 *
 * @param cells - Live Weeding cells
 * @param instance - Cell instance such as `1_2`
 * @returns The matching cell, or null
 */
function find_cell(
  cells: readonly wd_tour_cell[],
  instance: string
): GameObject | null {
  const parts = instance.split('_');
  if (parts.length !== 2) return null;
  const x = Number(parts[0]);
  const y = Number(parts[1]);
  if (!Number.isInteger(x) || !Number.isInteger(y)) return null;
  return cells.find(cell => cell.gridX === x && cell.gridY === y) ?? null;
}

/**
 * Registers every Weeding-owned target ID on the per-game registry.
 *
 * @param registry - Per-game tour target registry
 * @param targets - Live Weeding objects
 */
export function register_wd_tour_targets(
  registry: tour_target_registry,
  targets: wd_tour_target_source
): void {
  registry.register('wd.board', () => ({
    kind: 'boardRect',
    rect: targets.grid_rect
  }));

  registry.register('wd.entry_edge', () => ({
    kind: 'boardRect',
    rect: targets.entry_rect
  }));

  if (targets.round_text) {
    registry.register('wd.round_status', () => targets.round_text);
  }
  if (targets.actions_text) {
    registry.register('wd.actions_status', () => targets.actions_text);
  }
  if (targets.forfeit_button) {
    registry.register('wd.forfeit_button', () => targets.forfeit_button);
    registry.register('wd.finish_button', () => targets.forfeit_button);
  }
  if (targets.tour_button) {
    registry.register('wd.tour_button', () => targets.tour_button);
  }

  registry.register('wd.first_weed', () =>
    find_first_accessible_weed(targets.cells));

  registry.register_family('wd.tool', id =>
    targets.tool_buttons.get(id) ?? null);
  registry.register_family('wd.crop', id =>
    targets.crop_buttons.get(id) ?? null);
  registry.register_family('wd.cell', instance =>
    find_cell(targets.cells, instance));
}
