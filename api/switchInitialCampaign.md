# `/api/switchInitialCampaign`

Switches a character to the sibling intro campaign during `initial_mission`.
The server is authoritative: it enforces the configured repeatability, discards
any active session, and either preserves or clears progress according to
`game/config/progression.json` → `intro_campaign_switch`.

**Requires authentication.**

## Request

```json
{
  "character_id": 1,
  "archetype": "assarter",
  "auth": {
    "username": "player",
    "token": "session_token_hex"
  }
}
```

| Field | Type | Description |
|---|---|---|
| `character_id` | integer | Character to switch |
| `archetype` | string | Target archetype: `wolf_warden` or `assarter` |
| `auth` | object | Authentication credentials |

## Configuration

```json
{
  "intro_campaign_switch": {
    "mode": "switch",
    "repeatable": true
  }
}
```

- `mode: "switch"` — preserve `mini_game_progress` for both campaigns.
- `mode: "abandon"` — delete progress for the campaign being left; the target
  campaign's progress is untouched.
- `repeatable: true` — allow any number of successful switches during
  `initial_mission`.
- `repeatable: false` — allow one successful switch per character.
- Missing block/fields default to `"switch"` and `true`.

The switch is only available in `game_phase == "initial_mission"`. It never
changes the phase, grants the Land Patent, or awards rewards.

## Active Session

Any active `game_sessions` or `weeding_sessions` row for the character is marked
`abandoned`, and `current_mini_game` / `current_level_id` are cleared.

The discarded run is **not** recorded as a loss/play:
`mini_game_progress.times_played` and `best_score` are not changed. In
`mode: "abandon"`, the leaving campaign's progress rows are then deleted.

## Success Response

```json
{
  "status": "ok",
  "data": {
    "id": 1,
    "archetype": "assarter",
    "switched": true,
    "mode": "switch",
    "progress_reset": false,
    "deleted_progress": 0,
    "discarded_sessions": 1,
    "switch_count": 1
  }
}
```

A same-target request is an idempotent no-op:

```json
{
  "status": "ok",
  "data": {
    "id": 1,
    "archetype": "assarter",
    "switched": false,
    "mode": "switch",
    "progress_reset": false,
    "deleted_progress": 0,
    "discarded_sessions": 0,
    "switch_count": 1
  }
}
```

| Field | Type | Description |
|---|---|---|
| `switched` | boolean | False for a same-target no-op |
| `mode` | string | Effective configured mode (`switch` or `abandon`) |
| `progress_reset` | boolean | True only when `mode` is `abandon` and a switch occurred |
| `deleted_progress` | integer | Source-campaign progress rows deleted (abandon mode) |
| `discarded_sessions` | integer | Active session rows marked abandoned |
| `switch_count` | integer | Total successful switches for the character |

## Error Responses

```json
{ "status": "ok", "error": "character_id required" }
{ "status": "ok", "error": "archetype must be 'wolf_warden' or 'assarter'" }
{ "status": "ok", "error": "Character does not belong to this user" }
{ "status": "ok", "error": "select_archetype_first" }
{ "status": "ok", "error": "not_initial_mission" }
{ "status": "ok", "error": "switch_already_used" }
{ "status": "ok", "error": "switch_failed" }
```

- `select_archetype_first` — the character has no initial path yet; use
  `/api/setCharacterArchetype`.
- `not_initial_mission` — switching is only available before the Land Patent.
- `switch_already_used` — `repeatable` is false and this character already
  switched.
