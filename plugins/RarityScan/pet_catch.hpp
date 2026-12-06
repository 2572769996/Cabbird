// pet_catch.hpp -- the catch of a monster of the game.
//
// The plugin scans the map for the pets of the game and it tells where each
// one of them stands.  This part of it catches one of them.
//
// The catch is three messages of the protocol of the game:
//
//   1. 11223 asks the server for a card, and the card comes back with a key
//   2. 10714 sends the key with the monster, and the server decides
//   3. 11224 ends the transaction
//
// The channel of the network of the game lives in its Lua, and the replies of
// the server arrive there as well.  The whole catch is therefore done in the
// Lua of the game, and this is the way into it.  Everything the catch needs
// is given to the script as it is written, for the reading of the game from
// the Lua is not reliable.
//
// DOMAIN: every call of the game runs inside the game's own thread, through
// the runtime callback of the host.

#pragma once

#include "cabbird/plugin_support/automation.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

namespace rarityscan::petcatch {

using cabbird::plugins::automation::Metadata;
using cabbird::plugins::automation::Runtime;

// A monster of the game that is alive in the world right now.
struct Live final {
    // The identity the protocol of the game knows it by.  It is a number of
    // sixty-four bits and it must not go through a float.
    std::uint64_t uuid{};
    // The number the game gives the creature itself.  It tells one creature
    // from another of the same kind.
    std::int32_t entityId{};
    // The kind of the creature and its rarity, as the game gives them.
    std::int32_t configId{};
    std::int32_t specialType{};
    // Where it stands.
    float x{};
    float y{};
    float z{};
};

// The state of a catch, as the Lua of the game tells it.
struct State final {
    // idle, card, pet, over, done or failed.
    std::string stage{"idle"};
    std::string key{};
    std::string success{};
    std::string guid{};
    std::string uuid{};
    std::string error{};
};

// Runs a piece of the Lua of the game and reads the string it gives back.
// The empty string is the answer of a Lua that gave nothing back.
std::string RunLua(const Runtime& runtime, const cabbird::plugins::automation::Method* doString,
                   std::string_view source);

// The script that reads the state of the catch that is being made.
extern const char* const kCatchRead;

// The script that begins a catch.  The identity of the monster, the item of
// the ball, the period of the day and the place of the monster are given to
// it as they are read from the game.
std::string BuildCatchScript(const std::string& uuid, int ball, int period, float x, float y, float z);

// The script that keeps the place of the monster fresh, for the monster may
// walk while the card is on its way.
std::string BuildPositionScript(float x, float y, float z);

// The state of the catch, as it is written down in the Lua of the game.
State ReadState(const Runtime& runtime, const cabbird::plugins::automation::Method* doString);

// The monster that is the one of a row of the map, out of the ones that are
// alive right now.  The row names the creature itself when the creature is
// loaded, and the number of it is the one the game gives the creature: such a
// monster is the only one that is taken.  A row of a group does not name a
// creature, so the monster of the kind of the row is taken, and the one of the
// rarity of the row when the row gives a rarity.
//
// The last one says whether every monster of the world was looked at.  It is
// false when there were more monsters than the plugin reads, and the monster
// of the row may be one of the ones that were not read.
bool FindNearestLive(Metadata& methods, const Runtime& runtime, float x, float y, float z, float range,
                     std::int32_t wantedEntityId, std::int32_t wantedConfigId,
                     std::int32_t wantedRarity, Live& out, bool& complete);

// Whether the game is loading a new area.  The player is sent to the place
// of a pet, and the game loads the area the pet stands in while it travels.
// The pet is only there when the loading is over.
bool IsLoading(Metadata& methods, const Runtime& runtime);

// The item of the ball the player has chosen, and the period of the day.
// Both are zero when the game does not say.
std::uint32_t CurrentBall(Metadata& methods, const Runtime& runtime);
std::uint32_t CurrentPeriod(Metadata& methods, const Runtime& runtime);

}  // namespace rarityscan::petcatch
