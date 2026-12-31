#pragma once
#include <cstdint>

// Owned by the same map turn as the AI timer. Map workers finish before the
// next map turn. Never hold a Player*, an action, or a target across turns.
class BotDecisionClock
{
    uint32_t since = 0, seen = 0, generation = 0, reservedAt = 0;
    uint32_t threshold = overdueMs;
    bool tracking = false, reserved = false;
public:
    static constexpr uint32_t overdueMs = 60000;
    static constexpr uint32_t holdMs = 2500;
    struct Result { uint32_t gap; bool served; };

    // Record engine opportunities, not merely calls to Player::UpdateAI.
    // New eligibility starts a new interval. Do not accumulate time through
    // loading, transfers, long casts, or stretches of passive-only AI.
    Result observe(uint32_t now, uint32_t epoch, bool eligible, bool minimalSlot, uint32_t cadence = overdueMs)
    {
        if (!eligible) { tracking = reserved = false; return {}; }
        if (!tracking || generation != epoch || now - seen > 30000u)
        {
            tracking = true;
            generation = epoch;
            since = now;
            reserved = false;
        }
        threshold = cadence;
        seen = now;
        Result r{now - since, reserved && !minimalSlot};
        if (!minimalSlot) since = now;
        reserved = false;
        return r;
    }

    enum class Hold { No, Begin, Keep, Expired };
    // Called only when the passive timer is already due. Do not execute full
    // decisions on a worker or bypass cooldowns. A regular staggered map slot
    // checks live eligibility again before entering the full engine.
    Hold hold(uint32_t now, uint32_t epoch)
    {
        if (!tracking) return Hold::No;
        if (epoch != generation || now - seen > 30000u ||
            (reserved && now - reservedAt >= holdMs))
        {
            bool expired = reserved;
            tracking = reserved = false;
            return expired ? Hold::Expired : Hold::No;
        }
        if (reserved) return Hold::Keep;
        if (now - since < threshold) return Hold::No;
        reserved = true;
        reservedAt = now;
        return Hold::Begin;
    }
};
