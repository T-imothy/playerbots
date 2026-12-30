#pragma once
#include "Database/DatabaseEnv.h"
#include "Config/Config.h"
#include "Log/Log.h"
#include <chrono>
#include <future>
#if __has_include("Database/DatabaseMysql.h")
#include "Database/DatabaseMysql.h"
#endif

// These tables are read-only during normal startup. Start the original SELECTs
// while other caches are built. No results survive this initialization or get
// reused after a reload. The connection belongs exclusively to the worker.
namespace BotStartup
{
inline constexpr char equipment[] =
    "SELECT CONCAT(IFNULL(clazz,0),',',IFNULL(spec,0),',',IFNULL(lvl,0),',',IFNULL(slot,0),',',IFNULL(quality,0),',',IFNULL(item,0)) FROM ai_playerbot_equip_cache";
inline constexpr char paths[] =
    "SELECT node_id, to_node_id, nr, map_id, x, y, z FROM ai_playerbot_travelnode_path order by node_id, to_node_id, nr";

class StartupReads
{
    using Result = std::unique_ptr<QueryResult>;
    using Clock = std::chrono::steady_clock;
    using Future = std::future<Result>;
    inline static thread_local StartupReads* active = nullptr;
    Future items, points;

    static Future start(Database& database, const char* setting, const char* sql)
    {
#if __has_include("Database/DatabaseMysql.h")
        auto info = sConfig.GetStringDefault(setting);
        if (info.find(';') == std::string::npos) return {};
        try
        {
            return std::async(std::launch::async, [&database, info = std::move(info), sql]() -> Result
            {
                MySQLConnection conn(database);
                if (conn.Initialize(info.c_str())) return conn.Query(sql);
                return {};
            });
        }
        catch (const std::system_error&) { /* No worker available. Read inline. */ }
#endif
        return {};
    }
public:
    explicit StartupReads(bool travel)
    {
        if (active || !sConfig.GetBoolDefault("Playerbot.OverlapCacheReads", true)) return;
        if (sConfig.GetBoolDefault("Playerbot.CompactEquipRead", true))
            items = start(CharacterDatabase, "CharacterDatabaseInfo", equipment);
        if (travel) points = start(WorldDatabase, "WorldDatabaseInfo", paths);
        active = this;
    }
    ~StartupReads() { if (active == this) active = nullptr; }
    StartupReads(StartupReads const&) = delete;
    StartupReads& operator=(StartupReads const&) = delete;

    static Result read(bool travel)
    {
        if (active)
        {
            auto& f = travel ? active->points : active->items;
            if (f.valid())
            {
                auto begin = Clock::now();
                Result result;
                try { result = f.get(); }
                catch (std::exception const&) { /* Retry synchronously below. */ }
                sLog.outPerformance("BOT_CACHE_READ table=%s wait_ms=%u ready=%u",
                    travel ? "travel" : "equipment",
                    uint32(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-begin).count()),
                    result ? 1u : 0u);
                if (result) return result;
            }
        }
        return travel ? WorldDatabase.Query(paths) : CharacterDatabase.Query(equipment);
    }
};
}
