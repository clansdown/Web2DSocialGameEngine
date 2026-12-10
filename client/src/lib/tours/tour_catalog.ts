import { getTourCatalogRequest } from '../api';
import type { tour_definition } from './tour_types';

const catalog_cache = new Map<string, Promise<tour_definition[]>>();

/**
 * Loads the guided-tour catalog for one game, caching the request for the
 * lifetime of this page.
 *
 * @param game - Game ID such as `tower_defense`
 * @returns Promise resolving to authored tour definitions
 */
export async function load_tour_catalog(game: string): Promise<tour_definition[]> {
  const cached = catalog_cache.get(game);
  if (cached) return await cached;

  const request = getTourCatalogRequest(game).then(response => response.tours);
  catalog_cache.set(game, request);
  try {
    return await request;
  } catch (error) {
    catalog_cache.delete(game);
    throw error;
  }
}

/**
 * Finds one tour definition by catalog ID.
 *
 * @param catalog - Authored catalog entries
 * @param tourId - Tour ID
 * @returns The matching definition, or null
 */
export function find_tour_definition(
  catalog: tour_definition[],
  tourId: string
): tour_definition | null {
  return catalog.find(definition => definition.id === tourId) ?? null;
}

/**
 * Returns whether a tour applies to the active level.
 *
 * Tours without `level_ids` apply to every level of their game. Tours with
 * `level_ids` apply only when the active level ID is present in the list.
 *
 * @param definition - Authored tour definition
 * @param level_id - Active level ID, or null/undefined when unavailable
 * @returns True when the tour is eligible for the level
 */
export function tour_matches_level(
  definition: tour_definition,
  level_id: number | null | undefined
): boolean {
  if (!definition.level_ids || definition.level_ids.length === 0) return true;
  if (level_id === null || level_id === undefined) return false;
  return definition.level_ids.includes(level_id);
}

/**
 * Filters and orders tours for one game and optional level. Higher priority
 * starts first.
 *
 * @param catalog - Authored catalog entries
 * @param game - Game ID
 * @param level_id - Optional active level ID
 * @returns Matching definitions sorted by descending priority
 */
export function tours_for_game(
  catalog: tour_definition[],
  game: string,
  level_id?: number | null
): tour_definition[] {
  return catalog
    .filter(definition =>
      definition.game === game && tour_matches_level(definition, level_id))
    .sort((a, b) => b.priority - a.priority);
}
