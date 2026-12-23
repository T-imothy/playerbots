
#include "playerbot/playerbot.h"
#include "BuyFailedAction.h"


using namespace ai;



bool BuyFailedAction::Execute(Event& event)
{
    Player* requester = event.getOwner() ? event.getOwner() : GetMaster();
    if (!requester)
        return false;

    static const std::map<BuyResult, std::string> messages = [] {
        std::map<BuyResult, std::string> messages;
        messages[BuyResult::CANT_FIND_ITEM] = "Can't find the item.";
        messages[BuyResult::ITEM_ALREADY_SOLD] = "The item is already sold.";
        messages[BuyResult::NOT_ENOUGHT_MONEY] = "I don't have enough money.";
        messages[BuyResult::SELLER_DONT_LIKE_YOU] = "The seller doesn't like me.";
        messages[BuyResult::DISTANCE_TOO_FAR] = "I'm too far away from the seller.";
        messages[BuyResult::ITEM_SOLD_OUT] = "The item is already sold out.";
        messages[BuyResult::CANT_CARRY_MORE] = "I can't carry any more of this item.";
        messages[BuyResult::RANK_REQUIRE] = "I don't have the rank required for this item.";
        messages[BuyResult::REPUTATION_REQUIRE] = "I don't have enough reputation for this item.";
        messages[BuyResult::SILENT_ERROR] = "";

        return messages;
    }();

    WorldPacket p(event.getPacket());
    if (p.size() != 13 && p.size() != 17)
        return false;
    p.rpos(p.size() - 1);
    uint8 err;
    p >> err;
    const auto message = messages.find(static_cast<BuyResult>(err));
    if (message == messages.end())
        return false;
    const std::string& msg = message->second;
    if (!msg.empty())
    {
        ai->TellError(requester, msg);
        return true;
    }

    return false;
}
