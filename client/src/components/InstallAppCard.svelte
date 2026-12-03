<script lang="ts">
  /**
   * Shared PWA install guidance.
   *
   * The Hub variant is a dismissable, device-local card shown only when
   * installation is actionable. The Settings variant is permanent and always
   * renders the current install status or instructions.
   */
  import { onDestroy, onMount } from 'svelte';
  import { loadTexts } from '../lib/text';
  import {
    dismiss_pwa_install,
    prompt_pwa_install,
    pwa_install
  } from '../lib/pwa';

  interface Props {
    variant: 'hub' | 'settings';
  }

  let { variant }: Props = $props();

  const TEXT_IDS: string[] = [
    'ui_pwa_install_title',
    'ui_pwa_install_body',
    'ui_pwa_install_ios_body',
    'ui_pwa_install_browser_body',
    'ui_pwa_install_installed',
    'ui_pwa_install_button',
    'ui_pwa_install_dismiss',
    'ui_pwa_install_settings_note'
  ];

  let texts = $state<Record<string, string>>({});
  let loaded = $state(false);
  let busy = $state(false);
  let mounted = $state(false);

  let install_state = $derived($pwa_install);
  let show_hub_card = $derived(
    variant === 'hub' &&
      !install_state.dismissed &&
      !install_state.is_standalone &&
      (install_state.can_prompt || install_state.is_ios)
  );
  let show_settings_card = $derived(variant === 'settings');
  let show_install_button = $derived(
    install_state.can_prompt && !install_state.is_standalone
  );
  let body_text_id = $derived(
    install_state.is_standalone
      ? 'ui_pwa_install_installed'
      : install_state.can_prompt
        ? 'ui_pwa_install_body'
        : install_state.is_ios
          ? 'ui_pwa_install_ios_body'
          : 'ui_pwa_install_browser_body'
  );

  /**
   * Returns one loaded text value.
   *
   * @param id Text id.
   * @returns Localized text, or an empty string while loading.
   */
  function t(id: string): string {
    return texts[id] ?? '';
  }

  /**
   * Loads the install card's text set.
   */
  async function load_panel_texts(): Promise<void> {
    try {
      const loaded_texts = await loadTexts(TEXT_IDS);
      if (mounted) {
        texts = loaded_texts;
        loaded = true;
      }
    } catch {
      if (mounted) loaded = false;
    }
  }

  /**
   * Opens the browser install prompt, guarding against repeated clicks.
   */
  async function install(): Promise<void> {
    if (busy) return;
    busy = true;
    try {
      await prompt_pwa_install();
    } finally {
      if (mounted) busy = false;
    }
  }

  /**
   * Permanently dismisses the Hub card on this browser profile.
   */
  function dismiss(): void {
    dismiss_pwa_install();
  }

  onMount(() => {
    mounted = true;
    void load_panel_texts();
  });

  onDestroy(() => {
    mounted = false;
  });
</script>

{#if loaded}
  {#if show_hub_card}
    <div class="alert alert-secondary d-flex align-items-start gap-3 mb-4" role="status">
      <div class="flex-grow-1">
        <div class="fw-semibold">{t('ui_pwa_install_title')}</div>
        <div class="small mt-1">{t(body_text_id)}</div>
        {#if show_install_button}
          <button
            type="button"
            class="btn btn-sm btn-primary mt-2"
            onclick={install}
            disabled={busy}
          >
            {t('ui_pwa_install_button')}
          </button>
        {/if}
      </div>
      <button
        type="button"
        class="btn-close flex-shrink-0"
        aria-label={t('ui_pwa_install_dismiss')}
        onclick={dismiss}
      ></button>
    </div>
  {:else if show_settings_card}
    <div class="card mb-3">
      <div class="card-body">
        <h3 class="h5">{t('ui_pwa_install_title')}</h3>
        <p class="text-secondary small">{t('ui_pwa_install_settings_note')}</p>
        <p class="small mb-3">{t(body_text_id)}</p>
        {#if show_install_button}
          <button
            type="button"
            class="btn btn-sm btn-primary"
            onclick={install}
            disabled={busy}
          >
            {t('ui_pwa_install_button')}
          </button>
        {/if}
      </div>
    </div>
  {/if}
{/if}
