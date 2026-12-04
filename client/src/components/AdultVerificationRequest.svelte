<script lang="ts">
  /**
   * Reusable 18+ verification request form.
   *
   * Creates a private account-category support ticket with a required note. The
   * account must already exist; a character id is optional because the request
   * is account-level and may be sent before the first character is created.
   *
   * The caller decides what happens after success. Profile navigates to the
   * ticket thread; character creation leaves the component's inline success
   * message visible so the player can finish setting up.
   *
   * @param character_id - Optional current character id
   * @param on_requested - Optional callback with the created ticket id
   */
  import { onMount } from 'svelte';
  import { loadTexts } from '../lib/text';
  import { createSupportTicketRequest } from '../support/support_api';

  interface Props {
    character_id?: number;
    on_requested?: (ticket_id: string) => void;
  }

  let { character_id = 0, on_requested }: Props = $props();

  const TEXT_IDS: string[] = [
    'ui_profile_adult_status_title',
    'ui_profile_adult_status_body',
    'ui_profile_adult_status_note',
    'ui_profile_adult_status_note_placeholder',
    'ui_profile_adult_status_note_required',
    'ui_profile_adult_status_request',
    'ui_profile_adult_status_help',
    'ui_profile_adult_status_subject',
    'ui_profile_adult_status_message',
    'ui_profile_adult_status_sent',
    'ui_support_locked',
    'ui_auth_server_unavailable'
  ];

  let texts = $state<Record<string, string>>({});
  let note = $state('');
  let error = $state('');
  let submitting = $state(false);
  let sent = $state(false);

  function t(id: string): string {
    return texts[id] ?? '';
  }

  onMount(async () => {
    try {
      texts = await loadTexts(TEXT_IDS);
    } catch {
      texts = {};
    }
  });

  async function request_verification(): Promise<void> {
    const trimmed = note.trim();
    if (!trimmed) {
      error = t('ui_profile_adult_status_note_required');
      return;
    }

    submitting = true;
    error = '';
    try {
      const result = await createSupportTicketRequest(
        t('ui_profile_adult_status_subject'),
        `${t('ui_profile_adult_status_message')}\n\n${trimmed}`,
        'account',
        character_id > 0 ? character_id : undefined
      );
      sent = true;
      note = '';
      on_requested?.(result.ticket.id);
    } catch (e) {
      const message = e instanceof Error ? e.message : String(e);
      if (message === 'support_locked') {
        error = t('ui_support_locked');
      } else if (message === 'refresh_unavailable') {
        error = t('ui_auth_server_unavailable');
      } else {
        error = message;
      }
    } finally {
      submitting = false;
    }
  }
</script>

<h5>{t('ui_profile_adult_status_title')}</h5>
<p class="text-muted small">{t('ui_profile_adult_status_body')}</p>

{#if sent}
  <div class="alert alert-success small py-2">{t('ui_profile_adult_status_sent')}</div>
{:else}
  <label class="form-label small" for="adult-status-note">
    {t('ui_profile_adult_status_note')}
  </label>
  <textarea
    id="adult-status-note"
    class="form-control form-control-sm"
    rows="4"
    bind:value={note}
    placeholder={t('ui_profile_adult_status_note_placeholder')}
    oninput={() => { error = ''; }}
    disabled={submitting}
    required
  ></textarea>

  {#if error}
    <div class="alert alert-danger small py-1 mt-2">{error}</div>
  {/if}

  <div class="d-flex align-items-center gap-3 flex-wrap mt-3">
    <button
      class="btn btn-outline-primary btn-sm"
      disabled={submitting || !note.trim()}
      onclick={request_verification}
    >
      {t('ui_profile_adult_status_request')}
    </button>
  </div>
  <p class="text-muted small mt-2 mb-0">{t('ui_profile_adult_status_help')}</p>
{/if}
