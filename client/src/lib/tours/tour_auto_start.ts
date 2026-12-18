import type { tour_definition, tour_progress } from './tour_types';

/**
 * Decides whether an explicitly started tour should be shown again.
 *
 * Unlike `should_auto_start_tour`, this ignores `auto_start` because the caller
 * starts the tour itself. Only terminal progress for the current version
 * suppresses it; a `started` row re-arms so an interrupted display is not lost.
 *
 * A tour with `rearm_on_version: false` is a true one-shot: any terminal row
 * suppresses it no matter which version finished it, and only `started`
 * re-arms. Version bumps then communicate changed content through other means.
 *
 * @param definition - Authored tour definition
 * @param progress - Character progress keyed by tour ID
 * @returns True when the tour should be shown
 */
export function should_show_tour_once(
  definition: tour_definition,
  progress: Record<string, tour_progress>
): boolean {
  const row = progress[definition.id];
  if (!row) return true;
  if (definition.rearm_on_version === false) return row.status === 'started';
  if (row.tour_version > definition.version) return false;
  if (row.tour_version < definition.version) return true;
  return row.status === 'started';
}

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
  return should_show_tour_once(definition, progress);
}
