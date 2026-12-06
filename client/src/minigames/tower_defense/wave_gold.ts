/**
 * Pure Tower Defense wave-gold model.
 *
 * The server is authoritative. During a wave the client mirrors the server's
 * formula so the HUD never needs a correction:
 *
 *   current = max(0, wave_start_gold
 *                    + min(earned_this_wave, round_gold_limit)
 *                    - placement_cost
 *                    + refund)
 *
 * Placement cost and refund are the exact diff between the server's
 * wave-start placement snapshot and the current local placements. This module
 * contains no persistence and no engine references.
 */

import type { PieceConfig } from '../../lib/tower_defense_types';

/** Minimal placement identity used by the gold diff. */
export interface placement_snapshot {
  id: string;
  config_id: string;
  level: number;
}

/** Cost/refund pair for the current placement set. */
export interface placement_delta {
  placement_cost: number;
  refund: number;
}

/** Wave-start inputs used by the projection. */
export interface wave_gold_state {
  round_start_gold: number;
  round_gold_limit: number;
  round_earned_gold: number;
}

/** Fallback limit when the server/config omits one. */
export const DEFAULT_ROUND_GOLD_LIMIT = 1000;

/** Sell refund fraction. The server uses the same value. */
export const SELL_REFUND_FRACTION = 0.8;

/**
 * Normalizes a configured/session wave limit.
 *
 * @param value - Raw value from the server response.
 * @returns A finite, non-negative integer; 1000 when unusable.
 */
export function clamp_round_gold_limit(value: unknown): number {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    return DEFAULT_ROUND_GOLD_LIMIT;
  }
  return Math.max(0, Math.floor(value));
}

/**
 * Creates the wave-start state.
 *
 * @param server_gold - Authoritative session gold at wave start.
 * @param limit - Authoritative session wave limit.
 * @returns Fresh state with zero earned gold.
 */
export function reset_wave_gold_state(
  server_gold: number,
  limit: number
): wave_gold_state {
  return {
    round_start_gold: Number.isFinite(server_gold)
      ? Math.max(0, Math.floor(server_gold))
      : 0,
    round_gold_limit: clamp_round_gold_limit(limit),
    round_earned_gold: 0
  };
}

/**
 * Adds one reward to the wave's earned total, clamped at the limit.
 *
 * @param state - Current wave state (not mutated).
 * @param reward - Reward for one killed enemy.
 * @returns New wave state.
 */
export function add_round_earned_gold(
  state: wave_gold_state,
  reward: number
): wave_gold_state {
  const safe_reward = Number.isFinite(reward) ? Math.max(0, reward) : 0;
  return {
    ...state,
    round_earned_gold: Math.min(
      state.round_gold_limit,
      Math.max(0, state.round_earned_gold + safe_reward)
    )
  };
}

/**
 * Returns the level-1 gold cost of a piece config.
 *
 * @param piece - Piece config (tower or unit).
 * @returns Non-negative integer cost.
 */
function piece_cost_gold(piece: PieceConfig | undefined): number {
  const value = piece?.cost?.[0]?.gold;
  if (typeof value !== 'number' || !Number.isFinite(value)) return 0;
  return Math.max(0, Math.floor(value));
}

/**
 * Returns the upgrade gold cost for going from `old_level` to the successor.
 *
 * @param piece - The old piece config.
 * @param old_level - The level stored on the old placement.
 * @returns Non-negative integer upgrade cost, or null when unavailable.
 */
function upgrade_cost_gold(
  piece: PieceConfig | undefined,
  old_level: number
): number | null {
  const costs = piece?.upgrade_cost;
  if (!Array.isArray(costs) || costs.length === 0) return null;
  if (!Number.isInteger(old_level) || old_level < 0 || old_level >= costs.length) {
    return null;
  }
  const value = costs[old_level]?.gold;
  if (typeof value !== 'number' || !Number.isFinite(value)) return null;
  return Math.max(0, Math.floor(value));
}

/**
 * Computes the exact placement cost and refund between two placement sets.
 *
 * Mirrors `server/TDGoldCalculator.cpp`:
 * - new id → full level-1 cost;
 * - existing id with a valid `becomes` transition → `upgrade_cost[old_level]`;
 * - existing id with any other config change → full new cost;
 * - removed id → 80% of the old level-1 cost;
 * - same id/config → no change (moves are free).
 *
 * @param start_placements - The server's wave-start snapshot.
 * @param current_placements - Current local placements.
 * @param piece_configs - Combined tower/unit config lookup.
 * @returns Cost/refund for the projection.
 */
export function compute_placement_delta(
  start_placements: placement_snapshot[],
  current_placements: placement_snapshot[],
  piece_configs: Map<string, PieceConfig>
): placement_delta {
  const start_by_id = new Map<string, placement_snapshot>();
  for (const placement of start_placements) {
    if (placement.id) start_by_id.set(placement.id, placement);
  }

  const current_by_id = new Map<string, placement_snapshot>();
  for (const placement of current_placements) {
    if (placement.id) current_by_id.set(placement.id, placement);
  }

  let placement_cost = 0;
  let refund = 0;

  for (const [id, current] of current_by_id) {
    const start = start_by_id.get(id);
    if (!start) {
      placement_cost += piece_cost_gold(piece_configs.get(current.config_id));
      continue;
    }

    if (start.config_id === current.config_id) continue;

    const old_piece = piece_configs.get(start.config_id);
    if (old_piece?.becomes === current.config_id) {
      const upgrade = upgrade_cost_gold(old_piece, start.level);
      if (upgrade !== null) {
        placement_cost += upgrade;
        continue;
      }
    }
    placement_cost += piece_cost_gold(piece_configs.get(current.config_id));
  }

  for (const [id, start] of start_by_id) {
    if (current_by_id.has(id)) continue;
    const old_cost = piece_cost_gold(piece_configs.get(start.config_id));
    refund += Math.floor(old_cost * SELL_REFUND_FRACTION);
  }

  return { placement_cost, refund };
}

/**
 * Projects the HUD balance from the wave state and placement delta.
 *
 * @param state - Wave-start gold, limit, and earned-this-wave.
 * @param delta - Placement cost/refund.
 * @returns Non-negative projected gold.
 */
export function compute_displayed_gold(
  state: wave_gold_state,
  delta: placement_delta
): number {
  const earned = Math.min(
    Math.max(0, state.round_earned_gold),
    Math.max(0, state.round_gold_limit)
  );
  return Math.max(
    0,
    Math.floor(
      state.round_start_gold + earned - delta.placement_cost + delta.refund
    )
  );
}
