/**
 * Device-local Web Push state. This store is deliberately browser-profile
 * scoped: it records which accounts opted into push on this device, the newest
 * subscription created by a service-worker rotation, and the VAPID public key
 * the service worker needs to recreate a subscription.
 */
export const PUSH_STATE_DB_NAME = 'ravenest_push';
export const PUSH_STATE_DB_VERSION = 1;
export const PUSH_ACCOUNT_STORE = 'accounts';
export const PUSH_PENDING_STORE = 'pending';
export const PUSH_META_STORE = 'meta';
export const PUSH_PENDING_ID = 'current';
export const PUSH_META_VAPID_PUBLIC_KEY = 'vapid_public_key';
export const PUSH_META_DEVICE_ID = 'device_id';
export const PUSH_PROMPT_META_PREFIX = 'push_prompt:';

export interface push_account_marker {
  account_id: number;
  enabled_at_ms: number;
  last_key_id: string;
  endpoint: string;
}

export interface pending_push_subscription {
  id: typeof PUSH_PENDING_ID;
  endpoint: string;
  p256dh: string;
  auth: string;
  public_key: string;
  created_at_ms: number;
}

export interface push_meta_record {
  key: string;
  value: string;
}

export interface push_prompt_record {
  account_id: number;
  device_id: string;
  auto_prompt_shown_at_ms: number;
  dismissed_at_ms: number;
  opt_out_at_ms: number;
  updated_at_ms: number;
}

let open_database_promise: Promise<IDBDatabase> | null = null;

/**
 * Opens (and caches) the device push database.
 *
 * @returns The open IndexedDB database.
 */
export function open_push_state_db(): Promise<IDBDatabase> {
  if (open_database_promise) return open_database_promise;

  open_database_promise = new Promise<IDBDatabase>((resolve, reject) => {
    const request = indexedDB.open(PUSH_STATE_DB_NAME, PUSH_STATE_DB_VERSION);

    request.onupgradeneeded = () => {
      const database = request.result;
      if (!database.objectStoreNames.contains(PUSH_ACCOUNT_STORE)) {
        database.createObjectStore(PUSH_ACCOUNT_STORE, { keyPath: 'account_id' });
      }
      if (!database.objectStoreNames.contains(PUSH_PENDING_STORE)) {
        database.createObjectStore(PUSH_PENDING_STORE, { keyPath: 'id' });
      }
      if (!database.objectStoreNames.contains(PUSH_META_STORE)) {
        database.createObjectStore(PUSH_META_STORE, { keyPath: 'key' });
      }
    };

    request.onsuccess = () => {
      const database = request.result;
      database.onversionchange = () => {
        database.close();
        open_database_promise = null;
      };
      resolve(database);
    };
    request.onerror = () => {
      open_database_promise = null;
      reject(request.error ?? new Error('push_state_database_error'));
    };
    request.onblocked = () => {
      open_database_promise = null;
      reject(new Error('push_state_database_blocked'));
    };
  });

  return open_database_promise;
}

/**
 * Converts one IndexedDB request to a promise.
 *
 * @param request IndexedDB request.
 * @returns The request result.
 */
function request_to_promise<T>(request: IDBRequest<T>): Promise<T> {
  return new Promise<T>((resolve, reject) => {
    request.onsuccess = () => resolve(request.result);
    request.onerror = () =>
      reject(request.error ?? new Error('push_state_request_error'));
  });
}

/**
 * Waits for a transaction to commit.
 *
 * @param transaction IndexedDB transaction.
 * @returns Resolves after commit, rejects on abort/error.
 */
function transaction_done(transaction: IDBTransaction): Promise<void> {
  return new Promise<void>((resolve, reject) => {
    transaction.oncomplete = () => resolve();
    transaction.onabort = () =>
      reject(transaction.error ?? new Error('push_state_transaction_aborted'));
    transaction.onerror = () =>
      reject(transaction.error ?? new Error('push_state_transaction_error'));
  });
}

/**
 * Reads one account marker.
 *
 * @param account_id Account id.
 * @returns Marker, or null when this account never opted in here.
 */
export async function get_push_account_marker(
  account_id: number
): Promise<push_account_marker | null> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction.objectStore(PUSH_ACCOUNT_STORE).get(account_id);
  const [marker] = await Promise.all([
    request_to_promise(request) as Promise<push_account_marker | undefined>,
    done
  ]);
  return marker ?? null;
}

/**
 * Writes one account marker.
 *
 * @param marker Marker to store.
 */
export async function put_push_account_marker(
  marker: push_account_marker
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readwrite');
  const done = transaction_done(transaction);
  transaction.objectStore(PUSH_ACCOUNT_STORE).put(marker);
  await done;
}

/**
 * Deletes one account marker.
 *
 * @param account_id Account id.
 */
export async function delete_push_account_marker(
  account_id: number
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readwrite');
  const done = transaction_done(transaction);
  transaction.objectStore(PUSH_ACCOUNT_STORE).delete(account_id);
  await done;
}

/**
 * Atomically updates a marker only if it still exists. This prevents a slow
 * app-load sync from resurrecting a marker after the player disabled push.
 *
 * @param marker Updated marker.
 * @returns True when the marker still existed and was written.
 */
export async function update_push_account_marker_if_exists(
  marker: push_account_marker
): Promise<boolean> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readwrite');
  const done = transaction_done(transaction);
  const store = transaction.objectStore(PUSH_ACCOUNT_STORE);
  let existing: push_account_marker | undefined;
  try {
    existing = (await request_to_promise(
      store.get(marker.account_id)
    )) as push_account_marker | undefined;
  } catch (error) {
    await done.catch(() => {});
    throw error;
  }
  if (!existing) {
    await done;
    return false;
  }
  store.put(marker);
  await done;
  return true;
}

/**
 * Lists every account marker on this device.
 *
 * @returns Account markers.
 */
export async function list_push_account_markers(): Promise<
  push_account_marker[]
> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction.objectStore(PUSH_ACCOUNT_STORE).getAll();
  const [markers] = await Promise.all([
    request_to_promise(request) as Promise<push_account_marker[]>,
    done
  ]);
  return markers;
}

/**
 * Returns whether any account opted into push on this device.
 *
 * @returns True when at least one marker exists.
 */
export async function has_any_push_account_marker(): Promise<boolean> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_ACCOUNT_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction.objectStore(PUSH_ACCOUNT_STORE).count();
  const [count] = await Promise.all([request_to_promise(request), done]);
  return count > 0;
}

/**
 * Reads the pending subscription created by `pushsubscriptionchange`.
 *
 * @returns Pending subscription, or null.
 */
export async function get_pending_push_subscription(): Promise<
  pending_push_subscription | null
> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_PENDING_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction
    .objectStore(PUSH_PENDING_STORE)
    .get(PUSH_PENDING_ID);
  const [pending] = await Promise.all([
    request_to_promise(request) as Promise<pending_push_subscription | undefined>,
    done
  ]);
  return pending ?? null;
}

/**
 * Stores the pending subscription created by `pushsubscriptionchange`.
 *
 * @param pending Pending subscription.
 */
export async function put_pending_push_subscription(
  pending: pending_push_subscription
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_PENDING_STORE, 'readwrite');
  const done = transaction_done(transaction);
  transaction.objectStore(PUSH_PENDING_STORE).put(pending);
  await done;
}

/**
 * Deletes the pending subscription.
 */
export async function delete_pending_push_subscription(): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_PENDING_STORE, 'readwrite');
  const done = transaction_done(transaction);
  transaction.objectStore(PUSH_PENDING_STORE).delete(PUSH_PENDING_ID);
  await done;
}

/**
 * Deletes the pending subscription only when it belongs to this endpoint.
 *
 * @param endpoint Endpoint that was just registered.
 */
export async function delete_pending_push_subscription_if_endpoint(
  endpoint: string
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_PENDING_STORE, 'readwrite');
  const done = transaction_done(transaction);
  const store = transaction.objectStore(PUSH_PENDING_STORE);
  let pending: pending_push_subscription | undefined;
  try {
    pending = (await request_to_promise(
      store.get(PUSH_PENDING_ID)
    )) as pending_push_subscription | undefined;
  } catch (error) {
    await done.catch(() => {});
    throw error;
  }
  if (pending && pending.endpoint === endpoint) {
    store.delete(PUSH_PENDING_ID);
  }
  await done;
}

/**
 * Reads the cached VAPID public key.
 *
 * @returns Cached public key, or null.
 */
export async function get_cached_vapid_public_key(): Promise<string | null> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_META_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction
    .objectStore(PUSH_META_STORE)
    .get(PUSH_META_VAPID_PUBLIC_KEY);
  const [record] = await Promise.all([
    request_to_promise(request) as Promise<push_meta_record | undefined>,
    done
  ]);
  return record?.value ?? null;
}

/**
 * Caches the VAPID public key for service-worker recreation.
 *
 * @param public_key VAPID public key.
 */
export async function put_cached_vapid_public_key(
  public_key: string
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_META_STORE, 'readwrite');
  const done = transaction_done(transaction);
  const record: push_meta_record = {
    key: PUSH_META_VAPID_PUBLIC_KEY,
    value: public_key
  };
  transaction.objectStore(PUSH_META_STORE).put(record);
  await done;
}

let device_id_promise: Promise<string> | null = null;

/**
 * Generates one browser/device identifier. Uses crypto.randomUUID when
 * available, with a random-hex fallback for older secure contexts.
 *
 * @returns Stable device identifier string.
 */
function generate_push_device_id(): string {
  if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
    return crypto.randomUUID();
  }
  const bytes = new Uint8Array(16);
  if (typeof crypto !== 'undefined' && typeof crypto.getRandomValues === 'function') {
    crypto.getRandomValues(bytes);
  } else {
    for (let i = 0; i < bytes.length; i++) {
      bytes[i] = Math.floor(Math.random() * 256);
    }
  }
  let hex = '';
  for (const byte of bytes) hex += byte.toString(16).padStart(2, '0');
  return `dev-${hex}`;
}

/**
 * Returns this browser profile's stable push device id, creating it once in
 * the existing meta store. The read/write transaction keeps concurrent tabs
 * from creating different ids.
 *
 * @returns Stable device id.
 */
export async function get_or_create_push_device_id(): Promise<string> {
  if (device_id_promise) return device_id_promise;
  device_id_promise = (async () => {
    const database = await open_push_state_db();
    const transaction = database.transaction(PUSH_META_STORE, 'readwrite');
    const done = transaction_done(transaction);
    const store = transaction.objectStore(PUSH_META_STORE);
    let existing: push_meta_record | undefined;
    try {
      existing = (await request_to_promise(
        store.get(PUSH_META_DEVICE_ID)
      )) as push_meta_record | undefined;
    } catch (error) {
      await done.catch(() => {});
      throw error;
    }
    if (existing?.value) {
      await done;
      return existing.value;
    }
    const device_id = generate_push_device_id();
    store.put({ key: PUSH_META_DEVICE_ID, value: device_id });
    await done;
    return device_id;
  })().catch((error) => {
    device_id_promise = null;
    throw error;
  });
  return device_id_promise;
}

/**
 * Returns the meta key for one account's prompt/opt-out record.
 *
 * @param account_id Account id.
 * @returns Meta record key.
 */
function push_prompt_meta_key(account_id: number): string {
  return `${PUSH_PROMPT_META_PREFIX}${account_id}`;
}

/**
 * Builds an empty prompt record for an account/device.
 *
 * @param account_id Account id.
 * @param device_id Device id.
 * @returns Zeroed prompt record.
 */
function empty_push_prompt_record(
  account_id: number,
  device_id: string
): push_prompt_record {
  return {
    account_id,
    device_id,
    auto_prompt_shown_at_ms: 0,
    dismissed_at_ms: 0,
    opt_out_at_ms: 0,
    updated_at_ms: 0
  };
}

/**
 * Parses a stored prompt record, ignoring corrupt or stale-device values.
 *
 * @param raw Stored meta record value.
 * @param account_id Account id.
 * @param device_id Current device id.
 * @returns Parsed record, or a fresh record.
 */
function parse_push_prompt_record(
  raw: string | undefined,
  account_id: number,
  device_id: string
): push_prompt_record {
  if (!raw) return empty_push_prompt_record(account_id, device_id);
  try {
    const parsed = JSON.parse(raw) as Partial<push_prompt_record>;
    if (
      parsed.account_id !== account_id ||
      parsed.device_id !== device_id ||
      typeof parsed.auto_prompt_shown_at_ms !== 'number' ||
      typeof parsed.dismissed_at_ms !== 'number' ||
      typeof parsed.opt_out_at_ms !== 'number' ||
      typeof parsed.updated_at_ms !== 'number'
    ) {
      return empty_push_prompt_record(account_id, device_id);
    }
    return {
      account_id,
      device_id,
      auto_prompt_shown_at_ms: parsed.auto_prompt_shown_at_ms,
      dismissed_at_ms: parsed.dismissed_at_ms,
      opt_out_at_ms: parsed.opt_out_at_ms,
      updated_at_ms: parsed.updated_at_ms
    };
  } catch {
    return empty_push_prompt_record(account_id, device_id);
  }
}

/**
 * Reads the local prompt/opt-out record for this account/device.
 *
 * @param account_id Account id.
 * @param device_id Current device id.
 * @returns Prompt record (zeroed when absent).
 */
export async function get_push_prompt_record(
  account_id: number,
  device_id: string
): Promise<push_prompt_record> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_META_STORE, 'readonly');
  const done = transaction_done(transaction);
  const request = transaction
    .objectStore(PUSH_META_STORE)
    .get(push_prompt_meta_key(account_id));
  const [record] = await Promise.all([
    request_to_promise(request) as Promise<push_meta_record | undefined>,
    done
  ]);
  return parse_push_prompt_record(record?.value, account_id, device_id);
}

/**
 * Writes a prompt/opt-out record.
 *
 * @param record Updated prompt record.
 */
async function write_push_prompt_record(
  record: push_prompt_record
): Promise<void> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_META_STORE, 'readwrite');
  const done = transaction_done(transaction);
  const updated: push_prompt_record = {
    ...record,
    updated_at_ms: Date.now()
  };
  transaction.objectStore(PUSH_META_STORE).put({
    key: push_prompt_meta_key(record.account_id),
    value: JSON.stringify(updated)
  } satisfies push_meta_record);
  await done;
}

/**
 * Atomically claims the one-time automatic prompt. Returns true only for the
 * first caller (across tabs) when no prompt/dismissal/opt-out exists yet.
 *
 * @param account_id Account id.
 * @param device_id Current device id.
 * @returns True when the automatic prompt should open.
 */
export async function claim_push_auto_prompt(
  account_id: number,
  device_id: string
): Promise<boolean> {
  const database = await open_push_state_db();
  const transaction = database.transaction(PUSH_META_STORE, 'readwrite');
  const done = transaction_done(transaction);
  const store = transaction.objectStore(PUSH_META_STORE);
  const key = push_prompt_meta_key(account_id);
  let existing: push_meta_record | undefined;
  try {
    existing = (await request_to_promise(
      store.get(key)
    )) as push_meta_record | undefined;
  } catch (error) {
    await done.catch(() => {});
    throw error;
  }
  const record = parse_push_prompt_record(existing?.value, account_id, device_id);
  if (
    record.auto_prompt_shown_at_ms > 0 ||
    record.dismissed_at_ms > 0 ||
    record.opt_out_at_ms > 0
  ) {
    await done;
    return false;
  }
  const now = Date.now();
  record.auto_prompt_shown_at_ms = now;
  record.updated_at_ms = now;
  store.put({
    key,
    value: JSON.stringify(record)
  } satisfies push_meta_record);
  await done;
  return true;
}

/**
 * Records that the user dismissed the notification prompt ("Not now").
 *
 * @param account_id Account id.
 * @param device_id Current device id.
 */
export async function mark_push_prompt_dismissed(
  account_id: number,
  device_id: string
): Promise<void> {
  const record = await get_push_prompt_record(account_id, device_id);
  record.dismissed_at_ms = Date.now();
  await write_push_prompt_record(record);
}

/**
 * Records an explicit opt-out (Settings Disable) for this account/device.
 *
 * @param account_id Account id.
 * @param device_id Current device id.
 */
export async function mark_push_opt_out(
  account_id: number,
  device_id: string
): Promise<void> {
  const record = await get_push_prompt_record(account_id, device_id);
  record.opt_out_at_ms = Date.now();
  await write_push_prompt_record(record);
}

/**
 * Clears an explicit opt-out after a successful manual/prompt Enable.
 *
 * @param account_id Account id.
 * @param device_id Current device id.
 */
export async function clear_push_opt_out(
  account_id: number,
  device_id: string
): Promise<void> {
  const record = await get_push_prompt_record(account_id, device_id);
  if (record.opt_out_at_ms === 0) return;
  record.opt_out_at_ms = 0;
  await write_push_prompt_record(record);
}
