#pragma once

#include <string>
#include <vector>

// Splits a champion's cards into the groups of the game's loadout editor:
// one per ability, in the champion's ability order, then the weapon's cards
// together with those tied to no ability. Which ability a card belongs to
// comes from the game's item database (assembly.dat), read once on a worker
// thread the first time it is asked for.
namespace CardGroups {
    struct Group {
        std::string name;
        std::vector<int> cards;
    };

    // Cards of no known group land in the last one. Until the database has
    // been read, every card is in a single unnamed group. Any thread.
    std::vector<Group> Split(int championId, const std::vector<int>& cards);
} // namespace CardGroups
