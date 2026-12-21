#pragma once
#include <array>
#include <vector>
#include <string>
#include <cstdint>
#include <utility>
#include "glyph_position_index.hpp"

namespace WinExtract {

struct Vec2 { float x, y; };
struct Quad { Vec2 ul, ur, ll, lr; };
struct Rect { float x0, y0, x1, y1; };

struct WinScenePathSegment {
    char op = 'M';
    std::vector<Vec2> points;
};

struct WinSceneClipPath {
    std::vector<WinScenePathSegment> path;
    bool even_odd = false;
};

struct WinSceneOperatorDiagnostic {
    std::string code;
    std::string operator_name;
    std::string message;
    std::string resource_name;
    int source_content_obj_id = -1;
    int scene_invocation_id = -1;
    uint64_t stream_offset = 0;
};

// One execution of a Form XObject. A form resource can be painted more than
// once, so resource object IDs alone do not identify a visible instance.
struct WinSceneInvocation {
    int id = -1;
    int parent_id = -1;
    int resource_obj_id = -1;
    int source_content_obj_id = -1;
    std::string kind = "form_xobject";
    std::string resource_name;
    std::array<float, 6> transform = {1, 0, 0, 1, 0, 0};
    int first_paint_order = -1;
    int last_paint_order = -1;
    int item_count = 0;
};

struct WinSceneGraphicsState {
    // Effective PDF graphics-state values set by `ri` / `i` or ExtGState /RI /FL.
    std::string rendering_intent = "RelativeColorimetric";
    float flatness_tolerance = 1.0f;
    float fill_alpha = 1.0f;
    float stroke_alpha = 1.0f;
    bool alpha_is_shape = false;
    bool text_knockout = false;
    std::string blend_mode = "Normal";
    std::string blend_mode_raw;
    std::string soft_mask_mode = "None";
    int soft_mask_obj_id = -1;
    std::string soft_mask_dictionary;
    int soft_mask_transfer_obj_id = -1;
    std::vector<float> soft_mask_background;
    bool overprint_fill = false;
    bool overprint_stroke = false;
    int overprint_mode = 0;
    bool has_overprint_fill = false;
    bool has_overprint_stroke = false;
    bool has_overprint_mode = false;
    bool has_rendering_intent = false;
    bool has_flatness_tolerance = false;
    int transparency_group_obj_id = -1;
    std::string transparency_group_color_space;
    std::string transparency_group_dictionary;
    bool transparency_group_isolated = false;
    bool transparency_group_knockout = false;
    bool has_transparency_group = false;
    int line_cap = 0;
    int line_join = 0;
    float miter_limit = 10.0f;
    float line_width = 1.0f;
    float dash_phase = 0.0f;
    std::vector<float> dashes;
    std::string fill_color_space;
    std::vector<float> fill_color_components;
    std::string stroke_color_space;
    std::vector<float> stroke_color_components;
    std::vector<std::string> marked_content_tags;
    int marked_content_id = -1;
    std::string actual_text;
    std::string optional_content_name;
    int optional_content_obj_id = -1;
    std::string optional_content_dictionary;
    std::string fill_pattern_name;
    int fill_pattern_obj_id = -1;
    std::string fill_pattern_dictionary;
    std::vector<uint8_t> fill_pattern_stream;
    std::string stroke_pattern_name;
    int stroke_pattern_obj_id = -1;
    std::string stroke_pattern_dictionary;
    std::vector<uint8_t> stroke_pattern_stream;
    // ExtGState dictionaries are partial overrides. These flags distinguish
    // a missing key from an explicit default value when applying `gs`.
    bool has_fill_alpha = false;
    bool has_stroke_alpha = false;
    bool has_alpha_is_shape = false;
    bool has_text_knockout = false;
    bool has_blend_mode = false;
    bool has_soft_mask = false;
    bool has_line_cap = false;
    bool has_line_join = false;
    bool has_miter_limit = false;
    bool has_line_width = false;
    bool has_dash_pattern = false;
};

// One source glyph from a PDF text-showing operator. Unlike WinChar, this is
// not reconstructed from line spacing: values are captured while the PDF text
// interpreter still has the source character code and text state available.
struct WinTextTraceGlyph {
    int paint_order = -1;
    int source_content_obj_id = -1;
    int pdf_char_code = -1;
    int cid = -1; // -1 when the PDF encoding does not let WinnerZ resolve it.
    int gid = -1; // -1 when the font's CIDToGID/CMap does not resolve it.
    int font_obj_id = -1;
    int resolved_cid = -1;
    int resolved_gid = -1;
    bool has_glyph_identity = false;
    bool composite_font = false;
    std::vector<int> unicode;
    std::string font_resource;
    std::string font_name;
    std::array<float, 6> text_matrix = {1, 0, 0, 1, 0, 0};
    std::array<float, 6> ctm = {1, 0, 0, 1, 0, 0};
    std::array<float, 6> glyph_matrix = {1, 0, 0, 1, 0, 0};
    std::vector<float> tj_adjustments_before;
    std::vector<float> tj_adjustment_advances;
    float font_size = 0.0f;
    float ascender = 0.8f;
    float descender = -0.2f;
    float natural_advance_em = 0.0f;
    float advance_x = 0.0f;
    float advance_y = 0.0f;
    bool has_quad = false;
    Quad quad = {};
    Rect quad_bbox = {0, 0, 0, 0};
    std::array<Vec2, 4> quad_page = {};
    Rect bbox_page = {0, 0, 0, 0};
    Vec2 baseline_start_page = {0, 0};
    Vec2 baseline_end_page = {0, 0};
    Vec2 direction_page = {0, 0};
    Vec2 advance_page = {0, 0};
    Vec2 baseline_end = {0, 0};
    Vec2 direction = {0, 0};
    float char_spacing = 0.0f;
    float word_spacing = 0.0f;
    float horizontal_scaling = 100.0f;
    float text_rise = 0.0f;
    int writing_mode = 0;
    int text_render_mode = 0;
    // Optional core-computed fallback geometry for executable Type 3 glyphs.
    // Ordinary font-outline metrics are preferred when available.
    std::array<float, 4> scene_ink_bbox_page = {0, 0, 0, 0};
    std::array<float, 4> scene_visible_ink_bbox_page = {0, 0, 0, 0};
    bool has_scene_ink_bbox = false;
    bool has_scene_visible_ink_bbox = false;
    bool scene_ink_bbox_is_exact = false;
    bool scene_visible_ink_bbox_is_exact = false;
    std::string scene_ink_bbox_confidence = "unavailable";
    std::string scene_visible_ink_bbox_confidence = "unavailable";
    std::string scene_ink_bbox_source = "unavailable";
    float stroke_line_width = 1.0f;
    float stroke_miter_limit = 10.0f;
    std::string rendering_intent = "RelativeColorimetric";
    float flatness_tolerance = 1.0f;
    uint32_t fill_color = 0;
    uint32_t stroke_color = 0;
    std::string fill_color_space;
    std::vector<float> fill_color_components;
    std::string stroke_color_space;
    std::vector<float> stroke_color_components;
    float fill_alpha = 1.0f;
    float stroke_alpha = 1.0f;
    bool alpha_is_shape = false;
    bool text_knockout = false;
    std::string blend_mode = "Normal";
    std::string blend_mode_raw;
    std::string soft_mask_mode = "None";
    int soft_mask_obj_id = -1;
    std::string soft_mask_dictionary;
    int soft_mask_transfer_obj_id = -1;
    std::vector<float> soft_mask_background;
    bool overprint_fill = false;
    bool overprint_stroke = false;
    int overprint_mode = 0;
    bool has_overprint_fill = false;
    bool has_overprint_stroke = false;
    bool has_overprint_mode = false;
    int transparency_group_obj_id = -1;
    std::string transparency_group_color_space;
    std::string transparency_group_dictionary;
    bool transparency_group_isolated = false;
    bool transparency_group_knockout = false;
    bool has_transparency_group = false;
    bool word_space = false;
    bool clipped = false;
    bool has_clip_box = false;
    Rect clip_box = {0, 0, 0, 0};
    std::vector<WinSceneClipPath> clip_paths;
    std::vector<std::string> marked_content_tags;
    int marked_content_id = -1;
    std::string actual_text;
    std::string optional_content_name;
    int optional_content_obj_id = -1;
    std::string optional_content_dictionary;
};

enum class WinSceneItemType { TEXT_GLYPH, IMAGE, VECTOR_PATH, INLINE_IMAGE, SHADING, PATTERN, ANNOTATION };

struct WinPageSceneItem {
    WinSceneItemType type = WinSceneItemType::TEXT_GLYPH;
    // paint_order is also the stable per-extraction scene item ID.
    int scene_item_id = -1;
    int parent_invocation_id = -1;
    int paint_order = -1;
    int source_content_obj_id = -1;
    Rect bbox = {0, 0, 0, 0};
    bool has_bbox = false;
    std::array<float, 4> visible_bbox_page = {0, 0, 0, 0};
    bool has_visible_bbox_page = false;
    bool visible_bbox_is_exact = false;
    std::string visible_bbox_confidence = "unavailable";
    std::string visible_bbox_source = "scene_bbox_and_clip_bounds";
    std::array<float, 6> transform = {1, 0, 0, 1, 0, 0};
    bool has_transform = false;
    std::array<float, 6> path_source_ctm = {1, 0, 0, 1, 0, 0};
    bool has_path_source_ctm = false;
    bool has_clip_box = false;
    Rect clip_box = {0, 0, 0, 0};
    int text_trace_index = -1;
    std::string resource_name;
    int resource_obj_id = -1;
    int resource_smask_obj_id = -1;
    int resource_mask_obj_id = -1;
    bool image_mask = false;
    bool image_interpolate = false;
    int image_smask_in_data = 0;
    std::vector<float> image_mask_color_key;
    std::string resource_kind;
    std::string raw_dictionary;
    std::string filter;
    std::string color_space;
    std::string annotation_subtype;
    std::string annotation_contents_raw;
    int annotation_obj_id = -1;
    int appearance_obj_id = -1;
    std::string appearance_mode;
    std::string appearance_mode_requested;
    bool appearance_mode_fallback = false;
    std::string appearance_raw_dictionary;
    std::string appearance_resources_dictionary;
    std::vector<uint8_t> appearance_decoded_stream;
    std::array<float, 4> appearance_bbox = {0, 0, 0, 0};
    std::array<float, 6> appearance_matrix = {1, 0, 0, 1, 0, 0};
    bool has_appearance_bbox = false;
    bool has_appearance_matrix = false;
    bool appearance_stream_decoded = false;
    bool appearance_interpreted = false;
    int annotation_flags = 0;
    int annotation_struct_parent_key = -1;
    int annotation_structure_object_id = -1;
    int annotation_structure_parent_object_id = -1;
    int annotation_structure_reading_order = -1;
    std::string annotation_structure_role;
    std::vector<std::string> annotation_structure_path;
    std::string annotation_actual_text;
    int image_width = 0;
    int image_height = 0;
    int bits_per_component = 0;
    std::vector<float> image_decode;
    std::vector<uint8_t> image_indexed_palette;
    std::vector<uint8_t> encoded_data;
    std::string fill_pattern_name;
    int fill_pattern_obj_id = -1;
    std::string fill_pattern_dictionary;
    std::vector<uint8_t> fill_pattern_stream;
    std::string stroke_pattern_name;
    int stroke_pattern_obj_id = -1;
    std::string stroke_pattern_dictionary;
    std::vector<uint8_t> stroke_pattern_stream;
    std::vector<WinSceneClipPath> clip_paths;
    std::vector<std::string> marked_content_tags;
    int marked_content_id = -1;
    std::string actual_text;
    std::string optional_content_name;
    int optional_content_obj_id = -1;
    std::string optional_content_dictionary;
    std::vector<WinScenePathSegment> path;
    bool fill = false;
    bool stroke = false;
    bool even_odd_fill = false;
    uint32_t fill_color = 0;
    uint32_t stroke_color = 0;
    std::string fill_color_space;
    std::vector<float> fill_color_components;
    std::string stroke_color_space;
    std::vector<float> stroke_color_components;
    float line_width = 0.0f;
    bool has_line_width = false;
    int line_cap = 0;
    int line_join = 0;
    float miter_limit = 10.0f;
    float dash_phase = 0.0f;
    std::vector<float> dashes;
    float fill_alpha = 1.0f;
    float stroke_alpha = 1.0f;
    std::string rendering_intent = "RelativeColorimetric";
    float flatness_tolerance = 1.0f;
    bool alpha_is_shape = false;
    bool text_knockout = false;
    std::string blend_mode = "Normal";
    std::string blend_mode_raw;
    std::string soft_mask_mode = "None";
    int soft_mask_obj_id = -1;
    std::string soft_mask_dictionary;
    int soft_mask_transfer_obj_id = -1;
    std::vector<float> soft_mask_background;
    bool overprint_fill = false;
    bool overprint_stroke = false;
    int overprint_mode = 0;
    bool has_overprint_fill = false;
    bool has_overprint_stroke = false;
    bool has_overprint_mode = false;
    int transparency_group_obj_id = -1;
    std::string transparency_group_color_space;
    std::string transparency_group_dictionary;
    bool transparency_group_isolated = false;
    bool transparency_group_knockout = false;
    bool has_transparency_group = false;
    std::string paint_operator;
};


struct WinChar {
    int c;
    int bidi;
    Vec2 origin;
    Quad quad;
    float size;
    uint32_t color;
    bool is_bold;
    bool is_italic;
    bool is_serif;
    bool is_mono;
    std::string font_name;
    float ascender = 0.8f;
    float descender = -0.2f;
    // Index into WinPage::text_trace_glyphs; -1 for synthetic/unmatched chars.
    int text_trace_index = -1;

    bool is_underlined = false;
    bool is_strikeout = false;
    bool is_synthetic = false;       // inserted space, not present in original content
    bool is_synthetic_large = false; // synthetic space inserted for a "large" gap (>2*SPACE_DIST)
};

struct WinLine {
    Rect bbox;
    Vec2 dir;
    int wmode;
    bool joined; 
    std::vector<WinChar> chars;
};

enum class BlockType { TEXT, IMAGE, VECTOR };

struct WinImageXObject;

struct WinBlock {
    BlockType type;
    Rect bbox;
    std::vector<WinLine> lines;
    
    // Image specific fields
    std::vector<uint8_t> image_data;
    std::string image_ext;
    int image_width = 0;
    int image_height = 0;
    std::string image_color_space;
    std::vector<float> image_decode;
};

struct WinPage {
    Rect mediabox;
    std::vector<WinBlock> blocks;
    std::vector<WinPageSceneItem> scene;
    std::vector<WinSceneInvocation> scene_invocations;
    std::vector<WinSceneOperatorDiagnostic> scene_operator_diagnostics;
};

class WinTextExtractor {
public:
    WinTextExtractor();

    void begin_page(float width, float height);
    void hint_new_text_obj(); 
    
    void add_char(int unicode, float x, float y, float adv, float matrix[6], 
                  const std::string& font_name, float size, uint32_t color, 
                  bool bold, bool italic, bool serif, bool mono, int wmode, float ascender, float descender, 
                  int bidi_level, bool has_real_glyph, int text_trace_index = -1);
                  
    void add_image(const Rect& bbox, const WinImageXObject& img);
    void add_scene_image(const std::string& resource_name, const WinImageXObject& image,
                         const Rect& bbox, const float transform[6],
                         bool has_clip_box, const Rect& clip_box,
                         const std::vector<WinSceneClipPath>& clip_paths,
                         const WinSceneGraphicsState& graphics_state);
    void add_scene_inline_image(const Rect& bbox, const float transform[6],
                                bool has_clip_box, const Rect& clip_box,
                                const std::vector<WinSceneClipPath>& clip_paths,
                                const WinSceneGraphicsState& graphics_state,
                                const std::string& raw_dictionary,
                                std::vector<uint8_t> encoded_data,
                                int width, int height, int bits_per_component,
                                const std::string& color_space, const std::string& filter);
    void add_scene_resource(const std::string& kind, const std::string& resource_name,
                            int resource_obj_id, const Rect& bbox, const float transform[6],
                            bool has_clip_box, const Rect& clip_box,
                            const std::vector<WinSceneClipPath>& clip_paths,
                            const WinSceneGraphicsState& graphics_state,
                            const std::string& raw_dictionary,
                            std::vector<uint8_t> encoded_data = {});
    void add_scene_path(const Rect& bbox, const std::vector<WinScenePathSegment>& path,
                        const std::string& paint_operator, bool fill, bool stroke,
                        bool even_odd_fill, uint32_t fill_color, uint32_t stroke_color,
                        float line_width, bool has_line_width,
                        bool has_clip_box, const Rect& clip_box,
                        const std::vector<WinSceneClipPath>& clip_paths,
                        const WinSceneGraphicsState& graphics_state,
                        const float path_source_ctm[6]);

    int add_text_trace_glyph(WinTextTraceGlyph glyph);
    int active_text_trace_index() const { return active_text_trace_index_; }
    void set_active_text_trace_index(int index) { active_text_trace_index_ = index; }
    void add_scene_operator_diagnostic(const std::string& code,
                                       const std::string& operator_name,
                                       const std::string& message,
                                       uint64_t stream_offset = 0,
                                       const std::string& resource_name = {});
    int begin_scene_invocation(const std::string& kind,
                               const std::string& resource_name,
                               int resource_obj_id,
                               int source_content_obj_id,
                               const float transform[6]);
    void end_scene_invocation(int invocation_id);
    const std::vector<WinTextTraceGlyph>& text_trace() const { return text_trace_glyphs; }
    std::vector<WinTextTraceGlyph> take_text_trace() { return std::move(text_trace_glyphs); }
    void set_source_content_obj_id(int object_id) { current_source_content_obj_id = object_id; }

    WinPage finish_page();
    std::string get_text(const WinPage& page);

    // If true, use the (approximate) glyph bbox info supplied by the caller as-is;
    // reserved hook for callers that later plug in real glyph-outline bboxes.
    bool accurate_bboxes = false;
    // If true, never insert synthetic space characters between glyphs.
    bool inhibit_spaces = false;
    // If true, do NOT expand ligatures (ff, fi, fl, ffi, ffl, st, and Unicode
    // presentation forms) into their constituent characters.
    bool preserve_ligatures = false;
    // If true, do NOT normalize whitespace variants (tab, nbsp, unicode spaces...) to ' '.
    bool preserve_whitespace = false;
    // If true, run the fake-bold detection pass (scans previously emitted chars
    // on the page for overlaid duplicate glyphs). 
    bool collect_styles = true;
    bool collect_scene = true;
    bool collect_text_trace = true;
    bool encode_image_data = true;
    // Whether to attempt to join hyphenated words across lines.
    bool dehyphenate = true;

private:
    void add_char_imp(int c, int glyph, float adv, float matrix[6], const std::string& font_name, 
                      float size, uint32_t color, bool bold, bool italic, bool serif, bool mono,
                      int wmode, int bidi, bool force_new_line, float ascender, float descender, bool is_synthetic_space,
                      int text_trace_index);
    void stamp_scene_item(WinPageSceneItem& item);
    void index_last_character();
    bool check_for_fake_bold(const std::string& font_name, int c, Vec2 p,
                             float size, uint32_t color);
    struct GlyphLocation { size_t block, line, character; };
    bool fake_bold_index_dirty_ = false;
    GlyphPositionIndex fake_bold_index_;
    std::vector<GlyphLocation> fake_bold_locations_;

    WinPage page;
    WinBlock* cur_block;
    WinLine* cur_line;
    WinLine* last_line;

    int last_char;
    int last_bidi;
    Vec2 pen;
    Vec2 lag_pen;
    Vec2 start;
    bool new_obj;
    bool maybe_bullet;
    bool last_was_fake_bold;
    std::vector<WinTextTraceGlyph> text_trace_glyphs;
    int next_paint_order = 0;
    int next_scene_invocation_id = 0;
    std::vector<int> scene_invocation_stack;
    int current_source_content_obj_id = -1;
    int active_text_trace_index_ = -1;
};

} // namespace WinExtract
