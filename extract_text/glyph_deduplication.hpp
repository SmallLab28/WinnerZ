#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <cmath>
#include <cstddef>
#include <utility>
#include <cstdint>
#include <vector>

namespace WinExtract {

struct DuplicateGlyphPosition {
    int code;
    float x, y, size;
};

// Preserve the original insertion-order rule: a retained glyph can remove
// later glyphs within its own size-dependent tolerance.
inline std::vector<unsigned char> find_duplicate_glyphs_sorted(
    const std::vector<DuplicateGlyphPosition>& glyphs) {
    std::vector<unsigned char> removed(glyphs.size(), 0);
    std::vector<size_t> ordered;
    ordered.reserve(glyphs.size());
    for (size_t i = 0; i < glyphs.size(); ++i) {
        // Non-finite coordinates cannot pass the original strict distance test.
        if (std::isfinite(glyphs[i].x) && std::isfinite(glyphs[i].y)) ordered.push_back(i);
    }
    std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b) {
        const auto& x = glyphs[a];
        const auto& y = glyphs[b];
        if (x.code != y.code) return x.code < y.code;
        return x.y < y.y;
    });

    for (size_t i = 0; i < glyphs.size(); ++i) {
        const auto& g = glyphs[i];
        const float radius = g.size * 0.1f;
        if (removed[i] || !(radius > 0) || !std::isfinite(g.x) || !std::isfinite(g.y)) continue;
        // Use float subtraction just as the final comparison does, including
        // at rounding boundaries and when radius is infinite.
        auto first = std::lower_bound(ordered.begin(), ordered.end(), i, [&](size_t id, size_t) {
            const auto& other = glyphs[id];
            return other.code < g.code || (other.code == g.code && g.y - other.y >= radius);
        });
        for (auto it = first; it != ordered.end(); ++it) {
            const size_t j = *it;
            const auto& other = glyphs[j];
            if (other.code != g.code || !(other.y - g.y < radius)) break;
            if (j <= i || removed[j]) continue;
            if (std::abs(g.x - other.x) < radius && std::abs(g.y - other.y) < radius)
                removed[j] = 1;
        }
    }
    return removed;
}

// Sweep nearby glyphs in code/y order. Only actual overlaps are retained,
// then applied in insertion order to preserve the greedy removal rule.
// Dense or non-finite-radius inputs use the original bounded-search path.
inline std::vector<unsigned char> find_duplicate_glyphs(
    const std::vector<DuplicateGlyphPosition>& glyphs) {
    float max_radius = 0.0f;
    for (const auto& g : glyphs) {
        const float radius = g.size * 0.1f;
        if (radius > max_radius) max_radius = radius;
    }
    if (!std::isfinite(max_radius)) return find_duplicate_glyphs_sorted(glyphs);
    std::vector<unsigned char> removed(glyphs.size(), 0);
    if (!(max_radius > 0)) return removed;

    std::vector<size_t> ordered;
    ordered.reserve(glyphs.size());
    for (size_t i = 0; i < glyphs.size(); ++i)
        if (std::isfinite(glyphs[i].x) && std::isfinite(glyphs[i].y))
            ordered.push_back(i);
    if (ordered.size() < 128) {
        std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b) {
            const auto& x = glyphs[a];
            const auto& y = glyphs[b];
            if (x.code != y.code) return x.code < y.code;
            return x.y < y.y;
        });
    } else {
        // Sort finite float Y values and code points with byte-wise radix
        // passes. Signed zero may sort separately, which is harmless here.
        struct KeyIndex { uint64_t key; size_t id; };
        std::vector<KeyIndex> keys;
        keys.reserve(ordered.size());
        for (size_t id : ordered) {
            uint32_t ybits;
            std::memcpy(&ybits, &glyphs[id].y, sizeof(ybits));
            ybits = (ybits & 0x80000000u) ? ~ybits : (ybits ^ 0x80000000u);
            keys.push_back({(uint64_t(static_cast<uint32_t>(glyphs[id].code)) << 32) | ybits, id});
        }
        std::vector<KeyIndex> scratch(keys.size());
        for (unsigned shift = 0; shift < 64; shift += 8) {
            std::array<size_t, 256> offsets{};
            for (const auto& item : keys) ++offsets[(item.key >> shift) & 255u];
            size_t sum = 0;
            for (auto& offset : offsets) {
                const size_t count = offset;
                offset = sum;
                sum += count;
            }
            for (const auto& item : keys) scratch[offsets[(item.key >> shift) & 255u]++] = item;
            keys.swap(scratch);
        }
        for (size_t i = 0; i < keys.size(); ++i) ordered[i] = keys[i].id;
    }

    std::vector<std::pair<size_t, size_t>> overlaps;
    size_t comparisons = 0;
    const size_t budget = glyphs.size() > SIZE_MAX / 32 ? SIZE_MAX : glyphs.size() * 32;
    for (size_t k = 0; k < ordered.size(); ++k) {
        const auto& current = glyphs[ordered[k]];
        for (size_t t = k; t > 0;) {
            const size_t other_id = ordered[--t];
            const auto& other = glyphs[other_id];
            if (other.code != current.code || !(current.y - other.y < max_radius)) break;
            if (++comparisons > budget) return find_duplicate_glyphs_sorted(glyphs);
            const size_t first = std::min(ordered[k], other_id);
            const size_t second = std::max(ordered[k], other_id);
            const auto& a = glyphs[first];
            const auto& b = glyphs[second];
            const float radius = a.size * 0.1f;
            if (std::abs(a.x - b.x) < radius && std::abs(a.y - b.y) < radius)
                overlaps.emplace_back(first, second);
        }
    }
    std::sort(overlaps.begin(), overlaps.end());
    for (const auto& pair : overlaps)
        if (!removed[pair.first]) removed[pair.second] = 1;
    return removed;
}

} // namespace WinExtract
