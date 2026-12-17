#include "paragraph_mode.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
namespace WinExtract {
namespace ParagraphMode {

constexpr double kLineGapTolerance = 5.0;
// Allow only tiny serialization/float-rounding noise; font sizes must match.
constexpr double kFontSizeTolerance = 0.01;

struct LineRecord {
    std::string text;
    std::array<double, 4> bbox{};
    double baseline = 0.0;
    double inline_start = 0.0;
    double inline_end = 0.0;
    double line_height = 0.0;
    std::array<double, 2> direction{1.0, 0.0};
    int wmode = 0;
    int block_no = 0;
    int line_no = 0;
    std::array<double, 2> baseline_origin{};
    Json runs = Json::array();
    Json font_signature = Json::array();
    double font_style_confidence = 0.0;
};

struct DirectionGroup {
    std::array<double, 2> direction{1.0, 0.0};
    int wmode = 0;
    std::vector<LineRecord> lines;
};

double NumberAt(const Json& value, size_t index, double fallback = 0.0) {
    if (!value.is_array() || index >= value.size() || !value[index].is_number()) return fallback;
    const double result = value[index].get<double>();
    return std::isfinite(result) ? result : fallback;
}

double Median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2) return values[middle];
    return (values[middle - 1] + values[middle]) * 0.5;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF) return;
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
}

std::string SpanText(const Json& span) {
    if (span.is_object() && span.contains("text") && span["text"].is_string()) {
        return span["text"].get<std::string>();
    }
    std::string text;
    if (span.is_object() && span.contains("chars") && span["chars"].is_array()) {
        for (const auto& character : span["chars"]) {
            if (character.is_object() && character.contains("c")) {
                const auto& value = character["c"];
                if (value.is_string()) text += value.get<std::string>();
                else if (value.is_number_integer()) AppendUtf8(text, value.get<uint32_t>());
            }
        }
    }
    return text;
}

std::string NormalizeFont(std::string font) {
    const bool subset = font.size() > 7 && font[6] == '+' &&
        std::all_of(font.begin(), font.begin() + 6, [](unsigned char c) { return c >= 'A' && c <= 'Z'; });
    if (subset) font.erase(0, 7);
    std::transform(font.begin(), font.end(), font.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return font;
}

Json FontSignature(const Json& spans) {
    std::vector<std::pair<std::string, double>> styles;
    if (!spans.is_array()) return Json::array();
    for (const auto& span : spans) {
        const std::string text = SpanText(span);
        const bool visible = std::any_of(text.begin(), text.end(), [](unsigned char c) { return !std::isspace(c); });
        if (!visible) continue;
        if (!span.is_object() || !span.contains("font") || !span["font"].is_string() ||
            !span.contains("size") || !span["size"].is_number()) return Json::array();
        const std::string font = NormalizeFont(span["font"].get<std::string>());
        const double size = span["size"].get<double>();
        if (font.empty() || !std::isfinite(size) || size <= 0.0) return Json::array();
        const bool duplicate = std::any_of(styles.begin(), styles.end(), [&](const auto& item) {
            return item.first == font && std::abs(item.second - size) <= kFontSizeTolerance;
        });
        if (!duplicate) styles.emplace_back(font, size);
    }
    if (styles.empty()) return Json::array();
    std::sort(styles.begin(), styles.end(), [](const auto& left, const auto& right) {
        return left.first < right.first || (left.first == right.first && left.second < right.second);
    });
    Json result = Json::array();
    for (const auto& [font, size] : styles) result.push_back({{"font", font}, {"size_pt", size}});
    return result;
}

std::string FontFamily(std::string font) {
    font = NormalizeFont(std::move(font));
    static const std::array<const char*, 20> style_suffixes = {
        "-semibolditalic", "-extrabolditalic", "-lightitalic", "-bolditalic", "-mediumitalic",
        "-regularitalic", "-ultralight", "-extralight", "-semibold", "-extrabold",
        "-demibold", "-oblique", "-italic", "-regular", "-medium", "-light", "-bold",
        "-black", "-thin", "-heavy",
    };
    bool removed = true;
    while (removed) {
        removed = false;
        for (const char* suffix : style_suffixes) {
            const std::string token(suffix);
            if (font.size() > token.size() &&
                font.compare(font.size() - token.size(), token.size(), token) == 0) {
                font.erase(font.size() - token.size());
                removed = true;
                break;
            }
        }
    }
    return font;
}

size_t CountVisibleCharacters(const std::string& text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size();) {
        const unsigned char first = static_cast<unsigned char>(text[i]);
        uint32_t cp = first;
        size_t width = 1;
        if ((first & 0xE0) == 0xC0 && i + 1 < text.size()) {
            cp = ((first & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
            width = 2;
        } else if ((first & 0xF0) == 0xE0 && i + 2 < text.size()) {
            cp = ((first & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 2]) & 0x3F);
            width = 3;
        } else if ((first & 0xF8) == 0xF0 && i + 3 < text.size()) {
            cp = ((first & 0x07) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 3]) & 0x3F);
            width = 4;
        }
        const bool whitespace = cp <= 0x20 || cp == 0x00A0 || cp == 0x1680 ||
            (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
            cp == 0x202F || cp == 0x205F || cp == 0x3000;
        if (!whitespace) ++count;
        i += width;
    }
    return count;
}

struct WeightedFontStyle {
    std::string family;
    double size = 0.0;
    double weight = 0.0;
};

std::vector<WeightedFontStyle> FontProfile(const Json& spans) {
    std::vector<WeightedFontStyle> profile;
    if (!spans.is_array()) return profile;
    for (const auto& span : spans) {
        if (!span.is_object() || !span.contains("font") || !span["font"].is_string() ||
            !span.contains("size") || !span["size"].is_number()) continue;
        const size_t weight = CountVisibleCharacters(SpanText(span));
        if (weight == 0) continue;
        const std::string family = FontFamily(span["font"].get<std::string>());
        const double size = span["size"].get<double>();
        if (family.empty() || !std::isfinite(size) || size <= 0.0) continue;
        auto found = std::find_if(profile.begin(), profile.end(), [&](const WeightedFontStyle& style) {
            return style.family == family && std::abs(style.size - size) <= kFontSizeTolerance;
        });
        if (found == profile.end()) profile.push_back({family, size, static_cast<double>(weight)});
        else found->weight += static_cast<double>(weight);
    }
    return profile;
}

double FontProfileSimilarity(const LineRecord& first, const LineRecord& second) {
    const auto left = FontProfile(first.runs);
    const auto right = FontProfile(second.runs);
    // Missing font metadata is neutral; font is evidence, not a joining gate.
    if (left.empty() || right.empty()) return 0.5;

    double overlap = 0.0;
    double union_weight = 0.0;
    std::vector<bool> matched(right.size(), false);
    for (const auto& a : left) {
        auto found = std::find_if(right.begin(), right.end(), [&](const WeightedFontStyle& b) {
            return a.family == b.family && std::abs(a.size - b.size) <= kFontSizeTolerance;
        });
        if (found == right.end()) union_weight += a.weight;
        else {
            const size_t index = static_cast<size_t>(found - right.begin());
            matched[index] = true;
            overlap += (std::min)(a.weight, found->weight);
            union_weight += (std::max)(a.weight, found->weight);
        }
    }
    for (size_t i = 0; i < right.size(); ++i) if (!matched[i]) union_weight += right[i].weight;
    return union_weight <= 0.0 ? 0.5 : overlap / union_weight;
}

bool SameHorizontalFlow(const LineRecord& first, const LineRecord& second) {
    const double first_width = (std::max)(0.0, first.inline_end - first.inline_start);
    const double second_width = (std::max)(0.0, second.inline_end - second.inline_start);
    const double overlap = (std::max)(0.0, (std::min)(first.inline_end, second.inline_end) -
                                           (std::max)(first.inline_start, second.inline_start));
    const double shorter = (std::min)(first_width, second_width);
    const double overlap_ratio = shorter > 0.0 ? overlap / shorter : 0.0;
    const double tolerance = (std::max)(2.0, (std::min)(4.0, 0.35 * (std::min)(first.line_height, second.line_height)));
    const bool aligned_edges = std::abs(first.inline_start - second.inline_start) <= tolerance ||
        std::abs(first.inline_end - second.inline_end) <= tolerance ||
        std::abs((first.inline_start + first.inline_end - second.inline_start - second.inline_end) * 0.5) <= tolerance;
    return overlap_ratio >= 0.2 || aligned_edges;
}

Json StyleMetadata(const std::vector<LineRecord>& lines) {
    Json result = {
        {"alignment", "unknown"}, {"alignment_confidence", 0.0},
        {"first_line_indent_pt", nullptr}, {"first_line_indent_confidence", 0.0},
        {"tab_candidates", Json::array()},
    };
    if (lines.empty()) return result;
    const bool horizontal = std::all_of(lines.begin(), lines.end(), [](const LineRecord& line) {
        return line.wmode == 0 && std::abs(line.direction[1]) <= 0.05;
    });
    if (!horizontal) return result;

    std::vector<double> starts, ends, heights, centers;
    for (const auto& line : lines) {
        starts.push_back(line.inline_start);
        ends.push_back(line.inline_end);
        heights.push_back(line.line_height);
        centers.push_back((line.inline_start + line.inline_end) * 0.5);
    }
    const double tolerance = (std::max)(1.0, 0.2 * Median(heights));
    const auto spread = [](const std::vector<double>& values) {
        const auto bounds = std::minmax_element(values.begin(), values.end());
        return *bounds.second - *bounds.first;
    };
    const bool starts_aligned = spread(starts) <= tolerance;
    const bool ends_aligned = spread(ends) <= tolerance;
    const bool centers_aligned = spread(centers) <= tolerance;
    if (starts_aligned && ends_aligned) {
        result["alignment"] = "unknown";
    } else if (starts_aligned) {
        result["alignment"] = "left";
        result["alignment_confidence"] = lines.size() >= 3 ? 0.7 : 0.55;
    } else if (ends_aligned) {
        result["alignment"] = "right";
        result["alignment_confidence"] = lines.size() >= 3 ? 0.7 : 0.55;
    } else if (centers_aligned) {
        result["alignment"] = "center";
        result["alignment_confidence"] = lines.size() >= 3 ? 0.55 : 0.4;
    } else {
        result["alignment"] = "mixed";
        result["alignment_confidence"] = 0.3;
    }
    if (lines.size() >= 2) {
        std::vector<double> body_starts(starts.begin() + 1, starts.end());
        const double body_spread = body_starts.size() > 2 ? spread(body_starts) : 0.0;
        const double consistency = (std::max)(0.0, (std::min)(1.0, 1.0 - body_spread / (std::max)(3.0 * tolerance, 1.0)));
        result["first_line_indent_pt"] = starts.front() - Median(body_starts);
        result["first_line_indent_confidence"] = consistency * (lines.size() >= 3 ? 0.75 : 0.45);
    }

    for (size_t line_index = 0; line_index < lines.size(); ++line_index) {
        const auto& line = lines[line_index];
        std::vector<std::tuple<double, double, size_t>> spans;
        std::vector<double> sizes;
        for (size_t run_index = 0; run_index < line.runs.size(); ++run_index) {
            const auto& span = line.runs[run_index];
            const std::string text = SpanText(span);
            const Json bbox = span.value("bbox", Json::array());
            if (text.find('\t') != std::string::npos) {
                result["tab_candidates"].push_back({
                    {"line_no", line.line_no}, {"after_run", run_index},
                    {"position_pt", bbox.size() == 4 ? Json(NumberAt(bbox, 0)) : Json(nullptr)},
                    {"gap_pt", nullptr}, {"kind", "explicit_tab_character"},
                    {"source", "unicode_text"}, {"confidence", 0.95},
                });
            }
            if (bbox.size() != 4) continue;
            spans.emplace_back(NumberAt(bbox, 0), NumberAt(bbox, 2), run_index);
            if (span.contains("size") && span["size"].is_number()) {
                const double size = span["size"].get<double>();
                if (size > 0.0) sizes.push_back(size);
            }
        }
        const double threshold = (std::max)(2.0, (sizes.empty() ? Median(heights) : Median(sizes)) * 1.5);
        std::sort(spans.begin(), spans.end());
        for (size_t i = 1; i < spans.size(); ++i) {
            const double gap = std::get<0>(spans[i]) - std::get<1>(spans[i - 1]);
            if (gap > threshold) {
                result["tab_candidates"].push_back({
                    {"line_no", line.line_no}, {"after_run", std::get<2>(spans[i - 1])},
                    {"position_pt", std::get<0>(spans[i])}, {"gap_pt", gap},
                    {"kind", "geometric_gap_candidate"}, {"source", "geometry"}, {"confidence", 0.3},
                });
            }
        }
    }
    return result;
}

Json Build(const Json& page_dict) {
    std::vector<DirectionGroup> block_groups;
    const Json blocks = page_dict.value("blocks", Json::array());
    for (size_t block_no = 0; block_no < blocks.size(); ++block_no) {
        const Json& block = blocks[block_no];
        if (block.value("type", 0) != 0) continue;
        std::vector<DirectionGroup> direction_groups;
        const Json lines = block.value("lines", Json::array());
        for (size_t line_no = 0; line_no < lines.size(); ++line_no) {
            const Json& line = lines[line_no];
            const Json spans = line.value("spans", Json::array());
            std::string line_text;
            for (const auto& span : spans) line_text += SpanText(span);
            if (line_text.find_first_not_of(" \t\r\n") == std::string::npos) continue;
            const Json bbox = line.value("bbox", Json::array());
            if (bbox.size() != 4) continue;
            std::array<double, 4> box = {NumberAt(bbox, 0), NumberAt(bbox, 1), NumberAt(bbox, 2), NumberAt(bbox, 3)};
            double dx = NumberAt(line.value("dir", Json::array()), 0, 1.0);
            double dy = NumberAt(line.value("dir", Json::array()), 1, 0.0);
            const double direction_length = std::hypot(dx, dy);
            if (direction_length <= 0.0) { dx = 1.0; dy = 0.0; }
            else { dx /= direction_length; dy /= direction_length; }
            if (dx < 0.0 || (dx == 0.0 && dy < 0.0)) { dx = -dx; dy = -dy; }
            const double nx = -dy, ny = dx;
            const std::array<std::array<double, 2>, 4> corners = {{{box[0], box[1]}, {box[0], box[3]}, {box[2], box[1]}, {box[2], box[3]}}};
            std::vector<double> inline_values, normal_values, origins;
            for (const auto& corner : corners) {
                inline_values.push_back(corner[0] * dx + corner[1] * dy);
                normal_values.push_back(corner[0] * nx + corner[1] * ny);
            }
            std::array<double, 2> baseline_origin{box[0], box[3]};
            bool has_origin = false;
            for (const auto& span : spans) {
                const Json origin = span.value("origin", Json::array());
                if (origin.size() >= 2) {
                    origins.push_back(NumberAt(origin, 0) * nx + NumberAt(origin, 1) * ny);
                    if (!has_origin) {
                        baseline_origin = {NumberAt(origin, 0), NumberAt(origin, 1)};
                        has_origin = true;
                    }
                }
            }
            LineRecord record;
            record.text = line_text;
            while (!record.text.empty() && (record.text.back() == '\r' || record.text.back() == '\n')) record.text.pop_back();
            record.bbox = box;
            record.baseline = origins.empty() ? ((box[0] + box[2]) * 0.5) * nx + ((box[1] + box[3]) * 0.5) * ny : Median(origins);
            record.inline_start = *std::min_element(inline_values.begin(), inline_values.end());
            record.inline_end = *std::max_element(inline_values.begin(), inline_values.end());
            record.line_height = *std::max_element(normal_values.begin(), normal_values.end()) - *std::min_element(normal_values.begin(), normal_values.end());
            record.direction = {dx, dy};
            record.wmode = line.value("wmode", 0);
            record.block_no = static_cast<int>(block_no);
            record.line_no = static_cast<int>(line_no);
            record.baseline_origin = baseline_origin;
            record.runs = spans;
            record.font_signature = FontSignature(spans);
            record.font_style_confidence = record.font_signature.empty() ? 0.0 : 0.95;

            auto group = std::find_if(direction_groups.begin(), direction_groups.end(), [&](const DirectionGroup& candidate) {
                return candidate.wmode == record.wmode && candidate.direction[0] * dx + candidate.direction[1] * dy >= 0.995;
            });
            if (group == direction_groups.end()) {
                direction_groups.push_back({{dx, dy}, record.wmode, {}});
                group = direction_groups.end() - 1;
            }
            group->lines.push_back(std::move(record));
        }

        for (auto& direction_group : direction_groups) {
            auto& lines_in_direction = direction_group.lines;
            std::stable_sort(lines_in_direction.begin(), lines_in_direction.end(), [](const LineRecord& a, const LineRecord& b) {
                if (a.baseline != b.baseline) return a.baseline < b.baseline;
                if (a.bbox[0] != b.bbox[0]) return a.bbox[0] < b.bbox[0];
                return a.line_no < b.line_no;
            });
            std::vector<std::vector<LineRecord>> tracks;
            for (const auto& line : lines_in_direction) {
                int best_track = -1;
                double best_baseline = -std::numeric_limits<double>::infinity();
                for (size_t i = 0; i < tracks.size(); ++i) {
                    const auto& previous = tracks[i].back();
                    if (previous.baseline < line.baseline && previous.baseline > best_baseline && SameHorizontalFlow(previous, line)) {
                        best_track = static_cast<int>(i);
                        best_baseline = previous.baseline;
                    }
                }
                if (best_track < 0) tracks.push_back({line});
                else tracks[static_cast<size_t>(best_track)].push_back(line);
            }
            for (auto& track : tracks) block_groups.push_back({direction_group.direction, direction_group.wmode, std::move(track)});
        }
    }

    Json paragraphs = Json::array();
    for (const auto& group : block_groups) {
        const auto& lines = group.lines;
        std::vector<std::optional<double>> gaps;
        std::vector<double> local_gaps;
        for (size_t i = 1; i < lines.size(); ++i) {
            const double gap = lines[i].baseline - lines[i - 1].baseline;
            if (gap > 0.0) { gaps.push_back(gap); local_gaps.push_back(gap); }
            else gaps.push_back(std::nullopt);
        }
        if (local_gaps.empty()) continue;
        const double center = Median(local_gaps);
        std::vector<LineRecord> run{lines.front()};
        std::vector<double> run_gaps;
        std::vector<double> run_font_similarities;
        size_t run_start = 0;
        const auto emit_run = [&](size_t start, const std::vector<LineRecord>& run_lines,
                                  const std::vector<double>& accepted_gaps,
                                  const std::vector<double>& font_similarities) {
            if (run_lines.size() < 2) return;
            std::vector<double> deviations;
            for (double gap : accepted_gaps) deviations.push_back(std::abs(gap - center));
            const double geometry_confidence = (std::max)(0.0, (std::min)(1.0,
                1.0 - Median(deviations) / (std::max)(kLineGapTolerance, 0.001)));
            const std::optional<double> before = start > 0 ? gaps[start - 1] : std::nullopt;
            const size_t after_index = start + run_lines.size() - 1;
            const std::optional<double> after = after_index < gaps.size() ? gaps[after_index] : std::nullopt;
            const double spacing_confidence = (before || after)
                ? (std::min)(0.75, 0.3 + 0.1 * accepted_gaps.size()) * geometry_confidence : 0.0;
            const double font_match_confidence = font_similarities.empty()
                ? 0.5
                : std::accumulate(font_similarities.begin(), font_similarities.end(), 0.0) /
                    static_cast<double>(font_similarities.size());
            std::array<double, 4> bbox = run_lines.front().bbox;
            std::string text;
            Json output_lines = Json::array();
            for (size_t i = 0; i < run_lines.size(); ++i) {
                const auto& line = run_lines[i];
                if (i) text.push_back('\n');
                text += line.text;
                bbox[0] = (std::min)(bbox[0], line.bbox[0]); bbox[1] = (std::min)(bbox[1], line.bbox[1]);
                bbox[2] = (std::max)(bbox[2], line.bbox[2]); bbox[3] = (std::max)(bbox[3], line.bbox[3]);
                output_lines.push_back({
                    {"text", line.text}, {"bbox", line.bbox}, {"baseline", line.baseline},
                    {"baseline_origin", line.baseline_origin}, {"direction", line.direction},
                    {"wmode", line.wmode}, {"block_no", line.block_no}, {"line_no", line.line_no},
                    {"font_signature", line.font_signature}, {"font_style_confidence", line.font_style_confidence},
                    {"runs", line.runs},
                });
            }
            Json line_breaks = Json::array();
            for (size_t i = 0; i + 1 < run_lines.size(); ++i) {
                line_breaks.push_back({{"after_line", i}, {"kind", "visual_line_boundary"},
                    {"hard_break", nullptr}, {"source", "pdf_positioning"}, {"confidence", 0.0}});
            }
            Json paragraph = {
                {"text", text}, {"bbox", bbox}, {"block_no", group.lines.front().block_no},
                {"classification", "paragraph_candidate"}, {"confidence", 0.45 + 0.35 * geometry_confidence},
                {"font_signature", run_lines.front().font_signature},
                {"font_size_pt", run_lines.front().font_signature.size() == 1
                    ? Json(run_lines.front().font_signature[0].value("size_pt", 0.0)) : Json(nullptr)},
                {"font_match_confidence", font_match_confidence},
                {"lines", output_lines}, {"line_gaps", accepted_gaps}, {"line_breaks", line_breaks},
                {"baseline_gap_before_pt", before ? Json(*before) : Json(nullptr)},
                {"baseline_gap_after_pt", after ? Json(*after) : Json(nullptr)},
                {"paragraph_spacing_before_pt", before ? Json((std::max)(0.0, *before - center)) : Json(nullptr)},
                {"paragraph_spacing_after_pt", after ? Json((std::max)(0.0, *after - center)) : Json(nullptr)},
                {"paragraph_spacing_confidence", spacing_confidence},
                {"paragraph_spacing_source", "excess_baseline_gap_estimate"},
            };
            Json style = StyleMetadata(run_lines);
            paragraph.update(style);
            paragraphs.push_back(std::move(paragraph));
        };

        for (size_t i = 0; i < gaps.size(); ++i) {
            const bool gap_ok = gaps[i].has_value() && SameHorizontalFlow(lines[i], lines[i + 1]) &&
                std::abs(*gaps[i] - center) <= kLineGapTolerance;
            if (gap_ok) {
                run.push_back(lines[i + 1]);
                run_gaps.push_back(*gaps[i]);
                run_font_similarities.push_back(FontProfileSimilarity(lines[i], lines[i + 1]));
            } else {
                emit_run(run_start, run, run_gaps, run_font_similarities);
                run = {lines[i + 1]};
                run_gaps.clear();
                run_font_similarities.clear();
                run_start = i + 1;
            }
        }
        emit_run(run_start, run, run_gaps, run_font_similarities);
    }

    std::stable_sort(paragraphs.begin(), paragraphs.end(), [](const Json& a, const Json& b) {
        const Json ab = a.value("bbox", Json::array()), bb = b.value("bbox", Json::array());
        const double ay = NumberAt(ab, 1), by = NumberAt(bb, 1);
        if (ay != by) return ay < by;
        return NumberAt(ab, 0) < NumberAt(bb, 0);
    });
    return paragraphs;
}

} // namespace ParagraphMode
} // namespace WinExtract

