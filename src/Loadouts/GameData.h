#pragma once

#include <string>
#include <utility>
#include <vector>

// The champions, their cards and their abilities, as the game's menus keep
// them. Any thread but where noted.
namespace GameData {
    struct Card {
        std::string name;
        // The game's text, as CardText reads it.
        std::string description;
        // The art's database name, such as Card_Androxus_QuickDraw.
        std::string art;
    };

    // The champion's name for a profile id, or empty.
    std::string ChampionName(int profileId);

    // Every champion as (profile id, name), by name.
    std::vector<std::pair<int, std::string>> Champions();

    // A champion card by item id; empty fields when the game has not shown it.
    Card CardInfo(int itemId);

    // The item ids of a champion's cards, by name.
    std::vector<int> ChampionCards(int profileId);

    // A champion's weapon and abilities as (item id, name), in the game's order.
    std::vector<std::pair<int, std::string>> ChampionSkills(int profileId);

    // Reads all of it once the game has it, looking at most once a second.
    // Game thread.
    void EnsureLoaded();
} // namespace GameData
