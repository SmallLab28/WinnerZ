#include "extractor_logic.hpp"
#include "pdf_engine.hpp"
#include "ucdn.hpp"
#include "bidi_imp.hpp"
#include <algorithm>
#include <cmath>
#include <utility>
#include <cstdlib>
#include <climits>
#include <limits>
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define WINNERZ_IMAGE_SSE2 1
#endif

namespace WinExtract {

constexpr float PARAGRAPH_DIST = 1.5f;
constexpr float SPACE_DIST = 0.15f;
constexpr float SPACE_MAX_DIST = 0.8f;
constexpr float BASE_MAX_DIST = 0.8f;
constexpr float FAKE_BOLD_MAX_DIST = 0.1f;

struct InternalMatrix { float a, b, c, d, e, f; };

static Vec2 transform_vec(Vec2 v, const InternalMatrix& m) {
    return {v.x * m.a + v.y * m.c, v.x * m.b + v.y * m.d};
}

static Vec2 normalize_vec(Vec2 v) {
    float len = std::sqrt(v.x * v.x + v.y * v.y);
    if (len > 0) return {v.x / len, v.y / len};
    return {0, 0};
}

static float vec_dot(Vec2 a, Vec2 b) {
    return a.x * b.x + a.y * b.y;
}

static float matrix_expansion(const InternalMatrix& m) {
    return std::sqrt(std::abs(m.a * m.d - m.b * m.c));
}

static bool may_add_space(int lastchar) {
    return (lastchar != ' ' && (lastchar < 0x700 || (lastchar >= 0x2000 && lastchar <= 0x20CF)));
}

static bool is_unicode_hyphen(int c) {
    return (c == '-'    || c == 0xAD   || c == 0x2010 || c == 0x2011 || 
            c == 0x2012 || c == 0x2013 || c == 0x2014 || c == 0x2015 || 
            c == 0x2212 || c == 0xFE63 || c == 0xFF0D);
}

static bool plausible_bullet(int c) {
    switch (c) {
        case '*': case 0x00B7: case 0x2022: case 0x2023: case 0x2043:
        case 0x204C: case 0x204D: case 0x2219: case 0x25C9: case 0x25CB:
        case 0x25CF: case 0x25D8: case 0x25E6: case 0x2619: case 0x261A:
        case 0x261B: case 0x261C: case 0x261D: case 0x261E: case 0x261F:
        case 0x2765: case 0x2767: case 0x29BE: case 0x29BF: case 0x2660:
        case 0x2661: case 0x2662: case 0x2663: case 0x2664: case 0x2665:
        case 0x2666: case 0x2667: case 0x1F446: case 0x1F447: case 0x1F448:
        case 0x1F449: case 0x1F597: case 0x1F598: case 0x1F599: case 0x1F59A:
        case 0x1F59B: case 0x1F59C: case 0x1F59D: case 0x1F59E: case 0x1F59F:
        case 0x1F5A0: case 0x1F5A1: case 0x1F5A2: case 0x1F5A3: case 0x1FBC1:
        case 0x1FBC2: case 0x1FBC3: case 0xFFFD:
            return true;
        default:
            return false;
    }
}

static bool is_mark_non_spacing(int c) {
    // ASCII has no non-spacing marks.
    return c >= 0x80 && ucdn_get_general_category(c) == UCDN_GENERAL_CATEGORY_MN;
}

static void merge_rect(Rect& dst, const Rect& src, bool& has_value) {
    if (!has_value) { dst = src; has_value = true; return; }
    dst.x0 = std::min(dst.x0, src.x0);
    dst.y0 = std::min(dst.y0, src.y0);
    dst.x1 = std::max(dst.x1, src.x1);
    dst.y1 = std::max(dst.y1, src.y1);
}

static void copy_extended_scene_state(WinPageSceneItem& item, const WinSceneGraphicsState& state) {
    item.rendering_intent = state.rendering_intent;
    item.flatness_tolerance = state.flatness_tolerance;
    item.blend_mode_raw = state.blend_mode_raw;
    item.soft_mask_dictionary = state.soft_mask_dictionary;
    item.soft_mask_transfer_obj_id = state.soft_mask_transfer_obj_id;
    item.soft_mask_background = state.soft_mask_background;
    item.overprint_fill = state.overprint_fill;
    item.overprint_stroke = state.overprint_stroke;
    item.overprint_mode = state.overprint_mode;
    item.has_overprint_fill = state.has_overprint_fill;
    item.has_overprint_stroke = state.has_overprint_stroke;
    item.has_overprint_mode = state.has_overprint_mode;
    item.transparency_group_obj_id = state.transparency_group_obj_id;
    item.transparency_group_color_space = state.transparency_group_color_space;
    item.transparency_group_dictionary = state.transparency_group_dictionary;
    item.transparency_group_isolated = state.transparency_group_isolated;
    item.transparency_group_knockout = state.transparency_group_knockout;
    item.has_transparency_group = state.has_transparency_group;
}

WinTextExtractor::WinTextExtractor() {
    cur_block = nullptr; cur_line = nullptr;
    last_line = nullptr;
    last_char = ' '; last_bidi = 0; 
    pen = {0, 0}; lag_pen = {0, 0}; start = {0, 0};
    new_obj = true; maybe_bullet = false;
    // first no-glyph char (if any) is not spuriously treated as a swallowed dup.
    last_was_fake_bold = true;
}

void WinTextExtractor::begin_page(float width, float height) {
    page.mediabox = {0, 0, width, height};
    page.blocks.clear();
    page.scene.clear();
    page.scene_invocations.clear();
    page.scene_operator_diagnostics.clear();
    text_trace_glyphs.clear();
    fake_bold_index_.clear();
    fake_bold_locations_.clear();
    fake_bold_index_dirty_ = false;
    next_paint_order = 0;
    next_scene_invocation_id = 0;
    scene_invocation_stack.clear();
    current_source_content_obj_id = -1;
    active_text_trace_index_ = -1;
    cur_block = nullptr; cur_line = nullptr;
    last_line = nullptr;
    last_char = ' '; last_bidi = 0;
    pen = {0, 0}; lag_pen = {0, 0}; start = {0,0};
    new_obj = true; maybe_bullet = false;
    last_was_fake_bold = true;
}

void WinTextExtractor::hint_new_text_obj() {
    new_obj = true;
}

int WinTextExtractor::add_text_trace_glyph(WinTextTraceGlyph recorded) {
    if (!collect_text_trace) return -1;
    recorded.paint_order = next_paint_order++;
    recorded.source_content_obj_id = current_source_content_obj_id;
    const int trace_index = static_cast<int>(text_trace_glyphs.size());
    text_trace_glyphs.push_back(std::move(recorded));
    if (!collect_scene) return trace_index;

    WinPageSceneItem item;
    item.type = WinSceneItemType::TEXT_GLYPH;
    item.paint_order = text_trace_glyphs.back().paint_order;
    item.scene_item_id = item.paint_order;
    item.parent_invocation_id = scene_invocation_stack.empty() ? -1 : scene_invocation_stack.back();
    item.source_content_obj_id = current_source_content_obj_id;
    item.text_trace_index = trace_index;
    item.transform = text_trace_glyphs.back().glyph_matrix;
    item.has_transform = true;
    item.has_clip_box = text_trace_glyphs.back().has_clip_box;
    item.clip_box = text_trace_glyphs.back().clip_box;
    item.clip_paths = text_trace_glyphs.back().clip_paths;
    item.marked_content_tags = text_trace_glyphs.back().marked_content_tags;
    item.marked_content_id = text_trace_glyphs.back().marked_content_id;
    item.optional_content_name = text_trace_glyphs.back().optional_content_name;
    item.optional_content_obj_id = text_trace_glyphs.back().optional_content_obj_id;
    item.optional_content_dictionary = text_trace_glyphs.back().optional_content_dictionary;
    item.fill_alpha = text_trace_glyphs.back().fill_alpha;
    item.stroke_alpha = text_trace_glyphs.back().stroke_alpha;
    item.rendering_intent = text_trace_glyphs.back().rendering_intent;
    item.flatness_tolerance = text_trace_glyphs.back().flatness_tolerance;
    item.fill_color_space = text_trace_glyphs.back().fill_color_space;
    item.fill_color_components = text_trace_glyphs.back().fill_color_components;
    item.stroke_color_space = text_trace_glyphs.back().stroke_color_space;
    item.stroke_color_components = text_trace_glyphs.back().stroke_color_components;
    item.alpha_is_shape = text_trace_glyphs.back().alpha_is_shape;
    item.text_knockout = text_trace_glyphs.back().text_knockout;
    item.blend_mode = text_trace_glyphs.back().blend_mode;
    item.soft_mask_mode = text_trace_glyphs.back().soft_mask_mode;
    item.blend_mode_raw = text_trace_glyphs.back().blend_mode_raw;
    item.soft_mask_obj_id = text_trace_glyphs.back().soft_mask_obj_id;
    item.soft_mask_dictionary = text_trace_glyphs.back().soft_mask_dictionary;
    item.soft_mask_transfer_obj_id = text_trace_glyphs.back().soft_mask_transfer_obj_id;
    item.soft_mask_background = text_trace_glyphs.back().soft_mask_background;
    item.overprint_fill = text_trace_glyphs.back().overprint_fill;
    item.overprint_stroke = text_trace_glyphs.back().overprint_stroke;
    item.overprint_mode = text_trace_glyphs.back().overprint_mode;
    item.transparency_group_obj_id = text_trace_glyphs.back().transparency_group_obj_id;
    item.transparency_group_color_space = text_trace_glyphs.back().transparency_group_color_space;
    item.transparency_group_dictionary = text_trace_glyphs.back().transparency_group_dictionary;
    item.transparency_group_isolated = text_trace_glyphs.back().transparency_group_isolated;
    item.transparency_group_knockout = text_trace_glyphs.back().transparency_group_knockout;
    item.has_transparency_group = text_trace_glyphs.back().has_transparency_group;
    item.actual_text = text_trace_glyphs.back().actual_text;
    item.text_trace_index = trace_index;
    page.scene.push_back(std::move(item));
    return trace_index;
}

void WinTextExtractor::add_scene_operator_diagnostic(const std::string& code,
                                                      const std::string& operator_name,
                                                      const std::string& message,
                                                      uint64_t stream_offset,
                                                      const std::string& resource_name) {
    if (!collect_scene) return;
    WinSceneOperatorDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.operator_name = operator_name;
    diagnostic.message = message;
    diagnostic.resource_name = resource_name;
    diagnostic.source_content_obj_id = current_source_content_obj_id;
    diagnostic.scene_invocation_id = scene_invocation_stack.empty() ? -1 : scene_invocation_stack.back();
    diagnostic.stream_offset = stream_offset;
    page.scene_operator_diagnostics.push_back(std::move(diagnostic));
}

int WinTextExtractor::begin_scene_invocation(const std::string& kind,
                                             const std::string& resource_name,
                                             int resource_obj_id,
                                             int source_content_obj_id,
                                             const float transform[6]) {
    if (!collect_scene) return -1;
    WinSceneInvocation invocation;
    invocation.id = next_scene_invocation_id++;
    invocation.parent_id = scene_invocation_stack.empty() ? -1 : scene_invocation_stack.back();
    invocation.resource_obj_id = resource_obj_id;
    invocation.source_content_obj_id = source_content_obj_id;
    invocation.kind = kind;
    invocation.resource_name = resource_name;
    invocation.first_paint_order = next_paint_order;
    if (transform != nullptr) {
        for (int i = 0; i < 6; ++i) invocation.transform[static_cast<size_t>(i)] = transform[i];
    }
    const int id = invocation.id;
    page.scene_invocations.push_back(std::move(invocation));
    scene_invocation_stack.push_back(id);
    return id;
}

void WinTextExtractor::end_scene_invocation(int invocation_id) {
    if (scene_invocation_stack.empty() || scene_invocation_stack.back() != invocation_id) return;
    scene_invocation_stack.pop_back();
    for (auto it = page.scene_invocations.rbegin(); it != page.scene_invocations.rend(); ++it) {
        if (it->id != invocation_id) continue;
        it->last_paint_order = next_paint_order - 1;
        it->item_count = (std::max)(0, next_paint_order - it->first_paint_order);
        return;
    }
}

void WinTextExtractor::stamp_scene_item(WinPageSceneItem& item) {
    item.paint_order = next_paint_order++;
    item.scene_item_id = item.paint_order;
    item.parent_invocation_id = scene_invocation_stack.empty() ? -1 : scene_invocation_stack.back();
}

void WinTextExtractor::add_scene_image(const std::string& resource_name,
                                       const WinImageXObject& image,
                                       const Rect& bbox,
                                       const float transform[6],
                                       bool has_clip_box,
                                       const Rect& clip_box,
                                       const std::vector<WinSceneClipPath>& clip_paths,
                                       const WinSceneGraphicsState& graphics_state) {
    if (!collect_scene) return;
    WinPageSceneItem item;
    item.type = WinSceneItemType::IMAGE;
    stamp_scene_item(item);
    item.source_content_obj_id = current_source_content_obj_id;
    item.text_trace_index = active_text_trace_index_;
    item.bbox = bbox;
    item.has_bbox = true;
    for (int i = 0; i < 6; ++i) item.transform[static_cast<size_t>(i)] = transform[i];
    item.has_transform = true;
    item.has_clip_box = has_clip_box;
    item.clip_box = clip_box;
    item.clip_paths = clip_paths;
    item.marked_content_tags = graphics_state.marked_content_tags;
    item.marked_content_id = graphics_state.marked_content_id;
    item.optional_content_name = graphics_state.optional_content_name;
    item.optional_content_obj_id = graphics_state.optional_content_obj_id;
    item.optional_content_dictionary = graphics_state.optional_content_dictionary;
    item.resource_name = resource_name;
    item.resource_obj_id = image.obj_id;
    item.resource_smask_obj_id = image.smask_obj_id;
    item.resource_mask_obj_id = image.mask_obj_id;
    item.image_mask = image.image_mask;
    item.image_interpolate = image.interpolate;
    item.image_smask_in_data = image.smask_in_data;
    item.image_mask_color_key = image.mask_color_key;
    item.image_width = image.width;
    item.image_height = image.height;
    item.bits_per_component = image.bits_per_component;
    item.color_space = image.color_space;
    item.filter = image.filter;
    item.image_decode = image.decode;
    item.image_indexed_palette = image.indexed_palette;
    item.fill_alpha = graphics_state.fill_alpha;
    item.stroke_alpha = graphics_state.stroke_alpha;
    item.alpha_is_shape = graphics_state.alpha_is_shape;
    item.text_knockout = graphics_state.text_knockout;
    item.blend_mode = graphics_state.blend_mode;
    item.soft_mask_mode = graphics_state.soft_mask_mode;
    item.soft_mask_obj_id = graphics_state.soft_mask_obj_id;
    copy_extended_scene_state(item, graphics_state);
    item.line_cap = graphics_state.line_cap;
    item.line_join = graphics_state.line_join;
    item.miter_limit = graphics_state.miter_limit;
    item.dash_phase = graphics_state.dash_phase;
    item.dashes = graphics_state.dashes;
    page.scene.push_back(std::move(item));
}

void WinTextExtractor::add_scene_inline_image(const Rect& bbox, const float transform[6],
                                               bool has_clip_box, const Rect& clip_box,
                                               const std::vector<WinSceneClipPath>& clip_paths,
                                               const WinSceneGraphicsState& graphics_state,
                                               const std::string& raw_dictionary,
                                               std::vector<uint8_t> encoded_data,
                                               int width, int height, int bits_per_component,
                                               const std::string& color_space, const std::string& filter) {
    if (!collect_scene) return;
    WinPageSceneItem item;
    item.type = WinSceneItemType::INLINE_IMAGE;
    stamp_scene_item(item);
    item.source_content_obj_id = current_source_content_obj_id;
    item.text_trace_index = active_text_trace_index_;
    item.bbox = bbox;
    item.has_bbox = true;
    for (int i = 0; i < 6; ++i) item.transform[static_cast<size_t>(i)] = transform[i];
    item.has_transform = true;
    item.has_clip_box = has_clip_box;
    item.clip_box = clip_box;
    item.clip_paths = clip_paths;
    item.marked_content_tags = graphics_state.marked_content_tags;
    item.marked_content_id = graphics_state.marked_content_id;
    item.optional_content_name = graphics_state.optional_content_name;
    item.optional_content_obj_id = graphics_state.optional_content_obj_id;
    item.optional_content_dictionary = graphics_state.optional_content_dictionary;
    item.fill_alpha = graphics_state.fill_alpha;
    item.stroke_alpha = graphics_state.stroke_alpha;
    item.alpha_is_shape = graphics_state.alpha_is_shape;
    item.text_knockout = graphics_state.text_knockout;
    item.blend_mode = graphics_state.blend_mode;
    item.soft_mask_mode = graphics_state.soft_mask_mode;
    item.soft_mask_obj_id = graphics_state.soft_mask_obj_id;
    copy_extended_scene_state(item, graphics_state);
    item.resource_kind = "inline_image";
    item.raw_dictionary = raw_dictionary;
    item.encoded_data = std::move(encoded_data);
    item.image_width = width;
    item.image_height = height;
    item.bits_per_component = bits_per_component;
    item.color_space = color_space;
    item.filter = filter;
    page.scene.push_back(std::move(item));
}

void WinTextExtractor::add_scene_resource(const std::string& kind, const std::string& resource_name,
                                           int resource_obj_id, const Rect& bbox, const float transform[6],
                                           bool has_clip_box, const Rect& clip_box,
                                           const std::vector<WinSceneClipPath>& clip_paths,
                                           const WinSceneGraphicsState& graphics_state,
                                           const std::string& raw_dictionary,
                                           std::vector<uint8_t> encoded_data) {
    if (!collect_scene) return;
    WinPageSceneItem item;
    item.type = kind == "shading" ? WinSceneItemType::SHADING :
                kind == "pattern" ? WinSceneItemType::PATTERN : WinSceneItemType::ANNOTATION;
    stamp_scene_item(item);
    item.source_content_obj_id = current_source_content_obj_id;
    item.text_trace_index = active_text_trace_index_;
    item.bbox = bbox;
    item.has_bbox = true;
    for (int i = 0; i < 6; ++i) item.transform[static_cast<size_t>(i)] = transform[i];
    item.has_transform = true;
    item.has_clip_box = has_clip_box;
    item.clip_box = clip_box;
    item.clip_paths = clip_paths;
    item.marked_content_tags = graphics_state.marked_content_tags;
    item.marked_content_id = graphics_state.marked_content_id;
    item.optional_content_name = graphics_state.optional_content_name;
    item.optional_content_obj_id = graphics_state.optional_content_obj_id;
    item.optional_content_dictionary = graphics_state.optional_content_dictionary;
    item.fill_alpha = graphics_state.fill_alpha;
    item.stroke_alpha = graphics_state.stroke_alpha;
    item.alpha_is_shape = graphics_state.alpha_is_shape;
    item.text_knockout = graphics_state.text_knockout;
    item.blend_mode = graphics_state.blend_mode;
    item.soft_mask_mode = graphics_state.soft_mask_mode;
    item.soft_mask_obj_id = graphics_state.soft_mask_obj_id;
    copy_extended_scene_state(item, graphics_state);
    item.resource_kind = kind;
    item.resource_name = resource_name;
    item.resource_obj_id = resource_obj_id;
    item.raw_dictionary = raw_dictionary;
    item.encoded_data = std::move(encoded_data);
    page.scene.push_back(std::move(item));
}

void WinTextExtractor::add_scene_path(const Rect& bbox,
                                      const std::vector<WinScenePathSegment>& path,
                                      const std::string& paint_operator,
                                      bool fill, bool stroke, bool even_odd_fill,
                                      uint32_t fill_color, uint32_t stroke_color,
                                      float line_width, bool has_line_width,
                                      bool has_clip_box, const Rect& clip_box,
                                      const std::vector<WinSceneClipPath>& clip_paths,
                                      const WinSceneGraphicsState& graphics_state,
                                      const float path_source_ctm[6]) {
    if (!collect_scene) return;
    WinPageSceneItem item;
    item.type = WinSceneItemType::VECTOR_PATH;
    stamp_scene_item(item);
    item.source_content_obj_id = current_source_content_obj_id;
    item.text_trace_index = active_text_trace_index_;
    item.bbox = bbox;
    item.has_bbox = true;
    item.has_clip_box = has_clip_box;
    item.clip_box = clip_box;
    item.clip_paths = clip_paths;
    item.path = path;
    item.marked_content_tags = graphics_state.marked_content_tags;
    item.marked_content_id = graphics_state.marked_content_id;
    item.optional_content_name = graphics_state.optional_content_name;
    item.optional_content_obj_id = graphics_state.optional_content_obj_id;
    item.optional_content_dictionary = graphics_state.optional_content_dictionary;
    item.paint_operator = paint_operator;
    item.fill_pattern_name = graphics_state.fill_pattern_name;
    item.fill_pattern_obj_id = graphics_state.fill_pattern_obj_id;
    item.fill_pattern_dictionary = graphics_state.fill_pattern_dictionary;
    item.fill_pattern_stream = graphics_state.fill_pattern_stream;
    item.stroke_pattern_name = graphics_state.stroke_pattern_name;
    item.stroke_pattern_obj_id = graphics_state.stroke_pattern_obj_id;
    item.stroke_pattern_dictionary = graphics_state.stroke_pattern_dictionary;
    item.stroke_pattern_stream = graphics_state.stroke_pattern_stream;
    item.fill = fill;
    item.stroke = stroke;
    item.even_odd_fill = even_odd_fill;
    item.fill_color = fill_color;
    item.stroke_color = stroke_color;
    item.fill_color_space = graphics_state.fill_color_space;
    item.fill_color_components = graphics_state.fill_color_components;
    item.stroke_color_space = graphics_state.stroke_color_space;
    item.stroke_color_components = graphics_state.stroke_color_components;
    item.line_width = line_width;
    item.has_line_width = has_line_width;
    item.line_cap = graphics_state.line_cap;
    item.line_join = graphics_state.line_join;
    item.miter_limit = graphics_state.miter_limit;
    item.dash_phase = graphics_state.dash_phase;
    item.dashes = graphics_state.dashes;
    item.fill_alpha = graphics_state.fill_alpha;
    item.stroke_alpha = graphics_state.stroke_alpha;
    item.alpha_is_shape = graphics_state.alpha_is_shape;
    item.text_knockout = graphics_state.text_knockout;
    item.blend_mode = graphics_state.blend_mode;
    item.soft_mask_mode = graphics_state.soft_mask_mode;
    item.soft_mask_obj_id = graphics_state.soft_mask_obj_id;
    copy_extended_scene_state(item, graphics_state);
    if (path_source_ctm != nullptr) {
        for (int i = 0; i < 6; ++i) item.path_source_ctm[static_cast<size_t>(i)] = path_source_ctm[i];
        item.has_path_source_ctm = true;
    }
    page.scene.push_back(std::move(item));
}

static bool is_within_fake_bold_distance(float a, float b, float size) {
    float d = a - b;
    if (d < 0) d = -d;
    return size > 0 ? (d / size) < FAKE_BOLD_MAX_DIST : d < FAKE_BOLD_MAX_DIST;
}

void WinTextExtractor::index_last_character() {
    if (!cur_block || !cur_line || cur_line->chars.empty()) return;
    if (!collect_styles) {
        fake_bold_index_dirty_ = true;
        return;
    }
    if (fake_bold_index_dirty_) return;
    const WinChar& ch = cur_line->chars.back();
    fake_bold_index_.add(ch.c, ch.origin.x, ch.origin.y);
    fake_bold_locations_.push_back({page.blocks.size() - 1,
        cur_block->lines.size() - 1, cur_line->chars.size() - 1});
}

bool WinTextExtractor::check_for_fake_bold(
    const std::string& font_name, int c, Vec2 p, float size, uint32_t color) {
    if (fake_bold_index_dirty_) {
        fake_bold_index_.clear();
        fake_bold_locations_.clear();
        for (size_t b = 0; b < page.blocks.size(); ++b) {
            const auto& block = page.blocks[b];
            if (block.type != BlockType::TEXT) continue;
            for (size_t l = 0; l < block.lines.size(); ++l) {
                const auto& chars = block.lines[l].chars;
                for (size_t i = 0; i < chars.size(); ++i) {
                    const auto& ch = chars[i];
                    fake_bold_index_.add(ch.c, ch.origin.x, ch.origin.y);
                    fake_bold_locations_.push_back({b, l, i});
                }
            }
        }
        fake_bold_index_dirty_ = false;
    }
    size_t best = std::numeric_limits<size_t>::max();
    const float radius = size > 0 ? size * FAKE_BOLD_MAX_DIST : FAKE_BOLD_MAX_DIST;
    fake_bold_index_.visit_near(c, p.x, p.y, radius, [&](size_t id) {
        if (id >= best) return;
        const auto& loc = fake_bold_locations_[id];
        const WinChar& ch = page.blocks[loc.block].lines[loc.line].chars[loc.character];
        if (ch.c == c && ch.font_name == font_name &&
            is_within_fake_bold_distance(ch.origin.x, p.x, size) &&
            is_within_fake_bold_distance(ch.origin.y, p.y, size)) best = id;
    });
    if (best == std::numeric_limits<size_t>::max()) return false;
    const auto& loc = fake_bold_locations_[best];
    auto& chars = page.blocks[loc.block].lines[loc.line].chars;
    WinChar& ch = chars[loc.character];
    if (c == ' ') {
        const bool prev_bold = loc.character > 0 && chars[loc.character - 1].is_bold;
        const bool next_bold = loc.character + 1 < chars.size() && chars[loc.character + 1].is_bold;
        if (prev_bold || next_bold) ch.is_bold = true;
    } else {
        ch.is_bold = true;
    }
    ch.color = color;
    return true;
}

// Ligature / presentation-form expansion + whitespace normalization, matching
// the pre-processing MuPDF does in fz_add_stext_char() before ever reaching
static bool expand_ligature(int c, int out[3], int& n) {
    switch (c) {
        case 0xFB00: out[0]='f'; out[1]='f'; n=2; return true;
        case 0xFB01: out[0]='f'; out[1]='i'; n=2; return true;
        case 0xFB02: out[0]='f'; out[1]='l'; n=2; return true;
        case 0xFB03: out[0]='f'; out[1]='f'; out[2]='i'; n=3; return true;
        case 0xFB04: out[0]='f'; out[1]='f'; out[2]='l'; n=3; return true;
        case 0xFB05: /* long st */
        case 0xFB06: out[0]='s'; out[1]='t'; n=2; return true;
        default: return false;
    }
}

static int normalize_whitespace(int c) {
    switch (c) {
        case 0x0009: /* tab */
        case 0x0020: /* space */
        case 0x00A0: /* no-break space */
        case 0x1680: /* ogham space mark */
        case 0x180E: /* mongolian vowel separator */
        case 0x2000: case 0x2001: case 0x2002: case 0x2003: case 0x2004:
        case 0x2005: case 0x2006: case 0x2007: case 0x2008: case 0x2009:
        case 0x200A: /* en/em/etc spaces */
        case 0x202F: /* narrow no-break space */
        case 0x205F: /* medium mathematical space */
        case 0x3000: /* ideographic space */
            return ' ';
        default:
            return c;
    }
}

void WinTextExtractor::add_char(int unicode, float x, float y, float adv, float matrix[6], 
                  const std::string& font_name, float size, uint32_t color, 
                  bool bold, bool italic, bool serif, bool mono, int wmode, float ascender, float descender, 
                  int bidi_level, bool has_real_glyph, int text_trace_index)
{
    if (unicode == -1) return;
    if (unicode == '\r' || unicode == '\n') return;
    int bidi = (bidi_level >= 0) ? bidi_level : 0;
    int main_glyph = has_real_glyph ? 1 : -1;
    int c = unicode;
    if (!preserve_ligatures) {
        int lig[3];
        int n = 0;
        if (expand_ligature(c, lig, n)) {
            add_char_imp(lig[0], main_glyph, adv, matrix, font_name, size, color, bold, italic, serif, mono, wmode, bidi, false, ascender, descender, false, text_trace_index);
            for (int i = 1; i < n; ++i)
                add_char_imp(lig[i], -1, 0, matrix, font_name, size, color, bold, italic, serif, mono, wmode, bidi, false, ascender, descender, false, text_trace_index);
            return;
        }
        // Alphabetic and Arabic presentation forms -> compatibility decompose.
        if ((c >= 0xFB00 && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC)) {
            uint32_t decomp[18];
            int n2 = ucdn_compat_decompose((uint32_t)c, decomp);
            if (n2 > 0) {
                add_char_imp((int)decomp[0], main_glyph, adv, matrix, font_name, size, color, bold, italic, serif, mono, wmode, bidi, false, ascender, descender, false, text_trace_index);
                for (int i = 1; i < n2; ++i)
                    add_char_imp((int)decomp[i], -1, 0, matrix, font_name, size, color, bold, italic, serif, mono, wmode, bidi, false, ascender, descender, false, text_trace_index);
                return;
            }
        }
    }

    if (!preserve_whitespace) {
        c = normalize_whitespace(c);
    }

    add_char_imp(c, main_glyph, adv, matrix, font_name, size, color, bold, italic, serif, mono, wmode, bidi, false, ascender, descender, false, text_trace_index);
}

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "../include/stb/stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(WINNERZ_USE_ZLIB) || defined(__EMSCRIPTEN__)
#include <zlib.h>
static unsigned char* winnerz_png_compress(unsigned char* data, int len, int* out_len, int) {
    if (len < 0) return nullptr;
    uLongf size = compressBound(static_cast<uLong>(len));
    if (size > static_cast<uLongf>(INT_MAX)) return nullptr;
    auto* out = static_cast<unsigned char*>(std::malloc(size));
    if (!out) return nullptr;
    if (compress2(out, &size, data, static_cast<uLong>(len), 1) != Z_OK) {
        std::free(out);
        return nullptr;
    }
    *out_len = static_cast<int>(size);
    return out;
}
#define STBIW_ZLIB_COMPRESS winnerz_png_compress
#endif
#include "../include/stb/stb_image_write.h"

#include "miniz.h"
#include "lcms2.h"
#include "icc_profiles.h"

static void write_png_data_to_vector(void *context, void *data, int size) {
    auto* vec = static_cast<std::vector<uint8_t>*>(context);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    vec->insert(vec->end(), bytes, bytes + size);
}

static void invert_image_bytes(uint8_t* data, size_t size) {
    size_t i = 0;
#if defined(WINNERZ_IMAGE_SSE2)
    const __m128i mask = _mm_set1_epi8(static_cast<char>(0xff));
    for (; size - i >= 16; i += 16) {
        auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(data + i), _mm_xor_si128(v, mask));
    }
#endif
    for (; i < size; ++i) data[i] = static_cast<uint8_t>(255 - data[i]);
}

#if !WINNERZ_USE_LCMS2
static void convert_cmyk_to_rgb_fallback(const uint8_t* source,
                                         uint8_t* destination,
                                         size_t pixel_count,
                                         bool inverted_cmyk) {
    size_t i = 0;
#if defined(WINNERZ_IMAGE_SSE2)
    const __m128i byte_mask = _mm_set1_epi32(0xff);
    const __m128 scale = _mm_set1_ps(255.0f);
    const __m128 one = _mm_set1_ps(1.0f);
    for (; pixel_count - i >= 4; i += 4) {
        // Four packed CMYK pixels are read as four 32-bit lanes.
        const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i * 4));
        const __m128 c = _mm_div_ps(_mm_cvtepi32_ps(_mm_and_si128(packed, byte_mask)), scale);
        const __m128 m = _mm_div_ps(_mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(packed, 8), byte_mask)), scale);
        const __m128 y = _mm_div_ps(_mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(packed, 16), byte_mask)), scale);
        const __m128 k = _mm_div_ps(_mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(packed, 24), byte_mask)), scale);

        __m128 r, g, b;
        if (inverted_cmyk) {
            r = _mm_mul_ps(_mm_mul_ps(scale, c), k);
            g = _mm_mul_ps(_mm_mul_ps(scale, m), k);
            b = _mm_mul_ps(_mm_mul_ps(scale, y), k);
        } else {
            const __m128 inv_c = _mm_sub_ps(one, c);
            const __m128 inv_m = _mm_sub_ps(one, m);
            const __m128 inv_y = _mm_sub_ps(one, y);
            const __m128 inv_k = _mm_sub_ps(one, k);
            r = _mm_mul_ps(_mm_mul_ps(scale, inv_c), inv_k);
            g = _mm_mul_ps(_mm_mul_ps(scale, inv_m), inv_k);
            b = _mm_mul_ps(_mm_mul_ps(scale, inv_y), inv_k);
        }

        int red[4], green[4], blue[4];
        _mm_storeu_si128(reinterpret_cast<__m128i*>(red), _mm_cvttps_epi32(r));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(green), _mm_cvttps_epi32(g));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(blue), _mm_cvttps_epi32(b));
        for (size_t lane = 0; lane < 4; ++lane) {
            destination[(i + lane) * 3 + 0] = static_cast<uint8_t>(red[lane]);
            destination[(i + lane) * 3 + 1] = static_cast<uint8_t>(green[lane]);
            destination[(i + lane) * 3 + 2] = static_cast<uint8_t>(blue[lane]);
        }
    }
#endif
    for (; i < pixel_count; ++i) {
        const float c = source[i * 4 + 0] / 255.0f;
        const float m = source[i * 4 + 1] / 255.0f;
        const float y = source[i * 4 + 2] / 255.0f;
        const float k = source[i * 4 + 3] / 255.0f;

        if (inverted_cmyk) {
            destination[i * 3 + 0] = static_cast<uint8_t>(255.0f * c * k);
            destination[i * 3 + 1] = static_cast<uint8_t>(255.0f * m * k);
            destination[i * 3 + 2] = static_cast<uint8_t>(255.0f * y * k);
        } else {
            destination[i * 3 + 0] = static_cast<uint8_t>(255.0f * (1.0f - c) * (1.0f - k));
            destination[i * 3 + 1] = static_cast<uint8_t>(255.0f * (1.0f - m) * (1.0f - k));
            destination[i * 3 + 2] = static_cast<uint8_t>(255.0f * (1.0f - y) * (1.0f - k));
        }
    }
}
#endif

void WinTextExtractor::add_image(const Rect& bbox, const WinImageXObject& img) {
    if (!img.metadata_only && (!img.stream_ptr || img.stream_ptr->empty())) return;
    if (!encode_image_data) {
        page.blocks.push_back({BlockType::IMAGE, bbox, {}, {}, "png", img.width, img.height, img.color_space, img.decode});
        cur_block = nullptr;
        cur_line = nullptr;
        return;
    }

    const auto encoded_cache = img.encoded_data_cache;
    std::unique_lock<std::mutex> encoded_cache_lock;
    bool can_cache_encoded_data = false;
    if (encoded_cache) {
        encoded_cache_lock = std::unique_lock<std::mutex>(encoded_cache->mutex);
        if (encoded_cache->ready) {
            page.blocks.push_back({BlockType::IMAGE, bbox, {}, encoded_cache->bytes,
                                   encoded_cache->extension, encoded_cache->width,
                                   encoded_cache->height, img.color_space, img.decode});
            cur_block = nullptr;
            cur_line = nullptr;
            return;
        }
        can_cache_encoded_data = !encoded_cache->disabled;
        if (!can_cache_encoded_data) encoded_cache_lock.unlock();
    }

    auto cache_encoded_data = [&](const std::vector<uint8_t>& bytes,
                                  const std::string& extension,
                                  int width,
                                  int height) {
        if (bytes.empty() || !can_cache_encoded_data || !encoded_cache_lock.owns_lock()) return;
        const auto budget = encoded_cache->budget;
        if (budget) {
            std::lock_guard<std::mutex> budget_lock(budget->mutex);
            if (bytes.size() > budget->max_bytes - (std::min)(budget->cached_bytes, budget->max_bytes)) {
                encoded_cache->disabled = true;
                return;
            }
            budget->cached_bytes += bytes.size();
        }
        encoded_cache->bytes = bytes;
        encoded_cache->extension = extension;
        encoded_cache->width = width;
        encoded_cache->height = height;
        encoded_cache->ready = true;
    };
    
    // Preserve an ordinary JPEG stream without decoding and re-encoding it.
    // Masks, non-default Decode arrays and non-device color spaces still use
    // the conversion path below so the returned image retains its appearance.
    const bool device_rgb = img.color_space == "DeviceRGB" || img.color_space == "/DeviceRGB";
    const bool device_gray = img.color_space == "DeviceGray" || img.color_space == "/DeviceGray";
    const size_t components = device_rgb ? 3 : (device_gray ? 1 : 0);
    bool identity_decode = img.decode.empty();
    if (components && img.decode.size() == components * 2) {
        identity_decode = true;
        for (size_t c = 0; c < components; ++c) {
            if (img.decode[2 * c] != 0.0f || img.decode[2 * c + 1] != 1.0f) {
                identity_decode = false;
                break;
            }
        }
    }
    if (img.jpeg_passthrough_safe && img.filter == "DCTDecode" && components && identity_decode &&
        img.bits_per_component == 8 && !img.image_mask &&
        img.mask_obj_id <= 0 && img.smask_obj_id <= 0 && !img.smask_ptr &&
        img.mask_color_key.empty() && img.smask_in_data == 0 &&
        img.stream_ptr->size() >= 3 && (*img.stream_ptr)[0] == 0xff &&
        (*img.stream_ptr)[1] == 0xd8 && (*img.stream_ptr)[2] == 0xff) {
        cache_encoded_data(*img.stream_ptr, "jpeg", img.width, img.height);
        page.blocks.push_back({BlockType::IMAGE, bbox, {}, *img.stream_ptr, "jpeg",
                               img.width, img.height, img.color_space, img.decode});
        cur_block = nullptr;
        cur_line = nullptr;
        return;
    }

    int w = img.width;
    int h = img.height;
    std::string ext = "png";
    
    std::vector<uint8_t> png_data;
    bool success = false;
    
    if (img.dct_encoded_after_filters || img.filter == "DCTDecode") {
        // Decode JPEG natively using stb_image
        int req_comp = 3; 
        // For CMYK JPEG, stb_image might load it as 4 channels, or we might need to handle it.
        // stb_image actually converts CMYK JPEGs to RGB automatically in some cases, but often it just loads as 4 channels.
        int x, y, comp;
        stbi_uc* pixels = stbi_load_from_memory(img.stream_ptr->data(), img.stream_ptr->size(), &x, &y, &comp, 0);
        if (pixels) {
            w = x; h = y;
            if (comp == 4 && img.color_space.find("CMYK") != std::string::npos) {
                bool inverted_cmyk = false;
                if (img.decode.size() >= 8) {
                    if (img.decode[0] > img.decode[1]) {
                        inverted_cmyk = true;
                    }
                } else if (img.filter == "DCTDecode" || img.filter == "DCT") {
                    // Adobe CMYK JPEGs in PDF are typically inverted (0 = 100% ink)
                    inverted_cmyk = true;
                }

#if WINNERZ_USE_LCMS2
                // LCMS2 expects standard CMYK (255 = 100% ink)
                if (inverted_cmyk) {
                    invert_image_bytes(pixels, static_cast<size_t>(w) * h * 4);
                }

                // We have 4 channels (CMYK). We should use LCMS2 to convert to RGB.
                cmsHPROFILE inProfile = cmsCreate_sRGBProfile(); // fallback
                if (img.color_space.find("CMYK") != std::string::npos) {
                    inProfile = cmsOpenProfileFromMem(Coated_Fogra39L_VIGC_300_icc, sizeof(Coated_Fogra39L_VIGC_300_icc));
                }
                cmsHPROFILE outProfile = cmsCreate_sRGBProfile();
                cmsHTRANSFORM transform = cmsCreateTransform(inProfile, TYPE_CMYK_8, outProfile, TYPE_RGB_8, INTENT_PERCEPTUAL, 0);
                
                std::vector<uint8_t> rgb_pixels(w * h * 3);
                cmsDoTransform(transform, pixels, rgb_pixels.data(), w * h);
                
                cmsDeleteTransform(transform);
                cmsCloseProfile(inProfile);
                cmsCloseProfile(outProfile);
                
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, 3, rgb_pixels.data(), w * 3);
                success = true;
#else
                std::vector<uint8_t> rgb_pixels(w * h * 3);
                convert_cmyk_to_rgb_fallback(pixels, rgb_pixels.data(), static_cast<size_t>(w) * h, inverted_cmyk);
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, 3, rgb_pixels.data(), w * 3);
                success = true;
#endif
            } else {
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, comp, pixels, w * comp);
                success = true;
            }
            stbi_image_free(pixels);
        }
    } else if (img.stream_decoded || img.filter.empty()) {
        std::vector<uint8_t> raw_pixels;
        bool has_pixels = false;
        
        // Bỏ mz_uncompress vì pdf_engine_helpers.inc.cpp đã giải nén sẵn
        raw_pixels = *img.stream_ptr;
        has_pixels = true;

        if (has_pixels && img.bits_per_component == 8) {
            int comps = raw_pixels.size() / (w * h);
            if (!img.indexed_palette.empty() && comps == 1) {
                int out_comps = (img.smask_ptr && img.smask_ptr->size() >= (size_t)(w * h)) ? 4 : 3;
                std::vector<uint8_t> out_pixels(w * h * out_comps);
                const uint8_t* smask = (out_comps == 4) ? img.smask_ptr->data() : nullptr;
                for (size_t i = 0; i < (size_t)(w * h); i++) {
                    uint8_t idx = raw_pixels[i];
                    if (idx * 3 + 2 < img.indexed_palette.size()) {
                        out_pixels[i * out_comps + 0] = img.indexed_palette[idx * 3 + 0];
                        out_pixels[i * out_comps + 1] = img.indexed_palette[idx * 3 + 1];
                        out_pixels[i * out_comps + 2] = img.indexed_palette[idx * 3 + 2];
                    } else {
                        out_pixels[i * out_comps + 0] = 0;
                        out_pixels[i * out_comps + 1] = 0;
                        out_pixels[i * out_comps + 2] = 0;
                    }
                    if (out_comps == 4) {
                        out_pixels[i * out_comps + 3] = smask[i];
                    }
                }
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, out_comps, out_pixels.data(), w * out_comps);
                success = true;
            } else if (comps == 1 || comps == 3) {
                if (img.smask_ptr && img.smask_ptr->size() >= (size_t)(w * h)) {
                    int out_comps = comps + 1;
                    std::vector<uint8_t> out_pixels(w * h * out_comps);
                    const uint8_t* smask = img.smask_ptr->data();
                    for (size_t i = 0; i < (size_t)(w * h); i++) {
                        for (int c = 0; c < comps; c++) {
                            out_pixels[i * out_comps + c] = raw_pixels[i * comps + c];
                        }
                        out_pixels[i * out_comps + comps] = smask[i];
                    }
                    stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, out_comps, out_pixels.data(), w * out_comps);
                    success = true;
                } else {
                    stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, comps, raw_pixels.data(), w * comps);
                    success = true;
                }
            } else if (comps == 4) {
                bool inverted_cmyk = false;
                if (img.decode.size() >= 8) {
                    if (img.decode[0] > img.decode[1]) {
                        inverted_cmyk = true;
                    }
                }
#if WINNERZ_USE_LCMS2
                // LCMS2 expects standard CMYK (255 = 100% ink)
                if (inverted_cmyk) {
                    invert_image_bytes(raw_pixels.data(), static_cast<size_t>(w) * h * 4);
                }

                // Assuming CMYK FlateDecode or Raw CMYK, we MUST convert to RGB so PPTX doesn't display corrupt colors.
                cmsHPROFILE inProfile = cmsCreate_sRGBProfile(); // fallback
                if (img.color_space.find("CMYK") != std::string::npos) {
                    inProfile = cmsOpenProfileFromMem(Coated_Fogra39L_VIGC_300_icc, sizeof(Coated_Fogra39L_VIGC_300_icc));
                }
                cmsHPROFILE outProfile = cmsCreate_sRGBProfile();
                cmsHTRANSFORM transform = cmsCreateTransform(inProfile, TYPE_CMYK_8, outProfile, TYPE_RGB_8, INTENT_PERCEPTUAL, 0);
                
                std::vector<uint8_t> rgb_pixels(w * h * 3);
                cmsDoTransform(transform, raw_pixels.data(), rgb_pixels.data(), w * h);
                
                cmsDeleteTransform(transform);
                cmsCloseProfile(inProfile);
                cmsCloseProfile(outProfile);
                
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, 3, rgb_pixels.data(), w * 3);
                success = true;
#else
                std::vector<uint8_t> rgb_pixels(w * h * 3);
                convert_cmyk_to_rgb_fallback(raw_pixels.data(), rgb_pixels.data(), static_cast<size_t>(w) * h, inverted_cmyk);
                stbi_write_png_to_func(write_png_data_to_vector, &png_data, w, h, 3, rgb_pixels.data(), w * 3);
                success = true;
#endif
            }
        }
    }
    
    if (png_data.empty() || !success) {
        // If the JPEG layer itself is valid but pixel decoding or PNG writing
        // failed, retain the original JPEG bytes when no PDF-side transform
        // would be lost. This also covers a Flate -> DCT filter chain.
        const bool can_keep_jpeg =
            (img.jpeg_passthrough_safe || img.dct_encoded_after_filters) &&
            components && identity_decode && img.bits_per_component == 8 &&
            !img.image_mask && img.mask_obj_id <= 0 && img.smask_obj_id <= 0 &&
            !img.smask_ptr && img.mask_color_key.empty() && img.smask_in_data == 0 &&
            img.stream_ptr->size() >= 3 && (*img.stream_ptr)[0] == 0xff &&
            (*img.stream_ptr)[1] == 0xd8 && (*img.stream_ptr)[2] == 0xff;
        if (can_keep_jpeg) {
            cache_encoded_data(*img.stream_ptr, "jpeg", img.width, img.height);
            page.blocks.push_back({BlockType::IMAGE, bbox, {}, *img.stream_ptr, "jpeg",
                                   img.width, img.height, img.color_space, img.decode});
            cur_block = nullptr;
            cur_line = nullptr;
            return;
        }
        png_data.clear();
    } else {
        cache_encoded_data(png_data, ext, w, h);
    }
    page.blocks.push_back({BlockType::IMAGE, bbox, {}, std::move(png_data), ext, w, h, img.color_space, img.decode});
    cur_block = nullptr;
    cur_line = nullptr;
}

void WinTextExtractor::add_char_imp(int c, int glyph, float adv, float matrix[6], const std::string& font_name,
                                    float size, uint32_t color, bool bold, bool italic, bool serif, bool mono,
                                    int wmode, int bidi, bool force_new_line, float ascender, float descender, bool is_synthetic_space,
                                    int text_trace_index)
{
    InternalMatrix m = { matrix[0], matrix[1], matrix[2], matrix[3], matrix[4], matrix[5] };
    bool new_para = false;
    bool new_line = true;
    int add_space = 0;
    Vec2 dir, ndir, p, q, delta;
    float spacing = 0, base_offset = 0;
    
    bidi = bidi & 1; 
    
    float m_size = matrix_expansion(m);
    if (m_size <= 0.001f) m_size = size;

    if (m_size <= 0.001f) m_size = 1.0f;
    
    if (wmode == 0) dir = {1.0f, 0.0f}; else dir = {0.0f, -1.0f};
    dir = transform_vec(dir, m);
    ndir = normalize_vec(dir);
    
    if (wmode == 0) {
        p.x = m.e; p.y = m.f;
        q.x = m.e + adv * dir.x; q.y = m.f + adv * dir.y;
    } else {
        p.x = m.e - adv * dir.x; p.y = m.f - adv * dir.y;
        q.x = m.e; q.y = m.f;
    }
    
    auto expand_bbox = [](auto& target_bbox, const auto& quad) {
        float min_x = std::min({quad.ul.x, quad.ur.x, quad.ll.x, quad.lr.x});
        float max_x = std::max({quad.ul.x, quad.ur.x, quad.ll.x, quad.lr.x});
        float min_y = std::min({quad.ul.y, quad.ur.y, quad.ll.y, quad.lr.y});
        float max_y = std::max({quad.ul.y, quad.ur.y, quad.ll.y, quad.lr.y});
        
        if (target_bbox.x0 == target_bbox.x1 && target_bbox.y0 == target_bbox.y1) {
            target_bbox.x0 = min_x; target_bbox.y0 = min_y; 
            target_bbox.x1 = max_x; target_bbox.y1 = max_y;
        } else {
            target_bbox.x0 = std::min(target_bbox.x0, min_x);
            target_bbox.y0 = std::min(target_bbox.y0, min_y);
            target_bbox.x1 = std::max(target_bbox.x1, max_x);
            target_bbox.y1 = std::max(target_bbox.y1, max_y);
        }
    };

    // Helper to build a Quad for a char/space, shared by all three insertion sites.
    // When accurate_bboxes is set, this is the point to plug in real glyph outline
    // bboxes instead of the ascender/descender approximation (not available in this
    auto make_quad = [&](Vec2 from, Vec2 to, float asc, float desc, int wm) -> Quad {
        Vec2 a = {0, asc};
        Vec2 d = {0, desc};
        if (wm == 1) { a = {1, 0}; d = {0, 0}; }
        a = transform_vec(a, m);
        d = transform_vec(d, m);

        Quad q_out;
        q_out.ll = {from.x + d.x, from.y + d.y};
        q_out.ul = {from.x + a.x, from.y + a.y};
        q_out.lr = {to.x + d.x,   to.y + d.y};
        q_out.ur = {to.x + a.x,   to.y + a.y};

        if (accurate_bboxes) {
            // Reserved hook: override q_out with a real glyph outline bbox when
            // the font engine can supply one.
        }
        return q_out;
    };
    
    cur_block = page.blocks.empty() ? nullptr : &page.blocks.back();
    if (cur_block && cur_block->type != BlockType::TEXT) {
        cur_block = nullptr;
    }
    cur_line = cur_block ? (cur_block->lines.empty() ? nullptr : &cur_block->lines.back()) : nullptr;
    
    if (collect_styles) {
        if (glyph < 0) {
            if (last_was_fake_bold) {
                last_was_fake_bold = false;
                return;
            }
        } else if (check_for_fake_bold(font_name, c, p, m_size, color)) {
            last_was_fake_bold = true;
            return;
        } else {
            last_was_fake_bold = false;
        }
    }
    
    bool is_mark = is_mark_non_spacing(c);
    
    if (cur_line != nullptr && (glyph == -1 || is_mark)) {
        WinChar& wc = cur_line->chars.emplace_back();
        wc.c = c; wc.bidi = bidi; wc.origin = pen; wc.size = m_size; 
        wc.color = color; wc.is_bold = bold; wc.is_italic = italic; 
        wc.is_serif = serif; wc.is_mono = mono; wc.font_name = font_name;
        wc.ascender = ascender;
        wc.descender = descender;
        wc.text_trace_index = text_trace_index;
        
        wc.quad = make_quad(pen, pen, ascender, descender, wmode);
        

        index_last_character();
        
        expand_bbox(cur_line->bbox, wc.quad);
        if (cur_block) expand_bbox(cur_block->bbox, wc.quad);
        
        last_bidi = bidi;
        last_char = c;
        last_line = cur_line;
        return; 
    }
    
    if (cur_line == nullptr || cur_line->wmode != wmode || vec_dot(ndir, cur_line->dir) < 0.999f) {
        new_para = true;
        new_line = true;
    } else {
        // Distance is only relevant when the character can be a repeated glyph.
        if (c == last_char && glyph >= 0 &&
            std::hypot(p.x - lag_pen.x, p.y - lag_pen.y) / m_size < FAKE_BOLD_MAX_DIST) {
            return;
        }
        
        delta.x = p.x - pen.x;
        delta.y = p.y - pen.y;
        
        spacing = (ndir.x * delta.x + ndir.y * delta.y) / m_size;
        base_offset = (-ndir.y * delta.x + ndir.x * delta.y) / m_size;
        
        if (std::abs(base_offset) < BASE_MAX_DIST) {
            if ((bidi & 1) != (last_bidi & 1)) {
                new_line = false; 
            } else if (bidi & 1) { 
                Vec2 logical_delta = {p.x - lag_pen.x, p.y - lag_pen.y};
                float logical_spacing = (ndir.x * logical_delta.x + ndir.y * logical_delta.y) / m_size + adv;
                
                if (std::abs(logical_spacing) < SPACE_DIST) new_line = false;
                else if (std::abs(spacing) < SPACE_DIST) { bidi = 3; new_line = false; } 
                else if (logical_spacing < 0 && logical_spacing > -SPACE_MAX_DIST) {
                    if (wmode == 0 && may_add_space(last_char)) add_space = 1;
                    new_line = false;
                } else if (spacing < 0 && spacing > -SPACE_MAX_DIST) {
                    new_line = false; 
                } else if (spacing > 0 && spacing < SPACE_MAX_DIST) {
                    bidi = 3;
                    if (wmode == 0 && may_add_space(last_char)) add_space = 1 + (spacing > SPACE_DIST*2 ? 1 : 0);
                    new_line = false;
                } else new_line = true;
            } else { 
                if (std::abs(spacing) < SPACE_DIST) new_line = false;
                else if (spacing < 0 && spacing > -SPACE_MAX_DIST) new_line = false;
                else if (spacing > 0 && spacing < SPACE_MAX_DIST) {
                    if (wmode == 0 && may_add_space(last_char)) add_space = 1 + (spacing > SPACE_DIST*2 ? 1 : 0);
                    new_line = false;
                } else new_line = true;
            }
        } else if (std::abs(base_offset) <= PARAGRAPH_DIST) {
            // restore old logic
            if (wmode == 0 && cur_line && new_obj) {
                if ((p.x - start.x) > 0.5f && !maybe_bullet) new_para = true; 
            }
            new_line = true;
        } else {
            new_para = true;
            new_line = true;
        }
    }
    
    // Lazy-vector flushing would go here if BlockType::IMAGE/VECTOR interleaving
    
    if (new_para || !cur_block) {
        page.blocks.push_back({BlockType::TEXT, {0, 0, 0, 0}, {}});
        cur_block = &page.blocks.back();
        cur_line = nullptr;
    }
    
    if (new_line && this->dehyphenate && is_unicode_hyphen(last_char) && last_line != nullptr) {
        last_line->joined = true;
    }
    
    if (new_line || !cur_line || force_new_line) {
        page.blocks.back().lines.push_back({{0, 0, 0, 0}, ndir, wmode, false, {}});
        cur_line = &page.blocks.back().lines.back();
        start = p;
        if (glyph == -2) maybe_bullet = true;
        else maybe_bullet = plausible_bullet(c);
    }
    
    if (glyph == -2) glyph = -1;
    
    if (c != ' ' && add_space > 0 && !inhibit_spaces) {
        WinChar& space_char = cur_line->chars.emplace_back();
        space_char.c = ' ';
        space_char.bidi = bidi;
        space_char.origin = pen; 
        space_char.size = m_size;
        space_char.color = color;
        space_char.is_bold = bold;
        space_char.is_italic = italic;
        space_char.is_serif = serif;
        space_char.is_mono = mono;
        space_char.font_name = font_name;
        space_char.is_synthetic = true;
        space_char.is_synthetic_large = (add_space > 1);
        space_char.ascender = ascender;
        space_char.descender = descender;
        
        space_char.quad = make_quad(pen, p, ascender, descender, wmode);
        

        index_last_character();
        
        expand_bbox(cur_line->bbox, space_char.quad);
        if (cur_block) expand_bbox(cur_block->bbox, space_char.quad);
    }
    
    WinChar& wc = cur_line->chars.emplace_back();
    wc.c = c; wc.bidi = bidi; wc.origin = p; wc.size = m_size;
    wc.color = color; wc.is_bold = bold; wc.is_italic = italic;
    wc.is_serif = serif;
    wc.is_mono = mono;
    wc.font_name = font_name;
    wc.is_synthetic = is_synthetic_space;
    wc.ascender = ascender;
    wc.descender = descender;
    wc.text_trace_index = text_trace_index;
    
    wc.quad = make_quad(p, q, ascender, descender, wmode);
    

    index_last_character();
    
    expand_bbox(cur_line->bbox, wc.quad);
    if (cur_block) expand_bbox(cur_block->bbox, wc.quad);
    
    last_char = c;
    last_bidi = bidi;
    last_line = cur_line;
    lag_pen = p;
    pen = q;
    new_obj = false;
}

struct BidiState {
    const uint32_t* text_start;
    std::vector<WinChar>* chars;
};

static void wz_bidi_cb(const uint32_t *fragment, size_t fragmentLen, int bidiLevel, int script, void *arg) {
    BidiState* state = static_cast<BidiState*>(arg);
    size_t offset = fragment - state->text_start;
    for (size_t i = 0; i < fragmentLen; ++i) {
        (*state->chars)[offset + i].bidi = bidiLevel;
    }
}

WinPage WinTextExtractor::finish_page() {
    auto reverse_bidi_span = [](std::vector<WinChar>& chars, size_t start, size_t end) {
        std::reverse(chars.begin() + start, chars.begin() + end);
    };

    // ends in a hyphen, mark it joined so get_text() drops the trailing hyphen.
    // Previously this only happened when a *new* line started (mid-page), so a
    // hyphen on the page's final line was never caught.
    if (this->dehyphenate && is_unicode_hyphen(last_char) && last_line != nullptr) {
        last_line->joined = true;
    }

    for (auto& block : page.blocks) {
        if (block.type == BlockType::IMAGE) continue;
        
        bool block_has_bbox = false;

        for (auto& line : block.lines) {
            bool needs_reorder = false;
            int rtl_count = 0;

            for (const auto& ch : line.chars) {

                if (ch.bidi == 3) needs_reorder = true;
                
                // ASCII code points cannot have an RTL bidi class. Avoid the
                // Unicode table lookup on the common Latin/number path.
                if (ch.c >= 0x80) {
                    int bc = ucdn_get_bidi_class(ch.c);
                    if (bc == UCDN_BIDI_CLASS_R || bc == UCDN_BIDI_CLASS_AL || bc == UCDN_BIDI_CLASS_RLE || bc == UCDN_BIDI_CLASS_RLO) {
                        rtl_count++;
                    }
                }
            }

            if (rtl_count > 0 && !line.chars.empty()) {
                std::stable_sort(line.chars.begin(), line.chars.end(), [](const WinChar& a, const WinChar& b) {
                    return a.quad.ll.x < b.quad.ll.x;
                });

                std::vector<uint32_t> text(line.chars.size());
                for (size_t i = 0; i < line.chars.size(); ++i) {
                    text[i] = line.chars[i].c;
                }
                
                BidiState state = { text.data(), &line.chars };
                wz_bidi_direction baseDir = WZ_BIDI_UNSET;
                wz_bidi_fragment_text(nullptr, text.data(), text.size(), &baseDir, wz_bidi_cb, &state, 0);

                int max_level = 0;
                for (size_t i = 0; i < line.chars.size(); ++i) {
                    if (line.chars[i].bidi > max_level) max_level = line.chars[i].bidi;
                }

                while (max_level > 0) {
                    size_t i = 0;
                    while (i < line.chars.size()) {
                        if (line.chars[i].bidi >= max_level) {
                            size_t j = i + 1;
                            while (j < line.chars.size() && line.chars[j].bidi >= max_level) j++;
                            reverse_bidi_span(line.chars, i, j);
                            i = j;
                        } else {
                            i++;
                        }
                    }
                    max_level--;
                }
            } else if (needs_reorder && !line.chars.empty()) {
                size_t i = 0;
                while (i < line.chars.size()) {
                    if (line.chars[i].bidi == 3) {
                        size_t j = i + 1;
                        while (j < line.chars.size() && line.chars[j].bidi == 3) j++;
                        reverse_bidi_span(line.chars, i, j);
                        i = j;
                    } else {
                        i++;
                    }
                }
            }

            merge_rect(block.bbox, line.bbox, block_has_bbox);
        }
        if (!block_has_bbox) block.bbox = {0, 0, 0, 0};
    }

    page.blocks.erase(
        std::remove_if(page.blocks.begin(), page.blocks.end(), 
            [](const WinBlock& b) { return b.type == BlockType::TEXT && b.lines.empty(); }), 
        page.blocks.end());

    return page;
}

static void append_utf8_codepoint(std::string& out, int cp) {
    if (cp == 0x2028 || cp == 0x2029) cp = '\n';
    if (cp <= 0 || cp > 0x10FFFF) return;
    if (cp <= 0x7F) out.push_back((char)cp);
    else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

std::string WinTextExtractor::get_text(const WinPage& p) {
    std::string text_out;

    for (size_t b = 0; b < p.blocks.size(); ++b) {
        const auto& block = p.blocks[b];
        for (size_t l = 0; l < block.lines.size(); ++l) {
            const auto& line = block.lines[l];
            
            for (size_t i = 0; i < line.chars.size(); ++i) {
                if (line.joined && i == line.chars.size() - 1 && is_unicode_hyphen(line.chars[i].c)) {
                    continue; 
                }
                append_utf8_codepoint(text_out, line.chars[i].c);
            }

            if (l < block.lines.size() - 1) {
                if (!line.joined) {
                    text_out += "\n";
                }
            }
        }
        if (b < p.blocks.size() - 1) text_out += "\n";
    }
    return text_out;
}

} // namespace WinExtract
