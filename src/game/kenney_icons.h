#pragma once
// From the Breakdown port. Kenney's Input Prompts 1.5A
// (www.kenney.nl, CC0: res/prompts/kenney/License.txt), the icons the button prompts are drawn with: its icon fonts for
// keys and the mouse, Xbox Series, PlayStation, Nintendo Switch and Steam Deck controllers, built into the executable
// (CMakeLists.txt writes them out as kenney_icons_data.cpp). Each icon is a glyph in a private use code point; its
// name is the pack's file name (keyboard_w, xbox_button_a), as the font's map lists it.
#include <cstddef>
#include <cstdint>

namespace mechassault::kenney {

enum Set : int { kKeys, kXbox, kPlayStation, kSwitch, kDeck, kSets };

struct Font {
    const unsigned char* ttf = nullptr;
    size_t size = 0;
};
const Font& FontOf(Set set);

// the icon's code point in its set's font, 0 when the font has none of that name
uint32_t Code(Set set, const char* name);

}  // namespace mechassault::kenney
