#include "insert.hpp"
#include "pdf_engine.hpp"
#include <unordered_map>
#include <vector>
#include <mutex>
#include <atomic>
#include <memory>
#include <future>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <array>
#include <tuple>

#ifdef WINEXTRACT_USE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#include <hb-subset.h>

static std::mutex global_shaping_mutex;

#include "miniz.h"
#include <zlib.h>
#include <set>
#include <unordered_set>

#include "../extract_text/ucdn.hpp"
#include "../extract_text/bidi_imp.hpp"

/* Keep LaTeXF resource names distinct from fonts already present in a host PDF. */
#define LATEXF_PDF_FONT_NORMAL_NAME "WZLTXR"
#define LATEXF_PDF_FONT_ITALIC_NAME "WZLTXI"
#include "latexf.h"

namespace Winnerz {

static std::vector<uint32_t> Utf8ToUtf32(const std::string& utf8);
static std::string Utf32ToUtf8(const std::vector<uint32_t>& utf32) {
    std::string utf8;
    for (uint32_t cp : utf32) {
        if (cp <= 0x7F) {
            utf8.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            utf8.push_back((char)(0xC0 | (cp >> 6)));
            utf8.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            utf8.push_back((char)(0xE0 | (cp >> 12)));
            utf8.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            utf8.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            utf8.push_back((char)(0xF0 | (cp >> 18)));
            utf8.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            utf8.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            utf8.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    return utf8;
}

static std::vector<uint32_t> Utf8ToUtf32(const std::string& utf8) {
    std::vector<uint32_t> utf32;
    size_t i = 0;
    while (i < utf8.length()) {
        unsigned char c = utf8[i];
        uint32_t cp = 0;
        if (c <= 0x7F) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= utf8.length()) break;
            cp = ((c & 0x1F) << 6) | (utf8[i+1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= utf8.length()) break;
            cp = ((c & 0x0F) << 12) | ((utf8[i+1] & 0x3F) << 6) | (utf8[i+2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= utf8.length()) break;
            cp = ((c & 0x07) << 18) | ((utf8[i+1] & 0x3F) << 12) | ((utf8[i+2] & 0x3F) << 6) | (utf8[i+3] & 0x3F);
            i += 4;
        } else {
            i += 1; // invalid
            continue;
        }
        utf32.push_back(cp);
    }
    return utf32;
}

static void NormalizeText(std::vector<uint32_t>& utf32) {
    std::vector<uint32_t> normalized;
    for (auto cp : utf32) {
        if (cp >= 0xFF10 && cp <= 0xFF19) { // Fullwidth digits
            normalized.push_back(cp - 0xFF10 + 0x0030);
        } else if (cp == 0x201C || cp == 0x201D) { // Smart quotes
            normalized.push_back(0x0022); // "
        } else if (cp == 0x2018 || cp == 0x2019) { // Single smart quotes
            normalized.push_back(0x0027); // '
        } else if (cp == 0x2013 || cp == 0x2014) { // En/Em dash
            normalized.push_back(0x002D); // -
        } else if (cp == 0xFF1A) { // Fullwidth colon
            normalized.push_back(0x003A); // :
        } else if (cp == 0xFF08) { // Fullwidth (
            normalized.push_back(0x0028);
        } else if (cp == 0xFF09) { // Fullwidth )
            normalized.push_back(0x0029);
        } else if (cp == 0x2026) { // Ellipsis
            normalized.push_back(0x002E); // .
            normalized.push_back(0x002E); // .
            normalized.push_back(0x002E); // .
        } else {
            normalized.push_back(cp);
        }
    }
    utf32 = std::move(normalized);
}




struct FontSlot;

struct ShapedGlyph {
    uint32_t id;
    float x_advance, y_advance, x_offset, y_offset;
    const std::string* font_pdf_name;
    FontSlot* slot = nullptr;
};

struct ShapedLine {
    std::string text;
    std::vector<ShapedGlyph> glyphs;
    float width;
};

struct LogicalGlyph {
    uint32_t glyphid;
    float x_advance;
    float y_advance;
    float x_offset;
    float y_offset;
    int bidi_level;
    uint32_t cluster;
    const std::string* font_pdf_name;
    FontSlot* slot = nullptr;
};

struct FontSlot {
    std::vector<uint8_t> data;
    FT_Face face = nullptr;
    hb_font_t* hb_font = nullptr;
    std::string pdf_name;   // e.g. "/F_WNZRN_0"
    int type0_obj_id = -1;
    bool used = false;
    std::string family_name;
    std::string family_name_norm;
    bool has_black = false;
    bool has_heavy = false;
    bool has_light = false;
    bool has_thin = false;
    bool is_safe_fallback = false;
    bool is_bold = false;
    bool is_italic = false;
    std::unordered_set<uint32_t> used_codepoints;
    std::unordered_set<uint32_t> used_gids;
    std::map<uint32_t, std::vector<uint32_t>> gid_to_unicode;
    std::vector<uint8_t> used_bitmap;

    std::vector<uint8_t> subset_data;
    FT_Face subset_face = nullptr;
    hb_font_t* subset_hb_font = nullptr;

    ~FontSlot() {
        if (subset_hb_font) hb_font_destroy(subset_hb_font);
        if (subset_face) FT_Done_Face(subset_face);
        if (hb_font) hb_font_destroy(hb_font);
        if (face) FT_Done_Face(face);
    }

    FontSlot() = default;
    FontSlot(const FontSlot&) = delete;
    FontSlot& operator=(const FontSlot&) = delete;

    FontSlot(FontSlot&& other) noexcept {
        data = std::move(other.data);
        face = other.face; other.face = nullptr;
        hb_font = other.hb_font; other.hb_font = nullptr;
        pdf_name = std::move(other.pdf_name);
        type0_obj_id = other.type0_obj_id;
        used = other.used;
        family_name = std::move(other.family_name);
        family_name_norm = std::move(other.family_name_norm);
        has_black = other.has_black;
        has_heavy = other.has_heavy;
        has_light = other.has_light;
        has_thin = other.has_thin;
        is_safe_fallback = other.is_safe_fallback;
        is_bold = other.is_bold;
        is_italic = other.is_italic;
        used_codepoints = std::move(other.used_codepoints);
        used_gids = std::move(other.used_gids);
        gid_to_unicode = std::move(other.gid_to_unicode);
        used_bitmap = std::move(other.used_bitmap);
        subset_data = std::move(other.subset_data);
        subset_face = other.subset_face; other.subset_face = nullptr;
        subset_hb_font = other.subset_hb_font; other.subset_hb_font = nullptr;
    }
    FontSlot& operator=(FontSlot&& other) noexcept {
        if (this != &other) {
            if (subset_hb_font) hb_font_destroy(subset_hb_font);
            if (subset_face) FT_Done_Face(subset_face);
            if (hb_font) hb_font_destroy(hb_font);
            if (face) FT_Done_Face(face);
            
            data = std::move(other.data);
            face = other.face; other.face = nullptr;
            hb_font = other.hb_font; other.hb_font = nullptr;
            pdf_name = std::move(other.pdf_name);
            type0_obj_id = other.type0_obj_id;
            used = other.used;
            family_name = std::move(other.family_name);
            family_name_norm = std::move(other.family_name_norm);
            has_black = other.has_black;
            has_heavy = other.has_heavy;
            has_light = other.has_light;
            has_thin = other.has_thin;
            is_safe_fallback = other.is_safe_fallback;
            is_bold = other.is_bold;
            is_italic = other.is_italic;
            used_codepoints = std::move(other.used_codepoints);
            used_gids = std::move(other.used_gids);
        gid_to_unicode = std::move(other.gid_to_unicode);
            used_bitmap = std::move(other.used_bitmap);
            subset_data = std::move(other.subset_data);
            subset_face = other.subset_face; other.subset_face = nullptr;
            subset_hb_font = other.subset_hb_font; other.subset_hb_font = nullptr;
        }
        return *this;
    }
};

using FontSelectorFn = std::function<FontSlot*(const std::vector<uint32_t>&)>;

struct BidiStateInsert {
    std::vector<uint32_t>* utf32;
    std::vector<LogicalGlyph>* logical_glyphs;
    FontSelectorFn font_selector;
    float font_size;
};

static void wz_bidi_insert_cb(const uint32_t *fragment, size_t fragmentLen, int bidiLevel, int script, void *arg) {
    BidiStateInsert* state = static_cast<BidiStateInsert*>(arg);
    size_t start_idx = fragment - state->utf32->data();
    
    size_t i = 0;
    while (i < fragmentLen) {
        int current_script = ucdn_get_script(fragment[i]);  
        size_t j = i + 1;
        
        while (j < fragmentLen) {
            int s = ucdn_get_script(fragment[j]);
            if (s != current_script && s != UCDN_SCRIPT_COMMON && s != UCDN_SCRIPT_INHERITED) {
                if (current_script == UCDN_SCRIPT_COMMON || current_script == UCDN_SCRIPT_INHERITED) {
                    current_script = s;
                } else {
                    break;
                }
            }
            j++;
        }
        
        size_t run_len = j - i;
        
        size_t k = 0;
        while (k < run_len) {
            std::vector<uint32_t> remaining_utf32(state->utf32->begin() + start_idx + i + k, state->utf32->begin() + start_idx + j);
            FontSlot* slot = state->font_selector(remaining_utf32);
            
            size_t c = k;
            if (slot) {
                while (c < run_len) {
                    uint32_t cp = (*state->utf32)[start_idx + i + c];
                    if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || (cp < 1114112 && slot->used_bitmap.size() > cp && slot->used_bitmap[cp])) {
                        c++;
                    } else {
                        break;
                    }
                }
                if (c == k) c = k + 1;
            } else {
                c = run_len;
            }
            
            size_t sub_run_len = c - k;
            
            hb_buffer_t* hb_buffer = hb_buffer_create();
            hb_buffer_add_utf32(hb_buffer, state->utf32->data(), state->utf32->size(), start_idx + i + k, sub_run_len);
            hb_buffer_guess_segment_properties(hb_buffer);
            hb_buffer_set_direction(hb_buffer, (bidiLevel & 1) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
            
            hb_font_t* run_hb_font = slot ? (slot->subset_hb_font ? slot->subset_hb_font : slot->hb_font) : nullptr;
            float run_scale = 1.0f;
            const std::string* run_pdf_name = nullptr;
            if (slot) {
                hb_face_t* face = hb_font_get_face(run_hb_font);
                float upem = hb_face_get_upem(face);
                if (upem == 0.0f) upem = 1000.0f;
                run_scale = state->font_size / (upem * 64.0f);
                run_pdf_name = &slot->pdf_name;
            }

            hb_shape(run_hb_font, hb_buffer, NULL, 0);
            
            unsigned int glyph_count;
            hb_glyph_info_t* glyph_info = hb_buffer_get_glyph_infos(hb_buffer, &glyph_count);
            hb_glyph_position_t* glyph_pos = hb_buffer_get_glyph_positions(hb_buffer, &glyph_count);
            
            std::vector<LogicalGlyph> run_glyphs;
            for (unsigned int gi = 0; gi < glyph_count; ++gi) {
                LogicalGlyph g;
                g.glyphid = glyph_info[gi].codepoint;
                g.x_advance = glyph_pos[gi].x_advance * run_scale;
                g.y_advance = glyph_pos[gi].y_advance * run_scale;
                g.x_offset = glyph_pos[gi].x_offset * run_scale;
                g.y_offset = glyph_pos[gi].y_offset * run_scale;
                g.bidi_level = bidiLevel;
                g.cluster = glyph_info[gi].cluster;
                g.font_pdf_name = run_pdf_name;
                g.slot = slot;
                run_glyphs.push_back(g);
                
                if (slot) {
                    uint32_t c_start = glyph_info[gi].cluster;
                    uint32_t c_end = c_start + 1;
                    if (bidiLevel & 1) { // RTL
                        for (int k_gi = gi - 1; k_gi >= 0; --k_gi) {
                            if (glyph_info[k_gi].cluster != c_start) {
                                c_end = glyph_info[k_gi].cluster;
                                break;
                            }
                        }
                    } else { // LTR
                        for (unsigned int k_gi = gi + 1; k_gi < glyph_count; ++k_gi) {
                            if (glyph_info[k_gi].cluster != c_start) {
                                c_end = glyph_info[k_gi].cluster;
                                break;
                            }
                        }
                    }
                    if (c_end <= c_start || c_end > start_idx + i + k + sub_run_len) {
                        c_end = start_idx + i + k + sub_run_len;
                        if (c_end <= c_start) c_end = c_start + 1;
                    }
                    if (slot->gid_to_unicode.find(g.glyphid) == slot->gid_to_unicode.end()) {
                        std::vector<uint32_t> unistr;
                        for (uint32_t ci = c_start; ci < c_end; ++ci) {
                            if (ci < state->utf32->size()) unistr.push_back((*state->utf32)[ci]);
                        }
                        slot->gid_to_unicode[g.glyphid] = unistr;
                    }
                }
            }
            
            state->logical_glyphs->insert(state->logical_glyphs->end(), run_glyphs.begin(), run_glyphs.end());
            hb_buffer_destroy(hb_buffer);
            
            k = c;
        }
        
        i = j;
    }
}

static std::vector<ShapedLine> HarfbuzzWordWrap(const std::string& text, FontSelectorFn font_selector, float font_size, float max_width) {
    std::vector<ShapedLine> lines;
    if (text.empty()) return lines;
    
    std::vector<uint32_t> utf32 = Utf8ToUtf32(text);
    std::vector<LogicalGlyph> logical_glyphs;

    BidiStateInsert state;
    state.utf32 = &utf32;
    state.logical_glyphs = &logical_glyphs;
    state.font_selector = font_selector;
    state.font_size = font_size;
    
    wz_bidi_direction baseDir = WZ_BIDI_UNSET;
    wz_bidi_fragment_text(nullptr, utf32.data(), utf32.size(), &baseDir, wz_bidi_insert_cb, &state, 0);

    auto wrap_and_reorder = [&](const std::vector<LogicalGlyph>& line_logical_glyphs, float width) {
        std::vector<LogicalGlyph> reordered = line_logical_glyphs;
        int max_level = 0;
        for (const auto& g : reordered) if (g.bidi_level > max_level) max_level = g.bidi_level;
        
        while (max_level > 0) {
            size_t i = 0;
            while (i < reordered.size()) {
                if (reordered[i].bidi_level >= max_level) {
                    size_t j = i + 1;
                    while (j < reordered.size() && reordered[j].bidi_level >= max_level) j++;
                    std::reverse(reordered.begin() + i, reordered.begin() + j);
                    i = j;
                } else i++;
            }
            max_level--;
        }
        
        ShapedLine sl;
        sl.width = width;
        for (const auto& g : reordered) {
            sl.glyphs.push_back({g.glyphid, g.x_advance, g.y_advance, g.x_offset, g.y_offset, g.font_pdf_name, g.slot});
        }
        return sl;
    };

    float current_width = 0;
    std::vector<LogicalGlyph> current_line_glyphs;
    int last_space_idx = -1;
    float width_at_last_space = 0;
    
    for (size_t i = 0; i < logical_glyphs.size(); ++i) {
        auto& g = logical_glyphs[i];
        uint32_t cluster = g.cluster;
        bool is_space = (cluster < utf32.size() && utf32[cluster] == ' ');
        bool is_newline = (cluster < utf32.size() && utf32[cluster] == '\n');

        if (is_newline) {
            lines.push_back(wrap_and_reorder(current_line_glyphs, current_width));
            current_line_glyphs.clear();
            current_width = 0;
            last_space_idx = -1;
            width_at_last_space = 0;
            continue;
        }

        if (is_space) {
            last_space_idx = static_cast<int>(current_line_glyphs.size());
            width_at_last_space = current_width;
        }
        
        if (current_width + g.x_advance > max_width && !current_line_glyphs.empty()) {
            if (last_space_idx != -1) {
                std::vector<LogicalGlyph> next_line_glyphs;
                float next_width = 0;
                for (size_t j = last_space_idx + 1; j < current_line_glyphs.size(); ++j) {
                    next_line_glyphs.push_back(current_line_glyphs[j]);
                    next_width += current_line_glyphs[j].x_advance;
                }
                
                current_line_glyphs.resize(last_space_idx + 1);
                float line_width = width_at_last_space + current_line_glyphs.back().x_advance;
                lines.push_back(wrap_and_reorder(current_line_glyphs, line_width));
                
                current_line_glyphs = std::move(next_line_glyphs);
                current_width = next_width;
                last_space_idx = -1;
                width_at_last_space = 0;
            } else {
                lines.push_back(wrap_and_reorder(current_line_glyphs, current_width));
                current_line_glyphs.clear();
                current_width = 0;
                last_space_idx = -1;
                width_at_last_space = 0;
            }
        }
        
        current_line_glyphs.push_back(g);
        current_width += g.x_advance;
    }
    
    if (!current_line_glyphs.empty()) {
        lines.push_back(wrap_and_reorder(current_line_glyphs, current_width));
    }
    
    return lines;
}

// Zlib compress with Z_DEFAULT_COMPRESSION for much better speed
static std::vector<uint8_t> compress_zlib(const std::vector<uint8_t>& data) {
    if (data.empty()) return {};
    z_stream defstream;
    defstream.zalloc = Z_NULL;
    defstream.zfree = Z_NULL;
    defstream.opaque = Z_NULL;
    defstream.avail_in = data.size();
    defstream.next_in = const_cast<Bytef*>(data.data());
    
    std::vector<uint8_t> dest(compressBound(data.size()));
    defstream.avail_out = dest.size();
    defstream.next_out = dest.data();
    
    if (deflateInit(&defstream, Z_DEFAULT_COMPRESSION) != Z_OK) return data;
    deflate(&defstream, Z_FINISH);
    dest.resize(dest.size() - defstream.avail_out);
    deflateEnd(&defstream);
    return dest;
}

struct wz_matrix {
    float a, b, c, d, e, f;
};

static wz_matrix wz_scale(float sx, float sy) {
    return {sx, 0, 0, sy, 0, 0};
}

static wz_matrix wz_translate(float tx, float ty) {
    return {1, 0, 0, 1, tx, ty};
}

static wz_matrix wz_pre_rotate(wz_matrix m, float degrees) {
    float angle = degrees * 3.14159265358979323846f / 180.0f;
    float s = std::sin(angle);
    float c = std::cos(angle);
    wz_matrix r = {c, s, -s, c, 0, 0};
    return {
        r.a * m.a + r.b * m.c,
        r.a * m.b + r.b * m.d,
        r.c * m.a + r.d * m.c,
        r.c * m.b + r.d * m.d,
        m.e, m.f
    };
}

static wz_matrix wz_concat(wz_matrix left, wz_matrix right) {
    return {
        left.a * right.a + left.b * right.c,
        left.a * right.b + left.b * right.d,
        left.c * right.a + left.d * right.c,
        left.c * right.b + left.d * right.d,
        left.e * right.a + left.f * right.c + right.e,
        left.e * right.b + left.f * right.d + right.f
    };
}

static wz_matrix wz_invert_matrix(wz_matrix m) {
    float det = m.a * m.d - m.b * m.c;
    if (det == 0.0f) return {1, 0, 0, 1, 0, 0};
    float rdet = 1.0f / det;
    return {
        m.d * rdet,
        -m.b * rdet,
        -m.c * rdet,
        m.a * rdet,
        (m.c * m.f - m.d * m.e) * rdet,
        (m.b * m.e - m.a * m.f) * rdet
    };
}

static std::array<float, 4> wz_transform_rect(const std::array<float, 4>& r, wz_matrix m) {
    float x0 = r[0] * m.a + r[1] * m.c + m.e;
    float y0 = r[0] * m.b + r[1] * m.d + m.f;
    float x1 = r[2] * m.a + r[1] * m.c + m.e;
    float y1 = r[2] * m.b + r[1] * m.d + m.f;
    float x2 = r[0] * m.a + r[3] * m.c + m.e;
    float y2 = r[0] * m.b + r[3] * m.d + m.f;
    float x3 = r[2] * m.a + r[3] * m.c + m.e;
    float y3 = r[2] * m.b + r[3] * m.d + m.f;

    return {
        std::min({x0, x1, x2, x3}),
        std::min({y0, y1, y2, y3}),
        std::max({x0, x1, x2, x3}),
        std::max({y0, y1, y2, y3})
    };
}

static wz_matrix ComputePageCTM(const WinExtract::WinPageGeometry& geo) {
    float userunit = 1.0f;
    
    std::array<float, 4> mediabox = {geo.mediabox.x0, geo.mediabox.y0, geo.mediabox.x1, geo.mediabox.y1};
    std::array<float, 4> cropbox = {
        std::max(geo.cropbox.x0, geo.mediabox.x0),
        std::max(geo.cropbox.y0, geo.mediabox.y0),
        std::min(geo.cropbox.x1, geo.mediabox.x1),
        std::min(geo.cropbox.y1, geo.mediabox.y1)
    };
    if (cropbox[0] > cropbox[2]) cropbox[2] = cropbox[0];
    if (cropbox[1] > cropbox[3]) cropbox[3] = cropbox[1];

    int rotate = geo.rotate;
    if (rotate < 0) rotate = 360 - ((-rotate) % 360);
    if (rotate >= 360) rotate = rotate % 360;
    rotate = 90 * ((rotate + 45) / 90);
    if (rotate >= 360) rotate = 0;

    wz_matrix page_ctm = wz_scale(userunit, -userunit);
    page_ctm = wz_pre_rotate(page_ctm, -static_cast<float>(rotate));

    std::array<float, 4> trans_cropbox = wz_transform_rect(cropbox, page_ctm);
    page_ctm = wz_concat(page_ctm, wz_translate(-trans_cropbox[0], -trans_cropbox[1]));
    
    return page_ctm;
}

static std::pair<std::string, std::map<int, std::string>> CreateCIDFontObjects(
    const std::vector<uint8_t>& ttf_data, int start_obj_id, FT_Face face, const std::string& font_alias,
    const std::map<uint32_t, std::vector<uint32_t>>& gid_to_unicode, hb_font_t* subset_hb_font) {
    int stream_obj_id    = start_obj_id;
    int descriptor_obj_id = start_obj_id + 1;
    int cidfont_obj_id   = start_obj_id + 2;
    int tounicode_obj_id = start_obj_id + 3;
    int type0_obj_id     = start_obj_id + 4;
    
    auto compressed_font = compress_zlib(ttf_data);
    
    // Fix for OTF (CFF) fonts in Edge / Adobe
    bool is_cff = false;
    if (ttf_data.size() >= 4) {
        if (ttf_data[0] == 'O' && ttf_data[1] == 'T' && ttf_data[2] == 'T' && ttf_data[3] == 'O') {
            is_cff = true;
        }
    }
    
    std::map<int, std::string> objs;
    
    // Font Stream
    std::string stream_out = std::to_string(stream_obj_id) + " 0 obj\n<< /Filter /FlateDecode /Length " + std::to_string(compressed_font.size());
    if (is_cff) {
        stream_out += " /Subtype /OpenType";
    } else {
        stream_out += " /Length1 " + std::to_string(ttf_data.size());
    }
    stream_out += " >>\nstream\n";
    stream_out.append(reinterpret_cast<const char*>(compressed_font.data()), compressed_font.size());
    stream_out += "\nendstream\nendobj\n";
    objs[stream_obj_id] = stream_out;
    
    float scale_em = 1000.0f / (face->units_per_EM > 0 ? face->units_per_EM : 1000);
    int bbox_xMin = face->bbox.xMin * scale_em;
    int bbox_yMin = face->bbox.yMin * scale_em;
    int bbox_xMax = face->bbox.xMax * scale_em;
    int bbox_yMax = face->bbox.yMax * scale_em;
    int ascent    = face->ascender * scale_em;
    int descent   = face->descender * scale_em;
    
    // FontDescriptor
    objs[descriptor_obj_id] = std::to_string(descriptor_obj_id) + " 0 obj\n<< /Type /FontDescriptor /FontName /" + font_alias + " /Flags 32 /FontBBox [" + std::to_string(bbox_xMin) + " " + std::to_string(bbox_yMin) + " " + std::to_string(bbox_xMax) + " " + std::to_string(bbox_yMax) + "] /ItalicAngle 0 /Ascent " + std::to_string(ascent) + " /Descent " + std::to_string(descent) + " /CapHeight " + std::to_string(ascent) + " /StemV 80 ";
    if (is_cff) {
        objs[descriptor_obj_id] += "/FontFile3 " + std::to_string(stream_obj_id) + " 0 R >>\nendobj\n";
    } else {
        objs[descriptor_obj_id] += "/FontFile2 " + std::to_string(stream_obj_id) + " 0 R >>\nendobj\n";
    }
    
    std::string w_array = "[ ";
    const int CHUNK_SIZE = 1000;
    for (int start = 0; start < face->num_glyphs; start += CHUNK_SIZE) {
        int end = std::min((int)face->num_glyphs, start + CHUNK_SIZE);
        w_array += std::to_string(start) + " [ ";
        for (int i = start; i < end; ++i) {
            FT_Load_Glyph(face, i, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING);
            int w = std::round(face->glyph->metrics.horiAdvance * scale_em);
            w_array += std::to_string(w) + " ";
            if (i % 20 == 19) w_array += "\n";
        }
        w_array += "] \n";
    }
    w_array += "]";
    
    // CIDFontType
    std::string cid_subtype = is_cff ? "/CIDFontType0" : "/CIDFontType2";
    std::string cid_dict = std::to_string(cidfont_obj_id) + " 0 obj\n<< /Type /Font /Subtype " + cid_subtype + " /BaseFont /" + font_alias + " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor " + std::to_string(descriptor_obj_id) + " 0 R /DW 1000 /W " + w_array;
    if (!is_cff) {
        cid_dict += " /CIDToGIDMap /Identity";
    }
    cid_dict += " >>\nendobj\n";
    objs[cidfont_obj_id] = cid_dict;
    
    // ToUnicode
    std::string cmap = "/CIDInit /ProcSet findresource begin\n"
                       "12 dict begin\n"
                       "begincmap\n"
                       "/CIDSystemInfo\n"
                       "<< /Registry (Adobe)\n"
                       "   /Ordering (UCS)\n"
                       "   /Supplement 0\n"
                       ">> def\n"
                       "/CMapName /Adobe-Identity-UCS def\n"
                       "/CMapType 2 def\n"
                       "1 begincodespacerange\n"
                       "<0000> <FFFF>\n"
                       "endcodespacerange\n";
    
    std::vector<std::string> bfranges;
    for (const auto& pair : gid_to_unicode) {
        char buf[512];
        uint32_t gid = pair.first;
        std::string uni_str = "";
        for (uint32_t cp : pair.second) {
            char temp[20];
            if (cp <= 0xFFFF) {
                snprintf(temp, sizeof(temp), "%04X", cp);
            } else {
                uint16_t high = 0xD800 + ((cp - 0x10000) >> 10);
                uint16_t low = 0xDC00 + ((cp - 0x10000) & 0x3FF);
                snprintf(temp, sizeof(temp), "%04X%04X", high, low);
            }
            uni_str += temp;
        }
        if (!uni_str.empty()) {
            snprintf(buf, sizeof(buf), "<%04X> <%s>", gid, uni_str.c_str());
            bfranges.push_back(buf);
        }
    }
    if (!bfranges.empty()) {
        size_t i = 0;
        while (i < bfranges.size()) {
            size_t chunk_size = std::min<size_t>(100, bfranges.size() - i);
            cmap += std::to_string(chunk_size) + " beginbfchar\n";
            for (size_t j = 0; j < chunk_size; ++j) {
                cmap += bfranges[i + j] + "\n";
            }
            cmap += "endbfchar\n";
            i += chunk_size;
        }
    }
    cmap += "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n";
    auto comp_cmap = compress_zlib(std::vector<uint8_t>(cmap.begin(), cmap.end()));
    std::string cmap_out = std::to_string(tounicode_obj_id) + " 0 obj\n<< /Filter /FlateDecode /Length " + std::to_string(comp_cmap.size()) + " >>\nstream\n";
    cmap_out.append(reinterpret_cast<const char*>(comp_cmap.data()), comp_cmap.size());
    cmap_out += "\nendstream\nendobj\n";
    objs[tounicode_obj_id] = cmap_out;

    // Type0
    objs[type0_obj_id] = std::to_string(type0_obj_id) + " 0 obj\n<< /Type /Font /Subtype /Type0 /BaseFont /" + font_alias + "-Identity-H /Encoding /Identity-H /DescendantFonts [" + std::to_string(cidfont_obj_id) + " 0 R] /ToUnicode " + std::to_string(tounicode_obj_id) + " 0 R >>\nendobj\n";
    
    return {"/" + font_alias, objs};
}

std::string create_hex_string_single(uint32_t gid) {
    char buf[10];
    snprintf(buf, sizeof(buf), "<%04X>", gid);
    return std::string(buf);
}

std::string create_hex_string(const std::vector<uint32_t>& glyph_ids) {
    std::string out = "<";
    char buf[10];
    for (uint32_t gid : glyph_ids) {
        snprintf(buf, sizeof(buf), "%04X", gid);
        out += buf;
    }
    out += ">";
    return out;
}

// Find the closing '>>' that matches the '<<' opened at or just after `start`.
// Skips nested dicts and handles PDF strings (parentheses) to avoid false matches.
static size_t find_matching_dict_end(const std::string& s, size_t start) {
    int depth = 0;
    for (size_t i = start; i + 1 < s.size(); ) {
        if (s[i] == '(' ) {
            // skip PDF string
            ++i;
            while (i < s.size() && s[i] != ')') {
                if (s[i] == '\\') ++i; // escaped char
                ++i;
            }
        } else if (s[i] == '<' && s[i+1] == '<') {
            depth++;
            i += 2;
        } else if (s[i] == '>' && s[i+1] == '>') {
            depth--;
            if (depth == 0) return i;
            i += 2;
        } else {
            ++i;
        }
    }
    return std::string::npos;
}

// -----------------------------------------------------------------------
// Font discovery: scan fonts_dir, classify each .ttf/.otf by bold/italic.
// grid[bold_idx][italic_idx] â€” 0=false, 1=true.
// -----------------------------------------------------------------------


#include <mutex>
static std::mutex g_fonts_mutex;
static std::string g_fonts_loaded_dir = "";
struct FontGridHolder {
    std::vector<FontSlot> grid[2][2];
};
static FontGridHolder* g_font_grid_holder = new FontGridHolder();
#define g_font_grid (g_font_grid_holder->grid)
static std::vector<std::vector<uint8_t>> g_full_charset_cache[2][2];
static FT_Library g_ft_library = nullptr;
static std::string NormalizeFontName(const std::string& name);

static void ScanFontsDir(const std::string& fonts_dir, FT_Library library, std::vector<FontSlot> grid[2][2]) {
    namespace fs = std::filesystem;
    if (!fs::exists(fonts_dir) || !fs::is_directory(fonts_dir)) return;

    for (const auto& entry : fs::directory_iterator(fonts_dir)) {
        if (!entry.is_regular_file()) continue;
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c){ return std::tolower(c); });
        
        if (ext != ".ttf" && ext != ".otf") continue;

        // Read font bytes
        std::ifstream f(entry.path(), std::ios::binary | std::ios::ate);
        if (!f.is_open()) continue;
        std::streamsize sz = f.tellg();
        if (sz <= 0) continue;
        f.seekg(0);
        std::vector<uint8_t> data((size_t)sz);
        if (!f.read(reinterpret_cast<char*>(data.data()), sz)) continue;

        FT_Face face;
        if (FT_New_Memory_Face(library, data.data(), (FT_Long)sz, 0, &face)) continue;

        std::string family_name;
        if (face->family_name) {
            family_name = face->family_name;
        }
        std::string fname_lower = family_name;
        std::transform(fname_lower.begin(), fname_lower.end(), fname_lower.begin(), [](unsigned char c){ return std::tolower(c); });

        // 1. Detect via FreeType style flags (most reliable)
        bool is_bold   = (face->style_flags & FT_STYLE_FLAG_BOLD)   != 0;
        bool is_italic = (face->style_flags & FT_STYLE_FLAG_ITALIC) != 0;

        // 2. Cross-check via filename keywords (some fonts don't set flags)
        std::string flower = entry.path().filename().string();
        std::transform(flower.begin(), flower.end(), flower.begin(), [](unsigned char c){ return std::tolower(c); });
        if (!is_bold   && (flower.find("bold") != std::string::npos || fname_lower.find("bold") != std::string::npos)) is_bold = true;
        if (!is_italic && (flower.find("italic") != std::string::npos || flower.find("oblique") != std::string::npos || fname_lower.find("italic") != std::string::npos)) is_italic = true;

        int bi = is_bold   ? 1 : 0;
        int ii = is_italic ? 1 : 0;

        FontSlot slot;
        slot.data = std::move(data);
        slot.face = face;
        slot.family_name = family_name;
        slot.family_name_norm = NormalizeFontName(family_name);
        slot.has_black = (fname_lower.find("black") != std::string::npos);
        slot.has_heavy = (fname_lower.find("heavy") != std::string::npos);
        slot.has_light = (fname_lower.find("light") != std::string::npos);
        slot.has_thin  = (fname_lower.find("thin") != std::string::npos);
        slot.is_safe_fallback = true;
        slot.is_bold = is_bold;
        slot.is_italic = is_italic;

        // Prepare used_bitmap
        slot.used_bitmap.assign(1114112, 0);

        // Map subset to quick array
        FT_Select_Charmap(face, FT_ENCODING_UNICODE);
        FT_UInt gindex;
        FT_ULong charcode = FT_Get_First_Char(face, &gindex);
        while (gindex != 0) {
            if (charcode < 1114112) {
                slot.used_bitmap[charcode] = 1;
            }
            charcode = FT_Get_Next_Char(face, charcode, &gindex);
        }

        FT_Set_Pixel_Sizes(face, face->units_per_EM, face->units_per_EM);
        hb_font_t* hb_f = hb_ft_font_create(face, NULL);
        hb_ft_font_set_funcs(hb_f);
        slot.hb_font = hb_f;
        
        grid[bi][ii].push_back(std::move(slot));
    }
}

// Strip PDF subset prefix (e.g. "ABCXYZ+") and style suffixes ("-BoldMT", "-ItalicMT", "-Bold", "-Italic", "MT", "PS")
static std::string NormalizeFontName(const std::string& name) {
    std::string s = name;
    // Remove subset prefix: up to 6 uppercase letters followed by '+'
    if (s.size() > 7) {
        size_t plus = s.find('+');
        if (plus != std::string::npos && plus <= 7) {
            s = s.substr(plus + 1);
        }
    }
    // Remove known suffixes (case-insensitive)
    const char* suffixes[] = {
        "-BoldOblique", "-BoldItalic", "-Bold", "-Oblique", "-Italic",
        "-BoldMT", "-ItalicMT", "-RomanMT", "MT", "PS", "-Roman", nullptr
    };
    for (int k = 0; suffixes[k]; ++k) {
        std::string suf = suffixes[k];
        if (s.size() >= suf.size()) {
            // case-insensitive compare suffix
            std::string tail = s.substr(s.size() - suf.size());
            std::string suf_lower = suf;
            std::transform(tail.begin(), tail.end(), tail.begin(), [](unsigned char c){ return std::tolower(c); });
            std::transform(suf_lower.begin(), suf_lower.end(), suf_lower.begin(), [](unsigned char c){ return std::tolower(c); });
            if (tail == suf_lower) {
                s = s.substr(0, s.size() - suf.size());
                break; // remove at most one suffix
            }
        }
    }
    // Lowercase alphanumeric only
    std::string out;
    for (char c : s) if (std::isalnum((unsigned char)c)) out += std::tolower((unsigned char)c);
    return out;
}

static bool IsLatexCommand(const std::string& command) {
    if (find_symbol(command.c_str())) return true;
    static const std::unordered_set<std::string> structural = {
        "frac", "dfrac", "tfrac", "sqrt", "left", "right", "middle",
        "begin", "end", "text", "textnormal", "textrm", "textbf", "textit",
        "mathcal", "mathbb", "mathfrak", "mathbf", "boldsymbol", "mathrm",
        "mathit", "operatorname", "overset", "underset", "overline", "underline",
        "widehat", "widetilde", "overbrace", "underbrace", "substack", "overset",
        "xrightarrow", "xleftarrow", "color", "textcolor", "boxed", "cancel",
        "phantom", "hphantom", "vphantom", "smash", "hspace", "kern", "mkern",
        "limits", "nolimits", "displaystyle", "scriptstyle", "pmod", "tag", "genfrac"
    };
    return structural.find(command) != structural.end();
}

static bool LooksLikeLatexFormula(const std::string& text) {
    size_t first = text.find_first_not_of(" \t\r\n");
    size_t last = text.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return false;
    const std::string trimmed = text.substr(first, last - first + 1);
    if ((trimmed.size() >= 2 && trimmed.front() == '$' && trimmed.back() == '$') ||
        (trimmed.size() >= 4 && trimmed.compare(0, 2, "$$") == 0 && trimmed.compare(trimmed.size() - 2, 2, "$$") == 0) ||
        (trimmed.size() >= 4 && (trimmed.compare(0, 2, "\\[") == 0 || trimmed.compare(0, 2, "\\(" ) == 0) &&
         (trimmed.compare(trimmed.size() - 2, 2, "\\]") == 0 || trimmed.compare(trimmed.size() - 2, 2, "\\)") == 0))) {
        return true;
    }

    for (size_t i = 0; i + 1 < text.size(); ++i) {
        if (text[i] != '\\') continue;
        if (text[i + 1] == '\\') continue; // Also recognize JSON/C-escaped commands on the second slash.
        if (text[i + 1] == '(' || text[i + 1] == '[') return true;
        if (!std::isalpha(static_cast<unsigned char>(text[i + 1]))) continue;
        size_t end = i + 1;
        while (end < text.size() && std::isalpha(static_cast<unsigned char>(text[end]))) ++end;
        if (IsLatexCommand(text.substr(i + 1, end - i - 1))) return true;
        i = end - 1;
    }
    return false;
}

static bool RenderLatexTask(int page_index,
                            const WinExtract::WinPageGeometry& geo, const WinInsertTextTask& task,
                            std::string& out_stream) {
    std::array<float, 4> cropbox = {
        std::max(geo.cropbox.x0, geo.mediabox.x0),
        std::max(geo.cropbox.y0, geo.mediabox.y0),
        std::min(geo.cropbox.x1, geo.mediabox.x1),
        std::min(geo.cropbox.y1, geo.mediabox.y1)
    };
    if (cropbox[0] > cropbox[2]) cropbox[2] = cropbox[0];
    if (cropbox[1] > cropbox[3]) cropbox[3] = cropbox[1];
    const wz_matrix page_ctm = ComputePageCTM(geo);
    const wz_matrix inv_ctm = wz_invert_matrix(page_ctm);
    const std::array<float, 4> visible_box = wz_transform_rect(cropbox, page_ctm);
    const double page_w = visible_box[2] - visible_box[0];
    const double page_h = visible_box[3] - visible_box[1];
    if (page_w <= 0.0 || page_h <= 0.0 || task.x1 <= task.x0 || task.y1 <= task.y0) return false;

    LatexfRenderOptions options = latexf_render_options_default();
    options.page_width_pt = page_w;
    options.page_height_pt = page_h;
    options.target_page_1based = page_index + 1;
    options.bbox_x_pt = task.x0;
    options.bbox_y_pt = task.y0;
    options.bbox_width_pt = task.x1 - task.x0;
    options.bbox_height_pt = task.y1 - task.y0;
    options.font_size_pt = task.font_size;
    options.padding_pt = 0.0;
    options.color_rgb = (static_cast<unsigned int>(std::clamp(task.r, 0, 255)) << 16) |
                        (static_cast<unsigned int>(std::clamp(task.g, 0, 255)) << 8) |
                         static_cast<unsigned int>(std::clamp(task.b, 0, 255));
    options.align = LATEXF_ALIGN_LEFT;
    options.vertical_align = LATEXF_VALIGN_CENTER;
    options.fit = LATEXF_FIT_SHRINK;
    options.origin = LATEXF_ORIGIN_TOP_LEFT;

    char* content = nullptr;
    size_t content_length = 0;
    if (!latexf_render_to_content(task.text.c_str(), &options, &content, &content_length, nullptr)) return false;

    /* The renderer emits in a bottom-left, rotated-page coordinate system. Convert
       that system through the same inverse page CTM used for ordinary inserted text. */
    const double a = inv_ctm.a;
    const double b = inv_ctm.b;
    const double c = -inv_ctm.c;
    const double d = -inv_ctm.d;
    const double e = inv_ctm.e + inv_ctm.c * page_h;
    const double f = inv_ctm.f + inv_ctm.d * page_h;
    char matrix_buf[256];
    std::snprintf(matrix_buf, sizeof(matrix_buf),
                  "q\n%.8f %.8f %.8f %.8f %.8f %.8f cm\n", a, b, c, d, e, f);
    for (char* p = matrix_buf; *p; ++p) if (*p == ',') *p = '.';
    out_stream.assign(matrix_buf);
    out_stream.append(content, content_length);
    out_stream += "\nQ\n";
    std::free(content);
    return true;
}

static std::vector<uint8_t> InsertTextToMultiplePagesInternal(WinExtract::WinPdfDocument* doc, const std::map<int, std::vector<WinInsertTextTask>>& pages_tasks, const std::string& fonts_dir, std::function<void(int, int)> progress_cb, int num_threads_opt, bool fit_by_spacing) {
    if (!doc || pages_tasks.empty()) {
        return {};
    }
    auto t_start = std::chrono::high_resolution_clock::now();
    // Global caching to prevent reading fonts 100+ times and causing slowdowns
    std::lock_guard<std::mutex> lock(g_fonts_mutex);
    if (g_fonts_loaded_dir != fonts_dir) {
        if (!g_ft_library && FT_Init_FreeType(&g_ft_library)) {
            return {};
        }
        
        for (int b = 0; b < 2; b++) {
            for (int i = 0; i < 2; i++) {
                g_font_grid[b][i].clear();
                g_full_charset_cache[b][i].clear();
            }
        }
        
        if (!fonts_dir.empty()) {
            ScanFontsDir(fonts_dir, g_ft_library, g_font_grid);
        }

        bool any_font = false;
        for (int b = 0; b < 2; b++) for (int i = 0; i < 2; i++) if (!g_font_grid[b][i].empty()) any_font = true;
        if (!any_font) {
            namespace fs = std::filesystem;
            std::vector<fs::path> builtin_candidates;

            const char* src_file = __FILE__;
            if (src_file && *src_file) {
                fs::path src_path(src_file);
                builtin_candidates.push_back(src_path.parent_path().parent_path() / "fonts");
                builtin_candidates.push_back(src_path.parent_path().parent_path() / "winnerz" / "fonts");
            }
            builtin_candidates.push_back(fs::path("fonts"));
            builtin_candidates.push_back(fs::path("winnerz") / "fonts");

            for (const auto& candidate : builtin_candidates) {
                if (fs::exists(candidate) && fs::is_directory(candidate)) {
                    ScanFontsDir(candidate.string(), g_ft_library, g_font_grid);
                    for (int b = 0; b < 2; b++) for (int i = 0; i < 2; i++) if (!g_font_grid[b][i].empty()) any_font = true;
                    if (any_font) break;
                }
            }
        }

        if (!any_font) {
            std::cerr << "No fonts found in user dir '" << fonts_dir << "' and no built-in fonts available." << std::endl;
            return {};
        }

        for (int b = 0; b < 2; b++) {
            for (int i = 0; i < 2; i++) {
                g_full_charset_cache[b][i].resize(g_font_grid[b][i].size());
                for (size_t f = 0; f < g_font_grid[b][i].size(); ++f) {
                    g_full_charset_cache[b][i][f] = g_font_grid[b][i][f].used_bitmap;
                }
            }
        }
        g_fonts_loaded_dir = fonts_dir;
    } else {
        // Reset per-request mutable state
        for (int b = 0; b < 2; b++) {
            for (int i = 0; i < 2; i++) {
                for (auto& slot : g_font_grid[b][i]) {
                    slot.used_codepoints.clear();
                    slot.gid_to_unicode.clear();
                    if (!slot.used) {
                        slot.used = true;
                        slot.used_bitmap.assign(1114112, 0);
                    } else {
                        // Keep used_bitmap as is, we will clear it before subsetting later if needed.
                        // Actually, we are building a cumulative used_bitmap per slot for the whole document!
                        // So we do NOT clear it here! We just keep it.
                    }
                    slot.subset_data.clear();
                    if (slot.subset_face) { FT_Done_Face(slot.subset_face); slot.subset_face = nullptr; }
                    if (slot.subset_hb_font) { hb_font_destroy(slot.subset_hb_font); slot.subset_hb_font = nullptr; }
                    slot.used = false;
                }
            }
        }
    }
    auto& font_grid = g_font_grid;
    auto& full_charset_cache = g_full_charset_cache;

    // Temporarily point GetFontSlot to use full_charset_cache â€” we do it inline:
    // Re-implement lookup using the saved caches directly.
    auto GetFontSlotFast = [&](const WinInsertTextTask& task, const std::string& task_ff_norm, const std::vector<uint32_t>& utf32, bool* out_full_match = nullptr) -> FontSlot* {
        if (out_full_match) *out_full_match = false;
        if (utf32.empty()) return nullptr;
        int req_b = task.bold ? 1 : 0;
        int req_i = task.italic ? 1 : 0;

        auto check_font_index = [&](int b, int i, size_t f) -> bool {
            const auto& cache = full_charset_cache[b][i][f];
            for (uint32_t cp : utf32) {
                if (cp >= 1114112 || cache[cp] == 0) return false;
            }
            return true;
        };

        auto find_name_in_grid = [&](int b, int i, const std::string& target_norm) -> FontSlot* {
            if (target_norm.empty()) return nullptr;
            for (size_t f = 0; f < font_grid[b][i].size(); ++f) {
                if (!check_font_index(b, i, f)) continue;
                auto& slot = font_grid[b][i][f];
                if (slot.family_name_norm == target_norm) return &slot;
                if (slot.family_name_norm.find(target_norm) != std::string::npos) return &slot;
                if (slot.family_name_norm.size() >= 4 && target_norm.find(slot.family_name_norm) != std::string::npos) return &slot;
            }
            return nullptr;
        };

        auto find_fallback_in_grid = [&](int b, int i) -> FontSlot* {
            for (size_t f = 0; f < font_grid[b][i].size(); ++f) {
                if (!check_font_index(b, i, f)) continue;
                auto& slot = font_grid[b][i][f];
                if (slot.is_safe_fallback) return &slot;
            }
            return nullptr;
        };

        FontSlot* best = nullptr;

        // 1. Strict match: 100% coverage + exact/partial name match
        if (!task_ff_norm.empty()) {
            best = find_name_in_grid(req_b, req_i, task_ff_norm);
            if (!best) {
                for (int b = 0; b < 2; b++) {
                    for (int i = 0; i < 2; i++) {
                        if (b == req_b && i == req_i) continue;
                        best = find_name_in_grid(b, i, task_ff_norm);
                        if (best) break;
                    }
                    if (best) break;
                }
            }
        }

        // 2. Strict match: 100% coverage + safe fallback font
        if (!best) {
            best = find_fallback_in_grid(req_b, req_i);
            if (!best) {
                for (int b = 0; b < 2; b++) {
                    for (int i = 0; i < 2; i++) {
                        if (b == req_b && i == req_i) continue;
                        best = find_fallback_in_grid(b, i);
                        if (best) break;
                    }
                    if (best) break;
                }
            }
        }
        
        // 3. Strict match: 100% coverage + any font
        if (!best) {
            for (int b = 0; b < 2 && !best; b++) {
                for (int i = 0; i < 2 && !best; i++) {
                    for (size_t f = 0; f < font_grid[b][i].size(); ++f) {
                        if (check_font_index(b, i, f)) {
                            best = &font_grid[b][i][f];
                            break;
                        }
                    }
                }
            }
        }

        if (best) {
            if (out_full_match) *out_full_match = true;
            return best;
        }

        // 4. PARTIAL MATCH: If no font has 100% coverage, pick the one with the highest coverage
        if (!best) {
            long long max_score = -1;
            for (int b = 0; b < 2; b++) {
                for (int i = 0; i < 2; i++) {
                    for (size_t f = 0; f < font_grid[b][i].size(); ++f) {
                        const auto& cache = full_charset_cache[b][i][f];
                        long long coverage = 0;
                        for (uint32_t cp : utf32) {
                            if (cp < 1114112 && cache[cp] != 0) coverage++;
                        }
                        if (coverage == 0) continue;

                        long long style_bonus = 0;
                        auto& slot = font_grid[b][i][f];
                        if (!task_ff_norm.empty()) {
                            if (slot.family_name_norm == task_ff_norm) style_bonus += 10000;
                            else if (slot.family_name_norm.find(task_ff_norm) != std::string::npos) style_bonus += 5000;
                            else if (task_ff_norm.find(slot.family_name_norm) != std::string::npos && slot.family_name_norm.size() >= 4) style_bonus += 2500;
                        }
                        if (b == req_b) style_bonus += 100;
                        if (i == req_i) style_bonus += 100;

                        long long score = (coverage * 1000000LL) + style_bonus;
                        if (score > max_score) {
                            max_score = score;
                            best = &font_grid[b][i][f];
                        }
                    }
                }
            }
        }

        // 5. FINAL FALLBACK: No font has even 1 required character, just pick anything based on name or first available
        if (!best) {
            auto find_name_in_grid_no_check = [&](int b, int i, const std::string& target_norm) -> FontSlot* {
                if (target_norm.empty()) return nullptr;
                for (size_t f = 0; f < font_grid[b][i].size(); ++f) {
                    auto& slot = font_grid[b][i][f];
                    if (slot.family_name_norm == target_norm) return &slot;
                    if (slot.family_name_norm.find(target_norm) != std::string::npos) return &slot;
                    if (slot.family_name_norm.size() >= 4 && target_norm.find(slot.family_name_norm) != std::string::npos) return &slot;
                }
                return nullptr;
            };

            if (!task_ff_norm.empty()) {
                best = find_name_in_grid_no_check(req_b, req_i, task_ff_norm);
                if (!best) {
                    for (int b = 0; b < 2; b++) {
                        for (int i = 0; i < 2; i++) {
                            if (b == req_b && i == req_i) continue;
                            best = find_name_in_grid_no_check(b, i, task_ff_norm);
                            if (best) break;
                        }
                        if (best) break;
                    }
                }
            }
            
            if (!best) {
                for (int b = 0; b < 2 && !best; b++) {
                    for (int i = 0; i < 2 && !best; i++) {
                        if (!font_grid[b][i].empty()) best = &font_grid[b][i][0];
                    }
                }
            }
        }

        return best;
    };

    std::map<int, std::vector<FontSlot*>> precomputed_slots;
    std::map<int, std::vector<std::vector<ShapedLine>>> precomputed_shaped_lines;
    std::map<int, std::vector<std::string>> precomputed_latex_streams;
    std::set<FontSlot*> all_used_slots;
    bool has_latex_tasks = false;
    for (const auto& item : pages_tasks) {
        int page_index = item.first;
        WinExtract::WinPageGeometry page_geometry = doc->get_page_geometry(page_index);
        for (const auto& task : item.second) {
            std::string latex_stream;
            if (LooksLikeLatexFormula(task.text) &&
                RenderLatexTask(page_index, page_geometry, task, latex_stream)) {
                precomputed_slots[page_index].push_back(nullptr);
                precomputed_shaped_lines[page_index].emplace_back();
                precomputed_latex_streams[page_index].push_back(std::move(latex_stream));
                has_latex_tasks = true;
                continue;
            }

            auto utf32 = Utf8ToUtf32(task.text);
            
            // Normalize Fullwidth and Typographic characters to ASCII
            // Translation engines sometimes output these which are missing from many fonts.
            NormalizeText(utf32);
            
            std::string task_ff_norm = NormalizeFontName(task.font_family);
            bool primary_full_match = false;
            FontSlot* primary_slot = GetFontSlotFast(task, task_ff_norm, utf32, &primary_full_match);
            precomputed_slots[page_index].push_back(primary_slot);
            if (primary_slot) all_used_slots.insert(primary_slot);
            
            auto tracking_font_selector = [&](const std::vector<uint32_t>& run_utf32) -> FontSlot* {
                FontSlot* slot = nullptr;
                if (primary_full_match && primary_slot) {
                    slot = primary_slot;
                } else {
                    slot = GetFontSlotFast(task, task_ff_norm, run_utf32);
                }
                if (slot) {
                    slot->used = true;
                    for (uint32_t cp : run_utf32) slot->used_codepoints.insert(cp);
                    all_used_slots.insert(slot);
                }
                return slot;
            };
            
            std::string clean_text = Utf32ToUtf8(utf32);
            clean_text.erase(std::remove(clean_text.begin(), clean_text.end(), '\r'), clean_text.end());
            
            std::vector<ShapedLine> task_lines;
            if (task.multiline) {
                std::lock_guard<std::mutex> lock(global_shaping_mutex);
                task_lines = HarfbuzzWordWrap(clean_text, tracking_font_selector, task.font_size, task.x1 - task.x0);
            } else {
                std::lock_guard<std::mutex> lock(global_shaping_mutex);
                task_lines = HarfbuzzWordWrap(clean_text, tracking_font_selector, task.font_size, 1e9f);
            }
            precomputed_shaped_lines[page_index].push_back(std::move(task_lines));
            precomputed_latex_streams[page_index].emplace_back();
        }
    }
    auto t_font_resolve = std::chrono::high_resolution_clock::now();

    // ---- Embed ONLY used font variants as CID fonts ----
    int next_obj_id = doc->get_max_obj_id() + 1;
    std::string all_font_entries;
    std::map<int, std::string> new_objects;

    // Slot aliases: (bold=0,italic=0)â†’RN, (1,0)â†’BN, (0,1)â†’RI, (1,1)â†’BI
    const char* alias_table[2][2] = { {"F_WNZRN", "F_WNZRI"}, {"F_WNZBN", "F_WNZBI"} };
    for (int b = 0; b < 2; b++) {
        for (int i = 0; i < 2; i++) {
            for (size_t f_idx = 0; f_idx < font_grid[b][i].size(); ++f_idx) {
                auto& slot = font_grid[b][i][f_idx];
                if (!slot.used) continue;
                
                bool is_cff = (slot.data.size() >= 4 && slot.data[0] == 'O' && slot.data[1] == 'T' && slot.data[2] == 'T' && slot.data[3] == 'O');
                if (is_cff) {
                    // Acrobat rejects name-keyed CFFs embedded as CIDFontType0.
                    // hb-subset automatically converts name-keyed CFF to CID-keyed CFF.
                    hb_subset_input_t* input = hb_subset_input_create_or_fail();
                    if (input) {
                        // Removed HB_SUBSET_FLAGS_RETAIN_GIDS so HarfBuzz automatically
                        // does layout closure and keeps the GSUB tables in the subset font!
                        hb_set_t* unicodes = hb_subset_input_unicode_set(input);
                        for (uint32_t cp : slot.used_codepoints) {
                            hb_set_add(unicodes, cp);
                        }
                        
                        hb_face_t* source_face = hb_font_get_face(slot.hb_font);
                        hb_face_t* subset_face = hb_subset_or_fail(source_face, input);
                        if (subset_face) {
                            hb_blob_t* blob = hb_face_reference_blob(subset_face);
                            unsigned int length;
                            const char* data_ptr = hb_blob_get_data(blob, &length);
                            slot.subset_data = std::vector<uint8_t>(data_ptr, data_ptr + length);
                            hb_blob_destroy(blob);
                            hb_face_destroy(subset_face);
                        } else {
                            slot.subset_data = slot.data;
                        }
                        hb_subset_input_destroy(input);
                    } else {
                        slot.subset_data = slot.data;
                    }
                } else {
                    // For TTF, full embedding is safe and guarantees compatibility
                    slot.subset_data = slot.data;
                }
                
                if (slot.subset_face == nullptr) {
                    FT_New_Memory_Face(g_ft_library, slot.subset_data.data(), slot.subset_data.size(), 0, &slot.subset_face);
                    if (slot.subset_face) {
                        FT_Set_Pixel_Sizes(slot.subset_face, slot.subset_face->units_per_EM, slot.subset_face->units_per_EM);
                        slot.subset_hb_font = hb_ft_font_create(slot.subset_face, NULL);
                        hb_ft_font_set_funcs(slot.subset_hb_font);
                    }
                }
                
                FT_Face active_face = slot.subset_face ? slot.subset_face : slot.face;
                const char* ps_name_cstr = FT_Get_Postscript_Name(active_face);
                std::string base_font_name = ps_name_cstr ? std::string(ps_name_cstr) : (std::string(alias_table[b][i]) + "_" + std::to_string(f_idx));
                std::replace_if(base_font_name.begin(), base_font_name.end(), [](char c){ return c <= 32 || c > 126 || c == '/' || c == '<' || c == '>' || c == '[' || c == ']' || c == '(' || c == ')'; }, '-');
                
                std::string subset_tag = "";
                for (int t = 0; t < 6; ++t) {
                    subset_tag += (char)('A' + ((f_idx + b + i + t * 7) % 26));
                }
                base_font_name = subset_tag + "+" + base_font_name;
                
                auto [pdf_name, objs] = CreateCIDFontObjects(
                    slot.subset_data, next_obj_id, active_face, base_font_name, slot.gid_to_unicode, slot.subset_hb_font);
                slot.pdf_name    = pdf_name;
                slot.type0_obj_id = next_obj_id + 4;
                next_obj_id += 5;
                for (const auto& kv : objs) new_objects[kv.first] = kv.second;
                all_font_entries += pdf_name + " " + std::to_string(slot.type0_obj_id) + " 0 R ";
            }
        }
    }
    if (has_latex_tasks) {
        const int latex_normal_font_obj = next_obj_id++;
        const int latex_italic_font_obj = next_obj_id++;
        new_objects[latex_normal_font_obj] = std::to_string(latex_normal_font_obj) +
            " 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>\nendobj\n";
        new_objects[latex_italic_font_obj] = std::to_string(latex_italic_font_obj) +
            " 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Times-Italic >>\nendobj\n";
        all_font_entries += "/" LATEXF_PDF_FONT_NORMAL_NAME " " + std::to_string(latex_normal_font_obj) + " 0 R ";
        all_font_entries += "/" LATEXF_PDF_FONT_ITALIC_NAME " " + std::to_string(latex_italic_font_obj) + " 0 R ";
    }
    auto t_font_subset = std::chrono::high_resolution_clock::now();


    std::map<int, std::vector<uint8_t>> pages_streams;
    std::map<int, std::string> updated_objects;

    int total_pages = pages_tasks.size();
    std::atomic<int> pages_processed(0);
    std::mutex output_mutex;
    std::mutex doc_mutex;

    std::vector<std::pair<int, std::vector<WinInsertTextTask>>> task_list(pages_tasks.begin(), pages_tasks.end());
    std::atomic<size_t> current_task{0};

    int num_threads = num_threads_opt;
#ifdef __EMSCRIPTEN__
    num_threads = 1;
#else
    if (num_threads <= 0) num_threads = std::thread::hardware_concurrency();
    if (num_threads <= 0) num_threads = 4;
#endif
    int actual_threads = std::min((int)num_threads, (int)task_list.size());

    auto worker_func = [&]() {
        while (true) {
            size_t i = current_task.fetch_add(1);
            if (i >= task_list.size()) break;
            
            int page_index = task_list[i].first;
            const auto& tasks = task_list[i].second;

            WinExtract::WinPdfObject page_obj;
            WinExtract::WinPageGeometry geo;
            wz_matrix page_ctm;
            wz_matrix inv_ctm;
            
            {
                std::lock_guard<std::mutex> lock(doc_mutex);
                page_obj = doc->read_obj(doc->get_page_id(page_index));
                geo = doc->get_page_geometry(page_index);
            }
            
            std::string page_dict = page_obj.dict;
            page_ctm = ComputePageCTM(geo);
            inv_ctm = wz_invert_matrix(page_ctm);

            // Robust font injection handling inherited and indirect /Resources
            bool font_injected = false;
            int res_node_id = page_obj.id;
            WinExtract::WinPdfObject res_node_obj = page_obj;
            std::string res_dict = page_dict;
            bool is_indirect_res = false;
            int indirect_res_id = -1;

            std::unordered_set<int> visited;
            while (visited.insert(res_node_id).second) {
                size_t res_pos = res_dict.find("/Resources");
                if (res_pos != std::string::npos) {
                    size_t val_start = res_dict.find_first_not_of(" \t\r\n", res_pos + 10);
                    if (val_start != std::string::npos) {
                        if (res_dict[val_start] == '<' && res_dict[val_start+1] == '<') {
                            break; // Found inline /Resources
                        } else if (std::isdigit((unsigned char)res_dict[val_start])) {
                            int ref_id = std::stoi(res_dict.substr(val_start));
                            indirect_res_id = ref_id;
                            is_indirect_res = true;
                            {
                                std::lock_guard<std::mutex> lock(doc_mutex);
                                res_node_obj = doc->read_obj(ref_id);
                            }
                            res_dict = res_node_obj.dict;
                            res_node_id = ref_id;
                            break;
                        }
                    }
                }
                size_t parent_pos = res_dict.find("/Parent");
                if (parent_pos != std::string::npos) {
                    size_t val_start = res_dict.find_first_not_of(" \t\r\n", parent_pos + 7);
                    if (val_start != std::string::npos && std::isdigit((unsigned char)res_dict[val_start])) {
                        int ref_id = std::stoi(res_dict.substr(val_start));
                        res_node_id = ref_id;
                        {
                            std::lock_guard<std::mutex> lock(doc_mutex);
                            res_node_obj = doc->read_obj(ref_id);
                        }
                        res_dict = res_node_obj.dict;
                        continue;
                    }
                }
                break;
            }

            // Now we inject into res_dict
            bool res_dict_modified = false;
            if (is_indirect_res) {
                size_t font_key_pos = res_dict.find("/Font");
                if (font_key_pos != std::string::npos) {
                    size_t val_start = res_dict.find_first_not_of(" \t\r\n", font_key_pos + 5);
                    if (val_start != std::string::npos && res_dict[val_start] == '<' && res_dict[val_start+1] == '<') {
                        size_t fdict_end = find_matching_dict_end(res_dict, val_start);
                        if (fdict_end != std::string::npos) {
                            res_dict.insert(fdict_end, all_font_entries);
                            font_injected = true;
                            res_dict_modified = true;
                        }
                    } else if (val_start != std::string::npos && std::isdigit((unsigned char)res_dict[val_start])) {
                        int font_ref_id = std::stoi(res_dict.substr(val_start));
                        WinExtract::WinPdfObject font_obj;
                        {
                            std::lock_guard<std::mutex> lock(doc_mutex);
                            font_obj = doc->read_obj(font_ref_id);
                        }
                        std::string f_dict = font_obj.dict;
                        size_t f_end = f_dict.rfind(">>");
                        if (f_end != std::string::npos) {
                            f_dict.insert(f_end, all_font_entries);
                            std::lock_guard<std::mutex> lock(output_mutex);
                            updated_objects[font_ref_id] = std::to_string(font_ref_id) + " " + std::to_string(font_obj.gen) + " obj\n" + f_dict + "\nendobj\n";
                            font_injected = true;
                        }
                    }
                }
                if (!font_injected) {
                    size_t endobj = res_dict.rfind(">>");
                    if (endobj != std::string::npos) {
                        res_dict.insert(endobj, " /Font << " + all_font_entries + ">> ");
                        font_injected = true;
                        res_dict_modified = true;
                    }
                }
                if (font_injected && res_dict_modified) {
                    std::lock_guard<std::mutex> lock(output_mutex);
                    updated_objects[indirect_res_id] = std::to_string(res_node_obj.id) + " " + std::to_string(res_node_obj.gen) + " obj\n" + res_dict + "\nendobj\n";
                }
            } else {
                size_t res_pos = res_dict.find("/Resources");
                if (res_pos != std::string::npos) {
                    size_t res_dict_start = res_dict.find("<<", res_pos);
                    if (res_dict_start != std::string::npos) {
                        size_t res_dict_end = find_matching_dict_end(res_dict, res_dict_start);
                        size_t search_end = (res_dict_end != std::string::npos) ? res_dict_end : res_dict.size();
                        size_t font_key_pos = res_dict.find("/Font", res_dict_start);
                        
                        if (font_key_pos != std::string::npos && font_key_pos < search_end) {
                            size_t val_start = res_dict.find_first_not_of(" \t\r\n", font_key_pos + 5);
                            if (val_start != std::string::npos && val_start < search_end && res_dict[val_start] == '<' && res_dict[val_start+1] == '<') {
                                size_t fdict_end = find_matching_dict_end(res_dict, val_start);
                                if (fdict_end != std::string::npos) {
                                    res_dict.insert(fdict_end, all_font_entries);
                                    font_injected = true;
                                    res_dict_modified = true;
                                }
                            } else if (val_start != std::string::npos && val_start < search_end && std::isdigit((unsigned char)res_dict[val_start])) {
                                int font_ref_id = std::stoi(res_dict.substr(val_start));
                                WinExtract::WinPdfObject font_obj;
                                {
                                    std::lock_guard<std::mutex> lock(doc_mutex);
                                    font_obj = doc->read_obj(font_ref_id);
                                }
                                std::string f_dict = font_obj.dict;
                                size_t f_end = f_dict.rfind(">>");
                                if (f_end != std::string::npos) {
                                    f_dict.insert(f_end, all_font_entries);
                                    std::lock_guard<std::mutex> lock(output_mutex);
                                    updated_objects[font_ref_id] = std::to_string(font_ref_id) + " " + std::to_string(font_obj.gen) + " obj\n" + f_dict + "\nendobj\n";
                                    font_injected = true;
                                }
                            }
                        }
                        if (!font_injected && res_dict_end != std::string::npos) {
                            res_dict.insert(res_dict_end, " /Font << " + all_font_entries + ">> ");
                            font_injected = true;
                            res_dict_modified = true;
                        }
                    }
                } else {
                    size_t endobj = page_dict.rfind(">>");
                    if (endobj != std::string::npos) {
                        page_dict.insert(endobj, " /Resources << /Font << " + all_font_entries + ">> >> ");
                        font_injected = true;
                        res_dict_modified = true;
                    }
                }
                
                if (font_injected && res_dict_modified) {
                    if (res_node_id == page_obj.id) {
                        page_dict = res_dict;
                    } else {
                        std::lock_guard<std::mutex> lock(output_mutex);
                        updated_objects[res_node_id] = std::to_string(res_node_obj.id) + " " + std::to_string(res_node_obj.gen) + " obj\n" + res_dict + "\nendobj\n";
                    }
                }
            }

            std::string updated_obj_str = std::to_string(page_obj.id) + " " + std::to_string(page_obj.gen) + " obj\n" + page_dict + "\nendobj\n";

            std::string page_stream;
            page_stream += "q\n";
            // Reset all text state parameters to isolate from previous content streams
            page_stream += "0 Tc 0 Tw 100 Tz 0 TL 0 Tr 0 Ts\n";

            const std::vector<FontSlot*>& p_slots = precomputed_slots[page_index];
            const auto& page_precomputed_lines = precomputed_shaped_lines[page_index];
            const auto& page_latex_streams = precomputed_latex_streams[page_index];
            const size_t num_tasks = tasks.size();

            // Pre-pass cho fit_by_spacing (CHỈ áp dụng trong phạm vi từng trang):
            // 1. Mở rộng dòng ngắn tới đúng mép phải thật của cột (chặn trước blocker dải cột).
            // 2. Gom các dòng cùng (font, bold, italic, màu, round(size * 2)).
            // 3. Lấy dòng có line spacing (safe_w / natural_w) thấp nhất -> giảm ĐỀU
            //    cỡ chữ cả nhóm theo bảng bậc (spacing càng thấp giảm càng lớn).
            std::vector<float> fit_effective_w(num_tasks, 0.0f);
            std::vector<float> fit_group_fs(num_tasks, 0.0f);
            std::vector<bool> fit_grouped(num_tasks, false);

            if (fit_by_spacing && num_tasks > 0) {
                std::vector<float> natural_w(num_tasks, 0.0f);
                std::vector<bool> eligible(num_tasks, false);

                for (size_t i = 0; i < num_tasks; ++i) {
                    const auto& t = tasks[i];
                    const float lw = t.layout_width > 0.0f ? t.layout_width : (t.x1 - t.x0);
                    fit_effective_w[i] = lw;
                    if (t.multiline || std::abs(t.rotation) >= 0.5f || lw <= 0.0f || t.font_size <= 0.0f) continue;
                    if (i >= p_slots.size() || !p_slots[i]) continue;
                    if (i >= page_precomputed_lines.size() || page_precomputed_lines[i].empty()) continue;
                    if (i < page_latex_streams.size() && !page_latex_streams[i].empty()) continue;
                    float tw = 0.0f;
                    for (const auto& ln : page_precomputed_lines[i]) tw += ln.width;
                    if (tw <= 0.0f) continue;
                    natural_w[i] = tw;
                    eligible[i] = true;
                }

                // Step 1: Mở rộng dòng ngắn tới mép phải thật của cột, khóa cứng trước blocker dải cột
                for (size_t i = 0; i < num_tasks; ++i) {
                    if (!eligible[i]) continue;
                    const auto& t = tasks[i];
                    const float lw = t.layout_width > 0.0f ? t.layout_width : (t.x1 - t.x0);

                    float col_max_x1 = t.x1;
                    for (size_t oi = 0; oi < num_tasks; ++oi) {
                        if (oi == i || !eligible[oi]) continue;
                        const auto& o = tasks[oi];
                        const float v_gap = std::max(0.0f, std::max(t.y0 - o.y1, o.y0 - t.y1));
                        const float max_fs = std::max(t.font_size, o.font_size);
                        const bool near_vert = v_gap <= 6.0f * max_fs;
                        const bool same_left = std::abs(o.x0 - t.x0) <= 1.0f * max_fs;
                        const bool same_size = std::abs(o.font_size - t.font_size) <= 1.0f;
                        if (near_vert && same_left && same_size && o.x1 > col_max_x1) {
                            col_max_x1 = o.x1;
                        }
                    }

                    float nearest_blocker = 1e9f;
                    bool has_blocker = false;
                    for (size_t oi = 0; oi < num_tasks; ++oi) {
                        if (oi == i) continue;
                        const auto& o = tasks[oi];
                        if (o.text.empty()) continue;
                        const bool same_band = !(o.y1 <= t.y0 - 2.0f * t.font_size || o.y0 >= t.y1 + 2.0f * t.font_size);
                        if (same_band && o.x0 >= t.x1 - 0.5f && o.x0 < nearest_blocker) {
                            nearest_blocker = o.x0;
                            has_blocker = true;
                        }
                    }

                    float max_x1 = col_max_x1;
                    if (has_blocker) {
                        max_x1 = std::min(max_x1, nearest_blocker - 8.0f);
                    }

                    constexpr float MIN_GAP_SAFE_W_RATIO = 0.70f;
                    const float allowed_w = std::max(0.0f, max_x1 - t.x0);
                    fit_effective_w[i] = std::max(lw * MIN_GAP_SAFE_W_RATIO, allowed_w);
                }

                // Step 2: Gom nhóm theo style trên trang hiện tại
                using StyleKey = std::tuple<std::string, bool, int, int, int, int>;
                std::map<StyleKey, std::vector<size_t>> style_groups;
                for (size_t i = 0; i < num_tasks; ++i) {
                    if (!eligible[i]) continue;
                    const auto& t = tasks[i];
                    FontSlot* slot = p_slots[i];
                    const std::string style_font = (slot && !slot->family_name_norm.empty())
                        ? slot->family_name_norm
                        : NormalizeFontName(t.font_family);
                    const int size_half_pt = static_cast<int>(std::lround(t.font_size * 2.0f));
                    StyleKey key{style_font, t.bold, t.r, t.g, t.b, size_half_pt};
                    style_groups[key].push_back(i);
                }

                // =================================================================
                // THÔNG SỐ DUY NHẤT BẠN CẦN CHỈNH:
                //   MIN_SPACING     = ngưỡng spacing thấp nhất còn dễ chịu (0.90 ~ 0.94 đẹp nhất)
                //   MIN_GROUP_RATIO = sàn bảo vệ không cho hạ quá nhỏ (vd 0.70 = tối đa -30%)
                // =================================================================
                constexpr float MIN_SPACING     = 0.92f;
                constexpr float MIN_GROUP_RATIO = 0.70f;
                constexpr float MIN_ABS_FS      = 6.0f;

                for (const auto& entry : style_groups) {
                    const auto& members = entry.second;
                    if (members.empty()) continue;

                    float group_base_fs = tasks[members[0]].font_size;
                    for (size_t idx : members) {
                        if (tasks[idx].font_size < group_base_fs) {
                            group_base_fs = tasks[idx].font_size;
                        }
                    }

                    // Dò dòng chặt nhất trong nhóm (bỏ qua box quá ngắn < 6em)
                    const float min_sample_w = group_base_fs * 6.0f;
                    float max_effective_fs = 1e9f;

                    for (size_t idx : members) {
                        if (fit_effective_w[idx] < min_sample_w) continue;
                        const float t_fs = tasks[idx].font_size;
                        if (t_fs <= 0.0f || natural_w[idx] <= 0.0f) continue;

                        const float w_per_pt = natural_w[idx] / t_fs;
                        if (w_per_pt <= 0.0f) continue;

                        const float allowed_eff_fs = fit_effective_w[idx] / w_per_pt;
                        if (allowed_eff_fs < max_effective_fs) {
                            max_effective_fs = allowed_eff_fs;
                        }
                    }

                    const float floor_fs = std::min(group_base_fs, std::max(MIN_ABS_FS, group_base_fs * MIN_GROUP_RATIO));
                    float group_fs = group_base_fs;

                    // Nếu dòng chặt nhất có spacing < MIN_SPACING -> hạ group_fs ĐÚNG VỪA ĐỦ để nó >= MIN_SPACING
                    if (max_effective_fs < 1e8f && max_effective_fs < group_base_fs * MIN_SPACING) {
                        group_fs = std::floor((max_effective_fs / MIN_SPACING) * 4.0f) * 0.25f;
                        group_fs = std::clamp(group_fs, floor_fs, group_base_fs);
                    }

                    // Áp ĐÚNG 1 cỡ chữ group_fs cho toàn bộ dòng cùng style trên trang này
                    for (size_t idx : members) {
                        fit_group_fs[idx] = group_fs;
                        fit_grouped[idx] = true;
                    }
                }
            }

            size_t task_idx = 0;

            for (const auto& task : tasks) {
                const float axis_bbox_w = task.x1 - task.x0;
                const float axis_bbox_h = task.y1 - task.y0;
                const float layout_w = task.layout_width > 0.0f ? task.layout_width : axis_bbox_w;
                const float layout_h = task.layout_height > 0.0f ? task.layout_height : axis_bbox_h;
                float bbox_w = layout_w;
                float bbox_h = layout_h;
                size_t cur_task_idx = task_idx++;
                if (cur_task_idx < page_latex_streams.size() && !page_latex_streams[cur_task_idx].empty()) {
                    page_stream += page_latex_streams[cur_task_idx];
                    continue;
                }
                FontSlot* slot = (cur_task_idx < p_slots.size()) ? p_slots[cur_task_idx] : nullptr;
                if (bbox_w <= 0 || bbox_h <= 0 || !slot) continue;

                const std::string& cur_font_name = slot->pdf_name;
                float fs = task.font_size;
                if (cur_task_idx >= page_precomputed_lines.size()) continue;
                const std::vector<ShapedLine>& lines = page_precomputed_lines[cur_task_idx];
                if (lines.empty()) continue;

                float spacing_ratio = 1.0f;
                float fs_scale = 1.0f;
                const float target_w = (fit_by_spacing && cur_task_idx < fit_effective_w.size() && fit_effective_w[cur_task_idx] > 0.0f)
                    ? fit_effective_w[cur_task_idx] : bbox_w;

                if (!task.multiline) {
                    float total_w = 0.0f;
                    for (const auto& ln : lines) total_w += ln.width;

                    if (fit_by_spacing && cur_task_idx < fit_grouped.size() && fit_grouped[cur_task_idx]) {
                        // Giữ CỨNG group_fs đồng nhất cho mọi dòng trong nhóm trên trang này
                        fs = fit_group_fs[cur_task_idx];
                        fs_scale = (task.font_size > 0.0f) ? (fs / task.font_size) : 1.0f;

                        // Nếu 1 dòng vẫn hơi dư sau khi đã hạ đều group_fs -> chỉ nén nhẹ spacing_ratio,
                        // KHÔNG hạ thêm font_size riêng lẻ để tránh cảnh dòng to dòng nhỏ!
                        const float scaled_total_w = total_w * fs_scale;
                        if (scaled_total_w > target_w && scaled_total_w > 0.0f) {
                            spacing_ratio = target_w / scaled_total_w;
                        }
                    } else if (total_w > target_w && total_w > 0.0f) {
                        if (fit_by_spacing) {
                            spacing_ratio = target_w / total_w;
                        } else {
                            fs_scale = target_w / total_w;
                            fs = fs * fs_scale;
                        }
                    }
                }

                auto to_pdf = [&inv_ctm](float xi, float yi) -> std::pair<float, float> {
                    return { xi * inv_ctm.a + yi * inv_ctm.c + inv_ctm.e, xi * inv_ctm.b + yi * inv_ctm.d + inv_ctm.f };
                };

                float ascender_ratio = 0.8f;
                FT_Face face = nullptr;
                if (slot) {
                    face = slot->subset_face ? slot->subset_face : slot->face;
                    if (face && face->units_per_EM > 0) {
                        ascender_ratio = (float)face->ascender / (float)face->units_per_EM;
                    }
                }
                const bool text_rotated = std::abs(task.rotation) >= 0.5f;
                const float rotation_radians = task.rotation * 3.14159265358979323846f / 180.0f;
                const float rotation_cos = std::cos(rotation_radians);
                const float rotation_sin = std::sin(rotation_radians);
                const float text_center_x = (task.x0 + task.x1) * 0.5f;
                const float text_center_y = (task.y0 + task.y1) * 0.5f;
                const float text_origin_x = text_rotated ? 0.0f : task.x0;
                const float text_origin_y = text_rotated ? 0.0f : task.y0;
                float leading = layout_h - fs;
                float baseline_y_img = text_origin_y + (leading > 0 ? leading / 2.0f : 0.0f) + fs * ascender_ratio;
                if (baseline_y_img > text_origin_y + layout_h) baseline_y_img = text_origin_y + layout_h;

                auto text_to_page = [&](float x, float y) -> std::pair<float, float> {
                    if (!text_rotated) return {x, y};
                    const float local_x = x - layout_w * 0.5f;
                    const float local_y = y - layout_h * 0.5f;
                    return {
                        text_center_x + local_x * rotation_cos - local_y * rotation_sin,
                        text_center_y + local_x * rotation_sin + local_y * rotation_cos
                    };
                };

                auto sanitize_commas = [](char* buf) {
                    for (char* p = buf; *p; ++p) {
                        if (*p == ',') *p = '.';
                    }
                };

                page_stream += "BT\n";
                std::string active_font_name = "";

                char color_buf[64];
                snprintf(color_buf, sizeof(color_buf), "%.3f %.3f %.3f rg\n", task.r / 255.0f, task.g / 255.0f, task.b / 255.0f);
                sanitize_commas(color_buf);
                page_stream += color_buf;

                bool synth_italic = task.italic && !slot->is_italic;
                bool synth_bold = task.bold && !slot->is_bold;

                if (synth_bold) {
                    page_stream += "2 Tr\n";
                    char stroke_color[64];
                    snprintf(stroke_color, sizeof(stroke_color), "%.3f %.3f %.3f RG\n", task.r / 255.0f, task.g / 255.0f, task.b / 255.0f);
                    sanitize_commas(stroke_color);
                    page_stream += stroke_color;
                    char lw_buf[64];
                    snprintf(lw_buf, sizeof(lw_buf), "%.4f w\n", fs * 0.03f);
                    sanitize_commas(lw_buf);
                    page_stream += lw_buf;
                }

                float skew = synth_italic ? 0.2125f : 0.0f;

                bool is_rtl_line = false;
                for (unsigned char c : task.text) {
                    if (c >= 0xD8) {
                        std::vector<uint32_t> utf32 = Utf8ToUtf32(task.text);
                        for (uint32_t cp : utf32) {
                            int bc = ucdn_get_bidi_class(cp);
                            if (bc == UCDN_BIDI_CLASS_R || bc == UCDN_BIDI_CLASS_AL || bc == UCDN_BIDI_CLASS_RLE || bc == UCDN_BIDI_CLASS_RLO) {
                                is_rtl_line = true;
                                break;
                            }
                        }
                        break;
                    }
                }

                float cur_y_img = baseline_y_img;
                for (const auto& line : lines) {
                    float cur_x_img = text_rotated ? 0.0f : task.x0;
                    if (is_rtl_line && line.width < bbox_w) {
                        cur_x_img = text_rotated ? layout_w - line.width : task.x1 - line.width;
                    }
                    
                    // Sửa dòng bẫy: chỉ override cho task.multiline, và dùng scaled_line_w vs target_w
                    float line_spacing_ratio = spacing_ratio;
                    if (fit_by_spacing && task.multiline) {
                        const float scaled_line_w = line.width * fs_scale;
                        if (scaled_line_w > target_w && scaled_line_w > 0.0f) {
                            line_spacing_ratio = target_w / scaled_line_w;
                        }
                    }

                    float text_matrix_a = line_spacing_ratio;
                    float text_matrix_b = 0.0f;
                    float text_matrix_c = skew;
                    float text_matrix_d = 1.0f;
                    if (text_rotated) {
                        float pdf_dir_x = inv_ctm.a * rotation_cos + inv_ctm.c * rotation_sin;
                        float pdf_dir_y = inv_ctm.b * rotation_cos + inv_ctm.d * rotation_sin;
                        const float direction_length = std::sqrt(pdf_dir_x * pdf_dir_x + pdf_dir_y * pdf_dir_y);
                        if (direction_length > 0.0f) {
                            pdf_dir_x /= direction_length;
                            pdf_dir_y /= direction_length;
                        }
                        text_matrix_a = line_spacing_ratio * pdf_dir_x;
                        text_matrix_b = line_spacing_ratio * pdf_dir_y;
                        text_matrix_c = skew * pdf_dir_x - pdf_dir_y;
                        text_matrix_d = skew * pdf_dir_y + pdf_dir_x;
                    }

                    for (const auto& g : line.glyphs) {
                        float xi = cur_x_img + g.x_offset * fs_scale;
                        float yi = cur_y_img + g.y_offset * fs_scale;

                        auto [page_x, page_y] = text_to_page(xi, yi);
                        auto [xp, yp] = to_pdf(page_x, page_y);

                        std::string g_font = (g.slot && !g.slot->pdf_name.empty()) ? g.slot->pdf_name : (g.font_pdf_name && !g.font_pdf_name->empty() ? *g.font_pdf_name : cur_font_name);
                        if (g_font != active_font_name) {
                            char font_buf[128];
                            snprintf(font_buf, sizeof(font_buf), "%s %.3f Tf\n", g_font.c_str(), fs);
                            sanitize_commas(font_buf);
                            page_stream += font_buf;
                            active_font_name = g_font;
                        }

                        char tm_buf[160];
                        snprintf(tm_buf, sizeof(tm_buf), "%.4f %.4f %.4f %.4f %.3f %.3f Tm\n",
                                 text_matrix_a, text_matrix_b, text_matrix_c, text_matrix_d, xp, yp);
                        sanitize_commas(tm_buf);
                        page_stream += tm_buf;
                        page_stream += create_hex_string_single(g.id) + " Tj\n";
                        cur_x_img += g.x_advance * fs_scale * line_spacing_ratio;
                    }
                    cur_y_img += fs * 1.2f;
                }

                if (synth_bold) {
                    page_stream += "0 Tr\n";
                }
                page_stream += "ET\n";
            }
            
            page_stream += "Q\n";
            std::vector<uint8_t> stream_data(page_stream.begin(), page_stream.end());
            std::vector<uint8_t> compressed_stream = compress_zlib(stream_data);

            {
                std::lock_guard<std::mutex> lock(output_mutex);
                updated_objects[page_obj.id] = updated_obj_str;
                pages_streams[page_index] = std::move(compressed_stream);
            }
            
            int processed = ++pages_processed;
            if (progress_cb) progress_cb(processed, total_pages);
        }
    };

    if (actual_threads <= 1) {
        worker_func();
    } else {
        std::vector<std::thread> threads;
        for (int t = 0; t < actual_threads; ++t) {
            threads.emplace_back(worker_func);
        }
        for (auto& th : threads) {
            if (th.joinable()) th.join();
        }
    }
    auto t_pages_loop = std::chrono::high_resolution_clock::now();

    // Cleanup all font slots per-request mutated data only
    for (int b = 0; b < 2; b++) {
        for (int i = 0; i < 2; i++) {
            for (auto& slot : font_grid[b][i]) {
                slot.used_codepoints.clear();
                slot.gid_to_unicode.clear();
                if (slot.subset_hb_font) { hb_font_destroy(slot.subset_hb_font); slot.subset_hb_font = nullptr; }
                if (slot.subset_face) { FT_Done_Face(slot.subset_face); slot.subset_face = nullptr; }
                slot.subset_data.clear();
                slot.used = false;
            }
        }
    }
    // Do NOT FT_Done_FreeType(g_ft_library) because we cache fonts globally

    // Call save_incremental_update on WinPdfDocument
    // We already added new_objects, we just need to use save_multiple_pages_content_incremental_to_bytes logic but extended.
    // Wait, save_incremental_update handles both updated and new objects!
    // But it doesn't automatically create stream objects for pages_streams. We need to do it here.

    // stream_start_id: right after all font objects (next_obj_id already advanced past them)
    int stream_start_id = next_obj_id;
    
    // Create global q and Q streams to wrap original contents and isolate their CTM state.
    // Adding extra newlines ensures safe concatenation if the previous stream lacked a trailing separator.
    int q_stream_id = stream_start_id++;
    new_objects[q_stream_id] = std::to_string(q_stream_id) + " 0 obj\n<< /Length 3 >>\nstream\n\nq\n\nendstream\nendobj\n";
    
    int Q_stream_id = stream_start_id++;
    new_objects[Q_stream_id] = std::to_string(Q_stream_id) + " 0 obj\n<< /Length 3 >>\nstream\n\nQ\n\nendstream\nendobj\n";

    for (const auto& item : pages_streams) {
        int page_index = item.first;
        WinExtract::WinPdfObject page_obj = doc->read_obj(doc->get_page_id(page_index));
        int stream_id = stream_start_id++;
        std::string stream_content = std::to_string(stream_id) + " 0 obj\n<< /Filter /FlateDecode /Length " + std::to_string(item.second.size()) + " >>\nstream\n";
        stream_content.append(reinterpret_cast<const char*>(item.second.data()), item.second.size());
        stream_content += "\nendstream\nendobj\n";
        new_objects[stream_id] = stream_content;
        
        // Update the page dictionary to wrap existing contents in q...Q and append new stream
        std::string dict = updated_objects[page_obj.id];
        size_t contents_pos = dict.find("/Contents");
        if (contents_pos != std::string::npos) {
            size_t value_start = dict.find_first_not_of(" \t\r\n", contents_pos + 9);
            if (value_start != std::string::npos) {
                if (dict[value_start] == '[') {
                    // It's an array: [ old1 old2 ] -> [ q_stream old1 old2 Q_stream new_stream ]
                    size_t array_end = dict.find("]", value_start);
                    if (array_end != std::string::npos) {
                        dict.insert(array_end, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ");
                        dict.insert(value_start + 1, " " + std::to_string(q_stream_id) + " 0 R ");
                    }
                } else {
                    // It's a single reference: 5 0 R
                    size_t r_pos = dict.find(" R", value_start);
                    if (r_pos != std::string::npos) {
                        int ref_id = std::stoi(dict.substr(value_start));
                        WinExtract::WinPdfObject ref_obj;
                        {
                            std::lock_guard<std::mutex> lock(doc_mutex);
                            ref_obj = doc->read_obj(ref_id);
                        }
                        size_t first_non_ws = ref_obj.dict.find_first_not_of(" \t\r\n");
                        if (first_non_ws != std::string::npos && ref_obj.dict[first_non_ws] == '[') {
                            // The referenced object is an array! Modify the array object directly.
                            std::string arr_dict = ref_obj.dict;
                            size_t array_end = arr_dict.find("]", first_non_ws);
                            if (array_end != std::string::npos) {
                                arr_dict.insert(array_end, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ");
                                arr_dict.insert(first_non_ws + 1, " " + std::to_string(q_stream_id) + " 0 R ");
                                std::lock_guard<std::mutex> lock(output_mutex);
                                updated_objects[ref_id] = std::to_string(ref_id) + " " + std::to_string(ref_obj.gen) + " obj\n" + arr_dict + "\nendobj\n";
                            }
                        } else {
                            // It's a stream object. Safe to wrap in the page dict.
                            dict.insert(r_pos + 2, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ]");
                            dict.insert(value_start, "[ " + std::to_string(q_stream_id) + " 0 R ");
                        }
                    }
                }
            }
        } else {
            dict.insert(dict.rfind(">>"), " /Contents " + std::to_string(stream_id) + " 0 R ");
        }
        updated_objects[page_obj.id] = dict;
    }
    auto t_dict_update = std::chrono::high_resolution_clock::now();

    auto result = doc->save_incremental_update(updated_objects, new_objects);
    auto t_end = std::chrono::high_resolution_clock::now();
    
    std::cout << "C++ Profiling:\n";
    std::cout << "  Font Resolve: " << std::chrono::duration<double>(t_font_resolve - t_start).count() << "s\n";
    std::cout << "  Font Subset : " << std::chrono::duration<double>(t_font_subset - t_font_resolve).count() << "s\n";
    std::cout << "  Pages Loop  : " << std::chrono::duration<double>(t_pages_loop - t_font_subset).count() << "s\n";
    std::cout << "  Dict Update : " << std::chrono::duration<double>(t_dict_update - t_pages_loop).count() << "s\n";
    std::cout << "  Save Increm : " << std::chrono::duration<double>(t_end - t_dict_update).count() << "s\n";
    
    return result;
}

std::vector<uint8_t> InsertTextToMultiplePages(WinExtract::WinPdfDocument* doc, const std::map<int, std::vector<WinInsertTextTask>>& pages_tasks, const std::string& fonts_dir, std::function<void(int, int)> progress_cb, int num_threads_opt) {
    return InsertTextToMultiplePagesInternal(doc, pages_tasks, fonts_dir, progress_cb, num_threads_opt, false);
}

std::vector<uint8_t> InsertTextToMultiplePagesFitSpacing(WinExtract::WinPdfDocument* doc, const std::map<int, std::vector<WinInsertTextTask>>& pages_tasks, const std::string& fonts_dir, std::function<void(int, int)> progress_cb, int num_threads_opt) {
    return InsertTextToMultiplePagesInternal(doc, pages_tasks, fonts_dir, progress_cb, num_threads_opt, true);
}
std::vector<uint8_t> InsertRectsToMultiplePages(WinExtract::WinPdfDocument* doc, const std::map<int, std::vector<WinInsertRectTask>>& pages_tasks, std::function<void(int, int)> progress_cb, int num_threads_opt) {
    std::mutex doc_mutex;
    std::mutex output_mutex;
    std::map<int, std::string> updated_objects;
    std::map<int, std::string> new_objects;
    std::map<int, std::string> pages_streams; // using strings directly for uncompressed streams

    auto t_start = std::chrono::high_resolution_clock::now();

    // 1. Prepare raw content stream for each page
    for (const auto& item : pages_tasks) {
        int page_index = item.first;
        const auto& tasks = item.second;
        if (tasks.empty()) continue;

        WinExtract::WinPageGeometry geo;
        {
            std::lock_guard<std::mutex> lock(doc_mutex);
            geo = doc->get_page_geometry(page_index);
        }
        wz_matrix page_ctm = ComputePageCTM(geo);
        wz_matrix inv_ctm = wz_invert_matrix(page_ctm);

        auto to_pdf = [&inv_ctm](float xi, float yi) -> std::pair<float, float> {
            return { xi * inv_ctm.a + yi * inv_ctm.c + inv_ctm.e, xi * inv_ctm.b + yi * inv_ctm.d + inv_ctm.f };
        };

        std::string stream_content;
        for (const auto& rect : tasks) {
            float r = std::max(0, std::min(255, rect.r)) / 255.0f;
            float g = std::max(0, std::min(255, rect.g)) / 255.0f;
            float b = std::max(0, std::min(255, rect.b)) / 255.0f;

            auto [pdf_x0, pdf_y0] = to_pdf(rect.x0, rect.y1); 
            auto [pdf_x1, pdf_y1] = to_pdf(rect.x1, rect.y0); 

            float x = std::min(pdf_x0, pdf_x1);
            float y = std::min(pdf_y0, pdf_y1);
            float w = std::abs(pdf_x1 - pdf_x0);
            float h = std::abs(pdf_y1 - pdf_y0);

            char buf[128];
            snprintf(buf, sizeof(buf), "%.3f %.3f %.3f rg\n%.3f %.3f %.3f %.3f re\nf\n", r, g, b, x, y, w, h);
            stream_content += buf;
        }
        
        pages_streams[page_index] = stream_content;
        if (progress_cb) progress_cb(page_index, static_cast<int>(pages_tasks.size()));
    }

    auto t_pages_loop = std::chrono::high_resolution_clock::now();

    int next_obj_id = doc->get_max_obj_id() + 1;
    int stream_start_id = next_obj_id;
    
    // Create global q and Q streams to wrap original contents
    int q_stream_id = stream_start_id++;
    new_objects[q_stream_id] = std::to_string(q_stream_id) + " 0 obj\n<< /Length 3 >>\nstream\n\nq\n\nendstream\nendobj\n";
    
    int Q_stream_id = stream_start_id++;
    new_objects[Q_stream_id] = std::to_string(Q_stream_id) + " 0 obj\n<< /Length 3 >>\nstream\n\nQ\n\nendstream\nendobj\n";

    for (const auto& item : pages_streams) {
        int page_index = item.first;
        WinExtract::WinPdfObject page_obj = doc->read_obj(doc->get_page_id(page_index));
        int stream_id = stream_start_id++;
        
        std::string stream_content = std::to_string(stream_id) + " 0 obj\n<< /Length " + std::to_string(item.second.size()) + " >>\nstream\n";
        stream_content.append(item.second);
        stream_content += "\nendstream\nendobj\n";
        new_objects[stream_id] = stream_content;
        
        std::string dict = page_obj.dict; // Need to fetch dict if updated_objects doesn't have it.
        size_t contents_pos = dict.find("/Contents");
        if (contents_pos != std::string::npos) {
            size_t value_start = dict.find_first_not_of(" \t\r\n", contents_pos + 9);
            if (value_start != std::string::npos) {
                if (dict[value_start] == '[') {
                    size_t array_end = dict.find("]", value_start);
                    if (array_end != std::string::npos) {
                        dict.insert(array_end, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ");
                        dict.insert(value_start + 1, " " + std::to_string(q_stream_id) + " 0 R ");
                    }
                } else {
                    size_t r_pos = dict.find(" R", value_start);
                    if (r_pos != std::string::npos) {
                        int ref_id = std::stoi(dict.substr(value_start));
                        WinExtract::WinPdfObject ref_obj = doc->read_obj(ref_id);
                        size_t first_non_ws = ref_obj.dict.find_first_not_of(" \t\r\n");
                        if (first_non_ws != std::string::npos && ref_obj.dict[first_non_ws] == '[') {
                            std::string arr_dict = ref_obj.dict;
                            size_t array_end = arr_dict.find("]", first_non_ws);
                            if (array_end != std::string::npos) {
                                arr_dict.insert(array_end, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ");
                                arr_dict.insert(first_non_ws + 1, " " + std::to_string(q_stream_id) + " 0 R ");
                                updated_objects[ref_id] = std::to_string(ref_id) + " " + std::to_string(ref_obj.gen) + " obj\n" + arr_dict + "\nendobj\n";
                            }
                        } else {
                            dict.insert(r_pos + 2, " " + std::to_string(Q_stream_id) + " 0 R " + std::to_string(stream_id) + " 0 R ]");
                            dict.insert(value_start, "[ " + std::to_string(q_stream_id) + " 0 R ");
                        }
                    }
                }
            }
        } else {
            dict.insert(dict.rfind(">>"), " /Contents " + std::to_string(stream_id) + " 0 R ");
        }
        updated_objects[page_obj.id] = std::to_string(page_obj.id) + " " + std::to_string(page_obj.gen) + " obj\n" + dict + "\nendobj\n";
    }
    
    auto t_dict_update = std::chrono::high_resolution_clock::now();
    auto result = doc->save_incremental_update(updated_objects, new_objects);
    auto t_end = std::chrono::high_resolution_clock::now();
    
    std::cout << "Rect Insert Profiling:\n";
    std::cout << "  Streams Gen : " << std::chrono::duration<double>(t_pages_loop - t_start).count() << "s\n";
    std::cout << "  Dict Update : " << std::chrono::duration<double>(t_dict_update - t_pages_loop).count() << "s\n";
    std::cout << "  Save Increm : " << std::chrono::duration<double>(t_end - t_dict_update).count() << "s\n";
    
    return result;
}
struct CachedMeasureFace {
    FT_Face face = nullptr;
    hb_font_t* hb_font = nullptr;
    float upem = 1000.0f;
};
static std::mutex g_measure_cache_mutex;
static FT_Library g_measure_ft_library = nullptr;
static std::unordered_map<std::string, CachedMeasureFace> g_measure_faces;

float MeasureTextWidth(const std::string& text, const std::string& font_path, float font_size, bool is_bold, bool is_italic) {
#ifndef WINEXTRACT_USE_FREETYPE
    return 0.0f;
#else
    if (text.empty() || font_path.empty() || font_size <= 0.0f) return 0.0f;
    std::lock_guard<std::mutex> lock(g_measure_cache_mutex);

    if (!g_measure_ft_library) {
        if (FT_Init_FreeType(&g_measure_ft_library)) return 0.0f;
    }

    auto it = g_measure_faces.find(font_path);
    if (it == g_measure_faces.end()) {
        CachedMeasureFace cached;
        if (FT_New_Face(g_measure_ft_library, font_path.c_str(), 0, &cached.face) != 0) {
            return 0.0f;
        }
        cached.upem = cached.face->units_per_EM > 0 ? (float)cached.face->units_per_EM : 1000.0f;
        FT_Set_Pixel_Sizes(cached.face, (FT_UInt)cached.upem, (FT_UInt)cached.upem);
        cached.hb_font = hb_ft_font_create(cached.face, NULL);
        if (!cached.hb_font) {
            FT_Done_Face(cached.face);
            return 0.0f;
        }
        hb_ft_font_set_funcs(cached.hb_font);
        it = g_measure_faces.emplace(font_path, cached).first;
    }

    const CachedMeasureFace& cached = it->second;
    hb_buffer_t* hb_buffer = hb_buffer_create();
    hb_buffer_add_utf8(hb_buffer, text.c_str(), -1, 0, -1);
    hb_buffer_guess_segment_properties(hb_buffer);
    
    hb_shape(cached.hb_font, hb_buffer, NULL, 0);

    unsigned int glyph_count;
    hb_glyph_position_t* glyph_pos = hb_buffer_get_glyph_positions(hb_buffer, &glyph_count);
    
    float total_advance = 0.0f;
    for (unsigned int i = 0; i < glyph_count; ++i) {
        total_advance += glyph_pos[i].x_advance;
    }
    hb_buffer_destroy(hb_buffer);

    float total_width = (total_advance / (cached.upem * 64.0f)) * font_size;
    return total_width;
#endif
}

} // namespace Winnerz
#endif