/**
 * Web Push registration and device state. Subscriptions are keyed on the
 * account server-side; push preferences are per character. The browser owns
 * the actual subscription, so device status is always read from the browser
 * first and the server config only says whether push is available.
 */
import {
  getPushConfigRequest,
  subscribePushRequest,
  unsubscribePushRequest
} from './chat_api';
import type { push_config } from './chat_protocol';

export type push_device_state =
  | 'unsupported'
  | 'denied'
  | 'unsubscribed'
  | 'subscribed'
  | 'unavailable';

export interface push_device_status {
  state: push_device_state;
  permission: NotificationPermission | 'unsupported';
  subscribed: boolean;
  server_enabled: boolean;
}

/**
 * Decodes a base64url VAPID public key into the bytes PushManager expects.
 *
 * @param base64 Base64url-encoded key.
 * @returns Decoded bytes.
 */
function base64url_to_bytes(base64: string): ArrayBuffer {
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
function is_push_supported(): boolean {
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
 * @returns A complete status object.
 */
function make_status(
  state: push_device_state,
  permission: NotificationPermission | 'unsupported',
  subscribed: boolean,
  server_enabled: boolean
): push_device_status {
  return { state, permission, subscribed, server_enabled };
}

/**
 * Returns the existing service-worker registration, optionally creating it.
 *
 * @param create When true, registers `/sw.js` if no registration exists.
 * @returns The registration, or null when absent and create is false.
 */
async function get_service_worker_registration(
  create: boolean
): Promise<ServiceWorkerRegistration | null> {
  if (!('serviceWorker' in navigator)) return null;
  const existing = await navigator.serviceWorker.getRegistration();
  if (existing) return existing;
  if (!create) return null;
  return navigator.serviceWorker.register('/sw.js');
}

/**
 * Returns the current browser push subscription without prompting or creating
 * a service-worker registration.
 *
 * @returns The existing subscription, or null.
 */
async function get_existing_push_subscription(): Promise<PushSubscription | null> {
  const registration = await get_service_worker_registration(false);
  if (!registration) return null;
  return registration.pushManager.getSubscription();
}

/**
 * Reads the current device push state and server capability.
 *
 * This never prompts for permission and never registers a service worker.
 *
 * @param character_id Character used for authenticated config lookup.
 * @param config Optional already-loaded server config.
 * @returns Device status.
 */
export async function get_push_status(
  character_id: number,
  config?: push_config
): Promise<push_device_status> {
  if (!is_push_supported()) {
    return make_status('unsupported', 'unsupported', false, false);
  }

  const server_config = config ?? (await getPushConfigRequest(character_id));
  const permission = Notification.permission;
  const subscription = await get_existing_push_subscription();
  const subscribed = subscription !== null;
  const server_enabled = server_config.enabled && server_config.public_key.length > 0;

  if (!server_enabled) {
    return make_status('unavailable', permission, subscribed, false);
  }
  if (permission === 'denied') {
    return make_status('denied', permission, subscribed, true);
  }
  return make_status(
    subscribed ? 'subscribed' : 'unsubscribed',
    permission,
    subscribed,
    true
  );
}

/**
 * Enables push for this browser/account.
 *
 * Permission is requested before service-worker registration, subscription,
 * or network calls so Safari/iOS keeps the user activation. The caller must
 * have loaded the public key already; this avoids a network await between the
 * click and the permission prompt.
 *
 * @param character_id Character used for authenticated API calls.
 * @param public_key Server VAPID public key.
 * @returns Updated device status.
 * @throws Error when the service worker, subscription, or server call fails.
 */
export async function enable_push(
  character_id: number,
  public_key: string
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
  if (!public_key) {
    throw new Error('push_public_key_missing');
  }

  const registration = await get_service_worker_registration(true);
  if (!registration) {
    throw new Error('push_service_worker_unavailable');
  }

  const existing = await registration.pushManager.getSubscription();
  const subscription =
    existing ??
    (await registration.pushManager.subscribe({
      userVisibleOnly: true,
      applicationServerKey: base64url_to_bytes(public_key)
    }));

  const json = subscription.toJSON();
  const p256dh = json.keys?.p256dh ?? '';
  const auth = json.keys?.auth ?? '';
  if (!subscription.endpoint || !p256dh || !auth) {
    throw new Error('push_subscription_invalid');
  }

  await subscribePushRequest(character_id, {
    endpoint: subscription.endpoint,
    p256dh,
    auth
  });
  return make_status('subscribed', 'granted', true, true);
}

/**
 * Disables push for this browser and removes the server endpoint.
 *
 * The browser subscription is cancelled first. A stale server row is harmless:
 * the next delivery receives 404/410 and the server prunes it.
 *
 * @param character_id Character used for authenticated API calls.
 * @param config Optional already-loaded server config.
 * @returns Updated device status.
 * @throws Error when the browser unsubscribe or server delete fails.
 */
export async function disable_push(
  character_id: number,
  config?: push_config
): Promise<push_device_status> {
  const registration = await get_service_worker_registration(false);
  const subscription = registration
    ? await registration.pushManager.getSubscription()
    : null;

  let endpoint = '';
  if (subscription) {
    endpoint = subscription.endpoint;
    await subscription.unsubscribe();
  }
  if (endpoint) {
    await unsubscribePushRequest(character_id, endpoint);
  }
  return get_push_status(character_id, config);
}
