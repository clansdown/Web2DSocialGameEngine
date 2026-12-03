/* Ravenest app service worker — Web Push display, click routing, subscription
 * rotation capture, and a navigation-only network passthrough.
 *
 * Dedupe is per device: if any client window is focused, the OS notification is
 * suppressed (the open tab will poll the message itself). No server-side
 * activity gate is involved. See the chat design §9.
 *
 * Device-local push state lives in IndexedDB under `ravenest_push`. The page
 * owns account opt-in markers; this worker only stores a subscription created
 * by `pushsubscriptionchange` and notifies clients to reconcile it.
 */

importScripts('/push_sw_logic.js');

const PUSH_STATE_DB_NAME = 'ravenest_push';
const PUSH_STATE_DB_VERSION = 1;
const PUSH_PENDING_STORE = 'pending';
const PUSH_META_STORE = 'meta';
const PUSH_PENDING_ID = 'current';
const PUSH_META_VAPID_PUBLIC_KEY = 'vapid_public_key';

function decode_base64url(value) {
  const padding = '='.repeat((4 - (value.length % 4)) % 4);
  const normalized = (value + padding).replace(/-/g, '+').replace(/_/g, '/');
  const raw = atob(normalized);
  const output = new Uint8Array(raw.length);
  for (let i = 0; i < raw.length; i++) output[i] = raw.charCodeAt(i);
  return output;
}

function open_push_state_db() {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(PUSH_STATE_DB_NAME, PUSH_STATE_DB_VERSION);
    request.onupgradeneeded = () => {
      const database = request.result;
      if (!database.objectStoreNames.contains('accounts')) {
        database.createObjectStore('accounts', { keyPath: 'account_id' });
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
      database.onversionchange = () => database.close();
      resolve(database);
    };
    request.onerror = () => reject(request.error || new Error('push_state_db_error'));
    request.onblocked = () => reject(new Error('push_state_db_blocked'));
  });
}

function get_cached_vapid_public_key() {
  return open_push_state_db().then((database) => new Promise((resolve, reject) => {
    const transaction = database.transaction(PUSH_META_STORE, 'readonly');
    const request = transaction
      .objectStore(PUSH_META_STORE)
      .get(PUSH_META_VAPID_PUBLIC_KEY);
    request.onsuccess = () => {
      transaction.oncomplete = () => {
        database.close();
        resolve(request.result ? request.result.value : null);
      };
    };
    request.onerror = () => {
      database.close();
      reject(request.error || new Error('push_meta_read_error'));
    };
    transaction.onerror = () => {
      database.close();
      reject(transaction.error || new Error('push_meta_tx_error'));
    };
    transaction.onabort = () => {
      database.close();
      reject(transaction.error || new Error('push_meta_tx_abort'));
    };
  }));
}

function put_pending_subscription(pending) {
  return open_push_state_db().then((database) => new Promise((resolve, reject) => {
    const transaction = database.transaction(PUSH_PENDING_STORE, 'readwrite');
    transaction.objectStore(PUSH_PENDING_STORE).put(pending);
    transaction.oncomplete = () => {
      database.close();
      resolve();
    };
    transaction.onerror = () => {
      database.close();
      reject(transaction.error || new Error('push_pending_write_error'));
    };
    transaction.onabort = () => {
      database.close();
      reject(transaction.error || new Error('push_pending_tx_abort'));
    };
  }));
}

function notify_push_subscription_changed() {
  return self.clients
    .matchAll({ type: 'window', includeUncontrolled: true })
    .then((clients) => {
      for (const client of clients) {
        client.postMessage({ type: 'push-subscription-changed' });
      }
    });
}

self.addEventListener('install', (event) => {
  self.skipWaiting();
});

self.addEventListener('activate', (event) => {
  event.waitUntil(self.clients.claim());
});

// Navigation-only passthrough. This worker intentionally has no offline or
// asset cache: the handler exists for legacy Chromium install-prompt
// eligibility and never intercepts API, image, or WebSocket traffic.
self.addEventListener('fetch', (event) => {
  if (event.request.mode === 'navigate') {
    event.respondWith(fetch(event.request));
  }
});

self.addEventListener('push', (event) => {
  let payload = {};
  try {
    payload = event.data ? event.data.json() : {};
  } catch (error) {
    payload = {};
  }

  event.waitUntil((async () => {
    const clients = await self.clients.matchAll({
      type: 'window',
      includeUncontrolled: true
    });
    if (clients.some((client) => client.focused)) return undefined;

    let existing = [];
    if (payload.chat_id && !payload.notification_id &&
        self.registration.getNotifications) {
      try {
        existing = await self.registration.getNotifications({ tag: payload.chat_id });
      } catch (error) {
        existing = [];
      }
    }
    const built = self.RavenestPush.build_notification(payload, existing);
    if (!built.title) {
      console.warn('[push] dropping notification with no title');
      return undefined;
    }
    return self.registration.showNotification(built.title, built.options);
  })());
});

self.addEventListener('pushsubscriptionchange', (event) => {
  event.waitUntil((async () => {
    let subscription = event.newSubscription || null;
    let cached_public_key = null;
    try {
      cached_public_key = await get_cached_vapid_public_key();
    } catch (error) {
      cached_public_key = null;
    }

    if (!subscription && cached_public_key) {
      try {
        subscription = await self.registration.pushManager.subscribe({
          userVisibleOnly: true,
          applicationServerKey: decode_base64url(cached_public_key)
        });
      } catch (error) {
        subscription = null;
      }
    }

    if (subscription) {
      const json = subscription.toJSON();
      const p256dh = json.keys && json.keys.p256dh ? json.keys.p256dh : '';
      const auth = json.keys && json.keys.auth ? json.keys.auth : '';
      if (json.endpoint && p256dh && auth) {
        try {
          await put_pending_subscription({
            id: PUSH_PENDING_ID,
            endpoint: json.endpoint,
            p256dh,
            auth,
            public_key: cached_public_key || '',
            created_at_ms: Date.now()
          });
        } catch (error) {
          /* The page sync will fall back to the current browser subscription. */
        }
      }
    }

    await notify_push_subscription_changed();
  })());
});

self.addEventListener('notificationclick', (event) => {
  event.notification.close();
  const target = (event.notification.data && event.notification.data.url) || '/#/';
  event.waitUntil((async () => {
    const clients = await self.clients.matchAll({
      type: 'window',
      includeUncontrolled: true
    });
    for (const client of clients) {
      if ('focus' in client) {
        try {
          const navigated = await client.navigate(target);
          if (navigated) return await navigated.focus();
        } catch (error) {
          /* Fall through to focusing the existing client. */
        }
        return client.focus();
      }
    }
    return self.clients.openWindow(target);
  })());
});
