#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// Reads a card's text as the game stores it: an "[Ability]" opening, then a
// sentence whose values that grow with the card's level are written
// {scale=level 1 value|change per level}.
namespace CardText {
    struct Text {
        // The ability the card belongs to, or empty.
        std::string ability;
        // The sentence with each scaling value as it is at the level.
        std::string text;
        // Where those values are in `text`, as (first byte, end), in order.
        std::vector<std::pair<std::size_t, std::size_t>> values;
        // What a level adds to each value, such as "+20%" or "+32, +10%".
        std::string perLevel;
    };

    Text At(const std::string& description, int level);
} // namespace CardText
