import { getTourProgressRequest, updateTourProgressRequest } from '../api';
import type { tour_definition, tour_progress, tour_status } from './tour_types';

const progress_cache = new Map<number, Record<string, tour_progress>>();
const progress_requests = new Map<number, Promise<Record<string, tour_progress>>>();

/**
 * Loads one character's tour progress and caches it for the page lifetime.
 *
 * @param characterId - Character whose progress is loaded
 * @returns Promise resolving to a map keyed by tour ID
 */
export async function load_tour_progress(
  characterId: number
): Promise<Record<string, tour_progress>> {
  const cached = progress_cache.get(characterId);
  if (cached) return cached;

  const existing = progress_requests.get(characterId);
  if (existing) return await existing;

  const request = getTourProgressRequest(characterId)
    .then(response => {
      const map: Record<string, tour_progress> = {};
      for (const row of response.tours) map[row.tour_id] = row;
      progress_cache.set(characterId, map);
      return map;
    })
    .finally(() => {
      progress_requests.delete(characterId);
    });

  progress_requests.set(characterId, request);
  try {
    return await request;
  } catch (error) {
    progress_cache.delete(characterId);
    throw error;
  }
}

/**
 * Returns the cached progress row for one tour, if loaded.
 *
 * @param characterId - Character whose progress is read
 * @param tourId - Tour ID
 * @returns The cached row, or null
 */
export function get_tour_progress(
  characterId: number,
  tourId: string
): tour_progress | null {
  return progress_cache.get(characterId)?.[tourId] ?? null;
}

/**
 * Records a tour lifecycle transition. Progress is best-effort: a failure is
 * logged and does not block gameplay or the active tour.
 *
 * @param characterId - Character whose progress is updated
 * @param definition - Tour definition
 * @param status - started, completed, or skipped
 * @param lastStepIndex - Last authored step index
 * @returns Promise resolving to true on success
 */
export async function record_tour_status(
  characterId: number,
  definition: tour_definition,
  status: tour_status,
  lastStepIndex: number
): Promise<boolean> {
  for (let attempt = 0; attempt < 2; attempt++) {
    try {
      const response = await updateTourProgressRequest(
        characterId,
        definition.id,
        definition.version,
        status,
        lastStepIndex
      );
      const cached = progress_cache.get(characterId);
      if (cached) cached[definition.id] = response.tour;
      return true;
    } catch (error) {
      if (attempt === 0) continue;
      console.warn('[tour] failed to record progress', definition.id, status, error);
      return false;
    }
  }
  return false;
}

/**
 * Clears cached progress. Intended for character changes and tests.
 *
 * @param characterId - Optional character to clear; omit to clear all
 */
export function clear_tour_progress_cache(characterId?: number): void {
  if (characterId === undefined) {
    progress_cache.clear();
    progress_requests.clear();
    return;
  }
  progress_cache.delete(characterId);
  progress_requests.delete(characterId);
}
