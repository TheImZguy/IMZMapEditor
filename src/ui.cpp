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
// Mouse by Raw Input, in its own thread with a message-only window. The mouse's own counts, so no cursor position is
// involved: reading moves as "where the cursor goes minus where it is" (a low-level hook) gave a constant false move
// under larp, which keeps putting the cursor back, and display scaling (1.0.0: the camera went round in circles).
// While the editor is on, this window takes the process's raw mouse (only one window can have it), so the game gets
// none; when it's off, whatever had it before gets it back.
volatile LONG g_mdx = 0, g_mdy = 0, g_mwheel = 0, g_mbtn[2] = {0, 0}, g_mclicks[2] = {0, 0};
volatile bool g_hookOn = false;     // the editor wants the mouse
volatile bool g_rawOn = false;      // raw mouse registered to our window
volatile bool g_hookFocus = false;  // the game is in front (set each frame): only then are moves taken
volatile LONG g_kbmTick = 0;        // GetTickCount of the last real keyboard or mouse input
HANDLE g_hookThread = nullptr;
DWORD g_hookThreadId = 0;
HWND g_rawWnd = nullptr;
RAWINPUTDEVICE g_prevMouse{};
bool g_prevValid = false;
LONG g_absX = -1, g_absY = -1;
LONG g_seenClicks[2] = {0, 0};
float g_fdx = 0, g_fdy = 0;
int g_fwheel = 0;
bool g_clickNow[2] = {false, false};
constexpr UINT kMsgRawOn = WM_APP + 1, kMsgRawOff = WM_APP + 2;

void rawMouse(const RAWMOUSE& m) {
    if (!g_hookOn || !g_hookFocus) return;
    InterlockedExchange(&g_kbmTick, LONG(GetTickCount()));
    if (m.usFlags & MOUSE_MOVE_ABSOLUTE) {  // tablets, remote desktop: 0..65535 over the screen
        const bool virt = (m.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        const int w = GetSystemMetrics(virt ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), h = GetSystemMetrics(virt ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
        if (g_absX >= 0) {
            InterlockedExchangeAdd(&g_mdx, LONG((m.lLastX - g_absX) * LONGLONG(w) / 65535));
            InterlockedExchangeAdd(&g_mdy, LONG((m.lLastY - g_absY) * LONGLONG(h) / 65535));
        }
        g_absX = m.lLastX;
        g_absY = m.lLastY;
    } else {
        InterlockedExchangeAdd(&g_mdx, m.lLastX);
        InterlockedExchangeAdd(&g_mdy, m.lLastY);
    }
    const USHORT f = m.usButtonFlags;
    if (f & RI_MOUSE_LEFT_BUTTON_DOWN) { InterlockedExchange(&g_mbtn[0], 1); InterlockedIncrement(&g_mclicks[0]); }
    if (f & RI_MOUSE_LEFT_BUTTON_UP) InterlockedExchange(&g_mbtn[0], 0);
    if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) { InterlockedExchange(&g_mbtn[1], 1); InterlockedIncrement(&g_mclicks[1]); }
    if (f & RI_MOUSE_RIGHT_BUTTON_UP) InterlockedExchange(&g_mbtn[1], 0);
    if (f & RI_MOUSE_WHEEL) InterlockedExchangeAdd(&g_mwheel, short(m.usButtonData) / WHEEL_DELTA);
}
LRESULT CALLBACK rawWndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        alignas(8) BYTE buf[256];
        UINT size = sizeof(buf);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) != UINT(-1)) {
            const RAWINPUT* ri = reinterpret_cast<const RAWINPUT*>(buf);
            if (ri->header.dwType == RIM_TYPEMOUSE) rawMouse(ri->data.mouse);
        }
    }
    return DefWindowProcW(w, msg, wp, lp);
}
void rawRegister() {
    if (g_rawOn || !g_rawWnd) return;
    // remember who had the raw mouse, to give it back
    g_prevValid = false;
    UINT n = 0;
    GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));
    if (n > 0) {
        std::vector<RAWINPUTDEVICE> devs(n);
        if (GetRegisteredRawInputDevices(devs.data(), &n, sizeof(RAWINPUTDEVICE)) != UINT(-1))
            for (UINT i = 0; i < n; ++i)
                if (devs[i].usUsagePage == 1 && devs[i].usUsage == 2) { g_prevMouse = devs[i]; g_prevValid = true; }
    }
    RAWINPUTDEVICE d{1, 2, RIDEV_INPUTSINK, g_rawWnd};
    g_absX = g_absY = -1;
    if (RegisterRawInputDevices(&d, 1, sizeof(d))) {
        g_rawOn = true;
        static bool s_logged = false;
        if (!s_logged) {
            s_logged = true;
            if (g_prevValid) util::log("mouse: raw input on (the game had it: window %p, flags 0x%X; given back on leaving)", g_prevMouse.hwndTarget, g_prevMouse.dwFlags);
            else util::log("mouse: raw input on");
        }
    } else util::log("mouse: raw input failed (%lu): mouse look off", GetLastError());
}
void rawUnregister() {
    if (!g_rawOn) return;
    g_rawOn = false;
    if (g_prevValid) {
        if (!RegisterRawInputDevices(&g_prevMouse, 1, sizeof(g_prevMouse))) util::log("mouse: giving the raw mouse back failed (%lu)", GetLastError());
    } else {
        RAWINPUTDEVICE d{1, 2, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&d, 1, sizeof(d));
    }
}
DWORD WINAPI hookThread(LPVOID) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // make the message queue before anyone posts to it
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = rawWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"IMZMapEditorRawMouse";
    RegisterClassExW(&wc);
    g_rawWnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!g_rawWnd) util::log("mouse: no input window (%lu): mouse look off", GetLastError());
    if (g_hookOn) rawRegister();
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!msg.hwnd && msg.message == kMsgRawOn) rawRegister();
        else if (!msg.hwnd && msg.message == kMsgRawOff) rawUnregister();
        else DispatchMessageW(&msg);
    }
    rawUnregister();
    if (g_rawWnd) DestroyWindow(g_rawWnd);
    g_rawWnd = nullptr;
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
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

// Controller focus: after the d-pad, A and B work the menu; after the sticks or triggers (flying, looking), they work
// the world, with the menu still shown (its highlight dims). Keyboard and mouse don't use this.
bool g_padMenu = true;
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
    else if (g_hookThread) PostThreadMessageW(g_hookThreadId, on ? kMsgRawOn : kMsgRawOff, 0, 0);
}
void mouseShutdown() {
    g_hookOn = false;
    if (g_hookThread) {
        PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);  // the thread gives the raw mouse back and closes its window
        WaitForSingleObject(g_hookThread, 500);
        CloseHandle(g_hookThread);
        g_hookThread = nullptr;
    }
}
bool mouseMoved(float* dx, float* dy) {
    *dx = g_fdx;
    *dy = g_fdy;
    return g_hookOn && g_rawOn;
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
bool padMenuFocus() { return g_padMenu; }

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

// Enter on a number row: type the value. "+2" / "+-2" adds to it instead.
void typeNumber(const Row& r) {
    const bool isInt = r.type == Type::Int;
    const std::string now = isInt ? util::fmt("%d", *r.i) : util::fmt("%.3f", *r.f);
    float* f = r.f;
    int* i = r.i;
    const float fmin = r.fmin, fmax = r.fmax;
    const int imin = r.imin, imax = r.imax;
    auto fn = r.fn;
    textInput(r.label + " (now " + now + "): type a number, or +n to add", "", [=](const std::string& s) {
        if (s.empty()) return;
        const bool rel = s[0] == '+';
        const char* b = s.c_str() + (rel ? 1 : 0);
        char* e = nullptr;
        const double v = strtod(b, &e);
        if (e == b || !std::isfinite(v)) return util::notify("not a number: %s", s.c_str());
        if (isInt) *i = std::max(imin, std::min(imax, int(std::lround(rel ? *i + v : v))));
        else *f = std::max(fmin, std::min(fmax, float(rel ? *f + v : v)));
        if (fn) fn();
    });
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
    if (padPressed(P_BACK)) { g_visible = !g_visible; padConsume(P_BACK); if (g_visible) g_padMenu = true; }
    if (padPressed(P_UP) || padPressed(P_DOWN) || padPressed(P_LEFT) || padPressed(P_RIGHT)) g_padMenu = true;
    if (std::fabs(padLX()) > 0.35f || std::fabs(padLY()) > 0.35f || std::fabs(padRX()) > 0.35f || std::fabs(padRY()) > 0.35f ||
        padLT() > 0.3f || padRT() > 0.3f)
        g_padMenu = false;
    if (!g_visible) return;

    Page& p = get(current());
    const int n = int(p.rows.size());
    if (n) {
        if (keyPressed(VK_UP) || padRepeat(P_UP)) { p.sel = (p.sel - 1 + n) % n; consume(VK_UP); padConsume(P_UP); }
        if (keyPressed(VK_DOWN) || padRepeat(P_DOWN)) { p.sel = (p.sel + 1) % n; consume(VK_DOWN); padConsume(P_DOWN); }
        Row& r = p.rows[size_t(p.sel)];
        if (keyPressed(VK_LEFT) || padRepeat(P_LEFT)) { adjust(r, -1); consume(VK_LEFT); padConsume(P_LEFT); }
        if (keyPressed(VK_RIGHT) || padRepeat(P_RIGHT)) { adjust(r, 1); consume(VK_RIGHT); padConsume(P_RIGHT); }
        const bool enter = keyPressed(VK_RETURN), padA = g_padMenu && padPressed(P_A);
        if (enter || padA) {
            consume(VK_RETURN);
            padConsume(P_A);
            Row copy = r;  // the callback may rebuild the page
            if (enter && (copy.type == Type::Float || copy.type == Type::Int)) typeNumber(copy);
            else if (copy.type == Type::Action && copy.fn) copy.fn();
            else if (copy.type == Type::Link) {
                if (copy.fn) copy.fn();
                push(copy.target);
            } else if (copy.type == Type::Toggle || copy.type == Type::List) adjust(r, 1);
        }
    }
    if (keyPressed(VK_BACK)) { consume(VK_BACK); pop(); }
    if (g_padMenu && padPressed(P_B)) {  // pad: back, and at the top hide the menu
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
        const bool dimSel = on && g_usingPad && !g_padMenu;  // the pad is on the world: the menu doesn't take A
        rect(kX, y, kW, kRowH, dimSel ? 0x1EC8B44C : on ? 0x1EC8B4E6 : kPanel);
        const uint32_t tc = on && !dimSel ? 0x061014FF : (r.type == Type::Info ? kDim : kText);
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
        const Row& sr = q.rows[size_t(q.sel)];
        std::string d = sr.desc;
        if (g_usingPad && !g_padMenu) d = "A and B work the world now. D-pad: back to the menu.";
        else if (!g_usingPad && (sr.type == Type::Float || sr.type == Type::Int)) d += (d.empty() ? "" : " ") + std::string("Enter: type a value.");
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
