import json
import importlib
import importlib.machinery
import io
import math
import os
import shutil
import sys
import threading
import time
from pathlib import Path
import contextlib
import logging

logger = logging.getLogger("winnerz")
if not logger.handlers:
    handler = logging.StreamHandler()
    formatter = logging.Formatter("%(levelname)s - %(name)s - %(message)s")
    handler.setFormatter(formatter)
    logger.addHandler(handler)
    logger.setLevel(logging.WARNING)


@contextlib.contextmanager
def _silence_c_stderr():
    sys.stderr.flush()
    try:
        old_stderr_fd = os.dup(2)
        devnull_fd = os.open(os.devnull, os.O_WRONLY)
        os.dup2(devnull_fd, 2)
    except Exception:
        yield
        return
    try:
        yield
    finally:
        try:
            sys.stderr.flush()
            os.dup2(old_stderr_fd, 2)
            os.close(old_stderr_fd)
            os.close(devnull_fd)
        except Exception:
            pass


_DLL_DIR_HANDLES = []
_DLL_DIRS_READY = False
_CORE_IMPORT_RETRIES = 3
_CORE_MIN_VALID_BYTES = 64 * 1024
_CORE_MODULE = None
_CORE_MODULE_LOCK = threading.Lock()

_DOC_CACHE_LOCK = threading.Lock()
_DOC_CACHES = {}  # {path: (size, mtime_ns, doc, last_access_time)}
_MAX_CACHE_ENTRIES = 10

_PREVIEW_DOC_CACHE_LOCK = threading.Lock()
_PREVIEW_DOC_CACHE_PATH = None
_PREVIEW_DOC_CACHE_SIZE = 0
_PREVIEW_DOC_CACHE_MTIME_NS = 0
_PREVIEW_DOC_CACHE_DOC = None

_PREVIEW_BACKEND = os.environ.get("WINNERZ_PREVIEW_BACKEND", "auto").strip().lower()


def _read_file_signature(path):
    try:
        st = os.stat(path)
    except OSError:
        return 0, 0

    mtime_ns = getattr(st, "st_mtime_ns", None)
    if mtime_ns is None:
        mtime_ns = int(float(st.st_mtime) * 1_000_000_000)
    return int(st.st_size), int(mtime_ns)


def _ensure_windows_dll_dirs():
    global _DLL_DIRS_READY
    if os.name != "nt":
        return
    if not hasattr(os, "add_dll_directory"):
        return
    if _DLL_DIRS_READY:
        return

    pkg_dir = Path(__file__).resolve().parent
    candidates = [
        pkg_dir,
    ]

    for p in candidates:
        if p.exists():
            _DLL_DIR_HANDLES.append(os.add_dll_directory(str(p)))

    _DLL_DIRS_READY = True


def _dependency_error_message(exc):
    text = str(exc)
    if "GLIBCXX_" in text or "GLIBC_" in text:
        return (
            "Binary ABI mismatch while importing winnerz_core: {}. "
            "Rebuild winnerz_core in the SAME Linux runtime image/container where app-hf runs "
            "(same glibc + libstdc++), then replace winnerz/winnerz_core*.so. "
        ).format(text)
    return None


def _iter_core_binary_candidates():
    pkg_dir = Path(__file__).resolve().parent
    seen = set()

    for suffix in importlib.machinery.EXTENSION_SUFFIXES:
        candidate = (pkg_dir / ("winnerz_core" + suffix)).resolve()
        key = str(candidate)
        if key in seen:
            continue
        seen.add(key)
        yield candidate

    for pattern in ("winnerz_core*.so", "winnerz_core*.pyd"):
        for candidate in pkg_dir.glob(pattern):
            candidate = candidate.resolve()
            key = str(candidate)
            if key in seen:
                continue
            seen.add(key)
            yield candidate


def _core_binary_size(path):
    try:
        return path.stat().st_size
    except OSError:
        return None


def _is_valid_core_binary(path):
    size = _core_binary_size(path)
    return size is not None and size >= _CORE_MIN_VALID_BYTES


def _try_repair_truncated_core_binary():
    existing = [p for p in _iter_core_binary_candidates() if p.exists()]
    if not existing:
        return False

    valid = [p for p in existing if _is_valid_core_binary(p)]
    truncated = [p for p in existing if not _is_valid_core_binary(p)]

    if not valid or not truncated:
        return False

    valid.sort(key=lambda p: _core_binary_size(p) or 0, reverse=True)
    source = valid[0]
    repaired = False

    for target in truncated:
        if target == source:
            continue

        tmp_target = target.with_name(target.name + ".tmp-repair")
        try:
            shutil.copy2(source, tmp_target)
            os.replace(tmp_target, target)
            repaired = True
        except OSError:
            pass
        finally:
            try:
                if tmp_target.exists():
                    tmp_target.unlink()
            except OSError:
                pass

    return repaired


def _core_binary_diagnostics():
    parts = []
    for p in _iter_core_binary_candidates():
        if not p.exists():
            continue
        size = _core_binary_size(p)
        if size is None:
            parts.append("{}:unreadable".format(p))
        else:
            parts.append("{}:{}B".format(p, size))

    if not parts:
        return "no winnerz_core binary found in package directory"
    return ", ".join(parts)


def _load_core():
    global _CORE_MODULE

    if _CORE_MODULE is not None:
        return _CORE_MODULE

    with _CORE_MODULE_LOCK:
        if _CORE_MODULE is not None:
            return _CORE_MODULE

        _ensure_windows_dll_dirs()
        last_exc = None

        for attempt in range(_CORE_IMPORT_RETRIES):
            try:
                _CORE_MODULE = importlib.import_module("winnerz.winnerz_core")
                return _CORE_MODULE
            except ModuleNotFoundError as exc:
                if exc.name == "winnerz.winnerz_core":
                    raise RuntimeError(
                        "winnerz_core module is not built yet. Build with WINNERZ_BUILD_PYTHON_WRAPPER=ON."
                    ) from exc
                raise RuntimeError(
                    "Failed to import winnerz_core: {}".format(exc)
                ) from exc
            except ImportError as exc:
                dep_msg = _dependency_error_message(exc)
                if dep_msg:
                    raise RuntimeError(dep_msg) from exc

                text = str(exc)
                if "file too short" in text:
                    last_exc = exc
                    repaired = _try_repair_truncated_core_binary()
                    _CORE_MODULE = None
                    sys.modules.pop("winnerz.winnerz_core", None)
                    importlib.invalidate_caches()

                    if repaired or attempt + 1 < _CORE_IMPORT_RETRIES:
                        time.sleep(0.2 * (attempt + 1))
                        continue

                    raise RuntimeError(
                        "winnerz_core binary appears truncated ('file too short'). "
                        "Detected binaries: {}. Rebuild winnerz_core and deploy by atomic replace.".format(
                            _core_binary_diagnostics()
                        )
                    ) from exc

                raise RuntimeError(
                    "Failed to import winnerz_core: {}".format(exc)
                ) from exc
            except Exception as exc:
                raise RuntimeError(
                    "Failed to import winnerz_core: {}".format(exc)
                ) from exc

        if last_exc is not None:
            raise RuntimeError(
                "Failed to import winnerz_core after retries: {}. Detected binaries: {}".format(
                    last_exc, _core_binary_diagnostics()
                )
            ) from last_exc

        raise RuntimeError("Failed to import winnerz_core after retries.")


def _call_text_json_compat(func, page_index, sort):
    try:
        return func(page_index, bool(sort))
    except TypeError as exc:
        # Backward compatibility: older winnerz_core builds only expose
        # (page_index) without the 'sort' argument.
        if "incompatible function arguments" not in str(exc):
            raise
        return func(page_index)


_PARAGRAPH_LINE_GAP_TOLERANCE = 5.0


def _median(values):
    ordered = sorted(values)
    if not ordered:
        return 0.0
    mid = len(ordered) // 2
    if len(ordered) % 2:
        return float(ordered[mid])
    return (float(ordered[mid - 1]) + float(ordered[mid])) / 2.0


def _lines_share_horizontal_flow(first, second):
    """Return whether two nearby lines occupy the same inline text column."""
    first_start = first["inline_start"]
    first_end = first["inline_end"]
    second_start = second["inline_start"]
    second_end = second["inline_end"]
    first_width = max(0.0, first_end - first_start)
    second_width = max(0.0, second_end - second_start)
    overlap = max(0.0, min(first_end, second_end) - max(first_start, second_start))
    shorter_width = min(first_width, second_width)
    overlap_ratio = overlap / shorter_width if shorter_width > 0.0 else 0.0
    alignment_tolerance = max(2.0, min(4.0, 0.35 * min(first["line_height"], second["line_height"])))
    aligned_edges = (
        abs(first_start - second_start) <= alignment_tolerance or
        abs(first_end - second_end) <= alignment_tolerance or
        abs((first_start + first_end) - (second_start + second_end)) * 0.5 <= alignment_tolerance
    )
    return overlap_ratio >= 0.2 or aligned_edges


def _span_text(span):
    if "text" in span:
        return str(span.get("text", ""))
    parts = []
    for char in span.get("chars", []):
        value = char.get("c", "")
        if isinstance(value, int):
            try:
                value = chr(value)
            except (ValueError, OverflowError):
                value = "\uFFFD"
        parts.append(str(value))
    return "".join(parts)


def _paragraphs_from_page_dict(page_dict):
    """Infer multi-line paragraphs using a page-coordinate line-gap tolerance."""
    block_groups = []

    for block_no, block in enumerate(page_dict.get("blocks", [])):
        if block.get("type", 0) != 0:
            continue

        direction_groups = []
        for line_no, line in enumerate(block.get("lines", [])):
            spans = line.get("spans", [])
            line_text = "".join(_span_text(span) for span in spans)
            if not line_text.strip():
                continue

            bbox = line.get("bbox", (0.0, 0.0, 0.0, 0.0))
            if len(bbox) != 4:
                continue
            x0, y0, x1, y1 = (float(value) for value in bbox)

            direction = line.get("dir", (1.0, 0.0))
            dx = float(direction[0]) if len(direction) >= 2 else 1.0
            dy = float(direction[1]) if len(direction) >= 2 else 0.0
            direction_length = math.hypot(dx, dy)
            if direction_length == 0.0:
                dx, dy = 1.0, 0.0
            else:
                dx /= direction_length
                dy /= direction_length
            if dx < 0.0 or (dx == 0.0 and dy < 0.0):
                dx, dy = -dx, -dy

            nx, ny = -dy, dx
            corners = ((x0, y0), (x0, y1), (x1, y0), (x1, y1))
            inline_projections = [x * dx + y * dy for x, y in corners]
            normal_projections = [x * nx + y * ny for x, y in corners]
            origin_projections = []
            baseline_origin = None
            for span in spans:
                origin = span.get("origin")
                if origin is not None and len(origin) >= 2:
                    origin_projections.append(float(origin[0]) * nx + float(origin[1]) * ny)
                    if baseline_origin is None:
                        baseline_origin = [float(origin[0]), float(origin[1])]
            if origin_projections:
                baseline = _median(origin_projections)
            else:
                baseline = ((x0 + x1) * 0.5) * nx + ((y0 + y1) * 0.5) * ny
                baseline_origin = [x0, y1]

            record = {
                "text": line_text.rstrip("\r\n"),
                "bbox": [x0, y0, x1, y1],
                "baseline": baseline,
                "inline_start": min(inline_projections),
                "inline_end": max(inline_projections),
                "line_height": max(normal_projections) - min(normal_projections),
                "dir": (dx, dy),
                "wmode": int(line.get("wmode", 0)),
                "block_no": block_no,
                "line_no": line_no,
                "baseline_origin": baseline_origin,
                "runs": spans,
            }

            group = next((g for g in direction_groups
                          if g["wmode"] == record["wmode"] and
                          g["dir"][0] * dx + g["dir"][1] * dy >= 0.995), None)
            if group is None:
                group = {"dir": (dx, dy), "wmode": record["wmode"], "lines": []}
                direction_groups.append(group)
            group["lines"].append(record)

        for group in direction_groups:
            group["lines"].sort(key=lambda item: (item["baseline"], item["bbox"][0], item["line_no"]))
            flow_tracks = []
            for line in group["lines"]:
                best_track = None
                best_baseline = float("-inf")
                for track in flow_tracks:
                    previous = track["lines"][-1]
                    if (previous["baseline"] < line["baseline"] and
                            previous["baseline"] > best_baseline and
                            _lines_share_horizontal_flow(previous, line)):
                        best_track = track
                        best_baseline = previous["baseline"]
                if best_track is None:
                    flow_tracks.append({"lines": [line]})
                else:
                    best_track["lines"].append(line)

            for track in flow_tracks:
                track_lines = track["lines"]
                gaps = []
                for index in range(1, len(track_lines)):
                    gap = track_lines[index]["baseline"] - track_lines[index - 1]["baseline"]
                    gaps.append({"gap": gap} if gap > 0.0 else None)
                block_groups.append({"lines": track_lines, "gaps": gaps, "block_no": block_no})

    paragraphs = []
    for group in block_groups:
        lines = group["lines"]
        gaps = group["gaps"]
        local_gaps = [item["gap"] for item in gaps if item is not None]
        if not local_gaps:
            continue
        center = _median(local_gaps)

        run = [lines[0]]

        def emit_run(run_lines, run_gaps):
            if len(run_lines) < 2:
                return
            bbox = [
                min(item["bbox"][0] for item in run_lines),
                min(item["bbox"][1] for item in run_lines),
                max(item["bbox"][2] for item in run_lines),
                max(item["bbox"][3] for item in run_lines),
            ]
            deviations = [abs(value - center) for value in run_gaps]
            regularity = 1.0 - (_median(deviations) / max(_PARAGRAPH_LINE_GAP_TOLERANCE, 0.001)) if deviations else 0.0
            geometry_confidence = max(0.0, min(1.0, regularity))
            paragraphs.append({
                "text": "\n".join(item["text"] for item in run_lines),
                "bbox": bbox,
                "block_no": group["block_no"],
                "classification": "paragraph_candidate",
                "confidence": round(0.45 + 0.35 * geometry_confidence, 3),
                "lines": [{
                    "text": item["text"],
                    "bbox": item["bbox"],
                    "baseline": item["baseline"],
                    "baseline_origin": item["baseline_origin"],
                    "direction": item["dir"],
                    "wmode": item["wmode"],
                    "block_no": item["block_no"],
                    "line_no": item["line_no"],
                    "runs": item["runs"],
                } for item in run_lines],
                "line_gaps": run_gaps,
            })

        run_gaps = []
        for index, gap_info in enumerate(gaps):
            previous_line = lines[index]
            next_line = lines[index + 1]
            if (gap_info is not None and
                    _lines_share_horizontal_flow(previous_line, next_line) and
                    abs(gap_info["gap"] - center) <= _PARAGRAPH_LINE_GAP_TOLERANCE):
                run.append(next_line)
                run_gaps.append(gap_info["gap"])
            else:
                emit_run(run, run_gaps)
                run = [next_line]
                run_gaps = []
        emit_run(run, run_gaps)

    paragraphs.sort(key=lambda item: (item["bbox"][1], item["bbox"][0]))
    return paragraphs


def _chars_with_trace_indices(chars):
    if not isinstance(chars, (list, tuple)):
        return chars
    out = []
    for raw_char in chars:
        if not isinstance(raw_char, dict):
            out.append(raw_char)
            continue
        char = dict(raw_char)
        trace_index = char.get("text_trace_index")
        char["text_trace_index"] = trace_index if isinstance(trace_index, int) and trace_index >= 0 else None
        out.append(char)
    return out


def _page_layout_from_dict(page_dict, page_index, tagged_structure=None, text_trace=None):
    page_bbox = [0.0, 0.0, float(page_dict.get("width", 0.0)), float(page_dict.get("height", 0.0))]
    page_width = max(1.0, page_bbox[2] - page_bbox[0])
    raw_lines = []
    font_sizes = []
    blocks = []
    for block_no, block in enumerate(page_dict.get("blocks", [])):
        if block.get("type", 0) != 0:
            continue
        blocks.append((block_no, block))
        for line_no, line in enumerate(block.get("lines", [])):
            if len(line.get("bbox", ())) != 4:
                continue
            spans = line.get("spans", [])
            text = "".join(_span_text(span) for span in spans).rstrip("\r\n")
            if not text.strip():
                continue
            bbox = [float(v) for v in line["bbox"]]
            origins = [span.get("origin") for span in spans if span.get("origin") is not None]
            baseline = [float(v) for v in origins[0][:2]] if origins else [bbox[0], bbox[3]]
            for span in spans:
                try:
                    size = float(span.get("size", 0.0))
                except (TypeError, ValueError):
                    size = 0.0
                if size > 0.0:
                    font_sizes.append(size)
            raw_lines.append({
                "text": text, "bbox": bbox, "block_no": block_no, "line_no": line_no,
                "baseline": baseline, "direction": list(line.get("dir", (1.0, 0.0))),
                "wmode": int(line.get("wmode", 0)), "runs": spans,
            })

    typical_font = _median(font_sizes) if font_sizes else 10.0
    span_width_threshold = page_width * 0.70
    x_tolerance = max(8.0, min(36.0, typical_font * 2.75))

    # Seed columns from repeated line starts. Short page-number fragments are
    # excluded so a right-aligned page number does not become another column.
    anchor_clusters = []
    for line in sorted(raw_lines, key=lambda item: item["bbox"][0]):
        width = line["bbox"][2] - line["bbox"][0]
        if width < typical_font * 2.0 or width >= span_width_threshold:
            continue
        x0 = line["bbox"][0]
        cluster = min(anchor_clusters, key=lambda c: abs(c["anchor"] - x0), default=None)
        if cluster is None or abs(cluster["anchor"] - x0) > x_tolerance:
            anchor_clusters.append({"anchor": x0, "lines": [line]})
        else:
            cluster["lines"].append(line)
            cluster["anchor"] = _median([member["bbox"][0] for member in cluster["lines"]])

    significant = [cluster for cluster in anchor_clusters if len(cluster["lines"]) >= max(3, int(math.ceil(len(raw_lines) * 0.08)))]
    column_structure_known = bool(significant)
    if not significant:
        fallback = [line for line in raw_lines if line["bbox"][2] - line["bbox"][0] < span_width_threshold]
        significant = [{"anchor": _median([line["bbox"][0] for line in fallback]), "lines": fallback}] if fallback else []
    significant.sort(key=lambda c: c["anchor"])

    columns = []
    for cluster in significant:
        seed_lines = cluster["lines"]
        columns.append({
            "anchor": cluster["anchor"],
            "base_bbox": [
                min(line["bbox"][0] for line in seed_lines),
                min(line["bbox"][1] for line in seed_lines),
                max(line["bbox"][2] for line in seed_lines),
                max(line["bbox"][3] for line in seed_lines),
            ],
            "bbox": [
                min(line["bbox"][0] for line in seed_lines),
                min(line["bbox"][1] for line in seed_lines),
                max(line["bbox"][2] for line in seed_lines),
                max(line["bbox"][3] for line in seed_lines),
            ],
            "candidates": [], "scores": [],
        })
    if not columns:
        columns.append({"anchor": 0.0, "base_bbox": page_bbox[:], "bbox": page_bbox[:], "candidates": [], "scores": []})

    paragraphs = _paragraphs_from_page_dict(page_dict)
    candidates = []
    covered = set()
    for paragraph in paragraphs:
        for line in paragraph["lines"]:
            covered.add((line["block_no"], line["line_no"]))
        candidates.append({
            "text": paragraph["text"], "bbox": paragraph["bbox"],
            "block_no": paragraph["block_no"], "classification": "paragraph_candidate",
            "confidence": paragraph["confidence"], "line_gaps": paragraph["line_gaps"],
            "lines": paragraph["lines"],
        })
    for line in raw_lines:
        if (line["block_no"], line["line_no"]) in covered:
            continue
        candidates.append({
            "text": line["text"], "bbox": line["bbox"], "block_no": line["block_no"],
            "classification": "unknown", "confidence": 0.0, "line_gaps": [], "lines": [line],
        })

    spanning = []
    for candidate in sorted(candidates, key=lambda item: (item["bbox"][1], item["bbox"][0])):
        bbox = [float(v) for v in candidate["bbox"]]
        width = max(0.0, bbox[2] - bbox[0])
        if len(columns) > 1 and width >= span_width_threshold:
            spanning.append(candidate)
            continue
        center = (bbox[0] + bbox[2]) * 0.5
        best_index = 0
        best_score = float("-inf")
        for index, column in enumerate(columns):
            cb = column["base_bbox"]
            overlap = max(0.0, min(bbox[2], cb[2]) - max(bbox[0], cb[0]))
            shorter = min(width, max(0.0, cb[2] - cb[0]))
            overlap_ratio = overlap / shorter if shorter > 0 else 0.0
            col_center = (cb[0] + cb[2]) * 0.5
            score = 2.0 * overlap_ratio - abs(center - col_center) / page_width
            if score > best_score:
                best_index, best_score = index, score
        column = columns[best_index]
        column["candidates"].append(candidate)
        column["scores"].append(max(0.2, min(0.8, 0.35 + best_score * 0.25)))
        column["bbox"] = [
            min(column["bbox"][0], bbox[0]), min(column["bbox"][1], bbox[1]),
            max(column["bbox"][2], bbox[2]), max(column["bbox"][3], bbox[3]),
        ]

    tag_available = tagged_structure is True
    tag_unknown = tagged_structure is None
    source = "tagged_structure_unmapped" if tag_available else ("unknown" if tag_unknown else "geometric_inference")
    layout_unknown = not column_structure_known
    reading_confidence = 0.0 if (tag_available or tag_unknown or layout_unknown) else (0.35 if len(columns) < 2 else 0.55)

    def layout_lines_for(candidate, parent_id):
        out = []
        for line_order, line in enumerate(candidate["lines"]):
            line_id = "{}-l-{}".format(parent_id, line_order)
            runs = []
            for run_order, run in enumerate(line.get("runs", [])):
                run_bbox = run.get("bbox", line["bbox"])
                runs.append({
                    "id": "{}-r-{}".format(line_id, run_order), "parent_id": line_id, "order": run_order,
                    "text": _span_text(run), "bbox": [float(v) for v in run_bbox],
                    "font": run.get("font"), "size": run.get("size"), "color": run.get("color"),
                    "flags": run.get("flags"), "chars": _chars_with_trace_indices(run.get("chars")),
                    "role": "unknown" if tag_available else "text_run",
                    "confidence": 0.0 if tag_available or tag_unknown else 1.0,
                })
            out.append({
                "id": line_id, "parent_id": parent_id, "order": line_order,
                "text": line.get("text", ""), "bbox": [float(v) for v in line["bbox"]],
                "baseline": line.get("baseline_origin", line.get("baseline")),
                "direction": list(line.get("direction", line.get("dir", (1.0, 0.0)))),
                "wmode": line.get("wmode", 0), "runs": runs,
                "role": "unknown" if tag_available else "line",
                "confidence": 0.0 if tag_available or tag_unknown else 0.8,
            })
        return out

    out_columns = []
    for column_no, column in enumerate(columns):
        paragraph_nodes = []
        for order, candidate in enumerate(sorted(column["candidates"], key=lambda item: (item["bbox"][1], item["bbox"][0]))):
            paragraph_id = "p-{}".format(order)
            layout_lines = []
            for line_order, line in enumerate(candidate["lines"]):
                line_id = "{}-l-{}".format(paragraph_id, line_order)
                runs_out = []
                for run_order, run in enumerate(line.get("runs", [])):
                    run_bbox = run.get("bbox", line["bbox"])
                    runs_out.append({
                        "id": "{}-r-{}".format(line_id, run_order), "parent_id": line_id, "order": run_order,
                        "text": _span_text(run), "bbox": [float(v) for v in run_bbox],
                        "font": run.get("font"), "size": run.get("size"), "color": run.get("color"),
                        "flags": run.get("flags"), "chars": _chars_with_trace_indices(run.get("chars")),
                        "role": "unknown" if tag_available else "text_run",
                        "confidence": 0.0 if tag_available or tag_unknown else 1.0,
                    })
                layout_lines.append({
                    "id": line_id, "parent_id": paragraph_id, "order": line_order,
                    "text": line.get("text", ""), "bbox": [float(v) for v in line["bbox"]],
                    "baseline": line.get("baseline_origin", line.get("baseline")),
                    "direction": list(line.get("direction", line.get("dir", (1.0, 0.0)))),
                    "wmode": line.get("wmode", 0), "runs": runs_out,
                    "role": "unknown" if tag_available else "line",
                    "confidence": 0.0 if tag_available or tag_unknown else 0.8,
                })
            paragraph_nodes.append({
                "id": paragraph_id, "parent_id": "column-{}".format(column_no), "order": order,
                "text": candidate["text"], "bbox": [float(v) for v in candidate["bbox"]],
                "classification": "unknown" if tag_available else candidate["classification"],
                "line_gaps": candidate["line_gaps"], "lines": layout_lines,
                "confidence": 0.0 if tag_available or tag_unknown else candidate["confidence"],
            })
        out_columns.append({
            "id": "column-{}".format(column_no), "parent_id": "region-0",
            "order": None if (tag_available or tag_unknown or layout_unknown) else column_no,
            "bbox": [float(v) for v in column["bbox"]],
            "classification": "unknown" if (tag_available or tag_unknown or layout_unknown) else "column_candidate",
            "confidence": 0.0 if (tag_available or tag_unknown or layout_unknown) else (_median(column["scores"]) if column["scores"] else 0.35),
            "paragraphs": paragraph_nodes,
        })

    return {
        "layout_version": 1, "page_index": page_index,
        "coordinate_space": "cropped page coordinates, origin at top-left",
        "structure_tree_present": tagged_structure, "structure_source": source,
        "reading_order_confidence": reading_confidence,
        "unknowns": (["tagged structure is present but cannot yet be mapped to glyphs"] if tag_available else
                     ["tagged-structure availability is unknown"] if tag_unknown else
                     ["no repeated line anchors; column structure is unknown"] if layout_unknown else
                     ["paragraphs and columns are geometric candidates, not source semantics"]),
        "regions": [{
            "id": "region-0", "parent_id": None, "order": 0, "bbox": page_bbox,
            "classification": "page", "confidence": 1.0, "columns": out_columns,
            "spanning_blocks": [{
                "id": "spanning-{}".format(index), "parent_id": "region-0", "order": index,
                "bbox": [float(v) for v in item["bbox"]],
                "block_no": item["block_no"], "text": item["text"],
                "line_gaps": item["line_gaps"],
                "lines": layout_lines_for(item, "spanning-{}".format(index)),
                "classification": "unknown", "confidence": 0.0 if tag_available or tag_unknown else 0.35,
            } for index, item in enumerate(spanning)],
        }],
    }

def _render_data_is_placeholder(data):
    return False


def _compute_crop_box_pixels(clip_tuple, page_w, page_h, scale):
    full_w = max(1, int(round(page_w * scale)))
    full_h = max(1, int(round(page_h * scale)))

    if clip_tuple is None:
        return (0, 0, full_w, full_h)

    x0, y0, x1, y1 = [float(v) for v in clip_tuple]

    x0 = max(0.0, min(x0, page_w))
    x1 = max(0.0, min(x1, page_w))
    y0 = max(0.0, min(y0, page_h))
    y1 = max(0.0, min(y1, page_h))

    rx0 = min(x0, x1)
    rx1 = max(x0, x1)
    ry0 = min(y0, y1)
    ry1 = max(y0, y1)

    left = max(0, int(math.floor(rx0 * scale)))
    top = max(0, int(math.floor(ry0 * scale)))
    right = min(full_w, int(math.ceil(rx1 * scale)))
    bottom = min(full_h, int(math.ceil(ry1 * scale)))

    if right <= left:
        right = min(full_w, left + 1)
    if bottom <= top:
        bottom = min(full_h, top + 1)

    return (left, top, right, bottom)


def _open_preview_pdfium_doc(pdf_path):
    raise RuntimeError("pdfium backend unavailable (handled by C++ core)")


def _render_page_with_pdfium(pdf_path, page_index, scale, clip_tuple):
    raise RuntimeError("pdfium backend unavailable (handled by C++ core)")


def _render_page_with_playwright(pdf_path, page_index, scale, clip_tuple, page_rect):
    try:
        from PIL import Image
    except Exception as exc:
        raise RuntimeError("Pillow is required for Playwright preview backend") from exc

    try:
        playwright_sync = importlib.import_module("playwright.sync_api")
        sync_playwright = getattr(playwright_sync, "sync_playwright")
    except Exception as exc:
        raise RuntimeError("Playwright preview backend unavailable") from exc

    page_w = max(1.0, float(page_rect.width))
    page_h = max(1.0, float(page_rect.height))
    full_w = max(1, int(round(page_w * float(scale))))
    full_h = max(1, int(round(page_h * float(scale))))

    pdf_uri = Path(pdf_path).resolve().as_uri() + "#page={}".format(int(page_index) + 1)
    html = """<!DOCTYPE html>
<html>
<head>
<meta charset=\"UTF-8\" />
<style>
html, body {{ margin: 0; padding: 0; width: 100%; height: 100%; overflow: hidden; background: #ffffff; }}
embed {{ width: 100%; height: 100%; border: 0; display: block; }}
</style>
</head>
<body>
<embed src=\"{}\" type=\"application/pdf\" />
</body>
</html>
""".format(
        pdf_uri
    )

    png_bytes = None
    with sync_playwright() as pw:
        browser = pw.chromium.launch(headless=True, args=["--no-sandbox"])
        context = browser.new_context(
            viewport={"width": full_w, "height": full_h}, device_scale_factor=1.0
        )
        page = context.new_page()
        page.set_content(html, wait_until="networkidle")
        png_bytes = page.screenshot(full_page=False, type="png")
        context.close()
        browser.close()

    image = Image.open(io.BytesIO(png_bytes)).convert("RGBA")
    left, top, right, bottom = _compute_crop_box_pixels(
        clip_tuple, page_w, page_h, float(scale)
    )
    image = image.crop((left, top, right, bottom))
    width, height = image.size
    rgba = image.tobytes("raw", "RGBA")
    return {
        "width": int(width),
        "height": int(height),
        "channels": 4,
        "stride": int(width) * 4,
        "samples": rgba,
    }


def _render_page_preview_data(pdf_path, page_index, scale, clip_tuple, page_rect):
    backend = _PREVIEW_BACKEND
    errors = []

    if backend in ("auto", "pdfium"):
        try:
            return _render_page_with_pdfium(pdf_path, page_index, scale, clip_tuple)
        except Exception as exc:
            errors.append("pdfium: {}".format(exc))
            if backend == "pdfium":
                raise

    if backend in ("auto", "playwright"):
        try:
            return _render_page_with_playwright(
                pdf_path, page_index, scale, clip_tuple, page_rect
            )
        except Exception as exc:
            errors.append("playwright: {}".format(exc))
            if backend == "playwright":
                raise

    raise RuntimeError(
        "No preview backend available ({})".format(
            "; ".join(errors) if errors else backend
        )
    )


class Rect:
    def __init__(self, x0, y0, x1, y1):
        self.x0 = float(x0)
        self.y0 = float(y0)
        self.x1 = float(x1)
        self.y1 = float(y1)

    def as_tuple(self):
        return (self.x0, self.y0, self.x1, self.y1)

    @property
    def width(self):
        return self.x1 - self.x0

    @property
    def height(self):
        return self.y1 - self.y0

    @property
    def is_empty(self):
        return self.width <= 0 or self.height <= 0

    def __and__(self, other):
        return Rect(
            max(self.x0, other.x0),
            max(self.y0, other.y0),
            min(self.x1, other.x1),
            min(self.y1, other.y1),
        )


class Matrix:
    def __init__(self, sx=1.0, sy=1.0):
        self.sx = float(sx)
        self.sy = float(sy)


class Pixmap:
    def __init__(self, width, height, channels, stride, samples):
        self.width = int(width)
        self.height = int(height)
        self.n = int(channels)
        self.stride = int(stride)
        self.samples = bytes(samples)

    def pixel(self, x, y):
        xi = int(x)
        yi = int(y)
        if xi < 0 or yi < 0 or xi >= self.width or yi >= self.height:
            raise IndexError("pixel out of range")
        off = yi * self.stride + xi * self.n
        return tuple(self.samples[off : off + self.n])

    def tobytes(self, fmt="raw"):
        f = fmt.lower()
        if f in ("raw", "rgba"):
            return self.samples

        try:
            image_module = importlib.import_module("PIL.Image")
        except Exception as exc:
            raise RuntimeError("Pillow is required for encoded output formats") from exc

        img = image_module.frombytes("RGBA", (self.width, self.height), self.samples)
        out = io.BytesIO()
        if f in ("jpg", "jpeg"):
            img.convert("RGB").save(out, format="JPEG")
        elif f == "png":
            img.save(out, format="PNG")
        else:
            raise ValueError("Unsupported pixmap format: {}".format(fmt))
        return out.getvalue()


class Page:
    def __init__(self, doc, index):
        self.doc = doc
        self.index = int(index)
        self._rect_cache = None

    @property
    def parent(self):
        return self.doc

    @property
    def number(self):
        return self.index

    def get_text(self, mode="dict", sort=False):
        mode = mode.lower()

        if mode == "dict":
            return _call_text_json_compat(self.doc._core_doc.get_dict, self.index, sort)
        if mode == "rawdict":
            return _call_text_json_compat(
                self.doc._core_doc.get_rawdict, self.index, sort
            )
        if mode == "json":
            if hasattr(self.doc._core_doc, "get_json"):
                return self.doc._core_doc.get_json(self.index, False, sort)
            import json

            return json.dumps(self.get_text("dict", sort=sort))
        if mode == "rawjson":
            if hasattr(self.doc._core_doc, "get_json"):
                return self.doc._core_doc.get_json(self.index, True, sort)
            import json

            return json.dumps(self.get_text("rawdict", sort=sort))
        if mode == "blocks":
            return _call_text_json_compat(
                self.doc._core_doc.get_blocks, self.index, sort
            )
        if mode in ("paragraph", "paragraphs"):
            return _paragraphs_from_page_dict(self.get_text("dict", sort=sort))
        if mode == "text":
            if hasattr(self.doc._core_doc, "get_text_plain"):
                return _call_text_json_compat(
                    self.doc._core_doc.get_text_plain, self.index, sort
                )
            blocks = _call_text_json_compat(
                self.doc._core_doc.get_blocks, self.index, sort
            )
            return "".join(block.get("text", "") for block in blocks)
        raise ValueError("Unsupported text mode: {}".format(mode))

    def get_text_trace(self):
        """Return per-glyph placements, trace indices, and estimated/exact ink bounds."""
        if not hasattr(self.doc._core_doc, "get_text_trace"):
            raise NotImplementedError("get_text_trace is not supported by the core")
        return self.doc._core_doc.get_text_trace(self.index)

    def get_page_scene(self, appearance_mode="normal"):
        """Return ordered page items using normal, rollover, or down annotation appearances."""
        if not hasattr(self.doc._core_doc, "get_page_scene"):
            raise NotImplementedError("get_page_scene is not supported by the core")
        return self.doc._core_doc.get_page_scene(self.index, appearance_mode)

    def get_page_layout(self):
        """Return layout hierarchy; each source character links by text_trace_index."""
        tagged_structure = None
        if hasattr(self.doc._core_doc, "has_structure_tree"):
            tagged_structure = bool(self.doc._core_doc.has_structure_tree())
        return _page_layout_from_dict(
            self.get_text("rawdict"), self.index, tagged_structure
        )

    def get_page_geometry(self):
        """Return PDF page boxes, rotation, UserUnit, and coordinate transforms."""
        if not hasattr(self.doc._core_doc, "get_page_geometry"):
            raise NotImplementedError("get_page_geometry is not supported by the core")
        return self.doc._core_doc.get_page_geometry(self.index)

    def get_drawings(self):
        raw = self.doc._core_doc.get_drawings(self.index)
        mapped = []
        for d in raw:
            item = dict(d)
            rect_data = d.get("scissor_clip")
            if rect_data and len(rect_data) == 4:
                item["rect"] = Rect(*rect_data)

            fill = d.get("fill_color", {}).get("components", [])
            if fill:
                item["fill"] = tuple(fill)

            stroke = d.get("stroke_color", {}).get("components", [])
            if stroke:
                item["stroke"] = tuple(stroke)

            mapped.append(item)
        return mapped

    def get_images(self):
        """
        Extract image XObjects from the page.
        Returns a list of dicts: {"id", "width", "height", "bpc", "colorspace", "filter", "stream"}
        """
        if hasattr(self.doc._core_doc, "get_images"):
            return self.doc._core_doc.get_images(self.index)
        raise NotImplementedError("get_images is not supported by the core")

    @property
    def rect(self):
        if self._rect_cache is None:
            x0, y0, x1, y1 = self.doc._core_doc.page_rect(self.index)
            self._rect_cache = Rect(x0, y0, x1, y1)
        return self._rect_cache

    def get_pixmap(self, matrix=None, clip=None, **kwargs):
        if matrix is None:
            scale = 1.0
        elif isinstance(matrix, Matrix):
            scale = max(matrix.sx, matrix.sy)
        else:
            sx = getattr(matrix, "sx", getattr(matrix, "a", getattr(matrix, "x", 1.0)))
            sy = getattr(matrix, "sy", getattr(matrix, "d", getattr(matrix, "y", sx)))
            scale = max(float(sx), float(sy))

        clip_tuple = None
        if clip is not None:
            if isinstance(clip, Rect):
                clip_tuple = clip.as_tuple()
            else:
                clip_tuple = (
                    float(clip[0]),
                    float(clip[1]),
                    float(clip[2]),
                    float(clip[3]),
                )

        data = None
        try:
            core_data = self.doc._core_doc.render_page(
                self.index, float(scale), clip_tuple
            )
            if not _render_data_is_placeholder(core_data):
                data = core_data
        except Exception as e:
            logger.debug("C++ PDFium render_page_to_bytes failed: %s", e)
            data = None

        if data is None:
            data = _render_page_preview_data(
                self.doc.path, self.index, float(scale), clip_tuple, self.rect
            )

        return Pixmap(
            data["width"],
            data["height"],
            data["channels"],
            data["stride"],
            data["samples"],
        )

    def redact_text(self, rects, output_path, min_overlap_ratio=0.0):
        serializable_rects = []
        for r in rects:
            if isinstance(r, Rect):
                serializable_rects.append(list(r.as_tuple()))
            else:
                serializable_rects.append(
                    [float(r[0]), float(r[1]), float(r[2]), float(r[3])]
                )

        return self.doc._core_doc.redact_rects(
            output_path,
            self.index,
            serializable_rects,
            float(min_overlap_ratio),
        )

    def clean_contents(self):
        pdfium_doc = self.doc._get_pdfium_edit_doc()
        pdfium_doc.clean_contents(self.index)

    def insert_image(self, rect, stream=None):
        pdfium_doc = self.doc._get_pdfium_edit_doc()
        if stream:
            import io
            from PIL import Image

            img = Image.open(io.BytesIO(stream)).convert("RGBA")
            width, height = img.size
            rgba = img.tobytes("raw", "RGBA")
        else:
            raise ValueError("stream is required")

        if hasattr(rect, "as_tuple"):
            x0, y0, x1, y1 = rect.as_tuple()
        else:
            x0, y0, x1, y1 = rect[0], rect[1], rect[2], rect[3]

        pdfium_doc.insert_image_rgba(self.index, width, height, rgba, [x0, y0, x1, y1])

    def show_pdf_page(
        self, rect, doc_src, page_idx, overlay=True, keep_proportion=True
    ):
        pdfium_doc = self.doc._get_pdfium_edit_doc()
        src_pdfium_doc = doc_src._get_pdfium_edit_doc()

        if hasattr(rect, "as_tuple"):
            x0, y0, x1, y1 = rect.as_tuple()
        else:
            x0, y0, x1, y1 = rect[0], rect[1], rect[2], rect[3]

        pdfium_doc.show_pdf_page(
            self.index, src_pdfium_doc, page_idx, [x0, y0, x1, y1], keep_proportion
        )


class Document:
    """Represents a PDF document."""

    def __init__(self, path_or_bytes):
        winnerz_core = _load_core()

        if isinstance(path_or_bytes, bytes):
            self.path = "<memory>"
            self._temp_decrypted_path = None
            try:
                self._core_doc = winnerz_core.Document(path_or_bytes)
                if getattr(self._core_doc, "is_encrypted", lambda: False)():
                    raise RuntimeError("File is encrypted, falling back to PDFium")
            except Exception:
                path_or_bytes = self._rebuild_with_pdfium_bytes(path_or_bytes)
                self._core_doc = winnerz_core.Document(path_or_bytes)

            if hasattr(winnerz_core, "PdfiumEditorDoc"):
                self._pdfium_doc = winnerz_core.PdfiumEditorDoc(path_or_bytes)
            else:
                self._pdfium_doc = None
        else:
            self.original_path = path_or_bytes
            self.path = path_or_bytes
            self._temp_decrypted_path = None
            try:
                self._core_doc = winnerz_core.Document(self.path)
                if getattr(self._core_doc, "is_encrypted", lambda: False)():
                    raise RuntimeError("File is encrypted, falling back to PDFium")
            except Exception as e:
                self._rebuild_with_pdfium(self.path)
                self._core_doc = winnerz_core.Document(self.path)

            if hasattr(winnerz_core, "PdfiumEditorDoc"):
                self._pdfium_doc = winnerz_core.PdfiumEditorDoc(self.path)
            else:
                self._pdfium_doc = None

        self._page_count = int(self._core_doc.page_count())
        self._pages = [None] * self._page_count

    def _rebuild_with_pdfium(self, path):
        import uuid

        winnerz_core = _load_core()

        temp_dir = Path("temp_uploads").resolve()
        temp_dir.mkdir(exist_ok=True)
        self._temp_decrypted_path = str(temp_dir / f"decrypted_{uuid.uuid4().hex}.pdf")

        import builtins

        f = builtins.open(path, "rb")
        if hasattr(winnerz_core, "PdfiumEditorDoc"):
            src_doc = winnerz_core.PdfiumEditorDoc(f.read())
            dst_doc = winnerz_core.PdfiumEditorDoc()
            dst_doc.import_pages(src_doc, "")
            dst_doc.save_to_file(self._temp_decrypted_path)
        else:
            raise RuntimeError("Cannot decrypt: PdfiumEditorDoc not available")
        f.close()
        self.path = self._temp_decrypted_path

    def _rebuild_with_pdfium_bytes(self, raw_bytes):
        winnerz_core = _load_core()
        if hasattr(winnerz_core, "PdfiumEditorDoc"):
            src_doc = winnerz_core.PdfiumEditorDoc(raw_bytes)
            dst_doc = winnerz_core.PdfiumEditorDoc()
            dst_doc.import_pages(src_doc, "")
            return dst_doc.save()
        else:
            raise RuntimeError("Cannot decrypt bytes: PdfiumEditorDoc not available")

    def __getitem__(self, index):
        if index < 0 or index >= self._page_count:
            raise IndexError("Page index out of range")
        if self._pages[index] is None:
            self._pages[index] = Page(self, index)
        return self._pages[index]

    def __len__(self):
        return self._page_count

    def redact_rects(self, output_path, page_index, rects):
        return self._core_doc.redact_rects(output_path, page_index, rects, 0.0)

    def redact_pages_bytes(self, page_rects_map):
        return self._core_doc.redact_pages_bytes(page_rects_map, 0.0)

    def redact_pages(self, output_path, page_rects_map):
        return self._core_doc.redact_pages(output_path, page_rects_map, 0.0)

    def clear_page_cache(self):
        return self._core_doc.clear_page_cache()

    def get_all_text(self):
        """
        Extract text from all pages concurrently using C++ threads.
        This bypasses the Python GIL and scales with the number of CPU cores.
        """
        return self._core_doc.get_all_text()

    def get_all_dicts_json(self, include_chars=False, sort=False):
        """
        Extract detailed dict structure (like get_text('dict')) from ALL pages
        concurrently using C++ threads, returning a single JSON string.
        This bypasses the Python GIL and is much faster than looping in Python.
        """
        if hasattr(self._core_doc, "get_all_dicts_json"):
            return self._core_doc.get_all_dicts_json(include_chars, sort)
        raise NotImplementedError("get_all_dicts_json is not supported by the core")

    def insert_text_json(self, json_str, fonts_dir="", progress_cb=None):
        """
        Insert text into multiple pages concurrently using C++.
        Input format: JSON string mapping page_index (int) -> list of tasks.
        Example:
            {
                "0": [
                    {"text": "Hello", "rect": [10, 10, 100, 30], "size": 12, "color": [255, 0, 0], "font_family": "TimesNewRoman-Bold"}
                ]
            }
        """
        if hasattr(self._core_doc, "insert_text_to_pages_json"):
            return self._core_doc.insert_text_to_pages_json(json_str, fonts_dir)
        if hasattr(self._core_doc, "insert_text_to_pages"):
            import json

            tasks_dict = json.loads(json_str)
            return self._core_doc.insert_text_to_pages(tasks_dict, fonts_dir)
        raise NotImplementedError("insert_text_json is not supported by the core")

    def insert_text_fit_spacing_json(self, json_str, fonts_dir="", progress_cb=None):
        """
        Insert text into multiple pages concurrently using C++.
        If text width exceeds bounds, it compresses letter spacing instead of shrinking font size.
        Input format: JSON string mapping page_index (int) -> list of tasks.
        """
        if hasattr(self._core_doc, "insert_text_to_pages_fit_spacing_json"):
            return self._core_doc.insert_text_to_pages_fit_spacing_json(
                json_str, fonts_dir
            )
        raise NotImplementedError(
            "insert_text_to_pages_fit_spacing_json is not supported by the core"
        )

    def insert_rects_json(self, json_str):
        """
        Insert colored rectangles into multiple pages concurrently using C++.
        Input format: JSON string mapping page_index (int) -> list of tasks.
        Example:
            {
                "0": [
                    {"rect": [10, 10, 100, 30], "color": [255, 0, 0]}
                ]
            }
        Note: It is recommended to pad the bounding boxes by 2-3 points (e.g., rect[0]-2, rect[1]-2, rect[2]+2, rect[3]+2)
        """
        if hasattr(self._core_doc, "insert_rects_to_pages_json"):
            return self._core_doc.insert_rects_to_pages_json(json_str)
        raise NotImplementedError("insert_rects_json is not supported by the core")

    def get_page_font_basenames(self, page_index=0):
        """
        Returns a dict mapping PDF resource names (e.g. 'R14') to the real
        BaseFont name (e.g. 'TimesNewRomanPS-BoldMT') for a given page.
        Use this to get the true font name when get_text('dict') only gives R14, R16, etc.
        """
        if hasattr(self._core_doc, "get_page_font_basenames"):
            return self._core_doc.get_page_font_basenames(page_index)
        return {}

    def get_fonts(self, page_index=0):
        """
        Returns a list of dicts describing the fonts on a given page.
        Each dict has 'font_obj_id', 'name', and 'basefont'.
        """
        if hasattr(self._core_doc, "get_fonts"):
            return self._core_doc.get_fonts(page_index)
        return []

    def get_glyph_metrics(self, font_obj_id, glyph_ids):
        """Return design-unit advance/bbox metrics for font-program glyph IDs."""
        if not hasattr(self._core_doc, "get_glyph_metrics"):
            raise NotImplementedError("get_glyph_metrics is not supported by the core")
        return self._core_doc.get_glyph_metrics(int(font_obj_id), [int(gid) for gid in glyph_ids])

    def extract_font(self, font_obj_id):
        """
        Extracts the raw font bytes for a given font object ID.
        Returns a bytes object or empty bytes if not found.
        """
        if hasattr(self._core_doc, "extract_font"):
            return self._core_doc.extract_font(int(font_obj_id))
        raise NotImplementedError("extract_font is not supported by the core")

    def save(self, path):
        with _silence_c_stderr():
            doc = self._get_pdfium_edit_doc()
            doc.save_to_file(path)

    def tobytes(self):
        with _silence_c_stderr():
            doc = self._get_pdfium_edit_doc()
            return doc.save()

    def _get_pdfium_edit_doc(self):
        if not hasattr(self, "_pdfium_edit_doc") or self._pdfium_edit_doc is None:
            winnerz_core = _load_core()
            if not hasattr(winnerz_core, "PdfiumEditorDoc"):
                raise NotImplementedError(
                    "PdfiumEditorDoc is not built on this platform"
                )
            if self.path == "<memory>":
                self._pdfium_edit_doc = self._pdfium_doc
            else:
                self._pdfium_edit_doc = winnerz_core.PdfiumEditorDoc(self.path)
        return self._pdfium_edit_doc

    def close(self):
        self._is_closed = True  # Mark as closed for cache invalidation
        for i in range(self._page_count):
            if self._pages[i] is not None:
                self._pages[i] = None

        if hasattr(self, "_pdfium_doc") and self._pdfium_doc is not None:
            try:
                self._pdfium_doc.close()
            except Exception:
                pass
            self._pdfium_doc = None

        if hasattr(self, "_pdfium_edit_doc") and self._pdfium_edit_doc is not None:
            try:
                self._pdfium_edit_doc.close()
            except Exception:
                pass
            self._pdfium_edit_doc = None

        if hasattr(self, "_core_doc"):
            self._core_doc = None

        if hasattr(self, "_temp_decrypted_path") and self._temp_decrypted_path:
            try:
                if os.path.exists(self._temp_decrypted_path):
                    os.remove(self._temp_decrypted_path)
            except Exception:
                pass
            self._temp_decrypted_path = None

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


def open(path_or_bytes):
    global _DOC_CACHES

    if isinstance(path_or_bytes, bytes):
        return Document(path_or_bytes)

    resolved_path = str(Path(path_or_bytes).resolve())
    size, mtime_ns = _read_file_signature(resolved_path)

    with _DOC_CACHE_LOCK:
        if resolved_path in _DOC_CACHES:
            c_size, c_mtime, c_doc, _ = _DOC_CACHES[resolved_path]
            if c_size == size and c_mtime == mtime_ns:
                if not getattr(c_doc, "_is_closed", False):
                    _DOC_CACHES[resolved_path] = (c_size, c_mtime, c_doc, time.time())
                    return c_doc
                else:
                    _DOC_CACHES.pop(resolved_path, None)  # Evict stale closed doc

    doc = Document(resolved_path)

    with _DOC_CACHE_LOCK:
        _DOC_CACHES[resolved_path] = (size, mtime_ns, doc, time.time())
        if len(_DOC_CACHES) > _MAX_CACHE_ENTRIES:
            oldest_path = min(_DOC_CACHES.keys(), key=lambda k: _DOC_CACHES[k][3])
            old_doc = _DOC_CACHES.pop(oldest_path)[2]
            try:
                old_doc.close()
            except Exception:
                pass

    return doc


def preload_fonts(fonts_dir):
    """
    (Legacy Compatibility)
    Fonts are cached automatically by the C++ core upon first use.
    This function exists to prevent AttributeError in old scripts.
    """
    pass


try:
    _load_core()
except Exception:
    pass


##############################################################################
#####                                                                   ######
#####                          INTERNAL API                             ######
#####                                                                   ######
##############################################################################
def measure_text_width(text, font_path, font_size, is_bold=False, is_italic=False):
    """
    Measure the horizontal pixel width of a text string using C++ (HarfBuzz and FreeType).
    """
    core = _load_core()
    if hasattr(core, "measure_text_width"):
        return core.measure_text_width(text, font_path, font_size, is_bold, is_italic)
    raise NotImplementedError("measure_text_width is not supported by the core")
