#!/usr/bin/env node
/**
 * Bestiary geometry smoke test.
 *
 * Calls the public getUITextures endpoint with component_id "book" and asserts
 * that the top-level book block is actually returned with the shipped
 * geometry. This catches the config-shape wiring bug that a client fallback
 * can otherwise hide.
 *
 * Usage: node tools/book_config_smoke.mjs --port 3395
 */
const args = process.argv.slice(2);
const portIdx = args.indexOf('--port');
const port = portIdx >= 0 ? parseInt(args[portIdx + 1], 10) : 2290;
const base = `http://127.0.0.1:${port}`;

function assert(condition, message) {
  if (!condition) throw new Error(message);
}

function assert_rect(actual, expected, label) {
  assert(actual && typeof actual === 'object', `${label} missing: ${JSON.stringify(actual)}`);
  for (const key of ['x', 'y', 'width', 'height']) {
    assert(
      actual[key] === expected[key],
      `${label}.${key} expected ${expected[key]}, got ${actual[key]}`
    );
  }
}

async function main() {
  const response = await fetch(`${base}/api/getUITextures`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ component_id: 'book' })
  });
  const payload = await response.json();
  assert(!payload.error, `getUITextures failed: ${JSON.stringify(payload)}`);
  const data = payload.data;
  assert(data && typeof data === 'object', `missing data: ${JSON.stringify(payload)}`);
  assert(Array.isArray(data.textures), 'textures must be an array');
  assert(data.textures.length === 0, `book must not return textures: ${JSON.stringify(data.textures)}`);

  const book = data.book;
  assert(book && typeof book === 'object', `book block missing: ${JSON.stringify(data)}`);
  assert(book.opened_image === '/images/ui/book_opened.png', `unexpected opened_image: ${book.opened_image}`);
  assert(book.opened_image_width === 1102, `unexpected opened_image_width: ${book.opened_image_width}`);
  assert(book.opened_image_height === 731, `unexpected opened_image_height: ${book.opened_image_height}`);
  assert(book.trigger_image === '/images/ui/book_on_podium.png', `unexpected trigger_image: ${book.trigger_image}`);
  assert(book.trigger_image_width === 1264, `unexpected trigger_image_width: ${book.trigger_image_width}`);
  assert(book.trigger_image_height === 848, `unexpected trigger_image_height: ${book.trigger_image_height}`);

  assert_rect(book.page_rects?.left, { x: 90, y: 60, width: 360, height: 500 }, 'page_rects.left');
  assert_rect(book.page_rects?.right, { x: 545, y: 60, width: 345, height: 500 }, 'page_rects.right');
  assert(book.single_page_max_width_px === 700, `unexpected single_page_max_width_px: ${book.single_page_max_width_px}`);
  assert_rect(book.single_page?.crop, { x: 0, y: 0, width: 493, height: 731 }, 'single_page.crop');
  assert(book.single_page?.page === 'left', `unexpected single_page.page: ${book.single_page?.page}`);

  console.log('book config smoke passed');
}

main().catch((error) => {
  console.error(`book_config_smoke FAILED: ${error.message}`);
  process.exit(2);
});
