"""Exercise actual TravelMgr destruction and live target invalidation with a retired player registry."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

variant = sys.argv[1]
assert variant in ('ZERO', 'ONE', 'TWO')
base = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).resolve().parents[1]
cpp = (base / 'playerbot/TravelMgr.cpp').read_text()
header = (base / 'playerbot/TravelMgr.h').read_text()
destructor = re.search(r'~TravelMgr\(\)\s*\{[^{}]*\}', header).group(0)
clear = cpp[cpp.index('void TravelMgr::Clear()'):]
clear = clear[:clear.index('\n}') + 2]
load = cpp[cpp.index('void TravelMgr::LoadQuestTravelTable(bool includeQuests)'):]
load = load[:load.index('sLog.outString("Loading trainable spells.");')] + '}'
code = r"""
#include <map>
#include <vector>
#include <cstdio>
static bool retired = false;
static int visits = 0, late = 0, resets = 0, freed = 0, guards = 0;
struct Player { bool reset = false; };
template<class T> struct HashMapHolder {
    using MapType = std::map<int,T*>;
    static int GetLock() { if (retired) ++late; return 0; }
    struct ReadGuard { explicit ReadGuard(int) { ++guards; } ~ReadGuard() { --guards; } };
};
struct Registry {
    Player player;
    HashMapHolder<Player>::MapType players{{1, &player}};
    auto& GetPlayers() {
        if (retired) ++late;
        ++visits;
        return players;
    }
    template<class F> void ExecuteOnAllPlayers(F f) {
        for (auto& it : GetPlayers()) f(it.second);
    }
};
static Registry registry;
static Registry& accessor() { if (retired) ++late; return registry; }
#define sObjectAccessor accessor()
#define sTravelMgr (*this)
struct Destination { ~Destination() { ++freed; } };
struct TravelMgr {
    std::map<int,std::map<int,std::vector<Destination*>>> destinationMap;
    std::vector<int> pointsMap, fishPoints;
    void SetNullTravelTarget(Player* p) const {
        if (retired) ++late;
        if (p) { p->reset = true; ++resets; }
    }
    void Clear();
    void LoadQuestTravelTable(bool);
    @DESTRUCTOR@
};
@CLEAR@
@LOAD@
int main() {
    {
        TravelMgr mgr;
        mgr.pointsMap.push_back(1);
        mgr.fishPoints.push_back(1);
        mgr.LoadQuestTravelTable(true);
        if (visits != 1 || resets != 1 || !registry.player.reset || guards ||
            !mgr.pointsMap.empty() || !mgr.fishPoints.empty()) return 1;
        mgr.destinationMap[1][2].push_back(new Destination);
        mgr.destinationMap[3][4].push_back(new Destination);
        mgr.LoadQuestTravelTable(false);
        if (resets != 1 || freed) return 2;
        retired = true;
    }
    { TravelMgr empty; }
    std::printf("late accesses=%d, live resets=%d, destinations freed=%d\n", late, resets, freed);
    if (late || visits != 1 || guards || resets != 1) return 3;
    return freed != 2 ? 4 : 0;
}
""".replace('@DESTRUCTOR@', destructor).replace('@CLEAR@', clear).replace('@LOAD@', load)

with tempfile.TemporaryDirectory(prefix='travel-shutdown-') as folder:
    tmp = Path(folder)
    (tmp / 'test.cpp').write_text(code)
    subprocess.run(['cl', '/nologo', '/std:c++17', '/EHsc', '/DMANGOSBOT_' + variant,
                    'test.cpp', '/Fe:test.exe'], cwd=tmp, check=True)
    result = subprocess.run([str(tmp / 'test.exe')], cwd=tmp, timeout=10)
    sys.exit(result.returncode)
