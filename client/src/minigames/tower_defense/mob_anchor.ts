/**
 * Pure geometry helpers for Tower Defense mob sprite anchors.
 *
 * A mob's anchor is a normalized point inside its displayed sprite:
 * `(0, 0)` is the top-left and `(1, 1)` is the bottom-right. The anchor is the
 * mob's logical path point. SimpleGame draws sprites centred on `obj.x/obj.y`
 * and rotates/reflected them around that centre, so mob sprites are transparently
 * padded to place the anchor at the image centre before installation.
 *
 * The mob default is `{ x: 0.5, y: 0.9 }` (bottom-centre, 10% up from the
 * bottom). This is intentionally separate from the piece default `{0.5, 1.0}`.
 */

import type { piece_anchor } from './piece_anchor';

export interface mob_anchor_geometry {
  /** Padded source image width in pixels. */
  source_padded_width: number;
  /** Padded source image height in pixels. */
  source_padded_height: number;
  /** X offset where the raw image is drawn inside the padded source canvas. */
  source_draw_x: number;
  /** Y offset where the raw image is drawn inside the padded source canvas. */
  source_draw_y: number;
  /** Padded width in board units used for SimpleGame draw scaling. */
  padded_display_width: number;
  /** Padded height in board units used for SimpleGame draw scaling. */
  padded_display_height: number;
  /** Authored visual width in board units (gameplay/logic uses this). */
  visual_width: number;
  /** Authored visual height in board units (gameplay/logic uses this). */
  visual_height: number;
  /** Normalized anchor that maps to the padded image centre. */
  anchor: piece_anchor;
}

export const DEFAULT_MOB_ANCHOR: piece_anchor = { x: 0.5, y: 0.9 };

/**
 * Returns the configured mob anchor, or the 10%-up bottom-centre default.
 *
 * @param mob - Mob config that may carry an optional normalized anchor.
 * @returns Normalized anchor coordinates.
 */
export function resolve_mob_anchor(mob: { anchor?: piece_anchor }): piece_anchor {
  const anchor = mob.anchor;
  if (
    !anchor ||
    !Number.isFinite(anchor.x) ||
    !Number.isFinite(anchor.y)
  ) {
    return DEFAULT_MOB_ANCHOR;
  }
  return anchor;
}

/**
 * Computes the transparent padded-image geometry so a mob's anchor sits at the
 * padded image centre while the visible art keeps its configured display size.
 *
 * @param raw_width - Raw source image width in pixels.
 * @param raw_height - Raw source image height in pixels.
 * @param display_width - Configured visible sprite width in board units.
 * @param display_height - Configured visible sprite height in board units.
 * @param anchor - Normalized anchor point inside the sprite.
 * @returns Padded source/display geometry and draw offsets.
 */
export function compute_mob_anchor_geometry(
  raw_width: number,
  raw_height: number,
  display_width: number,
  display_height: number,
  anchor: piece_anchor
): mob_anchor_geometry {
  const safe_raw_width: number = Number.isFinite(raw_width) && raw_width > 0 ? raw_width : 1;
  const safe_raw_height: number = Number.isFinite(raw_height) && raw_height > 0 ? raw_height : 1;
  const safe_display_width: number = Number.isFinite(display_width) && display_width > 0 ? display_width : 48;
  const safe_display_height: number = Number.isFinite(display_height) && display_height > 0 ? display_height : 48;
  const safe_anchor: piece_anchor = {
    x: Number.isFinite(anchor.x) ? anchor.x : DEFAULT_MOB_ANCHOR.x,
    y: Number.isFinite(anchor.y) ? anchor.y : DEFAULT_MOB_ANCHOR.y
  };

  const source_padded_width: number = Math.max(
    1,
    Math.ceil(2 * Math.max(safe_anchor.x, 1 - safe_anchor.x) * safe_raw_width)
  );
  const source_padded_height: number = Math.max(
    1,
    Math.ceil(2 * Math.max(safe_anchor.y, 1 - safe_anchor.y) * safe_raw_height)
  );
  const source_draw_x: number = source_padded_width / 2 - safe_anchor.x * safe_raw_width;
  const source_draw_y: number = source_padded_height / 2 - safe_anchor.y * safe_raw_height;
  const padded_display_width: number = safe_display_width * (source_padded_width / safe_raw_width);
  const padded_display_height: number = safe_display_height * (source_padded_height / safe_raw_height);

  return {
    source_padded_width,
    source_padded_height,
    source_draw_x,
    source_draw_y,
    padded_display_width,
    padded_display_height,
    visual_width: safe_display_width,
    visual_height: safe_display_height,
    anchor: safe_anchor
  };
}
