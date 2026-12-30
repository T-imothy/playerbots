#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>

// These counters, admission decisions and optional tasks belong to the world
// thread. Only the query holder passes through the database worker.
namespace BotLoginWork
{
using Clock = std::chrono::steady_clock;
inline uint32_t micros(Clock::time_point a, Clock::time_point b)
{
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(b - a).count();
    return static_cast<uint32_t>(std::clamp<int64_t>(us, 0, UINT32_MAX));
}
struct Sample
{
    Clock::time_point started = Clock::now(), last = started;
    uint32_t wait = 0, load = 0, beforeMap = 0, map = 0, afterMap = 0, roster = 0;
    uint32_t ai = 0, strategies = 0, finish = 0, total = 0;
    int friendState = -1; // error or unavailable, use the original lookup
    bool defer = false;
    void mark(uint32_t& phase)
    {
        const auto now = Clock::now();
        phase = micros(last, now);
        last = now;
    }
};
struct Metrics
{
    uint32_t count = 0, slow = 0, peak = 0, extra = 0, fallback = 0, deferred = 0, joined = 0, skipped = 0;
    uint64_t wait = 0, load = 0, beforeMap = 0, map = 0, afterMap = 0, roster = 0;
    uint64_t ai = 0, strategies = 0, finish = 0, total = 0, chat = 0;
    void add(const Sample& s)
    {
        ++count;
        slow += s.total >= 50000;
        peak = std::max(peak,s.total);
        fallback += s.friendState < 0;
        wait += s.wait; load += s.load; beforeMap += s.beforeMap; map += s.map; afterMap += s.afterMap;
        roster += s.roster; ai += s.ai; strategies += s.strategies; finish += s.finish; total += s.total;
    }
};
struct Work
{
    Metrics metrics;
    // A burst of cold map entries can consume the whole tick even for a
    // single login. Let the normal FIFO make progress during recovery.
    unsigned recovery = 0;
    void completed(uint32_t us)
    {
        if (us >= 100000) recovery = 4;
        else if (us >= 50000) recovery = std::max(recovery, 2u);
        else if (recovery) --recovery;
    }
    bool filling = false, finished = false, paused = false;
    uint32_t lastReport = 0, lastSlow = 0;
    // Never keep a Player*, WorldSession* or AI pointer across a world tick.
    std::deque<uint32_t> channels;
    void population(uint32_t online, uint32_t target)
    {
        if (target && online >= target) finished = true;
        filling = !finished && target && online < target;
    }
    bool eligible(uint32_t age, uint32_t sessions, bool stopping) const
    {
        return filling && !finished && !paused && !recovery && age < 600 && !sessions && !stopping;
    }
};
inline Work& state() { static Work value; return value; }

// The normal SQL callback budget runs first. Spend only unused time at the
// end of a 50 ms tick, with a reserve and a hard limit on extra admissions.
// A single callback is indivisible. Check elapsed time again after each one.
template<class Elapsed, class Eligible, class Dispatch>
uint32_t spare(uint32_t limitMs, Elapsed elapsed, Eligible eligible, Dispatch dispatch)
{
    if (!limitMs) return 0;
    const uint32_t start = elapsed();
    if (start >= 44) return 0;
    const uint32_t end = std::min(44u, start + std::min(limitMs, 32u));
    uint32_t cost = 5, count = 0;
    while (count < 3 && eligible())
    {
        const uint32_t before = elapsed();
        if (before >= end || cost > end - before || !dispatch()) break;
        ++count;
        const uint32_t after = elapsed();
        if (after >= end || after < before) break;
        cost = std::max(5u, after - before);
    }
    return count;
}
}
