#include "playerbot/strategy/SoloMovementRecovery.h"
#include "Util/DevDiagnostics.h"

#include "playerbot/playerbot.h"
#include "playerbot/BotIncidentHistory.h"
#include "playerbot/BotWindow.h"
#include "playerbot/RandomPlayerbotMgr.h"
#include <stdarg.h>
#include <iomanip>

#include "Engine.h"
#include "warrior/WarriorCombatPolicy.h"
#include "actions/GenericActions.h"
#include "actions/MovementActions.h"
#include "playerbot/PlayerbotAIConfig.h"
#include "playerbot/PlayerbotDiagnostics.h"
#include "playerbot/CombatDiagnostics.h"
#include "playerbot/PerformanceMonitor.h"

#include <chrono>

#ifdef BUILD_ELUNA
#include "LuaEngine/LuaEngine.h"
#endif

using namespace ai;

namespace
{
    bool BackgroundMaintenance(PlayerbotAI* ai, Action* action, const Event& event)
    {
        if (!BotBackground::maintenance(action->getName()) || event.getOwner()) return false;
        auto* p=ai->GetBot();
        return p && p->IsInWorld() && p->IsAlive() && !p->IsBeingTeleported() &&
            !p->IsInCombat() && !p->InBattleGround() && !p->InBattleGroundQueue() &&
            !p->GetInstanceId() && p->GetMap() && p->GetMap()->IsContinent() &&
            !ai->IsRealPlayer() && !ai->HasRealPlayerMaster() && !ai->HasActivePlayerMaster() &&
            sRandomPlayerbotMgr.GetPlayers().empty();
    }

    bool IsExplicitPlayerCommand(Action* action, const Event& event)
    {
        if (!dynamic_cast<ChatCommandAction*>(action))
            return false;

        Player* requester = event.getOwner();
        return requester && requester->isRealPlayer();
    }
}

std::atomic<uint64> Engine::suppressedImpossibleActions{0};
std::atomic<uint64> Engine::suppressedFailedActions{0};
std::atomic<uint64> Engine::actionFailureCacheEntries{0};
std::atomic<uint64> Engine::actionFailureCachePeakEntries{0};
std::atomic<uint64> Engine::expiredActionFailureEntries{0};
std::atomic<uint64> Engine::evictedActionFailureEntries{0};

uint64 Engine::GetSuppressedImpossibleActions()
{
    return suppressedImpossibleActions.load(std::memory_order_relaxed);
}

uint64 Engine::GetSuppressedFailedActions()
{
    return suppressedFailedActions.load(std::memory_order_relaxed);
}

uint64 Engine::GetActionFailureCacheEntries()
{
    return actionFailureCacheEntries.load(std::memory_order_relaxed);
}

uint64 Engine::GetActionFailureCachePeakEntries()
{
    return actionFailureCachePeakEntries.load(std::memory_order_relaxed);
}

uint64 Engine::GetExpiredActionFailureEntries()
{
    return expiredActionFailureEntries.load(std::memory_order_relaxed);
}

uint64 Engine::GetEvictedActionFailureEntries()
{
    return evictedActionFailureEntries.load(std::memory_order_relaxed);
}

void Engine::UpdateActionFailureCachePeak(uint64 value)
{
    uint64 current = actionFailureCachePeakEntries.load(std::memory_order_relaxed);
    while (current < value &&
        !actionFailureCachePeakEntries.compare_exchange_weak(current, value, std::memory_order_relaxed))
    {
    }
}

std::string Engine::GetFailureKey(Action* action, const Event& event, ActionResult reason) const
{
    std::ostringstream out;
    out << action->getName() << '|' << event.getSource() << '|';
    if (Unit* target = action->GetTarget())
        out << target->GetObjectGuid().GetRawValue();
    else
        out << 0;
    out << '|' << static_cast<uint32>(reason);
    return out.str();
}

std::string Engine::GetFailureReadiness(Action* action) const
{
    auto spell = dynamic_cast<CastSpellAction*>(action);
    auto movement = dynamic_cast<MovementAction*>(action);
    if (!spell && !movement) return "";
    Player* bot = ai->GetBot();
    std::ostringstream out;
    if (spell) out << bot->GetPower(bot->GetPowerType()) << '|' << uint32(bot->GetShapeshiftForm()) << '|';
    out << bot->GetPositionX() << '|' << bot->GetPositionY() << '|' << bot->GetPositionZ();
    if (Unit* target = action->GetTarget())
        out << '|' << target->GetPositionX() << '|' << target->GetPositionY() << '|' << target->GetPositionZ();
    // Native possibility includes resources, cooldown, range/LOS and proc state.
    // Recheck only actions with a live failure entry, not every scheduled action.
    if (spell) out << '|' << spell->isPossible();
    // A failed approach is no longer the same failure after either endpoint
    // moves or native movement control returns. Keep unchanged failed paths
    // throttled, but do not retain their delay through the next raid pull.
    if (movement) out << '|' << ai->CanMove();
    return out.str();
}

bool Engine::IsFailureBackedOff(Action* action, const Event& event, ActionResult reason) const
{
    // A fresh player request must be evaluated and receive its normal reply.
    // Retry throttling applies to autonomous decisions, not chat commands.
    if (IsExplicitPlayerCommand(action, event))
        return false;

    auto existing = actionFailures.find(GetFailureKey(action, event, reason));
    if (existing == actionFailures.end())
        return false;

    const uint32 now = WorldTimer::getMSTime();
    if (static_cast<int32>(existing->second.retryAfter - now) <= 0) return false;
    if (existing->second.background)
    {
        if (!BackgroundMaintenance(ai, action, event)) return false;
        // The key includes the recipient. A newly available party buff can
        // run immediately, even during the longer maintenance cooldown.
        if (reason==ACTION_RESULT_IMPOSSIBLE && action->isPossible()) return false;
        BotWindow::Add(BotWindow::MaintenanceRetry);
        return true;
    }
    return existing->second.readiness == GetFailureReadiness(action);
}

void Engine::RecordFailure(Action* action, const Event& event, ActionResult reason)
{
    if (sPlayerbotAIConfig.incidentHistory && reason == ACTION_RESULT_IMPOSSIBLE)
        BotIncidentHistory::ActionResult(ai, action->getName(), false, true);
    if (IsExplicitPlayerCommand(action, event))
        return;

    if (!sPlayerbotAIConfig.failedActionRetryBase || !sPlayerbotAIConfig.failedActionRetryMax)
    {
        ClearActionFailures();
        return;
    }

    const uint32 now = WorldTimer::getMSTime();
    PruneActionFailures(now, actionFailures.size() >= sPlayerbotAIConfig.failedActionCacheMaxEntries);

    const std::string key = GetFailureKey(action, event, reason);
    auto existing = actionFailures.find(key);
    if (existing == actionFailures.end())
    {
        if (actionFailures.size() >= sPlayerbotAIConfig.failedActionCacheMaxEntries)
        {
            auto oldest = actionFailures.end();
            uint32 oldestAge = 0;
            for (auto candidate = actionFailures.begin(); candidate != actionFailures.end(); ++candidate)
            {
                const uint32 age = WorldTimer::getMSTimeDiff(candidate->second.lastFailure, now);
                if (oldest == actionFailures.end() || age > oldestAge)
                {
                    oldest = candidate;
                    oldestAge = age;
                }
            }

            if (oldest != actionFailures.end())
            {
                actionFailures.erase(oldest);
                actionFailureCacheEntries.fetch_sub(1, std::memory_order_relaxed);
                evictedActionFailureEntries.fetch_add(1, std::memory_order_relaxed);
            }
        }

        existing = actionFailures.emplace(key, FailureState()).first;
        const uint64 totalEntries = actionFailureCacheEntries.fetch_add(1, std::memory_order_relaxed) + 1;
        UpdateActionFailureCachePeak(totalEntries);
    }

    FailureState& failure = existing->second;
    failure.failures = std::min<uint32>(failure.failures + 1, 16);
    const uint32 shift = std::min<uint32>(failure.failures - 1, 4);
    const uint64 delay = static_cast<uint64>(sPlayerbotAIConfig.failedActionRetryBase) << shift;
    failure.background = BackgroundMaintenance(ai, action, event);
    uint32 const normalDelay=static_cast<uint32>(std::min<uint64>(delay, sPlayerbotAIConfig.failedActionRetryMax));
    failure.retryAfter = now + (failure.background ?
        std::max(normalDelay, BotBackground::retryMs(failure.failures)) : normalDelay);
    failure.lastFailure = now;
    failure.readiness = GetFailureReadiness(action);
}

void Engine::ClearFailures(Action* action, const Event& event)
{
    const size_t removed = actionFailures.erase(GetFailureKey(action, event, ACTION_RESULT_IMPOSSIBLE)) +
        actionFailures.erase(GetFailureKey(action, event, ACTION_RESULT_FAILED));
    if (removed)
        actionFailureCacheEntries.fetch_sub(removed, std::memory_order_relaxed);
}

void Engine::PruneActionFailures(uint32 now, bool enforceLimit)
{
    if (actionFailures.empty())
        return;

    const uint32 pruneInterval = std::min<uint32>(5000, sPlayerbotAIConfig.failedActionCacheTtl);
    if (!enforceLimit && lastActionFailurePrune &&
        WorldTimer::getMSTimeDiff(lastActionFailurePrune, now) < pruneInterval)
        return;

    lastActionFailurePrune = now;
    uint64 removed = 0;
    for (auto existing = actionFailures.begin(); existing != actionFailures.end();)
    {
        if ((existing->second.background && int32(existing->second.retryAfter-now)>0) ||
            WorldTimer::getMSTimeDiff(existing->second.lastFailure, now) < sPlayerbotAIConfig.failedActionCacheTtl)
        {
            ++existing;
            continue;
        }

        existing = actionFailures.erase(existing);
        ++removed;
    }

    if (removed)
    {
        actionFailureCacheEntries.fetch_sub(removed, std::memory_order_relaxed);
        expiredActionFailureEntries.fetch_add(removed, std::memory_order_relaxed);
    }
}

void Engine::ClearActionFailures()
{
    const uint64 removed = actionFailures.size();
    if (removed)
    {
        actionFailures.clear();
        actionFailureCacheEntries.fetch_sub(removed, std::memory_order_relaxed);
    }
    lastActionFailurePrune = 0;
}

Engine::Engine(PlayerbotAI* ai, AiObjectContext *factory, BotState state) : PlayerbotAIAware(ai), aiObjectContext(factory), state(state)
{
    lastRelevance = 0.0f;
    testMode = false;
    lastExecutedAction = nullptr;
}

bool ActionExecutionListeners::Before(Action* action, const Event& event)
{
    bool result = true;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i!=listeners.end(); i++)
    {
        result &= (*i)->Before(action, event);
    }
    return result;
}

void ActionExecutionListeners::After(Action* action, bool executed, const Event& event)
{
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i!=listeners.end(); i++)
    {
        (*i)->After(action, executed, event);
    }
}

bool ActionExecutionListeners::OverrideResult(Action* action, bool executed, const Event& event)
{
    bool result = executed;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i!=listeners.end(); i++)
    {
        result = (*i)->OverrideResult(action, result, event);
    }
    return result;
}

bool ActionExecutionListeners::AllowExecution(Action* action, const Event& event)
{
    bool result = true;
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i!=listeners.end(); i++)
    {
        result &= (*i)->AllowExecution(action, event);
    }
    return result;
}

ActionExecutionListeners::~ActionExecutionListeners()
{
    for (std::list<ActionExecutionListener*>::iterator i = listeners.begin(); i!=listeners.end(); i++)
    {
        delete *i;
    }
    listeners.clear();
}


Engine::~Engine(void)
{
    Reset();

    strategies.clear();
}

void Engine::Reset()
{
    ClearActionFailures();
    queue.Clear();

    // Swap the lists out before deleting. A strategy lifecycle hook can call
    // ChangeStrategy -> Init() -> Reset() while this loop runs; the nested
    // Reset then sees empty lists instead of pointers this call already freed.
    std::list<TriggerNode*> triggersToFree;
    std::list<Multiplier*> multipliersToFree;
    triggers.swap(triggersToFree);
    multipliers.swap(multipliersToFree);

    for (TriggerNode* trigger : triggersToFree)
    {
        delete trigger;
    }

    for (Multiplier* multiplier : multipliersToFree)
    {
        delete multiplier;
    }
}

void Engine::Init()
{
    Reset();

    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        Strategy* strategy = i->second;
        strategy->InitMultipliers(multipliers, state);
        strategy->InitTriggers(triggers, state);
        MultiplyAndPush(strategy->getDefaultActions(state), 0.0f, false, Event(), "default");
    }

    PruneUnhandledExternalEvents();

	if (testMode)
	{
        FILE* file = fopen("test.log", "w");
        fprintf(file, "\n");
        fclose(file);
	}
}

bool Engine::DoNextAction(Unit* unit, int depth, bool minimal, bool isStunned)
{
    MANTECH_DIAG_SCOPE(BotDecision,32,nullptr);
    PruneActionFailures(WorldTimer::getMSTime());
    // Expire old plans before fresh triggers deduplicate against them.
    queue.RemoveExpired();

    const bool collectDiagnostics = sPlayerbotDiagnostics.ShouldSampleEngineTick();
    const auto diagnosticStart = std::chrono::steady_clock::now();
    PlayerbotEngineSample diagnosticSample;
    diagnosticSample.minimal = minimal;
    if (collectDiagnostics)
        diagnosticSample.queueStart = static_cast<uint32>(queue.Size());

    LogAction("--- AI Tick ---");
    if (sPlayerbotAIConfig.logValuesPerTick)
        LogValues();

    bool actionExecuted = false;
    ActionBasket* basket = NULL;

    time_t currentTime = time(0);
    aiObjectContext->Update();
    ProcessTriggers(minimal);
    PushDefaultActions();

    std::vector<Action*> modifiedActions;

    int iterations = 0;
    int iterationsPerTick = queue.Size() * (minimal ? (uint32)(sPlayerbotAIConfig.iterationsPerTick / 2) : sPlayerbotAIConfig.iterationsPerTick);
    do 
    {
        basket = queue.Peek();
        if (basket) 
        {
            float relevance = basket->getRelevance(), oldRelevance = relevance; // just for reference
            if (minimal && relevance < 100.0f)
                break;

            bool skipPrerequisites = basket->isSkipPrerequisites();
            Event event = basket->getEvent();
            // NOTE: queue.Pop() deletes basket
            ActionNode* actionNode = queue.Pop(basket);
            if (collectDiagnostics)
                ++diagnosticSample.evaluations;

            // The event has had its turn now, so the trigger can be handed back - even if the action
            // turns out to be unknown/useless/impossible, or deliberately does nothing with the
            // packet (e.g. an already-alive bot declining a resurrect). Leaving it armed would have
            // the same packet re-queued on every subsequent tick.
            ReleaseExternalEvent(event.getSource());

            Action* action = InitializeAction(actionNode);

            std::string actionName = (action ? action->getName() : "unknown");
            if (!event.getSource().empty())
                actionName += " <" + event.getSource() + ">";
            
            auto pmo1 = sPerformanceMonitor.start(PERF_MON_ACTION, actionName, ai);
            CombatActionContext combatContext(actionName);

            if(action)
                action->setRelevance(relevance);

            if (!action)
            {
                if (collectDiagnostics)
                    ++diagnosticSample.unknown;
                if (CombatDiagnostics::Select(ai))
                    CombatDiagnostics::Record(ai, actionNode->getName(), event.getSource(), "action_unknown", 0);
                if (sPlayerbotAIConfig.CanLogAction(ai, actionNode->getName(), false, ""))
                {
                    std::ostringstream out;
                    out << "try: ";
                    out << actionNode->getName();
                    out << " unknown (";

                    out << std::fixed << std::setprecision(3);
                    out << relevance << ")";

                    if (!event.getSource().empty())
                        out << " [" << event.getSource() << "]";

                    ai->TellPlayerNoFacing(ai->GetMaster() ? ai->GetMaster() : ai->GetBot(), out, PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, false);

                    if (sPlayerbotAIConfig.hasLog("bot_events.csv"))
                        sPlayerbotAIConfig.logEvent(ai, "try", actionNode->getName(), "unknown r=" + std::to_string(relevance));
                }
                LogAction("A:%s - UNKNOWN", actionNode->getName().c_str());
            }
            else
            {
                bool isUseful = false;
                if (!isStunned || action->isUsefulWhenStunned())
                {
                    auto pmo2 = sPerformanceMonitor.start(PERF_MON_ACTION, "isUseful", ai);
            MANTECH_DIAG_BEGIN(devDiagPmo2,BotUseful,32,actionName.c_str());
                    isUseful = action->isUseful();
                    MANTECH_DIAG_END(devDiagPmo2);
                    pmo2.reset();
                }

                if (isUseful)
                {
                    if (IsFailureBackedOff(action, event, ACTION_RESULT_IMPOSSIBLE))
                    {
                        suppressedImpossibleActions.fetch_add(1, std::memory_order_relaxed);
                        if (collectDiagnostics)
                            ++diagnosticSample.suppressedImpossible;
                        if (CombatDiagnostics::Select(ai))
                            CombatDiagnostics::Record(ai, action->getName(), event.getSource(), "suppressed_impossible", 0);
                        MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.03, false, event, "alt");
                        delete actionNode;
                        continue;
                    }
                    if (IsFailureBackedOff(action, event, ACTION_RESULT_FAILED))
                    {
                        suppressedFailedActions.fetch_add(1, std::memory_order_relaxed);
                        if (collectDiagnostics)
                            ++diagnosticSample.suppressedFailed;
                        if (CombatDiagnostics::Select(ai))
                            CombatDiagnostics::Record(ai, action->getName(), event.getSource(), "suppressed_failed", 0);
                        MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.03, false, event, "alt");
                        delete actionNode;
                        continue;
                    }

                    if (std::find(modifiedActions.begin(), modifiedActions.end(), action) == modifiedActions.end())
                    {
                        for (std::list<Multiplier*>::iterator i = multipliers.begin(); i != multipliers.end(); i++)
                        {
                            Multiplier* multiplier = *i;
                            relevance *= multiplier->GetValue(action);

                            action->setRelevance(relevance);
                            if (!relevance)
                            {
                                LogAction("Multiplier %s made action %s useless", multiplier->getName().c_str(), action->getName().c_str());
                                break;
                            }
                        }
                    }

                    // A strategy veto also vetoes its prerequisites and alternatives.
                    // Negative default relevance is intentional; only zero means blocked.
                    if (!relevance)
                    {
                        delete actionNode;
                        continue;
                    }

                    if (relevance < oldRelevance) //Relevance changed. Try again.
                    {
                    ActionBasket* peekAction = queue.Peek();
                        if (peekAction && peekAction->getRelevance() > relevance)
                    {
                        modifiedActions.push_back(action);
                        // Reordering is not proof that prerequisites have run.
                        PushAgain(actionNode, relevance, event, skipPrerequisites);
                        continue;
                    }
                    }

                    if (!skipPrerequisites)
                    {
                        LogAction("A:%s - PREREQ", action->getName().c_str());
                        float prerequisiteRelevance = relevance;
                        if (ai->GetBot()->getClass() == CLASS_WARRIOR)
                            if (auto spellAction = dynamic_cast<CastSpellAction*>(action))
                            {
                                const auto spell = sServerFacade.LookupSpellInfo(spellAction->GetDecisionSpellId());
                                if (CanPlanWarriorSpell(ai, action->getName(), action->GetTarget()) &&
                                    !WarriorStancePrerequisite(ai, spell).empty())
                                    prerequisiteRelevance = std::max(relevance, float(ACTION_MOVE + 1));
                            }
                        if (MultiplyAndPush(actionNode->getPrerequisites(), prerequisiteRelevance + 0.02, false, event, "prereq"))
                        {
                            PushAgain(actionNode, prerequisiteRelevance + 0.01, event);
                            continue;
                        }
                    }

                    auto pmo3 = sPerformanceMonitor.start(PERF_MON_ACTION, "isPossible", ai);
            MANTECH_DIAG_BEGIN(devDiagPmo3,BotPossible,32,actionName.c_str());
                    bool isPossible = action->isPossible();
                    MANTECH_DIAG_END(devDiagPmo3);
                    pmo3.reset();

                    if (isPossible && relevance)
                    {
                        auto pmo4 = sPerformanceMonitor.start(PERF_MON_ACTION, "Execute", ai);
                        uint32 reactionStart = WorldTimer::getMSTime();
            MANTECH_DIAG_BEGIN(devDiagPmo4,BotExecute,32,actionName.c_str());
                        actionExecuted = ListenAndExecute(action, event);
                        if (sPlayerbotAIConfig.incidentHistory)
                            BotIncidentHistory::ActionResult(ai, action->getName(), actionExecuted);
                        if (CombatDiagnostics::Select(ai))
                            CombatDiagnostics::Record(ai, action->getName(), event.getSource(), "action_execute", actionExecuted ? 1 : 0);
                        MANTECH_DIAG_END(devDiagPmo4);
                        uint32 reactionElapsed = WorldTimer::getMSTimeDiff(reactionStart, WorldTimer::getMSTime());
                        pmo4.reset();

                        if (actionExecuted && sPlayerbotAIConfig.hasLog("bot_reactions.csv") && ai->HasStrategy("debug reactions", BotState::BOT_STATE_NON_COMBAT))
                        {
                            std::ostringstream out;
                            out << sPlayerbotAIConfig.GetTimestampStr() << "+00,";
                            out << ai->GetBot()->GetName() << ",";
                            out << (event.getSource().empty() ? "default" : event.getSource()) << ",";
                            out << std::fixed << std::setprecision(2) << relevance << ",";
                            out << actionName << ",";
                            out << reactionElapsed << ",";
                            out << (ai->GetBot()->IsInCombat() ? "combat" : "non-combat") << ",";
                            WorldPosition(ai->GetBot()).printWKT(out);

                            sPlayerbotAIConfig.logRaw("bot_reactions.csv", out.str());
                        }

#ifdef PLAYERBOT_ELUNA
                        // used by eluna    
                        if (Eluna* e = ai->GetBot()->GetEluna())
                            e->OnActionExecute(ai, action->getName(), actionExecuted);
#endif

                        if (actionExecuted)
                        {
                            if (collectDiagnostics)
                                ++diagnosticSample.ok;
                            ClearFailures(action, event);
                            TrackLoop(action);

                            LogAction("A:%s - OK", action->getName().c_str());
                            MultiplyAndPush(actionNode->getContinuers(), 0, false, event, "cont");
                            lastRelevance = relevance;
                            delete actionNode;
                            break;
                        }
                        else
                        {
                            if (collectDiagnostics)
                                ++diagnosticSample.failed;
                            sPlayerbotDiagnostics.RecordFailure(action->getName(), event.getSource(), PlayerbotDiagnosticOutcome::Failed);
                            RecordFailure(action, event, ACTION_RESULT_FAILED);
                            LogAction("A:%s - FAILED", action->getName().c_str());
                            MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.03, false, event, "alt");
                        }
                    }
                    else
                    {
                        if (collectDiagnostics)
                            ++diagnosticSample.impossible;
                        sPlayerbotDiagnostics.RecordFailure(action->getName(), event.getSource(), PlayerbotDiagnosticOutcome::Impossible);
                        if (CombatDiagnostics::Select(ai))
                            CombatDiagnostics::Record(ai, action->getName(), event.getSource(), "action_impossible", 0);
                        RecordFailure(action, event, ACTION_RESULT_IMPOSSIBLE);
                        if (sPlayerbotAIConfig.CanLogAction(ai, actionNode->getName(), false, ""))
                        {
                            std::ostringstream out;
                            out << "try: ";
                            out << action->getName();
                            out << " impossible (";

                            out << std::fixed << std::setprecision(3);
                            out << action->getRelevance() << ")";

                            if (!event.getSource().empty())
                                out << " [" << event.getSource() << "]";

                            ai->TellPlayerNoFacing(ai->GetMaster() ? ai->GetMaster() : ai->GetBot(), out, PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, false);

                            if (sPlayerbotAIConfig.hasLog("bot_events.csv"))
                                sPlayerbotAIConfig.logEvent(ai, "try", action->getName(), "impossible r=" + std::to_string(action->getRelevance()));
                        }
                        LogAction("A:%s - IMPOSSIBLE", action->getName().c_str());
                        MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.03, false, event, "alt");
                    }
                }
                else
                {
                    if (collectDiagnostics)
                        ++diagnosticSample.useless;
                    if (CombatDiagnostics::Select(ai))
                        CombatDiagnostics::Record(ai, action->getName(), event.getSource(), "action_useless", 0);
                    if (sPlayerbotAIConfig.CanLogAction(ai, actionNode->getName(), false, ""))
                    {
                        std::ostringstream out;
                        out << "try: ";
                        out << action->getName();
                        out << " useless (";

                        out << std::fixed << std::setprecision(3);
                        out << action->getRelevance() << ")";

                        if (!event.getSource().empty())
                            out << " [" << event.getSource() << "]";

                        ai->TellPlayerNoFacing(ai->GetMaster() ? ai->GetMaster() : ai->GetBot(), out, PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, false);

                        if (sPlayerbotAIConfig.hasLog("bot_events.csv"))
                            sPlayerbotAIConfig.logEvent(ai, "try", action->getName(), "useless r=" + std::to_string(action->getRelevance()));
                    }
                    lastRelevance = relevance;
                    LogAction("A:%s - USELESS", action->getName().c_str());
                    if ((!isStunned || action->isUsefulWhenStunned()) && action->ShouldTryAlternativesWhenUseless())
                        MultiplyAndPush(actionNode->getAlternatives(), relevance + 0.03, false, event, "alt");
                }
            }
            delete actionNode;
        }
    }
    while (basket && ++iterations <= iterationsPerTick);

    /*
    if (!basket)
    {
        lastRelevance = 0.0f;
        PushDefaultActions();
        if (queue.Peek() && depth < 2)
            return DoNextAction(unit, depth + 1, minimal, isStunned);
    }
    */

    // MEMORY FIX TEST
 /*   do {
        basket = queue.Peek();
        if (basket) {
            // NOTE: queue.Pop() deletes basket
            delete queue.Pop(basket);
        }
    } while (basket);*/

    if (time(0) - currentTime > 1) {
        LogAction("too long execution");
    }

    if (!actionExecuted)
        LogAction("no actions executed");

    queue.RemoveExpired();
    if (collectDiagnostics)
    {
        diagnosticSample.queueEnd = static_cast<uint32>(queue.Size());
        diagnosticSample.actionExecuted = actionExecuted;
        diagnosticSample.durationUs = static_cast<uint64>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - diagnosticStart).count());
        sPlayerbotDiagnostics.RecordEngineSample(diagnosticSample);
    }
    return actionExecuted;
}

void Engine::ReleaseExternalEvent(const std::string& source)
{
    auto it = unhandledExternalEvents.find(source);
    if (it == unhandledExternalEvents.end())
        return;

    it->second->Reset();
    unhandledExternalEvents.erase(it);
}

void Engine::PruneUnhandledExternalEvents()
{
    for (auto it = unhandledExternalEvents.begin(); it != unhandledExternalEvents.end();)
    {
        bool held = false;
        for (std::list<TriggerNode*>::iterator i = triggers.begin(); i != triggers.end(); i++)
        {
            if (!*i)
                continue;

            if ((*i)->getName() == it->first)
            {
                held = true;
                break;
            }
        }

        // Its node is gone (strategy teardown), so nothing can ever release it again - hand the
        // trigger back rather than let the armed state suppress later packets of the same opcode.
        if (!held)
        {
            it->second->Reset();
            it = unhandledExternalEvents.erase(it);
        }
        else
            ++it;
    }
}

ActionNode* Engine::CreateActionNode(const std::string& name)
{
    ActionNode* actionNode = nullptr;
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        Strategy* strategy = i->second;
        actionNode = strategy->GetAction(name);
        if (actionNode)
        {
            break;
        }
    }

    if (!actionNode)
    {
        actionNode = new ActionNode(name);
    }

    return actionNode;
}

bool Engine::MultiplyAndPush(NextAction** actions, float forceRelevance, bool skipPrerequisites, const Event& event, const char* pushType)
{
    bool pushed = false;
    if (actions)
    {
        for (int j=0; actions[j]; j++)
        {
            NextAction* nextAction = actions[j];
            if (nextAction)
            {
                ActionNode* actionNode = CreateActionNode(nextAction->getName());
                InitializeAction(actionNode);

                bool shouldPush = false;
                float k = nextAction->getRelevance();
                if (forceRelevance > 0.0f)
                {
                    k = forceRelevance;
                }
                else if (strcmp(pushType, "default") == 0)
                {
                    k -= 200.0f;
                    shouldPush = true;
                }
                else if (strcmp(pushType, "prereq") == 0 || strcmp(pushType, "alt") == 0)
                {
                    k = forceRelevance;
                    shouldPush = true;
                }

                if (!shouldPush)
                {
                    shouldPush = k > 0.0f;
                }

                if (shouldPush)
                {
                    LogAction("PUSH:%s - %f (%s)", actionNode->getName().c_str(), k, pushType);
                    queue.Push(actionNode, k, skipPrerequisites, event);
                    pushed = true;
                }
                else
                {
                    delete actionNode;
                }

                delete nextAction;
            }
            else
                break;
        }
        delete[] actions;
    }
    return pushed;
}

ActionResult Engine::ExecuteAction(const std::string& name, Event& event)
{
    ActionResult actionResult = ACTION_RESULT_UNKNOWN;
    ActionNode* actionNode = CreateActionNode(name);
    if (actionNode)
    {
        auto pmo1 = sPerformanceMonitor.start(PERF_MON_ACTION, name, ai);
        Action* action = InitializeAction(actionNode);
        if (action)
        {
            auto pmo2 = sPerformanceMonitor.start(PERF_MON_ACTION, "isUseful", ai);
            bool isUseful = action->isUseful();
            pmo2.reset();
            
            if (isUseful)
            {
                auto pmo3 = sPerformanceMonitor.start(PERF_MON_ACTION, "isPossible", ai);
                bool isPossible = action->isPossible();
                pmo3.reset();

                if (isPossible)
                {
                    action->MakeVerbose(event.getOwner() != nullptr);
                    auto pmo4 = sPerformanceMonitor.start(PERF_MON_ACTION, "Execute", ai);
                    bool executionResult = ListenAndExecute(action, event);
                    pmo4.reset();

                    if (executionResult)
                        MultiplyAndPush(action->getContinuers(), 0.0f, false, event, "default");
                    actionResult = executionResult ? ACTION_RESULT_OK : ACTION_RESULT_FAILED;
                }
                else
                {
                    actionResult = ACTION_RESULT_IMPOSSIBLE;
                }
            }
            else
            {
                actionResult = ACTION_RESULT_USELESS;
            }
        }
        delete actionNode;
    }

    return actionResult;
}

bool Engine::CanExecuteAction(const std::string& name, bool isUseful, bool isPossible)
{
    bool result = true;
    ActionNode* actionNode = CreateActionNode(name);
    if (actionNode)
    {
        Action* action = InitializeAction(actionNode);
        if (action)
        {
            if (isUseful)
            {
                result &= action->isUseful();
            }

            if (isPossible)
            {
                result &= action->isPossible();
            }
        }

        delete actionNode;
    }

    return result;
}

void Engine::addStrategy(const std::string& name)
{
    removeStrategy(name, initMode);

    Strategy* strategy = aiObjectContext->GetStrategy(name);
    if (strategy)
    {
        std::set<std::string> siblings = aiObjectContext->GetSiblingStrategy(name);
        for (std::set<std::string>::iterator i = siblings.begin(); i != siblings.end(); i++)
        {
            removeStrategy(*i, initMode);
        }

        LogAction("S:+%s", strategy->getName().c_str());
        strategies[strategy->getName()] = strategy;
        strategy->OnStrategyAdded(state);
    }

    if(!initMode)
    {
        Init();
    }
}

void Engine::addStrategies(std::string first, ...)
{
	addStrategy(first);

	va_list vl;
	va_start(vl, first);

	const char* cur;
	do
	{
		cur = va_arg(vl, const char*);
		if (cur)
			addStrategy(cur);
	}
	while (cur);

	va_end(vl);
}

bool Engine::removeStrategy(const std::string& name, bool init)
{
    std::map<std::string, Strategy*>::iterator i = strategies.find(name);
    if (i == strategies.end())
        return false;

    LogAction("S:-%s", name.c_str());
    i->second->OnStrategyRemoved(state);
    strategies.erase(i);

    if (init)
    {
        Init();
    }
    
    return true;
}

void Engine::removeAllStrategies()
{
    strategies.clear();
    Init();
}

void Engine::toggleStrategy(const std::string& name)
{
    if (!removeStrategy(name))
        addStrategy(name);
}

bool Engine::HasStrategy(const std::string& name)
{
    return strategies.find(name) != strategies.end();
}

Strategy* Engine::GetStrategy(const std::string& name) const
{
    auto i = strategies.find(name);
    if (i != strategies.end())
    {
        return i->second;
    }

    return nullptr;
}

void Engine::ProcessTriggers(bool minimal)
{
    for (std::list<TriggerNode*>::iterator i = triggers.begin(); i != triggers.end(); i++)
    {
        TriggerNode* node = *i;
        if (!node)
            continue;

        Trigger* trigger = node->getTrigger();
        if (!trigger)
        {
            trigger = aiObjectContext->GetTrigger(node->getName());
            node->setTrigger(trigger);
        }
        if (!trigger)
            continue;

        if (testMode || trigger->IsAlreadyTriggered() || trigger->needCheck())
        {
            if (minimal && node->getFirstRelevance() < 100)
                continue;
            auto pmo = sPerformanceMonitor.start(PERF_MON_TRIGGER, trigger->getName(), ai);
            MANTECH_DIAG_BEGIN(devDiagTrigger,BotTrigger,32,trigger->getName().c_str());
            Event event = trigger->Check();
            MANTECH_DIAG_END(devDiagTrigger);

#ifdef PLAYERBOT_ELUNA
            // used by eluna    
            if (Eluna* e = ai->GetBot()->GetEluna())
                e->OnTriggerCheck(ai, trigger->getName(), !event ? false : true);
#endif

            if (!event)
                continue;

            // An external (packet) event is a one-shot obligation: keep the trigger armed until its
            // action has had its turn, so a basket that loses this tick or is dropped from the queue
            // is re-pushed instead of being silently lost. Only arm it when the event actually made
            // it into the queue - a handler list with nothing pushable must not leave it armed.
            if (MultiplyAndPush(node->getHandlers(), 0.0f, false, event, "trigger") && trigger->IsExternalEvent())
                unhandledExternalEvents[trigger->getName()] = trigger;

            LogAction("T:%s - %f", trigger->getName().c_str(), node->getFirstRelevance());
        }
    }

    for (std::list<TriggerNode*>::iterator i = triggers.begin(); i != triggers.end(); i++)
    {
        TriggerNode* node = *i;
        if (!node)
            continue;

        Trigger* trigger = node->getTrigger();
        if (!trigger)
            continue;

        // Deliberately left armed: its event has not reached an action yet (see above).
        if (unhandledExternalEvents.find(trigger->getName()) != unhandledExternalEvents.end())
            continue;

        trigger->Reset();
    }
}

void Engine::PushDefaultActions()
{
    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        Strategy* strategy = i->second;
        MultiplyAndPush(strategy->getDefaultActions(state), 0.0f, false, Event(), "default");
    }
}

std::string Engine::ListStrategies()
{   
    std::string s;
    if (strategies.empty())
        return s;

    for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
    {
        s.append(i->first);
        s.append(", ");
    }
    return s.substr(0, s.length() - 2);
}

std::list<std::string_view> Engine::GetStrategies()
{
    std::list<std::string_view> result;
    for (const auto& strategy : strategies)
    {
        result.push_back(strategy.first);
    }
    return result;
}

void Engine::PushAgain(ActionNode* actionNode, float relevance, const Event& event, bool skipPrerequisites)
{
    ActionNode* retry = CreateActionNode(actionNode->getName());
    InitializeAction(retry);
    LogAction("PUSH:%s - %f (%s)", retry->getName().c_str(), relevance, "again");
    queue.Push(retry, relevance, skipPrerequisites, event);
    delete actionNode;
}

bool Engine::ContainsStrategy(StrategyType type)
{
	for (std::map<std::string, Strategy*>::iterator i = strategies.begin(); i != strategies.end(); i++)
	{
		Strategy* strategy = i->second;
		if (strategy->GetType() & type)
			return true;
	}
	return false;
}

Action* Engine::InitializeAction(ActionNode* actionNode)
{
    Action* action = actionNode->getAction();
    if (!action)
    {
        action = aiObjectContext->GetAction(actionNode->getName());
        actionNode->setAction(action);
    }

    if (action)
    {
        action->SetReaction(false);
    }

    return action;
}

bool Engine::ListenAndExecute(Action* action, Event& event)
{
    if (!event.IsOwnerAvailable())
        return false;

    bool actionExecuted = false;
    Action* prevExecutedAction = lastExecutedAction;
    if (actionExecutionListeners.Before(action, event))
    {
        ai->SetLastEvent(event);
        const auto executionStart = std::chrono::steady_clock::now();
        actionExecuted = actionExecutionListeners.AllowExecution(action, event) ? action->Execute(event) : true;
        const auto executionMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - executionStart).count();
        if (executionMs >= 50 && sPlayerbotDiagnostics.IsEnabled())
            sLog.outPerformance("SLOW_BOT_ACTION elapsed=%llu ms action=%s bot=%u map=%u instance=%u success=%u",
                static_cast<unsigned long long>(executionMs), action->getName().c_str(), ai->GetBot()->GetGUIDLow(), ai->GetBot()->GetMapId(), ai->GetBot()->GetInstanceId(), actionExecuted ? 1 : 0);
        if (actionExecuted)
        {
            ai->SetActionDuration(action);
            lastExecutedAction = action;
        }
    }

    std::string lastActionName = prevExecutedAction ? prevExecutedAction->getName() : "";
    if (sPlayerbotAIConfig.CanLogAction(ai, action->getName(), true, lastActionName))
    {
        std::ostringstream out;
        out << "do: ";
        out << action->getName();
        if (actionExecuted)
            out << " 1 (";
        else
            out << " 0 (";

        out << std::fixed << std::setprecision(2);
        out << action->getRelevance() << ")";

        if(!event.getSource().empty())
            out << " [" << event.getSource() << "]";

        if (actionExecuted)
        {
            const uint32 actionDuration = action->GetDuration();
            if (actionDuration > 0)
            {
                out << " (duration: " << ((float)actionDuration / static_cast<float>(IN_MILLISECONDS)) << "s)";
            }
        }

        ai->TellPlayerNoFacing(ai->GetMaster() ? ai->GetMaster() : ai->GetBot(), out, PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, false);

        if (sPlayerbotAIConfig.hasLog("bot_events.csv"))
        {
            std::ostringstream info;
            info << "r=" << std::fixed << std::setprecision(2) << action->getRelevance();
            if (!event.getSource().empty())
                info << " [" << event.getSource() << "]";
            const uint32 actionDuration = action->GetDuration();
            if (actionDuration > 0)
                info << " dur=" << ((float)actionDuration / static_cast<float>(IN_MILLISECONDS)) << "s";
            if (!actionExecuted)
                info << " (not executed)";

            sPlayerbotAIConfig.logEvent(ai, "do", action->getName(), info.str());
        }
    }

    if (ai->HasStrategy("debug threat", BotState::BOT_STATE_NON_COMBAT))
    {
        std::ostringstream out;
        AiObjectContext* context = ai->GetAiObjectContext();

        float deltaThreat = LOG_AI_VALUE(float, "my threat::current target")->GetDelta(5.0f);

        float currentThreat = AI_VALUE2(float, "my threat", "current target");
        float tankThreat = AI_VALUE2(float, "tank threat", "current target");
        float relThreat = AI_VALUE2(uint8, "threat", "current target");

        out << "threat: " << int32(currentThreat)<< "+" << int32(deltaThreat) << " / " << int32(tankThreat) << " ||| " << relThreat;

        ai->TellPlayerNoFacing(ai->GetMaster() ? ai->GetMaster() : ai->GetBot(), out);
    }

    actionExecuted = actionExecutionListeners.OverrideResult(action, actionExecuted, event);
    actionExecutionListeners.After(action, actionExecuted, event);
    return actionExecuted;
}

void Engine::LogAction(const char* format, ...)
{
    char buf[1024];

    va_list ap;
    va_start(ap, format);
    vsprintf(buf, format, ap);
    va_end(ap);
    lastAction += "|";
    lastAction += buf;
    if (lastAction.size() > 512)
    {
        lastAction = lastAction.substr(512);
        size_t pos = lastAction.find("|");
        lastAction = (pos == std::string::npos ? "" : lastAction.substr(pos));
    }

    if (testMode)
    {
        FILE* file = fopen("test.log", "a");
        fprintf(file, "%s",buf);
        fprintf(file, "\n");
        fclose(file);
    }
    else
    {
        Player* bot = ai->GetBot();
        if (sPlayerbotAIConfig.logInGroupOnly && !bot->GetGroup())
            return;

        sLog.outDetail( "%s %s", bot->GetName(), buf);
    }
}

void Engine::ChangeStrategy(const std::string& names)
{
    std::vector<std::string> splitted = split(names, ',');
    for (std::vector<std::string>::iterator i = splitted.begin(); i != splitted.end(); i++)
    {
        const char* name = i->c_str();
        switch (name[0])
        {
            case '+':
            {
                addStrategy(name+1);
                break;
            }
            case '-':
            {
                removeStrategy(name+1);
                break;
            }
            case '~':
            {
                toggleStrategy(name+1);
                break;
            }
        }
    }
}

void Engine::PrintStrategies(Player* requester, const std::string& engineType)
{
    std::string engineStrategies = engineType;
    engineStrategies.append(" Strategies: ");
    engineStrategies.append(ListStrategies());
    ai->TellPlayer(requester, engineStrategies, PlayerbotSecurityLevel::PLAYERBOT_SECURITY_ALLOW_ALL, true, true);
}

void Engine::LogValues()
{
    if (testMode)
        return;

    Player* bot = ai->GetBot();
    if (sPlayerbotAIConfig.logInGroupOnly && !bot->GetGroup())
        return;

    std::string text = ai->GetAiObjectContext()->FormatValues();
    sLog.outDebug( "Values for %s: %s", bot->GetName(), text.c_str());
}
void Engine::TrackLoop(Action* action)
{
    if (!CanUseSoloMovementRecovery(ai) || !sPlayerbotAIConfig.motionlessGiveUpSec)
    {
        lastLoopAction.clear();
        lastLoopStart = time(0);
        return;
    }
    Player* bot = ai->GetBot();
    if (!bot || !action)
        return;

    AiObjectContext* context = aiObjectContext;
    WorldPosition pos(bot);

    if (!action->IsMovement() || action->getName() != lastLoopAction || !pos.isFinite())
    {
        lastLoopAction = action->getName();
        lastLoopStart = time(0);
        lastLoopMap = pos.mapid;
        lastLoopX = pos.coord_x;
        lastLoopY = pos.coord_y;
        lastLoopHealth = bot->GetHealth();
        lastLoopTarget = AI_VALUE(ObjectGuid, "current target");
        Unit* startTarget = ai->GetUnit(lastLoopTarget);
        lastLoopTargetHealth = startTarget ? startTarget->GetHealth() : 0;
        loopStartTarget = lastLoopTarget;
        loopStartTargetHealth = lastLoopTargetHealth;
        SET_AI_VALUE(int, "movement loop age", 0);
        return;
    }

    float moved = lastLoopMap == pos.mapid
        ? sqrt((pos.coord_x - lastLoopX) * (pos.coord_x - lastLoopX) + (pos.coord_y - lastLoopY) * (pos.coord_y - lastLoopY))
        : 1000000.0f;

    ObjectGuid currentTargetGuid = AI_VALUE(ObjectGuid, "current target");
    Unit* currentTarget = ai->GetUnit(currentTargetGuid);
    uint32 currentTargetHealth = currentTarget ? currentTarget->GetHealth() : 0;
    bool targetDamaged = currentTargetGuid && currentTargetGuid == lastLoopTarget && currentTargetHealth < lastLoopTargetHealth;
    bool loopTargetDamaged = currentTargetGuid && currentTargetGuid == loopStartTarget && currentTargetHealth < loopStartTargetHealth;
    bool hasLife = moved > 5.0f || (bot->IsInCombat() && (bot->GetHealth() != lastLoopHealth || targetDamaged || loopTargetDamaged));

    if (hasLife)
    {
        lastLoopStart = time(0);
        lastLoopMap = pos.mapid;
        lastLoopX = pos.coord_x;
        lastLoopY = pos.coord_y;
        lastLoopHealth = bot->GetHealth();
        lastLoopTarget = currentTargetGuid;
        lastLoopTargetHealth = currentTargetHealth;
        loopStartTarget = currentTargetGuid;
        loopStartTargetHealth = currentTargetHealth;
        SET_AI_VALUE(int, "movement loop age", 0);
        return;
    }

    lastLoopTarget = currentTargetGuid;
    lastLoopTargetHealth = currentTargetHealth;

    int age = int(time(0) - lastLoopStart);
    SET_AI_VALUE(int, "movement loop age", age);

    if (age >= int(sPlayerbotAIConfig.motionlessGiveUpSec))
        lastLoopStart = time(0);
}
