<script lang="ts">
  /**
   * Character-creation profile page shown after account creation.
   *
   * The account already exists here, so the 18+ verification request can create
   * a normal account-level support ticket. Name comes first; the portrait picker
   * follows after the character exists.
   *
   * @param none - Uses the authenticated account and current stores
   */
  import { onMount } from 'svelte';
  import { createCharacterRequest } from '../lib/api';
  import { loadTexts } from '../lib/text';
  import * as auth from '../lib/auth';
  import {
    user,
    characters,
    currentCharacter,
    playerGameState
  } from '../lib/stores';
  import AdultVerificationRequest from './AdultVerificationRequest.svelte';

  const TEXT_IDS: string[] = [
    'ui_character_create_title',
    'ui_character_create_name',
    'ui_profile_safe_name_word1',
    'ui_profile_safe_name_word2',
    'ui_profile_safe_name_note',
    'ui_character_create_preview',
    'ui_sex_select_title',
    'ui_sex_male',
    'ui_sex_female',
    'ui_character_create_confirm',
    'ui_loading',
    'ui_logout'
  ];

  let texts = $state<Record<string, string>>({});
  let safe_words_1 = $state<string[]>([]);
  let safe_words_2 = $state<string[]>([]);
  let word1 = $state('');
  let word2 = $state('');
  let sex = $state('');
  let loading = $state(true);
  let submitting = $state(false);
  let error = $state('');

  function t(id: string, tokens?: Record<string, string>): string {
    let value = texts[id] ?? '';
    if (tokens) {
      for (const [key, replacement] of Object.entries(tokens)) {
        value = value.replace(new RegExp(`\\{${key}\\}`, 'g'), replacement);
      }
    }
    return value;
  }

  function pick_random_word(words: string[]): string {
    if (words.length === 0) return '';
    return words[Math.floor(Math.random() * words.length)];
  }

  async function load_safe_words(): Promise<void> {
    const response = await fetch('/safe_words.json');
    if (!response.ok) {
      throw new Error('Failed to load safe words data');
    }
    const data = await response.json();
    safe_words_1 = Array.isArray(data.safe_words_1) ? data.safe_words_1 : [];
    safe_words_2 = Array.isArray(data.safe_words_2) ? data.safe_words_2 : [];
    word1 = pick_random_word(safe_words_1);
    word2 = pick_random_word(safe_words_2);
  }

  async function create_character(): Promise<void> {
    if (!word1 || !word2 || !sex || submitting) return;
    submitting = true;
    error = '';
    try {
      const character = await createCharacterRequest(word1, word2, sex);
      characters.update((list) => [...list, character]);
      currentCharacter.set(character);
      playerGameState.set(null);
      await auth.saveCurrentCharacterId(character.id);
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      submitting = false;
    }
  }

  async function logout(): Promise<void> {
    await auth.logout();
    user.set(null);
    characters.set([]);
    currentCharacter.set(null);
    playerGameState.set(null);
  }

  onMount(async () => {
    try {
      texts = await loadTexts(TEXT_IDS);
      await load_safe_words();
    } catch (e) {
      error = e instanceof Error ? e.message : String(e);
    } finally {
      loading = false;
    }
  });
</script>

<div class="container py-5">
  <div class="d-flex justify-content-between align-items-center mb-4">
    <h2 class="mb-0">{t('ui_character_create_title')}</h2>
    <button class="btn btn-outline-secondary btn-sm" onclick={logout}>
      {t('ui_logout')}
    </button>
  </div>

  {#if error}
    <div class="alert alert-danger small py-2">{error}</div>
  {/if}

  {#if loading}
    <div class="d-flex justify-content-center py-5">
      <div class="spinner-border" role="status">
        <span class="visually-hidden">{t('ui_loading')}</span>
      </div>
    </div>
  {:else}
    <div class="row g-4 justify-content-center">
      <div class="col-12 col-lg-8">
        <div class="card">
          <div class="card-body">
            <h3 class="h5">{t('ui_character_create_name')}</h3>
            <p class="text-muted small">{t('ui_profile_safe_name_note')}</p>

            <div class="row g-3">
              <div class="col-12 col-md-6">
                <label class="form-label" for="character-word1">
                  {t('ui_profile_safe_name_word1')}
                </label>
                <select class="form-select" id="character-word1" bind:value={word1} disabled={submitting}>
                  {#each safe_words_1 as word}
                    <option value={word}>{word}</option>
                  {/each}
                </select>
              </div>
              <div class="col-12 col-md-6">
                <label class="form-label" for="character-word2">
                  {t('ui_profile_safe_name_word2')}
                </label>
                <select class="form-select" id="character-word2" bind:value={word2} disabled={submitting}>
                  {#each safe_words_2 as word}
                    <option value={word}>{word}</option>
                  {/each}
                </select>
              </div>
            </div>

            <div class="form-text mt-3">
              {t('ui_character_create_preview', { name: word1 + word2 })}
            </div>

            <h3 class="h5 mt-4">{t('ui_sex_select_title')}</h3>
            <div class="d-flex flex-wrap gap-3">
              <div class="form-check">
                <input
                  class="form-check-input"
                  type="radio"
                  id="character-sex-male"
                  name="character-sex"
                  value="male"
                  bind:group={sex}
                  disabled={submitting}
                />
                <label class="form-check-label" for="character-sex-male">{t('ui_sex_male')}</label>
              </div>
              <div class="form-check">
                <input
                  class="form-check-input"
                  type="radio"
                  id="character-sex-female"
                  name="character-sex"
                  value="female"
                  bind:group={sex}
                  disabled={submitting}
                />
                <label class="form-check-label" for="character-sex-female">{t('ui_sex_female')}</label>
              </div>
            </div>

            <div class="mt-4">
              <button
                class="btn btn-primary"
                disabled={!word1 || !word2 || !sex || submitting}
                onclick={create_character}
              >
                {#if submitting}
                  <span class="spinner-border spinner-border-sm me-2" role="status" aria-hidden="true"></span>
                {/if}
                {t('ui_character_create_confirm')}
              </button>
            </div>
          </div>
        </div>

        {#if $user?.adult !== true}
          <div class="card mt-4">
            <div class="card-body">
              <AdultVerificationRequest />
            </div>
          </div>
        {/if}
      </div>
    </div>
  {/if}
</div>
