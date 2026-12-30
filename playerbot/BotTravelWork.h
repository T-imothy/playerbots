#pragma once
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <queue>
#include <vector>

namespace BotTravelWork
{
// Keep costs immutable in the heap. A cheaper path to an open node adds a
// new entry. The old entry cannot reopen it or win with its obsolete cost.
template<class Node> class Frontier
{
    struct Entry
    {
        float f, g;
        std::size_t order;
        Node* node;
        bool operator<(Entry const& b) const
        {
            return f == b.f ? order > b.order : f > b.f;
        }
    };
    std::priority_queue<Entry> entries;
    std::size_t sequence = 0;
public:
    bool empty() const { return entries.empty(); }
    void push(Node* node)
    {
        entries.push({node->m_f, node->m_g, sequence++, node});
        node->open = true;
    }
    Node* take()
    {
        while (!entries.empty())
        {
            Entry top = entries.top();
            entries.pop();
            if (!top.node->open || top.node->m_g != top.g || top.node->m_f != top.f)
                continue;
            top.node->open = false;
            return top.node;
        }
        return nullptr;
    }
};

// The same synchronous request can pathfind in dozens of overlapping
// rectangles. Probe each tile once per request, including missing tiles.
// A different instance or a nested request always gets independent state.
template<int Side> struct TilePass
{
    inline static thread_local TilePass* current = nullptr;
    TilePass* previous;
    uint32_t map, instance;
    std::bitset<Side * Side> seen;
    TilePass(uint32_t mapId, uint32_t instanceId) : previous(current), map(mapId), instance(instanceId)
    {
        current = this;
    }
    ~TilePass() { current = previous; }
    TilePass(TilePass const&) = delete;
    TilePass& operator=(TilePass const&) = delete;
    static bool needsProbe(uint32_t mapId, uint32_t instanceId, int x, int y)
    {
        if (x < 0 || y < 0 || x >= Side || y >= Side) return false;
        if (!current || current->map != mapId || current->instance != instanceId) return true;
        auto index = x * Side + y;
        if (current->seen[index]) return false;
        current->seen[index] = true;
        return true;
    }
};
}
