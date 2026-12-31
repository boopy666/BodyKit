// BodyKit - the in-game menu, drawn with ViceHook's overlay (drawRect / drawText). GPL-3.0-or-later.
//
// Keys: the menu key (F1 unless changed in BodyKit\bodykit.ini or Settings) cycles: stats overlay, full menu, hidden; on a pad, hold RB and
// press d-pad down. Up / Down move, Left / Right change a value (held: faster), Enter or A selects, Backspace or B goes
// back. The numpad works too (8 2 4 6, 5 select, 0 back). While it's open the game gets no keyboard keys and no d-pad,
// A or B (ViceHook's blockGameInput, every frame).
#include "bk.h"

namespace ui {
Settings settings;
int liveGainPage = -1;
std::function<void()> mealAction;
std::function<void(std::vector<std::pair<std::string, std::string>>&)> hudLines;

namespace {
std::vector<Menu> g_menus;
std::vector<int> g_stack;          // pages entered, the current one last
std::map<int, int> g_cursor;       // selected row per page
std::map<int, int> g_scroll;       // first row shown per page
int g_root = -1;
bool g_open = false;
bool g_hud = false;                // the stats overlay (unfocused: the game keeps its input)

// ---- input ----------------------------------------------------------------------------------
bool g_down[256] = {};
bool g_pressed[256] = {};          // went down since the last tick
double g_downAt[256] = {};
double g_repeatAt[256] = {};

bool down(int vk) { return vk > 0 && vk < 256 && g_down[vk]; }
bool pressed(int vk) { return vk > 0 && vk < 256 && g_pressed[vk]; }

// A navigation key: true on the press, then repeating while held (after 0.35 s, every 0.06 s).
bool navHit(int vk, double now) {
    if (vk <= 0 || vk >= 256) return false;
    if (g_pressed[vk]) {
        g_repeatAt[vk] = now + 0.35;
        return true;
    }
    if (g_down[vk] && now >= g_repeatAt[vk]) {
        g_repeatAt[vk] = now + 0.06;
        return true;
    }
    return false;
}
bool anyHit(std::initializer_list<int> vks, double now) {
    bool hit = false;
    for (int vk : vks) hit = navHit(vk, now) || hit;
    return hit;
}
double heldFor(std::initializer_list<int> vks, double now) {
    double t = 0;
    for (int vk : vks)
        if (down(vk)) t = std::max(t, now - g_downAt[vk]);
    return t;
}

// ---- window shape, for text widths ------------------------------------------------------------
float g_aspect = 16.f / 9.f;
double g_aspectAt = -10;
BOOL CALLBACK findWin(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    RECT r;
    if (!GetClientRect(h, &r)) return TRUE;
    auto* best = reinterpret_cast<std::pair<long, float>*>(lp);
    const long area = (r.right - r.left) * (r.bottom - r.top);
    if (area > best->first && r.bottom > r.top) *best = {area, float(r.right - r.left) / float(r.bottom - r.top)};
    return TRUE;
}
float aspect(double now) {
    if (now - g_aspectAt > 2.0) {
        g_aspectAt = now;
        std::pair<long, float> best{0, 0.f};
        EnumWindows(findWin, reinterpret_cast<LPARAM>(&best));
        if (best.first > 0 && best.second > 0.5f && best.second < 5.f) g_aspect = best.second;
    }
    return g_aspect;
}

// ---- look ---------------------------------------------------------------------------------------
constexpr uint32_t kBg = 0x0E0E16E6, kHeader = 0xD63C78FF, kSub = 0x1C1C28F0, kSel = 0xFFFFFF1F, kSelBar = 0xD63C78FF;
constexpr uint32_t kText = 0xEDEDF2FF, kDim = 0x9A9AACFF, kOn = 0x5BD68AFF, kOff = 0xC8687AFF, kExp = 0xE8B04BFF;
constexpr float kRowH = 0.030f, kTextH = 0.0205f, kPadX = 0.010f;
constexpr int kRowsShown = 16;

std::string valueText(const Item& it) {
    char b[96];
    switch (it.type) {
    case Type::Toggle: return it.b && *it.b ? "On" : "Off";
    case Type::Int: snprintf(b, sizeof b, it.fmt ? it.fmt : "%d", it.i ? *it.i : 0); return b;
    case Type::Float: snprintf(b, sizeof b, it.fmt ? it.fmt : "%.2f", double(it.f ? *it.f : 0.f)); return b;
    case Type::List:
        if (it.i && *it.i >= 0 && *it.i < int(it.opts.size())) return "< " + it.opts[size_t(*it.i)] + " >";
        return "";
    case Type::Link: return it.value ? it.value() + "  >" : ">";
    default: return it.value ? it.value() : "";
    }
}
// Lines of at most `chars` characters, broken at spaces.
std::vector<std::string> wrap(const std::string& s, size_t chars) {
    std::vector<std::string> out;
    std::string line, word;
    auto flushWord = [&] {
        if (word.empty()) return;
        if (!line.empty() && line.size() + 1 + word.size() > chars) {
            out.push_back(line);
            line.clear();
        }
        line += (line.empty() ? "" : " ") + word;
        word.clear();
    };
    for (char c : s) {
        if (c == ' ' || c == '\n') {
            flushWord();
            if (c == '\n' && !line.empty()) { out.push_back(line); line.clear(); }
        } else {
            word += c;
        }
    }
    flushWord();
    if (!line.empty()) out.push_back(line);
    return out;
}

void enter(int id) {
    if (id < 0 || id >= int(g_menus.size())) return;
    g_stack.push_back(id);
    Menu& m = g_menus[size_t(id)];
    if (m.rebuild) {
        m.items.clear();
        m.rebuild(m);
    }
    int& c = g_cursor[id];
    if (c >= int(m.items.size())) c = std::max(0, int(m.items.size()) - 1);
}

void adjust(Item& it, int dir, double held) {
    const float mult = held > 2.0 ? 10.f : held > 0.8 ? 4.f : 1.f;
    switch (it.type) {
    case Type::Toggle:
        if (it.b) *it.b = !*it.b;
        break;
    case Type::Int:
        if (it.i) *it.i = std::min(it.imax, std::max(it.imin, *it.i + dir * it.istep * int(mult)));
        break;
    case Type::Float:
        if (it.f) {
            float v = *it.f + float(dir) * it.fstep * mult;
            v = std::round(v / it.fstep) * it.fstep;  // stay on the step grid
            *it.f = std::min(it.fmax, std::max(it.fmin, v));
        }
        break;
    case Type::List:
        if (it.i && !it.opts.empty()) {
            const int n = int(it.opts.size());
            *it.i = ((*it.i + dir) % n + n) % n;
        }
        break;
    default: return;
    }
    if (it.fn) it.fn();
}

void draw(double now) {
    if (g_stack.empty()) return;
    const int id = g_stack.back();
    Menu& m = g_menus[size_t(id)];
    const float a = aspect(now);
    const float x = settings.x, w = settings.width;
    float y = settings.y;
    // title
    drawRect(x, y, w, 0.046f, kHeader);
    drawText("BodyKit", x + kPadX * 0.9f, y + 0.006f, 0.030f, 0xFFFFFFFF, 0);
    drawText(BODYKIT_VERSION, x + w - kPadX * 0.9f, y + 0.014f, 0.016f, 0xFFFFFFC0, 2);
    y += 0.046f;
    // page name and position
    int& cur = g_cursor[id];
    const int n = int(m.items.size());
    if (cur >= n) cur = std::max(0, n - 1);
    drawRect(x, y, w, kRowH, kSub);
    drawText(m.title.c_str(), x + kPadX, y + (kRowH - kTextH) * 0.5f, kTextH, kText, 0);
    if (n > 0) drawText(util::fmt("%d / %d", cur + 1, n).c_str(), x + w - kPadX, y + (kRowH - kTextH) * 0.5f, kTextH * 0.9f, kDim, 2);
    y += kRowH;
    // rows
    int& top = g_scroll[id];
    if (cur < top) top = cur;
    if (cur >= top + kRowsShown) top = cur - kRowsShown + 1;
    top = std::max(0, std::min(top, std::max(0, n - kRowsShown)));
    const int shown = std::min(kRowsShown, n);
    drawRect(x, y, w, kRowH * float(std::max(shown, 1)), kBg);
    if (n == 0) drawText("(nothing here)", x + kPadX, y + (kRowH - kTextH) * 0.5f, kTextH, kDim, 0);
    const float charW = kTextH * 0.50f / a;  // average character width as a share of the window width
    for (int r = 0; r < shown; ++r) {
        const int i = top + r;
        Item& it = m.items[size_t(i)];
        const float ry = y + kRowH * float(r);
        if (i == cur) {
            drawRect(x, ry, w, kRowH, kSel);
            drawRect(x, ry, 0.0025f, kRowH, kSelBar);
        }
        const float ty = ry + (kRowH - kTextH) * 0.5f;
        const uint32_t lc = it.type == Type::Info ? kDim : kText;
        drawText(it.label.c_str(), x + kPadX, ty, kTextH, lc, 0);
        if (it.badge == Badge::Exp) {
            const float lx = x + kPadX + charW * float(it.label.size()) + charW * 1.2f;
            if (lx < x + w * 0.62f) drawText("EXP", lx, ty + kTextH * 0.18f, kTextH * 0.62f, kExp, 0);
        }
        const std::string v = valueText(it);
        uint32_t vc = kText;
        if (it.type == Type::Toggle) vc = it.b && *it.b ? kOn : kOff;
        else if (it.type == Type::Info || it.type == Type::Link) vc = kDim;
        if (!v.empty()) drawText(v.c_str(), x + w - kPadX, ty, kTextH, vc, 2);
    }
    y += kRowH * float(std::max(shown, 1));
    if (n > kRowsShown) {
        // scroll position
        const float barH = kRowH * float(kRowsShown);
        const float th = barH * float(kRowsShown) / float(n), ty = barH * float(top) / float(n);
        drawRect(x + w - 0.002f, y - barH + ty, 0.002f, th, kSelBar);
    }
    // description
    if (n > 0) {
        const Item& it = m.items[size_t(cur)];
        std::string d = it.desc;
        if (it.badge == Badge::Exp) d += (d.empty() ? "" : " ") + std::string("(Experimental.)");
        const size_t chars = size_t(std::max(20.f, (w - 2 * kPadX) / (kTextH * 0.86f * 0.48f / a)));
        const std::vector<std::string> lines = wrap(d, chars);
        if (!lines.empty()) {
            const float lh = kTextH * 0.86f * 1.25f;
            const float h = lh * float(lines.size()) + 0.012f;
            drawRect(x, y + 0.004f, w, h, kSub);
            for (size_t k = 0; k < lines.size(); ++k)
                drawText(lines[k].c_str(), x + kPadX, y + 0.010f + lh * float(k), kTextH * 0.86f, kDim, 0);
            y += h + 0.004f;
        }
    }
    // keys
    drawText(util::fmt("%s hide   Backspace / B back   Left / Right change", keyLabel(settings.menuKey).c_str()).c_str(), x + kPadX,
             y + 0.006f, kTextH * 0.72f, 0x9A9AACC0, 0);
}

// The stats overlay: the same panel spot, label / value rows, no selection and no input taken from the game.
void drawHud(double now) {
    std::vector<std::pair<std::string, std::string>> rows;
    if (hudLines) hudLines(rows);
    (void)aspect(now);
    const float x = settings.x, w = settings.width;
    float y = settings.y;
    drawRect(x, y, w, 0.034f, kHeader);
    drawText("BodyKit", x + kPadX * 0.9f, y + 0.005f, 0.022f, 0xFFFFFFFF, 0);
    drawText(util::fmt("%s menu", keyLabel(settings.menuKey).c_str()).c_str(), x + w - kPadX * 0.9f, y + 0.009f, 0.015f, 0xFFFFFFC0, 2);
    y += 0.034f;
    const float rh = kRowH * 0.9f, th = kTextH * 0.92f;
    drawRect(x, y, w, rh * float(std::max<size_t>(rows.size(), 1)) + 0.006f, 0x0E0E16C8);
    y += 0.003f;
    for (const auto& r : rows) {
        const float ty = y + (rh - th) * 0.5f;
        drawText(r.first.c_str(), x + kPadX, ty, th, kDim, 0);
        drawText(r.second.c_str(), x + w - kPadX, ty, th, kText, 2);
        y += rh;
    }
}
}  // namespace

// ---- pages ------------------------------------------------------------------------------------
Menu& Menu::action(std::string label, std::string desc, std::function<void()> fn) {
    Item it;
    it.type = Type::Action, it.label = std::move(label), it.desc = std::move(desc), it.fn = std::move(fn);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::toggle(std::string label, bool* v, std::string desc, std::function<void()> onChange) {
    Item it;
    it.type = Type::Toggle, it.label = std::move(label), it.desc = std::move(desc), it.b = v, it.fn = std::move(onChange);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::integer(std::string label, int* v, int mn, int mx, int step, const char* fmt, std::string desc,
                    std::function<void()> onChange) {
    Item it;
    it.type = Type::Int, it.label = std::move(label), it.desc = std::move(desc), it.i = v;
    it.imin = mn, it.imax = mx, it.istep = std::max(1, step), it.fmt = fmt, it.fn = std::move(onChange);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::real(std::string label, float* v, float mn, float mx, float step, const char* fmt, std::string desc,
                 std::function<void()> onChange) {
    Item it;
    it.type = Type::Float, it.label = std::move(label), it.desc = std::move(desc), it.f = v;
    it.fmin = mn, it.fmax = mx, it.fstep = step > 0 ? step : 0.1f, it.fmt = fmt, it.fn = std::move(onChange);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::list(std::string label, int* idx, std::vector<std::string> opts, std::string desc, std::function<void()> onChange) {
    Item it;
    it.type = Type::List, it.label = std::move(label), it.desc = std::move(desc), it.i = idx, it.opts = std::move(opts);
    it.fn = std::move(onChange);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::link(std::string label, int target, std::string desc, std::function<void()> before) {
    Item it;
    it.type = Type::Link, it.label = std::move(label), it.desc = std::move(desc), it.target = target, it.fn = std::move(before);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::info(std::string label, std::string desc, std::function<std::string()> value) {
    Item it;
    it.type = Type::Info, it.label = std::move(label), it.desc = std::move(desc), it.value = std::move(value);
    items.push_back(std::move(it));
    return *this;
}
Menu& Menu::exp() {
    if (!items.empty()) items.back().badge = Badge::Exp;
    return *this;
}
Menu& Menu::val(std::function<std::string()> v) {
    if (!items.empty()) items.back().value = std::move(v);
    return *this;
}

int create(const char* title, const char*) {
    g_menus.emplace_back();
    g_menus.back().title = title ? title : "";
    return int(g_menus.size()) - 1;
}
Menu& get(int id) { return g_menus[size_t(id)]; }
void push(int id) { enter(id); }
void pop() {
    if (g_stack.size() > 1) {
        g_stack.pop_back();
        refresh();
    } else {
        close();
    }
}
void open(int id) {
    g_open = true;
    g_hud = false;
    if (id >= 0) {
        g_stack.clear();
        if (g_root >= 0 && id != g_root) enter(g_root);
        enter(id);
    } else if (g_stack.empty()) {
        if (g_root >= 0) enter(g_root);
    } else {
        refresh();
    }
}
void close() { g_open = false; g_hud = false; }
bool hudShown() { return g_hud && !g_open; }
bool isOpen() { return g_open; }
void refresh() {
    if (g_stack.empty()) return;
    Menu& m = g_menus[size_t(g_stack.back())];
    if (m.rebuild) {
        m.items.clear();
        m.rebuild(m);
    }
}
int menuCount() { return int(g_menus.size()); }
int currentMenu() { return g_stack.empty() ? -1 : g_stack.back(); }
void setRoot(int id) { g_root = id; }

// ---- settings -----------------------------------------------------------------------------------
namespace {
std::wstring settingsPath() { return util::dataDir() + L"bodykit.ini"; }
const struct { int vk; const char* name; } kKeys[] = {
    {VK_F1, "F1"},   {VK_F2, "F2"},   {VK_F3, "F3"},   {VK_F4, "F4"},   {VK_F5, "F5"},           {VK_F6, "F6"},
    {VK_F7, "F7"},   {VK_F8, "F8"},   {VK_F9, "F9"},   {VK_F10, "F10"}, {VK_F11, "F11"},         {VK_F12, "F12"},
    {VK_HOME, "Home"}, {VK_END, "End"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"}, {VK_DELETE, "Delete"},
    {VK_MULTIPLY, "Num *"}, {VK_DIVIDE, "Num /"}, {VK_SUBTRACT, "Num -"}, {VK_ADD, "Num +"},
    {VK_PAUSE, "Pause"}, {VK_SCROLL, "Scroll Lock"},
};
const struct { int vk; const char* name; } kMods[] = {{VK_CONTROL, "Ctrl"}, {VK_SHIFT, "Shift"}, {VK_MENU, "Alt"}};
int modFromName(const std::string& n) {
    for (const auto& m : kMods)
        if (_stricmp(m.name, n.c_str()) == 0) return m.vk;
    return 0;
}
}  // namespace
std::string modName(int vk) {
    for (const auto& m : kMods)
        if (m.vk == vk) return m.name;
    return "None";
}
// A key as the player presses it, with the modifier: "Ctrl+F1"
std::string keyLabel(int vk) {
    if (!vk) return "None";
    return settings.keyMod ? modName(settings.keyMod) + "+" + keyName(vk) : keyName(vk);
}
std::string keyName(int vk) {
    if (vk == 0) return "None";
    for (const auto& k : kKeys)
        if (k.vk == vk) return k.name;
    return util::fmt("0x%02X", vk);
}
int keyFromName(const std::string& name) {
    if (name.empty() || name == "none" || name == "None") return 0;
    for (const auto& k : kKeys)
        if (_stricmp(k.name, name.c_str()) == 0) return k.vk;
    char* end = nullptr;
    const long v = strtol(name.c_str(), &end, 0);
    return end != name.c_str() && v > 0 && v < 256 ? int(v) : -1;
}
void loadSettings() {
    util::Ini ini;
    if (!ini.load(settingsPath())) {  // first start: write the file, so the keys can be changed without the menu
        saveSettings();
        return;
    }
    auto key = [&](const char* k, int def) { const int v = keyFromName(ini.get(k, keyName(def))); return v < 0 ? def : v; };
    settings.menuKey = key("menu_key", VK_F1);
    if (!settings.menuKey) settings.menuKey = VK_F1;  // the menu always has a key
    settings.mealKey = key("meal_key", 0);
    settings.liveGainKey = key("live_gain_key", 0);
    settings.keyMod = modFromName(ini.get("key_modifier", "None"));
    settings.x = std::min(0.9f, std::max(0.f, ini.getf("menu_x", settings.x)));
    settings.y = std::min(0.8f, std::max(0.f, ini.getf("menu_y", settings.y)));
    settings.width = std::min(0.6f, std::max(0.15f, ini.getf("menu_width", settings.width)));
}
void saveSettings() {
    util::Ini ini;
    ini.load(settingsPath());
    ini.set("menu_key", keyName(settings.menuKey));
    ini.set("meal_key", keyName(settings.mealKey));
    ini.set("live_gain_key", keyName(settings.liveGainKey));
    ini.set("key_modifier", modName(settings.keyMod));
    ini.setf("menu_x", settings.x);
    ini.setf("menu_y", settings.y);
    ini.setf("menu_width", settings.width);
    if (!ini.save(settingsPath(), "# BodyKit settings (edit with the game closed). Keys: F1-F12, Home, End, Page Up, Page Down, Delete, Num *, Num /,\r\n"
                                  "# Num -, Num +, Pause, Scroll Lock, or None. key_modifier: None, Ctrl, Shift or Alt, held with every BodyKit key\r\n"
                                  "# (menu_key=F1 with key_modifier=Ctrl opens BodyKit on Ctrl+F1 only, so another mod can keep F1).\r\n"))
        util::log("could not write bodykit.ini");
}

// ---- input and frame ------------------------------------------------------------------------------
void onKeyboard(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDown, BOOL isUp) {
    if (key >= 256) return;
    if (isUp) {
        g_down[key] = false;
    } else {
        if (!g_down[key]) {  // up to down (a handler may report wasDown on the first event after a window switch)
            g_pressed[key] = true;
            g_downAt[key] = util::now();
        }
        (void)wasDown;
        g_down[key] = true;
    }
}

void tick(double now) {
    // a keyboard key whose release was missed (the window lost focus while it was held) is let go here; pad buttons
    // (0xC3 and up) aren't keyboard keys and keep the handler's state
    for (int vk = 1; vk < 0xC3; ++vk)
        if (g_down[vk] && !(GetAsyncKeyState(vk) & 0x8000)) g_down[vk] = false;
    // open / close: the menu key, or RB + d-pad down on a pad
    const bool padOpen = down(VK_GAMEPAD_RIGHT_SHOULDER) && pressed(VK_GAMEPAD_DPAD_DOWN);
    // BodyKit's keys count only with the modifier held, when one is set
    const bool modOk = !settings.keyMod || (GetAsyncKeyState(settings.keyMod) & 0x8000);
    auto hotkey = [modOk](int vk) { return vk && modOk && pressed(vk); };
    if (hotkey(settings.menuKey) || padOpen) {
        // three states: stats overlay -> full menu -> hidden
        if (g_open) close();
        else if (g_hud) { g_hud = false; open(); }
        else g_hud = true;
    } else if (hotkey(settings.liveGainKey) && liveGainPage >= 0) {
        g_hud = false;
        if (g_open && currentMenu() == liveGainPage) close();
        else open(liveGainPage);
    } else if (hotkey(settings.mealKey) && mealAction) {
        mealAction();
        if (g_open) refresh();
    }
    if (g_open && !g_stack.empty()) {
        blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
        const int id = g_stack.back();
        Menu& m = g_menus[size_t(id)];
        int& cur = g_cursor[id];
        const int n = int(m.items.size());
        const bool rbHeld = down(VK_GAMEPAD_RIGHT_SHOULDER);
        if (n > 0) {
            if (anyHit({VK_UP, VK_NUMPAD8, VK_GAMEPAD_DPAD_UP}, now)) cur = (cur - 1 + n) % n;
            if (!rbHeld && anyHit({VK_DOWN, VK_NUMPAD2, VK_GAMEPAD_DPAD_DOWN}, now)) cur = (cur + 1) % n;
            Item& it = m.items[size_t(std::min(cur, n - 1))];
            if (it.adjustable() && it.type != Type::Toggle) {
                const double held = heldFor({VK_LEFT, VK_RIGHT, VK_NUMPAD4, VK_NUMPAD6, VK_GAMEPAD_DPAD_LEFT, VK_GAMEPAD_DPAD_RIGHT}, now);
                if (anyHit({VK_LEFT, VK_NUMPAD4, VK_GAMEPAD_DPAD_LEFT}, now)) adjust(it, -1, held);
                if (anyHit({VK_RIGHT, VK_NUMPAD6, VK_GAMEPAD_DPAD_RIGHT}, now)) adjust(it, +1, held);
            } else if (it.type == Type::Toggle) {
                if (pressed(VK_LEFT) || pressed(VK_RIGHT) || pressed(VK_NUMPAD4) || pressed(VK_NUMPAD6) ||
                    pressed(VK_GAMEPAD_DPAD_LEFT) || pressed(VK_GAMEPAD_DPAD_RIGHT))
                    adjust(it, 1, 0);
            }
            if (pressed(VK_RETURN) || pressed(VK_NUMPAD5) || pressed(VK_GAMEPAD_A)) {
                if (it.type == Type::Action) {
                    if (it.fn) it.fn();
                } else if (it.type == Type::Toggle) {
                    adjust(it, 1, 0);
                } else if (it.type == Type::Link) {
                    if (it.fn) it.fn();
                    enter(it.target);
                }
            }
        }
        if (pressed(VK_BACK) || pressed(VK_NUMPAD0) || pressed(VK_GAMEPAD_B)) pop();
        if (g_open) draw(now);
    } else if (g_hud) {
        drawHud(now);
    }
    memset(g_pressed, 0, sizeof g_pressed);
}
}  // namespace ui
