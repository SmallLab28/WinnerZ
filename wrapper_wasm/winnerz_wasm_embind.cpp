// winnerz_wasm_embind.cpp
#ifdef __EMSCRIPTEN__

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <stdexcept>
#include <iostream>
#include <fstream>
#include <limits>

#include <emscripten/bind.h>
#include <emscripten/val.h>
#include "nlohmann/json.hpp"
#include "extract_text/extractor_logic.hpp"
#include "extract_text/pdf_engine.hpp"
#include "extract_text/glyph_ink_geometry.hpp"
#include "redactor/redactor.hpp"
#include "stb/base64.hpp"

#define WINNERZ_WASM_BUILD 1
#include "insert_text/insert.hpp"

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
#include "drawing.hpp"
#include "preview_pdf.hpp"
#include "fpdfview.h"
#include "fpdf_edit.h"
#include "fpdf_save.h"
#include "fpdf_ppo.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"
#include "stb/base64.hpp"
#endif

using json = nlohmann::json;
using namespace emscripten;

namespace {

// â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
// Memory & Byte Transfer Helpers (CRITICAL FOR WASM)
// â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
static std::vector<uint8_t> ValToVec(const emscripten::val& v) {
    if (v.isUndefined() || v.isNull()) return {};
    unsigned int l = v["byteLength"].as<unsigned int>();
    std::vector<uint8_t> rv(l);
    emscripten::val memoryView{emscripten::typed_memory_view(l, rv.data())};
    memoryView.call<void>("set", v);
    return rv;
}

static emscripten::val VecToVal(const std::vector<uint8_t>& v) {
    if (v.empty()) return emscripten::val::null();
    return emscripten::val(
        emscripten::typed_memory_view(v.size(), v.data())
    ).call<emscripten::val>("slice"); 
}


struct wz_matrix { float a, b, c, d, e, f; };

static wz_matrix wz_scale(float sx, float sy) { return {sx, 0, 0, sy, 0, 0}; }

static wz_matrix wz_pre_rotate(wz_matrix m, float degrees) {
    float angle = degrees * 3.14159265358979323846f / 180.0f;
    float s = std::sin(angle), c = std::cos(angle);
    wz_matrix r = {c, s, -s, c, 0, 0};
    return {
        r.a * m.a + r.b * m.c, r.a * m.b + r.b * m.d,
        r.c * m.a + r.d * m.c, r.c * m.b + r.d * m.d,
        m.e, m.f
    };
}

static wz_matrix wz_translate(float tx, float ty) { return {1, 0, 0, 1, tx, ty}; }

static wz_matrix wz_concat(wz_matrix left, wz_matrix right) {
    return {
        left.a * right.a + left.b * right.c, left.a * right.b + left.b * right.d,
        left.c * right.a + left.d * right.c, left.c * right.b + left.d * right.d,
        left.e * right.a + left.f * right.c + right.e,
        left.e * right.b + left.f * right.d + right.f
    };
}

static std::array<float, 4> wz_transform_rect(const std::array<float, 4>& r, wz_matrix m) {
    float x0 = r[0], y0 = r[1], x1 = r[2], y1 = r[3];
    float t_x0 = x0 * m.a + y0 * m.c + m.e, t_y0 = x0 * m.b + y0 * m.d + m.f;
    float t_x1 = x1 * m.a + y0 * m.c + m.e, t_y1 = x1 * m.b + y0 * m.d + m.f;
    float t_x2 = x0 * m.a + y1 * m.c + m.e, t_y2 = x0 * m.b + y1 * m.d + m.f;
    float t_x3 = x1 * m.a + y1 * m.c + m.e, t_y3 = x1 * m.b + y1 * m.d + m.f;
    return {
        std::min({t_x0, t_x1, t_x2, t_x3}), std::min({t_y0, t_y1, t_y2, t_y3}),
        std::max({t_x0, t_x1, t_x2, t_x3}), std::max({t_y0, t_y1, t_y2, t_y3})
    };
}

static std::array<float, 2> wz_transform_point(float x, float y, wz_matrix m) {
    return {x * m.a + y * m.c + m.e, x * m.b + y * m.d + m.f};
}

static std::array<float, 4> wz_intersect_rect(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    float x0 = std::max(a[0], b[0]), y0 = std::max(a[1], b[1]);
    float x1 = std::min(a[2], b[2]), y1 = std::min(a[3], b[3]);
    if (x1 < x0 || y1 < y0) return {0, 0, 0, 0};
    return {x0, y0, x1, y1};
}

static std::array<float, 4> QuadToBBox(const WinExtract::Quad& q) {
    return {
        std::min({q.ul.x, q.ur.x, q.ll.x, q.lr.x}), std::min({q.ul.y, q.ur.y, q.ll.y, q.lr.y}),
        std::max({q.ul.x, q.ur.x, q.ll.x, q.lr.x}), std::max({q.ul.y, q.ur.y, q.ll.y, q.lr.y})
    };
}

static wz_matrix ComputePageCTM(const WinExtract::WinPageGeometry& geo) {
    std::array<float, 4> mediabox = {geo.mediabox.x0, geo.mediabox.y0, geo.mediabox.x1, geo.mediabox.y1};
    std::array<float, 4> cropbox = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};
    int rotate = geo.rotate;
    if (rotate < 0) rotate = 360 - ((-rotate) % 360);
    if (rotate >= 360) rotate = rotate % 360;
    rotate = 90 * ((rotate + 45) / 90);
    if (rotate >= 360) rotate = 0;

    wz_matrix ctm = wz_scale(1.0f, -1.0f);
    ctm = wz_pre_rotate(ctm, -static_cast<float>(rotate));
    cropbox = wz_intersect_rect(cropbox, mediabox);
    if (cropbox[2] - cropbox[0] < 1 || cropbox[3] - cropbox[1] < 1) cropbox = {0, 0, 1, 1};
    auto trans_cropbox = wz_transform_rect(cropbox, ctm);
    return wz_concat(ctm, wz_translate(-trans_cropbox[0], -trans_cropbox[1]));
}

static std::string Utf8FromCodepoint(int cp) {
    std::string out;
    if (cp <= 0 || cp > 0x10FFFF) return out;
    uint32_t u = static_cast<uint32_t>(cp);
    if (u <= 0x7F) { out.push_back(u); }
    else if (u <= 0x7FF) { out.push_back(0xC0 | ((u >> 6) & 0x1F)); out.push_back(0x80 | (u & 0x3F)); }
    else if (u <= 0xFFFF) { out.push_back(0xE0 | ((u >> 12) & 0x0F)); out.push_back(0x80 | ((u >> 6) & 0x3F)); out.push_back(0x80 | (u & 0x3F)); }
    else { out.push_back(0xF0 | ((u >> 18) & 0x07)); out.push_back(0x80 | ((u >> 12) & 0x3F)); out.push_back(0x80 | ((u >> 6) & 0x3F)); out.push_back(0x80 | (u & 0x3F)); }
    return out;
}

static void AppendUtf8Codepoint(std::string& out, int cp) {
    if (cp == 0x2028 || cp == 0x2029) cp = '\n';
    if (cp <= 0 || cp > 0x10FFFF) return;
    out += Utf8FromCodepoint(cp);
}

struct SpanCompat {
    std::string font_name;
    float font_size = 0, ascender = 0.8f, descender = -0.2f;
    uint32_t color = 0;
    bool is_bold = false, is_italic = false, is_serif = false, is_mono = false, is_synthetic = false, split_leading_spaces = false;
    int wmode = 0;
    int bidi = 0;
    WinExtract::Rect bbox{0, 0, 0, 0};
    std::vector<const WinExtract::WinChar*> chars;
};

static std::vector<SpanCompat> BuildLineSpans(const WinExtract::WinLine& line) {
    std::vector<SpanCompat> spans;
    for (const auto& ch : line.chars) {
        bool new_span = spans.empty() || spans.back().font_name != ch.font_name ||
                        std::abs(spans.back().font_size - ch.size) > 0.01f ||
                        spans.back().color != ch.color || spans.back().is_bold != ch.is_bold ||
                        spans.back().is_italic != ch.is_italic || spans.back().is_serif != ch.is_serif ||
                        spans.back().is_mono != ch.is_mono || spans.back().is_synthetic != ch.is_synthetic ||
                        spans.back().bidi != ch.bidi || spans.back().wmode != line.wmode;

        if (new_span) {
            SpanCompat sp;
            sp.font_name = ch.font_name; sp.font_size = ch.size; sp.color = ch.color;
            sp.is_bold = ch.is_bold; sp.is_italic = ch.is_italic; sp.is_serif = ch.is_serif;
            sp.is_mono = ch.is_mono; sp.is_synthetic = ch.is_synthetic; sp.ascender = ch.ascender;
            sp.descender = ch.descender; sp.wmode = line.wmode; sp.bidi = ch.bidi;
            spans.push_back(std::move(sp));
        }
        auto& sp = spans.back();
        sp.chars.push_back(&ch);
        auto cb = QuadToBBox(ch.quad);
        WinExtract::Rect cr{cb[0], cb[1], cb[2], cb[3]};
        if (sp.chars.size() == 1) sp.bbox = cr;
        else {
            sp.bbox.x0 = std::min(sp.bbox.x0, cr.x0); sp.bbox.y0 = std::min(sp.bbox.y0, cr.y0);
            sp.bbox.x1 = std::max(sp.bbox.x1, cr.x1); sp.bbox.y1 = std::max(sp.bbox.y1, cr.y1);
        }
    }
    return spans;
}

static int SpanFlags(const SpanCompat& s) {
    int f = 0;
    if (s.is_italic) f |= 2; if (s.is_serif) f |= 4; if (s.is_mono) f |= 8; if (s.is_bold) f |= 16;
    return f;
}

static std::string SpanText(const SpanCompat& s) {
    std::string t;
    for (const auto* ch : s.chars) if (ch) AppendUtf8Codepoint(t, ch->c);
    return t;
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

struct ExtractedPage {
    WinExtract::WinPage page;
    WinExtract::WinPageGeometry geo;
    std::vector<WinExtract::WinTextTraceGlyph> text_trace;
};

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
                                     bool /*sort*/=false,
                                     const std::string& appearance_mode = "normal") {
    const int requested_appearance_index = AnnotationAppearanceModeIndex(appearance_mode);
    auto stream = doc->get_page_content_with_sources(page_index);
    auto fu = doc->get_page_font_unicode_map(page_index);
    auto fw = doc->get_page_font_width_map(page_index);
    auto fcb = doc->get_page_font_code_bytes_map(page_index);
    auto fcs = doc->get_page_font_codespace_map(page_index);
    auto fm = doc->get_page_font_matrix_map(page_index);
    auto fv = doc->get_page_font_vertical_metrics_map(page_index);
    auto fw2 = doc->get_page_font_w2_map(page_index);
    auto fc = doc->get_page_color_space_map(page_index);
    auto ext_gstate_map = doc->get_page_ext_gstate_map(page_index);
    auto shading_map = doc->get_page_shading_map(page_index);
    auto pattern_map = doc->get_page_pattern_map(page_index);
    auto type3_charproc_map = doc->get_page_type3_charprocs_map(page_index);
    auto fx = doc->get_page_form_xobject_map(page_index);
    auto img_map = doc->get_page_image_xobject_map(page_index);
    auto geo = doc->get_page_geometry(page_index);
    const std::vector<WinExtract::WinPageAnnotation> annotations = doc->get_page_annotations(page_index);

    WinExtract::WinTextExtractor dev;
    dev.collect_styles = true; 
    dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0, geo.mediabox.y1 - geo.mediabox.y0);
    WinExtract::WinPdfInterpreter::run(stream, dev, fu, fw, fcb, fcs, fm, fv, fw2, fc, fx, img_map,
                                       nullptr, 0, &geo.mediabox, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                       nullptr, &ext_gstate_map, nullptr, nullptr, -1,
                                       &shading_map, &pattern_map, &type3_charproc_map);
    ExtractedPage res;
    res.text_trace = dev.text_trace();
    res.page = dev.finish_page();

    int annotation_paint_order = 0;
    for (const auto& scene_item : res.page.scene) annotation_paint_order = (std::max)(annotation_paint_order, scene_item.paint_order + 1);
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
            } else if (!fx || fx->find(selected_appearance->resource_name) == fx->end()) {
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
                    invocation_stream, appearance_dev, fu, fw, fcb, fcs, fm, fv, fw2, fc, fx, img_map,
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
                res.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
            }
        }

        res.page.scene.push_back(std::move(item));
        if (appearance_invoked) {
            const int trace_offset = static_cast<int>(res.text_trace.size());
            const int scene_order_base = annotation_paint_order;
            int nested_order_count = 0;
            for (auto& trace : appearance_trace) {
                trace.paint_order += scene_order_base;
                res.text_trace.push_back(std::move(trace));
            }
            for (auto& child_item : appearance_page.scene) {
                if (child_item.text_trace_index >= 0) child_item.text_trace_index += trace_offset;
                if (child_item.paint_order >= 0) {
                    child_item.paint_order += scene_order_base;
                    nested_order_count = (std::max)(nested_order_count, child_item.paint_order - scene_order_base + 1);
                }
                res.page.scene.push_back(std::move(child_item));
            }
            annotation_paint_order += nested_order_count;
            if (!appearance_page.scene_operator_diagnostics.empty()) {
                WinExtract::WinSceneOperatorDiagnostic diagnostic;
                diagnostic.code = "annotation_appearance_partial";
                diagnostic.operator_name = "Annots";
                diagnostic.message = "The appearance stream was interpreted, but it contains operators or nested resources that WinnerZ could not fully resolve; see the accompanying scene diagnostics.";
                diagnostic.resource_name = selected_appearance->mode;
                diagnostic.source_content_obj_id = selected_appearance->object_id;
                res.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
                for (auto& nested_diagnostic : appearance_page.scene_operator_diagnostics) {
                    if (nested_diagnostic.source_content_obj_id < 0)
                        nested_diagnostic.source_content_obj_id = selected_appearance->object_id;
                    if (nested_diagnostic.resource_name.empty())
                        nested_diagnostic.resource_name = selected_appearance->mode;
                    res.page.scene_operator_diagnostics.push_back(std::move(nested_diagnostic));
                }
            }
        }
    }
    
    RemoveDuplicateText(res.page);
    
    res.geo = geo;
    return res;
}

static json ScenePathToJson(const std::vector<WinExtract::WinScenePathSegment>& path) {
    json out = json::array();
    for (const auto& segment : path) {
        json command;
        command["op"] = std::string(1, segment.op);
        command["points"] = json::array();
        for (const auto& point : segment.points) command["points"].push_back({point.x, point.y});
        out.push_back(std::move(command));
    }
    return out;
}

static json SceneClipPathsToJson(const std::vector<WinExtract::WinSceneClipPath>& clip_paths) {
    json out = json::array();
    for (const auto& clip : clip_paths) {
        out.push_back({{"even_odd", clip.even_odd}, {"path", ScenePathToJson(clip.path)}});
    }
    return out;
}

static std::string TextTraceToJson(
    const std::shared_ptr<WinExtract::WinPdfDocument>& doc,
    int page_index,
    const std::vector<WinExtract::WinTextTraceGlyph>& trace,
    const WinExtract::WinPageGeometry& geo) {
    const auto font_ids = doc->get_page_font_name_to_id(page_index);
    const wz_matrix page_matrix = ComputePageCTM(geo);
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
    json out = json::array();
    int trace_index = 0;
    for (const auto& glyph : trace) {
        json item;
        item["id"] = "page:" + std::to_string(page_index) + ":glyph:" + std::to_string(glyph.paint_order);
        item["trace_index"] = trace_index;
        item["paint_order"] = glyph.paint_order;
        item["source_content_obj_id"] = glyph.source_content_obj_id > 0
            ? json(glyph.source_content_obj_id) : json(nullptr);
        item["pdf_char_code"] = glyph.pdf_char_code;
        item["font_resource"] = glyph.font_resource;
        item["font_name"] = glyph.font_name;
        item["font_obj_id"] = -1;
        item["cid"] = nullptr;
        item["gid"] = nullptr;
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
        item["unicode"] = glyph.unicode;
        std::string text;
        for (int cp : glyph.unicode) AppendUtf8Codepoint(text, cp);
        item["text"] = text;
        item["origin"] = {glyph.glyph_matrix[4], glyph.glyph_matrix[5]};
        item["text_matrix"] = glyph.text_matrix;
        item["ctm"] = glyph.ctm;
        item["glyph_matrix"] = glyph.glyph_matrix;
        item["font_size"] = glyph.font_size;
        item["stroke_line_width"] = glyph.stroke_line_width;
        item["stroke_miter_limit"] = glyph.stroke_miter_limit;
        item["ascender"] = glyph.ascender;
        item["descender"] = glyph.descender;
        item["natural_advance_em"] = glyph.natural_advance_em;
        item["advance"] = {glyph.advance_x, glyph.advance_y};
        item["has_quad"] = glyph.has_quad;
        if (glyph.has_quad) {
            const std::array<WinExtract::Vec2, 4> q = {
                glyph.quad.ul, glyph.quad.ur, glyph.quad.lr, glyph.quad.ll};
            item["quad_pdf"] = json::array();
            item["quad_page"] = json::array();
            for (const auto& point : q) {
                item["quad_pdf"].push_back({point.x, point.y});
                const auto p = wz_transform_point(point.x, point.y, page_matrix);
                item["quad_page"].push_back({p[0], p[1]});
            }
            item["bbox_pdf"] = {glyph.quad_bbox.x0, glyph.quad_bbox.y0,
                                  glyph.quad_bbox.x1, glyph.quad_bbox.y1};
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
            item["bbox_page"] = {bbox_page[0], bbox_page[1], bbox_page[2], bbox_page[3]};
            const auto baseline_start_page = wz_transform_point(glyph.glyph_matrix[4], glyph.glyph_matrix[5], page_matrix);
            const auto baseline_end_page = wz_transform_point(glyph.baseline_end.x, glyph.baseline_end.y, page_matrix);
            item["baseline_pdf"] = {{glyph.glyph_matrix[4], glyph.glyph_matrix[5]},
                                    {glyph.baseline_end.x, glyph.baseline_end.y}};
            item["baseline_page"] = {{baseline_start_page[0], baseline_start_page[1]},
                                     {baseline_end_page[0], baseline_end_page[1]}};
            const auto dir_origin = wz_transform_point(0.0f, 0.0f, page_matrix);
            const auto dir_point = wz_transform_point(glyph.direction.x, glyph.direction.y, page_matrix);
            float dx = dir_point[0] - dir_origin[0];
            float dy = dir_point[1] - dir_origin[1];
            const float dlen = std::hypot(dx, dy);
            if (dlen > 0.0001f) { dx /= dlen; dy /= dlen; }
            const auto advance_point = wz_transform_point(glyph.advance_x, glyph.advance_y, page_matrix);
            item["direction_pdf"] = {glyph.direction.x, glyph.direction.y};
            item["direction_page"] = {dx, dy};
            item["advance_page"] = {advance_point[0] - dir_origin[0], advance_point[1] - dir_origin[1]};
        } else {
            item["quad_pdf"] = nullptr; item["quad_page"] = nullptr;
            item["bbox_pdf"] = nullptr; item["bbox_page"] = nullptr;
            item["baseline_pdf"] = nullptr; item["baseline_page"] = nullptr;
            item["direction_pdf"] = nullptr; item["direction_page"] = nullptr;
            item["advance_page"] = nullptr;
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
            ? json(ink_geometry.ink_bbox_page) : json(nullptr);
        item["visible_ink_bbox_page"] = ink_geometry.has_visible_ink_bbox
            ? json(ink_geometry.visible_ink_bbox_page) : json(nullptr);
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
        item["marked_content_tags"] = glyph.marked_content_tags;
        item["marked_content_id"] = glyph.marked_content_id >= 0 ? json(glyph.marked_content_id) : json(nullptr);
        item["optional_content_name"] = glyph.optional_content_name.empty() ? json(nullptr) : json(glyph.optional_content_name);
        item["optional_content_obj_id"] = glyph.optional_content_obj_id > 0 ? json(glyph.optional_content_obj_id) : json(nullptr);
        item["optional_content_dictionary"] = glyph.optional_content_dictionary.empty() ? json(nullptr) : json(glyph.optional_content_dictionary);
        item["fill_alpha"] = glyph.fill_alpha;
        item["stroke_alpha"] = glyph.stroke_alpha;
        item["alpha_is_shape"] = glyph.alpha_is_shape;
        item["text_knockout"] = glyph.text_knockout;
        item["blend_mode"] = glyph.blend_mode;
        item["blend_mode_raw"] = glyph.blend_mode_raw.empty() ? json(nullptr) : json(glyph.blend_mode_raw);
        item["soft_mask_mode"] = glyph.soft_mask_mode;
        item["soft_mask_obj_id"] = glyph.soft_mask_obj_id >= 0 ? json(glyph.soft_mask_obj_id) : json(nullptr);
        item["soft_mask_dictionary"] = glyph.soft_mask_dictionary.empty() ? json(nullptr) : json(glyph.soft_mask_dictionary);
        item["soft_mask_transfer_obj_id"] = glyph.soft_mask_transfer_obj_id > 0 ? json(glyph.soft_mask_transfer_obj_id) : json(nullptr);
        item["soft_mask_background"] = glyph.soft_mask_background;
        item["overprint_fill"] = glyph.overprint_fill;
        item["overprint_stroke"] = glyph.overprint_stroke;
        item["overprint_mode"] = glyph.overprint_mode;
        item["has_overprint_fill"] = glyph.has_overprint_fill;
        item["has_overprint_stroke"] = glyph.has_overprint_stroke;
        item["has_overprint_mode"] = glyph.has_overprint_mode;
        item["transparency_group_obj_id"] = glyph.transparency_group_obj_id > 0 ? json(glyph.transparency_group_obj_id) : json(nullptr);
        item["transparency_group_color_space"] = glyph.transparency_group_color_space.empty() ? json(nullptr) : json(glyph.transparency_group_color_space);
        item["transparency_group_dictionary"] = glyph.transparency_group_dictionary.empty() ? json(nullptr) : json(glyph.transparency_group_dictionary);
        item["transparency_group_isolated"] = glyph.transparency_group_isolated;
        item["transparency_group_knockout"] = glyph.transparency_group_knockout;
        item["has_transparency_group"] = glyph.has_transparency_group;
        item["actual_text"] = glyph.actual_text.empty() ? json(nullptr) : json(glyph.actual_text);
        item["word_space"] = glyph.word_space;
        item["clipped"] = glyph.clipped;
        item["has_clip_box"] = glyph.has_clip_box;
        item["clip_box"] = glyph.has_clip_box
            ? json({glyph.clip_box.x0, glyph.clip_box.y0, glyph.clip_box.x1, glyph.clip_box.y1})
            : json(nullptr);
        item["clip_paths"] = SceneClipPathsToJson(glyph.clip_paths);
        item["tj_adjustments_before"] = json::array();
        const float scale = glyph.writing_mode == 0 ? glyph.horizontal_scaling / 100.0f : 1.0f;
        for (float raw_adjustment : glyph.tj_adjustments_before) {
            item["tj_adjustments_before"].push_back({
                {"pdf_operand", raw_adjustment},
                {"advance", -raw_adjustment * glyph.font_size * 0.001f * scale}
            });
        }
        out.push_back(std::move(item));
        ++trace_index;
    }
    return out.dump();
}

static std::string PageGeometryToJson(const WinExtract::WinPageGeometry& geo) {
    const wz_matrix matrix = ComputePageCTM(geo);
    const std::array<float, 4> crop = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};
    const auto bounds = wz_transform_rect(crop, matrix);
    const float width = std::max(0.0f, bounds[2] - bounds[0]);
    const float height = std::max(0.0f, bounds[3] - bounds[1]);
    json out;
    out["mediabox"] = {geo.mediabox.x0, geo.mediabox.y0, geo.mediabox.x1, geo.mediabox.y1};
    out["cropbox"] = {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1};
    out["rotation"] = geo.rotate;
    out["user_unit"] = geo.user_unit;
    out["coordinate_system"] = "PDF user space, origin at bottom-left; page space, origin at cropped top-left";
    out["pdf_to_page_matrix"] = {matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f};
    out["pdf_to_page_points_matrix"] = {
        matrix.a * geo.user_unit, matrix.b * geo.user_unit,
        matrix.c * geo.user_unit, matrix.d * geo.user_unit,
        matrix.e * geo.user_unit, matrix.f * geo.user_unit};
    out["width"] = width;
    out["height"] = height;
    out["width_points"] = width * geo.user_unit;
    out["height_points"] = height * geo.user_unit;
    return out.dump();
}

static void AttachType3SceneInkGeometry(
    json& trace, const WinExtract::WinPage& page, const WinExtract::WinPageGeometry& geo) {
    std::vector<WinExtract::InkBounds> ink(trace.size()), visible(trace.size());
    const wz_matrix pm = ComputePageCTM(geo);
    const std::array<float, 6> page_matrix = {pm.a, pm.b, pm.c, pm.d, pm.e, pm.f};
    const auto page_bounds = wz_transform_rect(
        {geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1}, pm);
    auto merge = [](WinExtract::InkBounds& target, const std::array<float, 4>& box) {
        if (!target.has) {
            target.bbox = box;
            target.has = true;
            return;
        }
        target.bbox[0] = (std::min)(target.bbox[0], box[0]);
        target.bbox[1] = (std::min)(target.bbox[1], box[1]);
        target.bbox[2] = (std::max)(target.bbox[2], box[2]);
        target.bbox[3] = (std::max)(target.bbox[3], box[3]);
    };
    for (const auto& scene_item : page.scene) {
        const int index = scene_item.text_trace_index;
        if (index < 0 || static_cast<size_t>(index) >= trace.size() ||
            scene_item.type == WinExtract::WinSceneItemType::TEXT_GLYPH || !scene_item.has_bbox) continue;
        std::array<float, 4> box = wz_transform_rect(
            {scene_item.bbox.x0, scene_item.bbox.y0, scene_item.bbox.x1, scene_item.bbox.y1}, pm);
        if (scene_item.type == WinExtract::WinSceneItemType::VECTOR_PATH && scene_item.stroke && scene_item.has_line_width) {
            const float pad = std::max(0.0f, scene_item.line_width) * 0.5f *
                WinExtract::ink_max_scale(scene_item.path_source_ctm) *
                WinExtract::ink_max_scale(page_matrix) * (std::max)(1.0f, scene_item.miter_limit);
            box[0] -= pad; box[1] -= pad; box[2] += pad; box[3] += pad;
        }
        merge(ink[static_cast<size_t>(index)], box);
        bool intersects = true;
        auto visible_box = WinExtract::ink_intersect_rect(box, page_bounds, intersects);
        if (!intersects) continue;
        if (scene_item.has_clip_box) {
            visible_box = WinExtract::ink_intersect_rect(visible_box, wz_transform_rect(
                {scene_item.clip_box.x0, scene_item.clip_box.y0, scene_item.clip_box.x1, scene_item.clip_box.y1}, pm), intersects);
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
                x1 = (std::max)(x1, point.x); y1 = (std::max)(y1, point.y);
                has_point = true;
            }
            if (has_point) {
                visible_box = WinExtract::ink_intersect_rect(visible_box,
                    wz_transform_rect({x0, y0, x1, y1}, pm), intersects);
                if (!intersects) break;
            }
        }
        if (intersects) merge(visible[static_cast<size_t>(index)], visible_box);
    }
    for (size_t i = 0; i < ink.size(); ++i) {
        if (!ink[i].has || trace[i].value("ink_bbox_source", std::string("unavailable")) != "unavailable") continue;
        trace[i]["ink_bbox_page"] = ink[i].bbox;
        trace[i]["ink_bbox_confidence"] = "estimated";
        trace[i]["ink_bbox_is_exact"] = false;
        trace[i]["ink_bbox_source"] = "type3_scene_paths";
        if (visible[i].has) {
            trace[i]["visible_ink_bbox_page"] = visible[i].bbox;
            trace[i]["visible_ink_bbox_confidence"] = "estimated";
            trace[i]["visible_ink_bbox_is_exact"] = false;
        } else {
            trace[i]["visible_ink_bbox_page"] = nullptr;
            trace[i]["visible_ink_bbox_confidence"] = "clipped_out";
            trace[i]["visible_ink_bbox_is_exact"] = false;
        }
    }
}

static std::string PageSceneToJson(
    const std::shared_ptr<WinExtract::WinPdfDocument>& doc,
    int page_index,
    const ExtractedPage& extracted) {
    json trace = json::parse(TextTraceToJson(doc, page_index, extracted.text_trace, extracted.geo));
    AttachType3SceneInkGeometry(trace, extracted.page, extracted.geo);
    json out;
    out["scene_version"] = 3;
    out["page_index"] = page_index;
    out["coordinate_space"] = "PDF user space (origin at bottom-left); use page_geometry.pdf_to_page_matrix for Word/page coordinates";
    out["page_geometry"] = json::parse(PageGeometryToJson(extracted.geo));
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
    out["color_spaces"] = json::object();
    for (const auto& entry : doc->get_page_color_space_map(page_index)) {
        const auto& cs = entry.second;
        auto curve_json = [](const WinExtract::WinIccCurve& curve) {
            return json{{"type", static_cast<int>(curve.type)}, {"gamma", curve.gamma}, {"table", curve.table}};
        };
        json value = {
            {"kind", color_space_kind_name(cs.kind)},
            {"component_count", cs.component_count},
            {"alt_kind", color_space_kind_name(cs.alt_kind)},
            {"alt_component_count", cs.alt_component_count},
            {"lab_white_xyz", {cs.lab_white_x, cs.lab_white_y, cs.lab_white_z}},
            {"has_tint_transform", cs.has_tint_transform},
            {"tint_function_type", cs.tint_function_type},
            {"tint_input_count", cs.tint_input_count},
            {"tint_output_count", cs.tint_output_count},
            {"tint_n", cs.tint_n},
            {"tint_domain", cs.tint_domain},
            {"tint_range", cs.tint_range},
            {"tint_c0", cs.tint_c0},
            {"tint_c1", cs.tint_c1},
            {"tint_size", cs.tint_size},
            {"tint_bits_per_sample", cs.tint_bits_per_sample},
            {"tint_encode", cs.tint_encode},
            {"tint_decode", cs.tint_decode},
            {"tint_samples_base64", cs.tint_samples.empty() ? json(nullptr) : json(Winnerz::base64_encode(cs.tint_samples.data(), static_cast<unsigned int>(cs.tint_samples.size())))},
            {"icc_profile_obj_id", cs.icc_profile_obj_id > 0 ? json(cs.icc_profile_obj_id) : json(nullptr)},
            {"icc_profile_decoded", cs.icc_profile_decoded},
            {"icc_profile_base64", cs.icc_profile_data.empty() ? json(nullptr) : json(Winnerz::base64_encode(cs.icc_profile_data.data(), static_cast<unsigned int>(cs.icc_profile_data.size())))},
            {"has_icc_rgb_profile", cs.has_icc_rgb_profile},
            {"icc_rgb_to_xyz", cs.icc_rgb_to_xyz},
            {"icc_trc_r", curve_json(cs.icc_trc_r)},
            {"icc_trc_g", curve_json(cs.icc_trc_g)},
            {"icc_trc_b", curve_json(cs.icc_trc_b)}
        };
        out["color_spaces"][entry.first] = std::move(value);
    }
    out["output_intents"] = json::array();
    for (const auto& intent : doc->get_document_output_intents()) {
        out["output_intents"].push_back({
            {"object_id", intent.object_id},
            {"subtype", intent.subtype},
            {"output_condition", intent.output_condition},
            {"output_condition_identifier", intent.output_condition_identifier},
            {"registry_name", intent.registry_name},
            {"info", intent.info},
            {"raw_dictionary", intent.raw_dictionary},
            {"destination_profile_object_id", intent.destination_profile_object_id > 0
                ? json(intent.destination_profile_object_id) : json(nullptr)},
            {"destination_profile_dictionary", intent.destination_profile_dictionary.empty()
                ? json(nullptr) : json(intent.destination_profile_dictionary)},
            {"destination_profile_decoded", intent.destination_profile_decoded},
            {"destination_profile_base64", intent.destination_profile_data.empty()
                ? json(nullptr) : json(Winnerz::base64_encode(intent.destination_profile_data.data(), static_cast<unsigned int>(intent.destination_profile_data.size())))}
        });
    }
    out["tagged_structure_tree_present"] = doc->has_structure_tree();
    const int struct_parents_key = doc->get_page_struct_parents_key(page_index);
    out["struct_parents_key"] = struct_parents_key >= 0 ? json(struct_parents_key) : json(nullptr);
    out["structure_marks"] = json::array();
    for (const auto& mark : doc->get_page_structure_marks(page_index)) {
        out["structure_marks"].push_back({
            {"mcid", mark.mcid},
            {"structure_object_id", mark.structure_object_id > 0 ? json(mark.structure_object_id) : json(nullptr)},
            {"parent_structure_object_id", mark.parent_structure_object_id > 0 ? json(mark.parent_structure_object_id) : json(nullptr)},
            {"page_object_id", mark.page_object_id > 0 ? json(mark.page_object_id) : json(nullptr)},
            {"role", mark.role},
            {"alt_raw", mark.alt_raw.empty() ? json(nullptr) : json(mark.alt_raw)},
            {"title_raw", mark.title_raw.empty() ? json(nullptr) : json(mark.title_raw)},
            {"content_stream_obj_id", mark.content_stream_obj_id > 0 ? json(mark.content_stream_obj_id) : json(nullptr)},
            {"annotation_obj_id", mark.annotation_obj_id > 0 ? json(mark.annotation_obj_id) : json(nullptr)},
            {"reading_order", mark.reading_order},
            {"is_object_reference", mark.is_object_reference},
            {"actual_text", mark.actual_text.empty() ? json(nullptr) : json(mark.actual_text)},
            {"mapping_source", mark.mapping_source},
            {"structure_path", mark.structure_path}
        });
    }
    out["items"] = json::array();

    for (const auto& scene_item : extracted.page.scene) {
        json item;
        item["id"] = "page:" + std::to_string(page_index) + ":paint:" + std::to_string(scene_item.paint_order);
        item["paint_order"] = scene_item.paint_order;
        item["text_trace_index"] = scene_item.text_trace_index >= 0
            ? json(scene_item.text_trace_index) : json(nullptr);
        item["source_content_obj_id"] = scene_item.source_content_obj_id > 0
            ? json(scene_item.source_content_obj_id) : json(nullptr);
        item["fill_alpha"] = scene_item.fill_alpha;
        item["stroke_alpha"] = scene_item.stroke_alpha;
        item["alpha_is_shape"] = scene_item.alpha_is_shape;
        item["text_knockout"] = scene_item.text_knockout;
        item["blend_mode"] = scene_item.blend_mode;
        item["blend_mode_raw"] = scene_item.blend_mode_raw.empty() ? json(nullptr) : json(scene_item.blend_mode_raw);
        item["rendering_intent"] = scene_item.rendering_intent;
        item["flatness_tolerance"] = scene_item.flatness_tolerance;
        item["soft_mask_mode"] = scene_item.soft_mask_mode;
        item["soft_mask_obj_id"] = scene_item.soft_mask_obj_id >= 0 ? json(scene_item.soft_mask_obj_id) : json(nullptr);
        item["soft_mask_dictionary"] = scene_item.soft_mask_dictionary.empty() ? json(nullptr) : json(scene_item.soft_mask_dictionary);
        item["soft_mask_transfer_obj_id"] = scene_item.soft_mask_transfer_obj_id > 0 ? json(scene_item.soft_mask_transfer_obj_id) : json(nullptr);
        item["soft_mask_background"] = scene_item.soft_mask_background;
        item["overprint_fill"] = scene_item.overprint_fill;
        item["overprint_stroke"] = scene_item.overprint_stroke;
        item["overprint_mode"] = scene_item.overprint_mode;
        item["has_overprint_fill"] = scene_item.has_overprint_fill;
        item["has_overprint_stroke"] = scene_item.has_overprint_stroke;
        item["has_overprint_mode"] = scene_item.has_overprint_mode;
        item["transparency_group_obj_id"] = scene_item.transparency_group_obj_id > 0 ? json(scene_item.transparency_group_obj_id) : json(nullptr);
        item["transparency_group_color_space"] = scene_item.transparency_group_color_space.empty() ? json(nullptr) : json(scene_item.transparency_group_color_space);
        item["transparency_group_dictionary"] = scene_item.transparency_group_dictionary.empty() ? json(nullptr) : json(scene_item.transparency_group_dictionary);
        item["transparency_group_isolated"] = scene_item.transparency_group_isolated;
        item["transparency_group_knockout"] = scene_item.transparency_group_knockout;
        item["has_transparency_group"] = scene_item.has_transparency_group;
        item["actual_text"] = scene_item.actual_text.empty() ? json(nullptr) : json(scene_item.actual_text);
        item["clip_paths"] = SceneClipPathsToJson(scene_item.clip_paths);
        item["marked_content_tags"] = scene_item.marked_content_tags;
        item["marked_content_id"] = scene_item.marked_content_id >= 0 ? json(scene_item.marked_content_id) : json(nullptr);
        item["optional_content_name"] = scene_item.optional_content_name.empty() ? json(nullptr) : json(scene_item.optional_content_name);
        item["optional_content_obj_id"] = scene_item.optional_content_obj_id > 0 ? json(scene_item.optional_content_obj_id) : json(nullptr);
        item["optional_content_dictionary"] = scene_item.optional_content_dictionary.empty() ? json(nullptr) : json(scene_item.optional_content_dictionary);
        item["source_object_id"] = nullptr;
        item["source_refs"] = json::array();
        if (scene_item.optional_content_obj_id > 0) item["source_refs"].push_back({
            {"role", "optional_content_group"}, {"object_id", scene_item.optional_content_obj_id},
            {"resource_name", scene_item.optional_content_name}
        });
        if (scene_item.source_content_obj_id > 0) {
            item["source_refs"].push_back({
                {"role", "content_stream"},
                {"object_id", scene_item.source_content_obj_id},
                {"resource_name", ""}
            });
        }
        item["has_bbox"] = scene_item.has_bbox;
        item["bbox"] = scene_item.has_bbox
            ? json({scene_item.bbox.x0, scene_item.bbox.y0, scene_item.bbox.x1, scene_item.bbox.y1})
            : json(nullptr);
        item["has_clip_box"] = scene_item.has_clip_box;
        item["clip_box"] = scene_item.has_clip_box
            ? json({scene_item.clip_box.x0, scene_item.clip_box.y0, scene_item.clip_box.x1, scene_item.clip_box.y1})
            : json(nullptr);

        switch (scene_item.type) {
            case WinExtract::WinSceneItemType::TEXT_GLYPH:
                item["type"] = "text_glyph";
                item["text_trace_index"] = scene_item.text_trace_index;
                if (scene_item.text_trace_index >= 0 &&
                    static_cast<size_t>(scene_item.text_trace_index) < trace.size()) {
                    const json& glyph = trace[static_cast<size_t>(scene_item.text_trace_index)];
                    item["glyph"] = glyph;
                    item["ink_bbox_page"] = glyph["ink_bbox_page"];
                    item["visible_ink_bbox_page"] = glyph["visible_ink_bbox_page"];
                    item["ink_bbox_confidence"] = glyph["ink_bbox_confidence"];
                    item["visible_ink_bbox_confidence"] = glyph["visible_ink_bbox_confidence"];
                    item["ink_bbox_is_exact"] = glyph["ink_bbox_is_exact"];
                    item["visible_ink_bbox_is_exact"] = glyph["visible_ink_bbox_is_exact"];
                    item["ink_bbox_source"] = glyph["ink_bbox_source"];
                    const int font_obj_id = glyph.value("font_obj_id", -1);
                    if (font_obj_id > 0) {
                        item["source_refs"].push_back({
                            {"role", "font"}, {"object_id", font_obj_id},
                            {"resource_name", glyph.value("font_resource", std::string())}
                        });
                    }
                    item["has_bbox"] = glyph.value("has_quad", false);
                    if (item["has_bbox"].get<bool>()) {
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
                item["resource_smask_obj_id"] = scene_item.resource_smask_obj_id > 0
                    ? json(scene_item.resource_smask_obj_id) : json(nullptr);
                item["resource_mask_obj_id"] = scene_item.resource_mask_obj_id > 0
                    ? json(scene_item.resource_mask_obj_id) : json(nullptr);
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
                    ? json(nullptr) : json(Winnerz::base64_encode(scene_item.image_indexed_palette.data(),
                        static_cast<unsigned int>(scene_item.image_indexed_palette.size())));
                if (scene_item.resource_obj_id > 0) {
                    item["source_object_id"] = scene_item.resource_obj_id;
                    item["source_refs"].push_back({
                        {"role", "image_xobject"}, {"object_id", scene_item.resource_obj_id},
                        {"resource_name", scene_item.resource_name}
                    });
                }
                if (scene_item.resource_smask_obj_id > 0) {
                    item["source_refs"].push_back({
                        {"role", "image_soft_mask"}, {"object_id", scene_item.resource_smask_obj_id},
                        {"resource_name", scene_item.resource_name}
                    });
                }
                if (scene_item.resource_mask_obj_id > 0) {
                    item["source_refs"].push_back({
                        {"role", "image_mask"}, {"object_id", scene_item.resource_mask_obj_id},
                        {"resource_name", scene_item.resource_name}
                    });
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
                item["resource_obj_id"] = scene_item.resource_obj_id > 0
                    ? json(scene_item.resource_obj_id) : json(nullptr);
                item["raw_dictionary"] = scene_item.raw_dictionary;
                item["transform"] = scene_item.transform;
                if (!scene_item.encoded_data.empty()) item["resource_stream_base64"] = Winnerz::base64_encode(
                    scene_item.encoded_data.data(), static_cast<unsigned int>(scene_item.encoded_data.size()));
                if (scene_item.type == WinExtract::WinSceneItemType::SHADING && scene_item.resource_obj_id > 0) {
                    item["source_object_id"] = scene_item.resource_obj_id;
                    item["source_refs"].push_back({{"role", "shading_resource"}, {"object_id", scene_item.resource_obj_id}, {"resource_name", scene_item.resource_name}});
                }
                if (scene_item.type == WinExtract::WinSceneItemType::ANNOTATION) {
                    item["annotation_obj_id"] = scene_item.annotation_obj_id;
                    item["appearance_obj_id"] = scene_item.appearance_obj_id > 0 ? json(scene_item.appearance_obj_id) : json(nullptr);
                    item["appearance_mode"] = scene_item.appearance_mode;
                    item["appearance_mode_requested"] = scene_item.appearance_mode_requested;
                    item["appearance_mode_fallback"] = scene_item.appearance_mode_fallback;
                    item["appearance_raw_dictionary"] = scene_item.appearance_raw_dictionary;
                    item["appearance_resources_dictionary"] = scene_item.appearance_resources_dictionary;
                    item["appearance_stream_base64"] = scene_item.appearance_decoded_stream.empty()
                        ? json(nullptr) : json(Winnerz::base64_encode(scene_item.appearance_decoded_stream.data(),
                            static_cast<unsigned int>(scene_item.appearance_decoded_stream.size())));
                    item["appearance_bbox"] = scene_item.has_appearance_bbox
                        ? json(scene_item.appearance_bbox) : json(nullptr);
                    item["appearance_matrix"] = scene_item.has_appearance_matrix
                        ? json(scene_item.appearance_matrix) : json(nullptr);
                    item["appearance_interpreted"] = scene_item.appearance_interpreted;
                    item["appearance_stream_decoded"] = scene_item.appearance_stream_decoded;
                    item["subtype"] = scene_item.annotation_subtype;
                    item["contents_raw"] = scene_item.annotation_contents_raw;
                    item["flags"] = scene_item.annotation_flags;
                    item["struct_parent_key"] = scene_item.annotation_struct_parent_key >= 0 ? json(scene_item.annotation_struct_parent_key) : json(nullptr);
                    item["structure_object_id"] = scene_item.annotation_structure_object_id > 0 ? json(scene_item.annotation_structure_object_id) : json(nullptr);
                    item["structure_parent_object_id"] = scene_item.annotation_structure_parent_object_id > 0 ? json(scene_item.annotation_structure_parent_object_id) : json(nullptr);
                    item["structure_reading_order"] = scene_item.annotation_structure_reading_order >= 0 ? json(scene_item.annotation_structure_reading_order) : json(nullptr);
                    item["structure_role"] = scene_item.annotation_structure_role.empty() ? json(nullptr) : json(scene_item.annotation_structure_role);
                    item["structure_path"] = scene_item.annotation_structure_path;
                    item["actual_text"] = scene_item.annotation_actual_text.empty() ? json(nullptr) : json(scene_item.annotation_actual_text);
                    item["source_object_id"] = scene_item.annotation_obj_id;
                    item["source_refs"].push_back({{"role", "annotation"}, {"object_id", scene_item.annotation_obj_id}, {"resource_name", scene_item.annotation_subtype}});
                    if (scene_item.appearance_obj_id > 0) item["source_refs"].push_back({{"role", "annotation_appearance"}, {"object_id", scene_item.appearance_obj_id}, {"resource_name", scene_item.annotation_subtype}});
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
                item["path_source_ctm"] = scene_item.has_path_source_ctm
                    ? json(scene_item.path_source_ctm) : json(nullptr);
                item["line_width"] = scene_item.has_line_width ? json(scene_item.line_width) : json(nullptr);
                item["line_cap"] = scene_item.line_cap;
                item["line_join"] = scene_item.line_join;
                item["miter_limit"] = scene_item.miter_limit;
                item["dash_phase"] = scene_item.dash_phase;
                item["dashes"] = scene_item.dashes;
                item["fill_pattern_name"] = scene_item.fill_pattern_name.empty() ? json(nullptr) : json(scene_item.fill_pattern_name);
                item["fill_pattern_obj_id"] = scene_item.fill_pattern_obj_id > 0 ? json(scene_item.fill_pattern_obj_id) : json(nullptr);
                item["fill_pattern_dictionary"] = scene_item.fill_pattern_dictionary;
                item["fill_pattern_stream_base64"] = scene_item.fill_pattern_stream.empty() ? json(nullptr) : json(Winnerz::base64_encode(scene_item.fill_pattern_stream.data(), static_cast<unsigned int>(scene_item.fill_pattern_stream.size())));
                item["stroke_pattern_name"] = scene_item.stroke_pattern_name.empty() ? json(nullptr) : json(scene_item.stroke_pattern_name);
                item["stroke_pattern_obj_id"] = scene_item.stroke_pattern_obj_id > 0 ? json(scene_item.stroke_pattern_obj_id) : json(nullptr);
                item["stroke_pattern_dictionary"] = scene_item.stroke_pattern_dictionary;
                item["stroke_pattern_stream_base64"] = scene_item.stroke_pattern_stream.empty() ? json(nullptr) : json(Winnerz::base64_encode(scene_item.stroke_pattern_stream.data(), static_cast<unsigned int>(scene_item.stroke_pattern_stream.size())));
                if (scene_item.fill_pattern_obj_id > 0) item["source_refs"].push_back({{"role", "fill_pattern"}, {"object_id", scene_item.fill_pattern_obj_id}, {"resource_name", scene_item.fill_pattern_name}});
                if (scene_item.stroke_pattern_obj_id > 0) item["source_refs"].push_back({{"role", "stroke_pattern"}, {"object_id", scene_item.stroke_pattern_obj_id}, {"resource_name", scene_item.stroke_pattern_name}});
                item["path"] = ScenePathToJson(scene_item.path);
                break;
            }
        }
        out["items"].push_back(std::move(item));
    }
    out["scene_operator_diagnostics"] = json::array();
    out["unhandled_operators"] = json::array();
    out["incomplete_features"] = json::array();
    std::set<std::string> seen_unhandled_operators;
    std::set<std::string> seen_incomplete_features;
    for (const auto& diagnostic : extracted.page.scene_operator_diagnostics) {
        out["scene_operator_diagnostics"].push_back({
            {"code", diagnostic.code},
            {"operator", diagnostic.operator_name},
            {"message", diagnostic.message},
            {"resource_name", diagnostic.resource_name.empty() ? json(nullptr) : json(diagnostic.resource_name)},
            {"source_content_obj_id", diagnostic.source_content_obj_id > 0
                ? json(diagnostic.source_content_obj_id) : json(nullptr)},
            {"stream_offset", diagnostic.stream_offset}
        });
        if (diagnostic.code == "unhandled_operator" &&
            seen_unhandled_operators.insert(diagnostic.operator_name).second) {
            out["unhandled_operators"].push_back(diagnostic.operator_name);
        }
        if (seen_incomplete_features.insert(diagnostic.code).second) {
            out["incomplete_features"].push_back(diagnostic.code);
        }
    }
    out["has_unhandled_operators"] = !out["unhandled_operators"].empty();
    out["has_incomplete_scene"] = !out["incomplete_features"].empty();
    // PDF dictionaries may contain raw PDFDocEncoding/UTF-16 bytes in fields
    // intentionally exposed as *_raw. JSON requires UTF-8, so keep the scene
    // usable for such PDFs by replacing invalid byte sequences at the JSON
    // boundary instead of throwing nlohmann::json::type_error.316.
    return out.dump(-1, ' ', false, json::error_handler_t::replace);
}

static json ExtractedPageToJson(const ExtractedPage& extracted, int page_index, bool include_chars, bool sort_output) {
    wz_matrix ctm = ComputePageCTM(extracted.geo);
    std::array<float, 4> crop_arr = {extracted.geo.cropbox.x0, extracted.geo.cropbox.y0, extracted.geo.cropbox.x1, extracted.geo.cropbox.y1};
    std::array<float, 4> page_bbox = wz_transform_rect(crop_arr, ctm);

    float width = std::max(0.0f, page_bbox[2] - page_bbox[0]);
    float height = std::max(0.0f, page_bbox[3] - page_bbox[1]);

    json out;
    out["page_num"] = page_index;
    out["width"] = width;
    out["height"] = height;

    std::vector<const WinExtract::WinBlock*> sorted_blocks;
    for (const auto& block : extracted.page.blocks) sorted_blocks.push_back(&block);
    
    if (sort_output) {
        std::stable_sort(sorted_blocks.begin(), sorted_blocks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
            auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);
            if (y_a != y_b) return y_a < y_b;
            if (ab[0] != bb[0]) return ab[0] < bb[0];
            return false;
        });
    }

    json blocks_list = json::array();
    for (const auto* block_ptr : sorted_blocks) {
        const auto& block = *block_ptr;
        json block_dict;
        block_dict["type"] = (block.type == WinExtract::BlockType::TEXT) ? 0 : 1;
        auto bb = wz_transform_rect({block.bbox.x0, block.bbox.y0, block.bbox.x1, block.bbox.y1}, ctm);
        block_dict["bbox"] = {bb[0], bb[1], bb[2], bb[3]};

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
            auto lb = wz_transform_rect({line.bbox.x0, line.bbox.y0, line.bbox.x1, line.bbox.y1}, ctm);
            line_dict["bbox"] = {lb[0], lb[1], lb[2], lb[3]};
            line_dict["wmode"] = line.wmode;
            auto td = wz_transform_point(line.dir.x, line.dir.y, ctm);
            auto to = wz_transform_point(0, 0, ctm);
            line_dict["dir"] = {td[0] - to[0], td[1] - to[1]};

            const auto spans = BuildLineSpans(line);
            json spans_list = json::array();
            for (const auto& span : spans) {
                json span_dict;
                span_dict["text"] = SpanText(span);
                auto sb = wz_transform_rect({span.bbox.x0, span.bbox.y0, span.bbox.x1, span.bbox.y1}, ctm);
                span_dict["bbox"] = {sb[0], sb[1], sb[2], sb[3]};
                
                std::array<float, 2> origin;
                if (!span.chars.empty()) origin = wz_transform_point(span.chars.front()->origin.x, span.chars.front()->origin.y, ctm);
                else origin = wz_transform_point(span.bbox.x0, span.bbox.y0, ctm);
                span_dict["origin"] = {origin[0], origin[1]};

                span_dict["font"] = span.font_name; span_dict["size"] = span.font_size;
                span_dict["ascender"] = span.ascender; span_dict["descender"] = span.descender;
                char color_buf[16];
                std::snprintf(color_buf, sizeof(color_buf), "#%06X", span.color & 0xFFFFFF);
                span_dict["color"] = std::string(color_buf);
                span_dict["flags"] = SpanFlags(span);

                if (include_chars) {
                    json chars_list = json::array();
                    for (const auto* ch : span.chars) {
                        if (!ch) continue;
                        json ch_dict;
                        ch_dict["c"] = Utf8FromCodepoint(ch->c);
                        ch_dict["u"] = ch->c;
                        ch_dict["text_trace_index"] = ch->text_trace_index >= 0
                            ? json(ch->text_trace_index) : json(nullptr);
                        auto co = wz_transform_point(ch->origin.x, ch->origin.y, ctm);
                        ch_dict["origin"] = {co[0], co[1]};
                        auto cb2 = wz_transform_rect(QuadToBBox(ch->quad), ctm);
                        ch_dict["bbox"] = {cb2[0], cb2[1], cb2[2], cb2[3]};
                        ch_dict["bidi"] = ch->bidi; ch_dict["wmode"] = span.wmode; ch_dict["flags"] = SpanFlags(span);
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

static std::string ExtractTextPlain(const std::shared_ptr<WinExtract::WinPdfDocument>& doc, int page_index, bool sort_output) {
    const ExtractedPage ep = ExtractTextPage(doc, page_index, sort_output);
    wz_matrix ctm = ComputePageCTM(ep.geo);
    std::vector<const WinExtract::WinBlock*> sorted_blocks;
    for (const auto& block : ep.page.blocks) sorted_blocks.push_back(&block);
    
    if (sort_output) {
        std::stable_sort(sorted_blocks.begin(), sorted_blocks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
            auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
            auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
            auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
            float y_a = quantize_y(ab[3]);
            float y_b = quantize_y(bb[3]);
            if (y_a != y_b) return y_a < y_b;
            if (ab[0] != bb[0]) return ab[0] < bb[0];
            return false;
        });
    }

    std::string text_out;
    for (const auto* bp : sorted_blocks) {
        if (bp->type != WinExtract::BlockType::TEXT) continue;
        for (const auto& line : bp->lines) {
            for (size_t ci = 0; ci < line.chars.size(); ++ci) {
                const auto& ch = line.chars[ci];
                if (line.joined && ci == line.chars.size() - 1 && ch.c == '-') continue;
                AppendUtf8Codepoint(text_out, ch.c);
            }
            if (!line.joined) text_out += "\n";
        }
    }
    return text_out;
}

// ──────────────────────────────────────────────────────────────────────────────────
// WasmDocument - Lớp được Expose sang JS qua Embind
// ──────────────────────────────────────────────────────────────────────────────────
class WasmDocument {
public:
    std::string path_;
    std::vector<uint8_t> mem_data_;
    std::shared_ptr<WinExtract::WinPdfDocument> doc_;

    WasmDocument(const emscripten::val& pdf_bytes_val) {
        mem_data_ = ValToVec(pdf_bytes_val);
        path_ = "<memory>";
        doc_ = WinExtract::WinPdfDocument::open_from_memory(mem_data_);
        if (!doc_) throw std::runtime_error("Cannot open PDF: invalid file or xref not found");
    }

    int pageCount() const { return doc_->count_pages(); }
    bool isEncrypted() const { return doc_->is_encrypted(); }
    bool hasStructureTree() const { return doc_->has_structure_tree(); }
    void clearPageCache() { if (doc_) doc_->clear_page_cache(); }

    std::string pageRect(int i) const {
        checkPage(i);
        const auto geo = doc_->get_page_geometry(i);
        wz_matrix ctm = ComputePageCTM(geo);
        auto cb = wz_transform_rect({geo.cropbox.x0, geo.cropbox.y0, geo.cropbox.x1, geo.cropbox.y1}, ctm);
        float w = std::max(0.0f, cb[2] - cb[0]), h = std::max(0.0f, cb[3] - cb[1]);
        return json{0.0f, 0.0f, w, h}.dump();
    }

    std::string getTextPlain(int i, bool sort = false) const {
        checkPage(i);
        return ExtractTextPlain(doc_, i, sort);
    }

    std::string getDict(int i, bool sort = false) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, sort);
        json out = ExtractedPageToJson(ep, i, false, sort);
        return out.dump();
    }

    std::string getRawDict(int i, bool sort = false) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, sort);
        json out = ExtractedPageToJson(ep, i, true, sort);
        return out.dump();
    }

    std::string getTextTrace(int i) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, false);
        return TextTraceToJson(doc_, i, ep.text_trace, ep.geo);
    }

    std::string getPageScene(int i) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, false);
        return PageSceneToJson(doc_, i, ep);
    }

    std::string getPageSceneForAppearance(int i, const std::string& appearance_mode) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, false, appearance_mode);
        return PageSceneToJson(doc_, i, ep);
    }

    std::string getPageGeometry(int i) const {
        checkPage(i);
        return PageGeometryToJson(doc_->get_page_geometry(i));
    }

    std::string getBlocks(int i, bool sort = false) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, sort);
        wz_matrix ctm = ComputePageCTM(ep.geo);
        std::vector<const WinExtract::WinBlock*> blks;
        for (const auto& b : ep.page.blocks) blks.push_back(&b);
        if (sort) {
            std::stable_sort(blks.begin(), blks.end(), [&ctm](const WinExtract::WinBlock* a, const WinExtract::WinBlock* b) {
                auto ab = wz_transform_rect({a->bbox.x0, a->bbox.y0, a->bbox.x1, a->bbox.y1}, ctm);
                auto bb = wz_transform_rect({b->bbox.x0, b->bbox.y0, b->bbox.x1, b->bbox.y1}, ctm);
                auto quantize_y = [](float y) { return std::round(y / 2.0f) * 2.0f; };
                float y_a = quantize_y(ab[3]);
                float y_b = quantize_y(bb[3]);
                if (y_a != y_b) return y_a > y_b;
                if (ab[0] != bb[0]) return ab[0] < bb[0];
                return ab[1] > bb[1];
            });
        }
        json out = json::array();
        for (size_t idx = 0; idx < blks.size(); ++idx) {
            const auto* bp = blks[idx];
            std::string txt;
            for (const auto& line : bp->lines) {
                const auto spans = BuildLineSpans(line);
                for (const auto& sp : spans) for (const auto* ch : sp.chars) if (ch) AppendUtf8Codepoint(txt, ch->c);
                txt += "\n";
            }
            auto bb = wz_transform_rect({bp->bbox.x0, bp->bbox.y0, bp->bbox.x1, bp->bbox.y1}, ctm);
            json bd;
            bd["bbox"] = {bb[0], bb[1], bb[2], bb[3]};
            bd["text"] = txt;
            bd["type"] = (bp->type == WinExtract::BlockType::TEXT) ? 0 : 1;
            bd["block_no"] = idx;
            out.push_back(std::move(bd));
        }
        return out.dump();
    }

    std::string extractText(int i) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i);
        WinExtract::WinTextExtractor dev;
        return dev.get_text(ep.page);
    }

    // ÄÆ N LUá»’NG
    std::string getAllText() const {
        int n = doc_->count_pages();
        std::string final_res;
        final_res.reserve(n * 2048);
        for (int i = 0; i < n; ++i) {
            final_res += ExtractTextPlain(doc_, i, false);
            if (i < n - 1) final_res += "\x0C";
        }
        return final_res;
    }

    std::string getJson(int i, bool include_chars = false, bool sort = false) const {
        checkPage(i);
        json out = ExtractedPageToJson(ExtractTextPage(doc_, i, sort), i, include_chars, sort);
        return out.dump();
    }

    // ÄÆ N LUá»’NG
    std::string getAllDictsJson(bool include_chars = false, bool sort = false) const {
        int n = doc_->count_pages();
        std::string final_res = "[";
        for (int i = 0; i < n; ++i) {
            json out = ExtractedPageToJson(ExtractTextPage(doc_, i, sort), i, include_chars, sort);
            final_res += out.dump();
            if (i < n - 1) final_res += ",";
        }
        final_res += "]";
        return final_res;
    }

    std::string getPageFontBasenames(int i) const {
        checkPage(i);
        const auto mm = doc_->get_page_font_vertical_metrics_map(i);
        json out = json::object();
        for (const auto& kv : mm) if (!kv.second.base_font.empty()) out[kv.first] = kv.second.base_font;
        return out.dump();
    }

    emscripten::val getFonts(int i) const {
        checkPage(i);
        const auto mm = doc_->get_page_font_vertical_metrics_map(i);
        const auto name_to_id = doc_->get_page_font_name_to_id(i);
        emscripten::val out = emscripten::val::array();
        size_t idx = 0;
        for (const auto& kv : mm) {
            auto it = name_to_id.find(kv.first);
            if (it != name_to_id.end()) {
                emscripten::val font_obj = emscripten::val::object();
                font_obj.set("font_obj_id", it->second);
                font_obj.set("name", kv.first);
                font_obj.set("basefont", kv.second.base_font);
                out.set(idx++, font_obj);
            }
        }
        return out;
    }

    std::string getGlyphMetricsJson(int font_obj_id, emscripten::val glyph_ids_val) const {
        std::vector<uint32_t> glyph_ids = emscripten::vecFromJSArray<uint32_t>(glyph_ids_val);
        const auto metrics = doc_->get_glyph_metrics(font_obj_id, glyph_ids);
        json out = json::array();
        for (const auto& metric : metrics) {
            out.push_back({
                {"glyph_id", metric.glyph_id},
                {"available", metric.available},
                {"units_per_em", metric.units_per_em},
                {"advance", {metric.advance_x, metric.advance_y}},
                {"bbox", {metric.bbox.x0, metric.bbox.y0, metric.bbox.x1, metric.bbox.y1}},
                {"unicode", metric.unicode},
                {"has_outline", metric.has_outline},
                {"outline", ScenePathToJson(metric.outline)},
                {"bbox_units", "font design units; y axis points upward"}
            });
        }
        return out.dump();
    }

    std::string getType3CharprocsJson(int font_obj_id) const {
        json out = json::array();
        for (const auto& proc : doc_->get_type3_charprocs(font_obj_id)) {
            const std::string encoded_program = proc.decoded_program.empty() ? std::string() :
                Winnerz::base64_encode(proc.decoded_program.data(), static_cast<unsigned int>(proc.decoded_program.size()));
            out.push_back({
                {"font_obj_id", proc.font_object_id},
                {"charproc_obj_id", proc.charproc_object_id},
                {"pdf_char_code", proc.pdf_char_code >= 0 ? json(proc.pdf_char_code) : json(nullptr)},
                {"pdf_char_codes", proc.pdf_char_codes},
                {"glyph_name", proc.glyph_name},
                {"unicode", proc.unicode},
                {"width", proc.has_width ? json(proc.width) : json(nullptr)},
                {"font_bbox", proc.has_font_bbox
                    ? json({proc.font_bbox[0], proc.font_bbox[1], proc.font_bbox[2], proc.font_bbox[3]})
                    : json(nullptr)},
                {"font_matrix", {proc.font_matrix[0], proc.font_matrix[1], proc.font_matrix[2],
                                 proc.font_matrix[3], proc.font_matrix[4], proc.font_matrix[5]}},
                {"has_charproc", proc.has_charproc},
                {"decoded", proc.decoded},
                {"charproc_dictionary", proc.charproc_dictionary},
                {"program_base64", encoded_program},
                {"render_status", proc.decoded ? "decoded_program_available_for_scene_interpretation" : "unsupported_or_decode_failed"}
            });
        }
        return out.dump();
    }

    emscripten::val getImages(int i) const {
        checkPage(i);
        auto img_map = doc_->get_page_image_xobject_map(i);
        emscripten::val out = emscripten::val::array();
        if (img_map) {
            size_t idx = 0;
            for (const auto& kv : *img_map) {
                const auto& img = kv.second;
                emscripten::val img_obj = emscripten::val::object();
                img_obj.set("id", kv.first);
                img_obj.set("width", img.width);
                img_obj.set("height", img.height);
                img_obj.set("bpc", img.bits_per_component);
                img_obj.set("colorspace", img.color_space);
                img_obj.set("filter", img.filter);
                img_obj.set("smask_obj_id", img.smask_obj_id > 0 ? emscripten::val(img.smask_obj_id) : emscripten::val::null());
                img_obj.set("mask_obj_id", img.mask_obj_id > 0 ? emscripten::val(img.mask_obj_id) : emscripten::val::null());
                img_obj.set("image_mask", img.image_mask);
                img_obj.set("interpolate", img.interpolate);
                img_obj.set("smask_in_data", img.smask_in_data);
                img_obj.set("stream_decoded", img.stream_decoded);
                auto mask_key = emscripten::val::array();
                for (size_t j = 0; j < img.mask_color_key.size(); ++j) mask_key.set(j, img.mask_color_key[j]);
                img_obj.set("mask_color_key", mask_key);
                auto decode = emscripten::val::array();
                for (size_t j = 0; j < img.decode.size(); ++j) decode.set(j, img.decode[j]);
                img_obj.set("decode", decode);
                if (img.stream_ptr) {
                    img_obj.set("stream", VecToVal(*img.stream_ptr));
                } else {
                    img_obj.set("stream", emscripten::val::null());
                }
                if (img.smask_ptr) {
                    img_obj.set("smask_stream", VecToVal(*img.smask_ptr));
                } else {
                    img_obj.set("smask_stream", emscripten::val::null());
                }
                auto mask_to_val = [](const WinExtract::WinImageMaskXObject& mask) {
                    if (mask.obj_id <= 0) return emscripten::val::null();
                    emscripten::val out = emscripten::val::object();
                    out.set("object_id", mask.obj_id);
                    out.set("width", mask.width);
                    out.set("height", mask.height);
                    out.set("bits_per_component", mask.bits_per_component);
                    out.set("image_mask", mask.image_mask);
                    out.set("interpolate", mask.interpolate);
                    out.set("stream_decoded", mask.stream_decoded);
                    out.set("color_space", mask.color_space);
                    out.set("filter", mask.filter);
                    auto mask_decode = emscripten::val::array();
                    for (size_t k = 0; k < mask.decode.size(); ++k) mask_decode.set(k, mask.decode[k]);
                    out.set("decode", mask_decode);
                    auto matte = emscripten::val::array();
                    for (size_t k = 0; k < mask.matte.size(); ++k) matte.set(k, mask.matte[k]);
                    out.set("matte", matte);
                    out.set("stream", mask.stream_ptr ? VecToVal(*mask.stream_ptr) : emscripten::val::null());
                    return out;
                };
                img_obj.set("mask_image", mask_to_val(img.mask_image));
                img_obj.set("soft_mask_image", mask_to_val(img.soft_mask_image));
                out.set(idx++, img_obj);
            }
        }
        return out;
    }

    std::string getImagesJson(int i) const {
        checkPage(i);
        const auto ep = ExtractTextPage(doc_, i, false);
        json out = json::array();
        json j = ExtractedPageToJson(ep, i, false, false);
        if (j.contains("blocks")) {
            for (const auto& block : j["blocks"]) {
                if (block.contains("type") && block["type"] == 1) { // 1 = IMAGE
                    out.push_back(block);
                }
            }
        }
        return out.dump();
    }

    emscripten::val getDrawings(int i) const {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
        // PDFium requires init
        static bool pdfium_initialized = false;
        if (!pdfium_initialized) {
            FPDF_InitLibrary();
            pdfium_initialized = true;
        }

        FPDF_DOCUMENT pdfdoc = FPDF_LoadMemDocument64(mem_data_.data(), mem_data_.size(), "");
        if (!pdfdoc) return emscripten::val::array();

        FPDF_PAGE page = FPDF_LoadPage(pdfdoc, i);
        if (!page) { FPDF_CloseDocument(pdfdoc); return emscripten::val::array(); }

        const auto drawings = Winnerz::GetDrawingsFromPdfium(page);
        emscripten::val out = emscripten::val::array();
        size_t idx = 0;
        for (const auto& d : drawings) {
            emscripten::val item = emscripten::val::object();
            item.set("type", d.type);
            item.set("scissor_clip", emscripten::val::array(std::vector<float>{d.scissor_clip.x0, d.scissor_clip.y0, d.scissor_clip.x1, d.scissor_clip.y1}));
            
            if (!d.fill_color.components.empty()) {
                emscripten::val fc = emscripten::val::object();
                fc.set("components", emscripten::val::array(d.fill_color.components));
                fc.set("alpha", d.fill_color.alpha);
                item.set("fill_color", fc);
            }
            if (!d.stroke_color.components.empty()) {
                emscripten::val sc = emscripten::val::object();
                sc.set("components", emscripten::val::array(d.stroke_color.components));
                sc.set("alpha", d.stroke_color.alpha);
                item.set("stroke_color", sc);
            }
            item.set("ctm", emscripten::val::array(std::vector<float>{d.ctm.a, d.ctm.b, d.ctm.c, d.ctm.d, d.ctm.e, d.ctm.f}));
            
            emscripten::val path_list = emscripten::val::array();
            size_t path_idx = 0;
            for (const auto& el : d.path.elements) {
                emscripten::val path_el = emscripten::val::object();
                path_el.set("cmd", (int)el.cmd);
                
                int num_pts = 0;
                if (el.cmd == Winnerz::WzPathCmd::MoveTo || el.cmd == Winnerz::WzPathCmd::LineTo) num_pts = 1;
                else if (el.cmd == Winnerz::WzPathCmd::QuadTo) num_pts = 2;
                else if (el.cmd == Winnerz::WzPathCmd::CurveTo) num_pts = 3;
                
                emscripten::val pts = emscripten::val::array();
                for (int k = 0; k < num_pts; ++k) {
                    pts.set(k, emscripten::val::array(std::vector<float>{el.pts[k].x, el.pts[k].y}));
                }
                path_el.set("pts", pts);
                path_list.set(path_idx++, path_el);
            }
            item.set("path", path_list);

            if (d.type == "stroke") {
                emscripten::val stroke_dict = emscripten::val::object();
                stroke_dict.set("line_width", d.stroke.line_width);
                stroke_dict.set("start_cap", (int)d.stroke.start_cap);
                stroke_dict.set("dash_cap", (int)d.stroke.dash_cap);
                stroke_dict.set("end_cap", (int)d.stroke.end_cap);
                stroke_dict.set("line_join", (int)d.stroke.line_join);
                stroke_dict.set("miter_limit", d.stroke.miter_limit);
                stroke_dict.set("dash_phase", d.stroke.dash_phase);
                stroke_dict.set("dashes", emscripten::val::array(d.stroke.dashes));
                item.set("stroke", stroke_dict);
            }
            
            out.set(idx++, item);
        }
        FPDF_ClosePage(page);
        FPDF_CloseDocument(pdfdoc);
        return out;
#else
        (void)i;
        return emscripten::val::array();
#endif
    }

    emscripten::val renderPage(int page_index, float scale, emscripten::val clip_val, emscripten::val opts = emscripten::val::undefined()) {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
        if (scale <= 0.0f) throw std::runtime_error("scale must be > 0");
        std::array<float, 4> clip = {0, 0, 0, 0};
        const std::array<float, 4>* clip_ptr = nullptr;
        if (!clip_val.isUndefined() && !clip_val.isNull()) {
            auto vec = emscripten::vecFromJSArray<float>(clip_val);
            if(vec.size() >= 4) { clip = {vec[0], vec[1], vec[2], vec[3]}; clip_ptr = &clip; }
        }

        bool hide_text = false;
        if (!opts.isUndefined() && !opts.isNull()) {
            if (opts.typeOf().as<std::string>() == "boolean") {
                hide_text = opts.as<bool>();
            } else if (opts.typeOf().as<std::string>() == "object" && opts.hasOwnProperty("hide_text")) {
                hide_text = opts["hide_text"].as<bool>();
            }
        }

        winnerz::PreviewImage preview;
        std::string error_message;
        if (!winnerz::RenderPdfPagePreview(path_, mem_data_, page_index, scale, clip_ptr, preview, &error_message, hide_text)) {
            throw std::runtime_error("renderPage failed: " + error_message);
        }
        
        emscripten::val out = emscripten::val::object();
        out.set("width", preview.width);
        out.set("height", preview.height);
        out.set("channels", preview.channels);
        out.set("stride", preview.stride);
        out.set("samples", VecToVal(preview.rgba));
        return out;
#else
        (void)page_index; (void)scale; (void)clip_val; (void)opts;
        throw std::runtime_error("renderPage requires PDFium");
#endif
    }

    // ÄÆ N LUá»’NG
    emscripten::val redactPagesBytes(const std::string& page_rects_json) const {
        json j;
        try { j = json::parse(page_rects_json); }
        catch(const std::exception& e) { throw std::runtime_error(std::string("JSON parse error: ") + e.what()); }

        std::map<int, std::vector<uint8_t>> pages_streams;
        std::map<int, std::vector<uint8_t>> updated_xobjects;

        for (auto& [key, rects_arr] : j.items()) {
            int page_index = std::stoi(key);
            
            std::vector<winnerz::WinRedactZone_TopDown> zones;
            for (const auto& r : rects_arr) {
                winnerz::WinRedactZone_TopDown z;
                z.rect = {r[0].get<float>(), r[1].get<float>(), r[2].get<float>(), r[3].get<float>()};
                zones.push_back(z);
            }

            wz_matrix ctm = ComputePageCTM(doc_->get_page_geometry(page_index));
            float ctm_arr[6] = {ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f};
            std::map<int, std::vector<uint8_t>> page_updated_xobjects;
            const auto filtered = winnerz::WinnerZ_RedactPage(*doc_, page_index, zones, page_updated_xobjects, ctm_arr);

            pages_streams[page_index] = filtered;
            for (const auto& kv : page_updated_xobjects) updated_xobjects[kv.first] = kv.second;
        }

        auto out_bytes = doc_->save_multiple_pages_content_incremental_to_bytes(pages_streams, updated_xobjects);
        if (out_bytes.empty()) throw std::runtime_error("Redaction failed");
        return VecToVal(out_bytes);
    }

    emscripten::val redactRects(int page_index, const std::string& rects_json) const {
        checkPage(page_index);
        json j;
        try { j = json::parse(rects_json); }
        catch(const std::exception& e) { throw std::runtime_error(std::string("JSON parse error: ") + e.what()); }

        std::vector<winnerz::WinRedactZone_TopDown> zones;
        for (const auto& r : j) {
            winnerz::WinRedactZone_TopDown z;
            z.rect = {r[0].get<float>(), r[1].get<float>(), r[2].get<float>(), r[3].get<float>()};
            zones.push_back(z);
        }

        wz_matrix ctm = ComputePageCTM(doc_->get_page_geometry(page_index));
        float ctm_arr[6] = {ctm.a, ctm.b, ctm.c, ctm.d, ctm.e, ctm.f};
        std::map<int, std::vector<uint8_t>> updated_xobjects;
        const auto filtered = winnerz::WinnerZ_RedactPage(*doc_, page_index, zones, updated_xobjects, ctm_arr);
        
        std::map<int, std::vector<uint8_t>> pages_streams;
        pages_streams[page_index] = filtered;
        auto out_bytes = doc_->save_multiple_pages_content_incremental_to_bytes(pages_streams, updated_xobjects);
        return VecToVal(out_bytes);
    }

    emscripten::val insertTextToPagesJson(const std::string& json_str, const std::string& fonts_dir) const {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
        std::map<int, std::vector<Winnerz::WinInsertTextTask>> pages_tasks;
        try {
            json j = json::parse(json_str);
            for (auto& item : j.items()) {
                int page_index = std::stoi(item.key());
                std::vector<Winnerz::WinInsertTextTask> tasks;
                for (auto& task_item : item.value()) {
                    Winnerz::WinInsertTextTask task;
                    task.text = task_item.value("text", "");
                    auto rect = task_item["rect"];
                    task.x0 = rect[0].get<double>(); task.y0 = rect[1].get<double>();
                    task.x1 = rect[2].get<double>(); task.y1 = rect[3].get<double>();
                    task.font_size = task_item.value("size", 12.0);
                    auto color = task_item["color"];
                    task.r = color[0].get<int>(); task.g = color[1].get<int>(); task.b = color[2].get<int>();
                    task.bold = task_item.value("bold", false);
                    task.italic = task_item.value("italic", false);
                    task.multiline = task_item.value("multiline", false);
                    task.font_family = task_item.value("font_family", "");
                    tasks.push_back(task);
                }
                pages_tasks[page_index] = tasks;
            }
        } catch (const std::exception& e) { throw std::runtime_error(std::string("JSON parse error: ") + e.what()); }

        std::vector<uint8_t> merged_bytes = Winnerz::InsertTextToMultiplePages(doc_.get(), pages_tasks, fonts_dir, nullptr, 0);
        if (merged_bytes.empty()) return VecToVal(mem_data_); // Fallback to original
        return VecToVal(merged_bytes);
#else
        (void)json_str; (void)fonts_dir;
        throw std::runtime_error("insertTextToPagesJson requires PDFium");
#endif
    }

    emscripten::val insertTextToPagesFitSpacingJson(const std::string& json_str, const std::string& fonts_dir) const {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
        // Same logic as above, just calling InsertTextToMultiplePagesFitSpacing
        std::map<int, std::vector<Winnerz::WinInsertTextTask>> pages_tasks;
        try {
            json j = json::parse(json_str);
            for (auto& item : j.items()) {
                int page_index = std::stoi(item.key());
                std::vector<Winnerz::WinInsertTextTask> tasks;
                for (auto& task_item : item.value()) {
                    Winnerz::WinInsertTextTask task;
                    task.text = task_item.value("text", "");
                    auto rect = task_item["rect"];
                    task.x0 = rect[0].get<double>(); task.y0 = rect[1].get<double>();
                    task.x1 = rect[2].get<double>(); task.y1 = rect[3].get<double>();
                    task.font_size = task_item.value("size", 12.0);
                    auto color = task_item["color"];
                    task.r = color[0].get<int>(); task.g = color[1].get<int>(); task.b = color[2].get<int>();
                    task.bold = task_item.value("bold", false);
                    task.italic = task_item.value("italic", false);
                    task.multiline = task_item.value("multiline", false);
                    task.font_family = task_item.value("font_family", "");
                    tasks.push_back(task);
                }
                pages_tasks[page_index] = tasks;
            }
        } catch (const std::exception& e) { throw std::runtime_error(std::string("JSON parse error: ") + e.what()); }

        std::vector<uint8_t> merged_bytes = Winnerz::InsertTextToMultiplePagesFitSpacing(doc_.get(), pages_tasks, fonts_dir, nullptr, 0);
        if (merged_bytes.empty()) return VecToVal(mem_data_);
        return VecToVal(merged_bytes);
#else
        (void)json_str; (void)fonts_dir;
        throw std::runtime_error("insertTextToPagesFitSpacingJson requires PDFium");
#endif
    }


    emscripten::val insertRectsToPagesJson(const std::string& json_str) const {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
        std::map<int, std::vector<Winnerz::WinInsertRectTask>> pages_tasks;
        try {
            json j = json::parse(json_str);
            for (auto& item : j.items()) {
                int page_index = std::stoi(item.key());
                std::vector<Winnerz::WinInsertRectTask> tasks;
                for (auto& task_item : item.value()) {
                    Winnerz::WinInsertRectTask task;
                    auto rect = task_item["rect"];
                    float pad = task_item.value("pad", 2.0f);
                    task.x0 = rect[0].get<float>() - pad; task.y0 = rect[1].get<float>() - pad;
                    task.x1 = rect[2].get<float>() + pad; task.y1 = rect[3].get<float>() + pad;
                    auto color = task_item["color"];
                    task.r = color[0].get<int>(); task.g = color[1].get<int>(); task.b = color[2].get<int>();
                    tasks.push_back(task);
                }
                pages_tasks[page_index] = tasks;
            }
        } catch (const std::exception& e) { throw std::runtime_error(std::string("JSON parse error: ") + e.what()); }

        std::vector<uint8_t> merged_bytes = Winnerz::InsertRectsToMultiplePages(doc_.get(), pages_tasks, nullptr, 0);
        if (merged_bytes.empty()) return emscripten::val::null();
        return VecToVal(merged_bytes);
#else
        (void)json_str;
        throw std::runtime_error("insertRectsToPagesJson requires PDFium");
#endif
    }

    emscripten::val extractFont(int font_obj_id) const {
        if (!doc_) return emscripten::val::null();
        std::vector<uint8_t> font_data = doc_->get_embedded_font_stream(font_obj_id);
        if (font_data.empty()) return emscripten::val::null();
        return VecToVal(font_data);
    }

private:
    void checkPage(int i) const {
        if (i < 0 || i >= doc_->count_pages()) throw std::runtime_error("page_index out of range");
    }
};

float MeasureTextWidthWasm(const std::string& text, const std::string& font_path, float font_size, bool is_bold, bool is_italic) {
    return Winnerz::MeasureTextWidth(text, font_path, font_size, is_bold, is_italic);
}

} // namespace


#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
class WasmPdfiumEditorDoc {
public:
    FPDF_DOCUMENT doc = nullptr;
    std::string mem_data_str;
    std::vector<uint8_t> mem_data;

    static void InitPdfium() {
        static std::once_flag pdfium_init_once;
        std::call_once(pdfium_init_once, []() {
            FPDF_InitLibrary();
        });
    }

    WasmPdfiumEditorDoc() {
        InitPdfium();
        doc = FPDF_CreateNewDocument();
    }

    WasmPdfiumEditorDoc(const emscripten::val& b) {
        InitPdfium();
        mem_data = ValToVec(b);
        mem_data_str = std::string(mem_data.begin(), mem_data.end());
        doc = FPDF_LoadMemDocument64(mem_data_str.data(), mem_data_str.size(), "");
        if (!doc) {
            throw std::runtime_error("FPDF_LoadMemDocument64 failed");
        }
    }

    ~WasmPdfiumEditorDoc() {
        close();
    }

    void close() {
        if (doc) {
            FPDF_CloseDocument(doc);
            doc = nullptr;
        }
        mem_data_str.clear();
        mem_data.clear();
    }

    void import_pages(WasmPdfiumEditorDoc& src, const std::string& page_range) {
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

    emscripten::val save(bool incremental = false) {
        try {
            if (!doc) throw std::runtime_error("Invalid document");
            BufferWriter bw;
            int flags = incremental ? FPDF_INCREMENTAL : FPDF_NO_INCREMENTAL;
            if (!FPDF_SaveAsCopy(doc, &bw, flags)) {
                throw std::runtime_error("FPDF_SaveAsCopy failed");
            }
            return VecToVal(bw.buffer);
        } catch (const std::exception& e) {
            std::cerr << "C++ Exception in PdfiumEditorDoc::save: " << e.what() << "\n";
            return emscripten::val::null();
        } catch (...) {
            std::cerr << "Unknown C++ Exception in PdfiumEditorDoc::save\n";
            return emscripten::val::null();
        }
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

    void insert_image_rgba(int page_index, int width, int height, const emscripten::val& rgba_val, emscripten::val rect_val) {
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
        
        std::vector<uint8_t> rgba = ValToVec(rgba_val);
        if (rgba.size() < (size_t)(width * height * 4)) {
            FPDFBitmap_Destroy(bitmap);
            FPDFPageObj_Destroy(img_obj);
            FPDF_ClosePage(page);
            throw std::runtime_error("RGBA buffer too small");
        }

        uint8_t* dest = static_cast<uint8_t*>(FPDFBitmap_GetBuffer(bitmap));
        int stride = FPDFBitmap_GetStride(bitmap);
        const uint8_t* src = rgba.data();
        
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

        float x0 = rect_val[0].as<float>();
        float y0 = rect_val[1].as<float>();
        float x1 = rect_val[2].as<float>();
        float y1 = rect_val[3].as<float>();

        float w = x1 - x0;
        float h = y1 - y0;
        
        FPDFPageObj_Transform(img_obj, w, 0, 0, h, x0, y0);
        FPDFPage_InsertObject(page, img_obj);
        FPDFPage_GenerateContent(page);
        FPDF_ClosePage(page);
    }

};
#endif


EMSCRIPTEN_BINDINGS(winnerz) {
    function("measureTextWidth", &MeasureTextWidthWasm);

    
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
    class_<WasmPdfiumEditorDoc>("PdfiumEditorDoc")
        .constructor<>()
        .constructor<emscripten::val>()
        .function("close", &WasmPdfiumEditorDoc::close)
        .function("import_pages", &WasmPdfiumEditorDoc::import_pages)
        .function("save", &WasmPdfiumEditorDoc::save)
        .function("clean_contents", &WasmPdfiumEditorDoc::clean_contents)
        .function("insert_image_rgba", &WasmPdfiumEditorDoc::insert_image_rgba);
#endif

    class_<WasmDocument>("Document")
        .constructor<emscripten::val>()
        .function("pageCount", &WasmDocument::pageCount)
        .function("isEncrypted", &WasmDocument::isEncrypted)
        .function("hasStructureTree", &WasmDocument::hasStructureTree)
        .function("clearPageCache", &WasmDocument::clearPageCache)
        .function("pageRect", &WasmDocument::pageRect)
        .function("getTextPlain", &WasmDocument::getTextPlain)
        .function("getDict", &WasmDocument::getDict)
        .function("getRawDict", &WasmDocument::getRawDict)
        .function("getTextTrace", &WasmDocument::getTextTrace)
        .function("getPageScene", &WasmDocument::getPageScene)
        .function("getPageSceneForAppearance", &WasmDocument::getPageSceneForAppearance)
        .function("getPageGeometry", &WasmDocument::getPageGeometry)
        .function("getBlocks", &WasmDocument::getBlocks)
        .function("extractText", &WasmDocument::extractText)
        .function("getAllText", &WasmDocument::getAllText)
        .function("getJson", &WasmDocument::getJson)
        .function("getAllDictsJson", &WasmDocument::getAllDictsJson)
        .function("getPageFontBasenames", &WasmDocument::getPageFontBasenames)
        .function("getFonts", &WasmDocument::getFonts)
        .function("getGlyphMetricsJson", &WasmDocument::getGlyphMetricsJson)
        .function("getType3CharprocsJson", &WasmDocument::getType3CharprocsJson)
        .function("getImages", &WasmDocument::getImages)
        .function("getImagesJson", &WasmDocument::getImagesJson)
        .function("getDrawings", &WasmDocument::getDrawings)
        .function("renderPage", &WasmDocument::renderPage)
        .function("redactPagesBytes", &WasmDocument::redactPagesBytes)
        .function("redactRects", &WasmDocument::redactRects)
        .function("insertTextToPagesJson", &WasmDocument::insertTextToPagesJson)
        .function("insertTextToPagesFitSpacingJson", &WasmDocument::insertTextToPagesFitSpacingJson)
        .function("insertRectsToPagesJson", &WasmDocument::insertRectsToPagesJson)
        .function("extractFont", &WasmDocument::extractFont);
}

#endif // __EMSCRIPTEN__
