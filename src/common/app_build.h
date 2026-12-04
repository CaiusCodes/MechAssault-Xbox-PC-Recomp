#pragma once
// mechassault-recomp patch (from Breakdown, native Linux build): MECHASSAULT_APP marks the hooks built with the game's
// whole app around them (window, F1 menu, settings file): the Windows build and the native Linux build, as against
// the SDK's headless harness (sdk/harness), which has none of those. A _WIN32 test left in the hooks is about
// Windows itself.
#if defined(_WIN32) || defined(XBE_NATIVE_LINUX)
#define MECHASSAULT_APP 1
#endif
