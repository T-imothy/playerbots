"""Compile actual route selection and getFullPath; no realm or database needed."""
from pathlib import Path
import subprocess
import tempfile
from behavior_regression import block

source = (Path(__file__).resolve().parents[1] / 'playerbot/TravelNode.cpp').read_text()
route = block(source, 'TravelNodeRoute TravelNodeMap::getRoute(TravelNode* start,')
assert 'BotTravelWork::Frontier<TravelNodeStub>' in route
assert 'while ((currentNode = open.take()) != nullptr)' in route
assert route.index('childNode->m_f = f;') < route.rindex('open.push(childNode);')
assert 'if (!childNode->open)' not in route
include = Path(__file__).resolve().parents[1] / 'playerbot'
full_path = block(source, 'TravelPath TravelNodeMap::getFullPath(')

code = r'''
#include <algorithm>
#include <cassert>
#include <future>
#include <iostream>
#include <shared_mutex>
#include <stdexcept>
#include <vector>
#include "BotTravelWork.h"
#include "BotBackground.h"
namespace BotWindow { enum Index{ TravelGraph, TravelFallback }; int counts[2]={}; void Add(Index i){++counts[i];} }
struct TravelNodeStub { float m_f; int id; float m_g=0; bool open=false; };
using uint32=unsigned;
enum {MOVE_RUN};
struct Unit {virtual ~Unit()=default;void* GetTransport(){return nullptr;} float GetSpeed(int){return 8;}};
struct Player:Unit {unsigned GetLevel(){return 60;}unsigned GetMoney(){return 0;}bool isTaxiCheater(){return false;}};
enum class TravelNodePathType {walk};
struct TravelNodePath {TravelNodePathType getPathType(){return TravelNodePathType::walk;} std::vector<unsigned> getMaxLevelCreature(){return {};} };
struct TravelNode {bool hasPathTo(TravelNode*){return false;} TravelNodePath* getPathTo(TravelNode*){return nullptr;}};
struct WorldPosition {
    bool direct = false;
    float sqDistance2d(WorldPosition) const { return 640000.0f; }
    int getMapId()const{return 0;} bool isInWater()const{return false;}
    float getPathLength(const std::vector<WorldPosition>& p){return float(p.size());}
    std::vector<WorldPosition> getPathFromPath(std::vector<WorldPosition> path, Unit*, int) { return path; }
    bool isPathTo(const std::vector<WorldPosition>&, float) { return direct; }
};
struct TravelPath {
    int size = 0;
    TravelPath() = default;
    bool empty() const {return !size;}
    TravelPath(const std::vector<WorldPosition>& path) : size(int(path.size())) {}
};
struct { float spellDistance = 30; } sPlayerbotAIConfig;
int mode = 0, cleanups = 0, lookups = 0;
struct TravelNodeRoute {
    std::vector<TravelNode*> getNodes(){return {};} float getTotalCost(Unit*,uint32){return 0;}
    bool isEmpty() { return mode == 1; }
    void cleanTempNodes() { ++cleanups; }
    TravelPath buildPath(const std::vector<WorldPosition>&, const std::vector<WorldPosition>&) {
        if (mode == 3) throw std::runtime_error("path failure");
        TravelPath path; path.size = 2; return path;
    }
};
struct TravelNodeMap {
    std::shared_timed_mutex m_nMapMtx;
    TravelNodeRoute getRoute(WorldPosition, WorldPosition, std::vector<WorldPosition>&,
                            std::vector<WorldPosition>&, Unit*) {
        ++lookups;
        if (mode == 2) throw std::runtime_error("lookup failure");
        return {};
    }
    TravelPath getFullPath(WorldPosition, WorldPosition, Unit*);
} sTravelNodeMap;
__FULL_PATH__
bool writerCanAcquire() {
    // Another thread probes the lock; never recursively acquire on the reader.
    return std::async(std::launch::async, [] {
        if (!sTravelNodeMap.m_nMapMtx.try_lock()) return false;
        sTravelNodeMap.m_nMapMtx.unlock(); return true;
    }).get();
}
int main() {
    TravelNodeStub a{10,1}, b{2,2}, c{5,3}, d{5,4};
    BotTravelWork::Frontier<TravelNodeStub> open;
    for(auto* n : {&a,&b,&c,&d}) open.push(n);
    assert(open.take() == &b && !b.open && a.open && c.open && d.open);
    a.m_f = 1; a.m_g = -9; open.push(&a);
    assert(open.take() == &a && !a.open);
    auto first = open.take(); auto second = open.take();
    assert(first != second && first->m_f == 5 && second->m_f == 5);
    assert(!open.take() && open.empty());
    open.push(&a); assert(open.take() == &a && open.empty());
    // Reopen an expanded node after discovering a better path.
    a.m_f = 0.5f; open.push(&c); open.push(&a);
    assert(open.take() == &a && open.take() == &c && !open.take());
    // Obsolete cost must also lose when it would have the lowest heap key.
    a.m_f = 1; open.push(&a); a.m_f = 8; open.push(&a); open.push(&b);
    assert(open.take() == &b && open.take() == &a && !open.take());
    mode = 1;
    assert(sTravelNodeMap.getFullPath({}, {}, nullptr).size == 0);
    assert(cleanups == 1 && writerCanAcquire());
    for (mode = 2; mode <= 3; ++mode) {
        bool caught = false;
        try { sTravelNodeMap.getFullPath({}, {}, nullptr); }
        catch (const std::runtime_error&) { caught = true; }
        assert(caught && writerCanAcquire());
    }
    mode = 0;
    assert(sTravelNodeMap.getFullPath({}, {}, nullptr).size == 2 && writerCanAcquire());
    const int before = lookups;
    assert(sTravelNodeMap.getFullPath({}, {true}, nullptr).size == 1);
    assert(lookups == before && writerCanAcquire());
    Unit mover;
    {
        BotBackground::Trip trip(&mover);
        assert(sTravelNodeMap.getFullPath({}, {true}, &mover).size == 2 && writerCanAcquire());
        assert(lookups==before+1 && BotWindow::counts[BotWindow::TravelGraph]==1);
        mode=1;
        assert(sTravelNodeMap.getFullPath({}, {true}, &mover).size == 1 && writerCanAcquire());
        assert(lookups==before+2 && BotWindow::counts[BotWindow::TravelFallback]==1);
    }
    assert(sTravelNodeMap.getFullPath({}, {true}, &mover).size == 1 && lookups==before+2);
    std::cout << "PASS: mutable route costs, ties, exact removal, reopen; lock release on empty, success and exceptions\n";
}
'''.replace('__FULL_PATH__', full_path)

with tempfile.TemporaryDirectory(prefix='mantech-route-recovery-') as folder:
    tmp = Path(folder)
    (tmp / 'test.cpp').write_text(code)
    for expansion in ('ZERO', 'ONE', 'TWO'):
        subprocess.run(['cl', '/nologo', '/std:c++17', '/EHsc', '/D' + 'MANGOSBOT_' + expansion,
                        '/I'+str(include), 'test.cpp', '/Fe:test.exe'], cwd=tmp, check=True)
        subprocess.run([str(tmp / 'test.exe')], cwd=tmp, check=True)
