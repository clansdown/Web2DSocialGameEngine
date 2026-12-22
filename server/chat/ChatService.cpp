#include "chat/ChatService.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <iostream>
#include <map>
#include <set>
#include <vector>
#include <optional>
#include <limits>

#include "AvatarUrl.hpp"
#include "Database.hpp"
#include "GameConfigCache.hpp"
#include "JsonHelpers.hpp"
#include "MonthlyPass.hpp"
#include "TextManager.hpp"
#include "Visibility.hpp"
#include "chat/ChatDB.hpp"
#include "chat/MadladTranslationEngine.hpp"
#include "chat/NotificationText.hpp"
#include "chat/Presence.hpp"
#include "chat/PushDispatcher.hpp"
#include "chat/PushSender.hpp"
#include "chat/StubLlmTranslationEngine.hpp"
#include "staff/StaffActionEngine.hpp"
#include "staff/StaffAuth.hpp"
#include "staff/StaffStore.hpp"

namespace chat {

namespace {
staff::staff_context staff_context_for_character(int64_t character_id);
bool character_is_staff_moderator(int64_t character_id);


// ── Small utilities ─────────────────────────────────────────────────────────

size_t utf8_length(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) count++;
    }
    return count;
}

// Truncate to a UTF-8 code-point boundary. Push payloads are JSON, so cutting
// through a multi-byte sequence would make nlohmann::json::dump() throw and
// silently lose the notification.
std::string utf8_truncate(const std::string& value, size_t max_bytes) {
    if (value.size() <= max_bytes) return value;
    size_t end = max_bytes;
    while (end > 0 &&
           (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) {
        --end;
    }
    return value.substr(0, end);
}

int line_count(const std::string& s) {
    int lines = 1;
    for (char c : s) {
        if (c == '\n') lines++;
    }
    return lines;
}

std::string to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

json chat_cfg(GameConfigCache* cache) {
    if (!cache) return json::object();
    const auto cfg = cache->getChatConfig();
    return *cfg;
}

int cfg_int(const json& j, const char* key, int fallback) {
    if (j.is_object() && j.contains(key) && j[key].is_number_integer()) {
        return j[key].get<int>();
    }
    return fallback;
}

int64_t now_milliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// ── Push preference helpers ─────────────────────────────────────────────────
// The defaults are defined once here. Both the preferences API and dispatch
// push read through these loaders, so a missing row can never mean different
// things in different code paths. Preferences are scoped per device (and per
// character for chat eligibility toggles); legacy shared tables are not used.
struct push_preference_values {
    bool push_enabled = true;
    bool dm_from_friends = true;
    bool group_mentions = false;
};

struct push_account_preference_values {
    bool include_body = true;
};

struct push_preference_patch {
    std::optional<bool> push_enabled;
    std::optional<bool> dm_from_friends;
    std::optional<bool> group_mentions;
    std::optional<bool> include_body;
    std::map<std::string, bool> notification_types;

    bool empty() const {
        return !push_enabled.has_value() && !dm_from_friends.has_value() &&
               !group_mentions.has_value() && !include_body.has_value() &&
               notification_types.empty();
    }
};

bool parse_push_device_id_internal(const json& body, std::string& device_id,
                                   std::string& error) {
    device_id.clear();
    error.clear();
    if (!body.is_object() || !body.contains("device_id") ||
        body["device_id"].is_null()) {
        error = "device_id_required";
        return false;
    }
    if (!body["device_id"].is_string()) {
        error = "invalid_device_id";
        return false;
    }
    const std::string value = body["device_id"].get<std::string>();
    if (value.size() < 8 || value.size() > 64) {
        error = "invalid_device_id";
        return false;
    }
    for (unsigned char c : value) {
        if (!std::isalnum(c) && c != '_' && c != '-') {
            error = "invalid_device_id";
            return false;
        }
    }
    device_id = value;
    return true;
}

push_preference_values load_push_preference_values(int64_t account_id,
                                                   const std::string& device_id,
                                                   int64_t character_id) {
    push_preference_values values;
    if (account_id <= 0 || device_id.empty() || character_id <= 0) return values;
    ChatDB::instance().db()
        << "SELECT push_enabled, dm_from_friends, group_mentions "
           "FROM push_device_character_preferences "
           "WHERE account_id = ? AND device_id = ? AND character_id = ?;"
        << account_id << device_id << character_id
        >> [&](int64_t push_enabled, int64_t dm_from_friends, int64_t group_mentions) {
               values.push_enabled = push_enabled != 0;
               values.dm_from_friends = dm_from_friends != 0;
               values.group_mentions = group_mentions != 0;
           };
    return values;
}

std::map<int64_t, push_preference_values> load_push_preference_values_bulk(
    int64_t account_id, const std::string& device_id) {
    std::map<int64_t, push_preference_values> values;
    if (account_id <= 0 || device_id.empty()) return values;
    ChatDB::instance().db()
        << "SELECT character_id, push_enabled, dm_from_friends, group_mentions "
           "FROM push_device_character_preferences "
           "WHERE account_id = ? AND device_id = ?;"
        << account_id << device_id
        >> [&](int64_t character_id, int64_t push_enabled, int64_t dm_from_friends,
               int64_t group_mentions) {
               push_preference_values entry;
               entry.push_enabled = push_enabled != 0;
               entry.dm_from_friends = dm_from_friends != 0;
               entry.group_mentions = group_mentions != 0;
               values[character_id] = entry;
           };
    return values;
}

void store_push_preference_patch(int64_t account_id, const std::string& device_id,
                                 int64_t character_id,
                                 const push_preference_patch& patch,
                                 push_preference_values& values) {
    // One statement so partial patches from the same device cannot lose each
    // other's fields. Bind NULL for omitted values; COALESCE keeps the stored
    // value on update and the documented default on insert.
    ChatDB::instance().db()
        << "INSERT INTO push_device_character_preferences "
           "(account_id, device_id, character_id, push_enabled, dm_from_friends, "
           "group_mentions, updated_at) "
           "VALUES (?, ?, ?, COALESCE(?, 1), COALESCE(?, 1), COALESCE(?, 0), ?) "
           "ON CONFLICT(account_id, device_id, character_id) DO UPDATE SET "
           "push_enabled = COALESCE(?, push_device_character_preferences.push_enabled), "
           "dm_from_friends = COALESCE(?, push_device_character_preferences.dm_from_friends), "
           "group_mentions = COALESCE(?, push_device_character_preferences.group_mentions), "
           "updated_at = excluded.updated_at "
           "RETURNING push_enabled, dm_from_friends, group_mentions;"
        << account_id << device_id << character_id << patch.push_enabled
        << patch.dm_from_friends << patch.group_mentions << now_seconds()
        << patch.push_enabled << patch.dm_from_friends << patch.group_mentions
        >> [&](int64_t push_enabled, int64_t dm_from_friends, int64_t group_mentions) {
               values.push_enabled = push_enabled != 0;
               values.dm_from_friends = dm_from_friends != 0;
               values.group_mentions = group_mentions != 0;
           };
}

push_account_preference_values load_push_account_preferences(
    int64_t account_id, const std::string& device_id) {
    push_account_preference_values values;
    if (account_id <= 0 || device_id.empty()) return values;
    ChatDB::instance().db()
        << "SELECT include_body FROM push_device_preferences "
           "WHERE account_id = ? AND device_id = ?;"
        << account_id << device_id
        >> [&](int64_t include_body) { values.include_body = include_body != 0; };
    return values;
}

void store_push_account_preference_patch(
    int64_t account_id, const std::string& device_id,
    const push_preference_patch& patch, push_account_preference_values& values) {
    if (account_id <= 0 || device_id.empty() || !patch.include_body.has_value()) return;
    ChatDB::instance().db()
        << "INSERT INTO push_device_preferences "
           "(account_id, device_id, include_body, updated_at) "
           "VALUES (?, ?, COALESCE(?, 1), ?) "
           "ON CONFLICT(account_id, device_id) DO UPDATE SET "
           "include_body = COALESCE(?, push_device_preferences.include_body), "
           "updated_at = excluded.updated_at "
           "RETURNING include_body;"
        << account_id << device_id << patch.include_body << now_seconds()
        << patch.include_body
        >> [&](int64_t include_body) { values.include_body = include_body != 0; };
}

std::map<std::string, bool> default_notification_preferences() {
    std::map<std::string, bool> values;
    for (const auto& entry : staff::k_notification_kinds) {
        values[std::string(entry.kind)] = entry.push_default;
    }
    return values;
}

std::map<std::string, bool> load_notification_preferences(
    int64_t account_id, const std::string& device_id) {
    std::map<std::string, bool> values = default_notification_preferences();
    if (account_id <= 0 || device_id.empty()) return values;
    ChatDB::instance().db()
        << "SELECT kind, enabled FROM push_notification_preferences "
           "WHERE account_id = ? AND device_id = ?;"
        << account_id << device_id
        >> [&](std::string kind, int64_t enabled) {
               const auto it = values.find(kind);
               if (it != values.end()) it->second = enabled != 0;
           };
    return values;
}

void store_notification_preferences(
    int64_t account_id, const std::string& device_id,
    const std::map<std::string, bool>& patch) {
    if (account_id <= 0 || device_id.empty() || patch.empty()) return;
    auto& db = ChatDB::instance().db();
    db << "BEGIN;";
    try {
        for (const auto& [kind, enabled] : patch) {
            db << "INSERT INTO push_notification_preferences "
                  "(account_id, device_id, kind, enabled, updated_at) VALUES (?, ?, ?, ?, ?) "
                  "ON CONFLICT(account_id, device_id, kind) DO UPDATE SET "
                  "enabled = excluded.enabled, updated_at = excluded.updated_at;"
               << account_id << device_id << kind << (enabled ? 1 : 0) << now_seconds();
        }
        db << "COMMIT;";
    } catch (...) {
        try {
            db << "ROLLBACK;";
        } catch (...) {
        }
        throw;
    }
}

json notification_preferences_to_json(
    const std::map<std::string, bool>& prefs) {
    json result = json::array();
    for (const auto& entry : staff::k_notification_kinds) {
        const std::string kind(entry.kind);
        const auto it = prefs.find(kind);
        const bool enabled =
            it == prefs.end() ? entry.push_default : it->second;
        result.push_back({{"kind", kind},
                          {"enabled", enabled},
                          {"label_text_id", std::string(entry.settings_label_text_id)}});
    }
    return result;
}

json push_preference_values_to_json(const push_preference_values& values) {
    json result;
    result["push_enabled"] = values.push_enabled;
    result["dm_from_friends"] = values.dm_from_friends;
    result["group_mentions"] = values.group_mentions;
    return result;
}

push_preference_patch parse_push_preference_patch(const json& body) {
    if (!body.is_object()) throw chat_error("invalid_request");

    push_preference_patch patch;
    for (auto it = body.begin(); it != body.end(); ++it) {
        const std::string& key = it.key();
        // Infrastructure keys are added by the HTTP layer / actor resolution.
        if (key == "character_id" || key == "auth" || key == "device_id") continue;
        if (key == "notification_types") {
            if (!it.value().is_object()) {
                throw chat_error("invalid_push_preference");
            }
            for (auto type_it = it.value().begin();
                 type_it != it.value().end(); ++type_it) {
                if (!staff::is_known_notification_kind(type_it.key())) {
                    throw chat_error("unknown_notification_type");
                }
                if (!type_it.value().is_boolean()) {
                    throw chat_error("invalid_push_preference");
                }
                patch.notification_types[type_it.key()] =
                    type_it.value().get<bool>();
            }
            continue;
        }
        if (key != "push_enabled" && key != "dm_from_friends" &&
            key != "group_mentions" && key != "include_body") {
            throw chat_error("unknown_field");
        }
        if (!it.value().is_boolean()) throw chat_error("invalid_push_preference");
        const bool value = it.value().get<bool>();
        if (key == "push_enabled") patch.push_enabled = value;
        else if (key == "dm_from_friends") patch.dm_from_friends = value;
        else if (key == "group_mentions") patch.group_mentions = value;
        else patch.include_body = value;
    }
    return patch;
}


// Resolves character display names / portrait URLs from game.db on demand.
// Chat.db deliberately stores no names (two independent databases).
struct CharacterDirectory {
    // The viewer's adult flag drives every safe/custom choice: minors get safe
    // names and safe portraits for all players.
    explicit CharacterDirectory(bool viewer_is_adult, int64_t viewer_character_id)
        : viewer_adult(viewer_is_adult), viewer_character(viewer_character_id) {}

    bool viewer_adult = false;
    int64_t viewer_character = 0;
    std::map<int64_t, json> cache;

    const json& get(int64_t id) {
        auto it = cache.find(id);
        if (it != cache.end()) return it->second;
        json entry = {{"display_name", ""}, {"portrait_url", ""}};
        if (id > 0) {
            auto identity = visibility::load_character_identity(id);
            if (identity) {
                visibility::viewer_context viewer;
                viewer.character_id = viewer_character;
                viewer.is_adult = viewer_adult;
                json projected = visibility::project_character_identity(viewer, *identity);
                entry["display_name"] = projected.value("display_name", "");
                entry["portrait_url"] = projected.value("avatar_url", "");
                entry["level"] = projected.value("level", 1);
                entry["archetype"] = projected.value("archetype", json(nullptr));
                entry["sex"] = projected.value("sex", json(nullptr));
            }
        }
        it = cache.emplace(id, std::move(entry)).first;
        return it->second;
    }

    void collect_ids(const std::vector<int64_t>& ids, json& out) {
        for (int64_t id : ids) {
            if (id <= 0) continue;
            out[std::to_string(id)] = get(id);
        }
    }
};

// ── Relationship helpers (fast-path counter) ────────────────────────────────

int64_t relation_count(int64_t character_id) {
    int64_t count = 0;
    ChatDB::instance().db()
        << "SELECT relation_count FROM character_relation_counts WHERE character_id = ?;"
        << character_id >> [&](int64_t v) { count = v; };
    return count;
}

void bump_relation_count(int64_t character_id, int delta) {
    auto& db = ChatDB::instance().db();
    db << "INSERT OR IGNORE INTO character_relation_counts (character_id, relation_count) VALUES (?, 0);"
       << character_id;
    db << "UPDATE character_relation_counts SET relation_count = GREATEST(0, relation_count + ?) WHERE character_id = ?;"
       << delta << character_id;
}

bool are_friends(int64_t a, int64_t b) {
    bool found = false;
    ChatDB::instance().db()
        << "SELECT 1 FROM friends WHERE character_id = ? AND friend_character_id = ? LIMIT 1;"
        << a << b >> [&](int) { found = true; };
    return found;
}

bool is_blocked_either(int64_t a, int64_t b) {
    bool found = false;
    ChatDB::instance().db()
        << "SELECT 1 FROM blocks WHERE (blocker_character_id = ? AND blocked_character_id = ?) "
           "OR (blocker_character_id = ? AND blocked_character_id = ?) LIMIT 1;"
        << a << b << b << a >> [&](int) { found = true; };
    return found;
}

bool is_person_muted(int64_t muter, int64_t muted) {
    bool found = false;
    ChatDB::instance().db()
        << "SELECT 1 FROM character_mutes WHERE character_id = ? AND muted_character_id = ? LIMIT 1;"
        << muter << muted >> [&](int) { found = true; };
    return found;
}

bool character_exists(int64_t id) {
    bool found = false;
    Database::getInstance().gameDB()
        << "SELECT 1 FROM characters WHERE id = ? LIMIT 1;" << id
        >> [&](int) { found = true; };
    return found;
}

int64_t account_for_character(int64_t character_id) {
    int64_t user_id = 0;
    Database::getInstance().gameDB()
        << "SELECT user_id FROM characters WHERE id = ?;" << character_id
        >> [&](int64_t v) { user_id = v; };
    return user_id;
}

// The account's chosen interface / display language. This is also the default
// chat translation target ("the interface language is the display language").
std::string display_language_for_character(int64_t character_id) {
    std::string language = "en";
    Database::getInstance().gameDB()
        << "SELECT COALESCE(u.language, 'en') FROM characters c JOIN users u ON u.id = c.user_id "
           "WHERE c.id = ?;"
        << character_id >> [&](std::string v) { language = v; };
    return language;
}

std::string account_language(int64_t account_id) {
    std::string language = "en";
    if (account_id <= 0) return language;
    Database::getInstance().gameDB()
        << "SELECT COALESCE(language, 'en') FROM users WHERE id = ?;"
        << account_id >> [&](std::string v) { language = v; };
    if (language.empty()) language = "en";
    return language;
}

// Account notifications are account-scoped, so one character with push enabled
// on this device is enough. Missing push_device_character_preferences rows mean
// the documented default (on).
bool account_has_push_enabled_character(int64_t account_id,
                                        const std::string& device_id) {
    if (account_id <= 0) return false;
    std::vector<int64_t> character_ids;
    Database::getInstance().gameDB()
        << "SELECT id FROM characters WHERE user_id = ?;"
        << account_id
        >> [&](int64_t id) { character_ids.push_back(id); };
    if (character_ids.empty()) return false;

    const auto prefs =
        load_push_preference_values_bulk(account_id, device_id);
    for (int64_t character_id : character_ids) {
        const auto it = prefs.find(character_id);
        if (it == prefs.end() || it->second.push_enabled) return true;
    }
    return false;
}

// True unless the character explicitly disabled translation for this source
// language (chat_language_prefs.enabled = 0).
bool language_enabled(int64_t character_id, const std::string& language) {
    if (language.empty()) return true;
    bool disabled = false;
    ChatDB::instance().db()
        << "SELECT 1 FROM chat_language_prefs WHERE character_id = ? AND language = ? "
           "AND enabled = 0 LIMIT 1;"
        << character_id << language >> [&](int) { disabled = true; };
    return !disabled;
}

// Case-insensitive "@DisplayName" check used for group push eligibility.
bool body_mentions(const std::string& body, int64_t character_id) {
    std::string name;
    Database::getInstance().gameDB()
        << "SELECT display_name FROM characters WHERE id = ?;" << character_id
        >> [&](std::string n) { name = n; };
    if (name.empty()) return false;
    return to_lower(body).find(to_lower("@" + name)) != std::string::npos;
}

// ── Row model + serialization ───────────────────────────────────────────────

struct MessageRow {
    std::string id;
    std::string chat_id;
    int64_t seq = 0;
    int64_t author = 0;
    std::string body;
    std::string safe_message_id;
    std::string source_language;
    double source_language_confidence = 0.0;
    std::string gif;
    std::string gif_id;
    std::string reply_to;
    int64_t reply_author = 0;
    std::string reply_excerpt;
    std::string reply_safe_excerpt;
    std::string reply_source_language;
    std::string system_id;
    std::string system_args;
    int64_t created_at = 0;
    int64_t edited_at = 0;
    int64_t deleted_at = 0;
    int64_t version = 1;
    int64_t change_id = 0;
};

const char* k_message_columns =
    "m.id, m.chat_id, m.seq, m.author_character_id, m.body, m.safe_message_id, "
    "m.source_language, m.source_language_confidence, m.gif, m.gif_id, "
    "m.reply_to_message_id, m.reply_author_character_id, m.reply_excerpt, "
    "m.reply_safe_excerpt, m.reply_source_language, m.system_id, m.system_args, "
    "m.created_at, m.edited_at, m.deleted_at, m.version, m.change_id";

auto make_message_reader(std::vector<MessageRow>& out) {
    return [&out](std::string id, std::string chat_id, int64_t seq,
                  std::optional<int64_t> author,
                  std::optional<std::string> body,
                  std::optional<std::string> safe_message_id,
                  std::optional<std::string> source_language,
                  std::optional<double> source_language_confidence,
                  std::optional<std::string> gif,
                  std::optional<std::string> gif_id,
                  std::optional<std::string> reply_to,
                  std::optional<int64_t> reply_author,
                  std::optional<std::string> reply_excerpt,
                  std::optional<std::string> reply_safe_excerpt,
                  std::optional<std::string> reply_source_language,
                  std::optional<std::string> system_id,
                  std::optional<std::string> system_args,
                  int64_t created_at,
                  std::optional<int64_t> edited_at,
                  std::optional<int64_t> deleted_at,
                  int64_t version,
                  int64_t change_id) {
        MessageRow r;
        r.id = std::move(id);
        r.chat_id = std::move(chat_id);
        r.seq = seq;
        r.author = author.value_or(0);
        r.body = body.value_or("");
        r.safe_message_id = safe_message_id.value_or("");
        r.source_language = source_language.value_or("");
        r.source_language_confidence = source_language_confidence.value_or(0.0);
        r.gif = gif.value_or("");
        r.gif_id = gif_id.value_or("");
        r.reply_to = reply_to.value_or("");
        r.reply_author = reply_author.value_or(0);
        r.reply_excerpt = reply_excerpt.value_or("");
        r.reply_safe_excerpt = reply_safe_excerpt.value_or("");
        r.reply_source_language = reply_source_language.value_or("");
        r.system_id = system_id.value_or("");
        r.system_args = system_args.value_or("");
        r.created_at = created_at;
        r.edited_at = edited_at.value_or(0);
        r.deleted_at = deleted_at.value_or(0);
        r.version = version;
        r.change_id = change_id;
        out.push_back(std::move(r));
    };
}

json reactions_for(const std::string& message_id, GameConfigCache* config,
                   bool viewer_is_adult) {
    std::map<std::string, std::vector<int64_t>> by_reaction;
    ChatDB::instance().db()
        << "SELECT emoji, character_id FROM message_reactions WHERE message_id = ? "
           "ORDER BY created_at ASC;"
        << message_id
        >> [&](std::string reaction_id, int64_t cid) {
               by_reaction[reaction_id].push_back(cid);
           };
    json arr = json::array();
    for (auto& [reaction_id, ids] : by_reaction) {
        if (!config) continue;
        auto entry = visibility::find_safe_entry(*config, visibility::safe_catalog_kind::reaction,
                                                 reaction_id);
        if (!entry) continue;
        if (!viewer_is_adult && !entry->value("minor_safe", false)) continue;
        arr.push_back({{"reaction_id", reaction_id},
                       {"emoji", entry->value("emoji", std::string())},
                       {"character_ids", ids}});
    }
    return arr;
}

json translation_for(const std::string& message_id, const std::string& viewer_lang) {
    if (viewer_lang.empty()) return nullptr;
    json result = nullptr;
    // Premium translations are intentionally shared: when one exists for this
    // target language it wins over the baseline library row.
    ChatDB::instance().db()
        << "SELECT body, engine, target_language, detected_source_language, confidence, tier "
           "FROM message_translations WHERE message_id = ? AND target_language = ? "
           "ORDER BY CASE WHEN tier = 'premium' THEN 0 ELSE 1 END, created_at DESC LIMIT 1;"
        << message_id << viewer_lang
        >> [&](std::string body, std::string engine, std::string target,
               std::optional<std::string> detected, std::optional<double> confidence,
               std::string tier) {
               result = {
                   {"body", body},
                   {"engine", engine},
                   {"language", target},
                   {"detected_source_language", detected.value_or("")},
                   {"confidence", confidence.value_or(0.0)},
                   {"tier", tier.empty() ? std::string("baseline") : tier}};
           };
    return result;
}

json message_to_json(const MessageRow& r, CharacterDirectory& dir,
                     const std::string& viewer_lang, GameConfigCache* config,
                     bool viewer_is_adult) {
    // A minor may only receive server-owned safe messages. Custom messages are
    // completely invisible (no placeholder, no unread, no preview).
    const bool is_safe_message = !r.safe_message_id.empty();
    const bool is_system_message = !r.system_id.empty();
    if (!viewer_is_adult && !is_safe_message && !is_system_message) {
        return json(nullptr);
    }

    json m;
    m["id"] = r.id;
    m["chat_id"] = r.chat_id;
    m["seq"] = r.seq;
    m["author_character_id"] = r.author;
    if (is_safe_message && config) {
        m["body"] = visibility::safe_message_body(*config, r.safe_message_id);
        m["safe_message_id"] = r.safe_message_id;
    } else {
        m["body"] = r.body;
        m["safe_message_id"] = nullptr;
    }
    m["source_language"] = is_safe_message ? "" : r.source_language;
    m["source_language_confidence"] = is_safe_message ? 0.0 : r.source_language_confidence;

    json gif = nullptr;
    if (!r.gif_id.empty() && config) {
        auto entry = visibility::find_safe_entry(*config, visibility::safe_catalog_kind::gif,
                                                 r.gif_id);
        if (entry && (viewer_is_adult || entry->value("minor_safe", false))) {
            const std::string asset_url = entry->value("asset_url", std::string());
            gif = {{"id", r.gif_id},
                   {"url", asset_url},
                   {"preview_url", entry->value("preview_url", asset_url)},
                   {"minor_safe", entry->value("minor_safe", false)}};
        }
    }
    m["gif"] = gif;
    m["created_at"] = r.created_at;
    m["edited_at"] = r.edited_at;
    m["deleted"] = r.deleted_at != 0;
    m["version"] = r.version;
    m["change_id"] = r.change_id;
    m["system_id"] = r.system_id;
    m["system_args"] = r.system_args.empty() ? json::object()
                                             : json::parse(r.system_args, nullptr, false);
    if (!r.reply_to.empty()) {
        const std::string excerpt =
            viewer_is_adult ? (!r.reply_excerpt.empty() ? r.reply_excerpt : r.reply_safe_excerpt)
                            : r.reply_safe_excerpt;
        if (!viewer_is_adult && excerpt.empty()) {
            m["reply"] = nullptr;
        } else {
            m["reply"] = {{"message_id", r.reply_to},
                          {"author_character_id", r.reply_author},
                          {"excerpt", excerpt},
                          {"source_language", viewer_is_adult ? r.reply_source_language : ""}};
        }
    } else {
        m["reply"] = nullptr;
    }
    if (r.author > 0) {
        m["author"] = dir.get(r.author);
    } else {
        m["author"] = nullptr;
    }
    m["reactions"] = reactions_for(r.id, config, viewer_is_adult);
    m["translation"] = (viewer_is_adult && !is_safe_message)
                           ? translation_for(r.id, viewer_lang)
                           : json(nullptr);
    return m;
}

// ── Membership / chat helpers ───────────────────────────────────────────────

json membership_row(const std::string& chat_id, const std::string& role,
                    int64_t sticky, int64_t muted, const std::string& notify_level,
                    int64_t last_read_seq, int64_t unread_count,
                    int64_t joined_at, int64_t left_at, int64_t change_id) {
    return {{"chat_id", chat_id},
            {"role", role},
            {"sticky", sticky != 0},
            {"muted", muted != 0},
            {"notify_level", notify_level},
            {"last_read_seq", last_read_seq},
            {"unread_count", unread_count},
            {"joined_at", joined_at},
            {"left_at", left_at},
            {"change_id", change_id}};
}

json chat_row(const std::string& id, const std::string& type,
              const std::optional<std::string>& name,
              const std::optional<int64_t>& owner, const std::optional<std::string>& direct_key,
              int64_t members_can_invite, int64_t created_at,
              const std::optional<int64_t>& name_changed_at,
              const std::optional<int64_t>& archived_at, int64_t last_seq,
              const std::optional<std::string>& source_kind,
              const std::optional<int64_t>& source_id) {
    return {{"id", id},
            {"type", type},
            {"name", name.value_or("")},
            {"owner_character_id", owner.value_or(0)},
            {"direct_key", direct_key.value_or("")},
            {"members_can_invite", members_can_invite != 0},
            {"created_at", created_at},
            {"name_changed_at", name_changed_at.value_or(0)},
            {"archived", archived_at.has_value()},
            {"last_seq", last_seq},
            {"source_kind", source_kind.value_or("")},
            {"source_id", source_id.value_or(0)}};
}

// Barony chat titles come from the barony's viewer-relative identity, never
// from the denormalized chats.name column.
std::string resolve_chat_name(GameConfigCache* config, bool viewer_is_adult,
                              const std::string& type, const std::string& stored_name,
                              int64_t source_id) {
    if (type == "barony" && source_id > 0 && config) {
        visibility::barony_identity barony;
        barony.id = source_id;
        Database::getInstance().gameDB()
            << "SELECT COALESCE(safe_name_id, ''), COALESCE(safe_tag_ids, '[]'), "
               "COALESCE(name, ''), COALESCE(description, ''), accepts_minors "
               "FROM baronies WHERE id = ?;"
            << source_id
            >> [&](std::string safe_name_id, std::string safe_tag_ids, std::string custom_name,
                   std::string description, int accepts_minors) {
                   barony.safe_name_id = std::move(safe_name_id);
                   try {
                       json tags = json::parse(safe_tag_ids);
                       if (tags.is_array()) {
                           for (const auto& tag : tags) {
                               if (tag.is_string()) barony.safe_tag_ids.push_back(tag.get<std::string>());
                           }
                       }
                   } catch (...) {
                   }
                   barony.custom_name = std::move(custom_name);
                   barony.custom_description = std::move(description);
                   barony.accepts_minors = accepts_minors != 0;
               };
        visibility::viewer_context viewer;
        viewer.is_adult = viewer_is_adult;
        std::string name = visibility::barony_display_name(*config, viewer, barony);
        if (!name.empty()) return name;
    }
    if (type == "dukedom" && !viewer_is_adult) return "Dukedom";
    if (type == "barony" && !viewer_is_adult) return "";
    return stored_name;
}

void add_member(const std::string& chat_id, int64_t character_id, const std::string& role,
                int64_t change_id) {
    ChatDB::instance().db()
        << "INSERT INTO chat_members (chat_id, character_id, role, joined_at, left_at, sticky, "
           "muted, notify_level, last_read_seq, unread_count, change_id) "
           "VALUES (?, ?, ?, ?, NULL, 0, 0, 'mentions', 0, 0, ?) "
           "ON CONFLICT(chat_id, character_id) DO UPDATE SET role = excluded.role, left_at = NULL, change_id = excluded.change_id;"
        << chat_id << character_id << role << now_seconds() << change_id;
}

void check_body_limits(const json& cfg, const std::string& type_key, const std::string& body) {
    json limits = cfg.value("limits", json::object());
    json lim = limits.value(type_key, json::object());
    int max_chars = lim.value("max_characters", 512);
    int max_lines = lim.value("max_lines", 20);
    if (static_cast<int>(utf8_length(body)) > max_chars) {
        throw chat_error("message_too_long");
    }
    if (line_count(body) > max_lines) {
        throw chat_error("too_many_lines");
    }
}

std::string limit_key_for_chat(const std::string& type, bool friends) {
    if (type == "wildlands") return "wildlands";
    if (type == "barony") return "barony";
    if (type == "dukedom") return "dukedom";
    if (type == "group") return "group";
    return friends ? "direct_friend" : "direct";
}

struct ChatMeta {
    std::string id;
    std::string type;
    std::string name;
    int64_t owner = 0;
    std::string direct_key;
    int64_t last_seq = 0;
    int64_t source_id = 0;
};

bool load_chat_meta(const std::string& chat_id, ChatMeta& out) {
    bool found = false;
    ChatDB::instance().db()
        << "SELECT id, type, COALESCE(name, ''), COALESCE(owner_character_id, 0), "
           "COALESCE(direct_key, ''), last_seq, COALESCE(source_id, 0) "
           "FROM chats WHERE id = ?;"
        << chat_id
        >> [&](std::string id, std::string type, std::string name, int64_t owner,
               std::string direct_key, int64_t last_seq, int64_t source_id) {
               out.id = std::move(id);
               out.type = std::move(type);
               out.name = std::move(name);
               out.owner = owner;
               out.direct_key = std::move(direct_key);
               out.last_seq = last_seq;
               out.source_id = source_id;
               found = true;
           };
    return found;
}

// ── Account-level push fan-out ───────────────────────────────────────────────
// Eligibility is per character and per device: chat membership/relationship
// checks run once, then each active subscription (device) applies its own
// preferences. A device receives at most one push per account chat message.

struct push_recipient_row {
    int64_t character_id = 0;
    std::string notify_level;
};

struct push_recipient_candidate {
    int64_t character_id = 0;
    int64_t account_id = 0;
    std::string notify_level;
    bool source_language_enabled = false;
    bool is_adult = false;
    bool is_friend = false;
    bool mentions = false;
};

std::vector<push_recipient_candidate> collect_chat_push_candidates(
    const chat_push_event& event, const ChatMeta& meta) {
    std::vector<push_recipient_row> recipients;

    // Chat-mute suppresses all push, including mentions (api/setChatSettings.md).
    ChatDB::instance().db()
        << "SELECT character_id, notify_level FROM chat_members "
           "WHERE chat_id = ? AND character_id != ? AND left_at IS NULL AND muted = 0;"
        << event.chat_id << event.author_character_id
        >> [&](int64_t character_id, std::string notify_level) {
               recipients.push_back({character_id, std::move(notify_level)});
           };

    std::vector<push_recipient_candidate> candidates;
    for (const auto& recipient : recipients) {
        if (recipient.notify_level == "none") continue;
        if (is_blocked_either(event.author_character_id, recipient.character_id)) continue;
        if (is_person_muted(recipient.character_id, event.author_character_id)) continue;

        const bool recipient_is_adult =
            visibility::character_is_adult(recipient.character_id);
        // Custom content is invisible to minors and must never notify them.
        if (event.safe_message_id.empty() && !recipient_is_adult) continue;

        const int64_t account = account_for_character(recipient.character_id);
        if (account <= 0) continue;

        candidates.push_back({
            recipient.character_id,
            account,
            recipient.notify_level,
            language_enabled(recipient.character_id, event.source_language),
            recipient_is_adult,
            meta.type == "direct" &&
                are_friends(event.author_character_id, recipient.character_id),
            !event.body.empty() &&
                body_mentions(event.body, recipient.character_id)
        });
    }
    return candidates;
}

bool candidate_allowed_for_device_prefs(
    const push_recipient_candidate& candidate,
    const push_preference_values& preferences, bool is_direct) {
    if (!preferences.push_enabled) return false;
    if (is_direct) {
        return (preferences.dm_from_friends && candidate.is_friend) ||
               candidate.notify_level == "all";
    }
    return candidate.notify_level == "all" ||
           (preferences.group_mentions && candidate.mentions);
}

std::map<int64_t, std::vector<push_recipient_candidate>>
group_push_recipients_by_account(
    const std::vector<push_recipient_candidate>& candidates) {
    std::map<int64_t, std::vector<push_recipient_candidate>> groups;
    for (const auto& candidate : candidates) {
        groups[candidate.account_id].push_back(candidate);
    }
    return groups;
}

bool push_representative_precedes(const push_recipient_candidate& left,
                                  const push_recipient_candidate& right) {
    if (left.source_language_enabled != right.source_language_enabled) {
        return left.source_language_enabled;
    }
    return left.character_id < right.character_id;
}

const push_recipient_candidate& select_push_representative(
    const std::vector<push_recipient_candidate>& recipients) {
    return *std::min_element(recipients.begin(), recipients.end(),
                             [](const push_recipient_candidate& left,
                                const push_recipient_candidate& right) {
                                 return push_representative_precedes(left, right);
                             });
}

std::vector<push_subscription> load_push_subscriptions_for_account(
    int64_t account_id) {
    std::vector<push_subscription> subscriptions;
    ChatDB::instance().db()
        << "SELECT id, COALESCE(device_id, ''), endpoint, p256dh, auth, "
           "COALESCE(vapid_key_id, '') "
           "FROM push_subscriptions WHERE account_id = ? AND pruned_at IS NULL "
           "ORDER BY id;"
        << account_id
        >> [&](std::string id, std::string device_id, std::string endpoint,
               std::string p256dh, std::string auth, std::string key_id) {
               push_subscription subscription;
               subscription.id = std::move(id);
               subscription.device_id = std::move(device_id);
               subscription.endpoint = std::move(endpoint);
               subscription.p256dh = std::move(p256dh);
               subscription.auth = std::move(auth);
               subscription.vapid_key_id = std::move(key_id);
               subscriptions.push_back(std::move(subscription));
           };
    return subscriptions;
}

std::string resolve_push_title(
    GameConfigCache* config, const ChatMeta& meta,
    const chat_push_event& event,
    const push_recipient_candidate& representative,
    const visibility::character_identity& author_identity,
    TextManager* text_manager) {
    std::string title;
    if (meta.type == "direct") {
        visibility::viewer_context viewer;
        viewer.account_id = representative.account_id;
        viewer.character_id = representative.character_id;
        viewer.is_adult = representative.is_adult;
        const json projected =
            visibility::project_character_identity(viewer, author_identity);
        if (projected.contains("display_name") &&
            projected["display_name"].is_string()) {
            title = projected["display_name"].get<std::string>();
        }
    } else {
        title = resolve_chat_name(config, representative.is_adult, meta.type,
                                  meta.name, meta.source_id);
    }

    if (title.empty() && text_manager) {
        const std::string language =
            display_language_for_character(representative.character_id);
        title = text_manager->get_text(language, "push_title_fallback");
    }
    (void)event;
    return utf8_truncate(title, 64);
}

std::string resolve_push_sender_name(
    const push_recipient_candidate& representative,
    const visibility::character_identity& author_identity) {
    visibility::viewer_context viewer;
    viewer.account_id = representative.account_id;
    viewer.character_id = representative.character_id;
    viewer.is_adult = representative.is_adult;
    const json projected =
        visibility::project_character_identity(viewer, author_identity);
    if (projected.contains("display_name") && projected["display_name"].is_string()) {
        return projected["display_name"].get<std::string>();
    }
    return std::string();
}

void insert_system_message(const std::string& chat_id, const std::string& system_id,
                           const json& system_args) {
    auto& db = ChatDB::instance().db();
    int64_t change_id = ChatDB::instance().allocate_change_id();
    int64_t seq = ChatDB::instance().allocate_seq(chat_id, change_id);
    db << "INSERT INTO messages (id, chat_id, seq, author_character_id, body, source_language, "
          "source_language_confidence, gif, reply_to_message_id, reply_author_character_id, "
          "reply_excerpt, reply_source_language, system_id, system_args, created_at, edited_at, "
          "deleted_at, version, change_id) "
          "VALUES (?, ?, ?, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, ?, ?, ?, NULL, NULL, 1, ?);"
       << generate_id("m_") << chat_id << seq << system_id << system_args.dump() << now_seconds()
       << change_id;
}

}  // namespace

bool parse_push_device_id(const json& body, std::string& device_id,
                          std::string& error) {
    return parse_push_device_id_internal(body, device_id, error);
}

// ── Service ─────────────────────────────────────────────────────────────────

void ChatService::initialize(GameConfigCache* config_cache, TextManager* text_manager) {
    config_ = config_cache;
    text_manager_ = text_manager;
    bool enabled = true;
    std::string sidecar_url = "http://127.0.0.1:8790";
    int timeout_ms = 2000;
    if (config_) {
        const auto translation_handle = config_->getTranslationConfig();
        const json& translation = *translation_handle;
        if (translation.is_object()) {
            enabled = translation.value("enabled", true);
            sidecar_url = translation.value("sidecar_url", sidecar_url);
            timeout_ms = translation.value("request_timeout_ms", timeout_ms);
        }
    }
    baseline_engine_ = std::make_shared<MadladTranslationEngine>(sidecar_url, timeout_ms, enabled);
    llm_engine_ = std::make_shared<StubLlmTranslationEngine>();
    if (config_) {
        const auto push_handle = config_->getPushConfig();
        PushSender::instance().configure(*push_handle);
        PushDispatcher::instance().configure(*push_handle);
    }
}

// Per-account flood control. Limits: 1/s, 30/min, 100/5min. A breach records a
// violation and applies the next escalating timeout (30s→5m→30m→2h→24h→7d).
// Levels decay after the configured decay window.
void ChatService::check_rate_limit(int64_t account_id) {
    if (account_id <= 0) return;
    auto& db = ChatDB::instance().db();
    int64_t now = now_seconds();

    json cfg = chat_cfg(config_);
    json rate = cfg.value("rate_limit", json::object());
    int per_second = rate.value("per_second", 1);
    int per_minute = rate.value("per_minute", 30);
    int per_5_minutes = rate.value("per_5_minutes", 100);
    int decay = rate.value("decay_seconds", 604800);
    std::vector<int64_t> escalation;
    for (const auto& value : rate.value("escalation_seconds", json::array())) {
        if (value.is_number_integer()) escalation.push_back(value.get<int64_t>());
    }

    int64_t until = 0;
    int64_t level = 0;
    db << "SELECT until, level FROM rate_limit_timeouts WHERE account_id = ?;" << account_id
       >> [&](int64_t u, int64_t l) {
              until = u;
              level = l;
          };
    if (until > now) throw chat_error("rate_limited");

    if (level > 0) {
        int64_t last_violation = 0;
        db << "SELECT COALESCE(MAX(created_at), 0) FROM rate_limit_violations "
              "WHERE account_id = ? AND kind = 'violation';"
           << account_id >> [&](int64_t v) { last_violation = v; };
        if (last_violation > 0 && now - last_violation > decay) level = 0;
    }

    db << "DELETE FROM rate_limit_violations WHERE account_id = ? AND kind = 'request' "
          "AND created_at < ?;"
       << account_id << (now - decay);

    int64_t in_second = 0;
    int64_t in_minute = 0;
    int64_t in_5min = 0;
    // "Per second" uses the current integer second (a rolling 1s window with
    // second-resolution timestamps would span two clock seconds and over-count).
    db << "SELECT COUNT(*) FROM rate_limit_violations WHERE account_id = ? AND kind = 'request' "
          "AND created_at >= ?;"
       << account_id << now >> [&](int64_t v) { in_second = v; };
    db << "SELECT COUNT(*) FROM rate_limit_violations WHERE account_id = ? AND kind = 'request' "
          "AND created_at >= ?;"
       << account_id << (now - 60) >> [&](int64_t v) { in_minute = v; };
    db << "SELECT COUNT(*) FROM rate_limit_violations WHERE account_id = ? AND kind = 'request' "
          "AND created_at >= ?;"
       << account_id << (now - 300) >> [&](int64_t v) { in_5min = v; };

    bool breach = in_second >= per_second || in_minute >= per_minute || in_5min >= per_5_minutes;
    if (breach) {
        level += 1;
        size_t index = escalation.empty()
                           ? 0
                           : static_cast<size_t>(std::min<int64_t>(
                                 level - 1, static_cast<int64_t>(escalation.size()) - 1));
        int64_t duration = escalation.empty() ? 30 : escalation[index];
        db << "INSERT INTO rate_limit_violations (account_id, kind, created_at) "
              "VALUES (?, 'violation', ?);"
           << account_id << now;
        db << "INSERT OR REPLACE INTO rate_limit_timeouts (account_id, level, until) "
              "VALUES (?, ?, ?);"
           << account_id << level << (now + duration);
        throw chat_error("rate_limited");
    }
    db << "INSERT INTO rate_limit_violations (account_id, kind, created_at) VALUES (?, 'request', ?);"
       << account_id << now;
}

bool ChatService::is_admin(int64_t account_id) {
    if (!config_) return false;
    const auto admins_handle = config_->getChatAdmins();
    const json& admins = *admins_handle;
    if (!admins.is_object()) return false;
    for (const auto& id : admins.value("account_ids", json::array())) {
        if (id.is_number_integer() && id.get<int64_t>() == account_id) return true;
    }
    return false;
}

bool ChatService::can_view_chat(int64_t character_id, const std::string& chat_id) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta)) return false;
    if (meta.type == "group" && !visibility::character_is_adult(character_id)) return false;
    if (meta.type == "wildlands") return true;
    if (character_is_staff_moderator(character_id)) return true;
    return ChatDB::instance().is_member(chat_id, character_id);
}

std::string ChatService::wildlands_chat_id() {
    std::string id;
    ChatDB::instance().db()
        << "SELECT id FROM chats WHERE type = 'wildlands' LIMIT 1;"
        >> [&](std::string v) { id = v; };
    if (!id.empty()) return id;
    // Lazily create the single global wildlands chat.
    id = generate_id("c_");
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "INSERT INTO chats (id, type, name, name_changed_at, owner_character_id, direct_key, "
           "topic_id, source_kind, source_id, members_can_invite, created_at, archived_at, "
           "last_seq, change_id) VALUES (?, 'wildlands', NULL, NULL, NULL, NULL, NULL, NULL, NULL, "
           "0, ?, NULL, 0, ?);"
        << id << now_seconds() << change_id;
    return id;
}

std::string ChatService::ensure_direct_chat(int64_t a, int64_t b) {
    std::string key = make_direct_key(static_cast<int>(a), static_cast<int>(b));
    std::string id;
    ChatDB::instance().db()
        << "SELECT id FROM chats WHERE type = 'direct' AND direct_key = ? LIMIT 1;" << key
        >> [&](std::string v) { id = v; };
    if (!id.empty()) return id;

    id = generate_id("c_");
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "INSERT INTO chats (id, type, name, name_changed_at, owner_character_id, direct_key, "
           "topic_id, source_kind, source_id, members_can_invite, created_at, archived_at, "
           "last_seq, change_id) VALUES (?, 'direct', NULL, NULL, NULL, ?, NULL, NULL, NULL, 0, ?, "
           "NULL, 0, ?);"
        << id << key << now_seconds() << change_id;
    add_member(id, a, "member", ChatDB::instance().allocate_change_id());
    add_member(id, b, "member", ChatDB::instance().allocate_change_id());
    return id;
}

// ── Core reads ──────────────────────────────────────────────────────────────

json ChatService::get_chats(int64_t character_id) {
    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);

    json chats = json::array();
    json memberships = json::array();
    std::vector<std::string> my_chat_ids;

    const std::string group_filter = dir.viewer_adult ? " " : " AND c.type != 'group' ";
    db << "SELECT c.id, c.type, COALESCE(c.name, ''), COALESCE(c.owner_character_id, 0), "
          "COALESCE(c.direct_key, ''), c.members_can_invite, c.created_at, c.name_changed_at, "
          "c.archived_at, c.last_seq, c.source_kind, c.source_id, cm.role, cm.sticky, cm.muted, "
          "cm.notify_level, cm.last_read_seq, cm.unread_count, cm.joined_at, cm.left_at, cm.change_id "
          "FROM chats c JOIN chat_members cm ON cm.chat_id = c.id "
          "WHERE cm.character_id = ? AND cm.left_at IS NULL AND c.type != 'wildlands'" + group_filter +
          "ORDER BY cm.sticky DESC, c.created_at DESC;"
       << character_id
       >> [&](std::string id, std::string type, std::string name, int64_t owner,
              std::string direct_key, int64_t members_can_invite, int64_t created_at,
              std::optional<int64_t> name_changed_at, std::optional<int64_t> archived_at,
              int64_t last_seq, std::optional<std::string> source_kind,
              std::optional<int64_t> source_id, std::string role, int64_t sticky,
              int64_t muted, std::string notify_level, int64_t last_read_seq,
              int64_t unread_count, int64_t joined_at, std::optional<int64_t> left_at,
              int64_t change_id) {
              my_chat_ids.push_back(id);
              const std::string visible_name = resolve_chat_name(
                  config_, dir.viewer_adult, type, name, source_id.value_or(0));
              chats.push_back(chat_row(id, type, visible_name.empty() ? std::nullopt : std::optional<std::string>(visible_name),
                                       owner > 0 ? std::optional<int64_t>(owner) : std::nullopt,
                                       direct_key.empty() ? std::nullopt : std::optional<std::string>(direct_key),
                                       members_can_invite, created_at, name_changed_at, archived_at,
                                       last_seq, source_kind, source_id));
              memberships.push_back(membership_row(id, role, sticky, muted, notify_level,
                                                   last_read_seq, unread_count, joined_at,
                                                   left_at.value_or(0), change_id));
          };

    // Last message preview per chat.
    json last_messages = json::object();
    for (const auto& chat_id : my_chat_ids) {
        std::vector<MessageRow> rows;
        const std::string safe_filter = dir.viewer_adult
            ? ""
            : " AND (m.safe_message_id IS NOT NULL OR m.system_id IS NOT NULL) ";
        db << std::string("SELECT ") + k_message_columns +
                  " FROM messages m WHERE m.chat_id = ?" + safe_filter +
                  " ORDER BY m.seq DESC LIMIT 1;"
           << chat_id >> make_message_reader(rows);
        if (!rows.empty()) {
            json last = message_to_json(rows.front(), dir, "", config_, dir.viewer_adult);
            if (!last.is_null()) last_messages[chat_id] = std::move(last);
        }
    }

    // Directory for everyone referenced.
    std::vector<int64_t> ids;
    for (const auto& chat : chats) {
        int64_t owner = chat.value("owner_character_id", 0);
        if (owner > 0) ids.push_back(owner);
    }
    json characters = json::object();
    dir.collect_ids(ids, characters);

    json result;
    result["cursor"] = ChatDB::instance().current_change_id();
    result["chats"] = chats;
    result["memberships"] = memberships;
    result["last_messages"] = last_messages;
    result["characters"] = characters;
    result["wildlands_chat_id"] = wildlands_chat_id();
    result["blocked_character_ids"] = json::array();
    result["muted_character_ids"] = json::array();
    result["limits"] = chat_cfg(config_).value("limits", json::object());
    return result;
}

json ChatService::get_messages(int64_t character_id, const std::string& chat_id,
                               int64_t before_seq, int64_t after_seq, int limit,
                               const std::string& viewer_lang) {
    if (!can_view_chat(character_id, chat_id)) {
        throw chat_error("not_a_member");
    }
    if (!ChatDB::instance().is_member(chat_id, character_id) &&
        character_is_staff_moderator(character_id)) {
        staff::record_read_event(staff_context_for_character(character_id),
                                 "read.chat_messages", "chat", chat_id, chat_id);
    }
    if (limit <= 0 || limit > 200) limit = 50;

    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    std::vector<MessageRow> rows;
    const std::string safe_filter = dir.viewer_adult
        ? ""
        : " AND (m.safe_message_id IS NOT NULL OR m.system_id IS NOT NULL) ";

    if (after_seq > 0) {
        db << std::string("SELECT ") + k_message_columns +
                  " FROM messages m WHERE m.chat_id = ? AND m.seq > ?" + safe_filter +
                  " ORDER BY m.seq ASC LIMIT ?;"
           << chat_id << after_seq << limit >> make_message_reader(rows);
    } else {
        int64_t upper = before_seq > 0 ? before_seq : (std::numeric_limits<int64_t>::max)();
        db << std::string("SELECT ") + k_message_columns +
                  " FROM messages m WHERE m.chat_id = ? AND m.seq < ?" + safe_filter +
                  " ORDER BY m.seq DESC LIMIT ?;"
           << chat_id << upper << limit >> make_message_reader(rows);
        std::reverse(rows.begin(), rows.end());
    }

    json messages = json::array();
    for (const auto& r : rows) {
        json message = message_to_json(r, dir, viewer_lang, config_, dir.viewer_adult);
        if (!message.is_null()) messages.push_back(std::move(message));
    }

    json result;
    result["chat_id"] = chat_id;
    result["messages"] = messages;
    result["has_more"] = static_cast<int>(rows.size()) == limit;
    result["characters"] = json::object();
    return result;
}

json ChatService::poll(int64_t character_id, int64_t cursor, const std::string& viewer_lang) {
    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    const int cap = 200;

    json result;
    result["cursor"] = cursor;
    result["has_more"] = false;
    result["chats"] = json::array();
    result["memberships"] = json::array();
    result["members"] = json::array();
    result["messages"] = json::array();
    result["translations"] = json::array();
    result["friend_events"] = json::array();
    result["invites"] = json::array();
    result["bans"] = json::array();

    std::set<int64_t> character_ids;

    // Chats I belong to that changed.
    const std::string group_filter = dir.viewer_adult ? " " : " AND c.type != 'group' ";
    db << "SELECT c.id, c.type, COALESCE(c.name, ''), COALESCE(c.owner_character_id, 0), "
          "COALESCE(c.direct_key, ''), c.members_can_invite, c.created_at, c.name_changed_at, "
          "c.archived_at, c.last_seq, c.source_kind, c.source_id "
          "FROM chats c WHERE c.change_id > ? AND c.type != 'wildlands'" + group_filter +
          "AND EXISTS (SELECT 1 FROM chat_members cm WHERE cm.chat_id = c.id AND cm.character_id = ? AND cm.left_at IS NULL) "
          "ORDER BY c.change_id ASC LIMIT ?;"
       << cursor << character_id << cap
       >> [&](std::string id, std::string type, std::string name, int64_t owner,
              std::string direct_key, int64_t members_can_invite, int64_t created_at,
              std::optional<int64_t> name_changed_at, std::optional<int64_t> archived_at,
              int64_t last_seq, std::optional<std::string> source_kind,
              std::optional<int64_t> source_id) {
              const std::string visible_name = resolve_chat_name(
                  config_, dir.viewer_adult, type, name, source_id.value_or(0));
              result["chats"].push_back(chat_row(
                  id, type, visible_name.empty() ? std::nullopt : std::optional<std::string>(visible_name),
                  owner > 0 ? std::optional<int64_t>(owner) : std::nullopt,
                  direct_key.empty() ? std::nullopt : std::optional<std::string>(direct_key),
                  members_can_invite, created_at, name_changed_at, archived_at, last_seq,
                  source_kind, source_id));
              if (owner > 0) character_ids.insert(owner);
          };

    // My membership rows. Minors never see group membership rows.
    const std::string membership_group_filter = dir.viewer_adult
        ? " "
        : " AND chat_id NOT IN (SELECT id FROM chats WHERE type = 'group') ";
    db << "SELECT chat_id, role, sticky, muted, notify_level, last_read_seq, unread_count, "
          "joined_at, left_at, change_id FROM chat_members "
          "WHERE character_id = ? AND change_id > ?" + membership_group_filter +
          "ORDER BY change_id ASC LIMIT ?;"
       << character_id << cursor << cap
       >> [&](std::string chat_id, std::string role, int64_t sticky, int64_t muted,
              std::string notify_level, int64_t last_read_seq, int64_t unread_count,
              int64_t joined_at, std::optional<int64_t> left_at, int64_t change_id) {
              result["memberships"].push_back(membership_row(chat_id, role, sticky, muted,
                                                             notify_level, last_read_seq,
                                                             unread_count, joined_at,
                                                             left_at.value_or(0), change_id));
          };

    // Other members' rows for chats I'm in.
    const std::string member_group_filter = dir.viewer_adult
        ? " "
        : " AND cm.chat_id NOT IN (SELECT id FROM chats WHERE type = 'group') ";
    db << "SELECT cm.chat_id, cm.character_id, cm.role, cm.sticky, cm.muted, cm.notify_level, "
          "cm.last_read_seq, cm.unread_count, cm.joined_at, cm.left_at, cm.change_id "
          "FROM chat_members cm WHERE cm.change_id > ?" + member_group_filter +
          "AND cm.chat_id IN (SELECT chat_id FROM chat_members WHERE character_id = ? AND left_at IS NULL) "
          "AND cm.character_id != ? ORDER BY cm.change_id ASC LIMIT ?;"
       << cursor << character_id << character_id << cap
       >> [&](std::string chat_id, int64_t cid, std::string role, int64_t sticky, int64_t muted,
              std::string notify_level, int64_t last_read_seq, int64_t unread_count,
              int64_t joined_at, std::optional<int64_t> left_at, int64_t change_id) {
              json row = membership_row(chat_id, role, sticky, muted, notify_level, last_read_seq,
                                        unread_count, joined_at, left_at.value_or(0), change_id);
              row["character_id"] = cid;
              result["members"].push_back(row);
              character_ids.insert(cid);
          };

    // Messages in my chats.
    std::vector<MessageRow> rows;
    const std::string safe_filter = dir.viewer_adult
        ? " "
        : " AND (m.safe_message_id IS NOT NULL OR m.system_id IS NOT NULL) ";
    db << std::string("SELECT ") + k_message_columns +
              " FROM messages m WHERE m.change_id > ? AND m.chat_id != ?" + safe_filter +
              "AND EXISTS (SELECT 1 FROM chat_members cm WHERE cm.chat_id = m.chat_id "
              "AND cm.character_id = ? AND cm.left_at IS NULL) "
              "ORDER BY m.change_id ASC LIMIT ?;"
       << cursor << wildlands_chat_id() << character_id << cap
       >> make_message_reader(rows);

    int64_t max_change = cursor;
    for (const auto& r : rows) {
        if (r.change_id > max_change) max_change = r.change_id;
        json message = message_to_json(r, dir, viewer_lang, config_, dir.viewer_adult);
        if (message.is_null()) continue;
        if (r.author > 0) character_ids.insert(r.author);
        if (r.reply_author > 0) character_ids.insert(r.reply_author);
        result["messages"].push_back(std::move(message));
    }

    // Translations produced for my language since the cursor, in chats I'm in.
    // Minors never receive custom translations (safe messages use server text).
    if (!viewer_lang.empty() && dir.viewer_adult) {
        db << "SELECT t.message_id, t.body, t.engine, t.detected_source_language, t.confidence, "
              "t.change_id, t.tier "
              "FROM message_translations t JOIN messages m ON m.id = t.message_id "
              "WHERE t.change_id > ? AND t.target_language = ? "
              "AND EXISTS (SELECT 1 FROM chat_members cm WHERE cm.chat_id = m.chat_id "
              "AND cm.character_id = ? AND cm.left_at IS NULL) "
              "ORDER BY t.change_id ASC LIMIT ?;"
           << cursor << viewer_lang << character_id << cap
           >> [&](std::string message_id, std::string body, std::string engine,
                  std::optional<std::string> detected, std::optional<double> confidence,
                  int64_t change_id, std::string tier) {
                  result["translations"].push_back(
                      {{"message_id", message_id},
                       {"body", body},
                       {"engine", engine},
                       {"language", viewer_lang},
                       {"detected_source_language", detected.value_or("")},
                       {"confidence", confidence.value_or(0.0)},
                       {"change_id", change_id},
                       {"tier", tier.empty() ? std::string("baseline") : tier}});
                  if (change_id > max_change) max_change = change_id;
              };
    }

    // Friend events (requests/friends/blocks/mutes) touching me.
    db << "SELECT 'request', from_character_id, to_character_id, created_at, change_id "
          "FROM friend_requests WHERE change_id > ? AND (from_character_id = ? OR to_character_id = ?) "
          "UNION ALL SELECT 'friend', character_id, friend_character_id, created_at, change_id "
          "FROM friends WHERE change_id > ? AND (character_id = ? OR friend_character_id = ?) "
          "UNION ALL SELECT 'block', blocker_character_id, blocked_character_id, created_at, change_id "
          "FROM blocks WHERE change_id > ? AND (blocker_character_id = ? OR blocked_character_id = ?) "
          "UNION ALL SELECT 'mute', character_id, muted_character_id, created_at, change_id "
          "FROM character_mutes WHERE change_id > ? AND (character_id = ? OR muted_character_id = ?) "
          "ORDER BY 5 ASC LIMIT ?;"
       << cursor << character_id << character_id
       << cursor << character_id << character_id
       << cursor << character_id << character_id
       << cursor << character_id << character_id << cap
       >> [&](std::string kind, int64_t a, int64_t b, int64_t created_at, int64_t change_id) {
              result["friend_events"].push_back(
                  {{"kind", kind}, {"a", a}, {"b", b}, {"created_at", created_at},
                   {"change_id", change_id}});
              character_ids.insert(a);
              character_ids.insert(b);
              if (change_id > max_change) max_change = change_id;
          };

    // Group invites addressed to me. Minors never receive group invites.
    const std::string invite_filter = dir.viewer_adult
        ? ""
        : " AND chat_id NOT IN (SELECT id FROM chats WHERE type = 'group') ";
    db << "SELECT chat_id, invited_by_character_id, created_at, expires_at, change_id "
          "FROM chat_invites WHERE invited_character_id = ? AND change_id > ?" + invite_filter +
          " ORDER BY change_id ASC LIMIT ?;"
       << character_id << cursor << cap
       >> [&](std::string chat_id, int64_t invited_by, int64_t created_at, int64_t expires_at,
              int64_t change_id) {
              result["invites"].push_back({{"chat_id", chat_id},
                                           {"invited_by_character_id", invited_by},
                                           {"created_at", created_at},
                                           {"expires_at", expires_at},
                                           {"change_id", change_id}});
              character_ids.insert(invited_by);
              if (change_id > max_change) max_change = change_id;
          };

    // Bans affecting me. Group bans are hidden from minors.
    const std::string ban_group_filter = dir.viewer_adult
        ? " "
        : " AND chat_id NOT IN (SELECT id FROM chats WHERE type = 'group') ";
    db << "SELECT chat_id, banned_by_character_id, COALESCE(reason, ''), created_at, change_id "
          "FROM chat_bans WHERE character_id = ? AND change_id > ?" + ban_group_filter +
          "ORDER BY change_id ASC LIMIT ?;"
       << character_id << cursor << cap
       >> [&](std::string chat_id, std::optional<int64_t> banned_by, std::string reason,
              int64_t created_at, int64_t change_id) {
              if (!dir.viewer_adult) {
                  // Ban reasons are custom moderator text; minors receive a
                  // generic server-owned safe reason.
                  reason = config_
                      ? visibility::safe_label(*config_,
                                               visibility::safe_catalog_kind::ban_reason,
                                               "moderator_action")
                      : std::string();
              }
              result["bans"].push_back({{"chat_id", chat_id},
                                        {"banned_by_character_id", banned_by.value_or(0)},
                                        {"reason", reason},
                                        {"created_at", created_at},
                                        {"change_id", change_id}});
              if (banned_by.value_or(0) > 0) character_ids.insert(banned_by.value_or(0));
              if (change_id > max_change) max_change = change_id;
          };

    json characters = json::object();
    for (int64_t id : character_ids) {
        characters[std::to_string(id)] = dir.get(id);
    }
    result["characters"] = characters;
    result["cursor"] = max_change;
    result["has_more"] = static_cast<int>(rows.size()) >= cap;
    return result;
}

json ChatService::poll_wildlands(int64_t character_id, int64_t cursor,
                                 const std::string& viewer_lang) {
    (void)character_id;
    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    const int cap = 200;
    std::string wid = wildlands_chat_id();

    json result;
    result["cursor"] = cursor;
    result["has_more"] = false;
    result["messages"] = json::array();
    result["translations"] = json::array();
    result["characters"] = json::object();

    std::vector<MessageRow> rows;
    const std::string safe_filter = dir.viewer_adult
        ? ""
        : " AND (m.safe_message_id IS NOT NULL OR m.system_id IS NOT NULL) ";
    db << std::string("SELECT ") + k_message_columns +
              " FROM messages m WHERE m.change_id > ? AND m.chat_id = ?" + safe_filter +
              " ORDER BY m.change_id ASC LIMIT ?;"
       << cursor << wid << cap >> make_message_reader(rows);

    std::set<int64_t> character_ids;
    int64_t max_change = cursor;
    for (const auto& r : rows) {
        if (r.change_id > max_change) max_change = r.change_id;
        json message = message_to_json(r, dir, viewer_lang, config_, dir.viewer_adult);
        if (message.is_null()) continue;
        if (r.author > 0) character_ids.insert(r.author);
        if (r.reply_author > 0) character_ids.insert(r.reply_author);
        result["messages"].push_back(std::move(message));
    }
    if (!viewer_lang.empty() && dir.viewer_adult) {
        db << "SELECT t.message_id, t.body, t.engine, t.detected_source_language, t.confidence, "
              "t.change_id, t.tier "
              "FROM message_translations t JOIN messages m ON m.id = t.message_id "
              "WHERE t.change_id > ? AND t.target_language = ? AND m.chat_id = ? "
              "ORDER BY t.change_id ASC LIMIT ?;"
           << cursor << viewer_lang << wid << cap
           >> [&](std::string message_id, std::string body, std::string engine,
                  std::optional<std::string> detected, std::optional<double> confidence,
                  int64_t change_id, std::string tier) {
                  result["translations"].push_back(
                      {{"message_id", message_id},
                       {"body", body},
                       {"engine", engine},
                       {"language", viewer_lang},
                       {"detected_source_language", detected.value_or("")},
                       {"confidence", confidence.value_or(0.0)},
                       {"change_id", change_id},
                       {"tier", tier.empty() ? std::string("baseline") : tier}});
                  if (change_id > max_change) max_change = change_id;
              };
    }
    json characters = json::object();
    for (int64_t id : character_ids) characters[std::to_string(id)] = dir.get(id);
    result["characters"] = characters;
    result["cursor"] = max_change;
    result["has_more"] = static_cast<int>(rows.size()) >= cap;
    return result;
}

namespace {
// Bump unread counters for a new message. Fast path: when the author has no
// block/mute relationships at all, a single bulk UPDATE (excluding self and
// chat-muted members) is provably correct. Otherwise check each recipient.
void apply_unread(const std::string& chat_id, int64_t author, int64_t change_id,
                  bool message_is_safe) {
    auto& db = ChatDB::instance().db();
    if (message_is_safe && relation_count(author) == 0) {
        db << "UPDATE chat_members SET unread_count = unread_count + 1, change_id = ? "
              "WHERE chat_id = ? AND character_id != ? AND left_at IS NULL AND muted = 0;"
           << change_id << chat_id << author;
        return;
    }
    std::vector<int64_t> members;
    db << "SELECT character_id FROM chat_members WHERE chat_id = ? AND character_id != ? "
          "AND left_at IS NULL AND muted = 0;"
       << chat_id << author >> [&](int64_t cid) { members.push_back(cid); };
    for (int64_t cid : members) {
        // A custom message is invisible to minors, so it must never create an
        // unread badge for them.
        if (!message_is_safe && !visibility::character_is_adult(cid)) continue;
        if (is_blocked_either(cid, author)) continue;
        if (is_person_muted(cid, author)) continue;
        db << "UPDATE chat_members SET unread_count = unread_count + 1, change_id = ? "
              "WHERE chat_id = ? AND character_id = ?;"
           << change_id << chat_id << cid;
    }
}

void log_moderation(int64_t actor, const std::string& action, const std::string& chat_id,
                    int64_t target, const json& payload) {
    ChatDB::instance().db()
        << "INSERT INTO moderation_log (created_at, actor_character_id, action, chat_id, "
           "target_character_id, payload) VALUES (?, ?, ?, ?, ?, ?);"
        << now_seconds() << actor << action
        << (chat_id.empty() ? std::optional<std::string>(std::nullopt)
                            : std::optional<std::string>(chat_id))
        << (target > 0 ? std::optional<int64_t>(target) : std::optional<int64_t>(std::nullopt))
        << payload.dump();
}

staff::staff_context staff_context_for_character(int64_t character_id) {
    int64_t account_id = 0;
    if (!staff::character_account_id(character_id, account_id)) return staff::staff_context{};
    return staff::StaffStore::instance().load_context(account_id);
}

bool character_is_staff_moderator(int64_t character_id) {
    return staff::staff_can_moderate_chat(staff_context_for_character(character_id));
}

bool character_is_social_restricted(int64_t character_id) {
    return staff::character_is_social_restricted(character_id);
}

void require_socially_allowed(int64_t character_id) {
    if (character_is_social_restricted(character_id)) throw chat_error("social_restricted");
}

std::string chat_label(const std::string& chat_id) {
    auto& db = ChatDB::instance().db();
    std::string label;
    db << "SELECT COALESCE(name, type) FROM chats WHERE id = ?;" << chat_id >> label;
    return label;
}

std::string character_safe_name(int64_t character_id) {
    auto& db = Database::getInstance().gameDB();
    std::string name;
    db << "SELECT safe_display_name FROM characters WHERE id = ?;" << character_id >> name;
    return name;
}

void notify_chat_moderation(int64_t target_character_id, const std::string& text_id,
                            const std::string& chat_id, const std::string& action_id) {
    if (target_character_id <= 0) return;
    staff::notify_character(target_character_id, "moderation_action", text_id,
                            {{"character_name", character_safe_name(target_character_id)},
                             {"chat_name", chat_label(chat_id)}},
                            "#/activity/chat/" + chat_id, action_id);
}
}  // namespace

json ChatService::send_message(int64_t character_id, const std::string& chat_id,
                               const std::string& safe_message_id, const std::string& body,
                               const std::string& gif_id,
                               const std::string& reply_to_message_id,
                               const std::string& client_id,
                               const std::string& sender_language) {
    (void)client_id;
    require_socially_allowed(character_id);
    auto& db = ChatDB::instance().db();
    const bool author_is_adult = visibility::character_is_adult(character_id);

    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta)) throw chat_error("chat_not_found");
    bool wildlands = meta.type == "wildlands";
    if (!wildlands && !ChatDB::instance().is_member(chat_id, character_id)) {
        throw chat_error("not_a_member");
    }
    if (meta.type == "group" && !author_is_adult) throw chat_error("group_adults_only");
    bool banned = false;
    db << "SELECT 1 FROM chat_bans WHERE chat_id = ? AND character_id = ? LIMIT 1;"
       << chat_id << character_id >> [&](int) { banned = true; };
    if (banned) throw chat_error("banned_from_chat");

    const bool has_safe_message = !safe_message_id.empty();
    if (has_safe_message) {
        auto entry = config_
            ? visibility::find_safe_entry(*config_, visibility::safe_catalog_kind::message,
                                          safe_message_id)
            : std::nullopt;
        if (!entry) throw chat_error("invalid_safe_message");
        if (entry->contains("contexts") && (*entry)["contexts"].is_array()) {
            bool context_ok = false;
            for (const auto& context : (*entry)["contexts"]) {
                if (context.is_string() && context.get<std::string>() == meta.type) {
                    context_ok = true;
                    break;
                }
            }
            if (!context_ok) throw chat_error("invalid_safe_message_context");
        }
        if (!author_is_adult && !body.empty()) throw chat_error("minor_custom_content_forbidden");
    } else if (!author_is_adult) {
        // Minors may only author server-owned safe content.
        throw chat_error("minor_custom_content_forbidden");
    }

    if (!gif_id.empty()) {
        if (!config_ || !visibility::is_valid_safe_id(
                            *config_, visibility::safe_catalog_kind::gif, gif_id)) {
            throw chat_error("invalid_gif");
        }
        if (!author_is_adult && !visibility::is_minor_safe(
                                    *config_, visibility::safe_catalog_kind::gif, gif_id)) {
            throw chat_error("gif_not_minor_safe");
        }
    }
    if (has_safe_message && gif_id.empty() && body.empty()) {
        // Safe text is valid on its own; this branch only documents intent.
    }
    if (!has_safe_message && body.empty() && gif_id.empty()) throw chat_error("empty_message");

    bool friends = false;
    if (meta.type == "direct") {
        int64_t other = 0;
        db << "SELECT character_id FROM chat_members WHERE chat_id = ? AND character_id != ? LIMIT 1;"
           << chat_id << character_id >> [&](int64_t v) { other = v; };
        if (other > 0) {
            if (is_blocked_either(character_id, other)) throw chat_error("blocked");
            friends = are_friends(character_id, other);
        }
    }
    if (!has_safe_message) {
        check_body_limits(chat_cfg(config_), limit_key_for_chat(meta.type, friends), body);
    }
    check_rate_limit(account_for_character(character_id));

    // Detect the source language for custom text only. Safe messages are
    // server-owned strings and never enter the translation pipeline.
    std::string source_language;
    double source_confidence = 0.0;
    if (!has_safe_message && baseline_engine_ && baseline_engine_->available() && !body.empty()) {
        auto detected = baseline_engine_->detect(body);
        if (detected) {
            source_language = detected->first;
            source_confidence = detected->second;
        }
    }
    if (!has_safe_message && source_language.empty()) source_language = sender_language;

    int64_t reply_author = 0;
    std::string reply_excerpt;
    std::string reply_safe_excerpt;
    std::string reply_src;
    if (!reply_to_message_id.empty()) {
        std::string parent_safe_id;
        db << "SELECT COALESCE(author_character_id, 0), COALESCE(body, ''), "
              "COALESCE(safe_message_id, ''), COALESCE(source_language, '') "
              "FROM messages WHERE id = ? AND chat_id = ?;"
           << reply_to_message_id << chat_id
           >> [&](int64_t a, std::string b, std::string safe_id, std::string s) {
                  reply_author = a;
                  reply_excerpt = b;
                  parent_safe_id = safe_id;
                  reply_src = s;
              };
        if (!author_is_adult && parent_safe_id.empty()) {
            throw chat_error("message_not_visible");
        }
        if (!parent_safe_id.empty() && config_) {
            reply_safe_excerpt = visibility::safe_message_body(*config_, parent_safe_id);
        }
        if (utf8_length(reply_excerpt) > 120) {
            reply_excerpt = reply_excerpt.substr(0, 120);
        }
        if (utf8_length(reply_safe_excerpt) > 120) {
            reply_safe_excerpt = reply_safe_excerpt.substr(0, 120);
        }
    }

    int64_t change_id = ChatDB::instance().allocate_change_id();
    int64_t seq = ChatDB::instance().allocate_seq(chat_id, change_id);
    const int64_t created_at = now_seconds();
    std::string id = generate_id("m_");
    db << "INSERT INTO messages (id, chat_id, seq, author_character_id, body, safe_message_id, "
          "source_language, source_language_confidence, gif, gif_id, reply_to_message_id, "
          "reply_author_character_id, reply_excerpt, reply_safe_excerpt, reply_source_language, "
          "system_id, system_args, created_at, edited_at, deleted_at, version, change_id) "
          "VALUES (?, ?, ?, ?, ?, ?, ?, ?, NULL, ?, ?, ?, ?, ?, ?, NULL, NULL, ?, NULL, NULL, 1, ?);"
       << id << chat_id << seq << character_id
       << (has_safe_message ? std::optional<std::string>() :
                              (body.empty() ? std::optional<std::string>()
                                            : std::optional<std::string>(body)))
       << (has_safe_message ? std::optional<std::string>(safe_message_id)
                            : std::optional<std::string>())
       << (source_language.empty() ? std::optional<std::string>()
                                    : std::optional<std::string>(source_language))
       << (source_language.empty() ? std::optional<double>() : std::optional<double>(source_confidence))
       << (gif_id.empty() ? std::optional<std::string>() : std::optional<std::string>(gif_id))
       << (reply_to_message_id.empty() ? std::optional<std::string>()
                                        : std::optional<std::string>(reply_to_message_id))
       << (reply_author > 0 ? std::optional<int64_t>(reply_author) : std::optional<int64_t>())
       << (reply_excerpt.empty() ? std::optional<std::string>()
                                  : std::optional<std::string>(reply_excerpt))
       << (reply_safe_excerpt.empty() ? std::optional<std::string>()
                                      : std::optional<std::string>(reply_safe_excerpt))
       << (reply_src.empty() ? std::optional<std::string>()
                              : std::optional<std::string>(reply_src))
       << created_at << change_id;

    const std::string push_body = has_safe_message && config_
        ? visibility::safe_message_body(*config_, safe_message_id)
        : body;
    apply_unread(chat_id, character_id, change_id, has_safe_message);
    enqueue_push(chat_id, character_id, id, 1, seq, created_at * 1000, push_body,
                 source_language, safe_message_id);

    // Monthly-pass authors fan out immediately to the languages of the people
    // actually in the room. The premium queue is not started in Phase 1, so
    // this branch stays inert until the Phase 2 LLM engine exists.
    if (!has_safe_message && !source_language.empty() &&
        PremiumTranslationQueue::instance().available() && premium_engine_available()) {
        const monthly_pass::status pass = monthly_pass::get_status(
            Database::getInstance().gameDB(), character_id, now_seconds());
        if (pass.active) {
            db << "UPDATE messages SET llm_translation_eligible = TRUE WHERE id = ?;" << id;
            translation_job job;
            job.message_id = id;
            job.chat_id = chat_id;
            job.text = body;
            job.source_language = source_language;
            job.message_version = 1;
            job.message_created_at = created_at;
            job.tier = translation_tier::premium;
            job.target_languages = translation_targets(chat_id, character_id, source_language);
            if (!job.target_languages.empty()) {
                PremiumTranslationQueue::instance().enqueue(std::move(job));
            }
        }
    }

    MessageRow r;
    r.id = id;
    r.chat_id = chat_id;
    r.seq = seq;
    r.author = character_id;
    r.body = has_safe_message ? "" : body;
    r.safe_message_id = safe_message_id;
    r.source_language = source_language;
    r.source_language_confidence = source_confidence;
    r.gif_id = gif_id;
    r.reply_to = reply_to_message_id;
    r.reply_author = reply_author;
    r.reply_excerpt = reply_excerpt;
    r.reply_safe_excerpt = reply_safe_excerpt;
    r.reply_source_language = reply_src;
    r.created_at = created_at;
    r.version = 1;
    r.change_id = change_id;
    CharacterDirectory dir(author_is_adult, character_id);
    json result = message_to_json(r, dir, "", config_, dir.viewer_adult);
    return result.is_null() ? json::object() : result;
}

json ChatService::edit_message(int64_t character_id, const std::string& message_id,
                               const std::string& safe_message_id, const std::string& body,
                               const std::string& gif_id) {
    auto& db = ChatDB::instance().db();
    const bool author_is_adult = visibility::character_is_adult(character_id);
    std::string chat_id;
    int64_t author = 0;
    int64_t version = 0;
    db << "SELECT chat_id, COALESCE(author_character_id, 0), version FROM messages WHERE id = ?;"
       << message_id >> [&](std::string c, int64_t a, int64_t v) {
              chat_id = c;
              author = a;
              version = v;
          };
    if (chat_id.empty()) throw chat_error("message_not_found");
    if (author != character_id) throw chat_error("not_author");
    bool banned = false;
    db << "SELECT 1 FROM chat_bans WHERE chat_id = ? AND character_id = ? LIMIT 1;"
       << chat_id << character_id >> [&](int) { banned = true; };
    if (banned) throw chat_error("banned_from_chat");

    ChatMeta meta;
    load_chat_meta(chat_id, meta);
    if (meta.type == "group" && !author_is_adult) throw chat_error("group_adults_only");
    const bool has_safe_message = !safe_message_id.empty();
    if (has_safe_message) {
        auto entry = config_
            ? visibility::find_safe_entry(*config_, visibility::safe_catalog_kind::message,
                                          safe_message_id)
            : std::nullopt;
        if (!entry) throw chat_error("invalid_safe_message");
        if (entry->contains("contexts") && (*entry)["contexts"].is_array()) {
            bool context_ok = false;
            for (const auto& context : (*entry)["contexts"]) {
                if (context.is_string() && context.get<std::string>() == meta.type) {
                    context_ok = true;
                    break;
                }
            }
            if (!context_ok) throw chat_error("invalid_safe_message_context");
        }
        if (!author_is_adult && !body.empty()) throw chat_error("minor_custom_content_forbidden");
    } else if (!author_is_adult) {
        throw chat_error("minor_custom_content_forbidden");
    }
    if (!gif_id.empty()) {
        if (!config_ || !visibility::is_valid_safe_id(
                            *config_, visibility::safe_catalog_kind::gif, gif_id)) {
            throw chat_error("invalid_gif");
        }
        if (!author_is_adult && !visibility::is_minor_safe(
                                    *config_, visibility::safe_catalog_kind::gif, gif_id)) {
            throw chat_error("gif_not_minor_safe");
        }
    }
    if (!has_safe_message && body.empty() && gif_id.empty()) throw chat_error("empty_message");
    bool friends = false;
    if (meta.type == "direct") {
        int64_t other = 0;
        db << "SELECT character_id FROM chat_members WHERE chat_id = ? AND character_id != ? LIMIT 1;"
           << chat_id << character_id >> [&](int64_t v) { other = v; };
        if (other > 0) friends = are_friends(character_id, other);
    }
    if (!has_safe_message) {
        check_body_limits(chat_cfg(config_), limit_key_for_chat(meta.type, friends), body);
    }

    int64_t new_version = version + 1;
    db << "INSERT OR REPLACE INTO message_versions (message_id, version, body, safe_message_id, "
          "gif_id, editor_character_id, edited_at) VALUES (?, ?, ?, ?, ?, ?, ?);"
       << message_id << new_version
       << (has_safe_message ? std::optional<std::string>()
                            : (body.empty() ? std::optional<std::string>()
                                            : std::optional<std::string>(body)))
       << (has_safe_message ? std::optional<std::string>(safe_message_id)
                            : std::optional<std::string>())
       << (gif_id.empty() ? std::optional<std::string>() : std::optional<std::string>(gif_id))
       << character_id << now_seconds();
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE messages SET body = ?, safe_message_id = ?, gif_id = ?, version = ?, "
          "edited_at = ?, change_id = ? WHERE id = ?;"
       << (has_safe_message ? std::optional<std::string>()
                            : (body.empty() ? std::optional<std::string>()
                                            : std::optional<std::string>(body)))
       << (has_safe_message ? std::optional<std::string>(safe_message_id)
                            : std::optional<std::string>())
       << (gif_id.empty() ? std::optional<std::string>() : std::optional<std::string>(gif_id))
       << new_version << now_seconds() << change_id << message_id;
    // Edits invalidate stored translations.
    db << "DELETE FROM message_translations WHERE message_id = ?;" << message_id;

    json result;
    result["id"] = message_id;
    result["version"] = new_version;
    result["change_id"] = change_id;
    return result;
}

json ChatService::delete_message(int64_t character_id, const std::string& message_id) {
    auto& db = ChatDB::instance().db();
    std::string chat_id;
    int64_t author = 0;
    std::string body;
    std::string safe_message_id;
    std::string gif_id;
    int64_t prior_deleted_at = 0;
    db << "SELECT chat_id, COALESCE(author_character_id, 0), COALESCE(body, ''), "
          "COALESCE(safe_message_id, ''), COALESCE(gif_id, ''), COALESCE(deleted_at, 0) "
          "FROM messages WHERE id = ?;"
       << message_id >> [&](std::string c, int64_t a, std::string b, std::string safe,
                            std::string gif, int64_t deleted_at) {
              chat_id = c;
              author = a;
              body = b;
              safe_message_id = safe;
              gif_id = gif;
              prior_deleted_at = deleted_at;
          };
    if (chat_id.empty()) throw chat_error("message_not_found");
    bool privileged = false;
    if (author != character_id) {
        std::string role = ChatDB::instance().member_role(chat_id, character_id);
        privileged = (role == "owner" || role == "moderator") ||
                     character_is_staff_moderator(character_id);
        if (!privileged) throw chat_error("not_author");
    }
    const json before = {{"message_id", message_id},
                         {"chat_id", chat_id},
                         {"body", body},
                         {"safe_message_id", safe_message_id},
                         {"gif_id", gif_id},
                         {"deleted_at", prior_deleted_at}};
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE messages SET deleted_at = ?, body = NULL, change_id = ? WHERE id = ?;"
       << now_seconds() << change_id << message_id;
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    const std::string action_id =
        staff::record_scoped_chat_action(character_id, actor_account, "chat.delete_message",
                                         chat_id, author, before,
                                         {{"deleted_at", now_seconds()}}, before, std::string());
    notify_chat_moderation(author, "ui_notification_message_deleted", chat_id, action_id);
    json result;
    result["id"] = message_id;
    result["change_id"] = change_id;
    return result;
}

json ChatService::mark_read(int64_t character_id, const std::string& chat_id, int64_t seq) {
    if (!ChatDB::instance().is_member(chat_id, character_id)) {
        // Wildlands is implicitly readable; other chats require membership.
        ChatMeta meta;
        if (!load_chat_meta(chat_id, meta) || meta.type != "wildlands") {
            throw chat_error("not_a_member");
        }
    }
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "UPDATE chat_members SET last_read_seq = GREATEST(last_read_seq, ?), unread_count = 0, "
           "change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << seq << change_id << chat_id << character_id;
    json result;
    result["chat_id"] = chat_id;
    result["last_read_seq"] = seq;
    result["unread_count"] = 0;
    return result;
}

json ChatService::set_settings(int64_t character_id, const std::string& chat_id, const json& body) {
    if (!ChatDB::instance().is_member(chat_id, character_id)) throw chat_error("not_a_member");
    auto& db = ChatDB::instance().db();
    int64_t change_id = ChatDB::instance().allocate_change_id();
    if (body.contains("sticky")) {
        const bool sticky =
            json_helpers::json_field_or_default<bool>(body, "sticky", false);
        db << "UPDATE chat_members SET sticky = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
           << (sticky ? 1 : 0) << change_id << chat_id << character_id;
    }
    if (body.contains("muted")) {
        const bool muted =
            json_helpers::json_field_or_default<bool>(body, "muted", false);
        db << "UPDATE chat_members SET muted = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
           << (muted ? 1 : 0) << change_id << chat_id << character_id;
    }
    if (body.contains("notify_level")) {
        const std::string level =
            json_helpers::json_string_or_empty(body, "notify_level");
        if (level != "all" && level != "mentions" && level != "none") {
            throw chat_error("invalid_notify_level");
        }
        db << "UPDATE chat_members SET notify_level = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
           << level << change_id << chat_id << character_id;
    }
    json result;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::open_direct_chat(int64_t character_id, int64_t target_character_id) {
    require_socially_allowed(character_id);
    if (target_character_id == character_id) throw chat_error("cannot_dm_self");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    if (is_blocked_either(character_id, target_character_id)) throw chat_error("blocked");
    std::string chat_id = ensure_direct_chat(character_id, target_character_id);

    auto& db = ChatDB::instance().db();
    ChatMeta meta;
    load_chat_meta(chat_id, meta);
    json result;
    result["chat_id"] = chat_id;
    result["chat"] = chat_row(chat_id, "direct", std::nullopt, std::nullopt,
                              make_direct_key(static_cast<int>(character_id),
                                              static_cast<int>(target_character_id)),
                              false, 0, std::nullopt, std::nullopt, meta.last_seq, std::nullopt,
                              std::nullopt);
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    result["target"] = dir.get(target_character_id);
    return result;
}

json ChatService::search_characters(int64_t character_id, const std::string& query) {
    json out = json::array();
    if (query.empty()) return out;
    const bool viewer_is_adult = visibility::character_is_adult(character_id);
    const std::string like = "%" + query + "%";
    std::vector<int64_t> ids;
    auto& gdb = Database::getInstance().gameDB();
    if (viewer_is_adult) {
        gdb << "SELECT id FROM characters WHERE (display_name ILIKE ? OR safe_display_name ILIKE ?) "
               "AND id != ? LIMIT 20;"
            << like << like << character_id >> [&](int64_t id) { ids.push_back(id); };
    } else {
        gdb << "SELECT id FROM characters WHERE safe_display_name ILIKE ? AND id != ? LIMIT 20;"
            << like << character_id >> [&](int64_t id) { ids.push_back(id); };
    }
    visibility::viewer_context viewer;
    viewer.character_id = character_id;
    viewer.is_adult = viewer_is_adult;
    for (int64_t id : ids) {
        auto identity = visibility::load_character_identity(id);
        if (!identity) continue;
        json projected = visibility::project_character_identity(viewer, *identity);
        json e = {{"character_id", id},
                  {"display_name", projected.value("display_name", "")},
                  {"portrait_url", projected.value("avatar_url", "")},
                  {"is_friend", are_friends(character_id, id)},
                  {"is_blocked", is_blocked_either(character_id, id)}};
        out.push_back(std::move(e));
    }
    return out;
}

// ── Translation ─────────────────────────────────────────────────────────────

bool ChatService::baseline_available() const {
    return baseline_engine_ && baseline_engine_->available();
}

bool ChatService::premium_engine_available() const {
    return llm_engine_ && llm_engine_->available();
}

std::vector<translation_result> ChatService::translate_baseline_batch(
    const std::vector<translation_request>& requests) {
    if (!baseline_available()) return {};
    return baseline_engine_->translate_batch(requests);
}

std::optional<fanout_translation_result> ChatService::translate_premium_fanout(
    const fanout_translation_request& request) {
    if (!premium_engine_available()) return std::nullopt;
    return llm_engine_->translate_fanout(request);
}

bool ChatService::message_version_matches(const std::string& message_id,
                                          int64_t expected_version) const {
    if (message_id.empty() || expected_version <= 0) return false;
    int64_t version = 0;
    bool found = false;
    ChatDB::instance().db()
        << "SELECT version FROM messages WHERE id = ?;" << message_id
        >> [&](int64_t v) {
               version = v;
               found = true;
           };
    return found && version == expected_version;
}

translation_tier ChatService::translation_tier_for_viewer(int64_t character_id,
                                                          int64_t now) const {
    if (character_id <= 0) return translation_tier::baseline;
    const monthly_pass::status pass =
        monthly_pass::get_status(Database::getInstance().gameDB(), character_id, now);
    return pass.active ? translation_tier::premium : translation_tier::baseline;
}

bool ChatService::enqueue_translation(const translation_job& job) {
    if (job.message_id.empty() || job.target_language.empty() || job.text.empty()) return false;
    if (job.message_version <= 0) return false;
    if (job.tier == translation_tier::premium &&
        PremiumTranslationQueue::instance().available() && premium_engine_available()) {
        return PremiumTranslationQueue::instance().enqueue(job);
    }
    translation_job baseline_job = job;
    baseline_job.tier = translation_tier::baseline;
    baseline_job.target_languages.clear();
    return BaselineTranslationQueue::instance().enqueue(std::move(baseline_job));
}

bool ChatService::store_translation(const translation_job& job,
                                    const translation_result& result) {
    if (!result.ok || result.translated_text.empty()) return false;
    // A queued translation for an older message version must never resurrect the
    // pre-edit text after edit_message deleted the translation rows. The insert
    // re-checks the version in the same statement so an edit racing this write
    // cannot slip between the check and the insert.
    if (!message_version_matches(job.message_id, job.message_version)) return false;

    const bool premium = job.tier == translation_tier::premium;
    const std::string engine =
        premium ? std::string("llm")
                : (baseline_engine_ ? baseline_engine_->name() : std::string("unknown"));
    const std::string model_version =
        premium ? std::string("llm")
                : (baseline_engine_ ? baseline_engine_->model_version() : std::string("unknown"));

    int64_t change_id = ChatDB::instance().allocate_change_id();
    bool stored = false;
    ChatDB::instance().db()
        << "INSERT INTO message_translations (message_id, target_language, engine, "
           "model_version, body, detected_source_language, confidence, created_at, change_id, tier) "
           "SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ? "
           "WHERE EXISTS (SELECT 1 FROM messages WHERE id = ? AND version = ?) "
           "ON CONFLICT (message_id, target_language, engine, model_version) DO UPDATE SET "
           "body = EXCLUDED.body, detected_source_language = EXCLUDED.detected_source_language, "
           "confidence = EXCLUDED.confidence, created_at = EXCLUDED.created_at, "
           "change_id = EXCLUDED.change_id, tier = EXCLUDED.tier "
           "RETURNING message_id;"
        << job.message_id << job.target_language << engine << model_version
        << result.translated_text
        << (result.detected_source_language.empty()
                ? std::optional<std::string>()
                : std::optional<std::string>(result.detected_source_language))
        << result.confidence << now_seconds() << change_id
        << (premium ? std::string("premium") : std::string("baseline"))
        << job.message_id << job.message_version
        >> [&](std::string) { stored = true; };
    return stored;
}

std::vector<std::string> ChatService::translation_targets(
    const std::string& chat_id, int64_t author_character_id,
    const std::string& source_language) {
    std::vector<std::string> targets;
    if (chat_id.empty() || author_character_id <= 0) return targets;

    auto& chat_db = ChatDB::instance().db();
    std::set<int64_t> blocked;
    chat_db << "SELECT blocker_character_id, blocked_character_id FROM blocks "
               "WHERE blocker_character_id = ? OR blocked_character_id = ?;"
            << author_character_id << author_character_id
            >> [&](int64_t blocker, int64_t blocked_character) {
                   if (blocker != author_character_id) blocked.insert(blocker);
                   if (blocked_character != author_character_id) blocked.insert(blocked_character);
               };

    std::vector<int64_t> members;
    chat_db << "SELECT character_id FROM chat_members "
               "WHERE chat_id = ? AND left_at IS NULL AND character_id != ?;"
            << chat_id << author_character_id
            >> [&](int64_t cid) {
                   if (blocked.find(cid) == blocked.end()) members.push_back(cid);
               };
    if (members.empty()) return targets;

    // One cross-database lookup for every member (no per-member game-DB query).
    std::string sql =
        "SELECT c.id, COALESCE(u.language, 'en'), u.adult "
        "FROM characters c JOIN users u ON u.id = c.user_id WHERE c.id IN (";
    for (std::size_t i = 0; i < members.size(); ++i) {
        if (i) sql += ",";
        sql += "?";
    }
    sql += ");";

    std::map<std::string, int> counts;
    auto stmt = Database::getInstance().gameDB() << sql;
    for (int64_t id : members) stmt << id;
    stmt >> [&](int64_t cid, std::string language, bool adult) {
        (void)cid;
        if (!adult) return;
        if (language.empty() || language == source_language) return;
        counts[language] += 1;
    };

    int max_targets = 8;
    if (config_) {
        const auto translation_handle = config_->getTranslationConfig();
        const json& translation = *translation_handle;
        if (translation.is_object() && translation.contains("premium") &&
            translation["premium"].is_object()) {
            max_targets = translation["premium"].value("max_target_languages", max_targets);
        }
    }
    if (max_targets < 0) max_targets = 0;

    std::vector<std::pair<std::string, int>> ordered(counts.begin(), counts.end());
    std::sort(ordered.begin(), ordered.end(),
              [](const auto& a, const auto& b) {
                  if (a.second != b.second) return a.second > b.second;
                  return a.first < b.first;
              });
    const std::size_t limit =
        std::min<std::size_t>(ordered.size(), static_cast<std::size_t>(max_targets));
    targets.reserve(limit);
    for (std::size_t i = 0; i < limit; ++i) targets.push_back(ordered[i].first);
    return targets;
}

json ChatService::request_translations(int64_t character_id,
                                       const std::vector<std::string>& message_ids,
                                       const std::string& viewer_lang) {
    auto& db = ChatDB::instance().db();
    // The interface language is the display language; default to the account's
    // when the client did not send one.
    std::string display_language =
        viewer_lang.empty() ? display_language_for_character(character_id) : viewer_lang;
    json translations = json::object();
    if (display_language.empty()) {
        json result;
        result["translations"] = translations;
        return result;
    }
    const bool viewer_is_adult = visibility::character_is_adult(character_id);
    const translation_tier requested_tier =
        translation_tier_for_viewer(character_id, now_seconds());

    for (const auto& message_id : message_ids) {
        std::string chat_id;
        std::string text;
        std::string source_language;
        std::string safe_message_id;
        int64_t message_version = 0;
        bool found = false;
        db << "SELECT chat_id, COALESCE(body, ''), COALESCE(source_language, ''), "
              "COALESCE(safe_message_id, ''), version FROM messages WHERE id = ?;"
           << message_id
           >> [&](std::string c, std::string b, std::string s, std::string safe_id,
                  int64_t version) {
                  chat_id = c;
                  text = b;
                  source_language = s;
                  safe_message_id = safe_id;
                  message_version = version;
                  found = true;
              };
        if (!found || text.empty()) continue;
        if (!viewer_is_adult || !safe_message_id.empty()) continue;
        if (!can_view_chat(character_id, chat_id)) continue;
        if (source_language == display_language) continue;
        if (!language_enabled(character_id, source_language)) continue;

        json existing = translation_for(message_id, display_language);
        if (!existing.is_null()) {
            translations[message_id] = existing;
            continue;
        }

        translation_job job;
        job.message_id = message_id;
        job.chat_id = chat_id;
        job.text = text;
        job.source_language = source_language;
        job.target_language = display_language;
        job.message_version = message_version;
        job.tier = requested_tier;
        enqueue_translation(job);
    }

    json result;
    result["translations"] = translations;
    return result;
}

json ChatService::get_language_prefs(int64_t character_id) {
    auto& db = ChatDB::instance().db();
    json disabled = json::array();
    db << "SELECT language FROM chat_language_prefs WHERE character_id = ? AND enabled = 0;"
       << character_id >> [&](std::string language) { disabled.push_back(language); };
    json result;
    result["game_language"] = display_language_for_character(character_id);
    result["disabled_languages"] = disabled;
    result["baseline_engine"] =
        baseline_engine_ ? baseline_engine_->name() : std::string("none");
    result["baseline_available"] = baseline_engine_ && baseline_engine_->available();
    result["llm_available"] = llm_engine_ && llm_engine_->available();
    return result;
}

json ChatService::set_language_pref(int64_t character_id, const std::string& language, bool enabled) {
    if (language.empty()) throw chat_error("language_required");
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "INSERT OR REPLACE INTO chat_language_prefs (character_id, language, enabled, change_id) "
           "VALUES (?, ?, ?, ?);"
       << character_id << language << (enabled ? 1 : 0) << change_id;
    json result;
    result["language"] = language;
    result["enabled"] = enabled;
    return result;
}

// ── Reactions + bookmarks ───────────────────────────────────────────────────

json ChatService::add_reaction(int64_t character_id, const std::string& message_id,
                               const std::string& reaction_id) {
    if (!config_ || !visibility::is_valid_safe_id(
                        *config_, visibility::safe_catalog_kind::reaction, reaction_id)) {
        throw chat_error("invalid_reaction");
    }
    if (!visibility::character_is_adult(character_id) &&
        !visibility::is_minor_safe(*config_, visibility::safe_catalog_kind::reaction,
                                   reaction_id)) {
        throw chat_error("reaction_not_minor_safe");
    }
    auto& db = ChatDB::instance().db();
    std::string chat_id;
    std::string safe_message_id;
    int64_t author = 0;
    db << "SELECT chat_id, COALESCE(author_character_id, 0), COALESCE(safe_message_id, '') "
          "FROM messages WHERE id = ?;"
       << message_id >> [&](std::string c, int64_t a, std::string safe_id) {
              chat_id = c;
              author = a;
              safe_message_id = safe_id;
          };
    if (chat_id.empty()) throw chat_error("message_not_found");
    if (!can_view_chat(character_id, chat_id)) throw chat_error("not_a_member");
    if (!visibility::character_is_adult(character_id) && safe_message_id.empty()) {
        throw chat_error("message_not_visible");
    }
    if (author > 0 && author != character_id && is_blocked_either(character_id, author)) {
        throw chat_error("blocked");
    }
    db << "INSERT OR IGNORE INTO message_reactions (message_id, character_id, emoji, created_at) "
          "VALUES (?, ?, ?, ?);"
       << message_id << character_id << reaction_id << now_seconds();
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE messages SET change_id = ? WHERE id = ?;" << change_id << message_id;
    json result;
    result["message_id"] = message_id;
    result["reactions"] = reactions_for(
        message_id, config_, visibility::character_is_adult(character_id));
    result["change_id"] = change_id;
    return result;
}

json ChatService::remove_reaction(int64_t character_id, const std::string& message_id,
                                  const std::string& reaction_id) {
    if (!config_ || !visibility::is_valid_safe_id(
                        *config_, visibility::safe_catalog_kind::reaction, reaction_id)) {
        throw chat_error("invalid_reaction");
    }
    auto& db = ChatDB::instance().db();
    std::string chat_id;
    db << "SELECT chat_id FROM messages WHERE id = ?;" << message_id
       >> [&](std::string v) { chat_id = v; };
    if (chat_id.empty()) throw chat_error("message_not_found");
    if (!can_view_chat(character_id, chat_id)) throw chat_error("not_a_member");
    db << "DELETE FROM message_reactions WHERE message_id = ? AND character_id = ? AND emoji = ?;"
       << message_id << character_id << reaction_id;
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE messages SET change_id = ? WHERE id = ?;" << change_id << message_id;
    json result;
    result["message_id"] = message_id;
    result["reactions"] = reactions_for(
        message_id, config_, visibility::character_is_adult(character_id));
    result["change_id"] = change_id;
    return result;
}

json ChatService::add_bookmark(int64_t character_id, const std::string& message_id) {
    auto& db = ChatDB::instance().db();
    std::string chat_id;
    std::string safe_message_id;
    db << "SELECT chat_id, COALESCE(safe_message_id, '') FROM messages WHERE id = ?;"
       << message_id >> [&](std::string c, std::string safe_id) {
              chat_id = c;
              safe_message_id = safe_id;
          };
    if (chat_id.empty()) throw chat_error("message_not_found");
    if (!can_view_chat(character_id, chat_id)) throw chat_error("not_a_member");
    if (!visibility::character_is_adult(character_id) && safe_message_id.empty()) {
        throw chat_error("message_not_visible");
    }
    db << "INSERT OR IGNORE INTO bookmarks (character_id, message_id, created_at) VALUES (?, ?, ?);"
       << character_id << message_id << now_seconds();
    json result;
    result["message_id"] = message_id;
    result["bookmarked"] = true;
    return result;
}

json ChatService::remove_bookmark(int64_t character_id, const std::string& message_id) {
    ChatDB::instance().db()
        << "DELETE FROM bookmarks WHERE character_id = ? AND message_id = ?;"
        << character_id << message_id;
    json result;
    result["message_id"] = message_id;
    result["bookmarked"] = false;
    return result;
}

json ChatService::get_bookmarks(int64_t character_id) {
    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    json out = json::array();
    std::vector<MessageRow> rows;
    const std::string safe_filter = dir.viewer_adult
        ? ""
        : " AND (m.safe_message_id IS NOT NULL OR m.system_id IS NOT NULL) "
          "AND m.chat_id NOT IN (SELECT id FROM chats WHERE type = 'group') ";
    db << std::string("SELECT ") + k_message_columns +
              " FROM bookmarks b JOIN messages m ON m.id = b.message_id "
              "WHERE b.character_id = ?" + safe_filter +
              " ORDER BY b.created_at DESC LIMIT 200;"
       << character_id >> make_message_reader(rows);
    for (const auto& r : rows) {
        json message = message_to_json(r, dir, "", config_, dir.viewer_adult);
        if (!message.is_null()) out.push_back(std::move(message));
    }
    json result;
    result["messages"] = out;
    return result;
}

// ── Social graph ────────────────────────────────────────────────────────────

json ChatService::send_friend_request(int64_t character_id, int64_t target_character_id) {
    require_socially_allowed(character_id);
    if (target_character_id == character_id) throw chat_error("cannot_friend_self");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    if (is_blocked_either(character_id, target_character_id)) throw chat_error("blocked");
    if (are_friends(character_id, target_character_id)) throw chat_error("already_friends");

    auto& db = ChatDB::instance().db();
    json cfg = chat_cfg(config_);
    int cap = cfg_int(cfg, "max_friend_requests_per_day", 20);
    int64_t since = now_seconds() - 86400;
    int64_t sent = 0;
    db << "SELECT COUNT(*) FROM friend_requests WHERE from_character_id = ? AND created_at >= ?;"
       << character_id << since >> sent;
    if (sent >= cap) throw chat_error("friend_request_limit");

    bool pending = false;
    db << "SELECT 1 FROM friend_requests WHERE from_character_id = ? AND to_character_id = ? LIMIT 1;"
       << character_id << target_character_id >> [&](int) { pending = true; };
    if (pending) throw chat_error("already_requested");

    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "INSERT OR REPLACE INTO friend_requests (from_character_id, to_character_id, created_at, change_id) "
          "VALUES (?, ?, ?, ?);"
       << character_id << target_character_id << now_seconds() << change_id;
    staff::notify_character(
        target_character_id, "friend_request", "ui_notification_friend_request",
        {{"character_name", character_safe_name(character_id)}},
        "#/activity/chat");
    json result;
    result["target_character_id"] = target_character_id;
    result["change_id"] = change_id;
    return result;
}

json ChatService::accept_friend_request(int64_t character_id, int64_t target_character_id) {
    auto& db = ChatDB::instance().db();
    bool pending = false;
    db << "SELECT 1 FROM friend_requests WHERE from_character_id = ? AND to_character_id = ? LIMIT 1;"
       << target_character_id << character_id >> [&](int) { pending = true; };
    if (!pending) throw chat_error("no_pending_request");
    if (is_blocked_either(character_id, target_character_id)) throw chat_error("blocked");

    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "INSERT OR REPLACE INTO friends (character_id, friend_character_id, created_at, change_id) "
          "VALUES (?, ?, ?, ?);"
       << character_id << target_character_id << now_seconds() << change_id;
    db << "INSERT OR REPLACE INTO friends (character_id, friend_character_id, created_at, change_id) "
          "VALUES (?, ?, ?, ?);"
       << target_character_id << character_id << now_seconds() << change_id;
    db << "DELETE FROM friend_requests WHERE (from_character_id = ? AND to_character_id = ?) "
          "OR (from_character_id = ? AND to_character_id = ?);"
       << character_id << target_character_id << target_character_id << character_id;
    std::string chat_id = ensure_direct_chat(character_id, target_character_id);
    json result;
    result["friend_character_id"] = target_character_id;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::decline_friend_request(int64_t character_id, int64_t target_character_id) {
    ChatDB::instance().db()
        << "DELETE FROM friend_requests WHERE from_character_id = ? AND to_character_id = ?;"
        << target_character_id << character_id;
    json result;
    result["target_character_id"] = target_character_id;
    return result;
}

json ChatService::unfriend(int64_t character_id, int64_t target_character_id) {
    auto& db = ChatDB::instance().db();
    db << "DELETE FROM friends WHERE (character_id = ? AND friend_character_id = ?) "
          "OR (character_id = ? AND friend_character_id = ?);"
       << character_id << target_character_id << target_character_id << character_id;
    json result;
    result["target_character_id"] = target_character_id;
    return result;
}

json ChatService::block_user(int64_t character_id, int64_t target_character_id) {
    if (target_character_id == character_id) throw chat_error("cannot_block_self");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    auto& db = ChatDB::instance().db();
    bool existing = is_blocked_either(character_id, target_character_id);
    if (!existing) {
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "INSERT OR REPLACE INTO blocks (blocker_character_id, blocked_character_id, created_at, change_id) "
              "VALUES (?, ?, ?, ?);"
           << character_id << target_character_id << now_seconds() << change_id;
        bump_relation_count(character_id, 1);
        bump_relation_count(target_character_id, 1);
    }
    db << "DELETE FROM friends WHERE (character_id = ? AND friend_character_id = ?) "
          "OR (character_id = ? AND friend_character_id = ?);"
       << character_id << target_character_id << target_character_id << character_id;
    db << "DELETE FROM friend_requests WHERE (from_character_id = ? AND to_character_id = ?) "
          "OR (from_character_id = ? AND to_character_id = ?);"
       << character_id << target_character_id << target_character_id << character_id;
    json result;
    result["target_character_id"] = target_character_id;
    result["blocked"] = true;
    return result;
}

json ChatService::unblock_user(int64_t character_id, int64_t target_character_id) {
    auto& db = ChatDB::instance().db();
    bool existing = false;
    db << "SELECT 1 FROM blocks WHERE blocker_character_id = ? AND blocked_character_id = ? LIMIT 1;"
       << character_id << target_character_id >> [&](int) { existing = true; };
    if (existing) {
        db << "DELETE FROM blocks WHERE blocker_character_id = ? AND blocked_character_id = ?;"
           << character_id << target_character_id;
        bump_relation_count(character_id, -1);
        bump_relation_count(target_character_id, -1);
    }
    json result;
    result["target_character_id"] = target_character_id;
    result["blocked"] = false;
    return result;
}

json ChatService::mute_character(int64_t character_id, int64_t target_character_id) {
    if (target_character_id == character_id) throw chat_error("cannot_mute_self");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    auto& db = ChatDB::instance().db();
    bool existing = is_person_muted(character_id, target_character_id);
    if (!existing) {
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "INSERT OR REPLACE INTO character_mutes (character_id, muted_character_id, created_at, change_id) "
              "VALUES (?, ?, ?, ?);"
           << character_id << target_character_id << now_seconds() << change_id;
        bump_relation_count(character_id, 1);
        bump_relation_count(target_character_id, 1);
    }
    json result;
    result["target_character_id"] = target_character_id;
    result["muted"] = true;
    return result;
}

json ChatService::unmute_character(int64_t character_id, int64_t target_character_id) {
    auto& db = ChatDB::instance().db();
    bool existing = is_person_muted(character_id, target_character_id);
    if (existing) {
        db << "DELETE FROM character_mutes WHERE character_id = ? AND muted_character_id = ?;"
           << character_id << target_character_id;
        bump_relation_count(character_id, -1);
        bump_relation_count(target_character_id, -1);
    }
    json result;
    result["target_character_id"] = target_character_id;
    result["muted"] = false;
    return result;
}

json ChatService::get_friends(int64_t character_id) {
    auto& db = ChatDB::instance().db();
    CharacterDirectory dir(visibility::character_is_adult(character_id), character_id);
    std::vector<int64_t> ids;
    json friends = json::array();
    db << "SELECT friend_character_id, created_at FROM friends WHERE character_id = ? ORDER BY created_at DESC;"
       << character_id
       >> [&](int64_t fid, int64_t created_at) {
              ids.push_back(fid);
              friends.push_back({{"character_id", fid}, {"since", created_at}});
          };
    json incoming = json::array();
    db << "SELECT from_character_id, created_at FROM friend_requests WHERE to_character_id = ? ORDER BY created_at DESC;"
       << character_id
       >> [&](int64_t fid, int64_t created_at) {
              ids.push_back(fid);
              incoming.push_back({{"character_id", fid}, {"requested_at", created_at}});
          };
    json outgoing = json::array();
    db << "SELECT to_character_id, created_at FROM friend_requests WHERE from_character_id = ? ORDER BY created_at DESC;"
       << character_id
       >> [&](int64_t fid, int64_t created_at) {
              ids.push_back(fid);
              outgoing.push_back({{"character_id", fid}, {"requested_at", created_at}});
          };
    json blocked = json::array();
    db << "SELECT blocked_character_id FROM blocks WHERE blocker_character_id = ?;"
       << character_id
       >> [&](int64_t fid) {
              ids.push_back(fid);
              blocked.push_back(fid);
          };
    json muted = json::array();
    db << "SELECT muted_character_id FROM character_mutes WHERE character_id = ?;"
       << character_id
       >> [&](int64_t fid) {
              ids.push_back(fid);
              muted.push_back(fid);
          };

    json characters = json::object();
    for (int64_t id : ids) characters[std::to_string(id)] = dir.get(id);
    json result;
    result["friends"] = friends;
    result["incoming_requests"] = incoming;
    result["outgoing_requests"] = outgoing;
    result["blocked_character_ids"] = blocked;
    result["muted_character_ids"] = muted;
    result["characters"] = characters;
    return result;
}

json ChatService::get_friend_presence(int64_t character_id) {
    auto& db = ChatDB::instance().db();
    int64_t now = now_seconds();
    json friends = json::array();
    db << "SELECT friend_character_id FROM friends WHERE character_id = ?;" << character_id
       >> [&](int64_t friend_id) {
              json entry;
              entry["character_id"] = friend_id;
              entry["online"] = Presence::instance().is_online(friend_id, now);
              entry["typing"] = Presence::instance().typing_chats(friend_id, now);
              friends.push_back(entry);
          };
    json result;
    result["friends"] = friends;
    return result;
}

// ── Web Push ────────────────────────────────────────────────────────────────

json ChatService::get_push_config(int64_t character_id) {
    (void)character_id;
    json result;
    result["public_key"] = PushSender::instance().public_key();
    result["enabled"] = PushSender::instance().configured();
    result["key_id"] = PushSender::instance().key_id();
    return result;
}

json ChatService::get_push_preferences(int64_t character_id,
                                       const std::string& device_id) {
    const int64_t account = account_for_character(character_id);
    json result = push_preference_values_to_json(
        load_push_preference_values(account, device_id, character_id));
    result["include_body"] =
        load_push_account_preferences(account, device_id).include_body;
    result["notification_types"] = notification_preferences_to_json(
        load_notification_preferences(account, device_id));
    return result;
}

json ChatService::subscribe_push(int64_t character_id, const json& body) {
    std::string device_id;
    std::string device_error;
    if (!parse_push_device_id_internal(body, device_id, device_error)) {
        throw chat_error(device_error);
    }
    const std::string endpoint =
        json_helpers::json_string_or_empty(body, "endpoint");
    const std::string p256dh = json_helpers::json_string_or_empty(body, "p256dh");
    const std::string auth = json_helpers::json_string_or_empty(body, "auth");
    const bool send_test =
        json_helpers::json_field_or_default<bool>(body, "send_test", false);
    if (endpoint.empty() || p256dh.empty() || auth.empty()) {
        throw chat_error("invalid_subscription");
    }

    push_endpoint_error endpoint_error = push_endpoint_error::none;
    const auto endpoint_info =
        PushDispatcher::instance().validate_endpoint(endpoint, endpoint_error);
    if (!endpoint_info.has_value()) {
        std::cerr << "[ChatPush] rejected subscription endpoint reason="
                  << push_endpoint_error_name(endpoint_error) << std::endl;
        throw chat_error("invalid_subscription");
    }

    const int64_t account = account_for_character(character_id);
    if (account <= 0) throw chat_error("account_not_found");

    int retry_after = 0;
    if (!PushDispatcher::instance().allow_subscription(account, *endpoint_info,
                                                       retry_after)) {
        throw chat_error("rate_limited");
    }

    auto& db = ChatDB::instance().db();
    std::string subscription_id;
    bool too_many = false;
    db << "BEGIN;";
    try {
        // Serialize the cap check per account. The count/insert pair otherwise
        // races when two devices subscribe at the same time.
        db << "SELECT pg_advisory_xact_lock(?);" << account;

        int64_t existing_count = 0;
        db << "SELECT COUNT(*) FROM push_subscriptions "
              "WHERE account_id = ? AND pruned_at IS NULL;"
           << account >> existing_count;
        bool endpoint_exists = false;
        db << "SELECT 1 FROM push_subscriptions WHERE account_id = ? AND endpoint = ? "
              "LIMIT 1;"
           << account << endpoint
           >> [&](int) { endpoint_exists = true; };

        const std::size_t cap =
            PushDispatcher::instance().max_subscriptions_per_account();
        if (!endpoint_exists && existing_count >= static_cast<int64_t>(cap)) {
            too_many = true;
            db << "ROLLBACK;";
        } else {
            db << "INSERT INTO push_subscriptions (id, account_id, device_id, endpoint, "
                  "p256dh, auth, vapid_key_id, created_at, last_success_at, fail_count) "
                  "VALUES (?, ?, ?, ?, ?, ?, ?, ?, NULL, 0) "
                  "ON CONFLICT(account_id, endpoint) DO UPDATE SET "
                  "device_id = excluded.device_id, p256dh = excluded.p256dh, "
                  "auth = excluded.auth, vapid_key_id = excluded.vapid_key_id, "
                  "fail_count = 0, failure_count = 0, first_failure_at = NULL, "
                  "last_failure_at = NULL, last_failure_status = 0, "
                  "last_failure_reason = '', pruned_at = NULL, prune_reason = '' "
                  "RETURNING id;"
               << generate_id("ps_") << account << device_id << endpoint << p256dh << auth
               << PushSender::instance().key_id() << now_seconds()
               >> [&](std::string id) { subscription_id = std::move(id); };
            db << "COMMIT;";
        }
    } catch (...) {
        try {
            db << "ROLLBACK;";
        } catch (...) {
            // The original failure is the actionable one.
        }
        throw;
    }

    if (too_many) throw chat_error("too_many_subscriptions");
    if (subscription_id.empty()) throw chat_error("invalid_subscription");

    bool test_queued = false;
    if (send_test && PushSender::instance().configured()) {
        test_push_event test_event;
        test_event.event_id = generate_id("te_");
        test_event.enqueued_at_ms = now_milliseconds();
        test_event.account_id = account;
        test_event.character_id = character_id;
        test_event.subscription_id = subscription_id;
        test_event.language = display_language_for_character(character_id);
        test_queued = PushDispatcher::instance().enqueue_test_event(
            std::move(test_event));
    }

    json result;
    result["endpoint"] = endpoint;
    result["subscribed"] = true;
    result["test_queued"] = test_queued;
    return result;
}

json ChatService::unsubscribe_push(int64_t character_id, const std::string& endpoint) {
    if (endpoint.empty()) throw chat_error("invalid_subscription");
    int64_t account = account_for_character(character_id);
    ChatDB::instance().db()
        << "DELETE FROM push_subscriptions WHERE account_id = ? AND endpoint = ?;"
        << account << endpoint;
    json result;
    result["endpoint"] = endpoint;
    result["subscribed"] = false;
    return result;
}

json ChatService::set_push_preferences(int64_t character_id,
                                       const std::string& device_id,
                                       const json& body) {
    const push_preference_patch patch = parse_push_preference_patch(body);
    const int64_t account = account_for_character(character_id);
    push_preference_values values =
        load_push_preference_values(account, device_id, character_id);
    if (patch.push_enabled.has_value() || patch.dm_from_friends.has_value() ||
        patch.group_mentions.has_value()) {
        store_push_preference_patch(account, device_id, character_id, patch, values);
    }
    push_account_preference_values account_values =
        load_push_account_preferences(account, device_id);
    if (patch.include_body.has_value()) {
        store_push_account_preference_patch(account, device_id, patch, account_values);
    }
    if (!patch.notification_types.empty()) {
        store_notification_preferences(account, device_id, patch.notification_types);
    }
    json result = push_preference_values_to_json(values);
    result["include_body"] = account_values.include_body;
    result["notification_types"] = notification_preferences_to_json(
        load_notification_preferences(account, device_id));
    return result;
}


// Enqueue an immutable message snapshot. This runs on the HTTP worker and
// deliberately performs no recipient lookup, translation, or network I/O.
void ChatService::enqueue_push(const std::string& chat_id, int64_t author,
                               const std::string& message_id, int64_t message_version,
                               int64_t message_seq, int64_t created_at_ms,
                               const std::string& body,
                               const std::string& source_language,
                               const std::string& safe_message_id) {
    if (!PushSender::instance().configured()) return;

    chat_push_event event;
    event.event_id = generate_id("pe_");
    event.enqueued_at_ms = now_milliseconds();
    event.chat_id = chat_id;
    event.author_character_id = author;
    event.message_id = message_id;
    event.message_version = message_version;
    event.message_seq = message_seq;
    event.created_at_ms = created_at_ms;
    event.body = body;
    event.source_language = source_language;
    event.safe_message_id = safe_message_id;
    event.contains_at_token = body.find('@') != std::string::npos;

    if (!PushDispatcher::instance().enqueue_chat_event(std::move(event))) {
        std::cerr << "[ChatPush] event rejected while dispatcher is stopping" << std::endl;
    }
}

push_delivery_build ChatService::build_chat_push_deliveries(
    const chat_push_event& event) {
    push_delivery_build result;
    if (!PushSender::instance().configured()) return result;

    ChatMeta meta;
    if (!load_chat_meta(event.chat_id, meta)) return result;
    if (meta.type == "wildlands") return result;

    const std::vector<push_recipient_candidate> candidates =
        collect_chat_push_candidates(event, meta);
    auto groups = group_push_recipients_by_account(candidates);
    if (groups.empty()) return result;

    visibility::character_identity author_identity;
    if (const auto loaded =
            visibility::load_character_identity(event.author_character_id)) {
        author_identity = *loaded;
    }

    std::set<std::string> translation_requested;

    for (auto& [account_id, recipients] : groups) {
        const std::vector<push_subscription> subscriptions =
            load_push_subscriptions_for_account(account_id);
        if (subscriptions.empty()) continue;

        // Cache device-scoped preference rows per device_id within this
        // account. A missing row always means the documented defaults.
        std::map<std::string, std::map<int64_t, push_preference_values>>
            device_character_prefs;
        std::map<std::string, push_account_preference_values>
            device_account_prefs;

        for (const auto& subscription : subscriptions) {
            const std::string& device_id = subscription.device_id;
            auto char_pref_it = device_character_prefs.find(device_id);
            if (char_pref_it == device_character_prefs.end()) {
                char_pref_it = device_character_prefs
                                   .emplace(device_id,
                                            load_push_preference_values_bulk(
                                                account_id, device_id))
                                   .first;
            }
            const auto& character_prefs = char_pref_it->second;

            std::vector<const push_recipient_candidate*> eligible;
            for (const auto& candidate : recipients) {
                push_preference_values preferences;
                const auto pref_it = character_prefs.find(candidate.character_id);
                if (pref_it != character_prefs.end()) {
                    preferences = pref_it->second;
                }
                if (!candidate_allowed_for_device_prefs(
                        candidate, preferences, meta.type == "direct")) {
                    continue;
                }
                eligible.push_back(&candidate);
            }
            if (eligible.empty()) continue;

            const push_recipient_candidate& representative =
                **std::min_element(
                    eligible.begin(), eligible.end(),
                    [](const push_recipient_candidate* left,
                       const push_recipient_candidate* right) {
                        return push_representative_precedes(*left, *right);
                    });

            auto account_pref_it = device_account_prefs.find(device_id);
            if (account_pref_it == device_account_prefs.end()) {
                account_pref_it = device_account_prefs
                                      .emplace(device_id,
                                               load_push_account_preferences(
                                                   account_id, device_id))
                                      .first;
            }
            const push_account_preference_values& account_prefs =
                account_pref_it->second;

            const std::string display_language =
                display_language_for_character(representative.character_id);

            std::string push_body;
            if (!account_prefs.include_body) {
                // Privacy mode: the encrypted payload must not contain chat
                // text. Skip translation lookup/enqueue as well.
                push_body = text_manager_
                    ? text_manager_->get_text(display_language, "push_body_hidden")
                    : std::string();
            } else {
                push_body = event.safe_message_id.empty()
                    ? event.body
                    : (config_ ? visibility::safe_message_body(
                                     *config_, event.safe_message_id)
                               : std::string());
                if (event.safe_message_id.empty() &&
                    representative.source_language_enabled &&
                    !display_language.empty() &&
                    display_language != event.source_language) {
                    json cached =
                        translation_for(event.message_id, display_language);
                    if (!cached.is_null() && cached.contains("body") &&
                        cached["body"].is_string()) {
                        push_body = cached["body"].get<std::string>();
                    } else {
                        const std::string translation_key =
                            event.message_id + ":" + display_language;
                        if (translation_requested.insert(translation_key).second) {
                            translation_job job;
                            job.message_id = event.message_id;
                            job.chat_id = event.chat_id;
                            job.text = event.body;
                            job.source_language = event.source_language;
                            job.target_language = display_language;
                            job.message_version = event.message_version;
                            job.tier = translation_tier_for_viewer(
                                representative.character_id, now_seconds());
                            enqueue_translation(job);
                        }
                    }
                }
                if (meta.type != "direct") {
                    const std::string sender =
                        resolve_push_sender_name(representative, author_identity);
                    if (!sender.empty() && !push_body.empty()) {
                        push_body = sender + ": " + push_body;
                    }
                }
            }

            push_message message;
            message.title = resolve_push_title(
                config_, meta, event, representative, author_identity,
                text_manager_);
            message.body = utf8_truncate(push_body, 200);
            message.summary = text_manager_
                ? text_manager_->get_text(display_language,
                                          "push_aggregate_summary")
                : std::string();
            message.more_suffix = text_manager_
                ? text_manager_->get_text(display_language, "push_more_suffix")
                : std::string();
            message.icon = PushSender::instance().notification_icon();
            message.badge = PushSender::instance().notification_badge();
            message.chat_id = event.chat_id;
            message.character_id = std::to_string(representative.character_id);
            message.message_id = event.message_id;
            message.message_seq = event.message_seq;
            message.timestamp_ms = event.created_at_ms;
            message.preview_enabled = account_prefs.include_body;
            message.url = "/#/activity/chat/" + event.chat_id + "/message/" +
                          event.message_id + "?seq=" +
                          std::to_string(event.message_seq);

            push_delivery delivery;
            delivery.kind = push_event_kind::chat_message;
            delivery.event_id = event.event_id;
            delivery.enqueued_at_ms = event.enqueued_at_ms;
            delivery.account_id = account_id;
            delivery.character_id = representative.character_id;
            delivery.subscription = subscription;
            delivery.message = message;
            result.deliveries.push_back(std::move(delivery));

            if (eligible.size() > 1) {
                result.collapsed_recipients +=
                    static_cast<uint64_t>(eligible.size() - 1);
            }
        }
    }

    return result;
}

push_delivery_build ChatService::build_account_push_deliveries(
    const account_push_event& event) {
    push_delivery_build result;
    if (!PushSender::instance().configured() || !text_manager_) return result;

    const staff::notification_kind_info* type =
        staff::find_notification_kind(event.kind);
    if (type == nullptr) {
        std::cerr << "[ChatPush] unknown notification kind: "
                  << event.kind << std::endl;
        return result;
    }

    const std::vector<push_subscription> subscriptions =
        load_push_subscriptions_for_account(event.account_id);
    if (subscriptions.empty()) return result;

    const std::string language = account_language(event.account_id);
    const std::string title =
        text_manager_->get_text(language, std::string(type->title_text_id));
    const std::string body_text_id = notification_push_body_text_id(
        event.kind, event.text_id);
    std::string body = text_manager_->get_text(language, body_text_id);
    if (title.empty() || body.empty()) {
        std::cerr << "[ChatPush] notification text missing kind="
                  << event.kind << " title=" << type->title_text_id
                  << " body=" << body_text_id << std::endl;
        return result;
    }
    body = render_notification_text_args(std::move(body), event.text_args);

    std::map<std::string, std::map<std::string, bool>> device_kind_prefs;
    std::map<std::string, bool> device_has_enabled_character;

    for (const auto& subscription : subscriptions) {
        const std::string& device_id = subscription.device_id;

        auto kind_prefs_it = device_kind_prefs.find(device_id);
        if (kind_prefs_it == device_kind_prefs.end()) {
            kind_prefs_it =
                device_kind_prefs
                    .emplace(device_id,
                             load_notification_preferences(event.account_id,
                                                           device_id))
                    .first;
        }
        const auto pref_it = kind_prefs_it->second.find(event.kind);
        if (pref_it != kind_prefs_it->second.end() && !pref_it->second) {
            continue;
        }

        auto enabled_it = device_has_enabled_character.find(device_id);
        if (enabled_it == device_has_enabled_character.end()) {
            enabled_it =
                device_has_enabled_character
                    .emplace(device_id,
                             account_has_push_enabled_character(
                                 event.account_id, device_id))
                    .first;
        }
        if (!enabled_it->second) continue;

        push_delivery delivery;
        delivery.kind = push_event_kind::account_notification;
        delivery.event_id = event.event_id;
        delivery.enqueued_at_ms = event.enqueued_at_ms;
        delivery.account_id = event.account_id;
        delivery.character_id = event.character_id;
        delivery.subscription = subscription;
        delivery.message.title = title;
        delivery.message.body = body;
        delivery.message.icon = PushSender::instance().notification_icon();
        delivery.message.badge = PushSender::instance().notification_badge();
        delivery.message.notification_id = event.notification_id;
        delivery.message.notification_kind = event.kind;
        delivery.message.tag = event.notification_id;
        delivery.message.character_id = std::to_string(event.character_id);
        delivery.message.timestamp_ms = now_milliseconds();
        delivery.message.preview_enabled = true;
        delivery.message.url = notification_push_url(event.route);
        result.deliveries.push_back(std::move(delivery));
    }
    return result;
}

std::optional<push_delivery> ChatService::build_test_push_delivery(
    const test_push_event& event) {
    if (!PushSender::instance().configured() || !text_manager_) return std::nullopt;

    const std::string language = event.language.empty() ? "en" : event.language;
    const std::string title = text_manager_->get_text(language, "push_test_title");
    const std::string body = text_manager_->get_text(language, "push_test_body");
    if (title.empty() || body.empty()) {
        std::cerr << "[ChatPush] test push text is missing" << std::endl;
        return std::nullopt;
    }

    push_subscription subscription;
    bool found = false;
    ChatDB::instance().db()
        << "SELECT id, COALESCE(device_id, ''), endpoint, p256dh, auth, "
           "COALESCE(vapid_key_id, '') "
           "FROM push_subscriptions WHERE id = ? AND account_id = ?;"
        << event.subscription_id << event.account_id
        >> [&](std::string id, std::string device_id, std::string endpoint,
               std::string p256dh, std::string auth, std::string key_id) {
               subscription.id = std::move(id);
               subscription.device_id = std::move(device_id);
               subscription.endpoint = std::move(endpoint);
               subscription.p256dh = std::move(p256dh);
               subscription.auth = std::move(auth);
               subscription.vapid_key_id = std::move(key_id);
               found = true;
           };
    if (!found) return std::nullopt;

    push_delivery delivery;
    delivery.kind = push_event_kind::test_notification;
    delivery.event_id = event.event_id;
    delivery.enqueued_at_ms = event.enqueued_at_ms;
    delivery.account_id = event.account_id;
    delivery.character_id = event.character_id;
    delivery.subscription = std::move(subscription);
    delivery.message.title = title;
    delivery.message.body = body;
    delivery.message.icon = PushSender::instance().notification_icon();
    delivery.message.badge = PushSender::instance().notification_badge();
    delivery.message.character_id = std::to_string(event.character_id);
    delivery.message.timestamp_ms = now_milliseconds();
    delivery.message.preview_enabled = true;
    delivery.message.url = "/#/activity/settings";
    return delivery;
}

// ── Groups ──────────────────────────────────────────────────────────────────

json ChatService::create_group(int64_t character_id, const std::string& name) {
    require_socially_allowed(character_id);
    if (!visibility::can_create_group(character_id)) throw chat_error("group_adults_only");
    if (name.empty() || utf8_length(name) > 64) throw chat_error("invalid_group_name");
    auto& db = ChatDB::instance().db();
    json cfg = chat_cfg(config_);
    int max_groups = cfg_int(cfg, "max_groups_per_character", 50);
    int64_t count = 0;
    db << "SELECT COUNT(*) FROM chats c JOIN chat_members cm ON cm.chat_id = c.id "
          "WHERE c.type = 'group' AND cm.character_id = ? AND cm.left_at IS NULL AND c.archived_at IS NULL;"
       << character_id >> count;
    if (count >= max_groups) throw chat_error("group_limit");

    std::string id = generate_id("c_");
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "INSERT INTO chats (id, type, name, name_changed_at, owner_character_id, direct_key, "
          "topic_id, source_kind, source_id, members_can_invite, created_at, archived_at, last_seq, "
          "change_id) VALUES (?, 'group', ?, ?, ?, NULL, NULL, NULL, NULL, 0, ?, NULL, 0, ?);"
       << id << name << now_seconds() << character_id << now_seconds() << change_id;
    add_member(id, character_id, "owner", ChatDB::instance().allocate_change_id());
    json result;
    result["chat_id"] = id;
    result["name"] = name;
    return result;
}

json ChatService::invite_to_group(int64_t character_id, const std::string& chat_id,
                                  int64_t target_character_id) {
    require_socially_allowed(character_id);
    if (!visibility::character_is_adult(character_id)) throw chat_error("group_adults_only");
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    auto& db = ChatDB::instance().db();
    std::string role = ChatDB::instance().member_role(chat_id, character_id);
    if (role.empty()) throw chat_error("not_a_member");
    bool can_invite = (role == "owner" || role == "moderator");
    if (!can_invite) {
        int64_t members_can = 0;
        db << "SELECT members_can_invite FROM chats WHERE id = ?;" << chat_id >> members_can;
        if (members_can == 0) throw chat_error("not_permitted");
    }
    if (target_character_id == character_id) throw chat_error("already_member");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    if (!visibility::character_is_adult(target_character_id)) throw chat_error("group_adults_only");
    if (is_blocked_either(character_id, target_character_id)) throw chat_error("blocked");
    if (ChatDB::instance().is_member(chat_id, target_character_id)) throw chat_error("already_member");
    bool banned = false;
    db << "SELECT 1 FROM chat_bans WHERE chat_id = ? AND character_id = ? LIMIT 1;"
       << chat_id << target_character_id >> [&](int) { banned = true; };
    if (banned) throw chat_error("banned_from_chat");

    json cfg = chat_cfg(config_);
    int max_pending = cfg_int(cfg, "max_pending_invites_per_group", 200);
    int64_t pending = 0;
    db << "SELECT COUNT(*) FROM chat_invites WHERE chat_id = ?;" << chat_id >> pending;
    if (pending >= max_pending) throw chat_error("invite_limit");

    int64_t change_id = ChatDB::instance().allocate_change_id();
    int64_t expires = now_seconds() + cfg_int(cfg, "invite_expiry_seconds", 604800);
    db << "INSERT OR REPLACE INTO chat_invites (chat_id, invited_character_id, "
          "invited_by_character_id, created_at, expires_at, change_id) VALUES (?, ?, ?, ?, ?, ?);"
       << chat_id << target_character_id << character_id << now_seconds() << expires << change_id;
    staff::notify_character(
        target_character_id, "group_invite", "ui_notification_group_invite",
        {{"character_name", character_safe_name(character_id)},
         {"chat_name", chat_label(chat_id)}},
        "#/activity/chat");
    json result;
    result["chat_id"] = chat_id;
    result["invited_character_id"] = target_character_id;
    return result;
}

json ChatService::accept_group_invite(int64_t character_id, const std::string& chat_id) {
    if (!visibility::can_join_group(character_id)) throw chat_error("group_adults_only");
    auto& db = ChatDB::instance().db();
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    bool invited = false;
    int64_t expires = 0;
    db << "SELECT expires_at FROM chat_invites WHERE chat_id = ? AND invited_character_id = ?;"
       << chat_id << character_id >> [&](int64_t e) {
              invited = true;
              expires = e;
          };
    if (!invited) throw chat_error("no_invite");
    if (expires < now_seconds()) {
        db << "DELETE FROM chat_invites WHERE chat_id = ? AND invited_character_id = ?;"
           << chat_id << character_id;
        throw chat_error("invite_expired");
    }
    bool banned = false;
    db << "SELECT 1 FROM chat_bans WHERE chat_id = ? AND character_id = ? LIMIT 1;"
       << chat_id << character_id >> [&](int) { banned = true; };
    if (banned) throw chat_error("banned_from_chat");

    int max_members = cfg_int(chat_cfg(config_), "group_max_members", 101);
    int64_t count = 0;
    db << "SELECT COUNT(*) FROM chat_members WHERE chat_id = ? AND left_at IS NULL;" << chat_id >> count;
    if (count >= max_members) throw chat_error("group_full");

    add_member(chat_id, character_id, "member", ChatDB::instance().allocate_change_id());
    db << "DELETE FROM chat_invites WHERE chat_id = ? AND invited_character_id = ?;"
       << chat_id << character_id;
    insert_system_message(chat_id, "member_joined", {{"character_id", character_id}});
    json result;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::decline_group_invite(int64_t character_id, const std::string& chat_id) {
    ChatDB::instance().db()
        << "DELETE FROM chat_invites WHERE chat_id = ? AND invited_character_id = ?;"
        << chat_id << character_id;
    json result;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::leave_chat(int64_t character_id, const std::string& chat_id) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta)) throw chat_error("chat_not_found");
    if (meta.type == "barony" || meta.type == "dukedom" || meta.type == "wildlands") {
        throw chat_error("cannot_leave_chat");
    }
    if (!ChatDB::instance().is_member(chat_id, character_id)) throw chat_error("not_a_member");
    auto& db = ChatDB::instance().db();

    if (meta.type == "group" && meta.owner == character_id) {
        int64_t successor = 0;
        db << "SELECT m.author_character_id FROM messages m "
              "JOIN chat_members cm ON cm.chat_id = m.chat_id AND cm.character_id = m.author_character_id "
              "AND cm.left_at IS NULL "
              "WHERE m.chat_id = ? AND m.author_character_id IS NOT NULL AND m.author_character_id != ? "
              "ORDER BY m.seq DESC LIMIT 1;"
           << chat_id << character_id >> successor;
        if (successor == 0) {
            db << "SELECT character_id FROM chat_members WHERE chat_id = ? AND character_id != ? "
                  "AND left_at IS NULL ORDER BY joined_at ASC LIMIT 1;"
               << chat_id << character_id >> successor;
        }
        if (successor > 0) {
            int64_t change_id = ChatDB::instance().allocate_change_id();
            db << "UPDATE chat_members SET role = 'moderator', change_id = ? "
                  "WHERE chat_id = ? AND character_id = ?;"
               << change_id << chat_id << character_id;
            db << "UPDATE chat_members SET role = 'owner', change_id = ? "
                  "WHERE chat_id = ? AND character_id = ?;"
               << change_id << chat_id << successor;
            db << "UPDATE chats SET owner_character_id = ?, change_id = ? WHERE id = ?;"
               << successor << change_id << chat_id;
            insert_system_message(chat_id, "owner_transferred", {{"character_id", successor}});
        } else {
            int64_t change_id = ChatDB::instance().allocate_change_id();
            db << "UPDATE chats SET archived_at = ?, change_id = ? WHERE id = ?;"
               << now_seconds() << change_id << chat_id;
        }
    }

    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE chat_members SET left_at = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << now_seconds() << change_id << chat_id << character_id;
    insert_system_message(chat_id, "member_left", {{"character_id", character_id}});
    json result;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::transfer_ownership(int64_t character_id, const std::string& chat_id,
                                     int64_t target_character_id) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    if (meta.owner != character_id) throw chat_error("not_owner");
    if (!ChatDB::instance().is_member(chat_id, target_character_id)) throw chat_error("not_a_member");
    auto& db = ChatDB::instance().db();
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE chat_members SET role = 'moderator', change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << change_id << chat_id << character_id;
    db << "UPDATE chat_members SET role = 'owner', change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << change_id << chat_id << target_character_id;
    db << "UPDATE chats SET owner_character_id = ?, change_id = ? WHERE id = ?;"
       << target_character_id << change_id << chat_id;
    insert_system_message(chat_id, "owner_transferred", {{"character_id", target_character_id}});
    json result;
    result["chat_id"] = chat_id;
    result["owner_character_id"] = target_character_id;
    return result;
}

json ChatService::set_moderator(int64_t character_id, const std::string& chat_id,
                                int64_t target_character_id, bool moderator) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    if (meta.owner != character_id && !character_is_staff_moderator(character_id)) {
        throw chat_error("not_owner");
    }
    if (target_character_id == meta.owner) throw chat_error("cannot_change_owner");
    if (!ChatDB::instance().is_member(chat_id, target_character_id)) throw chat_error("not_a_member");
    std::string before_role = ChatDB::instance().member_role(chat_id, target_character_id);
    const json before = {{"chat_id", chat_id},
                         {"target_character_id", target_character_id},
                         {"before_role", before_role}};
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "UPDATE chat_members SET role = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << (moderator ? "moderator" : "member") << change_id << chat_id << target_character_id;
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    staff::record_scoped_chat_action(character_id, actor_account, "chat.set_moderator", chat_id,
                                     target_character_id, before,
                                     {{"role", moderator ? "moderator" : "member"}}, before,
                                     std::string());
    json result;
    result["chat_id"] = chat_id;
    result["moderator"] = moderator;
    return result;
}

json ChatService::kick_member(int64_t character_id, const std::string& chat_id,
                              int64_t target_character_id) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta)) throw chat_error("chat_not_found");
    std::string role = ChatDB::instance().member_role(chat_id, character_id);
    const bool staff_mod = character_is_staff_moderator(character_id);
    if (role != "owner" && role != "moderator" && !staff_mod) throw chat_error("not_permitted");
    if (target_character_id == meta.owner) throw chat_error("cannot_kick_owner");
    if (!ChatDB::instance().is_member(chat_id, target_character_id)) throw chat_error("not_a_member");
    int64_t prior_left_at = 0;
    ChatDB::instance().db() << "SELECT COALESCE(left_at, 0) FROM chat_members "
                               "WHERE chat_id = ? AND character_id = ?;"
                            << chat_id << target_character_id >> prior_left_at;
    const json before = {{"chat_id", chat_id},
                         {"target_character_id", target_character_id},
                         {"left_at", prior_left_at}};
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "UPDATE chat_members SET left_at = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << now_seconds() << change_id << chat_id << target_character_id;
    insert_system_message(chat_id, "member_kicked", {{"character_id", target_character_id}});
    log_moderation(character_id, "kick", chat_id, target_character_id, json::object());
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    const std::string action_id =
        staff::record_scoped_chat_action(character_id, actor_account, "chat.kick_member", chat_id,
                                         target_character_id, before,
                                         {{"left_at", now_seconds()}}, before, std::string());
    notify_chat_moderation(target_character_id, "ui_notification_chat_kick", chat_id, action_id);
    json result;
    result["chat_id"] = chat_id;
    return result;
}

json ChatService::rename_group(int64_t character_id, const std::string& chat_id,
                               const std::string& name) {
    if (name.empty() || utf8_length(name) > 64) throw chat_error("invalid_group_name");
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    const bool staff_mod = character_is_staff_moderator(character_id);
    if (meta.owner != character_id && !staff_mod) throw chat_error("not_owner");
    auto& db = ChatDB::instance().db();
    int64_t name_changed_at = 0;
    std::string before_name;
    db << "SELECT COALESCE(name, ''), COALESCE(name_changed_at, 0) FROM chats WHERE id = ?;"
       << chat_id >> [&](std::string current_name, int64_t changed_at) {
              before_name = std::move(current_name);
              name_changed_at = changed_at;
          };
    int cooldown = cfg_int(chat_cfg(config_), "group_name_change_cooldown_seconds", 86400);
    if (!staff_mod && name_changed_at > 0 && now_seconds() - name_changed_at < cooldown) {
        throw chat_error("name_change_cooldown");
    }
    const json before = {{"chat_id", chat_id},
                         {"name", before_name},
                         {"name_changed_at", name_changed_at}};
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "UPDATE chats SET name = ?, name_changed_at = ?, change_id = ? WHERE id = ?;"
       << name << now_seconds() << change_id << chat_id;
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    staff::record_scoped_chat_action(character_id, actor_account, "chat.rename_group", chat_id,
                                     0, before, {{"name", name}}, before, std::string());
    json result;
    result["chat_id"] = chat_id;
    result["name"] = name;
    return result;
}

json ChatService::set_invite_policy(int64_t character_id, const std::string& chat_id,
                                    bool members_can_invite) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta) || meta.type != "group") throw chat_error("not_a_group");
    if (meta.owner != character_id) throw chat_error("not_owner");
    int64_t change_id = ChatDB::instance().allocate_change_id();
    ChatDB::instance().db()
        << "UPDATE chats SET members_can_invite = ?, change_id = ? WHERE id = ?;"
       << (members_can_invite ? 1 : 0) << change_id << chat_id;
    json result;
    result["chat_id"] = chat_id;
    result["members_can_invite"] = members_can_invite;
    return result;
}

// ── Moderation ──────────────────────────────────────────────────────────────

json ChatService::ban_from_chat(int64_t character_id, const std::string& chat_id,
                                int64_t target_character_id, const std::string& reason) {
    ChatMeta meta;
    if (!load_chat_meta(chat_id, meta)) throw chat_error("chat_not_found");
    std::string role = ChatDB::instance().member_role(chat_id, character_id);
    if (role != "owner" && role != "moderator" && !character_is_staff_moderator(character_id)) {
        throw chat_error("not_permitted");
    }
    if (target_character_id == meta.owner) throw chat_error("cannot_ban_owner");
    if (!character_exists(target_character_id)) throw chat_error("character_not_found");
    auto& db = ChatDB::instance().db();
    bool had_ban = false;
    std::string old_reason;
    int64_t old_banned_by = 0;
    int64_t old_ban_created_at = 0;
    db << "SELECT COALESCE(reason, ''), COALESCE(banned_by_character_id, 0), created_at "
          "FROM chat_bans WHERE chat_id = ? AND character_id = ?;"
       << chat_id << target_character_id
       >> [&](std::string r, int64_t by, int64_t created_at) {
              had_ban = true;
              old_reason = std::move(r);
              old_banned_by = by;
              old_ban_created_at = created_at;
          };
    int64_t member_left_at = 0;
    db << "SELECT COALESCE(left_at, 0) FROM chat_members WHERE chat_id = ? AND character_id = ?;"
       << chat_id << target_character_id >> member_left_at;
    const json before = {{"chat_id", chat_id},
                         {"target_character_id", target_character_id},
                         {"had_ban", had_ban},
                         {"ban_reason", old_reason},
                         {"banned_by_character_id", old_banned_by},
                         {"ban_created_at", old_ban_created_at},
                         {"member_left_at", member_left_at},
                         {"applied_reason", reason}};
    int64_t change_id = ChatDB::instance().allocate_change_id();
    db << "INSERT OR REPLACE INTO chat_bans (chat_id, character_id, banned_by_character_id, reason, "
          "created_at, change_id) VALUES (?, ?, ?, ?, ?, ?);"
       << chat_id << target_character_id << character_id << reason << now_seconds() << change_id;
    db << "UPDATE chat_members SET left_at = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
       << now_seconds() << change_id << chat_id << target_character_id;
    log_moderation(character_id, "ban", chat_id, target_character_id, {{"reason", reason}});
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    const std::string action_id =
        staff::record_scoped_chat_action(character_id, actor_account, "chat.ban_member", chat_id,
                                         target_character_id, before,
                                         {{"left_at", now_seconds()}, {"reason", reason}}, before,
                                         reason);
    notify_chat_moderation(target_character_id, "ui_notification_chat_ban", chat_id, action_id);
    json result;
    result["chat_id"] = chat_id;
    result["banned_character_id"] = target_character_id;
    return result;
}

json ChatService::unban_from_chat(int64_t character_id, const std::string& chat_id,
                                  int64_t target_character_id) {
    std::string role = ChatDB::instance().member_role(chat_id, character_id);
    if (role != "owner" && role != "moderator" && !character_is_staff_moderator(character_id)) {
        throw chat_error("not_permitted");
    }
    auto& db = ChatDB::instance().db();
    bool had_ban = false;
    std::string old_reason;
    int64_t old_banned_by = 0;
    int64_t old_ban_created_at = 0;
    db << "SELECT COALESCE(reason, ''), COALESCE(banned_by_character_id, 0), created_at "
          "FROM chat_bans WHERE chat_id = ? AND character_id = ?;"
       << chat_id << target_character_id
       >> [&](std::string r, int64_t by, int64_t created_at) {
              had_ban = true;
              old_reason = std::move(r);
              old_banned_by = by;
              old_ban_created_at = created_at;
          };
    const json before = {{"chat_id", chat_id},
                         {"target_character_id", target_character_id},
                         {"had_ban", had_ban},
                         {"ban_reason", old_reason},
                         {"banned_by_character_id", old_banned_by},
                         {"ban_created_at", old_ban_created_at}};
    db << "DELETE FROM chat_bans WHERE chat_id = ? AND character_id = ?;"
       << chat_id << target_character_id;
    log_moderation(character_id, "unban", chat_id, target_character_id, json::object());
    int64_t actor_account = 0;
    staff::character_account_id(character_id, actor_account);
    staff::record_scoped_chat_action(character_id, actor_account, "chat.unban_member", chat_id,
                                     target_character_id, before, {{"unbanned", true}}, before,
                                     std::string());
    json result;
    result["chat_id"] = chat_id;
    result["unbanned_character_id"] = target_character_id;
    return result;
}

json ChatService::get_moderation_log(int64_t character_id, const json& filter) {
    (void)character_id;
    auto& db = ChatDB::instance().db();
    json out = json::array();
    std::string chat_filter =
        json_helpers::json_string_or_empty(filter, "chat_id");
    if (!chat_filter.empty()) {
        db << "SELECT id, created_at, COALESCE(actor_character_id, 0), action, COALESCE(chat_id, ''), "
              "COALESCE(target_character_id, 0), COALESCE(payload, '') FROM moderation_log "
              "WHERE chat_id = ? ORDER BY id DESC LIMIT 200;"
           << chat_filter
           >> [&](int64_t id, int64_t created_at, int64_t actor, std::string action,
                  std::string cid, int64_t target, std::string payload) {
                  out.push_back({{"id", id},
                                 {"created_at", created_at},
                                 {"actor_character_id", actor},
                                 {"action", action},
                                 {"chat_id", cid},
                                 {"target_character_id", target},
                                 {"payload", json::parse(payload, nullptr, false)}});
              };
    } else {
        db << "SELECT id, created_at, COALESCE(actor_character_id, 0), action, COALESCE(chat_id, ''), "
              "COALESCE(target_character_id, 0), COALESCE(payload, '') FROM moderation_log "
              "ORDER BY id DESC LIMIT 200;"
           >> [&](int64_t id, int64_t created_at, int64_t actor, std::string action,
                  std::string cid, int64_t target, std::string payload) {
                  out.push_back({{"id", id},
                                 {"created_at", created_at},
                                 {"actor_character_id", actor},
                                 {"action", action},
                                 {"chat_id", cid},
                                 {"target_character_id", target},
                                 {"payload", json::parse(payload, nullptr, false)}});
              };
    }
    json result;
    result["entries"] = out;
    return result;
}

// ── Alliance materialization ────────────────────────────────────────────────

void ChatService::sync_barony_chat(int64_t barony_id) {
    auto& gdb = Database::getInstance().gameDB();
    auto& db = ChatDB::instance().db();

    std::string name;
    int64_t owner = 0;
    int64_t baron = 0;
    int64_t defunct_at = 0;
    bool found = false;
    gdb << "SELECT name, owner_character_id, COALESCE(baron_character_id, 0), defunct_at "
           "FROM baronies WHERE id = ?;"
        << barony_id >> [&](std::string n, int64_t o, int64_t b, int64_t d) {
               name = n;
               owner = o;
               baron = b;
               defunct_at = d;
               found = true;
           };
    if (!found) return;
    int64_t chat_owner = baron > 0 ? baron : owner;

    std::string chat_id;
    db << "SELECT id FROM chats WHERE source_kind = 'barony' AND source_id = ?;" << barony_id
       >> [&](std::string v) { chat_id = v; };

    // A tombstoned (defunct) barony's chat is archived and emptied — it must
    // never re-add the departed founder as chat owner.
    if (defunct_at > 0) {
        if (chat_id.empty()) return;
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "UPDATE chats SET archived_at = ?, change_id = ? WHERE id = ?;"
           << now_seconds() << change_id << chat_id;
        db << "UPDATE chat_members SET left_at = ?, change_id = ? "
              "WHERE chat_id = ? AND left_at IS NULL;"
           << now_seconds() << change_id << chat_id;
        return;
    }

    if (chat_id.empty()) {
        chat_id = generate_id("c_");
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "INSERT INTO chats (id, type, name, name_changed_at, owner_character_id, direct_key, "
              "topic_id, source_kind, source_id, members_can_invite, created_at, archived_at, "
              "last_seq, change_id) VALUES (?, 'barony', ?, NULL, ?, NULL, NULL, 'barony', ?, 0, ?, "
              "NULL, 0, ?);"
           << chat_id << name << chat_owner << barony_id << now_seconds() << change_id;
    } else {
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "UPDATE chats SET name = ?, owner_character_id = ?, change_id = ? WHERE id = ?;"
           << name << chat_owner << change_id << chat_id;
    }

    std::set<int64_t> desired;
    desired.insert(chat_owner);
    gdb << "SELECT character_id FROM barony_members WHERE barony_id = ?;" << barony_id
        >> [&](int64_t cid) { desired.insert(cid); };

    add_member(chat_id, chat_owner, "owner", ChatDB::instance().allocate_change_id());
    for (int64_t cid : desired) {
        if (cid == chat_owner) continue;
        add_member(chat_id, cid, "member", ChatDB::instance().allocate_change_id());
    }

    std::vector<int64_t> current;
    db << "SELECT character_id FROM chat_members WHERE chat_id = ? AND left_at IS NULL;" << chat_id
       >> [&](int64_t cid) { current.push_back(cid); };
    for (int64_t cid : current) {
        if (desired.count(cid)) continue;
        int64_t change_id = ChatDB::instance().allocate_change_id();
        db << "UPDATE chat_members SET left_at = ?, change_id = ? WHERE chat_id = ? AND character_id = ?;"
           << now_seconds() << change_id << chat_id << cid;
    }
}

void ChatService::reconcile_alliances() {
    std::vector<int64_t> barony_ids;
    Database::getInstance().gameDB()
        << "SELECT id FROM baronies;" >> [&](int64_t id) { barony_ids.push_back(id); };
    for (int64_t id : barony_ids) {
        try {
            sync_barony_chat(id);
        } catch (const std::exception&) {
            // Reconciliation is best-effort; a single bad row must not abort startup.
        }
    }
}

// ── Admin identity lock ─────────────────────────────────────────────────────

namespace {
void record_identity_history(sqlite::database& gdb, int64_t character_id, const std::string& kind,
                             const std::string& value) {
    gdb << "INSERT INTO character_identity_history (character_id, kind, value, changed_at) "
           "VALUES (?, ?, ?, ?);"
        << character_id << kind << value << now_seconds();
}

std::string latest_identity_history(sqlite::database& gdb, int64_t character_id,
                                    const std::string& kind) {
    std::string value;
    gdb << "SELECT value FROM character_identity_history WHERE character_id = ? AND kind = ? "
           "ORDER BY changed_at DESC, id DESC LIMIT 1;"
        << character_id << kind >> value;
    return value;
}
}  // namespace

json ChatService::get_identity_history(int64_t admin_character_id, int64_t target_character_id) {
    (void)admin_character_id;
    auto& gdb = Database::getInstance().gameDB();
    json out = json::array();
    gdb << "SELECT id, kind, value, changed_at FROM character_identity_history "
           "WHERE character_id = ? ORDER BY changed_at DESC, id DESC LIMIT 200;"
        << target_character_id
        >> [&](int64_t id, std::string kind, std::string value, int64_t changed_at) {
               out.push_back({{"id", id},
                              {"kind", kind},
                              {"value", value},
                              {"changed_at", changed_at}});
           };
    json result;
    result["character_id"] = target_character_id;
    result["history"] = out;
    return result;
}

json ChatService::admin_lock_identity(int64_t admin_character_id, const json& body) {
    const auto target_opt =
        json_helpers::try_json_field<int64_t>(body, "character_id");
    if (!target_opt) throw chat_error("character_id_required");
    const int64_t target = *target_opt;
    if (!character_exists(target)) throw chat_error("character_not_found");

    auto& gdb = Database::getInstance().gameDB();
    std::string display_name;
    std::string safe_name;
    std::string avatar_safe;
    std::unique_ptr<std::string> avatar_custom;
    gdb << "SELECT display_name, safe_display_name, COALESCE(avatar_safe_id, ''), "
           "avatar_custom_id FROM characters WHERE id = ?;"
        << target >> [&](std::string dn, std::string sn, std::string as,
                         std::unique_ptr<std::string> ac) {
               display_name = dn;
               safe_name = sn;
               avatar_safe = as;
               avatar_custom = std::move(ac);
           };

    std::string revert_to = json_helpers::json_field_or_default<std::string>(
        body, "revert_to", "safe");
    const bool revert_name =
        json_helpers::json_field_or_default<bool>(body, "revert_name", false);
    const bool revert_avatar =
        json_helpers::json_field_or_default<bool>(body, "revert_avatar", false);
    const bool lock_name =
        json_helpers::json_field_or_default<bool>(body, "lock_name", false);
    const bool lock_avatar =
        json_helpers::json_field_or_default<bool>(body, "lock_avatar", false);

    if (revert_name) {
        std::string prior = latest_identity_history(gdb, target, "name");
        record_identity_history(gdb, target, "name", display_name);
        std::string new_name = (revert_to == "prior" && !prior.empty()) ? prior : safe_name;
        if (new_name.empty()) new_name = display_name;
        gdb << "UPDATE characters SET display_name = ? WHERE id = ?;" << new_name << target;
    }
    if (revert_avatar) {
        std::string prior = latest_identity_history(gdb, target, "avatar");
        record_identity_history(gdb, target, "avatar",
                                (avatar_custom && !avatar_custom->empty())
                                    ? std::string("custom")
                                    : avatar_safe);
        std::string new_avatar = (revert_to == "prior" && !prior.empty() && prior != "custom")
                                     ? prior
                                     : avatar_safe;
        gdb << "UPDATE characters SET avatar_safe_id = ?, avatar_custom_id = NULL, "
               "avatar_storage = 'local', avatar_changed_at = ? WHERE id = ?;"
            << new_avatar << now_seconds() << target;
    }
    if (lock_name || lock_avatar) {
        gdb << "UPDATE characters SET name_locked = ?, avatar_locked = ?, identity_locked_by = ?, "
               "identity_locked_at = ? WHERE id = ?;"
            << (lock_name ? 1 : 0) << (lock_avatar ? 1 : 0) << admin_character_id << now_seconds()
            << target;
    }

    log_moderation(admin_character_id, "identity_lock", "", target,
                   {{"lock_name", lock_name},
                    {"lock_avatar", lock_avatar},
                    {"revert_name", revert_name},
                    {"revert_avatar", revert_avatar},
                    {"revert_to", revert_to}});

    json result;
    result["character_id"] = target;
    result["locked"] = lock_name || lock_avatar;
    return result;
}

}  // namespace chat
