/**
 * Pure Hub notification-prompt/off-icon state derivation. Kept free of browser
 * and network APIs so the precedence matrix can be unit-tested in Node.
 */
import type { push_config } from './chat_protocol';
import type { push_prompt_record } from './push_state';

export type push_hub_phase = 'loading' | 'enabled' | 'off_available' | 'hidden';

export type push_hub_hidden_reason =
  | 'unsupported'
  | 'server_disabled'
  | 'permission_denied'
  | 'opted_out'
  | 'character_disabled'
  | 'error';

export interface push_hub_inputs {
  supported: boolean;
  config_enabled: boolean;
  public_key_present: boolean;
  permission: NotificationPermission | 'unsupported';
  effective_enabled: boolean;
  marker_present: boolean;
  needs_attention: boolean;
  prompt: push_prompt_record;
  character_push_enabled: boolean;
  device_id?: string | null;
  config?: push_config | null;
}

export interface push_hub_view {
  phase: push_hub_phase;
  hidden_reason: push_hub_hidden_reason | null;
  show_off_icon: boolean;
  can_auto_prompt: boolean;
  device_id: string | null;
  config: push_config | null;
}

/**
 * Derives the Hub notification UI state from browser/server inputs.
 *
 * Precedence (first match wins): unsupported, server disabled, permission
 * denied, explicit opt-out, character disabled, effective enabled, otherwise
 * off_available (icon visible; auto prompt only when never prompted/dismissed
 * and no marker exists).
 *
 * @param inputs Current capability, preference, and local prompt state.
 * @returns Derived Hub view.
 */
export function derive_push_hub_view(inputs: push_hub_inputs): push_hub_view {
  const base = {
    show_off_icon: false,
    can_auto_prompt: false,
    device_id: inputs.device_id ?? null,
    config: inputs.config ?? null
  };

  if (!inputs.supported) {
    return { ...base, phase: 'hidden', hidden_reason: 'unsupported' };
  }
  if (!inputs.config_enabled || !inputs.public_key_present) {
    return { ...base, phase: 'hidden', hidden_reason: 'server_disabled' };
  }
  if (inputs.permission === 'denied') {
    return { ...base, phase: 'hidden', hidden_reason: 'permission_denied' };
  }
  if (inputs.prompt.opt_out_at_ms > 0) {
    return { ...base, phase: 'hidden', hidden_reason: 'opted_out' };
  }
  if (!inputs.character_push_enabled) {
    return { ...base, phase: 'hidden', hidden_reason: 'character_disabled' };
  }
  if (inputs.effective_enabled) {
    return { ...base, phase: 'enabled', hidden_reason: null };
  }
  return {
    ...base,
    phase: 'off_available',
    hidden_reason: null,
    show_off_icon: true,
    can_auto_prompt:
      !inputs.marker_present &&
      inputs.prompt.auto_prompt_shown_at_ms === 0 &&
      inputs.prompt.dismissed_at_ms === 0
  };
}
