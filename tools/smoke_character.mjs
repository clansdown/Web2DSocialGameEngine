/**
 * Shared smoke-test helper for the account-first signup flow.
 *
 * Account creation no longer creates a character. Tests that need a character
 * create the account, then call this helper with the account's session token.
 *
 * @param {object} options
 * @param {string} options.base - API base URL (for example http://127.0.0.1:3398)
 * @param {string} options.token - Access token returned by createAccount
 * @param {string} options.word1 - First safe-name word
 * @param {string} options.word2 - Second safe-name word
 * @param {string} [options.sex] - Character sex
 * @returns {Promise<object>} Created character
 */
export async function create_character_for_account({ base, token, word1, word2, sex = 'male' }) {
  if (!token) {
    throw new Error('create_character_for_account: missing access token');
  }
  const response = await fetch(`${base}/api/createCharacter`, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      Authorization: `Bearer ${token}`
    },
    body: JSON.stringify({ word1, word2, sex })
  });
  const body = await response.json();
  if (body.error) {
    throw new Error(`createCharacter failed: ${body.error}`);
  }
  return body.data;
}
