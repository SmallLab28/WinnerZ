/**
 * winnerz_wrapper.js
 * JavaScript wrapper for the WinnerZ WASM module. API mirrors Python exactly.
 *
 * Usage (Browser, ESM):
 *   import { open, Document } from './winnerz_wrapper.js';
 *
 *   const doc = await open(pdfBytes);          // Python: winnerz.open(path)
 *   const page = doc[0];                       // Python: doc[0]
 *   const text = page.get_text('text');        // Python: page.get_text('text')
 *   const dicts = doc.get_all_dicts_json(true);// Python: doc.get_all_dicts_json(include_chars=True)
 *   doc.close();
 */

// ─── Module loader (singleton) ────────────────────────────────────────────────

let _modulePromise = null;
let _wasmModule = null;

/**
 * Load (or return cached) WinnerZ WASM module.
 * @param {string} [wasmPath] - Optional path prefix for locating winnerz_wasm.wasm
 * @returns {Promise<object>}
 */
export async function load_winnerz_module(wasmPath = '') {
  if (_wasmModule) return _wasmModule;
  if (_modulePromise) return _modulePromise;

  _modulePromise = (async () => {
    const factory = (await import('./winnerz_wasm.js')).default;
    const opts = {};
    if (wasmPath) {
      opts.locateFile = (file, prefix) =>
        file.endsWith('.wasm') ? wasmPath + file : prefix + file;
    }
    _wasmModule = await factory(opts);
    return _wasmModule;
  })();

  return _modulePromise;
}

// ─── Helpers ──────────────────────────────────────────────────────────────────

/**
 * Serialize a page-keyed map to a JSON string with string keys.
 * Embind JSON parsing requires all keys to be strings.
 */
function _pages_map_to_json(pageTasksMap) {
  return JSON.stringify(
    Object.fromEntries(
      Object.entries(pageTasksMap).map(([k, v]) => [String(k), v])
    )
  );
}

const PARAGRAPH_LINE_GAP_TOLERANCE = 5.0;

function _median(values) {
  const ordered = [...values].sort((a, b) => a - b);
  if (ordered.length === 0) return 0;
  const mid = Math.floor(ordered.length / 2);
  return ordered.length % 2
    ? ordered[mid]
    : (ordered[mid - 1] + ordered[mid]) / 2;
}

function _span_text(span) {
  if (Object.prototype.hasOwnProperty.call(span, 'text')) return String(span.text ?? '');
  return (span.chars || []).map(char => {
    const value = char.c ?? '';
    if (typeof value === 'number') {
      try { return String.fromCodePoint(value); } catch { return '\uFFFD'; }
    }
    return String(value);
  }).join('');
}

function _lines_share_horizontal_flow(first, second) {
  const firstStart = first.inlineStart;
  const firstEnd = first.inlineEnd;
  const secondStart = second.inlineStart;
  const secondEnd = second.inlineEnd;
  const firstWidth = Math.max(0, firstEnd - firstStart);
  const secondWidth = Math.max(0, secondEnd - secondStart);
  const overlap = Math.max(0, Math.min(firstEnd, secondEnd) - Math.max(firstStart, secondStart));
  const shorterWidth = Math.min(firstWidth, secondWidth);
  const overlapRatio = shorterWidth > 0 ? overlap / shorterWidth : 0;
  const alignmentTolerance = Math.max(2, Math.min(4, 0.35 * Math.min(first.lineHeight, second.lineHeight)));
  const alignedEdges =
    Math.abs(firstStart - secondStart) <= alignmentTolerance ||
    Math.abs(firstEnd - secondEnd) <= alignmentTolerance ||
    Math.abs((firstStart + firstEnd - secondStart - secondEnd) / 2) <= alignmentTolerance;
  return overlapRatio >= 0.2 || alignedEdges;
}

function _paragraphs_from_page_dict(pageDict) {
  const groups = [];

  (pageDict.blocks || []).forEach((block, blockNo) => {
    if ((block.type ?? 0) !== 0) return;
    const directionGroups = [];

    (block.lines || []).forEach((line, lineNo) => {
      const spans = line.spans || [];
      const text = spans.map(_span_text).join('');
      if (!text.trim()) return;
      const bbox = line.bbox;
      if (!bbox || bbox.length !== 4) return;

      let dx = Number(line.dir?.[0] ?? 1);
      let dy = Number(line.dir?.[1] ?? 0);
      const length = Math.hypot(dx, dy);
      if (length === 0) {
        dx = 1;
        dy = 0;
      } else {
        dx /= length;
        dy /= length;
      }
      if (dx < 0 || (dx === 0 && dy < 0)) {
        dx = -dx;
        dy = -dy;
      }

      const nx = -dy;
      const ny = dx;
      const corners = [
        [bbox[0], bbox[1]], [bbox[0], bbox[3]],
        [bbox[2], bbox[1]], [bbox[2], bbox[3]],
      ];
      const inlineProjections = corners.map(([x, y]) => x * dx + y * dy);
      const normalProjections = corners.map(([x, y]) => x * nx + y * ny);
      const origins = spans
        .map(span => span.origin)
        .filter(origin => origin && origin.length >= 2)
        .map(origin => Number(origin[0]) * nx + Number(origin[1]) * ny);
      const baselineOrigin = spans
        .map(span => span.origin)
        .find(origin => origin && origin.length >= 2);
      const baseline = origins.length
        ? _median(origins)
        : ((bbox[0] + bbox[2]) * 0.5) * nx + ((bbox[1] + bbox[3]) * 0.5) * ny;
      const record = {
        text: text.replace(/[\r\n]+$/, ''),
        bbox: bbox.map(Number),
        baseline,
        inlineStart: Math.min(...inlineProjections),
        inlineEnd: Math.max(...inlineProjections),
        lineHeight: Math.max(...normalProjections) - Math.min(...normalProjections),
        dir: [dx, dy],
        wmode: Number(line.wmode ?? 0),
        blockNo,
        lineNo,
        baselineOrigin: baselineOrigin ? baselineOrigin.map(Number) : [Number(bbox[0]), Number(bbox[3])],
        runs: spans,
      };
      let group = directionGroups.find(candidate =>
        candidate.wmode === record.wmode &&
        candidate.dir[0] * dx + candidate.dir[1] * dy >= 0.995
      );
      if (!group) {
        group = { dir: [dx, dy], wmode: record.wmode, lines: [] };
        directionGroups.push(group);
      }
      group.lines.push(record);
    });

    for (const group of directionGroups) {
      group.lines.sort((a, b) => a.baseline - b.baseline || a.bbox[0] - b.bbox[0] || a.lineNo - b.lineNo);
      const flowTracks = [];
      for (const line of group.lines) {
        let bestTrack = null;
        let bestBaseline = Number.NEGATIVE_INFINITY;
        for (const track of flowTracks) {
          const previous = track.lines[track.lines.length - 1];
          if (previous.baseline < line.baseline &&
              previous.baseline > bestBaseline &&
              _lines_share_horizontal_flow(previous, line)) {
            bestTrack = track;
            bestBaseline = previous.baseline;
          }
        }
        if (bestTrack) bestTrack.lines.push(line);
        else flowTracks.push({ lines: [line] });
      }

      for (const track of flowTracks) {
        const gaps = [];
        for (let i = 1; i < track.lines.length; i++) {
          const gap = track.lines[i].baseline - track.lines[i - 1].baseline;
          gaps.push(gap > 0 ? { gap } : null);
        }
        groups.push({ lines: track.lines, gaps, blockNo });
      }
    }
  });

  const paragraphs = [];
  for (const group of groups) {
    const localGaps = group.gaps.filter(Boolean).map(item => item.gap);
    if (localGaps.length === 0) continue;
    const center = _median(localGaps);

    let run = [group.lines[0]];
    let runGaps = [];
    const emitRun = () => {
      if (run.length < 2) return;
      const deviations = runGaps.map(gap => Math.abs(gap - center));
      paragraphs.push({
        text: run.map(line => line.text).join('\n'),
        bbox: [
          Math.min(...run.map(line => line.bbox[0])),
          Math.min(...run.map(line => line.bbox[1])),
          Math.max(...run.map(line => line.bbox[2])),
          Math.max(...run.map(line => line.bbox[3])),
        ],
        block_no: group.blockNo,
        classification: 'paragraph_candidate',
        confidence: Number((0.45 + 0.35 * Math.max(0, Math.min(1,
          1 - (_median(deviations) / Math.max(PARAGRAPH_LINE_GAP_TOLERANCE, 0.001))
        ))).toFixed(3)),
        lines: run.map(line => ({
          text: line.text,
          bbox: line.bbox,
          baseline: line.baseline,
          baseline_origin: line.baselineOrigin,
          direction: line.dir,
          wmode: line.wmode,
          block_no: line.blockNo,
          line_no: line.lineNo,
          runs: line.runs,
        })),
        line_gaps: runGaps,
      });
    };

    for (let i = 0; i < group.gaps.length; i++) {
      const gap = group.gaps[i];
      const previousLine = group.lines[i];
      const nextLine = group.lines[i + 1];
      if (gap && _lines_share_horizontal_flow(previousLine, nextLine) &&
          Math.abs(gap.gap - center) <= PARAGRAPH_LINE_GAP_TOLERANCE) {
        run.push(nextLine);
        runGaps.push(gap.gap);
      } else {
        emitRun();
        run = [nextLine];
        runGaps = [];
      }
    }
    emitRun();
  }

  return paragraphs.sort((a, b) => a.bbox[1] - b.bbox[1] || a.bbox[0] - b.bbox[0]);
}

function _chars_with_trace_indices(chars) {
  if (!Array.isArray(chars)) return chars ?? null;
  return chars.map(rawChar => {
    if (!rawChar || typeof rawChar !== 'object') return rawChar;
    const char = { ...rawChar };
    char.text_trace_index = Number.isInteger(char.text_trace_index) && char.text_trace_index >= 0
      ? char.text_trace_index : null;
    return char;
  });
}

function _page_layout_from_dict(pageDict, pageIndex, taggedStructure = null, textTrace = []) {
  const pageBbox = [0, 0, Number(pageDict.width || 0), Number(pageDict.height || 0)];
  const pageWidth = Math.max(1, pageBbox[2] - pageBbox[0]);
  const rawLines = [];
  const fontSizes = [];
  (pageDict.blocks || []).forEach((block, blockNo) => {
    if ((block.type ?? 0) !== 0) return;
    (block.lines || []).forEach((line, lineNo) => {
      if (!line.bbox || line.bbox.length !== 4) return;
      const spans = line.spans || [];
      const text = spans.map(_span_text).join('').replace(/[\r\n]+$/, '');
      if (!text.trim()) return;
      const bbox = line.bbox.map(Number);
      const origins = spans.map(span => span.origin).filter(origin => origin && origin.length >= 2);
      const baseline = origins.length ? origins[0].slice(0, 2).map(Number) : [bbox[0], bbox[3]];
      for (const span of spans) {
        const size = Number(span.size || 0);
        if (size > 0) fontSizes.push(size);
      }
      rawLines.push({
        text, bbox, block_no: blockNo, line_no: lineNo, baseline,
        direction: (line.dir || [1, 0]).map(Number), wmode: Number(line.wmode || 0), runs: spans,
      });
    });
  });

  const typicalFont = fontSizes.length ? _median(fontSizes) : 10;
  const spanWidthThreshold = pageWidth * 0.70;
  const xTolerance = Math.max(8, Math.min(36, typicalFont * 2.75));
  const anchorClusters = [];
  for (const line of [...rawLines].sort((a, b) => a.bbox[0] - b.bbox[0])) {
    const width = line.bbox[2] - line.bbox[0];
    if (width < typicalFont * 2 || width >= spanWidthThreshold) continue;
    const x0 = line.bbox[0];
    let cluster = null;
    for (const current of anchorClusters) {
      if (!cluster || Math.abs(current.anchor - x0) < Math.abs(cluster.anchor - x0)) cluster = current;
    }
    if (!cluster || Math.abs(cluster.anchor - x0) > xTolerance) anchorClusters.push({ anchor: x0, lines: [line] });
    else {
      cluster.lines.push(line);
      cluster.anchor = _median(cluster.lines.map(member => member.bbox[0]));
    }
  }
  let significant = anchorClusters.filter(cluster => cluster.lines.length >= Math.max(3, Math.ceil(rawLines.length * 0.08)));
  const columnStructureKnown = significant.length > 0;
  if (significant.length === 0) {
    const fallback = rawLines.filter(line => line.bbox[2] - line.bbox[0] < spanWidthThreshold);
    if (fallback.length) significant = [{ anchor: _median(fallback.map(line => line.bbox[0])), lines: fallback }];
  }
  significant.sort((a, b) => a.anchor - b.anchor);
  const columns = significant.map(cluster => {
    const lines = cluster.lines;
    const bbox = [
      Math.min(...lines.map(line => line.bbox[0])), Math.min(...lines.map(line => line.bbox[1])),
      Math.max(...lines.map(line => line.bbox[2])), Math.max(...lines.map(line => line.bbox[3])),
    ];
    return { anchor: cluster.anchor, base_bbox: bbox.slice(), bbox: bbox.slice(), candidates: [], scores: [] };
  });
  if (columns.length === 0) columns.push({ anchor: 0, base_bbox: pageBbox.slice(), bbox: pageBbox.slice(), candidates: [], scores: [] });

  const paragraphs = _paragraphs_from_page_dict(pageDict);
  const candidates = [];
  const covered = new Set();
  for (const paragraph of paragraphs) {
    for (const line of paragraph.lines) covered.add(`${line.block_no}:${line.line_no}`);
    candidates.push({
      text: paragraph.text, bbox: paragraph.bbox, block_no: paragraph.block_no,
      classification: 'paragraph_candidate', confidence: paragraph.confidence,
      line_gaps: paragraph.line_gaps, lines: paragraph.lines,
    });
  }
  for (const line of rawLines) {
    if (covered.has(`${line.block_no}:${line.line_no}`)) continue;
    candidates.push({
      text: line.text, bbox: line.bbox, block_no: line.block_no,
      classification: 'unknown', confidence: 0, line_gaps: [], lines: [line],
    });
  }

  const spanning = [];
  for (const candidate of candidates.sort((a, b) => a.bbox[1] - b.bbox[1] || a.bbox[0] - b.bbox[0])) {
    const bbox = candidate.bbox.map(Number);
    const width = Math.max(0, bbox[2] - bbox[0]);
    if (columns.length > 1 && width >= spanWidthThreshold) {
      spanning.push(candidate);
      continue;
    }
    const center = (bbox[0] + bbox[2]) * 0.5;
    let bestIndex = 0;
    let bestScore = -Infinity;
    columns.forEach((column, index) => {
      const cb = column.base_bbox;
      const overlap = Math.max(0, Math.min(bbox[2], cb[2]) - Math.max(bbox[0], cb[0]));
      const shorter = Math.min(width, Math.max(0, cb[2] - cb[0]));
      const overlapRatio = shorter > 0 ? overlap / shorter : 0;
      const columnCenter = (cb[0] + cb[2]) * 0.5;
      const score = 2 * overlapRatio - Math.abs(center - columnCenter) / pageWidth;
      if (score > bestScore) { bestIndex = index; bestScore = score; }
    });
    const column = columns[bestIndex];
    column.candidates.push(candidate);
    column.scores.push(Math.max(0.2, Math.min(0.8, 0.35 + bestScore * 0.25)));
    column.bbox = [
      Math.min(column.bbox[0], bbox[0]), Math.min(column.bbox[1], bbox[1]),
      Math.max(column.bbox[2], bbox[2]), Math.max(column.bbox[3], bbox[3]),
    ];
  }

  const tagAvailable = taggedStructure === true;
  const tagUnknown = taggedStructure === null;
  const source = tagAvailable ? 'tagged_structure_unmapped' : tagUnknown ? 'unknown' : 'geometric_inference';
  const layoutUnknown = !columnStructureKnown;
  const readingConfidence = (tagAvailable || tagUnknown || layoutUnknown) ? 0 : (columns.length < 2 ? 0.35 : 0.55);
  const layoutLinesFor = (candidate, parentId) => candidate.lines.map((line, lineOrder) => {
    const lineId = `${parentId}-l-${lineOrder}`;
    const runs = (line.runs || []).map((run, runOrder) => ({
      id: `${lineId}-r-${runOrder}`, parent_id: lineId, order: runOrder,
      text: _span_text(run), bbox: (run.bbox || line.bbox).map(Number),
      font: run.font ?? null, size: run.size ?? null, color: run.color ?? null,
      flags: run.flags ?? null, chars: _chars_with_trace_indices(run.chars),
      role: tagAvailable ? 'unknown' : 'text_run',
      confidence: (tagAvailable || tagUnknown) ? 0 : 1,
    }));
    return {
      id: lineId, parent_id: parentId, order: lineOrder,
      text: line.text, bbox: line.bbox.map(Number),
      baseline: line.baseline_origin || line.baseline || null,
      direction: (line.direction || line.dir || [1, 0]).map(Number),
      wmode: line.wmode ?? 0, runs,
      role: tagAvailable ? 'unknown' : 'line',
      confidence: (tagAvailable || tagUnknown) ? 0 : 0.8,
    };
  });
  const outputColumns = columns.map((column, columnNo) => {
    const paragraphNodes = column.candidates
      .sort((a, b) => a.bbox[1] - b.bbox[1] || a.bbox[0] - b.bbox[0])
      .map((candidate, order) => {
        const paragraphId = `p-${order}`;
        const lines = candidate.lines.map((line, lineOrder) => {
          const lineId = `${paragraphId}-l-${lineOrder}`;
          const runs = (line.runs || []).map((run, runOrder) => ({
            id: `${lineId}-r-${runOrder}`, parent_id: lineId, order: runOrder,
            text: _span_text(run), bbox: (run.bbox || line.bbox).map(Number),
            font: run.font ?? null, size: run.size ?? null, color: run.color ?? null,
            flags: run.flags ?? null, chars: _chars_with_trace_indices(run.chars),
            role: tagAvailable ? 'unknown' : 'text_run',
            confidence: (tagAvailable || tagUnknown) ? 0 : 1,
          }));
          return {
            id: lineId, parent_id: paragraphId, order: lineOrder, text: line.text,
            bbox: line.bbox.map(Number), baseline: line.baseline_origin || line.baseline || null,
            direction: (line.direction || line.dir || [1, 0]).map(Number),
            wmode: line.wmode ?? 0, runs,
            role: tagAvailable ? 'unknown' : 'line',
            confidence: (tagAvailable || tagUnknown) ? 0 : 0.8,
          };
        });
        return {
          id: paragraphId, parent_id: `column-${columnNo}`, order, text: candidate.text,
          bbox: candidate.bbox.map(Number),
          classification: tagAvailable ? 'unknown' : candidate.classification,
          line_gaps: candidate.line_gaps || [], lines,
          confidence: (tagAvailable || tagUnknown) ? 0 : Number(candidate.confidence || 0),
        };
      });
    return {
      id: `column-${columnNo}`, parent_id: 'region-0',
      order: (tagAvailable || tagUnknown || layoutUnknown) ? null : columnNo,
      bbox: column.bbox.map(Number),
      classification: (tagAvailable || tagUnknown || layoutUnknown) ? 'unknown' : 'column_candidate',
      confidence: (tagAvailable || tagUnknown || layoutUnknown) ? 0 : (column.scores.length ? _median(column.scores) : 0.35),
      paragraphs: paragraphNodes,
    };
  });
  return {
    layout_version: 1, page_index: pageIndex,
    coordinate_space: 'cropped page coordinates, origin at top-left',
    structure_tree_present: taggedStructure, structure_source: source,
    reading_order_confidence: readingConfidence,
    unknowns: tagAvailable
      ? ['tagged structure is present but cannot yet be mapped to glyphs']
      : tagUnknown
        ? ['tagged-structure availability is unknown']
        : layoutUnknown
          ? ['no repeated line anchors; column structure is unknown']
          : ['paragraphs and columns are geometric candidates, not source semantics'],
    regions: [{
      id: 'region-0', parent_id: null, order: 0, bbox: pageBbox,
      classification: 'page', confidence: 1, columns: outputColumns,
      spanning_blocks: spanning.map((item, index) => ({
        id: `spanning-${index}`, parent_id: 'region-0', order: index,
        bbox: item.bbox.map(Number), block_no: item.block_no,
        text: item.text, line_gaps: item.line_gaps || [],
        lines: layoutLinesFor(item, `spanning-${index}`), classification: 'unknown',
        confidence: (tagAvailable || tagUnknown) ? 0 : 0.35,
      })),
    }],
  };
}
// ─── class Page ───────────────────────────────────────────────────────────────

/**
 * Represents a single PDF page. Mirrors Python class Page.
 * Obtain via: const page = doc[0]  or  doc.get_page(0)
 */
export class Page {
  /**
   * @param {Document} doc
   * @param {number} index
   */
  constructor(doc, index) {
    this._doc = doc;
    this.index = index;
  }

  /** 0-based page number. Python: page.number */
  get number() {
    return this.index;
  }

  /** Reference to parent Document. Python: page.parent */
  get parent() {
    return this._doc;
  }

  /**
   * Page bounding box. Python: page.rect
   * @returns {{ x0: number, y0: number, x1: number, y1: number, width: number, height: number }}
   */
  get rect() {
    return this._doc.page_rect(this.index);
  }

  /**
   * Extract text using a mode string. Python: page.get_text(mode, sort)
   * @param {'text'|'dict'|'rawdict'|'json'|'rawjson'|'blocks'|'paragraph'|'paragraphs'} [mode='dict']
   * @param {boolean} [sort=false]
   * @returns {string|object}
   */
  get_text(mode = 'dict', sort = false) {
    const d = this._doc._raw;
    switch (mode.toLowerCase()) {
      case 'text': return d.getTextPlain(this.index, sort);
      case 'dict': return JSON.parse(d.getDict(this.index, sort));
      case 'rawdict': return JSON.parse(d.getRawDict(this.index, sort));
      case 'json': return d.getJson(this.index, false, sort);
      case 'rawjson': return d.getJson(this.index, true, sort);
      case 'blocks': return JSON.parse(d.getBlocks(this.index, sort));
      case 'paragraph':
      case 'paragraphs': return _paragraphs_from_page_dict(this.get_text('dict', sort));
      default: throw new Error(`Winnerz: unsupported text mode: "${mode}"`);
    }
  }

  /** Return glyph placements, direct trace indices, and ink bounds with confidence. */
  get_text_trace() {
    return JSON.parse(this._doc._raw.getTextTrace(this.index));
  }

  /** Return ordered page items; text glyphs include trace links and ink bounds. */
  get_page_scene(appearanceMode = 'normal') {
    if (!['normal', 'rollover', 'down'].includes(appearanceMode)) {
      throw new TypeError('appearanceMode must be "normal", "rollover", or "down"');
    }
    const raw = this._doc._raw;
    if (appearanceMode === 'normal') return JSON.parse(raw.getPageScene(this.index));
    if (typeof raw.getPageSceneForAppearance !== 'function') {
      throw new Error('WinnerZ WASM must be rebuilt to select rollover/down annotation appearances');
    }
    return JSON.parse(raw.getPageSceneForAppearance(this.index, appearanceMode));
  }

  /** Return a layout tree whose chars link directly to get_text_trace() indices. */
  get_page_layout() {
    const raw = this._doc._raw;
    const taggedStructure = typeof raw.hasStructureTree === 'function'
      ? Boolean(raw.hasStructureTree())
      : null;
    return _page_layout_from_dict(this.get_text('rawdict'), this.index, taggedStructure);
  }

  /** Return raw page boxes and the PDF-user-space to cropped-page transforms. */
  get_page_geometry() {
    return JSON.parse(this._doc._raw.getPageGeometry(this.index));
  }

  /**
   * Get real font basenames for this page.
   * Python: doc.get_page_font_basenames(i)
   * @returns {Record<string, string>}
   */
  get_page_font_basenames() {
    return this._doc.get_page_font_basenames(this.index);
  }

  /**
   * Extract image XObjects from the page.
   * Python: page.get_images()
   * @returns {Array<{id: string, width: number, height: number, bpc: number, colorspace: string, filter: string, stream: Uint8Array, stream_decoded: boolean, smask_stream: Uint8Array|null, smask_obj_id: number|null, mask_obj_id: number|null, mask_image: object|null, soft_mask_image: object|null, image_mask: boolean, interpolate: boolean, smask_in_data: number, mask_color_key: number[], decode: number[]}>}
   */
  get_images() {
    return this._doc._raw.getImages(this.index);
  }

  /**
   * Redact (black-out) rectangular areas. Returns new PDF bytes.
   * Python: page.redact_text(rects)
   * @param {Array<[number,number,number,number]>} rects
   * @returns {Uint8Array}
   */
  redact_text(rects) {
    return this._doc.redact_page(this.index, rects);
  }

  /**
   * Get vector drawings. Python: page.get_drawings()
   * Requires PDFium enabled in WASM build.
   */
  get_drawings() {
    return this._doc._raw.getDrawings(this.index);
  }

  /**
   * Render page to image/pixmap. Python: page.get_pixmap()
   * Requires PDFium enabled in WASM build.
   * @param {number|Object} options Zoom level or options object {scale, clip, hide_text}
   * @param {Array<number>|null} clip [x0, y0, x1, y1] crop box
   * @returns {{width: number, height: number, channels: number, stride: number, samples: Uint8Array}}
   */
  get_pixmap(options = 1.0, clip = null) {
    let scale = 1.0;
    let hide_text = false;
    
    if (typeof options === 'number') {
      scale = options;
    } else if (options && typeof options === 'object') {
      scale = options.scale ?? 1.0;
      clip = options.clip ?? clip;
      hide_text = options.hide_text ?? false;
    }
    
    return this._doc._raw.renderPage(this.index, scale, clip, { hide_text });
  }
}

// ─── class Document ───────────────────────────────────────────────────────────

/**
 * Represents a PDF document. Mirrors Python class Document.
 */
export class Document {
  /** @type {any} Raw WASM WasmDocument Embind object */
  _raw = null;
  _closed = false;
  _page_count = 0;
  _pages = [];
  _originalBytes = null; // Cache tobytes()

  /**
   * Async factory — use instead of new Document().
   * Python equivalent: Document(path_or_bytes)
   * @param {Uint8Array|ArrayBuffer} pdfData
   * @param {string} [wasmPath='']
   * @returns {Promise<Document>}
   */
  static async create(pdfData, wasmPath = '') {
    const W = await load_winnerz_module(wasmPath);
    let bytes = pdfData instanceof Uint8Array ? pdfData : new Uint8Array(pdfData);
    let rawDoc = new W.Document(bytes); // Changed to W.Document per new embind name
    
    // Auto-fallback: If file is encrypted (or has CMap issues handled by PDFium), 
    // we rebuild it using PdfiumEditorDoc to flatten it, matching the Python wrapper logic.
    if (rawDoc.isEncrypted()) {
      try {
        const srcDoc = new W.PdfiumEditorDoc(bytes);
        const dstDoc = new W.PdfiumEditorDoc();
        dstDoc.import_pages(srcDoc, "");
        const rebuiltBytes = dstDoc.save(false);
        
        srcDoc.close(); srcDoc.delete();
        dstDoc.close(); dstDoc.delete();
        rawDoc.delete();
        
        bytes = rebuiltBytes;
        rawDoc = new W.Document(bytes);
      } catch (e) {
        console.warn("Winnerz: Encrypted PDF auto-rebuild failed. Text extraction may be incomplete.", e);
      }
    }

    const doc = new Document();
    doc._raw = rawDoc;
    doc._originalBytes = bytes;
    doc._page_count = rawDoc.pageCount();
    doc._pages = new Array(doc._page_count).fill(null);

    // Proxy: support doc[0], doc[1], doc[-1] syntax — same as Python
    return new Proxy(doc, {
      get(target, prop, receiver) {
        if (typeof prop === 'string' && /^-?\d+$/.test(prop)) {
          let idx = parseInt(prop, 10);
          if (idx < 0) idx = target._page_count + idx;
          return target.get_page(idx);
        }
        return Reflect.get(target, prop, receiver);
      }
    });
  }

  _assert_open() {
    if (this._closed) throw new Error('Winnerz: document is closed (close() was already called).');
  }

  // ── Properties ──────────────────────────────────────────────────────────────

  /** Total page count. Python: len(doc) */
  get length() { this._assert_open(); return this._page_count; }

  /** Total page count. Python: doc._page_count */
  get page_count() { this._assert_open(); return this._page_count; }

  /** Whether the PDF is encrypted. Python: doc.is_encrypted */
  get is_encrypted() { this._assert_open(); return this._raw.isEncrypted(); }

  // ── Page access ─────────────────────────────────────────────────────────────

  /**
   * Get a page by index. Python: doc[i]
   * Supports negative indices: doc.get_page(-1) → last page.
   * @param {number} pageIndex
   * @returns {Page}
   */
  get_page(pageIndex) {
    this._assert_open();
    if (pageIndex < 0 || pageIndex >= this._page_count) {
      throw new RangeError(`Page index ${pageIndex} out of range (0..${this._page_count - 1})`);
    }
    if (!this._pages[pageIndex]) {
      this._pages[pageIndex] = new Page(this, pageIndex);
    }
    return this._pages[pageIndex];
  }

  // ── Page rect ───────────────────────────────────────────────────────────────

  /**
   * Get page dimensions. Python: doc[i].rect
   * @param {number} pageIndex
   * @returns {{ x0: number, y0: number, x1: number, y1: number, width: number, height: number }}
   */
  page_rect(pageIndex) {
    this._assert_open();
    const arr = JSON.parse(this._raw.pageRect(pageIndex));
    return { x0: arr[0], y0: arr[1], x1: arr[2], y1: arr[3], width: arr[2] - arr[0], height: arr[3] - arr[1] };
  }

  // ── Text extraction ─────────────────────────────────────────────────────────

  /**
   * Extract plain text from all pages using C++ (Multi-threaded if enabled).
   * Pages are joined with \f (form-feed) characters between them.
   * Python: doc.get_all_text()
   * @returns {string}
   */
  get_all_text() {
    this._assert_open();
    return this._raw.getAllText();
  }

  /**
   * Extract full structured data for all pages as a raw JSON string (WasmPageDict[]).
   * Python: doc.get_all_dicts_json(include_chars=False, sort=False)
   * Use JSON.parse() to obtain the array of page dicts.
   * @param {boolean} [include_chars=false] Include per-character data
   * @param {boolean} [sort=false] Sort output in reading order
   * @returns {string} Raw JSON string
   */
  get_all_dicts_json(include_chars = false, sort = false) {
    this._assert_open();
    return this._raw.getAllDictsJson(include_chars, sort);
  }

  // ── Per-page text (convenience) ─────────────────────────────────────────────

  get_text(pageIndex, mode = 'dict', sort = false) {
    return this.get_page(pageIndex).get_text(mode, sort);
  }

  get_text_trace(pageIndex) {
    return this.get_page(pageIndex).get_text_trace();
  }

  get_page_scene(pageIndex, appearanceMode = 'normal') {
    return this.get_page(pageIndex).get_page_scene(appearanceMode);
  }

  get_page_layout(pageIndex) {
    return this.get_page(pageIndex).get_page_layout();
  }

  // ── Font info ───────────────────────────────────────────────────────────────

  get_page_font_basenames(pageIndex = 0) {
    this._assert_open();
    return JSON.parse(this._raw.getPageFontBasenames(pageIndex));
  }

  get_fonts(pageIndex = 0) {
    this._assert_open();
    return this._raw.getFonts(pageIndex);
  }

  extract_font(fontObjId) {
    this._assert_open();
    return this._raw.extractFont(fontObjId);
  }

  get_glyph_metrics(fontObjId, glyphIds) {
    this._assert_open();
    return JSON.parse(this._raw.getGlyphMetricsJson(fontObjId, glyphIds));
  }

  /** Return decoded Type 3 CharProc programs and their PDF-space metrics. */
  get_type3_charprocs(fontObjId) {
    this._assert_open();
    return JSON.parse(this._raw.getType3CharprocsJson(fontObjId));
  }

  // ── Cache ───────────────────────────────────────────────────────────────────

  clear_page_cache() {
    this._assert_open();
    this._raw.clearPageCache();
  }

  // ── Redaction ───────────────────────────────────────────────────────────────

  redact_page(pageIndex, rects) {
    this._assert_open();
    // Return Uint8Array directly from WASM C++ wrapper
    return this._raw.redactRects(pageIndex, JSON.stringify(rects));
  }

  redact_pages_bytes(page_rects_map) {
    this._assert_open();
    // Return Uint8Array directly from WASM C++ wrapper
    return this._raw.redactPagesBytes(_pages_map_to_json(page_rects_map));
  }

  // ── Insert rects ────────────────────────────────────────────────────────────

  insert_rects_json(page_tasks_map) {
    this._assert_open();
    // Return Uint8Array directly from WASM C++ wrapper
    return this._raw.insertRectsToPagesJson(_pages_map_to_json(page_tasks_map));
  }

  // ── Original bytes ──────────────────────────────────────────────────────────

  /**
   * Return the original in-memory PDF bytes.
   * Python: doc.tobytes()
   * @returns {Uint8Array}
   */
  tobytes() {
    this._assert_open();
    return this._originalBytes;
  }

  // ── Insert text ─────────────────────────────────────────────────────────────

  insert_text_json(page_tasks_map, fonts_dir = '/fonts') {
    this._assert_open();
    const json = JSON.stringify(
      Object.fromEntries(
        Object.entries(page_tasks_map).map(([k, tasks]) => [
          String(k),
          tasks.map(t => ({
            text: t.text ?? '',
            rect: t.rect,
            size: t.size ?? 12,
            color: t.color ?? [0, 0, 0],
            bold: t.bold ?? false,
            italic: t.italic ?? false,
            multiline: t.multiline ?? false,
            font_family: t.font_family ?? ''
          }))
        ])
      )
    );
    // Return Uint8Array directly from WASM C++ wrapper
    return this._raw.insertTextToPagesJson(json, fonts_dir);
  }

  insert_text_fit_spacing_json(page_tasks_map, fonts_dir = '/fonts') {
    this._assert_open();
    const json = JSON.stringify(
      Object.fromEntries(
        Object.entries(page_tasks_map).map(([k, tasks]) => [
          String(k),
          tasks.map(t => ({
            text: t.text ?? '',
            rect: t.rect,
            size: t.size ?? 12,
            color: t.color ?? [0, 0, 0],
            bold: t.bold ?? false,
            italic: t.italic ?? false,
            multiline: t.multiline ?? false,
            font_family: t.font_family ?? ''
          }))
        ])
      )
    );
    // Return Uint8Array directly from WASM C++ wrapper
    return this._raw.insertTextToPagesFitSpacingJson(json, fonts_dir);
  }

  // ── Lifecycle ──────────────────────────────────────────────────────────

  close() {
    if (!this._closed && this._raw) {
      this._raw.delete(); // Delete WASM heap object
      this._raw = null;
      this._closed = true;
      this._pages = [];
      this._originalBytes = null;
    }
  }

  [Symbol.dispose]() { this.close(); }
}

// ─── open() — top-level helper (Python: winnerz.open) ────────────────────────

export async function open(pdfData, wasmPath = '') {
  return Document.create(pdfData, wasmPath);
}

// ─── extract_page() — one-shot convenience helper ────────────────────────────

export async function extract_page(pdfData, pageIndex = 0, mode = 'text', sort = false) {
  const doc = await open(pdfData);
  try {
    return doc[pageIndex].get_text(mode, sort);
  } finally {
    doc.close();
  }
}

// ─── measureTextWidth — đo chiều rộng chữ ────────────────────────────────────

/**
 * Đo chiều rộng của một đoạn text dùng HarfBuzz + FreeType.
 * @param {string} text
 * @param {string} fontPath  Đường dẫn file font (ví dụ: '/fonts/Roboto.ttf')
 * @param {number} fontSize  Kích thước cỡ chữ (pt)
 * @param {boolean} [isBold=false]
 * @param {boolean} [isItalic=false]
 * @param {string} [wasmPath='']
 * @returns {Promise<number>}
 */
export async function measure_text_width(text, fontPath, fontSize, isBold = false, isItalic = false, wasmPath = '') {
  const W = await load_winnerz_module(wasmPath);
  return W.measureTextWidth(text, fontPath, fontSize, isBold, isItalic);
}

// ─── class PdfiumEditorDoc ────────────────────────────────────────────────────

/**
 * Gọi hàm optimize PDF độc lập (không cần PdfiumEditorDoc).
 * Nén PDF bằng cách sử dụng WinExtract parser.
 * @param {Uint8Array|ArrayBuffer} pdfData
 * @param {number} max_dpi
 * @param {number} jpeg_quality
 * @param {string} [wasmPath='']
 * @returns {Promise<Uint8Array>} mảng byte của PDF đã nén
 */
export async function optimize_pdf(pdfData, max_dpi = 150, jpeg_quality = 75, wasmPath = '') {
  const W = await load_winnerz_module(wasmPath);
  if (!W.optimizePdf) {
    throw new Error('Hàm optimizePdf không khả dụng trong bản WASM này.');
  }
  const bytes = pdfData instanceof Uint8Array ? pdfData : new Uint8Array(pdfData);
  return W.optimizePdf(bytes, max_dpi, jpeg_quality);
}

/**
 * Lớp chỉnh sửa PDF dùng PDFium. Hỗ trợ ghép trang, thêm ảnh, nén ảnh.
 * Yêu cầu build WASM với flag WINNERZ_USE_PDFIUM_PREVIEW=1.
 *
 * Usage:
 *   const editor = await PdfiumEditorDoc.create(pdfBytes);
 *   editor.clean_contents(0);
 *   editor.insert_image_rgba(0, w, h, rgbaBytes, [x0, y0, x1, y1]);
 *   editor.optimize(144, 80);
 *   const newPdf = editor.save();
 *   editor.close();
 */
export class PdfiumEditorDoc {
  /** @type {any} Raw WASM PdfiumEditorDoc Embind object */
  _raw = null;
  _closed = false;

  /**
   * Async factory — load PDF từ bytes.
   * @param {Uint8Array|ArrayBuffer} pdfData
   * @param {string} [wasmPath='']
   * @returns {Promise<PdfiumEditorDoc>}
   */
  static async create(pdfData, wasmPath = '') {
    const W = await load_winnerz_module(wasmPath);
    const bytes = pdfData instanceof Uint8Array ? pdfData : new Uint8Array(pdfData);
    const editor = new PdfiumEditorDoc();
    
    editor._W = W;
    if (!W.PdfiumEditorDoc) {
      // Tương thích ngược: Fallback sang dùng optimizePdf mới nếu không có PDFium
      editor._is_fallback = true;
      editor._pdfData = bytes;
    } else {
      editor._is_fallback = false;
      editor._raw = new W.PdfiumEditorDoc(bytes);
    }
    return editor;
  }

  /**
   * Async factory — tạo tài liệu PDF rỗng.
   * @param {string} [wasmPath='']
   * @returns {Promise<PdfiumEditorDoc>}
   */
  static async create_empty(wasmPath = '') {
    const W = await load_winnerz_module(wasmPath);
    if (!W.PdfiumEditorDoc) {
      throw new Error('PdfiumEditorDoc không khả dụng trong bản WASM này.');
    }
    const editor = new PdfiumEditorDoc();
    editor._raw = new W.PdfiumEditorDoc();
    return editor;
  }

  _assert_open() {
    if (this._closed) throw new Error('PdfiumEditorDoc đã đóng.');
  }

  /**
   * Ghép trang từ tài liệu nguồn vào tài liệu hiện tại.
   * @param {PdfiumEditorDoc} srcEditor Tài liệu nguồn
   * @param {string} [pageRange=''] Chuỗi range trang (VD: "1,3,5-7"). Rỗng = toàn bộ.
   */
  import_pages(srcEditor, pageRange = '') {
    this._assert_open();
    if (!(srcEditor instanceof PdfiumEditorDoc) || srcEditor._closed) {
      throw new Error('srcEditor phải là một PdfiumEditorDoc đang mở.');
    }
    this._raw.import_pages(srcEditor._raw, pageRange);
  }

  /**
   * Xuất tài liệu ra Uint8Array (bytes PDF).
   * @param {boolean} [incremental=false] Lưu theo kiểu incremental (nhanh hơn nhưng file to hơn)
   * @returns {Uint8Array}
   */
  save(incremental = false) {
    this._assert_open();
    if (this._is_fallback) {
      return this._pdfData; // Trả về mảng byte đã nén
    }
    return this._raw.save(incremental);
  }

  /**
   * Xoá toàn bộ nội dung (objects) trong một trang.
   * @param {number} pageIndex
   */
  clean_contents(pageIndex) {
    this._assert_open();
    this._raw.clean_contents(pageIndex);
  }

  /**
   * Chèn ảnh RGBA vào một vị trí trên trang.
   * @param {number} pageIndex
   * @param {number} width   Chiều rộng ảnh (pixel)
   * @param {number} height  Chiều cao ảnh (pixel)
   * @param {Uint8Array} rgbaBytes  Dữ liệu pixel RGBA (width * height * 4 bytes)
   * @param {[number,number,number,number]} rect [x0, y0, x1, y1] trong toạ độ PDF
   */
  insert_image_rgba(pageIndex, width, height, rgbaBytes, rect) {
    this._assert_open();
    const bytes = rgbaBytes instanceof Uint8Array ? rgbaBytes : new Uint8Array(rgbaBytes);
    this._raw.insert_image_rgba(pageIndex, width, height, bytes, rect);
  }

  /**
   * Tối ưu hoá / nén ảnh trong toàn bộ tài liệu.
   * Ảnh có DPI vượt quá max_dpi sẽ được downscale và nén lại bằng JPEG.
   * @param {number} [maxDpi=144]      DPI tối đa muốn giữ lại
   * @param {number} [jpegQuality=80] Chất lượng JPEG (1–100)
   */
  optimize(maxDpi = 144, jpegQuality = 80) {
    this._assert_open();
    if (this._is_fallback) {
      if (!this._W.optimizePdf) throw new Error('Hàm optimizePdf không khả dụng.');
      this._pdfData = this._W.optimizePdf(this._pdfData, maxDpi, jpegQuality);
    } else {
      if (this._W.optimizePdf) {
        // TRIPLE PASS ARCHITECTURE
        // Pass 1: PDFium save(false) - Dọn rác cấu trúc
        const cleanBytes = this.save(false);
        
        // Pass 2: WinExtract optimizePdf - Cắt Font & Nén ảnh (Ghi nối Incremental)
        const incBytes = this._W.optimizePdf(cleanBytes, maxDpi, jpegQuality);
        
        // Nạp lại vào PDFium
        this._raw.close();
        this._raw.delete();
        this._raw = new this._W.PdfiumEditorDoc(incBytes);
        
        // Pass 3: PDFium save(false) - Ép phẳng file (Flatten XRef)
        const finalBytes = this.save(false);
        
        // Nạp lại bản chính thức siêu nhẹ
        this._raw.close();
        this._raw.delete();
        this._raw = new this._W.PdfiumEditorDoc(finalBytes);
        this._pdfData = finalBytes;
      } else {
        this._raw.optimize(maxDpi, jpegQuality);
      }
    }
  }

  /** Đóng và giải phóng bộ nhớ WASM. */
  close() {
    if (!this._closed) {
      if (this._is_fallback) {
        this._pdfData = null;
        this._W = null;
      } else if (this._raw) {
        this._raw.close();
        this._raw.delete();
        this._raw = null;
      }
      this._closed = true;
    }
  }

  [Symbol.dispose]() { this.close(); }
}

/**
 * Shortcut để mở một tài liệu PDF trong editor.
 * @param {Uint8Array|ArrayBuffer} pdfData
 * @param {string} [wasmPath='']
 * @returns {Promise<PdfiumEditorDoc>}
 */
export async function open_editor(pdfData, wasmPath = '') {
  return PdfiumEditorDoc.create(pdfData, wasmPath);
}

// ─── winnerz namespace — default export ────────────────────────────────────────

const winnerz = {
  open,
  Document: (pdfData, wasmPath = '') => Document.create(pdfData, wasmPath),
  extract_page,
  open_editor,
  PdfiumEditorDoc,
  measure_text_width,
  load_module: load_winnerz_module,
  Page,
};

export default winnerz;
