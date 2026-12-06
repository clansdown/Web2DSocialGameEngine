#include "JsonHelpers.hpp"

#include <iostream>
#include <optional>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "json_helpers_test: FAIL: " << message << std::endl;
    ++failures;
}

void test_null_safe_json_field() {
    const nlohmann::json object = {
        {"name", "raven"},
        {"count", 3},
        {"enabled", true},
        {"ratio", 1.5},
        {"nothing", nullptr},
        {"items", nlohmann::json::array({1, 2})},
        {"nested", {{"id", "a"}}}
    };

    check(json_helpers::null_safe_json_field<std::string>(object, "name", "") == "raven",
          "strict string value");
    check(json_helpers::null_safe_json_field<std::string>(object, "missing", "fallback") == "fallback",
          "strict missing default");
    check(json_helpers::null_safe_json_field<std::string>(object, "nothing", "fallback") == "fallback",
          "strict null default");
    check(json_helpers::null_safe_json_field<int>(object, "count", 0) == 3,
          "strict int value");
    check(json_helpers::null_safe_json_field<bool>(object, "enabled", false),
          "strict bool value");
    check(json_helpers::null_safe_json_field<double>(object, "ratio", 0.0) == 1.5,
          "strict double value");

    bool threw = false;
    try {
        (void)json_helpers::null_safe_json_field<std::string>(object, "count", "");
    } catch (const nlohmann::json::type_error&) {
        threw = true;
    }
    check(threw, "strict wrong type throws");

    const nlohmann::json array = nlohmann::json::array();
    check(json_helpers::null_safe_json_field<std::string>(array, "name", "fallback") == "fallback",
          "strict non-object default");
}

void test_try_json_field() {
    const nlohmann::json object = {
        {"name", "raven"},
        {"count", 3},
        {"nothing", nullptr}
    };

    check(json_helpers::try_json_field<std::string>(object, "name").value_or("") == "raven",
          "try string value");
    check(!json_helpers::try_json_field<std::string>(object, "missing").has_value(),
          "try missing nullopt");
    check(!json_helpers::try_json_field<std::string>(object, "nothing").has_value(),
          "try null nullopt");
    check(!json_helpers::try_json_field<int>(object, "name").has_value(),
          "try wrong type nullopt");
    check(!json_helpers::try_json_field<int>(nlohmann::json::array(), "value").has_value(),
          "try non-object nullopt");
}

void test_json_field_or_default() {
    const nlohmann::json object = {
        {"name", "raven"},
        {"count", 3},
        {"nothing", nullptr}
    };

    check(json_helpers::json_field_or_default<std::string>(object, "name", "") == "raven",
          "lenient string value");
    check(json_helpers::json_field_or_default<std::string>(object, "missing", "fallback") == "fallback",
          "lenient missing default");
    check(json_helpers::json_field_or_default<std::string>(object, "nothing", "fallback") == "fallback",
          "lenient null default");
    check(json_helpers::json_field_or_default<std::string>(object, "count", "fallback") == "fallback",
          "lenient wrong type default");
}

void test_string_and_collection_helpers() {
    const nlohmann::json object = {
        {"text", "value"},
        {"nothing", nullptr},
        {"object", {{"id", "a"}}},
        {"array", nlohmann::json::array({1, 2})}
    };

    check(json_helpers::json_string_or_empty(object, "text") == "value",
          "string helper value");
    check(json_helpers::json_string_or_empty(object, "missing").empty(),
          "string helper missing");
    check(json_helpers::json_string_or_empty(object, "nothing").empty(),
          "string helper null");
    check(json_helpers::json_string_or_empty(object, "object").empty(),
          "string helper wrong type");

    check(json_helpers::json_object_or_empty(object, "object").value("id", "") == "a",
          "object helper value");
    check(json_helpers::json_object_or_empty(object, "array").empty(),
          "object helper wrong type");
    check(json_helpers::json_array_or_empty(object, "array").size() == 2,
          "array helper value");
    check(json_helpers::json_array_or_empty(object, "object").empty(),
          "array helper wrong type");
}

void test_for_each_json_object() {
    const nlohmann::json values = nlohmann::json::array({
        nullptr,
        "text",
        3,
        {{"id", "a"}},
        nlohmann::json::array(),
        {{"id", "b"}}
    });

    int object_count = 0;
    std::string joined;
    json_helpers::for_each_json_object(values, [&](const nlohmann::json& value) {
        ++object_count;
        joined += json_helpers::json_string_or_empty(value, "id");
    });

    check(object_count == 2, "for_each visits only objects");
    check(joined == "ab", "for_each visits in order");

    int non_array_count = 0;
    json_helpers::for_each_json_object(nlohmann::json::object(), [&](const nlohmann::json&) {
        ++non_array_count;
    });
    check(non_array_count == 0, "for_each non-array no-op");
}

void test_parse_helpers() {
    check(json_helpers::parse_json_object_or_empty("{\"id\":\"a\"}").value("id", "") == "a",
          "parse object value");
    check(json_helpers::parse_json_object_or_empty("not json").empty(),
          "parse object malformed");
    check(json_helpers::parse_json_object_or_empty("[]").empty(),
          "parse object wrong shape");
    check(json_helpers::parse_json_array_or_empty("[1,2]").size() == 2,
          "parse array value");
    check(json_helpers::parse_json_array_or_empty("{}").empty(),
          "parse array wrong shape");
    check(json_helpers::parse_json_or("null", nlohmann::json::object()).is_null(),
          "parse null returns null");
}

} // namespace

int main() {
    test_null_safe_json_field();
    test_try_json_field();
    test_json_field_or_default();
    test_string_and_collection_helpers();
    test_for_each_json_object();
    test_parse_helpers();

    if (failures != 0) {
        std::cerr << "json_helpers_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }

    std::cout << "json_helpers_test: PASS" << std::endl;
    return 0;
}
