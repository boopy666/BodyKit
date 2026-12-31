// BodyKit - core: logging, settings files, timing, the player's ped. GPL-3.0-or-later.
//
// metaped::pedObject follows Kerosene's metaped.cpp (MIT, ACDevkit and the Kerosene contributors): the game's own
// reference-to-object resolver at RVA 0x0526E340 (build 1.0.2.1), its first bytes checked before the first call, every
// call guarded; a fault switches it off for the session.
#include "bk.h"

#include <chrono>

extern HMODULE g_bkModule;  // main.cpp

namespace util {
namespace {
std::string vfmt(const char* f, va_list ap) {
    char buf[2048];
    vsnprintf(buf, sizeof buf, f, ap);
    return buf;
}
std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}
}  // namespace

std::string fmt(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    std::string s = vfmt(f, ap);
    va_end(ap);
    return s;
}
void log(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    const std::string s = "[BodyKit] " + vfmt(f, ap);
    va_end(ap);
    logLine(s.c_str());
}
void toast(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    const std::string s = vfmt(f, ap);
    va_end(ap);
    showNotification(s.c_str());
}
void notify(const char* f, ...) {
    va_list ap;
    va_start(ap, f);
    const std::string s = vfmt(f, ap);
    va_end(ap);
    showNotification(s.c_str());
    logLine(("[BodyKit] " + s).c_str());
}
double now() {
    using clock = std::chrono::steady_clock;
    static const clock::time_point t0 = clock::now();
    return std::chrono::duration<double>(clock::now() - t0).count();
}
uint32_t joaat(const char* s) {
    uint32_t h = 0;
    for (; s && *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        h += uint8_t(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}
std::wstring moduleDir() {
    wchar_t p[MAX_PATH] = {};
    GetModuleFileNameW(g_bkModule, p, MAX_PATH);
    std::wstring s = p;
    const size_t k = s.find_last_of(L"\\/");
    return k == std::wstring::npos ? L".\\" : s.substr(0, k + 1);
}
std::wstring dataDir() {
    static std::wstring d;
    if (d.empty()) {
        d = moduleDir() + L"BodyKit\\";
        CreateDirectoryW(d.c_str(), nullptr);
    }
    return d;
}
bool fileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool Ini::load(const std::wstring& path) {
    kv.clear();
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        const std::string line = trim(text.substr(pos, e - pos));
        pos = e + 1;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t q = line.find('=');
        if (q == std::string::npos) continue;
        set(trim(line.substr(0, q)), trim(line.substr(q + 1)));
    }
    return true;
}
bool Ini::save(const std::wstring& path, const char* header) const {
    std::string text = header ? header : "";
    for (const auto& p : kv) text += p.first + "=" + p.second + "\r\n";
    const std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!ok) return false;
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
std::string Ini::get(const std::string& k, const std::string& def) const {
    for (const auto& p : kv)
        if (p.first == k) return p.second;
    return def;
}
float Ini::getf(const std::string& k, float def) const {
    const std::string v = get(k, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const float f = strtof(v.c_str(), &end);
    return end != v.c_str() && std::isfinite(f) ? f : def;
}
int Ini::geti(const std::string& k, int def) const {
    const std::string v = get(k, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const long i = strtol(v.c_str(), &end, 0);
    return end != v.c_str() ? int(i) : def;
}
void Ini::set(const std::string& k, const std::string& v) {
    for (auto& p : kv)
        if (p.first == k) { p.second = v; return; }
    kv.emplace_back(k, v);
}
void Ini::setf(const std::string& k, float v) {
    char b[32];
    snprintf(b, sizeof b, "%g", double(v));
    set(k, b);
}
void Ini::seti(const std::string& k, int v) { set(k, std::to_string(v)); }
}  // namespace util

namespace game {
Ped me() { return PLAYER::PLAYER_PED_ID(); }
bool exists(const Entity& e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }
}  // namespace game

namespace metaped {
#if defined(_WIN32) && defined(_MSC_VER)
namespace {
constexpr uint64_t kResolveRva = 0x0526E340;
const uint8_t kResolveSig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
using ResolveFn = uint64_t(__fastcall*)(const void*);
uint64_t g_base = 0;
int g_state = 0;  // 0 not checked, 1 usable, -1 not
bool g_faulted = false;

bool readable(uint64_t p, size_t n) {
    if (p < 0x10000 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi;
    for (uint64_t q = p & ~0xFFFull; q < p + n; q += 0x1000)
        if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE))
            return false;
    return true;
}
bool check() {
    if (g_faulted) return false;
    if (g_state) return g_state > 0;
    g_state = -1;
    g_base = reinterpret_cast<uint64_t>(getGameBase());
    uint32_t pe = 0, stamp = 0;
    if (!g_base || !readable(g_base, 0x400)) return false;
    memcpy(&pe, reinterpret_cast<const void*>(g_base + 0x3C), 4);
    if (pe < 0x40 || pe > 0x1000 || !readable(g_base + pe, 0x60)) return false;
    memcpy(&stamp, reinterpret_cast<const void*>(g_base + pe + 8), 4);
    if (stamp != BK_GAME_BUILD) {  // 0.2.3: no image size check (native launchers map the game at another size)
        util::log("metaped: game build stamp %08X, not 1.0.2.1: switched off", stamp);
        return false;
    }
    if (!readable(g_base + kResolveRva, sizeof kResolveSig) ||
        memcmp(reinterpret_cast<const void*>(g_base + kResolveRva), kResolveSig, sizeof kResolveSig) != 0) {
        util::log("metaped: the ped resolver isn't where 1.0.2.1 has it: switched off");
        return false;
    }
    g_state = 1;
    return true;
}
uint64_t guardedResolve(uint64_t a, uint64_t b) {
    alignas(16) uint64_t ref[2] = {a, b};
    __try {
        return reinterpret_cast<ResolveFn>(g_base + kResolveRva)(ref);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return 0;
    }
}
}  // namespace

uint64_t pedObject(const Ped& p) {
    if (!check() || !game::exists(p)) return 0;
    const uint64_t r = guardedResolve(p.a, p.b);
    if (g_faulted) util::log("metaped: the ped resolver faulted: switched off until restart");
    return r;
}
#else
uint64_t pedObject(const Ped&) { return 0; }
#endif
}  // namespace metaped
