import { get, writable, type Writable } from 'svelte/store';

export type hub_attention_severity = 'info' | 'warning' | 'danger';
export type hub_attention_kind = 'dot' | 'count';

export interface hub_attention_item {
  activity_id: string;
  kind: hub_attention_kind;
  severity: hub_attention_severity;
  text_id: string;
  count?: number;
}

/**
 * Generic, in-memory hub attention markers. The value is advisory presentation
 * state only; it never changes activity visibility or server authorization.
 */
export const hub_attention: Writable<Record<string, hub_attention_item>> =
  writable({});

/**
 * Sets or replaces one activity's attention marker.
 *
 * @param item Attention item. Its activity_id is the store key.
 */
export function set_hub_attention(item: hub_attention_item): void {
  hub_attention.update((current) => ({ ...current, [item.activity_id]: item }));
}

/**
 * Clears one activity's attention marker.
 *
 * @param activity_id Hub activity id.
 */
export function clear_hub_attention(activity_id: string): void {
  hub_attention.update((current) => {
    if (!(activity_id in current)) return current;
    const next = { ...current };
    delete next[activity_id];
    return next;
  });
}

/**
 * Clears every attention marker. Used on logout so no marker leaks to the next
 * account.
 */
export function clear_all_hub_attention(): void {
  hub_attention.set({});
}

/**
 * Reads one activity's attention marker.
 *
 * @param activity_id Hub activity id.
 * @returns Attention item, or null.
 */
export function get_hub_attention(activity_id: string): hub_attention_item | null {
  return get(hub_attention)[activity_id] ?? null;
}
