/**
 * Off-board safety geometry for Tower Defense mobs.
 *
 * Mobs normally follow path waypoints well inside the board. A corrupted path
 * or waypoint can walk a mob beyond the board, where it may never reach an end
 * point or leave the active enemy set. These pure helpers define the safety
 * margin and the off-board predicate so the game loop can remove such mobs
 * without awarding bounty or costing lives.
 */

/** Board bounds and safety margin for off-board mob removal. */
export interface mob_off_board_check {
  board_width: number;
  board_height: number;
  margin: number;
}

/** Minimum safety margin in board units for small or missing mob configs. */
const MOB_OFF_BOARD_MARGIN_MIN: number = 80;

/** Extra padding beyond the largest mob dimension in board units. */
const MOB_OFF_BOARD_MARGIN_PADDING: number = 32;

/**
 * Computes the off-board safety margin from configured mob dimensions.
 *
 * The margin exceeds the largest mob's full width/height so an edge spawn or
 * any mob partially overhanging the board is never treated as off-board.
 *
 * @param mob_dimensions - Mobs with optional width and height in board units
 * @returns Safety margin in board units, at least 80
 */
export function compute_mob_off_board_margin(
  mob_dimensions: Iterable<{ width?: number; height?: number }>
): number {
  let max_dimension: number = 0;
  for (const dimensions of mob_dimensions) {
    const width: number = dimensions.width ?? 0;
    const height: number = dimensions.height ?? 0;
    if (Number.isFinite(width) && width > max_dimension) max_dimension = width;
    if (Number.isFinite(height) && height > max_dimension) max_dimension = height;
  }
  return Math.max(MOB_OFF_BOARD_MARGIN_MIN, max_dimension + MOB_OFF_BOARD_MARGIN_PADDING);
}

/**
 * Reports whether a position is invalid or beyond the board safety margin.
 *
 * Non-finite coordinates (NaN/Infinity) are treated as off-board so a
 * corrupted waypoint cannot leave an unremovable mob.
 *
 * @param x - Mob X position in board units
 * @param y - Mob Y position in board units
 * @param check - Board dimensions and margin in board units
 * @returns True when the mob should be despawned by the safety sweep
 */
export function is_position_off_board(
  x: number,
  y: number,
  check: mob_off_board_check
): boolean {
  if (!Number.isFinite(x) || !Number.isFinite(y)) return true;
  return (
    x < -check.margin ||
    x > check.board_width + check.margin ||
    y < -check.margin ||
    y > check.board_height + check.margin
  );
}
