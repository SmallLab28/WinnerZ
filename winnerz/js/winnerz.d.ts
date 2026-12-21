/**
 * winnerz.d.ts
 * TypeScript declarations cho WinnerZ WASM + winnerz_wrapper.js
 */

// ═══════════════════════════════════════════════════════════════════════════════
// 1. Data structures (từ JSON responses của C++)
// ═══════════════════════════════════════════════════════════════════════════════

export type BBox = [number, number, number, number];
export type Point2 = [number, number];
export type QuadPoints = [Point2, Point2, Point2, Point2];

export interface WasmChar {
  c: string;
  u: number;
  /** Direct index into get_text_trace(); null for synthetic/unmatched characters. */
  text_trace_index?: number | null;
  origin: [number, number];
  ascender: number;
  descender: number;
  bbox: BBox;
  bidi: number;
  wmode: number;
  flags: number;
}

export interface WasmSpan {
  text: string;
  bbox: BBox;
  origin: [number, number];
  font: string;
  size: number;
  ascender: number;
  descender: number;
  color: string;
  flags: number;
  chars?: WasmChar[];
}

export interface WasmLine {
  bbox: BBox;
  wmode: number;
  dir: [number, number];
  spans: WasmSpan[];
}

export interface WasmBlock {
  type: 0 | 1;
  bbox: BBox;
  lines?: WasmLine[]; // type 0
  width?: number;     // type 1
  height?: number;    // type 1
  ext?: string;       // type 1
  image?: Uint8Array; // type 1
}

export interface WasmPageDict {
  page_num: number;
  width: number;
  height: number;
  blocks: WasmBlock[];
}

export interface WasmSimpleBlock {
  bbox: BBox;
  text: string;
  type: 0 | 1;
  block_no: number;
}

export interface TextParagraph {
  /** Page-local layout ID; combine with parent_id for a unique layout path. */
  id: string;
  parent_id: string | null;
  region_id: string | null;
  /** Geometric column candidate; confidence is zero when the column is unknown. */
  column_id: string | null;
  spans_columns: boolean;
  layout_kind: 'column_paragraph' | 'spanning_block' | 'unknown';
  order: number | null;
  reading_order_scope: string | null;
  reading_order_confidence: number;
  layout_classification: 'paragraph_candidate' | 'unknown';
  layout_confidence: number;
  column_confidence: number;
  layout_source: 'tagged_structure_unmapped' | 'unknown' | 'geometric_inference';
  text: string;
  bbox: BBox;
  block_no: number;
  classification: 'paragraph_candidate';
  confidence: number;
  /** Full set of non-whitespace font/size pairs shared by all grouped lines. */
  font_signature: Array<{ font: string; size_pt: number }>;
  /** Set only when the line has one font/size pair throughout. */
  font_size_pt: number | null;
  font_match_confidence: number;
  lines: Array<{
    text: string;
    bbox: BBox;
    baseline: number;
    baseline_origin: Point2;
    direction: Point2;
    wmode: number;
    block_no: number;
    line_no: number;
    font_signature: Array<{ font: string; size_pt: number }>;
    font_style_confidence: number;
    runs: WasmSpan[];
  }>;
  /** Baseline-to-baseline gaps in page coordinates. */
  line_gaps: number[];
  /** PDF line geometry does not establish whether a visual boundary was a hard break. */
  line_breaks: Array<{
    after_line: number;
    kind: 'visual_line_boundary';
    hard_break: null;
    source: 'pdf_positioning';
    confidence: 0;
  }>;
  /** Extra gap beyond the local typical line gap; null when no neighboring line exists. */
  baseline_gap_before_pt: number | null;
  baseline_gap_after_pt: number | null;
  paragraph_spacing_before_pt: number | null;
  paragraph_spacing_after_pt: number | null;
  paragraph_spacing_confidence: number;
  paragraph_spacing_source: 'excess_baseline_gap_estimate';
  alignment: 'left' | 'right' | 'center' | 'mixed' | 'unknown';
  alignment_confidence: number;
  /** Positive values mean the first line is shifted forward from following lines. */
  first_line_indent_pt: number | null;
  first_line_indent_confidence: number;
  tab_candidates: Array<{
    line_no: number;
    after_run: number;
    position_pt: number | null;
    gap_pt: number | null;
    kind: 'explicit_tab_character' | 'geometric_gap_candidate';
    source: 'unicode_text' | 'geometry';
    confidence: number;
  }>;
}

export interface PageRect {
  x0: number;
  y0: number;
  x1: number;
  y1: number;
  width: number;
  height: number;
}

export type WasmFontBasenameMap = Record<string, string>;

export interface GlyphTrace {
  /** Deterministic within an unchanged document/page extraction. */
  id: string;
  /** Zero-based index used by layout characters and text_glyph scene items. */
  trace_index: number;
  paint_order: number;
  source_content_obj_id: number | null;
  pdf_char_code: number;
  cid: number | null;
  gid: number | null;
  font_obj_id: number;
  font_resource: string;
  font_name: string;
  unicode: number[];
  text: string;
  origin: [number, number];
  text_matrix: [number, number, number, number, number, number];
  ctm: [number, number, number, number, number, number];
  glyph_matrix: [number, number, number, number, number, number];
  font_size: number;
  stroke_line_width: number;
  stroke_miter_limit: number;
  natural_advance_em: number;
  advance: [number, number];
  has_quad: boolean;
  /** Logical glyph-cell quad in PDF user space; this is not an ink-outline contour. */
  quad_pdf: QuadPoints | null;
  /** Same quad transformed into cropped page coordinates (top-left origin). */
  quad_page: QuadPoints | null;
  bbox_pdf: BBox | null;
  bbox_page: BBox | null;
  /** Geometric glyph ink bounds before clipping, in cropped page coordinates. */
  ink_bbox_page: BBox | null;
  /** Conservative visible ink bounds after page and PDF clipping constraints. */
  visible_ink_bbox_page: BBox | null;
  ink_bbox_confidence: 'exact' | 'estimated' | 'unavailable' | 'no_paint' | 'clipped_out';
  visible_ink_bbox_confidence: 'exact' | 'estimated' | 'unavailable' | 'no_paint' | 'clipped_out';
  ink_bbox_is_exact: boolean;
  visible_ink_bbox_is_exact: boolean;
  ink_bbox_source: 'embedded_font_outline' | 'substitute_font_outline' | 'font_metrics' | 'type3_scene_paths' | 'unavailable' | string;
  baseline_pdf: [Point2, Point2] | null;
  baseline_page: [Point2, Point2] | null;
  direction_pdf: Point2 | null;
  direction_page: Point2 | null;
  advance_page: Point2 | null;
  char_spacing: number;
  word_spacing: number;
  horizontal_scaling: number;
  text_rise: number;
  writing_mode: number;
  text_render_mode: number;
  rendering_intent: string;
  flatness_tolerance: number;
  fill_color: number;
  stroke_color: number;
  fill_color_space: string;
  fill_color_components: number[];
  stroke_color_space: string;
  stroke_color_components: number[];
  marked_content_tags: string[];
  marked_content_id: number | null;
  optional_content_name: string | null;
  optional_content_obj_id: number | null;
  optional_content_dictionary: string | null;
  fill_alpha: number;
  stroke_alpha: number;
  alpha_is_shape: boolean;
  text_knockout: boolean;
  blend_mode: string;
  blend_mode_raw: string | null;
  soft_mask_mode: string;
  soft_mask_obj_id: number | null;
  soft_mask_dictionary: string | null;
  soft_mask_transfer_obj_id: number | null;
  soft_mask_background: number[];
  overprint_fill: boolean;
  overprint_stroke: boolean;
  overprint_mode: number;
  has_overprint_fill: boolean;
  has_overprint_stroke: boolean;
  has_overprint_mode: boolean;
  transparency_group_obj_id: number | null;
  transparency_group_color_space: string | null;
  transparency_group_dictionary: string | null;
  transparency_group_isolated: boolean;
  transparency_group_knockout: boolean;
  has_transparency_group: boolean;
  actual_text: string | null;
  word_space: boolean;
  clipped: boolean;
  has_clip_box: boolean;
  clip_box: BBox | null;
  clip_paths: PageSceneClipPath[];
  is_composite_font: boolean;
  tj_adjustments_before: Array<{pdf_operand: number, advance: number}>;
}

export interface GlyphMetric {
  glyph_id: number;
  available: boolean;
  units_per_em: number;
  advance: [number, number];
  bbox: BBox;
  unicode: number[];
  bbox_units: string;
  has_outline: boolean;
  /** M/L/C/Z contours in font design units, y axis points upward; apply the glyph matrix / units_per_em. */
  outline: PageScenePathCommand[];
}

export interface PageGeometry {
  mediabox: BBox;
  cropbox: BBox;
  rotation: number;
  user_unit: number;
  coordinate_system: string;
  pdf_to_page_matrix: [number, number, number, number, number, number];
  pdf_to_page_points_matrix: [number, number, number, number, number, number];
  width: number;
  height: number;
  width_points: number;
  height_points: number;
}

export type PageScenePathCommand = {
  op: 'M' | 'L' | 'C' | 'Z';
  points: Array<[number, number]>;
};

export type PageSceneClipPath = {
  /** true means the PDF even-odd winding rule is used for this clip. */
  even_odd: boolean;
  path: PageScenePathCommand[];
};

export type PageSceneSourceRef = {
  role: 'font' | 'image_xobject' | 'image_soft_mask' | 'image_mask' | 'content_stream' |
    'shading_resource' | 'fill_pattern' | 'stroke_pattern' | 'annotation' | 'annotation_appearance' |
    'optional_content_group';
  object_id: number;
  resource_name: string;
};

export type ImageMaskDescriptor = {
  object_id: number; width: number; height: number; bits_per_component: number;
  image_mask: boolean; interpolate: boolean; stream_decoded: boolean;
  color_space: string; filter: string; decode: number[]; matte: number[];
  stream: Uint8Array | null;
};

export type PageSceneItemBase = {
  /** Deterministic within an unchanged document/page extraction. */
  id: string;
  paint_order: number;
  /** Direct link to get_text_trace(); null when this scene item is not a glyph. */
  text_trace_index: number | null;
  source_content_obj_id: number | null;
  source_object_id: number | null;
  source_refs: PageSceneSourceRef[];
  fill_alpha: number;
  stroke_alpha: number;
  alpha_is_shape: boolean;
  text_knockout: boolean;
  blend_mode: string;
  blend_mode_raw: string | null;
  rendering_intent: string;
  flatness_tolerance: number;
  soft_mask_mode: string;
  soft_mask_obj_id: number | null;
  soft_mask_dictionary: string | null;
  soft_mask_transfer_obj_id: number | null;
  soft_mask_background: number[];
  overprint_fill: boolean;
  overprint_stroke: boolean;
  overprint_mode: number;
  has_overprint_fill: boolean;
  has_overprint_stroke: boolean;
  has_overprint_mode: boolean;
  transparency_group_obj_id: number | null;
  transparency_group_color_space: string | null;
  transparency_group_dictionary: string | null;
  transparency_group_isolated: boolean;
  transparency_group_knockout: boolean;
  has_transparency_group: boolean;
  actual_text: string | null;
  bbox: BBox | null;
  has_bbox: boolean;
  clip_box: BBox | null;
  has_clip_box: boolean;
  /** Ordered clipping constraints intersected together. */
  clip_paths: PageSceneClipPath[];
  /** Conservative visible geometry in cropped page coordinates; null when unavailable or clipped out. */
  visible_bbox_page?: BBox | null;
  visible_bbox_confidence?: 'estimated_after_clip_bounds' | 'estimated_from_scene_bbox' | 'clipped_out' | 'invalid_geometry' | 'unavailable';
  visible_bbox_is_exact?: boolean;
  visible_bbox_source?: 'scene_bbox_and_clip_bounds' | string;
  marked_content_tags: string[];
  marked_content_id: number | null;
  optional_content_name: string | null;
  optional_content_obj_id: number | null;
  optional_content_dictionary: string | null;
};

export type PageSceneItem =
  | (PageSceneItemBase & {
      type: 'text_glyph'; text_trace_index: number; glyph: GlyphTrace;
      ink_bbox_page: BBox | null; visible_ink_bbox_page: BBox | null;
      ink_bbox_confidence: GlyphTrace['ink_bbox_confidence'];
      visible_ink_bbox_confidence: GlyphTrace['visible_ink_bbox_confidence'];
      ink_bbox_is_exact: boolean; visible_ink_bbox_is_exact: boolean;
      ink_bbox_source: GlyphTrace['ink_bbox_source'];
      quad_pdf?: QuadPoints; quad_page?: QuadPoints;
    })
  | (PageSceneItemBase & {
      type: 'image'; resource_name: string; resource_obj_id: number; resource_smask_obj_id: number | null;
      resource_mask_obj_id: number | null; image_mask: boolean; image_interpolate: boolean;
      image_smask_in_data: number; image_mask_color_key: number[];
      width: number; height: number; bits_per_component: number; color_space: string; filter: string;
      decode: number[]; indexed_palette_bytes: Uint8Array | null;
      transform: [number, number, number, number, number, number]
    })
  | (PageSceneItemBase & {
      type: 'inline_image'; transform: [number, number, number, number, number, number];
      raw_dictionary: string; width: number; height: number; bits_per_component: number;
      color_space: string; filter: string; encoded_data_bytes: Uint8Array;
    })
  | (PageSceneItemBase & {
      type: 'shading' | 'pattern' | 'annotation'; resource_kind: string; resource_name: string;
      resource_obj_id: number | null; raw_dictionary: string; transform: [number, number, number, number, number, number];
      resource_stream_bytes?: Uint8Array;
      annotation_obj_id?: number; appearance_obj_id?: number | null; subtype?: string;
      appearance_mode?: 'normal' | 'rollover' | 'down' | '';
      appearance_mode_requested?: 'normal' | 'rollover' | 'down'; appearance_mode_fallback?: boolean;
      appearance_raw_dictionary?: string; appearance_resources_dictionary?: string;
      appearance_stream_bytes?: Uint8Array | null;
      appearance_stream_decoded?: boolean;
      appearance_bbox?: [number, number, number, number] | null;
      appearance_matrix?: [number, number, number, number, number, number] | null;
      appearance_interpreted?: boolean;
      contents_raw?: string; flags?: number;
    })
  | (PageSceneItemBase & {
      type: 'vector_path'; paint_operator: string; fill: boolean; stroke: boolean;
      even_odd_fill: boolean; fill_color_rgb: number; stroke_color_rgb: number;
      fill_color_space: string; fill_color_components: number[];
      stroke_color_space: string; stroke_color_components: number[];
      path_source_ctm: [number, number, number, number, number, number] | null;
      line_width: number | null; line_cap: number; line_join: number; miter_limit: number;
      dash_phase: number; dashes: number[]; path: PageScenePathCommand[];
      fill_pattern_name?: string | null; fill_pattern_obj_id?: number | null;
      fill_pattern_dictionary?: string; fill_pattern_stream_bytes?: Uint8Array | null;
      stroke_pattern_name?: string | null; stroke_pattern_obj_id?: number | null;
      stroke_pattern_dictionary?: string; stroke_pattern_stream_bytes?: Uint8Array | null;
    });

export interface PageScene {
  scene_version: 3;
  page_index: number;
  coordinate_space: string;
  page_geometry: PageGeometry;
  color_spaces: Record<string, PageColorSpaceDefinition>;
  output_intents: PageOutputIntent[];
  tagged_structure_tree_present: boolean;
  struct_parents_key: number | null;
  structure_marks: PageStructureMark[];
  items: PageSceneItem[];
  has_unhandled_operators: boolean;
  unhandled_operators: string[];
  has_incomplete_scene: boolean;
  incomplete_features: string[];
  scene_operator_diagnostics: PageSceneOperatorDiagnostic[];
}

export interface PageSceneOperatorDiagnostic {
  code: string;
  operator: string;
  message: string;
  resource_name: string | null;
  source_content_obj_id: number | null;
  /** Byte offset in the interpreter's concatenated, source-marked content stream. */
  stream_offset: number;
}

export interface PageOutputIntent {
  object_id: number;
  subtype: string;
  output_condition: string;
  output_condition_identifier: string;
  registry_name: string;
  info: string;
  raw_dictionary: string;
  destination_profile_object_id: number | null;
  destination_profile_dictionary: string | null;
  destination_profile_decoded: boolean;
  destination_profile_bytes: Uint8Array | null;
}

export interface PageColorSpaceDefinition {
  kind: string;
  component_count: number;
  alt_kind: string;
  alt_component_count: number;
  lab_white_xyz: [number, number, number];
  has_tint_transform: boolean;
  tint_function_type: number;
  tint_input_count: number;
  tint_output_count: number;
  tint_n: number;
  tint_domain: number[];
  tint_range: number[];
  tint_c0: number[];
  tint_c1: number[];
  tint_size: number[];
  tint_bits_per_sample: number;
  tint_encode: number[];
  tint_decode: number[];
  tint_samples_bytes: Uint8Array | null;
  icc_profile_obj_id: number | null;
  icc_profile_decoded: boolean;
  /** ICC profile data is decoded when possible; otherwise this contains the original stream bytes. */
  icc_profile_bytes: Uint8Array | null;
  has_icc_rgb_profile: boolean;
  icc_rgb_to_xyz: number[];
  icc_trc_r: {type: number; gamma: number; table: number[]};
  icc_trc_g: {type: number; gamma: number; table: number[]};
  icc_trc_b: {type: number; gamma: number; table: number[]};
}

export interface PageStructureMark {
  mcid: number;
  structure_object_id: number | null;
  parent_structure_object_id: number | null;
  page_object_id: number | null;
  role: string;
  alt_raw: string | null;
  title_raw: string | null;
  content_stream_obj_id: number | null;
  annotation_obj_id: number | null;
  reading_order: number;
  is_object_reference: boolean;
  actual_text: string | null;
  mapping_source: string;
  structure_path: string[];
}

export interface Type3CharProc {
  font_obj_id: number;
  charproc_obj_id: number;
  pdf_char_code: number | null;
  pdf_char_codes: number[];
  glyph_name: string;
  unicode: number[];
  width: number | null;
  font_bbox: [number, number, number, number] | null;
  font_matrix: [number, number, number, number, number, number];
  has_charproc: boolean;
  decoded: boolean;
  charproc_dictionary: string;
  program?: Uint8Array;
  program_bytes?: Uint8Array;
  render_status: 'decoded_program_available_for_scene_interpretation' | 'unsupported_or_decode_failed';
}

export interface LayoutChar extends WasmChar {
  /** Direct engine linkage; null for synthetic spaces or unmapped ActualText. */
  text_trace_index: number | null;
}

export interface LayoutRun {
  id: string;
  parent_id: string;
  order: number;
  text: string;
  bbox: BBox;
  font: string | null;
  size: number | null;
  color: string | number | null;
  flags: number | null;
  chars?: LayoutChar[] | null;
  role: 'text_run' | 'unknown';
  confidence: number;
}

export interface LayoutLine {
  id: string;
  parent_id: string;
  order: number;
  text: string;
  bbox: BBox;
  block_no?: number;
  line_no?: number;
  baseline: Point2 | null;
  direction: Point2;
  wmode: number;
  runs: LayoutRun[];
  role: 'line' | 'unknown';
  confidence: number;
}

export interface LayoutParagraph {
  id: string;
  parent_id: string;
  order: number;
  text: string;
  bbox: BBox;
  classification: 'paragraph_candidate' | 'unknown';
  line_gaps: number[];
  lines: LayoutLine[];
  confidence: number;
}

export interface LayoutColumn {
  id: string;
  parent_id: string;
  order: number | null;
  bbox: BBox;
  classification: 'column_candidate' | 'unknown';
  confidence: number;
  paragraphs: LayoutParagraph[];
}

export interface LayoutRegion {
  id: string;
  parent_id: string | null;
  order: number | null;
  bbox: BBox;
  classification: 'page';
  confidence: number;
  columns: LayoutColumn[];
  spanning_blocks: Array<{
    id: string;
    parent_id: string;
    order: number;
    bbox: BBox;
    block_no: number;
    text: string;
    line_gaps: number[];
    lines: LayoutLine[];
    classification: 'unknown';
    confidence: number;
  }>;
}

export interface PageLayout {
  layout_version: 1;
  page_index: number;
  coordinate_space: string;
  structure_tree_present: boolean | null;
  structure_source: 'geometric_inference' | 'tagged_structure_unmapped' | 'unknown';
  reading_order_confidence: number;
  unknowns: string[];
  regions: LayoutRegion[];
}

/** Cấu trúc trả về khi Render Page (PDFium) */
export interface WasmRenderedPage {
  width: number;
  height: number;
  channels: number;
  stride: number;
  samples: Uint8Array;
  page_width_points: number;
  page_height_points: number;
  scale: number;
  rendered_bounds_points: BBox;
  has_rendered_bounds: boolean;
  rotation_degrees: number;
  background_rgba: [number, number, number, number];
  alpha_is_opaque: boolean;
  hide_text_requested: boolean;
  page_text_hidden: boolean;
  annotations_rendered: boolean;
}

/** Page-wide graphics composite; raster is not split into individual scene-item images. */
export interface PageSceneRendered {
  render_scope: 'page_graphics_composite';
  renderer: 'PDFium';
  hide_text_requested: boolean;
  text_hide_scope: 'page_text_objects';
  background_rgb: [number, number, number];
  scene: PageScene;
  raster: WasmRenderedPage;
}

/** Hình vẽ Vector từ PDFium */
export interface WasmDrawingItem {
  type: number;
  scissor_clip: BBox;
  fill_color?: { components: number[]; alpha: number };
  stroke_color?: { components: number[]; alpha: number };
}

// ═══════════════════════════════════════════════════════════════════════════════
// 2. Low-level C++ Embind interface (WasmDocument)
// ═══════════════════════════════════════════════════════════════════════════════

export interface WasmDocument {
  // ── Basic info ──────────────────────────────────────────────────────────────
  pageCount(): number;
  isEncrypted(): boolean;
  hasStructureTree(): boolean;
  pageRect(pageIndex: number): string;
  clearPageCache(): void;

  // ── Text extraction ─────────────────────────────────────────────────────────
  getTextPlain(pageIndex: number, sort?: boolean): string;
  getDict(pageIndex: number, sort?: boolean): string;
  getRawDict(pageIndex: number, sort?: boolean): string;
  getTextTrace(pageIndex: number): string;
  getParagraphsJson(pageIndex: number, sort?: boolean): string;
  getPageLayoutJson(pageIndex: number, sort?: boolean): string;
  getParagraphsWithLayoutJson(pageIndex: number, sort?: boolean): string;
  getPageScene(pageIndex: number, appearanceMode?: 'normal' | 'rollover' | 'down'): string;
  getPageSceneForAppearance(pageIndex: number, appearanceMode: 'normal' | 'rollover' | 'down'): string;
  getPageSceneRendered(pageIndex: number, scale: number, clip: number[] | Float32Array | null, appearanceMode?: 'normal' | 'rollover' | 'down'): PageSceneRendered;
  getPageGeometry(pageIndex: number): string;
  getBlocks(pageIndex: number, sort?: boolean): string;
  extractText(pageIndex: number): string;
  getAllText(): string;
  getJson(pageIndex: number, includeChars?: boolean, sort?: boolean): string;
  getAllDictsJson(includeChars?: boolean, sort?: boolean): string;

  // ── Font & Draw & Render (PDFium) ───────────────────────────────────────────
  getPageFontBasenames(pageIndex: number): string;
  getFonts(pageIndex: number): Array<{font_obj_id: number, name: string, basefont: string}>;
  getGlyphMetricsJson(fontObjId: number, glyphIds: number[]): string;
  getType3CharprocsJson(fontObjId: number): string;
  extractFont(fontObjId: number): Uint8Array | null;
  getImages(pageIndex: number): Array<{id: string, width: number, height: number, bpc: number, colorspace: string, filter: string, stream: Uint8Array | null}>;
  getDrawings(pageIndex: number): WasmDrawingItem[];
  renderPage(pageIndex: number, scale: number, clip: number[] | Float32Array | null, opts?: boolean | { hide_text?: boolean }): WasmRenderedPage;

  // ── Redaction (Trả về Uint8Array) ───────────────────────────────────────────
  redactPagesBytes(pageRectsMapJson: string): Uint8Array;
  redactRects(pageIndex: number, rectsJson: string): Uint8Array;

  // ── Insert (Trả về Uint8Array) ──────────────────────────────────────────────
  insertTextToPagesJson(jsonStr: string, fontsDir: string): Uint8Array;
  insertTextToPagesFitSpacingJson(jsonStr: string, fontsDir: string): Uint8Array;
  insertRectsToPagesJson(jsonStr: string): Uint8Array;

  // ── Lifecycle ───────────────────────────────────────────────────────────────
  delete(): void;
}

export interface WasmPdfiumEditorDoc {
  import_pages(src: WasmPdfiumEditorDoc, pageRange: string): void;
  save(incremental?: boolean): Uint8Array;
  clean_contents(pageIndex: number): void;
  insert_image_rgba(pageIndex: number, width: number, height: number, rgbaBytes: Uint8Array, rect: [number, number, number, number]): void;
  close(): void;
  delete(): void;
}

export interface WinnerzModule {
  // Constructor nhận Uint8Array thay vì string
  Document: new (pdfBytes: Uint8Array) => WasmDocument;
  /** PDFium editor (chỉ khi WINNERZ_USE_PDFIUM_PREVIEW=1) */
  PdfiumEditorDoc?: new (pdfBytes?: Uint8Array) => WasmPdfiumEditorDoc;
  FS: {
    mkdir(path: string): void;
    writeFile(path: string, data: Uint8Array | string): void;
    readFile(path: string): Uint8Array;
    unlink(path: string): void;
  };
  measureTextWidth(text: string, font_path: string, font_size: number, is_bold: boolean, is_italic: boolean): number;
}

declare function createWinnerzModule(options?: {
  locateFile?: (path: string, prefix: string) => string;
}): Promise<WinnerzModule>;

// ═══════════════════════════════════════════════════════════════════════════════
// 3. High-level wrapper API (winnerz_wrapper.js)
// ═══════════════════════════════════════════════════════════════════════════════

export declare class Page {
  readonly doc: Document;
  readonly index: number;
  readonly number: number;
  readonly rect: PageRect;

  /** Text extraction without collecting the page scene. Dictionary modes include images. */
  get_text(mode?: 'text' | 'dict' | 'rawdict' | 'json' | 'rawjson' | 'blocks' | 'paragraph' | 'paragraphs', sort?: boolean): string | WasmPageDict | WasmSimpleBlock[] | TextParagraph[];
  /** Explicitly collects the native scene/trace path for glyph placements. */
  get_text_trace(): GlyphTrace[];
  /** Collect ordered graphics and glyph scene data on demand. */
  get_page_scene(appearanceMode?: 'normal' | 'rollover' | 'down'): PageScene;
  get_page_scene_rendered(scale?: number, clip?: [number, number, number, number] | null, appearanceMode?: 'normal' | 'rollover' | 'down'): PageSceneRendered;
  /** Infer layout from the text extraction path. */
  get_page_layout(): PageLayout;
  get_page_geometry(): PageGeometry;
  get_page_font_basenames(): WasmFontBasenameMap;
  get_images(): Array<{
    id: string; width: number; height: number; bpc: number; colorspace: string; filter: string;
    stream: Uint8Array | null; smask_stream: Uint8Array | null; smask_obj_id: number | null;
    mask_obj_id: number | null; image_mask: boolean; interpolate: boolean; smask_in_data: number;
    mask_color_key: number[]; decode: number[]; stream_decoded: boolean;
    mask_image: ImageMaskDescriptor | null; soft_mask_image: ImageMaskDescriptor | null;
  }>;
  redact_text(rects: Array<[number, number, number, number]>): Uint8Array;

  /** Đã hỗ trợ trong WASM (PDFium) */
  get_drawings(): WasmDrawingItem[];

  /** Render trang PDF ra hình ảnh (Pixel data) */
  get_pixmap(options?: number | { scale?: number, clip?: [number, number, number, number] | null, hide_text?: boolean }, clip?: [number, number, number, number] | null): WasmRenderedPage;
}

export declare class Document {
  [pageIndex: number]: Page;

  readonly length: number;
  readonly page_count: number;
  readonly is_encrypted: boolean;

  static create(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<Document>;

  get_page(pageIndex: number): Page;
  page_rect(pageIndex: number): PageRect;

  get_all_text(): string;
  get_all_dicts_json(include_chars?: boolean, sort?: boolean): string;
  get_text(pageIndex: number, mode?: 'text' | 'dict' | 'rawdict' | 'json' | 'rawjson' | 'blocks' | 'paragraph' | 'paragraphs', sort?: boolean): string | WasmPageDict | WasmSimpleBlock[] | TextParagraph[];
  get_text_trace(pageIndex: number): GlyphTrace[];
  get_page_scene(pageIndex: number, appearanceMode?: 'normal' | 'rollover' | 'down'): PageScene;
  get_page_scene_rendered(pageIndex: number, scale?: number, clip?: [number, number, number, number] | null, appearanceMode?: 'normal' | 'rollover' | 'down'): PageSceneRendered;
  get_page_layout(pageIndex: number): PageLayout;

  get_page_font_basenames(pageIndex: number): WasmFontBasenameMap;
  get_fonts(pageIndex: number): Array<{font_obj_id: number, name: string, basefont: string}>;
  get_glyph_metrics(fontObjId: number, glyphIds: number[]): GlyphMetric[];
  get_type3_charprocs(fontObjId: number): Type3CharProc[];
  extract_font(fontObjId: number): Uint8Array | null;

  clear_page_cache(): void;

  redact_page(pageIndex: number, rects: Array<[number, number, number, number]>): Uint8Array;
  redact_pages_bytes(page_rects_map: Record<number, Array<[number, number, number, number]>>): Uint8Array;

  insert_rects_json(page_tasks_map: Record<number, Array<{
    rect: [number, number, number, number];
    color: [number, number, number];
    pad?: number;
  }>>): Uint8Array;

  insert_text_json(page_tasks_map: Record<number, Array<{
    text: string;
    rect: [number, number, number, number];
    size?: number;
    color?: [number, number, number];
    bold?: boolean;
    italic?: boolean;
    multiline?: boolean;
    font_family?: string;
  }>>, fonts_dir?: string): Uint8Array;

  /** Chèn ảnh RGBA vào trang */
  insert_text_fit_spacing_json(page_tasks_map: Record<number, Array<{
    text: string;
    rect: [number, number, number, number];
    size?: number;
    color?: [number, number, number];
    bold?: boolean;
    italic?: boolean;
    multiline?: boolean;
    font_family?: string;
  }>>, fonts_dir?: string): Uint8Array;

  close(): void;
}

// ═══════════════════════════════════════════════════════════════════════════════
// 3b. PdfiumEditorDoc — High-level wrapper cho WasmPdfiumEditorDoc
// ═══════════════════════════════════════════════════════════════════════════════

export declare class PdfiumEditorDoc {
  /** Load PDF từ bytes. */
  static create(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<PdfiumEditorDoc>;
  /** Tạo tài liệu PDF rỗng. */
  static create_empty(wasmPath?: string): Promise<PdfiumEditorDoc>;

  /**
   * Ghép trang từ tài liệu nguồn vào tài liệu hiện tại.
   * @param srcEditor  Tài liệu nguồn
   * @param pageRange  Chuỗi range trang (VD: "1,3,5-7"). Rỗng = toàn bộ.
   */
  import_pages(srcEditor: PdfiumEditorDoc, pageRange?: string): void;

  /**
   * Xuất tài liệu ra bytes PDF.
   * @param incremental Lưu kiểu incremental (nhanh, file lớn hơn)
   */
  save(incremental?: boolean): Uint8Array;

  /**
   * Xoá toàn bộ nội dung (objects) trong một trang.
   */
  clean_contents(pageIndex: number): void;

  /**
   * Chèn ảnh RGBA vào một vị trí trên trang.
   * @param pageIndex  Chỉ số trang
   * @param width      Chiều rộng ảnh (pixel)
   * @param height     Chiều cao ảnh (pixel)
   * @param rgbaBytes  Dữ liệu pixel RGBA (width * height * 4 bytes)
   * @param rect       [x0, y0, x1, y1] trong toạ độ PDF
   */
  insert_image_rgba(
    pageIndex: number,
    width: number,
    height: number,
    rgbaBytes: Uint8Array,
    rect: [number, number, number, number]
  ): void;

  /** Đóng và giải phóng bộ nhớ WASM. */
  close(): void;
}

// ═══════════════════════════════════════════════════════════════════════════════
// 4. Top-level helper functions & Namespace
// ═══════════════════════════════════════════════════════════════════════════════

export declare function load_winnerz_module(wasmPath?: string): Promise<WinnerzModule>;
export declare function open(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<Document>;
export declare function open_editor(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<PdfiumEditorDoc>;
export declare function measure_text_width(
  text: string,
  fontPath: string,
  fontSize: number,
  isBold?: boolean,
  isItalic?: boolean,
  wasmPath?: string
): Promise<number>;
export declare function extract_page(
  pdfData: Uint8Array | ArrayBuffer,
  pageIndex?: number,
  mode?: 'text' | 'dict' | 'rawdict' | 'json' | 'rawjson' | 'blocks' | 'paragraph' | 'paragraphs',
  sort?: boolean
): Promise<string | WasmPageDict | WasmSimpleBlock[] | TextParagraph[]>;

export interface WinnerzNamespace {
  open(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<Document>;
  Document(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<Document>;
  open_editor(pdfData: Uint8Array | ArrayBuffer, wasmPath?: string): Promise<PdfiumEditorDoc>;
  PdfiumEditorDoc: typeof PdfiumEditorDoc;
  measure_text_width(
    text: string,
    fontPath: string,
    fontSize: number,
    isBold?: boolean,
    isItalic?: boolean,
    wasmPath?: string
  ): Promise<number>;
  extract_page(
    pdfData: Uint8Array | ArrayBuffer,
    pageIndex?: number,
    mode?: 'text' | 'dict' | 'rawdict' | 'json' | 'rawjson' | 'blocks' | 'paragraph' | 'paragraphs',
    sort?: boolean
  ): Promise<string | WasmPageDict | WasmSimpleBlock[] | TextParagraph[]>;
  load_module(wasmPath?: string): Promise<WinnerzModule>;
  Page: typeof Page;
}

declare const winnerz: WinnerzNamespace;
export default winnerz;
