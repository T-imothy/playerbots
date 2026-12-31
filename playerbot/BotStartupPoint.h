#pragma once
#include "playerbot/BotAreaIndex.h"
#include "playerbot/WorldPosition.h"

namespace BotStartup
{
// The index is active only during configuration. Cache immutable terrain for
// static spawn and flight-master positions, never a dynamic player or unit.
using ai::WorldPosition;
inline uint16 StaticArea(WorldPosition const& p)
{
    return AreaIndex::lookup(p.getMapId(), p.getX(), p.getY(), p.getZ(),
        [&p] { return p.WorldPosition::getAreaFlag(); });
}

struct StaticPoint final : WorldPosition
{
    using WorldPosition::WorldPosition;
    uint16 getAreaFlag() const override { return StaticArea(*this); }
};
}
