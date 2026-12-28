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

#include "MapMgr.h"
#include "MapPerfDiag.h"
#include "Config.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "GridDefines.h"
#include "GridTerrainLoader.h"
#include "Group.h"
#include "InstanceSaveMgr.h"
#include "LFGMgr.h"
#include "Language.h"
#include "Log.h"
#include "MapInstanced.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "TC9Sidecar.h"
#include "Transport.h"
#include "World.h"
#include "WorldPacket.h"
#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    struct MapPerfBucket
    {
        uint32 count = 0;
        uint64 sumWaitUs = 0;
        uint32 maxWaitUs = 0;
        uint64 sumExecUs = 0;
        uint32 maxExecUs = 0;

        void Record(uint32 waitUs, uint32 execUs)
        {
            ++count;
            sumWaitUs += waitUs;
            if (waitUs > maxWaitUs)
                maxWaitUs = waitUs;
            sumExecUs += execUs;
            if (execUs > maxExecUs)
                maxExecUs = execUs;
        }

        void Reset()
        {
            count = 0;
            sumWaitUs = 0;
            maxWaitUs = 0;
            sumExecUs = 0;
            maxExecUs = 0;
        }
    };

    inline int64 SteadyNowUs()
    {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    inline uint64 MapPerfKey(uint32 mapId, uint32 instanceId)
    {
        return (static_cast<uint64>(mapId) << 32) | static_cast<uint64>(instanceId);
    }

    MapTickDiagSnapshot g_lastMapTickDiag;
    std::unordered_map<uint64, uint32> g_mapEmaExecUs;
    std::vector<MapTaskTimingSlot> g_tickSlots;

    bool g_sortMapsByCost = true;
    int64 g_lastSortCfgRefreshUs = 0;

    int64 g_summaryStartUs = 0;
    uint32 g_sumTicks = 0;
    uint32 g_cntGe250 = 0;
    uint32 g_cntGe500 = 0;
    uint32 g_cntGe1000 = 0;
    uint64 g_sumWorldMs = 0;
    uint32 g_maxWorldMs = 0;
    uint64 g_sumSessionsMs = 0;
    uint32 g_maxSessionsMs = 0;
    uint64 g_sumLfg0Ms = 0;
    uint32 g_maxLfg0Ms = 0;
    uint64 g_sumMapWallMs = 0;
    uint32 g_maxMapWallMs = 0;
    uint64 g_sumDelayedMs = 0;
    uint32 g_maxDelayedMs = 0;
    uint64 g_sumBgMs = 0;
    uint32 g_maxBgMs = 0;
    uint64 g_sumCbMs = 0;
    uint32 g_maxCbMs = 0;
    uint64 g_sumScriptsMs = 0;
    uint32 g_maxScriptsMs = 0;
    uint64 g_sumAucMs = 0;
    uint32 g_maxAucMs = 0;
    uint32 g_maxQWaitOverallMs = 0;
    MapPerfBucket g_bucketMap1;
    MapPerfBucket g_bucketMap0;
    MapPerfBucket g_bucketMap571;
    MapPerfBucket g_bucketMap530;
    MapPerfBucket g_bucketBg;
}

MapTickDiagSnapshot const& GetLastMapTickDiag()
{
    return g_lastMapTickDiag;
}

void RecordMapPerfSummaryIfDue(uint32 worldTotalMs, uint32 sessionsMs, uint32 lfg0Ms,
                               uint32 bgMs, uint32 callbacksMs, uint32 scriptsMs,
                               uint32 auctionMailMs)
{
    int64 const nowUs = SteadyNowUs();
    if (g_summaryStartUs == 0)
        g_summaryStartUs = nowUs;

    ++g_sumTicks;
    if (worldTotalMs >= 250)
        ++g_cntGe250;
    if (worldTotalMs >= 500)
        ++g_cntGe500;
    if (worldTotalMs >= 1000)
        ++g_cntGe1000;

    g_sumWorldMs += worldTotalMs;
    if (worldTotalMs > g_maxWorldMs) g_maxWorldMs = worldTotalMs;
    g_sumSessionsMs += sessionsMs;
    if (sessionsMs > g_maxSessionsMs) g_maxSessionsMs = sessionsMs;
    g_sumLfg0Ms += lfg0Ms;
    if (lfg0Ms > g_maxLfg0Ms) g_maxLfg0Ms = lfg0Ms;
    g_sumMapWallMs += g_lastMapTickDiag.parallelWallMs;
    if (g_lastMapTickDiag.parallelWallMs > g_maxMapWallMs) g_maxMapWallMs = g_lastMapTickDiag.parallelWallMs;
    g_sumDelayedMs += g_lastMapTickDiag.delayedMs;
    if (g_lastMapTickDiag.delayedMs > g_maxDelayedMs) g_maxDelayedMs = g_lastMapTickDiag.delayedMs;
    g_sumBgMs += bgMs;
    if (bgMs > g_maxBgMs) g_maxBgMs = bgMs;
    g_sumCbMs += callbacksMs;
    if (callbacksMs > g_maxCbMs) g_maxCbMs = callbacksMs;
    g_sumScriptsMs += scriptsMs;
    if (scriptsMs > g_maxScriptsMs) g_maxScriptsMs = scriptsMs;
    g_sumAucMs += auctionMailMs;
    if (auctionMailMs > g_maxAucMs) g_maxAucMs = auctionMailMs;
    if (g_lastMapTickDiag.maxQueueWaitMs > g_maxQWaitOverallMs)
        g_maxQWaitOverallMs = g_lastMapTickDiag.maxQueueWaitMs;

    if (nowUs - g_summaryStartUs < 60000000LL || g_sumTicks == 0)
        return;

    auto avgMs = [](uint64 sum, uint32 cnt) -> uint32 {
        return cnt ? static_cast<uint32>(sum / cnt) : 0u;
    };
    auto avgUsToMs = [](uint64 sumUs, uint32 cnt) -> uint32 {
        return cnt ? static_cast<uint32>((sumUs / cnt) / 1000ULL) : 0u;
    };

    LOG_INFO("server.worldserver",
        "[PerfProbe][Summary60s] ticks={} ge250={} ge500={} ge1000={} sortByCost={} "
        "world(avg={} max={}) sess(avg={} max={}) lfg0(avg={} max={}) mapWall(avg={} max={}) "
        "delayed(avg={} max={}) bg(avg={} max={}) cb(avg={} max={}) scripts(avg={} max={}) auc(avg={} max={}) maxQWait={}ms | "
        "map1(n={} w={}/{}ms e={}/{}ms) map0(n={} w={}/{}ms e={}/{}ms) "
        "map571(n={} w={}/{}ms e={}/{}ms) map530(n={} w={}/{}ms e={}/{}ms) bgMaps(n={} w={}/{}ms e={}/{}ms)",
        g_sumTicks, g_cntGe250, g_cntGe500, g_cntGe1000, g_sortMapsByCost ? 1 : 0,
        avgMs(g_sumWorldMs, g_sumTicks), g_maxWorldMs,
        avgMs(g_sumSessionsMs, g_sumTicks), g_maxSessionsMs,
        avgMs(g_sumLfg0Ms, g_sumTicks), g_maxLfg0Ms,
        avgMs(g_sumMapWallMs, g_sumTicks), g_maxMapWallMs,
        avgMs(g_sumDelayedMs, g_sumTicks), g_maxDelayedMs,
        avgMs(g_sumBgMs, g_sumTicks), g_maxBgMs,
        avgMs(g_sumCbMs, g_sumTicks), g_maxCbMs,
        avgMs(g_sumScriptsMs, g_sumTicks), g_maxScriptsMs,
        avgMs(g_sumAucMs, g_sumTicks), g_maxAucMs,
        g_maxQWaitOverallMs,
        g_bucketMap1.count, avgUsToMs(g_bucketMap1.sumWaitUs, g_bucketMap1.count), g_bucketMap1.maxWaitUs / 1000U,
        avgUsToMs(g_bucketMap1.sumExecUs, g_bucketMap1.count), g_bucketMap1.maxExecUs / 1000U,
        g_bucketMap0.count, avgUsToMs(g_bucketMap0.sumWaitUs, g_bucketMap0.count), g_bucketMap0.maxWaitUs / 1000U,
        avgUsToMs(g_bucketMap0.sumExecUs, g_bucketMap0.count), g_bucketMap0.maxExecUs / 1000U,
        g_bucketMap571.count, avgUsToMs(g_bucketMap571.sumWaitUs, g_bucketMap571.count), g_bucketMap571.maxWaitUs / 1000U,
        avgUsToMs(g_bucketMap571.sumExecUs, g_bucketMap571.count), g_bucketMap571.maxExecUs / 1000U,
        g_bucketMap530.count, avgUsToMs(g_bucketMap530.sumWaitUs, g_bucketMap530.count), g_bucketMap530.maxWaitUs / 1000U,
        avgUsToMs(g_bucketMap530.sumExecUs, g_bucketMap530.count), g_bucketMap530.maxExecUs / 1000U,
        g_bucketBg.count, avgUsToMs(g_bucketBg.sumWaitUs, g_bucketBg.count), g_bucketBg.maxWaitUs / 1000U,
        avgUsToMs(g_bucketBg.sumExecUs, g_bucketBg.count), g_bucketBg.maxExecUs / 1000U);

    g_summaryStartUs = nowUs;
    g_sumTicks = g_cntGe250 = g_cntGe500 = g_cntGe1000 = 0;
    g_sumWorldMs = g_sumSessionsMs = g_sumLfg0Ms = g_sumMapWallMs = g_sumDelayedMs = 0;
    g_sumBgMs = g_sumCbMs = g_sumScriptsMs = g_sumAucMs = 0;
    g_maxWorldMs = g_maxSessionsMs = g_maxLfg0Ms = g_maxMapWallMs = g_maxDelayedMs = 0;
    g_maxBgMs = g_maxCbMs = g_maxScriptsMs = g_maxAucMs = g_maxQWaitOverallMs = 0;
    g_bucketMap1.Reset();
    g_bucketMap0.Reset();
    g_bucketMap571.Reset();
    g_bucketMap530.Reset();
    g_bucketBg.Reset();
}

MapMgr::MapMgr()
{
    i_timer[3].SetInterval(sWorld->getIntConfig(CONFIG_INTERVAL_MAPUPDATE));
    mapUpdateStep = 0;
    _nextInstanceId = 0;
}

MapMgr::~MapMgr()
{
}

MapMgr* MapMgr::instance()
{
    static MapMgr instance;
    return &instance;
}

void MapMgr::Initialize()
{
    int num_threads(sWorld->getIntConfig(CONFIG_NUMTHREADS));

    // Start mtmaps if needed
    if (num_threads > 0)
        m_updater.activate(num_threads);
}

void MapMgr::InitializeVisibilityDistanceInfo()
{
    for (MapMapType::iterator iter = i_maps.begin(); iter != i_maps.end(); ++iter)
        (*iter).second->InitVisibilityDistance();
}

Map* MapMgr::CreateBaseMap(uint32 id)
{
    Map* map = FindBaseMap(id);

    if (!map)
    {
        std::lock_guard<std::mutex> guard(Lock);

        map = FindBaseMap(id);
        if (!map) // pussywizard: check again after acquiring mutex
        {
            MapEntry const* entry = sMapStore.LookupEntry(id);
            ASSERT(entry);

            if (entry->Instanceable())
                map = new MapInstanced(id);
            else
                map = new Map(id, 0, REGULAR_DIFFICULTY);

            i_maps[id] = map;

            if (!entry->Instanceable())
            {
                map->LoadRespawnTimes();
                map->LoadCorpseData();
            }

            map->OnCreateMap();
        }
    }

    ASSERT(map);
    return map;
}

Map* MapMgr::FindBaseNonInstanceMap(uint32 mapId) const
{
    Map* map = FindBaseMap(mapId);
    if (map && map->Instanceable())
        return nullptr;
    return map;
}

Map* MapMgr::CreateMap(uint32 id, Player* player)
{
    Map* m = CreateBaseMap(id);

    if (m && m->Instanceable())
        m = ((MapInstanced*)m)->CreateInstanceForPlayer(id, player);

    return m;
}

Map* MapMgr::FindMap(uint32 mapid, uint32 instanceId) const
{
    Map* map = FindBaseMap(mapid);
    if (!map)
        return nullptr;

    if (!map->Instanceable())
        return instanceId == 0 ? map : nullptr;

    return ((MapInstanced*)map)->FindInstanceMap(instanceId);
}

Map::EnterState MapMgr::PlayerCannotEnter(uint32 mapid, Player* player, bool loginCheck)
{
    MapEntry const* entry = sMapStore.LookupEntry(mapid);
    if (!entry)
        return Map::CANNOT_ENTER_NO_ENTRY;

    if (!entry->IsDungeon())
        return Map::CAN_ENTER;

    InstanceTemplate const* instance = sObjectMgr->GetInstanceTemplate(mapid);
    if (!instance)
        return Map::CANNOT_ENTER_UNINSTANCED_DUNGEON;

    Difficulty targetDifficulty, requestedDifficulty;
    targetDifficulty = requestedDifficulty = player->GetDifficulty(entry->IsRaid());
    // Get the highest available difficulty if current setting is higher than the instance allows
    MapDifficulty const* mapDiff = GetDownscaledMapDifficultyData(entry->MapID, targetDifficulty);
    if (!mapDiff)
    {
        player->SendTransferAborted(mapid, TRANSFER_ABORT_DIFFICULTY, requestedDifficulty);
        return Map::CANNOT_ENTER_DIFFICULTY_UNAVAILABLE;
    }

    //Bypass checks for GMs
    if (player->IsGameMaster())
        return Map::CAN_ENTER;

    char const* mapName = entry->name[player->GetSession()->GetSessionDbcLocale()];

    if (!sScriptMgr->OnPlayerCanEnterMap(player, entry, instance, mapDiff, loginCheck))
        return Map::CANNOT_ENTER_UNSPECIFIED_REASON;

    Group* group = player->GetGroup();
    if (entry->IsRaid() && mapid != sConfigMgr->GetOption<uint32>("WarbandCamp.Homestead.MapId", 920) /* Personal Homestead */)
    {
        // can only enter in a raid group
        if ((!group || !group->isRaidGroup()) && !sWorld->getBoolConfig(CONFIG_INSTANCE_IGNORE_RAID))
        {
            // probably there must be special opcode, because client has this string constant in GlobalStrings.lua
            /// @todo: this is not a good place to send the message
            player->GetSession()->SendAreaTriggerMessage(LANG_INSTANCE_RAID_GROUP_ONLY, mapName);
            LOG_DEBUG("maps", "MAP: Player '{}' must be in a raid group to enter instance '{}'", player->GetName(), mapName);
            return Map::CANNOT_ENTER_NOT_IN_RAID;
        }
    }

    // xinef: dont allow LFG Group to enter other instance that is selected
    if (group)
        if (group->isLFGGroup())
            if (!sLFGMgr->inLfgDungeonMap(group->GetGUID(), mapid, targetDifficulty))
            {
                player->SendTransferAborted(mapid, TRANSFER_ABORT_MAP_NOT_ALLOWED);
                return Map::CANNOT_ENTER_UNSPECIFIED_REASON;
            }

    if (!player->IsAlive())
    {
        if (player->HasCorpse())
        {
            // let enter in ghost mode in instance that connected to inner instance with corpse
            uint32 corpseMap = player->GetCorpseLocation().GetMapId();
            do
            {
                if (corpseMap == mapid)
                    break;

                InstanceTemplate const* corpseInstance = sObjectMgr->GetInstanceTemplate(corpseMap);
                corpseMap = corpseInstance ? corpseInstance->Parent : 0;
            } while (corpseMap);

            if (!corpseMap)
            {
                WorldPacket data(SMSG_CORPSE_NOT_IN_INSTANCE, 0);
                player->SendDirectMessage(&data);
                LOG_DEBUG("maps", "MAP: Player '{}' does not have a corpse in instance '{}' and cannot enter.", player->GetName(), mapName);
                return Map::CANNOT_ENTER_CORPSE_IN_DIFFERENT_INSTANCE;
            }
            LOG_DEBUG("maps", "MAP: Player '{}' has corpse in instance '{}' and can enter.", player->GetName(), mapName);
        }
        else
        {
            LOG_DEBUG("maps", "Map::PlayerCannotEnter - player '{}' is dead but does not have a corpse!", player->GetName());
            return Map::CANNOT_ENTER_CORPSE_IN_DIFFERENT_INSTANCE;
        }
    }

    // if map exists - check for being full, etc.
    if (!loginCheck) // for login this is done by the calling function
    {
        uint32 destInstId = sInstanceSaveMgr->PlayerGetDestinationInstanceId(player, mapid, targetDifficulty);
        if (destInstId)
            if (Map* boundMap = FindMap(mapid, destInstId))
                if (Map::EnterState denyReason = boundMap->CannotEnter(player, loginCheck))
                    return denyReason;
    }

    // players are only allowed to enter 5 instances per hour
    if (entry->IsNonRaidDungeon() && (!group || !group->isLFGGroup() || !group->IsLfgRandomInstance()))
    {
        uint32 instaceIdToCheck = 0;
        if (InstanceSave* save = sInstanceSaveMgr->PlayerGetInstanceSave(player->GetGUID(), mapid, player->GetDifficulty(entry->IsRaid())))
            instaceIdToCheck = save->GetInstanceId();

        // instaceIdToCheck can be 0 if save not found - means no bind so the instance is new
        if (!player->CheckInstanceCount(instaceIdToCheck))
        {
            player->SendTransferAborted(mapid, TRANSFER_ABORT_TOO_MANY_INSTANCES);
            return Map::CANNOT_ENTER_TOO_MANY_INSTANCES;
        }
    }

    //Other requirements
    return player->Satisfy(sObjectMgr->GetAccessRequirement(mapid, targetDifficulty), mapid, true) ? Map::CAN_ENTER : Map::CANNOT_ENTER_UNSPECIFIED_REASON;
}

void MapMgr::Update(uint32 diff)
{
    for (uint8 i = 0; i < 4; ++i)
        i_timer[i].Update(diff);

    int64 const cfgNowUs = SteadyNowUs();
    if (g_lastSortCfgRefreshUs == 0 || cfgNowUs - g_lastSortCfgRefreshUs >= 5000000LL)
    {
        g_sortMapsByCost = sConfigMgr->GetOption<bool>("Performance.SortMapsByCost", true);
        g_lastSortCfgRefreshUs = cfgNowUs;
    }

    uint8 const currentStep = mapUpdateStep;
    // Pick the maps before the first job is queued, workers write what HasPartialUpdateWork() reads
    std::vector<std::pair<Map*, uint32>> mapUpdates;
    MapMapType::iterator iter = i_maps.begin();
    for (; iter != i_maps.end(); ++iter)
    {
        bool full = mapUpdateStep < 3 && ((mapUpdateStep == 0 && !iter->second->IsBattlegroundOrArena() && !iter->second->IsDungeon()) || (mapUpdateStep == 1 && iter->second->IsBattlegroundOrArena()) || (mapUpdateStep == 2 && iter->second->IsDungeon()));
        if (full || iter->second->HasPartialUpdateWork())
            mapUpdates.emplace_back(iter->second, uint32(full ? i_timer[mapUpdateStep].GetCurrent() : 0));
    }

    if (g_sortMapsByCost && mapUpdates.size() > 1)
    {
        std::stable_sort(mapUpdates.begin(), mapUpdates.end(),
            [](std::pair<Map*, uint32> const& a, std::pair<Map*, uint32> const& b)
            {
                bool const aFull = a.second > 0;
                bool const bFull = b.second > 0;
                if (aFull != bFull)
                    return aFull;
                auto const itA = g_mapEmaExecUs.find(MapPerfKey(a.first->GetId(), a.first->GetInstanceId()));
                auto const itB = g_mapEmaExecUs.find(MapPerfKey(b.first->GetId(), b.first->GetInstanceId()));
                uint32 const costA = itA != g_mapEmaExecUs.end() ? itA->second : 0u;
                uint32 const costB = itB != g_mapEmaExecUs.end() ? itB->second : 0u;
                return costA > costB;
            });
    }

    g_tickSlots.resize(mapUpdates.size());
    int64 const parallelStartUs = SteadyNowUs();
    int64 lfg1Us = 0;

    // pussywizard: lfg compatibles update, schedule before maps so it is processed from the very beginning
    if (m_updater.activated())
    {
        m_updater.schedule_lfg_update(diff);
    }
    else
    {
        int64 const l0 = SteadyNowUs();
        sLFGMgr->Update(diff, 1);
        lfg1Us = SteadyNowUs() - l0;
    }

    for (size_t idx = 0; idx < mapUpdates.size(); ++idx)
    {
        Map* map = mapUpdates[idx].first;
        uint32 const mapDiff = mapUpdates[idx].second;
        MapTaskTimingSlot& slot = g_tickSlots[idx];
        slot.mapId = map->GetId();
        slot.instanceId = map->GetInstanceId();
        slot.playerCount = map->GetPlayersCountExceptGMs();
        slot.isFull = mapDiff > 0;
        slot.isBg = map->IsBattlegroundOrArena();
        slot.queuedUs = SteadyNowUs();
        slot.startUs = 0;
        slot.endUs = 0;

        if (m_updater.activated())
            m_updater.schedule_update(*map, mapDiff, diff, &slot);
        else
        {
            slot.startUs = slot.queuedUs;
            map->Update(mapDiff, diff);
            slot.endUs = SteadyNowUs();
        }
    }

    if (m_updater.activated())
        m_updater.wait();

    int64 const parallelEndUs = SteadyNowUs();

    g_lastMapTickDiag.step = currentStep;
    g_lastMapTickDiag.scheduledMaps = static_cast<uint32>(mapUpdates.size());
    g_lastMapTickDiag.lfg1Ms = static_cast<uint32>(std::max<int64>(0, lfg1Us) / 1000LL);
    g_lastMapTickDiag.parallelWallMs = static_cast<uint32>(std::max<int64>(0, parallelEndUs - parallelStartUs) / 1000LL);
    g_lastMapTickDiag.maxQueueWaitMs = 0;
    g_lastMapTickDiag.topCount = 0;

    for (size_t idx = 0; idx < g_tickSlots.size(); ++idx)
    {
        MapTaskTimingSlot const& slot = g_tickSlots[idx];
        if (slot.startUs <= 0 || slot.endUs <= 0)
            continue;
        uint32 const waitUs = static_cast<uint32>(std::max<int64>(0, slot.startUs - slot.queuedUs));
        uint32 const execUs = static_cast<uint32>(std::max<int64>(0, slot.endUs - slot.startUs));
        uint32 const waitMs = waitUs / 1000U;
        if (waitMs > g_lastMapTickDiag.maxQueueWaitMs)
            g_lastMapTickDiag.maxQueueWaitMs = waitMs;

        if (slot.isFull)
        {
            uint64 const key = MapPerfKey(slot.mapId, slot.instanceId);
            auto it = g_mapEmaExecUs.find(key);
            if (it == g_mapEmaExecUs.end())
                g_mapEmaExecUs.emplace(key, execUs);
            else
                it->second = (it->second * 3U + execUs) / 4U;

            if (slot.mapId == 1) g_bucketMap1.Record(waitUs, execUs);
            else if (slot.mapId == 0) g_bucketMap0.Record(waitUs, execUs);
            else if (slot.mapId == 571) g_bucketMap571.Record(waitUs, execUs);
            else if (slot.mapId == 530) g_bucketMap530.Record(waitUs, execUs);
            else if (slot.isBg) g_bucketBg.Record(waitUs, execUs);
        }

        uint32 const totalMs = (waitUs + execUs) / 1000U;
        uint8 insertPos = g_lastMapTickDiag.topCount;
        for (uint8 t = 0; t < g_lastMapTickDiag.topCount; ++t)
        {
            if (totalMs > (g_lastMapTickDiag.top[t].waitMs + g_lastMapTickDiag.top[t].execMs))
            {
                insertPos = t;
                break;
            }
        }
        if (insertPos < 4)
        {
            uint8 const newCount = std::min<uint8>(4, g_lastMapTickDiag.topCount + 1);
            for (int t = newCount - 1; t > insertPos; --t)
                g_lastMapTickDiag.top[t] = g_lastMapTickDiag.top[t - 1];
            g_lastMapTickDiag.top[insertPos] = { slot.mapId, slot.instanceId, slot.playerCount, waitMs, execUs / 1000U, slot.isFull };
            g_lastMapTickDiag.topCount = newCount;
        }
    }

    int64 const delayedStartUs = SteadyNowUs();
    if (mapUpdateStep < 3)
    {
        for (iter = i_maps.begin(); iter != i_maps.end(); ++iter)
        {
            bool full = ((mapUpdateStep == 0 && !iter->second->IsBattlegroundOrArena() && !iter->second->IsDungeon()) || (mapUpdateStep == 1 && iter->second->IsBattlegroundOrArena()) || (mapUpdateStep == 2 && iter->second->IsDungeon()));
            if (full)
                iter->second->DelayedUpdate(uint32(i_timer[mapUpdateStep].GetCurrent()));
        }

        i_timer[mapUpdateStep].SetCurrent(0);
        ++mapUpdateStep;
    }

    if (mapUpdateStep == 3 && i_timer[3].Passed())
    {
        mapUpdateStep = 0;
        i_timer[3].SetCurrent(0);
    }

    g_lastMapTickDiag.delayedMs = static_cast<uint32>(std::max<int64>(0, SteadyNowUs() - delayedStartUs) / 1000LL);
}

void MapMgr::DoDelayedMovesAndRemoves()
{
}

bool MapMgr::ExistMapAndVMap(uint32 mapid, float x, float y)
{
    GridCoord p = Acore::ComputeGridCoord(x, y);
    return GridTerrainLoader::ExistMap(mapid, p.x_coord, p.y_coord) && GridTerrainLoader::ExistVMap(mapid, p.x_coord, p.y_coord);
}

bool MapMgr::IsValidMAP(uint32 mapid, bool startUp)
{
    MapEntry const* mEntry = sMapStore.LookupEntry(mapid);

    if (startUp)
    {
        return mEntry != nullptr;
    }
    else
    {
        return mEntry && (!mEntry->IsDungeon() || sObjectMgr->GetInstanceTemplate(mapid));
    }

    /// @todo: add check for battleground template
}

void MapMgr::UnloadAll()
{
    for (MapMapType::iterator iter = i_maps.begin(); iter != i_maps.end();)
    {
        iter->second->UnloadAll();
        delete iter->second;
        i_maps.erase(iter++);
    }

    if (m_updater.activated())
        m_updater.deactivate();
}

void MapMgr::GetNumInstances(uint32& dungeons, uint32& battlegrounds, uint32& arenas)
{
    for (MapMapType::iterator itr = i_maps.begin(); itr != i_maps.end(); ++itr)
    {
        Map* map = itr->second;
        if (!map->Instanceable())
            continue;
        MapInstanced::InstancedMaps& maps = ((MapInstanced*)map)->GetInstancedMaps();
        for (MapInstanced::InstancedMaps::iterator mitr = maps.begin(); mitr != maps.end(); ++mitr)
        {
            if (mitr->second->IsDungeon()) dungeons++;
            else if (mitr->second->IsBattleground()) battlegrounds++;
            else if (mitr->second->IsBattleArena()) arenas++;
        }
    }
}

void MapMgr::GetNumPlayersInInstances(uint32& dungeons, uint32& battlegrounds, uint32& arenas, uint32& spectators)
{
    for (MapMapType::iterator itr = i_maps.begin(); itr != i_maps.end(); ++itr)
    {
        Map* map = itr->second;
        if (!map->Instanceable())
            continue;
        MapInstanced::InstancedMaps& maps = ((MapInstanced*)map)->GetInstancedMaps();
        for (MapInstanced::InstancedMaps::iterator mitr = maps.begin(); mitr != maps.end(); ++mitr)
        {
            if (mitr->second->IsDungeon()) dungeons += ((InstanceMap*)mitr->second)->GetPlayers().getSize();
            else if (mitr->second->IsBattleground()) battlegrounds += ((InstanceMap*)mitr->second)->GetPlayers().getSize();
            else if (mitr->second->IsBattleArena())
            {
                uint32 spect = 0;
                if (BattlegroundMap* bgmap = mitr->second->ToBattlegroundMap())
                    if (Battleground* bg = bgmap->GetBG())
                        spect = bg->GetSpectators().size();

                arenas += ((InstanceMap*)mitr->second)->GetPlayers().getSize() - spect;
                spectators += spect;
            }
        }
    }
}

void MapMgr::InitInstanceIds()
{
    _nextInstanceId = 1;

    QueryResult result = CharacterDatabase.Query("SELECT MAX(id) FROM instance");
    if (result)
    {
        uint32 maxId = (*result)[0].Get<uint32>();
        _instanceIds.resize(maxId + 1);
    }
}

void MapMgr::RegisterInstanceId(uint32 instanceId)
{
    // Allocation was done in InitInstanceIds()
    _instanceIds[instanceId] = true;

    // Instances are pulled in ascending order from db and _nextInstanceId is initialized with 1,
    // so if the instance id is used, increment
    if (_nextInstanceId == instanceId)
        ++_nextInstanceId;
}

uint32 MapMgr::GenerateInstanceId()
{
    if (sToCloud9Sidecar->ClusterModeEnabled())
        return sToCloud9Sidecar->GenerateInstanceGuid();

    uint32 newInstanceId = _nextInstanceId;

    // find the lowest available id starting from the current _nextInstanceId
    while (_nextInstanceId < 0xFFFFFFFF && ++_nextInstanceId < _instanceIds.size() && _instanceIds[_nextInstanceId]);

    if (_nextInstanceId == 0xFFFFFFFF)
    {
        LOG_ERROR("server.worldserver", "Instance ID overflow!! Can't continue, shutting down server. ");
        World::StopNow(ERROR_EXIT_CODE);
    }

    return newInstanceId;
}
