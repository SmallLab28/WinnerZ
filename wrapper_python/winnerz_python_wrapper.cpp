#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <cmath>
#include <limits>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include "../include/stb/base64.hpp"

#if defined(__has_include)
#if __has_include(<pybind11/pybind11.h>) && __has_include(<pybind11/stl.h>)
#define WINNERZ_PYBIND_AVAILABLE 1
#else
#define WINNERZ_PYBIND_AVAILABLE 0
#endif
#else
#define WINNERZ_PYBIND_AVAILABLE 0
#endif

#if WINNERZ_PYBIND_AVAILABLE

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <future>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <nlohmann/json.hpp>
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
#include "../insert_text/insert.hpp"
#endif

using json = nlohmann::json;

#include "redactor.hpp"
#include "preview_pdf.hpp"
#include "extract_text/extractor_logic.hpp"
#include "extract_text/pdf_engine.hpp"
#include "extract_text/glyph_ink_geometry.hpp"

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
#include "drawing.hpp"
#include "fpdfview.h"
#endif

namespace py = pybind11;

namespace {

// Some modern libc toolchains redirect strtol to __isoc23_strtol, which can
// force GLIBC_2.38 at runtime. Provide a local implementation so the module
// stays compatible with older glibc runtimes.
extern "C" long __isoc23_strtol(const char* nptr, char** endptr, int base) {
    if (!nptr) {
        if (endptr) {
            *endptr = nullptr;
        }
        return 0;
    }

    const char* p = nptr;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f' || *p == '\v') {
        ++p;
    }

    int sign = 1;
    if (*p == '-') {
        sign = -1;
        ++p;
    } else if (*p == '+') {
        ++p;
    }

    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
        }
    }

    if (base < 2 || base > 36) {
        if (endptr) {
            *endptr = const_cast<char*>(nptr);
        }
        return 0;
    }

    unsigned long value = 0;
    bool any_digit = false;

    for (;; ++p) {
        int digit = -1;
        if (*p >= '0' && *p <= '9') {
            digit = *p - '0';
        } else if (*p >= 'a' && *p <= 'z') {
            digit = *p - 'a' + 10;
        } else if (*p >= 'A' && *p <= 'Z') {
            digit = *p - 'A' + 10;
        }

        if (digit < 0 || digit >= base) {
            break;
        }

        any_digit = true;
        if (value > (ULONG_MAX - static_cast<unsigned long>(digit)) / static_cast<unsigned long>(base)) {
            value = ULONG_MAX;
            while (true) {
                const char c = *++p;
                int d = -1;
                if (c >= '0' && c <= '9') d = c - '0';
                else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
                else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
                if (d < 0 || d >= base) break;
            }
            break;
        }

        value = value * static_cast<unsigned long>(base) + static_cast<unsigned long>(digit);
    }

    if (endptr) {
        *endptr = const_cast<char*>(any_digit ? p : nptr);
    }

    if (!any_digit) {
        return 0;
    }

    if (sign < 0) {
        if (value > static_cast<unsigned long>(LONG_MAX) + 1UL) {
            return LONG_MIN;
        }
        if (value == static_cast<unsigned long>(LONG_MAX) + 1UL) {
            return LONG_MIN;
        }
        return -static_cast<long>(value);
    }

    if (value > static_cast<unsigned long>(LONG_MAX)) {
        return LONG_MAX;
    }
    return static_cast<long>(value);
}

struct ExtractedPage {
    WinExtract::WinPage page;
    WinExtract::WinPageGeometry geo;
    std::vector<WinExtract::WinTextTraceGlyph> text_trace;
};

static std::string Utf8FromCodepoint(int cp) {
    std::string out;
    if (cp <= 0 || cp > 0x10FFFF) {
        return out;
    }

    const uint32_t ucp = static_cast<uint32_t>(cp);
    if (ucp <= 0x7F) {
        out.push_back(static_cast<char>(ucp));
    } else if (ucp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((ucp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    } else if (ucp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((ucp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | ((ucp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    }

    return out;
}

static void AppendUtf8Codepoint(std::string& out, int cp) {
    if (cp == 0x2028 || cp == 0x2029) cp = '\n';
    if (cp <= 0 || cp > 0x10FFFF) {
        return;
    }

    const uint32_t ucp = static_cast<uint32_t>(cp);
    if (ucp <= 0x7F) {
        out.push_back(static_cast<char>(ucp));
    } else if (ucp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((ucp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    } else if (ucp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((ucp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | ((ucp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((ucp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (ucp & 0x3F)));
    }
}

static std::string EscapeJson(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c < 32) {
            char hex[8];
            std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned int>(c));
            out += hex;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

static std::array<float, 4> QuadToBBox(const WinExtract::Quad& quad) {
    const float x0 = (std::min)({quad.ul.x, quad.ur.x, quad.ll.x, quad.lr.x});
    const float y0 = (std::min)({quad.ul.y, quad.ur.y, quad.ll.y, quad.lr.y});
    const float x1 = (std::max)({quad.ul.x, quad.ur.x, quad.ll.x, quad.lr.x});
    const float y1 = (std::max)({quad.ul.y, quad.ur.y, quad.ll.y, quad.lr.y});
    return {x0, y0, x1, y1};
}

struct wz_matrix {
    float a, b, c, d, e, f;
};

static wz_matrix wz_scale(float sx, float sy) {
    return {sx, 0, 0, sy, 0, 0};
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
        m.e,
        m.f
    };
}

static wz_matrix wz_translate(float tx, float ty) {
    return {1, 0, 0, 1, tx, ty};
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

static std::array<float, 4> wz_transform_rect(const std::array<float, 4>& r, wz_matrix m) {
    float x0 = r[0], y0 = r[1], x1 = r[2], y1 = r[3];
    float t_x0 = x0 * m.a + y0 * m.c + m.e;
    float t_y0 = x0 * m.b + y0 * m.d + m.f;
    float t_x1 = x1 * m.a + y0 * m.c + m.e;
    float t_y1 = x1 * m.b + y0 * m.d + m.f;
    float t_x2 = x0 * m.a + y1 * m.c + m.e;
    float t_y2 = x0 * m.b + y1 * m.d + m.f;
    float t_x3 = x1 * m.a + y1 * m.c + m.e;
    float t_y3 = x1 * m.b + y1 * m.d + m.f;

    float nx0 = std::min({t_x0, t_x1, t_x2, t_x3});
    float ny0 = std::min({t_y0, t_y1, t_y2, t_y3});
    float nx1 = std::max({t_x0, t_x1, t_x2, t_x3});
    float ny1 = std::max({t_y0, t_y1, t_y2, t_y3});
    return {nx0, ny0, nx1, ny1};
}

static std::array<float, 2> wz_transform_point(float x, float y, wz_matrix m) {
    return {
        x * m.a + y * m.c + m.e,
        x * m.b + y * m.d + m.f
    };
}

static std::array<float, 4> wz_intersect_rect(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    float x0 = std::max(a[0], b[0]);
    float y0 = std::max(a[1], b[1]);
    float x1 = std::min(a[2], b[2]);
    float y1 = std::min(a[3], b[3]);
    if (x1 < x0 || y1 < y0) return {0,0,0,0};
    return {x0, y0, x1, y1};
}

static wz_matrix ComputePageCTM(const WinExtract::WinPageGeometry& geo) {
    float userunit = 1.0f;
    
    std::array<float, 4> mediabox = {geo.mediabox.x0, geo.mediabox.y0, geo.mediabox.x1, geo.mediabox.y1};
    std::array<float, 4> cropbox = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};

    int rotate = geo.rotate;
    if (rotate < 0) rotate = 360 - ((-rotate) % 360);
    if (rotate >= 360) rotate = rotate % 360;
    rotate = 90 * ((rotate + 45) / 90);
    if (rotate >= 360) rotate = 0;

    wz_matrix page_ctm = wz_scale(userunit, -userunit);
    page_ctm = wz_pre_rotate(page_ctm, -static_cast<float>(rotate));

    cropbox = wz_intersect_rect(cropbox, mediabox);
    if (cropbox[2] - cropbox[0] < 1 || cropbox[3] - cropbox[1] < 1) {
        cropbox = {0, 0, 1, 1};
    }

    std::array<float, 4> trans_cropbox = wz_transform_rect(cropbox, page_ctm);
    page_ctm = wz_concat(page_ctm, wz_translate(-trans_cropbox[0], -trans_cropbox[1]));
    
    return page_ctm;
}

struct SpanCompat {
    std::string font_name;
    float font_size = 0.0f;
    float ascender = 0.8f;
    float descender = -0.2f;
    uint32_t color = 0;
    bool is_bold = false;
    bool is_italic = false;
    bool is_serif = false;
    int bidi = 0;
    bool is_mono = false;
    bool is_synthetic = false;
    bool split_leading_spaces = false; // need to delete?
    int wmode = 0;
    WinExtract::Rect bbox{0, 0, 0, 0};
    std::vector<const WinExtract::WinChar*> chars;
};

static WinExtract::Rect CharBBox(const WinExtract::WinChar& ch) {
    const auto b = QuadToBBox(ch.quad);
    return {b[0], b[1], b[2], b[3]};
}

static void MergeRect(WinExtract::Rect& dst, const WinExtract::Rect& src, bool& has_value) {
    if (!has_value) {
        dst = src;
        has_value = true;
        return;
    }

    dst.x0 = std::min(dst.x0, src.x0);
    dst.y0 = std::min(dst.y0, src.y0);
    dst.x1 = std::max(dst.x1, src.x1);
    dst.y1 = std::max(dst.y1, src.y1);
}

// Hàm Xóa Văn Bản Trùng Lặp (Loại bỏ Hidden/OCR text đè lên visible text)
static void RemoveDuplicateText(WinExtract::WinPage& page) {
    struct CharNode {
        const WinExtract::WinChar* ch;
        float x, y, size;
    };
    std::vector<CharNode> nodes;
    
    for (auto& block : page.blocks) {
        if (block.type != WinExtract::BlockType::TEXT) continue;
        for (auto& line : block.lines) {
            for (auto& ch : line.chars) {
                if (ch.c == ' ' || ch.is_synthetic) continue;
                nodes.push_back({&ch, ch.origin.x, ch.origin.y, ch.size});
            }
        }
    }

    std::unordered_set<const WinExtract::WinChar*> duplicates;
    
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (duplicates.count(nodes[i].ch)) continue;
        for (size_t j = i + 1; j < nodes.size(); ++j) {
            if (duplicates.count(nodes[j].ch)) continue;
            if (nodes[i].ch->c != nodes[j].ch->c) continue;
            
            float dx = nodes[i].x - nodes[j].x;
            float dy = nodes[i].y - nodes[j].y;
            
            // Xóa chữ nếu trùng khớp tới 10% size
            if (std::abs(dx) < nodes[i].size * 0.1f && std::abs(dy) < nodes[i].size * 0.1f) {
                duplicates.insert(nodes[j].ch);
            }
        }
    }
    
    if (duplicates.empty()) return;
    
    for (auto& block : page.blocks) {
        if (block.type != WinExtract::BlockType::TEXT) continue;
        for (auto& line : block.lines) {
            line.chars.erase(std::remove_if(line.chars.begin(), line.chars.end(), [&](const WinExtract::WinChar& ch) {
                return duplicates.count(&ch) > 0;
            }), line.chars.end());
        }
        
        // Xóa những dòng trống hoặc chỉ còn mỗi khoảng trắng thừa
        block.lines.erase(std::remove_if(block.lines.begin(), block.lines.end(), [](const WinExtract::WinLine& l) {
            for (const auto& ch : l.chars) {
                if (ch.c != ' ' && !ch.is_synthetic) return false;
            }
            return true;
        }), block.lines.end());
    }
    
    // Xóa những block trống
    page.blocks.erase(std::remove_if(page.blocks.begin(), page.blocks.end(), [](const WinExtract::WinBlock& b) {
        return b.type == WinExtract::BlockType::TEXT && b.lines.empty();
    }), page.blocks.end());
}


static std::vector<SpanCompat> BuildLineSpans(const WinExtract::WinLine& line) {
    std::vector<SpanCompat> spans;
    spans.reserve(line.chars.size());

    for (const auto& ch : line.chars) {
        // Chỉ tách Span khi Style, hướng chữ, hoặc cờ synthetic thay đổi
        bool new_span = spans.empty() ||
                spans.back().font_name != ch.font_name ||
                std::abs(spans.back().font_size - ch.size) > 0.01f ||
                spans.back().color != ch.color ||
                spans.back().is_bold != ch.is_bold ||
                spans.back().is_italic != ch.is_italic ||
                spans.back().is_serif != ch.is_serif ||
                spans.back().is_mono != ch.is_mono ||
                spans.back().bidi != ch.bidi ||
                spans.back().wmode != line.wmode ||
                spans.back().is_synthetic != ch.is_synthetic;

        if (new_span) {
            SpanCompat span;
            span.font_name = ch.font_name;
            span.font_size = ch.size;
            span.color = ch.color;
            span.is_bold = ch.is_bold;
            span.is_italic = ch.is_italic;
            span.is_serif = ch.is_serif;
            span.is_mono = ch.is_mono;
            span.is_synthetic = ch.is_synthetic; 
            span.ascender = ch.ascender;
            span.descender = ch.descender;
            span.bidi = ch.bidi; 
            span.wmode = line.wmode;
            spans.push_back(std::move(span));
        }

        SpanCompat& span = spans.back();
        span.chars.push_back(&ch);

        const WinExtract::Rect cb = CharBBox(ch);
        if (span.chars.size() == 1) {
            span.bbox = cb;
        } else {
            span.bbox.x0 = std::min(span.bbox.x0, cb.x0);
            span.bbox.y0 = std::min(span.bbox.y0, cb.y0);
            span.bbox.x1 = std::max(span.bbox.x1, cb.x1);
            span.bbox.y1 = std::max(span.bbox.y1, cb.y1);
        }
    }

    return spans;
}

static int SpanFlags(const SpanCompat& span) {
    int flags = 0;
    if (span.is_italic) {
        flags |= 2;
    }
    if (span.is_serif) {
        flags |= 4;
    }
    if (span.is_mono) {
        flags |= 8;
    }
    if (span.is_bold) {
        flags |= 16;
    }
    return flags;
}

static std::string SpanText(const SpanCompat& span) {
    std::string text;
    text.reserve(span.chars.size() * 2);
    for (const auto* ch : span.chars) {
        if (ch != nullptr) {
            AppendUtf8Codepoint(text, ch->c);
        }
    }
    return text;
}

class PyWinDocument {
public:
    std::string path;
    std::shared_ptr<WinExtract::WinPdfDocument> doc;
    std::vector<uint8_t> mem_data;

    PyWinDocument(const std::string& pdf_path) : path(pdf_path) {
        doc = WinExtract::WinPdfDocument::open(pdf_path);
        if (!doc) {
            throw std::runtime_error("Cannot open PDF file or xref not found");
        }
    }

    PyWinDocument(const py::bytes& pdf_bytes) : path("<memory>") {
        std::string str_bytes = pdf_bytes;
        mem_data = std::vector<uint8_t>(str_bytes.begin(), str_bytes.end());
        doc = WinExtract::WinPdfDocument::open_from_memory(mem_data);
        if (!doc) {
            throw std::runtime_error("Cannot open PDF from bytes or xref not found");
        }
    }

    int page_count() {
        return doc->count_pages();
    }

    bool is_encrypted() {
        return doc->is_encrypted();
    }

    void clear_page_cache() {
        if (doc) doc->clear_page_cache();
    }
};

static void ValidatePageIndex(const std::shared_ptr<WinExtract::WinPdfDocument>& doc, int page_index) {
    const int page_count = doc->count_pages();
    if (page_index < 0 || page_index >= page_count) {
        throw std::runtime_error("page_index out of range");
    }
}

static bool AnnotationAppearancePlacement(const WinExtract::WinPageAnnotation& annotation,
                                          const WinExtract::WinPageAnnotationAppearance& appearance,
                                          std::array<float, 6>& placement) {
    if (!annotation.has_rect || !appearance.has_bbox) return false;
    const auto& b = appearance.bbox;
    const auto& m = appearance.matrix;
    const float xs[4] = {b[0], b[0], b[2], b[2]};
    const float ys[4] = {b[1], b[3], b[1], b[3]};
    float min_x = std::numeric_limits<float>::infinity();
    float min_y = std::numeric_limits<float>::infinity();
    float max_x = -std::numeric_limits<float>::infinity();
    float max_y = -std::numeric_limits<float>::infinity();
    for (int i = 0; i < 4; ++i) {
        const float x = xs[i] * m[0] + ys[i] * m[2] + m[4];
        const float y = xs[i] * m[1] + ys[i] * m[3] + m[5];
        if (!std::isfinite(x) || !std::isfinite(y)) return false;
        min_x = (std::min)(min_x, x);
        min_y = (std::min)(min_y, y);
        max_x = (std::max)(max_x, x);
        max_y = (std::max)(max_y, y);
    }
    const float width = max_x - min_x;
    const float height = max_y - min_y;
    const float rect_width = annotation.rect.x1 - annotation.rect.x0;
    const float rect_height = annotation.rect.y1 - annotation.rect.y0;
    if (!(width > 1.0e-6f) || !(height > 1.0e-6f) ||
        !(rect_width > 0.0f) || !(rect_height > 0.0f)) return false;
    const float sx = rect_width / width;
    const float sy = rect_height / height;
    placement = {sx, 0.0f, 0.0f, sy, annotation.rect.x0 - min_x * sx,
                 annotation.rect.y0 - min_y * sy};
    for (float value : placement) if (!std::isfinite(value)) return false;
    return true;
}

static int AnnotationAppearanceModeIndex(const std::string& mode) {
    if (mode == "normal") return 0;
    if (mode == "rollover") return 1;
    if (mode == "down") return 2;
    throw std::runtime_error("appearance_mode must be 'normal', 'rollover', or 'down'");
}

static ExtractedPage ExtractTextPage(const std::shared_ptr<WinExtract::WinPdfDocument>& doc,
                                     int page_index,
                                     bool sort_output = false,
                                     const std::string& appearance_mode = "normal") {
    const int requested_appearance_index = AnnotationAppearanceModeIndex(appearance_mode);
    ValidatePageIndex(doc, page_index);

    std::vector<uint8_t> stream = doc->get_page_content_with_sources(page_index);
    WinExtract::WinFontUnicodeMap font_unicode_map = doc->get_page_font_unicode_map(page_index);
    WinExtract::WinFontWidthMap font_width_map = doc->get_page_font_width_map(page_index);
    WinExtract::WinFontCodeBytesMap font_code_bytes_map = doc->get_page_font_code_bytes_map(page_index);
    WinExtract::WinFontCodeSpaceMap font_codespace_map = doc->get_page_font_codespace_map(page_index);
    WinExtract::WinFontMatrixMap font_matrix_map = doc->get_page_font_matrix_map(page_index);
    WinExtract::WinFontVerticalMetricsMap font_vertical_metrics_map = doc->get_page_font_vertical_metrics_map(page_index);
    WinExtract::WinFontW2Map font_w2_map = doc->get_page_font_w2_map(page_index);
    WinExtract::WinColorSpaceMap color_space_map = doc->get_page_color_space_map(page_index);
    WinExtract::WinExtGStateMap ext_gstate_map = doc->get_page_ext_gstate_map(page_index);
    WinExtract::WinPagePaintResourceMap shading_map = doc->get_page_shading_map(page_index);
    WinExtract::WinPagePaintResourceMap pattern_map = doc->get_page_pattern_map(page_index);
    WinExtract::WinType3CharProcMap type3_charproc_map = doc->get_page_type3_charprocs_map(page_index);
    std::shared_ptr<const WinExtract::WinFormXObjectMap> form_xobject_map = doc->get_page_form_xobject_map(page_index);
    std::shared_ptr<const WinExtract::WinImageXObjectMap> image_xobject_map = doc->get_page_image_xobject_map(page_index);
    WinExtract::WinPageGeometry geo = doc->get_page_geometry(page_index);
    const std::vector<WinExtract::WinPageAnnotation> annotations = doc->get_page_annotations(page_index);

    WinExtract::WinTextExtractor dev;
    dev.collect_styles = true; 
    dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0, geo.mediabox.y1 - geo.mediabox.y0);

    WinExtract::WinPdfInterpreter::run(
        stream,
        dev,
        font_unicode_map,
        font_width_map,
        font_code_bytes_map,
        font_codespace_map,
        font_matrix_map,
        font_vertical_metrics_map,
        font_w2_map,
        color_space_map,
        form_xobject_map,
        image_xobject_map,
        nullptr,
        0,
        &geo.mediabox,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        &ext_gstate_map
        , nullptr,
        nullptr,
        -1,
        &shading_map,
        &pattern_map,
        &type3_charproc_map
    );

    ExtractedPage extracted;
    extracted.text_trace = dev.text_trace();
    extracted.page = dev.finish_page();

    int annotation_paint_order = 0;
    for (const auto& scene_item : extracted.page.scene) annotation_paint_order = (std::max)(annotation_paint_order, scene_item.paint_order + 1);
    for (const auto& annotation : annotations) {
        const WinExtract::WinPageAnnotationAppearance* selected_appearance =
            &annotation.appearances[static_cast<size_t>(requested_appearance_index)];
        bool appearance_mode_fallback = false;
        if (requested_appearance_index != 0 && !selected_appearance->present) {
            selected_appearance = &annotation.appearances[0];
            appearance_mode_fallback = selected_appearance->present;
        }
        WinExtract::WinPageSceneItem item;
        item.type = WinExtract::WinSceneItemType::ANNOTATION;
        item.paint_order = annotation_paint_order++;
        item.annotation_obj_id = annotation.object_id;
        item.appearance_obj_id = selected_appearance->object_id;
        item.appearance_mode = (selected_appearance->present || selected_appearance->object_id > 0)
            ? selected_appearance->mode : std::string();
        item.appearance_mode_requested = appearance_mode;
        item.appearance_mode_fallback = appearance_mode_fallback;
        item.appearance_raw_dictionary = selected_appearance->raw_dictionary;
        item.appearance_resources_dictionary = selected_appearance->resources_dictionary;
        item.appearance_decoded_stream = selected_appearance->decoded_stream;
        item.appearance_bbox = selected_appearance->bbox;
        item.appearance_matrix = selected_appearance->matrix;
        item.has_appearance_bbox = selected_appearance->has_bbox;
        item.has_appearance_matrix = selected_appearance->has_matrix;
        item.appearance_stream_decoded = selected_appearance->stream_decoded;
        item.annotation_subtype = annotation.subtype;
        item.annotation_contents_raw = annotation.contents_raw;
        item.annotation_flags = annotation.flags;
        item.annotation_struct_parent_key = annotation.struct_parent_key;
        item.annotation_structure_object_id = annotation.structure_object_id;
        item.annotation_structure_parent_object_id = annotation.structure_parent_object_id;
        item.annotation_structure_reading_order = annotation.structure_reading_order;
        item.annotation_structure_role = annotation.structure_role;
        item.annotation_structure_path = annotation.structure_path;
        item.annotation_actual_text = annotation.actual_text;
        item.raw_dictionary = annotation.raw_dictionary;
        item.resource_kind = "page_annotation";
        if (annotation.has_rect) { item.bbox = annotation.rect; item.has_bbox = true; }

        WinExtract::WinPage appearance_page;
        std::vector<WinExtract::WinTextTraceGlyph> appearance_trace;
        bool appearance_invoked = false;
        if (selected_appearance->object_id > 0 || selected_appearance->state_unresolved) {
            std::array<float, 6> placement{};
            std::string failure;
            if (selected_appearance->state_unresolved) {
                failure = "The selected appearance state dictionary has no unique stream matching the annotation's /AS value.";
            } else if (!selected_appearance->stream_decoded || selected_appearance->decoded_stream.empty()) {
                failure = "The selected appearance stream is unavailable or could not be decoded.";
            } else if (!AnnotationAppearancePlacement(annotation, *selected_appearance, placement)) {
                failure = "The annotation rectangle and appearance BBox are missing or degenerate.";
            } else if (!form_xobject_map ||
                       form_xobject_map->find(selected_appearance->resource_name) == form_xobject_map->end()) {
                failure = "The annotation appearance Form XObject could not be added to the page resource map.";
            } else {
                char matrix_text[256];
                std::snprintf(matrix_text, sizeof(matrix_text),
                              "%.9g %.9g %.9g %.9g %.9g %.9g cm\n",
                              placement[0], placement[1], placement[2], placement[3], placement[4], placement[5]);
                std::string invocation = "q\n";
                invocation += matrix_text;
                invocation += "/" + selected_appearance->resource_name + " Do\nQ\n";
                const std::vector<uint8_t> invocation_stream(invocation.begin(), invocation.end());

                WinExtract::WinTextExtractor appearance_dev;
                appearance_dev.collect_styles = true;
                appearance_dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0,
                                          geo.mediabox.y1 - geo.mediabox.y0);
                WinExtract::WinPdfInterpreter::run(
                    invocation_stream, appearance_dev, font_unicode_map, font_width_map,
                    font_code_bytes_map, font_codespace_map, font_matrix_map,
                    font_vertical_metrics_map, font_w2_map, color_space_map,
                    form_xobject_map, image_xobject_map,
                    nullptr, 0, &geo.mediabox, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                    nullptr, &ext_gstate_map, nullptr, nullptr, selected_appearance->object_id,
                    &shading_map, &pattern_map, &type3_charproc_map);
                appearance_trace = appearance_dev.text_trace();
                appearance_page = appearance_dev.finish_page();
                appearance_invoked = true;
                item.appearance_interpreted = true;
            }

            if (!failure.empty()) {
                WinExtract::WinSceneOperatorDiagnostic diagnostic;
                diagnostic.code = "annotation_appearance_not_interpreted";
                diagnostic.operator_name = "Annots";
                diagnostic.message = failure;
                diagnostic.resource_name = selected_appearance->mode;
                diagnostic.source_content_obj_id = annotation.object_id;
                extracted.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
            }
        }

        extracted.page.scene.push_back(std::move(item));
        if (appearance_invoked) {
            const int trace_offset = static_cast<int>(extracted.text_trace.size());
            const int scene_order_base = annotation_paint_order;
            int nested_order_count = 0;
            for (auto& trace : appearance_trace) {
                trace.paint_order += scene_order_base;
                extracted.text_trace.push_back(std::move(trace));
            }
            for (auto& child_item : appearance_page.scene) {
                if (child_item.text_trace_index >= 0) child_item.text_trace_index += trace_offset;
                if (child_item.paint_order >= 0) {
                    child_item.paint_order += scene_order_base;
                    nested_order_count = (std::max)(nested_order_count, child_item.paint_order - scene_order_base + 1);
                }
                extracted.page.scene.push_back(std::move(child_item));
            }
            annotation_paint_order += nested_order_count;
            if (!appearance_page.scene_operator_diagnostics.empty()) {
                WinExtract::WinSceneOperatorDiagnostic diagnostic;
                diagnostic.code = "annotation_appearance_partial";
                diagnostic.operator_name = "Annots";
                diagnostic.message = "The appearance stream was interpreted, but it contains operators or nested resources that WinnerZ could not fully resolve; see the accompanying scene diagnostics.";
                diagnostic.resource_name = selected_appearance->mode;
                diagnostic.source_content_obj_id = selected_appearance->object_id;
                extracted.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
                for (auto& nested_diagnostic : appearance_page.scene_operator_diagnostics) {
                    if (nested_diagnostic.source_content_obj_id < 0)
                        nested_diagnostic.source_content_obj_id = selected_appearance->object_id;
                    if (nested_diagnostic.resource_name.empty())
                        nested_diagnostic.resource_name = selected_appearance->mode;
                    extracted.page.scene_operator_diagnostics.push_back(std::move(nested_diagnostic));
                }
            }
        }
    }
    
    // Xóa bỏ toàn bộ lớp chữ ẩn trùng lặp
    RemoveDuplicateText(extracted.page);
    
    extracted.geo = geo;

    return extracted;
}

static py::list ScenePathToPyList(const std::vector<WinExtract::WinScenePathSegment>& path) {
    py::list out;
    for (const auto& segment : path) {
        py::dict command;
        command["op"] = std::string(1, segment.op);
        py::list points;
        for (const auto& point : segment.points) points.append(py::make_tuple(point.x, point.y));
        command["points"] = std::move(points);
        out.append(std::move(command));
    }
    return out;
}

static py::list SceneClipPathsToPyList(const std::vector<WinExtract::WinSceneClipPath>& clip_paths) {
    py::list out;
    for (const auto& clip : clip_paths) {
        py::dict item;
        item["even_odd"] = clip.even_odd;
        item["path"] = ScenePathToPyList(clip.path);
        out.append(std::move(item));
    }
    return out;
}

static py::list TextTraceToPyList(
    const std::shared_ptr<WinExtract::WinPdfDocument>& doc,
    int page_index,
    const std::vector<WinExtract::WinTextTraceGlyph>& trace,
    const WinExtract::WinPageGeometry& geo) {
    py::list out;
    const wz_matrix page_matrix = ComputePageCTM(geo);
    const auto font_ids = doc->get_page_font_name_to_id(page_index);
    const std::array<float, 6> page_matrix_array = {page_matrix.a, page_matrix.b, page_matrix.c,
                                                     page_matrix.d, page_matrix.e, page_matrix.f};
    const auto page_bounds = wz_transform_rect(
        {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1}, page_matrix);
    std::vector<int> trace_font_ids(trace.size(), -1);
    std::vector<WinExtract::WinGlyphIdentity> trace_identities(trace.size());
    std::unordered_map<int, std::vector<uint32_t>> requested_glyphs;
    for (size_t i = 0; i < trace.size(); ++i) {
        const auto& glyph = trace[i];
        auto fit = font_ids.find(glyph.font_resource);
        if (fit == font_ids.end() && !glyph.font_resource.empty() && glyph.font_resource.front() == '/')
            fit = font_ids.find(glyph.font_resource.substr(1));
        if (fit == font_ids.end()) continue;
        trace_font_ids[i] = fit->second;
        trace_identities[i] = doc->resolve_glyph_identity(fit->second, glyph.pdf_char_code);
        if (trace_identities[i].gid >= 0)
            requested_glyphs[fit->second].push_back(static_cast<uint32_t>(trace_identities[i].gid));
    }
    std::unordered_map<uint64_t, WinExtract::WinGlyphMetric> metrics_by_font_gid;
    for (auto& entry : requested_glyphs) {
        auto& ids = entry.second;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (const auto& metric : doc->get_glyph_metrics(entry.first, ids)) {
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(entry.first)) << 32) | metric.glyph_id;
            metrics_by_font_gid.emplace(key, metric);
        }
    }
    int trace_index = 0;
    for (const auto& glyph : trace) {
        py::dict item;
        item["id"] = "page:" + std::to_string(page_index) + ":glyph:" + std::to_string(glyph.paint_order);
        item["trace_index"] = trace_index;
        item["paint_order"] = glyph.paint_order;
        if (glyph.source_content_obj_id > 0) item["source_content_obj_id"] = glyph.source_content_obj_id;
        else item["source_content_obj_id"] = py::none();
        item["pdf_char_code"] = glyph.pdf_char_code;
        item["font_resource"] = glyph.font_resource;
        item["font_name"] = glyph.font_name;
        item["font_obj_id"] = -1;
        item["cid"] = py::none();
        item["gid"] = py::none();
        const int font_obj_id = trace_font_ids[static_cast<size_t>(trace_index)];
        if (font_obj_id > 0) {
            item["font_obj_id"] = font_obj_id;
            const auto& ids = trace_identities[static_cast<size_t>(trace_index)];
            if (ids.cid >= 0) item["cid"] = ids.cid;
            if (ids.gid >= 0) item["gid"] = ids.gid;
            item["is_composite_font"] = ids.composite_font;
        } else {
            item["is_composite_font"] = false;
        }

        py::list unicode;
        std::string unicode_text;
        for (int cp : glyph.unicode) {
            unicode.append(cp);
            unicode_text += Utf8FromCodepoint(cp);
        }
        item["unicode"] = unicode;
        item["text"] = unicode_text;
        item["origin"] = py::make_tuple(glyph.glyph_matrix[4], glyph.glyph_matrix[5]);
        item["text_matrix"] = glyph.text_matrix;
        item["ctm"] = glyph.ctm;
        item["glyph_matrix"] = glyph.glyph_matrix;
        item["font_size"] = glyph.font_size;
        item["stroke_line_width"] = glyph.stroke_line_width;
        item["stroke_miter_limit"] = glyph.stroke_miter_limit;
        item["ascender"] = glyph.ascender;
        item["descender"] = glyph.descender;
        item["natural_advance_em"] = glyph.natural_advance_em;
        item["advance"] = py::make_tuple(glyph.advance_x, glyph.advance_y);
        item["has_quad"] = glyph.has_quad;
        if (glyph.has_quad) {
            const std::array<WinExtract::Vec2, 4> q = {
                glyph.quad.ul, glyph.quad.ur, glyph.quad.lr, glyph.quad.ll};
            py::list quad_pdf;
            py::list quad_page;
            for (const auto& point : q) {
                quad_pdf.append(py::make_tuple(point.x, point.y));
                const auto p = wz_transform_point(point.x, point.y, page_matrix);
                quad_page.append(py::make_tuple(p[0], p[1]));
            }
            item["quad_pdf"] = quad_pdf;
            item["quad_page"] = quad_page;
            item["bbox_pdf"] = py::make_tuple(glyph.quad_bbox.x0, glyph.quad_bbox.y0,
                                                glyph.quad_bbox.x1, glyph.quad_bbox.y1);
            float px0 = std::numeric_limits<float>::infinity();
            float py0 = std::numeric_limits<float>::infinity();
            float px1 = -std::numeric_limits<float>::infinity();
            float py1 = -std::numeric_limits<float>::infinity();
            for (const auto& point : q) {
                const auto p = wz_transform_point(point.x, point.y, page_matrix);
                px0 = (std::min)(px0, p[0]); py0 = (std::min)(py0, p[1]);
                px1 = (std::max)(px1, p[0]); py1 = (std::max)(py1, p[1]);
            }
            const std::array<float, 4> bbox_page = {px0, py0, px1, py1};
            item["bbox_page"] = py::make_tuple(bbox_page[0], bbox_page[1], bbox_page[2], bbox_page[3]);
            item["baseline_pdf"] = py::make_tuple(
                py::make_tuple(glyph.glyph_matrix[4], glyph.glyph_matrix[5]),
                py::make_tuple(glyph.baseline_end.x, glyph.baseline_end.y));
            const auto baseline_start_page = wz_transform_point(glyph.glyph_matrix[4], glyph.glyph_matrix[5], page_matrix);
            const auto baseline_end_page = wz_transform_point(glyph.baseline_end.x, glyph.baseline_end.y, page_matrix);
            item["baseline_page"] = py::make_tuple(
                py::make_tuple(baseline_start_page[0], baseline_start_page[1]),
                py::make_tuple(baseline_end_page[0], baseline_end_page[1]));
            const auto dir_origin = wz_transform_point(0.0f, 0.0f, page_matrix);
            const auto dir_point = wz_transform_point(glyph.direction.x, glyph.direction.y, page_matrix);
            float dx = dir_point[0] - dir_origin[0];
            float dy = dir_point[1] - dir_origin[1];
            const float dlen = std::hypot(dx, dy);
            if (dlen > 0.0001f) { dx /= dlen; dy /= dlen; }
            item["direction_pdf"] = py::make_tuple(glyph.direction.x, glyph.direction.y);
            item["direction_page"] = py::make_tuple(dx, dy);
            const auto advance_point = wz_transform_point(glyph.advance_x, glyph.advance_y, page_matrix);
            item["advance_page"] = py::make_tuple(advance_point[0] - dir_origin[0], advance_point[1] - dir_origin[1]);
        } else {
            item["quad_pdf"] = py::none(); item["quad_page"] = py::none();
            item["bbox_pdf"] = py::none(); item["bbox_page"] = py::none();
            item["baseline_pdf"] = py::none(); item["baseline_page"] = py::none();
            item["direction_pdf"] = py::none(); item["direction_page"] = py::none();
            item["advance_page"] = py::none();
        }
        item["char_spacing"] = glyph.char_spacing;
        item["word_spacing"] = glyph.word_spacing;
        item["horizontal_scaling"] = glyph.horizontal_scaling;
        item["text_rise"] = glyph.text_rise;
        item["writing_mode"] = glyph.writing_mode;
        item["text_render_mode"] = glyph.text_render_mode;
        WinExtract::GlyphInkGeometry ink_geometry;
        if (font_obj_id > 0 && trace_identities[static_cast<size_t>(trace_index)].gid >= 0) {
            const uint64_t metric_key = (static_cast<uint64_t>(static_cast<uint32_t>(font_obj_id)) << 32) |
                static_cast<uint32_t>(trace_identities[static_cast<size_t>(trace_index)].gid);
            const auto metric = metrics_by_font_gid.find(metric_key);
            if (metric != metrics_by_font_gid.end()) {
                ink_geometry = WinExtract::compute_glyph_ink_geometry(
                    glyph, metric->second, page_matrix_array, page_bounds);
            }
        }
        item["ink_bbox_page"] = ink_geometry.has_ink_bbox
            ? py::cast(ink_geometry.ink_bbox_page) : py::none();
        item["visible_ink_bbox_page"] = ink_geometry.has_visible_ink_bbox
            ? py::cast(ink_geometry.visible_ink_bbox_page) : py::none();
        item["ink_bbox_confidence"] = ink_geometry.confidence;
        item["visible_ink_bbox_confidence"] = ink_geometry.visible_confidence;
        item["ink_bbox_is_exact"] = ink_geometry.ink_bbox_is_exact;
        item["visible_ink_bbox_is_exact"] = ink_geometry.visible_ink_bbox_is_exact;
        item["ink_bbox_source"] = ink_geometry.source;
        item["rendering_intent"] = glyph.rendering_intent;
        item["flatness_tolerance"] = glyph.flatness_tolerance;
        item["fill_color"] = glyph.fill_color;
        item["stroke_color"] = glyph.stroke_color;
        item["fill_color_space"] = glyph.fill_color_space;
        item["fill_color_components"] = glyph.fill_color_components;
        item["stroke_color_space"] = glyph.stroke_color_space;
        item["stroke_color_components"] = glyph.stroke_color_components;
        item["fill_alpha"] = glyph.fill_alpha;
        item["stroke_alpha"] = glyph.stroke_alpha;
        item["alpha_is_shape"] = glyph.alpha_is_shape;
        item["text_knockout"] = glyph.text_knockout;
        item["blend_mode"] = glyph.blend_mode;
        item["blend_mode_raw"] = glyph.blend_mode_raw.empty() ? py::none() : py::cast(glyph.blend_mode_raw);
        item["soft_mask_mode"] = glyph.soft_mask_mode;
        item["soft_mask_dictionary"] = glyph.soft_mask_dictionary.empty() ? py::none() : py::cast(glyph.soft_mask_dictionary);
        item["soft_mask_transfer_obj_id"] = glyph.soft_mask_transfer_obj_id > 0 ? py::cast(glyph.soft_mask_transfer_obj_id) : py::none();
        item["soft_mask_background"] = glyph.soft_mask_background;
        item["overprint_fill"] = glyph.overprint_fill;
        item["overprint_stroke"] = glyph.overprint_stroke;
        item["overprint_mode"] = glyph.overprint_mode;
        item["has_overprint_fill"] = glyph.has_overprint_fill;
        item["has_overprint_stroke"] = glyph.has_overprint_stroke;
        item["has_overprint_mode"] = glyph.has_overprint_mode;
        item["transparency_group_obj_id"] = glyph.transparency_group_obj_id > 0 ? py::cast(glyph.transparency_group_obj_id) : py::none();
        item["transparency_group_color_space"] = glyph.transparency_group_color_space.empty() ? py::none() : py::cast(glyph.transparency_group_color_space);
        item["transparency_group_dictionary"] = glyph.transparency_group_dictionary.empty() ? py::none() : py::cast(glyph.transparency_group_dictionary);
        item["transparency_group_isolated"] = glyph.transparency_group_isolated;
        item["transparency_group_knockout"] = glyph.transparency_group_knockout;
        item["has_transparency_group"] = glyph.has_transparency_group;
        item["actual_text"] = glyph.actual_text.empty() ? py::none() : py::cast(glyph.actual_text);
        if (glyph.soft_mask_obj_id >= 0) item["soft_mask_obj_id"] = glyph.soft_mask_obj_id;
        else item["soft_mask_obj_id"] = py::none();
        item["word_space"] = glyph.word_space;
        item["clipped"] = glyph.clipped;
        item["has_clip_box"] = glyph.has_clip_box;
        if (glyph.has_clip_box) {
            item["clip_box"] = py::make_tuple(glyph.clip_box.x0, glyph.clip_box.y0,
                                               glyph.clip_box.x1, glyph.clip_box.y1);
        } else {
            item["clip_box"] = py::none();
        }
        item["clip_paths"] = SceneClipPathsToPyList(glyph.clip_paths);
        item["marked_content_tags"] = glyph.marked_content_tags;
        item["marked_content_id"] = glyph.marked_content_id >= 0 ? py::cast(glyph.marked_content_id) : py::none();
        item["optional_content_name"] = glyph.optional_content_name.empty() ? py::none() : py::cast(glyph.optional_content_name);
        item["optional_content_obj_id"] = glyph.optional_content_obj_id > 0 ? py::cast(glyph.optional_content_obj_id) : py::none();
        item["optional_content_dictionary"] = glyph.optional_content_dictionary.empty() ? py::none() : py::cast(glyph.optional_content_dictionary);
        py::list tj_adjustments;
        for (float raw_adjustment : glyph.tj_adjustments_before) {
            py::dict adjustment;
            const float scale = glyph.writing_mode == 0 ? glyph.horizontal_scaling / 100.0f : 1.0f;
            adjustment["pdf_operand"] = raw_adjustment;
            adjustment["advance"] = -raw_adjustment * glyph.font_size * 0.001f * scale;
            tj_adjustments.append(adjustment);
        }
        item["tj_adjustments_before"] = tj_adjustments;
        out.append(item);
        ++trace_index;
    }
    return out;
}

static py::dict PageGeometryToPyDict(const WinExtract::WinPageGeometry& geo) {
    const wz_matrix matrix = ComputePageCTM(geo);
    const std::array<float, 4> crop = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};
    const auto bounds = wz_transform_rect(crop, matrix);
    py::dict out;
    out["mediabox"] = py::make_tuple(geo.mediabox.x0, geo.mediabox.y0, geo.mediabox.x1, geo.mediabox.y1);
    out["cropbox"] = py::make_tuple(geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1);
    out["rotation"] = geo.rotate;
    out["user_unit"] = geo.user_unit;
    out["coordinate_system"] = "PDF user space, origin at bottom-left; page space, origin at cropped top-left";
    out["pdf_to_page_matrix"] = py::make_tuple(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f);
    out["pdf_to_page_points_matrix"] = py::make_tuple(
        matrix.a * geo.user_unit, matrix.b * geo.user_unit,
        matrix.c * geo.user_unit, matrix.d * geo.user_unit,
        matrix.e * geo.user_unit, matrix.f * geo.user_unit);
    out["width"] = std::max(0.0f, bounds[2] - bounds[0]);
    out["height"] = std::max(0.0f, bounds[3] - bounds[1]);
    out["width_points"] = std::max(0.0f, bounds[2] - bounds[0]) * geo.user_unit;
    out["height_points"] = std::max(0.0f, bounds[3] - bounds[1]) * geo.user_unit;
    return out;
}

static void AttachType3SceneInkGeometry(
    py::list& trace, const WinExtract::WinPage& page, const WinExtract::WinPageGeometry& geo) {
    struct Bounds { bool has = false; std::array<float, 4> bbox = {0, 0, 0, 0}; };
    std::vector<Bounds> ink(trace.size()), visible(trace.size());
    const wz_matrix pm = ComputePageCTM(geo);
    const std::array<float, 6> page_matrix = {pm.a, pm.b, pm.c, pm.d, pm.e, pm.f};
    const auto page_bounds = wz_transform_rect(
        {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1}, pm);
    auto merge = [](Bounds& target, const std::array<float, 4>& box) {
        if (!target.has) { target.bbox = box; target.has = true; return; }
        target.bbox[0] = (std::min)(target.bbox[0], box[0]);
        target.bbox[1] = (std::min)(target.bbox[1], box[1]);
        target.bbox[2] = (std::max)(target.bbox[2], box[2]);
        target.bbox[3] = (std::max)(target.bbox[3], box[3]);
    };
    for (const auto& scene_item : page.scene) {
        const int index = scene_item.text_trace_index;
        if (index < 0 || static_cast<size_t>(index) >= trace.size() ||
            scene_item.type == WinExtract::WinSceneItemType::TEXT_GLYPH || !scene_item.has_bbox) continue;
        std::array<float, 4> box = WinExtract::ink_transform_rect(
            {scene_item.bbox.x0, scene_item.bbox.y0, scene_item.bbox.x1, scene_item.bbox.y1}, page_matrix);
        if (scene_item.type == WinExtract::WinSceneItemType::VECTOR_PATH && scene_item.stroke && scene_item.has_line_width) {
            const float pad = std::max(0.0f, scene_item.line_width) * 0.5f *
                WinExtract::ink_max_scale(scene_item.path_source_ctm) *
                WinExtract::ink_max_scale(page_matrix) * (std::max)(1.0f, scene_item.miter_limit);
            box[0] -= pad; box[1] -= pad; box[2] += pad; box[3] += pad;
        }
        merge(ink[static_cast<size_t>(index)], box);
        bool intersects = true;
        std::array<float, 4> visible_box = WinExtract::ink_intersect_rect(box, page_bounds, intersects);
        if (!intersects) continue;
        if (scene_item.has_clip_box) {
            visible_box = WinExtract::ink_intersect_rect(visible_box, WinExtract::ink_transform_rect(
                {scene_item.clip_box.x0, scene_item.clip_box.y0, scene_item.clip_box.x1, scene_item.clip_box.y1},
                page_matrix), intersects);
            if (!intersects) continue;
        }
        for (const auto& clip : scene_item.clip_paths) {
            float x0 = (std::numeric_limits<float>::infinity)();
            float y0 = (std::numeric_limits<float>::infinity)();
            float x1 = -(std::numeric_limits<float>::infinity)();
            float y1 = -(std::numeric_limits<float>::infinity)();
            bool has_point = false;
            for (const auto& segment : clip.path) for (const auto& point : segment.points) {
                x0 = (std::min)(x0, point.x); y0 = (std::min)(y0, point.y);
                x1 = (std::max)(x1, point.x); y1 = (std::max)(y1, point.y); has_point = true;
            }
            if (has_point) {
                visible_box = WinExtract::ink_intersect_rect(visible_box,
                    WinExtract::ink_transform_rect({x0, y0, x1, y1}, page_matrix), intersects);
                if (!intersects) break;
            }
        }
        if (intersects) merge(visible[static_cast<size_t>(index)], visible_box);
    }
    for (size_t i = 0; i < ink.size(); ++i) {
        if (!ink[i].has) continue;
        py::dict glyph = trace[i].cast<py::dict>();
        if (py::str(glyph["ink_bbox_source"]).cast<std::string>() != "unavailable") continue;
        glyph["ink_bbox_page"] = py::cast(ink[i].bbox);
        glyph["ink_bbox_confidence"] = "estimated";
        glyph["ink_bbox_is_exact"] = false;
        glyph["ink_bbox_source"] = "type3_scene_paths";
        if (visible[i].has) {
            glyph["visible_ink_bbox_page"] = py::cast(visible[i].bbox);
            glyph["visible_ink_bbox_confidence"] = "estimated";
            glyph["visible_ink_bbox_is_exact"] = false;
        } else {
            glyph["visible_ink_bbox_page"] = py::none();
            glyph["visible_ink_bbox_confidence"] = "clipped_out";
            glyph["visible_ink_bbox_is_exact"] = false;
        }
        trace[i] = std::move(glyph);
    }
}

static py::dict PageSceneToPyDict(
    const std::shared_ptr<WinExtract::WinPdfDocument>& doc,
    int page_index,
    const ExtractedPage& extracted) {
    py::dict out;
    out["scene_version"] = 3;
    out["page_index"] = page_index;
    out["coordinate_space"] = "PDF user space (origin at bottom-left); use page_geometry.pdf_to_page_matrix for Word/page coordinates";
    out["page_geometry"] = PageGeometryToPyDict(extracted.geo);
    auto color_space_kind_name = [](WinExtract::WinColorSpaceKind kind) {
        switch (kind) {
            case WinExtract::WinColorSpaceKind::DeviceGray: return "DeviceGray";
            case WinExtract::WinColorSpaceKind::DeviceRGB: return "DeviceRGB";
            case WinExtract::WinColorSpaceKind::DeviceCMYK: return "DeviceCMYK";
            case WinExtract::WinColorSpaceKind::Lab: return "Lab";
            case WinExtract::WinColorSpaceKind::ICCBased: return "ICCBased";
            case WinExtract::WinColorSpaceKind::Separation: return "Separation";
            case WinExtract::WinColorSpaceKind::DeviceN: return "DeviceN";
            case WinExtract::WinColorSpaceKind::Indexed: return "Indexed";
            case WinExtract::WinColorSpaceKind::Pattern: return "Pattern";
            default: return "Unknown";
        }
    };
    py::dict color_spaces;
    for (const auto& entry : doc->get_page_color_space_map(page_index)) {
        const auto& cs = entry.second;
        py::dict value;
        value["kind"] = color_space_kind_name(cs.kind);
        value["component_count"] = cs.component_count;
        value["alt_kind"] = color_space_kind_name(cs.alt_kind);
        value["alt_component_count"] = cs.alt_component_count;
        value["lab_white_xyz"] = py::make_tuple(cs.lab_white_x, cs.lab_white_y, cs.lab_white_z);
        value["has_tint_transform"] = cs.has_tint_transform;
        value["tint_function_type"] = cs.tint_function_type;
        value["tint_input_count"] = cs.tint_input_count;
        value["tint_output_count"] = cs.tint_output_count;
        value["tint_n"] = cs.tint_n;
        value["tint_domain"] = cs.tint_domain;
        value["tint_range"] = cs.tint_range;
        value["tint_c0"] = cs.tint_c0;
        value["tint_c1"] = cs.tint_c1;
        value["tint_size"] = cs.tint_size;
        value["tint_bits_per_sample"] = cs.tint_bits_per_sample;
        value["tint_encode"] = cs.tint_encode;
        value["tint_decode"] = cs.tint_decode;
        value["tint_samples_base64"] = cs.tint_samples.empty() ? py::none() : py::cast(Winnerz::base64_encode(cs.tint_samples.data(), static_cast<unsigned int>(cs.tint_samples.size())));
        value["icc_profile_obj_id"] = cs.icc_profile_obj_id > 0 ? py::cast(cs.icc_profile_obj_id) : py::none();
        value["icc_profile_decoded"] = cs.icc_profile_decoded;
        value["icc_profile_base64"] = cs.icc_profile_data.empty() ? py::none() : py::cast(Winnerz::base64_encode(cs.icc_profile_data.data(), static_cast<unsigned int>(cs.icc_profile_data.size())));
        value["has_icc_rgb_profile"] = cs.has_icc_rgb_profile;
        value["icc_rgb_to_xyz"] = cs.icc_rgb_to_xyz;
        auto curve_to_py = [](const WinExtract::WinIccCurve& curve) {
            py::dict item;
            item["type"] = static_cast<int>(curve.type);
            item["gamma"] = curve.gamma;
            item["table"] = curve.table;
            return item;
        };
        value["icc_trc_r"] = curve_to_py(cs.icc_trc_r);
        value["icc_trc_g"] = curve_to_py(cs.icc_trc_g);
        value["icc_trc_b"] = curve_to_py(cs.icc_trc_b);
        color_spaces[py::str(entry.first)] = std::move(value);
    }
    out["color_spaces"] = std::move(color_spaces);
    py::list output_intents;
    for (const auto& intent : doc->get_document_output_intents()) {
        py::dict value;
        value["object_id"] = intent.object_id;
        value["subtype"] = intent.subtype;
        value["output_condition"] = intent.output_condition;
        value["output_condition_identifier"] = intent.output_condition_identifier;
        value["registry_name"] = intent.registry_name;
        value["info"] = intent.info;
        value["raw_dictionary"] = intent.raw_dictionary;
        value["destination_profile_object_id"] = intent.destination_profile_object_id > 0
            ? py::cast(intent.destination_profile_object_id) : py::none();
        value["destination_profile_dictionary"] = intent.destination_profile_dictionary.empty()
            ? py::none() : py::cast(intent.destination_profile_dictionary);
        value["destination_profile_decoded"] = intent.destination_profile_decoded;
        value["destination_profile_base64"] = intent.destination_profile_data.empty()
            ? py::none() : py::cast(Winnerz::base64_encode(intent.destination_profile_data.data(), static_cast<unsigned int>(intent.destination_profile_data.size())));
        output_intents.append(std::move(value));
    }
    out["output_intents"] = std::move(output_intents);
    out["tagged_structure_tree_present"] = doc->has_structure_tree();
    const int struct_parents_key = doc->get_page_struct_parents_key(page_index);
    out["struct_parents_key"] = struct_parents_key >= 0 ? py::cast(struct_parents_key) : py::none();
    py::list structure_marks;
    for (const auto& mark : doc->get_page_structure_marks(page_index)) {
        py::dict node;
        node["mcid"] = mark.mcid;
        node["structure_object_id"] = mark.structure_object_id > 0 ? py::cast(mark.structure_object_id) : py::none();
        node["parent_structure_object_id"] = mark.parent_structure_object_id > 0 ? py::cast(mark.parent_structure_object_id) : py::none();
        node["page_object_id"] = mark.page_object_id > 0 ? py::cast(mark.page_object_id) : py::none();
        node["role"] = mark.role;
        node["alt_raw"] = mark.alt_raw.empty() ? py::none() : py::cast(mark.alt_raw);
        node["title_raw"] = mark.title_raw.empty() ? py::none() : py::cast(mark.title_raw);
        node["content_stream_obj_id"] = mark.content_stream_obj_id > 0 ? py::cast(mark.content_stream_obj_id) : py::none();
        node["annotation_obj_id"] = mark.annotation_obj_id > 0 ? py::cast(mark.annotation_obj_id) : py::none();
        node["reading_order"] = mark.reading_order;
        node["is_object_reference"] = mark.is_object_reference;
        node["actual_text"] = mark.actual_text.empty() ? py::none() : py::cast(mark.actual_text);
        node["mapping_source"] = mark.mapping_source;
        node["structure_path"] = mark.structure_path;
        structure_marks.append(std::move(node));
    }
    out["structure_marks"] = std::move(structure_marks);

    py::list trace = TextTraceToPyList(doc, page_index, extracted.text_trace, extracted.geo);
    AttachType3SceneInkGeometry(trace, extracted.page, extracted.geo);
    py::list items;
    for (const auto& scene_item : extracted.page.scene) {
        py::dict item;
        item["id"] = "page:" + std::to_string(page_index) + ":paint:" + std::to_string(scene_item.paint_order);
        item["paint_order"] = scene_item.paint_order;
        item["text_trace_index"] = scene_item.text_trace_index >= 0
            ? py::cast(scene_item.text_trace_index) : py::none();
        if (scene_item.source_content_obj_id > 0) item["source_content_obj_id"] = scene_item.source_content_obj_id;
        else item["source_content_obj_id"] = py::none();
        item["fill_alpha"] = scene_item.fill_alpha;
        item["stroke_alpha"] = scene_item.stroke_alpha;
        item["alpha_is_shape"] = scene_item.alpha_is_shape;
        item["text_knockout"] = scene_item.text_knockout;
        item["blend_mode"] = scene_item.blend_mode;
        item["blend_mode_raw"] = scene_item.blend_mode_raw.empty() ? py::none() : py::cast(scene_item.blend_mode_raw);
        item["rendering_intent"] = scene_item.rendering_intent;
        item["flatness_tolerance"] = scene_item.flatness_tolerance;
        item["soft_mask_mode"] = scene_item.soft_mask_mode;
        item["soft_mask_dictionary"] = scene_item.soft_mask_dictionary.empty() ? py::none() : py::cast(scene_item.soft_mask_dictionary);
        item["soft_mask_transfer_obj_id"] = scene_item.soft_mask_transfer_obj_id > 0 ? py::cast(scene_item.soft_mask_transfer_obj_id) : py::none();
        item["soft_mask_background"] = scene_item.soft_mask_background;
        item["overprint_fill"] = scene_item.overprint_fill;
        item["overprint_stroke"] = scene_item.overprint_stroke;
        item["overprint_mode"] = scene_item.overprint_mode;
        item["has_overprint_fill"] = scene_item.has_overprint_fill;
        item["has_overprint_stroke"] = scene_item.has_overprint_stroke;
        item["has_overprint_mode"] = scene_item.has_overprint_mode;
        item["transparency_group_obj_id"] = scene_item.transparency_group_obj_id > 0 ? py::cast(scene_item.transparency_group_obj_id) : py::none();
        item["transparency_group_color_space"] = scene_item.transparency_group_color_space.empty() ? py::none() : py::cast(scene_item.transparency_group_color_space);
        item["transparency_group_dictionary"] = scene_item.transparency_group_dictionary.empty() ? py::none() : py::cast(scene_item.transparency_group_dictionary);
        item["transparency_group_isolated"] = scene_item.transparency_group_isolated;
        item["transparency_group_knockout"] = scene_item.transparency_group_knockout;
        item["has_transparency_group"] = scene_item.has_transparency_group;
        item["actual_text"] = scene_item.actual_text.empty() ? py::none() : py::cast(scene_item.actual_text);
        if (scene_item.soft_mask_obj_id >= 0) item["soft_mask_obj_id"] = scene_item.soft_mask_obj_id;
        else item["soft_mask_obj_id"] = py::none();
        item["clip_paths"] = SceneClipPathsToPyList(scene_item.clip_paths);
        item["marked_content_tags"] = scene_item.marked_content_tags;
        item["marked_content_id"] = scene_item.marked_content_id >= 0 ? py::cast(scene_item.marked_content_id) : py::none();
        item["optional_content_name"] = scene_item.optional_content_name.empty() ? py::none() : py::cast(scene_item.optional_content_name);
        item["optional_content_obj_id"] = scene_item.optional_content_obj_id > 0 ? py::cast(scene_item.optional_content_obj_id) : py::none();
        item["optional_content_dictionary"] = scene_item.optional_content_dictionary.empty() ? py::none() : py::cast(scene_item.optional_content_dictionary);
        py::list source_refs;
        item["source_object_id"] = py::none();
        if (scene_item.optional_content_obj_id > 0) {
            py::dict ref; ref["role"] = "optional_content_group"; ref["object_id"] = scene_item.optional_content_obj_id;
            ref["resource_name"] = scene_item.optional_content_name; source_refs.append(std::move(ref));
        }
        if (scene_item.source_content_obj_id > 0) {
            py::dict ref;
            ref["role"] = "content_stream";
            ref["object_id"] = scene_item.source_content_obj_id;
            ref["resource_name"] = "";
            source_refs.append(std::move(ref));
        }
        item["has_bbox"] = scene_item.has_bbox;
        if (scene_item.has_bbox) {
            item["bbox"] = py::make_tuple(scene_item.bbox.x0, scene_item.bbox.y0,
                                           scene_item.bbox.x1, scene_item.bbox.y1);
        } else {
            item["bbox"] = py::none();
        }
        item["has_clip_box"] = scene_item.has_clip_box;
        if (scene_item.has_clip_box) {
            item["clip_box"] = py::make_tuple(scene_item.clip_box.x0, scene_item.clip_box.y0,
                                               scene_item.clip_box.x1, scene_item.clip_box.y1);
        } else {
            item["clip_box"] = py::none();
        }

        switch (scene_item.type) {
            case WinExtract::WinSceneItemType::TEXT_GLYPH:
                item["type"] = "text_glyph";
                item["text_trace_index"] = scene_item.text_trace_index;
                if (scene_item.text_trace_index >= 0 &&
                    static_cast<size_t>(scene_item.text_trace_index) < trace.size()) {
                    py::dict glyph = trace[static_cast<size_t>(scene_item.text_trace_index)];
                    item["glyph"] = glyph;
                    item["ink_bbox_page"] = glyph["ink_bbox_page"];
                    item["visible_ink_bbox_page"] = glyph["visible_ink_bbox_page"];
                    item["ink_bbox_confidence"] = glyph["ink_bbox_confidence"];
                    item["visible_ink_bbox_confidence"] = glyph["visible_ink_bbox_confidence"];
                    item["ink_bbox_is_exact"] = glyph["ink_bbox_is_exact"];
                    item["visible_ink_bbox_is_exact"] = glyph["visible_ink_bbox_is_exact"];
                    item["ink_bbox_source"] = glyph["ink_bbox_source"];
                    const int font_obj_id = glyph["font_obj_id"].cast<int>();
                    if (font_obj_id > 0) {
                        py::dict ref;
                        ref["role"] = "font";
                        ref["object_id"] = font_obj_id;
                        ref["resource_name"] = glyph["font_resource"];
                        source_refs.append(std::move(ref));
                    }
                    const bool has_bbox = glyph["has_quad"].cast<bool>();
                    item["has_bbox"] = has_bbox;
                    if (has_bbox) {
                        item["bbox"] = glyph["bbox_pdf"];
                        item["quad_pdf"] = glyph["quad_pdf"];
                        item["quad_page"] = glyph["quad_page"];
                    }
                }
                break;
            case WinExtract::WinSceneItemType::IMAGE:
                item["type"] = "image";
                item["resource_name"] = scene_item.resource_name;
                item["resource_obj_id"] = scene_item.resource_obj_id;
                if (scene_item.resource_smask_obj_id > 0) item["resource_smask_obj_id"] = scene_item.resource_smask_obj_id;
                else item["resource_smask_obj_id"] = py::none();
                if (scene_item.resource_mask_obj_id > 0) item["resource_mask_obj_id"] = scene_item.resource_mask_obj_id;
                else item["resource_mask_obj_id"] = py::none();
                item["image_mask"] = scene_item.image_mask;
                item["image_interpolate"] = scene_item.image_interpolate;
                item["image_smask_in_data"] = scene_item.image_smask_in_data;
                item["image_mask_color_key"] = scene_item.image_mask_color_key;
                item["width"] = scene_item.image_width;
                item["height"] = scene_item.image_height;
                item["bits_per_component"] = scene_item.bits_per_component;
                item["color_space"] = scene_item.color_space;
                item["filter"] = scene_item.filter;
                item["decode"] = scene_item.image_decode;
                item["indexed_palette_base64"] = scene_item.image_indexed_palette.empty()
                    ? py::none() : py::cast(Winnerz::base64_encode(scene_item.image_indexed_palette.data(),
                        static_cast<unsigned int>(scene_item.image_indexed_palette.size())));
                if (scene_item.resource_obj_id > 0) {
                    item["source_object_id"] = scene_item.resource_obj_id;
                    py::dict ref;
                    ref["role"] = "image_xobject";
                    ref["object_id"] = scene_item.resource_obj_id;
                    ref["resource_name"] = scene_item.resource_name;
                    source_refs.append(std::move(ref));
                }
                if (scene_item.resource_smask_obj_id > 0) {
                    py::dict ref;
                    ref["role"] = "image_soft_mask";
                    ref["object_id"] = scene_item.resource_smask_obj_id;
                    ref["resource_name"] = scene_item.resource_name;
                    source_refs.append(std::move(ref));
                }
                if (scene_item.resource_mask_obj_id > 0) {
                    py::dict ref;
                    ref["role"] = "image_mask";
                    ref["object_id"] = scene_item.resource_mask_obj_id;
                    ref["resource_name"] = scene_item.resource_name;
                    source_refs.append(std::move(ref));
                }
                item["transform"] = scene_item.transform;
                break;
            case WinExtract::WinSceneItemType::INLINE_IMAGE:
                item["type"] = "inline_image";
                item["transform"] = scene_item.transform;
                item["raw_dictionary"] = scene_item.raw_dictionary;
                item["width"] = scene_item.image_width;
                item["height"] = scene_item.image_height;
                item["bits_per_component"] = scene_item.bits_per_component;
                item["color_space"] = scene_item.color_space;
                item["filter"] = scene_item.filter;
                item["encoded_data_base64"] = Winnerz::base64_encode(
                    scene_item.encoded_data.data(), static_cast<unsigned int>(scene_item.encoded_data.size()));
                break;
            case WinExtract::WinSceneItemType::SHADING:
            case WinExtract::WinSceneItemType::PATTERN:
            case WinExtract::WinSceneItemType::ANNOTATION:
                item["type"] = scene_item.type == WinExtract::WinSceneItemType::SHADING ? "shading" :
                                scene_item.type == WinExtract::WinSceneItemType::PATTERN ? "pattern" : "annotation";
                item["resource_kind"] = scene_item.resource_kind;
                item["resource_name"] = scene_item.resource_name;
                if (scene_item.resource_obj_id > 0) item["resource_obj_id"] = scene_item.resource_obj_id;
                else item["resource_obj_id"] = py::none();
                item["raw_dictionary"] = scene_item.raw_dictionary;
                item["transform"] = scene_item.transform;
                if (!scene_item.encoded_data.empty()) item["resource_stream_base64"] = Winnerz::base64_encode(
                    scene_item.encoded_data.data(), static_cast<unsigned int>(scene_item.encoded_data.size()));
                if (scene_item.type == WinExtract::WinSceneItemType::SHADING && scene_item.resource_obj_id > 0) {
                    item["source_object_id"] = scene_item.resource_obj_id;
                    py::dict ref; ref["role"] = "shading_resource"; ref["object_id"] = scene_item.resource_obj_id;
                    ref["resource_name"] = scene_item.resource_name; source_refs.append(std::move(ref));
                }
                if (scene_item.type == WinExtract::WinSceneItemType::ANNOTATION) {
                    item["annotation_obj_id"] = scene_item.annotation_obj_id;
                    item["appearance_obj_id"] = scene_item.appearance_obj_id > 0 ? py::cast(scene_item.appearance_obj_id) : py::none();
                    item["appearance_mode"] = scene_item.appearance_mode;
                    item["appearance_mode_requested"] = scene_item.appearance_mode_requested;
                    item["appearance_mode_fallback"] = scene_item.appearance_mode_fallback;
                    item["appearance_raw_dictionary"] = scene_item.appearance_raw_dictionary;
                    item["appearance_resources_dictionary"] = scene_item.appearance_resources_dictionary;
                    item["appearance_stream_base64"] = scene_item.appearance_decoded_stream.empty()
                        ? py::none() : py::cast(Winnerz::base64_encode(scene_item.appearance_decoded_stream.data(),
                            static_cast<unsigned int>(scene_item.appearance_decoded_stream.size())));
                    item["appearance_bbox"] = scene_item.has_appearance_bbox
                        ? py::cast(scene_item.appearance_bbox) : py::none();
                    item["appearance_matrix"] = scene_item.has_appearance_matrix
                        ? py::cast(scene_item.appearance_matrix) : py::none();
                    item["appearance_interpreted"] = scene_item.appearance_interpreted;
                    item["appearance_stream_decoded"] = scene_item.appearance_stream_decoded;
                    item["subtype"] = scene_item.annotation_subtype;
                    item["contents_raw"] = scene_item.annotation_contents_raw;
                    item["flags"] = scene_item.annotation_flags;
                    item["struct_parent_key"] = scene_item.annotation_struct_parent_key >= 0 ? py::cast(scene_item.annotation_struct_parent_key) : py::none();
                    item["structure_object_id"] = scene_item.annotation_structure_object_id > 0 ? py::cast(scene_item.annotation_structure_object_id) : py::none();
                    item["structure_parent_object_id"] = scene_item.annotation_structure_parent_object_id > 0 ? py::cast(scene_item.annotation_structure_parent_object_id) : py::none();
                    item["structure_reading_order"] = scene_item.annotation_structure_reading_order >= 0 ? py::cast(scene_item.annotation_structure_reading_order) : py::none();
                    item["structure_role"] = scene_item.annotation_structure_role.empty() ? py::none() : py::cast(scene_item.annotation_structure_role);
                    item["structure_path"] = scene_item.annotation_structure_path;
                    item["actual_text"] = scene_item.annotation_actual_text.empty() ? py::none() : py::cast(scene_item.annotation_actual_text);
                    item["source_object_id"] = scene_item.annotation_obj_id;
                    py::dict ref; ref["role"] = "annotation"; ref["object_id"] = scene_item.annotation_obj_id;
                    ref["resource_name"] = scene_item.annotation_subtype; source_refs.append(std::move(ref));
                    if (scene_item.appearance_obj_id > 0) {
                        py::dict ap; ap["role"] = "annotation_appearance"; ap["object_id"] = scene_item.appearance_obj_id;
                        ap["resource_name"] = scene_item.annotation_subtype; source_refs.append(std::move(ap));
                    }
                }
                break;
            case WinExtract::WinSceneItemType::VECTOR_PATH: {
                item["type"] = "vector_path";
                item["paint_operator"] = scene_item.paint_operator;
                item["fill"] = scene_item.fill;
                item["stroke"] = scene_item.stroke;
                item["even_odd_fill"] = scene_item.even_odd_fill;
                item["fill_color_rgb"] = scene_item.fill_color;
                item["stroke_color_rgb"] = scene_item.stroke_color;
                item["fill_color_space"] = scene_item.fill_color_space;
                item["fill_color_components"] = scene_item.fill_color_components;
                item["stroke_color_space"] = scene_item.stroke_color_space;
                item["stroke_color_components"] = scene_item.stroke_color_components;
                if (scene_item.has_path_source_ctm) item["path_source_ctm"] = scene_item.path_source_ctm;
                else item["path_source_ctm"] = py::none();
                if (scene_item.has_line_width) item["line_width"] = scene_item.line_width;
                else item["line_width"] = py::none();
                item["line_cap"] = scene_item.line_cap;
                item["line_join"] = scene_item.line_join;
                item["miter_limit"] = scene_item.miter_limit;
                item["dash_phase"] = scene_item.dash_phase;
                item["dashes"] = scene_item.dashes;
                item["fill_pattern_name"] = scene_item.fill_pattern_name.empty() ? py::none() : py::cast(scene_item.fill_pattern_name);
                item["fill_pattern_obj_id"] = scene_item.fill_pattern_obj_id > 0 ? py::cast(scene_item.fill_pattern_obj_id) : py::none();
                item["fill_pattern_dictionary"] = scene_item.fill_pattern_dictionary;
                item["fill_pattern_stream_base64"] = scene_item.fill_pattern_stream.empty() ? py::none() : py::cast(Winnerz::base64_encode(scene_item.fill_pattern_stream.data(), static_cast<unsigned int>(scene_item.fill_pattern_stream.size())));
                item["stroke_pattern_name"] = scene_item.stroke_pattern_name.empty() ? py::none() : py::cast(scene_item.stroke_pattern_name);
                item["stroke_pattern_obj_id"] = scene_item.stroke_pattern_obj_id > 0 ? py::cast(scene_item.stroke_pattern_obj_id) : py::none();
                item["stroke_pattern_dictionary"] = scene_item.stroke_pattern_dictionary;
                item["stroke_pattern_stream_base64"] = scene_item.stroke_pattern_stream.empty() ? py::none() : py::cast(Winnerz::base64_encode(scene_item.stroke_pattern_stream.data(), static_cast<unsigned int>(scene_item.stroke_pattern_stream.size())));
                if (scene_item.fill_pattern_obj_id > 0) { py::dict ref; ref["role"] = "fill_pattern"; ref["object_id"] = scene_item.fill_pattern_obj_id; ref["resource_name"] = scene_item.fill_pattern_name; source_refs.append(std::move(ref)); }
                if (scene_item.stroke_pattern_obj_id > 0) { py::dict ref; ref["role"] = "stroke_pattern"; ref["object_id"] = scene_item.stroke_pattern_obj_id; ref["resource_name"] = scene_item.stroke_pattern_name; source_refs.append(std::move(ref)); }
                item["path"] = ScenePathToPyList(scene_item.path);
                break;
            }
        }
        item["source_refs"] = source_refs;
        items.append(item);
    }
    out["items"] = items;
    py::list operator_diagnostics;
    py::list unhandled_operators;
    std::set<std::string> seen_unhandled_operators;
    py::list incomplete_features;
    std::set<std::string> seen_incomplete_features;
    for (const auto& diagnostic : extracted.page.scene_operator_diagnostics) {
        py::dict item;
        item["code"] = diagnostic.code;
        item["operator"] = diagnostic.operator_name;
        item["message"] = diagnostic.message;
        item["resource_name"] = diagnostic.resource_name.empty() ? py::none() : py::cast(diagnostic.resource_name);
        item["source_content_obj_id"] = diagnostic.source_content_obj_id > 0
            ? py::cast(diagnostic.source_content_obj_id) : py::none();
        item["stream_offset"] = diagnostic.stream_offset;
        operator_diagnostics.append(std::move(item));
        if (diagnostic.code == "unhandled_operator" &&
            seen_unhandled_operators.insert(diagnostic.operator_name).second) {
            unhandled_operators.append(diagnostic.operator_name);
        }
        if (seen_incomplete_features.insert(diagnostic.code).second) {
            incomplete_features.append(diagnostic.code);
        }
    }
    out["scene_operator_diagnostics"] = operator_diagnostics;
    out["has_unhandled_operators"] = py::len(unhandled_operators) > 0;
    out["unhandled_operators"] = unhandled_operators;
    out["has_incomplete_scene"] = py::len(incomplete_features) > 0;
    out["incomplete_features"] = incomplete_features;
    return out;
}

static std::array<float, 4> LoadPageRect(const std::shared_ptr<WinExtract::WinPdfDocument>& doc, int page_index) {
    ValidatePageIndex(doc, page_index);
    const WinExtract::WinPageGeometry geo = doc->get_page_geometry(page_index);
    wz_matrix ctm = ComputePageCTM(geo);
    std::array<float, 4> crop_arr = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};
    std::array<float, 4> bbox = wz_transform_rect(crop_arr, ctm);
    const float width = std::max(0.0f, bbox[2] - bbox[0]);
    const float height = std::max(0.0f, bbox[3] - bbox[1]);
    return {0.0f, 0.0f, width, height};
}

#include <Python.h>

static json ExtractedPageToJson(const ExtractedPage& extracted, int page_index, bool include_chars, bool sort_output) {
    wz_matrix ctm = ComputePageCTM(extracted.geo);
    std::array<float, 4> crop_arr = {extracted.geo.cropbox.x0, extracted.geo.cropbox.y0, extracted.geo.cropbox.x1, extracted.geo.cropbox.y1};
    std::array<float, 4> page_bbox = wz_transform_rect(crop_arr, ctm);

    const float width = std::max(0.0f, page_bbox[2] - page_bbox[0]);
    const float height = std::max(0.0f, page_bbox[3] - page_bbox[1]);

    json out;
    out["page_num"] = page_index;
    out["width"] = width;
    out["height"] = height;

    std::vector<const WinExtract::WinBlock*> sorted_blocks;
    for (const auto& block : extracted.page.blocks) {
        sorted_blocks.push_back(&block);
    }

    if (sort_output) {
        std::stable_sort(sorted_blocks.begin(), sorted_blocks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
            auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
            
            // Làm tròn tọa độ Y xuống bội số của 2.0 để gom dòng chính xác tuyệt đối
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);

            if (y_a != y_b) {
                return y_a < y_b;
            }
            return ab[0] < bb[0];
        });
    }

    json blocks_list = json::array();
    for (const auto* block_ptr : sorted_blocks) {
        const auto& block = *block_ptr;
        json block_dict;
        block_dict["type"] = block.type == WinExtract::BlockType::TEXT ? 0 : 1;

        const auto block_bbox = wz_transform_rect({block.bbox.x0, block.bbox.y0, block.bbox.x1, block.bbox.y1}, ctm);
        block_dict["bbox"] = {block_bbox[0], block_bbox[1], block_bbox[2], block_bbox[3]};

        if (block.type == WinExtract::BlockType::IMAGE) {
            block_dict["width"] = block.image_width;
            block_dict["height"] = block.image_height;
            block_dict["ext"] = block.image_ext;
            block_dict["image"] = block.image_base64;
            if (!block.image_color_space.empty()) {
                block_dict["color_space"] = block.image_color_space;
            }
            if (!block.image_decode.empty()) {
                block_dict["decode_array"] = block.image_decode;
            }
            blocks_list.push_back(std::move(block_dict));
            continue;
        }

        json lines_list = json::array();
        for (const auto& line : block.lines) {
            json line_dict;
            const auto line_bbox = wz_transform_rect({line.bbox.x0, line.bbox.y0, line.bbox.x1, line.bbox.y1}, ctm);
            line_dict["bbox"] = {line_bbox[0], line_bbox[1], line_bbox[2], line_bbox[3]};
            line_dict["wmode"] = line.wmode;

            std::array<float, 2> t_dir = wz_transform_point(line.dir.x, line.dir.y, ctm);
            std::array<float, 2> t_orig = wz_transform_point(0, 0, ctm);
            line_dict["dir"] = {t_dir[0] - t_orig[0], t_dir[1] - t_orig[1]};

            const auto spans = BuildLineSpans(line);
            json spans_list = json::array();
            for (const auto& span : spans) {
                json span_dict;
                span_dict["text"] = SpanText(span);

                const auto span_bbox = wz_transform_rect({span.bbox.x0, span.bbox.y0, span.bbox.x1, span.bbox.y1}, ctm);
                span_dict["bbox"] = {span_bbox[0], span_bbox[1], span_bbox[2], span_bbox[3]};

                std::array<float, 2> origin;
                if (!span.chars.empty()) {
                    origin = wz_transform_point(span.chars.front()->origin.x, span.chars.front()->origin.y, ctm);
                } else {
                    origin = wz_transform_point(span.bbox.x0, span.bbox.y0, ctm);
                }
                span_dict["origin"] = {origin[0], origin[1]};

                span_dict["font"] = span.font_name;
                span_dict["size"] = span.font_size;
                span_dict["ascender"] = span.ascender;
                span_dict["descender"] = span.descender;
                span_dict["color"] = span.color;
                
                int flags = SpanFlags(span);
                span_dict["flags"] = flags;

                if (include_chars) {
                    json chars_list = json::array();
                    for (const auto* ch : span.chars) {
                        if (ch == nullptr) continue;
                        json ch_dict;
                        ch_dict["c"] = Utf8FromCodepoint(ch->c);
                        ch_dict["u"] = ch->c;
                        
                        const auto ch_origin = wz_transform_point(ch->origin.x, ch->origin.y, ctm);
                        ch_dict["origin"] = {ch_origin[0], ch_origin[1]};
                        
                        const auto q = QuadToBBox(ch->quad);
                        const auto bbox = wz_transform_rect(q, ctm);
                        ch_dict["bbox"] = {bbox[0], bbox[1], bbox[2], bbox[3]};
                        ch_dict["bidi"] = ch->bidi;
                        ch_dict["wmode"] = span.wmode;
                        ch_dict["flags"] = flags;
                        
                        chars_list.push_back(std::move(ch_dict));
                    }
                    span_dict["chars"] = std::move(chars_list);
                }
                spans_list.push_back(std::move(span_dict));
            }
            line_dict["spans"] = std::move(spans_list);
            lines_list.push_back(std::move(line_dict));
        }
        block_dict["lines"] = std::move(lines_list);
        blocks_list.push_back(std::move(block_dict));
    }
    out["blocks"] = std::move(blocks_list);
    return out;
}

static py::object DictToRawPyDict(const ExtractedPage& extracted, int page_index, bool include_chars, bool sort_output) {
    wz_matrix ctm = ComputePageCTM(extracted.geo);
    std::array<float, 4> crop_arr = {extracted.geo.cropbox.x0, extracted.geo.cropbox.y0, extracted.geo.cropbox.x1, extracted.geo.cropbox.y1};
    std::array<float, 4> page_bbox = wz_transform_rect(crop_arr, ctm);

    const float width = std::max(0.0f, page_bbox[2] - page_bbox[0]);
    const float height = std::max(0.0f, page_bbox[3] - page_bbox[1]);

    PyObject* out = PyDict_New();
    
    PyObject* py_page_index = PyLong_FromLong(page_index);
    PyDict_SetItemString(out, "page_num", py_page_index);
    Py_DECREF(py_page_index);

    PyObject* py_width = PyFloat_FromDouble(width);
    PyDict_SetItemString(out, "width", py_width);
    Py_DECREF(py_width);

    PyObject* py_height = PyFloat_FromDouble(height);
    PyDict_SetItemString(out, "height", py_height);
    Py_DECREF(py_height);

    std::vector<const WinExtract::WinBlock*> sorted_blocks;
    for (const auto& block : extracted.page.blocks) {
        sorted_blocks.push_back(&block);
    }
    if (sort_output) {
        std::stable_sort(sorted_blocks.begin(), sorted_blocks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
            auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
            
            // Làm tròn tọa độ Y xuống bội số của 2.0 để gom dòng chính xác tuyệt đối
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);

            if (y_a != y_b) {
                return y_a < y_b;
            }
            return ab[0] < bb[0];
        });
    }

    PyObject* blocks_list = PyList_New(sorted_blocks.size());
    for (size_t b_idx = 0; b_idx < sorted_blocks.size(); ++b_idx) {
        const auto& block = *sorted_blocks[b_idx];
        PyObject* block_dict = PyDict_New();
        
        PyObject* type_val = PyLong_FromLong(block.type == WinExtract::BlockType::TEXT ? 0 : 1);
        PyDict_SetItemString(block_dict, "type", type_val);
        Py_DECREF(type_val);

        const auto block_bbox = wz_transform_rect({block.bbox.x0, block.bbox.y0, block.bbox.x1, block.bbox.y1}, ctm);
        PyObject* bbox_tuple = PyTuple_New(4);
        PyTuple_SET_ITEM(bbox_tuple, 0, PyFloat_FromDouble(block_bbox[0]));
        PyTuple_SET_ITEM(bbox_tuple, 1, PyFloat_FromDouble(block_bbox[1]));
        PyTuple_SET_ITEM(bbox_tuple, 2, PyFloat_FromDouble(block_bbox[2]));
        PyTuple_SET_ITEM(bbox_tuple, 3, PyFloat_FromDouble(block_bbox[3]));
        PyDict_SetItemString(block_dict, "bbox", bbox_tuple);
        Py_DECREF(bbox_tuple);
        
        PyObject* lines_list = PyList_New(block.lines.size());
        for (size_t l_idx = 0; l_idx < block.lines.size(); ++l_idx) {
            const auto& line = block.lines[l_idx];
            PyObject* line_dict = PyDict_New();
            
            const auto line_bbox = wz_transform_rect({line.bbox.x0, line.bbox.y0, line.bbox.x1, line.bbox.y1}, ctm);
            PyObject* l_bbox_tuple = PyTuple_New(4);
            PyTuple_SET_ITEM(l_bbox_tuple, 0, PyFloat_FromDouble(line_bbox[0]));
            PyTuple_SET_ITEM(l_bbox_tuple, 1, PyFloat_FromDouble(line_bbox[1]));
            PyTuple_SET_ITEM(l_bbox_tuple, 2, PyFloat_FromDouble(line_bbox[2]));
            PyTuple_SET_ITEM(l_bbox_tuple, 3, PyFloat_FromDouble(line_bbox[3]));
            PyDict_SetItemString(line_dict, "bbox", l_bbox_tuple);
            Py_DECREF(l_bbox_tuple);

            PyObject* wmode_val = PyLong_FromLong(line.wmode);
            PyDict_SetItemString(line_dict, "wmode", wmode_val);
            Py_DECREF(wmode_val);

            std::array<float, 2> t_dir = wz_transform_point(line.dir.x, line.dir.y, ctm);
            std::array<float, 2> t_orig = wz_transform_point(0, 0, ctm);
            PyObject* dir_tuple = PyTuple_New(2);
            PyTuple_SET_ITEM(dir_tuple, 0, PyFloat_FromDouble(t_dir[0] - t_orig[0]));
            PyTuple_SET_ITEM(dir_tuple, 1, PyFloat_FromDouble(t_dir[1] - t_orig[1]));
            PyDict_SetItemString(line_dict, "dir", dir_tuple);
            Py_DECREF(dir_tuple);

            const auto spans = BuildLineSpans(line);
            PyObject* spans_list = PyList_New(spans.size());
            for (size_t s_idx = 0; s_idx < spans.size(); ++s_idx) {
                const auto& span = spans[s_idx];
                PyObject* span_dict = PyDict_New();
                
                std::string span_text = SpanText(span);
                PyObject* text_val = PyUnicode_FromStringAndSize(span_text.data(), span_text.size());
                PyDict_SetItemString(span_dict, "text", text_val);
                Py_DECREF(text_val);

                const auto span_bbox = wz_transform_rect({span.bbox.x0, span.bbox.y0, span.bbox.x1, span.bbox.y1}, ctm);
                PyObject* s_bbox_tuple = PyTuple_New(4);
                PyTuple_SET_ITEM(s_bbox_tuple, 0, PyFloat_FromDouble(span_bbox[0]));
                PyTuple_SET_ITEM(s_bbox_tuple, 1, PyFloat_FromDouble(span_bbox[1]));
                PyTuple_SET_ITEM(s_bbox_tuple, 2, PyFloat_FromDouble(span_bbox[2]));
                PyTuple_SET_ITEM(s_bbox_tuple, 3, PyFloat_FromDouble(span_bbox[3]));
                PyDict_SetItemString(span_dict, "bbox", s_bbox_tuple);
                Py_DECREF(s_bbox_tuple);

                std::array<float, 2> origin;
                if (!span.chars.empty()) {
                    origin = wz_transform_point(span.chars.front()->origin.x, span.chars.front()->origin.y, ctm);
                } else {
                    origin = wz_transform_point(span.bbox.x0, span.bbox.y0, ctm);
                }
                PyObject* origin_tuple = PyTuple_New(2);
                PyTuple_SET_ITEM(origin_tuple, 0, PyFloat_FromDouble(origin[0]));
                PyTuple_SET_ITEM(origin_tuple, 1, PyFloat_FromDouble(origin[1]));
                PyDict_SetItemString(span_dict, "origin", origin_tuple);
                Py_DECREF(origin_tuple);

                PyObject* font_val = PyUnicode_FromString(span.font_name.c_str());
                PyDict_SetItemString(span_dict, "font", font_val);
                Py_DECREF(font_val);

                PyObject* size_val = PyFloat_FromDouble(span.font_size);
                PyDict_SetItemString(span_dict, "size", size_val);
                Py_DECREF(size_val);

                PyObject* asc_val = PyFloat_FromDouble(span.ascender);
                PyDict_SetItemString(span_dict, "ascender", asc_val);
                Py_DECREF(asc_val);

                PyObject* desc_val = PyFloat_FromDouble(span.descender);
                PyDict_SetItemString(span_dict, "descender", desc_val);
                Py_DECREF(desc_val);

                PyObject* color_val = PyLong_FromLong(span.color);
                PyDict_SetItemString(span_dict, "color", color_val);
                Py_DECREF(color_val);

                int flags = SpanFlags(span);
                PyObject* flags_val = PyLong_FromLong(flags);
                PyDict_SetItemString(span_dict, "flags", flags_val);
                Py_DECREF(flags_val);

                if (include_chars) {
                    size_t num_chars = 0;
                    for (const auto* ch : span.chars) {
                        if (ch != nullptr) num_chars++;
                    }
                    PyObject* chars_list = PyList_New(num_chars);
                    size_t c_idx = 0;
                    for (const auto* ch : span.chars) {
                        if (ch == nullptr) continue;
                        PyObject* ch_dict = PyDict_New();
                        
                        std::string ch_str = Utf8FromCodepoint(ch->c);
                        PyObject* c_val = PyUnicode_FromStringAndSize(ch_str.data(), ch_str.size());
                        PyDict_SetItemString(ch_dict, "c", c_val);
                        Py_DECREF(c_val);

                        PyObject* u_val = PyLong_FromLong(ch->c);
                        PyDict_SetItemString(ch_dict, "u", u_val);
                        Py_DECREF(u_val);

                        PyObject* trace_index_val = nullptr;
                        if (ch->text_trace_index >= 0) {
                            trace_index_val = PyLong_FromLong(ch->text_trace_index);
                        } else {
                            Py_INCREF(Py_None);
                            trace_index_val = Py_None;
                        }
                        PyDict_SetItemString(ch_dict, "text_trace_index", trace_index_val);
                        Py_DECREF(trace_index_val);

                        const auto ch_origin = wz_transform_point(ch->origin.x, ch->origin.y, ctm);
                        PyObject* ch_origin_tup = PyTuple_New(2);
                        PyTuple_SET_ITEM(ch_origin_tup, 0, PyFloat_FromDouble(ch_origin[0]));
                        PyTuple_SET_ITEM(ch_origin_tup, 1, PyFloat_FromDouble(ch_origin[1]));
                        PyDict_SetItemString(ch_dict, "origin", ch_origin_tup);
                        Py_DECREF(ch_origin_tup);

                        const auto q = QuadToBBox(ch->quad);
                        const auto bbox = wz_transform_rect(q, ctm);
                        PyObject* ch_bbox_tup = PyTuple_New(4);
                        PyTuple_SET_ITEM(ch_bbox_tup, 0, PyFloat_FromDouble(bbox[0]));
                        PyTuple_SET_ITEM(ch_bbox_tup, 1, PyFloat_FromDouble(bbox[1]));
                        PyTuple_SET_ITEM(ch_bbox_tup, 2, PyFloat_FromDouble(bbox[2]));
                        PyTuple_SET_ITEM(ch_bbox_tup, 3, PyFloat_FromDouble(bbox[3]));
                        PyDict_SetItemString(ch_dict, "bbox", ch_bbox_tup);
                        Py_DECREF(ch_bbox_tup);

                        PyObject* bidi_val = PyLong_FromLong(ch->bidi);
                        PyDict_SetItemString(ch_dict, "bidi", bidi_val);
                        Py_DECREF(bidi_val);

                        PyObject* wmode_val2 = PyLong_FromLong(span.wmode);
                        PyDict_SetItemString(ch_dict, "wmode", wmode_val2);
                        Py_DECREF(wmode_val2);

                        PyObject* c_flags_val = PyLong_FromLong(flags);
                        PyDict_SetItemString(ch_dict, "flags", c_flags_val);
                        Py_DECREF(c_flags_val);

                        PyList_SET_ITEM(chars_list, c_idx, ch_dict);
                        c_idx++;
                    }
                    PyDict_SetItemString(span_dict, "chars", chars_list);
                    Py_DECREF(chars_list);
                }

                PyList_SET_ITEM(spans_list, s_idx, span_dict);
            }
            PyDict_SetItemString(line_dict, "spans", spans_list);
            Py_DECREF(spans_list);

            PyList_SET_ITEM(lines_list, l_idx, line_dict);
        }
        PyDict_SetItemString(block_dict, "lines", lines_list);
        Py_DECREF(lines_list);
        
        PyList_SET_ITEM(blocks_list, b_idx, block_dict);
    }
    PyDict_SetItemString(out, "blocks", blocks_list);
    Py_DECREF(blocks_list);

    return py::reinterpret_steal<py::object>(out);
}

static py::object BlocksToRawPyList(const ExtractedPage& extracted, bool sort_output) {
    wz_matrix ctm = ComputePageCTM(extracted.geo);
    struct BlockView {
        const WinExtract::WinBlock* block;
        size_t index;
    };

    std::vector<BlockView> blocks;
    blocks.reserve(extracted.page.blocks.size());
    for (size_t i = 0; i < extracted.page.blocks.size(); ++i) {
        blocks.push_back(BlockView{&extracted.page.blocks[i], i});
    }

    if (sort_output) {
        std::stable_sort(blocks.begin(), blocks.end(), [&ctm](const BlockView& a, const BlockView& b) {
            auto ab = wz_transform_rect({a.block->bbox.x0, a.block->bbox.y0, a.block->bbox.x1, a.block->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b.block->bbox.x0, b.block->bbox.y0, b.block->bbox.x1, b.block->bbox.y1}, ctm);
            
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);

            if (y_a != y_b) {
                return y_a < y_b;
            }
            return ab[0] < bb[0]; 
        });
    }

    PyObject* out_list = PyList_New(blocks.size());
    for (size_t i = 0; i < blocks.size(); ++i) {
        const auto& block = *blocks[i].block;

        std::vector<const WinExtract::WinLine*> lines;
        lines.reserve(block.lines.size());
        for (const auto& line : block.lines) {
            lines.push_back(&line);
        }
        
        // TUYỆT ĐỐI KHÔNG sort Lines ở đây nữa.

        std::string block_text;
        for (const auto* line : lines) {
            const auto spans = BuildLineSpans(*line);
            for (const auto& span : spans) {
                for (const auto* ch : span.chars) {
                    if (ch != nullptr) {
                        AppendUtf8Codepoint(block_text, ch->c);
                    }
                }
            }
            block_text += "\n";
        }

        // ... (phần code tạo Dict bên dưới giữ nguyên) ...
        PyObject* block_dict = PyDict_New();
        const auto block_bbox = wz_transform_rect({block.bbox.x0, block.bbox.y0, block.bbox.x1, block.bbox.y1}, ctm);
        
        PyObject* bbox_tuple = PyTuple_New(4);
        PyTuple_SET_ITEM(bbox_tuple, 0, PyFloat_FromDouble(block_bbox[0]));
        PyTuple_SET_ITEM(bbox_tuple, 1, PyFloat_FromDouble(block_bbox[1]));
        PyTuple_SET_ITEM(bbox_tuple, 2, PyFloat_FromDouble(block_bbox[2]));
        PyTuple_SET_ITEM(bbox_tuple, 3, PyFloat_FromDouble(block_bbox[3]));
        PyDict_SetItemString(block_dict, "bbox", bbox_tuple);
        Py_DECREF(bbox_tuple);

        PyObject* text_val = PyUnicode_FromStringAndSize(block_text.data(), block_text.size());
        PyDict_SetItemString(block_dict, "text", text_val);
        Py_DECREF(text_val);

        PyObject* block_no_val = PyLong_FromLong(blocks[i].index);
        PyDict_SetItemString(block_dict, "block_no", block_no_val);
        Py_DECREF(block_no_val);

        PyObject* type_val = PyLong_FromLong(block.type == WinExtract::BlockType::TEXT ? 0 : 1);
        PyDict_SetItemString(block_dict, "type", type_val);
        Py_DECREF(type_val);

        PyList_SET_ITEM(out_list, i, block_dict);
    }
    
    return py::reinterpret_steal<py::object>(out_list);
}

static std::string ExtractTextPlain(const std::shared_ptr<WinExtract::WinPdfDocument>& doc, int page_index, bool sort_output) {
    const ExtractedPage extracted = ExtractTextPage(doc, page_index, sort_output);
    std::string text_out;
    text_out.reserve(8192);

    wz_matrix ctm = ComputePageCTM(extracted.geo);

    std::vector<const WinExtract::WinBlock*> sorted_blocks;
    for (const auto& block : extracted.page.blocks) {
        sorted_blocks.push_back(&block);
    }
    
    // Sort các Blocks (chỉ sort Blocks, KHÔNG sort Lines)
    if (sort_output) {
        std::stable_sort(sorted_blocks.begin(), sorted_blocks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
            auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
            
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);

            if (y_a != y_b) {
                return y_a < y_b;
            }
            return ab[0] < bb[0]; 
        });
    }

    for (size_t b_idx = 0; b_idx < sorted_blocks.size(); ++b_idx) {
        const auto& block = *sorted_blocks[b_idx];
        if (block.type != WinExtract::BlockType::TEXT) continue;
        
        // TUYỆT ĐỐI KHÔNG sort lại Lines. Giữ nguyên thứ tự logic lõi đã build.
        for (size_t l_idx = 0; l_idx < block.lines.size(); ++l_idx) {
            const auto& line = block.lines[l_idx];
            for (size_t c_idx = 0; c_idx < line.chars.size(); ++c_idx) {
                const auto& ch = line.chars[c_idx];
                if (line.joined && c_idx == line.chars.size() - 1 && ch.c == '-') {
                    continue;
                }
                AppendUtf8Codepoint(text_out, ch.c);
            }
            
            if (l_idx < block.lines.size() - 1 && !line.joined) {
                text_out += "\n";
            }
        }
        
        if (b_idx < sorted_blocks.size() - 1) {
            text_out += "\n";
        }
    }
    return text_out;
}

static py::dict RenderPageToBytes(
    const std::string& pdf_path,
    const std::vector<uint8_t>& mem_data,
    int page_index,
    float scale,
    py::object clip_obj) {
    if (scale <= 0.0f) {
        throw std::runtime_error("scale must be > 0");
    }

    std::array<float, 4> clip = {0, 0, 0, 0};
    const std::array<float, 4>* clip_ptr = nullptr;
    if (!clip_obj.is_none()) {
        clip = clip_obj.cast<std::array<float, 4>>();
        clip_ptr = &clip;
    }

    winnerz::PreviewImage preview;
    std::string error_message;
    if (!winnerz::RenderPdfPagePreview(pdf_path, mem_data, page_index, scale, clip_ptr, preview, &error_message)) {
        throw std::runtime_error("render_page_to_bytes failed: " + error_message);
    }

    py::dict out;
    out["width"] = preview.width;
    out["height"] = preview.height;
    out["channels"] = preview.channels;
    out["stride"] = preview.stride;
    out["samples"] = py::bytes(
        reinterpret_cast<const char*>(preview.rgba.data()),
        static_cast<py::ssize_t>(preview.rgba.size()));
    return out;
}

static py::list ExtractDrawingsToPyList(
    const std::string& pdf_path,
    const std::vector<uint8_t>& mem_data,
    int page_index) {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
    static std::once_flag pdfium_init_once;
    static bool pdfium_ready = false;
    std::call_once(pdfium_init_once, []() {
        FPDF_InitLibrary();
        pdfium_ready = true;
    });
    if (!pdfium_ready) {
        return py::list();
    }

    FPDF_DOCUMENT document = nullptr;
    if (!mem_data.empty()) {
        document = FPDF_LoadMemDocument64(mem_data.data(), mem_data.size(), nullptr);
    } else if (!pdf_path.empty()) {
        document = FPDF_LoadDocument(pdf_path.c_str(), nullptr);
    }
    if (!document) {
        return py::list();
    }

    const int page_count = FPDF_GetPageCount(document);
    if (page_index < 0 || page_index >= page_count) {
        FPDF_CloseDocument(document);
        return py::list();
    }

    FPDF_PAGE page = FPDF_LoadPage(document, page_index);
    if (!page) {
        FPDF_CloseDocument(document);
        return py::list();
    }

    const std::vector<Winnerz::WzDrawingItem> drawings = Winnerz::GetDrawingsFromPdfium(page);
    py::list out;
    for (const auto& d : drawings) {
        py::dict item;
        item["type"] = d.type;
        item["scissor_clip"] = py::make_tuple(d.scissor_clip.x0, d.scissor_clip.y0, d.scissor_clip.x1, d.scissor_clip.y1);
        if (!d.fill_color.components.empty()) {
            py::dict fill_color;
            py::list comps;
            for (auto c : d.fill_color.components) comps.append(c);
            fill_color["components"] = comps;
            fill_color["alpha"] = d.fill_color.alpha;
            item["fill_color"] = fill_color;
        }
        if (!d.stroke_color.components.empty()) {
            py::dict stroke_color;
            py::list comps;
            for (auto c : d.stroke_color.components) comps.append(c);
            stroke_color["components"] = comps;
            stroke_color["alpha"] = d.stroke_color.alpha;
            item["stroke_color"] = stroke_color;
        }
        item["ctm"] = py::make_tuple(d.ctm.a, d.ctm.b, d.ctm.c, d.ctm.d, d.ctm.e, d.ctm.f);
        
        py::list path_list;
        for (const auto& el : d.path.elements) {
            py::dict path_el;
            path_el["cmd"] = (int)el.cmd;
            py::list pts;
            int num_pts = 0;
            if (el.cmd == Winnerz::WzPathCmd::MoveTo || el.cmd == Winnerz::WzPathCmd::LineTo) num_pts = 1;
            else if (el.cmd == Winnerz::WzPathCmd::QuadTo) num_pts = 2;
            else if (el.cmd == Winnerz::WzPathCmd::CurveTo) num_pts = 3;
            
            for (int k = 0; k < num_pts; ++k) {
                pts.append(py::make_tuple(el.pts[k].x, el.pts[k].y));
            }
            path_el["pts"] = pts;
            path_list.append(path_el);
        }
        item["path"] = path_list;
        
        if (d.type == "stroke") {
            py::dict stroke_dict;
            stroke_dict["line_width"] = d.stroke.line_width;
            stroke_dict["start_cap"] = (int)d.stroke.start_cap;
            stroke_dict["dash_cap"] = (int)d.stroke.dash_cap;
            stroke_dict["end_cap"] = (int)d.stroke.end_cap;
            stroke_dict["line_join"] = (int)d.stroke.line_join;
            stroke_dict["miter_limit"] = d.stroke.miter_limit;
            stroke_dict["dash_phase"] = d.stroke.dash_phase;
            py::list dashes;
            for (float dash : d.stroke.dashes) {
                dashes.append(dash);
            }
            stroke_dict["dashes"] = dashes;
            item["stroke"] = stroke_dict;
        }

        out.append(item);
    }

    FPDF_ClosePage(page);
    FPDF_CloseDocument(document);
    return out;
#else
    (void)pdf_path;
    (void)mem_data;
    (void)page_index;
    return py::list();
#endif
}

}  // namespace

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
#include "fpdf_edit.h"
#include "fpdf_save.h"
#include "fpdf_ppo.h"

class PyPdfiumEditorDoc {
public:
    FPDF_DOCUMENT doc = nullptr;
    std::string mem_data;

    static void InitPdfium() {
        static std::once_flag pdfium_init_once;
        std::call_once(pdfium_init_once, []() {
            FPDF_InitLibrary();
        });
    }

    PyPdfiumEditorDoc() {
        InitPdfium();
        doc = FPDF_CreateNewDocument();
    }

    PyPdfiumEditorDoc(const py::bytes& b) {
        InitPdfium();
        std::string_view sv = b;
        mem_data = std::string(sv.data(), sv.size());
        doc = FPDF_LoadMemDocument64(mem_data.data(), mem_data.size(), "");
        if (!doc) {
            throw std::runtime_error("FPDF_LoadMemDocument64 failed");
        }
    }

    PyPdfiumEditorDoc(const std::string& path) {
        InitPdfium();
        doc = FPDF_LoadDocument(path.c_str(), "");
        if (!doc) {
            throw std::runtime_error("FPDF_LoadDocument failed");
        }
    }

    ~PyPdfiumEditorDoc() {
        close();
    }

    void close() {
        if (doc) {
            FPDF_CloseDocument(doc);
            doc = nullptr;
        }
        mem_data.clear();
    }

    void import_pages(PyPdfiumEditorDoc& src, const std::string& page_range) {
        if (!doc || !src.doc) throw std::runtime_error("Invalid document");
        if (!FPDF_ImportPages(doc, src.doc, page_range.empty() ? nullptr : page_range.c_str(), 0)) {
            throw std::runtime_error("FPDF_ImportPages failed");
        }
    }

    struct BufferWriter : public FPDF_FILEWRITE {
        std::vector<uint8_t> buffer;
        BufferWriter() {
            version = 1;
            WriteBlock = [](FPDF_FILEWRITE* pThis, const void* pData, unsigned long size) -> int {
                auto* self = static_cast<BufferWriter*>(pThis);
                const uint8_t* ptr = static_cast<const uint8_t*>(pData);
                self->buffer.insert(self->buffer.end(), ptr, ptr + size);
                return 1;
            };
        }
    };

    py::bytes save() {
        if (!doc) throw std::runtime_error("Invalid document");
        BufferWriter bw;
        if (!FPDF_SaveAsCopy(doc, &bw, 0)) {
            throw std::runtime_error("FPDF_SaveAsCopy failed");
        }
        return py::bytes(reinterpret_cast<const char*>(bw.buffer.data()), bw.buffer.size());
    }

    void save_to_file(const std::string& path) {
        if (!doc) throw std::runtime_error("Invalid document");
        BufferWriter bw;
        if (!FPDF_SaveAsCopy(doc, &bw, 0)) {
            throw std::runtime_error("FPDF_SaveAsCopy failed");
        }
        std::ofstream f(path, std::ios::binary);
        if (!f) throw std::runtime_error("Cannot open file for writing");
        f.write(reinterpret_cast<const char*>(bw.buffer.data()), bw.buffer.size());
    }

    void clean_contents(int page_index) {
        if (!doc) throw std::runtime_error("Invalid document");
        FPDF_PAGE page = FPDF_LoadPage(doc, page_index);
        if (!page) return;

        int num_objs = FPDFPage_CountObjects(page);
        for (int i = num_objs - 1; i >= 0; --i) {
            FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
            FPDFPage_RemoveObject(page, obj);
            FPDFPageObj_Destroy(obj);
        }
        FPDFPage_GenerateContent(page);
        FPDF_ClosePage(page);
    }

    void insert_image_rgba(int page_index, int width, int height, const py::bytes& rgba, const std::array<float, 4>& rect) {
        if (!doc) throw std::runtime_error("Invalid document");
        FPDF_PAGE page = FPDF_LoadPage(doc, page_index);
        if (!page) throw std::runtime_error("Failed to load page");

        FPDF_PAGEOBJECT img_obj = FPDFPageObj_NewImageObj(doc);
        if (!img_obj) {
            FPDF_ClosePage(page);
            throw std::runtime_error("Failed to create image object");
        }

        FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(width, height, FPDFBitmap_BGRA, nullptr, 0);
        if (!bitmap) {
            FPDFPageObj_Destroy(img_obj);
            FPDF_ClosePage(page);
            throw std::runtime_error("Failed to create bitmap");
        }
        
        std::string_view sv = rgba;
        if (sv.size() < (size_t)(width * height * 4)) {
            FPDFBitmap_Destroy(bitmap);
            FPDFPageObj_Destroy(img_obj);
            FPDF_ClosePage(page);
            throw std::runtime_error("RGBA buffer too small");
        }

        uint8_t* dest = static_cast<uint8_t*>(FPDFBitmap_GetBuffer(bitmap));
        int stride = FPDFBitmap_GetStride(bitmap);
        const uint8_t* src = reinterpret_cast<const uint8_t*>(sv.data());
        
        for (int y = 0; y < height; ++y) {
            uint8_t* dst_row = dest + y * stride;
            const uint8_t* src_row = src + y * width * 4;
            for (int x = 0; x < width; ++x) {
                dst_row[x * 4 + 0] = src_row[x * 4 + 2];
                dst_row[x * 4 + 1] = src_row[x * 4 + 1];
                dst_row[x * 4 + 2] = src_row[x * 4 + 0];
                dst_row[x * 4 + 3] = src_row[x * 4 + 3];
            }
        }

        if (!FPDFImageObj_SetBitmap(&page, 1, img_obj, bitmap)) {
            FPDFBitmap_Destroy(bitmap);
            FPDFPageObj_Destroy(img_obj);
            FPDF_ClosePage(page);
            throw std::runtime_error("Failed to set bitmap");
        }
        FPDFBitmap_Destroy(bitmap);

        float x0 = rect[0], y0 = rect[1], x1 = rect[2], y1 = rect[3];
        float w = x1 - x0;
        float h = y1 - y0;
        
        FPDFPageObj_Transform(img_obj, w, 0, 0, h, x0, y0);
        FPDFPage_InsertObject(page, img_obj);
        FPDFPage_GenerateContent(page);
        FPDF_ClosePage(page);
    }

};
#endif

PYBIND11_MODULE(winnerz_core, m) {
    m.doc() = "WinnerZ Python bridge (Pybind11)";

    m.def("measure_text_width", &Winnerz::MeasureTextWidth,
        "Measure the horizontal pixel width of a text string using HarfBuzz and FreeType.",
        py::arg("text"),
        py::arg("font_path"),
        py::arg("font_size"),
        py::arg("is_bold") = false,
        py::arg("is_italic") = false);

    py::class_<PyWinDocument>(m, "Document")
        .def(py::init<const py::bytes&>())
        .def(py::init<const std::string&>())
        .def("page_count", &PyWinDocument::page_count)
        .def("is_encrypted", &PyWinDocument::is_encrypted)
        .def("has_structure_tree", [](PyWinDocument& self) { return self.doc->has_structure_tree(); })
        .def("clear_page_cache", &PyWinDocument::clear_page_cache,
             "Clear document cache to release memory after processing a page.")
        .def("page_rect",
             [](PyWinDocument& self, int page_index) {
                 return LoadPageRect(self.doc, page_index);
             },
             py::arg("page_index") = 0)
        .def("get_text_plain",
             [](PyWinDocument& self, int page_index, bool sort) {
                 std::string res;
                 {
                     py::gil_scoped_release release;
                     res = ExtractTextPlain(self.doc, page_index, sort);
                 }
                 return res;
             },
             py::arg("page_index") = 0,
             py::arg("sort") = false)
        .def("get_dict",
             [](PyWinDocument& self, int page_index, bool sort) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, sort);
                 }
                 auto res = DictToRawPyDict(extracted, page_index, false, sort);
                 return res;
             },
             py::arg("page_index") = 0,
             py::arg("sort") = false)
        .def("get_rawdict",
             [](PyWinDocument& self, int page_index, bool sort) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, sort);
                 }
                 auto res = DictToRawPyDict(extracted, page_index, true, sort);
                 return res;
             },
             py::arg("page_index") = 0,
             py::arg("sort") = false)
        .def("get_text_trace",
             [](PyWinDocument& self, int page_index) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, false);
                 }
                 return TextTraceToPyList(self.doc, page_index, extracted.text_trace, extracted.geo);
             },
             py::arg("page_index") = 0,
             "Return source-level glyph placements and PDF text-state values.")
        .def("get_page_scene",
             [](PyWinDocument& self, int page_index, const std::string& appearance_mode) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, false, appearance_mode);
                 }
                 return PageSceneToPyDict(self.doc, page_index, extracted);
             },
             py::arg("page_index") = 0,
             py::arg("appearance_mode") = "normal",
             "Return the page scene using the requested annotation appearance mode: normal, rollover, or down.")
        .def("get_page_geometry",
             [](PyWinDocument& self, int page_index) {
                 ValidatePageIndex(self.doc, page_index);
                 WinExtract::WinPageGeometry geo;
                 {
                     py::gil_scoped_release release;
                     geo = self.doc->get_page_geometry(page_index);
                 }
                 return PageGeometryToPyDict(geo);
             },
             py::arg("page_index") = 0,
             "Return page boxes, rotation, UserUnit, and coordinate transforms.")
        .def("get_blocks",
             [](PyWinDocument& self, int page_index, bool sort) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, sort);
                 }
                 auto res = BlocksToRawPyList(extracted, sort);
                 return res;
             },
             py::arg("page_index") = 0,
             py::arg("sort") = false)
        .def("extract_text",
             [](PyWinDocument& self, int page_index) {
                 const ExtractedPage extracted = ExtractTextPage(self.doc, page_index);
                 WinExtract::WinTextExtractor dev;
                 auto res = dev.get_text(extracted.page);
                 return res;
             },
             py::arg("page_index") = 0)
        .def("get_images",
             [](PyWinDocument& self, int page_index) {
                 py::list result;
                 std::shared_ptr<const WinExtract::WinImageXObjectMap> img_map;
                 {
                     py::gil_scoped_release release;
                     img_map = self.doc->get_page_image_xobject_map(page_index);
                 }
                 if (img_map) {
                     for (const auto& kv : *img_map) {
                         const auto& img = kv.second;
                         py::dict img_dict;
                         img_dict["id"] = kv.first;
                         img_dict["width"] = img.width;
                         img_dict["height"] = img.height;
                         img_dict["bpc"] = img.bits_per_component;
                         img_dict["colorspace"] = img.color_space;
                         img_dict["filter"] = img.filter;
                        if (img.smask_obj_id > 0) img_dict["smask_obj_id"] = img.smask_obj_id;
                        else img_dict["smask_obj_id"] = py::none();
                        if (img.mask_obj_id > 0) img_dict["mask_obj_id"] = img.mask_obj_id;
                        else img_dict["mask_obj_id"] = py::none();
                        img_dict["image_mask"] = img.image_mask;
                        img_dict["interpolate"] = img.interpolate;
                        img_dict["smask_in_data"] = img.smask_in_data;
                        img_dict["mask_color_key"] = img.mask_color_key;
                        img_dict["decode"] = img.decode;
                        img_dict["stream_decoded"] = img.stream_decoded;
                         if (img.stream_ptr) {
                             img_dict["stream"] = py::bytes(reinterpret_cast<const char*>(img.stream_ptr->data()), img.stream_ptr->size());
                         } else {
                             img_dict["stream"] = py::bytes("");
                         }
                        if (img.smask_ptr) {
                            img_dict["smask_stream"] = py::bytes(reinterpret_cast<const char*>(img.smask_ptr->data()), img.smask_ptr->size());
                        } else {
                            img_dict["smask_stream"] = py::none();
                        }
                        auto mask_to_py = [](const WinExtract::WinImageMaskXObject& mask) -> py::object {
                            if (mask.obj_id <= 0) return py::none();
                            py::dict out;
                            out["object_id"] = mask.obj_id;
                            out["width"] = mask.width;
                            out["height"] = mask.height;
                            out["bits_per_component"] = mask.bits_per_component;
                            out["image_mask"] = mask.image_mask;
                            out["interpolate"] = mask.interpolate;
                            out["stream_decoded"] = mask.stream_decoded;
                            out["color_space"] = mask.color_space;
                            out["filter"] = mask.filter;
                            out["decode"] = mask.decode;
                            out["matte"] = mask.matte;
                            if (mask.stream_ptr) {
                                out["stream"] = py::bytes(reinterpret_cast<const char*>(mask.stream_ptr->data()), mask.stream_ptr->size());
                            } else {
                                out["stream"] = py::none();
                            }
                            return std::move(out);
                        };
                        img_dict["mask_image"] = mask_to_py(img.mask_image);
                        img_dict["soft_mask_image"] = mask_to_py(img.soft_mask_image);
                         result.append(img_dict);
                     }
                 }
                 return result;
             },
             py::arg("page_index") = 0)
                                .def("get_all_text",
             [](PyWinDocument& self) {
                 int page_count = self.doc->count_pages();
                 int num_threads = std::thread::hardware_concurrency();
                 if (num_threads <= 0) num_threads = 4;
                 if (num_threads > page_count) num_threads = page_count;

                 std::vector<std::string> page_results(page_count);
                 std::vector<std::thread> threads;
                 std::atomic<int> current_page{0};

                 // SHARED Document for all threads. Xref is already parsed! Zero Disk IO!
                 std::shared_ptr<WinExtract::WinPdfDocument> shared_doc = self.doc;

                 int actual_threads = std::min(num_threads, page_count);
                 for (int t = 0; t < actual_threads; ++t) {
                     threads.emplace_back([shared_doc, page_count, &page_results, &current_page]() {

                         while (true) {
                             int i = current_page.fetch_add(1);
                             if (i >= page_count) break;
                             page_results[i] = ExtractTextPlain(shared_doc, i, false);
                         }
                     });
                 }

                 for (auto& t : threads) {
                     if (t.joinable()) t.join();
                 }

                 std::string result;
                 for (int i = 0; i < page_count; ++i) {
                     result += page_results[i];
                     if (i < page_count - 1) result += "\x0C";
                 }
                 return result;
             },
             py::call_guard<py::gil_scoped_release>())
        .def("get_json",
             [](PyWinDocument& self, int page_index, bool include_chars, bool sort) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, sort);
                 }
                 json j = ExtractedPageToJson(extracted, page_index, include_chars, sort);
                 return j.dump();
             },
             py::arg("page_index") = 0,
             py::arg("include_chars") = false,
             py::arg("sort") = false)
        .def("get_images_json",
             [](PyWinDocument& self, int page_index) {
                 ExtractedPage extracted;
                 {
                     py::gil_scoped_release release;
                     extracted = ExtractTextPage(self.doc, page_index, false);
                 }
                 json out = json::array();
                 json j = ExtractedPageToJson(extracted, page_index, false, false);
                 if (j.contains("blocks")) {
                     for (const auto& block : j["blocks"]) {
                         if (block.contains("type") && block["type"] == 1) { // 1 = IMAGE
                             out.push_back(block);
                         }
                     }
                 }
                 return out.dump();
             },
             py::arg("page_index") = 0)
        .def("get_all_dicts_json",
             [](PyWinDocument& self, bool include_chars, bool sort) {
                 int page_count = self.doc->count_pages();
                 int num_threads = std::thread::hardware_concurrency();
                 if (num_threads <= 0) num_threads = 4;
                 if (num_threads > page_count) num_threads = page_count;

                 std::vector<std::string> page_results(page_count);
                 std::vector<std::thread> threads;
                 std::atomic<int> current_page{0};

                 std::shared_ptr<WinExtract::WinPdfDocument> shared_doc = self.doc;

                 int actual_threads = std::min(num_threads, page_count);
                 for (int t = 0; t < actual_threads; ++t) {
                     threads.emplace_back([shared_doc, page_count, include_chars, sort, &page_results, &current_page]() {
                         while (true) {
                             int i = current_page.fetch_add(1);
                             if (i >= page_count) break;
                             ExtractedPage extracted = ExtractTextPage(shared_doc, i, sort);
                             json j = ExtractedPageToJson(extracted, i, include_chars, sort);
                             page_results[i] = j.dump();
                         }
                     });
                 }

                 for (auto& t : threads) {
                     if (t.joinable()) t.join();
                 }

                 std::string result = "[";
                 for (int i = 0; i < page_count; ++i) {
                     result += page_results[i];
                     if (i < page_count - 1) result += ",";
                 }
                 result += "]";
                 return result;
             },
             py::arg("include_chars") = false,
             py::arg("sort") = false,
             py::call_guard<py::gil_scoped_release>())
        .def("get_drawings",
             [](PyWinDocument& self, int page_index) {
                 auto res = ExtractDrawingsToPyList(self.path, self.mem_data, page_index);
                 return res;
             },
             py::arg("page_index") = 0)
        .def("extract_font",
             [](PyWinDocument& self, int font_obj_id) {
                 std::vector<uint8_t> font_data;
                 {
                     py::gil_scoped_release release;
                     if (self.doc) font_data = self.doc->get_embedded_font_stream(font_obj_id);
                 }
                 if (font_data.empty()) return py::bytes("");
                 return py::bytes(reinterpret_cast<const char*>(font_data.data()), font_data.size());
             },
             py::arg("font_obj_id"))
        .def("get_glyph_metrics",
             [](PyWinDocument& self, int font_obj_id, const std::vector<uint32_t>& glyph_ids) {
                 std::vector<WinExtract::WinGlyphMetric> metrics;
                 {
                     py::gil_scoped_release release;
                     metrics = self.doc->get_glyph_metrics(font_obj_id, glyph_ids);
                 }
                 py::list out;
                 for (const auto& metric : metrics) {
                     py::dict item;
                     item["glyph_id"] = metric.glyph_id;
                     item["available"] = metric.available;
                     item["units_per_em"] = metric.units_per_em;
                     item["advance"] = py::make_tuple(metric.advance_x, metric.advance_y);
                     item["bbox"] = py::make_tuple(metric.bbox.x0, metric.bbox.y0, metric.bbox.x1, metric.bbox.y1);
                     item["unicode"] = metric.unicode;
                     item["bbox_units"] = "font design units; y axis points upward";
                     item["has_outline"] = metric.has_outline;
                     item["outline"] = ScenePathToPyList(metric.outline);
                     out.append(item);
                 }
                 return out;
             },
             py::arg("font_obj_id"),
             py::arg("glyph_ids"),
             "Return FreeType font-program metrics for requested glyph IDs.")
        .def("get_type3_charprocs",
             [](PyWinDocument& self, int font_obj_id) {
                 const auto procs = self.doc->get_type3_charprocs(font_obj_id);
                 py::list out;
                 for (const auto& proc : procs) {
                     py::dict item;
                     item["font_obj_id"] = proc.font_object_id;
                     item["charproc_obj_id"] = proc.charproc_object_id;
                     item["pdf_char_code"] = proc.pdf_char_code >= 0 ? py::cast(proc.pdf_char_code) : py::none();
                     item["pdf_char_codes"] = proc.pdf_char_codes;
                     item["glyph_name"] = proc.glyph_name;
                     item["unicode"] = proc.unicode;
                     item["width"] = proc.has_width ? py::cast(proc.width) : py::none();
                     if (proc.has_font_bbox)
                         item["font_bbox"] = py::make_tuple(proc.font_bbox[0], proc.font_bbox[1], proc.font_bbox[2], proc.font_bbox[3]);
                     else
                         item["font_bbox"] = py::none();
                     item["font_matrix"] = py::make_tuple(proc.font_matrix[0], proc.font_matrix[1], proc.font_matrix[2],
                                                          proc.font_matrix[3], proc.font_matrix[4], proc.font_matrix[5]);
                     item["has_charproc"] = proc.has_charproc;
                     item["decoded"] = proc.decoded;
                     item["charproc_dictionary"] = proc.charproc_dictionary;
                     if (proc.decoded_program.empty()) item["program"] = py::bytes("");
                     else item["program"] = py::bytes(reinterpret_cast<const char*>(proc.decoded_program.data()), proc.decoded_program.size());
                     item["render_status"] = proc.decoded ? "decoded_program_available_for_scene_interpretation" : "unsupported_or_decode_failed";
                     out.append(std::move(item));
                 }
                 return out;
             },
             py::arg("font_obj_id"),
             "Return Type 3 CharProc programs and metrics; get_page_scene interprets supported glyph painting operators into scene paths.")
        .def("get_fonts",
             [](PyWinDocument& self, int page_index) {
                 py::list out;
                 std::shared_ptr<WinExtract::WinPdfDocument> shared_doc;
                 {
                     py::gil_scoped_release release;
                     shared_doc = self.doc;
                 }
                 if (!shared_doc) return out;
                 
                 WinExtract::WinFontVerticalMetricsMap mm;
                 std::map<std::string, int> name_to_id;
                 {
                     py::gil_scoped_release release;
                     mm = shared_doc->get_page_font_vertical_metrics_map(page_index);
                     name_to_id = shared_doc->get_page_font_name_to_id(page_index);
                 }
                 
                 for (const auto& kv : mm) {
                     auto it = name_to_id.find(kv.first);
                     if (it != name_to_id.end()) {
                         py::dict font_obj;
                         font_obj["font_obj_id"] = it->second;
                         font_obj["name"] = kv.first;
                         font_obj["basefont"] = kv.second.base_font;
                         out.append(font_obj);
                     }
                 }
                 return out;
             },
             py::arg("page_index") = 0)
        
                .def("redact_pages_bytes",
             [](PyWinDocument& self,
                const std::map<int, std::vector<std::array<float, 4>>>& page_rects_map,
                float min_overlap_ratio) {
                 (void)min_overlap_ratio;
                 std::map<int, std::vector<uint8_t>> pages_streams;
                 std::map<int, std::vector<uint8_t>> updated_xobjects;
                 std::mutex res_mutex;

                 std::vector<std::pair<int, std::vector<std::array<float, 4>>>> tasks(page_rects_map.begin(), page_rects_map.end());
                 std::atomic<size_t> current_task{0};

                 int num_threads = std::thread::hardware_concurrency();
                 if (num_threads <= 0) num_threads = 4;
                 int actual_threads = std::min((int)num_threads, (int)tasks.size());

                 std::shared_ptr<WinExtract::WinPdfDocument> shared_doc = self.doc;
                 std::vector<std::thread> threads;
                 std::vector<uint8_t> out_bytes;

                 {
                     py::gil_scoped_release release;

                     for (int t = 0; t < actual_threads; ++t) {
                         threads.emplace_back([&, shared_doc]() {
                             while (true) {
                                 size_t i = current_task.fetch_add(1);
                                 if (i >= tasks.size()) break;

                                 int page_index = tasks[i].first;
                                 const auto& rects = tasks[i].second;

                                 std::vector<winnerz::WinRedactZone_TopDown> zones;
                                 zones.reserve(rects.size());
                                 for (const auto& r : rects) {
                                     winnerz::WinRedactZone_TopDown zone;
                                     zone.rect = {r[0], r[1], r[2], r[3]};
                                     zones.push_back(zone);
                                 }

                                 wz_matrix ctm = ComputePageCTM(shared_doc->get_page_geometry(page_index));
                                 float ctm_arr[6] = {ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f};
                                 std::map<int, std::vector<uint8_t>> page_updated_xobjects;
                                 const std::vector<uint8_t> filtered = winnerz::WinnerZ_RedactPage(
                                     *shared_doc, page_index, zones, page_updated_xobjects, ctm_arr);

                                 {
                                     std::lock_guard<std::mutex> lock(res_mutex);
                                     pages_streams[page_index] = filtered;
                                     for (const auto& kv : page_updated_xobjects) {
                                         updated_xobjects[kv.first] = kv.second;
                                     }
                                 }
                             }
                         });
                     }

                     for (auto& th : threads) {
                         if (th.joinable()) th.join();
                     }

                     out_bytes = self.doc->save_multiple_pages_content_incremental_to_bytes(pages_streams, updated_xobjects);
                 }

                 if (out_bytes.empty()) {
                     throw std::runtime_error("save_multiple_pages_content_incremental_to_bytes failed");
                 }
                 return py::bytes(reinterpret_cast<const char*>(out_bytes.data()), out_bytes.size());
             },
             py::arg("page_rects_map"),
             py::arg("min_overlap_ratio") = 0.0f)
        .def("redact_pages",
             [](PyWinDocument& self,
                const std::string& output_pdf,
                const std::map<int, std::vector<std::array<float, 4>>>& page_rects_map,
                float min_overlap_ratio) {
                 (void)min_overlap_ratio;
                 std::map<int, std::vector<uint8_t>> pages_streams;
                 std::map<int, std::vector<uint8_t>> updated_xobjects;
                 std::mutex res_mutex;

                 std::vector<std::pair<int, std::vector<std::array<float, 4>>>> tasks(page_rects_map.begin(), page_rects_map.end());
                 std::atomic<size_t> current_task{0};

                 int num_threads = std::thread::hardware_concurrency();
                 if (num_threads <= 0) num_threads = 4;
                 int actual_threads = std::min((int)num_threads, (int)tasks.size());

                 std::shared_ptr<WinExtract::WinPdfDocument> shared_doc = self.doc;
                 std::vector<std::thread> threads;

                 {
                     py::gil_scoped_release release;

                     for (int t = 0; t < actual_threads; ++t) {
                         threads.emplace_back([&, shared_doc]() {
                             while (true) {
                                 size_t i = current_task.fetch_add(1);
                                 if (i >= tasks.size()) break;

                                 int page_index = tasks[i].first;
                                 const auto& rects = tasks[i].second;

                                 std::vector<winnerz::WinRedactZone_TopDown> zones;
                                 zones.reserve(rects.size());
                                 for (const auto& r : rects) {
                                     winnerz::WinRedactZone_TopDown zone;
                                     zone.rect = {r[0], r[1], r[2], r[3]};
                                     zones.push_back(zone);
                                 }

                                 wz_matrix ctm = ComputePageCTM(shared_doc->get_page_geometry(page_index));
                                 float ctm_arr[6] = {ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f};
                                 std::map<int, std::vector<uint8_t>> page_updated_xobjects;
                                 const std::vector<uint8_t> filtered = winnerz::WinnerZ_RedactPage(
                                     *shared_doc, page_index, zones, page_updated_xobjects, ctm_arr);

                                 {
                                     std::lock_guard<std::mutex> lock(res_mutex);
                                     pages_streams[page_index] = filtered;
                                     for (const auto& kv : page_updated_xobjects) {
                                         updated_xobjects[kv.first] = kv.second;
                                     }
                                 }
                             }
                         });
                     }

                     for (auto& th : threads) {
                         if (th.joinable()) th.join();
                     }

                     if (!self.doc->save_multiple_pages_content_incremental(pages_streams, output_pdf, updated_xobjects)) {
                         throw std::runtime_error("save_multiple_pages_content_incremental failed");
                     }
                 }

                 py::dict out;
                 return out;
             },
             py::arg("output_pdf"),
             py::arg("page_rects_map"),
             py::arg("min_overlap_ratio") = 0.0f)
.def("redact_rects",
             [](PyWinDocument& self,
                const std::string& output_pdf,
                int page_index,
                const std::vector<std::array<float, 4>>& rects,
                float min_overlap_ratio) {
                 (void)min_overlap_ratio;
                 ValidatePageIndex(self.doc, page_index);

                 std::vector<winnerz::WinRedactZone_TopDown> zones;
                 zones.reserve(rects.size());
                 for (const auto& r : rects) {
                     winnerz::WinRedactZone_TopDown zone;
                     zone.rect = {r[0], r[1], r[2], r[3]};
                     zones.push_back(zone);
                 }

                 wz_matrix ctm = ComputePageCTM(self.doc->get_page_geometry(page_index));
                 float ctm_arr[6] = {ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f};
                 std::map<int, std::vector<uint8_t>> updated_xobjects;
                 const std::vector<uint8_t> filtered = winnerz::WinnerZ_RedactPage(
                     *self.doc, page_index, zones, updated_xobjects, ctm_arr);

                 // Since save_page_content_incremental doesn't handle xobjects natively yet, we just route it through save_multiple_pages_content_incremental
                 std::map<int, std::vector<uint8_t>> pages_streams;
                 pages_streams[page_index] = filtered;
                 if (!self.doc->save_multiple_pages_content_incremental(pages_streams, output_pdf, updated_xobjects)) {
                     throw std::runtime_error("save_multiple_pages_content_incremental failed");
                 }

                 py::dict out;
                 out["scanned_objects"] = static_cast<int>(rects.size());
                 out["removed_text_objects"] = static_cast<int>(rects.size());
                 out["removed_annotations"] = 0;
                 return out;
             },
             py::arg("output_pdf"),
             py::arg("page_index"),
             py::arg("rects"),
             py::arg("min_overlap_ratio") = 0.0f)
         .def("insert_text_to_pages_json",
              [](PyWinDocument& self, const std::string& json_str, const std::string& fonts_dir) -> py::bytes {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
                  std::map<int, std::vector<Winnerz::WinInsertTextTask>> pages_tasks;
                 
                 try {
                     json j = json::parse(json_str);
                     for (auto& item : j.items()) {
                         std::string page_key = item.key();
                         auto tasks_array = item.value();
                         int page_index = std::stoi(page_key);
                         std::vector<Winnerz::WinInsertTextTask> tasks;
                         for (auto& task_item : tasks_array) {
                             Winnerz::WinInsertTextTask task;
                             task.text = task_item.value("text", "");
                             auto rect = task_item["rect"];
                             task.x0 = rect[0].get<double>();
                             task.y0 = rect[1].get<double>();
                             task.x1 = rect[2].get<double>();
                             task.y1 = rect[3].get<double>();
                             task.font_size = task_item.value("size", 12.0);
                             auto color = task_item["color"];
                             task.r = color[0].get<int>();
                             task.g = color[1].get<int>();
                             task.b = color[2].get<int>();
                             task.bold = task_item.value("bold", false);
                             task.italic = task_item.value("italic", false);
                             task.multiline = task_item.value("multiline", false);
                             task.font_family = task_item.value("font_family", "");
                             tasks.push_back(task);
                         }
                         pages_tasks[page_index] = tasks;
                     }
                 } catch (const std::exception& e) {
                     throw std::runtime_error(std::string("JSON parse error: ") + e.what());
                 }

                 std::vector<uint8_t> merged_bytes;
                 {
                     py::gil_scoped_release release;
                     merged_bytes = Winnerz::InsertTextToMultiplePages(self.doc.get(), pages_tasks, fonts_dir, nullptr, 0);
                 }
                 
                 if (merged_bytes.empty()) {
                     if (!self.mem_data.empty()) {
                         return pybind11::bytes(reinterpret_cast<const char*>(self.mem_data.data()), self.mem_data.size());
                     }
                     std::ifstream file(self.path, std::ios::binary | std::ios::ate);
                     std::streamsize size = file.tellg();
                     file.seekg(0, std::ios::beg);
                     std::vector<uint8_t> buffer(size);
                     if (file.read(reinterpret_cast<char*>(buffer.data()), size)) {
                         return pybind11::bytes(reinterpret_cast<const char*>(buffer.data()), buffer.size());
                     }
                     return pybind11::bytes();
                 }
                 
                 py::bytes out_bytes = pybind11::bytes(reinterpret_cast<const char*>(merged_bytes.data()), merged_bytes.size());
                 return out_bytes;
#else
                 throw std::runtime_error("insert_text_to_pages_json is not supported (PDFium not available)");
                 return pybind11::bytes();
#endif
             },
             py::arg("json_str"),
             py::arg("fonts_dir") = "")
        .def("insert_text_to_pages_fit_spacing_json",
              [](PyWinDocument& self, const std::string& json_str, const std::string& fonts_dir) -> py::bytes {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
                  std::map<int, std::vector<Winnerz::WinInsertTextTask>> pages_tasks;
                 
                 try {
                     json j = json::parse(json_str);
                     for (auto& item : j.items()) {
                         std::string page_key = item.key();
                         auto tasks_array = item.value();
                         int page_index = std::stoi(page_key);
                         std::vector<Winnerz::WinInsertTextTask> tasks;
                         for (auto& task_item : tasks_array) {
                             Winnerz::WinInsertTextTask task;
                             task.text = task_item.value("text", "");
                             auto rect = task_item["rect"];
                             task.x0 = rect[0].get<double>();
                             task.y0 = rect[1].get<double>();
                             task.x1 = rect[2].get<double>();
                             task.y1 = rect[3].get<double>();
                             task.font_size = task_item.value("size", 12.0);
                             auto color = task_item["color"];
                             task.r = color[0].get<int>();
                             task.g = color[1].get<int>();
                             task.b = color[2].get<int>();
                             task.bold = task_item.value("bold", false);
                             task.italic = task_item.value("italic", false);
                             task.multiline = task_item.value("multiline", false);
                             task.font_family = task_item.value("font_family", "");
                             tasks.push_back(task);
                         }
                         pages_tasks[page_index] = tasks;
                     }
                 } catch (const std::exception& e) {
                     throw std::runtime_error(std::string("JSON parse error: ") + e.what());
                 }

                 std::vector<uint8_t> merged_bytes;
                 {
                     py::gil_scoped_release release;
                     merged_bytes = Winnerz::InsertTextToMultiplePagesFitSpacing(self.doc.get(), pages_tasks, fonts_dir, nullptr, 0);
                 }
                 
                 if (merged_bytes.empty()) {
                     if (!self.mem_data.empty()) {
                         return pybind11::bytes(reinterpret_cast<const char*>(self.mem_data.data()), self.mem_data.size());
                     }
                     std::ifstream file(self.path, std::ios::binary | std::ios::ate);
                     std::streamsize size = file.tellg();
                     file.seekg(0, std::ios::beg);
                     std::vector<uint8_t> buffer(size);
                     if (file.read(reinterpret_cast<char*>(buffer.data()), size)) {
                         return pybind11::bytes(reinterpret_cast<const char*>(buffer.data()), buffer.size());
                     }
                     return pybind11::bytes();
                 }
                 
                 py::bytes out_bytes = pybind11::bytes(reinterpret_cast<const char*>(merged_bytes.data()), merged_bytes.size());
                 return out_bytes;
#else
                 throw std::runtime_error("insert_text_to_pages_json is not supported (PDFium not available)");
                 return pybind11::bytes();
#endif
             },
             py::arg("json_str"),
             py::arg("fonts_dir") = "")
        .def("insert_rects_to_pages_json",
             [](PyWinDocument& self, const std::string& json_str) -> py::bytes {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
                 std::map<int, std::vector<Winnerz::WinInsertRectTask>> pages_tasks;
                 try {
                     json j = json::parse(json_str);
                     for (auto& item : j.items()) {
                         int page_index = std::stoi(item.key());
                         auto tasks_array = item.value();
                         std::vector<Winnerz::WinInsertRectTask> tasks;
                         for (auto& task_item : tasks_array) {
                             Winnerz::WinInsertRectTask task;
                             auto rect = task_item["rect"];
                             float pad = 2.0f; 
                             if (task_item.contains("pad")) {
                                 pad = task_item["pad"].get<float>();
                             }
                             task.x0 = rect[0].get<float>() - pad;
                             task.y0 = rect[1].get<float>() - pad;
                             task.x1 = rect[2].get<float>() + pad;
                             task.y1 = rect[3].get<float>() + pad;
                             auto color = task_item["color"];
                             task.r = color[0].get<int>();
                             task.g = color[1].get<int>();
                             task.b = color[2].get<int>();
                             tasks.push_back(task);
                         }
                         pages_tasks[page_index] = tasks;
                     }
                 } catch (const std::exception& e) {
                     throw std::runtime_error(std::string("JSON parse error: ") + e.what());
                 }

                 std::vector<uint8_t> merged_bytes;
                 {
                     py::gil_scoped_release release;
                     merged_bytes = Winnerz::InsertRectsToMultiplePages(self.doc.get(), pages_tasks, nullptr, 0);
                 }
                 if (merged_bytes.empty()) return pybind11::bytes();
                 return pybind11::bytes(reinterpret_cast<const char*>(merged_bytes.data()), merged_bytes.size());
#else
                 throw std::runtime_error("insert_rects_to_pages_json is not supported (PDFium not available)");
                 return pybind11::bytes();
#endif
             },
             py::arg("json_str"))
        .def("get_page_font_basenames",
             [](PyWinDocument& self, int page_index) -> py::dict {
                 // Returns {resource_name: base_font_name} for the page
                 // base_font_name is the real font name (e.g. "TimesNewRoman-Bold")
                 // resource_name is the PDF internal alias (e.g. "R14")
                 ValidatePageIndex(self.doc, page_index);
                 const WinExtract::WinFontVerticalMetricsMap metrics_map =
                     self.doc->get_page_font_vertical_metrics_map(page_index);
                 py::dict result;
                 for (const auto& kv : metrics_map) {
                     if (!kv.second.base_font.empty()) {
                         result[py::str(kv.first)] = py::str(kv.second.base_font);
                     }
                 }
                 return result;
             },
             py::arg("page_index") = 0)
        .def("render_page",
             [](PyWinDocument& self,
                int page_index,
                float scale,
                py::object clip) {
                 return RenderPageToBytes(self.path, self.mem_data, page_index, scale, clip);
             },
             py::arg("page_index") = 0,
             py::arg("scale") = 1.0f,
             py::arg("clip") = py::none());

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
    py::class_<PyPdfiumEditorDoc>(m, "PdfiumEditorDoc")
        .def(py::init<>())
        .def(py::init<const py::bytes&>())
        .def(py::init<const std::string&>())
        .def("close", &PyPdfiumEditorDoc::close)
        .def("import_pages", &PyPdfiumEditorDoc::import_pages)
        .def("save", &PyPdfiumEditorDoc::save)
        .def("save_to_file", &PyPdfiumEditorDoc::save_to_file)
        .def("clean_contents", &PyPdfiumEditorDoc::clean_contents)
        .def("insert_image_rgba", &PyPdfiumEditorDoc::insert_image_rgba);
#endif
}

#else

// Keep translation unit valid when pybind11 headers are not available in editor.
int winnerz_python_wrapper_noop = 0;
#endif
