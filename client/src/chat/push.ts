/**
 * Web Push registration and device state. Subscriptions and their push
 * preferences are scoped per browser profile (device_id); subscriptions are
 * still keyed on account+endpoint server-side so all characters of an account
 * share one device subscription. The browser owns the actual subscription, so
 * device status is always read from the browser first and the server config
 * only says whether push is available.
 *
 * Device-local opt-in markers and prompt/opt-out records live in IndexedDB.
 * A marker means "this account explicitly enabled push on this browser
 * profile"; it is not an authorization source and it never roams across
 * devices.
 */
import { getPushConfigRequest, subscribePushRequest, unsubscribePushRequest } from './chat_api';
import type { push_config } from './chat_protocol';
import { clear_hub_attention } from '../lib/hub_attention';
import {
  get_app_service_worker_registration,
  register_app_service_worker
} from '../lib/service_worker';
import {
  clear_push_opt_out,
  delete_pending_push_subscription,
  delete_pending_push_subscription_if_endpoint,
  delete_push_account_marker,
  get_push_account_marker,
  has_any_push_account_marker,
  mark_push_opt_out,
  put_cached_vapid_public_key,
  put_push_account_marker,
  update_push_account_marker_if_exists
} from './push_state';

export type push_device_state =
  | 'unsupported'
  | 'denied'
  | 'unsubscribed'
  | 'subscribed'
  | 'unavailable';

export type push_attention_reason =
  | 'missing_subscription'
  | 'key_mismatch'
  | 'sync_failed';

export interface push_device_status {
  state: push_device_state;
  permission: NotificationPermission | 'unsupported';
  subscribed: boolean;
  server_enabled: boolean;
  key_matches: boolean | null;
  account_registered: boolean;
  needs_attention: boolean;
  attention_reason: push_attention_reason | null;
}

export interface push_subscription_payload {
  endpoint: string;
  p256dh: string;
  auth: string;
}

/**
 * Decodes a base64url VAPID public key into the bytes PushManager expects.
 *
 * @param base64 Base64url-encoded key.
 * @returns Decoded bytes.
 */
export function decode_base64url(base64: string): ArrayBuffer {
  const padding = '='.repeat((4 - (base64.length % 4)) % 4);
  const normalized = (base64 + padding).replace(/-/g, '+').replace(/_/g, '/');
  const raw = atob(normalized);
  const buffer = new ArrayBuffer(raw.length);
  const output = new Uint8Array(buffer);
  for (let i = 0; i < raw.length; i++) output[i] = raw.charCodeAt(i);
  return buffer;
}

/**
 * Returns whether this browser can use Web Push at all.
 *
 * @returns True when service workers, PushManager, and Notification exist in
 *   a secure context.
 */
export function is_push_supported(): boolean {
  return typeof navigator !== 'undefined' &&
    typeof window !== 'undefined' &&
    window.isSecureContext &&
    'serviceWorker' in navigator &&
    'PushManager' in window &&
    typeof Notification !== 'undefined';
}

/**
 * Returns a status object for a browser capability state.
 *
 * @param state Device state.
 * @param permission Notification permission.
 * @param subscribed Whether a browser subscription exists.
 * @param server_enabled Whether the server has a usable VAPID key.
 * @param key_matches Whether the browser key matches the server key.
 * @param account_registered Whether this account opted in on this device.
 * @param needs_attention Whether Settings needs a refresh.
 * @param attention_reason Why Settings needs attention.
 * @returns A complete status object.
 */
function make_status(
  state: push_device_state,
  permission: NotificationPermission | 'unsupported',
  subscribed: boolean,
  server_enabled: boolean,
  key_matches: boolean | null = null,
  account_registered: boolean = false,
  needs_attention: boolean = false,
  attention_reason: push_attention_reason | null = null
): push_device_status {
  return {
    state,
    permission,
    subscribed,
    server_enabled,
    key_matches,
    account_registered,
    needs_attention,
    attention_reason
  };
}

/**
 * Registers the push service worker if needed.
 *
 * @returns The registration, or null when service workers are unavailable.
 */
export async function register_push_service_worker(): Promise<ServiceWorkerRegistration | null> {
  return register_app_service_worker();
}

/**
 * Returns the current browser push subscription without prompting or creating
 * a service-worker registration.
 *
 * @returns The existing subscription, or null.
 */
export async function get_existing_push_subscription(): Promise<PushSubscription | null> {
  const registration = await get_app_service_worker_registration();
  if (!registration) return null;
  return registration.pushManager.getSubscription();
}

/**
 * Compares a browser subscription's applicationServerKey to a VAPID public key.
 *
 * @param subscription Browser subscription.
 * @param public_key Base64url VAPID public key.
 * @returns True when the subscription was created with this key.
 */
export function subscription_matches_public_key(
  subscription: PushSubscription,
  public_key: string
): boolean | null {
  const application_server_key = subscription.options.applicationServerKey;
  // Some browsers do not expose the key. Treat that as "unknown" rather than
  // forcing a replacement that could rotate a perfectly good subscription.
  if (!application_server_key || !public_key) return null;
  const actual = new Uint8Array(application_server_key);
  const expected = new Uint8Array(decode_base64url(public_key));
  if (actual.length !== expected.length) return false;
  for (let i = 0; i < actual.length; i++) {
    if (actual[i] !== expected[i]) return false;
  }
  return true;
}

/**
 * Extracts the server payload from a browser subscription.
 *
 * @param subscription Browser subscription.
 * @returns Payload, or null when the subscription is incomplete.
 */
export function subscription_payload(
  subscription: PushSubscription
): push_subscription_payload | null {
  const json = subscription.toJSON();
  const p256dh = json.keys?.p256dh ?? '';
  const auth = json.keys?.auth ?? '';
  if (!json.endpoint || !p256dh || !auth) return null;
  return { endpoint: json.endpoint, p256dh, auth };
}

/**
 * Returns a subscription created with `public_key`, replacing a stale one.
 *
 * @param registration Service-worker registration.
 * @param public_key Base64url VAPID public key.
 * @returns The usable subscription, or null when replacement failed.
 */
export async function ensure_push_subscription(
  registration: ServiceWorkerRegistration,
  public_key: string
): Promise<PushSubscription | null> {
  const existing = await registration.pushManager.getSubscription();
  if (existing && subscription_matches_public_key(existing, public_key) !== false) {
    return existing;
  }
  if (existing) {
    try {
      await existing.unsubscribe();
    } catch {
      return null;
    }
  }
  try {
    return await registration.pushManager.subscribe({
      userVisibleOnly: true,
      applicationServerKey: decode_base64url(public_key)
    });
  } catch {
    return null;
  }
}

/**
 * Reads the current device push state and server capability.
 *
 * This never prompts for permission and never registers a service worker.
 *
 * @param account_id Account id used for the device-local marker.
 * @param character_id Character used for authenticated config lookup.
 * @param config Optional already-loaded server config.
 * @returns Device status.
 */
export async function get_push_status(
  account_id: number,
  character_id: number,
  config?: push_config
): Promise<push_device_status> {
  if (!is_push_supported()) {
    return make_status('unsupported', 'unsupported', false, false);
  }

  const server_config = config ?? (await getPushConfigRequest(character_id));
  const marker = await get_push_account_marker(account_id).catch(() => null);
  const permission = Notification.permission;
  const subscription = await get_existing_push_subscription();
  const subscribed = subscription !== null;
  const server_enabled = server_config.enabled && server_config.public_key.length > 0;
  const key_matches = subscription && server_enabled
    ? subscription_matches_public_key(subscription, server_config.public_key)
    : null;
  const account_registered = marker !== null;
  const needs_attention =
    account_registered &&
    permission === 'granted' &&
    server_enabled &&
    (!subscription || key_matches === false);
  const attention_reason: push_attention_reason | null = !needs_attention
    ? null
    : subscription
      ? 'key_mismatch'
      : 'missing_subscription';

  if (!server_enabled) {
    return make_status('unavailable', permission, subscribed, false, key_matches,
                       account_registered, false, null);
  }
  if (permission === 'denied') {
    return make_status('denied', permission, subscribed, true, key_matches,
                       account_registered, false, null);
  }
  return make_status(
    subscribed ? 'subscribed' : 'unsubscribed',
    permission,
    subscribed,
    true,
    key_matches,
    account_registered,
    needs_attention,
    attention_reason
  );
}

/**
 * Enables push for this browser/account.
 *
 * Permission is requested before service-worker registration, subscription,
 * or network calls so Safari/iOS keeps the user activation. The caller must
 * have loaded the server config and device id already; this avoids a network
 * or IndexedDB await between the click and the permission prompt.
 *
 * @param account_id Account id used for the device-local marker.
 * @param character_id Character used for authenticated API calls.
 * @param device_id Stable device id scoping server preferences/subscription.
 * @param config Server push config with public key and key id.
 * @param options send_test defaults to true for explicit first-time enable.
 * @returns Updated device status.
 * @throws Error when the service worker, subscription, or server call fails.
 */
export async function enable_push(
  account_id: number,
  character_id: number,
  device_id: string,
  config: push_config,
  options?: { send_test?: boolean }
): Promise<push_device_status> {
  if (!is_push_supported()) {
    return make_status('unsupported', 'unsupported', false, false);
  }
  if (Notification.permission === 'denied') {
    const subscribed = (await get_existing_push_subscription()) !== null;
    return make_status('denied', 'denied', subscribed, true);
  }

  const permission =
    Notification.permission === 'granted'
      ? 'granted'
      : await Notification.requestPermission();
  if (permission !== 'granted') {
    const subscribed = (await get_existing_push_subscription()) !== null;
    return make_status(
      permission === 'denied' ? 'denied' : 'unsubscribed',
      permission,
      subscribed,
      true
    );
  }
  if (!config.public_key) {
    throw new Error('push_public_key_missing');
  }

  const registration = await register_push_service_worker();
  if (!registration) {
    throw new Error('push_service_worker_unavailable');
  }

  const previous_marker = await get_push_account_marker(account_id).catch(
    () => null
  );
  const subscription = await ensure_push_subscription(
    registration,
    config.public_key
  );
  if (!subscription) {
    throw new Error('push_subscription_failed');
  }

  const payload = subscription_payload(subscription);
  if (!payload) {
    throw new Error('push_subscription_invalid');
  }

  await subscribePushRequest(character_id, device_id, payload, {
    send_test: options?.send_test ?? true
  });
  if (
    previous_marker?.endpoint &&
    previous_marker.endpoint !== payload.endpoint
  ) {
    await unsubscribePushRequest(character_id, previous_marker.endpoint).catch(
      () => {}
    );
  }
  const marker = {
    account_id,
    enabled_at_ms: Date.now(),
    last_key_id: config.key_id,
    endpoint: payload.endpoint
  };
  if (previous_marker) {
    const updated = await update_push_account_marker_if_exists(marker);
    if (!updated) {
      await unsubscribePushRequest(character_id, payload.endpoint).catch(
        () => {}
      );
      throw new Error('push_disabled');
    }
  } else {
    await put_push_account_marker(marker);
  }
  await clear_push_opt_out(account_id, device_id).catch(() => {});
  await put_cached_vapid_public_key(config.public_key);
  await delete_pending_push_subscription_if_endpoint(payload.endpoint).catch(
    () => {}
  );
  clear_hub_attention('settings');
  const key_matches = subscription_matches_public_key(
    subscription,
    config.public_key
  );
  return make_status(
    'subscribed',
    'granted',
    true,
    true,
    key_matches,
    true,
    false,
    null
  );
}

/**
 * Disables push for this account on this browser.
 *
 * The server row is removed first. The browser subscription is only cancelled
 * when no other account marker remains on this device. A successful disable
 * records an explicit opt-out so the Hub prompt/icon stay hidden until the user
 * manually re-enables.
 *
 * @param account_id Account id used for the device-local marker.
 * @param character_id Character used for authenticated API calls.
 * @param device_id Stable device id scoping server preferences/subscription.
 * @param config Optional already-loaded server config.
 * @returns Updated device status.
 * @throws Error when the server delete or local marker delete fails.
 */
export async function disable_push(
  account_id: number,
  character_id: number,
  device_id: string,
  config?: push_config
): Promise<push_device_status> {
  const registration = await get_app_service_worker_registration();
  const subscription = registration
    ? await registration.pushManager.getSubscription()
    : null;
  const marker = await get_push_account_marker(account_id).catch(() => null);
  const endpoints = new Set<string>();
  if (subscription?.endpoint) endpoints.add(subscription.endpoint);
  if (marker?.endpoint) endpoints.add(marker.endpoint);
  for (const endpoint of endpoints) {
    await unsubscribePushRequest(character_id, endpoint);
  }
  await delete_push_account_marker(account_id);

  // If the marker store is unreadable, keep the browser subscription rather
  // than breaking another account that may still use it.
  const any_marker = await has_any_push_account_marker().catch(() => true);
  if (subscription && !any_marker) {
    await delete_pending_push_subscription().catch(() => {});
    try {
      await subscription.unsubscribe();
    } catch {
      // The server row and local marker are already gone; an orphaned browser
      // subscription is harmless and will not be re-registered.
    }
  }

  await mark_push_opt_out(account_id, device_id);
  clear_hub_attention('settings');
  return get_push_status(account_id, character_id, config);
}
