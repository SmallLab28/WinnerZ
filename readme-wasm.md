# WinnerZ WASM — JavaScript API Reference

WinnerZ WASM is a WebAssembly build of the WinnerZ PDF library. Its high-level JavaScript API shares the main extraction and scene APIs with the Python package, but the wrappers are not identical: opening WASM is asynchronous, some editing operations return bytes instead of writing a path, and a few helpers exist on only one platform. The API matrix below calls out these differences.

The module runs entirely client-side in the browser or via Node.js, requiring no backend server for processing.

---

## Installation

Copy the following files to your project's static asset directory:

| File | Description |
| --- | --- |
| `winnerz_wasm.js` | Emscripten glue code (auto-generated) |
| `winnerz_wasm.wasm` | Compiled WebAssembly binary |
| `winnerz_wrapper.js` | High-level JavaScript wrapper **(use this)** |
| `winnerz.d.ts` | TypeScript declarations |

> **Note:** Standard `file://` URLs will not work for loading the WASM file. You must serve these files via a standard HTTP server.

---

## Import

```javascript
// Default namespace
import winnerz from './winnerz_wrapper.js';

// Named exports are also available
import { open, Document, Page, load_winnerz_module, extract_page,
         measure_text_width, open_editor, PdfiumEditorDoc }
  from './winnerz_wrapper.js';

```

---

## 1. Opening a PDF

```python
# Python
import winnerz
doc = winnerz.open(path)           # from file
doc = winnerz.Document(bytes_data) # from bytes

```

```javascript
// JavaScript — identical call style
import winnerz from './winnerz_wrapper.js';

const response = await fetch('sample.pdf');
const pdfBytes = new Uint8Array(await response.arrayBuffer());

const doc = await winnerz.open(pdfBytes);           // equivalent to Python winnerz.open()
const doc2 = await winnerz.Document(pdfBytes);      // equivalent to Python winnerz.Document()

```

---

## 2. Document Properties

```python
# Python
len(doc)          # total pages

```

```javascript
// JavaScript
doc.length        // total pages (Python: len(doc))
doc.page_count    // same as doc.length
doc.is_encrypted  // boolean (WASM high-level wrapper only)

```

The high-level Python `winnerz.Document` currently does not expose an `is_encrypted` property; it handles encrypted inputs during document opening instead.

---

## 3. Accessing Pages

```python
# Python
page       = doc[0]    # first page
last_page  = doc[-1]   # last page
page.index             # 0-based index
page.number            # 0-based index
page.parent            # back-reference to doc
page.rect              # Rect(x0, y0, x1, y1)

```

```javascript
// JavaScript — identical syntax
const page      = doc[0];    // first page
const last_page = doc[-1];   // last page
page.index                  // 0-based index
page.number                  // 0-based index (Python: page.number)
page.parent                  // back-reference to doc (Python: page.parent)
page.rect                    // { x0, y0, x1, y1, width, height } (Python: page.rect)

// Alternative method:
const page2 = doc.get_page(0);
const rect  = doc.page_rect(0);

```

---

## 4. Text Extraction

### Single Page

```python
# Python
text    = doc[0].get_text('text')
dict_   = doc[0].get_text('dict')
rawdict = doc[0].get_text('rawdict')
json_   = doc[0].get_text('json')
blocks  = doc[0].get_text('blocks')
paras   = doc[0].get_text('paragraph')
sorted_ = doc[0].get_text('text', sort=True)

```

```javascript
// JavaScript — identical call style
const text    = doc[0].get_text('text');
const dict_   = doc[0].get_text('dict');       // default mode
const rawdict = doc[0].get_text('rawdict');
const json_   = doc[0].get_text('json');       // raw JSON string, avoids JSON.parse overhead
const blocks  = doc[0].get_text('blocks');
const paras   = doc[0].get_text('paragraph');
const sorted_ = doc[0].get_text('text', true); // sort=true

```

**Mode reference:**

| Mode | Return Type | Description |
| --- | --- | --- |
| `'text'` | `string` | Plain text, lines separated by `\n` |
| `'dict'` | `WasmPageDict` object | Blocks → lines → spans with bbox, font, color, flags, and `bidi` |
| `'rawdict'` | `WasmPageDict` object | Same as `dict` but spans include `chars[]` per character |
| `'json'` | `string` | Raw JSON string of `WasmPageDict` |
| `'rawjson'` | `string` | Raw JSON string including `chars[]` |
| `'blocks'` | `WasmSimpleBlock[]` | Flat list of simple text blocks |
| `'paragraph'` | `TextParagraph[]` | Paragraphs inferred from page-local normalized baseline gaps; only groups with at least two lines are returned |

The paragraph mode estimates the typical baseline gap locally for each text region and groups lines whose gap differs from that region's median by at most 5 page-coordinate units. It also checks projected inline intervals and their alignment, preventing lines in adjacent columns on the same row from being joined. `line_gaps` report baseline-to-baseline distances. Single-line text remains available through `dict`, `rawdict`, and `blocks` modes.

### All Pages

```python
# Python
all_text  = doc.get_all_text()
json_str  = doc.get_all_dicts_json(include_chars=False, sort=False)
all_dicts = json.loads(json_str)  # WasmPageDict[]

```

```javascript
// JavaScript — identical API
const all_text  = doc.get_all_text();
const json_str  = doc.get_all_dicts_json();             // raw JSON string
const json_full = doc.get_all_dicts_json(true);         // includes chars[]
const json_sort = doc.get_all_dicts_json(false, true);  // sorted output
const all_dicts = JSON.parse(json_str);                 // WasmPageDict[]

```

---

## 5. Font Information

```python
# Python
fonts = doc.get_page_font_basenames(page_index=0)
# -> { 'R14': 'TimesNewRomanPS-BoldMT', ... }
font_records = doc.get_fonts(page_index=0)
font_id = font_records[0]["font_obj_id"] if font_records else None
font_bytes = doc.extract_font(font_id) if font_id else b""

```

```javascript
// JavaScript — identical syntax
const fonts  = doc.get_page_font_basenames();     // page_index defaults to 0
const fonts2 = doc.get_page_font_basenames(2);    // specifying page index
const fonts3 = doc[0].get_page_font_basenames();  // via page object
const fontRecords = doc.get_fonts(0);
const fontId = fontRecords[0]?.font_obj_id;
const fontBytes = fontId ? doc.extract_font(fontId) : new Uint8Array();

```

### Glyph Trace, Font Metrics, and Page Geometry

WinnerZ exposes the values captured by its own PDF content-stream interpreter. The trace is useful when rebuilding text layout because it keeps the source character code, glyph position/matrices, and text spacing operators together.

```python
trace = doc[0].get_text_trace()
geometry = doc[0].get_page_geometry()

# Metrics use the PDF font object ID and resolved GIDs from the trace.
font_id = next((g["font_obj_id"] for g in trace if g["font_obj_id"] > 0), None)
glyph_ids = sorted({g["gid"] for g in trace
                    if g["font_obj_id"] == font_id and g["gid"] is not None})
metrics = doc.get_glyph_metrics(font_id, glyph_ids) if font_id and glyph_ids else []
```

```javascript
const trace = doc[0].get_text_trace();
const geometry = doc[0].get_page_geometry();
const fontId = trace.find(g => g.font_obj_id > 0)?.font_obj_id;
const glyphIds = [...new Set(trace.filter(g => g.font_obj_id === fontId && g.gid !== null).map(g => g.gid))];
const metrics = fontId && glyphIds.length
  ? doc.get_glyph_metrics(fontId, glyphIds)
  : [];
```

`get_text_trace()` reports `pdf_char_code`, nullable `cid`/`gid`, Unicode, font object ID, origin, text/glyph matrices, natural advance, `Tc`/`Tw`/`Tz`/`Ts`, and `TJ` adjustments. A CID or GID is `null` when the PDF font encoding does not provide a mapping WinnerZ can resolve; the original PDF character code is still returned.

Trace origins and matrices are in the PDF content coordinate system (before page crop/rotation). Apply `get_page_geometry().pdf_to_page_matrix` to convert them to cropped page coordinates, or `pdf_to_page_points_matrix` to get physical points including `/UserUnit`.

`get_glyph_metrics()` returns advance and glyph bounds in the font program's design units, plus `units_per_em` and Unicode values from that font's cmap. PDF ToUnicode mappings remain available per glyph in the text trace.

`get_page_geometry()` returns the raw `MediaBox` and `CropBox`, rotation, `/UserUnit`, page dimensions, and coordinate matrices. Matrices use `[a,b,c,d,e,f]`, where `x' = a*x + c*y + e` and `y' = b*x + d*y + f`. `width_points`/`height_points` apply `/UserUnit` to the cropped page dimensions.

---

### Ordered Page Scene

`page.get_page_scene()` returns the items captured by WinnerZ's own PDF parser and content-stream interpreter in paint order. This gives a converter one ordered list of text glyph placements, image placements, and vector paths.

```javascript
const scene = doc[0].get_page_scene(); // default: normal annotation appearance
const rolloverScene = doc[0].get_page_scene('rollover'); // normal | rollover | down
for (const item of scene.items) {
  if (item.type === 'text_glyph') {
    console.log(item.paint_order, item.glyph.text, item.glyph.origin, item.glyph.font_obj_id);
  } else if (item.type === 'image') {
    console.log(item.paint_order, item.resource_obj_id, item.transform);
  } else if (item.type === 'vector_path') {
    console.log(item.paint_order, item.bbox, item.fill, item.stroke, item.path);
  }
}
```

The result includes `page_geometry`. Text items embed the glyph trace record (source code, Unicode when resolved, font, matrices, origin, advance, and PDF text state). Image items describe each placed image XObject, its transform, image dimensions/filter/decode data, and links to `/Mask` and `/SMask` resources; image streams and full mask descriptors remain available from `page.get_images()`. Vector items contain M/L/C/Z path commands, fill/stroke colors and operators, line width, and a bounding box. Geometry is in PDF user space with a bottom-left origin; use `page_geometry.pdf_to_page_matrix` to convert to cropped page coordinates.

Text glyph records also include `quad_pdf`/`quad_page`, `bbox_pdf`/`bbox_page`, baseline endpoints, direction, and page-space advance. The quad describes the logical typographic cell from font ascender/descender metrics; it is not an exact outline of the painted glyph.

Each glyph trace also reports `ink_bbox_page` and `visible_ink_bbox_page`, plus confidence, exactness, and source fields. These bounds may be unavailable or estimated for some glyphs; `visible_ink_bbox_page` accounts for supported page and PDF clipping constraints. The matching `text_glyph` scene item carries the same ink fields and its `text_trace_index` points to the corresponding `get_text_trace()` record.

Scene version 3 includes deterministic item IDs, source content-stream IDs, links to font/image/shading/pattern resources when resolvable, clip-path constraints and winding rules, fill/stroke alpha, blend and soft-mask metadata, overprint state, transparency-group context, vector stroke state, inline-image dictionaries/data, and annotation/widget rectangles with appearance references. Supported selected annotation appearances are interpreted into the ordered scene, including nested Form and image XObjects; `appearance_interpreted` reports whether the selected appearance stream was run; the item also reports requested/effective mode and whether it fell back to normal. `color_spaces` includes ICC profile bytes and parsed transforms when available; `output_intents` carries the document's print-profile metadata. IDs remain stable when the same unchanged page is extracted again; rewriting the PDF can change them.

Scene items also preserve raw color-space components, marked-content tags/MCIDs, `/ActualText`, and optional-content properties when they can be resolved from the content stream. Tagged pages expose `/StructParents` and marks joined through `/ParentTree`, including structure roles/ancestor paths, reading order, `/MCR`, and annotation `/OBJR` references. Each mark identifies whether it came from the structure tree or ParentTree fallback. `getGlyphMetricsJson()` includes M/L/C/Z outline contours for supported outline fonts. `doc.get_type3_charprocs(fontObjId)` exposes Type 3 glyph names, code/width mappings, FontMatrix/FontBBox and decoded CharProc programs. The high-level WASM wrapper exposes this method; the high-level Python package does not currently forward the lower-level `winnerz_core.Document` method. `getPageScene()` executes decoded Type 3 CharProcs through the scene interpreter, including `d0`/`d1` metrics and supported vector painting operators.
`getPageScene()` also returns `scene_operator_diagnostics`, `unhandled_operators`, `has_unhandled_operators`, `incomplete_features`, and `has_incomplete_scene`. The incomplete-scene fields flag known source-only operations (shading, patterns, text-render-mode clipping) and annotation appearances that could not be interpreted or were only partially interpreted, as well as malformed/unresolved content, separately from unknown operator names.

This is structured source data, not a full compositing renderer. Inline image and shading bytes are preserved, and pattern streams/definitions are exposed. Annotation items retain their appearance source data; execution requires a decoded selected `/AP` stream; `/N`, `/R`, and `/D` are selectable, and missing `/R` or `/D` falls back to `/N`; execution requires a usable `/BBox` and annotation `/Rect`. Unsupported operations or unresolved nested resources are reported through scene diagnostics. Soft-mask/blend/overprint and transparency-group state, plus ICC/output-intent data, are surfaced for a downstream renderer; WinnerZ does not yet fully composite these into final paint primitives. Pattern cells and text-render-mode clipping outlines remain outside the scene renderer. Type 3 CharProcs that depend on font-local `/Resources` mappings or unsupported operators are not guaranteed to render, so this API does not promise pixel-exact reconstruction of every PDF.

`page.get_page_scene_rendered(scale = 1.0, clip = null, appearanceMode = 'normal')` (also `doc.get_page_scene_rendered(pageIndex, scale, clip, appearanceMode)`) returns `{ scene, raster, render_scope, renderer, hide_text_requested, text_hide_scope, background_rgb }`: the source `scene` metadata for the requested annotation appearance paired with a single page-wide RGBA graphics composite rendered on a white background with page text objects hidden (when supported by the build's PDFium preview backend).

### Geometric Page Layout

`page.get_page_layout()` (also `doc.get_page_layout(pageIndex)`) returns a tree of page region → column candidates → paragraph candidates → lines → text runs. Each node contains a bbox in cropped page coordinates (top-left origin), local order, and confidence; line records preserve direction and baseline origin, while runs preserve text, font attributes, and raw characters when available. Each source character carries `text_trace_index` so callers can join it to `get_text_trace()` without matching by position; synthetic spaces or unmapped text may have a null index.

```javascript
const layout = doc[1].get_page_layout();
console.log(layout.structure_source, layout.regions[0].columns);
```

The layout is inferred from extracted geometry and should be treated as candidate structure, not guaranteed source semantics. Single-line text is included with `classification: 'unknown'`. WinnerZ detects whether `/StructTreeRoot` exists, but the current version does not map structure tags/MCIDs back to glyphs: tagged documents report `structure_source: 'tagged_structure_unmapped'`, unknown semantic roles, and zero confidence for those associations. `reading_order_confidence` is also conservative. This API does not call MuPDF or another external PDF engine.

The TypeScript declarations in `winnerz.d.ts` define the full result shapes for `PageScene`, `GlyphTrace`, `PageGeometry`, `PageLayout`, image records, and diagnostics; use them as the field-level schema reference.

---

## 6. Image Extraction

```python
# Python
images = doc[0].get_images()
```

```javascript
// JavaScript — identical API
const images = doc[0].get_images();           // Returns array of objects with raw stream bytes
```

Each `get_images()` record also contains `stream_decoded`, `/Decode`, image-mask flags and color-key ranges. `mask_image` and `soft_mask_image` are either `null` or descriptors with object ID, dimensions, bit depth, color space, filter, `/Decode`, `/Matte`, decode status, and stream bytes. The `/Mask` and `/SMask` IDs in `get_page_scene()` link to these descriptors. Stream bytes whose `stream_decoded` value is `false` are preserved in their original encoded form.

Neither high-level wrapper currently provides `page.get_images_json()`; use `get_images()` and encode or transform the returned image streams in the application as needed.

---

## 6. Get Current PDF Bytes

```python
# Python
raw_bytes = doc.tobytes()

```

```javascript
// JavaScript
const bytes = doc.tobytes();  // Returns Uint8Array
// Note: In WASM, this returns the original bytes used to open the document.
// For PDFs modified by redact/insert operations, utilize the bytes returned directly by those functions.

```

---

## 7. Redaction

JavaScript redaction methods return new PDF bytes. Python's single-page `Page.redact_text(rects, output_path, ...)` and `Document.redact_pages(output_path, ...)` write to the requested path and return result metadata; `Document.redact_pages_bytes(...)` returns bytes.

```python
# Python
# Single page: writes output_path and returns result metadata
result = doc[0].redact_text(rects, output_path)

# Multiple pages
new_bytes = doc.redact_pages_bytes({ page_index: [[x0,y0,x1,y1], ...] })

```

```javascript
// JavaScript — returns memory bytes instead of writing to a file

// Single page (via page object)
const rects   = [[50, 100, 300, 120]];  // [[x0, y0, x1, y1], ...]
const newPdf1 = doc[0].redact_text(rects);

// Single page (via document object)
const newPdf2 = doc.redact_page(0, rects);

// Multiple pages simultaneously
const newPdf3 = doc.redact_pages_bytes({
  0: [[50, 100, 300, 120]],
  2: [[10, 200, 400, 220], [10, 250, 200, 270]]
});

// Trigger download in browser
const blob = new Blob([newPdf3], { type: 'application/pdf' });
const url  = URL.createObjectURL(blob);

```

The JavaScript single-page and batch redaction calls return `Uint8Array` data and do not write files. `page.redact_text(rects)` and `doc.redact_page(pageIndex, rects)` are equivalent convenience calls.

---

## 8. Insert Colored Rectangles

```python
# Python
doc.insert_rects_json(json_str)

```

```javascript
// JavaScript — pass object directly (the wrapper automatically serializes to JSON)
const newPdf = doc.insert_rects_json({
  0: [
    { rect: [50, 100, 300, 120], color: [255, 0, 0], pad: 2 },  // Red rectangle
    { rect: [50, 140, 300, 160], color: [0, 0, 255] }           // Blue rectangle
  ]
});

```

> **Note:** Add `pad: 2` (2-3 points) around text bounding boxes to ensure complete visual coverage.

---

## 9. Insert Text

Renders text into the PDF using FreeType + HarfBuzz natively within WebAssembly.

### Step 1 — Mount fonts into the WASM virtual filesystem

```javascript
const W = await winnerz.load_module();  // Access the raw Emscripten module
W.FS.mkdir('/fonts');

const fontResp  = await fetch('MyFont-Bold.ttf');
const fontBytes = new Uint8Array(await fontResp.arrayBuffer());
W.FS.writeFile('/fonts/MyFont-Bold.ttf', fontBytes);

```

### Step 2 — Insert text (Standard Mode)

```python
# Python
doc.insert_text_json(json_str, fonts_dir='')

```

```javascript
// JavaScript
const newPdf = doc.insert_text_json({
  0: [{
    text:        'Hello WinnerZ',
    rect:        [50, 50, 300, 80],
    size:        14,
    color:       [0, 0, 0],
    bold:        false,
    italic:      false,
    multiline:   true,       // enables word-wrap within the rect
    font_family: 'MyFont-Bold'
  }]
}, '/fonts');

```

### Step 2b — Insert text with style-harmonized fit spacing

This mode preserves single-line layouts without wrapping or overflowing past right-side blockers. On each page, single-line tasks are grouped by style (`family_name_norm`, bold, color, size rounded to `0.5 pt`) so Regular and Italic share a group. If the tightest line (excluding short boxes `< 6 em`) would require a horizontal spacing ratio below `0.92`, the group's font size is lowered uniformly in `0.25 pt` steps (floored at `max(6 pt, 70% of base size)`). Any line still exceeding its safe width has its horizontal spacing compressed just enough to fit.

```python
# Python
doc.insert_text_fit_spacing_json(json_str, fonts_dir='')

```

```javascript
// JavaScript — identical task format
const newPdf = doc.insert_text_fit_spacing_json({
  0: [{
    text:        'Long translated text that must fit on one line',
    rect:        [50, 50, 300, 70],
    size:        12,
    color:       [0, 0, 0],
    font_family: 'MyFont-Bold'
  }]
}, '/fonts');

```

**Task Fields Reference:**

| Field | Type | Default | Description |
| --- | --- | --- | --- |
| `text` | `string` | `''` | Text content to insert |
| `rect` | `[x0,y0,x1,y1]` | required | Bounding box (top-down PDF coordinates) |
| `size` | `number` | `12` | Font size in points |
| `color` | `[r,g,b]` | `[0,0,0]` | Text color (0–255 per RGB channel) |
| `bold` | `boolean` | `false` | Apply bold style |
| `italic` | `boolean` | `false` | Apply italic style |
| `multiline` | `boolean` | `false` | Enable word-wrap within bounding box |
| `font_family` | `string` | `''` | Font family name (matches TTF filename without extension) |

---

## 10. Cache Management

```python
# Python
doc.clear_page_cache()

```

```javascript
// JavaScript
doc.clear_page_cache();
// It is recommended to call this periodically when processing large documents to reduce peak RAM usage.

```

---

## 11. Closing (CRITICAL)

WebAssembly does **not** automatically garbage-collect C++ objects. You must explicitly call `close()` to prevent memory leaks in the browser.

```python
# Python
doc.close()

```

```javascript
// JavaScript — explicit call required
doc.close();

```

### Recommended Implementation Pattern

```javascript
const doc = await winnerz.open(pdfBytes);
try {
  for (let i = 0; i < doc.length; i++) {
    const text = doc[i].get_text('text');
    // Data processing logic...
    
    if (i % 10 === 0) doc.clear_page_cache(); // Manage memory consumption
  }
} finally {
  doc.close(); // Ensures closure even if an exception occurs
}

```

### TC39 Explicit Resource Management (Stage 3)

```javascript
{
  await using doc = await winnerz.open(pdfBytes);
  console.log(doc[0].get_text('text'));
} // doc.close() is invoked automatically at the end of the block

```

---

## 12. Rendering & Vector Graphics (PDFium Enabled)

Unlike many lightweight WASM ports, WinnerZ WASM includes the PDFium engine, enabling browser-native page rendering and vector path extraction.

### Render Page to Image (Pixmap)

```javascript
// JavaScript
const scale = 1.5; // Zoom scale factor (default is 1.0)
const clip = null; // Alternatively, provide [x0, y0, x1, y1] for cropping

const pixmap = doc[0].get_pixmap(scale, clip);
console.log(`Rendered: ${pixmap.width}x${pixmap.height} at ${pixmap.channels} channels`);

// The raw image bytes (RGBA) can be drawn directly to an HTML5 Canvas:
const imageData = new ImageData(
  new Uint8ClampedArray(pixmap.samples.buffer), 
  pixmap.width, 
  pixmap.height
);
// ctx.putImageData(imageData, 0, 0);

```

### Extract Vector Drawings

```javascript
// JavaScript
const drawings = doc[0].get_drawings();
for (const path of drawings) {
  console.log("Path Type:", path.type);
  console.log("Fill Color:", path.fill_color);
  console.log("Stroke Color:", path.stroke_color);
}

```

---

## 13. One-shot Helper

```javascript
// Open document, extract a single page, and close — executing seamlessly in one call
const text = await winnerz.extract_page(pdfBytes, 0, 'text');
const dict = await winnerz.extract_page(pdfBytes, 0, 'dict');

```

### Other module-level helpers

```javascript
const width = await winnerz.measure_text_width('Hello', '/fonts/Roboto.ttf', 12);
```

Python provides `winnerz.measure_text_width(...)`, but does not currently provide the WASM-only `extract_page(...)` or `open_editor(...)` helpers. Python's `winnerz.preload_fonts(...)` is retained for compatibility and is currently a no-op; fonts are cached automatically.

### PDFium editor

Editing is separate from the read-only `Document` wrapper. It works on PDF bytes and returns the edited file from `save()`:

```javascript
const editor = await winnerz.open_editor(pdfBytes);
editor.clean_contents(0);
editor.insert_image_rgba(0, width, height, rgbaBytes, [x0, y0, x1, y1]);
const editedBytes = editor.save(false);
editor.close();
```

The editor also supports `import_pages(sourceEditor, pageRange)`, `PdfiumEditorDoc.create_empty()`, and `close()`. Python exposes related editing operations through `Page.clean_contents()`, `Page.insert_image()`, `Document.save(path)`, and `Document.tobytes()`.

---

## 14. Data Structures

### `WasmPageDict`

```typescript
{
  page_num: number;
  width:    number;
  height:   number;
  blocks:   WasmBlock[];
}

```

### `WasmBlock`

```typescript
{
  type:  0 | 1;     // 0 = text, 1 = image
  bbox:  [x0, y0, x1, y1];
  lines: WasmLine[];
}

```

### `WasmLine`

```typescript
{
  bbox:  [x0, y0, x1, y1];
  wmode: number;           // 0 = horizontal layout, 1 = vertical layout
  dir:   [dx, dy];
  spans: WasmSpan[];
}

```

### `WasmSpan`

```typescript
{
  text:      string;
  bbox:      [x0, y0, x1, y1];
  origin:    [x, y];
  font:      string;
  size:      number;
  ascender:  number;
  descender: number;
  color:     number;   // 0xRRGGBB integer format
  flags:     number;   // 2=italic, 4=serif, 8=mono, 16=bold
  chars?:    WasmChar[]; // Included only when include_chars=true (rawdict/rawjson)
}

```

---

## 15. API Cheatsheet

### Shared extraction APIs

| Python | JavaScript | Notes |
| --- | --- | --- |
| `winnerz.open(path_or_bytes)` | `await winnerz.open(pdfBytes)` | JavaScript opens asynchronously. |
| `winnerz.Document(path_or_bytes)` | `await winnerz.Document(pdfBytes)` | The default-namespace `Document` helper is async in JavaScript. |
| `len(doc)` | `doc.length` / `doc.page_count` | `page.number` is a 0-based index in both wrappers. |
| `page.get_text(mode, sort=False)` | `page.get_text(mode, sort=false)` | Modes: `text`, `dict`, `rawdict`, `json`, `rawjson`, `blocks`, `paragraph`/`paragraphs`. |
| `doc[page_index].get_text(...)` | `doc.get_text(pageIndex, ...)` | JavaScript also provides document-level page-index convenience methods. |
| `page.get_text_trace()` | `page.get_text_trace()` | Per-source-glyph trace. |
| `page.get_page_scene(appearance_mode='normal')` | `page.get_page_scene(appearanceMode='normal')` | Ordered source scene with diagnostics. |
| `page.get_page_layout()` | `page.get_page_layout()` | Inferred geometric candidates, not guaranteed semantics. |
| `page.get_page_geometry()` | `page.get_page_geometry()` | Page boxes and coordinate transforms. |
| `page.get_images()` | `page.get_images()` | Image records include stream and mask metadata. |
| `page.get_drawings()` | `page.get_drawings()` | Requires the relevant PDFium/build support. |
| `page.get_pixmap(matrix=None, clip=None)` | `page.get_pixmap(scaleOrOptions=1.0, clip=null)` | Python accepts a matrix-like scale input; JavaScript accepts a scale or options object. |
| `doc.get_fonts(page_index=0)` | `doc.get_fonts(pageIndex=0)` | Page font records and PDF object IDs. |
| `doc.get_page_font_basenames(page_index=0)` | `doc.get_page_font_basenames(pageIndex=0)` | JavaScript also offers `page.get_page_font_basenames()`. |
| `doc.get_glyph_metrics(font_obj_id, glyph_ids)` | `doc.get_glyph_metrics(fontObjId, glyphIds)` | Font design-unit metrics. |
| `doc.extract_font(font_obj_id)` | `doc.extract_font(fontObjId)` | Returns embedded font bytes when available. |
| `doc.get_all_text()` | `doc.get_all_text()` | Plain text for all pages. |
| `doc.get_all_dicts_json(include_chars=False, sort=False)` | `doc.get_all_dicts_json(include_chars=false, sort=false)` | Returns a JSON string for all pages. |
| — | `doc.get_text_trace(pageIndex)`, `doc.get_page_scene(pageIndex)`, `doc.get_page_layout(pageIndex)` | JavaScript document-level convenience methods; Python calls the corresponding methods on `doc[pageIndex]`. |
| `doc.clear_page_cache()` | `doc.clear_page_cache()` | Clears cached page data. |
| `doc.close()` | `doc.close()` | Releases document resources. |

### Editing APIs and platform differences

| Python high-level API | JavaScript high-level API | Difference |
| --- | --- | --- |
| `page.redact_text(rects, output_path, min_overlap_ratio=0.0)` | `page.redact_text(rects)` | Python writes to `output_path` and returns result metadata; JavaScript returns new PDF bytes. |
| `doc.redact_pages_bytes(page_rects_map)` | `doc.redact_pages_bytes(pageRectsMap)` | Both return PDF bytes. |
| `doc.redact_pages(output_path, page_rects_map)` | — | Python writes the result to a path. |
| `doc.redact_rects(output_path, page_index, rects)` | `doc.redact_page(pageIndex, rects)` | JavaScript returns new PDF bytes. |
| `doc.insert_text_json(json_string, fonts_dir='')` | `doc.insert_text_json(tasks, fontsDir='/fonts')` | Python accepts JSON text; JavaScript accepts an object and serializes it. Both return PDF bytes. |
| `doc.insert_text_fit_spacing_json(json_string, fonts_dir='')` | `doc.insert_text_fit_spacing_json(tasks, fontsDir='/fonts')` | Same input difference as text insertion. |
| `doc.insert_rects_json(json_string)` | `doc.insert_rects_json(tasks)` | Python accepts JSON text; JavaScript accepts an object. |
| `doc.tobytes()` / `doc.save(path)` | `doc.tobytes()` | Python serializes the current PDFium editor state; JavaScript `Document.tobytes()` returns the bytes used to open it. Batch insert methods and `*_bytes` redaction methods return separate output bytes without updating editor state; Python path-based redaction writes to its output path. Use `PdfiumEditorDoc` below to save edited JavaScript documents. |
| `page.clean_contents()` | `editor.clean_contents(pageIndex)` | In JavaScript this belongs to `PdfiumEditorDoc`, not `Page`. |
| `page.insert_image(rect, stream)` | `editor.insert_image_rgba(...)` | JavaScript editor takes decoded RGBA pixels. |

The high-level JavaScript wrapper exposes `doc.get_type3_charprocs(fontObjId)`; the high-level Python package does not currently forward the corresponding lower-level core method. Neither high-level wrapper exposes `page.get_images_json()`.

### Module-level helpers

| Python | JavaScript | Availability |
| --- | --- | --- |
| `winnerz.measure_text_width(text, font_path, font_size, is_bold=False, is_italic=False)` | `await winnerz.measure_text_width(text, fontPath, fontSize, isBold=false, isItalic=false)` | Both. |
| — | `await winnerz.extract_page(pdfBytes, pageIndex=0, mode='text', sort=false)` | JavaScript only. |
| — | `await winnerz.open_editor(pdfBytes)` | JavaScript only; returns a `PdfiumEditorDoc`. |
| — | `await load_winnerz_module(wasmPath)` / `await winnerz.load_module(wasmPath)` | JavaScript only; initializes or retrieves the WASM module. |
| `winnerz.preload_fonts(fonts_dir)` | — | Python compatibility no-op; fonts are cached automatically. |

---

## 16. WASM Platform Notes

The following Python convenience methods do not exist on the high-level WASM `Page`/`Document` objects. Some related edits are available through `PdfiumEditorDoc` instead:

| Python Method | Reason |
| --- | --- |
| `page.insert_image()` | Use `editor.insert_image_rgba(...)` after decoding the image to RGBA pixels. |
| `page.clean_contents()` | Use `editor.clean_contents(pageIndex)`. |
| `doc.save(path)` | Use `editor.save()` to receive bytes, then let the browser application choose how to download/store them. |

These are platform/API-surface differences, not calls that the high-level WASM `Page` object promises to implement.
