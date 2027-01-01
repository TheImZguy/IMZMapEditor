// IMZ Map Editor - the editor: fly camera, crosshair picking, placing, moving, rotating, copying, deleting,
// multi-select, snapping, physics, undo and redo, copy tools (line / circle / grid), world-object hiding, scripts and people's
// behaviour (script.cpp, people.cpp), maps saved as XML, autoload and autosave.
//
// Facts this relies on (from Kerosene's research on build 1.0.2.1, where they were checked in game):
//  * Entities are 16-byte references; model keys are 64-bit (natives typed `Hash` are called with the full key).
//  * Camera rotations are radians in GTA VI. The script camera type 0x019286A9 renders (Kerosene's freecam).
//  * Mouse movement keeps turning the gameplay camera while the keyboard is blocked, so the fly camera follows its
//    rotation changes for mouse look.
//  * Entity rotation units aren't documented: the first entity created is used to find out (heading is radians).
//
// Its own key: F1, or any in kKeyChoices. Under larp F2 to F12 are taken: larp F2 F6 F7 F9 F10, Kerosene F3 F4 F5 F8 F11
// F12. Under Vodka Kerosene's Spooner has F1 as well, so no function key is free there: hence the others.
#include "imz.h"

// ============================================================================================
//  game helpers
// ============================================================================================
namespace game {
Ped me() { return PLAYER::PLAYER_PED_ID(); }
bool exists(const Entity& e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }
Vector3 coords(const Entity& e) { return ENTITY::GET_ENTITY_COORDS(e, FALSE); }
Vector3 vec(float x, float y, float z) { return Vector3{x, y, z, 0.f}; }
float dist(Vector3 a, Vector3 b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
static bool bool8(uint64_t c) { return (c & 0xFF) != 0; }
uint64_t modelOf(const Entity& e) { return e.valid() ? vh::invoke<uint64_t>(0x6DEF2C9A2589560Cull, e) : 0; }
bool loadModel(uint64_t k, int timeoutMs) {
    if (!k) return false;
    vh::invoke<void>(0x9DB903CF05D701C5ull, k, FALSE);  // REQUEST_MODEL
    for (int waited = 0; waited < timeoutMs; waited += 50) {
        if (bool8(vh::invoke<uint64_t>(0x622A2E49ED7C4747ull, k))) return true;  // HAS_MODEL_LOADED
        WAIT(50);
        vh::invoke<void>(0x9DB903CF05D701C5ull, k, FALSE);
    }
    return bool8(vh::invoke<uint64_t>(0x622A2E49ED7C4747ull, k));
}
bool deleteEntity(Entity& e) {
    if (!exists(e)) { e = Entity{}; return true; }
    if (e == me()) return false;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(e, TRUE, TRUE);
    Entity ref = e;
    if (ENTITY::IS_ENTITY_A_PED(ref)) PED::DELETE_PED(reinterpret_cast<Any>(&ref));
    else if (ENTITY::IS_ENTITY_A_VEHICLE(ref)) VEHICLE::DELETE_VEHICLE(reinterpret_cast<Any>(&ref));
    else ENTITY::DELETE_ENTITY(reinterpret_cast<Any>(&ref));
    if (ENTITY::DOES_ENTITY_EXIST(e)) {
        ref = e;
        ENTITY::DELETE_ENTITY(reinterpret_cast<Any>(&ref));
    }
    const bool gone = !ENTITY::DOES_ENTITY_EXIST(e);
    if (gone) e = Entity{};
    return gone;
}
// Deletions the game didn't do at once (it can still say an entity exists in the frame it's deleted): tried again.
static std::vector<std::pair<Entity, int>> g_drops;
void drop(Entity e) {
    if (!e.valid() || e == me()) return;
    const Entity keep = e;
    if (!deleteEntity(e)) g_drops.push_back({keep, 0});
}
static void dropTick() {
    for (size_t i = 0; i < g_drops.size();) {
        if (deleteEntity(g_drops[i].first) || ++g_drops[i].second > 40) g_drops.erase(g_drops.begin() + long(i));
        else ++i;
    }
}
static bool groundZ(Vector3 at, float* z) {
    alignas(16) float found[4] = {}, normal[4] = {};
    at.z += 2.0f;
    if (!MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(at, reinterpret_cast<Any>(found), reinterpret_cast<Any>(normal))) return false;
    *z = found[0];
    return std::isfinite(*z);
}
// Asked from above the surface (the game looks down from there for it); which body of water it is depends on that height.
bool water(float x, float y, float nearZ, bool waves, float* z) {
    for (float up : {3.f, 40.f}) {
        alignas(16) float h[4] = {};
        const Vector3 at = vec(x, y, nearZ + up);
        const uint32_t ok = waves ? WATER::GET_WATER_HEIGHT(at, reinterpret_cast<Any>(h)) : WATER::GET_WATER_HEIGHT_NO_WAVES(at, reinterpret_cast<Any>(h));
        if (!(ok & 0xFF) || !std::isfinite(h[0]) || h[0] < -20.f || h[0] > 300.f) continue;
        *z = h[0];
        return true;
    }
    return false;
}
}  // namespace game

namespace editor {
namespace {
constexpr float kDeg = 0.01745329252f;
constexpr uint64_t kCreateModelHide = 0x04C3BBD9F967B74Cull;  // CREATE_MODEL_HIDE(pos, radius, model, bool, bool)
constexpr uint64_t kCreateModelHideGames = 0x65554E822EC9F6F5ull;  // CREATE_MODEL_HIDE_EXCLUDING_SCRIPT_OBJECTS(pos, radius, model, bool)
constexpr uint64_t kRemoveModelHide = 0x8909DEC5C0C7567Aull;  // REMOVE_MODEL_HIDE(pos, radius, model, bool)
using game::vec;

// ============================================================================================
//  settings
// ============================================================================================
bool g_on = false;
// None the editor itself, its menu or ViceHook (` console, Insert reload) uses.
const int kKeys[] = {VK_F1, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12,
                     VK_MULTIPLY, VK_DIVIDE, VK_SUBTRACT, VK_ADD, VK_HOME, VK_END, VK_PRIOR, VK_NEXT, VK_PAUSE, VK_SCROLL,
                     VK_OEM_5, VK_OEM_4, VK_OEM_6, VK_OEM_1, VK_OEM_7, VK_OEM_COMMA, VK_OEM_PERIOD};
const std::vector<std::string> kKeyNames = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
                                            "Num *", "Num /", "Num -", "Num +", "Home", "End", "Page Up", "Page Down", "Pause", "Scroll Lock",
                                            "\\", "[", "]", ";", "'", ",", "."};
int g_keyIdx = 0;  // F1
float g_camSpeed = 1.0f, g_fov = 60.f;
int g_gridIdx = 0, g_angleIdx = 0;
const std::vector<std::string> kGridNames = {"Off", "0.05 m", "0.1 m", "0.25 m", "0.5 m", "1 m", "2 m", "5 m"};
const float kGrid[] = {0.f, 0.05f, 0.1f, 0.25f, 0.5f, 1.f, 2.f, 5.f};
const std::vector<std::string> kAngleNames = {"Off", "1\xC2\xB0", "5\xC2\xB0", "15\xC2\xB0", "45\xC2\xB0", "90\xC2\xB0"};
const float kAngle[] = {0.f, 1.f, 5.f, 15.f, 45.f, 90.f};
bool g_surfaceSnap = true, g_alignToSurface = false, g_showBoxes = true, g_showHelp = true, g_showGizmo = true;
bool g_livePreview = true;
bool g_onWater = true;       // the crosshair stops at the water's surface
bool g_magnet = false;       // what's placed goes flush against what's next to it
bool g_scriptsEdit = true, g_fightsEdit = false;  // while the editor is open
int g_autosaveMin = 5;
float g_mouseSens = 1.0f;
bool g_padFast = false;      // L3: fast flying on the controller
bool g_invertY = false;
bool g_camDegrees = false;   // camera rotations: radians in GTA VI (settings.ini: camera_degrees=1 to change)
int g_entUnits = 0;          // entity rotations: 0 unknown (radians assumed), 1 degrees, 2 radians

// ============================================================================================
//  catalogue
// ============================================================================================
enum Kind { PROP = 0, VEHICLE = 1, PED = 2 };
const char* const kKindNames[] = {"prop", "vehicle", "ped"};
struct CatModel {
    std::string name, category;
    uint64_t key = 0;
    int kind = PROP;
    Vector3 bmin, bmax;
    bool box = false;
};
std::vector<CatModel> g_cat;
std::vector<std::string> g_cats[3];
std::vector<std::string> g_favs, g_recent;

int findCat(uint64_t key) {
    static std::vector<std::pair<uint64_t, int>> index;
    if (index.size() != g_cat.size()) {
        index.clear();
        for (size_t i = 0; i < g_cat.size(); ++i) index.emplace_back(g_cat[i].key, int(i));
        std::sort(index.begin(), index.end());
    }
    auto it = std::lower_bound(index.begin(), index.end(), std::make_pair(key, -1));
    return it != index.end() && it->first == key ? it->second : -1;
}
int findCatByName(const std::string& n) {
    return findCat(util::modelKey(n));
}

void loadCatalogue() {
    auto addCat = [](int kind, const std::string& c) {
        auto& v = g_cats[kind];
        if (std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
    };
    auto vec3 = [](const std::string& s) {
        auto p = util::split(s, ',');
        return p.size() == 3 ? vec(float(atof(p[0].c_str())), float(atof(p[1].c_str())), float(atof(p[2].c_str()))) : vec(0, 0, 0);
    };
    for (const std::string& l : util::readLines(util::dataDir() + L"props.txt")) {
        if (l.empty() || l[0] == '#') continue;
        auto p = util::split(l, '|');
        if (p.size() < 2) continue;
        CatModel m;
        m.category = p[0];
        m.name = p[1];
        m.key = util::modelKey(m.name);
        m.kind = PROP;
        if (p.size() >= 5) { m.bmin = vec3(p[3]); m.bmax = vec3(p[4]); m.box = true; }
        addCat(PROP, m.category);
        g_cat.push_back(std::move(m));
    }
    const wchar_t* files[] = {L"vehicles.txt", L"peds.txt"};
    for (int k = 0; k < 2; ++k) {
        for (const std::string& l : util::readLines(util::dataDir() + files[k])) {
            if (l.empty() || l[0] == '#') continue;
            auto p = util::split(l, '|');
            if (p.size() < 2) continue;
            CatModel m;
            m.category = p[0];
            m.name = p[1];
            m.key = p.size() >= 3 && p[2].rfind("0x", 0) == 0 ? strtoull(p[2].c_str(), nullptr, 16) : util::modelKey(m.name);
            m.kind = k == 0 ? VEHICLE : PED;
            addCat(m.kind, m.category);
            g_cat.push_back(std::move(m));
        }
    }
    std::sort(g_cats[PROP].begin(), g_cats[PROP].end(), [](const std::string& a, const std::string& b) {
        if (a == "Everything Else") return false;
        if (b == "Everything Else") return true;
        return a < b;
    });
    for (const std::string& l : util::readLines(util::dataDir() + L"favourites.txt"))
        if (!util::trim(l).empty() && l[0] != '#') g_favs.push_back(util::trim(l));
    util::log("catalogue: %zu models (%zu prop categories), %zu favourites", g_cat.size(), g_cats[PROP].size(), g_favs.size());
    if (g_cat.empty()) util::notify("no model lists found: copy the IMZMapEditor folder next to IMZMapEditor.asi");
}
void saveFavs() {
    std::string s = "# IMZ Map Editor favourites: one model name a line\n";
    for (auto& f : g_favs) s += f + "\n";
    util::writeFile(util::dataDir() + L"favourites.txt", s);
}
bool isFav(const std::string& n) { return std::find(g_favs.begin(), g_favs.end(), n) != g_favs.end(); }
void toggleFav(const std::string& n) {
    auto it = std::find(g_favs.begin(), g_favs.end(), n);
    if (it == g_favs.end()) { g_favs.push_back(n); util::notify("%s added to favourites", n.c_str()); }
    else { g_favs.erase(it); util::notify("%s removed from favourites", n.c_str()); }
    saveFavs();
}
void addRecent(const std::string& n) {
    g_recent.erase(std::remove(g_recent.begin(), g_recent.end(), n), g_recent.end());
    g_recent.insert(g_recent.begin(), n);
    if (g_recent.size() > 40) g_recent.resize(40);
}

// Model bounding box: the catalogue's (props, from the game files) or GET_MODEL_DIMENSIONS (vehicles, peds).
bool modelBox(uint64_t key, Vector3* mn, Vector3* mx) {
    static std::vector<std::pair<uint64_t, std::pair<Vector3, Vector3>>> cache;
    const int c = findCat(key);
    if (c >= 0 && g_cat[size_t(c)].box) { *mn = g_cat[size_t(c)].bmin; *mx = g_cat[size_t(c)].bmax; return true; }
    for (auto& e : cache)
        if (e.first == key) { *mn = e.second.first; *mx = e.second.second; return mx->x > mn->x; }
    alignas(16) float a[8] = {}, b[8] = {};
    vh::invoke<void>(0x2FAB58182347222Aull, key, reinterpret_cast<Any>(a), reinterpret_cast<Any>(b));  // GET_MODEL_DIMENSIONS
    Vector3 lo = vec(a[0], a[1], a[2]), hi = vec(b[0], b[1], b[2]);
    const bool ok = std::isfinite(lo.x) && std::isfinite(hi.x) && hi.x > lo.x && hi.y > lo.y && hi.z > lo.z && hi.x - lo.x < 80.f &&
                    hi.y - lo.y < 80.f && hi.z - lo.z < 80.f;
    if (!ok) lo = hi = vec(0, 0, 0);
    cache.push_back({key, {lo, hi}});
    *mn = lo;
    *mx = hi;
    return ok;
}

// ============================================================================================
//  map state
// ============================================================================================
// What a map holds about one thing: this is what's saved, and what undo and redo put back.
struct Placed {
    uint32_t id = 0;
    int kind = PROP;
    std::string model;
    uint64_t key = 0;
    Vector3 pos, rot;  // rot in degrees: x pitch, y roll, z yaw
    bool frozen = true, collision = true, visible = true, invincible = false;
    bool fromWorld = false;  // the game's own object, taken over this session: origin is where the game had it
    Vector3 origin, originRot;
    bool fromMap = false;  // taken from an autoloaded map, not one of the game's own
    std::string script, args;  // a file in Scripts, and its settings: "Speed=45;Loop=1"
    uint32_t group = 0;        // those with the same number are one structure: one script moves them together
    std::string act;           // peds: what it does (people::g_acts), whose side it's on, what it carries
    int team = people::NOBODY;
    uint32_t weapon = 0;
};
// Physics have it. A scripted one is the script's, whatever its Frozen says.
bool loose(const Placed& p) { return !p.frozen && p.script.empty(); }
// ... and the entity standing for it in the world. An item is on the map from the moment it's asked for, made or not:
// WAITING ones are made by the worker one by one, a NOT_MADE one stays on the map (saved with it) and can be tried again.
enum Life : uint8_t { WAITING, MADE, NOT_MADE };
enum Release : uint8_t { REL_NONE, REL_WAIT, REL_CHECK };
struct Item : Placed {
    Entity e;
    Life life = WAITING;
    uint32_t ticket = 0;   // the create it's waiting for: one that comes back with another number is stale
    bool own = false;      // made by the editor (not one of the game's own)
    bool dynamic = false;  // a prop made with physics
    bool remake = false;   // a static prop that has to fall: being made again with physics, the old one stands until then
    bool held = false;     // frozen while it's moved, whatever its Frozen says
    bool ghost = false;    // no collision while it's dragged
    bool loads = false;    // the game was asked to keep the map's collision loaded around it
    Release rel = REL_NONE;
    int relFrames = 0;
    bool relRetried = false;
    float relZ = 0.f;
    double relNear = 0;    // since when you're near it
    bool retried = false;  // autoloaded and not made: asked for once more by itself, at retryAt
    double retryAt = 0;
    bool fixedOnly = false;  // the game wouldn't make this prop with physics: a script moves it as it is
    people::State ped;
};
struct Hide {
    std::string model;
    uint64_t key = 0;
    Vector3 pos;
    float radius = 1.5f;
    bool gamesOnly = false;  // the map's own copy stands in the same place: that one stays
};
std::vector<Item> g_items;
std::vector<Hide> g_hides;
std::map<std::string, uint64_t> g_slow;  // scripts that were too much for the game, as their files were: not started again by themselves
std::vector<Item> g_auto;  // the autoloaded maps' items
std::vector<Hide> g_autoHides;
std::vector<std::string> g_autoNames;
bool g_autoDone = false;
std::string g_mapName = "untitled";
bool g_dirty = false;
double g_nextAutosave = 0;
uint32_t g_nextId = 1, g_nextTicket = 1, g_nextGroup = 1;

Item* item(uint32_t id) {
    for (Item& it : g_items)
        if (it.id == id) return &it;
    return nullptr;
}
Item* anyItem(uint32_t id) {  // the edited map's or an autoloaded one's
    if (Item* it = item(id)) return it;
    for (Item& it : g_auto)
        if (it.id == id) return &it;
    return nullptr;
}
Item* itemOf(const Entity& e) {
    if (!e.valid()) return nullptr;
    for (Item& it : g_items)
        if (it.e == e) return &it;
    return nullptr;
}
uint32_t newId() { return g_nextId++; }
bool yes(uint32_t v) { return (v & 0xFF) != 0; }  // a native's BOOL: only the low byte is set

// ---- rotations ----
float entToDeg(float v) { return g_entUnits == 1 ? v : v / kDeg; }
float degToEnt(float d) { return g_entUnits == 1 ? d : d * kDeg; }
float camToDeg(float v) { return g_camDegrees ? v : v / kDeg; }
float degToCam(float d) { return g_camDegrees ? d : d * kDeg; }
float wrap180(float a) {
    while (a > 180.f) a -= 360.f;
    while (a < -180.f) a += 360.f;
    return a;
}
Vector3 readRot(const Entity& e) {
    Vector3 r = ENTITY::GET_ENTITY_ROTATION(e, 2);
    return vec(entToDeg(r.x), entToDeg(r.y), entToDeg(r.z));
}
void setRot(const Entity& e, Vector3 deg) {
    ENTITY::SET_ENTITY_ROTATION(e, vec(degToEnt(deg.x), degToEnt(deg.y), degToEnt(deg.z)), 2, TRUE);
}
// NO_OFFSET: the point read back from an entity is the point it's put at (a loose item is picked up where it lies).
void setPos(const Entity& e, Vector3 p) { ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, p, FALSE, FALSE, FALSE, -1.0f); }
// Entity rotation units, from the first entity made: set yaw 1.0 and read the heading (radians in GTA VI).
void learnUnits(const Entity& e) {
    if (g_entUnits != 0 || !game::exists(e)) return;
    ENTITY::SET_ENTITY_ROTATION(e, vec(0, 0, 1.0f), 2, TRUE);
    const float h = ENTITY::GET_ENTITY_HEADING(e);
    if (std::fabs(h - 1.0f) < 0.05f) g_entUnits = 2;
    else if (std::fabs(h - kDeg) < 0.01f) g_entUnits = 1;
    util::log("entity rotation units: heading %.4f after yaw 1.0 -> %s", h,
              g_entUnits == 1 ? "degrees" : g_entUnits == 2 ? "radians" : "unknown (radians assumed)");
}
// A point in an item's own axes, in the world: the entity's when there is one, else worked out from where the item is.
Vector3 worldOf(const Item& it, Vector3 o) {
    if (game::exists(it.e)) return ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(it.e, o);
    const float p = it.rot.x * kDeg, r = it.rot.y * kDeg, y = it.rot.z * kDeg;
    const float x1 = o.x * std::cos(r) + o.z * std::sin(r), z1 = -o.x * std::sin(r) + o.z * std::cos(r);  // roll
    const float y2 = o.y * std::cos(p) - z1 * std::sin(p), z2 = o.y * std::sin(p) + z1 * std::cos(p);     // pitch
    return vec(it.pos.x + x1 * std::cos(y) - y2 * std::sin(y), it.pos.y + x1 * std::sin(y) + y2 * std::cos(y), it.pos.z + z2);
}
// What's right under a point (the map, a roof, a table, another prop), not counting IGNORE itself.
bool surfaceBelow(Vector3 from, float depth, const Entity& ignore, float* z) {
    const int h = SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(from, vec(from.x, from.y, from.z - depth), -1,
                                                                             ignore.valid() ? ignore : game::me(), 7);
    alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, ent[2] = {};
    const uint32_t st = vh::invoke<uint32_t>(0xAEF704E212175383ull, h, hit, end, normal, ent, FALSE);  // GET_SHAPE_TEST_RESULT
    if (st != 2 || !yes(uint32_t(hit[0]))) return false;
    Vector3 p;
    memcpy(&p, end, sizeof(p));
    *z = p.z;
    return std::isfinite(*z);
}

// ---- physics --------------------------------------------------------------------------------------
// Letting go of something that isn't frozen, as Kerosene's Spooner does it (MIT; pull request #294 by Maksim1235678901).
// Clearing the freeze alone leaves the game's physics asleep: it hangs in the air. A prop is made dynamic, gets its
// gravity back and a small push down; two frames later, if it still stands, it's woken once more.
Vector3 viewPoint();      // the fly camera, or your character
constexpr float kRestFar = 450.f;
void wake(const Item& it) {
    if (it.kind == PROP) {
        ENTITY::SET_ENTITY_DYNAMIC(it.e, TRUE);
        ENTITY::SET_ENTITY_HAS_GRAVITY(it.e, TRUE);
    }
    PHYSICS::ACTIVATE_PHYSICS(it.e);
    if (it.kind == PROP) ENTITY::SET_ENTITY_VELOCITY(it.e, vec(0, 0, -0.5f));
}
void freeNow(Item& it) {
    if (it.kind == PROP && !it.loads) {  // the ground stays under it while it moves, wherever you go (restFar ends it)
        ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(it.e, TRUE);
        it.loads = true;
    }
    ENTITY::FREEZE_ENTITY_POSITION(it.e, FALSE);
    if (it.kind == PROP && it.collision) ENTITY::SET_ENTITY_COLLISION(it.e, TRUE, TRUE, FALSE);
    wake(it);
    it.rel = REL_CHECK;
    it.relFrames = 2;
    it.relRetried = false;
    it.relZ = game::coords(it.e).z;
}
void releaseTick(Item& it, double now) {
    if (it.rel == REL_NONE) return;
    if (--it.relFrames > 0) return;
    if (!loose(it) || it.held || it.remake || it.life != MADE || !game::exists(it.e)) { it.rel = REL_NONE; return; }
    if (it.rel == REL_WAIT) {
        // It's let go only where there's ground under it: the map's collision is loaded around you, not everywhere, and
        // a map that loads across the city would fall through the world.
        it.relFrames = 15;
        const Vector3 at = game::coords(it.e);
        const float away = game::dist(viewPoint(), at);
        const bool near_ = away < 120.f;
        if (!near_) it.relNear = 0;
        else if (it.relNear == 0) it.relNear = now;
        if (near_) STREAMING::REQUEST_COLLISION_AT_COORD(at);
        if (it.kind == PROP && near_ != it.loads) {
            it.loads = near_;
            ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(it.e, near_ ? TRUE : FALSE);
        }
        float z;
        const bool loaded = yes(uint32_t(ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(it.e)));
        const bool ground = away < kRestFar - 50.f && loaded && surfaceBelow(vec(at.x, at.y, at.z + 0.5f), 300.f, it.e, &z);
        // nothing under it at all (over deep water, say): let go after a while all the same
        if (ground || (near_ && now - it.relNear > (loaded ? 3.0 : 15.0))) freeNow(it);
        return;
    }
    const bool frozen = yes(uint32_t(ENTITY::_IS_ENTITY_FROZEN(it.e))), still = yes(uint32_t(ENTITY::IS_ENTITY_STATIC(it.e)));
    if ((!frozen && !still) || it.relRetried) {
        it.rel = REL_NONE;
        if ((!frozen && !still) || it.kind != PROP || std::fabs(game::coords(it.e).z - it.relZ) > 0.05f) return;
        // it hasn't moved: lying on something is fine, hanging in the air isn't
        Vector3 mn, mx;
        float z;
        const Vector3 at = game::coords(it.e);
        const float bottom = at.z + (modelBox(it.key, &mn, &mx) ? mn.z : 0.f);
        if (!surfaceBelow(vec(at.x, at.y, bottom + 0.2f), 300.f, it.e, &z) || bottom - z < 0.3f) return;
        util::log("%s let go %.1f m up: frozen %d, static %d after waking it twice: the game holds it", it.model.c_str(), bottom - z,
                  int(frozen), int(still));
        static std::vector<uint64_t> s_told;
        if (std::find(s_told.begin(), s_told.end(), it.key) == s_told.end()) {
            s_told.push_back(it.key);
            util::notify("%s is fixed in place by the game: it can't fall", it.model.c_str());
        }
        return;
    }
    it.relRetried = true;
    if (frozen) ENTITY::FREEZE_ENTITY_POSITION(it.e, FALSE);
    wake(it);
    it.relFrames = 20;
}
void letGo(Item& it) {
    ENTITY::FREEZE_ENTITY_POSITION(it.e, TRUE);  // until there's ground under it
    it.rel = REL_WAIT;
    it.relFrames = 0;
    it.relNear = 0;
    releaseTick(it, util::now());  // at once where the map is loaded
}
// Left far behind: the ground isn't asked for around it any more, so it waits, frozen, until you're back.
void restFar(Item& it) {
    if (it.kind != PROP || it.rel != REL_NONE || it.remake || !loose(it) || it.held || it.life != MADE || !game::exists(it.e)) return;
    if (game::dist(viewPoint(), game::coords(it.e)) < kRestFar || !yes(uint32_t(ENTITY::IS_ENTITY_STATIC(it.e)))) return;
    if (it.loads) ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(it.e, FALSE);
    it.loads = false;
    ENTITY::FREEZE_ENTITY_POSITION(it.e, TRUE);
    it.rel = REL_WAIT;
    it.relFrames = 15;
    it.relNear = 0;
}
void hold(Item& it) {
    it.held = true;
    it.rel = REL_NONE;
    if (game::exists(it.e)) ENTITY::FREEZE_ENTITY_POSITION(it.e, TRUE);
}
// Everything but where it is.
void applySwitches(Item& it) {
    if (it.life != MADE || !game::exists(it.e)) return;
    if (it.ghost) ENTITY::SET_ENTITY_COLLISION(it.e, FALSE, FALSE, FALSE);
    else ENTITY::SET_ENTITY_COLLISION(it.e, it.collision ? TRUE : FALSE, TRUE, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(it.e, it.visible ? TRUE : FALSE);
    ENTITY::SET_ENTITY_INVINCIBLE(it.e, it.invincible ? TRUE : FALSE);
    ENTITY::SET_ENTITY_CAN_BE_DAMAGED(it.e, it.invincible ? FALSE : TRUE);
    it.remake = false;
    if (!loose(it) || it.held) {
        it.rel = REL_NONE;
        ENTITY::FREEZE_ENTITY_POSITION(it.e, TRUE);
        // what a script moves has to be made with physics: cars and people then feel it coming
        if (!it.script.empty() && it.kind == PROP && it.own && !it.dynamic && !it.fixedOnly) it.remake = true;
        if (!loose(it) && it.loads) {
            ENTITY::SET_ENTITY_LOAD_COLLISION_FLAG(it.e, FALSE);
            it.loads = false;
        }
    } else if (it.kind == PROP && it.own && !it.dynamic) {
        ENTITY::FREEZE_ENTITY_POSITION(it.e, TRUE);
        it.remake = true;  // made static, it could never fall: the worker makes it again with physics
    } else letGo(it);
}
void applyItem(Item& it) {
    if (it.life != MADE || !game::exists(it.e)) return;
    if (it.kind == PED && !it.act.empty()) {  // in the middle of doing something: that goes on
        if (game::dist(game::coords(it.e), it.pos) > 0.02f) ENTITY::SET_ENTITY_COORDS_NO_OFFSET(it.e, it.pos, TRUE, TRUE, FALSE, -1.0f);
        if (std::fabs(wrap180(readRot(it.e).z - it.rot.z)) > 1.f) setRot(it.e, it.rot);
        it.ped.stillAt = -100;  // if it stops now, that says nothing about freezing
    } else {
        setPos(it.e, it.pos);
        setRot(it.e, it.rot);
    }
    applySwitches(it);
}
// Something loose may have fallen or been pushed: what you do to it next starts from where it is now.
void syncPose(Item& it) {
    if (!loose(it) || it.held || it.life != MADE || !game::exists(it.e)) return;
    const Vector3 p = game::coords(it.e), r = readRot(it.e);
    if (game::dist(p, it.pos) > 0.01f) it.pos = p;
    if (std::fabs(wrap180(r.x - it.rot.x)) > 0.5f || std::fabs(wrap180(r.y - it.rot.y)) > 0.5f || std::fabs(wrap180(r.z - it.rot.z)) > 0.5f)
        it.rot = r;
}
Item asItIs(const Item& it) {
    Item c = it;
    syncPose(c);
    return c;
}

// ---- how many the game lets a script have ------------------------------------------------------------
// Build 1.0.2.1 stops a script's creates by what it owns: 98 vehicles, 120 peds (ViceHook's tests; objects: no stop seen
// at 200). Past that a create never finishes, so nothing is asked for at the limit: it waits until there's room.
struct Count { int n = 0, limit = 0; } g_count[3];
struct Preview {
    bool on = false;
    int kind = PROP;
    std::string model;
    uint64_t key = 0;
    Entity e;
    Vector3 rot;
    uint32_t gen = 0;
    bool spawning = false;
} g_pv;
void countSpawns() {
    typedef BOOL (*SpawnCountFn)(int, int*, int*);  // ViceHook 0.22.0's scriptSpawnCount: peds 0, vehicles 1
    static SpawnCountFn fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (HMODULE vh = GetModuleHandleW(L"ViceHook.dll")) fn = reinterpret_cast<SpawnCountFn>(GetProcAddress(vh, "scriptSpawnCount"));
    }
    Count c[3];
    c[VEHICLE].limit = 98;
    c[PED].limit = 120;
    for (const std::vector<Item>* list : {&g_items, &g_auto})
        for (const Item& it : *list)
            if (it.kind != PROP && it.life == MADE && game::exists(it.e)) ++c[it.kind].n;
    if (g_pv.kind != PROP && game::exists(g_pv.e)) ++c[g_pv.kind].n;
    for (int kind : {int(VEHICLE), int(PED)}) {
        int n = 0, limit = 0;
        if (fn && yes(uint32_t(fn(kind == PED ? 0 : 1, &n, &limit)))) {  // counts what other plugins' creates use up too
            c[kind].n = std::max(c[kind].n, n);
            if (limit > 0) c[kind].limit = limit;
        }
        g_count[kind] = c[kind];
    }
}
bool roomFor(int kind) { return kind == PROP || g_count[kind].n < g_count[kind].limit; }

// ---- making entities ---------------------------------------------------------------------------------
// Creation (worker fiber): the game's async create (Kerosene's way), then ViceHook's own call.
// *plain: ViceHook's call made it, and that one makes static props only.
bool create(int kind, uint64_t key, Vector3 pos, float yawDeg, bool dynamic, Entity* out, bool* plain = nullptr) {
    *out = Entity{};
    if (plain) *plain = false;
    game::loadModel(key, 4000);
    std::string why;
    const float h = yawDeg * kDeg;
    bool ok = kind == PROP      ? vspawn::object(key, pos, dynamic, out, &why)
              : kind == VEHICLE ? vspawn::vehicle(key, pos, h, out, &why)
                                : vspawn::ped(key, pos, h, out, &why);
    if (!ok && !vspawn::timedOut()) {  // one the game is still making isn't asked for again: it would be there twice
        ok = kind == PROP ? spawnObject(key, pos, out) : kind == VEHICLE ? spawnVehicle(key, pos, h, out) : spawnPed(key, pos, h, out);
        ok = ok && out->valid();
        if (plain) *plain = ok;
    }
    if (!ok || !game::exists(*out)) {
        util::log("create %s 0x%016llX failed: %s", kKindNames[kind], (unsigned long long)key, why.empty() ? "no entity" : why.c_str());
        return false;
    }
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(*out, TRUE, TRUE);
    ENTITY::SET_ENTITY_VISIBLE(*out, TRUE);  // peds come out of the async create invisible
    if (kind == PED) {
        PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(*out, TRUE);
        PED::SET_PED_KEEP_TASK(*out, TRUE);
    }
    ENTITY::FREEZE_ENTITY_POSITION(*out, TRUE);  // whoever asked for it decides when it's let go
    learnUnits(*out);
    return true;
}
bool toMake(const Item& it) { return (it.life == WAITING && roomFor(it.kind)) || (it.life == MADE && it.remake); }
Item* nextToMake() {
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list)
            if (toMake(it)) return &it;
    return nullptr;
}
// Worker: makes the next thing the maps wait for. One a job, so a preview asked for meanwhile gets its turn. The item is
// looked up again after the wait: deleted, undone or cleared since, what came is deleted.
void makeNext() {
    countSpawns();
    Item* it = nextToMake();
    if (!it) return;
    const uint32_t id = it->id, ticket = it->ticket = g_nextTicket++;
    const bool again = it->life == MADE;
    const Placed want = *it;
    const bool dynamic = want.kind == PROP && (!want.frozen || !want.script.empty());
    Entity e;
    bool plain = false;
    const bool ok = create(want.kind, want.key, want.pos, want.rot.z, dynamic, &e, &plain);
    it = anyItem(id);
    if (!it || it->ticket != ticket || (again && (!it->remake || it->life != MADE))) {  // not wanted any more
        if (ok) game::drop(e);
        return;
    }
    it->remake = false;
    if (!ok) {
        static double s_said = -100;
        const double now = util::now();
        // an autoloaded one gets a second try by itself: the start is when the game is busiest, and nobody may be looking
        const bool later = !again && !it->retried && !item(id);
        if (later) {
            it->retried = true;
            it->retryAt = now + 60.0;
        } else if (now - s_said > 4.0) {
            s_said = now;
            if (again) util::notify("%s couldn't be made again with physics", it->model.c_str());
            else util::notify("couldn't create %s: it stays on the map, Current Map > Try Again", it->model.c_str());
        }
        if (!again) it->life = NOT_MADE;
        else if (!loose(*it)) it->fixedOnly = true;
        else if (game::exists(it->e)) letGo(*it);  // wake the one that stands there, for what it's worth
        return;
    }
    if (again) game::drop(it->e);
    it->e = e;
    it->loads = false;  // that was asked for the old one
    it->life = MADE;
    it->own = true;
    it->dynamic = dynamic && !plain;
    applyItem(*it);
    if (dynamic && plain && it->remake) {  // it would come out static again: no use asking on and on
        it->remake = false;
        if (loose(*it)) letGo(*it);
        else it->fixedOnly = true;
    }
}
bool g_making = false;
void makeTick() {
    if (g_making || !nextToMake()) return;
    g_making = true;
    if (!jobs::post("make", [] { makeNext(); g_making = false; })) g_making = false;
}
void addItem(const Placed& p) {
    Item it;
    static_cast<Placed&>(it) = p;
    g_items.push_back(std::move(it));
}
// What still has no entity: failed, or gone from the world (the game took it away).
bool missing(const Item& it) { return it.life == NOT_MADE || (it.life == MADE && !game::exists(it.e)); }
size_t g_missing = 0, g_queued = 0, g_noRoom = 0;  // counted twice a second
size_t retryMissing() {
    size_t n = 0;
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list)
            if (missing(it)) {
                Item fresh;
                static_cast<Placed&>(fresh) = it;
                it = fresh;
                ++n;
            }
    return n;
}
void countTick(double now) {
    static double s_next = 0;
    if (now < s_next) return;
    s_next = now + 0.5;
    countSpawns();
    g_missing = g_queued = 0;
    size_t noRoom = 0;
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list) {
            restFar(it);
            if (it.life == NOT_MADE && it.retryAt > 0 && now >= it.retryAt) {
                it.retryAt = 0;
                it.life = WAITING;
            }
            if (missing(it)) ++g_missing;
            else if (toMake(it)) ++g_queued;
            else if (it.life == WAITING) ++noRoom;
        }
    static bool s_warned[3] = {};
    for (int kind : {int(VEHICLE), int(PED)}) {
        const Count& c = g_count[kind];
        const bool close = c.n >= c.limit - 10;
        if (close && !s_warned[kind] && c.n < c.limit)
            util::notify("%d of %d %ss: the game stops there, only %d more fit", c.n, c.limit, kKindNames[kind], c.limit - c.n);
        if (close || c.n < c.limit - 15) s_warned[kind] = close;
    }
    if (noRoom && !g_noRoom)
        util::notify("the game's limit is reached: %zu wait on the map until something is deleted (they are saved)", noRoom);
    g_noRoom = noRoom;
}

// ============================================================================================
//  undo and redo
// ============================================================================================
// One step: for each thing it touched, how it was before and after (or that it wasn't there), and the world objects it
// hid or showed again. Undo puts the before back, redo the after.
struct Change {
    uint32_t id = 0;
    bool had = false, has = false;  // it was on the map before / is after
    Placed before, after;
    bool taken = false;             // this step took one of the game's own over
    Entity world;                   // ... this one, given back by undo
    bool own = false, dynamic = false;  // made by the editor after all (an autoloaded map's, or a copy of a deleted one)
    bool fromAuto = false;          // it was an autoloaded map's: undo gives it back to that, as it was there
    uint32_t autoGen = 0;           // ... unless the autoloaded maps were taken out since
    Placed autoAs;
};
struct HideChange { Hide hide; bool added = true; };
struct Op {
    std::string what;
    std::vector<Change> items;
    std::vector<HideChange> hides;
};
std::vector<Op> g_undo, g_redo;
uint32_t g_autoGen = 0;           // goes up when the autoloaded maps are unloaded
Op g_mod;                         // the move or turn going on now
std::vector<uint32_t> g_modIds;
bool g_modOpen = false;
double g_modLast = 0;
std::vector<uint32_t> g_sel;
bool g_dragging = false;
bool g_dragStill = false;  // the open step is a drag that hasn't moved anything yet
void dragEnd();
void selectMapRow();
bool g_keysWait = false;          // the list selected an item by itself: moving keys held since before that don't touch it

bool sameVec(Vector3 a, Vector3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool same(const Placed& a, const Placed& b) {
    return sameVec(a.pos, b.pos) && sameVec(a.rot, b.rot) && a.frozen == b.frozen && a.collision == b.collision &&
           a.visible == b.visible && a.invincible == b.invincible && a.script == b.script && a.args == b.args && a.group == b.group &&
           a.act == b.act && a.team == b.team && a.weapon == b.weapon;
}
void record(Op op) {
    if (op.items.empty() && op.hides.empty()) return;
    g_undo.push_back(std::move(op));
    if (g_undo.size() > 200) g_undo.erase(g_undo.begin());
    g_redo.clear();
    g_dirty = true;
}
void commitMod() {
    g_dragStill = false;
    if (!g_modOpen) return;
    g_modOpen = false;
    Op op = std::move(g_mod);
    g_mod = Op{};
    for (size_t i = 0; i < op.items.size();) {
        Change& c = op.items[i];
        const Item* it = item(c.id);
        if (it) c.after = *it;
        if (!it || same(c.before, c.after)) op.items.erase(op.items.begin() + long(i));
        else ++i;
    }
    record(std::move(op));
}
// The step is done: what was held for it is let go again (but not in the middle of a drag).
void endMod() {
    commitMod();
    if (g_dragging) return;
    for (Item& it : g_items)
        if (it.held) {
            it.held = false;
            applySwitches(it);
        }
}
// Before the selection is changed. Changes that follow within a moment are one step.
void beginMod(double now, const char* what = "change") {
    g_modLast = now;
    g_dragStill = false;
    if (g_modOpen && g_modIds == g_sel) return;
    endMod();
    g_mod = Op{};
    g_mod.what = what;
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) {
            Change c;
            c.id = id;
            c.had = c.has = true;
            c.before = *it;
            g_mod.items.push_back(std::move(c));
            syncPose(*it);
            if (loose(*it)) hold(*it);
        }
    g_modIds = g_sel;
    g_modOpen = !g_mod.items.empty();
}
// A step in which nothing was done after all (a long click): as if it had never begun.
void cancelMod() {
    if (!g_modOpen) return;
    for (const Change& c : g_mod.items)
        if (Item* it = item(c.id)) static_cast<Placed&>(*it) = c.before;
    g_mod = Op{};
    g_modOpen = false;
}
template <class F> void editSelection(const char* what, F f) {
    endMod();
    beginMod(util::now(), what);
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) { f(*it); applyItem(*it); }
    endMod();
}
// After its Placed was changed. Something loose that wasn't moved by it stays where it lies (its saved place is still where
// it was put); one that gets its collision back may be under the ground by now, so it's put back.
void applyChange(Item& it, const Placed& was) {
    // a side or a weapon can't be taken off a ped again cleanly: another one is made in its place
    if (it.kind == PED && it.life == MADE && ((was.weapon && was.weapon != it.weapon) || (was.team && !it.team))) {
        game::drop(it.e);
        Item fresh;
        static_cast<Placed&>(fresh) = it;
        it = fresh;
        return;
    }
    if (it.kind == PED && was.act != it.act) return applyItem(it);  // it does it where you put it, not where it has walked to
    const bool lies = loose(was) && loose(it) && sameVec(was.pos, it.pos) && sameVec(was.rot, it.rot) && (was.collision || !it.collision);
    if (lies) applySwitches(it);
    else applyItem(it);
}
// Collision, Visible, Invincible and Frozen off: nothing is moved, so the place it's saved with stays too.
template <class F> void changeThese(const char* what, const std::vector<uint32_t>& ids, F f) {
    if (g_dragging) dragEnd();
    endMod();
    Op op;
    op.what = what;
    for (uint32_t id : ids)
        if (Item* it = item(id)) {
            Change c;
            c.id = id;
            c.had = c.has = true;
            c.before = *it;
            f(*it);
            if (same(c.before, *it)) continue;
            c.after = *it;
            applyChange(*it, c.before);
            op.items.push_back(std::move(c));
        }
    // the same setting turned on and on is one step
    static double s_last = 0;
    const double now = util::now();
    const bool on = now - s_last < 1.5 && op.what == "setting" && g_redo.empty() && !g_undo.empty() && g_undo.back().what == op.what &&
                    !op.items.empty() && g_undo.back().items.size() == op.items.size();
    s_last = now;
    bool all = on;
    for (size_t i = 0; all && i < op.items.size(); ++i) all = g_undo.back().items[i].id == op.items[i].id;
    if (!all) return record(std::move(op));
    for (size_t i = 0; i < op.items.size(); ++i) g_undo.back().items[i].after = op.items[i].after;
    g_dirty = true;
}
template <class F> void switchSelection(const char* what, F f) { changeThese(what, std::vector<uint32_t>(g_sel), f); }
void recordAdded(const char* what, const std::vector<Placed>& added) {
    Op op;
    op.what = what;
    for (const Placed& p : added) {
        Change c;
        c.id = p.id;
        c.has = true;
        c.after = p;
        op.items.push_back(std::move(c));
    }
    record(std::move(op));
}
void unlist(uint32_t id) {  // off the map and the selection; its entity isn't touched
    g_items.erase(std::remove_if(g_items.begin(), g_items.end(), [id](const Item& x) { return x.id == id; }), g_items.end());
    g_sel.erase(std::remove(g_sel.begin(), g_sel.end(), id), g_sel.end());
}
void removeItem(uint32_t id) {
    if (Item* it = item(id)) game::drop(it->e);
    unlist(id);
}
constexpr float kTakeHideRadius = 0.3f;
void hideNow(const Hide& h) {
    if (h.gamesOnly) vh::invoke<void>(kCreateModelHideGames, h.pos, h.radius, h.key, TRUE);
    else vh::invoke<void>(kCreateModelHide, h.pos, h.radius, h.key, TRUE, TRUE);
}
void hideOn(const Hide& h) {
    hideNow(h);
    g_hides.push_back(h);
}
void hideOff(const Hide& h) {
    for (size_t i = g_hides.size(); i-- > 0;) {
        const Hide& x = g_hides[i];
        if (x.key != h.key || x.radius != h.radius || game::dist(x.pos, h.pos) >= 0.01f) continue;
        vh::invoke<void>(kRemoveModelHide, x.pos, x.radius, x.key, FALSE);
        g_hides.erase(g_hides.begin() + long(i));
        return;
    }
}
void deleteItems(std::vector<uint32_t> ids) {
    if (g_dragging) dragEnd();
    endMod();
    Op op;
    op.what = "delete";
    for (uint32_t id : ids)
        if (Item* it = item(id)) {
            Change c;
            c.id = id;
            c.had = true;
            c.before = *it;
            op.items.push_back(std::move(c));
            if (it->fromWorld && it->kind == PROP) {  // or the game puts its own back
                Hide h;
                h.key = it->key;
                h.model = it->model;
                h.pos = it->origin;
                h.radius = kTakeHideRadius;
                hideOn(h);
                op.hides.push_back({h, true});
            }
        }
    for (uint32_t id : ids) removeItem(id);
    record(std::move(op));
}
// One of the game's own (or an autoloaded map's) becomes (again) a map item, or is given back where it was.
void adopt(Change& c) {
    const Placed& p = c.after;
    bool loads = false, fixedOnly = false;
    people::State ped;
    for (size_t i = 0; i < g_auto.size(); ++i) {
        const Item& x = g_auto[i];
        if (c.fromAuto ? x.id != c.autoAs.id : x.life != MADE || x.e != c.world) continue;
        c.fromAuto = true;
        c.autoGen = g_autoGen;
        c.autoAs = x;
        c.world = x.e;  // it may have been made again since
        c.own = x.own;
        c.dynamic = x.dynamic;
        loads = x.loads;
        fixedOnly = x.fixedOnly;
        ped = x.ped;
        g_auto.erase(g_auto.begin() + long(i));
        break;
    }
    if (!game::exists(c.world)) return addItem(p);  // gone since it was given back: the editor makes its own
    const Entity w = c.world;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(w, TRUE, TRUE);
    if (p.kind == PED) {
        PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(w, TRUE);
        PED::SET_PED_KEEP_TASK(w, TRUE);
    }
    learnUnits(w);
    Item it;
    static_cast<Placed&>(it) = p;
    it.e = w;
    it.life = MADE;
    it.own = c.own;
    it.dynamic = c.dynamic;
    it.loads = loads;
    it.ped = ped;
    it.fixedOnly = fixedOnly;
    if (c.fromAuto && loose(it)) applySwitches(it);  // loose: it stays where it lies
    else applyItem(it);
    g_items.push_back(std::move(it));
}
void giveBack(Change& c) {
    Item* it = item(c.id);
    if (!it) return;
    const Entity e = it->e;
    const bool there = it->life == MADE && game::exists(e);
    c.world = there ? e : Entity{};
    c.own = there && it->own;
    c.dynamic = there && it->dynamic;
    if (c.fromAuto) {
        if (c.autoGen != g_autoGen) {  // its map isn't there any more
            c.world = Entity{};
            return removeItem(c.id);
        }
        Item x;
        static_cast<Placed&>(x) = c.autoAs;
        if (there) {
            x.e = e;
            x.life = MADE;
            x.own = it->own;
            x.dynamic = it->dynamic;
            x.loads = it->loads;
            x.ped = it->ped;
            x.fixedOnly = it->fixedOnly;
        }
        unlist(c.id);
        applyItem(x);
        g_auto.push_back(std::move(x));
        return;
    }
    if (there) {
        setPos(e, it->origin);
        setRot(e, c.after.rot);
        ENTITY::FREEZE_ENTITY_POSITION(e, FALSE);
        ENTITY::SET_ENTITY_INVINCIBLE(e, FALSE);
        ENTITY::SET_ENTITY_CAN_BE_DAMAGED(e, TRUE);
        if (it->kind == PED) PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, FALSE);
        if (it->kind != PROP || it->own) {  // the game's to clean up again: kept, it would count against the limit
            Entity ref = e;
            ENTITY::SET_ENTITY_AS_NO_LONGER_NEEDED(reinterpret_cast<Any>(&ref));
        }
    }
    unlist(c.id);
}
void putTo(Change& c, bool forward) {
    const Placed& p = forward ? c.after : c.before;
    Item* it = item(c.id);
    if (!(forward ? c.has : c.had)) {
        if (c.taken) giveBack(c);
        else if (it) removeItem(c.id);
    } else if (it) {
        const Placed was = *it;
        static_cast<Placed&>(*it) = p;
        applyChange(*it, was);
    } else if (!(forward ? c.had : c.has)) {  // the step before had it off the map: it comes (back)
        if (c.taken) adopt(c);
        else addItem(p);
    }
}
bool g_dragBlocked = false;  // undone in the middle of a drag: the button has to come up first
void step(bool redo) {
    if (g_dragging) { dragEnd(); g_dragBlocked = true; }
    endMod();
    std::vector<Op>& from = redo ? g_redo : g_undo;
    std::vector<Op>& to = redo ? g_undo : g_redo;
    if (from.empty()) return util::notify(redo ? "nothing to redo" : "nothing to undo");
    if (!redo)
        for (const Change& c : from.back().items)
            if (const Item* it = c.taken && !c.fromAuto ? item(c.id) : nullptr)
                if (it->life == WAITING && roomFor(it->kind))  // deleted and brought back just now: there's nothing to give back yet
                    return util::notify("%s is still being made: undo again in a moment", it->model.c_str());
    Op op = std::move(from.back());
    from.pop_back();
    for (const HideChange& h : op.hides) {
        if (h.added == redo) hideOn(h.hide);
        else hideOff(h.hide);
    }
    for (Change& c : op.items) putTo(c, redo);
    util::notify("%s: %s (%zu)", redo ? "redo" : "undo", op.what.c_str(), op.items.size() + op.hides.size());
    to.push_back(std::move(op));
    g_dirty = true;
}
void undo() { step(false); }
void redo() { step(true); }

// ============================================================================================
//  camera
// ============================================================================================
enum CamMode { CAM_OFF, CAM_SCRIPT, CAM_NOCLIP };
CamMode g_camMode = CAM_OFF;
int g_cam = -1;
std::vector<uint32_t> g_camHashes;
size_t g_camNext = 0;
bool g_camVerified = false;
double g_camVerifyAt = 0;
Vector3 g_camPos, g_playerStart, g_lastGpRot;
bool g_haveGpRot = false;
float g_yaw = 0, g_pitch = 0;

Vector3 camFwd() {
    const float y = g_yaw * kDeg, p = g_pitch * kDeg;
    return vec(-std::sin(y) * std::cos(p), std::cos(y) * std::cos(p), std::sin(p));
}
Vector3 camRight() { return vec(std::cos(g_yaw * kDeg), std::sin(g_yaw * kDeg), 0.f); }
Vector3 camPos() { return g_camMode == CAM_NOCLIP ? CAM::GET_GAMEPLAY_CAM_COORD() : g_camPos; }
Vector3 viewPoint() { return g_on && g_camMode != CAM_OFF ? camPos() : game::coords(game::me()); }
Vector3 camDir() {
    if (g_camMode == CAM_NOCLIP) {
        const Vector3 r = CAM::GET_GAMEPLAY_CAM_ROT(2);
        const float y = g_camDegrees ? r.z * kDeg : r.z, p = g_camDegrees ? r.x * kDeg : r.x;
        return vec(-std::sin(y) * std::cos(p), std::cos(y) * std::cos(p), std::sin(p));
    }
    return camFwd();
}

void applyCam() {
    if (g_camMode != CAM_SCRIPT || g_cam < 0) return;
    CAM::SET_CAM_COORD(g_cam, g_camPos, FALSE);
    CAM::SET_CAM_ROT(g_cam, vec(degToCam(g_pitch), 0.f, degToCam(g_yaw)), 2, FALSE);
    CAM::SET_CAM_FOV(g_cam, g_fov);
}
bool tryNextCam() {
    while (g_camNext < g_camHashes.size()) {
        const uint32_t h = g_camHashes[g_camNext++];
        const int cam = CAM::CREATE_CAMERA(h, FALSE);
        if (cam < 0) continue;
        g_cam = cam;
        CAM::SET_CAM_ACTIVE(g_cam, TRUE);
        applyCam();
        CAM::RENDER_SCRIPT_CAMS(TRUE, FALSE, 0, TRUE, FALSE, 0);
        g_camVerifyAt = util::now() + 0.4;
        g_camVerified = false;
        util::log("camera: trying type 0x%08X", h);
        return true;
    }
    return false;
}
void destroyCam() {
    if (g_cam >= 0) {
        CAM::SET_CAM_ACTIVE(g_cam, FALSE);
        CAM::DESTROY_CAM(g_cam, FALSE);
    }
    g_cam = -1;
    CAM::RENDER_SCRIPT_CAMS(FALSE, FALSE, 0, TRUE, FALSE, 0);
}
void startCam() {
    const Ped p = game::me();
    g_playerStart = game::coords(p);
    g_camPos = CAM::GET_GAMEPLAY_CAM_COORD();
    const Vector3 gr = CAM::GET_GAMEPLAY_CAM_ROT(2);
    g_yaw = camToDeg(gr.z);
    g_pitch = camToDeg(gr.x);
    g_haveGpRot = false;
    g_camHashes = {0x019286A9u, util::joaat("DEFAULT_SCRIPTED_CAMERA"), util::joaat("DEFAULT_SCRIPTED_FLY_CAMERA")};
    g_camNext = 0;
    g_camMode = CAM_SCRIPT;
    if (!tryNextCam()) g_camMode = CAM_NOCLIP;
}
void stopCam() {
    const Ped p = game::me();
    if (g_camMode == CAM_SCRIPT) destroyCam();
    STREAMING::CLEAR_FOCUS();
    if (g_camMode == CAM_NOCLIP && p.valid()) ENTITY::SET_ENTITY_COORDS(p, g_playerStart, FALSE, FALSE, FALSE, FALSE, -1.0f);
    g_camMode = CAM_OFF;
}
// Ctrl and LT fly down, and are part of undo, redo and save too: what they moved the camera just before is taken back.
double g_ltAt = 0;
float g_ltMoved = 0;      // how far LT has flown down since it went down
bool g_ltWas = false, g_ltUsed = false;
void padChordUsed(double now) {
    if (g_ltWas && !g_ltUsed && now - g_ltAt < 1.0) g_camPos.z += g_ltMoved;
    g_ltUsed = true;
}
void moveCam(float dt, bool menuArrows) {
    float mdx = 0, mdy = 0;
    if (ui::mouseMoved(&mdx, &mdy)) {
        // mouse look from raw input: 0.05 degrees a mouse count at sensitivity 1 (40 degrees an inch at 800 dpi)
        g_yaw -= mdx * 0.05f * g_mouseSens;
        g_pitch -= mdy * 0.05f * g_mouseSens * (g_invertY ? -1.f : 1.f);
        g_haveGpRot = false;
    } else {
        // no hook: follow the gameplay camera's rotation changes (works only where it keeps turning)
        const Vector3 gr = CAM::GET_GAMEPLAY_CAM_ROT(2);
        if (g_haveGpRot) {
            g_yaw += wrap180(camToDeg(gr.z) - camToDeg(g_lastGpRot.z));
            g_pitch += camToDeg(gr.x) - camToDeg(g_lastGpRot.x);
        }
        g_lastGpRot = gr;
        g_haveGpRot = true;
    }
    // controller: right stick looks
    g_yaw -= ui::padRX() * 130.f * g_mouseSens * dt;
    g_pitch += ui::padRY() * 90.f * g_mouseSens * dt * (g_invertY ? -1.f : 1.f);
    if (!menuArrows) {
        const float turn = 90.f * dt;
        if (ui::keyDown(VK_LEFT)) g_yaw += turn;
        if (ui::keyDown(VK_RIGHT)) g_yaw -= turn;
        if (ui::keyDown(VK_UP)) g_pitch += turn;
        if (ui::keyDown(VK_DOWN)) g_pitch -= turn;
    }
    g_yaw = wrap180(g_yaw);
    g_pitch = std::max(-89.f, std::min(89.f, g_pitch));
    float fwd = 0, side = 0, up = 0;
    fwd += (ui::keyDown('W') ? 1.f : 0.f) - (ui::keyDown('S') ? 1.f : 0.f);
    side += (ui::keyDown('D') ? 1.f : 0.f) - (ui::keyDown('A') ? 1.f : 0.f);
    static float s_ctrl = 0;        // how long Ctrl has been down
    static bool s_ctrlUsed = false;  // ... for a shortcut
    static float s_ctrlMoved = 0;    // how far it has flown down since
    if (!ui::keyDown(VK_CONTROL)) {
        s_ctrl = s_ctrlMoved = 0;
        s_ctrlUsed = false;
    } else {
        s_ctrl += dt;
        if (ui::keyDown('Z') || ui::keyDown('Y') || ui::keyDown('S')) {
            if (!s_ctrlUsed && s_ctrl < 1.f) g_camPos.z += s_ctrlMoved;
            s_ctrlUsed = true;
            fwd = 0;
        }
    }
    const bool ctrlDown = s_ctrl > 0.25f && !s_ctrlUsed;
    up += ((ui::keyDown(VK_SPACE) || ui::keyDown('E')) ? 1.f : 0.f) - ((ctrlDown || ui::keyDown('Q')) ? 1.f : 0.f);
    // controller: left stick flies, RT up, LT down, L3 switches fast flying
    fwd += ui::padLY();
    side += ui::padLX();
    const bool lt = ui::padLT() > 0.f;
    if (!lt) g_ltUsed = false;
    else if (!g_ltWas) {
        g_ltAt = util::now();
        g_ltMoved = 0;
    }
    g_ltWas = lt;
    up += ui::padRT() - (g_ltUsed ? 0.f : ui::padLT());
    const float mult = (ui::keyDown(VK_SHIFT) || g_padFast ? 4.f : 1.f) * (ui::keyDown(VK_MENU) ? 0.2f : 1.f);
    const float v = 12.f * g_camSpeed * mult * dt;
    if (ctrlDown && !ui::keyDown('Q')) s_ctrlMoved += v;
    if (lt && !g_ltUsed) g_ltMoved += ui::padLT() * v;
    const Vector3 f = camFwd(), r = camRight();
    g_camPos.x += (f.x * fwd + r.x * side) * v;
    g_camPos.y += (f.y * fwd + r.y * side) * v;
    g_camPos.z += (f.z * fwd + up) * v;
}

// ============================================================================================
//  picking
// ============================================================================================
bool g_hitOk = false, g_hitWater = false;
Vector3 g_hit, g_hitNormal;
Entity g_hitEnt;
uint32_t g_hoverId = 0;
Entity g_hoverWorld;

// Where the crosshair meets the water, if that's before anything solid (the shape test isn't known to see water).
bool waterHit(Vector3 from, Vector3 d, Vector3* out) {
    if (!g_onWater || d.z > -0.01f) return false;
    float z;
    Vector3 p = g_hitOk ? g_hit : from;
    if (!game::water(p.x, p.y, from.z, false, &z)) {  // none there: farther along, from a shore out over the sea
        const float end = g_hitOk ? game::dist(from, g_hit) : 400.f;
        bool any = false;
        for (float t : {-from.z / d.z, 25.f, 60.f, 120.f, 200.f, 300.f, 400.f}) {  // first where it meets sea level
            if (t <= 0.f || t > end) continue;
            if (game::water(from.x + d.x * t, from.y + d.y * t, from.z, false, &z)) { any = true; break; }
        }
        if (!any) return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (from.z < z + 0.05f) return false;  // the camera is under it
        const float t = (z - from.z) / d.z;
        if (t > 400.f) return false;
        p = vec(from.x + d.x * t, from.y + d.y * t, z);
        float there;
        if (!game::water(p.x, p.y, from.z, false, &there)) return false;
        if (std::fabs(there - z) < 0.02f) {
            if (g_hitOk && game::dist(from, p) > game::dist(from, g_hit) - 0.02f) return false;
            *out = p;
            return true;
        }
        z = there;
    }
    return false;
}

void ray(const Entity& ignore) {
    const Vector3 from = camPos(), d = camDir();
    const Vector3 to = vec(from.x + d.x * 400.f, from.y + d.y * 400.f, from.z + d.z * 400.f);
    const int h = SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(from, to, -1, ignore.valid() ? ignore : game::me(), 7);
    alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, ent[2] = {};
    const uint32_t st = vh::invoke<uint32_t>(0xAEF704E212175383ull, h, hit, end, normal, ent, FALSE);  // GET_SHAPE_TEST_RESULT
    g_hitOk = st == 2 && (hit[0] & 0xFF);
    g_hitEnt = Entity{};
    if (g_hitOk) {
        memcpy(&g_hit, end, sizeof(Vector3));
        memcpy(&g_hitNormal, normal, sizeof(Vector3));
        g_hitEnt.a = ent[0];
        g_hitEnt.b = ent[1];
        if (!std::isfinite(g_hit.x)) g_hitOk = false;
    }
    const float solidT = g_hitOk ? game::dist(from, g_hit) + 0.35f : 400.f;
    const Entity solid = g_hitEnt;  // what's under water can still be picked from above it
    Vector3 wet;
    g_hitWater = waterHit(from, d, &wet);
    if (g_hitWater) {
        g_hit = wet;
        g_hitNormal = vec(0, 0, 1);
        g_hitOk = true;
        g_hitEnt = Entity{};
    }
    if (!g_hitOk) {
        g_hit = vec(from.x + d.x * 15.f, from.y + d.y * 15.f, from.z + d.z * 15.f);
        g_hitNormal = vec(0, 0, 1);
    }
    g_hoverId = 0;
    g_hoverWorld = Entity{};
    // Your items: the crosshair ray against each item's own box (in the entity's axes), not the shape test's entity,
    // so items with collision off, invisible ones and peds are found too.
    float bestT = 1e9f;
    for (const Item& it : g_items) {
        if (it.e.valid() && it.e == ignore) continue;
        if (g_dragging && std::find(g_sel.begin(), g_sel.end(), it.id) != g_sel.end()) continue;
        const Vector3 o = game::exists(it.e) ? game::coords(it.e) : it.pos;  // one not made (yet) is picked by its place
        if (game::dist(o, from) > 400.f) continue;
        Vector3 mn, mx;
        if (!modelBox(it.key, &mn, &mx)) { mn = vec(-0.5f, -0.5f, -0.5f); mx = vec(0.5f, 0.5f, 0.5f); }
        const Vector3 ax[3] = {worldOf(it, vec(1, 0, 0)), worldOf(it, vec(0, 1, 0)), worldOf(it, vec(0, 0, 1))};
        const float lo[3] = {mn.x - 0.05f, mn.y - 0.05f, mn.z - 0.05f}, hi[3] = {mx.x + 0.05f, mx.y + 0.05f, mx.z + 0.05f};
        float t0 = 0.f, t1 = std::min(solidT, bestT);
        bool hitBox = true;
        for (int k = 0; k < 3 && hitBox; ++k) {
            const Vector3 a = vec(ax[k].x - o.x, ax[k].y - o.y, ax[k].z - o.z);
            const float p = (from.x - o.x) * a.x + (from.y - o.y) * a.y + (from.z - o.z) * a.z;
            const float dd = d.x * a.x + d.y * a.y + d.z * a.z;
            if (std::fabs(dd) < 1e-6f) { if (p < lo[k] || p > hi[k]) hitBox = false; continue; }
            float ta = (lo[k] - p) / dd, tb = (hi[k] - p) / dd;
            if (ta > tb) std::swap(ta, tb);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tb);
            if (t0 > t1) hitBox = false;
        }
        if (hitBox && t0 < bestT) { bestT = t0; g_hoverId = it.id; }
    }
    if (!g_hoverId && g_hitOk && game::exists(solid) && solid != game::me() && !itemOf(solid)) g_hoverWorld = solid;
}

float snapGrid(float v) {
    const float g = kGrid[g_gridIdx];
    return g > 0.f ? std::round(v / g) * g : v;
}
float snapAngle(float a) {
    const float g = kAngle[g_angleIdx];
    return g > 0.f ? std::round(a / g) * g : a;
}
// Where an entity of model `key` stands on the crosshair point: its bottom on the surface.
Vector3 standAt(uint64_t key, Vector3 at) {
    Vector3 mn, mx;
    Vector3 p = vec(snapGrid(at.x), snapGrid(at.y), at.z);
    if (g_surfaceSnap && g_hitOk && modelBox(key, &mn, &mx)) p.z = at.z - mn.z;
    return p;
}

// ============================================================================================
//  sticking one thing to another
// ============================================================================================
// Against the nearest of your items: turned the way that one is (to the nearest quarter turn), its side flush on that one's
// side, and its edges in line where they nearly are. In that one's own axes, so it works on tilted and turned ones too.
bool stick(uint64_t key, Vector3 pos, Vector3 rot, const std::vector<uint32_t>& not_, float reach, bool turn, Vector3* outPos, Vector3* outRot,
           std::string* to) {
    Vector3 amn, amx;
    if (!modelBox(key, &amn, &amx)) return false;
    float best = reach, farAway = 0;
    bool found = false, bestLast = false, stands = false, farFound = false;
    Vector3 farPos, farRot;
    std::string farTo;
    for (int pass = 0; pass < 2; ++pass)  // first: does it stand on one of them?
    for (const Item& b : g_items) {
        if (b.kind == PED || std::find(not_.begin(), not_.end(), b.id) != not_.end() || game::dist(b.pos, pos) > 150.f) continue;
        Vector3 bmn, bmx;
        if (!modelBox(b.key, &bmn, &bmx)) continue;
        const Item bi = asItIs(b);
        const script::Pose at{bi.pos, bi.rot};
        Vector3 r = rot;
        if (turn) {
            float closest = 1e9f;
            for (int q = 0; q < 4; ++q) {
                const Vector3 t = script::turnedIn(bi.rot, 90.f * float(q));
                const float off = std::fabs(wrap180(t.z - rot.z));
                if (off < closest - 0.01f) { closest = off; r = t; }
            }
        }
        // its box as it would stand, in b's axes
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
        for (int i = 0; i < 8; ++i) {
            const Vector3 w = script::placeIn({pos, r}, vec(i & 1 ? amx.x : amn.x, i & 2 ? amx.y : amn.y, i & 4 ? amx.z : amn.z));
            const Vector3 l = script::localIn(at, w);
            const float v[3] = {l.x, l.y, l.z};
            for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[k]); hi[k] = std::max(hi[k], v[k]); }
        }
        const float blo[3] = {bmn.x, bmn.y, bmn.z}, bhi[3] = {bmx.x, bmx.y, bmx.z};
        int ax = 0;
        float gap[3], far2 = 0;
        for (int k = 0; k < 3; ++k) {
            gap[k] = std::max(lo[k] - bhi[k], blo[k] - hi[k]);  // below 0: they overlap along it
            if (gap[k] > gap[ax]) ax = k;
            if (gap[k] > 0) far2 += gap[k] * gap[k];
        }
        float shift[3] = {};
        for (int k = 0; k < 3; ++k) {
            const float a = blo[k] - lo[k], c = bhi[k] - hi[k], m = (a + c) * 0.5f;  // in line at one edge, the other, the middle
            if (k == ax) {
                shift[k] = lo[k] + hi[k] >= blo[k] + bhi[k] ? bhi[k] - lo[k] : blo[k] - hi[k];
                continue;
            }
            float s = a;
            if (std::fabs(c) < std::fabs(s) - 0.001f) s = c;
            if (std::fabs(m) < std::fabs(s) - 0.001f) s = m;
            if (std::fabs(s) <= std::max(0.4f, (hi[k] - lo[k]) * 0.3f)) shift[k] = s;
        }
        // what it stands on (and the piece of floor beside that), or is stuck to already, is nearest and says nothing:
        // another one goes first, and doesn't push it down into the floor
        const Vector3 up = script::localIn({vec(0, 0, 0), bi.rot}, vec(0, 0, 1));
        const float upv[3] = {up.x, up.y, up.z};
        int uk = 2;
        for (int k = 0; k < 2; ++k)
            if (std::fabs(upv[k]) > std::fabs(upv[uk])) uk = k;
        const bool level = std::fabs(upv[uk]) > 0.9f && std::fabs(upv[uk] > 0 ? lo[uk] - bhi[uk] : blo[uk] - hi[uk]) < 0.02f;
        if (pass == 0) {
            stands = stands || (level && ax == uk);
            continue;
        }
        if (stands && ax != uk && std::fabs(upv[uk]) > 0.9f) shift[uk] = 0;
        const Vector3 o = script::placeIn({vec(0, 0, 0), bi.rot}, vec(shift[0], shift[1], shift[2]));
        const float away = std::sqrt(far2);
        const bool there = game::dist(o, vec(0, 0, 0)) < 0.003f && std::fabs(wrap180(r.z - rot.z)) < 0.1f;
        const bool last = level || there;
        if (away > reach || (found && (last != bestLast ? last : away >= best - 0.0005f))) continue;
        if (!last && away > 3.f) { if (!farFound || away < farAway) { farFound = true; farAway = away; farPos = vec(pos.x + o.x, pos.y + o.y, pos.z + o.z); farRot = r; farTo = b.model; } continue; }
        bestLast = last;
        *outPos = vec(pos.x + o.x, pos.y + o.y, pos.z + o.z);
        *outRot = r;
        if (to) *to = b.model;
        best = away;
        found = true;
    }
    if (farFound && !stands && !found) {  // more than 3 m off: only when there's nothing nearer
        *outPos = farPos;
        *outRot = farRot;
        if (to) *to = farTo;
        return true;
    }
    return found;
}

// ============================================================================================
//  placement preview
// ============================================================================================
Vector3 g_pvRot;
Placed g_pvKeep;             // a copy brings what the other one does along: its script, its side...
bool g_pvHas = false;
void endPreview() {
    g_pvHas = false;
    if (game::exists(g_pv.e)) game::drop(g_pv.e);
    g_pv.e = Entity{};
    g_pv.on = false;
    g_pv.spawning = false;
    ++g_pv.gen;
}
bool roomNow(int kind) {  // counted now; says so when there's none
    countSpawns();
    if (roomFor(kind)) return true;
    static double s_said = -100;
    if (util::now() - s_said > 5.0) {
        s_said = util::now();
        util::notify("no more %ss fit: the game stops at %d. Delete some first", kKindNames[kind], g_count[kind].limit);
    }
    return false;
}
void startPreview(int kind, const std::string& model, uint64_t key, Vector3 rot) {
    if (g_pv.on && g_pv.key == key && (game::exists(g_pv.e) || g_pv.spawning)) { g_pv.rot = rot; return; }
    endPreview();
    if (!roomNow(kind)) return;
    g_pv.on = true;
    g_pv.kind = kind;
    g_pv.model = model;
    g_pv.key = key;
    g_pv.rot = rot;
    g_pvRot = rot;
    g_pv.spawning = true;
    const uint32_t gen = ++g_pv.gen;
    const Vector3 at = g_hit;
    const bool queued = jobs::post("preview", [gen, kind, key, at, rot]() {
        if (gen != g_pv.gen) return;  // another model was picked since
        if (!roomNow(kind)) { g_pv.on = g_pv.spawning = false; return; }  // the last place was taken while this waited its turn
        Entity e;
        const bool ok = create(kind, key, at, rot.z, false, &e);
        if (gen != g_pv.gen) { if (ok) game::drop(e); return; }
        g_pv.spawning = false;
        if (!ok) { util::notify("this model didn't load: %s", g_pv.model.c_str()); g_pv.on = false; return; }
        g_pv.e = e;
        ENTITY::SET_ENTITY_COLLISION(e, FALSE, FALSE, FALSE);
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        ENTITY::SET_ENTITY_ALPHA(e, 170, FALSE);
        ENTITY::SET_ENTITY_INVINCIBLE(e, TRUE);
    });
    if (!queued) g_pv.on = g_pv.spawning = false;
}
void startPlacing(const CatModel& m) {
    g_sel.clear();
    g_pvHas = false;
    startPreview(m.kind, m.name, m.key, vec(0, 0, snapAngle(g_pv.on ? g_pv.rot.z : wrap180(g_yaw + 180.f))));
    addRecent(m.name);
}
// Click: the preview becomes a map item where it stands, and a new preview of the same model follows the crosshair.
void placePreview() {
    if (!game::exists(g_pv.e)) return;
    endMod();
    Item it;
    it.id = newId();
    it.kind = g_pv.kind;
    it.model = g_pv.model;
    it.key = g_pv.key;
    it.pos = game::coords(g_pv.e);
    it.rot = g_pvRot;  // as it stands there (the magnet may have turned it)
    it.invincible = g_pv.kind != PROP;
    const bool keeps = g_pvHas;
    if (keeps) {
        it.script = g_pvKeep.script;
        it.args = g_pvKeep.args;
        it.act = g_pvKeep.act;
        it.team = g_pvKeep.team;
        it.weapon = g_pvKeep.weapon;
        if (!it.act.empty() || it.team) {
            it.frozen = g_pvKeep.frozen;
            it.invincible = g_pvKeep.invincible;
        }
    }
    it.e = g_pv.e;
    it.life = MADE;
    it.own = true;
    ENTITY::RESET_ENTITY_ALPHA(it.e);
    applyItem(it);
    g_items.push_back(it);
    recordAdded("place", {it});
    g_pv.e = Entity{};
    g_pv.spawning = false;
    const std::string model = g_pv.model;
    const int kind = g_pv.kind;
    const uint64_t key = g_pv.key;
    const Vector3 rot = g_pv.rot;
    g_pv.on = false;
    startPreview(kind, model, key, rot);
    g_pvHas = keeps && g_pv.on;
}
void previewTick() {
    if (!g_pv.on || !game::exists(g_pv.e)) return;
    Vector3 p = standAt(g_pv.key, g_hit);
    if (g_alignToSurface && g_hitOk) {
        // lean with the surface: pitch and roll from the normal, in the preview's own yaw
        const float yaw = g_pv.rot.z * kDeg;
        const Vector3 n = g_hitNormal;
        const float fx = -std::sin(yaw), fy = std::cos(yaw), rx = std::cos(yaw), ry = std::sin(yaw);
        const float nf = n.x * fx + n.y * fy, nr = n.x * rx + n.y * ry;
        g_pv.rot.x = -std::atan2(nf, n.z) / kDeg;
        g_pv.rot.y = std::atan2(nr, n.z) / kDeg;
    }
    Vector3 r = g_pv.rot, sp, sr;
    if (g_magnet && g_pv.kind != PED && stick(g_pv.key, p, r, {}, 0.75f, true, &sp, &sr, nullptr)) { p = sp; r = sr; }
    g_pvRot = r;
    setPos(g_pv.e, p);
    setRot(g_pv.e, r);
}

// ============================================================================================
//  manipulation
// ============================================================================================
bool g_rotateMode = false;
std::vector<Vector3> g_dragOffsets;
void dragOffsets() {  // where the others are, against the first
    g_dragOffsets.clear();
    const Item* a = g_sel.empty() ? nullptr : item(g_sel[0]);
    for (uint32_t id : g_sel) {
        const Item* it = item(id);
        g_dragOffsets.push_back(a && it ? vec(it->pos.x - a->pos.x, it->pos.y - a->pos.y, it->pos.z - a->pos.z) : vec(0, 0, 0));
    }
}

Vector3 selectionCentre() {
    Vector3 c = vec(0, 0, 0);
    int n = 0;
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) { c.x += it->pos.x; c.y += it->pos.y; c.z += it->pos.z; ++n; }
    if (n) { c.x /= float(n); c.y /= float(n); c.z /= float(n); }
    return c;
}
void moveSelection(Vector3 d) {
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) {
            it->pos.x += d.x; it->pos.y += d.y; it->pos.z += d.z;
            if (game::exists(it->e)) setPos(it->e, it->pos);
        }
}
void rotateSelection(float dPitch, float dRoll, float dYaw) {
    const Vector3 c = selectionCentre();
    const float a = dYaw * kDeg, ca = std::cos(a), sa = std::sin(a);
    const bool group = g_sel.size() > 1;
    for (uint32_t id : g_sel) {
        Item* it = item(id);
        if (!it) continue;
        if (group && dYaw != 0.f) {
            const float ox = it->pos.x - c.x, oy = it->pos.y - c.y;
            it->pos.x = c.x + ox * ca - oy * sa;
            it->pos.y = c.y + ox * sa + oy * ca;
        }
        it->rot.x = wrap180(it->rot.x + dPitch);
        it->rot.y = wrap180(it->rot.y + dRoll);
        it->rot.z = wrap180(it->rot.z + dYaw);
        if (game::exists(it->e)) {
            setPos(it->e, it->pos);
            setRot(it->e, it->rot);
        }
    }
    if (g_dragging) dragOffsets();  // turned while dragged: the group keeps the turn
}
// Down onto whatever is right under each item: the ground, a roof, a table, another prop. The lowest goes first, so a
// stack comes down as a stack.
void snapSelectionToGround() {
    endMod();
    beginMod(util::now(), "to the ground");
    std::vector<uint32_t> order;
    for (uint32_t id : g_sel) if (item(id)) order.push_back(id);
    std::sort(order.begin(), order.end(), [](uint32_t a, uint32_t b) { return item(a)->pos.z < item(b)->pos.z; });
    size_t missed = 0;
    for (uint32_t id : order) {
        Item* it = item(id);
        Vector3 mn = vec(0, 0, 0), mx = vec(0, 0, 0);
        if (!modelBox(it->key, &mn, &mx)) mn = mx = vec(0, 0, 0);
        // looked for from inside its own box (the middle, or half a metre up a flat one): what it's sunk into a little
        // still counts, a roof over it doesn't
        const float bottom = it->pos.z + mn.z, from = std::max(bottom + 0.5f, it->pos.z + (mn.z + mx.z) * 0.5f);
        float z;
        float wet;
        bool found = surfaceBelow(vec(it->pos.x, it->pos.y, from), 300.f, it->e, &z) || game::groundZ(it->pos, &z);
        if (g_onWater && game::water(it->pos.x, it->pos.y, from, false, &wet) && wet <= from && (!found || wet > z)) {
            z = wet;  // over the sea or a pool: onto the water
            found = true;
        }
        if (found) {
            it->pos.z = z - mn.z;
            it->rot.x = it->rot.y = 0;
            applyItem(*it);
        } else {
            ++missed;
            for (const Change& c : g_mod.items)
                if (c.id == id) { it->pos = c.before.pos; it->rot = c.before.rot; }
        }
    }
    if (missed) util::notify("nothing found under %zu of them", missed);
    endMod();
}
void stickSelection() {
    const Item* a = g_sel.empty() ? nullptr : item(g_sel[0]);
    if (!a) return util::notify("select an item first");
    const Item was = asItIs(*a);
    Vector3 p, r;
    std::string to;
    const bool one = g_sel.size() == 1;  // several go together, as they are
    if (!stick(was.key, was.pos, was.rot, g_sel, 15.f, one && was.kind != PED, &p, &r, &to)) return util::notify("nothing of yours within 15 m to stick it to");
    endMod();
    beginMod(util::now(), "stick");
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) {
            it->pos = vec(it->pos.x + p.x - was.pos.x, it->pos.y + p.y - was.pos.y, it->pos.z + p.z - was.pos.z);
            if (one) it->rot = r;
            applyItem(*it);
        }
    endMod();
    util::notify("stuck to %s", to.c_str());
}
void padPutMenuAway() {
    if (ui::usingPad()) ui::setMenuVisible(false);  // pad: A places now (with the menu up A works the menu); B brings it back
}
void copyToPreview(const Item& src) {
    g_sel.clear();
    startPreview(src.kind, src.model, src.key, src.rot);
    g_pvKeep = src;
    g_pvHas = g_pv.on;
    padPutMenuAway();
}

// Keys for the selection (or the preview's rotation). Held keys move smoothly; with grid / angle snap each press
// (and auto-repeat) is one step.
void keysTick(double now, float dt) {
    const float speedMul = (ui::keyDown(VK_SHIFT) ? 5.f : 1.f) * (ui::keyDown(VK_MENU) ? 0.2f : 1.f);
    auto axis = [&](int plus, int minus, float stepSnap, float rate) -> float {
        if (stepSnap > 0.f) return (ui::keyPressed(plus) ? stepSnap : 0.f) - (ui::keyPressed(minus) ? stepSnap : 0.f);
        return ((ui::keyDown(plus) ? 1.f : 0.f) - (ui::keyDown(minus) ? 1.f : 0.f)) * rate * speedMul * dt;
    };
    const float ang = kAngle[g_angleIdx], grid = kGrid[g_gridIdx];
    // the Z of Ctrl+Z doesn't turn anything, also when Ctrl comes up first (a turn would be a new step: no redo after it)
    static bool s_undoZ = false;
    if (!ui::keyDown('Z')) s_undoZ = false;
    else if (ui::keyDown(VK_CONTROL)) s_undoZ = true;
    const float yaw = s_undoZ ? 0.f : axis('X', 'Z', ang, 60.f);
    if (g_pv.on) {
        g_pv.rot.z = wrap180(g_pv.rot.z + yaw);
        if (g_rotateMode) {
            g_pv.rot.x = wrap180(g_pv.rot.x + axis('I', 'K', ang, 60.f));
            g_pv.rot.y = wrap180(g_pv.rot.y + axis('L', 'J', ang, 60.f));
        }
        return;
    }
    if (g_keysWait) {
        g_keysWait = false;
        for (int k : {'I', 'J', 'K', 'L', 'O', 'U', 'X', 'Z'}) g_keysWait = g_keysWait || ui::keyDown(k);
        if (g_keysWait) return;
    }
    if (g_sel.empty()) {
        bool key = yaw != 0.f;
        for (int k : {'I', 'J', 'K', 'L', 'O', 'U'}) key = key || ui::keyPressed(k);
        if (key) selectMapRow();
        if (g_sel.empty()) return;
    }
    if (g_rotateMode) {
        const float p = axis('I', 'K', ang, 60.f), r = axis('L', 'J', ang, 60.f), y2 = axis('O', 'U', ang, 60.f);
        if (p != 0.f || r != 0.f || yaw + y2 != 0.f) { beginMod(now, "turn"); rotateSelection(p, r, yaw + y2); }
    } else {
        const float f = axis('I', 'K', grid, 2.f), s = axis('L', 'J', grid, 2.f), u = axis('O', 'U', grid, 2.f);
        if (f != 0.f || s != 0.f || u != 0.f) {
            beginMod(now, "move");
            // forward / right along the camera's heading, flattened
            const float yr = g_yaw * kDeg;
            const Vector3 fw = vec(-std::sin(yr), std::cos(yr), 0), rt = vec(std::cos(yr), std::sin(yr), 0);
            moveSelection(vec(fw.x * f + rt.x * s, fw.y * f + rt.y * s, u));
        }
        if (yaw != 0.f) { beginMod(now, "turn"); rotateSelection(0, 0, yaw); }
    }
}
void dragReach(float times);
bool g_dpadDrag = false;  // the d-pad belongs to a drag, until it's let go of

// Controller: LB / RB turn, d-pad moves (move mode: up / down raises and lowers, left / right slides) or tilts
// (rotate mode: up / down pitch, left / right roll). With grid / angle snap each press is one step.
void padTick(double now, float dt) {
    const float ang = kAngle[g_angleIdx], grid = kGrid[g_gridIdx];
    const bool dpadFree = g_dragging || (!ui::menuVisible() && !g_dpadDrag);  // while dragging it's the drag's, menu or not
    auto turn = [&](int plus, int minus, float rate) -> float {
        if (ang > 0.f) return (ui::padRepeat(plus) ? ang : 0.f) - (ui::padRepeat(minus) ? ang : 0.f);
        return ((ui::padDown(plus) ? 1.f : 0.f) - (ui::padDown(minus) ? 1.f : 0.f)) * rate * dt;
    };
    auto dpad = [&](int plus, int minus, float snap, float rate) -> float {
        if (!dpadFree) return 0.f;
        if (snap > 0.f) return (ui::padRepeat(plus) ? snap : 0.f) - (ui::padRepeat(minus) ? snap : 0.f);
        return ((ui::padDown(plus) ? 1.f : 0.f) - (ui::padDown(minus) ? 1.f : 0.f)) * rate * dt * (g_padFast ? 4.f : 1.f);
    };
    const float yaw = ui::padDown(ui::P_R3) ? 0.f : turn(ui::P_LB, ui::P_RB, 60.f);
    if (g_pv.on) {
        g_pv.rot.z = wrap180(g_pv.rot.z + yaw);
        if (g_rotateMode) {
            g_pv.rot.x = wrap180(g_pv.rot.x + dpad(ui::P_UP, ui::P_DOWN, ang, 60.f));
            g_pv.rot.y = wrap180(g_pv.rot.y + dpad(ui::P_RIGHT, ui::P_LEFT, ang, 60.f));
        }
        return;
    }
    if (g_sel.empty()) return;
    if (yaw != 0.f) { beginMod(now, "turn"); rotateSelection(0, 0, yaw); }
    if (g_dragging) {  // dragged with A: the d-pad brings it nearer or takes it farther
        const float r = dpad(ui::P_UP, ui::P_DOWN, 0.f, 1.f);
        if (r != 0.f) dragReach(std::pow(2.5f, r));
        return;
    }
    if (g_rotateMode) {
        const float p = dpad(ui::P_UP, ui::P_DOWN, ang, 60.f), r = dpad(ui::P_RIGHT, ui::P_LEFT, ang, 60.f);
        if (p != 0.f || r != 0.f) { beginMod(now, "turn"); rotateSelection(p, r, 0); }
    } else {
        const float u = dpad(ui::P_UP, ui::P_DOWN, grid, 1.5f), s = dpad(ui::P_RIGHT, ui::P_LEFT, grid, 1.5f);
        if (u != 0.f || s != 0.f) {
            beginMod(now, "move");
            const float yr = g_yaw * kDeg;
            moveSelection(vec(std::cos(yr) * s, std::sin(yr) * s, u));
        }
    }
}

// Dragging: hold the left button (or A) after clicking something selected, or hold the right button. A click stays a
// click: the drag starts only after the button has been held a moment. The first selected item stands with its
// bottom on whatever the crosshair is on (ground, a roof, a ramp, another prop); the rest keep their places around
// it. It glides there from where it was grabbed instead of jumping. While dragged, the items have no collision, so
// the crosshair ray goes through them. With Surface snap off, or where the crosshair hits nothing, they slide level.
// The wheel takes it off the surface: from then on it hangs at that distance in front of the camera, and the wheel
// brings it nearer or takes it farther, until the button is let go.
bool g_grab = false;      // the left button / A went down on something selected
bool g_grabPad = false;   // ... and it was A
double g_grabAt = 0, g_dragStart = 0;
Vector3 g_dragFrom;       // the first item's offset from the crosshair point at the start (glides to nothing)
bool g_dragFromSet = false;
std::vector<uint32_t> g_dragIds;  // what was selected when it started
bool g_dragFree = false;          // hanging in front of the camera (the wheel was turned)
float g_dragDist = 5.f, g_dragWant = 5.f;
bool planePoint(float z, Vector3* out) {
    const Vector3 o = camPos(), d = camDir();
    if (std::fabs(d.z) < 1e-4f) return false;
    const float t = (z - o.z) / d.z;
    if (t < 0.f || t > 300.f) return false;
    *out = vec(o.x + d.x * t, o.y + d.y * t, z);
    return true;
}
void dragEnd() {
    if (!g_dragging) return;
    g_dragging = false;
    for (Item& it : g_items)
        if (it.ghost) {
            it.ghost = false;
            if (game::exists(it.e)) ENTITY::SET_ENTITY_COLLISION(it.e, it.collision ? TRUE : FALSE, TRUE, FALSE);
        }
    if (g_dragStill) cancelMod();  // held, but never moved
    endMod();
}
void dragReach(float times) {
    const Item* a = g_dragging && !g_sel.empty() ? item(g_sel[0]) : nullptr;
    if (!a) return;
    if (!g_dragFree) {  // from where it is now
        const Vector3 o = camPos(), d = camDir();
        g_dragFree = true;
        g_dragDist = std::max(0.5f, (a->pos.x - o.x) * d.x + (a->pos.y - o.y) * d.y + (a->pos.z - o.z) * d.z);
        g_dragWant = g_dragDist;
        g_dragFrom = vec(a->pos.x - (o.x + d.x * g_dragDist), a->pos.y - (o.y + d.y * g_dragDist), a->pos.z - (o.z + d.z * g_dragDist));
        g_dragFromSet = true;
        g_dragStart = util::now();
    }
    g_dragWant = std::max(0.5f, std::min(400.f, g_dragWant * times));
}
// Where the first item should be this frame (its own position, not its bottom).
bool dragTarget(const Item& a, Vector3* out) {
    if (g_dragFree) {
        const Vector3 o = camPos(), d = camDir();
        *out = vec(o.x + d.x * g_dragDist, o.y + d.y * g_dragDist, o.z + d.z * g_dragDist);
        return true;
    }
    const Item* hitItem = itemOf(g_hitEnt);
    const bool selfHit = hitItem && std::find(g_sel.begin(), g_sel.end(), hitItem->id) != g_sel.end();
    if (g_surfaceSnap && g_hitOk && !selfHit) {
        Vector3 mn, mx;
        *out = g_hit;
        out->z = modelBox(a.key, &mn, &mx) ? g_hit.z - mn.z : g_hit.z;  // its bottom on the surface
        return true;
    }
    if (!planePoint(a.pos.z, out)) return false;
    return true;
}
void dragTick(double now, float dt) {
    if (g_sel.empty() || g_pv.on) { dragEnd(); g_grab = false; return; }
    if (g_dragging && g_dragIds != g_sel) dragEnd();  // something else was selected meanwhile
    const bool held = g_grab && (g_grabPad ? ui::padDown(ui::P_A) : ui::mouseDown(0));
    if (!held) g_grab = false;
    const bool want = ui::mouseDown(1) || (held && now - g_grabAt > (g_grabPad ? 0.25 : 0.20));
    if (!want) { dragEnd(); g_dragBlocked = false; return; }
    if (g_dragBlocked) return;
    Item* a = item(g_sel[0]);
    if (!a) { dragEnd(); return; }
    if (!g_dragging) {
        endMod();
        beginMod(now, "move");  // from where each of them is now, held still
        g_dragStill = true;
        g_dragging = true;
        g_dragStart = now;
        g_dragFromSet = g_dragFree = false;
        g_dragIds = g_sel;
        dragOffsets();
        for (uint32_t id : g_sel)
            if (Item* it = item(id)) {
                it->ghost = true;
                if (game::exists(it->e)) ENTITY::SET_ENTITY_COLLISION(it->e, FALSE, FALSE, FALSE);
            }
        return;  // this frame's ray still hit the item; the next one looks through it
    }
    Vector3 p;
    g_dragDist += (g_dragWant - g_dragDist) * std::min(1.f, dt * 15.f);  // a notch of the wheel glides there
    if (!dragTarget(*a, &p)) return;
    if (!g_dragFromSet) {  // where it was grabbed, against where the crosshair is: glide that away
        g_dragFromSet = true;
        g_dragFrom = vec(a->pos.x - p.x, a->pos.y - p.y, a->pos.z - p.z);
    }
    const float k = std::max(0.f, 1.f - float(now - g_dragStart) / 0.35f);
    Vector3 np = vec(snapGrid(p.x + g_dragFrom.x * k), snapGrid(p.y + g_dragFrom.y * k), p.z + g_dragFrom.z * k);
    if (g_dragFree) np.z = snapGrid(np.z);
    if (game::dist(np, a->pos) < 0.001f) return;
    beginMod(now, "move");
    for (size_t i = 0; i < g_sel.size() && i < g_dragOffsets.size(); ++i) {
        Item* it = item(g_sel[i]);
        if (!it) continue;
        it->pos = vec(np.x + g_dragOffsets[i].x, np.y + g_dragOffsets[i].y, np.z + g_dragOffsets[i].z);
        if (game::exists(it->e)) setPos(it->e, it->pos);
    }
}

std::string modelLabel(uint64_t key) {
    const int c = findCat(key);
    return c >= 0 ? g_cat[size_t(c)].name : util::fmt("0x%016llX", (unsigned long long)key);
}
// Selecting one of the game's own objects makes it a map item: the editor keeps that object (moving, turning,
// deleting it like your own) and saves it with the map. A prop moved or deleted is hidden where the game had it,
// so the game's own doesn't come back there when the map loads. Undo gives it back to the game.
uint32_t takeOver(const Entity& w) {
    if (!game::exists(w) || w == game::me()) return 0;
    int kind = PROP;
    if (yes(uint32_t(ENTITY::IS_ENTITY_A_PED(w)))) {
        if (yes(uint32_t(PED::IS_PED_A_PLAYER(w)))) { util::notify("that's a player"); return 0; }
        kind = PED;
    } else if (yes(uint32_t(ENTITY::IS_ENTITY_A_VEHICLE(w)))) {
        // people in it: players stop it; anyone else is put out (the driver first)
        std::vector<Entity> out;
        const int seats = std::max(0, std::min(15, VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(w)));
        for (int s = -1; s < seats; ++s) {
            const Entity ped = VEHICLE::GET_PED_IN_VEHICLE_SEAT(w, s);
            if (!game::exists(ped)) continue;
            if (ped == game::me() || yes(uint32_t(PED::IS_PED_A_PLAYER(ped)))) { util::notify("a player is in it"); return 0; }
            out.push_back(ped);
        }
        for (const Entity& ped : out) TASK::CLEAR_PED_TASKS_IMMEDIATELY(ped, FALSE, FALSE);  // out of the seat at once
        if (!out.empty()) util::log("took a vehicle with %zu people in it: they got out", out.size());
        kind = VEHICLE;
    }
    endMod();
    Placed it;
    it.id = newId();
    it.kind = kind;
    it.key = game::modelOf(w);
    it.model = modelLabel(it.key);
    it.pos = game::coords(w);
    it.rot = readRot(w);
    it.invincible = kind != PROP;
    it.fromWorld = true;
    it.origin = it.pos;
    it.originRot = it.rot;
    Op op;
    op.what = "take over";
    auto take = [&op](const Placed& as, const Entity& e, const Item* from) {
        Change c;
        c.id = as.id;
        c.has = c.taken = true;
        c.after = as;
        c.world = e;
        if (from) {
            c.fromAuto = true;
            c.autoAs = *from;
        }
        adopt(c);
        op.items.push_back(std::move(c));
    };
    std::vector<Item> these;  // of an autoloaded map: as that map has it, with the rest of its structure
    for (const Item& a : g_auto)
        if (a.life == MADE && a.e == w) {
            if (!a.group) these.push_back(a);
            else
                for (const Item& b : g_auto)
                    if (b.group == a.group) these.push_back(b);
            break;
        }
    std::sort(these.begin(), these.end(), [](const Item& a, const Item& b) { return a.id < b.id; });
    for (const Item& a : these) {  // in that map's order: the first one says which way a structure faces
        Placed p = a;
        p.id = newId();
        if (a.life == MADE && a.e == w) it.id = p.id;
        p.fromWorld = true;
        p.origin = a.pos;
        p.originRot = a.rot;
        p.fromMap = true;
        take(p, a.e, &a);
    }
    if (these.empty()) take(it, w, nullptr);
    record(std::move(op));
    util::notify("%s is now part of your map (Ctrl+Z / Start gives it back)", it.model.c_str());
    util::log("took over the game's %s %s", kKindNames[kind], it.model.c_str());
    return it.id;
}
void hideWorldObject(const Entity& e) {
    if (!game::exists(e)) return util::notify("look at a world object first (the crosshair turns blue)");
    Hide h;
    h.key = game::modelOf(e);
    h.pos = game::coords(e);
    h.model = modelLabel(h.key);
    endMod();
    hideOn(h);
    Op op;
    op.what = "hide";
    op.hides.push_back({h, true});
    record(std::move(op));
    util::notify("hid world object %s (saved with the map; Ctrl+Z shows it again)", h.model.c_str());
}

// ============================================================================================
//  maps: save, load, autoload, autosave
// ============================================================================================
std::string attr(const std::string& line, const char* name) {
    const std::string k = std::string(" ") + name + "=\"";
    size_t p = line.find(k);
    if (p == std::string::npos) return {};
    p += k.size();
    const size_t e = line.find('"', p);
    return e == std::string::npos ? std::string() : line.substr(p, e - p);
}
float attrf(const std::string& l, const char* n, float d = 0.f) {
    const std::string v = attr(l, n);
    return v.empty() ? d : float(atof(v.c_str()));
}
std::string clean(const std::string& s) {
    std::string o;
    for (char c : s)
        if (isalnum((unsigned char)c) || c == '_' || c == '-' || c == ' ' || c == '.') o += c;
    o = util::trim(o);
    return o.empty() ? "untitled" : o;
}
std::string plainArgs(const std::string& a) {  // the = and ; between them stay
    std::string o;
    for (const std::string& one : util::split(a, ';')) {
        const size_t eq = one.find('=');
        if (eq == std::string::npos) continue;
        o += (o.empty() ? "" : ";") + script::plain(one.substr(0, eq), 28) + "=" + script::plain(one.substr(eq + 1), 28);
    }
    return o;
}
std::string scriptName(const std::string& s) {  // a file's name and nothing else: it comes with maps from other people
    for (char c : s)
        if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != ' ' && c != '.') return {};
    return s.find("..") == std::string::npos && s.size() <= 60 ? util::trim(s) : std::string();
}
std::vector<const Item*> byId(const std::vector<Item>& list) {  // undo puts things back at the end: not for a structure's first one
    std::vector<const Item*> o;
    for (const Item& it : list) o.push_back(&it);
    std::sort(o.begin(), o.end(), [](const Item* a, const Item* b) { return a->id < b->id; });
    return o;
}
std::string mapXml() {
    std::string s = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    s += util::fmt("<IMZMap version=\"1\" name=\"%s\" game=\"GTA VI 1.0.2.1\" items=\"%zu\">\n", g_mapName.c_str(), g_items.size());
    for (const Item* p : byId(g_items)) {
        const Item& it = *p;
        s += util::fmt("  <Item kind=\"%s\" model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" pitch=\"%.3f\" roll=\"%.3f\" "
                       "yaw=\"%.3f\" frozen=\"%d\" collision=\"%d\" visible=\"%d\" invincible=\"%d\"",
                       kKindNames[it.kind], it.model.c_str(), (unsigned long long)it.key, it.pos.x, it.pos.y, it.pos.z, it.rot.x,
                       it.rot.y, it.rot.z, int(it.frozen), int(it.collision), int(it.visible), int(it.invincible));
        if (!it.script.empty()) s += " script=\"" + script::plain(it.script, 60) + "\" args=\"" + plainArgs(it.args) + "\"";
        if (it.group) s += util::fmt(" group=\"%u\"", it.group);
        if (!it.act.empty()) s += " act=\"" + script::plain(it.act, 64) + "\"";
        if (it.team > 0 && it.team < people::TEAMS) s += std::string(" side=\"") + people::kTeamIds[it.team] + "\"";
        if (it.weapon) s += util::fmt(" weapon=\"0x%08X\"", it.weapon);
        s += "/>\n";
    }
    for (const Item& it : g_items)
        if (it.fromWorld && it.kind == PROP) {  // changed in a way that shows: the game's own stands there again next time
            const bool away = game::dist(it.pos, it.origin) > kTakeHideRadius;
            const bool turned = std::fabs(wrap180(it.rot.x - it.originRot.x)) > 1.f || std::fabs(wrap180(it.rot.y - it.originRot.y)) > 1.f ||
                                std::fabs(wrap180(it.rot.z - it.originRot.z)) > 1.f;
            if (away || (!it.fromMap && (turned || !it.script.empty() || !it.visible || !it.collision || !it.frozen)))
                s += util::fmt("  <Hide model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" radius=\"%.2f\"%s/>\n", it.model.c_str(),
                               (unsigned long long)it.key, it.origin.x, it.origin.y, it.origin.z, kTakeHideRadius, away ? "" : " games=\"1\"");
        }
    for (const Hide& h : g_hides)
        s += util::fmt("  <Hide model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" radius=\"%.2f\"%s/>\n", h.model.c_str(),
                       (unsigned long long)h.key, h.pos.x, h.pos.y, h.pos.z, h.radius, h.gamesOnly ? " games=\"1\"" : "");
    s += "</IMZMap>\n";
    return s;
}
bool saveMap(const std::wstring& path, bool quiet) {
    const bool ok = util::writeFile(path, mapXml());
    if (!quiet) {
        if (ok) util::notify("saved %s (%zu items)", util::toUtf8(path.substr(path.find_last_of(L'\\') + 1)).c_str(), g_items.size());
        else util::notify("couldn't save %s", util::toUtf8(path).c_str());
    }
    return ok;
}
void saveCurrent() {
    endMod();  // the move going on is in the file: it isn't a change after it
    if (saveMap(util::mapsDir() + util::toWide(g_mapName) + L".xml", false)) {
        g_dirty = false;
        const std::wstring auto_ = util::autoloadDir() + util::toWide(g_mapName) + L".xml";
        if (util::fileExists(auto_)) util::writeFile(auto_, mapXml());  // keep the autoload copy in step
    }
}
void exportCoords() {
    std::string s = "# IMZ Map Editor export: kind model x y z pitch roll yaw (degrees)\n";
    for (const Item& it : g_items)
        s += util::fmt("%s %s %.4f %.4f %.4f %.3f %.3f %.3f\n", kKindNames[it.kind], it.model.c_str(), it.pos.x, it.pos.y, it.pos.z, it.rot.x,
                       it.rot.y, it.rot.z);
    if (util::writeFile(util::mapsDir() + util::toWide(g_mapName) + L".txt", s))
        util::notify("exported coordinates to Maps\\%s.txt", g_mapName.c_str());
}
struct Parsed {
    std::vector<Placed> items;
    std::vector<Hide> hides;
    std::string name;
    std::map<uint32_t, uint32_t> groups;  // the file's numbers: another map's structures aren't these
};
bool parseMap(const std::wstring& path, Parsed* out) {
    const auto lines = util::readLines(path);
    if (lines.empty()) return false;
    for (const std::string& l : lines) {
        if (l.find("<IMZMap") != std::string::npos) out->name = attr(l, "name");
        if (l.find("<Item") != std::string::npos) {
            Placed it;
            const std::string k = attr(l, "kind");
            it.kind = k == "vehicle" ? VEHICLE : k == "ped" ? PED : PROP;
            it.model = attr(l, "model");
            const std::string key = attr(l, "key");
            it.key = key.rfind("0x", 0) == 0 ? strtoull(key.c_str(), nullptr, 16) : util::modelKey(it.model);
            it.pos = vec(attrf(l, "x"), attrf(l, "y"), attrf(l, "z"));
            it.rot = vec(attrf(l, "pitch"), attrf(l, "roll"), attrf(l, "yaw"));
            it.frozen = attrf(l, "frozen", 1) != 0;
            it.collision = attrf(l, "collision", 1) != 0;
            it.visible = attrf(l, "visible", 1) != 0;
            it.invincible = attrf(l, "invincible", 0) != 0;
            it.script = scriptName(attr(l, "script"));
            if (!it.script.empty()) it.args = plainArgs(attr(l, "args"));
            if (const uint32_t g = uint32_t(strtoul(attr(l, "group").c_str(), nullptr, 10))) {
                uint32_t& mine = out->groups[g];
                if (!mine) mine = g_nextGroup++;
                it.group = mine;
            }
            if (it.kind == PED) {
                it.act = script::plain(util::lower(attr(l, "act")), 64);
                const std::string side = attr(l, "side");
                for (int t = 1; t < people::TEAMS; ++t)
                    if (side == people::kTeamIds[t]) it.team = t;
                it.weapon = uint32_t(strtoul(attr(l, "weapon").c_str(), nullptr, 16));
            }
            if (it.key) out->items.push_back(it);
        }
        if (l.find("<Hide") != std::string::npos) {
            Hide h;
            h.model = attr(l, "model");
            h.key = strtoull(attr(l, "key").c_str(), nullptr, 16);
            h.pos = vec(attrf(l, "x"), attrf(l, "y"), attrf(l, "z"));
            h.radius = attrf(l, "radius", 1.5f);
            h.gamesOnly = attrf(l, "games", 0) != 0;
            if (h.key) out->hides.push_back(h);
        }
    }
    return true;
}
void clearMap() {
    endPreview();
    g_dragging = g_modOpen = false;
    for (Item& it : g_items) game::drop(it.e);  // one still being made is deleted when it comes: its item is gone
    for (const Hide& h : g_hides) vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
    g_items.clear();
    g_hides.clear();
    g_sel.clear();
    g_undo.clear();
    g_redo.clear();
    g_slow.clear();
    g_dirty = false;
}
// Another map's things on this one: one step, and this map keeps its name.
void addMapFile(const std::string& file) {
    Parsed p;
    if (!parseMap(util::mapsDir() + util::toWide(file), &p)) return util::notify("couldn't read %s", file.c_str());
    if (p.items.empty() && p.hides.empty()) return util::notify("%s is empty", file.c_str());
    if (g_dragging) dragEnd();
    endMod();
    endPreview();
    Op op;
    op.what = "add a map";
    g_sel.clear();
    for (Placed& it : p.items) {
        it.id = newId();
        addItem(it);
        Change c;
        c.id = it.id;
        c.has = true;
        c.after = it;
        op.items.push_back(std::move(c));
        g_sel.push_back(it.id);  // all of it selected: it can be moved as it is
    }
    for (const Hide& h : p.hides) {
        hideOn(h);
        op.hides.push_back({h, true});
    }
    record(std::move(op));
    if (!p.items.empty() && g_on && game::dist(g_camPos, p.items[0].pos) > 100.f) {  // fly to it
        g_camPos = p.items[0].pos;
        g_camPos.z += 8.f;
    }
    util::notify("added %s: %zu items (all selected; Ctrl+Z takes them out again)", file.substr(0, file.rfind('.')).c_str(), p.items.size());
}
void loadMapFile(const std::string& file) {
    Parsed p;
    if (!parseMap(util::mapsDir() + util::toWide(file), &p)) return util::notify("couldn't read %s", file.c_str());
    clearMap();
    g_mapName = clean(p.name.empty() ? file.substr(0, file.rfind('.')) : p.name);
    for (Placed& it : p.items) {
        it.id = newId();
        addItem(it);
    }
    for (const Hide& h : p.hides) hideOn(h);
    g_dirty = false;
    util::notify("loading %s: %zu items, %zu hidden world objects", g_mapName.c_str(), p.items.size(), p.hides.size());
    if (!p.items.empty() && g_on) {  // fly to it
        g_camPos = p.items[0].pos;
        g_camPos.z += 8.f;
    }
}
// Autoloaded maps live apart from the one you edit: they aren't saved with it, and can be unloaded.
void loadAutoload() {
    for (const std::string& f : util::listFiles(util::autoloadDir(), L"*.xml")) {
        Parsed p;
        if (!parseMap(util::autoloadDir() + util::toWide(f), &p)) continue;
        g_autoNames.push_back(f);
        for (Placed& src : p.items) {
            src.id = newId();
            Item it;
            static_cast<Placed&>(it) = src;
            g_auto.push_back(std::move(it));
        }
        for (const Hide& h : p.hides) {
            hideNow(h);
            g_autoHides.push_back(h);
        }
        util::log("autoload: %s (%zu items, %zu hides)", f.c_str(), p.items.size(), p.hides.size());
    }
    if (!g_autoNames.empty()) util::notify("loaded %zu map(s) from Maps\\Autoload", g_autoNames.size());
}
void unloadAutoload() {
    ++g_autoGen;
    for (Item& it : g_auto) game::drop(it.e);
    for (const Hide& h : g_autoHides) vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
    const size_t n = g_autoNames.size();
    g_auto.clear();
    g_autoHides.clear();
    g_autoNames.clear();
    util::notify("unloaded %zu autoloaded map(s)", n);
}
bool autoloadsThis() { return util::fileExists(util::autoloadDir() + util::toWide(g_mapName) + L".xml"); }

// ============================================================================================
//  settings file
// ============================================================================================
void saveSettings() {
    std::string s = "# IMZ Map Editor settings\n";
    s += util::fmt("editor_key=%s\ncamera_speed=%.2f\nfov=%.0f\ngrid=%d\nangle=%d\nsurface_snap=%d\nalign_to_surface=%d\nshow_boxes=%d\n"
                   "show_help=%d\nshow_gizmo=%d\nlive_preview=%d\nautosave_minutes=%d\ncamera_degrees=%d\nmouse_sensitivity=%.2f\ninvert_y=%d\n"
                   "build_on_water=%d\nmagnet=%d\nscripts_while_editing=%d\nfights_while_editing=%d\n",
                   kKeyNames[size_t(g_keyIdx)].c_str(), g_camSpeed, g_fov, g_gridIdx, g_angleIdx, int(g_surfaceSnap), int(g_alignToSurface),
                   int(g_showBoxes), int(g_showHelp), int(g_showGizmo), int(g_livePreview), g_autosaveMin, int(g_camDegrees),
                   g_mouseSens, int(g_invertY), int(g_onWater), int(g_magnet), int(g_scriptsEdit), int(g_fightsEdit));
    util::writeFile(util::dataDir() + L"settings.ini", s);
}
void loadSettings() {
    for (const std::string& l : util::readLines(util::dataDir() + L"settings.ini")) {
        const size_t eq = l.find('=');
        if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
        const std::string k = util::trim(l.substr(0, eq)), v = util::trim(l.substr(eq + 1));
        const int iv = atoi(v.c_str());
        if (k == "editor_key") {
            for (size_t i = 0; i < kKeyNames.size(); ++i)
                if (util::lower(kKeyNames[i]) == util::lower(v)) g_keyIdx = int(i);
        } else if (k == "camera_speed") g_camSpeed = std::max(0.1f, std::min(10.f, float(atof(v.c_str()))));
        else if (k == "fov") g_fov = std::max(20.f, std::min(120.f, float(atof(v.c_str()))));
        else if (k == "grid") g_gridIdx = std::max(0, std::min(7, iv));
        else if (k == "angle") g_angleIdx = std::max(0, std::min(5, iv));
        else if (k == "surface_snap") g_surfaceSnap = iv != 0;
        else if (k == "align_to_surface") g_alignToSurface = iv != 0;
        else if (k == "show_boxes") g_showBoxes = iv != 0;
        else if (k == "show_help") g_showHelp = iv != 0;
        else if (k == "show_gizmo") g_showGizmo = iv != 0;
        else if (k == "live_preview") g_livePreview = iv != 0;
        else if (k == "autosave_minutes") g_autosaveMin = std::max(0, std::min(60, iv));
        else if (k == "camera_degrees") g_camDegrees = iv != 0;
        else if (k == "mouse_sensitivity") g_mouseSens = std::max(0.1f, std::min(5.f, float(atof(v.c_str()))));
        else if (k == "invert_y") g_invertY = iv != 0;
        else if (k == "build_on_water") g_onWater = iv != 0;
        else if (k == "magnet") g_magnet = iv != 0;
        else if (k == "scripts_while_editing") g_scriptsEdit = iv != 0;
        else if (k == "fights_while_editing") g_fightsEdit = iv != 0;
    }
}

// ============================================================================================
//  scripts at work, and the people
// ============================================================================================
// A script has one thing, or all the things of a structure. It starts when they're all made, and starts over (from where
// they were put) when you change or move one of them, its settings or its file.
struct Member {
    uint32_t id = 0;
    Entity e;
    script::Pose home, at;
    bool prop = false;
    bool pushed = false;  // made with physics: moved with its speed told to the game, else just put there
};
struct Run {
    uint64_t key = 0, sig = 0;
    std::string name, error;
    std::unique_ptr<script::Runner> run;
    std::vector<std::string> late;      // messages it hasn't got yet
    std::vector<script::Param> params;  // as the script last said them: the menu's rows
    std::vector<Member> things;
    double startAt = 0, touchLast = 0;
    double cost = 0;  // seconds, lately
    float owed = 0;   // time it hasn't been told of yet
    int still = 0;
    bool moving = false, on = false, visible = true, solid = true, seen = false;
};
std::vector<std::unique_ptr<Run>> g_runs;
bool g_scriptsAgain = false;  // all from the start
struct Ride { uint64_t key = 0; uint32_t id = 0; Vector3 local; int settled = 0; double seen = -1; } g_ride;

uint64_t runKey(const Placed& p) { return p.group ? (1ull << 32) | p.group : p.id; }
Run* runOf(const Placed& p) {
    if (p.script.empty()) return nullptr;
    for (auto& r : g_runs)
        if (r->key == runKey(p)) return r.get();
    return nullptr;
}
struct ScriptFile { uint64_t stamp = 0; double looked = -100; bool ok = false; std::string source; };
const ScriptFile& scriptFile(const std::string& name, double now) {  // read again when it's saved: scripts can be written while you play
    static std::map<std::string, ScriptFile> files;
    ScriptFile& f = files[name];
    if (now - f.looked < 1.0) return f;
    f.looked = now;
    const std::wstring path = util::scriptsDir() + util::toWide(name) + L".lua";
    const uint64_t stamp = util::fileStamp(path);
    if (stamp == f.stamp && (f.ok || !stamp)) return f;
    f.stamp = stamp;
    f.ok = stamp && util::readFile(path, 256 * 1024, &f.source);
    return f;
}
// Its things back where they were put, and the game's again.
void runStop(Run& r) {
    if (!r.run) return;
    r.run.reset();
    for (const Member& m : r.things) {
        if (!game::exists(m.e)) continue;
        if (m.prop) {  // also when it isn't an item any more: given back to the game, or part of the edited map now
            PHYSICS::SET_DISABLE_BREAKING(m.e, FALSE);
            PHYSICS::SET_DISABLE_FRAG_DAMAGE(m.e, FALSE);
            if (m.pushed) {
                ENTITY::SET_ENTITY_VELOCITY(m.e, vec(0, 0, 0));
                ENTITY::SET_ENTITY_HAS_GRAVITY(m.e, TRUE);
            }
        }
        Item* it = nullptr;
        for (std::vector<Item>* list : {&g_items, &g_auto})
            for (Item& x : *list)
                if (x.life == MADE && x.e == m.e) it = &x;
        if (it) applyItem(*it);
        else {
            if (!r.visible) ENTITY::SET_ENTITY_VISIBLE(m.e, TRUE);
            if (!r.solid) ENTITY::SET_ENTITY_COLLISION(m.e, TRUE, TRUE, FALSE);
        }
    }
    r.things.clear();
    r.moving = r.on = false;
    r.still = 0;
    r.owed = 0;
}
void runFailed(Run& r, std::string why) {  // a copy: it may be the run's own text, and that goes
    const bool slow = r.run && r.run->slow;
    r.error = why;
    runStop(r);
    size_t n = 1;
    if (slow) {  // the others with it would be as slow, one after the other
        g_slow[r.name] = scriptFile(r.name, util::now()).stamp;
        for (auto& o : g_runs)
            if (o->name == r.name && o.get() != &r && o->error.empty()) {
                runStop(*o);
                o->error = why;
                ++n;
            }
    }
    if (n > 1) util::notify("script %s stopped on %zu things: %s", r.name.c_str(), n, why.c_str());
    else {
        static std::string s_said;  // a hundred things with the same mistake say it once
        static double s_saidAt = -100;
        const std::string what = r.name + why;
        if (what != s_said || util::now() - s_saidAt > 5.0) util::notify("script %s stopped: %s", r.name.c_str(), why.c_str());
        s_said = what;
        s_saidAt = util::now();
    }
}
void runStart(Run& r, const std::vector<Item*>& its, double now) {
    const ScriptFile& f = scriptFile(r.name, now);
    if (!f.ok) return runFailed(r, f.stamp ? "the file is too big" : "there's no " + r.name + ".lua in IMZMapEditor\\Scripts");
    auto run = std::make_unique<script::Runner>();
    run->name = r.name;
    script::Pose home{its[0]->pos, its[0]->rot};
    if (its.size() > 1) {  // a structure: around its middle, turned as the first one is
        home.pos = vec(0, 0, 0);
        for (const Item* it : its) { home.pos.x += it->pos.x; home.pos.y += it->pos.y; home.pos.z += it->pos.z; }
        const float n = float(its.size());
        home = {vec(home.pos.x / n, home.pos.y / n, home.pos.z / n), vec(0, 0, its[0]->rot.z)};
    }
    Vector3 lo = vec(1e9f, 1e9f, 1e9f), hi = vec(-1e9f, -1e9f, -1e9f);
    r.things.clear();
    for (const Item* it : its) {
        Vector3 mn, mx;
        if (!modelBox(it->key, &mn, &mx)) { mn = vec(-0.5f, -0.5f, -0.5f); mx = vec(0.5f, 0.5f, 0.5f); }
        for (int i = 0; i < 8; ++i) {
            const Vector3 c = script::localIn(home, script::placeIn({it->pos, it->rot}, vec(i & 1 ? mx.x : mn.x, i & 2 ? mx.y : mn.y, i & 4 ? mx.z : mn.z)));
            lo = vec(std::min(lo.x, c.x), std::min(lo.y, c.y), std::min(lo.z, c.z));
            hi = vec(std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z));
        }
        if (!game::exists(it->e)) continue;
        Member m;
        m.id = it->id;
        m.e = it->e;
        m.home = m.at = {it->pos, it->rot};
        m.prop = it->kind == PROP;
        m.pushed = m.prop && it->own && it->dynamic;
        r.things.push_back(m);
        if (it->kind == PROP) {  // a hard hit breaks many props, and the pieces don't follow
            PHYSICS::SET_DISABLE_BREAKING(it->e, TRUE);
            PHYSICS::SET_DISABLE_FRAG_DAMAGE(it->e, TRUE);
            if (m.pushed) ENTITY::SET_ENTITY_HAS_GRAVITY(it->e, FALSE);
        }
    }
    run->home = run->at = home;
    run->bmin = lo;
    run->bmax = hi;
    r.visible = r.solid = true;
    r.run = std::move(run);
    const bool ok = r.run->start(f.source, its[0]->args);
    r.params = r.run->params;
    if (!ok) return runFailed(r, r.run->error);
    util::log("script %s started on %zu thing(s), first #%u", r.name.c_str(), r.things.size(), its[0]->id);
}
// The player's feet are about a metre under where the game says the character is.
bool inBox(const Item& it, const script::Pose& at, Vector3 p, float side, float under, float over) {
    Vector3 mn, mx;
    if (!modelBox(it.key, &mn, &mx)) return false;
    const Vector3 l = script::localIn(at, p);
    return l.x > mn.x - side && l.x < mx.x + side && l.y > mn.y - side && l.y < mx.y + side && l.z > mn.z - under && l.z < mx.z + over;
}
bool standsStill() {
    for (int k : {int('W'), int('A'), int('S'), int('D'), VK_SPACE, VK_CONTROL})
        if (ui::keyDown(k)) return false;
    return std::fabs(ui::padLX()) < 0.2f && std::fabs(ui::padLY()) < 0.2f && !ui::padDown(ui::P_A) && !ui::padDown(ui::P_X);
}
// Standing still on something a script moves, you stay where you are on it. If the game carries you by itself, you're there
// already and nothing is done. Not while you jump, fall or are thrown: only once you've stood on it for some frames.
void rideTick(const Run& r, const Member& m, const Item& it, const script::Pose& was, double now) {
    const Ped me = game::me();
    if (g_on || !game::exists(me)) return;
    const Vector3 p = game::coords(me);
    Vector3 mn, mx;
    if (!modelBox(it.key, &mn, &mx)) return;
    const Vector3 l = script::localIn(was, p);
    const bool fresh = now - g_ride.seen < 0.2;  // one that stood still meanwhile, or is gone, holds you no longer
    const bool mine = fresh && g_ride.key == r.key && g_ride.id == m.id;
    if (fresh && !mine) return;  // on another one
    const float side = mine ? 0.6f : 0.05f;
    const bool on = l.x > mn.x - side && l.x < mx.x + side && l.y > mn.y - side && l.y < mx.y + side && l.z > mx.z + 0.6f && l.z < mx.z + 1.4f;
    if (!on || script::launching() || !standsStill() || yes(uint32_t(ENTITY::IS_ENTITY_IN_AIR(me))) ||
        game::exists(PED::GET_VEHICLE_PED_IS_USING(me, FALSE))) {
        if (mine) g_ride.seen = -1;
        return;
    }
    if (!mine || std::fabs(l.z - g_ride.local.z) > 0.15f) {  // new on it, or going up or down against it
        g_ride = Ride{r.key, m.id, l, 0, now};
        return;
    }
    g_ride.seen = now;
    if (g_ride.settled < 6) {
        if (std::fabs(l.z - g_ride.local.z) > 0.03f) g_ride.settled = 0;
        else ++g_ride.settled;
        g_ride.local = l;
        return;
    }
    const Vector3 want = script::placeIn(was, g_ride.local);
    if (game::dist(want, p) > 1.5f) { g_ride.seen = -1; return; }  // thrown off, or taken away
    if (game::dist(want, p) > 0.06f) ENTITY::SET_ENTITY_COORDS_NO_OFFSET(me, want, TRUE, TRUE, FALSE, -1.0f);
}
// Where the script has it now, told to the game: Kerosene's way with things that move with a car (checked in game there):
// not frozen, no gravity, put there and given the speed it came with, so that what it hits feels it.
void runPlace(Run& r, float dt) {
    script::Runner& run = *r.run;
    bool moved = false;
    std::vector<script::Pose> now_;
    for (const Member& m : r.things) {
        now_.push_back(run.place(m.home));
        const script::Pose& p = now_.back();
        moved = moved || game::dist(p.pos, m.at.pos) > 0.0004f || std::fabs(wrap180(p.rot.x - m.at.rot.x)) > 0.004f ||
                std::fabs(wrap180(p.rot.y - m.at.rot.y)) > 0.004f || std::fabs(wrap180(p.rot.z - m.at.rot.z)) > 0.004f;
    }
    r.still = moved ? 0 : r.still + 1;
    const bool shown = run.visible != r.visible || run.solid != r.solid;
    r.visible = run.visible;
    r.solid = run.solid;
    for (size_t i = 0; i < r.things.size(); ++i) {
        Member& m = r.things[i];
        Item* it = anyItem(m.id);
        if (!it || !game::exists(it->e)) continue;
        if (shown) {
            ENTITY::SET_ENTITY_VISIBLE(it->e, it->visible && run.visible ? TRUE : FALSE);
            ENTITY::SET_ENTITY_COLLISION(it->e, it->collision && run.solid ? TRUE : FALSE, TRUE, FALSE);
        }
        if (moved) {
            const script::Pose was = m.at;
            const script::Pose& p = now_[i];
            Vector3 v = dt > 0.0005f ? vec((p.pos.x - was.pos.x) / dt, (p.pos.y - was.pos.y) / dt, (p.pos.z - was.pos.z) / dt) : vec(0, 0, 0);
            if (std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) > 150.f) v = vec(0, 0, 0);  // it jumped there
            if (m.pushed) ENTITY::FREEZE_ENTITY_POSITION(it->e, FALSE);
            setPos(it->e, p.pos);
            setRot(it->e, p.rot);
            if (m.pushed) {
                ENTITY::SET_ENTITY_VELOCITY(it->e, v);
                ENTITY::SET_ENTITY_ANGULAR_VELOCITY(it->e, vec(0, 0, 0));
            }
            m.at = p;
            if (run.solid && it->collision) rideTick(r, m, *it, was, util::now());
        } else if (r.still == 2 && m.pushed) {  // it stands: held, until it moves again
            ENTITY::SET_ENTITY_VELOCITY(it->e, vec(0, 0, 0));
            setPos(it->e, m.at.pos);
            setRot(it->e, m.at.rot);
            ENTITY::FREEZE_ENTITY_POSITION(it->e, TRUE);
        }
    }
}
void runTouch(Run& r, double now) {  // you (or your car) on it or against it
    const bool touch = r.run->has("touch") || r.run->has("leave"), use = r.run->has("use");
    if (g_on || (!touch && !use)) return;
    const Ped me = game::me();
    if (!game::exists(me)) return;
    const Entity car = PED::GET_VEHICLE_PED_IS_USING(me, FALSE);
    const bool inCar = game::exists(car);
    const Vector3 p = game::coords(inCar ? car : Entity(me));
    bool on = false, close = false;
    for (const Member& m : r.things)
        if (const Item* it = anyItem(m.id)) {
            if (game::dist(p, m.at.pos) > 120.f) continue;
            on = on || (inCar ? inBox(*it, m.at, p, 2.2f, 0.8f, 1.4f) : inBox(*it, m.at, p, 0.45f, 0.2f, 1.35f));
            close = close || (!inCar && inBox(*it, m.at, p, 1.6f, 1.0f, 2.0f));
        }
    if (touch) {
        if (on) r.touchLast = now;
        if (on && !r.on) { r.on = true; r.run->tell("touch"); }
        else if (!on && r.on && now - r.touchLast > 0.3) { r.on = false; r.run->tell("leave"); }
    }
    if (use && close) {
        const std::string t = "E  /  D-pad right: use";
        const float w = ui::textWidth(t, 0.016f) + ui::PX(24);
        ui::rect(0.5f - w * 0.5f, 0.80f, w, ui::PY(28), 0x0B0F14C8);
        ui::text(t, 0.5f, 0.80f + ui::PY(5), 0.016f, ui::kText, 1);
        if (ui::keyPressed('E') || ui::padPressed(ui::P_RIGHT)) r.run->tell("use");
    }
}
uint64_t runSig(const std::vector<Item*>& its, uint64_t stamp) {
    uint64_t sig = 14695981039346656037ull;
    auto mix = [&sig](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    auto word = [&](const std::string& s) { for (char c : s) mix(uint8_t(c)); mix(s.size() + 1000); };
    mix(stamp);
    word(its[0]->script);
    word(its[0]->args);
    for (const Item* it : its) {
        mix(it->id);
        mix(it->e.a);
        mix(uint64_t(it->life));
        for (float f : {it->pos.x, it->pos.y, it->pos.z, it->rot.x, it->rot.y, it->rot.z}) { uint32_t u; memcpy(&u, &f, 4); mix(u); }
        mix(uint64_t(it->collision) | uint64_t(it->visible) << 1 | uint64_t(it->invincible) << 2 | uint64_t(it->dynamic) << 3);
    }
    return sig;
}
void scriptsTick(double now, float dt) {
    script::launchTick(now);
    std::vector<std::pair<uint64_t, std::vector<Item*>>> want;
    std::map<uint64_t, size_t> at;
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list) {
            if (it.script.empty()) continue;
            const auto f = at.emplace(runKey(it), want.size());
            if (f.second) want.push_back({runKey(it), {}});
            want[f.first->second].second.push_back(&it);
        }
    if (want.empty() && g_runs.empty()) { script::g_outbox.clear(); return; }
    const double began = util::now();
    std::vector<std::string> mail;
    mail.swap(script::g_outbox);
    if (g_scriptsAgain)
        for (auto& r : g_runs) { runStop(*r); r->sig = 0; }
    if (g_scriptsAgain) g_slow.clear();
    g_scriptsAgain = false;
    for (auto& r : g_runs) r->seen = false;
    // All of them together get so much of a frame. Those that don't fit in go first in the next one.
    constexpr double kFrame = 0.03;
    static size_t s_first = 0;
    static double s_over = 0;
    size_t stoodAt = want.size();
    for (size_t n = 0; n < want.size(); ++n) {
        const size_t k = (s_first + n) % want.size();
        auto& w = want[k];
        std::vector<Item*>& its = w.second;
        // its first one is the one that was made first, however undo has shuffled the list
        std::sort(its.begin(), its.end(), [](const Item* a, const Item* b) { return a->id < b->id; });
        Run* r = nullptr;
        for (auto& x : g_runs)
            if (x->key == w.first) r = x.get();
        if (!r) {
            g_runs.push_back(std::make_unique<Run>());
            r = g_runs.back().get();
            r->key = w.first;
        }
        r->seen = true;
        const uint64_t stamp = scriptFile(its[0]->script, now).stamp, sig = runSig(its, stamp);
        bool busy = false, made = false;
        for (const Item* it : its) {
            busy = busy || it->ghost || it->held || it->remake || (it->life == WAITING && roomFor(it->kind));
            made = made || (it->life == MADE && game::exists(it->e));
            if (g_modOpen && std::find(g_sel.begin(), g_sel.end(), it->id) != g_sel.end()) busy = true;
        }
        if (sig != r->sig || busy) {
            runStop(*r);
            if (r->name != its[0]->script) r->params.clear();
            r->name = its[0]->script;
            r->error.clear();
            r->startAt = now + (r->sig ? 0.5 : 0.0);
            r->sig = sig;
            r->cost = 0;
            continue;
        }
        if (g_on && !g_scriptsEdit) { runStop(*r); continue; }
        const float away = game::dist(its[0]->pos, viewPoint());
        if (r->run && away > 450.f) { runStop(*r); continue; }  // it starts over when you're back
        if (!r->run && (!r->error.empty() || !made || now < r->startAt || away >= 400.f)) continue;
        if (!r->run) {
            const auto slow = g_slow.find(r->name);
            if (slow != g_slow.end() && slow->second == stamp) { r->error = "it made the game slow: Start Over tries it again"; continue; }
        }
        const double from = util::now();
        if (from - began > kFrame) {
            if (stoodAt == want.size()) stoodAt = k;
            if (r->run) {
                r->owed += dt;
                for (const std::string& s : mail)
                    if (r->late.size() < 64) r->late.push_back(s);
            }
            continue;
        }
        if (!r->run) {
            runStart(*r, its, now);
            r->cost += util::now() - from;
            continue;
        }
        r->run->frame();
        for (const std::string& s : r->late) r->run->message(s);
        r->late.clear();
        for (const std::string& s : mail) r->run->message(s);
        const float step = std::min(0.25f, r->owed + dt);
        r->owed = 0;
        r->run->step(step);
        runTouch(*r, now);
        r->run->fxTick(r->things.empty() ? Entity{} : r->things[0].e, r->things.empty() ? script::Pose{} : r->things[0].home);
        r->run->soundTick();
        r->cost = r->cost * 0.98 + (util::now() - from);
        if (!r->run->error.empty()) { runFailed(*r, r->run->error); continue; }
        runPlace(*r, step);
    }
    s_first = stoodAt == want.size() ? 0 : stoodAt;
    for (size_t i = 0; i < g_runs.size();) {
        if (g_runs[i]->seen) { ++i; continue; }
        runStop(*g_runs[i]);  // its script was taken off
        g_runs.erase(g_runs.begin() + long(i));
    }
    // too much for a second on end (one slow frame is nothing): the script that costs most goes, wherever it is
    const bool over = stoodAt != want.size() || util::now() - began > kFrame;
    s_over = over ? s_over + std::max(util::now() - began, double(dt)) : std::max(0.0, s_over - dt);
    if (s_over < 1.5) return;
    s_over = 0;
    std::map<std::string, double> cost;
    for (const auto& r : g_runs)
        if (r->run) cost[r->name] += r->cost;
    std::string worst;
    for (const auto& c : cost)
        if (worst.empty() || c.second > cost[worst]) worst = c.first;
    if (worst.empty()) return;
    for (auto& r : g_runs)
        if (r->run && r->name == worst) {
            r->run->slow = true;
            return runFailed(*r, "the scripts took too much of every frame, and this one most");
        }
}

void peopleTick(double now) {
    static std::vector<people::Who> s_all;
    static double s_next = 0;
    if (now >= s_next) {
        s_next = now + 0.5;
        s_all.clear();
        for (std::vector<Item>* list : {&g_items, &g_auto})
            for (const Item& it : *list)
                if (it.kind == PED && it.team && it.life == MADE && game::exists(it.e) && !people::down(it.e))
                    s_all.push_back({it.e, it.team, game::coords(it.e)});
    }
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list) {
            if (it.kind != PED || it.life != MADE || it.ghost || it.held || !game::exists(it.e) || !it.script.empty()) continue;
            people::Wish w;
            w.act = it.act;
            w.team = it.team;
            w.weapon = it.weapon;
            w.frozen = it.frozen;
            w.pos = it.pos;
            w.rot = it.rot;
            // where the map isn't loaded there's no ground: it isn't let go of there, whatever it's to do
            if (it.rel == REL_WAIT) continue;
            if (game::dist(game::coords(it.e), viewPoint()) > kRestFar) { it.ped.fails = 0; continue; }
            if (!it.ped.started && !yes(uint32_t(ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(it.e)))) continue;
            people::tick(it.ped, it.e, w, s_all, !g_on || g_fightsEdit, now);
        }
}
// Everything as the map has it: people on their feet again, loose things back, scripts from the start.
void putBack() {
    if (g_dragging) dragEnd();
    endMod();
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list) {
            if (it.life != MADE) continue;
            if (it.fromWorld && !it.own && it.kind != PED) {
                if (loose(it)) applyItem(it);
                continue;
            }
            if (!game::exists(it.e) || (it.kind == PED && (it.team || it.weapon || !it.act.empty() || people::down(it.e)))) {
                game::drop(it.e);
                Item fresh;
                static_cast<Placed&>(fresh) = it;
                it = fresh;
            } else if (loose(it)) applyItem(it);
        }
    g_scriptsAgain = true;
    util::notify("everything is back where the map has it");
}

// ============================================================================================
//  drawing
// ============================================================================================
bool project(Vector3 w, float* sx, float* sy) {
    // From the fly camera's own position, rotation and FOV (exact while the script camera renders).
    Vector3 cp;
    float yaw, pitch, fov;
    if (g_camMode == CAM_SCRIPT) { cp = g_camPos; yaw = g_yaw * kDeg; pitch = g_pitch * kDeg; fov = g_fov; }
    else {
        cp = CAM::GET_FINAL_RENDERED_CAM_COORD();
        const Vector3 r = CAM::GET_FINAL_RENDERED_CAM_ROT(2);
        yaw = g_camDegrees ? r.z * kDeg : r.z;
        pitch = g_camDegrees ? r.x * kDeg : r.x;
        fov = CAM::GET_FINAL_RENDERED_CAM_FOV();
        if (!(fov > 1.f && fov < 170.f)) fov = 50.f;
    }
    const Vector3 f = vec(-std::sin(yaw) * std::cos(pitch), std::cos(yaw) * std::cos(pitch), std::sin(pitch));
    const Vector3 r = vec(std::cos(yaw), std::sin(yaw), 0.f);
    const Vector3 u = vec(r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x);
    const Vector3 d = vec(w.x - cp.x, w.y - cp.y, w.z - cp.z);
    const float zf = d.x * f.x + d.y * f.y + d.z * f.z;
    if (zf < 0.1f) return false;
    const float th = std::tan(fov * 0.5f * kDeg);
    *sx = 0.5f + (d.x * r.x + d.y * r.y + d.z * r.z) / (zf * th * ui::winAspect()) * 0.5f;
    *sy = 0.5f - (d.x * u.x + d.y * u.y + d.z * u.z) / (zf * th) * 0.5f;
    return true;
}
void dottedLine(float x0, float y0, float x1, float y1, uint32_t c) {
    const float dx = (x1 - x0) / ui::PX(1), dy = (y1 - y0) / ui::PY(1);
    const float len = std::sqrt(dx * dx + dy * dy);
    const int n = std::max(2, std::min(90, int(len / 3.f)));
    for (int i = 0; i <= n; ++i) {
        const float t = float(i) / float(n);
        const float x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t;
        if (x < -0.01f || x > 1.01f || y < -0.01f || y > 1.01f) continue;
        ui::rect(x - ui::PX(1), y - ui::PY(1), ui::PX(2), ui::PY(2), c);
    }
}
void drawBox(const Item& it, uint32_t c) {  // one with no entity (yet) shows its box where it belongs
    Vector3 mn, mx;
    if (!modelBox(it.key, &mn, &mx)) { mn = vec(-0.5f, -0.5f, -0.5f); mx = vec(0.5f, 0.5f, 0.5f); }
    if (game::dist(game::exists(it.e) ? game::coords(it.e) : it.pos, camPos()) > 300.f) return;
    float sx[8], sy[8];
    bool ok[8];
    for (int i = 0; i < 8; ++i) {
        const Vector3 w = worldOf(it, vec(i & 1 ? mx.x : mn.x, i & 2 ? mx.y : mn.y, i & 4 ? mx.z : mn.z));
        ok[i] = project(w, &sx[i], &sy[i]);
    }
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto& ed : edges)
        if (ok[ed[0]] && ok[ed[1]]) dottedLine(sx[ed[0]], sy[ed[0]], sx[ed[1]], sy[ed[1]], c);
}
void drawBox(const Entity& e, uint64_t key, uint32_t c) {
    if (!game::exists(e)) return;
    Item it;
    it.e = e;
    it.key = key;
    drawBox(it, c);
}
void drawGizmo(const Entity& e) {
    if (!game::exists(e)) return;
    float ox, oy;
    if (!project(game::coords(e), &ox, &oy)) return;
    const Vector3 axes[3] = {vec(1.5f, 0, 0), vec(0, 1.5f, 0), vec(0, 0, 1.5f)};
    const uint32_t cols[3] = {0xFF4040FF, 0x40FF60FF, 0x4080FFFF};
    for (int i = 0; i < 3; ++i) {
        float x, y;
        if (project(ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, axes[i]), &x, &y)) dottedLine(ox, oy, x, y, cols[i]);
    }
}
const char* stateText(const Item& it) {
    return missing(it) ? "  (not made)" : it.life == WAITING ? (roomFor(it.kind) ? "  (being made)" : "  (waits for room)") : "";
}
void drawHud() {
    // crosshair: white nothing, blue a world object, yellow one of yours, green placing
    uint32_t cc = 0xFFFFFFD0;
    if (g_pv.on) cc = 0x40FF80FF;
    else if (g_hoverId) cc = 0xFFD040FF;
    else if (g_hoverWorld.valid()) cc = 0x40A0FFFF;
    ui::rect(0.5f - ui::PX(8), 0.5f - ui::PY(1), ui::PX(16), ui::PY(2), cc);
    ui::rect(0.5f - ui::PX(1), 0.5f - ui::PY(8), ui::PX(2), ui::PY(16), cc);

    if (g_showBoxes) {
        if (g_pv.on) drawBox(g_pv.e, g_pv.key, 0x40FF80FF);
        for (uint32_t id : g_sel)
            if (Item* it = item(id)) drawBox(*it, 0xFFB020FF);
        if (g_hoverId && std::find(g_sel.begin(), g_sel.end(), g_hoverId) == g_sel.end())
            if (Item* it = item(g_hoverId)) drawBox(*it, 0xFFFFFFE0);
        if (g_hoverWorld.valid() && !g_pv.on) drawBox(g_hoverWorld, game::modelOf(g_hoverWorld), 0x40A0FFC0);
    }
    if (g_showGizmo && g_sel.size() == 1)
        if (Item* it = item(g_sel[0])) drawGizmo(it->e);

    // what the crosshair is on
    std::string look;
    if (g_pv.on) look = "Placing: " + g_pv.model + (g_pv.spawning ? "  (loading...)" : "");
    else if (g_hoverId) { if (Item* it = item(g_hoverId)) look = util::fmt("#%u  %s%s", it->id, it->model.c_str(), stateText(*it)); }
    else if (g_hoverWorld.valid()) look = "World: " + modelLabel(game::modelOf(g_hoverWorld));
    else if (g_hitWater) look = "Water";
    if (!look.empty()) {
        if (g_hitWater && look != "Water") look += "   on water";
        if (g_hitOk) look += util::fmt("   %.1f m", game::dist(camPos(), g_hit));
        const float w = ui::textWidth(look, 0.015f) + ui::PX(20);
        ui::rect(0.5f - w * 0.5f, 0.53f, w, ui::PY(24), 0x0B0F14C8);
        ui::text(look, 0.5f, 0.53f + ui::PY(4), 0.015f, ui::kText, 1);
    }

    // status, top right
    std::vector<std::string> st;
    st.push_back(util::fmt("Map: %s%s   %zu items", g_mapName.c_str(), g_dirty ? " *" : "", g_items.size()));
    st.push_back(util::fmt("%s   Grid %s   Angle %s%s", g_rotateMode ? "ROTATE" : "MOVE", kGridNames[size_t(g_gridIdx)].c_str(),
                           kAngleNames[size_t(g_angleIdx)].c_str(), g_surfaceSnap ? "   Surface" : ""));
    st.push_back(util::fmt("Camera %.1fx%s", g_camSpeed, g_camMode == CAM_NOCLIP ? " (no-clip)" : ""));
    if (!g_sel.empty()) {
        if (Item* it = item(g_sel[0])) {
            st.push_back(g_sel.size() == 1 ? util::fmt("Selected #%u %s", it->id, it->model.c_str()) : util::fmt("Selected %zu items", g_sel.size()));
            st.push_back(util::fmt("XYZ %.2f %.2f %.2f   P/R/Y %.0f %.0f %.0f", it->pos.x, it->pos.y, it->pos.z, it->rot.x, it->rot.y, it->rot.z));
        }
    }
    if (g_queued) st.push_back(util::fmt("Creating %zu...", g_queued));
    std::vector<std::string> warn;  // under the rest, in amber
    for (int kind : {int(VEHICLE), int(PED)}) {
        const Count& c = g_count[kind];
        if (c.n < 1) continue;
        const std::string s = util::fmt("%s %d / %d", kind == VEHICLE ? "Vehicles" : "Peds", c.n, c.limit);
        if (c.n >= c.limit - 10) warn.push_back(s + (c.n >= c.limit ? "  full" : "  almost full"));
        else st.push_back(s);
    }
    {
        size_t running = 0, stopped = 0;
        for (const auto& r : g_runs) { running += r->run ? 1 : 0; stopped += r->error.empty() ? 0 : 1; }
        if (running) st.push_back(util::fmt("Scripts %zu", running));
        if (stopped) warn.push_back(util::fmt("%zu script%s stopped: Selection > Script says why", stopped, stopped == 1 ? "" : "s"));
    }
    if (g_noRoom) warn.push_back(util::fmt("%zu wait for room", g_noRoom));
    if (g_missing) warn.push_back(util::fmt("%zu not made: Current Map > Try Again", g_missing));
    const size_t plain = st.size();
    st.insert(st.end(), warn.begin(), warn.end());
    float y = 0.03f;
    for (size_t i = 0; i < st.size(); ++i) {
        const std::string& s = st[i];
        const float w = ui::textWidth(s, 0.0145f) + ui::PX(20);
        ui::rect(0.985f - w, y, w, ui::PY(22), 0x0B0F14C0);
        ui::text(s, 0.985f - ui::PX(10), y + ui::PY(4), 0.0145f, i >= plain ? ui::kAccent2 : ui::kText, 2);
        y += ui::PY(24);
    }

    if (g_showHelp && ui::usingPad()) {
        std::string h = g_pv.on ? "A place   LB/RB turn   R3 tilt mode (d-pad tilts)   B back to the list"
                                : "A select (hold: drag)   LB/RB turn   D-pad up/down raise, left/right slide   R3 move/rotate   Y copy   "
                                  "X delete   Start undo  LT+Start redo";
        if (g_dragging) h = "Dragging   D-pad up/down farther / nearer   LB/RB turn   let go of A to put it down";
        if (ui::menuVisible()) h = ui::padMenuFocus() ? "MENU: d-pad choose  A select  B back   (move a stick: A works the world)"
                                                      : "WORLD: " + h + (g_dragging ? "" : "   (d-pad: back to the menu)");
        h += "   |   L stick fly  R stick look  RT/LT up/down  L3 fast  View menu  LB+R3 leave";
        const float w = ui::textWidth(h, 0.0130f) + ui::PX(24);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(24), 0x0B0F14C8);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(2), ui::kAccent);
        ui::text(h, 0.5f, 0.955f + ui::PY(5), 0.0130f, ui::kText, 1);
    } else if (g_showHelp) {
        std::string h = g_pv.on ? "LMB/F place   Wheel or Z/X turn   Tab tilt mode (IJKL tilt)   T magnet   Esc stop placing"
                                : "LMB select (hold: drag)   F select   Shift add   IJKL move   U/O down/up   Z/X turn   Tab move/rotate   C copy   Del delete   "
                                  "G ground   T stick   Ctrl+Z / Y undo / redo   Ctrl+S save   Wheel turn / fly speed";
        if (g_dragging) h = "Dragging   Wheel nearer / farther   Shift+Wheel or Z/X turn   let go to put it down";
        h += "   |   WASD fly  Q/E down/up  Shift fast  H menu  " + kKeyNames[size_t(g_keyIdx)] + " leave";
        const float w = ui::textWidth(h, 0.0130f) + ui::PX(24);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(24), 0x0B0F14C8);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(2), ui::kAccent);
        ui::text(h, 0.5f, 0.955f + ui::PY(5), 0.0130f, ui::kText, 1);
    }
}

// ============================================================================================
//  menus
// ============================================================================================
int g_listPage = -1, g_selPage = -1, g_mapPage = -1, g_loadPage = -1;
int g_mapKindPage = -1, g_mapItemsPage = -1, g_mapHidePage = -1;  // under Current Map
enum ListMode { LIST_CATEGORY, LIST_SEARCH, LIST_FAVS, LIST_RECENT };
int g_listKind = PROP, g_listMode = LIST_CATEGORY;
std::string g_listCat, g_query;
std::vector<int> g_listModels;  // catalogue indexes shown on the list page
int g_lastListSel = -1;
double g_listSelAt = 0;
// Selection page: what its rows show and change. Set from the item every frame, never pointers into it (the list moves
// in memory when something is added), and a change goes through a step of its own, so undo knows it.
float g_ex, g_ey, g_ez, g_rp, g_rr, g_ry;
bool g_eFrozen = true, g_eCollision = true, g_eVisible = true, g_eInvincible = false;
std::vector<uint32_t> g_selShown;
int g_lineCount = 5, g_lineAxis = 0, g_circleCount = 8, g_gridRows = 3, g_gridCols = 3;
float g_lineGap = 0.f, g_circleRadius = 5.f;
bool g_circleFace = true;
bool g_confirmNew = false;
double g_confirmAt = 0;

bool matches(const CatModel& m, const std::string& q) {
    const std::string hay = util::lower(m.name + " " + m.category);
    for (const std::string& alt : util::split(util::lower(q), '|')) {
        bool all = true, any = false;
        for (const std::string& w : util::split(alt, ' ')) {
            const std::string t = util::trim(w);
            if (t.empty()) continue;
            any = true;
            if (hay.find(t) == std::string::npos) { all = false; break; }
        }
        if (any && all) return true;
    }
    return false;
}
std::string sizeText(const CatModel& m) {
    if (!m.box) return "";
    return util::fmt("%.1fx%.1fx%.1f", m.bmax.x - m.bmin.x, m.bmax.y - m.bmin.y, m.bmax.z - m.bmin.z);
}
void openList(int kind, int mode, const std::string& cat) {
    g_listKind = kind;
    g_listMode = mode;
    g_listCat = cat;
}
void buildList(ui::Page& p) {
    g_listModels.clear();
    if (g_listMode == LIST_FAVS) {
        p.title = "Favourites";
        for (auto& n : g_favs) { const int i = findCatByName(n); if (i >= 0) g_listModels.push_back(i); }
    } else if (g_listMode == LIST_RECENT) {
        p.title = "Recently Used";
        for (auto& n : g_recent) { const int i = findCatByName(n); if (i >= 0) g_listModels.push_back(i); }
    } else if (g_listMode == LIST_SEARCH) {
        p.title = "Search: " + g_query;
        for (size_t i = 0; i < g_cat.size() && g_listModels.size() < 2000; ++i)
            if (g_cat[i].kind == g_listKind && matches(g_cat[i], g_query)) g_listModels.push_back(int(i));
    } else {
        p.title = g_listCat;
        for (size_t i = 0; i < g_cat.size(); ++i)
            if (g_cat[i].kind == g_listKind && g_cat[i].category == g_listCat) g_listModels.push_back(int(i));
    }
    for (int idx : g_listModels) {
        const CatModel& m = g_cat[size_t(idx)];
        p.action((isFav(m.name) ? "* " : "") + m.name,
                 std::string("Enter: place it at the crosshair (click to put it down). B: favourite. ") +
                     (g_listMode != LIST_CATEGORY ? "Category: " + m.category + "." : ""),
                 [idx] {
                     startPlacing(g_cat[size_t(idx)]);
                     if (ui::usingPad()) ui::setMenuVisible(false);  // pad: A now places; B brings the list back
                 });
        const std::string sz = sizeText(m);
        if (!sz.empty()) p.val([sz] { return sz; });
    }
    g_lastListSel = -1;
}
void listTick(double now) {
    if (ui::current() != g_listPage || g_listModels.empty() || ui::textInputActive()) return;
    ui::Page& p = ui::get(g_listPage);
    if (p.sel < 0 || p.sel >= int(g_listModels.size())) return;
    if (ui::keyPressed('B')) {
        toggleFav(g_cat[size_t(g_listModels[size_t(p.sel)])].name);
        const int keep = p.sel, scroll = p.scroll;
        ui::refresh();
        ui::get(g_listPage).sel = keep;
        ui::get(g_listPage).scroll = scroll;
    }
    if (p.sel != g_lastListSel) { g_lastListSel = p.sel; g_listSelAt = now; }
    // live preview: the chosen row's model appears at the crosshair a moment after you stop scrolling
    if (g_livePreview && g_listSelAt > 0 && now - g_listSelAt > 0.35) {
        g_listSelAt = 0;
        const CatModel& m = g_cat[size_t(g_listModels[size_t(p.sel)])];
        if (!g_pv.on || g_pv.key != m.key) startPlacing(m);
    }
}

void flyTo(const Item& src) {
    const Item it = asItIs(src);
    const Vector3 b = vec(-std::sin(g_yaw * kDeg) * 6.f, std::cos(g_yaw * kDeg) * 6.f, 0);
    g_camPos = vec(it.pos.x - b.x, it.pos.y - b.y, it.pos.z + 2.5f);
    g_pitch = -20.f;
}

void syncFields() {
    if (ui::current() != g_selPage) return;
    if (g_sel != g_selShown) ui::refresh();
    if (g_sel.size() != 1) return;
    if (const Item* i = item(g_sel[0])) {
        const Item it = asItIs(*i);
        g_ex = it.pos.x; g_ey = it.pos.y; g_ez = it.pos.z;
        g_rp = it.rot.x; g_rr = it.rot.y; g_ry = it.rot.z;
        g_eFrozen = it.frozen;
        g_eCollision = it.collision;
        g_eVisible = it.visible;
        g_eInvincible = it.invincible;
    }
}
// Copies of the selection's items, asked for all at once.
void addCopies(const char* what, const std::vector<Placed>& copies) {
    endMod();
    for (const Placed& c : copies) addItem(c);
    recordAdded(what, copies);
}
Placed copyOf(const Item& src) {
    Placed c = asItIs(src);
    c.id = newId();
    c.fromWorld = false;  // the copy is the editor's own
    c.group = 0;          // ... and no part of that structure
    return c;
}

// ---- Script and People: pages under Selection ----
int g_scriptPage = -1, g_scriptListPage = -1, g_peoplePage = -1, g_actPage = -1;
bool g_asOne = true;
constexpr size_t kParams = 24;
float g_pNum[kParams];
int g_pPick[kParams];
bool g_pOn[kParams];
int g_pTeam = 0, g_pWeapon = 0;
uint64_t g_pageSig = 0;

// What the page is about: the selection, and the rest of a structure one of them belongs to.
std::vector<uint32_t> withStructure() {
    std::vector<uint32_t> ids = g_sel;
    for (uint32_t id : g_sel)
        if (const Item* a = item(id); a && a->group)
            for (const Item& b : g_items)
                if (b.group == a->group && std::find(ids.begin(), ids.end(), b.id) == ids.end()) ids.push_back(b.id);
    return ids;
}
std::vector<uint32_t> selectedPeds() {
    std::vector<uint32_t> ids;
    for (uint32_t id : g_sel)
        if (const Item* it = item(id); it && it->kind == PED) ids.push_back(id);
    return ids;
}
void setScript(const std::string& name) {
    const std::vector<uint32_t> ids = withStructure();
    uint32_t group = 0;
    bool same_ = true;
    for (uint32_t id : ids)
        if (const Item* it = item(id)) {
            if (!group) group = it->group;
            same_ = same_ && it->group == group;
        }
    if (ids.size() < 2) group = 0;
    else if (g_sel.size() > 1 && !g_asOne) group = 0;  // with one selected the row isn't there: a structure stays one
    else if (!group || !same_) group = g_nextGroup++;
    changeThese("script", ids, [&](Item& i) {
        if (i.script != name) i.args.clear();
        i.script = name;
        i.group = name.empty() ? 0 : group;
        i.fixedOnly = false;
    });
}
std::string argOf(const std::string& args, const std::string& name) {
    for (const std::string& a : util::split(args, ';')) {
        const size_t eq = a.find('=');
        if (eq != std::string::npos && a.substr(0, eq) == name) return a.substr(eq + 1);
    }
    return {};
}
std::string withArg(const std::string& args, const std::string& name, const std::string& v) {
    std::string o;
    bool done = false;
    for (const std::string& a : util::split(args, ';')) {
        const size_t eq = a.find('=');
        if (eq == std::string::npos) continue;
        const bool it = a.substr(0, eq) == name;
        done = done || it;
        o += (o.empty() ? "" : ";") + (it ? name + "=" + v : a);
    }
    return done ? o : o + (o.empty() ? "" : ";") + name + "=" + v;
}
std::string paramText(const script::Param& p, size_t i) {
    if (p.kind == script::Param::SWITCH) return g_pOn[i] ? "1" : "0";
    if (p.kind == script::Param::CHOICE) return p.opts[size_t(std::max(0, std::min(int(p.opts.size()) - 1, g_pPick[i])))];
    return util::fmt("%.7g", g_pNum[i]);
}
void syncParams(const Item& it, const Run* r) {
    if (!r) return;
    for (size_t i = 0; i < r->params.size() && i < kParams; ++i) {
        const script::Param& p = r->params[i];
        const std::string v = argOf(it.args, p.name);
        if (p.kind == script::Param::SWITCH) g_pOn[i] = v.empty() ? p.def != 0 : v != "0";
        else if (p.kind == script::Param::CHOICE) {
            g_pPick[i] = int(p.def);
            for (size_t k = 0; k < p.opts.size(); ++k)
                if (p.opts[k] == v) g_pPick[i] = int(k);
        } else g_pNum[i] = v.empty() ? float(p.def) : float(std::max(p.mn, std::min(p.mx, atof(v.c_str()))));
    }
}
std::string scriptState(const Item& it) {
    const Run* r = runOf(it);
    if (it.script.empty()) return "none";
    if (!r) return it.script;
    return it.script + (!r->error.empty() ? "  (stopped)" : r->run ? "  (running)" : g_on && !g_scriptsEdit ? "  (when you leave)" : "  (starts soon)");
}
std::string aboutScript(const std::string& name) {  // the comment it begins with
    const auto lines = util::readLines(util::scriptsDir() + util::toWide(name) + L".lua");
    std::string o;
    for (size_t i = 0; i < lines.size() && i < 4; ++i) {
        if (lines[i].rfind("--", 0) != 0) break;
        o += (o.empty() ? "" : " ") + util::trim(lines[i].substr(2));
    }
    return o.size() > 260 ? o.substr(0, 260) : o;
}
void buildScript(ui::Page& p) {
    const Item* it = g_sel.empty() ? nullptr : item(g_sel[0]);
    if (!it) {
        p.info("Nothing selected", "Click something you placed first.");
        return;
    }
    const uint32_t id = it->id;
    const Run* r = runOf(*it);
    const size_t n = withStructure().size();
    std::string about = "A script makes it move, turn, light up, launch you... Choose one here; you can write your own in Lua.";
    if (r && !r->error.empty()) about = "Stopped: " + r->error;
    else if (!it->script.empty()) about = aboutScript(it->script);
    p.link("Script", g_scriptListPage, about).val([id] { const Item* i = item(id); return i ? scriptState(*i) : std::string(); });
    if (r)
        for (size_t i = 0; i < r->params.size() && i < kParams; ++i) {
            const script::Param& q = r->params[i];
            auto changed = [id, i, q] {
                const Item* x = item(id);
                if (!x) return;
                const std::string name = x->script, v = paramText(q, i);
                changeThese("setting", withStructure(), [&](Item& y) { if (y.script == name) y.args = withArg(y.args, q.name, v); });
            };
            if (q.kind == script::Param::SWITCH) p.toggle(q.name, &g_pOn[i], q.desc, changed);
            else if (q.kind == script::Param::CHOICE) p.list(q.name, &g_pPick[i], q.opts, q.desc, changed);
            else p.real(q.name, &g_pNum[i], float(q.mn), float(q.mx), float(q.step), q.step >= 1 ? "%.0f" : "%.2f", q.desc, changed);
        }
    syncParams(*it, r);
    if (g_sel.size() > 1)
        p.toggle("Move As One", &g_asOne, "On: everything selected is one structure, moved together around its middle (a wheel, a ship, a house). "
                                          "Off: each one does it by itself. Choose the script after this.");
    if (it->group && n > g_sel.size())
        p.action("Select Whole Structure", "Everything this script moves together.", [] { g_sel = withStructure(); ui::refresh(); }).val([n] { return util::fmt("%zu", n); });
    if (!it->script.empty()) {
        p.action("Start Over", "All scripts from the beginning.", [] { g_scriptsAgain = true; });
        p.action("Take Script Off", "It stands still again, where you put it.", [] { setScript(""); ui::refresh(); });
    }
    p.toggle("Scripts While Editing", &g_scriptsEdit, "Off: they wait until you leave the editor.", saveSettings);
    p.info("Your Own Scripts", "Put .lua files in mods\\IMZMapEditor\\Scripts. HOW-TO.txt there shows how; a script you save is started again at once.");
}
void buildScriptList(ui::Page& p) {
    const Item* it = g_sel.empty() ? nullptr : item(g_sel[0]);
    const std::string now_ = it ? it->script : std::string();
    p.action("None", "No script: it stands still.", [] { setScript(""); ui::pop(); });
    for (const std::string& f : util::listFiles(util::scriptsDir(), L"*.lua")) {
        const std::string name = scriptName(f.substr(0, f.size() - 4));
        if (name.empty()) continue;
        p.action((name == now_ ? "* " : "") + name, aboutScript(name), [name] { setScript(name); ui::pop(); });
        if (name == now_) p.sel = int(p.rows.size()) - 1;
    }
    if (p.rows.size() == 1) p.info("No scripts here", "Copy the Scripts folder that comes with the editor into mods\\IMZMapEditor.");
}
void buildPeople(ui::Page& p) {
    const std::vector<uint32_t> ids = selectedPeds();
    const Item* it = ids.empty() ? nullptr : item(ids[0]);
    if (!it) {
        p.info("No people selected", "Click a ped you placed first.");
        return;
    }
    const uint32_t id = it->id;
    if (ids.size() > 1) p.info("People", "What you choose here is for all of them.", [n = ids.size()] { return util::fmt("%zu", n); });
    p.link("Does", g_actPage, "What it does all day: sit, dance, smoke, walk around...").val([id] {
        const Item* i = item(id);
        const people::Act* a = i ? people::findAct(i->act) : nullptr;
        return a ? a->label : i ? i->act : std::string();
    });
    g_pTeam = it->team;
    g_pWeapon = people::weaponIndex(it->weapon);
    p.list("Side", &g_pTeam, people::kTeamNames,
           "Your Friend fights your enemies. Your Enemy attacks you. Red and Blue attack each other. They can be hurt, and fight when you leave the editor.", [] {
               changeThese("side", selectedPeds(), [](Item& i) {
                   i.team = g_pTeam;
                   if (g_pTeam) i.frozen = i.invincible = false;  // or it can't go after anyone, nor lose
               });
           });
    std::vector<std::string> names;
    for (const people::Weapon& w : people::kWeapons) names.push_back(w.label);
    p.list("Weapon", &g_pWeapon, names, "What it carries. Without one it fights with its hands.", [] {
        changeThese("weapon", selectedPeds(), [](Item& i) { i.weapon = people::kWeapons[size_t(g_pWeapon)].hash; });
    });
    p.toggle("Fights While Editing", &g_fightsEdit, "Off: they keep the peace until you leave the editor.", saveSettings);
    p.action("Put Everything Back", "After a fight: everyone alive and in place again, loose things back, scripts from the start.", putBack);
}
void buildActs(ui::Page& p) {
    const std::vector<uint32_t> ids = selectedPeds();
    const Item* it = ids.empty() ? nullptr : item(ids[0]);
    for (const people::Act& a : people::g_acts) {
        std::string d = a.needs.empty() ? "" : "Put it at " + a.needs + ". ";
        if (people::needsFeet(a.id)) d += "Frozen goes off: it walks.";
        p.action((it && it->act == a.id ? "* " : "") + (a.group.empty() ? "" : a.group + ": ") + a.label, d, [id = a.id] {
            changeThese("what it does", selectedPeds(), [&](Item& i) {
                const bool walked = people::needsFeet(i.act);
                i.act = id;
                if (people::needsFeet(id)) i.frozen = false;
                else if (walked && !i.team) i.frozen = true;  // as it was before it walked
            });
            ui::pop();
        });
        if (!a.needs.empty()) p.val([t = a.needs] { return t; });
        if (it && it->act == a.id) p.sel = int(p.rows.size()) - 1;
    }
}
// before the menu takes its keys: the page is about what's selected now
void syncThings() {
    const int page = ui::current();
    if (page != g_scriptPage && page != g_peoplePage) { g_pageSig = 0; return; }
    uint64_t sig = 14695981039346656037ull;
    auto mix = [&sig](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    auto word = [&](const std::string& s) { for (char c : s) mix(uint8_t(c)); mix(s.size() + 1000); };
    mix(uint64_t(page) + 1);
    for (uint32_t id : g_sel) mix(id);
    const Item* it = g_sel.empty() ? nullptr : item(g_sel[0]);
    const Run* r = it ? runOf(*it) : nullptr;
    if (it) { word(it->script); mix(it->group); }
    if (r) {
        word(r->error);
        for (const script::Param& p : r->params) { word(p.name); word(p.desc); mix(uint64_t(int64_t(p.mn * 1000))); mix(uint64_t(int64_t(p.mx * 1000))); for (auto& o : p.opts) word(o); }
    }
    if (sig != g_pageSig) ui::refresh();
    g_pageSig = sig;
    if (page == g_scriptPage && it) syncParams(*it, r);
    if (page == g_peoplePage) {
        const std::vector<uint32_t> ids = selectedPeds();
        if (const Item* a = ids.empty() ? nullptr : item(ids[0])) { g_pTeam = a->team; g_pWeapon = people::weaponIndex(a->weapon); }
    }
}

void buildSelection(ui::Page& p) {
    g_selShown = g_sel;
    if (g_sel.empty()) {
        p.info("Nothing selected", "Look at something you placed and click (or press F). Shift+click adds to the selection.");
        p.action("Select Everything", "Select every item of this map.", [] {
            g_sel.clear();
            for (auto& it : g_items) g_sel.push_back(it.id);
            ui::refresh();
        });
        return;
    }
    if (g_sel.size() == 1) {
        Item* it = item(g_sel[0]);
        if (!it) return;
        const uint32_t id = it->id;
        p.info("Model", "", [id] { Item* i = item(id); return i ? i->model + stateText(*i) : std::string(); });
        auto setX = [] { editSelection("move", [](Item& i) { i.pos.x = g_ex; }); };
        auto setY = [] { editSelection("move", [](Item& i) { i.pos.y = g_ey; }); };
        auto setZ = [] { editSelection("move", [](Item& i) { i.pos.z = g_ez; }); };
        auto setPitch = [] { editSelection("turn", [](Item& i) { i.rot.x = g_rp; }); };
        auto setRoll = [] { editSelection("turn", [](Item& i) { i.rot.y = g_rr; }); };
        auto setYaw = [] { editSelection("turn", [](Item& i) { i.rot.z = g_ry; }); };
        const float step = kGrid[g_gridIdx] > 0 ? kGrid[g_gridIdx] : 0.1f;
        const float astep = kAngle[g_angleIdx] > 0 ? kAngle[g_angleIdx] : 5.f;
        p.real("Position X", &g_ex, -20000.f, 20000.f, step, "%.2f", "Left / Right moves it along the world X axis.", setX);
        p.real("Position Y", &g_ey, -20000.f, 20000.f, step, "%.2f", "Left / Right moves it along the world Y axis.", setY);
        p.real("Position Z", &g_ez, -500.f, 3000.f, step, "%.2f", "Left / Right moves it up and down.", setZ);
        p.real("Pitch", &g_rp, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Tilt forward / back.", setPitch);
        p.real("Roll", &g_rr, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Tilt sideways.", setRoll);
        p.real("Yaw", &g_ry, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Turn.", setYaw);
        p.action("Type Exact Position...", "Type X Y Z with spaces between.", [id] {
            if (!item(id)) return;
            ui::textInput("Position X Y Z:", util::fmt("%.2f %.2f %.2f", g_ex, g_ey, g_ez), [id](const std::string& s) {
                float x, y, z;
                if (g_sel.size() != 1 || g_sel[0] != id) return;
                if (sscanf(s.c_str(), "%f %f %f", &x, &y, &z) == 3 && std::isfinite(x + y + z))
                    editSelection("move", [&](Item& i) { i.pos = vec(x, y, z); });
            });
        });
        p.toggle("Frozen", &g_eFrozen, "On: stays exactly where it is. Off: physics (falls, can be knocked over). The map is saved with the "
                                       "place you put it, not where it rolled to: turn Frozen on again to keep that.",
                 [] {
                     if (g_eFrozen) editSelection("freeze", [](Item& i) { i.frozen = true; });  // where it lies now
                     else switchSelection("unfreeze", [](Item& i) { i.frozen = false; });
                 });
        p.toggle("Collision", &g_eCollision, "Off: you and cars pass through it (and with Frozen off it falls through the ground).",
                 [] { switchSelection("collision", [](Item& i) { i.collision = g_eCollision; }); });
        p.toggle("Visible", &g_eVisible, "Off: invisible but still solid (an invisible wall or ramp).",
                 [] { switchSelection("visible", [](Item& i) { i.visible = g_eVisible; }); });
        p.toggle("Invincible", &g_eInvincible, "Can't be damaged or destroyed.",
                 [] { switchSelection("invincible", [](Item& i) { i.invincible = g_eInvincible; }); });
    } else {
        p.info("Selected", "", [] { return util::fmt("%zu items", g_sel.size()); });
        p.action("Freeze All", "Every selected item stays where it is.", [] {
            editSelection("freeze", [](Item& i) { i.frozen = true; });
        });
        p.action("Unfreeze All", "Physics on for every selected item.", [] {
            switchSelection("unfreeze", [](Item& i) { i.frozen = false; });
        });
    }
    if (!selectedPeds().empty())
        p.link("What It Does", g_peoplePage, "People: sit, dance, walk around; friend, enemy or a team; a weapon.").val([] {
            const std::vector<uint32_t> ids = selectedPeds();
            const Item* i = ids.empty() ? nullptr : item(ids[0]);
            const people::Act* a = i ? people::findAct(i->act) : nullptr;
            return a ? a->label : std::string();
        });
    p.link("Script", g_scriptPage, "Make it move: turn, lift, swing, open like a door, launch you. Ready ones, or your own in Lua.").val([] {
        const Item* i = g_sel.empty() ? nullptr : item(g_sel[0]);
        return i ? scriptState(*i) : std::string();
    });
    p.action("Stick To Nearest", "Flush against the nearest of your items, turned the same way, edges in line. Key: T.", [] { stickSelection(); ui::refresh(); });
    p.action("Snap To Ground", "Stand it level on what is right under it: the ground, a roof, the water, another prop. Key: G.", [] { snapSelectionToGround(); ui::refresh(); });
    p.action("Copy", "Pick up a copy of it to place (same rotation). Key: C.", [] { if (Item* i = item(g_sel[0])) copyToPreview(*i); });
    p.action("Duplicate In Place", "A copy of everything selected at the same spot; the copies get selected.", [] {
        std::vector<uint32_t> fresh;
        std::vector<Placed> copies;
        std::map<uint32_t, uint32_t> groups;  // a structure's copy is another structure
        std::vector<uint32_t> from = g_sel;
        std::sort(from.begin(), from.end());  // a structure's first one stays its first
        for (uint32_t id : from)
            if (Item* i = item(id)) {
                copies.push_back(copyOf(*i));
                if (i->group) {
                    uint32_t& g = groups[i->group];
                    if (!g) g = g_nextGroup++;
                    copies.back().group = g;
                }
                fresh.push_back(copies.back().id);
            }
        addCopies("duplicate", copies);
        g_sel = fresh;
        util::notify("duplicated %zu (move them with RMB or IJKL)", fresh.size());
    });
    p.action("Add To Favourites", "Its model goes to Place Prop > Favourites.", [] { if (Item* i = item(g_sel[0])) toggleFav(i->model); });
    p.action("Fly Camera To It", "Puts the camera 6 m away, looking at it.", [] { if (Item* i = item(g_sel[0])) flyTo(*i); });
    p.action("Delete", "Remove it from the map. Key: Delete. Ctrl+Z brings it back.", [] { deleteItems(g_sel); });
    p.action("Clear Selection", "Key: Esc.", [] { g_sel.clear(); ui::refresh(); });
}

// Current Map: what you put on the map, by kind and then by the category its model has in the Place lists.
struct MapList {
    int kind = PROP;
    bool all = true;
    std::string cat;
} g_mapList;
std::vector<uint32_t> g_mapRows;  // the open list's rows: the item of each, 0 for a row that isn't one
uint32_t g_mapCur = 0;            // the item under the menu cursor
bool g_mapMoved = false;          // you moved the cursor, and what it came to isn't selected yet
std::vector<uint32_t> g_mapSelSeen;
const char* const kKindTitles[3] = {"Props", "Vehicles", "Peds"};
const char* const kNoCategory = "Not In The Lists";

std::string categoryOf(const Item& it) {
    const int c = findCat(it.key);
    return c >= 0 && g_cat[size_t(c)].kind == it.kind ? g_cat[size_t(c)].category : std::string(kNoCategory);
}
std::string whereText(const Item& it) {
    return missing(it) ? std::string("not made") : it.life == WAITING ? std::string("waiting") : util::fmt("%.0f m", game::dist(asItIs(it).pos, camPos()));
}
void openMapList(bool all, const std::string& cat) {
    g_mapList.all = all;
    g_mapList.cat = cat;
    g_mapCur = g_sel.size() == 1 ? g_sel[0] : 0;  // opens on what's selected, if that is in it
    g_mapSelSeen = g_sel;
    g_mapMoved = false;
}
void buildMapItems(ui::Page& p) {
    const int kind = g_mapList.kind;
    p.title = std::string("Current Map: ") + (g_mapList.all ? kKindTitles[kind] : g_mapList.cat);
    std::vector<const Item*> list;
    for (const Item& it : g_items)
        if (it.kind == kind && (g_mapList.all || categoryOf(it) == g_mapList.cat)) list.push_back(&it);
    std::sort(list.begin(), list.end(), [](const Item* a, const Item* b) { return a->model != b->model ? a->model < b->model : a->id < b->id; });
    g_mapRows.assign(1, 0);
    if (list.empty()) {
        p.info("Nothing here", "Nothing of this list is on the map now.");
        return;
    }
    p.action("Select All Of These", "Selects everything in this list and opens Selection: freeze, copy or delete them together.", [] {
        if (g_dragging) dragEnd();
        g_sel.clear();
        for (uint32_t id : g_mapRows)
            if (id) g_sel.push_back(id);
        g_mapMoved = false;
        ui::push(g_selPage);
    }).val([n = list.size()] { return util::fmt("%zu", n); });
    for (const Item* it : list) {
        const uint32_t id = it->id;
        g_mapRows.push_back(id);
        p.action(util::fmt("#%u  %s", id, it->model.c_str()),  // the number first: long names are cut at the end
                
                 "Enter: go to it and edit it (position, rotation, frozen, copy...). Delete: remove it. G: stand it on what is under it.", [id] {
            Item* i = item(id);
            if (!i) return;
            if (g_dragging) dragEnd();
            endPreview();
            g_sel = {id};
            g_mapCur = id;
            g_mapMoved = false;
            flyTo(*i);
            ui::push(g_selPage);
        });
        p.val([id] { const Item* i = item(id); return i ? whereText(*i) : std::string(); });
    }
    if (g_mapCur) {  // the cursor stays on its item when others come and go
        const auto at = std::find(g_mapRows.begin(), g_mapRows.end(), g_mapCur);
        if (at != g_mapRows.end()) p.sel = int(at - g_mapRows.begin());
    }
}
void buildMapKind(ui::Page& p) {
    const int kind = g_mapList.kind;
    p.title = std::string("Current Map: ") + kKindTitles[kind];
    std::map<std::string, size_t> n;
    size_t total = 0;
    for (const Item& it : g_items)
        if (it.kind == kind) { ++n[categoryOf(it)]; ++total; }
    if (!total) {
        p.info("Nothing here", "Nothing of this kind is on the map now.");
        return;
    }
    auto row = [&](const std::string& label, bool all, const std::string& cat, size_t count) {
        p.link(label, g_mapItemsPage, all ? "All of them in one list." : "Those of this category.", [all, cat] { openMapList(all, cat); })
            .val([count] { return util::fmt("%zu", count); });
    };
    row(std::string("All ") + kKindTitles[kind], true, "", total);
    for (const std::string& c : g_cats[kind])
        if (n.count(c)) row(c, false, c, n[c]);
    if (n.count(kNoCategory)) row(kNoCategory, false, kNoCategory, n[kNoCategory]);
}
void buildMapHides(ui::Page& p) {
    if (g_hides.empty()) p.info("Nothing hidden", "Shift+Delete hides the game's own object under the crosshair.");
    for (const Hide& h : g_hides) {
        p.action(h.model, "Show this world object again.", [h] {
            endMod();
            hideOff(h);
            Op op;
            op.what = "show again";
            op.hides.push_back({h, false});
            record(std::move(op));
        }).val([pos = h.pos] { return util::fmt("%.0f m", game::dist(pos, camPos())); });
    }
}
void buildMapList(ui::Page& p) {
    p.info("Items", "", [] { return util::fmt("%zu", g_items.size()); });
    if (g_missing)
        p.action("Try Again", "Make the items the game didn't make (or took away) once more. They are saved with the map either way.", [] {
            if (const size_t n = retryMissing()) util::notify("trying %zu again", n);
        }).val([] { return util::fmt("%zu not made", g_missing); });
    const char* what[3] = {"The props you put on this map, by category: pick one to go to it and edit it.",
                           "The vehicles on this map, by class: pick one to go to it and edit it.",
                           "The people and animals on this map: pick one to go to it and edit it."};
    for (int k = 0; k < 3; ++k) {
        size_t n = 0;
        for (const Item& it : g_items) n += it.kind == k ? 1 : 0;
        p.link(kKindTitles[k], g_mapKindPage, what[k], [k] { g_mapList.kind = k; }).val([n] { return util::fmt("%zu", n); });
    }
    p.action("Put Everything Back", "As the map has it: people alive and in place, loose things back where you put them, scripts from the start.", putBack);
    p.link("Hidden World Objects", g_mapHidePage, "The game's own objects this map hides: pick one to show it again.")
        .val([] { return util::fmt("%zu", g_hides.size()); });
    if (!g_auto.empty())
        p.info("Autoloaded Maps", "Maps that load on start are apart from this one. To edit one, open it with Map File > Load.",
               [] { return util::fmt("%zu items", g_auto.size()); });
}
// before the menu takes its keys: the open page keeps up with the map, and the list's cursor with what you select in the world
void syncMapList() {
    static uint64_t s_sig = 0;
    static int s_page = -1;
    const int page = ui::current();
    if (page != g_mapPage && page != g_mapKindPage && page != g_mapItemsPage && page != g_mapHidePage) { s_page = -1; return; }
    uint64_t sig = 14695981039346656037ull;
    auto mix = [&sig](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    for (const Item& it : g_items) mix(it.id);
    mix(g_items.size());
    for (const Hide& h : g_hides) { mix(h.key); mix(uint64_t(int64_t(h.pos.x * 100.f))); mix(uint64_t(int64_t(h.pos.y * 100.f))); }
    mix(g_hides.size());
    mix(g_missing > 0);
    mix(g_auto.size());
    if (s_page != page || s_sig != sig) ui::refresh();
    s_page = page;
    s_sig = sig;
    if (page != g_mapItemsPage || g_sel == g_mapSelSeen) return;
    g_mapSelSeen = g_sel;
    if (g_sel.size() != 1) return;
    const auto at = std::find(g_mapRows.begin(), g_mapRows.end(), g_sel[0]);
    if (at == g_mapRows.end()) return;
    ui::get(page).sel = int(at - g_mapRows.begin());
    g_mapCur = g_sel[0];
    g_mapMoved = false;
}
uint32_t mapRowAt(int row) { return row >= 0 && row < int(g_mapRows.size()) ? g_mapRows[size_t(row)] : 0; }
// Delete, G and the moving keys are the list's: it's on screen, and the controller (if that's in use) works the menu
bool mapListHasKeys() {
    return ui::current() == g_mapItemsPage && ui::menuVisible() && (!ui::usingPad() || ui::padMenuFocus());
}
// nothing selected (Esc): those keys work on the row's item
void selectMapRow() {
    if (!g_sel.empty() || !mapListHasKeys()) return;
    const uint32_t id = mapRowAt(ui::get(g_mapItemsPage).sel);
    if (id && item(id)) g_mapSelSeen = g_sel = {id};  // not one deleted this frame
}
// After the menu took its keys (page and row: what they were before). The item you move the cursor to becomes the selected
// one: it's outlined, and Delete, G and the moving keys work on it. When the cursor comes to another item by itself (its own
// was deleted, or an undo changed the list), that one is selected only if nothing else is.
void mapCursorTick(int page, int row) {
    if (ui::current() != g_mapItemsPage) return;
    const int at = ui::get(g_mapItemsPage).sel;
    const uint32_t id = mapRowAt(at);
    if (page == g_mapItemsPage && at != row) g_mapMoved = true;
    if (!ui::menuVisible()) { g_mapCur = id; g_mapMoved = false; return; }
    if (g_dragging || g_grab || ui::mouseDown(1)) return;  // when you let go
    const bool byItself = !g_mapMoved && g_sel.empty() && mapListHasKeys() && (page != g_mapItemsPage || id != g_mapCur);
    const bool take = id && (g_mapMoved || byItself);
    g_mapCur = id;
    g_mapMoved = false;
    if (take) g_mapSelSeen = g_sel = {id};
    if (take && byItself) g_keysWait = true;
}

void lineCopies(const Item& from) {
    const Item src = asItIs(from);  // its place on the map: a script may have it elsewhere now
    Vector3 mn, mx;
    modelBox(src.key, &mn, &mx);
    const float len[3] = {mx.x - mn.x, mx.y - mn.y, mx.z - mn.z};
    const float stepLen = std::max(0.1f, len[g_lineAxis] + g_lineGap);
    const Vector3 ax = g_lineAxis == 0 ? vec(1, 0, 0) : g_lineAxis == 1 ? vec(0, 1, 0) : vec(0, 0, 1);
    std::vector<Placed> copies;
    for (int k = 1; k <= g_lineCount; ++k) {
        Placed c = copyOf(src);
        const float d = stepLen * float(k);
        c.pos = script::placeIn({src.pos, src.rot}, vec(ax.x * d, ax.y * d, ax.z * d));  // along its own axis
        copies.push_back(c);
    }
    addCopies("line", copies);
    util::notify("making %d copies in a line", g_lineCount);
}
void circleCopies(const Item& from) {
    const Item src = asItIs(from);
    std::vector<Placed> copies;
    // the source is the first point of the ring; the centre is g_circleRadius behind it
    const float ya = src.rot.z * kDeg;
    const Vector3 centre = vec(src.pos.x + std::sin(ya) * g_circleRadius, src.pos.y - std::cos(ya) * g_circleRadius, src.pos.z);
    for (int k = 1; k < g_circleCount; ++k) {
        const float a = 360.f * float(k) / float(g_circleCount);
        Placed c = copyOf(src);
        const float ang = (src.rot.z + a) * kDeg;
        c.pos = vec(centre.x - std::sin(ang) * g_circleRadius, centre.y + std::cos(ang) * g_circleRadius, src.pos.z);
        if (g_circleFace) c.rot.z = wrap180(src.rot.z + a);
        copies.push_back(c);
    }
    addCopies("circle", copies);
    util::notify("making %d copies in a circle", g_circleCount - 1);
}
void gridCopies(const Item& from) {
    const Item src = asItIs(from);
    Vector3 mn, mx;
    modelBox(src.key, &mn, &mx);
    const float sx = std::max(0.1f, mx.x - mn.x + g_lineGap), sy = std::max(0.1f, mx.y - mn.y + g_lineGap);
    std::vector<Placed> copies;
    for (int r = 0; r < g_gridRows; ++r)
        for (int c2 = 0; c2 < g_gridCols; ++c2) {
            if (r == 0 && c2 == 0) continue;
            Placed c = copyOf(src);
            c.pos = script::placeIn({src.pos, src.rot}, vec(sx * float(c2), sy * float(r), 0));
            copies.push_back(c);
        }
    addCopies("grid", copies);
    util::notify("making a %d x %d grid", g_gridCols, g_gridRows);
}

bool g_addMap = false;
void buildLoad(ui::Page& p) {
    const auto files = util::listFiles(util::mapsDir(), L"*.xml");
    p.toggle("Add To This Map", &g_addMap, "On: the map you pick comes on top of the one you're editing. Off: it takes its place.");
    bool any = false;
    for (const std::string& f : files) {
        if (f == "Autosave.xml") continue;
        any = true;
        p.action(f.substr(0, f.size() - 4), "Load this map. Add To This Map above says whether the one you're editing stays or is cleared (save it first).", [f] {
            if (g_addMap) addMapFile(f);
            else loadMapFile(f);
            ui::pop();
        });
    }
    if (util::fileExists(util::mapsDir() + L"Autosave.xml"))
        p.action("Autosave", "The last autosave.", [] {
            if (g_addMap) addMapFile("Autosave.xml");
            else loadMapFile("Autosave.xml");
            ui::pop();
        });
    else if (!any) p.info("No maps yet", "Save a map first: it goes to mods\\IMZMapEditor\\Maps.");
}

void setOn(bool on) {
    if (on == g_on) return;
    const Ped p = game::me();
    if (on) {
        if (!p.valid()) return;
        g_on = true;
        startCam();
        ui::mouseHook(true);
        ui::setMenuVisible(true);
        ui::home();
        if (ui::usingPad()) util::notify("on: left stick fly, right stick look, View menu, LB+R3 leaves");
        else util::notify("on: WASD fly, mouse look, H menu, %s leaves", kKeyNames[size_t(g_keyIdx)].c_str());
    } else {
        endPreview();
        if (g_dragging) dragEnd();  // collision back on
        endMod();
        ui::mouseHook(false);
        stopCam();
        if (p.valid()) {
            ENTITY::FREEZE_ENTITY_POSITION(p, FALSE);
            ENTITY::SET_ENTITY_VISIBLE(p, TRUE);
            ENTITY::SET_ENTITY_COLLISION(p, TRUE, TRUE, FALSE);
            ENTITY::SET_ENTITY_INVINCIBLE(p, FALSE);
        }
        g_on = false;
        if (g_dirty) util::notify("left the editor: unsaved changes (Map File > Save, or Ctrl+S)");
    }
}
}  // namespace

// ============================================================================================
//  public
// ============================================================================================
void load() {
    loadSettings();
    loadCatalogue();
    people::load();
}

void buildMenus() {
    const int home = ui::create("Main Menu");
    g_listPage = ui::create("Models");
    ui::get(g_listPage).rebuild = buildList;

    // prop / vehicle / ped browsers
    const char* titles[3] = {"Place Prop", "Place Vehicle", "Place Ped"};
    int browse[3];
    for (int k = 0; k < 3; ++k) {
        browse[k] = ui::create(titles[k]);
        ui::Page& b = ui::get(browse[k]);
        b.action("Search...", "Type words to find a model (all words must match). Use | for either: bench | chair.", [k] {
            ui::textInput("Search models:", g_query, [k](const std::string& q) {
                if (q.empty()) return;
                g_query = q;
                openList(k, LIST_SEARCH, "");
                ui::push(g_listPage);
            });
        });
        if (k == PROP) {
            b.link("Favourites", g_listPage, "Models you marked with B in a list.", [] { openList(PROP, LIST_FAVS, ""); })
                .val([] { return util::fmt("%zu", g_favs.size()); });
            b.link("Recently Used", g_listPage, "The last models you placed.", [] { openList(PROP, LIST_RECENT, ""); });
        }
        for (const std::string& c : g_cats[k]) {
            size_t n = 0;
            for (auto& m : g_cat) n += (m.kind == k && m.category == c) ? 1 : 0;
            b.link(c, g_listPage, "", [k, c] { openList(k, LIST_CATEGORY, c); }).val([n] { return util::fmt("%zu", n); });
        }
    }

    g_selPage = ui::create("Selection");
    ui::get(g_selPage).rebuild = buildSelection;
    g_scriptPage = ui::create("Script");
    ui::get(g_scriptPage).rebuild = buildScript;
    g_scriptListPage = ui::create("Choose A Script");
    ui::get(g_scriptListPage).rebuild = buildScriptList;
    g_peoplePage = ui::create("What It Does");
    ui::get(g_peoplePage).rebuild = buildPeople;
    g_actPage = ui::create("Choose What It Does");
    ui::get(g_actPage).rebuild = buildActs;
    g_mapPage = ui::create("Current Map");
    ui::get(g_mapPage).rebuild = buildMapList;
    g_mapKindPage = ui::create("Current Map");
    ui::get(g_mapKindPage).rebuild = buildMapKind;
    g_mapItemsPage = ui::create("Current Map");
    ui::get(g_mapItemsPage).rebuild = buildMapItems;
    g_mapHidePage = ui::create("Hidden World Objects");
    ui::get(g_mapHidePage).rebuild = buildMapHides;
    g_loadPage = ui::create("Load Map");
    ui::get(g_loadPage).rebuild = buildLoad;

    const int tools = ui::create("Copy Tools");
    ui::get(tools)
        .integer("Line: Copies", &g_lineCount, 1, 100, 1, "%d", "How many copies in the line.")
        .list("Line: Direction", &g_lineAxis, {"Sideways (X)", "Forward (Y)", "Up (Z)"}, "Along the selected item's own axis.")
        .real("Gap", &g_lineGap, -5.f, 20.f, 0.05f, "%.2f m", "Space between copies (negative overlaps). Used by Line and Grid.")
        .action("Make Line", "Copies of the selected item in a row, each its own size apart: fences, walls, barriers, lights.", [] {
            if (g_sel.empty()) return util::notify("select an item first");
            if (Item* i = item(g_sel[0])) lineCopies(*i);
        })
        .integer("Circle: Count", &g_circleCount, 3, 120, 1, "%d", "Items around the ring (the selected one included).")
        .real("Circle: Radius", &g_circleRadius, 0.5f, 200.f, 0.5f, "%.1f m", "Ring radius. The centre is this far behind the selected item.")
        .toggle("Circle: Face Centre", &g_circleFace, "Each copy turned with the ring (off: all face the same way).")
        .action("Make Circle", "Copies in a ring: arenas, loops of ramps, stone circles.", [] {
            if (g_sel.empty()) return util::notify("select an item first");
            if (Item* i = item(g_sel[0])) circleCopies(*i);
        })
        .integer("Grid: Rows", &g_gridRows, 1, 30, 1, "%d", "Rows (forward).")
        .integer("Grid: Columns", &g_gridCols, 1, 30, 1, "%d", "Columns (sideways).")
        .action("Make Grid", "Fill an area: floors, roofs, parking lots, crowds of props.", [] {
            if (g_sel.empty()) return util::notify("select an item first");
            if (Item* i = item(g_sel[0])) gridCopies(*i);
        });

    const int snap = ui::create("Snapping");
    ui::get(snap)
        .list("Grid Snap", &g_gridIdx, kGridNames, "Positions round to this grid; keys move one step a press.", saveSettings)
        .list("Angle Snap", &g_angleIdx, kAngleNames, "Rotations round to this angle; keys turn one step a press.", saveSettings)
        .toggle("Stand On Surface", &g_surfaceSnap, "Placed and dragged items rest their bottom on what the crosshair points at.", saveSettings)
        .toggle("Tilt To Surface", &g_alignToSurface, "Placed items lean with the slope they're put on.", saveSettings)
        .toggle("Build On Water", &g_onWater, "The crosshair stops on the sea, a river or a pool, and things stand on it. Off: it goes through, to the bottom.", saveSettings)
        .toggle("Magnet", &g_magnet, "What you place goes flush against one of yours within 0.75 m, edges in line. Key while placing: T. "
                                     "For something placed already: select it and press T.", saveSettings);

    const int cam = ui::create("Camera");
    ui::get(cam)
        .real("Fly Speed", &g_camSpeed, 0.1f, 10.f, 0.1f, "%.1fx", "12 m/s times this. Shift x4, Alt x0.2.", saveSettings)
        .real("Field Of View", &g_fov, 20.f, 120.f, 5.f, "%.0f\xC2\xB0", "Camera zoom.", saveSettings)
        .real("Mouse Sensitivity", &g_mouseSens, 0.1f, 5.f, 0.1f, "%.1fx", "How fast the mouse turns the camera.", saveSettings)
        .toggle("Invert Mouse Y", &g_invertY, "Mouse forward looks down.", saveSettings)
        .action("Move Player Here", "Your character goes to the camera (and stays there when you leave the editor).", [] {
            const Ped p = game::me();
            g_playerStart = g_camPos;
            if (p.valid()) ENTITY::SET_ENTITY_COORDS(p, g_camPos, FALSE, FALSE, FALSE, FALSE, -1.0f);
            util::notify("your character is at the camera");
        })
        .info("Camera Mode", "The fly camera, or no-clip if it didn't render.", [] {
            return std::string(g_camMode == CAM_SCRIPT ? (g_camVerified ? "fly camera" : "checking...") : g_camMode == CAM_NOCLIP ? "no-clip" : "off");
        });

    const int file = ui::create("Map File");
    ui::get(file)
        .action("Name...", "The map's name (its file name).", [] {
            ui::textInput("Map name:", g_mapName, [](const std::string& s) { g_mapName = clean(s); g_dirty = true; });
        })
        .val([] { return g_mapName; })
        .action("Save", "Saves to mods\\IMZMapEditor\\Maps\\<name>.xml. Key: Ctrl+S.", saveCurrent)
        .link("Load", g_loadPage, "Open a saved map.")
        .action("New Map", "Press twice: clears the map you're editing (autoloaded maps stay).", [] {
            const double t = util::now();
            if (!g_confirmNew || t - g_confirmAt > 3.0) {
                g_confirmNew = true;
                g_confirmAt = t;
                return util::notify("press New Map again to clear %zu items", g_items.size());
            }
            g_confirmNew = false;
            clearMap();
            g_mapName = "untitled";
            util::notify("new map");
        })
        .action("Load This Map On Start", "A copy in Maps\\Autoload: it loads every time the game starts, apart from the map you edit.", [] {
            const std::wstring p = util::autoloadDir() + util::toWide(g_mapName) + L".xml";
            if (util::fileExists(p)) { DeleteFileW(p.c_str()); util::notify("%s won't load on start", g_mapName.c_str()); }
            else if (util::writeFile(p, mapXml())) util::notify("%s will load on start", g_mapName.c_str());
        })
        .val([] { return std::string(autoloadsThis() ? "ON" : "OFF"); })
        .action("Unload Autoloaded Maps", "Take the maps that loaded on start out of the world (until the next start).", unloadAutoload)
        .action("Reload Autoloaded Maps", "Load the maps in Maps\\Autoload again.", [] { unloadAutoload(); loadAutoload(); })
        .integer("Autosave Every", &g_autosaveMin, 0, 60, 1, "%d min", "Saves to Maps\\Autosave.xml when something changed. 0: off.", saveSettings)
        .action("Export Coordinates", "Maps\\<name>.txt: one line per item (kind, model, x y z, pitch roll yaw) for scripts.", exportCoords);

    const int sets = ui::create("Settings");
    ui::get(sets)
        .list("Editor Key", &g_keyIdx, kKeyNames,
              "Opens and closes the editor. With Kerosene installed F1 is one of its keys too (Ghost Observer under larp, Spooner under Vodka): "
              "Num * is free under both. Kerosene's Noclip also uses , and . and Vodka uses [ and ].", saveSettings)
        .toggle("Outline Boxes", &g_showBoxes, "Boxes around the selection, the preview and what the crosshair is on.", saveSettings)
        .toggle("Axis Arrows", &g_showGizmo, "Red X, green Y, blue Z from the selected item.", saveSettings)
        .toggle("Live Preview In Lists", &g_livePreview, "The model under the menu cursor appears at the crosshair while you browse.", saveSettings)
        .toggle("Help Bar", &g_showHelp, "The key list at the bottom.", saveSettings)
        .info("Version", "", [] { return std::string(IMZ_VERSION); });

    ui::get(home)
        .link("Place Prop", browse[PROP], "15,000+ props from the game files, by category. Search, favourites (B), recently used.")
        .link("Place Vehicle", browse[VEHICLE], "Every vehicle, by class.")
        .link("Place Ped", browse[PED], "People and animals.")
        .link("Selection", g_selPage, "Exact position and rotation, scripts, what people do, frozen, collision, copy, delete.")
        .val([] { return g_sel.empty() ? std::string() : util::fmt("%zu", g_sel.size()); })
        .link("Current Map", g_mapPage, "Everything you put on this map, in lists of props, vehicles and peds: pick one to go to it and edit it.")
        .val([] { return util::fmt("%zu", g_items.size()); })
        .link("Copy Tools", tools, "Lines, circles and grids of the selected item.")
        .link("Snapping", snap, "Grid, angle, surface, water, magnet.")
        .link("Camera", cam, "Fly speed, field of view, move your character here.")
        .link("Map File", file, "Name, save, load, new, load on start, autosave, export.")
        .action("Hide Looked-At World Object", "The game's own object under the crosshair (blue) disappears; saved with the map. "
                                               "Key: Shift+Delete. Current Map lists them to show again.",
                [] { hideWorldObject(g_hoverWorld); })
        .action("Undo", "Takes the last step back: placing, moving, deleting, switches, hiding. Key: Ctrl+Z.", undo)
        .val([] { return g_undo.empty() ? std::string() : g_undo.back().what; })
        .action("Redo", "Does what Undo took back once more. Key: Ctrl+Y or Ctrl+Shift+Z.", redo)
        .val([] { return g_redo.empty() ? std::string() : g_redo.back().what; })
        .link("Settings", sets, "Editor key, outlines, help bar.")
        .action("Leave Editor", "Your map stays in the world. Key: the editor key.", [] { setOn(false); });
    ui::home();
}

bool active() { return g_on; }
Vector3 eye() { return viewPoint(); }
void armed(const Entity& ped, uint32_t weapon, bool later) {
    for (std::vector<Item>* list : {&g_items, &g_auto})
        for (Item& it : *list)
            if (it.kind == PED && it.ped.e == ped) {
                it.ped.arming = false;
                it.ped.armed = weapon;
                if (weapon || later) continue;
                const double now = util::now();
                it.ped.armAt = now + (++it.ped.armTries < 3 ? 5.0 : 60.0);
                static double s_told = -100;
                if (it.ped.armTries != 3 || now - s_told < 30.0) continue;
                s_told = now;
                util::notify("#%u %s: the game didn't give it the weapon", it.id, it.model.c_str());
            }
}

void tick(double now, float dt) {
    const Ped p = game::me();
    if (!g_autoDone && p.valid() && game::exists(p)) {
        g_autoDone = true;
        loadAutoload();
        g_nextAutosave = now + 60.0 * std::max(1, g_autosaveMin);
    }
    // the maps' upkeep, also outside the editor: what's still to be made, what was let go of, what came too late
    vspawn::tickLate(now);
    if (p.valid()) {
        countTick(now);
        makeTick();
        for (Item& it : g_items) releaseTick(it, now);
        for (Item& it : g_auto) releaseTick(it, now);
        scriptsTick(now, dt);
        peopleTick(now);
        static double s_drops = 0;
        if (now >= s_drops) { s_drops = now + 0.25; game::dropTick(); }
    }
    // autosave (also outside the editor)
    if (g_autosaveMin > 0 && g_dirty && g_nextAutosave > 0 && now >= g_nextAutosave) {
        g_nextAutosave = now + 60.0 * g_autosaveMin;
        if (saveMap(util::mapsDir() + L"Autosave.xml", true)) util::log("autosaved %zu items", g_items.size());
    }
    const bool padToggle = ui::padDown(ui::P_LB) && ui::padPressed(ui::P_R3);  // LB + R3, as in the classic map editor
    if ((ui::keyPressed(kKeys[g_keyIdx]) || padToggle) && !ui::textInputActive()) setOn(!g_on);
    if (!g_on) return;
    if (!p.valid()) { setOn(false); return; }

    blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV | ui::mouseBlock());
    ENTITY::FREEZE_ENTITY_POSITION(p, TRUE);
    ENTITY::SET_ENTITY_VISIBLE(p, FALSE);
    ENTITY::SET_ENTITY_INVINCIBLE(p, TRUE);

    // menu first: it takes the arrows, Enter and Backspace it uses
    syncFields();
    syncMapList();
    syncThings();
    if (g_dragging && g_grabPad && g_grab) g_dpadDrag = true;  // the d-pad is the drag's now, not the menu's
    else if (!ui::padDown(ui::P_UP) && !ui::padDown(ui::P_DOWN) && !ui::padDown(ui::P_LEFT) && !ui::padDown(ui::P_RIGHT)) g_dpadDrag = false;
    if (g_dpadDrag)
        for (int b : {ui::P_UP, ui::P_DOWN, ui::P_LEFT, ui::P_RIGHT}) ui::padConsume(b);
    const int pageWas = ui::current(), rowWas = ui::get(pageWas).sel;
    ui::tickMenu();
    if (!g_on) return;  // Leave Editor was chosen
    mapCursorTick(pageWas, rowWas);
    // Delete works once a press: held on, it would go through a list one by one
    static bool s_delDown = false;
    const bool delPressed = ui::keyPressed(VK_DELETE) && !s_delDown;
    s_delDown = ui::keyDown(VK_DELETE);
    const bool typing = ui::textInputActive();
    if (!typing) moveCam(dt, ui::menuVisible());

    if (g_camMode == CAM_SCRIPT) {
        applyCam();
        STREAMING::SET_FOCUS_POS_AND_VEL(g_camPos, vec(0, 0, 0));
        if (!g_camVerified && now >= g_camVerifyAt) {
            const Vector3 rc = CAM::GET_FINAL_RENDERED_CAM_COORD();
            if (CAM::IS_CAM_RENDERING(g_cam) || game::dist(rc, g_camPos) < 2.0f) {
                g_camVerified = true;
                util::log("camera: type 0x%08X renders", g_camHashes[g_camNext - 1]);
            } else {
                CAM::SET_CAM_ACTIVE(g_cam, FALSE);
                CAM::DESTROY_CAM(g_cam, FALSE);
                g_cam = -1;
                if (!tryNextCam()) {
                    CAM::RENDER_SCRIPT_CAMS(FALSE, FALSE, 0, TRUE, FALSE, 0);
                    STREAMING::CLEAR_FOCUS();
                    g_camMode = CAM_NOCLIP;
                    util::log("camera: no script camera rendered: no-clip mode");
                    util::notify("the fly camera didn't start: using no-clip (your character flies, invisible)");
                }
            }
        }
    } else if (g_camMode == CAM_NOCLIP) {
        ENTITY::SET_ENTITY_COLLISION(p, FALSE, FALSE, FALSE);
        ENTITY::SET_ENTITY_COORDS(p, g_camPos, FALSE, FALSE, FALSE, FALSE, -1.0f);
    }

    // what the crosshair is on (looking through the preview / the dragged item)
    Entity ignore = g_pv.on ? g_pv.e : Entity{};
    if (g_dragging && !g_sel.empty())
        if (Item* a = item(g_sel[0])) ignore = a->e;
    ray(ignore);

    if (!typing) {
        const bool ctrl = ui::keyDown(VK_CONTROL);
        if (ctrl && (ui::keyPressed('Y') || (ui::keyPressed('Z') && ui::keyDown(VK_SHIFT)))) redo();
        else if (ctrl && ui::keyPressed('Z')) undo();
        else if (ctrl && ui::keyPressed('S')) saveCurrent();
        else {
            const bool padA = ui::padPressed(ui::P_A), padB = ui::padPressed(ui::P_B), padX = ui::padPressed(ui::P_X), padY = ui::padPressed(ui::P_Y);
            if (ui::keyPressed(VK_TAB) || (ui::padPressed(ui::P_R3) && !ui::padDown(ui::P_LB))) g_rotateMode = !g_rotateMode;
            if (ui::padPressed(ui::P_L3)) g_padFast = !g_padFast;
            if (ui::padPressed(ui::P_START)) {
                if (ui::padLT() > 0.3f) { padChordUsed(now); redo(); }
                else undo();
            }
            if (ui::keyPressed(VK_ESCAPE) || padB) {
                if (g_pv.on) {
                    endPreview();
                    if (padB) ui::setMenuVisible(true);  // pad: back to the list you picked it from
                } else g_sel.clear();
                if (ui::current() == g_selPage) ui::refresh();
            }
            const bool clickL = ui::mousePressed(0);
            if (clickL || ui::keyPressed('F') || padA) {
                const bool wasPlacing = g_pv.on;
                const uint32_t nextBefore = g_nextId;
                uint32_t taken = 0;
                if (g_pv.on) placePreview();
                else if (g_hoverId) {
                    if (ui::keyDown(VK_SHIFT)) {
                        auto it = std::find(g_sel.begin(), g_sel.end(), g_hoverId);
                        if (it == g_sel.end()) g_sel.push_back(g_hoverId);
                        else g_sel.erase(it);
                    } else {
                        g_sel = {g_hoverId};
                    }
                    if (ui::current() == g_selPage) ui::refresh();
                } else if (g_hoverWorld.valid()) {
                    if (const uint32_t id = takeOver(g_hoverWorld)) {
                        taken = id;
                        if (ui::keyDown(VK_SHIFT)) g_sel.push_back(id);
                        else g_sel = {id};
                    }
                    if (ui::current() == g_selPage) ui::refresh();
                } else {
                    // nothing there: what's selected stays selected (Esc lets go of it), also when you click while in the menu
                    if (!g_sel.empty())
                        util::notify(ui::menuVisible() ? (padA && !clickL ? "still selected: the d-pad goes back to the menu, B clears the selection"
                                                                          : "still selected: Enter and the arrow keys work the menu, Esc clears the selection")
                                                       : (padA && !clickL ? "still selected: B clears the selection" : "still selected: Esc clears the selection"));
                    else if (g_hitOk)
                        util::notify("that's part of the map itself (buildings, roads, ground): only props, vehicles and peds can be selected");
                    if (ui::current() == g_selPage) ui::refresh();
                }
                util::log("click: item %u, world %s, %zu items, %zu selected", g_hoverId, g_hoverWorld.valid() ? "yes" : "no",
                          g_items.size(), g_sel.size());
                // held on, it drags (the left button or A; not F)
                const uint32_t got = g_hoverId ? g_hoverId : taken ? taken : (g_nextId != nextBefore ? nextBefore : 0);
                g_grab = !wasPlacing && (clickL || padA) && got && std::find(g_sel.begin(), g_sel.end(), got) != g_sel.end();
                g_grabPad = padA && !clickL;
                g_grabAt = now;
            }
            if (ui::keyPressed('C') || padY) {
                if (g_hoverId) { if (Item* i = item(g_hoverId)) copyToPreview(*i); }
                else if (!g_sel.empty()) { if (Item* i = item(g_sel[0])) copyToPreview(*i); }
                else if (g_hoverWorld.valid()) {
                    const uint64_t k = game::modelOf(g_hoverWorld);
                    const int c = findCat(k);
                    if (c >= 0) { startPreview(g_cat[size_t(c)].kind, g_cat[size_t(c)].name, k, readRot(g_hoverWorld)); padPutMenuAway(); }
                    else util::notify("this world object's model isn't in the catalogue");
                }
            }
            if (delPressed || padX) {
                if (ui::keyDown(VK_SHIFT)) hideWorldObject(g_hoverWorld);
                else if (!g_sel.empty()) deleteItems(g_sel);
                else if (mapListHasKeys()) {  // the list's row, never what the crosshair happens to be on
                    selectMapRow();
                    if (!g_sel.empty()) deleteItems(g_sel);
                    else util::notify("nothing is selected: pick a row, or click the item first");
                }
                else if (g_hoverId) deleteItems({g_hoverId});
                if (ui::current() == g_selPage) ui::refresh();
            }
            if (ui::keyPressed('G')) {
                selectMapRow();
                if (!g_sel.empty()) snapSelectionToGround();
            }
            if (ui::keyPressed('T')) {
                if (g_pv.on) {
                    g_magnet = !g_magnet;
                    saveSettings();
                    util::notify(g_magnet ? "magnet on: it goes flush against what's next to it" : "magnet off");
                } else {
                    selectMapRow();
                    stickSelection();
                }
            }
            if (const int w = ui::mouseWheel()) {
                // wheel: turn what you hold or have selected; otherwise the fly speed
                // ... and what you're dragging goes farther (away from you) or nearer; with Shift it turns
                const float step = (kAngle[g_angleIdx] > 0.f ? kAngle[g_angleIdx] : 5.f) * float(w) *
                                   (ui::keyDown(VK_SHIFT) && !g_dragging ? 3.f : 1.f);
                if (g_dragging && !ui::keyDown(VK_SHIFT)) dragReach(std::pow(1.12f, float(w)));
                else if (g_pv.on) g_pv.rot.z = wrap180(g_pv.rot.z + step);
                else if (!g_sel.empty()) { beginMod(now, "turn"); rotateSelection(0, 0, step); }
                else g_camSpeed = std::max(0.1f, std::min(10.f, g_camSpeed * std::pow(1.25f, float(w))));
            }
            keysTick(now, dt);
            padTick(now, dt);
            dragTick(now, dt);
        }
    }
    if (g_modOpen && !g_dragging && now - g_modLast > 0.4) endMod();  // one step a drag, or a run of key presses
    previewTick();
    listTick(now);
    drawHud();
}

}  // namespace editor
