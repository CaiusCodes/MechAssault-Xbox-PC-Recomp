#pragma once
// breakdown-recomp patch (native Linux build): BREAKDOWN_APP marks the hooks built with the game's whole app around them
// (window, F1 menu, test mode, settings file): the Windows build and the native Linux build, as against the SDK's
// headless harness (sdk/harness), which reads its options from the environment instead. A _WIN32 test left in the
// hooks is about Windows itself.
#if defined(_WIN32) || defined(XBE_NATIVE_LINUX)
#define BREAKDOWN_APP 1
#endif
