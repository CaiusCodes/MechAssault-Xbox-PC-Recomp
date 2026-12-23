// breakdown-recomp patch (native Linux build): the first start's windows, in place of the Windows setup (app/setup.cpp):
// the player's copy of the game imported (a folder with default.xbe, or a disc image), then the game's code built,
// each with its progress. Drawn with ImGui on SDL's renderer; the mouse, the keys and a controller all work.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>

#include "app/app.h"
#include "app/overlay.h"
#include "core/game_import.h"
#include "core/log.h"
#include "platform/linux/game_code_linux.h"
#include "platform/linux/linux_host.h"

namespace linuxhost {

namespace {

namespace fs = std::filesystem;

// the F1 menu's look: black, the icon's red
constexpr ImVec4 kRed{0.78f, 0.10f, 0.10f, 1.0f};
constexpr ImVec4 kRedHover{0.90f, 0.18f, 0.16f, 1.0f};
constexpr ImVec4 kText{0.91f, 0.91f, 0.89f, 1.0f};
constexpr ImVec4 kDim{0.60f, 0.60f, 0.58f, 1.0f};

// a window with ImGui on SDL's renderer, for as long as it lives
class Ui {
public:
    bool Open(const char* title) {
        if (!SDL_WasInit(SDL_INIT_VIDEO) && !SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
            LOGE("setup: no display (%s)", SDL_GetError());
            return false;
        }
        if (!SDL_CreateWindowAndRenderer(title, 960, 600, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &window_,
                                         &renderer_)) {
            LOGE("setup: no window (%s)", SDL_GetError());
            return false;
        }
        SDL_SetRenderVSync(renderer_, 1);
        SetWindowIcon(window_);
        ctx_ = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        app::LoadMenuFont();
        font_loaded_ = io.Fonts->Fonts.Size > 0;
        ImGui::StyleColorsDark();
        ImGuiStyle& st = ImGui::GetStyle();
        st.WindowRounding = 0;
        st.FrameRounding = 3;
        st.FramePadding = ImVec2(14, 8);
        st.ItemSpacing = ImVec2(12, 10);
        st.Colors[ImGuiCol_WindowBg] = ImVec4(0.04f, 0.04f, 0.04f, 1.0f);
        st.Colors[ImGuiCol_Text] = kText;
        st.Colors[ImGuiCol_Button] = ImVec4(0.16f, 0.16f, 0.16f, 1.0f);
        st.Colors[ImGuiCol_ButtonHovered] = kRedHover;
        st.Colors[ImGuiCol_ButtonActive] = kRed;
        st.Colors[ImGuiCol_Header] = ImVec4(0.22f, 0.06f, 0.06f, 1.0f);
        st.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.40f, 0.08f, 0.08f, 1.0f);
        st.Colors[ImGuiCol_HeaderActive] = kRed;
        st.Colors[ImGuiCol_PlotHistogram] = kRed;
        st.Colors[ImGuiCol_NavHighlight] = kRedHover;
        ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
        ImGui_ImplSDLRenderer3_Init(renderer_);
        return true;
    }
    ~Ui() {
        if (ctx_) {
            ImGui_ImplSDLRenderer3_Shutdown();
            ImGui_ImplSDL3_Shutdown();
            ImGui::DestroyContext(ctx_);
        }
        if (renderer_) SDL_DestroyRenderer(renderer_);
        if (window_) SDL_DestroyWindow(window_);
    }
    // one frame: false once the window was closed
    bool Frame(const std::function<void()>& draw) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return false;
        }
        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGuiIO& io = ImGui::GetIO();
        float scale = std::clamp(io.DisplaySize.y / 600.0f, 0.75f, 3.0f);
        io.FontGlobalScale = font_loaded_ ? scale * 0.62f : scale * 1.3f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        ImGui::SetWindowFontScale(1.6f);
        // mechassault-recomp patch: the game's name (it read BREAKDOWN, the game this window came from)
        std::string heading = app::GameName();
        for (char& c : heading) c = char(std::toupper(static_cast<unsigned char>(c)));
        ImGui::TextUnformatted(heading.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::Spacing();
        draw();
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255);
        SDL_RenderClear(renderer_);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
        SDL_RenderPresent(renderer_);
        return true;
    }
    SDL_Window* Window() const { return window_; }

private:
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    ImGuiContext* ctx_ = nullptr;
    bool font_loaded_ = false;
};

void Dim(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

void Bar(float fraction, const char* overlay = "") {
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.12f, 0.12f, 1.0f));
    ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1, 0), overlay);
    ImGui::PopStyleColor();
}

std::string Size(uint64_t bytes) {
    char b[32];
    std::snprintf(b, sizeof b, bytes >= (1ull << 30) ? "%.1f GB" : "%.0f MB",
                  bytes >= (1ull << 30) ? bytes / 1073741824.0 : bytes / 1048576.0);
    return b;
}

// a folder or file the player picked in the desktop's dialog (called back on another thread or during events)
struct Picked {
    std::mutex lock;
    fs::path path;
    bool fresh = false;
};
void SDLCALL OnPicked(void* user, const char* const* files, int) {
    auto* p = static_cast<Picked*>(user);
    if (!files || !files[0]) return;
    std::lock_guard l(p->lock);
    p->path = fs::u8path(files[0]);
    p->fresh = true;
}

}  // namespace

// mechassault-recomp patch: the game's note on a copy of a release this build does not run (GameInfo::release_note),
// empty for any other copy
std::string ReleaseNote(const gameimport::Check& check) {
    const wchar_t* note = app::kGame.release_note && !check.release_match && !check.xbe_code_sha1.empty()
                              ? app::kGame.release_note(check.xbe_code_sha1)
                              : nullptr;
    std::string text;
    for (const wchar_t* c = note; c && *c; c++) text += char(*c < 0x80 ? *c : '?');
    return text;
}

// the player's copy into Paths().game: a source picked from those found beside the release or in the desktop's
// dialog, checked, then imported with its progress
bool RunSetup(const gameimport::Profile& profile, app::GameFiles&) {
    Ui ui;
    if (!ui.Open((app::GameName() + " setup").c_str())) return false;
    fs::path here = app::PackageDir();  // mechassault-recomp patch: the package folder
    std::vector<fs::path> found = gameimport::Candidates(here, profile);
    fs::path source = found.empty() ? fs::path() : found.front();
    gameimport::Check check;
    if (!source.empty()) check = gameimport::Inspect(source, profile);
    Picked picked;
    gameimport::Progress progress;
    std::atomic<int> importing{0};  // 1 running, 2 done, 3 failed
    std::string error;
    std::thread worker;
    bool quit = false, done = false;
    while (!done && !quit) {
        {
            std::lock_guard l(picked.lock);
            if (picked.fresh) {
                picked.fresh = false;
                source = picked.path;
                check = gameimport::Inspect(source, profile);
                LOGR("setup: %s: %s", source.string().c_str(), check.ok ? "ready to import" : check.problem.c_str());
            }
        }
        if (importing == 2) done = true;
        bool open = ui.Frame([&] {
            if (importing == 1 || importing == 2) {
                ImGui::Text("Importing your copy of %s", app::GameName().c_str());
                Dim(source.string());
                ImGui::Spacing();
                uint64_t total = progress.total.load();
                Bar(total ? float(progress.done.load()) / float(total) : 0.0f);
                std::string current;
                {
                    std::lock_guard l(progress.lock);
                    current = progress.current;
                }
                Dim(current);
                return;
            }
            ImGui::TextWrapped("%s needs your copy of the game. Choose the folder that holds default.xbe, or a "
                               "disc image (.iso). It is copied into the game's own folder; the original is left as it is.", app::GameName().c_str());
            ImGui::Spacing();
            if (importing == 3) {
                ImGui::PushStyleColor(ImGuiCol_Text, kRedHover);
                ImGui::TextWrapped("The import failed: %s", error.c_str());
                ImGui::PopStyleColor();
            }
            for (const fs::path& f : found)
                if (ImGui::Selectable(f.string().c_str(), f == source)) {
                    source = f;
                    check = gameimport::Inspect(source, profile);
                }
            if (ImGui::Button("Choose a folder...")) SDL_ShowOpenFolderDialog(OnPicked, &picked, ui.Window(), here.c_str(), false);
            ImGui::SameLine();
            static const SDL_DialogFileFilter kIso[] = {{"Disc images", "iso;xiso"}};
            if (ImGui::Button("Choose a disc image...")) SDL_ShowOpenFileDialog(OnPicked, &picked, ui.Window(), kIso, 1, here.c_str(), false);
            ImGui::Spacing();
            ImGui::Separator();
            // mechassault-recomp patch (j, 2026-12-20): a release this version cannot run is named in plain words, and
            // not installed (none since the 2002 release's program joined the Linux package, 2026-12-22)
            const std::string other_release = ReleaseNote(check);
            if (!source.empty()) {
                ImGui::TextWrapped("%s", source.string().c_str());
                if (!other_release.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.93f, 0.73f, 0.36f, 1.0f));
                    ImGui::TextWrapped("%s", other_release.c_str());
                    ImGui::PopStyleColor();
                } else if (check.ok) {
                    Dim(check.title_name + ", " + std::to_string(check.files) + " files, " + Size(check.bytes) +
                        (check.release_match ? "" : " (a copy this build accepts by its code)"));
                    // mechassault-recomp patch (2026-12-22): a copy that plays but not in full (the original 2002
                    // release, run by its own program in the package), as the Windows installer says
                    if (const wchar_t* note = app::kGame.release_note && !check.xbe_code_sha1.empty()
                                                  ? app::kGame.release_note(check.xbe_code_sha1) : nullptr) {
                        std::string text;
                        for (const wchar_t* c = note; *c; c++) text += char(*c < 0x80 ? *c : '?');
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.93f, 0.73f, 0.36f, 1.0f));
                        ImGui::TextWrapped("%s", text.c_str());
                        ImGui::PopStyleColor();
                    }
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, kRedHover);
                    ImGui::TextWrapped("%s", check.problem.c_str());
                    ImGui::PopStyleColor();
                    Dim(check.fix);
                }
            } else {
                Dim("No copy found beside the game yet.");
            }
            ImGui::Spacing();
            ImGui::BeginDisabled(!check.ok || !other_release.empty());
            if (ImGui::Button("Install")) {  // mechassault-recomp patch: as the Windows installer says (j, 2026-12-20)
                importing = 1;
                if (worker.joinable()) worker.join();
                worker = std::thread([&] {
                    bool ok = gameimport::Import(source, app::Paths().game, profile, progress, error);
                    LOGR("setup: import %s%s%s", ok ? "finished" : "failed: ", ok ? "" : error.c_str(), "");
                    importing = ok ? 2 : 3;
                });
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Quit")) quit = true;
        });
        if (!open) {
            quit = true;
            progress.cancel = true;
        }
    }
    if (worker.joinable()) worker.join();
    return done && gameimport::Imported(app::Paths().game, profile);
}

// the game code's build behind a window with its stage, a bar and the time left; true built
bool RunBuildWindow(const app::GameFiles& game) {
    Ui ui;
    if (!ui.Open(app::GameName().c_str())) return BuildGameCode(game);  // no window: the build all the same
    GameCodeProgress& p = Progress();
    std::atomic<int> state{0};  // 0 running, 1 built, 2 failed
    std::thread worker([&] { state = BuildGameCode(game) ? 1 : 2; });
    bool open = true;
    while (state == 0 && open) {
        open = ui.Frame([&] {
            ImGui::TextUnformatted("Preparing the game for this PC");
            Dim("The first start translates the game's code and compiles it; later starts skip this.");
            ImGui::Spacing();
            std::string stage;
            const float fraction = Fraction();  // mechassault-recomp patch: moves all the way (j, 2026-12-20)
            switch (p.stage.load()) {
                case GameCodeStage::Translating: stage = "Translating the game's code"; break;
                case GameCodeStage::Compiling:
                    stage = "Compiling the game's code, file " +
                            std::to_string(std::min(p.files_done.load() + 1, p.files_total.load())) + " of " +
                            std::to_string(p.files_total.load());
                    break;
                case GameCodeStage::Linking: stage = "Linking the game's code"; break;
                case GameCodeStage::Ready: stage = "Ready"; break;
            }
            ImGui::TextUnformatted(stage.c_str());
            Bar(fraction);
            if (p.stage == GameCodeStage::Compiling && p.files_done >= p.first_wave && p.bytes_done) {
                using namespace std::chrono;
                double elapsed = double(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() -
                                        p.compile_start);
                double left = elapsed * double(p.bytes_total - p.bytes_done) / double(p.bytes_done);
                int minutes = int(left / 60000.0 + 0.5);
                Dim(minutes < 1 ? "Less than a minute left" : "About " + std::to_string(minutes) + (minutes == 1 ? " minute left" : " minutes left"));
            }
        });
    }
    if (!open) p.cancel = true;
    worker.join();
    return state == 1;
}

}  // namespace linuxhost
