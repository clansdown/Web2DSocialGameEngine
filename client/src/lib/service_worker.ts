/**
 * Shared service-worker registration for the app shell.
 *
 * The worker at `/sw.js` is push-focused; it does not cache or intercept API
 * traffic. Startup registration is independent of notification permission.
 */

/**
 * Returns whether this browser exposes the Service Worker API.
 *
 * @returns True when service workers can be used.
 */
export function is_service_worker_supported(): boolean {
  return typeof navigator !== 'undefined' && 'serviceWorker' in navigator;
}

/**
 * Returns the existing app-scoped service-worker registration without
 * creating one.
 *
 * @returns The registration, or null when absent or unsupported.
 */
export async function get_app_service_worker_registration(): Promise<ServiceWorkerRegistration | null> {
  if (!is_service_worker_supported()) return null;
  return (await navigator.serviceWorker.getRegistration('/')) ?? null;
}

/**
 * Registers the app service worker if no registration exists.
 *
 * Registration never prompts for notification permission. Callers that need a
 * subscription must use the explicit push-enable flow.
 *
 * @returns The registration, or null when unsupported.
 */
export async function register_app_service_worker(): Promise<ServiceWorkerRegistration | null> {
  if (!is_service_worker_supported()) return null;
  const existing = await get_app_service_worker_registration();
  if (existing) return existing;
  return navigator.serviceWorker.register('/sw.js', { scope: '/' });
}
