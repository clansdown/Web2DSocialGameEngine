      <script lang="ts">
  /**
   * Container component that orchestrates the mini-game lifecycle.
   * For tower defense, uses the TowerDefense component with tdRound API.
   * For weeding, uses the existing startMiniGame/endMiniGame flow.
   */
  import TowerDefense from './tower_defense/TowerDefense.svelte';
  import WeedingGame from './weeding/WeedingGame.svelte';
  import GameText from '../components/GameText.svelte';
  import StoryText from '../components/StoryText.svelte';
  import MiniGameViewport from '../components/MiniGameViewport.svelte';
  import { startMiniGame, endMiniGame } from '../lib/game_state';
  import { currentCharacter, playerGameState, language } from '../lib/stores';
  import { acknowledgeLandPatentRequest } from '../lib/api';
  import { loadTexts, loadText, apply_text_tokens } from '../lib/text';
  import { asset_url } from '../lib/public_urls';
  import type { StartMiniGameResponse, EndMiniGameResponse, UnlockItem } from '../lib/api';
  import {
    plan_completion_overlays,
    type completion_overlay_kind
  } from './completion_overlay_sequence';

  interface QueueItem {
    id: string;
    textKey: string;
    imageUrl: string;
  }

  interface Props {
    miniGame: string;
    levelId?: number;
    onComplete: (results: EndMiniGameResponse) => void;
    onError: (error: string) => void;
  }

  let { miniGame, levelId = 0, onComplete, onError }: Props = $props();

  let loading = $state(true);
  let startError = $state<string | null>(null);
  let levelConfig: StartMiniGameResponse | null = $state(null);
  let gameStarted = $state(false);
  let gameFinished = $state(false);
  let gameResults = $state<EndMiniGameResponse | null>(null);
  let showResults = $state(false);
  let winMessage = $state('');
  let loseMessage = $state('');

  const CONTAINER_TEXT_IDS: string[] = [
    'ui_loading',
    'ui_minigame_starting',
    'game_result_score',
    'ui_continue',
    'ui_minigame_new_best_score',
    'ui_minigame_rewards',
    'ui_minigame_base_unlocked_title',
    'ui_minigame_base_unlocked_body',
    'ui_minigame_barony_right_title',
    'ui_minigame_barony_right_body',
    'ui_minigame_unknown',
    'ui_kings_seal_alt',
    'ui_minigame_completion_bonus',
    'ui_minigame_silver_reward',
    'ui_minigame_unspent_copper',
    'ui_minigame_unspent_copper_bonus',
    'ui_minigame_unspent_copper_rate',
    'ui_minigame_unspent_copper_pool',
    'ui_minigame_reward_entry',
    'ui_minigame_tower_defense_title',
    'ui_minigame_weeding_title',
    'ui_money_shillings',
    'ui_money_pence',
    'ui_money_shillings_pence'
  ];

  let ui = $state<Record<string, string>>({});
  let resource_labels = $state<Record<string, string>>({});

  let completion_bonus_label = $derived(ui['ui_minigame_completion_bonus'] ?? '');
  let game_title = $derived(
    miniGame === 'tower_defense'
      ? (ui['ui_minigame_tower_defense_title'] ?? '')
      : (ui['ui_minigame_weeding_title'] ?? '')
  );

  let visible_silver_pence = $derived.by(() => {
    const silver_pence = gameResults?.rewards?.silver_pence;
    return typeof silver_pence === 'number' && silver_pence > 0 ? silver_pence : 0;
  });

  let visible_reward_entries = $derived(
    Object.entries(gameResults?.rewards ?? {}).filter(
      ([resource, amount]) => resource !== 'silver_pence' && amount > 0
    )
  );

  let visible_completion_bonus_entries = $derived(
    Object.entries(gameResults?.completion_bonus ?? {}).filter(
      ([, amount]) => amount > 0
    )
  );

  let unspent_copper_breakdown = $derived(
    gameResults?.unspent_copper_bonus ?? null
  );

  let has_visible_rewards = $derived(
    visible_silver_pence > 0 ||
    visible_reward_entries.length > 0 ||
    visible_completion_bonus_entries.length > 0 ||
    unspent_copper_breakdown !== null
  );

  $effect(() => {
    $language;
    $currentCharacter;
    let cancelled = false;
    loadTexts(CONTAINER_TEXT_IDS)
      .then((texts) => {
        if (!cancelled) ui = texts;
      })
      .catch(() => {
        if (!cancelled) ui = {};
      });
    return () => {
      cancelled = true;
    };
  });

  $effect(() => {
    const resource_ids = new Set<string>();
    for (const [resource] of visible_reward_entries) resource_ids.add(resource);
    for (const [resource] of visible_completion_bonus_entries) resource_ids.add(resource);

    if (resource_ids.size === 0) {
      resource_labels = {};
      return;
    }

    const text_ids = [...resource_ids].map((resource) => `ui_resource_${resource}`);
    let cancelled = false;
    loadTexts(text_ids)
      .then((texts) => {
        if (!cancelled) resource_labels = texts;
      })
      .catch(() => {
        if (!cancelled) resource_labels = {};
      });
    return () => {
      cancelled = true;
    };
  });

  /**
   * Resolves a reward resource key through the text system.
   *
   * @param resource - Fiefdom resource key
   * @returns Localized resource label
   */
  function resource_label(resource: string): string {
    return resource_labels[`ui_resource_${resource}`] ?? resource;
  }

  /**
   * Formats a pence amount with the localized shilling/pence abbreviations.
   *
   * @param pence - Amount in pence
   * @returns Localized compact amount, e.g. "1s 6d"
   */
  function format_silver_pence(pence: number): string {
    const total = Math.round(pence);
    const shillings = Math.floor(total / 12);
    const remainder = total % 12;

    if (shillings > 0 && remainder > 0) {
      return apply_text_tokens(ui['ui_money_shillings_pence'] ?? '', {
        shillings: String(shillings),
        pence: String(remainder)
      });
    }
    if (shillings > 0) {
      return apply_text_tokens(ui['ui_money_shillings'] ?? '', {
        amount: String(shillings)
      });
    }
    return apply_text_tokens(ui['ui_money_pence'] ?? '', {
      amount: String(remainder)
    });
  }

  /**
   * Loads a single localized error message.
   *
   * @param text_id - Error text id
   * @returns Localized message
   */
  async function localized_error(text_id: string): Promise<string> {
    try {
      const texts = await loadTexts([text_id]);
      return texts[text_id] ?? '';
    } catch {
      return '';
    }
  }

  // For tower defense
  let tdStarted = $state(false);

  // For weeding
  let weedingStarted = $state(false);

  // Completion overlay sequencing state
  let completion_overlay_sequence = $state<completion_overlay_kind[]>([]);
  let completion_overlay_index = $state(0);
  let active_completion_overlay: completion_overlay_kind | null = $derived(
    completion_overlay_sequence[completion_overlay_index] ?? null
  );

  // King's message overlay state
  let unlockQueue: QueueItem[] = $state([]);
  let unlockIndex = $state(0);
  let kingsMsgTemplate = $state('');
  let itemTexts: Record<string, string> = $state({});

  // Land patent overlay text
  let landPatentText = $state('');

  /**
   * Starts the mini-game session.
   */
  async function initializeGame() {
    if (miniGame === 'tower_defense') {
      tdStarted = true;
      loading = false;
      return;
    }

    if (miniGame === 'weeding') {
      weedingStarted = true;
      loading = false;
      return;
    }

    loading = true;
    startError = null;
    try {
      if (!$currentCharacter) {
        throw new Error('No character selected');
      }

      const result = await startMiniGame($currentCharacter.id, miniGame);
      levelConfig = result;
      gameStarted = true;
    } catch (e) {
      const msg = await localized_error('ui_minigame_start_error');
      startError = msg;
      onError(msg);
      console.error('[MiniGameContainer] start failed:', e);
    } finally {
      loading = false;
    }
  }

  /**
   * Called by the mini-game component when the game finishes (weeding path).
   */
  async function handleGameOver(won: boolean, score: number) {
    if (gameFinished || !$currentCharacter || !levelConfig) return;

    gameFinished = true;

    try {
      const levelId = levelConfig.level_id ?? levelConfig.level_config?.id ?? 0;

      const results = await endMiniGame(
        $currentCharacter.id,
        miniGame,
        levelId,
        won,
        score
      );

      gameResults = results;
      showResults = true;
    } catch (e) {
      const msg = await localized_error('ui_minigame_end_error');
      onError(msg);
      console.error('[MiniGameContainer] end failed:', e);
    }
  }

  /**
   * Called by WeedingGame when the weeding session completes.
   */
  async function handleWeedingComplete(results: EndMiniGameResponse) {
    if (gameFinished) return;
    gameFinished = true;
    gameResults = results;

    const msgKey = results.completed ? 'wd_victory_message' : 'wd_defeat_message';
    const texts = await loadTexts([msgKey]);
    if (results.completed) {
      winMessage = texts['wd_victory_message'] || '';
    } else {
      loseMessage = texts['wd_defeat_message'] || '';
    }

    if (results.land_patent_earned) {
      await prepare_land_patent_text();
    }
    completion_overlay_sequence = plan_completion_overlays({
      land_patent_earned: !!results.land_patent_earned,
      unlock_count: 0
    });
    completion_overlay_index = 0;
  }

  /**
   * Called by TowerDefense when TD is complete.
   * Checks for new unlocks and shows the king's message overlay before results.
   */
  async function handleTDComplete(results: EndMiniGameResponse, forfeited = false) {
    if (gameFinished) return;
    gameFinished = true;
    gameResults = results;

    if (forfeited) {
      onComplete(results);
      return;
    }

    // Fetch win/lose message text
    const msgKey = results.completed ? 'td_victory_message' : 'td_defeat_message';
    const texts = await loadTexts([msgKey]);
    if (results.completed) {
      winMessage = texts['td_victory_message'] || '';
    } else {
      loseMessage = texts['td_defeat_message'] || '';
    }

    await prepare_unlock_overlays(results);
    if (results.land_patent_earned) {
      await prepare_land_patent_text();
    }
    completion_overlay_sequence = plan_completion_overlays({
      land_patent_earned: !!results.land_patent_earned,
      unlock_count: unlockQueue.length
    });
    completion_overlay_index = 0;
  }

  /**
   * Builds the unlock queue and loads the King's Message texts.
   *
   * @param results - Completion results carrying optional new unlocks
   */
  async function prepare_unlock_overlays(results: EndMiniGameResponse): Promise<void> {
    const unlocks = results.new_unlocks;
    if (!unlocks || (unlocks.new_units.length === 0 && unlocks.new_towers.length === 0)) {
      unlockQueue = [];
      unlockIndex = 0;
      kingsMsgTemplate = '';
      itemTexts = {};
      return;
    }

    const queue: QueueItem[] = [];
    const textKeysToFetch: string[] = ['kings_message_unlock'];

    for (const u of unlocks.new_units) {
      queue.push({
        id: u.id,
        textKey: u.text_key,
        imageUrl: asset_url(`/images/tower_defense/units/${u.id}.png`)
      });
      textKeysToFetch.push(u.text_key);
    }

    for (const t of unlocks.new_towers) {
      queue.push({
        id: t.id,
        textKey: t.text_key,
        imageUrl: asset_url(`/images/tower_defense/towers/${t.id}.png`)
      });
      textKeysToFetch.push(t.text_key);
    }

    const texts = await loadTexts(textKeysToFetch);
    kingsMsgTemplate = texts['kings_message_unlock'] || '';

    const itemMap: Record<string, string> = {};
    for (const qi of queue) {
      itemMap[qi.id] = texts[qi.textKey] || '';
    }
    itemTexts = itemMap;

    unlockQueue = queue;
    unlockIndex = 0;
  }

  /**
   * Advances the completion overlay sequence by one step.
   *
   * Falls back to showing results when the sequence is exhausted.
   */
  function advance_completion_overlay(): void {
    if (completion_overlay_index < completion_overlay_sequence.length - 1) {
      completion_overlay_index++;
      return;
    }
    completion_overlay_index = completion_overlay_sequence.length;
    showResults = true;
  }

  /**
   * Builds the full markdown for the current unlock item.
   */
  function currentFullText(): string {
    const item = unlockQueue[unlockIndex];
    if (!item) return '';
    const itemText = itemTexts[item.id] || '';

    const unitName = itemText.split('\n')[0].split('**')[1] || itemText.split('\n')[0];

    const seal_alt = ui['ui_kings_seal_alt'] ?? '';
    let msg = kingsMsgTemplate
        .replace(/\{unit_name\}/g, unitName)
        .replace(/\<unit\>/g, `\n\n![](${item.imageUrl})\n\n${itemText}`)
        .replace(/\<seal\>/g, `\n\n<img src="${asset_url('/images/ui/kings_seal.png')}" style="width: 10em; height: auto;" alt="${seal_alt}" />`);

    return msg;
  }

  /**
   * Advances through the unlock queue or shows results.
   */
  function dismissKingsMessage() {
    if (unlockIndex < unlockQueue.length - 1) {
      unlockIndex++;
    } else {
      advance_completion_overlay();
    }
  }

  async function dismissLandPatent() {
    if ($currentCharacter) {
      try {
        await acknowledgeLandPatentRequest($currentCharacter.id);
      } catch { /* best effort */ }
    }
    advance_completion_overlay();
  }

  async function prepare_land_patent_text() {
    const seal_alt = ui['ui_kings_seal_alt'] ?? '';
    const seal = `<img src="${asset_url('/images/ui/kings_seal.png')}" style="width: 10em; height: auto;" alt="${seal_alt}" />`;
    let raw = await loadText('land_patent_earned');
    landPatentText = raw.replace(/\<seal\>/g, `\n\n${seal}`);
  }

  $effect(() => {
    if (!gameStarted && !gameFinished && !tdStarted) {
      initializeGame();
    }
  });
</script>

<MiniGameViewport>
  <div class="mini-game-content">
  {#if loading}
    <div class="d-flex justify-content-center align-items-center py-5">
      <div class="text-center">
        <div class="spinner-border mb-3" role="status">
          <span class="visually-hidden">{ui['ui_loading'] ?? ''}</span>
        </div>
        <p class="text-muted">
          {apply_text_tokens(ui['ui_minigame_starting'] ?? '', { game: game_title })}
        </p>
      </div>
    </div>
  {:else if startError}
    <div class="container py-5">
      <div class="alert alert-danger">{startError}</div>
    </div>
  {:else if active_completion_overlay === 'land_patent'}
    <StoryText overlay on_dismiss={dismissLandPatent} text={landPatentText} />
  {:else if active_completion_overlay === 'unlock' && unlockQueue.length > 0}
    <StoryText overlay on_dismiss={dismissKingsMessage} text={currentFullText()} />
  {:else if (active_completion_overlay === 'results' || showResults) && gameResults}
    <div class="container py-5">
      <div class="card">
        <div class="card-body text-center p-5">
          {#if gameResults.completed}
            <div class="mb-4">
              <GameText text={winMessage} class="mb-0" />
            </div>
          {:else}
            <div class="mb-4">
              <GameText text={loseMessage} class="mb-0" />
            </div>
          {/if}
          <p class="lead mb-2">
            {apply_text_tokens(ui['game_result_score'] ?? '', { score: String(gameResults.score) })}
          </p>
          {#if gameResults.new_best_score === gameResults.score && gameResults.score > 0}
            <p class="text-success">{ui['ui_minigame_new_best_score'] ?? ''}</p>
          {/if}
          {#if gameResults.completed && has_visible_rewards}
            <div class="mb-3">
              <h5>{ui['ui_minigame_rewards'] ?? ''}</h5>
              {#if visible_silver_pence > 0}
                <span class="badge bg-success me-2">
                  {apply_text_tokens(ui['ui_minigame_silver_reward'] ?? '', {
                    amount: format_silver_pence(visible_silver_pence)
                  })}
                </span>
              {/if}
              {#each visible_reward_entries as [resource, amount]}
                <span class="badge bg-success me-2">
                  {apply_text_tokens(ui['ui_minigame_reward_entry'] ?? '', {
                    label: resource_label(resource),
                    amount: String(amount)
                  })}
                </span>
              {/each}
              {#if visible_completion_bonus_entries.length > 0}
                <div class="mt-2">
                  {#if completion_bonus_label}
                    <div class="small text-muted mb-1">{completion_bonus_label}</div>
                  {/if}
                  {#each visible_completion_bonus_entries as [resource, amount]}
                    <span class="badge bg-success me-2">
                      {apply_text_tokens(ui['ui_minigame_reward_entry'] ?? '', {
                        label: resource_label(resource),
                        amount: String(amount)
                      })}
                    </span>
                  {/each}
                </div>
              {/if}
              {#if unspent_copper_breakdown}
                <div class="mt-2">
                  <div class="small text-muted mb-1">
                    {apply_text_tokens(ui['ui_minigame_unspent_copper'] ?? '', {
                      amount: String(unspent_copper_breakdown.unspent_copper)
                    })}
                  </div>
                  <span class="badge bg-success me-2">
                    {apply_text_tokens(ui['ui_minigame_unspent_copper_bonus'] ?? '', {
                      amount: format_silver_pence(unspent_copper_breakdown.bonus_pence)
                    })}
                  </span>
                  <span class="small text-muted me-2">
                    {apply_text_tokens(ui['ui_minigame_unspent_copper_rate'] ?? '', {
                      rate: String(unspent_copper_breakdown.copper_per_penny)
                    })}
                  </span>
                  {#if unspent_copper_breakdown.pool_multiplier !== undefined && unspent_copper_breakdown.pool_multiplier < 1}
                    <div class="small text-muted mt-1">
                      {apply_text_tokens(ui['ui_minigame_unspent_copper_pool'] ?? '', {
                        multiplier: String(unspent_copper_breakdown.pool_multiplier)
                      })}
                    </div>
                  {/if}
                </div>
              {/if}
            </div>
          {/if}
          {#if gameResults.base_unlocked}
            <div class="alert alert-success">
              <h4 class="alert-heading">{ui['ui_minigame_base_unlocked_title'] ?? ''}</h4>
              <p class="mb-0">{ui['ui_minigame_base_unlocked_body'] ?? ''}</p>
            </div>
          {/if}
          {#if gameResults.baron_right_earned}
            <div class="alert alert-warning">
              <h4 class="alert-heading">{ui['ui_minigame_barony_right_title'] ?? ''}</h4>
              <p class="mb-0">{ui['ui_minigame_barony_right_body'] ?? ''}</p>
            </div>
          {/if}

          <button class="btn btn-primary btn-lg mt-4" onclick={() => { if (gameResults) onComplete(gameResults); }}>
            {ui['ui_continue'] ?? ''}
          </button>
        </div>
      </div>
    </div>
  {:else if tdStarted && !gameFinished && $currentCharacter}
    <TowerDefense
      characterId={$currentCharacter.id}
      {miniGame}
      {levelId}
      onComplete={handleTDComplete}
      onError={onError}
    />
  {:else if weedingStarted && !gameFinished && $currentCharacter}
    <WeedingGame
      characterId={$currentCharacter.id}
      {levelId}
      onComplete={handleWeedingComplete}
      onError={onError}
    />
  {:else if levelConfig && gameStarted}
    <div class="container py-5">
      <div class="alert alert-warning">
        {apply_text_tokens(ui['ui_minigame_unknown'] ?? '', { game: miniGame })}
      </div>
    </div>
  {/if}
  </div>
</MiniGameViewport>

<style>
  .mini-game-content {
    width: 100%;
    height: 100%;
    overflow-y: auto;
    overscroll-behavior: none;
  }
</style>
