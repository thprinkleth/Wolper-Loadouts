#include "src/Loadouts/PlayerLookup.h"

// Stands in for the player lookup where its private repository is not checked
// out: no one is looked up.
namespace PlayerLookup {
    bool Available() {
        return false;
    }

    void Search(const std::string&) {}

    State CurrentSearch(std::vector<SearchResult>& results) {
        results.clear();
        return State::Idle;
    }

    void AskForCards(std::size_t) {}

    std::shared_ptr<const PlayerCard> CardOf(std::uint64_t) {
        return nullptr;
    }

    void OpenPlayer(std::uint64_t) {}

    State PlayerDecks(int, std::uint64_t& playerId, std::string& playerName, std::vector<LoadoutImport::Deck>& decks) {
        playerId = 0;
        playerName.clear();
        decks.clear();
        return State::Idle;
    }

    void Update() {}
} // namespace PlayerLookup
