import type {
  BoardMapData,
  BoardMapEndPoint,
  BoardMapPath,
  BoardMapSpawnPoint,
  BoardPoint
} from '../../lib/tower_defense_map';
import type { TourRect } from '../../../SimpleGame/ui/src/lib/tour/tour-types';

/** Internal axis-aligned bounds in board units. */
type tour_bounds = {
  min_x: number;
  min_y: number;
  max_x: number;
  max_y: number;
};

/**
 * Clamps one numeric value into a closed range.
 *
 * @param value - Value to clamp
 * @param minimum - Lower bound
 * @param maximum - Upper bound
 * @returns The clamped value
 */
function clamp(value: number, minimum: number, maximum: number): number {
  return Math.min(Math.max(value, minimum), maximum);
}

/**
 * Finds the path used by a spawn point.
 *
 * The explicit target path wins. If it is unavailable, the first multi-waypoint
 * path is used, then the first path.
 *
 * @param map - Active map data
 * @param spawn - Primary spawn point
 * @returns Matching path, or null when the map has no paths
 */
function find_spawn_path(
  map: BoardMapData,
  spawn: BoardMapSpawnPoint
): BoardMapPath | null {
  const target = map.paths.find(path => path.id === spawn.targetPathId);
  if (target) return target;
  return map.paths.find(path => path.waypoints.length > 1) ?? map.paths[0] ?? null;
}

/**
 * Finds the path that ends at an end point.
 *
 * The explicit ending path wins. If it is unavailable, the last authored path
 * is used.
 *
 * @param map - Active map data
 * @param end - Primary end point
 * @returns Matching path, or null when the map has no paths
 */
function find_end_path(
  map: BoardMapData,
  end: BoardMapEndPoint
): BoardMapPath | null {
  const target = map.paths.find(path => path.endAtEndPointId === end.id);
  if (target) return target;
  return map.paths[map.paths.length - 1] ?? null;
}

/**
 * Computes a clamped board-space rectangle around one or more points.
 *
 * Each edge is expanded by `path_padding`, then clamped to the board. The
 * result is null when the board is invalid, the padding is invalid, a point is
 * non-finite, or the final rectangle has no positive area.
 *
 * @param points - Board-space points to enclose
 * @param board_width - Board width in board units
 * @param board_height - Board height in board units
 * @param path_padding - Path-corridor padding in board units
 * @returns Board-space rectangle, or null when unavailable
 */
function compute_point_bounds(
  points: ReadonlyArray<BoardPoint>,
  board_width: number,
  board_height: number,
  path_padding: number
): TourRect | null {
  if (points.length === 0) return null;
  if (!(board_width > 0) || !(board_height > 0)) return null;
  if (!Number.isFinite(path_padding) || path_padding < 0) return null;

  let min_x = Number.POSITIVE_INFINITY;
  let min_y = Number.POSITIVE_INFINITY;
  let max_x = Number.NEGATIVE_INFINITY;
  let max_y = Number.NEGATIVE_INFINITY;

  for (const point of points) {
    if (!Number.isFinite(point.x) || !Number.isFinite(point.y)) return null;
    min_x = Math.min(min_x, point.x);
    min_y = Math.min(min_y, point.y);
    max_x = Math.max(max_x, point.x);
    max_y = Math.max(max_y, point.y);
  }

  const left = clamp(min_x - path_padding, 0, board_width);
  const top = clamp(min_y - path_padding, 0, board_height);
  const right = clamp(max_x + path_padding, 0, board_width);
  const bottom = clamp(max_y + path_padding, 0, board_height);
  const width = right - left;
  const height = bottom - top;

  if (!(width > 0) || !(height > 0)) return null;
  return { x: left, y: top, width, height };
}

/**
 * Computes the guided-tour spawn-area rectangle for the active map.
 *
 * The area covers the primary spawn point and the first segment of its target
 * path, padded by the path-corridor radius. It follows the active map instead
 * of hardcoding map-specific coordinates.
 *
 * @param map - Active map data in board units
 * @param board_width - Board width in board units
 * @param board_height - Board height in board units
 * @param path_padding - Path-corridor padding in board units
 * @returns Board-space rectangle, or null when no spawn/path is available
 */
export function compute_spawn_area(
  map: BoardMapData,
  board_width: number,
  board_height: number,
  path_padding: number
): TourRect | null {
  const spawn = map.spawnPoints[0];
  if (!spawn) return null;

  const path = find_spawn_path(map, spawn);
  const points: BoardPoint[] = [spawn];
  const next_waypoint = path?.waypoints[1];
  if (next_waypoint) points.push(next_waypoint);

  return compute_point_bounds(points, board_width, board_height, path_padding);
}

/**
 * Computes the guided-tour destination-area rectangle for the active map.
 *
 * The area covers the primary end point and the final segment of the path that
 * reaches it, padded by the path-corridor radius.
 *
 * @param map - Active map data in board units
 * @param board_width - Board width in board units
 * @param board_height - Board height in board units
 * @param path_padding - Path-corridor padding in board units
 * @returns Board-space rectangle, or null when no end point/path is available
 */
export function compute_destination_area(
  map: BoardMapData,
  board_width: number,
  board_height: number,
  path_padding: number
): TourRect | null {
  const end = map.endPoints[0];
  if (!end) return null;

  const path = find_end_path(map, end);
  const points: BoardPoint[] = [end];
  if (path && path.waypoints.length >= 2) {
    points.unshift(path.waypoints[path.waypoints.length - 2]);
  }

  return compute_point_bounds(points, board_width, board_height, path_padding);
}
