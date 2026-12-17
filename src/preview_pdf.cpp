#include "preview_pdf.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <sstream>
#include <unordered_set>

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
#include "fpdfview.h"
#include "fpdf_edit.h"
#endif

namespace winnerz {

namespace {

static bool SetError(std::string* error_message, const std::string& message) {
	if (error_message != nullptr) {
		*error_message = message;
	}
	return false;
}

}  // namespace

#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
namespace {

static std::once_flag g_pdfium_init_once;
static bool g_pdfium_initialized = false;

struct TextRemovalState {
	std::unordered_set<FPDF_PAGEOBJECT> visited_forms;
	std::size_t visited_objects = 0;
	std::size_t removed_text_objects = 0;
	std::string error;
};

constexpr int kMaxFormNestingForTextRemoval = 64;
constexpr std::size_t kMaxObjectsForTextRemoval = 1'000'000;

static bool RemoveTextFromForm(FPDF_PAGEOBJECT form,
							  TextRemovalState& state,
							  int depth) {
	if (depth > kMaxFormNestingForTextRemoval) {
		state.error = "hide_text exceeded the maximum nested Form XObject depth";
		return false;
	}
	if (!state.visited_forms.insert(form).second) return true;

	const int object_count = FPDFFormObj_CountObjects(form);
	if (object_count < 0) {
		state.error = "PDFium could not enumerate objects in a Form XObject while hiding text";
		return false;
	}
	for (int i = object_count - 1; i >= 0; --i) {
		if (++state.visited_objects > kMaxObjectsForTextRemoval) {
			state.error = "hide_text exceeded the maximum page-object traversal limit";
			return false;
		}
		FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(form, static_cast<unsigned long>(i));
		if (!child) {
			state.error = "PDFium returned a null object while traversing a Form XObject";
			return false;
		}
		const int type = FPDFPageObj_GetType(child);
		if (type == FPDF_PAGEOBJ_TEXT) {
			if (!FPDFFormObj_RemoveObject(form, child)) {
				state.error = "PDFium could not remove a text object from a Form XObject";
				return false;
			}
			FPDFPageObj_Destroy(child);
			++state.removed_text_objects;
		} else if (type == FPDF_PAGEOBJ_FORM && !RemoveTextFromForm(child, state, depth + 1)) {
			return false;
		}
	}
	return true;
}

static bool RemovePageTextObjects(FPDF_PAGE page,
								  TextRemovalState& state) {
	const int object_count = FPDFPage_CountObjects(page);
	if (object_count < 0) {
		state.error = "PDFium could not enumerate page objects while hiding text";
		return false;
	}
	for (int i = object_count - 1; i >= 0; --i) {
		if (++state.visited_objects > kMaxObjectsForTextRemoval) {
			state.error = "hide_text exceeded the maximum page-object traversal limit";
			return false;
		}
		FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
		if (!obj) {
			state.error = "PDFium returned a null object while traversing page content";
			return false;
		}
		const int type = FPDFPageObj_GetType(obj);
		if (type == FPDF_PAGEOBJ_TEXT) {
			if (!FPDFPage_RemoveObject(page, obj)) {
				state.error = "PDFium could not remove a text object from page content";
				return false;
			}
			FPDFPageObj_Destroy(obj);
			++state.removed_text_objects;
		} else if (type == FPDF_PAGEOBJ_FORM && !RemoveTextFromForm(obj, state, 1)) {
			return false;
		}
	}
	if (state.removed_text_objects > 0 && !FPDFPage_GenerateContent(page)) {
		state.error = "PDFium could not regenerate page content after removing text objects";
		return false;
	}
	return true;
}

static void InitPdfiumOnce() {
	FPDF_InitLibrary();
	std::atexit([]() { FPDF_DestroyLibrary(); });
	g_pdfium_initialized = true;
}

static std::array<int, 4> ComputeCropRect(float page_w,
										  float page_h,
										  float scale,
										  int full_w,
										  int full_h,
										  const std::array<float, 4>* clip) {
	if (clip == nullptr) {
		return {0, 0, full_w, full_h};
	}

	float x0 = std::clamp((*clip)[0], 0.0f, page_w);
	float y0 = std::clamp((*clip)[1], 0.0f, page_h);
	float x1 = std::clamp((*clip)[2], 0.0f, page_w);
	float y1 = std::clamp((*clip)[3], 0.0f, page_h);

	float rx0 = (std::min)(x0, x1);
	float ry0 = (std::min)(y0, y1);
	float rx1 = (std::max)(x0, x1);
	float ry1 = (std::max)(y0, y1);

	int left = (std::max)(0, static_cast<int>(std::floor(rx0 * scale)));
	int top = (std::max)(0, static_cast<int>(std::floor(ry0 * scale)));
	int right = (std::min)(full_w, static_cast<int>(std::ceil(rx1 * scale)));
	int bottom = (std::min)(full_h, static_cast<int>(std::ceil(ry1 * scale)));

	if (right <= left) {
		right = (std::min)(full_w, left + 1);
	}
	if (bottom <= top) {
		bottom = (std::min)(full_h, top + 1);
	}

	return {left, top, right, bottom};
}

static void ConvertBGRAtoRGBA(const uint8_t* src, uint8_t* dst, int pixel_count, bool has_alpha) {
	for (int x = 0; x < pixel_count; ++x) {
		const uint8_t b = src[x * 4 + 0];
		const uint8_t g = src[x * 4 + 1];
		const uint8_t r = src[x * 4 + 2];
		const uint8_t a = has_alpha ? src[x * 4 + 3] : static_cast<uint8_t>(255);

		dst[x * 4 + 0] = r;
		dst[x * 4 + 1] = g;
		dst[x * 4 + 2] = b;
		dst[x * 4 + 3] = a;
	}
}

}  // namespace
#endif

bool IsPdfiumPreviewEnabled() {
#if defined(WINNERZ_USE_PDFIUM_PREVIEW) && WINNERZ_USE_PDFIUM_PREVIEW
	return true;
#else
	return false;
#endif
}

bool RenderPdfPagePreview(const std::string& pdf_path,
                          const std::vector<uint8_t>& mem_data,
                          int page_index,
                          float scale,
                          const std::array<float, 4>* clip,
                          PreviewImage& out_image,
                          std::string* error_message,
                          bool hide_text) {
	out_image = {};
	if (error_message != nullptr) error_message->clear();

#if !defined(WINNERZ_USE_PDFIUM_PREVIEW) || !WINNERZ_USE_PDFIUM_PREVIEW
	return SetError(error_message, "PDFium preview disabled at build time");
#else
	if (!std::isfinite(scale) || scale <= 0.0f) {
		return SetError(error_message, "scale must be finite and > 0");
	}
	if (clip != nullptr) {
		for (const float coordinate : *clip) {
			if (!std::isfinite(coordinate)) {
				return SetError(error_message, "clip coordinates must be finite");
			}
		}
	}

	std::call_once(g_pdfium_init_once, InitPdfiumOnce);
	if (!g_pdfium_initialized) {
		return SetError(error_message, "FPDF_InitLibrary failed");
	}

	FPDF_DOCUMENT document = nullptr;
	if (!mem_data.empty()) {
		document = FPDF_LoadMemDocument(mem_data.data(), static_cast<int>(mem_data.size()), nullptr);
	} else {
		document = FPDF_LoadDocument(pdf_path.c_str(), nullptr);
	}
	
	if (!document) {
		const unsigned long code = static_cast<unsigned long>(FPDF_GetLastError());
		std::ostringstream oss;
		oss << "FPDF_LoadDocument failed, error=" << code;
		return SetError(error_message, oss.str());
	}

	const int page_count = FPDF_GetPageCount(document);
	if (page_index < 0 || page_index >= page_count) {
		FPDF_CloseDocument(document);
		return SetError(error_message, "page_index out of range");
	}

	FPDF_PAGE page = FPDF_LoadPage(document, page_index);
	if (!page) {
		const unsigned long code = static_cast<unsigned long>(FPDF_GetLastError());
		FPDF_CloseDocument(document);
		std::ostringstream oss;
		oss << "FPDF_LoadPage failed, error=" << code;
		return SetError(error_message, oss.str());
	}
	
	if (hide_text) {
		TextRemovalState removal;
		if (!RemovePageTextObjects(page, removal)) {
			FPDF_ClosePage(page);
			FPDF_CloseDocument(document);
			return SetError(error_message, removal.error);
		}
	}

	const float page_w = FPDF_GetPageWidthF(page);
	const float page_h = FPDF_GetPageHeightF(page);
	if (!std::isfinite(page_w) || !std::isfinite(page_h) || page_w <= 0.0f || page_h <= 0.0f ||
		page_w * scale > static_cast<float>((std::numeric_limits<int>::max)()) ||
		page_h * scale > static_cast<float>((std::numeric_limits<int>::max)())) {
		FPDF_ClosePage(page);
		FPDF_CloseDocument(document);
		return SetError(error_message, "PDF page dimensions or requested scale are outside the supported range");
	}
	const int full_w = (std::max)(1, static_cast<int>(std::lround(page_w * scale)));
	const int full_h = (std::max)(1, static_cast<int>(std::lround(page_h * scale)));
	if (static_cast<uint64_t>(full_w) * static_cast<uint64_t>(full_h) > 268'435'456ULL) {
		FPDF_ClosePage(page);
		FPDF_CloseDocument(document);
		return SetError(error_message, "requested preview exceeds the 268-megapixel safety limit");
	}

	FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(full_w, full_h, FPDFBitmap_BGRA, nullptr, 0);
	if (!bitmap) {
		FPDF_ClosePage(page);
		FPDF_CloseDocument(document);
		return SetError(error_message, "FPDFBitmap_CreateEx failed");
	}

	FPDFBitmap_FillRect(bitmap, 0, 0, full_w, full_h, 0xFFFFFFFF);

	const int render_flags = FPDF_ANNOT | FPDF_NO_CATCH;
	FPDF_RenderPageBitmap(bitmap, page, 0, 0, full_w, full_h, 0, render_flags);

	const std::array<int, 4> crop = ComputeCropRect(page_w, page_h, scale, full_w, full_h, clip);
	const int crop_w = crop[2] - crop[0];
	const int crop_h = crop[3] - crop[1];

	const int format = FPDFBitmap_GetFormat(bitmap);
	const bool has_alpha = (format == FPDFBitmap_BGRA || format == FPDFBitmap_BGRA_Premul);
	const int src_stride = FPDFBitmap_GetStride(bitmap);
	const auto* src_buf = static_cast<const uint8_t*>(FPDFBitmap_GetBuffer(bitmap));
	if (!src_buf || src_stride <= 0) {
		FPDFBitmap_Destroy(bitmap);
		FPDF_ClosePage(page);
		FPDF_CloseDocument(document);
		return SetError(error_message, "FPDFBitmap_GetBuffer failed");
	}

	out_image.width = crop_w;
	out_image.height = crop_h;
	out_image.channels = 4;
	out_image.stride = crop_w * 4;
	out_image.page_width_points = page_w;
	out_image.page_height_points = page_h;
	out_image.scale = scale;
	out_image.rendered_bounds_points = {
		static_cast<float>(crop[0]) / scale,
		static_cast<float>(crop[1]) / scale,
		static_cast<float>(crop[2]) / scale,
		static_cast<float>(crop[3]) / scale
	};
	out_image.has_rendered_bounds = true;
	out_image.rotation_degrees = FPDFPage_GetRotation(page) * 90;
	out_image.background_rgba = {255, 255, 255, 255};
	out_image.alpha_is_opaque = true;
	out_image.hide_text_requested = hide_text;
	out_image.page_text_hidden = hide_text;
	out_image.annotations_rendered = true;
	out_image.rgba.resize(static_cast<size_t>(crop_h) * static_cast<size_t>(out_image.stride));

	for (int y = 0; y < crop_h; ++y) {
		const uint8_t* src_row = src_buf + static_cast<size_t>(crop[1] + y) * static_cast<size_t>(src_stride) +
								 static_cast<size_t>(crop[0]) * 4u;
		uint8_t* dst_row = out_image.rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(out_image.stride);
		ConvertBGRAtoRGBA(src_row, dst_row, crop_w, has_alpha);
	}

	FPDFBitmap_Destroy(bitmap);
	FPDF_ClosePage(page);
	FPDF_CloseDocument(document);
	return true;
#endif
}

}  // namespace winnerz
