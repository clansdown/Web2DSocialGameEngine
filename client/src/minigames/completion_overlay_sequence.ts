/**
 * Completion overlay sequencing for mini-game results.
 *
 * Land Patent and King's Message unlock overlays are independent server
 * outcomes that can arrive in the same completion response. This module keeps
 * their display order explicit and pure so the sequencing can be unit-tested
 * without mounting the mini-game container.
 */

export type completion_overlay_kind = 'land_patent' | 'unlock' | 'results';

export interface completion_overlay_input {
  land_patent_earned: boolean;
  unlock_count: number;
}

/**
 * Plans the completion overlays in display order.
 *
 * Land Patent always leads when earned, followed by the unlock overlay when at
 * least one unlock exists. The results card is always the final step.
 *
 * @param input - Completion outcomes for the finished mini-game session
 * @returns Ordered list of overlay kinds to display
 */
export function plan_completion_overlays(
  input: completion_overlay_input
): completion_overlay_kind[] {
  const sequence: completion_overlay_kind[] = [];

  if (input.land_patent_earned) {
    sequence.push('land_patent');
  }
  if (input.unlock_count > 0) {
    sequence.push('unlock');
  }
  sequence.push('results');

  return sequence;
}
