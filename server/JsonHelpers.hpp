#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace json_helpers {

namespace detail {

template <typename T>
constexpr void require_non_pointer() {
    static_assert(!std::is_pointer_v<T>,
                  "Use std::string for string defaults; JSON field helpers do not accept pointer types");
}

template <typename T>
[[nodiscard]] std::optional<T> try_read(const nlohmann::json& object,
                                        const std::string& key) {
    require_non_pointer<T>();

    if (!object.is_object()) {
        return std::nullopt;
    }

    const auto it = object.find(key);
    if (it == object.end() || it->is_null()) {
        return std::nullopt;
    }

    try {
        return it->template get<T>();
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

} // namespace detail

/**
 * Reads a field with a default for missing or null values.
 *
 * The default is returned when the receiver is not an object, the key is
 * missing, or the value is JSON null. A present value of the wrong type still
 * throws nlohmann::json::type_error; use try_json_field() or
 * json_field_or_default() when wrong types should not throw.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @param default_value - Value returned for a missing/null field
 * @returns The field value or the default
 */
template <typename T>
[[nodiscard]] T null_safe_json_field(const nlohmann::json& object,
                                     const std::string& key,
                                     T default_value) {
    detail::require_non_pointer<T>();

    if (!object.is_object()) {
        return default_value;
    }

    const auto it = object.find(key);
    if (it == object.end() || it->is_null()) {
        return default_value;
    }

    return it->template get<T>();
}

/**
 * Reads a field without throwing on a missing, null, or wrong-typed value.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @returns The field value, or std::nullopt
 */
template <typename T>
[[nodiscard]] std::optional<T> try_json_field(const nlohmann::json& object,
                                              const std::string& key) {
    return detail::try_read<T>(object, key);
}

/**
 * Reads a field, returning the default for missing, null, or wrong-typed
 * values. Use this only when a malformed value is safe to ignore.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @param default_value - Value returned for any unusable field
 * @returns The field value or the default
 */
template <typename T>
[[nodiscard]] T json_field_or_default(const nlohmann::json& object,
                                      const std::string& key,
                                      T default_value) {
    detail::require_non_pointer<T>();

    auto value = detail::try_read<T>(object, key);
    return value ? std::move(*value) : std::move(default_value);
}

/**
 * Reads an optional string field, returning an empty string for missing, null,
 * or wrong-typed values.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @returns The string value or an empty string
 */
[[nodiscard]] inline std::string json_string_or_empty(
    const nlohmann::json& object,
    const std::string& key) {
    return json_field_or_default<std::string>(object, key, std::string{});
}

/**
 * Reads an object-shaped field, returning an empty object for missing, null, or
 * non-object values.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @returns The object value or an empty object
 */
[[nodiscard]] inline nlohmann::json json_object_or_empty(
    const nlohmann::json& object,
    const std::string& key) {
    if (!object.is_object()) {
        return nlohmann::json::object();
    }

    const auto it = object.find(key);
    if (it == object.end() || !it->is_object()) {
        return nlohmann::json::object();
    }

    return *it;
}

/**
 * Reads an array-shaped field, returning an empty array for missing, null, or
 * non-array values.
 *
 * @param object - JSON object to read
 * @param key - Field name
 * @returns The array value or an empty array
 */
[[nodiscard]] inline nlohmann::json json_array_or_empty(
    const nlohmann::json& object,
    const std::string& key) {
    if (!object.is_object()) {
        return nlohmann::json::array();
    }

    const auto it = object.find(key);
    if (it == object.end() || !it->is_array()) {
        return nlohmann::json::array();
    }

    return *it;
}

/**
 * Visits only the object elements of an array.
 *
 * Non-array input is a no-op. Null, string, number, and array elements are
 * skipped. This keeps untrusted/persisted arrays from throwing or requiring a
 * separate shape check at every call site.
 *
 * @param array - JSON value expected to be an array
 * @param fn - Callable invoked with each object element
 */
template <typename Fn>
void for_each_json_object(const nlohmann::json& array, Fn&& fn) {
    if (!array.is_array()) {
        return;
    }

    for (const auto& element : array) {
        if (element.is_object()) {
            fn(element);
        }
    }
}

/**
 * Parses loose data JSON without throwing.
 *
 * This intentionally uses nlohmann's non-throwing parse mode and does not
 * enable comments or trailing-comma tolerance. Config-file loading has its own
 * explicit parse flags and must not use this helper.
 *
 * @param text - JSON text from a database column or loose data source
 * @param fallback - Value returned when parsing fails
 * @returns The parsed value or the fallback
 */
[[nodiscard]] inline nlohmann::json parse_json_or(
    const std::string& text,
    nlohmann::json fallback) {
    auto parsed = nlohmann::json::parse(text, nullptr, false);
    if (parsed.is_discarded()) {
        return fallback;
    }
    return parsed;
}

/**
 * Parses loose data JSON and guarantees an object result.
 *
 * @param text - JSON text from a database column or loose data source
 * @returns The parsed object, or an empty object
 */
[[nodiscard]] inline nlohmann::json parse_json_object_or_empty(
    const std::string& text) {
    auto parsed = parse_json_or(text, nlohmann::json::object());
    return parsed.is_object() ? std::move(parsed) : nlohmann::json::object();
}

/**
 * Parses loose data JSON and guarantees an array result.
 *
 * @param text - JSON text from a database column or loose data source
 * @returns The parsed array, or an empty array
 */
[[nodiscard]] inline nlohmann::json parse_json_array_or_empty(
    const std::string& text) {
    auto parsed = parse_json_or(text, nlohmann::json::array());
    return parsed.is_array() ? std::move(parsed) : nlohmann::json::array();
}

} // namespace json_helpers
