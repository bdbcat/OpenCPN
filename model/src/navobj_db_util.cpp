/***************************************************************************
 *   Copyright (C) 2025 by David S. Register                               *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, see <https://www.gnu.org/licenses/>. *
 **************************************************************************/

/**
 * \file
 *
 * Implement navobj_db_util.h -- Utilities related to MySQL based storage
 */

#include <cmath>
#include <iomanip>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <wx/dir.h>
#include <wx/filename.h>

#include "model/base_platform.h"
#include "model/comm_appmsg_bus.h"
#include "model/navobj_db.h"
#include "model/navutil_base.h"
#include "model/notification.h"
#include "model/notification_manager.h"
#include "model/routeman.h"

// Function to check if a VACUUM is necessary based on a numerical heuristic
bool isVacuumNeeded(sqlite3* db, double threshold_percent = 25.0) {
  long long total_pages = 0;
  long long free_pages = 0;

  // Get total page count
  // The pragma returns a single row, single column result (an integer)
  sqlite3_stmt* stmt_count;
  if (sqlite3_prepare_v2(db, "PRAGMA page_count;", -1, &stmt_count, NULL) ==
      SQLITE_OK) {
    if (sqlite3_step(stmt_count) == SQLITE_ROW) {
      total_pages = sqlite3_column_int64(stmt_count, 0);
    }
    sqlite3_finalize(stmt_count);
  } else {
    std::cerr << "Failed to read page_count: " << sqlite3_errmsg(db)
              << std::endl;
    return false;
  }

  // Get freelist count
  sqlite3_stmt* stmt_free;
  if (sqlite3_prepare_v2(db, "PRAGMA freelist_count;", -1, &stmt_free, NULL) ==
      SQLITE_OK) {
    if (sqlite3_step(stmt_free) == SQLITE_ROW) {
      free_pages = sqlite3_column_int64(stmt_free, 0);
    }
    sqlite3_finalize(stmt_free);
  } else {
    std::cerr << "Failed to read freelist_count: " << sqlite3_errmsg(db)
              << std::endl;
    return false;
  }

  if (total_pages > 0) {
    double free_ratio = (static_cast<double>(free_pages) / total_pages) * 100.0;
    std::cout << "Database statistics: Total pages = " << total_pages
              << ", Free pages = " << free_pages
              << ", Free ratio = " << free_ratio << "%" << std::endl;

    return free_ratio >= threshold_percent;
  }

  return false;  // Cannot vacuum an empty DB
}

int getCurrentAutoVacuumMode(sqlite3* db) {
  int mode = 0;  // Default is NONE (0)
  sqlite3_stmt* stmt;
  const char* sql = "PRAGMA auto_vacuum;";

  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
    if (sqlite3_step(stmt) == SQLITE_ROW) {
      mode = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
  } else {
    mode = -1;
  }
  return mode;
}

// Function to execute an incremental vacuum based on the number of free pages
// found
void runIncrementalVacuum(sqlite3* db, long long free_pages_to_reclaim) {
  if (free_pages_to_reclaim <= 0) {
    return;
  }
  // You can choose to reclaim all free pages found, or just a batch (e.g.,
  // limit to 1000 pages at a time) to keep the operation extremely fast and
  // non-disruptive.
  long long pages_to_vacuum = std::min(free_pages_to_reclaim, 1000LL);

  // The SQL command requires a numeric argument: PRAGMA incremental_vacuum(N);
  std::string sql =
      "PRAGMA incremental_vacuum(" + std::to_string(pages_to_vacuum) + ");";

  //  std::cout << "Running incremental_vacuum to reclaim up to " <<
  //  pages_to_vacuum << " pages..." << std::endl;

  int rc = sqlite3_exec(db, sql.c_str(), NULL, NULL, NULL);
  if (rc != SQLITE_OK) {
    // std::cerr << "incremental_vacuum failed: " << sqlite3_errmsg(db) <<
    // std::endl;
  } else {
    // std::cout << "incremental_vacuum attempt complete. Check freelist_count
    // to see actual reclaimed amount." << std::endl;
  }
}

// Function to execute VACUUM
void runFullVacuum(sqlite3* db) {
  // VACUUM can take time and lock the database; it's best done during off-peak
  // times.
  int rc = sqlite3_exec(db, "VACUUM;", NULL, NULL, NULL);
  if (rc != SQLITE_OK) {
    std::cerr << "VACUUM failed: " << sqlite3_errmsg(db) << std::endl;
  } else {
    std::cout << "VACUUM complete." << std::endl;
  }
}

//  Migrate navobj_db to new layout for improved performance.

bool dbNeedsMigration(sqlite3* db) {
  auto columnExists = [&](const char* table, const char* column) -> bool {
    std::string sql = "PRAGMA table_info(" + std::string(table) + ");";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK)
      return false;

    bool found = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      const char* colName =
          reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
      if (colName && strcmp(colName, column) == 0) {
        found = true;
        break;
      }
    }
    sqlite3_finalize(stmt);
    return found;
  };

  bool hasTrackId = columnExists("tracks", "id");
  bool hasGuidPk = !hasTrackId;  // if "id" doesn't exist, guid is primary key
  bool hasTrackGuid = columnExists("trk_points", "track_guid");
  bool hasTs = columnExists("trk_points", "ts");

  // Needs migration if using old style GUID PK or missing new columns
  return hasGuidPk || hasTrackGuid || !hasTs;
}

static void execOrThrow(sqlite3* db, const char* sql) {
  char* err = nullptr;
  if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
    std::string msg = err ? err : "Unknown SQLite error";
    sqlite3_free(err);
    throw std::runtime_error(msg);
  }
}

// Migrate navobj_db from OCPN v5.12.4  to  v5.13.x +

void migrateDatabase(sqlite3* db) {
  try {
    std::cout << "[Migration] Starting migration..." << std::endl;

    execOrThrow(db, "PRAGMA foreign_keys = OFF;");
    execOrThrow(db, "BEGIN IMMEDIATE;");

    // 1. Create new tracks table
    execOrThrow(db, R"(
            CREATE TABLE tracks_new (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                guid TEXT UNIQUE NOT NULL,
                name TEXT,
                description TEXT,
                visibility INTEGER,
                start_string TEXT,
                end_string TEXT,
                width INTEGER,
                style INTEGER,
                color TEXT,
                created_at INTEGER
            );
        )");

    // 2. Copy data into tracks_new
    execOrThrow(db, R"(
            INSERT INTO tracks_new (
                guid, name, description, visibility,
                start_string, end_string, width, style, color,
                created_at
            )
            SELECT
                guid, name, description, visibility,
                start_string, end_string, width, style, color,
                strftime('%s', created_at)
            FROM tracks;
        )");

    // 3. Create GUID → ID mapping table
    execOrThrow(db, R"(
            CREATE TEMP TABLE track_guid_map AS
            SELECT guid, id FROM tracks_new;
        )");

    // 4. Create new trk_points table
    execOrThrow(db, R"(
            CREATE TABLE trk_points_new (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                track_id INTEGER NOT NULL,
                latitude REAL NOT NULL,
                longitude REAL NOT NULL,
                ts INTEGER NOT NULL,
                point_order INTEGER NOT NULL
            );
        )");

    // 5. Copy points with join + timestamp conversion
    execOrThrow(db, R"(
            INSERT INTO trk_points_new (
                track_id, latitude, longitude, ts, point_order
            )
            SELECT
                m.id,
                p.latitude,
                p.longitude,
                strftime('%s', p.timestamp),
                p.point_order
            FROM trk_points p
            JOIN track_guid_map m ON p.track_guid = m.guid;
        )");

    // 6. Drop old tables
    execOrThrow(db, "DROP TABLE trk_points;");
    execOrThrow(db, "DROP TABLE tracks;");

    // 7. Rename new tables
    execOrThrow(db, "ALTER TABLE tracks_new RENAME TO tracks;");
    execOrThrow(db, "ALTER TABLE trk_points_new RENAME TO trk_points;");

    // 8. Re-enable FKs
    execOrThrow(db, "PRAGMA foreign_keys = ON;");

    // 9. Create performance indexes
    execOrThrow(db, R"(
            CREATE INDEX idx_points_track_order
            ON trk_points(track_id, point_order);
        )");

    execOrThrow(db, "CREATE INDEX idx_tracks_guid ON tracks(guid);");
    execOrThrow(db,
                "CREATE INDEX idx_points_track_id ON trk_points(track_id);");

    execOrThrow(db, "COMMIT;");

    // Optional, but highly recommended
    // execOrThrow(db, "VACUUM;");

    std::cout << "[Migration] Completed successfully." << std::endl;
  }

  catch (const std::exception& ex) {
    std::cerr << "[Migration] ERROR: " << ex.what() << std::endl;
    std::cerr << "[Migration] Rolling back..." << std::endl;
    sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
    throw;  // rethrow to inform caller
  }
}

int getTrackPointCount(sqlite3* db, int trackId) {
  const char* sql = R"(
        SELECT COUNT(*)
        FROM trk_points
        WHERE track_id = ?
    )";

  sqlite3_stmt* stmt;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    fprintf(stderr, "Count prepare failed: %s\n", sqlite3_errmsg(db));
    return -1;
  }

  sqlite3_bind_int(stmt, 1, trackId);

  int count = -1;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    count = sqlite3_column_int(stmt, 0);
  }

  sqlite3_finalize(stmt);
  return count;
}
