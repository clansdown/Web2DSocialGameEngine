# `/api/acknowledgeManorIntro`

Marks the manor intro (story) card as seen for a character. Idempotent.

**Requires authentication.**

The flag lives on `player_game_state.manor_intro_seen`, so the card is shown
once per character rather than once per browser. `/api/getPlayerState` returns
the effective value as `manor_intro_seen`.

## Request

```json
{
    "character_id": 1,
    "auth": {
        "username": "player",
        "token": "session_token_hex"
    }
}
```

## Success Response

```json
{
    "status": "ok",
    "data": {}
}
```

## Error Responses

```json
{ "error": "character_id required" }
{ "error": "Character does not belong to this user" }
```

## Notes

- Acking an already-seen intro succeeds and is a no-op, so a client retry is safe.
- The flag is never reset. It gates the one-shot manor story card; the
  follow-up guided tour is gated separately by `character_tour_progress`.
- See `/api/getPlayerState` for the field and `api/getTourCatalog.md` /
  `api/updateTourProgress.md` for the tour that follows the card.
