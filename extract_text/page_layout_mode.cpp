#include "page_layout_mode.hpp"
#include "pdf_engine.hpp"
#include "paragraph_mode.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace WinExtract::PageLayoutMode {
namespace {

using Matrix = std::array<double, 6>;

Matrix Multiply(const Matrix& left, const Matrix& right) {
    return {
        left[0] * right[0] + left[1] * right[2],
        left[0] * right[1] + left[1] * right[3],
        left[2] * right[0] + left[3] * right[2],
        left[2] * right[1] + left[3] * right[3],
        left[4] * right[0] + left[5] * right[2] + right[4],
        left[4] * right[1] + left[5] * right[3] + right[5]
    };
}

std::array<double, 2> TransformPoint(double x, double y, const Matrix& matrix) {
    return {x * matrix[0] + y * matrix[2] + matrix[4],
            x * matrix[1] + y * matrix[3] + matrix[5]};
}

Matrix PageMatrix(const WinPageGeometry& geometry) {
    double x0 = (std::max)(geometry.cropbox.x0, geometry.mediabox.x0);
    double y0 = (std::max)(geometry.cropbox.y0, geometry.mediabox.y0);
    double x1 = (std::min)(geometry.cropbox.x1, geometry.mediabox.x1);
    double y1 = (std::min)(geometry.cropbox.y1, geometry.mediabox.y1);
    if (x1 - x0 < 1.0 || y1 - y0 < 1.0) { x0 = 0.0; y0 = 0.0; x1 = 1.0; y1 = 1.0; }

    int rotation = geometry.rotate;
    if (rotation < 0) rotation = 360 - ((-rotation) % 360);
    if (rotation >= 360) rotation %= 360;
    rotation = 90 * ((rotation + 45) / 90);
    if (rotation >= 360) rotation = 0;

    constexpr double kPi = 3.14159265358979323846;
    const double radians = -static_cast<double>(rotation) * kPi / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    const Matrix rotate_then_flip = Multiply(
        {cosine, sine, -sine, cosine, 0.0, 0.0},
        {1.0, 0.0, 0.0, -1.0, 0.0, 0.0});
    const std::array<std::array<double, 2>, 4> corners = {{{x0, y0}, {x0, y1}, {x1, y0}, {x1, y1}}};
    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    for (const auto& corner : corners) {
        const auto point = TransformPoint(corner[0], corner[1], rotate_then_flip);
        min_x = (std::min)(min_x, point[0]);
        min_y = (std::min)(min_y, point[1]);
    }
    return Multiply(rotate_then_flip, {1.0, 0.0, 0.0, 1.0, -min_x, -min_y});
}

std::array<double, 4> TransformRect(const Rect& rect, const Matrix& matrix) {
    const std::array<std::array<double, 2>, 4> corners = {{{rect.x0, rect.y0}, {rect.x0, rect.y1},
                                                            {rect.x1, rect.y0}, {rect.x1, rect.y1}}};
    std::array<double, 4> out = {std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity()};
    for (const auto& corner : corners) {
        const auto point = TransformPoint(corner[0], corner[1], matrix);
        out[0] = (std::min)(out[0], point[0]);
        out[1] = (std::min)(out[1], point[1]);
        out[2] = (std::max)(out[2], point[0]);
        out[3] = (std::max)(out[3], point[1]);
    }
    return out;
}

std::string Utf8(int codepoint) {
    std::string out;
    if (codepoint <= 0 || codepoint > 0x10FFFF) return out;
    const uint32_t cp = static_cast<uint32_t>(codepoint);
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

int CharacterFlags(const WinChar& ch) {
    return (ch.is_italic ? 2 : 0) | (ch.is_serif ? 4 : 0) |
           (ch.is_mono ? 8 : 0) | (ch.is_bold ? 16 : 0);
}

bool SameSpanStyle(const WinChar& left, const WinChar& right) {
    return left.font_name == right.font_name && std::abs(left.size - right.size) <= 0.01f &&
           left.color == right.color && left.is_bold == right.is_bold &&
           left.is_italic == right.is_italic && left.is_serif == right.is_serif &&
           left.is_mono == right.is_mono && left.bidi == right.bidi &&
           left.is_synthetic == right.is_synthetic;
}

std::array<double, 4> CharBounds(const WinChar& ch, const Matrix& matrix) {
    const std::array<std::array<double, 2>, 4> points = {{{ch.quad.ul.x, ch.quad.ul.y},
        {ch.quad.ur.x, ch.quad.ur.y}, {ch.quad.ll.x, ch.quad.ll.y}, {ch.quad.lr.x, ch.quad.lr.y}}};
    std::array<double, 4> out = {std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity()};
    for (const auto& point : points) {
        const auto transformed = TransformPoint(point[0], point[1], matrix);
        out[0] = (std::min)(out[0], transformed[0]);
        out[1] = (std::min)(out[1], transformed[1]);
        out[2] = (std::max)(out[2], transformed[0]);
        out[3] = (std::max)(out[3], transformed[1]);
    }
    return out;
}

double Number(const Json& value, double fallback = 0.0) {
    if (!value.is_number()) return fallback;
    const double result = value.get<double>();
    return std::isfinite(result) ? result : fallback;
}

double Median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    return values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) * 0.5;
}

std::array<double, 4> BBox(const Json& value, const std::array<double, 4>& fallback = {0, 0, 0, 0}) {
    if (!value.is_array() || value.size() != 4) return fallback;
    std::array<double, 4> result{};
    for (size_t i = 0; i < 4; ++i) result[i] = Number(value[i], fallback[i]);
    return result;
}

double Width(const Json& bbox) {
    const auto box = BBox(bbox);
    return std::max(0.0, box[2] - box[0]);
}

std::string SpanText(const Json& span) {
    if (span.is_object() && span.contains("text") && span["text"].is_string())
        return span["text"].get<std::string>();
    std::string text;
    if (span.is_object() && span.contains("chars") && span["chars"].is_array()) {
        for (const auto& ch : span["chars"]) {
            if (ch.is_object() && ch.contains("c") && ch["c"].is_string()) text += ch["c"].get<std::string>();
        }
    }
    return text;
}

std::string LineKey(const Json& lines) {
    std::string key;
    if (!lines.is_array()) return key;
    for (const auto& line : lines) {
        if (!key.empty()) key.push_back(';');
        key += std::to_string(line.value("block_no", -1));
        key.push_back(':');
        key += std::to_string(line.value("line_no", -1));
    }
    return key;
}

Json SafeChars(const Json& chars) {
    if (!chars.is_array()) return Json::array();
    Json result = chars;
    for (auto& ch : result) {
        if (!ch.is_object()) continue;
        if (!ch.contains("text_trace_index") || !ch["text_trace_index"].is_number_integer() ||
            ch["text_trace_index"].get<int>() < 0) ch["text_trace_index"] = nullptr;
    }
    return result;
}

Json MakeLineNodes(const Json& candidate_lines, const std::string& parent_id,
                   bool tag_available, bool tag_unknown) {
    Json result = Json::array();
    if (!candidate_lines.is_array()) return result;
    for (size_t line_order = 0; line_order < candidate_lines.size(); ++line_order) {
        const Json& line = candidate_lines[line_order];
        const std::string line_id = parent_id + "-l-" + std::to_string(line_order);
        Json runs = Json::array();
        const Json spans = line.value("runs", Json::array());
        if (spans.is_array()) {
            for (size_t run_order = 0; run_order < spans.size(); ++run_order) {
                const Json& run = spans[run_order];
                Json run_bbox = run.value("bbox", line.value("bbox", Json::array()));
                runs.push_back({
                    {"id", line_id + "-r-" + std::to_string(run_order)},
                    {"parent_id", line_id}, {"order", run_order},
                    {"text", SpanText(run)}, {"bbox", run_bbox},
                    {"font", run.value("font", Json(nullptr))},
                    {"size", run.value("size", Json(nullptr))},
                    {"color", run.value("color", Json(nullptr))},
                    {"flags", run.value("flags", Json(nullptr))},
                    {"chars", SafeChars(run.value("chars", Json::array()))},
                    {"role", tag_available ? "unknown" : "text_run"},
                    {"confidence", (tag_available || tag_unknown) ? 0.0 : 1.0}
                });
            }
        }
        result.push_back({
            {"id", line_id}, {"parent_id", parent_id}, {"order", line_order},
            {"text", line.value("text", std::string())},
            {"bbox", line.value("bbox", Json::array())},
            {"block_no", line.value("block_no", Json(nullptr))},
            {"line_no", line.value("line_no", Json(nullptr))},
            {"baseline", line.value("baseline_origin", line.value("baseline", Json(nullptr)))},
            {"direction", line.value("direction", line.value("dir", Json::array({1.0, 0.0})))},
            {"wmode", line.value("wmode", 0)}, {"runs", std::move(runs)},
            {"role", tag_available ? "unknown" : "line"},
            {"confidence", (tag_available || tag_unknown) ? 0.0 : 0.8}
        });
    }
    return result;
}

struct Column {
    double anchor = 0.0;
    std::array<double, 4> base_bbox = {0, 0, 0, 0};
    std::array<double, 4> bbox = {0, 0, 0, 0};
    std::vector<Json> candidates;
    std::vector<double> scores;
};

} // namespace

Json BuildPageDict(const WinExtractedPage& extracted, int page_index, bool sort_output) {
    const Matrix matrix = PageMatrix(extracted.geo);
    // Match the page dictionary geometry contract: the transform is based on
    // CropBox∩MediaBox, while reported dimensions come from the original CropBox.
    const auto page_bounds = TransformRect(extracted.geo.cropbox, matrix);

    std::vector<const WinBlock*> blocks;
    blocks.reserve(extracted.page.blocks.size());
    for (const auto& block : extracted.page.blocks) blocks.push_back(&block);
    if (sort_output) {
        std::stable_sort(blocks.begin(), blocks.end(), [&](const WinBlock* left, const WinBlock* right) {
            const auto a = TransformRect(left->bbox, matrix);
            const auto b = TransformRect(right->bbox, matrix);
            const double ya = std::round(a[3] / 2.0) * 2.0;
            const double yb = std::round(b[3] / 2.0) * 2.0;
            if (ya != yb) return ya < yb;
            return a[0] < b[0];
        });
    }

    Json output = {
        {"page_num", page_index},
        {"width", (std::max)(0.0, page_bounds[2] - page_bounds[0])},
        {"height", (std::max)(0.0, page_bounds[3] - page_bounds[1])},
        {"blocks", Json::array()}
    };
    for (const WinBlock* block : blocks) {
        Json block_json = {
            {"type", block->type == BlockType::TEXT ? 0 : 1},
            {"bbox", TransformRect(block->bbox, matrix)}
        };
        if (block->type != BlockType::TEXT) {
            output["blocks"].push_back(std::move(block_json));
            continue;
        }

        block_json["lines"] = Json::array();
        for (const auto& line : block->lines) {
            Json line_json = {
                {"bbox", TransformRect(line.bbox, matrix)},
                {"wmode", line.wmode}, {"spans", Json::array()}
            };
            const auto direction_point = TransformPoint(line.dir.x, line.dir.y, matrix);
            const auto origin_point = TransformPoint(0.0, 0.0, matrix);
            line_json["dir"] = {direction_point[0] - origin_point[0],
                                direction_point[1] - origin_point[1]};

            size_t char_index = 0;
            while (char_index < line.chars.size()) {
                const WinChar& first = line.chars[char_index];
                size_t end = char_index + 1;
                while (end < line.chars.size() && SameSpanStyle(first, line.chars[end])) ++end;

                Json span_json = {
                    {"text", ""}, {"font", first.font_name}, {"size", first.size},
                    {"ascender", first.ascender}, {"descender", first.descender},
                    {"color", first.color}, {"flags", CharacterFlags(first)},
                    {"bidi", first.bidi},
                    {"chars", Json::array()}
                };
                std::array<double, 4> span_bounds = {std::numeric_limits<double>::infinity(),
                    std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                    -std::numeric_limits<double>::infinity()};
                bool has_span_bounds = false;
                for (size_t index = char_index; index < end; ++index) {
                    const WinChar& ch = line.chars[index];
                    const std::string character = Utf8(ch.c);
                    span_json["text"].get_ref<std::string&>() += character;
                    const auto bounds = CharBounds(ch, matrix);
                    if (!has_span_bounds) { span_bounds = bounds; has_span_bounds = true; }
                    else {
                        span_bounds[0] = (std::min)(span_bounds[0], bounds[0]);
                        span_bounds[1] = (std::min)(span_bounds[1], bounds[1]);
                        span_bounds[2] = (std::max)(span_bounds[2], bounds[2]);
                        span_bounds[3] = (std::max)(span_bounds[3], bounds[3]);
                    }
                    const auto char_origin = TransformPoint(ch.origin.x, ch.origin.y, matrix);
                    span_json["chars"].push_back({
                        {"c", character}, {"u", ch.c},
                        {"origin", {char_origin[0], char_origin[1]}}, {"bbox", bounds},
                        {"bidi", ch.bidi}, {"wmode", line.wmode},
                        {"flags", CharacterFlags(ch)},
                        {"text_trace_index", ch.text_trace_index >= 0
                            ? Json(ch.text_trace_index) : Json(nullptr)}
                    });
                }
                span_json["bbox"] = has_span_bounds ? Json(span_bounds) : Json::array({0, 0, 0, 0});
                if (char_index < end) {
                    const auto span_origin = TransformPoint(first.origin.x, first.origin.y, matrix);
                    span_json["origin"] = {span_origin[0], span_origin[1]};
                }
                line_json["spans"].push_back(std::move(span_json));
                char_index = end;
            }
            block_json["lines"].push_back(std::move(line_json));
        }
        output["blocks"].push_back(std::move(block_json));
    }
    return output;
}

Json Build(const Json& page_dict, int page_index,
           std::optional<bool> tagged_structure,
           const Json& paragraph_candidates) {
    const double page_width_raw = Number(page_dict.value("width", Json(0.0)));
    const double page_height_raw = Number(page_dict.value("height", Json(0.0)));
    const std::array<double, 4> page_bbox = {0.0, 0.0, page_width_raw, page_height_raw};
    const double page_width = std::max(1.0, page_width_raw);
    std::vector<Json> raw_lines;
    std::vector<double> font_sizes;
    const Json blocks = page_dict.value("blocks", Json::array());
    for (size_t block_no = 0; blocks.is_array() && block_no < blocks.size(); ++block_no) {
        const Json& block = blocks[block_no];
        if (block.value("type", 0) != 0) continue;
        const Json lines = block.value("lines", Json::array());
        for (size_t line_no = 0; lines.is_array() && line_no < lines.size(); ++line_no) {
            const Json& line = lines[line_no];
            const Json bbox = line.value("bbox", Json::array());
            if (!bbox.is_array() || bbox.size() != 4) continue;
            const Json spans = line.value("spans", Json::array());
            std::string text;
            Json baseline = Json::array();
            for (const auto& span : spans) {
                text += SpanText(span);
                if (baseline.empty() && span.is_object() && span.contains("origin") && span["origin"].is_array())
                    baseline = span["origin"];
                const double size = Number(span.value("size", Json(0.0)));
                if (size > 0.0) font_sizes.push_back(size);
            }
            while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
            if (text.find_first_not_of(" \t\r\n") == std::string::npos) continue;
            if (baseline.size() < 2) baseline = Json::array({bbox[0], bbox[3]});
            raw_lines.push_back({
                {"text", text}, {"bbox", bbox}, {"block_no", block_no}, {"line_no", line_no},
                {"baseline", baseline}, {"direction", line.value("dir", Json::array({1.0, 0.0}))},
                {"wmode", line.value("wmode", 0)}, {"runs", spans}
            });
        }
    }

    const double typical_font = font_sizes.empty() ? 10.0 : Median(font_sizes);
    const double span_width_threshold = page_width * 0.70;
    const double x_tolerance = std::max(8.0, std::min(36.0, typical_font * 2.75));
    std::vector<Json> sorted_lines = raw_lines;
    std::stable_sort(sorted_lines.begin(), sorted_lines.end(), [](const Json& a, const Json& b) {
        return BBox(a["bbox"])[0] < BBox(b["bbox"])[0];
    });
    struct AnchorCluster { double anchor; std::vector<Json> lines; };
    std::vector<AnchorCluster> clusters;
    for (const auto& line : sorted_lines) {
        const auto box = BBox(line["bbox"]);
        const double width = box[2] - box[0];
        if (width < typical_font * 2.0 || width >= span_width_threshold) continue;
        auto found = clusters.end();
        for (auto it = clusters.begin(); it != clusters.end(); ++it)
            if (found == clusters.end() || std::abs(it->anchor - box[0]) < std::abs(found->anchor - box[0])) found = it;
        if (found == clusters.end() || std::abs(found->anchor - box[0]) > x_tolerance) {
            clusters.push_back({box[0], {line}});
        } else {
            found->lines.push_back(line);
            std::vector<double> anchors;
            for (const auto& member : found->lines) anchors.push_back(BBox(member["bbox"])[0]);
            found->anchor = Median(std::move(anchors));
        }
    }
    const size_t minimum_cluster_size = std::max<size_t>(3, static_cast<size_t>(std::ceil(raw_lines.size() * 0.08)));
    std::vector<AnchorCluster> significant;
    for (auto& cluster : clusters) if (cluster.lines.size() >= minimum_cluster_size) significant.push_back(std::move(cluster));
    const bool column_structure_known = !significant.empty();
    if (significant.empty()) {
        std::vector<Json> fallback;
        std::vector<double> anchors;
        for (const auto& line : raw_lines) if (Width(line["bbox"]) < span_width_threshold) {
            fallback.push_back(line); anchors.push_back(BBox(line["bbox"])[0]);
        }
        if (!fallback.empty()) significant.push_back({Median(std::move(anchors)), std::move(fallback)});
    }
    std::sort(significant.begin(), significant.end(), [](const AnchorCluster& a, const AnchorCluster& b) {
        return a.anchor < b.anchor;
    });
    std::vector<Column> columns;
    for (const auto& cluster : significant) {
        Column column; column.anchor = cluster.anchor;
        column.base_bbox = {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                            -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
        for (const auto& line : cluster.lines) {
            const auto b = BBox(line["bbox"]);
            column.base_bbox[0] = std::min(column.base_bbox[0], b[0]);
            column.base_bbox[1] = std::min(column.base_bbox[1], b[1]);
            column.base_bbox[2] = std::max(column.base_bbox[2], b[2]);
            column.base_bbox[3] = std::max(column.base_bbox[3], b[3]);
        }
        column.bbox = column.base_bbox;
        columns.push_back(std::move(column));
    }
    if (columns.empty()) columns.push_back({0.0, page_bbox, page_bbox, {}, {}});

    std::vector<Json> candidates;
    std::set<std::pair<int, int>> covered;
    if (paragraph_candidates.is_array()) for (const auto& paragraph : paragraph_candidates) {
        const Json lines = paragraph.value("lines", Json::array());
        for (const auto& line : lines) covered.emplace(line.value("block_no", -1), line.value("line_no", -1));
        candidates.push_back({
            {"text", paragraph.value("text", std::string())}, {"bbox", paragraph.value("bbox", Json::array())},
            {"block_no", paragraph.value("block_no", -1)}, {"classification", "paragraph_candidate"},
            {"confidence", paragraph.value("confidence", Json(0.0))},
            {"line_gaps", paragraph.value("line_gaps", Json::array())}, {"lines", lines}
        });
    }
    for (const auto& line : raw_lines) {
        if (covered.count({line["block_no"].get<int>(), line["line_no"].get<int>()})) continue;
        candidates.push_back({{"text", line["text"]}, {"bbox", line["bbox"]}, {"block_no", line["block_no"]},
            {"classification", "unknown"}, {"confidence", 0.0}, {"line_gaps", Json::array()},
            {"lines", Json::array({line})}});
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Json& a, const Json& b) {
        const auto x = BBox(a["bbox"]), y = BBox(b["bbox"]);
        return x[1] < y[1] || (x[1] == y[1] && x[0] < y[0]);
    });

    std::vector<Json> spanning;
    for (const auto& candidate : candidates) {
        const auto box = BBox(candidate["bbox"]);
        const double width = std::max(0.0, box[2] - box[0]);
        if (columns.size() > 1 && width >= span_width_threshold) { spanning.push_back(candidate); continue; }
        const double center = (box[0] + box[2]) * 0.5;
        size_t best_index = 0;
        double best_score = -std::numeric_limits<double>::infinity();
        for (size_t index = 0; index < columns.size(); ++index) {
            const auto& cb = columns[index].base_bbox;
            const double overlap = std::max(0.0, std::min(box[2], cb[2]) - std::max(box[0], cb[0]));
            const double shorter = std::min(width, std::max(0.0, cb[2] - cb[0]));
            const double overlap_ratio = shorter > 0.0 ? overlap / shorter : 0.0;
            const double col_center = (cb[0] + cb[2]) * 0.5;
            const double score = 2.0 * overlap_ratio - std::abs(center - col_center) / page_width;
            if (score > best_score) { best_score = score; best_index = index; }
        }
        Column& column = columns[best_index];
        column.candidates.push_back(candidate);
        column.scores.push_back(std::max(0.2, std::min(0.8, 0.35 + best_score * 0.25)));
        column.bbox = {std::min(column.bbox[0], box[0]), std::min(column.bbox[1], box[1]),
                       std::max(column.bbox[2], box[2]), std::max(column.bbox[3], box[3])};
    }

    const bool tag_available = tagged_structure.value_or(false);
    const bool tag_unknown = !tagged_structure.has_value();
    const std::string source = tag_available ? "tagged_structure_unmapped" :
        (tag_unknown ? "unknown" : "geometric_inference");
    const bool layout_unknown = !column_structure_known;
    const double reading_confidence = (tag_available || tag_unknown || layout_unknown) ? 0.0 :
        (columns.size() < 2 ? 0.35 : 0.55);

    Json output_columns = Json::array();
    for (size_t column_no = 0; column_no < columns.size(); ++column_no) {
        Column& column = columns[column_no];
        std::stable_sort(column.candidates.begin(), column.candidates.end(), [](const Json& a, const Json& b) {
            const auto x = BBox(a["bbox"]), y = BBox(b["bbox"]);
            return x[1] < y[1] || (x[1] == y[1] && x[0] < y[0]);
        });
        Json paragraph_nodes = Json::array();
        for (size_t order = 0; order < column.candidates.size(); ++order) {
            const Json& candidate = column.candidates[order];
            const std::string paragraph_id = "p-" + std::to_string(order);
            const Json lines = MakeLineNodes(candidate.value("lines", Json::array()), paragraph_id,
                                             tag_available, tag_unknown);
            paragraph_nodes.push_back({
                {"id", paragraph_id}, {"parent_id", "column-" + std::to_string(column_no)}, {"order", order},
                {"text", candidate.value("text", std::string())}, {"bbox", candidate.value("bbox", Json::array())},
                {"classification", tag_available ? "unknown" : candidate.value("classification", std::string("unknown"))},
                {"line_gaps", candidate.value("line_gaps", Json::array())}, {"lines", lines},
                {"confidence", (tag_available || tag_unknown) ? 0.0 : Number(candidate.value("confidence", Json(0.0)))}
            });
        }
        const bool order_known = !(tag_available || tag_unknown || layout_unknown);
        output_columns.push_back({
            {"id", "column-" + std::to_string(column_no)}, {"parent_id", "region-0"},
            {"order", order_known ? Json(column_no) : Json(nullptr)},
            {"bbox", column.bbox}, {"classification", order_known ? "column_candidate" : "unknown"},
            {"confidence", order_known ? (column.scores.empty() ? 0.35 : Median(column.scores)) : 0.0},
            {"paragraphs", paragraph_nodes}
        });
    }

    Json spanning_blocks = Json::array();
    for (size_t index = 0; index < spanning.size(); ++index) {
        const Json& candidate = spanning[index];
        const std::string id = "spanning-" + std::to_string(index);
        spanning_blocks.push_back({
            {"id", id}, {"parent_id", "region-0"}, {"order", index},
            {"bbox", candidate.value("bbox", Json::array())}, {"block_no", candidate.value("block_no", -1)},
            {"text", candidate.value("text", std::string())},
            {"line_gaps", candidate.value("line_gaps", Json::array())},
            {"lines", MakeLineNodes(candidate.value("lines", Json::array()), id, tag_available, tag_unknown)},
            {"classification", "unknown"},
            {"confidence", (tag_available || tag_unknown) ? 0.0 : 0.35}
        });
    }

    Json unknowns;
    if (tag_available) unknowns = Json::array({"tagged structure is present but cannot yet be mapped to glyphs"});
    else if (tag_unknown) unknowns = Json::array({"tagged-structure availability is unknown"});
    else if (layout_unknown) unknowns = Json::array({"no repeated line anchors; column structure is unknown"});
    else unknowns = Json::array({"paragraphs and columns are geometric candidates, not source semantics"});
    return {
        {"layout_version", 1}, {"page_index", page_index},
        {"coordinate_space", "cropped page coordinates, origin at top-left"},
        {"structure_tree_present", tagged_structure ? Json(*tagged_structure) : Json(nullptr)},
        {"structure_source", source}, {"reading_order_confidence", reading_confidence},
        {"unknowns", unknowns},
        {"regions", Json::array({{
            {"id", "region-0"}, {"parent_id", nullptr}, {"order", 0}, {"bbox", page_bbox},
            {"classification", "page"}, {"confidence", 1.0}, {"columns", output_columns},
            {"spanning_blocks", spanning_blocks}
        }})}
    };
}

Json AttachParagraphMetadata(const Json& paragraphs, const Json& layout) {
    struct Metadata { Json item; Json region_id; Json column_id; double column_confidence=0.0; std::string kind="unknown"; bool spans_columns=false; };
    std::unordered_map<std::string, Metadata> by_lines;
    const Json regions = layout.value("regions", Json::array());
    for (const auto& region : regions) {
        const Json columns = region.value("columns", Json::array());
        for (const auto& column : columns) for (const auto& item : column.value("paragraphs", Json::array())) {
            const std::string key = LineKey(item.value("lines", Json::array()));
            if (!key.empty()) by_lines[key] = {item, region.value("id", Json(nullptr)), column.value("id", Json(nullptr)),
                Number(column.value("confidence", Json(0.0))), "column_paragraph", false};
        }
        for (const auto& item : region.value("spanning_blocks", Json::array())) {
            const std::string key = LineKey(item.value("lines", Json::array()));
            if (!key.empty()) by_lines[key] = {item, region.value("id", Json(nullptr)), nullptr, 0.0,
                "spanning_block", columns.size() > 1};
        }
    }
    Json result = Json::array();
    const Json input = paragraphs.is_array() ? paragraphs : Json::array();
    const std::string source = layout.value("structure_source", std::string("unknown"));
    const double reading_confidence = Number(layout.value("reading_order_confidence", Json(0.0)));
    for (size_t order = 0; order < input.size(); ++order) {
        Json paragraph = input[order];
        const auto found = by_lines.find(LineKey(paragraph.value("lines", Json::array())));
        const Metadata* metadata = found == by_lines.end() ? nullptr : &found->second;
        const Json item = metadata ? metadata->item : Json::object();
        const Json parent_id = item.value("parent_id", Json(nullptr));
        const Json item_id = item.value("id", Json(nullptr));
        paragraph["id"] = parent_id.is_string() && item_id.is_string()
            ? Json(parent_id.get<std::string>() + "/" + item_id.get<std::string>())
            : Json("paragraph-" + std::to_string(order));
        paragraph["parent_id"] = parent_id;
        paragraph["region_id"] = metadata ? metadata->region_id : Json(nullptr);
        paragraph["column_id"] = metadata ? metadata->column_id : Json(nullptr);
        paragraph["spans_columns"] = metadata && metadata->spans_columns;
        paragraph["layout_kind"] = metadata ? metadata->kind : "unknown";
        paragraph["order"] = item.value("order", Json(nullptr));
        paragraph["reading_order_scope"] = parent_id;
        paragraph["reading_order_confidence"] = reading_confidence;
        paragraph["layout_classification"] = item.value("classification", std::string("unknown"));
        paragraph["layout_confidence"] = Number(item.value("confidence", Json(0.0)));
        paragraph["column_confidence"] = metadata ? metadata->column_confidence : 0.0;
        paragraph["layout_source"] = source;
        result.push_back(std::move(paragraph));
    }
    return result;
}

Json BuildParagraphsWithMetadata(const Json& page_dict, int page_index,
                                 std::optional<bool> tagged_structure) {
    const Json paragraphs = ParagraphMode::Build(page_dict);
    const Json layout = Build(page_dict, page_index, tagged_structure, paragraphs);
    return AttachParagraphMetadata(paragraphs, layout);
}

} // namespace WinExtract::PageLayoutMode
