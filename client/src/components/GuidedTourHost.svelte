<script lang="ts">
  /**
   * Generic guided-tour host. Loads the game-data catalog and progress, mounts
   * SimpleGame's TourOverlay, and starts/auto-starts tours through the shared
   * tour engine.
   */
  import { onDestroy } from 'svelte';
  import TourOverlay from '../../SimpleGame/ui/src/lib/tour/tour-overlay.svelte';
  import { destroyTourSession } from '../../SimpleGame/ui/src/lib/tour/tour-session';
  import { load_tour_catalog, find_tour_definition, tours_for_game, tour_matches_level } from '../lib/tours/tour_catalog';
  import { auto_start_guided_tour, begin_tour_action, complete_tour_action, reset_tour_action_state, start_guided_tour } from '../lib/tours/tour_engine';
  import { load_tour_progress } from '../lib/tours/tour_progress';
  import { should_auto_start_tour, should_show_tour_once } from '../lib/tours/tour_auto_start';
  import type { tour_definition, tour_progress } from '../lib/tours/tour_types';
  import type { tour_target_registry } from '../lib/tours/tour_targets';

  interface Props {
    canvas: HTMLCanvasElement | undefined;
    character_id: number | null;
    game: string;
    target_registry: tour_target_registry;
    definition_id?: string;
    level_id?: number;
    ready: boolean;
    can_auto_start?: boolean;
    on_tour_started?: () => void;
    on_tour_finished?: () => void;
    on_tour_skipped?: () => void;
  }

  let {
    canvas,
    character_id,
    game,
    target_registry,
    definition_id,
    level_id,
    ready,
    can_auto_start = true,
    on_tour_started,
    on_tour_finished,
    on_tour_skipped
  }: Props = $props();

  let catalog: tour_definition[] = $state([]);
  let progress: Record<string, tour_progress> = $state({});
  let loaded = $state(false);
  let loading: Promise<boolean> | null = null;
  let auto_attempted = false;
  let destroyed = false;

  /**
   * Loads the catalog and progress once, then runs auto-start if allowed.
   *
   * @returns Promise resolving to true when the host is ready to start tours
   */
  async function ensure_loaded(): Promise<boolean> {
    if (loaded) return true;
    if (loading) return await loading;
    if (!canvas || character_id === null || character_id === undefined) return false;

    loading = (async () => {
      try {
        const [next_catalog, next_progress] = await Promise.all([
          load_tour_catalog(game),
          load_tour_progress(character_id)
        ]);
        catalog = next_catalog;
        progress = next_progress;
        loaded = true;
        return true;
      } catch (error) {
        console.warn('[tour] failed to load catalog/progress', game, error);
        return false;
      } finally {
        loading = null;
      }
    })();

    return await loading;
  }

  /**
   * Starts one tour manually. The tour's seen state is not cleared.
   *
   * @param tour_id - Optional tour ID; defaults to the host definition
   * @returns Promise resolving to true when a tour started
   */
  export async function start_tour(tour_id?: string): Promise<boolean> {
    if (!canvas || character_id === null || character_id === undefined) return false;
    if (!(await ensure_loaded())) return false;

    const selected_id = tour_id ?? definition_id;
    const definition = selected_id
      ? find_tour_definition(catalog, selected_id)
      : tours_for_game(catalog, game, level_id)[0] ?? null;
    if (!definition) {
      console.warn('[tour] definition not found', game, selected_id);
      return false;
    }

    return await start_guided_tour(
      {
        canvas,
        character_id,
        game,
        target_registry,
        can_auto_start,
        on_started: on_tour_started,
        on_finished: on_tour_finished,
        on_skipped: on_tour_skipped
      },
      definition
    );
  }

  /**
   * Runs the first eligible auto-start tour once.
   *
   * @returns Promise resolving to true when a tour started
   */
  async function maybe_auto_start(): Promise<boolean> {
    if (auto_attempted || destroyed) return false;
    if (!ready || !can_auto_start || !canvas ||
        character_id === null || character_id === undefined) {
      return false;
    }
    auto_attempted = true;
    if (!(await ensure_loaded())) return false;

    if (definition_id) {
      const definition = find_tour_definition(catalog, definition_id);
      if (!definition || !tour_matches_level(definition, level_id)) return false;
      if (!should_auto_start_tour(definition, progress)) return false;
      return await start_guided_tour(
        {
          canvas,
          character_id,
          game,
          target_registry,
          can_auto_start,
          on_started: on_tour_started,
          on_finished: on_tour_finished,
          on_skipped: on_tour_skipped
        },
        definition
      );
    }

    return await auto_start_guided_tour(
      {
        canvas,
        character_id,
        game,
        target_registry,
        can_auto_start,
        on_started: on_tour_started,
        on_finished: on_tour_finished,
        on_skipped: on_tour_skipped
      },
      tours_for_game(catalog, game, level_id),
      progress
    );
  }

  /**
   * Reports whether the current level has an eligible authored tour.
   *
   * @returns Promise resolving to true when a tour is available
   */
  export async function has_tour_for_level(): Promise<boolean> {
    if (!(await ensure_loaded())) return false;
    return tours_for_game(catalog, game, level_id).length > 0;
  }

  /**
   * Starts a tour only when its level matches and it is not already terminal.
   *
   * Games call this for event-triggered tours (`auto_start: false`) that should
   * appear at most once per tour version, such as a win-screen tour.
   *
   * @param tour_id - Tour to start
   * @returns Promise resolving to true when the tour started
   */
  export async function start_tour_once(tour_id: string): Promise<boolean> {
    if (!canvas || character_id === null || character_id === undefined) return false;
    if (!(await ensure_loaded())) return false;

    const definition = find_tour_definition(catalog, tour_id);
    if (!definition) {
      console.warn('[tour] definition not found', game, tour_id);
      return false;
    }
    if (!tour_matches_level(definition, level_id)) return false;
    if (!should_show_tour_once(definition, progress)) return false;

    return await start_tour(tour_id);
  }

  /**
   * Opens the action window when the current step is waiting on `action_id`.
   *
   * Games call this immediately before starting the action the step asked for,
   * so the overlay steps out of the way while the action plays.
   *
   * @param action_id - Action the game is about to perform
   * @returns True when the overlay was suspended
   */
  export function begin_action(action_id: string): boolean {
    return begin_tour_action(action_id);
  }

  /**
   * Advances the active tour when its current step is waiting on `action_id`.
   *
   * Games call this when an action the step asked for has finished (for example
   * a tool animation and its board update), so the next step is not shown while
   * the action is still playing.
   *
   * @param action_id - Action the game just completed
   * @returns True when the tour advanced
   */
  export function complete_action(action_id: string): boolean {
    return complete_tour_action(action_id);
  }

  $effect(() => {
    if (ready && canvas && character_id !== null && character_id !== undefined) {
      void maybe_auto_start();
    }
  });

  onDestroy(() => {
    destroyed = true;
    reset_tour_action_state();
    destroyTourSession();
  });
</script>

{#if canvas}
  <TourOverlay {canvas} />
{/if}
