#pragma once

#include <optional>
#include <nlohmann/json.hpp>

namespace WinExtract { struct WinExtractedPage; }

namespace WinExtract::PageLayoutMode {

using Json = nlohmann::json;

Json BuildPageDict(const WinExtractedPage& extracted, int page_index, bool sort_output);
Json Build(const Json& page_dict, int page_index,
           std::optional<bool> tagged_structure,
           const Json& paragraph_candidates);
Json AttachParagraphMetadata(const Json& paragraphs, const Json& layout);
Json BuildParagraphsWithMetadata(const Json& page_dict, int page_index,
                                 std::optional<bool> tagged_structure);

} // namespace WinExtract::PageLayoutMode
