/**************************************************************************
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
 * Utilities for MySQL based storage of routes, tracks, etc.
 */

#ifndef OPENCPN_NAVOBJ_DB_UTIL_H
#define OPENCPN_NAVOBJ_DB_UTIL_H

#include <wx/timer.h>
#include "notification.h"
#include "observable_evtvar.h"
#include "comm_appmsg.h"
#include <sqlite3.h>
#include "track.h"

// Utility support for incremental / as-needed vacuum operations
bool isVacuumNeeded(sqlite3* db, double threshold_percent = 25.0);
int getCurrentAutoVacuumMode(sqlite3* db);
void runIncrementalVacuum(sqlite3* db, long long free_pages_to_reclaim);
void runFullVacuum(sqlite3* db);

//  Utility support for navobj_db migration from v5.12.4 to v5.13.x+
bool dbNeedsMigration(sqlite3* db);
void migrateDatabase(sqlite3* db);

int getTrackPointCount(sqlite3* db, int trackId);

#endif  // OPENCPN_NAVOBJ_DB_UTIL_H
