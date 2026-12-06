# JSON field helpers

`server/JsonHelpers.hpp` is the shared, header-only reader for
`nlohmann::json` fields.

## Why it exists

`nlohmann::json::value(key, default)` is useful, but it only returns the default
when the key is absent. If the key is present with `null` or the wrong type, it
calls `get<T>()` and throws `type_error.302`. `contains()` proves presence, not
type, so `contains()` followed by `obj[key].get<T>()` has the same problem.
Direct `obj[key]` on a missing key is undefined behavior in release builds.

The helper makes the policy explicit:

- missing and `null` are handled deliberately;
- wrong-type behavior is selected at the call site;
- required fields can fail with a domain error instead of a parser exception;
- arrays of records can be iterated without assuming every element is an object.

## API

```cpp
namespace json_helpers {

template <typename T>
T null_safe_json_field(const nlohmann::json& object,
                       const std::string& key,
                       T default_value);

template <typename T>
std::optional<T> try_json_field(const nlohmann::json& object,
                                const std::string& key);

template <typename T>
T json_field_or_default(const nlohmann::json& object,
                        const std::string& key,
                        T default_value);

std::string json_string_or_empty(const nlohmann::json& object,
                                 const std::string& key);

nlohmann::json json_object_or_empty(const nlohmann::json& object,
                                    const std::string& key);

nlohmann::json json_array_or_empty(const nlohmann::json& object,
                                   const std::string& key);

template <typename Fn>
void for_each_json_object(const nlohmann::json& array, Fn&& fn);

nlohmann::json parse_json_or(const std::string& text,
                             nlohmann::json fallback);

nlohmann::json parse_json_object_or_empty(const std::string& text);

nlohmann::json parse_json_array_or_empty(const std::string& text);

}
```

## Semantics

| Situation | `null_safe_json_field` | `try_json_field` | `json_field_or_default` |
|---|---|---|---|
| Receiver is not an object | default | `nullopt` | default |
| Key absent | default | `nullopt` | default |
| Key present as `null` | default | `nullopt` | default |
| Key present with wrong type | throws `json::type_error` | `nullopt` | default |
| Key present with correct type | value | optional value | value |

`null_safe_json_field` is the strict null-only reader. It is not the same as
`json_field_or_default`: use it where a wrong type is a real error.

`json_string_or_empty` uses the lenient policy. It is intended for optional text
from untrusted request bodies.

`json_object_or_empty` and `json_array_or_empty` type-check the field; do not use
`null_safe_json_field<nlohmann::json>` for object/array shape because
`T = json` accepts any JSON type.

`for_each_json_object` skips non-object elements and is a no-op for non-array
input. Use it for placements, map zones, waypoints, and similar records.

`parse_json_or` is non-throwing and is for loose data JSON (database text
columns, request fragments). It intentionally does not enable comments or
trailing commas. Config file loading keeps its existing explicit parse flags.

## Policy

- **Required field:** `try_json_field<T>`; return the subsystem's domain error
  when it is `nullopt`.
- **Optional field with a meaningful default:** `null_safe_json_field<T>` if a
  wrong type should be visible; `json_field_or_default<T>` if it should be
  ignored.
- **Optional string:** `json_string_or_empty`.
- **Object/array field:** `json_object_or_empty` / `json_array_or_empty`.
- **Array of records:** `for_each_json_object`.
- **Persisted text:** `parse_json_or` / `parse_json_object_or_empty` /
  `parse_json_array_or_empty`.

Never use a defaulting reader for ownership, identity, authorization, or
operation-selection fields. Examples: `character_id`, `account_id`,
`fiefdom_id`, `session_id`, `resource`, `action`, `tool_id`, `mini_game`,
invitation codes, and idempotency keys.

## Migration status

SRV-1 is complete. Request bodies, WebSocket auth/command payloads, and persisted
database JSON now use the helper layer or an explicit same-field type guard.
This includes the build/upgrade action payloads, Weeding board/session cells,
TD/forge/training/equipment/loadout blobs, retinue and fiefdom rows, staff
journal/undo request text, chat/push settings, invitation filters, combat
command fields, and the WebSocket auth payload.

Trusted linter-validated configuration, generated/outbound JSON, typed combat
codec structures, and existing explicit `is_*()` guards were deliberately left
unchanged. HTTP handlers also retain the dispatcher error boundary, but required
identity/operation fields are read through `try_json_field` where they can
otherwise throw.

## Testing

```bash
./compile_server.sh
bash tools/json_helpers_test.sh
bash tools/td_gold_calculator_test.sh
```

`server/JsonHelpersTest.cpp` covers missing/null/wrong-type/correct-type values,
non-object receivers, collection helpers, iteration, and parse fallbacks.
`server/TDGoldCalculatorTest.cpp` covers the `"becomes": null` upgrade fallback
and non-object placement entries.
