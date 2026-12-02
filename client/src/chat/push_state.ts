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
  key: typeof PUSH_META_VAPID_PUBLIC_KEY;
  value: string;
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
