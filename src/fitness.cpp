// BodyKit - the game's fitness records and bites (1.0.0). GPL-3.0-or-later.
//
// Ported from Heavy Weight (sweetbellly, GPL-3.0-or-later, github.com/sweetbellly/heavy-weight-kerosene), whose research
// this is:
//  - The fitness script keeps a record per character. Its character object holds the character hash, 8 bytes on an owner id,
//    and at +68 a pointer to S-8, the record, whose first field is the character hash again. S+16 is the day's calories
//    (food less workouts, -50..125), S+8 the game's fat level (0..3), S+20 the muscle level. The records live in the
//    script heap (the game keeps a pointer to it at game+098C41B0) and move on every load, so they're looked for again
//    when the one we hold stops looking right. BodyKit looks through the script heap a few megabytes a frame, on its
//    own script, so nothing runs on a thread of ours.
//  - The calories stop at 125, so a bite past that can't be told by the record. The fitness script's func_012a70 (script
//    000069, name hash 17CA1D94), where an item's effects go to a character, is written anew with the food of each bite
//    added to a number of ours and, 8 bytes on, the object of the character who got it (eat_count.inc). It's put back
//    when BodyKit unloads; the number's memory is never given back (the script may be on its way there).
#include "bk.h"

#include <cmath>
#include <cstring>

namespace fitness {
#if defined(_WIN32) && defined(_MSC_VER)
namespace {
constexpr uint32_t kBuild = 1794606036u;
constexpr uint32_t kJasonHash = 0x072B3FF4u, kLuciaHash = 0xD058819Fu;
constexpr uint32_t kOwner[2] = {0x25350E5Cu, 0xB3634B85u};  // Jason, Lucia
constexpr uint32_t kScriptHeap = 0x098C41B0;
constexpr uintptr_t kHeapBack = 4u << 20, kHeapOn = 64u << 20;
constexpr size_t kStep = 4u << 20;  // bytes looked through each frame
constexpr uint32_t kFitnessScript = 0x17CA1D94;
#include "eat_count.inc"

uintptr_t g_base = 0;
int g_state = 0;  // 0 not checked, 1 ok, -1 off

bool peek(uintptr_t a, void* out, size_t n) {
    __try {
        memcpy(out, reinterpret_cast<const void*>(a), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T> bool rd(uintptr_t a, T& v) { return a > 0x10000 && peek(a, &v, sizeof(T)); }
bool put(uintptr_t a, const void* b, size_t n) {
    __try {
        memcpy(reinterpret_cast<void*>(a), b, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
uint32_t hashOf(int w) { return w == 0 ? kJasonHash : kLuciaHash; }

bool gameOk() {
    if (g_state) return g_state > 0;
    g_state = -1;
    g_base = reinterpret_cast<uintptr_t>(getGameBase());
    uint32_t pe = 0, stamp = 0;
    if (!g_base || !rd(g_base + 0x3C, pe) || pe < 0x40 || pe > 0x1000 || !rd(g_base + pe + 8, stamp) || stamp != kBuild) {
        util::log("fitness: not game build 1.0.2.1: the game's records aren't read");
        return false;
    }
    g_state = 1;
    return true;
}

// ---- records ----
struct Rec { uintptr_t S = 0; uint64_t header = 0; uintptr_t object = 0; uint32_t time = 0; };
Rec g_rec[2];
int g_gen = 0;  // goes up when a record is found at a new place (a load, or the first find)
bool recRead(uintptr_t S, uint32_t* f, int n, uint64_t* header) {
    __try {
        for (int i = 0; i < n; ++i) f[i] = reinterpret_cast<const volatile uint32_t*>(S)[i];
        if (header) *header = *reinterpret_cast<const volatile uint64_t*>(S - 8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool looksRight(const uint32_t* f, uint32_t hash) {
    return f[0] == hash && f[1] <= 20 && f[2] <= 3 && f[5] <= 4 && (f[3] == 0 || f[3] == 1 || f[3] == 0xFFFFFFFFu);
}
bool recOk(int w) {
    uint32_t f[6];
    uint64_t h = 0;
    return g_rec[w].S && recRead(g_rec[w].S, f, 6, &h) && h == g_rec[w].header && looksRight(f, hashOf(w));
}
// The search: through the script heap, a step a frame
struct Search { bool on = false; uintptr_t at = 0, end = 0; Rec found[2]; double startedAt = 0; } g_find;
double g_nextFind = 3.0;
int g_findRuns = 0;
void takeObject(uintptr_t at, Rec* found) {
    uint32_t hash = 0;
    if (!rd(at, hash)) return;
    const int w = hash == kJasonHash ? 0 : 1;
    uint64_t p = 0, header = 0;
    uint32_t f[14] = {};
    if (!rd(at + 68, p) || p < 0x10000 || p > 0x7FFFFFFFFFFFull || (p & 3)) return;
    const uintptr_t S = uintptr_t(p) + 8;
    if (!recRead(S, f, 14, &header) || !looksRight(f, hash)) return;
    if (!found[w].S || f[13] >= found[w].time) found[w] = {S, header, at, f[13]};
}
// Places in [from, to) with a character hash and its owner id two fields on; a page that can't be read is passed over.
void scan(uintptr_t from, uintptr_t to, Rec* found) {
    const uint32_t* p = reinterpret_cast<const uint32_t*>(from);
    const size_t n = (to - from) / 4;
    size_t i = 0;
    while (i + 2 < n) {
        __try {
            for (; i + 2 < n; ++i) {
                const uint32_t v = p[i];
                if ((v == kLuciaHash && p[i + 2] == kOwner[1]) || (v == kJasonHash && p[i + 2] == kOwner[0])) takeObject(uintptr_t(p + i), found);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            const uintptr_t next = (uintptr_t(p + i + 2) & ~uintptr_t(0xFFF)) + 0x1000;
            i = std::max(i + 1, size_t((next - uintptr_t(p)) / 4));
        }
    }
}
void findStart(double now) {
    uintptr_t heap = 0;
    if (!rd(g_base + kScriptHeap, heap) || heap < kHeapBack + 0x10000 || heap > 0x7FFFFFFFFFFFull) {
        g_nextFind = now + 10.0;
        return;
    }
    g_find = Search{};
    g_find.on = true;
    g_find.at = (heap & ~uintptr_t(0xFFFF)) - kHeapBack;
    g_find.end = heap + kHeapOn;
    g_find.startedAt = now;
}
void findStep(double now) {
    if (!g_find.on) return;
    const uintptr_t stop = std::min(g_find.end, g_find.at + kStep);
    for (uintptr_t a = g_find.at; a < stop;) {  // only committed, writable memory
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi)) { a = stop; break; }
        const uintptr_t rend = std::min(uintptr_t(mi.BaseAddress) + mi.RegionSize, stop);
        const bool rw = mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
                        !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS));
        if (rw) scan(a, std::min(rend + 8, uintptr_t(mi.BaseAddress) + mi.RegionSize), g_find.found);
        if (rend <= a) break;
        a = rend;
    }
    g_find.at = stop;
    if (g_find.at < g_find.end) return;
    g_find.on = false;
    ++g_findRuns;
    for (int w = 0; w < 2; ++w)
        if (g_find.found[w].S && !recOk(w)) {
            g_rec[w] = g_find.found[w];
            ++g_gen;
            util::log("fitness: %s's record at %llX (found in %.1f s)", w ? "Lucia" : "Jason", (unsigned long long)g_rec[w].S,
                      now - g_find.startedAt);
        }
    if ((!g_rec[0].S || !g_rec[1].S) && g_findRuns <= 3) util::log("fitness: %s's record not found yet", !g_rec[1].S ? "Lucia" : "Jason");
    g_nextFind = now + (recOk(0) && recOk(1) ? 1.0 : 5.0);
}

// ---- bites ----
volatile float* g_sum = nullptr;  // our number; +8 bytes: whose
uint8_t g_theirs[sizeof kEatOurs] = {}, g_ours[sizeof kEatOurs] = {};
bool g_eatIn = false, g_eatBad = false;
uint64_t fnv1a(const uint8_t* b, size_t n) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
uintptr_t scriptAt(uint32_t name) {
    uintptr_t buckets = 0, entries = 0, slots = 0, at = 0;
    uint32_t nb = 0, size = 0;
    if (!rd(g_base + 0x9DD7C58, buckets) || !rd(g_base + 0x9DD7C60, nb) || !rd(g_base + 0x9DD7C48, entries) || !rd(g_base + 0x9DD7C00, slots) ||
        !rd(g_base + 0x9DD7C08, size) || nb == 0 || nb > 1u << 20 || size != 0x38)
        return 0;
    for (uint32_t b = 0; b < nb; ++b) {
        uint32_t i = 0xFFFFFFFFu, e[3] = {};
        if (!rd(buckets + uint64_t(b) * 4, i)) return 0;
        for (int n = 0; i < 1000000 && n < 100; ++n, i = e[2]) {
            if (!rd(entries + uint64_t(i) * 12, e)) return 0;
            if (e[0] != name) continue;
            uint32_t h = 0;
            return rd(slots + uint64_t(e[1] & 0x3FFFFF) * size, at) && at && rd(at + 0x10, h) && h == name ? at : 0;
        }
    }
    return 0;
}
void eatMake(uint64_t number) {  // the number's address, stored as the script's operands are
    memcpy(g_ours, kEatOurs, sizeof kEatOurs);
    for (int i = 0; i < 8; ++i) g_ours[kEatNumber + i] = uint8_t(uint8_t(number >> (8 * i)) * 0x65) ^ uint8_t((((8 + i) & 15) << 4) | ((5 ^ i) & 15));
}
int eatPut(uintptr_t code, bool on) {  // 1: ours there now, 0: the game's, -1: another script
    uint8_t now[sizeof kEatOurs];
    if (!peek(code + kEatAt, now, sizeof now)) return -1;
    const bool ours = !memcmp(now, g_ours, sizeof now), theirs = fnv1a(now, sizeof now) == kEatTheirs;
    if (!ours && !theirs) return -1;
    if (theirs) memcpy(g_theirs, now, sizeof now);
    if (ours != on) put(code + kEatAt, on ? g_ours : g_theirs, sizeof now);
    return on ? 1 : 0;
}
void eatSet(bool on) {
    if (on && !g_sum) {
        g_sum = static_cast<volatile float*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!g_sum) return;
        eatMake(uint64_t(reinterpret_cast<uintptr_t>(g_sum)));
    }
    if (!g_sum) return;
    const uintptr_t at = scriptAt(kFitnessScript);
    uintptr_t code = 0;
    const int is = at && rd(at + 0xE8, code) && code ? eatPut(code, on) : 0;
    const bool was = g_eatIn;
    g_eatIn = is == 1;
    if (on && is < 0 && !g_eatBad) {
        g_eatBad = true;
        util::log("fitness: the fitness script isn't as known: bites past the calorie cap are counted from eating instead");
    }
    if (on && g_eatIn && !was) util::log("fitness: bites counted (the fitness script's item effects)");
}
float g_bites[2] = {};  // food from bites not yet taken, per character
}  // namespace

void tick(double now, int played) {
    if (!gameOk()) return;
    // records: checked every second, looked for when one isn't right
    if (!g_find.on && now >= g_nextFind) {
        if (recOk(0) && recOk(1)) g_nextFind = now + 1.0;
        else findStart(now);
    }
    findStep(now);
    // bites: every quarter second
    static double biteAt = 0;
    if (now < biteAt) return;
    biteAt = now + 0.25;
    eatSet(true);
    if (!g_eatIn || !g_sum) return;
    const float f = *g_sum;
    if (!std::isfinite(f) || f == 0.f) { *g_sum = 0.f; return; }
    uintptr_t object = 0;
    peek(reinterpret_cast<uintptr_t>(g_sum) + 8, &object, 8);
    *g_sum = 0.f;
    int who = played;
    uint32_t name = 0;
    if (object && rd(object + 12, name)) who = name == kJasonHash ? 0 : name == kLuciaHash ? 1 : played;
    if (who >= 0 && who < 2 && f > 0.f) g_bites[who] += std::min(f, 200.f);  // (workouts take from it as well: only food counts)
}
bool calories(int who, float* v) {
    if (g_state <= 0 || who < 0 || who > 1 || !recOk(who)) return false;
    float x = 0;
    if (!rd(g_rec[who].S + 16, x) || !std::isfinite(x) || x < -1000.f || x > 3000.f) return false;
    *v = x;
    return true;
}
uintptr_t caloriesAddr(int who) { return who >= 0 && who < 2 && recOk(who) ? g_rec[who].S + 16 : 0; }
bool bitesOn() { return g_eatIn; }
int generation() { return g_gen; }
float takeBites(int who) {
    if (who < 0 || who > 1) return 0.f;
    const float b = g_bites[who];
    g_bites[who] = 0.f;
    return b;
}
void forget() { g_bites[0] = g_bites[1] = 0.f; }
void shutdown() {
    if (g_state > 0 && g_eatIn) eatSet(false);
}
std::string status() {
    if (g_state < 0) return "Off (not game build 1.0.2.1)";
    const bool l = recOk(1), j = recOk(0);
    return util::fmt("Records: Lucia %s, Jason %s. Bites: %s", l ? "found" : "looking", j ? "found" : "looking",
                     g_eatIn ? "counted" : g_eatBad ? "not available" : "starting");
}
#else
void tick(double, int) {}
bool calories(int, float*) { return false; }
uintptr_t caloriesAddr(int) { return 0; }
bool bitesOn() { return false; }
int generation() { return 0; }
float takeBites(int) { return 0.f; }
void forget() {}
void shutdown() {}
std::string status() { return "Off (not on Windows)"; }
#endif
}  // namespace fitness
