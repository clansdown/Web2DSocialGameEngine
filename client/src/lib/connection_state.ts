import { writable } from 'svelte/store';

/**
 * Transport state for authenticated requests.
 *
 * `refreshing` and `reconnecting` are deliberately feature-invisible: callers
 * wait for the request instead of receiving an error. The app shows a blocking
 * reconnect overlay while either state is active.
 */
export type connection_state = 'online' | 'refreshing' | 'reconnecting';

export const connection_state = writable<connection_state>('online');
