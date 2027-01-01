// IMZ Map Editor - placed people: what they do, whose side they're on, what they carry.
//
// From Kerosene (MIT): giving an NPC a weapon, starting a fight with TASK_COMBAT_PED, the combat settings (this build's
// numbers aren't GTA V's) and the player's relationship group for friends were checked in game there. What each scenario
// looks like on an NPC, walking about, and whether one that's frozen plays its scenario were not: those are watched here
// while they run, and done another way when they don't take.
#include "imz.h"

namespace people {
namespace {
using game::vec;
bool yes(uint32_t v) { return (v & 0xFF) != 0; }
constexpr float kRad = 0.01745329252f;
bool g_freezeEnds = false;   // freezing a ped ended its scenario: not done again this session
bool g_arming = false;        // one at a time: what the map still has to make goes first
double g_armAfter = 0;
int g_heading = 0;           // the scenario's heading argument: 0 not known yet, 1 -1 means "as it stands", 2 it has to be said

uint32_t inHand(const Entity& p) {
    alignas(16) uint64_t o[2] = {};
    WEAPON::GET_CURRENT_PED_WEAPON(p, reinterpret_cast<Any>(o), 0, FALSE);
    return uint32_t(o[0]);
}
bool carries(const Entity& p, uint32_t w) { return yes(WEAPON::IS_PED_CARRYING_WEAPON(p, w)); }

// Worker fiber. The first "put it in your hands" is often ignored (without the retries Kerosene's guards stood there unarmed).
bool arm(const Entity& p, uint32_t w, std::string* why, bool* later, bool* soon) {
    if (!yes(WEAPON::IS_WEAPON_VALID(w))) { *why = "this game doesn't have it"; return false; }
    for (uint64_t fit : {0ull, 1ull | (2ull << 32)}) {
        if (!game::exists(p) || carries(p, w)) break;
        const vspawn::Gave g = vspawn::give(p, w, fit, why);
        if (g == vspawn::NOT_NOW) { *later = true; return false; }
        if (g == vspawn::REFUSED) continue;
        // the game says done before the ped has it: seen in game, a second or so later
        // (other work waiting for this fiber, such as a preview: only half a second, and it's looked at again soon)
        const double from = util::now();
        while (game::exists(p) && !carries(p, w) && util::now() - from < 2.5) {
            if (util::now() - from > 0.5 && jobs::pending() > 1) { *why = "still on its way"; *soon = true; return false; }
            WAIT(0);
        }
    }
    if (!game::exists(p)) { *why = "the ped is gone"; return false; }
    if (!carries(p, w)) { if (why->empty()) *why = "the game said it's done, and the ped doesn't have it"; return false; }
    if (const uint32_t ammo = WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON(p, w)) {
        alignas(16) uint64_t most[2] = {};
        WEAPON::GET_MAX_AMMO(p, reinterpret_cast<Any>(most), w);
        const int n = int(uint32_t(most[0]));
        WEAPON::SET_PED_AMMO_BY_TYPE(p, ammo, n > 0 ? n : 9999, 0);
    }
    for (int t = 0; t < 4; ++t) {
        WEAPON::SET_CURRENT_PED_WEAPON(p, w, TRUE, 0, FALSE, FALSE, 0);
        for (int f = 0; f < 15; ++f) {
            if (!game::exists(p)) return false;
            if (inHand(p) == w) return true;
            WAIT(0);
        }
    }
    return true;  // it has it on it, if not in its hand
}

bool isMelee(uint32_t w) { return !w || w == 0x29E48687u || w == 0xED6E6008u || w == 0x4969611Cu; }
// This build's numbers, as in Kerosene's (its list: 7 always fight, 43 never flee, 23 fights armed people without a weapon,
// 38 42 48 50 keeps on when shot at, 113 holds fire for a friend in the way, 17 goes after them; 8 15 65 161 are the ways to give up).
void combatSettings(const Entity& p, uint32_t weapon) {
    for (int on : {7, 43, 23, 38, 42, 48, 50, 113, 17}) PED::SET_PED_COMBAT_ATTRIBUTES(p, on, TRUE);
    for (int off : {8, 15, 65, 161}) PED::SET_PED_COMBAT_ATTRIBUTES(p, off, FALSE);
    PED::SET_PED_COMBAT_MOVEMENT(p, 2);
    PED::SET_PED_COMBAT_ABILITY(p, 1);
    PED::SET_PED_COMBAT_RANGE(p, isMelee(weapon) ? 0 : 1);
    PED::SET_PED_TARGET_LOSS_RESPONSE(p, 1);
    PED::SET_COMBAT_FLOAT(p, 8, 0.f);
    PED::SET_PED_ACCURACY(p, 40);
}
bool hates(int a, int b) {
    if (a == RED || a == BLUE) return (a == RED && b == BLUE) || (a == BLUE && b == RED);
    return (a == FRIEND && b == ENEMY) || (a == ENEMY && b == FRIEND);
}
uint32_t ownGroup(int team) {
    static uint32_t ids[TEAMS] = {};
    static bool made = false;
    if (!made) {
        made = true;
        ids[ENEMY] = util::joaat("imz_enemy");
        ids[RED] = util::joaat("imz_red");
        ids[BLUE] = util::joaat("imz_blue");
        alignas(16) uint64_t out[2] = {};
        for (int t : {int(ENEMY), int(RED), int(BLUE)}) {
            out[0] = out[1] = 0;
            PED::ADD_RELATIONSHIP_GROUP(int(ids[t]), reinterpret_cast<Any>(out));
        }
        for (int t : {int(ENEMY), int(RED), int(BLUE)}) PED::SET_RELATIONSHIP_BETWEEN_GROUPS(1, ids[t], ids[t]);
        PED::SET_RELATIONSHIP_BETWEEN_GROUPS(5, ids[RED], ids[BLUE]);
        PED::SET_RELATIONSHIP_BETWEEN_GROUPS(5, ids[BLUE], ids[RED]);
    }
    return ids[team];
}
void takeSide(const Entity& p, int team) {
    const uint32_t yours = PED::GET_PED_RELATIONSHIP_GROUP_HASH(game::me());
    if (team == ENEMY && yours) {
        PED::SET_RELATIONSHIP_BETWEEN_GROUPS(5, ownGroup(ENEMY), yours);
        PED::SET_RELATIONSHIP_BETWEEN_GROUPS(5, yours, ownGroup(ENEMY));
    }
    const uint32_t g = team == FRIEND ? yours : ownGroup(team);
    if (!g) return;
    PED::SET_PED_RELATIONSHIP_GROUP_HASH(p, g);
    PED::SET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH(p, g);  // or the game gives it its model's again
}

void handsUp(const Entity& e, const Wish& w) {
    if (w.act == "hands_up") TASK::TASK_HANDS_UP(e, 12000, game::me(), -1, 0);
    else TASK::TASK_COWER(e, 12000, game::me(), 0);
}
void putThere(const Entity& e, const Wish& w, bool keeps) {  // KEEPS: what it's doing goes on
    ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, w.pos, keeps ? TRUE : FALSE, keeps ? TRUE : FALSE, FALSE, -1.0f);
}
void startAct(State& st, const Entity& e, const Wish& w, double now) {
    PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
    PED::SET_PED_KEEP_TASK(e, TRUE);
    TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);
    st.doing = w.act;
    st.actAt = now;
    st.started = true;
    st.stillAt = now;
    st.stillFor = 0;
    if (w.frozen) putThere(e, w, false);  // it may have slipped while it was let go
    st.last = game::coords(e);
    if (w.act.empty()) {
        st.loose = false;
        ENTITY::FREEZE_ENTITY_POSITION(e, w.frozen ? TRUE : FALSE);
        if (!w.frozen) TASK::TASK_STAND_STILL(e, -1);
        return;
    }
    ENTITY::FREEZE_ENTITY_POSITION(e, FALSE);  // the task starts on its feet; frozen again in a moment, if it's to be
    st.loose = true;
    if (w.act == "walk_here" && st.fails < 2) TASK::TASK_WANDER_IN_AREA(e, w.pos, 15.f, 2.f, 4.f, FALSE);
    else if (w.act == "walk_here" || w.act == "walk_anywhere") TASK::TASK_WANDER_STANDARD(e, 10.f, 10);
    else if (w.act == "hands_up" || w.act == "cower") handsUp(e, w);
    else
        TASK::TASK_START_SCENARIO_IN_PLACE_HASH(e, util::joaat(w.act.c_str()), -1, st.fails ? FALSE : TRUE, 0,
                                                g_heading == 2 ? w.rot.z * kRad : -1.0f, FALSE);
}
float turned(float a) {
    while (a > 180.f) a -= 360.f;
    while (a < -180.f) a += 360.f;
    return std::fabs(a);
}
// It was told to: is it doing it?
void watchAct(State& st, const Entity& e, const Wish& w, double now) {
    const double since = now - st.actAt;
    if (w.act.empty()) return;
    if (w.act == "hands_up" || w.act == "cower") {  // they're given for a while: again before it ends
        if (st.loose && w.frozen && since > 1.5) {  // and it's held where you put it
            putThere(e, w, true);
            ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
            st.loose = false;
        }
        if (since > 10.0) {
            handsUp(e, w);
            st.actAt = now;
            st.loose = false;
        }
        return;
    }
    if (needsFeet(w.act)) {
        const Vector3 at = game::coords(e);
        if (game::dist(at, st.last) > 0.5f) {
            st.last = at;
            st.stillFor = 0;
            if (st.fails < 2) st.fails = 0;
        }
        if (w.act == "walk_here" && st.fails >= 2 && since > 20.0 && game::dist(at, w.pos) > 25.f) {
            st.fails = 0;  // it was sent off another way, as it stood stuck: back to its own corner
            return startAct(st, e, w, now);
        }
        if (st.stillFor > 25.0) { ++st.fails; startAct(st, e, w, now); }
        return;
    }
    if (since < 2.0) return;
    const bool on = yes(PED::IS_PED_USING_ANY_SCENARIO(e, FALSE));
    if (on && g_heading == 0 && turned(w.rot.z + 57.3f) > 25.f) {  // what it made of -1
        const float yaw = ENTITY::GET_ENTITY_HEADING(e) / kRad;
        if (turned(yaw - w.rot.z) < 12.f) g_heading = 1;
        else if (turned(yaw + 57.3f) < 12.f) {
            g_heading = 2;
            util::log("people: a scenario takes its heading as said: %s is turned again", w.act.c_str());
            return startAct(st, e, w, now);
        }
    }
    if (on && st.loose && w.frozen && !g_freezeEnds) {  // it has begun: now it's held where you put it
        putThere(e, w, true);
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        st.loose = false;
        st.stillAt = now;
        return;
    }
    if (on) { if (since > 30.0) st.fails = 0; return; }
    if (st.fails >= 4) return;  // it won't do this one: it stands
    if (!st.loose && now - st.stillAt < 6.0 && !g_freezeEnds) {
        g_freezeEnds = true;
        util::log("people: freezing a ped ends its scenario: they're left unfrozen while they do one");
    }
    ++st.fails;
    if (st.fails >= 4) {
        util::log("people: %s doesn't take on this ped: it stands", w.act.c_str());
        TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);
        if (w.frozen) putThere(e, w, false);
        ENTITY::FREEZE_ENTITY_POSITION(e, w.frozen ? TRUE : FALSE);
        return;
    }
    startAct(st, e, w, now);
}
bool fightTick(State& st, const Entity& e, const Wish& w, const std::vector<Who>& all, double now) {
    const Vector3 at = game::coords(e);
    const Who* best = nullptr;
    Who you{game::me(), FRIEND, vec(0, 0, 0)};
    float near_ = st.fighting ? 120.f : 60.f;
    auto look = [&](const Who& o) {
        const float d = game::dist(o.at, at) * (st.fighting && o.e == st.foe ? 0.7f : 1.f);  // not back and forth between two
        if (o.e == e || !hates(w.team, o.team) || d >= near_) return;
        near_ = d;
        best = &o;
    };
    for (const Who& o : all) look(o);
    if (w.team == ENEMY && game::exists(you.e) && !down(you.e)) {
        you.at = game::coords(you.e);
        look(you);
    }
    if (!best) {
        if (!st.fighting) return false;
        st.fighting = false;  // it's over: back to what it was doing
        st.started = false;
        st.foe = Entity{};
        TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);
        return false;
    }
    if (st.fighting && st.foe == best->e && now - st.actAt < 1.5) return true;  // it has just been told
    const bool busy = st.fighting && st.foe == best->e && (yes(PED::IS_PED_IN_COMBAT(e, best->e)) || yes(PED::IS_PED_SHOOTING(e)));
    if (busy && now - st.actAt < 15.0) return true;
    if (!st.fighting || !busy) {
        if (!st.fighting) {
            TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);  // once: cleared again and again they only twitch
            ENTITY::FREEZE_ENTITY_POSITION(e, w.frozen && w.act.empty() ? TRUE : FALSE);
        }
        combatSettings(e, st.armed);
        TASK::TASK_COMBAT_PED(e, best->e, 0, 0, 0, 0);
    }
    combatSettings(e, st.armed);  // the task brings its own: these go on top
    st.fighting = true;
    st.foe = best->e;
    st.actAt = now;
    return true;
}
}  // namespace

std::vector<Act> g_acts;
const std::vector<Weapon> kWeapons = {{"None", 0},
                                      {"Pistol", 0x5875B5DCu},
                                      {"Heavy Pistol", 0x29EB8AE0u},
                                      {"Revolver", 0x63900E61u},
                                      {"Small Revolver", 0xB0942FB7u},
                                      {"Submachine Gun", 0xEDDA1BF8u},
                                      {"Assault Rifle", 0x5DD5E66Du},
                                      {"Carbine", 0x298D4E30u},
                                      {"Pump Shotgun", 0xF238661Cu},
                                      {"Combat Shotgun", 0x8A47693Cu},
                                      {"Sniper Rifle", 0x3DB03763u},
                                      {"Machine Gun", 0xD1882243u},
                                      {"Machete", 0xED6E6008u},
                                      {"Baseball Bat", 0x29E48687u},
                                      {"Knife", 0x4969611Cu}};
const char* const kTeamIds[TEAMS] = {"", "friend", "enemy", "red", "blue"};
const std::vector<std::string> kTeamNames = {"Nobody's", "Your Friend", "Your Enemy", "Red Team", "Blue Team"};

void load() {
    g_acts = {{"", "Stand Still", "", ""},
              {"Walk", "Walk Around Here", "walk_here", ""},
              {"Walk", "Walk Anywhere", "walk_anywhere", ""},
              {"Scared", "Hands Up", "hands_up", ""},
              {"Scared", "Cower", "cower", ""}};
    for (const std::string& l : util::readLines(util::dataDir() + L"actions.txt")) {
        if (l.empty() || l[0] == '#') continue;
        const auto p = util::split(l, '|');
        if (p.size() < 3) continue;
        Act a{util::trim(p[0]), util::trim(p[1]), script::plain(util::lower(p[2]), 64), p.size() > 3 ? util::trim(p[3]) : ""};
        if (!a.id.empty() && !findAct(a.id)) g_acts.push_back(a);
    }
}
const Act* findAct(const std::string& id) {
    for (const Act& a : g_acts)
        if (a.id == id) return &a;
    return nullptr;
}
int weaponIndex(uint32_t hash) {
    for (size_t i = 0; i < kWeapons.size(); ++i)
        if (kWeapons[i].hash == hash) return int(i);
    return 0;
}
bool needsFeet(const std::string& act) { return act == "walk_here" || act == "walk_anywhere"; }
// By its health, not IS_PED_DEAD_OR_DYING: asked of many peds again and again that one hung the game (Kerosene).
bool down(const Entity& e) {
    const int hp = ENTITY::GET_ENTITY_HEALTH(e);
    return hp <= 20 || (hp <= 100 && yes(PED::IS_PED_RAGDOLL(e)));
}

void tick(State& st, const Entity& e, const Wish& asked, const std::vector<Who>& all, bool fights, double now) {
    Wish w = asked;
    if (w.frozen && needsFeet(w.act)) w.act.clear();  // Frozen says it stays there
    if (st.e != e) {  // another one stands for it now
        st = State{};
        st.e = e;
    }
    uint64_t sig = 14695981039346656037ull;
    auto mix = [&sig](uint64_t v) { sig = (sig ^ v) * 1099511628211ull; };
    for (char c : w.act) mix(uint8_t(c));
    for (float f : {w.pos.x, w.pos.y, w.pos.z, w.rot.x, w.rot.y, w.rot.z}) mix(uint64_t(int64_t(std::lround(f * 100.f))));
    mix(w.frozen);
    mix(uint64_t(w.team) << 8);
    if (sig != st.sig) {  // you changed it, or are moving it: once that's settled, it starts over
        const bool first = st.sig == 0;
        st.sig = sig;
        st.settle = now + (first ? 0.3 : 0.7);
        st.started = false;
        st.fails = 0;
    }
    if (now < st.next || now < st.settle || st.dead) return;
    st.next = now + 0.4;
    if (st.ticked > 0) st.stillFor += std::min(now - st.ticked, 0.6);  // the clock goes on while the game is paused
    st.ticked = now;
    if (w.act.empty() && w.team == NOBODY && !w.weapon && !st.armed && st.doing.empty() && st.team == NOBODY) return;  // as placed: it stands
    if (down(e)) { st.dead = ENTITY::GET_ENTITY_HEALTH(e) <= 20; return; }

    if (w.team != NOBODY && (st.team != w.team || now - st.sideAt > 2.5)) {  // the game gives peds their old group back
        takeSide(e, w.team);
        st.team = w.team;
        st.sideAt = now;
    }
    if (w.weapon && w.weapon != st.armed && !st.arming && !g_arming && now >= g_armAfter && now >= st.armAt) {
        // by the entity: the list it's in may have changed by the time it's done
        const uint32_t weapon = w.weapon;
        st.arming = g_arming = jobs::post("arm", [e, weapon] {
            std::string why;
            bool later = false, soon = false;
            const bool ok = game::exists(e) && arm(e, weapon, &why, &later, &soon);
            if (ok) util::log("people: weapon 0x%08X given, %s", weapon, game::exists(e) && inHand(e) == weapon ? "in hand" : "carried, not in hand");
            if (!ok && !soon) util::log("people: couldn't give the weapon 0x%08X: %s", weapon, why.c_str());
            g_arming = false;
            if (!ok) g_armAfter = util::now() + (later ? 15.0 : soon ? 1.5 : 1.0);
            editor::armed(e, ok ? weapon : 0, later || soon);
        });
    }
    if (st.arming) return;
    if (w.team != NOBODY && fights && fightTick(st, e, w, all, now)) return;
    if (st.fighting) {  // the editor was opened in the middle of it
        st.fighting = false;
        st.started = false;
        TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);
    }
    if (!st.started || st.doing != w.act) startAct(st, e, w, now);
    else watchAct(st, e, w, now);
}
}  // namespace people
