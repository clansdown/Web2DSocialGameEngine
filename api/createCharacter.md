# POST /api/createCharacter

Create a character for the authenticated account.

The account is created first by `/api/createAccount`; this endpoint is the next
signup step. It allocates a case-insensitively unique safe display name from the
two safe words, stores the character's sex, and creates the initial
`player_game_state` row.

Authentication is required. The account may create more than one character; the
signup UI uses this endpoint only when the account has no characters.

## Request

```json
{
  "word1": "Cloud",
  "word2": "Dragon",
  "sex": "female"
}
```

| Field | Type | Required | Description |
|---|---|---|---|
| word1 | string | Yes | First word from `safe_words_1.txt` |
| word2 | string | Yes | Second word from `safe_words_2.txt` |
| sex | string | Yes | Character sex: `"male"` or `"female"` |

`word1` must exist in the configured `safe_words_1.txt` and `word2` must exist
in `safe_words_2.txt`.

## Response

### Success (200 OK)

```json
{
  "status": "ok",
  "data": {
    "id": 1,
    "display_name": "CloudDragon",
    "safe_display_name": "CloudDragon",
    "level": 1,
    "archetype": null,
    "sex": "female",
    "avatar_safe_id": null,
    "has_custom_avatar": false,
    "avatar_changed_at": 0,
    "avatar_url": "",
    "is_adult": false,
    "name_locked": false
  }
}
```

| Field | Type | Description |
|---|---|---|
| id | integer | New character id |
| display_name | string | Visible name; initially the safe display name |
| safe_display_name | string | Allocated, case-insensitively unique safe name |
| level | integer | Always `1` |
| archetype | null | Chosen later by `setCharacterArchetype` |
| sex | string | Stored character sex |
| avatar_safe_id | null | Chosen later by the portrait step |

### Errors

```json
{
  "status": "ok",
  "data": {},
  "error": "word1 and word2 required for safe display name"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "Invalid word1 or word2 - words must exist in safe word lists"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "sex_required"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "invalid_sex"
}
```

```json
{
  "status": "ok",
  "data": {},
  "error": "character_create_failed: ..."
}
```

## Notes

- The response is the same self-projection shape used by `/api/getCharacter`.
- The in-memory session snapshot's `character_ids` is refreshed after creation.
- The initial player state is `initial_mission`, so the client proceeds to path
  and portrait setup.
