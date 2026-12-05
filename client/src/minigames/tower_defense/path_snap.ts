/**
 * Pure geometry helpers for Tower Defense near-path placement snapping.
 *
 * Snapping operates on the pointer's logical foot point. A candidate is the
 * closest point on a path segment pushed sideways by the required clearance.
 * The caller chooses the allowed side from the pointer position; this module
 * never generates candidates on the opposite side.
 */

export interface path_segment {
  ax: number;
  ay: number;
  bx: number;
  by: number;
}

export interface path_side_probe {
  side: -1 | 0 | 1;
  distance: number;
  segment_index: number | null;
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
 * Finds the nearest path segment and the pointer's side relative to it.
 *
 * @param px - Pointer x in board units.
 * @param py - Pointer y in board units.
 * @param segments - Path segments in board units.
 * @param side_dead_zone - Centerline distance treated as side-neutral.
 * @returns Nearest side, centerline distance, and segment index.
 */
export function probe_path_side(
  px: number,
  py: number,
  segments: path_segment[],
  side_dead_zone: number
): path_side_probe {
  let best: path_side_probe | null = null;
  for (let index = 0; index < segments.length; index += 1) {
    const segment = segments[index];
    if (!segment_normal(segment)) continue;
    const closest = closest_point_on_segment(px, py, segment);
    const distance = Math.hypot(closest.x - px, closest.y - py);
    if (best && distance >= best.distance) continue;
    best = {
      side: distance <= side_dead_zone
        ? 0
        : classify_path_side(segment, px, py),
      distance,
      segment_index: index
    };
  }
  return best ?? { side: 0, distance: Infinity, segment_index: null };
}

/**
 * Builds minimal-clearance candidates on the allowed side of nearby segments.
 *
 * @param raw_x - Pointer/raw foot x in board units.
 * @param raw_y - Pointer/raw foot y in board units.
 * @param segments - Path segments in board units.
 * @param clearance - Required distance from the path centerline.
 * @param max_distance - Maximum centerline distance that may engage snapping.
 * @param allowed_side - Side selected from the pointer position.
 * @returns Candidate points on the allowed side.
 */
export function build_path_snap_candidates(
  raw_x: number,
  raw_y: number,
  segments: path_segment[],
  clearance: number,
  max_distance: number,
  allowed_side: -1 | 1
): path_snap_candidate[] {
  const candidates: path_snap_candidate[] = [];
  for (let index = 0; index < segments.length; index += 1) {
    const segment = segments[index];
    const normal = segment_normal(segment);
    if (!normal) continue;
    const closest = closest_point_on_segment(raw_x, raw_y, segment);
    const centerline_distance = Math.hypot(closest.x - raw_x, closest.y - raw_y);
    if (centerline_distance > max_distance) continue;

    const segment_side = classify_path_side(segment, raw_x, raw_y);
    if (segment_side !== 0 && segment_side !== allowed_side) continue;

    const x = closest.x + normal.x * clearance * allowed_side;
    const y = closest.y + normal.y * clearance * allowed_side;
    candidates.push({
      x,
      y,
      distance_to_raw: Math.hypot(x - raw_x, y - raw_y),
      segment_index: index,
      side: allowed_side
    });
  }
  return candidates;
}

/**
 * Selects the closest valid snap candidate on the allowed side.
 *
 * @param raw_x - Pointer/raw foot x in board units.
 * @param raw_y - Pointer/raw foot y in board units.
 * @param segments - Path segments in board units.
 * @param clearance - Required distance from the path centerline.
 * @param max_distance - Maximum centerline distance that may engage snapping.
 * @param allowed_side - Side selected from the pointer position.
 * @param is_valid - Caller-provided legality check for candidate points.
 * @returns The chosen foot position and snap metadata.
 */
export function resolve_path_snap(
  raw_x: number,
  raw_y: number,
  segments: path_segment[],
  clearance: number,
  max_distance: number,
  allowed_side: -1 | 1,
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
    max_distance,
    allowed_side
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
    if (
      Math.abs(distance_delta) <= 0.001 &&
      candidate.segment_index < best.segment_index
    ) {
      best = candidate;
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
