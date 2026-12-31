// BodyKit - entry point: the script loop, the menu's top page, Settings and About. GPL-3.0-or-later.
//
// BodyKit.asi goes in the mods folder beside ViceHook.dll. It runs one script (a fiber on the game's script thread):
// every frame Body Shape and Live Gain hold what is set, then the menu reads its keys and draws.
#include "bk.h"

#if defined(_WIN32) && defined(_MSC_VER)
#include <psapi.h>
#endif

HMODULE g_bkModule = nullptr;

namespace {
bool g_keroseneSeen = false;
bool g_keroseneWarned = false;

// Kerosene's Body Shape writes the same body controls: two plugins setting them fight over every frame.
bool keroseneLoaded() { return GetModuleHandleW(L"Kerosene.asi") != nullptr; }
// 1.0.0: other body mods that shape the same controls (Heavy Weight, Vice Physique): named once, in the log and a notice
std::string g_conflict;
std::string bodyModLoaded() {
#if !(defined(_WIN32) && defined(_MSC_VER))
    return {};
#else
    HMODULE mods[1024];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return {};
    for (size_t i = 0; i < std::min<size_t>(need / sizeof(HMODULE), 1024); ++i) {
        wchar_t p[MAX_PATH] = {};
        if (!GetModuleFileNameW(mods[i], p, MAX_PATH)) continue;
        CharLowerW(p);
        const wchar_t* leaf = wcsrchr(p, L'\\');
        leaf = leaf ? leaf + 1 : p;
        if (wcsstr(leaf, L"heavyweight") || wcsstr(leaf, L"heavy_weight") || wcsstr(leaf, L"heavy-weight")) return "Heavy Weight";
        if (wcsstr(leaf, L"physique")) return "Vice Physique";
    }
    return {};
#endif
}

// Settings page: keys as lists, the panel's place as numbers.
const char* const kKeyOpts[] = {"None", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
                                "Home", "End", "Page Up", "Page Down", "Delete", "Num *", "Num /", "Num -", "Num +", "Pause",
                                "Scroll Lock"};
int g_modIdx = 0;
const std::vector<std::string> kModOpts = {"None", "Ctrl", "Shift", "Alt"};
const int kModVk[] = {0, VK_CONTROL, VK_SHIFT, VK_MENU};
constexpr int kKeyOptCount = int(sizeof kKeyOpts / sizeof kKeyOpts[0]);
int g_menuKeyIdx = 1, g_mealKeyIdx = 0, g_lgKeyIdx = 0;
int idxOf(int vk) {
    const std::string n = ui::keyName(vk);
    for (int i = 0; i < kKeyOptCount; ++i)
        if (n == kKeyOpts[i]) return i;
    return 0;
}
std::vector<std::string> keyOpts(bool withNone) {
    std::vector<std::string> v;
    for (int i = withNone ? 0 : 1; i < kKeyOptCount; ++i) v.push_back(kKeyOpts[i]);
    return v;
}

void settingsPage(ui::Menu& m) {
    g_menuKeyIdx = idxOf(ui::settings.menuKey) - 1;  // its list has no "None"
    if (g_menuKeyIdx < 0) g_menuKeyIdx = 0;
    g_mealKeyIdx = idxOf(ui::settings.mealKey);
    g_lgKeyIdx = idxOf(ui::settings.liveGainKey);
    m.list("Menu Key", &g_menuKeyIdx, keyOpts(false), "Overlay, then menu, then hidden. On a pad: hold RB and press d-pad down. Vodka and larp use F5-F10, Kerosene F4. "
           "If another mod uses this key too, pick another or set Hold With Keys below. Also in BodyKit\\bodykit.ini (menu_key).", [] {
               ui::settings.menuKey = ui::keyFromName(kKeyOpts[g_menuKeyIdx + 1]);
               ui::saveSettings();
           });
    g_modIdx = 0;
    for (int i = 0; i < 4; ++i) if (kModVk[i] == ui::settings.keyMod) g_modIdx = i;
    m.list("Hold With Keys", &g_modIdx, kModOpts, "A key to hold with BodyKit's keys, for when another mod uses the same one: "
           "Ctrl with F1 opens BodyKit on Ctrl+F1 only. Also in BodyKit\\bodykit.ini (key_modifier).", [] {
               ui::settings.keyMod = kModVk[g_modIdx];
               ui::saveSettings();
           });
    m.list("Ate a Meal Key", &g_mealKeyIdx, keyOpts(true), "Live Gain's Ate a Meal on a key, menu open or not.", [] {
        ui::settings.mealKey = ui::keyFromName(kKeyOpts[g_mealKeyIdx]);
        ui::saveSettings();
    });
    m.list("Live Gain Page Key", &g_lgKeyIdx, keyOpts(true), "Opens the menu straight on Live Gain (again: closes it).", [] {
        ui::settings.liveGainKey = ui::keyFromName(kKeyOpts[g_lgKeyIdx]);
        ui::saveSettings();
    });
    m.real("Panel Left", &ui::settings.x, 0.f, 0.9f, 0.01f, "%.2f", "Where the menu sits, as a share of the window width.",
           [] { ui::saveSettings(); });
    m.real("Panel Top", &ui::settings.y, 0.f, 0.8f, 0.01f, "%.2f", "As a share of the window height.", [] { ui::saveSettings(); });
    m.real("Panel Width", &ui::settings.width, 0.15f, 0.6f, 0.01f, "%.2f", "As a share of the window width.", [] { ui::saveSettings(); });
}

void aboutPage(ui::Menu& m) {
    m.info("Version", "BodyKit for GTA VI, Xbox Series build 1.0.2.1, under ViceHook.", [] { return std::string(BODYKIT_VERSION); });
    m.info("Game", "Body Shape needs game build 1.0.2.1 (the pose features check every routine they change first).", [] {
        std::string why;
        return bodyshape::supported(&why) ? std::string("1.0.2.1, supported") : why;
    });
    m.info("Kerosene", "Kerosene's own Body Shape writes the same body controls: keep its sliders at the character's own "
                       "(Wardrobe > Body Shape > Reset Everything) while BodyKit is in charge. The rest of Kerosene is fine.",
           [] { return std::string(keroseneLoaded() ? "Loaded: reset its Body Shape" : "Not loaded"); });
    m.info("Licence", "GPL-3.0-or-later. See LICENSE and CREDITS.md beside BodyKit.asi.", [] { return std::string("GPL-3.0"); });
    m.info("Credits", "Body Shape: Kerosene (ACDevkit and contributors, MIT), from the Modmee Character Editor by Modmee, built on "
                      "the research of KLVS and Z-ROX; body control names from SixNG by holdmysocks (OpenVI by TheoBIET). "
                      "Bites, fitness records, save slots, the pause menu's weight, every copy and Arms Clear Hips: after "
                      "Heavy Weight by sweetbellly (GPL-3.0-or-later). ViceHook by Ethan Aldrich (MIT).");
    m.info("Other Body Mods", "Heavy Weight and Vice Physique shape the same body controls: use one of them or BodyKit, not both.",
           [] { return g_conflict.empty() ? std::string("None found") : g_conflict + " is loaded"; });
}

void buildMenus() {
    const int body = bodyshape::buildMenu();
    const int lg = bodyshape::liveGainMenu();
    const int shapes = bodyshape::shapesMenu();
    const int settings = ui::create("Settings");
    ui::get(settings).rebuild = [](ui::Menu& m) { settingsPage(m); };
    const int about = ui::create("About");
    ui::get(about).rebuild = [](ui::Menu& m) { aboutPage(m); };
    const int root = ui::create("BodyKit");
    ui::get(root).rebuild = [body, lg, shapes, settings, about](ui::Menu& m) {
        if (keroseneLoaded())
            m.info("Kerosene is loaded", "Keep Kerosene's Body Shape at the character's own (Wardrobe > Body Shape > Reset Everything): "
                                         "both write the same body controls.", [] { return std::string("see About"); });
        bodyshape::landing(m);
        m.link("Live Gain", lg, "Growth, daily loss, gain order, fullness, meal detection and the full-weight shape.");
        m.link("Body Shape", body, "Body, size, face, clothes fit and bounce sliders.");
        m.link("Saved Shapes", shapes, "10 slots per character: save the sliders, load them back, or use one as the full weight.");
        m.link("Settings", settings, "Keys and where the menu sits.");
        m.link("About", about, "Version, game build, Kerosene, licence and credits.");
    };
    ui::setRoot(root);
    ui::liveGainPage = lg;
    ui::mealAction = [] { bodyshape::ateMeal(); };
    ui::hudLines = [](std::vector<std::pair<std::string, std::string>>& out) { bodyshape::hud(out); };
}

void scriptMain() {
    ui::loadSettings();
    buildMenus();
    util::log("BodyKit %s ready: %s opens the menu (pad: RB + d-pad down)", BODYKIT_VERSION, ui::keyName(ui::settings.menuKey).c_str());
    if (bodyshape::needsSetup())
        util::toast("BodyKit %s: press %s twice to set it up", BODYKIT_VERSION, ui::keyLabel(ui::settings.menuKey).c_str());
    else
        util::toast("BodyKit %s: %s shows the stats", BODYKIT_VERSION, ui::keyLabel(ui::settings.menuKey).c_str());
    for (;;) {
        const double now = util::now();
        if (!g_keroseneSeen && keroseneLoaded()) {
            g_keroseneSeen = true;
            util::log("Kerosene is loaded too: keep its Body Shape at the character's own while BodyKit is in charge");
        }
        static bool conflictChecked = false;
        if (!conflictChecked && now > 15.0) {
            conflictChecked = true;
            g_conflict = bodyModLoaded();
            if (!g_conflict.empty()) {
                util::log("%s is loaded too: it shapes the same body controls as BodyKit, so each undoes the other. Use one of them.", g_conflict.c_str());
                util::toast("BodyKit: %s is installed too. Both shape the same body: remove one of them.", g_conflict.c_str());
            }
        }
        if (g_keroseneSeen && !g_keroseneWarned && now > 20.0) {
            g_keroseneWarned = true;
            util::toast("BodyKit: Kerosene is loaded too. Keep its Body Shape reset (both write the same body controls).");
        }
        bodyshape::tick(now);
        ui::tick(now);
        WAIT(0);
    }
}

void onKey(DWORD key, WORD repeats, BYTE scan, BOOL ext, BOOL alt, BOOL wasDown, BOOL isUp) {
    ui::onKeyboard(key, repeats, scan, ext, alt, wasDown, isUp);
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_bkModule = module;
        DisableThreadLibraryCalls(module);
        scriptRegister(module, scriptMain);
        keyboardHandlerRegister(onKey);
        break;
    case DLL_PROCESS_DETACH:
        keyboardHandlerUnregister(onKey);
        scriptUnregister(module);
        bodyshape::shutdown(reserved != nullptr);
        fitness::shutdown();
        saves::shutdown();  // our pose callbacks off, once no game thread is inside them (no natives)
        break;
    }
    return TRUE;
}
