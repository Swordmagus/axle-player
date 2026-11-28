#include "../ui_winui/reference_icons.h"
using namespace media::ui;
static_assert(referenceIconBindings.size() == 93);
static_assert(referenceIconBinding(L"MusicLibraryCommandGlyph")->glyph == L'\uE940');
static_assert(referenceIconBinding(L"MTCPlayGlyph")->glyph == L'\uF5B0');
static_assert(referenceIconBinding(L"MTCPlayGlyph")->fallback == L'\uE768');
static_assert(referenceIconBinding(L"MTCPauseGlyph")->fallback == L'\uE769');
static_assert(referenceIconBinding(L"OpenFolderCommandGlyph")->fallback == L'\uE8B7');
static_assert(!referenceIconBinding(L"ChevronRight")->privateFontCovered);
static_assert(referenceIconBinding(L"unknown") == nullptr);
void compileReferenceIcons(std::filesystem::path const &executableDirectory) {
    ReferenceIcons icons;
    icons.configure(executableDirectory);
    auto home = icons.make(ReferenceIcon::home, 20);
    auto files = icons.make(L"OpenFilesCommandGlyph", 16);
    auto search = icons.make(ReferenceIcon::search, 14);
    (void)home; (void)files; (void)search;
}
