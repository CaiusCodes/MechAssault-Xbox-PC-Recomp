// From the Breakdown port: Kenney's Input Prompts fonts, built into the executable, and their maps
// (kenney_icons.h)
#include "common/app_build.h"  // MECHASSAULT_APP
#include "kenney_icons.h"

#ifdef MECHASSAULT_APP
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

namespace mechassault::kenney {

namespace data {  // kenney_icons_data.cpp, from res/prompts/kenney (CMakeLists.txt)
extern const unsigned char keyboard_mouse_ttf[], keyboard_mouse_map[], xbox_series_ttf[], xbox_series_map[],
    playstation_series_ttf[], playstation_series_map[], nintendo_switch_ttf[], nintendo_switch_map[], steam_deck_ttf[],
    steam_deck_map[];
extern const size_t keyboard_mouse_ttf_size, xbox_series_ttf_size, playstation_series_ttf_size,
    nintendo_switch_ttf_size, steam_deck_ttf_size;
}  // namespace data

namespace {

struct Embedded {
    const unsigned char* ttf;
    const size_t* size;
    const unsigned char* map;  // "name: U+E000" lines, ending in a 0
};
const Embedded kEmbedded[kSets] = {
    {data::keyboard_mouse_ttf, &data::keyboard_mouse_ttf_size, data::keyboard_mouse_map},
    {data::xbox_series_ttf, &data::xbox_series_ttf_size, data::xbox_series_map},
    {data::playstation_series_ttf, &data::playstation_series_ttf_size, data::playstation_series_map},
    {data::nintendo_switch_ttf, &data::nintendo_switch_ttf_size, data::nintendo_switch_map},
    {data::steam_deck_ttf, &data::steam_deck_ttf_size, data::steam_deck_map},
};

// each set's names to code points, read from its map once
const std::unordered_map<std::string, uint32_t>& Map(Set set) {
    static std::once_flag once;
    static std::unordered_map<std::string, uint32_t> maps[kSets];
    std::call_once(once, [] {
        for (int s = 0; s < kSets; s++) {
            const char* at = reinterpret_cast<const char*>(kEmbedded[s].map);
            while (*at) {
                const char* end = at;
                while (*end && *end != '\n') end++;
                std::string line(at, end);
                at = *end ? end + 1 : end;
                size_t colon = line.find(": U+");
                if (colon == std::string::npos) continue;
                uint32_t code = uint32_t(std::strtoul(line.c_str() + colon + 4, nullptr, 16));
                if (code) maps[s][line.substr(0, colon)] = code;
            }
        }
    });
    return maps[set];
}

}  // namespace

const Font& FontOf(Set set) {
    static Font fonts[kSets];
    static std::once_flag once;
    std::call_once(once, [] {
        for (int s = 0; s < kSets; s++) fonts[s] = {kEmbedded[s].ttf, *kEmbedded[s].size};
    });
    return fonts[set < 0 || set >= kSets ? kKeys : set];
}

uint32_t Code(Set set, const char* name) {
    if (set < 0 || set >= kSets || !name) return 0;
    const auto& m = Map(set);
    auto it = m.find(name);
    return it == m.end() ? 0 : it->second;
}

}  // namespace mechassault::kenney
#endif
