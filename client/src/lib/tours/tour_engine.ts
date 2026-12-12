import { get, writable } from 'svelte/store';
import { loadTexts } from '../text';
import {
  activeTourState,
  completeTourStep,
  resumeTour,
  startTour,
  suspendTour
} from '../../../SimpleGame/ui/src/lib/tour/tour-session';
import type {
  TourCameraOptions,
  TourControlLabels,
  TourControlsOptions,
  TourHighlightOptions,
  TourOptions,
  TourPointerOptions,
  TourStep,
  TourStepCameraOptions,
  TourTarget,
  TourTheme
} from '../../../SimpleGame/ui/src/lib/tour/tour-types';
import type {
  guided_tour_context,
  tour_camera_config,
  tour_controls_config,
  tour_definition,
  tour_highlight_config,
  tour_pointer_config,
  tour_preflight_result,
  tour_progress,
  tour_rect_target,
  tour_step_definition,
  tour_theme_config
} from './tour_types';
import type { tour_target_registry } from './tour_targets';
import { record_tour_status } from './tour_progress';
import { should_auto_start_tour } from './tour_auto_start';

/**
 * Action ID the current step is waiting on, or null when the step advances
 * without a game action.
 *
 * A step authored with `advance_on_action` is a host-owned step: it does not
 * advance on the press that starts the action, and the game signals completion.
 */
export const current_step_action = writable<string | null>(null);

/**
 * True between a successful `begin_tour_action` and its `complete_tour_action`
 * or a reset. Only a window Ravenest opened is resumed by Ravenest.
 */
let action_window_open = false;

/**
 * Opens the action window: suspends the overlay while the game plays the
 * action the current step is waiting on.
 *
 * @param action_id - Action the game is about to perform
 * @returns True when the overlay was suspended
 */
export function begin_tour_action(action_id: string): boolean {
  if (get(current_step_action) !== action_id) return false;
  // Freeze the camera so an in-flight reveal cannot finish behind a hidden
  // overlay; resume re-applies it before the step advances.
  suspendTour(true);
  action_window_open = true;
  return true;
}

/**
 * Closes the action window and completes the host-owned step.
 *
 * A rejected completion leaves the step and the armed action in place; the
 * tour's manual control is the fallback.
 *
 * @param action_id - Action the game just completed
 * @returns True when the step completion was accepted
 */
export function complete_tour_action(action_id: string): boolean {
  const was_open = action_window_open;
  action_window_open = false;
  if (was_open) resumeTour();

  if (get(current_step_action) !== action_id) return false;

  const step_key = get(activeTourState).stepKey;
  if (!step_key) return false;

  const completed = completeTourStep(step_key);
  if (completed) {
    current_step_action.set(null);
  } else {
    console.warn('[tour] host step completion rejected', action_id, step_key);
  }
  return completed;
}

/**
 * Clears any armed action and open window, e.g. when the tour ends or is torn
 * down.
 *
 * @returns void
 */
export function reset_tour_action_state(): void {
  current_step_action.set(null);
  action_window_open = false;
}

/**
 * Maps authored snake_case theme fields to SimpleGame's camelCase theme.
 *
 * @param config - Optional tour theme config
 * @returns SimpleGame theme, or undefined
 */
function map_theme(config: tour_theme_config | undefined): TourTheme | undefined {
  if (!config) return undefined;
  return {
    accentColor: config.accent_color,
    dimColor: config.dim_color,
    cardBackgroundColor: config.card_background_color,
    cardTextColor: config.card_text_color,
    cardMutedTextColor: config.card_muted_text_color,
    cardBorderColor: config.card_border_color,
    cardRadius: config.card_radius,
    cardMaxWidth: config.card_max_width,
    cardPadding: config.card_padding,
    cardShadow: config.card_shadow,
    fontFamily: config.font_family,
    headingFontFamily: config.heading_font_family,
    ringColor: config.ring_color,
    ringWidth: config.ring_width,
    readOnlyHighlight: map_highlight_options(config.read_only_highlight),
    pointerColor: config.pointer_color,
    pointerSize: config.pointer_size,
    pointerMotion: config.pointer_motion,
    pointerMotionDurationMs: config.pointer_motion_duration_ms,
    motionDurationMs: config.motion_duration_ms
  };
}

/**
 * Maps authored camera fields to SimpleGame camelCase.
 *
 * @param config - Optional camera config
 * @returns Camera options, or undefined
 */
function map_camera(
  config: tour_camera_config | undefined
): TourCameraOptions | undefined {
  if (!config) return undefined;
  return {
    mode: config.mode,
    margin: config.margin,
    animate: config.animate,
    durationMs: config.duration_ms,
    exitPosition: config.exit_position,
    exitFollow: config.exit_follow
  };
}

/**
 * Maps authored per-step camera fields to SimpleGame camelCase.
 *
 * @param config - Optional step camera config
 * @returns Step camera options, or undefined
 */
function map_step_camera(
  config: tour_camera_config | undefined
): TourStepCameraOptions | undefined {
  if (!config) return undefined;
  return {
    mode: config.mode,
    margin: config.margin,
    animate: config.animate,
    durationMs: config.duration_ms
  };
}

/**
 * Maps authored highlight options to SimpleGame camelCase.
 *
 * @param config - Highlight config or undefined
 * @returns Highlight options or undefined
 */
function map_highlight_options(
  config: tour_highlight_config | undefined
): TourHighlightOptions | undefined {
  if (!config) return undefined;
  return {
    shape: config.shape,
    padding: config.padding,
    radius: config.radius,
    color: config.color,
    width: config.width,
    glow: config.glow,
    pulse: config.pulse
  };
}

/**
 * Maps authored highlight fields to SimpleGame camelCase.
 *
 * @param config - Highlight config or false
 * @returns Highlight options, false, or undefined
 */
function map_highlight(
  config: false | tour_highlight_config | undefined
): false | TourHighlightOptions | undefined {
  if (config === undefined || config === false) return config;
  return map_highlight_options(config);
}

/**
 * Maps authored pointer fields to SimpleGame camelCase.
 *
 * @param config - Pointer config, boolean, or undefined
 * @returns Pointer options, boolean, or undefined
 */
function map_pointer(
  config: boolean | tour_pointer_config | undefined
): boolean | TourPointerOptions | undefined {
  if (config === undefined || config === true || config === false) {
    return config;
  }
  return {
    style: config.style,
    color: config.color,
    width: config.width,
    size: config.size,
    motion: config.motion,
    motionDurationMs: config.motion_duration_ms
  };
}

/**
 * Appends control-label text IDs to a set.
 *
 * @param ids - Destination text-ID set
 * @param controls - Authored control config or false
 */
function append_control_text_ids(
  ids: Set<string>,
  controls: false | tour_controls_config | undefined
): void {
  if (!controls) return;
  for (const text_id of Object.values(controls.labels ?? {})) {
    if (text_id) ids.add(text_id);
  }
}

/**
 * Collects every text ID required by a tour.
 *
 * @param definition - Tour definition
 * @returns Unique text IDs in load order
 */
function collect_tour_text_ids(definition: tour_definition): string[] {
  const ids = new Set<string>();
  for (const step of definition.steps) {
    ids.add(step.text_id);
    append_control_text_ids(ids, step.controls);
  }
  append_control_text_ids(ids, definition.controls);
  return [...ids];
}

/**
 * Maps authored control fields to SimpleGame camelCase and resolves label
 * text IDs through the text system.
 *
 * @param config - Authored control config or false
 * @param texts - Loaded text map keyed by text ID
 * @returns SimpleGame controls, false, or undefined
 */
function map_controls(
  config: false | tour_controls_config | undefined,
  texts: Record<string, string>
): false | TourControlsOptions | undefined {
  if (config === undefined || config === false) return config;
  const labels = config.labels;
  let resolved_labels: TourControlLabels | undefined;
  if (labels) {
    resolved_labels = {};
    if (labels.back) resolved_labels.back = texts[labels.back] ?? '';
    if (labels.next) resolved_labels.next = texts[labels.next] ?? '';
    if (labels.finish) resolved_labels.finish = texts[labels.finish] ?? '';
    if (labels.skip) resolved_labels.skip = texts[labels.skip] ?? '';
  }
  return {
    back: config.back,
    next: config.next,
    skip: config.skip,
    progress: config.progress,
    labels: resolved_labels
  };
}

/**
 * Resolves one authored target descriptor into a SimpleGame target.
 *
 * @param target - Authored target descriptor
 * @param registry - Per-game target registry
 * @returns SimpleGame target or null
 */
function map_target(
  target: tour_step_definition['target'],
  registry: tour_target_registry
): TourTarget | null {
  if (!target) return null;
  if (target.kind === 'target_id') return registry.resolve(target.id);
  const rect_target: tour_rect_target = target;
  return rect_target.kind === 'board_rect'
    ? { kind: 'boardRect', rect: rect_target.rect }
    : { kind: 'screenRect', rect: rect_target.rect };
}

/**
 * Loads every text ID referenced by a tour through the text system.
 *
 * @param definition - Tour definition
 * @returns Promise resolving to a text ID map
 */
export async function load_tour_texts(
  definition: tour_definition
): Promise<Record<string, string>> {
  return await loadTexts(collect_tour_text_ids(definition));
}

/**
 * Checks text and target availability before starting a tour.
 *
 * @param definition - Tour definition
 * @param texts - Loaded text map
 * @param registry - Per-game target registry
 * @returns Preflight result
 */
export function preflight_tour(
  definition: tour_definition,
  texts: Record<string, string>,
  registry: tour_target_registry
): tour_preflight_result {
  const missing_text_ids: string[] = [];
  const missing_target_ids: string[] = [];

  for (const text_id of collect_tour_text_ids(definition)) {
    if ((texts[text_id] ?? '').trim() === '') {
      missing_text_ids.push(text_id);
    }
  }
  for (const step of definition.steps) {
    if (step.target?.kind === 'target_id' && !registry.resolve(step.target.id)) {
      missing_target_ids.push(step.target.id);
    }
    if (step.target &&
        (step.target.kind === 'board_rect' || step.target.kind === 'screen_rect') &&
        (step.target.rect.width <= 0 || step.target.rect.height <= 0)) {
      missing_target_ids.push(`${definition.id}.${step.id}`);
    }
  }

  return {
    ok: missing_text_ids.length === 0 && missing_target_ids.length === 0,
    missing_text_ids,
    missing_target_ids
  };
}

/**
 * Converts authored steps into SimpleGame TourOptions.
 *
 * @param definition - Tour definition
 * @param texts - Loaded text map
 * @param registry - Per-game target registry
 * @param last_step - Mutable holder for the last authored step index
 * @returns SimpleGame tour options
 */
export function build_tour_options(
  definition: tour_definition,
  texts: Record<string, string>,
  registry: tour_target_registry,
  last_step: { value: number }
): TourOptions {
  const steps: TourStep[] = definition.steps.map(step => {
    const target = map_target(step.target, registry);
    return {
      id: step.id,
      target: target ?? undefined,
      targetBounds: step.target_bounds,
      markdown: texts[step.text_id] ?? '',
      placement: step.placement,
      interaction: step.interaction,
      completion: step.advance_on_action ? 'host' : 'auto',
      advanceOnTargetPress: step.advance_on_target_press,
      advanceOnCameraSettled: step.advance_on_camera_settled,
      highlight: map_highlight(step.highlight),
      pointer: map_pointer(step.pointer),
      dim: step.dim,
      dimColor: step.dim_color,
      controls: map_controls(step.controls, texts),
      keyboard: step.keyboard,
      camera: map_step_camera(step.camera),
      onEnter: () => {
        last_step.value = Math.max(0, definition.steps.indexOf(step));
        current_step_action.set(step.advance_on_action ?? null);
      }
    };
  });

  return {
    steps,
    theme: map_theme(definition.theme),
    pause: definition.pause,
    closeOnEscape: definition.close_on_escape,
    controls: map_controls(definition.controls, texts),
    camera: map_camera(definition.camera)
  };
}

/**
 * Starts one tour from the shared catalog.
 *
 * @param context - Game/runtime context
 * @param definition - Tour to start
 * @returns Promise resolving to true when the tour started
 */
export async function start_guided_tour(
  context: guided_tour_context,
  definition: tour_definition
): Promise<boolean> {
  const texts = await load_tour_texts(definition);
  const preflight = preflight_tour(definition, texts, context.target_registry);
  if (!preflight.ok) {
    console.warn('[tour] preflight failed for', definition.id,
      preflight.missing_text_ids, preflight.missing_target_ids);
    return false;
  }

  const last_step = { value: 0 };
  void record_tour_status(context.character_id, definition, 'started', 0);

  startTour({
    ...build_tour_options(definition, texts, context.target_registry, last_step),
    onStart: () => {
      context.on_started?.();
    },
    onStepEnter: (_step, index) => {
      last_step.value = index;
    },
    onFinish: () => {
      reset_tour_action_state();
      void record_tour_status(context.character_id, definition, 'completed', last_step.value);
      context.on_finished?.();
    },
    onSkip: () => {
      reset_tour_action_state();
      void record_tour_status(context.character_id, definition, 'skipped', last_step.value);
      context.on_skipped?.();
    },
    onTargetMissing: (step, index) => {
      console.warn('[tour] target missing', definition.id, step.id, index);
    }
  });
  return true;
}

/**
 * Starts the first eligible auto-start tour for a game.
 *
 * @param context - Game/runtime context
 * @param catalog - Authored tours for the game
 * @param progress - Character progress keyed by tour ID
 * @returns Promise resolving to true when a tour started
 */
export async function auto_start_guided_tour(
  context: guided_tour_context,
  catalog: tour_definition[],
  progress: Record<string, tour_progress>
): Promise<boolean> {
  if (context.can_auto_start === false) return false;
  for (const definition of catalog) {
    if (should_auto_start_tour(definition, progress)) {
      return await start_guided_tour(context, definition);
    }
  }
  return false;
}
