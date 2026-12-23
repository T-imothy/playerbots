
#include "playerbot/playerbot.h"
#include "playerbot/RaidLabTrace.h"
#include "BotReliabilityValue.h"
#include "AttackersValue.h"
#include "PossibleTargetsValue.h"
#include "EnemyPlayerValue.h"
#include "PossibleAttackTargetsValue.h"
#include "PvpValues.h"
#include "BattleGround/BattleGround.h"
#include "RtiTargetValue.h"

#include <algorithm>
#include <vector>

using namespace ai;
using namespace MaNGOS;

bool AttackersValue::EngagedAlteracNpc(Unit* target, Player* player)
{
    if (!player || !player->IsInWorld() || !player->IsAlive() || player->IsBeingTeleported() ||
        !player->InBattleGround() || ActualBattlegroundType(player)!=BATTLEGROUND_AV ||
        !target || !target->IsCreature() || !target->IsInWorld() || !target->IsAlive() ||
        !target->IsInCombat() || target->HasCharmer() || target->GetObjectGuid().IsPet() ||
        !player->IsInMap(target) || !player->IsWithinDistInMap(target,sPlayerbotAIConfig.sightDistance) ||
        !PossibleTargetsValue::IsValid(target,player) || PossibleAttackTargetsValue::HasBreakableCC(target,player) ||
        PossibleAttackTargetsValue::HasUnBreakableCC(target,player)) return false;
    BattleGround* bg=player->GetBattleGround();
    if (!bg || bg->GetStatus()!=STATUS_IN_PROGRESS) return false;
    Group* group=bg->GetBgRaid(player->GetBGTeam());
    if (!group || !group->IsMember(player->GetObjectGuid())) return false;
    if (InCombat(target,player,false)) return true;
    for (const auto& slot:group->GetMemberSlots())
    {
        Player* member=sObjectMgr.GetPlayer(slot.guid);
        if (!member || member==player || !member->IsInWorld() || !member->IsAlive() ||
            member->IsBeingTeleported() || member->HasCharmer() || member->duel ||
            member->GetBattleGround()!=bg || member->GetBGTeam()!=player->GetBGTeam() ||
            !player->IsInMap(member) || !member->IsInCombat() ||
            !player->IsWithinDistInMap(member,sPlayerbotAIConfig.sightDistance) ||
            !sServerFacade.IsFriendlyTo(player,member)) continue;
        // Only native engagement counts. A teammate's selection, objective or
        // queued pull command must not make an unpulled captain attackable.
        if (InCombat(target,member,false)) return true;
    }
    return false;
}

std::list<ObjectGuid> AttackersValue::Calculate()
{
    std::list<ObjectGuid> result;
    bool unmarkedAvFocus=false;
    if (!ai->AllowActivity(ALL_ACTIVITY))
        return result;

    if (!bot->IsInWorld())
        return result;

    if (bot->IsBeingTeleported())
        return result;

    if (bot->IsFlying() && WorldPosition(bot).currentHeight() > 10.0f)
        return result;

    // lost control, e.g. BG ended
    if (bot->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_CLIENT_CONTROL_LOST))
        return result;

    if (!ai->IsTank(bot) && ai->HasStrategy("focus rti targets", BotState::BOT_STATE_COMBAT))
    {
        Unit* rtiTarget = ai->GetUnit(AI_VALUE(ObjectGuid, "rti target"));

        if (rtiTarget && rtiTarget->IsInWorld() && rtiTarget->GetMapId() == bot->GetMapId())
        {
            return { rtiTarget->GetObjectGuid() };
        }

        // A skull still wins. Without one, AV teammates must be able to help
        // against an already engaged NPC without requiring BG leadership.
        if (ActualBattlegroundType(bot)!=BATTLEGROUND_AV) return result;
        unmarkedAvFocus=true;
    }

    // Keep the established owner/group/master aggregation below. The retired
    // ShareTargets shortcut queried "::<qualifier>", never "attackers".
    // Merely correcting that key would enable foreign-owner caches and could
    // drop this bot's attackers, duel and pet threats. Remove the ineffective
    // lookup instead of making that unsafe shortcut part of combat behavior.

    std::set<Unit*> targets;

    // Check if we only need one attacker
    bool getOne = false;
    if (!qualifier.empty())
    {
        getOne = stoi(qualifier);
    }

    std::set<ObjectGuid> invalidTargets;

    // Add the targets of the bot
    AddTargetsOf(bot, targets, invalidTargets, getOne);

    // Don't check for group member targets if we only need one
    if (targets.empty() || !getOne)
    {
        // Add the targets of the members of the group
        Group* group = bot->GetGroup();
        if (group && !bot->InBattleGround())
        {
            AddTargetsOf(group, targets, invalidTargets, getOne);
        }

        Player* master = GetMaster();
        if (master && !bot->InBattleGround() && (!group || master->GetGroup() != group))
            AddTargetsOf(master, targets, invalidTargets, getOne);
    }

    // Convert the targets to guids
    for (Unit* target : targets)
    {
        if (unmarkedAvFocus && !EngagedAlteracNpc(target,bot)) continue;
        result.push_back(target->GetObjectGuid());
    }

    return result;
}

void AttackersValue::AddTargetsOf(Group* group, std::set<Unit*>& targets, std::set<ObjectGuid>& invalidTargets, bool getOne)
{
    Group::MemberSlotList const& groupSlot = group->GetMemberSlots();
    for (Group::member_citerator itr = groupSlot.begin(); itr != groupSlot.end(); itr++)
    {
        // Only add group member targets that are alive and near the player
        Player* member = sObjectMgr.GetPlayer(itr->guid);
        if (member && (member != bot) &&
           sServerFacade.IsAlive(member) &&
           member->IsInWorld() &&
           !member->IsBeingTeleported() &&
           (member->GetMapId() == bot->GetMapId()) &&
           (sServerFacade.GetDistance2d(bot, member) <= GetRange()))
        {
            AddTargetsOf(member, targets, invalidTargets, getOne);

            // Finish early if we only need one target
            if (getOne && !targets.empty())
            {
                break;
            }
        }
    }
}

void AttackersValue::AddTargetsOf(Player* player, std::set<Unit*>& targets, std::set<ObjectGuid>& invalidTargets, bool getOne)
{
    if (!ai->IsSafe(player))
        return;

    std::vector<Unit*> units;
    if (PlayerbotAI* playerBot = player->GetPlayerbotAI())
        {
            const std::string range = std::to_string((int32)GetRange());
        const std::vector<std::string> qualifiers = { range, "1" };
            const std::list<ObjectGuid> possibleTargets = PAI_VALUE2(std::list<ObjectGuid>, "possible targets no los", Qualified::MultiQualify(qualifiers, ":"));
        if (!possibleTargets.empty())
            units.reserve(possibleTargets.size() + player->getAttackers().size() + 4);

            for (const ObjectGuid& guid : possibleTargets)
            {
                if (Unit* unit = ai->GetUnit(guid))
                units.push_back(unit);
            }

        if (Unit* currentTarget = ai->GetUnit(PAI_VALUE(ObjectGuid, "current target")))
            units.push_back(currentTarget);

        if (Unit* oldTarget = ai->GetUnit(PAI_VALUE(ObjectGuid, "old target")))
            units.push_back(oldTarget);

            if (bot == player)
            {
            if (Unit* attackTarget = playerBot->GetUnit(PAI_VALUE(ObjectGuid, "attack target")))
                units.push_back(attackTarget);

            if (Unit* pullTarget = ai->GetUnit(PAI_VALUE(ObjectGuid, "pull target")))
                units.push_back(pullTarget);
            }
        }

        for (Unit* attacker : player->getAttackers())
        {
        if (attacker)
            units.push_back(attacker);
        }

        if (bot == player && bot->duel && bot->duel->opponent)
        units.push_back(bot->duel->opponent);

        Pet* pet = player->GetPet();
        if (pet && sServerFacade.GetDistance2d(bot, pet) <= GetRange())
        {
            for (Unit* attacker : pet->getAttackers())
            {
            if (attacker)
                units.push_back(attacker);
            }
        }

    std::sort(units.begin(), units.end());
    units.erase(std::unique(units.begin(), units.end()), units.end());

        for (Unit* unit : units)
        {
        if (!ai->IsSafe(unit) || targets.find(unit) != targets.end())
                continue;

        const ObjectGuid guid = unit->GetObjectGuid();
        if (invalidTargets.find(guid) != invalidTargets.end() && !InCombat(unit, player))
            continue;

        if (!IsValid(unit, player, bot))
        {
            invalidTargets.insert(guid);
            continue;
        }

        targets.insert(unit);
                        unit->CallForAllControlledUnits(AddGuardiansHelper(targets), CONTROLLED_PET | CONTROLLED_GUARDIANS | CONTROLLED_CHARM | CONTROLLED_MINIPET | CONTROLLED_TOTEMS);

                        if (getOne)
                            break;
                        }
}

bool AttackersValue::InCombat(Unit* target, Player* player, bool checkPullTargets)
{
    Unit* victim = target->GetVictim();
    if (victim == player || target->getThreatManager().getThreat(player) > 0.0f)
        return true;

    if (Pet* pet = player->GetPet(); pet && (victim == pet || target->getThreatManager().getThreat(pet) > 0.0f))
        return true;

    return checkPullTargets && player->GetPlayerbotAI() &&
           (PAI_VALUE(ObjectGuid, "attack target") == target->GetObjectGuid() || PAI_VALUE(ObjectGuid, "pull target") == target->GetObjectGuid());
}

bool AttackersValue::IsValid(Unit* target, Player* player, Player* owner, bool checkInCombat, bool validatePossibleTarget)
{
    if (!target || !player)
        return false;

    Player* playerToCheckAgainst = owner != nullptr ? owner : player;
    if (validatePossibleTarget && (!target->IsInWorld() || target->GetMapId() != playerToCheckAgainst->GetMapId()))
        return false;

    Player* enemyPlayer = dynamic_cast<Player*>(target);
    if (!enemyPlayer && checkInCombat && !InCombat(target, player, (player == owner)) && !EngagedAlteracNpc(target, playerToCheckAgainst))
    {
        PlayerbotAI* playerAI = player->GetPlayerbotAI();
        if (!playerAI || playerAI->HasActivePlayerMaster() || !RtiTargetValue::IsTarget(player, target))
            return false;
    }

    // Validate possible target
    if (validatePossibleTarget && !PossibleTargetsValue::IsValid(target, playerToCheckAgainst))
    {
        return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
    }

    // If the target is a player
    if (enemyPlayer)
    {
        // Don't consider enemy players if pvp strategy is not set
        if (playerToCheckAgainst->GetPlayerbotAI() && !playerToCheckAgainst->GetPlayerbotAI()->HasStrategy("pvp", BotState::BOT_STATE_COMBAT))
        {
            return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
        }

        // Don't check distance on duel opponents
        if (!player->duel || (player->duel && (player->duel->opponent != target)))
        {
            // If the enemy player is not within sight distance
            if (!enemyPlayer->IsWithinDist(playerToCheckAgainst, EnemyPlayerValue::GetMaxAttackDistance(playerToCheckAgainst), false))
            {
                return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
            }

            // If the enemy player can't be reached (e.g. under the map)
            if (!EnemyPlayersValue::IsReachable(enemyPlayer, playerToCheckAgainst))
            {
                return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
            }
        }
    }

    if ((enemyPlayer || target->GetObjectGuid().IsPet()) &&
        sPlayerbotAIConfig.IsInPvpProhibitedZone(sServerFacade.GetAreaId(target)))
        return false;

    if (!enemyPlayer)
        {
        // If the target is evading
        const Creature* creature = dynamic_cast<Creature*>(target);
        if (creature && creature->GetCombatManager().IsInEvadeMode())
            {
                return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
            }
        }

    return !IgnoreTarget(target, playerToCheckAgainst);
}

bool AttackersValue::IgnoreTarget(Unit* target, Player* playerToCheckAgainst)
{
    if (!playerToCheckAgainst->GetPlayerbotAI())
        return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);

    PlayerbotAI* ai = playerToCheckAgainst->GetPlayerbotAI();
    AiObjectContext* context = ai->GetAiObjectContext();

    if (IsUnreachableTarget(ai, target)) return RaidLabMovementResult(playerToCheckAgainst, "attacker_ignore", __LINE__, true);

    //Ignore Hard hostiles while not already fighting.
    if (target->GetLevel() > (playerToCheckAgainst->GetLevel() + 5) && ai->GetState() == BotState::BOT_STATE_NON_COMBAT)
    {
        //When traveling a long distance.
        if (AI_VALUE(bool, "travel target traveling") && AI_VALUE2(float, "distance", "travel target") > sPlayerbotAIConfig.reactDistance)
            return RaidLabMovementResult(playerToCheckAgainst, "attacker_ignore", __LINE__, true);

        //When moving to master far away.
        if ((ai->HasStrategy("follow", BotState::BOT_STATE_NON_COMBAT) ||
            ai->HasStrategy("wander", BotState::BOT_STATE_NON_COMBAT)) &&
            AI_VALUE2(bool, "trigger active", "out of react range"))
            return RaidLabMovementResult(playerToCheckAgainst, "attacker_ignore", __LINE__, true);

        if (ai->GetMaster() && !ai->HasActivePlayerMaster())
        {
            Player* player = ai->GetMaster();

            //When master is traveling a long distance.
            if (PAI_VALUE(bool, "travel target traveling") && PAI_VALUE2(float, "distance", "travel target") > sPlayerbotAIConfig.reactDistance)
                return RaidLabMovementResult(playerToCheckAgainst, "attacker_ignore", __LINE__, true);
        }
    }

    if (!target->IsPlayer())
    {
        bool isDummy = false;


        if (WorldPosition(playerToCheckAgainst).isOverworld() && target->AI() && target->AI()->IsPreventingDeath())
        {

            isDummy = true;
        }

        uint32 entry = target->GetEntry();

#define TRAINING_DUMMY_NPC_ENTRY1 190013
#define TRAINING_DUMMY_NPC_ENTRY2 190014
#define TRAINING_DUMMY_NPC_ENTRY3 190015
#define THERAMORE_COMBAT_DUMMY 4952
#define NAXXRAMAS_COMBAT_DUMMY 16211
#ifdef MANGOSBOT_TWO
#define INITATES_TRAINING_DUMMY 32541
#endif

        switch (entry)
        {
        case TRAINING_DUMMY_NPC_ENTRY1:
        case TRAINING_DUMMY_NPC_ENTRY2:
        case TRAINING_DUMMY_NPC_ENTRY3:
        case THERAMORE_COMBAT_DUMMY:
        case NAXXRAMAS_COMBAT_DUMMY:
#ifdef MANGOSBOT_TWO
        case INITATES_TRAINING_DUMMY:
#endif
            isDummy = true;
        }

        if (isDummy && ai->GetFixedBotNumber(BotTypeNumber::DUMMY_ATTACK_NUMBER, 10, 0.2f)) //90% of bots, cycle every 5 min.
            return RaidLabMovementResult(playerToCheckAgainst, "attacker_ignore", __LINE__, true);
    }

    return RaidLabMovementResult(playerToCheckAgainst, "attacker_reject", __LINE__, false);
}

std::string AttackersValue::Format()
{
    std::ostringstream out;

    for (auto& target : value)
    {
        if(target != value.front())
        out << ",";

        WorldObject* wo = ai->GetWorldObject(target);

        if (wo)
            out << wo->GetName();
        else
            out << target;
    }

    return out.str();
}

std::list<ObjectGuid> AttackersTargetingMeValue::Calculate()
{
    std::list<ObjectGuid> result;

    const std::list<ObjectGuid>& attackers = AI_VALUE(std::list<ObjectGuid>, "attackers");
    for (const ObjectGuid& attackerGuid : attackers)
    {
        Unit* attacker = ai->GetUnit(attackerGuid);
        if (attacker && (attacker->GetTarget() == bot || attacker->GetVictim() == bot))
        {
            result.push_back(attackerGuid);
        }
    }

    return result;
}
