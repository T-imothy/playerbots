#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <vector>

// Only the bot startup thread may reuse static terrain lookups. Live terrain,
// movement, visibility and event availability always use the current world.
namespace BotStartup
{
namespace fs = std::filesystem;
class AreaIndex
{
    using Key = std::array<uint32_t, 4>;
    using Row = std::array<uint32_t, 5>;
    static constexpr uint64_t seed = 14695981039346656037ULL;
    static constexpr size_t limit = 1000000;
    static uint64_t mix(uint64_t v, const void* bytes, size_t n)
    {
        auto p = static_cast<const unsigned char*>(bytes);
        for (size_t i = 0; i < n; ++i)
            v = (v ^ p[i]) * 1099511628211ULL;
        return v;
    }
    struct Hash
    {
        size_t operator()(const Key& k) const { return size_t(mix(seed, k.data(), sizeof(k))); }
    };
    std::unordered_map<Key, uint16_t, Hash> areas;
    fs::path file;
    uint64_t stamp = 0;
    bool dirty = false;
    static uint32_t bits(float f)
    {
        uint32_t v;
        static_assert(sizeof(v) == sizeof(f));
        std::memcpy(&v, &f, sizeof(v));
        return v;
    }
    static uint64_t fingerprint(const fs::path& root, uint32_t options)
    {
        uint64_t h = mix(seed, &options, sizeof(options));
        for (auto folder : {"maps", "vmaps", "dbc"})
        {
            std::vector<uint64_t> files;
            for (auto const& entry : fs::directory_iterator(root / folder))
            {
                if (!entry.is_regular_file()) continue;
                auto name = entry.path().filename().string();
                auto size = entry.file_size();
                auto time = entry.last_write_time().time_since_epoch().count();
                uint64_t value = mix(seed, name.data(), name.size());
                value = mix(value, &size, sizeof(size));
                files.push_back(mix(value, &time, sizeof(time)));
            }
            if (files.empty()) return 0;
            std::sort(files.begin(), files.end());
            h = mix(h, files.data(), files.size() * sizeof(uint64_t));
        }
        return h;
    }
    void read()
    {
        std::ifstream stream(file, std::ios::binary);
        uint64_t head[3]{};
        if (!stream.read(reinterpret_cast<char*>(head), sizeof(head)) ||
            head[0] != stamp || !head[1] || head[1] > limit) return;
        std::vector<Row> rows(static_cast<size_t>(head[1]));
        size_t bytes = rows.size() * sizeof(Row);
        if (!stream.read(reinterpret_cast<char*>(rows.data()), bytes) || stream.peek() != EOF ||
            mix(seed, rows.data(), bytes) != head[2]) return;
        for (auto const& r : rows)
            if (r[4] == 0 || r[4] > 65535) return;
        areas.reserve(rows.size());
        for (auto const& r : rows) areas.emplace(Key{r[0], r[1], r[2], r[3]}, uint16_t(r[4]));
    }
public:
    inline static thread_local AreaIndex* current = nullptr;
    size_t hits = 0, misses = 0;
    AreaIndex(const std::string& root, uint32_t options, bool enabled)
    {
        if (!enabled || current) return;
        try
        {
            file = fs::path(root) / "playerbot-areas-v1.bin";
            stamp = fingerprint(file.parent_path(), options);
            if (!stamp) return;
            read();
            current = this;
        }
        catch (const fs::filesystem_error&) { stamp = 0; }
    }
    AreaIndex(const AreaIndex&) = delete;
    AreaIndex& operator=(const AreaIndex&) = delete;
    ~AreaIndex() { if (current == this) current = nullptr; }
    bool save()
    {
        if (!stamp || !dirty || areas.empty()) return false;
        std::vector<Row> rows;
        rows.reserve(areas.size());
        for (auto const& [k,v] : areas) rows.push_back({k[0], k[1], k[2], k[3], v});
        size_t bytes = rows.size() * sizeof(Row);
        uint64_t head[] = {stamp, uint64_t(rows.size()), mix(seed, rows.data(), bytes)};
        auto temp = file;
        temp += ".tmp";
        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char*>(head), sizeof(head));
        stream.write(reinterpret_cast<const char*>(rows.data()), bytes);
        stream.close();
        std::error_code ec;
        if (stream) fs::rename(temp, file, ec);
        if (!stream || ec) { fs::remove(temp, ec); return false; }
        dirty = false;
        return true;
    }
    template<class Resolve>
    static uint16_t lookup(uint32_t map, float x, float y, float z, Resolve resolve)
    {
        auto index = current;
        if (!index) return resolve();
        Key key{map, bits(x), bits(y), bits(z)};
        auto found = index->areas.find(key);
        if (found != index->areas.end())
        {
            ++index->hits;
            return found->second;
        }
        ++index->misses;
        uint16_t flag = resolve();
        if (flag && index->areas.size() < limit)
        {
            index->areas.emplace(key, flag);
            index->dirty = true;
        }
        return flag;
    }
};
}
