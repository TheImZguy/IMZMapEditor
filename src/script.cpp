// IMZ Map Editor - Lua scripts on what you placed: one Lua state for each scripted thing (or structure), so one script's
// mistake or greed is its own. This file is the language side: what a script may call, and what it may not.
//
// Scripts are passed around with maps, so they're treated as somebody else's: no files, no network, no other programs, no
// loading of more code, a limit on memory (kMemory) and on work a call (kBudget). One that goes over, or has an error, is
// stopped with a message that says where.
//
// How the game is called follows Kerosene (MIT): a prop pushed by position and velocity each frame, lights, effects,
// explosions and the launch were checked in game there. Carrying you on a moving prop wasn't.
#include "imz.h"

#include "../lua/lua.h"
#include "../lua/lauxlib.h"
#include "../lua/lualib.h"

namespace {
constexpr long long kBudget = 2000000;       // steps of Lua a script may take in one frame (around 10 ms)
constexpr double kSlow = 0.25;               // ... and seconds, for the few things that take long in one step
constexpr size_t kAllMemory = 256u << 20;    // what all of them together may hold
constexpr size_t kMemory = 8u << 20;         // what one script may hold
constexpr float kFar = 30000.f;
long long g_left = 0;
double g_until = 0;
size_t g_memory = 0;
long long g_unseen = 0;  // work since the clock was looked at
double g_boomAt = 0;

int overHook(lua_State* L) {  // with the line that was running: the innermost one in Lua
    lua_Debug at;
    for (int level = 0; lua_getstack(L, level, &at); ++level)
        if (lua_getinfo(L, "Sl", &at) && at.currentline > 0) {
            lua_pushfstring(L, "%s:%d: it ran too long in one go (is there a loop that never ends?)", at.short_src, at.currentline);
            return lua_error(L);
        }
    return luaL_error(L, "it ran too long in one go (is there a loop that never ends?)");
}
void hook(lua_State* L, lua_Debug*) {
    if (g_left < 0 || (g_left -= 200) < 0 || util::now() > g_until) {
        g_left = -1;
        lua_sethook(L, hook, LUA_MASKCOUNT, 1);  // from now on every step fails: a pcall around the loop doesn't save it
        overHook(L);
    }
}
}  // namespace
void imz_tick(lua_State* L, size_t cost) {  // called from Lua's own long loops (lua/lstrlib.c, lua/ltablib.c)
    g_left -= cost > size_t(kBudget) ? kBudget + 1 : (long long)cost;
    if ((g_unseen += (long long)std::min<size_t>(cost, 1u << 20)) > 200) {
        g_unseen = 0;
        if (util::now() > g_until) g_left = -1;
    }
    if (g_left < 0) overHook(L);
}

namespace script {
namespace {
using game::vec;
constexpr float kRad = 0.01745329252f;

// ---- turning ----
struct Mat { float m[3][3]; };  // columns: right, forward, up
Mat matOf(Vector3 deg) {        // as worldOf in editor.cpp: roll, then pitch, then yaw
    const float p = deg.x * kRad, r = deg.y * kRad, y = deg.z * kRad;
    const float cp = std::cos(p), sp = std::sin(p), cr = std::cos(r), sr = std::sin(r), cy = std::cos(y), sy = std::sin(y);
    Mat o;
    o.m[0][0] = cr * cy - sr * sp * sy; o.m[0][1] = -cp * sy; o.m[0][2] = sr * cy + cr * sp * sy;
    o.m[1][0] = cr * sy + sr * sp * cy; o.m[1][1] = cp * cy;  o.m[1][2] = sr * sy - cr * sp * cy;
    o.m[2][0] = -sr * cp;               o.m[2][1] = sp;       o.m[2][2] = cr * cp;
    return o;
}
Vector3 mul(const Mat& a, Vector3 v) {
    return vec(a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
               a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z);
}
Vector3 mulT(const Mat& a, Vector3 v) {  // the other way round
    return vec(a.m[0][0] * v.x + a.m[1][0] * v.y + a.m[2][0] * v.z, a.m[0][1] * v.x + a.m[1][1] * v.y + a.m[2][1] * v.z,
               a.m[0][2] * v.x + a.m[1][2] * v.y + a.m[2][2] * v.z);
}
Mat mul(const Mat& a, const Mat& b) {
    Mat o;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) o.m[i][k] = a.m[i][0] * b.m[0][k] + a.m[i][1] * b.m[1][k] + a.m[i][2] * b.m[2][k];
    return o;
}
Mat transposed(const Mat& a) {
    Mat o;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) o.m[i][k] = a.m[k][i];
    return o;
}
Vector3 angles(const Mat& a) {
    const float sp = std::max(-1.f, std::min(1.f, a.m[2][1]));
    const float p = std::asin(sp);
    if (std::fabs(sp) > 0.99999f)  // straight up or down: roll and yaw are the same turn
        return vec(p / kRad, 0.f, std::atan2(a.m[1][0], a.m[0][0]) / kRad);
    return vec(p / kRad, std::atan2(-a.m[2][0], a.m[2][2]) / kRad, std::atan2(-a.m[0][1], a.m[1][1]) / kRad);
}
Vector3 add(Vector3 a, Vector3 b) { return vec(a.x + b.x, a.y + b.y, a.z + b.z); }
Vector3 sub(Vector3 a, Vector3 b) { return vec(a.x - b.x, a.y - b.y, a.z - b.z); }

// ---- the sounds ViceHook plays since 0.14 (not in the SDK this is built with) ----
typedef int (*AudioPlayAt)(const wchar_t*, Vector3, float, float, BOOL);
typedef BOOL (*AudioStop)(int);
typedef BOOL (*AudioMove)(int, Vector3);
template <class F> F vhExport(const char* name) {
    const HMODULE m = GetModuleHandleW(L"ViceHook.dll");
    return m ? reinterpret_cast<F>(GetProcAddress(m, name)) : nullptr;
}

// ---- effects, by the names a script uses (each seen working in game by Kerosene) ----
struct Effect { const char* name; const char* fx; };
const Effect kEffects[] = {{"fire", "ent_amb_fire_bonfire"},       {"torch", "ent_amb_fire_torch"},
                           {"flare", "ent_amb_fire_flare"},        {"sparkler", "ent_amb_fire_sparkler"},
                           {"sparks", "ent_amb_electric_sparks_lrg"}, {"electric", "ent_amb_electric_crackle"},
                           {"smoke", "ent_amb_smoke_factory_generic"}, {"dust", "ent_amb_wind_dust_lrg"}};
constexpr uint32_t kFxAsset = 0xC27BFEA1u;  // "core"
int g_effects = 0;                          // running now: the game stops showing them at around 20

// ---- the launch ----
struct Launch {
    Entity who;
    Vector3 v;
    double from = 0, until = 0;
    bool car = false, guarded = false, air = false;
} g_launch;

}  // namespace

std::string plain(const std::string& s, size_t most) {
    std::string o;
    for (char c : s)
        if (o.size() < most && (unsigned char)c >= 32 && !strchr("\"<>&;=", c)) o += c;
    return util::trim(o);
}

Vector3 placeIn(const Pose& p, Vector3 local) { return add(p.pos, mul(matOf(p.rot), local)); }
Vector3 localIn(const Pose& p, Vector3 world) { return mulT(matOf(p.rot), sub(world, p.pos)); }
Vector3 turnedIn(Vector3 rot, float yaw) { return angles(mul(matOf(rot), matOf(vec(0, 0, yaw)))); }

// ============================================================================================
//  what a script can call
// ============================================================================================
struct Api {
    static Runner& me(lua_State* L) { return **static_cast<Runner**>(lua_getextraspace(L)); }
    // prop:thing(...): the first argument is the prop, the others follow
    static Runner& prop(lua_State* L) {
        if (!luaL_testudata(L, 1, "prop")) luaL_error(L, "write it with a colon: prop:move(0, 0, 1)");
        return me(L);
    }
    static float num(lua_State* L, int i, float most = kFar) {
        const double v = luaL_checknumber(L, i);
        luaL_argcheck(L, std::isfinite(v), i, "that isn't a number the game can use");
        return float(std::max(-double(most), std::min(double(most), v)));
    }
    static float opt(lua_State* L, int i, float d, float most = kFar) { return lua_isnoneornil(L, i) ? d : num(L, i, most); }
    static Vector3 vec3(lua_State* L, int i, float most = kFar) { return vec(num(L, i, most), num(L, i + 1, most), num(L, i + 2, most)); }
    static int push(lua_State* L, Vector3 v) {
        lua_pushnumber(L, v.x);
        lua_pushnumber(L, v.y);
        lua_pushnumber(L, v.z);
        return 3;
    }
    static Vector3 held(Vector3 p) {
        return vec(std::max(-kFar, std::min(kFar, p.x)), std::max(-kFar, std::min(kFar, p.y)), std::max(-1000.f, std::min(5000.f, p.z)));
    }

    // Words for the menu, the screen or another script: a few at most, so nobody's made to read megabytes.
    static const char* text(lua_State* L, int i, bool maybe = false) {
        if (maybe && lua_isnoneornil(L, i)) return "";
        size_t n = 0;
        const char* s = luaL_checklstring(L, i, &n);
        if (n > 2000) luaL_error(L, "that text is too long");
        return s;
    }
    struct Source { const char* s; size_t n; const char* name; };
    static int parse(lua_State* L) {
        const Source& f = *static_cast<const Source*>(lua_touserdata(L, 1));
        if (luaL_loadbufferx(L, f.s, f.n, f.name, "t") != LUA_OK) return lua_error(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "imz_main");
        return 0;
    }

    // ---- where it is ----
    static int pos(lua_State* L) { return push(L, prop(L).at.pos); }
    static int rot(lua_State* L) { return push(L, prop(L).at.rot); }
    static int home(lua_State* L) { return push(L, prop(L).home.pos); }
    static int size(lua_State* L) { Runner& r = prop(L); return push(L, sub(r.bmax, r.bmin)); }
    static int box(lua_State* L) { Runner& r = prop(L); push(L, r.bmin); return 3 + push(L, r.bmax); }
    static int setPos(lua_State* L) { Runner& r = prop(L); r.at.pos = held(vec3(L, 2)); return 0; }
    static int setRot(lua_State* L) { Runner& r = prop(L); r.at.rot = vec3(L, 2); return 0; }
    static int move(lua_State* L) { Runner& r = prop(L); r.at.pos = held(script::add(r.at.pos, vec3(L, 2))); return 0; }
    static int offset(lua_State* L) { Runner& r = prop(L); r.at.pos = held(placeIn(r.home, vec3(L, 2))); return 0; }
    static float round360(float a) { return std::fabs(a) > 720.f ? std::fmod(a, 360.f) : a; }
    static int turn(lua_State* L) {
        Runner& r = prop(L);
        const Vector3 d = vec3(L, 2);
        r.at.rot = vec(round360(r.at.rot.x + d.x), round360(r.at.rot.y + d.y), round360(r.at.rot.z + d.z));
        return 0;
    }
    static int angle(lua_State* L) { Runner& r = prop(L); r.at.rot = script::add(r.home.rot, vec3(L, 2)); return 0; }
    static int pivot(lua_State* L) { Runner& r = prop(L); r.pivot = vec3(L, 2, 1000.f); return 0; }
    static int reset(lua_State* L) { Runner& r = prop(L); r.at = r.home; return 0; }
    static bool flag(lua_State* L) { return lua_isnoneornil(L, 2) ? true : lua_toboolean(L, 2) != 0; }
    static int visible(lua_State* L) { Runner& r = prop(L); r.visible = flag(L); return 0; }
    static int solid(lua_State* L) { Runner& r = prop(L); r.solid = flag(L); return 0; }
    static int distance(lua_State* L) {
        Runner& r = prop(L);
        const Vector3 to = lua_isnoneornil(L, 2) ? editor::eye() : vec3(L, 2);
        lua_pushnumber(L, game::dist(r.place(r.home).pos, to));
        return 1;
    }

    // ---- what it does ----
    static void boom(lua_State* L, Vector3 at, float size) {
        const double now = util::now();
        if (now - g_boomAt < 0.08) return;  // one after the other, not a hundred at once
        g_boomAt = now;
        FIRE::ADD_EXPLOSION(at, 0, std::max(0.f, std::min(5.f, size)), TRUE, FALSE, 1.f);
    }
    static Vector3 middle(const Runner& r) {
        const Vector3 c = vec((r.bmin.x + r.bmax.x) * 0.5f, (r.bmin.y + r.bmax.y) * 0.5f, (r.bmin.z + r.bmax.z) * 0.5f);
        return r.place({placeIn(r.home, c), r.home.rot}).pos;  // with what it turns around
    }
    static int explode(lua_State* L) { Runner& r = prop(L); boom(L, middle(r), opt(L, 2, 1.f)); return 0; }
    static int explodeAt(lua_State* L) { const Vector3 at = vec3(L, 1); boom(L, at, opt(L, 4, 1.f)); return 0; }
    static int light(lua_State* L) {
        Runner& r = prop(L);
        auto c = [&](int i) { return int(std::max(0.f, std::min(255.f, opt(L, i, 255.f)))); };
        const int red = c(2), green = c(3), blue = c(4);
        const float range = std::max(0.f, std::min(100.f, opt(L, 5, 15.f))), power = std::max(0.f, std::min(1000.f, opt(L, 6, 250.f)));
        GRAPHICS::DRAW_LIGHT_WITH_RANGE(middle(r), red, green, blue, range, power);
        return 0;
    }
    static int effect(lua_State* L) {
        Runner& r = prop(L);
        if (lua_isnoneornil(L, 2)) { r.fxWant.clear(); return 0; }
        const std::string n = text(L, 2);
        std::string all;
        bool known = false;
        for (const Effect& e : kEffects) {
            known = known || n == e.name;
            all += std::string(all.empty() ? "" : ", ") + e.name;
        }
        if (!known) return luaL_error(L, "no effect called '%s': there is %s", n.c_str(), all.c_str());
        r.fxWant = n;
        r.fxScale = std::max(0.1f, std::min(10.f, opt(L, 3, 1.f)));
        return 0;
    }
    static int sound(lua_State* L) {
        Runner& r = prop(L);
        const std::string file = text(L, 2);
        const float range = std::max(1.f, std::min(500.f, opt(L, 3, 40.f))), volume = std::max(0.f, std::min(1.f, opt(L, 4, 1.f)));
        const bool loop = lua_toboolean(L, 5) != 0;
        bool fine = !file.empty() && file.size() < 80 && file.find("..") == std::string::npos;
        for (char c : file) fine = fine && (isalnum((unsigned char)c) || strchr("_- .", c));
        luaL_argcheck(L, fine, 2, "the name of a file in Scripts\\Sounds, like horn.wav");
        static const AudioPlayAt play = vhExport<AudioPlayAt>("audioPlayAt");
        static const AudioStop stop = vhExport<AudioStop>("audioStop");
        if (!play || !stop) { lua_pushboolean(L, 0); return 1; }
        if (r.sounds.size() >= 8) {
            stop(r.sounds.front());
            r.sounds.erase(r.sounds.begin());
        }
        const int id = play((util::scriptsDir() + L"Sounds\\" + util::toWide(file)).c_str(), middle(r), range, volume, loop ? TRUE : FALSE);
        if (id) r.sounds.push_back(id);
        lua_pushboolean(L, id != 0);
        return 1;
    }

    // ---- you ----
    static int playerPos(lua_State* L) { return push(L, editor::eye()); }
    static int playerInVehicle(lua_State* L) {
        const Entity v = PED::GET_VEHICLE_PED_IS_USING(game::me(), FALSE);
        lua_pushboolean(L, game::exists(v));
        return 1;
    }
    static int playerEditing(lua_State* L) { lua_pushboolean(L, editor::active()); return 1; }
    static int playerLaunch(lua_State* L) {
        Vector3 v = vec3(L, 1, 100.f);
        lua_pushboolean(L, launch(v));
        return 1;
    }

    // ---- the rest ----
    static int say(lua_State* L) {
        Runner& r = me(L);
        const std::string s = plain(text(L, 1), 120);
        const double now = util::now();
        if (now - r.saidAt < 0.5) return 0;
        r.saidAt = now;
        util::notify("%s", s.c_str());
        return 0;
    }
    static int print(lua_State* L) {
        Runner& r = me(L);
        std::string s;
        for (int i = 1, n = lua_gettop(L); i <= n; ++i) {
            size_t len = 0;
            const char* t = luaL_tolstring(L, i, &len);
            s += (i > 1 ? "  " : "") + std::string(t, std::min<size_t>(len, 200));
            lua_pop(L, 1);
        }
        if (r.printed < 200) util::log("%s.lua: %s%s", r.name.c_str(), s.c_str(), ++r.printed == 200 ? "  (no more lines from it)" : "");
        return 0;
    }
    static int time(lua_State* L) { lua_pushnumber(L, me(L).clock); return 1; }
    static int water(lua_State* L) {
        Runner& r = me(L);
        const float x = opt(L, 1, r.at.pos.x), y = opt(L, 2, r.at.pos.y);
        float z;
        if (game::water(x, y, r.home.pos.z, true, &z)) lua_pushnumber(L, z);
        else lua_pushnil(L);
        return 1;
    }
    static int send(lua_State* L) {
        const std::string s = text(L, 1);
        luaL_argcheck(L, !s.empty() && s.size() <= 64, 1, "a word of 64 letters at most");
        if (g_outbox.size() < 256) g_outbox.push_back(s);
        return 0;
    }
    static int timer(lua_State* L, bool again) {
        Runner& r = me(L);
        const double s = luaL_checknumber(L, 1);
        luaL_argcheck(L, std::isfinite(s) && s >= 0, 1, "seconds");
        luaL_checktype(L, 2, LUA_TFUNCTION);
        if (r.timers.size() >= 64) return luaL_error(L, "more than 64 timers at once");
        lua_settop(L, 2);
        Runner::Timer t;
        t.ref = luaL_ref(L, LUA_REGISTRYINDEX);
        t.every = again ? std::max(0.01, s) : 0;
        t.at = r.clock + (again ? t.every : s);
        t.id = ++r.nextTimer;
        r.timers.push_back(t);
        lua_pushinteger(L, t.id);
        return 1;
    }
    static int every(lua_State* L) { return timer(L, true); }
    static int after(lua_State* L) { return timer(L, false); }
    static int cancel(lua_State* L) {
        Runner& r = me(L);
        const int id = int(luaL_checkinteger(L, 1));
        for (Runner::Timer& t : r.timers)
            if (t.id == id) t.dead = true;
        return 0;
    }
    static Param* add(lua_State* L, Param p) {  // the one of this name, with what the map says it is
        Runner& r = me(L);
        luaL_argcheck(L, !p.name.empty(), 1, "a setting needs a name");
        for (Param& x : r.params)
            if (x.name == p.name) return &x;
        if (r.params.size() >= 24) luaL_error(L, "more than 24 settings");
        for (const auto& a : r.args)
            if (a.first == p.name) {
                if (p.kind == Param::NUMBER) {
                    const double v = atof(a.second.c_str());
                    if (std::isfinite(v)) p.num = std::max(p.mn, std::min(p.mx, v));
                } else if (p.kind == Param::SWITCH) p.num = a.second != "0";
                else
                    for (size_t i = 0; i < p.opts.size(); ++i)
                        if (p.opts[i] == a.second) p.num = double(i);
            }
        r.params.push_back(std::move(p));
        return &r.params.back();
    }
    static int param(lua_State* L) {  // param(name, 5, min, max, step, text) or param(name, true, text)
        Param p;
        p.name = plain(text(L, 1), 28);
        if (lua_isboolean(L, 2)) {
            p.kind = Param::SWITCH;
            p.num = p.def = lua_toboolean(L, 2);
            p.desc = plain(text(L, 3, true), 160);
            lua_pushboolean(L, add(L, p)->num != 0);
            return 1;
        }
        p.num = p.def = num(L, 2);
        p.mn = opt(L, 3, std::min(-1000.f, float(p.def)));
        p.mx = opt(L, 4, std::max(1000.f, float(p.def)));
        luaL_argcheck(L, p.mx >= p.mn && p.def >= p.mn && p.def <= p.mx, 2, "it isn't between its smallest and largest value");
        const double span = p.mx - p.mn;
        p.step = opt(L, 5, span <= 2 ? 0.05f : span <= 20 ? 0.1f : span <= 400 ? 1.f : 5.f);
        luaL_argcheck(L, p.step > 0, 5, "the step has to be more than 0");
        p.desc = plain(text(L, 6, true), 160);
        lua_pushnumber(L, add(L, p)->num);
        return 1;
    }
    static int choice(lua_State* L) {  // choice(name, {"Up", "Down"}, text)
        Param p;
        p.name = plain(text(L, 1), 28);
        p.kind = Param::CHOICE;
        luaL_checktype(L, 2, LUA_TTABLE);
        for (int i = 1; i <= 24; ++i) {
            lua_rawgeti(L, 2, i);
            const bool is = lua_type(L, -1) == LUA_TSTRING;
            if (is) p.opts.push_back(plain(text(L, -1), 28));
            lua_pop(L, 1);
            if (!is) break;
        }
        luaL_argcheck(L, !p.opts.empty(), 2, "a list of words: {\"Up\", \"Down\"}");
        p.desc = plain(text(L, 3, true), 160);
        const Param* x = add(L, p);
        const size_t i = size_t(std::max(0.0, x->num));
        lua_rawgeti(L, 2, lua_Integer(std::min(i, p.opts.size() - 1)) + 1);  // its own word: the menu's may be shorter
        return 1;
    }
    static int setMeta(lua_State* L) {  // Lua's own, without __gc: what runs there can't be stopped
        luaL_checktype(L, 1, LUA_TTABLE);
        if (lua_istable(L, 2)) {
            lua_pushliteral(L, "__gc");
            lua_rawget(L, 2);
            if (!lua_isnil(L, -1)) return luaL_error(L, "__gc isn't allowed in map scripts");
            lua_pop(L, 1);
        }
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
        return lua_gettop(L);
    }
    static void table(lua_State* L, const luaL_Reg* f) {
        lua_newtable(L);
        luaL_setfuncs(L, f, 0);
    }
    static int open(lua_State* L) {
        luaL_requiref(L, "_G", luaopen_base, 1);
        luaL_requiref(L, "string", luaopen_string, 1);
        luaL_requiref(L, "table", luaopen_table, 1);
        luaL_requiref(L, "math", luaopen_math, 1);
        lua_settop(L, 0);
        for (const char* n : {"dofile", "loadfile", "load", "collectgarbage", "warn",
                              "xpcall"}) {  // no files, no more code; an error handler of its own couldn't be stopped
            lua_pushnil(L);
            lua_setglobal(L, n);
        }
        lua_getglobal(L, "string");
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");
        lua_getglobal(L, "setmetatable");
        lua_pushcclosure(L, setMeta, 1);
        lua_setglobal(L, "setmetatable");
        static const luaL_Reg globals[] = {{"param", param}, {"choice", choice}, {"every", every}, {"after", after}, {"cancel", cancel},
                                           {"send", send},   {"notify", say},    {"print", print}, {"time", time},   {"water", water},
                                           {"explode", explodeAt}};
        for (const luaL_Reg& g : globals) lua_register(L, g.name, g.func);
        static const luaL_Reg methods[] = {
            {"pos", pos},         {"rot", rot},         {"home", home},   {"size", size},     {"box", box},       {"set_pos", setPos},
            {"set_rot", setRot},  {"move", move},       {"offset", offset}, {"turn", turn},   {"angle", angle},   {"pivot", pivot},
            {"reset", reset},     {"visible", visible}, {"solid", solid}, {"distance", distance}, {"explode", explode}, {"light", light},
            {"effect", effect},   {"sound", sound},     {nullptr, nullptr}};
        luaL_newmetatable(L, "prop");
        table(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushliteral(L, "prop");
        lua_setfield(L, -2, "__metatable");
        lua_newuserdatauv(L, 1, 0);
        luaL_setmetatable(L, "prop");
        lua_setfield(L, LUA_REGISTRYINDEX, "imz_prop");
        static const luaL_Reg player[] = {{"pos", playerPos}, {"in_vehicle", playerInVehicle}, {"editing", playerEditing}, {"launch", playerLaunch}, {nullptr, nullptr}};
        table(L, player);
        lua_setglobal(L, "player");
        return 0;
    }
};
std::vector<std::string> g_outbox;

// ============================================================================================
//  one script at work
// ============================================================================================
static void* allocate(void* ud, void* p, size_t was, size_t want) {
    Runner& r = *static_cast<Runner*>(ud);
    if (!p) was = 0;
    if (!want) {
        free(p);
        r.memory -= was;
        g_memory -= was;
        return nullptr;
    }
    if (r.inside && want > was && (r.memory + (want - was) > kMemory || g_memory + (want - was) > kAllMemory)) {
        g_left -= 50000;  // it has just cleaned up, for nothing
        return nullptr;
    }  // Lua makes "not enough memory" of it
    if (r.inside && want > 65536) g_left -= (long long)(want / 16);  // big strings copied again and again cost time, not steps
    void* q = realloc(p, want);
    if (q) {
        r.memory += want - was;
        g_memory += want - was;
    }
    return q;
}
Runner::~Runner() {
    stopFx();
    static const AudioStop stop = vhExport<AudioStop>("audioStop");
    if (stop)
        for (int s : sounds) stop(s);
    if (L) lua_close(L);
}
bool Runner::fail(const char* what) {
    const char* m = L ? lua_tostring(L, -1) : nullptr;
    error = m ? m : what;
    if (L) lua_settop(L, 0);
    for (char& c : error)
        if (c == '\n' || c == '\r') c = ' ';
    if (error.size() > 300) error.resize(300);
    return false;
}
// The function and its arguments are on the stack.
bool Runner::call(int args) {
    g_left = left;
    const double from = util::now();
    g_until = from + std::max(0.0, kSlow - used);
    g_unseen = 0;
    lua_sethook(L, hook, LUA_MASKCOUNT, 200);
    inside = true;  // the limit on memory is for the script: outside it, nothing would catch the error
    const int st = lua_pcall(L, args, 0, 0);
    inside = false;
    left = g_left;
    used += util::now() - from;
    lua_sethook(L, nullptr, 0, 0);
    slow = slow || g_left < 0 || used > kSlow;
    if (st != LUA_OK) return fail("it stopped");
    lua_settop(L, 0);
    return true;
}
bool Runner::begin(const char* fn) {  // fn(prop, ...): false when the script hasn't one
    if (!L || !error.empty()) return false;
    lua_pushstring(L, fn);
    lua_rawget(L, LUA_REGISTRYINDEX);  // kept there by start(): one added later isn't looked for
    if (!lua_isfunction(L, -1)) { lua_settop(L, 0); return false; }
    lua_getfield(L, LUA_REGISTRYINDEX, "imz_prop");
    return true;
}
bool Runner::has(const char* fn) const {
    return std::find(fns.begin(), fns.end(), fn) != fns.end();
}
bool Runner::start(const std::string& source, const std::string& given) {
    for (const std::string& a : util::split(given, ';')) {
        const size_t eq = a.find('=');
        if (eq != std::string::npos) args.emplace_back(util::trim(a.substr(0, eq)), util::trim(a.substr(eq + 1)));
    }
    frame();
    L = lua_newstate(allocate, this);
    if (!L) return fail("no memory for it");
    *static_cast<Runner**>(lua_getextraspace(L)) = this;
    lua_pushcfunction(L, Api::open);
    if (!call(0)) return false;
    const std::string chunk = "@" + name + ".lua";
    const size_t bom = source.rfind("\xEF\xBB\xBF", 0) == 0 ? 3 : 0;
    Api::Source file{source.data() + bom, source.size() - bom, chunk.c_str()};
    lua_pushcfunction(L, Api::parse);  // inside a call: reading it counts as work as well
    lua_pushlightuserdata(L, &file);
    if (!call(1)) return false;
    lua_getfield(L, LUA_REGISTRYINDEX, "imz_main");
    if (!call(0)) return false;
    for (const char* fn : {"start", "update", "touch", "leave", "use", "message"}) {
        lua_pushglobaltable(L);
        lua_pushstring(L, fn);
        lua_rawget(L, -2);
        if (lua_isfunction(L, -1)) {
            fns.push_back(fn);
            lua_setfield(L, LUA_REGISTRYINDEX, fn);
        }
        lua_settop(L, 0);
    }
    return !begin("start") || call(1);
}
void Runner::step(float dt) {
    if (!L || !error.empty()) return;
    clock += dt;
    for (size_t i = 0, n = timers.size(); i < n && error.empty(); ++i) {  // one that's added meanwhile waits for the next frame
        Timer t = timers[i];
        if (t.dead || clock < t.at) continue;
        if (t.every > 0) timers[i].at = std::max(t.at + t.every, clock - t.every);
        else timers[i].dead = true;
        lua_rawgeti(L, LUA_REGISTRYINDEX, t.ref);
        call(0);
    }
    for (size_t i = 0; i < timers.size();) {
        if (!timers[i].dead) { ++i; continue; }
        luaL_unref(L, LUA_REGISTRYINDEX, timers[i].ref);
        timers.erase(timers.begin() + long(i));
    }
    if (begin("update")) {
        lua_pushnumber(L, dt);
        call(2);
    }
}
void Runner::tell(const char* fn) {
    if (begin(fn)) call(1);
}
void Runner::message(const std::string& s) {
    if (!begin("message")) return;
    lua_pushlstring(L, s.data(), s.size());
    call(2);
}
// Where a thing that was at ITS (while the whole was at home) belongs now.
Pose Runner::place(const Pose& its) const {
    const Mat h = matOf(home.rot), r = matOf(at.rot);
    const Vector3 local = mulT(h, sub(its.pos, home.pos));
    Pose o;
    o.pos = add(add(at.pos, mul(h, pivot)), mul(r, sub(local, pivot)));
    if (its.rot.x == home.rot.x && its.rot.y == home.rot.y && its.rot.z == home.rot.z) o.rot = at.rot;  // one thing: as the script said it
    else o.rot = angles(mul(mul(r, transposed(h)), matOf(its.rot)));
    return o;
}

void Runner::frame() {
    left = kBudget;
    used = 0;
}

// ---- the running effect ----
void Runner::stopFx() {
    if (!fxHandle) return;
    GRAPHICS::STOP_PARTICLE_FX_LOOPED(fxHandle, FALSE);
    GRAPHICS::REMOVE_PARTICLE_FX(fxHandle, FALSE);
    fxHandle = 0;
    fxNow.clear();
    --g_effects;
}
void Runner::fxTick(const Entity& on, const Pose& its) {
    const std::string want = error.empty() ? fxWant : std::string();
    if (fxHandle && (want != fxNow || fxScale != fxScaleNow || on != fxOn)) stopFx();
    if (fxHandle || want.empty() || !game::exists(on) || g_effects >= 14) return;
    const double now = util::now();
    if (now < fxNext) return;
    if (!(STREAMING::HAS_NAMED_PTFX_ASSET_LOADED(kFxAsset) & 0xFF)) {
        STREAMING::REQUEST_NAMED_PTFX_ASSET(kFxAsset);
        fxNext = now + 0.1;
        return;
    }
    fxNext = now + 2.0;  // one the game doesn't start isn't asked for every frame
    for (const Effect& e : kEffects)
        if (want == e.name) {
            GRAPHICS::USE_PARTICLE_FX_ASSET(int(kFxAsset));
            // on top of the whole, said from the one it's fixed to
            const Vector3 top = localIn(its, placeIn(home, vec((bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f, bmax.z)));
            fxHandle = vh::invoke<int>(0x5841BD5608DDAE5Full, int(util::joaat(e.fx)), on, top, vec(0, 0, 0), fxScale, FALSE, FALSE, FALSE,
                                       FALSE, 0);
            if (fxHandle <= 0) { fxHandle = 0; return; }
            fxNow = want;
            fxScaleNow = fxScale;
            fxOn = on;
            ++g_effects;
        }
}
void Runner::soundTick() {
    static const AudioMove mv = vhExport<AudioMove>("audioMove");
    if (!mv) return;
    for (size_t i = 0; i < sounds.size();) {
        if (mv(sounds[i], Api::middle(*this))) ++i;
        else sounds.erase(sounds.begin() + long(i));  // it has ended
    }
}

// ============================================================================================
//  the launch: velocity held for a moment, as one push is lost while you stand (Kerosene's ejector seat)
// ============================================================================================
bool launch(Vector3 v) {
    const double now = util::now();
    if (editor::active() || now < g_launch.until + 0.4) return false;
    const Ped me = game::me();
    if (!game::exists(me)) return false;
    const Entity car = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    const bool inCar = game::exists(car);
    const bool was = g_launch.guarded;
    g_launch = Launch{};
    g_launch.guarded = was;
    g_launch.who = inCar ? car : Entity(me);
    g_launch.car = inCar;
    const Vector3 has = vh::invoke<Vector3>(0x95BE623A0D24F67Eull, g_launch.who, FALSE);  // its speed
    g_launch.v = std::isfinite(has.x + has.y) ? vec(v.x + has.x, v.y + has.y, v.z) : v;
    g_launch.from = now;
    g_launch.until = now + (inCar ? 0.15 : 0.4);
    if (!inCar && !g_launch.guarded && (ENTITY::GET_ENTITY_CAN_BE_DAMAGED(me) & 0xFF)) {  // the landing doesn't kill you
        ENTITY::SET_ENTITY_INVINCIBLE(me, TRUE);
        g_launch.guarded = true;
    }
    return true;
}
bool launching() { return util::now() < g_launch.until + 0.3; }
void launchTick(double now) {
    if (now < g_launch.until && game::exists(g_launch.who)) {
        const float k = std::min(1.f, 0.4f + float(now - g_launch.from) / 0.06f * 0.6f);
        ENTITY::SET_ENTITY_VELOCITY(g_launch.who, vec(g_launch.v.x * k, g_launch.v.y * k, g_launch.v.z * k));
    }
    if (!g_launch.guarded || now < g_launch.until + 0.3) return;
    const Ped me = game::me();
    if (game::exists(me) && (ENTITY::IS_ENTITY_IN_AIR(me) & 0xFF) && now < g_launch.until + 20.0) { g_launch.air = true; return; }
    if (g_launch.air) { g_launch.air = false; g_launch.until = now; return; }  // a moment more, for the hit of the landing itself
    g_launch.guarded = false;
    if (game::exists(me) && !editor::active()) ENTITY::SET_ENTITY_INVINCIBLE(me, FALSE);
}
}  // namespace script
