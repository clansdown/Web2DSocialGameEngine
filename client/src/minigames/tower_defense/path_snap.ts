/**
 * Pure geometry helpers for Tower Defense near-path placement snapping.
 *
 * Snapping operates on the unit's logical foot point. A candidate is the
 * closest point on a path segment pushed sideways by the required clearance.
 * Callers decide whether a candidate is legal (board bounds, exclusion zones,
 * other pieces) and own the engage/release hysteresis state.
 */

export interface path_segment {
  ax: number;
  ay: number;
  bx: number;
  by: number;
}

export interface path_snap_candidate {
  x: number;
  y: number;
  distance_to_raw: number;
  segment_index: number;
  side: -1 | 1;
}

export interface path_snap_result {
  x: number;
  y: number;
  snapped: boolean;
  side: -1 | 0 | 1;
  segment_index: number | null;
}

/**
 * Returns the point on a segment closest to (px, py), clamped to the segment.
 *
 * @param px - Query x in board units.
 * @param py - Query y in board units.
 * @param segment - Segment to project onto.
 * @returns Closest point on the segment.
 */
export function closest_point_on_segment(
  px: number,
  py: number,
  segment: path_segment
): { x: number; y: number } {
  const dx = segment.bx - segment.ax;
  const dy = segment.by - segment.ay;
  const length_sq = dx * dx + dy * dy;
  if (length_sq === 0) {
    return { x: segment.ax, y: segment.ay };
  }
  let t = ((px - segment.ax) * dx + (py - segment.ay) * dy) / length_sq;
  t = Math.max(0, Math.min(1, t));
  return {
    x: segment.ax + t * dx,
    y: segment.ay + t * dy
  };
}

/**
 * Returns the unit perpendicular normal for a segment.
 *
 * @param segment - Segment to compute the normal for.
 * @returns Unit normal, or null for a zero-length segment.
 */
export function segment_normal(
  segment: path_segment
): { x: number; y: number } | null {
  const dx = segment.bx - segment.ax;
  const dy = segment.by - segment.ay;
  const length = Math.hypot(dx, dy);
  if (length === 0) return null;
  return { x: -dy / length, y: dx / length };
}

/**
 * Classifies which side of a segment a point lies on.
 *
 * @param segment - Segment to test against.
 * @param px - Query x in board units.
 * @param py - Query y in board units.
 * @returns 1 for the positive-normal side, -1 for the negative side, 0 on the line.
 */
export function classify_path_side(
  segment: path_segment,
  px: number,
  py: number
): -1 | 0 | 1 {
  const dx = segment.bx - segment.ax;
  const dy = segment.by - segment.ay;
  if (dx === 0 && dy === 0) return 0;
  const cross = dx * (py - segment.ay) - dy * (px - segment.ax);
  if (cross > 0) return 1;
  if (cross < 0) return -1;
  return 0;
}

/**
 * Builds minimal-clearance candidates on both sides of nearby path segments.
 *
 * @param raw_x - Raw foot x in board units.
 * @param raw_y - Raw foot y in board units.
 * @param segments - Path segments in board units.
 * @param clearance - Required distance from the path centerline.
 * @param max_distance - Maximum centerline distance that may engage snapping.
 * @returns Candidate points ordered by the side of the raw point.
 */
export function build_path_snap_candidates(
  raw_x: number,
  raw_y: number,
  segments: path_segment[],
  clearance: number,
  max_distance: number
): path_snap_candidate[] {
  const candidates: path_snap_candidate[] = [];
  for (let index = 0; index < segments.length; index += 1) {
    const segment = segments[index];
    const normal = segment_normal(segment);
    if (!normal) continue;
    const closest = closest_point_on_segment(raw_x, raw_y, segment);
    const centerline_distance = Math.hypot(closest.x - raw_x, closest.y - raw_y);
    if (centerline_distance > max_distance) continue;

    const raw_side = classify_path_side(segment, raw_x, raw_y);
    const side_order: (-1 | 1)[] = raw_side === 0
      ? [1, -1]
      : raw_side === 1
        ? [1, -1]
        : [-1, 1];

    for (const side of side_order) {
      const x = closest.x + normal.x * clearance * side;
      const y = closest.y + normal.y * clearance * side;
      candidates.push({
        x,
        y,
        distance_to_raw: Math.hypot(x - raw_x, y - raw_y),
        segment_index: index,
        side
      });
    }
  }
  return candidates;
}

/**
 * Selects the closest valid snap candidate, or returns the raw point.
 *
 * @param raw_x - Raw foot x in board units.
 * @param raw_y - Raw foot y in board units.
 * @param segments - Path segments in board units.
 * @param clearance - Required distance from the path centerline.
 * @param max_distance - Maximum centerline distance that may engage snapping.
 * @param preferred_side - Last chosen side, used as a tie-break.
 * @param is_valid - Caller-provided legality check for candidate points.
 * @returns The chosen foot position and snap metadata.
 */
export function resolve_path_snap(
  raw_x: number,
  raw_y: number,
  segments: path_segment[],
  clearance: number,
  max_distance: number,
  preferred_side: -1 | 0 | 1,
  is_valid: (x: number, y: number) => boolean
): path_snap_result {
  if (!(max_distance > 0) || segments.length === 0) {
    return { x: raw_x, y: raw_y, snapped: false, side: 0, segment_index: null };
  }

  const candidates = build_path_snap_candidates(
    raw_x,
    raw_y,
    segments,
    clearance,
    max_distance
  );

  let best: path_snap_candidate | null = null;
  for (const candidate of candidates) {
    if (!is_valid(candidate.x, candidate.y)) continue;
    if (!best) {
      best = candidate;
      continue;
    }

    const distance_delta = candidate.distance_to_raw - best.distance_to_raw;
    if (distance_delta < -0.001) {
      best = candidate;
      continue;
    }
    if (Math.abs(distance_delta) <= 0.001) {
      const candidate_preferred = candidate.side === preferred_side;
      const best_preferred = best.side === preferred_side;
      if (candidate_preferred && !best_preferred) {
        best = candidate;
        continue;
      }
      if (!candidate_preferred && best_preferred) continue;
      if (candidate.segment_index < best.segment_index) {
        best = candidate;
      }
    }
  }

  if (!best) {
    return { x: raw_x, y: raw_y, snapped: false, side: 0, segment_index: null };
  }

  return {
    x: best.x,
    y: best.y,
    snapped: true,
    side: best.side,
    segment_index: best.segment_index
  };
}
