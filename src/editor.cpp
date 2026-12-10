// IMZ Map Editor - the editor: fly camera, crosshair picking, placing, moving, rotating, copying, deleting,
// multi-select, snapping, undo, copy tools (line / circle / grid), world-object hiding, maps saved as XML,
// autoload and autosave.
//
// Facts this relies on (from Kerosene's research on build 1.0.2.1, where they were checked in game):
//  * Entities are 16-byte references; model keys are 64-bit (natives typed `Hash` are called with the full key).
//  * Camera rotations are radians in GTA VI. The script camera type 0x019286A9 renders (Kerosene's freecam).
//  * Mouse movement keeps turning the gameplay camera while the keyboard is blocked, so the fly camera follows its
//    rotation changes for mouse look.
//  * Entity rotation units aren't documented: the first entity created is used to find out (heading is radians).
//
// Its own key: F1. Under larp the other function keys are taken: larp F2 F6 F7 F9 F10, Kerosene F3 F4 F5 F8 F11 F12.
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
static bool groundZ(Vector3 at, float* z) {
    alignas(16) float found[4] = {}, normal[4] = {};
    at.z += 2.0f;
    if (!MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(at, reinterpret_cast<Any>(found), reinterpret_cast<Any>(normal))) return false;
    *z = found[0];
    return std::isfinite(*z);
}
}  // namespace game

namespace editor {
namespace {
constexpr float kDeg = 0.01745329252f;
constexpr uint64_t kCreateModelHide = 0x04C3BBD9F967B74Cull;  // CREATE_MODEL_HIDE(pos, radius, model, bool, bool)
constexpr uint64_t kRemoveModelHide = 0x8909DEC5C0C7567Aull;  // REMOVE_MODEL_HIDE(pos, radius, model, bool)
using game::vec;

// ============================================================================================
//  settings
// ============================================================================================
bool g_on = false;
const int kKeys[] = {VK_F1, VK_F2, VK_F3, VK_F4, VK_F5, VK_F6, VK_F7, VK_F8, VK_F9, VK_F10, VK_F11, VK_F12};
const std::vector<std::string> kKeyNames = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"};
int g_keyIdx = 0;  // F1
float g_camSpeed = 1.0f, g_fov = 60.f;
int g_gridIdx = 0, g_angleIdx = 0;
const std::vector<std::string> kGridNames = {"Off", "0.05 m", "0.1 m", "0.25 m", "0.5 m", "1 m", "2 m", "5 m"};
const float kGrid[] = {0.f, 0.05f, 0.1f, 0.25f, 0.5f, 1.f, 2.f, 5.f};
const std::vector<std::string> kAngleNames = {"Off", "1\xC2\xB0", "5\xC2\xB0", "15\xC2\xB0", "45\xC2\xB0", "90\xC2\xB0"};
const float kAngle[] = {0.f, 1.f, 5.f, 15.f, 45.f, 90.f};
bool g_surfaceSnap = true, g_alignToSurface = false, g_showBoxes = true, g_showHelp = true, g_showGizmo = true;
bool g_livePreview = true;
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
struct Item {
    uint32_t id = 0;
    int kind = PROP;
    std::string model;
    uint64_t key = 0;
    Vector3 pos, rot;  // rot in degrees: x pitch, y roll, z yaw
    bool frozen = true, collision = true, visible = true, invincible = false;
    bool fromWorld = false;  // the game's own object, taken over this session: origin is where the game had it
    Vector3 origin;
    Entity e;
};
struct Hide {
    std::string model;
    uint64_t key = 0;
    Vector3 pos;
    float radius = 1.5f;
};
std::vector<Item> g_items;
std::vector<Hide> g_hides;
std::vector<uint32_t> g_cancelled;  // ids undone / deleted while their entity was still being created
std::vector<Entity> g_autoEnts;
std::vector<Hide> g_autoHides;
std::vector<std::string> g_autoNames;
bool g_autoDone = false;
std::string g_mapName = "untitled";
bool g_dirty = false;
double g_nextAutosave = 0;
uint32_t g_nextId = 1;
int g_spawning = 0;

Item* item(uint32_t id) {
    for (Item& it : g_items)
        if (it.id == id) return &it;
    return nullptr;
}
Item* itemOf(const Entity& e) {
    if (!e.valid()) return nullptr;
    for (Item& it : g_items)
        if (it.e == e) return &it;
    return nullptr;
}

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

void applyItem(Item& it) {
    if (!game::exists(it.e)) return;
    ENTITY::SET_ENTITY_COORDS(it.e, it.pos, FALSE, FALSE, FALSE, FALSE, -1.0f);
    setRot(it.e, it.rot);
    ENTITY::FREEZE_ENTITY_POSITION(it.e, it.frozen ? TRUE : FALSE);
    if (!it.frozen && it.kind == PROP) ENTITY::SET_ENTITY_DYNAMIC(it.e, TRUE);
    ENTITY::SET_ENTITY_COLLISION(it.e, it.collision ? TRUE : FALSE, TRUE, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(it.e, it.visible ? TRUE : FALSE);
    ENTITY::SET_ENTITY_INVINCIBLE(it.e, it.invincible ? TRUE : FALSE);
    ENTITY::SET_ENTITY_CAN_BE_DAMAGED(it.e, it.invincible ? FALSE : TRUE);
}

// Creation (worker fiber): the game's async create (Kerosene's way), then ViceHook's own call.
bool create(int kind, uint64_t key, Vector3 pos, float yawDeg, Entity* out) {
    *out = Entity{};
    game::loadModel(key, 4000);
    std::string why;
    bool ok = false;
    const float h = yawDeg * kDeg;
    if (kind == PROP) ok = vspawn::object(key, pos, out, &why) || (spawnObject(key, pos, out) && out->valid());
    else if (kind == VEHICLE) ok = vspawn::vehicle(key, pos, h, out, &why) || (spawnVehicle(key, pos, h, out) && out->valid());
    else ok = vspawn::ped(key, pos, h, out, &why) || (spawnPed(key, pos, h, out) && out->valid());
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
    learnUnits(*out);
    return true;
}

bool cancelled(uint32_t id) {
    auto it = std::find(g_cancelled.begin(), g_cancelled.end(), id);
    if (it == g_cancelled.end()) return false;
    g_cancelled.erase(it);
    return true;
}
// Make an item's entity and add it to the map (or put it back, for undo).
void spawnItem(Item it) {
    ++g_spawning;
    jobs::post("create", [it]() mutable {
        Entity e;
        const bool ok = create(it.kind, it.key, it.pos, it.rot.z, &e);
        --g_spawning;
        if (!ok) { util::notify("couldn't create %s", it.model.c_str()); return; }
        if (cancelled(it.id)) { game::deleteEntity(e); return; }
        it.e = e;
        applyItem(it);
        if (Item* old = item(it.id)) *old = it;
        else g_items.push_back(it);
    });
}
uint32_t newId() { return g_nextId++; }

// ============================================================================================
//  undo
// ============================================================================================
enum OpType { OP_ADD, OP_DEL, OP_MOD };
struct Op {
    OpType type;
    std::vector<Item> items;  // ADD: what was added (ids), DEL: what was deleted, MOD: the state before
};
std::vector<Op> g_undo;
bool g_modOpen = false;
double g_modLast = 0;
std::vector<uint32_t> g_sel;

void pushOp(Op op) {
    g_undo.push_back(std::move(op));
    if (g_undo.size() > 200) g_undo.erase(g_undo.begin());
    g_dirty = true;
}
void beginMod(double now) {
    g_modLast = now;
    g_dirty = true;
    if (g_modOpen) return;
    Op op{OP_MOD, {}};
    for (uint32_t id : g_sel)
        if (Item* it = item(id)) op.items.push_back(*it);
    if (op.items.empty()) return;
    pushOp(std::move(op));
    g_modOpen = true;
}
void removeItem(uint32_t id) {
    for (size_t i = 0; i < g_items.size(); ++i) {
        if (g_items[i].id != id) continue;
        game::deleteEntity(g_items[i].e);
        g_items.erase(g_items.begin() + long(i));
        break;
    }
    g_sel.erase(std::remove(g_sel.begin(), g_sel.end(), id), g_sel.end());
}
constexpr float kTakeHideRadius = 0.3f;
void worldHide(const Item& it) {
    Hide h;
    h.key = it.key;
    h.model = it.model;
    h.pos = it.origin;
    h.radius = kTakeHideRadius;
    vh::invoke<void>(kCreateModelHide, h.pos, h.radius, h.key, TRUE, TRUE);
    g_hides.push_back(h);
}
void worldUnhide(const Item& it) {
    for (size_t i = 0; i < g_hides.size(); ++i) {
        const Hide& h = g_hides[i];
        if (h.key == it.key && h.radius == kTakeHideRadius && game::dist(h.pos, it.origin) < 0.01f) {
            vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
            g_hides.erase(g_hides.begin() + long(i));
            return;
        }
    }
}
void deleteItems(std::vector<uint32_t> ids) {
    Op op{OP_DEL, {}};
    for (uint32_t id : ids)
        if (Item* it = item(id)) {
            op.items.push_back(*it);
            op.items.back().e = Entity{};
            if (it->fromWorld && it->kind == PROP) worldHide(*it);  // or the game puts its own back
        }
    for (uint32_t id : ids) removeItem(id);
    if (!op.items.empty()) pushOp(std::move(op));
}
void undo() {
    g_modOpen = false;
    if (g_undo.empty()) return util::notify("nothing to undo");
    Op op = std::move(g_undo.back());
    g_undo.pop_back();
    if (op.type == OP_ADD) {
        for (const Item& it : op.items) {
            Item* cur = item(it.id);
            if (cur && it.fromWorld && game::exists(cur->e)) {
                // a take-over: the game gets its object back, where it was
                const Entity e = cur->e;
                ENTITY::SET_ENTITY_COORDS(e, it.origin, FALSE, FALSE, FALSE, FALSE, -1.0f);
                setRot(e, it.rot);
                ENTITY::FREEZE_ENTITY_POSITION(e, FALSE);
                ENTITY::SET_ENTITY_INVINCIBLE(e, FALSE);
                ENTITY::SET_ENTITY_CAN_BE_DAMAGED(e, TRUE);
                g_items.erase(std::remove_if(g_items.begin(), g_items.end(), [&](const Item& x) { return x.id == it.id; }), g_items.end());
                g_sel.erase(std::remove(g_sel.begin(), g_sel.end(), it.id), g_sel.end());
            } else if (cur) removeItem(it.id);
            else g_cancelled.push_back(it.id);  // still being created
        }
        util::notify("undo: removed %zu", op.items.size());
    } else if (op.type == OP_DEL) {
        for (const Item& it : op.items) {
            if (it.fromWorld && it.kind == PROP) worldUnhide(it);
            spawnItem(it);
        }
        util::notify("undo: brought back %zu", op.items.size());
    } else {
        for (const Item& before : op.items) {
            if (Item* it = item(before.id)) {
                const Entity e = it->e;
                *it = before;
                it->e = e;
                applyItem(*it);
            }
        }
        util::notify("undo: moved back %zu", op.items.size());
    }
    g_dirty = true;
}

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
void moveCam(float dt, bool menuArrows) {
    float mdx = 0, mdy = 0;
    if (ui::mouseMoved(&mdx, &mdy)) {
        // mouse look from raw input: 0.05 degrees a mouse count at sensitivity 1 (40 degrees an inch at 800 dpi)
        g_yaw -= mdx * 0.05f * g_mouseSens;
        g_pitch -= mdy * 0.05f * g_mouseSens * (g_invertY ? -1.f : 1.f);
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
    up += ((ui::keyDown(VK_SPACE) || ui::keyDown('E')) ? 1.f : 0.f) - ((ui::keyDown(VK_CONTROL) || ui::keyDown('Q')) ? 1.f : 0.f);
    if (ui::keyDown(VK_CONTROL) && (ui::keyDown('Z') || ui::keyDown('S'))) fwd = up = 0;  // Ctrl+Z / Ctrl+S shortcuts
    // controller: left stick flies, RT up, LT down, L3 switches fast flying
    fwd += ui::padLY();
    side += ui::padLX();
    up += ui::padRT() - ui::padLT();
    const float mult = (ui::keyDown(VK_SHIFT) || g_padFast ? 4.f : 1.f) * (ui::keyDown(VK_MENU) ? 0.2f : 1.f);
    const float v = 12.f * g_camSpeed * mult * dt;
    const Vector3 f = camFwd(), r = camRight();
    g_camPos.x += (f.x * fwd + r.x * side) * v;
    g_camPos.y += (f.y * fwd + r.y * side) * v;
    g_camPos.z += (f.z * fwd + up) * v;
}

// ============================================================================================
//  picking
// ============================================================================================
bool g_hitOk = false;
Vector3 g_hit, g_hitNormal;
Entity g_hitEnt;
uint32_t g_hoverId = 0;
Entity g_hoverWorld;
bool g_dragging = false;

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
    if (!g_hitOk) {
        g_hit = vec(from.x + d.x * 15.f, from.y + d.y * 15.f, from.z + d.z * 15.f);
        g_hitNormal = vec(0, 0, 1);
    }
    g_hoverId = 0;
    g_hoverWorld = Entity{};
    // Your items: the crosshair ray against each item's own box (in the entity's axes), not the shape test's entity,
    // so items with collision off, invisible ones and peds are found too.
    const float worldT = g_hitOk ? game::dist(from, g_hit) + 0.35f : 400.f;
    float bestT = 1e9f;
    for (const Item& it : g_items) {
        if (!game::exists(it.e) || it.e == ignore) continue;
        if (g_dragging && std::find(g_sel.begin(), g_sel.end(), it.id) != g_sel.end()) continue;
        const Vector3 o = game::coords(it.e);
        if (game::dist(o, from) > 400.f) continue;
        Vector3 mn, mx;
        if (!modelBox(it.key, &mn, &mx)) { mn = vec(-0.5f, -0.5f, -0.5f); mx = vec(0.5f, 0.5f, 0.5f); }
        const Vector3 ax[3] = {ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(it.e, vec(1, 0, 0)),
                               ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(it.e, vec(0, 1, 0)),
                               ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(it.e, vec(0, 0, 1))};
        const float lo[3] = {mn.x - 0.05f, mn.y - 0.05f, mn.z - 0.05f}, hi[3] = {mx.x + 0.05f, mx.y + 0.05f, mx.z + 0.05f};
        float t0 = 0.f, t1 = std::min(worldT, bestT);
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
    if (!g_hoverId && g_hitOk && game::exists(g_hitEnt) && g_hitEnt != game::me() && !itemOf(g_hitEnt)) g_hoverWorld = g_hitEnt;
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
//  placement preview
// ============================================================================================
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

void endPreview() {
    if (game::exists(g_pv.e)) game::deleteEntity(g_pv.e);
    g_pv.e = Entity{};
    g_pv.on = false;
    g_pv.spawning = false;
    ++g_pv.gen;
}
void startPreview(int kind, const std::string& model, uint64_t key, Vector3 rot) {
    if (g_pv.on && g_pv.key == key && (game::exists(g_pv.e) || g_pv.spawning)) { g_pv.rot = rot; return; }
    endPreview();
    g_pv.on = true;
    g_pv.kind = kind;
    g_pv.model = model;
    g_pv.key = key;
    g_pv.rot = rot;
    g_pv.spawning = true;
    const uint32_t gen = ++g_pv.gen;
    const Vector3 at = g_hit;
    jobs::post("preview", [gen, kind, key, at, rot]() {
        Entity e;
        const bool ok = create(kind, key, at, rot.z, &e);
        if (gen != g_pv.gen) { if (ok) game::deleteEntity(e); return; }
        g_pv.spawning = false;
        if (!ok) { util::notify("this model didn't load: %s", g_pv.model.c_str()); g_pv.on = false; return; }
        g_pv.e = e;
        ENTITY::SET_ENTITY_COLLISION(e, FALSE, FALSE, FALSE);
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        ENTITY::SET_ENTITY_ALPHA(e, 170, FALSE);
        ENTITY::SET_ENTITY_INVINCIBLE(e, TRUE);
    });
}
void startPlacing(const CatModel& m) {
    g_sel.clear();
    startPreview(m.kind, m.name, m.key, vec(0, 0, snapAngle(g_pv.on ? g_pv.rot.z : wrap180(g_yaw + 180.f))));
    addRecent(m.name);
}
// Click: the preview becomes a map item where it stands, and a new preview of the same model follows the crosshair.
void placePreview() {
    if (!game::exists(g_pv.e)) return;
    Item it;
    it.id = newId();
    it.kind = g_pv.kind;
    it.model = g_pv.model;
    it.key = g_pv.key;
    it.pos = game::coords(g_pv.e);
    it.rot = g_pv.rot;
    it.invincible = g_pv.kind != PROP;
    it.e = g_pv.e;
    ENTITY::RESET_ENTITY_ALPHA(it.e);
    applyItem(it);
    g_items.push_back(it);
    pushOp(Op{OP_ADD, {it}});
    g_pv.e = Entity{};
    g_pv.spawning = false;
    const std::string model = g_pv.model;
    const int kind = g_pv.kind;
    const uint64_t key = g_pv.key;
    const Vector3 rot = g_pv.rot;
    g_pv.on = false;
    startPreview(kind, model, key, rot);
}
void previewTick() {
    if (!g_pv.on || !game::exists(g_pv.e)) return;
    const Vector3 p = standAt(g_pv.key, g_hit);
    if (g_alignToSurface && g_hitOk) {
        // lean with the surface: pitch and roll from the normal, in the preview's own yaw
        const float yaw = g_pv.rot.z * kDeg;
        const Vector3 n = g_hitNormal;
        const float fx = -std::sin(yaw), fy = std::cos(yaw), rx = std::cos(yaw), ry = std::sin(yaw);
        const float nf = n.x * fx + n.y * fy, nr = n.x * rx + n.y * ry;
        g_pv.rot.x = -std::atan2(nf, n.z) / kDeg;
        g_pv.rot.y = std::atan2(nr, n.z) / kDeg;
    }
    ENTITY::SET_ENTITY_COORDS(g_pv.e, p, FALSE, FALSE, FALSE, FALSE, -1.0f);
    setRot(g_pv.e, g_pv.rot);
}

// ============================================================================================
//  manipulation
// ============================================================================================
bool g_rotateMode = false;
std::vector<Vector3> g_dragOffsets;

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
            if (game::exists(it->e)) ENTITY::SET_ENTITY_COORDS(it->e, it->pos, FALSE, FALSE, FALSE, FALSE, -1.0f);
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
            ENTITY::SET_ENTITY_COORDS(it->e, it->pos, FALSE, FALSE, FALSE, FALSE, -1.0f);
            setRot(it->e, it->rot);
        }
    }
}
void snapSelectionToGround() {
    beginMod(util::now());
    for (uint32_t id : g_sel) {
        Item* it = item(id);
        if (!it || !game::exists(it->e)) continue;
        float z;
        Vector3 mn, mx;
        if (game::groundZ(it->pos, &z)) {
            it->pos.z = z - (modelBox(it->key, &mn, &mx) ? mn.z : 0.f);
            it->rot.x = it->rot.y = 0;
            applyItem(*it);
        }
    }
    g_modOpen = false;
}
void padPutMenuAway() {
    if (ui::usingPad()) ui::setMenuVisible(false);  // pad: A places now (with the menu up A works the menu); B brings it back
}
void copyToPreview(const Item& src) {
    g_sel.clear();
    startPreview(src.kind, src.model, src.key, src.rot);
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
    const float yaw = axis('X', 'Z', ang, 60.f);
    if (g_pv.on) {
        g_pv.rot.z = wrap180(g_pv.rot.z + yaw);
        if (g_rotateMode) {
            g_pv.rot.x = wrap180(g_pv.rot.x + axis('I', 'K', ang, 60.f));
            g_pv.rot.y = wrap180(g_pv.rot.y + axis('L', 'J', ang, 60.f));
        }
        return;
    }
    if (g_sel.empty()) return;
    if (g_rotateMode) {
        const float p = axis('I', 'K', ang, 60.f), r = axis('L', 'J', ang, 60.f), y2 = axis('O', 'U', ang, 60.f);
        if (p != 0.f || r != 0.f || yaw + y2 != 0.f) { beginMod(now); rotateSelection(p, r, yaw + y2); }
    } else {
        const float f = axis('I', 'K', grid, 2.f), s = axis('L', 'J', grid, 2.f), u = axis('O', 'U', grid, 2.f);
        if (f != 0.f || s != 0.f || u != 0.f) {
            beginMod(now);
            // forward / right along the camera's heading, flattened
            const float yr = g_yaw * kDeg;
            const Vector3 fw = vec(-std::sin(yr), std::cos(yr), 0), rt = vec(std::cos(yr), std::sin(yr), 0);
            moveSelection(vec(fw.x * f + rt.x * s, fw.y * f + rt.y * s, u));
        }
        if (yaw != 0.f) { beginMod(now); rotateSelection(0, 0, yaw); }
    }
}

// Controller: LB / RB turn, d-pad moves (move mode: up / down raises and lowers, left / right slides) or tilts
// (rotate mode: up / down pitch, left / right roll). With grid / angle snap each press is one step.
void padTick(double now, float dt) {
    const float ang = kAngle[g_angleIdx], grid = kGrid[g_gridIdx];
    const bool dpadFree = !ui::menuVisible();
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
    if (yaw != 0.f) { beginMod(now); rotateSelection(0, 0, yaw); }
    if (g_rotateMode) {
        const float p = dpad(ui::P_UP, ui::P_DOWN, ang, 60.f), r = dpad(ui::P_RIGHT, ui::P_LEFT, ang, 60.f);
        if (p != 0.f || r != 0.f) { beginMod(now); rotateSelection(p, r, 0); }
    } else {
        const float u = dpad(ui::P_UP, ui::P_DOWN, grid, 1.5f), s = dpad(ui::P_RIGHT, ui::P_LEFT, grid, 1.5f);
        if (u != 0.f || s != 0.f) {
            beginMod(now);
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
bool g_grab = false;      // the left button / A went down on something selected
bool g_grabPad = false;   // ... and it was A
double g_grabAt = 0, g_dragStart = 0;
Vector3 g_dragFrom;       // the first item's offset from the crosshair point at the start (glides to nothing)
bool g_dragFromSet = false;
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
    for (uint32_t id : g_sel)
        if (Item* it = item(id))
            if (game::exists(it->e)) ENTITY::SET_ENTITY_COLLISION(it->e, it->collision ? TRUE : FALSE, TRUE, FALSE);
}
// Where the first item should be this frame (its own position, not its bottom).
bool dragTarget(const Item& a, Vector3* out) {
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
void dragTick(double now) {
    if (g_sel.empty() || g_pv.on) { dragEnd(); g_grab = false; return; }
    const bool held = g_grab && (g_grabPad ? ui::padDown(ui::P_A) : ui::mouseDown(0));
    if (!held) g_grab = false;
    const bool want = ui::mouseDown(1) || (held && now - g_grabAt > (g_grabPad ? 0.25 : 0.20));
    if (!want) { dragEnd(); return; }
    Item* a = item(g_sel[0]);
    if (!a) { dragEnd(); return; }
    if (!g_dragging) {
        g_dragging = true;
        g_dragStart = now;
        g_dragFromSet = false;
        g_dragOffsets.clear();
        for (uint32_t id : g_sel) {
            Item* it = item(id);
            g_dragOffsets.push_back(it ? vec(it->pos.x - a->pos.x, it->pos.y - a->pos.y, it->pos.z - a->pos.z) : vec(0, 0, 0));
            if (it && game::exists(it->e)) ENTITY::SET_ENTITY_COLLISION(it->e, FALSE, FALSE, FALSE);
        }
        return;  // this frame's ray still hit the item; the next one looks through it
    }
    Vector3 p;
    if (!dragTarget(*a, &p)) return;
    if (!g_dragFromSet) {  // where it was grabbed, against where the crosshair is: glide that away
        g_dragFromSet = true;
        g_dragFrom = vec(a->pos.x - p.x, a->pos.y - p.y, a->pos.z - p.z);
    }
    const float k = std::max(0.f, 1.f - float(now - g_dragStart) / 0.35f);
    Vector3 np = vec(snapGrid(p.x + g_dragFrom.x * k), snapGrid(p.y + g_dragFrom.y * k), p.z + g_dragFrom.z * k);
    if (game::dist(np, a->pos) < 0.001f) return;
    beginMod(now);
    for (size_t i = 0; i < g_sel.size() && i < g_dragOffsets.size(); ++i) {
        Item* it = item(g_sel[i]);
        if (!it) continue;
        it->pos = vec(np.x + g_dragOffsets[i].x, np.y + g_dragOffsets[i].y, np.z + g_dragOffsets[i].z);
        if (game::exists(it->e)) ENTITY::SET_ENTITY_COORDS(it->e, it->pos, FALSE, FALSE, FALSE, FALSE, -1.0f);
    }
}

std::string modelLabel(uint64_t key) {
    const int c = findCat(key);
    return c >= 0 ? g_cat[size_t(c)].name : util::fmt("0x%016llX", (unsigned long long)key);
}
// Selecting one of the game's own objects makes it a map item: the editor keeps that object (moving, turning,
// deleting it like your own) and saves it with the map. A prop moved or deleted is hidden where the game had it,
// so the game's own doesn't come back there when the map loads. Undo gives it back to the game.
bool yes(uint32_t v) { return (v & 0xFF) != 0; }  // a native's BOOL: only the low byte is set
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
    Item it;
    it.id = newId();
    it.kind = kind;
    it.key = game::modelOf(w);
    it.model = modelLabel(it.key);
    it.pos = game::coords(w);
    it.rot = readRot(w);
    it.invincible = kind != PROP;
    it.fromWorld = true;
    it.origin = it.pos;
    it.e = w;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(w, TRUE, TRUE);
    if (kind == PED) {
        PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(w, TRUE);
        PED::SET_PED_KEEP_TASK(w, TRUE);
    }
    learnUnits(w);
    applyItem(it);
    g_items.push_back(it);
    pushOp(Op{OP_ADD, {it}});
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
    vh::invoke<void>(kCreateModelHide, h.pos, h.radius, h.key, TRUE, TRUE);
    g_hides.push_back(h);
    g_dirty = true;
    util::notify("hid world object %s (saved with the map)", h.model.c_str());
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
std::string mapXml() {
    std::string s = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    s += util::fmt("<IMZMap version=\"1\" name=\"%s\" game=\"GTA VI 1.0.2.1\" items=\"%zu\">\n", g_mapName.c_str(), g_items.size());
    for (const Item& it : g_items) {
        s += util::fmt("  <Item kind=\"%s\" model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" pitch=\"%.3f\" roll=\"%.3f\" "
                       "yaw=\"%.3f\" frozen=\"%d\" collision=\"%d\" visible=\"%d\" invincible=\"%d\"/>\n",
                       kKindNames[it.kind], it.model.c_str(), (unsigned long long)it.key, it.pos.x, it.pos.y, it.pos.z, it.rot.x,
                       it.rot.y, it.rot.z, int(it.frozen), int(it.collision), int(it.visible), int(it.invincible));
    }
    for (const Item& it : g_items)
        if (it.fromWorld && it.kind == PROP && game::dist(it.pos, it.origin) > kTakeHideRadius)
            s += util::fmt("  <Hide model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" radius=\"%.2f\"/>\n", it.model.c_str(),
                           (unsigned long long)it.key, it.origin.x, it.origin.y, it.origin.z, kTakeHideRadius);
    for (const Hide& h : g_hides)
        s += util::fmt("  <Hide model=\"%s\" key=\"0x%016llX\" x=\"%.4f\" y=\"%.4f\" z=\"%.4f\" radius=\"%.2f\"/>\n", h.model.c_str(),
                       (unsigned long long)h.key, h.pos.x, h.pos.y, h.pos.z, h.radius);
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
    std::vector<Item> items;
    std::vector<Hide> hides;
    std::string name;
};
bool parseMap(const std::wstring& path, Parsed* out) {
    const auto lines = util::readLines(path);
    if (lines.empty()) return false;
    for (const std::string& l : lines) {
        if (l.find("<IMZMap") != std::string::npos) out->name = attr(l, "name");
        if (l.find("<Item") != std::string::npos) {
            Item it;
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
            if (it.key) out->items.push_back(it);
        }
        if (l.find("<Hide") != std::string::npos) {
            Hide h;
            h.model = attr(l, "model");
            h.key = strtoull(attr(l, "key").c_str(), nullptr, 16);
            h.pos = vec(attrf(l, "x"), attrf(l, "y"), attrf(l, "z"));
            h.radius = attrf(l, "radius", 1.5f);
            if (h.key) out->hides.push_back(h);
        }
    }
    return true;
}
void clearMap() {
    endPreview();
    for (Item& it : g_items) game::deleteEntity(it.e);
    for (const Hide& h : g_hides) vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
    g_items.clear();
    g_hides.clear();
    g_sel.clear();
    g_undo.clear();
    g_modOpen = false;
    g_dirty = false;
}
void loadMapFile(const std::string& file) {
    Parsed p;
    if (!parseMap(util::mapsDir() + util::toWide(file), &p)) return util::notify("couldn't read %s", file.c_str());
    clearMap();
    g_mapName = clean(p.name.empty() ? file.substr(0, file.rfind('.')) : p.name);
    for (Item it : p.items) {
        it.id = newId();
        spawnItem(it);
    }
    for (const Hide& h : p.hides) {
        vh::invoke<void>(kCreateModelHide, h.pos, h.radius, h.key, TRUE, TRUE);
        g_hides.push_back(h);
    }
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
        for (const Item& src : p.items) {
            Item it = src;
            jobs::post("autoload", [it]() mutable {
                Entity e;
                if (!create(it.kind, it.key, it.pos, it.rot.z, &e)) return;
                it.e = e;
                applyItem(it);
                g_autoEnts.push_back(e);
            });
        }
        for (const Hide& h : p.hides) {
            vh::invoke<void>(kCreateModelHide, h.pos, h.radius, h.key, TRUE, TRUE);
            g_autoHides.push_back(h);
        }
        util::log("autoload: %s (%zu items, %zu hides)", f.c_str(), p.items.size(), p.hides.size());
    }
    if (!g_autoNames.empty()) util::notify("loaded %zu map(s) from Maps\\Autoload", g_autoNames.size());
}
void unloadAutoload() {
    for (Entity& e : g_autoEnts) game::deleteEntity(e);
    for (const Hide& h : g_autoHides) vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
    const size_t n = g_autoNames.size();
    g_autoEnts.clear();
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
                   "show_help=%d\nshow_gizmo=%d\nlive_preview=%d\nautosave_minutes=%d\ncamera_degrees=%d\nmouse_sensitivity=%.2f\ninvert_y=%d\n",
                   kKeyNames[size_t(g_keyIdx)].c_str(), g_camSpeed, g_fov, g_gridIdx, g_angleIdx, int(g_surfaceSnap), int(g_alignToSurface),
                   int(g_showBoxes), int(g_showHelp), int(g_showGizmo), int(g_livePreview), g_autosaveMin, int(g_camDegrees),
                   g_mouseSens, int(g_invertY));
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
    }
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
void drawBox(const Entity& e, uint64_t key, uint32_t c) {
    if (!game::exists(e)) return;
    Vector3 mn, mx;
    if (!modelBox(key, &mn, &mx)) { mn = vec(-0.5f, -0.5f, -0.5f); mx = vec(0.5f, 0.5f, 0.5f); }
    if (game::dist(game::coords(e), camPos()) > 300.f) return;
    float sx[8], sy[8];
    bool ok[8];
    for (int i = 0; i < 8; ++i) {
        const Vector3 w = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, vec(i & 1 ? mx.x : mn.x, i & 2 ? mx.y : mn.y, i & 4 ? mx.z : mn.z));
        ok[i] = project(w, &sx[i], &sy[i]);
    }
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto& ed : edges)
        if (ok[ed[0]] && ok[ed[1]]) dottedLine(sx[ed[0]], sy[ed[0]], sx[ed[1]], sy[ed[1]], c);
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
            if (Item* it = item(id)) drawBox(it->e, it->key, 0xFFB020FF);
        if (g_hoverId && std::find(g_sel.begin(), g_sel.end(), g_hoverId) == g_sel.end())
            if (Item* it = item(g_hoverId)) drawBox(it->e, it->key, 0xFFFFFFE0);
        if (g_hoverWorld.valid() && !g_pv.on) drawBox(g_hoverWorld, game::modelOf(g_hoverWorld), 0x40A0FFC0);
    }
    if (g_showGizmo && g_sel.size() == 1)
        if (Item* it = item(g_sel[0])) drawGizmo(it->e);

    // what the crosshair is on
    std::string look;
    if (g_pv.on) look = "Placing: " + g_pv.model + (g_pv.spawning ? "  (loading...)" : "");
    else if (g_hoverId) { if (Item* it = item(g_hoverId)) look = util::fmt("#%u  %s", it->id, it->model.c_str()); }
    else if (g_hoverWorld.valid()) look = "World: " + modelLabel(game::modelOf(g_hoverWorld));
    if (!look.empty()) {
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
    if (g_spawning > 0) st.push_back(util::fmt("Creating %d...", g_spawning));
    float y = 0.03f;
    for (const std::string& s : st) {
        const float w = ui::textWidth(s, 0.0145f) + ui::PX(20);
        ui::rect(0.985f - w, y, w, ui::PY(22), 0x0B0F14C0);
        ui::text(s, 0.985f - ui::PX(10), y + ui::PY(4), 0.0145f, ui::kText, 2);
        y += ui::PY(24);
    }

    if (g_showHelp && ui::usingPad()) {
        std::string h = g_pv.on ? "A place   LB/RB turn   R3 tilt mode (d-pad tilts)   B back to the list"
                                : "A select (hold: drag)   LB/RB turn   D-pad up/down raise, left/right slide   R3 move/rotate   Y copy   "
                                  "X delete   Start undo";
        if (ui::menuVisible()) h = ui::padMenuFocus() ? "MENU: d-pad choose  A select  B back   (move a stick: A works the world)"
                                                      : "WORLD: " + h + "   (d-pad: back to the menu)";
        h += "   |   L stick fly  R stick look  RT/LT up/down  L3 fast  View menu  LB+R3 leave";
        const float w = ui::textWidth(h, 0.0130f) + ui::PX(24);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(24), 0x0B0F14C8);
        ui::rect(0.5f - w * 0.5f, 0.955f, w, ui::PY(2), ui::kAccent);
        ui::text(h, 0.5f, 0.955f + ui::PY(5), 0.0130f, ui::kText, 1);
    } else if (g_showHelp) {
        std::string h = g_pv.on ? "LMB/F place   Wheel or Z/X turn   Tab tilt mode (IJKL tilt)   Esc stop placing"
                                : "LMB select (hold: drag)   F select   Shift add   IJKL move   U/O down/up   Z/X turn   Tab move/rotate   C copy   Del delete   "
                                  "G ground   Ctrl+Z undo   Ctrl+S save   Wheel turn / fly speed";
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
enum ListMode { LIST_CATEGORY, LIST_SEARCH, LIST_FAVS, LIST_RECENT };
int g_listKind = PROP, g_listMode = LIST_CATEGORY;
std::string g_listCat, g_query;
std::vector<int> g_listModels;  // catalogue indexes shown on the list page
int g_lastListSel = -1;
double g_listSelAt = 0;
float g_ex, g_ey, g_ez, g_rp, g_rr, g_ry;  // Selection page edit fields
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

void flyTo(const Item& it) {
    const Vector3 b = vec(-std::sin(g_yaw * kDeg) * 6.f, std::cos(g_yaw * kDeg) * 6.f, 0);
    g_camPos = vec(it.pos.x - b.x, it.pos.y - b.y, it.pos.z + 2.5f);
    g_pitch = -20.f;
}

void buildSelection(ui::Page& p) {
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
        g_ex = it->pos.x; g_ey = it->pos.y; g_ez = it->pos.z;
        g_rp = it->rot.x; g_rr = it->rot.y; g_ry = it->rot.z;
        const uint32_t id = it->id;
        p.info("Model", "", [id] { Item* i = item(id); return i ? i->model : std::string(); });
        auto setPos = [id] {
            if (Item* i = item(id)) { beginMod(util::now()); i->pos = vec(g_ex, g_ey, g_ez); applyItem(*i); g_modOpen = false; }
        };
        auto setRotF = [id] {
            if (Item* i = item(id)) { beginMod(util::now()); i->rot = vec(g_rp, g_rr, g_ry); applyItem(*i); g_modOpen = false; }
        };
        const float step = kGrid[g_gridIdx] > 0 ? kGrid[g_gridIdx] : 0.1f;
        const float astep = kAngle[g_angleIdx] > 0 ? kAngle[g_angleIdx] : 5.f;
        p.real("Position X", &g_ex, -20000.f, 20000.f, step, "%.2f", "Left / Right moves it along the world X axis.", setPos);
        p.real("Position Y", &g_ey, -20000.f, 20000.f, step, "%.2f", "Left / Right moves it along the world Y axis.", setPos);
        p.real("Position Z", &g_ez, -500.f, 3000.f, step, "%.2f", "Left / Right moves it up and down.", setPos);
        p.real("Pitch", &g_rp, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Tilt forward / back.", setRotF);
        p.real("Roll", &g_rr, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Tilt sideways.", setRotF);
        p.real("Yaw", &g_ry, -180.f, 180.f, astep, "%.1f\xC2\xB0", "Turn.", setRotF);
        p.action("Type Exact Position...", "Type X Y Z with spaces between.", [id] {
            Item* i = item(id);
            if (!i) return;
            ui::textInput("Position X Y Z:", util::fmt("%.2f %.2f %.2f", i->pos.x, i->pos.y, i->pos.z), [id](const std::string& s) {
                float x, y, z;
                Item* j = item(id);
                if (j && sscanf(s.c_str(), "%f %f %f", &x, &y, &z) == 3) {
                    beginMod(util::now());
                    j->pos = vec(x, y, z);
                    applyItem(*j);
                    g_modOpen = false;
                    ui::refresh();
                }
            });
        });
        auto reapply = [id] { if (Item* i = item(id)) applyItem(*i); g_dirty = true; };
        p.toggle("Frozen", &it->frozen, "On: stays exactly where you put it. Off: physics (falls, can be knocked over).", reapply);
        p.toggle("Collision", &it->collision, "Off: you and cars pass through it.", reapply);
        p.toggle("Visible", &it->visible, "Off: invisible but still solid (an invisible wall or ramp).", reapply);
        p.toggle("Invincible", &it->invincible, "Can't be damaged or destroyed.", reapply);
    } else {
        p.info("Selected", "", [] { return util::fmt("%zu items", g_sel.size()); });
        p.action("Freeze All", "Every selected item stays where it is.", [] {
            for (uint32_t id : g_sel) if (Item* i = item(id)) { i->frozen = true; applyItem(*i); }
            g_dirty = true;
        });
        p.action("Unfreeze All", "Physics on for every selected item.", [] {
            for (uint32_t id : g_sel) if (Item* i = item(id)) { i->frozen = false; applyItem(*i); }
            g_dirty = true;
        });
    }
    p.action("Snap To Ground", "Stand it level on the ground below. Key: G.", [] { snapSelectionToGround(); ui::refresh(); });
    p.action("Copy", "Pick up a copy of it to place (same rotation). Key: C.", [] { if (Item* i = item(g_sel[0])) copyToPreview(*i); });
    p.action("Duplicate In Place", "A copy of everything selected at the same spot; the copies get selected.", [] {
        std::vector<uint32_t> fresh;
        Op op{OP_ADD, {}};
        for (uint32_t id : g_sel)
            if (Item* i = item(id)) {
                Item c = *i;
                c.id = newId();
                c.e = Entity{};
                spawnItem(c);
                fresh.push_back(c.id);
                op.items.push_back(c);
            }
        pushOp(std::move(op));
        g_sel = fresh;
        util::notify("duplicated %zu (move them with RMB or IJKL)", fresh.size());
    });
    p.action("Add To Favourites", "Its model goes to Place Prop > Favourites.", [] { if (Item* i = item(g_sel[0])) toggleFav(i->model); });
    p.action("Fly Camera To It", "Puts the camera 6 m away, looking at it.", [] { if (Item* i = item(g_sel[0])) flyTo(*i); });
    p.action("Delete", "Remove it from the map. Key: Delete. Ctrl+Z brings it back.", [] { deleteItems(g_sel); ui::refresh(); });
    p.action("Clear Selection", "Key: Esc.", [] { g_sel.clear(); ui::refresh(); });
}

void buildMapList(ui::Page& p) {
    p.info("Items", "", [] { return util::fmt("%zu", g_items.size()); });
    for (const Item& it : g_items) {
        const uint32_t id = it.id;
        p.action(util::fmt("#%u  %s", it.id, it.model.c_str()), "Select it and fly the camera to it.", [id] {
            Item* i = item(id);
            if (!i) return;
            g_sel = {id};
            flyTo(*i);
        });
        p.val([id] {
            Item* i = item(id);
            return i ? util::fmt("%.0f m", game::dist(i->pos, camPos())) : std::string();
        });
    }
    for (size_t k = 0; k < g_hides.size(); ++k) {
        p.action("Hidden: " + g_hides[k].model, "Show this world object again.", [k] {
            if (k >= g_hides.size()) return;
            const Hide h = g_hides[k];
            vh::invoke<void>(kRemoveModelHide, h.pos, h.radius, h.key, FALSE);
            g_hides.erase(g_hides.begin() + long(k));
            g_dirty = true;
            ui::refresh();
        });
    }
}

void lineCopies(const Item& src) {
    Vector3 mn, mx;
    modelBox(src.key, &mn, &mx);
    const float len[3] = {mx.x - mn.x, mx.y - mn.y, mx.z - mn.z};
    const float stepLen = std::max(0.1f, len[g_lineAxis] + g_lineGap);
    const Vector3 ax = g_lineAxis == 0 ? vec(1, 0, 0) : g_lineAxis == 1 ? vec(0, 1, 0) : vec(0, 0, 1);
    Op op{OP_ADD, {}};
    for (int k = 1; k <= g_lineCount; ++k) {
        Item c = src;
        c.id = newId();
        c.e = Entity{};
        const float d = stepLen * float(k);
        c.pos = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(src.e, vec(ax.x * d, ax.y * d, ax.z * d));  // along its own axis
        spawnItem(c);
        op.items.push_back(c);
    }
    pushOp(std::move(op));
    util::notify("making %d copies in a line", g_lineCount);
}
void circleCopies(const Item& src) {
    Op op{OP_ADD, {}};
    // the source is the first point of the ring; the centre is g_circleRadius behind it
    const float ya = src.rot.z * kDeg;
    const Vector3 centre = vec(src.pos.x + std::sin(ya) * g_circleRadius, src.pos.y - std::cos(ya) * g_circleRadius, src.pos.z);
    for (int k = 1; k < g_circleCount; ++k) {
        const float a = 360.f * float(k) / float(g_circleCount);
        Item c = src;
        c.id = newId();
        c.e = Entity{};
        const float ang = (src.rot.z + a) * kDeg;
        c.pos = vec(centre.x - std::sin(ang) * g_circleRadius, centre.y + std::cos(ang) * g_circleRadius, src.pos.z);
        if (g_circleFace) c.rot.z = wrap180(src.rot.z + a);
        spawnItem(c);
        op.items.push_back(c);
    }
    pushOp(std::move(op));
    util::notify("making %d copies in a circle", g_circleCount - 1);
}
void gridCopies(const Item& src) {
    Vector3 mn, mx;
    modelBox(src.key, &mn, &mx);
    const float sx = std::max(0.1f, mx.x - mn.x + g_lineGap), sy = std::max(0.1f, mx.y - mn.y + g_lineGap);
    Op op{OP_ADD, {}};
    for (int r = 0; r < g_gridRows; ++r)
        for (int c2 = 0; c2 < g_gridCols; ++c2) {
            if (r == 0 && c2 == 0) continue;
            Item c = src;
            c.id = newId();
            c.e = Entity{};
            c.pos = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(src.e, vec(sx * float(c2), sy * float(r), 0));
            spawnItem(c);
            op.items.push_back(c);
        }
    pushOp(std::move(op));
    util::notify("making a %d x %d grid", g_gridCols, g_gridRows);
}

void buildLoad(ui::Page& p) {
    const auto files = util::listFiles(util::mapsDir(), L"*.xml");
    bool any = false;
    for (const std::string& f : files) {
        if (f == "Autosave.xml") continue;
        any = true;
        p.action(f.substr(0, f.size() - 4), "Load this map (the one you're editing is cleared: save it first).", [f] {
            loadMapFile(f);
            ui::pop();
        });
    }
    if (util::fileExists(util::mapsDir() + L"Autosave.xml"))
        p.action("Autosave", "The last autosave.", [] { loadMapFile("Autosave.xml"); ui::pop(); });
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
        dragEnd();  // collision back on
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
    g_mapPage = ui::create("Current Map");
    ui::get(g_mapPage).rebuild = buildMapList;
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
        .toggle("Tilt To Surface", &g_alignToSurface, "Placed items lean with the slope they're put on.", saveSettings);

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
              "Opens and closes the editor. F1 is free under larp: larp uses F2 F6 F7 F9 F10, Kerosene F3 F4 F5 F8 F11 F12.", saveSettings)
        .toggle("Outline Boxes", &g_showBoxes, "Boxes around the selection, the preview and what the crosshair is on.", saveSettings)
        .toggle("Axis Arrows", &g_showGizmo, "Red X, green Y, blue Z from the selected item.", saveSettings)
        .toggle("Live Preview In Lists", &g_livePreview, "The model under the menu cursor appears at the crosshair while you browse.", saveSettings)
        .toggle("Help Bar", &g_showHelp, "The key list at the bottom.", saveSettings)
        .info("Version", "", [] { return std::string(IMZ_VERSION); });

    ui::get(home)
        .link("Place Prop", browse[PROP], "15,000+ props from the game files, by category. Search, favourites (B), recently used.")
        .link("Place Vehicle", browse[VEHICLE], "Every vehicle, by class.")
        .link("Place Ped", browse[PED], "People and animals.")
        .link("Selection", g_selPage, "Exact position and rotation, frozen, collision, visible, copy, delete.")
        .val([] { return g_sel.empty() ? std::string() : util::fmt("%zu", g_sel.size()); })
        .link("Current Map", g_mapPage, "Everything on this map: pick one to go to it.")
        .val([] { return util::fmt("%zu", g_items.size()); })
        .link("Copy Tools", tools, "Lines, circles and grids of the selected item.")
        .link("Snapping", snap, "Grid, angle, stand on surface, tilt to surface.")
        .link("Camera", cam, "Fly speed, field of view, move your character here.")
        .link("Map File", file, "Name, save, load, new, load on start, autosave, export.")
        .action("Hide Looked-At World Object", "The game's own object under the crosshair (blue) disappears; saved with the map. "
                                               "Key: Shift+Delete. Current Map lists them to show again.",
                [] { hideWorldObject(g_hoverWorld); })
        .action("Undo", "Key: Ctrl+Z.", undo)
        .link("Settings", sets, "Editor key, outlines, help bar.")
        .action("Leave Editor", "Your map stays in the world. Key: the editor key.", [] { setOn(false); });
    ui::home();
}

bool active() { return g_on; }

void tick(double now, float dt) {
    const Ped p = game::me();
    if (!g_autoDone && p.valid() && game::exists(p)) {
        g_autoDone = true;
        loadAutoload();
        g_nextAutosave = now + 60.0 * std::max(1, g_autosaveMin);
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

    blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
    ENTITY::FREEZE_ENTITY_POSITION(p, TRUE);
    ENTITY::SET_ENTITY_VISIBLE(p, FALSE);
    ENTITY::SET_ENTITY_INVINCIBLE(p, TRUE);

    // menu first: it takes the arrows, Enter and Backspace it uses
    ui::tickMenu();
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
        if (ctrl && ui::keyPressed('Z')) undo();
        else if (ctrl && ui::keyPressed('S')) saveCurrent();
        else {
            const bool padA = ui::padPressed(ui::P_A), padB = ui::padPressed(ui::P_B), padX = ui::padPressed(ui::P_X), padY = ui::padPressed(ui::P_Y);
            if (ui::keyPressed(VK_TAB) || (ui::padPressed(ui::P_R3) && !ui::padDown(ui::P_LB))) g_rotateMode = !g_rotateMode;
            if (ui::padPressed(ui::P_L3)) g_padFast = !g_padFast;
            if (ui::padPressed(ui::P_START)) undo();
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
                        if (ui::keyDown(VK_SHIFT)) g_sel.push_back(id);
                        else g_sel = {id};
                    }
                    if (ui::current() == g_selPage) ui::refresh();
                } else {
                    if (g_hitOk)
                        util::notify("that's part of the map itself (buildings, roads, ground): only props, vehicles and peds can be selected");
                    if (!ui::keyDown(VK_SHIFT)) g_sel.clear();
                    if (ui::current() == g_selPage) ui::refresh();
                }
                util::log("click: item %u, world %s, %zu items, %zu selected", g_hoverId, g_hoverWorld.valid() ? "yes" : "no",
                          g_items.size(), g_sel.size());
                // held on, it drags (the left button or A; not F)
                const uint32_t got = g_hoverId ? g_hoverId : (g_nextId != nextBefore ? nextBefore : 0);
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
            if (ui::keyPressed(VK_DELETE) || padX) {
                if (ui::keyDown(VK_SHIFT)) hideWorldObject(g_hoverWorld);
                else if (!g_sel.empty()) deleteItems(g_sel);
                else if (g_hoverId) deleteItems({g_hoverId});
                if (ui::current() == g_selPage) ui::refresh();
            }
            if (ui::keyPressed('G') && !g_sel.empty()) snapSelectionToGround();
            if (const int w = ui::mouseWheel()) {
                // wheel: turn what you hold or have selected; otherwise the fly speed
                const float step = (kAngle[g_angleIdx] > 0.f ? kAngle[g_angleIdx] : 5.f) * float(w) * (ui::keyDown(VK_SHIFT) ? 3.f : 1.f);
                if (g_pv.on) g_pv.rot.z = wrap180(g_pv.rot.z + step);
                else if (!g_sel.empty()) { beginMod(now); rotateSelection(0, 0, step); }
                else g_camSpeed = std::max(0.1f, std::min(10.f, g_camSpeed * std::pow(1.25f, float(w))));
            }
            keysTick(now, dt);
            padTick(now, dt);
            dragTick(now);
        }
    }
    if (g_modOpen && now - g_modLast > 0.4) {
        g_modOpen = false;
        if (ui::current() == g_selPage) {
            const int keep = ui::get(g_selPage).sel;
            ui::refresh();
            ui::get(g_selPage).sel = keep;
        }
    }
    previewTick();
    listTick(now);
    drawHud();
}

}  // namespace editor
