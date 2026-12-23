#include "CardGroups.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#include <windows.h>

#include "src/Loadouts/GameData.h"

namespace {
    // assembly.dat columns of an item row.
    constexpr std::uint16_t kItemId = 616;
    constexpr std::uint16_t kCardKind = 1002;
    // Rows nest about 40 deep; the limit only stops a damaged file.
    constexpr int kMaximumDepth = 256;

    // The game's loadout editor groups (UIChampion, 0x1413daa20 in the
    // 2026-07-16 build): cards of these kinds, titled by the champion's
    // ability at that place in its ability list, or "Armor / Weapon".
    struct GroupRule {
        int kinds[2];
        int skill;
    };
    constexpr std::array<GroupRule, 4> kGroups{{{{15000, 15000}, 3}, {{15188, 15188}, 4}, {{15189, 15189}, 2}, {{11051, 11049}, -1}}};

    // Reads the XOR 0x2A row database. A row is a two-byte token, then
    // column groups "<count> <type>" up to a zero type: types 0x1x-0x4x hold
    // u8-u64 columns as <count field ids> <count values>, 0xAx one UTF-16
    // string as <field> <length> <chars>, and 0x6x <count> child lists as
    // <field> <rows> (0xFFFF: a u32 count follows) and the nested rows.
    class Database {
    public:
        explicit Database(std::vector<std::uint8_t> data) : data_(std::move(data)) {
            for (std::uint8_t& byte : data_)
                byte ^= 0x2A;
        }

        // Fills kinds (item id -> card kind) from the first row naming each item.
        bool Read(std::unordered_map<int, int>& kinds, const std::atomic_bool& stop) {
            kinds_ = &kinds;
            stop_ = &stop;
            // A header byte and a u32 precede the root row.
            position_ = 5;
            return ReadRow(0) && !failed_;
        }

    private:
        bool Fail() {
            failed_ = true;
            return false;
        }

        template<typename T>
        bool Take(T& value) {
            if (position_ + sizeof(T) > data_.size()) return Fail();
            std::memcpy(&value, data_.data() + position_, sizeof(T));
            position_ += sizeof(T);
            return true;
        }

        bool ReadRow(const int depth) {
            if (depth > kMaximumDepth || stop_->load(std::memory_order_relaxed)) return false;
            position_ += 2;
            int itemId = 0, kind = 0;
            while (position_ + 1 < data_.size()) {
                const std::uint8_t count = data_[position_], type = data_[position_ + 1];
                if (type == 0) break;
                position_ += 2;
                const int group = type >> 4;
                if (group >= 1 && group <= 4) {
                    const std::size_t width = std::size_t{1} << (group - 1);
                    const std::size_t fieldsAt = position_;
                    const std::size_t valuesAt = fieldsAt + 2u * count;
                    position_ = valuesAt + width * count;
                    if (position_ > data_.size()) return Fail();
                    for (std::size_t column = 0; column < count; ++column) {
                        std::uint16_t field = 0;
                        std::memcpy(&field, data_.data() + fieldsAt + 2 * column, 2);
                        std::uint64_t value = 0;
                        std::memcpy(&value, data_.data() + valuesAt + width * column, width);
                        if (field == kItemId) itemId = static_cast<int>(value);
                        if (field == kCardKind) kind = static_cast<int>(value);
                    }
                } else if (group == 0xA) {
                    std::uint16_t field = 0, length = 0;
                    if (!Take(field) || !Take(length)) return false;
                    position_ += 2u * length;
                } else if (group == 0x6) {
                    for (int child = 0; child < count; ++child) {
                        std::uint16_t childList = 0, childCount16 = 0;
                        if (!Take(childList) || !Take(childCount16)) return false;
                        std::uint32_t childCount = childCount16;
                        if (childCount16 == 0xFFFF && !Take(childCount)) return false;
                        for (std::uint32_t row = 0; row < childCount; ++row)
                            if (!ReadRow(depth + 1)) return false;
                    }
                } else {
                    return Fail();
                }
            }
            if (itemId > 0 && kind > 0) kinds_->emplace(itemId, kind);
            return true;
        }

        std::vector<std::uint8_t> data_;
        std::size_t position_ = 0;
        bool failed_ = false;
        std::unordered_map<int, int>* kinds_ = nullptr;
        const std::atomic_bool* stop_ = nullptr;
    };

    std::filesystem::path AssemblyPath() {
        std::wstring path(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0 || length >= path.size()) return {};
        path.resize(length);
        // The game runs from <install>\Binaries\Win64.
        return std::filesystem::path(path).parent_path().parent_path().parent_path() / L"ChaosGame" / L"CookedPCConsole" / L"assembly.dat";
    }

    class Loader {
    public:
        ~Loader() {
            stop_ = true;
            if (worker_.joinable()) worker_.join();
        }

        // True once the database has been read; starts the read on first call.
        bool Ready() {
            std::lock_guard lock(mutex_);
            if (!started_) {
                started_ = true;
                worker_ = std::thread([this] { Run(); });
            }
            return ready_;
        }

        int Kind(const int itemId) {
            std::lock_guard lock(mutex_);
            const auto found = kinds_.find(itemId);
            return found != kinds_.end() ? found->second : 0;
        }

    private:
        void Run() {
            std::vector<std::uint8_t> bytes;
            std::ifstream file(AssemblyPath(), std::ios::binary);
            if (file) bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            std::unordered_map<int, int> kinds;
            // A database that cannot be read leaves every card in one group.
            if (!bytes.empty()) Database(std::move(bytes)).Read(kinds, stop_);
            std::lock_guard lock(mutex_);
            kinds_ = std::move(kinds);
            ready_ = true;
        }

        std::mutex mutex_;
        std::thread worker_;
        std::atomic_bool stop_{false};
        bool started_ = false;
        bool ready_ = false;
        std::unordered_map<int, int> kinds_;
    };

    Loader g_loader;
} // namespace

namespace CardGroups {
    std::vector<Group> Split(const int championId, const std::vector<int>& cards) {
        if (!g_loader.Ready()) return {{std::string{}, cards}};

        const std::vector<std::pair<int, std::string>> skills = GameData::ChampionSkills(championId);
        std::vector<Group> groups;
        std::vector<int> rest;
        for (const GroupRule& rule : kGroups) {
            std::string name = "Armor / Weapon";
            if (rule.skill >= 0) name = static_cast<std::size_t>(rule.skill) < skills.size() ? skills[rule.skill].second : std::string{};
            groups.push_back({std::move(name), {}});
        }
        for (const int card : cards) {
            const int kind = g_loader.Kind(card);
            bool placed = false;
            for (std::size_t index = 0; index < kGroups.size() && !placed; ++index) {
                if (kind != kGroups[index].kinds[0] && kind != kGroups[index].kinds[1]) continue;
                groups[index].cards.push_back(card);
                placed = true;
            }
            if (!placed) rest.push_back(card);
        }
        // A card of a kind the game no longer groups still has to be pickable.
        if (!rest.empty()) groups.push_back({"Other", std::move(rest)});
        std::erase_if(groups, [](const Group& group) { return group.cards.empty(); });
        return groups;
    }
} // namespace CardGroups
