#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace winnerz {

struct PreviewImage {
	int width = 0;
	int height = 0;
	int stride = 0;
	int channels = 4;
	std::vector<uint8_t> rgba;
	// Rendering provenance in PDF page-space points. The bitmap is composited
	// over background_rgba, so alpha_is_opaque is true for successful renders.
	float page_width_points = 0.0f;
	float page_height_points = 0.0f;
	float scale = 1.0f;
	std::array<float, 4> rendered_bounds_points = {0, 0, 0, 0};
	bool has_rendered_bounds = false;
	int rotation_degrees = 0;
	std::array<uint8_t, 4> background_rgba = {255, 255, 255, 255};
	bool alpha_is_opaque = true;
	bool hide_text_requested = false;
	bool page_text_hidden = false;
	bool annotations_rendered = true;
};

// Returns true on success and fills out_image with RGBA pixels.
bool RenderPdfPagePreview(const std::string& pdf_path,
                          const std::vector<uint8_t>& mem_data,
                          int page_index,
                          float scale,
                          const std::array<float, 4>* clip,
                          PreviewImage& out_image,
                          std::string* error_message = nullptr,
                          bool hide_text = false);

bool IsPdfiumPreviewEnabled();

}  // namespace winnerz
