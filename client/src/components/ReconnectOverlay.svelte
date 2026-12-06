<script lang="ts">
  import { connection_state } from '../lib/connection_state';
  import { loadTexts } from '../lib/text';

  let texts = $state<Record<string, string>>({});

  $effect(() => {
    loadTexts(['ui_reconnecting_title', 'ui_reconnecting_body'])
      .then((loaded) => {
        texts = loaded;
      })
      .catch(() => {
        texts = {};
      });
  });
</script>

{#if $connection_state !== 'online'}
  <div
    class="position-fixed top-0 start-0 w-100 h-100 d-flex align-items-center justify-content-center"
    style="z-index: 2000; background: rgba(0, 0, 0, 0.78);"
    role="status"
    aria-live="polite"
  >
    <div class="text-center text-light px-4">
      <div class="spinner-border mb-3" role="status"></div>
      {#if texts['ui_reconnecting_title']}
        <h2 class="h4 mb-2">{texts['ui_reconnecting_title']}</h2>
      {/if}
      {#if texts['ui_reconnecting_body']}
        <p class="mb-0">{texts['ui_reconnecting_body']}</p>
      {/if}
    </div>
  </div>
{/if}
