<script lang="ts">
  import { hub_attention } from '../lib/hub_attention';
  import { loadTexts } from '../lib/text';

  interface Props {
    activity_id: string;
  }

  let { activity_id }: Props = $props();

  let item = $derived($hub_attention[activity_id] ?? null);
  let label = $state('');

  /**
   * Resolves the localized accessible label for the current attention item.
   * The indicator itself never contains hardcoded user-facing text.
   */
  $effect(() => {
    const current = item;
    if (!current) {
      label = '';
      return;
    }
    let cancelled = false;
    loadTexts([current.text_id])
      .then((texts) => {
        if (!cancelled) label = texts[current.text_id] ?? '';
      })
      .catch(() => {
        if (!cancelled) label = '';
      });
    return () => {
      cancelled = true;
    };
  });

  /**
   * Returns the Bootstrap background class for a severity.
   *
   * @param severity Attention severity.
   * @returns Bootstrap utility class.
   */
  function background_class(severity: string): string {
    if (severity === 'danger') return 'bg-danger';
    if (severity === 'info') return 'bg-info';
    return 'bg-warning';
  }

  /**
   * Returns the Bootstrap text-background class for a count badge.
   *
   * @param severity Attention severity.
   * @returns Bootstrap utility class.
   */
  function badge_class(severity: string): string {
    if (severity === 'danger') return 'text-bg-danger';
    if (severity === 'info') return 'text-bg-info';
    return 'text-bg-warning';
  }
</script>

{#if item}
  {#if item.kind === 'count'}
    <span
      class="badge rounded-pill {badge_class(item.severity)} position-absolute top-0 start-100 translate-middle"
      title={label}
      aria-label={label}
    >
      {item.count ?? 0}
    </span>
  {:else}
    <span
      class="hub-attention-dot {background_class(item.severity)} border border-light rounded-circle position-absolute top-0 start-100 translate-middle"
      title={label}
      aria-label={label}
    ></span>
  {/if}
{/if}

<style>
  .hub-attention-dot {
    width: 0.55rem;
    height: 0.55rem;
    box-shadow: 0 0 0 1px rgba(0, 0, 0, 0.25);
  }
</style>
