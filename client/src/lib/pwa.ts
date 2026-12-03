/**
 * Device-local PWA installation state and actions.
 *
 * This module does not talk to the API or database. Installation dismissal is
 * a per-browser preference in localStorage; Settings always keeps its own
 * instruction card regardless of the Hub dismissal.
 */

import { writable, type Writable } from 'svelte/store';

export type pwa_install_mode =
  | 'installed'
  | 'prompt'
  | 'ios_manual'
  | 'browser_manual';

export interface pwa_install_state {
  mode: pwa_install_mode;
  can_prompt: boolean;
  is_ios: boolean;
  is_standalone: boolean;
  dismissed: boolean;
}

/** Chromium's deferred install prompt event, absent from the DOM typings. */
interface before_install_prompt_event extends Event {
  readonly platforms: string[];
  readonly userChoice: Promise<{
    outcome: 'accepted' | 'dismissed';
    platform: string;
  }>;
  prompt(): Promise<void>;
}

/** iOS Safari exposes this non-standard property in standalone mode. */
interface standalone_navigator extends Navigator {
  standalone?: boolean;
}

const INSTALL_DISMISSED_KEY = 'ravenest.pwa.install.dismissed.v1';
const STANDALONE_MEDIA_QUERY = '(display-mode: standalone)';

let deferred_install_prompt: before_install_prompt_event | null = null;
let dismissed_in_memory = false;

export const pwa_install: Writable<pwa_install_state> = writable({
  mode: 'browser_manual',
  can_prompt: false,
  is_ios: false,
  is_standalone: false,
  dismissed: false
});

/**
 * Returns true when this browser window is running as an installed app.
 *
 * @returns True for the standalone display mode or iOS Home Screen launch.
 */
export function is_standalone_display(): boolean {
  if (typeof window === 'undefined') return false;
  const ios_navigator = navigator as standalone_navigator;
  const media_matches =
    typeof window.matchMedia === 'function' &&
    window.matchMedia(STANDALONE_MEDIA_QUERY).matches;
  return media_matches || ios_navigator.standalone === true;
}

/**
 * Returns true for iPhone, iPad, and iPod, including desktop-mode iPadOS.
 *
 * @returns True on an Apple mobile device.
 */
export function is_ios_device(): boolean {
  if (typeof navigator === 'undefined') return false;
  const user_agent = navigator.userAgent ?? '';
  if (/iPad|iPhone|iPod/.test(user_agent)) return true;
  return navigator.platform === 'MacIntel' && navigator.maxTouchPoints > 1;
}

/**
 * Reads the permanent per-browser Hub dismissal.
 *
 * @returns True when the Hub card has been dismissed on this browser profile.
 */
export function read_install_dismissed(): boolean {
  if (dismissed_in_memory) return true;
  if (typeof window === 'undefined') return false;
  try {
    const stored = window.localStorage.getItem(INSTALL_DISMISSED_KEY);
    dismissed_in_memory = stored === '1';
    return dismissed_in_memory;
  } catch {
    return false;
  }
}

/**
 * Persists the permanent per-browser Hub dismissal.
 *
 * Storage failures are swallowed; the in-memory flag still hides the Hub card
 * for the rest of this page session.
 */
export function write_install_dismissed(): void {
  dismissed_in_memory = true;
  if (typeof window === 'undefined') return;
  try {
    window.localStorage.setItem(INSTALL_DISMISSED_KEY, '1');
  } catch {
    /* The in-memory dismissal still applies for this page session. */
  }
}

/**
 * Builds the derived install state from the browser and dismissal state.
 *
 * @param dismissed Whether the Hub card has been dismissed.
 * @returns The complete install state.
 */
export function derive_install_state(dismissed: boolean): pwa_install_state {
  const is_standalone = is_standalone_display();
  const is_ios = is_ios_device();
  const can_prompt = deferred_install_prompt !== null && !is_standalone;
  let mode: pwa_install_mode;
  if (is_standalone) {
    mode = 'installed';
  } else if (can_prompt) {
    mode = 'prompt';
  } else if (is_ios) {
    mode = 'ios_manual';
  } else {
    mode = 'browser_manual';
  }
  return {
    mode,
    can_prompt,
    is_ios,
    is_standalone,
    dismissed
  };
}

/**
 * Recomputes and publishes the current install state.
 */
export function refresh_pwa_install_state(): void {
  if (typeof window === 'undefined') return;
  pwa_install.set(derive_install_state(read_install_dismissed()));
}

/**
 * Captures Chromium's install prompt so the Hub or Settings can use it later.
 *
 * @param event The `beforeinstallprompt` event.
 */
export function handle_before_install_prompt(event: Event): void {
  const prompt_event = event as before_install_prompt_event;
  if (typeof prompt_event.prompt !== 'function') return;
  event.preventDefault();
  deferred_install_prompt = prompt_event;
  refresh_pwa_install_state();
}

/**
 * Clears the deferred prompt after the browser reports a completed install.
 */
export function handle_app_installed(): void {
  deferred_install_prompt = null;
  refresh_pwa_install_state();
}

/**
 * Refreshes state after the standalone display-mode media query changes.
 */
export function handle_display_mode_change(): void {
  refresh_pwa_install_state();
}

/**
 * Starts listening for install events and publishes the initial state.
 *
 * @returns A teardown function that removes every listener.
 */
export function initialize_pwa(): () => void {
  if (typeof window === 'undefined') return () => {};
  const on_before_install_prompt = (event: Event): void => {
    handle_before_install_prompt(event);
  };
  const on_app_installed = (): void => {
    handle_app_installed();
  };
  const on_display_mode_change = (): void => {
    handle_display_mode_change();
  };

  window.addEventListener('beforeinstallprompt', on_before_install_prompt);
  window.addEventListener('appinstalled', on_app_installed);

  const media_query =
    typeof window.matchMedia === 'function'
      ? window.matchMedia(STANDALONE_MEDIA_QUERY)
      : null;
  if (media_query) {
    if (typeof media_query.addEventListener === 'function') {
      media_query.addEventListener('change', on_display_mode_change);
    } else {
      media_query.addListener(on_display_mode_change);
    }
  }

  refresh_pwa_install_state();

  return (): void => {
    window.removeEventListener('beforeinstallprompt', on_before_install_prompt);
    window.removeEventListener('appinstalled', on_app_installed);
    if (media_query) {
      if (typeof media_query.removeEventListener === 'function') {
        media_query.removeEventListener('change', on_display_mode_change);
      } else {
        media_query.removeListener(on_display_mode_change);
      }
    }
  };
}

/**
 * Opens Chromium's native install prompt.
 *
 * @returns The browser's choice, or `unavailable` when no prompt is pending.
 */
export async function prompt_pwa_install(): Promise<
  'accepted' | 'dismissed' | 'unavailable'
> {
  const prompt_event = deferred_install_prompt;
  if (!prompt_event || is_standalone_display()) return 'unavailable';
  deferred_install_prompt = null;
  try {
    await prompt_event.prompt();
    const choice = await prompt_event.userChoice;
    return choice.outcome;
  } catch {
    return 'unavailable';
  } finally {
    refresh_pwa_install_state();
  }
}

/**
 * Permanently dismisses the Hub install card on this browser profile.
 */
export function dismiss_pwa_install(): void {
  write_install_dismissed();
  refresh_pwa_install_state();
}
