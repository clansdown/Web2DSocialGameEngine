import type { tour_definition, tour_progress } from './tour_types';

/**
 * Decides whether a tour should auto-start for the given progress snapshot.
 *
 * A same-version `started` row is not terminal: reloading or reopening the
 * game re-arms auto-start so an interrupted onboarding tour is not treated as
 * seen. Only `completed` and `skipped` suppress auto-start for the current
 * version.
 *
 * @param definition - Authored tour definition
 * @param progress - Character progress keyed by tour ID
 * @returns True when the tour is auto-startable and current
 */
export function should_auto_start_tour(
  definition: tour_definition,
  progress: Record<string, tour_progress>
): boolean {
  if (!definition.auto_start) return false;
  const row = progress[definition.id];
  if (!row) return true;
  if (row.tour_version > definition.version) return false;
  if (row.tour_version < definition.version) return true;
  return row.status === 'started';
}
