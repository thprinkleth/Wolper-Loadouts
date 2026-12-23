#include "LoadoutImport.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#include <windows.h>

#include "SDK.hpp"
#include "src/Game/LoadoutCatalogue.h"
#include "src/Loadouts/GameData.h"
#include "src/Platform/DebugLog.h"
#include "src/Platform/ModuleScanner.h"
#include "src/Platform/ReadableMemory.h"
#include "src/Platform/RelativeAddress.h"

namespace {
    using LoadoutImport::AccountDeck;
    using LoadoutImport::AccountState;
    using LoadoutImport::Deck;
    using LoadoutImport::Entry;
    using LoadoutImport::Placement;
    using LoadoutImport::SlotChange;

    // The client manager global, loaded where the loadout editor reaches your
    // account (+0x498) and its loadout manager (+0x1B8).
    constexpr char kClientManagerPattern[] = "48 8B 05 ? ? ? ? 48 85 C0 74 ? 48 8B 88 98 04 00 00 48 85 C9 74 ? 48 8B 89 B8 01 00 00";
    constexpr std::size_t kAccountOffset = 0x498;
    constexpr std::size_t kPlayerNameOffset = 0xA8;
    constexpr std::size_t kLoadoutManagerOffset = 0x1B8;
    // Your character id for a champion's profile id, or 0 when not owned.
    constexpr char kCharacterIdPattern[] = "48 83 EC 48 48 8B 05 ? ? ? ? 44 8B C1 48 85 C0 74 ? 48 8B 90 40 03 00 00";
    // UIDataLoadouts' create for an empty slot: (loadouts, profile id, type,
    // 0-based slot), making the native loadout and its UIData_Loadout.
    constexpr char kCreateLoadoutPattern[] = "48 89 5C 24 10 48 89 6C 24 18 57 48 83 EC 30 48 8B E9 8B CA 41 8B F9 41 0F B7 D8 E8";
    // Rebuilds a UIData_Loadout's name and cards from its native loadout.
    constexpr char kRefreshLoadoutPattern[] = "40 53 57 48 83 EC 58 33 FF 48 8B D9 89 B9 94 00 00 00 39 B9 98 00 00 00";

    // The loadout manager: a vector of native loadouts and these virtuals.
    constexpr std::size_t kListBeginOffset = 0x08;
    constexpr std::size_t kListEndOffset = 0x10;
    constexpr std::size_t kFindByClientIdSlot = 0x58 / sizeof(void*);
    constexpr std::size_t kSaveSlot = 0x80 / sizeof(void*);
    // A native loadout. Its name is an MSVC std::wstring, kept inside the
    // loadout while it fits.
    constexpr std::size_t kItemsBeginOffset = 0x08;
    constexpr std::size_t kItemsEndOffset = 0x10;
    constexpr std::size_t kNameOffset = 0x20;
    constexpr std::size_t kNameSizeOffset = 0x30;
    constexpr std::size_t kNameCapacityOffset = 0x38;
    constexpr std::uint64_t kInlineNameCapacity = 7;
    constexpr std::uint64_t kMaximumNativeName = 256;
    constexpr std::size_t kCharacterIdOffset = 0x40;
    constexpr std::size_t kLoadoutIdOffset = 0x48;
    constexpr std::size_t kSlotOffset = 0x4C;
    constexpr std::size_t kClientIdOffset = 0x50;
    constexpr std::size_t kTypeOffset = 0x58;
    constexpr std::size_t kDirtyOffset = 0x5A;
    // Set by the game's own delete. The loadout stays in the list like this
    // until the server's answer takes it out.
    constexpr std::size_t kDeletedOffset = 0x5D;
    constexpr std::size_t kLoadoutSize = 0x60;
    constexpr std::size_t kSetItemsSlot = 0x18 / sizeof(void*);
    constexpr std::size_t kSetNameSlot = 0x20 / sizeof(void*);

    struct NativeItem {
        std::uint64_t loadoutItemId;
        std::uint32_t itemId;
        std::uint32_t valueId;
        std::uint32_t count;
        std::uint32_t sortOrder;
    };
    static_assert(sizeof(NativeItem) == 0x18);

    constexpr std::size_t kMaximumLoadouts = 4096;
    constexpr std::size_t kMaximumItems = 16;

    constexpr int kMaximumPlayerName = 64;

    using CharacterIdFn = int (*)(int profileId);
    using CreateLoadoutFn = UUIData_Loadout* (*)(UUIDataLoadouts * loadouts, int profileId, std::int16_t type, int slot);
    using RefreshLoadoutFn = void (*)(UUIData_Loadout* loadout);
    using FindByClientIdFn = bool (*)(void* manager, int clientId, std::uint8_t** loadout);
    using SaveFn = bool (*)(void* manager, std::uint8_t* loadout);
    using SetItemsFn = void (*)(std::uint8_t* loadout, const NativeItem* items, int count);
    using SetNameFn = void (*)(std::uint8_t* loadout, const wchar_t* name);

    struct GameFunctions {
        std::uint8_t* const* clientManager = nullptr;
        CharacterIdFn characterId = nullptr;
        CreateLoadoutFn create = nullptr;
        RefreshLoadoutFn refresh = nullptr;
    };

    const GameFunctions& Functions() {
        static const GameFunctions functions = [] {
            GameFunctions result;
            if (const auto site = ModuleScanner::FindPattern(kClientManagerPattern, L"Paladins.exe")) result.clientManager = RelativeAddress::ResolveRipRelativeTarget<std::uint8_t* const*>(site);
            result.characterId = reinterpret_cast<CharacterIdFn>(ModuleScanner::FindPattern(kCharacterIdPattern, L"Paladins.exe"));
            result.create = reinterpret_cast<CreateLoadoutFn>(ModuleScanner::FindPattern(kCreateLoadoutPattern, L"Paladins.exe"));
            result.refresh = reinterpret_cast<RefreshLoadoutFn>(ModuleScanner::FindPattern(kRefreshLoadoutPattern, L"Paladins.exe"));
            if (!result.clientManager || !result.characterId || !result.create || !result.refresh) DebugLog::Print("loadout import: game functions not found");
            return result;
        }();
        return functions;
    }

    constexpr ULONGLONG kAccountReadMs = 500;
    // The page stops asking when it closes; the reads stop soon after.
    constexpr ULONGLONG kAccountWatchMs = 1500;

    std::atomic_bool g_pageShown{false};
    std::atomic<std::uint64_t> g_revision{1};
    std::mutex g_mutex;
    std::vector<Entry> g_entries;
    std::vector<SlotChange> g_changes;
    std::string g_accountProblem;
    std::string g_accountName;

    void Changed() {
        g_revision.fetch_add(1, std::memory_order_relaxed);
    }

    // A champion's loadouts in the account, as last read, while the page
    // asks for them.
    struct AccountRead {
        ULONGLONG watchedAt = 0;
        ULONGLONG readAt = 0;
        bool read = false;
        AccountState state = AccountState::Loading;
        std::vector<AccountDeck> decks;
    };
    std::map<int, AccountRead> g_account;

    // At most the game's name length in characters, not cutting one in two.
    std::string ClippedName(const std::string& name) {
        std::size_t end = 0;
        for (std::size_t characters = 0; end < name.size() && characters < LoadoutImport::kMaximumNameLength; ++characters) {
            ++end;
            while (end < name.size() && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80)
                ++end;
        }
        return name.substr(0, end);
    }

    std::vector<std::uint32_t> Levels(const Deck& deck) {
        std::vector<std::uint32_t> levels;
        for (const LoadoutImport::Card& card : deck.cards)
            levels.push_back(card.count);
        return levels;
    }

    std::wstring Wide(const std::string& text) {
        if (text.empty()) return {};
        const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
        if (length <= 0) return {};
        std::wstring result(static_cast<std::size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), length);
        return result;
    }

    std::string Utf8(const wchar_t* text, const int length) {
        if (!text || length <= 0) return {};
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
        if (bytes <= 0) return {};
        std::string result(static_cast<std::size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text, length, result.data(), bytes, nullptr, nullptr);
        return result;
    }

    std::string Folded(const std::string& text) {
        std::string folded;
        for (const unsigned char c : text)
            if (!std::isspace(c)) folded += static_cast<char>(std::tolower(c));
        return folded;
    }

    std::string Letters(const std::string& text) {
        std::string letters;
        for (const unsigned char c : text)
            if (std::isalnum(c)) letters += static_cast<char>(std::tolower(c));
        return letters;
    }

    // Whether the item is one of the champion's cards, by the catalogue of
    // every card in the game. A deck read from a file or a code can name
    // anything, and only a known card of the champion may reach the account.
    bool IsCardOf(const std::string& champion, const std::uint32_t itemId) {
        const LoadoutCatalogue::Entry* card = LoadoutCatalogue::Find(static_cast<int>(itemId));
        return card && card->kind == LoadoutCatalogue::Kind::Card && Letters(card->champion) == champion;
    }

    // A deck from a file or a code, cut to what a deck can be.
    void Tidy(Deck& deck) {
        if (deck.cards.size() > static_cast<std::size_t>(LoadoutImport::kDeckCards)) deck.cards.resize(LoadoutImport::kDeckCards);
        for (std::size_t index = 0; index < deck.cards.size(); ++index) {
            deck.cards[index].count = std::clamp<std::uint32_t>(deck.cards[index].count, 1, LoadoutImport::kMaximumLevel);
            deck.cards[index].sortOrder = static_cast<std::uint32_t>(index);
        }
    }

    template<typename T>
    T VirtualAt(const void* object, const std::size_t slot) {
        return reinterpret_cast<T>((*static_cast<void* const* const*>(object))[slot]);
    }

    // The game's object of the logged-in account, readable up to its loadout
    // manager, or null.
    const std::uint8_t* NativeAccount(ReadableMemory::RegionCache& memory) {
        const GameFunctions& game = Functions();
        if (!game.clientManager || !memory.IsReadable(game.clientManager, sizeof(void*))) return nullptr;
        const std::uint8_t* clientManager = *game.clientManager;
        if (!clientManager || !memory.IsReadable(clientManager + kAccountOffset, sizeof(void*))) return nullptr;
        const std::uint8_t* account = *reinterpret_cast<std::uint8_t* const*>(clientManager + kAccountOffset);
        return account && memory.IsReadable(account, kLoadoutManagerOffset + sizeof(void*)) ? account : nullptr;
    }

    void* LoadoutManager() {
        ReadableMemory::RegionCache memory;
        const std::uint8_t* account = NativeAccount(memory);
        if (!account) return nullptr;
        void* manager = *reinterpret_cast<void* const*>(account + kLoadoutManagerOffset);
        if (!manager || !memory.IsReadable(manager, kListEndOffset + sizeof(void*))) return nullptr;
        const auto* vtable = *static_cast<void* const* const*>(manager);
        return memory.IsReadable(vtable, (kSaveSlot + 1) * sizeof(void*)) ? manager : nullptr;
    }

    // Calls visit(loadout, slot) for each of your card decks for the
    // character, or for every character when it is 0, until it returns false.
    template<typename Visit>
    void ForEachDeck(void* manager, const std::uint32_t characterId, ReadableMemory::RegionCache& memory, Visit visit) {
        const auto* list = static_cast<const std::uint8_t*>(manager);
        auto* const* begin = *reinterpret_cast<std::uint8_t* const* const*>(list + kListBeginOffset);
        auto* const* end = *reinterpret_cast<std::uint8_t* const* const*>(list + kListEndOffset);
        if (!begin || end < begin || static_cast<std::size_t>(end - begin) > kMaximumLoadouts || !memory.IsReadable(begin, static_cast<std::size_t>(end - begin) * sizeof(void*))) return;
        for (auto* const* entry = begin; entry != end; ++entry) {
            std::uint8_t* loadout = *entry;
            if (!loadout || !memory.IsReadable(loadout, kLoadoutSize)) continue;
            if (*reinterpret_cast<const std::int16_t*>(loadout + kTypeOffset) != LoadoutImport::kCardDeckType) continue;
            if (characterId && *reinterpret_cast<const std::uint32_t*>(loadout + kCharacterIdOffset) != characterId) continue;
            if (!visit(loadout, *reinterpret_cast<const int*>(loadout + kSlotOffset))) return;
        }
    }

    // Your card deck for the champion in a 0-based slot, or null.
    std::uint8_t* FindDeck(void* manager, const std::uint32_t characterId, const int slot) {
        ReadableMemory::RegionCache memory;
        std::uint8_t* found = nullptr;
        ForEachDeck(manager, characterId, memory, [&](std::uint8_t* loadout, const int deckSlot) {
            if (deckSlot == slot) found = loadout;
            return !found;
        });
        return found;
    }

    std::string NativeName(const std::uint8_t* loadout, ReadableMemory::RegionCache& memory) {
        const auto size = *reinterpret_cast<const std::uint64_t*>(loadout + kNameSizeOffset);
        const auto capacity = *reinterpret_cast<const std::uint64_t*>(loadout + kNameCapacityOffset);
        if (size == 0 || size > kMaximumNativeName || capacity < size) return {};
        const wchar_t* text = capacity <= kInlineNameCapacity ? reinterpret_cast<const wchar_t*>(loadout + kNameOffset) : *reinterpret_cast<const wchar_t* const*>(loadout + kNameOffset);
        if (!text || !memory.IsReadable(text, static_cast<std::size_t>(size) * sizeof(wchar_t))) return {};
        return Utf8(text, static_cast<int>(size));
    }

    AccountDeck ReadDeck(const std::uint8_t* loadout, const int slot, ReadableMemory::RegionCache& memory) {
        AccountDeck read;
        read.slot = slot;
        read.deck.loadoutId = *reinterpret_cast<const std::uint32_t*>(loadout + kLoadoutIdOffset);
        read.deck.name = NativeName(loadout, memory);
        if (loadout[kDeletedOffset]) return read;
        const auto* begin = *reinterpret_cast<const NativeItem* const*>(loadout + kItemsBeginOffset);
        const auto* end = *reinterpret_cast<const NativeItem* const*>(loadout + kItemsEndOffset);
        if (begin && end > begin && static_cast<std::size_t>(end - begin) <= kMaximumItems && memory.IsReadable(begin, static_cast<std::size_t>(end - begin) * sizeof(NativeItem))) {
            for (const NativeItem* item = begin; item != end; ++item)
                read.deck.cards.push_back({item->itemId, item->valueId, item->count, item->sortOrder});
        }
        std::sort(read.deck.cards.begin(), read.deck.cards.end(), [](const LoadoutImport::Card& left, const LoadoutImport::Card& right) { return left.sortOrder < right.sortOrder; });
        return read;
    }

    bool SameKey(const Entry& a, const Entry& b) {
        return a.playerId == b.playerId && a.championId == b.championId && a.deck.loadoutId == b.deck.loadoutId;
    }

    // Whether the account's loadout is the set's. A set loadout without a
    // name leaves the account's name as it is, so it matches any.
    bool SameLoadout(const Deck& account, const Deck& mine) {
        return (mine.name.empty() || Folded(account.name) == Folded(mine.name)) && LoadoutImport::SameCards(account, mine);
    }

    struct AccountView {
        AccountState state = AccountState::Loading;
        std::vector<AccountDeck> decks;
    };

    bool SameRead(const std::vector<AccountDeck>& a, const std::vector<AccountDeck>& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const AccountDeck& left, const AccountDeck& right) { return left.slot == right.slot && left.deck.loadoutId == right.deck.loadoutId && left.deck.name == right.deck.name && LoadoutImport::SameCards(left.deck, right.deck); });
    }

    template<typename Visit>
    void ForEachObject(UClass* type, Visit visit) {
        if (!UObject::GObjects || !type) return;
        auto& objects = UObject::GetGlobalObjects();
        for (std::size_t index = 0; index < objects.Num(); ++index) {
            UObject* object = objects.GetByIndex(index);
            if (!object || !object->IsA(type) || object->GetName().rfind("Default__", 0) == 0) continue;
            if (!visit(object)) return;
        }
    }

    UUIDataLoadouts* UiLoadouts() {
        UUIDataLoadouts* found = nullptr;
        ForEachObject(UUIDataLoadouts::StaticClass(), [&](UObject* object) {
            found = static_cast<UUIDataLoadouts*>(object);
            return false;
        });
        return found;
    }

    // Lets the loadout menus show what these native loadouts now hold, and
    // drops edits of theirs that a later save there would put back.
    void RefreshMenus(const std::vector<int>& clientIds) {
        if (clientIds.empty()) return;
        const RefreshLoadoutFn refresh = Functions().refresh;
        ForEachObject(UUIData_Loadout::StaticClass(), [&](UObject* object) {
            auto* loadout = static_cast<UUIData_Loadout*>(object);
            if (std::find(clientIds.begin(), clientIds.end(), loadout->m_dwLoadoutId.A) == clientIds.end()) return true;
            loadout->m_bPendingNameChange = 0;
            loadout->m_bItemsDirty = 0;
            refresh(loadout);
            return true;
        });
    }

    // Where a champion's decks are saved in the logged-in account.
    struct Account {
        void* manager = nullptr;
        std::uint32_t characterId = 0;
        // Why there is no such place, or empty.
        std::string problem;
        bool owned = true;
    };

    Account AccountFor(const int championId) {
        const GameFunctions& game = Functions();
        if (!game.characterId || !game.create || !game.refresh) return {nullptr, 0, "This game version is not supported."};
        void* manager = LoadoutManager();
        if (!manager) return {nullptr, 0, "Your loadouts are not loaded yet."};
        const int characterId = game.characterId(championId);
        if (!characterId) return {nullptr, 0, "You do not own " + GameData::ChampionName(championId) + ".", false};
        return {manager, static_cast<std::uint32_t>(characterId), {}};
    }

    // Writes the deck into your loadout for the champion in a 0-based slot,
    // making the loadout when the slot is empty, and saves it. Adds the
    // loadout's client id to `changed`, for RefreshMenus. Returns why it
    // could not, or empty.
    std::string SaveDeck(const Account& account, const int championId, const int slot, const Deck& deck, std::vector<int>& changed) {
        const GameFunctions& game = Functions();
        void* manager = account.manager;
        std::uint8_t* loadout = FindDeck(manager, account.characterId, slot);
        if (!loadout) {
            UUIDataLoadouts* loadouts = UiLoadouts();
            UUIData_Loadout* created = loadouts ? game.create(loadouts, championId, LoadoutImport::kCardDeckType, slot) : nullptr;
            if (!created || !VirtualAt<FindByClientIdFn>(manager, kFindByClientIdSlot)(manager, created->m_dwLoadoutId.A, &loadout) || !loadout) return "The game did not make a loadout in that slot.";
        }

        // Cards keep the item ids of the cards they replace, as the editor's do.
        std::vector<NativeItem> items;
        for (const LoadoutImport::Card& card : deck.cards)
            items.push_back({0, card.itemId, card.valueId, card.count, static_cast<std::uint32_t>(items.size())});
        ReadableMemory::RegionCache memory;
        const auto* existingBegin = *reinterpret_cast<const NativeItem* const*>(loadout + kItemsBeginOffset);
        const auto* existingEnd = *reinterpret_cast<const NativeItem* const*>(loadout + kItemsEndOffset);
        if (existingBegin && existingEnd > existingBegin && static_cast<std::size_t>(existingEnd - existingBegin) <= kMaximumItems && memory.IsReadable(existingBegin, static_cast<std::size_t>(existingEnd - existingBegin) * sizeof(NativeItem))) {
            for (std::size_t index = 0; index < items.size() && existingBegin + index < existingEnd; ++index)
                items[index].loadoutItemId = existingBegin[index].loadoutItemId;
        }

        VirtualAt<SetItemsFn>(loadout, kSetItemsSlot)(loadout, items.data(), static_cast<int>(items.size()));
        const std::wstring name = Wide(deck.name);
        if (!name.empty()) VirtualAt<SetNameFn>(loadout, kSetNameSlot)(loadout, name.c_str());
        const bool dirty = loadout[kDirtyOffset] != 0;
        changed.push_back(*reinterpret_cast<const int*>(loadout + kClientIdOffset));
        const bool sent = VirtualAt<SaveFn>(manager, kSaveSlot)(manager, loadout);
        if (!sent && dirty) return "The game did not save the loadout.";
        return {};
    }

    // Empties the 0-based slot as the loadout editor's delete does. The game
    // sends nothing for a loadout saved without cards. `changed` and what it
    // returns are as SaveDeck's.
    std::string DeleteDeck(const Account& account, const int slot, std::vector<int>& changed) {
        std::uint8_t* loadout = FindDeck(account.manager, account.characterId, slot);
        if (!loadout || loadout[kDeletedOffset]) return {};
        changed.push_back(*reinterpret_cast<const int*>(loadout + kClientIdOffset));
        loadout[kDeletedOffset] = 1;
        loadout[kDirtyOffset] = 1;
        if (!VirtualAt<SaveFn>(account.manager, kSaveSlot)(account.manager, loadout)) {
            loadout[kDeletedOffset] = 0;
            return "The game did not remove the loadout.";
        }
        return {};
    }

    // Why the account cannot take the change now, or empty.
    std::string Obstacle(const Account& account, const SlotChange& change) {
        if (!account.problem.empty()) return account.problem;
        const std::uint8_t* held = FindDeck(account.manager, account.characterId, change.slot);
        if (!change.deck) return held && !*reinterpret_cast<const std::uint32_t*>(held + kLoadoutIdOffset) ? "The game is still saving that loadout. Try again in a moment." : std::string();
        // The answer to the delete would take the new cards with it.
        if (held && held[kDeletedOffset]) return "The game is still emptying that slot. Try again in a moment.";
        return LoadoutImport::Problem(*change.deck, change.championId);
    }

    void RunChanges() {
        std::vector<SlotChange> changes;
        {
            std::lock_guard lock(g_mutex);
            changes.swap(g_changes);
        }
        if (changes.empty()) return;
        std::set<int> stopped;
        std::string problem;
        std::vector<int> changed;
        for (const bool checking : {true, false}) {
            for (const SlotChange& change : changes) {
                if (stopped.contains(change.championId)) continue;
                std::string why;
                try {
                    const Account account = AccountFor(change.championId);
                    if (checking)
                        why = Obstacle(account, change);
                    else
                        why = change.deck ? SaveDeck(account, change.championId, change.slot, *change.deck, changed) : DeleteDeck(account, change.slot, changed);
                } catch (...) {
                    why = "Not enough memory.";
                }
                if (why.empty()) continue;
                stopped.insert(change.championId);
                if (problem.empty()) problem = GameData::ChampionName(change.championId) + ", slot " + std::to_string(change.slot + 1) + ": " + why;
            }
        }
        RefreshMenus(changed);
        std::lock_guard lock(g_mutex);
        g_accountProblem = std::move(problem);
        for (auto& [championId, read] : g_account)
            read.readAt = 0;
        Changed();
    }

    // The account's card decks for these champions, from one pass over its
    // loadouts.
    std::map<int, AccountView> ReadAccounts(const std::vector<int>& championIds) {
        std::map<int, AccountView> views;
        const GameFunctions& game = Functions();
        void* manager = game.characterId && game.create && game.refresh ? LoadoutManager() : nullptr;
        if (!manager) {
            for (const int championId : championIds)
                views[championId] = {AccountState::NotLoaded, {}};
            return views;
        }
        std::map<std::uint32_t, std::vector<AccountDeck>> byCharacter;
        ReadableMemory::RegionCache memory;
        ForEachDeck(manager, 0, memory, [&](const std::uint8_t* loadout, const int slot) {
            if (slot >= 0 && slot < LoadoutImport::kSlots) byCharacter[*reinterpret_cast<const std::uint32_t*>(loadout + kCharacterIdOffset)].push_back(ReadDeck(loadout, slot, memory));
            return true;
        });
        for (const int championId : championIds) {
            const int characterId = game.characterId(championId);
            if (!characterId) {
                views[championId] = {AccountState::NotOwned, {}};
                continue;
            }
            AccountView& view = views[championId];
            view.state = AccountState::Ready;
            if (const auto found = byCharacter.find(static_cast<std::uint32_t>(characterId)); found != byCharacter.end()) view.decks = found->second;
            std::sort(view.decks.begin(), view.decks.end(), [](const AccountDeck& left, const AccountDeck& right) { return left.slot < right.slot; });
        }
        return views;
    }

    void ReadAccountName() {
        ReadableMemory::RegionCache memory;
        const std::uint8_t* account = NativeAccount(memory);
        const wchar_t* name = account ? *reinterpret_cast<const wchar_t* const*>(account + kPlayerNameOffset) : nullptr;
        int length = 0;
        while (length < kMaximumPlayerName && memory.IsReadable(name + length, sizeof(wchar_t)) && name[length])
            ++length;
        std::string read = Utf8(name, length);
        std::lock_guard lock(g_mutex);
        if (read == g_accountName) return;
        g_accountName = std::move(read);
        Changed();
    }

    void ReadWatchedAccounts() {
        const ULONGLONG now = GetTickCount64();
        std::vector<int> due;
        {
            std::lock_guard lock(g_mutex);
            std::erase_if(g_account, [&](const auto& item) { return now - item.second.watchedAt > kAccountWatchMs; });
            for (const auto& [championId, read] : g_account)
                if (!read.read || now - read.readAt >= kAccountReadMs) due.push_back(championId);
        }
        if (due.empty()) return;
        ReadAccountName();
        std::map<int, AccountView> views = ReadAccounts(due);
        std::lock_guard lock(g_mutex);
        for (auto& [championId, view] : views) {
            const auto found = g_account.find(championId);
            if (found == g_account.end()) continue;
            AccountRead& read = found->second;
            read.readAt = now;
            if (read.read && read.state == view.state && SameRead(read.decks, view.decks)) continue;
            read.read = true;
            read.state = view.state;
            read.decks = std::move(view.decks);
            Changed();
        }
    }

    Entry* SetLoadoutIn(const int championId, const int slot) {
        const auto found = std::find_if(g_entries.begin(), g_entries.end(), [&](const Entry& entry) { return entry.championId == championId && entry.slot == slot; });
        return found == g_entries.end() ? nullptr : &*found;
    }

    const AccountRead* ReadyAccount(const int championId) {
        const auto found = g_account.find(championId);
        return found != g_account.end() && found->second.read && found->second.state == AccountState::Ready ? &found->second : nullptr;
    }

    // Call with g_mutex held.
    int FreeSlotLocked(const int championId) {
        const AccountRead* account = ReadyAccount(championId);
        int firstFree = -1;
        for (int slot = 0; slot < LoadoutImport::kSlots; ++slot) {
            if (SetLoadoutIn(championId, slot)) continue;
            if (firstFree < 0) firstFree = slot;
            if (!account) break;
            const bool accountEmpty = std::none_of(account->decks.begin(), account->decks.end(), [&](const AccountDeck& deck) { return deck.slot == slot && !deck.deck.cards.empty(); });
            if (accountEmpty) return slot;
        }
        return firstFree;
    }

    std::uint32_t NextOwnIdLocked() {
        std::uint32_t loadoutId = 1;
        for (const Entry& entry : g_entries)
            if (entry.playerId == 0) loadoutId = (std::max)(loadoutId, entry.deck.loadoutId + 1);
        return loadoutId;
    }

    // Puts a new loadout into the set, in its own slot when that is free.
    // Call with g_mutex held.
    bool AddLocked(Entry entry) {
        if (entry.slot < 0 || entry.slot >= LoadoutImport::kSlots || SetLoadoutIn(entry.championId, entry.slot)) entry.slot = FreeSlotLocked(entry.championId);
        if (entry.slot < 0) return false;
        entry.originalLevels = Levels(entry.deck);
        g_entries.push_back(std::move(entry));
        return true;
    }

    // Call with g_mutex held.
    void StoreLocked(Entry entry) {
        std::erase_if(g_entries, [&](const Entry& other) { return other.championId == entry.championId && other.slot == entry.slot; });
        if (!entry.playerId || std::any_of(g_entries.begin(), g_entries.end(), [&](const Entry& other) { return SameKey(other, entry); })) {
            entry.playerId = 0;
            entry.playerName.clear();
            entry.deck.loadoutId = NextOwnIdLocked();
        }
        entry.deck.name = ClippedName(entry.deck.name);
        Tidy(entry.deck);
        AddLocked(std::move(entry));
    }

    // Makes the account's loadout the set's in a slot. Call with g_mutex
    // held.
    void TakeLocked(const int championId, const Deck& held, const int slot) {
        if (held.cards.empty()) return;
        const Entry* mine = SetLoadoutIn(championId, slot);
        if (mine && SameLoadout(held, mine->deck)) return;
        Entry entry;
        entry.championId = championId;
        entry.deck = held;
        entry.slot = slot;
        StoreLocked(std::move(entry));
    }
} // namespace

namespace LoadoutImport {
    bool Contains(const std::uint64_t playerId, const int championId, const std::uint32_t loadoutId) {
        std::lock_guard lock(g_mutex);
        return std::any_of(g_entries.begin(), g_entries.end(), [&](const Entry& entry) { return entry.playerId == playerId && entry.championId == championId && entry.deck.loadoutId == loadoutId; });
    }

    AccountState AccountDecks(const int championId, std::vector<AccountDeck>& decks) {
        std::lock_guard lock(g_mutex);
        const auto found = g_account.find(championId);
        if (found == g_account.end() || !found->second.read) {
            decks.clear();
            return AccountState::Loading;
        }
        decks = found->second.decks;
        return found->second.state;
    }

    void WatchAccounts(const std::vector<int>& championIds) {
        std::lock_guard lock(g_mutex);
        const ULONGLONG now = GetTickCount64();
        for (const int championId : championIds)
            g_account[championId].watchedAt = now;
    }

    std::uint64_t Revision() {
        return g_revision.load(std::memory_order_relaxed);
    }

    std::string AccountName() {
        std::lock_guard lock(g_mutex);
        return g_accountName;
    }

    std::vector<Placement> Placements(const std::vector<Entry>& entries) {
        std::vector<Placement> placements(entries.size());
        std::lock_guard lock(g_mutex);
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const Entry& entry = entries[index];
            Placement& placement = placements[index];
            const auto found = g_account.find(entry.championId);
            if (found == g_account.end() || !found->second.read) continue;
            const AccountRead& account = found->second;
            if (account.state == AccountState::NotOwned) placement = Placement::NotOwned;
            if (account.state != AccountState::Ready) continue;
            const auto held = std::find_if(account.decks.begin(), account.decks.end(), [&](const AccountDeck& deck) { return deck.slot == entry.slot; });
            if (held == account.decks.end() || held->deck.cards.empty())
                placement = Placement::Empty;
            else
                placement = SameLoadout(held->deck, entry.deck) ? Placement::Already : Placement::Replaces;
        }
        return placements;
    }

    int FreeSlot(const int championId) {
        std::lock_guard lock(g_mutex);
        return FreeSlotLocked(championId);
    }

    void Take(const int championId, const int from, const int to) {
        std::lock_guard lock(g_mutex);
        const AccountRead* account = ReadyAccount(championId);
        if (!account) return;
        for (const AccountDeck& held : account->decks)
            if (held.slot == from) TakeLocked(championId, held.deck, to);
        Changed();
    }

    void TakeAll() {
        std::lock_guard lock(g_mutex);
        for (const auto& [championId, read] : g_account) {
            if (!read.read || read.state != AccountState::Ready) continue;
            for (const AccountDeck& held : read.decks)
                TakeLocked(championId, held.deck, held.slot);
        }
        Changed();
    }

    bool SameCards(const Deck& a, const Deck& b) {
        return std::equal(a.cards.begin(), a.cards.end(), b.cards.begin(), b.cards.end(), [](const Card& left, const Card& right) { return left.itemId == right.itemId && left.count == right.count; });
    }

    std::string Problem(const Deck& deck, const int championId) {
        if (deck.cards.size() != static_cast<std::size_t>(kDeckCards)) return "It needs " + std::to_string(kDeckCards) + " cards.";
        const std::string champion = GameData::ChampionName(championId);
        if (champion.empty()) return "The game has not loaded its champions yet.";
        const std::string letters = Letters(champion);
        for (std::size_t index = 0; index < deck.cards.size(); ++index) {
            const Card& card = deck.cards[index];
            if (!IsCardOf(letters, card.itemId)) return "One of its cards is not a " + champion + " card.";
            if (card.count < 1 || card.count > static_cast<std::uint32_t>(kMaximumLevel)) return "A card's level is not 1 to " + std::to_string(kMaximumLevel) + ".";
            for (std::size_t other = 0; other < index; ++other)
                if (deck.cards[other].itemId == card.itemId) return "It has the same card twice.";
        }
        const int points = Points(deck);
        if (points != kDeckPoints) return "Its levels add up to " + std::to_string(points) + ". The game takes " + std::to_string(kDeckPoints) + ".";
        return {};
    }

    void MarkPageShown() {
        g_pageShown.store(true, std::memory_order_relaxed);
    }

    bool PageShown() {
        return g_pageShown.load(std::memory_order_relaxed);
    }

    void Store(const Entry& entry) {
        std::lock_guard lock(g_mutex);
        StoreLocked(entry);
        Changed();
    }

    int Points(const Deck& deck) {
        int points = 0;
        for (const Card& card : deck.cards)
            points += static_cast<int>(card.count);
        return points;
    }

    void Remove(const std::uint64_t playerId, const int championId, const std::uint32_t loadoutId) {
        std::lock_guard lock(g_mutex);
        std::erase_if(g_entries, [&](const Entry& entry) { return entry.playerId == playerId && entry.championId == championId && entry.deck.loadoutId == loadoutId; });
        Changed();
    }

    void Move(const int championId, const int from, const int to) {
        std::lock_guard lock(g_mutex);
        Entry* moved = SetLoadoutIn(championId, from);
        if (!moved) return;
        if (Entry* other = SetLoadoutIn(championId, to)) other->slot = from;
        moved->slot = to;
        Changed();
    }

    void Clear(const int championId) {
        std::lock_guard lock(g_mutex);
        std::erase_if(g_entries, [&](const Entry& entry) { return !championId || entry.championId == championId; });
        Changed();
    }

    std::vector<Entry> Entries() {
        std::lock_guard lock(g_mutex);
        return g_entries;
    }

    void ChangeAccount(const std::vector<SlotChange>& changes) {
        std::lock_guard lock(g_mutex);
        g_changes.insert(g_changes.end(), changes.begin(), changes.end());
        g_accountProblem.clear();
        Changed();
    }

    std::string AccountProblem() {
        std::lock_guard lock(g_mutex);
        return g_accountProblem;
    }

    namespace {
        nlohmann::json CardsToJson(const Deck& deck) {
            nlohmann::json cards = nlohmann::json::array();
            for (const Card& card : deck.cards)
                cards.push_back({card.itemId, card.valueId, card.count, card.sortOrder});
            return cards;
        }

        std::vector<Card> CardsFromJson(const nlohmann::json& cards) {
            Deck deck;
            for (const nlohmann::json& card : cards)
                deck.cards.push_back({card.at(0).get<std::uint32_t>(), card.at(1).get<std::uint32_t>(), card.at(2).get<std::uint32_t>(), card.at(3).get<std::uint32_t>()});
            Tidy(deck);
            return deck.cards;
        }
    } // namespace

    nlohmann::json ToJson() {
        nlohmann::json list = nlohmann::json::array();
        std::lock_guard lock(g_mutex);
        for (const Entry& entry : g_entries)
            list.push_back({{"player", entry.playerId}, {"playerName", entry.playerName}, {"champion", entry.championId}, {"loadout", entry.deck.loadoutId}, {"name", entry.deck.name}, {"cards", CardsToJson(entry.deck)}, {"originalLevels", entry.originalLevels}, {"slot", entry.slot}});
        return list;
    }

    void FromJson(const nlohmann::json& list) {
        std::vector<Entry> entries;
        if (list.is_array()) {
            for (const nlohmann::json& item : list) {
                try {
                    Entry entry;
                    entry.playerId = item.at("player").get<std::uint64_t>();
                    entry.playerName = item.value("playerName", std::string{});
                    entry.championId = item.at("champion").get<int>();
                    entry.deck.loadoutId = item.value("loadout", 0u);
                    entry.deck.name = ClippedName(item.value("name", std::string{}));
                    entry.deck.cards = CardsFromJson(item.at("cards"));
                    entry.originalLevels = item.value("originalLevels", std::vector<std::uint32_t>{});
                    if (entry.originalLevels.size() != entry.deck.cards.size()) entry.originalLevels = Levels(entry.deck);
                    entry.slot = std::clamp(item.value("slot", -1), -1, kSlots - 1);
                    if (entry.championId && entry.deck.loadoutId) entries.push_back(std::move(entry));
                } catch (...) {
                    // A damaged entry is left out.
                }
            }
        }
        std::lock_guard lock(g_mutex);
        // A file from before the set had slots names none, or one twice:
        // those loadouts get the champion's free slots in their order, and
        // one that finds none is left out.
        g_entries.clear();
        std::vector<Entry> unplaced;
        for (Entry& entry : entries) {
            if (entry.slot < 0 || SetLoadoutIn(entry.championId, entry.slot))
                unplaced.push_back(std::move(entry));
            else
                g_entries.push_back(std::move(entry));
        }
        for (Entry& entry : unplaced) {
            entry.slot = FreeSlotLocked(entry.championId);
            if (entry.slot >= 0) g_entries.push_back(std::move(entry));
        }
        Changed();
    }

    namespace {
        // Version 1: base64url (no padding) of a MessagePack list of
        // [player, player name, champion, loadout, name, [[card, value, level]...], original levels, slot].
        // Codes made before the set had slots end at the levels.
        constexpr std::string_view kCodePrefix = "WLO1-";
        constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

        std::string Base64(const std::vector<std::uint8_t>& bytes) {
            std::string text;
            std::uint32_t bits = 0;
            int pending = 0;
            for (const std::uint8_t byte : bytes) {
                bits = (bits << 8) | byte;
                pending += 8;
                while (pending >= 6) {
                    pending -= 6;
                    text += kBase64[(bits >> pending) & 63];
                }
            }
            if (pending > 0) text += kBase64[(bits << (6 - pending)) & 63];
            return text;
        }

        bool FromBase64(const std::string_view text, std::vector<std::uint8_t>& bytes) {
            std::uint32_t bits = 0;
            int pending = 0;
            for (const char character : text) {
                const std::size_t value = kBase64.find(character);
                if (value == std::string_view::npos) return false;
                bits = (bits << 6) | static_cast<std::uint32_t>(value);
                pending += 6;
                if (pending >= 8) {
                    pending -= 8;
                    bytes.push_back(static_cast<std::uint8_t>(bits >> pending));
                }
            }
            return true;
        }

        bool SameDeck(const Entry& a, const Entry& b) {
            if (a.playerId != b.playerId || a.championId != b.championId || a.deck.name != b.deck.name || a.deck.cards.size() != b.deck.cards.size()) return false;
            for (std::size_t index = 0; index < a.deck.cards.size(); ++index)
                if (a.deck.cards[index].itemId != b.deck.cards[index].itemId || a.deck.cards[index].count != b.deck.cards[index].count) return false;
            return true;
        }
    } // namespace

    std::string ListCode() {
        nlohmann::json list = nlohmann::json::array();
        {
            std::lock_guard lock(g_mutex);
            for (const Entry& entry : g_entries) {
                nlohmann::json cards = nlohmann::json::array();
                for (const Card& card : entry.deck.cards)
                    cards.push_back({card.itemId, card.valueId, card.count});
                list.push_back({entry.playerId, entry.playerName, entry.championId, entry.deck.loadoutId, entry.deck.name, std::move(cards), entry.originalLevels, entry.slot});
            }
        }
        return std::string(kCodePrefix) + Base64(nlohmann::json::to_msgpack(list));
    }

    int AddCode(const std::string_view code) {
        std::string text;
        for (const char character : code)
            if (!std::isspace(static_cast<unsigned char>(character))) text += character;
        std::vector<std::uint8_t> bytes;
        if (!text.starts_with(kCodePrefix) || !FromBase64(std::string_view(text).substr(kCodePrefix.size()), bytes)) return -1;
        const nlohmann::json list = nlohmann::json::from_msgpack(bytes, true, false);
        if (!list.is_array()) return -1;

        std::vector<Entry> pasted;
        for (const nlohmann::json& item : list) {
            try {
                Entry entry;
                entry.playerId = item.at(0).get<std::uint64_t>();
                entry.playerName = item.at(1).get<std::string>();
                entry.championId = item.at(2).get<int>();
                entry.deck.loadoutId = item.at(3).get<std::uint32_t>();
                entry.deck.name = ClippedName(item.at(4).get<std::string>());
                for (const nlohmann::json& card : item.at(5)) {
                    if (entry.deck.cards.size() >= static_cast<std::size_t>(kDeckCards)) break;
                    const auto level = std::clamp<std::uint32_t>(card.at(2).get<std::uint32_t>(), 1, kMaximumLevel);
                    entry.deck.cards.push_back({card.at(0).get<std::uint32_t>(), card.at(1).get<std::uint32_t>(), level, static_cast<std::uint32_t>(entry.deck.cards.size())});
                }
                entry.originalLevels = item.at(6).get<std::vector<std::uint32_t>>();
                if (entry.originalLevels.size() != entry.deck.cards.size()) entry.originalLevels = Levels(entry.deck);
                entry.slot = item.size() > 7 ? std::clamp(item.at(7).get<int>(), -1, kSlots - 1) : -1;
                if (entry.championId > 0) pasted.push_back(std::move(entry));
            } catch (...) {
                // A damaged entry is left out.
            }
        }
        if (pasted.empty() && !list.empty()) return -1;

        std::lock_guard lock(g_mutex);
        int added = 0;
        for (Entry& entry : pasted) {
            if (std::any_of(g_entries.begin(), g_entries.end(), [&](const Entry& listed) { return SameDeck(listed, entry); })) continue;
            // Your own loadouts get fresh ids here; a copied one is kept once per player deck.
            if (entry.playerId == 0) {
                entry.deck.loadoutId = NextOwnIdLocked();
            } else if (std::any_of(g_entries.begin(), g_entries.end(), [&](const Entry& listed) { return SameKey(listed, entry); })) {
                continue;
            }
            const std::vector<std::uint32_t> levels = entry.originalLevels;
            if (!AddLocked(std::move(entry))) continue;
            g_entries.back().originalLevels = levels;
            ++added;
        }
        if (added) Changed();
        return added;
    }

    void Update() {
        if (!PageShown()) return;
        RunChanges();
        ReadWatchedAccounts();
    }
} // namespace LoadoutImport
