#!/usr/bin/env node
/**
 * Pure client-side Hub notification prompt/off-icon state matrix regression.
 *
 * Bundles `push_hub_status.ts` and checks the precedence rules for automatic
 * prompting, the unobtrusive off icon, explicit opt-out, dismissal, character
 * disable, denial, unsupported/server-disabled states, and repair states.
 *
 * Run from the repository root:
 *
 *   node tools/push_hub_status_test.mjs
 */
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync, mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const repo_root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const esbuild = path.join(repo_root, 'client', 'node_modules', '.bin', 'esbuild');
const source = path.join(
  repo_root,
  'client',
  'src',
  'chat',
  'push_hub_status.ts'
);

if (!existsSync(esbuild)) {
  console.error(`esbuild not found at ${esbuild}; run npm install in client/`);
  process.exit(2);
}
if (!existsSync(source)) {
  console.error(`source not found at ${source}`);
  process.exit(2);
}

const work_dir = mkdtempSync(path.join(tmpdir(), 'push-hub-status-'));
const bundle_path = path.join(work_dir, 'bundle.mjs');

try {
  const result = spawnSync(
    esbuild,
    [source, '--bundle', '--format=esm', '--platform=node', `--outfile=${bundle_path}`],
    { encoding: 'utf8' }
  );
  if (result.status !== 0) {
    console.error(result.stderr || result.stdout);
    process.exit(2);
  }

  const { derive_push_hub_view } = await import(
    pathToFileURL(bundle_path).href
  );

  function prompt(overrides = {}) {
    return {
      account_id: 1,
      device_id: 'device-1',
      auto_prompt_shown_at_ms: 0,
      dismissed_at_ms: 0,
      opt_out_at_ms: 0,
      updated_at_ms: 0,
      ...overrides
    };
  }

  const device_config = { public_key: 'key', enabled: true, key_id: 'k1' };

  function inputs(overrides = {}) {
    return {
      supported: true,
      config_enabled: true,
      public_key_present: true,
      permission: 'default',
      effective_enabled: false,
      marker_present: false,
      needs_attention: false,
      prompt: prompt(),
      character_push_enabled: true,
      device_id: 'device-1',
      config: device_config,
      ...overrides
    };
  }

  // Fresh device: icon and one-time auto prompt are both available.
  let view = derive_push_hub_view(inputs());
  assert.equal(view.phase, 'off_available');
  assert.equal(view.hidden_reason, null);
  assert.equal(view.show_off_icon, true);
  assert.equal(view.can_auto_prompt, true);
  assert.equal(view.device_id, 'device-1');
  assert.deepEqual(view.config, device_config);

  // Browser permission already granted by another account still offers the
  // one-time prompt for this account/device.
  view = derive_push_hub_view(inputs({ permission: 'granted' }));
  assert.equal(view.phase, 'off_available');
  assert.equal(view.can_auto_prompt, true);

  // Subscribed + enabled hides everything.
  view = derive_push_hub_view(
    inputs({
      permission: 'granted',
      effective_enabled: true,
      marker_present: true
    })
  );
  assert.equal(view.phase, 'enabled');
  assert.equal(view.show_off_icon, false);
  assert.equal(view.can_auto_prompt, false);

  // Marker exists but subscription needs repair: icon shows, auto prompt does
  // not (the account already opted in before).
  view = derive_push_hub_view(
    inputs({
      permission: 'granted',
      marker_present: true,
      needs_attention: true
    })
  );
  assert.equal(view.phase, 'off_available');
  assert.equal(view.show_off_icon, true);
  assert.equal(view.can_auto_prompt, false);

  // "Not now" dismisses auto prompt but keeps the unobtrusive icon.
  view = derive_push_hub_view(
    inputs({ prompt: prompt({ auto_prompt_shown_at_ms: 10, dismissed_at_ms: 11 }) })
  );
  assert.equal(view.phase, 'off_available');
  assert.equal(view.show_off_icon, true);
  assert.equal(view.can_auto_prompt, false);

  // Auto prompt already shown (reload mid-dialog) does not reopen.
  view = derive_push_hub_view(
    inputs({ prompt: prompt({ auto_prompt_shown_at_ms: 10 }) })
  );
  assert.equal(view.phase, 'off_available');
  assert.equal(view.show_off_icon, true);
  assert.equal(view.can_auto_prompt, false);

  // Explicit Settings Disable hides icon and auto prompt.
  view = derive_push_hub_view(
    inputs({ prompt: prompt({ opt_out_at_ms: 20 }) })
  );
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'opted_out');
  assert.equal(view.show_off_icon, false);
  assert.equal(view.can_auto_prompt, false);

  // Per-character master toggle off (on this device) is an explicit opt-out
  // for that character and hides the icon/prompt.
  view = derive_push_hub_view(inputs({ character_push_enabled: false }));
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'character_disabled');
  assert.equal(view.show_off_icon, false);

  // Browser denied wins over opted_out/other off states.
  view = derive_push_hub_view(
    inputs({
      permission: 'denied',
      prompt: prompt({ opt_out_at_ms: 20 })
    })
  );
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'permission_denied');
  assert.equal(view.show_off_icon, false);

  // Unsupported browser and unconfigured server hide everything.
  view = derive_push_hub_view(inputs({ supported: false }));
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'unsupported');
  assert.equal(view.show_off_icon, false);

  view = derive_push_hub_view(inputs({ config_enabled: false }));
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'server_disabled');
  assert.equal(view.show_off_icon, false);

  view = derive_push_hub_view(inputs({ public_key_present: false }));
  assert.equal(view.phase, 'hidden');
  assert.equal(view.hidden_reason, 'server_disabled');

  // Locally absent device/config inputs remain null in the output.
  view = derive_push_hub_view(inputs({ device_id: undefined, config: undefined }));
  assert.equal(view.device_id, null);
  assert.equal(view.config, null);

  console.log('push_hub_status_test passed');
} finally {
  rmSync(work_dir, { recursive: true, force: true });
}
