#include <unordered_map>
#ifndef WINEXTRACT_PDF_ENGINE_HPP
#define WINEXTRACT_PDF_ENGINE_HPP

#pragma once
#include <vector>
#include <string>
#include <string_view>
#include <map>
#include <set>
#include <memory>
#include <array>
#include <cstdint>
#include <functional>
#include <ctime>
#include "extractor_logic.hpp"
#include "decoder_inflate.hpp"
#include "mapped_file.hpp"
#include "preview_pdf.hpp"
#include <mutex>
#include <shared_mutex>
#include "pdf_font_metrics.hpp"

namespace WinExtract {

using WinUnicodeSequence = std::vector<int>;
using WinFontUnicodeMap = std::unordered_map<std::string, std::shared_ptr<const std::unordered_map<int, WinUnicodeSequence>>>;
using WinFontWidthMap  = std::unordered_map<std::string, std::shared_ptr<const std::unordered_map<int, float>>>;
using WinFontW2Map = std::unordered_map<std::string, std::shared_ptr<const WinW2MetricsMap>>;
using WinFontCodeBytesMap = std::unordered_map<std::string, int>;

struct WinCodeSpaceRange {
    int nbytes = 1;
    uint32_t low = 0;
    uint32_t high = 0;
};

using WinFontCodeSpaceMap = std::unordered_map<std::string, std::shared_ptr<const std::vector<WinCodeSpaceRange>>>;

using WinFontMatrixMap = std::unordered_map<std::string, std::array<float, 6>>;

struct WinFontVerticalMetrics {
    float ascender = 0.8f;
    float descender = -0.2f;
    std::string base_font;
    int flags = 0;
    float font_weight = 400.0f;
    bool is_bold = false;
    bool is_italic = false;
    bool is_serif = false;
    bool is_mono = false;
    int wmode = 0;
};

using WinFontVerticalMetricsMap = std::unordered_map<std::string, WinFontVerticalMetrics>;

enum class WinColorSpaceKind {
    Unknown = 0,
    DeviceGray,
    DeviceRGB,
    DeviceCMYK,
    Lab,
    ICCBased,
    Separation,
    DeviceN,
    Indexed,
    Pattern,
};

enum class WinIccCurveType {
    Identity = 0,
    Gamma,
    Table,
};

struct WinIccCurve {
    WinIccCurveType type = WinIccCurveType::Identity;
    float gamma = 1.0f;
    std::vector<float> table;
};

struct WinColorSpaceDef {
    WinColorSpaceKind kind = WinColorSpaceKind::Unknown;
    WinColorSpaceKind alt_kind = WinColorSpaceKind::Unknown;
    int alt_component_count = 0;
    int component_count = 0;
    // Indexed color spaces retain the complete base space and lookup table so
    // the interpreter can resolve the index to actual base-space components.
    int indexed_high_value = -1;
    std::vector<uint8_t> indexed_lookup;
    std::shared_ptr<const WinColorSpaceDef> indexed_base_space;
    bool has_tint_transform = false;
    int tint_function_type = -1;
    int tint_input_count = 0;
    int tint_output_count = 0;
    float tint_n = 1.0f;
    std::vector<float> tint_domain;
    std::vector<float> tint_range;
    std::vector<float> tint_c0;
    std::vector<float> tint_c1;
    std::vector<int> tint_size;
    int tint_bits_per_sample = 0;
    std::vector<float> tint_encode;
    std::vector<float> tint_decode;
    std::vector<uint8_t> tint_samples;
    float lab_white_x = 0.9642f;
    float lab_white_y = 1.0000f;
    float lab_white_z = 0.8249f;

    // Optional ICCBased RGB profile data (matrix/TRC) for accurate conversion.
    bool has_icc_rgb_profile = false;
    int icc_profile_obj_id = -1;
    std::vector<uint8_t> icc_profile_data;
    bool icc_profile_decoded = false;
    std::array<float, 9> icc_rgb_to_xyz = {1.0f, 0.0f, 0.0f,
                                           0.0f, 1.0f, 0.0f,
                                           0.0f, 0.0f, 1.0f};
    WinIccCurve icc_trc_r;
    WinIccCurve icc_trc_g;
    WinIccCurve icc_trc_b;
};

using WinColorSpaceMap = std::unordered_map<std::string, WinColorSpaceDef>;
using WinExtGStateMap = std::unordered_map<std::string, WinSceneGraphicsState>;

struct WinPagePaintResource {
    int obj_id = -1;
    std::string dictionary;
    std::shared_ptr<const std::vector<uint8_t>> stream;
};
using WinPagePaintResourceMap = std::unordered_map<std::string, WinPagePaintResource>;

struct WinOutputIntent {
    int object_id = -1;
    std::string subtype;
    std::string output_condition;
    std::string output_condition_identifier;
    std::string registry_name;
    std::string info;
    std::string raw_dictionary;
    int destination_profile_object_id = -1;
    std::string destination_profile_dictionary;
    std::vector<uint8_t> destination_profile_data;
    bool destination_profile_decoded = false;
};

struct WinImageMaskXObject {
    int obj_id = -1;
    int width = 0;
    int height = 0;
    int bits_per_component = 0;
    bool image_mask = false;
    bool interpolate = false;
    bool stream_decoded = false;
    std::string color_space;
    std::string filter;
    std::vector<float> decode;
    std::vector<float> matte;
    std::shared_ptr<const std::vector<uint8_t>> stream_ptr;
};

struct WinImageEncodingCacheBudget {
    std::mutex mutex;
    size_t cached_bytes = 0;
    size_t max_bytes = 32u * 1024u * 1024u;
};

struct WinImageEncodedData {
    std::mutex mutex;
    std::shared_ptr<WinImageEncodingCacheBudget> budget;
    std::vector<uint8_t> bytes;
    std::string extension;
    int width = 0;
    int height = 0;
    bool ready = false;
    bool disabled = false;
};

struct WinImageXObject {
    int obj_id = -1;
    int smask_obj_id = -1;
    int mask_obj_id = -1;
    int width = 0;
    int height = 0;
    int bits_per_component = 8;
    int smask_in_data = 0;
    bool image_mask = false;
    bool interpolate = false;
    std::string color_space;
    std::string filter;
    std::vector<float> decode;
    // /Mask color-key ranges, when /Mask is an array rather than an image ref.
    std::vector<float> mask_color_key;
    bool stream_decoded = false;
    // The stream has had all filters before a final DCTDecode filter applied,
    // and still contains JPEG bytes for the image decoder.
    bool dct_encoded_after_filters = false;
    bool jpeg_passthrough_safe = false;
    bool metadata_only = false;
    std::function<void(WinImageXObject&)> load_stream;
    WinImageMaskXObject mask_image;
    WinImageMaskXObject soft_mask_image;
    std::shared_ptr<const std::vector<uint8_t>> stream_ptr;
    std::shared_ptr<const std::vector<uint8_t>> smask_ptr;
    std::vector<uint8_t> indexed_palette;
    // Shared by copies of the same resource map so repeated placements can
    // reuse the converted image payload without keeping an unbounded cache.
    std::shared_ptr<WinImageEncodedData> encoded_data_cache;
};

using WinImageXObjectMap = std::unordered_map<std::string, WinImageXObject>;

// A Type 3 glyph is executable PDF graphics content (CharProc), not a font
// outline. Keep the decoded program and font-space metrics available to the
// interpreter so glyphs can contribute their actual vector scene operations.
struct WinType3CharProc {
    int font_object_id = -1;
    int charproc_object_id = -1;
    int pdf_char_code = -1;
    std::vector<int> pdf_char_codes;
    std::string glyph_name;
    std::vector<int> unicode;
    float width = 0.0f;
    std::array<float, 4> font_bbox = {0, 0, 0, 0};
    std::array<float, 6> font_matrix = {0.001f, 0, 0, 0.001f, 0, 0};
    bool has_font_bbox = false;
    bool has_width = false;
    bool has_charproc = false;
    bool decoded = false;
    std::string charproc_dictionary;
    std::vector<uint8_t> decoded_program;
};

using WinType3CharProcMap = std::unordered_map<std::string, std::unordered_map<int, WinType3CharProc>>;

struct WinFormXObject {
    std::shared_ptr<const std::vector<uint8_t>> stream_ptr;
    WinFontUnicodeMap font_unicode_map;
    WinFontWidthMap font_width_map;
    WinFontCodeBytesMap font_code_bytes_map;
    WinFontCodeSpaceMap font_codespace_map;
    WinFontMatrixMap font_matrix_map;
    WinFontVerticalMetricsMap font_vertical_metrics_map;
    WinFontW2Map font_w2_map;
    WinColorSpaceMap color_space_map;
    WinExtGStateMap ext_gstate_map;
    WinPagePaintResourceMap shading_map;
    WinPagePaintResourceMap pattern_map;
    WinType3CharProcMap type3_charproc_map;
    std::array<float, 6> matrix = {1, 0, 0, 1, 0, 0};
    // True when this Form uses its caller's image-resource scope. In that case
    // scene extraction must keep the caller's image lookup prefix unchanged.
    bool inherit_image_xobject_prefix = false;
    bool has_bbox = false;
    std::array<float, 4> bbox = {0, 0, 0, 0};
    int obj_id = -1;
    bool is_transparency_group = false;
    std::string transparency_group_color_space;
    bool transparency_group_isolated = false;
    bool transparency_group_knockout = false;
    std::string transparency_group_dictionary;
    std::shared_ptr<std::unordered_map<std::string, WinFormXObject>> children;
};

using WinFormXObjectMap = std::unordered_map<std::string, WinFormXObject>;


struct WinPdfObject {
    int id = 0;
    int gen = 0;
    std::string dict;
    std::string body;
    std::vector<uint8_t> stream;
    bool is_stream = false;
};

struct WinPageGeometry {
    Rect mediabox = {0, 0, 595, 842};
    Rect cropbox = {0, 0, 595, 842};
    int rotate = 0;
    float user_unit = 1.0f;
};

// Language-neutral result returned by the native page-scene pipeline.
struct WinExtractedPage {
    WinPage page;
    WinPageGeometry geo;
    std::vector<WinTextTraceGlyph> text_trace;
};

struct WinPageSceneRenderedData {
    WinExtractedPage extracted;
    winnerz::PreviewImage raster;
    std::string render_scope = "page_graphics_composite";
    std::string renderer = "PDFium";
    std::string text_hide_scope = "page_text_objects";
};

// One annotation appearance stream (normal, rollover, or down).
struct WinPageAnnotationAppearance {
    std::string mode;
    std::string state_name;
    int object_id = -1;
    std::string resource_name;
    std::string raw_dictionary;
    std::string resources_dictionary;
    std::vector<uint8_t> decoded_stream;
    std::array<float, 4> bbox = {0, 0, 0, 0};
    std::array<float, 6> matrix = {1, 0, 0, 1, 0, 0};
    bool present = false;
    bool has_bbox = false;
    bool has_matrix = false;
    bool stream_decoded = false;
    bool state_unresolved = false;
};

// Page annotation metadata needed by a converter to place link/form/comment
// objects. Each available appearance mode can be selected for scene extraction.
struct WinPageAnnotation {
    int object_id = -1;
    std::array<WinPageAnnotationAppearance, 3> appearances;
    std::string subtype;
    std::string raw_dictionary;
    std::string contents_raw;
    Rect rect = {0, 0, 0, 0};
    bool has_rect = false;
    int flags = 0;
    int struct_parent_key = -1;
    int structure_object_id = -1;
    int structure_parent_object_id = -1;
    int structure_reading_order = -1;
    std::string structure_role;
    std::vector<std::string> structure_path;
    std::string actual_text;
};

struct WinPageStructureMark {
    int mcid = -1;
    int structure_object_id = -1;
    int parent_structure_object_id = -1;
    int page_object_id = -1;
    std::string role;
    std::string alt_raw;
    std::string title_raw;
    int content_stream_obj_id = -1;
    int annotation_obj_id = -1;
    int reading_order = -1;
    bool is_object_reference = false;
    std::string actual_text;
    std::string mapping_source;
    std::vector<std::string> structure_path;
};

struct WinGlyphMetric {
    uint32_t glyph_id = 0;
    bool available = false;
    bool from_embedded_font = false;
    int units_per_em = 0;
    float advance_x = 0.0f;
    float advance_y = 0.0f;
    Rect bbox = {0, 0, 0, 0}; // font design units, y axis points upward
    std::vector<int> unicode; // Unicode values in the embedded/system font cmap
    bool has_outline = false;
    std::vector<WinScenePathSegment> outline; // M/L/C/Z in font design units, y axis points upward
};

struct WinGlyphIdentity {
    int cid = -1;
    int gid = -1;
    bool composite_font = false;
};

class WinPdfDocument {
public:
    static std::shared_ptr<WinPdfDocument> open(const std::string& path);
    static std::shared_ptr<WinPdfDocument> open_from_memory(const std::vector<uint8_t>& data);
    int count_pages() const;
    std::vector<uint8_t> get_page_content(int page_idx);
    std::vector<uint8_t> get_page_content_with_sources(int page_idx);
    bool is_encrypted() const { return encrypted_; }
    WinFontUnicodeMap get_page_font_unicode_map(int page_idx);
    WinFontWidthMap   get_page_font_width_map(int page_idx);
    WinFontCodeBytesMap get_page_font_code_bytes_map(int page_idx);
    WinFontCodeSpaceMap get_page_font_codespace_map(int page_idx);
    WinFontMatrixMap get_page_font_matrix_map(int page_idx);
    WinFontVerticalMetricsMap get_page_font_vertical_metrics_map(int page_idx);
    WinFontW2Map get_page_font_w2_map(int page_idx);
    WinColorSpaceMap get_page_color_space_map(int page_idx);
    WinExtGStateMap get_page_ext_gstate_map(int page_idx);
    WinPagePaintResourceMap get_page_shading_map(int page_idx);
    WinPagePaintResourceMap get_page_pattern_map(int page_idx);
    std::vector<WinPageAnnotation> get_page_annotations(int page_idx, bool include_structure = true);
    std::shared_ptr<const WinFormXObjectMap> get_page_form_xobject_map(int page_idx);
    std::shared_ptr<const WinImageXObjectMap> get_page_image_xobject_map(int page_idx,
                                                                         bool decode_images = true,
                                                                         bool lazy_images = false);
    std::shared_ptr<const WinImageXObjectMap> get_page_image_xobject_map(int page_idx,
                                                                         bool decode_images,
                                                                         bool lazy_images,
                                                                         bool text_extraction);
    WinPageGeometry   get_page_geometry(int page_idx);
    WinExtractedPage get_page_scene_data(int page_idx,
                                         const std::string& appearance_mode = "normal",
                                         bool include_trace_ink_geometry = false);
    WinExtractedPage get_page_extracted_data(int page_idx,
                                            const std::string& appearance_mode = "normal",
                                            bool include_trace_ink_geometry = false);
    WinExtractedPage get_page_text_data(int page_idx, bool encode_image_data = true,
                                        bool collect_text_trace = true);
    std::string get_page_paragraphs_json(int page_idx, bool sort_output = false);
    std::string get_page_layout_json(int page_idx, bool sort_output = false);
    std::string get_page_paragraphs_with_layout_json(int page_idx, bool sort_output = false);
    bool get_page_scene_rendered_data(int page_idx,
                                      float scale,
                                      const std::array<float, 4>* clip,
                                      WinPageSceneRenderedData& out,
                                      std::string* error_message = nullptr,
                                      const std::string& appearance_mode = "normal");
    bool render_page_preview(int page_idx,
                             float scale,
                             const std::array<float, 4>* clip,
                             winnerz::PreviewImage& out_image,
                             std::string* error_message = nullptr,
                             bool hide_text = false) const;
    std::vector<WinOutputIntent> get_document_output_intents();
    bool has_structure_tree();
    int get_page_struct_parents_key(int page_idx);
    std::vector<WinPageStructureMark> get_page_structure_marks(int page_idx);
    std::vector<WinType3CharProc> get_type3_charprocs(int font_obj_id);
    WinType3CharProcMap get_page_type3_charprocs_map(int page_idx);
    // Save a new PDF by replacing a page's /Contents with a new decoded stream.
    // The output is written as an incremental update to preserve original objects.
    bool save_page_content_incremental(int page_idx,
                                       const std::vector<uint8_t>& decoded_stream,
                                       const std::string& output_path);
                                       
    std::vector<uint8_t> save_multiple_pages_content_incremental_to_bytes(
        const std::map<int, std::vector<uint8_t>>& pages_streams,
        const std::map<int, std::vector<uint8_t>>& updated_xobjects = {});
    bool save_multiple_pages_content_incremental(
        const std::map<int, std::vector<uint8_t>>& pages_streams,
        const std::string& output_path,
        const std::map<int, std::vector<uint8_t>>& updated_xobjects = {});
        
    int get_max_obj_id();
    std::vector<uint8_t> save_incremental_update(
        const std::map<int, std::string>& updated_objects,
        const std::map<int, std::string>& new_objects);
        
    int get_page_id(int page_idx) const { return page_ids[page_idx]; }
    
    void clear_page_cache();

    std::map<std::string, int> get_page_font_name_to_id(int page_idx);
    bool patch_font_unicode_map_lazily(int font_obj_id);
    std::shared_ptr<const std::unordered_map<int, WinUnicodeSequence>> get_font_unicode_map_by_id(int font_obj_id);
    
    std::vector<uint8_t> get_embedded_font_stream(int font_obj_id);
    std::vector<WinGlyphMetric> get_glyph_metrics(
        int font_obj_id, const std::vector<uint32_t>& glyph_ids);
    WinGlyphIdentity resolve_glyph_identity(int font_obj_id, int pdf_char_code);
    
    struct CidToGidMapData {
        bool has_map = false;
        bool identity = false;
        std::vector<uint16_t> values;
    };
    bool resolve_type0_descendant_font(const WinPdfObject& font_obj, WinPdfObject& descendant_font_obj);
    bool resolve_font_descriptor_dict(const WinPdfObject& font_obj, std::string& descriptor_dict);
    CidToGidMapData load_cid_to_gid_map(const WinPdfObject& font_obj);
    void fill_missing_unicode_from_freetype(const WinPdfObject& font_obj, std::unordered_map<int, std::vector<int>>& unicode_map, const std::map<int, std::string>& diff_names);

    
    WinPdfObject read_obj(int id);
    
private:
    struct ObjStreamEntry {
        int container_id = 0;
        int item_index = -1;
    };

    struct ObjStreamInfo {
        int first = 0;
        std::vector<std::pair<int, int>> items; // (object id, relative offset)
        std::vector<uint8_t> decoded;
    };

    MappedFile mapped_file_;
    std::string_view file_view_;  
    std::vector<uint8_t> data_;    

    std::map<int, size_t> xref; // ID -> Offset
    int root_id = 0;
    std::vector<int> page_ids;
    std::vector<int> fallback_content_ids;

    bool objstm_index_ready = false;
    std::map<int, ObjStreamInfo> objstm_infos;      // ObjStm object id -> decoded info
    std::map<int, ObjStreamEntry> objstm_lookup;    // object id -> ObjStm location
    std::map<int, WinPdfObject> object_cache;       // resolved object cache
    WinFormXObjectMap form_xobjects_;

    bool encrypted_ = false;

    // Cached font maps per font object ID
    std::unordered_map<int, std::shared_ptr<const std::unordered_map<int, WinUnicodeSequence>>> cached_unicode_maps;
    std::unordered_map<int, std::shared_ptr<const std::unordered_map<int, float>>> cached_width_maps;
    std::unordered_map<int, int> cached_code_bytes_maps;
    std::unordered_map<int, std::shared_ptr<const std::vector<WinCodeSpaceRange>>> cached_codespace_maps;
    std::unordered_map<int, std::array<float, 6>> cached_matrix_maps;
    std::unordered_map<int, WinFontVerticalMetrics> cached_vertical_metrics_maps;
    std::unordered_map<int, std::shared_ptr<const WinW2MetricsMap>> cached_w2_maps;
    std::unordered_map<int, std::shared_ptr<const std::vector<uint8_t>>> cached_decoded_streams;
    std::set<int> cached_dct_encoded_streams;
    std::unordered_map<std::string, std::shared_ptr<WinImageEncodedData>> cached_encoded_image_payloads;
    std::shared_ptr<WinImageEncodingCacheBudget> image_encoding_cache_budget =
        std::make_shared<WinImageEncodingCacheBudget>();
    std::unordered_map<int, WinImageMaskXObject> cached_image_masks;
    std::unordered_map<int, std::shared_ptr<const WinImageXObjectMap>> cached_page_image_metadata_maps;
    std::unordered_map<int, std::shared_ptr<const WinImageXObjectMap>> cached_page_text_image_metadata_maps;
    std::unordered_map<int, std::shared_ptr<const WinImageXObjectMap>> cached_page_lazy_image_maps;
    std::unordered_map<int, std::shared_ptr<const WinFormXObjectMap>> cached_page_xobject_maps;
    std::unordered_map<int, std::string> cached_page_resources_dicts;
    std::unordered_map<int, WinPageGeometry> cached_page_geometries;
    std::unordered_map<int, std::map<std::string, int>> cached_page_font_name_ids;
    std::unordered_map<std::string, std::shared_ptr<const WinFormXObjectMap>> cached_resource_xobject_maps;
    std::unordered_map<int, WinExtGStateMap> cached_page_ext_gstate_maps;
    std::unordered_map<int, WinPagePaintResourceMap> cached_page_shading_maps;
    std::unordered_map<int, WinPagePaintResourceMap> cached_page_pattern_maps;
    
    std::unordered_map<int, std::shared_ptr<const WinImageXObjectMap>> cached_page_image_xobject_maps;
    std::unordered_map<std::string, std::shared_ptr<const WinImageXObjectMap>> cached_resource_image_xobject_maps;

    mutable std::recursive_mutex cache_mutex;
    std::recursive_mutex objstm_mutex;

    void parse_xref();
    std::vector<uint8_t> get_page_content_impl(int page_idx, bool include_source_markers);
    const std::string& get_page_resources_dictionary(int page_idx);
    WinExtGStateMap parse_ext_gstate_map_from_resources(const std::string& resources_dict);
    WinPagePaintResourceMap parse_page_paint_resources(const std::string& resources_dict,
                                                       const std::string& resource_key);
    void build_objstm_index();
    void load_objstm(int container_id);
    WinPdfObject read_obj_from_offset(int id, size_t offset);
    WinPdfObject read_obj_from_objstm(int id);
    void find_pages();
    void collect_page_nodes(int node_id);
    void build_fallback_pages_from_streams();
    static bool looks_like_text_content_stream(const std::vector<uint8_t>& bytes);
    static int parse_ref_id_after_key(const std::string& dict, const std::string& key);
    std::vector<int> parse_ref_array_after_key(const std::string& dict, const std::string& key);
    static bool is_page_object(const std::string& dict);
    static bool has_flate_filter(const std::string& dict);
    static bool is_type0_font_dict(const std::string& dict);
};

class WinPdfInterpreter {
public:
    static void run(const std::vector<uint8_t>& stream, WinTextExtractor& dev,
                   const WinFontUnicodeMap& font_unicode_map = {},
                   const WinFontWidthMap&   font_width_map   = {},
                   const WinFontCodeBytesMap& font_code_bytes_map = {},
                   const WinFontCodeSpaceMap& font_codespace_map = {},
                   const WinFontMatrixMap& font_matrix_map = {},
                   const WinFontVerticalMetricsMap& font_vertical_metrics_map = {},
                   const WinFontW2Map& font_w2_map = {},
                   const WinColorSpaceMap& color_space_map = {},
                   std::shared_ptr<const WinFormXObjectMap> form_xobject_map = nullptr,
                   std::shared_ptr<const WinImageXObjectMap> image_xobject_map = nullptr,
                   const float* initial_ctm = nullptr,
                   int recursion_depth = 0,
                   const Rect* page_mediabox = nullptr,
                   const Rect* inherited_clip_box = nullptr,
                   const uint32_t* inherited_fill_color = nullptr,
                   const uint32_t* inherited_stroke_color = nullptr,
                   const WinColorSpaceDef* inherited_fill_space = nullptr,
                   const WinColorSpaceDef* inherited_stroke_space = nullptr,
                   const int* inherited_text_render_mode = nullptr,
                   const float* inherited_line_width = nullptr,
                   const WinExtGStateMap* ext_gstate_map = nullptr,
                   const WinSceneGraphicsState* inherited_scene_state = nullptr,
                   const std::vector<WinSceneClipPath>* inherited_clip_paths = nullptr,
                   int inherited_source_content_obj_id = -1,
                   const WinPagePaintResourceMap* shading_map = nullptr,
                   const WinPagePaintResourceMap* pattern_map = nullptr,
                   const WinType3CharProcMap* type3_charproc_map = nullptr,
                   std::string image_xobject_prefix = {});

private:
    struct State {
        float ctm[6];
        float trm[6];
        float font_size;
    };
};

} // namespace WinExtract

#endif // WINEXTRACT_PDF_ENGINE_HPP
