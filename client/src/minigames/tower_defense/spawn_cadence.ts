/**
 * Pure Tower Defense per-spawn interval-range helpers.
 *
 * Schedule entries may carry an inclusive interval range; the client draws a
 * fresh gap for every spawn in a run. Entries without a valid range fall back
 * to the legacy fixed interval.
 */

export interface spawn_interval_entry {
  interval_ms?: number;
  interval_ms_min?: number;
  interval_ms_max?: number;
}

export interface spawn_interval_range {
  min_ms: number;
  max_ms: number;
}

const fallback_spawn_interval_ms = 1000;

function is_valid_interval_ms(value: unknown): value is number {
  return typeof value === 'number' && Number.isFinite(value) && value >= 0;
}

/**
 * Resolves a schedule entry's per-gap interval range.
 *
 * @param entry - Schedule entry fields containing optional range bounds and a
 * fixed `interval_ms` fallback.
 * @returns Inclusive normalized interval range in milliseconds.
 */
export function resolve_spawn_interval_range(
  entry: spawn_interval_entry
): spawn_interval_range {
  const has_range =
    is_valid_interval_ms(entry.interval_ms_min) &&
    is_valid_interval_ms(entry.interval_ms_max);
  if (has_range) {
    const min_ms = entry.interval_ms_min as number;
    const max_ms = entry.interval_ms_max as number;
    return min_ms <= max_ms
      ? { min_ms, max_ms }
      : { min_ms: max_ms, max_ms: min_ms };
  }
  const fixed_ms = entry.interval_ms;
  if (is_valid_interval_ms(fixed_ms)) {
    return { min_ms: fixed_ms, max_ms: fixed_ms };
  }
  return {
    min_ms: fallback_spawn_interval_ms,
    max_ms: fallback_spawn_interval_ms,
  };
}

/**
 * Samples one inclusive integer spawn gap from the interval range.
 *
 * @param range - Inclusive interval range in milliseconds.
 * @param random - Random source returning [0, 1); defaults to Math.random.
 * @returns Sampled gap in milliseconds.
 */
export function sample_spawn_interval_ms(
  range: spawn_interval_range,
  random: () => number = Math.random
): number {
  const min_ms = Math.min(range.min_ms, range.max_ms);
  const max_ms = Math.max(range.min_ms, range.max_ms);
  if (!Number.isFinite(min_ms) || !Number.isFinite(max_ms)) {
    return fallback_spawn_interval_ms;
  }
  const rolled = random();
  if (!(rolled > 0)) return min_ms;
  if (rolled >= 1) return max_ms;
  return min_ms + Math.floor(rolled * (max_ms - min_ms + 1));
}
