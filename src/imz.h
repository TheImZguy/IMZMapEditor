// IMZ Map Editor - a map editor for GTA VI (ViceHook plugin, game build 1.0.2.1).
// Shared declarations for every source file.
#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "natives.h"

#define IMZ_VERSION "1.0.1"
constexpr uint32_t kGameBuild = 1794606036u;  // 1.0.2.1

extern HMODULE g_module;

// ---- util.cpp ---------------------------------------------------------------------------------
namespace util {
std::string fmt(const char* f, ...);
void log(const char* f, ...);      // ViceHook.log, prefixed [IMZ]
void notify(const char* f, ...);   // log + on-screen notification
std::string lower(std::string s);
std::string trim(const std::string& s);
std::vector<std::string> split(const std::string& s, char sep);
uint32_t joaat(const char* s);
uint64_t modelKey(const std::string& name);  // the game's 64-bit model key (MurmurHash3_x64_128 low 64, seed 0)
double now();
std::wstring toWide(const std::string& s);
std::string toUtf8(const std::wstring& w);
std::wstring dataDir();                       // <mods>\IMZMapEditor\  (created on first use)
std::wstring mapsDir();                       // <mods>\IMZMapEditor\Maps\  (created)
std::wstring autoloadDir();                   // <mods>\IMZMapEditor\Maps\Autoload\  (created)
std::vector<std::string> readLines(const std::wstring& path);
bool writeFile(const std::wstring& path, const std::string& text);
bool fileExists(const std::wstring& path);
std::vector<std::string> listFiles(const std::wstring& dir, const wchar_t* pattern);  // names only, sorted
bool gameFocused();
}  // namespace util

// ---- spawn.cpp (adapted from Kerosene, MIT) -------------------------------------------------------
namespace vspawn {
bool vehicle(uint64_t key, Vector3 pos, float heading, Vehicle* out, std::string* why);  // waits: worker fiber only
bool ped(uint64_t key, Vector3 pos, float heading, Ped* out, std::string* why);          // waits: worker fiber only
bool object(uint64_t key, Vector3 pos, Entity* out, std::string* why);                   // waits: worker fiber only
}

// ---- jobs (main.cpp): work that has to WAIT runs on the worker fiber ----------------------------------
namespace jobs {
bool post(const char* label, std::function<void()> fn);
bool busy();
size_t pending();
void workerMain();
}

// ---- ui.cpp: input, drawing and the menu -------------------------------------------------------------
namespace ui {
void onKeyboard(DWORD key, WORD repeats, BYTE scan, BOOL ext, BOOL alt, BOOL wasDown, BOOL isUp);
void beginFrame();               // once per frame, before anything reads input
bool keyDown(int vk);
bool keyPressed(int vk);         // went down (or auto-repeated) this frame
bool mouseDown(int button);      // 0 left, 1 right
bool mousePressed(int button);
bool mouseReleased(int button);
// Mouse movement and wheel, read with a low-level mouse hook while the editor is on (the game's own camera doesn't
// turn while a script camera renders, so its rotation can't be followed). Counts since the last frame.
void mouseHook(bool on);    // count mouse input (on while the editor is)
void mouseShutdown();       // plugin unload: remove the hook
bool mouseMoved(float* dx, float* dy);  // pixels; false if the hook isn't running
int mouseWheel();                       // notches, + away from you

// Controller: ViceHook's getPadState when it has one (0.2.x: XInput and, under larp, SDL pads merged), else XInput.
enum PadButton { P_UP, P_DOWN, P_LEFT, P_RIGHT, P_START, P_BACK, P_L3, P_R3, P_LB, P_RB, P_A, P_B, P_X, P_Y, P_COUNT };
bool padConnected();
bool padDown(int b);
bool padPressed(int b);        // went down this frame
bool padRepeat(int b);         // went down, or held (repeats after 0.35 s)
bool padReleased(int b);
void padConsume(int b);        // the menu used it this frame
float padLX(); float padLY(); float padRX(); float padRY();  // -1..1, dead zone removed, up is +
float padLT(); float padRT();  // 0..1
bool usingPad();               // the last input came from the controller
void consume(int vk);            // a key the menu used: features don't see it this frame

float winAspect();
float PX(float px);
float PY(float py);
void rect(float x, float y, float w, float h, uint32_t rgba);
void text(const std::string& s, float x, float topY, float size, uint32_t rgba, int align);  // align 0 left, 1 centre, 2 right
float textWidth(const std::string& s, float size);
constexpr uint32_t kAccent = 0x1EC8B4FF, kAccent2 = 0xFFB020FF, kPanel = 0x0B0F14E0, kText = 0xEEF2F5FF, kDim = 0x9AA6B2FF;

enum class Type : uint8_t { Action, Toggle, Int, Float, List, Link, Info };
struct Row {
    Type type = Type::Action;
    std::string label, desc;
    std::function<void()> fn;  // Action: on select. Toggle/Int/Float/List: after a change. Link: before entering.
    bool* b = nullptr;
    int* i = nullptr;
    float* f = nullptr;
    int imin = 0, imax = 0, istep = 1;
    float fmin = 0, fmax = 0, fstep = 1;
    const char* format = "%d";
    std::vector<std::string> opts;
    int target = -1;
    std::function<std::string()> value;
};
struct Page {
    std::string title;
    std::vector<Row> rows;
    std::function<void(Page&)> rebuild;
    int sel = 0, scroll = 0;
    Page& action(std::string label, std::string desc, std::function<void()> fn);
    Page& toggle(std::string label, bool* v, std::string desc, std::function<void()> onChange = {});
    Page& integer(std::string label, int* v, int mn, int mx, int step, const char* fmt, std::string desc, std::function<void()> onChange = {});
    Page& real(std::string label, float* v, float mn, float mx, float step, const char* fmt, std::string desc, std::function<void()> onChange = {});
    Page& list(std::string label, int* idx, std::vector<std::string> opts, std::string desc, std::function<void()> onChange = {});
    Page& link(std::string label, int target, std::string desc, std::function<void()> before = {});
    Page& info(std::string label, std::string desc, std::function<std::string()> value = {});
    Page& val(std::function<std::string()> v);
};
int create(const std::string& title);
Page& get(int id);
void push(int id);
void pop();
void home();
void refresh();
int current();
bool menuVisible();
void setMenuVisible(bool on);
void textInput(const std::string& prompt, const std::string& initial, std::function<void(const std::string&)> done);
bool textInputActive();
bool padMenuFocus();             // controller: A / B work the menu (after the d-pad), not the world (after the sticks)
void tickMenu();                 // input + drawing of the menu (only while the editor is on)
}  // namespace ui

// ---- game helpers (editor.cpp) ----------------------------------------------------------------------
namespace game {
Ped me();
bool exists(const Entity& e);
Vector3 coords(const Entity& e);
Vector3 vec(float x, float y, float z);
float dist(Vector3 a, Vector3 b);
uint64_t modelOf(const Entity& e);
bool loadModel(uint64_t key, int timeoutMs);  // waits: worker fiber only
bool deleteEntity(Entity& e);
bool worldToScreen(Vector3 w, float* sx, float* sy);
}

// ---- editor.cpp ------------------------------------------------------------------------------------
namespace editor {
void load();          // settings, catalogue, favourites
void buildMenus();
void tick(double now, float dt);
bool active();
}
