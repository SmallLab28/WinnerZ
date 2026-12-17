#include "scene_visible_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "glyph_ink_geometry.hpp"
#include "pdf_engine.hpp"

namespace WinExtract {
namespace {

bool finite_rect(const std::array<float, 4>& rect) {
    return std::isfinite(rect[0]) && std::isfinite(rect[1]) &&
           std::isfinite(rect[2]) && std::isfinite(rect[3]);
}

bool finite_matrix(const std::array<float, 6>& matrix) {
    return std::all_of(matrix.begin(), matrix.end(),
                       [](float value) { return std::isfinite(value); });
}

bool intersect_into(std::array<float, 4>& current, const std::array<float, 4>& clip) {
    bool intersects = false;
    current = ink_intersect_rect(current, clip, intersects);
    return intersects;
}

bool clip_path_bounds(const WinSceneClipPath& clip_path, std::array<float, 4>& bounds) {
    bounds = {
        (std::numeric_limits<float>::infinity)(),
        (std::numeric_limits<float>::infinity)(),
        -(std::numeric_limits<float>::infinity)(),
        -(std::numeric_limits<float>::infinity)()
    };
    bool has_point = false;
    for (const auto& segment : clip_path.path) {
        for (const auto& point : segment.points) {
            bounds[0] = (std::min)(bounds[0], point.x);
            bounds[1] = (std::min)(bounds[1], point.y);
            bounds[2] = (std::max)(bounds[2], point.x);
            bounds[3] = (std::max)(bounds[3], point.y);
            has_point = true;
        }
    }
    return has_point;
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

std::array<float, 6> page_matrix(const WinPageGeometry& geo) {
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

    const float user_unit = std::isfinite(geo.user_unit) && geo.user_unit > 0.0f
        ? geo.user_unit : 1.0f;
    std::array<float, 6> matrix = {user_unit, 0, 0, -user_unit, 0, 0};
    matrix = pre_rotate(matrix, -static_cast<float>(rotate));
    const auto crop_page = ink_transform_rect(crop, matrix);
    return concat(matrix, {1, 0, 0, 1, -crop_page[0], -crop_page[1]});
}

} // namespace

SceneVisibleGeometry compute_scene_visible_geometry(
    const WinPageSceneItem& item,
    const std::array<float, 6>& page_matrix_value,
    const std::array<float, 4>& page_bounds) {
    SceneVisibleGeometry out;
    if (!item.has_bbox) return out;

    std::array<float, 4> box = {
        item.bbox.x0, item.bbox.y0, item.bbox.x1, item.bbox.y1
    };
    if (!finite_rect(box) || !finite_matrix(page_matrix_value) || !finite_rect(page_bounds)) {
        out.confidence = "invalid_geometry";
        out.source = "non_finite_bbox_or_page_transform";
        return out;
    }
    if (box[0] > box[2]) std::swap(box[0], box[2]);
    if (box[1] > box[3]) std::swap(box[1], box[3]);
    bool has_clip = false;

    if (item.type == WinSceneItemType::VECTOR_PATH && item.stroke && item.has_line_width) {
        const float scale = item.has_path_source_ctm ? ink_max_scale(item.path_source_ctm) : 1.0f;
        if (!std::isfinite(scale) || !std::isfinite(item.line_width) || item.line_width < 0.0f ||
            !std::isfinite(item.miter_limit)) {
            out.confidence = "invalid_geometry";
            out.source = "invalid_stroke_state";
            return out;
        }
        const float pad = std::max(0.0f, item.line_width) * 0.5f * scale *
            std::max(1.0f, item.miter_limit);
        box[0] -= pad;
        box[1] -= pad;
        box[2] += pad;
        box[3] += pad;
    }

    box = ink_transform_rect(box, page_matrix_value);
    if (!finite_rect(box)) {
        out.confidence = "invalid_geometry";
        out.source = "bbox_transform_overflow";
        return out;
    }
    if (!intersect_into(box, page_bounds)) {
        out.confidence = "clipped_out";
        return out;
    }

    if (item.has_clip_box) {
        const std::array<float, 4> clip_pdf = {
            item.clip_box.x0, item.clip_box.y0, item.clip_box.x1, item.clip_box.y1
        };
        if (!finite_rect(clip_pdf)) {
            out.confidence = "invalid_geometry";
            out.source = "non_finite_clip_box";
            return out;
        }
        const std::array<float, 4> clip = ink_transform_rect(
            {std::min(clip_pdf[0], clip_pdf[2]), std::min(clip_pdf[1], clip_pdf[3]),
             std::max(clip_pdf[0], clip_pdf[2]), std::max(clip_pdf[1], clip_pdf[3])},
            page_matrix_value);
        has_clip = true;
        if (!intersect_into(box, clip)) {
            out.confidence = "clipped_out";
            return out;
        }
    }

    for (const auto& clip_path : item.clip_paths) {
        std::array<float, 4> clip_pdf;
        if (!clip_path_bounds(clip_path, clip_pdf)) {
            if (clip_path.path.empty()) {
                out.confidence = "clipped_out";
                out.source = "empty_clip_path";
                return out;
            }
            out.confidence = "invalid_geometry";
            out.source = "clip_path_has_no_finite_points";
            return out;
        }
        has_clip = true;
        const auto clip_page = ink_transform_rect(clip_pdf, page_matrix_value);
        if (!finite_rect(clip_page)) {
            out.confidence = "invalid_geometry";
            out.source = "clip_path_transform_overflow";
            return out;
        }
        if (!intersect_into(box, clip_page)) {
            out.confidence = "clipped_out";
            return out;
        }
    }

    out.bbox_page = box;
    out.has_bbox = true;
    out.is_exact = false;
    out.confidence = has_clip ? "estimated_after_clip_bounds" : "estimated_from_scene_bbox";
    return out;
}

void apply_scene_visible_geometry(WinPage& page, const WinPageGeometry& geo) {
    const auto matrix = page_matrix(geo);
    const std::array<float, 4> crop = {
        (std::max)(geo.cropbox.x0, geo.mediabox.x0),
        (std::max)(geo.cropbox.y0, geo.mediabox.y0),
        (std::min)(geo.cropbox.x1, geo.mediabox.x1),
        (std::min)(geo.cropbox.y1, geo.mediabox.y1)
    };
    const std::array<float, 4> page_bounds = crop[2] - crop[0] < 1.0f || crop[3] - crop[1] < 1.0f
        ? ink_transform_rect({0, 0, 1, 1}, matrix)
        : ink_transform_rect(crop, matrix);

    for (auto& item : page.scene) {
        if (item.type == WinSceneItemType::TEXT_GLYPH) continue;
        item.visible_bbox_page = {0, 0, 0, 0};
        item.has_visible_bbox_page = false;
        const auto visible = compute_scene_visible_geometry(item, matrix, page_bounds);
        item.visible_bbox_page = visible.bbox_page;
        item.has_visible_bbox_page = visible.has_bbox;
        item.visible_bbox_is_exact = visible.is_exact;
        item.visible_bbox_confidence = visible.confidence;
        item.visible_bbox_source = visible.source;
    }
}

} // namespace WinExtract
