#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>

#include "pdf_engine.hpp"

namespace WinExtract {

struct GlyphInkGeometry {
    std::array<float, 4> ink_bbox_page = {0, 0, 0, 0};
    std::array<float, 4> visible_ink_bbox_page = {0, 0, 0, 0};
    bool has_ink_bbox = false;
    bool has_visible_ink_bbox = false;
    bool ink_bbox_is_exact = false;
    bool visible_ink_bbox_is_exact = false;
    std::string confidence = "unavailable";
    std::string visible_confidence = "unavailable";
    std::string source = "unavailable";
};

inline std::array<float, 2> ink_transform_point(float x, float y,
                                                const std::array<float, 6>& m) {
    return {x * m[0] + y * m[2] + m[4], x * m[1] + y * m[3] + m[5]};
}

inline std::array<float, 4> ink_transform_rect(const std::array<float, 4>& r,
                                                const std::array<float, 6>& m) {
    const std::array<std::array<float, 2>, 4> corners = {{
        {r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]}
    }};
    std::array<float, 4> out = {
        (std::numeric_limits<float>::infinity)(),
        (std::numeric_limits<float>::infinity)(),
        -(std::numeric_limits<float>::infinity)(),
        -(std::numeric_limits<float>::infinity)()
    };
    for (const auto& corner : corners) {
        const auto p = ink_transform_point(corner[0], corner[1], m);
        out[0] = (std::min)(out[0], p[0]);
        out[1] = (std::min)(out[1], p[1]);
        out[2] = (std::max)(out[2], p[0]);
        out[3] = (std::max)(out[3], p[1]);
    }
    return out;
}

inline std::array<float, 4> ink_intersect_rect(const std::array<float, 4>& a,
                                               const std::array<float, 4>& b,
                                               bool& intersects) {
    std::array<float, 4> out = {
        (std::max)(a[0], b[0]), (std::max)(a[1], b[1]),
        (std::min)(a[2], b[2]), (std::min)(a[3], b[3])
    };
    intersects = out[2] >= out[0] && out[3] >= out[1];
    return out;
}

inline float ink_max_scale(const std::array<float, 6>& m) {
    const float aa = m[0] * m[0] + m[1] * m[1];
    const float cc = m[2] * m[2] + m[3] * m[3];
    const float ac = m[0] * m[2] + m[1] * m[3];
    const float largest_eigenvalue = 0.5f * (aa + cc + std::sqrt((std::max)(0.0f,
        (aa - cc) * (aa - cc) + 4.0f * ac * ac)));
    return std::sqrt((std::max)(0.0f, largest_eigenvalue));
}

struct InkBounds {
    bool has = false;
    std::array<float, 4> bbox = {0, 0, 0, 0};
};

inline void ink_bounds_add(InkBounds& bounds, float x, float y) {
    if (!bounds.has) {
        bounds.bbox = {x, y, x, y};
        bounds.has = true;
        return;
    }
    bounds.bbox[0] = (std::min)(bounds.bbox[0], x);
    bounds.bbox[1] = (std::min)(bounds.bbox[1], y);
    bounds.bbox[2] = (std::max)(bounds.bbox[2], x);
    bounds.bbox[3] = (std::max)(bounds.bbox[3], y);
}

inline float ink_cubic(float p0, float p1, float p2, float p3, float t) {
    const float u = 1.0f - t;
    return u * u * u * p0 + 3.0f * u * u * t * p1 +
           3.0f * u * t * t * p2 + t * t * t * p3;
}

inline void ink_cubic_axis_roots(float p0, float p1, float p2, float p3,
                                 float (&roots)[2], int& count) {
    // Solve the quadratic derivative of the cubic Bézier coordinate.
    const float a = 3.0f * (-p0 + 3.0f * p1 - 3.0f * p2 + p3);
    const float b = 6.0f * (p0 - 2.0f * p1 + p2);
    const float c = 3.0f * (p1 - p0);
    count = 0;
    if (std::abs(a) < 1.0e-7f) {
        if (std::abs(b) < 1.0e-7f) return;
        const float t = -c / b;
        if (t > 0.0f && t < 1.0f) roots[count++] = t;
        return;
    }
    const float discriminant = b * b - 4.0f * a * c;
    if (discriminant < 0.0f) return;
    const float root = std::sqrt(discriminant);
    const float t0 = (-b - root) / (2.0f * a);
    const float t1 = (-b + root) / (2.0f * a);
    if (t0 > 0.0f && t0 < 1.0f) roots[count++] = t0;
    if (t1 > 0.0f && t1 < 1.0f && (count == 0 || std::abs(t1 - roots[0]) > 1.0e-6f)) roots[count++] = t1;
}

inline void ink_bounds_add_cubic(InkBounds& bounds,
                                 const std::array<float, 2>& p0,
                                 const std::array<float, 2>& p1,
                                 const std::array<float, 2>& p2,
                                 const std::array<float, 2>& p3) {
    ink_bounds_add(bounds, p0[0], p0[1]);
    ink_bounds_add(bounds, p3[0], p3[1]);
    float roots[2];
    int count = 0;
    ink_cubic_axis_roots(p0[0], p1[0], p2[0], p3[0], roots, count);
    for (int i = 0; i < count; ++i) {
        const float t = roots[i];
        ink_bounds_add(bounds, ink_cubic(p0[0], p1[0], p2[0], p3[0], t),
                       ink_cubic(p0[1], p1[1], p2[1], p3[1], t));
    }
    ink_cubic_axis_roots(p0[1], p1[1], p2[1], p3[1], roots, count);
    for (int i = 0; i < count; ++i) {
        const float t = roots[i];
        ink_bounds_add(bounds, ink_cubic(p0[0], p1[0], p2[0], p3[0], t),
                       ink_cubic(p0[1], p1[1], p2[1], p3[1], t));
    }
}

inline bool ink_outline_page_bounds(const WinGlyphMetric& metric,
                                    const WinTextTraceGlyph& glyph,
                                    const std::array<float, 6>& page_matrix,
                                    std::array<float, 4>& bbox) {
    if (metric.outline.empty() || metric.units_per_em <= 0) return false;
    const float upem = static_cast<float>(metric.units_per_em);
    auto transform_font_point = [&](const Vec2& point) {
        const auto pdf = ink_transform_point(point.x / upem, point.y / upem, glyph.glyph_matrix);
        return ink_transform_point(pdf[0], pdf[1], page_matrix);
    };
    InkBounds bounds;
    std::array<float, 2> current = {0, 0};
    std::array<float, 2> subpath_start = {0, 0};
    bool has_current = false;
    for (const auto& segment : metric.outline) {
        if (segment.op == 'M' && !segment.points.empty()) {
            current = transform_font_point(segment.points.front());
            subpath_start = current;
            has_current = true;
            ink_bounds_add(bounds, current[0], current[1]);
        } else if (segment.op == 'L' && !segment.points.empty()) {
            const auto end = transform_font_point(segment.points.front());
            if (has_current) ink_bounds_add(bounds, current[0], current[1]);
            ink_bounds_add(bounds, end[0], end[1]);
            current = end;
            has_current = true;
        } else if (segment.op == 'C' && segment.points.size() >= 3) {
            const auto c1 = transform_font_point(segment.points[0]);
            const auto c2 = transform_font_point(segment.points[1]);
            const auto end = transform_font_point(segment.points[2]);
            if (!has_current) {
                current = end;
                subpath_start = current;
                has_current = true;
                ink_bounds_add(bounds, current[0], current[1]);
            } else {
                ink_bounds_add_cubic(bounds, current, c1, c2, end);
                current = end;
            }
        } else if (segment.op == 'Z' && has_current) {
            ink_bounds_add(bounds, subpath_start[0], subpath_start[1]);
            current = subpath_start;
        }
    }
    if (!bounds.has) return false;
    bbox = bounds.bbox;
    return true;
}

inline GlyphInkGeometry compute_glyph_ink_geometry(
    const WinTextTraceGlyph& glyph,
    const WinGlyphMetric& metric,
    const std::array<float, 6>& page_matrix,
    const std::array<float, 4>& page_bounds) {
    GlyphInkGeometry out;
    if (glyph.text_render_mode == 3 || glyph.text_render_mode == 7) {
        out.confidence = "no_paint";
        out.visible_confidence = "no_paint";
        return out;
    }
    if (!metric.available || metric.units_per_em <= 0) return out;

    const bool has_tight_outline = metric.has_outline &&
        ink_outline_page_bounds(metric, glyph, page_matrix, out.ink_bbox_page);
    if (!has_tight_outline) {
        const float upem = static_cast<float>(metric.units_per_em);
        const std::array<float, 4> font_box = {
            metric.bbox.x0 / upem, metric.bbox.y0 / upem,
            metric.bbox.x1 / upem, metric.bbox.y1 / upem
        };
        const auto pdf_box = ink_transform_rect(font_box, glyph.glyph_matrix);
        out.ink_bbox_page = ink_transform_rect(pdf_box, page_matrix);
    }

    const bool stroke_text = glyph.text_render_mode == 1 || glyph.text_render_mode == 2 ||
                             glyph.text_render_mode == 5 || glyph.text_render_mode == 6;
    if (stroke_text) {
        const float stroke_pad = std::max(0.0f, glyph.stroke_line_width) * 0.5f *
            ink_max_scale(glyph.ctm) * ink_max_scale(page_matrix) *
            (std::max)(1.0f, glyph.stroke_miter_limit);
        out.ink_bbox_page[0] -= stroke_pad;
        out.ink_bbox_page[1] -= stroke_pad;
        out.ink_bbox_page[2] += stroke_pad;
        out.ink_bbox_page[3] += stroke_pad;
    }

    out.has_ink_bbox = true;
    out.source = has_tight_outline
        ? (metric.from_embedded_font ? "embedded_font_outline" : "substitute_font_outline")
        : "font_metrics";
    out.ink_bbox_is_exact = has_tight_outline && metric.from_embedded_font && !stroke_text;
    out.confidence = out.ink_bbox_is_exact ? "exact" : "estimated";

    out.visible_ink_bbox_page = out.ink_bbox_page;
    out.has_visible_ink_bbox = true;
    bool used_clip = false;
    bool intersects = true;

    const auto page_clipped = ink_intersect_rect(out.visible_ink_bbox_page, page_bounds, intersects);
    if (!intersects) {
        out.has_visible_ink_bbox = false;
        out.visible_confidence = "clipped_out";
        return out;
    }
    if (page_clipped != out.visible_ink_bbox_page) used_clip = true;
    out.visible_ink_bbox_page = page_clipped;

    if (glyph.has_clip_box) {
        const auto clip_page = ink_transform_rect(
            {glyph.clip_box.x0, glyph.clip_box.y0, glyph.clip_box.x1, glyph.clip_box.y1}, page_matrix);
        out.visible_ink_bbox_page = ink_intersect_rect(out.visible_ink_bbox_page, clip_page, intersects);
        used_clip = true;
        if (!intersects) {
            out.has_visible_ink_bbox = false;
            out.visible_confidence = "clipped_out";
            return out;
        }
    }

    for (const auto& clip_path : glyph.clip_paths) {
        float x0 = (std::numeric_limits<float>::infinity)();
        float y0 = (std::numeric_limits<float>::infinity)();
        float x1 = -(std::numeric_limits<float>::infinity)();
        float y1 = -(std::numeric_limits<float>::infinity)();
        bool has_point = false;
        for (const auto& segment : clip_path.path) {
            for (const auto& point : segment.points) {
                x0 = (std::min)(x0, point.x); y0 = (std::min)(y0, point.y);
                x1 = (std::max)(x1, point.x); y1 = (std::max)(y1, point.y);
                has_point = true;
            }
        }
        if (!has_point) continue;
        const auto clip_page = ink_transform_rect({x0, y0, x1, y1}, page_matrix);
        out.visible_ink_bbox_page = ink_intersect_rect(out.visible_ink_bbox_page, clip_page, intersects);
        used_clip = true;
        if (!intersects) {
            out.has_visible_ink_bbox = false;
            out.visible_confidence = "clipped_out";
            return out;
        }
    }

    out.visible_confidence = used_clip ? "estimated" : out.confidence;
    out.visible_ink_bbox_is_exact = !used_clip && out.ink_bbox_is_exact;
    return out;
}

} // namespace WinExtract
