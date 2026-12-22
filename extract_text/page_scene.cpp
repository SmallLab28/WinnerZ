#include "pdf_engine.hpp"
#include "glyph_ink_geometry.hpp"
#include "glyph_deduplication.hpp"
#include "page_layout_mode.hpp"
#include "paragraph_mode.hpp"
#include "scene_visible_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace WinExtract {
namespace {

int annotation_appearance_index(const std::string& mode) {
    if (mode == "normal") return 0;
    if (mode == "rollover") return 1;
    if (mode == "down") return 2;
    throw std::invalid_argument("appearance_mode must be 'normal', 'rollover', or 'down'");
}

std::array<float, 6> pre_rotate(const std::array<float, 6>& m, float degrees) {
    const float radians = degrees * 3.14159265358979323846f / 180.0f;
    const float s = std::sin(radians);
    const float c = std::cos(radians);
    const std::array<float, 6> r = {c, s, -s, c, 0, 0};
    return {
        r[0] * m[0] + r[1] * m[2], r[0] * m[1] + r[1] * m[3],
        r[2] * m[0] + r[3] * m[2], r[2] * m[1] + r[3] * m[3],
        m[4], m[5]
    };
}

std::array<float, 6> concat(const std::array<float, 6>& left,
                            const std::array<float, 6>& right) {
    return {
        left[0] * right[0] + left[1] * right[2],
        left[0] * right[1] + left[1] * right[3],
        left[2] * right[0] + left[3] * right[2],
        left[2] * right[1] + left[3] * right[3],
        left[4] * right[0] + left[5] * right[2] + right[4],
        left[4] * right[1] + left[5] * right[3] + right[5]
    };
}

std::array<float, 6> trace_page_matrix(const WinPageGeometry& geo) {
    std::array<float, 4> crop = {
        (std::max)(geo.cropbox.x0, geo.mediabox.x0),
        (std::max)(geo.cropbox.y0, geo.mediabox.y0),
        (std::min)(geo.cropbox.x1, geo.mediabox.x1),
        (std::min)(geo.cropbox.y1, geo.mediabox.y1)
    };
    if (crop[2] - crop[0] < 1.0f || crop[3] - crop[1] < 1.0f) crop = {0, 0, 1, 1};
    int rotate = geo.rotate;
    if (rotate < 0) rotate = 360 - ((-rotate) % 360);
    if (rotate >= 360) rotate %= 360;
    rotate = 90 * ((rotate + 45) / 90);
    if (rotate >= 360) rotate = 0;
    std::array<float, 6> matrix = {1, 0, 0, -1, 0, 0};
    matrix = pre_rotate(matrix, -static_cast<float>(rotate));
    const auto transformed_crop = ink_transform_rect(crop, matrix);
    return concat(matrix, {1, 0, 0, 1, -transformed_crop[0], -transformed_crop[1]});
}

void populate_trace_ink_geometry(WinPdfDocument& doc,
                                 int page_idx,
                                 WinExtractedPage& extracted) {
    const auto matrix = trace_page_matrix(extracted.geo);
    const std::array<float, 4> page_bounds = ink_transform_rect(
        {extracted.geo.cropbox.x0, extracted.geo.cropbox.y0,
         extracted.geo.cropbox.x1, extracted.geo.cropbox.y1}, matrix);
    const auto font_ids = doc.get_page_font_name_to_id(page_idx);
    std::unordered_map<int, std::vector<uint32_t>> requested_glyphs;
    for (auto& glyph : extracted.text_trace) {
        glyph.tj_adjustment_advances.clear();
        const float horizontal_scale = glyph.writing_mode == 0 ? glyph.horizontal_scaling / 100.0f : 1.0f;
        for (const float adjustment : glyph.tj_adjustments_before)
            glyph.tj_adjustment_advances.push_back(-adjustment * glyph.font_size * 0.001f * horizontal_scale);
        if (glyph.has_quad) {
            const std::array<Vec2, 4> points = {glyph.quad.ul, glyph.quad.ur, glyph.quad.lr, glyph.quad.ll};
            std::array<float, 4> bbox = {
                std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()
            };
            for (size_t i = 0; i < points.size(); ++i) {
                const auto point = ink_transform_point(points[i].x, points[i].y, matrix);
                glyph.quad_page[i] = {point[0], point[1]};
                bbox[0] = (std::min)(bbox[0], point[0]);
                bbox[1] = (std::min)(bbox[1], point[1]);
                bbox[2] = (std::max)(bbox[2], point[0]);
                bbox[3] = (std::max)(bbox[3], point[1]);
            }
            glyph.bbox_page = {bbox[0], bbox[1], bbox[2], bbox[3]};
            const auto baseline_start = ink_transform_point(glyph.glyph_matrix[4], glyph.glyph_matrix[5], matrix);
            const auto baseline_end = ink_transform_point(glyph.baseline_end.x, glyph.baseline_end.y, matrix);
            glyph.baseline_start_page = {baseline_start[0], baseline_start[1]};
            glyph.baseline_end_page = {baseline_end[0], baseline_end[1]};
            const auto dir_origin = ink_transform_point(0.0f, 0.0f, matrix);
            const auto dir_point = ink_transform_point(glyph.direction.x, glyph.direction.y, matrix);
            float dx = dir_point[0] - dir_origin[0];
            float dy = dir_point[1] - dir_origin[1];
            const float direction_length = std::hypot(dx, dy);
            if (direction_length > 0.0001f) { dx /= direction_length; dy /= direction_length; }
            glyph.direction_page = {dx, dy};
            const auto advance_point = ink_transform_point(glyph.advance_x, glyph.advance_y, matrix);
            glyph.advance_page = {advance_point[0] - dir_origin[0], advance_point[1] - dir_origin[1]};
        }
        auto fit = font_ids.find(glyph.font_resource);
        if (fit == font_ids.end() && !glyph.font_resource.empty() && glyph.font_resource.front() == '/')
            fit = font_ids.find(glyph.font_resource.substr(1));
        if (fit == font_ids.end()) continue;
        glyph.font_obj_id = fit->second;
        const WinGlyphIdentity identity = doc.resolve_glyph_identity(fit->second, glyph.pdf_char_code);
        glyph.resolved_cid = identity.cid;
        glyph.resolved_gid = identity.gid;
        glyph.has_glyph_identity = true;
        glyph.composite_font = identity.composite_font;
        if (identity.gid >= 0)
            requested_glyphs[fit->second].push_back(static_cast<uint32_t>(identity.gid));
    }

    std::unordered_map<uint64_t, WinGlyphMetric> metrics;
    for (auto& entry : requested_glyphs) {
        auto& ids = entry.second;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (const auto& metric : doc.get_glyph_metrics(entry.first, ids)) {
            const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(entry.first)) << 32) |
                metric.glyph_id;
            metrics.emplace(key, metric);
        }
    }

    for (auto& glyph : extracted.text_trace) {
        if (glyph.font_obj_id <= 0 || glyph.resolved_gid < 0) continue;
        const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(glyph.font_obj_id)) << 32) |
            static_cast<uint32_t>(glyph.resolved_gid);
        const auto metric = metrics.find(key);
        if (metric == metrics.end()) continue;
        const GlyphInkGeometry ink = compute_glyph_ink_geometry(glyph, metric->second, matrix, page_bounds);
        glyph.has_scene_ink_bbox = ink.has_ink_bbox;
        glyph.has_scene_visible_ink_bbox = ink.has_visible_ink_bbox;
        glyph.scene_ink_bbox_page = ink.ink_bbox_page;
        glyph.scene_visible_ink_bbox_page = ink.visible_ink_bbox_page;
        glyph.scene_ink_bbox_is_exact = ink.ink_bbox_is_exact;
        glyph.scene_visible_ink_bbox_is_exact = ink.visible_ink_bbox_is_exact;
        glyph.scene_ink_bbox_confidence = ink.confidence;
        glyph.scene_visible_ink_bbox_confidence = ink.visible_confidence;
        glyph.scene_ink_bbox_source = ink.source;
    }

    struct Bounds { bool has = false; std::array<float, 4> bbox = {0, 0, 0, 0}; };
    std::vector<Bounds> ink(extracted.text_trace.size()), visible(extracted.text_trace.size());
    auto merge = [](Bounds& target, const std::array<float, 4>& box) {
        if (!target.has) { target.bbox = box; target.has = true; return; }
        target.bbox[0] = (std::min)(target.bbox[0], box[0]);
        target.bbox[1] = (std::min)(target.bbox[1], box[1]);
        target.bbox[2] = (std::max)(target.bbox[2], box[2]);
        target.bbox[3] = (std::max)(target.bbox[3], box[3]);
    };
    for (const auto& scene_item : extracted.page.scene) {
        const int index = scene_item.text_trace_index;
        if (index < 0 || static_cast<size_t>(index) >= extracted.text_trace.size() ||
            scene_item.type == WinSceneItemType::TEXT_GLYPH || !scene_item.has_bbox) continue;
        std::array<float, 4> box = ink_transform_rect(
            {scene_item.bbox.x0, scene_item.bbox.y0, scene_item.bbox.x1, scene_item.bbox.y1}, matrix);
        if (scene_item.type == WinSceneItemType::VECTOR_PATH && scene_item.stroke && scene_item.has_line_width) {
            const float pad = (std::max)(0.0f, scene_item.line_width) * 0.5f *
                ink_max_scale(scene_item.path_source_ctm) * ink_max_scale(matrix) *
                (std::max)(1.0f, scene_item.miter_limit);
            box[0] -= pad; box[1] -= pad; box[2] += pad; box[3] += pad;
        }
        merge(ink[static_cast<size_t>(index)], box);
        bool intersects = true;
        std::array<float, 4> visible_box = ink_intersect_rect(box, page_bounds, intersects);
        if (!intersects) continue;
        if (scene_item.has_clip_box) {
            visible_box = ink_intersect_rect(visible_box, ink_transform_rect(
                {scene_item.clip_box.x0, scene_item.clip_box.y0,
                 scene_item.clip_box.x1, scene_item.clip_box.y1}, matrix), intersects);
            if (!intersects) continue;
        }
        for (const auto& clip : scene_item.clip_paths) {
            std::array<float, 4> clip_bounds = {
                std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
                -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()
            };
            bool has_point = false;
            for (const auto& segment : clip.path) for (const auto& point : segment.points) {
                clip_bounds[0] = (std::min)(clip_bounds[0], point.x);
                clip_bounds[1] = (std::min)(clip_bounds[1], point.y);
                clip_bounds[2] = (std::max)(clip_bounds[2], point.x);
                clip_bounds[3] = (std::max)(clip_bounds[3], point.y);
                has_point = true;
            }
            if (has_point) {
                visible_box = ink_intersect_rect(visible_box, ink_transform_rect(clip_bounds, matrix), intersects);
                if (!intersects) break;
            }
        }
        if (intersects) merge(visible[static_cast<size_t>(index)], visible_box);
    }
    for (size_t i = 0; i < extracted.text_trace.size(); ++i) {
        auto& glyph = extracted.text_trace[i];
        if (glyph.has_scene_ink_bbox || !ink[i].has) continue;
        glyph.has_scene_ink_bbox = true;
        glyph.scene_ink_bbox_page = ink[i].bbox;
        glyph.scene_ink_bbox_confidence = "estimated";
        glyph.scene_ink_bbox_source = "type3_scene_paths";
        glyph.scene_ink_bbox_is_exact = false;
        glyph.has_scene_visible_ink_bbox = visible[i].has;
        glyph.scene_visible_ink_bbox_is_exact = false;
        if (visible[i].has) {
            glyph.scene_visible_ink_bbox_page = visible[i].bbox;
            glyph.scene_visible_ink_bbox_confidence = "estimated";
        } else {
            glyph.scene_visible_ink_bbox_confidence = "clipped_out";
        }
    }
}

bool annotation_appearance_placement(const WinPageAnnotation& annotation,
                                     const WinPageAnnotationAppearance& appearance,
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

void remove_duplicate_text(WinPage& page) {
    std::vector<DuplicateGlyphPosition> glyphs;
    for (const auto& block : page.blocks) {
        if (block.type != BlockType::TEXT) continue;
        for (const auto& line : block.lines) {
            for (const auto& ch : line.chars) {
                if (ch.c == ' ' || ch.is_synthetic) continue;
                glyphs.push_back({ch.c, ch.origin.x, ch.origin.y, ch.size});
            }
        }
    }
    const auto removed = find_duplicate_glyphs(glyphs);
    if (std::find(removed.begin(), removed.end(), 1) == removed.end()) return;

    // The flags follow the same traversal order as glyphs. Compact each line
    // directly, avoiding a second hash table of character addresses.
    size_t index = 0;
    for (auto& block : page.blocks) {
        if (block.type != BlockType::TEXT) continue;
        for (auto& line : block.lines) {
            size_t out = 0;
            for (size_t i = 0; i < line.chars.size(); ++i) {
                auto& ch = line.chars[i];
                const bool eligible = ch.c != ' ' && !ch.is_synthetic;
                if (eligible && removed[index++]) continue;
                if (out != i) line.chars[out] = std::move(ch);
                ++out;
            }
            line.chars.resize(out);
        }
        block.lines.erase(std::remove_if(block.lines.begin(), block.lines.end(), [](const WinLine& line) {
            for (const auto& ch : line.chars) if (ch.c != ' ' && !ch.is_synthetic) return false;
            return true;
        }), block.lines.end());
    }
    page.blocks.erase(std::remove_if(page.blocks.begin(), page.blocks.end(), [](const WinBlock& block) {
        return block.type == BlockType::TEXT && block.lines.empty();
    }), page.blocks.end());
}

} // namespace

WinExtractedPage WinPdfDocument::get_page_text_data(int page_idx, bool encode_image_data, bool collect_text_trace) {
    if (page_idx < 0 || page_idx >= count_pages())
        throw std::out_of_range("page_index out of range");

    const std::vector<uint8_t> stream = get_page_content_with_sources(page_idx);
    const WinFontUnicodeMap font_unicode_map = get_page_font_unicode_map(page_idx);
    const WinFontWidthMap font_width_map = get_page_font_width_map(page_idx);
    const WinFontCodeBytesMap font_code_bytes_map = get_page_font_code_bytes_map(page_idx);
    const WinFontCodeSpaceMap font_codespace_map = get_page_font_codespace_map(page_idx);
    const WinFontMatrixMap font_matrix_map = get_page_font_matrix_map(page_idx);
    const WinFontVerticalMetricsMap font_vertical_metrics_map = get_page_font_vertical_metrics_map(page_idx);
    const WinFontW2Map font_w2_map = get_page_font_w2_map(page_idx);
    const WinColorSpaceMap color_space_map = get_page_color_space_map(page_idx);
    const WinExtGStateMap ext_gstate_map = get_page_ext_gstate_map(page_idx);
    const WinPagePaintResourceMap shading_map = get_page_shading_map(page_idx);
    const WinPagePaintResourceMap pattern_map = get_page_pattern_map(page_idx);
    const WinType3CharProcMap type3_charproc_map = get_page_type3_charprocs_map(page_idx);
    const auto form_xobject_map = get_page_form_xobject_map(page_idx);
    const auto image_xobject_map = get_page_image_xobject_map(
        page_idx, encode_image_data, encode_image_data, !encode_image_data);
    const WinPageGeometry geo = get_page_geometry(page_idx);

    WinTextExtractor dev;
    dev.collect_styles = true;
    dev.collect_scene = false;
    dev.collect_text_trace = collect_text_trace;
    dev.encode_image_data = encode_image_data;
    dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0, geo.mediabox.y1 - geo.mediabox.y0);
    WinPdfInterpreter::run(stream, dev, font_unicode_map, font_width_map,
        font_code_bytes_map, font_codespace_map, font_matrix_map,
        font_vertical_metrics_map, font_w2_map, color_space_map,
        form_xobject_map, image_xobject_map, nullptr, 0, &geo.mediabox,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        &ext_gstate_map, nullptr, nullptr, -1, &shading_map, &pattern_map,
        &type3_charproc_map);

    WinExtractedPage extracted;
    extracted.text_trace = dev.take_text_trace();
    extracted.page = dev.finish_page();
    extracted.geo = geo;

    remove_duplicate_text(extracted.page);
    return extracted;
}

WinExtractedPage WinPdfDocument::get_page_extracted_data(int page_idx,
                                                     const std::string& appearance_mode,
                                                     bool include_trace_ink_geometry) {
    if (page_idx < 0 || page_idx >= count_pages())
        throw std::out_of_range("page_index out of range");
    const int requested_appearance_index = annotation_appearance_index(appearance_mode);

    const std::vector<uint8_t> stream = get_page_content_with_sources(page_idx);
    const WinFontUnicodeMap font_unicode_map = get_page_font_unicode_map(page_idx);
    const WinFontWidthMap font_width_map = get_page_font_width_map(page_idx);
    const WinFontCodeBytesMap font_code_bytes_map = get_page_font_code_bytes_map(page_idx);
    const WinFontCodeSpaceMap font_codespace_map = get_page_font_codespace_map(page_idx);
    const WinFontMatrixMap font_matrix_map = get_page_font_matrix_map(page_idx);
    const WinFontVerticalMetricsMap font_vertical_metrics_map = get_page_font_vertical_metrics_map(page_idx);
    const WinFontW2Map font_w2_map = get_page_font_w2_map(page_idx);
    const WinColorSpaceMap color_space_map = get_page_color_space_map(page_idx);
    const WinExtGStateMap ext_gstate_map = get_page_ext_gstate_map(page_idx);
    const WinPagePaintResourceMap shading_map = get_page_shading_map(page_idx);
    const WinPagePaintResourceMap pattern_map = get_page_pattern_map(page_idx);
    const WinType3CharProcMap type3_charproc_map = get_page_type3_charprocs_map(page_idx);
    const auto form_xobject_map = get_page_form_xobject_map(page_idx);
    const auto image_xobject_map = get_page_image_xobject_map(page_idx);
    const WinPageGeometry geo = get_page_geometry(page_idx);
    const std::vector<WinPageAnnotation> annotations = get_page_annotations(page_idx);

    WinTextExtractor dev;
    dev.collect_styles = true;
    dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0, geo.mediabox.y1 - geo.mediabox.y0);
    WinPdfInterpreter::run(stream, dev, font_unicode_map, font_width_map,
        font_code_bytes_map, font_codespace_map, font_matrix_map,
        font_vertical_metrics_map, font_w2_map, color_space_map,
        form_xobject_map, image_xobject_map, nullptr, 0, &geo.mediabox,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        &ext_gstate_map, nullptr, nullptr, -1, &shading_map, &pattern_map,
        &type3_charproc_map);

    WinExtractedPage extracted;
    extracted.text_trace = dev.take_text_trace();
    extracted.page = dev.finish_page();
    extracted.geo = geo;

    int annotation_paint_order = 0;
    for (const auto& scene_item : extracted.page.scene)
        annotation_paint_order = (std::max)(annotation_paint_order, scene_item.paint_order + 1);

    for (const auto& annotation : annotations) {
        const WinPageAnnotationAppearance* selected =
            &annotation.appearances[static_cast<size_t>(requested_appearance_index)];
        bool mode_fallback = false;
        if (requested_appearance_index != 0 && !selected->present) {
            selected = &annotation.appearances[0];
            mode_fallback = selected->present;
        }

        WinPageSceneItem item;
        item.type = WinSceneItemType::ANNOTATION;
        item.paint_order = annotation_paint_order++;
        item.scene_item_id = item.paint_order;
        item.annotation_obj_id = annotation.object_id;
        item.appearance_obj_id = selected->object_id;
        item.appearance_mode = (selected->present || selected->object_id > 0) ? selected->mode : std::string();
        item.appearance_mode_requested = appearance_mode;
        item.appearance_mode_fallback = mode_fallback;
        item.appearance_raw_dictionary = selected->raw_dictionary;
        item.appearance_resources_dictionary = selected->resources_dictionary;
        item.appearance_decoded_stream = selected->decoded_stream;
        item.appearance_bbox = selected->bbox;
        item.appearance_matrix = selected->matrix;
        item.has_appearance_bbox = selected->has_bbox;
        item.has_appearance_matrix = selected->has_matrix;
        item.appearance_stream_decoded = selected->stream_decoded;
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

        WinPage appearance_page;
        std::vector<WinTextTraceGlyph> appearance_trace;
        bool appearance_invoked = false;
        if (selected->object_id > 0 || selected->state_unresolved) {
            std::array<float, 6> placement{};
            std::string failure;
            if (selected->state_unresolved) {
                failure = "The selected appearance state dictionary has no unique stream matching the annotation's /AS value.";
            } else if (!selected->stream_decoded || selected->decoded_stream.empty()) {
                failure = "The selected appearance stream is unavailable or could not be decoded.";
            } else if (!annotation_appearance_placement(annotation, *selected, placement)) {
                failure = "The annotation rectangle and appearance BBox are missing or degenerate.";
            } else if (!form_xobject_map || form_xobject_map->find(selected->resource_name) == form_xobject_map->end()) {
                failure = "The annotation appearance Form XObject could not be added to the page resource map.";
            } else {
                char matrix_text[256];
                std::snprintf(matrix_text, sizeof(matrix_text), "%.9g %.9g %.9g %.9g %.9g %.9g cm\n",
                    placement[0], placement[1], placement[2], placement[3], placement[4], placement[5]);
                const std::string invocation = "q\n" + std::string(matrix_text) +
                    "/" + selected->resource_name + " Do\nQ\n";
                const std::vector<uint8_t> invocation_stream(invocation.begin(), invocation.end());
                WinTextExtractor appearance_dev;
                appearance_dev.collect_styles = true;
                appearance_dev.begin_page(geo.mediabox.x1 - geo.mediabox.x0,
                                          geo.mediabox.y1 - geo.mediabox.y0);
                WinPdfInterpreter::run(invocation_stream, appearance_dev, font_unicode_map, font_width_map,
                    font_code_bytes_map, font_codespace_map, font_matrix_map, font_vertical_metrics_map,
                    font_w2_map, color_space_map, form_xobject_map, image_xobject_map, nullptr, 0,
                    &geo.mediabox, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                    &ext_gstate_map, nullptr, nullptr, selected->object_id, &shading_map, &pattern_map,
                    &type3_charproc_map);
                appearance_trace = appearance_dev.take_text_trace();
                appearance_page = appearance_dev.finish_page();
                appearance_invoked = true;
                item.appearance_interpreted = true;
            }
            if (!failure.empty()) {
                WinSceneOperatorDiagnostic diagnostic;
                diagnostic.code = "annotation_appearance_not_interpreted";
                diagnostic.operator_name = "Annots";
                diagnostic.message = failure;
                diagnostic.resource_name = selected->mode;
                diagnostic.source_content_obj_id = annotation.object_id;
                extracted.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
            }
        }

        extracted.page.scene.push_back(std::move(item));
        if (appearance_invoked) {
            const int trace_offset = static_cast<int>(extracted.text_trace.size());
            const int scene_order_base = annotation_paint_order;
            int nested_order_count = 0;
            const int invocation_offset = static_cast<int>(extracted.page.scene_invocations.size());
            for (auto& trace : appearance_trace) {
                trace.paint_order += scene_order_base;
                extracted.text_trace.push_back(std::move(trace));
            }
            for (auto& child_item : appearance_page.scene) {
                if (child_item.text_trace_index >= 0) child_item.text_trace_index += trace_offset;
                if (child_item.paint_order >= 0) {
                    child_item.paint_order += scene_order_base;
                    child_item.scene_item_id = child_item.paint_order;
                    nested_order_count = (std::max)(nested_order_count,
                        child_item.paint_order - scene_order_base + 1);
                }
                if (child_item.parent_invocation_id >= 0)
                    child_item.parent_invocation_id += invocation_offset;
                extracted.page.scene.push_back(std::move(child_item));
            }
            for (auto& nested_invocation : appearance_page.scene_invocations) {
                if (nested_invocation.id >= 0) nested_invocation.id += invocation_offset;
                if (nested_invocation.parent_id >= 0) nested_invocation.parent_id += invocation_offset;
                if (nested_invocation.first_paint_order >= 0) nested_invocation.first_paint_order += scene_order_base;
                if (nested_invocation.last_paint_order >= 0) nested_invocation.last_paint_order += scene_order_base;
                extracted.page.scene_invocations.push_back(std::move(nested_invocation));
            }
            annotation_paint_order += nested_order_count;
            if (!appearance_page.scene_operator_diagnostics.empty()) {
                WinSceneOperatorDiagnostic diagnostic;
                diagnostic.code = "annotation_appearance_partial";
                diagnostic.operator_name = "Annots";
                diagnostic.message = "The appearance stream was interpreted, but it contains operators or nested resources that WinnerZ could not fully resolve; see the accompanying scene diagnostics.";
                diagnostic.resource_name = selected->mode;
                diagnostic.source_content_obj_id = selected->object_id;
                extracted.page.scene_operator_diagnostics.push_back(std::move(diagnostic));
                for (auto& nested_diagnostic : appearance_page.scene_operator_diagnostics) {
                    if (nested_diagnostic.source_content_obj_id < 0) nested_diagnostic.source_content_obj_id = selected->object_id;
                    if (nested_diagnostic.resource_name.empty()) nested_diagnostic.resource_name = selected->mode;
                    if (nested_diagnostic.scene_invocation_id >= 0)
                        nested_diagnostic.scene_invocation_id += invocation_offset;
                    extracted.page.scene_operator_diagnostics.push_back(std::move(nested_diagnostic));
                }
            }
        }
    }

    remove_duplicate_text(extracted.page);
    apply_scene_visible_geometry(extracted.page, extracted.geo);
    if (include_trace_ink_geometry) populate_trace_ink_geometry(*this, page_idx, extracted);
    return extracted;
}

WinExtractedPage WinPdfDocument::get_page_scene_data(int page_idx,
                                                    const std::string& appearance_mode,
                                                    bool include_trace_ink_geometry) {
    return get_page_extracted_data(page_idx, appearance_mode, include_trace_ink_geometry);
}

bool WinPdfDocument::get_page_scene_rendered_data(int page_idx,
                                                   float scale,
                                                   const std::array<float, 4>* clip,
                                                   WinPageSceneRenderedData& out,
                                                   std::string* error_message,
                                                   const std::string& appearance_mode) {
    if (scale <= 0.0f) {
        if (error_message) *error_message = "scale must be > 0";
        return false;
    }
    out.extracted = get_page_scene_data(page_idx, appearance_mode, true);
    if (!render_page_preview(page_idx, scale, clip, out.raster, error_message, true)) return false;
    return true;
}

std::string WinPdfDocument::get_page_paragraphs_json(int page_idx, bool sort_output) {
    const WinExtractedPage extracted = get_page_text_data(page_idx);
    const auto input = PageLayoutMode::BuildPageDict(extracted, page_idx, sort_output);
    return ParagraphMode::Build(input).dump();
}

std::string WinPdfDocument::get_page_layout_json(int page_idx, bool sort_output) {
    const WinExtractedPage extracted = get_page_text_data(page_idx);
    const auto input = PageLayoutMode::BuildPageDict(extracted, page_idx, sort_output);
    const auto paragraphs = ParagraphMode::Build(input);
    return PageLayoutMode::Build(input, page_idx, has_structure_tree(), paragraphs).dump();
}

std::string WinPdfDocument::get_page_paragraphs_with_layout_json(int page_idx, bool sort_output) {
    const WinExtractedPage extracted = get_page_text_data(page_idx);
    const auto input = PageLayoutMode::BuildPageDict(extracted, page_idx, sort_output);
    const auto paragraphs = ParagraphMode::Build(input);
    const auto layout = PageLayoutMode::Build(input, page_idx, has_structure_tree(), paragraphs);
    return PageLayoutMode::AttachParagraphMetadata(paragraphs, layout).dump();
}

} // namespace WinExtract
