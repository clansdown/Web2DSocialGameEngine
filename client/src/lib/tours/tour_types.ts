import type {
  TourCameraMode,
  TourHighlightShape,
  TourInteractionMode,
  TourKeyboardMode,
  TourPlacement,
  TourPointerMotion,
  TourPointerStyle,
  TourRect,
  TourTargetBoundsMode,
  TourTheme
} from '../../../SimpleGame/ui/src/lib/tour/tour-types';

/** Progress status stored by the server. */
export type tour_status = 'started' | 'completed' | 'skipped';

/** Literal target geometry, in board or canvas units. */
export type tour_rect_target = {
  kind: 'board_rect' | 'screen_rect';
  rect: TourRect;
};

/** A semantic ID owned by the client tour engine. */
export type tour_id_target = {
  kind: 'target_id';
  id: string;
};

/** Target descriptor authored in tours.json. */
export type tour_target_definition = tour_id_target | tour_rect_target;

/** Optional tour-level theme overrides, authored in snake_case. */
export type tour_theme_config = {
  accent_color?: string;
  dim_color?: string;
  card_background_color?: string;
  card_text_color?: string;
  card_muted_text_color?: string;
  card_border_color?: string;
  card_radius?: number;
  card_max_width?: number;
  card_padding?: number;
  card_shadow?: string;
  font_family?: string;
  heading_font_family?: string;
  ring_color?: string;
  ring_width?: number;
  read_only_highlight?: tour_highlight_config;
  pointer_color?: string;
  pointer_size?: number;
  pointer_motion?: TourPointerMotion;
  pointer_motion_duration_ms?: number;
  motion_duration_ms?: number;
};

/** Optional per-tour or per-step camera overrides. */
export type tour_camera_config = {
  mode?: TourCameraMode;
  margin?: number;
  animate?: boolean;
  duration_ms?: number;
  exit_position?: 'leave' | 'restore';
  exit_follow?: 'restore' | 'leave';
};

/** Optional step highlight styling. */
export type tour_highlight_config = {
  shape?: TourHighlightShape;
  padding?: number;
  radius?: number;
  color?: string;
  width?: number;
  glow?: boolean;
  pulse?: boolean;
};

/** Optional step pointer styling. */
export type tour_pointer_config = {
  style?: TourPointerStyle;
  color?: string;
  width?: number;
  size?: number;
  motion?: TourPointerMotion;
  motion_duration_ms?: number;
};

/** Text IDs for the tour navigation buttons. */
export type tour_control_label_config = {
  back?: string;
  next?: string;
  finish?: string;
  skip?: string;
};

/** Optional control visibility and label text IDs. */
export type tour_controls_config = {
  back?: boolean;
  next?: boolean;
  skip?: boolean;
  progress?: boolean;
  labels?: tour_control_label_config;
};

/** One authored tour step. */
export type tour_step_definition = {
  id: string;
  text_id: string;
  target?: tour_target_definition;
  placement?: TourPlacement;
  interaction?: TourInteractionMode;
  keyboard?: TourKeyboardMode;
  advance_on_target_press?: boolean;
  advance_on_camera_settled?: boolean;
  advance_on_action?: string;
  target_bounds?: TourTargetBoundsMode;
  highlight?: false | tour_highlight_config;
  pointer?: boolean | tour_pointer_config;
  dim?: boolean;
  dim_color?: string;
  controls?: false | tour_controls_config;
  camera?: tour_camera_config;
};

/** One authored tour. */
export type tour_definition = {
  id: string;
  game: string;
  version: number;
  priority: number;
  auto_start: boolean;
  pause: boolean;
  close_on_escape?: boolean;
  /**
   * When false, a terminal progress row suppresses the tour regardless of
   * `version`, so bumping the tour does not make finished players watch it
   * again. Defaults to true (the standard version-based re-arm).
   */
  rearm_on_version?: boolean;
  level_ids?: number[];
  controls?: false | tour_controls_config;
  theme?: tour_theme_config;
  camera?: tour_camera_config;
  steps: tour_step_definition[];
};

/** Server progress row. */
export type tour_progress = {
  tour_id: string;
  tour_version: number;
  status: tour_status;
  last_step_index: number;
  first_seen_at: number;
  updated_at: number;
};

/** Result of resolving a tour's text IDs from the text system. */
export type tour_text_map = Record<string, string>;

/** Preflight result used before starting a tour. */
export type tour_preflight_result = {
  ok: boolean;
  missing_text_ids: string[];
  missing_target_ids: string[];
};

/** Context supplied by a game to the shared tour engine. */
export type guided_tour_context = {
  canvas: HTMLCanvasElement;
  character_id: number;
  game: string;
  target_registry: import('./tour_targets').tour_target_registry;
  can_auto_start?: boolean;
  on_started?: () => void;
  on_finished?: () => void;
  on_skipped?: () => void;
};

/** A full SimpleGame theme after mapping snake_case config fields. */
export type mapped_tour_theme = TourTheme;
