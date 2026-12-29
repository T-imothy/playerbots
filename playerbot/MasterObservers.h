#pragma once
// The same table installs the handlers and filters fan-out. Master-only operations
// (logout and MC transfers) must run even when a bot has no observer.
namespace BotObservers
{
struct Entry { uint16 opcode; const char* name; bool retry = false; };
constexpr Entry Client[] = {
    { CMSG_GAMEOBJ_USE, "use game object" },
    { CMSG_AREATRIGGER, "area trigger" },
    { CMSG_LOOT_ROLL, "loot roll", true },
    { CMSG_GOSSIP_HELLO, "gossip hello" },
    { CMSG_QUESTGIVER_HELLO, "gossip hello" },
    { CMSG_QUESTGIVER_COMPLETE_QUEST, "complete quest" },
    { CMSG_QUESTGIVER_ACCEPT_QUEST, "accept quest" },
    { CMSG_QUEST_CONFIRM_ACCEPT, "confirm quest" },
    { CMSG_ACTIVATETAXI, "activate taxi" },
    { CMSG_ACTIVATETAXIEXPRESS, "activate taxi" },
    { CMSG_TAXICLEARALLNODES, "taxi done" },
    { CMSG_TAXICLEARNODE, "taxi done" },
    { CMSG_GROUP_UNINVITE, "uninvite" },
    { CMSG_GROUP_UNINVITE_GUID, "uninvite guid" },
    { CMSG_PUSHQUESTTOPARTY, "quest share" },
    { CMSG_CAST_SPELL, "see spell" },
    { CMSG_REPOP_REQUEST, "release spirit" },
    { CMSG_RECLAIM_CORPSE, "revive from corpse" },

#ifdef MANGOSBOT_TWO
    { CMSG_LFG_TELEPORT, "lfg teleport" },
#endif
};
constexpr Entry Server[] = {
    { SMSG_PARTY_COMMAND_RESULT, "party command" },
#ifndef MANGOSBOT_ZERO
    { MSG_RAID_READY_CHECK_FINISHED, "ready check finished" },
#endif
};
template<size_t N>
inline bool Observes(Entry const (&entries)[N], uint16 opcode)
{
    for (auto const& entry : entries)
        if (entry.opcode == opcode) return true;
    return false;
}
}
