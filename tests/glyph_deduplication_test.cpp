#include "glyph_deduplication.hpp"
#include <stdexcept>
#include <cstring>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>

using namespace WinExtract;

static std::vector<unsigned char> reference(const std::vector<DuplicateGlyphPosition>& glyphs) {
    std::vector<unsigned char> removed(glyphs.size(), 0);
    for (size_t i = 0; i < glyphs.size(); ++i) {
        if (removed[i]) continue;
        const auto& a = glyphs[i];
        const float radius = a.size * 0.1f;
        for (size_t j = i + 1; j < glyphs.size(); ++j) {
            const auto& b = glyphs[j];
            if (a.code == b.code && std::abs(a.x - b.x) < radius && std::abs(a.y - b.y) < radius)
                removed[j] = 1;
        }
    }
    return removed;
}

int main() {
    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> coord(-1000, 1000), delta(-3, 3), size(-2, 50);
    for (int trial = 0; trial < 100; ++trial) {
        std::vector<DuplicateGlyphPosition> glyphs;
        for (int i = 0; i < 700; ++i) {
            DuplicateGlyphPosition g{int(rng() % 80), coord(rng), coord(rng), size(rng)};
            if (i && rng() % 2 == 0) {
                auto p = glyphs[rng() % glyphs.size()];
                g.code = p.code; g.x = p.x + delta(rng); g.y = p.y + delta(rng);
            }
            glyphs.push_back(g);
        }
        if (find_duplicate_glyphs(glyphs) != reference(glyphs) ||
            find_duplicate_glyphs(glyphs) != find_duplicate_glyphs_sorted(glyphs))
            throw std::runtime_error("Finite glyph deduplication mismatch");
        const float inf = std::numeric_limits<float>::infinity();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float max = std::numeric_limits<float>::max();
        for (float v : {inf, -inf, nan, max, -max, 0.0f, 1.0f})
            glyphs.push_back({1, v, v, inf});
        glyphs.push_back({1, 0, 0, inf});
        glyphs.push_back({1, 1, 1, 10});
        if (find_duplicate_glyphs(glyphs) != reference(glyphs))
            throw std::runtime_error("Glyph deduplication mismatch");
    }
    for (int trial = 0; trial < 20; ++trial) {
        std::vector<DuplicateGlyphPosition> glyphs;
        for (int i = 0; i < 500; ++i) {
            uint32_t bits = rng();
            float y;
            std::memcpy(&y, &bits, sizeof(y));
            if (!std::isfinite(y)) y = 0.0f;
            glyphs.push_back({int(rng() % 12), float(int(rng() % 20)), y, 10.0f});
        }
        if (find_duplicate_glyphs(glyphs) != reference(glyphs))
            throw std::runtime_error("Float ordering mismatch");
    }
    std::cout << "Glyph deduplication tests passed\n";
}
