#include "init_db.hpp"

#include "db/BaselineSchema.hpp"
#include "db/Schema.hpp"

#include <stdexcept>
#include <string>

namespace {

void apply(sqlite::database& db, const char* schema, const char* label) {
    if (!db.initialized()) {
        throw std::runtime_error(std::string("database is not initialized: ") + label);
    }
    std::string error;
    if (!db::initialize_schema(db.conninfo(), schema, label, error)) {
        throw std::runtime_error(std::string("schema initialization failed for ") + label +
                                 ": " + error);
    }
}

void apply_game_migrations(sqlite::database& db) {
    if (!db.initialized()) {
        throw std::runtime_error("database is not initialized: game");
    }
    std::string error;
    if (!db::apply_migration(db.conninfo(), 2, "game-round-gold-limit",
                             db::k_game_migration_2, error)) {
        throw std::runtime_error("schema migration failed for game: " + error);
    }
    if (!db::apply_migration(db.conninfo(), 3, "game-td-completion-map",
                             db::k_game_migration_3, error)) {
        throw std::runtime_error("schema migration failed for game: " + error);
    }
    if (!db::apply_migration(db.conninfo(), 4, "game-tour-progress",
                             db::k_game_migration_4, error)) {
        throw std::runtime_error("schema migration failed for game: " + error);
    }
    if (!db::apply_migration(db.conninfo(), 5, "game-manor-intro-seen",
                             db::k_game_migration_5, error)) {
        throw std::runtime_error("schema migration failed for game: " + error);
    }
}

void apply_chat_migrations(sqlite::database& db) {
    if (!db.initialized()) {
        throw std::runtime_error("database is not initialized: chat");
    }
    std::string error;
    if (!db::apply_migration(db.conninfo(), 2, "chat-push-followups",
                             db::k_chat_migration_2, error)) {
        throw std::runtime_error("schema migration failed for chat: " + error);
    }
    if (!db::apply_migration(db.conninfo(), 3, "chat-notification-push-preferences",
                             db::k_chat_migration_3, error)) {
        throw std::runtime_error("schema migration failed for chat: " + error);
    }
    if (!db::apply_migration(db.conninfo(), 4, "chat-device-push-preferences",
                             db::k_chat_migration_4, error)) {
        throw std::runtime_error("schema migration failed for chat: " + error);
    }
}

void ensure_indexes(sqlite::database& db, const char* schema, const char* label) {
    // Indexes are part of the baseline. Re-applying the idempotent schema is
    // safe and picks up index additions between restarts.
    apply(db, schema, label);
}

} // namespace

void initializeGameDB(sqlite::database& db) {
    apply(db, db::k_game_schema, "game");
    apply_game_migrations(db);
}

void initializeChatDB(sqlite::database& db) {
    apply(db, db::k_chat_schema, "chat");
    apply_chat_migrations(db);
}

void initializeStaffDB(sqlite::database& db) {
    apply(db, db::k_staff_schema, "staff");
}

void initializeInvitesDB(sqlite::database& db) {
    apply(db, db::k_invites_schema, "invites");
}

void initializeAllDatabases(sqlite::database& game_db, sqlite::database& chat_db,
                            sqlite::database& staff_db) {
    initializeGameDB(game_db);
    initializeChatDB(chat_db);
    initializeStaffDB(staff_db);
}

void ensureGameDBIndexes(sqlite::database& db) {
    ensure_indexes(db, db::k_game_schema, "game");
    apply_game_migrations(db);
}

void ensureChatDBIndexes(sqlite::database& db) {
    ensure_indexes(db, db::k_chat_schema, "chat");
    apply_chat_migrations(db);
}

void ensureStaffDBIndexes(sqlite::database& db) {
    ensure_indexes(db, db::k_staff_schema, "staff");
}

void ensureInvitesDBIndexes(sqlite::database& db) {
    ensure_indexes(db, db::k_invites_schema, "invites");
}
