#include "LoadoutImportUi.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ext/imgui/imgui.h"
#include "src/Loadouts/CardArt.h"
#include "src/Loadouts/CardGroups.h"
#include "src/Loadouts/CardText.h"
#include "src/Loadouts/GameData.h"
#include "src/Loadouts/LoadoutImport.h"
#include "src/Loadouts/PageDraw.h"
#include "src/Loadouts/PlayerLookup.h"
#include "src/Overlay/OverlayMenuTheme.h"
#include "src/Overlay/PlayerAvatars.h"
#include "src/Overlay/UiWidgets.h"
#include "src/Runtime/ProductUiSupport.h"
#include "src/State/StreamerMode.h"

namespace {
    namespace Draw = PageDraw;
    namespace Palette = OverlayMenuTheme::Palette;
    namespace Metrics = OverlayMenuTheme::Metrics;
    using LoadoutImport::AccountDeck;
    using LoadoutImport::AccountState;
    using LoadoutImport::Deck;
    using LoadoutImport::Entry;
    using LoadoutImport::Placement;
    using LoadoutImport::SlotChange;
    using PlayerLookup::State;

    constexpr int kCardLevels = LoadoutImport::kMaximumLevel;
    constexpr int kDeckCards = LoadoutImport::kDeckCards;
    constexpr int kSlots = LoadoutImport::kSlots;
    constexpr float kHoldSeconds = 0.5f;
    // For more than one loadout at once.
    constexpr float kHoldAllSeconds = 1.0f;

    // The two lists a champion has: the set, kept in Wolper for any account,
    // and the loadouts of the account that is logged in.
    enum class Side {
        Stored,
        Account,
    };

    // One slot of the picked champion.
    struct Place {
        Side side = Side::Stored;
        int slot = 0;

        bool operator==(const Place&) const = default;
    };

    // 0 for what concerns all champions together.
    int g_champion = 0;
    char g_filter[32] = {};

    // Whether the editor stands in place of the champion's slots, and the
    // slot open in it.
    bool g_editing = false;
    Place g_open;
    // The open slot's loadout as edited here, on either side only saved on
    // request.
    Entry g_draft;
    char g_name[LoadoutImport::kMaximumNameLength + 1] = {};
    // The draft was sent to the account, which does not show it yet.
    bool g_saving = false;

    // The import pop-up: whom to find, and whether it shows the picked
    // player's loadouts in place of the players found.
    constexpr const char* kImportPopup = "##import";
    char g_query[64] = {};
    bool g_playerPicked = false;
    bool g_focusQuery = false;

    // Escape steps back out of the editor. It is taken from the window's
    // messages, so the game does not act on it too, until shortly after the
    // last frame that wanted it.
    constexpr ULONGLONG kEscapeMilliseconds = 250;
    std::atomic<ULONGLONG> g_escapeWantedUntil{0};
    std::atomic<ULONGLONG> g_escapedAt{0};

    // Whether Escape was pressed since the last frame. Without `wanted` the
    // key is left to others.
    bool TakeEscape(const bool wanted) {
        const ULONGLONG now = GetTickCount64();
        g_escapeWantedUntil = wanted ? now + kEscapeMilliseconds : 0;
        return now - g_escapedAt.exchange(0) < kEscapeMilliseconds && wanted;
    }

    // A loadout's way from one slot to another.
    struct Route {
        Place from;
        Place to;
    };
    // A copy over another loadout, asked about in the slot it would replace.
    std::optional<Route> g_replacing;
    // The slot a dragged loadout is over in this frame, and what letting go
    // of it would do, which the slots show, as of the frame before.
    std::optional<Place> g_dropTarget;
    std::optional<Route> g_drop;

    struct AccountOf {
        AccountState state = AccountState::Loading;
        std::vector<AccountDeck> decks;
    };

    // What the champion list says about a champion's stored loadouts.
    struct Mark {
        bool known = false;
        std::size_t differ = 0;
    };

    // Everything the page shows, read from the engine when it changed.
    struct Model {
        std::uint64_t revision = 0;
        double builtAt = -1.0;
        std::vector<std::pair<int, std::string>> champions;
        std::vector<int> championIds;
        std::vector<Entry> entries;
        std::vector<Placement> placements;
        // Why each stored loadout cannot be sent, or empty.
        std::vector<std::string> problems;
        std::map<std::pair<int, int>, std::size_t> bySlot;
        std::map<int, AccountOf> accounts;
        // By champion, with 0 for all of them together.
        std::map<int, Mark> marks;
        std::string accountName;
        std::string accountProblem;

        // Over all champions. Sending: every stored loadout the account
        // lacks and can take, how many of those replace another, and how
        // many it cannot take.
        std::vector<SlotChange> send;
        std::size_t sendReplaces = 0;
        std::size_t unsendable = 0;
        // Emptying the account's slots that have nothing stored.
        std::vector<SlotChange> clearUnstored;
        std::vector<SlotChange> clearAccount;
        // The account's loadouts that are not stored, and how many of them
        // are in the slot of another stored one.
        std::size_t take = 0;
        std::size_t takeReplaces = 0;

        // The index of the stored loadout in a champion's slot, or -1.
        int IndexOf(const int championId, const int slot) const {
            const auto found = bySlot.find({championId, slot});
            return found == bySlot.end() ? -1 : static_cast<int>(found->second);
        }

        AccountState StateOf(const int championId) const {
            const auto found = accounts.find(championId);
            return found == accounts.end() ? AccountState::Loading : found->second.state;
        }

        bool AccountKnown() const {
            return std::any_of(accounts.begin(), accounts.end(), [](const auto& account) { return account.second.state == AccountState::Ready; });
        }

        // The loadout in a slot of the picked champion, or null.
        const Deck* DeckIn(const Place place) const {
            if (place.side == Side::Stored) {
                const int index = IndexOf(g_champion, place.slot);
                return index < 0 ? nullptr : &entries[static_cast<std::size_t>(index)].deck;
            }
            const auto account = accounts.find(g_champion);
            if (account == accounts.end()) return nullptr;
            for (const AccountDeck& held : account->second.decks)
                if (held.slot == place.slot && !held.deck.cards.empty()) return &held.deck;
            return nullptr;
        }

        // How many loadouts the picked champion has on a side.
        int CountOn(const Side side) const {
            int count = 0;
            for (int slot = 0; slot < kSlots; ++slot)
                if (DeckIn({side, slot})) ++count;
            return count;
        }

        // The slot a new loadout of the picked champion gets, or -1.
        int FreeSlot(const Side side) const {
            if (side == Side::Stored) return LoadoutImport::FreeSlot(g_champion);
            for (int slot = 0; slot < kSlots && StateOf(g_champion) == AccountState::Ready; ++slot)
                if (!DeckIn({side, slot})) return slot;
            return -1;
        }
    };

    Model g_model;

    Model BuildModel() {
        Model model;
        model.revision = LoadoutImport::Revision();
        model.builtAt = ImGui::GetTime();
        model.champions = GameData::Champions();
        for (const auto& champion : model.champions)
            model.championIds.push_back(champion.first);
        model.entries = LoadoutImport::Entries();
        model.placements = LoadoutImport::Placements(model.entries);
        model.accountName = LoadoutImport::AccountName();
        model.accountProblem = LoadoutImport::AccountProblem();
        for (const int championId : model.championIds) {
            AccountOf& account = model.accounts[championId];
            account.state = LoadoutImport::AccountDecks(championId, account.decks);
        }

        for (std::size_t index = 0; index < model.entries.size(); ++index) {
            const Entry& entry = model.entries[index];
            model.bySlot[{entry.championId, entry.slot}] = index;
            const std::string& problem = model.problems.emplace_back(LoadoutImport::Problem(entry.deck, entry.championId));
            const Placement placement = model.placements[index];
            if (placement == Placement::NotOwned) ++model.unsendable;
            if (placement == Placement::Unknown || placement == Placement::NotOwned) continue;
            Mark& mark = model.marks[entry.championId];
            Mark& all = model.marks[0];
            mark.known = all.known = true;
            if (placement == Placement::Already) continue;
            ++mark.differ;
            ++all.differ;
            if (placement == Placement::Replaces) {
                ++model.take;
                if (!entry.deck.cards.empty()) ++model.takeReplaces;
            }
            if (!problem.empty()) {
                ++model.unsendable;
                continue;
            }
            model.send.push_back({entry.championId, entry.slot, entry.deck});
            if (placement == Placement::Replaces) ++model.sendReplaces;
        }
        for (const auto& [championId, account] : model.accounts) {
            for (const AccountDeck& held : account.decks) {
                if (held.deck.cards.empty()) continue;
                const SlotChange clear{championId, held.slot, {}};
                model.clearAccount.push_back(clear);
                if (model.IndexOf(championId, held.slot) >= 0) continue;
                model.clearUnstored.push_back(clear);
                ++model.take;
            }
        }
        return model;
    }

    // The engine says when its side changed; champion and card names arrive
    // from the game without a word, so the model is also read again now and
    // then.
    const Model& CurrentModel() {
        constexpr double kRereadSeconds = 0.5;
        if (g_model.revision != LoadoutImport::Revision() || ImGui::GetTime() - g_model.builtAt > kRereadSeconds) g_model = BuildModel();
        return g_model;
    }

    void ShowSlots() {
        g_editing = false;
        g_saving = false;
        g_replacing.reset();
    }

    // Puts a loadout into the editor, for the open slot.
    void Draft(const Entry& entry) {
        g_draft = entry;
        g_draft.championId = g_champion;
        g_draft.slot = g_open.slot;
        g_name[entry.deck.name.copy(g_name, sizeof(g_name) - 1)] = '\0';
    }

    void PickChampion(const int championId) {
        if (championId != g_champion) ShowSlots();
        g_champion = championId;
    }

    std::string Folded(const std::string& text) {
        std::string folded;
        for (const unsigned char c : text)
            if (std::isalnum(c)) folded += static_cast<char>(std::tolower(c));
        return folded;
    }

    std::string Trimmed(const char* text) {
        const std::string value = text;
        const auto first = value.find_first_not_of(" \t");
        if (first == std::string::npos) return {};
        return value.substr(first, value.find_last_not_of(" \t") - first + 1);
    }

    std::string PlayerLabel(const std::string& name, const std::uint64_t playerId) {
        return StreamerMode::PlayerName(name.empty() ? "Player " + std::to_string(playerId & 0xFFFFFFFFu) : name);
    }

    std::string Counted(const std::size_t count, const char* one, const char* many) {
        return std::to_string(count) + " " + (count == 1 ? one : many);
    }

    std::string DeckName(const Deck& deck) {
        return deck.name.empty() ? std::string("Unnamed") : deck.name;
    }

    std::string SlotNumber(const int slot) {
        return std::to_string(slot + 1);
    }

    // Opens a slot in the editor with its loadout, or with a new one when it
    // is empty.
    void OpenSlot(const Model& model, const Place place) {
        ShowSlots();
        g_editing = true;
        g_open = place;
        const Deck* held = model.DeckIn(place);
        if (held && place.side == Side::Stored) return Draft(model.entries[static_cast<std::size_t>(model.IndexOf(g_champion, place.slot))]);
        if (held) return Draft({.deck = *held});
        const auto taken = [&](const std::string& name) {
            for (int slot = 0; slot < kSlots; ++slot)
                if (const Deck* deck = model.DeckIn({place.side, slot}); deck && deck->name == name) return true;
            return false;
        };
        const std::string base = GameData::ChampionName(g_champion) + " loadout";
        Entry fresh;
        fresh.deck.name = base;
        for (int number = 2; taken(fresh.deck.name); ++number)
            fresh.deck.name = base + " " + std::to_string(number);
        Draft(fresh);
    }

    // Whether a copy into the slot would lose a loadout.
    bool Replaces(const Model& model, const Place from, const Place to) {
        const Deck* there = model.DeckIn(to);
        return from.side != to.side && there && !there->cards.empty();
    }

    // Copies a loadout to the other side, or moves it within its own, where
    // the loadout in its new slot takes its old one.
    void Transfer(const Model& model, const Place from, const Place to) {
        const Deck* deck = model.DeckIn(from);
        if (!deck) return;
        if (from.side != to.side) {
            if (to.side == Side::Stored) return LoadoutImport::Take(g_champion, from.slot, to.slot);
            return LoadoutImport::ChangeAccount({{g_champion, to.slot, *deck}});
        }
        if (from.side == Side::Stored) return LoadoutImport::Move(g_champion, from.slot, to.slot);
        const Deck* other = model.DeckIn(to);
        LoadoutImport::ChangeAccount({{g_champion, to.slot, *deck}, {g_champion, from.slot, other ? std::optional(*other) : std::nullopt}});
    }

    // Transfer, but asks first where a loadout would be lost.
    void AskTransfer(const Model& model, const Place from, const Place to) {
        g_replacing.reset();
        if (Replaces(model, from, to))
            g_replacing = Route{from, to};
        else
            Transfer(model, from, to);
    }

    // The height the page has above the dock, as the menu lays it out.
    float PageHeight() {
        const float spacer = Metrics::PageBottomSpacing + ImGui::GetStyle().ItemSpacing.y * 2.0f + 4.0f;
        return (std::max)(ImGui::GetContentRegionAvail().y - spacer, ImGui::GetFontSize() * 24.0f);
    }

    // A scrolling list of a fixed height inside a card, leaving room under it.
    bool BeginList(const char* id, const float height) {
        UiWidgets::PrepareSmoothScroll(id);
        const bool open = ImGui::BeginChild(id, ImVec2(ImGui::GetContentRegionAvail().x, (std::max)(height, 1.0f)), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        UiWidgets::FinishSmoothScroll();
        return open;
    }

    void EndList(const ImU32 background = Palette::BoxBg) {
        UiWidgets::ScrollAffordance(0.0f, background);
        ImGui::EndChild();
    }

    // A clickable row's fill is this much wider than the row on both sides,
    // which a scrolling list would cut off.
    constexpr float kRowFill = 6.0f;

    // A button says for a moment what its click did, in place of its label.
    ImGuiID g_flashId = 0;
    std::string g_flashText;
    double g_flashUntil = 0.0;

    void Flash(const ImGuiID id, std::string text) {
        g_flashId = id;
        g_flashText = std::move(text);
        g_flashUntil = ImGui::GetTime() + 1.6;
    }

    std::string Flashed(const ImGuiID id, const char* label) {
        return g_flashId == id && ImGui::GetTime() < g_flashUntil ? g_flashText : std::string(label);
    }

    // Whether the pointer is on an area of the current window. While the
    // button is held, only the area the press began on counts, so a button
    // that shows under the pointer stays there to take its click.
    bool PointerOn(const ImVec2 at, const ImVec2 end) {
        if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) || !ImGui::IsMouseHoveringRect(at, end)) return false;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) return true;
        const ImVec2 pressed = ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left];
        return pressed.x >= at.x && pressed.x < end.x && pressed.y >= at.y && pressed.y < end.y;
    }

    // A tooltip waits a moment where what it explains already shows its text.
    ImGuiID g_lingerId = 0;
    int g_lingerFrame = 0;
    double g_lingerSince = 0.0;

    bool Lingered(const ImGuiID id) {
        const int frame = ImGui::GetFrameCount();
        if (g_lingerId != id || frame - g_lingerFrame > 1) {
            g_lingerId = id;
            g_lingerSince = ImGui::GetTime();
        }
        g_lingerFrame = frame;
        return ImGui::GetTime() - g_lingerSince >= 0.35;
    }

    struct WrapStyle {
        ImU32 color = Palette::TextMuted;
        // The colour of a card text's scaling values.
        ImU32 valueColor = Palette::Text;
        bool strong = false;
        float scale = 1.0f;
        bool centered = false;
    };

    // Draws text wrapped to the width; the last line that fits above maxY
    // ends in an ellipsis when text is left. Without a draw list it only
    // measures. Returns the y under the last line.
    float Wrapped(ImDrawList* draw, const float left, const float width, float y, const float maxY, const std::string& text, const std::vector<std::pair<std::size_t, std::size_t>>& values, const WrapStyle& style) {
        ImFont* font = style.strong ? OverlayMenuTheme::StrongFont() : ImGui::GetFont();
        const float size = ImGui::GetFontSize() * style.scale;
        const float lineHeight = std::round(size * 1.22f);
        const float dots = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "...").x;
        const char* const begin = text.c_str();
        const char* const textEnd = begin + text.size();
        const char* cursor = begin;
        while (cursor < textEnd && y + size <= maxY) {
            const bool lastLine = y + lineHeight + size > maxY;
            const char* lineEnd = font->CalcWordWrapPosition(size, cursor, textEnd, width);
            const bool cut = lastLine && lineEnd < textEnd;
            if (cut) lineEnd = font->CalcWordWrapPosition(size, cursor, textEnd, width - dots);
            if (lineEnd == cursor) ++lineEnd;
            const char* trimmed = lineEnd;
            while (trimmed > cursor && (trimmed[-1] == ' ' || trimmed[-1] == '\n'))
                --trimmed;
            if (draw) {
                const float lineWidth = font->CalcTextSizeA(size, FLT_MAX, 0.0f, cursor, trimmed).x + (cut ? dots : 0.0f);
                float x = style.centered ? left + (width - lineWidth) * 0.5f : left;
                for (const char* piece = cursor; piece < trimmed;) {
                    const auto offset = static_cast<std::size_t>(piece - begin);
                    const char* pieceEnd = trimmed;
                    bool isValue = false;
                    for (const auto& [first, last] : values) {
                        if (offset >= last) continue;
                        isValue = offset >= first;
                        pieceEnd = (std::min)(trimmed, begin + (isValue ? last : first));
                        break;
                    }
                    draw->AddText(font, size, ImVec2(std::round(x), y), ImGui::GetColorU32(isValue ? style.valueColor : style.color), piece, pieceEnd);
                    x += font->CalcTextSizeA(size, FLT_MAX, 0.0f, piece, pieceEnd).x;
                    piece = pieceEnd;
                }
                if (cut) draw->AddText(font, size, ImVec2(std::round(x), y), ImGui::GetColorU32(style.color), "...");
            }
            y += lineHeight;
            cursor = lineEnd;
            while (cursor < textEnd && (*cursor == ' ' || *cursor == '\n'))
                ++cursor;
        }
        return y;
    }

    // One line cut to the width; under the pointer it shows whole when cut.
    void Sentence(const ImVec2 at, const float width, const std::string& text, const ImU32 color, const float scale = 1.0f) {
        Draw::TextAt(at, width, text, color, false, scale);
        if (Draw::TextWidth(text, false, scale) > width) Draw::Tooltip(at, ImVec2(width, ImGui::GetTextLineHeight()), text);
    }

    std::string CardName(const GameData::Card& info, const std::uint32_t itemId) {
        return info.name.empty() ? "Card " + std::to_string(itemId) : info.name;
    }

    // A card's name, ability and what it does at the level, beside the
    // pointer. The note says why the card cannot be picked.
    void CardTooltip(const int itemId, const int level, const char* note = nullptr) {
        const GameData::Card info = GameData::CardInfo(itemId);
        if (info.name.empty()) return;
        const CardText::Text text = CardText::At(info.description, level);
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        const float width = std::round(font * 17.0f);
        UiWidgets::BeginTooltip();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const std::string levelText = "Level " + std::to_string(level);
        Draw::TextAt(at, width - Draw::TextWidth(levelText, false, 0.86f) - font * 0.8f, info.name, Palette::Text, true);
        Draw::RightText(at.x + width, at.y + font * 0.1f, levelText, Palette::TextMuted, false, 0.86f);
        float y = at.y + std::round(line * 1.15f);
        if (!text.ability.empty()) {
            Draw::TextAt(ImVec2(at.x, y), width, text.ability, Palette::TextMuted, false, 0.86f);
            y += line;
        }
        y = Wrapped(draw, at.x, width, y + std::round(font * 0.25f), FLT_MAX, text.text, text.values, {Palette::TextMuted, Palette::AccentBright});
        if (!text.perLevel.empty()) {
            y += std::round(font * 0.2f);
            Draw::TextAt(ImVec2(at.x, y), width, text.perLevel + " per level", Palette::TextFaint, false, 0.86f);
            y += line;
        }
        if (note) y = Wrapped(draw, at.x, width, y + std::round(font * 0.2f), FLT_MAX, note, {}, {Palette::Warning, Palette::Warning, false, 0.86f});
        ImGui::Dummy(ImVec2(width, y - at.y));
        UiWidgets::EndTooltip();
    }

    // A card's art filling the area, its longer side cropped.
    void DrawArt(const int itemId, const int championId, const ImVec2 at, const ImVec2 end, const ImDrawFlags corners, const float rounding = Metrics::ControlRounding) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const CardArt::Art art = CardArt::Get(itemId, championId);
        if (art.texture == ImTextureID_Invalid) {
            draw->AddRectFilled(at, end, ImGui::GetColorU32(Palette::Raised), rounding, corners);
            return;
        }
        const float areaAspect = (end.x - at.x) / (std::max)(end.y - at.y, 1.0f);
        ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
        if (art.aspect > areaAspect) {
            const float keep = areaAspect / art.aspect;
            uv0.x = (1.0f - keep) * 0.5f;
            uv1.x = 1.0f - uv0.x;
        } else {
            const float keep = art.aspect / areaAspect;
            uv0.y = (1.0f - keep) * 0.5f;
            uv1.y = 1.0f - uv0.y;
        }
        draw->AddImageRounded(art.texture, at, end, uv0, uv1, ImGui::GetColorU32(IM_COL32_WHITE), rounding, corners);
    }

    float StripTile(const float height) {
        return std::round(height * 1.55f);
    }

    float StripGap(const float height) {
        return (std::max)(2.0f, std::round(height * 0.16f));
    }

    float StripWidth(const float height) {
        return static_cast<float>(kDeckCards) * (StripTile(height) + StripGap(height)) - StripGap(height);
    }

    // A deck's cards as a row of small art, each with its level and naming
    // itself under the pointer.
    void CardStrip(const Deck& deck, const int championId, const ImVec2 at, const float height) {
        const float width = StripTile(height), gap = StripGap(height);
        const float size = std::round(ImGui::GetFontSize() * 0.68f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        float x = at.x;
        for (std::size_t index = 0; index < deck.cards.size() && index < static_cast<std::size_t>(kDeckCards); ++index) {
            const LoadoutImport::Card& card = deck.cards[index];
            const ImVec2 end(x + width, at.y + height);
            DrawArt(static_cast<int>(card.itemId), championId, ImVec2(x, at.y), end, ImDrawFlags_RoundCornersAll, 3.0f);
            const std::string level = std::to_string(card.count);
            const float levelWidth = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, level.c_str()).x;
            const ImVec2 badge(end.x - levelWidth - 5.0f, end.y - size - 1.0f);
            draw->AddRectFilled(badge, end, ImGui::GetColorU32(Palette::WindowBg, 0.85f), 3.0f, ImDrawFlags_RoundCornersTopLeft | ImDrawFlags_RoundCornersBottomRight);
            draw->AddText(ImGui::GetFont(), size, ImVec2(badge.x + 3.0f, badge.y), ImGui::GetColorU32(Palette::Text), level.c_str());
            if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(x, at.y), end)) CardTooltip(static_cast<int>(card.itemId), static_cast<int>(card.count));
            x += width + gap;
        }
    }

    struct Said {
        std::string text;
        ImU32 color = Palette::TextMuted;
    };

    // A loadout's name and cards beside the pointer, under a title: where a
    // row is too narrow to show the cards, and while one is dragged.
    void DeckTooltip(const Said& title, const Deck& deck, const int championId) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        const float stripHeight = std::round(font * 1.4f);
        const float width = (std::max)(StripWidth(stripHeight), std::round(font * 12.0f));
        UiWidgets::BeginTooltip();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        Draw::TextAt(at, width, title.text, title.color, false, 0.86f);
        Draw::TextAt(ImVec2(at.x, at.y + line), width, DeckName(deck), Palette::Text, true);
        const float stripTop = at.y + std::round(line * 2.35f);
        CardStrip(deck, championId, ImVec2(at.x, stripTop), stripHeight);
        ImGui::Dummy(ImVec2(width, stripTop + stripHeight - at.y));
        UiWidgets::EndTooltip();
    }

    void Plus(const ImVec2 center, const float arm, const ImU32 color) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddLine(ImVec2(center.x - arm, center.y), ImVec2(center.x + arm + 1.0f, center.y), ImGui::GetColorU32(color), 1.6f);
        draw->AddLine(ImVec2(center.x, center.y - arm), ImVec2(center.x, center.y + arm + 1.0f), ImGui::GetColorU32(color), 1.6f);
    }

    void Check(const ImVec2 center, const float arm, const ImU32 color) {
        const ImVec2 points[] = {{center.x - arm, center.y}, {center.x - arm * 0.3f, center.y + arm * 0.7f}, {center.x + arm, center.y - arm * 0.7f}};
        ImGui::GetWindowDrawList()->AddPolyline(points, 3, ImGui::GetColorU32(color), ImDrawFlags_None, 1.8f);
    }

    // A side has the same mark and colour wherever it shows: the page's own
    // two cards for what is stored, a person for the account.
    void SideGlyph(const Side side, const ImVec2 center, const float size) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (side == Side::Stored) return LoadoutImportUi::DrawGlyph(draw, center, size, ImGui::GetColorU32(Palette::Hue::Teal));
        const ImU32 color = ImGui::GetColorU32(Palette::Hue::Violet);
        draw->AddCircle(ImVec2(center.x, center.y - size * 0.38f), size * 0.38f, color, 0, 2.0f);
        constexpr float Pi = std::numbers::pi_v<float>;
        draw->PathArcTo(ImVec2(center.x, center.y + size * 0.82f), size * 0.66f, Pi, Pi * 2.0f);
        draw->PathStroke(color, ImDrawFlags_Closed, 2.0f);
    }

    // The glyph and name of a side, and whose account it is. A problem with
    // the account stands in place of the player's name.
    void SideTitle(const Model& model, const Side side, const ImVec2 at, const float width) {
        const float font = ImGui::GetFontSize(), frame = ImGui::GetFrameHeight();
        const float textY = at.y + (frame - ImGui::GetTextLineHeight()) * 0.5f;
        SideGlyph(side, ImVec2(at.x + font * 0.55f, at.y + frame * 0.5f), std::round(font * 0.55f));
        const float titleX = at.x + std::round(font * 1.7f);
        std::string title = side == Side::Stored ? "Stored in Wolper" : "This account";
        if (Draw::TextWidth(title, true) > at.x + width - titleX) title = side == Side::Stored ? "Stored" : "Account";
        Draw::TextAt(ImVec2(titleX, textY), at.x + width - titleX, title, Palette::Text, true);
        if (side == Side::Stored) return;
        const float noteX = titleX + Draw::TextWidth(title, true) + std::round(font * 0.7f);
        const float noteY = textY + std::round(font * 0.1f);
        if (!model.accountProblem.empty())
            Sentence(ImVec2(noteX, noteY), at.x + width - noteX, model.accountProblem, Palette::Danger, 0.86f);
        else if (model.AccountKnown() && !StreamerMode::Hides(model.accountName, true))
            Draw::TextAt(ImVec2(noteX, noteY), at.x + width - noteX, model.accountName, Palette::TextMuted, false, 0.86f);
    }

    // A button that ends at `right`, which moves to where the next one ends.
    bool ButtonBefore(float& right, const float y, const char* label, const UiWidgets::ButtonKind kind = UiWidgets::ButtonKind::Secondary) {
        const float width = UiWidgets::ButtonWidth(label, kind);
        ImGui::SetCursorScreenPos(ImVec2(right - width, y));
        right -= width + ImGui::GetStyle().ItemSpacing.x;
        return UiWidgets::Button(label, ImVec2(width, ImGui::GetFrameHeight()), kind);
    }

    // A square button with an arrow pointing the way a loadout is copied:
    // right into the account, left into Wolper.
    bool ArrowButton(const char* id, const ImVec2 at, const float size, const bool right, const bool enabled) {
        ImGui::SetCursorScreenPos(at);
        ImGui::BeginDisabled(!enabled);
        const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
        ImGui::EndDisabled();
        const bool hovered = enabled && ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float alpha = enabled ? 1.0f : 0.4f;
        draw->AddRectFilled(at, ImVec2(at.x + size, at.y + size), ImGui::GetColorU32(hovered ? Palette::FillHover : Palette::Fill, alpha), Metrics::ControlRounding);
        const ImU32 ink = ImGui::GetColorU32(Palette::Text, alpha);
        const ImVec2 center(std::round(at.x + size * 0.5f), std::round(at.y + size * 0.5f));
        const float arm = std::round(size * 0.22f), direction = right ? 1.0f : -1.0f;
        draw->AddLine(ImVec2(center.x - direction * arm, center.y), ImVec2(center.x + direction * arm, center.y), ink, 1.8f);
        const ImVec2 head[] = {{center.x + direction * arm * 0.2f, center.y - arm * 0.8f}, {center.x + direction * arm, center.y}, {center.x + direction * arm * 0.2f, center.y + arm * 0.8f}};
        draw->AddPolyline(head, 3, ink, ImDrawFlags_None, 1.8f);
        return clicked && enabled;
    }

    // Four tiles, for all champions together.
    void AllGlyph(const ImVec2 at, const float size) {
        const float tile = std::round(size * 0.36f), gap = std::round(size * 0.12f);
        const ImVec2 first(std::round(at.x + (size - tile * 2.0f - gap) * 0.5f), std::round(at.y + (size - tile * 2.0f - gap) * 0.5f));
        for (int index = 0; index < 4; ++index) {
            const ImVec2 corner(first.x + static_cast<float>(index % 2) * (tile + gap), first.y + static_cast<float>(index / 2) * (tile + gap));
            ImGui::GetWindowDrawList()->AddRectFilled(corner, ImVec2(corner.x + tile, corner.y + tile), ImGui::GetColorU32(Palette::IconIdle), 2.0f);
        }
    }

    // A row of the champion list, with a mark for how its stored loadouts
    // stand in the account. Champion 0 is all of them.
    void ChampionRow(const Model& model, const int id, const std::string& name, const ImVec2 at, const ImVec2 size) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        const float portrait = std::round(font * 1.7f), inset = std::round(font * 0.5f);
        const auto mark = model.marks.find(id);
        const bool marked = mark != model.marks.end() && mark->second.known;
        const std::size_t differ = marked ? mark->second.differ : 0;
        const std::string differs = differ ? std::to_string(differ) + " differ" : std::string();
        const float markArea = !marked ? inset : inset * 2.0f + (differ ? Draw::TextWidth(differs, false, 0.86f) : std::round(font * 0.8f));
        const bool selected = id == g_champion;
        Draw::BeginClickRow(at, size.x, size.y, selected);
        const ImVec2 portraitAt(at.x + inset, at.y + (size.y - portrait) * 0.5f);
        if (id)
            Draw::Portrait(id, portraitAt, portrait);
        else
            AllGlyph(portraitAt, portrait);
        const float textX = at.x + inset + portrait + std::round(font * 0.6f);
        Draw::TextAt(ImVec2(textX, at.y + (size.y - line) * 0.5f), size.x - (textX - at.x) - markArea, name, selected ? Palette::Text : Palette::TextMuted, selected);
        ImGui::PushID(id);
        if (Draw::EndClickRow("##champion", at, size.x, size.y)) PickChampion(id);
        ImGui::PopID();

        if (!marked) return;
        const float markRight = at.x + size.x - inset;
        if (differ)
            Draw::RightText(markRight, at.y + (size.y - line * 0.86f) * 0.5f, differs, Palette::Warning, false, 0.86f);
        else
            Check(ImVec2(markRight - font * 0.4f, at.y + size.y * 0.5f), std::round(font * 0.3f), Palette::Success);
        Draw::Tooltip(ImVec2(at.x + size.x - markArea, at.y), ImVec2(markArea, size.y), differ ? Counted(differ, "stored loadout differs", "stored loadouts differ") + " from this account." : "Every stored loadout is in this account.");
    }

    void Champions(const Model& model, const ImVec2 size) {
        if (!UiWidgets::BeginCard("loadoutChampions", size, 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            UiWidgets::EndCard();
            return;
        }
        const float font = ImGui::GetFontSize();
        const float cardBottom = ImGui::GetWindowPos().y + size.y - ImGui::GetStyle().WindowPadding.y;
        UiWidgets::SearchField("##championFilter", "Find a champion", g_filter, sizeof(g_filter));
        ImGui::Dummy(ImVec2(0.0f, std::round(font * 0.2f)));
        const ImVec2 rowSize(ImGui::GetContentRegionAvail().x - std::round(font * 0.7f) - kRowFill, std::round(font * 2.35f));
        const ImVec2 allAt = ImGui::GetCursorScreenPos();
        ChampionRow(model, 0, "All champions", ImVec2(allAt.x + kRowFill, allAt.y), rowSize);
        const float dividerY = allAt.y + rowSize.y + std::round(font * 0.35f);
        Draw::Hairline(ImVec2(allAt.x + kRowFill, dividerY), rowSize.x);
        ImGui::SetCursorScreenPos(ImVec2(allAt.x, dividerY + std::round(font * 0.35f)));
        const float listHeight = cardBottom - ImGui::GetCursorScreenPos().y;

        const std::string filter = Folded(g_filter);
        std::vector<const std::pair<int, std::string>*> shown;
        for (const auto& champion : model.champions)
            if (filter.empty() || Folded(champion.second).find(filter) != std::string::npos) shown.push_back(&champion);
        if (BeginList("championList", listHeight)) {
            if (model.champions.empty()) {
                Draw::EmptyState("Loading champions", "They show once the game's menus have loaded.", true);
            } else if (shown.empty()) {
                Draw::EmptyState("No champion matches", "Check the spelling.");
            } else {
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                for (std::size_t index = 0; index < shown.size(); ++index) {
                    const ImVec2 at(origin.x + kRowFill, origin.y + static_cast<float>(index) * rowSize.y);
                    if (ImGui::IsRectVisible(at, ImVec2(at.x + rowSize.x, at.y + rowSize.y))) ChampionRow(model, shown[index]->first, shown[index]->second, at, rowSize);
                }
                ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + static_cast<float>(shown.size()) * rowSize.y));
                ImGui::Dummy(ImVec2(rowSize.x, std::round(font * 0.4f)));
            }
        }
        EndList();
        UiWidgets::EndCard();
    }

    // A row for all champions together: what it does, to how many loadouts,
    // and its button. One that can't be undone has a `warning` for its button,
    // which is then held instead of clicked.
    struct BulkAction {
        const char* label = nullptr;
        std::string detail;
        const char* button = nullptr;
        bool enabled = true;
        std::string warning;
        const char* help = nullptr;
    };

    // Returns true when the action is to run.
    bool BulkRow(const BulkAction& action) {
        const ImGuiID id = ImGui::GetID(action.label);
        const float width = UiWidgets::ButtonWidth(action.button);
        UiWidgets::BeginRow(action.label, action.help, width, 0.0f, 0, action.detail.c_str());
        ImGui::PushID(action.label);
        ImGui::BeginDisabled(!action.enabled);
        const bool run = action.warning.empty() ? UiWidgets::Button((Flashed(id, action.button) + "###run").c_str(), ImVec2(width, 0.0f)) : UiWidgets::HoldButton(action.button, kHoldAllSeconds, action.warning.c_str());
        ImGui::EndDisabled();
        ImGui::PopID();
        UiWidgets::EndRow();
        return run;
    }

    // The head of a side's list: its title, and how many loadouts it has.
    void BulkHeader(const Model& model, const Side side, const std::string& count) {
        UiWidgets::BeginBlock();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x, frame = ImGui::GetFrameHeight();
        const float countWidth = Draw::TextWidth(count);
        SideTitle(model, side, at, width - countWidth - ImGui::GetFontSize());
        Draw::RightText(at.x + width, at.y + (frame - ImGui::GetTextLineHeight()) * 0.5f, count, Palette::TextMuted);
        ImGui::Dummy(ImVec2(width, frame));
        UiWidgets::EndBlock();
    }

    // "8 into empty slots, 3 over another loadout"
    std::string CountedParts(const std::size_t all, const std::size_t replacing) {
        std::string text;
        if (all > replacing) text = std::to_string(all - replacing) + (all - replacing == 1 ? " into an empty slot" : " into empty slots");
        if (replacing) text += (text.empty() ? "" : ", ") + std::to_string(replacing) + (replacing == 1 ? " over another loadout" : " over other loadouts");
        return text;
    }

    void StoredActions(const Model& model) {
        UiWidgets::BeginSection();
        BulkHeader(model, Side::Stored, Counted(model.entries.size(), "loadout", "loadouts"));
        const bool known = model.AccountKnown();
        BulkAction store{"Store the account's loadouts", known ? CountedParts(model.take, model.takeReplaces) : "Log in to the game first.", "Store", model.take > 0};
        if (known && !model.take) store.detail = "Every loadout of this account is stored.";
        if (model.takeReplaces) store.warning = "Hold to store " + std::to_string(model.take) + ", " + std::to_string(model.takeReplaces) + " of them over a loadout stored in the same slot. This can't be undone.";
        if (BulkRow(store)) LoadoutImport::TakeAll();

        const ImGuiID copyId = ImGui::GetID("Share as a code");
        if (BulkRow({.label = "Share as a code", .button = "Copy code", .enabled = !model.entries.empty(), .help = "One line of text with every stored loadout, to keep or to send to a friend."})) {
            ImGui::SetClipboardText(LoadoutImport::ListCode().c_str());
            Flash(copyId, "Copied");
        }
        const ImGuiID pasteId = ImGui::GetID("Add from a code");
        if (BulkRow({.label = "Add from a code", .button = "Paste code", .help = "Adds the loadouts of a code you copied, each to its slot when that is free."})) {
            const char* clipboard = ImGui::GetClipboardText();
            const int added = LoadoutImport::AddCode(clipboard ? clipboard : "");
            Flash(pasteId, added < 0 ? "No code" : added == 0 ? "Nothing new" : "Added " + std::to_string(added));
        }
        if (BulkRow({.label = "Reset stored loadouts", .detail = "The account keeps its own.", .button = "Reset", .enabled = !model.entries.empty(), .warning = "Hold to remove all " + std::to_string(model.entries.size()) + " from Wolper. This can't be undone."})) LoadoutImport::Clear();
        UiWidgets::EndSection();
    }

    void AccountActions(const Model& model) {
        UiWidgets::BeginSection();
        const bool known = model.AccountKnown();
        BulkHeader(model, Side::Account, known ? Counted(model.clearAccount.size(), "loadout", "loadouts") : "");
        const std::size_t send = model.send.size(), clear = model.clearUnstored.size();
        const std::string replacing = model.sendReplaces ? ", " + std::to_string(model.sendReplaces) + " of them over another loadout" : "";
        const std::string left = model.unsendable ? " " + std::to_string(model.unsendable) + " can't be sent: unfinished, or this account does not own the champion." : "";

        BulkAction set{"Set account to stored", {}, "Set account", known && !model.entries.empty() && send + clear > 0};
        set.help = "Makes the account's loadouts the stored ones: sends every stored loadout to its slot and removes the ones that are not stored, for every champion.";
        if (!known)
            set.detail = "Log in to the game first.";
        else if (model.entries.empty())
            set.detail = "Nothing is stored yet.";
        else if (!set.enabled)
            set.detail = "It has the stored loadouts and no others." + left;
        else
            set.detail = "Sends " + std::to_string(send) + ", removes " + std::to_string(clear) + " not stored." + left;
        set.warning = "Hold to ";
        if (send) set.warning += "send " + std::to_string(send) + replacing;
        if (clear) set.warning += (send ? ", and remove " : "remove ") + Counted(clear, "loadout", "loadouts") + " that " + (clear == 1 ? "is" : "are") + " not stored";
        set.warning += clear || model.sendReplaces ? ". This can't be undone." : ".";
        if (BulkRow(set)) {
            std::vector<SlotChange> changes = model.send;
            changes.insert(changes.end(), model.clearUnstored.begin(), model.clearUnstored.end());
            LoadoutImport::ChangeAccount(changes);
        }

        BulkAction add{"Send stored loadouts", known ? CountedParts(send, model.sendReplaces) : "Log in to the game first.", "Send", send > 0};
        add.help = "Sends what the account lacks and leaves its other loadouts alone.";
        if (known && !send) add.detail = model.entries.empty() ? "Nothing is stored yet." : "Nothing is left to send.";
        if (model.sendReplaces) add.warning = "Hold to send " + std::to_string(send) + replacing + ". This can't be undone.";
        if (BulkRow(add)) LoadoutImport::ChangeAccount(model.send);

        if (BulkRow({.label = "Remove the account's loadouts", .detail = "Stored ones stay in Wolper.", .button = "Remove all", .enabled = !model.clearAccount.empty(), .warning = "Hold to remove all " + std::to_string(model.clearAccount.size()) + " from this account. This can't be undone."})) LoadoutImport::ChangeAccount(model.clearAccount);
        UiWidgets::EndSection();
    }

    // Everything that concerns all champions together, by the side it
    // changes.
    void AllChampions(const Model& model, const float height) {
        BeginList("allChampions", height);
        UiWidgets::BeginColumns("sides", 2, ImGui::GetFontSize() * 26.0f);
        StoredActions(model);
        UiWidgets::NextColumn();
        AccountActions(model);
        UiWidgets::EndColumns();
        UiWidgets::ScrollAffordance();
        ImGui::EndChild();
    }

    const char* RemoveHelp(const Side side) {
        return side == Side::Stored ? "Hold to remove it from Wolper" : "Hold to remove it from this account. This can't be undone.";
    }

    void RemoveLoadout(const Model& model, const Place place) {
        if (place.side == Side::Account) return LoadoutImport::ChangeAccount({{g_champion, place.slot, {}}});
        const Entry& entry = model.entries[static_cast<std::size_t>(model.IndexOf(g_champion, place.slot))];
        LoadoutImport::Remove(entry.playerId, g_champion, entry.deck.loadoutId);
    }

    // A line in the import pop-up in place of a list.
    void PopupNote(const std::string& text) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x, inset = kRowFill + std::round(ImGui::GetFontSize() * 0.3f);
        const float bottom = Wrapped(ImGui::GetWindowDrawList(), at.x + inset, width - inset * 2.0f, at.y, FLT_MAX, text, {}, {});
        ImGui::Dummy(ImVec2(width, bottom - at.y));
    }

    // A player's avatar: a plain tile until it is there, and their letter
    // where the game's files have no picture of it.
    void PlayerAvatar(const PlayerLookup::PlayerCard* card, const std::string& name, const ImVec2 at, const float size) {
        const PlayerAvatars::Avatar avatar = card ? PlayerAvatars::Get(card->avatarItemId) : PlayerAvatars::Avatar{};
        if (avatar.unavailable) return Draw::Monogram(name, at, size);
        const ImVec2 end(at.x + size, at.y + size);
        const float rounding = (std::min)(Metrics::ControlRounding, size * 0.25f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (avatar.texture == ImTextureID_Invalid)
            draw->AddRectFilled(at, end, ImGui::GetColorU32(Palette::Raised), rounding);
        else
            draw->AddImageRounded(avatar.texture, at, end, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), ImGui::GetColorU32(IM_COL32_WHITE), rounding);
    }

    // A list in the import pop-up, which grows with it up to a height the
    // list then scrolls in. Returns the index of the row clicked, or -1.
    template<typename DrawRow>
    int PopupList(const char* id, const std::size_t count, const float rowHeight, const float maxHeight, const DrawRow& drawRow) {
        int clicked = -1;
        const float height = rowHeight * static_cast<float>(count);
        if (BeginList(id, (std::min)(height, maxHeight))) {
            const float scrollBar = height > maxHeight ? std::round(ImGui::GetFontSize() * 0.7f) : 0.0f;
            const float width = ImGui::GetContentRegionAvail().x - kRowFill * 2.0f - scrollBar;
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            for (std::size_t index = 0; index < count; ++index) {
                const ImVec2 at(origin.x + kRowFill, origin.y + static_cast<float>(index) * rowHeight), end(at.x + width, at.y + rowHeight);
                ImGui::PushID(static_cast<int>(index));
                // The hover fill of rows in a card does not show on a pop-up.
                if (PointerOn(at, end)) ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x - kRowFill, at.y), ImVec2(end.x + kRowFill, end.y), ImGui::GetColorU32(Palette::FillHover), Metrics::ControlRounding);
                if (ImGui::IsRectVisible(at, end)) drawRow(index, at, width);
                if (Draw::EndClickRow("##row", at, width, rowHeight)) clicked = static_cast<int>(index);
                ImGui::PopID();
            }
        }
        EndList(Palette::Popup);
        return clicked;
    }

    // The import pop-up's first page: a field to find a player by, and the
    // players found under it.
    void FindPlayer(const float maxListHeight) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
        const float buttonWidth = UiWidgets::ButtonWidth("Find");
        if (std::exchange(g_focusQuery, false)) ImGui::SetKeyboardFocusHere();
        const bool entered = UiWidgets::TextField("##player", "Player name or id", g_query, sizeof(g_query), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll, ImGui::GetContentRegionAvail().x - buttonWidth - gap);
        ImGui::SameLine(0.0f, gap);
        const bool clicked = UiWidgets::Button("Find", ImVec2(buttonWidth, ImGui::GetFrameHeight()));
        const std::string query = Trimmed(g_query);
        if ((entered || clicked) && !query.empty()) {
            // A number opens that player id straight away; a name is searched for.
            g_playerPicked = std::all_of(query.begin(), query.end(), [](const unsigned char c) { return std::isdigit(c) != 0; });
            if (g_playerPicked)
                PlayerLookup::OpenPlayer(std::strtoull(query.c_str(), nullptr, 10));
            else
                PlayerLookup::Search(query);
        }

        std::vector<PlayerLookup::SearchResult> results;
        const State state = PlayerLookup::CurrentSearch(results);
        if (state == State::Idle) return;
        if (state == State::Loading) return PopupNote("Searching\xE2\x80\xA6");
        if (state == State::Failed) return PopupNote("The search got no answer. Try again in a moment.");
        if (results.empty()) return PopupNote("No players found. Try the exact name shown in game, or their player id.");
        const float rowHeight = std::round(font * 2.5f), avatar = std::round(font * 1.8f);
        std::size_t shown = 0;
        const int picked = PopupList("players", results.size(), rowHeight, maxListHeight, [&](const std::size_t index, const ImVec2 at, const float width) {
            shown = index + 1;
            const PlayerLookup::PlayerCard* card = results[index].card.get();
            const std::string name = card ? StreamerMode::PlayerName(card->name) : std::string();
            PlayerAvatar(card, name, ImVec2(at.x, at.y + (rowHeight - avatar) * 0.5f), avatar);
            const float textX = at.x + avatar + std::round(font * 0.6f);
            Draw::TextAt(ImVec2(textX, at.y + (rowHeight - line) * 0.5f), at.x + width - textX - font * 6.0f, !card ? "Name not sent yet" : name.empty() ? "Private profile" : name, Palette::Text);
            if (!StreamerMode::Enabled()) Draw::RightText(at.x + width, at.y + (rowHeight - line * 0.86f) * 0.5f, std::to_string(results[index].playerId & 0xFFFFFFFFu), Palette::TextFaint, false, 0.86f);
        });
        // The search's answer has neither names nor avatars; the cards do.
        PlayerLookup::AskForCards(shown);
        if (picked < 0) return;
        PlayerLookup::OpenPlayer(results[static_cast<std::size_t>(picked)].playerId);
        g_playerPicked = true;
    }

    // The import pop-up's second page: the picked player's loadouts for the
    // champion. One that is clicked fills the editor.
    void PlayerLoadouts(const Model& model, const float maxListHeight) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const float pad = std::round(font * 0.6f);
        std::uint64_t playerId = 0;
        std::string playerName;
        std::vector<Deck> decks;
        const State state = PlayerLookup::PlayerDecks(g_champion, playerId, playerName, decks);
        const std::string player = PlayerLabel(playerName, playerId);
        for (std::size_t index = 0; index < decks.size(); ++index)
            if (decks[index].name.empty()) decks[index].name = "Loadout " + std::to_string(index + 1);
        const auto copyOf = [&](const Deck& deck, const int slot) { return Entry{.playerId = playerId, .playerName = playerName, .championId = g_champion, .deck = deck, .slot = slot}; };
        // The slot of the open side with the same cards, or -1.
        const auto slotOf = [&](const Deck& deck) {
            for (int slot = 0; slot < kSlots; ++slot)
                if (const Deck* held = model.DeckIn({g_open.side, slot}); held && LoadoutImport::SameCards(*held, deck)) return slot;
            return -1;
        };

        const ImVec2 head = ImGui::GetCursorScreenPos();
        float right = head.x + ImGui::GetContentRegionAvail().x;
        if (UiWidgets::Button("Back", ImVec2(UiWidgets::ButtonWidth("Back"), frame))) {
            g_playerPicked = false;
            g_focusQuery = true;
        }
        const float avatarX = ImGui::GetItemRectMax().x + pad;
        if (g_open.side == Side::Stored && !decks.empty()) {
            std::vector<const Deck*> missing;
            for (const Deck& deck : decks)
                if (slotOf(deck) < 0) missing.push_back(&deck);
            const bool room = model.FreeSlot(Side::Stored) >= 0;
            ImGui::BeginDisabled(missing.empty() || !room);
            if (ButtonBefore(right, head.y, "Store all")) {
                std::size_t next = 0;
                for (int slot = 0; slot < kSlots && next < missing.size(); ++slot)
                    if (!model.DeckIn({Side::Stored, slot})) LoadoutImport::Store(copyOf(*missing[next++], slot));
                ImGui::CloseCurrentPopup();
                ShowSlots();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) UiWidgets::Tooltip(missing.empty() ? "All of these are stored." : room ? "Stores each in the next empty slot." : "Every slot in Wolper has a loadout. Remove one first.");
        }
        PlayerAvatar(PlayerLookup::CardOf(playerId).get(), player, ImVec2(avatarX, head.y), frame);
        const float nameX = avatarX + frame + pad;
        Draw::TextAt(ImVec2(nameX, head.y + (frame - line) * 0.5f), right - nameX, player, Palette::Text, true);
        ImGui::SetCursorScreenPos(ImVec2(head.x, head.y + frame + ImGui::GetStyle().ItemSpacing.y));

        if (state == State::Loading) return PopupNote("Loading their loadouts\xE2\x80\xA6");
        if (state != State::Ready) return PopupNote("Their loadouts did not arrive. Check the player id, or try again in a moment.");
        if (decks.empty()) return PopupNote("No " + GameData::ChampionName(g_champion) + " loadouts.");
        const float rowHeight = std::round(font * 2.8f), stripHeight = std::round(font * 1.4f), stripWidth = StripWidth(stripHeight);
        const float heldWidth = Draw::TextWidth("In slot 9", false, 0.86f);
        const int picked = PopupList("loadouts", decks.size(), rowHeight, maxListHeight, [&](const std::size_t index, const ImVec2 at, const float width) {
            const Deck& deck = decks[index];
            const float stripX = at.x + width - heldWidth - pad - stripWidth;
            const bool showStrip = stripX - at.x >= font * 6.0f;
            Draw::TextAt(ImVec2(at.x, at.y + (rowHeight - line) * 0.5f), (showStrip ? stripX : at.x + width - heldWidth) - pad - at.x, deck.name, Palette::Text);
            if (showStrip)
                CardStrip(deck, g_champion, ImVec2(stripX, at.y + std::round((rowHeight - stripHeight) * 0.5f)), stripHeight);
            else if (PointerOn(at, ImVec2(at.x + width, at.y + rowHeight)))
                DeckTooltip({player + "'s loadout"}, deck, g_champion);
            if (const int held = slotOf(deck); held >= 0) Draw::RightText(at.x + width, at.y + (rowHeight - line * 0.86f) * 0.5f, "In slot " + SlotNumber(held), Palette::Success, false, 0.86f);
        });
        if (picked < 0) return;
        Draft(copyOf(decks[static_cast<std::size_t>(picked)], g_open.slot));
        ImGui::CloseCurrentPopup();
    }

    // The button that fills the editor with another player's loadout, and
    // the pop-up it opens at the top of the area under it.
    void ImportButton(const Model& model, const ImVec2 at, const float width, const ImVec2 areaMin, const ImVec2 areaMax, const bool escaped) {
        const float font = ImGui::GetFontSize();
        ImGui::SetCursorScreenPos(at);
        ImGui::BeginDisabled(g_saving);
        if (UiWidgets::Button("Import", ImVec2(width, ImGui::GetFrameHeight()))) {
            g_playerPicked = false;
            g_focusQuery = true;
            ImGui::OpenPopup(kImportPopup);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) UiWidgets::Tooltip("Copy a player's loadout into this one");

        const float padding = std::round(font * 0.8f);
        ImGui::SetNextWindowPos(ImVec2(std::round((areaMin.x + areaMax.x) * 0.5f), areaMin.y), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2((std::min)(std::round(font * 38.0f), areaMax.x - areaMin.x), 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
        const bool open = ImGui::BeginPopup(kImportPopup, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PopStyleVar();
        if (!open) return;
        if (escaped) {
            if (!g_playerPicked) ImGui::CloseCurrentPopup();
            g_focusQuery = std::exchange(g_playerPicked, false);
        }
        const float maxListHeight = areaMax.y - areaMin.y - padding * 2.0f - ImGui::GetFrameHeightWithSpacing();
        if (g_playerPicked)
            PlayerLoadouts(model, maxListHeight);
        else
            FindPlayer(maxListHeight);
        ImGui::EndPopup();
    }

    // Five segments that set a card's level. A click picks the segment under
    // the pointer, and while the button is held the level follows the pointer.
    // Returns the level picked, or 0.
    int LevelSlider(const char* id, const ImVec2 at, const float width, const float height, const int level) {
        const float font = ImGui::GetFontSize();
        const float gap = std::round(font * 0.22f);
        const float segment = (width - gap * (kCardLevels - 1)) / kCardLevels;
        ImGui::SetCursorScreenPos(at);
        ImGui::InvisibleButton(id, ImVec2(width, height));
        const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
        int pointed = 0;
        if (active || hovered) {
            pointed = std::clamp(static_cast<int>((ImGui::GetIO().MousePos.x - at.x + gap * 0.5f) / (segment + gap)) + 1, 1, kCardLevels);
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const float bar = (std::max)(4.0f, std::round(font * (active || hovered ? 0.4f : 0.3f)));
        const float top = std::round(at.y + (height - bar) * 0.5f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        for (int index = 0; index < kCardLevels; ++index) {
            const bool lit = index < level;
            // Hovering shows what a click would change.
            const bool changes = hovered && !active && (index < pointed) != lit;
            const float left = at.x + static_cast<float>(index) * (segment + gap);
            const ImU32 color = changes ? ImGui::GetColorU32(Palette::Accent, 0.45f) : ImGui::GetColorU32(lit ? Palette::Accent : Palette::Raised);
            draw->AddRectFilled(ImVec2(std::round(left), top), ImVec2(std::round(left + segment), top + bar), color, bar * 0.5f);
        }
        return active && pointed != level ? pointed : 0;
    }

    // The scale at which the name's longest word still fits the width.
    float NameScale(const std::string& name, const float width, const float scale) {
        float widest = 0.0f;
        for (std::size_t start = 0; start < name.size();) {
            const std::size_t end = (std::min)(name.find(' ', start), name.size());
            widest = (std::max)(widest, Draw::TextWidth(name.substr(start, end - start), true, scale));
            start = end + 1;
        }
        return widest > width ? scale * width / widest : scale;
    }

    // One card of the open loadout as the game shows it, with its text at
    // the card's level and a level control. The mouse wheel over the card
    // changes the level too.
    void EditorCard(Deck& deck, const int index, const int championId, const ImVec2 at, const float width, const float height, const float artAspect) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const float rounding = Metrics::ControlRounding + 2.0f;
        const ImVec2 end(at.x + width, at.y + height);
        if (index >= static_cast<int>(deck.cards.size())) {
            draw->AddRect(ImVec2(at.x + 0.5f, at.y + 0.5f), ImVec2(end.x - 0.5f, end.y - 0.5f), ImGui::GetColorU32(Palette::Border), rounding, 0, 1.0f);
            const float middle = at.y + height * 0.5f;
            Plus(ImVec2(at.x + width * 0.5f, middle - line * 0.9f), std::round(font * 0.4f), Palette::TextFaint);
            Wrapped(draw, at.x + font * 0.6f, width - font * 1.2f, middle, end.y, "Pick a card below", {}, {Palette::TextFaint, Palette::TextFaint, false, 0.9f, true});
            return;
        }
        LoadoutImport::Card& card = deck.cards[static_cast<std::size_t>(index)];
        const int level = static_cast<int>(card.count);
        const GameData::Card info = GameData::CardInfo(static_cast<int>(card.itemId));
        const CardText::Text text = CardText::At(info.description, level);
        const bool hovered = PointerOn(at, end);

        draw->AddRectFilled(at, end, ImGui::GetColorU32(Palette::Fill), rounding);
        const ImVec2 artEnd(end.x, at.y + std::round(width / artAspect));
        DrawArt(static_cast<int>(card.itemId), championId, at, artEnd, ImDrawFlags_RoundCornersTop, rounding);
        const float pad = std::round(font * 0.6f);
        const std::string name = CardName(info, card.itemId);
        const float sliderHeight = std::round(font * 1.3f);
        const float sliderY = end.y - pad - sliderHeight;
        float y = Wrapped(draw, at.x + pad, width - pad * 2.0f, artEnd.y + std::round(font * 0.55f), sliderY, name, {}, {Palette::Text, Palette::Text, true, NameScale(name, width - pad * 2.0f, 0.96f), true});
        Wrapped(draw, at.x + pad, width - pad * 2.0f, y + std::round(font * 0.2f), sliderY - std::round(font * 0.3f), text.text, text.values, {Palette::TextMuted, Palette::AccentBright, false, 0.86f, true});

        ImGui::PushID(index);
        const float numberWidth = std::round(font * 1.0f);
        int chosen = LevelSlider("##level", ImVec2(at.x + pad, sliderY), width - pad * 2.0f - numberWidth - std::round(font * 0.4f), sliderHeight, level);
        const bool sliding = ImGui::IsItemActive();
        bool overControl = ImGui::IsItemHovered();
        Draw::RightText(end.x - pad, sliderY + (sliderHeight - line) * 0.5f, std::to_string(level), Palette::Text, true);
        if (hovered && !sliding && ImGui::GetIO().MouseWheel != 0.0f) chosen = std::clamp(level + (ImGui::GetIO().MouseWheel > 0.0f ? 1 : -1), 1, kCardLevels);
        if (chosen > 0) card.count = static_cast<std::uint32_t>(chosen);
        if (hovered && !sliding) {
            // The button sits on the art, so it gets a dark backing to stay readable.
            const ImVec2 buttonAt(end.x - frame - std::round(font * 0.35f), at.y + std::round(font * 0.35f));
            draw->AddRectFilled(buttonAt, ImVec2(buttonAt.x + frame, buttonAt.y + frame), ImGui::GetColorU32(Palette::WindowBg, 0.85f), Metrics::ControlRounding);
            ImGui::SetCursorScreenPos(buttonAt);
            const bool removed = UiWidgets::IconButton("##takeOut", UiWidgets::Icon::Close, "Take the card out");
            overControl = overControl || ImGui::IsItemHovered();
            if (!overControl && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && Lingered(ImGui::GetID("##card"))) CardTooltip(static_cast<int>(card.itemId), level);
            if (removed) deck.cards.erase(deck.cards.begin() + index);
        }
        ImGui::PopID();
    }

    // The level a newly picked card starts at: the points left shared over
    // the empty slots, so filling every slot this way makes 15.
    std::uint32_t StartingLevel(const Deck& deck) {
        const int empty = kDeckCards - static_cast<int>(deck.cards.size());
        const int left = LoadoutImport::kDeckPoints - LoadoutImport::Points(deck);
        if (empty <= 0) return 1;
        return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(static_cast<float>(left) / static_cast<float>(empty))), 1, kCardLevels));
    }

    // One card of the champion's pool; a click puts it in the deck or takes
    // it out.
    void PoolTile(const int itemId, const int championId, Deck& deck, const ImVec2 tile, const ImVec2 size) {
        const float line = ImGui::GetTextLineHeight();
        const auto inDeck = std::find_if(deck.cards.begin(), deck.cards.end(), [&](const LoadoutImport::Card& card) { return card.itemId == static_cast<std::uint32_t>(itemId); });
        const bool picked = inDeck != deck.cards.end();
        const bool available = picked || deck.cards.size() < static_cast<std::size_t>(kDeckCards);
        ImGui::SetCursorScreenPos(tile);
        ImGui::PushID(itemId);
        const bool clicked = ImGui::InvisibleButton("##poolCard", size);
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();

        const ImVec2 tileEnd(tile.x + size.x, tile.y + size.y);
        const float artHeight = std::round(size.x / 1.75f);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        // A card that cannot be picked fades.
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (available ? 1.0f : 0.4f));
        draw->AddRectFilled(tile, tileEnd, ImGui::GetColorU32(hovered && available ? Palette::FillHover : Palette::Fill), Metrics::ControlRounding);
        DrawArt(itemId, championId, tile, ImVec2(tileEnd.x, tile.y + artHeight), ImDrawFlags_RoundCornersTop);
        Wrapped(draw, tile.x + 4.0f, size.x - 8.0f, tile.y + artHeight + std::round(line * 0.22f), tileEnd.y - 2.0f, GameData::CardInfo(itemId).name, {}, {picked ? Palette::Text : Palette::TextMuted, Palette::Text, picked, 0.8f, true});
        if (picked) draw->AddRect(ImVec2(tile.x + 1.0f, tile.y + 1.0f), ImVec2(tileEnd.x - 1.0f, tileEnd.y - 1.0f), ImGui::GetColorU32(Palette::Accent), Metrics::ControlRounding, 0, 2.0f);
        ImGui::PopStyleVar();

        if (hovered) {
            if (available) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            CardTooltip(itemId, picked ? static_cast<int>(inDeck->count) : 1, available ? nullptr : "Your loadout is full. Take a card out first.");
        }
        if (!clicked || !available) return;
        if (picked)
            deck.cards.erase(inDeck);
        else
            deck.cards.push_back({static_cast<std::uint32_t>(itemId), 0, StartingLevel(deck), 0});
    }

    // The champion's cards in the game editor's groups, side by side, two
    // cards to a row in each.
    void CardPool(const int championId, Deck& deck, const ImVec2 at, const ImVec2 size) {
        const std::vector<int> pool = GameData::ChampionCards(championId);
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        ImGui::SetCursorScreenPos(at);
        if (pool.empty()) {
            Wrapped(ImGui::GetWindowDrawList(), at.x, size.x, at.y, at.y + size.y, "The game has not shown this champion's cards yet. Open its page in the game once.", {}, {Palette::TextFaint, Palette::TextFaint, false, 0.86f});
            return;
        }
        const std::vector<CardGroups::Group> groups = CardGroups::Split(championId, pool);
        if (BeginList("cardPool", size.y)) {
            const float width = ImGui::GetContentRegionAvail().x - std::round(font * 0.9f);
            const float gap = std::round(font * 0.45f), groupGap = std::round(font * 1.1f);
            const int perRow = static_cast<int>((std::min<std::size_t>)(groups.size(), width >= font * 36.0f ? 4 : 2));
            const float groupWidth = std::floor((width - groupGap * static_cast<float>(perRow - 1)) / static_cast<float>(perRow));
            constexpr int kColumns = 2;
            const float tileWidth = std::floor((groupWidth - gap) / kColumns);
            const float tileHeight = std::round(tileWidth / 1.75f) + std::round(line * 1.45f);
            const float headerHeight = std::round(line * 1.4f);
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            float rowTop = origin.y;
            for (std::size_t first = 0; first < groups.size(); first += static_cast<std::size_t>(perRow)) {
                float rowHeight = 0.0f;
                for (std::size_t index = first; index < groups.size() && index < first + static_cast<std::size_t>(perRow); ++index) {
                    const CardGroups::Group& group = groups[index];
                    const float left = origin.x + static_cast<float>(index - first) * (groupWidth + groupGap);
                    float y = rowTop;
                    if (!group.name.empty()) {
                        Draw::TextAt(ImVec2(left, y), groupWidth, group.name, Palette::TextMuted, true, 0.86f);
                        y += headerHeight;
                    }
                    ImGui::PushID(static_cast<int>(index));
                    for (std::size_t card = 0; card < group.cards.size(); ++card) {
                        const int column = static_cast<int>(card) % kColumns, row = static_cast<int>(card) / kColumns;
                        const ImVec2 tile(left + column * (tileWidth + gap), y + row * (tileHeight + gap));
                        PoolTile(group.cards[card], championId, deck, tile, ImVec2(tileWidth, tileHeight));
                    }
                    ImGui::PopID();
                    const int rows = (static_cast<int>(group.cards.size()) + kColumns - 1) / kColumns;
                    rowHeight = (std::max)(rowHeight, y - rowTop + rows * (tileHeight + gap));
                }
                rowTop += rowHeight + std::round(font * 0.5f);
            }
            ImGui::SetCursorScreenPos(ImVec2(origin.x, rowTop));
            ImGui::Dummy(ImVec2(width, 0.0f));
        }
        EndList();
    }

    // Whether a loadout with these cards can be sent yet, apart from what
    // the account says.
    bool Unfinished(const Deck& deck) {
        return deck.cards.size() < static_cast<std::size_t>(kDeckCards) || LoadoutImport::Points(deck) != LoadoutImport::kDeckPoints;
    }

    // The foot of the editor: whether the loadout is saved, and the button
    // that saves it to the side it was opened on.
    void SaveBar(const Model& model, const Deck* held, const ImVec2 at, const float width) {
        const bool stored = g_open.side == Side::Stored;
        const Deck& deck = g_draft.deck;
        const std::string problem = LoadoutImport::Problem(deck, g_champion);
        const bool unfinished = Unfinished(deck);
        const bool changed = !held || held->name != deck.name || !LoadoutImport::SameCards(*held, deck);
        Said said{stored ? "Stored in Wolper." : "Saved in this account.", Palette::Success};
        if (g_saving)
            said = {"Saving\xE2\x80\xA6"};
        else if (deck.cards.empty())
            said = {PlayerLookup::Available() ? "Pick cards below, or import a player's loadout." : "Pick cards below."};
        else if (!problem.empty() && !unfinished)
            said = {problem, Palette::Warning};
        else if (unfinished && !stored)
            said = {"It can be saved once it has 5 cards and 15 points."};
        else if (changed && !stored && !model.accountProblem.empty())
            said = {model.accountProblem, Palette::Danger};
        else if (changed)
            said = {unfinished ? "Not saved yet. You can also finish it later." : "Not saved yet."};

        const char* label = stored ? "Save to Wolper" : "Save to account";
        const float frame = ImGui::GetFrameHeight(), buttonWidth = UiWidgets::ButtonWidth(label, UiWidgets::ButtonKind::Primary);
        const float buttonX = at.x + width - buttonWidth;
        Sentence(ImVec2(at.x, at.y + std::round((frame - ImGui::GetTextLineHeight()) * 0.5f)), buttonX - ImGui::GetStyle().ItemSpacing.x - at.x, said.text, said.color);
        ImGui::SetCursorScreenPos(ImVec2(buttonX, at.y));
        ImGui::BeginDisabled(g_saving || !changed || (stored ? deck.cards.empty() : !problem.empty()));
        const bool clicked = UiWidgets::Button(label, ImVec2(buttonWidth, frame), UiWidgets::ButtonKind::Primary);
        ImGui::EndDisabled();
        if (!clicked) return;
        if (stored) {
            LoadoutImport::Store(g_draft);
            return ShowSlots();
        }
        LoadoutImport::ChangeAccount({{g_champion, g_open.slot, deck}});
        g_saving = true;
    }

    // The points the cards' levels add up to, as the game needs them, with
    // what is left to do.
    void PointsRow(const Deck& deck, const ImVec2 at, const float width) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight();
        const int points = LoadoutImport::Points(deck);
        const int missing = kDeckCards - static_cast<int>(deck.cards.size()), left = LoadoutImport::kDeckPoints - points;
        const std::string pointsText = std::to_string(points) + " of " + std::to_string(LoadoutImport::kDeckPoints) + " points";
        std::string hint;
        if (missing > 0)
            hint = "Pick " + Counted(static_cast<std::size_t>(missing), "more card", "more cards");
        else if (left > 0)
            hint = Counted(static_cast<std::size_t>(left), "point", "points") + " left. Raise a card's level.";
        else if (left < 0)
            hint = Counted(static_cast<std::size_t>(-left), "point", "points") + " too many. Lower a card's level.";
        const float cell = std::round(font * 0.85f), cellHeight = std::round(font * 0.36f), cellGap = 3.0f;
        const int cells = (std::max)(LoadoutImport::kDeckPoints, points);
        const float cellsWidth = static_cast<float>(cells) * (cell + cellGap) + std::round(font * 0.9f);
        const float textWidth = Draw::TextWidth(pointsText, true) + Draw::TextWidth(hint, false, 0.86f) + font * 1.5f;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        Draw::TextAt(at, font * 9.0f, pointsText, left < 0 ? Palette::Warning : Palette::Text, true);
        float x = at.x + Draw::TextWidth(pointsText, true) + std::round(font * 0.9f);
        if (textWidth + cellsWidth <= width) {
            for (int index = 0; index < cells; ++index) {
                const ImU32 color = index >= LoadoutImport::kDeckPoints ? Palette::Warning : index < points ? Palette::Accent : Palette::Raised;
                const float top = std::round(at.y + (line - cellHeight) * 0.5f);
                draw->AddRectFilled(ImVec2(x, top), ImVec2(x + cell, top + cellHeight), ImGui::GetColorU32(color), 2.0f);
                x += cell + cellGap;
            }
            x += std::round(font * 0.6f);
        }
        Draw::TextAt(ImVec2(x, at.y + 1.0f), at.x + width - x, hint, left < 0 ? Palette::Warning : Palette::TextMuted, false, 0.86f);
    }

    // Over the open loadout: the way back, which slot it is, its name and
    // whose it was, and the buttons that import one and remove it.
    void EditorHead(const Model& model, const ImVec2 at, const ImVec2 area) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float backWidth = UiWidgets::ButtonWidth("Back");
        ImGui::SetCursorScreenPos(at);
        const bool importing = ImGui::IsPopupOpen(kImportPopup);
        const bool escaped = TakeEscape(importing || !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
        // In a text field, Escape only leaves the field.
        const bool typing = ImGui::GetIO().WantTextInput;
        if (escaped && !importing && typing) ImGui::SetWindowFocus(nullptr);
        if (UiWidgets::Button("Back", ImVec2(backWidth, frame)) || (escaped && !importing && !typing)) ShowSlots();
        float x = at.x + backWidth + gap;
        Draw::Portrait(g_champion, ImVec2(x, at.y), frame);
        x += frame + std::round(font * 1.2f);
        SideGlyph(g_open.side, ImVec2(x, at.y + frame * 0.5f), std::round(font * 0.5f));
        x += std::round(font * 0.95f);
        const std::string title = (g_open.side == Side::Stored ? "Stored, slot " : "Account, slot ") + SlotNumber(g_open.slot);
        Draw::TextAt(ImVec2(x, at.y + (frame - line) * 0.5f), Draw::TextWidth(title, true) + 2.0f, title, Palette::Text, true);
        x += Draw::TextWidth(title, true) + std::round(font * 0.9f);

        const float removeX = at.x + area.x - frame;
        ImGui::SetCursorScreenPos(ImVec2(removeX, at.y));
        ImGui::BeginDisabled(!model.DeckIn(g_open));
        if (UiWidgets::HoldButton("##remove", UiWidgets::Icon::Close, kHoldSeconds, RemoveHelp(g_open.side))) {
            RemoveLoadout(model, g_open);
            ShowSlots();
        }
        ImGui::EndDisabled();
        float buttonsX = removeX;
        if (PlayerLookup::Available()) {
            const float importWidth = UiWidgets::ButtonWidth("Import");
            buttonsX -= gap + importWidth;
            ImportButton(model, ImVec2(buttonsX, at.y), importWidth, ImVec2(at.x, at.y + frame + gap), ImVec2(at.x + area.x, at.y + area.y), escaped);
        }

        const float room = buttonsX - gap - x;
        std::string from = g_draft.playerId ? "From " + PlayerLabel(g_draft.playerName, g_draft.playerId) : std::string();
        float fromWidth = Draw::TextWidth(from, false, 0.86f) + font * 0.7f;
        if (from.empty() || room - fromWidth < font * 8.0f) {
            from.clear();
            fromWidth = 0.0f;
        }
        const float nameWidth = std::round(std::clamp(room - fromWidth, font * 5.0f, font * 20.0f));
        ImGui::SetCursorScreenPos(ImVec2(x, at.y));
        ImGui::BeginDisabled(g_saving);
        if (UiWidgets::TextField("##loadoutName", "Loadout name", g_name, sizeof(g_name), 0, nameWidth)) g_draft.deck.name = g_name;
        ImGui::EndDisabled();
        x += nameWidth + std::round(font * 0.7f);
        Draw::TextAt(ImVec2(x, at.y + (frame - line * 0.86f) * 0.5f), buttonsX - gap - x, from, Palette::TextFaint, false, 0.86f);
    }

    // One slot's loadout: its name, its five cards, the champion's cards to
    // pick from, and the button that saves it.
    void Editor(const Model& model) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 area = ImGui::GetContentRegionAvail();
        Deck& deck = g_draft.deck;
        const Deck* held = model.DeckIn(g_open);
        if (g_saving && held && (deck.name.empty() || held->name == deck.name) && LoadoutImport::SameCards(*held, deck)) return ShowSlots();
        if (!model.accountProblem.empty()) g_saving = false;
        EditorHead(model, origin, area);

        // The bar is pinned to the foot; the cards and the pool share what
        // is above it, the pool keeping room for a row of cards.
        const float barTop = origin.y + area.y - frame;
        // A short page crops the cards' art and closes the gaps up.
        const bool tight = area.y < font * 27.0f;
        const float artAspect = tight ? 2.3f : 1.6f;
        const float spacing = std::round(font * (tight ? 0.55f : 0.9f));
        const float bodyBottom = barTop - std::round(font * 0.75f);
        const float cardsTop = origin.y + frame + spacing;
        const float cardGap = std::round(font * 0.7f);
        const float cardWidth = std::floor((area.x - cardGap * (kDeckCards - 1)) / kDeckCards);
        const float cardHeight = std::round((std::max)((std::min)(cardWidth / artAspect + font * 8.2f, bodyBottom - cardsTop - line - font * 9.5f), cardWidth / artAspect + font * 4.0f));
        ImGui::BeginDisabled(g_saving);
        for (int card = 0; card < kDeckCards; ++card)
            EditorCard(deck, card, g_champion, ImVec2(origin.x + card * (cardWidth + cardGap), cardsTop), cardWidth, cardHeight, artAspect);

        const float pointsY = cardsTop + cardHeight + spacing;
        PointsRow(deck, ImVec2(origin.x, pointsY), area.x);

        const float poolTop = pointsY + line + spacing;
        CardPool(g_champion, deck, ImVec2(origin.x, poolTop), ImVec2(area.x, bodyBottom - poolTop));
        ImGui::EndDisabled();

        Draw::Hairline(ImVec2(origin.x, barTop - std::round(font * 0.4f)), area.x);
        SaveBar(model, held, ImVec2(origin.x, barTop), area.x);

        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(area);
    }

    // A loadout being dragged carries the place it is dragged from.
    constexpr const char* kDragType = "WolperLoadout";

    std::optional<Place> Dragged() {
        const ImGuiPayload* payload = ImGui::GetDragDropPayload();
        if (!payload || !payload->IsDataType(kDragType)) return std::nullopt;
        Place from;
        std::memcpy(&from, payload->Data, sizeof(from));
        return from;
    }

    // Whether a loadout cannot go to the other side as it is.
    bool Blocked(const Model& model, const Place from, const Place to) {
        return from.side == Side::Stored && to.side == Side::Account && !model.problems[static_cast<std::size_t>(model.IndexOf(g_champion, from.slot))].empty();
    }

    // The loadout a slot has once the dragged one is let go, or null.
    const Deck* DeckAfterDrop(const Model& model, const Place place) {
        if (g_drop && place == g_drop->to) return model.DeckIn(g_drop->from);
        // Within a side the two change places.
        if (g_drop && place == g_drop->from && place.side == g_drop->to.side) return model.DeckIn(g_drop->to);
        return model.DeckIn(place);
    }

    // Beside the pointer while a loadout is dragged: the loadout, until it is
    // over a slot that takes it, which then shows it, and what letting go
    // there does, at `slotEnd` so the slot stays in view.
    void DragLabel(const Model& model, const Place from, const float slotEnd) {
        const Deck* deck = model.DeckIn(from);
        if (!deck) return;
        if (!g_drop) {
            const bool blocked = g_dropTarget && Blocked(model, from, *g_dropTarget);
            return DeckTooltip(blocked ? Said{Unfinished(*deck) ? "Unfinished, can't be sent" : "Can't be sent", Palette::Warning} : Said{"Drop it on a slot"}, *deck, g_champion);
        }
        const Place to = g_drop->to;
        const Deck* there = model.DeckIn(to);
        const bool replaces = Replaces(model, from, to);
        const std::string text = replaces ? "Replace " + DeckName(*there) : from.side != to.side ? "Copy to slot " + SlotNumber(to.slot) : there ? "Swap with " + DeckName(*there) : "Move to slot " + SlotNumber(to.slot);
        const float font = ImGui::GetFontSize();
        ImGui::SetNextWindowPos(ImVec2(std::round(ImGui::GetIO().MousePos.x + font), std::round(slotEnd - font * 0.5f)));
        UiWidgets::BeginTooltip();
        ImGui::PushStyleColor(ImGuiCol_Text, replaces ? Palette::Danger : Palette::Text);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        UiWidgets::EndTooltip();
    }

    // Six dots in place of a slot's number: the row can be dragged.
    void Grip(const ImVec2 center) {
        const float step = std::round(ImGui::GetFontSize() * 0.3f), radius = (std::max)(1.2f, ImGui::GetFontSize() * 0.08f);
        for (int dot = 0; dot < 6; ++dot)
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(center.x + (static_cast<float>(dot % 2) - 0.5f) * step, center.y + static_cast<float>(dot / 2 - 1) * step), radius, ImGui::GetColorU32(Palette::TextMuted));
    }

    // One slot of a side. A click opens it; its loadout can be dragged to
    // any other slot.
    void SlotRow(const Model& model, const Place place, const ImVec2 at, const ImVec2 size) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const ImVec2 end(at.x + size.x, at.y + size.y);
        const float textY = at.y + (size.y - line) * 0.5f;
        const float numberWidth = std::round(font * 1.8f), pad = std::round(font * 0.6f);
        const float buttonY = at.y + std::round((size.y - frame) * 0.5f);
        const Deck* deck = model.DeckIn(place);

        if (g_replacing && g_replacing->to == place) {
            float right = end.x;
            const bool cancelled = ButtonBefore(right, buttonY, "Cancel");
            const bool agreed = ButtonBefore(right, buttonY, "Replace", UiWidgets::ButtonKind::Danger);
            Sentence(ImVec2(at.x, textY), right - at.x, "Replace " + DeckName(*deck) + "? This can't be undone.", Palette::Text);
            if (agreed) Transfer(model, g_replacing->from, place);
            if (agreed || cancelled) g_replacing.reset();
            return;
        }

        const std::optional<Place> dragged = Dragged();
        const bool over = !dragged && PointerOn(at, end);
        // The button that removes the loadout has its own place at the end.
        const float contentWidth = size.x - frame - pad;
        const float clickWidth = dragged ? size.x : contentWidth;
        Draw::BeginClickRow(at, clickWidth, size.y, g_drop && g_drop->to == place);
        if (deck && over)
            Grip(ImVec2(at.x + std::round(font * 0.35f), at.y + size.y * 0.5f));
        else
            Draw::TextAt(ImVec2(at.x, textY), numberWidth, SlotNumber(place.slot), Palette::TextFaint, true);

        const float left = at.x + numberWidth;
        // The cards stand beside the name, under it in a narrow row, and only
        // in a tooltip where a row has room for neither.
        const float nameWidth = contentWidth - numberWidth;
        const float besideHeight = std::round(std::clamp(size.y * 0.5f, font * 1.2f, font * 2.0f)), underHeight = std::round(font * 1.3f);
        const bool beside = nameWidth - pad - StripWidth(besideHeight) >= font * 6.0f;
        const bool under = !beside && size.y >= font * 3.4f && nameWidth >= StripWidth(underHeight);
        const bool showStrip = beside || under;
        if (const Deck* shown = DeckAfterDrop(model, place)) {
            // Faded while it is held, and where it only shows what a drop does.
            const bool faded = shown != deck || (dragged == place && !g_drop);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (faded ? 0.5f : 1.0f));
            const float stackTop = at.y + std::round((size.y - line * 1.25f - underHeight) * 0.5f);
            Draw::TextAt(ImVec2(left, under ? stackTop : textY), beside ? nameWidth - pad - StripWidth(besideHeight) : nameWidth, DeckName(*shown), Palette::Text);
            if (beside) CardStrip(*shown, g_champion, ImVec2(at.x + contentWidth - StripWidth(besideHeight), at.y + std::round((size.y - besideHeight) * 0.5f)), besideHeight);
            if (under) CardStrip(*shown, g_champion, ImVec2(left, stackTop + std::round(line * 1.25f)), underHeight);
            ImGui::PopStyleVar();
        } else if (over) {
            const float arm = std::round(font * 0.3f);
            Plus(ImVec2(left + arm, at.y + size.y * 0.5f), arm, Palette::TextMuted);
            Draw::TextAt(ImVec2(left + arm * 2.0f + std::round(font * 0.5f), textY), contentWidth - numberWidth, "New loadout", Palette::TextMuted);
        } else {
            Draw::TextAt(ImVec2(left, textY), contentWidth - numberWidth, "Empty", Palette::TextFaint);
        }

        ImGui::PushID(place.slot);
        if (Draw::EndClickRow("##slot", at, clickWidth, size.y)) OpenSlot(model, place);
        if (deck && !showStrip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) DeckTooltip({"Slot " + SlotNumber(place.slot)}, *deck, g_champion);
        if (deck && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip | ImGuiDragDropFlags_SourceNoHoldToOpenOthers)) {
            ImGui::SetDragDropPayload(kDragType, &place, sizeof(place));
            ImGui::EndDragDropSource();
        }
        if (dragged && ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kDragType, ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
                g_dropTarget = place;
                if (g_drop && payload->IsDelivery()) AskTransfer(model, g_drop->from, g_drop->to);
            }
            ImGui::EndDragDropTarget();
        }
        if (deck && over) {
            ImGui::SetCursorScreenPos(ImVec2(end.x - frame, buttonY));
            if (UiWidgets::HoldButton("##remove", UiWidgets::Icon::Close, kHoldSeconds, RemoveHelp(place.side))) RemoveLoadout(model, place);
        }
        ImGui::PopID();
    }

    // Over a side's slots: whose they are, and what can be done with the
    // side as a whole.
    void SideHeader(const Model& model, const Side side, const ImVec2 at, const float width) {
        const float font = ImGui::GetFontSize(), frame = ImGui::GetFrameHeight();
        const std::string champion = GameData::ChampionName(g_champion);
        const int count = model.CountOn(side);
        float right = at.x + width - frame;
        if (count) {
            ImGui::SetCursorScreenPos(ImVec2(right, at.y));
            const std::string help = "Hold to remove every " + champion + " loadout " + (side == Side::Stored ? "from Wolper" : "from this account") + ". This can't be undone.";
            if (UiWidgets::HoldButton("##removeAll", UiWidgets::Icon::Close, kHoldAllSeconds, help.c_str())) {
                if (side == Side::Stored) LoadoutImport::Clear(g_champion);
                if (side == Side::Account) {
                    std::vector<SlotChange> changes;
                    for (int slot = 0; slot < kSlots; ++slot)
                        if (model.DeckIn({side, slot})) changes.push_back({g_champion, slot, {}});
                    LoadoutImport::ChangeAccount(changes);
                }
            }
        }
        right -= std::round(font * 0.3f);
        const int free = model.FreeSlot(side);
        ImGui::BeginDisabled(free < 0);
        const bool add = ButtonBefore(right, at.y, width < font * 24.0f ? "Add" : "Add loadout");
        ImGui::EndDisabled();
        if (free < 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) UiWidgets::Tooltip(count == kSlots ? "Every slot has a loadout. Remove one first." : "Log in to the game with an account that owns the champion.");
        if (add) OpenSlot(model, {side, free});
        SideTitle(model, side, at, right - at.x);
    }

    void SideCard(const Model& model, const Side side, const ImVec2 at, const ImVec2 size, const float rowsTop, const float rowHeight) {
        ImGui::SetCursorScreenPos(at);
        if (UiWidgets::BeginCard(side == Side::Stored ? "storedSlots" : "accountSlots", size, 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            SideHeader(model, side, origin, width);
            const AccountState state = side == Side::Stored ? AccountState::Ready : model.StateOf(g_champion);
            if (state == AccountState::Ready) {
                for (int slot = 0; slot < kSlots; ++slot) {
                    const ImVec2 rowAt(origin.x, rowsTop + static_cast<float>(slot) * rowHeight);
                    Draw::Hairline(rowAt, width);
                    SlotRow(model, {side, slot}, rowAt, ImVec2(width, rowHeight));
                }
            } else {
                const std::string champion = GameData::ChampionName(g_champion);
                const std::string why = state == AccountState::NotOwned ? "You do not own " + champion + " on this account." : state == AccountState::NotLoaded ? std::string("Log in to the game to see this account's loadouts.") : "Reading your " + champion + " loadouts\xE2\x80\xA6";
                Wrapped(ImGui::GetWindowDrawList(), origin.x, width, rowsTop + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f, FLT_MAX, why, {}, {Palette::TextFaint, Palette::TextFaint});
            }
        }
        UiWidgets::EndCard();
    }

    // Between a slot's two sides: whether they are the same, and an arrow for
    // each way one can be copied over the other.
    void Between(const Model& model, const int slot, const ImVec2 at, const ImVec2 size) {
        const float font = ImGui::GetFontSize(), line = ImGui::GetTextLineHeight(), frame = ImGui::GetFrameHeight();
        const Place stored{Side::Stored, slot}, account{Side::Account, slot};
        const Deck* mine = model.DeckIn(stored);
        const Deck* theirs = model.DeckIn(account);
        const int index = model.IndexOf(g_champion, slot);
        const std::string problem = mine ? model.problems[static_cast<std::size_t>(index)] : std::string();
        const bool same = mine && model.placements[static_cast<std::size_t>(index)] == Placement::Already;
        const bool ready = model.StateOf(g_champion) == AccountState::Ready;

        Said said;
        if (same)
            said = {"Same", Palette::Success};
        else if (!problem.empty())
            said = {"Unfinished", Palette::TextFaint};
        else if (!ready)
            said = {};
        else if (mine && theirs)
            said = {"Different", Palette::Warning};
        else if (mine)
            said = {"Only stored"};
        else if (theirs)
            said = {"Not stored"};
        const float textWidth = size.x - frame * 2.0f;
        const float checkWidth = same ? std::round(font) : 0.0f;
        const float saidX = at.x + (std::max)(frame, (size.x - Draw::TextWidth(said.text, false, 0.86f) - checkWidth) * 0.5f);
        if (same) Check(ImVec2(saidX + font * 0.3f, at.y + size.y * 0.5f), std::round(font * 0.3f), Palette::Success);
        Draw::TextAt(ImVec2(saidX + checkWidth, at.y + (size.y - line * 0.86f) * 0.5f), textWidth, said.text, said.color, false, 0.86f);
        Draw::Tooltip(ImVec2(at.x + frame, at.y), ImVec2(textWidth, size.y), same ? std::string() : problem);
        if (same || !ready) return;

        ImGui::PushID(slot);
        const auto arrow = [&](const char* id, const float x, const Place from, const Place to, const std::string& blocked) {
            if (ArrowButton(id, ImVec2(x, at.y + std::round((size.y - frame) * 0.5f)), frame, to.side == Side::Account, blocked.empty())) AskTransfer(model, from, to);
            if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) return;
            const std::string help = "Copy it to slot " + SlotNumber(slot) + (to.side == Side::Stored ? " in Wolper" : " of this account") + (Replaces(model, from, to) ? ", in place of " + DeckName(*model.DeckIn(to)) : "");
            UiWidgets::Tooltip(blocked.empty() ? help.c_str() : blocked.c_str());
        };
        if (mine) arrow("##send", at.x, stored, account, problem);
        if (theirs) arrow("##take", at.x + size.x - frame, account, stored, {});
        ImGui::PopID();
    }

    // The picked champion's nine slots, what is stored on the left and the
    // account's on the right.
    void Slots(const Model& model, const ImVec2 at, const ImVec2 size) {
        const std::optional<Place> dragged = Dragged(), target = std::exchange(g_dropTarget, std::nullopt);
        g_drop.reset();
        if (dragged && target && *target != *dragged && !Blocked(model, *dragged, *target)) g_drop = Route{*dragged, *target};
        if (g_replacing && (!model.DeckIn(g_replacing->from) || !Replaces(model, g_replacing->from, g_replacing->to))) g_replacing.reset();

        const float font = ImGui::GetFontSize();
        const float gutter = std::round(font * 11.5f), inset = std::round(font * 0.6f);
        const float cardWidth = std::floor((size.x - gutter) * 0.5f);
        const float padding = Metrics::CardPadding - 2.0f;
        const float rowsTop = at.y + padding + ImGui::GetFrameHeight() + std::round(font * 0.7f);
        const float rowHeight = std::floor(std::clamp((at.y + size.y - padding - rowsTop) / kSlots, font * 2.2f, font * 4.5f));
        // As tall as the champion list unless a tall page leaves room to spare.
        const float cardHeight = rowsTop + rowHeight * kSlots + padding - at.y;
        const ImVec2 cardSize(cardWidth, size.y - cardHeight < rowHeight ? size.y : cardHeight);
        const float accountX = at.x + size.x - cardWidth;
        SideCard(model, Side::Stored, at, cardSize, rowsTop, rowHeight);
        for (int slot = 0; slot < kSlots; ++slot)
            Between(model, slot, ImVec2(at.x + cardWidth + inset, rowsTop + static_cast<float>(slot) * rowHeight), ImVec2(accountX - at.x - cardWidth - inset * 2.0f, rowHeight));
        SideCard(model, Side::Account, ImVec2(accountX, at.y), cardSize, rowsTop, rowHeight);
        if (dragged) DragLabel(model, *dragged, g_drop ? rowsTop + static_cast<float>(g_drop->to.slot + 1) * rowHeight : 0.0f);
    }

    void SetView(const Model& model, const ImVec2 top, const float width, const float height) {
        const float gap = std::round(ImGui::GetStyle().ItemSpacing.x * 1.5f);
        const float font = ImGui::GetFontSize();
        const float listWidth = std::round(std::clamp(width * 0.2f, font * 14.5f, font * 17.0f));
        Champions(model, ImVec2(listWidth, height));
        const ImVec2 at(top.x + listWidth + gap, top.y), size(width - listWidth - gap, height);
        ImGui::SetCursorScreenPos(at);
        if (!g_champion) return AllChampions(model, height);
        if (g_open.side == Side::Account && model.StateOf(g_champion) != AccountState::Ready) ShowSlots();
        if (!g_editing) return Slots(model, at, size);
        if (UiWidgets::BeginCard("loadoutSlot", size, 0, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) Editor(model);
        UiWidgets::EndCard();
    }
} // namespace

namespace LoadoutImportUi {
    std::uint32_t __cdecl RenderTab(ImGuiContext* context, const int accent, ImGuiMemAllocFunc allocate, ImGuiMemFreeFunc free, void* userData) {
        if (!context) return 0;
        ProductUiSupport::ImGuiHostContext host(context, accent, allocate, free, userData);
        ImGui::PushID("Loadouts");
        UiWidgets::PageHeader("Loadouts", "Loadouts stored in Wolper, beside those of the account you are logged in to.");
        // The menu's search reads pages it does not show; that is not a visit.
        if (UiWidgets::ReadingForSearch()) {
            ImGui::PopID();
            return ProductExtension::Rendered | ProductExtension::WidePage;
        }
        LoadoutImport::MarkPageShown();

        const Model& model = CurrentModel();
        LoadoutImport::WatchAccounts(model.championIds);
        const ImVec2 top = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x, height = PageHeight();
        SetView(model, top, width, height);
        ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + height));
        ImGui::Dummy(ImVec2(width, 0.0f));
        ImGui::PopID();
        return ProductExtension::Rendered | ProductExtension::WidePage;
    }

    bool __cdecl HandleWndProc(const UINT message, const WPARAM key, LPARAM) {
        const ULONGLONG now = GetTickCount64();
        if (message != WM_KEYDOWN || key != VK_ESCAPE || now >= g_escapeWantedUntil) return false;
        g_escapedAt = now;
        return true;
    }

    // Two cards, one behind the other.
    void __cdecl DrawGlyph(ImDrawList* draw, const ImVec2 center, const float size, const ImU32 color) {
        if (!draw) return;
        draw->AddRect(ImVec2(center.x - size * 0.70f, center.y - size * 0.46f), ImVec2(center.x + size * 0.26f, center.y + size * 0.82f), color, size * 0.16f, 0, 2.0f);
        const ImVec2 behind[] = {{center.x - size * 0.30f, center.y - size * 0.82f}, {center.x + size * 0.70f, center.y - size * 0.82f}, {center.x + size * 0.70f, center.y + size * 0.44f}};
        draw->AddPolyline(behind, 3, color, ImDrawFlags_None, 2.0f);
    }
} // namespace LoadoutImportUi
