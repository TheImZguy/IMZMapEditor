// IMZ Map Editor - input (ViceHook's keyboard handler, mouse buttons), drawing helpers and the menu.
// Menu keys while the editor is on: Up / Down choose, Left / Right change a value, Enter select, Backspace back,
// H hides or shows the menu. Rows scroll; the description of the chosen row shows under the menu.
#include "imz.h"
#include <xinput.h>

namespace ui {
namespace {
volatile bool g_down[256];
volatile int g_presses[256];   // counted by the keyboard handler (includes auto-repeat)
int g_seen[256];               // presses already taken by an earlier frame
bool g_pressedNow[256];
bool g_consumed[256];
bool g_mouse[2], g_mousePrev[2];
// low-level mouse hook (its own thread with a message loop)
volatile LONG g_mdx = 0, g_mdy = 0, g_mwheel = 0, g_mbtn[2] = {0, 0}, g_mclicks[2] = {0, 0};
volatile bool g_hookOn = false;
volatile bool g_hookFocus = false;
volatile LONG g_kbmTick = 0;  // GetTickCount of the last real keyboard or mouse input  // the game is in front (set each frame): only then are moves taken
HANDLE g_hookThread = nullptr;
HHOOK volatile g_hook = nullptr;
DWORD g_hookThreadId = 0;
LONG g_seenClicks[2] = {0, 0};
float g_fdx = 0, g_fdy = 0;
int g_fwheel = 0;
bool g_clickNow[2] = {false, false};

LRESULT CALLBACK mouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && g_hookOn) {  // counts only while the editor is on
        const MSLLHOOKSTRUCT* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
        if (!(m->flags & LLMHF_INJECTED)) {
            InterlockedExchange(&g_kbmTick, LONG(GetTickCount()));
            switch (wp) {
            case WM_MOUSEMOVE: {
                // The hook runs before the cursor moves: the move is the new point minus where the cursor is now.
                // Both in physical pixels (this thread is per-monitor DPI aware; a scaled GetCursorPos against the
                // physical point gave a move that never reached zero, and the camera turned by itself).
                POINT cur;
                if (g_hookFocus && GetPhysicalCursorPos(&cur)) {
                    InterlockedExchangeAdd(&g_mdx, m->pt.x - cur.x);
                    InterlockedExchangeAdd(&g_mdy, m->pt.y - cur.y);
                    return 1;  // the cursor stays put (no edge stops the turn) and the game doesn't see the move
                }
                break;
            }
            case WM_MOUSEWHEEL: InterlockedExchangeAdd(&g_mwheel, short(HIWORD(m->mouseData)) / WHEEL_DELTA); break;
            case WM_LBUTTONDOWN: InterlockedExchange(&g_mbtn[0], 1); InterlockedIncrement(&g_mclicks[0]); break;
            case WM_LBUTTONUP: InterlockedExchange(&g_mbtn[0], 0); break;
            case WM_RBUTTONDOWN: InterlockedExchange(&g_mbtn[1], 1); InterlockedIncrement(&g_mclicks[1]); break;
            case WM_RBUTTONUP: InterlockedExchange(&g_mbtn[1], 0); break;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}
// One hook for the plugin's life, made the first time the editor opens; the editor turns counting on and off.
// The module handle given is the game's exe, never this plugin's: ViceHook maps plugins itself, so Windows doesn't
// know this one as loaded, and given its handle it loads IMZMapEditor.asi a second time for the hook (a second copy
// of the editor, whose code it then unmaps while that copy's scripts still run: the 1.0.0 crash). A low-level hook's
// procedure runs in this thread, so the module is only a formality.
DWORD WINAPI hookThread(LPVOID) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // make the message queue before anyone posts WM_QUIT
    typedef HANDLE(WINAPI * SetCtxFn)(HANDLE);
    if (auto set = reinterpret_cast<SetCtxFn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext")))
        set(reinterpret_cast<HANDLE>(-4));  // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    HHOOK h = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, GetModuleHandleW(nullptr), 0);
    if (!h) { util::log("mouse hook failed (%lu): mouse look off", GetLastError()); return 0; }
    util::log("mouse hook on");
    g_hook = h;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {}
    if (HHOOK left = static_cast<HHOOK>(InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&g_hook), nullptr)))
        UnhookWindowsHookEx(left);
    return 0;
}
float g_winW = 1920.f, g_winH = 1080.f;

std::vector<Page> g_pages;
std::vector<int> g_stack;
bool g_visible = true;

struct TextInput {
    bool active = false;
    std::string prompt, value;
    std::function<void(const std::string&)> done;
} g_text;

// ---- controller ----
struct RawPad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
typedef BOOL(WINAPI* GetPadStateFn)(RawPad*);
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
const WORD kPadBits[P_COUNT] = {0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020, 0x0040, 0x0080, 0x0100, 0x0200,
                                0x1000, 0x2000, 0x4000, 0x8000};
bool g_padOk = false, g_usingPad = false;
bool g_pDown[P_COUNT], g_pPrev[P_COUNT], g_pConsumed[P_COUNT], g_pRepeat[P_COUNT];
double g_pNextRepeat[P_COUNT];
float g_lx, g_ly, g_rx, g_ry, g_lt, g_rt;
bool readPad(RawPad* out) {
    static GetPadStateFn hook = nullptr;
    static XInputGetStateFn xinput = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (HMODULE vh = GetModuleHandleW(L"ViceHook.dll")) hook = reinterpret_cast<GetPadStateFn>(GetProcAddress(vh, "getPadState"));
        HMODULE m = GetModuleHandleW(L"xinput1_4.dll");
        if (!m) m = LoadLibraryW(L"xinput1_4.dll");
        if (m) xinput = reinterpret_cast<XInputGetStateFn>(GetProcAddress(m, "XInputGetState"));
        util::log("controller: %s%s", hook ? "ViceHook getPadState" : "", !hook && xinput ? "XInput" : (!hook ? "none found" : ""));
    }
    *out = RawPad{};
    if (hook && hook(out)) return true;
    if (!xinput) return false;
    bool any = false;
    for (DWORD i = 0; i < 4; ++i) {
        XINPUT_STATE s{};
        if (xinput(i, &s) != ERROR_SUCCESS) continue;
        any = true;
        const XINPUT_GAMEPAD& g = s.Gamepad;
        out->buttons |= g.wButtons;
        out->lt = std::max(out->lt, g.bLeftTrigger);
        out->rt = std::max(out->rt, g.bRightTrigger);
        if (std::abs(int(g.sThumbLX)) + std::abs(int(g.sThumbLY)) > std::abs(int(out->lx)) + std::abs(int(out->ly))) out->lx = g.sThumbLX, out->ly = g.sThumbLY;
        if (std::abs(int(g.sThumbRX)) + std::abs(int(g.sThumbRY)) > std::abs(int(out->rx)) + std::abs(int(out->ry))) out->rx = g.sThumbRX, out->ry = g.sThumbRY;
    }
    return any;
}
float stick(SHORT v) {
    const float f = std::max(-1.f, float(v) / 32767.f);
    const float dz = 0.20f;
    if (std::fabs(f) < dz) return 0.f;
    return (f > 0 ? f - dz : f + dz) / (1.f - dz);
}
void pollPad(bool focus) {
    RawPad p;
    g_padOk = readPad(&p);
    // larp plays keyboard and mouse to the game as a virtual pad (WASD the left stick, the mouse the right stick), and
    // the pad state can include it: while the keyboard or mouse was used in the last second, the pad is ignored, or
    // the camera turns twice (the mouse, then its late echo on the right stick) and goes round in circles.
    bool kbmActive = DWORD(GetTickCount() - DWORD(g_kbmTick)) < 1000;
    for (int k = 0; k < 256 && !kbmActive; ++k) if (g_down[k]) kbmActive = true;  // a key held down
    if (!focus || !g_padOk || kbmActive) p = RawPad{};
    const double t = util::now();
    bool any = false;
    for (int b = 0; b < P_COUNT; ++b) {
        g_pPrev[b] = g_pDown[b];
        g_pDown[b] = (p.buttons & kPadBits[b]) != 0;
        g_pConsumed[b] = false;
        g_pRepeat[b] = false;
        if (g_pDown[b] && !g_pPrev[b]) { g_pRepeat[b] = true; g_pNextRepeat[b] = t + 0.35; any = true; }
        else if (g_pDown[b] && t >= g_pNextRepeat[b]) { g_pRepeat[b] = true; g_pNextRepeat[b] = t + 0.08; }
    }
    g_lx = stick(p.lx); g_ly = stick(p.ly); g_rx = stick(p.rx); g_ry = stick(p.ry);
    g_lt = p.lt > 30 ? float(p.lt - 30) / 225.f : 0.f;
    g_rt = p.rt > 30 ? float(p.rt - 30) / 225.f : 0.f;
    if (any || g_lx != 0.f || g_ly != 0.f || g_rx != 0.f || g_ry != 0.f || g_lt > 0.f || g_rt > 0.f) g_usingPad = true;
}

constexpr float kX = 0.018f, kY = 0.10f, kW = 0.25f, kRowH = 0.030f, kTS = 0.0165f;
constexpr int kRows = 15;
}  // namespace

void onKeyboard(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL, BOOL isUp) {
    if (key >= 256) return;
    if (key >= VK_GAMEPAD_A && key <= VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT) return;  // pad buttons: read by pollPad
    InterlockedExchange(&g_kbmTick, LONG(GetTickCount()));
    if (!isUp) g_usingPad = false;
    g_down[key] = !isUp;
    if (!isUp) g_presses[key] = g_presses[key] + 1;
}

void beginFrame() {
    for (int k = 0; k < 256; ++k) {
        const int p = g_presses[k];
        g_pressedNow[k] = p != g_seen[k];
        g_seen[k] = p;
        g_consumed[k] = false;
    }
    const bool focus = util::gameFocused();
    g_hookFocus = focus;
    pollPad(focus);
    const LONG dx = InterlockedExchange(&g_mdx, 0), dy = InterlockedExchange(&g_mdy, 0), wh = InterlockedExchange(&g_mwheel, 0);
    g_fdx = focus ? float(dx) : 0.f;
    g_fdy = focus ? float(dy) : 0.f;
    g_fwheel = focus ? int(wh) : 0;
    for (int b = 0; b < 2; ++b) {
        g_mousePrev[b] = g_mouse[b];
        const bool hookDown = g_hookOn && g_mbtn[b] != 0;
        g_mouse[b] = focus && (hookDown || (GetAsyncKeyState(b == 0 ? VK_LBUTTON : VK_RBUTTON) & 0x8000) != 0);
        const LONG c = g_mclicks[b];
        g_clickNow[b] = focus && c != g_seenClicks[b];  // a click too quick to be seen down in any frame still counts
        g_seenClicks[b] = c;
    }
    HWND fg = GetForegroundWindow();
    RECT rc;
    if (focus && fg && GetClientRect(fg, &rc)) {
        const float w = float(rc.right - rc.left), h = float(rc.bottom - rc.top);
        if (w > 64.f && h > 64.f) { g_winW = w; g_winH = h; }
    }
}
bool keyDown(int vk) { return vk > 0 && vk < 256 && g_down[vk] && !g_text.active; }
bool keyPressed(int vk) { return vk > 0 && vk < 256 && g_pressedNow[vk] && !g_consumed[vk] && !g_text.active; }
void consume(int vk) { if (vk > 0 && vk < 256) g_consumed[vk] = true; }
bool mouseDown(int b) { return g_mouse[b & 1]; }
bool mousePressed(int b) { return (g_mouse[b & 1] && !g_mousePrev[b & 1]) || g_clickNow[b & 1]; }
void mouseHook(bool on) {
    InterlockedExchange(&g_mdx, 0);
    InterlockedExchange(&g_mdy, 0);
    InterlockedExchange(&g_mwheel, 0);
    InterlockedExchange(&g_mbtn[0], 0);
    InterlockedExchange(&g_mbtn[1], 0);
    g_hookOn = on;
    if (on && !g_hookThread) g_hookThread = CreateThread(nullptr, 0, hookThread, nullptr, 0, &g_hookThreadId);
}
void mouseShutdown() {
    g_hookOn = false;
    // unhook from here too, so no hook points into this plugin even if its thread never runs again
    if (HHOOK h = static_cast<HHOOK>(InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&g_hook), nullptr)))
        UnhookWindowsHookEx(h);
    if (g_hookThread) {
        PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);
        WaitForSingleObject(g_hookThread, 250);  // let it leave this plugin's code before the plugin goes
        CloseHandle(g_hookThread);
        g_hookThread = nullptr;
    }
}
bool mouseMoved(float* dx, float* dy) {
    *dx = g_fdx;
    *dy = g_fdy;
    return g_hookOn && g_hook != nullptr;
}
int mouseWheel() { return g_fwheel; }
bool padConnected() { return g_padOk; }
bool padDown(int b) { return b >= 0 && b < P_COUNT && g_pDown[b] && !g_text.active; }
bool padPressed(int b) { return b >= 0 && b < P_COUNT && g_pDown[b] && !g_pPrev[b] && !g_pConsumed[b] && !g_text.active; }
bool padRepeat(int b) { return b >= 0 && b < P_COUNT && g_pRepeat[b] && !g_pConsumed[b] && !g_text.active; }
bool padReleased(int b) { return b >= 0 && b < P_COUNT && !g_pDown[b] && g_pPrev[b]; }
void padConsume(int b) { if (b >= 0 && b < P_COUNT) g_pConsumed[b] = true; }
float padLX() { return g_text.active ? 0.f : g_lx; }
float padLY() { return g_text.active ? 0.f : g_ly; }
float padRX() { return g_text.active ? 0.f : g_rx; }
float padRY() { return g_text.active ? 0.f : g_ry; }
float padLT() { return g_text.active ? 0.f : g_lt; }
float padRT() { return g_text.active ? 0.f : g_rt; }
bool usingPad() { return g_usingPad; }
bool mouseReleased(int b) { return !g_mouse[b & 1] && g_mousePrev[b & 1]; }

float winAspect() { return g_winW / g_winH; }
float PX(float px) { return px / g_winW; }
float PY(float py) { return py / g_winH; }
void rect(float x, float y, float w, float h, uint32_t c) {
    if ((c & 0xFF) == 0) return;
    drawRect(x, y, std::max(w, PX(1)), std::max(h, PY(1)), c);
}
void text(const std::string& s, float x, float topY, float size, uint32_t c, int align) {
    if (s.empty() || (c & 0xFF) == 0) return;
    drawText(s.c_str(), x, topY, size, c, align);
}
float textWidth(const std::string& s, float size) {
    size_t n = 0;
    for (unsigned char ch : s)
        if ((ch & 0xC0) != 0x80) ++n;
    return float(n) * size * 0.52f / winAspect();
}

// ---- pages -------------------------------------------------------------------------------------------
Page& Page::action(std::string label, std::string desc, std::function<void()> fn) {
    Row r; r.type = Type::Action; r.label = std::move(label); r.desc = std::move(desc); r.fn = std::move(fn);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::toggle(std::string label, bool* v, std::string desc, std::function<void()> onChange) {
    Row r; r.type = Type::Toggle; r.label = std::move(label); r.desc = std::move(desc); r.b = v; r.fn = std::move(onChange);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::integer(std::string label, int* v, int mn, int mx, int step, const char* f, std::string desc, std::function<void()> onChange) {
    Row r; r.type = Type::Int; r.label = std::move(label); r.desc = std::move(desc); r.i = v; r.imin = mn; r.imax = mx; r.istep = step;
    r.format = f; r.fn = std::move(onChange);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::real(std::string label, float* v, float mn, float mx, float step, const char* f, std::string desc, std::function<void()> onChange) {
    Row r; r.type = Type::Float; r.label = std::move(label); r.desc = std::move(desc); r.f = v; r.fmin = mn; r.fmax = mx; r.fstep = step;
    r.format = f; r.fn = std::move(onChange);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::list(std::string label, int* idx, std::vector<std::string> opts, std::string desc, std::function<void()> onChange) {
    Row r; r.type = Type::List; r.label = std::move(label); r.desc = std::move(desc); r.i = idx; r.opts = std::move(opts); r.fn = std::move(onChange);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::link(std::string label, int target, std::string desc, std::function<void()> before) {
    Row r; r.type = Type::Link; r.label = std::move(label); r.desc = std::move(desc); r.target = target; r.fn = std::move(before);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::info(std::string label, std::string desc, std::function<std::string()> value) {
    Row r; r.type = Type::Info; r.label = std::move(label); r.desc = std::move(desc); r.value = std::move(value);
    rows.push_back(std::move(r));
    return *this;
}
Page& Page::val(std::function<std::string()> v) {
    if (!rows.empty()) rows.back().value = std::move(v);
    return *this;
}

int create(const std::string& title) {
    g_pages.emplace_back();
    g_pages.back().title = title;
    return int(g_pages.size()) - 1;
}
Page& get(int id) { return g_pages[size_t(id)]; }
int current() { return g_stack.empty() ? 0 : g_stack.back(); }
void refresh() {
    Page& p = get(current());
    if (p.rebuild) {
        p.rows.clear();
        p.rebuild(p);
    }
    if (p.sel >= int(p.rows.size())) p.sel = std::max(0, int(p.rows.size()) - 1);
}
void push(int id) {
    if (id < 0 || id >= int(g_pages.size())) return;
    g_stack.push_back(id);
    Page& p = get(id);
    p.sel = 0;
    p.scroll = 0;
    refresh();
}
void pop() {
    if (g_stack.size() > 1) g_stack.pop_back();
    refresh();
}
void home() {
    g_stack.assign(1, 0);
    refresh();
}
bool menuVisible() { return g_visible; }
void setMenuVisible(bool on) { g_visible = on; }

void textInput(const std::string& prompt, const std::string& initial, std::function<void(const std::string&)> done) {
    g_text.active = true;
    g_text.prompt = prompt;
    g_text.value = initial;
    g_text.done = std::move(done);
}
bool textInputActive() { return g_text.active; }

namespace {
char charFor(int vk, bool shift) {
    if (vk >= 'A' && vk <= 'Z') return char(shift ? vk : vk + 32);
    if (vk >= '0' && vk <= '9') {
        if (!shift) return char(vk);
        return ")!@#$%^&*("[vk - '0'];
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return char('0' + vk - VK_NUMPAD0);
    switch (vk) {
    case VK_SPACE: return ' ';
    case VK_OEM_MINUS: return shift ? '_' : '-';
    case VK_SUBTRACT: return '-';
    case VK_OEM_PERIOD: case VK_DECIMAL: return '.';
    case VK_OEM_COMMA: return ',';
    case VK_OEM_PLUS: return shift ? '+' : '=';
    case VK_OEM_5: return shift ? '|' : '\\';
    case VK_OEM_2: return '/';
    }
    return 0;
}
void textInputFrame() {
    const bool shift = g_down[VK_SHIFT] || g_down[VK_LSHIFT] || g_down[VK_RSHIFT];
    for (int vk = 1; vk < 256; ++vk) {
        if (!g_pressedNow[vk]) continue;
        if (vk == VK_RETURN) {
            g_text.active = false;
            auto cb = std::move(g_text.done);
            std::string v = util::trim(g_text.value);
            if (cb) cb(v);
            return;
        }
        if (vk == VK_ESCAPE) { g_text.active = false; return; }
        if (vk == VK_BACK) {
            if (!g_text.value.empty()) g_text.value.pop_back();
            continue;
        }
        char c = charFor(vk, shift);
        if (c && g_text.value.size() < 64) g_text.value += c;
    }
    // draw: a box in the middle of the screen
    const float w = 0.40f, h = 0.085f, x = 0.5f - w * 0.5f, y = 0.40f;
    rect(x, y, w, h, 0x0B0F14F0);
    rect(x, y, w, PY(3), kAccent);
    text(g_text.prompt, x + PX(14), y + PY(12), 0.016f, kDim, 0);
    const bool blink = (GetTickCount() / 500) % 2 == 0;
    text(g_text.value + (blink ? "_" : " "), x + PX(14), y + PY(40), 0.020f, kText, 0);
    text("Enter: OK   Esc: cancel", x + w - PX(14), y + PY(12), 0.013f, kDim, 2);
}

std::string valueText(const Row& r) {
    switch (r.type) {
    case Type::Toggle: return *r.b ? "ON" : "OFF";
    case Type::Int: return util::fmt(r.format, *r.i);
    case Type::Float: return util::fmt(r.format, *r.f);
    case Type::List: return r.opts.empty() ? "" : "< " + r.opts[size_t(std::max(0, std::min(*r.i, int(r.opts.size()) - 1)))] + " >";
    case Type::Link: return r.value ? r.value() + "  >" : ">";
    default: return r.value ? r.value() : "";
    }
}

void adjust(Row& r, int dir) {
    switch (r.type) {
    case Type::Toggle: *r.b = !*r.b; break;
    case Type::Int: {
        int v = *r.i + dir * r.istep;
        if (v > r.imax) v = r.imin;
        if (v < r.imin) v = r.imax;
        *r.i = v;
        break;
    }
    case Type::Float: {
        float v = *r.f + float(dir) * r.fstep;
        if (v > r.fmax + 1e-4f) v = r.fmin;
        if (v < r.fmin - 1e-4f) v = r.fmax;
        *r.f = v;
        break;
    }
    case Type::List: {
        const int n = int(r.opts.size());
        if (n) *r.i = ((*r.i + dir) % n + n) % n;
        break;
    }
    default: return;
    }
    if (r.fn) r.fn();
}
}  // namespace

void tickMenu() {
    if (g_text.active) {
        textInputFrame();
        return;
    }
    if (g_stack.empty()) home();
    if (keyPressed('H')) { g_visible = !g_visible; consume('H'); }
    if (padPressed(P_BACK)) { g_visible = !g_visible; padConsume(P_BACK); }
    if (!g_visible) return;

    Page& p = get(current());
    const int n = int(p.rows.size());
    if (n) {
        if (keyPressed(VK_UP) || padRepeat(P_UP)) { p.sel = (p.sel - 1 + n) % n; consume(VK_UP); padConsume(P_UP); }
        if (keyPressed(VK_DOWN) || padRepeat(P_DOWN)) { p.sel = (p.sel + 1) % n; consume(VK_DOWN); padConsume(P_DOWN); }
        Row& r = p.rows[size_t(p.sel)];
        if (keyPressed(VK_LEFT) || padRepeat(P_LEFT)) { adjust(r, -1); consume(VK_LEFT); padConsume(P_LEFT); }
        if (keyPressed(VK_RIGHT) || padRepeat(P_RIGHT)) { adjust(r, 1); consume(VK_RIGHT); padConsume(P_RIGHT); }
        if (keyPressed(VK_RETURN) || padPressed(P_A)) {
            consume(VK_RETURN);
            padConsume(P_A);
            Row copy = r;  // the callback may rebuild the page
            if (copy.type == Type::Action && copy.fn) copy.fn();
            else if (copy.type == Type::Link) {
                if (copy.fn) copy.fn();
                push(copy.target);
            } else if (copy.type == Type::Toggle || copy.type == Type::List) adjust(r, 1);
        }
    }
    if (keyPressed(VK_BACK)) { consume(VK_BACK); pop(); }
    if (padPressed(P_B)) {  // pad: back, and at the top hide the menu
        padConsume(P_B);
        if (g_stack.size() > 1) pop();
        else g_visible = false;
    }

    // draw
    Page& q = get(current());
    const int count = int(q.rows.size());
    if (q.sel < q.scroll) q.scroll = q.sel;
    if (q.sel >= q.scroll + kRows) q.scroll = q.sel - kRows + 1;
    const int shown = std::min(kRows, count);
    float y = kY;
    rect(kX, y, kW, 0.052f, 0x081014F0);
    rect(kX, y, kW, PY(3), kAccent);
    text("IMZ MAP EDITOR", kX + PX(14), y + PY(10), 0.020f, kAccent, 0);
    text(q.title, kX + PX(14), y + PY(36), 0.0145f, kText, 0);
    text(util::fmt("%d / %d", count ? q.sel + 1 : 0, count), kX + kW - PX(12), y + PY(36), 0.0135f, kDim, 2);
    y += 0.052f;
    for (int i = 0; i < shown; ++i) {
        const int idx = q.scroll + i;
        const Row& r = q.rows[size_t(idx)];
        const bool on = idx == q.sel;
        rect(kX, y, kW, kRowH, on ? 0x1EC8B4E6 : kPanel);
        const uint32_t tc = on ? 0x061014FF : (r.type == Type::Info ? kDim : kText);
        std::string v = valueText(r);
        float maxLabel = kW - PX(28) - (v.empty() ? 0.f : textWidth(v, kTS) + PX(10));
        std::string label = r.label;
        while (label.size() > 4 && textWidth(label, kTS) > maxLabel) label = label.substr(0, label.size() - 4) + "..";
        text(label, kX + PX(12), y + kRowH * 0.5f - kTS * 0.62f, kTS, tc, 0);
        if (!v.empty()) text(v, kX + kW - PX(12), y + kRowH * 0.5f - kTS * 0.62f, kTS, on ? tc : (r.type == Type::Toggle && *r.b ? kAccent : kDim), 2);
        y += kRowH;
    }
    if (count > kRows) {  // scroll bar
        const float total = kRowH * float(kRows);
        const float bh = total * float(kRows) / float(count);
        const float by = kY + 0.052f + total * float(q.scroll) / float(count);
        rect(kX + kW - PX(3), by, PX(3), bh, kAccent2);
    }
    if (count == 0) {
        rect(kX, y, kW, kRowH, kPanel);
        text("(empty)", kX + PX(12), y + kRowH * 0.5f - kTS * 0.62f, kTS, kDim, 0);
        y += kRowH;
    }
    // description
    if (count) {
        const std::string& d = q.rows[size_t(q.sel)].desc;
        if (!d.empty()) {
            // wrap to the panel width
            std::vector<std::string> lines;
            std::string cur;
            const float size = 0.0135f;
            for (const std::string& w : util::split(d, ' ')) {
                std::string t = cur.empty() ? w : cur + " " + w;
                if (textWidth(t, size) > kW - PX(24) && !cur.empty()) { lines.push_back(cur); cur = w; }
                else cur = t;
            }
            if (!cur.empty()) lines.push_back(cur);
            const float lh = size * 1.35f;
            const float h = lh * float(lines.size()) + PY(16);
            rect(kX, y + PY(4), kW, h, 0x081014E6);
            rect(kX, y + PY(4), PX(3), h, kAccent);
            float ly = y + PY(12);
            for (const std::string& l : lines) { text(l, kX + PX(12), ly, size, kText, 0); ly += lh; }
        }
    }
}

}  // namespace ui
