#include <initializer_list>

void WinPdfInterpreter::run(const std::vector<uint8_t>& stream,
                           WinTextExtractor& extractor,
                           const WinFontUnicodeMap& font_unicode_map,
                           const WinFontWidthMap& font_width_map,
                           const WinFontCodeBytesMap& font_code_bytes_map,
                           const WinFontCodeSpaceMap& font_codespace_map,
                           const WinFontMatrixMap& font_matrix_map,
                           const WinFontVerticalMetricsMap& font_vertical_metrics_map,
                           const WinFontW2Map& font_w2_map,
                           const WinColorSpaceMap& color_space_map,
                           std::shared_ptr<const WinFormXObjectMap> form_xobject_map,
                           std::shared_ptr<const WinImageXObjectMap> image_xobject_map,
                           const float* initial_ctm,
                           int recursion_depth,
                           const Rect* page_mediabox,
                           const Rect* inherited_clip_box,
                           const uint32_t* inherited_fill_color,
                           const uint32_t* inherited_stroke_color,
                           const WinColorSpaceDef* inherited_fill_space,
                           const WinColorSpaceDef* inherited_stroke_space,
                           const int* inherited_text_render_mode,
                           const float* inherited_line_width,
                           const WinExtGStateMap* ext_gstate_map,
                           const WinSceneGraphicsState* inherited_scene_state,
                           const std::vector<WinSceneClipPath>* inherited_clip_paths,
                           int inherited_source_content_obj_id,
                           const WinPagePaintResourceMap* shading_map,
                           const WinPagePaintResourceMap* pattern_map,
                           const WinType3CharProcMap* type3_charproc_map,
                           std::string image_xobject_prefix) {
    if (recursion_depth > 32) {
        extractor.add_scene_operator_diagnostic(
            "nested_content_depth_limit", "<nested-content>",
            "Nested PDF content exceeded WinnerZ's scene interpretation depth limit.");
        return;
    }

    thread_local int global_run_count = 0;
    if (recursion_depth == 0) {
        global_run_count = 0;
    }
    if (++global_run_count > 2000) {
        extractor.add_scene_operator_diagnostic(
            "nested_content_count_limit", "<nested-content>",
            "Page scene interpretation stopped after reaching the nested-content safety limit.");
        return;
    }

    TextState st;
    std::vector<PdfToken> operands;
    bool in_text_object = false;
    float ctm[6] = {1, 0, 0, 1, 0, 0};
    if (initial_ctm) {
        copy_matrix(ctm, initial_ctm);
    }
    struct GraphicsStateSnapshot {
        std::array<float, 6> ctm;
        bool has_clip = false;
        Rect clip = {0, 0, 0, 0};
        TextState text_state;
        const std::unordered_map<int, std::vector<int>>* font_map = nullptr;
        const std::unordered_map<int, float>* width_map = nullptr;
        const WinW2MetricsMap* w2_map = nullptr;
        const std::vector<WinCodeSpaceRange>* codespace_ranges = nullptr;
        int code_bytes = 1;
        float default_advance = 0.55f;
        bool is_italic = false;
        bool is_bold = false;
        bool is_serif = true;
        bool is_mono = false;
        float ascender = 0.8f;
        float descender = -0.2f;
        int bidi = 0;
        uint32_t fill_color = 0;
        uint32_t stroke_color = 0;
        WinColorSpaceDef fill_space;
        WinColorSpaceDef stroke_space;
        int render_mode = 0;
        float line_width = 1.0f;
        WinSceneGraphicsState scene_state;
        std::vector<WinSceneClipPath> clip_paths;
    };
    std::vector<GraphicsStateSnapshot> gstate_stack;
    const std::unordered_map<int, std::vector<int>>* active_font_map = nullptr;
    const std::unordered_map<int, float>* active_width_map = nullptr;
    const WinW2MetricsMap* active_w2_map = nullptr;
    const std::vector<WinCodeSpaceRange>* active_codespace_ranges = nullptr;
    int active_code_bytes = 1;
    float active_default_advance = 0.55f;
    bool active_is_italic = false;
    bool active_is_bold = false;
    bool active_is_serif = true;
    bool active_is_mono = false;
    float active_ascender = 0.8f;
    float active_descender = -0.2f;
    int active_bidi = 0;
    uint32_t current_fill_color = 0;
    uint32_t current_stroke_color = 0;
    WinColorSpaceDef current_fill_space = make_colorspace_def(WinColorSpaceKind::DeviceGray, 1);
    WinColorSpaceDef current_stroke_space = make_colorspace_def(WinColorSpaceKind::DeviceGray, 1);
    int text_render_mode = 0;
    float current_line_width = 1.0f;
    WinSceneGraphicsState current_scene_state;
    std::vector<WinSceneClipPath> current_clip_paths;
    std::vector<float> pending_tj_adjustments;
    int current_source_content_obj_id = inherited_source_content_obj_id;
    extractor.set_source_content_obj_id(current_source_content_obj_id);

    if (inherited_fill_color != nullptr) {
        current_fill_color = *inherited_fill_color;
    }
    if (inherited_stroke_color != nullptr) {
        current_stroke_color = *inherited_stroke_color;
    }
    if (inherited_fill_space != nullptr) {
        current_fill_space = *inherited_fill_space;
    }
    if (inherited_stroke_space != nullptr) {
        current_stroke_space = *inherited_stroke_space;
    }
    if (inherited_text_render_mode != nullptr) {
        text_render_mode = *inherited_text_render_mode;
        if (text_render_mode < 0) text_render_mode = 0;
        if (text_render_mode > 7) text_render_mode = 7;
    }
    if (inherited_line_width != nullptr && std::isfinite(*inherited_line_width) && *inherited_line_width >= 0.0f) {
        current_line_width = *inherited_line_width;
    }
    if (inherited_scene_state != nullptr) {
        current_scene_state = *inherited_scene_state;
    }
    if (inherited_clip_paths != nullptr) {
        current_clip_paths = *inherited_clip_paths;
    }

    bool clip_has_box = false;
    Rect current_clip_box = {0, 0, 0, 0};
    if (page_mediabox != nullptr) {
        clip_has_box = true;
        current_clip_box = *page_mediabox;
    }
    if (inherited_clip_box != nullptr) {
        if (!clip_has_box) {
            current_clip_box = *inherited_clip_box;
            clip_has_box = true;
        } else {
            current_clip_box.x0 = std::max(current_clip_box.x0, inherited_clip_box->x0);
            current_clip_box.y0 = std::max(current_clip_box.y0, inherited_clip_box->y0);
            current_clip_box.x1 = std::min(current_clip_box.x1, inherited_clip_box->x1);
            current_clip_box.y1 = std::min(current_clip_box.y1, inherited_clip_box->y1);
        }
    }

    bool pending_clip = false;
    bool pending_clip_even_odd = false;
    bool path_has_bbox = false;
    Rect path_bbox = {0, 0, 0, 0};
    Vec2 path_current = {0.0f, 0.0f};
    Vec2 path_subpath_start = {0.0f, 0.0f};
    bool path_has_current = false;
    std::vector<WinScenePathSegment> scene_path;

    auto add_scene_path_segment = [&](char op, std::initializer_list<Vec2> points) {
        WinScenePathSegment segment;
        segment.op = op;
        segment.points.assign(points.begin(), points.end());
        scene_path.push_back(std::move(segment));
    };

    auto add_path_point = [&](const Vec2& pt) {
        if (!path_has_bbox) {
            path_bbox = {pt.x, pt.y, pt.x, pt.y};
            path_has_bbox = true;
            return;
        }
        path_bbox.x0 = std::min(path_bbox.x0, pt.x);
        path_bbox.y0 = std::min(path_bbox.y0, pt.y);
        path_bbox.x1 = std::max(path_bbox.x1, pt.x);
        path_bbox.y1 = std::max(path_bbox.y1, pt.y);
    };

    auto reset_current_path = [&]() {
        path_has_bbox = false;
        path_bbox = {0, 0, 0, 0};
        path_has_current = false;
        path_current = {0.0f, 0.0f};
        path_subpath_start = {0.0f, 0.0f};
        scene_path.clear();
    };

    auto consume_current_path = [&]() {
        if (pending_clip && path_has_bbox) {
            if (!clip_has_box) {
                current_clip_box = path_bbox;
                clip_has_box = true;
            } else {
                current_clip_box.x0 = std::max(current_clip_box.x0, path_bbox.x0);
                current_clip_box.y0 = std::max(current_clip_box.y0, path_bbox.y0);
                current_clip_box.x1 = std::min(current_clip_box.x1, path_bbox.x1);
                current_clip_box.y1 = std::min(current_clip_box.y1, path_bbox.y1);
            }
            if (!scene_path.empty()) {
                WinSceneClipPath clip;
                clip.path = scene_path;
                clip.even_odd = pending_clip_even_odd;
                current_clip_paths.push_back(std::move(clip));
            }
        }
        pending_clip = false;
        pending_clip_even_odd = false;
        reset_current_path();
    };

    auto glyph_entirely_outside_box = [&](const float m[6], float adv, int wmode, float ascender, float descender, const Rect& box) -> bool {
        const float det = m[0] * m[3] - m[1] * m[2];
        const float m_size = std::sqrt(std::abs(det));
        if (!(m_size > 0.0f)) {
            return false;
        }

        Vec2 dir;
        if (wmode == 0) {
            dir = {m[0], m[1]};
        } else {
            dir = {-m[2], -m[3]};
        }

        const float dir_len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        if (!(dir_len > 0.0f)) {
            return false;
        }

        Vec2 ndir = {dir.x / dir_len, dir.y / dir_len};
        Vec2 p;
        Vec2 q;
        if (wmode == 0) {
            p = {m[4], m[5]};
            q = {m[4] + adv * dir.x, m[5] + adv * dir.y};
        } else {
            p = {m[4] - adv * dir.x, m[5] - adv * dir.y};
            q = {m[4], m[5]};
        }

        float asc = ascender;
        float dsc = -descender;
        if (!std::isfinite(asc) || asc <= 0.01f) {
            asc = 0.8f;
        }
        if (!std::isfinite(dsc) || dsc <= 0.01f) {
            dsc = 0.2f;
        }

        Vec2 up = {-ndir.y * m_size, ndir.x * m_size};

        Vec2 ll = {p.x - up.x * dsc, p.y - up.y * dsc};
        Vec2 ul = {p.x + up.x * asc, p.y + up.y * asc};
        Vec2 lr = {q.x - up.x * dsc, q.y - up.y * dsc};
        Vec2 ur = {q.x + up.x * asc, q.y + up.y * asc};

        Rect glyph_rect = {
            std::min({ll.x, ul.x, lr.x, ur.x}),
            std::min({ll.y, ul.y, lr.y, ur.y}),
            std::max({ll.x, ul.x, lr.x, ur.x}),
            std::max({ll.y, ul.y, lr.y, ur.y})
        };

        return glyph_rect.x1 <= box.x0 ||
               glyph_rect.y1 <= box.y0 ||
               glyph_rect.x0 >= box.x1 ||
               glyph_rect.y0 >= box.y1;
    };

    struct ActualTextState {
        std::vector<int> text;
        std::string tag;
        std::vector<std::string> previous_tags;
        int previous_mcid = -1;
        std::string previous_optional_name;
        int previous_optional_obj_id = -1;
        std::string previous_optional_dictionary;
        std::string previous_actual_text;
    };
    std::vector<ActualTextState> actual_text_stack;

    auto active_actualtext = [&]() -> ActualTextState* {
        for (auto it = actual_text_stack.rbegin(); it != actual_text_stack.rend(); ++it) {
            if (!it->text.empty()) {
                return &(*it);
            }
        }
        return nullptr;
    };

    auto begin_marked_content = [&](const std::vector<PdfToken>& op_tokens, ActualTextState& state) {
        state.previous_tags = current_scene_state.marked_content_tags;
        state.previous_mcid = current_scene_state.marked_content_id;
        state.previous_optional_name = current_scene_state.optional_content_name;
        state.previous_optional_obj_id = current_scene_state.optional_content_obj_id;
        state.previous_optional_dictionary = current_scene_state.optional_content_dictionary;
        state.previous_actual_text = current_scene_state.actual_text;
        for (const auto& token : op_tokens) {
            if (token.type == PdfToken::Type::Name) { state.tag = token.name; break; }
        }
        if (!state.tag.empty()) current_scene_state.marked_content_tags.push_back(state.tag);

        for (const auto& token : op_tokens) {
            if (token.type != PdfToken::Type::Dictionary || token.dict.empty()) continue;
            const auto entries = parse_pdf_dict_entries(token.dict);
            const auto mcid = entries.find("MCID");
            if (mcid != entries.end()) {
                current_scene_state.marked_content_id = static_cast<int>(std::strtol(mcid->second.c_str(), nullptr, 10));
            }
            std::string actual_text;
            if (extract_actual_text_from_dict(token.dict, actual_text)) {
                current_scene_state.actual_text = std::move(actual_text);
            }
            const auto oc = entries.find("OC");
            if (oc != entries.end()) {
                current_scene_state.optional_content_dictionary = token.dict;
                const std::string value = trim_copy(oc->second);
                if (!value.empty() && value[0] == '/') current_scene_state.optional_content_name = value.substr(1);
                int object_id = 0, generation = 0;
                if (wz_parse_obj_ref(value.c_str(), object_id, generation) && object_id > 0) {
                    current_scene_state.optional_content_obj_id = object_id;
                }
            }
            break;
        }
        // BDC can reference a named /Properties entry rather than an inline
        // dictionary. Retain the property name and tag for later resolution.
        if (state.tag == "OC") {
            bool saw_tag = false;
            for (const auto& token : op_tokens) {
                if (token.type != PdfToken::Type::Name) continue;
                if (!saw_tag) { saw_tag = true; continue; }
                current_scene_state.optional_content_name = token.name;
                break;
            }
        }
    };

    auto end_marked_content = [&](const ActualTextState& state) {
        current_scene_state.marked_content_tags = state.previous_tags;
        current_scene_state.marked_content_id = state.previous_mcid;
        current_scene_state.optional_content_name = state.previous_optional_name;
        current_scene_state.optional_content_obj_id = state.previous_optional_obj_id;
        current_scene_state.optional_content_dictionary = state.previous_optional_dictionary;
        current_scene_state.actual_text = state.previous_actual_text;
    };

    auto decode_actualtext_from_operands = [&](const std::vector<PdfToken>& op_tokens) -> std::vector<int> {
        for (auto it = op_tokens.rbegin(); it != op_tokens.rend(); ++it) {
            if (it->type != PdfToken::Type::Dictionary || it->dict.empty()) {
                continue;
            }

            std::string actual_utf8;
            if (extract_actual_text_from_dict(it->dict, actual_utf8)) {
                return decode_utf8_to_codepoints(actual_utf8);
            }
        }
        return {};
    };

    auto clamp01 = [](float v) -> float {
        if (v < 0.0f) return 0.0f;
        if (v > 1.0f) return 1.0f;
        return v;
    };

    auto to_u8 = [&](float v) -> uint32_t {
        const float c = clamp01(v);
        return static_cast<uint32_t>(std::lround(c * 255.0f));
    };

    auto rgb_from_gray = [&](float g) -> uint32_t {
        const uint32_t gv = to_u8(g);
        return (gv << 16) | (gv << 8) | gv;
    };

    auto rgb_from_cmyk = [&](float c, float m, float y, float k) -> uint32_t {
        const float cc = clamp01(c);
        const float mm = clamp01(m);
        const float yy = clamp01(y);
        const float kk = clamp01(k);

#if defined(WINNERZ_USE_LCMS2) && WINNERZ_USE_LCMS2
        float ir = 0.0f;
        float ig = 0.0f;
        float ib = 0.0f;
        if (win_icc_convert_cmyk_to_rgb(cc, mm, yy, kk, ir, ig, ib)) {
            return (to_u8(ir) << 16) | (to_u8(ig) << 8) | to_u8(ib);
        }
#endif

        // not absolute RGB 0. Keep that anchor for parity in Separation /Black flows.
        if (cc <= 1e-6f && mm <= 1e-6f && yy <= 1e-6f && kk >= 0.999f) {
            return (35u << 16) | (31u << 8) | 32u; 
        }

        const float r = 1.0f - std::min(1.0f, cc + kk);
        const float g = 1.0f - std::min(1.0f, mm + kk);
        const float b = 1.0f - std::min(1.0f, yy + kk);
        return (to_u8(r) << 16) | (to_u8(g) << 8) | to_u8(b);
    };

    auto rgb_from_lab = [&](float l, float a, float b, const WinColorSpaceDef* space_def) -> uint32_t {
        float xw = 0.9642f;
        float yw = 1.0000f;
        float zw = 0.8249f;
        if (space_def != nullptr &&
            space_def->lab_white_x > 0.0f &&
            space_def->lab_white_y > 0.0f &&
            space_def->lab_white_z > 0.0f) {
            xw = space_def->lab_white_x;
            yw = space_def->lab_white_y;
            zw = space_def->lab_white_z;
        }

        const float ll = std::max(0.0f, std::min(100.0f, l));
        const float aa = std::max(-128.0f, std::min(127.0f, a));
        const float bb = std::max(-128.0f, std::min(127.0f, b));

#if defined(WINNERZ_USE_LCMS2) && WINNERZ_USE_LCMS2
        if (std::abs(xw - 0.964203f) <= 1e-4f &&
            std::abs(yw - 1.000000f) <= 1e-4f &&
            std::abs(zw - 0.824905f) <= 1e-4f) {
            float ir = 0.0f;
            float ig = 0.0f;
            float ib = 0.0f;
            if (win_icc_convert_lab_to_rgb(ll, aa, bb, ir, ig, ib)) {
                return (to_u8(ir) << 16) | (to_u8(ig) << 8) | to_u8(ib);
            }
        }
#endif

        const float fy = (ll + 16.0f) / 116.0f;
        const float fx = fy + (aa / 500.0f);
        const float fz = fy - (bb / 200.0f);

        auto lab_inv = [](float t) -> float {
            constexpr float eps = 216.0f / 24389.0f;
            constexpr float kappa = 24389.0f / 27.0f;
            const float t3 = t * t * t;
            if (t3 > eps) {
                return t3;
            }
            return (116.0f * t - 16.0f) / kappa;
        };

        const float X = xw * lab_inv(fx);
        const float Y = yw * lab_inv(fy);
        const float Z = zw * lab_inv(fz);

        // D50 XYZ to linear sRGB.
        float r_lin =  3.1338561f * X - 1.6168667f * Y - 0.4906146f * Z;
        float g_lin = -0.9787684f * X + 1.9161415f * Y + 0.0334540f * Z;
        float b_lin =  0.0719453f * X - 0.2289914f * Y + 1.4052427f * Z;

        auto gamma_encode = [](float v) -> float {
            if (v <= 0.0f) {
                return 0.0f;
            }
            if (v < 0.0031308f) {
                return 12.92f * v;
            }
            return 1.055f * static_cast<float>(std::pow(static_cast<double>(v), 1.0 / 2.4)) - 0.055f;
        };

        r_lin = gamma_encode(r_lin);
        g_lin = gamma_encode(g_lin);
        b_lin = gamma_encode(b_lin);
        return (to_u8(r_lin) << 16) | (to_u8(g_lin) << 8) | to_u8(b_lin);
    };

    auto eval_icc_curve = [&](const WinIccCurve& curve, float x) -> float {
        const float in = clamp01(x);
        switch (curve.type) {
            case WinIccCurveType::Identity:
                return in;
            case WinIccCurveType::Gamma: {
                const float g = (curve.gamma > 0.0f) ? curve.gamma : 1.0f;
                return clamp01(static_cast<float>(std::pow(static_cast<double>(in), static_cast<double>(g))));
            }
            case WinIccCurveType::Table: {
                if (curve.table.empty()) {
                    return in;
                }
                if (curve.table.size() == 1) {
                    return clamp01(curve.table[0]);
                }
                const float pos = in * static_cast<float>(curve.table.size() - 1);
                const size_t i0 = static_cast<size_t>(std::floor(pos));
                const size_t i1 = std::min(i0 + 1, curve.table.size() - 1);
                const float frac = pos - static_cast<float>(i0);
                const float v0 = curve.table[i0];
                const float v1 = curve.table[i1];
                return clamp01(v0 + (v1 - v0) * frac);
            }
            default:
                return in;
        }
    };

    auto rgb_from_icc_profile = [&](const WinColorSpaceDef* space_def, float r, float g, float b) -> uint32_t {
        if (space_def == nullptr || !space_def->has_icc_rgb_profile) {
            return (to_u8(r) << 16) | (to_u8(g) << 8) | to_u8(b);
        }

        const float rr = eval_icc_curve(space_def->icc_trc_r, r);
        const float gg = eval_icc_curve(space_def->icc_trc_g, g);
        const float bb = eval_icc_curve(space_def->icc_trc_b, b);

        const auto& M = space_def->icc_rgb_to_xyz;
        const float X = M[0] * rr + M[1] * gg + M[2] * bb;
        const float Y = M[3] * rr + M[4] * gg + M[5] * bb;
        const float Z = M[6] * rr + M[7] * gg + M[8] * bb;

        float r_lin =  3.1338561f * X - 1.6168667f * Y - 0.4906146f * Z;
        float g_lin = -0.9787684f * X + 1.9161415f * Y + 0.0334540f * Z;
        float b_lin =  0.0719453f * X - 0.2289914f * Y + 1.4052427f * Z;

        auto gamma_encode = [](float v) -> float {
            if (v <= 0.0f) {
                return 0.0f;
            }
            if (v < 0.0031308f) {
                return 12.92f * v;
            }
            return 1.055f * static_cast<float>(std::pow(static_cast<double>(v), 1.0 / 2.4)) - 0.055f;
        };

        r_lin = gamma_encode(r_lin);
        g_lin = gamma_encode(g_lin);
        b_lin = gamma_encode(b_lin);

        return (to_u8(r_lin) << 16) | (to_u8(g_lin) << 8) | to_u8(b_lin);
    };

    auto set_color_from_components = [&](WinColorSpaceKind kind,
                                         const std::vector<float>& comps,
                                         const WinColorSpaceDef* space_def,
                                         uint32_t& out_color) -> bool {
        switch (kind) {
            case WinColorSpaceKind::DeviceGray:
                if (!comps.empty()) {
                    out_color = rgb_from_gray(comps[0]);
                    return true;
                }
                return false;
            case WinColorSpaceKind::DeviceRGB:
                if (comps.size() >= 3) {
                    out_color = (to_u8(comps[0]) << 16) | (to_u8(comps[1]) << 8) | to_u8(comps[2]);
                    return true;
                }
                if (!comps.empty()) {
                    out_color = rgb_from_gray(comps[0]);
                    return true;
                }
                return false;
            case WinColorSpaceKind::DeviceCMYK:
                if (comps.size() >= 4) {
                    out_color = rgb_from_cmyk(comps[0], comps[1], comps[2], comps[3]);
                    return true;
                }
                if (comps.size() >= 3) {
                    out_color = (to_u8(comps[0]) << 16) | (to_u8(comps[1]) << 8) | to_u8(comps[2]);
                    return true;
                }
                if (!comps.empty()) {
                    out_color = rgb_from_gray(comps[0]);
                    return true;
                }
                return false;
            case WinColorSpaceKind::Lab:
                if (comps.size() >= 3) {
                    out_color = rgb_from_lab(comps[0], comps[1], comps[2], space_def);
                    return true;
                }
                return false;
            case WinColorSpaceKind::ICCBased:
                if (space_def != nullptr && space_def->has_icc_rgb_profile && comps.size() >= 3) {
                    out_color = rgb_from_icc_profile(space_def, comps[0], comps[1], comps[2]);
                    return true;
                }
                if (space_def != nullptr) {
                    if (space_def->component_count == 1 && !comps.empty()) {
                        out_color = rgb_from_gray(comps[0]);
                        return true;
                    }
                    if (space_def->component_count == 3 && comps.size() >= 3) {
                        out_color = (to_u8(comps[0]) << 16) | (to_u8(comps[1]) << 8) | to_u8(comps[2]);
                        return true;
                    }
                    if (space_def->component_count == 4 && comps.size() >= 4) {
                        out_color = rgb_from_cmyk(comps[0], comps[1], comps[2], comps[3]);
                        return true;
                    }
                }
                return false;
            default:
                break;
        }
        return false;
    };

    auto resolve_named_color_space = [&](const std::string& name,
                                         const WinColorSpaceDef& fallback) -> WinColorSpaceDef {
        WinColorSpaceDef direct = colorspace_from_name(name);
        if (direct.kind != WinColorSpaceKind::Unknown) {
            return direct;
        }

        auto it = color_space_map.find(name);
        if (it != color_space_map.end()) {
            return it->second;
        }

        return fallback;
    };

    auto apply_color_operands = [&](const WinColorSpaceDef& active_space,
                                    const std::vector<PdfToken>& op_tokens,
                                    uint32_t& out_color) -> bool {
        std::vector<float> comps;
        comps.reserve(op_tokens.size());
        for (const auto& tok : op_tokens) {
            if (tok.type == PdfToken::Type::Number) {
                comps.push_back(static_cast<float>(tok.number));
            }
        }
        if (comps.empty()) {
            return false;
        }

        if (active_space.kind == WinColorSpaceKind::Indexed) {
            const WinColorSpaceDef* base = active_space.indexed_base_space.get();
            const int base_components = base != nullptr
                ? base->component_count : active_space.alt_component_count;
            if (base == nullptr || base_components <= 0 ||
                active_space.indexed_high_value < 0 ||
                active_space.indexed_lookup.empty()) {
                return false;
            }

            const long requested_index = std::lround(comps.front());
            const int index = static_cast<int>(std::max<long>(
                0, std::min<long>(active_space.indexed_high_value, requested_index)));
            const size_t offset = static_cast<size_t>(index) *
                                  static_cast<size_t>(base_components);
            if (offset + static_cast<size_t>(base_components) >
                active_space.indexed_lookup.size()) {
                return false;
            }

            std::vector<float> base_comps;
            base_comps.reserve(static_cast<size_t>(base_components));
            for (int component = 0; component < base_components; ++component) {
                const float sample = static_cast<float>(
                    active_space.indexed_lookup[offset + static_cast<size_t>(component)]) / 255.0f;
                if (base->kind == WinColorSpaceKind::Lab) {
                    base_comps.push_back(component == 0 ? sample * 100.0f
                                                        : sample * 200.0f - 100.0f);
                } else {
                    base_comps.push_back(sample);
                }
            }

            if (set_color_from_components(base->kind, base_comps, base, out_color)) {
                return true;
            }
            return set_color_from_components(base->alt_kind, base_comps, base, out_color);
        }

        WinColorSpaceKind kind = active_space.kind;
        if (kind == WinColorSpaceKind::Pattern && active_space.alt_kind != WinColorSpaceKind::Unknown) {
            kind = active_space.alt_kind;
        }

        if (kind == WinColorSpaceKind::ICCBased &&
            !(active_space.has_icc_rgb_profile && active_space.component_count == 3)) {
            if (active_space.component_count == 1) {
                kind = WinColorSpaceKind::DeviceGray;
            } else if (active_space.component_count == 3) {
                kind = WinColorSpaceKind::DeviceRGB;
            } else if (active_space.component_count == 4) {
                kind = WinColorSpaceKind::DeviceCMYK;
            }
        }

        if (kind == WinColorSpaceKind::Separation || kind == WinColorSpaceKind::DeviceN) {
            bool tint_success = false;
            if (active_space.has_tint_transform) {
                std::vector<float> tint_values;
                if (evaluate_tint_transform(active_space, comps, tint_values) && !tint_values.empty()) {

                    WinColorSpaceKind tint_kind = active_space.alt_kind;
                    if (tint_kind == WinColorSpaceKind::Unknown) {
                        const int n = static_cast<int>(tint_values.size());
                        if (n == 1) {
                            tint_kind = WinColorSpaceKind::DeviceGray;
                        } else if (n == 3) {
                            tint_kind = WinColorSpaceKind::DeviceRGB;
                        } else if (n >= 4) {
                            tint_kind = WinColorSpaceKind::DeviceCMYK;
                        }
                    }

                    WinColorSpaceDef alt_space;
                    alt_space.kind = tint_kind;
                    alt_space.component_count = active_space.alt_component_count;
                    if (alt_space.component_count <= 0) {
                        alt_space.component_count = static_cast<int>(tint_values.size());
                    }

                    if (set_color_from_components(tint_kind, tint_values, &alt_space, out_color)) {
                        tint_success = true;
                        return true;
                    }
                    if (set_color_from_components(active_space.alt_kind, tint_values, &alt_space, out_color)) {
                        tint_success = true;
                        return true;
                    }
                }
            }

            if (!tint_success && !comps.empty()) {
                // Fallback if tint_transform is unsupported (e.g. Type 4) or missing
                if (active_space.alt_kind == WinColorSpaceKind::DeviceCMYK && comps.size() == 1) {
                    std::vector<float> tint_values = {0.0f, 0.0f, 0.0f, comps[0]};
                    if (set_color_from_components(active_space.alt_kind, tint_values, &active_space, out_color)) {
                        return true;
                    }
                } else if (active_space.alt_kind == WinColorSpaceKind::DeviceGray && comps.size() == 1) {
                    std::vector<float> tint_values = {1.0f - comps[0]};
                    if (set_color_from_components(active_space.alt_kind, tint_values, &active_space, out_color)) {
                        return true;
                    }
                }
            }
        }

        if (kind == WinColorSpaceKind::Separation ||
            kind == WinColorSpaceKind::DeviceN ||
            kind == WinColorSpaceKind::Indexed) {
            if (active_space.alt_kind != WinColorSpaceKind::Unknown) {
                kind = active_space.alt_kind;
            }
        }

        if (set_color_from_components(kind, comps, &active_space, out_color)) {
            return true;
        }

        if (set_color_from_components(active_space.alt_kind, comps, &active_space, out_color)) {
            return true;
        }

        if (comps.size() >= 4) {
            return set_color_from_components(WinColorSpaceKind::DeviceCMYK, comps, &active_space, out_color);
        }
        if (comps.size() >= 3) {
            return set_color_from_components(WinColorSpaceKind::DeviceRGB, comps, &active_space, out_color);
        }
        return set_color_from_components(WinColorSpaceKind::DeviceGray, comps, &active_space, out_color);
    };

    auto color_space_label = [](WinColorSpaceKind kind) -> const char* {
        switch (kind) {
            case WinColorSpaceKind::DeviceGray: return "DeviceGray";
            case WinColorSpaceKind::DeviceRGB: return "DeviceRGB";
            case WinColorSpaceKind::DeviceCMYK: return "DeviceCMYK";
            case WinColorSpaceKind::Lab: return "Lab";
            case WinColorSpaceKind::ICCBased: return "ICCBased";
            case WinColorSpaceKind::Indexed: return "Indexed";
            case WinColorSpaceKind::Separation: return "Separation";
            case WinColorSpaceKind::DeviceN: return "DeviceN";
            case WinColorSpaceKind::Pattern: return "Pattern";
            default: return "Unknown";
        }
    };
    auto capture_color_components = [&](const WinColorSpaceDef& space,
                                        const std::vector<PdfToken>& op_tokens,
                                        bool fill,
                                        const std::string& explicit_name = std::string()) {
        std::vector<float> components;
        for (const auto& token : op_tokens) {
            if (token.type == PdfToken::Type::Number) components.push_back(static_cast<float>(token.number));
        }
        if (fill) {
            current_scene_state.fill_color_space = explicit_name.empty() ? color_space_label(space.kind) : explicit_name;
            current_scene_state.fill_color_components = std::move(components);
        } else {
            current_scene_state.stroke_color_space = explicit_name.empty() ? color_space_label(space.kind) : explicit_name;
            current_scene_state.stroke_color_components = std::move(components);
        }
    };

    auto capture_pattern_paint = [&](const WinColorSpaceDef& active_space,
                                     const std::vector<PdfToken>& op_tokens,
                                     bool fill) {
        std::string& name = fill ? current_scene_state.fill_pattern_name : current_scene_state.stroke_pattern_name;
        int& object_id = fill ? current_scene_state.fill_pattern_obj_id : current_scene_state.stroke_pattern_obj_id;
        std::string& dictionary = fill ? current_scene_state.fill_pattern_dictionary : current_scene_state.stroke_pattern_dictionary;
        std::vector<uint8_t>& pattern_stream = fill ? current_scene_state.fill_pattern_stream : current_scene_state.stroke_pattern_stream;
        name.clear();
        object_id = -1;
        dictionary.clear();
        pattern_stream.clear();
        if (active_space.kind != WinColorSpaceKind::Pattern) return;

        for (auto it = op_tokens.rbegin(); it != op_tokens.rend(); ++it) {
            if (it->type == PdfToken::Type::Name) {
                name = it->name;
                break;
            }
        }
        if (name.empty() || pattern_map == nullptr) return;
        const auto found = pattern_map->find(name);
        if (found == pattern_map->end()) return;
        object_id = found->second.obj_id;
        dictionary = found->second.dictionary;
        if (found->second.stream) pattern_stream = *found->second.stream;
    };

    auto guess_bidi_level = [](int bidiclass, int cur_bidi) -> int {
        switch (bidiclass) {
            case UCDN_BIDI_CLASS_L: return 0;
            case UCDN_BIDI_CLASS_R:
            case UCDN_BIDI_CLASS_AL: return 1;
            case UCDN_BIDI_CLASS_EN:
            case UCDN_BIDI_CLASS_ES:
            case UCDN_BIDI_CLASS_ET: return 0;
            case UCDN_BIDI_CLASS_AN: return 1;
            case UCDN_BIDI_CLASS_CS:
            case UCDN_BIDI_CLASS_NSM:
            case UCDN_BIDI_CLASS_BN:
            case UCDN_BIDI_CLASS_B:
            case UCDN_BIDI_CLASS_S:
            case UCDN_BIDI_CLASS_WS:
            case UCDN_BIDI_CLASS_ON:
                return cur_bidi;
            default:
                return 0;
        }
    };

    auto current_text_color = [&]() -> uint32_t {
        switch (text_render_mode) {
            case 1:
            case 5:
                return current_stroke_color;
            default:
                return current_fill_color;
        }
    };

    auto flush_remaining_actualtext = [&](std::vector<int>& text, float adv) {
        if (text.empty()) {
            return;
        }

        const float fs = st.font_size;
        const float rise = st.text_rise;
        const float h_scale = st.h_scale / 100.0f;
        const float fallback_advance = std::isfinite(adv) && std::fabs(adv) > 0.0001f
            ? adv : active_default_advance;
        const float text_scale_x = st.wmode == 1 ? fs : fs * h_scale;
        float stm[6] = {
            text_scale_x * st.tm[0], text_scale_x * st.tm[1],
            fs * st.tm[2], fs * st.tm[3],
            rise * st.tm[2] + st.tm[4],
            rise * st.tm[3] + st.tm[5]
        };

        float m[6];
        m[0] = stm[0] * ctm[0] + stm[1] * ctm[2];
        m[1] = stm[0] * ctm[1] + stm[1] * ctm[3];
        m[2] = stm[2] * ctm[0] + stm[3] * ctm[2];
        m[3] = stm[2] * ctm[1] + stm[3] * ctm[3];
        m[4] = stm[4] * ctm[0] + stm[5] * ctm[2] + ctm[4];
        m[5] = stm[4] * ctm[1] + stm[5] * ctm[3] + ctm[5];

        for (int cp : text) {
            if (cp <= 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                continue;
            }

            const int bidi_class = ucdn_get_bidi_class(static_cast<uint32_t>(cp));
            active_bidi = guess_bidi_level(bidi_class, active_bidi);

            // ActualText contains Unicode, while PDF width maps use the
            // original character code (or CID). Resolve it through the active
            // resource alias and keep lookup values in their normalized em
            // units; they must not be divided by 1000 again.
            int pdf_code = cp;
            bool found_pdf_code = false;
            if (active_font_map != nullptr) {
                auto direct = active_font_map->find(cp);
                if (direct != active_font_map->end() &&
                    std::find(direct->second.begin(), direct->second.end(), cp) != direct->second.end()) {
                    found_pdf_code = true;
                } else {
                    int best_code = -1;
                    for (const auto& mapping : *active_font_map) {
                        if (mapping.second.size() == 1 && mapping.second.front() == cp &&
                            (best_code < 0 || mapping.first < best_code)) {
                            best_code = mapping.first;
                        }
                    }
                    if (best_code >= 0) {
                        pdf_code = best_code;
                        found_pdf_code = true;
                    }
                }
            }

            float advance_em = fallback_advance;
            WinW2Metrics vertical_metrics;
            if (st.wmode == 1) {
                if (active_w2_map != nullptr) {
                    auto w2_it = active_w2_map->find(pdf_code);
                    if (w2_it == active_w2_map->end()) w2_it = active_w2_map->find(-1);
                    if (w2_it != active_w2_map->end()) {
                        vertical_metrics = w2_it->second;
                        advance_em = vertical_metrics.w2_y;
                    }
                }
            } else if (active_width_map != nullptr) {
                auto width_it = active_width_map->end();
                if (found_pdf_code || cp <= 0xFF) {
                    width_it = active_width_map->find(pdf_code);
                }
                if (width_it != active_width_map->end()) {
                    advance_em = width_it->second;
                } else {
                    auto default_it = active_width_map->find(-1);
                    if (default_it != active_width_map->end()) advance_em = default_it->second;
                }
            }

            float glyph_m[6] = {m[0], m[1], m[2], m[3], m[4], m[5]};
            if (st.wmode == 1) {
                const float dx_text = -vertical_metrics.v_y * fs * st.tm[2] -
                                      vertical_metrics.v_x * fs * st.tm[0];
                const float dy_text = -vertical_metrics.v_y * fs * st.tm[3] -
                                      vertical_metrics.v_x * fs * st.tm[1];
                glyph_m[4] += dx_text * ctm[0] + dy_text * ctm[2];
                glyph_m[5] += dx_text * ctm[1] + dy_text * ctm[3];
            }

            const bool actualtext_clipped = clip_has_box && glyph_entirely_outside_box(
                glyph_m, advance_em, st.wmode, active_ascender, active_descender, current_clip_box);
            if (!actualtext_clipped) {
                float adv_unscaled = advance_em;
                if (std::fabs(fs) > 0.001f) {
                    adv_unscaled += st.char_spacing / fs;
                    if (cp == 32 && st.wmode == 0) adv_unscaled += st.word_spacing / fs;
                }

                extractor.add_char(
                    cp, 0.0f, 0.0f, adv_unscaled, glyph_m,
                    st.font_name, st.font_size, current_text_color(),
                    active_is_bold, active_is_italic, active_is_serif, active_is_mono, st.wmode,
                    active_ascender, active_descender, active_bidi, true);
            }

            // Advance the text cursor in text space, then transform the
            // translation by CTM exactly once, matching regular text emission.
            float step = advance_em * fs + st.char_spacing;
            if (cp == 32 && st.wmode == 0) step += st.word_spacing;
            if (st.wmode == 0) step *= h_scale;
            const float dx_text = st.wmode == 1 ? step * st.tm[2] : step * st.tm[0];
            const float dy_text = st.wmode == 1 ? step * st.tm[3] : step * st.tm[1];
            m[4] += dx_text * ctm[0] + dy_text * ctm[2];
            m[5] += dx_text * ctm[1] + dy_text * ctm[3];
        }

        text.clear();
    };

    auto emit_text = [&](const std::vector<uint8_t>& bytes) {
        struct TextGlyphItem {
            int primary = 0;
            std::vector<int> unicode_seq;
            float adv = 0.0f;
            float m[6] = {1, 0, 0, 1, 0, 0};
            bool clipped = false;
            bool cid_fallback = false;
            int trace_index = -1;
        };

        auto code_in_codespace = [](uint32_t code_value, int nbytes, const std::vector<WinCodeSpaceRange>& ranges) {
            for (const auto& r : ranges) {
                if (r.nbytes == nbytes && code_value >= r.low && code_value <= r.high) {
                    return true;
                }
            }
            return false;
        };

        auto sanitize_unicode_sequence = [](int code, std::vector<int>& seq) -> bool {
            auto is_valid_scalar = [](int cp) {
                return cp > 0 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
            };
            // Helper: raw glyph code is only usable as a character fallback when
            // it falls in the printable Unicode range. Codes 0x01-0x1F are
            // internal glyph IDs in subset fonts — emitting them raw produces ◆.
            auto is_printable_fallback = [](int c) {
                return c >= 32 && c <= 0x10FFFF && !(c >= 0xD800 && c <= 0xDFFF);
            };

            if (seq.empty()) {
                // Only fall back to raw code if it is a printable scalar.
                if (is_printable_fallback(code)) {
                    seq.push_back(code);
                }
                return false;
            }

            // Filter in place to avoid allocating a second sequence per glyph.
            seq.erase(std::remove_if(seq.begin(), seq.end(),
                [&](int cp) { return !is_valid_scalar(cp); }), seq.end());
            if (seq.empty() && is_printable_fallback(code)) seq.push_back(code);
            return false;
        };

        // Cache the Unicode bidi lookup for the common ASCII text path.
        static const std::array<int, 128> ascii_bidi = [] {
            std::array<int, 128> result{};
            for (size_t i = 0; i < result.size(); ++i)
                result[i] = ucdn_get_bidi_class(static_cast<uint32_t>(i));
            return result;
        }();

        auto emit_rune = [&](int rune, float adv, const float in_m[6], bool has_real_glyph,
                             bool preserve_bidi = false, int trace_index = -1) {
            auto dispatch_char = [&](int cp, float char_adv, bool is_primary, bool keep_current_bidi) {
                if (cp <= 0 || cp > 0x10FFFF) {
                    cp = 0xFFFD; 
                }
                
                if (!keep_current_bidi) {
                    int bidi_class = UCDN_BIDI_CLASS_ON;
                    if (cp > 0 && cp <= 0x10FFFF) {
                        bidi_class = cp < 128 ? ascii_bidi[static_cast<size_t>(cp)]
                                              : ucdn_get_bidi_class(static_cast<uint32_t>(cp));
                    }
                    active_bidi = guess_bidi_level(bidi_class, active_bidi);
                }

                const uint32_t used_color = current_text_color();

                float m_copy[6] = {in_m[0], in_m[1], in_m[2], in_m[3], in_m[4], in_m[5]};
                extractor.add_char(
                    cp, 0.0f, 0.0f, char_adv, m_copy,
                    st.font_name, st.font_size, used_color,
                    active_is_bold, active_is_italic, active_is_serif, active_is_mono, st.wmode,
                    active_ascender, active_descender, active_bidi,
                    is_primary, trace_index);
            };

                    dispatch_char(rune, adv, has_real_glyph, preserve_bidi);
        };

        const float h_scale = st.h_scale / 100.0f;
        // Resolve the Type 3 font once per text string, rather than hashing
        // its resource name for every glyph in ordinary fonts.
        const std::unordered_map<int, WinType3CharProc>* active_type3_procs = nullptr;
        if (type3_charproc_map) {
            const auto font_it = type3_charproc_map->find(st.font_resource);
            if (font_it != type3_charproc_map->end()) active_type3_procs = &font_it->second;
        }
        ActualTextState* at = active_actualtext();
        // Scene/trace and Type 3 execution retain the original deferred order.
        const bool stream_glyphs = !extractor.collect_scene && !extractor.collect_text_trace
            && !active_type3_procs && (at == nullptr || at->text.empty());
        std::vector<TextGlyphItem> glyphs;
        if (!stream_glyphs) glyphs.reserve(bytes.size());

        size_t bi = 0;
        while (bi < bytes.size()) {
            const size_t code_start = bi;
            int code = static_cast<int>(bytes[bi]);
            int consumed = 1;
            int max_len = std::min<int>(active_code_bytes, static_cast<int>(bytes.size() - bi));
            if (max_len > 1) {
                bool matched = false;

                if (active_codespace_ranges && !active_codespace_ranges->empty()) {
                    for (int len = max_len; len >= 1; --len) {
                        uint32_t candidate = 0;
                        for (int k = 0; k < len; ++k) {
                            candidate = (candidate << 8) | static_cast<uint32_t>(bytes[bi + k]);
                        }
                        if (code_in_codespace(candidate, len, *active_codespace_ranges)) {
                            code = static_cast<int>(candidate);
                            consumed = len;
                            matched = true;
                            break;
                        }
                    }
                }

                if (!matched && (!active_codespace_ranges || active_codespace_ranges->empty())) {
                    uint32_t candidate = 0;
                    for (int k = 0; k < max_len; ++k) {
                        candidate = (candidate << 8) | static_cast<uint32_t>(bytes[bi + k]);
                    }
                    code = static_cast<int>(candidate);
                    consumed = max_len;
                    matched = true;
                }

                if (!matched) {
                    code = static_cast<int>(bytes[bi]);
                    consumed = 1;
                }
            }
            bi += static_cast<size_t>(consumed);

            float glyph_adv = active_default_advance;
            float v_x = glyph_adv / 2.0f;
            float v_y = 0.88f;

            if (st.wmode == 1) {
                glyph_adv = -1.0f; // Default vertical advance (DW2 w2_y default is -1000)
                if (active_w2_map) {
                    auto w2_it = active_w2_map->find(code);
                    if (w2_it != active_w2_map->end()) {
                        glyph_adv = w2_it->second.w2_y;
                        v_x = w2_it->second.v_x;
                        v_y = w2_it->second.v_y;
                    } else {
                        auto def_it = active_w2_map->find(-1);
                        if (def_it != active_w2_map->end()) {
                            glyph_adv = def_it->second.w2_y;
                            v_x = def_it->second.v_x;
                            v_y = def_it->second.v_y;
                        }
                    }
                }
            } else {
                if (active_width_map) {
                    auto wit = active_width_map->find(code);
                    if (wit != active_width_map->end()) {
                        glyph_adv = wit->second;
                    } else {
                        auto def_it = active_width_map->find(-1);
                        if (def_it != active_width_map->end()) {
                            glyph_adv = def_it->second;
                        } else if (code == ' ') {
                            glyph_adv = 0.33f;
                        }
                    }
                } else if (code == ' ') {
                    glyph_adv = 0.33f;
                }
            }

            const float fs = st.font_size;
            const float rise = st.text_rise;
            
            float stm[6];
            if (st.wmode == 1) {
                float ox = -v_x * fs;
                float oy = -v_y * fs;
                stm[0] = fs * st.tm[0];
                stm[1] = fs * st.tm[1];
                stm[2] = fs * st.tm[2];
                stm[3] = fs * st.tm[3];
                stm[4] = (rise + oy) * st.tm[2] + ox * st.tm[0] + st.tm[4];
                stm[5] = (rise + oy) * st.tm[3] + ox * st.tm[1] + st.tm[5];
            } else {
                stm[0] = fs * h_scale * st.tm[0];
                stm[1] = fs * h_scale * st.tm[1];
                stm[2] = fs * st.tm[2];
                stm[3] = fs * st.tm[3];
                stm[4] = rise * st.tm[2] + st.tm[4];
                stm[5] = rise * st.tm[3] + st.tm[5];
            }

            float m[6];
            m[0] = stm[0] * ctm[0] + stm[1] * ctm[2];
            m[1] = stm[0] * ctm[1] + stm[1] * ctm[3];
            m[2] = stm[2] * ctm[0] + stm[3] * ctm[2];
            m[3] = stm[2] * ctm[1] + stm[3] * ctm[3];
            m[4] = stm[4] * ctm[0] + stm[5] * ctm[2] + ctm[4];
            m[5] = stm[4] * ctm[1] + stm[5] * ctm[3] + ctm[5];

            bool glyph_clipped = false;
            if (clip_has_box) {
                glyph_clipped = glyph_entirely_outside_box(
                    m, glyph_adv, st.wmode, active_ascender, active_descender, current_clip_box);
            }            
            std::vector<int> unicode_seq;
            int single_unicode = 0;
            if (active_font_map) {
                auto it = active_font_map->find(code);
                if (it != active_font_map->end()) {
                    const auto& mapping = it->second;
                    // Most PDF glyphs map to a single scalar. Keep it inline
                    // and use the full sequence path for complex mappings.
                    if (mapping.size() == 1) {
                        const int cp = mapping[0];
                        if (cp >= 8 && cp <= 13) single_unicode = ' ';
                        else if ((cp >= 32 && cp <= 127) ||
                                 (cp >= 160 && cp <= 0x10FFFF &&
                                  !(cp >= 0xD800 && cp <= 0xDFFF)))
                            single_unicode = cp;
                    }
                    if (single_unicode == 0) {
                        unicode_seq = mapping;


                        for (int& ucs : unicode_seq) {
                            if (ucs >= 8 && ucs <= 13) {
                                ucs = ' ';
                            }
                        }

                        bool has_invalid = false;
                        for (int& ucs : unicode_seq) {
                            if (ucs >= 128 && ucs <= 159) {
                                static const unsigned short win_ansi_to_unicode[32] = {
                                    0x20AC, 0x0000, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x0000, 0x017D, 0x0000,
                                    0x0000, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x0000, 0x017E, 0x0178
                                };
                                unsigned short mapped = win_ansi_to_unicode[ucs - 128];
                                if (mapped != 0) ucs = mapped;
                            }

                            if (ucs >= 0 && ucs < 32 && ucs != 9 && ucs != 10 && ucs != 13) {
                                has_invalid = true;
                                break;
                            }
                        }
                        if (has_invalid) {
                            unicode_seq.clear();
                        }
                    }
                }
            }

            bool cid_fallback = false;

            if (single_unicode == 0 && unicode_seq.empty()) {
                // Only use raw glyph code as fallback when it is a printable
                // Unicode scalar. Subset fonts reuse control-char slots (0x01-0x1F)
                // as internal glyph codes; pushing those values raw causes ◆ output.
                if (code >= 32 && code <= 0x10FFFF &&
                    !(code >= 0xD800 && code <= 0xDFFF)) {
                    single_unicode = code;
                }
                cid_fallback = false;
            } else if (single_unicode == 0) {
                cid_fallback = sanitize_unicode_sequence(code, unicode_seq);
            }

            const bool is_word_space = ((consumed == 1 && code == 0x20) || (consumed == 2 && code == 0x0020)) && st.wmode == 0;
            float tx = 0.0f;
            float ty = 0.0f;
            float adv_unscaled = glyph_adv;

            const float text_matrix_before[6] = {
                st.tm[0], st.tm[1], st.tm[2], st.tm[3], st.tm[4], st.tm[5]
            };

            if (st.wmode == 0) {
                tx = (glyph_adv * fs + st.char_spacing) * h_scale;
                if (is_word_space) {
                    tx += st.word_spacing * h_scale;
                }
                st.tm[4] += tx * st.tm[0];
                st.tm[5] += tx * st.tm[1];

                if (fs > 0.001f || fs < -0.001f) {
                    adv_unscaled = glyph_adv + (st.char_spacing / fs);
                    if (is_word_space) {
                        adv_unscaled += (st.word_spacing / fs);
                    }
                }
            } else {
                ty = (glyph_adv * fs + st.char_spacing);
                if (is_word_space) {
                    ty += st.word_spacing;
                }
                st.tm[4] += ty * st.tm[2];
                st.tm[5] += ty * st.tm[3];

                if (fs > 0.001f || fs < -0.001f) {
                    adv_unscaled = glyph_adv + (st.char_spacing / fs);
                    if (is_word_space) {
                        adv_unscaled += (st.word_spacing / fs);
                    }
                }
            }

            TextGlyphItem item;
            item.primary = single_unicode ? single_unicode : (unicode_seq.empty() ? 0 : unicode_seq.front());
            item.unicode_seq = std::move(unicode_seq);
            item.adv = adv_unscaled;
            item.m[0] = m[0]; item.m[1] = m[1]; item.m[2] = m[2];
            item.m[3] = m[3]; item.m[4] = m[4]; item.m[5] = m[5];
            item.clipped = glyph_clipped;
            item.cid_fallback = cid_fallback;

            int glyph_trace_index = -1;
            if (extractor.collect_text_trace) {
                WinTextTraceGlyph trace;
                trace.pdf_char_code = code;
                trace.unicode = item.unicode_seq;
                if (single_unicode) trace.unicode.push_back(single_unicode);
                trace.font_resource = st.font_resource;
                trace.font_name = st.font_name;
                for (int k = 0; k < 6; ++k) {
                    trace.text_matrix[static_cast<size_t>(k)] = text_matrix_before[k];
                    trace.ctm[static_cast<size_t>(k)] = ctm[k];
                    trace.glyph_matrix[static_cast<size_t>(k)] = m[k];
                }
                trace.tj_adjustments_before = std::move(pending_tj_adjustments);
                pending_tj_adjustments.clear();
                trace.font_size = fs;
                trace.ascender = active_ascender;
                trace.descender = active_descender;
                trace.natural_advance_em = glyph_adv;
                trace.char_spacing = st.char_spacing;
                trace.word_spacing = st.word_spacing;
                trace.horizontal_scaling = st.h_scale;
                trace.text_rise = rise;
                trace.writing_mode = st.wmode;
                trace.text_render_mode = text_render_mode;
                trace.stroke_line_width = current_line_width;
                trace.stroke_miter_limit = current_scene_state.miter_limit;
                trace.rendering_intent = current_scene_state.rendering_intent;
                trace.flatness_tolerance = current_scene_state.flatness_tolerance;
                trace.fill_color = current_fill_color;
                trace.stroke_color = current_stroke_color;
                trace.fill_color_space = current_scene_state.fill_color_space.empty() ? color_space_label(current_fill_space.kind) : current_scene_state.fill_color_space;
                trace.fill_color_components = current_scene_state.fill_color_components;
                trace.stroke_color_space = current_scene_state.stroke_color_space.empty() ? color_space_label(current_stroke_space.kind) : current_scene_state.stroke_color_space;
                trace.stroke_color_components = current_scene_state.stroke_color_components;
                trace.marked_content_tags = current_scene_state.marked_content_tags;
                trace.marked_content_id = current_scene_state.marked_content_id;
                trace.optional_content_name = current_scene_state.optional_content_name;
                trace.optional_content_obj_id = current_scene_state.optional_content_obj_id;
                trace.optional_content_dictionary = current_scene_state.optional_content_dictionary;
                trace.fill_alpha = current_scene_state.fill_alpha;
                trace.stroke_alpha = current_scene_state.stroke_alpha;
                trace.alpha_is_shape = current_scene_state.alpha_is_shape;
                trace.text_knockout = current_scene_state.text_knockout;
                trace.blend_mode = current_scene_state.blend_mode;
                trace.blend_mode_raw = current_scene_state.blend_mode_raw;
                trace.soft_mask_mode = current_scene_state.soft_mask_mode;
                trace.soft_mask_obj_id = current_scene_state.soft_mask_obj_id;
                trace.soft_mask_dictionary = current_scene_state.soft_mask_dictionary;
                trace.soft_mask_transfer_obj_id = current_scene_state.soft_mask_transfer_obj_id;
                trace.soft_mask_background = current_scene_state.soft_mask_background;
                trace.overprint_fill = current_scene_state.overprint_fill;
                trace.overprint_stroke = current_scene_state.overprint_stroke;
                trace.overprint_mode = current_scene_state.overprint_mode;
                trace.has_overprint_fill = current_scene_state.has_overprint_fill;
                trace.has_overprint_stroke = current_scene_state.has_overprint_stroke;
                trace.has_overprint_mode = current_scene_state.has_overprint_mode;
                trace.transparency_group_obj_id = current_scene_state.transparency_group_obj_id;
                trace.transparency_group_color_space = current_scene_state.transparency_group_color_space;
                trace.transparency_group_dictionary = current_scene_state.transparency_group_dictionary;
                trace.transparency_group_isolated = current_scene_state.transparency_group_isolated;
                trace.transparency_group_knockout = current_scene_state.transparency_group_knockout;
                trace.has_transparency_group = current_scene_state.has_transparency_group;
                trace.actual_text = current_scene_state.actual_text;
                trace.word_space = is_word_space;
                trace.clipped = glyph_clipped;
                trace.has_clip_box = clip_has_box;
                trace.clip_box = current_clip_box;
                trace.clip_paths = current_clip_paths;
                const float dx_text = tx * text_matrix_before[0] + ty * text_matrix_before[2];
                const float dy_text = tx * text_matrix_before[1] + ty * text_matrix_before[3];
                trace.advance_x = dx_text * ctm[0] + dy_text * ctm[2];
                trace.advance_y = dx_text * ctm[1] + dy_text * ctm[3];
                {
                    const float x0 = m[4];
                    const float y0 = m[5];
                    const float x1 = x0 + trace.advance_x;
                    const float y1 = y0 + trace.advance_y;
                    Vec2 up;
                    Vec2 down;
                    if (st.wmode == 1) {
                        up = {m[0], m[1]};
                        down = {0.0f, 0.0f};
                    } else {
                        up = {m[2] * active_ascender, m[3] * active_ascender};
                        down = {m[2] * active_descender, m[3] * active_descender};
                    }
                    trace.quad.ul = {x0 + up.x, y0 + up.y};
                    trace.quad.ur = {x1 + up.x, y1 + up.y};
                    trace.quad.ll = {x0 + down.x, y0 + down.y};
                    trace.quad.lr = {x1 + down.x, y1 + down.y};
                    const auto& q = trace.quad;
                    trace.quad_bbox = {
                        (std::min)({q.ul.x, q.ur.x, q.ll.x, q.lr.x}),
                        (std::min)({q.ul.y, q.ur.y, q.ll.y, q.lr.y}),
                        (std::max)({q.ul.x, q.ur.x, q.ll.x, q.lr.x}),
                        (std::max)({q.ul.y, q.ur.y, q.ll.y, q.lr.y})};
                    trace.baseline_end = {x1, y1};
                    const float advance_len = std::hypot(trace.advance_x, trace.advance_y);
                    if (advance_len > 0.0001f) {
                        trace.direction = {trace.advance_x / advance_len,
                                                trace.advance_y / advance_len};
                    } else {
                        const float axis_x = st.wmode == 1 ? -m[2] : m[0];
                        const float axis_y = st.wmode == 1 ? -m[3] : m[1];
                        const float axis_len = std::hypot(axis_x, axis_y);
                        if (axis_len > 0.0001f) {
                            trace.direction = {axis_x / axis_len, axis_y / axis_len};
                        }
                    }
                    trace.has_quad = true;
                }
                extractor.set_source_content_obj_id(current_source_content_obj_id);
                glyph_trace_index = extractor.add_text_trace_glyph(std::move(trace));

            }
            item.trace_index = glyph_trace_index;

            // Type 3 fonts define each glyph as a small PDF graphics program.
            // Execute that CharProc with FontMatrix composed into this glyph's
            // text rendering matrix so the resulting paths land in page space.
            if (!glyph_clipped && text_render_mode != 3 && text_render_mode != 7
                && active_type3_procs) {
                const auto proc_it = active_type3_procs->find(code);
                if (proc_it != active_type3_procs->end() && proc_it->second.decoded &&
                    !proc_it->second.decoded_program.empty()) {
                    float glyph_ctm[6];
                    matrix_multiply(proc_it->second.font_matrix.data(), m, glyph_ctm);
                    const int glyph_source_obj_id = proc_it->second.charproc_object_id > 0
                        ? proc_it->second.charproc_object_id : current_source_content_obj_id;
                    const int previous_active_trace_index = extractor.active_text_trace_index();
                    extractor.set_active_text_trace_index(glyph_trace_index);
                    WinPdfInterpreter::run(proc_it->second.decoded_program,
                                           extractor,
                                           font_unicode_map,
                                           font_width_map,
                                           font_code_bytes_map,
                                           font_codespace_map,
                                           font_matrix_map,
                                           font_vertical_metrics_map,
                                           font_w2_map,
                                           color_space_map,
                                           form_xobject_map,
                                           image_xobject_map,
                                           glyph_ctm,
                                           recursion_depth + 1,
                                           page_mediabox,
                                           clip_has_box ? &current_clip_box : nullptr,
                                           &current_fill_color,
                                           &current_stroke_color,
                                           &current_fill_space,
                                           &current_stroke_space,
                                           &text_render_mode,
                                           &current_line_width,
                                           ext_gstate_map,
                                           &current_scene_state,
                                           &current_clip_paths,
                                           glyph_source_obj_id,
                                           shading_map,
                                           pattern_map,
                                           type3_charproc_map,
                                           image_xobject_prefix);
                    extractor.set_active_text_trace_index(previous_active_trace_index);
                }
            }
            if (stream_glyphs) {
                if (!item.clipped && item.primary != 0) {
                    emit_rune(item.primary, item.adv, item.m, true, item.cid_fallback, item.trace_index);
                    for (size_t si = 1; si < item.unicode_seq.size(); ++si)
                        emit_rune(item.unicode_seq[si], 0.0f, item.m, false, false, item.trace_index);
                }
            } else {
                glyphs.push_back(std::move(item));
            }
        }

        if (stream_glyphs) return;
        
        if (at == nullptr || at->text.empty()) {
            for (const auto& item : glyphs) {
                if (item.clipped || item.primary == 0) continue;
                emit_rune(item.primary, item.adv, item.m, true, item.cid_fallback, item.trace_index);
                for (size_t si = 1; si < item.unicode_seq.size(); ++si) {
                    emit_rune(item.unicode_seq[si], 0.0f, item.m, false, false, item.trace_index);
                }
            }
            return;
        }

        size_t start = 0;
        size_t end = glyphs.size();
        size_t actual_len = at->text.size();
        size_t actual_start = 0;
        size_t actual_end = actual_len;

        for (start = 0; start < glyphs.size(); ++start) {
            if (actual_start >= actual_len || glyphs[start].primary == 0 || glyphs[start].primary != at->text[actual_start]) {
                break;
            }
            actual_start++;
        }

        if (start != 0) {
            for (size_t i = 0; i < start; ++i) {
                if (!glyphs[i].clipped && glyphs[i].primary != 0) emit_rune(glyphs[i].primary, glyphs[i].adv, glyphs[i].m, true, false, glyphs[i].trace_index);
            }
        }

        if (start == glyphs.size()) {
            at->text.erase(at->text.begin(), at->text.begin() + actual_start);
            return;
        }

        for (end = glyphs.size(); end > start; --end) {
            if (actual_end <= actual_start || glyphs[end - 1].primary == 0 || glyphs[end - 1].primary != at->text[actual_end - 1]) {
                break;
            }
            actual_end--;
        }

        for (size_t i = start; i < end; ++i) {
            if (glyphs[i].clipped) continue;

            int rune = -1;
            if (actual_start < actual_end) {
                rune = at->text[actual_start++];
            }

            if (rune != -1) {
                emit_rune(rune, glyphs[i].adv, glyphs[i].m, true, false, glyphs[i].trace_index);
            } else if (glyphs[i].primary != 0) {
                emit_rune(glyphs[i].primary, glyphs[i].adv, glyphs[i].m, false, false, glyphs[i].trace_index);
            }
        }

        if (end == glyphs.size()) {
            at->text.erase(at->text.begin(), at->text.begin() + actual_start);
            return;
        }

        if (actual_start < actual_end) {
            float base_m[6] = {1, 0, 0, 1, 0, 0};
            if (end > 0 && end <= glyphs.size()) {
                copy_matrix(base_m, glyphs[end - 1].m);
                if (st.wmode == 0) {
                    base_m[4] += glyphs[end - 1].adv * base_m[0];
                    base_m[5] += glyphs[end - 1].adv * base_m[1];
                } else {
                    base_m[4] += glyphs[end - 1].adv * base_m[2];
                    base_m[5] += glyphs[end - 1].adv * base_m[3];
                }
            }
            while (actual_start < actual_end) {
                emit_rune(at->text[actual_start++], 0.0f, base_m, false);
            }
        }

        if (end != glyphs.size()) {
            for (size_t i = end; i < glyphs.size(); ++i) {
                if (!glyphs[i].clipped && glyphs[i].primary != 0) emit_rune(glyphs[i].primary, glyphs[i].adv, glyphs[i].m, true, false, glyphs[i].trace_index);
            }
        }

        at->text.clear();
    };


    for (size_t i = 0; i < stream.size();) {
        while (i < stream.size() && is_white(stream[i])) ++i;
        if (i < stream.size() && stream[i] == '%') {
            const size_t comment_start = i;
            while (i < stream.size() && stream[i] != '\r' && stream[i] != '\n') ++i;
            static constexpr char kSourceMarker[] = "%WINNERZ_SCENE_CONTENT_SOURCE_ID";
            const size_t marker_len = sizeof(kSourceMarker) - 1;
            const size_t comment_len = i - comment_start;
            if (comment_len >= marker_len &&
                std::equal(kSourceMarker, kSourceMarker + marker_len,
                           reinterpret_cast<const char*>(stream.data() + comment_start))) {
                size_t p = comment_start + marker_len;
                while (p < i && is_white(stream[p])) ++p;
                int object_id = 0;
                bool have_digits = false;
                while (p < i && stream[p] >= '0' && stream[p] <= '9') {
                    have_digits = true;
                    object_id = object_id * 10 + static_cast<int>(stream[p] - '0');
                    ++p;
                }
                if (have_digits && object_id > 0) current_source_content_obj_id = object_id;
            }
            if (i < stream.size() && stream[i] == '\r') ++i;
            if (i < stream.size() && stream[i] == '\n') ++i;
            extractor.set_source_content_obj_id(current_source_content_obj_id);
            continue;
        }
        if (i >= stream.size()) {
            break;
        }

        PdfToken tok;
        if (parse_operand(stream, i, tok)) {
            operands.push_back(std::move(tok));
            continue;
        }

        if (is_delimiter(stream[i])) {
            ++i;
            continue;
        }

        const size_t operator_offset = i;
        std::string op = parse_operator(stream, i);
        if (op.empty()) {
            ++i;
            continue;
        }

        if (op == "Tj") {
            if (in_text_object && !operands.empty() && operands.back().type == PdfToken::Type::String) {
                emit_text(operands.back().bytes);
            }
        } else if (op == "TJ") {
            if (in_text_object && !operands.empty() && operands.back().type == PdfToken::Type::Array) {
                for (const PdfToken& item : operands.back().items) {
                    if (item.type == PdfToken::Type::String) {
                        emit_text(item.bytes);
                    } else if (item.type == PdfToken::Type::Number) {
                        if (extractor.collect_text_trace)
                            pending_tj_adjustments.push_back(static_cast<float>(item.number));
                        float tadj = static_cast<float>(-item.number * st.font_size * 0.001);
                        if (st.wmode == 0) {
                            const float tx = tadj * (st.h_scale / 100.0f);
                            st.tm[4] += tx * st.tm[0];
                            st.tm[5] += tx * st.tm[1];
                        } else {
                            st.tm[4] += tadj * st.tm[2];
                            st.tm[5] += tadj * st.tm[3];
                        }
                    }
                }
            }
        } else if (op == "BX" || op == "EX" || op == "d0") {
            // Compatibility delimiters and the Type 3 width-only metric op do
            // not produce visible scene objects.
        } else if (op == "d1") {
            // Type 3 glyph metric operator: retain its declared ink bounds as
            // the glyph-local clipping path before executing later CharProc ops.
            bool has_numeric_metric_operands = operands.size() >= 6;
            if (has_numeric_metric_operands) {
                for (size_t k = operands.size() - 6; k < operands.size(); ++k) {
                    if (operands[k].type != PdfToken::Type::Number) {
                        has_numeric_metric_operands = false;
                        break;
                    }
                }
            }
            if (has_numeric_metric_operands) {
                const size_t n = operands.size();
                const float llx = static_cast<float>(operands[n - 4].number);
                const float lly = static_cast<float>(operands[n - 3].number);
                const float urx = static_cast<float>(operands[n - 2].number);
                const float ury = static_cast<float>(operands[n - 1].number);
                const Vec2 p0 = apply_matrix_to_point(ctm, llx, lly);
                const Vec2 p1 = apply_matrix_to_point(ctm, urx, lly);
                const Vec2 p2 = apply_matrix_to_point(ctm, urx, ury);
                const Vec2 p3 = apply_matrix_to_point(ctm, llx, ury);
                WinSceneClipPath glyph_clip;
                glyph_clip.path = {{'M', {p0}}, {'L', {p1}}, {'L', {p2}}, {'L', {p3}}, {'Z', {}}};
                current_clip_paths.push_back(std::move(glyph_clip));
                const Rect glyph_box = {
                    (std::min)({p0.x, p1.x, p2.x, p3.x}),
                    (std::min)({p0.y, p1.y, p2.y, p3.y}),
                    (std::max)({p0.x, p1.x, p2.x, p3.x}),
                    (std::max)({p0.y, p1.y, p2.y, p3.y})};
                if (!clip_has_box) {
                    current_clip_box = glyph_box;
                    clip_has_box = true;
                } else {
                    current_clip_box.x0 = (std::max)(current_clip_box.x0, glyph_box.x0);
                    current_clip_box.y0 = (std::max)(current_clip_box.y0, glyph_box.y0);
                    current_clip_box.x1 = (std::min)(current_clip_box.x1, glyph_box.x1);
                    current_clip_box.y1 = (std::min)(current_clip_box.y1, glyph_box.y1);
                }
            }
        } else if (op == "BI") {
            const size_t dictionary_start = i;
            size_t dictionary_end = i;
            bool found_id = false;
            while (i < stream.size()) {
                skip_ws_and_comments(stream, i);
                if (is_inline_image_id_token(stream, i)) {
                    dictionary_end = i;
                    i += 2;
                    if (i < stream.size() && stream[i] == '\r') {
                        ++i;
                        if (i < stream.size() && stream[i] == '\n') ++i;
                    } else if (i < stream.size() && stream[i] == '\n') {
                        ++i;
                    } else if (i < stream.size() && is_white(stream[i])) {
                        ++i;
                    }
                    found_id = true;
                    break;
                }
                PdfToken ignored;
                if (parse_operand(stream, i, ignored)) continue;
                const std::string ignored_operator = parse_operator(stream, i);
                if (ignored_operator.empty() && i < stream.size()) ++i;
            }

            if (!found_id) {
                extractor.add_scene_operator_diagnostic(
                    "malformed_inline_image", "BI",
                    "Inline image dictionary ended without an ID operator.", operator_offset);
                i = stream.size();
            } else {
                const size_t data_start = i;
                size_t data_end = stream.size();
                size_t ei_end = stream.size();
                while (i + 1 < stream.size()) {
                    if (is_inline_image_ei_token(stream, i)) {
                        data_end = i;
                        ei_end = i + 2;
                        break;
                    }
                    ++i;
                }
                if (data_end == stream.size()) {
                    extractor.add_scene_operator_diagnostic(
                        "malformed_inline_image", "BI",
                        "Inline image data ended without a matching EI operator.", operator_offset);
                    i = stream.size();
                } else {
                    // The whitespace immediately before EI is the token separator,
                    // not part of the encoded image sample bytes.
                    if (data_end > data_start && is_white(stream[data_end - 1])) {
                        const uint8_t last = stream[data_end - 1];
                        --data_end;
                        if (last == '\n' && data_end > data_start && stream[data_end - 1] == '\r') --data_end;
                    }
                    const std::string raw_dict(reinterpret_cast<const char*>(stream.data() + dictionary_start),
                                               dictionary_end - dictionary_start);
                    const std::string wrapped_dict = "<< " + raw_dict + " >>";
                    const auto entries = parse_pdf_dict_entries(wrapped_dict);
                    auto inline_int = [&](const char* key, int fallback) {
                        const auto it = entries.find(key);
                        if (it == entries.end()) return fallback;
                        float value = static_cast<float>(fallback);
                        if (!parse_float_token_strict(it->second, value) || !std::isfinite(value)) return fallback;
                        return static_cast<int>(std::lround(value));
                    };
                    auto inline_name = [&](const char* key) {
                        const auto it = entries.find(key);
                        if (it == entries.end()) return std::string();
                        std::string value = trim_copy(it->second);
                        if (!value.empty() && value.front() == '/') value.erase(value.begin());
                        return value;
                    };
                    std::vector<uint8_t> encoded;
                    if (data_end > data_start) {
                        encoded.assign(stream.begin() + static_cast<std::ptrdiff_t>(data_start),
                                       stream.begin() + static_cast<std::ptrdiff_t>(data_end));
                    }
                    const Vec2 p0 = apply_matrix_to_point(ctm, 0, 0);
                    const Vec2 p1 = apply_matrix_to_point(ctm, 1, 0);
                    const Vec2 p2 = apply_matrix_to_point(ctm, 1, 1);
                    const Vec2 p3 = apply_matrix_to_point(ctm, 0, 1);
                    const Rect bbox = {
                        std::min({p0.x, p1.x, p2.x, p3.x}), std::min({p0.y, p1.y, p2.y, p3.y}),
                        std::max({p0.x, p1.x, p2.x, p3.x}), std::max({p0.y, p1.y, p2.y, p3.y})};
                    const std::string filter_raw = [&]() {
                        const auto it = entries.find("F");
                        return it == entries.end() ? std::string() : trim_copy(it->second);
                    }();
                    extractor.set_source_content_obj_id(current_source_content_obj_id);
                    extractor.add_scene_inline_image(
                        bbox, ctm, clip_has_box, current_clip_box, current_clip_paths, current_scene_state,
                        wrapped_dict, std::move(encoded), inline_int("W", 0), inline_int("H", 0),
                        inline_int("BPC", 0), inline_name("CS"), filter_raw);
                    i = ei_end;
                }
            }
        } else if (op == "BT") {
            in_text_object = true;
            set_identity(st.tm);
            set_identity(st.tlm);
            active_bidi = 0;
            extractor.hint_new_text_obj();
        } else if (op == "q") {
            GraphicsStateSnapshot snap;
            snap.ctm = {ctm[0], ctm[1], ctm[2], ctm[3], ctm[4], ctm[5]};
            snap.has_clip = clip_has_box;
            snap.clip = current_clip_box;
            snap.text_state = st;
            snap.font_map = active_font_map;
            snap.width_map = active_width_map;
            snap.w2_map = active_w2_map;
            snap.codespace_ranges = active_codespace_ranges;
            snap.code_bytes = active_code_bytes;
            snap.default_advance = active_default_advance;
            snap.is_italic = active_is_italic;
            snap.is_bold = active_is_bold;
            snap.is_serif = active_is_serif;
            snap.is_mono = active_is_mono;
            snap.ascender = active_ascender;
            snap.descender = active_descender;
            snap.bidi = active_bidi;
            snap.fill_color = current_fill_color;
            snap.stroke_color = current_stroke_color;
            snap.fill_space = current_fill_space;
            snap.stroke_space = current_stroke_space;
            snap.render_mode = text_render_mode;
            snap.line_width = current_line_width;
            snap.scene_state = current_scene_state;
            snap.clip_paths = current_clip_paths;
            gstate_stack.push_back(snap);
        } else if (op == "Q") {
            if (!gstate_stack.empty()) {
                GraphicsStateSnapshot top = gstate_stack.back();
                gstate_stack.pop_back();
                for (int k = 0; k < 6; ++k) {
                    ctm[k] = top.ctm[k];
                }
                clip_has_box = top.has_clip;
                current_clip_box = top.clip;
                st = std::move(top.text_state);
                active_font_map = top.font_map;
                active_width_map = top.width_map;
                active_w2_map = top.w2_map;
                active_codespace_ranges = top.codespace_ranges;
                active_code_bytes = top.code_bytes;
                active_default_advance = top.default_advance;
                active_is_italic = top.is_italic;
                active_is_bold = top.is_bold;
                active_is_serif = top.is_serif;
                active_is_mono = top.is_mono;
                active_ascender = top.ascender;
                active_descender = top.descender;
                active_bidi = top.bidi;
                current_fill_color = top.fill_color;
                current_stroke_color = top.stroke_color;
                current_fill_space = top.fill_space;
                current_stroke_space = top.stroke_space;
                text_render_mode = top.render_mode;
                current_line_width = top.line_width;
                current_scene_state = std::move(top.scene_state);
                current_clip_paths = std::move(top.clip_paths);
            }
        } else if (op == "cm") {
            if (operands.size() >= 6) {
                bool ok = true;
                float m2[6];
                for (int k = 0; k < 6; ++k) {
                    const PdfToken& t = operands[operands.size() - 6 + k];
                    if (t.type != PdfToken::Type::Number) {
                        ok = false;
                        break;
                    }
                    m2[k] = static_cast<float>(t.number);
                }
                if (ok) {
                    float out[6];
                    matrix_multiply(m2, ctm, out);
                    for (int k = 0; k < 6; ++k) {
                        ctm[k] = out[k];
                    }
                }
            }
        } else if (op == "m") {
            if (operands.size() >= 2) {
                const PdfToken& x = operands[operands.size() - 2];
                const PdfToken& y = operands[operands.size() - 1];
                if (x.type == PdfToken::Type::Number && y.type == PdfToken::Type::Number) {
                    Vec2 p = apply_matrix_to_point(ctm, static_cast<float>(x.number), static_cast<float>(y.number));
                    add_path_point(p);
                    add_scene_path_segment('M', {p});
                    path_current = p;
                    path_subpath_start = p;
                    path_has_current = true;
                }
            }
        } else if (op == "l") {
            if (operands.size() >= 2) {
                const PdfToken& x = operands[operands.size() - 2];
                const PdfToken& y = operands[operands.size() - 1];
                if (x.type == PdfToken::Type::Number && y.type == PdfToken::Type::Number) {
                    Vec2 p = apply_matrix_to_point(ctm, static_cast<float>(x.number), static_cast<float>(y.number));
                    add_path_point(p);
                    add_scene_path_segment('L', {p});
                    path_current = p;
                    path_has_current = true;
                }
            }
        } else if (op == "c") {
            if (operands.size() >= 6) {
                const PdfToken& x1 = operands[operands.size() - 6];
                const PdfToken& y1 = operands[operands.size() - 5];
                const PdfToken& x2 = operands[operands.size() - 4];
                const PdfToken& y2 = operands[operands.size() - 3];
                const PdfToken& x3 = operands[operands.size() - 2];
                const PdfToken& y3 = operands[operands.size() - 1];
                if (x1.type == PdfToken::Type::Number && y1.type == PdfToken::Type::Number &&
                    x2.type == PdfToken::Type::Number && y2.type == PdfToken::Type::Number &&
                    x3.type == PdfToken::Type::Number && y3.type == PdfToken::Type::Number) {
                    Vec2 p1 = apply_matrix_to_point(ctm, static_cast<float>(x1.number), static_cast<float>(y1.number));
                    Vec2 p2 = apply_matrix_to_point(ctm, static_cast<float>(x2.number), static_cast<float>(y2.number));
                    Vec2 p3 = apply_matrix_to_point(ctm, static_cast<float>(x3.number), static_cast<float>(y3.number));
                    add_path_point(p1);
                    add_path_point(p2);
                    add_path_point(p3);
                    add_scene_path_segment('C', {p1, p2, p3});
                    path_current = p3;
                    path_has_current = true;
                }
            }
        } else if (op == "v") {
            if (operands.size() >= 4) {
                const PdfToken& x2 = operands[operands.size() - 4];
                const PdfToken& y2 = operands[operands.size() - 3];
                const PdfToken& x3 = operands[operands.size() - 2];
                const PdfToken& y3 = operands[operands.size() - 1];
                if (x2.type == PdfToken::Type::Number && y2.type == PdfToken::Type::Number &&
                    x3.type == PdfToken::Type::Number && y3.type == PdfToken::Type::Number) {
                    if (!path_has_current) {
                        extractor.add_scene_operator_diagnostic(
                            "invalid_path_state", "v",
                            "The v path operator requires a current point established by a preceding path operator.",
                            operator_offset);
                    } else {
                        const Vec2 p1 = path_current;
                        Vec2 p2 = apply_matrix_to_point(ctm, static_cast<float>(x2.number), static_cast<float>(y2.number));
                        Vec2 p3 = apply_matrix_to_point(ctm, static_cast<float>(x3.number), static_cast<float>(y3.number));
                        add_path_point(p2);
                        add_path_point(p3);
                        add_scene_path_segment('C', {p1, p2, p3});
                        path_current = p3;
                    }
                }
            }
        } else if (op == "y") {
            if (operands.size() >= 4) {
                const PdfToken& x1 = operands[operands.size() - 4];
                const PdfToken& y1 = operands[operands.size() - 3];
                const PdfToken& x3 = operands[operands.size() - 2];
                const PdfToken& y3 = operands[operands.size() - 1];
                if (x1.type == PdfToken::Type::Number && y1.type == PdfToken::Type::Number &&
                    x3.type == PdfToken::Type::Number && y3.type == PdfToken::Type::Number) {
                    Vec2 p1 = apply_matrix_to_point(ctm, static_cast<float>(x1.number), static_cast<float>(y1.number));
                    Vec2 p3 = apply_matrix_to_point(ctm, static_cast<float>(x3.number), static_cast<float>(y3.number));
                    add_path_point(p1);
                    add_path_point(p3);
                    add_scene_path_segment('C', {p1, p3, p3});
                    path_current = p3;
                    path_has_current = true;
                }
            }
        } else if (op == "h") {
            if (path_has_current) {
                add_path_point(path_subpath_start);
                add_scene_path_segment('Z', {});
                path_current = path_subpath_start;
            }
        } else if (op == "re") {
            if (operands.size() >= 4) {
                const PdfToken& x = operands[operands.size() - 4];
                const PdfToken& y = operands[operands.size() - 3];
                const PdfToken& w = operands[operands.size() - 2];
                const PdfToken& h = operands[operands.size() - 1];
                if (x.type == PdfToken::Type::Number && y.type == PdfToken::Type::Number &&
                    w.type == PdfToken::Type::Number && h.type == PdfToken::Type::Number) {
                    const float xf = static_cast<float>(x.number);
                    const float yf = static_cast<float>(y.number);
                    const float wf = static_cast<float>(w.number);
                    const float hf = static_cast<float>(h.number);

                    Vec2 p0 = apply_matrix_to_point(ctm, xf, yf);
                    Vec2 p1 = apply_matrix_to_point(ctm, xf + wf, yf);
                    Vec2 p2 = apply_matrix_to_point(ctm, xf + wf, yf + hf);
                    Vec2 p3 = apply_matrix_to_point(ctm, xf, yf + hf);
                    add_path_point(p0);
                    add_path_point(p1);
                    add_path_point(p2);
                    add_path_point(p3);
                    add_scene_path_segment('M', {p0});
                    add_scene_path_segment('L', {p1});
                    add_scene_path_segment('L', {p2});
                    add_scene_path_segment('L', {p3});
                    add_scene_path_segment('Z', {});
                    path_current = p0;
                    path_subpath_start = p0;
                    path_has_current = true;
                }
            }
        } else if (op == "W" || op == "W*") {
            pending_clip = true;
            pending_clip_even_odd = op == "W*";
        } else if (op == "S" || op == "s" || op == "f" || op == "F" || op == "f*" ||
                   op == "B" || op == "B*" || op == "b" || op == "b*" || op == "n") {
            const bool do_stroke = op == "S" || op == "s" || op == "B" || op == "B*" || op == "b" || op == "b*";
            const bool do_fill = op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" || op == "b" || op == "b*";
            if (path_has_bbox && do_fill && current_fill_space.kind == WinColorSpaceKind::Pattern) {
                extractor.add_scene_operator_diagnostic(
                    "pattern_fill_source_only", op,
                    "Pattern fill is preserved as source metadata; pattern cells are not expanded into rendered scene paths.",
                    operator_offset);
            }
            if (path_has_bbox && do_stroke && current_stroke_space.kind == WinColorSpaceKind::Pattern) {
                extractor.add_scene_operator_diagnostic(
                    "pattern_stroke_source_only", op,
                    "Pattern stroke is preserved as source metadata; pattern cells are not expanded into rendered scene paths.",
                    operator_offset);
            }
            if (path_has_bbox && (do_stroke || do_fill)) {
                // PDF's close-and-paint operators implicitly close each open
                // subpath. Preserve that closure in the scene path as well.
                if ((op == "s" || op == "b" || op == "b*") && path_has_current &&
                    (path_current.x != path_subpath_start.x || path_current.y != path_subpath_start.y)) {
                    add_scene_path_segment('Z', {});
                }
                if (current_fill_space.kind != WinColorSpaceKind::Pattern) {
                    capture_pattern_paint(current_fill_space, {}, true);
                }
                if (current_stroke_space.kind != WinColorSpaceKind::Pattern) {
                    capture_pattern_paint(current_stroke_space, {}, false);
                }
                extractor.set_source_content_obj_id(current_source_content_obj_id);
                extractor.add_scene_path(path_bbox, scene_path, op, do_fill, do_stroke,
                                         op == "f*" || op == "B*" || op == "b*",
                                         current_fill_color, current_stroke_color,
                                         current_line_width, true, clip_has_box, current_clip_box,
                                         current_clip_paths, current_scene_state, ctm);
            }
            consume_current_path();
        } else if (op == "Do") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Name) {
                const std::string& xobj_name = operands.back().name;
                bool handled_as_xobject = false;
                
                // 1. Try to find it in image_xobject_map
                bool handled_as_image = false;
                if (image_xobject_map) {
                    const auto iit = image_xobject_map->find(
                        image_xobject_prefix.empty() ? xobj_name : image_xobject_prefix + xobj_name);
                    if (iit != image_xobject_map->end()) {
                        handled_as_image = true;
                        handled_as_xobject = true;
                        
                        // Extract image bounds from CTM
                        // The image is mapped to the unit square [0,0] to [1,1] before CTM
                        Vec2 p0 = apply_matrix_to_point(ctm, 0, 0);
                        Vec2 p1 = apply_matrix_to_point(ctm, 1, 0);
                        Vec2 p2 = apply_matrix_to_point(ctm, 1, 1);
                        Vec2 p3 = apply_matrix_to_point(ctm, 0, 1);
                        
                        float min_x = std::min({p0.x, p1.x, p2.x, p3.x});
                        float max_x = std::max({p0.x, p1.x, p2.x, p3.x});
                        float min_y = std::min({p0.y, p1.y, p2.y, p3.y});
                        float max_y = std::max({p0.y, p1.y, p2.y, p3.y});
                        
                        Rect bbox = {min_x, min_y, max_x, max_y};
                        
                        WinImageXObject resolved_image;
                        const WinImageXObject* image = &iit->second;
                        if (image->load_stream) {
                            resolved_image = *image;
                            resolved_image.load_stream(resolved_image);
                            resolved_image.load_stream = {};
                            image = &resolved_image;
                        }
                        extractor.set_source_content_obj_id(current_source_content_obj_id);
                        extractor.add_scene_image(xobj_name, *image, bbox, ctm,
                                                  clip_has_box, current_clip_box,
                                                  current_clip_paths, current_scene_state);
                        extractor.add_image(bbox, *image);
                    }
                }
                
                // 2. Try to find it in form_xobject_map
                if (!handled_as_image && form_xobject_map) {
                    auto fit = form_xobject_map->find(xobj_name);
                    if (fit != form_xobject_map->end() && fit->second.stream_ptr && !fit->second.stream_ptr->empty()) {
                        handled_as_xobject = true;
                        float form_ctm[6];
                        matrix_multiply(fit->second.matrix.data(), ctm, form_ctm);
                        std::vector<WinSceneClipPath> form_clip_paths = current_clip_paths;
                        bool form_has_clip_box = clip_has_box;
                        Rect form_clip_box = current_clip_box;
                        if (fit->second.has_bbox) {
                            const auto& b = fit->second.bbox;
                            const Vec2 p0 = apply_matrix_to_point(form_ctm, b[0], b[1]);
                            const Vec2 p1 = apply_matrix_to_point(form_ctm, b[2], b[1]);
                            const Vec2 p2 = apply_matrix_to_point(form_ctm, b[2], b[3]);
                            const Vec2 p3 = apply_matrix_to_point(form_ctm, b[0], b[3]);
                            WinSceneClipPath form_bbox_clip;
                            form_bbox_clip.path = {
                                {'M', {p0}}, {'L', {p1}}, {'L', {p2}}, {'L', {p3}}, {'Z', {}}
                            };
                            form_clip_paths.push_back(std::move(form_bbox_clip));
                            const float bx0 = std::min({p0.x, p1.x, p2.x, p3.x});
                            const float by0 = std::min({p0.y, p1.y, p2.y, p3.y});
                            const float bx1 = std::max({p0.x, p1.x, p2.x, p3.x});
                            const float by1 = std::max({p0.y, p1.y, p2.y, p3.y});
                            if (!form_has_clip_box) {
                                form_clip_box = {bx0, by0, bx1, by1};
                                form_has_clip_box = true;
                            } else {
                                form_clip_box.x0 = std::max(form_clip_box.x0, bx0);
                                form_clip_box.y0 = std::max(form_clip_box.y0, by0);
                                form_clip_box.x1 = std::min(form_clip_box.x1, bx1);
                                form_clip_box.y1 = std::min(form_clip_box.y1, by1);
                            }
                        }
                        WinSceneGraphicsState form_scene_state = current_scene_state;
                        if (fit->second.is_transparency_group) {
                            form_scene_state.transparency_group_obj_id = fit->second.obj_id;
                            form_scene_state.transparency_group_color_space = fit->second.transparency_group_color_space;
                            form_scene_state.transparency_group_dictionary = fit->second.transparency_group_dictionary;
                            form_scene_state.transparency_group_isolated = fit->second.transparency_group_isolated;
                            form_scene_state.transparency_group_knockout = fit->second.transparency_group_knockout;
                            form_scene_state.has_transparency_group = true;
                        }
                        const std::string child_image_xobject_prefix =
                            fit->second.inherit_image_xobject_prefix
                                ? image_xobject_prefix
                                : image_xobject_prefix + xobj_name + "_";
                        const auto child_form_xobject_map = fit->second.children
                            ? std::shared_ptr<const WinFormXObjectMap>(fit->second.children)
                            : form_xobject_map;
                        const int scene_invocation_id = extractor.begin_scene_invocation(
                            fit->second.is_transparency_group ? "transparency_form_xobject" : "form_xobject",
                            xobj_name, fit->second.obj_id, current_source_content_obj_id, form_ctm);
                        WinPdfInterpreter::run(*(fit->second.stream_ptr),
                                               extractor,
                                               fit->second.font_unicode_map,
                                               fit->second.font_width_map,
                                               fit->second.font_code_bytes_map,
                                               fit->second.font_codespace_map,
                                               fit->second.font_matrix_map,
                                               fit->second.font_vertical_metrics_map,
                                               fit->second.font_w2_map,
                                               fit->second.color_space_map,
                                               child_form_xobject_map,
                                               image_xobject_map,
                                               form_ctm,
                                               recursion_depth + 1,
                                               page_mediabox,
                                               form_has_clip_box ? &form_clip_box : nullptr,
                                               &current_fill_color,
                                               &current_stroke_color,
                                               &current_fill_space,
                                               &current_stroke_space,
                                               &text_render_mode,
                                               &current_line_width,
                                               &fit->second.ext_gstate_map,
                                               &form_scene_state,
                                               &form_clip_paths,
                                               fit->second.obj_id,
                                               &fit->second.shading_map,
                                               &fit->second.pattern_map,
                                               &fit->second.type3_charproc_map,
                                               child_image_xobject_prefix);
                        extractor.end_scene_invocation(scene_invocation_id);
                    }
                }
                if (!handled_as_xobject) {
                    extractor.add_scene_operator_diagnostic(
                        "unresolved_xobject", "Do",
                        "The XObject resource was not found or its stream could not be interpreted.",
                        operator_offset, xobj_name);
                }
            } else {
                extractor.add_scene_operator_diagnostic(
                    "malformed_operator_operands", "Do",
                    "Do requires a named XObject resource operand.", operator_offset);
            }
        } else if (op == "BDC") {
            ActualTextState* active = active_actualtext();
            if (active != nullptr && !active->text.empty()) {
                flush_remaining_actualtext(active->text, 0.0f);
            }

            ActualTextState state;
            state.text = decode_actualtext_from_operands(operands);
            begin_marked_content(operands, state);
            actual_text_stack.push_back(std::move(state));
        } else if (op == "BMC") {
            ActualTextState state;
            begin_marked_content(operands, state);
            actual_text_stack.push_back(std::move(state));
        } else if (op == "DP") {
            ActualTextState* active = active_actualtext();
            if (active != nullptr && !active->text.empty()) {
                flush_remaining_actualtext(active->text, 0.0f);
            }

            std::vector<int> point_actualtext = decode_actualtext_from_operands(operands);
            if (!point_actualtext.empty()) {
                flush_remaining_actualtext(point_actualtext, 0.0f);
            }
        } else if (op == "MP") {
            // Marked-content points have no text payload for this extractor path.
        } else if (op == "EMC") {
            if (!actual_text_stack.empty()) {
                ActualTextState state = std::move(actual_text_stack.back());
                actual_text_stack.pop_back();
                end_marked_content(state);

                if (!state.text.empty()) {
                    flush_remaining_actualtext(state.text, 0.0f);
                }
            }
        } else if (op == "ET") {
            in_text_object = false;
        } else if (op == "Tf") {
            if (operands.size() >= 2) {
                const PdfToken& font = operands[operands.size() - 2];
                const PdfToken& size = operands[operands.size() - 1];
                if (font.type == PdfToken::Type::Name && size.type == PdfToken::Type::Number) {
                    st.font_resource = font.name;
                    st.font_name = font.name;
                    st.font_size = static_cast<float>(size.number);
                    active_font_map  = nullptr;
                    active_width_map = nullptr;
                    active_codespace_ranges = nullptr;
                    active_code_bytes = 1;
                    active_default_advance = 0.55f;
                    active_is_italic = false;
                    active_is_bold = false;
                    active_is_serif = true;
                    active_is_mono = false;
                    active_ascender = 0.8f;
                    active_descender = -0.2f;
                    active_w2_map = nullptr;
                    st.wmode = 0;

                    std::string real_base_font_name = "";

                    const std::string lower_font = to_lower_ascii(normalize_pdf_font_name(st.font_name));
                    if (lower_font.find("bold") != std::string::npos ||
                        lower_font.find("black") != std::string::npos ||
                        lower_font.find("heavy") != std::string::npos ||
                        lower_font.find("demi") != std::string::npos) {
                        active_is_bold = true;
                    }

                    auto mit = font_matrix_map.find(st.font_name);
                    if (mit != font_matrix_map.end()) {
                        active_is_italic = std::fabs(mit->second[2]) > 0.0001f;
                    }

                    auto cbit = font_code_bytes_map.find(st.font_name);
                    if (cbit != font_code_bytes_map.end() && cbit->second > 0) {
                        active_code_bytes = cbit->second;
                    }

                    auto csit = font_codespace_map.find(st.font_name);
                    if (csit != font_codespace_map.end() && !csit->second->empty()) {
                        active_codespace_ranges = csit->second.get();
                        for (const auto& r : *active_codespace_ranges) {
                            if (r.nbytes > active_code_bytes) {
                                active_code_bytes = r.nbytes;
                            }
                        }
                    }

                    auto fit = font_unicode_map.find(st.font_name);
                    if (fit != font_unicode_map.end()) {
                        active_font_map = fit->second.get();
                    }

                    auto vit = font_vertical_metrics_map.find(st.font_name);
                    if (vit != font_vertical_metrics_map.end()) {
                        active_ascender = vit->second.ascender;
                        active_descender = vit->second.descender;
                        active_is_bold = vit->second.is_bold;
                        active_is_italic = vit->second.is_italic;
                        active_is_serif = vit->second.is_serif;
                        active_is_mono = vit->second.is_mono;
                        st.wmode = vit->second.wmode;
                        if (!vit->second.base_font.empty()) {
                            real_base_font_name = vit->second.base_font;
                        }
                    }

                    auto wit = font_width_map.find(st.font_name);
                    if (wit != font_width_map.end()) {
                        active_width_map = wit->second.get();
                        auto def_it = wit->second->find(-1);
                        if (def_it != wit->second->end()) {
                            active_default_advance = def_it->second;
                        } else {
                            active_default_advance = 0.55f;
                        }

                        auto italic_it = wit->second->find(-2);
                        if (italic_it != wit->second->end() && italic_it->second > 0.0f) {
                            active_is_italic = true;
                        }

                        auto bold_it = wit->second->find(-3);
                        if (bold_it != wit->second->end() && bold_it->second > 0.0f) {
                            active_is_bold = true;
                        }
                    }

                    auto w2it = font_w2_map.find(st.font_name);
                    if (w2it != font_w2_map.end()) {
                        active_w2_map = w2it->second.get();
                    }

                    if (!real_base_font_name.empty()) {
                        st.font_name = real_base_font_name;
                    }

                }
            }
        } else if (op == "Tc") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                st.char_spacing = static_cast<float>(operands.back().number);
            }
        } else if (op == "Tw") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                st.word_spacing = static_cast<float>(operands.back().number);
            }
        } else if (op == "Tz") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                st.h_scale = static_cast<float>(operands.back().number);
            }
        } else if (op == "TL") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                st.leading = static_cast<float>(operands.back().number);
            }
        } else if (op == "Ts") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                st.text_rise = static_cast<float>(operands.back().number);
            }
        } else if (op == "Tr") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                int mode = static_cast<int>(std::lround(operands.back().number));
                if (mode < 0) mode = 0;
                if (mode > 7) mode = 7;
                text_render_mode = mode;
                if (mode >= 4) {
                    extractor.add_scene_operator_diagnostic(
                        "text_clip_outline_source_only", "Tr",
                        "Text clipping render mode is preserved on glyph records, but glyph outline paths are not added to the page clip stack.",
                        operator_offset);
                }
            }
        } else if (op == "w") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                const float width = static_cast<float>(operands.back().number);
                if (std::isfinite(width) && width >= 0.0f) {
                    current_line_width = width;
                    current_scene_state.line_width = width;
                }
            }
        } else if (op == "J" || op == "j") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                const int value = static_cast<int>(std::lround(operands.back().number));
                if (value >= 0 && value <= 2) {
                    if (op == "J") current_scene_state.line_cap = value;
                    else current_scene_state.line_join = value;
                }
            }
        } else if (op == "M") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                const float value = static_cast<float>(operands.back().number);
                if (std::isfinite(value) && value >= 1.0f) current_scene_state.miter_limit = value;
            }
        } else if (op == "ri") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Name) {
                const std::string& intent = operands.back().name;
                if (intent == "AbsoluteColorimetric" || intent == "RelativeColorimetric" ||
                    intent == "Saturation" || intent == "Perceptual") {
                    current_scene_state.rendering_intent = intent;
                }
            }
        } else if (op == "i") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number &&
                std::isfinite(operands.back().number)) {
                current_scene_state.flatness_tolerance = std::clamp(
                    static_cast<float>(operands.back().number), 0.0f, 100.0f);
            }
        } else if (op == "d") {
            if (operands.size() >= 2 && operands[operands.size() - 2].type == PdfToken::Type::Array &&
                operands.back().type == PdfToken::Type::Number) {
                std::vector<float> dashes;
                bool valid = true;
                for (const auto& value : operands[operands.size() - 2].items) {
                    if (value.type != PdfToken::Type::Number || !std::isfinite(value.number) || value.number < 0.0) {
                        valid = false;
                        break;
                    }
                    dashes.push_back(static_cast<float>(value.number));
                }
                const float phase = static_cast<float>(operands.back().number);
                if (valid && std::isfinite(phase)) {
                    current_scene_state.dashes = std::move(dashes);
                    current_scene_state.dash_phase = phase;
                }
            }
        } else if (op == "gs") {
            if (ext_gstate_map != nullptr && !operands.empty() && operands.back().type == PdfToken::Type::Name) {
                const auto found = ext_gstate_map->find(operands.back().name);
                if (found != ext_gstate_map->end()) {
                    const auto& state = found->second;
                    if (state.has_fill_alpha) current_scene_state.fill_alpha = state.fill_alpha;
                    if (state.has_stroke_alpha) current_scene_state.stroke_alpha = state.stroke_alpha;
                    if (state.has_alpha_is_shape) current_scene_state.alpha_is_shape = state.alpha_is_shape;
                    if (state.has_text_knockout) current_scene_state.text_knockout = state.text_knockout;
                    if (state.has_blend_mode) {
                        current_scene_state.blend_mode = state.blend_mode;
                        current_scene_state.blend_mode_raw = state.blend_mode_raw;
                    }
                    if (state.has_soft_mask) {
                        current_scene_state.soft_mask_mode = state.soft_mask_mode;
                        current_scene_state.soft_mask_obj_id = state.soft_mask_obj_id;
                        current_scene_state.soft_mask_dictionary = state.soft_mask_dictionary;
                        current_scene_state.soft_mask_transfer_obj_id = state.soft_mask_transfer_obj_id;
                        current_scene_state.soft_mask_background = state.soft_mask_background;
                    }
                    if (state.has_overprint_fill) current_scene_state.overprint_fill = state.overprint_fill;
                    if (state.has_overprint_stroke) current_scene_state.overprint_stroke = state.overprint_stroke;
                    if (state.has_overprint_mode) current_scene_state.overprint_mode = state.overprint_mode;
                    if (state.has_overprint_fill) current_scene_state.has_overprint_fill = true;
                    if (state.has_overprint_stroke) current_scene_state.has_overprint_stroke = true;
                    if (state.has_overprint_mode) current_scene_state.has_overprint_mode = true;
                    if (state.has_rendering_intent) current_scene_state.rendering_intent = state.rendering_intent;
                    if (state.has_flatness_tolerance) current_scene_state.flatness_tolerance = state.flatness_tolerance;
                    if (state.has_line_cap) current_scene_state.line_cap = state.line_cap;
                    if (state.has_line_join) current_scene_state.line_join = state.line_join;
                    if (state.has_miter_limit) current_scene_state.miter_limit = state.miter_limit;
                    if (state.has_line_width) {
                        current_line_width = state.line_width;
                        current_scene_state.line_width = state.line_width;
                    }
                    if (state.has_dash_pattern) {
                        current_scene_state.dashes = state.dashes;
                        current_scene_state.dash_phase = state.dash_phase;
                    }
                }
            }
        } else if (op == "cs") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Name) {
                current_fill_space = resolve_named_color_space(operands.back().name, current_fill_space);
                current_scene_state.fill_color_space = operands.back().name;
                current_scene_state.fill_color_components.clear();
                capture_pattern_paint(current_fill_space, {}, true);
            }
        } else if (op == "CS") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Name) {
                current_stroke_space = resolve_named_color_space(operands.back().name, current_stroke_space);
                current_scene_state.stroke_color_space = operands.back().name;
                current_scene_state.stroke_color_components.clear();
                capture_pattern_paint(current_stroke_space, {}, false);
            }
        } else if (op == "sc" || op == "scn") {
            apply_color_operands(current_fill_space, operands, current_fill_color);
            capture_color_components(current_fill_space, operands, true);
            capture_pattern_paint(current_fill_space, operands, true);
        } else if (op == "SC" || op == "SCN") {
            apply_color_operands(current_stroke_space, operands, current_stroke_color);
            capture_color_components(current_stroke_space, operands, false);
            capture_pattern_paint(current_stroke_space, operands, false);
        } else if (op == "g") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                current_fill_color = rgb_from_gray(static_cast<float>(operands.back().number));
                current_fill_space = make_colorspace_def(WinColorSpaceKind::DeviceGray, 1);
                current_scene_state.fill_color_space = "DeviceGray";
                current_scene_state.fill_color_components = {static_cast<float>(operands.back().number)};
            }
        } else if (op == "G") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Number) {
                current_stroke_color = rgb_from_gray(static_cast<float>(operands.back().number));
                current_stroke_space = make_colorspace_def(WinColorSpaceKind::DeviceGray, 1);
                current_scene_state.stroke_color_space = "DeviceGray";
                current_scene_state.stroke_color_components = {static_cast<float>(operands.back().number)};
            }
        } else if (op == "rg") {
            if (operands.size() >= 3) {
                const PdfToken& r = operands[operands.size() - 3];
                const PdfToken& g = operands[operands.size() - 2];
                const PdfToken& b = operands[operands.size() - 1];
                if (r.type == PdfToken::Type::Number && g.type == PdfToken::Type::Number && b.type == PdfToken::Type::Number) {
                    current_fill_color = (to_u8(static_cast<float>(r.number)) << 16) |
                                         (to_u8(static_cast<float>(g.number)) << 8) |
                                         to_u8(static_cast<float>(b.number));
                    current_fill_space = make_colorspace_def(WinColorSpaceKind::DeviceRGB, 3);
                    current_scene_state.fill_color_space = "DeviceRGB";
                    current_scene_state.fill_color_components = {static_cast<float>(r.number), static_cast<float>(g.number), static_cast<float>(b.number)};
                }
            }
        } else if (op == "RG") {
            if (operands.size() >= 3) {
                const PdfToken& r = operands[operands.size() - 3];
                const PdfToken& g = operands[operands.size() - 2];
                const PdfToken& b = operands[operands.size() - 1];
                if (r.type == PdfToken::Type::Number && g.type == PdfToken::Type::Number && b.type == PdfToken::Type::Number) {
                    current_stroke_color = (to_u8(static_cast<float>(r.number)) << 16) |
                                           (to_u8(static_cast<float>(g.number)) << 8) |
                                           to_u8(static_cast<float>(b.number));
                    current_stroke_space = make_colorspace_def(WinColorSpaceKind::DeviceRGB, 3);
                    current_scene_state.stroke_color_space = "DeviceRGB";
                    current_scene_state.stroke_color_components = {static_cast<float>(r.number), static_cast<float>(g.number), static_cast<float>(b.number)};
                }
            }
        } else if (op == "k") {
            if (operands.size() >= 4) {
                const PdfToken& c = operands[operands.size() - 4];
                const PdfToken& m = operands[operands.size() - 3];
                const PdfToken& y = operands[operands.size() - 2];
                const PdfToken& k = operands[operands.size() - 1];
                if (c.type == PdfToken::Type::Number && m.type == PdfToken::Type::Number && y.type == PdfToken::Type::Number && k.type == PdfToken::Type::Number) {
                    current_fill_color = rgb_from_cmyk(
                        static_cast<float>(c.number),
                        static_cast<float>(m.number),
                        static_cast<float>(y.number),
                        static_cast<float>(k.number));
                    current_fill_space = make_colorspace_def(WinColorSpaceKind::DeviceCMYK, 4);
                    current_scene_state.fill_color_space = "DeviceCMYK";
                    current_scene_state.fill_color_components = {static_cast<float>(c.number), static_cast<float>(m.number), static_cast<float>(y.number), static_cast<float>(k.number)};
                }
            }
        } else if (op == "K") {
            if (operands.size() >= 4) {
                const PdfToken& c = operands[operands.size() - 4];
                const PdfToken& m = operands[operands.size() - 3];
                const PdfToken& y = operands[operands.size() - 2];
                const PdfToken& k = operands[operands.size() - 1];
                if (c.type == PdfToken::Type::Number && m.type == PdfToken::Type::Number && y.type == PdfToken::Type::Number && k.type == PdfToken::Type::Number) {
                    current_stroke_color = rgb_from_cmyk(
                        static_cast<float>(c.number),
                        static_cast<float>(m.number),
                        static_cast<float>(y.number),
                        static_cast<float>(k.number));
                    current_stroke_space = make_colorspace_def(WinColorSpaceKind::DeviceCMYK, 4);
                    current_scene_state.stroke_color_space = "DeviceCMYK";
                    current_scene_state.stroke_color_components = {static_cast<float>(c.number), static_cast<float>(m.number), static_cast<float>(y.number), static_cast<float>(k.number)};
                }
            }
        } else if (op == "sh") {
            if (!operands.empty() && operands.back().type == PdfToken::Type::Name) {
                const std::string& name = operands.back().name;
                const WinPagePaintResource* resource = nullptr;
                if (shading_map != nullptr) {
                    const auto found = shading_map->find(name);
                    if (found != shading_map->end()) resource = &found->second;
                }
                const Rect bounds = clip_has_box ? current_clip_box :
                    (page_mediabox != nullptr ? *page_mediabox : Rect{0, 0, 0, 0});
                std::vector<uint8_t> raw_stream;
                if (resource != nullptr && resource->stream) raw_stream = *resource->stream;
                extractor.set_source_content_obj_id(current_source_content_obj_id);
                extractor.add_scene_resource("shading", name,
                    resource != nullptr ? resource->obj_id : -1,
                    bounds, ctm, clip_has_box, current_clip_box,
                    current_clip_paths, current_scene_state,
                    resource != nullptr ? resource->dictionary : std::string(),
                    std::move(raw_stream));
                extractor.add_scene_operator_diagnostic(
                    resource != nullptr ? "shading_source_only" : "unresolved_shading",
                    "sh",
                    resource != nullptr
                        ? "Shading resource metadata is preserved; its color function is not rasterized into scene primitives."
                        : "The named Shading resource could not be resolved.",
                    operator_offset, name);
            } else {
                extractor.add_scene_operator_diagnostic(
                    "malformed_operator_operands", "sh",
                    "sh requires a named Shading resource operand.", operator_offset);
            }
        } else if (op == "Tm") {
            if (operands.size() >= 6) {
                bool ok = true;
                float m[6];
                for (int k = 0; k < 6; ++k) {
                    const PdfToken& t = operands[operands.size() - 6 + k];
                    if (t.type != PdfToken::Type::Number) {
                        ok = false;
                        break;
                    }
                    m[k] = static_cast<float>(t.number);
                }
                if (ok) {
                    for (int k = 0; k < 6; ++k) {
                        st.tm[k] = m[k];
                        st.tlm[k] = m[k];
                    }
                }
            }
        } else if (op == "Td") {
            if (operands.size() >= 2) {
                const PdfToken& tx = operands[operands.size() - 2];
                const PdfToken& ty = operands[operands.size() - 1];
                if (tx.type == PdfToken::Type::Number && ty.type == PdfToken::Type::Number) {
                    move_text_position(st, static_cast<float>(tx.number), static_cast<float>(ty.number));
                }
            }
        } else if (op == "TD") {
            if (operands.size() >= 2) {
                const PdfToken& tx = operands[operands.size() - 2];
                const PdfToken& ty = operands[operands.size() - 1];
                if (tx.type == PdfToken::Type::Number && ty.type == PdfToken::Type::Number) {
                    st.leading = -static_cast<float>(ty.number);
                    move_text_position(st, static_cast<float>(tx.number), static_cast<float>(ty.number));
                }
            }
        } else if (op == "T*") {
            move_text_position(st, 0.0f, -st.leading);
        } else if (op == "'") {
            move_text_position(st, 0.0f, -st.leading);
            if (in_text_object && !operands.empty() && operands.back().type == PdfToken::Type::String) {
                emit_text(operands.back().bytes);
            }
        } else if (op == "\"") {
            if (operands.size() >= 3) {
                const PdfToken& aw = operands[operands.size() - 3];
                const PdfToken& ac = operands[operands.size() - 2];
                const PdfToken& text = operands[operands.size() - 1];
                if (aw.type == PdfToken::Type::Number && ac.type == PdfToken::Type::Number) {
                    st.word_spacing = static_cast<float>(aw.number);
                    st.char_spacing = static_cast<float>(ac.number);
                    move_text_position(st, 0.0f, -st.leading);
                    if (in_text_object && text.type == PdfToken::Type::String) {
                        emit_text(text.bytes);
                    }
                }
            }
        } else {
            extractor.add_scene_operator_diagnostic(
                "unhandled_operator", op,
                "No get_page_scene handler is registered for this content-stream operator.",
                operator_offset);
        }

        operands.clear();
    }

    while (!actual_text_stack.empty()) {
        ActualTextState state = std::move(actual_text_stack.back());
        actual_text_stack.pop_back();
        if (!state.text.empty()) {
            flush_remaining_actualtext(state.text, 0.0f);
        }
        end_marked_content(state);
    }
}
