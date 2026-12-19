// What /beous answers, in the language of config "language". The log stays English.

#pragma once

#include <span>
#include <string_view>
#include <utility>

namespace beous {

// "en" or "ja"; false (and English) for anything else.
bool useLanguage(std::string_view name);

// The text in that language; a text that has no translation as it is.
std::string_view tr(std::string_view english);

std::span<std::pair<std::string_view, std::string_view> const> japaneseTexts();

} // namespace beous
