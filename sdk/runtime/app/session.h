// mechassault-recomp patch: one program for a whole play session (Windows; session.cpp)
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace app {

// CreateProcess with this program's output and input passed on, and no other handle of it: files the C runtime opened
// are inheritable, and a copy of the game that held its predecessor's could never replace them (issue #13)
bool StartWithOutput(const std::wstring& exe, std::wstring line, unsigned long flags, STARTUPINFOW start,
                     PROCESS_INFORMATION& pi);

// true in the game's programs when a waiter (HostSession) started them
bool Hosted();

// The program the player or a launcher starts stays as a small waiter: it runs the game as its child, with this
// command line and --session-child, and returns once no program of the game is left, with the game's exit code. The
// game restarts as a new process whenever a mission is left (kernel::Relaunch), and what started it (a launcher, Steam,
// a streaming host) takes the end of the program it started for the end of play. False, nothing started, when it can't
bool HostSession(int* code);

}  // namespace app
