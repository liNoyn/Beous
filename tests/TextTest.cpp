#include "Test.h"

#include "commands/Text.h"

using namespace beous;

// The placeholders of a text, in order: "{}{:.1f}".
static std::string holes(std::string_view s) {
    std::string out;
    bool        in = false;
    for (char c : s) {
        in = in || c == '{';
        if (in) out.push_back(c);
        if (c == '}') in = false;
    }
    return out;
}

TEST(japanese_has_the_same_placeholders) {
    for (auto& [en, ja] : japaneseTexts()) test::check(holes(en) == holes(ja), std::string(en).c_str(), __FILE__, __LINE__);
}

TEST(language) {
    CHECK(tr("saved") == "saved");
    CHECK(useLanguage("ja") && tr("saved") != "saved" && tr("no such text") == "no such text");
    CHECK(!useLanguage("xx") && tr("saved") == "saved");
}
