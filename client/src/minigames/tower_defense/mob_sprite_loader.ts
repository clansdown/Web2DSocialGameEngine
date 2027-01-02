/**
 * Browser loader for anchored Tower Defense mob sprites.
 *
 * SimpleGame draws game-object sprites centred on `obj.x/obj.y` and applies
 * rotation/reflection around that point. To put a configured anchor on the
 * path through every turn, this loader builds a transparent padded copy of the
 * raw sprite with the anchor at the padded image centre. The padded image is
 * then installed on the mob's EnemyClass; no SimpleGame changes are required.
 */

import type { piece_anchor } from './piece_anchor';
import {
  compute_mob_anchor_geometry,
  type mob_anchor_geometry
} from './mob_anchor';

export interface mob_sprite_result {
  image: HTMLImageElement | HTMLCanvasElement;
  geometry: mob_anchor_geometry | null;
}

/**
 * Loads an image URL and resolves once the browser has decoded it.
 *
 * @param image_url - Image URL to load.
 * @returns Promise resolving to the loaded image.
 */
function load_raw_image(image_url: string): Promise<HTMLImageElement> {
  return new Promise((resolve, reject) => {
    const image = new Image();
    image.onload = () => resolve(image);
    image.onerror = () => reject(new Error('mob sprite failed to load'));
    image.src = image_url;
  });
}

/**
 * Creates a tiny transparent fallback image so a missing sprite cannot leave
 * SimpleGame dividing by zero while scaling an image with zero dimensions.
 *
 * @returns A 1x1 transparent canvas usable as a drawable image source.
 */
function create_placeholder_image(): HTMLCanvasElement {
  const canvas = document.createElement('canvas');
  canvas.width = 1;
  canvas.height = 1;
  return canvas;
}

/**
 * Loads a mob sprite and builds a transparent-padded copy with the anchor at
 * the padded image centre. Falls back to the raw centred image if image loading
 * or padding fails, so the game loop is never left waiting on a mob class.
 *
 * The padded canvas is returned directly (rather than encoded to a new image)
 * so drawing cross-origin sprite art never fails on a tainted canvas; SimpleGame
 * only needs a drawable source with width/height for `ctx.drawImage`.
 *
 * @param image_url - Raw mob sprite URL.
 * @param display_width - Configured visible width in board units.
 * @param display_height - Configured visible height in board units.
 * @param anchor - Normalized anchor point inside the sprite.
 * @returns Padded image + geometry, or the raw image with null geometry.
 */
export async function load_anchored_mob_sprite(
  image_url: string,
  display_width: number,
  display_height: number,
  anchor: piece_anchor
): Promise<mob_sprite_result> {
  let raw_image: HTMLImageElement;
  try {
    if (!image_url) throw new Error('mob sprite URL missing');
    raw_image = await load_raw_image(image_url);
  } catch (error) {
    console.warn('[TD] mob sprite load failed; using transparent fallback', error);
    return { image: create_placeholder_image(), geometry: null };
  }

  try {
    const raw_width: number = raw_image.naturalWidth || raw_image.width;
    const raw_height: number = raw_image.naturalHeight || raw_image.height;
    const geometry: mob_anchor_geometry = compute_mob_anchor_geometry(
      raw_width,
      raw_height,
      display_width,
      display_height,
      anchor
    );
    const canvas = document.createElement('canvas');
    canvas.width = geometry.source_padded_width;
    canvas.height = geometry.source_padded_height;
    const context = canvas.getContext('2d');
    if (!context) throw new Error('mob sprite canvas unavailable');
    context.clearRect(0, 0, canvas.width, canvas.height);
    context.drawImage(
      raw_image,
      geometry.source_draw_x,
      geometry.source_draw_y,
      raw_width,
      raw_height
    );
    return { image: canvas, geometry };
  } catch (error) {
    console.warn('[TD] mob sprite padding failed; falling back to centred image', error);
    return { image: raw_image, geometry: null };
  }
}
