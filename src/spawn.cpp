// IMZ Map Editor - entity creation through the game's own async create natives.
// Adapted from Kerosene's spawn.cpp (MIT License, Copyright (c) 2026 ACDevkit and the Kerosene contributors,
// https://github.com/ACDevkit/Kerosene): GTA VI creates entities through async natives that need a token for the
// calling script program's create-task type. This finds the game's TLS slot, the token, calls the create native,
// pins the task, waits for it to finish and reads the entity. Addresses are for build 1.0.2.1 only.
#include "imz.h"
#include <intrin.h>


namespace vspawn {
namespace {
constexpr uint32_t kBuild = 1794606036u;
constexpr uint64_t kPinRva = 0x381A110, kUnpinRva = 0x205D410;
constexpr uint64_t kVehicleTask = 0xB160382E3F59FF92ull, kPedTask = 0x50C400F33D4A0D55ull;
constexpr uint64_t kCreateVehicle = 0xE964952958DEF7B3ull, kCreatePed = 0x84FAC91ED5FE7B56ull;
// Objects: VI_CREATE_OBJECT_ASYNC. Its handler (0x144C129C0) reads 11 cells: model +0x00, position +0x08 (two
// cells), bools +0x18 / +0x20, an unread cell +0x28, bools +0x30 / +0x38, int +0x40, u64 +0x48 (cancel token),
// type token +0x50. The game's scripts call it (model, pos, 1, 1, 0, 0, 1, 0, 0, token); the task type is
// 0x5A67CA801EB43EC7 (the TypeHandle they pass). Cell 6 (+0x30) is GTA V's "dynamic": a prop made with 0 stays static
// whatever is done to it later, so one that has to fall is made with 1 (Kerosene 0.14.1 found this in game).
constexpr uint64_t kObjectTask = 0x5A67CA801EB43EC7ull, kCreateObject = 0xB5D931480F975EE7ull;
// How long a create is waited for: at least this many frames and at least this long. 300 frames alone are 2 s at 144 fps,
// and a create given up on that early was made all the same: a second copy nobody owned (Kerosene 0.13.1).
constexpr int kMaxFrames = 300;
constexpr double kMaxWaitS = 12.0, kLateWatchS = 600.0;

// Creates given up on, still pinned: tickLate deletes what they turn out to make.
struct Late {
    uint64_t holder[4];
    double since;
    std::string what;
};
std::vector<Late> g_late;
bool g_timedOut = false;

uint64_t g_imgLo = 0, g_imgHi = 0;
int g_slot = -1;

bool readable(uint64_t p, size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi;
    for (uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000) {
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE))
            return false;
    }
    return true;
}
uint64_t rd64(uint64_t p) { return readable(p, 8) ? *reinterpret_cast<uint64_t*>(p) : 0; }
uint32_t rd32(uint64_t p) { return readable(p, 4) ? *reinterpret_cast<uint32_t*>(p) : 0; }

bool imageRange() {
    if (g_imgHi) return true;
    uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    if (!readable(base, 0x400)) return false;
    uint32_t pe = rd32(base + 0x3C);
    uint32_t size = rd32(base + pe + 0x18 + 0x38);  // OptionalHeader.SizeOfImage
    if (!size) return false;
    g_imgLo = base;
    g_imgHi = base + size;
    return true;
}
bool inImage(uint64_t p) { return p >= g_imgLo && p < g_imgHi; }

// The game's TLS block for this OS thread (fibers can move between OS threads at WAIT: call each time).
#ifdef _WIN32
uint64_t blockAt(int slot) { return rd64(__readgsqword(0x58) + uint64_t(slot) * 8); }
#else
uint64_t blockAt(int) { return 0; }  // simulator: no game TLS, so creation falls back to ViceHook's calls
#endif

// The script program the task builder would use, through slot `slot`; 0 if that slot isn't the game's.
uint64_t programVia(int slot) {
    uint64_t blk = blockAt(slot);
    uint64_t ctx = blk ? rd64(blk + 0x1478) : 0;
    uint64_t vt = ctx && readable(ctx, 8) ? rd64(ctx) : 0;
    uint64_t f4 = vt && inImage(vt) ? rd64(vt + 0x20) : 0;
    if (!f4 || !inImage(f4)) return 0;
    uint64_t prog = reinterpret_cast<uint64_t (*)(uint64_t)>(f4)(ctx);
    uint32_t count = prog ? rd32(prog + 0x144) : 0;
    return (count > 0 && count <= 64 && readable(rd64(prog + 0x148), 24)) ? prog : 0;
}

uint64_t currentProgram() {
    if (!imageRange()) return 0;
    if (g_slot >= 0) {
        if (uint64_t p = programVia(g_slot)) return p;
    }
    for (int k = 0; k < 128; ++k) {
        if (uint64_t p = programVia(k)) {
            if (k != g_slot) util::log("spawn: the game's TLS slot is %d (ViceHook assumes 16)", k);
            g_slot = k;
            return p;
        }
    }
    return 0;
}

uint32_t tokenScan(uint64_t prog, uint64_t typeHash) {
    uint64_t tab = rd64(prog + 0x148);
    uint32_t count = rd32(prog + 0x144);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        uint64_t e = tab + i * 24ull;
        if (!readable(e, 24)) break;
        uint64_t recs = rd64(rd64(e) + 0x30);
        uint32_t base = rd32(e + 0x10), end = rd32(e + 0x14);
        if (!recs || end <= base || end - base > 200000) continue;
        for (uint32_t first = base; first < end; first += 1024) {
            uint32_t n = std::min<uint32_t>(1024, end - first);
            uint64_t blk = recs + uint64_t(first - base) * 136;
            if (!readable(blk, size_t(n) * 136)) break;
            for (uint32_t t = 0; t < n; ++t)
                if (*reinterpret_cast<uint64_t*>(blk + uint64_t(t) * 136 + 0x10) == typeHash) return first + t;
        }
    }
    return 0;
}
bool tokenIs(uint64_t prog, uint32_t token, uint64_t typeHash) {
    const uint64_t tab = rd64(prog + 0x148);
    const uint32_t count = rd32(prog + 0x144);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        const uint64_t e = tab + i * 24ull;
        if (!readable(e, 24)) break;
        const uint32_t base = rd32(e + 0x10), end = rd32(e + 0x14);
        if (token < base || token >= end) continue;
        const uint64_t recs = rd64(rd64(e) + 0x30);
        if (recs && rd64(recs + uint64_t(token - base) * 136 + 0x10) == typeHash) return true;
    }
    return false;
}
// Looking through the records takes a while, so what's found is kept per program and type, and looked at again before
// it's used (another program may be at that address by now). Not found is kept for a second only.
uint32_t tokenFor(uint64_t prog, uint64_t typeHash) {
    struct Known { uint64_t prog, hash; uint32_t token; double at; };
    static std::vector<Known> known;
    for (size_t i = 0; i < known.size(); ++i) {
        const Known k = known[i];
        if (k.prog != prog || k.hash != typeHash) continue;
        if (k.token ? tokenIs(prog, k.token, typeHash) : util::now() - k.at < 1.0) return k.token;
        known.erase(known.begin() + long(i));
        break;
    }
    const uint32_t t = tokenScan(prog, typeHash);
    if (known.size() > 256) known.clear();
    known.push_back({prog, typeHash, t, util::now()});
    return t;
}
// The program is the one of the function the script is running at the moment: a few frames on it may be in another that
// has the type (Kerosene 0.13.1).
uint32_t tokenSoon(uint64_t prog, uint64_t typeHash) {
    uint32_t t = tokenFor(prog, typeHash);
    for (int f = 0; f < 5 && !t; ++f) {
        WAIT(0);
        if (const uint64_t p = currentProgram()) t = tokenFor(p, typeHash);
    }
    return t;
}

// Where a strong handle's object is now (the GC moves objects): heap context [block + 0x1470],
// slots at +0x1610, stride at +0x161C, each slot `object | 1 << 56`.
uint64_t resolveStrong(uint32_t handle) {
    uint64_t blk = blockAt(g_slot);
    uint64_t heap = blk ? rd64(blk + 0x1470) : 0;
    if (!heap) return 0;
    uint64_t slots = rd64(heap + 0x1610);
    uint32_t stride = rd32(heap + 0x161C);
    if (!slots || !stride) return 0;
    return rd64(slots + uint64_t((handle >> 4) & 0xFFFFFF) * stride) & 0x00FFFFFFFFFFFFFFull;
}

bool finish(uint64_t task, Entity* out, const char* what, std::string* why) {
    *out = Entity{};
    if (!readable(task, 0x40)) { *why = "the create native returned no task"; return false; }
    uint64_t holder[4] = {};
    reinterpret_cast<void (*)(void*, void*)>(g_imgLo + kPinRva)(holder, reinterpret_cast<void*>(task));
    uint32_t handle = uint32_t(holder[0]);
    if (!handle) { *why = "couldn't hold the task (pin gave no handle)"; return false; }
    const double start = util::now();
    for (int frame = 0; frame < kMaxFrames || util::now() - start < kMaxWaitS; ++frame) {
        uint64_t at = resolveStrong(handle);
        if (at && readable(at, 0x40)) {
            const uint64_t* q = reinterpret_cast<const uint64_t*>(at);
            if (((q[2] >> 16) & 0xFF) == 5) {
                uint64_t err = q[4], a = q[5], b = q[6];
                reinterpret_cast<void (*)(void*, void*)>(g_imgLo + kUnpinRva)(holder, nullptr);  // only once done
                if (err) { *why = "the game refused it"; return false; }
                out->a = a;
                out->b = b;
                if (!out->valid()) { *why = "the task finished with no entity"; return false; }
                return true;
            }
        }
        WAIT(0);
    }
    // A running task must not be released (that corrupted the heap in ViceHook's tests): leave it pinned, and watch it.
    g_timedOut = true;
    Late l;
    memcpy(l.holder, holder, sizeof(holder));
    l.since = util::now();
    l.what = what;
    g_late.push_back(l);
    *why = util::fmt("the game didn't finish it in %.0f s", kMaxWaitS);
    util::log("spawn: %s still running after %.0f s (left pinned; if it's made after all, it's removed)", what, kMaxWaitS);
    return false;
}

bool ready(std::string* why) {
    g_timedOut = false;
    if (getGameVersion() != kBuild) { *why = "only build 1.0.2.1 is known"; return false; }
    if (!imageRange()) { *why = "game image not found"; return false; }
    return true;
}
}  // namespace

bool vehicle(uint64_t key, Vector3 pos, float heading, Vehicle* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t prog = currentProgram();
    if (!prog) { *why = "no script program found on any TLS slot"; return false; }
    uint32_t token = tokenSoon(prog, kVehicleTask);
    if (!token) { *why = "this script program has no vehicle task type"; return false; }
    // ViceHook's block (spawn.cpp): model +0x00, -1 at +0x1C, position +0x20, heading +0x30, flags 0x10100 +0x38,
    // -1.0f at +0x54, then the cancel token (0) and the type token.
    // (+0x08 is the game's per-model field: 0 works; a mod kit hash there never finishes, tested 2026-12-06. +0x1C
    // doesn't pick a version either: versions are presets, applied after creation, vehpresets.cpp.)
    uint64_t cells[14] = {key, 0, 0, 0xFFFFFFFF00000000ull};
    memcpy(&cells[4], &pos, 12);
    memcpy(&cells[6], &heading, 4);
    cells[7] = 0x10100;
    cells[10] = 0xBF80000000000000ull;
    cells[13] = token;
    nativeInit(kCreateVehicle);
    for (uint64_t c : cells) nativePush64(c);
    uint64_t task = nativeCall()[0];
    return finish(task, out, "vehicle", why);
}

bool ped(uint64_t key, Vector3 pos, float heading, Ped* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t prog = currentProgram();
    if (!prog) { *why = "no script program found on any TLS slot"; return false; }
    uint32_t token = tokenSoon(prog, kPedTask);
    if (!token) { *why = "this script program has no ped task type"; return false; }
    // The game's own calls: model, position, heading, true, false, true, (unread), per-call u64 (0 works),
    // -15793149, true, two cells {0, managed object} (0, 0 work), type token.
    uint64_t cells[14] = {key, 0, 0, 0, 1, 0, 1, 0, 0, static_cast<uint32_t>(-15793149), 1, 0, 0, token};
    memcpy(&cells[1], &pos, 16);
    memcpy(&cells[3], &heading, 4);
    nativeInit(kCreatePed);
    for (uint64_t c : cells) nativePush64(c);
    uint64_t task = nativeCall()[0];
    return finish(task, out, "ped", why);
}

// Two calls, both seen working in game: the game's own (static: stays exactly where it's put, the editor's way since
// 1.0.0) and Kerosene's Spooner's (dynamic: it can fall and be knocked over once it's let go of).
bool object(uint64_t key, Vector3 pos, bool dynamic, Entity* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t prog = currentProgram();
    if (!prog) { *why = "no script program found on any TLS slot"; return false; }
    uint32_t token = tokenSoon(prog, kObjectTask);
    if (!token) { *why = "this script program has no object task type"; return false; }
    uint64_t cells[11] = {key, 0, 0, 1, 1, 0, 0, 1, 0, 0, token};
    if (dynamic) cells[3] = 0, cells[6] = 1, cells[7] = 0;
    memcpy(&cells[1], &pos, 12);
    nativeInit(kCreateObject);
    for (uint64_t c : cells) nativePush64(c);
    uint64_t task = nativeCall()[0];
    return finish(task, out, "object", why);
}

bool timedOut() { return g_timedOut; }

// A weapon for an NPC: weapons are inventory items, and the game's own loadouts give an NPC nothing (Kerosene, checked in
// game). FIT: 0 into a free place, 1 | 2 << 32 in place of what it carries there. Fails where the story script running at
// the moment has no such task type (Kerosene then borrows another program for the call; that isn't done here).
Gave give(const Entity& ped, uint32_t weapon, uint64_t fit, std::string* why) {
    if (!ready(why)) return NOT_NOW;
    const uint64_t prog = currentProgram();
    if (!prog) { *why = "no script program found on any TLS slot"; return NOT_NOW; }
    const uint32_t token = tokenSoon(prog, kVehicleTask);
    if (!token) { *why = "this script program has no item task type"; return NOT_NOW; }
    if (!game::exists(ped)) { *why = "the ped is gone"; return REFUSED; }
    const uint64_t cells[10] = {ped.a, ped.b, 0, 0, weapon, 1ull | (0xFFFFFFFFull << 32), 0xE4DF46D5ull << 32, fit, 0, token};
    nativeInit(0xF6B90B9A3B4F8493ull);  // VI_GIVE_ITEM_TO_PED_ASYNC
    for (uint64_t c : cells) nativePush64(c);
    const uint64_t task = nativeCall()[0];
    if (!readable(task, 0x40)) { *why = "no task came back"; return REFUSED; }
    uint64_t holder[4] = {};
    reinterpret_cast<void (*)(void*, void*)>(g_imgLo + kPinRva)(holder, reinterpret_cast<void*>(task));
    if (!uint32_t(holder[0])) { *why = "couldn't hold the task"; return REFUSED; }
    for (int frame = 0; frame < 90; ++frame) {
        const uint64_t at = resolveStrong(uint32_t(holder[0]));
        const uint32_t st = at && readable(at, 0x40) ? uint32_t((reinterpret_cast<const uint64_t*>(at)[2] >> 16) & 0xFF) : 0;
        if (st >= 5) {
            reinterpret_cast<void (*)(void*, void*)>(g_imgLo + kUnpinRva)(holder, nullptr);
            if (st != 5) *why = util::fmt("status %u", st);
            return st == 5 ? GAVE : REFUSED;
        }
        WAIT(0);
    }
    *why = "still running";  // left pinned: a running task must not be let go of
    return REFUSED;
}

// Every frame, script thread: the creates given up on. One the game has finished is let go of, and what it made deleted.
void tickLate(double now) {
    if (g_late.empty() || !g_imgLo) return;
    for (size_t i = 0; i < g_late.size();) {
        Late& l = g_late[i];
        const uint64_t at = resolveStrong(uint32_t(l.holder[0]));
        bool drop = now - l.since > kLateWatchS;  // still running after that: it stays pinned, no longer watched
        if (at && readable(at, 0x40)) {
            const uint64_t* q = reinterpret_cast<const uint64_t*>(at);
            if (((q[2] >> 16) & 0xFF) == 5) {
                const uint64_t err = q[4];
                Entity e;
                e.a = q[5];
                e.b = q[6];
                reinterpret_cast<void (*)(void*, void*)>(g_imgLo + kUnpinRva)(l.holder, nullptr);
                const bool made = !err && e.valid() && game::exists(e);
                if (made) game::drop(e);
                util::log("spawn: the %s given up on %.0f s ago is done: %s", l.what.c_str(), now - l.since,
                          made ? "it was made after all, removed" : "nothing to remove");
                drop = true;
            }
        }
        if (drop) g_late.erase(g_late.begin() + long(i));
        else ++i;
    }
}

}  // namespace vspawn
