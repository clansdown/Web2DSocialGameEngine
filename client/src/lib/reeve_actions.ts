/**
 * Executes one Reeve recommendation against the existing game endpoints.
 *
 * The Reeve never invents a new mutation path: every action here is the same
 * endpoint the player would otherwise use manually. Build actions preserve the
 * server's `error_code` so the panel can render a translated explanation.
 */

import {
  ApiDomainError,
  buildRequest,
  convertBuildingRequest,
  setBuildingOutputRateRequest,
  setFiefdomImportRequest,
  setFiefdomReserveRequest,
  upgradeBuildingRequest
} from './api';
import type { ReeveAction } from './api';

export interface ReeveActionResult {
  ok: boolean;
  error_code?: string;
  error?: string;
}

/**
 * Maps a failed API call to the Reeve action result shape.
 *
 * @param error - Error thrown by an authenticated API helper
 * @returns Failed result preserving the server error_code when present
 */
function failure_from_api_error(error: unknown): ReeveActionResult {
  if (error instanceof ApiDomainError) {
    return { ok: false, error_code: error.error_code, error: error.message };
  }
  return {
    ok: false,
    error: error instanceof Error ? error.message : 'request failed'
  };
}

/**
 * Executes a Reeve action through the normal API.
 *
 * @param action - Structured action emitted by the Reeve
 * @param fiefdomId - Fiefdom the action belongs to
 * @param characterId - Owner character (build/upgrade/convert endpoints)
 * @returns Success flag plus the server error code (when failed)
 */
export async function execute_reeve_action(
  action: ReeveAction,
  fiefdomId: number,
  characterId: number
): Promise<ReeveActionResult> {
  try {
    switch (action.kind) {
      case 'build':
        await buildRequest({
          fiefdom_id: fiefdomId,
          building_type: action.building_type,
          x: action.x,
          y: action.y,
          character_id: characterId
        });
        return { ok: true };
      case 'upgrade':
        await upgradeBuildingRequest({
          fiefdom_id: fiefdomId,
          building_id: action.building_id,
          character_id: characterId
        });
        return { ok: true };
      case 'convert':
        await convertBuildingRequest({
          fiefdom_id: fiefdomId,
          building_id: action.building_id,
          character_id: characterId
        });
        return { ok: true };
      case 'build_road_link':
        for (const cell of action.cells) {
          await buildRequest({
            fiefdom_id: fiefdomId,
            building_type: 'road',
            x: cell.x,
            y: cell.y,
            character_id: characterId
          });
        }
        return { ok: true };
      case 'set_reserve':
        await setFiefdomReserveRequest(fiefdomId, action.resource, action.value);
        return { ok: true };
      case 'set_import':
        await setFiefdomImportRequest(fiefdomId, action.resource, action.enabled);
        return { ok: true };
      case 'set_output_rate':
        await setBuildingOutputRateRequest(action.building_id, action.output, action.rate);
        return { ok: true };
    }
  } catch (error) {
    return failure_from_api_error(error);
  }
  return { ok: false, error_code: 'unknown' };
}
