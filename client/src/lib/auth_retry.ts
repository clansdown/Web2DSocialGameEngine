/**
 * Pure auth-rejection classification used by the HTTP request pipeline.
 *
 * The HTTP status is authoritative so an empty/non-JSON 401 is still treated
 * as a token rejection and refreshed.
 */

export interface auth_rejection_response {
  http_status?: number;
  needs_auth?: boolean;
  auth_failed?: boolean;
  error?: string;
}

/**
 * Returns true when the response means the access token must be refreshed and
 * the request retried.
 *
 * @param response - Parsed API response fields
 * @returns Whether the request was auth-rejected
 */
export function is_auth_rejection(response: auth_rejection_response): boolean {
  if (response.http_status === 401) return true;
  if (response.needs_auth || response.auth_failed) return true;
  return response.error === 'token_expired' ||
    response.error === 'token_invalid' ||
    response.error === 'token_missing' ||
    response.error === 'unauthorized' ||
    response.error === 'not_authenticated';
}
