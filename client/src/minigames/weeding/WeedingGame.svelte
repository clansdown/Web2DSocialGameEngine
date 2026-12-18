<script lang="ts">
  import { onMount, onDestroy, tick, getContext } from 'svelte';
  import { startWeedingSession, submitWeedingTurn } from '../../lib/game_state';
  import type { WeedingSessionState, WeedingTurnRequest, WeedingTurnResponse, WeedingActionItem, BoardChange, GridSquare, RawToolConfig, RawWeedingMapConfig, RawPlantConfig } from './weeding_types';
  import type { EndMiniGameResponse } from '../../lib/api';
  import { loadTexts, apply_text_tokens } from '../../lib/text';
  import { fit_canvas_contain, observe_viewport_changes } from '../../lib/canvas_fit';
  import { install_rotated_input_transform } from '../../lib/rotated_input';
  import {
    MINI_GAME_VIEWPORT_CONTEXT,
    type mini_game_viewport_context
  } from '../../lib/mini_game_viewport';
  import { getConfig, deleteConfig } from '../../lib/storage';
  import { asset_url, rewrite_asset_urls } from '../../lib/public_urls';
  import { marked } from 'marked';
  import GuidedTourHost from '../../components/GuidedTourHost.svelte';
  import { create_tour_target_registry } from '../../lib/tours/tour_targets';
  import { register_wd_tour_targets } from './wd_tour_targets';
  import {
    DEFAULT_SPRITE_BOX,
    sprite_box_for_cell,
    sprite_box_for_config,
    type sprite_box,
    type sprite_box_config
  } from './sprite_box';
  import { finishTour, getActiveTourController } from '../../../SimpleGame/ui/src/lib/tour/tour-session';

  import {
    initEngine, setBoardSize, afterDraw, getMousePosition,
    gameObjects, setBackground,
    setBackgroundMode, setCameraFollowsPlayer, destroyEngine,
    setViewportAutoResize
  } from '../../../SimpleGame/ui/src/lib/simplegame';
  import {
    GameObject, GameObjectClass, createText
  } from '../../../SimpleGame/ui/src/lib/gameclasses';
  import type { Text } from '../../../SimpleGame/ui/src/lib/gameclasses';
  import { ButtonClass } from '../../../SimpleGame/ui/src/lib/button';
  import type { Button } from '../../../SimpleGame/ui/src/lib/button';
  import { Column, LayoutJustify } from '../../../SimpleGame/ui/src/lib/layout';
  import type { TourRect } from '../../../SimpleGame/ui/src/lib/tour/tour-types';

  interface Props {
    characterId: number;
    levelId: number;
    onComplete: (results: EndMiniGameResponse) => void;
    onError: (msg: string) => void;
  }

  let { characterId, levelId, onComplete, onError }: Props = $props();

  let canvas = $state<HTMLCanvasElement | null>(null);
  let loading = $state(true);
  let error = $state<string | null>(null);
  let turnPending = $state(false);

  const viewport_context = getContext<mini_game_viewport_context>(
    MINI_GAME_VIEWPORT_CONTEXT
  );
  const shell_store = viewport_context.shell;
  const rotated_store = viewport_context.rotated;
  let shell_element = $derived($shell_store);
  let rotated_view = $derived($rotated_store);

  const WD_TEXT_IDS: string[] = [
    'ui_wd_round_status',
    'ui_wd_actions_status',
    'ui_wd_forfeit',
    'ui_wd_finished',
    'ui_wd_tour',
    'ui_wd_loading',
    'ui_wd_board_aria_label',
    'ui_wd_error_start',
    'ui_wd_error_turn',
    'ui_wd_error_forfeit',
    'ui_wd_error_generic',
    'wd_error_cannot_use',
    'ui_loading'
  ];
  let wd_texts = $state<Record<string, string>>({});

  let sessionId = $state(0);
  let boardData: GridSquare[][] | null = $state(null);
  let round = $state(1);
  let actionsRemaining = $state(2);
  let maxActions = $state(2);
  let equippedToolId = $state<string | null>(null);
  let selectedCrop = $state<string | null>(null);
  let par = $state(0);
  let score = $state(0);
  let won = $state(false);
  let message = $state('');
  let cannotUseText = $state('');
  let outroText: string | null = $state(null);
  let outroTextId: string | null = $state(null);
  let isToolAnimating = $state(false);
  let awaitingRound = $state(false);

  let tools: RawToolConfig[] = $state([]);
  let plants: RawPlantConfig[] = $state([]);
  let mapMeta: RawWeedingMapConfig | null = $state(null);
  let rockImageFile = $state<string | null>(null);
  let rockSprite: sprite_box_config = $state({ ...DEFAULT_SPRITE_BOX });

  let lastTurnResponse: WeedingTurnResponse | null = $state(null);

  let pendingActions: WeedingActionItem[] = [];
  let lastActionWasSwitch = false;
  let fadingCells: WeedingCellObj[] = [];

  let weedingCells: WeedingCellObj[] = [];
  let toolButtons: Button[] = [];
  let toolButtonMap: Map<string, Button> = new Map();
  let cropButtonMap: Map<string, Button> = new Map();
  let roundText: Text | null = null;
  let actionsText: Text | null = null;
  let messageText: Text | null = null;
  let forfeitButton: Button | null = null;
  let tourButton: Button | null = null;

  let canvas_ready = $state(false);
  let tour_ready = $state(false);
  const tour_registry = create_tour_target_registry();
  let guided_tour_host = $state<{
    start_tour: (tour_id?: string) => Promise<boolean>;
    has_tour_for_level: () => Promise<boolean>;
    complete_action: (action_id: string) => boolean;
    begin_action: (action_id: string) => boolean;
    start_tour_once: (tour_id: string) => Promise<boolean>;
  } | null>(null);

  const spriteCache: Map<string, HTMLImageElement> = new Map();
  let engineInited = false;

  const BW = 1600;
  const BH = 900;
  const TOOL_ANIM_REFERENCE_CELL_SIZE = 173.25;
  /** Action ID a guided tour step can wait on before showing the next card. */
  const TOOL_ACTION_COMPLETE = 'tool_action_complete';

  /**
   * True while a click must be ignored: a batch is in flight, the board is won,
   * or a tool animation is playing.
   *
   * The tour overlay normally shields the board, but it is suspended while an
   * action plays, so every canvas control (cells, tool/crop buttons, forfeit,
   * tour) must gate on this.
   *
   * @returns True when input is locked
   */
  function is_input_locked(): boolean {
    return turnPending || won || isToolAnimating;
  }

  /**
   * Opens the guided-tour action window before a tool action animates.
   *
   * @param action_id - Action identifier the tour step is waiting on
   * @returns void
   */
  function notify_tour_action_start(action_id: string): void {
    guided_tour_host?.begin_action(action_id);
  }

  /**
   * Notifies the guided tour that a board action finished animating.
   *
   * The `first_cut` step defers its advance until this signal so the next card
   * does not cover the swing and the board update has already been applied.
   *
   * @param action_id - Action identifier the tour step is waiting on
   * @returns void
   */
  function notify_tour_action_complete(action_id: string): void {
    guided_tour_host?.complete_action(action_id);
  }

  /**
   * Returns a localized assarter text value.
   *
   * @param text_id - Text-system id
   * @returns Localized text
   */
  function text(text_id: string): string {
    return wd_texts[text_id] ?? '';
  }

  /**
   * Formats a text template with placeholders.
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

  function format_round_status(): string {
    return format_text('ui_wd_round_status', {
      round: String(round),
      par: String(par)
    });
  }

  function format_actions_status(): string {
    return format_text('ui_wd_actions_status', {
      actions: String(actionsRemaining),
      max: String(maxActions)
    });
  }

  /**
   * Loads all assarter UI text before the canvas is initialized.
   */
  async function load_wd_texts(): Promise<void> {
    try {
      wd_texts = await loadTexts(WD_TEXT_IDS);
      cannotUseText = text('wd_error_cannot_use');
    } catch (e) {
      console.error('[Weeding] Failed to load text:', e);
      wd_texts = {};
    }
  }

  /**
   * Loads a localized error message for the UI.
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

  /**
   * Resolves a server message id into localized HUD text.
   *
   * @param message_id - Server message id
   */
  async function set_message_id(message_id: string | null | undefined): Promise<void> {
    if (!message_id) {
      message = '';
      updateHUD();
      return;
    }
    try {
      const texts = await loadTexts([message_id]);
      message = texts[message_id] ?? '';
    } catch {
      message = '';
    }
    updateHUD();
  }

  /**
   * Fits the canvas inside the mini-game shell, preserving aspect.
   */
  function fit_canvas_to_viewport(): void {
    if (!canvas || !shell_element) return;
    const fit = fit_canvas_contain(shell_element.clientWidth, shell_element.clientHeight, BW / BH);
    canvas.style.width = `${fit.width}px`;
    canvas.style.height = `${fit.height}px`;
  }

  let plantClasses: Map<string, GameObjectClass> = new Map();
  let emptyCellClass: GameObjectClass;
  let cellSize = 0;
  let gridCols = 0;
  let gridRows = 0;

  function computePlantSize(plantType: string | null): sprite_box {
    if (!plantType) return { w: cellSize, h: cellSize };
    const plant = plants.find((p) => p.id === plantType);
    if (!plant || !plant.sprite || plant.sprite.overlap_x === undefined) {
      return { w: cellSize, h: cellSize };
    }
    return sprite_box_for_cell(
      cellSize,
      plant.sprite.render_width,
      plant.sprite.render_height,
      plant.sprite.overlap_x,
      plant.sprite.overlap_y
    );
  }

  class WeedingCellObj extends GameObject {
    gridX: number = 0;
    gridY: number = 0;
    plantType: string | null = null;
    progress: number = 0;
    actionsNeeded: number = 0;
    isSmotherCrop: boolean = false;
    isBlocked: boolean = false;
    isAccessible: boolean = false;
    plantObj: GameObject | null = null;

    constructor(cls: GameObjectClass, cx: number, cy: number,
                gridX: number, gridY: number, cell: GridSquare) {
      super(cls, cx, cy);
      this.gridX = gridX;
      this.gridY = gridY;
      this.width = cellSize;
      this.height = cellSize;
      this.hitboxWidth = cellSize;
      this.hitboxHeight = cellSize;
      this.zIndex = 10;
      this.velocity = 0;
      this.standardMovement = false;
      this.updateFromCell(cell);
    }

    updateFromCell(cell: GridSquare): void {
      this.plantType = cell.plant_type;
      this.progress = cell.progress;
      this.actionsNeeded = cell.actions_needed;
      this.isSmotherCrop = cell.is_smother_crop;
      this.isBlocked = cell.is_blocked;
      this.isAccessible = cell.is_accessible;
    }
  }

  function loadImage(url: string): Promise<HTMLImageElement> {
    return new Promise<HTMLImageElement>((resolve) => {
      const img = new Image();
      img.onload = () => resolve(img);
      img.onerror = () => {
        console.log(`Failed to load image: ${url}`);
        resolve(img);
      };
      img.src = url;
    });
  }

  async function preloadImages(): Promise<void> {
    const loads: Promise<void>[] = [];
    for (const p of plants) {
      const url = asset_url(`/images/weeding/plants/${p.sprite.image_file}`);
      loads.push(loadImage(url).then((img: HTMLImageElement) => { spriteCache.set(p.id, img); }));
    }
    for (const t of tools) {
      const url = asset_url(`/images/weeding/tools/${t.sprite.image_file}`);
      loads.push(loadImage(url).then((img: HTMLImageElement) => { spriteCache.set(`tool_${t.id}`, img); }));
    }
    if (rockImageFile) {
      loads.push(loadImage(asset_url(`/images/weeding/rocks/${rockImageFile}`)).then((img: HTMLImageElement) => {
        spriteCache.set('rock', img);
      }));
    }
    await Promise.all(loads);
  }

  function isToolValidForCell(cell: WeedingCellObj): boolean {
    if (!equippedToolId) return false;
    if (cell.isBlocked) return false;
    if (cell.isSmotherCrop) return false;
    if (cell.plantType === null) return findTool(equippedToolId)?.can_plant === true;
    const plantCfg = plants.find((p) => p.id === cell.plantType);
    return !!plantCfg?.tools[equippedToolId];
  }

  function drawRockCell(
    ctx: CanvasRenderingContext2D,
    center_x: number,
    center_y: number
  ): void {
    const rock_image = spriteCache.get('rock');
    if (rock_image && rock_image.complete && rock_image.naturalWidth > 0) {
      // Stretched into the same box a plant occupies, never aspect-fit: the
      // board's sprites all share one authored frame so a rock reads exactly
      // like its neighbours.
      const rock_box = sprite_box_for_config(cellSize, rockSprite);
      ctx.drawImage(
        rock_image,
        center_x - rock_box.w / 2,
        center_y - rock_box.h / 2,
        rock_box.w,
        rock_box.h
      );
      return;
    }

    const radius = Math.max(3, cellSize * 0.32);
    ctx.fillStyle = '#8a8a8a';
    ctx.beginPath();
    ctx.arc(center_x, center_y, radius, 0, Math.PI * 2);
    ctx.fill();
    ctx.strokeStyle = '#4a4a4a';
    ctx.lineWidth = Math.max(2, cellSize * 0.04);
    ctx.stroke();
  }

  function drawWeedingOverlay(ctx: CanvasRenderingContext2D, ox: number, oy: number): void {
    // Turn progress bar
    {
      const progress = awaitingRound
        ? 1.0
        : Math.min((maxActions - actionsRemaining) / maxActions, 1);
      const barW = 280;
      const barH = 14;
      const barCX = BW / 2 - ox;
      const barY = 42 - oy;
      const bx = barCX - barW / 2;
      const by = barY - barH / 2;

      ctx.fillStyle = '#3a3a35';
      ctx.beginPath();
      ctx.roundRect(bx, by, barW, barH, 5);
      ctx.fill();

      ctx.fillStyle = '#f0d050';
      ctx.beginPath();
      ctx.roundRect(bx, by, barW * progress, barH, 5);
      ctx.fill();

      ctx.strokeStyle = '#5a5a4a';
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(bx, by, barW, barH, 5);
      ctx.stroke();
    }

    if (equippedToolId && !isToolAnimating && !won) {
      const mouse = getMousePosition();
      const img = spriteCache.get(`tool_${equippedToolId}`);
      if (img && img.complete && img.naturalWidth > 0) {
        const cursorSize = cellSize * 0.8;
        const scale = cursorSize / Math.max(img.naturalWidth, img.naturalHeight);
        const sw = img.naturalWidth * scale;
        const sh = img.naturalHeight * scale;
        const drawX = mouse.x - ox - sw / 2;
        const drawY = mouse.y - oy - sh / 2;
        ctx.drawImage(img, drawX, drawY, sw, sh);

        // Check tool validity on hovered cell
        const hoveredCell = weedingCells.find((c) => {
          const hw = c.hitboxWidth / 2;
          const hh = c.hitboxHeight / 2;
          return mouse.x >= c.x - hw && mouse.x <= c.x + hw && mouse.y >= c.y - hh && mouse.y <= c.y + hh;
        });
        const valid = !hoveredCell || hoveredCell.isBlocked || isToolValidForCell(hoveredCell);
        if (!valid) {
          ctx.fillStyle = 'rgba(255,0,0,0.35)';
          ctx.fillRect(drawX, drawY, sw, sh);
          if (messageText) messageText.text = cannotUseText;
        } else if (hoveredCell && messageText && messageText.text === cannotUseText) {
          messageText.text = '';
        }
      }
    }

    const hw = cellSize / 2;
    for (const cell of weedingCells) {
      const px = cell.x - ox;
      const py = cell.y - oy;

      if (cell.isBlocked) {
        drawRockCell(ctx, px, py);
        continue;
      }

      if (equippedToolId && cell.isHovered && cell.isAccessible && !cell.plantType && !cell.isSmotherCrop) {
        const tool = findTool(equippedToolId);
        if (tool && tool.can_plant) {
          ctx.fillStyle = 'rgba(200,230,150,0.35)';
          ctx.fillRect(px - hw, py - hw, cellSize, cellSize);
        }
      }

      if (cell.plantType && !cell.isSmotherCrop && cell.actionsNeeded > 1 && cell.progress > 0) {
        const pct = Math.min(cell.progress / cell.actionsNeeded, 1);
        const barW = cellSize - 8;
        const barY = hw - 6;
        ctx.fillStyle = 'rgba(255,255,255,0.25)';
        ctx.fillRect(px - barW / 2, py + barY - 4, barW, 4);
        ctx.fillStyle = 'rgba(255,255,255,0.7)';
        ctx.fillRect(px - barW / 2, py + barY - 4, barW * pct, 4);
      }
    }

    // Fade-out handler: animate opacity then destroy
    for (let i = fadingCells.length - 1; i >= 0; i--) {
      const c = fadingCells[i];
      if (!c.plantObj) { fadingCells.splice(i, 1); continue; }
      const start = (c.plantObj as any).fadeOutStart;
      const dur = (c.plantObj as any).fadeOutDuration;
      if (start === undefined) { fadingCells.splice(i, 1); continue; }
      const elapsed = performance.now() - start;
      if (elapsed >= dur) {
        c.plantObj.destroy();
        c.plantObj = null;
        fadingCells.splice(i, 1);
      } else {
        c.plantObj.opacity = 1 - (elapsed / dur);
      }
    }
  }

  function updateButtonHighlights(): void {
    for (const btn of toolButtons) {
      const bv = btn.var as { toolId: string; buttonType: string; cropId?: string } | undefined;
      if (!bv) continue;
      if (bv.buttonType === 'tool') {
        btn.color = bv.toolId === equippedToolId ? '#8a7a5a' : '#5a4a3a';
      } else if (bv.buttonType === 'crop') {
        btn.color = (equippedToolId === 'seed_bag' && bv.cropId === selectedCrop) ? '#6a8a5a' : '#3a5a3a';
      }
    }
  }

  /**
   * Builds the live board rectangle for the generated grid.
   *
   * @returns Board-space rectangle covering every cell
   */
  function build_grid_rect(): TourRect {
    const gb = mapMeta ? mapMeta.grid_bounds : { x: 0.18, y: 0.18, width: 0.59, height: 0.73 };
    const bx = gb.x * BW;
    const by = gb.y * BH;
    const bw = gb.width * BW;
    const bh = gb.height * BH;
    const totalW = cellSize * gridCols;
    const totalH = cellSize * gridRows;
    return {
      x: bx + (bw - totalW) / 2,
      y: by + (bh - totalH) / 2,
      width: totalW,
      height: totalH
    };
  }

  /**
   * Builds the bottom-entry edge rectangle for the generated grid.
   *
   * @returns Board-space rectangle covering the bottom row
   */
  function build_entry_rect(): TourRect {
    const grid = build_grid_rect();
    return {
      x: grid.x,
      y: grid.y + Math.max(0, gridRows - 1) * cellSize,
      width: grid.width,
      height: cellSize
    };
  }

  /**
   * Registers live Weeding targets for the current level.
   */
  function register_tour_targets(): void {
    register_wd_tour_targets(tour_registry, {
      board_width: BW,
      board_height: BH,
      grid_rect: build_grid_rect(),
      entry_rect: build_entry_rect(),
      round_text: roundText,
      actions_text: actionsText,
      forfeit_button: forfeitButton,
      tour_button: tourButton,
      tool_buttons: toolButtonMap,
      crop_buttons: cropButtonMap,
      cells: weedingCells
    });
    tour_ready = true;
  }

  /**
   * Shows or hides the Tour button based on the current level's catalog.
   */
  async function update_tour_button_visibility(): Promise<void> {
    if (!guided_tour_host) return;
    const available = await guided_tour_host.has_tour_for_level();
    if (tourButton) tourButton.visible = available;
  }

  function setupWeedingGame(): void {
    // Weeding renders to a fixed virtual canvas that is scaled with CSS.
    // Keep the engine from replacing its backing size with the CSS size.
    setViewportAutoResize(false);
    setBoardSize(BW, BH);
    setCameraFollowsPlayer(false);

    if (mapMeta && mapMeta.image_file) {
      setBackground([asset_url(`/images/weeding/maps/${mapMeta.image_file}`)]);
      setBackgroundMode('stretch');
    }

    plantClasses.clear();
    for (const plant of plants) {
      const url = asset_url(`/images/weeding/plants/${plant.sprite.image_file}`);
      const plantHp = plant.hp || 100;
      const gc = new GameObjectClass(plant.id, url, null, plantHp);
      if (plant.damage_sprites) {
        const dotIdx = plant.sprite.image_file.lastIndexOf('.');
        const base = dotIdx >= 0 ? plant.sprite.image_file.slice(0, dotIdx) : plant.sprite.image_file;
        const ext = dotIdx >= 0 ? plant.sprite.image_file.slice(dotIdx) : '';
        for (const threshold of plant.damage_sprites) {
          gc.addDamageSprite(threshold, asset_url(`/images/weeding/plants/${base}-${threshold}${ext}`));
        }
      }
      plantClasses.set(plant.id, gc);
    }
    if (!plantClasses.has('rye')) {
      const gc = new GameObjectClass('rye', asset_url('/images/weeding/plants/rye.png'), null, 1);
      plantClasses.set('rye', gc);
    }
    emptyCellClass = new GameObjectClass('weed_empty', null, null, 1);

    createGrid();
    createToolBar();
    createHUD();
    updateHUD();
    updateButtonHighlights();
    register_tour_targets();

    afterDraw(drawWeedingOverlay);
  }

  function createGrid(): void {
    if (!mapMeta || !boardData) return;
    gridCols = boardData[0].length;
    gridRows = boardData.length;
    const gb = mapMeta.grid_bounds;
    const bx = gb.x * BW;
    const by = gb.y * BH;
    const bw = gb.width * BW;
    const bh = gb.height * BH;
    cellSize = Math.min(bw / gridCols, bh / gridRows);
    const totalW = cellSize * gridCols;
    const totalH = cellSize * gridRows;
    const offsetX = (bw - totalW) / 2;
    const offsetY = (bh - totalH) / 2;

    const cellClass = new GameObjectClass('weed_cell', null, null);
    weedingCells.length = 0;

    for (let y = 0; y < gridRows; y++) {
      for (let x = 0; x < gridCols; x++) {
        const cx = bx + offsetX + x * cellSize + cellSize / 2;
        const cy = by + offsetY + y * cellSize + cellSize / 2;
        const cell = new WeedingCellObj(cellClass, cx, cy, x, y, boardData[y][x]);
        cell.onClick(0, () => {
          console.log(`[Weeding] cell.onClick fired`, { gx: cell.gridX, gy: cell.gridY, turnPending, won, accessible: cell.isAccessible, plantType: cell.plantType, isSmother: cell.isSmotherCrop, tool: equippedToolId, actionsRemaining });
          if (is_input_locked()) return;
          handleCellClick(cell);
        });
        gameObjects.add(cell);
        weedingCells.push(cell);

        const plantType = boardData[y][x].plant_type;
        if (plantType) {
          const cls = plantClasses.get(plantType) || emptyCellClass;
          const psize = computePlantSize(plantType);
          const plantObj = new GameObject(cls, cx, cy);
          plantObj.width = psize.w;
          plantObj.height = psize.h;
          plantObj.hitboxWidth = cellSize;
          plantObj.hitboxHeight = cellSize;
          plantObj.zIndex = 20 + y;
          plantObj.direction_x = 0;
          plantObj.direction_y = -1;
          plantObj.velocity = 0;
          plantObj.standardMovement = false;
          plantObj.onClick(0, () => {
            if (is_input_locked()) return;
            handleCellClick(cell);
          });
          gameObjects.add(plantObj);
          cell.plantObj = plantObj;
        }
      }
    }
  }

  function createToolBar(): void {
    const gb = mapMeta ? mapMeta.grid_bounds : { x: 0.18, y: 0.18, width: 0.59, height: 0.73 };
    const gridRight = (gb.x + gb.width) * BW;
    const sidebarCenter = gridRight + (BW - gridRight) / 2;
    const btnW = 120;
    const btnH = 105;
    const topAnchor = 60;
    const colHeight = BH - 60 - topAnchor;

    const btnClass = new ButtonClass('tool_btn', null);
    toolButtons.length = 0;
    toolButtonMap.clear();
    cropButtonMap.clear();

    function iconSize(imgKey: string): { iw: number, ih: number } {
      const img = spriteCache.get(imgKey);
      if (!img || !img.complete || img.naturalWidth === 0) return { iw: 50, ih: 50 };
      const maxIcon = 75;
      const scale = maxIcon / Math.max(img.naturalWidth, img.naturalHeight);
      return { iw: Math.round(img.naturalWidth * scale), ih: Math.round(img.naturalHeight * scale) };
    }

    const col = new Column(sidebarCenter, topAnchor + colHeight / 2);
    col.setSize(btnW, colHeight);
    col.setPadding(0);
    col.setGutter(10);

    // Tool buttons (exclude seed_bag)
    for (const tool of tools) {
      if (tool.id === 'seed_bag') continue;
      const isz = iconSize(`tool_${tool.id}`);
      const btn = btnClass.spawn(
        0, 0,
        null,
        tool.sprite.image_file ? asset_url(`/images/weeding/tools/${tool.sprite.image_file}`) : null,
        {
          width: btnW,
          height: btnH,
          color: '#5a4a3a',
          iconWidth: isz.iw,
          iconHeight: isz.ih,
          iconPadding: 0,
          iconLayout: 'above',
          backgroundOpacity: 0.85,
        }
      );
      btn.zIndex = 100;
      btn.var = { toolId: tool.id, buttonType: 'tool' };
      btn.setOnClick(() => {
        if (is_input_locked()) return;
        if (tool.id === equippedToolId) return;
        selectedCrop = null;
        pendingActions.push({ action_type: 'switch_tool', tool_id: tool.id });
        equippedToolId = tool.id;
        if (!lastActionWasSwitch) {
          if (actionsRemaining < 1) return;
          actionsRemaining -= 1;
        }
        lastActionWasSwitch = true;
        updateButtonHighlights();
        updateHUD();
        if (actionsRemaining <= 0) submitBatchWithDelay();
      });
      col.addChild(btn);
      toolButtons.push(btn);
      toolButtonMap.set(tool.id, btn);
    }

    // Smother crop buttons (after tools)
    for (const plant of plants) {
      if (!plant.is_smother_crop) continue;
      const isz = iconSize(plant.id);
      const btn = btnClass.spawn(
        0, 0,
        null,
        plant.sprite.image_file ? asset_url(`/images/weeding/plants/${plant.sprite.image_file}`) : null,
        {
          width: btnW,
          height: btnH,
          color: '#3a5a3a',
          iconWidth: isz.iw,
          iconHeight: isz.ih,
          iconPadding: 0,
          iconLayout: 'above',
          backgroundOpacity: 0.85,
        }
      );
      btn.zIndex = 100;
      btn.var = { toolId: 'seed_bag', cropId: plant.id, buttonType: 'crop' };
      btn.setOnClick(() => {
        if (is_input_locked()) return;
        if ('seed_bag' === equippedToolId && selectedCrop === plant.id) return;
        selectedCrop = plant.id;
        pendingActions.push({ action_type: 'switch_tool', tool_id: 'seed_bag' });
        equippedToolId = 'seed_bag';
        if (!lastActionWasSwitch) {
          if (actionsRemaining < 1) return;
          actionsRemaining -= 1;
        }
        lastActionWasSwitch = true;
        updateButtonHighlights();
        updateHUD();
        if (actionsRemaining <= 0) submitBatchWithDelay();
        updateHUD();
      });
      col.addChild(btn);
      toolButtons.push(btn);
      cropButtonMap.set(plant.id, btn);
    }

    col.setJustify(LayoutJustify.START);
    col.layout();
  }

  function createHUD(): void {
    const hudX = 15;

    roundText = createText(format_round_status(), { x: hudX, y: 28 });
    roundText.zIndex = 50;
    roundText.size = 22;
    roundText.textAlign = 'left';
    roundText.foreground = '#ffffff';

    actionsText = createText(format_actions_status(), { x: hudX, y: 54 });
    actionsText.zIndex = 50;
    actionsText.size = 22;
    actionsText.textAlign = 'left';
    actionsText.foreground = '#ffffff';

    messageText = createText('', { x: BW / 2, y: BH - 24 });
    messageText.zIndex = 50;
    messageText.size = 20;
    messageText.foreground = '#add8e6';
    messageText.textAlign = 'center';

    const gb = mapMeta ? mapMeta.grid_bounds : { x: 0.18, y: 0.18, width: 0.59, height: 0.73 };
    const gridRight = (gb.x + gb.width) * BW;
    const sidebarCenter = gridRight + (BW - gridRight) / 2;
    const btnW = 90;

    const fBtnClass = new ButtonClass('forfeit_btn', null);
    forfeitButton = fBtnClass.spawn(sidebarCenter, BH - 40, text('ui_wd_forfeit'), null, {
      width: btnW,
      height: 36,
      color: '#8b3a3a',
      backgroundOpacity: 0.85,
    });
    forfeitButton.zIndex = 100;
    forfeitButton.setOnClick(() => {
      if (is_input_locked()) return;
      handleForfeit();
    });

    const tourBtnClass = new ButtonClass('tour_btn', null);
    tourButton = tourBtnClass.spawn(hudX + 55, 92, text('ui_wd_tour'), null, {
      width: 110,
      height: 32,
      color: '#4a5a3a',
      backgroundOpacity: 0.85,
      cornerRadius: 6
    });
    tourButton.zIndex = 100;
    tourButton.visible = false;
    tourButton.setOnClick(() => {
      if (is_input_locked()) return;
      void guided_tour_host?.start_tour();
    });
  }

  function updateHUD(): void {
    if (roundText) roundText.text = format_round_status();
    if (actionsText) actionsText.text = format_actions_status();
    if (messageText) messageText.text = message || '';
  }

  function findTool(toolId: string | null): RawToolConfig | undefined {
    if (!toolId) return undefined;
    return tools.find((t) => t.id === toolId);
  }

  function doArcSwing(obj: GameObject, cell: { x: number; y: number }, cfg: { distance: number; arc_angle: number; duration_ms: number; repetitions: number }, remainingReps: number, onComplete?: () => void): void {
    if (remainingReps <= 0) { obj.destroy(); console.log('[Weeding] doArcSwing complete'); onComplete?.(); return; }
    const timePerRep = cfg.duration_ms / cfg.repetitions / 1000;
    const arcLen = cfg.distance * (cfg.arc_angle * Math.PI / 180);
    const isLast = remainingReps === 1;
    console.log('[Weeding] doArcSwing', { remainingReps, velocity: arcLen / timePerRep, timePerRep, isLast });

    obj.circleAround({
      center: { x: cell.x + cellSize / 2, y: cell.y + cellSize / 2 },
      radius: cfg.distance,
      velocity: arcLen / timePerRep,
      startAngleDeg: -cfg.arc_angle / 2,
      arcDeg: cfg.arc_angle,
      direction: -1,
      facing: { x: -1, y: 0 },
      fadeInTime: 0,
      fadeOutTime: isLast ? 0.1 : 0,
      onComplete: () => doArcSwing(obj, cell, cfg, remainingReps - 1, onComplete),
    });
  }

  function doStraightThrust(obj: GameObject, cell: { x: number; y: number }, cfg: { distance: number; duration_ms: number; repetitions: number }, remainingReps: number, onComplete?: () => void): void {
    if (remainingReps <= 0) { obj.destroy(); console.log('[Weeding] doStraightThrust complete'); onComplete?.(); return; }
    const halfTime = cfg.duration_ms / cfg.repetitions / 2000;
    const isLast = remainingReps === 1;
    console.log('[Weeding] doStraightThrust', { remainingReps, halfTime, isLast });

    obj.x = cell.x;
    obj.y = cell.y - cfg.distance;

    obj.moveTo({ x: cell.x, y: cell.y }, halfTime);
    obj.onArrival(() => {
      if (isLast) {
        obj.fadeOutMillis = 60;
        obj.maxDurationMillis = obj.timeExistedMillis + 60;
        console.log('[Weeding] doStraightThrust final arrival');
        onComplete?.();
        return;
      }
      obj.moveTo({ x: cell.x, y: cell.y - cfg.distance }, halfTime);
      obj.onArrival(() => doStraightThrust(obj, cell, cfg, remainingReps - 1, onComplete));
    });
  }

  /**
   * Applies the authored sprite frame and alignment mode to a tool animation object.
   *
   * The tool frame is authored in image space: `forward_vector` is the direction
   * the raw art faces and `sprite_up_vector` is the raw art's up direction.
   * Tools are rigid bodies, so alignment is pure rotation — the engine's
   * reflective `head-up` mode mirrors a swung tool mid-arc and sends the blade
   * backwards along its swing.
   *
   * @param obj - Tool animation game object
   * @param tool_cfg - Raw tool config carrying the `sprite` block
   */
  function apply_tool_sprite_frame(obj: GameObject, tool_cfg: RawToolConfig): void {
    obj.spriteForwardVector = tool_cfg.sprite.forward_vector ?? [0, -1];
    obj.spriteUpVector = tool_cfg.sprite.sprite_up_vector ?? [-1, 0];
    obj.spriteAlignmentMode = 'rotate';
  }

  function spawnToolAnim(cell: { x: number; y: number }, onComplete?: () => void): void {
    isToolAnimating = true;
    const toolCfg = findTool(equippedToolId);
    const img = spriteCache.get(`tool_${equippedToolId}`);
    console.log('[Weeding] spawnToolAnim', { toolId: equippedToolId, hasAnim: !!toolCfg?.animation, hasImg: !!img, cellX: cell.x, cellY: cell.y });
    if (!toolCfg?.animation) { isToolAnimating = false; onComplete?.(); return; }

    const wrappedComplete = () => { isToolAnimating = false; onComplete?.(); };

    const cls = new GameObjectClass(`tool_anim`, null, null, 1);
    if (img) {
      cls.image = img;
      cls.defaultWidth = img.width;
      cls.defaultHeight = img.height;
      cls.loaded = true;
    }
    const obj = new GameObject(cls, cell.x, cell.y);
    apply_tool_sprite_frame(obj, toolCfg);
    if (img) {
      const toolSize = cellSize * 0.6;
      const aspect = img.naturalWidth / img.naturalHeight;
      if (aspect > 1) {
        obj.width = toolSize;
        obj.height = toolSize / aspect;
      } else {
        obj.width = toolSize * aspect;
        obj.height = toolSize;
      }
    } else {
      obj.width = cellSize * 0.6;
      obj.height = cellSize * 0.6;
    }
    obj.zIndex = 30;
    obj.fadeInMillis = 60;
    gameObjects.add(obj);

    const cellPos = { x: cell.x, y: cell.y };
    const animCfg = toolCfg.animation as any;
    const animScale = cellSize / TOOL_ANIM_REFERENCE_CELL_SIZE;
    const scaledAnimCfg = { ...animCfg, distance: animCfg.distance * animScale };

    if (animCfg.type === 'arc') {
      console.log('[Weeding] starting arc swing', { reps: animCfg.repetitions, duration: animCfg.duration_ms, arcAngle: animCfg.arc_angle, distance: scaledAnimCfg.distance });
      doArcSwing(obj, cellPos, scaledAnimCfg, animCfg.repetitions, wrappedComplete);
    } else {
      console.log('[Weeding] starting straight thrust', { reps: animCfg.repetitions, duration: animCfg.duration_ms, distance: scaledAnimCfg.distance });
      doStraightThrust(obj, cellPos, scaledAnimCfg, animCfg.repetitions, wrappedComplete);
    }
  }

  function spawnSweepAnim(cells: WeedingCellObj[], clickedX: number, clickedY: number, onComplete?: () => void): void {
    isToolAnimating = true;
    const toolCfg = findTool(equippedToolId);
    const img = spriteCache.get(`tool_${equippedToolId}`);
    if (!toolCfg?.animation || cells.length < 2) {
      isToolAnimating = false;
      onComplete?.();
      return;
    }

    const cls = new GameObjectClass(`tool_anim`, null, null, 1);
    if (img) {
      cls.image = img;
      cls.defaultWidth = img.width;
      cls.defaultHeight = img.height;
      cls.loaded = true;
    }
    const obj = new GameObject(cls, clickedX, clickedY);
    apply_tool_sprite_frame(obj, toolCfg);
    if (img) {
      const toolSize = cellSize * 0.6;
      const aspect = img.naturalWidth / img.naturalHeight;
      if (aspect > 1) {
        obj.width = toolSize;
        obj.height = toolSize / aspect;
      } else {
        obj.width = toolSize * aspect;
        obj.height = toolSize;
      }
    } else {
      obj.width = cellSize * 0.6;
      obj.height = cellSize * 0.6;
    }
    obj.zIndex = 30;
    obj.fadeInMillis = 60;
    gameObjects.add(obj);

    const baseDur = toolCfg.animation.duration_ms || 600;
    const totalDur = baseDur * (1 + 0.9 * (cells.length - 1));
    const segTime = totalDur / 4 / 1000;
    const start = cells[0];
    const end = cells[cells.length - 1];

    function sweepSegment(from: { x: number; y: number }, to: { x: number; y: number }, remainingCycles: number): void {
      if (remainingCycles <= 0) {
        obj.destroy();
        isToolAnimating = false;
        onComplete?.();
        return;
      }
      obj.moveTo({ x: to.x, y: to.y }, segTime);
      obj.onArrival(() => {
        sweepSegment(to, from, remainingCycles - 1);
      });
    }

    sweepSegment(start, end, 4);
  }

  function computeClearedLine(cell: WeedingCellObj, plantType: string): WeedingCellObj[] {
    let rowLen = 1, rowStart = cell.gridX, rowEnd = cell.gridX;
    for (let cx = cell.gridX - 1; cx >= 0; --cx) {
      const c = weedingCells.find((wc) => wc.gridX === cx && wc.gridY === cell.gridY);
      if (!c || c.isBlocked || c.isSmotherCrop || c.plantType !== plantType) break;
      rowLen++; rowStart = cx;
    }
    for (let cx = cell.gridX + 1; cx < gridCols; ++cx) {
      const c = weedingCells.find((wc) => wc.gridX === cx && wc.gridY === cell.gridY);
      if (!c || c.isBlocked || c.isSmotherCrop || c.plantType !== plantType) break;
      rowLen++; rowEnd = cx;
    }
    let colLen = 1, colStart = cell.gridY, colEnd = cell.gridY;
    for (let cy = cell.gridY - 1; cy >= 0; --cy) {
      const c = weedingCells.find((wc) => wc.gridX === cell.gridX && wc.gridY === cy);
      if (!c || c.isBlocked || c.isSmotherCrop || c.plantType !== plantType) break;
      colLen++; colStart = cy;
    }
    for (let cy = cell.gridY + 1; cy < gridRows; ++cy) {
      const c = weedingCells.find((wc) => wc.gridX === cell.gridX && wc.gridY === cy);
      if (!c || c.isBlocked || c.isSmotherCrop || c.plantType !== plantType) break;
      colLen++; colEnd = cy;
    }
    const cells: WeedingCellObj[] = [];
    if (rowLen >= colLen) {
      for (let cx = rowStart; cx <= rowEnd; ++cx) {
        const c = weedingCells.find((wc) => wc.gridX === cx && wc.gridY === cell.gridY);
        if (c) cells.push(c);
      }
    } else {
      for (let cy = colStart; cy <= colEnd; ++cy) {
        const c = weedingCells.find((wc) => wc.gridX === cell.gridX && wc.gridY === cy);
        if (c) cells.push(c);
      }
    }
    return cells;
  }

  function clearCell(c: WeedingCellObj): void {
    c.plantType = null;
    c.isSmotherCrop = false;
    c.progress = 0;
    c.actionsNeeded = 0;
    if (c.plantObj) { c.plantObj.destroy(); c.plantObj = null; }
  }

  async function handleCellClick(cell: WeedingCellObj): Promise<void> {
    console.log(`[Weeding] handleCellClick`, { gx: cell.gridX, gy: cell.gridY, turnPending, won, accessible: cell.isAccessible, blocked: cell.isBlocked, plantType: cell.plantType, isSmother: cell.isSmotherCrop, tool: equippedToolId, actionsRemaining });
    if (is_input_locked()) return;
    if (!cell.isAccessible) return;
    if (cell.isBlocked) return;
    const cost = 1;
    if (cost > actionsRemaining) return;

    if (cell.plantType === null && !cell.isSmotherCrop) {
      if (!equippedToolId) return;
      const toolObj = findTool(equippedToolId);
      console.log('[Weeding] plant attempt', { equippedToolId, canPlant: toolObj?.can_plant, plantCropId: toolObj?.plant_crop_id, selectedCrop, cellGX: cell.gridX, cellGY: cell.gridY, accessible: cell.isAccessible, blocked: cell.isBlocked, actionsRemaining, cost });
      if (toolObj && toolObj.can_plant) {
        actionsRemaining -= cost;
        lastActionWasSwitch = false;
        updateButtonHighlights();
        updateHUD();
        notify_tour_action_start(TOOL_ACTION_COMPLETE);
        spawnToolAnim({ x: cell.x, y: cell.y }, () => {
          console.log('[Weeding] plant onComplete', { cellGX: cell.gridX, cellGY: cell.gridY, selectedCrop, plantCropId: toolObj.plant_crop_id });
          const cropType = selectedCrop || toolObj.plant_crop_id || 'rye';
          cell.plantType = cropType;
          cell.isSmotherCrop = true;
          cell.progress = 0;
          cell.actionsNeeded = 0;
          applyPlantVisual(cell, cropType);
          pendingActions.push({ action_type: 'plant', tool_id: equippedToolId!, target_x: cell.gridX, target_y: cell.gridY, crop_id: cropType });
          recomputeAccessibility();
          updateHUD();
          checkLocalWin();
          if (actionsRemaining <= 0) submitBatchWithDelay();
          notify_tour_action_complete(TOOL_ACTION_COMPLETE);
        });
      }
      return;
    }
    if (cell.isSmotherCrop) return;
    if (!equippedToolId) return;
    const plantCfg = plants.find((p) => p.id === cell.plantType);
    const toolEff = plantCfg?.tools[equippedToolId];
    if (!toolEff) return;

    actionsRemaining -= cost;
    lastActionWasSwitch = false;
    updateButtonHighlights();
    updateHUD();
    notify_tour_action_start(TOOL_ACTION_COMPLETE);

    const newProgress = cell.progress + toolEff.damage;
    const isDead = newProgress >= (plantCfg?.hp ?? 100);
    let clearedCells: WeedingCellObj[] = [];

    if (isDead && toolEff.affects_adjacent && toolEff.adjacent_mode === 'row_or_column') {
      clearedCells = computeClearedLine(cell, cell.plantType!);
    }

    const finishAction = () => {
      pendingActions.push({ action_type: 'use_tool', tool_id: equippedToolId!, target_x: cell.gridX, target_y: cell.gridY });
      recomputeAccessibility();
      updateHUD();
      checkLocalWin();
      if (actionsRemaining <= 0) submitBatchWithDelay();
    };

    if (clearedCells.length > 1) {
      spawnSweepAnim(clearedCells, cell.x, cell.y, () => {
        cell.progress = newProgress;
        if (cell.plantObj) {
          cell.plantObj.hitpoints = Math.max(0, (plantCfg?.hp ?? 100) - newProgress);
        }
        for (const c of clearedCells) clearCell(c);
        finishAction();
        notify_tour_action_complete(TOOL_ACTION_COMPLETE);
      });
    } else {
      spawnToolAnim({ x: cell.x, y: cell.y }, () => {
        cell.progress = newProgress;
        if (cell.plantObj) {
          cell.plantObj.hitpoints = Math.max(0, (plantCfg?.hp ?? 100) - newProgress);
        }
        if (isDead) clearCell(cell);
        finishAction();
        notify_tour_action_complete(TOOL_ACTION_COMPLETE);
      });
    }
  }

  function recomputeAccessibility(): void {
    const visited = new Set<string>();
    const q: { x: number; y: number }[] = [];

    for (let x = 0; x < gridCols; ++x) {
      const y = gridRows - 1;
      const cell = weedingCells.find((c) => c.gridX === x && c.gridY === y);
      if (!cell || cell.isBlocked) continue;
      const key = `${x},${y}`;
      q.push({ x, y });
      visited.add(key);
    }

    const dirs = [[0, -1], [0, 1], [-1, 0], [1, 0]];
    while (q.length > 0) {
      const { x: cx, y: cy } = q.shift()!;
      for (const [dx, dy] of dirs) {
        const nx = cx + dx;
        const ny = cy + dy;
        if (nx < 0 || nx >= gridCols || ny < 0 || ny >= gridRows) continue;
        const key = `${nx},${ny}`;
        if (visited.has(key)) continue;
        const cell = weedingCells.find((c) => c.gridX === nx && c.gridY === ny);
        if (!cell || cell.isBlocked) continue;
        if (cell.plantType === null || cell.isSmotherCrop) {
          visited.add(key);
          q.push({ x: nx, y: ny });
        }
      }
    }

    for (const cell of weedingCells) {
      cell.isAccessible = false;
      if (cell.isBlocked) continue;
      if (cell.isSmotherCrop) { cell.isAccessible = true; continue; }
      const ck = `${cell.gridX},${cell.gridY}`;
      if (visited.has(ck)) { cell.isAccessible = true; continue; }
      if (cell.plantType !== null) {
        for (const [dx, dy] of dirs) {
          const nk = `${cell.gridX + dx},${cell.gridY + dy}`;
          if (visited.has(nk)) { cell.isAccessible = true; break; }
        }
      }
    }
  }

  function applyPlantVisual(cell: WeedingCellObj, plantType: string): void {
    const cls = plantClasses.get(plantType) || emptyCellClass;
    const psize = computePlantSize(plantType);
    const plantCfg = plants.find((p) => p.id === plantType);
    const maxHp = plantCfg?.hp || 100;
    if (cell.plantObj) {
      cell.plantObj.gameclass = cls;
      cell.plantObj.width = psize.w;
      cell.plantObj.height = psize.h;
      cell.plantObj.hitpoints = Math.max(0, maxHp - cell.progress);
    } else {
      const p = new GameObject(cls, cell.x, cell.y);
      p.width = psize.w;
      p.height = psize.h;
      p.hitboxWidth = cellSize;
      p.hitboxHeight = cellSize;
      p.zIndex = 20 + cell.gridY;
      p.direction_x = 0;
      p.direction_y = -1;
      p.velocity = 0;
      p.standardMovement = false;
      p.fadeInMillis = 400;
      p.onClick(0, () => { if (is_input_locked()) return; handleCellClick(cell); });
      p.hitpoints = Math.max(0, maxHp - cell.progress);
      gameObjects.add(p);
      cell.plantObj = p;
    }
  }

  function startFadeOut(cell: WeedingCellObj, duration = 200): void {
    if (!cell.plantObj) return;
    (cell.plantObj as any).fadeOutStart = performance.now();
    (cell.plantObj as any).fadeOutDuration = duration;
    fadingCells.push(cell);
  }

  function reconcileBoard(serverBoard: GridSquare[][]): void {
    if (serverBoard.length !== gridRows ||
        serverBoard.some((row) => row.length !== gridCols)) {
      const shape_error = text('ui_wd_error_generic');
      error = shape_error;
      onError(shape_error);
      turnPending = false;
      return;
    }
    for (let y = 0; y < gridRows; ++y) {
      for (let x = 0; x < gridCols; ++x) {
        const cell = weedingCells.find((c) => c.gridX === x && c.gridY === y);
        if (!cell) continue;
        const sb = serverBoard[y][x];
        const oldPlantType = cell.plantType;

        // Plant removed — fade out visual
        if (sb.plant_type === null && cell.plantObj !== null) {
          startFadeOut(cell);
        }
        // New plant appeared — fade in visual
        if (sb.plant_type !== null && cell.plantObj === null) {
          applyPlantVisual(cell, sb.plant_type);
        }
        // Plant type changed — swap
        if (sb.plant_type !== null && cell.plantObj !== null && sb.plant_type !== oldPlantType) {
          cell.plantObj.destroy();
          cell.plantObj = null;
          applyPlantVisual(cell, sb.plant_type);
        }

        // Always overwrite cell data from server
        cell.plantType = sb.plant_type;
        cell.progress = sb.progress;
        cell.actionsNeeded = sb.actions_needed;
        cell.isSmotherCrop = sb.is_smother_crop;
        cell.isAccessible = sb.is_accessible;
        if (sb.is_blocked !== undefined) cell.isBlocked = sb.is_blocked;
        // Sync SimpleGame hitpoints with server progress
        if (cell.plantObj) {
          const plantCfg = plants.find((p) => p.id === cell.plantType);
          const maxHp = plantCfg?.hp || 100;
          cell.plantObj.hitpoints = Math.max(0, maxHp - cell.progress);
        }
      }
    }
  }

  function autoFillSmotherCrops(): void {
    const cropId = selectedCrop || findTool('seed_bag')?.plant_crop_id || 'rye';
    for (const cell of weedingCells) {
      if (cell.isBlocked) continue;
      if (cell.plantType === null && !cell.plantObj) {
        applyPlantVisual(cell, cropId);
      }
    }
    recomputeAccessibility();
  }

  function transformFinishedButton(): void {
    if (!forfeitButton) return;
    forfeitButton.text = text('ui_wd_finished');
    forfeitButton.color = '#5a8a3a';
    forfeitButton.setOnClick(() => {
      if (turnPending || isToolAnimating) return;
      handleGameWon();
    });
  }

  function checkLocalWin(): void {
    if (won) return;
    for (const cell of weedingCells) {
      if (cell.isBlocked) continue;
      if (cell.plantType !== null && !cell.isSmotherCrop) return;
    }
    submitBatch();
  }

  function submitBatchWithDelay(): void {
    if (turnPending || pendingActions.length === 0) return;
    turnPending = true;
    awaitingRound = true;
    if (forfeitButton) forfeitButton.setDisabled(true);
    for (const btn of toolButtons) btn.setDisabled(true);
    setTimeout(() => {
      awaitingRound = false;
      turnPending = false;
      submitBatch();
    }, 500);
  }

  async function submitBatch(): Promise<void> {
    if (turnPending || pendingActions.length === 0) return;
    console.log('[Weeding] submitBatch', { pendingActions: JSON.parse(JSON.stringify(pendingActions)), actionsRemaining, round });
    turnPending = true;
    if (forfeitButton) forfeitButton.setDisabled(true);
    for (const btn of toolButtons) btn.setDisabled(true);
    try {
      const resp = await submitWeedingTurn({ actions: pendingActions, character_id: characterId, session_id: sessionId } as WeedingTurnRequest);
      console.log('[Weeding] submitBatch response', { round: resp.round, actionsRemaining: resp.actions_remaining, won: resp.won, hasBoard: !!resp.board, message: resp.message });
      await handleBatchResponse(resp);
    } catch (e) {
      const msg = await localized_error('ui_wd_error_turn');
      onError(msg);
      console.error('[Weeding] turn failed:', e);
      try {
        const state = await startWeedingSession(characterId, levelId);
        round = state.round; actionsRemaining = state.actions_remaining;
        equippedToolId = state.equipped_tool; won = state.won; score = state.score;
        if (state.board) reconcileBoard(state.board);
        updateHUD(); updateButtonHighlights();
      } catch { /* refresh failed — user can forfeit */ }
    } finally {
      pendingActions = []; lastActionWasSwitch = false; turnPending = false;
      if (forfeitButton) forfeitButton.setDisabled(false);
      for (const btn of toolButtons) btn.setDisabled(false);
    }
  }

  async function handleForfeit(): Promise<void> {
    if (is_input_locked()) return;
    turnPending = true;
    if (forfeitButton) forfeitButton.setDisabled(true);
    for (const btn of toolButtons) btn.setDisabled(true);
    try {
      const resp = await submitWeedingTurn({ action_type: 'forfeit', character_id: characterId, session_id: sessionId });
      pendingActions = []; lastActionWasSwitch = false;
      round = resp.round; actionsRemaining = resp.actions_remaining; equippedToolId = resp.equipped_tool;
      await set_message_id(resp.message_id);
      updateHUD(); updateButtonHighlights();
      onComplete({ completed: false, score: resp.score ?? 0, new_best_score: resp.new_best_score ?? 0, times_played: resp.times_played ?? 0, all_levels_done: false, base_unlocked: false, rewards: {}, game_phase: resp.game_phase ?? 'initial_mission', next_level_id: null });
    } catch (e) {
      const msg = await localized_error('ui_wd_error_forfeit');
      onError(msg);
      console.error('[Weeding] forfeit failed:', e);
    } finally {
      turnPending = false;
      if (forfeitButton) forfeitButton.setDisabled(false);
      for (const btn of toolButtons) btn.setDisabled(false);
    }
  }

  async function handleBatchResponse(resp: WeedingTurnResponse): Promise<void> {
    console.log('[Weeding] handleBatchResponse', { round: resp.round, actionsRemaining: resp.actions_remaining, equippedTool: resp.equipped_tool, won: resp.won, score: resp.score, message: resp.message, boardSize: resp.board?.length, boardChanges: resp.board_changes?.length });
    lastTurnResponse = resp;
    round = resp.round; actionsRemaining = resp.actions_remaining; equippedToolId = resp.equipped_tool;
    if (resp.equipped_tool !== 'seed_bag') selectedCrop = null;
    if (resp.board) reconcileBoard(resp.board);
    if (resp.won) {
      won = true;
      score = resp.score;
      autoFillSmotherCrops();
      transformFinishedButton();
      fetchOutroText();
      if (getActiveTourController()) finishTour();
      void guided_tour_host?.start_tour_once('wd_first_harvest');
    }
    await set_message_id(resp.message_id);
    updateHUD(); updateButtonHighlights();
  }

  function handleGameWon(): void {
    if (!lastTurnResponse) return;
    // Record the win-screen tour before navigation unmounts the game.
    if (getActiveTourController()) finishTour();
    const resp = lastTurnResponse;
    const results: EndMiniGameResponse = {
      completed: resp.completed ?? true,
      score: resp.score ?? score,
      new_best_score: resp.new_best_score ?? score,
      times_played: resp.times_played ?? 1,
      all_levels_done: resp.all_levels_done ?? false,
      base_unlocked: false,
      rewards: resp.rewards ?? {},
      game_phase: resp.game_phase ?? 'sandbox',
      next_level_id: resp.next_level_id ?? null,
    };
    if (resp.completion_bonus) {
      results.completion_bonus = resp.completion_bonus;
    }
    if (resp.land_patent_earned) {
      results.land_patent_earned = true;
    }
    if (resp.baron_right_earned) {
      results.baron_right_earned = true;
    }
    if (resp.silver_formatted) {
      results.silver_formatted = resp.silver_formatted;
    }
    onComplete(results);
  }

  async function fetchOutroText(): Promise<void> {
    if (!outroTextId || outroText) return;
    try {
      const texts = await loadTexts([outroTextId]);
      outroText = texts[outroTextId] || null;
    } catch {
      // ignore fetch errors
    }
  }

  async function startSession(): Promise<void> {
    loading = true;
    error = null;
    try {
      // Ongoing-mode settings (if any) are stored by WeedingOngoing; consume
      // them so the session starts with the player's chosen difficulty/grid.
      const pending = await getConfig<{
        difficulty?: number;
        grid_cols?: number;
        grid_rows?: number;
      }>('pending_weeding_game');
      if (pending) {
        await deleteConfig('pending_weeding_game');
      }
      const state = await startWeedingSession(characterId, levelId, pending ?? undefined);

      // Phase transition redirect: all levels already done, phase was stuck
      if ((state as any).land_patent_earned) {
        onComplete({
          completed: true,
          all_levels_done: true,
          land_patent_earned: true,
          game_phase: (state as any).game_phase || 'land_patent',
          score: 0,
          new_best_score: 0,
          times_played: 0
        } as EndMiniGameResponse);
        return;
      }

      sessionId = state.session_id;
      boardData = state.board;
      gridCols = state.grid_cols;
      gridRows = state.grid_rows;
      rockImageFile = state.rock_image_file ?? null;
      rockSprite = state.rock_sprite ?? { ...DEFAULT_SPRITE_BOX };
      maxActions = (state as any).actions_max ?? 2;
      round = state.round;
      actionsRemaining = state.actions_remaining;
      equippedToolId = state.equipped_tool;
      par = state.par;
      console.log('[Weeding] startSession response:', { par: state.par, score: state.score, round: state.round, boardCols: gridCols, boardRows: gridRows });
      updateHUD();
      score = state.score;
      won = state.won;
      await set_message_id(state.message_id);

      if (state.available_tools) {
        tools = Array.isArray(state.available_tools)
          ? state.available_tools
          : Object.values(state.available_tools);
      }
      if (state.available_plants) {
        plants = Array.isArray(state.available_plants)
          ? state.available_plants
          : Object.values(state.available_plants);
      }
      if (state.map_metadata) {
        mapMeta = state.map_metadata;
      }

      outroTextId = state.text_outro_id || null;
    } catch (e) {
      const msg = await localized_error('ui_wd_error_start');
      error = msg;
      onError(msg);
      console.error('[Weeding] Failed to start session:', e);
      loading = false;
      return;
    }
    selectedCrop = null;

    updateButtonHighlights();
    loading = false;
  }

  $effect(() => {
    if (!shell_element || !canvas) return;
    void rotated_view;
    fit_canvas_to_viewport();
    return observe_viewport_changes(shell_element, fit_canvas_to_viewport);
  });

  $effect(() => {
    if (!shell_element || !rotated_view || !canvas) return;
    return install_rotated_input_transform(canvas, shell_element);
  });

  $effect(() => {
    canvas_ready = canvas !== null;
  });

  $effect(() => {
    if (!tour_ready || !guided_tour_host) return;
    void update_tour_button_visibility();
  });

  onMount(() => {
    const doInit = async () => {
      await load_wd_texts();
      await startSession();
      await tick();
      if (error || !canvas) return;

      canvas.width = BW;
      canvas.height = BH;
      fit_canvas_to_viewport();

      await preloadImages();

      const debugDiv = document.createElement('div');
      initEngine(canvas, debugDiv, false, setupWeedingGame);
      engineInited = true;
    };
    doInit();
  });

  onDestroy(() => {
    tour_registry.clear();
    tour_ready = false;
    if (engineInited) {
      try {
        destroyEngine();
      } catch {
        // ignore cleanup errors
      }
      engineInited = false;
    }
  });
</script>

<div class="d-flex flex-column" style="height: 100%; min-height: 0;">
  {#if loading}
    <div class="d-flex justify-content-center align-items-center flex-grow-1">
      <div class="text-center">
        <div class="spinner-border mb-3" role="status">
          <span class="visually-hidden">{text('ui_loading')}</span>
        </div>
        <p class="text-muted">{text('ui_wd_loading')}</p>
      </div>
    </div>
  {:else if error}
    <div class="d-flex justify-content-center align-items-center flex-grow-1">
      <div class="alert alert-danger">{error}</div>
    </div>
  {:else}
    <div class="flex-grow-1 position-relative d-flex justify-content-center align-items-center" style="min-height: 0; overflow: hidden; background: #000;">
      <div style="position: relative; display: inline-block; line-height: 0;">
        <canvas
          bind:this={canvas}
          style="display: block; cursor: pointer; touch-action: none;"
          aria-label={text('ui_wd_board_aria_label')}
        ></canvas>
        {#if canvas_ready}
          <GuidedTourHost
            bind:this={guided_tour_host}
            canvas={canvas ?? undefined}
            character_id={characterId}
            game="weeding"
            target_registry={tour_registry}
            level_id={levelId}
            ready={tour_ready}
          />
        {/if}
      </div>
      {#if won && outroText}
        <div class="position-absolute start-50 translate-middle-x bg-dark bg-opacity-90 border border-secondary rounded p-2" style="z-index: 999; top: 8px; max-width: 500px;">
          <p class="text-light mb-0 text-center intro-text" style="font-size: 0.9rem;">{@html rewrite_asset_urls(marked.parse(outroText ?? '') as string)}</p>
        </div>
      {/if}
    </div>
  {/if}
</div>

