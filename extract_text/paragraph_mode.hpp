#ifndef WINNERZ_PARAGRAPH_MODE_HPP
#define WINNERZ_PARAGRAPH_MODE_HPP

#include <nlohmann/json.hpp>

namespace WinExtract {
namespace ParagraphMode {

using Json = nlohmann::json;
Json Build(const Json& page_dict);

} // namespace ParagraphMode
} // namespace WinExtract

#endif // WINNERZ_PARAGRAPH_MODE_HPP