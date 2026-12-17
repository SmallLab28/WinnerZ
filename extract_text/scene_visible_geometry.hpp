#pragma once

#include <array>
#include <string>

#include "extractor_logic.hpp"

namespace WinExtract {

struct WinPageGeometry;

struct SceneVisibleGeometry {
    std::array<float, 4> bbox_page = {0, 0, 0, 0};
    bool has_bbox = false;
    bool is_exact = false;
    std::string confidence = "unavailable";
    std::string source = "scene_bbox_and_clip_bounds";
};

SceneVisibleGeometry compute_scene_visible_geometry(
    const WinPageSceneItem& item,
    const std::array<float, 6>& page_matrix,
    const std::array<float, 4>& page_bounds);

void apply_scene_visible_geometry(WinPage& page, const WinPageGeometry& geo);

} // namespace WinExtract
