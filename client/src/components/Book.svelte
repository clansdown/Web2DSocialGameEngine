<script lang="ts">
  /**
   * Book component that displays a clickable book icon which opens a dialog
   * showing an opened book. Viewports at least the configured minimum width use
   * a two-page spread; only narrower displays use a single, cropped page.
   *
   * Geometry (opened image, page rectangles, single-page crop, trigger image)
   * is loaded from the public `getUITextures` endpoint's `book` block. The
   * config is required: there are no runtime geometry defaults, and the
   * trigger stays hidden until valid geometry arrives.
   *
   * Props:
   *   pages - Array of pages with image URL and text system ID
   *   toolText - Tooltip text for the closed book icon
   *   width - Fixed width (px). Omit to fill container with aspect ratio
   *   height - Fixed height (px). Currently unused; retained for compatibility
   */
  import { marked } from 'marked';
  import { onDestroy, onMount, tick } from 'svelte';
  import { loadTexts as fetchTexts } from '../lib/text';
  import { language, currentCharacter } from '../lib/stores';
  import { asset_url, rewrite_asset_urls } from '../lib/public_urls';
  import { getUITexturesRequest } from '../lib/api';
  import type { BookConfig } from '../lib/api';
  import {
    book_mode_for_viewport,
    book_page_index_after_mode_change,
    book_page_step,
    book_spread_start,
    build_book_geometry,
    normalize_book_config,
  } from '../lib/book_layout';
  import type { BookLayoutMode } from '../lib/book_layout';
  import { observe_viewport_changes } from '../lib/canvas_fit';

  interface BookPage {
    image: string;
    textId: string;
  }

  interface Props {
    pages: BookPage[];
    toolText: string;
    width?: number;
    height?: number;
  }

  let { pages, toolText, width, height }: Props = $props();

  type SwipeDirection = 'prev' | 'next' | null;

  interface SwipeResult {
    moved: boolean;
    direction: SwipeDirection;
  }

  const TAP_SLOP_PX = 10;
  const SWIPE_THRESHOLD_PX = 50;

  let isOpen = $state(false);
  let currentPage = $state(0);
  let pageTexts = $state<Record<string, string>>({});
  let textsLoaded = $state(false);
  let activePointerId: number | null = null;
  let pointerStartX = 0;
  let pointerStartY = 0;
  let gestureAbort: AbortController | null = null;
  let suppressOverlayClick = false;
  let contentKey = $state(0);
  let fading = $state(false);
  let openBookAlt = $state('');
  let loadingLabel = $state('');
  let bookConfig = $state<BookConfig | null>(null);
  let layoutMode = $state<BookLayoutMode>('spread');
  let overlayEl: HTMLDivElement | null = $state(null);
  let panelEl: HTMLDivElement | null = $state(null);
  let previousFocus: HTMLElement | null = null;

  $effect(() => {
    $language;
    $currentCharacter;
    let cancelled = false;
    fetchTexts(['ui_book_open', 'ui_loading'])
      .then((texts) => {
        if (cancelled) return;
        openBookAlt = texts['ui_book_open'] ?? '';
        loadingLabel = texts['ui_loading'] ?? '';
      })
      .catch(() => {
        if (cancelled) return;
        openBookAlt = '';
        loadingLabel = '';
      });
    return () => {
      cancelled = true;
    };
  });

  $effect(() => {
    if (!isOpen || !overlayEl || !bookConfig) return;
    updateLayoutMode();
    return observe_viewport_changes(overlayEl, updateLayoutMode);
  });

  $effect(() => {
    if (!isOpen) return;
    const previousOverflow = document.body.style.overflow;
    document.body.style.overflow = 'hidden';
    return () => {
      document.body.style.overflow = previousOverflow;
    };
  });

  $effect(() => {
    if (!isOpen) return;
    window.addEventListener('keydown', handleKeydown);
    return () => {
      window.removeEventListener('keydown', handleKeydown);
    };
  });

  onMount(() => {
    loadBookConfig();
  });

  onDestroy(() => {
    resetPointerGesture();
    previousFocus?.focus();
  });

  let triggerAspect = $derived(
    bookConfig
      ? `${bookConfig.trigger_image_width} / ${bookConfig.trigger_image_height}`
      : '1 / 1'
  );

  let triggerStyle = $derived(
    bookConfig
      ? width
        ? `width: ${width}px; aspect-ratio: ${triggerAspect};`
        : `width: 100%; aspect-ratio: ${triggerAspect};`
      : ''
  );

  let pageStep = $derived(book_page_step(layoutMode));
  let spreadStart = $derived(book_spread_start(currentPage));
  let hasPrev = $derived(currentPage > 0);
  let hasNext = $derived(currentPage + pageStep < pages.length);

  let geometry = $derived(
    bookConfig ? build_book_geometry(bookConfig, layoutMode) : null
  );

  async function loadBookConfig(): Promise<void> {
    try {
      const response = await getUITexturesRequest('book');
      const config = normalize_book_config(response?.book);
      bookConfig = config;
      if (config) {
        layoutMode = book_mode_for_viewport(
          window.innerWidth,
          config.single_page_max_width_px
        );
      }
    } catch {
      bookConfig = null;
      console.warn('[Book] Failed to load bestiary geometry config');
    }
  }

  function updateLayoutMode(): void {
    if (!bookConfig) return;
    const nextMode = book_mode_for_viewport(
      window.innerWidth,
      bookConfig.single_page_max_width_px
    );
    if (nextMode === layoutMode) return;
    resetPointerGesture();
    layoutMode = nextMode;
    currentPage = book_page_index_after_mode_change(currentPage, nextMode, pages.length);
  }

  function resetPageAfterOpen(): void {
    if (!bookConfig) return;
    currentPage = 0;
    contentKey = 0;
    layoutMode = book_mode_for_viewport(
      window.innerWidth,
      bookConfig.single_page_max_width_px
    );
  }

  function open() {
    if (!bookConfig || pages.length === 0) return;
    previousFocus =
      document.activeElement instanceof HTMLElement ? document.activeElement : null;
    isOpen = true;
    resetPageAfterOpen();
    loadTexts();
    tick().then(() => panelEl?.focus());
  }

  function close() {
    if (!isOpen) return;
    resetPointerGesture();
    suppressOverlayClick = false;
    isOpen = false;
    fading = false;
    const focusTarget = previousFocus;
    previousFocus = null;
    tick().then(() => focusTarget?.focus());
  }

  async function loadTexts() {
    textsLoaded = false;
    const ids = pages.map(p => p.textId);
    try {
      const texts = await fetchTexts(ids);
      pageTexts = texts;
    } catch {
      pageTexts = {};
    }
    textsLoaded = true;
  }

  function goNext() {
    if (!hasNext || fading) return;
    fading = true;
    setTimeout(() => {
      currentPage = Math.min(currentPage + pageStep, pages.length - 1);
      contentKey++;
      requestAnimationFrame(() => fading = false);
    }, 100);
  }

  function goPrev() {
    if (!hasPrev || fading) return;
    fading = true;
    setTimeout(() => {
      currentPage = Math.max(0, currentPage - pageStep);
      contentKey++;
      requestAnimationFrame(() => fading = false);
    }, 200);
  }

  function classifySwipe(dx: number, dy: number): SwipeResult {
    const moved = Math.hypot(dx, dy) > TAP_SLOP_PX;
    if (!moved) return { moved: false, direction: null };
    if (Math.abs(dx) <= Math.abs(dy)) return { moved: true, direction: null };
    if (dx > SWIPE_THRESHOLD_PX) return { moved: true, direction: 'prev' };
    if (dx < -SWIPE_THRESHOLD_PX) return { moved: true, direction: 'next' };
    return { moved: true, direction: null };
  }

  function isTurnButtonTarget(target: EventTarget | null): boolean {
    return target instanceof Element && target.closest('.book-turn-btn') !== null;
  }

  function resetPointerGesture(): void {
    gestureAbort?.abort();
    gestureAbort = null;
    activePointerId = null;
    pointerStartX = 0;
    pointerStartY = 0;
  }

  function handlePointerDown(e: PointerEvent): void {
    suppressOverlayClick = false;
    if (activePointerId !== null) return;
    if (e.button !== 0) return;
    if (!e.isPrimary) return;
    if (isTurnButtonTarget(e.target)) return;

    activePointerId = e.pointerId;
    pointerStartX = e.clientX;
    pointerStartY = e.clientY;

    gestureAbort?.abort();
    gestureAbort = new AbortController();
    const signal = gestureAbort.signal;
    window.addEventListener('pointerup', handlePointerUp, { signal });
    window.addEventListener('pointercancel', handlePointerCancel, { signal });
    window.addEventListener('blur', handleWindowBlur, { signal });
  }

  function handlePointerUp(e: PointerEvent): void {
    if (e.pointerId !== activePointerId) return;
    const dx = e.clientX - pointerStartX;
    const dy = e.clientY - pointerStartY;
    const result = classifySwipe(dx, dy);
    resetPointerGesture();
    if (result.moved) suppressOverlayClick = true;
    if (result.direction === 'prev') goPrev();
    else if (result.direction === 'next') goNext();
  }

  function handlePointerCancel(e: PointerEvent): void {
    if (e.pointerId !== activePointerId) return;
    resetPointerGesture();
    suppressOverlayClick = true;
  }

  function handleWindowBlur(): void {
    if (activePointerId === null) return;
    resetPointerGesture();
    suppressOverlayClick = false;
  }

  function handleKeydown(e: KeyboardEvent) {
    if (!isOpen || e.defaultPrevented) return;
    const target = e.target as HTMLElement | null;
    if (target) {
      const tag = target.tagName;
      if (tag === 'INPUT' || tag === 'TEXTAREA' || target.isContentEditable) return;
    }
    if (e.key === 'Escape') close();
    else if (e.key === 'ArrowLeft') goPrev();
    else if (e.key === 'ArrowRight') goNext();
  }

  function handleOverlayClick(e: MouseEvent) {
    if (suppressOverlayClick) {
      suppressOverlayClick = false;
      return;
    }
    const target = e.target as HTMLElement;
    if (!target.closest('.book-panel')) close();
  }
</script>

{#if bookConfig}
  <!-- svelte-ignore a11y_click_events_have_key_events -->
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <div
    class="book-trigger"
    style={triggerStyle}
    title={toolText}
    onclick={open}
    role="button"
    tabindex="0"
    onkeydown={(e) => { if (e.key === 'Enter') open(); }}
  >
    <img
      src={asset_url(bookConfig.trigger_image)}
      alt={openBookAlt}
      style="width: 100%; height: 100%; object-fit: contain; pointer-events: none; display: block;"
    />
  </div>
{/if}

{#if isOpen && bookConfig && geometry}
  <!-- svelte-ignore a11y_click_events_have_key_events -->
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <div
    class="book-overlay"
    bind:this={overlayEl}
    onclick={handleOverlayClick}
    onpointerdown={handlePointerDown}
  >
    <div
      class="book-panel"
      bind:this={panelEl}
      role="dialog"
      aria-modal="true"
      aria-label={toolText}
      tabindex="-1"
      style={`--book-aspect: ${geometry.panel_aspect};`}
      onclick={(e) => e.stopPropagation()}
    >
      <img
        class="book-image"
        src={asset_url(bookConfig.opened_image)}
        alt=""
        style:width={geometry.image_box.width}
        style:height={geometry.image_box.height}
        style:left={geometry.image_box.left}
        style:top={geometry.image_box.top}
      />

      {#if layoutMode === 'spread'}
        {#if pages[spreadStart]}
          <div
            class="book-page"
            style:left={geometry.left_page_box.left}
            style:top={geometry.left_page_box.top}
            style:width={geometry.left_page_box.width}
            style:height={geometry.left_page_box.height}
          >
            <div class="book-text" class:fading style="transition: opacity 0.1s;">
              {#key contentKey}
                {#if textsLoaded}
                  {@html rewrite_asset_urls(marked.parse(pageTexts[pages[spreadStart].textId] ?? '') as string)}
                {:else}
                  <div class="book-loading">{loadingLabel}</div>
                {/if}
              {/key}
            </div>
            {#if hasPrev}
              <button class="book-turn-btn book-turn-prev" onclick={goPrev}>&#x293A;</button>
            {/if}
          </div>
        {/if}

        {#if pages[spreadStart + 1]}
          <div
            class="book-page"
            style:left={geometry.right_page_box.left}
            style:top={geometry.right_page_box.top}
            style:width={geometry.right_page_box.width}
            style:height={geometry.right_page_box.height}
          >
            <div class="book-text" class:fading style="transition: opacity 0.1s;">
              {#key contentKey}
                {#if textsLoaded}
                  {@html rewrite_asset_urls(marked.parse(pageTexts[pages[spreadStart + 1].textId] ?? '') as string)}
                {:else}
                  <div class="book-loading">{loadingLabel}</div>
                {/if}
              {/key}
            </div>
            {#if hasNext}
              <button class="book-turn-btn book-turn-next" onclick={goNext}>&#x293A;</button>
            {/if}
          </div>
        {/if}
      {:else if pages[currentPage]}
        <div
          class="book-page"
          style:left={geometry.single_page_box.left}
          style:top={geometry.single_page_box.top}
          style:width={geometry.single_page_box.width}
          style:height={geometry.single_page_box.height}
        >
          <div class="book-text" class:fading style="transition: opacity 0.1s;">
            {#key contentKey}
              {#if textsLoaded}
                {@html rewrite_asset_urls(marked.parse(pageTexts[pages[currentPage].textId] ?? '') as string)}
              {:else}
                <div class="book-loading">{loadingLabel}</div>
              {/if}
            {/key}
          </div>
          {#if hasPrev}
            <button class="book-turn-btn book-turn-prev" onclick={goPrev}>&#x293A;</button>
          {/if}
          {#if hasNext}
            <button class="book-turn-btn book-turn-next" onclick={goNext}>&#x293A;</button>
          {/if}
        </div>
      {/if}
    </div>
  </div>
{/if}

<style>
  .book-trigger {
    display: inline-block;
    cursor: pointer;
    border-radius: 14px;
    background: rgba(255, 255, 255, 0.06);
    transition: background 0.2s;
  }

  .book-trigger:hover {
    background: rgba(255, 255, 255, 0.15);
  }

  .book-overlay,
  .book-panel,
  .book-page {
    touch-action: pan-y;
    touch-action: pan-y pinch-zoom;
  }

  .book-overlay {
    position: fixed;
    inset: 0;
    z-index: 1050;
    height: 100vh;
    height: 100dvh;
    max-height: 100dvh;
    box-sizing: border-box;
    padding:
      max(10px, env(safe-area-inset-top))
      max(10px, env(safe-area-inset-right))
      max(10px, env(safe-area-inset-bottom))
      max(10px, env(safe-area-inset-left));
    overflow: hidden;
    overscroll-behavior: none;
    background: rgba(0, 0, 0, 0.6);
    display: flex;
    align-items: center;
    justify-content: center;
  }

  .book-panel {
    position: relative;
    width: min(90vw, calc(90dvh * var(--book-aspect)));
    max-width: 1102px;
    max-height: 90dvh;
    aspect-ratio: var(--book-aspect);
    overflow: hidden;
    border-radius: 8px;
    user-select: none;
    outline: none;
  }

  .book-image {
    position: absolute;
    max-width: none;
    pointer-events: none;
    user-select: none;
  }

  .book-page {
    position: absolute;
    overflow: hidden;
    container-type: size;
    color: #3a2a1a;
    font-family: Georgia, Palatino, serif;
  }

  .book-text {
    position: relative;
    z-index: 1;
    font-size: clamp(11px, 4.2cqw, 17px);
    line-height: 1.45;
  }

  .book-text :global(img) {
    display: block;
    margin: 0.5rem auto;
    max-width: 100%;
    max-height: 38cqh;
    width: auto;
    height: auto;
    object-fit: contain;
  }

  .book-text :global(h1) {
    font-size: clamp(17px, 6cqw, 26px);
    margin-top: 0;
    margin-bottom: 0.5rem;
    color: #2a1a0a;
  }

  .book-text :global(p) {
    margin-bottom: 0.5rem;
  }

  .book-text.fading {
    opacity: 0;
  }

  .book-loading {
    text-align: center;
    padding-top: 20%;
    opacity: 0.5;
  }

  .book-turn-btn {
    position: absolute;
    bottom: 4px;
    z-index: 3;
    background: none;
    border: none;
    cursor: pointer;
    font-size: 2.25rem;
    color: #1a0a00;
    padding: 4px 6px;
    line-height: 1;
    transition: opacity 0.2s;
  }

  .book-turn-prev {
    left: 4px;
    opacity: 0.4;
    transform: scaleX(-1);
  }

  .book-turn-next {
    right: 4px;
    opacity: 0.4;
  }

  .book-turn-btn:hover {
    opacity: 0.8 !important;
  }
</style>
