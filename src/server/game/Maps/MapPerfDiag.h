/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef _MAP_PERF_DIAG_H_INCLUDED
#define _MAP_PERF_DIAG_H_INCLUDED

#include "Define.h"

struct MapTaskTimingSlot
{
    uint32 mapId = 0;
    uint32 instanceId = 0;
    uint32 playerCount = 0;
    bool isFull = false;
    bool isBg = false;
    int64 queuedUs = 0;
    int64 startUs = 0;
    int64 endUs = 0;
};

struct MapSlowEntry
{
    uint32 mapId = 0;
    uint32 instanceId = 0;
    uint32 players = 0;
    uint32 waitMs = 0;
    uint32 execMs = 0;
    bool isFull = false;
};

struct MapTickDiagSnapshot
{
    uint8 step = 0;
    uint32 scheduledMaps = 0;
    uint32 lfg1Ms = 0;
    uint32 parallelWallMs = 0;
    uint32 delayedMs = 0;
    uint32 maxQueueWaitMs = 0;
    uint8 topCount = 0;
    MapSlowEntry top[4];
};

MapTickDiagSnapshot const& GetLastMapTickDiag();
void RecordMapPerfSummaryIfDue(uint32 worldTotalMs, uint32 sessionsMs, uint32 lfg0Ms,
                               uint32 bgMs, uint32 callbacksMs, uint32 scriptsMs,
                               uint32 auctionMailMs);

#endif // _MAP_PERF_DIAG_H_INCLUDED
