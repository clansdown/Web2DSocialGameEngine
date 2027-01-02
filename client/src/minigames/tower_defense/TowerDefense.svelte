      <script lang="ts">
  /**
   * Tower Defense game using the simplegame engine.
   * All UI is rendered on-canvas (pure simplegame).
   */
  import { onMount, onDestroy, getContext } from 'svelte';
  import { get } from 'svelte/store';
  import { tdRound } from '../../lib/game_state';
  import { loadTexts, apply_text_tokens } from '../../lib/text';
  import { fit_canvas_contain, observe_viewport_changes, type canvas_fit } from '../../lib/canvas_fit';
  import { install_rotated_input_transform, physical_to_canvas_point } from '../../lib/rotated_input';
  import {
    MINI_GAME_VIEWPORT_CONTEXT,
    type mini_game_viewport_context
  } from '../../lib/mini_game_viewport';
  import type { TDRoundKickoffResponse, TDRoundCompleteResponse, SpawnScheduleEntry, EndMiniGameResponse, NewUnlocks } from '../../lib/api';
  import {
    ApiDomainError,
    RequestAmbiguousError,
    RequestReconnectError,
    SessionExpiredError
  } from '../../lib/api';
  import { setConfig, getConfig, deleteConfig } from '../../lib/storage';
  import type {
    EnemyVar, ProjectileVar, PoolObjVar, DragObjVar,
    MobConfig, ProjectileConfig, PieceConfig, AreaEffectConfig,
    KickoffResponse, AdvanceResponse, TdServerPlacement,
    td_ink_style, td_ui_theme, wave_completion_counts
  } from '../../lib/tower_defense_types';
  import {
    TD_UI_THEME_FALLBACK,
    load_td_ui_theme,
    resolve_td_ink,
    apply_td_text_ink,
    apply_td_button_ink,
    draw_td_text_with_ink
  } from './ui_theme';
  import { loadMap } from '../../lib/tower_defense_map';
  import type {
    BoardMapData,
    BoardMapExclusionZone,
    BoardMapIntersectionBranch,
    BoardMapPath
  } from '../../lib/tower_defense_map';
  import { compute_destination_area, compute_spawn_area } from './tour_areas';
  import { order_picker_piece_ids } from './picker_order';
  import {
    compute_mob_off_board_margin,
    is_position_off_board,
    type mob_off_board_check
  } from './mob_bounds';
  import {
    resolve_spawn_interval_range,
    sample_spawn_interval_ms
  } from './spawn_cadence';
  import {
    probe_path_side,
    resolve_path_snap,
    type path_side_probe,
    type path_snap_result
  } from './path_snap';
  import {
    piece_center_from_logical,
    piece_ghost_rect,
    piece_logical_from_center,
    piece_origin_x,
    piece_origin_y,
    resolve_piece_anchor,
    type piece_anchor
  } from './piece_anchor';
  import {
    resolve_mob_anchor,
    type mob_anchor_geometry
  } from './mob_anchor';
  import { load_anchored_mob_sprite } from './mob_sprite_loader';
  import { asset_url } from '../../lib/public_urls';
  import {
    add_round_earned_gold,
    clamp_round_gold_limit,
    compute_displayed_gold,
    compute_placement_delta,
    type placement_snapshot,
    type wave_gold_state
  } from './wave_gold';
  import GameText from '../../components/GameText.svelte';
  import GuidedTourHost from '../../components/GuidedTourHost.svelte';
  import { create_tour_target_registry } from '../../lib/tours/tour_targets';
  import { register_td_tour_targets } from './td_tour_targets';

  import {
    initEngine, setCameraFollowsPlayer, setBoardSize, setButtonDebugLevel,
    destroyEngine, gameObjects, enemies, projectiles,
    boardWidth, boardHeight, getMousePosition, debug,
    everyTick, onMouseClick, whenLoaded, afterDraw,
    onPause, onResume, togglePause, isPaused, redraw,
    setBackground, setBackgroundMode,
    setViewportAutoResize
  } from '../../../SimpleGame/ui/src/lib/simplegame';

  import {
    GameObjectClass, GameObject, PlayerClass, Player,
    EnemyClass, Enemy, ProjectileClass, Projectile,
    TextClass, Text, createText
  } from '../../../SimpleGame/ui/src/lib/gameclasses';

  import { ButtonClass, Button } from '../../../SimpleGame/ui/src/lib/button';
  import {
    Column,
    Row,
    LayoutJustify,
    LayoutAlign
  } from '../../../SimpleGame/ui/src/lib/layout';
  // import { Overlay } removed — placement overlay replaced by range indicator
  import type { Position2D } from '../../../SimpleGame/ui/src/lib/util';
  import type { InlineImageMap } from '../../../SimpleGame/ui/src/lib/gameclasses';

  interface Props {
    characterId: number;
    miniGame: string;
    levelId: number;
    onComplete: (results: EndMiniGameResponse, forfeited?: boolean) => void;
    onError: (error: string) => void;
  }

  let { characterId, miniGame, levelId, onComplete, onError }: Props = $props();

  interface SavedPlacement {
    configId: string;
    x: number;
    y: number;
    level: number;
    targeting: string;
    flaskId?: string;
    placementId?: string;
  }
  interface SavedTDState {
    session_id: number;
    character_id: number;
    level_id: number;
    round_number?: number;
    placements: SavedPlacement[];
  }
  let canvasEl: HTMLCanvasElement;
  let debugEl: HTMLDivElement;
  let loading = $state(true);
  let errorMsg = $state<string | null>(null);
  let canvas_ready = $state(false);

  const viewport_context = getContext<mini_game_viewport_context>(
    MINI_GAME_VIEWPORT_CONTEXT
  );
  const shell_store = viewport_context.shell;
  const rotated_store = viewport_context.rotated;
  let shell_element = $derived($shell_store);
  let rotated_view = $derived($rotated_store);

  let tdData: TDRoundKickoffResponse | null = null;
  let td_texts = $state<Record<string, string>>({});
  let td_hud_theme: td_ui_theme = TD_UI_THEME_FALLBACK;

  // Game classes
  let mobEnemyClassMap = new Map<string, EnemyClass>();
  let towerGameClassMap = new Map<string, GameObjectClass>();
  let projectileClasses: Record<string, ProjectileClass> = {};

  // Typed config lookups (replaces (cls as any).pieceConfig etc.)
  let pieceConfigs = new Map<string, PieceConfig>();
  let mobConfigs = new Map<string, MobConfig>();
  let mob_sprite_geometry_map = new Map<string, mob_anchor_geometry>();
  let mob_sprite_load_generation = 0;
  let projectileConfigs = new Map<string, ProjectileConfig>();

  // Runtime state
  interface drag_placement_state {
    /** Pointer minus logical foot captured when the drag engages. */
    grab_offset_x: number;
    grab_offset_y: number;
    /** Displayed logical foot and its validity for the active drag. */
    candidate_foot_x: number;
    candidate_foot_y: number;
    candidate_valid: boolean;
    candidate_snapped: boolean;
  }
  interface PlayerCombatant {
    obj: GameObject;
    configId: string;
    level: number;
    piece: any;
    targeting: string;
    flaskId?: string;
    atkTimer?: number;
    attackPeriod: number;
    /** Offset from visual center to the logical anchor x */
    originX: number;
    /** Offset from visual center to the logical anchor y */
    originY: number;
    /** Projectile spawn offset from visual center (from config) */
    projOrigin: { x: number; y: number };
    _pathSegCache?: { seg: { ax: number; ay: number; bx: number; by: number }; dist: number; t0: number; t1: number }[];
    _path_snap_active?: boolean;
    _path_snap_side?: -1 | 0 | 1;
    _path_snap_foot_x?: number;
    _path_snap_foot_y?: number;
    _drag_state?: drag_placement_state;
    selectableTarget?: { x: number; y: number };
    placementId: string;
  }

  let nextPlacementId = 0;
  let player_piece_z_index = 0;
  let activeCombatants: PlayerCombatant[] = [];
  interface spawn_queue_entry {
    enemyId: string;
    remaining: number;
    intervalMinMs: number;
    intervalMaxMs: number;
    nextIntervalMs: number;
    initialDelayMs: number;
    spawnTimer: number;
    initialDone: boolean;
    spawnPointId?: string;
  }
  let spawnQueue: spawn_queue_entry[] = [];
  let allSpawned = false;
  let roundStarted = $state(false);
  let gameState: 'idle' | 'battle' | 'won' | 'lost' = 'idle';
  let currentGold = 100;
  let roundStartGold = 0;
  let roundGoldLimit = 1000;
  let roundEarnedGold = 0;
  let roundStartPlacements: placement_snapshot[] = [];
  let currentLives = 1;
  let livesLostThisWave = 0;
  let currentRound = 1;
  let totalRounds = 1;
  let roundInTransition = false;
  let nextRoundSpawnSchedule: SpawnScheduleEntry[] | null = null;
  let leakedEnemies: Record<string, number> = {};
  let despawnedEnemies: Record<string, number> = {};
  // Initialized with 1400×780 (BW/BH are declared later in this script).
  let mob_off_board_bounds: mob_off_board_check = {
    board_width: 1400,
    board_height: 780,
    margin: 80
  };
  let selectedTower: { obj: GameObject; configId: string } | null = null;
  let placementMode: string | null = null;
  let boardDragActive = false;

  // Drag-to-place state
  let dragUnitId: string | null = null;
  let preview_snap_side: -1 | 0 | 1 = 0;
  let soldierIds = new Set<string>();
  let btnOrigin = new Map<string, { x: number; y: number }>();
  let unitButtons = new Map<string, Button>();
  let pathMap = new Map<string, any>();
  let intersectionMap = new Map<string, any>();
  let pathDepthCache: Map<string, number> = new Map();
  let exclusionZones: BoardMapExclusionZone[] = [];
  let pathBuffers: { cx: number; cy: number; r: number }[] = [];
  let mapMetadata: BoardMapData | null = null;

  // UI objects
  interface applied_canvas_fit {
    width: number;
    height: number;
  }

  let top_hud_row: Row | null = null;
  let copper_hud_column: Column | null = null;
  let resourceText: Text | null = null;
  let livesText: Text | null = null;
  let rpButton: Button | null = null;
  let menu_button: Button | null = null;
  let fbtn: Button | null = null;
  let help_button: Button | null = null;
  let tour_button: Button | null = null;
  let sidebar_separator_text: Text | null = null;
  let ringButtons: Button[] = [];
  let showingTargetingPicker = false;
  /** CSS pixels per board unit, updated whenever the canvas is fitted. */
  let board_css_scale = 1;
  /** Canvas CSS size last written by fit_canvas_to_viewport. */
  let last_applied_canvas_fit: applied_canvas_fit | null = null;
  /** Cached copper icon so repeated gold updates never reload the image. */
  let copper_coin_image: HTMLImageElement | null = null;
  /** Cached measurement context for HUD button labels at the Button draw font. */
  let hud_button_measure_canvas: HTMLCanvasElement | null = null;
  let hud_button_measure_context: CanvasRenderingContext2D | null = null;
  /** Removes the native placement listeners installed during engine setup. */
  let native_placement_cleanup: (() => void) | null = null;
  /** Configured suffix used by the picker cost badges (e.g. c for copper). */
  let td_cost_suffix = '';

  // Viewport fitting is handled by the MiniGameViewport context and effects.

  // Ground effect pools
  let groundPools: {
    id: string; obj: GameObject;
    timer: number; opacity: number;
    slowFactor: number; damagePerSecond: number;
    damageType: string | null; radius: number;
  }[] = [];
  let poolClasses: Record<string, GameObjectClass> = {};

  // Path segments for nearest_path targeting
  let pathSegments: { ax: number; ay: number; bx: number; by: number }[] = [];
  let showingFlaskPicker = false;

  // Sidebar column for hide/show on drag/place
  let towerColumn: Column | null = null;
  let unitColumn: Column | null = null;
  let sidebar_visible = true;
  let help_open = $state(false);
  let tour_ready = $state(false);
  const tour_registry = create_tour_target_registry();
  let guided_tour_host = $state<{ start_tour: (tour_id?: string) => Promise<boolean> } | null>(null);

  /**
   * Shows or hides the picker/forfeit controls directly.
   *
   * Frequent visibility path: changing visibility never applies legibility
   * minimums or reflows the HUD. The help button follows the sidebar exactly.
   *
   * @param visible - Whether the sidebar controls are shown
   */
  function set_sidebar_visible(visible: boolean): void {
    sidebar_visible = visible;
    if (towerColumn) towerColumn.setVisible(visible);
    if (unitColumn) unitColumn.setVisible(visible);
    if (fbtn) fbtn.visible = visible;
    if (help_button) help_button.visible = visible;
    if (tour_button) tour_button.visible = visible;
  }

  /**
   * Opens the help overlay without changing game, pause, placement, or
   * sidebar state. The game continues while the player reads.
   */
  function open_help(): void {
    help_open = true;
  }

  /**
   * Closes the help overlay and returns keyboard focus to the game canvas
   * after the overlay has been removed.
   */
  function close_help(): void {
    if (!help_open) return;
    help_open = false;
    requestAnimationFrame(() => {
      if (canvasEl) canvasEl.focus();
    });
  }

  // OPFS persistence for unit placements
  let pendingRestore: SavedPlacement[] | null = null;
  /** Stable id for the current advance/end report; reused across retries. */
  let pending_td_request_id: string | null = null;
  let pending_td_action: 'advance' | 'end' | null = null;
  let dirty = false;
  let saveInterval: ReturnType<typeof setInterval> | null = null;

  // ============================================================
  // Constants
  // ============================================================

  /** Board width in board units */
  const BW = 1400;
  /** Board height in board units */
  const BH = 780;
  /** Sidebar overlay width in board units. Sidebar overlays the right edge of the board at x ∈ [BW - SIDEBAR_W, BW]. */
  const SIDEBAR_W = 420;
  /** Sampled path-corridor collision radius in board units. */
  const PATH_BUFFER_RADIUS = 30;
  /** Extra standoff so a snapped foot is outside the path-corridor boundary. */
  const PATH_SNAP_CLEARANCE_EPSILON = 1;
  /** Floating-point tolerance so a candidate exactly on a configured clearance is legal. */
  const PATH_CLEARANCE_BOUNDARY_TOLERANCE = 0.001;
  /** Centerline distance treated as side-neutral for pointer side selection. */
  const PATH_SNAP_SIDE_DEAD_ZONE = 0.5;
  /** Release distance multiplier for snap hysteresis. */
  const PATH_SNAP_RELEASE_FACTOR = 1.25;
  /** Reflection deadband (degrees) so vertical-track side-view sprites do not flicker-flip on slight left/right drift. */
  const MOB_REFLECTION_HYSTERESIS_DEG = 15;
  /** Top HUD strip: inset from the sidebar edges, then a fixed top margin. */
  const HUD_SIDE_MARGIN = 20;
  const HUD_TOP_MARGIN = 16;
  const HUD_GUTTER = 8;
  const HUD_LINE_GAP = 8;
  const HUD_ROW_WIDTH = SIDEBAR_W - HUD_SIDE_MARGIN * 2;
  const COPPER_COLUMN_GUTTER = 4;
  /** Picker columns keep their existing first-row position unless the HUD wraps below it. */
  const PICKER_TOP_BASE = 100;
  const PICKER_TOP_GAP = 12;
  /** Base board-unit sizes for the copper readout. */
  const BASE_COPPER_TEXT_UNITS = 22;
  const BASE_COIN_UNITS = 20;
  const BASE_LIVES_TEXT_UNITS = 20;
  /**
   * Four-digit reserve for the copper readout. This is a layout minimum, not a
   * display cap: SimpleGame still measures the actual gold content.
   */
  const RESOURCE_TEXT_MIN_WIDTH_SAMPLE = '{img:copper} 0000';
  /** Minimum rendered CSS-pixel sizes so the readout stays legible when the canvas scales down. */
  const MIN_COPPER_TEXT_CSS_PX = 20;
  const MIN_COIN_CSS_PX = 22;
  const MIN_LIVES_TEXT_CSS_PX = 20;
  const PIECE_COST_FONT_SIZE = 18;
  const PIECE_COST_INSET_X = 12;
  const PIECE_COST_INSET_Y = 10;
  const HAMBURGER_ICON_CANVAS_SIZE = 36;
  const HAMBURGER_ICON_DISPLAY_SIZE = 22;
  const HAMBURGER_BAR_Y = [9, 18, 27];
  const HAMBURGER_BAR_X_START = 7;
  const HAMBURGER_BAR_X_END = 29;
  /** Base menu button size in board units. */
  const BASE_MENU_BUTTON_WIDTH_UNITS = 40;
  const BASE_MENU_BUTTON_HEIGHT_UNITS = 38;
  /** Minimum physical sizes for HUD buttons and the menu icon. */
  const MIN_HAMBURGER_ICON_CSS_PX = 22;
  const MIN_HUD_BUTTON_CSS_PX = 40;
  const MENU_ICON_PADDING_CSS_PX = 8;
  /** Layout caps keep HUD controls from growing past the sidebar/board. */
  const MAX_MENU_BUTTON_WIDTH_UNITS = HUD_ROW_WIDTH;
  const MAX_MENU_BUTTON_HEIGHT_UNITS =
    PICKER_TOP_BASE - HUD_TOP_MARGIN - PICKER_TOP_GAP;
  const MAX_HUD_BUTTON_WIDTH_UNITS = HUD_ROW_WIDTH;
  const MAX_HUD_BUTTON_HEIGHT_UNITS = MAX_MENU_BUTTON_HEIGHT_UNITS;
  const ROUND_BUTTON_HORIZONTAL_PADDING_UNITS = 24;
  const ROUND_BUTTON_BASE_HEIGHT_UNITS = 38;
  /** Minimum total vertical breathing room inside the menu button. */
  const MENU_ICON_MIN_INNER_PADDING_UNITS = 4;
  /** Draw offset for interactive board overlays above player pieces and enemies. */
  const UI_OVERLAY_Z_OFFSET = 100;

  /** Standalone help HUD control, shown only with the build sidebar. */
  const HELP_BUTTON_BASE_WIDTH_UNITS = 38;
  const HELP_BUTTON_BASE_HEIGHT_UNITS = 38;
  const HELP_BUTTON_HORIZONTAL_PADDING_UNITS = 16;
  const HELP_BUTTON_MIN_WIDTH_UNITS = 24;
  const HELP_BUTTON_GAP_UNITS = HUD_GUTTER;
  const HELP_BUTTON_COLOR = '#3A3A3A';
  const HELP_BUTTON_BACKGROUND_OPACITY = 0.8;
  const HELP_BUTTON_LABEL_ID = 'ui_td_help';
  const HELP_BUTTON_CLOSE_LABEL_ID = 'ui_td_help_close';
  const HELP_OVERLAY_TEXT_ID = 'td_help';

  const TD_TEXT_IDS: string[] = [
    'ui_td_round_start',
    'ui_td_help',
    'ui_td_help_close',
    'ui_td_tour',
    'ui_pause',
    'ui_resume',
    'ui_td_lives',
    'ui_td_try_again_later',
    'ui_td_recall',
    'ui_td_upgrade',
    'ui_td_max_level',
    'ui_td_flask_label',
    'ui_td_flask_generic',
    'ui_td_target_closest',
    'ui_td_target_first',
    'ui_td_target_strongest',
    'ui_td_target_weakest',
    'ui_td_target_nearest_path',
    'ui_td_target_selectable',
    'ui_td_piece_label',
    'ui_td_piece_cost',
    'ui_td_error_load_session',
    'ui_td_error_advance_round',
    'ui_td_error_end_game',
    'ui_td_error_generic',
    'ui_td_board_aria_label',
    'ui_td_loading',
    'ui_loading'
  ];

  // ============================================================
  // Text and viewport helpers
  // ============================================================

  /**
   * Returns a localized text value, or an empty string when unavailable.
   *
   * @param text_id - Text-system id
   * @returns Localized text
   */
  function text(text_id: string): string {
    return td_texts[text_id] ?? '';
  }

  /**
   * Returns the cached copper-coin image, loading it on first use.
   *
   * Reusing the same HTMLImageElement prevents Text.setInlineImages() from
   * starting a fresh image load on every gold update, which made the coin
   * visibly flicker.
   *
   * @returns The shared copper-coin image element
   */
  function get_copper_coin_image(): HTMLImageElement {
    if (!copper_coin_image) {
      copper_coin_image = new Image();
      copper_coin_image.src = asset_url('/images/ui/coin_copper.png');
    }
    return copper_coin_image;
  }

  /**
   * Builds a transparent three-bar hamburger icon with a dark outer stroke and
   * a light inner stroke. The two-tone bars stay visible over both light and
   * dark backgrounds.
   *
   * @returns PNG data URL, or an empty string when a 2D context is unavailable
   */
  function create_hamburger_menu_icon_data_url(): string {
    const icon = document.createElement('canvas');
    icon.width = HAMBURGER_ICON_CANVAS_SIZE;
    icon.height = HAMBURGER_ICON_CANVAS_SIZE;
    const ctx = icon.getContext('2d');
    if (!ctx) return '';

    ctx.lineCap = 'round';

    // Dark halo.
    ctx.strokeStyle = '#111111';
    ctx.lineWidth = 7;
    for (const y of HAMBURGER_BAR_Y) {
      ctx.beginPath();
      ctx.moveTo(HAMBURGER_BAR_X_START, y);
      ctx.lineTo(HAMBURGER_BAR_X_END, y);
      ctx.stroke();
    }

    // Light core.
    ctx.strokeStyle = '#f8f9fa';
    ctx.lineWidth = 3;
    for (const y of HAMBURGER_BAR_Y) {
      ctx.beginPath();
      ctx.moveTo(HAMBURGER_BAR_X_START, y);
      ctx.lineTo(HAMBURGER_BAR_X_END, y);
      ctx.stroke();
    }

    return icon.toDataURL('image/png');
  }

  /**
   * Sizes the copper readout so it has a minimum physical (CSS-pixel) size
   * regardless of how much the canvas is scaled down.
   *
   * Rare legibility pass only: call this when the canvas HTML element's
   * displayed size changes, never from a content update. The four-digit
   * sample reserves enough width for normal gold values while leaving actual
   * width to SimpleGame's text measurement.
   */
  function apply_copper_legibility_minimums(): void {
    if (!resourceText) return;
    const scale = board_css_scale > 0 ? board_css_scale : 1;
    const text_units = Math.max(
      BASE_COPPER_TEXT_UNITS,
      MIN_COPPER_TEXT_CSS_PX / scale
    );
    const coin_units = Math.max(
      BASE_COIN_UNITS,
      MIN_COIN_CSS_PX / scale
    );

    resourceText.setSize(text_units);
    const coin = resourceText.inlineImages?.copper;
    if (coin) {
      coin.width = coin_units;
      coin.height = coin_units;
      resourceText.invalidateLayout();
    }
    resourceText.setLayoutMinWidthSample(RESOURCE_TEXT_MIN_WIDTH_SAMPLE);
  }

  /**
   * Enforces a minimum physical font size for the lives readout.
   *
   * Lives text is creation-only; this never creates, removes, or reserves
   * width for the readout. Rare legibility pass only.
   */
  function apply_lives_legibility_minimums(): void {
    if (!livesText) return;
    const scale = board_css_scale > 0 ? board_css_scale : 1;
    livesText.setSize(
      Math.max(BASE_LIVES_TEXT_UNITS, MIN_LIVES_TEXT_CSS_PX / scale)
    );
  }

  /**
   * Measures a HUD button label at the font used by `Button.draw()`.
   *
   * @param label - Button label
   * @returns Label width in board units
   */
  function measure_button_label_units(label: string): number {
    if (!hud_button_measure_canvas) {
      hud_button_measure_canvas = document.createElement('canvas');
    }
    if (!hud_button_measure_context) {
      hud_button_measure_context =
        hud_button_measure_canvas.getContext('2d');
    }
    if (!hud_button_measure_context) {
      return label.length * 8;
    }
    hud_button_measure_context.font = '16px Arial';
    return Math.ceil(
      hud_button_measure_context.measureText(label).width
    );
  }

  /**
   * Sizes the hamburger menu so its icon and tap target retain a minimum
   * physical size when the canvas is scaled down, bounded by the sidebar.
   *
   * Rare legibility pass only: applies minimums and invalidates the row; it
   * never changes button content.
   */
  function apply_menu_button_legibility_minimums(): void {
    if (!menu_button) return;

    const scale = board_css_scale > 0 ? board_css_scale : 1;
    const icon_units = Math.max(
      HAMBURGER_ICON_DISPLAY_SIZE,
      MIN_HAMBURGER_ICON_CSS_PX / scale
    );
    const padding_units = MENU_ICON_PADDING_CSS_PX / scale;
    const minimum_button_units = MIN_HUD_BUTTON_CSS_PX / scale;
    const icon_fit_units = icon_units + padding_units * 2;

    const desired_width = Math.max(
      BASE_MENU_BUTTON_WIDTH_UNITS,
      minimum_button_units,
      icon_fit_units
    );
    const width_units = Math.min(
      desired_width,
      MAX_MENU_BUTTON_WIDTH_UNITS
    );
    const desired_height = Math.max(
      BASE_MENU_BUTTON_HEIGHT_UNITS,
      minimum_button_units,
      icon_fit_units
    );
    const height_units = Math.min(
      desired_height,
      MAX_MENU_BUTTON_HEIGHT_UNITS
    );

    // Keep the icon inside the resolved button box. At extreme scales the
    // CSS minimum loses to the layout cap; the control may become small.
    const maximum_icon_by_width = Math.max(
      1,
      width_units - padding_units * 2
    );
    const maximum_icon_by_height = Math.max(
      1,
      height_units - MENU_ICON_MIN_INNER_PADDING_UNITS
    );
    const final_icon_units = Math.min(
      icon_units,
      maximum_icon_by_width,
      maximum_icon_by_height
    );

    menu_button.width = width_units;
    menu_button.height = height_units;
    menu_button.hitboxWidth = width_units;
    menu_button.hitboxHeight = height_units;
    menu_button.iconWidth = final_icon_units;
    menu_button.iconHeight = final_icon_units;
    menu_button.iconPadding = padding_units;
    top_hud_row?.invalidateLayout();
  }

  /**
   * Reserves a stable minimum footprint for the round/pause button.
   *
   * The sample set covers the current start label, Pause, Resume, and a
   * two-digit localized round-start label. Label changes are content-only and
   * reuse the footprint established here.
   *
   * Current Button retains fixed dimensions after construction, so this pass
   * sets them explicitly. That is treated as an engine implementation detail,
   * not as a content lifecycle.
   */
  function apply_round_button_legibility_minimums(): void {
    if (!rpButton) return;

    const scale = board_css_scale > 0 ? board_css_scale : 1;
    const label_samples = [
      rpButton.text,
      text('ui_pause'),
      text('ui_resume'),
      format_text('ui_td_round_start', { current: '99', total: '99' })
    ];
    const label_width_units = Math.max(
      ...label_samples.map(measure_button_label_units)
    );
    const desired_width = Math.max(
      label_width_units + ROUND_BUTTON_HORIZONTAL_PADDING_UNITS,
      MIN_HUD_BUTTON_CSS_PX / scale
    );
    const width_units = Math.min(
      desired_width,
      MAX_HUD_BUTTON_WIDTH_UNITS
    );
    const desired_height = Math.max(
      ROUND_BUTTON_BASE_HEIGHT_UNITS,
      MIN_HUD_BUTTON_CSS_PX / scale
    );
    const height_units = Math.min(
      desired_height,
      MAX_HUD_BUTTON_HEIGHT_UNITS
    );

    rpButton.width = width_units;
    rpButton.height = height_units;
    rpButton.hitboxWidth = width_units;
    rpButton.hitboxHeight = height_units;
    top_hud_row?.invalidateLayout();
  }

  /**
   * Sizes the standalone help button for the current canvas scale.
   *
   * Rare legibility pass only. The button is not in a layout container, so
   * this updates its own box and hitbox without reflowing the top HUD row.
   */
  function apply_help_button_legibility_minimums(): void {
    if (!help_button) return;

    const scale = board_css_scale > 0 ? board_css_scale : 1;
    const label_width_units = measure_button_label_units(help_button.text);
    const desired_width = Math.max(
      HELP_BUTTON_BASE_WIDTH_UNITS,
      label_width_units + HELP_BUTTON_HORIZONTAL_PADDING_UNITS,
      MIN_HUD_BUTTON_CSS_PX / scale
    );
    const width_units = Math.min(
      desired_width,
      MAX_HUD_BUTTON_WIDTH_UNITS
    );
    const desired_height = Math.max(
      HELP_BUTTON_BASE_HEIGHT_UNITS,
      MIN_HUD_BUTTON_CSS_PX / scale
    );
    const height_units = Math.min(
      desired_height,
      MAX_HUD_BUTTON_HEIGHT_UNITS
    );

    help_button.width = width_units;
    help_button.height = height_units;
    help_button.hitboxWidth = width_units;
    help_button.hitboxHeight = height_units;
  }

  /**
   * Creates the top HUD hierarchy once the readout, menu, and pause controls
   * exist.
   *
   * The row is bounded to the sidebar width so the copper readout, menu, and
   * pause controls wrap inside the sidebar instead of spanning the board.
   */
  function build_top_hud_hierarchy(): void {
    if (top_hud_row) return;
    if (!resourceText || !menu_button || !rpButton) return;

    copper_hud_column = new Column(0, 0);
    copper_hud_column.setGutter(COPPER_COLUMN_GUTTER);
    copper_hud_column.setAlign(LayoutAlign.CENTER);
    copper_hud_column.addChild(resourceText);
    if (livesText) copper_hud_column.addChild(livesText);

    top_hud_row = new Row(0, 0);
    top_hud_row.hud = true;
    top_hud_row.setWidth(HUD_ROW_WIDTH);
    top_hud_row.setWrap(true);
    top_hud_row.setGutter(HUD_GUTTER);
    top_hud_row.setLineGap(HUD_LINE_GAP);
    top_hud_row.setJustify(LayoutJustify.END);
    top_hud_row.setAlign(LayoutAlign.CENTER);
    top_hud_row.addChild(copper_hud_column);
    top_hud_row.addChild(menu_button);
    top_hud_row.addChild(rpButton);
  }

  /**
   * Positions the picker columns so their first row starts at the supplied
   * board-unit y coordinate.
   *
   * Below roughly 0.25 board CSS scale, the fixed 130-unit picker buttons plus
   * the measured HUD can exceed the board height. That extreme small-scale case
   * is accepted rather than clamped into overlapping the HUD.
   *
   * @param picker_top_units - Desired top edge of the picker columns
   */
  function position_picker_columns_for_canvas_size(
    picker_top_units: number
  ): void {
    if (towerColumn) {
      towerColumn.layout();
      towerColumn.y = picker_top_units + towerColumn.height / 2;
      towerColumn.layout();
    }
    if (unitColumn) {
      unitColumn.layout();
      unitColumn.y = picker_top_units + unitColumn.height / 2;
      unitColumn.layout();
    }
  }

  /**
   * Reflows the top HUD row, anchors it to the sidebar, and moves the picker
   * columns below it.
   *
   * The row height is measured before its vertical anchor is applied. Moving
   * the row with setLocation keeps its attached children in sync.
   *
   * Rare canvas-size pass only.
   */
  function position_top_hud_for_canvas_size(): void {
    if (!top_hud_row || !copper_hud_column) return;

    top_hud_row.x = BW - SIDEBAR_W / 2;
    top_hud_row.layout();
    const row_y = HUD_TOP_MARGIN + top_hud_row.height / 2;
    top_hud_row.setLocation(top_hud_row.x, row_y);

    const hud_bottom = HUD_TOP_MARGIN + top_hud_row.height;
    position_picker_columns_for_canvas_size(
      Math.max(PICKER_TOP_BASE, hud_bottom + PICKER_TOP_GAP)
    );
  }

  /**
   * Anchors the help button immediately left of the copper readout.
   *
   * Rare canvas-size pass only; must run after the top HUD row and copper
   * column have final geometry. At extreme scales the button is clamped to
   * the sidebar's left edge, matching the HUD's existing extreme-scale
   * compromises.
   */
  function position_help_button_for_canvas_size(): void {
    if (!help_button || !copper_hud_column) return;

    const copper_left =
      copper_hud_column.x - copper_hud_column.getLayoutVisualWidth() / 2;
    const sidebar_left = BW - SIDEBAR_W;
    const available_width = Math.max(
      0,
      copper_left - HELP_BUTTON_GAP_UNITS - sidebar_left
    );
    if (available_width < help_button.width) {
      help_button.width = Math.max(
        HELP_BUTTON_MIN_WIDTH_UNITS,
        available_width
      );
      help_button.hitboxWidth = help_button.width;
    }

    const desired_x =
      copper_left - HELP_BUTTON_GAP_UNITS - help_button.width / 2;
    help_button.x = Math.max(
      desired_x,
      sidebar_left + help_button.width / 2
    );
    help_button.y = resourceText
      ? resourceText.y
      : (top_hud_row?.y ?? (HUD_TOP_MARGIN + help_button.height / 2));
  }

  /**
   * Anchors the tour replay button immediately left of Help.
   *
   * Rare canvas-size pass only. The button mirrors Help's current legibility
   * size and hides when the sidebar has no room for a second control.
   */
  function position_tour_button_for_canvas_size(): void {
    if (!tour_button || !help_button) return;

    tour_button.width = help_button.width;
    tour_button.height = help_button.height;
    tour_button.hitboxWidth = help_button.hitboxWidth;
    tour_button.hitboxHeight = help_button.hitboxHeight;
    tour_button.y = help_button.y;

    const sidebar_left = BW - SIDEBAR_W;
    const desired_x =
      help_button.x - help_button.width / 2 - HELP_BUTTON_GAP_UNITS -
      tour_button.width / 2;
    const min_x = sidebar_left + tour_button.width / 2;
    if (desired_x < min_x) {
      tour_button.visible = false;
      return;
    }
    tour_button.x = desired_x;
    tour_button.visible = sidebar_visible;
  }

  /**
   * Applies canvas-size legibility minimums and reflows the HUD.
   *
   * This is the only rare legibility pass. Call it at initial HUD setup and
   * when the canvas HTML element's displayed size changes (including through
   * orientation). It assumes the top HUD is displayed and never changes
   * dynamic content text. Content updates call the `set_*_display()` helpers
   * instead.
   */
  function apply_canvas_size_layout(): void {
    apply_copper_legibility_minimums();
    apply_lives_legibility_minimums();
    apply_menu_button_legibility_minimums();
    apply_round_button_legibility_minimums();
    apply_help_button_legibility_minimums();
    position_top_hud_for_canvas_size();
    position_help_button_for_canvas_size();
    position_tour_button_for_canvas_size();
  }

  /**
   * Updates the copper readout content directly.
   *
   * Frequent content path: does not apply minimums, size the menu or pause
   * button, lay out the HUD row, or move the picker columns.
   */
  function set_copper_display(): void {
    if (!resourceText) return;
    if (!resourceText.inlineImages?.copper) {
      resourceText.setInlineImages({
        copper: {
          image: get_copper_coin_image(),
          width: BASE_COIN_UNITS,
          height: BASE_COIN_UNITS
        }
      });
    }
    resourceText.setText(`{img:copper} ${currentGold}`);
  }

  /**
   * Updates the lives readout content directly.
   *
   * Frequent content path: does not create, size, or remove the readout.
   */
  function set_lives_display(): void {
    if (!livesText) return;
    livesText.setText(format_lives_label());
  }

  /**
   * Updates the round/pause button label and background colour directly.
   *
   * Frequent content path: the rare legibility pass reserves enough width for
   * every expected label, so changing the label never resizes the button or
   * reflows the HUD.
   *
   * @param label - New localized label
   * @param color - New button background colour
   */
  function set_round_button_display(label: string, color: string): void {
    if (!rpButton) return;
    rpButton.setText(label);
    rpButton.color = color;
  }

  /**
   * Formats a text template with the supplied tokens.
   *
   * @param text_id - Text-system id
   * @param tokens - Placeholder values
   * @returns Localized formatted text
   */
  function format_text(
    text_id: string,
    tokens: Record<string, string | number> = {}
  ): string {
    return apply_text_tokens(text(text_id), tokens);
  }

  /**
   * Returns a mob's authored visual width in board units (not the padded
   * draw width installed on the EnemyClass for anchor rendering).
   *
   * @param mob_id - Mob config id.
   * @returns Authored visual width, falling back to 40.
   */
  function mob_visual_width(mob_id: string): number {
    const geometry = mob_sprite_geometry_map.get(mob_id);
    if (geometry) return geometry.visual_width;
    return mobConfigs.get(mob_id)?.width ?? 40;
  }

  /**
   * Computes the common draw layer for player-owned towers and soldiers.
   *
   * Enemy objects use their hit points as their z-index, so one above the
   * highest configured enemy HP keeps every player piece on top.
   *
   * @param mobs - Level mob configuration
   * @returns The player-piece z-index
   */
  function compute_player_piece_z_index(mobs: Record<string, MobConfig>): number {
    const highest_enemy_hp = Object.values(mobs).reduce(
      (highest, mob) => Math.max(highest, mob.hp || 20),
      0
    );
    return highest_enemy_hp + 1;
  }

  /**
   * Puts a player-owned tower or soldier on the player draw layer.
   *
   * @param obj - Player piece game object
   */
  function mark_player_piece(obj: GameObject): void {
    obj.zIndex = player_piece_z_index;
  }

  /**
   * Builds the pre-round button label, e.g. `Start 2/4`.
   *
   * @returns Localized start-round label
   */
  function format_round_start_label(): string {
    return format_text('ui_td_round_start', {
      current: String(currentRound),
      total: String(totalRounds)
    });
  }

  /**
   * Sets the round/pause button back to its pre-round state.
   *
   * Content-only: reuses the footprint reserved by the rare legibility pass.
   */
  function set_round_start_label(): void {
    set_round_button_display(format_round_start_label(), '#2D7A2D');
  }

  /**
   * Builds the lives label for the current lives count.
   *
   * @returns Localized lives label
   */
  function format_lives_label(): string {
    return format_text('ui_td_lives', { lives: String(currentLives) });
  }

  /**
   * Resolves a targeting mode label through the text system.
   *
   * @param mode - Targeting mode id
   * @returns Localized label
   */
  function targeting_label(mode: string): string {
    return text(`ui_td_target_${mode}`) || mode;
  }

  /**
   * Resolves a picker piece name through the text system.
   *
   * @param id - Tower/unit config id
   * @returns Localized piece name
   */
  function piece_name(id: string): string {
    return (
      text(`ui_td_tower_${id}_name`) ||
      text(`ui_td_unit_${id}_name`) ||
      id
    );
  }

  /**
   * Builds the centered picker button label for a piece. The cost is drawn
   * separately in the button's top-right corner.
   *
   * @param id - Tower/unit config id
   * @returns Localized picker label
   */
  function piece_label(id: string): string {
    return format_text('ui_td_piece_label', {
      name: piece_name(id)
    });
  }

  /**
   * Formats the top-right affordability badge for a picker button.
   *
   * @param cost - Level-1 gold cost
   * @returns Localized cost label, including the configured suffix
   */
  function format_piece_cost(cost: number): string {
    return format_text('ui_td_piece_cost', {
      cost: String(cost),
      suffix: td_cost_suffix
    });
  }

  /**
   * Checks whether an object and all its attached ancestors are visible.
   *
   * SimpleGame keeps its equivalent helper private, so the afterDraw overlay
   * uses this local copy to stay in sync with the engine's draw pass.
   *
   * @param obj - Game object to test
   * @returns True when the object and every ancestor are visible
   */
  function is_game_object_visible_in_chain(obj: GameObject): boolean {
    let current: GameObject | null = obj;
    while (current) {
      if (!current.visible) return false;
      current = current.attachedTo;
    }
    return true;
  }

  /**
   * Resolves a projectile/flask name through the text system.
   *
   * @param id - Projectile config id
   * @returns Localized projectile name
   */
  function projectile_name(id: string): string {
    return text(`ui_td_projectile_${id}_name`) || id;
  }

  /**
   * Loads the localized error for a text id.
   *
   * @param text_id - Error text id
   * @returns Localized message, or empty string
   */
  async function localized_error(text_id: string): Promise<string> {
    try {
      const texts = await loadTexts([text_id]);
      return texts[text_id] ?? '';
    } catch {
      return '';
    }
  }

  /**
   * Loads all Tower Defense text, including names for the pieces and
   * projectiles present in this session.
   *
   * @param data - Kickoff data containing the current config ids
   */
  async function load_td_texts(data: TDRoundKickoffResponse): Promise<void> {
    const ids = new Set<string>(TD_TEXT_IDS);

    const towers = (data as any)?.towers?.towers ?? {};
    const units = (data as any)?.units?.units ?? {};
    const projectiles = (data as any)?.projectiles?.projectiles ?? {};

    for (const id of Object.keys(towers)) ids.add(`ui_td_tower_${id}_name`);
    for (const id of Object.keys(units)) ids.add(`ui_td_unit_${id}_name`);
    for (const id of Object.keys(projectiles)) ids.add(`ui_td_projectile_${id}_name`);

    try {
      td_texts = await loadTexts([...ids]);
    } catch (e) {
      console.error('[TD] Failed to load text:', e);
      td_texts = {};
    }
  }

  /**
   * Draws the muted red tint and border over an unaffordable picker button.
   *
   * @param ctx - Canvas context
   * @param btn - Picker button
   */
  function draw_unaffordable_button_tint(
    ctx: CanvasRenderingContext2D,
    btn: Button
  ): void {
    const x = btn.x - btn.width / 2;
    const y = btn.y - btn.height / 2;
    const radius = 4;

    // Dark red-grey tint over the already-gray disabled button.
    ctx.fillStyle = 'rgba(52, 29, 31, 0.32)';
    ctx.beginPath();
    ctx.roundRect(x, y, btn.width, btn.height, radius);
    ctx.fill();

    // Muted inset border.
    ctx.strokeStyle = 'rgba(122, 58, 60, 0.9)';
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.roundRect(x + 2, y + 2, btn.width - 4, btn.height - 4, radius);
    ctx.stroke();
  }

  /**
   * Draws the cost badge in a picker button's top-right corner.
   *
   * @param ctx - Canvas context
   * @param btn - Picker button
   * @param cost_text - Formatted cost text
   * @param ink - Resolved cost-badge ink style
   */
  function draw_piece_cost_label(
    ctx: CanvasRenderingContext2D,
    btn: Button,
    cost_text: string,
    ink: td_ink_style
  ): void {
    ctx.save();
    ctx.font = `bold ${PIECE_COST_FONT_SIZE}px Arial, Helvetica, sans-serif`;
    ctx.textAlign = 'right';
    ctx.textBaseline = 'top';

    const right = btn.x + btn.width / 2 - PIECE_COST_INSET_X;
    const top = btn.y - btn.height / 2 + PIECE_COST_INSET_Y;

    draw_td_text_with_ink(ctx, cost_text, right, top, ink);
    ctx.restore();
  }

  /**
   * Draws the top-right cost badges and affordability cues over visible
   * picker buttons. The overlay is skipped whenever the sidebar is hidden.
   *
   * @param ctx - Canvas context supplied by afterDraw
   * @param offset_x - Current camera x offset
   * @param offset_y - Current camera y offset
   */
  function draw_piece_button_overlays(
    ctx: CanvasRenderingContext2D,
    offset_x: number,
    offset_y: number
  ): void {
    if (!sidebar_visible) return;

    const cost_ink = resolve_td_ink(td_hud_theme, 'cost_badge');
    const unaffordable_ink = td_hud_theme.ink.danger ?? cost_ink;

    ctx.save();
    ctx.translate(-offset_x, -offset_y);

    for (const [id, btn] of unitButtons) {
      if (!is_game_object_visible_in_chain(btn)) continue;

      const cfg = pieceConfigs.get(id);
      const cost = cfg?.cost?.[0]?.gold || 0;
      const unaffordable = currentGold < cost;

      if (unaffordable) draw_unaffordable_button_tint(ctx, btn);
      draw_piece_cost_label(
        ctx,
        btn,
        format_piece_cost(cost),
        unaffordable ? unaffordable_ink : cost_ink
      );
    }

    ctx.restore();
  }

  /**
   * Returns whether a computed fit matches the canvas CSS size already applied.
   *
   * Exact comparison is safe because fit_canvas_contain() derives both
   * dimensions from integer clientWidth/clientHeight values. If a fractional
   * shell-size source is introduced later, add an explicit tolerance here.
   *
   * @param fit - Newly computed canvas fit
   * @returns True when the width and height are both unchanged
   */
  function canvas_fit_size_matches_last_applied(fit: canvas_fit): boolean {
    return (
      last_applied_canvas_fit !== null &&
      last_applied_canvas_fit.width === fit.width &&
      last_applied_canvas_fit.height === fit.height
    );
  }

  /**
   * Applies a changed canvas fit and runs the rare HUD legibility pass.
   *
   * The fit is recorded after the canvas style and board scale are updated, so
   * the cache describes the size actually applied. The explicit setup pass in
   * setupGame() remains independent because a newly built HUD must be sized
   * even when a fit was already applied.
   *
   * @param fit - New canvas fit to apply
   */
  function apply_canvas_fit(fit: canvas_fit): void {
    if (!canvasEl) return;
    canvasEl.style.width = `${fit.width}px`;
    canvasEl.style.height = `${fit.height}px`;
    board_css_scale = fit.width > 0 ? fit.width / BW : 1;
    last_applied_canvas_fit = { width: fit.width, height: fit.height };
    apply_canvas_size_layout();
    if (isPaused()) redraw();
  }

  /**
   * Fits the canvas inside the current mini-game shell, preserving aspect.
   *
   * Viewport observers can fire on non-size events such as visualViewport
   * scrolling. Returning before any style write or HUD work when the computed
   * fit is unchanged keeps the rare legibility pass rare.
   */
  function fit_canvas_to_viewport(): void {
    const shell = get(viewport_context.shell);
    if (!shell || !canvasEl) return;
    const fit = fit_canvas_contain(shell.clientWidth, shell.clientHeight, BW / BH);
    if (canvas_fit_size_matches_last_applied(fit)) return;
    apply_canvas_fit(fit);
  }

  /**
   * Maps a raw client pointer position into board units for the native
   * placement listeners.
   *
   * The engine's own input path uses the installed transform, but these native
   * mousedown/mouseup listeners bypass it. Handling the rotated case here keeps
   * drag-to-place consistent with the engine's pointer mapping.
   *
   * @param client_x - Physical viewport x coordinate
   * @param client_y - Physical viewport y coordinate
   * @returns Board point, or null when the pointer is outside the canvas
   */
  function client_point_to_board(
    client_x: number,
    client_y: number
  ): { x: number; y: number } | null {
    if (!canvasEl) return null;

    let local: { x: number; y: number } | null;
    if (rotated_view && shell_element) {
      local = physical_to_canvas_point(
        client_x,
        client_y,
        shell_element,
        canvasEl
      );
    } else {
      const rect = canvasEl.getBoundingClientRect();
      local = { x: client_x - rect.left, y: client_y - rect.top };
    }
    if (!local) return null;

    const css_width = canvasEl.clientWidth;
    const css_height = canvasEl.clientHeight;
    if (css_width <= 0 || css_height <= 0) return null;
    if (
      local.x < 0 ||
      local.y < 0 ||
      local.x > css_width ||
      local.y > css_height
    ) {
      return null;
    }

    return {
      x: (local.x / css_width) * BW,
      y: (local.y / css_height) * BH
    };
  }

  // ============================================================
  // Helpers
  // ============================================================

  function pointInCircle(px: number, py: number, cx: number, cy: number, r: number): boolean {
    const dx = px - cx, dy = py - cy;
    return dx * dx + dy * dy <= r * r;
  }

  function pointInPolygon(px: number, py: number, verts: Position2D[]): boolean {
    let inside = false;
    for (let i = 0, j = verts.length - 1; i < verts.length; j = i++) {
      const xi = verts[i].x, yi = verts[i].y, xj = verts[j].x, yj = verts[j].y;
      if ((yi > py) !== (yj > py) && px < (xj - xi) * (py - yi) / (yj - yi) + xi) inside = !inside;
    }
    return inside;
  }

  function generatePathBuffers(path: any, bufferR: number): { cx: number; cy: number; r: number }[] {
    const zones: { cx: number; cy: number; r: number }[] = [];
    const wps = path.waypoints || [];
    for (let i = 0; i < wps.length; i++) {
      zones.push({ cx: wps[i].x, cy: wps[i].y, r: bufferR });
      if (i > 0) {
        const px = wps[i - 1].x, py = wps[i - 1].y;
        const cx = wps[i].x, cy = wps[i].y;
        const segLen = Math.hypot(cx - px, cy - py);
        const steps = Math.ceil(segLen / (bufferR * 0.6));
        for (let s = 1; s < steps; s++) {
          const t = s / steps;
          zones.push({ cx: px + (cx - px) * t, cy: py + (cy - py) * t, r: bufferR });
        }
      }
    }
    return zones;
  }

  /**
   * Returns a piece's displayed sprite width, defaulting to 48 board units.
   *
   * @param piece - Piece config.
   * @returns Display width in board units.
   */
  function piece_width(piece: PieceConfig): number {
    return piece.width || 48;
  }

  /**
   * Returns a piece's displayed sprite height, defaulting to 48 board units.
   *
   * @param piece - Piece config.
   * @returns Display height in board units.
   */
  function piece_height(piece: PieceConfig): number {
    return piece.height || 48;
  }

  /**
   * Returns a piece's normalized anchor, defaulting to bottom-centre.
   *
   * @param piece - Piece config.
   * @returns Normalized anchor coordinates.
   */
  function piece_anchor_for(piece: PieceConfig): piece_anchor {
    return resolve_piece_anchor(piece);
  }

  /**
   * Returns the horizontal visual-centre-to-logical-anchor offset.
   *
   * @param piece - Piece config.
   * @returns Offset in board units.
   */
  function piece_origin_x_for(piece: PieceConfig): number {
    return piece_origin_x(piece_width(piece), piece_anchor_for(piece));
  }

  /**
   * Returns the vertical visual-centre-to-logical-anchor offset.
   *
   * @param piece - Piece config.
   * @returns Offset in board units.
   */
  function piece_origin_y_for(piece: PieceConfig): number {
    return piece_origin_y(piece_height(piece), piece_anchor_for(piece));
  }

  /**
   * Returns the logical anchor x for a placed piece.
   *
   * @param tower - Runtime piece.
   * @returns Logical anchor x in board units.
   */
  function piece_logical_x(tower: PlayerCombatant): number {
    return tower.obj.x + tower.originX;
  }

  /**
   * Returns the logical anchor y for a placed piece.
   *
   * @param tower - Runtime piece.
   * @returns Logical anchor y in board units.
   */
  function piece_logical_y(tower: PlayerCombatant): number {
    return tower.obj.y + tower.originY;
  }

  /**
   * Checks whether a logical placement point is blocked by exclusion zones,
   * the path corridor, or another placed piece.
   *
   * @param x - Logical x in board units.
   * @param y - Logical y in board units.
   * @param unitTypeId - Piece config id being placed or dragged.
   * @param movingObj - Object excluded from its own collision check while dragging.
   * @returns True when the position is blocked.
   */
  function isBlocked(x: number, y: number, unitTypeId: string, movingObj?: GameObject): boolean {
    for (const z of exclusionZones) {
      if (z.type === 'circle' && pointInCircle(x, y, z.centerX, z.centerY, z.radius)) return true;
      if (z.type === 'polygon' && z.vertices) {
        if (pointInPolygon(x, y, z.vertices as Position2D[])) return true;
      }
    }
    const piece = pieceConfigs.get(unitTypeId);
    const placingR = piece?.exclusion_radius || 0;
    const pathClearance = piece?.path_clearance;
    for (const pb of pathBuffers) {
      const effectiveR = pathClearance != null
        ? Math.max(0, pathClearance - PATH_CLEARANCE_BOUNDARY_TOLERANCE)
        : Math.max(pb.r, placingR / 2);
      if (pointInCircle(x, y, pb.cx, pb.cy, effectiveR)) return true;
    }
    for (const t of activeCombatants) {
      if (t.obj === movingObj) continue;
      const tR = t.piece.exclusion_radius || 0;
      const r = Math.max(tR, placingR);
      if (r > 0 && Math.hypot(piece_logical_x(t) - x, piece_logical_y(t) - y) < r) return true;
    }
    return false;
  }


  function pickBranch(intersection: any): string | null {
    if (!intersection?.branches?.length) return null;
    const totalW = intersection.branches.reduce((s: number, b: any) => s + b.weight, 0);
    let r = Math.random() * totalW;
    for (const b of intersection.branches) {
      r -= b.weight;
      if (r <= 0) return b.path_id;
    }
    return intersection.branches[0]?.path_id || null;
  }

  function closestPointOnSegment(px: number, py: number, ax: number, ay: number, bx: number, by: number): { x: number; y: number } {
    const dx = bx - ax, dy = by - ay;
    const lenSq = dx * dx + dy * dy;
    if (lenSq === 0) return { x: ax, y: ay };
    let t = ((px - ax) * dx + (py - ay) * dy) / lenSq;
    t = Math.max(0, Math.min(1, t));
    return { x: ax + t * dx, y: ay + t * dy };
  }

  function findNearestPathSegInfo(px: number, py: number): { seg: { ax: number; ay: number; bx: number; by: number }; point: { x: number; y: number }; dist: number } | null {
    let best: any = null;
    let bestDist = Infinity;
    for (const seg of pathSegments) {
      const pt = closestPointOnSegment(px, py, seg.ax, seg.ay, seg.bx, seg.by);
      const d = Math.hypot(pt.x - px, pt.y - py);
      if (d < bestDist) {
        bestDist = d;
        best = { seg, point: pt, dist: d };
      }
    }
    return best;
  }

  /**
   * Returns the minimum legal distance from a path centerline for a piece.
   *
   * @param piece - Piece config for the unit being placed.
   * @returns Clearance in board units.
   */
  function path_clearance_for_piece(piece: PieceConfig): number {
    if (piece.path_clearance != null) return piece.path_clearance;
    return Math.max(PATH_BUFFER_RADIUS, (piece.exclusion_radius || 0) / 2)
      + PATH_SNAP_CLEARANCE_EPSILON;
  }

  /**
   * Validates a candidate foot position against board bounds and placement rules.
   *
   * @param x - Candidate foot x in board units.
   * @param y - Candidate foot y in board units.
   * @param unit_id - Piece config id being placed or dragged.
   * @param moving_obj - Object excluded from its own collision check while dragging.
   * @returns True when the position is inside the board and not blocked.
   */
  function is_snap_position_valid(
    x: number,
    y: number,
    unit_id: string,
    moving_obj?: GameObject
  ): boolean {
    if (x < 0 || y < 0 || x >= BW || y >= BH) return false;
    return !isBlocked(x, y, unit_id, moving_obj);
  }

  /**
   * Resolves a snap for a piece on the pointer-selected side.
   *
   * @param unit_id - Piece config id being placed or dragged.
   * @param raw_x - Pointer/raw foot x in board units.
   * @param raw_y - Pointer/raw foot y in board units.
   * @param allowed_side - Side selected from the pointer position.
   * @param max_distance - Engage or release distance in board units.
   * @param moving_obj - Object excluded from its own collision check while dragging.
   * @returns Raw or snapped foot position with metadata.
   */
  function resolve_snap_for_piece(
    unit_id: string,
    raw_x: number,
    raw_y: number,
    allowed_side: -1 | 1,
    max_distance: number,
    moving_obj?: GameObject
  ): path_snap_result {
    const piece = pieceConfigs.get(unit_id);
    const snap_distance = piece?.path_snap_distance || 0;
    if (!piece || snap_distance <= 0) {
      return { x: raw_x, y: raw_y, snapped: false, side: 0, segment_index: null };
    }
    const clearance = path_clearance_for_piece(piece);
    return resolve_path_snap(
      raw_x,
      raw_y,
      pathSegments,
      clearance,
      max_distance,
      allowed_side,
      (x, y) => is_snap_position_valid(x, y, unit_id, moving_obj)
    );
  }

  /**
   * Finds the nearest path side for a pointer position.
   *
   * @param raw_x - Pointer x in board units.
   * @param raw_y - Pointer y in board units.
   * @returns Nearest side, centerline distance, and segment index.
   */
  function probe_snap_side(raw_x: number, raw_y: number): path_side_probe {
    return probe_path_side(
      raw_x,
      raw_y,
      pathSegments,
      PATH_SNAP_SIDE_DEAD_ZONE
    );
  }

  /**
   * Resolves the ghost preview position for a unit.
   *
   * @param unit_id - Piece config id being previewed.
   * @param raw_x - Raw pointer/foot x in board units.
   * @param raw_y - Raw pointer/foot y in board units.
   * @returns Foot position to render.
   */
  function preview_piece_foot(
    unit_id: string,
    raw_x: number,
    raw_y: number
  ): { x: number; y: number } {
    const piece = pieceConfigs.get(unit_id);
    const snap_distance = piece?.path_snap_distance || 0;
    if (!piece || snap_distance <= 0) {
      return { x: raw_x, y: raw_y };
    }
    const probe = probe_snap_side(raw_x, raw_y);
    const allowed_side: -1 | 1 = probe.side !== 0
      ? probe.side
      : (preview_snap_side || 1);
    const result = resolve_snap_for_piece(
      unit_id,
      raw_x,
      raw_y,
      allowed_side,
      snap_distance
    );
    preview_snap_side = result.snapped ? result.side : allowed_side;
    return { x: result.x, y: result.y };
  }

  /**
   * Clears path-snap hysteresis state for a piece.
   *
   * @param tower - Runtime piece whose snap state should be reset.
   */
  function clear_path_snap_state(tower: PlayerCombatant): void {
    tower._path_snap_active = false;
    tower._path_snap_side = 0;
    tower._path_snap_foot_x = undefined;
    tower._path_snap_foot_y = undefined;
  }

  /**
   * Captures the pointer's offset from a placed piece's logical foot when its
   * drag engages, and initializes the displayed candidate at the original foot.
   * The sprite stays in place until pointer movement resolves a new candidate.
   *
   * @param tower - Runtime piece whose drag is starting.
   * @returns Initial drag state anchored to the current foot.
   */
  function capture_drag_placement_state(tower: PlayerCombatant): drag_placement_state {
    const pointer = getMousePosition();
    const foot_x = piece_logical_x(tower);
    const foot_y = piece_logical_y(tower);
    return {
      grab_offset_x: pointer.x - foot_x,
      grab_offset_y: pointer.y - foot_y,
      candidate_foot_x: foot_x,
      candidate_foot_y: foot_y,
      candidate_valid: is_snap_position_valid(
        foot_x,
        foot_y,
        tower.configId,
        tower.obj
      ),
      candidate_snapped: false,
    };
  }

  /**
   * Resolves the logical foot candidate for the current pointer without
   * manipulating the sprite position or validating the result.
   *
   * @param tower - Runtime piece being dragged; owns grab offset and snap state.
   * @param pointer_x - Current pointer x in board units.
   * @param pointer_y - Current pointer y in board units.
   * @returns Candidate foot position and whether path snapping selected it.
   */
  function resolve_drag_candidate_foot(
    tower: PlayerCombatant,
    pointer_x: number,
    pointer_y: number
  ): { x: number; y: number; snapped: boolean } {
    const drag_state = tower._drag_state;
    if (!drag_state) {
      return { x: pointer_x, y: pointer_y, snapped: false };
    }
    const raw_x = pointer_x - drag_state.grab_offset_x;
    const raw_y = pointer_y - drag_state.grab_offset_y;
    const piece = pieceConfigs.get(tower.configId);
    const snap_distance = piece?.path_snap_distance || 0;
    if (!piece || snap_distance <= 0) {
      return { x: raw_x, y: raw_y, snapped: false };
    }

    const probe = probe_snap_side(raw_x, raw_y);
    const current_side = tower._path_snap_side ?? 0;
    const pointer_side = probe.side !== 0 ? probe.side : current_side;
    const max_distance = (tower._path_snap_active ?? false)
      ? snap_distance * PATH_SNAP_RELEASE_FACTOR
      : snap_distance;

    if (probe.distance > max_distance) {
      clear_path_snap_state(tower);
      return { x: raw_x, y: raw_y, snapped: false };
    }

    const allowed_side: -1 | 1 = pointer_side !== 0
      ? pointer_side
      : (current_side || 1);
    const result = resolve_snap_for_piece(
      tower.configId,
      raw_x,
      raw_y,
      allowed_side,
      max_distance,
      tower.obj
    );

    if (result.snapped) {
      tower._path_snap_active = true;
      tower._path_snap_side = result.side;
      tower._path_snap_foot_x = result.x;
      tower._path_snap_foot_y = result.y;
      return { x: result.x, y: result.y, snapped: true };
    }

    if (
      tower._path_snap_active &&
      tower._path_snap_foot_x != null &&
      tower._path_snap_foot_y != null &&
      is_snap_position_valid(
        tower._path_snap_foot_x,
        tower._path_snap_foot_y,
        tower.configId,
        tower.obj
      )
    ) {
      return {
        x: tower._path_snap_foot_x,
        y: tower._path_snap_foot_y,
        snapped: true,
      };
    }

    clear_path_snap_state(tower);
    return { x: raw_x, y: raw_y, snapped: false };
  }

  /**
   * Resolves, validates, stores, and displays the current drag candidate. The
   * sprite center is always derived from the candidate foot so display,
   * validity, and landings share one placement point.
   *
   * @param tower - Runtime piece being dragged.
   */
  function refresh_drag_candidate(tower: PlayerCombatant): void {
    const drag_state = tower._drag_state;
    if (!drag_state) return;
    const pointer = getMousePosition();
    const resolved = resolve_drag_candidate_foot(tower, pointer.x, pointer.y);
    drag_state.candidate_foot_x = resolved.x;
    drag_state.candidate_foot_y = resolved.y;
    drag_state.candidate_snapped = resolved.snapped;
    drag_state.candidate_valid = is_snap_position_valid(
      resolved.x,
      resolved.y,
      tower.configId,
      tower.obj
    );
    tower.obj.x = resolved.x - tower.originX;
    tower.obj.y = resolved.y - tower.originY;
  }

  /**
   * Restores a dragged piece's sprite to the center captured at drag start.
   *
   * @param tower - Runtime piece whose drag should be rejected.
   */
  function restore_drag_origin(tower: PlayerCombatant): void {
    const drag_var = tower.obj.var as DragObjVar;
    tower.obj.x = drag_var._dragOrigX;
    tower.obj.y = drag_var._dragOrigY;
  }

  /**
   * Commits the displayed drag candidate without reinterpreting the pointer or
   * resolving a fresh snap. The original center is restored when the displayed
   * candidate is illegal.
   *
   * @param tower - Runtime piece whose drag is ending.
   * @returns True when the displayed candidate was committed.
   */
  function commit_drag_candidate(tower: PlayerCombatant): boolean {
    const drag_state = tower._drag_state;
    if (
      drag_state &&
      is_snap_position_valid(
        drag_state.candidate_foot_x,
        drag_state.candidate_foot_y,
        tower.configId,
        tower.obj
      )
    ) {
      tower.obj.x = drag_state.candidate_foot_x - tower.originX;
      tower.obj.y = drag_state.candidate_foot_y - tower.originY;
      return true;
    }
    restore_drag_origin(tower);
    return false;
  }

  /**
   * Clears all transient state for an active placed-unit drag.
   *
   * @param tower - Runtime piece whose drag state should be discarded.
   */
  function clear_drag_placement_state(tower: PlayerCombatant): void {
    tower._drag_state = undefined;
    clear_path_snap_state(tower);
  }

  /**
   * Attaches the shared drag/snap lifecycle to a placed soldier. TowerDefense
   * owns the sprite position during a drag so the logical foot, not the sprite
   * center, follows the grab-adjusted pointer.
   *
   * @param tower - Runtime piece that should become draggable.
   */
  function attach_unit_drag_handlers(tower: PlayerCombatant): void {
    const obj = tower.obj;
    obj.draggable = true;
    obj.dragFollowsCursor = false;
    obj.canDrag = () => !roundStarted;
    obj.onDragStart(0, () => {
      (obj.var as DragObjVar)._dragOrigX = obj.x;
      (obj.var as DragObjVar)._dragOrigY = obj.y;
      clear_path_snap_state(tower);
      tower._drag_state = capture_drag_placement_state(tower);
    });
    obj.onDrag(0, () => {
      refresh_drag_candidate(tower);
    });
    obj.onDragEnd(0, () => {
      commit_drag_candidate(tower);
      clear_drag_placement_state(tower);
      cachePathSegTargets(tower, tower.piece.range || 0.2);
      recompute_wave_gold();
      dirty = true;
      savePlacements();
    });
  }

  /**
   * Returns the [t0, t1] parameter range of a segment that falls within
   * a circle of given radius centered at (cx, cy). t ∈ [0,1] along the
   * segment. Returns null if no portion is inside the circle.
   */
  function segmentCircleRange(
    ax: number, ay: number, bx: number, by: number,
    cx: number, cy: number, radius: number
  ): [number, number] | null {
    const vx = bx - ax, vy = by - ay;
    const wx = ax - cx, wy = ay - cy;
    const a = vx * vx + vy * vy;
    const b = 2 * (wx * vx + wy * vy);
    const c = wx * wx + wy * wy - radius * radius;
    if (a === 0) {
      // Degenerate segment (point)
      return c <= 0 ? [0, 1] : null;
    }
    const disc = b * b - 4 * a * c;
    if (disc < 0) return null;
    const sqrtDisc = Math.sqrt(disc);
    let t0 = (-b - sqrtDisc) / (2 * a);
    let t1 = (-b + sqrtDisc) / (2 * a);
    t0 = Math.max(0, t0);
    t1 = Math.min(1, t1);
    return t0 <= t1 ? [t0, t1] : null;
  }

  function pick_weighted_branch(branches: { pathId: string; weight: number }[]): { pathId: string; weight: number } {
    const total = branches.reduce((s, b) => s + b.weight, 0);
    let roll = Math.random() * total;
    for (const b of branches) {
      roll -= b.weight;
      if (roll <= 0) return b;
    }
    return branches[branches.length - 1];
  }

  function find_next_waypoint(wps: { x: number; y: number }[], startIdx: number, cx: number, cy: number, delta: number = 5): number {
    for (let i = startIdx; i < wps.length; i++) {
      if (Math.hypot(wps[i].x - cx, wps[i].y - cy) > delta) return i;
    }
    return wps.length;
  }

  function cachePathSegTargets(t: PlayerCombatant, range: number) {
    const cache: { seg: { ax: number; ay: number; bx: number; by: number }; dist: number; t0: number; t1: number }[] = [];
    const cx = piece_logical_x(t), cy = piece_logical_y(t);
    for (const seg of pathSegments) {
      const tr = segmentCircleRange(seg.ax, seg.ay, seg.bx, seg.by, cx, cy, range);
      if (!tr) continue;
      const pt = closestPointOnSegment(cx, cy, seg.ax, seg.ay, seg.bx, seg.by);
      const dist = Math.hypot(pt.x - cx, pt.y - cy);
      cache.push({ seg, dist, t0: tr[0], t1: tr[1] });
    }
    t._pathSegCache = cache;
  }

  function getWeightedPathTarget(t: PlayerCombatant): { x: number; y: number } | null {
    const cache = t._pathSegCache;
    if (!cache || cache.length === 0) {
      // Fallback: nearest point on any path
      const info = findNearestPathSegInfo(piece_logical_x(t), piece_logical_y(t));
      return info ? info.point : null;
    }
    let totalWeight = 0;
    const weights: number[] = [];
    for (const entry of cache) {
      const w = 1 / (entry.dist + 1);
      weights.push(w);
      totalWeight += w;
    }
    let r = Math.random() * totalWeight;
    for (let i = 0; i < cache.length; i++) {
      r -= weights[i];
      if (r <= 0) {
        const entry = cache[i];
        const tParam = entry.t0 + Math.random() * (entry.t1 - entry.t0);
        return {
          x: entry.seg.ax + tParam * (entry.seg.bx - entry.seg.ax),
          y: entry.seg.ay + tParam * (entry.seg.by - entry.seg.ay)
        };
      }
    }
    // Fallback (shouldn't reach here)
    const last = cache[cache.length - 1];
    const tParam = last.t0 + Math.random() * (last.t1 - last.t0);
    return {
      x: last.seg.ax + tParam * (last.seg.bx - last.seg.ax),
      y: last.seg.ay + tParam * (last.seg.by - last.seg.ay)
    };
  }

  function spawnGroundPool(x: number, y: number, aeConfig: AreaEffectConfig, _targetX: number, _targetY: number) {
    const radiusPx = aeConfig.radius;  // area_effect.radius in board units
    const clsName = `pool_${aeConfig.id}`;
    let cls = poolClasses[clsName];
    if (!cls) {
      cls = new GameObjectClass(clsName, asset_url(`/images/tower_defense/projectiles/${aeConfig.image_file}`), null);
      cls.defaultWidth = radiusPx * 2;
      cls.defaultHeight = radiusPx * 2;
      cls.setBoundingBox(cls.defaultWidth, cls.defaultHeight);
      poolClasses[clsName] = cls;
    }
    const seg = findNearestPathSegInfo(x, y);
    let angle = 0;
    if (seg) {
      angle = Math.atan2(seg.seg.by - seg.seg.ay, seg.seg.bx - seg.seg.ax) * (180 / Math.PI);
    }
    const obj = new GameObject(cls, x, y);
    obj.setOrientation(angle);
    obj.opacity = aeConfig.opacity || 1.0;
    if (aeConfig.z_index != null) obj.zIndex = aeConfig.z_index;
    (obj.var as PoolObjVar).poolData = {
      id: aeConfig.id,
      slowFactor: aeConfig.slow_factor || 0,
      damagePerSecond: aeConfig.damage_per_second || 0,
    };
    (obj.var as PoolObjVar).damageMap = new Map();
    // Instance-level collision — fires each frame an enemy overlaps the pool's hitbox
    obj.onCollisionWith(EnemyClass.rootEnemyClass, (_enemy: GameObject) => {
      const pd = (obj.var as PoolObjVar).poolData;
      const ev = _enemy.var as EnemyVar;
      if (pd.slowFactor > ev.slowFactor) {
        ev.slowFactor = pd.slowFactor;
      }
      if (pd.damagePerSecond > 0) {
        const map = (obj.var as PoolObjVar).damageMap;
        const now = obj.timeExistedMillis;
        const lastTime = map.get(_enemy) ?? (now - 50);
        const elapsed = now - lastTime;
        if (elapsed >= 50) {
          const dmg = pd.damagePerSecond * (elapsed / 1000);
          hitEnemy(_enemy, dmg);
          map.set(_enemy, now);
        }
      }
    });
    gameObjects.add(obj);
    cls.gameObjects.add(obj);
    groundPools.push({
      id: aeConfig.id, obj,
      timer: aeConfig.duration_ms || 0,
      opacity: aeConfig.opacity || 1.0,
      slowFactor: aeConfig.slow_factor || 0,
      damagePerSecond: aeConfig.damage_per_second || 0,
      damageType: aeConfig.damage_type || null,
      radius: radiusPx,
    });
  }

  function poolTick(dt: number) {
    for (let i = groundPools.length - 1; i >= 0; i--) {
      const pool = groundPools[i];
      pool.timer -= dt * 1000;
      if (pool.timer <= 0) {
        pool.obj.destroy();
        groundPools.splice(i, 1);
        continue;
      }
      if (pool.timer < 500) {
        pool.obj.opacity = (pool.timer / 500) * pool.opacity;
      }
    }
    for (const e of enemies) {
      const ev = e.var as EnemyVar;
      const sf = ev.slowFactor || 0;
      if (ev.baseVelocity != null) {
        e.velocity = sf > 0 ? ev.baseVelocity * (1 - sf) : ev.baseVelocity;
      }
      ev.slowFactor = 0;
    }
  }

  // ============================================================
  // OPFS persistence
  // ============================================================

  async function savePlacements() {
    if (!dirty || !tdData) return;
    dirty = false;
    try {
      const data: SavedTDState = {
        session_id: (tdData as unknown as KickoffResponse).session_id,
        character_id: characterId,
        level_id: levelId,
        round_number: currentRound,
        placements: activeCombatants.map(t => ({
          configId: t.configId,
          x: t.obj.x,
          y: t.obj.y,
          level: t.level,
          targeting: t.targeting,
          flaskId: t.flaskId,
          placementId: t.placementId
        }))
      };
      await setConfig("td_placements", data);
    } catch (e) {
      console.log('[TD] Failed to save placements:', e);
    }
  }

  function restorePlacement(p: SavedPlacement) {
    const cls = towerGameClassMap.get(p.configId);
    if (!cls) return;
    const obj = new GameObject(cls, p.x, p.y);
    obj.direction_x = 0;
    obj.direction_y = 0;
    mark_player_piece(obj);
    gameObjects.add(obj);
    cls.gameObjects.add(obj);
    const piece = pieceConfigs.get(p.configId);
    if (!piece) return;
    const targeting = p.targeting || piece.default_targeting || 'first';
    const flaskId = p.flaskId || (piece.projectile_ids?.includes('naptha_flask') ? 'naptha_flask' : piece.projectile_ids?.[0]);
    const originX = piece_origin_x_for(piece);
    const originY = piece_origin_y_for(piece);
    const projOrigin: { x: number; y: number } = (piece as any).projectile_origin || { x: 0, y: 0 };
    const pid = p.placementId || `p_${++nextPlacementId}`;
    const towerEntry: PlayerCombatant = {
      obj,
      configId: p.configId,
      level: p.level ?? 0,
      piece,
      targeting,
      flaskId,
      originX,
      originY,
      projOrigin,
      attackPeriod: 1.0 / (piece.attack_rate || 1.0),
      placementId: pid
    };
    activeCombatants.push(towerEntry);
    if (targeting === 'nearest_path') {
      cachePathSegTargets(towerEntry, piece.range || 0.2);
    } else if (targeting === 'selectable') {
      const info = findNearestPathSegInfo(piece_logical_x(towerEntry), piece_logical_y(towerEntry));
      if (info) towerEntry.selectableTarget = { x: info.point.x, y: info.point.y };
    }
    if (soldierIds.has(p.configId)) {
      attach_unit_drag_handlers(towerEntry);
    }
  }

  /**
   * Returns the numeric part of a `p_<n>` placement id, or 0.
   *
   * @param placement_id - Placement id.
   * @returns Numeric id for block advancing.
   */
  function placement_id_number(placement_id: string | undefined): number {
    if (!placement_id) return 0;
    const match = /^p_(\d+)$/.exec(placement_id);
    if (!match) return 0;
    const value = Number(match[1]);
    return Number.isFinite(value) ? value : 0;
  }

  /**
   * Reserves a fresh placement-id block after restoring placements.
   *
   * The next generated id is at least the largest restored id + 100, so a
   * restored placement can never collide with a later placement.
   *
   * @param placements - Restored placements (saved or server snapshot).
   */
  function reserve_placement_id_block_after_restore(
    placements: SavedPlacement[]
  ): void {
    let max_id = nextPlacementId;
    for (const placement of placements) {
      max_id = Math.max(max_id, placement_id_number(placement.placementId));
    }
    nextPlacementId = max_id + 100;
  }

  /** Advances the placement-id block at the end of a wave. */
  function advance_placement_id_block(): void {
    nextPlacementId += 100;
  }

  /**
   * Converts a server placement snapshot to the local saved shape.
   *
   * @param placement - Server wave-start placement.
   * @returns Saved placement with defaults for targeting/flask.
   */
  function server_placement_to_saved(
    placement: TdServerPlacement
  ): SavedPlacement {
    return {
      configId: placement.config_id,
      x: placement.x,
      y: placement.y,
      level: placement.level ?? 0,
      targeting: placement.targeting ?? '',
      flaskId: placement.flask_id,
      placementId: placement.id
    };
  }

  /**
   * Builds the placement facet used by the gold diff from live pieces.
   *
   * @returns Current placement identities.
   */
  function snapshot_current_placements(): placement_snapshot[] {
    return activeCombatants.map(t => ({
      id: t.placementId,
      config_id: t.configId,
      level: t.level
    }));
  }

  /**
   * Builds the placement facet used by the gold diff from a server snapshot.
   *
   * @param placements - Server placements.
   * @returns Placement identities for cost comparison.
   */
  function snapshot_server_placements(
    placements: TdServerPlacement[]
  ): placement_snapshot[] {
    return placements.map(placement => ({
      id: placement.id,
      config_id: placement.config_id,
      level: placement.level ?? 0
    }));
  }

  /**
   * Recomputes the HUD copper from the authoritative wave start plus the
   * exact placement diff. This is the only writer of `currentGold` during
   * normal play.
   */
  function recompute_wave_gold(): void {
    const state: wave_gold_state = {
      round_start_gold: roundStartGold,
      round_gold_limit: roundGoldLimit,
      round_earned_gold: roundEarnedGold
    };
    const delta = compute_placement_delta(
      roundStartPlacements,
      snapshot_current_placements(),
      pieceConfigs
    );
    currentGold = compute_displayed_gold(state, delta);
    set_copper_display();
    refreshButtonStates();
  }

  /**
   * Adds one kill reward to the current wave total, clamped at the session
   * limit, and refreshes the HUD.
   *
   * @param mob_id - Killed mob config id.
   */
  function award_kill_gold(mob_id: string): void {
    const reward = mobConfigs.get(mob_id)?.reward_gold ?? 0;
    const next = add_round_earned_gold(
      {
        round_start_gold: roundStartGold,
        round_gold_limit: roundGoldLimit,
        round_earned_gold: roundEarnedGold
      },
      reward
    );
    roundEarnedGold = next.round_earned_gold;
    recompute_wave_gold();
  }

  /** Clears the saved placement cache for a finished/fresh attempt. */
  function clear_saved_td_state(): void {
    dirty = false;
    deleteConfig('td_placements').catch(e =>
      console.log('[TD] Failed to clear saved state:', e)
    );
  }

  /**
   * Returns the stable id for the current wave report, generating one if this
   * is a new logical request.
   *
   * @returns Idempotency id for tdRound
   */
  function next_td_request_id(action: 'advance' | 'end'): string {
    if (!pending_td_request_id || pending_td_action !== action) {
      pending_td_action = action;
      if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
        pending_td_request_id = `td-${action}-${crypto.randomUUID()}`;
      } else {
        pending_td_request_id =
          `td-${action}-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      }
    }
    return pending_td_request_id;
  }

  /** Clears the stable wave-report id after a definitive application. */
  function clear_td_request_id(): void {
    pending_td_request_id = null;
    pending_td_action = null;
  }

  /**
   * Draws the placement/range validity circle for a piece.
   *
   * @param ctx - Canvas context from the afterDraw callback.
   * @param x - Circle center x in board units.
   * @param y - Circle center y in board units.
   * @param radius - Circle radius in board units.
   * @param can_place - Whether the piece can be placed at the current position.
   */
  function draw_range_circle(
    ctx: CanvasRenderingContext2D,
    x: number,
    y: number,
    radius: number,
    can_place: boolean
  ): void {
    ctx.save();
    ctx.beginPath();
    ctx.arc(x, y, radius, 0, Math.PI * 2);
    ctx.fillStyle = can_place
      ? 'rgba(0, 100, 255, 0.16)'
      : 'rgba(255, 0, 0, 0.16)';
    ctx.strokeStyle = can_place
      ? 'rgba(0, 100, 255, 1.0)'
      : 'rgba(255, 0, 0, 1.0)';
    ctx.fill();
    ctx.lineWidth = 1.5;
    ctx.stroke();
    ctx.restore();
  }

  // ============================================================
    // Off-board / route-failure safety
  // ============================================================

  /**
   * Computes the off-board safety margin from the loaded mob configs.
   * Called after the mob classes are created so BW/BH are available.
   */
  function init_mob_off_board_check(): void {
    mob_off_board_bounds = {
      board_width: BW,
      board_height: BH,
      margin: compute_mob_off_board_margin(mobConfigs.values())
    };
  }

  /**
   * Removes a mob without awarding bounty, losing lives, or spawning children.
   *
   * @param e - Enemy to remove
   * @param reason - Why the mob is being removed (logged for diagnostics)
   */
  function despawn_enemy_without_reward(
    e: Enemy,
    reason: 'off_board' | 'no_route_continuation' | 'invalid_spawn_path'
  ): void {
    if (!enemies.has(e)) return;
    const ev = e.var as EnemyVar | undefined;
    const eid = ev?.enemyId;
    if (eid) despawnedEnemies[eid] = (despawnedEnemies[eid] || 0) + 1;
    console.log(
      `[TD] despawn: ${eid ?? 'unknown'} reason=${reason} at (${e.x.toFixed(1)}, ${e.y.toFixed(1)})`
    );
    enemies.delete(e);
    e.destroy();
  }

  /**
   * Removes active enemies that have left the board beyond the safety margin.
   * Runs each tick after movement/combat and before the wave-win check.
   */
  function sweep_off_board_enemies(): void {
    for (const e of Array.from(enemies)) {
      if (!enemies.has(e)) continue;
      if (is_position_off_board(e.x, e.y, mob_off_board_bounds)) {
        despawn_enemy_without_reward(e, 'off_board');
      }
    }
  }

  /**
   * Reports whether a branch path has a usable waypoint after the intersection.
   *
   * @param branch_path - Candidate branch path
   * @param from_x - Enemy X at the intersection
   * @param from_y - Enemy Y at the intersection
   * @returns True when the branch moves the enemy onward
   */
  function branch_has_continuation(
    branch_path: BoardMapPath,
    from_x: number,
    from_y: number
  ): boolean {
    return (
      find_next_waypoint(branch_path.waypoints, 1, from_x, from_y) <
      branch_path.waypoints.length
    );
  }

  /**
   * Selects a weighted branch among branches that have a real continuation.
   *
   * @param branches - Intersection branches
   * @param from_x - Enemy X at the intersection
   * @param from_y - Enemy Y at the intersection
   * @returns A valid branch, or null when none can move the enemy
   */
  function select_valid_branch(
    branches: BoardMapIntersectionBranch[],
    from_x: number,
    from_y: number
  ): BoardMapIntersectionBranch | null {
    const valid_branches: BoardMapIntersectionBranch[] = branches.filter((branch) => {
      const branch_path = pathMap.get(branch.pathId);
      return (
        !!branch_path &&
        branch_path.waypoints.length > 0 &&
        branch_has_continuation(branch_path, from_x, from_y)
      );
    });
    if (valid_branches.length === 0) return null;
    if (valid_branches.length === 1) return valid_branches[0];
    return pick_weighted_branch(valid_branches);
  }

  /**
   * Handles the end of a path after its last waypoint is exhausted.
   *
   * @param e - Enemy that finished the current path
   * @param ev - Enemy runtime state (path id and waypoint index)
   */
  function resolve_after_path_end(e: Enemy, ev: EnemyVar): void {
    const current_path = pathMap.get(ev.pathId);
    if (!current_path) {
      despawn_enemy_without_reward(e, 'no_route_continuation');
      return;
    }
    if (current_path.endAtEndPointId) {
      enemyEscaped(e);
      return;
    }
    if (current_path.endAtIntersectionId) {
      const intersection = intersectionMap.get(current_path.endAtIntersectionId);
      if (!intersection?.branches?.length) {
        despawn_enemy_without_reward(e, 'no_route_continuation');
        return;
      }
      const chosen = select_valid_branch(intersection.branches, e.x, e.y);
      if (!chosen) {
        despawn_enemy_without_reward(e, 'no_route_continuation');
        return;
      }
      const next_path = pathMap.get(chosen.pathId);
      if (!next_path?.waypoints?.length) {
        despawn_enemy_without_reward(e, 'no_route_continuation');
        return;
      }
      const first_idx = find_next_waypoint(next_path.waypoints, 1, e.x, e.y);
      if (first_idx >= next_path.waypoints.length) {
        despawn_enemy_without_reward(e, 'no_route_continuation');
        return;
      }
      ev.pathId = chosen.pathId;
      ev.waypointIndex = first_idx;
      const first_waypoint = next_path.waypoints[first_idx];
      const speed = mobConfigs.get(ev.enemyId)?.speed || 1.0;
      const dx = first_waypoint.x - e.x;
      const dy = first_waypoint.y - e.y;
      e.moveTo(
        { x: first_waypoint.x, y: first_waypoint.y },
        Math.hypot(dx, dy) / (speed * 60)
      );
      ev.baseVelocity = e.velocity;
      return;
    }
    // No end marker: per map format, the enemy leaves at the last waypoint.
    enemyEscaped(e);
  }

  // ============================================================
    // Game Setup (called by initEngine as the 4th arg)
  // ============================================================

  /**
   * Builds the client spawn queue for a schedule, resolving each entry's
   * per-gap interval range and legacy fixed-interval fallback.
   *
   * @param schedule - Server spawn schedule entries.
   * @returns Queue entries owned by this wave.
   */
  function build_spawn_queue(schedule: SpawnScheduleEntry[]): spawn_queue_entry[] {
    return (schedule || []).map((entry: SpawnScheduleEntry): spawn_queue_entry => {
      const range = resolve_spawn_interval_range(entry);
      return {
        enemyId: entry.enemy_id,
        remaining: entry.count,
        intervalMinMs: range.min_ms,
        intervalMaxMs: range.max_ms,
        nextIntervalMs: 0,
        initialDelayMs: entry.initial_delay_ms,
        spawnTimer: 0,
        initialDone: false,
        spawnPointId: entry.spawn_point_id
      };
    });
  }

  function setupGame() {
    // Tower Defense renders to a fixed virtual canvas and scales it with CSS.
    // Keep the engine from replacing the backing store with the CSS size.
    setViewportAutoResize(false);
    if (!tdData) {
      onError(text('ui_td_error_load_session'));
      return;
    }
    const data = tdData as unknown as KickoffResponse;
    setCameraFollowsPlayer(false);

    currentGold = data.gold;
    roundStartGold = data.gold;
    roundGoldLimit = clamp_round_gold_limit(data.round_gold_limit);
    roundEarnedGold = 0;
    td_cost_suffix = data.cost_suffix ?? '';
    currentLives = data.lives;
    livesLostThisWave = 0;
    leakedEnemies = {};
    despawnedEnemies = {};
    allSpawned = false;
    roundStarted = false;
    roundInTransition = false;
    gameState = 'idle';
    currentRound = data.round_number || 1;
    totalRounds = data.total_rounds || 1;
    nextPlacementId = 0;
    roundStartPlacements = snapshot_server_placements(data.placements ?? []);
    if (!pendingRestore && data.resumed && roundStartPlacements.length > 0) {
      // OPFS is missing but the session still has its wave-start placements.
      pendingRestore = (data.placements ?? []).map(server_placement_to_saved);
    }
    const loaded_map = loadMap(data.map_metadata, BW, BH);
    mapMetadata = loaded_map;
    exclusionZones = loaded_map.exclusionZones;

    // Path buffers — buffer radius as fraction of board width
    pathBuffers = [];
    if (mapMetadata.paths.length > 0) {
      for (const p of mapMetadata.paths) {
        pathBuffers.push(...generatePathBuffers(p, PATH_BUFFER_RADIUS));
      }
    }
    pathMap = new Map();
    intersectionMap = new Map();
    for (const p of mapMetadata.paths) pathMap.set(p.id, p);
    for (const i of mapMetadata.intersections) intersectionMap.set(i.id, i);
    pathSegments = [];
    for (const p of mapMetadata.paths) {
      const wps = p.waypoints || [];
      for (let i = 0; i < wps.length - 1; i++) {
        pathSegments.push({
          ax: wps[i].x, ay: wps[i].y,
          bx: wps[i + 1].x, by: wps[i + 1].y,
        });
      }
    }

    // Build path depth cache (BFS backward from endpoint paths)
    // Higher depth = closer to the map exit
    {
      const reverseAdj = new Map<string, string[]>();
      for (const p of mapMetadata.paths) {
        if (!p.endAtIntersectionId) continue;
        const ix = intersectionMap.get(p.endAtIntersectionId);
        if (!ix) continue;
        for (const br of ix.branches) {
          const list = reverseAdj.get(br.pathId);
          if (list) { list.push(p.id); }
          else { reverseAdj.set(br.pathId, [p.id]); }
        }
      }
      const depths = new Map<string, number>();
      const childCount = new Map<string, number>();
      const maxChildDepth = new Map<string, number>();
      const queue: string[] = [];
      for (const p of mapMetadata.paths) {
        if (p.endAtEndPointId) {
          depths.set(p.id, 0);
          queue.push(p.id);
        }
      }
      for (const p of mapMetadata.paths) {
        if (!p.endAtIntersectionId) continue;
        const ix = intersectionMap.get(p.endAtIntersectionId);
        childCount.set(p.id, ix?.branches.length || 0);
        maxChildDepth.set(p.id, -1);
      }
      while (queue.length > 0) {
        const childPid = queue.shift()!;
        const childDepth = depths.get(childPid)!;
        const parents = reverseAdj.get(childPid);
        if (!parents) continue;
        for (const parentPid of parents) {
          const curMax = maxChildDepth.get(parentPid) ?? -1;
          if (childDepth > curMax) maxChildDepth.set(parentPid, childDepth);
          const remaining = (childCount.get(parentPid) ?? 1) - 1;
          childCount.set(parentPid, remaining);
          if (remaining === 0) {
            const parentDepth = maxChildDepth.get(parentPid)! + 1;
            depths.set(parentPid, parentDepth);
            queue.push(parentPid);
          }
        }
      }
      pathDepthCache = depths;
    }

    // Background - map image stretched to fill board
    const mapUrl = mapMetadata.imageFilename
      ? asset_url(`/images/tower_defense/maps/${mapMetadata.imageFilename}`)
      : null;
    if (mapUrl) {
      setBackground([mapUrl]);
      setBackgroundMode('stretch');
    }

    // Enemy classes
    const mobs = data.mobs?.mobs || {};
    player_piece_z_index = compute_player_piece_z_index(mobs);
    const load_generation = ++mob_sprite_load_generation;
    mob_sprite_geometry_map = new Map();
    for (const id of Object.keys(mobs)) {
      const m = mobs[id];
      const mob_width = m.width || 48;
      const mob_height = m.height || 48;
      // Construct without an image so the engine's own image-load callback
      // cannot mark the class loaded before the anchored padded sprite is ready.
      const cls = new EnemyClass(`m_${id}`, null, m.hp || 20);
      cls.loaded = false;
      cls.setDefaultSpeed(m.speed || 1);
      cls.defaultWidth = mob_width;
      cls.defaultHeight = mob_height;
      cls.setBoundingBox(mob_width, mob_height);
      // The sprite's local frame: the source art may face any direction.
      cls.defaultSpriteForwardVector = m.forward_vector || [1, 0];
      cls.defaultSpriteUpVector = m.sprite_up_vector || [0, -1];
      // Wider deadband prevents flicker-flipping on near-vertical tracks.
      cls.defaultSpriteReflectionHysteresisDeg = MOB_REFLECTION_HYSTERESIS_DEG;
      mobConfigs.set(id, m);
      mobEnemyClassMap.set(id, cls);
      const anchor = resolve_mob_anchor(m);
      load_anchored_mob_sprite(m.image_url || '', mob_width, mob_height, anchor)
        .then((sprite) => {
          if (load_generation !== mob_sprite_load_generation) return;
          // SimpleGame types `image` as HTMLImageElement but only reads
          // width/height and passes it to drawImage; the padded offscreen
          // canvas is a valid drawable source and avoids tainted-canvas encode
          // failures for cross-origin sprite art.
          cls.image = sprite.image as unknown as HTMLImageElement;
          if (sprite.geometry) {
            cls.defaultWidth = sprite.geometry.padded_display_width;
            cls.defaultHeight = sprite.geometry.padded_display_height;
            mob_sprite_geometry_map.set(id, sprite.geometry);
          } else {
            cls.defaultWidth = mob_width;
            cls.defaultHeight = mob_height;
          }
          cls.loaded = true;
        })
        .catch((err) => {
          if (load_generation !== mob_sprite_load_generation) return;
          console.warn('[TD] mob sprite installation failed', id, err);
          cls.defaultWidth = mob_width;
          cls.defaultHeight = mob_height;
          cls.loaded = true;
        });
    }
    init_mob_off_board_check();

    // Projectile classes from config
    projectileClasses = {};
    const projConfig = data.projectiles?.projectiles || {};
    for (const [id, cfg] of Object.entries(projConfig)) {
      const entry = cfg as any;
      const cls = new ProjectileClass(`proj_${id}`, asset_url(`/images/tower_defense/projectiles/${entry.image_file}`));
      cls.defaultWidth = entry.width || 16;
      cls.defaultHeight = entry.height || 8;
      cls.setBoundingBox(cls.defaultWidth, cls.defaultHeight);
      cls.defaultSingleCollisionOnly = true;
      // The projectile's local frame: the source art may face any direction.
      cls.defaultSpriteForwardVector = entry.forward_vector || [1, 0];
      cls.defaultSpriteUpVector = entry.sprite_up_vector || [0, -1];
      projectileConfigs.set(id, entry);
      projectileClasses[id] = cls;
    }

    // Tower/Unit classes
    const allPieces = { ...(data.towers?.towers || {}), ...(data.units?.units || {}) };
    for (const id of Object.keys(allPieces)) {
      const p = allPieces[id];
      const cls = new GameObjectClass(`p_${id}`, p.image_url || null, null);
      pieceConfigs.set(id, p);
      cls.defaultWidth = p.width || 48;
      cls.defaultHeight = p.height || 48;
      cls.setBoundingBox(cls.defaultWidth, cls.defaultHeight);
      towerGameClassMap.set(id, cls);
    }
    // Track which config IDs are soldiers (from units, not towers)
    for (const id of Object.keys(data.units?.units || {})) soldierIds.add(id);

    // Sidebar UI (overlays right edge of board)
    const sX = BW - SIDEBAR_W;
    const sW = SIDEBAR_W;
    const cX = sX + sW / 2;

    const copperImages: InlineImageMap = {
      copper: {
        image: get_copper_coin_image(),
        width: BASE_COIN_UNITS,
        height: BASE_COIN_UNITS
      }
    };
    resourceText = createText(
      `{img:copper} ${currentGold}`,
      { x: sX + 100, y: 35 },
      copperImages
    );
    resourceText.setSize(BASE_COPPER_TEXT_UNITS);
    resourceText.setTextAlign('center');
    apply_td_text_ink(
      resourceText,
      resolve_td_ink(td_hud_theme, 'copper_readout')
    );
    resourceText.hud = true;

    if (currentLives > 1) {
      // The lives readout is creation-only. Adding lives to a level that
      // started with none is unsupported.
      livesText = createText(format_lives_label(), { x: sX + 100, y: 65 });
      livesText.setSize(BASE_LIVES_TEXT_UNITS);
      livesText.setTextAlign('center');
      apply_td_text_ink(
        livesText,
        resolve_td_ink(td_hud_theme, 'lives_readout')
      );
      livesText.hud = true;
    }

    const sbBtnH = 130;
    const sbBtnW = 180;
    const cX_tower = sX + 300;
    const cX_unit = sX + 100;

    const tcol = new Column(sX + 300, 0);
    tcol.setGutter(10);
    towerColumn = tcol;
    const ucol = new Column(sX + 100, 0);
    ucol.setGutter(10);
    unitColumn = ucol;

    // Picker columns run top-to-bottom in introduction order (oldest first).
    const orderedPieceIds = order_picker_piece_ids(
      Object.keys(allPieces),
      data.piece_order
    );
    for (const id of orderedPieceIds) {
      const p = allPieces[id];
      const isUnit = soldierIds.has(id);
      const cX = isUnit ? cX_unit : cX_tower;
      const label = piece_label(id);
      const iconH = Math.round(sbBtnH * 0.6);
      const iconW = Math.round(iconH * (p.width || 64) / (p.height || 64));
      const bc = new ButtonClass(`sb_${id}`);
      const btn = bc.spawn(cX, 0, label, p.image_url, {
        width: sbBtnW, height: sbBtnH, color: '#4A4A6A',
        iconWidth: iconW, iconHeight: iconH,
        iconPadding: 10, iconLayout: "above",
        backgroundOpacity: 0.8
      });
      apply_td_button_ink(
        btn,
        resolve_td_ink(td_hud_theme, 'picker_label')
      );
      const col = isUnit ? ucol : tcol;
      col.addChild(btn);
      unitButtons.set(id, btn);
      btn.hoverColor = '#5A5A7A';
      btn.clickColor = '#3A3A5A';
      btn.draggable = true;
      btn.dragFollowsCursor = false;
      btn.zIndex = player_piece_z_index + UI_OVERLAY_Z_OFFSET;
      btn.setOnClick(() => {
        setSelectedTower(null);
        console.log('sidebar click:', id);
        set_sidebar_visible(false);
        preview_snap_side = 0;
        setTimeout(() => { placementMode = id; }, 1);
      });
      btn.onDragStart(0, () => {
        console.log('dragStart:', id, 'at', btn.x, btn.y);
        set_sidebar_visible(false);
        dragUnitId = id;
        preview_snap_side = 0;
        btnOrigin.set(id, { x: btn.x, y: btn.y });
        btn.color = '#3A3A5A';
      });
      btn.onDragEnd(0, () => {
        const orig = btnOrigin.get(id);
        if (orig) { btn.x = orig.x; btn.y = orig.y; }
        btn.color = '#4A4A6A';
        const pos = getMousePosition();
        setSelectedTower(null);
        console.log('dragEnd:', id, 'released at', pos.x, pos.y, 'on board?', pos.x < BW);
        if (pos.x < BW && pos.y >= 0 && pos.y < BH) {
          const cfg = allPieces[id];
          const pcost = cfg?.cost?.[0]?.gold || 0;
          if (currentGold >= pcost) tryPlace(pos.x, pos.y, id, preview_snap_side);
        }
        dragUnitId = null;
        preview_snap_side = 0;
        if (!placementMode && !roundStarted) set_sidebar_visible(true);
      });
    }
    refreshButtonStates();

    // Combined round/pause button — lives in the top HUD row.
    const rpCls = new ButtonClass('sb_round');
    rpButton = rpCls.spawn(sX + 320, 35, format_round_start_label(), null, { width: 160, height: 38, color: '#2D7A2D', backgroundOpacity: 0.8 });
    apply_td_button_ink(
      rpButton,
      resolve_td_ink(td_hud_theme, 'wave_button')
    );
    rpButton.zIndex = 100;
    rpButton.hud = true;
    rpButton.setOnClick(() => {
      setSelectedTower(null);
      if (roundStarted && gameState !== 'won' && gameState !== 'lost') {
        togglePause();
      } else if (!roundStarted) {
        startRound();
      }
    });

    const fbc = new ButtonClass('sb_forfeit');
    fbtn = fbc.spawn(BW - sbBtnW / 2 - 10, BH - 21 - 10, text('ui_td_try_again_later'), null, { width: sbBtnW, height: 42, color: '#7A2D2D', backgroundOpacity: 0.8 });
    apply_td_button_ink(
      fbtn,
      resolve_td_ink(td_hud_theme, 'forfeit_button')
    );
    fbtn.zIndex = 100;
    fbtn.hud = true;
    fbtn.setOnClick(() => forfeitGame());

    // Menu toggle button — placed by the top HUD row.
    const hamburger_icon = create_hamburger_menu_icon_data_url();
    const menuBtnCls = new ButtonClass('sb_menutoggle');
    menu_button = menuBtnCls.spawn(
      sX + 200,
      35,
      hamburger_icon ? '' : '☰',
      hamburger_icon || null,
      {
        width: BASE_MENU_BUTTON_WIDTH_UNITS,
        height: BASE_MENU_BUTTON_HEIGHT_UNITS,
        color: '#4A4A6A',
        backgroundOpacity: 0.8,
        iconWidth: HAMBURGER_ICON_DISPLAY_SIZE,
        iconHeight: HAMBURGER_ICON_DISPLAY_SIZE
      }
    );
    apply_td_button_ink(
      menu_button,
      resolve_td_ink(td_hud_theme, 'menu_label')
    );
    menu_button.zIndex = 100;
    menu_button.hud = true;
    menu_button.setOnClick(() => set_sidebar_visible(!towerColumn?.visible));

    // Standalone help control, positioned left of the copper readout. It is
    // deliberately not a child of top_hud_row so hiding it with the sidebar
    // never reflows the row or pickers.
    const helpBtnCls = new ButtonClass('sb_help');
    help_button = helpBtnCls.spawn(
      sX + 60,
      35,
      text(HELP_BUTTON_LABEL_ID),
      null,
      {
        width: HELP_BUTTON_BASE_WIDTH_UNITS,
        height: HELP_BUTTON_BASE_HEIGHT_UNITS,
        color: HELP_BUTTON_COLOR,
        backgroundOpacity: HELP_BUTTON_BACKGROUND_OPACITY,
        cornerRadius: 6
      }
    );
    apply_td_button_ink(
      help_button,
      resolve_td_ink(td_hud_theme, 'help_button')
    );
    help_button.zIndex = 100;
    help_button.hud = true;
    help_button.setOnClick(() => open_help());
    help_button.visible = sidebar_visible;

    // Tour replay control, to the left of Help. It does not clear progress.
    const tourBtnCls = new ButtonClass('sb_tour');
    tour_button = tourBtnCls.spawn(
      sX + 20,
      35,
      text('ui_td_tour'),
      null,
      {
        width: HELP_BUTTON_BASE_WIDTH_UNITS,
        height: HELP_BUTTON_BASE_HEIGHT_UNITS,
        color: HELP_BUTTON_COLOR,
        backgroundOpacity: HELP_BUTTON_BACKGROUND_OPACITY,
        cornerRadius: 6
      }
    );
    apply_td_button_ink(
      tour_button,
      resolve_td_ink(td_hud_theme, 'help_button')
    );
    tour_button.zIndex = 100;
    tour_button.hud = true;
    tour_button.setOnClick(() => {
      void guided_tour_host?.start_tour('td_first_steps');
    });
    tour_button.visible = sidebar_visible;

    // Build the measured top HUD row and place the picker columns below it.
    build_top_hud_hierarchy();
    apply_canvas_size_layout();

    sidebar_separator_text = createText('───', { x: cX, y: BH - 15 });
    sidebar_separator_text.foreground = '#444';
    sidebar_separator_text.hud = true;

    // Spawn queue
    const schedule = data.spawn_schedule || [];
    spawnQueue = build_spawn_queue(schedule);

    // Game tick.
    everyTick((dt: number) => {
      if (gameState !== 'battle') return;
      spawnTick(dt);
      combatTick(dt);
      poolTick(dt);
      // Proximity fallback for flask projectiles that miss enemies
      for (const p of projectiles) {
        const pv = p.var as ProjectileVar;
        const tX = pv.targetX;
        const tY = pv.targetY;
        const aeCfg = pv.aeCfg;
        if (tX != null && tY != null && aeCfg) {
          if (Math.hypot(p.x - tX, p.y - tY) < 15) {
            spawnGroundPool(p.x, p.y, aeCfg, tX, tY);
            p.destroy();
          }
        }
      }
      sweep_off_board_enemies();
      checkEnd();
    });

    // Pause lifecycle callbacks
    onPause(() => {
      set_round_button_display(text('ui_resume'), '#7A7A2D');
    });
    onResume(() => {
      set_round_button_display(text('ui_pause'), '#555555');
    });

    // Click handler — placement (click-to-place) + tower selection + selectable targeting + ring buttons
    onMouseClick(0, (_e, x, y) => {
      if (x >= BW) { console.log('click in sidebar'); return; }
      if (placementMode) {
        console.log('board click with placementMode:', placementMode, 'at', x, y);
        tryPlace(x, y, placementMode, preview_snap_side);
        placementMode = null;
        preview_snap_side = 0;
        set_sidebar_visible(!roundStarted);
        return;
      }
      // Selectable targeting — if a tower with selectable mode is selected, set its target
      if (selectedTower) {
        const twr = activeCombatants.find(t => t.obj === selectedTower!.obj);
        if (twr && twr.targeting === 'selectable') {
          const range = twr.piece.range || 0.2;  // range in board units
          if (Math.hypot(x - piece_logical_x(twr), y - piece_logical_y(twr)) <= range) {
            twr.selectableTarget = { x, y };
            setSelectedTower(null);
            return;
          }
        }
      }
      // Ring button clicks are handled by ButtonClass natively
      for (const t of activeCombatants) {
        if (Math.hypot(t.obj.x - x, t.obj.y - y) < 28) { setSelectedTower({ obj: t.obj, configId: t.configId }); return; }
      }
      setSelectedTower(null);
    });

    // Ghost + ring + range rendering
    afterDraw((ctx, offsetX, offsetY) => {
      draw_piece_button_overlays(ctx, offsetX, offsetY);
      const unitId = placementMode ?? dragUnitId;
      if (unitId) {
        const cls = towerGameClassMap.get(unitId);
        const cfg = pieceConfigs.get(unitId);
        const raw_pos = getMousePosition();
        const pos = preview_piece_foot(unitId, raw_pos.x, raw_pos.y);
        // Ghost sprite — the configured anchor point sits at the logical pointer.
        if (cls?.image?.complete && cls.image.naturalWidth > 0) {
          const anchor = cfg ? piece_anchor_for(cfg) : resolve_piece_anchor({});
          const rect = piece_ghost_rect(
            pos.x,
            pos.y,
            cls.defaultWidth,
            cls.defaultHeight,
            anchor
          );
          ctx.save();
          ctx.globalAlpha = 0.5;
          ctx.drawImage(cls.image, rect.left, rect.top, rect.width, rect.height);
          ctx.restore();
        }
        // Validity check for range circle
        const cost = cfg?.cost?.[0]?.gold || 0;
        const canPlace = !isBlocked(pos.x, pos.y, unitId) && currentGold >= cost;
        // Range circle — blue when valid, red when invalid
        if (cfg) {
          const range = cfg.range || 0.2;  // range in board units
          draw_range_circle(ctx, pos.x, pos.y, range, canPlace);
        }
      }
      // Selectable target crosshair for units in selectable mode
      for (const t of activeCombatants) {
        if (t.targeting === 'selectable' && t.selectableTarget) {
          const st = t.selectableTarget;
          ctx.save();
          ctx.strokeStyle = 'rgba(255, 200, 0, 0.6)';
          ctx.lineWidth = 2;
          const cs = 8;
          ctx.beginPath();
          ctx.moveTo(st.x - cs, st.y); ctx.lineTo(st.x + cs, st.y);
          ctx.moveTo(st.x, st.y - cs); ctx.lineTo(st.x, st.y + cs);
          ctx.stroke();
          ctx.beginPath();
          ctx.arc(st.x, st.y, cs * 1.5, 0, Math.PI * 2);
          ctx.stroke();
          ctx.restore();
        }
      }
      // Ring buttons handled by ButtonClass via updateRingButtons()
      // Range circle for dragged placed units
      for (const t of activeCombatants) {
        if (t.obj.isDragging && t.obj.draggable && t._drag_state) {
          const range = t.piece.range || 0.2;  // range in board units
          draw_range_circle(
            ctx,
            t._drag_state.candidate_foot_x,
            t._drag_state.candidate_foot_y,
            range,
            t._drag_state.candidate_valid
          );
        }
      }
    });

    // Restore units from OPFS if resuming. The wave itself restarts from the
    // server's wave-start gold/lives; placements are charged by the exact diff.
    if (pendingRestore) {
      const restored = pendingRestore;
      for (const p of restored) restorePlacement(p);
      reserve_placement_id_block_after_restore(restored);
      pendingRestore = null;
    } else if (data.resumed) {
      reserve_placement_id_block_after_restore([]);
    }
    recompute_wave_gold();

    // Periodic save interval
    saveInterval = setInterval(() => savePlacements(), 10000);

    const spawn_area = compute_spawn_area(
      loaded_map,
      BW,
      BH,
      PATH_BUFFER_RADIUS
    );
    const destination_area = compute_destination_area(
      loaded_map,
      BW,
      BH,
      PATH_BUFFER_RADIUS
    );
    register_td_tour_targets(tour_registry, {
      board_width: BW,
      board_height: BH,
      spawn_area,
      destination_area,
      wave_button: rpButton,
      help_button,
      menu_button,
      forfeit_button: fbtn,
      copper_readout: resourceText,
      lives_readout: livesText,
      unit_picker: unitColumn,
      tower_picker: towerColumn,
      piece_buttons: unitButtons
    });

    // Loading timeout
    const loadTimer = setTimeout(() => {
      loading = false;
      tour_ready = true;
    }, 5000);
    whenLoaded(() => {
      clearTimeout(loadTimer);
      loading = false;
      tour_ready = true;
    });
  }

  function setSelectedTower(val: { obj: GameObject; configId: string } | null) {
    selectedTower = val;
    showingTargetingPicker = false;
    showingFlaskPicker = false;
    updateRingButtons();
  }

  function updateRingButtons() {
    for (const b of ringButtons) b.destroy();
    ringButtons = [];
    if (!selectedTower) return;
    const twr = activeCombatants.find(t => t.obj === selectedTower!.obj);
    if (!twr) return;

    const btnW = 90, btnH = 42, gap = 8;
    const yOff = twr.obj.y + 38;
    const modes = ['closest', 'first', 'strongest', 'weakest', 'nearest_path', 'selectable'];
    const upgradeTarget = twr.piece.becomes;
    const targetExists = upgradeTarget ? towerGameClassMap.has(upgradeTarget) : false;
    const modeLabel = twr.targeting || 'closest';

    type BtnSpec = { text: string; color: string; disabled: boolean; action: () => void };
    let specs: BtnSpec[];

    if (showingTargetingPicker) {
      specs = modes.map(m => ({
        text: targeting_label(m),
        color: twr.targeting === m ? '#2A5A3A' : '#3A5A8B',
        disabled: false,
        action: () => { twr.targeting = m; dirty = true; savePlacements(); setSelectedTower(null); }
      }));
    } else if (showingFlaskPicker && twr.piece.projectile_ids) {
      const flaskIds: string[] = twr.piece.projectile_ids;
      specs = flaskIds.map((fid: string) => {
        return {
          text: projectile_name(fid),
          color: twr.flaskId === fid ? '#2A5A3A' : '#5A3A8B',
          disabled: false,
          action: () => { twr.flaskId = fid; dirty = true; savePlacements(); setSelectedTower(null); }
        };
      });
    } else {
      specs = [
        { text: text('ui_td_recall'), color: '#8B3A3A', disabled: false, action: doSell },
        { text: targeting_label(modeLabel), color: '#3A5A8B', disabled: false, action: () => { showingTargetingPicker = true; updateRingButtons(); } }
      ];
      if (twr.piece.projectile_ids) {
        const fLabel = twr.flaskId ? projectile_name(twr.flaskId) : text('ui_td_flask_generic');
        specs.push({
          text: format_text('ui_td_flask_label', { name: fLabel }), color: '#5A3A8B',
          disabled: false,
          action: () => { showingFlaskPicker = true; updateRingButtons(); }
        });
      }
      if (targetExists) {
        specs.push({
          text: text('ui_td_upgrade'), color: '#3A8B3A',
          disabled: currentGold < (twr.piece.upgrade_cost?.[twr.level]?.gold || 0),
          action: doUpgrade
        });
      } else if (!upgradeTarget) {
        specs.push({ text: text('ui_td_max_level'), color: '#555', disabled: true, action: () => {} });
      }
    }

    const totalW = specs.length * btnW + (specs.length - 1) * gap;
    const startX = twr.obj.x - totalW / 2 + btnW / 2;
    for (let i = 0; i < specs.length; i++) {
      const s = specs[i];
      const bc = new ButtonClass(`ring_${i}`);
      const btn = bc.spawn(startX + i * (btnW + gap), yOff, s.text, null, { width: btnW, height: btnH, color: s.color, backgroundOpacity: 0.8 });
      apply_td_button_ink(
        btn,
        resolve_td_ink(td_hud_theme, 'context_button')
      );
      btn.zIndex = player_piece_z_index + UI_OVERLAY_Z_OFFSET;
      btn.setDisabled(s.disabled);
      btn.setOnClick(s.action);
      ringButtons.push(btn);
    }
  }

  function refreshButtonStates() {
    for (const [id, btn] of unitButtons) {
      const cfg = pieceConfigs.get(id);
      const cost = cfg?.cost?.[0]?.gold || 0;
      btn.setDisabled(currentGold < cost);
    }
  }

  // ============================================================
  // Placement
  // ============================================================

  function tryPlace(
    raw_x: number,
    raw_y: number,
    unitId: string,
    preferred_side: -1 | 0 | 1 = 0
  ) {
    const cls = towerGameClassMap.get(unitId);
    if (!cls) { console.log('tryPlace: no class for', unitId); return; }
    const cfg = pieceConfigs.get(unitId);
    if (!cfg) { console.log('tryPlace: no config for', unitId); return; }
    if (raw_x < 0 || raw_y < 0 || raw_x >= BW || raw_y >= BH) {
      debug('Cannot place here!');
      console.log('tryPlace: out of bounds at', raw_x, raw_y);
      return;
    }
    const snap_distance = cfg.path_snap_distance || 0;
    let snapped: path_snap_result;
    if (snap_distance > 0) {
      const probe = probe_snap_side(raw_x, raw_y);
      const allowed_side: -1 | 1 = probe.side !== 0
        ? probe.side
        : (preferred_side || 1);
      snapped = resolve_snap_for_piece(
        unitId,
        raw_x,
        raw_y,
        allowed_side,
        snap_distance
      );
    } else {
      snapped = { x: raw_x, y: raw_y, snapped: false, side: 0, segment_index: null };
    }
    const x = snapped.x;
    const y = snapped.y;
    console.log('tryPlace:', unitId, 'raw', raw_x, raw_y, 'at', x, y);
    const cost = cfg?.cost?.[0]?.gold || 0;
    if (currentGold < cost) { debug('Not enough gold!'); console.log('tryPlace: not enough gold, have', currentGold, 'need', cost); return; }
    if (!is_snap_position_valid(x, y, unitId)) { debug('Cannot place here!'); console.log('tryPlace: blocked at', x, y); return; }
    const originX = piece_origin_x_for(cfg);
    const originY = piece_origin_y_for(cfg);
    const center = piece_center_from_logical(x, y, piece_width(cfg), piece_height(cfg), piece_anchor_for(cfg));
    const obj = new GameObject(cls, center.x, center.y);
    obj.direction_x = 0;
    obj.direction_y = 0;
    mark_player_piece(obj);
    gameObjects.add(obj);
    cls.gameObjects.add(obj);
    const targeting = cfg.default_targeting || 'first';
    const projIds = cfg.projectile_ids as string[] | undefined;
    const flaskId = projIds?.includes('naptha_flask')
      ? 'naptha_flask'
      : (projIds?.[0]) || undefined;
    const projOrigin: { x: number; y: number } = (cfg as any).projectile_origin || { x: 0, y: 0 };
    const pid = `p_${++nextPlacementId}`;
    const towerEntry: PlayerCombatant = { obj, configId: unitId, level: 0, piece: cfg, targeting, flaskId, originX, originY, projOrigin, attackPeriod: 1.0 / (cfg.attack_rate || 1.0), placementId: pid };
    activeCombatants.push(towerEntry);
    if (targeting === 'nearest_path') {
      cachePathSegTargets(towerEntry, cfg.range || 0.2);
    } else if (targeting === 'selectable') {
      const info = findNearestPathSegInfo(x, y);
      if (info) towerEntry.selectableTarget = { x: info.point.x, y: info.point.y };
    }
    if (soldierIds.has(unitId)) {
      attach_unit_drag_handlers(towerEntry);
    }
    recompute_wave_gold();
    dirty = true;
    savePlacements();
  }

  function doUpgrade() {
    if (!selectedTower) { debug('No tower selected'); return; }
    const tower = activeCombatants.find(t => t.obj === selectedTower!.obj);
    if (!tower) { setSelectedTower(null); return; }
    const piece = tower.piece;
    if (!piece.becomes) { debug('Max level'); return; }
    const upgCost = piece.upgrade_cost?.[tower.level];
    if (!upgCost) { debug('No upgrade available'); return; }
    const goldCost = upgCost.gold || 0;
    if (currentGold < goldCost) { debug('Not enough gold for upgrade!'); return; }

    const newCls = towerGameClassMap.get(piece.becomes);
    if (!newCls) { debug('Upgrade not available'); return; }
    const newIdx = activeCombatants.indexOf(tower);
    if (newIdx < 0) { setSelectedTower(null); return; }
    const pieceCfg = pieceConfigs.get(piece.becomes);
    if (!pieceCfg) { debug('Upgrade target config missing'); return; }

    const x = tower.obj.x;
    const y = tower.obj.y;
    tower.obj.destroy();

    const newObj = new GameObject(newCls, x, y);
    newObj.direction_x = 0;
    newObj.direction_y = 0;
    mark_player_piece(newObj);
    gameObjects.add(newObj);
    newCls.gameObjects.add(newObj);

    const newOriginX = piece_origin_x_for(pieceCfg);
    const newOriginY = piece_origin_y_for(pieceCfg);
    const newProjOrigin: { x: number; y: number } = (pieceCfg as any).projectile_origin || { x: 0, y: 0 };
    const newTowerEntry: PlayerCombatant = { obj: newObj, configId: piece.becomes, level: tower.level + 1, piece: pieceCfg, targeting: tower.targeting, flaskId: tower.flaskId, originX: newOriginX, originY: newOriginY, projOrigin: newProjOrigin, attackPeriod: 1.0 / (pieceCfg.attack_rate || 1.0), placementId: tower.placementId };
    activeCombatants[newIdx] = newTowerEntry;
    if (soldierIds.has(piece.becomes)) {
      attach_unit_drag_handlers(newTowerEntry);
    }
    recompute_wave_gold();
    setSelectedTower(null);
    dirty = true;
    savePlacements();
  }

  function doSell() {
    if (!selectedTower) { debug('No tower selected'); return; }
    const towerIdx = activeCombatants.findIndex(t => t.obj === selectedTower!.obj);
    if (towerIdx < 0) { setSelectedTower(null); return; }
    const tower = activeCombatants[towerIdx];
    tower.obj.destroy();
    activeCombatants.splice(towerIdx, 1);
    // The projection refunds 80% of the wave-start cost for this id.
    recompute_wave_gold();
    setSelectedTower(null);
    dirty = true;
    savePlacements();
  }

  // ============================================================
  // Round
  // ============================================================

  function startRound() {
    if (roundStarted) return;
    roundStarted = true;
    gameState = 'battle';
    preview_snap_side = 0;
    set_sidebar_visible(false);
    set_round_button_display(text('ui_pause'), '#555555');
  }

  function spawnTick(dt: number) {
    if (allSpawned) return;
    let anyLeft = false;
    for (const sq of spawnQueue) {
      if (sq.remaining <= 0) continue;
      anyLeft = true;
      if (!sq.initialDone) {
        sq.spawnTimer += dt * 1000;
        if (sq.spawnTimer >= sq.initialDelayMs) {
          sq.initialDone = true;
          sq.spawnTimer = 0;
          doSpawn(sq.enemyId, undefined, undefined, sq.spawnPointId);
          sq.remaining--;
          if (sq.remaining > 0) {
            sq.nextIntervalMs = sample_spawn_interval_ms({
              min_ms: sq.intervalMinMs,
              max_ms: sq.intervalMaxMs
            });
          }
        }
        continue;
      }
      sq.spawnTimer += dt * 1000;
      if (sq.spawnTimer >= sq.nextIntervalMs) {
        sq.spawnTimer = 0;
        doSpawn(sq.enemyId, undefined, undefined, sq.spawnPointId);
        sq.remaining--;
        if (sq.remaining > 0) {
          sq.nextIntervalMs = sample_spawn_interval_ms({
            min_ms: sq.intervalMinMs,
            max_ms: sq.intervalMaxMs
          });
        }
      }
    }
    if (!anyLeft) allSpawned = true;
  }

  function doSpawn(enemyId: string,
                   deathX?: number, deathY?: number,
                   inheritPathId?: string, inheritWp?: number) {
    const cls = mobEnemyClassMap.get(enemyId);
    if (!cls || !mapMetadata?.spawnPoints.length) return;
    let targetPathId: string;
    let spawnX: number;
    let spawnY: number;
    if (deathX != null && deathY != null) {
      spawnX = deathX;
      spawnY = deathY;
      targetPathId = inheritPathId || mapMetadata.spawnPoints[0].targetPathId;
    } else {
      const sp = mapMetadata.spawnPoints.find((s: any) => s.id === inheritPathId) || mapMetadata.spawnPoints[0];
      spawnX = sp.x;
      spawnY = sp.y;
      targetPathId = sp.targetPathId;
    }
    const e = cls.spawn(spawnX, spawnY);
    const ev = e.var as EnemyVar;
    ev.enemyId = enemyId;
    ev.hp = cls.defaultHitpoints;
    ev.maxHp = cls.defaultHitpoints;
    e.zIndex = ev.hp;

    const p = pathMap.get(targetPathId);
    if (!p?.waypoints?.length) {
      console.log(`[TD] doSpawn: no waypoints for path ${targetPathId}`);
      despawn_enemy_without_reward(e, 'invalid_spawn_path');
      return;
    }
    const mobCfg = mobConfigs.get(enemyId);
    const spd = mobCfg?.speed || 1.0;
    ev.baseSpeed = spd;
    const wps = p.waypoints;
    const startIdx = deathX != null && inheritWp != null
      ? find_next_waypoint(wps, inheritWp!, deathX!, deathY!)
      : find_next_waypoint(wps, 0, spawnX, spawnY);
    if (startIdx >= wps.length) {
      console.log(`[TD] doSpawn: ${enemyId} all waypoints at spawn, stuck`);
      despawn_enemy_without_reward(e, 'invalid_spawn_path');
      return;
    }
    ev.waypointIndex = startIdx;
    ev.pathId = targetPathId;
    e.decelerationDistance = 0;
    // Sprite mirroring is automatic: the engine mirrors each frame from the
    // class default forward vector (set from config `forward_vector` above).

    e.onArrival(() => {
      const ev2 = e.var as EnemyVar;
      const idx = ev2.waypointIndex;
      const pid = ev2.pathId;
      const wpList = pathMap.get(pid)?.waypoints;
      if (!wpList) {
        despawn_enemy_without_reward(e, 'no_route_continuation');
        return;
      }
      const nextIdx = find_next_waypoint(wpList, idx + 1, e.x, e.y);
      ev2.waypointIndex = nextIdx;
      // Still waypoints left on current path → normal move
      if (nextIdx < wpList.length) {
        const nw = wpList[nextIdx];
        const s2 = mobConfigs.get(ev2.enemyId)?.speed || 1.0;
        const dx = nw.x - e.x;
        const dy = nw.y - e.y;
        const dist = Math.hypot(dx, dy);
        e.moveTo({ x: nw.x, y: nw.y }, dist / (s2 * 60));
        ev2.baseVelocity = e.velocity;
        return;
      }
      // Path waypoints exhausted — resolve end point / intersection / open exit
      resolve_after_path_end(e, ev2);
    });

    if (wps[startIdx]) {
      const dx = wps[startIdx].x - e.x;
      const dy = wps[startIdx].y - e.y;
      const dist = Math.hypot(dx, dy);
      e.moveTo({ x: wps[startIdx].x, y: wps[startIdx].y }, dist / (spd * 60));
      ev.baseVelocity = e.velocity;
    }
    console.log(`[TD] doSpawn: ${enemyId} at (${spawnX.toFixed(0)}, ${spawnY.toFixed(0)}) hp=${cls.defaultHitpoints} spd=${spd} waypoints=${wps.length} startIdx=${startIdx}`);
    e.logMovement();
  }

  /**
   * Spawns a dying mob's children with a small perpendicular spread so
   * multiple children do not occupy exactly the same point.
   *
   * @param e - The dying enemy
   * @param ev - The enemy's runtime state (path and waypoint)
   * @param mc - The dying mob's config
   */
  function spawn_death_children(e: Enemy, ev: EnemyVar, mc: MobConfig | undefined): void {
    const spawn_ids = mc?.spawn_on_death ?? [];
    if (spawn_ids.length === 0) return;
    if (spawn_ids.length === 1) {
      doSpawn(spawn_ids[0], e.x, e.y, ev.pathId, ev.waypointIndex);
      return;
    }

    const waypoints = pathMap.get(ev.pathId)?.waypoints as
      { x: number; y: number }[] | undefined;
    const next_waypoint = waypoints?.[ev.waypointIndex];
    let direction_x = next_waypoint ? next_waypoint.x - e.x : e.direction_x;
    let direction_y = next_waypoint ? next_waypoint.y - e.y : e.direction_y;
    const direction_length = Math.hypot(direction_x, direction_y);
    if (direction_length > 0.0001) {
      direction_x /= direction_length;
      direction_y /= direction_length;
    } else {
      direction_x = 1;
      direction_y = 0;
    }

    const child_width = Math.max(
      ...spawn_ids.map(id => mob_visual_width(id))
    );
    const spacing = Math.max(18, child_width);

    for (let i = 0; i < spawn_ids.length; i++) {
      const offset = (i - (spawn_ids.length - 1) / 2) * spacing;
      doSpawn(
        spawn_ids[i],
        e.x - direction_y * offset,
        e.y + direction_x * offset,
        ev.pathId,
        ev.waypointIndex
      );
    }
  }

  function enemyEscaped(e: Enemy) {
    currentLives = Math.max(0, currentLives - 1);
    livesLostThisWave++;
    const ev = e.var as EnemyVar;
    const eid = ev.enemyId;
    if (eid) leakedEnemies[eid] = (leakedEnemies[eid] || 0) + 1;
    const wp = pathMap.get(ev.pathId);
    console.log(`[TD] enemyEscaped: ${eid} path=${ev.pathId} wpIdx=${ev.waypointIndex}/${wp?.waypoints?.length} at (${e.x.toFixed(0)}, ${e.y.toFixed(0)}) lives=${currentLives}`);
    set_lives_display();
    enemies.delete(e);
    e.destroy();
    if (currentLives <= 0) { gameState = 'lost'; endGame(); }
  }

  function getProjectileType(t: { configId: string; flaskId?: string; piece: any }): string | null {
    const projIds = t.piece.projectile_ids as string[] | undefined;
    if (projIds && projIds.length > 0) {
      return t.flaskId || projIds[0];
    }
    const pid = t.piece.projectile_id as string | undefined;
    if (pid) return pid;
    if (['shortbow_archer', 'single_archer_tower', 'three_archer_tower'].includes(t.configId)) return 'hunting_arrow';
    if (t.configId === 'longbow_archer') return 'war_arrow';
    return null;
  }

  function predictIntercept(shooter: { x: number; y: number }, target: Enemy, projectileSpeed: number): { x: number; y: number } {
    const dx = target.x - shooter.x;
    const dy = target.y - shooter.y;
    const dist = Math.hypot(dx, dy);
    const travelTime = dist / projectileSpeed;
    return {
      x: target.x + target.direction_x * target.velocity * travelTime,
      y: target.y + target.direction_y * target.velocity * travelTime,
    };
  }

  function combatTick(dt: number) {
    for (const t of activeCombatants) {
      const range = t.piece.range || 0.2;  // range in board units
      const tdmg = t.piece.damage?.[Math.min(t.level, (t.piece.damage?.length || 1) - 1)] || 10;
      const targeting = t.targeting;

      t.atkTimer = (t.atkTimer === undefined ? t.attackPeriod : t.atkTimer) + dt;
      if (t.atkTimer < t.attackPeriod) continue;

      let fireX: number | null = null;
      let fireY: number | null = null;
      let reasonEnemy: Enemy | null = null;

      if (targeting === 'nearest_path') {
        const pt = getWeightedPathTarget(t);
        if (pt) { fireX = pt.x; fireY = pt.y; }
      } else if (targeting === 'selectable') {
        const st = t.selectableTarget;
        if (st) { fireX = st.x; fireY = st.y; }
      } else {
        let target: Enemy | null = null;
        const tLx = piece_logical_x(t);
        const tLy = piece_logical_y(t);
        if (targeting === 'closest') {
          let best = range;
          for (const e of enemies) {
            const d = Math.hypot(e.x - tLx, e.y - tLy);
            if (d > range) continue;
            if (d < best) { best = d; target = e; }
          }
        } else if (targeting === 'first') {
          let bestDepth = Infinity;
          let bestWpIdx = -1;
          for (const e of enemies) {
            const d = Math.hypot(e.x - tLx, e.y - tLy);
            if (d > range) continue;
            const ev = e.var as EnemyVar;
            const depth = pathDepthCache.get(ev.pathId) ?? Infinity;
            const wpIdx = ev.waypointIndex;
            if (depth < bestDepth || (depth === bestDepth && wpIdx > bestWpIdx)) {
              bestDepth = depth;
              bestWpIdx = wpIdx;
              target = e;
            }
          }
        } else {
          let bestVal = targeting === 'strongest' ? -1 : Infinity;
          for (const e of enemies) {
            const d = Math.hypot(e.x - tLx, e.y - tLy);
            if (d > range) continue;
            const ev = e.var as EnemyVar;
            const val = targeting === 'strongest' ? (ev.maxHp || 0) : (ev.hp || 0);
            if (targeting === 'strongest' ? val > bestVal : val < bestVal) { bestVal = val; target = e; }
          }
        }
        if (target) {
          fireX = target.x; fireY = target.y;
          reasonEnemy = target;
        }
      }

      if (fireX === null) continue;
      const fx = fireX;
      const fy = fireY!;

      t.atkTimer = 0;
      const projType = getProjectileType(t);
      if (!projType) continue;
      const pClass = projectileClasses[projType];
      if (!pClass) continue;
      const p = pClass.spawn(t.obj.x + t.projOrigin.x, t.obj.y + t.projOrigin.y);
      const cfg = projectileConfigs.get(projType)!;
      const pv = p.var as ProjectileVar;

      if (cfg.orbit_radius) {
        pv.isOrbital = true;
        p.singleCollisionOnly = false;
        pv.hitEnemies = new Set();
        p.alignToTravel = false;
        const angleDeg = Math.atan2(fy - t.obj.y, fx - t.obj.x) * (180 / Math.PI);
        const arcDeg = cfg.arc_degrees || 90;
        p.circleAround({
          center: t.obj,
          radius: cfg.orbit_radius,
          velocity: cfg.speed || 800,
          startAngleDeg: angleDeg - arcDeg / 2,
          arcDeg: arcDeg,
          facing: { x: 0, y: 1 },
          fadeInTime: (cfg.fade_in_ms || 15) / 1000,
          fadeOutTime: (cfg.fade_out_ms || 15) / 1000,
          onComplete: () => p.destroy(),
        });
        p.onCollisionWithEnemy((enemy: Enemy) => {
          const hitSet = pv.hitEnemies;
          if (hitSet.has(enemy)) return;
          hitSet.add(enemy);
          hitEnemy(enemy, tdmg);
        });
        continue;
      }

      const aeCfg = cfg.area_effect;
      if (aeCfg) {
        // Flask projectile — no direct damage, spawns pool on impact
        p.setSpeed(cfg.speed || 400);
        p.setOrientationTowards({ x: fx, y: fy });
        pv.targetX = fx;
        pv.targetY = fy;
        pv.aeCfg = aeCfg;
      } else {
        // Standard homing projectile (arrows)
        pv.dmg = tdmg;
        pv.aoe = (t.piece.area_of_effect?.radius || 0);  // AoE radius in board units
        p.setSpeed(cfg.speed || 1600);
        if (reasonEnemy) {
          p.setOrientationTowards(predictIntercept(t.obj, reasonEnemy, cfg.speed || 1600));
        } else {
          p.setOrientationTowards({ x: fx, y: fy });
        }
        p.onCollisionWithEnemy((enemy: Enemy) => {
          const hitDmg = pv.dmg || 10;
          const hitAoe = pv.aoe || 0;
          console.log(`[TD] projHit: ${t.configId} → ${(enemy.var as EnemyVar).enemyId} dmg=${hitDmg} dist=${Math.hypot(enemy.x - p.x, enemy.y - p.y).toFixed(1)}`);
          if (hitAoe > 0) {
            for (const e of enemies) {
              if (Math.hypot(e.x - enemy.x, e.y - enemy.y) <= hitAoe) hitEnemy(e, hitDmg);
            }
          } else {
            hitEnemy(enemy, hitDmg);
          }
          p.destroy();
        });
      }
    }
  }

  function hitEnemy(e: Enemy, dmg: number) {
    const ev = e.var as EnemyVar;
    const before = ev.hp;
    ev.hp = (ev.hp || 0) - dmg;
    console.log(`[TD] hitEnemy: ${ev.enemyId} ${before} -> ${ev.hp} dmg=${dmg}`);
    if (ev.hp <= 0) {
      const mobId = ev.enemyId;
      const mc = mobConfigs.get(mobId);
      award_kill_gold(mobId);
      console.log(`[TD] hitEnemy: ${mobId} killed, reward=${mc?.reward_gold || 1}`);
      spawn_death_children(e, ev, mc);
      enemies.delete(e);
      e.destroy();
    }
  }

  function checkEnd() {
    if (allSpawned && enemies.size === 0 && currentLives > 0 && !roundInTransition) {
      if (currentRound < totalRounds) {
        advanceRound();
      } else {
        gameState = 'won';
        endGame();
      }
    }
  }

  /**
   * Waits before retrying an ambiguous completion request.
   *
   * @param milliseconds - Delay in milliseconds
   * @returns Promise resolved after the delay
   */
  function wait_ms(milliseconds: number): Promise<void> {
    return new Promise(resolve => setTimeout(resolve, milliseconds));
  }

  /**
   * Installs an authoritative wave start from the server.
   *
   * @param schedule - Spawn schedule for the new wave
   * @param round_number - Current wave number
   * @param total_rounds - Total waves in the level
   * @param lives - Lives remaining
   * @param gold - Wave-start copper
   * @param gold_limit - Per-wave bounty limit
   * @param start_placements - Server's wave-start placement snapshot
   */
  function install_next_wave(
    schedule: AdvanceResponse['spawn_schedule'],
    round_number: number,
    total_rounds: number,
    lives: number | null | undefined,
    gold: number | null | undefined,
    gold_limit: number | null | undefined,
    start_placements: placement_snapshot[]
  ): void {
    currentRound = round_number;
    totalRounds = total_rounds;

    for (const e of Array.from(enemies)) {
      enemies.delete(e);
      e.destroy();
    }
    for (const p of Array.from(projectiles)) {
      projectiles.delete(p);
      p.destroy();
    }

    spawnQueue = build_spawn_queue(schedule || []);

    allSpawned = false;
    roundStarted = false;
    preview_snap_side = 0;
    set_sidebar_visible(true);

    if (lives != null) currentLives = lives;
    if (gold != null) {
      currentGold = gold;
      roundStartGold = gold;
    }
    roundGoldLimit = clamp_round_gold_limit(gold_limit ?? roundGoldLimit);
    roundEarnedGold = 0;
    livesLostThisWave = 0;
    leakedEnemies = {};
    despawnedEnemies = {};
    roundStartPlacements = start_placements;
    advance_placement_id_block();
    recompute_wave_gold();
    set_lives_display();
    set_round_start_label();
    errorMsg = null;
    clear_td_request_id();
  }

  /**
   * Applies a successful advance or game-over response.
   *
   * @param ar - Server advance response
   * @param submitted_snapshots - Placements sent with the report
   */
  function apply_advance_response(
    ar: AdvanceResponse,
    submitted_snapshots: placement_snapshot[]
  ): void {
    if (ar.next_round) {
      install_next_wave(
        ar.spawn_schedule || [],
        ar.round_number,
        ar.total_rounds,
        ar.lives,
        ar.gold,
        ar.round_gold_limit,
        submitted_snapshots
      );
      return;
    }

    console.log('[TD] advanceRound: no next_round, ending game');
    gameState = ar.won ? 'won' : 'lost';
    placementMode = null;
    boardDragActive = false;
    dragUnitId = null;
    preview_snap_side = 0;
    setSelectedTower(null);
    clear_saved_td_state();
    clear_td_request_id();
    errorMsg = null;
    onComplete({
      completed: ar.completed || false,
      score: ar.score || 0,
      new_best_score: ar.new_best_score || 0,
      times_played: ar.times_played || 0,
      all_levels_done: ar.all_levels_done || false,
      base_unlocked: ar.base_unlocked || false,
      game_phase: ar.game_phase || 'initial_mission',
      next_level_id: null,
      rewards: ar.rewards || {},
      completion_bonus: ar.completion_bonus,
      unspent_copper_bonus: ar.unspent_copper_bonus,
      land_patent_earned: ar.land_patent_earned || false,
      baron_right_earned: ar.baron_right_earned || false,
      new_unlocks: ar.new_unlocks as NewUnlocks | undefined,
      silver_formatted: ar.silver_formatted
    });
  }

  /**
   * Builds the per-wave completion counters sent to the server.
   *
   * @param override_lives_lost - Optional forced lives total (e.g. 100 on loss)
   * @returns Current lives lost, leaked-enemy map, and despawned-enemy map
   */
  function build_wave_completion_counts(override_lives_lost?: number): wave_completion_counts {
    return {
      lives_lost: override_lives_lost ?? livesLostThisWave,
      leaked_enemies: leakedEnemies,
      despawned_enemies: despawnedEnemies
    };
  }

  async function advanceRound() {
    roundInTransition = true;
    gameState = 'idle';
    errorMsg = null;
    try {
      // Capture the exact set sent to the server. It becomes the next wave's
      // cost baseline, so a placement made while this request is in flight is
      // still charged in the new wave.
      const submitted_placements = activeCombatants.map(t => ({
        id: t.placementId,
        config_id: t.configId,
        x: t.obj.x,
        y: t.obj.y,
        level: t.level,
        targeting: t.targeting,
        flask_id: t.flaskId
      }));
      const submitted_snapshots: placement_snapshot[] =
        submitted_placements.map(p => ({
          id: p.id,
          config_id: p.config_id,
          level: p.level ?? 0
        }));

      let ar: AdvanceResponse | null = null;
      let request_attempt = 0;
      const completion_counts = build_wave_completion_counts();
      while (!ar && request_attempt < 3) {
        request_attempt += 1;
        try {
          ar = await tdRound(characterId, {
            session_id: (tdData as unknown as KickoffResponse).session_id,
            request_id: next_td_request_id('advance'),
            lives_lost: completion_counts.lives_lost,
            leaked_enemies: completion_counts.leaked_enemies,
            despawned_enemies: completion_counts.despawned_enemies,
            placements: submitted_placements
          }) as unknown as AdvanceResponse;
        } catch (e) {
          if (e instanceof SessionExpiredError) {
            clear_td_request_id();
            return;
          }
          if (e instanceof RequestReconnectError) {
            console.warn('[TD] advance is reconnecting');
            errorMsg = await localized_error('ui_td_error_advance_round');
            return;
          }
          if (e instanceof RequestAmbiguousError) {
            await wait_ms(request_attempt * 750);
            continue;
          }
          if (e instanceof ApiDomainError) {
            errorMsg = await localized_error('ui_td_error_advance_round');
            console.error('[TD] Failed to advance round:', e);
            return;
          }
          errorMsg = await localized_error('ui_td_error_advance_round');
          console.error('[TD] Failed to advance round:', e);
          return;
        }
      }

      if (!ar) {
        errorMsg = await localized_error('ui_td_error_advance_round');
        console.error('[TD] Failed to advance round after retries');
        return;
      }

      console.log('[TD] advanceRound response:', ar);
      try {
        apply_advance_response(ar, submitted_snapshots);
      } catch (e) {
        // The server has already advanced. Never navigate to tasks/hydes
        // because a local UI application step failed.
        console.error('[TD] Failed to apply advance response:', e);
        errorMsg = await localized_error('ui_td_error_advance_round');
      }
    } finally {
      roundInTransition = false;
    }
  }

  async function endGame(forceLoss = false, forfeited = false) {
    placementMode = null;
    boardDragActive = false;
    dragUnitId = null;
    preview_snap_side = 0;
    selectedTower = null;
    errorMsg = null;
    set_sidebar_visible(true);

    const submitted_placements = forceLoss
      ? []
      : activeCombatants.map(t => ({
          id: t.placementId,
          config_id: t.configId,
          x: t.obj.x,
          y: t.obj.y,
          level: t.level,
          targeting: t.targeting,
          flask_id: t.flaskId
        }));

    let cr: TDRoundCompleteResponse | null = null;
    let request_attempt = 0;
    const completion_counts = build_wave_completion_counts(forceLoss ? 100 : undefined);
    while (!cr && request_attempt < 3) {
      request_attempt += 1;
      try {
        cr = await tdRound(characterId, {
          session_id: (tdData as unknown as KickoffResponse).session_id,
          request_id: next_td_request_id('end'),
          lives_lost: completion_counts.lives_lost,
          leaked_enemies: completion_counts.leaked_enemies,
          despawned_enemies: completion_counts.despawned_enemies,
          placements: submitted_placements
        }) as TDRoundCompleteResponse;
      } catch (e) {
        if (e instanceof SessionExpiredError) {
          clear_td_request_id();
          return;
        }
        if (e instanceof RequestReconnectError) {
          console.warn('[TD] end game is reconnecting');
          errorMsg = await localized_error('ui_td_error_end_game');
          return;
        }
        if (e instanceof RequestAmbiguousError) {
          await wait_ms(request_attempt * 750);
          continue;
        }
        if (e instanceof ApiDomainError) {
          errorMsg = await localized_error('ui_td_error_end_game');
          console.error('[TD] Failed to end game:', e);
          return;
        }
        errorMsg = await localized_error('ui_td_error_end_game');
        console.error('[TD] Failed to end game:', e);
        return;
      }
    }

    if (!cr) {
      errorMsg = await localized_error('ui_td_error_end_game');
      console.error('[TD] Failed to end game after retries');
      return;
    }

    clear_saved_td_state();
    clear_td_request_id();
    errorMsg = null;
    onComplete({
      completed: cr.completed,
      score: cr.score,
      new_best_score: cr.new_best_score,
      times_played: cr.times_played,
      all_levels_done: cr.all_levels_done,
      base_unlocked: cr.base_unlocked || false,
      game_phase: cr.game_phase || 'initial_mission',
      next_level_id: null,
      rewards: cr.rewards || {},
      completion_bonus: cr.completion_bonus,
      unspent_copper_bonus: cr.unspent_copper_bonus,
      land_patent_earned: cr.land_patent_earned || false,
      baron_right_earned: cr.baron_right_earned || false,
      new_unlocks: cr.new_unlocks,
      silver_formatted: cr.silver_formatted
    }, forfeited);
  }

  function forfeitGame() {
    if (gameState === 'won' || gameState === 'lost') return;
    clear_saved_td_state();
    gameState = 'lost';
    // Always end the server session so a forfeit cannot resume the old wave
    // with its copper. The next attempt starts at wave 1.
    endGame(true, true);
  }

  // ============================================================
  // Init
  // ============================================================

  async function getTdData(): Promise<TDRoundKickoffResponse> {
    const pending = await getConfig<any>('pending_custom_game');
    if (pending) {
      await deleteConfig('pending_custom_game');
      return pending as TDRoundKickoffResponse;
    }
    return await tdRound(characterId, { mini_game: miniGame, level_id: levelId }) as TDRoundKickoffResponse;
  }

  async function initEngineWithData() {
    const kd = tdData as unknown as KickoffResponse;

    // Load saved placements from OPFS on resume. The wave always restarts, so
    // only the placement set is restored; gold/lives/kills are never restored.
    if (kd.resumed) {
      try {
        const saved = await getConfig<SavedTDState>("td_placements");
        const round_matches =
          saved?.round_number == null || saved.round_number === kd.round_number;
        if (
          saved &&
          saved.session_id === kd.session_id &&
          saved.character_id === characterId &&
          Array.isArray(saved.placements) &&
          round_matches
        ) {
          pendingRestore = saved.placements;
        }
      } catch (e) {
        console.log('[TD] Failed to load saved placements:', e);
      }
    } else {
      clear_saved_td_state();
    }

    await load_td_texts(tdData as TDRoundKickoffResponse);
    // Canvas-unit HUD ink snapshot for this session. Effects are paint-only and
    // are never reapplied by apply_canvas_size_layout().
    td_hud_theme = load_td_ui_theme(
      (tdData as TDRoundKickoffResponse).ui_theme
    );

    // Canvas sized to board dimensions (sidebar is an overlay)
    canvasEl.width = BW;
    canvasEl.height = BH;
    setBoardSize(BW, BH);
    initEngine(canvasEl, debugEl, false, setupGame);
    canvas_ready = true;
    fit_canvas_to_viewport();

    // Native listeners for board click-and-drag placement
    const onMouseDown = (e: MouseEvent) => {
      if (placementMode && e.button === 0) {
        const point = client_point_to_board(e.clientX, e.clientY);
        const bx = point?.x ?? BW;
        console.log('native mousedown: placementMode=', placementMode, 'bx=', bx, 'bw=', BW);
        if (bx < BW) boardDragActive = true;
      }
    };
    const onMouseUp = (e: MouseEvent) => {
      if (e.button !== 0) return;
      boardDragActive = false;
      if (placementMode) {
        const point = client_point_to_board(e.clientX, e.clientY);
        console.log('native mouseup: placing', placementMode, 'at', point);
        if (
          point &&
          point.x < BW &&
          point.y >= 0 &&
          point.y < BH
        ) {
          const cfg = pieceConfigs.get(placementMode);
          const pcost = cfg?.cost?.[0]?.gold || 0;
          if (currentGold >= pcost) tryPlace(point.x, point.y, placementMode, preview_snap_side);
        }
        placementMode = null;
        preview_snap_side = 0;
      }
    };
    canvasEl.addEventListener('mousedown', onMouseDown);
    canvasEl.addEventListener('mouseup', onMouseUp);
    native_placement_cleanup = () => {
      canvasEl.removeEventListener('mousedown', onMouseDown);
      canvasEl.removeEventListener('mouseup', onMouseUp);
    };
  }

  async function init() {
    try {
      // Show localized loading text while the session request is in flight.
      loadTexts(['ui_loading', 'ui_td_loading'])
        .then((texts) => {
          td_texts = { ...td_texts, ...texts };
        })
        .catch(() => { /* keep empty loading text */ });

      const data = await getTdData();

      // Phase transition redirect from server (all levels done, stuck phase)
      if ((data as any).land_patent_earned) {
        onComplete({
          completed: true,
          game_over: true,
          won: true,
          all_levels_done: true,
          land_patent_earned: true,
          game_phase: (data as any).game_phase || 'land_patent',
          score: 0,
          lives: 0,
          gold: 0,
          rewards: {},
          new_best_score: 0,
          times_played: 0
        } as unknown as EndMiniGameResponse);
        return;
      }

      tdData = data;
      await initEngineWithData();
    } catch (e) {
      if (e instanceof SessionExpiredError) {
        loading = false;
        return;
      }
      const msg = await localized_error('ui_td_error_load_session');
      errorMsg = msg;
      loading = false;
      if (e instanceof RequestReconnectError || e instanceof RequestAmbiguousError) {
        console.error('[TD] Failed to start (transport):', e);
        return;
      }
      onError(msg);
      console.error('[TD] Failed to start:', e);
    }
  }

  $effect(() => {
    if (!shell_element || !canvas_ready) return;
    // Re-fit immediately when CSS rotation changes; the observer also catches
    // the resulting shell size change.
    void rotated_view;
    fit_canvas_to_viewport();
    return observe_viewport_changes(shell_element, fit_canvas_to_viewport);
  });

  $effect(() => {
    if (!shell_element || !rotated_view || !canvas_ready) return;
    return install_rotated_input_transform(canvasEl, shell_element);
  });

  onMount(() => {
    canvas_ready = true;
    init();
  });

  onDestroy(() => {
    mob_sprite_load_generation += 1;
    if (saveInterval) clearInterval(saveInterval);
    savePlacements();
    native_placement_cleanup?.();
    native_placement_cleanup = null;
    tour_registry.clear();
    tour_ready = false;
    try { destroyEngine(); } catch (_e) { /* ignore */ }
  });
</script>

  <div style="width: 100%; height: 100%; min-height: 0; position: relative; display: flex; justify-content: center; align-items: center; background: #000;">
  {#if loading}
    <div class="d-flex justify-content-center align-items-center position-absolute top-0 start-0 w-100 h-100" style="z-index: 10; background: rgba(0,0,0,0.7);">
      <div class="text-center">
        <div class="spinner-border mb-3 text-light" role="status">
          <span class="visually-hidden">{text('ui_loading')}</span>
        </div>
        <p class="text-light">{text('ui_td_loading')}</p>
      </div>
    </div>
  {/if}
  {#if errorMsg}
    <div class="position-absolute top-0 start-0 w-100 p-3" style="z-index: 11;">
      <div class="alert alert-danger">{errorMsg}</div>
    </div>
  {/if}
  <div style="position: relative; display: inline-block; line-height: 0;">
    <canvas
      bind:this={canvasEl}
      tabindex="0"
      aria-label={text('ui_td_board_aria_label')}
      style="display: block; touch-action: none;"
    ></canvas>
    {#if canvas_ready}
      <GuidedTourHost
        bind:this={guided_tour_host}
        canvas={canvasEl}
        character_id={characterId}
        game="tower_defense"
        target_registry={tour_registry}
        definition_id="td_first_steps"
        ready={tour_ready}
        can_auto_start={!roundStarted}
      />
    {/if}
  </div>
  <div bind:this={debugEl} style="display: none;"></div>
  {#if help_open}
    <GameText
      overlay
      id={HELP_OVERLAY_TEXT_ID}
      on_dismiss={close_help}
      continue_label={text(HELP_BUTTON_CLOSE_LABEL_ID)}
    />
  {/if}
</div>
