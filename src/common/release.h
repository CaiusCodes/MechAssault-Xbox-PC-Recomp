// mechassault-recomp: the guest addresses the host code uses, for each release it supports. Rev 1 (the 2003 build
// with the Xbox Live update: MechAssault (USA) (Rev 1), certificate version 8) is the main release; the original
// 2002 one (MechAssault (USA, Europe), version 1) keeps its addresses so either can run. Hooks and symbols are in each
// release's config (config/mechassault.toml); this is what host code reads and writes directly. Rev 1's were placed
// by code matching against the 2002 build (scripts/rev1), each one checked as docs/REV1.md says.
#pragma once
#include <cstdint>

namespace mechassault {

struct GameRelease {
    const char* name;
    uint32_t text_size;     // .text's virtual size, which tells the two apart in the loaded image's header
    uint32_t pilot;         // player 1's pilot pointer (src/common/mouse_aim.cpp)
    uint32_t pilot_vtable;  // its class
    uint32_t mech_vtable;   // the 'Mech it drives (pilot +0x10)
    uint32_t control_vtable;  // the 'Mech's controller ('Mech +0xC), which keeps the view's pitch (+0x178)
    uint32_t progress;      // the profile's campaign progress block (src/game/campaign.cpp)
    uint32_t in_play;       // a word that is 0 on every front-end screen and in the pause menu (src/game/campaign.cpp)
    uint32_t memcpy;        // the game's CRT memcpy (src/game/selftest.cpp)
    uint32_t set_widget_state;  // a menu widget's state setter (thiscall, the state: 1 normal, 3 chosen, 5 greyed out)
    uint32_t set_widget_text;   // a menu text widget's SetText (thiscall, a wide string it copies into the game's heap)
    uint32_t frame_ms;          // the frame clock's whole milliseconds: this frame's step (src/game/frame_clock.cpp)
    uint32_t clock_ms;          // and the game's time
    uint32_t net_session;         // the network session singleton's pointer (src/common/net_rate.cpp)
    uint32_t net_session_vtable;  // its first vtable
    uint32_t net_holders;         // its networked objects' holders: a vector, begin and end
    // the text of the box saying a game needs downloaded content the player lacks: a table of three wide strings
    // (English, German, French) the game picks from by language (src/common/game_info.cpp); 0: none to change
    uint32_t missing_content = 0;
};

// the release in memory, from the image's own header (0x10000); Rev 1 until the image is loaded
const GameRelease& Current();
// the release in memory is Rev 1
bool Rev1();
// an address the host code uses that only one feature needs: Rev 1's, or the original 2002 release's (each placed by
// code matching, scripts/rev1/to2002.py, and checked against Rev 1's code)
// this PC's player n (0, or 1 for split screen's second)'s pilot: in a System Link match on a guest's PC that is not
// the pilot pointer above, which is the match's first player (src/common/mouse_aim.cpp)
uint32_t LocalPilot(int n);
inline uint32_t ByRelease(uint32_t rev1, uint32_t original) { return Rev1() ? rev1 : original; }

}  // namespace mechassault
