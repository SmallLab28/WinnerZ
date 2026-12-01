# WinnerZ Python Library Documentation

## Overview
`Winnerz` is a high-performance text extraction and insertion library built from scratch by SmallLab28 software.

The architecture emphasizes blistering-fast text extraction, reliability, and fault-tolerance, specifically in handling binary dependencies, dynamic core library loading, and flexible preview rendering via PDFium.

## Architecture

The system is divided into several conceptual layers:
1.  **Core Loader & Diagnostics**: Handles the dynamic importing of the C++ binary (`winnerz_core`), including binary size verification, truncation repair, and Windows DLL directory management.
2.  **Document Object Model**: Provides Pythonic abstractions (`Document`, `Page`) to interact with PDF files, managing resources and state safely.
3.  **Thread-Safe Interpreter Pipeline**: A C++ native PDF token interpreter. The documented batch methods create native worker threads for multi-page extraction, so they do not hold the Python GIL during that work.
4.  **Micro-OCR Fallback Engine**: A pure C++ built-in OCR engine that activates automatically when encountering corrupted or missing `ToUnicode` tables. It uses 64-bit bitwise packing and hardware `POPCOUNT` for blazing fast template matching without external dependencies like Tesseract.
5.  **Rendering & Editing Pipeline**: A native C++ rendering and editing engine utilizing integrated PDFium capabilities, completely independent of external Python pip packages.
6.  **Geometry & Data Structures**: Implements domain-specific types (`Rect`, `Matrix`, `Pixmap`) to standardize data flow between the C++ layer and Python runtime.

## Core Loading Mechanism

The library initializes the C++ binary through `_load_core()`. This system provides the following safety guarantees:
*   **Thread Safety**: Uses `threading.Lock()` to ensure the core is initialized exactly once.
*   **Retry Logic**: Implements a retry loop (`_CORE_IMPORT_RETRIES = 3`) to mitigate transient filesystem or OS-level loading issues.
*   **Self-Healing**: If a truncated binary is detected (e.g., due to an interrupted build or copy), `_try_repair_truncated_core_binary()` attempts to restore it from other valid candidate binaries in the directory.
*   **Diagnostic Reporting**: Generates detailed error messages specifying binary ABI mismatches (e.g., `GLIBC` mismatches) or binary sizes to accelerate debugging.

## Environment Variables

*   `WINNERZ_PREVIEW_BACKEND`: Controls the backend used for rendering preview data when the C++ core returns placeholder data.
    *   Valid values: `auto` (default), `pdfium`.
    *   Resolution order for `auto`: Uses PDFium when available.

## Advanced Features

### Micro-OCR Anti-Obfuscation
WinnerZ includes a built-in, lightweight Micro-OCR engine written entirely in C++. When a PDF intentionally hides its text by removing the `ToUnicode` table or scrambling encodings, the engine automatically falls back to rendering the vector glyphs and performing Image-over-Union (IoU) template matching.
*   **Broad Language Support**: Contains 2170+ built-in templates covering English, Vietnamese, Latin Extended, Cyrillic, Greek, and Thai.
*   **Hardware Accelerated**: Uses 64-bit Bitwise Packing and CPU `__popcnt64` instructions to evaluate millions of pixel comparisons in milliseconds.
*   **Zero Dependencies**: Does not require Tesseract, ONNX, or any heavy AI models.

## Concurrency & Multi-threading Architecture

WinnerZ features a sophisticated threading model designed to maximize hardware utilization while complying with Python's Global Interpreter Lock (GIL). Functions are grouped into three categories:

### Group 1: Native C++ Multi-threading (Fully Automatic)
These functions automatically spawn C++ threads to utilize all CPU cores. They bypass the Python GIL and run at maximum hardware speeds.
*   `doc.get_all_text()`: Extracts **plain text only** from all pages simultaneously. Extremely fast, but strips out all spatial coordinates and font data.
*   `doc.get_all_dicts_json(include_chars=False, sort=False)`: High-performance multi-threaded extraction of rich text structures (bbox, fonts, colors, ascender, descender). Returns a JSON string of the entire document's data in seconds. Parse with `json.loads()` to bypass GIL object-creation overhead.
*   `doc.insert_text_json()`: Batch inserts text tasks across hundreds of pages in parallel.
*   `doc.redact_pages_bytes()`: Performs batch redaction across multiple pages simultaneously.

### Group 2: GIL-Released Methods (Python ThreadPool Ready)
These functions process a single page at a time but explicitly release the Python GIL (`py::gil_scoped_release`) during computation. **To achieve multi-threading, you must wrap them in Python's `concurrent.futures.ThreadPoolExecutor`.** This is the optimal architecture for extracting complex Python objects (like dicts) concurrently without lock contention.
*   `page.get_text("dict")`: Extracts text along with precise spatial coordinates (bbox), fonts, and colors.
*   `page.get_text("blocks")`, `page.get_text("rawdict")`
*   `page.get_text("text")`
*   `page.get_text_trace()`, `page.get_page_scene()`, and `page.get_page_geometry()` release the GIL while the native core extracts the page; Python post-processing, such as layout inference, still runs under the GIL.

### Group 3: Single-threaded (GIL Locked)
These functions execute sequentially.
*   `page.get_drawings()`
*   `page.get_pixmap()`

## Module-Level Functions

*   `winnerz.open(path_or_bytes)`: The recommended global method to open a PDF. It utilizes an intelligent global caching mechanism to prevent redundant initializations and file I/O overhead.
*   `winnerz.preload_fonts(fonts_dir)`: Legacy compatibility function; currently a no-op because the core caches fonts automatically.
*   `winnerz.measure_text_width(text, font_path, font_size, is_bold=False, is_italic=False)`: Measures text width with the native font shaping code.

## Class Reference

### Document
Represents a PDF document instance. It manages the lifecycle of the underlying file, featuring a lazy-loading fallback architecture: it natively opens the PDF via C++ by default and only invokes the native C++ PDFium backend for decryption or file repair if the document is encrypted or structurally corrupted.

**Constructor:**
*   `Document(path_or_bytes)`: Resolves the file path or raw memory `bytes` (Zero-Disk mode) and instantly initializes the C++ core. If encryption is detected (e.g. RC4/AES), it falls back to an automatic decryption routine seamlessly in RAM or via a temporary file.

**Methods:**
*   `__getitem__(index)`: Retrieves a `Page` object at the specified 0-based index. Supports negative indexing.
*   `__len__()`: Returns the total number of pages in the document.
*   `get_all_text()`: A highly optimized utility that utilizes C++ multi-threading to extract **plain text only** from all pages. It scales automatically with CPU cores and bypasses the Python GIL. **Note: This function discards all spatial coordinates (bboxes) and font data.**
*   `get_all_dicts_json(include_chars=False, sort=False)`: Extracts rich structural data (similar to `get_text("dict")`) for all pages simultaneously using native C++ threads. Returns a massive JSON string. Use `json.loads()` to parse it instantly into a list of Python dictionaries, completely bypassing the single-threaded PyBind11 object creation overhead.
*   `tobytes()`: (Zero-Disk) Returns the finalized PDF as a raw byte array directly from RAM, avoiding any disk I/O.
*   `insert_text_json(json_str, fonts_dir="", progress_cb=None)`: High-speed native multi-threaded C++ text insertion. Returns modified PDF bytes; it does not update the existing `Document` or its PDFium editor state. Evaluates fallback fonts in `fonts_dir` on a per-character basis. Supports `"multiline": true` in JSON to enable word wrapping inside the bounding box.
*   `insert_text_fit_spacing_json(json_str, fonts_dir="", progress_cb=None)`: Native C++ parallel text insertion similar to `insert_text_json`, but with a **letter-spacing compression** mode. When text exceeds the bounding box width, it compresses horizontal placement without shrinking the font size. Returns modified PDF bytes; it does not update the existing `Document` or its PDFium editor state.
*   `insert_rects_json(json_str)`: Native C++ parallel rendering for colored rectangles, useful for background patching/redaction. Maps page indices to bounding boxes and RGB colors via JSON, then returns modified PDF bytes; it does not update the existing `Document` or its PDFium editor state. The current renderer pads bounding boxes by about 2 points by default; a task can supply `pad` to override this.
*   `redact_pages_bytes(page_rects_map)`: (Native C++) Performs parallel Block Redaction across multiple pages and returns the cleaned PDF as `bytes` directly in RAM. Use with caution on very large files to avoid memory pressure.
*   `redact_pages(output_path, page_rects_map)`: Performs parallel block redaction and saves directly to a file on disk.
*   `redact_rects(output_path, page_index, rects)`: Applies block redaction to a single specific page and saves directly to disk.
*   `get_page_font_basenames(page_index=0)`: Extracts the true BaseFont name (e.g., 'TimesNewRomanPS-BoldMT') from internal PDF resource identifiers (e.g., 'R14') by automatically stripping subset prefixes ('ABCDEF+'). Crucial for accurate font mapping and reconstruction.
*   `get_fonts(page_index=0)`: Returns the page's font records, including each PDF font object ID and its resource/base-font names.
*   `get_glyph_metrics(font_obj_id, glyph_ids)`: Reads advance widths, glyph bounds, `units_per_em`, and font cmap values from the referenced font program using WinnerZ's existing FreeType integration.
*   `extract_font(font_obj_id)`: Returns the embedded font program bytes when available; otherwise returns empty bytes.
*   `clear_page_cache()`: Flushes the in-memory cache of previously processed pages. Highly recommended when iterating through thousands of pages to prevent RAM exhaustion.
*   `save(path)`: Saves edits made through the PDFium editor-backed page methods (such as `clean_contents`, `insert_image`, and `show_pdf_page`) directly to disk. Batch methods `insert_text_json`, `insert_text_fit_spacing_json`, and `insert_rects_json` instead return new PDF bytes; they do not update this document's editor state.
*   `close()`: Cleans up temporary resources, such as decrypted temporary files and in-memory editing buffers.

### Page
Represents a single page within a `Document`.

**Methods:**
*   `get_text(mode="dict", sort=False)`: Extracts text content. 
    *   `mode`: Can be `dict`, `rawdict`, `blocks`, `paragraph`, `text`, `json`, or `rawjson`.
    *   `mode="paragraph"`: Infers paragraph groups from repeated baseline spacing and returns only groups with at least two lines. It uses the local median baseline gap and accepts gaps that differ from it by at most 5 page-coordinate units. It also checks projected horizontal intervals and alignment so adjacent columns on the same row are not joined. Single lines remain available through the other text modes.
*   `get_text_trace()`: Returns one record per source glyph with its PDF character code, resolved CID/GID when available, Unicode, font object ID, text/glyph matrices, natural advance, `Tc`/`Tw`/`Tz`/`Ts`, and preceding `TJ` adjustments. It also reports `ink_bbox_page` and `visible_ink_bbox_page` with confidence/exactness/source fields when geometry can be derived. Trace positions use PDF content coordinates; use `get_page_geometry()` matrices to convert to cropped page coordinates or physical points.
*   `get_page_geometry()`: Returns `MediaBox`, `CropBox`, rotation, `/UserUnit`, page-space dimensions, and PDF-to-page coordinate matrices.
*   `get_page_scene(appearance_mode="normal")`: Returns an ordered, source-linked page scene with per-glyph text placements, image XObjects, inline image data, vector paths, shading/pattern resources, and annotation/widget metadata. Text items expose `text_trace_index`, `ink_bbox_page`, and `visible_ink_bbox_page` with confidence/exactness/source fields; bbox values are unavailable when WinnerZ cannot derive them. It includes clip paths, alpha/blend/soft-mask/overprint state, transparency-group context, ICC color-space and output-intent data, source content-stream IDs, marked-content tags/MCIDs and `/ActualText`. Tagged structure marks use `/ParentTree` with `/K`/`/MCR` traversal and join annotation `/OBJR` references, exposing role paths and reading order. `appearance_mode` selects `normal`, `rollover`, or `down`; if `/R` or `/D` is absent it falls back to `/N`. Annotation items include the selected decoded appearance stream, its form dictionary, local resources, `/BBox` and `/Matrix`; supported selected appearance streams are interpreted into the same ordered scene, including nested Form and image XObjects. Check `appearance_interpreted` and scene diagnostics for appearances that could not be run or that contain unsupported operations. Text glyph quads describe typographic cells, not exact ink outlines.
*   `get_glyph_metrics()` belongs to `Document` (see above), not `Page`. It returns natural advances, design-unit bounds and FreeType outline paths for supported embedded/system outline fonts. Apply the glyph matrix and `units_per_em` to place the contour. Type 3 procedures and bitmap-only glyphs do not provide outline paths through this API.
*   The high-level `winnerz.Document` wrapper does not currently expose `get_type3_charprocs()`. The lower-level `winnerz_core.Document` binding provides it; `get_page_scene()` can execute supported decoded Type 3 CharProcs through the interpreter.
*   `get_page_scene()` includes `scene_operator_diagnostics`, `unhandled_operators`, `has_unhandled_operators`, `incomplete_features`, and `has_incomplete_scene`. The latter pair also flags known operators whose semantics are only preserved as source data. Diagnostics identify unknown operators, unresolved XObjects/shadings, source-only shading/pattern handling, annotation appearances that could not be interpreted or were only partially interpreted, text-clip modes whose glyph outlines are not materialized, malformed inline images, and nested-content limits; offsets refer to the concatenated stream passed to the interpreter.
*   `get_page_layout()`: Returns a region → column candidate → paragraph candidate → line → run tree with bounding boxes, reading order candidates, and confidence values. Character records in runs include `text_trace_index` when they map to a source glyph. It derives layout from WinnerZ's extracted geometry. If a tagged structure tree exists, WinnerZ reports that it is present but currently marks semantic mapping as unknown; it does not claim tag-to-glyph associations.
*   `get_images()`: Returns each placed image XObject's resource name, dimensions, bit depth, color space, filter, `/Decode`, and stream bytes. Records also include `/Mask` and `/SMask` object IDs, color-key mask ranges, `/ImageMask`, `/Interpolate`, and `/SMaskInData`. `mask_image` and `soft_mask_image` contain the referenced mask image's dimensions, filter/decode data, `/Matte`, decode status, and stream when present. Check `stream_decoded` before treating stream bytes as decoded samples; unsupported filters remain available as original bytes with their filter metadata. The high-level Python wrapper does not expose `Page.get_images_json()`.
*   `get_drawings()`: Extracts vector drawings and graphics, mapping them to structured dictionaries containing `rect`, `fill`, and `stroke` properties.
*   `get_pixmap(matrix=None, clip=None)`: Renders the page to a bitmap image (`Pixmap`), using the native renderer when available and the configured preview fallback otherwise.
*   `redact_text(rects, output_path, min_overlap_ratio=0.0)`: (Legacy C++ Core) Applies text-only redaction to the specified rectangles and saves the output to a new PDF file.
*   `clean_contents()`: Completely wipes out the vector graphics and text layer of the current page.
*   `insert_image(rect, stream=None)`: Inserts an encoded image byte stream into the specified rectangle and handles PDF placement transforms. Pillow is required to decode the input image to RGBA.
*   `show_pdf_page(rect, doc_src, page_idx, overlay=True, keep_proportion=True)`: Queues a complex overlay operation. It places a page from another document (`doc_src`) onto the current page, scaling it to fit `rect` while optionally keeping aspect ratio via `keep_proportion`. The actual merge is executed efficiently during `doc.save()`.
*   `rect` (Property): Retrieves the bounding box of the page as a `Rect`.
*   `parent` (Property): Returns the parent `Document` instance containing this page.
*   `index` / `number` (Properties): Return the 0-based page index, matching `doc[index]`.

`get_page_scene()` is captured by WinnerZ's own PDF parser and content-stream interpreter. Items are in paint order and use PDF user coordinates with a bottom-left origin; transform them with `page_geometry.pdf_to_page_matrix` for cropped page coordinates. Version 3 adds deterministic per-page IDs, source-stream/object links, structure marks resolved through ParentTree (including `OBJR`, role paths and reading order), `/ActualText`, ICC profiles/output intents, overprint settings, and transparency-group/soft-mask metadata alongside the existing geometry and paint state. IDs are stable for repeat extraction of an unchanged page, but can change when the PDF is rewritten.

This is structured source data, not a full compositing renderer. Soft-mask/blend/overprint and transparency-group state plus ICC/output-intent data are exposed for downstream rendering but are not fully composited by WinnerZ. Pattern-cell execution and text-render-mode clipping outlines are not converted into final scene paths. Annotation appearance execution requires a decoded selected `/AP` stream; `/N`, `/R`, and `/D` are selectable, and absent `/R` or `/D` falls back to `/N`; execution requires a usable `/BBox` and annotation `/Rect`; unsupported operators and unavailable nested resources remain visible through scene diagnostics. Type 3 CharProcs that depend on font-local `/Resources` mappings or unsupported operators are not guaranteed to render; the scene therefore does not guarantee pixel-exact reconstruction of every PDF feature.

`get_page_layout()` uses cropped page coordinates with a top-left origin. It returns geometric candidates rather than guaranteeing the source document's semantic structure. `structure_tree_present` is `true`, `false`, or `null` when the core cannot determine it; `structure_source` is `tagged_structure_unmapped` when tags exist, and the affected roles/read order carry zero confidence until tag-to-content mapping is implemented. Single-line text remains represented as an `unknown` paragraph candidate. Use `get_page_scene()` or `get_text('rawdict')` when exact source glyph placements are needed.

### Pixmap
Represents an uncompressed image buffer containing pixel data.

**Properties:**
*   `width`, `height`: Dimensions in pixels.
*   `n`: Number of channels (e.g., 4 for RGBA).
*   `stride`: Number of bytes per row.
*   `samples`: Raw byte array of pixel data.

**Methods:**
*   `pixel(x, y)`: Returns a tuple representing the pixel color at the specified coordinates.
*   `tobytes(fmt="raw")`: Encodes the pixmap to the requested format. Supported formats include `raw`, `rgba`, `png`, `jpg`, and `jpeg`. Output formats other than raw require the `Pillow` library.

### Geometry Classes

*   **Rect(x0, y0, x1, y1)**: Represents a rectangle. Provides properties for `width`, `height`, and `is_empty`. Overloads the `&` operator to compute the intersection of two rectangles.
*   **Matrix(sx=1.0, sy=1.0)**: Represents a 2D scaling matrix.

## Caching Strategy

The module implements file-based caching for document instances to minimize redundant initialization and file I/O operations.
*   **Global Document Cache**: Managed via `winnerz.open(path)`. Validates cache hits using file signature metrics (file size and modification time in nanoseconds).
    > [!TIP]
    > If you need to open multiple copies of the same file concurrently or bypass this cache (e.g., in background workers), initialize the document directly using `winnerz.Document(path)` instead of `winnerz.open()`.
*   **Preview Document Cache**: A separate caching layer for rendering backends to keep the preview document context alive across multiple page renders.
*   **C++ Thread-Safe Font Cache**: The C++ core utilizes a lock-guarded (`std::recursive_mutex`) internal cache for Unicode, Width, and CodeSpace maps to prevent data races during parallel text extraction.

## Logging

WinnerZ uses standard Python `logging` under the `winnerz` logger namespace. Error and debug messages are routed seamlessly to this logger, allowing you to configure professional logging streams similar to `pymupdf`.
```python
import logging
logging.getLogger("winnerz").setLevel(logging.DEBUG)
```

## Performance Benchmark

Thanks to the native C++ multi-threading pipeline and persistent object caching, `WinnerZ` outperforms established industry standards like `PyMuPDF` (fitz) significantly in bulk text extraction tasks.

*Tested on a standard 185-page PDF file (Plain Text Extraction):*
*  PyMuPDF (`fitz`): **~0.44s**
*  WinnerZ (`get_all_text()`): **~0.18s** (2.5x Faster)

*Tested on a 22MB Russian Chemistry Book (In data folder) (Structured Dictionary/JSON Extraction):*
*  PyMuPDF Single-Thread (`get_text("json")`): **~24.2s**
*  WinnerZ Native Multi-Thread (`get_all_dicts_json()`): **~11.4s** (> 2x Faster)

### C++ Micro-OCR Benchmark
*Tested on a 100% text-obfuscated PDF file (Forcing the system to Micro-OCR all characters):*
* Traditional OCR (Tesseract): **~3 - 5 seconds / page**
* WinnerZ Micro-OCR (Bitwise Optimized): **~0.33 seconds / page** (~15x Faster)
