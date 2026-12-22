<script lang="ts">
  /**
   * Account settings panel. Owns the device-level Web Push subscription and
   * this device's push preferences (master character toggle, chat eligibility,
   * message preview, and notification kinds).
   *
   * Device subscription state and preferences are scoped to this browser
   * profile; another device has independent settings. The panel never prompts
   * for permission on mount; only an explicit Enable click requests permission.
   *
   * @param onBack - Returns to the hub
   */
  import { onMount, onDestroy } from 'svelte';
  import { currentCharacter, user } from '../lib/stores';
  import { loadTexts } from '../lib/text';
  import {
    getPushConfigRequest,
    getPushPreferencesRequest,
    setPushPreferencesRequest
  } from '../chat/chat_api';
  import {
    get_push_status,
    enable_push,
    disable_push,
    type push_device_status
  } from '../chat/push';
  import type {
    notification_preference,
    push_config,
    push_preferences,
    push_preferences_patch
  } from '../chat/chat_protocol';
  import { clear_hub_attention } from '../lib/hub_attention';
  import { get_or_create_push_device_id } from '../chat/push_state';
  import { note_push_settings_changed } from '../chat/push_hub';
  import InstallAppCard from './InstallAppCard.svelte';

  interface Props {
    onBack: () => void;
  }

  let { onBack }: Props = $props();

  const TEXT_IDS: string[] = [
    'ui_settings_back',
    'ui_settings_title',
    'ui_settings_loading',
    'ui_settings_load_error',
    'ui_settings_retry',
    'ui_settings_action_error',
    'ui_settings_chat_note',
    'ui_settings_device_title',
    'ui_settings_device_note',
    'ui_settings_device_enable',
    'ui_settings_device_disable',
    'ui_settings_device_refresh',
    'ui_settings_device_status_unsupported',
    'ui_settings_device_status_denied',
    'ui_settings_device_status_unsubscribed',
    'ui_settings_device_status_subscribed',
    'ui_settings_device_status_unavailable',
    'ui_settings_device_status_needs_attention',
    'ui_settings_device_status_not_registered',
    'ui_settings_device_denied_help',
    'ui_settings_device_attention_help',
    'ui_settings_character_title',
    'ui_settings_account_notify_title',
    'ui_settings_account_notify_note',
    'ui_settings_pref_push_enabled',
    'ui_settings_pref_dm_from_friends',
    'ui_settings_pref_group_mentions',
    'ui_settings_pref_include_body',
    'ui_settings_pref_include_body_help',
    'ui_settings_pref_note'
  ];

  let texts = $state<Record<string, string>>({});
  let loading = $state(true);
  let load_error = $state('');
  let action_error = $state('');
  let push_config_value = $state<push_config | null>(null);
  let device_id = $state('');
  let device_status = $state<push_device_status | null>(null);
  let prefs = $state<push_preferences | null>(null);
  let saving_field = $state('');
  let device_busy = $state(false);
  let mounted = $state(false);

  let character_id = $derived($currentCharacter?.id ?? 0);
  let account_id = $derived($user?.id ?? 0);
  type scalar_preference_field =
    | 'push_enabled'
    | 'dm_from_friends'
    | 'group_mentions'
    | 'include_body';

  /**
   * Returns a localized text value.
   *
   * @param id - Text id
   * @returns Localized text, or an empty string while loading
   */
  function t(id: string): string {
    return texts[id] ?? '';
  }

  /**
   * Loads texts, then server push config, preferences, and browser status.
   */
  async function load_panel(): Promise<void> {
    loading = true;
    load_error = '';
    try {
      texts = await loadTexts(TEXT_IDS);
    } catch (error) {
      if (mounted) {
        load_error = error instanceof Error ? error.message : String(error);
        loading = false;
      }
      return;
    }
    await load_settings();
  }

  /**
   * Loads server push config, preferences, and browser device status.
   */
  async function load_settings(): Promise<void> {
    loading = true;
    load_error = '';
    action_error = '';

    if (!account_id || !character_id) {
      loading = false;
      load_error = 'character_required';
      return;
    }

    try {
      const current_device_id = await get_or_create_push_device_id();
      const [config, preferences] = await Promise.all([
        getPushConfigRequest(character_id),
        getPushPreferencesRequest(character_id, current_device_id)
      ]);
      const status = await get_push_status(account_id, character_id, config);
      const notification_labels = await loadTexts(
        preferences.notification_types.map((entry) => entry.label_text_id)
      );
      if (!mounted) return;
      push_config_value = config;
      device_id = current_device_id;
      prefs = preferences;
      texts = { ...texts, ...notification_labels };
      device_status = status;
      if (!status.needs_attention) {
        clear_hub_attention('settings');
      }
    } catch (error) {
      if (mounted) {
        load_error = error instanceof Error ? error.message : String(error);
      }
    } finally {
      if (mounted) loading = false;
    }
  }

  /**
   * Persists one preference with an optimistic update and rollback on failure.
   *
   * @param field - Preference field
   * @param value - New boolean value
   */
  async function update_preference(
    field: scalar_preference_field,
    value: boolean
  ): Promise<void> {
    if (!prefs || !device_id || saving_field !== '') return;
    const previous = prefs;
    prefs = { ...prefs, [field]: value };
    saving_field = field;
    action_error = '';

    const patch: push_preferences_patch = {};
    patch[field] = value;
    try {
      const saved = await setPushPreferencesRequest(
        character_id,
        device_id,
        patch
      );
      if (mounted) prefs = saved;
      note_push_settings_changed(account_id, character_id);
    } catch (error) {
      if (mounted) {
        prefs = previous;
        action_error = error instanceof Error ? error.message : String(error);
      }
    } finally {
      if (mounted) saving_field = '';
    }
  }

  /**
   * Persists one device-scoped notification-kind toggle.
   *
   * @param entry - Current notification preference entry
   * @param value - New boolean value
   */
  async function update_notification_type(
    entry: notification_preference,
    value: boolean
  ): Promise<void> {
    if (!prefs || !device_id || saving_field !== '') return;
    const previous = prefs;
    prefs = {
      ...prefs,
      notification_types: prefs.notification_types.map((item) =>
        item.kind === entry.kind ? { ...item, enabled: value } : item
      )
    };
    saving_field = `notification:${entry.kind}`;
    action_error = '';

    try {
      const saved = await setPushPreferencesRequest(character_id, device_id, {
        notification_types: { [entry.kind]: value }
      });
      if (mounted) prefs = saved;
      note_push_settings_changed(account_id, character_id);
    } catch (error) {
      if (mounted) {
        prefs = previous;
        action_error = error instanceof Error ? error.message : String(error);
      }
    } finally {
      if (mounted) saving_field = '';
    }
  }

  /**
   * Enables or refreshes push on this device. The config is already loaded, so
   * the permission prompt happens before any network or service-worker await.
   *
   * @param send_test True for first-time Enable; false for Refresh.
   */
  async function enable_device(send_test: boolean): Promise<void> {
    const config = push_config_value;
    if (
      device_busy ||
      !device_id ||
      config === null ||
      !config.enabled ||
      !config.public_key
    ) {
      return;
    }
    device_busy = true;
    action_error = '';
    try {
      const status = await enable_push(
        account_id,
        character_id,
        device_id,
        config,
        { send_test }
      );
      if (mounted) device_status = status;
      note_push_settings_changed(account_id, character_id);
    } catch (error) {
      if (mounted) {
        action_error = error instanceof Error ? error.message : String(error);
      }
    } finally {
      if (mounted) device_busy = false;
    }
  }

  /**
   * Disables push on this device and removes the server endpoint.
   */
  async function disable_device(): Promise<void> {
    if (device_busy || !device_id) return;
    device_busy = true;
    action_error = '';
    try {
      const status = await disable_push(
        account_id,
        character_id,
        device_id,
        push_config_value ?? undefined
      );
      if (mounted) device_status = status;
      note_push_settings_changed(account_id, character_id);
    } catch (error) {
      if (mounted) {
        action_error = error instanceof Error ? error.message : String(error);
        try {
          device_status = await get_push_status(account_id, character_id);
        } catch {
          /* keep the last known device status */
        }
      }
    } finally {
      if (mounted) device_busy = false;
    }
  }

  /**
   * Returns the text id for the current device state.
   *
   * @returns Text id
   */
  function device_status_text_id(): string {
    switch (device_status?.state) {
      case 'unsupported':
        return 'ui_settings_device_status_unsupported';
      case 'denied':
        return 'ui_settings_device_status_denied';
      case 'unavailable':
        return 'ui_settings_device_status_unavailable';
      default:
        break;
    }
    if (device_status?.needs_attention) {
      return 'ui_settings_device_status_needs_attention';
    }
    if (device_status && !device_status.account_registered) {
      return 'ui_settings_device_status_not_registered';
    }
    return device_status?.state === 'subscribed'
      ? 'ui_settings_device_status_subscribed'
      : 'ui_settings_device_status_unsubscribed';
  }

  /**
   * Returns whether the Enable button should be shown and active.
   *
   * @returns True when the browser can prompt and server push is configured
   */
  function can_enable_device(): boolean {
    const status = device_status;
    const config = push_config_value;
    return !device_busy &&
      status !== null &&
      status.state === 'unsubscribed' &&
      status.permission !== 'denied' &&
      config !== null &&
      config.enabled &&
      config.public_key.length > 0;
  }

  /**
   * Returns whether the Disable button should be shown and active.
   *
   * @returns True when a browser subscription exists
   */
  function can_disable_device(): boolean {
    const status = device_status;
    return !device_busy && status !== null && status.subscribed;
  }

  /**
   * Returns whether the device already has a subscription that can be
   * re-registered with the server. This repairs the case where the browser
   * subscription succeeded but the server POST failed, or the browser was
   * previously used by another account.
   *
   * @returns True when permission is granted, a subscription exists, and
   *   server push is configured
   */
  function can_refresh_device(): boolean {
    const status = device_status;
    const config = push_config_value;
    return !device_busy &&
      status !== null &&
      status.subscribed &&
      status.permission === 'granted' &&
      config !== null &&
      config.enabled &&
      config.public_key.length > 0;
  }

  onMount(() => {
    mounted = true;
    void load_panel();
  });

  onDestroy(() => {
    mounted = false;
  });
</script>

<div class="container py-4">
  <div class="d-flex align-items-center gap-2 mb-3">
    <button class="btn btn-sm btn-outline-secondary" onclick={onBack}>
      &larr; {t('ui_settings_back')}
    </button>
    <h2 class="h4 mb-0">{t('ui_settings_title')}</h2>
  </div>

  {#if loading}
    <div class="d-flex align-items-center gap-2 text-secondary">
      <span class="spinner-border spinner-border-sm" role="status" aria-hidden="true"></span>
      <span>{t('ui_settings_loading')}</span>
    </div>
  {:else if load_error}
    <div class="alert alert-warning">
      <div>{t('ui_settings_load_error')}</div>
      <div class="small mt-1"><code>{load_error}</code></div>
      <button class="btn btn-sm btn-outline-secondary mt-2" onclick={load_panel}>
        {t('ui_settings_retry')}
      </button>
    </div>
  {:else}
    {#if action_error}
      <div class="alert alert-warning" role="alert">
        <div>{t('ui_settings_action_error')}</div>
        <div class="small mt-1"><code>{action_error}</code></div>
      </div>
    {/if}

    <InstallAppCard variant="settings" />

    <div class="row g-3">
      <div class="col-lg-6">
        <div class="card h-100">
          <div class="card-body">
            <h3 class="h5">{t('ui_settings_device_title')}</h3>
            <p class="text-secondary small">{t('ui_settings_device_note')}</p>

            <div class="alert alert-secondary py-2" aria-live="polite">
              {t(device_status_text_id())}
            </div>

            {#if device_status?.state === 'denied'}
              <p class="small text-secondary">{t('ui_settings_device_denied_help')}</p>
            {/if}
            {#if device_status?.needs_attention}
              <p class="small text-secondary">{t('ui_settings_device_attention_help')}</p>
            {/if}

            <div class="d-flex flex-wrap gap-2">
              {#if can_enable_device()}
                <button class="btn btn-sm btn-primary" onclick={() => enable_device(true)} disabled={device_busy}>
                  {t('ui_settings_device_enable')}
                </button>
              {/if}
              {#if can_refresh_device()}
                <button class="btn btn-sm btn-outline-primary" onclick={() => enable_device(false)} disabled={device_busy}>
                  {t('ui_settings_device_refresh')}
                </button>
              {/if}
              {#if can_disable_device()}
                <button class="btn btn-sm btn-outline-secondary" onclick={disable_device} disabled={device_busy}>
                  {t('ui_settings_device_disable')}
                </button>
              {/if}
            </div>
          </div>
        </div>
      </div>

      <div class="col-lg-6">
        <div class="card h-100">
          <div class="card-body">
            <h3 class="h5">{t('ui_settings_character_title')}</h3>
            <p class="text-secondary small">{t('ui_settings_pref_note')}</p>

            {#if prefs}
              <div class="form-check form-switch mb-2">
                <input
                  class="form-check-input"
                  type="checkbox"
                  id="push-enabled"
                  checked={prefs.push_enabled}
                  disabled={saving_field !== ''}
                  onchange={(event) => update_preference('push_enabled', event.currentTarget.checked)}
                />
                <label class="form-check-label" for="push-enabled">
                  {t('ui_settings_pref_push_enabled')}
                </label>
              </div>

              <div class="form-check form-switch mb-2">
                <input
                  class="form-check-input"
                  type="checkbox"
                  id="push-dm-from-friends"
                  checked={prefs.dm_from_friends}
                  disabled={saving_field !== ''}
                  onchange={(event) => update_preference('dm_from_friends', event.currentTarget.checked)}
                />
                <label class="form-check-label" for="push-dm-from-friends">
                  {t('ui_settings_pref_dm_from_friends')}
                </label>
              </div>

              <div class="form-check form-switch mb-2">
                <input
                  class="form-check-input"
                  type="checkbox"
                  id="push-group-mentions"
                  checked={prefs.group_mentions}
                  disabled={saving_field !== ''}
                  onchange={(event) => update_preference('group_mentions', event.currentTarget.checked)}
                />
                <label class="form-check-label" for="push-group-mentions">
                  {t('ui_settings_pref_group_mentions')}
                </label>
              </div>

              <div class="form-check form-switch mb-2">
                <input
                  class="form-check-input"
                  type="checkbox"
                  id="push-include-body"
                  checked={prefs.include_body}
                  disabled={saving_field !== ''}
                  onchange={(event) => update_preference('include_body', event.currentTarget.checked)}
                />
                <label class="form-check-label" for="push-include-body">
                  {t('ui_settings_pref_include_body')}
                </label>
                <div class="form-text">{t('ui_settings_pref_include_body_help')}</div>
              </div>
            {/if}

            <p class="text-secondary small mb-0 mt-3">{t('ui_settings_chat_note')}</p>
          </div>
        </div>
      </div>

      <div class="row g-3 mt-1">
        <div class="col-12">
          <div class="card">
            <div class="card-body">
              <h3 class="h5">{t('ui_settings_account_notify_title')}</h3>
              <p class="text-secondary small">{t('ui_settings_account_notify_note')}</p>

              {#if prefs}
                {#each prefs.notification_types as entry (entry.kind)}
                  <div class="form-check form-switch mb-2">
                    <input
                      class="form-check-input"
                      type="checkbox"
                      id={`push-notification-${entry.kind}`}
                      checked={entry.enabled}
                      disabled={saving_field !== ''}
                      onchange={(event) => update_notification_type(entry, event.currentTarget.checked)}
                    />
                    <label class="form-check-label" for={`push-notification-${entry.kind}`}>
                      {t(entry.label_text_id)}
                    </label>
                  </div>
                {/each}
              {/if}
            </div>
          </div>
        </div>
      </div>
    </div>
  {/if}
</div>
