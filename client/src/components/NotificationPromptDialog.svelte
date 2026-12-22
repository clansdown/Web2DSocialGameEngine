<script lang="ts">
  /**
   * One-time Hub notification setup dialog. Shown automatically once per
   * account/device when eligible, or manually from the Hub notifications-off
   * icon. Enable requests browser permission inside the click; Not now records
   * a dismissal but keeps the Hub icon available.
   */
  import { onMount } from 'svelte';
  import DialogOverlay from './DialogOverlay.svelte';
  import { currentCharacter, user } from '../lib/stores';
  import { loadTexts } from '../lib/text';
  import {
    dismiss_push_prompt,
    enable_push_from_prompt,
    push_prompt_open
  } from '../chat/push_hub';

  const TEXT_IDS: string[] = [
    'ui_push_prompt_title',
    'ui_push_prompt_body',
    'ui_push_prompt_enable',
    'ui_push_prompt_not_now',
    'ui_push_prompt_error'
  ];

  let texts = $state<Record<string, string>>({});
  let busy = $state(false);
  let error = $state('');
  let enable_button = $state<HTMLButtonElement | undefined>();
  let previous_focus: HTMLElement | null = null;

  let account_id = $derived($user?.id ?? 0);
  let character_id = $derived($currentCharacter?.id ?? 0);
  let visible = $derived(
    $push_prompt_open && account_id > 0 && character_id > 0
  );

  /**
   * Returns a localized text value.
   *
   * @param id Text id.
   * @returns Localized text or empty while loading.
   */
  function t(id: string): string {
    return texts[id] ?? '';
  }

  /**
   * Loads dialog text ids once.
   */
  onMount(() => {
    loadTexts(TEXT_IDS)
      .then((loaded) => {
        texts = loaded;
      })
      .catch(() => {});
  });

  /**
   * Resets transient state, focuses Enable, and remembers the trigger for
   * focus restoration when the dialog opens/closes.
   */
  $effect(() => {
    if (visible) {
      error = '';
      busy = false;
      if (typeof document !== 'undefined' && !previous_focus) {
        previous_focus =
          document.activeElement instanceof HTMLElement
            ? document.activeElement
            : null;
      }
      queueMicrotask(() => enable_button?.focus());
    } else if (previous_focus) {
      const target = previous_focus;
      previous_focus = null;
      queueMicrotask(() => {
        if (target.isConnected) target.focus();
      });
    }
  });

  /**
   * Enables notifications. Calls enable_push_from_prompt synchronously so the
   * browser permission request remains inside the user gesture.
   */
  function enable_clicked(): void {
    if (busy) return;
    busy = true;
    error = '';
    let pending: ReturnType<typeof enable_push_from_prompt>;
    try {
      pending = enable_push_from_prompt(account_id, character_id);
    } catch (caught) {
      busy = false;
      error = t('ui_push_prompt_error');
      console.log('[push] prompt enable failed', caught);
      return;
    }
    pending
      .then(() => {
        busy = false;
      })
      .catch((caught) => {
        busy = false;
        error = t('ui_push_prompt_error');
        console.log('[push] prompt enable failed', caught);
      });
  }

  /**
   * Dismisses the prompt without opting out; the Hub icon remains available.
   */
  function not_now_clicked(): void {
    if (busy) return;
    void dismiss_push_prompt(account_id, character_id).catch(() => {});
  }

  /**
   * Handles Escape while the dialog is open.
   *
   * @param event Keyboard event.
   */
  function on_keydown(event: KeyboardEvent): void {
    if (!visible || event.key !== 'Escape') return;
    event.preventDefault();
    not_now_clicked();
  }
</script>

<svelte:window onkeydown={on_keydown} />

{#if visible}
  <DialogOverlay
    title={t('ui_push_prompt_title')}
    onDismiss={not_now_clicked}
    hideContinue
    scrollable
  >
    <p style="font-size: 1.05rem; line-height: 1.6; font-family: serif;">
      {t('ui_push_prompt_body')}
    </p>

    {#if error}
      <div class="alert alert-danger py-2" role="alert">{error}</div>
    {/if}

    <div class="d-flex flex-wrap justify-content-end gap-2">
      <button
        class="btn btn-outline-secondary"
        onclick={not_now_clicked}
        disabled={busy}
      >
        {t('ui_push_prompt_not_now')}
      </button>
      <button
        class="btn btn-primary"
        bind:this={enable_button}
        onclick={enable_clicked}
        disabled={busy}
      >
        {#if busy}
          <span class="spinner-border spinner-border-sm me-1" role="status" aria-hidden="true"></span>
        {/if}
        {t('ui_push_prompt_enable')}
      </button>
    </div>
  </DialogOverlay>
{/if}
