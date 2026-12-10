// IMZ Map Editor - entry point. Two script fibers: the UI fiber (input, editor, drawing) never waits; the worker
// fiber runs anything that has to wait for the game (model loading, entity creation). Both run on the game's script
// thread and only switch at WAIT, so the job queue needs no locking.
#include "imz.h"

HMODULE g_module = nullptr;

namespace jobs {
namespace {
struct Job {
    std::string label;
    std::function<void()> fn;
};
std::vector<Job> g_queue;
bool g_running = false;
}  // namespace

bool post(const char* label, std::function<void()> fn) {
    if (g_queue.size() >= 4096) {
        util::notify("Too much queued, wait a moment");
        return false;
    }
    g_queue.push_back({label ? label : "job", std::move(fn)});
    return true;
}
bool busy() { return g_running || !g_queue.empty(); }
size_t pending() { return g_queue.size() + (g_running ? 1 : 0); }

void workerMain() {
    static bool started = false;
    if (started) return;
    started = true;
    for (;;) {
        if (!g_queue.empty()) {
            Job job = std::move(g_queue.front());
            g_queue.erase(g_queue.begin());
            g_running = true;
            job.fn();
            g_running = false;
        }
        WAIT(0);
    }
}
}  // namespace jobs

namespace {
void uiMain() {
    static bool started = false;
    if (started) return;
    started = true;
    editor::load();
    editor::buildMenus();
    const uint32_t ver = getGameVersion();
    util::log("v" IMZ_VERSION " ready (game %u)", ver);
    if (ver != kGameBuild) util::notify("made for game build 1.0.2.1: entity creation is off on this build");
    double last = util::now();
    for (;;) {
        const double now = util::now();
        const float dt = float(std::min(0.1, std::max(0.0, now - last)));
        last = now;
        ui::beginFrame();
        editor::tick(now, dt);
        WAIT(0);
    }
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_module = module;
        DisableThreadLibraryCalls(module);
        scriptRegister(module, uiMain);
        scriptRegister(module, jobs::workerMain);
        keyboardHandlerRegister(ui::onKeyboard);
        break;
    case DLL_PROCESS_DETACH:
        ui::mouseHook(false);  // no hook may point into an unloaded plugin
        keyboardHandlerUnregister(ui::onKeyboard);
        scriptUnregister(module);
        break;
    }
    return TRUE;
}
