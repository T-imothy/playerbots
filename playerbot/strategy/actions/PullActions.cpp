
#include "playerbot/playerbot.h"
#include "playerbot/strategy/generic/PullStrategy.h"
#include "playerbot/strategy/values/AttackersValue.h"
#include "PullActions.h"
#include "PullDiagnostics.h"
#include "BotCommandAccess.h"
#include "NaxxramasPreparationActions.h"
#include "RazuviousPullActions.h"
#ifdef MANTECH_RAID_LAB
#include "World/RaidLab.h"
#endif
#include "playerbot/strategy/values/PositionValue.h"

using namespace ai;

const char* ai::PullFailureReason(PullFailure failure)
{
    switch (failure)
    {
        case PullFailure::None: return "ready";
        case PullFailure::NoTarget: return "no hostile target selected";
        case PullFailure::InvalidTarget: return "target cannot be pulled";
        case PullFailure::StrategyDisabled: return "pull strategy is disabled";
        case PullFailure::NoAction: return "no pull action is available";
        case PullFailure::NoRangedWeapon: return "no usable ranged weapon";
        case PullFailure::NoAmmo: return "ammunition is required";
        case PullFailure::OutOfRange: return "target is outside pull range";
        case PullFailure::NoLineOfSight: return "no line of sight";
        case PullFailure::NotKnown: return "pull spell is not known";
        case PullFailure::NotReady: return "pull spell is on cooldown";
        case PullFailure::InvalidState: return "current state prevents the pull";
        default: return "configured pull action is unavailable";
    }
}

PullFailure ai::GetPullReadiness(PlayerbotAI* ai, Unit* target)
{
    PullStrategy* strategy = PullStrategy::Get(ai);
    if (!strategy) return PullFailure::StrategyDisabled;
    Player* bot = ai->GetBot();
    if (!bot->IsInWorld() || !bot->IsAlive() || bot->IsBeingTeleported() || bot->HasCharmer())
        return PullFailure::InvalidState;
    if (!target) return PullFailure::NoTarget;
    if (!AttackersValue::IsValid(target, bot, nullptr, false)) return PullFailure::InvalidTarget;
    // Match the existing request gate; this diagnostic does not change which
    // classes currently require the ranged equipment slot to be populated.
    if (bot->getClass() != CLASS_DRUID && bot->getClass() != CLASS_PALADIN &&
        !bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
        return PullFailure::NoRangedWeapon;
    if (strategy->GetPullActionName().empty() ||
        !ai->GetAiObjectContext()->GetAction(strategy->GetPullActionName())) return PullFailure::NoAction;
    SpellCastResult result = SPELL_CAST_OK;
    const bool possible = ai->CanCastSpell(strategy->GetSpellName(), target, 0, nullptr, false, false, false, &result);
    switch (result)
    {
        case SPELL_FAILED_NEED_AMMO:
        case SPELL_FAILED_NO_AMMO: return PullFailure::NoAmmo;
        case SPELL_FAILED_EQUIPPED_ITEM:
        case SPELL_FAILED_EQUIPPED_ITEM_CLASS: return PullFailure::NoRangedWeapon;
        case SPELL_FAILED_OUT_OF_RANGE:
        case SPELL_FAILED_TOO_CLOSE: return PullFailure::OutOfRange;
        case SPELL_FAILED_LINE_OF_SIGHT: return PullFailure::NoLineOfSight;
        case SPELL_FAILED_NOT_KNOWN: return PullFailure::NotKnown;
        case SPELL_FAILED_NOT_READY: return PullFailure::NotReady;
        case SPELL_CAST_OK: return possible ? PullFailure::None : PullFailure::Unavailable;
        default: return PullFailure::InvalidState;
    }
}

bool PullCheckAction::Execute(Event& event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    if (!requester || !CanManageBotCommands(ai, requester))
        return false;

    if (getName() == "pull capability")
    {
        PullStrategy* strategy = PullStrategy::Get(ai);
        bool const capable = strategy && strategy->CanDoPullAction(nullptr);
        ai->TellPlayerNoFacing(requester, capable ? "I am capable of pulling with " + strategy->GetSpellName() + "." :
            "I don't have a usable pull action.");
        return true;
    }

    Unit* target = ai->GetUnit(requester->GetSelectionGuid());
    if (!target || !bot->IsInWorld() || !target->IsInWorld() || bot->GetMap() != target->GetMap())
    {
        ai->TellPlayerNoFacing(requester, "Select a target to check pull readiness.");
        return true;
    }
    PullFailure const reason = GetPullReadiness(ai, target);
    ai->TellPlayerNoFacing(requester, reason == PullFailure::None ? "I am ready to pull that target." :
        std::string("I can't pull that target: ") + PullFailureReason(reason) + ".");
    return true;
}

bool PullRequestAction::Execute(Event& event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    auto fail = [&](PullFailure reason) {
#ifdef MANTECH_RAID_LAB
        RaidLab::Event(bot, "pull_refused", uint64(reason), requester ? requester->GetObjectGuid().GetRawValue() : 0);
#endif
        if ((event.getSource() == "pull" || event.getSource() == "pull rti") && CanManageBotCommands(ai, requester))
            ai->TellPlayerNoFacing(requester, std::string("Pull failed: ") + PullFailureReason(reason) + ".",
                PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, true, true, true);
        return false;
    };
    PullStrategy* strategy = PullStrategy::Get(ai);
    if (!strategy)
    {
        return fail(PullFailure::StrategyDisabled);
    }

    Unit* target = GetTarget(event);
    if (!target)
    {
        return fail(PullFailure::NoTarget);
    }

    const float maxPullDistance = sPlayerbotAIConfig.reactDistance * 3;
    const float distanceToPullTarget = target->GetDistance(ai->GetBot());
    if (distanceToPullTarget > maxPullDistance)
    {
        return fail(PullFailure::OutOfRange);
    }

    if (!AttackersValue::IsValid(target, bot, nullptr, false))
    {
        return fail(PullFailure::InvalidTarget);
    }

    // A previous command must never leave this request in fallback mode.
    strategy->SetBodyPull(false);
    const bool crystalPull = IsRazuviousCrystalPull(ai, target) &&
        (event.getSource() == "pull" || event.getSource() == "pull rti") && CanManageBotCommands(ai, requester);
    if (!crystalPull && !strategy->CanDoPullAction(target))
    {
        const PullFailure reason = GetPullReadiness(ai, target);
        const bool explicitRequest = (event.getSource() == "pull" || event.getSource() == "pull rti") &&
            CanManageBotCommands(ai, requester);
        const bool missingRanged = reason == PullFailure::NoRangedWeapon ||
            reason == PullFailure::NoAmmo || reason == PullFailure::NotKnown;
        if (!sPlayerbotAIConfig.explicitBodyPull || !explicitRequest || !missingRanged ||
            !bot->IsAlive() || bot->HasCharmer() || bot->IsBeingTeleported())
            return fail(reason == PullFailure::None ? PullFailure::Unavailable : reason);
        strategy->SetBodyPull(true);
        ai->TellPlayerNoFacing(requester, "No usable ranged pull; approaching for a melee pull.");
    }

    //Set position to return to after pulling.
    PositionMap& posMap = AI_VALUE(PositionMap&, "position");
    PositionEntry pullPosition = posMap["pull"];

    pullPosition.Set(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId());
    posMap["pull"] = pullPosition;

    strategy->RequestPull(target);
#ifdef MANTECH_RAID_LAB
    RaidLab::Event(bot, "pull_accepted", target->GetObjectGuid().GetRawValue());
#endif
    strategy->SetRequester(requester ? requester->GetObjectGuid() : ObjectGuid());
    strategy->SetEncounterPreparationAllowed((event.getSource() == "pull" || event.getSource() == "pull rti") &&
        CanManageBotCommands(ai, requester));

    // Force change combat state to have a faster reaction time
    ai->OnCombatStarted();

    return true;
}

Unit* PullMyTargetAction::GetTarget(Event& event)
{
    Unit* target = nullptr;

    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    if (event.getSource() == "attack anything")
    {
        ObjectGuid guid = event.getObject();
        target = ai->GetCreature(guid);
    }
    else if (requester)
    {
        target = ai->GetUnit(requester->GetSelectionGuid());
    }

    return target;
}

Unit* PullRTITargetAction::GetTarget(Event& event)
{
    return ai->GetUnit(AI_VALUE(ObjectGuid, "rti target"));
}

bool PullStartAction::Execute(Event& event)
{
    PullStrategy* strategy = PullStrategy::Get(ai);
    // Encounter preparation uses the original request deadline. Never start
    // the shot while a closed-side raid or controlled tank is not ready.
    if (strategy && strategy->IsEncounterPreparationAllowed())
    {
        if (!NaxxramasGothikPullReady(ai) || !NaxxramasThaddiusPullReady(ai) || !RazuviousCrystalPullReady(ai)) return false;
        if (IsRazuviousCrystalPull(ai, strategy->GetTarget()))
        { strategy->OnPullStarted(); return true; }
    }
    bool result = false;
    if (strategy)
    {
        Unit* target = strategy->GetTarget();
        if (target)
        {
            const std::string preparation = strategy->GetPreActionName();
            const bool needsBearForm = bot->getClass() == CLASS_DRUID && preparation == "dire bear form";
            const bool hasBearForm = needsBearForm &&
                (bot->GetShapeshiftForm() == FORM_BEAR || bot->GetShapeshiftForm() == FORM_DIREBEAR);
            if (preparation.empty() || hasBearForm)
                result = true;
            else
            {
                // Direct action execution does not run action-node alternatives.
                // Low-level feral tanks must explicitly use their learned bear form.
                const std::string action = needsBearForm && !ai->HasSpell("dire bear form") ? "bear form" : preparation;
                result = ai->DoSpecificAction(action, event, true);
                if(result)
                    SetDuration(3000);
            }

            // A GCD/resource failure must leave required form preparation pending.
            // Advancing here strands the tank retrying feral Faerie Fire in caster
            // form. Keep the original request deadline and optional preparation
            // behavior (e.g. hunter Misdirection) unchanged.
            if (needsBearForm && !result)
                return false;

            // Set the pet on passive mode during the pull
            Pet* pet = bot->GetPet();
            if (pet)
            {
                UnitAI* creatureAI = ((Creature*)pet)->AI();
                if (creatureAI && !strategy->HasSavedPetReactState())
                {
                    strategy->SetPetReactState(creatureAI->GetReactState());
                    creatureAI->SetReactState(REACT_PASSIVE);
                }
            }

            strategy->OnPullStarted();
        }
    }

    return result;
}


PullAction::PullAction(PlayerbotAI* ai, std::string name) : CastSpellAction(ai, name)
{
    InitPullAction();
}

bool PullAction::Execute(Event& event)
{
    InitPullAction();

    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy)
    {
        Unit* target = strategy->GetTarget();
        if (target)
        {
            if (strategy->IsEncounterPreparationAllowed() && IsRazuviousCrystalPull(ai, target)) return ExecuteRazuviousCrystalPull(ai);
            if ((strategy->IsBodyPull() || ai->IsMelee(bot)) && bot->CanReachWithMeleeAttack(target))
            {
                SET_AI_VALUE(ObjectGuid, "current target", target->GetObjectGuid());
                if (ai->DoSpecificAction("melee", event, true))
                {
                    strategy->OnPullActionIssued();
                    return true;
                }
                return false;
            }
            if (strategy->IsBodyPull())
            {
                Event approach("reach pull");
                return ai->DoSpecificAction("reach pull", approach, true);
            }
            // Check if we are on pull range
            float distanceToTarget = target->GetDistance(bot);
#ifdef MANGOSBOT_ZERO
            // These raid bosses can have combat reach substantially larger
            // than their bounding radius. Match ReachPullAction's distance:
            // otherwise the approach says "close enough" while this gate
            // refuses to shoot forever. The selected spell still performs its
            // native range, LOS and state checks below.
            switch (bot->GetMapId())
            {
                case 249: case 309: case 409: case 469:
                case 509: case 531: case 533:
                    distanceToTarget = target->GetDistance(bot, true, DIST_CALC_COMBAT_REACH);
                    break;
                default: break;
            }
#endif
            // Being in range does not mean the approach is complete. In
            // particular, do not cancel a chase around a pillar or up stairs
            // before the same LOS check used by Shoot accepts the position.
            if (distanceToTarget <= strategy->GetRange() && sServerFacade.IsWithinLOSInMap(bot, target))
            {
                if (sServerFacade.isMoving(bot))
                {
                    // Force stop
                    ai->StopMoving();
                    // The shot trigger will retry after movement has stopped.
                    return false;
                }

                std::string actionName = strategy->GetPullActionName();

                // Execute the pull action
                SET_AI_VALUE(ObjectGuid, "current target", GetTarget()->GetObjectGuid());
                if (ai->DoSpecificAction(actionName, event, true))
                {
                    strategy->OnPullActionIssued(); // One accepted shot; keep the original deadline.
                    return true;
                }
                else
                    return false;
            }
            // If range or LOS is still blocked, retain the running approach.
            // The shot trigger schedules another reach/cast decision without
            // repeating pre-pull buffs or extending the command deadline.
        }
    }

    return false;
}

bool PullAction::isUseful()
{
    // This action can outlive a weapon or strategy change. Refresh the
    // strategy's spell before the inherited capability check runs.
    InitPullAction();
    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy && strategy->IsEncounterPreparationAllowed() && IsRazuviousCrystalPull(ai, strategy->GetTarget()))
        return !strategy->HasPullActionIssued() && !strategy->IsPullPendingToStart();
    return strategy && !strategy->HasPullActionIssued() && (strategy->IsBodyPull() || CastSpellAction::isUseful());
}

bool PullAction::isPossible()
{
    InitPullAction();

    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy)
    {
        Unit* target = strategy->GetTarget();
        if (strategy->IsEncounterPreparationAllowed() && IsRazuviousCrystalPull(ai, target)) return RazuviousCrystalPullReady(ai);
        if (strategy->IsBodyPull()) return target && target->IsAlive() && bot->IsInMap(target);
        std::string spellName = strategy->GetSpellName();
        if (!spellName.empty() && target)
        {
            if ((strategy->IsBodyPull() || ai->IsMelee(bot)) && bot->CanReachWithMeleeAttack(target))
                return true;
            if (!ai->CanCastSpell(spellName, target, 0, nullptr, true))
            {
                return false;
            }
        }
    }

    return true;
}

void PullAction::InitPullAction()
{
    // Get the pull action spell name from the strategy
    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy)
    {
        std::string spellName = strategy->GetSpellName();
        if (!spellName.empty())
        {
            SetSpellName(spellName);

            float spellRange;
            if (ai->GetSpellRange(spellName, &spellRange))
            {
                range = spellRange;
            }
        }
    }
}

bool PullEndAction::Execute(Event& event)
{
    PullStrategy* strategy = PullStrategy::Get(ai);
    if (strategy)
    {
        Unit* pullTarget = strategy->GetTarget();
        const bool engaged = pullTarget && pullTarget->IsInWorld() && bot->IsInMap(pullTarget) &&
            pullTarget->IsAlive() && pullTarget->IsInCombat();
        const bool expired = time(nullptr) - strategy->GetPullStartTime() >= strategy->GetMaxPullTime();
        const ObjectGuid requesterGuid = strategy->GetRequester();
        // Restore the pet react state
        Pet* pet = bot->GetPet();
        if (pet)
        {
            UnitAI* creatureAI = ((Creature*)pet)->AI();
            if (creatureAI && strategy->HasSavedPetReactState())
            {
                creatureAI->SetReactState(strategy->GetPetReactState());
                Unit* target = ai->GetUnit(AI_VALUE(ObjectGuid, "current target"));
                if (creatureAI->GetReactState() != REACT_PASSIVE && target)
                    creatureAI->AttackStart(target);
            }
        }

        // Remove the saved pull position
        AiObjectContext* context = ai->GetAiObjectContext();
        PositionMap& posMap = AI_VALUE(PositionMap&, "position");
        PositionEntry stayPosition = posMap["pull"];
        if (stayPosition.isSet())
        {
            posMap.erase("pull");
        }

        strategy->OnPullEnded();
        if (engaged)
        {
            SET_AI_VALUE(ObjectGuid, "current target", pullTarget->GetObjectGuid());
            ai->OnCombatStarted();
            // Uses ordinary attack/encounter validation, not fabricated threat.
            Unit* charm = bot->GetCharm();
            const bool nativeControlCleanup = event.getSource() == "naxx pull lifecycle" && bot->GetMapId() == 533 &&
                charm && charm->IsInWorld() && bot->IsInMap(charm) && charm->HasCharmer(bot->GetObjectGuid()) &&
                (charm->GetEntry() == 16803 || charm->GetEntry() == 16506);
            if (!nativeControlCleanup && ai->IsMelee(bot)) ai->DoSpecificAction("melee", event, true);
        }
        else if (expired)
        {
            if (ai->GetUnit(AI_VALUE(ObjectGuid, "current target")) == pullTarget)
                SET_AI_VALUE(ObjectGuid, "current target", ObjectGuid());
            Unit* requester = requesterGuid ? ai->GetUnit(requesterGuid) : nullptr;
            if (requester && requester->IsPlayer())
                ai->TellPlayerNoFacing(static_cast<Player*>(requester),
                    pullTarget && bot->GetMapId() == 533 && pullTarget->GetEntry() == 16060 ?
                    "Gothik pull stopped: both sides need a tank and healer in position, with an open, reachable gate. Prepare the raid and issue a new pull." :
                    "Pull stopped: the target did not engage before the timeout.");
        }
        return true;
    }

    return false;
}
