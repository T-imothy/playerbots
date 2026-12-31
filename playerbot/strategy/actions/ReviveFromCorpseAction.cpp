
#include "playerbot/playerbot.h"
#include "playerbot/BotWindow.h"
#include "AreaTriggerAction.h"
#include "ReviveFromCorpseAction.h"
#include "playerbot/PlayerbotFactory.h"
#include "playerbot/PlayerbotAIConfig.h"
#include "playerbot/FleeManager.h"
#include "playerbot/TravelMgr.h"
#include "playerbot/ServerFacade.h"
#include "playerbot/strategy/values/DeadValues.h"
#include <array>
#include <atomic>

#include "playerbot/RandomPlayerbotMgr.h"

using namespace ai;

namespace
{
// Reuse timed travel only for an unobserved, unattached world ghost.
// Re-evaluate on every pass, including when a player comes online.
bool BackgroundGhost(PlayerbotAI* ai, Player* bot, Event& event, WorldPosition const& dest)
{
    static const bool enabled = sConfig.GetBoolDefault("Playerbot.BoundedMaintenance", true);
    return enabled && !event.getOwner() && !bot->isRealPlayer() && !ai->HasRealPlayerMaster() &&
        !ai->HasActivePlayerMaster() && !bot->GetGroup() && bot->IsInWorld() && !bot->IsAlive() &&
        bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST) && !bot->IsBeingTeleported() &&
        !bot->GetTransport() && !bot->InBattleGround() && !bot->InBattleGroundQueue() && !bot->GetInstanceId() &&
        bot->GetMap() && !bot->GetMap()->IsDungeon() && dest.getMapId() == bot->GetMapId() &&
        dest.isValid() && sRandomPlayerbotMgr.GetPlayers().empty();
}
}

#ifdef MANGOSBOT_TWO
namespace
{
// Wrath stores the portal ID as the AreaTriggerMap key rather than a field in
// AreaTrigger. Match the selected native entrance against registered IDs and
// retain only the ID. Validate every cached hit in case the GM reloads data.
uint32 EntranceTriggerId(uint32 destinationMap, AreaTrigger const* entrance)
{
    if (!entrance) return 0;
    static std::array<std::atomic<uint32>, 1024> cache{};
    const bool cacheable = destinationMap < cache.size();
    const uint32 previous = cacheable ? cache[destinationMap].load(std::memory_order_relaxed) : 0;
    if (previous && sAreaTriggerStore.LookupEntry(previous) &&
        sObjectMgr.GetAreaTrigger(previous) == entrance) return previous;
    for (uint32 id = 1; id < sAreaTriggerStore.GetNumRows(); ++id)
        if (sAreaTriggerStore.LookupEntry(id) && sObjectMgr.GetAreaTrigger(id) == entrance)
        {
            if (cacheable) cache[destinationMap].store(id, std::memory_order_relaxed);
            return id;
        }
    return 0;
}
}
#endif

bool ReviveFromCorpseAction::Execute(Event& event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    Player* master = ai->GetGroupMaster();
    Corpse* corpse = bot->GetCorpse();

    // follow master when master revives
    WorldPacket& p = event.getPacket();
    if (!p.empty() && p.GetOpcode() == CMSG_RECLAIM_CORPSE && master && !corpse && sServerFacade.IsAlive(bot))
    {
        if (sServerFacade.IsDistanceLessThan(AI_VALUE2(float, "distance", "master target"), sPlayerbotAIConfig.farDistance))
        {
            std::string defaultMovementStrategy = ai->GetDefaultMovementStrategy();

            if (!ai->HasStrategy(defaultMovementStrategy, BotState::BOT_STATE_NON_COMBAT))
            {
                ai->TellPlayerNoFacing(requester, "Welcome back!", PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, false);
                ai->ChangeStrategy("+" + defaultMovementStrategy + ",-stay", BotState::BOT_STATE_NON_COMBAT);
                return true;
            }
        }
    }

    if (!corpse)
        return false;

    if (corpse->GetGhostTime() + bot->GetCorpseReclaimDelay(corpse->GetType() == CORPSE_RESURRECTABLE_PVP) > time(nullptr))
        return false;

    if (master)
    {
        //Revive with master.
        if (bot != master && sServerFacade.UnitIsDead(master) && master->GetCorpse() && sServerFacade.IsDistanceLessThan(AI_VALUE2(float, "distance", "master target"), sPlayerbotAIConfig.farDistance))
            return false;
    }

    sLog.outDetail("Bot #%d %s:%d <%s> revives at body", bot->GetGUIDLow(), bot->GetTeam() == ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName());

    ai->StopMoving();
    WorldPacket packet(CMSG_RECLAIM_CORPSE);
    packet << bot->GetObjectGuid();
    bot->GetSession()->HandleReclaimCorpseOpcode(packet);

    sPlayerbotAIConfig.logEvent(ai, "ReviveFromCorpseAction");

    return true;
}

bool FindCorpseAction::Execute(Event& event)
{
    if (bot->InBattleGround())
        return false;

    Corpse* corpse = bot->GetCorpse();
    if (!corpse)
        return false;

    // A ghost outside its corpse's dungeon must enter through the native
    // portal. Corpse coordinates belong to a different map; walking directly
    // to them or waiting next to a dead human leader cannot recover the bot.
    const MapEntry* corpseMap = sMapStore.LookupEntry(corpse->GetMapId());
    if (sPlayerbotAIConfig.dungeonCorpseRecovery && !bot->IsAlive() &&
        corpseMap && corpseMap->IsDungeon() && bot->GetMapId() != corpse->GetMapId())
    {
        const AreaTrigger* entrance = sObjectMgr.GetMapEntranceTrigger(corpse->GetMapId());
#ifdef MANGOSBOT_TWO
        const uint32 triggerId = EntranceTriggerId(corpse->GetMapId(), entrance);
#else
        const uint32 triggerId = entrance ? entrance->entry : 0;
#endif
        const AreaTriggerEntry* trigger = triggerId ? sAreaTriggerStore.LookupEntry(triggerId) : nullptr;
        if (!trigger) return false; // No invented entrance or forced resurrection.
        if (bot->GetMapId() != trigger->mapid ||
            bot->GetDistance(trigger->x, trigger->y, trigger->z) > sPlayerbotAIConfig.sightDistance)
            return MoveTo(trigger->mapid, trigger->x, trigger->y, trigger->z);
        WorldPacket packet(CMSG_AREATRIGGER);
        packet << triggerId;
        Event portal("reach area trigger", packet);
        ReachAreaTriggerAction approach(ai);
        const bool result = approach.Execute(portal);
        SetDuration(std::max(approach.GetDuration(), sPlayerbotAIConfig.reactDelay));
        return result;
    }

    Player* master = ai->GetGroupMaster();
    if (master)
    {
        if (!master->GetPlayerbotAI() && sServerFacade.IsDistanceLessThan(AI_VALUE2(float, "distance", "master target"), sPlayerbotAIConfig.farDistance))
        {
            return false;
        }
    }

    WorldPosition botPos(bot), corpsePos(corpse), moveToPos = corpsePos, masterPos(master);
    float reclaimDist = CORPSE_RECLAIM_RADIUS - 5.0f;
    float corpseDist = botPos.distance(corpsePos);

    if (!corpsePos) //Corpse is at 0,0,0,0
        return false;

    //If player fell through terrain move corpse to player position.
    if (bot->isRealPlayer() && botPos.getMapId() == moveToPos.getMapId())
    {
        //Try to correct the position upward.
        if (!moveToPos.ClosestCorrectPoint(5.0f, 500.0f, bot->GetInstanceId()))
        {
            //Revive in place.
            corpse->Relocate(botPos.getX(), botPos.getY(), botPos.getZ());
            corpsePos = corpse;
            corpseDist = botPos.distance(corpsePos);
        }
        else
        {
            corpse->Relocate(moveToPos.getX(), moveToPos.getY(), moveToPos.getZ());
            corpsePos = corpse;
            corpseDist = botPos.distance(corpsePos);
        }
    }

    int64 deadTime = time(nullptr) - corpse->GetGhostTime();

    bool moveToMaster = master && master != bot && masterPos.fDist(corpsePos) < reclaimDist;

    //Should we ressurect? If so, return false.
    if (corpseDist < reclaimDist)
    {
        if (moveToMaster) //We are near master.
        {
            if (botPos.fDist(masterPos) < sPlayerbotAIConfig.spellDistance)
                return false;
        }
        else if (deadTime > 8 * MINUTE) //We have walked too long already.
            return false;
        else
        {
            std::list<ObjectGuid> units = AI_VALUE(std::list<ObjectGuid>, "possible targets no los");

            if (botPos.getUnitsAggro(units, bot) == 0) //There are no mobs near.
                return false;
        }
    }

    //If we are getting close move to a save ressurrection spot instead of just the corpse.
    if (corpseDist < sPlayerbotAIConfig.reactDistance)
    {
        if (moveToMaster)
        {
            if (ai->HasStrategy("debug move", BotState::BOT_STATE_NON_COMBAT))
            {
                std::ostringstream out;
                out << "Moving to revive near master.";
                ai->TellPlayerNoFacing(GetMaster(), out);
            }
            moveToPos = masterPos;
        }
        else
        {
            FleeManager manager(bot, reclaimDist, 0.0, urand(0, 1), moveToPos);

            if (manager.isUseful())
            {
                float rx, ry, rz;
                if (manager.CalculateDestination(&rx, &ry, &rz))
                {
                    if (ai->HasStrategy("debug move", BotState::BOT_STATE_NON_COMBAT))
                    {
                        std::ostringstream out;
                        out << "Moving to revive some where safe.";
                        ai->TellPlayerNoFacing(GetMaster(), out);
                    }
                    moveToPos = WorldPosition(moveToPos.getMapId(), rx, ry, rz, 0.0);
                }
                else if (!moveToPos.GetReachableRandomPointOnGround(bot, reclaimDist, urand(0, 1)))
                {
                    if (ai->HasStrategy("debug move", BotState::BOT_STATE_NON_COMBAT))
                    {
                        std::ostringstream out;
                        out << "Moving to revive at corpse.";
                        ai->TellPlayerNoFacing(GetMaster(), out);
                    }
                    moveToPos = corpsePos;
                }
            }
        }
    }
    else
    {
        if (ai->HasStrategy("debug move", BotState::BOT_STATE_NON_COMBAT))
        {
            std::ostringstream out;
            out << "Moving towards corpse.";
            ai->TellPlayerNoFacing(GetMaster(), out);
        }
    }

    //Actual mobing part.
    bool moved = false;

    bool const quietGhost = BackgroundGhost(ai, bot, event, moveToPos);
    if (quietGhost ||
        (!ai->AllowActivity(DETAILED_MOVE_ACTIVITY) && !ai->HasPlayerNearby(moveToPos, 0.0f)))
    {
        if (!(bot->GetSpeed(MOVE_RUN) > 0.0f)) return false;
        uint32 delay = sServerFacade.GetDistance2d(bot, corpse) / bot->GetSpeed(MOVE_RUN);
        delay = std::min(delay, uint32(10 * MINUTE)); //Cap time to get to corpse at 10 minutes.

        if (quietGhost && delay > BotBackground::ghostSeconds(bot->GetGUIDLow()))
        {
            delay = BotBackground::ghostSeconds(bot->GetGUIDLow());
            BotWindow::Add(BotWindow::GhostTrip);
        }
        if (deadTime > delay)
        {
            bot->GetMotionMaster()->Clear();
            if (!PlayerbotAI::TeleportSafe(bot, moveToPos.getMapId(), moveToPos.getX(), moveToPos.getY(), moveToPos.getZ(), 0))
                return false;
            if (quietGhost) BotWindow::Add(BotWindow::GhostArrived);
            if (bot->isRealPlayer())
                bot->SendHeartBeat();
        }

        moved = true;
    }
    else
    {
#ifndef MANGOSBOT_ZERO
        if (bot->IsMovingIgnoreFlying())
            moved = true;
#else
        if (bot->IsMoving())
            moved = true;
#endif
        else
        {

            auto const walkStart = BotWindow::Clock::now();
            moved = MoveTo(moveToPos.getMapId(), moveToPos.getX(), moveToPos.getY(), moveToPos.getZ(), false, false);
            BotWindow::Time(BotWindow::CorpseWalkUs, walkStart);

            if (!moved && !ai->HasActivePlayerMaster()) //We could not move to coprse. Try spirithealer instead.
            {
                moved = ai->DoSpecificAction("spirit healer", Event(), true);
            }
        }
    }

    return moved;
}

bool FindCorpseAction::isUseful()
{
    if (bot->InBattleGround())
        return false;

    return bot->GetCorpse();
}

bool SpiritHealerAction::Execute(Event& event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    Corpse* corpse = bot->GetCorpse();
    if (!corpse)
    {
        ai->TellPlayerNoFacing(requester, "I am not a spirit");
        return false;
    }

    uint32 dCount = AI_VALUE(uint32, "death count");
    auto const choiceStart = BotWindow::Clock::now();
    GuidPosition grave = AI_VALUE(GuidPosition, "best graveyard");
    BotWindow::Time(BotWindow::GraveChoiceUs, choiceStart);

    //something went wrong
    if (!grave)
    {
        //prevent doing weird stuff OR GOING TO 0,0,0
        sLog.outDetail(
            "ERROR: no graveyard in SpiritHealerAction for bot #%d %s:%d <%s>, evacuating to prevent weird behavior",
            bot->GetGUIDLow(),
            bot->GetTeam() == ALLIANCE ? "A" : "H",
            bot->GetLevel(),
            bot->GetName()
        );
        ai->DoSpecificAction("repop");
        return false;
    }

    if (grave && grave.fDist(bot) < sPlayerbotAIConfig.sightDistance)
    {
        bool foundSpiritHealer = false;
        std::list<ObjectGuid> npcs = AI_VALUE(std::list<ObjectGuid>, "nearest npcs");
        for (std::list<ObjectGuid>::iterator i = npcs.begin(); i != npcs.end(); i++)
        {
            Unit* unit = ai->GetUnit(*i);
            if (unit && unit->HasFlag(UNIT_NPC_FLAGS, UNIT_NPC_FLAG_SPIRITHEALER))
            {
                foundSpiritHealer = true;
                break;
            }
        }

        if (!foundSpiritHealer)
        {
            sLog.outDetail("Bot #%d %s:%d <%s> can't find a spirit healer", bot->GetGUIDLow(), bot->GetTeam() == ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName());
            ai->TellPlayerNoFacing(requester, "Cannot find any spirit healer nearby");
        }


        sLog.outDetail("Bot #%d %s:%d <%s> revives at spirit healer", bot->GetGUIDLow(), bot->GetTeam() == ALLIANCE ? "A" : "H", bot->GetLevel(), bot->GetName());
        PlayerbotChatHandler ch(bot);
        bot->ResurrectPlayer(0.5f, !ai->HasCheat(BotCheatMask::repair));
        bot->DurabilityLossAll(0.25f, true);

        bot->SpawnCorpseBones();
        auto const saveStart = BotWindow::Clock::now();
        bot->SaveToDB();
        BotWindow::Time(BotWindow::GraveSaveUs, saveStart);
        context->GetValue<ObjectGuid>("current target")->Set(ObjectGuid());
        bot->SetSelectionGuid(ObjectGuid());
        ai->TellPlayer(requester, BOT_TEXT("hello"), PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, false);
        sPlayerbotAIConfig.logEvent(ai, "ReviveFromSpiritHealerAction");

        return true;
    }

    bool shouldTeleportToGY = false;

    const int64 deadTime = time(nullptr) - corpse->GetGhostTime();

    // Prevent taking too long to go to corpse (10 mins)
    // no need to wait longer, because bot is probably stuck in navigating issues
    shouldTeleportToGY = deadTime > uint32(10 * MINUTE);

    // Check if we can teleport to the graveyard when nobody is looking
    bool const quietGhost = corpse && corpse->GetMapId()==bot->GetMapId() && BackgroundGhost(ai, bot, event, grave);
    if (!shouldTeleportToGY && quietGhost)
    {
        // Wait out the journey instead of constructing a full long-distance
        // navmesh route while waiting for the simulated travel time.
        const float speed = bot->GetSpeed(MOVE_RUN);
        if (!(speed > 0.0f)) return false;
        float const limit = float(BotBackground::ghostSeconds(bot->GetGUIDLow()));
        float const travelTime = grave.fDist(bot) / speed;
        if (travelTime > limit) BotWindow::Add(BotWindow::GhostTrip);
        const float delay = std::min(limit, travelTime);
        if (deadTime <= delay)
        {
            SetDuration(1000);
            return true;
        }
        shouldTeleportToGY = true;
    }
    if (!shouldTeleportToGY && !ai->AllowActivity(DETAILED_MOVE_ACTIVITY) && !ai->HasPlayerNearby(WorldPosition(grave), 0.0f))
    {
        //Time a bot would take to travel to it's corpse.
        uint32 delay = sServerFacade.GetDistance2d(bot, corpse) / bot->GetSpeed(MOVE_RUN);
        //Cap time to get to corpse at 10 minutes.
        delay = std::min(delay, uint32(10 * MINUTE));

        shouldTeleportToGY = deadTime > delay;
    }

    if (ai->HasStrategy("debug move", BotState::BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        out << "Moving towards graveyard.";
        ai->TellPlayerNoFacing(GetMaster(), out);
    }

    if (shouldTeleportToGY)
    {
        bot->GetMotionMaster()->Clear();
        if (!PlayerbotAI::TeleportSafe(bot, grave.getMapId(), grave.getX(), grave.getY(), grave.getZ(), 0))
            return false;
        if (quietGhost) BotWindow::Add(BotWindow::GhostArrived);
        if (bot->isRealPlayer())
            bot->SendHeartBeat();
        return true;
    }
    else
    {
        static bool const throttle = sConfig.GetBoolDefault("Playerbot.BoundedMaintenance", true);
        bool const background = throttle && !event.getOwner() && !ai->HasRealPlayerMaster() &&
            !bot->InBattleGround() && !bot->GetInstanceId() && !bot->GetGroup() && !bot->isRealPlayer();
        uint32 const now = WorldTimer::getMSTime();
        if (background && retryAt && retryCorpse == corpse->GetObjectGuid() && retryMap == bot->GetMapId() &&
            int32(retryAt - now) > 0)
        {
            BotWindow::Add(BotWindow::PathRetry);
            return false;
        }
        retryAt = 0;
        auto const walkStart = BotWindow::Clock::now();
        ObjectGuid const corpseId = corpse->GetObjectGuid();
        uint32 const currentMap = bot->GetMapId();
        bool const moved = MoveTo(grave.getMapId(), grave.getX(), grave.getY(), grave.getZ(), false, false);
        BotWindow::Time(BotWindow::GraveWalkUs, walkStart);
        if (background && !moved)
        {
            retryCorpse = corpseId;
            retryMap = currentMap;
            retryAt = now + 2000;
        }
        return moved;
    }
}

bool SpiritHealerAction::isUseful()
{
    if (bot->InBattleGround())
        return false;

    return bot->HasFlag(PLAYER_FLAGS, PLAYER_FLAGS_GHOST);
}
