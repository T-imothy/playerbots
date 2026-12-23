#pragma once
#include "playerbot/strategy/Strategy.h"
#include "playerbot/strategy/Multiplier.h"

namespace ai
{
    class PullStrategy : public Strategy
    {
    public:
        PullStrategy(PlayerbotAI* ai, std::string pullAction, std::string prePullAction = "");

    public:
        std::string getName() override { return "pull"; }

        static PullStrategy* Get(PlayerbotAI* ai);
        static uint8 GetMaxPullTime() { return 15; }
        const time_t& GetPullStartTime() const { return pullStartTime; }
        
        bool CanDoPullAction(Unit* target);
        bool IsBodyPull() const { return bodyPull; }
        void SetBodyPull(bool value) { bodyPull = value; }

        Unit* GetTarget() const;
        bool HasTarget() const { return GetTarget() != nullptr; }

        std::string GetPullActionName() const;
        std::string GetSpellName() const;
        float GetRange() const;

        std::string GetPreActionName() const;

        void RequestPull(Unit* target, bool resetTime = true);
        bool IsPullPendingToStart() const { return pendingToStart; }
        bool HasPullStarted() const { return pullStartTime > 0; }
        void OnPullStarted();
        void OnPullActionIssued();
        bool HasPullActionIssued() const { return pullActionTime != 0; }
        time_t GetPullActionTime() const { return pullActionTime; }
        void RetryPullAction() { pullActionTime = 0; pendingToStart = true; }
        bool HasSavedPetReactState() const { return petReactStateSaved; }
        void SetRequester(ObjectGuid guid) { requesterGuid = guid; }
        ObjectGuid GetRequester() const { return requesterGuid; }
        void SetEncounterPreparationAllowed(bool value) { encounterPreparationAllowed = value; }
        bool IsEncounterPreparationAllowed() const { return encounterPreparationAllowed; }
        void OnPullEnded();
        ReactStates GetPetReactState() const { return petReactState; }
        void SetPetReactState(ReactStates reactState) { petReactState = reactState; petReactStateSaved = true; }

    private:
        void SetTarget(Unit* target);

        void InitCombatTriggers(std::list<TriggerNode*>& triggers) override;
        void InitNonCombatTriggers(std::list<TriggerNode*>& triggers) override;
        void InitCombatMultipliers(std::list<Multiplier*>& multipliers) override;
        void InitNonCombatMultipliers(std::list<Multiplier*>& multipliers) override;

    private:
        std::string pullActionName; //shoot
        std::string preActionName;
        bool pendingToStart;
        bool bodyPull = false;
        time_t pullStartTime;
        time_t pullActionTime = 0;
        bool petReactStateSaved = false;
        ObjectGuid requesterGuid;
        bool encounterPreparationAllowed = false;
        ReactStates petReactState;
    };

    class PullMultiplier : public Multiplier
    {
    public:
        PullMultiplier(PlayerbotAI* ai) : Multiplier(ai, "pull") {}

    public:
        float GetValue(Action* action) override;
    };

    class PossibleAddsStrategy : public Strategy
    {
    public:
        PossibleAddsStrategy(PlayerbotAI* ai) : Strategy(ai) {}
        std::string getName() override { return "ads"; }

    private:
        void InitCombatTriggers(std::list<TriggerNode*> &triggers) override;
    };

    class PullBackStrategy : public Strategy
    {
    public:
        PullBackStrategy(PlayerbotAI* ai) : Strategy(ai) {}
        std::string getName() override { return "pull back"; }

        void InitCombatTriggers(std::list<TriggerNode*>& triggers) override;
        void InitNonCombatTriggers(std::list<TriggerNode*>& triggers) override;
    };
}
