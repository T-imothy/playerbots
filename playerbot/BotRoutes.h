#pragma once
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace BotStartup
{
// A saved graph is mostly connected. Avoid a hash allocation for every
// reachable pair. Only the pointer -> index mapping is shared between rows.
// Temporary nodes and the map editor continue to use ordinary sparse sets.
template<class Node> class Routes
{
    using Index = std::unordered_map<Node*, size_t>;
    std::shared_ptr<const Index> index;
    std::vector<uint64_t> words;
    std::unordered_set<Node*> sparse;
    size_t count = 0;
    static uint64_t bit(size_t slot) { return uint64_t(1) << (slot % 64); }
public:
    bool contains(Node* p) const
    {
        if (!index) return sparse.count(p) != 0;
        auto const it = index->find(p);
        return it != index->end() && (words[it->second / 64] & bit(it->second));
    }
    size_t size() const { return index ? count : sparse.size(); }
    bool empty() const { return !size(); }
    void clear()
    {
        index.reset();
        words.clear();
        sparse.clear();
        count = 0;
    }
    void erase(Node* p)
    {
        if (!index) { sparse.erase(p); return; }
        auto const it = index->find(p);
        if (it == index->end()) return;
        auto& word = words[it->second / 64];
        if (word & bit(it->second))
        {
            word &= ~bit(it->second);
            --count;
        }
    }
    void populate(std::vector<Node*> const& visited)
    {
        clear();
        sparse.insert(visited.begin(), visited.end());
    }

    template<class GetRow>
    static bool build(std::vector<Node*> const& nodes, GetRow getRow)
    {
        // Resolve all edges before publishing anything. A graph being edited
        // may contain external nodes. Let the caller use normal traversal.
        auto table = std::make_shared<Index>();
        table->reserve(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i)
            if (!nodes[i] || !table->emplace(nodes[i], i).second) return false;
        std::vector<std::vector<size_t>> edges(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i)
            for (auto const& link : *nodes[i]->getLinks())
            {
                auto it = table->find(link.first);
                if (it == table->end()) return false;
                edges[i].push_back(it->second);
            }
        std::vector<size_t> queue;
        queue.reserve(nodes.size());
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            auto& row = getRow(nodes[i]);
            // Preserve an already populated row exactly as hasRouteTo does.
            if (!row.empty()) continue;
            row.index = table;
            row.words.assign((nodes.size() + 63) / 64, 0);
            row.words[i / 64] |= bit(i);
            queue.clear();
            queue.push_back(i);
            for (size_t j = 0; j < queue.size(); ++j)
                for (auto dest : edges[queue[j]])
                {
                    auto& word = row.words[dest / 64];
                    if (word & bit(dest)) continue;
                    word |= bit(dest);
                    queue.push_back(dest);
                }
            row.count = queue.size();
        }
        return true;
    }
};
}
