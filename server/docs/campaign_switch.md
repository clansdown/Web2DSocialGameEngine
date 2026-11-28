# Initial Campaign Switching

The initial campaign is chosen once with `/api/setCharacterArchetype`. During
`initial_mission`, a player may switch to the sibling campaign with
`/api/switchInitialCampaign`. Later phases do not use this endpoint; their
optional campaigns are handled separately.

## Configuration

`game/config/progression.json`:

```json
"intro_campaign_switch": {
  "mode": "switch",
  "repeatable": true
}
```

- `mode: "switch"` preserves `mini_game_progress` for both campaigns.
- `mode: "abandon"` deletes only the leaving campaign's `mini_game_progress`.
- `repeatable: true` allows repeated switches.
- `repeatable: false` allows one successful switch per character.

Missing block/fields default to `switch` / `true`.

## Server behavior

`POST /api/switchInitialCampaign`:

1. Locks the `characters` row.
2. Rejects if no path is selected (`select_archetype_first`).
3. Rejects outside `initial_mission` (`not_initial_mission`).
4. Rejects a second switch when `repeatable` is false and
   `campaign.switch_count > 0` (`switch_already_used`).
5. Marks every active `game_sessions` / `weeding_sessions` row for the
   character as `abandoned`.
6. Clears `player_game_state.current_mini_game` / `current_level_id`.
7. In `abandon` mode, deletes the leaving campaign's `mini_game_progress`.
8. Updates `characters.archetype`.
9. Increments `character_counters["campaign.switch_count"]`.
10. Commits.

The discarded session is **not** recorded as a loss or play: `times_played`,
`best_score`, and `completed` are untouched. The endpoint never changes
`game_phase`, grants the Land Patent, or awards rewards.

A same-target request is an idempotent no-op: no session discard, no progress
change, and no counter increment.

## Client

`CampaignSwitchControl.svelte` is rendered at the bottom of both intro campaign
pages. It is visible only when `getPlayerState` returns
`campaign_switch.can_switch: true`. The confirmation copy distinguishes
preserved progress from abandoned progress and warns that the active run will be
discarded.

## Data

- `characters.archetype`
- `player_game_state.current_mini_game`, `current_level_id`
- `mini_game_progress`
- `game_sessions.state`, `weeding_sessions.state`
- `character_counters.campaign.switch_count`

`setCharacterArchetype` is initial-selection-only so it cannot bypass these
rules.
