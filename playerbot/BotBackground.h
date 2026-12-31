#pragma once
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <string_view>

namespace BotBackground
{
// No player, destination or motion generator pointer survives an update.
struct Progress
{
    float x=0, y=0, z=0;
    uint32_t first=0, last=0, generation=0, map=0;
    bool watching=false, retried=false;
    enum class Step { None, Repath, Reselect };

    void reset() { watching=false; retried=false; }

    Step observe(uint32_t now, uint32_t epoch, uint32_t world, float px, float py, float pz,
                 bool moving, uint32_t limit)
    {
        if (!limit || !moving || !std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz))
        {
            watching=false;
            return Step::None;
        }
        float dx=px-x, dy=py-y, dz=pz-z;
        bool const changed=generation!=epoch || map!=world || dx*dx+dy*dy+dz*dz>4.0f;
        if (!watching || changed || now-last>10000u)
        {
            if (changed || now-last>90000u) retried=false;
            x=px; y=py; z=pz; first=last=now; generation=epoch; map=world;
            watching=true;
            return Step::None;
        }
        last=now;
        if (now-first<limit) return Step::None;
        first=now;
        bool const repeat=retried;
        retried=true;
        return repeat ? Step::Reselect : Step::Repath;
    }
};

// Stagger idle decisions. Only existing due passive checks can reserve a turn.
constexpr uint32_t decisionMs(uint32_t guid) { return 36000u+(guid*2654435761u)%8001u; }
// Caps the simulated trip only. Corpse release, reclaim and penalties stay native.
constexpr uint32_t ghostSeconds(uint32_t guid) { return 120u+guid%31u; }

inline bool maintenance(std::string_view name)
{
    return name=="buy tabard" || name=="arcane intellect on party" ||
           name=="mark of the wild on party" || name=="power word: fortitude on party";
}
constexpr uint32_t retryMs(uint32_t failures)
{
    return failures>=4 ? 60000u : failures>=2 ? 20000u : 5000u;
}

// Only the synchronous autonomous travel action may prefer graph routing.
// Nested scopes restore the caller even on an early return.
struct Trip
{
    inline static thread_local const void* current=nullptr;
    const void* previous;
    explicit Trip(const void* mover) : previous(current) { current=mover; }
    ~Trip() { current=previous; }
    Trip(const Trip&)=delete;
    Trip& operator=(const Trip&)=delete;
    static bool graphFirst(const void* mover, bool sameMap, float d2)
    {
        return mover && current==mover && sameMap && d2>600.0f*600.0f;
    }
};
}
