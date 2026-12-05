/**
 * Pure geometry helpers for Tower Defense sprite anchors.
 *
 * A piece's anchor is a normalized point inside its displayed sprite:
 * `(0, 0)` is the top-left, `(1, 1)` is the bottom-right. The anchor is the
 * piece's logical placement/snap point. SimpleGame draws sprites centred on
 * `obj.x/obj.y`, so the caller converts between the logical anchor point and
 * the visual centre using the origin offsets below.
 *
 * Defaulting to `{ x: 0.5, y: 1.0 }` reproduces the historical bottom-centre
 * logical point.
 */

export interface piece_anchor {
  x: number;
  y: number;
}

export interface piece_ghost_rect {
  left: number;
  top: number;
  width: number;
  height: number;
}

export const DEFAULT_PIECE_ANCHOR: piece_anchor = { x: 0.5, y: 1.0 };

/**
 * Returns the configured anchor, or the bottom-centre default.
 *
 * @param piece - Object that may carry an optional normalized anchor.
 * @returns Normalized anchor coordinates.
 */
export function resolve_piece_anchor(piece: { anchor?: piece_anchor }): piece_anchor {
  const anchor = piece.anchor;
  if (!anchor || !Number.isFinite(anchor.x) || !Number.isFinite(anchor.y)) {
    return DEFAULT_PIECE_ANCHOR;
  }
  return anchor;
}

/**
 * Returns the horizontal offset from the visual centre to the logical anchor.
 *
 * @param width - Displayed sprite width in board units.
 * @param anchor - Normalized anchor coordinates.
 * @returns Offset to add to the visual centre x to get the logical x.
 */
export function piece_origin_x(width: number, anchor: piece_anchor): number {
  return width * (anchor.x - 0.5);
}

/**
 * Returns the vertical offset from the visual centre to the logical anchor.
 *
 * @param height - Displayed sprite height in board units.
 * @param anchor - Normalized anchor coordinates.
 * @returns Offset to add to the visual centre y to get the logical y.
 */
export function piece_origin_y(height: number, anchor: piece_anchor): number {
  return height * (anchor.y - 0.5);
}

/**
 * Converts a logical anchor point to the visual centre SimpleGame needs.
 *
 * @param logical_x - Logical anchor x in board units.
 * @param logical_y - Logical anchor y in board units.
 * @param width - Displayed sprite width in board units.
 * @param height - Displayed sprite height in board units.
 * @param anchor - Normalized anchor coordinates.
 * @returns Visual centre position.
 */
export function piece_center_from_logical(
  logical_x: number,
  logical_y: number,
  width: number,
  height: number,
  anchor: piece_anchor
): { x: number; y: number } {
  return {
    x: logical_x - piece_origin_x(width, anchor),
    y: logical_y - piece_origin_y(height, anchor)
  };
}

/**
 * Converts a visual centre position back to the logical anchor point.
 *
 * @param center_x - Visual centre x in board units.
 * @param center_y - Visual centre y in board units.
 * @param width - Displayed sprite width in board units.
 * @param height - Displayed sprite height in board units.
 * @param anchor - Normalized anchor coordinates.
 * @returns Logical anchor position.
 */
export function piece_logical_from_center(
  center_x: number,
  center_y: number,
  width: number,
  height: number,
  anchor: piece_anchor
): { x: number; y: number } {
  return {
    x: center_x + piece_origin_x(width, anchor),
    y: center_y + piece_origin_y(height, anchor)
  };
}

/**
 * Returns the top-left draw rectangle that places the anchor at the logical point.
 *
 * @param logical_x - Logical anchor x in board units.
 * @param logical_y - Logical anchor y in board units.
 * @param width - Displayed sprite width in board units.
 * @param height - Displayed sprite height in board units.
 * @param anchor - Normalized anchor coordinates.
 * @returns Ghost draw rectangle.
 */
export function piece_ghost_rect(
  logical_x: number,
  logical_y: number,
  width: number,
  height: number,
  anchor: piece_anchor
): piece_ghost_rect {
  return {
    left: logical_x - anchor.x * width,
    top: logical_y - anchor.y * height,
    width,
    height
  };
}
