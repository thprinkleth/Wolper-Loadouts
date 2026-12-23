#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "src/Loadouts/LoadoutImport.h"

// Other players and their card decks, for Import. The lookup lives in a
// private repository; without it PlayerLookupPlaceholder.cpp stands in, and
// the page has no Import.
namespace PlayerLookup {
    bool Available();

    enum class State {
        Idle,
        Loading,
        Ready,
        Failed,
    };

    struct PlayerCard {
        // Empty for a private profile.
        std::string name;
        // 0 is the game's default avatar.
        unsigned avatarItemId = 0;
        // Card decks by champion, in the player's own order.
        std::map<int, std::vector<LoadoutImport::Deck>> decks;
    };

    struct SearchResult {
        std::uint64_t playerId = 0;
        // Null until it arrives.
        std::shared_ptr<const PlayerCard> card;
    };

    // Searches for players by name from the next game-thread update on. Any
    // thread.
    void Search(const std::string& name);
    // The last search's state and the players it found. Any thread.
    State CurrentSearch(std::vector<SearchResult>& results);
    // Asks for the cards of the first `count` players found, each once. Any
    // thread.
    void AskForCards(std::size_t count);

    // The newest card that arrived for the player, or null. Each new card is
    // a new object. Any thread.
    std::shared_ptr<const PlayerCard> CardOf(std::uint64_t playerId);

    // Asks for a player's card, which carries all their decks. Any thread.
    void OpenPlayer(std::uint64_t playerId);
    // The open player's decks for a champion, in their own order, with the
    // player's name once known. Any thread.
    State PlayerDecks(int championId, std::uint64_t& playerId, std::string& playerName, std::vector<LoadoutImport::Deck>& decks);

    // Makes the lookup ready once, then sends what was asked for. Game thread.
    void Update();
} // namespace PlayerLookup
