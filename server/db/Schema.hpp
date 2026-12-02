#pragma once

#include <string>

namespace db {

// Connects with the libpq connection string, applies the baseline schema once,
// and records the migration version in schema_migrations. Idempotent.
bool initialize_schema(const std::string& conninfo,
                       const char* schema_sql,
                       const char* label,
                       std::string& error);

// Applies one numbered migration when its version is not yet recorded.
// Idempotent SQL is strongly preferred so a retry after an interrupted deploy
// is safe. Returns false on connection, SQL, or bookkeeping failure.
bool apply_migration(const std::string& conninfo, int version,
                     const char* name, const char* sql, std::string& error);

// Small admin helpers used by the invite CLI and operations scripts.
bool exec_command(const std::string& conninfo, const std::string& sql, std::string& error);

} // namespace db
