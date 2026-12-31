// BodyKit - a standalone body shape and live weight gain kit for GTA VI (Xbox Series build 1.0.2.1) under ViceHook.
//
// The core every part of BodyKit builds on: logging, settings files, timing, the player's ped, and the in-game menu.
// The names (util::, game::, metaped::, i18n::, ui::) follow Kerosene's, so its Body Shape code (bodyshape.cpp) builds
// here with few changes. Licence: GPL-3.0-or-later (see LICENSE and CREDITS.md).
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
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "natives.h"  // ViceHook SDK: main.h, types.h, nativecaller.h

#define BODYKIT_VERSION "1.0.0"
#define BK_GAME_BUILD 1794606036u  // Xbox Series 1.0.2.1 (game_scarlett_master.exe PE timestamp)

#ifndef VK_GAMEPAD_A
#define VK_GAMEPAD_A 0xC3
#define VK_GAMEPAD_B 0xC4
#define VK_GAMEPAD_X 0xC5
#define VK_GAMEPAD_Y 0xC6
#define VK_GAMEPAD_RIGHT_SHOULDER 0xC7
#define VK_GAMEPAD_LEFT_SHOULDER 0xC8
#define VK_GAMEPAD_LEFT_TRIGGER 0xC9
#define VK_GAMEPAD_RIGHT_TRIGGER 0xCA
#define VK_GAMEPAD_DPAD_UP 0xCB
#define VK_GAMEPAD_DPAD_DOWN 0xCC
#define VK_GAMEPAD_DPAD_LEFT 0xCD
#define VK_GAMEPAD_DPAD_RIGHT 0xCE
#define VK_GAMEPAD_MENU 0xCF
#define VK_GAMEPAD_VIEW 0xD0
#endif

// ============================================================================================
//  util
// ============================================================================================
namespace util {
std::string fmt(const char* f, ...);
void log(const char* f, ...);     // ViceHook.log, prefixed "[BodyKit]"
void toast(const char* f, ...);   // corner notification
void notify(const char* f, ...);  // corner notification and one log line
double now();                     // seconds, high resolution
uint32_t joaat(const char* s);
std::wstring moduleDir();         // the folder of BodyKit.asi (the mods folder)
std::wstring dataDir();           // <mods>\BodyKit\ (made on first use)
bool fileExists(const std::wstring& p);

// key=value lines, no sections; unknown keys are kept when saving.
struct Ini {
    std::vector<std::pair<std::string, std::string>> kv;
    bool load(const std::wstring& path);
    bool save(const std::wstring& path, const char* header) const;
    std::string get(const std::string& k, const std::string& def = "") const;
    float getf(const std::string& k, float def) const;
    int geti(const std::string& k, int def) const;
    void set(const std::string& k, const std::string& v);
    void setf(const std::string& k, float v);
    void seti(const std::string& k, int v);
};
}  // namespace util

// ============================================================================================
//  game: the player
// ============================================================================================
namespace game {
Ped me();
bool exists(const Entity& e);
inline bool transformed() { return false; }  // BodyKit has no model changer
}  // namespace game

// The ped's object (CPed*) from its reference: one signature-checked, guarded game call (build 1.0.2.1 only).
// ============================================================================================
//  fitness: the game's per-character fitness records and bites (fitness.cpp, from Heavy Weight's research)
// ============================================================================================
namespace fitness {
void tick(double now, int played);       // the records looked for and checked; the bites taken from the game
bool calories(int who, float* v);        // the day's calories from the character's record (Jason 0, Lucia 1)
uintptr_t caloriesAddr(int who);         // where they are, or 0
bool bitesOn();                          // bites are counted (past the 125 cap too)
int generation();                        // changes when the records move (a load)
float takeBites(int who);                // food eaten in bites since the last call
void forget();
void shutdown();                         // the fitness script put back
std::string status();
}  // namespace fitness

// ============================================================================================
//  saves: which save slot the game loads and writes (saves.cpp, from Heavy Weight's research)
// ============================================================================================
namespace saves {
void tick(double now, bool worldChanged);  // worldChanged: the played ped or the fitness records changed
bool loading();                          // a load may be under way: no weight changes now
int loaded();                            // the slot last loaded, or -1
bool watching();
void shutdown();                         // the layer's imports put back
}  // namespace saves

namespace metaped {
uint64_t pedObject(const Ped& p);
}  // namespace metaped

// No translations yet: the English text as it is.
namespace i18n {
inline std::string tr(const std::string& s) { return s; }
inline std::string tr(const char* s) { return s ? s : ""; }
}  // namespace i18n

// ============================================================================================
//  ui: the in-game menu (drawn with ViceHook's overlay)
// ============================================================================================
namespace ui {
enum class Type : uint8_t { Action, Toggle, Int, Float, List, Link, Info };
enum class Badge : uint8_t { None, Exp };

struct Item {
    Type type = Type::Action;
    std::string label, desc;
    std::function<void()> fn;  // Action: on select. Toggle/Int/Float/List: after a change. Link: before entering.
    bool* b = nullptr;
    int* i = nullptr;
    float* f = nullptr;
    int imin = 0, imax = 0, istep = 1;
    float fmin = 0, fmax = 0, fstep = 0.1f;
    const char* fmt = nullptr;
    std::vector<std::string> opts;
    int target = -1;
    Badge badge = Badge::None;
    std::function<std::string()> value;  // right-hand text (Action / Info / Link)
    bool adjustable() const { return type == Type::Toggle || type == Type::Int || type == Type::Float || type == Type::List; }
};

struct Menu {
    std::string title;
    std::vector<Item> items;
    std::function<void(Menu&)> rebuild;  // run on entering and on ui::refresh()
    bool remember = true;                // kept for Kerosene's code; BodyKit's pages save their own values

    Menu& action(std::string label, std::string desc, std::function<void()> fn);
    Menu& toggle(std::string label, bool* v, std::string desc, std::function<void()> onChange = {});
    Menu& integer(std::string label, int* v, int mn, int mx, int step, const char* fmt, std::string desc,
                  std::function<void()> onChange = {});
    Menu& real(std::string label, float* v, float mn, float mx, float step, const char* fmt, std::string desc,
               std::function<void()> onChange = {});
    Menu& list(std::string label, int* idx, std::vector<std::string> opts, std::string desc,
               std::function<void()> onChange = {});
    Menu& link(std::string label, int target, std::string desc, std::function<void()> before = {});
    Menu& info(std::string label, std::string desc, std::function<std::string()> value = {});
    Menu& exp();                                 // the last item is experimental (EXP badge)
    Menu& val(std::function<std::string()> v);  // right-hand text for the last item
};

int create(const char* title, const char* image = nullptr);
Menu& get(int id);
void push(int id);
void pop();
void open(int id = -1);  // -1: where it was closed (or the root)
void close();
bool isOpen();
void refresh();          // re-run the current page's rebuild()
int menuCount();
int currentMenu();
void setRoot(int id);

// Settings (bodykit.ini): the menu key and pad combo, and two hotkeys.
struct Settings {
    int menuKey = VK_F1;         // F1 is free under Vodka and larp (Kerosene uses F4 there); F-keys only
    int mealKey = 0;             // Live Gain > Ate a Meal (0: none)
    int liveGainKey = 0;         // open the menu on Live Gain (0: none)
    int keyMod = 0;              // 0.2.3: Ctrl, Shift or Alt to hold with BodyKit's keys (0: none), for when F1 is taken
    float x = 0.70f, y = 0.08f, width = 0.26f;  // the panel, as a share of the window
};
extern Settings settings;
void loadSettings();
void saveSettings();
std::string keyName(int vk);
std::string keyLabel(int vk);   // with the modifier, as pressed: "Ctrl+F1"
std::string modName(int vk);
int keyFromName(const std::string& name);

void onKeyboard(DWORD key, WORD repeats, BYTE scan, BOOL ext, BOOL alt, BOOL wasDown, BOOL isUp);
void tick(double now);  // script fiber, every frame: hotkeys, navigation, drawing

// Hooks for the rest of BodyKit: Live Gain's page id (for its hotkey) and its meal action.
extern int liveGainPage;
extern std::function<void()> mealAction;
// The stats overlay: the menu key cycles stats overlay -> full menu -> hidden. Rows come from here.
extern std::function<void(std::vector<std::pair<std::string, std::string>>&)> hudLines;
bool hudShown();
}  // namespace ui

// ============================================================================================
//  Body Shape and Live Gain (bodyshape.cpp)
// ============================================================================================
namespace bodyshape {
int buildMenu();                    // the Body Shape page (and its Live Gain page)
bool supported(std::string* why = nullptr);
void tick(double now);              // every frame: holds what is set
void off();                         // the character's own body back, settings saved
void shutdown(bool processExit);    // DllMain detach: pose callbacks off (no game calls)
void simSet(bool on, int who);
int liveGainMenu();                 // Live Gain's page id
void ateMeal();                     // Live Gain > Ate a Meal
int shapesMenu();                   // Saved Shapes' page id
void slotKeep(int slot);            // the weights go with this save slot (it was just written)
void slotLoad(int slot);            // this save slot was loaded: its weights back
void landing(ui::Menu& m);          // the landing page's summary and quick actions
void hud(std::vector<std::pair<std::string, std::string>>& out);  // the stats overlay's rows
bool needsSetup();                  // the first-run questions aren't answered yet
}  // namespace bodyshape
