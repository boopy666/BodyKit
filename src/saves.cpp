// BodyKit - which save slot the game loads and writes (1.0.0). GPL-3.0-or-later.
//
// Ported from Heavy Weight (sweetbellly, GPL-3.0-or-later, github.com/sweetbellly/heavy-weight-kerosene): under larp and
// Vodka a save slot is a folder ...\saves\...\SARC000N~<hash>\v<version>\ with blob "0" (the save) and "1" (its header,
// read for the load menu). Reading blob 0 is a load; creating a file in the folder is a save. The layer opens them with
// kernel32's CreateFileW, so its import of it is pointed here: vodka*.exe / larp*.exe (when the game isn't the program),
// larp_runtime.dll, or else each of the layer's own DLLs.
//
// The load menu may read several slots at once; a load reads one. So one slot read alone becomes a candidate, applied
// when the world comes back (the played ped or the fitness records change). A slot written while no load is pending
// keeps the weights of that moment.
#include "bk.h"

#include <cwchar>
#include <set>
#include <vector>

#if defined(_WIN32) && defined(_MSC_VER)
#include <psapi.h>
#endif

namespace saves {
#if defined(_WIN32) && defined(_MSC_VER)
namespace {
constexpr uint32_t kBuild = 1794606036u;
using CreateFileWFn = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
CreateFileWFn g_real = nullptr;
std::vector<void**> g_patched;
volatile LONG g_inHook = 0;
CRITICAL_SECTION g_lock;
bool g_lockInit = false;
struct Event { bool load; int slot; ULONGLONG t; };
Event g_events[64];
volatile LONG g_eventN = 0;  // under g_lock
const char* g_watch = "";

int slotOf(const wchar_t* path) {
    const wchar_t* s = wcsstr(path, L"\\saves\\");
    if (!s) s = wcsstr(path, L"/saves/");
    if (!s) return -1;
    const wchar_t* c = wcsstr(s, L"SARC");
    if (!c) return -1;
    int n = 0;
    for (int i = 4; i < 8; ++i) {
        if (c[i] < L'0' || c[i] > L'9') return -1;
        n = n * 10 + (c[i] - L'0');
    }
    return n;
}
void note(const wchar_t* path, DWORD access, DWORD disp) {
    const int slot = slotOf(path);
    if (slot < 0) return;
    const wchar_t* leaf = wcsrchr(path, L'\\');
    const wchar_t* leaf2 = wcsrchr(path, L'/');
    if (leaf2 > leaf) leaf = leaf2;
    leaf = leaf ? leaf + 1 : path;
    const bool writing = (access & GENERIC_WRITE) || disp == CREATE_ALWAYS || disp == CREATE_NEW;
    const bool reading = (access & (GENERIC_READ | GENERIC_ALL | FILE_READ_DATA)) != 0;
    const bool load = !writing && reading && wcscmp(leaf, L"0") == 0;
    if (!writing && !load) return;
    EnterCriticalSection(&g_lock);
    if (g_eventN < 64) g_events[g_eventN++] = {load, slot, GetTickCount64()};
    LeaveCriticalSection(&g_lock);
}
HANDLE WINAPI hookCreateFileW(LPCWSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags, HANDLE tmpl) {
    InterlockedIncrement(&g_inHook);
    HANDLE h = g_real(name, access, share, sa, disp, flags, tmpl);
    if (name && h != INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        note(name, access, disp);
        SetLastError(err);
    }
    InterlockedDecrement(&g_inHook);
    return h;
}
bool isGameModule(HMODULE m) {
    __try {
        auto* b = reinterpret_cast<uint8_t*>(m);
        return reinterpret_cast<IMAGE_NT_HEADERS64*>(b + reinterpret_cast<IMAGE_DOS_HEADER*>(b)->e_lfanew)->FileHeader.TimeDateStamp == kBuild;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void patchImports(HMODULE m) {
    void* k32 = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateFileW"));
    HMODULE kbm = GetModuleHandleW(L"kernelbase.dll");
    void* kb = kbm ? reinterpret_cast<void*>(GetProcAddress(kbm, "CreateFileW")) : nullptr;
    if (!m || !k32) return;
    __try {
        auto* b = reinterpret_cast<uint8_t*>(m);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(b + reinterpret_cast<IMAGE_DOS_HEADER*>(b)->e_lfanew);
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return;
        for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(b + dir.VirtualAddress); d->Name; ++d)
            for (auto* t = reinterpret_cast<void**>(b + d->FirstThunk); *t; ++t) {
                if (*t != k32 && (!kb || *t != kb)) continue;
                if (!g_real) g_real = reinterpret_cast<CreateFileWFn>(*t);
                DWORD old = 0;
                if (!VirtualProtect(t, sizeof(void*), PAGE_READWRITE, &old)) continue;
                *t = reinterpret_cast<void*>(&hookCreateFileW);
                VirtualProtect(t, sizeof(void*), old, &old);
                g_patched.push_back(t);
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
std::wstring folderOf(HMODULE m) {
    wchar_t p[1024] = {};
    const DWORD n = GetModuleFileNameW(m, p, 1024);
    if (!n || n >= 1024) return {};
    CharLowerW(p);
    const wchar_t* e = wcsrchr(p, L'\\');
    return e ? std::wstring(p, size_t(e - p) + 1) : std::wstring();
}
void patchUnknownLayer() {
    HMODULE self = nullptr, mods[1024];
    DWORD need = 0;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&patchUnknownLayer), &self);
    const std::wstring ours = folderOf(self);
    wchar_t win[MAX_PATH] = {};
    if (ours.empty() || !GetWindowsDirectoryW(win, MAX_PATH) || !K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    CharLowerW(win);
    const std::wstring windows = std::wstring(win) + L"\\";
    for (size_t i = 0; i < std::min<size_t>(need / sizeof(HMODULE), 1024); ++i) {
        const std::wstring f = folderOf(mods[i]);
        if (mods[i] == self || f.empty() || f.compare(0, ours.size(), ours) == 0 || f.compare(0, windows.size(), windows) == 0) continue;
        if (GetModuleHandleW(L"ViceHook.dll") == mods[i] || isGameModule(mods[i])) continue;
        patchImports(mods[i]);
    }
}
bool layerProgram() {
    wchar_t p[1024] = {};
    GetModuleFileNameW(nullptr, p, 1023);
    const wchar_t* e = wcsrchr(p, L'\\');
    e = e ? e + 1 : p;
    return _wcsnicmp(e, L"vodka", 5) == 0 || _wcsnicmp(e, L"larp", 4) == 0;
}
bool hook() {
    if (!g_patched.empty()) return true;
    if (!g_lockInit) InitializeCriticalSection(&g_lock), g_lockInit = true;
    const HMODULE runtime = GetModuleHandleW(L"larp_runtime.dll"), exe = GetModuleHandleW(nullptr);
    if (runtime) patchImports(runtime), g_watch = "larp_runtime.dll";
    else if (layerProgram() && !isGameModule(exe)) patchImports(exe), g_watch = "the layer's program";
    if (g_patched.empty()) patchUnknownLayer(), g_watch = "the layer's own modules";
    return !g_patched.empty();
}

int g_state = 0;  // 0 not tried, 1 watching, -1 not
double g_now = 0;
int g_candidate = -1;
double g_candidateAt = 0;
int g_loaded = -1;
std::set<int> g_burst;   // slots read in the last few seconds
ULONGLONG g_burstT = 0;
}  // namespace

void tick(double now, bool worldChanged) {
    g_now = now;
    if (!g_state) {
        g_state = hook() ? 1 : -1;
        util::log(g_state > 0 ? "saves: watching save slots (%s)" : "saves: the layer's save files can't be watched: weights are kept for all saves at once", g_watch);
    }
    if (g_state < 0) return;
    Event ev[64];
    LONG n = 0;
    EnterCriticalSection(&g_lock);
    n = g_eventN;
    memcpy(ev, g_events, sizeof(Event) * size_t(n));
    g_eventN = 0;
    LeaveCriticalSection(&g_lock);
    const ULONGLONG t = GetTickCount64();
    if (!g_burst.empty() && t - g_burstT > 3000) {  // a burst of reads over: one slot alone is a load to be
        if (g_burst.size() == 1) {
            g_candidate = *g_burst.begin();
            g_candidateAt = now;
            util::log("saves: slot %d read alone: a load if the world comes back", g_candidate);
        }
        g_burst.clear();
    }
    for (LONG i = 0; i < n; ++i) {
        const Event& e = ev[i];
        if (e.load) {
            g_burst.insert(e.slot);
            g_burstT = e.t;
        } else if (g_candidate < 0 && g_burst.empty()) {
            static int lastSaved = -1;
            static double lastAt = -100;
            if (e.slot != lastSaved || now - lastAt > 5.0) {
                bodyshape::slotKeep(e.slot);
                util::log("saves: slot %d written: weights kept with it", e.slot);
            }
            lastSaved = e.slot, lastAt = now;
        }
    }
    if (g_candidate >= 0) {
        if (worldChanged) {
            g_loaded = g_candidate;
            g_candidate = -1;
            bodyshape::slotLoad(g_loaded);
        } else if (now - g_candidateAt > 120.0) {
            util::log("saves: slot %d was only looked at", g_candidate);
            g_candidate = -1;
        }
    }
}
// (a candidate older than 30 s was most likely only looked at in the load menu: weights move again, it still applies if loaded)
bool loading() { return (g_candidate >= 0 && g_now - g_candidateAt < 30.0) || !g_burst.empty(); }
int loaded() { return g_loaded; }
bool watching() { return g_state > 0; }
void* readPtr(void** t) {  // (a DLL of an unknown layer may be gone since)
    __try {
        return *t;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
void shutdown() {
    for (size_t i = 0; i < g_patched.size(); ++i) {
        void** t = g_patched[i];
        DWORD old = 0;
        if (readPtr(t) == reinterpret_cast<void*>(&hookCreateFileW) && VirtualProtect(t, sizeof(void*), PAGE_READWRITE, &old)) {
            *t = reinterpret_cast<void*>(g_real);
            VirtualProtect(t, sizeof(void*), old, &old);
        }
    }
    g_patched.clear();
    for (int i = 0; i < 2000 && g_inHook > 0; ++i) Sleep(1);
    if (g_inHook > 0) {  // a thread still inside: this copy stays in memory
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&hookCreateFileW), &m);
    }
}
#else
void tick(double, bool) {}
bool loading() { return false; }
int loaded() { return -1; }
bool watching() { return false; }
void shutdown() {}
#endif
}  // namespace saves
