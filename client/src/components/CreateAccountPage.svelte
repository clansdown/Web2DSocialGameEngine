<script lang="ts">
  import { onMount } from 'svelte';
  import { createEventDispatcher } from 'svelte';
  import { createAccountRequest, getRegistrationConfigRequest, type registration_mode } from '../lib/api';
  import { loadTexts } from '../lib/text';
  import { handleError } from '../lib/errors';
  import * as auth from '../lib/auth';
  import { user, characters, currentCharacter, playerGameState, language } from '../lib/stores';
  import { get } from 'svelte/store';

  const dispatch = createEventDispatcher<{
    switchToLogin: void;
  }>();

  let formUsername = $state('');
  let formPassword = $state('');
  let formConfirmPassword = $state('');
  let submitting = $state(false);
  let reg_mode = $state<registration_mode>('off');
  let invitation_required = $state(false);
  let invitation_code = $state('');
  let registration_texts = $state<Record<string, string>>({});

  function registration_text(id: string): string {
    return registration_texts[id] ?? id;
  }

  onMount(async () => {
    try {
      const registration = await getRegistrationConfigRequest();
      reg_mode = registration.mode;
      invitation_required = registration.invite_required;
    } catch (err) {
      console.error('Failed to load registration config:', err);
      handleError('Failed to load registration configuration', err, {
        category: 'general',
        context: 'loadRegistrationConfig'
      });
    }

    try {
      registration_texts = await loadTexts([
        'ui_registration_invitation_code',
        'ui_registration_invitation_required',
        'ui_registration_invitation_help'
      ]);
    } catch (err) {
      console.error('Failed to load registration texts:', err);
    }
  });

  /**
   * Handles the account creation form submission.
   * Validates passwords match and meet length requirements.
   * Calls API to create the account and sets up the session.
   * Character name and avatar are chosen on the next screen.
   *
   * @param none - Uses username, password, language, and invitation state
   * @returns Promise<void>
   *
   * Usage: Called when form is submitted
   */
  async function handleCreateAccount() {
    submitting = true;

    if (formPassword !== formConfirmPassword) {
      handleError('Passwords do not match', new Error('Password mismatch'), { category: 'validation', context: 'handleCreateAccount' });
      submitting = false;
      return;
    }

    if (formPassword.length < 8) {
      handleError('Password must be at least 8 characters', new Error('Password too short'), { category: 'validation', context: 'handleCreateAccount' });
      submitting = false;
      return;
    }

    if (invitation_required && !invitation_code.trim()) {
      handleError(
        registration_text('ui_registration_invitation_required'),
        new Error('Invitation code required'),
        { category: 'validation', context: 'handleCreateAccount' }
      );
      submitting = false;
      return;
    }

    try {
      const response = await createAccountRequest(
        formUsername,
        formPassword,
        get(language),
        invitation_code.trim() || undefined
      );

      auth.setInMemoryCredentials(formUsername, formPassword);

      user.set({
        id: response.user_id,
        username: response.username,
        adult: response.adult
      });
      characters.set(response.characters);
      currentCharacter.set(null);
      playerGameState.set(null);

      // Persist the chosen interface / display language locally too.
      if (response.language) {
        language.set(response.language);
        await auth.saveStoredLanguage(response.language);
      }

    } catch (err: unknown) {
      alert(`Account creation failed: ${err instanceof Error ? err.message : String(err)}`);
    } finally {
      submitting = false;
    }
  }

  /**
   * Switches the view back to the login page.
   * Dispatches switchToLogin event to parent AuthPage component.
   * 
   * @param none
   * @returns void
   * 
   * Usage: Attached to "Back to Login" button onclick
   */
  function handleSwitchToLogin() {
    dispatch('switchToLogin');
  }
</script>

<div class="container d-flex justify-content-center align-items-center min-vh-100">
  <div class="card p-4" style="max-width: 500px; width: 100%;">
    <h2 class="mb-4 text-center">Create Account</h2>

    <div>
      <div class="mb-3">
        <label for="username" class="form-label">Username</label>
        <input
          type="text"
          class="form-control"
          id="username"
          bind:value={formUsername}
          disabled={submitting}
          required
        />
      </div>

      <div class="mb-3">
        <label for="password" class="form-label">Password</label>
        <input
          type="password"
          class="form-control"
          id="password"
          bind:value={formPassword}
          disabled={submitting}
          required
          minlength="8"
        />
      </div>

      <div class="mb-3">
        <label for="confirmPassword" class="form-label">Confirm Password</label>
        <input
          type="password"
          class="form-control"
          id="confirmPassword"
          bind:value={formConfirmPassword}
          disabled={submitting}
          required
        />
      </div>

      {#if reg_mode !== 'off'}
        <div class="mb-3">
          <label for="invitationCode" class="form-label">
            {registration_text('ui_registration_invitation_code')}
          </label>
          <input
            type="text"
            class="form-control text-uppercase"
            id="invitationCode"
            bind:value={invitation_code}
            disabled={submitting}
            required={invitation_required}
            autocomplete="off"
            spellcheck="false"
          />
          <div class="form-text">{registration_text('ui_registration_invitation_help')}</div>
        </div>
      {/if}

      <button
        type="button"
        class="btn btn-primary w-100"
        onclick={handleCreateAccount}
        disabled={submitting}
      >
        {#if submitting}
          <span class="spinner-border spinner-border-sm me-2" role="status" aria-hidden="true"></span>
          Creating account...
        {:else}
          Create Account
        {/if}
      </button>
    </div>

    <div class="mt-3 text-center">
      <button type="button" class="btn btn-link" onclick={handleSwitchToLogin}>
        Back to Login
      </button>
    </div>
  </div>
</div>
