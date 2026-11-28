<script lang="ts">
  /**
   * Unobtrusive control at the bottom of the intro campaign page that lets the
   * player switch to the sibling campaign during `initial_mission`.
   *
   * The server owns the policy: whether switching is allowed, whether progress
   * is preserved or cleared, and whether the switch is repeatable. A successful
   * switch discards any active session without recording a loss.
   */
  import DialogOverlay from '../components/DialogOverlay.svelte';
  import { currentCharacter, playerGameState, language } from '../lib/stores';
  import { loadTexts } from '../lib/text';
  import { switchInitialCampaignRequest } from '../lib/api';
  import { fetchPlayerState } from '../lib/game_state';

  let showConfirm = $state(false);
  let switching = $state(false);
  let error = $state<string | null>(null);
  let texts = $state<Record<string, string>>({});
  let targetLabel = $state('');

  const BASE_TEXT_IDS: string[] = [
    'ui_campaign_switch_button',
    'ui_campaign_switch_title',
    'ui_campaign_switch_body_switch',
    'ui_campaign_switch_body_abandon',
    'ui_campaign_switch_confirm',
    'ui_campaign_switch_confirm_abandon',
    'ui_campaign_switch_in_progress',
    'ui_campaign_switch_error',
    'ui_cancel'
  ];

  let campaignSwitch = $derived($playerGameState?.campaign_switch ?? null);
  let targetArchetype = $derived(campaignSwitch?.target_archetype ?? null);
  let canSwitch = $derived(
    Boolean($currentCharacter && campaignSwitch?.can_switch && targetArchetype)
  );
  let mode = $derived(campaignSwitch?.mode ?? 'switch');
  let targetTitleId = $derived(
    targetArchetype === 'wolf_warden'
      ? 'ui_minigame_tower_defense_title'
      : 'ui_minigame_weeding_title'
  );
  let bodyTextId = $derived(
    mode === 'abandon'
      ? 'ui_campaign_switch_body_abandon'
      : 'ui_campaign_switch_body_switch'
  );
  let bodyText = $derived(
    (texts[bodyTextId] ?? '').split('{target}').join(targetLabel)
  );
  let confirmLabel = $derived(
    (mode === 'abandon'
      ? texts['ui_campaign_switch_confirm_abandon']
      : texts['ui_campaign_switch_confirm']) ?? ''
  );

  $effect(() => {
    $language;
    $currentCharacter;
    loadTexts([...BASE_TEXT_IDS, targetTitleId])
      .then((loaded: Record<string, string>) => {
        texts = loaded;
        targetLabel = loaded[targetTitleId] ?? '';
      })
      .catch(() => {
        texts = {};
        targetLabel = '';
      });
  });

  function openConfirm(): void {
    error = null;
    showConfirm = true;
  }

  function closeConfirm(): void {
    if (switching) return;
    showConfirm = false;
    error = null;
  }

  async function confirmSwitch(): Promise<void> {
    const character = $currentCharacter;
    if (!character || !targetArchetype || switching) return;

    switching = true;
    error = null;
    try {
      const result = await switchInitialCampaignRequest(character.id, targetArchetype);
      currentCharacter.update((current) =>
        current ? { ...current, archetype: result.archetype } : current
      );
      showConfirm = false;
      // The character update already triggers App's state refresh. Await one
      // explicit refresh so the control can hide immediately when a one-shot
      // switch is exhausted; a failure here must not mask a successful switch.
      await fetchPlayerState(character.id).catch(() => {});
    } catch {
      error = texts['ui_campaign_switch_error'] ?? '';
    } finally {
      switching = false;
    }
  }
</script>

{#if canSwitch}
  <div class="mx-auto mt-4 text-center" style="max-width: 800px;">
    <button class="btn btn-link btn-sm text-muted" onclick={openConfirm}>
      {texts['ui_campaign_switch_button'] ?? ''}
    </button>
  </div>
{/if}

{#if showConfirm}
  <DialogOverlay
    title={texts['ui_campaign_switch_title'] ?? ''}
    onDismiss={closeConfirm}
    scrollable
    hideContinue
  >
    <p style="font-size: 1.05rem; line-height: 1.6; font-family: serif;">
      {bodyText}
    </p>

    {#if error}
      <div class="alert alert-danger py-2">{error}</div>
    {/if}

    <div class="d-flex justify-content-end gap-2">
      <button
        class="btn btn-outline-secondary"
        onclick={closeConfirm}
        disabled={switching}
      >
        {texts['ui_cancel'] ?? ''}
      </button>
      <button
        class={mode === 'abandon' ? 'btn btn-danger' : 'btn btn-primary'}
        onclick={confirmSwitch}
        disabled={switching}
      >
        {#if switching}
          <span class="spinner-border spinner-border-sm me-1" role="status"></span>
          {texts['ui_campaign_switch_in_progress'] ?? ''}
        {:else}
          {confirmLabel}
        {/if}
      </button>
    </div>
  </DialogOverlay>
{/if}
