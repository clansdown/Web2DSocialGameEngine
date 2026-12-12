#!/usr/bin/env node
/**
 * Policy regression test for Assarter prose.
 *
 * Assarter is a land-reclamation and husbandry game. Its text must not borrow
 * shooter or weapon language: a tool "cuts cleanly through" a line of weeds,
 * it does not kill, strike, or aim at anything.
 *
 * Run from the repository root:
 *
 *   node tools/assarter_text_test.mjs
 */

import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const english_text_dir = path.join(repo_root, 'game', 'text', 'en');

/** Words (or word stems) that must not appear in Assarter player text. */
const banned_patterns = [
  { name: 'kill', pattern: /\bkill/i },
  { name: 'strike', pattern: /\bstrik/i },
  { name: 'blow', pattern: /\bblow/i },
  { name: 'hit', pattern: /\bhit/i },
  { name: 'headshot', pattern: /\bheadshot/i },
  { name: 'arsenal', pattern: /\barsenal/i },
  { name: 'shatter', pattern: /\bshatter/i },
  { name: 'aim', pattern: /\baim/i },
  { name: 'swing', pattern: /\bswing/i }
];

/**
 * Lists the Assarter text IDs that make up player-facing prose.
 *
 * @returns Sorted text IDs without the `.txt` extension
 */
function assarter_text_ids() {
  return readdirSync(english_text_dir)
    .filter(name => name.endsWith('.txt'))
    .filter(name => name.startsWith('wd_') || name.startsWith('tour_wd_'))
    .map(name => name.slice(0, -'.txt'.length))
    .sort();
}

/**
 * Reads one English text file.
 *
 * @param text_id - Text ID without extension
 * @returns Raw file contents
 */
function read_text(text_id) {
  return readFileSync(path.join(english_text_dir, `${text_id}.txt`), 'utf8');
}

const text_ids = assarter_text_ids();
assert.ok(text_ids.length > 0, 'expected Assarter text files in game/text/en');

const violations = [];
for (const text_id of text_ids) {
  const body = read_text(text_id);
  for (const { name, pattern } of banned_patterns) {
    const match = body.match(pattern);
    if (match) {
      violations.push(`${text_id}: "${match[0]}" (${name})`);
    }
  }
}

assert.deepEqual(
  violations,
  [],
  `Assarter text uses combat language:\n  ${violations.join('\n  ')}`
);

const sickle = read_text('tour_wd_first_furrow_sickle');
assert.ok(
  sickle.includes('cuts cleanly through every'),
  'the sickle card must name the tool and the line-clearing result'
);

const par = read_text('tour_wd_first_furrow_par');
assert.ok(
  par.includes('cover crop'),
  'the first-furrow par card must explain the cover-crop fill'
);

console.log('assarter_text_test: ok');
