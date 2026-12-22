/**
 * App-load and service-worker-driven push reconciliation.
 *
 * This module never prompts, never creates an opt-in from zero, and never
 * throws to the app shell. It only re-registers a device that the current
 * account already enabled, or consumes a subscription the service worker
 * created in response to `pushsubscriptionchange`.
 */
import { get } from 'svelte/store';
import { currentCharacter, user } from '../lib/stores';
import { set_hub_attention, clear_hub_attention } from '../lib/hub_attention';
import {
  getPushConfigRequest,
  subscribePushRequest,
  unsubscribePushRequest
} from './chat_api';
import type { push_config } from './chat_protocol';
import {
  ensure_push_subscription,
  get_existing_push_subscription,
  is_push_supported,
  register_push_service_worker,
  subscription_matches_public_key,
  subscription_payload,
  type push_attention_reason
} from './push';
import {
  delete_pending_push_subscription,
  delete_pending_push_subscription_if_endpoint,
  get_or_create_push_device_id,
  get_pending_push_subscription,
  get_push_account_marker,
  put_cached_vapid_public_key,
  update_push_account_marker_if_exists,
  type push_account_marker
} from './push_state';

export type push_sync_status =
  | 'synced'
  | 'no_opt_in'
  | 'unsupported'
  | 'permission_not_granted'
  | 'server_disabled'
  | 'missing_subscription'
  | 'key_mismatch'
  | 'sync_failed';

export interface push_sync_result {
  status: push_sync_status;
  endpoint?: string;
}

const SETTINGS_ATTENTION_TEXT_ID = 'ui_settings_push_attention';

let active_sync: {
  key: string;
  promise: Promise<push_sync_result>;
} | null = null;

/**
 * Returns whether the account is still the logged-in account. Async sync
 * results must not write attention for an account that logged out meanwhile.
 *
 * @param account_id Account id that started the sync.
 * @returns True when the account is still current.
 */
function is_current_account(account_id: number): boolean {
  return get(user)?.id === account_id;
}

/**
 * Sets the generic Settings attention dot.
 *
 * @param account_id Account id that owns the sync.
 * @param reason Why attention is needed.
 */
function set_settings_attention(
  account_id: number,
  reason: push_attention_reason
): void {
  if (!is_current_account(account_id)) return;
  set_hub_attention({
    activity_id: 'settings',
    kind: 'dot',
    severity: 'warning',
    text_id: SETTINGS_ATTENTION_TEXT_ID
  });
  void reason;
}

/**
 * Clears the generic Settings attention dot.
 *
 * @param account_id Account id that owns the sync.
 */
function clear_settings_attention(account_id: number): void {
  if (!is_current_account(account_id)) return;
  clear_hub_attention('settings');
}

/**
 * Persists a successful registration and clears pending/attention state.
 *
 * The marker update is atomic with an existence check so a slow sync cannot
 * resurrect a marker after the player disabled push in another tab.
 *
 * @param account_id Account id.
 * @param character_id Character used for authentication.
 * @param config Server push config.
 * @param endpoint Registered endpoint.
 * @param marker Existing account marker.
 * @returns True when the marker still existed and was updated.
 */
async function record_success(
  account_id: number,
  character_id: number,
  config: push_config,
  endpoint: string,
  marker: push_account_marker
): Promise<boolean> {
  const updated = await update_push_account_marker_if_exists({
    account_id,
    enabled_at_ms: marker.enabled_at_ms,
    last_key_id: config.key_id,
    endpoint
  });
  if (!updated) {
    // Disable won the race after the server upsert. Remove the row this sync
    // just created instead of leaving a subscription the player cannot see.
    await unsubscribePushRequest(character_id, endpoint).catch(() => {});
    return false;
  }
  await put_cached_vapid_public_key(config.public_key);
  await delete_pending_push_subscription_if_endpoint(endpoint).catch(() => {});
  clear_settings_attention(account_id);
  return true;
}

/**
 * Tries to register the pending subscription created by the service worker.
 *
 * @param account_id Account id.
 * @param character_id Character used for authentication.
 * @param config Server push config.
 * @param marker Existing account marker.
 * @returns A terminal result, or null when the caller should fall back to the
 *   current browser subscription.
 */
async function handle_pending_subscription(
  account_id: number,
  character_id: number,
  device_id: string,
  config: push_config,
  marker: push_account_marker
): Promise<push_sync_result | null> {
  const pending = await get_pending_push_subscription();
  if (!pending) return null;

  // An empty cached key means the SW could not read the key, not that the
  // subscription was created with a different one. Only trust such a record
  // when the current browser subscription is the same endpoint and verifiably
  // uses the current key; otherwise fall back to the browser subscription.
  if (!pending.public_key) {
    const current = await get_existing_push_subscription();
    if (
      !current ||
      current.endpoint !== pending.endpoint ||
      subscription_matches_public_key(current, config.public_key) !== true
    ) {
      await delete_pending_push_subscription();
      return null;
    }
  } else if (pending.public_key !== config.public_key) {
    await delete_pending_push_subscription();
    return null;
  }

  try {
    await subscribePushRequest(
      character_id,
      device_id,
      {
        endpoint: pending.endpoint,
        p256dh: pending.p256dh,
        auth: pending.auth
      },
      { send_test: false }
    );
  } catch (error) {
    if (error instanceof Error && error.message === 'invalid_subscription') {
      await delete_pending_push_subscription();
      return null;
    }
    return { status: 'sync_failed' };
  }

  if (marker.endpoint && marker.endpoint !== pending.endpoint) {
    await unsubscribePushRequest(character_id, marker.endpoint).catch(() => {});
  }
  const recorded = await record_success(
    account_id,
    character_id,
    config,
    pending.endpoint,
    marker
  );
  return recorded
    ? { status: 'synced', endpoint: pending.endpoint }
    : { status: 'no_opt_in' };
}

/**
 * Registers one browser subscription and records the account marker.
 *
 * @param account_id Account id.
 * @param character_id Character used for authentication.
 * @param config Server push config.
 * @param subscription Browser subscription.
 * @param marker Existing account marker.
 * @returns Sync result.
 */
async function register_subscription(
  account_id: number,
  character_id: number,
  device_id: string,
  config: push_config,
  subscription: PushSubscription,
  marker: push_account_marker
): Promise<push_sync_result> {
  const payload = subscription_payload(subscription);
  if (!payload) {
    set_settings_attention(account_id, 'missing_subscription');
    return { status: 'missing_subscription' };
  }

  try {
    await subscribePushRequest(character_id, device_id, payload, {
      send_test: false
    });
  } catch (error) {
    if (error instanceof Error && error.message === 'invalid_subscription') {
      set_settings_attention(account_id, 'missing_subscription');
      return { status: 'missing_subscription' };
    }
    return { status: 'sync_failed' };
  }

  if (marker.endpoint && marker.endpoint !== payload.endpoint) {
    await unsubscribePushRequest(character_id, marker.endpoint).catch(() => {});
  }
  const recorded = await record_success(
    account_id,
    character_id,
    config,
    payload.endpoint,
    marker
  );
  return recorded
    ? { status: 'synced', endpoint: payload.endpoint }
    : { status: 'no_opt_in' };
}

/**
 * Reconciles this device with the account's server subscription.
 *
 * @param account_id Account id.
 * @param character_id Character used for authentication.
 * @returns Sync result. Never throws.
 */
export async function sync_push_subscription(
  account_id: number,
  character_id: number
): Promise<push_sync_result> {
  try {
    const marker = await get_push_account_marker(account_id);
    if (!marker) {
      clear_settings_attention(account_id);
      return { status: 'no_opt_in' };
    }

    if (!is_push_supported()) {
      clear_settings_attention(account_id);
      return { status: 'unsupported' };
    }

    if (Notification.permission !== 'granted') {
      clear_settings_attention(account_id);
      return { status: 'permission_not_granted' };
    }

    const config = await getPushConfigRequest(character_id);
    if (!config.enabled || !config.public_key) {
      clear_settings_attention(account_id);
      return { status: 'server_disabled' };
    }

    const device_id = await get_or_create_push_device_id();
    const pending_result = await handle_pending_subscription(
      account_id,
      character_id,
      device_id,
      config,
      marker
    );
    if (pending_result) return pending_result;

    const registration = await register_push_service_worker();
    if (!registration) {
      return { status: 'sync_failed' };
    }

    let subscription = await registration.pushManager.getSubscription();
    if (!subscription) {
      set_settings_attention(account_id, 'missing_subscription');
      return { status: 'missing_subscription' };
    }

    if (subscription_matches_public_key(subscription, config.public_key) === false) {
      subscription = await ensure_push_subscription(
        registration,
        config.public_key
      );
      if (!subscription) {
        set_settings_attention(account_id, 'key_mismatch');
        return { status: 'key_mismatch' };
      }
    }

    return await register_subscription(
      account_id,
      character_id,
      device_id,
      config,
      subscription,
      marker
    );
  } catch {
    return { status: 'sync_failed' };
  }
}

/**
 * Runs one sync at a time per page. Concurrent app-load and SW-message triggers
 * share the same promise.
 *
 * @param account_id Account id.
 * @param character_id Character used for authentication.
 * @returns Sync result.
 */
export function request_push_sync(
  account_id: number,
  character_id: number
): Promise<push_sync_result> {
  const key = `${account_id}:${character_id}`;
  if (active_sync && active_sync.key === key) return active_sync.promise;

  let promise: Promise<push_sync_result>;
  promise = sync_push_subscription(account_id, character_id).finally(() => {
    if (active_sync?.promise === promise) active_sync = null;
  });
  active_sync = { key, promise };
  return promise;
}

/**
 * Handles a service-worker `push-subscription-changed` message using the
 * currently selected account/character.
 *
 * @returns Resolves after the reconciliation attempt finishes.
 */
export async function handle_push_subscription_changed(): Promise<void> {
  const account = get(user);
  const character = get(currentCharacter);
  if (!account || !character) return;
  await request_push_sync(account.id, character.id).catch(() => {});
}
