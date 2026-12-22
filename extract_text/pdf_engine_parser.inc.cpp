std::shared_ptr<WinPdfDocument> WinPdfDocument::open_from_memory(const std::vector<uint8_t>& data) {
    auto doc = std::make_shared<WinPdfDocument>();
    doc->data_ = data;
    doc->file_view_ = std::string_view(
        reinterpret_cast<const char*>(doc->data_.data()), doc->data_.size());

    doc->parse_xref();

    const std::string_view sv = doc->file_view_;
    if (doc->root_id <= 0) {
        const size_t last_trailer = sv.rfind("trailer");
        if (last_trailer != std::string_view::npos) {
            doc->root_id = parse_ref_id_after_key(
                std::string(sv.substr(last_trailer)), "/Root");
        }
    }
    if (doc->root_id <= 0) {
        doc->root_id = parse_ref_id_after_key(std::string(sv), "/Root");
    }
    if (doc->root_id > 0) {
        doc->find_pages();
    }
    if (doc->page_ids.empty()) {
        doc->build_fallback_pages_from_streams();
    }
    return doc;
}

std::shared_ptr<WinPdfDocument> WinPdfDocument::open(const std::string& path) {
    auto doc = std::make_shared<WinPdfDocument>();

    doc->mapped_file_ = MappedFile(path);

    if (!doc->mapped_file_.ok()) {
#if defined(_WIN32) || defined(_WIN64)
        int size_w = ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        std::wstring wpath(size_w, 0);
        ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], size_w);
        wpath.resize(size_w > 0 ? size_w - 1 : 0);
        std::ifstream file(path.c_str(), std::ios::binary | std::ios::ate);
#else
        std::ifstream file(path, std::ios::binary | std::ios::ate);
#endif
        if (!file.is_open()) {
            return nullptr;
        }
        const size_t size = static_cast<size_t>(file.tellg());
        doc->data_.resize(size);
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(doc->data_.data()),
                  static_cast<std::streamsize>(size));
        doc->file_view_ = std::string_view(
            reinterpret_cast<const char*>(doc->data_.data()), size);
    } else {
        doc->file_view_ = doc->mapped_file_.view();
    }

    doc->parse_xref();

    const std::string_view sv = doc->file_view_;
    if (doc->root_id <= 0) {
        const size_t last_trailer = sv.rfind("trailer");
        if (last_trailer != std::string_view::npos) {
            doc->root_id = parse_ref_id_after_key(
                std::string(sv.substr(last_trailer)), "/Root");
        }
    }
    if (doc->root_id <= 0) {
        doc->root_id = parse_ref_id_after_key(std::string(sv), "/Root");
    }

    if (doc->root_id > 0) {
        doc->find_pages();
    }

    if (doc->page_ids.empty()) {
        doc->build_fallback_pages_from_streams();
    }
    return doc;
}

void WinPdfDocument::find_pages() {
    page_ids.clear();
    if (root_id <= 0) {
        return;
    }

    WinPdfObject root_obj = read_obj(root_id);
    int pages_id = parse_ref_id_after_key(root_obj.dict, "/Pages");
    if (pages_id > 0) {
        collect_page_nodes(pages_id);
    }
}

void WinPdfDocument::build_fallback_pages_from_streams() {
    fallback_content_ids.clear();

    for (const auto& kv : xref) {
        int obj_id = kv.first;
        WinPdfObject obj = read_obj(obj_id);
        if (!obj.is_stream || obj.stream.empty()) {
            continue;
        }

        std::vector<uint8_t> bytes = decode_stream_data(obj.stream, obj.dict, this);
        if (bytes.empty()) {
            bytes = obj.stream;
        }

        if (looks_like_text_content_stream(bytes)) {
            fallback_content_ids.push_back(obj_id);
        }
    }
}

void WinPdfDocument::collect_page_nodes(int node_id) {
    if (node_id <= 0) {
        return;
    }

    WinPdfObject node = read_obj(node_id);
    if (node.dict.empty()) {
        return;
    }

    if (is_page_object(node.dict)) {
        page_ids.push_back(node_id);
        return;
    }

    std::vector<int> kids = parse_ref_array_after_key(node.dict, "/Kids");
    for (int kid : kids) {
        collect_page_nodes(kid);
    }
}

int WinPdfDocument::count_pages() const {
    if (!page_ids.empty()) {
        return static_cast<int>(page_ids.size());
    }
    return static_cast<int>(fallback_content_ids.size());
}

std::vector<uint8_t> WinPdfDocument::get_page_content(int page_idx) {
    return get_page_content_impl(page_idx, false);
}

std::vector<uint8_t> WinPdfDocument::get_page_content_with_sources(int page_idx) {
    return get_page_content_impl(page_idx, true);
}

const std::string& WinPdfDocument::get_page_resources_dictionary(int page_idx) {
    static const std::string empty_resources;
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached = cached_page_resources_dicts.find(page_idx);
    if (cached != cached_page_resources_dicts.end()) return cached->second;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size())) return empty_resources;

    std::string resources_dict;
    int node_id = page_ids[page_idx];
    std::unordered_set<int> visited;
    while (node_id > 0 && resources_dict.empty()) {
        if (!visited.insert(node_id).second) break;
        const WinPdfObject node = read_obj(node_id);
        const int resources_ref = parse_ref_id_after_key(node.dict, "/Resources");
        if (resources_ref > 0) {
            const WinPdfObject resources = read_obj(resources_ref);
            resources_dict = !resources.dict.empty()
                ? resources.dict : extract_first_dict_fragment(resources.body);
        }
        if (resources_dict.empty()) {
            extract_inline_dict_after_key(node.dict, "/Resources", resources_dict);
        }
        if (resources_dict.empty()) node_id = parse_ref_id_after_key(node.dict, "/Parent");
    }

    const auto inserted = cached_page_resources_dicts.emplace(page_idx, std::move(resources_dict));
    return inserted.first->second;
}

std::vector<uint8_t> WinPdfDocument::get_page_content_impl(int page_idx, bool include_source_markers) {
    if (page_idx < 0) {
        return {};
    }

    if (!page_ids.empty()) {
        if (page_idx >= static_cast<int>(page_ids.size())) {
            return {};
        }

        WinPdfObject page_obj = read_obj(page_ids[page_idx]);
        std::vector<int> content_refs = parse_ref_array_after_key(page_obj.dict, "/Contents");
        if (content_refs.empty()) {
            int single_ref = parse_ref_id_after_key(page_obj.dict, "/Contents");
            if (single_ref > 0) {
                content_refs.push_back(single_ref);
            }
        }

        auto parse_array_refs = [&](const std::string& text) {
            std::vector<int> out;
            size_t arr_start = text.find('[');
            size_t arr_end = text.find(']', arr_start == std::string::npos ? 0 : arr_start);
            if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start + 1) {
                return out;
            }

            const std::string refs_text = text.substr(arr_start + 1, arr_end - arr_start - 1);
            const char* p = refs_text.c_str();
            while (*p) {
                int id = 0;
                int gen = 0;
                char r = 0;
                int consumed = 0;
                if (!wz_parse_xref_line_3(p, id, gen, r, consumed) || consumed <= 0) {
                    break;
                }
                if (r == 'R' && id > 0) {
                    out.push_back(id);
                }
                p += consumed;
            }

            return out;
        };

        std::vector<int> resolved_content_refs;
        std::set<int> content_guard;
        std::function<void(int)> resolve_content_ref = [&](int obj_id) {
            if (obj_id <= 0 || content_guard.find(obj_id) != content_guard.end()) {
                return;
            }
            content_guard.insert(obj_id);

            WinPdfObject content = read_obj(obj_id);
            if (content.is_stream) {
                resolved_content_refs.push_back(obj_id);
                return;
            }

            std::vector<int> nested_refs = parse_array_refs(content.body);
            if (nested_refs.empty()) {
                nested_refs = parse_array_refs(content.dict);
            }
            for (int nested_id : nested_refs) {
                resolve_content_ref(nested_id);
            }
        };

        for (int obj_id : content_refs) {
            resolve_content_ref(obj_id);
        }

        std::vector<uint8_t> merged;
        for (int obj_id : resolved_content_refs) {
            WinPdfObject content = read_obj(obj_id);
            if (!content.is_stream || content.stream.empty()) {
                continue;
            }

            std::vector<uint8_t> bytes = decode_stream_data(content.stream, content.dict, this);
            if (bytes.empty()) {
                bytes = content.stream;
            }

            if (include_source_markers) {
                const std::string marker = "%WINNERZ_SCENE_CONTENT_SOURCE_ID " + std::to_string(obj_id) + "\n";
                merged.insert(merged.end(), marker.begin(), marker.end());
            }

            merged.insert(merged.end(), bytes.begin(), bytes.end());
            merged.push_back('\n');
        }

        return merged;
    }

    if (page_idx >= static_cast<int>(fallback_content_ids.size())) {
        return {};
    }

    WinPdfObject content = read_obj(fallback_content_ids[page_idx]);
    if (!content.is_stream || content.stream.empty()) {
        return {};
    }

    std::vector<uint8_t> decoded = decode_stream_data(content.stream, content.dict, this);
    if (!decoded.empty()) {
        if (include_source_markers) {
            const std::string marker = "%WINNERZ_SCENE_CONTENT_SOURCE_ID " +
                                       std::to_string(fallback_content_ids[page_idx]) + "\n";
            decoded.insert(decoded.begin(), marker.begin(), marker.end());
        }
        return decoded;
    }
    if (include_source_markers) {
        const std::string marker = "%WINNERZ_SCENE_CONTENT_SOURCE_ID " +
                                   std::to_string(fallback_content_ids[page_idx]) + "\n";
        std::vector<uint8_t> out(marker.begin(), marker.end());
        out.insert(out.end(), content.stream.begin(), content.stream.end());
        return out;
    }
    return content.stream;
}


std::vector<uint8_t> WinPdfDocument::save_multiple_pages_content_incremental_to_bytes(
        const std::map<int, std::vector<uint8_t>>& pages_streams,
        const std::map<int, std::vector<uint8_t>>& updated_xobjects) {
    if (pages_streams.empty() || page_ids.empty()) {
        return {};
    }
    if (file_view_.empty()) {
        return {};
    }

    std::string raw(file_view_.data(), file_view_.size());

    auto find_prev_startxref = [&](const std::string& src) -> long {
        size_t pos = src.rfind("startxref");
        while (pos != std::string::npos) {
            size_t p = pos + 9;
            while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
            char* end_ptr = nullptr;
            long v = wz_strtol(src.c_str() + p, &end_ptr, 10);
            if (end_ptr != src.c_str() + p && v >= 0) return v;
            if (pos == 0) break;
            pos = src.rfind("startxref", pos - 1);
        }
        return -1;
    };

    auto replace_contents_entry = [&](const std::string& dict, const std::string& new_ref) {
        auto append_at_end = [&](const std::string& src) {
            std::string out = src;
            size_t dict_end = out.rfind(">>");
            if (dict_end == std::string::npos) return out;
            out.insert(dict_end, " /Contents " + new_ref + " ");
            return out;
        };

        size_t key_pos = std::string::npos;
        size_t search_pos = 0;
        while (search_pos < dict.size()) {
            size_t found = dict.find("/Contents", search_pos);
            if (found == std::string::npos) break;
            const size_t after = found + 9;
            const char c = (after < dict.size()) ? dict[after] : ' ';
            if (after >= dict.size() || std::isspace(static_cast<unsigned char>(c)) ||
                c == '[' || c == '<' || c == '/' || std::isdigit(static_cast<unsigned char>(c))) {
                key_pos = found;
                break;
            }
            search_pos = after;
        }

        if (key_pos == std::string::npos) return append_at_end(dict);

        size_t value_start = key_pos + 9;
        while (value_start < dict.size() && std::isspace(static_cast<unsigned char>(dict[value_start]))) ++value_start;
        size_t value_end = value_start;

        if (value_start < dict.size() && dict[value_start] == '[') {
            int depth = 0;
            for (size_t i = value_start; i < dict.size(); ++i) {
                if (dict[i] == '[') ++depth;
                else if (dict[i] == ']') {
                    --depth;
                    if (depth == 0) { value_end = i + 1; break; }
                }
            }
        }

        if (value_end == value_start) {
            const char* p = dict.c_str() + value_start;
            char* e1 = nullptr;
            long v1 = wz_strtol(p, &e1, 10);
            if (e1 != p && v1 > 0) {
                char* e2 = nullptr;
                long v2 = wz_strtol(e1, &e2, 10);
                if (e2 != e1 && v2 >= 0) {
                    while (*e2 && std::isspace(static_cast<unsigned char>(*e2))) ++e2;
                    if (*e2 == 'R') {
                        ++e2;
                        value_end = static_cast<size_t>(e2 - dict.c_str());
                    }
                }
            }
        }

        if (value_end == value_start) {
            while (value_end < dict.size() && !std::isspace(static_cast<unsigned char>(dict[value_end])) &&
                   dict[value_end] != '/' && dict[value_end] != '>') {
                ++value_end;
            }
        }

        if (value_end <= value_start) return append_at_end(dict);

        std::string out = dict;
        out.replace(value_start, value_end - value_start, new_ref);
        return out;
    };

    if (root_id <= 0) {
        size_t last_trailer = raw.rfind("trailer");
        if (last_trailer != std::string::npos) {
            root_id = parse_ref_id_after_key(raw.substr(last_trailer), "/Root");
        }
        if (root_id <= 0) root_id = parse_ref_id_after_key(raw, "/Root");
    }

    const long prev_startxref = find_prev_startxref(raw);
    if (prev_startxref < 0 || root_id <= 0) return {};

    build_objstm_index();

    int max_obj_id = 0;
    for (const auto& kv : xref) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (const auto& kv : objstm_lookup) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (int pid : page_ids) max_obj_id = (std::max)(max_obj_id, pid);
    max_obj_id = (std::max)(max_obj_id, root_id);

    std::string out;
    out.reserve(raw.size() + pages_streams.size() * 500000);
    out = raw;
    if (!out.empty() && out.back() != '\n' && out.back() != '\r') out.push_back('\n');

    struct XrefEntry { int id; size_t offset; };
    std::vector<XrefEntry> changed;

    int current_new_id = max_obj_id + 1;

    for (const auto& kv : pages_streams) {
        int page_idx = kv.first;
        const auto& decoded_stream = kv.second;

        if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size())) continue;
        WinPdfObject page_obj = read_obj(page_ids[page_idx]);
        if (page_obj.id <= 0 || page_obj.dict.empty()) continue;

        const int new_stream_id = current_new_id++;
        const std::string new_ref = std::to_string(new_stream_id) + " 0 R";
        const std::string updated_page_dict = replace_contents_entry(page_obj.dict, new_ref);

        const size_t stream_offset = out.size();
        out += std::to_string(new_stream_id) + " 0 obj\n<< /Length " + std::to_string(decoded_stream.size()) + " >>\nstream\n";
        if (!decoded_stream.empty()) out.append(reinterpret_cast<const char*>(decoded_stream.data()), decoded_stream.size());
        if (decoded_stream.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "endstream\nendobj\n";

        const size_t page_offset = out.size();
        out += std::to_string(page_obj.id) + " " + std::to_string(page_obj.gen) + " obj\n";
        out += updated_page_dict;
        if (updated_page_dict.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "endobj\n";

        changed.push_back({page_obj.id, page_offset});
        changed.push_back({new_stream_id, stream_offset});
    }

    for (const auto& kv : updated_xobjects) {
        int xobj_id = kv.first;
        const auto& raw_stream = kv.second;

        WinPdfObject xobj = read_obj(xobj_id);
        if (xobj.id <= 0 || xobj.dict.empty()) continue;

        // Strip old /Length and /Filter
        std::string new_dict = xobj.dict;
        auto remove_key = [&](const std::string& key) {
            size_t pos = new_dict.find(key);
            if (pos != std::string::npos) {
                size_t end_pos = pos + key.size();
                while (end_pos < new_dict.size() && std::isspace(static_cast<unsigned char>(new_dict[end_pos]))) ++end_pos;
                if (end_pos < new_dict.size() && new_dict[end_pos] == '[') {
                    int depth = 0;
                    for (; end_pos < new_dict.size(); ++end_pos) {
                        if (new_dict[end_pos] == '[') depth++;
                        else if (new_dict[end_pos] == ']') {
                            depth--;
                            if (depth == 0) { end_pos++; break; }
                        }
                    }
                } else {
                    if (end_pos < new_dict.size() && new_dict[end_pos] == '/') ++end_pos;
                    while (end_pos < new_dict.size() && !std::isspace(static_cast<unsigned char>(new_dict[end_pos])) && new_dict[end_pos] != '/' && new_dict[end_pos] != '>' && new_dict[end_pos] != '<' && new_dict[end_pos] != '[') ++end_pos;
                    // Handle indirect reference values such as "/Length 60 0 R".
                    size_t ref_pos = end_pos;
                    while (ref_pos < new_dict.size() && std::isspace(static_cast<unsigned char>(new_dict[ref_pos]))) ++ref_pos;
                    size_t gen_start = ref_pos;
                    while (ref_pos < new_dict.size() && std::isdigit(static_cast<unsigned char>(new_dict[ref_pos]))) ++ref_pos;
                    if (ref_pos > gen_start) {
                        size_t r_pos = ref_pos;
                        while (r_pos < new_dict.size() && std::isspace(static_cast<unsigned char>(new_dict[r_pos]))) ++r_pos;
                        if (r_pos < new_dict.size() && new_dict[r_pos] == 'R') {
                            const size_t after_r = r_pos + 1;
                            if (after_r >= new_dict.size() || std::isspace(static_cast<unsigned char>(new_dict[after_r])) ||
                                new_dict[after_r] == '/' || new_dict[after_r] == '>' || new_dict[after_r] == '<' ||
                                new_dict[after_r] == '[' || new_dict[after_r] == ']') {
                                end_pos = after_r;
                            }
                        }
                    }
                }
                new_dict.erase(pos, end_pos - pos);
            }
        };
        remove_key("/Length");
        remove_key("/Filter");

        auto compressed = raw_stream; // Uncompressed fallback
        
        size_t dict_end = new_dict.rfind(">>");
        if (dict_end != std::string::npos) {
            new_dict.insert(dict_end, " /Length " + std::to_string(compressed.size()) + " ");
        }

        const size_t xobj_offset = out.size();
        out += std::to_string(xobj.id) + " " + std::to_string(xobj.gen) + " obj\n";
        out += new_dict;
        if (new_dict.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "stream\n";
        if (!compressed.empty()) out.append(reinterpret_cast<const char*>(compressed.data()), compressed.size());
        if (compressed.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "endstream\nendobj\n";

        changed.push_back({xobj.id, xobj_offset});
    }

    if (changed.empty()) return {};

    std::sort(changed.begin(), changed.end(), [](const XrefEntry& a, const XrefEntry& b) { return a.id < b.id; });

    const size_t xref_offset = out.size();
    out += "xref\n";
    size_t i = 0;
    while (i < changed.size()) {
        size_t j = i + 1;
        while (j < changed.size() && changed[j].id == changed[j - 1].id + 1) ++j;
        out += std::to_string(changed[i].id) + " " + std::to_string(j - i) + "\n";
        for (size_t k = i; k < j; ++k) {
            char entry[64];
            std::snprintf(entry, sizeof(entry), "%010llu 00000 n \n", static_cast<unsigned long long>(changed[k].offset));
            out += entry;
        }
        i = j;
    }

    const int size_value = current_new_id;
    out += "trailer\n<< /Size " + std::to_string(size_value) + " /Root " + std::to_string(root_id) +
           " 0 R /Prev " + std::to_string(prev_startxref) + " >>\nstartxref\n" +
           std::to_string(xref_offset) + "\n%%EOF\n";

    return std::vector<uint8_t>(out.begin(), out.end());
}

bool WinPdfDocument::save_multiple_pages_content_incremental(
        const std::map<int, std::vector<uint8_t>>& pages_streams,
        const std::string& output_path,
        const std::map<int, std::vector<uint8_t>>& updated_xobjects) {
    std::vector<uint8_t> new_data = save_multiple_pages_content_incremental_to_bytes(pages_streams, updated_xobjects);
    if (pages_streams.empty() || page_ids.empty()) {
        return false;
    }
    if (output_path.empty() || file_view_.empty()) {
        return false;
    }

    std::string raw(file_view_.data(), file_view_.size());

    auto find_prev_startxref = [&](const std::string& src) -> long {
        size_t pos = src.rfind("startxref");
        while (pos != std::string::npos) {
            size_t p = pos + 9;
            while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
            char* end_ptr = nullptr;
            long v = wz_strtol(src.c_str() + p, &end_ptr, 10);
            if (end_ptr != src.c_str() + p && v >= 0) return v;
            if (pos == 0) break;
            pos = src.rfind("startxref", pos - 1);
        }
        return -1;
    };

    auto replace_contents_entry = [&](const std::string& dict, const std::string& new_ref) {
        auto append_at_end = [&](const std::string& src) {
            std::string out = src;
            size_t dict_end = out.rfind(">>");
            if (dict_end == std::string::npos) return out;
            out.insert(dict_end, " /Contents " + new_ref + " ");
            return out;
        };

        size_t key_pos = std::string::npos;
        size_t search_pos = 0;
        while (search_pos < dict.size()) {
            size_t found = dict.find("/Contents", search_pos);
            if (found == std::string::npos) break;
            const size_t after = found + 9;
            const char c = (after < dict.size()) ? dict[after] : ' ';
            if (after >= dict.size() || std::isspace(static_cast<unsigned char>(c)) ||
                c == '[' || c == '<' || c == '/' || std::isdigit(static_cast<unsigned char>(c))) {
                key_pos = found;
                break;
            }
            search_pos = after;
        }

        if (key_pos == std::string::npos) return append_at_end(dict);

        size_t value_start = key_pos + 9;
        while (value_start < dict.size() && std::isspace(static_cast<unsigned char>(dict[value_start]))) ++value_start;
        size_t value_end = value_start;

        if (value_start < dict.size() && dict[value_start] == '[') {
            int depth = 0;
            for (size_t i = value_start; i < dict.size(); ++i) {
                if (dict[i] == '[') ++depth;
                else if (dict[i] == ']') {
                    --depth;
                    if (depth == 0) { value_end = i + 1; break; }
                }
            }
        }

        if (value_end == value_start) {
            const char* p = dict.c_str() + value_start;
            char* e1 = nullptr;
            long v1 = wz_strtol(p, &e1, 10);
            if (e1 != p && v1 > 0) {
                char* e2 = nullptr;
                long v2 = wz_strtol(e1, &e2, 10);
                if (e2 != e1 && v2 >= 0) {
                    while (*e2 && std::isspace(static_cast<unsigned char>(*e2))) ++e2;
                    if (*e2 == 'R') {
                        ++e2;
                        value_end = static_cast<size_t>(e2 - dict.c_str());
                    }
                }
            }
        }

        if (value_end == value_start) {
            while (value_end < dict.size() && !std::isspace(static_cast<unsigned char>(dict[value_end])) &&
                   dict[value_end] != '/' && dict[value_end] != '>') {
                ++value_end;
            }
        }

        if (value_end <= value_start) return append_at_end(dict);

        std::string out = dict;
        out.replace(value_start, value_end - value_start, new_ref);
        return out;
    };

    if (root_id <= 0) {
        size_t last_trailer = raw.rfind("trailer");
        if (last_trailer != std::string::npos) {
            root_id = parse_ref_id_after_key(raw.substr(last_trailer), "/Root");
        }
        if (root_id <= 0) root_id = parse_ref_id_after_key(raw, "/Root");
    }

    const long prev_startxref = find_prev_startxref(raw);
    if (prev_startxref < 0 || root_id <= 0) return false;

    build_objstm_index();

    int max_obj_id = 0;
    for (const auto& kv : xref) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (const auto& kv : objstm_lookup) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (int pid : page_ids) max_obj_id = (std::max)(max_obj_id, pid);
    max_obj_id = (std::max)(max_obj_id, root_id);

    std::string out = raw;
    if (!out.empty() && out.back() != '\n' && out.back() != '\r') out.push_back('\n');

    struct XrefEntry { int id; size_t offset; };
    std::vector<XrefEntry> changed;

    int current_new_id = max_obj_id + 1;

    for (const auto& kv : pages_streams) {
        int page_idx = kv.first;
        const auto& decoded_stream = kv.second;

        if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size())) continue;
        WinPdfObject page_obj = read_obj(page_ids[page_idx]);
        if (page_obj.id <= 0 || page_obj.dict.empty()) continue;

        const int new_stream_id = current_new_id++;
        const std::string new_ref = std::to_string(new_stream_id) + " 0 R";
        const std::string updated_page_dict = replace_contents_entry(page_obj.dict, new_ref);

        const size_t stream_offset = out.size();
        out += std::to_string(new_stream_id) + " 0 obj\n<< /Length " + std::to_string(decoded_stream.size()) + " >>\nstream\n";
        if (!decoded_stream.empty()) out.append(reinterpret_cast<const char*>(decoded_stream.data()), decoded_stream.size());
        if (decoded_stream.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "endstream\nendobj\n";

        const size_t page_offset = out.size();
        out += std::to_string(page_obj.id) + " " + std::to_string(page_obj.gen) + " obj\n";
        out += updated_page_dict;
        if (updated_page_dict.empty() || (out.back() != '\n' && out.back() != '\r')) out.push_back('\n');
        out += "endobj\n";

        changed.push_back({page_obj.id, page_offset});
        changed.push_back({new_stream_id, stream_offset});
    }

    if (changed.empty()) return false;

    std::sort(changed.begin(), changed.end(), [](const XrefEntry& a, const XrefEntry& b) { return a.id < b.id; });

    const size_t xref_offset = out.size();
    out += "xref\n";
    size_t i = 0;
    while (i < changed.size()) {
        size_t j = i + 1;
        while (j < changed.size() && changed[j].id == changed[j - 1].id + 1) ++j;
        out += std::to_string(changed[i].id) + " " + std::to_string(j - i) + "\n";
        for (size_t k = i; k < j; ++k) {
            char entry[64];
            std::snprintf(entry, sizeof(entry), "%010llu 00000 n \n", static_cast<unsigned long long>(changed[k].offset));
            out += entry;
        }
        i = j;
    }

    const int size_value = current_new_id;
    out += "trailer\n<< /Size " + std::to_string(size_value) + " /Root " + std::to_string(root_id) +
           " 0 R /Prev " + std::to_string(prev_startxref) + " >>\nstartxref\n" +
           std::to_string(xref_offset) + "\n%%EOF\n";

    std::ofstream file(output_path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) return false;
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
    return file.good();
}

int WinPdfDocument::get_max_obj_id() {
    if (root_id <= 0) {
        std::string raw(file_view_.data(), file_view_.size());
        size_t last_trailer = raw.rfind("trailer");
        if (last_trailer != std::string::npos) {
            root_id = parse_ref_id_after_key(raw.substr(last_trailer), "/Root");
        }
        if (root_id <= 0) root_id = parse_ref_id_after_key(raw, "/Root");
    }
    build_objstm_index();
    int max_obj_id = 0;
    for (const auto& kv : xref) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (const auto& kv : objstm_lookup) max_obj_id = (std::max)(max_obj_id, kv.first);
    for (int pid : page_ids) max_obj_id = (std::max)(max_obj_id, pid);
    max_obj_id = (std::max)(max_obj_id, root_id);
    return max_obj_id;
}
static std::string format_pdf_current_date() {
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
#if defined(_WIN32) || defined(_WIN64)
    gmtime_s(&tm_buf, &now);
#else
    gmtime_r(&now, &tm_buf);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "D:%04d%02d%02d%02d%02d%02dZ",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    return std::string(buf);
}

static std::string remove_pdf_dict_entry(const std::string& dict, const std::string& key) {
    std::string res;
    res.reserve(dict.size());
    size_t i = 0;
    while (i < dict.size()) {
        // Skip literal string (...)
        if (dict[i] == '(') {
            int depth = 0;
            while (i < dict.size()) {
                if (dict[i] == '\\' && i + 1 < dict.size()) {
                    res += dict[i++];
                    res += dict[i++];
                    continue;
                }
                if (dict[i] == '(') depth++;
                else if (dict[i] == ')') {
                    depth--;
                    res += dict[i++];
                    if (depth <= 0) break;
                    continue;
                }
                res += dict[i++];
            }
            continue;
        }
        // Skip hex string <...> (not <<)
        if (dict[i] == '<') {
            if (i + 1 < dict.size() && dict[i + 1] == '<') {
                res += "<<";
                i += 2;
                continue;
            }
            while (i < dict.size()) {
                res += dict[i++];
                if (dict[i - 1] == '>') break;
            }
            continue;
        }
        // Check key match at dictionary level
        if (dict[i] == '/') {
            if (dict.compare(i, key.size(), key) == 0) {
                size_t after_key = i + key.size();
                char next_c = (after_key < dict.size()) ? dict[after_key] : ' ';
                if (std::isspace(static_cast<unsigned char>(next_c)) || next_c == '/' ||
                    next_c == '(' || next_c == '<' || next_c == '[' || next_c == '>' || next_c == '%') {
                    // Match found: skip key and its value
                    size_t p = after_key;
                    while (p < dict.size() && std::isspace(static_cast<unsigned char>(dict[p]))) p++;
                    if (p < dict.size()) {
                        if (dict[p] == '(') {
                            int d = 0;
                            while (p < dict.size()) {
                                if (dict[p] == '\\' && p + 1 < dict.size()) { p += 2; continue; }
                                if (dict[p] == '(') d++;
                                else if (dict[p] == ')') { d--; if (d <= 0) { p++; break; } }
                                p++;
                            }
                        } else if (dict[p] == '<') {
                            if (p + 1 < dict.size() && dict[p + 1] == '<') {
                                int d = 0;
                                while (p + 1 < dict.size()) {
                                    if (dict[p] == '<' && dict[p + 1] == '<') { d++; p += 2; }
                                    else if (dict[p] == '>' && dict[p + 1] == '>') { d--; p += 2; if (d <= 0) break; }
                                    else p++;
                                }
                            } else {
                                while (p < dict.size() && dict[p] != '>') p++;
                                if (p < dict.size()) p++;
                            }
                        } else if (dict[p] == '[') {
                            int d = 0;
                            while (p < dict.size()) {
                                if (dict[p] == '[') d++;
                                else if (dict[p] == ']') { d--; if (d <= 0) { p++; break; } }
                                p++;
                            }
                        } else {
                            char* end_ptr = nullptr;
                            long obj_num = wz_strtol(dict.c_str() + p, &end_ptr, 10);
                            bool is_ref = false;
                            if (end_ptr != dict.c_str() + p) {
                                size_t p2 = end_ptr - dict.c_str();
                                while (p2 < dict.size() && std::isspace(static_cast<unsigned char>(dict[p2]))) p2++;
                                char* end_ptr2 = nullptr;
                                long gen_num = wz_strtol(dict.c_str() + p2, &end_ptr2, 10);
                                if (end_ptr2 != dict.c_str() + p2) {
                                    size_t p3 = end_ptr2 - dict.c_str();
                                    while (p3 < dict.size() && std::isspace(static_cast<unsigned char>(dict[p3]))) p3++;
                                    if (p3 < dict.size() && dict[p3] == 'R') {
                                        p = p3 + 1;
                                        is_ref = true;
                                    }
                                }
                            }
                            if (!is_ref) {
                                while (p < dict.size() && !std::isspace(static_cast<unsigned char>(dict[p])) &&
                                       dict[p] != '/' && dict[p] != '>') {
                                    p++;
                                }
                            }
                        }
                    }
                    i = p;
                    continue;
                }
            }
        }
        res += dict[i++];
    }
    return res;
}


std::vector<uint8_t> WinPdfDocument::save_incremental_update(
        const std::map<int, std::string>& updated_objects,
        const std::map<int, std::string>& new_objects) {
    
    if (file_view_.empty()) return {};
    std::string raw(file_view_.data(), file_view_.size());

    auto find_prev_startxref = [&](const std::string& src) -> long {
        // PDF 1.7 spec 7.5.5: Search in last 4096 bytes for %%EOF and preceding startxref
        size_t eof_pos = src.rfind("%%EOF");
        if (eof_pos != std::string::npos) {
            size_t window_start = (eof_pos > 4096) ? (eof_pos - 4096) : 0;
            size_t pos = src.rfind("startxref", eof_pos);
            if (pos != std::string::npos && pos >= window_start) {
                size_t p = pos + 9;
                while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
                char* end_ptr = nullptr;
                long v = wz_strtol(src.c_str() + p, &end_ptr, 10);
                if (end_ptr != src.c_str() + p && v >= 0 && static_cast<size_t>(v) < src.size()) {
                    return v;
                }
            }
        }
        // Fallback: search backwards anywhere
        size_t pos = src.rfind("startxref");
        while (pos != std::string::npos) {
            size_t p = pos + 9;
            while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
            char* end_ptr = nullptr;
            long v = wz_strtol(src.c_str() + p, &end_ptr, 10);
            if (end_ptr != src.c_str() + p && v >= 0 && static_cast<size_t>(v) < src.size()) return v;
            if (pos == 0) break;
            pos = src.rfind("startxref", pos - 1);
        }
        return -1;
    };

    if (root_id <= 0) {
        size_t last_trailer = raw.rfind("trailer");
        if (last_trailer != std::string::npos) {
            root_id = parse_ref_id_after_key(raw.substr(last_trailer), "/Root");
        }
        if (root_id <= 0) root_id = parse_ref_id_after_key(raw, "/Root");
    }

    const long prev_startxref = find_prev_startxref(raw);
    if (prev_startxref < 0 || root_id <= 0) return {};

    std::string out = raw;
    // Ensure clean newline at end of base PDF before appending new objects
    if (!out.empty() && out.back() != '\n') {
        out.push_back('\n');
    }

    struct XrefEntry {
        int id;
        int gen;
        size_t offset;
    };
    std::map<int, XrefEntry> final_entries; // Unique by id, sorted

    auto parse_gen = [](const std::string& content, int default_gen = 0) -> int {
        size_t p = 0;
        while (p < content.size() && std::isspace(static_cast<unsigned char>(content[p]))) p++;
        while (p < content.size() && std::isdigit(static_cast<unsigned char>(content[p]))) p++;
        while (p < content.size() && std::isspace(static_cast<unsigned char>(content[p]))) p++;
        char* end_ptr = nullptr;
        long g = wz_strtol(content.c_str() + p, &end_ptr, 10);
        if (end_ptr != content.c_str() + p && g >= 0) return static_cast<int>(g);
        return default_gen;
    };

    // Append updated objects
    for (const auto& kv : updated_objects) {
        int id = kv.first;
        const std::string& content = kv.second;
        if (content.empty()) continue;
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
        size_t offset = out.size();
        int gen = parse_gen(content, 0);
        final_entries[id] = {id, gen, offset};
        out += content;
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
    }

    // Append new objects
    int current_max_id = get_max_obj_id();
    for (const auto& kv : new_objects) {
        int id = kv.first;
        const std::string& content = kv.second;
        if (content.empty()) continue;
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
        size_t offset = out.size();
        int gen = parse_gen(content, 0);
        final_entries[id] = {id, gen, offset};
        out += content;
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
        current_max_id = (std::max)(current_max_id, id);
    }

    std::string extra_id_entry;
    int old_info_id = 0;

    auto parse_trailer_info_and_id = [&](const std::string& src, long startxref_offset) {
        if (startxref_offset < 0 || static_cast<size_t>(startxref_offset) >= src.size()) return;
        size_t pos = static_cast<size_t>(startxref_offset);
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) pos++;
        
        size_t dict_start = std::string::npos;
        if (pos + 4 <= src.size() && src.substr(pos, 4) == "xref") {
            size_t trailer_pos = src.find("trailer", pos);
            if (trailer_pos != std::string::npos) {
                dict_start = src.find("<<", trailer_pos);
            }
        } else {
            dict_start = src.find("<<", pos);
        }
        
        if (dict_start != std::string::npos) {
            int depth = 0;
            size_t dict_end = std::string::npos;
            for (size_t k = dict_start; k < src.size(); k++) {
                if (src[k] == '<' && k + 1 < src.size() && src[k+1] == '<') { depth++; k++; }
                else if (src[k] == '>' && k + 1 < src.size() && src[k+1] == '>') {
                    depth--; k++;
                    if (depth == 0) { dict_end = k - 1; break; }
                }
            }
            if (dict_end != std::string::npos) {
                std::string dict_content = src.substr(dict_start + 2, dict_end - dict_start - 2);
                size_t id_pos = dict_content.find("/ID");
                if (id_pos != std::string::npos) {
                    size_t arr_start = dict_content.find("[", id_pos);
                    if (arr_start != std::string::npos) {
                        size_t arr_end = dict_content.find("]", arr_start);
                        if (arr_end != std::string::npos) {
                            extra_id_entry = " /ID " + dict_content.substr(arr_start, arr_end - arr_start + 1);
                        }
                    }
                }
                size_t info_pos = dict_content.find("/Info");
                if (info_pos != std::string::npos) {
                    size_t v_start = info_pos + 5;
                    while (v_start < dict_content.size() && std::isspace(static_cast<unsigned char>(dict_content[v_start]))) v_start++;
                    char* end_ptr = nullptr;
                    long v = wz_strtol(dict_content.c_str() + v_start, &end_ptr, 10);
                    if (end_ptr != dict_content.c_str() + v_start && v > 0) {
                        old_info_id = static_cast<int>(v);
                    }
                }
            }
        }
    };

    parse_trailer_info_and_id(raw, prev_startxref);

    // Inject Winnerz Engine Metadata Info Object (Weapon 2: smallLab28 signature)
    std::string final_info_dict;
    std::string pdf_date = format_pdf_current_date();
    if (old_info_id > 0) {
        WinPdfObject old_info = read_obj(old_info_id);
        if (!old_info.dict.empty()) {
            final_info_dict = old_info.dict;
            final_info_dict = remove_pdf_dict_entry(final_info_dict, "/Producer");
            final_info_dict = remove_pdf_dict_entry(final_info_dict, "/ModDate");
            final_info_dict = remove_pdf_dict_entry(final_info_dict, "/EngineSignature");
            size_t last_bracket = final_info_dict.rfind(">>");
            if (last_bracket != std::string::npos) {
                final_info_dict.insert(last_bracket, " /Producer (Winnerz PDF Engine - smallLab28) /EngineSignature (Licensed to Winnerz / smallLab28) /ModDate (" + pdf_date + ") ");
            } else {
                final_info_dict.clear();
            }
        }
    }
    if (final_info_dict.empty()) {
        final_info_dict = "<< /Producer (Winnerz PDF Engine - smallLab28) /Creator (Winnerz Core) /EngineSignature (Licensed to Winnerz / smallLab28) /ModDate (" + pdf_date + ") >>";
    }

    int info_obj_id = ++current_max_id;
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    size_t info_offset = out.size();
    std::string info_obj_str = std::to_string(info_obj_id) + " 0 obj\n" + final_info_dict + "\nendobj\n";
    out += info_obj_str;
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    final_entries[info_obj_id] = {info_obj_id, 0, info_offset};

    if (final_entries.empty()) return {};

    std::vector<XrefEntry> changed;
    changed.reserve(final_entries.size());
    for (const auto& kv : final_entries) {
        changed.push_back(kv.second);
        current_max_id = (std::max)(current_max_id, kv.first);
    }

    if (!out.empty() && out.back() != '\n') out.push_back('\n');

    const size_t xref_offset = out.size();
    out += "xref\n";
    size_t i = 0;
    while (i < changed.size()) {
        size_t j = i + 1;
        while (j < changed.size() && changed[j].id == changed[j - 1].id + 1) ++j;
        out += std::to_string(changed[i].id) + " " + std::to_string(j - i) + "\n";
        for (size_t k = i; k < j; ++k) {
            char entry[32];
            std::snprintf(entry, sizeof(entry), "%010llu %05d n \n", 
                          static_cast<unsigned long long>(changed[k].offset),
                          changed[k].gen);
            out += entry;
        }
        i = j;
    }

    // /Prev links to the preceding revision, including an xref stream.
    // /XRefStm is reserved for a hybrid xref stream in this revision.
    const std::string prev_link = " /Prev " + std::to_string(prev_startxref);

    const int size_value = current_max_id + 1;
    out += "trailer\n<< /Size " + std::to_string(size_value) + " /Root " + std::to_string(root_id) +
           " 0 R" + prev_link + " /Info " + std::to_string(info_obj_id) + " 0 R" + extra_id_entry + " >>\nstartxref\n" +
           std::to_string(xref_offset) + "\n%%EOF\n";

    return std::vector<uint8_t>(out.begin(), out.end());
}

bool WinPdfDocument::save_page_content_incremental(
        int page_idx,
        const std::vector<uint8_t>& decoded_stream,
        const std::string& output_path) {
    if (page_idx < 0 || page_ids.empty() || page_idx >= static_cast<int>(page_ids.size())) {
        return false;
    }
    if (output_path.empty() || file_view_.empty()) {
        return false;
    }

    WinPdfObject page_obj = read_obj(page_ids[page_idx]);
    if (page_obj.id <= 0 || page_obj.dict.empty()) {
        return false;
    }

    std::string raw(file_view_.data(), file_view_.size());

    auto find_prev_startxref = [&](const std::string& src) -> long {
        size_t pos = src.rfind("startxref");
        while (pos != std::string::npos) {
            size_t p = pos + 9;
            while (p < src.size() && std::isspace(static_cast<unsigned char>(src[p]))) {
                ++p;
            }

            char* end_ptr = nullptr;
            long v = wz_strtol(src.c_str() + p, &end_ptr, 10);
            if (end_ptr != src.c_str() + p && v >= 0) {
                return v;
            }

            if (pos == 0) {
                break;
            }
            pos = src.rfind("startxref", pos - 1);
        }
        return -1;
    };

    auto replace_contents_entry = [&](const std::string& dict, const std::string& new_ref) {
        auto append_at_end = [&](const std::string& src) {
            std::string out = src;
            size_t dict_end = out.rfind(">>");
            if (dict_end == std::string::npos) {
                return out;
            }
            out.insert(dict_end, " /Contents " + new_ref + " ");
            return out;
        };

        size_t key_pos = std::string::npos;
        size_t search_pos = 0;
        while (search_pos < dict.size()) {
            size_t found = dict.find("/Contents", search_pos);
            if (found == std::string::npos) {
                break;
            }

            const size_t after = found + 9;
            const char c = (after < dict.size()) ? dict[after] : ' ';
            if (after >= dict.size() || std::isspace(static_cast<unsigned char>(c)) ||
                c == '[' || c == '<' || c == '/' || std::isdigit(static_cast<unsigned char>(c))) {
                key_pos = found;
                break;
            }
            search_pos = after;
        }

        if (key_pos == std::string::npos) {
            return append_at_end(dict);
        }

        size_t value_start = key_pos + 9;
        while (value_start < dict.size() && std::isspace(static_cast<unsigned char>(dict[value_start]))) {
            ++value_start;
        }

        size_t value_end = value_start;

        if (value_start < dict.size() && dict[value_start] == '[') {
            int depth = 0;
            for (size_t i = value_start; i < dict.size(); ++i) {
                if (dict[i] == '[') {
                    ++depth;
                } else if (dict[i] == ']') {
                    --depth;
                    if (depth == 0) {
                        value_end = i + 1;
                        break;
                    }
                }
            }
        }

        if (value_end == value_start) {
            const char* p = dict.c_str() + value_start;
            char* e1 = nullptr;
            long v1 = wz_strtol(p, &e1, 10);
            if (e1 != p && v1 > 0) {
                char* e2 = nullptr;
                long v2 = wz_strtol(e1, &e2, 10);
                if (e2 != e1 && v2 >= 0) {
                    while (*e2 && std::isspace(static_cast<unsigned char>(*e2))) {
                        ++e2;
                    }
                    if (*e2 == 'R') {
                        ++e2;
                        value_end = static_cast<size_t>(e2 - dict.c_str());
                    }
                }
            }
        }

        if (value_end == value_start) {
            while (value_end < dict.size() &&
                   !std::isspace(static_cast<unsigned char>(dict[value_end])) &&
                   dict[value_end] != '/' && dict[value_end] != '>') {
                ++value_end;
            }
        }

        if (value_end <= value_start) {
            return append_at_end(dict);
        }

        std::string out = dict;
        out.replace(value_start, value_end - value_start, new_ref);
        return out;
    };

    if (root_id <= 0) {
        size_t last_trailer = raw.rfind("trailer");
        if (last_trailer != std::string::npos) {
            root_id = parse_ref_id_after_key(raw.substr(last_trailer), "/Root");
        }
        if (root_id <= 0) {
            root_id = parse_ref_id_after_key(raw, "/Root");
        }
    }

    const long prev_startxref = find_prev_startxref(raw);
    if (prev_startxref < 0 || root_id <= 0) {
        return false;
    }

    build_objstm_index();

    int max_obj_id = 0;
    for (const auto& kv : xref) {
        max_obj_id = (std::max)(max_obj_id, kv.first);
    }
    for (const auto& kv : objstm_lookup) {
        max_obj_id = (std::max)(max_obj_id, kv.first);
    }
    for (int pid : page_ids) {
        max_obj_id = (std::max)(max_obj_id, pid);
    }
    max_obj_id = (std::max)(max_obj_id, root_id);

    const int new_stream_id = max_obj_id + 1;
    const std::string new_ref = std::to_string(new_stream_id) + " 0 R";
    const std::string updated_page_dict = replace_contents_entry(page_obj.dict, new_ref);

    std::string out = raw;
    if (!out.empty() && out.back() != '\n' && out.back() != '\r') {
        out.push_back('\n');
    }

    const size_t stream_offset = out.size();
    out += std::to_string(new_stream_id);
    out += " 0 obj\n";
    out += "<< /Length ";
    out += std::to_string(decoded_stream.size());
    out += " >>\nstream\n";
    if (!decoded_stream.empty()) {
        out.append(reinterpret_cast<const char*>(decoded_stream.data()), decoded_stream.size());
    }
    if (decoded_stream.empty() || (out.back() != '\n' && out.back() != '\r')) {
        out.push_back('\n');
    }
    out += "endstream\nendobj\n";

    const size_t page_offset = out.size();
    out += std::to_string(page_obj.id);
    out += " ";
    out += std::to_string(page_obj.gen);
    out += " obj\n";
    out += updated_page_dict;
    if (updated_page_dict.empty() || (out.back() != '\n' && out.back() != '\r')) {
        out.push_back('\n');
    }
    out += "endobj\n";

    struct XrefEntry {
        int id;
        size_t offset;
    };

    std::vector<XrefEntry> changed = {
        {page_obj.id, page_offset},
        {new_stream_id, stream_offset},
    };
    std::sort(changed.begin(), changed.end(), [](const XrefEntry& a, const XrefEntry& b) {
        return a.id < b.id;
    });

    const size_t xref_offset = out.size();
    out += "xref\n";

    size_t i = 0;
    while (i < changed.size()) {
        size_t j = i + 1;
        while (j < changed.size() && changed[j].id == changed[j - 1].id + 1) {
            ++j;
        }

        out += std::to_string(changed[i].id);
        out += " ";
        out += std::to_string(j - i);
        out += "\n";

        for (size_t k = i; k < j; ++k) {
            char entry[64];
            std::snprintf(entry, sizeof(entry), "%010llu 00000 n \n",
                          static_cast<unsigned long long>(changed[k].offset));
            out += entry;
        }
        i = j;
    }

    const int size_value = (std::max)(new_stream_id, max_obj_id) + 1;
    out += "trailer\n<< /Size ";
    out += std::to_string(size_value);
    out += " /Root ";
    out += std::to_string(root_id);
    out += " 0 R /Prev ";
    out += std::to_string(prev_startxref);
    out += " >>\n";
    out += "startxref\n";
    out += std::to_string(xref_offset);
    out += "\n%%EOF\n";

    std::ofstream file(output_path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }
    file.write(out.data(), static_cast<std::streamsize>(out.size()));
    return file.good();
}

std::vector<uint8_t> WinPdfDocument::get_embedded_font_stream(int font_obj_id) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    
    WinPdfObject font_obj = read_obj(font_obj_id);
    if (font_obj.dict.empty()) return {};

    WinPdfObject target_font = font_obj;
    if (font_obj.dict.find("/Type0") != std::string::npos) {
        WinPdfObject descendant;
        if (resolve_type0_descendant_font(font_obj, descendant)) {
            target_font = descendant;
        }
    }

    std::string descriptor_dict;
    if (!resolve_font_descriptor_dict(target_font, descriptor_dict)) {
        return {}; 
    }

    int font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
    if (font_file_id <= 0) {
        font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile3");
    }
    if (font_file_id <= 0) {
        font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile"); // Type1
    }

    if (font_file_id > 0) {
        WinPdfObject stream_obj = read_obj(font_file_id);
        if (stream_obj.is_stream && !stream_obj.stream.empty()) {
            return stream_obj.stream; 
        }
    }

    return {};
}

#ifdef WINEXTRACT_USE_FREETYPE
namespace {
struct WinGlyphOutlineBuilder {
    std::vector<WinScenePathSegment>* path = nullptr;
    FT_Vector current = {0, 0};
    bool contour_open = false;
};

static Vec2 ft_outline_point(const FT_Vector* point) {
    return {static_cast<float>(point->x), static_cast<float>(point->y)};
}

static int ft_outline_move_to(const FT_Vector* to, void* user) {
    auto* builder = static_cast<WinGlyphOutlineBuilder*>(user);
    if (!builder || !builder->path) return 1;
    if (builder->contour_open) builder->path->push_back(WinScenePathSegment{'Z', {}});
    builder->path->push_back(WinScenePathSegment{'M', {ft_outline_point(to)}});
    builder->current = *to;
    builder->contour_open = true;
    return 0;
}

static int ft_outline_line_to(const FT_Vector* to, void* user) {
    auto* builder = static_cast<WinGlyphOutlineBuilder*>(user);
    if (!builder || !builder->path) return 1;
    builder->path->push_back(WinScenePathSegment{'L', {ft_outline_point(to)}});
    builder->current = *to;
    return 0;
}

static int ft_outline_conic_to(const FT_Vector* control, const FT_Vector* to, void* user) {
    auto* builder = static_cast<WinGlyphOutlineBuilder*>(user);
    if (!builder || !builder->path) return 1;
    const float x0 = static_cast<float>(builder->current.x), y0 = static_cast<float>(builder->current.y);
    const float qx = static_cast<float>(control->x), qy = static_cast<float>(control->y);
    const float x1 = static_cast<float>(to->x), y1 = static_cast<float>(to->y);
    const Vec2 c1{x0 + (2.0f / 3.0f) * (qx - x0), y0 + (2.0f / 3.0f) * (qy - y0)};
    const Vec2 c2{x1 + (2.0f / 3.0f) * (qx - x1), y1 + (2.0f / 3.0f) * (qy - y1)};
    builder->path->push_back(WinScenePathSegment{'C', {c1, c2, ft_outline_point(to)}});
    builder->current = *to;
    return 0;
}

static int ft_outline_cubic_to(const FT_Vector* control1, const FT_Vector* control2,
                               const FT_Vector* to, void* user) {
    auto* builder = static_cast<WinGlyphOutlineBuilder*>(user);
    if (!builder || !builder->path) return 1;
    builder->path->push_back(WinScenePathSegment{'C', {
        ft_outline_point(control1), ft_outline_point(control2), ft_outline_point(to)}});
    builder->current = *to;
    return 0;
}
} // namespace
#endif

std::vector<WinGlyphMetric> WinPdfDocument::get_glyph_metrics(
    int font_obj_id, const std::vector<uint32_t>& glyph_ids) {
    std::vector<WinGlyphMetric> result;
    result.reserve(glyph_ids.size());
    for (uint32_t gid : glyph_ids) {
        WinGlyphMetric metric;
        metric.glyph_id = gid;
        result.push_back(std::move(metric));
    }

#ifdef WINEXTRACT_USE_FREETYPE
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    FT_Library library = get_freetype_library();
    if (!library || font_obj_id <= 0) return result;

    WinPdfObject font_obj = read_obj(font_obj_id);
    if (font_obj.dict.empty()) return result;

    WinPdfObject metric_font = font_obj;
    if (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
        WinPdfObject descendant;
        if (resolve_type0_descendant_font(font_obj, descendant)) {
            metric_font = std::move(descendant);
        }
    }
    // Type 3 glyphs are PDF CharProcs, not outlines in a FreeType font.
    // Do not substitute a similarly named system font; the scene interpreter
    // will derive their geometry from the decoded CharProc paths.
    if (parse_name_value_after_key(metric_font.dict, "/Subtype") == "Type3") return result;

    std::string descriptor_dict;
    resolve_font_descriptor_dict(metric_font, descriptor_dict);
    std::vector<uint8_t> font_bytes;
    FT_Face face = nullptr;
    bool from_embedded_font = false;

    int font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
    if (font_file_id <= 0) font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile3");
    if (font_file_id <= 0) font_file_id = parse_ref_id_after_key(descriptor_dict, "/FontFile");
    if (font_file_id > 0) {
        WinPdfObject font_file = read_obj(font_file_id);
        if (font_file.is_stream && !font_file.stream.empty()) {
            font_bytes = decode_stream_data(font_file.stream, font_file.dict, this);
            if (font_bytes.empty()) font_bytes = font_file.stream;
            if (!font_bytes.empty() && font_bytes.size() <= static_cast<size_t>((std::numeric_limits<FT_Long>::max)())) {
                if (FT_New_Memory_Face(library,
                        reinterpret_cast<const FT_Byte*>(font_bytes.data()),
                        static_cast<FT_Long>(font_bytes.size()), 0, &face) != 0) {
                    face = nullptr;
                } else {
                    from_embedded_font = true;
                }
            }
        }
    }

    if (!face) {
        std::string base_font = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        if (base_font.empty()) base_font = parse_name_value_after_key(metric_font.dict, "/BaseFont");
        for (const std::string& candidate : get_system_font_candidates(base_font)) {
            if (FT_New_Face(library, candidate.c_str(), 0, &face) == 0) break;
        }
    }
    if (!face) return result;

    const int units_per_em = face->units_per_EM > 0 ? face->units_per_EM : 1000;
    std::unordered_map<uint32_t, size_t> result_index;
    result_index.reserve(result.size());
    for (size_t i = 0; i < result.size(); ++i) result_index.emplace(result[i].glyph_id, i);

    const FT_Int32 load_flags = FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING |
                                FT_LOAD_NO_BITMAP | FT_LOAD_IGNORE_TRANSFORM;
    for (auto& metric : result) {
        if (face->num_glyphs <= 0 || metric.glyph_id >= static_cast<uint32_t>(face->num_glyphs)) continue;
        if (FT_Load_Glyph(face, static_cast<FT_UInt>(metric.glyph_id), load_flags) != 0) continue;

        const FT_Glyph_Metrics& gm = face->glyph->metrics;
        FT_BBox box{};
        if (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_contours > 0) {
            FT_Outline_Get_CBox(&face->glyph->outline, &box);
        } else {
            box.xMin = gm.horiBearingX;
            box.yMin = gm.horiBearingY - gm.height;
            box.xMax = gm.horiBearingX + gm.width;
            box.yMax = gm.horiBearingY;
        }

        metric.available = true;
        metric.from_embedded_font = from_embedded_font;
        metric.units_per_em = units_per_em;
        metric.advance_x = static_cast<float>(gm.horiAdvance);
        metric.advance_y = static_cast<float>(gm.vertAdvance);
        metric.bbox = {
            static_cast<float>(box.xMin), static_cast<float>(box.yMin),
            static_cast<float>(box.xMax), static_cast<float>(box.yMax)
        };
        if (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_contours > 0) {
            FT_Outline_Funcs outline_funcs{};
            outline_funcs.move_to = &ft_outline_move_to;
            outline_funcs.line_to = &ft_outline_line_to;
            outline_funcs.conic_to = &ft_outline_conic_to;
            outline_funcs.cubic_to = &ft_outline_cubic_to;
            WinGlyphOutlineBuilder builder;
            builder.path = &metric.outline;
            if (FT_Outline_Decompose(&face->glyph->outline, &outline_funcs, &builder) == 0) {
                if (builder.contour_open) metric.outline.push_back(WinScenePathSegment{'Z', {}});
                metric.has_outline = !metric.outline.empty();
            } else {
                metric.outline.clear();
            }
        }
    }

    // Font cmap values are kept separate from PDF ToUnicode maps: a PDF may
    // remap a glyph's displayed character without changing the font program.
    if (face->charmap != nullptr) {
        FT_UInt gid = 0;
        FT_ULong codepoint = FT_Get_First_Char(face, &gid);
        while (gid != 0) {
            auto found = result_index.find(gid);
            if (found != result_index.end() && codepoint <= 0x10FFFF) {
                result[found->second].unicode.push_back(static_cast<int>(codepoint));
            }
            codepoint = FT_Get_Next_Char(face, codepoint, &gid);
        }
    }

    FT_Done_Face(face);
#else
    (void)font_obj_id;
#endif
    return result;
}

std::vector<WinType3CharProc> WinPdfDocument::get_type3_charprocs(int font_obj_id) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    std::vector<WinType3CharProc> out;
    if (font_obj_id <= 0) return out;
    const WinPdfObject font = read_obj(font_obj_id);
    if (font.dict.empty() || !is_type3_font_subtype(parse_name_value_after_key(font.dict, "/Subtype"))) return out;

    auto array_after_key = [&](const std::string& dict, const std::string& key) -> std::string {
        const size_t key_pos = dict.find(key);
        if (key_pos == std::string::npos) return {};
        size_t pos = key_pos + key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) ++pos;
        if (pos < dict.size() && dict[pos] == '[') {
            const size_t end = dict.find(']', pos + 1);
            return end == std::string::npos ? std::string() : dict.substr(pos, end - pos + 1);
        }
        int ref = 0, gen = 0;
        if (pos < dict.size() && wz_parse_obj_ref(dict.c_str() + pos, ref, gen) && ref > 0) {
            const WinPdfObject object = read_obj(ref);
            const std::string source = !object.body.empty() ? object.body : object.dict;
            const size_t start = source.find('[');
            if (start != std::string::npos) {
                const size_t end = source.find(']', start + 1);
                return end == std::string::npos ? std::string() : source.substr(start, end - start + 1);
            }
        }
        return {};
    };
    auto parse_fixed = [](const std::string& expr, float* values, size_t count) -> bool {
        const auto parsed = parse_float_array_expr(expr);
        if (parsed.size() < count) return false;
        for (size_t i = 0; i < count; ++i) values[i] = parsed[i];
        return true;
    };
    auto resolve_dict_ref = [&](int object_id) -> std::string {
        if (object_id <= 0) return {};
        const WinPdfObject object = read_obj(object_id);
        return !object.dict.empty() ? object.dict : extract_first_dict_fragment(object.body);
    };

    std::map<std::string, int> charproc_refs;
    std::string charprocs_dict;
    extract_inline_dict_after_key(font.dict, "/CharProcs", charprocs_dict);
    if (charprocs_dict.empty()) {
        const int charprocs_id = parse_ref_id_after_key(font.dict, "/CharProcs");
        if (charprocs_id > 0) charprocs_dict = resolve_dict_ref(charprocs_id);
    }
    if (charprocs_dict.empty()) return out;
    charproc_refs = parse_font_refs_from_dict(charprocs_dict);

    std::string encoding_dict;
    extract_inline_dict_after_key(font.dict, "/Encoding", encoding_dict);
    if (encoding_dict.empty()) {
        const int encoding_id = parse_ref_id_after_key(font.dict, "/Encoding");
        if (encoding_id > 0) encoding_dict = resolve_dict_ref(encoding_id);
    }
    std::string base_encoding = parse_name_value_after_key(encoding_dict, "/BaseEncoding");
    if (base_encoding.empty()) base_encoding = parse_name_value_after_key(font.dict, "/Encoding");
    std::map<int, int> code_to_unicode = build_encoding_map(base_encoding);
    std::map<int, std::string> code_to_name;
    apply_differences_to_map(encoding_dict, code_to_unicode, &code_to_name);
    const auto differences_entries = parse_pdf_dict_entries(encoding_dict);
    int first_char = 0;
    const auto font_entries = parse_pdf_dict_entries(font.dict);
    const auto first_it = font_entries.find("FirstChar");
    if (first_it != font_entries.end()) first_char = std::atoi(first_it->second.c_str());
    const std::string widths_array = array_after_key(font.dict, "/Widths");
    const std::vector<float> widths = widths_array.empty() ? std::vector<float>() : parse_float_array_expr(widths_array);
    (void)differences_entries;

    WinType3CharProc metric_template;
    metric_template.font_object_id = font_obj_id;
    std::string matrix_array = array_after_key(font.dict, "/FontMatrix");
    if (!matrix_array.empty()) parse_fixed(matrix_array, metric_template.font_matrix.data(), 6);
    std::string bbox_array = array_after_key(font.dict, "/FontBBox");
    metric_template.has_font_bbox = parse_fixed(bbox_array, metric_template.font_bbox.data(), 4);

    out.reserve(charproc_refs.size());
    for (const auto& entry : charproc_refs) {
        WinType3CharProc proc = metric_template;
        proc.glyph_name = entry.first;
        proc.charproc_object_id = entry.second;
        const int name_unicode = glyph_name_to_unicode(entry.first);
        if (name_unicode > 0) proc.unicode.push_back(name_unicode);
        for (const auto& mapping : code_to_name) {
            if (mapping.second == entry.first) {
                proc.pdf_char_codes.push_back(mapping.first);
                if (proc.pdf_char_code < 0) proc.pdf_char_code = mapping.first;
                const auto unicode = code_to_unicode.find(mapping.first);
                if (unicode != code_to_unicode.end() && proc.unicode.empty()) proc.unicode = {unicode->second};
            }
        }
        if (proc.pdf_char_code < 0 && name_unicode > 0) {
            for (const auto& mapping : code_to_unicode) {
                if (mapping.first >= 0 && mapping.first <= 255 && mapping.second == name_unicode) {
                    proc.pdf_char_code = mapping.first;
                    proc.pdf_char_codes.push_back(mapping.first);
                    break;
                }
            }
        }
        if (proc.pdf_char_code >= first_char && proc.pdf_char_code >= 0) {
            const size_t wi = static_cast<size_t>(proc.pdf_char_code - first_char);
            if (wi < widths.size()) {
                proc.width = widths[wi];
                proc.has_width = true;
            }
        }
        const WinPdfObject charproc = read_obj(entry.second);
        proc.charproc_dictionary = !charproc.dict.empty()
            ? charproc.dict : extract_first_dict_fragment(charproc.body);
        proc.has_charproc = charproc.is_stream || !charproc.stream.empty();
        if (proc.has_charproc) {
            std::vector<uint8_t> decoded = decode_stream_data(charproc.stream, proc.charproc_dictionary, this);
            if (!decoded.empty()) {
                proc.decoded_program = std::move(decoded);
                proc.decoded = true;
            } else if (proc.charproc_dictionary.find("/Filter") == std::string::npos) {
                proc.decoded_program = charproc.stream;
                proc.decoded = true;
            }
        }
        out.push_back(std::move(proc));
    }
    return out;
}

WinType3CharProcMap WinPdfDocument::get_page_type3_charprocs_map(int page_idx) {
    WinType3CharProcMap result;
    if (page_idx < 0 || page_idx >= count_pages()) return result;
    const auto fonts = get_page_font_name_to_id(page_idx);
    for (const auto& font : fonts) {
        for (auto& proc : get_type3_charprocs(font.second)) {
            if (proc.pdf_char_code >= 0 && proc.decoded && !proc.decoded_program.empty()) {
                const std::vector<int> codes = proc.pdf_char_codes.empty()
                    ? std::vector<int>{proc.pdf_char_code} : proc.pdf_char_codes;
                for (int code : codes) {
                    WinType3CharProc mapped = proc;
                    mapped.pdf_char_code = code;
                    result[font.first][code] = std::move(mapped);
                }
            }
        }
    }
    return result;
}

WinGlyphIdentity WinPdfDocument::resolve_glyph_identity(int font_obj_id, int pdf_char_code) {
    WinGlyphIdentity identity;
#ifdef WINEXTRACT_USE_FREETYPE
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    if (font_obj_id <= 0 || pdf_char_code < 0) return identity;

    WinPdfObject font_obj = read_obj(font_obj_id);
    if (parse_name_value_after_key(font_obj.dict, "/Subtype") != "Type0") return identity;
    identity.composite_font = true;

    std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
    std::vector<uint8_t> encoding_cmap;
    if (encoding_name.empty()) {
        const int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
        if (encoding_ref > 0) {
            WinPdfObject encoding_obj = read_obj(encoding_ref);
            encoding_name = parse_name_value_after_key(encoding_obj.dict, "/CMapName");
            if (encoding_name.empty()) encoding_name = parse_name_value_after_key(encoding_obj.body, "/CMapName");
            if (encoding_obj.is_stream && !encoding_obj.stream.empty()) {
                encoding_cmap = decode_stream_data(encoding_obj.stream, encoding_obj.dict, this);
                if (encoding_cmap.empty()) encoding_cmap = encoding_obj.stream;
            }
        }
    }
    int cid = -1;
    if (encoding_name == "Identity-H" || encoding_name == "Identity-V") {
        cid = pdf_char_code;
    } else if (!encoding_cmap.empty()) {
        // Resolve embedded Encoding CMaps when they use the standard
        // begincidchar/begincidrange operators. usecmap-only encodings remain
        // unknown instead of silently treating a source code as a CID.
        const std::string cmap_text(encoding_cmap.begin(), encoding_cmap.end());
        std::vector<std::string> tokens;
        for (size_t pos = 0; pos < cmap_text.size();) {
            const unsigned char ch = static_cast<unsigned char>(cmap_text[pos]);
            if (std::isspace(ch)) { ++pos; continue; }
            if (ch == '%') {
                while (pos < cmap_text.size() && cmap_text[pos] != '\n' && cmap_text[pos] != '\r') ++pos;
                continue;
            }
            if (ch == '<') {
                const size_t end = cmap_text.find('>', pos + 1);
                if (end == std::string::npos) break;
                tokens.push_back(cmap_text.substr(pos, end - pos + 1));
                pos = end + 1;
                continue;
            }
            const size_t begin = pos;
            while (pos < cmap_text.size() &&
                   !std::isspace(static_cast<unsigned char>(cmap_text[pos])) && cmap_text[pos] != '%') ++pos;
            if (pos > begin) tokens.push_back(cmap_text.substr(begin, pos - begin));
        }
        auto parse_hex_code = [](const std::string& token, uint32_t& value) -> bool {
            if (token.size() < 3 || token.front() != '<' || token.back() != '>') return false;
            value = 0;
            for (size_t i = 1; i + 1 < token.size(); ++i) {
                const char h = token[i];
                int nibble = -1;
                if (h >= '0' && h <= '9') nibble = h - '0';
                else if (h >= 'a' && h <= 'f') nibble = h - 'a' + 10;
                else if (h >= 'A' && h <= 'F') nibble = h - 'A' + 10;
                else if (std::isspace(static_cast<unsigned char>(h))) continue;
                if (nibble < 0 || value > 0x00FFFFFFu) return false;
                value = (value << 4) | static_cast<uint32_t>(nibble);
            }
            return true;
        };
        auto parse_cid_number = [](const std::string& token, int& value) -> bool {
            char* end = nullptr;
            const long parsed = wz_strtol(token.c_str(), &end, 10);
            if (end == token.c_str() || *end != '\0' || parsed < 0 || parsed > 0x7FFFFFFF) return false;
            value = static_cast<int>(parsed);
            return true;
        };
        for (size_t i = 0; i < tokens.size() && cid < 0; ++i) {
            if (tokens[i] == "begincidchar") {
                int count = 0;
                if (i == 0 || !parse_cid_number(tokens[i - 1], count)) continue;
                ++i;
                for (int n = 0; n < count && i + 1 < tokens.size(); ++n, i += 2) {
                    uint32_t source = 0;
                    int target = -1;
                    if (parse_hex_code(tokens[i], source) && parse_cid_number(tokens[i + 1], target) &&
                        source == static_cast<uint32_t>(pdf_char_code)) {
                        cid = target;
                        break;
                    }
                }
            } else if (tokens[i] == "begincidrange") {
                int count = 0;
                if (i == 0 || !parse_cid_number(tokens[i - 1], count)) continue;
                ++i;
                for (int n = 0; n < count && i + 2 < tokens.size(); ++n, i += 3) {
                    uint32_t low = 0, high = 0;
                    int first_cid = -1;
                    if (parse_hex_code(tokens[i], low) && parse_hex_code(tokens[i + 1], high) &&
                        parse_cid_number(tokens[i + 2], first_cid) &&
                        static_cast<uint32_t>(pdf_char_code) >= low && static_cast<uint32_t>(pdf_char_code) <= high) {
                        cid = first_cid + static_cast<int>(static_cast<uint32_t>(pdf_char_code) - low);
                        break;
                    }
                }
            }
        }
    }
    if (cid < 0) return identity;
    identity.cid = cid;
    WinPdfObject descendant;
    if (!resolve_type0_descendant_font(font_obj, descendant) ||
        parse_name_value_after_key(descendant.dict, "/Subtype") != "CIDFontType2") {
        return identity;
    }

    const CidToGidMapData cid_to_gid = load_cid_to_gid_map(font_obj);
    if (!cid_to_gid.has_map || cid_to_gid.identity) {
        identity.gid = identity.cid;
    } else if (static_cast<size_t>(identity.cid) < cid_to_gid.values.size()) {
        identity.gid = static_cast<int>(cid_to_gid.values[static_cast<size_t>(identity.cid)]);
    }
#else
    (void)font_obj_id;
    (void)pdf_char_code;
#endif
    return identity;
}

WinFontUnicodeMap WinPdfDocument::get_page_font_unicode_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontUnicodeMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

#ifdef WINEXTRACT_USE_FREETYPE
    struct CidToGidMapData {
        bool has_map = false;
        bool identity = false;
        std::vector<uint16_t> values;
    };

    auto resolve_type0_descendant_font = [&](const WinPdfObject& font_obj, WinPdfObject& descendant_font_obj) -> bool {
        descendant_font_obj = {};
        if (parse_name_value_after_key(font_obj.dict, "/Subtype") != "Type0") {
            return false;
        }

        std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
        if (descendant_ids.empty()) {
            int single_descendant = parse_ref_id_after_key(font_obj.dict, "/DescendantFonts");
            if (single_descendant > 0) {
                descendant_ids.push_back(single_descendant);
            }
        }
        if (descendant_ids.empty() || descendant_ids.front() <= 0) {
            return false;
        }

        descendant_font_obj = read_obj(descendant_ids.front());
        return descendant_font_obj.id > 0 || !descendant_font_obj.dict.empty() || !descendant_font_obj.body.empty();
    };

    auto resolve_font_descriptor_dict = [&](const WinPdfObject& font_obj, std::string& descriptor_dict) -> bool {
        descriptor_dict.clear();

        auto read_descriptor_from_dict = [&](const std::string& dict) -> bool {
            int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
            if (descriptor_ref > 0) {
                WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                descriptor_dict = descriptor_obj.dict;
            }
            if (descriptor_dict.empty()) {
                extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
            }
            return !descriptor_dict.empty();
        };

        if (read_descriptor_from_dict(font_obj.dict)) {
            return true;
        }

        WinPdfObject descendant_font_obj;
        if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
            return read_descriptor_from_dict(descendant_font_obj.dict);
        }

        return false;
    };

    auto load_cid_to_gid_map = [&](const WinPdfObject& font_obj) -> CidToGidMapData {
        CidToGidMapData cid_to_gid;

        WinPdfObject descendant_font_obj;
        if (!resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
            return cid_to_gid;
        }

        const std::string direct_map_name = parse_name_value_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
        if (direct_map_name == "Identity") {
            cid_to_gid.has_map = true;
            cid_to_gid.identity = true;
            return cid_to_gid;
        }

        const int map_ref = parse_ref_id_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
        if (map_ref <= 0) {
            if (direct_map_name.empty()) {
                cid_to_gid.has_map = true;
                cid_to_gid.identity = true;
            }
            return cid_to_gid;
        }

        WinPdfObject map_obj = read_obj(map_ref);
        if (!map_obj.is_stream || map_obj.stream.empty()) {
            return cid_to_gid;
        }

        std::vector<uint8_t> decoded = decode_stream_data(map_obj.stream, map_obj.dict, this);
        if (decoded.empty()) {
            decoded = map_obj.stream;
        }
        if (decoded.size() < 2) {
            return cid_to_gid;
        }

        cid_to_gid.values.reserve(decoded.size() / 2);
        for (size_t i = 0; i + 1 < decoded.size(); i += 2) {
            const uint16_t gid = static_cast<uint16_t>((static_cast<uint16_t>(decoded[i]) << 8) | decoded[i + 1]);
            cid_to_gid.values.push_back(gid);
        }

        cid_to_gid.has_map = !cid_to_gid.values.empty();
        return cid_to_gid;
    };

    auto fill_missing_unicode_from_freetype = [&](const WinPdfObject& font_obj,
                                                  std::unordered_map<int, std::vector<int>>& unicode_map,
                                                  const std::map<int, std::string>& diff_names,
                                                  const std::set<int>& candidate_codes) {
        if (candidate_codes.empty()) {
            return;
        }

        FT_Library library = get_freetype_library();
        if (!library) {
            return;
        }

        const bool is_type0_subtype = parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0";
        const CidToGidMapData cid_to_gid = load_cid_to_gid_map(font_obj);

        std::string descriptor_dict;
        resolve_font_descriptor_dict(font_obj, descriptor_dict);

        std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        if (base_font_name.empty() && is_type0_subtype) {
            WinPdfObject descendant_font_obj;
            if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
                base_font_name = parse_name_value_after_key(descendant_font_obj.dict, "/BaseFont");
            }
        }
        base_font_name = normalize_pdf_font_name(base_font_name);

        FT_Face face = nullptr;
        std::vector<uint8_t> font_bytes;

        if (!descriptor_dict.empty()) {
            int font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile3");

            if (font_file_ref > 0) {
                WinPdfObject font_file_obj = read_obj(font_file_ref);
                if (font_file_obj.is_stream && !font_file_obj.stream.empty()) {
                    font_bytes = decode_stream_data(font_file_obj.stream, font_file_obj.dict, this);
                    if (font_bytes.empty()) {
                        font_bytes = font_file_obj.stream;
                    }
                    if (!font_bytes.empty()) {
                        if (FT_New_Memory_Face(library,
                                               reinterpret_cast<const FT_Byte*>(font_bytes.data()),
                                               static_cast<FT_Long>(font_bytes.size()),
                                               0,
                                               &face) != 0) {
                            face = nullptr;
                        }
                    }
                }
            }
        }

        // OCR must use the embedded outline for this exact glyph. A system-font
        // substitute could turn an unrelated subset glyph into a plausible digit.
        if (!face) {
            return;
        }

        std::unordered_map<unsigned int, int> gid_to_unicode;

        auto collect_gid_unicode = [&]() {
            if (face->charmap == nullptr) {
                return;
            }

            FT_UInt gid = 0;
            FT_ULong charcode = FT_Get_First_Char(face, &gid);
            while (gid != 0) {
                if (charcode > 0 && charcode <= 0x10FFFFUL && gid_to_unicode.find(gid) == gid_to_unicode.end()) {
                    gid_to_unicode[gid] = static_cast<int>(charcode);
                }
                charcode = FT_Get_Next_Char(face, charcode, &gid);
            }

            if (FT_HAS_GLYPH_NAMES(face)) {
                for (FT_UInt g = 0; g < (FT_UInt)face->num_glyphs; ++g) {
                    if (gid_to_unicode.find(g) == gid_to_unicode.end()) {
                        char gname[64];
                        if (FT_Get_Glyph_Name(face, g, gname, sizeof(gname)) == 0) {
                            int cp = glyph_name_to_unicode(std::string(gname));
                            if (cp > 0) {
                                gid_to_unicode[g] = cp;
                            }
                        }
                    }
                }
            }
        };

        FT_CharMap saved_charmap = face->charmap;
        if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) == 0) {
            collect_gid_unicode();
        }
        if (face->num_charmaps > 0 && face->charmaps != nullptr) {
            for (int ci = 0; ci < face->num_charmaps; ++ci) {
                FT_CharMap cmap = face->charmaps[ci];
                if (cmap == nullptr || cmap == face->charmap) {
                    continue;
                }
                if (FT_Set_Charmap(face, cmap) != 0) {
                    continue;
                }
                collect_gid_unicode();
            }
        }
        if (saved_charmap != nullptr && face->charmap != saved_charmap) {
            FT_Set_Charmap(face, saved_charmap);
        }

        auto lookup_gid_for_code = [&](int code) -> FT_UInt {
            if (code < 0) {
                return 0;
            }

            if (is_type0_subtype) {
                if (cid_to_gid.has_map) {
                    if (cid_to_gid.identity) {
                        const FT_UInt gid = static_cast<FT_UInt>(code);
                        if (face->num_glyphs <= 0 || gid < static_cast<FT_UInt>(face->num_glyphs)) {
                            return gid;
                        }
                        return 0;
                    }
                    if (static_cast<size_t>(code) < cid_to_gid.values.size()) {
                        const FT_UInt gid = static_cast<FT_UInt>(cid_to_gid.values[static_cast<size_t>(code)]);
                        return gid;
                    }
                }
                return 0;
            }

            FT_UInt gid = 0;
            auto diff_it = diff_names.find(code);
            if (diff_it != diff_names.end() && FT_HAS_GLYPH_NAMES(face)) {
                gid = FT_Get_Name_Index(face, const_cast<FT_String*>(diff_it->second.c_str()));
            }

            if (gid == 0) {
                gid = FT_Get_Char_Index(face, static_cast<FT_ULong>(code));
            }
            if (gid != 0) {
                return gid;
            }

            FT_CharMap saved_charmap = face->charmap;
            if (face->num_charmaps > 0 && face->charmaps != nullptr) {
                for (int ci = 0; ci < face->num_charmaps; ++ci) {
                    FT_CharMap cmap = face->charmaps[ci];
                    if (cmap == nullptr || cmap == face->charmap) {
                        continue;
                    }
                    if (FT_Set_Charmap(face, cmap) != 0) {
                        continue;
                    }
                    gid = 0;
                    if (diff_it != diff_names.end() && FT_HAS_GLYPH_NAMES(face)) {
                        gid = FT_Get_Name_Index(face, const_cast<FT_String*>(diff_it->second.c_str()));
                    }
                    if (gid == 0) {
                        gid = FT_Get_Char_Index(face, static_cast<FT_ULong>(code));
                    }
                    if (gid != 0) {
                        break;
                    }
                }
            }

            if (saved_charmap != nullptr && face->charmap != saved_charmap) {
                FT_Set_Charmap(face, saved_charmap);
            }

            return gid;
        };

        int max_code = 255;
        if (is_type0_subtype) {
            max_code = 65535;
            if (cid_to_gid.has_map && !cid_to_gid.identity && !cid_to_gid.values.empty()) {
                const size_t capped_size = (std::min)(cid_to_gid.values.size(), static_cast<size_t>(65536));
                if (capped_size > 0) {
                    max_code = static_cast<int>(capped_size - 1);
                }
            }
        }


        int consecutive_ocr_failures = 0;

        auto is_invalid_unicode = [](int c) {
            return c <= 0 || c > 0x10FFFF || c == 0xFFFD ||
                   (c >= 0xD800 && c <= 0xDFFF) ||
                   (c < 32 && c != 9 && c != 10 && c != 13);
        };

        for (int code : candidate_codes) {
            if (code < 0 || code > max_code) {
                continue;
            }

            auto existing = unicode_map.find(code);
            if (existing != unicode_map.end() && !existing->second.empty() &&
                !(existing->second.size() == 1 && is_invalid_unicode(existing->second.front()))) {
                continue;
            }

            FT_UInt gid = lookup_gid_for_code(code);
            if (gid == 0) {
                continue;
            }

            int cp = 0;
            auto unicode_it = gid_to_unicode.find(gid);
            if (unicode_it != gid_to_unicode.end()) {
                cp = unicode_it->second;
            }

            if (is_invalid_unicode(cp) && FT_HAS_GLYPH_NAMES(face)) {
                char glyph_name[256] = {0};
                if (FT_Get_Glyph_Name(face, gid, glyph_name, static_cast<FT_UInt>(sizeof(glyph_name))) == 0 && glyph_name[0] != '\0') {
                    cp = glyph_name_to_unicode(std::string(glyph_name));
                }
            }

            if (is_invalid_unicode(cp)) {
                if (apply_heuristic_vni_tcvn3(base_font_name, code, cp)) {
                    // handled
                } else if (consecutive_ocr_failures < 20) {
                    std::vector<int> ocr_cps = run_micro_ocr_on_glyph(face, gid);
                    if (!ocr_cps.empty()) {
                        unicode_map[code] = ocr_cps;
                        cp = ocr_cps.front(); // just for flow below, though map is already updated
                        consecutive_ocr_failures = 0; // Reset counter on success!
                    } else {
                        consecutive_ocr_failures++; // Increment on failure
                    }
                }
            }

            if (cp > 0 && cp <= 0x10FFFF) {
                auto it = unicode_map.find(code);
                bool should_update = false;
                if (it == unicode_map.end() || it->second.empty()) {
                    should_update = true;
                } else if (it->second.size() == 1 && is_invalid_unicode(it->second.front())) {
                    should_update = true;
                }
                if (should_update) {
                    unicode_map[code] = {cp};
                }
            }
        }

        if (face) {
            FT_Done_Face(face);
        }
    };
#endif

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) {
        return out;
    }

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& it : font_refs) {
        int font_obj_id = it.second;
        if (cached_unicode_maps.count(font_obj_id)) {
            out[it.first] = cached_unicode_maps[font_obj_id];
            continue;
        }

        WinPdfObject font_obj = read_obj(font_obj_id);
        const std::string subtype = parse_name_value_after_key(font_obj.dict, "/Subtype");
        const bool is_type0_subtype = (subtype == "Type0");
        const bool is_type3_subtype = is_type3_font_subtype(subtype);
        std::unordered_map<int, std::vector<int>> cmap;
        std::set<int> micro_ocr_candidate_codes;
        std::string cid_collection;
        int cmap_ref = parse_ref_id_after_key(font_obj.dict, "/ToUnicode");
        if (cmap_ref > 0) {
            WinPdfObject cmap_obj = read_obj(cmap_ref);
            if (cmap_obj.is_stream && !cmap_obj.stream.empty()) {
                std::vector<uint8_t> cmap_stream = decode_stream_data(cmap_obj.stream, cmap_obj.dict, this);
                if (cmap_stream.empty()) {
                    cmap_stream = cmap_obj.stream;
                }

                cmap = parse_tounicode_cmap(cmap_stream);
            }
        }

        if (cmap.empty()) {
            std::string to_unicode_name = parse_name_value_after_key(font_obj.dict, "/ToUnicode");
            if (!to_unicode_name.empty()) {
                const auto& named_cmap = load_system_unicode_cmap_by_name(to_unicode_name);
                if (!named_cmap.empty()) {
                    cmap = named_cmap;
                }
            }
        }

std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        if (base_font_name.empty() && is_type0_subtype) {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                base_font_name = parse_name_value_after_key(cid_font_obj.dict, "/BaseFont");
            }
        }
        std::string lower_font = to_lower_ascii(normalize_pdf_font_name(base_font_name));
        

        for (auto it_cmap = cmap.begin(); it_cmap != cmap.end(); ) {
            bool has_invalid = false;
            for (int& ucs : it_cmap->second) {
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
                // Preserve the code before dropping an unusable C0 mapping so
                // the embedded-glyph OCR can repair just this entry below.
                if (it_cmap->second.size() == 1) {
                    const int cp = it_cmap->second.front();
                    if (cp >= 0 && cp < 32 && cp != 9 && cp != 10 && cp != 13) {
                        micro_ocr_candidate_codes.insert(it_cmap->first);
                    }
                }
                it_cmap = cmap.erase(it_cmap);
            } else {
                ++it_cmap;
            }
        }

        if (is_type0_subtype && cmap.empty()) {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());

                std::string cid_system_info_dict;
                int cid_system_info_ref = parse_ref_id_after_key(cid_font_obj.dict, "/CIDSystemInfo");
                if (cid_system_info_ref > 0) {
                    WinPdfObject cid_system_info_obj = read_obj(cid_system_info_ref);
                    cid_system_info_dict = cid_system_info_obj.dict;
                }
                if (cid_system_info_dict.empty()) {
                    extract_inline_dict_after_key(cid_font_obj.dict, "/CIDSystemInfo", cid_system_info_dict);
                }

                cid_collection = build_cid_collection_name_from_cidsysteminfo(cid_system_info_dict);
                std::string temp_enc = parse_name_value_after_key(font_obj.dict, "/Encoding");
                bool is_utf16_encoding = (temp_enc.find("UTF16") != std::string::npos || temp_enc.find("UCS2") != std::string::npos);
                if (!cid_collection.empty() && !is_utf16_encoding) {
                    const auto& cid_fallback = load_collection_unicode_cmap(cid_collection);
                    if (!cid_fallback.empty()) {
                        cmap = cid_fallback;
                    }
                }
            }
        }

        std::string encoding_dict;
        std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
        if (encoding_name.empty()) {
            int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
            if (encoding_ref > 0) {
                WinPdfObject enc_obj = read_obj(encoding_ref);
                encoding_dict = enc_obj.dict;
                encoding_name = parse_name_value_after_key(enc_obj.dict, "/BaseEncoding");
                if (encoding_name.empty()) {
                    encoding_name = parse_name_value_after_key(enc_obj.body, "/BaseEncoding");
                }
            }
        }
        if (encoding_dict.empty()) {
            extract_inline_dict_after_key(font_obj.dict, "/Encoding", encoding_dict);
            if (!encoding_dict.empty() && encoding_name.empty()) {
                encoding_name = parse_name_value_after_key(encoding_dict, "/BaseEncoding");
            }
        }

        std::map<int, std::string> diff_names;
        if (!encoding_dict.empty()) {
            std::map<int, int> dummy;
            apply_differences_to_map(encoding_dict, dummy, &diff_names);
        }

        if (!is_type0_subtype) {
            std::map<int, int> fallback = build_encoding_map(encoding_name);
            if (fallback.empty()) {
                fallback = make_identity_encoding_map();
            }

            if (!encoding_dict.empty()) {
                apply_differences_to_map(encoding_dict, fallback);
            }

            if (!fallback.empty()) {
                for (const auto& kv : fallback) {
                    if (cmap.find(kv.first) == cmap.end()) {
                        cmap[kv.first] = {kv.second};
                    }
                }
            }
        }

#ifdef WINEXTRACT_USE_FREETYPE
        // Only attempt OCR for explicitly broken C0 mappings or unknown glyph
        // names from /Differences. Valid ToUnicode/encoding entries remain
        // untouched, and OCR uses only this font's embedded outline.
        auto has_invalid_single_mapping = [](const std::unordered_map<int, std::vector<int>>& map, int code) {
            auto found = map.find(code);
            if (found == map.end() || found->second.empty()) return true;
            if (found->second.size() != 1) return false;
            const int cp = found->second.front();
            return cp == 0 || cp == 0xFFFD ||
                   (cp < 32 && cp != 9 && cp != 10 && cp != 13) ||
                   (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF;
        };

        for (const auto& difference : diff_names) {
            if (glyph_name_to_unicode(difference.second) > 0) {
                continue;
            }
            const std::string lower_glyph_name = to_lower_ascii(difference.second);
            const bool is_subset_gid_name = lower_glyph_name.size() > 3 &&
                lower_glyph_name.compare(0, 3, "gid") == 0 &&
                std::all_of(lower_glyph_name.begin() + 3, lower_glyph_name.end(),
                            [](unsigned char ch) { return std::isdigit(ch) != 0; });
            if (!is_subset_gid_name) {
                continue;
            }
            if (has_invalid_single_mapping(cmap, difference.first)) {
                micro_ocr_candidate_codes.insert(difference.first);
            }
        }

        if (!micro_ocr_candidate_codes.empty()) {
            fill_missing_unicode_from_freetype(
                font_obj, cmap, diff_names, micro_ocr_candidate_codes);
        }
#endif

        if (is_type3_subtype) {
            apply_type3_ascii_fallback(cmap);
        }

        const std::unordered_map<int, int>* final_fallback = nullptr;
        if (lower_font.find("cmmi") != std::string::npos) {
            final_fallback = &get_oml_mapping();
        } else if (lower_font.find("cmsy") != std::string::npos) {
            final_fallback = &get_oms_mapping();
        } else if (lower_font.find("symbol") != std::string::npos) {
            final_fallback = &get_symbol_mapping();
        } else if (lower_font.find("zapfdingbats") != std::string::npos || lower_font.find("dingbats") != std::string::npos) {
            final_fallback = &get_zapf_dingbats_mapping();
        }

            if (final_fallback) {
                for (int i = 0; i <= 255; ++i) {
                    if (cmap.find(i) == cmap.end() || cmap[i].empty() || cmap[i][0] < 32 || cmap[i][0] == 0xFFFD) {
                        auto it_fallback = final_fallback->find(i);
                        if (it_fallback != final_fallback->end()) {
                            cmap[i] = {it_fallback->second};
                        }
                    }
                }
            }


        if (!cmap.empty()) {
            cached_unicode_maps[font_obj_id] = std::make_shared<const std::unordered_map<int, WinUnicodeSequence>>(std::move(cmap));
            out[it.first] = cached_unicode_maps[font_obj_id];
        } else {
            cached_unicode_maps[font_obj_id] = std::make_shared<const std::unordered_map<int, WinUnicodeSequence>>();
            out[it.first] = cached_unicode_maps[font_obj_id];
        }
    }

    return out;
}

WinFontCodeBytesMap WinPdfDocument::get_page_font_code_bytes_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontCodeBytesMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    const WinFontCodeSpaceMap code_space_map = get_page_font_codespace_map(page_idx);

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) {
        return out;
    }

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& it : font_refs) {
        int font_obj_id = it.second;
        if (cached_code_bytes_maps.count(font_obj_id)) {
            out[it.first] = cached_code_bytes_maps[font_obj_id];
            continue;
        }

        WinPdfObject font_obj = read_obj(font_obj_id);
        int code_bytes = 1;
        bool is_type0 = (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") ||
                        (font_obj.dict.find("/Subtype /Type0") != std::string::npos) ||
                        (font_obj.dict.find("/Subtype/Type0") != std::string::npos) ||
                        (font_obj.dict.find("/Encoding /Identity-H") != std::string::npos) ||
                        (font_obj.dict.find("/Encoding/Identity-H") != std::string::npos);
        if (is_type0) {
            code_bytes = 2;
            auto cs_it = code_space_map.find(it.first);
            if (cs_it != code_space_map.end()) {
                for (const auto& r : *cs_it->second) {
                    if (r.nbytes > code_bytes) {
                        code_bytes = r.nbytes;
                    }
                }
            }
        }

        int result = std::max(1, code_bytes);
        cached_code_bytes_maps[font_obj_id] = result;
        out[it.first] = result;
    }

    return out;
}

WinFontCodeSpaceMap WinPdfDocument::get_page_font_codespace_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontCodeSpaceMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) {
        return out;
    }

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& it : font_refs) {
        int font_obj_id = it.second;
        if (cached_codespace_maps.count(font_obj_id)) {
            out[it.first] = cached_codespace_maps[font_obj_id];
            continue;
        }

        WinPdfObject font_obj = read_obj(font_obj_id);
        if (parse_name_value_after_key(font_obj.dict, "/Subtype") != "Type0") {
            continue;
        }

        std::vector<WinCodeSpaceRange> ranges;

        int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
        if (encoding_ref > 0) {
            WinPdfObject enc_obj = read_obj(encoding_ref);
            if (enc_obj.is_stream && !enc_obj.stream.empty()) {
                std::vector<uint8_t> cmap_stream = decode_stream_data(enc_obj.stream, enc_obj.dict, this);
                if (cmap_stream.empty()) {
                    cmap_stream = enc_obj.stream;
                }
                if (!cmap_stream.empty()) {
                    ranges = parse_cmap_codespace_ranges(cmap_stream);
                }
            }
        }

        if (ranges.empty()) {
            std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
            if (ranges.empty() && (encoding_name == "Identity-H" || encoding_name == "Identity-V")) {
                WinCodeSpaceRange r;
                r.nbytes = 2;
                r.low = 0x0000u;
                r.high = 0xFFFFu;
                ranges.push_back(r);
            }
        }

        if (ranges.empty()) {
            int cmap_ref = parse_ref_id_after_key(font_obj.dict, "/ToUnicode");
            if (cmap_ref > 0) {
                WinPdfObject cmap_obj = read_obj(cmap_ref);
                if (cmap_obj.is_stream && !cmap_obj.stream.empty()) {
                    std::vector<uint8_t> cmap_stream = decode_stream_data(cmap_obj.stream, cmap_obj.dict, this);
                    if (cmap_stream.empty()) {
                        cmap_stream = cmap_obj.stream;
                    }
                    if (!cmap_stream.empty()) {
                        ranges = parse_cmap_codespace_ranges(cmap_stream);
                    }
                }
            }
        }

        if (!ranges.empty()) {
            cached_codespace_maps[font_obj_id] = std::make_shared<const std::vector<WinCodeSpaceRange>>(std::move(ranges));
            out[it.first] = cached_codespace_maps[font_obj_id];
        } else {
            cached_codespace_maps[font_obj_id] = std::make_shared<const std::vector<WinCodeSpaceRange>>();
            out[it.first] = cached_codespace_maps[font_obj_id];
        }
    }

    return out;
}

WinFontMatrixMap WinPdfDocument::get_page_font_matrix_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontMatrixMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) {
        return out;
    }

    auto extract_balanced_array = [](const std::string& src, size_t arr_start, std::string& out_array) -> bool {
        if (arr_start == std::string::npos || arr_start >= src.size() || src[arr_start] != '[') {
            return false;
        }
        int depth = 0;
        for (size_t i = arr_start; i < src.size(); ++i) {
            if (src[i] == '[') {
                ++depth;
            } else if (src[i] == ']') {
                --depth;
                if (depth == 0) {
                    out_array = src.substr(arr_start, i - arr_start + 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return false;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return false;
        }

        if (dict[pos] == '[') {
            return extract_balanced_array(dict, pos, out_array);
        }

        int ref_id = 0;
        int ref_gen = 0;
        if (wz_parse_obj_ref(dict.c_str() + pos, ref_id, ref_gen) && ref_id > 0) {
            WinPdfObject arr_obj = read_obj(ref_id);
            std::string src = !arr_obj.body.empty() ? arr_obj.body : arr_obj.dict;
            size_t arr_start = src.find('[');
            if (arr_start != std::string::npos) {
                return extract_balanced_array(src, arr_start, out_array);
            }
        }

        return false;
    };

    auto parse_matrix_array = [](const std::string& array_text, std::array<float, 6>& out_matrix) -> bool {
        size_t arr_start = array_text.find('[');
        size_t arr_end = array_text.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return false;
        }

        const char* p = array_text.c_str() + arr_start + 1;
        const char* end = array_text.c_str() + arr_end;
        double v[6] = {0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 6; ++i) {
            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            if (p >= end) {
                return false;
            }

            char* end_ptr = nullptr;
            v[i] = wz_strtod(p, &end_ptr);
            if (end_ptr == p || end_ptr > end) {
                return false;
            }
            p = end_ptr;
        }

        out_matrix = {
            static_cast<float>(v[0]), static_cast<float>(v[1]),
            static_cast<float>(v[2]), static_cast<float>(v[3]),
            static_cast<float>(v[4]), static_cast<float>(v[5])
        };
        return true;
    };

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& it : font_refs) {
        int font_obj_id = it.second;
        if (cached_matrix_maps.count(font_obj_id)) {
            out[it.first] = cached_matrix_maps[font_obj_id];
            continue;
        }

        WinPdfObject font_obj = read_obj(font_obj_id);
        std::array<float, 6> matrix = {1, 0, 0, 1, 0, 0};

        std::string matrix_array;
        bool has_matrix = false;
        if (extract_array_after_key(font_obj.dict, "/FontMatrix", matrix_array)) {
            has_matrix = parse_matrix_array(matrix_array, matrix);
        }

        if (!has_matrix && parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                if (extract_array_after_key(cid_font_obj.dict, "/FontMatrix", matrix_array)) {
                    has_matrix = parse_matrix_array(matrix_array, matrix);
                }
            }
        }

        cached_matrix_maps[font_obj_id] = matrix;
        out[it.first] = matrix;
    }

    return out;
}

static int detect_pdf_font_wmode(WinPdfDocument* resolver,
                                 const WinPdfObject& font_obj,
                                 int encoding_ref) {
    std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
    std::string cmap_text;
    std::string inherited_cmap_name = parse_name_value_after_key(font_obj.dict, "/UseCMap");
    if (encoding_ref > 0 && resolver != nullptr) {
        const WinPdfObject encoding_obj = resolver->read_obj(encoding_ref);
        if (encoding_name.empty()) {
            encoding_name = parse_name_value_after_key(encoding_obj.dict, "/CMapName");
            if (encoding_name.empty()) {
                encoding_name = parse_name_value_after_key(encoding_obj.body, "/CMapName");
            }
        }
        if (inherited_cmap_name.empty()) {
            inherited_cmap_name = parse_name_value_after_key(encoding_obj.dict, "/UseCMap");
            if (inherited_cmap_name.empty()) {
                inherited_cmap_name = parse_name_value_after_key(encoding_obj.body, "/UseCMap");
            }
        }
        const std::vector<uint8_t> decoded = encoding_obj.is_stream
            ? decode_stream_data(encoding_obj.stream, encoding_obj.dict, resolver)
            : std::vector<uint8_t>();
        const std::vector<uint8_t>& source = decoded.empty() ? encoding_obj.stream : decoded;
        if (!source.empty()) {
            cmap_text.assign(source.begin(), source.end());
        } else if (encoding_name.empty()) {
            cmap_text = encoding_obj.body;
        }
    }

    auto vertical_cmap_name = [](const std::string& name) {
        return name == "Identity-V" ||
               (name.size() >= 2 && name.compare(name.size() - 2, 2, "-V") == 0);
    };
    if (vertical_cmap_name(encoding_name)) {
        return 1;
    }

    const size_t wmode_pos = cmap_text.find("WMode");
    if (wmode_pos != std::string::npos) {
        size_t pos = wmode_pos + 5;
        while (pos < cmap_text.size() && std::isspace(static_cast<unsigned char>(cmap_text[pos]))) {
            ++pos;
        }
        char* end = nullptr;
        const long value = std::strtol(cmap_text.c_str() + pos, &end, 10);
        if (end != cmap_text.c_str() + pos && value == 1) {
            return 1;
        }
    }

    if (vertical_cmap_name(inherited_cmap_name)) {
        return 1;
    }

    const size_t usecmap_pos = cmap_text.find("usecmap");
    if (usecmap_pos != std::string::npos) {
        size_t token_end = usecmap_pos;
        while (token_end > 0 && std::isspace(static_cast<unsigned char>(cmap_text[token_end - 1]))) {
            --token_end;
        }
        size_t token_start = token_end;
        while (token_start > 0 && !std::isspace(static_cast<unsigned char>(cmap_text[token_start - 1]))) {
            --token_start;
        }
        std::string base_name = cmap_text.substr(token_start, token_end - token_start);
        if (!base_name.empty() && base_name.front() == '/') base_name.erase(base_name.begin());
        if (vertical_cmap_name(base_name)) {
            return 1;
        }
    }
    return 0;
}

WinFontVerticalMetricsMap WinPdfDocument::get_page_font_vertical_metrics_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontVerticalMetricsMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) {
        return out;
    }

    const WinFontMatrixMap font_matrix_map = get_page_font_matrix_map(page_idx);

    auto extract_balanced_array = [](const std::string& src, size_t arr_start, std::string& out_array) -> bool {
        if (arr_start == std::string::npos || arr_start >= src.size() || src[arr_start] != '[') {
            return false;
        }

        int depth = 0;
        for (size_t i = arr_start; i < src.size(); ++i) {
            if (src[i] == '[') {
                ++depth;
            } else if (src[i] == ']') {
                --depth;
                if (depth == 0) {
                    out_array = src.substr(arr_start, i - arr_start + 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return false;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return false;
        }

        if (dict[pos] == '[') {
            return extract_balanced_array(dict, pos, out_array);
        }

        int ref_id = 0;
        int ref_gen = 0;
        if (wz_parse_obj_ref(dict.c_str() + pos, ref_id, ref_gen) && ref_id > 0) {
            WinPdfObject arr_obj = read_obj(ref_id);
            std::string src = !arr_obj.body.empty() ? arr_obj.body : arr_obj.dict;
            size_t arr_start = src.find('[');
            if (arr_start != std::string::npos) {
                return extract_balanced_array(src, arr_start, out_array);
            }
        }

        return false;
    };

    auto parse_bbox_array = [](const std::string& array_text, std::array<float, 4>& out_bbox) -> bool {
        size_t arr_start = array_text.find('[');
        size_t arr_end = array_text.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return false;
        }

        const char* p = array_text.c_str() + arr_start + 1;
        const char* end = array_text.c_str() + arr_end;
        double v[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            if (p >= end) {
                return false;
            }

            char* end_ptr = nullptr;
            v[i] = wz_strtod(p, &end_ptr);
            if (end_ptr == p || end_ptr > end) {
                return false;
            }
            p = end_ptr;
        }

        out_bbox = {
            static_cast<float>(v[0]),
            static_cast<float>(v[1]),
            static_cast<float>(v[2]),
            static_cast<float>(v[3])
        };
        return true;
    };

    auto parse_float_after = [&](const std::string& dict, const std::string& key, double fallback) -> double {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return fallback;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return fallback;
        }

        char* end_ptr = nullptr;
        double v = wz_strtod(dict.c_str() + pos, &end_ptr);
        if (end_ptr == dict.c_str() + pos) {
            return fallback;
        }
        return v;
    };

    auto parse_metrics_from_descriptor = [&](const std::string& descriptor_dict,
                                             WinFontVerticalMetrics& metrics) -> bool {
        if (descriptor_dict.empty()) {
            return false;
        }

        bool has_value = false;
        const double ascent = parse_float_after(descriptor_dict, "/Ascent", std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(ascent) && std::fabs(ascent) > 0.001) {
            metrics.ascender = static_cast<float>(std::fabs(ascent / 1000.0));
            has_value = true;
        }

        const double descent = parse_float_after(descriptor_dict, "/Descent", std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(descent) && std::fabs(descent) > 0.001) {
            metrics.descender = static_cast<float>(descent / 1000.0);
            if (metrics.descender > 0.0f) {
                metrics.descender = -metrics.descender;
            }
            has_value = true;
        }

        metrics.flags = static_cast<int>(parse_float_after(descriptor_dict, "/Flags", 0.0));
        metrics.font_weight = static_cast<float>(parse_float_after(descriptor_dict, "/FontWeight", 400.0));

        return has_value;
    };

    auto resolve_font_descriptor_dict = [&](const WinPdfObject& font_obj, std::string& descriptor_dict) -> bool {
        descriptor_dict.clear();

        auto read_descriptor_from_dict = [&](const std::string& dict) -> bool {
            int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
            if (descriptor_ref > 0) {
                WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                descriptor_dict = descriptor_obj.dict;
            }
            if (descriptor_dict.empty()) {
                extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
            }
            return !descriptor_dict.empty();
        };

        if (read_descriptor_from_dict(font_obj.dict)) {
            return true;
        }

        if (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                if (read_descriptor_from_dict(cid_font_obj.dict)) {
                    return true;
                }
            }
        }

        return false;
    };

#ifdef WINEXTRACT_USE_FREETYPE
    auto fill_metrics_from_freetype = [&](const WinPdfObject& font_obj, WinFontVerticalMetrics& metrics) -> bool {
        FT_Library library = get_freetype_library();
        if (!library) {
            return false;
        }

        std::string descriptor_dict;
        resolve_font_descriptor_dict(font_obj, descriptor_dict);

        std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        base_font_name = normalize_pdf_font_name(base_font_name);

        FT_Face face = nullptr;
        std::vector<uint8_t> font_bytes;

        if (!descriptor_dict.empty()) {
            int font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile3");

            if (font_file_ref > 0) {
                WinPdfObject font_file_obj = read_obj(font_file_ref);
                if (font_file_obj.is_stream && !font_file_obj.stream.empty()) {
                    font_bytes = decode_stream_data(font_file_obj.stream, font_file_obj.dict, this);
                    if (font_bytes.empty()) {
                        font_bytes = font_file_obj.stream;
                    }
                    if (!font_bytes.empty()) {
                        if (FT_New_Memory_Face(library,
                                               reinterpret_cast<const FT_Byte*>(font_bytes.data()),
                                               static_cast<FT_Long>(font_bytes.size()),
                                               0,
                                               &face) != 0) {
                            face = nullptr;
                        }
                    }
                }
            }
        }

        if (!face) {
            std::vector<std::string> system_candidates = get_system_font_candidates(base_font_name);
            for (const std::string& candidate : system_candidates) {
                if (FT_New_Face(library, candidate.c_str(), 0, &face) == 0) {
                    break;
                }
            }
        }

        if (!face) {
            return false;
        }

        const FT_Long units_per_em = (face->units_per_EM > 0) ? face->units_per_EM : 1000;
        const int LOAD_FLAGS = FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP | FT_LOAD_IGNORE_TRANSFORM;
        const FT_Long num_glyphs = face->num_glyphs;

        float asc_max = 0.0f;
        float desc_min = 0.0f;
        bool got_bounds = false;
        int success_count = 0;

        for (FT_Long gid = 0; gid < num_glyphs; ++gid) {
            if (FT_Load_Glyph(face, static_cast<FT_UInt>(gid), LOAD_FLAGS) != 0) continue;
            success_count++;

            FT_BBox cbox;
            if (face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_contours > 0) {
                FT_Outline_Get_CBox(&face->glyph->outline, &cbox);
            } else {
                const FT_Glyph_Metrics& gm = face->glyph->metrics;
                cbox.xMin = gm.horiBearingX;
                cbox.yMin = gm.horiBearingY - gm.height;
                cbox.xMax = gm.horiBearingX + gm.width;
                cbox.yMax = gm.horiBearingY;
            }

            const float y_max = static_cast<float>(cbox.yMax) / static_cast<float>(units_per_em);
            const float y_min = static_cast<float>(cbox.yMin) / static_cast<float>(units_per_em);

            if (!got_bounds) {
                asc_max = y_max;
                desc_min = y_min;
                got_bounds = true;
            } else {
                if (y_max > asc_max) asc_max = y_max;
                if (y_min < desc_min) desc_min = y_min;
            }
        }
        // Initialize with global font metrics
        if (face->ascender != 0) {
            metrics.ascender = static_cast<float>(face->ascender) / static_cast<float>(units_per_em);
            if (metrics.ascender < 0.0f) metrics.ascender = -metrics.ascender;
        } else {
            metrics.ascender = 0.8f;
        }
        
        if (face->descender != 0) {
            metrics.descender = static_cast<float>(face->descender) / static_cast<float>(units_per_em);
            if (metrics.descender > 0.0f) metrics.descender = -metrics.descender;
        } else {
            metrics.descender = -0.2f;
        }

        if (got_bounds) {
            if (asc_max > metrics.ascender) metrics.ascender = asc_max;
            if (desc_min < metrics.descender) metrics.descender = desc_min;
        }

        FT_Done_Face(face);
        return got_bounds || (face != nullptr);
    };
#endif

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& entry : font_refs) {
        int font_obj_id = entry.second;
        WinPdfObject font_obj = read_obj(font_obj_id);
        const int wmode = detect_pdf_font_wmode(
            this, font_obj, parse_ref_id_after_key(font_obj.dict, "/Encoding"));
        if (cached_vertical_metrics_maps.count(font_obj_id)) {
            WinFontVerticalMetrics metrics = cached_vertical_metrics_maps[font_obj_id];
            metrics.wmode = wmode;
            cached_vertical_metrics_maps[font_obj_id] = metrics;
            out[entry.first] = metrics;
            continue;
        }

        const std::string base_font_name = normalize_pdf_font_name(parse_name_value_after_key(font_obj.dict, "/BaseFont"));
        const bool is_type3_subtype = is_type3_font_subtype(parse_name_value_after_key(font_obj.dict, "/Subtype"));

        WinFontVerticalMetrics metrics = get_base14_vertical_metrics(base_font_name);
        metrics.base_font = base_font_name;
        metrics.wmode = wmode;

        std::string descriptor_dict;
        const bool has_descriptor = resolve_font_descriptor_dict(font_obj, descriptor_dict);
        bool has_metrics = false;
        if (has_descriptor) {
            has_metrics = parse_metrics_from_descriptor(descriptor_dict, metrics);
        }

        if (!has_metrics && is_type3_subtype) {
            std::string bbox_array;
            std::array<float, 4> bbox = {0, 0, 0, 0};
            if (extract_array_after_key(font_obj.dict, "/FontBBox", bbox_array) && parse_bbox_array(bbox_array, bbox)) {
                std::array<float, 6> matrix = {0.001f, 0, 0, 0.001f, 0, 0};
                auto mit = font_matrix_map.find(entry.first);
                if (mit != font_matrix_map.end()) {
                    matrix = mit->second;
                }

                auto transform_point = [&](float x, float y) -> Vec2 {
                    return {
                        x * matrix[0] + y * matrix[2] + matrix[4],
                        x * matrix[1] + y * matrix[3] + matrix[5]
                    };
                };

                Vec2 p0 = transform_point(bbox[0], bbox[1]);
                Vec2 p1 = transform_point(bbox[0], bbox[3]);
                Vec2 p2 = transform_point(bbox[2], bbox[1]);
                Vec2 p3 = transform_point(bbox[2], bbox[3]);

                metrics.ascender = std::max({p0.y, p1.y, p2.y, p3.y});
                metrics.descender = std::min({p0.y, p1.y, p2.y, p3.y});
                has_metrics = true;
            }
        }

#ifdef WINEXTRACT_USE_FREETYPE
        if (!has_metrics) {
            fill_metrics_from_freetype(font_obj, metrics);
        }
#endif

        if (!std::isfinite(metrics.ascender) || metrics.ascender <= 0.01f) {
            metrics.ascender = 0.8f;
        }
        if (!std::isfinite(metrics.descender) || metrics.descender >= -0.01f) {
            metrics.descender = -0.2f;
        }

        metrics.ascender = std::min(metrics.ascender, 3.0f);
        metrics.descender = std::max(metrics.descender, -3.0f);

        populate_font_flags_and_properties(metrics);
        cached_vertical_metrics_maps[font_obj_id] = metrics;
        out[entry.first] = metrics;
    }

    return out;
}

WinExtGStateMap WinPdfDocument::parse_ext_gstate_map_from_resources(const std::string& resources_dict) {
    WinExtGStateMap out;
    if (resources_dict.empty()) return out;

    std::string ext_dict;
    const int ext_ref = parse_ref_id_after_key(resources_dict, "/ExtGState");
    if (ext_ref > 0) {
        const WinPdfObject ext_obj = read_obj(ext_ref);
        ext_dict = !ext_obj.dict.empty() ? ext_obj.dict : extract_first_dict_fragment(ext_obj.body);
    }
    if (ext_dict.empty()) extract_inline_dict_after_key(resources_dict, "/ExtGState", ext_dict);
    if (ext_dict.empty()) return out;

    const auto entries = parse_pdf_dict_entries(ext_dict);
    for (const auto& entry : entries) {
        std::string state_dict = trim_copy(entry.second);
        if (state_dict.empty()) continue;

        int state_ref = 0;
        int state_gen = 0;
        if (wz_parse_obj_ref(state_dict.c_str(), state_ref, state_gen) && state_ref > 0) {
            const WinPdfObject state_obj = read_obj(state_ref);
            state_dict = !state_obj.dict.empty() ? state_obj.dict : extract_first_dict_fragment(state_obj.body);
        } else if (state_dict.find("<<") != 0) {
            std::string inline_state;
            extract_inline_dict_after_key(ext_dict, "/" + entry.first, inline_state);
            if (!inline_state.empty()) state_dict = std::move(inline_state);
        }
        if (state_dict.empty()) continue;

        const auto state_entries = parse_pdf_dict_entries(state_dict);
        WinSceneGraphicsState state;
        state.has_fill_alpha = state_entries.find("ca") != state_entries.end();
        state.has_stroke_alpha = state_entries.find("CA") != state_entries.end();
        state.has_alpha_is_shape = state_entries.find("AIS") != state_entries.end();
        state.has_text_knockout = state_entries.find("TK") != state_entries.end();
        state.has_blend_mode = state_entries.find("BM") != state_entries.end();
        state.has_soft_mask = state_entries.find("SMask") != state_entries.end();
        state.has_overprint_fill = state_entries.find("op") != state_entries.end();
        state.has_overprint_stroke = state_entries.find("OP") != state_entries.end();
        state.has_overprint_mode = state_entries.find("OPM") != state_entries.end();
        state.has_rendering_intent = state_entries.find("RI") != state_entries.end();
        state.has_flatness_tolerance = state_entries.find("FL") != state_entries.end();
        state.has_line_cap = state_entries.find("LC") != state_entries.end();
        state.has_line_join = state_entries.find("LJ") != state_entries.end();
        state.has_miter_limit = state_entries.find("ML") != state_entries.end();
        state.has_line_width = state_entries.find("LW") != state_entries.end();
        state.has_dash_pattern = state_entries.find("D") != state_entries.end();
        state.fill_alpha = std::clamp(parse_float_from_dict_entries(state_entries, "ca", 1.0f), 0.0f, 1.0f);
        state.stroke_alpha = std::clamp(parse_float_from_dict_entries(state_entries, "CA", 1.0f), 0.0f, 1.0f);
        state.overprint_fill = to_lower_ascii(trim_copy(state_entries.count("op") ? state_entries.at("op") : "false")) == "true";
        state.overprint_stroke = to_lower_ascii(trim_copy(state_entries.count("OP") ? state_entries.at("OP") : "false")) == "true";
        state.overprint_mode = static_cast<int>(parse_float_from_dict_entries(state_entries, "OPM", 0.0f));
        if (const auto ri_it = state_entries.find("RI"); ri_it != state_entries.end()) {
            state.rendering_intent = trim_copy(ri_it->second);
            if (!state.rendering_intent.empty() && state.rendering_intent.front() == '/') {
                state.rendering_intent.erase(state.rendering_intent.begin());
            }
            if (state.rendering_intent.empty()) state.has_rendering_intent = false;
        }
        if (state.has_flatness_tolerance) {
            state.flatness_tolerance = std::clamp(
                parse_float_from_dict_entries(state_entries, "FL", 1.0f), 0.0f, 100.0f);
        }
        state.line_width = std::max(0.0f, parse_float_from_dict_entries(state_entries, "LW", 1.0f));
        state.line_cap = static_cast<int>(parse_float_from_dict_entries(state_entries, "LC", 0.0f));
        state.line_join = static_cast<int>(parse_float_from_dict_entries(state_entries, "LJ", 0.0f));
        state.miter_limit = parse_float_from_dict_entries(state_entries, "ML", 10.0f);
        if (auto ais_it = state_entries.find("AIS"); ais_it != state_entries.end()) {
            const std::string value = to_lower_ascii(trim_copy(ais_it->second));
            state.alpha_is_shape = value == "true";
        }
        if (auto tk_it = state_entries.find("TK"); tk_it != state_entries.end()) {
            const std::string value = to_lower_ascii(trim_copy(tk_it->second));
            state.text_knockout = value == "true";
        }

        auto blend_it = state_entries.find("BM");
        if (blend_it != state_entries.end()) {
            std::string blend = trim_copy(blend_it->second);
            state.blend_mode_raw = blend;
            size_t pos = 0;
            if (pos < blend.size() && blend[pos] == '[') ++pos;
            std::string name;
            if (parse_pdf_name_token_text(blend, pos, blend.size(), name)) state.blend_mode = std::move(name);
        }

        auto dash_it = state_entries.find("D");
        if (dash_it != state_entries.end()) {
            const auto dash_parts = split_pdf_array_items(trim_copy(dash_it->second));
            if (dash_parts.size() >= 2) {
                state.dashes = parse_float_array_expr(dash_parts[0]);
                parse_float_token_strict(dash_parts[1], state.dash_phase);
            }
        }

        auto mask_it = state_entries.find("SMask");
        if (mask_it != state_entries.end()) {
            std::string mask_value = trim_copy(mask_it->second);
            int mask_ref = 0, mask_gen = 0;
            if (wz_parse_obj_ref(mask_value.c_str(), mask_ref, mask_gen) && mask_ref > 0) {
                const WinPdfObject mask_object = read_obj(mask_ref);
                mask_value = !mask_object.dict.empty() ? mask_object.dict : extract_first_dict_fragment(mask_object.body);
            }
            if (mask_value.find("/None") == 0) {
                state.soft_mask_mode = "None";
            } else {
                const std::string mask_dict = extract_first_dict_fragment(mask_value);
                if (!mask_dict.empty()) {
                    state.soft_mask_dictionary = mask_dict;
                    state.soft_mask_mode = parse_name_value_after_key(mask_dict, "/S");
                    if (state.soft_mask_mode.empty()) state.soft_mask_mode = "Unknown";
                    state.soft_mask_obj_id = parse_ref_id_after_key(mask_dict, "/G");
                    state.soft_mask_transfer_obj_id = parse_ref_id_after_key(mask_dict, "/TR");
                    const auto mask_entries = parse_pdf_dict_entries(mask_dict);
                    state.soft_mask_background = parse_float_array_from_dict_entries(mask_entries, "BC");
                } else {
                    state.soft_mask_mode = "Unknown";
                }
            }
        }
        out[entry.first] = std::move(state);
    }
    return out;
}

WinExtGStateMap WinPdfDocument::get_page_ext_gstate_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached = cached_page_ext_gstate_maps.find(page_idx);
    if (cached != cached_page_ext_gstate_maps.end()) return cached->second;

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);

    WinExtGStateMap out = parse_ext_gstate_map_from_resources(resources_dict);
    cached_page_ext_gstate_maps[page_idx] = out;
    return out;
}

WinPagePaintResourceMap WinPdfDocument::parse_page_paint_resources(
    const std::string& resources_dict, const std::string& resource_key) {
    WinPagePaintResourceMap out;
    if (resources_dict.empty() || resource_key.empty()) return out;

    std::string resource_dict;
    const int resource_dict_id = parse_ref_id_after_key(resources_dict, "/" + resource_key);
    if (resource_dict_id > 0) {
        const WinPdfObject resource_object = read_obj(resource_dict_id);
        resource_dict = !resource_object.dict.empty() ? resource_object.dict :
                        extract_first_dict_fragment(resource_object.body);
    }
    if (resource_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/" + resource_key, resource_dict);
    }
    if (resource_dict.empty()) return out;

    for (const auto& entry : parse_pdf_dict_entries(resource_dict)) {
        WinPagePaintResource resource;
        const std::string value = trim_copy(entry.second);
        int object_id = 0;
        int generation = 0;
        if (wz_parse_obj_ref(value.c_str(), object_id, generation) && object_id > 0) {
            const WinPdfObject object = read_obj(object_id);
            resource.obj_id = object_id;
            resource.dictionary = !object.dict.empty() ? object.dict : extract_first_dict_fragment(object.body);
            if (object.is_stream) {
                resource.stream = std::make_shared<const std::vector<uint8_t>>(object.stream);
            }
        } else {
            resource.dictionary = value;
        }
        out[entry.first] = std::move(resource);
    }
    return out;
}

WinPagePaintResourceMap WinPdfDocument::get_page_shading_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached = cached_page_shading_maps.find(page_idx);
    if (cached != cached_page_shading_maps.end()) return cached->second;
    const std::string& resources_dict = get_page_resources_dictionary(page_idx);
    auto out = parse_page_paint_resources(resources_dict, "Shading");
    cached_page_shading_maps[page_idx] = out;
    return out;
}

WinPagePaintResourceMap WinPdfDocument::get_page_pattern_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached = cached_page_pattern_maps.find(page_idx);
    if (cached != cached_page_pattern_maps.end()) return cached->second;
    const std::string& resources_dict = get_page_resources_dictionary(page_idx);
    auto out = parse_page_paint_resources(resources_dict, "Pattern");
    cached_page_pattern_maps[page_idx] = out;
    return out;
}

std::vector<WinPageAnnotation> WinPdfDocument::get_page_annotations(int page_idx, bool include_structure) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    std::vector<WinPageAnnotation> out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size())) return out;

    const WinPdfObject page_object = read_obj(page_ids[page_idx]);
    const std::vector<int> annotation_ids = parse_ref_array_after_key(page_object.dict, "/Annots");
    // No annotations means no OBJR links to resolve for this page.
    if (annotation_ids.empty()) return out;
    const std::vector<WinPageStructureMark> structure_marks = include_structure
        ? get_page_structure_marks(page_idx) : std::vector<WinPageStructureMark>{};
    out.reserve(annotation_ids.size());
    for (const int annotation_id : annotation_ids) {
        if (annotation_id <= 0) continue;
        const WinPdfObject annotation_object = read_obj(annotation_id);
        WinPageAnnotation annotation;
        annotation.object_id = annotation_id;
        annotation.raw_dictionary = !annotation_object.dict.empty()
            ? annotation_object.dict : extract_first_dict_fragment(annotation_object.body);
        if (annotation.raw_dictionary.empty()) continue;

        const auto annotation_entries = parse_pdf_dict_entries(annotation.raw_dictionary);
        const std::string struct_parent_text = annotation_entries.count("StructParent")
            ? trim_copy(annotation_entries.at("StructParent")) : std::string();
        if (!struct_parent_text.empty()) {
            char* end = nullptr;
            const long key = std::strtol(struct_parent_text.c_str(), &end, 10);
            if (end != struct_parent_text.c_str() && key >= 0 && key <= INT_MAX)
                annotation.struct_parent_key = static_cast<int>(key);
        }
        for (const auto& mark : structure_marks) {
            if (mark.annotation_obj_id != annotation_id) continue;
            annotation.structure_object_id = mark.structure_object_id;
            annotation.structure_parent_object_id = mark.parent_structure_object_id;
            annotation.structure_reading_order = mark.reading_order;
            annotation.structure_role = mark.role;
            annotation.structure_path = mark.structure_path;
            annotation.actual_text = mark.actual_text;
            break;
        }

        annotation.subtype = parse_name_value_after_key(annotation.raw_dictionary, "/Subtype");
        size_t flags_key = 0;
        while ((flags_key = annotation.raw_dictionary.find("/F", flags_key)) != std::string::npos) {
            const size_t after_key = flags_key + 2;
            if (after_key < annotation.raw_dictionary.size() &&
                std::isspace(static_cast<unsigned char>(annotation.raw_dictionary[after_key]))) {
                const char* p = annotation.raw_dictionary.c_str() + after_key;
                while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
                annotation.flags = static_cast<int>(std::strtol(p, nullptr, 10));
                break;
            }
            flags_key = after_key;
        }
        const size_t contents_key = annotation.raw_dictionary.find("/Contents");
        if (contents_key != std::string::npos) {
            size_t value_start = contents_key + 9;
            while (value_start < annotation.raw_dictionary.size() &&
                   std::isspace(static_cast<unsigned char>(annotation.raw_dictionary[value_start]))) ++value_start;
            size_t value_end = value_start;
            if (value_start < annotation.raw_dictionary.size() && annotation.raw_dictionary[value_start] == '(') {
                int depth = 0;
                bool escaped = false;
                for (; value_end < annotation.raw_dictionary.size(); ++value_end) {
                    const char ch = annotation.raw_dictionary[value_end];
                    if (escaped) { escaped = false; continue; }
                    if (ch == '\\') { escaped = true; continue; }
                    if (ch == '(') ++depth;
                    else if (ch == ')' && --depth == 0) { ++value_end; break; }
                }
            } else {
                while (value_end < annotation.raw_dictionary.size() &&
                       !std::isspace(static_cast<unsigned char>(annotation.raw_dictionary[value_end])) &&
                       annotation.raw_dictionary[value_end] != '>') ++value_end;
            }
            if (value_end > value_start) annotation.contents_raw = annotation.raw_dictionary.substr(value_start, value_end - value_start);
        }

        auto extract_array_value = [&](const std::string& dict, const std::string& key,
                                       std::string& array_text) -> bool {
            array_text.clear();
            const auto entries = parse_pdf_dict_entries(dict);
            const auto entry = entries.find(key);
            if (entry == entries.end()) return false;

            std::string value = trim_copy(entry->second);
            if (value.empty()) return false;
            if (value.front() != '[') {
                int array_object_id = 0, array_generation = 0;
                if (!wz_parse_obj_ref(value.c_str(), array_object_id, array_generation) || array_object_id <= 0)
                    return false;
                const WinPdfObject array_object = read_obj(array_object_id);
                value = !array_object.body.empty() ? array_object.body : array_object.dict;
            }

            const size_t start = value.find('[');
            if (start == std::string::npos) return false;
            int depth = 0;
            for (size_t i = start; i < value.size(); ++i) {
                if (value[i] == '[') ++depth;
                else if (value[i] == ']' && --depth == 0) {
                    array_text = value.substr(start, i - start + 1);
                    return true;
                }
            }
            return false;
        };

        std::string rect_array;
        extract_array_value(annotation.raw_dictionary, "Rect", rect_array);
        if (!rect_array.empty()) {
            std::vector<float> values;
            const char* p = rect_array.c_str();
            while (*p && values.size() < 4) {
                char* end = nullptr;
                const float value = std::strtof(p, &end);
                if (end != p) {
                    values.push_back(value);
                    p = end;
                } else {
                    ++p;
                }
            }
            if (values.size() == 4) {
                annotation.rect = {values[0], values[1], values[2], values[3]};
                if (annotation.rect.x0 > annotation.rect.x1) std::swap(annotation.rect.x0, annotation.rect.x1);
                if (annotation.rect.y0 > annotation.rect.y1) std::swap(annotation.rect.y0, annotation.rect.y1);
                annotation.has_rect = true;
            }
        }

        std::string appearance_dict;
        extract_inline_dict_after_key(annotation.raw_dictionary, "/AP", appearance_dict);
        if (appearance_dict.empty()) {
            const int appearance_dict_id = parse_ref_id_after_key(annotation.raw_dictionary, "/AP");
            if (appearance_dict_id > 0) {
                const WinPdfObject appearance_object = read_obj(appearance_dict_id);
                appearance_dict = !appearance_object.dict.empty()
                    ? appearance_object.dict : extract_first_dict_fragment(appearance_object.body);
            }
        }
        if (!appearance_dict.empty()) {
            const auto appearance_entries = parse_pdf_dict_entries(appearance_dict);
            const std::array<const char*, 3> appearance_keys = {"N", "R", "D"};
            const std::array<const char*, 3> appearance_modes = {"normal", "rollover", "down"};
            const std::string annotation_state = parse_name_value_after_key(annotation.raw_dictionary, "/AS");

            auto parse_appearance_numbers = [&](const std::string& dict, const std::string& key,
                                                float* values, size_t count) -> bool {
                std::string array_text;
                if (!extract_array_value(dict, key, array_text)) return false;
                const size_t start = array_text.find('[');
                const size_t end = array_text.rfind(']');
                if (start == std::string::npos || end == std::string::npos || end <= start) return false;
                const char* cursor = array_text.c_str() + start + 1;
                const char* limit = array_text.c_str() + end;
                size_t found = 0;
                while (cursor < limit && found < count) {
                    char* parsed_end = nullptr;
                    const float value = std::strtof(cursor, &parsed_end);
                    if (parsed_end != cursor) {
                        values[found++] = value;
                        cursor = parsed_end;
                    } else {
                        ++cursor;
                    }
                }
                return found == count;
            };

            for (size_t mode_index = 0; mode_index < appearance_keys.size(); ++mode_index) {
                WinPageAnnotationAppearance& appearance = annotation.appearances[mode_index];
                appearance.mode = appearance_modes[mode_index];
                const auto entry = appearance_entries.find(appearance_keys[mode_index]);
                if (entry == appearance_entries.end()) continue;
                appearance.present = true;
                appearance.resource_name = "__WZ_ANN_AP_" + std::to_string(annotation.object_id);
                if (mode_index != 0) appearance.resource_name += "_" + appearance.mode;

                std::string value = trim_copy(entry->second);
                int object_id = 0, generation = 0;
                std::string state_dict;
                auto resolve_stream = [&](const std::string& stream_value, int& resolved_id) -> bool {
                    int ref_id = 0, ref_generation = 0;
                    if (!wz_parse_obj_ref(stream_value.c_str(), ref_id, ref_generation) || ref_id <= 0)
                        return false;
                    const WinPdfObject object = read_obj(ref_id);
                    if (!object.is_stream) return false;
                    resolved_id = ref_id;
                    return true;
                };

                if (wz_parse_obj_ref(value.c_str(), object_id, generation) && object_id > 0) {
                    const WinPdfObject object = read_obj(object_id);
                    if (object.is_stream) {
                        appearance.object_id = object_id;
                    } else {
                        state_dict = !object.dict.empty()
                            ? object.dict : extract_first_dict_fragment(object.body);
                    }
                } else if (value.rfind("<<", 0) == 0) {
                    state_dict = value;
                }

                if (appearance.object_id <= 0 && !state_dict.empty()) {
                    // Any AP mode can be a state dictionary. Select /AS exactly;
                    // use a single-entry fallback only when the choice is unambiguous.
                    const auto states = parse_pdf_dict_entries(state_dict);
                    auto selected = annotation_state.empty() ? states.end() : states.find(annotation_state);
                    if (selected == states.end() && states.size() == 1) selected = states.begin();
                    if (selected != states.end()) {
                        appearance.state_name = selected->first;
                        if (!resolve_stream(trim_copy(selected->second), appearance.object_id))
                            appearance.state_unresolved = true;
                    } else {
                        appearance.state_unresolved = true;
                    }
                } else if (appearance.object_id <= 0) {
                    appearance.state_unresolved = true;
                }

                if (appearance.object_id <= 0) continue;
                const WinPdfObject stream_object = read_obj(appearance.object_id);
                appearance.raw_dictionary = !stream_object.dict.empty()
                    ? stream_object.dict : extract_first_dict_fragment(stream_object.body);
                if (stream_object.is_stream) {
                    appearance.decoded_stream = decode_stream_data(
                        stream_object.stream, appearance.raw_dictionary, this);
                    appearance.stream_decoded = !appearance.decoded_stream.empty();
                    if (!appearance.stream_decoded) {
                        // Preserve raw bytes for diagnostics/source inspection; do not interpret them.
                        appearance.decoded_stream = stream_object.stream;
                    }
                }

                const int resources_id = parse_ref_id_after_key(appearance.raw_dictionary, "/Resources");
                if (resources_id > 0) {
                    const WinPdfObject resources_object = read_obj(resources_id);
                    appearance.resources_dictionary = !resources_object.dict.empty()
                        ? resources_object.dict : extract_first_dict_fragment(resources_object.body);
                }
                if (appearance.resources_dictionary.empty()) {
                    extract_inline_dict_after_key(appearance.raw_dictionary, "/Resources",
                                                  appearance.resources_dictionary);
                }
                appearance.has_bbox = parse_appearance_numbers(
                    appearance.raw_dictionary, "BBox", appearance.bbox.data(), appearance.bbox.size());
                appearance.has_matrix = parse_appearance_numbers(
                    appearance.raw_dictionary, "Matrix", appearance.matrix.data(), appearance.matrix.size());
            }
        }
        out.push_back(std::move(annotation));
    }
    return out;
}

WinColorSpaceMap WinPdfDocument::get_page_color_space_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinColorSpaceMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);


    if (resources_dict.empty()) {
        return out;
    }

    std::string colorspace_dict;
    int colorspace_ref = parse_ref_id_after_key(resources_dict, "/ColorSpace");
    if (colorspace_ref > 0) {
        WinPdfObject colorspace_obj = read_obj(colorspace_ref);
        colorspace_dict = colorspace_obj.dict;
        if (colorspace_dict.empty()) {
            colorspace_dict = extract_first_dict_fragment(colorspace_obj.body);
        }
    }
    if (colorspace_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/ColorSpace", colorspace_dict);
    }

    if (!colorspace_dict.empty()) {
        parse_colorspace_dict_into_map(this, colorspace_dict, out);
    }

    return out;
}

std::shared_ptr<const WinFormXObjectMap> WinPdfDocument::get_page_form_xobject_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    if (cached_page_xobject_maps.count(page_idx)) {
        return cached_page_xobject_maps[page_idx];
    }
    
    auto out_ptr = std::make_shared<WinFormXObjectMap>();
    WinFormXObjectMap& out = *out_ptr;
    
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        cached_page_xobject_maps[page_idx] = out_ptr;
        return out_ptr;
    }

    const std::string& page_resources_dict = get_page_resources_dictionary(page_idx);


    const WinFontUnicodeMap page_unicode_map = get_page_font_unicode_map(page_idx);
    const WinFontWidthMap page_width_map = get_page_font_width_map(page_idx);
    const WinFontCodeBytesMap page_code_bytes_map = get_page_font_code_bytes_map(page_idx);
    const WinFontCodeSpaceMap page_codespace_map = get_page_font_codespace_map(page_idx);
    const WinFontMatrixMap page_matrix_map = get_page_font_matrix_map(page_idx);
    const WinFontVerticalMetricsMap page_vertical_metrics_map = get_page_font_vertical_metrics_map(page_idx);
    const WinColorSpaceMap page_color_space_map = get_page_color_space_map(page_idx);

    auto extract_balanced_array = [](const std::string& src, size_t arr_start, std::string& out_array) -> bool {
        if (arr_start == std::string::npos || arr_start >= src.size() || src[arr_start] != '[') {
            return false;
        }

        int depth = 0;
        for (size_t i = arr_start; i < src.size(); ++i) {
            if (src[i] == '[') {
                ++depth;
            } else if (src[i] == ']') {
                --depth;
                if (depth == 0) {
                    out_array = src.substr(arr_start, i - arr_start + 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return false;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return false;
        }

        if (dict[pos] == '[') {
            return extract_balanced_array(dict, pos, out_array);
        }

        int ref_id = 0;
        int ref_gen = 0;
        if (wz_parse_obj_ref(dict.c_str() + pos, ref_id, ref_gen) && ref_id > 0) {
            WinPdfObject arr_obj = read_obj(ref_id);
            std::string src = !arr_obj.body.empty() ? arr_obj.body : arr_obj.dict;
            size_t arr_start = src.find('[');
            if (arr_start != std::string::npos) {
                return extract_balanced_array(src, arr_start, out_array);
            }
        }

        return false;
    };

    auto parse_matrix_array = [](const std::string& array_text, std::array<float, 6>& out_matrix) -> bool {
        size_t arr_start = array_text.find('[');
        size_t arr_end = array_text.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return false;
        }

        const char* p = array_text.c_str() + arr_start + 1;
        const char* end = array_text.c_str() + arr_end;
        double v[6] = {0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 6; ++i) {
            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            if (p >= end) {
                return false;
            }

            char* end_ptr = nullptr;
            v[i] = wz_strtod(p, &end_ptr);
            if (end_ptr == p || end_ptr > end) {
                return false;
            }
            p = end_ptr;
        }

        out_matrix = {
            static_cast<float>(v[0]), static_cast<float>(v[1]),
            static_cast<float>(v[2]), static_cast<float>(v[3]),
            static_cast<float>(v[4]), static_cast<float>(v[5])
        };
        return true;
    };

    auto parse_bbox_array = [](const std::string& array_text, std::array<float, 4>& out_bbox) -> bool {
        size_t arr_start = array_text.find('[');
        size_t arr_end = array_text.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return false;
        }

        const char* p = array_text.c_str() + arr_start + 1;
        const char* end = array_text.c_str() + arr_end;
        double v[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            if (p >= end) {
                return false;
            }

            char* end_ptr = nullptr;
            v[i] = wz_strtod(p, &end_ptr);
            if (end_ptr == p || end_ptr > end) {
                return false;
            }
            p = end_ptr;
        }

        out_bbox = {
            static_cast<float>(v[0]),
            static_cast<float>(v[1]),
            static_cast<float>(v[2]),
            static_cast<float>(v[3])
        };
        return true;
    };

    auto parse_float_after = [](const std::string& dict, const std::string& key, double fallback) -> double {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return fallback;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return fallback;
        }

        char* end_ptr = nullptr;
        double v = wz_strtod(dict.c_str() + pos, &end_ptr);
        if (end_ptr == dict.c_str() + pos) {
            return fallback;
        }
        return v;
    };

    auto parse_vertical_metrics_from_descriptor = [&](const std::string& descriptor_dict,
                                                      WinFontVerticalMetrics& metrics) -> bool {
        if (descriptor_dict.empty()) {
            return false;
        }

        bool has_value = false;
        const double ascent = parse_float_after(descriptor_dict, "/Ascent", std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(ascent) && std::fabs(ascent) > 0.001) {
            metrics.ascender = static_cast<float>(std::fabs(ascent / 1000.0));
            has_value = true;
        }

        const double descent = parse_float_after(descriptor_dict, "/Descent", std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(descent) && std::fabs(descent) > 0.001) {
            metrics.descender = static_cast<float>(descent / 1000.0);
            if (metrics.descender > 0.0f) {
                metrics.descender = -metrics.descender;
            }
            has_value = true;
        }

        return has_value;
    };

    auto resolve_font_descriptor_dict = [&](const WinPdfObject& font_obj, std::string& descriptor_dict) -> bool {
        descriptor_dict.clear();

        auto read_descriptor_from_dict = [&](const std::string& dict) -> bool {
            int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
            if (descriptor_ref > 0) {
                WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                descriptor_dict = descriptor_obj.dict;
            }
            if (descriptor_dict.empty()) {
                extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
            }
            return !descriptor_dict.empty();
        };

        if (read_descriptor_from_dict(font_obj.dict)) {
            return true;
        }

        if (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                if (read_descriptor_from_dict(cid_font_obj.dict)) {
                    return true;
                }
            }
        }

        return false;
    };

    auto resolve_resources_dict = [&](const std::string& object_dict, const std::string& inherited_resources) -> std::string {
        std::string resources_dict;

        int resources_ref = parse_ref_id_after_key(object_dict, "/Resources");
        if (resources_ref > 0) {
            WinPdfObject resources_obj = read_obj(resources_ref);
            resources_dict = resources_obj.dict;
            if (resources_dict.empty()) {
                resources_dict = extract_first_dict_fragment(resources_obj.body);
            }
        }

        if (resources_dict.empty()) {
            extract_inline_dict_after_key(object_dict, "/Resources", resources_dict);
        }

        if (resources_dict.empty()) {
            resources_dict = inherited_resources;
        }

        return resources_dict;
    };

    auto load_font_w2_metrics = [&](int font_obj_id) -> std::shared_ptr<const WinW2MetricsMap> {
        auto cached = cached_w2_maps.find(font_obj_id);
        if (cached != cached_w2_maps.end() && cached->second) {
            return cached->second;
        }

        const WinPdfObject font_obj = read_obj(font_obj_id);
        if (parse_name_value_after_key(font_obj.dict, "/Subtype") != "Type0") {
            return nullptr;
        }
        const std::vector<int> descendants = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
        if (descendants.empty()) {
            return nullptr;
        }

        const WinPdfObject cid_font = read_obj(descendants.front());
        WinW2MetricsMap metrics;
        WinW2Metrics defaults;
        std::string dw2_array;
        if (extract_array_after_key(cid_font.dict, "/DW2", dw2_array)) {
            const std::vector<float> values = parse_float_array_expr(dw2_array);
            if (values.size() >= 2) {
                defaults.v_y = values[0] / 1000.0f;
                defaults.w2_y = values[1] / 1000.0f;
            }
        }
        metrics[-1] = defaults;

        std::string w2_array;
        if (extract_array_after_key(cid_font.dict, "/W2", w2_array)) {
            parse_cid_w2_array(w2_array, metrics);
        }

        auto result = std::make_shared<const WinW2MetricsMap>(std::move(metrics));
        cached_w2_maps[font_obj_id] = result;
        return result;
    };

    auto merge_fonts_from_resources = [&](const std::string& resources_dict,
                                          WinFontUnicodeMap& unicode_map,
                                          WinFontWidthMap& width_map,
                                          WinFontCodeBytesMap& code_bytes_map,
                                          WinFontCodeSpaceMap& codespace_map,
                                          WinFontMatrixMap& matrix_map,
                                          WinFontVerticalMetricsMap& vertical_metrics_map,
                                          WinFontW2Map& w2_map) {
        if (resources_dict.empty()) {
            return;
        }

        std::string font_dict;
        int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
        if (font_ref > 0) {
            WinPdfObject font_obj = read_obj(font_ref);
            font_dict = font_obj.dict;
        }
        if (font_dict.empty()) {
            extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
        }
        if (font_dict.empty()) {
            return;
        }

        std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
        for (const auto& it : font_refs) {
            int font_obj_id = it.second;
            WinPdfObject font_obj = read_obj(font_obj_id);
            if (cached_unicode_maps.count(font_obj_id)) {
                unicode_map[it.first] = cached_unicode_maps[font_obj_id];
                if (cached_width_maps.count(font_obj_id)) width_map[it.first] = cached_width_maps[font_obj_id];
                if (cached_code_bytes_maps.count(font_obj_id)) code_bytes_map[it.first] = cached_code_bytes_maps[font_obj_id];
                if (cached_codespace_maps.count(font_obj_id)) codespace_map[it.first] = cached_codespace_maps[font_obj_id];
                if (cached_matrix_maps.count(font_obj_id)) matrix_map[it.first] = cached_matrix_maps[font_obj_id];
                if (cached_vertical_metrics_maps.count(font_obj_id)) {
                    WinFontVerticalMetrics metrics = cached_vertical_metrics_maps[font_obj_id];
                    metrics.wmode = detect_pdf_font_wmode(
                        this, font_obj, parse_ref_id_after_key(font_obj.dict, "/Encoding"));
                    cached_vertical_metrics_maps[font_obj_id] = metrics;
                    vertical_metrics_map[it.first] = metrics;
                }
                const auto w2_metrics = load_font_w2_metrics(font_obj_id);
                if (w2_metrics) w2_map[it.first] = w2_metrics;
                continue;
            }

            const auto w2_metrics = load_font_w2_metrics(font_obj_id);
            if (w2_metrics) w2_map[it.first] = w2_metrics;
            const std::string subtype = parse_name_value_after_key(font_obj.dict, "/Subtype");
            const bool is_type0_subtype = (subtype == "Type0");
            const bool is_type3_subtype = is_type3_font_subtype(subtype);
            std::string cid_collection;

            int cmap_ref = parse_ref_id_after_key(font_obj.dict, "/ToUnicode");
            std::unordered_map<int, std::vector<int>> cmap;
            if (cmap_ref > 0) {
                WinPdfObject cmap_obj = read_obj(cmap_ref);
                if (cmap_obj.is_stream && !cmap_obj.stream.empty()) {
                    std::vector<uint8_t> cmap_stream = decode_stream_data(cmap_obj.stream, cmap_obj.dict, this);
                    if (cmap_stream.empty()) {
                        cmap_stream = cmap_obj.stream;
                    }
                    cmap = parse_tounicode_cmap(cmap_stream);
                }
            }

            if (cmap.empty()) {
                std::string to_unicode_name = parse_name_value_after_key(font_obj.dict, "/ToUnicode");
                if (!to_unicode_name.empty()) {
                    const auto& named_cmap = load_system_unicode_cmap_by_name(to_unicode_name);
                    if (!named_cmap.empty()) {
                        cmap = named_cmap;
                    }
                }
            }

std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        if (base_font_name.empty() && is_type0_subtype) {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                base_font_name = parse_name_value_after_key(cid_font_obj.dict, "/BaseFont");
            }
        }
        std::string lower_font = to_lower_ascii(normalize_pdf_font_name(base_font_name));


            for (auto it_cmap = cmap.begin(); it_cmap != cmap.end(); ) {
            bool has_invalid = false;
            for (int& ucs : it_cmap->second) {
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
                it_cmap = cmap.erase(it_cmap);
            } else {
                ++it_cmap;
            }
        }

            if (is_type0_subtype && cmap.empty()) {
                std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
                if (!descendant_ids.empty()) {
                    WinPdfObject cid_font_obj = read_obj(descendant_ids.front());

                    std::string cid_system_info_dict;
                    int cid_system_info_ref = parse_ref_id_after_key(cid_font_obj.dict, "/CIDSystemInfo");
                    if (cid_system_info_ref > 0) {
                        WinPdfObject cid_system_info_obj = read_obj(cid_system_info_ref);
                        cid_system_info_dict = cid_system_info_obj.dict;
                    }
                    if (cid_system_info_dict.empty()) {
                        extract_inline_dict_after_key(cid_font_obj.dict, "/CIDSystemInfo", cid_system_info_dict);
                    }

                    cid_collection = build_cid_collection_name_from_cidsysteminfo(cid_system_info_dict);
                    if (!cid_collection.empty()) {
                        const auto& cid_fallback = load_collection_unicode_cmap(cid_collection);
                        if (!cid_fallback.empty()) {
                            cmap = cid_fallback;
                        }
                    }
                }
            }

            std::string encoding_dict;
            std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
            if (encoding_name.empty()) {
                int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
                if (encoding_ref > 0) {
                    WinPdfObject enc_obj = read_obj(encoding_ref);
                    encoding_dict = enc_obj.dict;
                    encoding_name = parse_name_value_after_key(enc_obj.dict, "/BaseEncoding");
                    if (encoding_name.empty()) {
                        encoding_name = parse_name_value_after_key(enc_obj.body, "/BaseEncoding");
                    }
                }
            }
            if (encoding_dict.empty()) {
                extract_inline_dict_after_key(font_obj.dict, "/Encoding", encoding_dict);
                if (!encoding_dict.empty() && encoding_name.empty()) {
                    encoding_name = parse_name_value_after_key(encoding_dict, "/BaseEncoding");
                }
            }

            if (!is_type0_subtype) {
                std::map<int, int> fallback = build_encoding_map(encoding_name);
                if (fallback.empty()) {
                    fallback = make_identity_encoding_map();
                }
                if (!encoding_dict.empty()) {
                    apply_differences_to_map(encoding_dict, fallback);
                }

                if (!fallback.empty()) {
                    for (const auto& kv : fallback) {
                        if (cmap.find(kv.first) == cmap.end()) {
                            cmap[kv.first] = {kv.second};
                        }
                    }
                }

            }

            const std::unordered_map<int, int>* final_fallback = nullptr;
            if (lower_font.find("cmmi") != std::string::npos) {
                final_fallback = &get_oml_mapping();
            } else if (lower_font.find("cmsy") != std::string::npos) {
                final_fallback = &get_oms_mapping();
            } else if (lower_font.find("symbol") != std::string::npos) {
                final_fallback = &get_symbol_mapping();
            } else if (lower_font.find("zapfdingbats") != std::string::npos || lower_font.find("dingbats") != std::string::npos) {
                final_fallback = &get_zapf_dingbats_mapping();
            }

            if (final_fallback) {
                for (int i = 0; i <= 255; ++i) {
                    if (cmap.find(i) == cmap.end() || cmap[i].empty() || cmap[i][0] < 32 || cmap[i][0] == 0xFFFD) {
                        auto it_fallback = final_fallback->find(i);
                        if (it_fallback != final_fallback->end()) {
                            cmap[i] = {it_fallback->second};
                        }
                    }
                }
            }

            if (is_type3_subtype) {
                apply_type3_ascii_fallback(cmap);
            }

            if (!cmap.empty()) {
                auto ptr = std::make_shared<const std::unordered_map<int, WinUnicodeSequence>>(std::move(cmap));
                unicode_map[it.first] = ptr;
                cached_unicode_maps[font_obj_id] = ptr;
            } else {
                auto ptr = std::make_shared<const std::unordered_map<int, WinUnicodeSequence>>();
                unicode_map[it.first] = ptr;
                cached_unicode_maps[font_obj_id] = ptr;
            }

            int code_bytes = 1;
            std::vector<WinCodeSpaceRange> ranges;
            if (is_type0_subtype) {
                code_bytes = 2;

                int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
                if (encoding_ref > 0) {
                    WinPdfObject enc_obj = read_obj(encoding_ref);
                    if (enc_obj.is_stream && !enc_obj.stream.empty()) {
                        std::vector<uint8_t> cmap_stream = decode_stream_data(enc_obj.stream, enc_obj.dict, this);
                        if (cmap_stream.empty()) {
                            cmap_stream = enc_obj.stream;
                        }
                        if (!cmap_stream.empty()) {
                            ranges = parse_cmap_codespace_ranges(cmap_stream);
                        }
                    }
                }

                if (ranges.empty() && (encoding_name == "Identity-H" || encoding_name == "Identity-V")) {
                    WinCodeSpaceRange r;
                    r.nbytes = 2;
                    r.low = 0x0000u;
                    r.high = 0xFFFFu;
                    ranges.push_back(r);
                }

                if (ranges.empty() && cmap_ref > 0) {
                    WinPdfObject cmap_obj = read_obj(cmap_ref);
                    if (cmap_obj.is_stream && !cmap_obj.stream.empty()) {
                        std::vector<uint8_t> cmap_stream = decode_stream_data(cmap_obj.stream, cmap_obj.dict, this);
                        if (cmap_stream.empty()) {
                            cmap_stream = cmap_obj.stream;
                        }
                        if (!cmap_stream.empty()) {
                            ranges = parse_cmap_codespace_ranges(cmap_stream);
                        }
                    }
                }

                for (const auto& r : ranges) {
                    if (r.nbytes > code_bytes) {
                        code_bytes = r.nbytes;
                    }
                }
            }

            int result_code_bytes = std::max(1, code_bytes);
            code_bytes_map[it.first] = result_code_bytes;
            cached_code_bytes_maps[font_obj_id] = result_code_bytes;

            if (!ranges.empty()) {
                auto ptr = std::make_shared<const std::vector<WinCodeSpaceRange>>(std::move(ranges));
                codespace_map[it.first] = ptr;
                cached_codespace_maps[font_obj_id] = ptr;
            } else {
                auto ptr = std::make_shared<const std::vector<WinCodeSpaceRange>>();
                codespace_map[it.first] = ptr;
                cached_codespace_maps[font_obj_id] = ptr;
            }

            std::array<float, 6> matrix = {1, 0, 0, 1, 0, 0};
            std::string matrix_array;
            bool has_matrix = false;
            if (extract_array_after_key(font_obj.dict, "/FontMatrix", matrix_array)) {
                has_matrix = parse_matrix_array(matrix_array, matrix);
            }
            if (!has_matrix && parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
                std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
                if (!descendant_ids.empty()) {
                    WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                    if (extract_array_after_key(cid_font_obj.dict, "/FontMatrix", matrix_array)) {
                        has_matrix = parse_matrix_array(matrix_array, matrix);
                    }
                }
            }
            matrix_map[it.first] = matrix;
            cached_matrix_maps[font_obj_id] = matrix;
            {
                // Local Form resources can reuse font aliases from the parent scope
                // (for example /T1_0). Recompute metrics for the local binding.
                WinFontVerticalMetrics metrics = get_base14_vertical_metrics(parse_name_value_after_key(font_obj.dict, "/BaseFont"));
                metrics.wmode = detect_pdf_font_wmode(
                    this, font_obj, parse_ref_id_after_key(font_obj.dict, "/Encoding"));
                
                std::string descriptor_dict;
                bool has_metrics = false;
                if (resolve_font_descriptor_dict(font_obj, descriptor_dict)) {
                    has_metrics = parse_vertical_metrics_from_descriptor(descriptor_dict, metrics);
                }

                const bool is_type3_subtype = is_type3_font_subtype(parse_name_value_after_key(font_obj.dict, "/Subtype"));
                if (!has_metrics && is_type3_subtype) {
                    std::string bbox_array;
                    std::array<float, 4> bbox = {0, 0, 0, 0};
                    if (extract_array_after_key(font_obj.dict, "/FontBBox", bbox_array) && parse_bbox_array(bbox_array, bbox)) {
                        std::array<float, 6> t3m = matrix;
                        if (!has_matrix) {
                            t3m = {0.001f, 0, 0, 0.001f, 0, 0};
                        }

                        auto transform_point = [&](float x, float y) -> Vec2 {
                            return {
                                x * t3m[0] + y * t3m[2] + t3m[4],
                                x * t3m[1] + y * t3m[3] + t3m[5]
                            };
                        };

                        Vec2 p0 = transform_point(bbox[0], bbox[1]);
                        Vec2 p1 = transform_point(bbox[0], bbox[3]);
                        Vec2 p2 = transform_point(bbox[2], bbox[1]);
                        Vec2 p3 = transform_point(bbox[2], bbox[3]);

                        metrics.ascender = std::max({p0.y, p1.y, p2.y, p3.y});
                        metrics.descender = std::min({p0.y, p1.y, p2.y, p3.y});
                        has_metrics = true;
                    }
                }
                if (!std::isfinite(metrics.ascender) || metrics.ascender <= 0.01f) {
                    metrics.ascender = 0.8f;
                }
                if (!std::isfinite(metrics.descender) || metrics.descender >= -0.01f) {
                    metrics.descender = -0.2f;
                }
                metrics.ascender = std::min(metrics.ascender, 3.0f);
                metrics.descender = std::max(metrics.descender, -3.0f);
                vertical_metrics_map[it.first] = metrics;
                cached_vertical_metrics_maps[font_obj_id] = metrics;
            }

            {
                // Same alias shadowing rule as above: local Form font widths must
                // replace inherited widths for the same resource name.
                std::unordered_map<int, float> widths;
                const std::string subtype = parse_name_value_after_key(font_obj.dict, "/Subtype");
                const bool is_type3_subtype = is_type3_font_subtype(subtype);
                std::string descriptor_dict;
                int descriptor_ref = parse_ref_id_after_key(font_obj.dict, "/FontDescriptor");
                if (descriptor_ref > 0) {
                    WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                    descriptor_dict = descriptor_obj.dict;
                }
                if (descriptor_dict.empty()) {
                    extract_inline_dict_after_key(font_obj.dict, "/FontDescriptor", descriptor_dict);
                }

                float default_width = -1.0f;
                if (!descriptor_dict.empty()) {
                    double missing = parse_float_after(descriptor_dict, "/MissingWidth", -1.0);
                    if (missing > 0.0) {
                        default_width = static_cast<float>(missing / 1000.0);
                    }
                }

                const std::string base_font = normalize_pdf_font_name(parse_name_value_after_key(font_obj.dict, "/BaseFont"));

                auto parse_cid_width_array_local = [](const std::string& array_text, std::unordered_map<int, float>& out_widths) {
                    std::vector<std::string> tokens;
                    for (size_t i = 0; i < array_text.size();) {
                        if (std::isspace(static_cast<unsigned char>(array_text[i]))) {
                            ++i;
                            continue;
                        }
                        if (array_text[i] == '[' || array_text[i] == ']') {
                            tokens.push_back(array_text.substr(i, 1));
                            ++i;
                            continue;
                        }

                        size_t start = i;
                        if (array_text[i] == '+' || array_text[i] == '-') {
                            ++i;
                        }
                        while (i < array_text.size() && (std::isdigit(static_cast<unsigned char>(array_text[i])) || array_text[i] == '.')) {
                            ++i;
                        }
                        if (i > start) {
                            tokens.push_back(array_text.substr(start, i - start));
                        } else {
                            ++i;
                        }
                    }

                    size_t i = 0;
                    while (i < tokens.size()) {
                        if (tokens[i] == "[" || tokens[i] == "]") {
                            ++i;
                            continue;
                        }

                        int c0 = std::atoi(tokens[i].c_str());
                        ++i;
                        if (i >= tokens.size()) {
                            break;
                        }

                        if (tokens[i] == "[") {
                            ++i;
                            int cid = c0;
                            while (i < tokens.size() && tokens[i] != "]") {
                                if (tokens[i] != "[") {
                                    out_widths[cid] = static_cast<float>(wz_strtod(tokens[i].c_str()) / 1000.0);
                                    ++cid;
                                }
                                ++i;
                            }
                            if (i < tokens.size() && tokens[i] == "]") {
                                ++i;
                            }
                        } else {
                            if (i + 1 >= tokens.size()) {
                                break;
                            }
                            int c1 = std::atoi(tokens[i].c_str());
                            ++i;
                            float w = static_cast<float>(wz_strtod(tokens[i].c_str()) / 1000.0);
                            ++i;

                            if (c1 < c0) {
                                std::swap(c0, c1);
                            }
                            for (int cid = c0; cid <= c1; ++cid) {
                                out_widths[cid] = w;
                            }
                        }
                    }
                };

                if (subtype == "Type0") {
                    std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
                    if (!descendant_ids.empty()) {
                        WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                        double dw = parse_float_after(cid_font_obj.dict, "/DW", 1000.0);
                        widths[-1] = static_cast<float>(dw / 1000.0);

                        std::string w_array;
                        if (extract_array_after_key(cid_font_obj.dict, "/W", w_array)) {
                            parse_cid_width_array_local(w_array, widths);
                        }
                    }

                    if (widths.find(-1) == widths.end()) {
                        widths[-1] = default_width > 0.0f ? default_width : get_base14_width(base_font, 'n');
                    }
                } else if (is_type3_subtype) {
                    int first_char = static_cast<int>(parse_float_after(font_obj.dict, "/FirstChar", -1.0));
                    int last_char = static_cast<int>(parse_float_after(font_obj.dict, "/LastChar", -1.0));
                    if (first_char < 0 || last_char > 255 || first_char > last_char) {
                        first_char = 0;
                        last_char = 0;
                    }

                    std::string widths_array;
                    const float type3_width_scale = matrix[0];
                    if (extract_array_after_key(font_obj.dict, "/Widths", widths_array)) {
                        size_t arr_start = widths_array.find('[');
                        size_t arr_end = widths_array.rfind(']');
                        if (arr_start != std::string::npos && arr_end != std::string::npos && arr_end > arr_start) {
                            const char* p = widths_array.c_str() + arr_start + 1;
                            const char* end = widths_array.c_str() + arr_end;
                            int code = first_char;
                            while (code <= last_char) {
                                while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                                    ++p;
                                }
                                if (p >= end) {
                                    break;
                                }

                                char* end_ptr = nullptr;
                                const double w = wz_strtod(p, &end_ptr);
                                if (end_ptr == p || end_ptr > end) {
                                    break;
                                }
                                p = end_ptr;
                                widths[code] = scale_type3_width(static_cast<float>(w), type3_width_scale);
                                ++code;
                            }
                        }
                    }

                    widths[-1] = 0.0f;
                } else {
                    int first_char = static_cast<int>(parse_float_after(font_obj.dict, "/FirstChar", 0.0));
                    int last_char = static_cast<int>(parse_float_after(font_obj.dict, "/LastChar", 255.0));
                    if (first_char < 0) first_char = 0;
                    if (last_char < first_char || last_char > 255) last_char = 255;

                    std::string widths_array;
                    if (extract_array_after_key(font_obj.dict, "/Widths", widths_array)) {
                        size_t arr_start = widths_array.find('[');
                        size_t arr_end = widths_array.rfind(']');
                        if (arr_start != std::string::npos && arr_end != std::string::npos && arr_end > arr_start) {
                            const char* p = widths_array.c_str() + arr_start + 1;
                            const char* end = widths_array.c_str() + arr_end;
                            int code = first_char;
                            while (code <= last_char) {
                                while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                                    ++p;
                                }
                                if (p >= end) {
                                    break;
                                }

                                char* end_ptr = nullptr;
                                const double w = wz_strtod(p, &end_ptr);
                                if (end_ptr == p || end_ptr > end) {
                                    break;
                                }
                                p = end_ptr;
                                widths[code] = static_cast<float>(w / 1000.0);
                                ++code;
                            }
                        }
                    }

                    if (default_width <= 0.0f) {
                        default_width = get_base14_width(base_font, 'n');
                    }

                    widths[-1] = default_width;
                    for (int c = first_char; c <= last_char; ++c) {
                        if (widths.find(c) == widths.end()) {
                            widths[c] = get_base14_width(base_font, c);
                        }
                    }
                }
                auto ptr = std::make_shared<const std::unordered_map<int, float>>(std::move(widths));
                width_map[it.first] = ptr;
                cached_width_maps[font_obj_id] = ptr;
            }
        }
    };

    auto merge_color_spaces_from_resources = [&](const std::string& resources_dict,
                                                 WinColorSpaceMap& color_space_map_out) {
        if (resources_dict.empty()) {
            return;
        }

        std::string colorspace_dict;
        int colorspace_ref = parse_ref_id_after_key(resources_dict, "/ColorSpace");
        if (colorspace_ref > 0) {
            WinPdfObject colorspace_obj = read_obj(colorspace_ref);
            colorspace_dict = colorspace_obj.dict;
            if (colorspace_dict.empty()) {
                colorspace_dict = extract_first_dict_fragment(colorspace_obj.body);
            }
        }

        if (colorspace_dict.empty()) {
            extract_inline_dict_after_key(resources_dict, "/ColorSpace", colorspace_dict);
        }

        if (!colorspace_dict.empty()) {
            parse_colorspace_dict_into_map(this, colorspace_dict, color_space_map_out);
        }
    };

    auto merge_ext_gstates_from_resources = [&](const std::string& resources_dict,
                                                WinExtGStateMap& ext_gstate_map_out) {
        for (auto& entry : parse_ext_gstate_map_from_resources(resources_dict)) {
            ext_gstate_map_out[entry.first] = std::move(entry.second);
        }
    };
    auto merge_named_paint_resources = [&](const std::string& resources_dict,
                                            const std::string& resource_key,
                                            WinPagePaintResourceMap& resource_map) {
        for (auto& entry : parse_page_paint_resources(resources_dict, resource_key)) {
            resource_map[entry.first] = std::move(entry.second);
        }
    };
    auto merge_type3_charprocs_from_resources = [&](const std::string& resources_dict,
                                                    WinType3CharProcMap& type3_map) {
        if (resources_dict.empty()) return;
        std::string font_dict;
        const int font_dict_id = parse_ref_id_after_key(resources_dict, "/Font");
        if (font_dict_id > 0) {
            const WinPdfObject font_dict_obj = read_obj(font_dict_id);
            font_dict = !font_dict_obj.dict.empty()
                ? font_dict_obj.dict : extract_first_dict_fragment(font_dict_obj.body);
        }
        if (font_dict.empty()) extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
        if (font_dict.empty()) return;
        for (const auto& font_ref : parse_font_refs_from_dict(font_dict)) {
            // A form-local font resource with the same name shadows the page
            // resource even when the local font is not Type 3.
            type3_map.erase(font_ref.first);
            for (auto& proc : get_type3_charprocs(font_ref.second)) {
                if (proc.pdf_char_code >= 0 && proc.decoded && !proc.decoded_program.empty()) {
                    const std::vector<int> codes = proc.pdf_char_codes.empty()
                        ? std::vector<int>{proc.pdf_char_code} : proc.pdf_char_codes;
                    for (int code : codes) {
                        WinType3CharProc mapped = proc;
                        mapped.pdf_char_code = code;
                        type3_map[font_ref.first][code] = std::move(mapped);
                    }
                }
            }
        }
    };

    // Form streams can be invoked with different inherited resource scopes.
    // Cache them per object *and* caller resource dictionary so a resource-less
    // form cannot accidentally reuse another caller's fonts/XObjects.
    std::map<std::pair<int, std::string>, WinFormXObject> global_form_cache;

    std::function<WinFormXObjectMap(const std::string&,
                                    const WinFontUnicodeMap&,
                                    const WinFontWidthMap&,
                                    const WinFontCodeBytesMap&,
                                    const WinFontCodeSpaceMap&,
                                    const WinFontMatrixMap&,
                                    const WinFontVerticalMetricsMap&,
                                    const WinFontW2Map&,
                                    const WinColorSpaceMap&,
                                    const WinExtGStateMap&,
                                    const WinPagePaintResourceMap&,
                                    const WinPagePaintResourceMap&,
                                    const WinType3CharProcMap&,
                                    std::set<int>&)> build_forms;

    build_forms = [&](const std::string& resources_dict,
                      const WinFontUnicodeMap& inherited_unicode,
                      const WinFontWidthMap& inherited_width,
                      const WinFontCodeBytesMap& inherited_code_bytes,
                      const WinFontCodeSpaceMap& inherited_codespace,
                      const WinFontMatrixMap& inherited_matrix,
                      const WinFontVerticalMetricsMap& inherited_vertical_metrics,
                      const WinFontW2Map& inherited_w2,
                      const WinColorSpaceMap& inherited_color_space,
                      const WinExtGStateMap& inherited_ext_gstate,
                      const WinPagePaintResourceMap& inherited_shading,
                      const WinPagePaintResourceMap& inherited_pattern,
                      const WinType3CharProcMap& inherited_type3,
                      std::set<int>& recursion_guard) -> WinFormXObjectMap {
        WinFormXObjectMap forms;
        if (resources_dict.empty()) return forms;

        std::string xobject_dict;
        int xobject_ref = parse_ref_id_after_key(resources_dict, "/XObject");
        if (xobject_ref > 0) {
            WinPdfObject xobject_obj = read_obj(xobject_ref);
            xobject_dict = xobject_obj.dict;
        }
        if (xobject_dict.empty()) {
            extract_inline_dict_after_key(resources_dict, "/XObject", xobject_dict);
        }

        if (xobject_dict.empty()) return forms;

        std::map<std::string, int> xobject_refs = parse_font_refs_from_dict(xobject_dict);

        for (const auto& it : xobject_refs) {
            const int xobj_id = it.second;
            if (xobj_id <= 0 || recursion_guard.find(xobj_id) != recursion_guard.end()) {
                continue;
            }
            
            const auto form_cache_key = std::make_pair(xobj_id, resources_dict);
            if (global_form_cache.count(form_cache_key)) {
                forms[it.first] = global_form_cache[form_cache_key];
                continue;
            }

            WinPdfObject xobj = read_obj(xobj_id);
            std::string xobj_dict = xobj.dict;
            // /Resources is not a reliable discriminator for a Form XObject:
            // some forms omit it (or inherit the caller's resource context).
            // Keep the object dictionary when it already identifies a subtype,
            // then let resolve_resources_dict() apply the existing inheritance
            // behavior below.
            if (xobj_dict.empty() || xobj_dict.find("/Subtype") == std::string::npos) {
                std::string dict_from_body = extract_first_dict_fragment(xobj.body);
                if (!dict_from_body.empty()) {
                    xobj_dict = std::move(dict_from_body);
                }
            }

            if (!xobj.is_stream || xobj.stream.empty()) {
                continue;
            }
            if (xobj_dict.empty() || parse_name_value_after_key(xobj_dict, "/Subtype") != "Form") {
                continue;
            }

            std::shared_ptr<const std::vector<uint8_t>> decoded_ptr;
            if (cached_decoded_streams.count(xobj_id)) {
                decoded_ptr = cached_decoded_streams[xobj_id];
            } else {
                std::vector<uint8_t> decoded = decode_stream_data(xobj.stream, xobj_dict, this);
                if (!decoded.empty()) {
                    decoded_ptr = std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
                    cached_decoded_streams[xobj_id] = decoded_ptr;
                } else {
                    decoded_ptr = std::make_shared<const std::vector<uint8_t>>(xobj.stream);
                }
            }

            if (!decoded_ptr || decoded_ptr->empty()) {
                continue;
            }

            WinFormXObject form;
            form.obj_id = xobj_id;
            form.stream_ptr = decoded_ptr;
            std::string transparency_group_dict;
            extract_inline_dict_after_key(xobj_dict, "/Group", transparency_group_dict);
            if (transparency_group_dict.empty()) {
                const int group_id = parse_ref_id_after_key(xobj_dict, "/Group");
                if (group_id > 0) {
                    const WinPdfObject group_obj = read_obj(group_id);
                    transparency_group_dict = !group_obj.dict.empty()
                        ? group_obj.dict : extract_first_dict_fragment(group_obj.body);
                }
            }
            if (!transparency_group_dict.empty()) {
                form.transparency_group_dictionary = transparency_group_dict;
                form.is_transparency_group = parse_name_value_after_key(transparency_group_dict, "/S") == "Transparency";
                form.transparency_group_color_space = parse_name_value_after_key(transparency_group_dict, "/CS");
                const auto group_entries = parse_pdf_dict_entries(transparency_group_dict);
                form.transparency_group_isolated = to_lower_ascii(trim_copy(group_entries.count("I") ? group_entries.at("I") : "false")) == "true";
                form.transparency_group_knockout = to_lower_ascii(trim_copy(group_entries.count("K") ? group_entries.at("K") : "false")) == "true";
            }
            form.font_unicode_map = inherited_unicode;
            form.font_width_map = inherited_width;
            form.font_code_bytes_map = inherited_code_bytes;
            form.font_codespace_map = inherited_codespace;
            form.font_matrix_map = inherited_matrix;
            form.font_vertical_metrics_map = inherited_vertical_metrics;
            form.font_w2_map = inherited_w2;
            form.color_space_map = inherited_color_space;
            form.ext_gstate_map = inherited_ext_gstate;
            form.shading_map = inherited_shading;
            form.pattern_map = inherited_pattern;
            form.type3_charproc_map = inherited_type3;

            std::string child_resources = resolve_resources_dict(xobj_dict, resources_dict);
            form.inherit_image_xobject_prefix =
                child_resources.empty() || child_resources == resources_dict;
            if (!child_resources.empty() && child_resources != resources_dict) {
                merge_fonts_from_resources(child_resources,
                                           form.font_unicode_map,
                                           form.font_width_map,
                                           form.font_code_bytes_map,
                                           form.font_codespace_map,
                                           form.font_matrix_map,
                                           form.font_vertical_metrics_map,
                                           form.font_w2_map);
                merge_color_spaces_from_resources(child_resources, form.color_space_map);
                merge_ext_gstates_from_resources(child_resources, form.ext_gstate_map);
                merge_named_paint_resources(child_resources, "Shading", form.shading_map);
                merge_named_paint_resources(child_resources, "Pattern", form.pattern_map);
                merge_type3_charprocs_from_resources(child_resources, form.type3_charproc_map);
            }

            std::string matrix_array;
            if (extract_array_after_key(xobj_dict, "/Matrix", matrix_array)) {
                std::array<float, 6> m = {1, 0, 0, 1, 0, 0};
                if (parse_matrix_array(matrix_array, m)) {
                    form.matrix = m;
                }
            }

            std::string bbox_array;
            if (extract_array_after_key(xobj_dict, "/BBox", bbox_array)) {
                std::array<float, 6> b_tmp = {0, 0, 0, 0, 0, 0};
                if (parse_matrix_array(bbox_array, b_tmp)) {
                    form.bbox = {b_tmp[0], b_tmp[1], b_tmp[2], b_tmp[3]};
                    form.has_bbox = true;
                }
            }

            if (!child_resources.empty() && child_resources != resources_dict) {
                recursion_guard.insert(xobj_id);
                form.children = std::make_shared<WinFormXObjectMap>(build_forms(child_resources,
                                                                                form.font_unicode_map,
                                                                                form.font_width_map,
                                                                                form.font_code_bytes_map,
                                                                                form.font_codespace_map,
                                                                                form.font_matrix_map,
                                                                                form.font_vertical_metrics_map,
                                                                                form.font_w2_map,
                                                                                form.color_space_map,
                                                                                form.ext_gstate_map,
                                                                                form.shading_map,
                                                                                form.pattern_map,
                                                                                form.type3_charproc_map,
                                                                                recursion_guard));
                recursion_guard.erase(xobj_id);
            }

            global_form_cache[form_cache_key] = form;
            forms[it.first] = std::move(form);
        }

        return forms;
    };

    const WinExtGStateMap page_ext_gstate_map = get_page_ext_gstate_map(page_idx);
    const WinPagePaintResourceMap page_shading_map = get_page_shading_map(page_idx);
    const WinPagePaintResourceMap page_pattern_map = get_page_pattern_map(page_idx);
    const WinType3CharProcMap page_type3_charproc_map = get_page_type3_charprocs_map(page_idx);
    const WinFontW2Map page_w2_map = get_page_font_w2_map(page_idx);

    std::set<int> recursion_guard;
    const auto cached_base_it = cached_resource_xobject_maps.find(page_resources_dict);
    if (!page_resources_dict.empty() && cached_base_it != cached_resource_xobject_maps.end()) {
        out = *cached_base_it->second;
    } else if (!page_resources_dict.empty()) {
        out = build_forms(page_resources_dict,
                          page_unicode_map,
                          page_width_map,
                          page_code_bytes_map,
                          page_codespace_map,
                          page_matrix_map,
                          page_vertical_metrics_map,
                          page_w2_map,
                          page_color_space_map,
                          page_ext_gstate_map,
                          page_shading_map,
                          page_pattern_map,
                          page_type3_charproc_map,
                          recursion_guard);
        // Cache only the page's normal resource map. Annotation appearance
        // aliases below are page-specific and must not leak to other pages.
        cached_resource_xobject_maps[page_resources_dict] =
            std::make_shared<const WinFormXObjectMap>(out);
    }

    for (const WinPageAnnotation& annotation : get_page_annotations(page_idx, false)) {
      for (const WinPageAnnotationAppearance& ap_info : annotation.appearances) {
        if (ap_info.object_id <= 0 || ap_info.resource_name.empty() ||
            !ap_info.stream_decoded || ap_info.decoded_stream.empty()) {
            continue;
        }

        WinFormXObject appearance;
        appearance.obj_id = ap_info.object_id;
        appearance.stream_ptr = std::make_shared<const std::vector<uint8_t>>(
            ap_info.decoded_stream);
        appearance.matrix = ap_info.matrix;
        // Annotation AP resources are stored in the image map under a unique
        // annotation prefix, even when they inherit the page resource dict.
        appearance.inherit_image_xobject_prefix = false;
        appearance.has_bbox = ap_info.has_bbox;
        appearance.bbox = ap_info.bbox;
        appearance.font_unicode_map = page_unicode_map;
        appearance.font_width_map = page_width_map;
        appearance.font_code_bytes_map = page_code_bytes_map;
        appearance.font_codespace_map = page_codespace_map;
        appearance.font_matrix_map = page_matrix_map;
        appearance.font_vertical_metrics_map = page_vertical_metrics_map;
        appearance.font_w2_map = page_w2_map;
        appearance.color_space_map = page_color_space_map;
        appearance.ext_gstate_map = page_ext_gstate_map;
        appearance.shading_map = page_shading_map;
        appearance.pattern_map = page_pattern_map;
        appearance.type3_charproc_map = page_type3_charproc_map;

        const std::string appearance_resources = ap_info.resources_dictionary.empty()
            ? page_resources_dict : ap_info.resources_dictionary;
        if (!ap_info.resources_dictionary.empty()) {
            merge_fonts_from_resources(appearance_resources,
                                       appearance.font_unicode_map,
                                       appearance.font_width_map,
                                       appearance.font_code_bytes_map,
                                       appearance.font_codespace_map,
                                       appearance.font_matrix_map,
                                       appearance.font_vertical_metrics_map,
                                       appearance.font_w2_map);
            merge_color_spaces_from_resources(appearance_resources, appearance.color_space_map);
            merge_ext_gstates_from_resources(appearance_resources, appearance.ext_gstate_map);
            merge_named_paint_resources(appearance_resources, "Shading", appearance.shading_map);
            merge_named_paint_resources(appearance_resources, "Pattern", appearance.pattern_map);
            merge_type3_charprocs_from_resources(appearance_resources, appearance.type3_charproc_map);
        }

        std::string transparency_group_dict;
        extract_inline_dict_after_key(ap_info.raw_dictionary, "/Group", transparency_group_dict);
        if (transparency_group_dict.empty()) {
            const int group_id = parse_ref_id_after_key(ap_info.raw_dictionary, "/Group");
            if (group_id > 0) {
                const WinPdfObject group_object = read_obj(group_id);
                transparency_group_dict = !group_object.dict.empty()
                    ? group_object.dict : extract_first_dict_fragment(group_object.body);
            }
        }
        if (!transparency_group_dict.empty()) {
            appearance.transparency_group_dictionary = transparency_group_dict;
            appearance.is_transparency_group = parse_name_value_after_key(transparency_group_dict, "/S") == "Transparency";
            appearance.transparency_group_color_space = parse_name_value_after_key(transparency_group_dict, "/CS");
            const auto group_entries = parse_pdf_dict_entries(transparency_group_dict);
            appearance.transparency_group_isolated = to_lower_ascii(trim_copy(
                group_entries.count("I") ? group_entries.at("I") : "false")) == "true";
            appearance.transparency_group_knockout = to_lower_ascii(trim_copy(
                group_entries.count("K") ? group_entries.at("K") : "false")) == "true";
        }

        if (!appearance_resources.empty()) {
            recursion_guard.insert(ap_info.object_id);
            appearance.children = std::make_shared<WinFormXObjectMap>(build_forms(
                appearance_resources,
                appearance.font_unicode_map,
                appearance.font_width_map,
                appearance.font_code_bytes_map,
                appearance.font_codespace_map,
                appearance.font_matrix_map,
                appearance.font_vertical_metrics_map,
                appearance.font_w2_map,
                appearance.color_space_map,
                appearance.ext_gstate_map,
                appearance.shading_map,
                appearance.pattern_map,
                appearance.type3_charproc_map,
                recursion_guard));
            recursion_guard.erase(ap_info.object_id);
        }

        out[ap_info.resource_name] = std::move(appearance);
      }
    }

    cached_page_xobject_maps[page_idx] = out_ptr;
    return out_ptr;
}

std::shared_ptr<const WinImageXObjectMap> WinPdfDocument::get_page_image_xobject_map(int page_idx,
                                                                                    bool decode_images,
                                                                                    bool lazy_images) {
    return get_page_image_xobject_map(page_idx, decode_images, lazy_images, false);
}

std::shared_ptr<const WinImageXObjectMap> WinPdfDocument::get_page_image_xobject_map(int page_idx,
                                                                                    bool decode_images,
                                                                                    bool lazy_images,
                                                                                    bool text_extraction) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    if (decode_images || lazy_images) text_extraction = false;
    auto& page_cache = text_extraction
        ? cached_page_text_image_metadata_maps
        : (lazy_images ? cached_page_lazy_image_maps
                       : (decode_images ? cached_page_image_xobject_maps : cached_page_image_metadata_maps));
    if (page_cache.count(page_idx)) return page_cache.at(page_idx);
    
    auto out_ptr = std::make_shared<WinImageXObjectMap>();
    WinImageXObjectMap& out = *out_ptr;
    
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        page_cache[page_idx] = out_ptr;
        return out_ptr;
    }

    const std::string& page_resources_dict = get_page_resources_dictionary(page_idx);


    auto resolve_resources_dict = [&](const std::string& object_dict, const std::string& inherited_resources) -> std::string {
        std::string resources_dict;
        int resources_ref = parse_ref_id_after_key(object_dict, "/Resources");
        if (resources_ref > 0) {
            WinPdfObject resources_obj = read_obj(resources_ref);
            resources_dict = resources_obj.dict;
            if (resources_dict.empty()) {
                resources_dict = extract_first_dict_fragment(resources_obj.body);
            }
        }
        if (resources_dict.empty()) {
            extract_inline_dict_after_key(object_dict, "/Resources", resources_dict);
        }
        if (resources_dict.empty()) {
            resources_dict = inherited_resources;
        }
        return resources_dict;
    };

    auto parse_int_after = [](const std::string& dict, const std::string& key, int fallback) -> int {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) return fallback;
        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) ++pos;
        if (pos >= dict.size()) return fallback;
        return std::atoi(dict.c_str() + pos);
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) return false;
        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) ++pos;
        if (pos >= dict.size() || dict[pos] != '[') return false;
        size_t arr_start = pos;
        int depth = 0;
        for (size_t i = arr_start; i < dict.size(); ++i) {
            if (dict[i] == '[') depth++;
            else if (dict[i] == ']') {
                depth--;
                if (depth == 0) {
                    out_array = dict.substr(arr_start + 1, i - arr_start - 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto parse_number_array = [](const std::string& values, std::vector<float>& out) {
        out.clear();
        const char* cursor = values.c_str();
        const char* limit = cursor + values.size();
        while (cursor < limit) {
            char* end = nullptr;
            const float value = std::strtof(cursor, &end);
            if (end != cursor && end <= limit) {
                out.push_back(value);
                cursor = end;
            } else {
                ++cursor;
            }
        }
    };
    auto parse_filter_value = [&](const std::string& dict) {
        const size_t key = dict.find("/Filter");
        if (key == std::string::npos) return std::string();
        size_t value = key + 7;
        while (value < dict.size() && std::isspace(static_cast<unsigned char>(dict[value]))) ++value;
        if (value < dict.size() && dict[value] == '[') {
            const size_t end = dict.find(']', value + 1);
            if (end != std::string::npos) return dict.substr(value, end - value + 1);
        }
        return parse_name_value_after_key(dict, "/Filter");
    };
    auto populate_mask_image = [&](int object_id, WinImageMaskXObject& mask) {
        if (object_id <= 0) return;
        const auto cached_mask = cached_image_masks.find(object_id);
        if (cached_mask != cached_image_masks.end()) {
            mask = cached_mask->second;
            return;
        }
        const WinPdfObject object = read_obj(object_id);
        if (!object.is_stream || object.stream.empty()) return;
        std::string dict = object.dict;
        if (dict.empty()) dict = extract_first_dict_fragment(object.body);
        const auto entries = parse_pdf_dict_entries(dict);
        mask.obj_id = object_id;
        mask.width = parse_int_after(dict, "/Width", 0);
        mask.height = parse_int_after(dict, "/Height", 0);
        const auto image_mask_entry = entries.find("ImageMask");
        mask.image_mask = image_mask_entry != entries.end() &&
            to_lower_ascii(trim_copy(image_mask_entry->second)) == "true";
        const auto interpolate_entry = entries.find("Interpolate");
        mask.interpolate = interpolate_entry != entries.end() &&
            to_lower_ascii(trim_copy(interpolate_entry->second)) == "true";
        mask.bits_per_component = parse_int_after(dict, "/BitsPerComponent", mask.image_mask ? 1 : 8);
        mask.color_space = parse_name_value_after_key(dict, "/ColorSpace");
        mask.filter = parse_filter_value(dict);
        std::string array;
        if (extract_array_after_key(dict, "/Decode", array)) parse_number_array(array, mask.decode);
        if (extract_array_after_key(dict, "/Matte", array)) parse_number_array(array, mask.matte);

        std::shared_ptr<const std::vector<uint8_t>> decoded_ptr;
        const auto cached = cached_decoded_streams.find(object_id);
        if (cached != cached_decoded_streams.end()) {
            decoded_ptr = cached->second;
            mask.stream_decoded = true;
        } else {
            std::vector<uint8_t> decoded = decode_stream_data(object.stream, dict, this);
            mask.stream_decoded = !decoded.empty();
            if (decoded.empty()) {
                decoded_ptr = std::make_shared<const std::vector<uint8_t>>(object.stream);
            } else {
                decoded_ptr = std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
                cached_decoded_streams[object_id] = decoded_ptr;
            }
        }
        mask.stream_ptr = std::move(decoded_ptr);
        cached_image_masks[object_id] = mask;
    };

    auto build_images = [&](const std::string& root_resources, std::set<int>& recursion_guard) -> WinImageXObjectMap {
        WinImageXObjectMap images;
        struct Frame {
            std::string resources, prefix;
            int owner = -1;
            std::map<std::string, int> refs;
            std::map<std::string, int>::iterator next;
        };
        std::vector<std::unique_ptr<Frame>> stack;
        auto push_frame = [&](const std::string& resources, const std::string& prefix, int owner) {
            if (resources.empty()) return false;
            std::string xdict;
            const int ref = parse_ref_id_after_key(resources, "/XObject");
            if (ref > 0) xdict = read_obj(ref).dict;
            if (xdict.empty()) extract_inline_dict_after_key(resources, "/XObject", xdict);
            if (xdict.empty()) return false;
            auto frame = std::make_unique<Frame>();
            frame->resources = resources;
            frame->prefix = prefix;
            frame->owner = owner;
            frame->refs = parse_font_refs_from_dict(xdict);
            frame->next = frame->refs.begin();
            stack.push_back(std::move(frame));
            return true;
        };
        push_frame(root_resources, "", -1);
        while (!stack.empty()) {
            Frame& frame = *stack.back();
            if (frame.next == frame.refs.end()) {
                if (frame.owner > 0) recursion_guard.erase(frame.owner);
                stack.pop_back();
                continue;
            }
            const auto it = *frame.next++;
            const std::string resources_dict = frame.resources;
            const std::string prefix = frame.prefix;

            const int xobj_id = it.second;
            if (xobj_id <= 0 || recursion_guard.find(xobj_id) != recursion_guard.end()) {
                continue;
            }

            WinPdfObject xobj = read_obj(xobj_id);
            std::string xobj_dict = xobj.dict;
            if (xobj_dict.empty() || xobj_dict.find("/Subtype") == std::string::npos || xobj_dict.find("/Resources") == std::string::npos) {
                std::string dict_from_body = extract_first_dict_fragment(xobj.body);
                if (!dict_from_body.empty()) {
                    xobj_dict = std::move(dict_from_body);
                }
            }

            if (!xobj.is_stream || xobj.stream.empty()) {
                continue;
            }
            
            std::string subtype = parse_name_value_after_key(xobj_dict, "/Subtype");

            if (subtype == "Image") {
                WinImageXObject img;
                img.obj_id = xobj_id;
                img.width = parse_int_after(xobj_dict, "/Width", 0);
                img.height = parse_int_after(xobj_dict, "/Height", 0);
                img.color_space = parse_name_value_after_key(xobj_dict, "/ColorSpace");
                const auto image_entries = parse_pdf_dict_entries(xobj_dict);
                auto parse_bool_entry = [&](const std::string& key) {
                    const auto entry = image_entries.find(key);
                    return entry != image_entries.end() &&
                        to_lower_ascii(trim_copy(entry->second)) == "true";
                };
                img.image_mask = parse_bool_entry("ImageMask");
                img.interpolate = parse_bool_entry("Interpolate");
                img.bits_per_component = parse_int_after(xobj_dict, "/BitsPerComponent", img.image_mask ? 1 : 8);
                img.smask_in_data = parse_int_after(xobj_dict, "/SMaskInData", 0);
                std::string decode_str;
                if (extract_array_after_key(xobj_dict, "/Decode", decode_str)) {
                    std::stringstream ss(decode_str);
                    float val;
                    while (ss >> val) {
                        img.decode.push_back(val);
                    }
                }
                const auto mask_entry = image_entries.find("Mask");
                if (mask_entry != image_entries.end()) {
                    std::string mask_value = trim_copy(mask_entry->second);
                    if (!mask_value.empty() && mask_value.front() != '[') {
                        int mask_object_id = 0;
                        int mask_generation = 0;
                        if (wz_parse_obj_ref(mask_value.c_str(), mask_object_id, mask_generation) && mask_object_id > 0) {
                            const WinPdfObject mask_object = read_obj(mask_object_id);
                            if (mask_object.is_stream) {
                                img.mask_obj_id = mask_object_id;
                                mask_value.clear();
                            } else {
                                const std::string array_source = !mask_object.body.empty()
                                    ? mask_object.body : mask_object.dict;
                                const size_t array_start = array_source.find('[');
                                const size_t array_end = array_source.rfind(']');
                                if (array_start != std::string::npos && array_end != std::string::npos &&
                                    array_end > array_start)
                                    mask_value = array_source.substr(array_start, array_end - array_start + 1);
                            }
                        }
                    }
                    if (!mask_value.empty() && mask_value.front() == '[') {
                        const size_t end = mask_value.find(']');
                        const char* cursor = mask_value.c_str() + 1;
                        const char* limit = mask_value.c_str() +
                            (end == std::string::npos ? mask_value.size() : end);
                        while (cursor < limit) {
                            char* parsed_end = nullptr;
                            const float value = std::strtof(cursor, &parsed_end);
                            if (parsed_end != cursor && parsed_end <= limit) {
                                img.mask_color_key.push_back(value);
                                cursor = parsed_end;
                            } else {
                                ++cursor;
                            }
                        }
                    }
                }
                if (img.color_space.empty()) {
                    // Try to parse array ColorSpace like [/Indexed /DeviceRGB 255 <...>]
                    size_t cs_pos = xobj_dict.find("/ColorSpace");
                    if (cs_pos != std::string::npos) {
                        size_t start_val = cs_pos + 11;
                        while(start_val < xobj_dict.size() && std::isspace(static_cast<unsigned char>(xobj_dict[start_val]))) start_val++;
                        if (start_val < xobj_dict.size()) {
                            if (xobj_dict[start_val] == '[') {
                                size_t end_cs = xobj_dict.find(']', start_val);
                                if (end_cs != std::string::npos) {
                                    img.color_space = xobj_dict.substr(start_val, end_cs - start_val + 1);
                                }
                            } else {
                                // Maybe it's an indirect reference like "368 0 R"
                                int cs_ref = parse_ref_id_after_key(xobj_dict, "/ColorSpace");
                                if (cs_ref > 0) {
                                    WinPdfObject cs_obj = read_obj(cs_ref);
                                    std::string cs_content = cs_obj.body.empty() ? cs_obj.dict : cs_obj.body;
                                    if (!cs_content.empty()) {
                                        img.color_space = cs_content;
                                        // Overwrite the original /ColorSpace 368 0 R with /ColorSpace [ ... ] so the palette parser below can find it
                                        xobj_dict += "\n/ResolvedColorSpace " + cs_content;
                                    }
                                }
                            }
                        }
                    }
                }

                if (!text_extraction && (img.color_space.find("/Indexed") != std::string::npos || img.color_space.find("/I ") != std::string::npos || img.color_space.find("/I]") != std::string::npos)) {
                    size_t cs_pos = xobj_dict.find("/ColorSpace");
                    if (cs_pos == std::string::npos || xobj_dict.find('[', cs_pos) == std::string::npos) {
                        cs_pos = xobj_dict.find("/ResolvedColorSpace");
                    }
                    if (cs_pos != std::string::npos) {
                        size_t bracket_pos = xobj_dict.find('[', cs_pos);
                        if (bracket_pos != std::string::npos) {
                            size_t end_bracket = xobj_dict.find(']', bracket_pos);
                            if (end_bracket != std::string::npos) {
                                std::string arr_content = xobj_dict.substr(bracket_pos + 1, end_bracket - bracket_pos - 1);
                                size_t hex_start = arr_content.find('<');
                                if (hex_start != std::string::npos) {
                                    size_t hex_end = arr_content.find('>', hex_start);
                                    if (hex_end != std::string::npos) {
                                        std::string hex_data = arr_content.substr(hex_start + 1, hex_end - hex_start - 1);
                                        std::vector<uint8_t> pal;
                                        auto hex_val = [](char c) -> int {
                                            if (c >= '0' && c <= '9') return c - '0';
                                            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                                            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                                            return 0;
                                        };
                                        for (size_t i = 0; i < hex_data.size(); i++) {
                                            if (std::isspace(static_cast<unsigned char>(hex_data[i]))) continue;
                                            if (i + 1 < hex_data.size()) {
                                                char c1 = hex_data[i];
                                                // find next non-space
                                                size_t j = i + 1;
                                                while(j < hex_data.size() && std::isspace(static_cast<unsigned char>(hex_data[j]))) j++;
                                                if (j < hex_data.size()) {
                                                    char c2 = hex_data[j];
                                                    pal.push_back((uint8_t)((hex_val(c1) << 4) | hex_val(c2)));
                                                    i = j;
                                                }
                                            }
                                        }
                                        img.indexed_palette = pal;
                                    }
                                } else {
                                    size_t r_pos = arr_content.rfind(" R");
                                    if (r_pos != std::string::npos) {
                                        std::stringstream ss(arr_content);
                                        std::string token;
                                        std::vector<std::string> tokens;
                                        while (ss >> token) tokens.push_back(token);
                                        if (tokens.size() >= 3 && tokens.back() == "R") {
                                            try {
                                                int ref_id = std::stoi(tokens[tokens.size() - 3]);
                                                if (ref_id > 0) {
                                                    WinPdfObject pal_obj = read_obj(ref_id);
                                                    if (pal_obj.is_stream && !pal_obj.stream.empty()) {
                                                        std::vector<uint8_t> dec = decode_stream_data(pal_obj.stream, pal_obj.dict, this);
                                                        if (!dec.empty()) {
                                                            img.indexed_palette = dec;
                                                        } else {
                                                            img.indexed_palette = pal_obj.stream;
                                                        }
                                                    }
                                                }
                                            } catch(...) {}
                                        }
                                    } else {
                                        size_t str_start = arr_content.find('(');
                                        if (str_start != std::string::npos) {
                                            size_t str_end = arr_content.find(')', str_start);
                                            if (str_end != std::string::npos) {
                                                std::string str_data = arr_content.substr(str_start + 1, str_end - str_start - 1);
                                                img.indexed_palette.assign(str_data.begin(), str_data.end());
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                int smask_ref = parse_ref_id_after_key(xobj_dict, "/SMask");
                if (smask_ref > 0) {
                    img.smask_obj_id = smask_ref;
                    if (!text_extraction) {
                        populate_mask_image(smask_ref, img.soft_mask_image);
                        img.smask_ptr = img.soft_mask_image.stream_ptr;
                    }
                }
                if (decode_images && img.mask_obj_id > 0) populate_mask_image(img.mask_obj_id, img.mask_image);

                img.filter = parse_filter_value(xobj_dict);
                // Return a JPEG verbatim only for a single DCT filter without
                // decoding parameters that could alter its interpretation.
                const auto filter_entry = image_entries.find("Filter");
                const auto parms_entry = image_entries.find("DecodeParms");
                if (filter_entry != image_entries.end()) {
                    const std::string filter_value = trim_copy(filter_entry->second);
                    img.jpeg_passthrough_safe =
                        (filter_value == "/DCTDecode" || filter_value == "/DCT") &&
                        (parms_entry == image_entries.end() || trim_copy(parms_entry->second) == "null");
                }
                
                std::shared_ptr<const std::vector<uint8_t>> decoded_ptr;
                if (!decode_images) {
                    img.metadata_only = true;
                } else if (lazy_images) {
                    // The document owns this map and outlives interpretation.
                    // Capture the encoded stream once; decode only on a Do.
                    auto source = std::make_shared<const std::vector<uint8_t>>(std::move(xobj.stream));
                    img.load_stream = [this, source, xobj_dict, xobj_id](WinImageXObject& target) {
                        std::lock_guard<std::recursive_mutex> lock(cache_mutex);
                        const auto found = cached_decoded_streams.find(xobj_id);
                        if (found != cached_decoded_streams.end()) {
                            target.stream_ptr = found->second;
                            target.stream_decoded = !target.stream_ptr->empty();
                            target.dct_encoded_after_filters = cached_dct_encoded_streams.count(xobj_id) != 0;
                            return;
                        }
                        bool terminal_dct = false;
                        auto decoded = decode_stream_data(*source, xobj_dict, this, true, &terminal_dct);
                        target.stream_decoded = !decoded.empty();
                        target.dct_encoded_after_filters = target.stream_decoded && terminal_dct;
                        if (decoded.empty()) {
                            target.stream_ptr = source;
                        } else {
                            target.stream_ptr =
                                std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
                            if (terminal_dct) cached_dct_encoded_streams.insert(xobj_id);
                            cached_decoded_streams[xobj_id] = target.stream_ptr;
                        }
                    };
                } else if (cached_decoded_streams.count(xobj_id)) {
                    decoded_ptr = cached_decoded_streams[xobj_id];
                    img.stream_decoded = true;
                    img.dct_encoded_after_filters = cached_dct_encoded_streams.count(xobj_id) != 0;
                } else {
                    bool terminal_dct = false;
                    std::vector<uint8_t> decoded = decode_stream_data(
                        xobj.stream, xobj_dict, this, true, &terminal_dct);
                    img.stream_decoded = !decoded.empty();
                    if (decoded.empty()) {
                        decoded = xobj.stream;
                    } else {
                        img.dct_encoded_after_filters = terminal_dct;
                        decoded_ptr = std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
                        cached_decoded_streams[xobj_id] = decoded_ptr;
                        if (terminal_dct) cached_dct_encoded_streams.insert(xobj_id);
                    }
                    if (!decoded_ptr)
                        decoded_ptr = std::make_shared<const std::vector<uint8_t>>(std::move(decoded));
                }
                img.stream_ptr = decoded_ptr;

                // The same image XObject can be referenced from different page
                // resource dictionaries. Share its encoded output only when
                // every input that affects add_image() is identical.
                std::string encoded_cache_key;
                auto append_cache_scalar = [&](const auto& value) {
                    encoded_cache_key.append(reinterpret_cast<const char*>(&value), sizeof(value));
                };
                auto append_cache_string = [&](const std::string& value) {
                    const uint64_t length = static_cast<uint64_t>(value.size());
                    append_cache_scalar(length);
                    encoded_cache_key.append(value);
                };
                append_cache_scalar(img.obj_id);
                append_cache_scalar(img.width);
                append_cache_scalar(img.height);
                append_cache_scalar(img.bits_per_component);
                append_cache_scalar(img.smask_in_data);
                append_cache_scalar(img.image_mask);
                append_cache_scalar(img.jpeg_passthrough_safe);
                append_cache_scalar(img.dct_encoded_after_filters);
                append_cache_scalar(img.smask_obj_id);
                append_cache_scalar(img.mask_obj_id);
                append_cache_string(img.color_space);
                append_cache_string(img.filter);
                const uint64_t decode_count = static_cast<uint64_t>(img.decode.size());
                append_cache_scalar(decode_count);
                for (float value : img.decode) append_cache_scalar(value);
                const uint64_t mask_color_key_count = static_cast<uint64_t>(img.mask_color_key.size());
                append_cache_scalar(mask_color_key_count);
                for (float value : img.mask_color_key) append_cache_scalar(value);
                const uint64_t palette_size = static_cast<uint64_t>(img.indexed_palette.size());
                append_cache_scalar(palette_size);
                if (!img.indexed_palette.empty()) {
                    encoded_cache_key.append(
                        reinterpret_cast<const char*>(img.indexed_palette.data()),
                        img.indexed_palette.size());
                }
                const auto encoded_cache = cached_encoded_image_payloads.find(encoded_cache_key);
                if (encoded_cache != cached_encoded_image_payloads.end()) {
                    img.encoded_data_cache = encoded_cache->second;
                } else {
                    img.encoded_data_cache = std::make_shared<WinImageEncodedData>();
                    img.encoded_data_cache->budget = image_encoding_cache_budget;
                    cached_encoded_image_payloads.emplace(
                        std::move(encoded_cache_key), img.encoded_data_cache);
                }
                images[prefix + it.first] = std::move(img);
            } else if (subtype == "Form") {
                std::string child_resources = resolve_resources_dict(xobj_dict, resources_dict);
                if (child_resources.empty() || child_resources == resources_dict) {
                    continue;
                }
                if (push_frame(child_resources, prefix + it.first + "_", xobj_id))
                    recursion_guard.insert(xobj_id);
            }
        }
        return images;
    };

    std::set<int> recursion_guard;
    const std::string image_resource_key = lazy_images ? "lazy:" + page_resources_dict : page_resources_dict;
    const auto cached_base_it = cached_resource_image_xobject_maps.find(image_resource_key);
    if (decode_images && !page_resources_dict.empty() && cached_base_it != cached_resource_image_xobject_maps.end()) {
        out = *cached_base_it->second;
    } else if (!page_resources_dict.empty()) {
        out = build_images(page_resources_dict, recursion_guard);
        // Keep shared page resources separate from page-specific annotation
        // appearance image aliases added below.
        if (decode_images) cached_resource_image_xobject_maps[image_resource_key] =
            std::make_shared<const WinImageXObjectMap>(out);
    }

    if (!text_extraction) {
        for (const WinPageAnnotation& annotation : get_page_annotations(page_idx, false)) {
            for (const WinPageAnnotationAppearance& ap_info : annotation.appearances) {
                if (ap_info.object_id <= 0 || ap_info.resource_name.empty() ||
                    !ap_info.stream_decoded || ap_info.decoded_stream.empty()) {
                    continue;
                }
                const std::string appearance_resources = ap_info.resources_dictionary.empty()
                    ? page_resources_dict : ap_info.resources_dictionary;
                if (appearance_resources.empty()) continue;

                recursion_guard.clear();
                recursion_guard.insert(ap_info.object_id);
                WinImageXObjectMap appearance_images = build_images(appearance_resources, recursion_guard);
                for (auto& image : appearance_images) {
                    out[ap_info.resource_name + "_" + image.first] = std::move(image.second);
                }
            }
        }
    }

    page_cache[page_idx] = out_ptr;
    return out_ptr;
}


WinFontWidthMap WinPdfDocument::get_page_font_width_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontWidthMap out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    WinFontUnicodeMap unicode_map = get_page_font_unicode_map(page_idx);

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);

    if (resources_dict.empty()) return out;

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) {
        extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    }
    if (font_dict.empty()) return out;

    auto parse_int_after = [&](const std::string& dict, const std::string& key) -> int {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) return -1;
        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) ++pos;
        if (pos >= dict.size()) return -1;
        return std::atoi(dict.c_str() + pos);
    };

    auto parse_float_after = [&](const std::string& dict, const std::string& key, double fallback) -> double {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) return fallback;
        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) ++pos;
        if (pos >= dict.size()) return fallback;
        char* end_ptr = nullptr;
        double v = wz_strtod(dict.c_str() + pos, &end_ptr);
        if (end_ptr == dict.c_str() + pos) {
            return fallback;
        }
        return v;
    };

    auto extract_balanced_array = [](const std::string& src, size_t arr_start, std::string& out_array) -> bool {
        if (arr_start == std::string::npos || arr_start >= src.size() || src[arr_start] != '[') {
            return false;
        }
        int depth = 0;
        for (size_t i = arr_start; i < src.size(); ++i) {
            if (src[i] == '[') {
                ++depth;
            } else if (src[i] == ']') {
                --depth;
                if (depth == 0) {
                    out_array = src.substr(arr_start, i - arr_start + 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return false;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return false;
        }

        if (dict[pos] == '[') {
            return extract_balanced_array(dict, pos, out_array);
        }

        int ref_id = 0;
        int ref_gen = 0;
        if (wz_parse_obj_ref(dict.c_str() + pos, ref_id, ref_gen) && ref_id > 0) {
            WinPdfObject arr_obj = read_obj(ref_id);
            std::string src = !arr_obj.body.empty() ? arr_obj.body : arr_obj.dict;
            size_t arr_start = src.find('[');
            if (arr_start != std::string::npos) {
                return extract_balanced_array(src, arr_start, out_array);
            }
        }

        return false;
    };

    auto parse_type3_font_matrix_scale = [&](const WinPdfObject& font_obj) -> float {
        std::string matrix_array;
        if (!extract_array_after_key(font_obj.dict, "/FontMatrix", matrix_array)) {
            return 1.0f;
        }

        size_t arr_start = matrix_array.find('[');
        size_t arr_end = matrix_array.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return 1.0f;
        }

        const char* p = matrix_array.c_str() + arr_start + 1;
        const char* end = matrix_array.c_str() + arr_end;
        while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
            ++p;
        }
        if (p >= end) {
            return 1.0f;
        }

        char* end_ptr = nullptr;
        double a = wz_strtod(p, &end_ptr);
        if (end_ptr == p || end_ptr > end || !std::isfinite(a)) {
            return 1.0f;
        }

        return static_cast<float>(a);
    };

    auto parse_cid_width_array = [](const std::string& array_text, std::unordered_map<int, float>& widths) {
        std::vector<std::string> tokens;
        for (size_t i = 0; i < array_text.size();) {
            if (std::isspace(static_cast<unsigned char>(array_text[i]))) {
                ++i;
                continue;
            }
            if (array_text[i] == '[' || array_text[i] == ']') {
                tokens.push_back(array_text.substr(i, 1));
                ++i;
                continue;
            }

            size_t start = i;
            if (array_text[i] == '+' || array_text[i] == '-') {
                ++i;
            }
            while (i < array_text.size() && (std::isdigit(static_cast<unsigned char>(array_text[i])) || array_text[i] == '.')) {
                ++i;
            }
            if (i > start) {
                tokens.push_back(array_text.substr(start, i - start));
            } else {
                ++i;
            }
        }

        size_t i = 0;
        while (i < tokens.size()) {
            if (tokens[i] == "[" || tokens[i] == "]") {
                ++i;
                continue;
            }

            int c0 = std::atoi(tokens[i].c_str());
            ++i;
            if (i >= tokens.size()) {
                break;
            }

            if (tokens[i] == "[") {
                ++i;
                int cid = c0;
                while (i < tokens.size() && tokens[i] != "]") {
                    if (tokens[i] != "[") {
                        widths[cid] = static_cast<float>(wz_strtod(tokens[i].c_str()) / 1000.0);
                        ++cid;
                    }
                    ++i;
                }
                if (i < tokens.size() && tokens[i] == "]") {
                    ++i;
                }
            } else {
                if (i + 1 >= tokens.size()) {
                    break;
                }
                int c1 = std::atoi(tokens[i].c_str());
                ++i;
                float w = static_cast<float>(wz_strtod(tokens[i].c_str()) / 1000.0);
                ++i;

                if (c1 < c0) {
                    std::swap(c0, c1);
                }
                for (int cid = c0; cid <= c1; ++cid) {
                    widths[cid] = w;
                }
            }
        }
    };

#ifdef WINEXTRACT_USE_FREETYPE
    struct CidToGidMapData {
        bool has_map = false;
        bool identity = false;
        std::vector<uint16_t> values;
    };

    auto resolve_type0_descendant_font = [&](const WinPdfObject& font_obj, WinPdfObject& descendant_font_obj) -> bool {
        descendant_font_obj = {};
        if (parse_name_value_after_key(font_obj.dict, "/Subtype") != "Type0") {
            return false;
        }

        std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
        if (descendant_ids.empty()) {
            int single_descendant = parse_ref_id_after_key(font_obj.dict, "/DescendantFonts");
            if (single_descendant > 0) {
                descendant_ids.push_back(single_descendant);
            }
        }
        if (descendant_ids.empty() || descendant_ids.front() <= 0) {
            return false;
        }

        descendant_font_obj = read_obj(descendant_ids.front());
        return descendant_font_obj.id > 0 || !descendant_font_obj.dict.empty() || !descendant_font_obj.body.empty();
    };

    auto resolve_font_descriptor_dict = [&](const WinPdfObject& font_obj, std::string& descriptor_dict) -> bool {
        descriptor_dict.clear();

        auto read_descriptor_from_dict = [&](const std::string& dict) -> bool {
            int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
            if (descriptor_ref > 0) {
                WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                descriptor_dict = descriptor_obj.dict;
            }
            if (descriptor_dict.empty()) {
                extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
            }
            return !descriptor_dict.empty();
        };

        if (read_descriptor_from_dict(font_obj.dict)) {
            return true;
        }

        WinPdfObject descendant_font_obj;
        if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
            return read_descriptor_from_dict(descendant_font_obj.dict);
        }

        return false;
    };

    auto load_cid_to_gid_map = [&](const WinPdfObject& font_obj) -> CidToGidMapData {
        CidToGidMapData cid_to_gid;

        WinPdfObject descendant_font_obj;
        if (!resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
            return cid_to_gid;
        }

        const std::string direct_map_name = parse_name_value_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
        if (direct_map_name == "Identity") {
            cid_to_gid.has_map = true;
            cid_to_gid.identity = true;
            return cid_to_gid;
        }

        const int map_ref = parse_ref_id_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
        if (map_ref <= 0) {
            if (direct_map_name.empty()) {
                cid_to_gid.has_map = true;
                cid_to_gid.identity = true;
            }
            return cid_to_gid;
        }

        WinPdfObject map_obj = read_obj(map_ref);
        if (!map_obj.is_stream || map_obj.stream.empty()) {
            return cid_to_gid;
        }

        std::vector<uint8_t> decoded = decode_stream_data(map_obj.stream, map_obj.dict, this);
        if (decoded.empty()) {
            decoded = map_obj.stream;
        }
        if (decoded.size() < 2) {
            return cid_to_gid;
        }

        cid_to_gid.values.reserve(decoded.size() / 2);
        for (size_t i = 0; i + 1 < decoded.size(); i += 2) {
            const uint16_t gid = static_cast<uint16_t>((static_cast<uint16_t>(decoded[i]) << 8) | decoded[i + 1]);
            cid_to_gid.values.push_back(gid);
        }

        cid_to_gid.has_map = !cid_to_gid.values.empty();
        return cid_to_gid;
    };

    auto fill_missing_widths_from_freetype = [&](const WinPdfObject& font_obj,
                                                 const std::unordered_map<int, std::vector<int>>* code_to_unicode,
                                                 std::unordered_map<int, float>& widths) {
        FT_Library library = get_freetype_library();
        if (!library) return;

        const bool is_type0_subtype = parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0";
        const CidToGidMapData cid_to_gid = load_cid_to_gid_map(font_obj);

        std::string descriptor_dict;
        resolve_font_descriptor_dict(font_obj, descriptor_dict);
        std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
        if (base_font_name.empty() && is_type0_subtype) {
            WinPdfObject descendant_font_obj;
            if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
                base_font_name = parse_name_value_after_key(descendant_font_obj.dict, "/BaseFont");
            }
        }
        base_font_name = normalize_pdf_font_name(base_font_name);

        FT_Face face = nullptr;
        std::vector<uint8_t> font_bytes;
        
        bool is_system_font = false; 

        if (!descriptor_dict.empty()) {
            int font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile");
            if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile3");

            if (font_file_ref > 0) {
                WinPdfObject font_file_obj = read_obj(font_file_ref);
                if (font_file_obj.is_stream && !font_file_obj.stream.empty()) {
                    font_bytes = decode_stream_data(font_file_obj.stream, font_file_obj.dict, this);
                    if (font_bytes.empty()) font_bytes = font_file_obj.stream;
                    if (!font_bytes.empty()) {
                        if (FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(font_bytes.data()), static_cast<FT_Long>(font_bytes.size()), 0, &face) != 0) {
                            face = nullptr;
                        }
                    }
                }
            }
        }

        if (!face) {
            std::vector<std::string> system_candidates = get_system_font_candidates(base_font_name);
            for (const std::string& candidate : system_candidates) {
                if (FT_New_Face(library, candidate.c_str(), 0, &face) == 0) {
                    is_system_font = true;
                    break;
                }
            }
        }

        if (!face) return;

        if (is_system_font) {
            FT_Done_Face(face);
            return;
        }

        FT_Select_Charmap(face, FT_ENCODING_UNICODE);
        const float units_per_em = (face->units_per_EM > 0) ? static_cast<float>(face->units_per_EM) : 1000.0f;

        auto lookup_gid_for_code = [&](int code) -> FT_UInt {
            if (code < 0) return 0;
            if (is_type0_subtype) {
                if (cid_to_gid.has_map) {
                    if (cid_to_gid.identity) {
                        const FT_UInt gid = static_cast<FT_UInt>(code);
                        if (face->num_glyphs <= 0 || gid < static_cast<FT_UInt>(face->num_glyphs)) return gid;
                        return 0;
                    }
                    if (static_cast<size_t>(code) < cid_to_gid.values.size()) {
                        return static_cast<FT_UInt>(cid_to_gid.values[static_cast<size_t>(code)]);
                    }
                }
                return 0;
            }

            FT_UInt gid = FT_Get_Char_Index(face, static_cast<FT_ULong>(code));
            if (gid != 0) return gid;

            FT_CharMap saved_charmap = face->charmap;
            if (face->num_charmaps > 0 && face->charmaps != nullptr) {
                for (int ci = 0; ci < face->num_charmaps; ++ci) {
                    FT_CharMap cmap = face->charmaps[ci];
                    if (cmap == nullptr || cmap == face->charmap) continue;
                    if (FT_Set_Charmap(face, cmap) != 0) continue;
                    gid = FT_Get_Char_Index(face, static_cast<FT_ULong>(code));
                    if (gid != 0) break;
                }
            }
            if (saved_charmap != nullptr && face->charmap != saved_charmap) {
                FT_Set_Charmap(face, saved_charmap);
            }
            return gid;
        };

        if (code_to_unicode) {
            for (const auto& cu : *code_to_unicode) {
                const int code = cu.first;
                if (code < 0 || widths.find(code) != widths.end()) continue;
                if (cu.second.empty()) continue;

                FT_UInt glyph_index = 0;
                if (is_type0_subtype) glyph_index = lookup_gid_for_code(code);
                if (glyph_index == 0) glyph_index = FT_Get_Char_Index(face, static_cast<FT_ULong>(cu.second.front()));
                if (glyph_index == 0) continue;
                if (face->num_glyphs > 0 && glyph_index >= static_cast<FT_UInt>(face->num_glyphs)) continue;
                if (FT_Load_Glyph(face, glyph_index, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) continue;

                widths[code] = static_cast<float>(face->glyph->metrics.horiAdvance) / units_per_em;
            }
        }

        int max_code = 255;
        if (is_type0_subtype) {
            max_code = 65535;
            if (cid_to_gid.has_map && !cid_to_gid.identity && !cid_to_gid.values.empty()) {
                const size_t capped_size = (std::min)(cid_to_gid.values.size(), static_cast<size_t>(65536));
                if (capped_size > 0) max_code = static_cast<int>(capped_size - 1);
            }
        }

        for (int code = 0; code <= max_code; ++code) {
            if (widths.find(code) != widths.end()) continue;

            FT_UInt glyph_index = lookup_gid_for_code(code);
            if (code_to_unicode) {
                auto u = code_to_unicode->find(code);
                if (u != code_to_unicode->end() && !u->second.empty()) {
                    FT_UInt from_unicode = FT_Get_Char_Index(face, static_cast<FT_ULong>(u->second.front()));
                    if (glyph_index == 0 && from_unicode != 0) glyph_index = from_unicode;
                }
            }
            if (glyph_index == 0) continue;
            if (face->num_glyphs > 0 && glyph_index >= static_cast<FT_UInt>(face->num_glyphs)) continue;
            if (FT_Load_Glyph(face, glyph_index, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) continue;

            widths[code] = static_cast<float>(face->glyph->metrics.horiAdvance) / units_per_em;
        }

        FT_Done_Face(face);
    };
#endif

    auto parse_missing_width_from_descriptor = [&](const WinPdfObject& font_obj) -> float {
        std::string descriptor_dict;
        auto read_descriptor_from_dict = [&](const std::string& dict) {
            int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
            if (descriptor_ref > 0) {
                WinPdfObject descriptor_obj = read_obj(descriptor_ref);
                descriptor_dict = descriptor_obj.dict;
            }
            if (descriptor_dict.empty()) {
                extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
            }
        };

        read_descriptor_from_dict(font_obj.dict);

        if (descriptor_dict.empty() && parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                read_descriptor_from_dict(cid_font_obj.dict);
            }
        }
        if (descriptor_dict.empty()) {
            return -1.0f;
        }

        const double missing_width = parse_float_after(descriptor_dict, "/MissingWidth", -1.0);
        if (missing_width <= 0.0) {
            return -1.0f;
        }
        return static_cast<float>(missing_width / 1000.0);
    };

    std::map<std::string, int> font_refs = parse_font_refs_from_dict(font_dict);
    for (const auto& entry : font_refs) {
        int font_obj_id = entry.second;
        WinPdfObject font_obj = read_obj(font_obj_id);
        if (cached_width_maps.count(font_obj_id)) {
            // Unicode-map extraction may populate the width cache before this
            // method runs. Do not let that cache hit skip the vertical metrics
            // needed by Identity-V/CMap fonts.
            if (!cached_w2_maps.count(font_obj_id) &&
                parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") {
                std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
                if (!descendant_ids.empty()) {
                    WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                    WinW2MetricsMap w2_metrics;
                    WinW2Metrics defaults;
                    std::string dw2_array;
                    if (extract_array_after_key(cid_font_obj.dict, "/DW2", dw2_array)) {
                        const std::vector<float> values = parse_float_array_expr(dw2_array);
                        if (values.size() >= 2) {
                            defaults.v_y = values[0] / 1000.0f;
                            defaults.w2_y = values[1] / 1000.0f;
                        }
                    }
                    w2_metrics[-1] = defaults;
                    std::string w2_array;
                    if (extract_array_after_key(cid_font_obj.dict, "/W2", w2_array)) {
                        parse_cid_w2_array(w2_array, w2_metrics);
                    }
                    cached_w2_maps[font_obj_id] =
                        std::make_shared<const WinW2MetricsMap>(std::move(w2_metrics));
                }
            }
            out[entry.first] = cached_width_maps[font_obj_id];
            continue;
        }

        std::string subtype = parse_name_value_after_key(font_obj.dict, "/Subtype");
        const bool is_type3_subtype = is_type3_font_subtype(subtype);
        const float type3_width_scale = is_type3_subtype ? parse_type3_font_matrix_scale(font_obj) : 1.0f;
        std::string base_font = normalize_pdf_font_name(parse_name_value_after_key(font_obj.dict, "/BaseFont"));

        std::unordered_map<int, float> widths;

        const float missing_width = parse_missing_width_from_descriptor(font_obj);

        bool is_type0 = (subtype == "Type0") ||
                        (font_obj.dict.find("/Subtype /Type0") != std::string::npos) ||
                        (font_obj.dict.find("/Subtype/Type0") != std::string::npos) ||
                        (font_obj.dict.find("/Encoding /Identity-H") != std::string::npos) ||
                        (font_obj.dict.find("/Encoding/Identity-H") != std::string::npos);

        if (is_type0) {
            std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
            if (!descendant_ids.empty()) {
                WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
                double dw = parse_float_after(cid_font_obj.dict, "/DW", 1000.0);
                widths[-1] = static_cast<float>(dw / 1000.0);

                std::string w_array;
                if (extract_array_after_key(cid_font_obj.dict, "/W", w_array)) {
                    parse_cid_width_array(w_array, widths);
                }

                WinW2MetricsMap w2_metrics;
                WinW2Metrics default_w2;
                std::string dw2_array;
                if (extract_array_after_key(cid_font_obj.dict, "/DW2", dw2_array)) {
                    const std::vector<float> defaults = parse_float_array_expr(dw2_array);
                    if (defaults.size() >= 2) {
                        default_w2.v_y = defaults[0] / 1000.0f;
                        default_w2.w2_y = defaults[1] / 1000.0f;
                    }
                }
                w2_metrics[-1] = default_w2;
                std::string w2_array;
                if (extract_array_after_key(cid_font_obj.dict, "/W2", w2_array)) {
                    parse_cid_w2_array(w2_array, w2_metrics);
                }
                cached_w2_maps[font_obj_id] = std::make_shared<const WinW2MetricsMap>(std::move(w2_metrics));
            }

            if (widths.find(-1) == widths.end() && missing_width > 0.0f) {
                widths[-1] = missing_width;
            }

#ifdef WINEXTRACT_USE_FREETYPE
            const std::unordered_map<int, std::vector<int>>* code_to_unicode = nullptr;
            auto uit = unicode_map.find(entry.first);
            if (uit != unicode_map.end()) {
                code_to_unicode = uit->second.get();
            }
            fill_missing_widths_from_freetype(font_obj, code_to_unicode, widths);
#endif
        } else {
            int first_char = parse_int_after(font_obj.dict, "/FirstChar");
            int last_char  = parse_int_after(font_obj.dict, "/LastChar");

            if (is_type3_subtype && (first_char < 0 || last_char > 255 || first_char > last_char)) {
                first_char = 0;
                last_char = 0;
            }

            if (first_char >= 0 && last_char >= first_char) {
                std::string widths_array;
                if (extract_array_after_key(font_obj.dict, "/Widths", widths_array)) {
                    size_t arr_start = widths_array.find('[');
                    size_t arr_end   = widths_array.rfind(']');
                    if (arr_start != std::string::npos && arr_end != std::string::npos && arr_end > arr_start) {
                        const char* p = widths_array.c_str() + arr_start + 1;
                        const char* end = widths_array.c_str() + arr_end;
                        int code = first_char;
                        while (code <= last_char) {
                            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                                ++p;
                            }
                            if (p >= end) {
                                break;
                            }

                            char* end_ptr = nullptr;
                            const double w = wz_strtod(p, &end_ptr);
                            if (end_ptr == p || end_ptr > end) {
                                break;
                            }
                            p = end_ptr;
                            if (is_type3_subtype) {
                                widths[code] = scale_type3_width(static_cast<float>(w), type3_width_scale);
                            } else {
                                const float parsed_width = static_cast<float>(w / 1000.0);
                                if (parsed_width > 0.0f) {
                                    widths[code] = parsed_width;
                                }
                            }
                            ++code;
                        }
                    }
                }
            }

            if (is_type3_subtype) {
                if (widths.find(-1) == widths.end()) {
                    widths[-1] = 0.0f;
                }
            } else if (widths.find(-1) == widths.end() && missing_width > 0.0f) {
                widths[-1] = missing_width;
            }

#ifdef WINEXTRACT_USE_FREETYPE
            if (!is_type3_subtype) {
                const std::unordered_map<int, std::vector<int>>* code_to_unicode = nullptr;
                auto uit = unicode_map.find(entry.first);
                if (uit != unicode_map.end()) {
                    code_to_unicode = uit->second.get();
                }
                fill_missing_widths_from_freetype(font_obj, code_to_unicode, widths);
            }
#endif

            if (!is_type3_subtype && !base_font.empty()) {
                const std::string lower_base = to_lower_ascii(base_font);
                if (lower_base.find("italic") != std::string::npos || lower_base.find("oblique") != std::string::npos) {
                    widths[-2] = 1.0f;
                }
            }

            if (!is_type3_subtype) {
                int fallback_first_char = std::max(0, parse_int_after(font_obj.dict, "/FirstChar"));
                int fallback_last_char  = parse_int_after(font_obj.dict, "/LastChar");
                if (fallback_last_char < fallback_first_char || fallback_last_char > 255) {
                    fallback_last_char = 255;
                }

                for (int c = fallback_first_char; c <= fallback_last_char; ++c) {
                    if (widths.find(c) == widths.end()) {
                        widths[c] = get_base14_width(base_font, c);
                    }
                }
            }
        }

        if (!widths.empty()) {
            auto def_it = widths.find(-1);
            if (def_it != widths.end() && def_it->second <= 0.0f && !is_type3_subtype) {
                widths.erase(def_it);
            }
        }

        if (!widths.empty()) {
            cached_width_maps[font_obj_id] = std::make_shared<const std::unordered_map<int, float>>(std::move(widths));
            out[entry.first] = cached_width_maps[font_obj_id];
        } else {
            cached_width_maps[font_obj_id] = std::make_shared<const std::unordered_map<int, float>>();
            out[entry.first] = cached_width_maps[font_obj_id];
        }
    }

    return out;
}

WinFontW2Map WinPdfDocument::get_page_font_w2_map(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    WinFontW2Map out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return out;
    }

    // Ensure caches are populated
    get_page_font_width_map(page_idx);

    std::map<std::string, int> font_refs = get_page_font_name_to_id(page_idx);
    for (const auto& entry : font_refs) {
        if (cached_w2_maps.count(entry.second) && cached_w2_maps[entry.second]) {
            out[entry.first] = cached_w2_maps[entry.second];
        }
    }
    return out;
}


WinPageGeometry WinPdfDocument::get_page_geometry(int page_idx) {
    WinPageGeometry geo;
    geo.mediabox = {0, 0, 595, 842};
    geo.cropbox = {0, 0, 595, 842};
    geo.rotate = 0;
    geo.user_unit = 1.0f;

    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached_geometry = cached_page_geometries.find(page_idx);
    if (cached_geometry != cached_page_geometries.end()) return cached_geometry->second;
    
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) {
        return geo;
    }

    auto extract_balanced_array = [&](const std::string& src, size_t arr_start, std::string& out_array) -> bool {
        if (arr_start == std::string::npos || arr_start >= src.size() || src[arr_start] != '[') {
            return false;
        }

        int depth = 0;
        for (size_t i = arr_start; i < src.size(); ++i) {
            if (src[i] == '[') {
                ++depth;
            } else if (src[i] == ']') {
                --depth;
                if (depth == 0) {
                    out_array = src.substr(arr_start, i - arr_start + 1);
                    return true;
                }
            }
        }
        return false;
    };

    auto extract_array_after_key = [&](const std::string& dict, const std::string& key, std::string& out_array) -> bool {
        size_t pos = dict.find(key);
        if (pos == std::string::npos) {
            return false;
        }

        pos += key.size();
        while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
            ++pos;
        }
        if (pos >= dict.size()) {
            return false;
        }

        if (dict[pos] == '[') {
            return extract_balanced_array(dict, pos, out_array);
        }

        int ref_id = 0;
        int ref_gen = 0;
        if (wz_parse_obj_ref(dict.c_str() + pos, ref_id, ref_gen) && ref_id > 0) {
            WinPdfObject arr_obj = read_obj(ref_id);
            std::string src = !arr_obj.body.empty() ? arr_obj.body : arr_obj.dict;
            size_t arr_start = src.find('[');
            if (arr_start != std::string::npos) {
                return extract_balanced_array(src, arr_start, out_array);
            }
        }

        return false;
    };

    auto parse_rect_from_array = [&](const std::string& array_text, Rect& out_rect) -> bool {
        size_t arr_start = array_text.find('[');
        size_t arr_end = array_text.rfind(']');
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start) {
            return false;
        }

        const char* p = array_text.c_str() + arr_start + 1;
        const char* end = array_text.c_str() + arr_end;
        float v[4] = {0, 0, 595, 842};
        for (int k = 0; k < 4; ++k) {
            while (p < end && std::isspace(static_cast<unsigned char>(*p))) {
                ++p;
            }
            if (p >= end) {
                return false;
            }

            char* end_ptr = nullptr;
            const double d = wz_strtod(p, &end_ptr);
            if (end_ptr == p || end_ptr > end) {
                return false;
            }
            p = end_ptr;
            v[k] = static_cast<float>(d);
        }

        out_rect = {v[0], v[1], v[2], v[3]};
        return true;
    };

    Rect crop_box = geo.cropbox;
    Rect media_box = geo.mediabox;
    int rotate = geo.rotate;
    
    bool has_crop = false;
    bool has_media = false;
    bool has_rotate = false;

    int node_id = page_ids[page_idx];
    // /UserUnit is a page-level physical scale (it is not inherited from the
    // page tree like MediaBox, CropBox and Rotate).
    const WinPdfObject page_object = read_obj(node_id);
    size_t user_unit_pos = page_object.dict.find("/UserUnit");
    if (user_unit_pos != std::string::npos) {
        user_unit_pos += std::string("/UserUnit").size();
        while (user_unit_pos < page_object.dict.size() &&
               std::isspace(static_cast<unsigned char>(page_object.dict[user_unit_pos]))) {
            ++user_unit_pos;
        }
        char* user_unit_end = nullptr;
        const double parsed_user_unit = wz_strtod(page_object.dict.c_str() + user_unit_pos, &user_unit_end);
        if (user_unit_end != page_object.dict.c_str() + user_unit_pos &&
            std::isfinite(parsed_user_unit) && parsed_user_unit > 0.0 && parsed_user_unit <= 75.0) {
            geo.user_unit = static_cast<float>(parsed_user_unit);
        }
    }
    std::unordered_set<int> _visited_nodes;
    while (node_id > 0) {
        if (!_visited_nodes.insert(node_id).second) break;
        WinPdfObject node = read_obj(node_id);

        if (!has_crop) {
            std::string crop_array;
            if (extract_array_after_key(node.dict, "/CropBox", crop_array) ||
                extract_array_after_key(node.dict, "/cropbox", crop_array)) {
                has_crop = parse_rect_from_array(crop_array, crop_box);
            }
        }

        if (!has_media) {
            std::string media_array;
            if (extract_array_after_key(node.dict, "/MediaBox", media_array) ||
                extract_array_after_key(node.dict, "/mediabox", media_array)) {
                has_media = parse_rect_from_array(media_array, media_box);
            }
        }

        if (!has_rotate) {
            int rot = parse_int_after_key(node.dict, "/Rotate", -999);
            if (rot != -999) {
                rotate = rot;
                has_rotate = true;
            }
        }

        if (has_crop && has_media && has_rotate) {
            break;
        }

        node_id = parse_ref_id_after_key(node.dict, "/Parent");
    }

    if (has_media) {
        geo.mediabox = media_box;
    }
    
    if (has_crop) {
        geo.cropbox = crop_box;
    } else {
        geo.cropbox = geo.mediabox;
    }
    
    geo.rotate = rotate;
    cached_page_geometries.emplace(page_idx, geo);
    return geo;
}

bool WinPdfDocument::render_page_preview(int page_idx,
                                         float scale,
                                         const std::array<float, 4>* clip,
                                         winnerz::PreviewImage& out_image,
                                         std::string* error_message,
                                         bool hide_text) const {
    return winnerz::RenderPdfPagePreview(
        mapped_file_.path(), data_, page_idx, scale, clip, out_image,
        error_message, hide_text);
}

std::vector<WinOutputIntent> WinPdfDocument::get_document_output_intents() {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    std::vector<WinOutputIntent> out;
    if (root_id <= 0) return out;
    const WinPdfObject catalog = read_obj(root_id);
    const std::vector<int> intent_ids = parse_ref_array_after_key(catalog.dict, "/OutputIntents");
    out.reserve(intent_ids.size());
    for (const int intent_id : intent_ids) {
        if (intent_id <= 0) continue;
        const WinPdfObject intent_object = read_obj(intent_id);
        WinOutputIntent intent;
        intent.object_id = intent_id;
        intent.raw_dictionary = !intent_object.dict.empty()
            ? intent_object.dict : extract_first_dict_fragment(intent_object.body);
        if (intent.raw_dictionary.empty()) continue;
        intent.subtype = parse_name_value_after_key(intent.raw_dictionary, "/S");
        intent.output_condition = parse_name_or_string_value_after_key(intent.raw_dictionary, "/OutputCondition");
        intent.output_condition_identifier = parse_name_or_string_value_after_key(intent.raw_dictionary, "/OutputConditionIdentifier");
        intent.registry_name = parse_name_or_string_value_after_key(intent.raw_dictionary, "/RegistryName");
        intent.info = parse_name_or_string_value_after_key(intent.raw_dictionary, "/Info");
        intent.destination_profile_object_id = parse_ref_id_after_key(intent.raw_dictionary, "/DestOutputProfile");
        if (intent.destination_profile_object_id > 0) {
            const WinPdfObject profile = read_obj(intent.destination_profile_object_id);
            intent.destination_profile_dictionary = !profile.dict.empty()
                ? profile.dict : extract_first_dict_fragment(profile.body);
            if (profile.is_stream && !profile.stream.empty()) {
                intent.destination_profile_data = decode_stream_data(profile.stream, intent.destination_profile_dictionary, this);
                if (!intent.destination_profile_data.empty()) {
                    intent.destination_profile_decoded = true;
                } else if (intent.destination_profile_dictionary.find("/Filter") == std::string::npos) {
                    intent.destination_profile_data = profile.stream;
                    intent.destination_profile_decoded = true;
                } else {
                    intent.destination_profile_data = profile.stream;
                }
            }
        }
        out.push_back(std::move(intent));
    }
    return out;
}

void WinPdfDocument::clear_page_cache() {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    cached_page_resources_dicts.clear();
    cached_page_geometries.clear();
    cached_page_font_name_ids.clear();
    // Keep object and decoded-stream caches: clearing them forces repeated
    // Object Stream decompression and can make multi-page reads quadratic.
}

WinPdfObject WinPdfDocument::read_obj(int id) {
    {
        std::lock_guard<std::recursive_mutex> lock(cache_mutex);
        auto cached = object_cache.find(id);
        if (cached != object_cache.end()) {
            return cached->second;
        }
    }

    WinPdfObject obj;
    obj.id = id;

    auto it = xref.find(id);
    if (it != xref.end()) {
        obj = read_obj_from_offset(id, it->second);
        if (object_has_payload(obj)) {
            std::lock_guard<std::recursive_mutex> lock(cache_mutex);
            object_cache[id] = obj;
            return obj;
        }
    }

    obj = read_obj_from_objstm(id);
    if (object_has_payload(obj)) {
        std::lock_guard<std::recursive_mutex> lock(cache_mutex);
        object_cache[id] = obj;
    }
    return obj;
}

WinPdfObject WinPdfDocument::read_obj_from_offset(int id, size_t offset) {
    WinPdfObject obj;
    obj.id = id;

    const std::string_view fv = file_view_;
    const size_t fv_size = fv.size();
    const char* fv_data  = fv.data();

    if (offset >= fv_size) {
        return obj;
    }

    const std::string_view raw = fv;

    auto find_token = [&](const char* token, size_t start_pos, size_t end_pos) -> size_t {
        if (start_pos > end_pos || start_pos > fv_size) {
            return std::string_view::npos;
        }
        end_pos = std::min(end_pos, fv_size);
        const size_t token_size = std::strlen(token);
        const size_t end_exclusive = end_pos < fv_size
            ? end_pos + (std::min)(token_size, fv_size - end_pos) : fv_size;
        if (end_exclusive < start_pos || token_size > end_exclusive - start_pos)
            return std::string_view::npos;
        const size_t p = raw.substr(start_pos, end_exclusive - start_pos).find(token);
        return p == std::string_view::npos ? p : start_pos + p;
    };

    size_t header_scan_end = std::min(fv_size, offset + static_cast<size_t>(128));
    size_t header_obj_pos = find_token("obj", offset, header_scan_end);
    if (header_obj_pos == std::string_view::npos) {
        return obj;
    }

    std::string header(fv_data + offset, header_obj_pos + 3 - offset);
    wz_parse_obj_header(header.c_str(), obj.id, obj.gen);

    size_t body_start = header_obj_pos + 3;
    while (body_start < fv_size &&
           std::isspace(static_cast<unsigned char>(fv_data[body_start]))) {
        ++body_start;
    }

    size_t initial_endobj = fv_size;
    size_t endobj_pos = raw.find("endobj", body_start);
    if (endobj_pos != std::string_view::npos) {
        initial_endobj = endobj_pos;
    }

    size_t obj_end = initial_endobj;
    size_t stream_pos = find_token("stream", body_start, initial_endobj);
    if (stream_pos != std::string_view::npos) {
        const std::string_view pre_stream_sv = raw.substr(body_start, stream_pos - body_start);
        obj.dict = extract_first_dict_fragment(std::string(pre_stream_sv));

        size_t stream_abs_start = stream_pos + 6;
        if (stream_abs_start < fv_size && fv_data[stream_abs_start] == '\r') {
            ++stream_abs_start;
        }
        if (stream_abs_start < fv_size && fv_data[stream_abs_start] == '\n') {
            ++stream_abs_start;
        }

        size_t stream_abs_end = fv_size;
        int stream_len = -1;
        size_t len_pos = obj.dict.find("/Length");
        if (len_pos != std::string::npos) {
            const char* ptr = obj.dict.c_str() + len_pos + 7;
            while (*ptr && std::isspace(static_cast<unsigned char>(*ptr))) {
                ++ptr;
            }

            int ref_id = 0;
            int ref_gen = 0;
            if (wz_parse_obj_ref(ptr, ref_id, ref_gen) && ref_id > 0 && ref_id != id) {
                WinPdfObject len_obj = read_obj(ref_id);
                stream_len = parse_first_int(len_obj.body, -1);
            } else {
                char* end_ptr = nullptr;
                long v = wz_strtol(ptr, &end_ptr, 10);
                if (end_ptr != ptr) {
                    stream_len = static_cast<int>(v);
                }
            }
        }

        if (stream_len >= 0) {
            size_t candidate_end = stream_abs_start + static_cast<size_t>(stream_len);
            if (candidate_end <= fv_size) {
                stream_abs_end = candidate_end;
            }
        }

        if (stream_abs_end <= stream_abs_start || stream_abs_end > fv_size) {
            size_t endstream_pos = raw.find("endstream", stream_abs_start);
            if (endstream_pos != std::string_view::npos) {
                stream_abs_end = endstream_pos;
            }
        }

        if (stream_abs_start <= fv_size &&
            stream_abs_end > stream_abs_start &&
            stream_abs_end <= fv_size) {
            obj.is_stream = true;
            const size_t stream_size = stream_abs_end - stream_abs_start;
            obj.stream.resize(stream_size);
            if (stream_size > 0) {
                std::memcpy(obj.stream.data(), fv_data + stream_abs_start, stream_size);
            }

            size_t endobj_after_stream = raw.find("endobj", stream_abs_end);
            if (endobj_after_stream != std::string_view::npos) {
                obj_end = endobj_after_stream;
            }
        }
    }

    if (obj_end <= body_start || obj_end > fv_size) {
        obj_end = fv_size;
    }

    obj.body.assign(fv_data + body_start, obj_end - body_start);
    if (obj.dict.empty()) {
        obj.dict = extract_first_dict_fragment(obj.body);
    }

    return obj;
}

void WinPdfDocument::build_objstm_index() {
    objstm_index_ready = true;
}

void WinPdfDocument::load_objstm(int container_id) {
    std::lock_guard<std::recursive_mutex> lock(objstm_mutex);

    if (objstm_infos.find(container_id) != objstm_infos.end()) {
        return;
    }

    auto it = xref.find(container_id);
    if (it == xref.end()) {
        return;
    }

    WinPdfObject container = read_obj_from_offset(container_id, it->second);
    if (!container.is_stream || container.dict.empty()) {
        return;
    }

    std::vector<uint8_t> decoded = decode_stream_data(container.stream, container.dict, this);
    if (decoded.empty()) {
        decoded = container.stream;
    }
    if (decoded.empty()) {
        return;
    }

    const int n = parse_int_after_key(container.dict, "/N", -1);
    const int first = parse_int_after_key(container.dict, "/First", -1);
    if (n <= 0 || first < 0 || static_cast<size_t>(first) > decoded.size()) {
        return;
    }

    ObjStreamInfo info;
    info.first = first;
    info.decoded = std::move(decoded);

    std::string table(reinterpret_cast<const char*>(info.decoded.data()), static_cast<size_t>(first));
    const char* p = table.c_str();
    for (int i = 0; i < n; ++i) {
        char* end_ptr = nullptr;
        while (*p && std::isspace(static_cast<unsigned char>(*p))) {
            ++p;
        }
        if (!*p) {
            break;
        }

        const long obj_id_long = wz_strtol(p, &end_ptr, 10);
        if (end_ptr == p) {
            break;
        }
        p = end_ptr;

        while (*p && std::isspace(static_cast<unsigned char>(*p))) {
            ++p;
        }
        if (!*p) {
            break;
        }

        const long rel_off_long = wz_strtol(p, &end_ptr, 10);
        if (end_ptr == p) {
            break;
        }
        p = end_ptr;

        const int obj_id = static_cast<int>(obj_id_long);
        const int rel_off = static_cast<int>(rel_off_long);
        if (obj_id > 0 && rel_off >= 0) {
            info.items.push_back({obj_id, rel_off});
            objstm_lookup[obj_id] = {container_id, static_cast<int>(info.items.size() - 1)};
        }
    }

    if (info.items.empty()) {
        return;
    }

    objstm_infos[container_id] = std::move(info);
}

WinPdfObject WinPdfDocument::read_obj_from_objstm(int id) {
    WinPdfObject obj;
    obj.id = id;
    // Objects stored in an object stream always have generation zero.
    obj.gen = 0;

    auto hit = objstm_lookup.find(id);
    if (hit == objstm_lookup.end()) {
        return obj;
    }

    const int container_id = hit->second.container_id;
    if (objstm_infos.find(container_id) == objstm_infos.end()) {
        load_objstm(container_id);
    }

    auto info_it = objstm_infos.find(container_id);
    if (info_it == objstm_infos.end()) {
        return obj;
    }

    const ObjStreamInfo& info = info_it->second;
    int idx = hit->second.item_index;
    if (idx < 0 || idx >= static_cast<int>(info.items.size()) || info.items[idx].first != id) {
        idx = -1;
        for (int i = 0; i < static_cast<int>(info.items.size()); ++i) {
            if (info.items[i].first == id) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0 || idx >= static_cast<int>(info.items.size())) {
        return obj;
    }

    const int rel_off = info.items[idx].second;
    if (rel_off < 0) {
        return obj;
    }

    size_t start = static_cast<size_t>(info.first + rel_off);
    size_t end = info.decoded.size();

    // Find the closest following object start in byte order.
    for (const auto& item : info.items) {
        if (item.second <= rel_off) {
            continue;
        }
        const size_t candidate = static_cast<size_t>(info.first + item.second);
        if (candidate < end) {
            end = candidate;
        }
    }

    if (start >= end || end > info.decoded.size()) {
        return obj;
    }

    obj.body = trim_copy(std::string(reinterpret_cast<const char*>(info.decoded.data() + start), end - start));
    obj.dict = extract_first_dict_fragment(obj.body);
    return obj;
}

void WinPdfDocument::parse_xref() {
    xref.clear();
    object_cache.clear();
    objstm_infos.clear();
    objstm_lookup.clear();
    objstm_index_ready = false;

    root_id = 0;
    if (file_view_.empty()) {
        return;
    }

    const std::string_view raw = file_view_;

    auto skip_ws = [&](size_t& pos) {
        while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) {
            ++pos;
        }
    };

    auto read_int = [&](size_t& pos, long& out) -> bool {
        skip_ws(pos);
        if (pos >= raw.size()) {
            return false;
        }
        char* end_ptr = nullptr;
        long v = wz_strtol(raw.data() + pos, &end_ptr, 10);
        if (end_ptr == raw.data() + pos) {
            return false;
        }
        out = v;
        pos = static_cast<size_t>(end_ptr - raw.data());
        return true;
    };

    auto find_startxref = [&]() -> long {
        size_t pos = raw.rfind("startxref");
        while (pos != std::string::npos) {
            size_t p = pos + 9;
            skip_ws(p);

            char* end_ptr = nullptr;
            long v = wz_strtol(raw.data() + p, &end_ptr, 10);
            if (end_ptr != raw.data() + p && v >= 0) {
                return v;
            }

            if (pos == 0) {
                break;
            }
            pos = raw.rfind("startxref", pos - 1);
        }
        return -1;
    };

    std::set<size_t> visited;
    std::function<void(size_t)> parse_chain;
    parse_chain = [&](size_t offset) {
        if (offset >= raw.size() || visited.find(offset) != visited.end()) {
            return;
        }
        visited.insert(offset);

        size_t pos = offset;
        skip_ws(pos);

        const bool looks_like_xref_table =
            (pos + 4 <= raw.size() && raw.compare(pos, 4, "xref") == 0 &&
             (pos + 4 == raw.size() || std::isspace(static_cast<unsigned char>(raw[pos + 4]))));

        if (looks_like_xref_table) {
            pos += 4;

            while (pos < raw.size()) {
                skip_ws(pos);
                if (pos >= raw.size()) {
                    break;
                }
                if (pos + 7 <= raw.size() && raw.compare(pos, 7, "trailer") == 0) {
                    pos += 7;
                    break;
                }

                size_t hdr_pos = pos;
                long first_obj = 0;
                long obj_count = 0;
                if (!read_int(hdr_pos, first_obj) || !read_int(hdr_pos, obj_count) || obj_count < 0) {
                    break;
                }
                pos = hdr_pos;

                for (long i = 0; i < obj_count && pos < raw.size(); ++i) {
                    skip_ws(pos);
                    size_t line_end = pos;
                    while (line_end < raw.size() && raw[line_end] != '\n' && raw[line_end] != '\r') {
                        ++line_end;
                    }
                    if (line_end <= pos) {
                        while (pos < raw.size() && (raw[pos] == '\r' || raw[pos] == '\n')) {
                            ++pos;
                        }
                        continue;
                    }

                    const std::string line(raw.substr(pos, line_end - pos));
                    long obj_off = -1;
                    int obj_gen = 0;
                    char in_use = 'f';
                    if (wz_parse_xref_line(line.c_str(), obj_off, obj_gen, in_use)) {
                        const int obj_id = static_cast<int>(first_obj + i);
                        if (in_use == 'n' && obj_id > 0 && obj_off >= 0) {
                            if (xref.find(obj_id) == xref.end()) {
                                xref[obj_id] = static_cast<size_t>(obj_off);
                            }
                        }
                    }

                    pos = line_end;
                    while (pos < raw.size() && (raw[pos] == '\r' || raw[pos] == '\n')) {
                        ++pos;
                    }
                }
            }

            std::string trailer_dict = extract_first_dict_fragment(std::string(raw.substr(pos)));
            if (!trailer_dict.empty()) {
                if (trailer_dict.find("/Encrypt") != std::string::npos) {
                    encrypted_ = true;
                }
                if (root_id <= 0) {
                    int rid = parse_ref_id_after_key(trailer_dict, "/Root");
                    if (rid > 0) {
                        root_id = rid;
                    }
                }

                int xref_stm = parse_int_after_key(trailer_dict, "/XRefStm", -1);
                if (xref_stm >= 0) {
                    parse_chain(static_cast<size_t>(xref_stm));
                }

                int prev = parse_int_after_key(trailer_dict, "/Prev", -1);
                if (prev >= 0) {
                    parse_chain(static_cast<size_t>(prev));
                }
            }

            return;
        }

        WinPdfObject xref_obj = read_obj_from_offset(0, offset);
        if (!xref_obj.is_stream || xref_obj.dict.empty()) {
            return;
        }

        const std::string type_name = parse_name_value_after_key(xref_obj.dict, "/Type");
        if (xref_obj.dict.find("/Encrypt") != std::string::npos) {
            encrypted_ = true;
        }
        const bool is_xref_stream =
            (type_name == "XRef") ||
            (xref_obj.dict.find("/Type/XRef") != std::string::npos) ||
            (xref_obj.dict.find("/Type /XRef") != std::string::npos);
        if (!is_xref_stream) {
            return;
        }

        std::vector<uint8_t> decoded = decode_stream_data(xref_obj.stream, xref_obj.dict, nullptr);
        if (decoded.empty()) {
            decoded = xref_obj.stream;
        }

        std::vector<int> w = parse_int_array_after_key(xref_obj.dict, "/W");
        if (w.size() >= 3 && !decoded.empty()) {
            std::vector<int> index = parse_int_array_after_key(xref_obj.dict, "/Index");
            if (index.empty()) {
                int size_val = parse_int_after_key(xref_obj.dict, "/Size", -1);
                if (size_val > 0) {
                    index.push_back(0);
                    index.push_back(size_val);
                }
            }

            const int w0 = std::max(0, w[0]);
            const int w1 = std::max(0, w[1]);
            const int w2 = std::max(0, w[2]);

            auto read_field = [&](size_t& p, int len) -> uint64_t {
                uint64_t v = 0;
                for (int i = 0; i < len && p < decoded.size(); ++i) {
                    v = (v << 8) | static_cast<uint64_t>(decoded[p++]);
                }
                return v;
            };

            size_t p = 0;
            for (size_t seg = 0; seg + 1 < index.size(); seg += 2) {
                const int start_obj = index[seg];
                const int count = index[seg + 1];
                if (count <= 0) {
                    continue;
                }

                for (int i = 0; i < count; ++i) {
                    if (p >= decoded.size()) {
                        break;
                    }

                    uint64_t f0 = read_field(p, w0);
                    uint64_t f1 = read_field(p, w1);
                    uint64_t f2 = read_field(p, w2);

                    const int type = (w0 == 0) ? 1 : static_cast<int>(f0);
                    const int obj_id = start_obj + i;

                    if (type == 1 && obj_id > 0) {
                        if (xref.find(obj_id) == xref.end()) {
                            xref[obj_id] = static_cast<size_t>(f1);
                        }
                    } else if (type == 2 && obj_id > 0 &&
                               f1 <= static_cast<uint64_t>(std::numeric_limits<int>::max()) &&
                               f2 <= static_cast<uint64_t>(std::numeric_limits<int>::max())) {
                        if (objstm_lookup.find(obj_id) == objstm_lookup.end()) {
                            objstm_lookup[obj_id] = {static_cast<int>(f1), static_cast<int>(f2)};
                        }
                    }
                }
            }
        }

        if (root_id <= 0) {
            int rid = parse_ref_id_after_key(xref_obj.dict, "/Root");
            if (rid > 0) {
                root_id = rid;
            }
        }

        int xref_stm = parse_int_after_key(xref_obj.dict, "/XRefStm", -1);
        if (xref_stm >= 0) {
            parse_chain(static_cast<size_t>(xref_stm));
        }

        int prev = parse_int_after_key(xref_obj.dict, "/Prev", -1);
        if (prev >= 0) {
            parse_chain(static_cast<size_t>(prev));
        }
    };

    const long sx = find_startxref();
    if (sx >= 0) {
        parse_chain(static_cast<size_t>(sx));
    }

    // Fallback for damaged PDFs: scan for object headers and fill only missing entries.
    if (xref.empty()) {
        const char* fv_data = file_view_.data();
        const size_t fv_size = file_view_.size();
        for (size_t i = 1; i + 3 < fv_size; ++i) {
            if (fv_data[i] != 'o' || fv_data[i + 1] != 'b' || fv_data[i + 2] != 'j') {
                continue;
            }
            if (!is_white(static_cast<uint8_t>(fv_data[i - 1]))) {
                continue;
            }

            size_t line_start = i;
            while (line_start > 0 &&
                   fv_data[line_start - 1] != '\n' &&
                   fv_data[line_start - 1] != '\r') {
                --line_start;
            }

            const size_t line_len = (i + 3) - line_start;
            std::string header(fv_data + line_start, line_len);
            int obj_id = 0;
            int obj_gen = 0;
            if (wz_parse_obj_header(header.c_str(), obj_id, obj_gen) && obj_id > 0) {
                if (xref.find(obj_id) == xref.end()) {
                    xref[obj_id] = line_start;
                }
            }
        }
    }
}

int WinPdfDocument::parse_ref_id_after_key(const std::string& dict, const std::string& key) {
    size_t pos = dict.find(key);
    if (pos == std::string::npos) {
        return -1;
    }

    pos += key.size();
    while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
        ++pos;
    }

    int id = 0;
    int gen = 0;
    if (wz_parse_obj_ref(dict.c_str() + pos, id, gen) && id > 0) {
        return id;
    }
    return -1;
}

std::vector<int> WinPdfDocument::parse_ref_array_after_key(const std::string& dict, const std::string& key) {
    std::vector<int> ids;
    auto parse_refs_from_array_text = [&](const std::string& array_src, std::vector<int>& out_ids) {
        size_t arr_start = array_src.find('[');
        size_t arr_end = array_src.find(']', arr_start == std::string::npos ? 0 : arr_start);
        if (arr_start == std::string::npos || arr_end == std::string::npos || arr_end <= arr_start + 1) {
            return;
        }

        std::string refs_text = array_src.substr(arr_start + 1, arr_end - arr_start - 1);
        const char* p = refs_text.c_str();
        while (*p) {
            int id = 0;
            int gen = 0;
            char r = 0;
            int consumed = 0;
            if (!wz_parse_xref_line_3(p, id, gen, r, consumed) || consumed <= 0) {
                break;
            }
            if (r == 'R' && id > 0) {
                out_ids.push_back(id);
            }
            p += consumed;
        }
    };

    size_t pos = dict.find(key);
    if (pos == std::string::npos) {
        return ids;
    }

    pos += key.size();
    while (pos < dict.size() && std::isspace(static_cast<unsigned char>(dict[pos]))) {
        ++pos;
    }

    if (pos < dict.size() && dict[pos] == '[') {
        parse_refs_from_array_text(dict.substr(pos), ids);
        return ids;
    }

    int single = parse_ref_id_after_key(dict, key);
    if (single > 0) {
        WinPdfObject arr_obj = read_obj(single);
        std::vector<int> nested_ids;
        if (!arr_obj.body.empty()) {
            parse_refs_from_array_text(arr_obj.body, nested_ids);
        }
        if (nested_ids.empty() && !arr_obj.dict.empty()) {
            parse_refs_from_array_text(arr_obj.dict, nested_ids);
        }

        if (!nested_ids.empty()) {
            ids.insert(ids.end(), nested_ids.begin(), nested_ids.end());
        } else {
            ids.push_back(single);
        }
    }
    return ids;
}

bool WinPdfDocument::looks_like_text_content_stream(const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) {
        return false;
    }

    const size_t sample_len = std::min<size_t>(bytes.size(), 4096);
    std::string s(reinterpret_cast<const char*>(bytes.data()), sample_len);

    const bool has_bt = (s.find("BT") != std::string::npos);
    const bool has_et = (s.find("ET") != std::string::npos);
    const bool has_text_op =
        (s.find("Tj") != std::string::npos) ||
        (s.find("TJ") != std::string::npos) ||
        (s.find("Tf") != std::string::npos) ||
        (s.find("Td") != std::string::npos) ||
        (s.find("Tm") != std::string::npos);

    return has_bt && has_et && has_text_op;
}

bool WinPdfDocument::is_page_object(const std::string& dict) {
    size_t type_pos = dict.find("/Type");
    if (type_pos == std::string::npos) {
        return false;
    }

    size_t page_pos = dict.find("/Page", type_pos);
    if (page_pos == std::string::npos) {
        return false;
    }
    if (page_pos + 5 < dict.size() && dict[page_pos + 5] == 's') {
        return false;
    }
    return true;
}

bool WinPdfDocument::has_structure_tree() {
    if (root_id <= 0) return false;
    const WinPdfObject catalog = read_obj(root_id);
    if (parse_ref_id_after_key(catalog.dict, "/StructTreeRoot") > 0) {
        return true;
    }
    std::string inline_root;
    extract_inline_dict_after_key(catalog.dict, "/StructTreeRoot", inline_root);
    return !inline_root.empty();
}

int WinPdfDocument::get_page_struct_parents_key(int page_idx) {
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size())) return -1;
    const WinPdfObject page_object = read_obj(page_ids[page_idx]);
    size_t key_pos = page_object.dict.find("/StructParents");
    if (key_pos == std::string::npos) return -1;
    const char* value = page_object.dict.c_str() + key_pos + 14;
    while (*value && std::isspace(static_cast<unsigned char>(*value))) ++value;
    char* end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if (end == value || parsed < 0 || parsed > INT_MAX) return -1;
    return static_cast<int>(parsed);
}

std::vector<WinPageStructureMark> WinPdfDocument::get_page_structure_marks(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    std::vector<WinPageStructureMark> out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || root_id <= 0) return out;
    const int target_page_id = page_ids[page_idx];
    const WinPdfObject catalog = read_obj(root_id);
    const int root_struct_id = parse_ref_id_after_key(catalog.dict, "/StructTreeRoot");
    if (root_struct_id <= 0) return out;

    auto get_entry = [](const std::map<std::string, std::string>& entries, const char* key) -> std::string {
        const auto it = entries.find(key);
        return it == entries.end() ? std::string() : trim_copy(it->second);
    };
    auto read_ref = [](const std::string& value) -> int {
        int id = 0, generation = 0;
        return wz_parse_obj_ref(value.c_str(), id, generation) && id > 0 ? id : -1;
    };
    auto object_dict = [&](int id) -> std::string {
        if (id <= 0) return {};
        const WinPdfObject object = read_obj(id);
        return !object.dict.empty() ? object.dict : extract_first_dict_fragment(object.body);
    };
    auto resolve_value = [&](const std::string& raw) -> std::string {
        const int id = read_ref(raw);
        if (id > 0) {
            const WinPdfObject object = read_obj(id);
            if (!object.dict.empty()) return object.dict;
            if (!object.body.empty()) {
                const std::string dict = extract_first_dict_fragment(object.body);
                if (!dict.empty()) return dict;
                const size_t array_start = object.body.find('[');
                const size_t array_end = object.body.rfind(']');
                if (array_start != std::string::npos && array_end > array_start)
                    return object.body.substr(array_start, array_end - array_start + 1);
            }
            return {};
        }
        return trim_copy(raw);
    };

    const WinPdfObject structure_root = read_obj(root_struct_id);
    const std::string structure_root_dict = !structure_root.dict.empty()
        ? structure_root.dict : extract_first_dict_fragment(structure_root.body);
    if (structure_root_dict.empty()) return out;
    const auto root_entries = parse_pdf_dict_entries(structure_root_dict);

    // ParentTree is a number tree, not a flat dictionary: walk /Kids and
    // collect each /Nums key/value pair, resolving compressed/indirect nodes.
    std::map<int, std::string> parent_tree;
    std::set<int> visited_number_tree;
    std::function<void(const std::string&, int)> read_number_tree;
    read_number_tree = [&](const std::string& raw_node, int depth) {
        if (depth > 48) return;
        const int ref = read_ref(raw_node);
        std::string node_dict = trim_copy(raw_node);
        if (ref > 0) {
            if (!visited_number_tree.insert(ref).second) return;
            node_dict = object_dict(ref);
        }
        if (node_dict.empty()) return;
        const auto entries = parse_pdf_dict_entries(node_dict);
        std::string nums = resolve_value(get_entry(entries, "Nums"));
        if (!nums.empty() && nums.front() == '[') {
            const auto values = split_pdf_array_items(nums);
            for (size_t i = 0; i + 1 < values.size(); i += 2) {
                char* end = nullptr;
                const long key = std::strtol(values[i].c_str(), &end, 10);
                if (end != values[i].c_str() && key >= 0 && key <= INT_MAX)
                    parent_tree[static_cast<int>(key)] = trim_copy(values[i + 1]);
            }
        }
        std::string kids = resolve_value(get_entry(entries, "Kids"));
        if (!kids.empty() && kids.front() == '[') {
            for (const auto& child : split_pdf_array_items(kids)) read_number_tree(child, depth + 1);
        }
    };
    read_number_tree(get_entry(root_entries, "ParentTree"), 0);

    std::map<std::string, std::string> role_map;
    std::string role_map_dict = resolve_value(get_entry(root_entries, "RoleMap"));
    if (!role_map_dict.empty()) role_map = parse_pdf_dict_entries(role_map_dict);
    auto canonical_role = [&](std::string role) {
        std::set<std::string> seen;
        for (int i = 0; i < 8 && seen.insert(role).second; ++i) {
            const auto it = role_map.find(role);
            if (it == role_map.end()) break;
            std::string mapped = trim_copy(it->second);
            if (mapped.size() > 1 && mapped[0] == '/') mapped.erase(0, 1);
            if (mapped.empty()) break;
            role = std::move(mapped);
        }
        return role;
    };

    std::set<int> page_annotation_ids;
    for (const int annotation_id : parse_ref_array_after_key(read_obj(target_page_id).dict, "/Annots"))
        if (annotation_id > 0) page_annotation_ids.insert(annotation_id);
    std::set<std::string> emitted;
    int next_reading_order = 0;
    auto append_mark = [&](int mcid, int structure_id, int parent_id, int page_id,
                           const std::string& role, const std::string& alt, const std::string& title,
                           int stream_id, int annotation_id, const std::string& actual_text,
                           const std::vector<std::string>& path, const std::string& source,
                           bool object_reference, int forced_order = -1) {
        if (page_id != target_page_id && !(annotation_id > 0 && page_annotation_ids.count(annotation_id))) return;
        if (mcid < 0 && annotation_id < 0) return;
        const std::string key = std::to_string(mcid) + ":" + std::to_string(structure_id) + ":" + std::to_string(annotation_id);
        if (!emitted.insert(key).second) return;
        WinPageStructureMark mark;
        mark.mcid = mcid;
        mark.structure_object_id = structure_id;
        mark.parent_structure_object_id = parent_id;
        mark.page_object_id = page_id > 0 ? page_id : target_page_id;
        mark.role = canonical_role(role);
        mark.alt_raw = alt;
        mark.title_raw = title;
        mark.content_stream_obj_id = stream_id;
        mark.annotation_obj_id = annotation_id;
        mark.reading_order = forced_order >= 0 ? forced_order : next_reading_order++;
        mark.is_object_reference = object_reference;
        mark.actual_text = actual_text;
        mark.mapping_source = source;
        mark.structure_path = path;
        for (auto& path_role : mark.structure_path) path_role = canonical_role(path_role);
        out.push_back(std::move(mark));
    };

    std::set<int> visited_struct;
    std::function<void(const std::string&, int, int, int, const std::string&, const std::string&,
                       const std::string&, const std::string&, const std::vector<std::string>&, int)> visit_k;
    std::function<void(int, int, int, const std::vector<std::string>&, int)> visit_struct;
    visit_k = [&](const std::string& raw_value, int inherited_page, int structure_id, int parent_id,
                  const std::string& role, const std::string& alt, const std::string& title,
                  const std::string& actual_text, const std::vector<std::string>& path, int depth) {
        if (depth > 64) return;
        const std::string value = trim_copy(raw_value);
        if (value.empty() || value == "null") return;
        if (value.front() == '[') {
            for (const auto& child : split_pdf_array_items(value))
                visit_k(child, inherited_page, structure_id, parent_id, role, alt, title, actual_text, path, depth + 1);
            return;
        }
        if (value.size() >= 4 && value[0] == '<' && value[1] == '<') {
            const auto entries = parse_pdf_dict_entries(value);
            const std::string type_value = get_entry(entries, "Type");
            std::string type = type_value;
            if (!type.empty() && type[0] == '/') type.erase(0, 1);
            int page_ref = read_ref(get_entry(entries, "Pg"));
            const int effective_page = page_ref > 0 ? page_ref : inherited_page;
            if (type == "MCR" || entries.find("MCID") != entries.end()) {
                const std::string mcid_text = get_entry(entries, "MCID");
                char* end = nullptr;
                const long mcid = std::strtol(mcid_text.c_str(), &end, 10);
                if (end && end != mcid_text.c_str() && mcid >= 0) {
                    int stream_id = read_ref(get_entry(entries, "Stm"));
                    append_mark(static_cast<int>(mcid), structure_id, parent_id, effective_page, role, alt, title,
                                stream_id, -1, actual_text, path, "StructTreeRoot.K", false);
                }
                return;
            }
            if (type == "OBJR" || entries.find("Obj") != entries.end()) {
                const int object_id = read_ref(get_entry(entries, "Obj"));
                append_mark(-1, structure_id, parent_id, effective_page, role, alt, title, -1, object_id,
                            actual_text, path, "StructTreeRoot.K/OBJR", true);
                return;
            }
            if (entries.find("S") != entries.end()) {
                const std::string role_value = get_entry(entries, "S");
                std::string child_role = role_value;
                if (!child_role.empty() && child_role[0] == '/') child_role.erase(0, 1);
                std::vector<std::string> child_path = path;
                child_path.push_back(child_role);
                std::string child_actual;
                extract_actual_text_from_dict(value, child_actual);
                visit_k(get_entry(entries, "K"), effective_page, -1, structure_id, child_role,
                        get_entry(entries, "Alt"), get_entry(entries, "T"), child_actual,
                        child_path, depth + 1);
            }
            return;
        }
        const int ref_id = read_ref(value);
        if (ref_id > 0) {
            const WinPdfObject referenced = read_obj(ref_id);
            const std::string dict = !referenced.dict.empty()
                ? referenced.dict : extract_first_dict_fragment(referenced.body);
            if (dict.empty()) {
                const size_t array_start = referenced.body.find('[');
                const size_t array_end = referenced.body.rfind(']');
                if (array_start != std::string::npos && array_end != std::string::npos && array_end > array_start) {
                    visit_k(referenced.body.substr(array_start, array_end - array_start + 1), inherited_page,
                            structure_id, parent_id, role, alt, title, actual_text, path, depth + 1);
                } else if (!referenced.body.empty()) {
                    visit_k(referenced.body, inherited_page, structure_id, parent_id, role, alt,
                            title, actual_text, path, depth + 1);
                }
                return;
            }
            const auto entries = parse_pdf_dict_entries(dict);
            if (entries.find("S") != entries.end()) {
                visit_struct(ref_id, inherited_page, structure_id, path, depth + 1);
            } else if (entries.find("MCID") != entries.end() || entries.find("Obj") != entries.end()) {
                visit_k(dict, inherited_page, structure_id, parent_id, role, alt, title, actual_text, path, depth + 1);
            }
            return;
        }
        char* end = nullptr;
        const long mcid = std::strtol(value.c_str(), &end, 10);
        if (end != value.c_str() && *end == '\0' && mcid >= 0)
            append_mark(static_cast<int>(mcid), structure_id, parent_id, inherited_page, role, alt, title,
                        -1, -1, actual_text, path, "StructTreeRoot.K", false);
    };
    visit_struct = [&](int object_id, int inherited_page, int parent_id,
                       const std::vector<std::string>& parent_path, int depth) {
        if (depth > 64 || object_id <= 0 || !visited_struct.insert(object_id).second) return;
        const std::string dict = object_dict(object_id);
        if (dict.empty()) return;
        const auto entries = parse_pdf_dict_entries(dict);
        std::string role = get_entry(entries, "S");
        if (role.empty()) return;
        if (role[0] == '/') role.erase(0, 1);
        const int page_ref = read_ref(get_entry(entries, "Pg"));
        const int effective_page = page_ref > 0 ? page_ref : inherited_page;
        const std::string alt = get_entry(entries, "Alt");
        const std::string title = get_entry(entries, "T");
        std::string actual_text;
        extract_actual_text_from_dict(dict, actual_text);
        std::vector<std::string> path = parent_path;
        path.push_back(role);
        visit_k(get_entry(entries, "K"), effective_page, object_id, parent_id, role, alt, title,
                actual_text, path, depth + 1);
    };
    visit_k(get_entry(root_entries, "K"), -1, -1, root_struct_id, "", "", "", "", {}, 0);

    // ParentTree is authoritative for MCID and annotation ownership. Add any
    // entries absent from the structure tree's K traversal, without replacing
    // the tree's explicit read order when it is available.
    const int page_key = get_page_struct_parents_key(page_idx);
    if (page_key >= 0) {
        const auto it = parent_tree.find(page_key);
        if (it != parent_tree.end()) {
            const std::string value = resolve_value(it->second);
            if (!value.empty() && value.front() == '[') {
                const auto entries = split_pdf_array_items(value);
                for (size_t mcid = 0; mcid < entries.size(); ++mcid) {
                    const int struct_id = read_ref(entries[mcid]);
                    if (struct_id <= 0) continue;
                    const std::string key = std::to_string(mcid) + ":" + std::to_string(struct_id) + ":-1";
                    if (emitted.count(key)) continue;
                    const std::string dict = object_dict(struct_id);
                    const auto struct_entries = parse_pdf_dict_entries(dict);
                    std::string role = get_entry(struct_entries, "S");
                    if (!role.empty() && role[0] == '/') role.erase(0, 1);
                    const int parent_id = read_ref(get_entry(struct_entries, "P"));
                    std::vector<std::string> path;
                    std::set<int> ancestors;
                    int ancestor_id = parent_id;
                    while (ancestor_id > 0 && ancestors.insert(ancestor_id).second && path.size() < 64) {
                        const auto ancestor_entries = parse_pdf_dict_entries(object_dict(ancestor_id));
                        std::string ancestor_role = get_entry(ancestor_entries, "S");
                        if (ancestor_role.empty()) break;
                        if (ancestor_role[0] == '/') ancestor_role.erase(0, 1);
                        path.push_back(ancestor_role);
                        ancestor_id = read_ref(get_entry(ancestor_entries, "P"));
                    }
                    std::reverse(path.begin(), path.end());
                    path.push_back(role);
                    std::string actual_text;
                    extract_actual_text_from_dict(dict, actual_text);
                    append_mark(static_cast<int>(mcid), struct_id, parent_id, target_page_id, role,
                                get_entry(struct_entries, "Alt"), get_entry(struct_entries, "T"), -1, -1,
                                actual_text, path, "ParentTree", false);
                }
            }
        }
    }

    // Annotation /StructParent is a scalar key into ParentTree. The value is
    // the owning StructElem; its /K should contain an OBJR for the annotation.
    const WinPdfObject page_object = read_obj(target_page_id);
    for (const int annotation_id : parse_ref_array_after_key(page_object.dict, "/Annots")) {
        if (annotation_id <= 0) continue;
        const auto annotation_entries = parse_pdf_dict_entries(object_dict(annotation_id));
        const std::string struct_parent_text = get_entry(annotation_entries, "StructParent");
        char* end = nullptr;
        const long key = std::strtol(struct_parent_text.c_str(), &end, 10);
        if (!end || end == struct_parent_text.c_str() || key < 0 || key > INT_MAX) continue;
        const auto pt = parent_tree.find(static_cast<int>(key));
        if (pt == parent_tree.end()) continue;
        const int owner_id = read_ref(pt->second);
        if (owner_id <= 0) continue;
        const std::string owner_dict = object_dict(owner_id);
        const auto owner_entries = parse_pdf_dict_entries(owner_dict);
        std::string role = get_entry(owner_entries, "S");
        if (!role.empty() && role[0] == '/') role.erase(0, 1);
        const int parent_id = read_ref(get_entry(owner_entries, "P"));
        std::vector<std::string> path;
        if (!role.empty()) path.push_back(role);
        std::string actual_text;
        extract_actual_text_from_dict(owner_dict, actual_text);
        const std::string key_text = "-1:" + std::to_string(owner_id) + ":" + std::to_string(annotation_id);
        if (!emitted.count(key_text))
            append_mark(-1, owner_id, parent_id, target_page_id, role, get_entry(owner_entries, "Alt"),
                        get_entry(owner_entries, "T"), -1, annotation_id, actual_text, path,
                        "ParentTree/StructParent", true);
        // Populate object-ref on a mark found while traversing /K.
        for (auto& mark : out) {
            if (mark.structure_object_id == owner_id && mark.annotation_obj_id < 0 && mark.mcid < 0) {
                mark.annotation_obj_id = annotation_id;
                mark.is_object_reference = true;
                mark.mapping_source += "+ParentTree/StructParent";
                break;
            }
        }
    }
    return out;
}

bool WinPdfDocument::has_flate_filter(const std::string& dict) {
    if (dict.find("/FlateDecode") != std::string::npos) {
        return true;
    }
    if (dict.find("/Filter /Fl") != std::string::npos) {
        return true;
    }
    if (dict.find("/Filter[/Fl") != std::string::npos) {
        return true;
    }
    return false;
}

bool WinPdfDocument::is_type0_font_dict(const std::string& dict) {
    return (parse_name_value_after_key(dict, "/Subtype") == "Type0") ||
           (dict.find("/Subtype /Type0") != std::string::npos) ||
           (dict.find("/Subtype/Type0") != std::string::npos) ||
           (dict.find("/Encoding /Identity-H") != std::string::npos) ||
           (dict.find("/Encoding/Identity-H") != std::string::npos);
}

bool WinPdfDocument::resolve_type0_descendant_font(const WinPdfObject& font_obj, WinPdfObject& descendant_font_obj) {
    descendant_font_obj = {};
    if (!is_type0_font_dict(font_obj.dict)) return false;

    std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
    if (descendant_ids.empty()) {
        int single_descendant = parse_ref_id_after_key(font_obj.dict, "/DescendantFonts");
        if (single_descendant > 0) descendant_ids.push_back(single_descendant);
    }
    if (descendant_ids.empty() || descendant_ids.front() <= 0) return false;

    descendant_font_obj = read_obj(descendant_ids.front());
    return descendant_font_obj.id > 0 || !descendant_font_obj.dict.empty() || !descendant_font_obj.body.empty();
}

bool WinPdfDocument::resolve_font_descriptor_dict(const WinPdfObject& font_obj, std::string& descriptor_dict) {
    descriptor_dict.clear();

    auto read_descriptor_from_dict = [&](const std::string& dict) -> bool {
        int descriptor_ref = parse_ref_id_after_key(dict, "/FontDescriptor");
        if (descriptor_ref > 0) {
            WinPdfObject descriptor_obj = read_obj(descriptor_ref);
            descriptor_dict = descriptor_obj.dict;
        }
        if (descriptor_dict.empty()) extract_inline_dict_after_key(dict, "/FontDescriptor", descriptor_dict);
        return !descriptor_dict.empty();
    };

    if (read_descriptor_from_dict(font_obj.dict)) return true;

    WinPdfObject descendant_font_obj;
    if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
        return read_descriptor_from_dict(descendant_font_obj.dict);
    }
    return false;
}

WinPdfDocument::CidToGidMapData WinPdfDocument::load_cid_to_gid_map(const WinPdfObject& font_obj) {
    CidToGidMapData cid_to_gid;

    WinPdfObject descendant_font_obj;
    if (!resolve_type0_descendant_font(font_obj, descendant_font_obj)) return cid_to_gid;

    std::string cid_to_gid_map_val = parse_name_value_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
    if (cid_to_gid_map_val == "Identity") {
        cid_to_gid.has_map = true;
        cid_to_gid.identity = true;
        return cid_to_gid;
    }

    int cid_to_gid_map_ref = parse_ref_id_after_key(descendant_font_obj.dict, "/CIDToGIDMap");
    if (cid_to_gid_map_ref > 0) {
        WinPdfObject map_obj = read_obj(cid_to_gid_map_ref);
        if (map_obj.is_stream && !map_obj.stream.empty()) {
            std::vector<uint8_t> decoded_map = decode_stream_data(map_obj.stream, map_obj.dict, this);
            if (decoded_map.empty()) decoded_map = map_obj.stream;

            if (!decoded_map.empty() && decoded_map.size() % 2 == 0) {
                cid_to_gid.has_map = true;
                cid_to_gid.identity = false;
                size_t num_entries = decoded_map.size() / 2;
                cid_to_gid.values.resize(num_entries);
                for (size_t i = 0; i < num_entries; ++i) {
                    uint16_t gid = (static_cast<uint16_t>(decoded_map[2 * i]) << 8) | static_cast<uint16_t>(decoded_map[2 * i + 1]);
                    cid_to_gid.values[i] = gid;
                }
            }
        }
    }
    return cid_to_gid;
}

void WinPdfDocument::fill_missing_unicode_from_freetype(const WinPdfObject& font_obj,
                                                        std::unordered_map<int, std::vector<int>>& unicode_map,
                                                        const std::map<int, std::string>& diff_names) {
#ifdef WINEXTRACT_USE_FREETYPE
    FT_Library library = get_freetype_library();
    if (!library) return;

    bool is_type0_subtype = (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") ||
                            (font_obj.dict.find("/Subtype /Type0") != std::string::npos) ||
                            (font_obj.dict.find("/Subtype/Type0") != std::string::npos) ||
                            (font_obj.dict.find("/Encoding /Identity-H") != std::string::npos) ||
                            (font_obj.dict.find("/Encoding/Identity-H") != std::string::npos);
    const CidToGidMapData cid_to_gid = load_cid_to_gid_map(font_obj);

    std::string descriptor_dict;
    resolve_font_descriptor_dict(font_obj, descriptor_dict);

    std::string base_font_name = parse_name_value_after_key(font_obj.dict, "/BaseFont");
    if (base_font_name.empty() && is_type0_subtype) {
        WinPdfObject descendant_font_obj;
        if (resolve_type0_descendant_font(font_obj, descendant_font_obj)) {
            base_font_name = parse_name_value_after_key(descendant_font_obj.dict, "/BaseFont");
        }
    }
    base_font_name = normalize_pdf_font_name(base_font_name);

    FT_Face face = nullptr;
    std::vector<uint8_t> font_bytes;

    if (!descriptor_dict.empty()) {
        int font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile2");
        if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile");
        if (font_file_ref <= 0) font_file_ref = parse_ref_id_after_key(descriptor_dict, "/FontFile3");

        if (font_file_ref > 0) {
            WinPdfObject font_file_obj = read_obj(font_file_ref);
            if (font_file_obj.is_stream && !font_file_obj.stream.empty()) {
                font_bytes = decode_stream_data(font_file_obj.stream, font_file_obj.dict, this);
                if (font_bytes.empty()) font_bytes = font_file_obj.stream;
            }
        }
    }

    uint64_t font_hash = fnv1a_hash_bytes(font_bytes);
    if (!base_font_name.empty()) font_hash ^= fnv1a_hash_string(base_font_name);
    std::shared_ptr<CachedFreetypeData> cached_data;

    {
        std::shared_lock<std::shared_mutex> lock(g_global_freetype_cache_mutex);
        auto it = g_global_freetype_cache.find(font_hash);
        if (it != g_global_freetype_cache.end()) cached_data = it->second;
    }

    std::shared_ptr<std::unordered_map<unsigned int, int>> cached_gid_map;
    std::shared_ptr<std::unordered_map<std::string, unsigned int>> cached_name_map;

    bool is_system_font = false;
    if (cached_data) {
        cached_gid_map = cached_data->gid_to_unicode;
        cached_name_map = cached_data->name_to_gid;
        is_system_font = cached_data->is_system_font;
    } else {
        if (!font_bytes.empty()) {
            FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(font_bytes.data()), static_cast<FT_Long>(font_bytes.size()), 0, &face);
        }
        if (!face) {
            std::vector<std::string> system_candidates = get_system_font_candidates(base_font_name);
            for (const std::string& candidate : system_candidates) {
                if (FT_New_Face(library, candidate.c_str(), 0, &face) == 0) {
                    is_system_font = true;
                    break;
                }
            }
        }
        if (!face) return;

        auto gid_to_unicode = std::make_shared<std::unordered_map<unsigned int, int>>();
        auto name_to_gid = std::make_shared<std::unordered_map<std::string, unsigned int>>();

        auto collect_gid_unicode = [&]() {
            if (face->charmap == nullptr) return;
            FT_UInt gid = 0;
            FT_ULong charcode = FT_Get_First_Char(face, &gid);
            while (gid != 0) {
                if (charcode > 0 && charcode <= 0x10FFFFUL && gid_to_unicode->find(gid) == gid_to_unicode->end()) {
                    (*gid_to_unicode)[gid] = static_cast<int>(charcode);
                }
                charcode = FT_Get_Next_Char(face, charcode, &gid);
            }
            if (FT_HAS_GLYPH_NAMES(face)) {
                for (FT_UInt g = 0; g < (FT_UInt)face->num_glyphs; ++g) {
                    char gname[64];
                    if (FT_Get_Glyph_Name(face, g, gname, sizeof(gname)) == 0) {
                        std::string gname_str(gname);
                        (*name_to_gid)[gname_str] = g;
                        if (gid_to_unicode->find(g) == gid_to_unicode->end()) {
                            int cp = glyph_name_to_unicode(gname_str);
                            if (cp > 0) (*gid_to_unicode)[g] = cp;
                        }
                    }
                }
            }
        };

        FT_CharMap saved_charmap = face->charmap;
        if (FT_Select_Charmap(face, FT_ENCODING_UNICODE) == 0) collect_gid_unicode();
        if (face->num_charmaps > 0 && face->charmaps != nullptr) {
            for (int ci = 0; ci < face->num_charmaps; ++ci) {
                FT_CharMap cmap = face->charmaps[ci];
                if (cmap == nullptr || cmap == face->charmap) continue;
                if (FT_Set_Charmap(face, cmap) == 0) collect_gid_unicode();
            }
        }
        if (saved_charmap != nullptr && face->charmap != saved_charmap) {
            FT_Set_Charmap(face, saved_charmap);
        }

        cached_gid_map = gid_to_unicode;
        cached_name_map = name_to_gid;
        cached_data = std::make_shared<CachedFreetypeData>();
        cached_data->gid_to_unicode = cached_gid_map;
        cached_data->name_to_gid = cached_name_map;
        cached_data->is_system_font = is_system_font;
        {
            std::unique_lock<std::shared_mutex> lock(g_global_freetype_cache_mutex);
            g_global_freetype_cache[font_hash] = cached_data;
        }
    }

    auto lookup_gid_for_code = [&](int code) -> FT_UInt {
        if (code < 0) return 0;
        if (is_type0_subtype) {
            if (cid_to_gid.has_map) {
                if (cid_to_gid.identity) return static_cast<FT_UInt>(code);
                if (static_cast<size_t>(code) < cid_to_gid.values.size()) {
                    return static_cast<FT_UInt>(cid_to_gid.values[static_cast<size_t>(code)]);
                }
            }
            return 0;
        }
        FT_UInt gid = 0;
        auto diff_it = diff_names.find(code);
        if (diff_it != diff_names.end() && cached_name_map) {
            auto it = cached_name_map->find(diff_it->second);
            if (it != cached_name_map->end()) gid = it->second;
        }
        if (gid == 0 && cached_name_map) {
            char char_name[32];
            snprintf(char_name, sizeof(char_name), "char%02X", code);
            auto it = cached_name_map->find(char_name);
            if (it != cached_name_map->end()) gid = it->second;
        }
        return gid;
    };

    std::vector<int> codes_to_process;
    if (is_type0_subtype) {
        if (cid_to_gid.has_map) {
            int max_code = cid_to_gid.identity ? 65535 : static_cast<int>(cid_to_gid.values.size());
            for (int c = 0; c < max_code; ++c) codes_to_process.push_back(c);
        }
    } else {
        for (int c = 0; c < 256; ++c) codes_to_process.push_back(c);
    }

    for (int code : codes_to_process) {
        if (unicode_map.find(code) != unicode_map.end() && !unicode_map[code].empty() && unicode_map[code][0] != 0xFFFD) {
            continue; // Already has a valid mapping
        }

        int cp = -1;
        if (is_type0_subtype) {
            if (!is_system_font) {
                FT_UInt gid = lookup_gid_for_code(code);
                if (gid > 0) {
                    auto git = cached_gid_map->find(gid);
                    if (git != cached_gid_map->end()) cp = git->second;
                }
            }
        } else {
            auto diff_it = diff_names.find(code);
            if (diff_it != diff_names.end()) cp = glyph_name_to_unicode(diff_it->second);
            if (cp <= 0 && face) {
                FT_UInt gid = lookup_gid_for_code(code);
                if (gid > 0) {
                    auto git = cached_gid_map->find(gid);
                    if (git != cached_gid_map->end()) cp = git->second;
                }
            }
        }
        if (cp > 0 && cp <= 0x10FFFF) unicode_map[code] = {cp};
    }
    if (face) FT_Done_Face(face);
#endif
}

std::map<std::string, int> WinPdfDocument::get_page_font_name_to_id(int page_idx) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    const auto cached = cached_page_font_name_ids.find(page_idx);
    if (cached != cached_page_font_name_ids.end()) return cached->second;

    std::map<std::string, int> out;
    if (page_idx < 0 || page_idx >= static_cast<int>(page_ids.size()) || page_ids.empty()) return out;

    const std::string& resources_dict = get_page_resources_dictionary(page_idx);
    if (resources_dict.empty()) {
        cached_page_font_name_ids.emplace(page_idx, out);
        return out;
    }

    std::string font_dict;
    int font_ref = parse_ref_id_after_key(resources_dict, "/Font");
    if (font_ref > 0) {
        WinPdfObject font_obj = read_obj(font_ref);
        font_dict = font_obj.dict;
    }
    if (font_dict.empty()) extract_inline_dict_after_key(resources_dict, "/Font", font_dict);
    if (!font_dict.empty()) out = parse_font_refs_from_dict(font_dict);
    cached_page_font_name_ids.emplace(page_idx, out);
    return out;
}

std::shared_ptr<const std::unordered_map<int, WinUnicodeSequence>> WinPdfDocument::get_font_unicode_map_by_id(int font_obj_id) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    auto it = cached_unicode_maps.find(font_obj_id);
    if (it != cached_unicode_maps.end()) return it->second;
    return nullptr;
}

bool WinPdfDocument::patch_font_unicode_map_lazily(int font_obj_id) {
    std::lock_guard<std::recursive_mutex> lock(cache_mutex);
    auto it = cached_unicode_maps.find(font_obj_id);
    if (it == cached_unicode_maps.end()) return false;

    std::unordered_map<int, std::vector<int>> cmap = *(it->second);
    WinPdfObject font_obj = read_obj(font_obj_id);
    
    std::string encoding_dict;
    std::string encoding_name = parse_name_value_after_key(font_obj.dict, "/Encoding");
    if (encoding_name.empty()) {
        int encoding_ref = parse_ref_id_after_key(font_obj.dict, "/Encoding");
        if (encoding_ref > 0) {
            WinPdfObject enc_obj = read_obj(encoding_ref);
            encoding_dict = enc_obj.dict;
            encoding_name = parse_name_value_after_key(enc_obj.dict, "/BaseEncoding");
            if (encoding_name.empty()) encoding_name = parse_name_value_after_key(enc_obj.body, "/BaseEncoding");
        }
    }
    if (encoding_dict.empty()) {
        extract_inline_dict_after_key(font_obj.dict, "/Encoding", encoding_dict);
        if (!encoding_dict.empty() && encoding_name.empty()) {
            encoding_name = parse_name_value_after_key(encoding_dict, "/BaseEncoding");
        }
    }
    std::map<int, std::string> diff_names;
    if (!encoding_dict.empty()) {
        std::map<int, int> dummy;
        apply_differences_to_map(encoding_dict, dummy, &diff_names);
    }

    
    // 1. Type0 font safety identification
    bool is_type0_subtype = (parse_name_value_after_key(font_obj.dict, "/Subtype") == "Type0") ||
                            (font_obj.dict.find("/Subtype /Type0") != std::string::npos) ||
                            (font_obj.dict.find("/Subtype/Type0") != std::string::npos);

    std::string base_font = parse_name_value_after_key(font_obj.dict, "/BaseFont");
    
    // 2. If it is Type0 and lacks a name, must access DescendantFonts to extract the name.
    if (base_font.empty() && is_type0_subtype) {
        std::vector<int> descendant_ids = parse_ref_array_after_key(font_obj.dict, "/DescendantFonts");
        if (!descendant_ids.empty()) {
            WinPdfObject cid_font_obj = read_obj(descendant_ids.front());
            base_font = parse_name_value_after_key(cid_font_obj.dict, "/BaseFont");
        }
    }

    // 3. Use `normalize_pdf_font_name` to trim the excess part (e.g., ABCDEF+CMMI10 -> CMMI10).
    std::string base_font_lower = to_lower_ascii(normalize_pdf_font_name(base_font));


    const std::unordered_map<int, int>* fallback_mapping = nullptr;
    if (base_font_lower.find("cmmi") != std::string::npos) {
        fallback_mapping = &get_oml_mapping();
    } else if (base_font_lower.find("cmsy") != std::string::npos) {
        fallback_mapping = &get_oms_mapping();
    } else if (base_font_lower.find("symbol") != std::string::npos) {
        fallback_mapping = &get_symbol_mapping();
    } else if (base_font_lower.find("zapfdingbats") != std::string::npos || base_font_lower.find("dingbats") != std::string::npos) {
        fallback_mapping = &get_zapf_dingbats_mapping();
    }

    if (fallback_mapping) {
        for (int i = 0; i <= 255; ++i) {
            if (cmap.find(i) == cmap.end() || cmap[i].empty() || cmap[i][0] < 32 || cmap[i][0] == 0xFFFD) {
                auto it_fallback = fallback_mapping->find(i);
                if (it_fallback != fallback_mapping->end()) {
                    cmap[i] = {it_fallback->second};
                }
            }
        }
    }

    bool is_utf16_encoding = (encoding_name.find("UTF16") != std::string::npos || encoding_name.find("UCS2") != std::string::npos);
    if (!is_utf16_encoding) {
        // fill_missing_unicode_from_freetype(font_obj, cmap, diff_names);
    }

    cached_unicode_maps[font_obj_id] = std::make_shared<const std::unordered_map<int, WinUnicodeSequence>>(std::move(cmap));
    return true;
}

} // namespace WinExtract
