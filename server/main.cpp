#include <iostream>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <typeinfo>
#include <thread>
#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <string_view>
#include <vector>
#include <random>
#include <map>
#include <set>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <curl/curl.h>
#include <uWebSockets/App.h>
#include "Database.hpp"
#include "ApiResponse.hpp"
#include "AuthManager.hpp"
#include "ApiHandlers.hpp"
#include "PasswordHash.hpp"
#include "SafeNameGenerator.hpp"
#include "init_db.hpp"
#include "FiefdomFetcher.hpp"
#include "mini_games.hpp"
#include "images/ImageCache.hpp"
#include "ActionHandler.hpp"
#include "ActionHandlers.hpp"
#include "GridCollision.hpp"
#include "MoraleCalculator.hpp"
#include "WaterNetwork.hpp"
#include "game_logic.hpp"
#include "PlayerStateDB.hpp"
#include "TourProgress.hpp"
#include "Letters.hpp"
#include "Progression.hpp"
#include "TowerDefenseMapCache.hpp"
#include "ConfigReloadService.hpp"
#include "TextManager.hpp"
#include "ImageReader.hpp"
#include "UnitUnlockCalculator.hpp"
#include "TDPlacementValidator.hpp"
#include "TDGoldCalculator.hpp"
#include "TDCompletionGold.hpp"
#include "TowerDefenseSpawn.hpp"
#include "BuildingImages.hpp"
#include "JsonHelpers.hpp"
#include "WeedingGameLogic.hpp"
#include "OngoingRewards.hpp"
#include "UnspentCopperReward.hpp"
#include "combat/CombatTypes.hpp"
#include "combat/CombatCodec.hpp"
#include "combat/CombatMatch.hpp"
#include "combat/CombatMatchManager.hpp"
#include "combat/CombatMapCache.hpp"
#include "RetinueDB.hpp"
#include "MissionGenerator.hpp"
#include "MissionOfferings.hpp"
#include "RetinueMarket.hpp"
#include "AvatarPool.hpp"
#include "AvatarUrl.hpp"
#include "Base64.hpp"
#include "ThreadPool.hpp"
#include "http/StaticAssets.hpp"
#include "avatars/AvatarKey.hpp"
#include "avatars/AvatarStore.hpp"
#include "avatars/AvatarUploadManager.hpp"
#include "avatars/AvatarValidation.hpp"
#include "avatars/CloudflarePurge.hpp"
#include "CosmeticsDB.hpp"
#include "chat/ChatService.hpp"
#include "chat/PushDispatcher.hpp"
#include "chat/PushSender.hpp"
#include "staff/StaffActionEngine.hpp"
#include "staff/StaffAuth.hpp"
#include "staff/StaffStore.hpp"
#include "registration/InvitationHandlers.hpp"
#include "registration/InvitationService.hpp"
#include "registration/InvitationStore.hpp"
#include "registration/RegistrationRateLimiter.hpp"
#include "registration/RegistrationSettings.hpp"
#include "Visibility.hpp"
#include "db/postgres_sqlite_compat.hpp"
#include "runtime/LoopDispatcher.hpp"

using json = nlohmann::json;

static const bool login_debug = false;
static MiniGames* g_mini_games = nullptr;
static combat::combat_match_manager g_combat_manager;
static std::unique_ptr<loop_dispatcher> g_loop_dispatcher;
static std::unique_ptr<thread_pool> g_http_pool;
// Dedicated static/avatar file I/O pool. Keeping these reads off both the uWS
// loop and the API request pool prevents a large sprite/avatar from delaying
// /api responses.
static std::unique_ptr<thread_pool> g_file_pool;
// Deterministic combat seed (D27): 0 = random per match; non-zero (from
// --combat-seed) makes every match reproducible for replay/tests.
static uint32_t g_combat_seed = 0;

// ── Graceful shutdown (uWS "fall-through") ──────────────────────────────────
// uWS is single-threaded: only Loop::defer is safe to call off the loop thread.
// A monitor thread watches g_shutdown_requested and posts the close-all action
// to the loop; closing every socket + the listener lets App::run() return, at
// which point producers are stopped before the App is destroyed.
static std::atomic<bool> g_shutdown_requested{false};
static std::atomic<bool> g_run_returned{false};
static us_listen_socket_t* g_listen_socket = nullptr;

struct ws_combat_user_data {
    int64_t character_id = -1;
    std::string match_id;
    std::string username;
    bool authed = false;
};

// Live combat sockets. Touched only on the loop thread (open/close/deferred).
static std::set<uWS::WebSocket<false, true, ws_combat_user_data>*> g_open_combat_sockets;

// Signal handler: async-signal-safe (a lock-free atomic store only). The monitor
// thread notices the flag and posts the close-all to the loop.
static void handle_shutdown_signal(int) {
    g_shutdown_requested.store(true, std::memory_order_relaxed);
}

enum class log_level { info, warning, error };

static std::mutex g_log_mutex;

void log_line(log_level level, const std::string& context, const std::string& message) {
    const char* tag = level == log_level::info
                          ? "[INFO]"
                          : (level == log_level::warning ? "[WARN]" : "[ERROR]");
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local_time{};
    localtime_r(&now, &local_time);
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::ostream& stream = level == log_level::info ? std::cout : std::cerr;
    stream << "[" << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S") << "] "
           << tag << " " << context << ": " << message << std::endl;
}

void log_info(const std::string& context, const std::string& message) {
    log_line(log_level::info, context, message);
}

void log_warn(const std::string& context, const std::string& message) {
    log_line(log_level::warning, context, message);
}

void log_error(const std::string& context, const std::string& message) {
    log_line(log_level::error, context, message);
}

static std::string single_line_log_value(std::string value) {
    std::replace(value.begin(), value.end(), '\n', ' ');
    std::replace(value.begin(), value.end(), '\r', ' ');
    return value;
}

void log_sql(const std::string& context, const std::string& sql) {
    if (true) { // Always log SQL for now; could gate on g_verbose later
        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm local_time{};
        localtime_r(&now, &local_time);
        std::lock_guard<std::mutex> lock(g_log_mutex);
        std::cout << "[" << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S") << "] "
                  << "[SQL] " << context << ": " << sql << std::endl;
    }
}

/**
 * Fetches the stored difficulty and size for the character's most recent
 * ongoing (level 0) session of the given mini-game. TD reads game_sessions
 * (difficulty + total_rounds); weeding reads the weeding session JSON
 * (difficulty + grid_cols/grid_rows) and returns the tile count used by the
 * ongoing reward formula.
 */
static std::optional<std::pair<int, int>> fetch_ongoing_session_params(sqlite::database& db,
                                                                       int character_id,
                                                                       const std::string& mini_game) {    try {
        if (mini_game == "tower_defense") {
            int difficulty = 1;
            int rounds = 0;
            bool found = false;
            db << "SELECT difficulty, total_rounds FROM game_sessions WHERE character_id = ? AND level_id = 0 "
                  "ORDER BY id DESC LIMIT 1;"
               << character_id
               >> [&](int d, int r) { difficulty = d; rounds = r; found = true; };
            if (!found || rounds <= 0) return std::nullopt;
            return std::make_pair(difficulty, rounds);
        }
        if (mini_game == "weeding") {
            std::string session_json;
            bool found = false;
            db << "SELECT session_json FROM weeding_sessions WHERE character_id = ? AND level_id = 0 "
                  "ORDER BY id DESC LIMIT 1;"
               << character_id
               >> [&](std::string sj) { session_json = sj; found = true; };
            if (!found) return std::nullopt;
            const json j = json_helpers::parse_json_object_or_empty(session_json);
            const int difficulty =
                json_helpers::json_field_or_default<int>(j, "difficulty", 1);
            const auto cols_opt = json_helpers::try_json_field<int>(j, "grid_cols");
            const auto rows_opt = json_helpers::try_json_field<int>(j, "grid_rows");
            if (!cols_opt || !rows_opt) return std::nullopt;
            const int cols = *cols_opt;
            const int rows = *rows_opt;
            if (cols <= 0 || rows <= 0) return std::nullopt;
            return std::make_pair(difficulty, cols * rows);
        }
    } catch (const std::exception& e) {
        log_error("fetch_ongoing_session_params", e.what());
    }
    return std::nullopt;
}

/**
 * Reads a fiefdom starting resource value from economy.json's
 * "starting_resources" block (single source of truth for what a new fiefdom
 * begins with — currently 5 gold and 0 of everything else). Missing resources
 * default to 0. Values are whole units (matching the fiefdoms schema columns).
 */
static double starting_resource_value(GameConfigCache& config_cache, const char* resource) {
    const auto& economy = config_cache.getEconomyConfig();
    if (economy.contains("starting_resources") && economy["starting_resources"].is_object()) {
        const auto& sr = economy["starting_resources"];
        if (sr.contains(resource) && sr[resource].is_number()) {
            return sr[resource].get<double>();
        }
    }
    return 0.0;
}

/**
 * Returns the character's existing fiefdom id, creating one if none exists.
 * A character owns at most one fiefdom, and it persists across tenure changes
 * (freehold ↔ barony member ↔ honor founder) — so joining/leaving/founding
 * reuses the same manor rather than minting a new one.
 */
static int ensure_fiefdom_for_character(sqlite::database& db, GameConfigCache& config_cache,
                                        int character_id, const std::string& username, int64_t now) {
    int existing = 0;
    db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;"
       << character_id
       >> [&](int id) { existing = id; };
    if (existing) return existing;

    (void)username;  // Fiefdoms are unnamed; this parameter is retained for the API.
    static std::atomic<int> fiefdom_counter(0);
    int counter = fiefdom_counter++;
    int fx = (counter % 100) * 10;
    int fy = (counter / 100) * 10;

    db << "INSERT INTO fiefdoms (owner_id, x, y, gold, grain, wood, steel, bronze, stone, leather, mana, charcoal, iron, ironwork, wall_count, morale, last_update_time, manor_level) "
          "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, 0.0, ?, 0);"
       << character_id << fx << fy
       << starting_resource_value(config_cache, "gold")
       << starting_resource_value(config_cache, "grain")
       << starting_resource_value(config_cache, "wood")
       << starting_resource_value(config_cache, "steel")
       << starting_resource_value(config_cache, "bronze")
       << starting_resource_value(config_cache, "stone")
       << starting_resource_value(config_cache, "leather")
       << starting_resource_value(config_cache, "mana")
       << starting_resource_value(config_cache, "charcoal")
       << starting_resource_value(config_cache, "iron")
       << starting_resource_value(config_cache, "ironwork")
       << now;

    return static_cast<int>(db.last_insert_rowid());
}

/**
 * Verifies that `character_id` belongs to `username` (the authenticated user).
 * Returns true on success; on failure `error` is filled in.
 */
static bool character_owned_by(sqlite::database& db, const std::optional<std::string>& username,
                               int character_id, std::string& error) {
    int user_id = 0;
    int owner_id = 0;
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
    db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };
    if (owner_id != user_id) {
        error = "Character does not belong to this user";
        return false;
    }
    return true;
}

static bool is_valid_intro_archetype(const std::string& archetype) {
    return archetype == "wolf_warden" || archetype == "assarter";
}

static nlohmann::json build_campaign_switch_state(
    sqlite::database& db,
    int character_id,
    const PlayerGameStateRow& state,
    const nlohmann::json& progression_config) {
    const auto settings = progression::parse_intro_campaign_switch(progression_config);
    const auto archetype = player_state_db::get_character_archetype(db, character_id);
    const int switch_count = progression::get_counter(
        db, character_id, progression::k_campaign_switch_counter);

    std::optional<std::string> target_archetype;
    if (archetype) {
        if (*archetype == "wolf_warden") target_archetype = "assarter";
        else if (*archetype == "assarter") target_archetype = "wolf_warden";
    }

    const bool can_switch =
        archetype.has_value() &&
        state.game_phase == "initial_mission" &&
        (settings.repeatable || switch_count == 0);

    nlohmann::json result;
    result["can_switch"] = can_switch;
    result["mode"] = settings.mode;
    result["repeatable"] = settings.repeatable;
    result["switch_count"] = switch_count;
    result["target_archetype"] =
        target_archetype ? nlohmann::json(*target_archetype) : nlohmann::json(nullptr);
    return result;
}

// Defined later in this file; used by the lazy baron-promotion check in
// handleGetPlayerState.
void checkBaronPromotion(int barony_id);

/**
 * Resolves the ongoing config reference for a mini-game, or nullptr.
 */
static config_handle resolve_ongoing_config(GameConfigCache& config_cache, const std::string& mini_game) {
    if (mini_game == "tower_defense") {
        const auto cfg = config_cache.getTowerDefenseOngoing();
        if (cfg.is_object()) return cfg;
    }
    if (mini_game == "weeding") {
        const auto cfg = config_cache.getWeedingOngoing();
        if (cfg.is_object()) return cfg;
    }
    return config_handle();
}

/**
 * Computes the ongoing-mode silver reward for a won game, consumes the shared
 * reward pool, and credits the fiefdom's silver_pence balance when one exists.
 * Returns a JSON object with silver_pence / silver_formatted / reward_tier, or
 * an empty object when no ongoing reward applies (e.g. campaign levels, losses).
 *
 * When the matching size option permits an unspent-copper bonus for
 * `difficulty`, `breakdown_out` is populated even for a loss (bonus 0). On a
 * win the bonus is scaled by the same pool multiplier as the base reward and
 * added to the single pool-credited total.
 */
static json apply_ongoing_reward(GameConfigCache& config_cache, sqlite::database& db,
                                 int character_id, const std::string& mini_game,
                                 int difficulty, int size, bool won, int64_t now,
                                 int unspent_copper, json* breakdown_out) {
    json result = json::object();
    if (breakdown_out != nullptr) *breakdown_out = nullptr;

    const auto ongoing_config = resolve_ongoing_config(config_cache, mini_game);
    if (ongoing_config.isNull()) return result;

    const std::optional<int> unspent_rate =
        ongoing_rewards::resolve_unspent_copper_rate(*ongoing_config, difficulty, size);
    int raw_bonus = 0;
    if (unspent_rate.has_value()) {
        raw_bonus = unspent_copper_reward::compute_raw_bonus_pence(unspent_copper, *unspent_rate);
        if (breakdown_out != nullptr) {
            *breakdown_out = unspent_copper_reward::build_breakdown(
                unspent_copper, *unspent_rate, raw_bonus, 0, std::nullopt);
        }
    }

    if (!won) return result;

    int base = ongoing_rewards::compute_base_reward_pence(*ongoing_config, difficulty, size);
    if (base <= 0) return result;

    const auto& economy = config_cache.getEconomyConfig();
    const json reward_pools_cfg = economy.value("reward_pools", json::object());
    auto consumed = ongoing_rewards::consume_pool(db, character_id, base, reward_pools_cfg, now);

    const int bonus_awarded = unspent_rate.has_value()
        ? unspent_copper_reward::apply_pool_multiplier(raw_bonus, consumed.multiplier)
        : 0;
    const int total_reward_pence = consumed.reward_pence + bonus_awarded;

    // Credit the fiefdom when the character has one (none exists pre-manor).
    int fiefdom_id = 0;
    db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;" << character_id
       >> [&](int id) { fiefdom_id = id; };
    if (fiefdom_id > 0) {
        auto fiefdom = FiefdomFetcher::fetchFiefdomById(fiefdom_id);
        if (fiefdom.has_value()) {
            FiefdomFetcher::FiefdomResources res;
            res.gold = fiefdom->gold;
            res.silver_pence = fiefdom->silver_pence + total_reward_pence;
            res.grain = fiefdom->grain;
            res.wood = fiefdom->wood;
            res.steel = fiefdom->steel;
            res.bronze = fiefdom->bronze;
            res.stone = fiefdom->stone;
            res.leather = fiefdom->leather;
            res.mana = fiefdom->mana;
            res.charcoal = fiefdom->charcoal;
            res.iron = fiefdom->iron;
            res.ironwork = fiefdom->ironwork;
            res.fancy_ironwork = fiefdom->fancy_ironwork;
            res.beams = fiefdom->beams;
            res.boards = fiefdom->boards;
            FiefdomFetcher::updateFiefdomResources(fiefdom_id, res);
        }
    }

    const json currency_cfg = economy.value("currency", json::object());
    result["silver_pence"] = total_reward_pence;
    result["silver_formatted"] =
        ongoing_rewards::format_silver_pence(total_reward_pence, currency_cfg);
    result["reward_tier"] = consumed.tier;

    if (unspent_rate.has_value() && breakdown_out != nullptr) {
        *breakdown_out = unspent_copper_reward::build_breakdown(
            unspent_copper, *unspent_rate, raw_bonus, bonus_awarded, consumed.multiplier);
    }
    return result;
}

/**
 * Fills the rewards object for an ongoing (level 0) game by computing and
 * consuming the shared reward pool. Writes silver_pence into rewards and sets
 * response.data["silver_formatted"] / ["unspent_copper_bonus"] when present.
 */
static void fill_ongoing_rewards(GameConfigCache& config_cache, sqlite::database& db,
                                 json& level_rewards, json& response_data,
                                 int character_id, const std::string& mini_game,
                                 int difficulty, int size, bool won, int64_t now,
                                 int unspent_copper = 0) {
    json breakdown = nullptr;
    json ongoing = apply_ongoing_reward(config_cache, db, character_id, mini_game,
                                        difficulty, size, won, now, unspent_copper,
                                        &breakdown);
    if (breakdown.is_object()) {
        response_data["unspent_copper_bonus"] = breakdown;
    }
    if (ongoing.empty()) return;
    level_rewards["silver_pence"] = ongoing["silver_pence"];
    response_data["silver_formatted"] = ongoing["silver_formatted"];
    response_data["reward_tier"] = ongoing["reward_tier"];
}

std::atomic<int> g_request_count(0);
std::atomic<bool> g_test_complete(false);
int g_test_num_requests = 0;
int g_test_timeout_seconds = 0;
bool g_verbose = false;
std::string g_db_dir = ".";
// Read-only asset root (config/, images/, text/). Defaults to the working
// directory; `--content` points it at game/ so the server can run from a
// scratch directory without polluting the synced assets with databases.
std::string g_content_dir = ".";
std::string g_config_dir = "config";
std::string g_images_dir = "images";
std::string g_text_dir = "";  // derived from g_content_dir unless --text-dir overrides

// Public endpoints that don't require authentication
const std::unordered_set<std::string> PUBLIC_ENDPOINTS = {
    "createAccount",
    "getRegistrationConfig",
    "getTexts",
    "getUITextures"
};

// Internal names for the documented /api/auth/* routes. Used to warn when an
// auth path reaches the generic bearer-token fallback instead of its handler.
const std::unordered_set<std::string> AUTH_ENDPOINTS = {
    "authRefresh",
    "authLogout",
    "authLogoutAll",
    "authChangePassword",
    "authSessions",
    "authRevokeSession"
};

void check_test_limits() {
    if (g_test_num_requests > 0 || g_test_timeout_seconds > 0) {
        std::thread([]() {
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

            while (!g_test_complete.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));

                if (g_test_num_requests > 0 && g_request_count.load() >= g_test_num_requests) {
                    g_test_complete.store(true);
                    std::cout << "Test complete: " << g_request_count.load() << " requests processed" << std::endl;
                    std::quick_exit(0);
                }

                if (g_test_timeout_seconds > 0) {
                    auto elapsed = std::chrono::steady_clock::now() - start;
                    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
                    if (seconds >= g_test_timeout_seconds) {
                        g_test_complete.store(true);
                        std::cout << "Test complete: timeout reached after " << seconds << " seconds, " << g_request_count.load() << " requests" << std::endl;
                        std::quick_exit(0);
                    }
                }
            }
        }).detach();
    }
}

void increment_request_count() {
    g_request_count++;
}

static bool refresh_cookie_secure() {
    const char* value = std::getenv("RAVENEST_COOKIE_SECURE");
    if (value && (std::string(value) == "0" || std::string(value) == "false")) return false;
    return true;
}

static std::string refresh_cookie_header(const std::string& token) {
    std::string cookie = "ravenest_refresh=" + token + "; HttpOnly; SameSite=Lax; Path=/api/auth; Max-Age=34560000";
    if (refresh_cookie_secure()) cookie += "; Secure";
    return cookie;
}

static std::string clear_refresh_cookie_header() {
    std::string cookie = "ravenest_refresh=; HttpOnly; SameSite=Lax; Path=/api/auth; Max-Age=0";
    if (refresh_cookie_secure()) cookie += "; Secure";
    return cookie;
}

void sendJsonResponse(auto* res, const ApiResponse& response) {
    if (response.http_status == 401) {
        res->writeStatus("401 Unauthorized");
        res->writeHeader("WWW-Authenticate", "Bearer");
    } else if (response.http_status == 403) {
        res->writeStatus("403 Forbidden");
    } else if (response.http_status == 429) {
        res->writeStatus("429 Too Many Requests");
    } else if (response.http_status == 503) {
        res->writeStatus("503 Service Unavailable");
    }
    if (response.no_store || response.session) {
        res->writeHeader("Cache-Control", "no-store");
        res->writeHeader("Pragma", "no-cache");
    }
    if (response.refresh_token) {
        res->writeHeader("Set-Cookie", refresh_cookie_header(*response.refresh_token));
    } else if (response.clear_refresh_cookie) {
        res->writeHeader("Set-Cookie", clear_refresh_cookie_header());
    }
    res->end(response.toJson().dump());
}

// ── CORS ────────────────────────────────────────────────────────────────────
// The browser client is served from a different origin (Pages) than the API.
// RAVENEST_CORS_ORIGINS is a comma-separated allowlist; empty/unset = "*".
// The API authenticates with explicit JSON/query credentials (no cookies), so
// the wildcard fallback does not enable cookie-based CSRF.
static std::vector<std::string> g_cors_origins;

static std::string trim_ascii(std::string value) {
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!value.empty() && is_space(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && is_space(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

static void load_cors_origins() {
    g_cors_origins.clear();
    const char* raw = std::getenv("RAVENEST_CORS_ORIGINS");
    if (raw == nullptr) return;

    const std::string value(raw);
    size_t start = 0;
    while (start <= value.size()) {
        const size_t comma = value.find(',', start);
        std::string item = trim_ascii(value.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start));
        if (!item.empty()) {
            if (item == "*") {
                g_cors_origins.clear();
                return;
            }
            g_cors_origins.push_back(std::move(item));
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
}

template <typename Res, typename Req>
static void set_cors_headers(Res* res, Req* req) {
    const std::string_view origin_view = req->getHeader("origin");
    if (origin_view.empty()) return;

    const std::string origin(origin_view);
    std::string allow_origin = "*";
    if (!g_cors_origins.empty()) {
        // Always vary on Origin once an allowlist is configured, including the
        // denial path, so an intermediary cannot reuse a headerless response.
        res->writeHeader("Vary", "Origin");
        const auto found = std::find(g_cors_origins.begin(), g_cors_origins.end(), origin);
        if (found == g_cors_origins.end()) return;
        allow_origin = origin;
    }

    res->writeHeader("Access-Control-Allow-Origin", allow_origin);
    if (allow_origin != "*") {
        res->writeHeader("Access-Control-Allow-Credentials", "true");
    }
    res->writeHeader("Access-Control-Allow-Methods", "POST, GET, OPTIONS");
    res->writeHeader("Access-Control-Allow-Headers", "Content-Type, Authorization");
    res->writeHeader("Access-Control-Max-Age", "86400");
}

/**
 * Normalizes the documented `/api/auth/<action>` paths to the internal
 * `auth<Action>` endpoint names. The client and api/auth.md use slash paths,
 * while the router and older request bodies use camelCase names; accepting both
 * keeps the cookie Path=/api/auth working for refresh and logout.
 */
std::string normalize_auth_endpoint(std::string endpoint) {
    const std::string prefix = "auth/";
    if (endpoint.size() <= prefix.size() || endpoint.rfind(prefix, 0) != 0) {
        return endpoint;
    }
    const std::size_t action_index = prefix.size() - 1;
    endpoint.erase(action_index, 1);
    endpoint[action_index] = static_cast<char>(
        std::toupper(static_cast<unsigned char>(endpoint[action_index])));
    return endpoint;
}

std::string extractEndpointName(std::string_view path) {
    std::string endpoint = path.size() > 5 && path.substr(0, 5) == "/api/"
                               ? std::string(path.substr(5))
                               : std::string(path);
    const std::size_t query = endpoint.find('?');
    if (query != std::string::npos) {
        endpoint.erase(query);
    }
    const std::string normalized = normalize_auth_endpoint(endpoint);
    if (normalized != endpoint) {
        log_info("routing", "normalized endpoint '" + endpoint + "' -> '" + normalized + "'");
    }
    return normalized;
}

struct AuthResult {
    std::optional<std::string> username;
    std::optional<std::string> access_token;
    std::optional<std::string> refresh_token;
    std::string session_id;
    int64_t account_id = 0;
    std::vector<int64_t> character_ids;
    bool adult = false;
    std::string language = "en";
    bool needs_auth = false;
    bool auth_failed = false;
    std::optional<std::string> error;
    int http_status = 0;
    bool no_store = false;

    bool isOk() const {
        return username.has_value() && !auth_failed && !needs_auth && !error.has_value();
    }
};

static void fill_auth_from_snapshot(AuthResult& result,
                                    const auth::session_snapshot& snapshot) {
    result.username = snapshot.username;
    result.session_id = snapshot.session_id;
    result.account_id = snapshot.account_id;
    result.character_ids = snapshot.character_ids;
    result.adult = snapshot.adult;
    result.language = snapshot.language;
}

static std::string extract_refresh_cookie(const std::string& cookie_header) {
    const std::string name = "ravenest_refresh=";
    std::size_t start = 0;
    while (start < cookie_header.size()) {
        std::size_t end = cookie_header.find(';', start);
        if (end == std::string::npos) end = cookie_header.size();
        std::string part = trim_ascii(cookie_header.substr(start, end - start));
        if (part.rfind(name, 0) == 0) {
            return part.substr(name.size());
        }
        start = end + 1;
    }
    return {};
}

AuthResult handleAuth(const std::string& endpoint,
                      const json& auth_object,
                      const std::string& authorization,
                      const std::string& cookie_header,
                      const std::string& ip_address,
                      const std::string& user_agent)
{
    (void)cookie_header;
    AuthResult result;

    if (endpoint.rfind("auth", 0) == 0 && AUTH_ENDPOINTS.count(endpoint) == 0) {
        log_warn("handleAuth",
                 "unrouted auth endpoint '" + endpoint + "' -> returning token_missing");
    }

    if (endpoint == "login") {
        const std::string username = json_helpers::json_string_or_empty(auth_object, "username");
        const std::string password = json_helpers::json_string_or_empty(auth_object, "password");
        if (username.empty() || password.empty()) {
            result.auth_failed = true;
            result.error = "invalid_credentials";
            result.http_status = 401;
            result.no_store = true;
            return result;
        }
        std::string error;
        auto issued = auth::SessionManager::instance().login(
            Database::getInstance().gameDB(), username, password, ip_address, user_agent, error);
        if (!issued) {
            result.auth_failed = true;
            result.error = error.empty() ? "invalid_credentials" : error;
            result.http_status = 401;
            result.no_store = true;
            return result;
        }
        fill_auth_from_snapshot(result, issued->snapshot);
        result.access_token = issued->access_token;
        result.refresh_token = issued->refresh_token;
        return result;
    }

    std::string bearer;
    const std::string prefix = "Bearer ";
    if (authorization.rfind(prefix, 0) == 0) {
        bearer = authorization.substr(prefix.size());
    }

    if (!bearer.empty()) {
        auto snapshot = auth::SessionManager::instance().validate_access_token(bearer);
        if (!snapshot) {
            result.needs_auth = true;
            result.error = "token_invalid";
            result.http_status = 401;
            result.no_store = true;
            return result;
        }
        fill_auth_from_snapshot(result, *snapshot);
        return result;
    }

    // Legacy body auth: {auth:{username, token}}.
    if (auth_object.is_object() && !auth_object.empty()) {
        const std::string username = json_helpers::json_string_or_empty(auth_object, "username");
        const std::string token = json_helpers::json_string_or_empty(auth_object, "token");
        if (username.empty()) {
            result.error = "username required";
            result.http_status = 401;
            result.no_store = true;
            return result;
        }
        if (!token.empty()) {
            auto snapshot = auth::SessionManager::instance().validate_access_token_for(username, token);
            if (!snapshot) {
                result.needs_auth = true;
                result.error = "token_invalid";
                result.http_status = 401;
                result.no_store = true;
                return result;
            }
            fill_auth_from_snapshot(result, *snapshot);
            return result;
        }
    }

    result.needs_auth = true;
    result.error = "token_missing";
    result.http_status = 401;
    result.no_store = true;
    return result;
}

ApiResponse handleLogin(GameConfigCache& config_cache, const json& body,
                       const std::optional<std::string>& username,
                       const ClientInfo& client)
{
    if (login_debug) std::cout << "[DEBUG] handleLogin: username="
                               << (username ? *username : "(nullopt)") << std::endl;
    ApiResponse response;

    auto& db = Database::getInstance().gameDB();

    int user_id = 0;
    bool adult = false;
    std::string language = "en";
    db << "SELECT id, adult, COALESCE(language, 'en') FROM users WHERE LOWER(username) = LOWER(?);"
       << *username
       >> [&](int id, bool a, std::string lang) { user_id = id; adult = a; language = lang; };

    if (user_id == 0) {
        response.error = "User not found";
        return response;
    }

    visibility::viewer_context viewer;
    viewer.account_id = user_id;
    viewer.is_adult = adult;

    std::vector<json> characters_list;
    std::vector<int64_t> character_ids;
    db << "SELECT id FROM characters WHERE user_id = ? ORDER BY id;" << user_id
       >> [&](int64_t id) { character_ids.push_back(id); };
    for (int64_t id : character_ids) {
        auto identity = visibility::load_character_identity(id);
        if (!identity) continue;
        viewer.character_id = id;
        characters_list.push_back(
            visibility::project_character_identity_for_self(viewer, *identity));
    }

    response.data["user_id"] = user_id;
    response.data["username"] = *username;
    response.data["adult"] = adult;
    response.data["language"] = language;
    response.data["characters"] = characters_list;


    return response;
}

ApiResponse handleAuthRefresh(GameConfigCache& config_cache, const json&,
                              const ClientInfo& client,
                              const std::string& cookie_header) {
    const auto started = std::chrono::steady_clock::now();
    const auto duration_ms = [&started]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started)
            .count();
    };
    const std::string ip = client.real_ip.empty() ? "-" : client.real_ip;
    const bool cookie_present = cookie_header.find("ravenest_refresh=") != std::string::npos;
    const std::string refresh_token = extract_refresh_cookie(cookie_header);

    log_info("authRefresh",
             "start ip=" + ip + " cookie=" + (cookie_present ? "present" : "missing") +
                 " token=" + (refresh_token.empty() ? "missing" : "present"));

    ApiResponse response;
    if (refresh_token.empty()) {
        response.error = "invalid_refresh_token";
        response.clear_refresh_cookie = true;
        response.http_status = 401;
        response.no_store = true;
        log_warn("authRefresh",
                 "rejected ip=" + ip + " reason=missing_refresh_cookie duration_ms=" +
                     std::to_string(duration_ms()));
        return response;
    }
    std::string error;
    auto issued = auth::SessionManager::instance().refresh(
        Database::getInstance().gameDB(), refresh_token, error);
    if (!issued) {
        response.error = error.empty() ? "invalid_refresh_token" : error;
        response.clear_refresh_cookie = true;
        response.http_status = 401;
        response.no_store = true;
        log_warn("authRefresh",
                 "rejected ip=" + ip + " reason=" +
                     single_line_log_value(response.error.value_or("")) + " duration_ms=" +
                     std::to_string(duration_ms()));
        return response;
    }
    ApiResponse refreshed = handleLogin(config_cache, json::object(),
                                        std::optional<std::string>(issued->snapshot.username),
                                        client);
    if (refreshed.error) {
        log_warn("authRefresh",
                 "projection failed ip=" + ip + " account_id=" +
                     std::to_string(issued->snapshot.account_id) + " reason=" +
                     single_line_log_value(refreshed.error.value_or("")) + " duration_ms=" +
                     std::to_string(duration_ms()));
        return refreshed;
    }
    refreshed.session = api_session{issued->access_token};
    refreshed.refresh_token = refresh_token;
    refreshed.no_store = true;
    log_info("authRefresh",
             "ok ip=" + ip + " account_id=" + std::to_string(issued->snapshot.account_id) +
                 " session_id=" + issued->snapshot.session_id + " duration_ms=" +
                 std::to_string(duration_ms()));
    return refreshed;
}

ApiResponse handleAuthLogout(const std::string& cookie_header) {
    ApiResponse response;
    const std::string refresh_token = extract_refresh_cookie(cookie_header);
    if (!refresh_token.empty()) {
        auth::SessionManager::instance().revoke_by_refresh(
            Database::getInstance().gameDB(), refresh_token, "logout");
    }
    response.clear_refresh_cookie = true;
    response.no_store = true;
    response.data["logged_out"] = true;
    return response;
}

ApiResponse handleAuthLogoutAll(int64_t account_id) {
    ApiResponse response;
    auth::SessionManager::instance().revoke_all(
        Database::getInstance().gameDB(), account_id, "logout_all");
    response.clear_refresh_cookie = true;
    response.no_store = true;
    response.data["logged_out"] = true;
    return response;
}

ApiResponse handleAuthChangePassword(const json& body,
                                     const std::string& username,
                                     int64_t account_id,
                                     const std::string& current_session_id) {
    ApiResponse response;
    const std::string current_password = json_helpers::json_string_or_empty(body, "current_password");
    const std::string new_password = json_helpers::json_string_or_empty(body, "new_password");
    if (current_password.empty() || new_password.empty()) {
        response.error = "current_password and new_password required";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    std::string stored_hash;
    bool found = false;
    db << "SELECT password_hash FROM users WHERE LOWER(username) = LOWER(?)"
       << username
       >> [&](std::string hash) { stored_hash = std::move(hash); found = true; };
    if (!found || !verifyPassword(current_password, stored_hash)) {
        response.error = "invalid_credentials";
        response.http_status = 401;
        response.no_store = true;
        return response;
    }
    const std::string new_hash = hashPassword(new_password);
    db << "UPDATE users SET password_hash = ? WHERE id = ?" << new_hash << account_id;
    auth::SessionManager::instance().revoke_all_except(
        db, account_id, current_session_id, "password_change");
    response.no_store = true;
    response.data["password_changed"] = true;
    return response;
}

ApiResponse handleAuthSessions(int64_t account_id, const std::string& current_session_id) {
    ApiResponse response;
    const auto entries = auth::SessionManager::instance().list_sessions(
        Database::getInstance().gameDB(), account_id, current_session_id);
    json sessions = json::array();
    for (const auto& entry : entries) {
        sessions.push_back({{"session_id", entry.session_id},
                            {"created_at", entry.created_at},
                            {"last_used_at", entry.last_used_at},
                            {"user_agent", entry.user_agent},
                            {"ip", entry.ip},
                            {"current", entry.current}});
    }
    response.data["sessions"] = std::move(sessions);
    return response;
}

ApiResponse handleAuthRevokeSession(const json& body, int64_t account_id,
                                    const std::string& current_session_id) {
    ApiResponse response;
    const std::string target = json_helpers::json_string_or_empty(body, "session_id");
    if (target.empty()) {
        response.error = "session_id required";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    int64_t owner = 0;
    bool found = false;
    db << "SELECT account_id FROM user_sessions WHERE id = ? AND revoked_at IS NULL"
       << target
       >> [&](int64_t value) { owner = value; found = true; };
    if (!found || owner != account_id) {
        response.error = "session_not_found";
        return response;
    }
    auth::SessionManager::instance().revoke_session(db, target, "user_revoked");
    if (target == current_session_id) {
        response.clear_refresh_cookie = true;
    }
    response.no_store = true;
    response.data["revoked"] = true;
    return response;
}

// ASCII lowercase copy (used for case-insensitive name-pool comparisons).
static std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// Account-level adult flag (false for an unknown/absent username).
static bool user_is_adult(const std::optional<std::string>& username) {
    if (!username || username->empty()) return false;
    bool adult = false;
    auto& db = Database::getInstance().gameDB();
    db << "SELECT adult FROM users WHERE LOWER(username) = LOWER(?);" << *username
       >> [&](bool a) { adult = a; };
    return adult;
}

// PFP URL resolution (safe/custom layering) lives in AvatarUrl.hpp/.cpp so the
// chat system can share it; see that file for the model.

// Ownership check for character-profile handlers defined before the combat
// block's anonymous-namespace `verify_character_ownership` (which is declared
// later in this file and therefore not visible here). Same semantics.
static bool character_owned_by(const json& body,
                               const std::optional<std::string>& username,
                               int64_t& character_id, std::string& display_name) {
    if (!username) return false;
    const auto character_id_opt =
        json_helpers::try_json_field<int64_t>(body, "character_id");
    if (!character_id_opt || *character_id_opt == 0) return false;
    character_id = *character_id_opt;
    auto& db = Database::getInstance().gameDB();
    int owner_id = 0;
    int user_id = 0;
    db << "SELECT user_id FROM characters WHERE id = ?;" << character_id
       >> [&](int uid) { owner_id = uid; };
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username
       >> [&](int id) { user_id = id; };
    if (owner_id == 0 || owner_id != user_id) return false;
    db << "SELECT display_name FROM characters WHERE id = ?;" << character_id
       >> [&](std::string dn) { display_name = dn; };
    return true;
}

ApiResponse handleGetCharacter(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;

    int character_id = body.value("character_id", 0);
    if (character_id == 0) {
        response.error = "character_id required";
        return response;
    }

    auto identity = visibility::load_character_identity(character_id);
    if (!identity) {
        response.error = "character not found";
        return response;
    }
    const visibility::viewer_context viewer =
        username ? visibility::load_viewer_context(*username) : visibility::viewer_context{};
    response.data = visibility::project_character_identity(viewer, *identity);


    return response;
}

ApiResponse handleBuild(GameConfigCache& config_cache, const json& body,
                         const std::optional<std::string>& username,
                         const ClientInfo& client)
{
    ApiResponse response;

    std::string action = body.value("action", "create");

    // Map request action names to registry action types
    std::string registry_type = action;
    if (action == "create") registry_type = "build";

    GameLogic::ActionContext ctx(config_cache.snapshot());
    ctx.request_id = std::string(client.request_id);
    ctx.ip_address = std::string(client.real_ip);

    int character_id = body.value("character_id", 0);
    int fiefdom_id = body.value("fiefdom_id", 0);

    {
        auto& db = Database::getInstance().gameDB();
        if (character_id > 0) {
            std::string ownership_error;
            if (!character_owned_by(db, username, character_id, ownership_error)) {
                response.error = ownership_error;
                return response;
            }
            if (fiefdom_id == 0) {
                db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;" << character_id
                   >> [&](int id) { fiefdom_id = id; };
            }
        }
        if (fiefdom_id > 0) {
            int owner_character_id = 0;
            db << "SELECT owner_id FROM fiefdoms WHERE id = ?;" << fiefdom_id
               >> [&](int id) { owner_character_id = id; };
            std::string ownership_error;
            if (owner_character_id == 0 ||
                !character_owned_by(db, username, owner_character_id, ownership_error)) {
                response.error = "Fiefdom does not belong to this user";
                return response;
            }
            character_id = owner_character_id;
        }
        if (character_id == 0 && fiefdom_id == 0) {
            response.error = "character_id or fiefdom_id required";
            return response;
        }
    }

    ctx.requesting_character_id = character_id;
    ctx.requesting_fiefdom_id = fiefdom_id;

    auto& registry = GameLogic::ActionRegistry::getInstance();
    if (!registry.hasType(registry_type)) {
        response.error = "Invalid action: must be 'create', 'upgrade', 'demolish', 'move', 'upgrade_pond_type', or 'convert'";
        return response;
    }

    auto result = registry.validateAndExecute(registry_type, body, ctx);

    if (result.status == GameLogic::ActionStatus::OK) {
        response.data = result.result;
    } else {
        response.error = result.error_message + " (" + result.error_code + ")";
        response.error_code = result.error_code;
    }


    return response;
}

ApiResponse handleGetWorld(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;
    response.data["message"] = "getWorld endpoint received";
    return response;
}

ApiResponse handleGetFiefdom(GameConfigCache& config_cache, const json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client)
{
    ApiResponse response;

    int fiefdom_id = body.value("fiefdom_id", 0);

    // If character_id provided instead, look up fiefdom by character ownership
    if (fiefdom_id == 0 && body.contains("character_id")) {
        int character_id = body["character_id"].get<int>();
        auto& db = Database::getInstance().gameDB();
        db << "SELECT id FROM fiefdoms WHERE owner_id = ?;" << character_id
           >> [&](int fid) { fiefdom_id = fid; };
    }

    if (fiefdom_id == 0) {
        response.error = "fiefdom_id or character_id required";
        return response;
    }

    {
        auto& owner_db = Database::getInstance().gameDB();
        int owner_id = 0;
        owner_db << "SELECT owner_id FROM fiefdoms WHERE id = ?;" << fiefdom_id
                 >> [&](int id) { owner_id = id; };
        int user_id = 0;
        owner_db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username
                 >> [&](int id) { user_id = id; };
        if (owner_id == 0 || user_id == 0) {
            response.error = "fiefdom not found";
            return response;
        }
        int owner_user_id = 0;
        owner_db << "SELECT user_id FROM characters WHERE id = ?;" << owner_id
                 >> [&](int id) { owner_user_id = id; };
        if (owner_user_id != user_id) {
            response.error = "Fiefdom does not belong to this user";
            return response;
        }
    }

    bool include_buildings = body.value("include_buildings", false);
    bool include_officials = body.value("include_officials", false);
    bool include_heroes = body.value("include_heroes", false);
    bool include_combatants = body.value("include_combatants", false);

    auto& db = Database::getInstance().gameDB();
    int64_t last_update_time = 0;
    db << "SELECT last_update_time FROM fiefdoms WHERE id = ?;" << fiefdom_id
       >> [&](int64_t ts) { last_update_time = ts; };

    auto time_result = GameLogic::updateStateSince(config_cache, last_update_time, std::to_string(fiefdom_id));

    auto fiefdom_opt = FiefdomFetcher::fetchFiefdomById(
        fiefdom_id,
        include_buildings,
        include_officials,
        include_heroes,
        include_combatants
    );
    if (!fiefdom_opt.has_value()) {
        response.error = "fiefdom not found";
        return response;
    }

    FiefdomData& fiefdom = fiefdom_opt.value();
    response.data = fiefdom.toJson();

    // Merge per-fiefdom reserve overrides with economy.json defaults so the
    // client always sees the effective reserve for every resource.
    {
        json effective_reserves = json::object();
        auto economy_cfg = config_cache.getEconomyConfig();
        if (economy_cfg.contains("default_reserves") && economy_cfg["default_reserves"].is_object()) {
            for (auto& [res, val] : economy_cfg["default_reserves"].items()) {
                effective_reserves[res] = val;
            }
        }
        if (fiefdom.reserves.is_object()) {
            for (auto& [res, val] : fiefdom.reserves.items()) {
                effective_reserves[res] = val;
            }
        }
        response.data["reserves"] = effective_reserves;
    }

    auto report_it = time_result.economy_reports.find(fiefdom_id);
    if (report_it != time_result.economy_reports.end()) {
        response.data["economy_report"] = report_it->second;
    }

    // Per-building road-morale points (for client display). Only populated when
    // buildings were requested — the morale computation needs the footprints.
    if (include_buildings) {
        json road_morale = json::object();
        auto building_types = config_cache.getFiefdomBuildingTypes();
        auto road_points = Morale::computeRoadMoralePoints(building_types, fiefdom.buildings);
        for (const auto& [bld_id, points] : road_points) {
            if (points > 0.0) {
                road_morale[std::to_string(bld_id)] = points;
            }
        }
        response.data["road_morale"] = road_morale;
        // Conversion used by the economy tick: percent = points * multiplier *
        // 100. Sent so the client can display fractional bonuses (e.g. 2.1%).
        response.data["morale_production_multiplier"] =
            config_cache.getEconomyConfig().value("morale_production_multiplier", 0.02);

        // Derived household morale (computed, never stored): funded/unfunded
        // retinue + chapel buildings + recent battle results -> capped percent.
        {
            int morale_funded = 0, morale_unfunded = 0;
            db << "SELECT COALESCE(SUM(maintained),0), "
                  "COALESCE(SUM(CASE WHEN maintained = 0 THEN 1 ELSE 0 END),0) "
                  "FROM retinue_members WHERE character_id = ? AND is_knight = 0 AND status = 'active';"
               << fiefdom.owner_id
               >> [&](int f, int u) { morale_funded = f; morale_unfunded = u; };
            int64_t last_victory_ts = 0, last_defeat_ts = 0;
            db << "SELECT last_victory_ts, last_defeat_ts FROM fiefdoms WHERE id = ?;"
               << fiefdom_id
               >> [&](int64_t v, int64_t d) { last_victory_ts = v; last_defeat_ts = d; };
            const int64_t now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            const auto hm = Morale::computeHouseholdMorale(
                building_types, config_cache.getRetinueConfig(),
                fiefdom.buildings, morale_funded, morale_unfunded,
                now_ts, last_victory_ts, last_defeat_ts);
            response.data["household_morale"] = {
                {"percent", hm.percent},
                {"points", hm.points},
                {"chapel_points", hm.chapel_points},
                {"funded_members", hm.funded_count},
                {"unfunded_members", hm.unfunded_count},
                {"victory_decay", hm.victory_decay},
                {"defeat_decay", hm.defeat_decay}
            };
        }
    }

    // River cells + water power. The river is lazy-seeded from manor_river.json
    // templates (rotated per fiefdom) so existing fiefdoms get one too.
    {
        FiefdomFetcher::ensureFiefdomRiver(fiefdom_id, config_cache.getManorRiver());
        json river_cells = json::array();
        for (const auto& [rx, ry] : FiefdomFetcher::fetchRiverCells(fiefdom_id)) {
            json cell = json::array();
            cell.push_back(rx);
            cell.push_back(ry);
            river_cells.push_back(std::move(cell));
        }
        response.data["river_cells"] = river_cells;

        json water_power = json::object();
        json water_power_detail = json::object();
        if (include_buildings) {
            std::set<std::pair<int, int>> river_set;
            for (const auto& [rx, ry] : FiefdomFetcher::fetchRiverCells(fiefdom_id)) {
                river_set.insert({rx, ry});
            }
            auto building_types = config_cache.getFiefdomBuildingTypes();
            auto wp = Water::computeWaterPower(building_types, fiefdom.buildings, river_set);
            for (const auto& [bld_id, ok] : wp.powered) {
                water_power[std::to_string(bld_id)] = ok;
            }
            json powered_by = json::object();
            for (const auto& [bld_id, pond_id] : wp.powered_by) {
                powered_by[std::to_string(bld_id)] = pond_id;
            }
            json pond_load = json::object();
            for (const auto& [pond_id, load] : wp.pond_load) {
                pond_load[std::to_string(pond_id)] = load;
            }
            water_power_detail["powered_by"] = powered_by;
            water_power_detail["pond_load"] = pond_load;
        }
        response.data["water_power"] = water_power;
        response.data["water_power_detail"] = water_power_detail;
    }

    // Arable land (abstract resource limiting manor growth). Total scales with
    // the manor (home-base) level; used is the sum of each building's acres.
    // When buildings were already fetched, use the in-memory accounting and add
    // zero queries to this response.
    {
        json arable = json::object();
        if (include_buildings) {
            arable["total"] = GameLogic::Validation::getTotalArableAcresForManor(
                config_cache.snapshot(), fiefdom.manor_level);
            arable["used"] = GameLogic::Validation::getUsedArableAcres(
                config_cache.snapshot(), fiefdom.buildings);
            arable["available"] = GameLogic::Validation::getAvailableArableAcres(
                config_cache.snapshot(), fiefdom.manor_level, fiefdom.buildings);
        } else {
            arable["total"] = GameLogic::Validation::getTotalArableAcres(config_cache.snapshot(), fiefdom_id);
            arable["used"] = GameLogic::Validation::getUsedArableAcres(config_cache.snapshot(), fiefdom_id);
            arable["available"] =
                GameLogic::Validation::getAvailableArableAcres(config_cache.snapshot(), fiefdom_id);
        }
        response.data["arable_land"] = std::move(arable);
    }

    // Forest land (off-map resource limiting the wood producers). Scales with
    // manor level like arable; used is the sum of each wood producer's acres.
    {
        json forest = json::object();
        if (include_buildings) {
            forest["total"] = GameLogic::Validation::getTotalForestAcresForManor(
                config_cache.snapshot(), fiefdom.manor_level);
            forest["used"] = GameLogic::Validation::getUsedForestAcres(
                config_cache.snapshot(), fiefdom.buildings);
            forest["available"] = GameLogic::Validation::getAvailableForestAcres(
                config_cache.snapshot(), fiefdom.manor_level, fiefdom.buildings);
        } else {
            forest["total"] = GameLogic::Validation::getTotalForestAcres(config_cache.snapshot(), fiefdom_id);
            forest["used"] = GameLogic::Validation::getUsedForestAcres(config_cache.snapshot(), fiefdom_id);
            forest["available"] =
                GameLogic::Validation::getAvailableForestAcres(config_cache.snapshot(), fiefdom_id);
        }
        response.data["forest_land"] = std::move(forest);
    }


    return response;
}

ApiResponse handleSally(GameConfigCache& config_cache, const json& body,
                        const std::optional<std::string>& username,
                        const ClientInfo& client)
{
    ApiResponse response;
    response.data["message"] = "sally endpoint received";
    return response;
}

ApiResponse handleCampaign(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;
    response.data["message"] = "campaign endpoint received";
    return response;
}

ApiResponse handleHunt(GameConfigCache& config_cache, const json& body,
                       const std::optional<std::string>& username,
                       const ClientInfo& client)
{
    ApiResponse response;
    response.data["message"] = "hunt endpoint received";
    return response;
}

// Defined later in this file; used by the safe-name allocator below.
static std::string lower_ascii(std::string value);

// True when `safe_name` is `base` or `base` plus an allocator suffix
// (`base1`, `base-2`, ...). Used to keep an existing safe name when the player
// saves the same word pair from Profile.
static bool safe_name_has_word_base(const std::string& safe_name, const std::string& base) {
    const std::string safe = lower_ascii(safe_name);
    const std::string wanted = lower_ascii(base);
    if (safe == wanted) return true;
    if (safe.size() <= wanted.size() || safe.compare(0, wanted.size(), wanted) != 0) {
        return false;
    }
    std::string suffix = safe.substr(wanted.size());
    if (!suffix.empty() && suffix.front() == '-') suffix.erase(suffix.begin());
    if (suffix.empty()) return false;
    for (unsigned char c : suffix) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

// Atomically allocates a case-insensitively unique safe display name. The
// registry row is the lock; suffix 1 is the base name, suffix N > 1 is
// "<base>-N". The character unique index remains the final guard.
static std::string allocate_safe_display_name(sqlite::database& db, const std::string& base) {
    const std::string key = lower_ascii(base);
    int suffix = 1;
    db << "INSERT INTO safe_name_registry (base_key, base_display, next_suffix) "
          "VALUES (?, ?, 1) "
          "ON CONFLICT (base_key) DO UPDATE "
          "SET next_suffix = safe_name_registry.next_suffix + 1 "
          "RETURNING next_suffix"
       << key << base
       >> [&](int value) { suffix = value; };
    if (suffix <= 1) return base;
    return base + "-" + std::to_string(suffix);
}

ApiResponse handleCreateAccount(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;

    std::string new_username = json_helpers::json_string_or_empty(body, "username");
    std::string password = json_helpers::json_string_or_empty(body, "password");
    std::string invitation_code = json_helpers::json_string_or_empty(body, "invitation_code");

    // The account-creation rate limiter is config-driven and in-memory. It
    // applies in every registration mode (including `off`).
    const registration_settings registration =
        parse_registration_settings(config_cache.getRegistrationConfig());
    {
        std::int64_t retry_after_seconds = 0;
        const std::int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                                        .count();
        if (!registration_rate_limiter::instance().allow(
                client, registration.rate_limit, now_ms, retry_after_seconds)) {
            response.error = "rate_limited";
            response.data["retry_after_seconds"] = retry_after_seconds;
            return response;
        }
    }

    // Interface / display language, chosen at first launch. Shape-validated and
    // stored on the account; missing text dirs fall back to English downstream.
    std::string language = body.value("language", "en");
    if (language.empty() || language.size() > 12) {
        language = "en";
    } else {
        for (char c : language) {
            const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                 (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!allowed) {
                language = "en";
                break;
            }
        }
    }

    std::cout << "[DEBUG] handleCreateAccount: starting for user=" << new_username << std::endl;

    if (new_username.empty() || password.empty()) {
        std::cout << "[DEBUG] handleCreateAccount: empty username or password" << std::endl;
        response.error = "username and password required";
        return response;
    }

    // Account creation always starts non-adult. Self-service 18+ verification is
    // requested from the character-creation page or Profile; the removed
    // creation-time Digital Credentials design is preserved in
    // docs/adult_verification.md.
    //
    // Test-harness-only escape hatch. It is enabled only when the server is in
    // bounded test mode AND the environment explicitly opts in. It is never
    // available on a normal server start, so no client can self-assert adulthood
    // in production.
    const bool test_adult_request = body.value("adult", false);
    const char* test_adult_env = std::getenv("RAVENEST_TEST_ADULT_ACCOUNTS");
    const bool test_adult_allowed =
        (g_test_num_requests > 0 || g_test_timeout_seconds > 0) &&
        test_adult_env != nullptr && std::string(test_adult_env) == "1";
    const bool adult = test_adult_request && test_adult_allowed;

    std::cout << "[DEBUG] handleCreateAccount: passed validation checks" << std::endl;

    // Resolve the invitation gate before touching the database. `off` ignores
    // any supplied code; global/invite_only require a valid one.
    const registration_code_resolution registration_code =
        resolve_registration_code(registration, invitation_code);
    if (!registration_code.ok) {
        response.error = registration_code.error.empty()
                             ? "invalid_invitation_code"
                             : registration_code.error;
        return response;
    }
    const std::optional<std::string> invitation_code_id =
        registration_code.kind == registration_code_kind::individual_code
            ? std::optional<std::string>(registration_code.invitation_code_id)
            : std::optional<std::string>();

    std::string existing;
    try {
        std::cout << "[DEBUG] handleCreateAccount: calling Database::getInstance().gameDB()..." << std::endl;
        auto& db = Database::getInstance().gameDB();
        std::cout << "[DEBUG] handleCreateAccount: gameDB() OK, checking username uniqueness..." << std::endl;
        db << "SELECT username FROM users WHERE LOWER(username) = LOWER(?);"
           << new_username
           >> [&](std::string u) { existing = u; };
        std::cout << "[DEBUG] handleCreateAccount: SELECT username check done, existing=" << (existing.empty() ? "(none)" : existing) << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[DEBUG] handleCreateAccount: SELECT/gameDB exception type=" << typeid(e).name() << " what=" << e.what() << std::endl;
        log_error("handleCreateAccount",
            std::string("SELECT/gameDB exception: type=") + typeid(e).name() +
            " what=" + e.what());
        response.error = std::string("Account creation failed: ") + e.what();
        return response;
    }

    if (!existing.empty()) {
        std::cout << "[DEBUG] handleCreateAccount: username already exists" << std::endl;
        response.error = "Username already exists";
        return response;
    }

    std::cout << "[DEBUG] handleCreateAccount: adult=" << adult << std::endl;

    std::string password_hash;
    try {
        std::cout << "[DEBUG] handleCreateAccount: hashing password..." << std::endl;
        password_hash = hashPassword(password);
        std::cout << "[DEBUG] handleCreateAccount: password hashing done" << std::endl;
    } catch (const std::exception& e) {
        std::cerr << "[DEBUG] handleCreateAccount: password hash exception type=" << typeid(e).name() << " what=" << e.what() << std::endl;
        log_error("handleCreateAccount", std::string("Password hashing failed: ") + e.what());
        response.error = std::string("Password hashing failed: ") + e.what();
        return response;
    }

    int user_id = 0;

    std::cout << "[DEBUG] handleCreateAccount: starting DB writes..." << std::endl;

    {
        std::cout << "[DEBUG] handleCreateAccount: getting gameDB() for writes..." << std::endl;
        auto& db = Database::getInstance().gameDB();
        std::cout << "[DEBUG] handleCreateAccount: gameDB() OK for writes" << std::endl;
        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        auto rollback = [&]() {
            try {
                db << "ROLLBACK;";
            } catch (const std::exception&) {
            }
        };

        try {
            db << "BEGIN IMMEDIATE;";
        } catch (const std::exception& e) {
            log_error("handleCreateAccount", std::string("BEGIN failed: ") + e.what());
            response.error = std::string("Account creation failed: ") + e.what();
            return response;
        }

        // Step 1: insert user
        {
            std::string sql = "INSERT INTO users (username, password_hash, created_at, adult, "
                              "adult_verified_at, adult_verification_method, language, "
                              "invitation_code_id) "
                              "VALUES (?, ?, ?, ?, ?, ?, ?, ?)";
            std::cout << "[DEBUG] handleCreateAccount: Step 1 - INSERT user" << std::endl;
            log_sql("handleCreateAccount", sql);
            try {
                db << sql << new_username << password_hash << now << (adult ? 1 : 0)
                   << (adult ? now : 0)
                   << (adult ? std::optional<std::string>("test_only")
                             : std::optional<std::string>())
                   << language << invitation_code_id;
                std::cout << "[DEBUG] handleCreateAccount: Step 1 done" << std::endl;
            } catch (const std::exception& e) {
                rollback();
                std::cerr << "[DEBUG] handleCreateAccount: Step 1 exception type=" << typeid(e).name() << " what=" << e.what() << std::endl;
                log_error("handleCreateAccount",
                    std::string("Step 1 (insert user) exception: type=") + typeid(e).name() +
                    " what=" + e.what());
                const std::string message = e.what();
                if (message.find("invitation_code_id") != std::string::npos) {
                    // Another request redeemed the same code between our
                    // lookup and this insert. The unique index is the guard.
                    response.error = "invalid_invitation_code";
                } else if (message.find("users.username") != std::string::npos) {
                    response.error = "Username already exists";
                } else {
                    response.error = std::string("Account creation failed: ") + message;
                }
                return response;
            }
        }

        user_id = db.last_insert_rowid();
        std::cout << "[DEBUG] handleCreateAccount: user_id=" << user_id << std::endl;

        try {
            db << "COMMIT;";
        } catch (const std::exception& e) {
            rollback();
            log_error("handleCreateAccount", std::string("COMMIT failed: ") + e.what());
            response.error = std::string("Account creation failed: ") + e.what();
            return response;
        }

        // The redemption ledger (users.invitation_code_id) is already
        // committed. Marking the invite row used is bookkeeping; if it fails,
        // is_redeemed_in_game() still makes the code unusable.
        if (invitation_code_id) {
            std::string mark_error;
            if (!InvitationStore::instance().mark_used(
                    *invitation_code_id, user_id, now, mark_error)) {
                std::cerr << "Warning: failed to mark invitation code used: "
                          << mark_error << std::endl;
            }
        }

        std::cout << "[DEBUG] handleCreateAccount: creating session..." << std::endl;
        std::string ip = std::string(client.real_ip);
        std::string session_error;
        auto issued = auth::SessionManager::instance().create_session(
            db, user_id, new_username, adult, language, ip, std::string(), session_error);
        if (!issued) {
            response.error = session_error.empty() ? "session_failed" : session_error;
            return response;
        }

        response.data["user_id"] = user_id;
        response.data["username"] = new_username;
        response.data["adult"] = adult;
        response.data["language"] = language;
        response.data["characters"] = std::vector<json>{};
        response.session = api_session{issued->access_token};
        response.refresh_token = issued->refresh_token;
        response.no_store = true;
    }

    std::cout << "[DEBUG] handleCreateAccount: complete for user=" << new_username << std::endl;
    return response;
}

ApiResponse handleCreateCharacter(GameConfigCache& config_cache, const json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client)
{
    (void)config_cache;
    (void)client;

    ApiResponse response;
    if (!username || username->empty()) {
        response.needs_auth = true;
        return response;
    }

    const std::string word1 = json_helpers::json_string_or_empty(body, "word1");
    const std::string word2 = json_helpers::json_string_or_empty(body, "word2");
    const std::string sex = json_helpers::json_string_or_empty(body, "sex");

    if (word1.empty() || word2.empty()) {
        response.error = "word1 and word2 required for safe display name";
        return response;
    }
    if (sex.empty()) {
        response.error = "sex_required";
        return response;
    }
    if (sex != "male" && sex != "female") {
        response.error = "invalid_sex";
        return response;
    }

    const visibility::viewer_context viewer = visibility::load_viewer_context(*username);
    if (viewer.account_id <= 0) {
        response.needs_auth = true;
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    auto rollback = [&]() {
        try {
            db << "ROLLBACK;";
        } catch (const std::exception&) {
        }
    };

    int64_t character_id = 0;
    bool committed = false;
    try {
        db << "BEGIN IMMEDIATE;";

        const auto generated_name = SafeNameGenerator::getInstance().generateSafeDisplayName(
            word1, word2, *username);
        if (!generated_name) {
            rollback();
            response.error = "Invalid word1 or word2 - words must exist in safe word lists";
            return response;
        }

        const std::string safe_display_name = allocate_safe_display_name(db, *generated_name);
        const std::string sql =
            "INSERT INTO characters (user_id, display_name, safe_display_name, level, sex) "
            "VALUES (?, ?, ?, 1, ?);";
        log_sql("handleCreateCharacter", sql);
        db << sql << viewer.account_id << safe_display_name << safe_display_name << sex;
        character_id = db.last_insert_rowid();

        player_state_db::create_player_game_state(db, character_id);
        db << "COMMIT;";
        committed = true;
    } catch (const std::exception& e) {
        if (!committed) rollback();
        log_error("handleCreateCharacter",
                  std::string("character creation failed: type=") + typeid(e).name() +
                      " what=" + e.what());
        response.error = std::string("character_create_failed: ") + e.what();
        return response;
    }

    std::vector<int64_t> character_ids;
    db << "SELECT id FROM characters WHERE user_id = ? ORDER BY id;"
       << viewer.account_id
       >> [&](int64_t id) { character_ids.push_back(id); };
    auth::SessionManager::instance().update_character_ids(viewer.account_id, character_ids);

    const auto identity = visibility::load_character_identity(character_id);
    if (!identity) {
        response.error = "character_create_failed: identity_missing";
        return response;
    }

    visibility::viewer_context self_viewer = viewer;
    self_viewer.character_id = character_id;
    response.data = visibility::project_character_identity_for_self(self_viewer, *identity);
    return response;
}

ApiResponse handleUpdateUserProfile(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    ApiResponse response;

    if (!username || username->empty()) {
        response.error = "authentication required";
        return response;
    }

    if (body.contains("adult")) {
        // Adult status is customer-service/digital-credential verified and may
        // never be self-assigned by the client.
        response.error = "adult_status_managed";
        return response;
    }

    auto& db = Database::getInstance().gameDB();

    int user_id = 0;
    bool adult = false;
    db << "SELECT id, adult FROM users WHERE LOWER(username) = LOWER(?);"
       << *username
       >> [&](int id, bool value) {
              user_id = id;
              adult = value;
          };

    if (user_id == 0) {
        response.error = "user not found";
        return response;
    }

    if (body.contains("language") && body["language"].is_string()) {
        std::string language = body["language"].get<std::string>();
        if (language.empty() || language.size() > 12) {
            response.error = "invalid_language";
            return response;
        }
        for (char c : language) {
            const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                 (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!allowed) {
                response.error = "invalid_language";
                return response;
            }
        }
        db << "UPDATE users SET language = ? WHERE id = ?;" << language << user_id;
        auth::SessionManager::instance().update_language(user_id, language);
        response.data["language"] = language;
    }

    response.data["adult"] = adult;
    response.data["adult_status_managed"] = true;


    return response;
}

ApiResponse handleUpdateCharacterProfile(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    ApiResponse response;

    int character_id = body.value("character_id", 0);
    if (character_id == 0) {
        response.error = "character_id required";
        return response;
    }

    std::string custom_display_name = trim_ascii(json_helpers::json_string_or_empty(body, "display_name"));
    std::string word1 = trim_ascii(json_helpers::json_string_or_empty(body, "word1"));
    std::string word2 = trim_ascii(json_helpers::json_string_or_empty(body, "word2"));
    const bool clear_custom_display_name = body.value("clear_display_name", false);
    const bool word1_present = !word1.empty();
    const bool word2_present = !word2.empty();
    const bool regenerate_safe_name = word1_present && word2_present;

    if (word1_present != word2_present) {
        response.error = "word1 and word2 required to change safe name";
        return response;
    }
    if (!custom_display_name.empty() && clear_custom_display_name) {
        response.error = "display_name and clear_display_name are mutually exclusive";
        return response;
    }
    if (custom_display_name.size() > 64) {
        response.error = "display_name_too_long";
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    auto identity = visibility::load_character_identity(character_id);
    if (!identity) {
        response.error = "character not found";
        return response;
    }

    int authenticated_user_id = 0;
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username
       >> [&](int id) { authenticated_user_id = id; };
    if (authenticated_user_id == 0 || authenticated_user_id != identity->account_id) {
        response.error = "Character does not belong to this user";
        return response;
    }

    if (!identity->owner_is_adult &&
        (!custom_display_name.empty() || clear_custom_display_name)) {
        response.error = "display_name can only be set if account is adult";
        return response;
    }

    const bool any_name_change = regenerate_safe_name || !custom_display_name.empty() ||
                                 clear_custom_display_name;
    if (any_name_change && identity->name_locked) {
        response.error = "name_locked";
        return response;
    }

    if (any_name_change) {
        try {
            db << "BEGIN;";

            std::string new_safe = identity->safe_display_name;
            const bool follows_safe_name =
                identity->custom_display_name == identity->safe_display_name;

            if (regenerate_safe_name) {
                auto& safe_names = SafeNameGenerator::getInstance();
                if (!safe_names.isValidWord(word1, 1) || !safe_names.isValidWord(word2, 2)) {
                    db << "ROLLBACK;";
                    response.error =
                        "Invalid word1 or word2 - words must exist in safe word lists";
                    return response;
                }
                const std::string word_base = word1 + word2;
                if (!safe_name_has_word_base(identity->safe_display_name, word_base)) {
                    std::optional<std::string> safe_name_opt =
                        safe_names.generateSafeDisplayName(
                            word1, word2, *username, character_id);
                    if (!safe_name_opt) {
                        db << "ROLLBACK;";
                        response.error =
                            "Invalid word1 or word2 - words must exist in safe word lists";
                        return response;
                    }
                    new_safe = *safe_name_opt;
                    if (lower_ascii(new_safe) != lower_ascii(identity->safe_display_name)) {
                        new_safe = allocate_safe_display_name(db, new_safe);
                    }
                }
                if (new_safe != identity->safe_display_name) {
                    db << "UPDATE characters SET safe_display_name = ? WHERE id = ?;"
                       << new_safe << character_id;
                }
            }

            std::string target_display_name = identity->custom_display_name;
            if (!custom_display_name.empty()) {
                target_display_name = custom_display_name;
            } else if (clear_custom_display_name) {
                target_display_name = new_safe;
            } else if (regenerate_safe_name && follows_safe_name) {
                target_display_name = new_safe;
            }

            if (target_display_name != identity->custom_display_name) {
                // Record the prior name so an admin can force a revert later.
                db << "INSERT INTO character_identity_history "
                      "(character_id, kind, value, changed_at) VALUES (?, 'name', ?, ?);"
                   << character_id << identity->custom_display_name
                   << static_cast<long long>(std::time(nullptr));
                db << "UPDATE characters SET display_name = ? WHERE id = ?;"
                   << target_display_name << character_id;
            }

            db << "COMMIT;";
        } catch (const std::exception& e) {
            try {
                db << "ROLLBACK;";
            } catch (const std::exception&) {
            }
            response.error = std::string("Character profile update failed: ") + e.what();
            return response;
        }
    }

    auto updated_identity = visibility::load_character_identity(character_id);
    if (!updated_identity) {
        response.error = "character not found";
        return response;
    }
    visibility::viewer_context viewer = visibility::load_viewer_context(*username);
    viewer.character_id = character_id;
    response.data = visibility::project_character_identity_for_self(viewer, *updated_identity);


    return response;
}

ApiResponse handleGetGameInfo(GameConfigCache& config_cache, const json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client)
{
    ApiResponse response;

    auto& img_cache = ImageCache::getInstance();

    nlohmann::json configs;
    nlohmann::json images;

    if (body.contains("filters") && body["filters"].is_object()) {
        const json& filters = body["filters"];

        nlohmann::json filtered_configs = json::object();
        nlohmann::json filtered_images = json::object();

        if (filters.contains("asset_types") && filters["asset_types"].is_array()) {
            for (const auto& type : filters["asset_types"]) {
                std::string asset_type = type.get<std::string>();

                if (asset_type == "damage_types") {
                    filtered_configs["damage_types"] = config_cache.getDamageTypes();
                } else if (asset_type == "fiefdom_building_types") {
                    // Strip internal design notes (`descriptions`) from the
                    // building configs — they never reach the client.
                    json bf_cfgs = json::array();
                    const auto building_types_cfg = config_cache.getFiefdomBuildingTypes();
                    for (const auto& entry : *building_types_cfg) {
                        json cfg = entry;
                        if (cfg.is_object()) {
                            for (auto b_it = cfg.begin(); b_it != cfg.end(); ++b_it) {
                                if (b_it.value().is_object()) {
                                    b_it.value().erase("descriptions");
                                    building_images::prepare_client_building_config(
                                        b_it.value(), g_images_dir);
                                }
                            }
                        }
                        bf_cfgs.push_back(std::move(cfg));
                    }
                    filtered_configs["fiefdom_building_types"] = std::move(bf_cfgs);
                } else if (asset_type == "player_combatants") {
                    filtered_configs["player_combatants"] = config_cache.getPlayerCombatants();
                } else if (asset_type == "enemy_combatants") {
                    filtered_configs["enemy_combatants"] = config_cache.getEnemyCombatants();
                } else if (asset_type == "heroes") {
                    filtered_configs["heroes"] = config_cache.getHeroes();
                } else if (asset_type == "fiefdom_officials") {
                    filtered_configs["fiefdom_officials"] = config_cache.getFiefdomOfficials();
                } else if (asset_type == "wall_config") {
                    filtered_configs["wall_config"] = config_cache.getWallConfig();
                } else if (asset_type == "buildings") {
                    filtered_images["buildings"] = img_cache.getImagesByType("buildings");
                } else if (asset_type == "combatants") {
                    filtered_images["combatants"] = img_cache.getImagesByType("combatants");
                } else if (asset_type == "heroes") {
                    filtered_images["heroes"] = img_cache.getImagesByType("heroes");
                } else if (asset_type == "portraits") {
                    filtered_images["portraits"] = img_cache.getImagesByType("portraits");
                }
            }
        }

        if (filters.contains("asset_ids") && filters["asset_ids"].is_array()) {
            std::vector<std::string> ids;
            for (const auto& id : filters["asset_ids"]) {
                ids.push_back(id.get<std::string>());
            }
            filtered_images = img_cache.getImagesByIds(ids);
        }

        configs = filtered_configs;
        images = filtered_images;

        if (images.is_null() || images.empty()) {
            images = json::object();
        }
    } else {
        configs = config_cache.getAllConfigs();
        if (configs.contains("fiefdom_building_types") &&
            configs["fiefdom_building_types"].is_array()) {
            for (auto& entry : configs["fiefdom_building_types"]) {
                if (!entry.is_object()) continue;
                for (auto b_it = entry.begin(); b_it != entry.end(); ++b_it) {
                    if (b_it.value().is_object()) {
                        building_images::prepare_client_building_config(
                            b_it.value(), g_images_dir);
                    }
                }
            }
        }
        images = img_cache.getImages();
    }

    response.data["configs"] = configs;
    response.data["images"] = images;


    return response;
}

ApiResponse handleGetPlayerState(GameConfigCache& config_cache, const json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
        auto state = player_state_db::get_player_game_state(db, character_id);

        // Phase transition recovery: all levels done but game phase stuck
        if (state.game_phase == "initial_mission") {
            auto now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            if (!player_state_db::get_next_incomplete_level(db, character_id, "weeding", 9) ||
                !player_state_db::get_next_incomplete_level(db, character_id, "tower_defense", 9)) {
                player_state_db::earn_land_patent(db, character_id, now_ts);
                player_state_db::clear_current_mini_game(db, character_id, now_ts);
                state = player_state_db::get_player_game_state(db, character_id);
            }
        }

        auto now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        // Lazy freehold → freehold_qualified transition. The qualification is
        // monotonic (manor level + RTS milestones), so checking on state fetch
        // covers both the manor-upgrade and combat paths without a background job.
        const auto mesne_lord_reqs = progression::parse_mesne_lord_requirements(config_cache.getProgression());
        if (state.game_phase == "freehold") {
            if (progression::check_freehold_qualification(db, character_id, now_ts, mesne_lord_reqs)) {
                state = player_state_db::get_player_game_state(db, character_id);
            }
        }

        // Available activities — phase-based access control, plus tenure- and
        // content-derived entries (manor when a fiefdom exists, letters when any
        // have been received, honor while a qualified freeholder).
        // TODO: replace with config-driven logic for monthly pass etc.
        auto base_activities = [](const std::string& phase) -> std::vector<std::string> {
            if (phase == "initial_mission")
                return {"tasks", "profile", "chat"};
            if (phase == "land_patent")
                return {"tasks", "profile", "land_patent", "chat", "combat"};
            if (phase == "baron_track")
                return {"tasks", "profile", "chat", "combat"};
            if (phase == "baron_right")
                return {"tasks", "profile", "chat", "tournament", "combat"};
            if (phase == "freehold" || phase == "freehold_qualified")
                return {"tasks", "profile", "chat", "tournament", "adventure", "combat"};
            if (phase == "sandbox")
                return {"tasks", "manor", "profile", "chat", "tournament", "adventure", "combat"};
            return {"tasks", "profile", "chat"};  // fallback
        };
        std::vector<std::string> activities = base_activities(state.game_phase);
        auto ensure_activity = [&](const std::string& id) {
            if (std::find(activities.begin(), activities.end(), id) == activities.end()) {
                activities.push_back(id);
            }
        };
        if (progression::has_fiefdom(db, character_id)) ensure_activity("manor");
        if (letters::has_any_letter(db, character_id)) ensure_activity("letters");
        if (state.game_phase == "freehold_qualified") ensure_activity("honor");

        // Barony membership (drives the hub's Barony panel / leave action).
        int member_barony_id = 0;
        std::string member_role;
        db << "SELECT barony_id, role FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int b, std::string r) { member_barony_id = b; member_role = r; };
        if (member_barony_id != 0) {
            ensure_activity("barony");
            // Baron promotion is evaluated lazily (fixing the old gap where it
            // only ran when someone joined): once a member's manor reaches the
            // threshold, the barony can be promoted on the next state fetch.
            if (progression::get_manor_level(db, character_id) >= 3) {
                checkBaronPromotion(member_barony_id);
            }
        }
        // Staff is a separate authorization domain from chat roles. The hub
        // card and support/notification utilities are server-driven.
        const staff::staff_context staff_ctx = staff::context_for_username(username);
        const int64_t account_id = staff::account_id_for_username(*username).value_or(0);
        if (staff_ctx.is_staff()) {
            ensure_activity("staff");
        }
        state.available_activities = activities;
        response.data = state.toJson();
        response.data["campaign_switch"] = build_campaign_switch_state(
            db, character_id, state, config_cache.getProgression());
        response.data["is_staff"] = staff_ctx.is_staff();
        response.data["unread_notifications"] =
            staff::StaffStore::instance().unread_notifications(account_id);
        response.data["unread_support"] =
            staff::StaffStore::instance().unread_tickets_for_player(account_id);
        response.data["support_locked"] = staff::account_is_support_locked(account_id);

        // Invitation utility visibility. Only computed when player generation
        // is actually available, so `off`/global mode never opens invites.db
        // during hub state polling.
        try {
            const registration_settings registration =
                parse_registration_settings(config_cache.getRegistrationConfig());
            const invitation_allowance invite_allowance =
                get_invitation_allowance(account_id, registration);
            if (invite_allowance.enabled) {
                response.data["invitations"] = {
                    {"enabled", true},
                    {"can_generate", invite_allowance.can_generate},
                    {"daily_remaining", invite_allowance.daily_remaining},
                    {"lifetime_remaining", invite_allowance.lifetime_remaining},
                };
            } else {
                response.data["invitations"] = {
                    {"enabled", false},
                    {"can_generate", false},
                    {"daily_remaining", 0},
                    {"lifetime_remaining", 0},
                };
            }
        } catch (const std::exception& e) {
            // A broken/removed invites.db must not break the hub. Hide the
            // utility; the dedicated invitation endpoints surface the error.
            log_error("handleGetPlayerState", std::string("invitation status: ") + e.what());
            response.data["invitations"] = {
                {"enabled", false},
                {"can_generate", false},
                {"daily_remaining", 0},
                {"lifetime_remaining", 0},
            };
        }

        // Flag for client: land patent needs acknowledgment
        if (state.game_phase == "land_patent" && !state.land_patent_acknowledged) {
            response.data["land_patent_earned"] = true;
        }

        // Barony membership summary (viewer-relative name + role + headcount).
        if (member_barony_id != 0) {
            visibility::barony_identity barony;
            barony.id = member_barony_id;
            db << "SELECT COALESCE(safe_name_id, ''), COALESCE(safe_tag_ids, '[]'), "
                  "COALESCE(name, ''), COALESCE(description, ''), accepts_minors "
                  "FROM baronies WHERE id = ?;"
               << member_barony_id
               >> [&](std::string safe_name_id, std::string safe_tag_ids,
                      std::string custom_name, std::string description, int accepts_minors) {
                      barony.safe_name_id = std::move(safe_name_id);
                      for (const auto& tag : json_helpers::parse_json_array_or_empty(safe_tag_ids)) {
                          if (tag.is_string()) {
                              barony.safe_tag_ids.push_back(tag.get<std::string>());
                          }
                      }
                      barony.custom_name = std::move(custom_name);
                      barony.custom_description = std::move(description);
                      barony.accepts_minors = accepts_minors != 0;
                  };
            int member_count = 0;
            db << "SELECT COUNT(*) FROM barony_members WHERE barony_id = ?;"
               << member_barony_id >> [&](int c) { member_count = c; };
            barony.member_count = member_count;
            visibility::viewer_context viewer = visibility::load_viewer_context(*username);
            json projected = visibility::project_barony(config_cache, viewer, barony);
            projected["role"] = member_role;
            response.data["barony"] = std::move(projected);
        }

        // Letters: the hub shows the overlay for the oldest unread letter and a
        // Letters button once any letter has been received.
        response.data["has_letters"] = letters::has_any_letter(db, character_id);
        if (auto unread = letters::oldest_unread_letter(db, character_id)) {
            response.data["unread_letter"] = {
                {"id", unread->id},
                {"letter_key", unread->letter_key}
            };
        }

        // Barony join cooldown (0 when the character never left a barony).
        int64_t barony_left_at = 0;
        db << "SELECT barony_left_at FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](int64_t v) { barony_left_at = v; };
        response.data["barony_join_cooldown_until"] =
            barony_left_at > 0
                ? barony_left_at + progression::join_cooldown_seconds(config_cache.getProgression())
                : 0;

    } catch (const std::exception& e) {
        log_error("handleGetPlayerState", e.what());
        response.error = std::string("Failed to get player state: ") + e.what();
    }

    return response;
}

static void resolve_td_image_urls(nlohmann::json& entries, const std::string& category) {
    if (!entries.is_object()) return;

    for (auto& [id, entry] : entries.items()) {
        if (!entry.is_object()) continue;
        std::string img = json_helpers::json_string_or_empty(entry, "image_file");
        if (img.empty()) img = id;
        entry["image_url"] = "/images/tower_defense/" + category + "/" + img;
    }
}

/** Thread-local RNG for procedural generation. */
static std::mt19937& get_rng() {
    static thread_local std::mt19937 rng(std::random_device{}());
    return rng;
}

/**
 * Deterministic FNV-1a hash of a string, used to seed a per-user RNG.
 *
 * std::hash is implementation-defined and may differ across runs/platforms, so
 * it cannot give a user a stable shuffle order. FNV-1a is fixed and portable.
 */
static uint32_t stable_string_seed(const std::string& value) {
    uint32_t hash = 2166136261u;
    for (unsigned char c : value) {
        hash ^= c;
        hash *= 16777619u;
    }
    return hash;
}

/** Random integer in [min, max] inclusive. */
static int random_int(int min, int max) {
    if (min > max) std::swap(min, max);
    if (min == max) return min;
    std::uniform_int_distribution<int> dist(min, max);
    return dist(get_rng());
}

/** Random double in [0, val). */
static double random_double(double val) {
    if (val <= 0.0) return 0.0;
    std::uniform_real_distribution<double> dist(0.0, val);
    return dist(get_rng());
}

/** Spawn-point selection mode for a TD wave-template group. */
enum class td_spawn_point_mode { single, each };

/** Returns a group's spawn_point_mode ("each" or default "single"). */
static td_spawn_point_mode td_group_spawn_point_mode(const json& group) {
    if (group.is_object() && group.contains("spawn_point_mode") &&
        group["spawn_point_mode"].is_string() &&
        group["spawn_point_mode"].get<std::string>() == "each") {
        return td_spawn_point_mode::each;
    }
    return td_spawn_point_mode::single;
}

static int resolve_range(const json& range_obj);
static std::pair<int, int> resolve_range_bounds(const json& range_obj);

/** Builds one resolved schedule entry from a template group (fresh sample). */
static json td_build_schedule_entry(
    const std::string& enemy_id,
    const json& group)
{
    json entry;
    entry["enemy_id"] = enemy_id;
    entry["count"] = resolve_range(group["count"]);
    entry["interval_ms"] = resolve_range(group["interval_ms"]);
    const std::pair<int, int> interval_bounds =
        resolve_range_bounds(group["interval_ms"]);
    entry["interval_ms_min"] = interval_bounds.first;
    entry["interval_ms_max"] = interval_bounds.second;
    entry["initial_delay_ms"] = resolve_range(group["initial_delay_ms"]);
    return entry;
}

/**
 * Emits a group's schedule entries. Single-mode (or an explicit spawn_point)
 * emits one entry; each-mode emits one independently sampled entry per spawn
 * point with distinct ids. Returns false for an invalid spawn_point selector.
 */
static bool td_emit_template_group(
    const json& group,
    const std::vector<std::string>& available_mobs,
    td_spawn_point_allocator& allocator,
    std::mt19937& rng,
    json& out_schedule)
{
    if (available_mobs.empty()) return true;

    const auto selector_opt = parse_td_spawn_point_selector(group);
    if (!selector_opt) return false;
    const bool each_mode =
        td_group_spawn_point_mode(group) == td_spawn_point_mode::each;
    const auto assigned_opt = assign_td_group_spawn_points(
        allocator, *selector_opt, each_mode, rng);
    if (!assigned_opt) return false;

    const int mob_index =
        random_int(0, static_cast<int>(available_mobs.size()) - 1);
    const std::string enemy_id = available_mobs[mob_index];

    const json empty_points = json::array();
    const json& spawn_points =
        (allocator.context && allocator.context->spawn_points.is_array())
            ? allocator.context->spawn_points
            : empty_points;

    if (assigned_opt->empty()) {
        out_schedule.push_back(td_build_schedule_entry(enemy_id, group));
        return true;
    }

    for (int index : *assigned_opt) {
        json entry = td_build_schedule_entry(enemy_id, group);
        if (index >= 0 && index < static_cast<int>(spawn_points.size())) {
            const auto& spawn_point = spawn_points[index];
            if (spawn_point.is_object() && spawn_point.contains("id")) {
                entry["spawn_point_id"] = spawn_point["id"];
            }
        }
        out_schedule.push_back(std::move(entry));
    }
    return true;
}

/** Resolve a min/max range JSON object to a random value. */
static int resolve_range(const json& range_obj) {
    if (range_obj.is_number()) return range_obj.get<int>();
    if (range_obj.is_object()) {
        int mn = range_obj.value("min", 0);
        int mx = range_obj.value("max", 10);
        return random_int(mn, mx);
    }
    return 10;
}

/** Resolve a min/max range JSON value to an inclusive bounds pair. */
static std::pair<int, int> resolve_range_bounds(const json& range_obj) {
    int minimum = 0;
    int maximum = 10;
    if (range_obj.is_number()) {
        minimum = range_obj.get<int>();
        maximum = minimum;
    } else if (range_obj.is_object()) {
        minimum = range_obj.value("min", 0);
        maximum = range_obj.value("max", 10);
    }
    if (minimum > maximum) std::swap(minimum, maximum);
    return {minimum, maximum};
}

/**
 * Apply escalation to generate the next round from a previous round's groups.
 * Follows the compounding escalation pattern.
 */
static std::optional<json> escalate_round(
    const json& previous_groups,       // the full round that just finished
    const json& escalation_cfg,        // {waves_per_round, total_escalation, default_escalation}
    const json& escalation_base,       // round 13's groups from template (for recycling)
    int extra,                         // number of rounds beyond the escalation base
    const td_spawn_context& spawn_context) // map spawn context for assignment/expansion
{
    // 1. Deep copy previous groups (only entries with mobs)
    json new_groups = json::array();
    for (auto& g : previous_groups) {
        if (g.contains("mobs")) {
            new_groups.push_back(g);
        }
    }

    // 2. Add recycled groups from escalation_base (sequential cycle)
    json base_mob_groups = json::array();
    for (auto& g : escalation_base) {
        if (g.contains("mobs")) {
            base_mob_groups.push_back(g);
        }
    }

    double waves_per_round = escalation_cfg.value("waves_per_round", 0.0);
    int extra_waves = static_cast<int>(std::floor(extra * waves_per_round));
    json default_esc = escalation_cfg.value("default_escalation", json::object());

    for (int i = 0; i < extra_waves; ++i) {
        int src_idx = i % static_cast<int>(base_mob_groups.size());
        json recycled = base_mob_groups[src_idx];
        if (!recycled.contains("escalation") && !default_esc.is_null()) {
            recycled["escalation"] = default_esc;
        }
        new_groups.push_back(recycled);
    }

    // 3. Calculate escalation budget
    int total_points = resolve_range(escalation_cfg["total_escalation"]);

    // 4. Distribute points across groups (one pass then refill)
    std::vector<int> pool;
    for (int i = 0; i < static_cast<int>(new_groups.size()); ++i) {
        pool.push_back(i);
    }

    for (int p = 0; p < total_points; ++p) {
        if (pool.empty()) {
            for (int i = 0; i < static_cast<int>(new_groups.size()); ++i) {
                pool.push_back(i);
            }
        }
        int pick = random_int(0, static_cast<int>(pool.size()) - 1);
        int idx = pool[pick];
        pool.erase(pool.begin() + pick);

        auto& group = new_groups[idx];
        json esc;
        if (group.contains("escalation") && group["escalation"].is_object()) {
            esc = group["escalation"];
        } else if (!default_esc.is_null()) {
            esc = default_esc;
        } else {
            continue;
        }

        if (esc.contains("count")) {
            group["count"]["min"] = group["count"]["min"].get<int>() + resolve_range(esc["count"]);
            group["count"]["max"] = group["count"]["max"].get<int>() + resolve_range(esc["count"]);
        }
        if (esc.contains("interval_ms")) {
            int e_int = resolve_range(esc["interval_ms"]);
            group["interval_ms"]["min"] = std::max(650, group["interval_ms"]["min"].get<int>() + e_int);
            group["interval_ms"]["max"] = std::max(650, group["interval_ms"]["max"].get<int>() + e_int);
        }
        if (esc.contains("initial_delay_ms")) {
            int e_del = resolve_range(esc["initial_delay_ms"]);
            group["initial_delay_ms"]["min"] = std::max(100, group["initial_delay_ms"]["min"].get<int>() + e_del);
            group["initial_delay_ms"]["max"] = std::max(100, group["initial_delay_ms"]["max"].get<int>() + e_del);
        }
    }

    // 5. Resolve randomized values for each group and emit entries
    json schedule = json::array();
    td_spawn_point_allocator allocator;
    td_spawn_point_allocator_init(allocator, spawn_context);
    for (auto& group : new_groups) {
        if (!group.contains("mobs") || !group["mobs"].is_array()) continue;

        std::vector<std::string> available;
        for (auto& m : group["mobs"]) {
            if (m.is_string()) available.push_back(m.get<std::string>());
        }
        if (!td_emit_template_group(
                group, available, allocator, get_rng(), schedule)) {
            return std::nullopt;
        }
    }

    return schedule;
}

/** Resolve a template round into a spawn schedule (randomizes ranges, filters mobs). */
static std::optional<json> resolve_template_round(
    const json& round_groups,
    const std::set<std::string>& unlocked_mobs,
    const td_spawn_context& spawn_context)
{
    json schedule = json::array();
    json round_escalation;
    for (auto& g : round_groups) {
        if (!g.contains("mobs") && g.contains("escalation")) {
            round_escalation = g["escalation"];
        }
    }

    td_spawn_point_allocator allocator;
    td_spawn_point_allocator_init(allocator, spawn_context);
    for (auto& group : round_groups) {
        if (!group.contains("mobs") || !group["mobs"].is_array()) continue;

        std::vector<std::string> available;
        for (auto& m : group["mobs"]) {
            if (!m.is_string()) continue;
            std::string mid = m.get<std::string>();
            if (unlocked_mobs.count(mid)) {
                available.push_back(mid);
            }
        }
        if (!td_emit_template_group(
                group, available, allocator, get_rng(), schedule)) {
            return std::nullopt;
        }
    }
    return schedule;
}

/** Generate a spawn schedule using wave templates. */
static json generate_td_spawn_schedule(
    GameConfigCache& config,
    int difficulty,
    int round_number,
    int completed_count,
    const td_spawn_context& spawn_context,
    const json& previous_schedule = json::array(),
    int total_rounds = 0)
{
    const auto& wt = config.getTowerDefenseWaveTemplates();

    auto fail = [](const std::string& reason) -> json {
        std::cerr << "[tdRound] TD wave template error: " << reason << std::endl;
        return json::array();
    };

    if (wt.is_null() || !wt.is_object() || !wt.contains("difficulty_templates")) {
        return fail("tower_defense/wave_templates.json missing or has no difficulty_templates");
    }

    // Build unlocked mob set from completed_count. All enemy ids come from
    // wave_templates.json; there is no hardcoded fallback mob.
    if (!wt.contains("mob_unlocks") || !wt["mob_unlocks"].is_object()) {
        return fail("wave_templates.json missing mob_unlocks");
    }
    std::set<std::string> unlocked_mobs;
    try {
        for (auto& [key, val] : wt["mob_unlocks"].items()) {
            int threshold = std::stoi(key);
            if (completed_count >= threshold && val.is_array()) {
                for (auto& m : val) {
                    if (m.is_string()) {
                        unlocked_mobs.insert(m.get<std::string>());
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        return fail(std::string("invalid mob_unlocks: ") + e.what());
    }
    if (unlocked_mobs.empty()) {
        return fail("wave_templates.json mob_unlocks produced no unlocked mobs");
    }

    // Find the template for this difficulty
    const auto& templates = wt["difficulty_templates"];
    if (!templates.is_object() || templates.empty()) {
        return fail("wave_templates.json difficulty_templates is empty");
    }
    const json* tmpl = nullptr;
    for (int d = difficulty; d >= 1; --d) {
        std::string dk = std::to_string(d);
        if (templates.contains(dk)) {
            tmpl = &templates[dk];
            break;
        }
    }
    if (!tmpl) {
        tmpl = &templates.begin().value();
    }

    if (!tmpl->contains("rounds") || !(*tmpl)["rounds"].is_array() ||
        (*tmpl)["rounds"].empty()) {
        return fail("wave_templates.json difficulty template has no rounds");
    }

    const auto& rounds = (*tmpl)["rounds"];
    int num_template_rounds = static_cast<int>(rounds.size());
    int escalation_base_round = num_template_rounds - 1;

    // Escalation round (beyond escalation base)
    if (!previous_schedule.is_null() && !previous_schedule.empty() && round_number > escalation_base_round) {
        // Load escalation config from the template's last round
        const auto& base_groups = rounds[escalation_base_round];
        json escalation_cfg;
        for (auto& g : base_groups) {
            if (!g.contains("mobs") && g.contains("escalation")) {
                escalation_cfg = g["escalation"];
                break;
            }
        }
        if (escalation_cfg.is_null()) {
            return fail("wave_templates.json escalation round has no escalation config");
        }

        int extra = round_number - escalation_base_round;
        auto escalated = escalate_round(
            previous_schedule, escalation_cfg, base_groups, extra, spawn_context);
        if (!escalated) {
            return fail("invalid spawn_point selector in escalated wave template group");
        }
        return *escalated;
    }

    // Template round
    int template_index = round_number;
    if (template_index >= num_template_rounds) {
        template_index = escalation_base_round;
    }

    const auto& round_groups = rounds[template_index];
    if (!round_groups.is_array()) {
        return fail("wave_templates.json round is not an array");
    }

    auto result = resolve_template_round(round_groups, unlocked_mobs, spawn_context);
    if (!result) {
        return fail("invalid spawn_point selector in wave template group");
    }
    if (result->empty()) {
        return fail("wave_templates.json round produced no spawns");
    }
    return *result;
}

/**
 * Resolve the schedule file name for a given level ID from the mini-games config.
 */
static std::string resolve_schedule_file(const nlohmann::json& mg_config, int level_id) {
    if (mg_config.contains("levels")) {
        for (const auto& lvl : mg_config["levels"]) {
            if (lvl["id"] == level_id) {
                return mg_config.value("schedule_file", std::string());
            }
        }
    }
    if (mg_config.contains("baron_levels")) {
        for (const auto& lvl : mg_config["baron_levels"]) {
            if (lvl["id"] == level_id) {
                return mg_config.value("baron_schedule_file", std::string());
            }
        }
    }
    return std::string();
}

/**
 * Resolve the Tower Defense starting gold for a level.
 *
 * A level-specific `starting_gold` (campaign or baron level) wins; otherwise
 * the `tower_defense.starting_gold` default applies. The hard-coded 100 is only
 * a safety fallback for configs that omit both. `level_id == 0` is ongoing
 * mode and uses the mini-game default.
 */
static int resolve_td_starting_gold(const nlohmann::json& tower_defense_config, int level_id) {
    constexpr int fallback_starting_gold = 100;
    if (!tower_defense_config.is_object()) {
        return fallback_starting_gold;
    }

    if (level_id > 0) {
        for (const char* tier_name : {"levels", "baron_levels"}) {
            if (!tower_defense_config.contains(tier_name) ||
                !tower_defense_config[tier_name].is_array()) {
                continue;
            }
            for (const auto& level : tower_defense_config[tier_name]) {
                if (!level.is_object() || !level.contains("id") ||
                    !level["id"].is_number_integer() ||
                    level["id"].get<int>() != level_id) {
                    continue;
                }
                if (level.contains("starting_gold") &&
                    level["starting_gold"].is_number_integer()) {
                    const int level_starting_gold = level["starting_gold"].get<int>();
                    if (level_starting_gold >= 0) {
                        return level_starting_gold;
                    }
                }
                break;
            }
        }
    }

    if (tower_defense_config.contains("starting_gold") &&
        tower_defense_config["starting_gold"].is_number_integer()) {
        const int default_starting_gold = tower_defense_config["starting_gold"].get<int>();
        if (default_starting_gold >= 0) {
            return default_starting_gold;
        }
    }

    return fallback_starting_gold;
}

/**
 * Resolve the Tower Defense per-wave gold limit for a level.
 *
 * A level-specific `round_gold_limit` (campaign or baron level) wins;
 * otherwise the `tower_defense.round_gold_limit` default applies. The
 * hard-coded 1000 is only a safety fallback for configs that omit both.
 * `level_id == 0` is ongoing mode and uses the mini-game default.
 */
static int resolve_td_round_gold_limit(const nlohmann::json& tower_defense_config,
                                       int level_id) {
    constexpr int fallback_round_gold_limit = 1000;
    if (!tower_defense_config.is_object()) {
        return fallback_round_gold_limit;
    }

    if (level_id > 0) {
        for (const char* tier_name : {"levels", "baron_levels"}) {
            if (!tower_defense_config.contains(tier_name) ||
                !tower_defense_config[tier_name].is_array()) {
                continue;
            }
            for (const auto& level : tower_defense_config[tier_name]) {
                if (!level.is_object() || !level.contains("id") ||
                    !level["id"].is_number_integer() ||
                    level["id"].get<int>() != level_id) {
                    continue;
                }
                if (level.contains("round_gold_limit") &&
                    level["round_gold_limit"].is_number_integer()) {
                    const int level_round_gold_limit =
                        level["round_gold_limit"].get<int>();
                    if (level_round_gold_limit >= 0) {
                        return level_round_gold_limit;
                    }
                }
                break;
            }
        }
    }

    if (tower_defense_config.contains("round_gold_limit") &&
        tower_defense_config["round_gold_limit"].is_number_integer()) {
        const int default_round_gold_limit =
            tower_defense_config["round_gold_limit"].get<int>();
        if (default_round_gold_limit >= 0) {
            return default_round_gold_limit;
        }
    }

    return fallback_round_gold_limit;
}

/**
 * Load the quest-specific config for a campaign level. Tower-defense quests
 * keep their extra data in the spawn schedule; weeding quests keep it in the
 * level config file. Returns nullopt for ongoing mode and unknown games.
 */
static std::optional<nlohmann::json> load_campaign_quest_config(
    GameConfigCache& config_cache,
    const nlohmann::json& mini_game_config,
    const std::string& mini_game,
    int level_id)
{
    if (level_id <= 0) {
        return std::nullopt;
    }

    const std::string schedule_file = resolve_schedule_file(mini_game_config, level_id);
    if (schedule_file.empty()) {
        return std::nullopt;
    }

    if (mini_game == "tower_defense") {
        return config_cache.getTowerDefenseSpawnSchedule(schedule_file);
    }
    if (mini_game == "weeding") {
        return config_cache.loadWeedingLevelConfig(schedule_file);
    }
    return std::nullopt;
}

/**
 * Coupled reward + unspent-copper bonus entry for a campaign level.
 * `unspent_copper_bonus` is std::nullopt when the selected reward source does
 * not permit a bonus (absence never falls through across quest/mini-games
 * reward sources).
 */
struct campaign_reward_entry {
    nlohmann::json rewards = nlohmann::json::object();
    std::optional<nlohmann::json> unspent_copper_bonus;
};

/**
 * Resolve a campaign level's resource reward and optional unspent-copper bonus
 * from the same selected source. Quest-specific entries win over mini_games.json:
 * an explicit level reward first, then the quest default. Within the quest
 * source, the level bonus wins over the quest default bonus.
 */
static campaign_reward_entry resolve_campaign_level_reward_entry(
    GameConfigCache& config_cache,
    const nlohmann::json& mini_game_config,
    const std::string& mini_game,
    int level_id)
{
    campaign_reward_entry entry;
    if (level_id <= 0) {
        return entry;
    }

    if (auto quest = load_campaign_quest_config(config_cache, mini_game_config, mini_game, level_id)) {
        const std::string level_key = std::to_string(level_id);
        const nlohmann::json* quest_level = nullptr;
        if (quest->contains("levels") && (*quest)["levels"].is_object() &&
            (*quest)["levels"].contains(level_key)) {
            const auto& level = (*quest)["levels"][level_key];
            if (level.is_object()) {
                quest_level = &level;
            }
        }

        bool has_quest_reward = false;
        if (quest_level != nullptr && quest_level->contains("reward")) {
            entry.rewards = (*quest_level)["reward"];
            has_quest_reward = true;
        } else if (quest->contains("default_level_reward")) {
            entry.rewards = (*quest)["default_level_reward"];
            has_quest_reward = true;
        }

        if (has_quest_reward) {
            if (quest_level != nullptr && quest_level->contains("unspent_copper_bonus")) {
                entry.unspent_copper_bonus = (*quest_level)["unspent_copper_bonus"];
            } else if (quest->contains("default_unspent_copper_bonus")) {
                entry.unspent_copper_bonus = (*quest)["default_unspent_copper_bonus"];
            }
            return entry;
        }
    }

    auto find_level = [level_id](const nlohmann::json& levels) -> const nlohmann::json* {
        if (!levels.is_array()) {
            return nullptr;
        }
        for (const auto& level : levels) {
            if (level.is_object() && level.contains("id") && level["id"] == level_id) {
                return &level;
            }
        }
        return nullptr;
    };

    const nlohmann::json* matched =
        find_level(mini_game_config.value("levels", nlohmann::json::array()));
    if (matched == nullptr) {
        matched = find_level(mini_game_config.value("baron_levels", nlohmann::json::array()));
    }
    if (matched != nullptr) {
        if (matched->contains("reward")) {
            entry.rewards = (*matched)["reward"];
        }
        if (matched->contains("unspent_copper_bonus")) {
            entry.unspent_copper_bonus = (*matched)["unspent_copper_bonus"];
        }
    }
    return entry;
}

/**
 * Resolve a campaign level's resource reward. Quest-specific entries win over
 * mini_games.json: an explicit level reward first, then the quest default.
 */
static nlohmann::json resolve_campaign_level_reward(
    GameConfigCache& config_cache,
    const nlohmann::json& mini_game_config,
    const std::string& mini_game,
    int level_id)
{
    return resolve_campaign_level_reward_entry(
        config_cache, mini_game_config, mini_game, level_id).rewards;
}

/**
 * Resolve the quest-specific one-time completion bonus. The quest file wins;
 * mini_games.json is the fallback.
 */
static nlohmann::json resolve_campaign_completion_bonus(
    GameConfigCache& config_cache,
    const nlohmann::json& mini_game_config,
    const std::string& mini_game,
    int level_id)
{
    if (auto quest = load_campaign_quest_config(config_cache, mini_game_config, mini_game, level_id)) {
        if (quest->contains("completion_bonus")) {
            return (*quest)["completion_bonus"];
        }
    }
    if (mini_game_config.contains("completion_bonus")) {
        return mini_game_config["completion_bonus"];
    }
    return nlohmann::json::object();
}

/** Extract the resource map from a completion_bonus block. */
static nlohmann::json completion_bonus_resources(const nlohmann::json& completion_bonus)
{
    if (!completion_bonus.is_object()) {
        return nlohmann::json::object();
    }
    if (completion_bonus.contains("resources") && completion_bonus["resources"].is_object()) {
        return completion_bonus["resources"];
    }
    return nlohmann::json::object();
}

/**
 * Credit a config resource map to the character's fiefdom. Zero and negative
 * amounts are ignored. Returns false when the character has no fiefdom yet
 * (pre-manor campaign rewards are intentionally not banked).
 */
static bool credit_fiefdom_resource_map(sqlite::database& db, int character_id,
                                        const nlohmann::json& rewards)
{
    if (!rewards.is_object() || rewards.empty()) {
        return false;
    }

    int fiefdom_id = 0;
    db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;" << character_id
       >> [&](int id) { fiefdom_id = id; };
    if (fiefdom_id <= 0) {
        return false;
    }

    auto fiefdom = FiefdomFetcher::fetchFiefdomById(fiefdom_id);
    if (!fiefdom.has_value()) {
        return false;
    }

    FiefdomFetcher::FiefdomResources resources;
    resources.gold = fiefdom->gold;
    resources.silver_pence = fiefdom->silver_pence;
    resources.grain = fiefdom->grain;
    resources.wood = fiefdom->wood;
    resources.steel = fiefdom->steel;
    resources.bronze = fiefdom->bronze;
    resources.stone = fiefdom->stone;
    resources.leather = fiefdom->leather;
    resources.mana = fiefdom->mana;
    resources.charcoal = fiefdom->charcoal;
    resources.iron = fiefdom->iron;
    resources.ironwork = fiefdom->ironwork;
    resources.fancy_ironwork = fiefdom->fancy_ironwork;
    resources.beams = fiefdom->beams;
    resources.boards = fiefdom->boards;

    bool changed = false;
    for (auto it = rewards.begin(); it != rewards.end(); ++it) {
        if (!it.value().is_number()) {
            continue;
        }
        const double amount = it.value().get<double>();
        if (amount <= 0.0) {
            continue;
        }
        if (it.key() == "gold") {
            resources.gold += amount;
        } else if (it.key() == "silver_pence") {
            resources.silver_pence += amount;
        } else if (it.key() == "grain") {
            resources.grain += static_cast<int>(amount);
        } else if (it.key() == "wood") {
            resources.wood += static_cast<int>(amount);
        } else if (it.key() == "steel") {
            resources.steel += static_cast<int>(amount);
        } else if (it.key() == "bronze") {
            resources.bronze += static_cast<int>(amount);
        } else if (it.key() == "stone") {
            resources.stone += static_cast<int>(amount);
        } else if (it.key() == "leather") {
            resources.leather += static_cast<int>(amount);
        } else if (it.key() == "mana") {
            resources.mana += static_cast<int>(amount);
        } else if (it.key() == "charcoal") {
            resources.charcoal += static_cast<int>(amount);
        } else if (it.key() == "iron") {
            resources.iron += static_cast<int>(amount);
        } else if (it.key() == "ironwork") {
            resources.ironwork += static_cast<int>(amount);
        } else if (it.key() == "fancy_ironwork") {
            resources.fancy_ironwork += static_cast<int>(amount);
        } else if (it.key() == "beams") {
            resources.beams += static_cast<int>(amount);
        } else if (it.key() == "boards") {
            resources.boards += static_cast<int>(amount);
        } else {
            continue;
        }
        changed = true;
    }

    if (!changed) {
        return false;
    }
    return FiefdomFetcher::updateFiefdomResources(fiefdom_id, resources);
}

/** Load map metadata for a given level from mini-games config. */
static json load_map_for_level(const json& mg_config, int level_id) {
    auto find_map = [&](const json& levels) -> std::string {
        for (const auto& lvl : levels) {
            if (lvl["id"] == level_id && lvl.contains("map")) {
                return lvl["map"].get<std::string>();
            }
        }
        return std::string();
    };
    std::string map_file = find_map(mg_config.value("levels", json::array()));
    if (map_file.empty()) map_file = find_map(mg_config.value("baron_levels", json::array()));

    if (!map_file.empty()) {
        auto map_meta = TowerDefenseMapCache::get_instance().get_map(map_file);
        if (map_meta.has_value()) return *map_meta;
    }
    return json::object();
}

/** Query tower_defense completion count for a character. */
static int query_td_completed_count(sqlite::database& db, int character_id) {
    int count = 0;
    db << "SELECT COUNT(*) FROM mini_game_progress "
          "WHERE character_id = ? AND mini_game = 'tower_defense' AND completed = 1;"
       << character_id
       >> [&](int c) { count = c; };
    return count;
}

/**
 * Whether a schedule level actually authors any enemies.
 *
 * Missing/empty `rounds` or rounds containing only empty arrays means the
 * level uses the general wave-template generator instead.
 */
static bool has_authored_td_enemies(const json& level) {
    if (!level.is_object() || !level.contains("rounds") ||
        !level["rounds"].is_array()) {
        return false;
    }
    for (const auto& round : level["rounds"]) {
        if (round.is_array() && !round.empty()) {
            return true;
        }
    }
    return false;
}

/**
 * Load spawn schedule for a specific round from a schedule file.
 * Falls back to procedural generation if file/level/round not found or the
 * level authors no enemies. Authored enemy rounds override out_total_rounds
 * and out_display_name_key; procedural levels keep the configured total rounds
 * and still pick up the schedule file's display name.
 */
static json load_spawn_schedule_for_round(
    GameConfigCache& config_cache,
    const std::string& schedule_file,
    int level_id,
    int round_index,
    int difficulty,
    int& out_total_rounds,
    std::string& out_display_name_key,
    int completed_count,
    const td_spawn_context& spawn_context)
{
    if (schedule_file.empty() || level_id <= 0) {
        return generate_td_spawn_schedule(config_cache, difficulty, round_index, completed_count, spawn_context);
    }

    auto schedule_opt = config_cache.getTowerDefenseSpawnSchedule(schedule_file);
    if (!schedule_opt.has_value()) {
        std::cerr << "[tdRound] Schedule file '" << schedule_file << "' not found, falling back" << std::endl;
        return generate_td_spawn_schedule(config_cache, difficulty, round_index, completed_count, spawn_context);
    }

    const json& data = *schedule_opt;
    out_display_name_key = data.value("display_name_key", std::string());
    std::string level_key = std::to_string(level_id);

    if (data.contains("levels") && data["levels"].is_object() &&
        data["levels"].contains(level_key)) {
        const json& level = data["levels"][level_key];
        if (has_authored_td_enemies(level)) {
            int total = static_cast<int>(level["rounds"].size());
            out_total_rounds = total;

            if (round_index >= 0 && round_index < total) {
                json round = level["rounds"][round_index];
                td_spawn_point_allocator allocator;
                td_spawn_point_allocator_init(allocator, spawn_context);
                // Account for authored spawn_point_ids before filling missing
                // ones so the least-used bias stays balanced.
                for (const auto& entry : round) {
                    if (!entry.is_object() || !entry.contains("spawn_point_id") ||
                        !entry["spawn_point_id"].is_string()) {
                        continue;
                    }
                    const std::string authored_id =
                        entry["spawn_point_id"].get<std::string>();
                    for (int i = 0;
                         i < static_cast<int>(spawn_context.spawn_points.size()); ++i) {
                        const auto& sp = spawn_context.spawn_points[i];
                        if (sp.is_object() && sp.contains("id") &&
                            sp["id"].is_string() &&
                            sp["id"].get<std::string>() == authored_id) {
                            allocator.use_counts[i] += 1;
                            break;
                        }
                    }
                }
                for (auto& entry : round) {
                    if (!entry.is_object() || entry.contains("spawn_point_id")) {
                        continue;
                    }
                    const int picked =
                        td_alloc_spawn_point_single_index(allocator, get_rng());
                    if (picked >= 0 &&
                        picked < static_cast<int>(spawn_context.spawn_points.size())) {
                        const auto& sp = spawn_context.spawn_points[picked];
                        if (sp.is_object() && sp.contains("id")) {
                            entry["spawn_point_id"] = sp["id"];
                        }
                    }
                }
                return round;
            }

            std::cerr << "[tdRound] Schedule file '" << schedule_file
                      << "' missing level " << level_key << " round " << round_index
                      << ", falling back to procedural" << std::endl;
            return generate_td_spawn_schedule(
                config_cache, difficulty, round_index, completed_count, spawn_context);
        }

        std::cerr << "[tdRound] Schedule file '" << schedule_file
                  << "' level " << level_key
                  << " has no authored enemies, using general template"
                  << std::endl;
        return generate_td_spawn_schedule(
            config_cache, difficulty, round_index, completed_count, spawn_context);
    }

    std::cerr << "[tdRound] Schedule file '" << schedule_file
              << "' missing level " << level_key
              << ", falling back to procedural" << std::endl;
    return generate_td_spawn_schedule(config_cache, difficulty, round_index, completed_count, spawn_context);
}

ApiResponse handleTDRound(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
    }
    // If session_id provided, this is a round completion report
    if (body.contains("session_id") && body["session_id"].is_number_integer()) {
        int session_id = body["session_id"].get<int>();

        // Serialize Tower Defense completion reports inside this process so a
        // transport/auth retry cannot race the original report through the
        // idempotency check. Multi-process deployments would need a DB-level
        // lock/advisory lock instead.
        static std::mutex td_completion_mutex;
        std::lock_guard<std::mutex> completion_lock(td_completion_mutex);

        try {
            auto& db = Database::getInstance().gameDB();
            auto session = player_state_db::get_game_session_any(db, session_id);

            if (!session) {
                response.error = "Session not found or already completed";
                return response;
            }

            if (session->character_id != character_id) {
                response.error = "Session does not belong to this character";
                return response;
            }

            const std::string request_id =
                json_helpers::json_string_or_empty(body, "request_id");

            if (!request_id.empty() &&
                session->last_td_request_id == request_id &&
                !session->last_td_response.empty()) {
                const json stored_response = json_helpers::parse_json_or(
                    session->last_td_response, nlohmann::json());
                if (stored_response.is_object()) {
                    response.data = stored_response;
                    std::cerr << "[tdRound] Replayed completion request "
                              << request_id << " for session " << session_id
                              << std::endl;
                    return response;
                }
                std::cerr << "[tdRound] Stored completion response was invalid for session "
                          << session_id << std::endl;
            }

            if (session->state != "active") {
                response.error = "Session not found or already completed";
                return response;
            }

            std::cerr << "[tdRound] Completion: "
                      << "session=" << session_id
                      << " db_lives=" << session->lives
                      << " db_gold=" << session->gold
                      << " db_round=" << session->current_round
                      << " db_total=" << session->total_rounds
                      << " db_difficulty=" << session->difficulty
                      << " db_state=" << session->state
                      << " request_id=" << request_id
                      << std::endl;

            int lives_lost = 0;
            if (body.contains("lives_lost") && !body["lives_lost"].is_null()) {
                const auto lives_lost_opt =
                    json_helpers::try_json_field<int>(body, "lives_lost");
                if (!lives_lost_opt) {
                    response.error = "lives_lost must be an integer";
                    return response;
                }
                lives_lost = *lives_lost_opt;
            }
            if (lives_lost < 0) lives_lost = 0;

            // Calculate gold earned from spawn schedule, escaped/despawned
            // enemies, and death-spawn children. The session's limit is fixed
            // at kickoff so a config reload cannot change an active session.
            nlohmann::json leaked = nlohmann::json::object();
            if (body.contains("leaked_enemies") && !body["leaked_enemies"].is_null()) {
                const auto leaked_opt =
                    json_helpers::try_json_field<nlohmann::json>(body, "leaked_enemies");
                if (!leaked_opt || !leaked_opt->is_object()) {
                    response.error = "leaked_enemies must be an object";
                    return response;
                }
                leaked = *leaked_opt;
            }
            nlohmann::json despawned = nlohmann::json::object();
            if (body.contains("despawned_enemies") && !body["despawned_enemies"].is_null()) {
                const auto despawned_opt =
                    json_helpers::try_json_field<nlohmann::json>(body, "despawned_enemies");
                if (!despawned_opt || !despawned_opt->is_object()) {
                    response.error = "despawned_enemies must be an object";
                    return response;
                }
                despawned = *despawned_opt;
            }
            nlohmann::json schedule = player_state_db::load_spawn_schedule(db, session_id);
            int gold_earned = 0;
            const auto mobs_cfg = config_cache.getTowerDefenseMobs();
            if (!mobs_cfg.is_null() && mobs_cfg->is_object() &&
                mobs_cfg->contains("mobs")) {
                gold_earned = compute_td_gold_earned(
                    schedule, leaked, despawned, (*mobs_cfg)["mobs"],
                    session->round_gold_limit);
            }

            std::cerr << "[tdRound] Completion body: lives_lost=" << lives_lost
                      << " gold_earned=" << gold_earned
                      << " round_gold_limit=" << session->round_gold_limit
                      << std::endl;

            // Read client placements and calculate gold with placement costs/refunds.
            // A client-supplied placements value must be an array; persisted
            // placement/map JSON is treated as loose data and falls back to an
            // empty collection/object instead of aborting the completion.
            json client_placements = json::array();
            if (body.contains("placements") && !body["placements"].is_null()) {
                const auto placements_opt =
                    json_helpers::try_json_field<nlohmann::json>(body, "placements");
                if (!placements_opt || !placements_opt->is_array()) {
                    response.error = "placements must be an array";
                    return response;
                }
                client_placements = *placements_opt;
            }

            json old_placements_json =
                json_helpers::parse_json_array_or_empty(session->placements);

            json map_meta_for_gold =
                json_helpers::parse_json_object_or_empty(session->map_json);
            if (map_meta_for_gold.empty()) {
                const auto& mini_games_config = config_cache.getMiniGames();
                if (mini_games_config.contains(session->mini_game)) {
                    map_meta_for_gold = load_map_for_level(mini_games_config[session->mini_game], session->level_id);
                }
            }

            GoldCalculationResult gc = calculateGoldForRound(
                session->gold, gold_earned,
                old_placements_json,
                client_placements,
                config_cache.getTowerDefenseTowers(),
                config_cache.getTowerDefenseUnits(),
                map_meta_for_gold);

            if (!gc.error.empty()) {
                response.error = gc.error;
                return response;
            }

            int new_lives = session->lives - lives_lost;
            int new_gold = gc.new_gold;

            if (new_lives < 0) new_lives = 0;
            if (new_gold < 0) new_gold = 0;

            bool won = (new_lives > 0);
            int old_round = session->current_round;
            int total = session->total_rounds;

            std::cerr << "[tdRound] Computed: new_lives=" << new_lives
                      << " new_gold=" << new_gold
                      << " won=" << won
                      << " old_round=" << old_round
                      << " total=" << total
                      << " take_next_round=" << (won && old_round + 1 < total)
                      << std::endl;

            auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

            if (won && old_round + 1 < total) {
                // More rounds remain — advance to next round (don't end game)
                int advance_completed = query_td_completed_count(db, character_id);
                td_spawn_context advance_spawn_context = build_td_spawn_context(map_meta_for_gold);
                std::string next_display_name_key;
                json next_schedule;
                {
                    const auto& mini_games_config = config_cache.getMiniGames();
                    if (mini_games_config.contains(session->mini_game)) {
                        const auto& mg = mini_games_config[session->mini_game];
                        std::string sched_file = resolve_schedule_file(mg, session->level_id);
                        if (!sched_file.empty()) {
                            json sched = load_spawn_schedule_for_round(config_cache, sched_file, session->level_id, old_round + 1, session->difficulty, total, next_display_name_key, advance_completed, advance_spawn_context);
                            next_schedule = sched;
                        }
                    }
                    if (next_schedule.empty()) {
                        int new_round = old_round + 1;
                        next_schedule = generate_td_spawn_schedule(config_cache, session->difficulty, new_round, advance_completed, advance_spawn_context, schedule, total);
                    }
                }
                if (session->mini_game == "tower_defense" && next_schedule.empty()) {
                    response.error = "Tower Defense wave template missing or invalid";
                    return response;
                }

                response.data["session_id"] = session_id;
                response.data["next_round"] = true;
                response.data["game_over"] = false;
                response.data["won"] = true;
                response.data["round_number"] = old_round + 2;
                response.data["total_rounds"] = total;
                response.data["lives"] = new_lives;
                response.data["gold"] = new_gold;
                response.data["round_gold_limit"] = session->round_gold_limit;
                response.data["placements"] = client_placements;
                response.data["spawn_schedule"] = next_schedule;
                response.data["display_name_key"] = next_display_name_key;

                if (!player_state_db::complete_game_session(
                        db, session_id, new_lives, new_gold, "active", now,
                        client_placements.dump(), request_id,
                        response.data.dump(), next_schedule.dump())) {
                    response.error = "Failed to record round completion";
                    return response;
                }
            } else {
                // Game over: won last round or lost — end session normally
                std::string new_state = won ? "won" : "lost";

                std::cerr << "[tdRound] Game over: state=" << new_state
                          << " score=" << (new_gold + new_lives * 10)
                          << std::endl;

                int score = new_gold + new_lives * 10;
                auto end_result = player_state_db::end_mini_game(
                    db, character_id, session->mini_game, session->level_id, won, score, now,
                    (session->level_id <= 9) ? 9 : 25
                );

                // Apply campaign level rewards only on the first completion.
                // The unspent-copper bonus is resolved from the same reward
                // entry; its breakdown is present whenever config permits it,
                // even when the player did not earn it.
                json level_rewards = json::object();
                if (session->level_id > 0 && session->mini_game == "tower_defense") {
                    const auto& mini_games_config = config_cache.getMiniGames();
                    if (mini_games_config.contains(session->mini_game)) {
                        const auto& mg_config = mini_games_config[session->mini_game];
                        const campaign_reward_entry reward_entry =
                            resolve_campaign_level_reward_entry(
                                config_cache, mg_config, session->mini_game, session->level_id);
                        const bool eligible = won && end_result.first_completion;
                        std::optional<int> unspent_rate;
                        if (reward_entry.unspent_copper_bonus.has_value()) {
                            unspent_rate = unspent_copper_reward::resolve_rate(
                                *reward_entry.unspent_copper_bonus, session->difficulty);
                        }

                        if (unspent_rate.has_value()) {
                            const int raw_bonus = unspent_copper_reward::compute_raw_bonus_pence(
                                new_gold, *unspent_rate);
                            if (eligible) {
                                level_rewards = reward_entry.rewards.is_object()
                                    ? reward_entry.rewards
                                    : json::object();
                                if (raw_bonus > 0) {
                                    if (level_rewards.contains("silver_pence") &&
                                        level_rewards["silver_pence"].is_number()) {
                                        level_rewards["silver_pence"] =
                                            level_rewards["silver_pence"].get<double>() + raw_bonus;
                                    } else {
                                        level_rewards["silver_pence"] = raw_bonus;
                                    }
                                }
                                credit_fiefdom_resource_map(db, character_id, level_rewards);
                            }
                            response.data["unspent_copper_bonus"] =
                                unspent_copper_reward::build_breakdown(
                                    new_gold,
                                    *unspent_rate,
                                    raw_bonus,
                                    eligible ? raw_bonus : 0,
                                    std::nullopt);
                        } else if (eligible) {
                            level_rewards = reward_entry.rewards.is_object()
                                ? reward_entry.rewards
                                : json::object();
                            credit_fiefdom_resource_map(db, character_id, level_rewards);
                        }
                    }
                } else if (won && session->level_id > 0 && end_result.first_completion) {
                    const auto& mini_games_config = config_cache.getMiniGames();
                    if (mini_games_config.contains(session->mini_game)) {
                        const auto& mg_config = mini_games_config[session->mini_game];
                        level_rewards = resolve_campaign_level_reward(
                            config_cache, mg_config, session->mini_game, session->level_id);
                        credit_fiefdom_resource_map(db, character_id, level_rewards);
                    }
                }

                // Ongoing (level 0) games pay silver from the shared reward pool.
                // The final new_gold is passed as unspent copper for the bonus.
                if (level_rewards.empty() && session->level_id == 0) {
                    fill_ongoing_rewards(config_cache, db, level_rewards, response.data,
                                         character_id, session->mini_game,
                                         session->difficulty, session->total_rounds, won, now,
                                         new_gold);
                }

                // Check and grant milestone unlocks
                if (won && session->mini_game == "tower_defense") {
                    int completed_count = 0;
                    db << "SELECT COUNT(*) FROM mini_game_progress "
                          "WHERE character_id = ? AND mini_game = 'tower_defense' AND completed = 1;"
                       << character_id
                       >> [&](int count) { completed_count = count; };

                    nlohmann::json new_unlocks = UnitUnlockCalculator::check_and_grant_milestones(
                        config_cache.snapshot(), db, character_id, completed_count, now);

                    if (!new_unlocks["new_units"].empty() || !new_unlocks["new_towers"].empty()) {
                        response.data["new_unlocks"] = new_unlocks;
                    }
                }

                player_state_db::clear_current_mini_game(db, character_id, now);

                response.data["session_id"] = session_id;
                response.data["game_over"] = true;
                response.data["won"] = won;
                response.data["lives"] = new_lives;
                response.data["gold"] = new_gold;
                response.data["round_gold_limit"] = session->round_gold_limit;
                response.data["placements"] = client_placements;
                response.data["score"] = score;
                response.data["rewards"] = level_rewards;
                response.data["completed"] = end_result.completed;
                response.data["new_best_score"] = end_result.new_best_score;
                response.data["times_played"] = end_result.new_times_played;
                response.data["all_levels_done"] = end_result.all_levels_done;

                if (end_result.all_levels_done && won) {
                    auto state = player_state_db::get_player_game_state(db, character_id);
                    bool completion_bonus_awarded = false;
                    if (state.game_phase == "initial_mission" && !state.base_unlocked) {
                        player_state_db::earn_land_patent(db, character_id, now);
                        response.data["land_patent_earned"] = true;
                        completion_bonus_awarded = true;
                    } else if (state.game_phase == "baron_track") {
                        player_state_db::earn_baron_right(db, character_id, now);
                        response.data["baron_right_earned"] = true;
                        completion_bonus_awarded = true;
                    }
                    if (completion_bonus_awarded) {
                        const auto& mini_games_config = config_cache.getMiniGames();
                        nlohmann::json completion_bonus = nlohmann::json::object();
                        if (mini_games_config.contains(session->mini_game)) {
                            const auto& mg_config = mini_games_config[session->mini_game];
                            completion_bonus = resolve_campaign_completion_bonus(
                                config_cache, mg_config, session->mini_game, session->level_id);
                        }
                        const nlohmann::json completion_resources =
                            completion_bonus_resources(completion_bonus);
                        response.data["completion_bonus"] = completion_resources;
                        credit_fiefdom_resource_map(db, character_id, completion_resources);
                    }
                    state = player_state_db::get_player_game_state(db, character_id);
                    response.data["game_phase"] = state.game_phase;
                }

                if (!player_state_db::complete_game_session(
                        db, session_id, new_lives, new_gold, new_state, now,
                        client_placements.dump(), request_id,
                        response.data.dump(), "")) {
                    response.error = "Failed to record round completion";
                    return response;
                }
            }

        } catch (const std::exception& e) {
            log_error("handleTDRound(completion)", e.what());
            response.error = std::string("Failed to process round: ") + e.what();
        }

        return response;
    }

    // No session_id: create a new game session (kickoff)
    if (!body.contains("mini_game") || !body["mini_game"].is_string()) {
        response.error = "mini_game required for new session";
        return response;
    }

    std::string mini_game = body["mini_game"].get<std::string>();

    try {
        auto& db = Database::getInstance().gameDB();
        auto state = player_state_db::get_player_game_state(db, character_id);

        // If already in this mini-game, resume the existing session
        if (state.current_mini_game.has_value()) {
            if (*state.current_mini_game == mini_game) {
                auto existing = player_state_db::get_active_session(db, character_id, mini_game);
                if (existing.has_value()) {
                    // Guard against stale sessions where current_round >= total_rounds
                    // (leftover from previous double-call bug or interrupted game)
                    if (existing->current_round >= existing->total_rounds) {
                        std::cerr << "[tdRound] Stale session " << existing->id
                                  << " at round " << existing->current_round
                                  << "/" << existing->total_rounds
                                  << " — clearing and starting fresh" << std::endl;
                        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                        player_state_db::update_game_session(db, existing->id,
                            existing->lives, existing->gold, "interrupted", now);
                        player_state_db::clear_current_mini_game(db, character_id, now);
                    } else {
                        int level_id = existing->level_id;
                    int difficulty = existing->difficulty;

                    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                    player_state_db::start_mini_game(db, character_id, mini_game, level_id, now);

                    int resume_completed = query_td_completed_count(db, character_id);

                    std::string resume_display_name_key;
                    json resume_spawn_schedule;
                    json map_metadata = json::object();

                    // First check for a stored schedule from the previous session
                    resume_spawn_schedule = player_state_db::load_spawn_schedule(db, existing->id);
                    const bool resume_schedule_was_missing = resume_spawn_schedule.empty();

                    if (resume_spawn_schedule.empty()) {
                        const auto& mini_games_config = config_cache.getMiniGames();
                        if (mini_games_config.contains(mini_game)) {
                            const auto& mg = mini_games_config[mini_game];
                            map_metadata = load_map_for_level(mg, level_id);
                            td_spawn_context spawn_context = build_td_spawn_context(map_metadata);

                            std::string sched_file = resolve_schedule_file(mg, level_id);
                            if (!sched_file.empty()) {
                                json sched = load_spawn_schedule_for_round(config_cache, sched_file, level_id, existing->current_round, difficulty, existing->total_rounds, resume_display_name_key, resume_completed, spawn_context);
                                resume_spawn_schedule = sched;
                            }
                        }
                        if (resume_spawn_schedule.empty()) {
                            td_spawn_context spawn_context = build_td_spawn_context(map_metadata);
                            resume_spawn_schedule = generate_td_spawn_schedule(config_cache, difficulty, existing->current_round, resume_completed, spawn_context);
                        }
                    } else {
                        // Load map metadata separately for the response
                        const auto& mini_games_config = config_cache.getMiniGames();
                        if (mini_games_config.contains(mini_game)) {
                            const auto& mg = mini_games_config[mini_game];
                            map_metadata = load_map_for_level(mg, level_id);
                        }
                    }

                    if (mini_game == "tower_defense" && resume_spawn_schedule.empty()) {
                        response.error = "Tower Defense wave template missing or invalid";
                        return response;
                    }
                    if (resume_schedule_was_missing && !resume_spawn_schedule.empty()) {
                        player_state_db::store_spawn_schedule(
                            db, existing->id, resume_spawn_schedule);
                    }

                    std::cerr << "[tdRound] Resume: character=" << character_id
                              << " session=" << existing->id
                              << " level_id=" << level_id;
                    {
                        const auto& mini_games_config = config_cache.getMiniGames();
                        bool has_td = mini_games_config.contains(mini_game);
                        std::cerr << " has_td_config=" << has_td;
                        if (has_td) {
                            const auto& mg = mini_games_config[mini_game];
                            std::string mf;
                            if (mg.contains("levels")) {
                                for (const auto& lvl : mg["levels"]) {
                                    if (lvl["id"] == level_id) {
                                        mf = lvl.value("map", std::string());
                                        break;
                                    }
                                }
                            }
                            std::cerr << " map_file='" << mf << "'";
                            if (!mf.empty()) {
                                auto meta = TowerDefenseMapCache::get_instance().get_map(mf);
                                std::cerr << " meta_has=" << meta.has_value();
                                if (meta.has_value()) {
                                    map_metadata = *meta;
                                    std::cerr << " keys=" << map_metadata.size()
                                              << " fn=" << map_metadata.value("image_filename", std::string("?"));
                                }
                            }
                        }
                    }
                    std::cerr << std::endl;

                    if (!existing->map_json.empty()) {
                        json stored_map =
                            json_helpers::parse_json_object_or_empty(existing->map_json);
                        if (!stored_map.empty()) {
                            map_metadata = std::move(stored_map);
                        }
                    }

                    response.data["session_id"] = existing->id;
                    response.data["character_id"] = character_id;
                    response.data["mini_game"] = mini_game;
                    response.data["level_id"] = level_id;
                    response.data["difficulty"] = difficulty;
                    int resume_round = existing->current_round + 1;
                    response.data["spawn_schedule"] = resume_spawn_schedule;
                    response.data["round_number"] = resume_round;
                    response.data["total_rounds"] = existing->total_rounds;
                    response.data["lives"] = existing->lives;
                    response.data["gold"] = existing->gold;
                    response.data["round_gold_limit"] = existing->round_gold_limit;
                    {
                        response.data["placements"] =
                            json_helpers::parse_json_array_or_empty(existing->placements);
                    }
                    response.data["map_metadata"] = map_metadata;
                    response.data["resumed"] = true;
                    response.data["display_name_key"] = resume_display_name_key;

                    response.data["mobs"] = config_cache.getTowerDefenseMobs();
                    response.data["towers"] = config_cache.getTowerDefenseTowers();
                    response.data["units"] = config_cache.getTowerDefenseUnits();
                    response.data["projectiles"] = config_cache.getTowerDefenseProjectiles();
                    response.data["cost_suffix"] = config_cache.getTowerDefenseCostSuffix();
                    response.data["ui_theme"] = config_cache.getTowerDefenseUiTheme();
                    response.data["piece_order"] = UnitUnlockCalculator::get_piece_order(config_cache.snapshot());

                    // Filter towers/units by player unlocks
                    {
                        json unlocks = UnitUnlockCalculator::get_player_unlocks(db, character_id);
                        std::set<std::string> allowed_towers;
                        std::set<std::string> allowed_units;
                        if (unlocks.contains("towers")) {
                            for (const auto& id : unlocks["towers"]) allowed_towers.insert(id.get<std::string>());
                        }
                        if (unlocks.contains("units")) {
                            for (const auto& id : unlocks["units"]) allowed_units.insert(id.get<std::string>());
                        }
                        if (response.data["towers"].contains("towers") && response.data["towers"]["towers"].is_object()) {
                            json filtered = json::object();
                            for (auto it = response.data["towers"]["towers"].begin(); it != response.data["towers"]["towers"].end(); ++it) {
                                if (allowed_towers.count(it.key())) filtered[it.key()] = it.value();
                            }
                            response.data["towers"]["towers"] = filtered;
                        }
                        if (response.data["units"].contains("units") && response.data["units"]["units"].is_object()) {
                            json filtered = json::object();
                            for (auto it = response.data["units"]["units"].begin(); it != response.data["units"]["units"].end(); ++it) {
                                if (allowed_units.count(it.key())) filtered[it.key()] = it.value();
                            }
                            response.data["units"]["units"] = filtered;
                        }
                    }

                    std::cerr << "[tdRound] Resume filtered: "
                              << response.data["towers"]["towers"].size() << " towers, "
                              << response.data["units"]["units"].size() << " units"
                              << std::endl;

                    resolve_td_image_urls(response.data["mobs"]["mobs"], "mobs");
                    resolve_td_image_urls(response.data["towers"]["towers"], "towers");
                    resolve_td_image_urls(response.data["units"]["units"], "units");
                    resolve_td_image_urls(response.data["projectiles"]["projectiles"], "projectiles");

                    return response;
                    }
                }
                // current_mini_game is set to this mini_game but no active session exists
                // stale state from previous version — clear it and proceed fresh
                auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                std::cerr << "[tdRound] Stale current_mini_game cleared for character "
                          << character_id << " at phase " << state.game_phase << std::endl;
                player_state_db::clear_current_mini_game(db, character_id, now);
            } else {
                response.error = "Already in a mini-game: " + *state.current_mini_game;
                return response;
            }
        }

        // Phase transition recovery: all levels done but game phase stuck
        if (state.game_phase == "initial_mission") {
            auto remaining = player_state_db::get_next_incomplete_level(db, character_id, mini_game, 9);
            if (!remaining) {
                auto now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                player_state_db::earn_land_patent(db, character_id, now_ts);
                player_state_db::clear_current_mini_game(db, character_id, now_ts);
                response.data["land_patent_earned"] = true;
                response.data["game_phase"] = "land_patent";
                return response;
            }
        }

        // Auto-determine level_id if not provided
        int level_id = 0;
        bool is_random = false;
        json map_metadata = json::object();
        if (body.contains("level_id") && body["level_id"].is_number_integer() && body["level_id"].get<int>() > 0) {
            level_id = body["level_id"].get<int>();
        } else if (state.game_phase == "initial_mission") {
            auto next = player_state_db::get_next_incomplete_level(db, character_id, mini_game, 9);
            if (!next) {
                response.error = "All levels completed for " + mini_game;
                return response;
            }
            level_id = *next;
            if (level_id > 1) {
                bool prev = player_state_db::has_completed_previous_level(db, character_id, mini_game, level_id);
                if (!prev) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else if (state.game_phase == "baron_track") {
            auto next = player_state_db::get_next_incomplete_level(db, character_id, mini_game, 25);
            if (!next) {
                response.error = "All baron levels completed";
                return response;
            }
            level_id = *next;
            if (level_id > 1) {
                bool prev = player_state_db::has_completed_previous_level(db, character_id, mini_game, level_id);
                if (!prev) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else {
            is_random = true;
            level_id = 0;
        }

        // Determine difficulty and rounds from level config
        int difficulty = 1;
        int total_rounds = 1;
        json spawn_schedule;
        std::string campaign_display_name_key;
        const auto& mini_games_config = config_cache.getMiniGames();

        // Custom game override: rounds and difficulty provided by client
        if (body.contains("rounds") && body["rounds"].is_number_integer() &&
            body.contains("difficulty") && body["difficulty"].is_number_integer()) {
            level_id = 0;
            difficulty = body["difficulty"].get<int>();
            total_rounds = body["rounds"].get<int>();
            is_random = true;

            // Validate against the ongoing config so clients can't pick settings
            // the server hasn't offered
            const auto ongoing_config = resolve_ongoing_config(config_cache, mini_game);
            if (!ongoing_config.isNull() && !ongoing_rewards::validate_ongoing_options(*ongoing_config, difficulty, total_rounds)) {
                response.error = "Invalid rounds or difficulty for ongoing game";
                return response;
            }

            td_spawn_context empty_spawn_context;
            int kickoff_completed = 0;
            if (character_id > 0) kickoff_completed = query_td_completed_count(db, character_id);
            spawn_schedule = generate_td_spawn_schedule(config_cache, difficulty, 0, kickoff_completed, empty_spawn_context);
            // Load default map metadata for custom games
            if (mini_games_config.contains(mini_game)) {
                const auto& mg = mini_games_config[mini_game];
                if (mg.contains("levels") && mg["levels"].is_array() && !mg["levels"].empty()) {
                    int first_id = mg["levels"][0]["id"].get<int>();
                    map_metadata = load_map_for_level(mg, first_id);
                }
            }
        } else {
        if (mini_games_config.contains(mini_game)) {
            const auto& mg_config = mini_games_config[mini_game];
            auto find_field = [&](const json& levels, const std::string& field, int def) -> int {
                for (const auto& lvl : levels) {
                    if (lvl["id"] == level_id) {
                        return lvl.value(field, def);
                    }
                }
                return -1;
            };
            bool is_baron = false;
            int d = find_field(mg_config.value("levels", json::array()), "difficulty", 1);
            if (d < 0) {
                d = find_field(mg_config.value("baron_levels", json::array()), "difficulty", 1);
                is_baron = true;
            }
            if (d >= 0) difficulty = d;
            int r = find_field(mg_config.value("levels", json::array()), "rounds", 1);
            if (r < 0) r = find_field(mg_config.value("baron_levels", json::array()), "rounds", 1);
            if (r >= 0) total_rounds = r;

            // Resolve schedule file for this level
            std::string schedule_file;
            if (!is_baron && mg_config.contains("schedule_file")) {
                schedule_file = mg_config["schedule_file"].get<std::string>();
            } else if (is_baron && mg_config.contains("baron_schedule_file")) {
                schedule_file = mg_config["baron_schedule_file"].get<std::string>();
            }

            // Load map metadata and query completion count
            map_metadata = load_map_for_level(mg_config, level_id);
            td_spawn_context local_spawn_context = build_td_spawn_context(map_metadata);
            int kickoff_completed = query_td_completed_count(db, character_id);

            if (!schedule_file.empty()) {
                json sched = load_spawn_schedule_for_round(config_cache, schedule_file, level_id, 0, difficulty, total_rounds, campaign_display_name_key, kickoff_completed, local_spawn_context);
                spawn_schedule = sched;
                std::cerr << "[tdRound] Using schedule file '" << schedule_file
                          << "' for level " << level_id
                          << " total_rounds=" << total_rounds
                          << " display_name_key=" << campaign_display_name_key << std::endl;
            } else {
                spawn_schedule = generate_td_spawn_schedule(config_cache, difficulty, 0, kickoff_completed, local_spawn_context);
            }
        } else {
            td_spawn_context empty_spawn_context;
            int kickoff_completed = 0;
            if (character_id > 0) kickoff_completed = query_td_completed_count(db, character_id);
            spawn_schedule = generate_td_spawn_schedule(config_cache, difficulty, 0, kickoff_completed, empty_spawn_context);
        }
        }

        if (mini_game == "tower_defense" && spawn_schedule.empty()) {
            response.error = "Tower Defense wave template missing or invalid";
            return response;
        }

        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        // Grant starting unlocks on first play
        UnitUnlockCalculator::grant_starting_unlocks(config_cache.snapshot(), db, character_id, now);

        player_state_db::start_mini_game(db, character_id, mini_game, level_id, now);

        const int starting_gold =
            (mini_game == "tower_defense" && mini_games_config.contains("tower_defense"))
                ? resolve_td_starting_gold(mini_games_config["tower_defense"], level_id)
                : 100;
        const int round_gold_limit =
            (mini_game == "tower_defense" && mini_games_config.contains("tower_defense"))
                ? resolve_td_round_gold_limit(
                      mini_games_config["tower_defense"], level_id)
                : 1000;
        auto session = player_state_db::create_game_session(
            db, character_id, mini_game, level_id, difficulty, total_rounds,
            starting_gold, round_gold_limit, now);
        player_state_db::store_spawn_schedule(db, session.id, spawn_schedule);
        player_state_db::store_session_map(db, session.id, map_metadata);

        // (map_metadata already loaded above for spawn schedule generation)

        // Log diagnostics for map loading
        std::cerr << "[tdRound] Kickoff: character=" << character_id
                  << " phase=" << state.game_phase
                  << " level_id=" << level_id
                  << " is_random=" << is_random
                  << " map_file=";
        if (mini_games_config.contains(mini_game)) {
            const auto& mg_config = mini_games_config[mini_game];
            std::string mf;
            for (const auto& lvl : mg_config.value("levels", json::array())) {
                if (lvl["id"] == level_id && lvl.contains("map")) {
                    mf = lvl["map"].get<std::string>();
                    break;
                }
            }
            std::cerr << (mf.empty() ? "(none)" : mf);
        } else {
            std::cerr << "no_mini_games_config";
        }
        std::cerr << " map_metadata_keys=" << map_metadata.size()
                  << " image_filename=";
        if (map_metadata.contains("image_filename")) {
            std::cerr << map_metadata["image_filename"].get<std::string>();
        } else {
            std::cerr << "(missing)";
        }
        std::cerr << std::endl;

        response.data["session_id"] = session.id;
        response.data["character_id"] = character_id;
        response.data["mini_game"] = mini_game;
        response.data["level_id"] = level_id;
        response.data["difficulty"] = difficulty;
        response.data["round_number"] = 1;
        response.data["total_rounds"] = total_rounds;
        response.data["lives"] = session.lives;
        response.data["gold"] = session.gold;
        response.data["round_gold_limit"] = session.round_gold_limit;
        response.data["placements"] = nlohmann::json::array();
        response.data["spawn_schedule"] = spawn_schedule;
        response.data["display_name_key"] = campaign_display_name_key;
        response.data["map_metadata"] = map_metadata;

        // Load full catalogs for the client
        response.data["mobs"] = config_cache.getTowerDefenseMobs();
        response.data["towers"] = config_cache.getTowerDefenseTowers();
        response.data["units"] = config_cache.getTowerDefenseUnits();
        response.data["projectiles"] = config_cache.getTowerDefenseProjectiles();
        response.data["cost_suffix"] = config_cache.getTowerDefenseCostSuffix();
        response.data["ui_theme"] = config_cache.getTowerDefenseUiTheme();
        response.data["piece_order"] = UnitUnlockCalculator::get_piece_order(config_cache.snapshot());

        // Filter towers/units by player unlocks
        {
            json unlocks = UnitUnlockCalculator::get_player_unlocks(db, character_id);
            std::set<std::string> allowed_towers;
            std::set<std::string> allowed_units;
            if (unlocks.contains("towers")) {
                for (const auto& id : unlocks["towers"]) allowed_towers.insert(id.get<std::string>());
            }
            if (unlocks.contains("units")) {
                for (const auto& id : unlocks["units"]) allowed_units.insert(id.get<std::string>());
            }
            if (response.data["towers"].contains("towers") && response.data["towers"]["towers"].is_object()) {
                json filtered = json::object();
                for (auto it = response.data["towers"]["towers"].begin(); it != response.data["towers"]["towers"].end(); ++it) {
                    if (allowed_towers.count(it.key())) filtered[it.key()] = it.value();
                }
                response.data["towers"]["towers"] = filtered;
            }
            if (response.data["units"].contains("units") && response.data["units"]["units"].is_object()) {
                json filtered = json::object();
                for (auto it = response.data["units"]["units"].begin(); it != response.data["units"]["units"].end(); ++it) {
                    if (allowed_units.count(it.key())) filtered[it.key()] = it.value();
                }
                response.data["units"]["units"] = filtered;
            }
        }

        std::cerr << "[tdRound] Filtered: "
                  << response.data["towers"]["towers"].size() << " towers, "
                  << response.data["units"]["units"].size() << " units"
                  << std::endl;

        resolve_td_image_urls(response.data["mobs"]["mobs"], "mobs");
        resolve_td_image_urls(response.data["towers"]["towers"], "towers");
        resolve_td_image_urls(response.data["units"]["units"], "units");
        resolve_td_image_urls(response.data["projectiles"]["projectiles"], "projectiles");

    } catch (const std::exception& e) {
        log_error("handleTDRound(kickoff)", e.what());
        response.error = std::string("Failed to start TD session: ") + e.what();
    }

    return response;
}

static weeding_board::sprite_box parse_weeding_sprite_box(
    const json& block,
    const weeding_board::sprite_box& defaults) {
    weeding_board::sprite_box box = defaults;
    if (!block.is_object()) return box;
    box.render_width = block.value("render_width", box.render_width);
    box.render_height = block.value("render_height", box.render_height);
    box.overlap_x = block.value("overlap_x", box.overlap_x);
    box.overlap_y = block.value("overlap_y", box.overlap_y);
    return box;
}

static json weeding_sprite_box_json(const weeding_board::sprite_box& box) {
    return json{
        {"render_width", box.render_width},
        {"render_height", box.render_height},
        {"overlap_x", box.overlap_x},
        {"overlap_y", box.overlap_y},
    };
}

static weeding_board::settings load_weeding_board_settings(GameConfigCache& config_cache) {
    weeding_board::settings settings;
    const auto cfg = config_cache.getWeedingBoard();
    if (!cfg.is_object()) return settings;
    const auto& j = *cfg;
    settings.aspect_ratio_tolerance =
        j.value("aspect_ratio_tolerance", settings.aspect_ratio_tolerance);
    settings.min_grid_dimension =
        j.value("min_grid_dimension", settings.min_grid_dimension);
    settings.max_grid_dimension =
        j.value("max_grid_dimension", settings.max_grid_dimension);
    settings.default_rock_probability =
        j.value("default_rock_probability", settings.default_rock_probability);
    settings.min_open_bottom_cells =
        j.value("min_open_bottom_cells", settings.min_open_bottom_cells);
    settings.rock_image_file = j.value("rock_image_file", std::string{});
    settings.rock_sprite =
        parse_weeding_sprite_box(j.value("rock_sprite", json{}), settings.rock_sprite);
    return settings;
}

static weeding_board::shape_rule parse_weeding_shape_rule(const json& block) {
    weeding_board::shape_rule rule;
    if (!block.is_object()) return rule;
    rule.base_cols = block.value("base_cols", 0);
    rule.base_rows = block.value("base_rows", 0);
    rule.max_col_delta = block.value("max_col_delta", 0);
    rule.max_row_delta = block.value("max_row_delta", 0);
    return rule;
}

static weeding_board::shape_rule default_campaign_shape_rule(GameConfigCache& config_cache) {
    weeding_board::shape_rule rule;
    rule.base_cols = 4;
    rule.base_rows = 4;
    const auto cfg = config_cache.getWeedingBoard();
    if (cfg.is_object() && cfg->contains("campaign_board") &&
        (*cfg)["campaign_board"].is_object()) {
        rule = parse_weeding_shape_rule((*cfg)["campaign_board"]);
    }
    return rule;
}

static std::vector<std::pair<int, int>> parse_weeding_rocks(const json& level_def) {
    std::vector<std::pair<int, int>> rocks;
    if (!level_def.is_object() || !level_def.contains("rocks") ||
        !level_def["rocks"].is_array()) {
        return rocks;
    }
    for (const auto& entry : level_def["rocks"]) {
        if (entry.contains("x") && entry.contains("y") &&
            entry["x"].is_number_integer() && entry["y"].is_number_integer()) {
            rocks.push_back({entry["x"].get<int>(), entry["y"].get<int>()});
        }
    }
    return rocks;
}

static std::vector<weeding_board::plant_placement> parse_weeding_plant_placements(
    const json& level_def) {
    std::vector<weeding_board::plant_placement> placements;
    if (!level_def.is_object() || !level_def.contains("initial_plants") ||
        !level_def["initial_plants"].is_array()) {
        return placements;
    }
    for (const auto& entry : level_def["initial_plants"]) {
        if (!entry.contains("x") || !entry.contains("y") ||
            !entry["x"].is_number_integer() || !entry["y"].is_number_integer() ||
            !entry.contains("plant") || !entry["plant"].is_string()) {
            continue;
        }
        placements.push_back({
            entry["x"].get<int>(),
            entry["y"].get<int>(),
            entry["plant"].get<std::string>()
        });
    }
    return placements;
}

static weeding_board::dimensions resolve_campaign_dimensions(
    GameConfigCache& config_cache,
    const json& level_def,
    const json& map_meta,
    int level_id) {
    const auto settings = load_weeding_board_settings(config_cache);
    const double live_aspect = weeding_board::live_area_aspect(map_meta);
    if (live_aspect <= 0.0) {
        throw std::runtime_error("Map has an invalid grid_bounds live area");
    }

    weeding_board::shape_rule rule = default_campaign_shape_rule(config_cache);
    if (level_def.is_object() && level_def.contains("board") &&
        level_def["board"].is_object()) {
        const auto& board_block = level_def["board"];
        if (board_block.contains("grid_cols") && board_block.contains("grid_rows")) {
            const weeding_board::dimensions exact{
                board_block.value("grid_cols", 0),
                board_block.value("grid_rows", 0)
            };
            if (!weeding_board::board_dimensions_valid(settings, exact) ||
                !weeding_board::board_shape_fits(settings, live_aspect, exact.cols, exact.rows)) {
                throw std::runtime_error("Level board shape is outside the map aspect tolerance");
            }
            return exact;
        }
        if (board_block.contains("base_cols") && board_block.contains("base_rows")) {
            rule = parse_weeding_shape_rule(board_block);
        }
    }

    const auto resolved = weeding_board::resolve_campaign_shape(
        settings, rule, live_aspect, level_id);
    if (!resolved.has_value()) {
        throw std::runtime_error("No valid board shape for this map/aspect");
    }
    return *resolved;
}

static std::vector<weeding_board::board_option> load_weeding_board_options(
    GameConfigCache& config_cache,
    const std::string& map_filename = "") {
    std::vector<weeding_board::board_option> options;
    const auto ongoing = config_cache.getWeedingOngoing();
    if (!ongoing.is_object()) return options;
    const std::string effective_map = map_filename.empty()
        ? ongoing->value("map", std::string("map_1.json"))
        : map_filename;
    const auto map_opt = config_cache.loadWeedingMap(effective_map);
    if (!map_opt.has_value()) return options;

    const auto settings = load_weeding_board_settings(config_cache);
    const double live_aspect = weeding_board::live_area_aspect(*map_opt);
    if (live_aspect <= 0.0) return options;

    weeding_board::shape_rule rule;
    if (ongoing->contains("board_generation") &&
        (*ongoing)["board_generation"].is_object()) {
        rule = parse_weeding_shape_rule((*ongoing)["board_generation"]);
    }
    const int tiles_per_reward = ongoing->value("tiles_per_reward_pence", 0);
    return weeding_board::generate_ongoing_options(
        settings, rule, live_aspect, tiles_per_reward);
}

static std::optional<weeding_board::board_option> find_weeding_board_option(
    const std::vector<weeding_board::board_option>& options,
    int cols,
    int rows) {
    for (const auto& option : options) {
        if (option.dims.cols == cols && option.dims.rows == rows) {
            return option;
        }
    }
    return std::nullopt;
}

static bool ongoing_difficulty_allowed(const json& ongoing_config, int difficulty) {
    if (!ongoing_config.contains("difficulty_options") ||
        !ongoing_config["difficulty_options"].is_array()) {
        return true;
    }
    for (const auto& entry : ongoing_config["difficulty_options"]) {
        if (entry.is_number_integer() && entry.get<int>() == difficulty) return true;
    }
    return false;
}

static json board_options_to_json(
    const std::vector<weeding_board::board_option>& options) {
    json result = json::array();
    for (const auto& option : options) {
        result.push_back({
            {"grid_cols", option.dims.cols},
            {"grid_rows", option.dims.rows},
            {"tile_count", option.tile_count},
            {"reward_pence", option.reward_pence}
        });
    }
    return result;
}

ApiResponse handleWeedingStart(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
        auto state = player_state_db::get_player_game_state(db, character_id);

        // Check not already in another mini-game
        if (state.current_mini_game.has_value()) {
            if (*state.current_mini_game == "weeding") {
                // Try to resume active session
                auto existing = player_state_db::get_active_weeding_session(db, character_id);
                if (existing.has_value()) {
                    auto& sess = *existing;
                    auto& sj = sess.session_json;

                    // Load fresh configs
                    const auto plants_handle = config_cache.getWeedingPlants();
                    const auto& plants = *plants_handle;
                    const auto tools_handle = config_cache.getWeedingTools();
                    const auto& tools = *tools_handle;
                    const auto specials_handle = config_cache.getWeedingSpecials();
                    const auto& specials = *specials_handle;

                    // Reload map metadata
                    std::string map_id = sj.value("map_id", std::string("map_1.json"));
                    nlohmann::json map_meta;
                    auto map_opt = config_cache.loadWeedingMap(map_id);
                    if (map_opt.has_value()) {
                        map_meta = *map_opt;
                    } else {
                        map_meta["id"] = "map_1";
                        map_meta["image_file"] = "map_1.png";
                        map_meta["grid_bounds"] = {{"x", 0.18}, {"y", 0.18}, {"width", 0.59}, {"height", 0.73}};
                    }

                    // Convert configs to arrays
                    json tools_arr = json::array();
                    for (auto it = tools.begin(); it != tools.end(); ++it) {
                        json entry = it.value();
                        entry["id"] = it.key();
                        tools_arr.push_back(entry);
                    }
                    json plants_arr = json::array();
                    for (auto it = plants.begin(); it != plants.end(); ++it) {
                        json entry = it.value();
                        entry["id"] = it.key();
                        plants_arr.push_back(entry);
                    }
                    json specials_arr = json::array();
                    for (auto it = specials.begin(); it != specials.end(); ++it) {
                        json entry = it.value();
                        entry["id"] = it.key();
                        specials_arr.push_back(entry);
                    }

                    // Load level config to apply filtering and text
                    json allowed_weeds;
                    json allowed_tools_list;
                    json allowed_smother_crops;
                    json text_intro_val;
                    json text_outro_val;
                    {
                        const auto& mini_games_config = config_cache.getMiniGames();
                        if (mini_games_config.contains("weeding")) {
                            const auto& weeding_config = mini_games_config["weeding"];
                            std::string sched_file = resolve_schedule_file(weeding_config, sess.level_id);
                            if (!sched_file.empty()) {
                                auto level_config_opt = config_cache.loadWeedingLevelConfig(sched_file);
                                if (level_config_opt.has_value()) {
                                    const auto& level_config = *level_config_opt;
                                    std::string lid_str = std::to_string(sess.level_id);
                                    if (level_config.contains("levels") && level_config["levels"].contains(lid_str)) {
                                        const auto& lvl = level_config["levels"][lid_str];
                                        if (lvl.contains("allowed_weeds") && lvl["allowed_weeds"].is_array()) {
                                            allowed_weeds = lvl["allowed_weeds"];
                                        }
                                        if (lvl.contains("allowed_tools") && lvl["allowed_tools"].is_array()) {
                                            allowed_tools_list = lvl["allowed_tools"];
                                        }
                                        if (lvl.contains("allowed_smother_crops") && lvl["allowed_smother_crops"].is_array()) {
                                            allowed_smother_crops = lvl["allowed_smother_crops"];
                                        }
                                        if (lvl.contains("text_intro")) text_intro_val = lvl["text_intro"];
                                        if (lvl.contains("text_outro")) text_outro_val = lvl["text_outro"];
                                    }
                                }
                            }
                        }
                    }

                    // Filter tools by allowed_tools if specified
                    if (!allowed_tools_list.is_null() && allowed_tools_list.is_array()) {
                        json filtered = json::array();
                        for (auto& t : tools_arr) {
                            for (auto& a : allowed_tools_list) {
                                if (t["id"] == a) {
                                    filtered.push_back(t);
                                    break;
                                }
                            }
                        }
                        tools_arr = std::move(filtered);
                    }

                    // Filter plants by allowed_weeds / allowed_smother_crops if specified
                    if (!allowed_weeds.is_null() || !allowed_smother_crops.is_null()) {
                        json filtered = json::array();
                        for (auto& p : plants_arr) {
                            bool is_smother = p.contains("is_smother_crop") && p["is_smother_crop"].get<bool>();
                            bool include = false;
                            if (is_smother) {
                                if (allowed_smother_crops.is_null()) {
                                    include = true;
                                } else {
                                    for (auto& a : allowed_smother_crops) {
                                        if (p["id"] == a) { include = true; break; }
                                    }
                                }
                            } else {
                                if (allowed_weeds.is_null()) {
                                    include = true;
                                } else {
                                    for (auto& a : allowed_weeds) {
                                        if (p["id"] == a) { include = true; break; }
                                    }
                                }
                            }
                            if (include) filtered.push_back(p);
                        }
                        plants_arr = std::move(filtered);
                    }

                    // Build response from session state + fresh configs
                    response.data["session_id"] = sess.id;
                    response.data["character_id"] = character_id;
                    if (!sj.contains("grid_cols") || !sj.contains("grid_rows")) {
                        response.error = "Session is missing board dimensions";
                        return response;
                    }
                    const int session_cols = sj["grid_cols"].get<int>();
                    const int session_rows = sj["grid_rows"].get<int>();
                    response.data["level_id"] = sess.level_id;
                    response.data["board"] = sj["board"];
                    response.data["grid_cols"] = session_cols;
                    response.data["grid_rows"] = session_rows;
                    const weeding_board::settings resume_board_settings =
                        load_weeding_board_settings(config_cache);
                    response.data["rock_image_file"] =
                        resume_board_settings.rock_image_file;
                    response.data["rock_sprite"] =
                        weeding_sprite_box_json(resume_board_settings.rock_sprite);
                    response.data["round"] = sj.value("round", 1);
                    response.data["actions_remaining"] = sj.value("actions_remaining", 2);
                    response.data["equipped_tool"] = sj.value("equipped_tool", "sickle");
                    response.data["par"] = sj.value("par", 12);
                    response.data["won"] = sj.value("won", false);
                    response.data["score"] = sj.value("score", 0);
                    response.data["available_tools"] = tools_arr;
                    response.data["available_plants"] = plants_arr;
                    response.data["available_specials"] = specials_arr;
                    response.data["map_metadata"] = map_meta;
                    response.data["message"] = "Weeding session resumed";
                    response.data["message_id"] = "wd_session_resumed";

                    if (!text_intro_val.is_null()) {
                        response.data["text_intro_id"] = text_intro_val;
                    }
                    if (!text_outro_val.is_null()) {
                        response.data["text_outro_id"] = text_outro_val;
                    }

                    return response;
                }
                // Stale current_mini_game — clear it and start fresh
                auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                player_state_db::clear_current_mini_game(db, character_id, now);
            } else {
                response.error = "Already in a mini-game: " + *state.current_mini_game;
                return response;
            }
        }

        // Phase transition recovery: all levels done but game phase stuck
        if (state.game_phase == "initial_mission") {
            auto remaining = player_state_db::get_next_incomplete_level(db, character_id, "weeding", 9);
            if (!remaining) {
                auto now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
                player_state_db::earn_land_patent(db, character_id, now_ts);
                player_state_db::clear_current_mini_game(db, character_id, now_ts);
                response.data["land_patent_earned"] = true;
                response.data["game_phase"] = "land_patent";
                return response;
            }
        }

        // Determine level_id based on game phase
        int level_id = 0;
        if (body.contains("level_id") && body["level_id"].is_number_integer() && body["level_id"].get<int>() > 0) {
            level_id = body["level_id"].get<int>();
        } else if (state.game_phase == "initial_mission") {
            auto next = player_state_db::get_next_incomplete_level(db, character_id, "weeding", 9);
            if (!next) {
                response.error = "All weeding levels completed";
                return response;
            }
            level_id = *next;
            if (level_id > 1) {
                bool prev = player_state_db::has_completed_previous_level(db, character_id, "weeding", level_id);
                if (!prev) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else if (state.game_phase == "baron_track") {
            auto next = player_state_db::get_next_incomplete_level(db, character_id, "weeding", 25);
            if (!next) {
                response.error = "All baron weeding levels completed";
                return response;
            }
            level_id = *next;
            if (level_id > 1) {
                bool prev = player_state_db::has_completed_previous_level(db, character_id, "weeding", level_id);
                if (!prev) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else {
            level_id = 0;
        }

        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        // Set current_mini_game
        player_state_db::start_mini_game(db, character_id, "weeding", level_id, now);

        // Load weeding configs
        const auto plants_handle = config_cache.getWeedingPlants();
        const auto& plants = *plants_handle;
        const auto tools_handle = config_cache.getWeedingTools();
        const auto& tools = *tools_handle;
        const auto specials_handle = config_cache.getWeedingSpecials();
        const auto& specials = *specials_handle;

        // Determine difficulty, map, and level rules.
        weeding_board::settings board_settings = load_weeding_board_settings(config_cache);
        int difficulty = 1;
        std::string map_filename = "map_1.json";
        nlohmann::json map_meta;
        json level_def = json::object();
        json allowed_weeds;
        json allowed_tools_list;
        json allowed_smother_crops;
        json text_intro_val;
        json text_outro_val;
        double rock_probability = board_settings.default_rock_probability;
        std::vector<std::pair<int, int>> explicit_rocks;
        std::vector<weeding_board::plant_placement> explicit_plants;
        bool weeding_level_resolved = false;

        if (level_id > 0) {
            // Resolve level config file (wildlands_marche.json or great_wildlands_marche.json)
            const auto& mini_games_config = config_cache.getMiniGames();
            std::string schedule_file;
            if (mini_games_config.contains("weeding")) {
                const auto& weeding_config = mini_games_config["weeding"];
                schedule_file = resolve_schedule_file(weeding_config, level_id);
                if (!schedule_file.empty()) {
                    auto level_config_opt = config_cache.loadWeedingLevelConfig(schedule_file);
                    if (level_config_opt.has_value()) {
                        const auto& level_config = *level_config_opt;
                        std::string lid_str = std::to_string(level_id);
                        if (level_config.contains("levels") && level_config["levels"].contains(lid_str)) {
                            weeding_level_resolved = true;
                            const auto& lvl = level_config["levels"][lid_str];
                            level_def = lvl;
                            map_filename = lvl.value("map", map_filename);
                            difficulty = lvl.value("difficulty", 1);
                            if (lvl.contains("allowed_weeds") && lvl["allowed_weeds"].is_array()) {
                                allowed_weeds = lvl["allowed_weeds"];
                            }
                            if (lvl.contains("allowed_tools") && lvl["allowed_tools"].is_array()) {
                                allowed_tools_list = lvl["allowed_tools"];
                            }
                            if (lvl.contains("allowed_smother_crops") && lvl["allowed_smother_crops"].is_array()) {
                                allowed_smother_crops = lvl["allowed_smother_crops"];
                            }
                            if (lvl.contains("text_intro")) text_intro_val = lvl["text_intro"];
                            if (lvl.contains("text_outro")) text_outro_val = lvl["text_outro"];
                            if (lvl.contains("rock_probability") && lvl["rock_probability"].is_number()) {
                                rock_probability = lvl["rock_probability"].get<double>();
                            }
                            explicit_rocks = parse_weeding_rocks(lvl);
                            explicit_plants = parse_weeding_plant_placements(lvl);
                        }
                    }
                }
            }
            if (difficulty < 1) difficulty = 1;
            if (!weeding_level_resolved) {
                if (schedule_file.empty()) {
                    std::cerr << "[weeding] level " << level_id
                              << " has no schedule file in mini_games.json; using board defaults"
                              << std::endl;
                } else {
                    std::cerr << "[weeding] level " << level_id << " missing from "
                              << schedule_file << "; using board defaults (rock_probability="
                              << rock_probability << ")" << std::endl;
                }
            }
        } else {
            // Ongoing (level 0): difficulty and board option selected by the player.
            const auto ongoing_config = resolve_ongoing_config(config_cache, "weeding");
            if (ongoing_config.isNull()) {
                response.error = "Ongoing weeding config unavailable";
                return response;
            }
            difficulty = body.value("difficulty", ongoing_config->value("default_difficulty", 1));
            if (!ongoing_difficulty_allowed(*ongoing_config, difficulty)) {
                response.error = "Invalid difficulty for ongoing weeding";
                return response;
            }
            map_filename = ongoing_config->value("map", std::string("map_1.json"));
            rock_probability = ongoing_config->value(
                "rock_probability", board_settings.default_rock_probability);
        }

        auto map_opt = config_cache.loadWeedingMap(map_filename);
        if (map_opt.has_value()) {
            map_meta = *map_opt;
        } else {
            // Fallback map metadata
            map_meta["id"] = "map_1";
            map_meta["image_file"] = "map_1.png";
            map_meta["grid_bounds"] = {{"x", 0.18}, {"y", 0.18}, {"width", 0.59}, {"height", 0.73}};
        }

        weeding_board::dimensions dims;
        if (level_id > 0) {
            dims = resolve_campaign_dimensions(config_cache, level_def, map_meta, level_id);
        } else {
            const auto ongoing_config = resolve_ongoing_config(config_cache, "weeding");
            const auto board_options = load_weeding_board_options(config_cache, map_filename);
            if (board_options.empty()) {
                response.error = "No valid ongoing board sizes for this map";
                return response;
            }

            const int requested_cols = body.value("grid_cols", 0);
            const int requested_rows = body.value("grid_rows", 0);
            if (requested_cols <= 0 || requested_rows <= 0) {
                response.error = "grid_cols and grid_rows required for ongoing weeding";
                return response;
            }

            const auto option = find_weeding_board_option(
                board_options, requested_cols, requested_rows);
            if (!option.has_value()) {
                response.error = "Invalid board size for ongoing weeding";
                return response;
            }
            dims = option->dims;
        }

        // Initialize RNG
        std::mt19937 rng(static_cast<unsigned>(now + character_id + level_id));

        // Initialize board
        nlohmann::json board = weeding_logic::initialize_board(
            config_cache.snapshot(),
            dims,
            explicit_rocks,
            explicit_plants,
            difficulty,
            allowed_weeds,
            rock_probability,
            board_settings.min_open_bottom_cells,
            rng);

        std::cout << "[weeding] level=" << level_id
                  << " rock_probability=" << rock_probability
                  << " rocks=" << weeding_board::count_blocked_cells(board, dims)
                  << " min_open_bottom=" << board_settings.min_open_bottom_cells
                  << std::endl;

        // Compute par
        int par = weeding_logic::estimate_weed_clearing_rounds(board, dims, plants, difficulty);
        if (par < 1) par = 1;

        // Build initial session state JSON
        json session_json;
        session_json["board"] = board;
        session_json["grid_cols"] = dims.cols;
        session_json["grid_rows"] = dims.rows;
        session_json["difficulty"] = difficulty;
        session_json["round"] = 1;
        session_json["actions_remaining"] = 2;
        session_json["last_action_was_switch"] = false;
        session_json["equipped_tool"] = "sickle";
        session_json["par"] = par;
        session_json["won"] = false;
        session_json["score"] = 0;
        session_json["map_id"] = map_filename;

        // Create weeding session in DB
        auto session = player_state_db::create_weeding_session(db, character_id, level_id, now, session_json);

        // Convert tools object to array
        json tools_arr = json::array();
        for (auto it = tools.begin(); it != tools.end(); ++it) {
            json tool_entry = it.value();
            tool_entry["id"] = it.key();
            tools_arr.push_back(tool_entry);
        }

        // Filter tools by allowed_tools if specified
        if (!allowed_tools_list.is_null() && allowed_tools_list.is_array()) {
            json filtered = json::array();
            for (auto& t : tools_arr) {
                for (auto& a : allowed_tools_list) {
                    if (t["id"] == a) {
                        filtered.push_back(t);
                        break;
                    }
                }
            }
            tools_arr = std::move(filtered);
        }

        // Convert plants object to array
        json plants_arr = json::array();
        for (auto it = plants.begin(); it != plants.end(); ++it) {
            json plant_entry = it.value();
            plant_entry["id"] = it.key();
            plants_arr.push_back(plant_entry);
        }

        // Filter plants by allowed_weeds / allowed_smother_crops if specified
        if (!allowed_weeds.is_null() || !allowed_smother_crops.is_null()) {
            json filtered = json::array();
            for (auto& p : plants_arr) {
                bool is_smother = p.contains("is_smother_crop") && p["is_smother_crop"].get<bool>();
                bool include = false;
                if (is_smother) {
                    if (allowed_smother_crops.is_null()) {
                        include = true;
                    } else {
                        for (auto& a : allowed_smother_crops) {
                            if (p["id"] == a) { include = true; break; }
                        }
                    }
                } else {
                    if (allowed_weeds.is_null()) {
                        include = true;
                    } else {
                        for (auto& a : allowed_weeds) {
                            if (p["id"] == a) { include = true; break; }
                        }
                    }
                }
                if (include) filtered.push_back(p);
            }
            plants_arr = std::move(filtered);
        }

        // Convert specials object to array
        json specials_arr = json::array();
        for (auto it = specials.begin(); it != specials.end(); ++it) {
            json special_entry = it.value();
            special_entry["id"] = it.key();
            specials_arr.push_back(special_entry);
        }

        // Build response
        response.data["session_id"] = session.id;
        response.data["character_id"] = character_id;
        response.data["level_id"] = level_id;
        response.data["board"] = board;
        response.data["grid_cols"] = dims.cols;
        response.data["grid_rows"] = dims.rows;
        response.data["rock_image_file"] = board_settings.rock_image_file;
        response.data["rock_sprite"] = weeding_sprite_box_json(board_settings.rock_sprite);
        response.data["round"] = 1;
        response.data["actions_remaining"] = 2;
        response.data["equipped_tool"] = "sickle";
        response.data["par"] = par;
        response.data["won"] = false;
        response.data["score"] = 0;
        response.data["available_tools"] = tools_arr;
        response.data["available_plants"] = plants_arr;
        response.data["available_specials"] = specials_arr;
        response.data["map_metadata"] = map_meta;
        response.data["message"] = "Weeding session started";
        response.data["message_id"] = "wd_session_started";

        if (!text_intro_val.is_null()) {
            response.data["text_intro_id"] = text_intro_val;
        }
        if (!text_outro_val.is_null()) {
            response.data["text_outro_id"] = text_outro_val;
        }

    } catch (const std::exception& e) {
        log_error("handleWeedingStart", e.what());
        response.error = std::string("Failed to start weeding: ") + e.what();
    }

    return response;
}

ApiResponse handleWeedingTurn(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    if (!body.contains("session_id") || !body["session_id"].is_number_integer()) {
        response.error = "session_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    int session_id = body["session_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        // Get session
        auto session_opt = player_state_db::get_weeding_session(db, session_id);
        if (!session_opt.has_value()) {
            response.error = "Weeding session not found or already completed";
            return response;
        }

        auto session = *session_opt;
        if (session.character_id != character_id) {
            response.error = "Session does not belong to this character";
            return response;
        }

        if (session.state != "active") {
            response.error = "Session is not active (state: " + session.state + ")";
            return response;
        }

        if (!session.session_json.is_object() || session.session_json.empty()) {
            response.error = "Session has invalid state data";
            return response;
        }

        // Check forfeit separately
        if (body.contains("action_type") && body["action_type"].is_string() && body["action_type"].get<std::string>() == "forfeit") {
            auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            player_state_db::update_weeding_session(db, session_id, session.session_json, "forfeited", now);
            player_state_db::clear_current_mini_game(db, character_id, now);

            // Process end_mini_game for forfeit
            auto end_result = player_state_db::end_mini_game(db, character_id, "weeding", session.level_id, false, 0, now,
                (session.level_id <= 9) ? 9 : 25);

            response.data["won"] = false;
            response.data["score"] = 0;
            response.data["completed"] = false;
            response.data["game_over"] = true;
            response.data["new_best_score"] = end_result.new_best_score;
            response.data["times_played"] = end_result.new_times_played;
            response.data["message"] = "Forfeited";
            response.data["message_id"] = "wd_forfeit_status";

            auto updated_state = player_state_db::get_player_game_state(db, character_id);
            response.data["game_phase"] = updated_state.game_phase;

            return response;
        }

        // Parse actions array
        if (!body.contains("actions") || !body["actions"].is_array()) {
            response.error = "actions array required";
            return response;
        }

        auto actions = body["actions"];
        if (actions.empty()) {
            response.error = "actions array cannot be empty";
            return response;
        }

        // Initialize RNG using session_id and round number
        int current_round = session.session_json.value("round", 1);
        std::mt19937 rng(static_cast<unsigned>(
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()) +
            session_id * 1000 +
            current_round));

        // Save board before any actions for final diff
        nlohmann::json old_board = session.session_json["board"];

        // Process all actions sequentially
        std::optional<WeedingActionResult> last_result;
        for (const auto& action_body : actions) {
            WeedingActionRequest action_req;
            action_req.action_type = json_helpers::json_string_or_empty(action_body, "action_type");
            action_req.tool_id = json_helpers::json_string_or_empty(action_body, "tool_id");
            action_req.target_x = action_body.value("target_x", -1);
            action_req.target_y = action_body.value("target_y", -1);
            action_req.crop_id = json_helpers::json_string_or_empty(action_body, "crop_id");

            if (action_req.action_type.empty()) {
                response.error = "action_type required in action";
                return response;
            }

            auto result = weeding_logic::process_action(config_cache.snapshot(), session.session_json, action_req, rng, false);

            if (!result.valid) {
                response.error = result.error;
                return response;
            }

            last_result = result;
            if (result.won) break;
        }

        if (!last_result.has_value()) {
            response.error = "No actions processed";
            return response;
        }

        auto& result = *last_result;

        // Extract single diff from before all actions to after all actions
        if (!session.session_json.contains("grid_cols") ||
            !session.session_json.contains("grid_rows")) {
            response.error = "Session is missing board dimensions";
            return response;
        }
        const weeding_board::dimensions turn_dims{
            session.session_json["grid_cols"].get<int>(),
            session.session_json["grid_rows"].get<int>()
        };
        if (turn_dims.cols <= 0 || turn_dims.rows <= 0) {
            response.error = "Session has invalid board dimensions";
            return response;
        }
        auto final_changes = weeding_logic::extract_board_changes(
            old_board, session.session_json["board"], turn_dims);

        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        // One DB write
        player_state_db::update_weeding_session(db, session_id, session.session_json,
            result.won ? "won" : "active", now);

        response.data["round"] = result.round;
        response.data["actions_remaining"] = result.actions_remaining;
        response.data["equipped_tool"] = result.equipped_tool;
        response.data["board_changes"] = final_changes;
        response.data["won"] = result.won;
        response.data["score"] = result.score;
        response.data["par"] = result.par;
        response.data["message"] = result.won ? result.message : "";
        response.data["message_id"] = result.won ? result.message_id : "";
        response.data["board"] = session.session_json["board"];

        if (result.won) {
            // Game over — finalize
            player_state_db::clear_current_mini_game(db, character_id, now);

            auto end_result = player_state_db::end_mini_game(db, character_id, "weeding", session.level_id, true, result.score, now,
                (session.level_id <= 9) ? 9 : 25);

            response.data["game_over"] = true;
            response.data["completed"] = end_result.completed;
            response.data["new_best_score"] = end_result.new_best_score;
            response.data["times_played"] = end_result.new_times_played;
            response.data["all_levels_done"] = end_result.all_levels_done;

            // Phase transitions
            if (end_result.all_levels_done) {
                auto pstate = player_state_db::get_player_game_state(db, character_id);
                bool completion_bonus_awarded = false;
                if (pstate.game_phase == "initial_mission" && !pstate.base_unlocked) {
                    player_state_db::earn_land_patent(db, character_id, now);
                    response.data["land_patent_earned"] = true;
                    completion_bonus_awarded = true;
                } else if (pstate.game_phase == "baron_track") {
                    player_state_db::earn_baron_right(db, character_id, now);
                    response.data["baron_right_earned"] = true;
                    completion_bonus_awarded = true;
                }
                if (completion_bonus_awarded) {
                    const auto& mini_games_config = config_cache.getMiniGames();
                    nlohmann::json completion_bonus = nlohmann::json::object();
                    if (mini_games_config.contains("weeding")) {
                        const auto& mg = mini_games_config["weeding"];
                        completion_bonus = resolve_campaign_completion_bonus(
                            config_cache, mg, "weeding", session.level_id);
                    }
                    const nlohmann::json completion_resources =
                        completion_bonus_resources(completion_bonus);
                    response.data["completion_bonus"] = completion_resources;
                    credit_fiefdom_resource_map(db, character_id, completion_resources);
                }
                pstate = player_state_db::get_player_game_state(db, character_id);
                response.data["game_phase"] = pstate.game_phase;
            } else {
                auto pstate = player_state_db::get_player_game_state(db, character_id);
                response.data["game_phase"] = pstate.game_phase;
            }

            // Level rewards are paid once, on first completion.
            json level_rewards = json::object();
            if (session.level_id > 0 && end_result.first_completion) {
                const auto& mini_games_config = config_cache.getMiniGames();
                if (mini_games_config.contains("weeding")) {
                    const auto& mg = mini_games_config["weeding"];
                    level_rewards = resolve_campaign_level_reward(
                        config_cache, mg, "weeding", session.level_id);
                    credit_fiefdom_resource_map(db, character_id, level_rewards);
                }
            }

            // Ongoing (level 0) games pay silver from the shared reward pool
            if (level_rewards.empty() && session.level_id == 0) {
                const int wd_size = turn_dims.cols * turn_dims.rows;
                int wd_difficulty = session.session_json.value("difficulty", 1);
                fill_ongoing_rewards(config_cache, db, level_rewards, response.data,
                                     character_id, "weeding", wd_difficulty, wd_size, true, now);
            }
            response.data["rewards"] = level_rewards;
        }

    } catch (const std::exception& e) {
        log_error("handleWeedingTurn", e.what());
        response.error = std::string("Failed to process weeding turn: ") + e.what();
    }

    return response;
}

ApiResponse handleGetTourCatalog(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    (void)username;
    (void)client;
    ApiResponse response;
    try {
        const auto tours_config = config_cache.snapshot().getTours();
        const std::string game_filter =
            json_helpers::json_string_or_empty(body, "game");
        json tours = json::array();
        for (const auto& entry : json_helpers::json_array_or_empty(*tours_config, "tours")) {
            if (!entry.is_object()) continue;
            if (!game_filter.empty() &&
                json_helpers::json_string_or_empty(entry, "game") != game_filter) {
                continue;
            }
            tours.push_back(entry);
        }
        response.data["tours"] = std::move(tours);
    } catch (const std::exception& e) {
        log_error("handleGetTourCatalog", e.what());
        response.error = std::string("Failed to load tour catalog: ") + e.what();
    }
    return response;
}

ApiResponse handleGetTourProgress(GameConfigCache& config_cache, const json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client)
{
    (void)config_cache;
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    const auto character_id_opt =
        json_helpers::try_json_field<int64_t>(body, "character_id");
    if (!character_id_opt || *character_id_opt <= 0) {
        response.error = "character_id required";
        return response;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        int64_t character_id = *character_id_opt;
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        json tours = json::array();
        for (const auto& row : tour_progress::list_tour_progress(db, character_id)) {
            tours.push_back(row.to_json());
        }
        response.data["tours"] = std::move(tours);
    } catch (const std::exception& e) {
        log_error("handleGetTourProgress", e.what());
        response.error = std::string("Failed to load tour progress: ") + e.what();
    }
    return response;
}

ApiResponse handleUpdateTourProgress(GameConfigCache& config_cache, const json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client)
{
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    const auto character_id_opt =
        json_helpers::try_json_field<int64_t>(body, "character_id");
    const auto tour_id_opt =
        json_helpers::try_json_field<std::string>(body, "tour_id");
    const auto tour_version_opt =
        json_helpers::try_json_field<int>(body, "tour_version");
    const auto status_opt =
        json_helpers::try_json_field<std::string>(body, "status");
    if (!character_id_opt || *character_id_opt <= 0 || !tour_id_opt ||
        tour_id_opt->empty() || !tour_version_opt || *tour_version_opt <= 0 ||
        !status_opt) {
        response.error =
            "character_id, tour_id, tour_version, and status required";
        return response;
    }

    const std::string& status = *status_opt;
    if (status != "started" && status != "completed" && status != "skipped") {
        response.error = "invalid_tour_status";
        return response;
    }

    const auto last_step_index_opt =
        json_helpers::try_json_field<int>(body, "last_step_index");
    if (body.contains("last_step_index") && !last_step_index_opt) {
        response.error = "invalid_step_index";
        return response;
    }
    const int last_step_index = last_step_index_opt.value_or(0);

    try {
        auto& db = Database::getInstance().gameDB();
        int64_t character_id = *character_id_opt;
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        const auto tours_config = config_cache.snapshot().getTours();
        const auto definition = tour_progress::find_tour_definition(
            *tours_config, *tour_id_opt);
        if (!definition) {
            response.error = "unknown_tour";
            return response;
        }
        const int current_version =
            tour_progress::tour_definition_version(*definition);
        if (current_version <= 0) {
            response.error = "invalid_tour_catalog";
            return response;
        }
        if (*tour_version_opt > current_version) {
            response.error = "tour_version_mismatch";
            return response;
        }

        const int step_count = tour_progress::tour_step_count(*definition);
        if (step_count <= 0 || last_step_index < 0 ||
            last_step_index >= step_count) {
            response.error = "invalid_step_index";
            return response;
        }

        const auto now = std::chrono::system_clock::to_time_t(
            std::chrono::system_clock::now());
        const auto row = tour_progress::upsert_tour_progress(
            db, character_id, *tour_id_opt, *tour_version_opt, status,
            last_step_index, now);
        if (!row) {
            response.error = "Failed to update tour progress";
            return response;
        }
        response.data["tour"] = row->to_json();
    } catch (const std::exception& e) {
        log_error("handleUpdateTourProgress", e.what());
        response.error = std::string("Failed to update tour progress: ") + e.what();
    }
    return response;
}

ApiResponse handleStartMiniGame(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    if (!body.contains("mini_game") || !body["mini_game"].is_string()) {
        response.error = "mini_game required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    std::string mini_game = body["mini_game"].get<std::string>();

    {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
    }

    MiniGameHandler* handler = g_mini_games->get(mini_game);

    if (!handler) {
        response.error = "Unknown mini_game: " + mini_game;
        return response;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        auto state = player_state_db::get_player_game_state(db, character_id);

        if (state.current_mini_game.has_value()) {
            response.error = "Already in a mini-game: " + *state.current_mini_game;
            return response;
        }

        int level_id = 0;
        bool is_random = false;

        if (state.game_phase == "initial_mission") {
            auto next_level = player_state_db::get_next_incomplete_level(db, character_id, mini_game, 9);

            if (!next_level) {
                response.error = "All levels completed for " + mini_game;
                return response;
            }

            level_id = *next_level;

            if (level_id > 1) {
                bool prev_completed = player_state_db::has_completed_previous_level(db, character_id, mini_game, level_id);
                if (!prev_completed) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else if (state.game_phase == "baron_track") {
            auto next_level = player_state_db::get_next_incomplete_level(db, character_id, mini_game, 25);

            if (!next_level) {
                response.error = "All baron levels completed";
                return response;
            }

            level_id = *next_level;

            if (level_id > 1) {
                bool prev_completed = player_state_db::has_completed_previous_level(db, character_id, mini_game, level_id);
                if (!prev_completed) {
                    response.error = "Previous level not completed";
                    return response;
                }
            }
        } else {
            is_random = true;
            level_id = 0;
        }

        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        player_state_db::start_mini_game(db, character_id, mini_game, level_id, now);

        MiniGameContext ctx;
        ctx.character_id = character_id;
        ctx.level_id = level_id;
        ctx.is_random_generation = is_random;

        nlohmann::json level_config = handler->start_level(ctx);
        response.data = level_config;
        response.data["character_id"] = character_id;

    } catch (const std::exception& e) {
        log_error("handleStartMiniGame", e.what());
        response.error = std::string("Failed to start mini-game: ") + e.what();
    }

    return response;
}

ApiResponse handleEndMiniGame(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    if (!body.contains("mini_game") || !body["mini_game"].is_string()) {
        response.error = "mini_game required";
        return response;
    }

    if (!body.contains("won") || !body["won"].is_boolean()) {
        response.error = "won (boolean) required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    std::string mini_game = body["mini_game"].get<std::string>();
    bool won = body["won"].get<bool>();
    int score = body.value("score", 0);

    {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
    }

        int level_id = 0;
        if (body.contains("level_id") && body["level_id"].is_number_integer()) {
            level_id = body["level_id"].get<int>();
        }

        MiniGameHandler* handler = g_mini_games->get(mini_game);

    if (!handler) {
        response.error = "Unknown mini_game: " + mini_game;
        return response;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        auto state = player_state_db::get_player_game_state(db, character_id);

        // Determine expected total levels based on game phase
        int expected_total_levels = (state.game_phase == "baron_track") ? 25 : 9;

        if (!state.current_mini_game.has_value() || *state.current_mini_game != mini_game) {
            response.error = "Not currently playing " + mini_game;
            return response;
        }

        if (level_id == 0 && state.current_level_id.has_value()) {
            level_id = *state.current_level_id;
        }

        auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        MiniGameContext ctx;
        ctx.character_id = character_id;
        ctx.level_id = level_id;
        ctx.is_random_generation = (state.game_phase != "initial_mission");

        MiniGameResult result;
        result.won = won;
        result.score = score;

        nlohmann::json outcome = handler->end_level(ctx, result);

        auto end_result = player_state_db::end_mini_game(db, character_id, mini_game, level_id, won, score, now, expected_total_levels);

        response.data["completed"] = end_result.completed;
        response.data["score"] = score;
        response.data["new_best_score"] = end_result.new_best_score;
        response.data["times_played"] = end_result.new_times_played;
        response.data["all_levels_done"] = end_result.all_levels_done;
        response.data["base_unlocked"] = false;
        response.data["rewards"] = nlohmann::json::object();

        bool base_unlocked_this_run = false;

        // Handle phase transitions based on all-levels-done
        response.data["land_patent_earned"] = false;
        response.data["baron_right_earned"] = false;

        if (won && end_result.all_levels_done) {
            bool completion_bonus_awarded = false;
            if (state.game_phase == "initial_mission" && !state.base_unlocked) {
                // Transition to land_patent phase
                player_state_db::earn_land_patent(db, character_id, now);
                response.data["land_patent_earned"] = true;
                completion_bonus_awarded = true;
            } else if (state.game_phase == "baron_track") {
                // Transition to baron_right phase
                player_state_db::earn_baron_right(db, character_id, now);
                response.data["baron_right_earned"] = true;
                completion_bonus_awarded = true;
            }

            if (completion_bonus_awarded) {
                const auto& mini_games_config = config_cache.getMiniGames();
                nlohmann::json completion_bonus = nlohmann::json::object();
                if (mini_games_config.contains(mini_game)) {
                    const auto& mg_config = mini_games_config[mini_game];
                    completion_bonus = resolve_campaign_completion_bonus(
                        config_cache, mg_config, mini_game, level_id);
                }
                const nlohmann::json completion_resources =
                    completion_bonus_resources(completion_bonus);
                response.data["completion_bonus"] = completion_resources;
                credit_fiefdom_resource_map(db, character_id, completion_resources);
            }
        }

        nlohmann::json level_rewards = nlohmann::json::object();
        if (won && level_id > 0 && end_result.first_completion) {
            const auto& mini_games_config = config_cache.getMiniGames();
            if (mini_games_config.contains(mini_game)) {
                const auto& mg_config = mini_games_config[mini_game];
                level_rewards = resolve_campaign_level_reward(
                    config_cache, mg_config, mini_game, level_id);
                credit_fiefdom_resource_map(db, character_id, level_rewards);
            }
        }

        // Ongoing (level 0) games pay silver from the shared reward pool
        if (level_rewards.empty() && level_id == 0) {
            auto params = fetch_ongoing_session_params(db, character_id, mini_game);
            if (params.has_value()) {
                fill_ongoing_rewards(config_cache, db, level_rewards, response.data,
                                     character_id, mini_game,
                                     params->first, params->second, true, now);
            }
        }

        response.data["rewards"] = level_rewards;

        player_state_db::clear_current_mini_game(db, character_id, now);

        // Determine game phase for response
        if (end_result.all_levels_done) {
            if (state.game_phase == "initial_mission") {
                response.data["game_phase"] = "land_patent";
            } else if (state.game_phase == "baron_track") {
                response.data["game_phase"] = "baron_right";
            } else if (state.game_phase == "land_patent") {
                response.data["game_phase"] = "land_patent";
            } else {
                response.data["game_phase"] = state.game_phase;
            }
        } else {
            response.data["game_phase"] = state.game_phase;
        }

        std::optional<int> next_level;
        if (!end_result.all_levels_done) {
            auto maybe_next = player_state_db::get_next_incomplete_level(db, character_id, mini_game, expected_total_levels);
            if (maybe_next) {
                next_level = *maybe_next;
            }
        }
        response.data["next_level_id"] = next_level ? nlohmann::json(*next_level) : nlohmann::json(nullptr);

    } catch (const std::exception& e) {
        log_error("handleEndMiniGame", e.what());
        response.error = std::string("Failed to end mini-game: ") + e.what();
    }

    return response;
}

ApiResponse handleGetMiniGameConfig(GameConfigCache& config_cache, const json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (body.contains("mini_game") && body["mini_game"].is_string()) {
        std::string mini_game = body["mini_game"].get<std::string>();
        const auto& mini_games = config_cache.getMiniGames();

        if (mini_games.contains(mini_game)) {
            response.data[mini_game] = mini_games[mini_game];
            const auto ongoing_config = resolve_ongoing_config(config_cache, mini_game);
            if (!ongoing_config.isNull()) {
                response.data[mini_game]["ongoing"] = *ongoing_config;
                if (mini_game == "weeding") {
                    const auto options = load_weeding_board_options(config_cache);
                    if (!options.empty()) {
                        response.data[mini_game]["ongoing"]["board_options"] =
                            board_options_to_json(options);
                    }
                }
            }
        } else {
            response.error = "Unknown mini_game: " + mini_game;
            return response;
        }
    } else {
        response.data = config_cache.getMiniGames();
        const auto td_ongoing = resolve_ongoing_config(config_cache, "tower_defense");
        const auto wd_ongoing = resolve_ongoing_config(config_cache, "weeding");
        if (!td_ongoing.isNull() && response.data.contains("tower_defense")) {
            response.data["tower_defense"]["ongoing"] = *td_ongoing;
        }
        if (!wd_ongoing.isNull() && response.data.contains("weeding")) {
            response.data["weeding"]["ongoing"] = *wd_ongoing;
            const auto options = load_weeding_board_options(config_cache);
            if (!options.empty()) {
                response.data["weeding"]["ongoing"]["board_options"] =
                    board_options_to_json(options);
            }
        }
    }


    return response;
}

ApiResponse handleEstimateOngoingRewards(GameConfigCache& config_cache, const json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    if (!body.contains("mini_game") || !body["mini_game"].is_string()) {
        response.error = "mini_game required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    std::string mini_game = body["mini_game"].get<std::string>();

    const auto ongoing_config = resolve_ongoing_config(config_cache, mini_game);
    if (ongoing_config.isNull()) {
        response.error = "No ongoing config for mini_game: " + mini_game;
        return response;
    }

    int difficulty = body.value("difficulty", ongoing_config->value("default_difficulty", 1));
    int size = body.value("size", ongoing_config->value("default_size", 0));

    if (mini_game == "weeding") {
        const auto options = load_weeding_board_options(config_cache);
        if (options.empty()) {
            response.error = "No valid ongoing board sizes for this map";
            return response;
        }

        const int cols = body.value("grid_cols", 0);
        const int rows = body.value("grid_rows", 0);
        if (cols <= 0 || rows <= 0) {
            response.error = "grid_cols and grid_rows required for ongoing weeding";
            return response;
        }

        const auto option = find_weeding_board_option(options, cols, rows);
        if (!option.has_value()) {
            response.error = "Invalid board size for ongoing weeding";
            return response;
        }
        if (!ongoing_difficulty_allowed(*ongoing_config, difficulty)) {
            response.error = "Invalid difficulty for ongoing weeding";
            return response;
        }
        size = option->tile_count;
    }

    int base = ongoing_rewards::compute_base_reward_pence(*ongoing_config, difficulty, size);

    const auto& economy = config_cache.getEconomyConfig();
    const json reward_pools_cfg = economy.value("reward_pools", json::object());
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    auto& db = Database::getInstance().gameDB();
    auto pools = ongoing_rewards::effective_pool_state(db, character_id, reward_pools_cfg, now);

    // Determine the multiplier that would apply without consuming the pool
    double mult = 1.0;
    if (pools.full_pool <= 0 && pools.half_pool <= 0) {
        mult = reward_pools_cfg.value("quarter_multiplier", 0.25);
    } else if (pools.full_pool <= 0) {
        mult = reward_pools_cfg.value("half_multiplier", 0.5);
    }

    int reward = static_cast<int>(base * mult);
    if (mult < 1.0) {
        int min_reward = reward_pools_cfg.value("min_reward_pence", 1);
        if (reward < min_reward) reward = min_reward;
    }

    const json currency_cfg = economy.value("currency", json::object());
    response.data["silver_pence"] = reward;
    response.data["silver_formatted"] = ongoing_rewards::format_silver_pence(reward, currency_cfg);
    response.data["base_silver_pence"] = base;
    response.data["reward_multiplier"] = mult;
    response.data["pool"] = {
        {"full", pools.full_pool},
        {"half", pools.half_pool}
    };


    return response;
}

// Global TextManager instance, set during startup
TextManager* g_text_manager = nullptr;

static json normalize_ui_book_block(const json& raw_book) {
    if (!raw_book.is_object()) return json::object();
    json book = raw_book;
    for (const char* image_key : {"opened_image", "trigger_image"}) {
        if (!book.contains(image_key) || !book[image_key].is_string()) {
            continue;
        }
        std::string image = book[image_key].get<std::string>();
        if (image.empty()) continue;
        if (image.front() != '/') {
            book[image_key] = "/images/ui/" + image;
        }
    }
    return book;
}

ApiResponse handleGetUITextures(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;

    std::string component_id = json_helpers::json_string_or_empty(body, "component_id");
    if (component_id.empty()) {
        response.error = "component_id required";
        return response;
    }

    json textures = json::array();
    json button = json::object();
    json texture_slices = json::object();

    std::string texture_prefix;
    int padding_vertical_px = 60;
    int padding_horizontal_px = 60;

    try {
        std::ifstream f(g_config_dir + "/ui_textures.json");
        if (f.is_open()) {
            json cfg = json::parse(f, nullptr, true, true, true);
            if (cfg.contains(component_id) && cfg[component_id].is_object()) {
                if (cfg[component_id].contains("texture_prefix")
                    && cfg[component_id]["texture_prefix"].is_string()) {
                    texture_prefix = cfg[component_id]["texture_prefix"].get<std::string>();
                }
                if (cfg[component_id].contains("padding_vertical_px")
                    && cfg[component_id]["padding_vertical_px"].is_number_integer()) {
                    padding_vertical_px = cfg[component_id]["padding_vertical_px"].get<int>();
                }
                if (cfg[component_id].contains("padding_horizontal_px")
                    && cfg[component_id]["padding_horizontal_px"].is_number_integer()) {
                    padding_horizontal_px = cfg[component_id]["padding_horizontal_px"].get<int>();
                }
                if (cfg[component_id].contains("texture_slice_px")
                    && cfg[component_id]["texture_slice_px"].is_object()) {
                    texture_slices = cfg[component_id]["texture_slice_px"];
                }
                if (cfg[component_id].contains("button")
                    && cfg[component_id]["button"].is_object()) {
                    const json& button_cfg = cfg[component_id]["button"];
                    if (button_cfg.contains("image") && button_cfg["image"].is_string()) {
                        std::string image = button_cfg["image"].get<std::string>();
                        if (!image.empty()) {
                            if (image.front() != '/') {
                                image = "/images/ui/" + image;
                            }
                            button["image"] = image;
                        }
                    }
                    if (button_cfg.contains("image_slice_px")
                        && button_cfg["image_slice_px"].is_number_integer()) {
                        int slice = button_cfg["image_slice_px"].get<int>();
                        if (slice > 0) button["image_slice_px"] = slice;
                    }
                    if (button_cfg.contains("text_color")
                        && button_cfg["text_color"].is_string()) {
                        button["text_color"] = button_cfg["text_color"].get<std::string>();
                    }
                    if (button_cfg.contains("min_width_px")
                        && button_cfg["min_width_px"].is_number_integer()) {
                        int min_width = button_cfg["min_width_px"].get<int>();
                        if (min_width > 0) button["min_width_px"] = min_width;
                    }
                    if (button_cfg.contains("min_height_px")
                        && button_cfg["min_height_px"].is_number_integer()) {
                        int min_height = button_cfg["min_height_px"].get<int>();
                        if (min_height > 0) button["min_height_px"] = min_height;
                    }
                    if (button_cfg.contains("padding")
                        && button_cfg["padding"].is_string()) {
                        button["padding"] = button_cfg["padding"].get<std::string>();
                    }
                }
                if (component_id == "book") {
                    response.data["book"] = normalize_ui_book_block(cfg[component_id]);
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[handleGetUITextures] Failed to load ui_textures.json: " << e.what() << std::endl;
    }

    try {
        std::error_code ec;
        if (!texture_prefix.empty()) {
            for (const auto& entry : std::filesystem::directory_iterator(g_images_dir + "/ui", ec)) {
                if (!entry.is_regular_file()) continue;
                std::string filename = entry.path().filename().string();
                if (filename.rfind(texture_prefix, 0) != 0) continue;

                auto dims = get_image_dimensions(entry.path().string());
                if (dims.width <= 0 || dims.height <= 0) continue;

                json tex;
                tex["url"] = "/images/ui/" + filename;
                tex["width"] = dims.width;
                tex["height"] = dims.height;
                if (texture_slices.contains(filename) && texture_slices[filename].is_object()) {
                    const json& slice = texture_slices[filename];
                    if (slice.contains("vertical") && slice["vertical"].is_number_integer()) {
                        int vertical = slice["vertical"].get<int>();
                        if (vertical > 0) tex["slice_vertical_px"] = vertical;
                    }
                    if (slice.contains("horizontal") && slice["horizontal"].is_number_integer()) {
                        int horizontal = slice["horizontal"].get<int>();
                        if (horizontal > 0) tex["slice_horizontal_px"] = horizontal;
                    }
                }
                textures.push_back(tex);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[handleGetUITextures] Failed to scan images/ui: " << e.what() << std::endl;
    }

    std::sort(textures.begin(), textures.end(), [](const json& a, const json& b) {
        return a["height"].get<int>() < b["height"].get<int>();
    });

    response.data["textures"] = textures;
    response.data["padding_vertical_px"] = padding_vertical_px;
    response.data["padding_horizontal_px"] = padding_horizontal_px;
    if (!button.empty()) {
        response.data["button"] = button;
    }


    return response;
}

ApiResponse handleGetTexts(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;

    if (!g_text_manager) {
        response.error = "Text system not initialized";
        return response;
    }

    std::string language = body.value("language", "en");

    if (!body.contains("text_ids") || !body["text_ids"].is_array()) {
        response.error = "text_ids array required";
        return response;
    }
    if (body["text_ids"].size() > 500) {
        response.error = "too_many_text_ids";
        return response;
    }

    json texts = json::object();

    for (const auto& id_val : body["text_ids"]) {
        if (!id_val.is_string()) continue;
        std::string text_id = id_val.get<std::string>();
        std::string raw = g_text_manager->get_text(language, text_id);
        // Public endpoint: no character context, so gender tokens resolve to the
        // male default form (TextManager::substitute_gender with no sex).
        texts[text_id] = TextManager::substitute_gender(raw, std::nullopt);
    }

    response.data["texts"] = texts;


    return response;
}

ApiResponse handleGetCharacterTexts(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!g_text_manager) {
        response.error = "Text system not initialized";
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    std::string language = body.value("language", "en");

    if (!body.contains("text_ids") || !body["text_ids"].is_array()) {
        response.error = "text_ids array required";
        return response;
    }
    if (body["text_ids"].size() > 500) {
        response.error = "too_many_text_ids";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    auto& db = Database::getInstance().gameDB();

    int owner_id = 0;
    db << "SELECT user_id FROM characters WHERE id = ?;"
       << character_id
       >> [&](int uid) { owner_id = uid; };

    if (owner_id == 0) {
        response.error = "Character not found";
        return response;
    }

    int user_id = 0;
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);"
       << *username
       >> [&](int id) { user_id = id; };

    if (owner_id != user_id) {
        response.error = "Character does not belong to this user";
        return response;
    }

    auto identity = visibility::load_character_identity(character_id);
    if (!identity) {
        response.error = "Character not found";
        return response;
    }
    const visibility::viewer_context viewer = visibility::load_viewer_context(*username);
    json projected_identity = visibility::project_character_identity(viewer, *identity);
    const std::string display_name =
        projected_identity.value("display_name", identity->safe_display_name);
    std::optional<std::string> sex;
    if (!identity->sex.empty()) sex = identity->sex;

    // Honor name chosen when the character started their own baron track. A
    // minor always receives the safe barony name.
    std::optional<std::string> honor_name;
    std::string safe_barony_name_id;
    std::string custom_honor_name;
    db << "SELECT COALESCE(safe_barony_name_id, ''), COALESCE(honor_name, '') "
          "FROM player_game_state WHERE character_id = ?;"
       << character_id
       >> [&](std::string safe_id, std::string custom_name) {
              safe_barony_name_id = std::move(safe_id);
              custom_honor_name = std::move(custom_name);
          };
    const std::string safe_honor =
        visibility::safe_label(config_cache, visibility::safe_catalog_kind::barony_name,
                               safe_barony_name_id);
    if (!viewer.is_adult) {
        if (!safe_honor.empty()) honor_name = safe_honor;
    } else if (!custom_honor_name.empty()) {
        honor_name = custom_honor_name;
    } else if (!safe_honor.empty()) {
        honor_name = safe_honor;
    }

    json texts = json::object();

    for (const auto& id_val : body["text_ids"]) {
        if (!id_val.is_string()) continue;
        std::string text_id = id_val.get<std::string>();
        std::string raw = g_text_manager->get_text(language, text_id);
        std::string substituted = TextManager::substitute_gender(raw, sex);
        if (!display_name.empty()) {
            // Character name is substituted server-side — the client never sends it.
            std::string token = "{character_name}";
            std::size_t pos = 0;
            while ((pos = substituted.find(token, pos)) != std::string::npos) {
                substituted.replace(pos, token.length(), display_name);
                pos += display_name.length();
            }
        }
        if (honor_name) {
            // The aspiring barony's honor name is substituted server-side as well.
            std::string token = "{honor_name}";
            std::size_t pos = 0;
            while ((pos = substituted.find(token, pos)) != std::string::npos) {
                substituted.replace(pos, token.length(), *honor_name);
                pos += honor_name->length();
            }
        }
        texts[text_id] = substituted;
    }

    response.data["texts"] = texts;


    return response;
}

ApiResponse handleGetSafeContent(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    (void)body;
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    const bool adult = visibility::load_viewer_context(*username).is_adult;
    auto filter_catalog = [&](visibility::safe_catalog_kind kind) {
        json out = json::array();
        for (const auto& entry : visibility::safe_catalog(config_cache, kind)) {
            if (!adult && (kind == visibility::safe_catalog_kind::reaction ||
                           kind == visibility::safe_catalog_kind::gif) &&
                !entry.value("minor_safe", false)) {
                continue;
            }
            out.push_back(entry);
        }
        return out;
    };
    response.data["is_adult"] = adult;
    response.data["messages"] = filter_catalog(visibility::safe_catalog_kind::message);
    response.data["barony_names"] = filter_catalog(visibility::safe_catalog_kind::barony_name);
    response.data["barony_tags"] = filter_catalog(visibility::safe_catalog_kind::barony_tag);
    response.data["reactions"] = filter_catalog(visibility::safe_catalog_kind::reaction);
    response.data["gifs"] = filter_catalog(visibility::safe_catalog_kind::gif);
    response.data["ban_reasons"] = filter_catalog(visibility::safe_catalog_kind::ban_reason);
    return response;
}

ApiResponse handleAdminSetAdultStatus(GameConfigCache& config_cache, const json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client)
{
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    const visibility::viewer_context admin = visibility::load_viewer_context(*username);
    if (!chat::ChatService::instance().is_admin(admin.account_id)) {
        response.error = "not_admin";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    int64_t account_id = body.value("account_id", static_cast<int64_t>(0));
    if (account_id == 0 && body.contains("target_username") &&
        body["target_username"].is_string()) {
        const std::string target = body["target_username"].get<std::string>();
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << target
           >> [&](int64_t id) { account_id = id; };
    }
    if (account_id == 0) {
        response.error = "account_id or target_username required";
        return response;
    }
    if (!body.contains("adult") || !body["adult"].is_boolean()) {
        response.error = "adult boolean required";
        return response;
    }
    const bool adult = body["adult"].get<bool>();
    const std::string method = body.value("method", std::string("customer_service"));
    const std::string reason = json_helpers::json_string_or_empty(body, "reason");
    visibility::admin_set_account_adult_status(config_cache, account_id, adult, admin.account_id,
                                                method, reason);
    response.data["account_id"] = account_id;
    response.data["adult"] = adult;
    response.data["method"] = method;
    return response;
}

ApiResponse handleAdminGetDeletedMessages(GameConfigCache& config_cache, const json& body,
                                          const std::optional<std::string>& username,
                                          const ClientInfo& client)
{
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    const visibility::viewer_context admin = visibility::load_viewer_context(*username);
    if (!chat::ChatService::instance().is_admin(admin.account_id)) {
        response.error = "not_admin";
        return response;
    }
    const int64_t limit = body.value("limit", static_cast<int64_t>(100));
    response.data["messages"] =
        visibility::list_deleted_messages(config_cache, admin, limit);
    return response;
}

ApiResponse handleSetBaronyAcceptsMinors(GameConfigCache& config_cache, const json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client)
{
    (void)config_cache;
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("barony_id") || !body["barony_id"].is_number_integer()) {
        response.error = "barony_id required";
        return response;
    }
    if (!body.contains("accepts_minors") || !body["accepts_minors"].is_boolean()) {
        response.error = "accepts_minors boolean required";
        return response;
    }
    const int64_t barony_id = body["barony_id"].get<int64_t>();
    const bool accepts = body["accepts_minors"].get<bool>();
    const visibility::viewer_context viewer = visibility::load_viewer_context(*username);
    auto& db = Database::getInstance().gameDB();
    int64_t owner_character_id = 0;
    db << "SELECT owner_character_id FROM baronies WHERE id = ? AND defunct_at = 0;"
       << barony_id >> [&](int64_t id) { owner_character_id = id; };
    if (owner_character_id == 0) {
        response.error = "barony not found";
        return response;
    }
    bool authorised = chat::ChatService::instance().is_admin(viewer.account_id);
    if (!authorised) {
        int64_t owned_by_viewer = 0;
        db << "SELECT id FROM characters WHERE id = ? AND user_id = ?;"
           << owner_character_id << viewer.account_id
           >> [&](int64_t id) { owned_by_viewer = id; };
        authorised = owned_by_viewer != 0;
    }
    if (!authorised) {
        response.error = "not_barony_owner";
        return response;
    }
    if (!accepts) {
        int minor_members = 0;
        std::vector<int64_t> members;
        db << "SELECT character_id FROM barony_members WHERE barony_id = ?;" << barony_id
           >> [&](int64_t id) { members.push_back(id); };
        for (int64_t member : members) {
            if (!visibility::character_is_adult(member)) minor_members++;
        }
        if (minor_members > 0) {
            response.error = "barony_has_minor_members";
            return response;
        }
    }
    db << "UPDATE baronies SET accepts_minors = ? WHERE id = ?;"
       << (accepts ? 1 : 0) << barony_id;
    response.data["barony_id"] = barony_id;
    response.data["accepts_minors"] = accepts;
    return response;
}


ApiResponse handleAdminSetBaronyIdentity(GameConfigCache& config_cache, const json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client)
{
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    const visibility::viewer_context admin = visibility::load_viewer_context(*username);
    if (!chat::ChatService::instance().is_admin(admin.account_id)) {
        response.error = "not_admin";
        return response;
    }
    const int64_t barony_id = body.value("barony_id", static_cast<int64_t>(0));
    const std::string safe_name_id = json_helpers::json_string_or_empty(body, "safe_name_id");
    if (barony_id <= 0 || safe_name_id.empty() ||
        !visibility::is_valid_safe_id(config_cache, visibility::safe_catalog_kind::barony_name,
                                      safe_name_id)) {
        response.error = "barony_id and valid safe_name_id required";
        return response;
    }
    std::vector<std::string> tags;
    if (body.contains("safe_tag_ids") && body["safe_tag_ids"].is_array()) {
        for (const auto& tag : body["safe_tag_ids"]) {
            if (!tag.is_string()) continue;
            const std::string id = tag.get<std::string>();
            if (!visibility::is_valid_safe_id(config_cache,
                                              visibility::safe_catalog_kind::barony_tag, id)) {
                response.error = "invalid_safe_barony_tag";
                return response;
            }
            tags.push_back(id);
        }
    }
    const std::string safe_label =
        visibility::safe_label(config_cache, visibility::safe_catalog_kind::barony_name,
                               safe_name_id);
    const std::string custom_name = json_helpers::json_string_or_empty(body, "name");
    const std::string name = custom_name.empty() ? safe_label : custom_name;
    if (name.empty()) {
        response.error = "name required";
        return response;
    }
    const std::string description = json_helpers::json_string_or_empty(body, "description");
    auto& db = Database::getInstance().gameDB();
    int exists = 0;
    db << "SELECT COUNT(*) FROM baronies WHERE id = ?;" << barony_id
       >> [&](int count) { exists = count; };
    if (exists == 0) {
        response.error = "barony not found";
        return response;
    }
    json tag_json = tags;
    db << "UPDATE baronies SET safe_name_id = ?, safe_tag_ids = ?, name = ?, description = ? "
          "WHERE id = ?;"
       << safe_name_id << tag_json.dump() << name << description << barony_id;
    response.data["barony_id"] = barony_id;
    response.data["safe_name_id"] = safe_name_id;
    response.data["safe_tag_ids"] = tags;
    response.data["name"] = name;
    return response;
}

ApiResponse handleSetCharacterArchetype(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    std::string archetype = json_helpers::json_string_or_empty(body, "archetype");
    if (!is_valid_intro_archetype(archetype)) {
        response.error = "archetype must be 'wolf_warden' or 'assarter'";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    auto& db = Database::getInstance().gameDB();

    // Verify the character belongs to the authenticated user
    int owner_id = 0;
    db << "SELECT user_id FROM characters WHERE id = ?;"
       << character_id
       >> [&](int uid) { owner_id = uid; };

    if (owner_id == 0) {
        response.error = "Character not found";
        return response;
    }

    int user_id = 0;
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);"
       << *username
       >> [&](int id) { user_id = id; };

    if (owner_id != user_id) {
        response.error = "Character does not belong to this user";
        return response;
    }

    std::optional<std::string> existing_archetype;
    db << "SELECT archetype FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::optional<std::string> value) {
              existing_archetype = std::move(value);
          };
    if (existing_archetype.has_value()) {
        response.error = "archetype_already_set";
        return response;
    }

    db << "UPDATE characters SET archetype = ? WHERE id = ? AND archetype IS NULL;"
       << archetype << character_id;

    // Return updated character data
    std::string display_name, safe_display_name;
    int level;
    std::unique_ptr<std::string> sex;
    db << "SELECT display_name, safe_display_name, level, sex FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::string dn, std::string sdn, int l, std::unique_ptr<std::string> s) {
              display_name = dn;
              safe_display_name = sdn;
              level = l;
              sex = std::move(s);
          };

    response.data["id"] = character_id;
    response.data["display_name"] = display_name;
    response.data["safe_display_name"] = safe_display_name;
    response.data["level"] = level;
    response.data["archetype"] = archetype;
    if (sex) {
        response.data["sex"] = *sex;
    } else {
        response.data["sex"] = nullptr;
    }


    return response;
}

ApiResponse handleSwitchInitialCampaign(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    const std::string target_archetype = json_helpers::json_string_or_empty(body, "archetype");
    if (!is_valid_intro_archetype(target_archetype)) {
        response.error = "archetype must be 'wolf_warden' or 'assarter'";
        return response;
    }

    const int character_id = body["character_id"].get<int>();
    auto& db = Database::getInstance().gameDB();

    std::string ownership_error;
    if (!character_owned_by(db, username, character_id, ownership_error)) {
        response.error = ownership_error;
        return response;
    }

    try {
        GameLogic::Validation::TransactionGuard transaction(db);

        std::optional<std::string> current_archetype;
        db << "SELECT archetype FROM characters WHERE id = ? FOR UPDATE;"
           << character_id
           >> [&](std::optional<std::string> value) {
                  current_archetype = std::move(value);
              };

        if (!current_archetype.has_value()) {
            response.error = "select_archetype_first";
            return response;
        }

        const auto now = std::chrono::system_clock::to_time_t(
            std::chrono::system_clock::now());
        const auto settings = progression::parse_intro_campaign_switch(
            config_cache.getProgression());
        const int switch_count = progression::get_counter(
            db, character_id, progression::k_campaign_switch_counter);

        if (*current_archetype == target_archetype) {
            response.data["id"] = character_id;
            response.data["archetype"] = *current_archetype;
            response.data["switched"] = false;
            response.data["mode"] = settings.mode;
            response.data["progress_reset"] = false;
            response.data["deleted_progress"] = 0;
            response.data["discarded_sessions"] = 0;
            response.data["switch_count"] = switch_count;
            transaction.commit();
            return response;
        }

        auto state = player_state_db::get_player_game_state(db, character_id);
        if (state.game_phase != "initial_mission") {
            response.error = "not_initial_mission";
            return response;
        }

        if (!settings.repeatable && switch_count > 0) {
            response.error = "switch_already_used";
            return response;
        }

        const auto source_mini_game =
            progression::mini_game_for_archetype(*current_archetype);
        if (settings.mode == "abandon" && !source_mini_game.has_value()) {
            response.error = "switch_failed";
            return response;
        }

        const int discarded_sessions =
            player_state_db::abandon_active_sessions(db, character_id, now);
        player_state_db::clear_current_mini_game(db, character_id, now);

        int deleted_progress = 0;
        if (settings.mode == "abandon" && source_mini_game.has_value()) {
            deleted_progress = player_state_db::delete_mini_game_progress(
                db, character_id, *source_mini_game);
        }

        db << "UPDATE characters SET archetype = ? WHERE id = ?;"
           << target_archetype << character_id;
        progression::increment_counter(
            db, character_id, progression::k_campaign_switch_counter, 1, now);

        transaction.commit();

        response.data["id"] = character_id;
        response.data["archetype"] = target_archetype;
        response.data["switched"] = true;
        response.data["mode"] = settings.mode;
        response.data["progress_reset"] = settings.mode == "abandon";
        response.data["deleted_progress"] = deleted_progress;
        response.data["discarded_sessions"] = discarded_sessions;
        response.data["switch_count"] = switch_count + 1;
        return response;
    } catch (const std::exception& e) {
        std::cerr << "[switchInitialCampaign] " << e.what() << std::endl;
        response.error = "switch_failed";
        return response;
    }
}

ApiResponse handleSetFiefdomImport(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    const auto fiefdom_id_opt = json_helpers::try_json_field<int>(body, "fiefdom_id");
    const auto resource_opt = json_helpers::try_json_field<std::string>(body, "resource");
    const auto auto_import_opt = json_helpers::try_json_field<bool>(body, "auto_import");
    if (!fiefdom_id_opt || !resource_opt || !auto_import_opt) {
        response.error = "fiefdom_id, resource, and auto_import required";
        return response;
    }

    const int fiefdom_id = *fiefdom_id_opt;
    const std::string& resource = *resource_opt;
    const bool auto_import = *auto_import_opt;

    try {
        auto& db = Database::getInstance().gameDB();

        int owner_character = 0;
        db << "SELECT owner_id FROM fiefdoms WHERE id = ?;" << fiefdom_id
           >> [&](int id) { owner_character = id; };
        std::string ownership_error;
        if (owner_character == 0 ||
            !character_owned_by(db, username, owner_character, ownership_error)) {
            response.error = "Fiefdom does not belong to this user";
            return response;
        }

        // Read current import_settings
        std::string import_str;
        db << "SELECT import_settings FROM fiefdoms WHERE id = ?;" << fiefdom_id
           >> [&](std::string s) { import_str = s; };

        if (import_str.empty()) {
            import_str = "{\"grain\":true,\"wood\":true,\"steel\":true,"
                         "\"bronze\":true,\"stone\":true,\"leather\":true,\"mana\":true,"
                         "\"charcoal\":true,\"iron\":true,\"ironwork\":true}";
        }

        auto settings = json_helpers::parse_json_object_or_empty(import_str);
        settings[resource] = auto_import;

        db << "UPDATE fiefdoms SET import_settings = ? WHERE id = ?;"
           << settings.dump() << fiefdom_id;

        response.data["import_settings"] = settings;
    } catch (const std::exception& e) {
        response.error = std::string("Failed to update import settings: ") + e.what();
    }

    return response;
}

ApiResponse handleSetFiefdomReserve(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    const auto fiefdom_id_opt = json_helpers::try_json_field<int>(body, "fiefdom_id");
    const auto resource_opt = json_helpers::try_json_field<std::string>(body, "resource");
    const auto reserve_opt = json_helpers::try_json_field<double>(body, "reserve");
    if (!fiefdom_id_opt || !resource_opt || !reserve_opt) {
        response.error = "fiefdom_id, resource, and reserve required";
        return response;
    }

    const int fiefdom_id = *fiefdom_id_opt;
    const std::string& resource = *resource_opt;
    double reserve = *reserve_opt;
    if (reserve < 0) reserve = 0;

    try {
        auto& db = Database::getInstance().gameDB();

        int owner_character = 0;
        db << "SELECT owner_id FROM fiefdoms WHERE id = ?;" << fiefdom_id
           >> [&](int id) { owner_character = id; };
        std::string ownership_error;
        if (owner_character == 0 ||
            !character_owned_by(db, username, owner_character, ownership_error)) {
            response.error = "Fiefdom does not belong to this user";
            return response;
        }

        std::string reserves_str;
        db << "SELECT reserves FROM fiefdoms WHERE id = ?;" << fiefdom_id
           >> [&](std::string s) { reserves_str = s; };

        auto settings = json_helpers::parse_json_object_or_empty(reserves_str);
        settings[resource] = reserve;

        db << "UPDATE fiefdoms SET reserves = ? WHERE id = ?;"
           << settings.dump() << fiefdom_id;

        response.data["reserves"] = settings;
    } catch (const std::exception& e) {
        response.error = std::string("Failed to update reserves: ") + e.what();
    }

    return response;
}

ApiResponse handleSetBuildingOutputRate(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("building_id") || !body["building_id"].is_number_integer()) {
        response.error = "building_id required";
        return response;
    }
    if (!body.contains("output") || !body["output"].is_string()) {
        response.error = "output required";
        return response;
    }
    if (!body.contains("rate") || !body["rate"].is_number()) {
        response.error = "rate required";
        return response;
    }

    int building_id = body["building_id"].get<int>();
    std::string output = body["output"].get<std::string>();
    double rate = body["rate"].get<double>();
    if (rate < 0.0) rate = 0.0;
    if (rate > 1.0) rate = 1.0;

    try {
        auto& db = Database::getInstance().gameDB();

        // Load the building + its fiefdom and verify ownership (user owns the
        // character that owns the fiefdom).
        int fiefdom_id = 0;
        std::string building_name;
        int building_level = 0;
        db << "SELECT fiefdom_id, name, level FROM fiefdom_buildings WHERE id = ?;" << building_id
           >> [&](int fid, std::string bname, int blevel) {
                fiefdom_id = fid;
                building_name = bname;
                building_level = blevel;
            };
        if (fiefdom_id == 0) {
            response.error = "Building not found";
            return response;
        }

        int owner_character = 0;
        db << "SELECT owner_id FROM fiefdoms WHERE id = ?;" << fiefdom_id
           >> [&](int oid) { owner_character = oid; };
        int owner_user = 0;
        db << "SELECT user_id FROM characters WHERE id = ?;" << owner_character
           >> [&](int uid) { owner_user = uid; };
        int user_id = 0;
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username
           >> [&](int id) { user_id = id; };
        if (owner_user != user_id) {
            response.error = "Character does not belong to this user";
            return response;
        }

        // Validate the output against the building type config and level-gating.
        auto building_types = config_cache.getFiefdomBuildingTypes();
        json bld_cfg;
        for (const auto& type_obj : *building_types) {
            if (type_obj.contains(building_name)) { bld_cfg = type_obj[building_name]; break; }
        }
        if (bld_cfg.is_null()) {
            response.error = "Unknown building type";
            return response;
        }

        bool output_found = false;
        int min_level = 1;
        // The `outputs` array is the canonical production schema (config lint
        // enforces it); every production building defines one.
        if (bld_cfg.contains("outputs") && bld_cfg["outputs"].is_array()) {
            for (const auto& out : bld_cfg["outputs"]) {
                if (out.is_object() && out.value("resource", "") == output) {
                    output_found = true;
                    min_level = out.value("min_level", 1);
                    break;
                }
            }
        }
        if (!output_found) {
            response.error = "That building does not produce " + output;
            return response;
        }
        if (building_level < min_level) {
            response.error = "That output is not unlocked until level " + std::to_string(min_level);
            return response;
        }

        // Persist the rate into the building's output_rates JSON.
        std::string rates_str;
        db << "SELECT output_rates FROM fiefdom_buildings WHERE id = ?;" << building_id
           >> [&](std::string s) { rates_str = s; };
        auto rates = json_helpers::parse_json_object_or_empty(rates_str);
        rates[output] = rate;

        db << "UPDATE fiefdom_buildings SET output_rates = ? WHERE id = ?;"
           << rates.dump() << building_id;

        response.data["output_rates"] = rates;
    } catch (const std::exception& e) {
        log_error("handleSetBuildingOutputRate", e.what());
        response.error = std::string("Failed to set building output rate: ") + e.what();
    }

    return response;
}

ApiResponse handleSetCharacterSex(GameConfigCache& config_cache, const json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    std::string sex = json_helpers::json_string_or_empty(body, "sex");
    if (sex != "male" && sex != "female") {
        response.error = "sex must be 'male' or 'female'";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    auto& db = Database::getInstance().gameDB();

    int owner_id = 0;
    db << "SELECT user_id FROM characters WHERE id = ?;"
       << character_id
       >> [&](int uid) { owner_id = uid; };

    if (owner_id == 0) {
        response.error = "Character not found";
        return response;
    }

    int user_id = 0;
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);"
       << *username
       >> [&](int id) { user_id = id; };

    if (owner_id != user_id) {
        response.error = "Character does not belong to this user";
        return response;
    }

    db << "UPDATE characters SET sex = ? WHERE id = ?;"
       << sex << character_id;

    std::string display_name, safe_display_name;
    int level;
    std::unique_ptr<std::string> archetype;
    db << "SELECT display_name, safe_display_name, level, archetype FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::string dn, std::string sdn, int l, std::unique_ptr<std::string> a) {
             display_name = dn;
             safe_display_name = sdn;
             level = l;
             archetype = std::move(a);
         };

    response.data["id"] = character_id;
    response.data["display_name"] = display_name;
    response.data["safe_display_name"] = safe_display_name;
    response.data["level"] = level;
    if (archetype) {
        response.data["archetype"] = *archetype;
    } else {
        response.data["archetype"] = nullptr;
    }
    response.data["sex"] = sex;


    return response;
}

// ── PFP (player representative image) ─────────────────────────────────────
//
// Variety/identity only (no gameplay effect). Custom uploads are 18+ only,
// stored OUTSIDE the static image tree, and served solely by the age-gated
// /api/avatar/<character_id> route. Any avatar change is rate-limited per
// character; the first (creation) pick is exempt because avatar_changed_at
// starts at 0. Moderation of custom uploads is a documented TODO.

namespace {

constexpr int64_t kAvatarCooldownSeconds = 24 * 60 * 60;

// An upload request body is base64 JSON; keep the total parsed body bounded so
// an unauthenticated client cannot force unbounded allocation before validation.
constexpr size_t kMaxApiRequestBodyBytes = 2 * 1024 * 1024;

// True while the character is inside the avatar-change cooldown. Fills
// `remaining_seconds` when blocked.
bool avatar_cooldown_active(sqlite::database& db, int64_t character_id, int64_t now,
                            int64_t& remaining_seconds) {
    int64_t changed_at = 0;
    db << "SELECT avatar_changed_at FROM characters WHERE id = ?;"
       << character_id >> [&](int64_t t) { changed_at = t; };
    if (changed_at <= 0) return false;
    const int64_t elapsed = now - changed_at;
    if (elapsed < kAvatarCooldownSeconds) {
        remaining_seconds = kAvatarCooldownSeconds - elapsed;
        return true;
    }
    return false;
}

std::string avatar_cooldown_message(int64_t remaining_seconds) {
    const int64_t hours = (remaining_seconds + 3599) / 3600;
    return "You may only change your portrait once every 24 hours (" +
           std::to_string(hours) + "h remaining).";
}

struct avatar_runtime {
    avatar_store& store;
    avatar_upload_manager& uploads;
    thread_pool& maintenance_pool;
    cloudflare_purge_config purge;
};

struct avatar_upload_context {
    int character_id = 0;
    int64_t started_changed_at = 0;
    std::string old_key;
    avatar_storage_kind old_storage = avatar_storage_kind::local;
    std::string old_public_url;
    uWS::HttpResponse<false>* res = nullptr;
    uWS::Loop* loop = nullptr;
    std::shared_ptr<std::atomic<bool>> aborted;
};

void queue_avatar_cleanup(thread_pool& maintenance_pool,
                          avatar_store& store,
                          const cloudflare_purge_config& purge,
                          avatar_storage_kind kind,
                          const std::string& key,
                          const std::string& public_url) {
    if (key.empty()) return;
    const bool posted = maintenance_pool.post([&store, purge, kind, key, public_url]() {
        std::string error;
        if (!store.remove(kind, key, error)) {
            std::cerr << "avatar cleanup failed for " << key << ": " << error << std::endl;
        }
        if (kind == avatar_storage_kind::r2 && purge.configured() && !public_url.empty()) {
            std::string purge_error;
            if (!cloudflare_purge_urls(purge, {public_url}, purge_error)) {
                std::cerr << "avatar purge failed for " << public_url << ": "
                          << purge_error << std::endl;
            }
        }
    });
    if (!posted) {
        std::cerr << "avatar cleanup queue is full; leaving " << key << std::endl;
    }
}

void complete_avatar_upload(avatar_upload_context context,
                            avatar_upload_result result,
                            avatar_upload_manager& uploads,
                            avatar_store& store,
                            thread_pool& maintenance_pool,
                            const cloudflare_purge_config& purge) {
    uploads.finish(context.character_id);

    auto respond = [&context](const ApiResponse& response) {
        if (context.aborted && context.aborted->load(std::memory_order_relaxed)) return;
        if (context.res != nullptr) context.res->end(response.toJson().dump());
    };

    if (!result.ok) {
        ApiResponse response;
        response.error = result.error.empty() ? "avatar_upload_failed" : result.error;
        respond(response);
        return;
    }

    const bool same_storage_and_key =
        result.key == context.old_key && store.active_kind() == context.old_storage;

    // Banned avatar hashes are an exact-match speed bump: byte-identical
    // re-uploads never reach storage/DB even if the ban was applied after the
    // bytes were fetched. Checked on the loop thread (staff.db connection).
    if (staff::StaffStore::instance().is_hash_banned(result.sha256)) {
        if (!same_storage_and_key) {
            queue_avatar_cleanup(maintenance_pool, store, purge,
                                 store.active_kind(), result.key, result.public_url);
        }
        ApiResponse response;
        response.error = "avatar_hash_banned";
        respond(response);
        return;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        bool avatar_locked = false;
        int64_t changed_at = 0;
        db << "SELECT avatar_locked, avatar_changed_at FROM characters WHERE id = ?;"
           << context.character_id
           >> [&](int locked, int64_t changed) {
                  avatar_locked = locked != 0;
                  changed_at = changed;
              };
        if (avatar_locked || changed_at != context.started_changed_at) {
            if (!same_storage_and_key) {
                queue_avatar_cleanup(maintenance_pool, store, purge,
                                     store.active_kind(), result.key, result.public_url);
            }
            ApiResponse response;
            response.error = avatar_locked ? "avatar_locked" : "avatar_upload_conflict";
            respond(response);
            return;
        }

        const int64_t now =
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        const std::string storage_name = avatar_storage_kind_name(store.active_kind());
        db << "UPDATE characters SET avatar_storage = ?, avatar_custom_id = ?, "
              "avatar_changed_at = ? WHERE id = ?;"
           << storage_name << result.key << now << context.character_id;

        if (!context.old_key.empty() && !same_storage_and_key) {
            queue_avatar_cleanup(maintenance_pool, store, purge, context.old_storage,
                                 context.old_key, context.old_public_url);
        }

        std::string avatar_url = store.public_url(store.active_kind(), result.key);
        if (avatar_url.empty()) {
            avatar_url = "/api/avatar/" + result.key;
        }
        ApiResponse response;
        response.data["avatar_custom_id"] = result.key;
        response.data["avatar_storage"] = storage_name;
        response.data["avatar_changed_at"] = now;
        response.data["avatar_url"] = avatar_url;
        respond(response);
    } catch (const std::exception& e) {
        log_error("complete_avatar_upload", e.what());
        if (!same_storage_and_key) {
            queue_avatar_cleanup(maintenance_pool, store, purge,
                                 store.active_kind(), result.key, result.public_url);
        }
        ApiResponse response;
        response.error = "avatar_upload_failed";
        respond(response);
    }
}

} // namespace

// Lists the safe avatar pool (id + served URL) and the viewer's adult flag, so
// the client can render the creation picker. The pool is shuffled per user
// (seeded from the username) so the same portraits are not always first.
ApiResponse handleGetAvatarPool(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    (void)config_cache; (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    // The client requests the character's own gender pool; default to male when
    // absent/invalid (the safe art is public either way). The write path still
    // validates against the character's stored sex, never the request's gender.
    std::string gender = lower_ascii(body.value("gender", "male"));
    if (gender != "female") gender = "male";
    json safe = json::array();
    for (const auto& id : AvatarPool::getInstance().safe_avatars(gender)) {
        safe.push_back({{"id", id}, {"url", AvatarPool::safe_avatar_url(id)}});
    }
    // Randomize the display order so the same avatars are not always first, but
    // seed from the user so a given player sees a stable order across reloads.
    // The canonical pool (AvatarPool::safe_avatars) stays sorted for validation.
    std::mt19937 shuffle_rng(stable_string_seed(*username));
    std::shuffle(safe.begin(), safe.end(), shuffle_rng);
    response.data["safe"] = safe;
    response.data["adult"] = user_is_adult(username);
    return response;
}

// Returns the decorative portrait-frame geometry (game/config/portrait_frames.json):
// for each variant, the frame image plus the rectangle (in source-image pixels)
// the portrait image is mapped into. The client overlays the frame on top, so
// the rectangle is the portrait's draw box, not a mask.
ApiResponse handleGetPortraitFrames(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    (void)body; (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    response.data = config_cache.getPortraitFrames();
    return response;
}

// Sets the character's safe-pool avatar. Rate-limited (24 h) except for the
// very first pick, which is the creation flow.
ApiResponse handleSetCharacterAvatar(GameConfigCache& config_cache, const json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client)
{
    (void)config_cache; (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!character_owned_by(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string safe_id = json_helpers::json_string_or_empty(body, "safe_id");
    if (safe_id.empty()) {
        response.error = "safe_id required";
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    // The safe pool is gender-split; validate against the character's own pool.
    // The character's stored sex is authoritative — never the request's gender.
    std::string gender = "male";
    db << "SELECT sex FROM characters WHERE id = ?;" << character_id
       >> [&](std::unique_ptr<std::string> sex) {
              if (sex && *sex == "female") gender = "female";
          };
    if (!AvatarPool::getInstance().has_safe_avatar(gender, safe_id)) {
        response.error = "Unknown avatar.";
        return response;
    }

    // Admin identity lock: a locked avatar may only be changed by an admin.
    bool avatar_locked = false;
    db << "SELECT avatar_locked FROM characters WHERE id = ?;" << character_id
       >> [&](int v) { avatar_locked = v; };
    if (avatar_locked) {
        response.error = "avatar_locked";
        return response;
    }
    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    int64_t remaining = 0;
    if (avatar_cooldown_active(db, character_id, now, remaining)) {
        response.error = avatar_cooldown_message(remaining);
        return response;
    }

    // Record the prior safe avatar so an admin can force a revert later.
    std::string prior_avatar;
    db << "SELECT COALESCE(avatar_safe_id, '') FROM characters WHERE id = ?;" << character_id
       >> prior_avatar;
    db << "INSERT INTO character_identity_history (character_id, kind, value, changed_at) "
          "VALUES (?, 'avatar', ?, ?);"
       << character_id << prior_avatar << now;

    db << "UPDATE characters SET avatar_safe_id = ?, avatar_changed_at = ? WHERE id = ?;"
       << safe_id << now << character_id;
    response.data["avatar_safe_id"] = safe_id;
    response.data["avatar_changed_at"] = now;
    response.data["avatar_url"] = resolve_avatar_url(character_id, user_is_adult(username));
    return response;
}

// Uploads a custom PFP (18+ only). Validation and the storage write run on the
// bounded avatar pool; the completion is marshalled back to the uWS loop before
// touching the response or SQLite. The client is expected to pre-scale to
// 256x256; the server still enforces the format, a 1 MB size cap, magic bytes,
// and a dimension cap. TODO: moderation — there is no content review yet, so
// this is intentionally adult-gated only.
void handle_upload_character_avatar_async(
    const json& body,
    const std::optional<std::string>& username,
    uWS::HttpResponse<false>* res,
    const std::shared_ptr<std::atomic<bool>>& aborted,
    avatar_runtime& runtime) {
    auto respond_now = [res, aborted](const ApiResponse& response) {
        if (aborted && aborted->load(std::memory_order_relaxed)) return;
        if (res != nullptr) res->end(response.toJson().dump());
    };

    if (!username) {
        ApiResponse response;
        response.needs_auth = true;
        respond_now(response);
        return;
    }
    if (!user_is_adult(username)) {
        ApiResponse response;
        response.error = "adult_required";
        respond_now(response);
        return;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!character_owned_by(body, username, character_id, display_name)) {
        ApiResponse response;
        response.error = "Character does not belong to this user";
        respond_now(response);
        return;
    }

    const std::string format = lower_ascii(json_helpers::json_string_or_empty(body, "format"));
    if (!parse_avatar_format(format)) {
        ApiResponse response;
        response.error = "Unsupported image format (png, jpg, webp, avif).";
        respond_now(response);
        return;
    }

    std::string encoded = json_helpers::json_string_or_empty(body, "image_base64");
    if (encoded.empty()) {
        ApiResponse response;
        response.error = "image_base64 required";
        respond_now(response);
        return;
    }
    const size_t comma = encoded.find(',');
    if (encoded.rfind("data:", 0) == 0 && comma != std::string::npos) {
        encoded = encoded.substr(comma + 1);
    }
    if (encoded.size() > kMaxApiRequestBodyBytes) {
        ApiResponse response;
        response.error = "avatar_too_large";
        respond_now(response);
        return;
    }

    auto& db = Database::getInstance().gameDB();
    std::string storage_name = "local";
    std::unique_ptr<std::string> old_custom;
    bool avatar_locked = false;
    int64_t changed_at = 0;
    db << "SELECT COALESCE(avatar_storage, 'local'), avatar_custom_id, "
          "avatar_locked, avatar_changed_at FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::string storage, std::unique_ptr<std::string> custom,
              int locked, int64_t changed) {
              storage_name = std::move(storage);
              old_custom = std::move(custom);
              avatar_locked = locked != 0;
              changed_at = changed;
          };
    if (avatar_locked) {
        ApiResponse response;
        response.error = "avatar_locked";
        respond_now(response);
        return;
    }

    const int64_t now =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    int64_t remaining = 0;
    if (avatar_cooldown_active(db, character_id, now, remaining)) {
        ApiResponse response;
        response.error = avatar_cooldown_message(remaining);
        respond_now(response);
        return;
    }

    const avatar_storage_kind old_storage =
        storage_name == "r2" ? avatar_storage_kind::r2 : avatar_storage_kind::local;
    const std::string old_key = old_custom ? *old_custom : "";
    const std::string old_public_url =
        old_key.empty() ? "" : runtime.store.public_url(old_storage, old_key);

    avatar_upload_task task;
    task.character_id = static_cast<int>(character_id);
    task.format = format;
    task.image_base64 = std::move(encoded);
    task.old_key = old_key;
    task.old_storage = old_storage;
    task.started_changed_at = changed_at;

    auto context = std::make_shared<avatar_upload_context>();
    context->character_id = static_cast<int>(character_id);
    context->started_changed_at = changed_at;
    context->old_key = old_key;
    context->old_storage = old_storage;
    context->old_public_url = old_public_url;
    context->res = res;
    context->loop = uWS::Loop::get();
    context->aborted = aborted;

    if (!runtime.uploads.try_begin(static_cast<int>(character_id))) {
        ApiResponse response;
        response.error = "avatar_upload_in_progress";
        respond_now(response);
        return;
    }

    bool posted = false;
    try {
        posted = runtime.uploads.submit(
            std::move(task),
            [context, &runtime](avatar_upload_result result) mutable {
                uWS::Loop* loop = context->loop;
                loop->defer([context, result = std::move(result), &runtime]() mutable {
                    complete_avatar_upload(std::move(*context), std::move(result),
                                           runtime.uploads, runtime.store,
                                           runtime.maintenance_pool, runtime.purge);
                });
            });
    } catch (const std::exception& e) {
        log_error("handle_upload_character_avatar_async", e.what());
    }
    if (!posted) {
        runtime.uploads.finish(static_cast<int>(character_id));
        ApiResponse response;
        response.error = "server_busy";
        respond_now(response);
    }
}

// Removes the character's custom PFP (18+ only), reverting the display to the
// safe pick. Rate-limited like every other avatar change. Storage deletion and
// the Cloudflare purge are queued on the maintenance pool.
ApiResponse handle_remove_custom_avatar(const json& body,
                                        const std::optional<std::string>& username,
                                        avatar_runtime& runtime) {
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!user_is_adult(username)) {
        response.error = "adult_required";
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!character_owned_by(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    if (!runtime.uploads.try_begin(static_cast<int>(character_id))) {
        response.error = "avatar_upload_in_progress";
        return response;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        std::string storage_name = "local";
        std::unique_ptr<std::string> custom_id;
        bool avatar_locked = false;
        db << "SELECT COALESCE(avatar_storage, 'local'), avatar_custom_id, avatar_locked "
              "FROM characters WHERE id = ?;"
           << character_id
           >> [&](std::string storage, std::unique_ptr<std::string> custom, int locked) {
                  storage_name = std::move(storage);
                  custom_id = std::move(custom);
                  avatar_locked = locked != 0;
              };
        if (avatar_locked) {
            runtime.uploads.finish(static_cast<int>(character_id));
            response.error = "avatar_locked";
            return response;
        }
        if (!custom_id || custom_id->empty()) {
            runtime.uploads.finish(static_cast<int>(character_id));
            response.data["result"] = "no_custom";
            response.data["avatar_url"] = resolve_avatar_url(character_id, true);
            return response;
        }

        const int64_t now =
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        int64_t remaining = 0;
        if (avatar_cooldown_active(db, character_id, now, remaining)) {
            runtime.uploads.finish(static_cast<int>(character_id));
            response.error = avatar_cooldown_message(remaining);
            return response;
        }

        const avatar_storage_kind old_storage =
            storage_name == "r2" ? avatar_storage_kind::r2 : avatar_storage_kind::local;
        const std::string old_key = *custom_id;
        const std::string old_public_url =
            runtime.store.public_url(old_storage, old_key);

        db << "UPDATE characters SET avatar_custom_id = NULL, avatar_storage = 'local', "
              "avatar_changed_at = ? WHERE id = ?;"
           << now << character_id;

        queue_avatar_cleanup(runtime.maintenance_pool, runtime.store, runtime.purge,
                             old_storage, old_key, old_public_url);
        runtime.uploads.finish(static_cast<int>(character_id));

        response.data["result"] = "removed";
        response.data["avatar_storage"] = "local";
        response.data["avatar_changed_at"] = now;
        response.data["avatar_url"] = resolve_avatar_url(character_id, true);
        return response;
    } catch (const std::exception& e) {
        runtime.uploads.finish(static_cast<int>(character_id));
        log_error("handle_remove_custom_avatar", e.what());
        response.error = "avatar_remove_failed";
        return response;
    }
}

ApiResponse handleAcknowledgeLandPatent(GameConfigCache& config_cache, const json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
        player_state_db::acknowledge_land_patent(db, character_id);
    } catch (const std::exception& e) {
        log_error("handleAcknowledgeLandPatent", e.what());
        response.error = std::string("Failed to acknowledge land patent: ") + e.what();
    }

    return response;
}

ApiResponse handleAcknowledgeManorIntro(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    (void)config_cache;
    (void)client;
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
        // Idempotent: the intro is a one-shot card, so re-acknowledging is a
        // successful no-op rather than an error.
        player_state_db::acknowledge_manor_intro(db, character_id);
    } catch (const std::exception& e) {
        log_error("handleAcknowledgeManorIntro", e.what());
        response.error = std::string("Failed to acknowledge manor intro: ") + e.what();
    }

    return response;
}

ApiResponse handleGetBaronies(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    try {
        auto& db = Database::getInstance().gameDB();
        json baronies_list = json::array();
        const visibility::viewer_context viewer = visibility::load_viewer_context(*username);

        db << "SELECT d.id, COALESCE(d.safe_name_id, ''), COALESCE(d.safe_tag_ids, '[]'), "
              "COALESCE(d.name, ''), COALESCE(d.description, ''), d.accepts_minors, "
              "d.owner_character_id, d.created_at, "
              "(SELECT COUNT(*) FROM barony_members dm WHERE dm.barony_id = d.id), "
              "d.baron_character_id "
              "FROM baronies d WHERE d.defunct_at = 0 ORDER BY d.name;"
           >> [&](int id, std::string safe_name_id, std::string safe_tag_ids,
                  std::string custom_name, std::string description, int accepts_minors,
                  int owner_id, int64_t created_at, int member_count,
                  std::optional<int> baron_id) {
                visibility::barony_identity barony;
                barony.id = id;
                barony.safe_name_id = std::move(safe_name_id);
                for (const auto& tag : json_helpers::parse_json_array_or_empty(safe_tag_ids)) {
                    if (tag.is_string()) {
                        barony.safe_tag_ids.push_back(tag.get<std::string>());
                    }
                }
                barony.custom_name = std::move(custom_name);
                barony.custom_description = std::move(description);
                barony.accepts_minors = accepts_minors != 0;
                barony.member_count = member_count;
                json entry = visibility::project_barony(config_cache, viewer, barony);
                entry["owner_character_id"] = owner_id;
                entry["created_at"] = created_at;
                if (auto owner = visibility::load_character_identity(owner_id)) {
                    json projected_owner =
                        visibility::project_character_identity(viewer, *owner);
                    entry["owner_name"] = projected_owner.value("display_name", "");
                    entry["owner_avatar_url"] = projected_owner.value("avatar_url", "");
                }
                if (baron_id) {
                    entry["baron_character_id"] = *baron_id;
                    if (auto baron = visibility::load_character_identity(*baron_id)) {
                        json projected_baron =
                            visibility::project_character_identity(viewer, *baron);
                        entry["baron_name"] = projected_baron.value("display_name", "");
                        entry["baron_avatar_url"] = projected_baron.value("avatar_url", "");
                    }
                }
                baronies_list.push_back(std::move(entry));
            };

        std::sort(baronies_list.begin(), baronies_list.end(),
                  [](const json& a, const json& b) {
                      return a.value("name", std::string()) < b.value("name", std::string());
                  });
        response.data["baronies"] = baronies_list;

    } catch (const std::exception& e) {
        log_error("handleGetBaronies", e.what());
        response.error = std::string("Failed to fetch baronies: ") + e.what();
    }

    return response;
}

/**
 * Lists a barony's members (for the founder's successor choice when leaving).
 * Only a member of that barony may call it.
 */
ApiResponse handleGetBaronyMembers(GameConfigCache& config_cache, const json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("barony_id") || !body["barony_id"].is_number_integer()) {
        response.error = "barony_id required";
        return response;
    }
    int barony_id = body["barony_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        int user_id = 0;
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
        int is_member = 0;
        db << "SELECT COUNT(*) FROM barony_members bm JOIN characters c ON c.id = bm.character_id "
              "WHERE bm.barony_id = ? AND c.user_id = ?;"
           << barony_id << user_id >> [&](int c) { is_member = c; };
        if (!is_member) {
            response.error = "Not a member of this barony";
            return response;
        }

        json members_arr = json::array();
        const visibility::viewer_context viewer = visibility::load_viewer_context(*username);
        struct member_row {
            int64_t character_id = 0;
            std::string role;
        };
        std::vector<member_row> members;
        db << "SELECT character_id, role FROM barony_members WHERE barony_id = ? "
              "ORDER BY joined_at ASC;"
           << barony_id
           >> [&](int64_t cid, std::string role) {
                  members.push_back({cid, std::move(role)});
              };
        for (const auto& member : members) {
            json entry;
            entry["character_id"] = member.character_id;
            entry["role"] = member.role;
            if (auto identity = visibility::load_character_identity(member.character_id)) {
                json projected = visibility::project_character_identity(viewer, *identity);
                entry["display_name"] = projected.value("display_name", "");
                entry["avatar_url"] = projected.value("avatar_url", "");
                entry["level"] = projected.value("level", 1);
            }
            members_arr.push_back(std::move(entry));
        }
        response.data["members"] = members_arr;
    } catch (const std::exception& e) {
        log_error("handleGetBaronyMembers", e.what());
        response.error = std::string("Failed to fetch barony members: ") + e.what();
    }
    return response;
}

/**
 * Checks if a barony has 21+ members with manor_level >= 3.
 * If so, promotes the mesne_lord to baron.
 */
void checkBaronPromotion(int barony_id) {
    try {
        auto& db = Database::getInstance().gameDB();

        // Count members with manor_level >= 3
        int qualified_members = 0;
        db << "SELECT COUNT(*) FROM barony_members dm "
              "JOIN fiefdoms f ON dm.fiefdom_id = f.id "
              "WHERE dm.barony_id = ? AND f.manor_level >= 3;"
           << barony_id
           >> [&](int count) { qualified_members = count; };

        if (qualified_members >= 21) {
            // Promote mesne_lord to baron
            db << "UPDATE barony_members SET role = 'baron' "
                  "WHERE barony_id = ? AND role = 'mesne_lord' "
                  "AND (SELECT COUNT(*) FROM barony_members WHERE barony_id = ? AND role = 'baron') = 0;"
               << barony_id << barony_id;

            // Track the current baron on the baronies row so leadership is
            // queryable and can be reassigned if a baron is replaced.
            db << "UPDATE baronies SET baron_character_id = "
                  "(SELECT character_id FROM barony_members "
                  " WHERE barony_id = ? AND role = 'baron' LIMIT 1) "
                  "WHERE id = ?;"
               << barony_id << barony_id;
        }
        // Keep the barony chat's owner/membership in step with the game state.
        chat::ChatService::instance().sync_barony_chat(barony_id);
    } catch (const std::exception& e) {
        log_error("checkBaronPromotion", e.what());
    }
}

ApiResponse handleJoinBarony(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    if (!body.contains("barony_id") || !body["barony_id"].is_number_integer()) {
        response.error = "barony_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();
    int barony_id = body["barony_id"].get<int>();
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();

        // Verify character ownership
        int owner_id = 0;
        int user_id = 0;
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
        db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };

        if (owner_id != user_id) {
            response.error = "Character does not belong to this user";
            return response;
        }
        if (staff::character_is_social_restricted(character_id)) {
            response.error = "social_restricted";
            return response;
        }

        // Verify barony exists and is not defunct
        int barony_exists = 0;
        bool accepts_minors = false;
        db << "SELECT COUNT(*), COALESCE(MAX(accepts_minors), 0) FROM baronies "
              "WHERE id = ? AND defunct_at = 0;"
           << barony_id
           >> [&](int count, int accepts) {
                  barony_exists = count;
                  accepts_minors = accepts != 0;
              };
        if (!barony_exists) {
            response.error = "Barony not found";
            return response;
        }
        if (!visibility::character_is_adult(character_id) && !accepts_minors) {
            response.error = "barony_does_not_accept_minors";
            return response;
        }

        // Check if already a member of any barony
        int existing_member = 0;
        db << "SELECT COUNT(*) FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int count) { existing_member = count; };
        if (existing_member > 0) {
            response.error = "Already a member of a barony";
            return response;
        }

        // A land-patent holder or a freeholder may join a barony.
        std::string current_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string phase) { current_phase = phase; };
        if (current_phase != "land_patent" && current_phase != "freehold" &&
            current_phase != "freehold_qualified") {
            response.error = "Must have a land patent to join a barony";
            return response;
        }

        // Join cooldown after leaving a barony.
        int64_t barony_left_at = 0;
        db << "SELECT barony_left_at FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](int64_t v) { barony_left_at = v; };
        const int cooldown_seconds = progression::join_cooldown_seconds(config_cache.getProgression());
        if (cooldown_seconds > 0 && barony_left_at > 0 &&
            now < barony_left_at + cooldown_seconds) {
            response.error = "You must wait before joining another barony";
            response.data["cooldown_until"] = barony_left_at + cooldown_seconds;
            return response;
        }

        // Ensure a fiefdom exists (a freeholder already has one; it persists).
        int fiefdom_id = ensure_fiefdom_for_character(db, config_cache, character_id, *username, now);

        // Add to barony members
        db << "INSERT INTO barony_members (barony_id, character_id, fiefdom_id, joined_at, role) "
              "VALUES (?, ?, ?, ?, 'member');"
           << barony_id << character_id << fiefdom_id << now;

        // Unlock base (sandbox phase)
        player_state_db::unlock_base(db, character_id, now);

        // Check for baron promotion: 21+ members with manor_level >= 3
        checkBaronPromotion(barony_id);

        response.data["barony_id"] = barony_id;
        response.data["fiefdom_id"] = fiefdom_id;
        response.data["game_phase"] = "sandbox";
        response.data["base_unlocked"] = true;

    } catch (const std::exception& e) {
        log_error("handleJoinBarony", e.what());
        response.error = std::string("Failed to join barony: ") + e.what();
    }

    return response;
}

ApiResponse handleCreateBarony(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    const std::string safe_name_id = json_helpers::json_string_or_empty(body, "safe_name_id");
    if (safe_name_id.empty() ||
        !visibility::is_valid_safe_id(config_cache, visibility::safe_catalog_kind::barony_name,
                                      safe_name_id)) {
        response.error = "safe_name_id required";
        return response;
    }
    std::vector<std::string> safe_tag_ids;
    if (body.contains("safe_tag_ids") && body["safe_tag_ids"].is_array()) {
        for (const auto& tag : body["safe_tag_ids"]) {
            if (!tag.is_string()) continue;
            const std::string tag_id = tag.get<std::string>();
            if (!visibility::is_valid_safe_id(config_cache,
                                              visibility::safe_catalog_kind::barony_tag, tag_id)) {
                response.error = "invalid_safe_barony_tag";
                return response;
            }
            safe_tag_ids.push_back(tag_id);
        }
    }
    int character_id = body["character_id"].get<int>();
    if (staff::character_is_social_restricted(character_id)) {
        response.error = "social_restricted";
        return response;
    }
    const bool adult = visibility::character_is_adult(character_id);
    std::string name = json_helpers::json_string_or_empty(body, "name");
    if (!adult && !name.empty()) {
        response.error = "custom_name_adults_only";
        return response;
    }
    if (name.empty()) {
        name = visibility::safe_label(config_cache, visibility::safe_catalog_kind::barony_name,
                                      safe_name_id);
    }
    if (name.empty()) {
        response.error = "safe_name_id required";
        return response;
    }
    std::string description = json_helpers::json_string_or_empty(body, "description");
    if (!adult) description.clear();
    const bool accepts_minors = !adult || body.value("accepts_minors", false);
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();

        // Verify character ownership
        int owner_id = 0;
        int user_id = 0;
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
        db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };
        if (owner_id != user_id) {
            response.error = "Character does not belong to this user";
            return response;
        }

        // Check for duplicate barony name (case-insensitive) and duplicate safe
        // name (the safe pick is reserved among active baronies).
        int name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE LOWER(name) = LOWER(?);" << name >> [&](int count) { name_taken = count; };
        int safe_name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE safe_name_id = ? AND defunct_at = 0;"
           << safe_name_id >> [&](int count) { safe_name_taken = count; };
        if (name_taken > 0 || safe_name_taken > 0) {
            response.error = "A barony with that name already exists";
            return response;
        }

        // Verify character is in baron_right phase (all 25 levels complete)
        std::string current_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string phase) { current_phase = phase; };
        if (current_phase != "baron_right") {
            response.error = "Must complete the baron track to start a barony";
            return response;
        }

        // Check not already a member
        int existing_member = 0;
        db << "SELECT COUNT(*) FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int count) { existing_member = count; };
        if (existing_member > 0) {
            response.error = "Already a member of a barony";
            return response;
        }

        // Ensure a fiefdom exists (a freehold-entered player already has one).
        int fiefdom_id = ensure_fiefdom_for_character(db, config_cache, character_id, *username, now);

        // Create barony. The safe name/tags are mandatory; custom text is
        // adult-only. A minor founder always accepts minors.
        json tag_json = safe_tag_ids;
        db << "INSERT INTO baronies (name, safe_name_id, safe_tag_ids, accepts_minors, "
              "owner_character_id, description, created_at) VALUES (?, ?, ?, ?, ?, ?, ?);"
           << name << safe_name_id << tag_json.dump() << (accepts_minors ? 1 : 0)
           << character_id << description << now;

        int barony_id = db.last_insert_rowid();

        // Add founder as member with mesne_lord role
        db << "INSERT INTO barony_members (barony_id, character_id, fiefdom_id, joined_at, role) "
              "VALUES (?, ?, ?, ?, 'mesne_lord');"
           << barony_id << character_id << fiefdom_id << now;

        // Materialize the barony chat now that the barony exists.
        chat::ChatService::instance().sync_barony_chat(barony_id);

        // Unlock base
        player_state_db::unlock_base(db, character_id, now);

        // Keep the captured honor name in sync if the player edited it at creation.
        db << "UPDATE player_game_state SET honor_name = ?, safe_barony_name_id = ? "
              "WHERE character_id = ?;"
           << name << safe_name_id << character_id;

        response.data["barony_id"] = barony_id;
        response.data["fiefdom_id"] = fiefdom_id;
        response.data["game_phase"] = "sandbox";
        response.data["base_unlocked"] = true;
        response.data["name"] = name;
        response.data["safe_name_id"] = safe_name_id;
        response.data["accepts_minors"] = accepts_minors;

    } catch (const std::exception& e) {
        log_error("handleCreateBarony", e.what());
        response.error = std::string("Failed to create barony: ") + e.what();
    }

    return response;
}

ApiResponse handleStartBaronTrack(GameConfigCache& config_cache, const json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client)
{
    ApiResponse response;

    if (!username) {
        response.needs_auth = true;
        return response;
    }

    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }

    int character_id = body["character_id"].get<int>();

    // The aspiring barony's honor name is captured up front. A minor selects a
    // server-owned safe name; an adult may add a custom honor name.
    const std::string safe_name_id = json_helpers::json_string_or_empty(body, "safe_barony_name_id");
    if (safe_name_id.empty() ||
        !visibility::is_valid_safe_id(config_cache, visibility::safe_catalog_kind::barony_name,
                                      safe_name_id)) {
        response.error = "safe_barony_name_id required";
        return response;
    }
    const bool adult = visibility::character_is_adult(character_id);
    std::string honor_name = json_helpers::json_string_or_empty(body, "honor_name");
    honor_name.erase(0, honor_name.find_first_not_of(" \t\r\n"));
    honor_name.erase(honor_name.find_last_not_of(" \t\r\n") + 1);
    if (!adult && !honor_name.empty()) {
        response.error = "custom_honor_name_adults_only";
        return response;
    }
    if (honor_name.empty()) {
        honor_name = visibility::safe_label(config_cache,
                                            visibility::safe_catalog_kind::barony_name,
                                            safe_name_id);
    }
    if (honor_name.empty()) {
        response.error = "safe_barony_name_id required";
        return response;
    }
    if (honor_name.length() > 64) {
        response.error = "honor_name must be 64 characters or fewer";
        return response;
    }

    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();

        // Verify character ownership
        int owner_id = 0;
        int user_id = 0;
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
        db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };
        if (owner_id != user_id) {
            response.error = "Character does not belong to this user";
            return response;
        }

        // Verify character is in land_patent / freehold phase
        std::string current_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string phase) { current_phase = phase; };
        if (current_phase != "land_patent" && current_phase != "freehold" &&
            current_phase != "freehold_qualified") {
            response.error = "Must have a land patent to start the baron track";
            return response;
        }

        // Reject an honor name that already belongs to a barony — the aspiring
        // name must be unique from the moment it is chosen (not just a warning).
        int name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE LOWER(name) = LOWER(?);"
           << honor_name >> [&](int count) { name_taken = count; };
        int safe_name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE safe_name_id = ? AND defunct_at = 0;"
           << safe_name_id >> [&](int count) { safe_name_taken = count; };
        if (name_taken > 0 || safe_name_taken > 0) {
            response.error = "A barony with that name already exists";
            return response;
        }

        // Switch to baron_track phase and persist the chosen honor name/safe pick.
        player_state_db::start_baron_track(db, character_id, now, honor_name);
        db << "UPDATE player_game_state SET safe_barony_name_id = ? WHERE character_id = ?;"
           << safe_name_id << character_id;

        response.data["game_phase"] = "baron_track";
        response.data["honor_name"] = honor_name;
        response.data["safe_barony_name_id"] = safe_name_id;

    } catch (const std::exception& e) {
        log_error("handleStartBaronTrack", e.what());
        response.error = std::string("Failed to start baron track: ") + e.what();
    }

    return response;
}

/**
 * Found an Outlying Freehold: a lone knight's manor unattached to any barony.
 * Only a land-patent holder may do this. The fiefdom persists across later
 * tenure changes (joining/founding a barony reuses it).
 */
ApiResponse handleFoundFreehold(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    int character_id = body["character_id"].get<int>();
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        std::string current_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string phase) { current_phase = phase; };
        if (current_phase != "land_patent") {
            response.error = "Must have a land patent to found a freehold";
            return response;
        }

        int existing_member = 0;
        db << "SELECT COUNT(*) FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int count) { existing_member = count; };
        if (existing_member > 0) {
            response.error = "Already a member of a barony";
            return response;
        }

        int fiefdom_id = ensure_fiefdom_for_character(db, config_cache, character_id, *username, now);
        player_state_db::enter_freehold(db, character_id, now);

        response.data["fiefdom_id"] = fiefdom_id;
        response.data["game_phase"] = "freehold";
        response.data["base_unlocked"] = true;
    } catch (const std::exception& e) {
        log_error("handleFoundFreehold", e.what());
        response.error = std::string("Failed to found freehold: ") + e.what();
    }
    return response;
}

/**
 * Leave a barony. A non-founder leaves freely; a founder must name another
 * member as the new baron, unless they are the last member — in which case the
 * barony is tombstoned (defunct_at set, name reserved, hidden from the list).
 * The leaver keeps their fiefdom and becomes a freeholder. A join cooldown is
 * stamped (progression.json "barony.join_cooldown_days").
 */
ApiResponse handleLeaveBarony(GameConfigCache& config_cache, const json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    int character_id = body["character_id"].get<int>();
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        int barony_id = 0;
        bool is_member = false;
        db << "SELECT barony_id FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int b) { barony_id = b; is_member = true; };
        if (!is_member) {
            response.error = "Not a member of a barony";
            return response;
        }

        int owner_character_id = 0;
        db << "SELECT owner_character_id FROM baronies WHERE id = ?;"
           << barony_id >> [&](int o) { owner_character_id = o; };
        int member_count = 0;
        db << "SELECT COUNT(*) FROM barony_members WHERE barony_id = ?;"
           << barony_id >> [&](int c) { member_count = c; };
        const bool is_founder = (owner_character_id == character_id);

        if (is_founder && member_count > 1) {
            if (!body.contains("successor_character_id") ||
                !body["successor_character_id"].is_number_integer()) {
                response.error = "successor_character_id required to leave as founder";
                return response;
            }
            int successor = body["successor_character_id"].get<int>();
            int successor_is_member = 0;
            db << "SELECT COUNT(*) FROM barony_members WHERE barony_id = ? AND character_id = ?;"
               << barony_id << successor >> [&](int c) { successor_is_member = c; };
            if (successor == character_id || successor_is_member == 0) {
                response.error = "successor must be another member of the barony";
                return response;
            }
            // Reassign ownership and leadership to the successor, who becomes baron.
            db << "UPDATE baronies SET owner_character_id = ?, baron_character_id = ? WHERE id = ?;"
               << successor << successor << barony_id;
            db << "UPDATE barony_members SET role = 'baron' WHERE barony_id = ? AND character_id = ?;"
               << barony_id << successor;
            // A minor successor forces the barony into minor-accepting mode and
            // removes custom barony text (safe identity remains).
            if (!visibility::character_is_adult(successor)) {
                std::string safe_name_id, current_name;
                db << "SELECT COALESCE(safe_name_id, ''), COALESCE(name, '') FROM baronies "
                      "WHERE id = ?;"
                   << barony_id >> [&](std::string safe_id, std::string name) {
                          safe_name_id = std::move(safe_id);
                          current_name = std::move(name);
                      };
                const std::string safe_name =
                    visibility::safe_label(config_cache,
                                           visibility::safe_catalog_kind::barony_name,
                                           safe_name_id);
                db << "UPDATE baronies SET name = ?, description = '', accepts_minors = 1 "
                      "WHERE id = ?;"
                   << (safe_name.empty() ? current_name : safe_name) << barony_id;
            }
        } else if (is_founder && member_count <= 1) {
            // Last member left: the barony becomes defunct (tombstoned).
            db << "UPDATE baronies SET defunct_at = ? WHERE id = ?;" << now << barony_id;
        }

        db << "DELETE FROM barony_members WHERE character_id = ?;" << character_id;
        player_state_db::set_barony_left_at(db, character_id, now);

        // Keep the barony chat in step (archives it when tombstoned).
        chat::ChatService::instance().sync_barony_chat(barony_id);

        // New tenure: freehold (or freehold_qualified if already eligible).
        player_state_db::enter_freehold(db, character_id, now);
        const auto mesne_lord_reqs = progression::parse_mesne_lord_requirements(config_cache.getProgression());
        progression::check_freehold_qualification(db, character_id, now, mesne_lord_reqs);

        std::string new_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string p) { new_phase = p; };
        response.data["game_phase"] = new_phase;
        response.data["left_barony_id"] = barony_id;
    } catch (const std::exception& e) {
        log_error("handleLeaveBarony", e.what());
        response.error = std::string("Failed to leave barony: ") + e.what();
    }
    return response;
}

/**
 * Apply to become a Mesne Lord: a qualified freeholder founds an Honor (a
 * barony under its pre-elevation name). Reuses the freeholder's existing manor
 * and enters the same `sandbox` state as the baron-track founders.
 */
ApiResponse handleApplyForMesneLord(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    int character_id = body["character_id"].get<int>();

    const std::string safe_name_id = json_helpers::json_string_or_empty(body, "safe_barony_name_id");
    if (safe_name_id.empty() ||
        !visibility::is_valid_safe_id(config_cache, visibility::safe_catalog_kind::barony_name,
                                      safe_name_id)) {
        response.error = "safe_barony_name_id required";
        return response;
    }
    const bool adult = visibility::character_is_adult(character_id);
    std::string honor_name = json_helpers::json_string_or_empty(body, "name");
    honor_name.erase(0, honor_name.find_first_not_of(" \t\r\n"));
    honor_name.erase(honor_name.find_last_not_of(" \t\r\n") + 1);
    if (!adult && !honor_name.empty()) {
        response.error = "custom_name_adults_only";
        return response;
    }
    if (honor_name.empty()) {
        honor_name = visibility::safe_label(config_cache,
                                            visibility::safe_catalog_kind::barony_name,
                                            safe_name_id);
    }
    if (honor_name.empty()) {
        response.error = "safe_barony_name_id required";
        return response;
    }
    if (honor_name.length() > 64) {
        response.error = "name must be 64 characters or fewer";
        return response;
    }

    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        std::string current_phase;
        db << "SELECT game_phase FROM player_game_state WHERE character_id = ?;"
           << character_id >> [&](std::string p) { current_phase = p; };
        if (current_phase != "freehold_qualified") {
            response.error = "You are not eligible to become a mesne lord";
            return response;
        }

        // Defense in depth: re-check the requirements.
        const auto reqs = progression::parse_mesne_lord_requirements(config_cache.getProgression());
        if (!progression::meets_mesne_lord_requirements(db, character_id, reqs)) {
            response.error = "You are not eligible to become a mesne lord";
            return response;
        }

        int existing_member = 0;
        db << "SELECT COUNT(*) FROM barony_members WHERE character_id = ?;"
           << character_id >> [&](int c) { existing_member = c; };
        if (existing_member > 0) {
            response.error = "Already a member of a barony";
            return response;
        }

        // Honor names stay reserved even after a barony is tombstoned.
        int name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE LOWER(name) = LOWER(?);"
           << honor_name >> [&](int c) { name_taken = c; };
        int safe_name_taken = 0;
        db << "SELECT COUNT(*) FROM baronies WHERE safe_name_id = ? AND defunct_at = 0;"
           << safe_name_id >> [&](int c) { safe_name_taken = c; };
        if (name_taken > 0 || safe_name_taken > 0) {
            response.error = "A barony with that name already exists";
            return response;
        }

        int fiefdom_id = ensure_fiefdom_for_character(db, config_cache, character_id, *username, now);

        db << "INSERT INTO baronies (name, safe_name_id, safe_tag_ids, accepts_minors, "
              "owner_character_id, description, created_at) VALUES (?, ?, '[]', ?, ?, '', ?);"
           << honor_name << safe_name_id << (adult ? 0 : 1) << character_id << now;
        int barony_id = static_cast<int>(db.last_insert_rowid());

        db << "INSERT INTO barony_members (barony_id, character_id, fiefdom_id, joined_at, role) "
              "VALUES (?, ?, ?, ?, 'mesne_lord');"
           << barony_id << character_id << fiefdom_id << now;

        chat::ChatService::instance().sync_barony_chat(barony_id);
        player_state_db::unlock_base(db, character_id, now);
        db << "UPDATE player_game_state SET honor_name = ?, safe_barony_name_id = ? "
              "WHERE character_id = ?;"
           << honor_name << safe_name_id << character_id;

        response.data["barony_id"] = barony_id;
        response.data["fiefdom_id"] = fiefdom_id;
        response.data["game_phase"] = "sandbox";
        response.data["base_unlocked"] = true;
    } catch (const std::exception& e) {
        log_error("handleApplyForMesneLord", e.what());
        response.error = std::string("Failed to apply for mesne lord: ") + e.what();
    }
    return response;
}

ApiResponse handleGetLetters(GameConfigCache& config_cache, const json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    int character_id = body["character_id"].get<int>();

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }

        json letters_arr = json::array();
        for (const auto& letter : letters::get_letters(db, character_id)) {
            letters_arr.push_back({
                {"id", letter.id},
                {"letter_key", letter.letter_key},
                {"created_at", letter.created_at},
                {"read_at", letter.read_at}
            });
        }
        response.data["letters"] = letters_arr;
    } catch (const std::exception& e) {
        log_error("handleGetLetters", e.what());
        response.error = std::string("Failed to get letters: ") + e.what();
    }
    return response;
}

ApiResponse handleMarkLetterRead(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    if (!body.contains("character_id") || !body["character_id"].is_number_integer()) {
        response.error = "character_id required";
        return response;
    }
    if (!body.contains("letter_id") || !body["letter_id"].is_number_integer()) {
        response.error = "letter_id required";
        return response;
    }
    int character_id = body["character_id"].get<int>();
    int64_t letter_id = body["letter_id"].get<int64_t>();
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    try {
        auto& db = Database::getInstance().gameDB();
        std::string ownership_error;
        if (!character_owned_by(db, username, character_id, ownership_error)) {
            response.error = ownership_error;
            return response;
        }
        if (!letters::mark_letter_read(db, character_id, letter_id, now)) {
            response.error = "Letter not found";
            return response;
        }
        response.data["result"] = "read";
    } catch (const std::exception& e) {
        log_error("handleMarkLetterRead", e.what());
        response.error = std::string("Failed to mark letter read: ") + e.what();
    }
    return response;
}

ApiResponse handleGetBuildingConfigs(GameConfigCache& config_cache, const nlohmann::json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client)
{
    ApiResponse response;

    auto building_types = config_cache.getFiefdomBuildingTypes();
    json result = json::object();

    for (const auto& entry : *building_types) {
        for (auto it = entry.begin(); it != entry.end(); ++it) {
            const std::string& type_id = it.key();
            json cfg = it.value();

            // Internal design notes (`descriptions`) never reach the client.
            cfg.erase("descriptions");

            // Resolve level art and convention-derived construction images.
            building_images::prepare_client_building_config(cfg, g_images_dir);

            // Extract level-1 costs
            json costs = json::object();
            auto extract_cost = [&](const std::string& key, const std::string& res) {
                if (cfg.contains(key) && cfg[key].is_array() && !cfg[key].empty()) {
                    costs[res] = cfg[key][0];
                }
            };
            extract_cost("gold_cost", "gold");
            extract_cost("wood_cost", "wood");
            extract_cost("stone_cost", "stone");
            extract_cost("silver_pence_cost", "silver_pence");
            extract_cost("charcoal_cost", "charcoal");
            extract_cost("iron_cost", "iron");
            extract_cost("ironwork_cost", "ironwork");
            extract_cost("fancy_ironwork_cost", "fancy_ironwork");
            extract_cost("beams_cost", "beams");
            extract_cost("boards_cost", "boards");

            cfg["costs"] = costs;

            // Extract min_manor_level from prerequisites
            int min_level = 1;
            if (cfg.contains("prerequisites") && cfg["prerequisites"].is_array() && !cfg["prerequisites"].empty()) {
                auto prereq = cfg["prerequisites"][0];
                if (prereq.is_object() && prereq.contains("manor_level")) {
                    min_level = prereq["manor_level"].get<int>();
                }
            }
            cfg["min_manor_level"] = min_level;

            // Arable acres claimed by this building type (default 0).
            cfg["arable_acres"] = cfg.value("arable_acres", 0);

            // Forest acres claimed by this building type (wood producers only).
            cfg["forest_acres"] = cfg.value("forest_acres", 0);

            // Class grouping (definitive, independent of the built_from chain).
            cfg["class"] = cfg.value("class", "");

            // Exclusive group (at most one building from the group; "" = none).
            cfg["exclusive_group"] = cfg.value("exclusive_group", "");

            result[type_id] = cfg;
        }
    }

    response.data = result;

    // Build-palette ordering is config-driven via manor_ui.json (governs order
    // only; the client still applies its own display/level filters).
    json build_order = json::array();
    const json& manor_ui = config_cache.getManorUi();
    if (manor_ui.is_object() && manor_ui.contains("build_order") && manor_ui["build_order"].is_array()) {
        build_order = manor_ui["build_order"];
    }
    response.data["build_order"] = build_order;


    return response;
}

// ─────────────────────── Combat (realtime) REST ───────────────────────
// The combat game itself runs over the WebSocket route /ws/combat — see
// docs/combat_protocol.md. These REST endpoints handle the lobby phase only.

namespace {

// Verifies the request's character belongs to the authenticated user.
// Returns true on success, filling in user_id/display_name.
bool verify_character_ownership(const json& body,
                                const std::optional<std::string>& username,
                                int64_t& character_id, std::string& display_name) {
    if (!username) return false;
    character_id = body.value("character_id", 0);
    if (character_id == 0) return false;

    auto& db = Database::getInstance().gameDB();
    int owner_id = 0;
    int user_id = 0;
    db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };
    db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << *username >> [&](int id) { user_id = id; };
    if (owner_id == 0 || owner_id != user_id) return false;

    // Combat and retinue names are safe names for every viewer. Custom display
    // names never reach the shared match/retinue wire.
    db << "SELECT safe_display_name FROM characters WHERE id = ?;"
       << character_id >> [&](std::string dn) { display_name = dn; };
    return true;
}

// The account's chosen interface language, which is also the preferred
// retinue name-pool language. Empty/invalid values fall back to English.
std::string account_language_for_character(int64_t character_id) {
    auto& db = Database::getInstance().gameDB();
    std::string language = "en";
    db << "SELECT COALESCE(u.language, 'en') FROM characters c "
          "JOIN users u ON u.id = c.user_id WHERE c.id = ? LIMIT 1;"
       << character_id >> [&](std::string value) {
              if (!value.empty()) language = std::move(value);
          };
    return language;
}

std::vector<combat::retinue_member_snapshot> load_retinue_snapshot(
    int64_t character_id,
    const retinue_db::recovery_settings& settings = retinue_db::recovery_settings{}) {
    auto& db = Database::getInstance().gameDB();
    auto members = retinue_db::load_active_retinue(db, character_id);
    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    retinue_db::apply_recovery(db, members, now, settings.multiplier, settings.max_recovery_hours);
    std::vector<combat::retinue_member_snapshot> snapshot;
    for (const auto& m : members) {
        if (m.health + 1e-9 < settings.min_deploy_hp) continue;  // locked in the infirmary
        combat::retinue_member_snapshot s;
        s.member_id = m.id;
        s.display_name = m.display_name;
        s.unit_class = m.unit_class;
        s.level = m.level;
        s.is_knight = m.is_knight;
        s.health = m.health;         // roster health % (HP bridge, §5.2)
        s.fieldable = true;          // above min_deploy_hp by construction
        snapshot.push_back(std::move(s));
    }
    return snapshot;
}

// Resolves one equipped cosmetic slot into an appearance-only JSON blob for the
// combat welcome snapshot (rts_design.md §15.3). Ownership is verified first
// (revoked items are never sent), and only the visual `appearance` object is
// copied — the simulation has no cosmetic read path (§15.5.1).
json resolve_equipped_appearance(GameConfigCache& config_cache, sqlite::database& db,
                                 int64_t character_id, const json& loadout,
                                 const std::string& slot) {
    if (!loadout.is_object()) return json();
    const std::string item_id =
        json_helpers::json_string_or_empty(loadout, slot);
    if (item_id.empty()) return json();
    if (!cosmetics_db::owns_cosmetic(db, character_id, item_id)) return json();
    const json item = cosmetics_db::find_item(config_cache.getCosmetics(), item_id);
    if (item.is_null() || !item.contains("appearance") || !item["appearance"].is_object()) {
        return json();
    }
    json appearance = item["appearance"];
    appearance["item_id"] = item_id;
    appearance["slot"] = slot;
    return appearance;
}

// Recovery/fielding settings for a character's fiefdom: the retinue.json
// healing parameters plus additive `recovery_multiplier` bonuses from every
// completed `class: "infirmary"` building.
retinue_db::recovery_settings recovery_settings_for(GameConfigCache& config_cache,
                                                    int64_t character_id) {
    retinue_db::recovery_settings s;
    const auto& retinue_cfg = config_cache.getRetinueConfig();
    const json recovery_cfg = retinue_cfg.value("recovery", json::object());
    s.max_recovery_hours = recovery_cfg.value("max_recovery_hours", 16.0);
    s.min_deploy_hp = recovery_cfg.value("min_deploy_hp", 50.0);

    auto& db = Database::getInstance().gameDB();
    int fiefdom_id = 0;
    db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;" << character_id
       >> [&](int id) { fiefdom_id = id; };
    if (fiefdom_id == 0) return s;

    std::map<std::string, double> type_bonus;
    const auto& types = config_cache.getFiefdomBuildingTypes();
    for (const auto& obj : *types) {
        if (!obj.is_object()) continue;
        for (auto& [type_id, bcfg] : obj.items()) {
            if (!bcfg.is_object()) continue;
            if (config_cache.getBuildingClass(type_id) == "infirmary") {
                type_bonus[type_id] = bcfg.value("recovery_multiplier", 0.0);
            }
        }
    }
    db << "SELECT DISTINCT name FROM fiefdom_buildings WHERE fiefdom_id = ? AND level >= 1;"
       << fiefdom_id
       >> [&](std::string name) {
              auto it = type_bonus.find(name);
              if (it != type_bonus.end()) s.multiplier += it->second;
          };

    // Household morale also speeds healing: morale.recovery_morale_bonus of the
    // derived general-morale percent adds to the healing-rate multiplier.
    {
        const int64_t now_ts = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        int morale_funded = 0, morale_unfunded = 0;
        db << "SELECT COALESCE(SUM(maintained),0), "
              "COALESCE(SUM(CASE WHEN maintained = 0 THEN 1 ELSE 0 END),0) "
              "FROM retinue_members WHERE character_id = ? AND is_knight = 0 AND status = 'active';"
           << character_id
           >> [&](int f, int u) { morale_funded = f; morale_unfunded = u; };
        int64_t last_victory_ts = 0, last_defeat_ts = 0;
        db << "SELECT last_victory_ts, last_defeat_ts FROM fiefdoms WHERE id = ?;"
           << fiefdom_id
           >> [&](int64_t v, int64_t d) { last_victory_ts = v; last_defeat_ts = d; };
        auto morale_fiefdom = FiefdomFetcher::fetchFiefdomById(fiefdom_id);
        if (morale_fiefdom.has_value()) {
            const auto hm = Morale::computeHouseholdMorale(
                config_cache.getFiefdomBuildingTypes(), config_cache.getRetinueConfig(),
                morale_fiefdom->buildings, morale_funded, morale_unfunded,
                now_ts, last_victory_ts, last_defeat_ts);
            const json morale_cfg = config_cache.getRetinueConfig().value("morale", json::object());
            const double morale_recovery_bonus = morale_cfg.value("recovery_morale_bonus", 0.5);
            s.multiplier += (hm.percent / 100.0) * morale_recovery_bonus;
        }
    }

    return s;
}

} // namespace

ApiResponse handleCombatCreate(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    const std::string mode = body.value("mode", "pve");
    if (mode != "pve") {
        response.error = "Only pve matches are available yet — pvp matchmaking is not implemented";
        return response;
    }

    // Mission opportunity (rts_design.md §3.1): the warband is fixed at create (D62).
    // An `opportunity_id` carries ruleset + map + warband; legacy create passes
    // ruleset_id/map_id directly and we derive the warband by matching.
    nlohmann::json opportunity;
    const auto& warbands_cfg = config_cache.getCombatWarbands();
    std::string ruleset_id = json_helpers::json_string_or_empty(body, "ruleset_id");
    std::string map_id = json_helpers::json_string_or_empty(body, "map_id");

    // Auto-generated offering (rts_design.md §3.1): the id encodes the seed, so
    // the offering is re-derived here and validated (authenticity + freshness).
    const std::string offering_id = json_helpers::json_string_or_empty(body, "offering_id");
    if (!offering_id.empty()) {
        mission_gen::offering_id_parts parts;
        if (!mission_gen::decode_offering_id(offering_id, parts)) {
            response.error = "invalid offering id";
            return response;
        }
        auto& game_db = Database::getInstance().gameDB();
        const int64_t now_ts =
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        if (mission_offerings::offering_is_completed(game_db, character_id, offering_id)) {
            response.error = "offering already completed";
            return response;
        }
        if (!mission_offerings::validate_offering_authentic(game_db, parts, character_id, now_ts,
                                                            config_cache.snapshot())) {
            response.error = "offering is no longer valid";
            return response;
        }
        const mission_gen::mission_offering offering =
            mission_gen::generate_offering(parts, config_cache.snapshot());
        opportunity = offering.to_json();
        ruleset_id = offering.ruleset;
        map_id = offering.map_id;
    }

    const std::string opportunity_id = json_helpers::json_string_or_empty(body, "opportunity_id");
    if (offering_id.empty() && !opportunity_id.empty()) {
        if (warbands_cfg.contains("opportunities") && warbands_cfg["opportunities"].is_array()) {
            for (const auto& opp : warbands_cfg["opportunities"]) {
                if (opp.value("id", "") == opportunity_id) {
                    opportunity = opp;
                    break;
                }
            }
        }
        if (opportunity.is_null()) {
            response.error = "unknown opportunity: " + opportunity_id;
            return response;
        }
        ruleset_id = opportunity.value("ruleset", "");
        map_id = opportunity.value("map", "");
    }

    if (ruleset_id.empty()) {
        response.error = "ruleset_id required";
        return response;
    }
    if (map_id.empty()) {
        response.error = "map_id required";
        return response;
    }

    // Look up the ruleset config (hot-reloadable).
    nlohmann::json ruleset;
    const auto& rulesets = config_cache.getCombatRulesets();
    if (rulesets.contains("rulesets") && rulesets["rulesets"].is_array()) {
        for (const auto& rs : rulesets["rulesets"]) {
            if (rs.value("id", "") == ruleset_id) {
                ruleset = rs;
                break;
            }
        }
    }
    if (ruleset.is_null()) {
        response.error = "unknown ruleset: " + ruleset_id;
        return response;
    }

    // Look up the map (hot-reloadable; format_version gate is in the cache).
    const std::string map_filename = map_id + ".json";
    const nlohmann::json map_metadata = CombatMapCache::get_instance().get_map(map_filename);
    if (map_metadata.is_null()) {
        response.error = "unknown map: " + map_id;
        return response;
    }

    // Build the match's config snapshot on the loop thread — the sim thread
    // only ever reads this copy (threading rule: never GameConfigCache).
    combat::combat_match_config config;
    config.ruleset = ruleset;
    config.map_metadata = map_metadata;
    config.player_combatants = config_cache.getPlayerCombatants();
    config.enemy_combatants = config_cache.getEnemyCombatants();
    config.structures = config_cache.getCombatStructures();
    config.formations = config_cache.getCombatFormations();
    config.profiles = config_cache.getCombatProfiles();
    config.rewards = config_cache.getCombatRewards();
    config.seed = g_combat_seed;   // 0 = random; --combat-seed makes it reproducible
    config.offering_id = offering_id;

    // Resolve the opportunity's warband (fixed at create) into spawn entries.
    const auto try_opportunity_warband = [&](const nlohmann::json& opp) -> bool {
        if (!opp.is_object() || !opp.contains("warband") || !opp["warband"].is_array()) return false;
        for (const auto& e : opp["warband"]) {
            if (!e.is_object()) continue;
            combat::warband_spawn_entry we;
            we.unit_class = e.value("unit_class", "");
            we.level = e.value("level", 1);
            we.count = e.value("count", 0);
            we.group = e.value("group", "");
            we.tactic = e.value("tactic", "");
            we.aggro_model = e.value("aggro_model", "");
            if (!we.unit_class.empty() && we.count > 0) {
                config.warband.push_back(std::move(we));
            }
        }
        return !config.warband.empty();
    };

    if (!opportunity.is_null()) {
        try_opportunity_warband(opportunity);
        config.opportunity = opportunity;
    } else if (warbands_cfg.contains("opportunities") && warbands_cfg["opportunities"].is_array()) {
        // Legacy create (ruleset+map): use the matching opportunity, else the
        // first authored one so PvE always has a real warband.
        for (const auto& opp : warbands_cfg["opportunities"]) {
            if (opp.value("ruleset", "") == ruleset_id && opp.value("map", "") == map_id) {
                opportunity = opp;
                break;
            }
        }
        if (opportunity.is_null()) {
            for (const auto& opp : warbands_cfg["opportunities"]) {
                if (try_opportunity_warband(opp)) {
                    opportunity = opp;
                    break;
                }
            }
        } else {
            try_opportunity_warband(opportunity);
        }
        config.opportunity = opportunity;
    }

    // Counter-based milestone conditions (progression.json "milestones"),
    // snapshotted so the match thread can evaluate them after counting deaths.
    const auto& progression_cfg = config_cache.getProgression();
    if (progression_cfg.is_object() && progression_cfg.contains("milestones") &&
        progression_cfg["milestones"].is_array()) {
        config.milestone_conditions = progression_cfg["milestones"];
    }

    // Host roster select (§4.2): an optional `unit_ids` subset filters the
    // created snapshot (the knight is always fielded, per the baked-in ruling).
    std::vector<combat::retinue_member_snapshot> host_retinue =
        load_retinue_snapshot(character_id, recovery_settings_for(config_cache, character_id));
    if (body.contains("unit_ids") && body["unit_ids"].is_array()) {
        std::set<int64_t> chosen;
        for (const auto& id : body["unit_ids"]) {
            if (id.is_number_integer()) chosen.insert(id.get<int64_t>());
        }
        if (!chosen.empty()) {
            std::vector<combat::retinue_member_snapshot> filtered;
            for (const auto& m : host_retinue) {
                if (m.is_knight || chosen.count(m.member_id)) filtered.push_back(m);
            }
            if (!filtered.empty()) host_retinue = std::move(filtered);
        }
    }

    std::string error;
    const std::string match_id = g_combat_manager.create_pve_match(
        std::move(config), character_id, display_name, host_retinue, error);
    if (match_id.empty()) {
        response.error = error.empty() ? "could not create match" : error;
        return response;
    }

    auto match = g_combat_manager.get_match(match_id);
    // Record the attempt now: the decision to start is trusted, so the result is
    // honoured regardless of later power changes.
    if (!offering_id.empty() && match) {
        const int64_t now_ts =
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        const int64_t attempt_id = mission_offerings::record_attempt_start(
            Database::getInstance().gameDB(), offering_id, character_id, match_id, now_ts);
        match->set_mission_attempt_id(attempt_id);
    }
    response.data["match_id"] = match_id;
    response.data["match_code"] = match->code();
    response.data["mode"] = "pve";
    response.data["ruleset_id"] = ruleset_id;
    response.data["map_id"] = map_id;
    if (!offering_id.empty()) {
        response.data["offering_id"] = offering_id;
        response.data["tier"] = opportunity.value("tier", std::string());
        response.data["danger_band"] = opportunity.value("danger_band", std::string());
    } else if (!opportunity.is_null()) {
        response.data["opportunity_id"] = opportunity.value("id", "");
        response.data["tier"] = opportunity.value("tier", 1);
    }

    return response;
}

ApiResponse handleCombatJoin(GameConfigCache& config_cache, const json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    const std::string match_code = json_helpers::json_string_or_empty(body, "match_code");
    if (match_code.empty()) {
        response.error = "match_code required";
        return response;
    }

    std::string error;
    auto match = g_combat_manager.join_match(match_code, character_id, display_name,
                                             load_retinue_snapshot(character_id, recovery_settings_for(config_cache, character_id)),
                                             error);
    if (!match) {
        response.error = error.empty() ? "could not join match" : error;
        return response;
    }

    response.data["match_id"] = match->id();
    response.data["match_code"] = match->code();
    response.data["mode"] = match->mode();

    return response;
}

ApiResponse handleCombatList(GameConfigCache& config_cache, const json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    response.data["matches"] = g_combat_manager.list_lobby_matches();
    return response;
}

ApiResponse handleCombatMatchmaking(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    // PvP matchmaking (challenges/acceptances/handicaps) is a later milestone.
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    response.error = "PvP matchmaking is not yet implemented";
    return response;
}

namespace {

// The eight compass directions the directional sprite renderer indexes by
// (client `unit_sprites.ts`): 0=e, 1=se, 2=s, 3=sw, 4=w, 5=nw, 6=n, 7=ne.
const char* const k_combat_directions[] = {"e", "se", "s", "sw", "w", "nw", "n", "ne"};

// Counts the authored image frames in a combatant frame-set directory
// (images/combatants/<class>/<clip>/<set>/1.png …). The frame count is
// discovered from the directory contents — never declared in config — so an
// animation may have any number of frames. Returns 0 when the directory is
// missing or holds no images.
int count_combatant_set_frames(const std::string& class_id, const std::string& clip,
                               const std::string& set_name) {
    if (set_name.empty()) return 0;
    std::error_code ec;
    const std::filesystem::path set_dir =
        std::filesystem::path(g_images_dir) / "combatants" / class_id / clip / set_name;
    if (!std::filesystem::is_directory(set_dir, ec) || ec) return 0;
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(set_dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || ec) continue;
        std::string extension = entry.path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" ||
            extension == ".webp" || extension == ".avif") {
            ++count;
        }
    }
    return count;
}

// Returns the subset of a class's animation clips that have at least one
// authored frame-set directory on disk (images/combatants/<class>/<clip>/<set>/).
// Each emitted clip carries the config `fps`, a discovered `frames` count (the
// largest authored set), and a `views` map narrowed to the directions whose
// resolved set directory exists. The client therefore only requests art that is
// actually present, and missing directions fall back to the nearest loaded set.
// Classes without art are omitted entirely and render procedurally.
nlohmann::json authored_combatant_clips(const std::string& class_id,
                                        const nlohmann::json& animations) {
    nlohmann::json result = nlohmann::json::object();
    if (!animations.is_object()) return result;
    for (auto clip = animations.begin(); clip != animations.end(); ++clip) {
        if (!clip.value().is_object()) continue;
        const nlohmann::json views =
            clip.value().contains("views") && clip.value()["views"].is_object()
                ? clip.value()["views"]
                : nlohmann::json::object();

        nlohmann::json effective_views = nlohmann::json::object();
        int max_frames = 0;
        for (const char* direction : k_combat_directions) {
            nlohmann::json view_value;
            std::string set_name;
            if (views.contains(direction)) {
                view_value = views[direction];
                if (view_value.is_string()) {
                    set_name = view_value.get<std::string>();
                } else if (view_value.is_object() && view_value.contains("set") &&
                           view_value["set"].is_string()) {
                    set_name = view_value["set"].get<std::string>();
                }
            } else {
                set_name = direction;
                view_value = direction;
            }
            const int frames = count_combatant_set_frames(class_id, clip.key(), set_name);
            if (frames > 0) {
                effective_views[direction] = view_value;
                if (frames > max_frames) max_frames = frames;
            }
        }
        if (effective_views.empty()) continue;
        nlohmann::json clip_out = clip.value();
        clip_out["views"] = std::move(effective_views);
        clip_out["frames"] = max_frames;
        result[clip.key()] = std::move(clip_out);
    }
    return result;
}

} // namespace

ApiResponse handleCombatGetConfigs(GameConfigCache& config_cache, const json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    nlohmann::json rulesets = nlohmann::json::array();
    const auto& ruleset_config = config_cache.getCombatRulesets();
    if (ruleset_config.contains("rulesets") && ruleset_config["rulesets"].is_array()) {
        for (const auto& rs : ruleset_config["rulesets"]) {
            nlohmann::json entry;
            entry["id"] = rs.value("id", "");
            entry["name"] = rs.value("name", "");
            entry["mode"] = rs.value("mode", "");
            rulesets.push_back(std::move(entry));
        }
    }

    nlohmann::json maps = nlohmann::json::array();
    for (const std::string& filename : CombatMapCache::get_instance().list_maps()) {
        const nlohmann::json map = CombatMapCache::get_instance().get_map(filename);
        nlohmann::json entry;
        entry["id"] = map.value("name", filename.substr(0, filename.size() - 5));
        entry["file"] = filename;
        maps.push_back(std::move(entry));
    }

    // Mission opportunities (rts_design.md §3.1): ruleset + map + warband +
    // tier + flavor; the warband is fixed at create.
    nlohmann::json opportunities = nlohmann::json::array();
    const auto& warbands = config_cache.getCombatWarbands();
    if (warbands.contains("opportunities") && warbands["opportunities"].is_array()) {
        for (const auto& opp : warbands["opportunities"]) {
            if (!opp.is_object()) continue;
            nlohmann::json entry;
            entry["id"] = opp.value("id", "");
            entry["name"] = opp.value("name", "");
            entry["tier"] = opp.value("tier", 1);
            entry["ruleset"] = opp.value("ruleset", "");
            entry["map"] = opp.value("map", "");
            entry["xp_base"] = opp.value("xp_base", 0);
            entry["flavor"] = opp.value("flavor", "");
            nlohmann::json composition = nlohmann::json::array();
            int total_units = 0;
            if (opp.contains("warband") && opp["warband"].is_array()) {
                for (const auto& w : opp["warband"]) {
                    if (!w.is_object()) continue;
                    const int count = w.value("count", 0);
                    const int level = w.value("level", 1);
                    total_units += count;
                    composition.push_back({{"unit_class", w.value("unit_class", "")},
                                           {"count", count},
                                           {"level", level}});
                }
            }
            entry["warband"] = composition;
            entry["total_units"] = total_units;
            opportunities.push_back(std::move(entry));
        }
    }

    // Temporary-structure catalog for the client's Construct palette (§7.1).
    nlohmann::json structures = nlohmann::json::object();
    const auto& structure_cfg = config_cache.getCombatStructures();
    if (structure_cfg.contains("structures") && structure_cfg["structures"].is_object()) {
        for (const auto& [structure_id, def] : structure_cfg["structures"].items()) {
            if (!def.is_object()) continue;
            nlohmann::json entry;
            entry["id"] = structure_id;
            entry["name"] = def.value("name", structure_id);
            entry["footprint"] = def.value("footprint", 1);
            entry["max_hp"] = def.value("max_hp", 0);
            entry["build_time_seconds"] = def.value("build_time_seconds", 0);
            entry["max_per_player"] = def.value("max_per_player", 0);
            entry["blocks_ranged"] = def.value("blocks_ranged", false);
            structures[structure_id] = std::move(entry);
        }
    }
    response.data["structures"] = structures;

    // Formation shapes for the client's Formation palette (§8.3).
    nlohmann::json formations = nlohmann::json::object();
    const auto& formation_cfg = config_cache.getCombatFormations();
    if (formation_cfg.contains("formations") && formation_cfg["formations"].is_object()) {
        for (const auto& [formation_id, def] : formation_cfg["formations"].items()) {
            nlohmann::json entry;
            entry["id"] = formation_id;
            entry["name"] = def.is_object() ? def.value("name", formation_id) : formation_id;
            formations[formation_id] = std::move(entry);
        }
    }
    response.data["formations"] = formations;

    // Combatant art (rts_design.md D24/D71): per-class animation clips for the
    // client's directional sprite renderer. Only classes/clips with authored
    // frame sets are emitted; everything else falls back to the procedural draw.
    nlohmann::json combatant_art = nlohmann::json::object();
    auto collect_combatant_art = [&](const nlohmann::json& combatants) {
        if (!combatants.is_object()) return;
        for (auto it = combatants.begin(); it != combatants.end(); ++it) {
            if (!it.value().is_object() || !it.value().contains("animations")) continue;
            nlohmann::json clips = authored_combatant_clips(it.key(), it.value()["animations"]);
            if (!clips.empty()) combatant_art[it.key()] = std::move(clips);
        }
    };
    collect_combatant_art(config_cache.getPlayerCombatants());
    collect_combatant_art(config_cache.getEnemyCombatants());

    // Per-class body size (§5.6): the client sizes deploy/roster tokens and the
    // in-battle drawn sprite from the class radius (`size`), so bigger units read
    // as bigger regardless of their source image dimensions.
    nlohmann::json combatant_radius = nlohmann::json::object();
    auto collect_combatant_radius = [&](const nlohmann::json& combatants) {
        if (!combatants.is_object()) return;
        for (auto it = combatants.begin(); it != combatants.end(); ++it) {
            if (!it.value().is_object()) continue;
            double size = 0.03;   // crash guard; `size` is required by the linter
            if (it.value().contains("size") && it.value()["size"].is_number()) {
                size = it.value()["size"].get<double>();
            }
            combatant_radius[it.key()] = size;
        }
    };
    collect_combatant_radius(config_cache.getPlayerCombatants());
    collect_combatant_radius(config_cache.getEnemyCombatants());
    response.data["combatant_radius"] = std::move(combatant_radius);

    response.data["combatant_art"] = std::move(combatant_art);
    response.data["rulesets"] = rulesets;
    response.data["maps"] = maps;
    response.data["opportunities"] = opportunities;

    return response;
}

// Auto-generated PvE mission offerings (rts_design.md §3.1): the current-hour
// board for the character (all applicable tiers), minus completed offerings.
// Offerings are never stored — the client receives them and passes the chosen
// `offering_id` back to combatCreate, which re-derives and validates it.
ApiResponse handleGetCombatOfferings(GameConfigCache& config_cache, const json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client)
{
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    const int64_t now_ts =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    auto& db = Database::getInstance().gameDB();

    nlohmann::json offerings = nlohmann::json::array();
    for (const auto& off : mission_offerings::load_board(db, character_id, now_ts, config_cache.snapshot())) {
        offerings.push_back(off.to_json());
    }

    nlohmann::json tiers = nlohmann::json::array();
    for (const auto& t : mission_gen::parse_tiers(config_cache.getCombatOfferings())) {
        tiers.push_back({{"id", t.id},
                         {"min_players", t.min_players},
                         {"max_players", t.max_players}});
    }
    response.data["tiers"] = std::move(tiers);
    response.data["offerings"] = std::move(offerings);

    return response;
}

// ── Premium variety: Platinum + cosmetics store (rts_design.md §15) ──────────
// Platinum is a separate ledger, never fungible with gold/silver_pence. These
// endpoints are server-authoritative: ownership and balances are derived from
// the DB, purchases are idempotent, and the catalog is whitelist-validated so a
// cosmetic can carry no gameplay key.
namespace {
bool is_valid_cosmetic_slot(const std::string& slot) {
    return slot == "banner" || slot == "knight" || slot == "squad_uniform" ||
           slot == "unit" || slot == "structure" || slot == "flourish";
}
} // namespace

ApiResponse handleGetStore(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const auto& catalog = config_cache.getCosmetics();
    response.data["items"] = catalog.value("items", json::array());
    response.data["bundles"] = catalog.value("bundles", json::array());
    response.data["products"] = catalog.value("products", json::array());
    auto& db = Database::getInstance().gameDB();
    response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
    response.data["owned"] = cosmetics_db::owned_cosmetics(db, character_id);
    return response;
}

ApiResponse handleGetCosmetics(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;
    (void)config_cache;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    response.data["owned"] = cosmetics_db::owned_cosmetics(db, character_id);
    response.data["loadout"] = cosmetics_db::get_loadout(db, character_id);
    response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
    return response;
}

ApiResponse handlePurchasePremiumItem(GameConfigCache& config_cache, const json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client)
{
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string idempotency_key = json_helpers::json_string_or_empty(body, "idempotency_key");
    if (idempotency_key.empty()) {
        response.error = "idempotency_key required";
        return response;
    }
    const auto& catalog = config_cache.getCosmetics();
    auto& db = Database::getInstance().gameDB();
    const int64_t now_ts =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    const std::string bundle_id = json_helpers::json_string_or_empty(body, "bundle_id");
    std::string outcome;
    if (!item_id.empty()) {
        const json item = cosmetics_db::find_item(catalog, item_id);
        if (item.is_null()) {
            response.error = "unknown item: " + item_id;
            return response;
        }
        const int64_t price = item.value("price_platinum", 0);
        outcome = cosmetics_db::purchase_cosmetic(db, character_id, item_id, price,
                                                  idempotency_key, now_ts);
    } else if (!bundle_id.empty()) {
        const json bundle = cosmetics_db::find_bundle(catalog, bundle_id);
        if (bundle.is_null()) {
            response.error = "unknown bundle: " + bundle_id;
            return response;
        }
        std::vector<std::string> item_ids;
        if (bundle.contains("items") && bundle["items"].is_array()) {
            for (const auto& ref : bundle["items"]) {
                if (ref.is_string()) item_ids.push_back(ref.get<std::string>());
            }
        }
        const int64_t price = bundle.value("price_platinum", 0);
        outcome = cosmetics_db::purchase_bundle(db, character_id, bundle_id, item_ids, price,
                                                idempotency_key, now_ts);
    } else {
        response.error = "item_id or bundle_id required";
        return response;
    }

    if (outcome == "insufficient") {
        response.error = "insufficient platinum";
        return response;
    }
    response.data["result"] = outcome;   // ok | already_owned | duplicate
    response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
    response.data["owned"] = cosmetics_db::owned_cosmetics(db, character_id);
    return response;
}

ApiResponse handlePurchasePlatinum(GameConfigCache& config_cache, const json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client)
{
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string product_id = json_helpers::json_string_or_empty(body, "product_id");
    const std::string idempotency_key = json_helpers::json_string_or_empty(body, "idempotency_key");
    if (product_id.empty() || idempotency_key.empty()) {
        response.error = "product_id and idempotency_key required";
        return response;
    }
    const json product = cosmetics_db::find_product(config_cache.getCosmetics(), product_id);
    if (product.is_null()) {
        response.error = "unknown product: " + product_id;
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    const int64_t now_ts =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    if (cosmetics_db::transaction_exists(db, idempotency_key)) {
        response.data["result"] = "duplicate";
    } else {
        const int64_t grant = product.value("platinum", 0);
        const int64_t tx = cosmetics_db::record_transaction(db, character_id, product_id, grant,
                                                            "pending", idempotency_key, now_ts);
        response.data["result"] = "pending";
        response.data["transaction_id"] = tx;
    }
    // Gateway is a stub (rts_design.md §15.1): the real provider settles later.
    response.data["product_id"] = product_id;
    response.data["payment_intent"] = "mock://platinum/" + idempotency_key;
    response.data["price_real"] = product.value("price_real", 0.0);
    response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
    return response;
}

ApiResponse handleSettlePlatinum(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    // Mock gateway webhook stand-in — the only place Platinum is minted.
    ApiResponse response;
    (void)config_cache;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string idempotency_key = json_helpers::json_string_or_empty(body, "idempotency_key");
    if (idempotency_key.empty()) {
        response.error = "idempotency_key required";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    const int64_t now_ts =
        std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const auto [tx_character, granted] =
        cosmetics_db::settle_transaction(db, idempotency_key, character_id, now_ts);
    if (tx_character == 0) {
        response.data["result"] = cosmetics_db::transaction_exists(db, idempotency_key)
                                      ? "already_settled"
                                      : "not_found";
        response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
        return response;
    }
    response.data["result"] = "settled";
    response.data["granted"] = granted;
    response.data["platinum"] = cosmetics_db::get_platinum(db, character_id);
    return response;
}

ApiResponse handleEquipCosmetic(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string slot = json_helpers::json_string_or_empty(body, "slot");
    const std::string cosmetic_id = json_helpers::json_string_or_empty(body, "cosmetic_id");
    if (!is_valid_cosmetic_slot(slot)) {
        response.error = "unknown slot: " + slot;
        return response;
    }
    if (cosmetic_id.empty()) {
        response.error = "cosmetic_id required";
        return response;
    }
    const json item = cosmetics_db::find_item(config_cache.getCosmetics(), cosmetic_id);
    if (item.is_null()) {
        response.error = "unknown cosmetic: " + cosmetic_id;
        return response;
    }
    if (item.value("slot", "") != slot) {
        response.error = "cosmetic does not fit slot " + slot;
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    if (!cosmetics_db::owns_cosmetic(db, character_id, cosmetic_id)) {
        response.error = "cosmetic not owned";
        return response;
    }
    json loadout = cosmetics_db::get_loadout(db, character_id);
    loadout[slot] = cosmetic_id;
    cosmetics_db::set_loadout(db, character_id, loadout);
    response.data["loadout"] = loadout;
    return response;
}

ApiResponse handleDeassignCosmetic(GameConfigCache& config_cache, const json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client)
{
    ApiResponse response;
    (void)config_cache;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string slot = json_helpers::json_string_or_empty(body, "slot");
    if (!is_valid_cosmetic_slot(slot)) {
        response.error = "unknown slot: " + slot;
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    json loadout = cosmetics_db::get_loadout(db, character_id);
    loadout.erase(slot);
    cosmetics_db::set_loadout(db, character_id, loadout);
    response.data["loadout"] = loadout;
    return response;
}

ApiResponse handleRefundPremiumItem(GameConfigCache& config_cache, const json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client)
{
    // Refunds revoke (rts_design.md §15.4/§15.8): the item is marked revoked and
    // cleared from any loadout slot; no Platinum is credited. Server-authoritative
    // and idempotent (a second call reports not_owned).
    ApiResponse response;
    (void)client;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    if (item_id.empty()) {
        response.error = "item_id required";
        return response;
    }
    const json item = cosmetics_db::find_item(config_cache.getCosmetics(), item_id);
    if (item.is_null()) {
        response.error = "unknown item: " + item_id;
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    if (!cosmetics_db::refund_cosmetic(db, character_id, item_id)) {
        response.data["result"] = "not_owned";
        response.data["owned"] = cosmetics_db::owned_cosmetics(db, character_id);
        response.data["loadout"] = cosmetics_db::get_loadout(db, character_id);
        return response;
    }
    response.data["result"] = "revoked";
    response.data["owned"] = cosmetics_db::owned_cosmetics(db, character_id);
    response.data["loadout"] = cosmetics_db::get_loadout(db, character_id);
    return response;
}

ApiResponse handleGetRetinue(GameConfigCache& config_cache, const json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    auto roster = retinue_db::load_retinue(db, character_id);
    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const retinue_db::recovery_settings rec = recovery_settings_for(config_cache, character_id);
    retinue_db::apply_recovery(db, roster, now, rec.multiplier, rec.max_recovery_hours);
    // The knight is the character itself, so its portrait resolves from the
    // owner's PFP (age-gated for the viewer); soldiers use their headshot.
    const bool viewer_adult = user_is_adult(username);
    visibility::viewer_context viewer = visibility::load_viewer_context(*username);
    viewer.character_id = character_id;
    std::string knight_display_name = display_name;
    if (auto identity = visibility::load_character_identity(character_id)) {
        knight_display_name =
            visibility::project_character_identity(viewer, *identity).value("display_name",
                                                                             display_name);
    }
    nlohmann::json members = nlohmann::json::array();
    for (const auto& m : roster) {
        nlohmann::json j = m.to_json();
        j["fieldable"] = (m.health + 1e-9 >= rec.min_deploy_hp);
        if (m.is_knight) {
            j["display_name"] = knight_display_name;
            j["portrait_url"] = resolve_avatar_url(character_id, viewer_adult);
        } else if (!m.headshot_id.empty()) {
            j["portrait_url"] = AvatarPool::headshot_url(m.headshot_id);
        } else {
            j["portrait_url"] = "";
        }
        members.push_back(std::move(j));
    }
    response.data["members"] = members;
    response.data["recovery"] = {
        {"max_recovery_hours", rec.max_recovery_hours},
        {"min_deploy_hp", rec.min_deploy_hp},
        {"multiplier", rec.multiplier}
    };

    // Retinue capacity is keyed to the manor level; the knight is free.
    int fiefdom_id = 0;
    int manor_level = 0;
    db << "SELECT id, manor_level FROM fiefdoms WHERE owner_id = ? LIMIT 1;"
       << character_id >> [&](int id, int ml) { fiefdom_id = id; manor_level = ml; };
    const int capacity = (fiefdom_id > 0) ? config_cache.getRetinueCapacity(manor_level) : 0;
    const int recruited = (fiefdom_id > 0)
        ? static_cast<int>(retinue_db::recruited_member_count(db, character_id)) : 0;
    response.data["capacity"] = {
        {"manor_level", manor_level},
        {"total", capacity},
        {"recruited", recruited},
        {"available", (capacity - recruited > 0) ? (capacity - recruited) : 0}
    };

    return response;
}

// Lists the current recruit market offers for a character's manor: the current
// hour cohort plus the previous hour's (still-hirable, one-hour grace). Offers
// are deterministic from (character_id, hour bucket), never stored.
ApiResponse handleListRecruitCandidates(GameConfigCache& config_cache, const json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    int fiefdom_id = 0;
    int manor_level = 0;
    db << "SELECT id, manor_level FROM fiefdoms WHERE owner_id = ? LIMIT 1;"
       << character_id >> [&](int id, int ml) { fiefdom_id = id; manor_level = ml; };
    if (fiefdom_id == 0) {
        response.error = "You need a manor before you can recruit a household.";
        return response;
    }

    // Identities already in the roster (knight included) seed the uniqueness
    // walk, so the displayed offers never duplicate a serving member.
    std::set<std::string> used_names;
    std::set<std::string> used_headshots;
    for (const auto& member : retinue_db::load_retinue(db, character_id)) {
        if (!member.display_name.empty()) used_names.insert(lower_ascii(member.display_name));
        if (!member.headshot_id.empty()) used_headshots.insert(member.headshot_id);
    }

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    int current_bucket = 0;
    int64_t next_refresh_at = 0;
    const std::string language = account_language_for_character(character_id);
    auto candidates = retinue_market::list_candidates(
        config_cache.getPlayerCombatants(), config_cache.getRetinueConfig(),
        character_id, now, manor_level, *g_text_manager, language,
        used_names, used_headshots, current_bucket, next_refresh_at);

    json arr = json::array();
    for (auto& c : candidates) {
        arr.push_back(c.to_json());
    }
    const int capacity = config_cache.getRetinueCapacity(manor_level);
    const int recruited = static_cast<int>(retinue_db::recruited_member_count(db, character_id));
    response.data["candidates"] = arr;
    response.data["current_bucket"] = current_bucket;
    response.data["next_refresh_at"] = next_refresh_at;
    response.data["manor_level"] = manor_level;
    response.data["capacity"] = {
        {"total", capacity}, {"recruited", recruited},
        {"available", (capacity - recruited > 0) ? (capacity - recruited) : 0}
    };
    return response;
}

// Hires a candidate from the market. The offer is validated structurally (known
// + unlocked class, in-range level, current/previous hour bucket, name from the
// class/sex pool, existing headshot for the sex), must be affordable (gold +
// materials from fiefdom stores), and the manor must have headroom. Name and
// headshot uniqueness are a generation-time property, not a server gate.
ApiResponse handleHireRecruit(GameConfigCache& config_cache, const json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }

    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    auto& db = Database::getInstance().gameDB();
    int fiefdom_id = 0;
    int manor_level = 0;
    db << "SELECT id, manor_level FROM fiefdoms WHERE owner_id = ? LIMIT 1;"
       << character_id >> [&](int id, int ml) { fiefdom_id = id; manor_level = ml; };
    if (fiefdom_id == 0) {
        response.error = "You need a manor before you can recruit a household.";
        return response;
    }

    recruit_candidate offer;
    offer.unit_class = json_helpers::json_string_or_empty(body, "unit_class");
    offer.display_name = json_helpers::json_string_or_empty(body, "display_name");
    offer.name_language = json_helpers::json_string_or_empty(body, "name_language");
    offer.gender = json_helpers::json_string_or_empty(body, "gender");
    offer.headshot_id = json_helpers::json_string_or_empty(body, "headshot_id");
    offer.level = body.value("level", 0);
    offer.hour_bucket = body.value("hour_bucket", -1);
    if (offer.unit_class.empty() || offer.display_name.empty() ||
        offer.gender.empty() || offer.level < 1 || offer.hour_bucket < 0) {
        response.error = "Missing or invalid recruit offer fields.";
        return response;
    }

    if (!retinue_market::is_valid_candidate(
            config_cache.getPlayerCombatants(), config_cache.getRetinueConfig(),
            manor_level, *g_text_manager, account_language_for_character(character_id),
            offer)) {
        response.error = "That offer has expired or was never made.";
        return response;
    }

    // Capacity check (the knight is free).
    const int capacity = config_cache.getRetinueCapacity(manor_level);
    const int recruited = static_cast<int>(retinue_db::recruited_member_count(db, character_id));
    if (recruited >= capacity) {
        response.error = "Your manor cannot house anyone else in your retinue.";
        return response;
    }

    // The hire fee is the class cost at the offered level.
    const auto& player_combatants = config_cache.getPlayerCombatants();
    if (!player_combatants.is_object() || !player_combatants.contains(offer.unit_class)) {
        response.error = "Unknown unit class.";
        return response;
    }
    const json fee = retinue_market::compute_recruit_fee_for(
        player_combatants[offer.unit_class], offer.level);

    // Pay the fee from the fungible fiefdom wallet, auto-importing any material
    // shortfalls with money (respecting per-resource import toggles). Same path
    // buildings use — gold and silver_pence are one wallet at pence_per_gold.
    if (!GameLogic::Validation::hasEnoughResources(config_cache.snapshot(), fiefdom_id, fee)) {
        response.error = "You cannot afford this candidate's fee (gold + materials).";
        return response;
    }
    GameLogic::ActionResult deduct_result;
    if (GameLogic::Validation::deductResources(config_cache.snapshot(), fiefdom_id, fee, deduct_result).status != GameLogic::ActionStatus::OK) {
        response.error = "You cannot afford this candidate's fee (gold + materials).";
        return response;
    }

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    auto member = retinue_db::hire_member(db, character_id, offer.display_name,
                                          offer.unit_class, offer.gender,
                                          offer.headshot_id, offer.level, now);
    response.data["member"] = member.to_json();
    response.data["fee"] = fee;
    response.data["capacity"] = {
        {"total", capacity}, {"recruited", recruited + 1},
        {"available", (capacity - recruited - 1 > 0) ? (capacity - recruited - 1) : 0}
    };
    return response;
}

// Reorders the roster by strict priority (funding + infirmary-bed order). The
// knight is always first (priority 0); `member_ids` lists the non-knight
// members in their new order (a full permutation of the current roster).
ApiResponse handleSetRetinuePriority(GameConfigCache& config_cache, const json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client)
{
    ApiResponse response;
    if (!username) {
        response.needs_auth = true;
        return response;
    }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }

    if (!body.contains("member_ids") || !body["member_ids"].is_array()) {
        response.error = "member_ids (an ordered array of member ids) is required.";
        return response;
    }
    std::vector<int64_t> ordered;
    for (const auto& v : body["member_ids"]) {
        if (v.is_number_integer()) ordered.push_back(v.get<int64_t>());
    }

    auto& db = Database::getInstance().gameDB();
    if (!retinue_db::reorder_priority(db, character_id, ordered)) {
        response.error = "member_ids must be exactly your current non-knight members, in your preferred order.";
        return response;
    }

    // Reflect the new ranking back so the client can re-render without refetch.
    auto roster = retinue_db::load_retinue(db, character_id);
    json members = json::array();
    for (const auto& m : roster) {
        members.push_back({{"id", m.id}, {"priority", m.priority}});
    }
    response.data["members"] = members;
    return response;
}

// ── Phase 5a: technology trees, forge orders, armory/storage, gear ─────────

// The character's fiefdom id (0 if none).
static int fiefdom_id_for_character(int64_t character_id) {
    auto& db = Database::getInstance().gameDB();
    int id = 0;
    db << "SELECT id FROM fiefdoms WHERE owner_id = ? LIMIT 1;" << character_id
       >> [&](int i) { id = i; };
    return id;
}

// True if a building row belongs to the given fiefdom.
static bool building_belongs_to_fiefdom(int64_t building_id, int fiefdom_id) {
    auto& db = Database::getInstance().gameDB();
    int n = 0;
    db << "SELECT COUNT(*) FROM fiefdom_buildings WHERE id = ? AND fiefdom_id = ?;"
       << building_id << fiefdom_id >> [&](int c) { n = c; };
    return n > 0;
}

// Reads a building's tech/order state (xp, learned nodes, active forge/training).
static void load_building_tech(int64_t building_id, double& xp, std::vector<std::string>& nodes,
                               std::string& forge_order, std::string& training) {
    auto& db = Database::getInstance().gameDB();
    db << "SELECT tech_xp, tech_nodes, forge_order, training FROM fiefdom_buildings WHERE id = ?;"
       << building_id
       >> [&](double xp_val, std::string node_json, std::string fo, std::string tr) {
           xp = xp_val;
           forge_order = std::move(fo);
           training = std::move(tr);
           try {
               auto arr = json_helpers::parse_json_array_or_empty(node_json);
               if (arr.is_array()) {
                   for (auto& n : arr) if (n.is_string()) nodes.push_back(n.get<std::string>());
               }
           } catch (...) {}
       };
}

// The building type config object for a placed building (by its current name).
static json building_type_config(GameConfigCache& config_cache, const std::string& type_id) {
    const auto building_types_cfg = config_cache.getFiefdomBuildingTypes();
    for (const auto& obj : *building_types_cfg) {
        if (obj.is_object() && obj.contains(type_id)) return obj[type_id];
    }
    return json::object();
}

ApiResponse handleGetTechTrees(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    auto& db = Database::getInstance().gameDB();

    response.data["trees"] = config_cache.getTechTreesConfig().value("trees", json::object());

    json buildings = json::array();
    if (fiefdom_id > 0) {
        // Buildings that carry a tech tree, with their xp / learned nodes /
        // active forge + training state.
        db << "SELECT id, name, level, tech_xp, tech_nodes, forge_order, training "
              "FROM fiefdom_buildings WHERE fiefdom_id = ? AND level >= 1;"
           << fiefdom_id
           >> [&](int64_t bid, std::string name, int level, double xp, std::string nodes,
                  std::string forge_order, std::string training) {
               const json cfg = building_type_config(config_cache, name);
               if (!cfg.is_object() || !cfg.contains("tech_trees")) return;
               json b = json::object();
               b["id"] = bid;
               b["name"] = name;
               b["level"] = level;
               b["tech_trees"] = cfg.value("tech_trees", json::array());
               b["tech_xp"] = xp;
               try {
                   b["tech_nodes"] = json_helpers::parse_json_array_or_empty(nodes);
               } catch (...) { b["tech_nodes"] = json::array(); }
               b["forge_order"] = forge_order.empty() ? json() : json_helpers::parse_json_or(forge_order, nlohmann::json());
               b["training"] = training.empty() ? json() : json_helpers::parse_json_or(training, nlohmann::json());
               buildings.push_back(std::move(b));
           };
    }
    response.data["buildings"] = buildings;
    return response;
}

ApiResponse handleLearnTechNode(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }

    const int64_t building_id = body.value("building_id", 0LL);
    const std::string node_id = json_helpers::json_string_or_empty(body, "node_id");
    if (building_id == 0 || node_id.empty()) {
        response.error = "building_id and node_id are required.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    if (!building_belongs_to_fiefdom(building_id, fiefdom_id)) {
        response.error = "Building does not belong to your fiefdom.";
        return response;
    }

    std::string bname;
    db << "SELECT name FROM fiefdom_buildings WHERE id = ?;" << building_id
       >> [&](std::string n) { bname = std::move(n); };
    const json cfg = building_type_config(config_cache, bname);
    if (!cfg.contains("tech_trees")) {
        response.error = "This building has no technology tree.";
        return response;
    }
    const auto& trees_root = config_cache.getTechTreesConfig().value("trees", json::object());
    for (const auto& tree_id : cfg["tech_trees"]) {
        const std::string tid = tree_id.get<std::string>();
        if (!trees_root.contains(tid)) continue;
        const auto& tree = trees_root[tid];
        if (!tree.contains("nodes")) continue;
        for (const auto& node : tree["nodes"]) {
            if (!node.is_object() || node.value("id", "") != node_id) continue;

            double xp = 0;
            std::vector<std::string> nodes;
            std::string forge_order, training;
            load_building_tech(building_id, xp, nodes, forge_order, training);

            const int cost = node.value("xp_cost", 0);
            if (xp + 1e-9 < cost) {
                response.error = "Not enough technology XP for this node.";
                return response;
            }
            for (const auto& prereq : node.value("prerequisites", json::array())) {
                if (std::find(nodes.begin(), nodes.end(), prereq.get<std::string>()) == nodes.end()) {
                    response.error = "Prerequisite nodes not learned.";
                    return response;
                }
            }
            if (std::find(nodes.begin(), nodes.end(), node_id) != nodes.end()) {
                response.error = "Node already learned.";
                return response;
            }

            nodes.push_back(node_id);
            json node_json = json::array();
            for (const auto& n : nodes) node_json.push_back(n);
            db << "UPDATE fiefdom_buildings SET tech_xp = ?, tech_nodes = ? WHERE id = ?;"
               << (xp - cost) << node_json.dump() << building_id;
            response.data["node_id"] = node_id;
            response.data["tech_xp"] = xp - cost;
            response.data["tech_nodes"] = node_json;
            return response;
        }
    }
    response.error = "Unknown technology node for this building.";
    return response;
}

ApiResponse handleStartForgeOrder(GameConfigCache& config_cache, const json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }

    const int64_t building_id = body.value("building_id", 0LL);
    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    if (building_id == 0 || item_id.empty()) {
        response.error = "building_id and item_id are required.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    if (!building_belongs_to_fiefdom(building_id, fiefdom_id)) {
        response.error = "Building does not belong to your fiefdom.";
        return response;
    }

    const auto& items_root = config_cache.getEquipmentConfig().value("items", json::object());
    if (!items_root.contains(item_id)) {
        response.error = "Unknown equipment item.";
        return response;
    }
    const json& item_cfg = items_root[item_id];
    if (!item_cfg.contains("craft")) {
        response.error = "This item cannot be forged at the manor.";
        return response;
    }
    const json craft = item_cfg["craft"];
    const std::string required_node = craft.value("tech_node", "");

    std::string bname;
    db << "SELECT name FROM fiefdom_buildings WHERE id = ?;" << building_id
       >> [&](std::string n) { bname = std::move(n); };
    const json cfg = building_type_config(config_cache, bname);
    const int max_orders = cfg.value("max_concurrent_orders", 1);

    double xp = 0;
    std::vector<std::string> nodes;
    std::string forge_order, training;
    load_building_tech(building_id, xp, nodes, forge_order, training);

    // One active forge order per building by default (config max_concurrent_orders).
    int active_orders = forge_order.empty() ? 0 : 1;
    if (active_orders >= max_orders) {
        response.error = "This building already has an active forge order.";
        return response;
    }
    if (!required_node.empty() &&
        std::find(nodes.begin(), nodes.end(), required_node) == nodes.end()) {
        response.error = "The recipe for this item has not been learned.";
        return response;
    }

    // Armory headroom for the finished item (player-initiated add is capped).
    const int armory_capacity = config_cache.getRetinueConfig().value("armory_capacity", 100);
    const int item_slots = item_cfg.value("armory_slots", 1);
    int used_slots = 0;
    {
        std::vector<std::string> armory_items;
        db << "SELECT item_id FROM fiefdom_armory WHERE fiefdom_id = ?;" << fiefdom_id
           >> [&](std::string it) { armory_items.push_back(it); };
        for (const auto& it : armory_items) {
            if (items_root.contains(it)) used_slots += items_root[it].value("armory_slots", 1);
        }
    }
    if (used_slots + item_slots > armory_capacity) {
        response.error = "Your armory cannot store another forged item.";
        return response;
    }

    // Pay forge materials (fungible money, auto-import honoring import toggles).
    const json materials = craft.value("materials", json::object());
    if (!materials.empty()) {
        if (!GameLogic::Validation::hasEnoughResources(config_cache.snapshot(), fiefdom_id, materials)) {
            response.error = "You cannot afford the forge materials.";
            return response;
        }
        GameLogic::ActionResult deduct_result;
        GameLogic::Validation::deductResources(config_cache.snapshot(), fiefdom_id, materials, deduct_result);
    }

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    const double duration_hours = craft.value("duration_hours", 1.0);
    json order = {{"item_id", item_id}, {"start_ts", now}, {"duration_hours", duration_hours}};
    db << "UPDATE fiefdom_buildings SET forge_order = ? WHERE id = ?;"
       << order.dump() << building_id;
    response.data["forge_order"] = order;
    return response;
}

ApiResponse handleGetRetinueGear(GameConfigCache& config_cache, const json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    auto& db = Database::getInstance().gameDB();
    const auto& items_root = config_cache.getEquipmentConfig().value("items", json::object());
    const double sell_discount = config_cache.getRetinueConfig().value("sell_discount", 0.25);

    json armory = json::array();
    if (fiefdom_id > 0) {
        db << "SELECT id, item_id, member_id, created_at FROM fiefdom_armory "
              "WHERE fiefdom_id = ? ORDER BY id ASC;"
           << fiefdom_id
           >> [&](int64_t aid, std::string item_id, int64_t member_id, int64_t created_at) {
               json a = json::object();
               a["id"] = aid;
               a["item_id"] = item_id;
               a["member_id"] = member_id;
               a["created_at"] = created_at;
               if (items_root.contains(item_id)) {
                   a["item"] = items_root[item_id];
                   a["sell_value"] = items_root[item_id].value("base_value", 0.0) * sell_discount;
               }
               armory.push_back(std::move(a));
           };
    }
    json storage = json::array();
    if (fiefdom_id > 0) {
        db << "SELECT item_id, count FROM fiefdom_storage WHERE fiefdom_id = ? ORDER BY item_id ASC;"
           << fiefdom_id
           >> [&](std::string item_id, int count) {
               json s = json::object();
               s["item_id"] = item_id;
               s["count"] = count;
               if (config_cache.getItemsConfig().value("items", json::object()).contains(item_id)) {
                   s["item"] = config_cache.getItemsConfig()["items"][item_id];
               }
               storage.push_back(std::move(s));
           };
    }
    response.data["armory"] = armory;
    response.data["storage"] = storage;
    return response;
}

ApiResponse handleEquipGear(GameConfigCache& config_cache, const json& body,
                            const std::optional<std::string>& username,
                            const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const int64_t armory_id = body.value("armory_id", 0LL);
    const int64_t member_id = body.value("member_id", 0LL);
    if (armory_id == 0 || member_id == 0) {
        response.error = "armory_id and member_id are required.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();

    // The armory item must be yours and un-equipped.
    std::string item_id;
    int64_t current_member = 0;
    db << "SELECT item_id, member_id FROM fiefdom_armory WHERE id = ? AND fiefdom_id = ?;"
       << armory_id << fiefdom_id
       >> [&](std::string it, int64_t m) { item_id = it; current_member = m; };
    if (item_id.empty()) { response.error = "Armory item not found."; return response; }
    if (current_member != 0) { response.error = "That item is already equipped."; return response; }

    // The member must be yours.
    int owned = 0;
    db << "SELECT COUNT(*) FROM retinue_members WHERE id = ? AND character_id = ?;"
       << member_id << character_id >> [&](int c) { owned = c; };
    if (owned == 0) { response.error = "Member does not belong to you."; return response; }

    int mlvl = 0;
    std::string mclass;
    db << "SELECT level, unit_class FROM retinue_members WHERE id = ?;" << member_id
       >> [&](int l, std::string cls) { mlvl = l; mclass = cls; };

    const auto& items_root = config_cache.getEquipmentConfig().value("items", json::object());
    if (!items_root.contains(item_id)) { response.error = "Unknown item."; return response; }
    const json& item_cfg = items_root[item_id];
    if (item_cfg.value("requires_level", 1) > mlvl) {
        response.error = "This item requires a higher member level.";
        return response;
    }
    const auto allowed = item_cfg.value("allowed_classes", json::array());
    if (!allowed.empty()) {
        bool ok = false;
        for (const auto& cls : allowed) if (cls.get<std::string>() == mclass) ok = true;
        if (!ok) { response.error = "This item cannot be used by that unit class."; return response; }
    }
    const std::string slot = item_cfg.value("slot", "weapon");

    // Read the member's equipment map FIRST so a displaced item (already in this
    // slot) can be returned to the armory before the new one takes its place.
    std::string equip_json;
    db << "SELECT equipment FROM retinue_members WHERE id = ?;" << member_id
       >> [&](std::string e) { equip_json = std::move(e); };
    json equip = json_helpers::parse_json_object_or_empty(equip_json);

    // If the slot is occupied, the old item stops being equipped: clear its
    // armory member_id so it can be re-equipped or sold again.
    if (equip.contains(slot) && equip[slot].is_string()) {
        const std::string displaced = equip[slot].get<std::string>();
        db << "UPDATE fiefdom_armory SET member_id = NULL "
              "WHERE fiefdom_id = ? AND item_id = ? AND member_id = ?;"
           << fiefdom_id << displaced << member_id;
    }

    db << "UPDATE fiefdom_armory SET member_id = ? WHERE id = ?;" << member_id << armory_id;
    equip[slot] = item_id;
    db << "UPDATE retinue_members SET equipment = ? WHERE id = ?;" << equip.dump() << member_id;

    response.data["member_id"] = member_id;
    response.data["slot"] = slot;
    response.data["item_id"] = item_id;
    return response;
}

ApiResponse handleDeassignGear(GameConfigCache& config_cache, const json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const int64_t member_id = body.value("member_id", 0LL);
    const std::string slot = json_helpers::json_string_or_empty(body, "slot");
    if (member_id == 0 || slot.empty()) {
        response.error = "member_id and slot are required.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    int owned = 0;
    db << "SELECT COUNT(*) FROM retinue_members WHERE id = ? AND character_id = ?;"
       << member_id << character_id >> [&](int c) { owned = c; };
    if (owned == 0) { response.error = "Member does not belong to you."; return response; }

    std::string equip_json;
    db << "SELECT equipment FROM retinue_members WHERE id = ?;" << member_id
       >> [&](std::string e) { equip_json = std::move(e); };
    json equip = json_helpers::parse_json_object_or_empty(equip_json);
    if (!equip.contains(slot) || !equip[slot].is_string()) {
        response.error = "That slot is empty.";
        return response;
    }
    const std::string item_id = equip[slot].get<std::string>();
    equip.erase(slot);

    // Hand the item back to the armory.
    db << "UPDATE fiefdom_armory SET member_id = NULL WHERE fiefdom_id = ? AND item_id = ? AND member_id = ?;"
       << fiefdom_id << item_id << member_id;
    db << "UPDATE retinue_members SET equipment = ? WHERE id = ?;" << equip.dump() << member_id;

    response.data["member_id"] = member_id;
    response.data["slot"] = slot;
    response.data["item_id"] = item_id;
    return response;
}

ApiResponse handleSellItem(GameConfigCache& config_cache, const json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const std::string kind = json_helpers::json_string_or_empty(body, "kind");   // "armory" | "storage"
    const int64_t armory_id = body.value("armory_id", 0LL);
    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    if (kind != "armory" && kind != "storage") {
        response.error = "kind must be 'armory' or 'storage'.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    const double sell_discount = config_cache.getRetinueConfig().value("sell_discount", 0.25);
    const auto& eq_items = config_cache.getEquipmentConfig().value("items", json::object());
    const auto& gen_items = config_cache.getItemsConfig().value("items", json::object());

    double value_gold = 0.0;
    if (kind == "armory") {
        if (armory_id == 0) { response.error = "armory_id required."; return response; }
        std::string it;
        int64_t holder = 0;
        db << "SELECT item_id, member_id FROM fiefdom_armory WHERE id = ? AND fiefdom_id = ?;"
           << armory_id << fiefdom_id
           >> [&](std::string i, int64_t m) { it = i; holder = m; };
        if (it.empty()) { response.error = "Armory item not found."; return response; }
        if (holder != 0) { response.error = "Sell items must be unequipped first."; return response; }
        if (eq_items.contains(it)) value_gold = eq_items[it].value("base_value", 0.0) * sell_discount;
        db << "DELETE FROM fiefdom_armory WHERE id = ?;" << armory_id;
    } else {
        if (item_id.empty()) { response.error = "item_id required."; return response; }
        if (gen_items.contains(item_id)) value_gold = gen_items[item_id].value("base_value", 0.0) * sell_discount;
        db << "UPDATE fiefdom_storage SET count = count - 1 WHERE fiefdom_id = ? AND item_id = ?;"
           << fiefdom_id << item_id;
        db << "DELETE FROM fiefdom_storage WHERE fiefdom_id = ? AND item_id = ? AND count <= 0;"
           << fiefdom_id << item_id;
    }
    if (value_gold > 0.0) {
        db << "UPDATE fiefdoms SET gold = gold + ? WHERE id = ?;" << value_gold << fiefdom_id;
    }
    response.data["gold"] = value_gold;
    return response;
}

ApiResponse handleBuyGearCity(GameConfigCache& config_cache, const json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    if (item_id.empty()) { response.error = "item_id is required."; return response; }

    const auto& items_root = config_cache.getEquipmentConfig().value("items", json::object());
    if (!items_root.contains(item_id)) { response.error = "Unknown equipment item."; return response; }
    const json& item_cfg = items_root[item_id];
    const double city_price = item_cfg.value("city_price", 0.0);
    if (city_price <= 0.0) { response.error = "This item is not sold in the city."; return response; }

    // Armory headroom (a city purchase is a player-initiated add: capped).
    const int armory_capacity = config_cache.getRetinueConfig().value("armory_capacity", 100);
    const int item_slots = item_cfg.value("armory_slots", 1);
    int used_slots = 0;
    auto& db = Database::getInstance().gameDB();
    {
        std::vector<std::string> armory_items;
        db << "SELECT item_id FROM fiefdom_armory WHERE fiefdom_id = ?;" << fiefdom_id
           >> [&](std::string it) { armory_items.push_back(it); };
        for (const auto& it : armory_items) {
            if (items_root.contains(it)) used_slots += items_root[it].value("armory_slots", 1);
        }
    }
    if (used_slots + item_slots > armory_capacity) {
        response.error = "Your armory cannot store another purchased item.";
        return response;
    }

    // Pay the city markup (fungible money path). Extremely expensive by design —
    // a diagetic bypass for lords who skip their own blacksmith.
    const json cost = {{"gold", city_price}};
    if (!GameLogic::Validation::hasEnoughResources(config_cache.snapshot(), fiefdom_id, cost)) {
        response.error = "You cannot afford this item in the city.";
        return response;
    }
    GameLogic::ActionResult deduct_result;
    GameLogic::Validation::deductResources(config_cache.snapshot(), fiefdom_id, cost, deduct_result);

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    db << "INSERT INTO fiefdom_armory (fiefdom_id, item_id, member_id, created_at) "
          "VALUES (?, ?, NULL, ?);"
       << fiefdom_id << item_id << now;
    response.data["item_id"] = item_id;
    response.data["armory_id"] = db.last_insert_rowid();
    response.data["gold"] = city_price;
    return response;
}

ApiResponse handleHireTeacher(GameConfigCache& config_cache, const json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const int64_t building_id = body.value("building_id", 0LL);
    if (building_id == 0) { response.error = "building_id is required."; return response; }
    auto& db = Database::getInstance().gameDB();
    if (!building_belongs_to_fiefdom(building_id, fiefdom_id)) {
        response.error = "Building does not belong to your fiefdom.";
        return response;
    }
    std::string bname;
    db << "SELECT name FROM fiefdom_buildings WHERE id = ?;" << building_id
       >> [&](std::string n) { bname = std::move(n); };
    if (!building_type_config(config_cache, bname).contains("tech_trees")) {
        response.error = "This building has no technology tree.";
        return response;
    }
    double xp = 0;
    std::vector<std::string> nodes;
    std::string forge_order, training;
    load_building_tech(building_id, xp, nodes, forge_order, training);
    if (!training.empty()) {
        response.error = "This building is already training.";
        return response;
    }

    const auto train = config_cache.getRetinueConfig().value("training", json::object());
    const double cost_gold = train.value("teacher_gold_cost", 20.0);
    const double grant_xp = train.value("teacher_xp_grant", 50.0);
    const double hours = train.value("teacher_duration_hours", 4.0);

    const json cost = {{"gold", cost_gold}};
    if (cost_gold > 0.0 &&
        !GameLogic::Validation::hasEnoughResources(config_cache.snapshot(), fiefdom_id, cost)) {
        response.error = "You cannot afford a teacher.";
        return response;
    }
    if (cost_gold > 0.0) {
        GameLogic::ActionResult deduct_result;
        GameLogic::Validation::deductResources(config_cache.snapshot(), fiefdom_id, cost, deduct_result);
    }

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    json tr = {{"grant_xp", grant_xp}, {"start_ts", now}, {"duration_hours", hours}};
    db << "UPDATE fiefdom_buildings SET training = ? WHERE id = ?;" << tr.dump() << building_id;
    response.data["training"] = tr;
    return response;
}

ApiResponse handleApplyBookItem(GameConfigCache& config_cache, const json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client)
{
    ApiResponse response;
    if (!username) { response.needs_auth = true; return response; }
    int64_t character_id = 0;
    std::string display_name;
    if (!verify_character_ownership(body, username, character_id, display_name)) {
        response.error = "Character does not belong to this user";
        return response;
    }
    const int fiefdom_id = fiefdom_id_for_character(character_id);
    if (fiefdom_id == 0) { response.error = "You need a manor."; return response; }
    const int64_t building_id = body.value("building_id", 0LL);
    const std::string item_id = json_helpers::json_string_or_empty(body, "item_id");
    if (building_id == 0 || item_id.empty()) {
        response.error = "building_id and item_id are required.";
        return response;
    }
    auto& db = Database::getInstance().gameDB();
    if (!building_belongs_to_fiefdom(building_id, fiefdom_id)) {
        response.error = "Building does not belong to your fiefdom.";
        return response;
    }
    std::string bname;
    db << "SELECT name FROM fiefdom_buildings WHERE id = ?;" << building_id
       >> [&](std::string n) { bname = std::move(n); };
    if (!building_type_config(config_cache, bname).contains("tech_trees")) {
        response.error = "This building has no technology tree.";
        return response;
    }

    const auto& gen_items = config_cache.getItemsConfig().value("items", json::object());
    if (!gen_items.contains(item_id)) { response.error = "Unknown item."; return response; }
    const json& icfg = gen_items[item_id];
    const double grant_xp = icfg.value("xp_grant", 0.0);
    const double hours = icfg.value("training_duration_hours", 0.0);
    if (grant_xp <= 0.0 || hours <= 0.0) {
        response.error = "That item is not a training item.";
        return response;
    }

    int have = 0;
    db << "SELECT count FROM fiefdom_storage WHERE fiefdom_id = ? AND item_id = ?;"
       << fiefdom_id << item_id >> [&](int c) { have = c; };
    if (have < 1) { response.error = "You do not have that item."; return response; }

    double xp = 0;
    std::vector<std::string> nodes;
    std::string forge_order, training;
    load_building_tech(building_id, xp, nodes, forge_order, training);
    if (!training.empty()) {
        response.error = "This building is already training.";
        return response;
    }

    db << "UPDATE fiefdom_storage SET count = count - 1 WHERE fiefdom_id = ? AND item_id = ?;"
       << fiefdom_id << item_id;
    db << "DELETE FROM fiefdom_storage WHERE fiefdom_id = ? AND item_id = ? AND count <= 0;"
       << fiefdom_id << item_id;

    const int64_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    json tr = {{"grant_xp", grant_xp}, {"start_ts", now}, {"duration_hours", hours}};
    db << "UPDATE fiefdom_buildings SET training = ? WHERE id = ?;" << tr.dump() << building_id;
    response.data["training"] = tr;
    response.data["item_id"] = item_id;
    return response;
}

void handleApiRequest(GameConfigCache& config_cache, auto* res, auto* req,
                      avatar_runtime& avatar_services) {
    // Extract req data NOW while req is still valid (uWS only guarantees req
    // lifetime during the synchronous handler call — the onData callback fires
    // later when the POST body arrives, at which point req may be freed).
    std::string endpoint = extractEndpointName(req->getUrl());
    ClientInfo client = parseClientHeaders(req);
    std::string ip_address = std::string(client.real_ip);
    std::string authorization = std::string(req->getHeader("authorization"));
    std::string cookie_header = std::string(req->getHeader("cookie"));
    std::string user_agent = std::string(req->getHeader("user-agent"));

    // uWS requires an abort handler when using onData. One shared flag lets the
    // asynchronous avatar completion skip a response after a client abort.
    auto aborted = std::make_shared<std::atomic<bool>>(false);
    res->onAborted([aborted]() { aborted->store(true, std::memory_order_relaxed); });

    std::string buffer;
    res->onData([res, endpoint = std::move(endpoint), client = std::move(client),
                 ip_address = std::move(ip_address), authorization = std::move(authorization),
                 cookie_header = std::move(cookie_header), user_agent = std::move(user_agent),
                 buffer = std::move(buffer),
                 aborted, too_large = false, &config_cache, &avatar_services]
                (std::string_view data, bool isLast) mutable {
        if (too_large) return;
        if (buffer.size() + data.size() > kMaxApiRequestBodyBytes) {
            too_large = true;
            ApiResponse response;
            response.error = "request_too_large";
            sendJsonResponse(res, response);
            return;
        }
        buffer += data;
        if (!isLast) return;

        auto respond = [res, aborted](ApiResponse response) {
            increment_request_count();
            if (!g_loop_dispatcher) return;
            g_loop_dispatcher->post([res, aborted, response = std::move(response)]() mutable {
                if (!aborted->load(std::memory_order_relaxed)) {
                    sendJsonResponse(res, response);
                }
            });
        };

        // Avatar upload completes through its own deferred path and needs the
        // uWS response handle, so authenticate and start it on the loop. Token
        // validation is in-memory; the upload body itself runs on the avatar
        // thread pool.
        if (endpoint == "uploadCharacterAvatar") {
            json upload_body;
            try {
                upload_body = json::parse(buffer, nullptr, true, true, true);
            } catch (const json::exception& e) {
                ApiResponse response;
                response.error = std::string("Invalid JSON: ") + e.what();
                respond(response);
                return;
            }
            json upload_auth_object;
            if (upload_body.contains("auth") && upload_body["auth"].is_object()) {
                upload_auth_object = upload_body["auth"];
            }
            AuthResult upload_auth = handleAuth(endpoint, upload_auth_object, authorization,
                                                cookie_header, ip_address, user_agent);
            if (!upload_auth.isOk()) {
                ApiResponse response;
                response.needs_auth = upload_auth.needs_auth;
                response.auth_failed = upload_auth.auth_failed;
                response.http_status = upload_auth.http_status;
                response.no_store = upload_auth.no_store;
                if (upload_auth.error) response.error = *upload_auth.error;
                respond(response);
                return;
            }
            increment_request_count();
            handle_upload_character_avatar_async(
                upload_body, upload_auth.username, res, aborted, avatar_services);
            return;
        }

        if (!g_http_pool) {
            ApiResponse response;
            response.error = "server_busy";
            response.http_status = 503;
            respond(response);
            return;
        }

        auto work = [endpoint = std::move(endpoint), client = std::move(client),
                     ip_address = std::move(ip_address), authorization = std::move(authorization),
                     cookie_header = std::move(cookie_header), user_agent = std::move(user_agent),
                     buffer = std::move(buffer), respond,
                     &config_cache, &avatar_services]() mutable {
            json body;
            json auth_object;
            try {
                body = json::parse(buffer, nullptr, true, true, true);
                if (body.contains("auth") && body["auth"].is_object()) {
                    auth_object = body["auth"];
                }

                // Cookie-based auth endpoints. Refresh and logout are public:
                // they authenticate with the HttpOnly refresh cookie.
                if (endpoint == "authRefresh") {
                    respond(handleAuthRefresh(config_cache, body, client, cookie_header));
                    return;
                }
                if (endpoint == "authLogout") {
                    respond(handleAuthLogout(cookie_header));
                    return;
                }

                if (PUBLIC_ENDPOINTS.count(endpoint)) {
                    ApiResponse response;
                    if (endpoint == "createAccount") {
                        response = handleCreateAccount(config_cache, body, std::nullopt, client);
                    } else if (endpoint == "getRegistrationConfig") {
                        response = handleGetRegistrationConfig(config_cache, body, std::nullopt,
                                                               client);
                    } else if (endpoint == "getTexts") {
                        response = handleGetTexts(config_cache, body, std::nullopt, client);
                    } else if (endpoint == "getUITextures") {
                        response = handleGetUITextures(config_cache, body, std::nullopt, client);
                    }
                    respond(response);
                    return;
                }

                AuthResult auth_result = handleAuth(endpoint, auth_object, authorization,
                                                    cookie_header, ip_address, user_agent);
                if (!auth_result.isOk()) {
                    ApiResponse response;
                    response.needs_auth = auth_result.needs_auth;
                    response.auth_failed = auth_result.auth_failed;
                    response.http_status = auth_result.http_status;
                    response.no_store = auth_result.no_store;
                    if (auth_result.error) response.error = *auth_result.error;
                    respond(response);
                    return;
                }

                if (endpoint == "authLogoutAll") {
                    respond(handleAuthLogoutAll(auth_result.account_id));
                    return;
                }
                if (endpoint == "authChangePassword") {
                    respond(handleAuthChangePassword(
                        body, auth_result.username.value_or(""), auth_result.account_id,
                        auth_result.session_id));
                    return;
                }
                if (endpoint == "authSessions") {
                    respond(handleAuthSessions(auth_result.account_id, auth_result.session_id));
                    return;
                }
                if (endpoint == "authRevokeSession") {
                    respond(handleAuthRevokeSession(body, auth_result.account_id,
                                                    auth_result.session_id));
                    return;
                }
                if (endpoint == "removeCustomAvatar") {
                    respond(handle_remove_custom_avatar(
                        body, auth_result.username, avatar_services));
                    return;
                }

                auto handlers = getEndpointHandlers(config_cache);
                if (handlers.count(endpoint)) {
                    ApiResponse response = handlers[endpoint](
                        config_cache, body, auth_result.username, client);
                    if (auth_result.access_token) {
                        response.session = api_session{*auth_result.access_token};
                    }
                    if (endpoint == "login") {
                        if (auth_result.refresh_token) response.refresh_token = *auth_result.refresh_token;
                        response.no_store = true;
                    }
                    respond(response);
                } else {
                    ApiResponse error_response;
                    error_response.error = "Unknown endpoint: " + endpoint;
                    respond(error_response);
                }
            } catch (const json::exception& e) {
                log_error(endpoint, std::string("JSON parse error: type=") + typeid(e).name() +
                                       " what=" + e.what());
                ApiResponse error_response;
                error_response.error = std::string("Invalid JSON: ") + e.what();
                respond(error_response);
            } catch (const std::exception& e) {
                log_error(endpoint, std::string("type=") + typeid(e).name() + " what=" + e.what());
                ApiResponse error_response;
                error_response.error = e.what();
                respond(error_response);
            } catch (...) {
                log_error(endpoint, "Unknown exception (not a std::exception)");
                ApiResponse error_response;
                error_response.error = "Internal server error";
                respond(error_response);
            }
        };

        if (!g_http_pool->post(std::move(work))) {
            ApiResponse response;
            response.error = "server_busy";
            response.http_status = 503;
            respond(response);
        }
    });
}

// Runs a tick-exact combat replay recorded to `combat_replays/` (M10/D27):
// constructs the match from the recorded config, injects the command/ready log
// at its recorded ticks, runs the battle synchronously, and compares the final
// state hash. Returns 0 on match (or if the record carries no expected hash),
// 2 on mismatch, 1 on load error.
int run_combat_replay(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        std::cerr << "combat replay: cannot open " << file << std::endl;
        return 1;
    }
    json rec;
    try {
        in >> rec;
    } catch (const std::exception& e) {
        std::cerr << "combat replay: bad JSON (" << e.what() << ")" << std::endl;
        return 1;
    }

    combat::combat_match_config config;
    config.seed = rec.value("seed", 0u);
    config.ruleset = rec.value("ruleset", json::object());
    config.map_metadata = rec.value("map", json::object());
    config.player_combatants = rec.value("player_combatants", json::object());
    config.enemy_combatants = rec.value("enemy_combatants", json::object());
    config.structures = rec.value("structures", json::object());
    config.formations = rec.value("formations", json::object());
    config.profiles = rec.value("profiles", json::object());
    config.rewards = rec.value("rewards", json::object());
    config.opportunity = rec.value("opportunity", json::object());
    for (const auto& w : rec.value("warband", json::array())) {
        combat::warband_spawn_entry e;
        e.unit_class = w.value("unit_class", "");
        e.level = w.value("level", 1);
        e.count = w.value("count", 0);
        e.group = w.value("group", "");
        e.tactic = w.value("tactic", "");
        e.aggro_model = w.value("aggro_model", "");
        config.warband.push_back(std::move(e));
    }

    auto match = std::make_shared<combat::combat_match>(
        rec.value("match_id", std::string("replay")), "REPLAY",
        rec.value("mode", std::string("pve")), std::move(config));

    for (const auto& p : rec.value("players", json::array())) {
        std::vector<combat::retinue_member_snapshot> retinue;
        for (const auto& m : p.value("retinue", json::array())) {
            combat::retinue_member_snapshot s;
            s.member_id = m.value("member_id", static_cast<int64_t>(0));
            s.display_name = m.value("display_name", "");
            s.unit_class = m.value("unit_class", "");
            s.level = m.value("level", 1);
            s.is_knight = m.value("is_knight", false);
            s.health = m.value("health", 100.0);
            retinue.push_back(std::move(s));
        }
        if (!match->add_player(p.value("player_id", static_cast<int64_t>(0)),
                               p.value("display_name", ""), retinue)) {
            std::cerr << "combat replay: could not add recorded player" << std::endl;
            return 1;
        }
    }

    std::vector<json> commands;
    for (const auto& c : rec.value("commands", json::array())) commands.push_back(c);
    std::vector<json> ready;
    for (const auto& r : rec.value("ready", json::array())) ready.push_back(r);
    match->set_scripted_input(std::move(commands), std::move(ready));

    match->run_battle([](const combat::combat_message&) {},
                      [](const combat::combat_match&) {});
    const uint64_t actual = match->state_hash();
    const uint64_t expected = rec.value("state_hash", static_cast<uint64_t>(0));
    std::cout << "REPLAY winner=" << match->winner() << " state_hash=" << actual
              << " expected=" << expected << std::endl;
    if (expected != 0 && actual != expected) {
        std::cerr << "combat replay: state hash mismatch" << std::endl;
        return 2;
    }
    return 0;
}

void print_usage(const char* program_name) {
    std::cout << "Usage: " << program_name << " [OPTIONS]" << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  --content PATH             Asset root holding config/, images/, text/ (default: .)" << std::endl;
    std::cout << "  --db-dir PATH              Deprecated; ignored (use RAVENEST_*_DB_URL)" << std::endl;
    std::cout << "  --text-dir PATH            Text directory (default: <content>/text)" << std::endl;
    std::cout << "  --port PORT                Port to bind (default: 2290)" << std::endl;
    std::cout << "  --combat-sim-threads N     Realtime combat simulation worker threads (default: CPU count, capped 64)" << std::endl;
    std::cout << "  --combat-seed N            Fixed combat RNG seed (reproducible matches; default: random)" << std::endl;
    std::cout << "  --combat-replay-dir DIR     Write tick-exact match replays to DIR (default: off)" << std::endl;
    std::cout << "  --combat-replay FILE        Re-run a recorded match, print its state hash, exit" << std::endl;
    std::cout << "  --shutdown-after-ms N       Gracefully stop after N ms (0 = wait for a signal)" << std::endl;
    std::cout << "  --init-db                  Initialize all database tables and indexes, then exit" << std::endl;
    std::cout << "  --create-tables            Create all database tables, then exit" << std::endl;
    std::cout << "  --ensure-indexes           Ensure all indexes exist, then exit" << std::endl;
    std::cout << "  --test-num-requests N      Exit after N requests (agent test mode)" << std::endl;
    std::cout << "  --test-timeout-seconds M    Exit after M seconds (agent test mode)" << std::endl;
    std::cout << "  --verbose                  Enable verbose logging" << std::endl;
    std::cout << "  --quiet                    Minimal logging" << std::endl;
    std::cout << "  -h, --help                 Show this help message" << std::endl;
    std::cout << std::endl;
    std::cout << "Environment:" << std::endl;
    std::cout << "  RAVENEST_CORS_ORIGINS      Comma-separated browser origins allowed by CORS" << std::endl;
    std::cout << "                             (default: *; no cookies are used by the API)" << std::endl;
}

// Serves a file from `root` (relative to the server working directory) for a
// URL starting with `prefix`. Validation happens on the loop; the read runs on
// the dedicated file pool and the response is completed through the loop
// dispatcher. Guards against path traversal and maps the image extensions we
// accept (png/jpg/jpeg/webp/avif) to their MIME types.
template <typename Res>
static void serve_image_subtree(Res* res, const std::string& url,
                                const std::string& prefix, const std::string& root) {
    std::string relative = url.substr(prefix.length());
    if (relative.empty() || relative.find("..") != std::string::npos ||
        relative.find('\0') != std::string::npos) {
        res->writeStatus("404 Not Found")->end("Not found");
        return;
    }
    if (!g_file_pool) {
        res->writeStatus("503 Service Unavailable")->end("Server busy");
        return;
    }
    auto aborted = std::make_shared<std::atomic<bool>>(false);
    res->onAborted([aborted]() { aborted->store(true, std::memory_order_relaxed); });
    const bool posted = g_file_pool->post(
        [res, aborted, root, relative = std::move(relative)]() mutable {
            http_assets::asset_response response =
                http_assets::load_static_asset(root, relative);
            if (!g_loop_dispatcher) return;
            g_loop_dispatcher->post(
                [res, aborted, response = std::move(response)]() mutable {
                    if (aborted->load(std::memory_order_relaxed)) return;
                    if (response.status == 404) {
                        res->writeStatus("404 Not Found")->end("Not found");
                        return;
                    }
                    if (response.status == 413) {
                        res->writeStatus("413 Payload Too Large")->end();
                        return;
                    }
                    res->writeStatus("200 OK");
                    res->writeHeader("Content-Type", response.content_type);
                    res->writeHeader("Cache-Control", "public, max-age=3600");
                    res->end(response.body);
                });
        });
    if (!posted) {
        res->writeStatus("503 Service Unavailable")->end("Server busy");
    }
}

// Worker-side avatar resolution: one DB lookup, capability/auth check, then a
// single local read or an R2 redirect. Runs on g_file_pool.
static http_assets::asset_response load_avatar_asset(
    int64_t character_id, const std::string& key_part,
    const std::string& legacy_username, const std::string& legacy_token) {
    http_assets::asset_response response;
    response.status = 404;
    if (character_id <= 0) return response;

    auto& db = Database::getInstance().gameDB();
    std::unique_ptr<std::string> custom_id;
    std::string avatar_storage = "local";
    int owner_user_id = 0;
    db << "SELECT avatar_custom_id, COALESCE(avatar_storage, 'local'), user_id "
          "FROM characters WHERE id = ?;"
       << character_id
       >> [&](std::unique_ptr<std::string> c, std::string storage, int uid) {
              custom_id = std::move(c);
              avatar_storage = std::move(storage);
              owner_user_id = uid;
          };
    if (!custom_id || custom_id->empty() || owner_user_id == 0) return response;

    bool owner_adult = false;
    db << "SELECT adult FROM users WHERE id = ?;" << owner_user_id
       >> [&](bool a) { owner_adult = a; };
    if (!owner_adult) return response;

    if (!key_part.empty()) {
        const std::string prefix = std::to_string(character_id) + "/";
        if (custom_id->rfind(prefix, 0) != 0 || custom_id->substr(prefix.size()) != key_part) {
            return response;
        }
    } else {
        if (legacy_username.empty() || legacy_token.empty() ||
            !AuthManager::getInstance().authenticateWithToken(legacy_username, legacy_token)) {
            return response;
        }
        int viewer_user_id = 0;
        bool viewer_adult = false;
        db << "SELECT id, adult FROM users WHERE LOWER(username) = LOWER(?);" << legacy_username
           >> [&](int id, bool a) { viewer_user_id = id; viewer_adult = a; };
        if (viewer_user_id == 0 ||
            (viewer_user_id != owner_user_id && !viewer_adult)) {
            return response;
        }
    }

    if (avatar_storage == "r2") {
        const std::string public_url = build_avatar_public_url("r2", *custom_id);
        if (public_url.empty()) return response;
        response.status = 302;
        response.location = public_url;
        return response;
    }

    return http_assets::load_static_asset("uploads/avatars", *custom_id);
}

int main(int argc, char* argv[]) {
    int port = 2290;
    bool verbose = false;
    bool quiet = false;
    bool init_db_mode = false;
    bool create_tables_mode = false;
    bool ensure_indexes_mode = false;
    int combat_sim_threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 64);
    std::string combat_replay_dir;
    std::string combat_replay_file;
    int shutdown_after_ms = 0;   // 0 = only a signal triggers shutdown

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strncmp(argv[i], "--content=", 10) == 0) {
            g_content_dir = argv[i] + 10;
        } else if (strcmp(argv[i], "--content") == 0) {
            if (i + 1 < argc) {
                g_content_dir = argv[++i];
            }
        } else if (strcmp(argv[i], "--db-dir") == 0) {
            if (i + 1 < argc) {
                g_db_dir = argv[++i];
            }
        } else if (strcmp(argv[i], "--text-dir") == 0) {
            if (i + 1 < argc) {
                g_text_dir = argv[++i];
            }
        } else if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 < argc) {
                port = std::atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--combat-sim-threads") == 0) {
            if (i + 1 < argc) {
                combat_sim_threads = std::max(1, std::atoi(argv[++i]));
            }
        } else if (strcmp(argv[i], "--combat-seed") == 0) {
            if (i + 1 < argc) {
                g_combat_seed = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
            }
        } else if (strcmp(argv[i], "--combat-replay-dir") == 0) {
            if (i + 1 < argc) {
                combat_replay_dir = argv[++i];
            }
        } else if (strcmp(argv[i], "--combat-replay") == 0) {
            if (i + 1 < argc) {
                combat_replay_file = argv[++i];
            }
        } else if (strcmp(argv[i], "--shutdown-after-ms") == 0) {
            if (i + 1 < argc) {
                shutdown_after_ms = std::max(0, std::atoi(argv[++i]));
            }
        } else if (strcmp(argv[i], "--init-db") == 0) {
            init_db_mode = true;
        } else if (strcmp(argv[i], "--create-tables") == 0) {
            create_tables_mode = true;
        } else if (strcmp(argv[i], "--ensure-indexes") == 0) {
            ensure_indexes_mode = true;
        } else if (strcmp(argv[i], "--test-num-requests") == 0) {
            if (i + 1 < argc) {
                g_test_num_requests = std::atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--test-timeout-seconds") == 0) {
            if (i + 1 < argc) {
                g_test_timeout_seconds = std::atoi(argv[++i]);
            }
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        }
    }

    // Derive the asset subdirectories from the content root. `--text-dir`
    // overrides the text location; `--content` defaults to the working
    // directory, preserving the historical layout (server run from game/).
    if (g_content_dir.empty()) {
        g_content_dir = ".";
    }
    if (g_content_dir.size() > 1 && g_content_dir.back() == '/') {
        g_content_dir.pop_back();
    }
    g_config_dir = g_content_dir + "/config";
    g_images_dir = g_content_dir + "/images";
    if (g_text_dir.empty()) {
        g_text_dir = g_content_dir + "/text";
    }

    if (!quiet) {
        std::cout << "Ravenest Server initializing..." << std::endl;
        std::cout << "Content directory: " << g_content_dir << std::endl;
        std::cout << "Config directory: " << g_config_dir << std::endl;
        std::cout << "Images directory: " << g_images_dir << std::endl;
        std::cout << "Database: PostgreSQL (RAVENEST_GAME/CHAT/STAFF/INVITES_DB_URL)" << std::endl;
        std::cout << "Port: " << port << std::endl;
        if (g_test_num_requests > 0 || g_test_timeout_seconds > 0) {
            std::cout << "Test mode: enabled" << std::endl;
        }
    }

    if (!SafeNameGenerator::getInstance().initialize(
            g_config_dir + "/safe_words_1.txt", g_config_dir + "/safe_words_2.txt")) {
        std::cerr << "Warning: Failed to load safe word lists" << std::endl;
    }

    MiniGames mini_games;
    g_mini_games = &mini_games;
    if (!mini_games.initialize(g_config_dir)) {
        std::cerr << "Warning: Failed to load game configuration files" << std::endl;
    }

    TowerDefenseMapCache::get_instance().initialize(g_config_dir + "/tower_defense/maps");
    CombatMapCache::get_instance().initialize(g_config_dir + "/combat/maps");

    ConfigReloadService config_reload_service;
    config_reload_service.start(mini_games.config_cache(),
                                TowerDefenseMapCache::get_instance(),
                                CombatMapCache::get_instance());

    // Reapply the Web Push VAPID keyring after a successful config reload.
    GameConfigCache* reload_config = &mini_games.config_cache();
    reload_config->addReloadCallback([reload_config](const config_reload_result&) {
        const auto push_handle = reload_config->snapshot().getPushConfig();
        chat::PushSender::instance().configure(*push_handle);
        chat::PushDispatcher::instance().configure(*push_handle);
        if (g_text_manager) {
            g_text_manager->clear_cache();
        }
    });

    if (!ImageCache::getInstance().initialize(g_images_dir)) {
        std::cerr << "Warning: Failed to initialize image cache" << std::endl;
    }

    if (!AvatarPool::getInstance().initialize(g_images_dir)) {
        std::cerr << "Warning: Failed to initialize avatar pool" << std::endl;
    }

    static TextManager text_manager(g_text_dir);
    g_text_manager = &text_manager;
    if (!quiet) {
        std::cout << "Text directory: " << g_text_dir << std::endl;
    }



    std::string game_db_path = g_db_dir + "/game.db";
    std::string chat_db_path = g_db_dir + "/chat.db";
    std::string staff_db_path = g_db_dir + "/staff.db";
    std::string invites_db_path = g_db_dir + "/invites.db";
    (void)game_db_path;
    (void)chat_db_path;
    (void)staff_db_path;
    (void)invites_db_path;

    if (!quiet) {
        std::cout << "Opening databases..." << std::endl;
    }

    try {
        Database::getInstance().init_from_env();
    } catch (const std::exception& e) {
        std::cerr << "Failed to initialize databases: " << e.what() << std::endl;
        return 1;
    }

    if (init_db_mode || create_tables_mode || ensure_indexes_mode) {
        auto& game_db = Database::getInstance().gameDB();
        auto& chat_db = Database::getInstance().chatDB();
        auto& staff_db = Database::getInstance().staffDB();

        if (init_db_mode) {
            if (!quiet) {
                std::cout << "Initializing all database tables and indexes..." << std::endl;
            }
            try {
                initializeAllDatabases(game_db, chat_db, staff_db);
                if (!quiet) {
                    std::cout << "Database initialization complete." << std::endl;
                }
            } catch (const std::exception& e) {
                std::cerr << "Database initialization failed: " << e.what() << std::endl;
                return 1;
            }
        } else if (create_tables_mode) {
            if (!quiet) {
                std::cout << "Creating all database tables..." << std::endl;
            }
            try {
                initializeGameDB(game_db);
                initializeChatDB(chat_db);
                initializeStaffDB(staff_db);
                if (!quiet) {
                    std::cout << "Tables created." << std::endl;
                }
            } catch (const std::exception& e) {
                std::cerr << "Table creation failed: " << e.what() << std::endl;
                return 1;
            }
        } else if (ensure_indexes_mode) {
            if (!quiet) {
                std::cout << "Ensuring all indexes exist..." << std::endl;
            }
            try {
                ensureGameDBIndexes(game_db);
                ensureChatDBIndexes(chat_db);
                ensureStaffDBIndexes(staff_db);
                if (!quiet) {
                    std::cout << "Indexes ensured." << std::endl;
                }
            } catch (const std::exception& e) {
                std::cerr << "Index creation failed: " << e.what() << std::endl;
                return 1;
            }
        }
        return 0;
    }

    if (!quiet) {
        std::cout << "Initializing database schemas..." << std::endl;
    }
    try {
        initializeAllDatabases(Database::getInstance().gameDB(), Database::getInstance().chatDB(),
                               Database::getInstance().staffDB());
    } catch (const std::exception& e) {
        std::cerr << "Failed to initialize database schemas: " << e.what() << std::endl;
        return 1;
    }

    staff::StaffActionEngine::instance().initialize(&mini_games.config_cache());
    staff::StaffActionEngine::instance().recover_interrupted_actions();

    // Chat: bind the config cache and materialize barony/dukedom membership.
    chat::ChatService::instance().initialize(&mini_games.config_cache(), &text_manager);
    try {
        chat::ChatService::instance().reconcile_alliances();
    } catch (const std::exception& e) {
        std::cerr << "Warning: chat alliance reconcile failed: " << e.what() << std::endl;
    }
    // Baseline translations run on one long-lived worker so request handlers and
    // push dispatch never block on the sidecar. The premium queue is the Phase 2
    // seam and is intentionally not started here.
    chat::BaselineTranslationQueue::instance().start(&mini_games.config_cache());

    // Register all manor action handlers (build, demolish, move, upgrade, walls,
    // train, research) into the registry used by /api/Build and friends.
    GameLogic::registerAllActionHandlers(GameLogic::ActionRegistry::getInstance());

    load_cors_origins();

    // ── Avatar storage ─────────────────────────────────────────────────────
    // Local mode keeps development self-contained; r2 is the production path.
    std::string avatar_config_error;
    const auto avatar_config = load_avatar_store_config(avatar_config_error);
    if (!avatar_config) {
        std::cerr << "Failed to configure avatar storage: " << avatar_config_error << std::endl;
        return 1;
    }
    std::string purge_config_error;
    const auto purge_config = load_cloudflare_purge_config(purge_config_error);
    if (!purge_config) {
        std::cerr << "Failed to configure Cloudflare purge: " << purge_config_error << std::endl;
        return 1;
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);
    // Push workers use libcurl, so start them only after global curl init.
    chat::PushDispatcher::instance().start();
    avatar_store avatar_storage(*avatar_config);
    std::size_t avatar_upload_threads = 2;
    std::size_t avatar_maintenance_threads = 1;
    std::size_t avatar_queue_max = 64;
    if (const char* raw = std::getenv("RAVENEST_AVATAR_UPLOAD_THREADS")) {
        avatar_upload_threads = static_cast<std::size_t>(std::clamp(std::atoi(raw), 1, 16));
    }
    if (const char* raw = std::getenv("RAVENEST_AVATAR_MAINTENANCE_THREADS")) {
        avatar_maintenance_threads =
            static_cast<std::size_t>(std::clamp(std::atoi(raw), 1, 8));
    }
    if (const char* raw = std::getenv("RAVENEST_AVATAR_QUEUE_MAX")) {
        avatar_queue_max = static_cast<std::size_t>(std::clamp(std::atoi(raw), 1, 1024));
    }
    thread_pool avatar_upload_pool(avatar_upload_threads, avatar_queue_max);
    thread_pool avatar_maintenance_pool(avatar_maintenance_threads, avatar_queue_max);
    avatar_upload_manager avatar_uploads(avatar_storage, avatar_upload_pool,
                                         avatar_maintenance_pool);
    configure_avatar_urls({avatar_config->public_base_url, avatar_config->r2_prefix});
    avatar_runtime avatar_services{
        avatar_storage,
        avatar_uploads,
        avatar_maintenance_pool,
        *purge_config,
    };
    if (!quiet) {
        std::cout << "Avatar storage: " << avatar_storage_kind_name(avatar_config->kind)
                  << " (upload threads " << avatar_upload_threads << ", queue "
                  << avatar_queue_max << ")" << std::endl;
    }

    uWS::App app;

    check_test_limits();

    // ── Realtime combat: in-RAM match manager + WebSocket route ────────────
    // uWS is single-threaded; the ONLY thread-safe entry is Loop::defer. Match
    // worker threads therefore never call app.publish directly — they post to
    // the loop, which publishes on this thread. The App's address lives in a
    // shared atomic slot so a late post observes nullptr instead of a freed App.
    // SQLite writes are likewise deferred to this loop thread so the Database
    // singleton stays single-owner. See docs/combat_protocol.md.
    uWS::Loop* main_loop = uWS::Loop::get();
    g_loop_dispatcher = std::make_unique<loop_dispatcher>(main_loop);
    g_http_pool = std::make_unique<thread_pool>(8, 256);
    // Separate small pool for static/avatar file reads so a burst of large
    // sprites cannot starve API worker threads.
    g_file_pool = std::make_unique<thread_pool>(4, 128);
    auto app_slot = std::make_shared<std::atomic<uWS::App*>>(&app);
    g_combat_manager.initialize(
        std::make_shared<combat::json_codec>(),
        combat_sim_threads,
        [main_loop, app_slot](const std::string& topic, const std::string& message) {
            main_loop->defer([app_slot, topic, message]() {
                if (uWS::App* a = app_slot->load(std::memory_order_acquire)) {
                    a->publish(topic, message, uWS::OpCode::TEXT);
                }
            });
        },
        [main_loop](std::function<void()> fn) {
            main_loop->defer(std::move(fn));
        }
    );

    // Determinism replay (M10): recordings live here; `--combat-replay` re-runs
    // one synchronously and exits before the server starts listening.
    g_combat_manager.set_replay_dir(combat_replay_dir);
    if (!combat_replay_file.empty()) {
        avatar_uploads.shutdown();
        chat::PushDispatcher::instance().shutdown();
        curl_global_cleanup();
        return run_combat_replay(combat_replay_file);
    }

    auto send_ws_error = [](auto* ws, const std::string& match_id, const std::string& message) {
        combat::combat_message msg;
        msg.type = "error";
        msg.match_id = match_id;
        msg.json_payload = {{"error", message}};
        ws->send(g_combat_manager.codec()->serialize_message(msg), uWS::OpCode::TEXT);
    };

    // First message must be auth; on success the socket is subscribed to the
    // match topics and receives welcome + a full state snapshot.
    auto handle_ws_auth = [&send_ws_error, &mini_games](auto* ws, ws_combat_user_data* ud, std::string_view message) {
        json j;
        try {
            j = json::parse(message, nullptr, true, true);
        } catch (...) {
            send_ws_error(ws, "", "malformed auth message");
            ws->close();
            return;
        }
        if (json_helpers::json_string_or_empty(j, "type") != "auth") {
            send_ws_error(ws, "", "first message must be auth");
            ws->close();
            return;
        }
        const json payload = json_helpers::json_object_or_empty(j, "payload");
        const std::string username = json_helpers::json_string_or_empty(payload, "username");
        const std::string token = json_helpers::json_string_or_empty(payload, "token");
        const int64_t character_id = json_helpers::json_field_or_default<int64_t>(
            payload, "character_id", 0);
        const std::string match_id = json_helpers::json_string_or_empty(payload, "match_id");
        if (username.empty() || token.empty() || character_id == 0 || match_id.empty()) {
            send_ws_error(ws, match_id, "auth requires username, token, character_id, match_id");
            ws->close();
            return;
        }
        if (!AuthManager::getInstance().authenticateWithToken(username, token)) {
            send_ws_error(ws, match_id, "authentication failed");
            ws->close();
            return;
        }
        auto& db = Database::getInstance().gameDB();
        int owner_id = 0;
        int user_id = 0;
        db << "SELECT user_id FROM characters WHERE id = ?;" << character_id >> [&](int uid) { owner_id = uid; };
        db << "SELECT id FROM users WHERE LOWER(username) = LOWER(?);" << username >> [&](int id) { user_id = id; };
        if (owner_id == 0 || owner_id != user_id) {
            send_ws_error(ws, match_id, "character does not belong to this user");
            ws->close();
            return;
        }
        auto match = g_combat_manager.get_match(match_id);
        if (!match || !match->contains_player(character_id)) {
            send_ws_error(ws, match_id, "not a member of this match");
            ws->close();
            return;
        }
        if (!g_combat_manager.connect_player(match_id, character_id)) {
            send_ws_error(ws, match_id, "player already connected");
            ws->close();
            return;
        }
        ud->authed = true;
        ud->username = username;
        ud->character_id = character_id;
        ud->match_id = match_id;
        const int team = match->player_team(character_id);
        ws->subscribe("match:" + match_id);
        ws->subscribe("match:" + match_id + ":team:" + std::to_string(team));
        ws->subscribe("match:" + match_id + ":player:" + std::to_string(character_id));

        combat::combat_message welcome;
        welcome.type = "welcome";
        welcome.match_id = match_id;
        welcome.json_payload["player_id"] = character_id;
        welcome.json_payload["team"] = team;
        welcome.json_payload["mode"] = match->mode();
        welcome.json_payload["match_code"] = match->code();
        welcome.json_payload["ruleset_id"] = match->ruleset_id();
        welcome.json_payload["ruleset"] = match->ruleset();
        welcome.json_payload["map"] = match->map_metadata();
        // Mission identity (the offering is fixed at create): shown in the
        // lobby/deploy/results so the player always knows what they are fighting.
        if (match->opportunity().is_object()) {
            welcome.json_payload["offering"] = match->opportunity();
        }
        json players = json::array();
        for (const auto& p : match->players_snapshot()) {
            players.push_back({{"player_id", p.player_id}, {"team", p.team},
                               {"display_name", p.display_name}, {"ready", p.ready},
                               {"connected", p.connected}});
        }
        welcome.json_payload["players"] = players;
        // Cosmetics ride the join-time snapshot only, never tick deltas (§15.3).
        // The server authenticates ownership; clients receive appearance only.
        GameConfigCache& cosmetics_cfg = mini_games.config_cache();
        const json loadout = cosmetics_db::get_loadout(db, character_id);
        const json unit_appearance = resolve_equipped_appearance(cosmetics_cfg, db, character_id,
                                                                 loadout, "unit");
        // The fielded (roster-filtered) members for this player, not the full
        // book — so the client's deploy view matches what will spawn.
        std::vector<combat::retinue_member_snapshot> fielded;
        for (const auto& p : match->players_snapshot()) {
            if (p.player_id == character_id) {
                fielded = p.retinue;
                break;
            }
        }
        json retinue = json::array();
        for (const auto& m : fielded) {
            const std::string member_name =
                m.is_knight ? match->player_display_name(character_id) : m.display_name;
            retinue.push_back({{"member_id", m.member_id}, {"display_name", member_name},
                               {"unit_class", m.unit_class}, {"level", m.level},
                               {"is_knight", m.is_knight}, {"health", m.health},
                               {"fieldable", m.fieldable}, {"cosmetic", unit_appearance}});
        }
        welcome.json_payload["retinue"] = retinue;
        // Per-player cosmetic slots (one banner + the squad/knight/structure/
        // flourish appearances). The `unit` override above is per-member on the
        // wire so a future per-member map can vary it.
        welcome.json_payload["banner"] =
            resolve_equipped_appearance(cosmetics_cfg, db, character_id, loadout, "banner");
        json player_cosmetics = json::object();
        for (const char* slot : {"knight", "squad_uniform", "structure", "flourish"}) {
            json appearance = resolve_equipped_appearance(cosmetics_cfg, db, character_id, loadout, slot);
            if (!appearance.is_null()) player_cosmetics[slot] = appearance;
        }
        welcome.json_payload["cosmetics"] = player_cosmetics;
        ws->send(g_combat_manager.codec()->serialize_message(welcome), uWS::OpCode::TEXT);
        // Full state immediately so the client starts from a consistent snapshot.
        ws->send(g_combat_manager.codec()->serialize_message(match->build_full_state()),
                 uWS::OpCode::TEXT);
    };

    // Post-auth messages: chat/voice are relayed on the loop thread; game
    // commands go through the match's command queue.
    auto handle_ws_message = [&app, &send_ws_error, &mini_games](auto* ws,
                                                                 ws_combat_user_data* ud,
                                                                 std::string_view message) {
        combat::combat_message msg;
        try {
            msg = g_combat_manager.codec()->deserialize_message(message);
        } catch (...) {
            send_ws_error(ws, ud->match_id, "malformed message");
            return;
        }
        auto match = g_combat_manager.get_match(ud->match_id);
        if (!match) {
            send_ws_error(ws, ud->match_id, "match not found");
            ws->close();
            return;
        }

        if (msg.type == "chat") {
            GameConfigCache& config_cache = mini_games.config_cache();
            const bool sender_is_adult = visibility::character_is_adult(ud->character_id);
            const std::string safe_message_id =
                json_helpers::json_string_or_empty(msg.json_payload, "safe_message_id");
            std::string text =
                json_helpers::json_string_or_empty(msg.json_payload, "text");
            if (!safe_message_id.empty()) {
                auto entry = visibility::find_safe_entry(
                    config_cache, visibility::safe_catalog_kind::message, safe_message_id);
                if (!entry) {
                    send_ws_error(ws, ud->match_id, "invalid safe message");
                    return;
                }
                if (entry->contains("contexts") && (*entry)["contexts"].is_array()) {
                    bool context_ok = false;
                    for (const auto& context : (*entry)["contexts"]) {
                        if (context.is_string() && context.get<std::string>() == "combat") {
                            context_ok = true;
                            break;
                        }
                    }
                    if (!context_ok) {
                        send_ws_error(ws, ud->match_id, "invalid safe message context");
                        return;
                    }
                }
                text = visibility::safe_message_body(config_cache, safe_message_id);
            } else {
                if (!sender_is_adult) {
                    send_ws_error(ws, ud->match_id, "minor_custom_content_forbidden");
                    return;
                }
                if (text.empty() || text.size() > 500) {
                    send_ws_error(ws, ud->match_id, "invalid chat message");
                    return;
                }
            }
            combat::combat_message out;
            out.type = "chat";
            out.match_id = ud->match_id;
            out.json_payload["from"] = ud->character_id;
            out.json_payload["from_name"] = match->player_display_name(ud->character_id);
            out.json_payload["team"] = match->player_team(ud->character_id);
            out.json_payload["text"] = text;
            out.json_payload["safe_message_id"] =
                safe_message_id.empty() ? json(nullptr) : json(safe_message_id);
            out.json_payload["timestamp"] = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            if (!safe_message_id.empty()) {
                app.publish("match:" + ud->match_id + ":team:" +
                                std::to_string(out.json_payload["team"].get<int>()),
                            g_combat_manager.codec()->serialize_message(out),
                            uWS::OpCode::TEXT);
            } else {
                // Custom combat chat only reaches adult recipients.
                const std::string wire = g_combat_manager.codec()->serialize_message(out);
                for (const auto& player : match->players_snapshot()) {
                    if (player.team != out.json_payload["team"].get<int>()) continue;
                    if (!visibility::character_is_adult(player.player_id)) continue;
                    app.publish("match:" + ud->match_id + ":player:" +
                                    std::to_string(player.player_id),
                                wire, uWS::OpCode::TEXT);
                }
            }
            return;
        }
        if (msg.type == "voice") {
            const int64_t to_player =
                json_helpers::json_field_or_default<int64_t>(msg.json_payload, "to_player", 0);
            const std::string signal_type =
                json_helpers::json_string_or_empty(msg.json_payload, "signal_type");
            if (to_player <= 0 || to_player == ud->character_id || signal_type.empty()) {
                send_ws_error(ws, ud->match_id, "invalid voice message");
                return;
            }
            if (!visibility::can_use_voice(ud->character_id) ||
                !visibility::can_use_voice(to_player)) {
                send_ws_error(ws, ud->match_id, "voice_adults_only");
                return;
            }
            if (match->player_team(to_player) != match->player_team(ud->character_id)) {
                send_ws_error(ws, ud->match_id, "voice is only allowed within a team");
                return;
            }
            combat::combat_message out;
            out.type = "voice";
            out.match_id = ud->match_id;
            out.json_payload["from"] = ud->character_id;
            out.json_payload["from_name"] = match->player_display_name(ud->character_id);
            out.json_payload["signal_type"] = signal_type;
            out.json_payload["data"] =
                json_helpers::json_object_or_empty(msg.json_payload, "data");
            app.publish("match:" + ud->match_id + ":player:" + std::to_string(to_player),
                        g_combat_manager.codec()->serialize_message(out), uWS::OpCode::TEXT);
            return;
        }
        if (msg.type == "command") {
            const json& payload = msg.json_payload;
            const std::string cmd = json_helpers::json_string_or_empty(payload, "cmd");
            // Command vocabulary §9: move/attack (target or ground Lob)/stop/
            // hold/patrol/stance (+ reserved ability), plus the deploy-phase
            // placement command (§4.4).
            const bool is_deploy = (cmd == "deploy");
            if (!is_deploy && cmd != "construct" && cmd != "formation" &&
                cmd != "move" && cmd != "attack" && cmd != "stop" && cmd != "hold" &&
                cmd != "patrol" && cmd != "stance" && cmd != "ability") {
                send_ws_error(ws, ud->match_id, "unknown command: " + cmd);
                return;
            }
            if (is_deploy) {
                if (match->phase() != combat::match_phase::deploy) {
                    send_ws_error(ws, ud->match_id, "deploy is only valid during the deploy phase");
                    return;
                }
            } else if (match->phase() != combat::match_phase::countdown &&
                       match->phase() != combat::match_phase::battle) {
                send_ws_error(ws, ud->match_id, "match is not in battle");
                return;
            }
            combat::combat_command c;
            c.player_id = ud->character_id;
            c.type = cmd;
            c.payload = payload;
            match->enqueue_command(c);
            return;
        }
        if (msg.type == "roster") {
            // Roster select (§4.2): which fieldable members to bring (knight
            // always fielded). Allowed until the player's deploy placement.
            std::vector<int64_t> unit_ids;
            if (msg.json_payload.contains("unit_ids") && msg.json_payload["unit_ids"].is_array()) {
                for (const auto& id : msg.json_payload["unit_ids"]) {
                    if (id.is_number_integer()) unit_ids.push_back(id.get<int64_t>());
                }
            }
            match->set_player_roster(ud->character_id, unit_ids);
            return;
        }
        if (msg.type == "ready") {
            g_combat_manager.mark_ready(ud->match_id, ud->character_id, true);
            return;
        }
        if (msg.type == "request_state") {
            ws->send(g_combat_manager.codec()->serialize_message(match->build_full_state()),
                     uWS::OpCode::TEXT);
            return;
        }
        if (msg.type == "leave") {
            g_combat_manager.handle_disconnect(ud->match_id, ud->character_id);
            ud->authed = false;
            ws->close();
            return;
        }
        send_ws_error(ws, ud->match_id, "unknown message type: " + msg.type);
    };

    app.ws<ws_combat_user_data>("/ws/combat", {
        .maxPayloadLength = 64 * 1024,
        .idleTimeout = 600,
        .sendPingsAutomatically = true,
        .open = [](auto* ws) { g_open_combat_sockets.insert(ws); },
        .message = [&handle_ws_auth, &handle_ws_message](auto* ws, std::string_view message,
                                                         uWS::OpCode /*opCode*/) {
            auto* ud = ws->getUserData();
            if (!ud->authed) {
                handle_ws_auth(ws, ud, message);
            } else {
                handle_ws_message(ws, ud, message);
            }
        },
        .close = [](auto* ws, int /*code*/, std::string_view /*message*/) {
            g_open_combat_sockets.erase(ws);
            auto* ud = ws->getUserData();
            if (ud->authed) {
                g_combat_manager.handle_disconnect(ud->match_id, ud->character_id);
                ud->authed = false;
            }
        }
    });

    app.get("/images/ui/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()), "/images/ui/", g_images_dir + "/ui/");
    });

    app.get("/images/tower_defense/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/tower_defense/", g_images_dir + "/tower_defense/");
    });

    app.get("/images/weeding/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/weeding/", g_images_dir + "/weeding/");
    });

    app.get("/images/manor/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/manor/", g_images_dir + "/manor/");
    });

    // Optional combat art (rts_design.md D24/D71): /images/combatants/<class>/
    // {idle,attack,defend,die}/<n>.png. Nothing requires these files; the
    // client falls back to procedural drawing when a sprite 404s.
    app.get("/images/combatants/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/combatants/", g_images_dir + "/combatants/");
    });

    // Retinue portraits (headshots + frames) and the safe avatar pool. Both are
    // static, public, and safe for all ages.
    app.get("/images/retinue/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/retinue/", g_images_dir + "/retinue/");
    });

    app.get("/images/avatars/safe/*", [](auto *res, auto *req) {
        serve_image_subtree(res, std::string(req->getUrl()),
                            "/images/avatars/safe/", g_images_dir + "/avatars/safe/");
    });

    // Age-gated custom PFP stream. Never served statically: a custom avatar is
    // returned only to an authenticated viewer who is the owner or an adult.
    // Auth rides the query string (?username=&token=) because the browser
    // requests this via <img src>. DB + file I/O run on the file pool. TODO:
    // moderation/review before release.
    app.get("/api/avatar/*", [](auto *res, auto *req) {
        // getUrl() is the path only in this uWS version; getQuery() returns the
        // raw query string without the leading '?'. Keep both (path parsing is
        // tolerant if a future version includes the query in getUrl()).
        const std::string url(req->getUrl());
        const std::string prefix = "/api/avatar/";
        std::string rest = url.substr(prefix.length());
        const size_t path_query = rest.find('?');
        if (path_query != std::string::npos) {
            rest = rest.substr(0, path_query);
        }
        const std::string query_string(req->getQuery());

        // Query values are percent-encoded (the client uses encodeURIComponent).
        auto decode_query_value = [](const std::string& value) -> std::string {
            std::string out;
            out.reserve(value.size());
            for (size_t i = 0; i < value.size(); ++i) {
                if (value[i] == '%' && i + 2 < value.size() &&
                    std::isxdigit(static_cast<unsigned char>(value[i + 1])) != 0 &&
                    std::isxdigit(static_cast<unsigned char>(value[i + 2])) != 0) {
                    const auto hex_value = [](char c) -> int {
                        if (c >= '0' && c <= '9') return c - '0';
                        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                        return c - 'A' + 10;
                    };
                    out.push_back(static_cast<char>(
                        (hex_value(value[i + 1]) << 4) | hex_value(value[i + 2])));
                    i += 2;
                } else if (value[i] == '+') {
                    out.push_back(' ');
                } else {
                    out.push_back(value[i]);
                }
            }
            return out;
        };

        std::string id_part = rest;
        std::string key_part;
        const size_t slash = rest.find('/');
        if (slash != std::string::npos) {
            id_part = rest.substr(0, slash);
            key_part = rest.substr(slash + 1);
        }

        std::string legacy_username;
        std::string legacy_token;
        size_t pos = 0;
        while (pos < query_string.size()) {
            const size_t amp = query_string.find('&', pos);
            const std::string pair = query_string.substr(
                pos, (amp == std::string::npos) ? std::string::npos : amp - pos);
            const size_t eq = pair.find('=');
            if (eq != std::string::npos) {
                const std::string key = pair.substr(0, eq);
                const std::string value = decode_query_value(pair.substr(eq + 1));
                if (key == "username") legacy_username = value;
                else if (key == "token") legacy_token = value;
            }
            if (amp == std::string::npos) break;
            pos = amp + 1;
        }

        int64_t character_id = 0;
        try {
            character_id = std::stoll(id_part);
        } catch (const std::exception&) {
            character_id = 0;
        }

        // Compute CORS once while req is valid; the completion runs later.
        const std::string origin(req->getHeader("origin"));
        std::string allow_origin;
        if (!origin.empty()) {
            if (g_cors_origins.empty()) {
                allow_origin = "*";
            } else if (std::find(g_cors_origins.begin(), g_cors_origins.end(), origin) !=
                       g_cors_origins.end()) {
                allow_origin = origin;
            }
        }
        auto write_avatar_headers = [res, allow_origin]() {
            if (!allow_origin.empty()) {
                res->writeHeader("Access-Control-Allow-Origin", allow_origin);
                if (allow_origin != "*") {
                    res->writeHeader("Access-Control-Allow-Credentials", "true");
                }
                res->writeHeader("Access-Control-Allow-Methods", "POST, GET, OPTIONS");
                res->writeHeader("Access-Control-Allow-Headers",
                                 "Content-Type, Authorization");
                res->writeHeader("Access-Control-Max-Age", "86400");
            }
            res->writeHeader("Cache-Control", "private, no-store");
        };

        auto respond_not_found = [res, &write_avatar_headers]() {
            res->writeStatus("404 Not Found");
            write_avatar_headers();
            res->end("Not found");
        };
        if (character_id <= 0) {
            respond_not_found();
            return;
        }
        if (!g_file_pool) {
            res->writeStatus("503 Service Unavailable");
            write_avatar_headers();
            res->end("Server busy");
            return;
        }

        auto aborted = std::make_shared<std::atomic<bool>>(false);
        res->onAborted([aborted] { aborted->store(true, std::memory_order_relaxed); });
        const bool posted = g_file_pool->post(
            [res, aborted, character_id, key_part = std::move(key_part),
             legacy_username = std::move(legacy_username),
             legacy_token = std::move(legacy_token), allow_origin]() mutable {
                http_assets::asset_response response = load_avatar_asset(
                    character_id, key_part, legacy_username, legacy_token);
                if (!g_loop_dispatcher) return;
                g_loop_dispatcher->post(
                    [res, aborted, response = std::move(response), allow_origin]() mutable {
                        if (aborted->load(std::memory_order_relaxed)) return;
                        auto write_headers = [res, &allow_origin]() {
                            if (!allow_origin.empty()) {
                                res->writeHeader("Access-Control-Allow-Origin", allow_origin);
                                if (allow_origin != "*") {
                                    res->writeHeader("Access-Control-Allow-Credentials",
                                                     "true");
                                }
                                res->writeHeader("Access-Control-Allow-Methods",
                                                 "POST, GET, OPTIONS");
                                res->writeHeader("Access-Control-Allow-Headers",
                                                 "Content-Type, Authorization");
                                res->writeHeader("Access-Control-Max-Age", "86400");
                            }
                            res->writeHeader("Cache-Control", "private, no-store");
                        };
                        if (response.status == 302) {
                            res->writeStatus("302 Found");
                            write_headers();
                            res->writeHeader("Location", response.location);
                            res->end();
                            return;
                        }
                        if (response.status != 200) {
                            res->writeStatus("404 Not Found");
                            write_headers();
                            res->end("Not found");
                            return;
                        }
                        res->writeStatus("200 OK");
                        write_headers();
                        res->writeHeader("Content-Type", response.content_type);
                        res->end(response.body);
                    });
            });
        if (!posted) {
            res->writeStatus("503 Service Unavailable");
            write_avatar_headers();
            res->end("Server busy");
        }
    });

    if (!quiet) {
        // `quiet` is a main-scope bool; the App is constructed after it and
        // destroyed before it on the fall-through path, so the reference holds.
        app.get("/*", [&quiet](auto *res, auto *req) {
            res->end("Ravenest Build and Battle Server v1.0");
        });
    }

    // GET /api/auth/sessions (the POST form is also accepted through the
    // generic dispatcher). Runs on the worker pool; the completion returns to
    // the uWS loop via loop_dispatcher.
    app.get("/api/auth/sessions", [](auto* res, auto* req) {
        set_cors_headers(res, req);
        std::string authorization(req->getHeader("authorization"));
        auto aborted = std::make_shared<std::atomic<bool>>(false);
        res->onAborted([aborted] { aborted->store(true, std::memory_order_relaxed); });
        auto send = [res, aborted](ApiResponse response) {
            if (!g_loop_dispatcher) return;
            g_loop_dispatcher->post([res, aborted, response = std::move(response)]() mutable {
                if (!aborted->load(std::memory_order_relaxed)) sendJsonResponse(res, response);
            });
        };
        if (!g_http_pool) {
            ApiResponse response;
            response.error = "server_busy";
            response.http_status = 503;
            send(response);
            return;
        }
        const bool posted = g_http_pool->post([authorization, send]() mutable {
            ApiResponse response;
            const std::string prefix = "Bearer ";
            std::optional<auth::session_snapshot> snapshot;
            if (authorization.rfind(prefix, 0) == 0) {
                snapshot = auth::SessionManager::instance().validate_access_token(
                    authorization.substr(prefix.size()));
            }
            if (!snapshot) {
                response.error = "token_invalid";
                response.needs_auth = true;
                response.http_status = 401;
                response.no_store = true;
            } else {
                json sessions = json::array();
                for (const auto& entry : auth::SessionManager::instance().list_sessions(
                         Database::getInstance().gameDB(), snapshot->account_id,
                         snapshot->session_id)) {
                    sessions.push_back({{"session_id", entry.session_id},
                                        {"created_at", entry.created_at},
                                        {"last_used_at", entry.last_used_at},
                                        {"user_agent", entry.user_agent},
                                        {"ip", entry.ip},
                                        {"current", entry.current}});
                }
                response.data["sessions"] = std::move(sessions);
            }
            send(std::move(response));
        });
        if (!posted) {
            ApiResponse response;
            response.error = "server_busy";
            response.http_status = 503;
            send(response);
        }
    });

    // CORS preflight for every API endpoint. The browser sends OPTIONS before
    // a JSON POST because Content-Type: application/json is not a simple
    // request. The API host is a separate origin from the Pages shell.
    app.options("/api/*", [](auto *res, auto *req) {
        // Set the status before adding headers: uWS's writeHeader implicitly
        // selects 200, so a later writeStatus is otherwise ignored.
        res->writeStatus("204 No Content");
        set_cors_headers(res, req);
        res->end();
    });

    // `mini_games` outlives the App (declared earlier in main); see W9 note.
    app.post("/api/*", [&mini_games, &avatar_services](auto *res, auto *req) {
        set_cors_headers(res, req);
        handleApiRequest(mini_games.config_cache(), res, req, avatar_services);
    });

    app.listen(port, [port, quiet](auto *listenSocket) {
        g_listen_socket = listenSocket;
        if (listenSocket) {
            if (!quiet) {
                std::cout << "Ravenest Server listening on port " << port << std::endl;
            }
        } else {
            std::cerr << "Failed to bind to port " << port << std::endl;
        }
    });

    // Graceful shutdown: a signal (or --shutdown-after-ms for tests) sets the
    // flag; the monitor thread posts the close-all to the loop. uWS is not
    // thread-safe, so the monitor only uses Loop::defer.
    std::signal(SIGINT, handle_shutdown_signal);
    std::signal(SIGTERM, handle_shutdown_signal);

    std::thread shutdown_monitor([main_loop, shutdown_after_ms]() {
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            if (g_shutdown_requested.load(std::memory_order_relaxed)) break;
            if (shutdown_after_ms > 0) {
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start).count();
                if (elapsed >= shutdown_after_ms) {
                    g_shutdown_requested.store(true, std::memory_order_relaxed);
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        // Close every combat socket + the listener so the loop falls through.
        // HTTP keep-alive sockets time out on their own (HTTP_TIMEOUT_S = 10s).
        main_loop->defer([]() {
            std::vector<uWS::WebSocket<false, true, ws_combat_user_data>*> snapshot(
                g_open_combat_sockets.begin(), g_open_combat_sockets.end());
            for (auto* ws : snapshot) {
                ws->close();
            }
            if (g_listen_socket) {
                us_listen_socket_close(0, g_listen_socket);
                g_listen_socket = nullptr;
            }
        });

        // Backstop: never let a signal hang the process if some socket keeps the
        // loop alive. The normal path is a clean fall-through (run() returns and
        // main sets g_run_returned before joining this thread).
        for (int i = 0; i < 150; ++i) {
            if (g_run_returned.load(std::memory_order_relaxed)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::quick_exit(0);
    });

    app.run();

    // Fall-through teardown: stop producers before the App/loop is destroyed so
    // no worker can post into a dead loop.
    g_run_returned.store(true, std::memory_order_relaxed);
    g_shutdown_requested.store(true, std::memory_order_relaxed);
    if (shutdown_monitor.joinable()) shutdown_monitor.join();
    config_reload_service.shutdown();
    app_slot->store(nullptr, std::memory_order_release);
    chat::BaselineTranslationQueue::instance().stop();
    chat::PremiumTranslationQueue::instance().stop();
    if (g_file_pool) g_file_pool->shutdown();
    if (g_loop_dispatcher) g_loop_dispatcher->shutdown();
    if (g_http_pool) g_http_pool->shutdown();
    chat::PushDispatcher::instance().shutdown();
    avatar_uploads.shutdown();
    g_combat_manager.shutdown();
    g_http_pool.reset();
    g_file_pool.reset();
    g_loop_dispatcher.reset();
    curl_global_cleanup();

    return 0;
}