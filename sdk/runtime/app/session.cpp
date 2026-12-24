// mechassault-recomp patch: one program for a whole play session (session.h).
//
// Leaving a mission restarts the game as a new process, as the Xbox restarts into the game (kernel::Relaunch). A
// launcher waits on the program it started, so it saw the game close at the first mission's end: RecompLauncher ended
// the play session, copied the saves and, when it had stepped aside for the game, opened its own window again and took
// the focus from it (player report on v0.8.4). The waiter here is that first program for as long as the game runs.
#include "app/session.h"

#include <timeapi.h>

#include <algorithm>
#include <cwchar>
#include <vector>

#include "app/app.h"

namespace app {

bool StartWithOutput(const std::wstring& exe, std::wstring line, unsigned long flags, STARTUPINFOW start,
                     PROCESS_INFORMATION& pi) {
    STARTUPINFOEXW si{};
    si.StartupInfo = start;
    std::vector<HANDLE> pass;
    auto standard = [&](DWORD which) -> HANDLE {
        HANDLE h = GetStdHandle(which);
        // a program started from Explorer may find a monitor's handle there instead of a file's
        if (!h || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN) return nullptr;
        if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) return nullptr;
        if (std::find(pass.begin(), pass.end(), h) == pass.end()) pass.push_back(h);
        return h;
    };
    HANDLE in = standard(STD_INPUT_HANDLE), out = standard(STD_OUTPUT_HANDLE), err = standard(STD_ERROR_HANDLE);
    if (!pass.empty()) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<uint8_t> room(size);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
        if (InitializeProcThreadAttributeList(list, 1, 0, &size)) {
            si.StartupInfo.cb = sizeof(si);
            // 0x400: hStdOutput is the monitor Explorer wants the window on, as STARTF_USEHOTKEY makes hStdInput a hotkey
            si.StartupInfo.dwFlags = (start.dwFlags & ~DWORD(STARTF_USEHOTKEY | 0x400)) | STARTF_USESTDHANDLES;
            si.StartupInfo.hStdInput = in;
            si.StartupInfo.hStdOutput = out;
            si.StartupInfo.hStdError = err;
            si.lpAttributeList = list;
            bool ok = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass.data(),
                                                pass.size() * sizeof(HANDLE), nullptr, nullptr) &&
                      CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE,
                                     flags | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
            DeleteProcThreadAttributeList(list);
            if (ok) return true;
        }
    }
    // no output to pass on, or it can't be: the program matters more than its output
    start.cb = sizeof(start);
    start.dwFlags &= ~DWORD(STARTF_USESTDHANDLES);
    return CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &start, &pi);
}

bool Hosted() { return std::wcsstr(GetCommandLineW(), L"--session-child") != nullptr; }

namespace {

std::wstring FileName(const std::wstring& path) { return path.substr(path.find_last_of(L"\\/") + 1); }

// the game's programs in the job, by their file name: this one's or the package's (the original 2002 release's program
// has the same name in its own folder). Not the compiler, nor a browser or Explorer window opened from the game, which
// may stay open long after it
struct Games {
    HANDLE job = nullptr;
    std::wstring self;
    std::vector<HANDLE> handles;

    void Find() {
        if (!job) return;
        std::vector<uint8_t> room;
        JOBOBJECT_BASIC_PROCESS_ID_LIST* list = nullptr;
        for (DWORD count = 256;; count *= 4) {
            room.assign(sizeof(*list) + count * sizeof(ULONG_PTR), 0);
            list = reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(room.data());
            if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, list, DWORD(room.size()), nullptr)) break;
            if (GetLastError() != ERROR_MORE_DATA || count > 100000) return;
        }
        for (DWORD i = 0; i < list->NumberOfProcessIdsInList; i++) {
            DWORD pid = DWORD(list->ProcessIdList[i]);
            if (std::any_of(handles.begin(), handles.end(), [&](HANDLE h) { return GetProcessId(h) == pid; })) continue;
            HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!h) continue;
            wchar_t path[1024];
            DWORD n = 1024;
            std::wstring name = QueryFullProcessImageNameW(h, 0, path, &n) ? FileName(std::wstring(path, n)) : L"";
            bool game = _wcsicmp(name.c_str(), self.c_str()) == 0 ||
                        _wcsicmp(name.c_str(), (std::wstring(kGame.name) + L".exe").c_str()) == 0;
            if (game && handles.size() < MAXIMUM_WAIT_OBJECTS - 1) handles.push_back(h);
            else CloseHandle(h);
        }
    }
};

}  // namespace

bool HostSession(int* code) {
    wchar_t exe[1024];
    DWORD length = GetModuleFileNameW(nullptr, exe, 1024);
    if (!length || length >= 1024) return false;
    Games games;
    games.self = FileName(exe);
    // The game's programs go in a job, which every program they start joins. This one ended by force (a launcher's Stop,
    // Task Manager) ends them with it, as ending the game itself did
    games.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!games.job) return false;
    SetInformationJobObject(games.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    STARTUPINFOW start{sizeof(start)};
    GetStartupInfoW(&start);  // the shortcut's window state and title, as if the game itself had been started
    start.lpReserved = nullptr;
    start.cbReserved2 = 0;
    start.lpReserved2 = nullptr;
    PROCESS_INFORMATION pi{};
    if (!StartWithOutput(exe, std::wstring(GetCommandLineW()) + L" --session-child",
                         CREATE_SUSPENDED | GetPriorityClass(GetCurrentProcess()), start, pi)) {
        CloseHandle(games.job);
        return false;
    }
    if (!AssignProcessToJobObject(games.job, pi.hProcess)) {
        // no way to follow the restarts: the game runs in this program instead, as it did before
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(games.job);
        return false;
    }
    games.handles.push_back(pi.hProcess);
    AllowSetForegroundWindow(pi.dwProcessId);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    timeEndPeriod(1);  // the game's own from here

    // The code given back is the last one other than 0: a crash's, which the problem report started from it outlives
    DWORD result = 0;
    while (!games.handles.empty()) {
        DWORD n = DWORD(games.handles.size());
        // messages too, though it has no window: Windows shows the busy pointer until a new program takes them
        DWORD r = MsgWaitForMultipleObjects(n, games.handles.data(), FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0 + n) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            continue;
        }
        if (r > WAIT_OBJECT_0 + n) break;
        HANDLE ended = games.handles[r - WAIT_OBJECT_0];
        DWORD c = 0;
        if (GetExitCodeProcess(ended, &c) && c) result = c;
        // a program starts the next one before it ends, so that one is in the job by now
        games.Find();
        games.handles.erase(games.handles.begin() + (r - WAIT_OBJECT_0));
        CloseHandle(ended);
    }
    // what the player opened from the game (a browser, a folder) stays open
    limits.BasicLimitInformation.LimitFlags = 0;
    SetInformationJobObject(games.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    CloseHandle(games.job);
    *code = int(result);
    return true;
}

}  // namespace app
