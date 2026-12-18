/**
 * Shared cell-sprite sizing for the Assarter board.
 *
 * Both plant sprites and the procedurally drawn rock sprite are stretched by
 * the renderer into an explicit box rather than being aspect-fit. The authored
 * `overlap` is what makes a sprite overhang its cell slightly, which is why a
 * one-cell plant reads as filling a square instead of being inset from it.
 *
 * Keeping the rule in one function means the rock cannot drift away from the
 * plants when either is retuned.
 */

/** Authored render frame for a cell-sized sprite. */
export interface sprite_box_config {
  render_width: number;
  render_height: number;
  overlap_x: number;
  overlap_y: number;
}

/** Drawn box in board units, centered on the cell. */
export interface sprite_box {
  w: number;
  h: number;
}

/**
 * The authored frame used by the standard plants and by the rock sprite.
 *
 * Used when a session omits `rock_sprite` so a rock still matches the plants
 * instead of collapsing to a bare cell.
 */
export const DEFAULT_SPRITE_BOX: sprite_box_config = {
  render_width: 192,
  render_height: 192,
  overlap_x: 30,
  overlap_y: 30
};

/**
 * Computes the drawn box for a cell-sized sprite.
 *
 * @param cell_size - Current square cell size in board units
 * @param render_width - Art width in the authored render frame
 * @param render_height - Art height in the authored render frame
 * @param overlap_x - Authored horizontal overhang per side
 * @param overlap_y - Authored vertical overhang per side
 * @returns Box the sprite is stretched into; the cell itself when either the
 *          cell or the authored frame is unusable
 */
export function sprite_box_for_cell(
  cell_size: number,
  render_width: number,
  render_height: number,
  overlap_x: number,
  overlap_y: number
): sprite_box {
  if (!(cell_size > 0)) return { w: 0, h: 0 };
  if (!(render_width > 0) || !(render_height > 0)) {
    return { w: cell_size, h: cell_size };
  }

  const offset_x: number = overlap_x * (cell_size / render_width);
  const offset_y: number = overlap_y * (cell_size / render_height);
  return { w: cell_size + 2 * offset_x, h: cell_size + 2 * offset_y };
}

/**
 * Computes a sprite box from an authored config block.
 *
 * @param cell_size - Current square cell size in board units
 * @param config - Authored render frame and per-side overlap
 * @returns Box the sprite is stretched into
 */
export function sprite_box_for_config(
  cell_size: number,
  config: sprite_box_config
): sprite_box {
  return sprite_box_for_cell(
    cell_size,
    config.render_width,
    config.render_height,
    config.overlap_x,
    config.overlap_y
  );
}
