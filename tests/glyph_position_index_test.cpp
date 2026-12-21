// Standalone regression test for the page-local glyph position index.
// Compile with a C++17 compiler and run the resulting executable.
#include "glyph_position_index.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

using WinExtract::GlyphPositionIndex;

struct Glyph {
    int code, font;
    float x, y, size;
};

static bool near_fake_bold(float a, float b, float size) {
    float d = a - b;
    if (d < 0) d = -d;
    return size > 0 ? d / size < 0.1f : d < 0.1f;
}

int main() {
    std::mt19937 rng(101);
    std::uniform_real_distribution<float> pos(-250.0f, 650.0f);
    std::uniform_real_distribution<float> sizes(0.01f, 45.0f);
    std::uniform_real_distribution<float> offset(-2.0f, 2.0f);
    std::vector<Glyph> glyphs;
    for (int i = 0; i < 2200; ++i) {
        Glyph g{32 + int(rng() % 70), int(rng() % 4), pos(rng), pos(rng), sizes(rng)};
        if (i > 0 && rng() % 3 == 0) {
            const Glyph& prev = glyphs[rng() % glyphs.size()];
            g.code = prev.code;
            g.font = prev.font;
            g.x = prev.x + offset(rng);
            g.y = prev.y + offset(rng);
        }
        glyphs.push_back(g);
    }
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    glyphs.push_back({65, 1, 800000100.0f, 0, 12});
    glyphs.push_back({65, 1, 800000100.0f, 0, 12});
    glyphs.push_back({65, 1, inf, 0, inf});
    glyphs.push_back({65, 1, nan, 0, 12});
    glyphs.push_back({65, 1, 0, 0, 0});
    glyphs.push_back({65, 1, 0, 0, inf});

    GlyphPositionIndex index;
    for (const auto& g : glyphs) index.add(g.code, g.x, g.y);

    std::vector<bool> old_removed(glyphs.size()), new_removed(glyphs.size());
    for (size_t i = 0; i < glyphs.size(); ++i) {
        const auto& g = glyphs[i];
        if (!old_removed[i]) {
            for (size_t j = i + 1; j < glyphs.size(); ++j) {
                const auto& other = glyphs[j];
                if (!old_removed[j] && g.code == other.code &&
                    std::abs(g.x - other.x) < g.size * 0.1f &&
                    std::abs(g.y - other.y) < g.size * 0.1f) old_removed[j] = true;
            }
        }
        if (!new_removed[i] && g.size * 0.1f > 0) {
            index.visit_near(g.code, g.x, g.y, g.size * 0.1f, [&](size_t j) {
                const auto& other = glyphs[j];
                if (j > i && !new_removed[j] &&
                    std::abs(g.x - other.x) < g.size * 0.1f &&
                    std::abs(g.y - other.y) < g.size * 0.1f) new_removed[j] = true;
            });
        }
        size_t expected = glyphs.size(), actual = glyphs.size();
        for (size_t j = 0; j < i; ++j) {
            const auto& other = glyphs[j];
            if (g.code == other.code && g.font == other.font &&
                near_fake_bold(other.x, g.x, g.size) &&
                near_fake_bold(other.y, g.y, g.size)) {
                expected = j;
                break;
            }
        }
        const float radius = g.size > 0 ? g.size * 0.1f : 0.1f;
        index.visit_near(g.code, g.x, g.y, radius, [&](size_t j) {
            const auto& other = glyphs[j];
            if (j < i && j < actual && g.font == other.font &&
                near_fake_bold(other.x, g.x, g.size) &&
                near_fake_bold(other.y, g.y, g.size)) actual = j;
        });
        if (actual != expected) throw std::runtime_error("fake bold lookup mismatch");
    }
    if (old_removed != new_removed) throw std::runtime_error("dedup mismatch");
    std::cout << "Glyph position index tests passed\n";
}
