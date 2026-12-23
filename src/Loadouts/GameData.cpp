#include "GameData.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <windows.h>

#include "SDK.hpp"
#include "src/Platform/ModuleScanner.h"
#include "src/Platform/ReadableMemory.h"
#include "src/Platform/RelativeAddress.h"

namespace {
    constexpr ULONGLONG kReadIntervalMs = 1000;
    constexpr int kMaximumName = 64;
    constexpr int kMaximumDescription = 1024;

    // The game's item records by id, found where it builds a card's UI text:
    // mov edi,ecx; mov edx,ecx; lea rcx,[records]; call find.
    constexpr char kItemLookupPattern[] = "8B F9 8B D1 48 8D 0D ? ? ? ? E8 ? ? ? ? 4C 8B E8 48 85 C0";
    constexpr std::size_t kItemDescription = 0xD4;
    using FindItemFn = const std::uint8_t*(__fastcall*)(const void* records, std::uint32_t itemId);

    struct Champion {
        std::string name;
        std::vector<int> cards;
        std::vector<std::pair<int, std::string>> skills;
    };

    struct Data {
        std::unordered_map<int, Champion> champions;
        std::unordered_map<int, GameData::Card> cards;
    };

    std::mutex g_mutex;
    Data g_data;

    std::string Utf8(const wchar_t* text, const int maximumLength) {
        if (!text) return {};
        const int length = static_cast<int>(wcsnlen(text, static_cast<std::size_t>(maximumLength) + 1));
        if (length <= 0 || length > maximumLength) return {};
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
        if (bytes <= 0) return {};
        std::string result(static_cast<std::size_t>(bytes), '\0');
        return WideCharToMultiByte(CP_UTF8, 0, text, length, result.data(), bytes, nullptr, nullptr) == bytes ? result : std::string{};
    }

    // A card's text as written, values still per level. UIDataItem::m_sDesc
    // has them filled in for level 1, so it cannot show a card's level.
    std::string CardTemplate(const int itemId, ReadableMemory::RegionCache& memory) {
        static const auto lookup = [] {
            std::pair<const void*, FindItemFn> result{};
            const auto* site = static_cast<const std::uint8_t*>(ModuleScanner::FindPattern(kItemLookupPattern, L"Paladins.exe"));
            if (!site) return result;
            result.first = RelativeAddress::ResolveRipRelativeTarget<const void*>(site + 4);
            result.second = RelativeAddress::ResolveCallTarget<FindItemFn>(site + 11);
            return result;
        }();
        if (!lookup.second) return {};
        const std::uint8_t* record = lookup.second(lookup.first, static_cast<std::uint32_t>(itemId));
        if (!record || !memory.IsReadable(record + kItemDescription, sizeof(void*))) return {};
        const wchar_t* text = nullptr;
        std::memcpy(&text, record + kItemDescription, sizeof(text));
        if (!text || !memory.IsReadable(text, sizeof(wchar_t))) return {};
        return Utf8(text, kMaximumDescription);
    }

    void ReadChampion(const UUIDataChampion& source, Data& data, ReadableMemory::RegionCache& memory) {
        Champion champion;
        champion.name = Utf8(source.m_sName.c_str(), kMaximumName);
        if (champion.name.empty()) return;
        // Every entry keeps its place: card groups name abilities by index.
        for (int index = 0; index < source.m_Skills.Num(); ++index) {
            const UUIDataItem* skill = source.m_Skills[index];
            champion.skills.emplace_back(skill ? skill->m_nId : 0, skill ? Utf8(skill->m_sName.c_str(), kMaximumName) : std::string{});
        }
        for (int index = 0; index < source.m_Cards.Num(); ++index) {
            const UUIDataItem* item = source.m_Cards[index];
            if (!item || item->m_nId <= 0) continue;
            GameData::Card card{Utf8(item->m_sName.c_str(), kMaximumName), CardTemplate(item->m_nId, memory), item->m_nmCardIcon.GetName()};
            if (card.name.empty()) continue;
            if (card.description.empty()) card.description = Utf8(item->m_sDesc.c_str(), kMaximumDescription);
            if (card.art.empty() || card.art == "None") card.art = Utf8(item->m_sIcon.c_str(), kMaximumName);
            champion.cards.push_back(item->m_nId);
            data.cards.emplace(item->m_nId, std::move(card));
        }
        std::sort(champion.cards.begin(), champion.cards.end(), [&](const int left, const int right) { return data.cards.at(left).name < data.cards.at(right).name; });
        data.champions.emplace(source.m_nBotId, std::move(champion));
    }

    Data ReadGame() {
        Data data;
        if (!UObject::GObjects) return data;
        ReadableMemory::RegionCache memory;
        auto& objects = UObject::GetGlobalObjects();
        for (std::size_t index = 0; index < objects.Num() && data.champions.empty(); ++index) {
            UObject* object = objects.GetByIndex(index);
            if (!object || !object->IsA(UUIDataChampions::StaticClass())) continue;
            auto* list = static_cast<UUIDataChampions*>(object);
            for (int champion = 0; champion < list->m_Champions.Num(); ++champion) {
                const UUIDataChampion* source = list->m_Champions[champion];
                if (source && source->m_nBotId > 0) ReadChampion(*source, data, memory);
            }
        }
        return data;
    }
} // namespace

namespace GameData {
    std::string ChampionName(const int profileId) {
        std::lock_guard lock(g_mutex);
        const auto found = g_data.champions.find(profileId);
        return found != g_data.champions.end() ? found->second.name : std::string{};
    }

    std::vector<std::pair<int, std::string>> Champions() {
        std::vector<std::pair<int, std::string>> champions;
        {
            std::lock_guard lock(g_mutex);
            for (const auto& [profileId, champion] : g_data.champions)
                champions.emplace_back(profileId, champion.name);
        }
        std::sort(champions.begin(), champions.end(), [](const auto& left, const auto& right) { return left.second < right.second; });
        return champions;
    }

    Card CardInfo(const int itemId) {
        std::lock_guard lock(g_mutex);
        const auto found = g_data.cards.find(itemId);
        return found != g_data.cards.end() ? found->second : Card{};
    }

    std::vector<int> ChampionCards(const int profileId) {
        std::lock_guard lock(g_mutex);
        const auto found = g_data.champions.find(profileId);
        return found != g_data.champions.end() ? found->second.cards : std::vector<int>{};
    }

    std::vector<std::pair<int, std::string>> ChampionSkills(const int profileId) {
        std::lock_guard lock(g_mutex);
        const auto found = g_data.champions.find(profileId);
        return found != g_data.champions.end() ? found->second.skills : std::vector<std::pair<int, std::string>>{};
    }

    void EnsureLoaded() {
        {
            std::lock_guard lock(g_mutex);
            if (!g_data.champions.empty() && !g_data.cards.empty()) return;
        }
        static ULONGLONG lastRead = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - lastRead < kReadIntervalMs) return;
        lastRead = now;
        Data data = ReadGame();
        if (data.champions.empty()) return;
        std::lock_guard lock(g_mutex);
        g_data = std::move(data);
    }
} // namespace GameData
