import type { BookConfig, BookRect } from './api';

/**
 * The bestiary has two layouts: the traditional two-page spread for wide
 * viewports and a single-page crop for genuinely narrow viewports.
 */
export type BookLayoutMode = 'spread' | 'single';

export interface ImageBoxStyle {
  width: string;
  height: string;
  left: string;
  top: string;
}

export interface PageBoxStyle {
  left: string;
  top: string;
  width: string;
  height: string;
}

export interface BookGeometry {
  crop: BookRect;
  image_box: ImageBoxStyle;
  left_page_box: PageBoxStyle;
  right_page_box: PageBoxStyle;
  single_page_box: PageBoxStyle;
  panel_aspect: number;
}

function is_object(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null;
}

function positive_number(value: unknown): number | null {
  return typeof value === 'number' && Number.isFinite(value) && value > 0
    ? value
    : null;
}

function non_negative_number(value: unknown): number | null {
  return typeof value === 'number' && Number.isFinite(value) && value >= 0
    ? value
    : null;
}

function parse_rect(value: unknown): BookRect | null {
  if (!is_object(value)) return null;
  const x = non_negative_number(value.x);
  const y = non_negative_number(value.y);
  const width = positive_number(value.width);
  const height = positive_number(value.height);
  if (x === null || y === null || width === null || height === null) return null;
  return { x, y, width, height };
}

function parse_image(value: unknown): string | null {
  return typeof value === 'string' && value.length > 0 ? value : null;
}

function rect_contains(outer: BookRect, inner: BookRect): boolean {
  const epsilon = 0.001;
  return (
    inner.x >= outer.x - epsilon &&
    inner.y >= outer.y - epsilon &&
    inner.x + inner.width <= outer.x + outer.width + epsilon &&
    inner.y + inner.height <= outer.y + outer.height + epsilon
  );
}

/**
 * Validates a server-provided book config. There are deliberately no geometry
 * defaults here: the config is the only source of truth. Invalid or incomplete
 * geometry returns null and leaves the bestiary unavailable.
 */
export function normalize_book_config(raw: unknown): BookConfig | null {
  if (!is_object(raw)) return null;

  const opened_image = parse_image(raw.opened_image);
  const opened_image_width = positive_number(raw.opened_image_width);
  const opened_image_height = positive_number(raw.opened_image_height);
  const trigger_image = parse_image(raw.trigger_image);
  const trigger_image_width = positive_number(raw.trigger_image_width);
  const trigger_image_height = positive_number(raw.trigger_image_height);
  const single_page_max_width_px = positive_number(raw.single_page_max_width_px);

  if (
    opened_image === null ||
    opened_image_width === null ||
    opened_image_height === null ||
    trigger_image === null ||
    trigger_image_width === null ||
    trigger_image_height === null ||
    single_page_max_width_px === null
  ) {
    return null;
  }

  if (!is_object(raw.page_rects)) return null;
  const left = parse_rect(raw.page_rects.left);
  const right = parse_rect(raw.page_rects.right);
  if (left === null || right === null) return null;

  const opened_rect: BookRect = {
    x: 0,
    y: 0,
    width: opened_image_width,
    height: opened_image_height,
  };
  if (!rect_contains(opened_rect, left) || !rect_contains(opened_rect, right)) {
    return null;
  }

  if (!is_object(raw.single_page)) return null;
  const crop = parse_rect(raw.single_page.crop);
  if (crop === null || !rect_contains(opened_rect, crop)) return null;

  const page = raw.single_page.page;
  if (page !== 'left' && page !== 'right') return null;

  const selected_page = page === 'left' ? left : right;
  if (!rect_contains(crop, selected_page)) return null;

  return {
    opened_image,
    opened_image_width,
    opened_image_height,
    trigger_image,
    trigger_image_width,
    trigger_image_height,
    page_rects: { left, right },
    single_page_max_width_px,
    single_page: { crop, page },
  };
}

/**
 * Returns the layout appropriate for the visible viewport. Only genuinely
 * narrow displays use the single-page book; a tall desktop window still gets
 * the full spread when it has enough width.
 */
export function book_mode_for_viewport(
  width: number,
  single_page_max_width_px: number
): BookLayoutMode {
  return width < single_page_max_width_px ? 'single' : 'spread';
}

/**
 * Number of pages advanced per turn in the given layout.
 */
export function book_page_step(mode: BookLayoutMode): 1 | 2 {
  return mode === 'spread' ? 2 : 1;
}

/**
 * The left-hand page index for a spread. Spreads always start on an even page.
 */
export function book_spread_start(current_page: number): number {
  return Math.max(0, current_page - (current_page % 2));
}

/**
 * Keeps the currently visible page valid when switching between spread and
 * single-page layouts.
 */
export function book_page_index_after_mode_change(
  current_page: number,
  next_mode: BookLayoutMode,
  page_count: number
): number {
  if (page_count <= 0) return 0;
  const clamped = Math.min(Math.max(0, current_page), page_count - 1);
  return next_mode === 'spread' ? book_spread_start(clamped) : clamped;
}

/**
 * The source rectangle used for the opened-book image in the given layout.
 */
export function book_crop_for_mode(config: BookConfig, mode: BookLayoutMode): BookRect {
  if (mode === 'single') return config.single_page.crop;
  return {
    x: 0,
    y: 0,
    width: config.opened_image_width,
    height: config.opened_image_height,
  };
}

/**
 * CSS lengths/offsets that scale and crop the opened-book image behind the
 * panel. The image is deliberately larger than the panel and shifted by the
 * crop origin.
 */
export function book_image_box_style(
  config: BookConfig,
  crop: BookRect
): ImageBoxStyle {
  return {
    width: `${(config.opened_image_width / crop.width) * 100}%`,
    height: `${(config.opened_image_height / crop.height) * 100}%`,
    left: `${(-crop.x / crop.width) * 100}%`,
    top: `${(-crop.y / crop.height) * 100}%`,
  };
}

/**
 * Converts a page rectangle in source-image pixels into percentages of the
 * cropped panel.
 */
export function book_page_box_style(
  page_rect: BookRect,
  crop: BookRect
): PageBoxStyle {
  return {
    left: `${((page_rect.x - crop.x) / crop.width) * 100}%`,
    top: `${((page_rect.y - crop.y) / crop.height) * 100}%`,
    width: `${(page_rect.width / crop.width) * 100}%`,
    height: `${(page_rect.height / crop.height) * 100}%`,
  };
}

/**
 * Derives every panel/page/image style used by the Book for one layout mode.
 */
export function build_book_geometry(
  config: BookConfig,
  mode: BookLayoutMode
): BookGeometry {
  const crop = book_crop_for_mode(config, mode);
  return {
    crop,
    image_box: book_image_box_style(config, crop),
    left_page_box: book_page_box_style(config.page_rects.left, crop),
    right_page_box: book_page_box_style(config.page_rects.right, crop),
    single_page_box: book_page_box_style(
      config.page_rects[config.single_page.page],
      crop
    ),
    panel_aspect:
      mode === 'single'
        ? config.single_page.crop.width / config.single_page.crop.height
        : config.opened_image_width / config.opened_image_height,
  };
}
