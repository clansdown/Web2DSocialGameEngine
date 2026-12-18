import type { BuildingTypeConfig } from '../lib/api';

/**
 * Slice of a building config needed to resolve its sprite.
 *
 * Kept structural so pure tests can pass minimal fixtures without depending on
 * the full API interface.
 */
export type building_image_config = Pick<
  BuildingTypeConfig,
  'image' | 'construction_image' | 'level_images' | 'level_construction_images' | 'max_level'
>;

export interface resolved_building_sprite {
  url: string;
  cache_key: string;
}

/**
 * Normalizes a building config's maximum level for level-index clamping.
 *
 * @param config - Building config with optional max_level/level arrays
 * @returns Positive integer max level (defaults to 1)
 */
function effective_max_level(config: building_image_config): number {
  const raw = config.max_level;
  if (typeof raw === 'number' && Number.isFinite(raw) && raw >= 1) {
    return Math.floor(raw);
  }
  const array_length = config.level_images?.length ?? 0;
  return Math.max(1, array_length);
}

/**
 * Clamps a 1-based level into the building's valid range.
 *
 * @param level - Requested 1-based level
 * @param max_level - Building max level (>= 1)
 * @returns Clamped level in [1, max_level]
 */
function clamp_level(level: number, max_level: number): number {
  if (!Number.isFinite(level)) return 1;
  return Math.min(max_level, Math.max(1, Math.floor(level)));
}

/**
 * Resolves the completed-building image for a level.
 *
 * Prefers the server-resolved `level_images` entry; falls back to the baseline
 * `image` when the array is absent, shorter, or holds an empty entry.
 *
 * @param config - Building config
 * @param level - Completed building level (1-based)
 * @returns Image URL (possibly empty if the config has no image)
 */
export function resolve_completed_building_image(
  config: building_image_config,
  level: number
): string {
  const max_level = effective_max_level(config);
  const index = clamp_level(level, max_level) - 1;
  const candidate = config.level_images?.[index];
  if (typeof candidate === 'string' && candidate.length > 0) return candidate;
  return config.image ?? '';
}

/**
 * Resolves the under-construction image for a target level.
 *
 * Prefers the server-resolved `level_construction_images` entry; falls back
 * to the baseline `construction_image` and then `image`.
 *
 * @param config - Building config
 * @param target_level - Level being constructed (1-based; upgrade 1→2 targets 2)
 * @returns Image URL (possibly empty)
 */
export function resolve_construction_building_image(
  config: building_image_config,
  target_level: number
): string {
  const max_level = effective_max_level(config);
  const index = clamp_level(target_level, max_level) - 1;
  const candidate = config.level_construction_images?.[index];
  if (typeof candidate === 'string' && candidate.length > 0) return candidate;
  if (config.construction_image && config.construction_image.length > 0) {
    return config.construction_image;
  }
  return config.image ?? '';
}

/**
 * Builds a sprite-cache key that changes whenever the resolved URL or state
 * changes, so an ItemClass is never reused for a stale sprite.
 *
 * @param type_id - Building type ID (e.g. "home_base")
 * @param url - Resolved image URL
 * @param under_construction - Whether the construction sprite is in use
 * @returns Stable cache key string
 */
export function building_sprite_cache_key(
  type_id: string,
  url: string,
  under_construction: boolean
): string {
  return `${type_id}|${under_construction ? 'construction' : 'completed'}|${url}`;
}

/**
 * Resolves both the image URL and cache key for a building instance.
 *
 * Building rows keep the last completed level while constructing: a brand-new
 * building has level 0 (target level 1), and upgrading level L targets L+1.
 *
 * @param config - Building config
 * @param type_id - Building type ID used in the cache key
 * @param completed_level - The row's stored level (0 while first build runs)
 * @param under_construction - Whether construction_start_ts > 0
 * @returns Resolved URL and cache key
 */
export function resolve_building_sprite(
  config: building_image_config,
  type_id: string,
  completed_level: number,
  under_construction: boolean
): resolved_building_sprite {
  const max_level = effective_max_level(config);
  let url: string;
  if (under_construction) {
    const target_level = clamp_level(completed_level + 1, max_level);
    url = resolve_construction_building_image(config, target_level);
  } else {
    const level = clamp_level(completed_level, max_level);
    url = resolve_completed_building_image(config, level);
  }
  return {
    url,
    cache_key: building_sprite_cache_key(type_id, url, under_construction)
  };
}
