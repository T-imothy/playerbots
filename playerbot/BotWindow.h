#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include "Config/Config.h"

namespace BotWindow
{
enum Index { FilteredIn, FilteredOut, Visits, Delivered, QueuePeak, DrainBusy, Retries,
    LfgUnavailable, LfgNoMatch, LfgNoChange, LfgJoined, EventWrite, EventDelete, EventDuplicate,
    EnchantYield, EnchantListUs, EnchantCheckUs, EnchantCastUs, GraveChoiceUs, GraveWalkUs,
    GraveSaveUs, CorpseWalkUs, PathRetry, LfgSubmitted, EligibleFull, EligibleMinimal, DecisionHeld,
    DecisionServed, DecisionExpired, DecisionGapMs, Repath, Reselect, GhostTrip, GhostArrived, TravelGraph, TravelFallback,
    TravelPeak, MaintenanceRetry, MaxIndex };
inline std::atomic<uint64_t> counts[MaxIndex]{};
inline void Add(Index i, uint64_t n = 1)
{
    counts[i].fetch_add(n, std::memory_order_relaxed);
}
inline void Peak(Index i, uint64_t n)
{
    auto old = counts[i].load(std::memory_order_relaxed);
    while (old < n && !counts[i].compare_exchange_weak(old, n, std::memory_order_relaxed)) {}
}
using Clock = std::chrono::steady_clock;
inline void Time(Index i, Clock::time_point start)
{
    Peak(i, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
}
inline std::string Summary()
{
    static constexpr const char* labels[] = {
        "filtered_in", "filtered_out", "visits", "delivered", "queue_peak", "drain_busy", "delayed",
        "lfg_ineligible", "lfg_no_listing", "lfg_no_change", "lfg_joined", "event_upserts", "event_deletes", "identical_skips",
        "enchant_yield", "enchant_list_peak_us", "enchant_check_peak_us", "enchant_cast_peak_us",
        "grave_choice_peak_us", "grave_move_peak_us", "grave_save_peak_us", "corpse_move_peak_us", "path_backoff", "lfg_submitted",
        "eligible_full", "eligible_minimal", "decision_held", "decision_served", "decision_expired", "decision_gap_max_ms",
        "quiet_repath", "quiet_reselect", "ghost_short_trip", "ghost_arrival", "trip_graph", "trip_fallback",
        "trip_peak_us", "maintenance_retry" };
    static_assert(sizeof(labels)/sizeof(*labels) == MaxIndex);
    std::string line;
    for (unsigned i = 0; i < MaxIndex; ++i)
        line += std::string(" ") + labels[i] + "=" + std::to_string(counts[i].exchange(0, std::memory_order_relaxed));
    return line;
}
}
