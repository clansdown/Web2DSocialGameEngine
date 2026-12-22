/**
 * Shared Hub notification setup state and actions.
 *
 * Owns the derived Hub prompt/off-icon view, the one-time automatic prompt
 * claim, and the Enable/Not now actions used by the prompt dialog and Hub.
 * All async results are guarded against account/character switches so a stale
 * response cannot leak a prompt or icon to another account.
 */
import { get, writable } from 'svelte/store';
import { currentCharacter, user } from '../lib/stores';
import { getPushConfigRequest, getPushPreferencesRequest } from './chat_api';
import type { push_config } from './chat_protocol';
import {
  enable_push,
  get_push_status,
  is_push_supported,
  type push_device_status
} from './push';
import {
  derive_push_hub_view,
  type push_hub_hidden_reason,
  type push_hub_phase,
  type push_hub_view
} from './push_hub_status';
import {
  claim_push_auto_prompt,
  get_or_create_push_device_id,
  get_push_prompt_record,
  mark_push_prompt_dismissed
} from './push_state';

/**
 * Builds a Hub view for the loading/error states.
 *
 * @param phase Phase to report.
 * @param hidden_reason Optional hidden/error reason.
 * @returns Hub view with no prompt/icon.
 */
function empty_hub_view(
  phase: push_hub_phase,
  hidden_reason: push_hub_hidden_reason | null
): push_hub_view {
  return {
    phase,
    hidden_reason,
    show_off_icon: false,
    can_auto_prompt: false,
    device_id: null,
    config: null
  };
}

export const push_hub_store = writable<push_hub_view>(
  empty_hub_view('loading', null)
);

export const push_prompt_open = writable<boolean>(false);

let refresh_generation = 0;

/**
 * Refreshes the Hub notification state for the current account/character.
 * Never throws to the app shell; failures hide the icon/prompt.
 *
 * @param account_id Account id.
 * @param character_id Current character id.
 * @returns Resolves when the refresh completes or is superseded.
 */
export async function refresh_push_hub_state(
  account_id: number,
  character_id: number
): Promise<void> {
  if (account_id <= 0 || character_id <= 0) return;
  const generation = ++refresh_generation;
  try {
    const device_id = await get_or_create_push_device_id();
    const [config, prefs] = await Promise.all([
      getPushConfigRequest(character_id),
      getPushPreferencesRequest(character_id, device_id)
    ]);
    const status = await get_push_status(account_id, character_id, config);
    const prompt = await get_push_prompt_record(account_id, device_id);
    if (generation !== refresh_generation) return;
    if (get(user)?.id !== account_id) return;
    if (get(currentCharacter)?.id !== character_id) return;

    const permission: NotificationPermission | 'unsupported' =
      typeof Notification !== 'undefined'
        ? Notification.permission
        : 'unsupported';
    const effective_enabled =
      status.state === 'subscribed' &&
      status.permission === 'granted' &&
      !status.needs_attention &&
      status.key_matches !== false;

    push_hub_store.set(
      derive_push_hub_view({
        supported: is_push_supported(),
        config_enabled: config.enabled,
        public_key_present: config.public_key.length > 0,
        permission,
        effective_enabled,
        marker_present: status.account_registered,
        needs_attention: status.needs_attention,
        prompt,
        character_push_enabled: prefs.push_enabled,
        device_id,
        config
      })
    );
  } catch {
    if (generation !== refresh_generation) return;
    if (get(user)?.id !== account_id) return;
    push_hub_store.set(empty_hub_view('hidden', 'error'));
  }
}

/**
 * Resets the shared Hub state and closes the prompt dialog. Used on logout,
 * account switch, or route leave to prevent stale UI.
 */
export function reset_push_hub_state(): void {
  refresh_generation++;
  push_prompt_open.set(false);
  push_hub_store.set(empty_hub_view('loading', null));
}

/**
 * Atomically claims and opens the one-time automatic prompt when eligible.
 *
 * @param account_id Account id.
 * @param character_id Current character id.
 * @returns Resolves after the claim/open attempt.
 */
export async function maybe_auto_open_push_prompt(
  account_id: number,
  character_id: number
): Promise<void> {
  if (get(push_prompt_open)) return;
  const view = get(push_hub_store);
  if (
    view.phase !== 'off_available' ||
    !view.can_auto_prompt ||
    !view.device_id
  ) {
    return;
  }
  if (get(user)?.id !== account_id) return;
  if (get(currentCharacter)?.id !== character_id) return;

  const claimed = await claim_push_auto_prompt(account_id, view.device_id);
  if (get(user)?.id !== account_id) return;
  if (get(currentCharacter)?.id !== character_id) return;
  if (!claimed) {
    void refresh_push_hub_state(account_id, character_id);
    return;
  }
  push_prompt_open.set(true);
  void refresh_push_hub_state(account_id, character_id);
}

/**
 * Opens the prompt dialog from the Hub off icon when notifications are off.
 */
export function request_push_prompt_open(): void {
  const view = get(push_hub_store);
  if (view.phase !== 'off_available' || !view.show_off_icon) return;
  push_prompt_open.set(true);
}

/**
 * Dismisses the prompt ("Not now" / backdrop / Escape / route leave), records
 * the dismissal so auto-prompt will not repeat, and keeps the Hub icon when
 * still off_available.
 *
 * @param account_id Account id.
 * @param character_id Current character id.
 * @returns Resolves after the dismissal is recorded and state refreshed.
 */
export async function dismiss_push_prompt(
  account_id: number,
  character_id: number
): Promise<void> {
  const view = get(push_hub_store);
  push_prompt_open.set(false);
  if (view.device_id) {
    await mark_push_prompt_dismissed(account_id, view.device_id).catch(
      () => {}
    );
  }
  await refresh_push_hub_state(account_id, character_id);
}

/**
 * Enables notifications from the Hub prompt. Calls enable_push synchronously
 * with cached device/config so the browser permission request stays inside the
 * user gesture; sends no test push. Closes the dialog and refreshes state on
 * completion.
 *
 * @param account_id Account id.
 * @param character_id Current character id.
 * @returns Device status from enable_push.
 */
export function enable_push_from_prompt(
  account_id: number,
  character_id: number
): Promise<push_device_status> {
  const view = get(push_hub_store);
  if (view.phase !== 'off_available' || !view.device_id || !view.config) {
    return Promise.reject(new Error('push_prompt_unavailable'));
  }
  const device_id = view.device_id;
  const config: push_config = view.config;
  // No await before this call: enable_push invokes requestPermission first.
  const enabling = enable_push(account_id, character_id, device_id, config, {
    send_test: false
  });
  return enabling.then(async (status) => {
    if (status.permission !== 'granted') {
      await mark_push_prompt_dismissed(account_id, device_id).catch(() => {});
    }
    push_prompt_open.set(false);
    await refresh_push_hub_state(account_id, character_id);
    return status;
  });
}

/**
 * Refreshes Hub state after a Settings preference/enable/disable change.
 *
 * @param account_id Account id.
 * @param character_id Current character id.
 */
export function note_push_settings_changed(
  account_id: number,
  character_id: number
): void {
  void refresh_push_hub_state(account_id, character_id);
}
