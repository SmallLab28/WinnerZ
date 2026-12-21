#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace WinExtract {

// A page-local index. Entries retain insertion order through their numeric IDs.
// Queries return a conservative set of candidates, which callers must verify
// with their original floating-point comparisons.
class GlyphPositionIndex {
    struct Cell {
        int code, x, y;
        bool operator==(const Cell& other) const noexcept { return code == other.code && x == other.x && y == other.y; }
    };
    // Open addressing stores one head per occupied cell. Entries and links
    // live in contiguous storage, avoiding a heap allocation for each cell.
    struct Entry {
        Cell cell;
        size_t next = 0; // index + 1, zero means no entry
    };
    static uint32_t hash_cell(const Cell& c) noexcept {
        uint32_t h = static_cast<uint32_t>(c.code) * 0x9e3779b1u;
        h ^= static_cast<uint32_t>(c.x) * 0x85ebca77u;
        h = (h << 13) | (h >> 19);
        h ^= static_cast<uint32_t>(c.y) * 0xc2b2ae3du;
        h ^= h >> 16;
        h *= 0x7feb352du;
        return h ^ (h >> 15);
    }
    static constexpr double cell_size = 8.0;
    static constexpr double cell_limit = 100000000.0;
    std::vector<Entry> entries_;
    std::vector<size_t> slots_; // entry index + 1
    std::vector<size_t> unindexed_;
    size_t occupied_ = 0;

    size_t find_slot(const Cell& cell) const noexcept {
        size_t slot = static_cast<size_t>(hash_cell(cell)) & (slots_.size() - 1);
        while (slots_[slot] && !(entries_[slots_[slot] - 1].cell == cell))
            slot = (slot + 1) & (slots_.size() - 1);
        return slot;
    }
    void grow_slots() {
        std::vector<size_t> old = std::move(slots_);
        slots_.assign(old.empty() ? 64 : old.size() * 2, 0);
        for (size_t head : old) {
            if (head) slots_[find_slot(entries_[head - 1].cell)] = head;
        }
    }
    static bool cell_at(double value, int& result) {
        if (!std::isfinite(value)) return false;
        const double cell = std::floor(value / cell_size);
        if (cell < -cell_limit || cell > cell_limit) return false;
        result = static_cast<int>(cell);
        return true;
    }
public:
    void clear() {
        entries_.clear();
        slots_.clear();
        unindexed_.clear();
        occupied_ = 0;
    }
    size_t add(int code, float x, float y) {
        const size_t id = entries_.size();
        int cx, cy;
        if (!cell_at(x, cx) || !cell_at(y, cy)) {
            entries_.push_back({{code, 0, 0}, 0});
            unindexed_.push_back(id);
            return id;
        }
        const Cell cell{code, cx, cy};
        if (slots_.empty()) grow_slots();
        size_t slot = find_slot(cell);
        if (!slots_[slot] && occupied_ + 1 > slots_.size() * 7 / 10) {
            grow_slots();
            slot = find_slot(cell);
        }
        const size_t previous = slots_[slot];
        entries_.push_back({cell, previous});
        slots_[slot] = id + 1;
        if (!previous) ++occupied_;
        return id;
    }
    template<class Visit>
    void visit_near(int code, float x, float y, float radius, Visit&& visit) const {
        auto scan_all = [&]() {
            for (size_t i = 0; i < entries_.size(); ++i)
                if (entries_[i].cell.code == code) visit(i);
        };
        if (!std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(radius) || radius < 0) {
            scan_all();
            return;
        }
        // Allow for rounding in the caller's float subtraction and division.
        const double pad_x = 8.0 * std::numeric_limits<float>::epsilon() *
            (std::abs(static_cast<double>(x)) + radius + 1.0);
        const double pad_y = 8.0 * std::numeric_limits<float>::epsilon() *
            (std::abs(static_cast<double>(y)) + radius + 1.0);
        int x0, x1, y0, y1;
        if (!cell_at(static_cast<double>(x) - radius - pad_x, x0) ||
            !cell_at(static_cast<double>(x) + radius + pad_x, x1) ||
            !cell_at(static_cast<double>(y) - radius - pad_y, y0) ||
            !cell_at(static_cast<double>(y) + radius + pad_y, y1) ||
            x1 - x0 > 8 || y1 - y0 > 8) {
            scan_all();
            return;
        }
        for (int cy = y0; cy <= y1; ++cy) {
            for (int cx = x0; cx <= x1; ++cx) {
                if (slots_.empty()) break;
                size_t head = slots_[find_slot({code, cx, cy})];
                while (head) {
                    const size_t id = head - 1;
                    visit(id);
                    head = entries_[id].next;
                }
            }
        }
        for (size_t id : unindexed_) if (entries_[id].cell.code == code) visit(id);
    }
};

} // namespace WinExtract
