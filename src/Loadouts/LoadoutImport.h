#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ext/json.hpp"

// Card decks between Wolper's own set and the logged-in account. The set
// keeps loadouts for any champion in the same slots the game has, so each
// one has the account's loadout in that slot to be compared with, sent to or
// taken from. The account's loadouts are read from, and saved and removed
// through, the game's own loadout manager, as the loadout editor does.
namespace LoadoutImport {
    // Card loadouts a champion can have.
    inline constexpr int kSlots = 9;
    // The game takes a card deck only when its card levels add up to this.
    inline constexpr int kDeckPoints = 15;
    inline constexpr int kDeckCards = 5;
    inline constexpr int kMaximumLevel = 5;
    // The game cuts longer loadout names.
    inline constexpr std::size_t kMaximumNameLength = 45;
    // The game's type for a loadout that is a card deck.
    inline constexpr std::int16_t kCardDeckType = 17000;

    struct Card {
        std::uint32_t itemId = 0;
        std::uint32_t valueId = 0;
        // The card's level.
        std::uint32_t count = 0;
        std::uint32_t sortOrder = 0;
    };

    struct Deck {
        std::uint32_t loadoutId = 0;
        std::string name;
        std::vector<Card> cards;
    };

    int Points(const Deck& deck);
    // Whether both have the same cards at the same levels, in one order.
    bool SameCards(const Deck& a, const Deck& b);
    // What keeps the deck out of the account, or empty: the game takes five
    // different cards of the champion, each at level 1 to 5, adding up to
    // kDeckPoints. A deck is never saved while this says something.
    std::string Problem(const Deck& deck, int championId);

    struct AccountDeck {
        // 0-based.
        int slot = 0;
        Deck deck;
    };

    enum class AccountState {
        Loading,
        Ready,
        // Not logged in, or the game has not loaded the loadouts yet.
        NotLoaded,
        NotOwned,
    };

    // The logged-in account's card loadouts for the champion in slot order,
    // every slot the game keeps; an unused one has no cards. Any thread.
    AccountState AccountDecks(int championId, std::vector<AccountDeck>& decks);
    // The page asks for these champions' loadouts in the account: they are
    // read again on the game thread while it keeps asking. Any thread.
    void WatchAccounts(const std::vector<int>& championIds);
    // The logged-in player's name, or empty while the game has none. Any
    // thread.
    std::string AccountName();
    // Goes up whenever the set, what was read of the account or
    // AccountProblem changes, so a page rebuilds what it shows only then.
    std::uint64_t Revision();

    // A loadout of the set. One made here rather than copied has player id 0
    // and its own loadout id.
    struct Entry {
        std::uint64_t playerId = 0;
        std::string playerName;
        int championId = 0;
        Deck deck;
        // The card levels as the player had them, before any change here.
        std::vector<std::uint32_t> originalLevels;
        // Its 0-based slot, which no other loadout of the champion has. A list
        // from before there were slots has -1 and gets free ones.
        int slot = -1;
    };

    // What the logged-in account has in a set loadout's slot.
    enum class Placement {
        // The account's loadouts are not read yet, or not logged in.
        Unknown,
        Empty,
        // Another loadout, which sending replaces.
        Replaces,
        // The slot already holds this deck.
        Already,
        NotOwned,
    };

    // The placement of each loadout, in the order given, from the account as
    // last read. Any thread.
    std::vector<Placement> Placements(const std::vector<Entry>& entries);

    // The slot a new loadout of the champion gets: the first that is empty
    // in the set and in the account, else the first empty in the set, or -1
    // when the set has one in every slot. Any thread.
    int FreeSlot(int championId);
    // Puts a loadout into its slot of the set, in place of what the set has
    // there. A player's loadout that is in another slot too becomes one of
    // your own. Any thread.
    void Store(const Entry& entry);
    bool Contains(std::uint64_t playerId, int championId, std::uint32_t loadoutId);
    void Remove(std::uint64_t playerId, int championId, std::uint32_t loadoutId);
    // Moves a set loadout to another slot, whose loadout takes its place.
    void Move(int championId, int from, int to);
    // Champion 0 is every champion.
    void Clear(int championId = 0);
    std::vector<Entry> Entries();

    // Copies the account's loadout in slot `from`, as last read, into slot
    // `to` of the set, in place of what the set had there.
    void Take(int championId, int from, int to);
    // Take, slot for slot, for every loadout of the watched champions that
    // the set does not have.
    void TakeAll();

    // One slot of the logged-in account as it is to become.
    struct SlotChange {
        int championId = 0;
        int slot = 0;
        // Nothing empties the slot.
        std::optional<Deck> deck;
    };
    // Makes the changes on the next game-thread update, in their order. A
    // champion's changes are made only when all of them can be, and stop at
    // the first the game refuses, so moving a loadout by saving it in one
    // slot and then emptying the other never loses it. Any thread.
    void ChangeAccount(const std::vector<SlotChange>& changes);
    // Why the last ChangeAccount left something undone, or empty.
    std::string AccountProblem();

    // The set for the settings file, and back.
    nlohmann::json ToJson();
    void FromJson(const nlohmann::json& list);

    // The set as one line of text to keep or share, and back. A pasted code
    // adds the loadouts the set does not have yet, each in its slot when
    // that is free; it returns how many, or -1 when the text is not such a
    // code. Any thread.
    std::string ListCode();
    int AddCode(std::string_view code);

    // The page says it is on screen; until it first is, nothing here runs
    // and the product installs no hooks. Any thread.
    void MarkPageShown();
    bool PageShown();

    // Reads the account's loadouts and saves into it. Game thread.
    void Update();
} // namespace LoadoutImport
