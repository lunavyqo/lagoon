#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace chaos {

inline constexpr std::size_t batch_max = 1;

struct BatchSlots {
    std::vector<std::vector<std::string>> slots = std::vector<std::vector<std::string>>(1);
    std::size_t active = 0;

    void ensure_valid() {
        if (slots.empty()) {
            slots.emplace_back();
        }
        if (active >= slots.size()) {
            active = slots.size() - 1;
        }
    }

    [[nodiscard]] std::size_t slot_count() const { return slots.size(); }

    [[nodiscard]] std::size_t total_items() const {
        std::size_t total = 0;
        for (const auto& slot : slots) {
            total += slot.size();
        }
        return total;
    }

    [[nodiscard]] const std::vector<std::string>& current() const {
        static const std::vector<std::string> empty;
        return active < slots.size() ? slots[active] : empty;
    }

    [[nodiscard]] std::vector<std::size_t> non_empty_indices() const {
        std::vector<std::size_t> indices;
        for (std::size_t index = 0; index < slots.size(); ++index) {
            if (!slots[index].empty()) {
                indices.push_back(index);
            }
        }
        return indices;
    }

    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> find(const std::string& id) const {
        for (std::size_t batch = 0; batch < slots.size(); ++batch) {
            for (std::size_t pos = 0; pos < slots[batch].size(); ++pos) {
                if (slots[batch][pos] == id) {
                    return std::make_pair(batch + 1, pos + 1);
                }
            }
        }
        return std::nullopt;
    }

    // Returns {added, 1-based batch number}. Each slot holds one function.
    std::pair<bool, std::size_t> toggle(const std::string& id, std::size_t max_per_slot = batch_max) {
        ensure_valid();
        for (std::size_t batch = 0; batch < slots.size(); ++batch) {
            auto& slot = slots[batch];
            const auto it = std::find(slot.begin(), slot.end(), id);
            if (it != slot.end()) {
                slot.erase(it);
                return {false, batch + 1};
            }
        }
        if (max_per_slot > 0 && slots[active].size() >= max_per_slot) {
            std::optional<std::size_t> free_slot;
            const std::size_t count = slots.size();
            for (std::size_t step = 1; step < count; ++step) {
                const std::size_t candidate = (active + step) % count;
                if (slots[candidate].size() < max_per_slot) {
                    free_slot = candidate;
                    break;
                }
            }
            if (free_slot) {
                active = *free_slot;
            } else {
                slots.emplace(slots.begin() + static_cast<std::ptrdiff_t>(active + 1));
                ++active;
            }
        }
        slots[active].push_back(id);
        return {true, active + 1};
    }

    std::size_t prev() {
        ensure_valid();
        active = active == 0 ? slots.size() - 1 : active - 1;
        return active + 1;
    }

    std::size_t next() {
        ensure_valid();
        active = (active + 1) % slots.size();
        return active + 1;
    }

    std::size_t open_new() {
        ensure_valid();
        slots.emplace(slots.begin() + static_cast<std::ptrdiff_t>(active + 1));
        ++active;
        return active + 1;
    }

    void clear_all() {
        slots.clear();
        slots.emplace_back();
        active = 0;
    }
};

int run_tui(const std::string* input, const std::string* repo, const std::string* branch,
            const std::string* preferred_atlas_url = nullptr, const std::filesystem::path* checkout = nullptr);

}  // namespace chaos
