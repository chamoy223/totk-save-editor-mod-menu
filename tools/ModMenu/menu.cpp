#include "menu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <windows.h>

#include "gamecall.h"
#include "gamedata.h"
#include "i18n.h"
#include "input.h"
#include "imgui.h"
#include "imgui_internal.h"  // SetKeyOwner / owner-aware IsKeyDown for the map crosshair


// ---------- Data tables (Mod Menu\data\*.tsv) ----------
// Item, gear, monster, meal, place and travel-point tables are not compiled in: tools\build_menu_data.ps1 (run by
// setup.bat / prepare_data.ps1) writes them from the user's own game files as tab-separated UTF-8 rows, and each
// Table reads its file once, on first use (any thread; std::call_once). Missing file = empty table, logged.
using Row = std::vector<std::string>;
static std::deque<std::string> g_tableStrings;  // a deque never moves its elements, so c_str() pointers stay valid
static std::mutex g_tableStringsLock;
static const char* Keep(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_tableStringsLock);
    g_tableStrings.push_back(s);
    return g_tableStrings.back().c_str();
}
static int ToInt(const std::string& s) { return atoi(s.c_str()); }
static float ToFloat(const std::string& s) {  // "-123.45": always '.', whatever the PC's locale
    const char* p = s.c_str();
    bool neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    double v = 0, scale = 0.1;
    for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
    if (*p == '.')
        for (p++; *p >= '0' && *p <= '9'; p++, scale *= 0.1) v += (*p - '0') * scale;
    return (float)(neg ? -v : v);
}

static bool MenuDataMissing() {  // setup hasn't been run (or the data folder was deleted)
    static const bool missing = GetFileAttributesW((ModDir() + L"data\\items.tsv").c_str()) == INVALID_FILE_ATTRIBUTES;
    return missing;
}

template <class T> class Table {
public:
    Table(const wchar_t* file, size_t fields, T (*parse)(const Row&)) : file_(file), fields_(fields), parse_(parse) {}
    const T* begin() const { Load(); return rows_.data(); }
    const T* end() const { Load(); return rows_.data() + rows_.size(); }
    const T* data() const { Load(); return rows_.data(); }
    size_t size() const { Load(); return rows_.size(); }

private:
    void Load() const {
        std::call_once(once_, [this] {
            std::wstring path = ModDir() + L"data\\" + file_;
            FILE* f = _wfopen(path.c_str(), L"rb");
            if (!f) { Log("data: %ls not found (run setup.bat in the game folder)", file_); return; }
            std::string text;
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
            fclose(f);
            size_t pos = 0;
            while (pos < text.size()) {
                size_t eol = text.find('\n', pos);
                if (eol == std::string::npos) eol = text.size();
                std::string line = text.substr(pos, eol - pos);
                pos = eol + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                Row r;
                for (size_t a = 0;;) {  // keeps empty fields, trailing ones too ("id\tname\t5\t\t\t")
                    size_t b = line.find('\t', a);
                    r.push_back(line.substr(a, b == std::string::npos ? std::string::npos : b - a));
                    if (b == std::string::npos) break;
                    a = b + 1;
                }
                if (r.size() < fields_) r.resize(fields_);
                rows_.push_back(parse_(r));
            }
            Log("data: %ls, %u rows", file_, (unsigned)rows_.size());
        });
    }
    const wchar_t* file_;
    size_t fields_;
    T (*parse_)(const Row&);
    mutable std::once_flag once_;
    mutable std::vector<T> rows_;
};
static ImVec4 Rgb(unsigned rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, a);
}

// Dark slate with a Zonai-green accent (the save editor app's palette, deepened), gold for warnings.
static const ImVec4 kBg = Rgb(0x0a0f12, 0.94f), kPanel = Rgb(0x111a1f, 0.95f), kRaised = Rgb(0x1a262d), kLine = Rgb(0x24343c),
                    kText = Rgb(0xe8f1f4), kMuted = Rgb(0x8ea3ad),
                    kSel = Rgb(0x173a30), kHover = Rgb(0x1f3039), kWarn = Rgb(0xf2c25b),
                    kOrange = Rgb(0xff8a3d),    // travel points you haven't activated / found yet
                    kPristine = Rgb(0x9fd8ff),  // pristine weapons (Armory)
                    kDecayed = Rgb(0xa8916c);   // their decayed versions
// The accent can be changed on the Settings page (ApplyStyle).
static ImVec4 kAccent = Rgb(0x5ee6b8), kAccentDim = Rgb(0x2f8f72);
static ImFont *g_fontBold, *g_fontTitle;

static ImU32 U32(const ImVec4& c, float alpha = 1.0f) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

// ---------- Menu settings (Settings page, saved in Mod Menu\settings.ini as key=value lines) ----------
struct MenuSettings {
    float size = 1.0f;        // menu size on top of the screen-height scale (0.75 .. 1.5)
    int width = 660;          // panel width at 1080p
    int side = 0;             // 0 left edge, 1 right edge
    float opacity = 0.80f;    // panel background (default 80 %, user 2026-11-09; was 0.94)
    int accent = 0;           // kAccents
    int holdMs = 200;         // hold crouch this long to open / close (user: default 0.2 s, 2026-11-09)
    int page = 0;             // the menu opens on the page you left
    std::string lang = "en";  // UI language code (Mod Menu\lang\<code>.ini)
};
static MenuSettings g_set;
struct AccentChoice { const char* name; unsigned rgb, dim; };
static const AccentChoice kAccents[] = {
    {"Zonai green", 0x5ee6b8, 0x2f8f72}, {"Sky blue", 0x5ec8ff, 0x2f6f99}, {"Purple", 0xb48cff, 0x5f4a99},
    {"Gold", 0xf2c25b, 0x8f7230},        {"Coral", 0xff7f6e, 0x99493f},   {"Pink", 0xff8fd0, 0x995579},
};
static const int kAccentCount = sizeof kAccents / sizeof kAccents[0];
static float g_screenScale = 1.0f;
static ImGuiStyle g_baseStyle;  // the style before any scaling
static bool g_styleDirty;

static void SaveSettings() {
    FILE* f = _wfopen((ModDir() + L"settings.ini").c_str(), L"w");
    if (!f) return;
    fprintf(f, "size=%.2f\nwidth=%d\nside=%d\nopacity=%.2f\naccent=%d\nhold_ms=%d\npage=%d\nlang=%s\n",
            g_set.size, g_set.width, g_set.side, g_set.opacity, g_set.accent, g_set.holdMs, g_set.page, g_set.lang.c_str());
    fclose(f);
}

static void LoadSettings() {
    FILE* f = _wfopen((ModDir() + L"settings.ini").c_str(), L"r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char* key = line;
        char* val = eq + 1;
        size_t len = strlen(val);
        while (len > 0 && (val[len - 1] == '\n' || val[len - 1] == '\r' || val[len - 1] == ' ' || val[len - 1] == '\t')) val[--len] = '\0';
        if (!strcmp(key, "lang")) { if (*val) g_set.lang = val; continue; }
        float v = strtof(val, nullptr);
        if (!strcmp(key, "size")) g_set.size = std::clamp(v, 0.75f, 1.5f);
        else if (!strcmp(key, "width")) g_set.width = std::clamp((int)v, 480, 1000);
        else if (!strcmp(key, "side")) g_set.side = (int)v ? 1 : 0;
        else if (!strcmp(key, "opacity")) g_set.opacity = std::clamp(v, 0.5f, 1.0f);
        else if (!strcmp(key, "accent")) g_set.accent = std::clamp((int)v, 0, kAccentCount - 1);
        else if (!strcmp(key, "hold_ms")) g_set.holdMs = std::clamp((int)v, 200, 3000);
        else if (!strcmp(key, "page")) g_set.page = (int)v;
    }
    fclose(f);
}

// Colors that follow the accent and the opacity, then the size. Run between frames (start of MenuDraw), never while
// widgets are being drawn.
static void ApplyStyle() {
    const AccentChoice& a = kAccents[std::clamp(g_set.accent, 0, kAccentCount - 1)];
    kAccent = Rgb(a.rgb);
    kAccentDim = Rgb(a.dim);
    ImGuiStyle& s = ImGui::GetStyle();
    s = g_baseStyle;
    ImVec4* c = s.Colors;
    ImVec4 bright(kAccent.x + (1 - kAccent.x) * 0.35f, kAccent.y + (1 - kAccent.y) * 0.35f, kAccent.z + (1 - kAccent.z) * 0.35f, 1);
    c[ImGuiCol_CheckMark] = kAccent;        c[ImGuiCol_SliderGrab] = kAccent;   c[ImGuiCol_SliderGrabActive] = bright;
    c[ImGuiCol_ScrollbarGrabHovered] = kAccentDim; c[ImGuiCol_ScrollbarGrabActive] = kAccent; c[ImGuiCol_NavCursor] = kAccent;
    c[ImGuiCol_WindowBg].w = g_set.opacity;
    float scale = g_screenScale * g_set.size;
    s.ScaleAllSizes(scale);
    s.FontScaleMain = scale;
    InputSetHoldMs(g_set.holdMs);
}

static void AddCjkFallback(ImGuiIO& io, float size, bool bold) {
    static const char* kRegFonts[] = {
        "C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\msyh.ttf",
        "C:\\Windows\\Fonts\\YuGothR.ttc", "C:\\Windows\\Fonts\\malgun.ttf", "C:\\Windows\\Fonts\\simhei.ttf"
    };
    static const char* kBoldFonts[] = {
        "C:\\Windows\\Fonts\\msyhbd.ttc", "C:\\Windows\\Fonts\\msyhbd.ttf",
        "C:\\Windows\\Fonts\\YuGothB.ttc", "C:\\Windows\\Fonts\\malgunbd.ttf", "C:\\Windows\\Fonts\\simhei.ttf"
    };
    const char* const* list = bold ? kBoldFonts : kRegFonts;
    ImFontConfig cfg;
    cfg.MergeMode = true;
    for (int i = 0; i < 5; i++) {
        if (GetFileAttributesA(list[i]) != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF(list[i], size, &cfg);
            return;
        }
    }
}

void MenuSetupStyle(unsigned screenHeight) {
    ImGuiIO& io = ImGui::GetIO();
    float scale = screenHeight > 0 ? screenHeight / 1080.0f : 1.0f;
    if (scale < 0.75f) scale = 0.75f;
    g_screenScale = scale;
    LoadSettings();
    I18nInit(ModDir(), g_set.lang);
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 19.0f)) io.Fonts->AddFontDefault();
    AddCjkFallback(io, 19.0f, false);
    g_fontBold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 19.0f);
    if (g_fontBold) AddCjkFallback(io, 19.0f, true);
    g_fontTitle = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 30.0f);
    if (g_fontTitle) AddCjkFallback(io, 30.0f, true);

    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 14; s.ChildRounding = 10; s.FrameRounding = 8; s.PopupRounding = 10; s.TabRounding = 8; s.GrabRounding = 8;
    s.ScrollbarRounding = 8; s.ScrollbarSize = 10;
    s.WindowBorderSize = 1; s.ChildBorderSize = 1; s.FrameBorderSize = 0;
    s.WindowPadding = ImVec2(20, 18); s.FramePadding = ImVec2(12, 7); s.ItemSpacing = ImVec2(10, 9); s.ItemInnerSpacing = ImVec2(8, 6);
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = kBg;            c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0); c[ImGuiCol_PopupBg] = kPanel;
    c[ImGuiCol_Border] = kLine;            c[ImGuiCol_Text] = kText;             c[ImGuiCol_TextDisabled] = kMuted;
    c[ImGuiCol_FrameBg] = Rgb(0x070b0d);   c[ImGuiCol_FrameBgHovered] = kHover;  c[ImGuiCol_FrameBgActive] = kRaised;
    c[ImGuiCol_Button] = kRaised;          c[ImGuiCol_ButtonHovered] = kHover;   c[ImGuiCol_ButtonActive] = kSel;
    c[ImGuiCol_Header] = kSel;             c[ImGuiCol_HeaderHovered] = kHover;   c[ImGuiCol_HeaderActive] = kSel;
    c[ImGuiCol_CheckMark] = kAccent;       c[ImGuiCol_SliderGrab] = kAccent;     c[ImGuiCol_SliderGrabActive] = Rgb(0x8ff0cf);
    c[ImGuiCol_Separator] = kLine;         c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0); c[ImGuiCol_ScrollbarGrab] = kLine;
    c[ImGuiCol_ScrollbarGrabHovered] = kAccentDim;                               c[ImGuiCol_ScrollbarGrabActive] = kAccent;
    c[ImGuiCol_TableHeaderBg] = kRaised;   c[ImGuiCol_TableRowBgAlt] = Rgb(0xffffff, 0.025f);
    c[ImGuiCol_NavCursor] = kAccent;
    g_baseStyle = s;
    ApplyStyle();
}

// A thin accent bar down the left edge of the current window's content, for headers and the toast.
static void AccentBar(ImVec2 from, float height) {
    float w = 4 * ImGui::GetStyle().FontScaleMain;
    ImGui::GetWindowDrawList()->AddRectFilled(from, ImVec2(from.x + w, from.y + height), U32(kAccent), w);
}

static void Toast(float seconds) {
    float alpha = seconds < 8.0f ? 1.0f : 1.0f - (seconds - 8.0f) / 2.0f;
    ImGui::SetNextWindowBgAlpha(0.92f * alpha);
    ImGui::SetNextWindowPos(ImVec2(24, 24));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::Begin("##toast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                 ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Indent(14 * ImGui::GetStyle().FontScaleMain);
    if (g_fontBold) ImGui::PushFont(g_fontBold);
    ImGui::TextColored(kAccent, "%s", T("TotK mod menu ready"));
    if (g_fontBold) ImGui::PopFont();
    ImGui::TextColored(kMuted, "%s", T("Hold crouch (left stick click) or press Insert to open it"));
    ImGui::Unindent(14 * ImGui::GetStyle().FontScaleMain);
    AccentBar(p, ImGui::GetCursorScreenPos().y - p.y - ImGui::GetStyle().ItemSpacing.y);
    ImGui::End();
    ImGui::PopStyleVar();
}

static void Section(const char* text) {
    ImGui::Spacing();
    ImGui::Spacing();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Indent(12 * ImGui::GetStyle().FontScaleMain);
    if (g_fontBold) ImGui::PushFont(g_fontBold);
    ImGui::TextUnformatted(text);
    if (g_fontBold) ImGui::PopFont();
    ImGui::Unindent(12 * ImGui::GetStyle().FontScaleMain);
    AccentBar(p, ImGui::GetTextLineHeight());
    ImGui::Spacing();
}

// ---------- Tab animations (2026-11-09; user: "give the menu little animations when changing tabs") ----------
// The page bar and every SubTabs row draw their highlight as a pill that glides to the chosen button (frame-rate
// independent smoothing), with each label's text colour following how much of the pill covers it; the page or
// sub-tab content then fades in and slides in from the side you moved toward (0.22 s, ease-out).
static float EaseOut(float t) { t = std::clamp(t, 0.0f, 1.0f); float u = 1 - t; return 1 - u * u * u; }

// Opening / closing slide of the whole panel (MenuDraw). The close side needs a clock that runs while ImGui isn't
// drawing (MenuWantsHud is asked before a frame), hence steady_clock instead of ImGui::GetTime.
static const double kMenuSlideIn = 0.16, kMenuSlideOut = 0.14;
static double g_menuLastOpen = -1;  // NowSec() of the last frame the menu was open
static bool g_menuLive;             // the panel is being drawn open (not sliding out): shortcuts may act
static double NowSec() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static ImVec4 Lerp4(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

struct SlidingPill {
    ImVec2 min, max;
    bool init = false;
    std::vector<ImVec2> lastMin, lastMax;  // each button's rect last frame, for the text colours
    // How much of button i (as drawn last frame) the pill covers, 0..1.
    float Cover(int i) const {
        if (!init || i >= (int)lastMin.size()) return 0;
        const ImVec2 &a = lastMin[i], &b = lastMax[i];
        if (max.y < a.y + 1 || min.y > b.y - 1) return 0;  // another row
        float w = b.x - a.x, ov = std::min(max.x, b.x) - std::max(min.x, a.x);
        return w > 0 ? std::clamp(ov / w, 0.0f, 1.0f) : 0.0f;
    }
    // Moves toward [tmin, tmax] and draws the pill.
    void Draw(ImDrawList* dl, ImVec2 tmin, ImVec2 tmax, float rounding) {
        if (!init) { min = tmin; max = tmax; init = true; }
        float k = 1.0f - expf(-ImGui::GetIO().DeltaTime * 16.0f);
        min.x += (tmin.x - min.x) * k; min.y += (tmin.y - min.y) * k;
        max.x += (tmax.x - max.x) * k; max.y += (tmax.y - max.y) * k;
        if (fabsf(min.x - tmin.x) + fabsf(max.x - tmax.x) + fabsf(min.y - tmin.y) + fabsf(max.y - tmax.y) < 0.5f) { min = tmin; max = tmax; }
        dl->AddRectFilled(min, max, U32(kAccent), rounding);
    }
};

struct ContentAnim { double start = -1; float dir = 0; };
static int g_contentAnims;             // pushed by BeginContentAnim, popped by EndContentAnims (end of the page)
static float g_contentIndent[8];
static const double kContentAnimTime = 0.22;

// Starts the fade / slide for what's drawn next in the current window (the page child).
static void BeginContentAnim(const ContentAnim& a, float distance) {
    if (g_contentAnims >= 8) return;
    float e = a.start < 0 ? 1.0f : EaseOut((float)((ImGui::GetTime() - a.start) / kContentAnimTime));
    float off = (1.0f - e) * distance * a.dir;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (0.1f + 0.9f * e));
    if (off != 0.0f) ImGui::Indent(off);  // Indent(0) would indent by the default spacing
    g_contentIndent[g_contentAnims++] = off;
}

static void EndContentAnims() {
    while (g_contentAnims > 0) {
        float off = g_contentIndent[--g_contentAnims];
        if (off != 0.0f) ImGui::Unindent(off);
        ImGui::PopStyleVar();
    }
}

// Sub-tabs inside a page (Travel, Armory, Spawn): rounded buttons that wrap onto another row instead of ImGui's tab
// bar, which shrank long labels to "Weapo..." / "Materi..." when they didn't fit (user, 2026-11-08). The current one
// is filled with the accent color. Returns true when the tab changed.
static bool SubTabs(const char* id, const char* const* labels, int n, int& tab) {
    ImGuiStyle& st = ImGui::GetStyle();
    float gap = 6 * st.FontScaleMain, right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    int was = tab;
    // The triggers (L2 / R2) step through the sub-tabs, like L1 / R1 through the pages (user, 2026-11-08). Only one
    // page, so one SubTabs row, is drawn at a time.
    if (g_menuLive && ImGui::IsKeyPressed(ImGuiKey_GamepadL2, false)) tab = (tab + n - 1) % n;
    if (g_menuLive && ImGui::IsKeyPressed(ImGuiKey_GamepadR2, false)) tab = (tab + 1) % n;
    ImGui::PushID(id);
    struct State { SlidingPill pill; ContentAnim anim; };
    static std::map<ImGuiID, State> states;
    State& s = states[ImGui::GetID("anim")];
    s.pill.lastMin.resize(n); s.pill.lastMax.resize(n);
    float rounding = 6 * st.FontScaleMain;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * st.FontScaleMain, 5 * st.FontScaleMain));
    // Buttons on channel 1, the gliding highlight under them on channel 0 (drawn once the chosen button's rect is known).
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImDrawListSplitter split;
    split.Split(dl, 2);
    split.SetCurrentChannel(dl, 1);
    ImVec2 onMin, onMax;
    for (int i = 0; i < n; i++) {
        float w = ImGui::CalcTextSize(labels[i], nullptr, true).x + 24 * st.FontScaleMain;  // "###id" labels keep their ID
        if (i > 0) {
            ImGui::SameLine(0, gap);
            if (ImGui::GetCursorScreenPos().x + w > right) ImGui::NewLine();  // wrap to the next row
        }
        bool on = i == tab;
        float cover = s.pill.init ? s.pill.Cover(i) : (on ? 1.0f : 0.0f);
        ImVec4 clear(0, 0, 0, 0);
        ImGui::PushStyleColor(ImGuiCol_Button, on ? clear : kRaised);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? clear : kHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, on ? clear : kSel);
        ImGui::PushStyleColor(ImGuiCol_Text, Lerp4(kText, Rgb(0x06120e), cover));
        if (ImGui::Button(labels[i])) tab = i;
        ImGui::PopStyleColor(4);
        s.pill.lastMin[i] = ImGui::GetItemRectMin();
        s.pill.lastMax[i] = ImGui::GetItemRectMax();
        if (on) { onMin = s.pill.lastMin[i]; onMax = s.pill.lastMax[i]; }
    }
    split.SetCurrentChannel(dl, 0);
    s.pill.Draw(dl, onMin, onMax, rounding);
    split.Merge(dl);
    ImGui::PopStyleVar(2);
    ImGui::PopID();
    ImGui::Spacing();
    if (tab != was) { s.anim.start = ImGui::GetTime(); s.anim.dir = tab > was ? 1.0f : -1.0f; }
    BeginContentAnim(s.anim, 18 * st.FontScaleMain);  // undone by EndContentAnims at the end of the page
    return tab != was;
}

// ---------- Cheats ----------
static const char* kRupees = "PlayerStatus.CurrentRupee";
static const int kMaxRupees = 999999;
static bool g_lockRupees;
static int g_lockedRupees;
static int g_rupeeInput = -1;

static const char* kLife = "PlayerStatus.Life";
static const char* kMaxLife = "PlayerStatus.MaxLife";
static const char* kExtraLife = "PlayerStatus.ExtraLife";
static bool g_infiniteHealth;
static bool g_godMode;  // Cheats -> Hearts: Link's invincibility flag "ModMenuGodMode" (TickGodMode)
// Cheats -> Movement -> Fly (fly section, TickFly). g_flyOn = gravity is actually off on Link right now.
static bool g_fly, g_noclip, g_flyOn;
static bool g_carpetBomb;        // Cheats -> Movement -> Carpet bomb: attack drops bombs while flying (TickBombs)
static int g_bombsPerDrop = 1;   // bombs per drop, 1-10
static float g_bombDropBelow = 16.0f;  // metres below Link they appear (the blast is "Size 15")
static float g_flySpeed = 20.0f;  // m/s; boost x3
static bool g_infiniteStamina;
static bool g_hudDurability;  // Cheats -> Overlays: durability panel while the game's pause menu is open
static int g_hudDurabilitySide;  // 0 on the inventory slots, 1 panel bottom left, 2 panel right

// Full stamina: 1000 per wheel. PlayerStatus.MaxStamina (+ ExtraStamina, the temporary green wheel) from the Float game
// data table; until that table is found, the highest stamina seen this session (at least one wheel).
static const char* kMaxStamina = "PlayerStatus.MaxStamina";
// Zonai battery: Float game data, 1000 per cell (default 3000 = the 3 cells Link starts with; read live: 12000 / 12000).
static const char* kEnergy = "PlayerStatus.Energy";
static const char* kMaxEnergy = "PlayerStatus.MaxEnergy";
static const float kEnergyPerCell = 1000.0f;
static bool g_infiniteBattery;
static float g_fullStamina = 1000.0f;
static bool g_holdMaxStamina;       // set from the menu: rewritten if the game changes it back
static float g_maxStamina = 1000.0f;  // the menu's max stamina
static float FullStamina() {
    float max = 0, extra = 0;
    if (GameData::GetFloat(kMaxStamina, max) && max > 0) {
        GameData::GetFloat("PlayerStatus.ExtraStamina", extra);
        return max + (extra > 0 ? extra : 0);
    }
    return g_fullStamina;
}

// Unbreakable gear: durability is kept at max, and fuse durability at the highest value seen for that weapon.
static bool g_unbreakable;
static std::map<std::pair<uintptr_t, uintptr_t>, int32_t> g_fuseSeen;  // (holder, owner actor) -> highest fuse durability

static void HoldGear() {
    for (const GameData::Gear& g : GameData::GearList()) {
        int32_t& fuse = g_fuseSeen[{g.addr, g.owner}];
        if (g.extraLife > fuse) fuse = g.extraLife;
        if (g.life < g.maxLife || g.extraLife < fuse) GameData::SetGearLife(g, g.maxLife > g.life ? g.maxLife : g.life, fuse);
    }
}

// ---------- Travel ----------
// A shrine is a fast travel destination once its DungeonState is Open (or later). The Travel tab sets a picked shrine
// to Open; after the next teleport (Link's position jumps) the shrine is put back to its earlier state, so map and
// completion stay as they were.
struct TempUnlock { std::string id, name; uint32_t original; bool visited; };
static std::vector<TempUnlock> g_unlocked;
static float g_lastPos[3];
static bool g_havePos;

static void RelockShrines(const char* why) {
    for (const TempUnlock& u : g_unlocked) {
        bool ok = GameData::SetEnum(("DungeonState." + u.id).c_str(), u.original);
        if (!u.visited) ok = GameData::SetBool(("IsVisitLocation." + u.id).c_str(), false) && ok;
        Log("travel: %s put back (%s)%s", u.name.c_str(), why, ok ? "" : " - failed");
    }
    g_unlocked.clear();
    g_havePos = false;
}

static void TickTravel() {
    if (g_unlocked.empty()) { g_havePos = false; return; }
    float p[3];
    if (!GameData::LinkPos(p)) return;
    if (g_havePos) {
        float dx = p[0] - g_lastPos[0], dy = p[1] - g_lastPos[1], dz = p[2] - g_lastPos[2];
        if (dx * dx + dy * dy + dz * dz > 100.0f * 100.0f) RelockShrines("arrived");  // no one moves 100 m in a frame
    }
    memcpy(g_lastPos, p, sizeof p);
    g_havePos = true;
}

// ---------- Time ----------
// Holds the world speed every frame while on (the game sets it back itself, e.g. when bullet time ends).
static bool g_timeOn;
static float g_timeScale = 0.25f;
static const float kStopped = 0.01f;  // "stopped": barely moving; exactly 0 isn't tested and may upset the physics

static bool g_linkFullSpeed;  // Time panel: "Link moves at normal speed" (TickLinkSpeed, teleport section)
static float g_linkRunSpeed = 6.0f;  // his running speed there in stick mode, m/s
static float g_linkBoost = 1.0f;     // natural mode: scales the tuned boost (1.3 at a stop, 0.6 at slow-mo)
static bool g_linkStickMode;         // false = natural (multiply his own movement), true = stick-driven

static void TickRagdoll();  // ragdoll section (also drives Launch Link)
static void TickGodMode();  // god mode section
static void TickFly();      // fly section (after TickRagdoll: it also sets the game-input block for both)
static void TickBombs();    // spawn section: carpet bombing while flying
static void TickPhysics();
static void TickItemMultiplier();  // Buffs page
static void TickWeaponPerks();     // Buffs page
static void TickCheatMemory();     // remembers ongoing cheats in cheats.ini
static void TickBuff();            // Buffs page
static void TickLinkSpeed();
static void TickJump();     // jump height + moon jump (speed section)
static void TickUltrahand();
static void TickRecall();   // Recall on Link (physics page)
static bool g_rwActive;     // Link is being rewound (game input blocked, like the ragdoll)

// Warm-up (2026-11-08, user: find Link "as soon as I've first loaded in"): every lookup runs on a background thread
// the first time something asks (Finder / Use in gamedata.cpp), so the first press of Ragdoll, the first look at a page
// etc. used to find nothing yet ("Looking for Link... press again"). Once Link's body is found (= a save is loaded),
// this asks for all of them once a second; found ones only cost a validity check. Also picks up the new Link after a
// reload (his actor changes).
static void TickWarmLookups() {
    static double next;
    double now = GetTickCount64() / 1000.0;
    if (now < next) return;
    next = now + 1.0;
    float p[3];
    if (!GameData::LinkPos(p)) return;  // title screen / loading: nothing to find yet
    GameData::LinkPlayerComponent();    // Link's actor (ring walk) + his player component
    GameData::PlayerInt(kLife);         // hearts block
    GameData::Stamina();
    GameData::Battery();
    GameData::CookBuff();               // meal buff
    GameData::Int(kRupees);             // Int game data table
    float f;
    GameData::GetFloat(kMaxStamina, f);  // Float table
    uint32_t e;
    GameData::GetEnum("DungeonState.Dungeon001", e);                // Enum table
    GameData::GetEnumArray("Pouch.Weapon.Content.Effect.Type", 0, e);  // EnumArray table
    bool b;
    GameData::GetBool("IsActivateCannon.Tower01", b);               // Bool table
    int32_t v;
    GameData::GetIntArray("Pouch.Weapon.ValidNum", 0, 0, v);         // IntArray table
    std::vector<std::string> names;
    int cap = 0;
    GameData::PouchNames("Weapon", names, &cap);                    // Str64Array table
}

void MenuTick() {
    TickWarmLookups();
    TickCheatMemory();
    TickItemMultiplier();
    TickBuff();
    TickWeaponPerks();
    TickRagdoll();
    TickFly();
    TickBombs();
    TickGodMode();
    TickUltrahand();
    TickRecall();
    TickJump();
    TickLinkSpeed();
    TickPhysics();
    TickTravel();
    // The float after the speed is its target: when the two differ the game eases the speed toward the target each
    // frame (live: 0.36 -> 0.50 -> 0.98 with target 1), so a held speed needs its target set too, or it flickers.
    if (g_timeOn) if (float* s = GameData::WorldSpeed()) { s[1] = g_timeScale; s[0] = g_timeScale; }
    if (g_unbreakable) HoldGear();
    if (g_infiniteBattery) {
        float max = 0;
        float* bat = GameData::Battery();  // the live charge; game data's PlayerStatus.Energy is only a copy
        if (bat && GameData::GetFloat(kMaxEnergy, max) && *bat < max) *bat = max;
    }
    if (g_holdMaxStamina) {
        float cur = 0;
        if (GameData::GetFloat(kMaxStamina, cur) && cur != g_maxStamina) GameData::SetFloat(kMaxStamina, g_maxStamina);
    }
    if (float* s = GameData::Stamina()) {
        if (*s > g_fullStamina && *s <= 3000.0f) g_fullStamina = *s;
        float full = FullStamina();
        if (g_infiniteStamina && *s < full) *s = full;
    }
    if (g_lockRupees) if (int32_t* r = GameData::Int(kRupees); r && *r != g_lockedRupees) GameData::SetInt(kRupees, g_lockedRupees);
    if (g_infiniteHealth) {
        int32_t *life = GameData::PlayerInt(kLife), *max = GameData::PlayerInt(kMaxLife);
        if (life && max && *life < *max) *life = *max;
    }
}

static void StaminaPanel() {
    Section(T("Stamina"));
    float* s = GameData::Stamina();
    if (!s) { ImGui::TextColored(kWarn, "%s", T("Looking for Link's stamina (play for a moment)...")); return; }
    float full = FullStamina();
    ImGui::TextUnformatted(T("Stamina"));
    ImGui::SameLine();
    ImGui::TextColored(kAccent, T("%.0f%% of %.1f wheels"), full > 0 ? *s / full * 100.0f : 0.0f, full / 1000.0f);
    if (ImGui::Button(TId("Refill", "stamina").c_str())) *s = full;
    ImGui::SameLine();
    ImGui::Checkbox(TId("Infinite stamina", "inf_stamina").c_str(), &g_infiniteStamina);

    // Max stamina, in wheels; a stamina vessel adds a fifth of a wheel.
    float max = 0;
    if (!GameData::GetFloat(kMaxStamina, max)) { ImGui::TextColored(kMuted, "%s", T("Looking for max stamina...")); return; }
    if (!g_holdMaxStamina) g_maxStamina = max;
    // An int slider of vessels: a float slider rounded to vessels never moved with the controller (each nav step,
    // range/100, was rounded straight back).
    int vessels = (int)std::lround(g_maxStamina / 200.0f);
    char fmt[64];
    snprintf(fmt, sizeof fmt, T("%%d vessels (%.1f wheels)"), vessels / 5.0f);
    ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
    if (ImGui::SliderInt(TId("Max stamina", "max_stamina").c_str(), &vessels, 1, 25, fmt)) {
        g_maxStamina = vessels * 200.0f;
        g_holdMaxStamina = true;
        GameData::SetFloat(kMaxStamina, g_maxStamina);
        if (*s > g_maxStamina) *s = g_maxStamina;
    }
    ImGui::SameLine();
    if (ImGui::Button(TId("Max (3)", "maxstam").c_str())) {
        g_maxStamina = 3000.0f;
        g_holdMaxStamina = true;
        GameData::SetFloat(kMaxStamina, g_maxStamina);
        *s = g_maxStamina;
    }
    if (g_maxStamina > 3000.0f) ImGui::TextColored(kWarn, "%s", T("The game's own limit is 3 wheels; more is untested and may look odd."));
    else ImGui::TextColored(kMuted, "%s", T("Saved with your game. Each step is one stamina vessel."));
}

static void TimePanel() {
    Section(T("Time"));
    float* s = GameData::WorldSpeed();
    if (!s) { ImGui::TextColored(kWarn, "%s", T("World speed not found (the game's layout may differ).")); return; }
    ImGui::TextUnformatted(T("World speed"));
    ImGui::SameLine();
    ImGui::TextColored(g_timeOn ? kAccent : kMuted, "%.0f%%%s", *s * 100.0f, g_timeOn ? "" : T(" (normal)"));
    if (ImGui::Button(g_timeOn && g_timeScale <= kStopped ? TId("Resume time", "time_toggle").c_str() : TId("Stop time", "time_toggle").c_str())) {
        if (g_timeOn && g_timeScale <= kStopped) { g_timeOn = false; s[0] = s[1] = 1.0f; }
        else { g_timeOn = true; g_timeScale = kStopped; }
    }
    ImGui::SameLine();
    if (ImGui::Button(TId("Slow-mo", "time_slowmo").c_str())) { g_timeOn = true; g_timeScale = 0.25f; }
    ImGui::SameLine();
    if (ImGui::Button(TId("Normal", "time_normal").c_str())) { g_timeOn = false; s[0] = s[1] = 1.0f; }
    float pct = g_timeScale * 100.0f;
    ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
    if (ImGui::SliderFloat(TId("Speed", "time_speed").c_str(), &pct, 1.0f, 300.0f, "%.0f%%")) { g_timeScale = pct / 100.0f; g_timeOn = true; }
    ImGui::Checkbox(TId("Link moves at normal speed", "link_full_speed").c_str(), &g_linkFullSpeed);
    if (g_linkFullSpeed) {
        int mode = g_linkStickMode ? 1 : 0;
        ImGui::SameLine();
        ImGui::RadioButton(TId("Natural", "link_spd_nat").c_str(), &mode, 0);
        ImGui::SameLine();
        ImGui::RadioButton(TId("Stick (turns instantly)", "link_spd_stick").c_str(), &mode, 1);
        g_linkStickMode = mode == 1;
        ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
        if (g_linkStickMode) ImGui::SliderFloat(TId("Link speed", "time_link_speed").c_str(), &g_linkRunSpeed, 2.0f, 20.0f, T("%.1f m/s"));
        else ImGui::SliderFloat(TId("Boost", "time_link_boost").c_str(), &g_linkBoost, 0.25f, 2.0f, T("x%.2f (1 = tuned)"));
    }
    ImGui::TextColored(kMuted, "%s", !g_linkFullSpeed ? T("Everything follows this clock, Link too, so a stop freezes the whole scene.")
                               : g_linkStickMode ? T("Move with the left stick (sprint goes faster). His animations stay slow.")
                                                 : T("Link's own movement is sped back up (tuned for stop and slow-mo). His animations stay slow."));
}

// ---------- Physics ----------
// The physics system object P = *(*(*(0x7003ad27c8) + 0xc8) + 0xc0) (Ghidra: *PTR_DAT_710395dac0 = 0x7103ad27c8,
// FUN_7100c00fd4 = +0xc8). Gravity strength = the master scale, float P+0x70 (1.0 normally): the physics step reads
// it every frame (f_700023e56c, f_7000245030, ... in a read watch). The game rewrites it every frame too: the
// LowGravityMgr update (FUN_7101fb7d90) sets 1.0, or 0.25 while it has a low-gravity request, through the setter
// FUN_710299ec6c. (The vector P+0x2c4, (0, -29, 0), is only what QueryPhysicsGetDynamicsWorldGravity reports:
// writing it changed nothing.)
// Custom gravity (toggle): while on, the game's update is paused (below) and ours is written every frame.
// The blue low-gravity ring needed no special handling once the scale stopped flickering (user, 2026-11-08), so the
// old "Hide the blue ring" code (Link's gravity copy *(0x7003a83a38) +0x134 held at 1.0 via its counter +0x138) is gone.
static bool g_gravityOn;
static float g_gravityScale = 1.0f;

static float* PhysicsField(uint64_t offset) {
    uint64_t p = 0;
    SIZE_T got = 0;
    if (!GameCall::GameVersionOk()) return nullptr;  // a fixed address in 1.4.3's data
    if (!ReadProcessMemory(GetCurrentProcess(), (void*)0x7003ad27c8, &p, 8, &got) || !p) return nullptr;
    if (!ReadProcessMemory(GetCurrentProcess(), (void*)(p + 0xc8), &p, 8, &got) || !p) return nullptr;
    if (!ReadProcessMemory(GetCurrentProcess(), (void*)(p + 0xc0), &p, 8, &got) || !p) return nullptr;
    float probe;
    if (!ReadProcessMemory(GetCurrentProcess(), (void*)(p + offset), &probe, 4, &got)) return nullptr;
    return (float*)(p + offset);
}
static float* GravityScale() { return PhysicsField(0x70); }

// Jitter fix (2026-11-08; user: Link "snaps / jitters" jumping in low gravity, nothing else on): the menu wrote the
// scale from the render thread while the LowGravityMgr update (FUN_7101fb7d90: 1.0, or 0.25 on request, whenever the
// value differs) put it back on the game thread, so physics steps saw 1.0 about 28 % of the time (sampled from
// outside: 899 flips between 0.17 and 1.0 in 3 s). While custom gravity is on, that update's vtable slot
// (LowGravityMgr vtable 0x70036d7d80, slot 11 = 0x70036d7dd8, read-only data) points at an empty game function
// instead (0x7001b6b8d8, the callback in *(0x7003965188), a bare `ret`); swapped from outside, the scale then held
// with 0 flips in 3.5M samples, and putting the slot back brought the flipping back. The game's own low-gravity
// requests are ignored meanwhile.
static const uint64_t kLowGravUpdateSlot = 0x70036d7dd8, kLowGravUpdate = 0x7001fb7d90, kEmptyGameFn = 0x7001b6b8d8;
static bool g_gravityResetPaused;

static bool SwapSlot(uint64_t slot, uint64_t expect, uint64_t value) {
    uint64_t cur = 0;
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (void*)slot, &cur, 8, &got) || cur != expect) {
        Log("gravity: slot %llx holds %llx, expected %llx; left alone", (unsigned long long)slot, (unsigned long long)cur,
            (unsigned long long)expect);
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect((void*)slot, 8, PAGE_READWRITE, &old)) return false;
    reinterpret_cast<std::atomic<uint64_t>*>(slot)->store(value);
    VirtualProtect((void*)slot, 8, old, &old);
    return true;
}

static void PauseGravityReset(bool pause) {
    if (pause == g_gravityResetPaused || !GameCall::GameVersionOk()) return;
    static bool failed;
    if (failed) return;
    bool ok = pause ? SwapSlot(kLowGravUpdateSlot, kLowGravUpdate, kEmptyGameFn)
                    : SwapSlot(kLowGravUpdateSlot, kEmptyGameFn, kLowGravUpdate);
    if (!ok) { failed = true; return; }
    g_gravityResetPaused = pause;
    Log("gravity: the game's per-frame gravity reset is %s", pause ? "paused (custom gravity on)" : "back on");
}

static void TickPhysics() {
    PauseGravityReset(g_gravityOn);
    if (g_gravityOn) if (float* s = GravityScale()) *s = g_gravityScale;
}

// Presets and the slider pick the value and switch custom gravity on.
static void SetGravity(float scale) {
    g_gravityScale = scale;
    g_gravityOn = true;
    if (float* s = GravityScale()) *s = scale;
}

static void PhysicsPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    Section(T("Gravity"));
    float* scale = GravityScale();
    if (!scale) { ImGui::TextColored(kWarn, "%s", T("Physics system not found yet (play for a moment).")); return; }
    ImGui::Checkbox(TId("Custom gravity", "custom_gravity").c_str(), &g_gravityOn);
    ImGui::SameLine();
    ImGui::TextColored(kAccent, T("now x%.2f%s"), *scale, g_gravityOn ? "" : T(" (the game's)"));

    static const struct { const char* name; float scale; } presets[] = {
        {"Zero-G", 0.0f}, {"Moon", 0.10f}, {"Low", 0.25f}, {"Normal", 1.0f}, {"Heavy", 2.0f}, {"Crushing", 4.0f},
        {"Upside down", -1.0f}};
    for (auto& p : presets) {
        if (ImGui::Button(TId(p.name, p.name).c_str())) SetGravity(p.scale);
        ImGui::SameLine();
    }
    ImGui::NewLine();
    ImGui::SetNextItemWidth(260 * sc);
    if (ImGui::SliderFloat(TId("Strength", "grav_strength").c_str(), &g_gravityScale, -2.0f, 5.0f, "x%.2f")) SetGravity(g_gravityScale);
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("A preset or the slider turns custom gravity on. Turn it off to give gravity back to the game (its "
                       "own low-gravity spots only work then)."));
    ImGui::PopStyleColor();
}

// Values are quarter hearts in the game; the panel shows hearts.
static void HeartsPanel() {
    Section(T("Hearts"));
    int32_t *life = GameData::PlayerInt(kLife), *max = GameData::PlayerInt(kMaxLife), *extra = GameData::PlayerInt(kExtraLife);
    if (!life || !max) { ImGui::TextColored(kWarn, "%s", T("Looking for Link's stats (load a save and play for a moment)...")); return; }
    ImGui::TextUnformatted(T("Health"));
    ImGui::SameLine();
    ImGui::TextColored(kAccent, T("%.2f / %d hearts"), *life / 4.0f, *max / 4);
    if (extra && *extra > 0) { ImGui::SameLine(); ImGui::TextColored(kWarn, T("+%.2f yellow"), *extra / 4.0f); }
    if (ImGui::Button(TId("Refill", "hearts_refill").c_str())) *life = *max;
    ImGui::SameLine();
    ImGui::Checkbox(TId("Infinite health", "inf_health").c_str(), &g_infiniteHealth);
    ImGui::SameLine();
    ImGui::Checkbox(TId("God mode (no damage)", "god_mode").c_str(), &g_godMode);

    int hearts = *max / 4;
    ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
    if (ImGui::SliderInt(TId("Heart containers", "heart_containers").c_str(), &hearts, 1, 40)) { *max = hearts * 4; if (*life > *max) *life = *max; }
    if (extra) {
        int yellow = *extra / 4;
        ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
        if (ImGui::SliderInt(TId("Yellow hearts", "yellow_hearts").c_str(), &yellow, 0, 30)) *extra = yellow * 4;
    }
    ImGui::TextColored(kMuted, "%s", T("Heart containers are saved with your game. Yellow hearts wear off when you take damage."));
}

static void RupeesPanel() {
    Section(T("Rupees"));
    int32_t* r = GameData::Int(kRupees);
    if (!r) { ImGui::TextColored(kWarn, "%s", T("Waiting for the game's data (load a save)...")); return; }
    ImGui::TextUnformatted(T("You have"));
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%d", *r);
    if (g_rupeeInput < 0) g_rupeeInput = *r;
    ImGui::SetNextItemWidth(160 * ImGui::GetStyle().FontScaleMain);
    ImGui::InputInt("##rupees", &g_rupeeInput, 100, 1000);
    if (g_rupeeInput < 0) g_rupeeInput = 0;
    if (g_rupeeInput > kMaxRupees) g_rupeeInput = kMaxRupees;
    ImGui::SameLine();
    if (ImGui::Button(TId("Set", "rupees_set").c_str())) { GameData::SetInt(kRupees, g_rupeeInput); g_lockedRupees = g_rupeeInput; }
    ImGui::SameLine();
    if (ImGui::Button("+1,000")) { GameData::SetInt(kRupees, *r + 1000 > kMaxRupees ? kMaxRupees : *r + 1000); g_rupeeInput = *r; g_lockedRupees = *r; }
    ImGui::SameLine();
    if (ImGui::Button(TId("Max", "rupees_max").c_str())) { GameData::SetInt(kRupees, kMaxRupees); g_rupeeInput = *r; g_lockedRupees = *r; }
    if (ImGui::Checkbox(TId("Lock (spending doesn't lower it)", "rupees_lock").c_str(), &g_lockRupees) && g_lockRupees) g_lockedRupees = *r;
}

// English name and full durability (0 = unknown) of a Weapon_* actor; the name is its ID without the prefix if unknown.
struct GearInfo { const char* name; int maxLife; };
struct WeaponName { const char* id; GearInfo info; };
static const Table<WeaponName> kWeaponNames{L"weapon_names.tsv", 3, [](const Row& f) { return WeaponName{Keep(f[0]), {Keep(f[1]), ToInt(f[2])}}; }};
static GearInfo GearLookup(const char* id) {
    static const std::unordered_map<std::string, GearInfo> info = [] {
        std::unordered_map<std::string, GearInfo> m;
        for (const WeaponName& w : kWeaponNames) m[w.id] = w.info;
        return m;
    }();
    auto it = info.find(id);
    return it != info.end() ? it->second : GearInfo{strncmp(id, "Weapon_", 7) ? id : id + 7, 0};
}
static const char* GearName(const char* id) { return GearLookup(id).name; }

static const char* const kGearPouches[3][2] = {{"Weapon", "Weapons"}, {"Bow", "Bows"}, {"Shield", "Shields"}};

// Repairs stored gear to full; returns how many items changed. Gear above its normal full (a durability bonus) is left.
static int RepairPouches() {
    int n = 0;
    for (auto& p : kGearPouches) {
        std::vector<GameData::PouchItem> items;
        if (!GameData::PouchGear(p[0], items)) continue;
        for (const GameData::PouchItem& it : items) {
            int full = GearLookup(it.name).maxLife;
            if (full > 0 && it.value < full && GameData::SetPouchLife(p[0], it.slot, full)) n++;
        }
    }
    return n;
}

static void InventoryTable(const char* category, const char* title) {
    std::vector<GameData::PouchItem> items;
    if (!GameData::PouchGear(category, items)) { ImGui::TextColored(kWarn, T("%s: looking for your inventory..."), T(title)); return; }
    ImGui::TextColored(kMuted, "%s (%d)", T(title), (int)items.size());
    if (items.empty() || !ImGui::BeginTable(category, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn(T("Item"), ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn(T("Durability"), ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("##repair", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    for (const GameData::PouchItem& it : items) {
        GearInfo info = GearLookup(it.name);
        ImGui::PushID(it.slot);
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(info.name);
        ImGui::TableNextColumn();
        if (info.maxLife > 0) ImGui::TextColored(it.value < info.maxLife ? kWarn : kAccent, "%d / %d", it.value, info.maxLife);
        else ImGui::Text("%d", it.value);
        ImGui::TableNextColumn();
        if (info.maxLife > 0 && it.value < info.maxLife && ImGui::SmallButton(TId("Repair", "repair_item").c_str())) {
            GameData::SetPouchLife(category, it.slot, info.maxLife);
            // An equipped item's durability lives on its loaded copy, which the game copies back into this list, so
            // repair loaded copies of the same item too (which one is the equipped slot isn't known).
            for (const GameData::Gear& g : GameData::GearList())
                if (!strcmp(g.name, it.name) && g.life < g.maxLife) GameData::SetGearLife(g, g.maxLife, g.extraLife);
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

static void GearPanel() {
    Section(T("Weapons, bows and shields"));
    std::vector<GameData::Gear> gear = GameData::GearList();
    ImGui::Checkbox(TId("Unbreakable (durability and fuses never wear down)", "unbreakable").c_str(), &g_unbreakable);
    if (ImGui::Button(TId("Repair all now", "repair_all").c_str())) {
        RepairPouches();
        for (const GameData::Gear& g : gear) if (g.life < g.maxLife) GameData::SetGearLife(g, g.maxLife, g.extraLife);
    }
    for (auto& p : kGearPouches) { ImGui::Spacing(); InventoryTable(p[0], p[1]); }

    ImGui::Spacing();
    if (!ImGui::CollapsingHeader(TId("Loaded in the world right now", "loaded_gear").c_str())) return;
    if (gear.empty()) { ImGui::TextColored(kWarn, "%s", T("Looking for gear (equip a weapon and play for a moment)...")); return; }
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Every copy the game has loaded: what you have equipped (it can appear twice, e.g. once for the "
                       "inventory screen's preview of Link), plus weapons nearby or held by enemies. Fuse durability is how "
                       "long a fused part lasts (it wears down before the weapon), not its attack."));
    ImGui::PopStyleColor();
    std::sort(gear.begin(), gear.end(), [](const GameData::Gear& a, const GameData::Gear& b) { return strcmp(GearName(a.name), GearName(b.name)) < 0; });
    if (ImGui::BeginTable("gear", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(T("Item"));
        ImGui::TableSetupColumn(T("Durability"));
        ImGui::TableSetupColumn(T("Fuse durability"));
        ImGui::TableHeadersRow();
        for (const GameData::Gear& g : gear) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(GearName(g.name));
            ImGui::TableNextColumn(); ImGui::TextColored(g.life < g.maxLife ? kWarn : kAccent, "%d / %d", g.life, g.maxLife);
            ImGui::TableNextColumn(); if (g.extraLife > 0) ImGui::Text(T("%d hits"), g.extraLife); else ImGui::TextColored(kMuted, "-");
        }
        ImGui::EndTable();
    }
}

// ---------- Teleport ----------
// Moves Link with the game's own physics set-transform (guest 0x700025a450) on his live rigid bodies, from a game
// thread. Saved spots live in spots.txt in the Mod Menu folder, one "x y z name" per line.
struct Spot { float x, y, z; std::string name; };
static std::vector<Spot> g_spots;
static bool g_spotsLoaded;
static float g_tpTarget[3];
static char g_tpStatus[128] = "";

static void LoadSpots() {
    g_spotsLoaded = true;
    FILE* f = _wfopen((ModDir() + L"spots.txt").c_str(), L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        Spot s;
        char name[200] = "";
        if (sscanf(line, "%f %f %f %199[^\r\n]", &s.x, &s.y, &s.z, name) >= 3) { s.name = name[0] ? name : "Spot"; g_spots.push_back(s); }
    }
    fclose(f);
}

static void SaveSpots() {
    FILE* f = _wfopen((ModDir() + L"spots.txt").c_str(), L"w");
    if (!f) return;
    for (const Spot& s : g_spots) fprintf(f, "%.3f %.3f %.3f %s\n", s.x, s.y, s.z, s.name.c_str());
    fclose(f);
}

static void TeleportJob(void* cpu) {
    uint64_t bodies[8];
    int n = GameData::LinkBodies(bodies, 8);
    uint64_t mtx = GameCall::Scratch(cpu) + 0x80;  // our own scratch memory (GameCall), not the game's stack
    int moved = 0;
    for (int i = 0; i < n; i++) {
        float m[12];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
        m[3] = g_tpTarget[0]; m[7] = g_tpTarget[1]; m[11] = g_tpTarget[2];
        memcpy((void*)mtx, m, sizeof m);
        uint64_t args[2] = {bodies[i], mtx};
        GameCall::Call(cpu, 0x700025a450, 2, args);
        moved++;
    }
    if (moved) snprintf(g_tpStatus, sizeof g_tpStatus, "Teleported to %.0f, %.0f, %.0f", g_tpTarget[0], g_tpTarget[1], g_tpTarget[2]);
    else snprintf(g_tpStatus, sizeof g_tpStatus, "Couldn't find Link's body (play for a moment and retry)");
    Log("teleport: %d bodies to (%.2f, %.2f, %.2f)", moved, g_tpTarget[0], g_tpTarget[1], g_tpTarget[2]);
}

static void TeleportTo(float x, float y, float z) {
    g_tpTarget[0] = x; g_tpTarget[1] = y; g_tpTarget[2] = z;
    strcpy(g_tpStatus, "Teleporting...");
    GameCall::RunOnMainThread(TeleportJob);
}

// ---------- Link at normal speed in slowed time ----------
// Link's movement follows the world clock like everything else (the slowed physics integrates it), so it can't be
// exempted. Instead, while time is slowed, his movement is topped up from the controller: each frame the left stick
// (camera-relative, WASD as a fallback) gives a direction, and he is moved (1 - world speed) x g_linkRunSpeed m/s
// (x1.6 while sprinting) that way with the set-transform Teleport uses; the slowed game supplies the rest. He turns
// instantly and can't build up speed. (A first version multiplied his measured movement by 1/speed - 1: he turned
// slowly in a stop, since his own velocity changes on the slowed clock, and ran faster than normal in slow-mo, as the
// added movement seemed to feed back into his velocity.) His animations stay slow; jumps float.

static std::atomic<bool> g_speedJobQueued;
static double g_speedLastTime;

static double SpeedNow() {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / freq.QuadPart;
}

static void StickSpeedJob(void* cpu) {
    double now = SpeedNow();
    float dt = (float)std::min(now - g_speedLastTime, 0.1);
    g_speedLastTime = now;
    float cur[3], cam[3], sx, sy;
    float* ws = GameData::WorldSpeed();
    InputMoveStick(&sx, &sy);
    float tilt = sqrtf(sx * sx + sy * sy);
    if (!ws || tilt < 0.15f || !GameData::LinkPos(cur) || !GameData::CameraPos(cam)) { g_speedJobQueued = false; return; }
    float fx = cur[0] - cam[0], fz = cur[2] - cam[2], flen = sqrtf(fx * fx + fz * fz);
    if (flen < 0.01f) { g_speedJobQueued = false; return; }
    fx /= flen; fz /= flen;
    float rx = -fz, rz = fx;  // camera right
    float dx = fx * -sy + rx * sx, dz = fz * -sy + rz * sx;
    float dlen = sqrtf(dx * dx + dz * dz);
    float speed = g_linkRunSpeed * (InputSprintHeld() ? 1.6f : 1.0f) * std::min(tilt, 1.0f);
    float step = speed * dt * (1.0f - std::clamp(*ws, 0.0f, 1.0f));
    float target[3] = {cur[0] + dx / dlen * step, cur[1], cur[2] + dz / dlen * step};
    uint64_t bodies[8];
    int n = GameData::LinkBodies(bodies, 8);
    uint64_t mtx = GameCall::Scratch(cpu) + 0x80;  // our own scratch memory (GameCall), not the game's stack
    for (int i = 0; i < n; i++) {
        float m[12];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
        m[3] = target[0]; m[7] = target[1]; m[11] = target[2];
        memcpy((void*)mtx, m, sizeof m);
        uint64_t args[2] = {bodies[i], mtx};
        GameCall::Call(cpu, 0x700025a450, 2, args);
    }
    g_speedJobQueued = false;
}

// "Natural" mode (the default; the user preferred it): each frame the distance Link moved since the last check is
// multiplied by g_linkBoost x (1/speed - 1), capped at 20x, and added with set-transform. It keeps his own feel, but
// he turns slowly in a near-stop and ran a bit fast in slow-mo, hence the Boost slider. A jump of more than 5 m in one
// check (a teleport or a launch) resets the measurement instead of being multiplied.
static float g_speedLast[3];
static bool g_speedHaveLast;

static void NaturalSpeedJob(void* cpu) {
    float cur[3];
    float* ws = GameData::WorldSpeed();
    if (!ws || !GameData::LinkPos(cur)) { g_speedJobQueued = false; return; }
    // The user's tuning: about 1.3 at a stop (1%) and 0.6 at slow-mo (25%); in between it follows log(speed), and
    // the Boost slider scales that.
    float w = std::max(*ws, 0.01f);
    float t = std::clamp((logf(w) - logf(0.01f)) / (logf(0.25f) - logf(0.01f)), 0.0f, 1.0f);
    float tuned = 1.3f + (0.6f - 1.3f) * t;
    float boost = (std::min(1.0f / w, 20.0f) - 1.0f) * tuned * g_linkBoost;
    float d[3] = {cur[0] - g_speedLast[0], cur[1] - g_speedLast[1], cur[2] - g_speedLast[2]};
    float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!g_speedHaveLast || len > 5.0f || boost <= 0.0f || len < 1e-4f) {
        memcpy(g_speedLast, cur, sizeof cur);
        g_speedHaveLast = true;
        g_speedJobQueued = false;
        return;
    }
    float target[3] = {cur[0] + d[0] * boost, cur[1] + d[1] * boost, cur[2] + d[2] * boost};
    uint64_t bodies[8];
    int n = GameData::LinkBodies(bodies, 8);
    uint64_t mtx = GameCall::Scratch(cpu) + 0x80;  // our own scratch memory (GameCall), not the game's stack
    for (int i = 0; i < n; i++) {
        float m[12];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
        m[3] = target[0]; m[7] = target[1]; m[11] = target[2];
        memcpy((void*)mtx, m, sizeof m);
        uint64_t args[2] = {bodies[i], mtx};
        GameCall::Call(cpu, 0x700025a450, 2, args);
    }
    memcpy(g_speedLast, target, sizeof target);
    g_speedJobQueued = false;
}

// Cheats -> Movement -> "Link speed": the same idea at normal time. Each frame the horizontal distance he moved since
// the last check is scaled by (multiplier - 1) and added with set-transform, so running, sprinting, climbing, swimming
// and gliding all speed up. Below 1x the added step points backwards. A jump of more than 5 m (teleport, launch)
// resets the measurement. Inactive while the Time panel's "normal speed" mode runs.
static float g_linkSpeedMult = 1.0f;
static float g_multLast[3];
static bool g_multHaveLast;

static void SpeedMultJob(void* cpu) {
    float cur[3];
    if (!GameData::LinkPos(cur)) { g_multHaveLast = false; g_speedJobQueued = false; return; }
    float dx = cur[0] - g_multLast[0], dz = cur[2] - g_multLast[2], len = sqrtf(dx * dx + dz * dz);
    float k = g_linkSpeedMult - 1.0f;
    if (!g_multHaveLast || len > 5.0f || len < 1e-4f || fabsf(k) < 0.01f) {
        memcpy(g_multLast, cur, sizeof cur);
        g_multHaveLast = true;
        g_speedJobQueued = false;
        return;
    }
    // Follow the slope: with his height kept, the extra step uphill put him partly inside the hill, and he crouched
    // (user report). So the height change is scaled too, but only while it's no steeper than 45 degrees (walking up or
    // down a slope, gliding); steeper (falling, jumping, climbing) keeps his height and is left to the game.
    float dy = cur[1] - g_multLast[1];
    float lift = fabsf(dy) <= len ? dy * k : 0.0f;
    float target[3] = {cur[0] + dx * k, cur[1] + lift, cur[2] + dz * k};
    uint64_t bodies[8];
    int n = GameData::LinkBodies(bodies, 8);
    uint64_t mtx = GameCall::Scratch(cpu) + 0x80;  // our own scratch memory (GameCall), not the game's stack
    for (int i = 0; i < n; i++) {
        float m[12];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
        m[3] = target[0]; m[7] = target[1]; m[11] = target[2];
        memcpy((void*)mtx, m, sizeof m);
        uint64_t args[2] = {bodies[i], mtx};
        GameCall::Call(cpu, 0x700025a450, 2, args);
    }
    memcpy(g_multLast, target, sizeof target);
    g_speedJobQueued = false;
}

static void TickLinkSpeed() {
    if (g_flyOn) { g_speedHaveLast = g_multHaveLast = false; return; }  // fly mode moves him itself (same job slot)
    bool active = g_linkFullSpeed && g_timeOn && g_timeScale < 0.99f;
    if (!active) { g_speedHaveLast = false; g_speedLastTime = SpeedNow(); }
    bool mult = !active && fabsf(g_linkSpeedMult - 1.0f) >= 0.01f;
    if (!mult) g_multHaveLast = false;
    if (!active && !mult) return;
    if (!g_speedJobQueued.exchange(true))
        GameCall::RunOnMainThread(mult ? SpeedMultJob : g_linkStickMode ? StickSpeedJob : NaturalSpeedJob);
}

// Jump height + Moon jump, both through Link's velocity, the way the game's own code sets it: the player velocity
// setter FUN_7101bcc6a8(player, vec3*, 0) (set-linear-velocity on the first body of ctl+0x18, ctl = proc+0x228 ->
// +0x50 -> +0x20 -> +0x10; flag 1 would multiply by 30) and its getter, proc+0x320 (FUN_7101bcc1f4). The first build
// moved him with set-transform during the rise and pushed a different body (+0x20 obj +0x150): neither did anything.
// - Jump height: after a jump press, the first frame he rises (TickJump), his vertical velocity is multiplied by
//   sqrt(multiplier) (height goes with velocity squared), held for 3 frames. Units cancel out.
// - Moon jump: in the air (falling faster than 3 m/s, or rising within 0.6 s of a press; grounded again after 0.15 s
//   with his height still), the input hooks hide a fresh jump press from the game for 0.3 s (held longer: paraglider)
//   and report it (InputTakeAirJump); his velocity becomes (his horizontal velocity, g_moonPower up) for 3 frames.
static bool RagdollBusy();  // ragdoll section
static const uint64_t kPlayerSetVelocity = 0x7001bcc6a8;
static const uint64_t kFallResetByte = 0x1461;  // player component: |= kFallResetBit = "measure the fall from here"
static const uint8_t kFallResetBit = 2;
static float g_jumpMult = 1.0f;
static bool g_moonJump;
static float g_moonPower = 14.0f;  // up, in the setter's units (m/s if the getter agrees; logged)
static bool g_inAir;
enum { kVelNone, kVelJumpBoost, kVelMoon };
static std::atomic<int> g_velMode{kVelNone}, g_velFrames{0};
static std::atomic<bool> g_velQueued;
static float g_velTarget = 0;  // the vertical velocity to hold (set by the job's first frame)
static float g_measuredVy;     // TickJump's own estimate, for the log
static std::atomic<bool> g_airJumpFailed;  // an air jump didn't change his velocity: he was on the ground

static bool LinkVelocity(uintptr_t proc, float v[3]) {
    SIZE_T got = 0;
    return proc && ReadProcessMemory(GetCurrentProcess(), (void*)(proc + 0x320), v, 12, &got) && got == 12 &&
           v[0] == v[0] && v[1] == v[1] && v[2] == v[2];
}

static void VelocityJob(void* cpu) {
    int mode = g_velMode, left = g_velFrames;
    uintptr_t proc = GameData::LinkProc(), player = GameData::LinkPlayerComponent();
    float v[3];
    if (!mode || left <= 0 || !player || !LinkVelocity(proc, v)) {
        if (mode && left > 0)
            Log("jump: velocity job gave up (player %llx, proc %llx)", (unsigned long long)player, (unsigned long long)proc);
        g_velFrames = 0; g_velMode = kVelNone; g_velQueued = false;
        return;
    }
    bool first = left == 3;
    // On the ground the controller ignores the velocity (log: "air jumps" after landing on uneven ground left vy at
    // 0.4..1.0). If two pushes didn't take, it was a ground jump: give the hidden press to the game (a normal jump,
    // boosted by Jump height) and stop.
    if (mode == kVelMoon && left == 1 && v[1] < g_velTarget * 0.5f) {  // after two pushes (they're queued)
        Log("jump: air jump didn't take (vy %.1f), on the ground: the press goes to the game", v[1]);
        InputReleaseJump();
        g_airJumpFailed = true;
        g_velFrames = 0; g_velMode = kVelNone; g_velQueued = false;
        return;
    }
    if (first) g_velTarget = mode == kVelJumpBoost ? v[1] * sqrtf(g_jumpMult) : g_moonPower;
    float nv[3] = {v[0], g_velTarget, v[2]};
    if (mode == kVelMoon) {
        float h = sqrtf(v[0] * v[0] + v[2] * v[2]);
        if (h > 30.0f) { nv[0] *= 30.0f / h; nv[2] *= 30.0f / h; }
    }
    uint64_t vec = GameCall::Scratch(cpu) + 0x80;
    memcpy((void*)vec, nv, sizeof nv);
    uint64_t args[3] = {player, vec, 0};
    GameCall::Call(cpu, kPlayerSetVelocity, 3, args);
    // Fall damage counts from where the fall began, not from his speed, so an air jump that stopped a fall still hurt
    // on landing (user report). The game's AI node OneshotEventPlayerRequestUpdateFallDistancePos (execute
    // FUN_710252c824) restarts that measurement: player = proc+0x228 -> +0x3a8 (FUN_710255f3d4), byte +0x1461 |= 2.
    // Same here, on every push of an air jump, on the main thread like the game's own AI.
    if (mode == kVelMoon) *(volatile uint8_t*)(player + kFallResetByte) |= kFallResetBit;
    if (first)
        Log("jump: %s, velocity (%.1f, %.1f, %.1f) -> vy %.1f (measured vy %.1f m/s)", mode == kVelMoon ? "air jump" : "boost",
            v[0], v[1], v[2], g_velTarget, g_measuredVy);
    if (left == 1) {
        float after[3];
        if (LinkVelocity(proc, after)) Log("jump: velocity now (%.1f, %.1f, %.1f)", after[0], after[1], after[2]);
    }
    g_velFrames = left - 1;
    if (left - 1 <= 0) g_velMode = kVelNone;
    g_velQueued = false;
}

// At the top of a boosted or air jump the fall measurement restarts too, so the extra height costs nothing when he lands
// back at the same level (drops below that still count).
static std::atomic<bool> g_fallResetPending;

static void FallResetJob(void*) {
    if (uintptr_t player = GameData::LinkPlayerComponent()) *(volatile uint8_t*)(player + kFallResetByte) |= kFallResetBit;
    g_fallResetPending = false;
}

static void StartVelocity(int mode) {
    g_velMode = mode;
    g_velFrames = 3;
}

static void TickJump() {
    static double lastT, stillSince, pressAt, logUntil;
    static float last[3];
    static bool have, wasDown, waitRise, watchApex;
    static float prevVy;
    double now = SpeedNow();
    bool down = InputJumpDown();
    bool press = down && !wasDown;
    wasDown = down;
    float p[3];
    bool busy = g_flyOn || g_fly || g_rwActive || RagdollBusy();
    if (busy || !GameData::LinkPos(p)) { have = false; g_inAir = false; InputSetJumpGate(false); return; }
    double dt = now - lastT;
    if (!have || dt > 0.5) { memcpy(last, p, sizeof p); lastT = now; have = true; return; }
    if (press) {
        pressAt = now;
        // Boost unless the moon jump takes this press (in the air with it on); a press in the air without it just opens the
        // paraglider, so no rise comes and the wait times out.
        waitRise = g_jumpMult > 1.01f && !(g_moonJump && g_inAir);
        if (g_jumpMult > 1.01f || g_moonJump) {
            Log("jump: press, %s, y %.2f", g_inAir ? "in the air" : "on the ground", p[1]);
            logUntil = now + 1.5;
        }
    }
    if (dt >= 0.01) {
        float vy = (p[1] - last[1]) / (float)dt;
        float before = prevVy;
        prevVy = vy;
        g_measuredVy = vy;
        bool was = g_inAir;
        if (vy < -3.0f || (vy > 1.0f && now - pressAt < 0.6)) g_inAir = true;
        // Impact: falling, then all but stopped from one sample to the next (not right after a press: an air jump turns a
        // fall into a rise). Waiting for 0.15 s of no height change alone missed landings on uneven ground.
        if (g_inAir && before < -2.0f && vy > -0.5f && now - pressAt > 0.3) g_inAir = false;
        if (fabsf(vy) < 0.3f) {
            if (!stillSince) stillSince = now;
            if (now - stillSince > 0.15) g_inAir = false;
        } else {
            stillSince = 0;
        }
        if (was != g_inAir && now < logUntil) Log("jump: %s (vy %.1f m/s)", g_inAir ? "left the ground" : "landed", vy);
        if (waitRise && vy > 1.0f) {
            waitRise = false;
            StartVelocity(kVelJumpBoost);
            watchApex = true;
        }
        if (waitRise && now - pressAt > 0.5) {
            waitRise = false;
            Log("jump: no rise seen within 0.5 s of the press (vy %.1f m/s)", vy);
        }
        if (watchApex && vy <= 0.0f && g_velFrames == 0) {
            watchApex = false;
            g_fallResetPending = true;
        }
        memcpy(last, p, sizeof p);
        lastT = now;
    }
    if (g_airJumpFailed.exchange(false)) {  // VelocityJob: he was on the ground; the game got the press as a normal jump
        g_inAir = false;
        stillSince = 0;
        pressAt = now;
        waitRise = g_jumpMult > 1.01f;
        logUntil = now + 1.5;
    }
    InputSetJumpGate(g_moonJump && g_inAir);
    if (InputTakeAirJump() && g_moonJump) {
        stillSince = 0;
        StartVelocity(kVelMoon);
        watchApex = true;
    }
    if (g_velFrames > 0 && !g_velQueued.exchange(true)) GameCall::RunOnMainThread(VelocityJob);
    else if (g_fallResetPending && g_velFrames == 0) GameCall::RunOnMainThread(FallResetJob);
}

// Zonai battery: the live charge is on Link's battery component (GameData::Battery); the capacity is game data
// (PlayerStatus.MaxEnergy). Infinite keeps the charge at capacity every frame (MenuTick); the cells slider sets the
// capacity (adding cells fills them, removing them trims the charge to fit). Game data's PlayerStatus.Energy is set
// alongside so a save straight after agrees.
static void SetCharge(float v) {
    if (float* bat = GameData::Battery()) *bat = v;
    GameData::SetFloat(kEnergy, v);
}

static void SetCells(int cells, float cur, float oldMax) {
    float newMax = cells * kEnergyPerCell;
    if (!GameData::SetFloat(kMaxEnergy, newMax)) return;
    if (newMax > oldMax || cur > newMax) SetCharge(newMax);  // more cells: fill them; fewer: trim the charge
    Log("battery: %d cells", cells);
}

static void BatteryPanel() {
    Section(T("Zonai battery"));
    float max = 0;
    float* bat = GameData::Battery();
    if (!bat || !GameData::GetFloat(kMaxEnergy, max)) {
        ImGui::TextColored(kMuted, "%s", T("Looking for the battery (play for a moment)..."));
        return;
    }
    float cur = *bat;
    ImGui::TextUnformatted(T("Battery"));
    ImGui::SameLine();
    ImGui::TextColored(kAccent, T("%.1f of %.0f cells"), cur / kEnergyPerCell, max / kEnergyPerCell);
    if (ImGui::Button(TId("Refill", "battery").c_str())) SetCharge(max);
    ImGui::SameLine();
    ImGui::Checkbox(TId("Infinite battery", "inf_battery").c_str(), &g_infiniteBattery);
    int cells = std::max(1, (int)std::lround(max / kEnergyPerCell));
    ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
    if (ImGui::SliderInt(TId("Battery cells", "battery_cells").c_str(), &cells, 1, 48, T("%d cells"))) SetCells(cells, cur, max);
    ImGui::SameLine();
    if (ImGui::Button("-##cells") && cells > 1) SetCells(cells - 1, cur, max);
    ImGui::SameLine();
    if (ImGui::Button("+##cells") && cells < 48) SetCells(cells + 1, cur, max);
}

// ---------- Ultrahand range ----------
// The Ultrahand settings object (GameData::UltrahandParams; defaults from the game code, MoveRangeFar 20 m, CancelFar
// 45 m live). While "Infinite Ultrahand range" is on, the reach fields hold big values; the originals come back when
// it's turned off. Re-applied when the object moves (a new one after loading).
struct UhField { uint32_t off; float value; const char* name; };
static const UhField kUhFar[] = {
    {0xd0, 1000.0f, "MoveRangeFar"},   {0xdc, 1000.0f, "MoveRangeUpper"},   {0xd4, -1000.0f, "MoveRangeLower"},
    {0xbc, 1200.0f, "CancelFarRange"}, {0xcc, 1200.0f, "CancelUpperRange"}, {0xc0, -1200.0f, "CancelLowerRange"},
};
static const int kUhCount = sizeof kUhFar / sizeof kUhFar[0];
static bool g_uhInfinite;
static uint8_t* g_uhApplied;      // the object our values are in (nullptr = none)
static float g_uhSaved[kUhCount];  // its values before

static void TickUltrahand() {
    if (!g_uhInfinite && !g_uhApplied) return;
    uint8_t* p = GameData::UltrahandParams();
    if (!g_uhInfinite) {  // turned off: put the originals back if it's still the same object
        if (p == g_uhApplied) for (int i = 0; i < kUhCount; i++) *(float*)(p + kUhFar[i].off) = g_uhSaved[i];
        Log("ultrahand: range back to normal (far %.0f m)", g_uhSaved[0]);
        g_uhApplied = nullptr;
        return;
    }
    if (!p) return;
    if (p != g_uhApplied) {
        for (int i = 0; i < kUhCount; i++) g_uhSaved[i] = *(float*)(p + kUhFar[i].off);
        g_uhApplied = p;
        Log("ultrahand: infinite range on (was far %.0f m, drop at %.0f m)", g_uhSaved[0], g_uhSaved[3]);
    }
    for (int i = 0; i < kUhCount; i++) *(float*)(p + kUhFar[i].off) = kUhFar[i].value;
}

static void UltrahandPanel() {
    Section(T("Ultrahand"));
    ImGui::Checkbox(TId("Infinite Ultrahand range", "uh_infinite").c_str(), &g_uhInfinite);
    if (g_uhInfinite && !GameData::UltrahandParams()) { ImGui::SameLine(); ImGui::TextColored(kMuted, "%s", T("looking...")); }
}

// The Movement page (2026-11-08: its own tab, split into Speed, Jumping and Fly).
static void MovementPanel() {
    Section(T("Speed"));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    ImGui::SliderFloat(TId("Link speed", "mov_link_speed").c_str(), &g_linkSpeedMult, 0.5f, 5.0f, "%.2fx");
    ImGui::SameLine();
    if (ImGui::Button(TId("Normal", "linkspeed").c_str())) g_linkSpeedMult = 1.0f;
    ImGui::SameLine();
    if (ImGui::Button("2x##linkspeed")) g_linkSpeedMult = 2.0f;
    ImGui::SameLine();
    if (ImGui::Button("3x##linkspeed")) g_linkSpeedMult = 3.0f;
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Speeds up how far Link moves each frame (running, climbing, swimming, gliding). His animations "
                       "stay at their normal pace; slopes are followed."));
    ImGui::PopStyleColor();

    Section(T("Jumping"));
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    ImGui::SliderFloat(TId("Jump height", "jump_height").c_str(), &g_jumpMult, 1.0f, 10.0f, "%.1fx");
    ImGui::SameLine();
    if (ImGui::Button(TId("Normal", "jump").c_str())) g_jumpMult = 1.0f;
    ImGui::SameLine();
    if (ImGui::Button("3x##jump")) g_jumpMult = 3.0f;
    ImGui::SameLine();
    if (ImGui::Button("6x##jump")) g_jumpMult = 6.0f;
    ImGui::Checkbox(TId("Moon jump (jump again in the air)", "moon_jump").c_str(), &g_moonJump);
    if (g_moonJump) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(180 * ImGui::GetStyle().FontScaleMain);
        ImGui::SliderFloat(TId("Air jump", "air_jump").c_str(), &g_moonPower, 5.0f, 40.0f, T("%.0f m/s"));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Moon jump: tap jump in the air to jump again; hold it to open the paraglider. High jumps can "
                       "hurt on landing (God mode stops that)."));
    ImGui::PopStyleColor();

    Section(T("Fly"));
    ImGui::Checkbox(TId("Fly", "fly_toggle").c_str(), &g_fly);
    ImGui::SameLine();
    ImGui::Checkbox(TId("Noclip (through walls)", "noclip").c_str(), &g_noclip);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180 * ImGui::GetStyle().FontScaleMain);
    ImGui::SliderFloat(TId("Fly speed", "fly_speed").c_str(), &g_flySpeed, 5.0f, 150.0f, T("%.0f m/s"), ImGuiSliderFlags_Logarithmic);
    if (g_fly && !g_flyOn) ImGui::TextColored(kWarn, "%s", T("Taking off... (play for a moment if it doesn't)"));
    ImGui::Checkbox(TId("Carpet bomb", "carpet_bomb").c_str(), &g_carpetBomb);
    if (g_carpetBomb) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(180 * ImGui::GetStyle().FontScaleMain);
        ImGui::SliderInt(TId("Bombs per drop", "bombs_per_drop").c_str(), &g_bombsPerDrop, 1, 10);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(180 * ImGui::GetStyle().FontScaleMain);
        ImGui::SliderFloat(TId("Drop below", "drop_below").c_str(), &g_bombDropBelow, 3.0f, 40.0f, T("%.0f m"));
    }
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Fly: left stick / WASD moves where the camera looks, right trigger / Space rises, left trigger / "
                       "Ctrl sinks, the sprint button / Shift goes 3x faster. His other controls are off while flying. "
                       "With Carpet bomb ticked, attack (or left click) drops Bomb Flowers below him that go off where they "
                       "land; hold it to keep dropping. "
                       "Noclip passes through walls and the ground. Untick Fly to land."));
    ImGui::PopStyleColor();
}

// ---------- Launch helpers ----------
// What's left of the first launch experiments, used by the ragdoll launch below. Tried and removed:
// a scripted set-transform arc ("ghost", passed through terrain), a bomb blast + push (his knockback overrode every
// velocity write), a gravity-scale thrust, a character-controller flight copied from ExecuteEventPlayerLaunch (worked,
// but ignored the tumble), and a 30-yellow-heart damage guard (replaced by the invincibility flags).
static uint64_t ReadGuest64(uint64_t a);  // spawn section
static char g_launchStatus[96] = "";

static double NowSeconds() {
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / freq.QuadPart;
}

// ---------- Ragdoll ----------
// Link has a real ragdoll: a character component named "CharacterExternalPlayerRagdoll" in his controller's list
// (actor + 0x228 -> +0x50 -> +0x20 -> +0x10, list at +0x58). The event AI node ExecuteEventPlayerAbyss (getName ref
// 0x71022dd8d8) switches it on and off with two small routines that use their node only to reach Link's actor
// (node + 8 -> +8 -> +0x1f8, FUN_71006bc918 / FUN_7100bd3698) and to keep an "active" byte at node + 0xfc:
//   start FUN_71022dd758(node): params {1.0, 1.0, 0, 0, mode 1} -> FUN_7101d00040(params, actor), mode 2, find the
//         ragdoll component (name, then its cast vfunc 0), FUN_7101f4eb28(ragdoll, params), FUN_7101bcc8e0(player);
//   stop  FUN_71022dd494(node): FUN_7100cff4dc(ragdoll, {actor, 1}), FUN_7100cf3824(player).
// The menu calls those two with a stand-in node built on the guest stack (main thread), so Link goes limp exactly as
// in that event. A plain ragdoll has no time limit (2026-11-08, user: not seconds based): he stays limp until a button
// gets him up (face button / Space, the whistle keybind, or "Get up"); Launch sets its own limit (landing check).
static const uint64_t kRagdollStart = 0x70022dd758, kRagdollStop = 0x70022dd494;
static float g_ragdollSeconds = 1e9f;
static double g_ragdollUntil;      // 0 = not ragdolled by us
static bool RagdollBusy() { return g_ragdollUntil != 0; }
static bool g_ragdollStopPending;
// The first ragdoll of a session teleported Link (user report): before its first use the ragdoll's bodies have never
// been placed with him (FUN_7101f4ef54 only hands them his velocity), and mode 2 takes over from wherever they are.
// So the first use is primed: start + stop in one job, then the real start kRagdollPrimeDelay later.
static bool g_ragdollPrimed;
static double g_ragdollStartAt;    // a primed start waiting for this time, 0 = none
static const double kRagdollPrimeDelay = 0.07;  // a couple of game frames, for the skeleton to follow him in mode 4
static float g_ragdollPos0[3];     // Link before the start, to log any jump
static int g_ragdollLogStep;
static char g_ragdollStatus[96] = "";

// A stand-in AI node in guest scratch memory whose path +8 -> +8 -> +0x1f8 leads to `proc`; 0x110 bytes.
static uint64_t FakeNode(void* cpu, uintptr_t proc) {
    uint64_t s = GameCall::Scratch(cpu);
    memset((void*)s, 0, 0x110);
    uint64_t x = s + 0x40, y = s + 0x100 - 0x1f8;  // *(s+8) = x, *(x+8) = y, *(y+0x1f8) = *(s+0x100) = proc
    *(uint64_t*)(s + 0x08) = x;
    *(uint64_t*)(x + 0x08) = y;
    *(uint64_t*)(s + 0x100) = proc;
    return s;
}

static uintptr_t g_ragdollPrimedProc;  // priming is per actor: loading a save makes a new Link
static uint64_t FindRagdollComponent(void* cpu, uintptr_t proc);
static uint32_t ReadGuest32(uint64_t a);

// The teleport at the start of a ragdoll, from the decomp (2026-11-21):
// - FUN_7101f4eb28 (ragdoll set-mode; x0 = ragdoll, x1 = params {.., u32 mode +0x10, actor +0x18}, filled by
//   FUN_7101d00040(params, actor)): in the limp modes 1 / 2 Link's character controller (*(ragdoll + 0x20)) follows the
//   ragdoll skeleton's "Skl_Root" bone, whose pose is only refreshed while the ragdoll runs. Starting far from where
//   the last ragdoll ended (or after loading: the world origin) made him jump there for a frame.
// - The animation-driven mode 4 (parasailing) does the reverse: the skeleton follows his animation. So a start far
//   from the last ragdoll is primed: mode 4 first, the real (limp) start kRagdollPrimeDelay later.
// - Mode 4 also detaches the root body from the skeleton's last slot (FUN_71007fd180(skeleton, 0)) and the limp modes
//   don't attach it again (the game's stop FUN_7100cff4dc does: FUN_71007fd180(skeleton, *(ragdoll + 0x38))). Without
//   it the camera and his standing body stayed where the button was pressed (2026-11-21), so the start job does it.
// A start within 3 m of where the last ragdoll of this Link ended needs no prime and is instant.
static const uint64_t kRagdollSetMode = 0x7001f4eb28, kRagdollParams = 0x7001d00040, kSkeletonAttachRoot = 0x70007fd180;
static bool g_ragdollPreparing;  // in mode 4 from the prime: the start must reattach the root body, a cancel must stop it
static void RagdollPrimeJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    if (!proc || !GameData::LinkPlayerComponent()) {
        strcpy(g_ragdollStatus, "Couldn't find Link's actor");
        g_ragdollUntil = g_ragdollStartAt = 0;
        return;
    }
    if (!g_ragdollUntil) return;  // cancelled before this ran
    g_ragdollPrimedProc = proc;
    g_ragdollPrimed = true;
    uint64_t rag = FindRagdollComponent(cpu, proc);
    if (!rag) { Log("ragdoll: prime couldn't find the ragdoll component"); return; }
    uint64_t params = GameCall::Scratch(cpu) + 0x300;  // clear of the stand-in node and the matrices
    memset((void*)params, 0, 0x20);
    ((float*)params)[0] = ((float*)params)[1] = 1.0f;
    uint64_t p[2] = {params, (uint64_t)proc};
    GameCall::Call(cpu, kRagdollParams, 2, p);
    uint32_t before = ReadGuest32(rag + 0x14c);
    *(uint32_t*)(params + 0x10) = 4;  // parasailing: the skeleton follows his animation
    uint64_t q[2] = {rag, params};
    GameCall::Call(cpu, kRagdollSetMode, 2, q);
    g_ragdollPreparing = true;
    Log("ragdoll: primed (mode %u -> %u, skeleton follows Link)", before, ReadGuest32(rag + 0x14c));
}

// ---------- Ragdoll launch ----------
// Launch Link = ragdoll him, then give every ragdoll body the launch velocity, the way the game hands Link's own
// velocity to the ragdoll when it starts (FUN_7101f4ef54: set-linear-velocity, guest 0x7000567750(body, vec3*, 0), on
// bodies FUN_71029c1d98(skeleton = ragdoll + 0x30, i) for i < *(skeleton + 0x58) - 1, and on the root body at
// ragdoll + 0x38). From there it's ordinary physics: a real arc with the game's gravity, tumbling and bumping into things.
// He gets up once he has been at rest for a moment. The ragdoll component is found like the abyss node finds it:
// in the controller's component list (count u32 at ctl + 0x50, list at ctl + 0x58; 5 entries live), the entry whose
// name (vfunc +0x10) is "CharacterExternalPlayerRagdoll", cast with vfunc 0 and FUN_7101bd2e5c()'s type.
static const uint64_t kRagdollType = 0x7001bd2e5c, kSkeletonBody = 0x70029c1d98, kSetLinearVelocity = 0x7000567750;
static bool g_ragdollActive;            // the start job turned it on
static double g_ragdollOnAt;            // when the start job turned it on
// Climbing (2026-11-08, user: ragdoll "doesn't work when climbing"; log: started, but 0.00 m moved): the climb state holds
// him on the wall. A plain ragdoll that hasn't moved 5 cm after 0.25 s is stopped, the game gets a B press (B lets go of
// the wall; InputPressB) and the ragdoll starts again 0.35 s later, once. On flat ground a ragdoll moves ~0.5 m by then.
static bool g_rdStuckChecked = true, g_rdIsRetry;
static double g_rdRetryAt;
static bool g_rdLaunch;                 // this ragdoll is a launch
static float g_rdVel[3];
static float g_rdPower = 25.0f;         // m/s
static std::atomic<int> g_rdPushes{0};  // velocity pushes left, one main-thread job per frame
static std::atomic<bool> g_rdPushQueued;
static double g_rdT0, g_rdLastT, g_rdRestSince;
static float g_rdLastPos[3];
static const float kRdMaxSeconds = 15.0f;
static const float g_rdLimp = 0.5f;     // seconds limp before the throw (user: "like half a sec"; no slider)
static double g_rdLaunchAt;             // when the throw happens
static bool g_rdLaunched;               // the throw has happened
// The throw is one push (2026-11-24, user: the launch "seems to twitch in the air when thrown"): with 3 pushes on 3
// frames in a row, the 2nd and 3rd reset the already tumbling ragdoll to the starting velocity.
static const int kRdPushFrames = 1;

static uint32_t ReadGuest32(uint64_t a) {
    uint32_t v = 0;
    SIZE_T got = 0;
    ReadProcessMemory(GetCurrentProcess(), (void*)a, &v, 4, &got);
    return v;
}

static uint64_t FindRagdollComponent(void* cpu, uintptr_t proc) {
    uint64_t comps = ReadGuest64(proc + 0x228), a = comps ? ReadGuest64(comps + 0x50) : 0, b = a ? ReadGuest64(a + 0x20) : 0;
    uint64_t ctl = b ? ReadGuest64(b + 0x10) : 0;
    if (!ctl) return 0;
    uint64_t list = ReadGuest64(ctl + 0x58);
    int n = (int)ReadGuest32(ctl + 0x50);
    if (!list || n <= 0 || n > 64) { Log("launch: odd component list (%d entries)", n); return 0; }
    uint64_t type = GameCall::Call(cpu, kRagdollType, 0, nullptr);
    for (int i = 0; i < n; i++) {
        uint64_t e = ReadGuest64(list + i * 8), vt = e ? ReadGuest64(e) : 0;
        if (!vt) continue;
        uint64_t name = GameCall::Call(cpu, ReadGuest64(vt + 0x10), 1, &e);
        char s[40] = {};
        SIZE_T got = 0;
        if (!name || !ReadProcessMemory(GetCurrentProcess(), (void*)name, s, sizeof s - 1, &got)) continue;
        if (strcmp(s, "CharacterExternalPlayerRagdoll")) continue;
        uint64_t args[2] = {e, type};
        return GameCall::Call(cpu, ReadGuest64(vt), 2, args);
    }
    return 0;
}

// Collects the ragdoll's bodies (skeleton bodies, then the root at ragdoll + 0x38); returns how many.
static int RagdollBodies(void* cpu, uint64_t rag, uint64_t* out, int max) {
    uint64_t skel = ReadGuest64(rag + 0x30);
    int n = skel ? (int)ReadGuest32(skel + 0x58) : 0;
    if (n < 0 || n > 128) n = 0;
    int k = 0;
    for (int i = 0; i + 1 < n && k < max - 1; i++) {
        uint64_t args[2] = {skel, (uint64_t)i};
        if (uint64_t b = GameCall::Call(cpu, kSkeletonBody, 2, args)) out[k++] = b;
    }
    if (uint64_t root = ReadGuest64(rag + 0x38)) out[k++] = root;
    return k;
}

// Moves the whole ragdoll (its bodies and Link's own) by g_rdShift with set-transform, keeping the pose: the fix for
// a ragdoll that started at the world origin (the bodies' +0x98 matrices read near Link before the start, so placing
// them beforehand didn't help; once it runs they hold the real, wrong positions).
static bool g_rdShiftDone;
static float g_rdShift[3];
static void RagdollShiftJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    uint64_t rag = proc ? FindRagdollComponent(cpu, proc) : 0;
    uint64_t bodies[136];
    int n = rag ? RagdollBodies(cpu, rag, bodies, 128) : 0;
    n += GameData::LinkBodies(bodies + n, 8);
    uint64_t mtx = GameCall::Scratch(cpu) + 0x200;
    float wrong[3] = {g_ragdollPos0[0] - g_rdShift[0], g_ragdollPos0[1] - g_rdShift[1], g_ragdollPos0[2] - g_rdShift[2]};
    int moved = 0, skipped = 0;
    for (int i = 0; i < n; i++) {
        float m[12];
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
        float dx = m[3] - wrong[0], dy = m[7] - wrong[1], dz = m[11] - wrong[2];
        if (dx * dx + dy * dy + dz * dz > 100.0f * 100.0f) { skipped++; continue; }  // not where he ended up: leave it
        m[3] += g_rdShift[0]; m[7] += g_rdShift[1]; m[11] += g_rdShift[2];
        memcpy((void*)mtx, m, sizeof m);
        uint64_t args[2] = {bodies[i], mtx};
        GameCall::Call(cpu, 0x700025a450, 2, args);  // set-transform
        moved++;
    }
    Log("ragdoll: moved %d bodies back by (%.1f, %.1f, %.1f), %d left alone", moved, g_rdShift[0], g_rdShift[1], g_rdShift[2], skipped);
}

// Sets every ragdoll body's linear velocity; returns how many.
static int PushRagdoll(void* cpu, uintptr_t proc) {
    uint64_t rag = FindRagdollComponent(cpu, proc);
    if (!rag) return 0;
    uint64_t skel = ReadGuest64(rag + 0x30);
    int n = skel ? (int)ReadGuest32(skel + 0x58) : 0;
    if (n < 0 || n > 128) n = 0;
    uint64_t vec = GameCall::Scratch(cpu) + 0x200;  // clear of the stand-in node
    memcpy((void*)vec, g_rdVel, sizeof g_rdVel);
    int done = 0;
    auto set = [&](uint64_t body) {
        if (!body) return;
        uint64_t args[3] = {body, vec, 0};
        GameCall::Call(cpu, kSetLinearVelocity, 3, args);
        done++;
    };
    for (int i = 0; i + 1 < n; i++) {
        uint64_t args[2] = {skel, (uint64_t)i};
        set(GameCall::Call(cpu, kSkeletonBody, 2, args));
    }
    set(ReadGuest64(rag + 0x38));
    return done;
}

// Invincibility the way the AI node OneShotLifeSetInvincible (execute FUN_71025403ec) sets it: life component =
// *(*(actor + 0x228) + 0x2f8) (FUN_71004f8d78); invincibility is a set of named flags, murmur3 of the name
// (FUN_71007d4310(name, 0)), kept at life + 0x1890 (data) / +0x1898 (capacity) / +0x189c (start) / +0x18a0 (count);
// FUN_7100b2b0e8(life, on, &hash) adds or removes one ("no damage reaction" variant; FUN_71004ed568 is the one with
// reactions) and turns the actor's invincibility on while any flag is set. The launch sets its own flag while Link
// flies and for kInvAfter seconds after, instead of the old yellow-heart guard.
static const uint64_t kSetInvincibleNoReaction = 0x7000b2b0e8;
static const double kInvAfter = 3.0;
static bool g_invOn;
static double g_invOffAt;  // when to take the flag off, 0 = not scheduled

// Adds or removes one named invincibility flag on Link's life component (game thread). Flags are independent, so the
// launch ("ModMenuLaunch") and god mode ("ModMenuGodMode") don't undo each other.
static bool SetInvincibleFlag(void* cpu, uintptr_t proc, const char* name, bool on) {
    uint64_t comps = ReadGuest64(proc + 0x228), life = comps ? ReadGuest64(comps + 0x2f8) : 0;
    if (!life) { Log("invincible: no life component on Link"); return false; }
    uint64_t h = GameCall::Scratch(cpu) + 0x300;
    *(uint32_t*)h = GameData::Hash(name);
    uint64_t args[3] = {life, on ? 1ull : 0ull, h};
    GameCall::Call(cpu, kSetInvincibleNoReaction, 3, args);
    Log("invincible: %s %s (%d flags set)", name, on ? "on" : "off", (int)ReadGuest32(life + 0x18a0));
    return true;
}

static bool SetLaunchInvincible(void* cpu, uintptr_t proc, bool on) {
    if (!SetInvincibleFlag(cpu, proc, "ModMenuLaunch", on)) return false;
    g_invOn = on;
    return true;
}

// ---------- God mode ----------
// Cheats -> Hearts -> God mode: Link's own invincibility flag "ModMenuGodMode" (no damage, no hit reaction) while
// ticked. Re-applied when Link's actor changes (loading a save makes a new one). The job runs on the game's main
// thread; it shares one job slot with the ragdoll / spawn jobs, so a queued request that never ran is retried after 1 s.
static uintptr_t g_godProc;        // the actor the flag is on, 0 = off
static std::atomic<bool> g_godJobQueued;
static double g_godQueuedAt;

static void GodModeJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    bool want = g_godMode;
    if (proc && SetInvincibleFlag(cpu, proc, "ModMenuGodMode", want)) g_godProc = want ? proc : 0;
    g_godJobQueued = false;
}

// Loaded = Link is in the world and the game has had no pause request for kSettledAfter seconds (2026-11-21, user: god
// mode restored at start "didn't work till i reapplied it"). The 19:33 log had it switched on at 19:33:14 while the
// loading pauses were still active (ec94b0f4, then 33d6ecce, 5cf23aab, none from 19:33:17.7): the end of loading reset
// his invincibility without emptying the flag list, so the menu thought it was still on. Remembered cheats and god
// mode on a new Link (after loading a save) wait for this.
static const double kSettledAfter = 1.5;
static bool GameSettled() {
    static double calmSince;
    double now = NowSeconds();
    float p[3];
    if (!GameData::LinkPos(p) || GameData::PauseActive(0)) { calmSince = 0; return false; }
    if (!calmSince) calmSince = now;
    return now - calmSince >= kSettledAfter;
}

static void TickGodMode() {
    if (!g_godMode && !g_godProc) return;
    uintptr_t proc = GameData::LinkProc();
    // Turning it on for a new Link waits until loading has finished; turning it off never waits.
    bool need = g_godMode ? (proc && g_godProc != proc && GameSettled()) : g_godProc != 0;
    if (g_godJobQueued && NowSeconds() - g_godQueuedAt > 1.0) g_godJobQueued = false;  // lost in the shared slot
    if (need && !g_godJobQueued.exchange(true)) {
        g_godQueuedAt = NowSeconds();
        GameCall::RunOnMainThread(GodModeJob);
    }
}

// ---------- Fly / noclip ----------
// Cheats -> Movement -> Fly, built from what the game's own launch event does (ExecuteEventPlayerLaunch):
// FUN_7101cffe30(actor) switches the gravity of Link's character controller off (FUN_7101cfff50 back
// on), player + 0xadc |= 0x800 lifts the speed cap, and FUN_710083e58c(speed / 30, player, unit dir) hands the
// controller a move direction and speed each frame, so he flies through the physics and still bumps into things.
// Noclip instead holds the controller still and moves his rigid bodies with set-transform (guest 0x700025a450, as
// Teleport does), through walls and terrain. Left stick (or WASD) steers relative to the camera, right trigger /
// Space rises, left trigger / Ctrl sinks, the sprint button (or Shift) triple speed. His own controls are blocked
// while flying (the camera stays free). Gravity on/off runs on the main thread; the per-frame move on any game thread.
static const uint64_t kCtlGravityOff = 0x7001cffe30, kCtlGravityOn = 0x7001cfff50, kPlayerMove = 0x700083e58c,
                      kPlayerStop = 0x7001bcc5f8;
static uintptr_t g_flyProc;          // the actor whose gravity is off
// Noclip is the first version (the user preferred it): bodies moved with set-transform. Tried and removed:
// moving through the controller with the main body in the launch event's motion mode 0x10, and Ascend's
// "pass through" bits (component +0x298 -> +0x1c |= 0x400, player + 0xae4 |= 0x100). Combined with set-transform
// movement those crashed the game's actor update (access violation in f_70008b53b0 / f_70007d6198).
static float g_flyVel[3];            // wanted velocity, m/s, worked out on the render thread each frame
static std::atomic<bool> g_flyModeQueued, g_flyMoveQueued;
static double g_flyModeQueuedAt, g_flyMoveLastT;
static double g_flyOffAt;  // when Fly was turned off: a second fall reset follows 0.2 s later

static void FlyModeJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc(), player = GameData::LinkPlayerComponent();
    if (proc && player) {
        if (g_fly && (!g_flyOn || g_flyProc != proc)) {
            uint64_t a[1] = {proc};
            GameCall::Call(cpu, kCtlGravityOff, 1, a);
            *(uint32_t*)(player + 0xadc) |= 0x800u;
            g_flyProc = proc;
            g_flyMoveLastT = NowSeconds();
            g_flyOn = true;
            Log("fly: on");
        }
        if (!g_fly && g_flyOn) {
            if (g_flyProc == proc) {
                uint64_t a[1] = {proc};
                GameCall::Call(cpu, kCtlGravityOn, 1, a);
                *(uint32_t*)(player + 0xadc) &= ~0x800u;
                uint64_t p[1] = {player};
                GameCall::CallF(cpu, kPlayerStop, 0.0f, 1, p);
                // Measure any fall from here, not from wherever he was flying (user: releasing fly high up, then close to
                // the ground, still did a lot of fall damage). Again 0.2 s later from TickFly (g_flyOffAt).
                *(volatile uint8_t*)(player + kFallResetByte) |= kFallResetBit;
                g_flyOffAt = NowSeconds();
            }
            g_flyOn = false;
            g_flyProc = 0;
            Log("fly: off");
        }
    }
    g_flyModeQueued = false;
}

static void FlyMoveJob(void* cpu) {
    uintptr_t player = GameData::LinkPlayerComponent();
    if (!g_flyOn || !player) { g_flyMoveQueued = false; return; }
    double now = NowSeconds();
    float dt = (float)std::min(now - g_flyMoveLastT, 0.1);
    g_flyMoveLastT = now;
    float v[3] = {g_flyVel[0], g_flyVel[1], g_flyVel[2]};
    float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    uint64_t scratch = GameCall::Scratch(cpu);
    float dir[3] = {0, 1, 0};
    if (speed > 0.01f && !g_noclip) { dir[0] = v[0] / speed; dir[1] = v[1] / speed; dir[2] = v[2] / speed; }
    memcpy((void*)scratch, dir, sizeof dir);
    // The move setter caps the speed at 1.852 x 30 = 55.6 m/s (DAT_7102d020e0) unless player + 0xadd bit 3
    // (0xadc |= 0x800) is set, and the game clears that bit every frame outside the launch event (read live: clear
    // while flying, user: "can't move faster than 60"), so it's set again right before each call.
    *(uint32_t*)(player + 0xadc) |= 0x800u;
    uint64_t args[2] = {player, scratch};
    // Noclip: the controller holds still and his rigid bodies are moved directly with set-transform, as Teleport
    // does, which glides through anything (the camera, which follows the controller, can lag at thick walls).
    GameCall::CallF(cpu, kPlayerMove, g_noclip ? 0.0f : speed / 30.0f, 2, args);
    if (g_noclip && speed > 0.01f) {
        float cur[3];
        uint64_t bodies[8];
        int n = GameData::LinkPos(cur) ? GameData::LinkBodies(bodies, 8) : 0;
        float target[3] = {cur[0] + v[0] * dt, cur[1] + v[1] * dt, cur[2] + v[2] * dt};
        uint64_t mtx = scratch + 0x40;
        for (int i = 0; i < n; i++) {
            float m[12];
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
            m[3] = target[0]; m[7] = target[1]; m[11] = target[2];
            memcpy((void*)mtx, m, sizeof m);
            uint64_t t[2] = {bodies[i], mtx};
            GameCall::Call(cpu, 0x700025a450, 2, t);  // set-transform
        }
    }
    g_flyMoveQueued = false;
}

// Unsticking (2026-11-08; user: with Fly on he "likes to get stuck to objects, mainly the ground"): touching the
// ground, his character controller counts him as standing and keeps him on the surface, so the move setter only slides
// him along it. TickFly compares how far he really moved (every 0.1 s) with how far he was asked to; under a third of
// it twice in a row (asked >= 3 m/s, not noclip) queues this main-thread job, which lifts all his rigid bodies with
// set-transform (as Teleport / noclip do) by 1 m up plus 0.5 m along the flight direction, 2 m / 4 m if he's still
// stuck within a second, and calls the controller's gravity-off again (it also clears its ground flags). The first
// version pushed him up through the player velocity setter instead: the log showed it firing dozens of times with
// him still at 0.0 m/s (the per-frame move call overrides that velocity).
static std::atomic<bool> g_flyUnstickQueued;
static std::atomic<int> g_flyUnstickFrames{0};
static float g_flyUnstickLift[3];

static void FlyUnstickJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc(), player = GameData::LinkPlayerComponent();
    if (g_flyOn && proc && player && proc == g_flyProc && g_flyUnstickFrames > 0) {
        g_flyUnstickFrames = 0;
        uint64_t a[1] = {proc};
        GameCall::Call(cpu, kCtlGravityOff, 1, a);
        float cur[3];
        uint64_t bodies[8];
        int n = GameData::LinkPos(cur) ? GameData::LinkBodies(bodies, 8) : 0;
        uint64_t mtx = GameCall::Scratch(cpu) + 0x80;
        for (int i = 0; i < n; i++) {
            float m[12];
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[i] + 0x98), m, sizeof m, &got)) continue;
            m[3] = cur[0] + g_flyUnstickLift[0]; m[7] = cur[1] + g_flyUnstickLift[1]; m[11] = cur[2] + g_flyUnstickLift[2];
            memcpy((void*)mtx, m, sizeof m);
            uint64_t t[2] = {bodies[i], mtx};
            GameCall::Call(cpu, 0x700025a450, 2, t);  // set-transform
        }
    } else {
        g_flyUnstickFrames = 0;  // fly ended or Link changed: drop it
    }
    g_flyUnstickQueued = false;
}

static void CheckFlyStuck(double now) {
    static float last[3];
    static double lastT, lastUnstick;
    static int slow, level;
    float p[3];
    if (!g_flyOn || g_noclip || !GameData::LinkPos(p)) { lastT = 0; slow = 0; return; }
    if (!lastT) { memcpy(last, p, sizeof p); lastT = now; return; }
    double dt = now - lastT;
    if (dt < 0.1) return;
    float asked = sqrtf(g_flyVel[0] * g_flyVel[0] + g_flyVel[1] * g_flyVel[1] + g_flyVel[2] * g_flyVel[2]);
    float dx = p[0] - last[0], dy = p[1] - last[1], dz = p[2] - last[2];
    float moved = sqrtf(dx * dx + dy * dy + dz * dz) / (float)dt;
    memcpy(last, p, sizeof p);
    lastT = now;
    if (now - lastUnstick > 1.0) level = 0;  // free for a second: start again from the small hop
    if (dt > 0.5 || asked < 3.0f || moved >= asked / 3.0f) { slow = 0; return; }
    if (++slow < 2 || now - lastUnstick < 0.25 || g_flyUnstickFrames > 0) return;
    slow = 0;
    lastUnstick = now;
    float up = level >= 2 ? 4.0f : level == 1 ? 2.0f : 1.0f;
    level = std::min(level + 1, 2);
    float h = sqrtf(g_flyVel[0] * g_flyVel[0] + g_flyVel[2] * g_flyVel[2]);
    g_flyUnstickLift[0] = h > 0.1f ? g_flyVel[0] / h * 0.5f : 0.0f;
    g_flyUnstickLift[1] = up;
    g_flyUnstickLift[2] = h > 0.1f ? g_flyVel[2] / h * 0.5f : 0.0f;
    Log("fly: stuck (moving %.1f of %.1f m/s), lifting %.0f m", moved, asked, up);
    g_flyUnstickFrames = 1;
}

static void TickFly() {
    double now = NowSeconds();
    CheckFlyStuck(now);
    if (g_flyOffAt && now - g_flyOffAt > 0.2) {
        g_flyOffAt = 0;
        GameCall::RunOnMainThread(FallResetJob);
    }
    if (g_flyUnstickFrames > 0 && !g_flyUnstickQueued.exchange(true)) GameCall::RunOnMainThread(FlyUnstickJob);
    // Death ends flying (user request): with Fly still ticked it was re-applied to the respawned Link (a new actor).
    // Hearts at 0 unticks Fly and Noclip; the mode job then turns his gravity back on.
    if (g_fly || g_flyOn) {
        int32_t* life = GameData::PlayerInt(kLife);
        if (life && *life <= 0 && (g_fly || g_noclip)) {
            g_fly = g_noclip = false;
            Log("fly: Link died, Fly and Noclip off");
        }
    }
    // Gravity off when Fly is ticked (again for a new Link after loading a save), back on when it's unticked.
    uintptr_t proc = g_fly || g_flyOn ? GameData::LinkProc() : 0;
    bool need = g_fly ? (proc && (!g_flyOn || g_flyProc != proc)) : g_flyOn;
    if (g_flyModeQueued && now - g_flyModeQueuedAt > 1.0) g_flyModeQueued = false;  // lost in the shared job slot
    if (need && !g_flyModeQueued.exchange(true)) {
        g_flyModeQueuedAt = now;
        GameCall::RunOnMainThread(FlyModeJob);
    }
    // Ragdoll: only while he's limp (g_ragdollActive; the start job also blocks in the same game frame), so he keeps
    // running through the prime and the game hands his real speed to the ragdoll.
    InputSetGameBlocked(g_ragdollActive || g_flyOn || g_rwActive);
    if (!g_flyOn) return;

    // The wanted velocity: stick relative to the camera (forward = camera -> Link, flattened), triggers up / down.
    // Looking straight up or down, or flying backwards into a camera that lags behind, puts the camera almost directly
    // over / under him: the flattened direction shrinks to nothing and he stopped (user report). So the last forward
    // from a clear view (camera at least 1.5 m away sideways) is kept and used until there's a clear one again.
    static float lastFx = 0, lastFz = 1;
    float sx, sy, cur[3], cam[3];
    InputMoveStick(&sx, &sy);
    float speed = g_flySpeed * (InputSprintHeld() ? 3.0f : 1.0f);
    float v[3] = {0, InputFlyVertical() * speed, 0};
    float tilt = sqrtf(sx * sx + sy * sy);
    // Camera heading = camera position object -> Link, flattened (kept from the last clear view, camera >= 1.5 m away
    // sideways). It only seeds the heading lock below, which is what keeps flight straight. (Reading the camera's view
    // matrix instead was tried: its shape-based finder found nothing on port 0.3.10 and rescanned the heap every 8 s.)
    if (GameData::LinkPos(cur) && GameData::CameraPos(cam)) {
        float fx = cur[0] - cam[0], fz = cur[2] - cam[2], flen = sqrtf(fx * fx + fz * fz);
        if (flen > 1.5f) { lastFx = fx / flen; lastFz = fz / flen; }
    }
    // Heading lock (user: "the camera is slower than him, so he gets behind it and the game reads that as forward,
    // putting him in a loop"): the game camera chases Link, so taking "forward" from it every frame feeds his own
    // movement back into his direction. Pushing the stick from neutral takes the camera's heading once; while it stays
    // held, the heading only turns with the right stick (kFlyTurnRate at full tilt, the way the camera turns too);
    // letting go re-syncs to the camera.
    static const float kFlyTurnRate = 2.5f;  // rad/s
    static bool holding;
    static float headFx = 0, headFz = 1;
    static double lastTurnT;
    double turnDt = std::min(now - lastTurnT, 0.1);
    lastTurnT = now;
    if (tilt <= 0.15f) {
        holding = false;
    } else if (!holding) {
        holding = true;
        headFx = lastFx; headFz = lastFz;
    } else {
        float rsx = InputRawAxis(2) / 32767.0f;  // right stick x as the game reads it (0 while the menu is open)
        if (fabsf(rsx) > 0.2f) {
            float a = (rsx - (rsx > 0 ? 0.2f : -0.2f)) / 0.8f * kFlyTurnRate * (float)turnDt;
            float c = cosf(a), s = sinf(a), rx = -headFz, rz = headFx;  // turn toward "right" for a positive stick
            float nx = headFx * c + rx * s, nz = headFz * c + rz * s, nl = sqrtf(nx * nx + nz * nz);
            headFx = nx / nl; headFz = nz / nl;
        }
    }
    if (tilt > 0.15f) {
        float fx = headFx, fz = headFz;
        float rx = -fz, rz = fx;  // heading's right
        float dx = fx * -sy + rx * sx, dz = fz * -sy + rz * sx, dlen = sqrtf(dx * dx + dz * dz);
        if (dlen > 0.001f) {
            float s = speed * std::min(tilt, 1.0f) / dlen;
            v[0] = dx * s;
            v[2] = dz * s;
        }
    }
    memcpy(g_flyVel, v, sizeof v);

    // Hovering (no input, e.g. with the menu open): one "stop" is enough, the controller keeps it. Not queueing more
    // leaves the shared game-thread job slot free for Teleport.
    static bool sentStop;
    bool still = fabsf(v[0]) + fabsf(v[1]) + fabsf(v[2]) < 0.01f;
    if (still && sentStop) return;
    sentStop = still;
    if (!g_flyMoveQueued.exchange(true)) GameCall::RunOnMainThread(FlyMoveJob);
}

static void InvincibleOffJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    if (proc && g_invOn) SetLaunchInvincible(cpu, proc, false);
}

static void RagdollPushJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    int n = proc ? PushRagdoll(cpu, proc) : 0;
    if (g_rdPushes == kRdPushFrames) {
        Log("launch: ragdoll launch, %d bodies at (%.1f, %.1f, %.1f) m/s", n, g_rdVel[0], g_rdVel[1], g_rdVel[2]);
        if (!n) strcpy(g_launchStatus, "Couldn't find the ragdoll's bodies");
    }
    if (!n) g_rdPushes = 0;
    else g_rdPushes--;
    g_rdPushQueued = false;
}

// Repeated bouncing while he lay on the ground (2026-11-12, user): his standing body (the character controller's main
// body) stayed solid and kept its gravity, so it shoved the limp bodies. The game's own abyss ragdoll (node update
// FUN_71022dd110 when it goes limp, leave FUN_71022dd5a0) turns both off and back on: controller gravity
// FUN_7101cffe30 / FUN_7101cfff50(actor) (also its collision shape, vfunc +0x60(0/1), and the ground flags), and
// FUN_71003cd100(main body = **(ctl + 0x18), 1 / 0), which sets / clears bit 0 of the body's pending flags.
static const uint64_t kBodyFlag0 = 0x70003cd100;
static void RagdollStandingBody(void* cpu, uintptr_t proc, bool on) {
    uint64_t a[1] = {proc};
    GameCall::Call(cpu, on ? kCtlGravityOn : kCtlGravityOff, 1, a);
    uint64_t body[1];
    if (GameData::LinkBodies(body, 1) == 1) {
        uint64_t b[2] = {body[0], on ? 0ull : 1ull};
        GameCall::Call(cpu, kBodyFlag0, 2, b);
    }
}

// Plain ragdoll (2026-11-24, user: "link just ragdolling, no adding to his momentum, no jittering no teleporting"):
// the game's own start (abyss node start: mode 2, which hands his velocity to the ragdoll itself, FUN_7101f4ef54),
// after the mode-4 prime (RagdollPrimeJob, always) and with the root body attached again. Removed: warping the bodies
// onto him (PlaceRagdollOnLink: mirror jumps, lost momentum), the menu's own momentum pushes, the instant start near
// the last ragdoll. Controls stay live until he's limp, then go off in the same game frame.
static void RagdollStartJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    if (!proc || !GameData::LinkPlayerComponent()) { strcpy(g_ragdollStatus, "Couldn't find Link's actor"); g_ragdollUntil = 0; return; }
    float at[3];
    if (GameData::LinkPos(at)) memcpy(g_ragdollPos0, at, sizeof at);  // where he is right now, before going limp
    uint64_t node = FakeNode(cpu, proc);
    uint64_t a[1] = {node};
    GameCall::Call(cpu, kRagdollStart, 1, a);
    bool on = *(uint8_t*)(node + 0xfc) != 0;
    // Controls off in the same game frame he goes limp (2026-11-22, user: "now he seems to enter the crouch
    // animation"): TickFly (render thread) only blocks them a frame later, and stick / button input reaching a limp
    // Link plays crouch / attack animations. Set active first so TickFly doesn't unblock in between.
    if (on) {
        g_ragdollActive = true;
        InputSetGameBlocked(true);
    }
    if (g_ragdollPreparing) {  // from the prime's mode 4: attach the root body again, as the game's stop would
        g_ragdollPreparing = false;
        uint64_t rag = FindRagdollComponent(cpu, proc);
        uint64_t skel = rag ? ReadGuest64(rag + 0x30) : 0, root = rag ? ReadGuest64(rag + 0x38) : 0;
        if (skel && root) {
            uint64_t args[2] = {skel, root};
            GameCall::Call(cpu, kSkeletonAttachRoot, 2, args);
        }
        Log("ragdoll: root body %s", skel && root ? "attached again" : "NOT attached (no skeleton / root)");
    }
    if (on) RagdollStandingBody(cpu, proc, false);  // as the game's abyss node does when he goes limp
    g_ragdollActive = on;
    g_ragdollOnAt = NowSeconds();
    g_rdStuckChecked = false;
    if (on && g_rdLaunch) {  // limp first; TickRagdoll throws him at g_rdLaunchAt
        g_invOffAt = 0;
        if (!SetLaunchInvincible(cpu, proc, true)) strcpy(g_launchStatus, "Couldn't make him invincible");
        g_rdLaunched = false;
        g_rdLaunchAt = NowSeconds() + g_rdLimp;
        g_rdRestSince = 0;
    }
    g_ragdollLogStep = 1;
    g_rdShiftDone = false;
    snprintf(g_ragdollStatus, sizeof g_ragdollStatus, on ? "Ragdoll!" : "The ragdoll didn't start");
    Log("ragdoll: start called, active byte %d", on ? 1 : 0);
    if (!on) g_ragdollUntil = 0;
}

static void RagdollStopJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc();
    if (proc) {
        uint64_t node = FakeNode(cpu, proc);
        *(uint8_t*)(node + 0xfc) = 1;
        uint64_t a[1] = {node};
        GameCall::Call(cpu, kRagdollStop, 1, a);
        RagdollStandingBody(cpu, proc, true);
    }
    strcpy(g_ragdollStatus, "Back on his feet");
    Log("ragdoll: stop called");
    g_ragdollPreparing = false;
    g_ragdollActive = false;
    g_ragdollStopPending = false;
}

static void StartRagdoll() {
    if (g_ragdollUntil || g_ragdollStopPending) return;
    if (g_flyOn || g_fly) { strcpy(g_ragdollStatus, "Turn Fly off first"); return; }
    g_ragdollActive = false;
    if (!GameData::LinkPlayerComponent()) { strcpy(g_ragdollStatus, "Looking for Link... press again in a moment"); return; }
    GameData::LinkPos(g_ragdollPos0);
    strcpy(g_ragdollStatus, "Going limp...");
    g_ragdollPrimed = false;  // every start: mode-4 prime first (no teleport), the limp start kRagdollPrimeDelay later
    g_ragdollStartAt = NowSeconds() + kRagdollPrimeDelay;
    g_ragdollUntil = g_ragdollStartAt + g_ragdollSeconds;
    GameCall::RunOnMainThread(RagdollPrimeJob);
}

static void StopRagdoll() {
    if (!g_ragdollUntil) return;
    g_ragdollUntil = 0;
    if (g_ragdollStartAt) {  // only primed so far: take the ragdoll out of the prime's mode 4 again
        g_ragdollStartAt = 0;
        strcpy(g_ragdollStatus, "");
        if (g_ragdollPreparing) { g_ragdollStopPending = true; GameCall::RunOnMainThread(RagdollStopJob); }
        return;
    }
    g_ragdollStopPending = true;
    GameCall::RunOnMainThread(RagdollStopJob);
}

// Whistle keybind (2026-11-08, built, untested): with the option on, a press of the whistle button (D-pad Down) starts
// the ragdoll, or ends it while he's ragdolled. While the option is on the game never sees D-pad Down (no whistling;
// InputSetWhistleHidden).
static bool g_ragdollWhistle;

// When a button may end a plain ragdoll (2026-11-08, built, untested; user: stay limp "till he's landed and stable and
// you press a button", but still glide "if falling"): while falling (down faster than 4 m/s, glider), or once he has
// moved under 1 m/s for 0.5 s (landed and still). Not while he tumbles or rolls along the ground. Sampled every 0.1 s
// from Link's main body position. "Get up" in the menu always works.
static float g_rdmLast[3];
static double g_rdmLastT, g_rdmStillSince;
static float g_rdmVy;

// "Landed" = he hasn't gone anywhere over the last 0.5 s: the last 6 samples (0.1 s apart) all lie within kRdSettled
// of their average (2026-11-24, user: a ragdoll wobbling back and forth on the ground "prevent[ed] me from standing back
// up", because the old rule wanted under 1 m/s between every two samples).
static const float kRdSettled = 0.35f;  // m
static float g_rdmHist[6][3];
static int g_rdmCount;

static void TrackRagdollMotion(double now) {
    if (!g_ragdollActive) { g_rdmLastT = 0; g_rdmStillSince = 0; g_rdmVy = 0; g_rdmCount = 0; return; }
    float p[3];
    if (!GameData::LinkPos(p)) return;
    if (!g_rdmLastT) { memcpy(g_rdmLast, p, sizeof p); g_rdmLastT = now; return; }
    double dt = now - g_rdmLastT;
    if (dt < 0.1) return;
    g_rdmVy = (p[1] - g_rdmLast[1]) / (float)dt;
    memmove(g_rdmHist[1], g_rdmHist[0], sizeof g_rdmHist - sizeof g_rdmHist[0]);
    memcpy(g_rdmHist[0], p, sizeof p);
    if (g_rdmCount < 6) g_rdmCount++;
    bool settled = false;
    if (g_rdmCount == 6) {
        float avg[3] = {};
        for (auto& h : g_rdmHist) for (int i = 0; i < 3; i++) avg[i] += h[i] / 6.0f;
        settled = true;
        for (auto& h : g_rdmHist) {
            float dx = h[0] - avg[0], dy = h[1] - avg[1], dz = h[2] - avg[2];
            if (dx * dx + dy * dy + dz * dz > kRdSettled * kRdSettled) { settled = false; break; }
        }
    }
    if (settled) { if (!g_rdmStillSince) g_rdmStillSince = now; }
    else g_rdmStillSince = 0;
    memcpy(g_rdmLast, p, sizeof p);
    g_rdmLastT = now;
}

static bool RagdollMayGetUp(double now) {
    (void)now;  // the settle window (6 samples, 0.5 s) is already the wait
    return g_rdmVy < -4.0f || g_rdmStillSince != 0;
}

static void TickRagdoll() {
    double now = NowSeconds();
    TrackRagdollMotion(now);
    // Keybind on: the game doesn't see the whistle during play. In the game's own menus (inventory, map, pause screen;
    // any PauseMgr request) D-pad Down is navigation, so it goes to the game there and doesn't ragdoll (user report:
    // with it hidden, the inventory couldn't move down).
    bool paused = g_ragdollWhistle && GameData::PauseActive(0);
    InputSetWhistleHidden(g_ragdollWhistle && !paused);
    static bool whistleWas = true;
    bool whistle = InputWhistleDown();  // a press held over from a game menu doesn't count once it closes
    if (g_ragdollWhistle && !paused && whistle && !whistleWas) {
        if (!g_ragdollUntil) StartRagdoll();
        else if (g_rdLaunch || !g_ragdollActive || RagdollMayGetUp(now)) StopRagdoll();
        else strcpy(g_ragdollStatus, "Wait until he's falling or has landed");
    }
    whistleWas = whistle;
    if (g_ragdollActive && !g_rdLaunch && !g_ragdollStopPending && !g_rdStuckChecked && now - g_ragdollOnAt > 0.25) {
        g_rdStuckChecked = true;
        float p[3];
        if (GameData::LinkPos(p)) {
            float dx = p[0] - g_ragdollPos0[0], dy = p[1] - g_ragdollPos0[1], dz = p[2] - g_ragdollPos0[2];
            float d = sqrtf(dx * dx + dy * dy + dz * dz);
            if (d < 0.05f && !g_rdIsRetry) {
                Log("ragdoll: didn't move (%.2f m; climbing?), letting go with B and trying again", d);
                g_rdIsRetry = true;
                StopRagdoll();
                InputPressB(150);
                g_rdRetryAt = now + 0.35;
            } else {
                if (d < 0.05f) Log("ragdoll: still didn't move after letting go (%.2f m)", d);
                g_rdIsRetry = false;
            }
        }
    }
    if (g_rdRetryAt && now >= g_rdRetryAt && !g_ragdollStopPending) {
        g_rdRetryAt = 0;
        StartRagdoll();
    }
    if (g_ragdollStartAt && now >= g_ragdollStartAt && g_ragdollPrimed) {
        g_ragdollStartAt = 0;
        GameData::LinkPos(g_ragdollPos0);
        GameCall::RunOnMainThread(RagdollStartJob);
    }
    // Log how far Link is from where he started, a few frames and half a second into the ragdoll (teleport check).
    // If he jumped more than 50 m (the first ragdoll after loading takes over from bodies left at the world origin;
    // 2026-11-12 log: 1999 m, to (0, -0.3, 0), even after priming), the whole ragdoll is moved back by that much.
    if (g_ragdollLogStep >= 1 && g_ragdollLogStep <= 31) {
        float p[3];
        if (GameData::LinkPos(p)) {
            float d[3] = {g_ragdollPos0[0] - p[0], g_ragdollPos0[1] - p[1], g_ragdollPos0[2] - p[2]};
            float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (g_ragdollLogStep == 4 || g_ragdollLogStep == 31)
                Log("ragdoll: frame %d, %.2f m from the start (%.1f, %.1f, %.1f)", g_ragdollLogStep, dist, p[0], p[1], p[2]);
            // Smaller jumps too (2026-11-12, user: "link seem to bounce when ragdolled"): the log had starts popping
            // him 7-20 m (to where the last ragdoll ended) and sliding back over the next frames. A real ragdoll moves
            // under 0.5 m in its first 4 frames, so 4 m there means the same stale-bodies problem.
            // Since PlaceRagdollOnLink this is only a safety net, for big jumps: the 4 m rule fired on fast falls too
            // (2026-11-12 log: skydiving starts "jumped 7 m" / "149 m" and were moved back up).
            bool jumped = dist > 50.0f && g_ragdollLogStep <= 6;
            if (jumped && g_ragdollActive && !g_rdShiftDone) {
                g_rdShiftDone = true;
                memcpy(g_rdShift, d, sizeof d);
                Log("ragdoll: jumped %.0f m at frame %d, moving him back", dist, g_ragdollLogStep);
                GameCall::RunOnMainThread(RagdollShiftJob);
            }
        }
        g_ragdollLogStep++;
    }
    // A face button / Space pressed while ragdolled (not held from before) ends the ragdoll at once, in the air too,
    // and gives control back, so he can open the paraglider. Launch: only once the throw has happened; plain Ragdoll:
    // 0.3 s after it started. The game reads buttons as held or not, so a button still held when its input comes back
    // counts as a fresh press (glider straight away); otherwise press again.
    static bool wasDown = true;
    bool down = InputFaceButtonDown();
    if (g_ragdollActive && !g_ragdollStopPending && down && !wasDown) {
        if (g_rdLaunch && g_rdLaunched && now - g_rdT0 > 0.3) {
            Log("launch: the player took over after %.1f s", now - g_rdT0);
            g_rdLaunch = false;
            g_invOffAt = now + kInvAfter;
            strcpy(g_launchStatus, "Glide!");
            StopRagdoll();
        } else if (!g_rdLaunch && now - g_ragdollOnAt > 0.3) {
            if (RagdollMayGetUp(now)) {
                Log("ragdoll: the player took over after %.1f s (%s)", now - g_ragdollOnAt, g_rdmVy < -4.0f ? "falling" : "landed");
                StopRagdoll();
            } else {
                strcpy(g_ragdollStatus, "Wait until he's falling or has landed");
            }
        }
    }
    wasDown = down;
    // Launch: limp for g_rdLimp, then the throw (pushed on kRdPushFrames frames), then get up once he has been at rest
    // (under 1.5 m/s) for 0.8 s.
    if (g_rdLaunch && g_ragdollActive && !g_rdLaunched && now >= g_rdLaunchAt) {
        g_rdLaunched = true;
        g_rdPushes = kRdPushFrames;
        g_rdT0 = g_rdLastT = now;
        GameData::LinkPos(g_rdLastPos);
    }
    if (g_rdLaunch && g_ragdollActive && g_rdLaunched) {
        if (g_rdPushes > 0 && !g_rdPushQueued.exchange(true)) GameCall::RunOnMainThread(RagdollPushJob);
        float p[3];
        double dt = now - g_rdLastT;
        if (dt >= 0.1 && GameData::LinkPos(p)) {
            float dx = p[0] - g_rdLastPos[0], dy = p[1] - g_rdLastPos[1], dz = p[2] - g_rdLastPos[2];
            float speed = sqrtf(dx * dx + dy * dy + dz * dz) / (float)dt;
            memcpy(g_rdLastPos, p, sizeof p);
            g_rdLastT = now;
            if (now - g_rdT0 > 0.8 && speed < 1.5f) {
                if (!g_rdRestSince) g_rdRestSince = now;
            } else {
                g_rdRestSince = 0;
            }
        }
        if ((g_rdRestSince && now - g_rdRestSince > 0.8) || now - g_rdT0 > kRdMaxSeconds) {
            Log("launch: landed after %.1f s", now - g_rdT0);
            g_rdLaunch = false;
            g_invOffAt = now + kInvAfter;
            strcpy(g_launchStatus, "Wheee!");
            StopRagdoll();
        }
    }
    if (g_ragdollUntil && !g_ragdollStartAt && now >= g_ragdollUntil) StopRagdoll();
    if (!g_ragdollUntil && g_rdLaunch) {  // got up early ("Get up") or failed
        g_rdLaunch = false;
        g_invOffAt = now + kInvAfter;
    }
    // Invincibility off kInvAfter after the launch ends (not while the stop job may still be queued: one job slot).
    if (g_invOffAt && now >= g_invOffAt && !g_rdLaunch && !g_ragdollStopPending) {
        g_invOffAt = 0;
        if (g_invOn) GameCall::RunOnMainThread(InvincibleOffJob);
    }
    // The abyss event takes control away from the player; the button doesn't, so Link's own controls kept playing
    // crouch / attack / run animations while limp. Hold his controls off (the camera stays free) while ragdolled;
    // TickFly sets the block (ragdoll or flying), since it runs right after this.
}

// Launch Link!: ragdoll + a random heading, 25-50 degrees up, at g_rdPower. He's invincible from the ragdoll's start
// until kInvAfter after the launch ends (SetLaunchInvincible; replaced the yellow-heart guard).
static void RagdollLaunch() {
    if (g_ragdollUntil || g_ragdollStopPending) return;
    static bool seeded;
    if (!seeded) { seeded = true; srand((unsigned)GetTickCount64() ^ (unsigned)GetCurrentProcessId()); }
    float heading = (rand() / (float)RAND_MAX) * 6.2831853f;
    float pitch = (25.0f + (rand() / (float)RAND_MAX) * 25.0f) * 0.0174533f;  // 25-50 degrees (was 45-80: too steep)
    g_rdVel[0] = cosf(heading) * cosf(pitch) * g_rdPower;
    g_rdVel[1] = sinf(pitch) * g_rdPower;
    g_rdVel[2] = sinf(heading) * cosf(pitch) * g_rdPower;
    g_rdLaunch = true;
    float keep = g_ragdollSeconds;
    g_ragdollSeconds = kRdMaxSeconds + 1.0f;  // the landing check ends it sooner
    StartRagdoll();
    g_ragdollSeconds = keep;
    if (!g_ragdollUntil) { g_rdLaunch = false; return; }
    strcpy(g_launchStatus, "Launching...");
}

static void RagdollRow() {
    GameData::LinkProc();  // warms the lookup while the menu is open
    if (ImGui::Button(g_ragdollUntil ? TId("Get up", "ragdoll_btn").c_str() : TId("Ragdoll", "ragdoll_btn").c_str())) { if (g_ragdollUntil) StopRagdoll(); else StartRagdoll(); }
    if (g_ragdollStatus[0]) {
        ImGui::SameLine();
        ImGui::TextColored(kAccent, "%s", T(g_ragdollStatus));
    }
    ImGui::TextDisabled("%s", g_ragdollUntil ? T("Press jump (or any face button) while he's falling to glide, or once he has landed and stopped.")
                                       : T("He stays limp until he's falling or has landed and you press a button."));
    ImGui::Checkbox(TId("Whistle button ragdolls Link", "ragdoll_whistle").c_str(), &g_ragdollWhistle);
    if (g_ragdollWhistle) ImGui::TextDisabled("%s", T("D-pad Down: go limp, press again to get up."));
}

static const char* SpotPlaceName(float x, float y, float z);  // travel section: nearest named place

// New spots are named after the nearest place ("Lookout Landing", then "Lookout Landing 2", ...); rename them in the
// Saved spots tab.
static void SaveSpotHere(const float pos[3], const char* name) {
    std::string n = name && name[0] ? name : SpotPlaceName(pos[0], pos[1], pos[2]);
    std::string unique = n;
    for (int k = 2; std::any_of(g_spots.begin(), g_spots.end(), [&](const Spot& s) { return s.name == unique; }); k++)
        unique = n + " " + std::to_string(k);
    g_spots.push_back({pos[0], pos[1], pos[2], unique});
    SaveSpots();
    snprintf(g_tpStatus, sizeof g_tpStatus, "Saved \"%s\".", unique.c_str());
}

static void TeleportPanel() {
    if (!g_spotsLoaded) LoadSpots();
    Section(T("Teleport"));
    float pos[3];
    bool havePos = GameData::LinkPos(pos);
    uint64_t bodies[8];
    bool ready = havePos && GameData::LinkBodies(bodies, 8) > 0;
    if (!ready) { ImGui::TextColored(kWarn, "%s", T("Looking for Link (play for a moment)...")); return; }
    ImGui::TextColored(kMuted, T("You're at %.0f, %.0f, %.0f."), pos[0], pos[1], pos[2]);
    if (ImGui::Button(TId("Up 30 m", "tp_up30").c_str())) TeleportTo(pos[0], pos[1] + 30.0f, pos[2]);
    ImGui::SameLine();
    if (ImGui::Button(TId("Up 300 m", "tp_up300").c_str())) TeleportTo(pos[0], pos[1] + 300.0f, pos[2]);
    ImGui::SameLine();
    if (ImGui::Button(TId("Save this spot", "tp_save_spot").c_str())) SaveSpotHere(pos, nullptr);
    ImGui::SameLine();
    ImGui::TextColored(kMuted, T("(%d saved, see the Saved spots tab below)"), (int)g_spots.size());
    if (g_tpStatus[0]) ImGui::TextColored(kAccent, "%s", T(g_tpStatus));
}

// Physics page: Launch Link! = ragdoll + a random upward arc (RagdollLaunch), and the plain Ragdoll button.
static void LaunchPanel() {
    Section(T("Launch and ragdoll"));
    if (!GameData::LinkPlayerComponent()) {
        GameData::LinkProc();  // starts the lookup
        ImGui::TextColored(kWarn, "%s", T("Looking for Link (play for a moment)..."));
        return;
    }
    if (ImGui::Button(TId("Launch Link!", "launch_link").c_str())) RagdollLaunch();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160 * ImGui::GetStyle().FontScaleMain);
    ImGui::SliderFloat(TId("Power", "launch_power").c_str(), &g_rdPower, 5.0f, 300.0f, T("%.0f m/s"), ImGuiSliderFlags_Logarithmic);
    if (g_launchStatus[0]) {
        ImGui::SameLine();
        ImGui::TextColored(kAccent, "%s", T(g_launchStatus));
    }
    RagdollRow();
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Launch: Link goes limp for half a second, then flies off in a random direction; he can't be hurt "
                       "until shortly after he lands. Press jump mid-air to take over and open the paraglider."));
    ImGui::PopStyleColor();
}

// ---------- Recall on Link ----------
// Link's path is recorded as his main rigid body's matrix (+0x98), 30 samples a second while he moves (standing still
// adds nothing, so a rewind replays movement, not idle time). A rewind plays it backwards: his controller's gravity is
// switched off (kCtlGravityOff, as Fly does), and each frame his bodies get the recorded matrix with set-transform
// while the controller is told to stand still (kPlayerMove at speed 0, as noclip does); at the end gravity comes back
// and his speed is zeroed, so he drops from where he ends up. Rewound samples are used up, so pressing again goes
// further back. A jump of more than 50 m between samples (teleport, loading) starts a new recording.
// Trigger: Recall's own aim mode. The special power component = *(*(proc + 0x228) + 0x478): +0x6c = selected ability
// (4 = Recall / ReverseRecorder), +0x74 = 1 while its aim mode is open (save watch 2026-11-06: 0 -> 1 -> 0 exactly with
// four open / close rounds). A pressed there with nothing targeted rewinds Link instead.
struct RwSample { float m[12]; };
static const int kRwMax = 900;               // 30 s of movement at 30 samples a second
static const double kRwStep = 1.0 / 30.0;
static RwSample g_rwHist[kRwMax];           // ring buffer, newest at g_rwHead - 1
static int g_rwHead, g_rwCount;
static double g_rwLastSample;
static uintptr_t g_rwProc;                  // the Link the recording belongs to
static bool g_rwHotkey = true;              // Recall's aim + A on nothing
static float g_rwSeconds = 10.0f, g_rwSpeed = 1.5f;
static int g_rwLeft;                        // samples left in this rewind
static double g_rwPlayhead;                 // samples rewound so far (fractional)
static double g_rwStartT, g_rwLastT;
static bool g_rwGravityOff, g_rwEnding;
static float g_rwTarget[12];                // matrix the next move job applies
static std::atomic<bool> g_rwQueued;
static double g_rwQueuedAt;
static char g_rwStatus[128] = "";

static const RwSample& RwAt(int back) {  // back = 0 is the newest sample
    return g_rwHist[((g_rwHead - 1 - back) % kRwMax + kRwMax) % kRwMax];
}

static uintptr_t SpecialPower(uintptr_t proc) {
    uint64_t comps = proc ? ReadGuest64(proc + 0x228) : 0;
    return comps ? (uintptr_t)ReadGuest64(comps + 0x478) : 0;
}

static void RewindJob(void* cpu) {
    uintptr_t proc = GameData::LinkProc(), player = GameData::LinkPlayerComponent();
    if (!proc || !player || proc != g_rwProc) { g_rwGravityOff = false; g_rwActive = false; g_rwQueued = false; return; }
    uint64_t a[1] = {proc};
    if (!g_rwEnding) {
        if (!g_rwGravityOff) {
            GameCall::Call(cpu, kCtlGravityOff, 1, a);
            g_rwGravityOff = true;
        }
        uint64_t scratch = GameCall::Scratch(cpu);
        float up[3] = {0, 1, 0};
        memcpy((void*)scratch, up, sizeof up);
        uint64_t mv[2] = {player, scratch};
        GameCall::CallF(cpu, kPlayerMove, 0.0f, 2, mv);  // the controller stands still; the bodies are moved below
        uint64_t bodies[8];
        int n = GameData::LinkBodies(bodies, 8);
        uint64_t mtx = scratch + 0x40;
        memcpy((void*)mtx, g_rwTarget, sizeof g_rwTarget);
        for (int i = 0; i < n; i++) {
            uint64_t t[2] = {bodies[i], mtx};
            GameCall::Call(cpu, 0x700025a450, 2, t);  // set-transform
        }
    } else {
        if (g_rwGravityOff) {
            GameCall::Call(cpu, kCtlGravityOn, 1, a);
            uint64_t p[1] = {player};
            GameCall::CallF(cpu, kPlayerStop, 0.0f, 1, p);
        }
        g_rwGravityOff = false;
        g_rwActive = g_rwEnding = false;
        Log("recall: Link rewound %.1f s", g_rwPlayhead * kRwStep);
    }
    g_rwQueued = false;
}

static void StartRewind(const char* why) {
    uintptr_t proc = GameData::LinkProc();
    if (g_rwActive) return;
    if (g_flyOn || g_ragdollUntil) { strcpy(g_rwStatus, "Not while flying or ragdolled"); return; }
    if (!proc || proc != g_rwProc || g_rwCount < 2) { strcpy(g_rwStatus, "Nothing recorded yet (move around first)"); return; }
    g_rwLeft = std::min(g_rwCount - 1, (int)(g_rwSeconds / kRwStep));
    g_rwPlayhead = 0;
    g_rwStartT = g_rwLastT = NowSeconds();
    memcpy(g_rwTarget, RwAt(0).m, sizeof g_rwTarget);
    g_rwEnding = false;
    g_rwActive = true;
    snprintf(g_rwStatus, sizeof g_rwStatus, "Rewinding %.1f s of movement", g_rwLeft * kRwStep);
    Log("recall: rewinding Link (%s), %d samples", why, g_rwLeft);
}

static void StopRewind() {
    if (!g_rwActive || g_rwEnding) return;
    // Use up what was rewound: the newest samples go, the next rewind continues from here.
    int used = std::min((int)g_rwPlayhead, g_rwCount - 1);
    g_rwHead = ((g_rwHead - used) % kRwMax + kRwMax) % kRwMax;
    g_rwCount -= used;
    g_rwEnding = true;
    snprintf(g_rwStatus, sizeof g_rwStatus, "Rewound %.1f s (%.1f s left)", g_rwPlayhead * kRwStep, g_rwCount * kRwStep);
}

// Recall's aim mode + A: the press goes to the game too, so if it picked an object that object's recall starts and
// the aim flag clears. Link is rewound only when the aim mode is still open a moment later (nothing was targeted).
static const double kRwDecide = 0.3;
static double g_rwPressT;

static void TickRecall() {
    double now = NowSeconds();
    uintptr_t proc = GameData::LinkProc();
    if (g_rwQueued && now - g_rwQueuedAt > 1.0) g_rwQueued = false;  // lost in the shared job slot

    // Recording.
    if (proc != g_rwProc) { g_rwProc = proc; g_rwCount = g_rwHead = 0; }
    if (proc && !g_rwActive && now - g_rwLastSample >= kRwStep) {
        g_rwLastSample = now;
        uint64_t bodies[1];
        RwSample s;
        SIZE_T got = 0;
        if (GameData::LinkBodies(bodies, 1) == 1 &&
            ReadProcessMemory(GetCurrentProcess(), (void*)(bodies[0] + 0x98), s.m, sizeof s.m, &got) && got == sizeof s.m &&
            std::isfinite(s.m[3]) && std::isfinite(s.m[7]) && std::isfinite(s.m[11])) {
            float d = 1e9f;
            if (g_rwCount) {
                const RwSample& last = RwAt(0);
                float dx = s.m[3] - last.m[3], dy = s.m[7] - last.m[7], dz = s.m[11] - last.m[11];
                d = sqrtf(dx * dx + dy * dy + dz * dz);
                if (d > 50.0f) { g_rwCount = 0; d = 1e9f; }  // teleported: start over
            }
            if (d > 0.02f) {
                g_rwHist[g_rwHead] = s;
                g_rwHead = (g_rwHead + 1) % kRwMax;
                g_rwCount = std::min(g_rwCount + 1, kRwMax);
            }
        }
    }

    // Hotkey: Recall selected, its aim mode open, A pressed, and the aim mode still open kRwDecide s later.
    if (g_rwHotkey && proc && !g_rwActive) {
        static bool wasDown;
        bool down = InputConfirmDown();
        uintptr_t sp = SpecialPower(proc);
        uint32_t ability = sp ? (uint32_t)ReadGuest64(sp + 0x6c) : 0, aiming = sp ? (uint32_t)ReadGuest64(sp + 0x74) : 0;
        bool recallAim = ability == 4 && aiming == 1;
        if (down && !wasDown && recallAim) g_rwPressT = now;
        wasDown = down;
        if (g_rwPressT && now - g_rwPressT >= kRwDecide) {
            g_rwPressT = 0;
            if (recallAim) StartRewind("Recall aimed at nothing");
        }
    }

    if (!g_rwActive) return;
    // Playback: kRwStep per sample at 1x, g_rwSpeed faster; any face button after the first 0.4 s stops it there.
    double dt = std::min(now - g_rwLastT, 0.1);
    g_rwLastT = now;
    if (!g_rwEnding) {
        g_rwPlayhead += dt / kRwStep * g_rwSpeed;
        bool stop = g_rwPlayhead >= g_rwLeft || (now - g_rwStartT > 0.4 && InputFaceButtonDown());
        if (stop) g_rwPlayhead = std::min(g_rwPlayhead, (double)g_rwLeft);
        int i = (int)g_rwPlayhead;
        float f = (float)(g_rwPlayhead - i);
        const RwSample& a = RwAt(std::min(i, g_rwLeft));
        const RwSample& b = RwAt(std::min(i + 1, g_rwLeft));
        memcpy(g_rwTarget, (f < 0.5f ? a : b).m, sizeof g_rwTarget);
        for (int k : {3, 7, 11}) g_rwTarget[k] = a.m[k] + (b.m[k] - a.m[k]) * f;
        if (stop) StopRewind();
    }
    if (!g_rwQueued.exchange(true)) {
        g_rwQueuedAt = now;
        GameCall::RunOnMainThread(RewindJob);
    }
}

static void RecallPanel() {
    Section(T("Recall on Link"));
    ImGui::Checkbox(TId("Recall works on Link", "recall_hotkey").c_str(), &g_rwHotkey);
    ImGui::SetNextItemWidth(160 * ImGui::GetStyle().FontScaleMain);
    ImGui::SliderFloat(TId("Rewind up to", "rw_seconds").c_str(), &g_rwSeconds, 1.0f, 30.0f, T("%.0f s"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140 * ImGui::GetStyle().FontScaleMain);
    ImGui::SliderFloat(TId("Rewind speed", "rw_speed").c_str(), &g_rwSpeed, 0.5f, 4.0f, "%.1fx");
    if (ImGui::Button(g_rwActive ? TId("Stop rewinding", "rw_btn").c_str() : TId("Rewind Link now", "rw_btn").c_str())) {
        if (g_rwActive) StopRewind(); else StartRewind("menu button");
    }
    ImGui::SameLine();
    ImGui::TextColored(kMuted, T("%.1f s of movement recorded"), g_rwCount * kRwStep);
    if (g_rwStatus[0]) ImGui::TextColored(kAccent, "%s", T(g_rwStatus));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("With Recall selected, open its aim, point at nothing and press A: Link runs his path backwards "
                       "(only time he was moving counts). Press any face button to stop early; press again to go further back."));
    ImGui::PopStyleColor();
}

// ---------- Travel points: shrines, lightroots, Skyview Towers ----------
// Where fast travel puts Link for each one, from the map files' DgnObj_WarpPoint actors (tools\build_shrine_positions.ps1).
enum PointKind { kShrine, kTower, kLightroot };
struct TravelPoint { int kind; const char* id; const char* name; float x, y, z; };
static const Table<TravelPoint> kPoints{L"travel_points.tsv", 6, [](const Row& f) {
    return TravelPoint{ToInt(f[0]), Keep(f[1]), Keep(f[2]), ToFloat(f[3]), ToFloat(f[4]), ToFloat(f[5])};
}};

// Named places from the map files' LocationMarker / LocationArea actors; kind 1 = Skyview Tower.
struct Place { const char* name; float x, y, z; int kind; };
static const Table<Place> kPlaces{L"places.tsv", 5, [](const Row& f) {
    return Place{Keep(f[0]), ToFloat(f[1]), ToFloat(f[2]), ToFloat(f[3]), ToInt(f[4])};
}};
// Hyrule spans about x -6000..6000 and z -5000..5000 (north is -z). The Depths mirror it below y = -100 or so.
static const float kMapMinX = -6000, kMapMaxX = 6000, kMapMinZ = -5000, kMapMaxZ = 5000, kDepthsY = -100, kSkyY = 1000;

// Nearest named place on the same layer (Depths or above ground).
static const Place* NearestPlace(float x, float y, float z) {
    const Place* best = nullptr;
    float bestD = 1e30f;
    for (const Place& p : kPlaces) {
        if ((p.y < kDepthsY) != (y < kDepthsY)) continue;
        float d = (p.x - x) * (p.x - x) + (p.z - z) * (p.z - z);
        if (d < bestD) { bestD = d; best = &p; }
    }
    return best;
}

static const char* Compass(float dx, float dz) {
    static const char* const dirs[] = {"north", "north-east", "east", "south-east", "south", "south-west", "west", "north-west"};
    float a = atan2f(dx, -dz) * 180.0f / 3.14159265f;  // 0 = north (-z), clockwise
    int i = (int)floorf((a + 360.0f + 22.5f) / 45.0f) % 8;
    return dirs[i];
}

// Status of a travel point, and whether it counts as activated (a place you can already fast travel to).
// Shrines: DungeonState (Hidden / Appear / Open / Enter / Clear). Towers: IsActivateCannon.TowerNN. Lightroots: only
// IsVisitLocation.CheckPointNNN is known so far (lit state isn't a named flag), so "visited" stands in for activated.
struct PointStatus { const char* label; bool activated; ImVec4 color; };
static PointStatus ReadStatus(const TravelPoint& p);

// The list and map ask for ~300 statuses a frame; each is a game-data read, so they're refreshed twice a second.
static PointStatus StatusOf(const TravelPoint& p) {
    static std::unordered_map<const TravelPoint*, std::pair<PointStatus, double>> cache;
    double now = ImGui::GetTime();
    auto it = cache.find(&p);
    if (it != cache.end() && now - it->second.second < 0.5) return it->second.first;
    PointStatus s = ReadStatus(p);
    cache[&p] = {s, now};
    return s;
}

static PointStatus ReadStatus(const TravelPoint& p) {
    static const uint32_t hidden = GameData::Hash("Hidden"), openState = GameData::Hash("Open"),
                          enter = GameData::Hash("Enter"), clear = GameData::Hash("Clear");
    if (p.kind == kShrine) {
        uint32_t st = 0;
        GameData::GetEnum((std::string("DungeonState.") + p.id).c_str(), st);
        if (st == clear) return {"complete", true, kAccent};
        if (st == enter || st == openState) return {"travel point", true, kAccent};
        if (st == hidden) return {"not risen yet", false, kMuted};
        return {"not activated", false, kOrange};
    }
    bool on = false;
    if (p.kind == kTower) {
        GameData::GetBool((std::string("IsActivateCannon.") + p.id).c_str(), on);
        return on ? PointStatus{"activated", true, kAccent} : PointStatus{"not activated", false, kOrange};
    }
    static const uint32_t lightOpen = GameData::Hash("Open");
    uint32_t arrival = 0;
    GameData::GetBool((std::string("IsVisitLocation.") + p.id).c_str(), on);
    if (GameData::GetEnum((std::string("ArrivalPointState.") + p.id).c_str(), arrival) && arrival == lightOpen)
        return {"lit", true, kAccent};
    return on ? PointStatus{"found, not lit", false, kOrange} : PointStatus{"not found", false, kOrange};
}

// Lights every lightroot the way the game records it. A save diff of lighting one (CheckPoint129) changed two Bools,
// IsVisitLocation.CheckPointNNN and CheckPoint_IsDisplayFoliage.CheckPointNNN, and the Enum
// ArrivalPointState.CheckPointNNN (Close / Open). The Enum is what lights it: with only the Bools set, the map showed
// every lightroot as found but unlit (orange). All three names are in the lightroot event/actor files.
static int UnlockAllLightroots() {
    static const uint32_t lightOpen = GameData::Hash("Open");
    int changed = 0;
    for (const TravelPoint& p : kPoints) {
        if (p.kind != kLightroot) continue;
        bool any = false;
        std::string state = std::string("ArrivalPointState.") + p.id;
        uint32_t cur = 0;
        if (GameData::GetEnum(state.c_str(), cur) && cur != lightOpen && GameData::SetEnum(state.c_str(), lightOpen)) any = true;
        for (const char* prefix : {"IsVisitLocation.", "CheckPoint_IsDisplayFoliage."}) {
            std::string key = std::string(prefix) + p.id;
            bool on = false;
            if (GameData::GetBool(key.c_str(), on) && !on && GameData::SetBool(key.c_str(), true)) any = true;
        }
        if (any) changed++;
    }
    Log("travel: lit %d lightroots", changed);
    return changed;
}

// "Found" = IsVisitLocation.<id>, which is what puts a shrine or lightroot on the map before it's activated.
// Points whose flag couldn't be read count as found, so "Reveal the nearest" moves on instead of retrying them.
static bool IsFound(const TravelPoint& p) {
    bool v = true;
    GameData::GetBool((std::string("IsVisitLocation.") + p.id).c_str(), v);
    return v;
}

// Shrines still underground (DungeonState Hidden) aren't marked: they'd show where nothing has risen yet.
static bool CanReveal(const TravelPoint& p) {
    static const uint32_t hidden = GameData::Hash("Hidden");
    if (p.kind != kShrine) return true;
    uint32_t st = 0;
    return GameData::GetEnum((std::string("DungeonState.") + p.id).c_str(), st) && st != hidden;
}

static std::unordered_set<const TravelPoint*> g_revealFailed;  // skipped by NearestHidden from then on

static bool MarkFound(const TravelPoint& p) {
    bool ok = GameData::SetBool((std::string("IsVisitLocation.") + p.id).c_str(), true);
    bool now = false;
    GameData::GetBool((std::string("IsVisitLocation.") + p.id).c_str(), now);
    Log("travel: mark %s (%s) as found: write %s, reads back %d", p.name, p.id, ok ? "ok" : "FAILED", now);
    if (!(ok && now)) g_revealFailed.insert(&p);
    return ok && now;
}

// The closest point (by map distance from Link) that passes `inTab` and isn't on the map yet.
template <class F>
static const TravelPoint* NearestHidden(F inTab) {
    float link[3];
    if (!GameData::LinkPos(link)) return nullptr;
    const TravelPoint* best = nullptr;
    float bestD = 1e30f;
    for (const TravelPoint& p : kPoints) {
        if (!inTab(&p) || g_revealFailed.count(&p) || IsFound(p) || !CanReveal(p)) continue;
        float d = (p.x - link[0]) * (p.x - link[0]) + (p.z - link[2]) * (p.z - link[2]);
        if (d < bestD) { bestD = d; best = &p; }
    }
    return best;
}

// Where the selected point is: nearest named place, layer, and distance / direction / height from Link.
static void PointHint(const TravelPoint& p) {
    const Place* closest = NearestPlace(p.x, p.y, p.z);  // ("near" is a macro in windows.h)
    const char* layer = p.y < kDepthsY ? "in the Depths" : p.y > kSkyY ? "in the sky" : "on the surface";
    ImGui::TextColored(kAccent, "%s", p.name);
    ImGui::SameLine();
    ImGui::TextColored(kMuted, "- %s, near %s", layer, closest ? closest->name : "?");
    float link[3];
    if (GameData::LinkPos(link)) {
        float dx = p.x - link[0], dz = p.z - link[2], dist = sqrtf(dx * dx + dz * dz);
        if (dist < 30.0f) ImGui::TextColored(kMuted, "You're right there (%.0f m %s).", fabsf(p.y - link[1]), p.y >= link[1] ? "up" : "down");
        else if (dist < 1000.0f) ImGui::TextColored(kMuted, "%.0f m %s of you, %.0f m %s", dist, Compass(dx, dz), fabsf(p.y - link[1]), p.y >= link[1] ? "up" : "down");
        else ImGui::TextColored(kMuted, "%.1f km %s of you, %.0f m %s", dist / 1000.0f, Compass(dx, dz), fabsf(p.y - link[1]), p.y >= link[1] ? "up" : "down");
    }
}

static const char* SpotPlaceName(float x, float y, float z) {
    const Place* p = NearestPlace(x, y, z);
    return p ? p->name : "Spot";
}

// Where a saved spot is, in words: "Depths, near Lookout Landing - 1.2 km north-east of you".
static void SpotWhere(const Spot& s) {
    const Place* closest = NearestPlace(s.x, s.y, s.z);
    const char* layer = s.y < kDepthsY ? "Depths" : s.y > kSkyY ? "Sky" : "Surface";
    float link[3];
    char dist[64] = "";
    if (GameData::LinkPos(link)) {
        float dx = s.x - link[0], dz = s.z - link[2], d = sqrtf(dx * dx + dz * dz);
        if (d < 30.0f) snprintf(dist, sizeof dist, " - you're here");
        else if (d < 1000.0f) snprintf(dist, sizeof dist, " - %.0f m %s of you", d, Compass(dx, dz));
        else snprintf(dist, sizeof dist, " - %.1f km %s of you", d / 1000.0f, Compass(dx, dz));
    }
    ImGui::TextColored(kMuted, "%s, near %s (%.0f, %.0f, %.0f)%s", layer, closest ? closest->name : "?", s.x, s.y, s.z, dist);
}

// Travel -> Saved spots: save where Link stands (named after the nearest place, or a name you type), go, rename, delete.
static void SavedSpotsPanel() {
    if (!g_spotsLoaded) LoadSpots();
    float sc = ImGui::GetStyle().FontScaleMain;
    static char newName[64];
    static int editing = -1;
    static char editBuf[64];
    static bool focusEdit;

    float pos[3];
    bool havePos = GameData::LinkPos(pos);
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##newspot", havePos ? SpotPlaceName(pos[0], pos[1], pos[2]) : T("Name (optional)"), newName, sizeof newName);
    ImGui::SameLine();
    ImGui::BeginDisabled(!havePos);
    if (ImGui::Button(TId("Save this spot", "saved_spot_btn").c_str())) { SaveSpotHere(pos, newName); newName[0] = 0; }
    ImGui::EndDisabled();
    if (g_tpStatus[0]) ImGui::TextColored(kAccent, "%s", T(g_tpStatus));
    if (g_spots.empty()) { ImGui::TextColored(kMuted, "%s", T("No saved spots yet. Stand somewhere and press Save this spot.")); return; }

    int remove = -1, moveUp = -1;
    ImGui::BeginChild("spots", ImVec2(0, std::max(160 * sc, ImGui::GetContentRegionAvail().y)), ImGuiChildFlags_Borders);
    for (int i = 0; i < (int)g_spots.size(); i++) {
        Spot& s = g_spots[i];
        ImGui::PushID(i);
        if (ImGui::Button(TId("Go", "spot_go").c_str())) TeleportTo(s.x, s.y + 0.5f, s.z);  // a little above, so Link doesn't start in the ground
        ImGui::SameLine();
        if (editing == i) {
            ImGui::SetNextItemWidth(220 * sc);
            if (focusEdit) { ImGui::SetKeyboardFocusHere(); focusEdit = false; }
            bool done = ImGui::InputText("##name", editBuf, sizeof editBuf, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            done |= ImGui::SmallButton(TId("OK", "spot_ok").c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(TId("Cancel", "spot_cancel").c_str())) editing = -1;
            else if (done) {
                if (editBuf[0]) { s.name = editBuf; SaveSpots(); }
                editing = -1;
            }
        } else {
            ImGui::TextColored(kAccent, "%s", s.name.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(TId("Rename", "spot_rename").c_str())) {
                editing = i;
                focusEdit = true;
                snprintf(editBuf, sizeof editBuf, "%s", s.name.c_str());
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::SmallButton(TId("Up", "spot_up").c_str())) moveUp = i;
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton(TId("Delete", "spot_del").c_str())) remove = i;
        }
        SpotWhere(s);
        ImGui::Separator();
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (moveUp > 0) { std::swap(g_spots[moveUp], g_spots[moveUp - 1]); SaveSpots(); editing = -1; }
    if (remove >= 0) { g_spots.erase(g_spots.begin() + remove); SaveSpots(); editing = -1; }
}

// The whole map, as wide as the panel: the listed points as dots (green when activated), Skyview Towers as triangles,
// Link as a blue ring, and the selected point in gold with a line from Link to it. Points can be picked on the map:
// with the mouse (hover for the name, click to select), or with the controller (A on the map shows a crosshair that
// the D-pad / left stick moves; A selects the nearest point, B backs out).
static bool g_mapCursor;
static float g_mapCur[2];      // crosshair, in world x / z

static void MiniMap(const TravelPoint*& selected, const std::vector<const TravelPoint*>& shown, int layer) {
    ImGuiIO& io = ImGui::GetIO();
    float sc = ImGui::GetStyle().FontScaleMain;
    float w = ImGui::GetContentRegionAvail().x, h = w * (kMapMaxZ - kMapMinZ) / (kMapMaxX - kMapMinX);
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    auto at = [&](float x, float z) {
        return ImVec2(o.x + (x - kMapMinX) / (kMapMaxX - kMapMinX) * w, o.y + (z - kMapMinZ) / (kMapMaxZ - kMapMinZ) * h);
    };
    auto nearestTo = [&](ImVec2 sp, float maxPx) -> const TravelPoint* {
        const TravelPoint* best = nullptr;
        float bestD = maxPx * maxPx;
        for (const TravelPoint* p : shown) {
            ImVec2 c = at(p->x, p->z);
            float d = (c.x - sp.x) * (c.x - sp.x) + (c.y - sp.y) * (c.y - sp.y);
            if (d < bestD) { bestD = d; best = p; }
        }
        return best;
    };

    // The map is one item: clicks and controller presses go to it.
    ImGui::InvisibleButton("##map", ImVec2(w, h), ImGuiButtonFlags_EnableNav);  // invisible buttons skip controller navigation by default
    ImGuiID id = ImGui::GetItemID();
    const TravelPoint* hover = nullptr;
    if (ImGui::IsItemHovered() && !g_mapCursor) hover = nearestTo(io.MousePos, 14 * sc);
    if (ImGui::IsItemActivated()) {
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (hover) selected = hover;
        } else if (!g_mapCursor) {  // A / Enter on the map: start the crosshair at the selection, or at Link
            g_mapCursor = true;
            float link[3];
            if (selected) { g_mapCur[0] = selected->x; g_mapCur[1] = selected->z; }
            else if (GameData::LinkPos(link)) { g_mapCur[0] = link[0]; g_mapCur[1] = link[2]; }
            else { g_mapCur[0] = 0; g_mapCur[1] = 0; }
        } else {
            if (const TravelPoint* p = nearestTo(at(g_mapCur[0], g_mapCur[1]), 60 * sc)) selected = p;
            g_mapCursor = false;
        }
    }
    const TravelPoint* aimed = nullptr;
    if (g_mapCursor) {
        if (!ImGui::IsItemFocused()) g_mapCursor = false;
        else {
            // Keep the D-pad (and the left stick, which feeds it) and B for the crosshair instead of menu navigation.
            static const ImGuiKey keys[] = {ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
                                            ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow,
                                            ImGuiKey_GamepadFaceRight, ImGuiKey_Escape};
            for (ImGuiKey k : keys) ImGui::SetKeyOwner(k, id);
            float step = 2500.0f * io.DeltaTime;  // world units per second
            if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadUp, id) || ImGui::IsKeyDown(ImGuiKey_UpArrow, id)) g_mapCur[1] -= step;
            if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown, id) || ImGui::IsKeyDown(ImGuiKey_DownArrow, id)) g_mapCur[1] += step;
            if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft, id) || ImGui::IsKeyDown(ImGuiKey_LeftArrow, id)) g_mapCur[0] -= step;
            if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadRight, id) || ImGui::IsKeyDown(ImGuiKey_RightArrow, id)) g_mapCur[0] += step;
            g_mapCur[0] = std::clamp(g_mapCur[0], kMapMinX, kMapMaxX);
            g_mapCur[1] = std::clamp(g_mapCur[1], kMapMinZ, kMapMaxZ);
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false, id) || ImGui::IsKeyPressed(ImGuiKey_Escape, false, id)) g_mapCursor = false;
            aimed = nearestTo(at(g_mapCur[0], g_mapCur[1]), 60 * sc);
        }
    }

    dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), U32(Rgb(0x0b1a16)), 8 * sc);
    // The game's own map (surface, or the Depths for lightroots), dimmed a little so the markers stand out. Without the
    // image file there's just the grid.
    if (unsigned long long tex = MenuMapTexture(layer, nullptr, nullptr))
        dl->AddImageRounded((ImTextureID)tex, o, ImVec2(o.x + w, o.y + h), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(185, 185, 185, 255), 8 * sc);
    else {
        for (float gx = kMapMinX + 1000; gx < kMapMaxX; gx += 1000) dl->AddLine(at(gx, kMapMinZ), at(gx, kMapMaxZ), U32(kLine, 0.5f));
        for (float gz = kMapMinZ + 1000; gz < kMapMaxZ; gz += 1000) dl->AddLine(at(kMapMinX, gz), at(kMapMaxX, gz), U32(kLine, 0.5f));
    }
    dl->AddRect(o, ImVec2(o.x + w, o.y + h), U32(g_mapCursor ? kAccent : kLine), 8 * sc, 0, g_mapCursor ? 2 * sc : 1);
    // Only the current tab's points: towers (triangles) appear on the Towers tab alone.
    for (const TravelPoint* p : shown) {
        ImU32 col = StatusOf(*p).activated ? U32(kAccent, 0.9f) : U32(kOrange, 0.9f);
        ImVec2 c = at(p->x, p->z);
        if (p->kind == kTower) {
            float r = 5 * sc;
            dl->AddTriangleFilled(ImVec2(c.x, c.y - r), ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y + r), col);
        } else {
            dl->AddCircleFilled(c, 3.0f * sc, col);
        }
    }
    float link[3];
    bool haveLink = GameData::LinkPos(link);
    if (selected) {
        ImVec2 c = at(selected->x, selected->z);
        if (haveLink) dl->AddLine(at(link[0], link[2]), c, U32(Rgb(0xffffff), 0.5f), 1.5f * sc);
        dl->AddCircleFilled(c, 6 * sc, U32(Rgb(0xffd25e)));
        dl->AddCircle(c, 9 * sc, U32(Rgb(0xffd25e), 0.6f), 0, 2 * sc);
    }
    if (haveLink) {
        ImVec2 c = at(link[0], link[2]);
        dl->AddCircleFilled(c, 5 * sc, U32(Rgb(0x2b8cff)));
        dl->AddCircle(c, 7 * sc, U32(Rgb(0xffffff)), 0, 1.5f * sc);
    }
    // The point under the mouse or nearest the crosshair: a ring and its name.
    if (const TravelPoint* p = hover ? hover : aimed) {
        ImVec2 c = at(p->x, p->z);
        dl->AddCircle(c, 10 * sc, U32(Rgb(0xffffff)), 0, 2 * sc);
        PointStatus s = StatusOf(*p);
        char label[128];
        snprintf(label, sizeof label, "%s (%s)", p->name, s.label);
        ImVec2 ts = ImGui::CalcTextSize(label);
        ImVec2 tp(std::clamp(c.x + 12 * sc, o.x + 4, o.x + w - ts.x - 4), std::clamp(c.y - ts.y - 6 * sc, o.y + 4, o.y + h - ts.y - 4));
        dl->AddRectFilled(ImVec2(tp.x - 4, tp.y - 2), ImVec2(tp.x + ts.x + 4, tp.y + ts.y + 2), U32(Rgb(0x06120e), 0.85f), 4 * sc);
        dl->AddText(tp, U32(kText), label);
    }
    if (g_mapCursor) {
        ImVec2 c = at(g_mapCur[0], g_mapCur[1]);
        float r = 12 * sc;
        dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), U32(kAccent), 2 * sc);
        dl->AddLine(ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), U32(kAccent), 2 * sc);
        dl->AddCircle(c, r * 0.6f, U32(kAccent), 0, 1.5f * sc);
    }
    ImGui::TextColored(kMuted, g_mapCursor ? "D-pad / left stick: move   A: pick the nearest   B: back"
                                           : "Blue: you   Gold: selected   Green: activated   Orange: not yet   (A on the map, or click, to pick)");
}

static void TravelPanel() {
    static const uint32_t openState = GameData::Hash("Open"), hidden = GameData::Hash("Hidden");
    static std::vector<const TravelPoint*> sorted;
    if (sorted.empty()) {
        for (const TravelPoint& p : kPoints) sorted.push_back(&p);
        std::sort(sorted.begin(), sorted.end(), [](const TravelPoint* a, const TravelPoint* b) { return strcmp(a->name, b->name) < 0; });
    }
    static const TravelPoint* selected;
    static int tab = 0;  // 0 surface shrines, 1 sky shrines, 2 lightroots, 3 towers, 4 saved spots
    static bool activatedOnly;

    Section(T("Fast travel"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Pick a place and press Teleport there to go straight to it, activated or not. For shrines you can also press "
                       "Unlock, open the map and travel there; as soon as you arrive it's put back the way it was. Don't save while "
                       "one is unlocked."));
    ImGui::PopStyleColor();
    uint32_t probe;
    if (!GameData::GetEnum("DungeonState.Dungeon000", probe)) { ImGui::TextColored(kWarn, "%s", T("Looking for the game's travel data...")); return; }

    for (const TempUnlock& u : g_unlocked) ImGui::TextColored(kAccent, T("Unlocked: %s - open the map and travel there"), u.name.c_str());
    if (!g_unlocked.empty()) { if (ImGui::Button(TId("Lock again now", "relock_shrines").c_str())) RelockShrines("button"); }

    const char* tabs[] = {T("Surface"), T("Sky"), T("Lightroots"), T("Towers"), T("Saved spots")};
    if (SubTabs("travelTabs", tabs, 5, tab)) selected = nullptr;
    if (tab == 4) { SavedSpotsPanel(); return; }
    if (ImGui::Checkbox(TId("Activated only", "activated_only").c_str(), &activatedOnly)) selected = nullptr;
    // Sky shrines are the ones above kSkyY; the rest are on the surface (cave shrines included).
    auto inTab = [&](const TravelPoint* p) {
        return tab == 0 ? p->kind == kShrine && p->y <= kSkyY : tab == 1 ? p->kind == kShrine && p->y > kSkyY
             : tab == 2 ? p->kind == kLightroot : p->kind == kTower;
    };
    if (tab <= 2) {
        // Map markers without activating anything: "found" = IsVisitLocation, which puts an unactivated (orange) icon on
        // the map. Two presses for the bulk ones, since they can't be undone once the game saves.
        static int confirm = 0;  // 1 mark all found, 2 light all lightroots
        static char result[128];
        const char* what = tab == 2 ? "lightroots" : "shrines";
        if (!confirm) {
            if (ImGui::Button(TId("Reveal the nearest", "reveal_nearest").c_str())) {
                const TravelPoint* p = NearestHidden(inTab);
                if (!p) snprintf(result, sizeof result, "Every %s here is already on the map.", tab == 2 ? "lightroot" : "shrine");
                else {
                    selected = p;
                    if (MarkFound(*p)) snprintf(result, sizeof result, "%s is now on the map.", p->name);
                    else snprintf(result, sizeof result, "Couldn't mark %s (%s); see the log.", p->name, p->id);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button(tab == 2 ? TId("Mark every lightroot as found", "mark_found").c_str() : TId("Mark every shrine as found", "mark_found").c_str())) { confirm = 1; result[0] = 0; }
            if (tab == 2) {
                ImGui::SameLine();
                if (ImGui::Button(TId("Unlock every lightroot", "unlock_all_lr").c_str())) { confirm = 2; result[0] = 0; }
            }
        } else {
            if (ImGui::Button(confirm == 1 ? TId("Yes, mark them all", "confirm_travel").c_str() : TId("Yes, light them all", "confirm_travel").c_str())) {
                if (confirm == 1) {
                    int n = 0;
                    for (const TravelPoint& p : kPoints) if (inTab(&p) && !IsFound(p) && CanReveal(p) && MarkFound(p)) n++;
                    snprintf(result, sizeof result, "Marked %d %s as found. Reopen the map to see them.", n, what);
                } else {
                    snprintf(result, sizeof result, "Lit %d lightroots. Save and load to light up the Depths.", UnlockAllLightroots());
                }
                confirm = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button(TId("Cancel", "cancel_travel").c_str())) confirm = 0;
        }
        if (confirm == 1) ImGui::TextColored(kWarn, T("Puts every %s on the map as found (not activated). It stays that way once the game saves."), T(what));
        else if (confirm == 2) ImGui::TextColored(kWarn, "%s", T("Lights all 120 and makes them travel points. It stays that way once the game saves."));
        else if (result[0]) ImGui::TextColored(kAccent, "%s", result);
    }
    std::vector<const TravelPoint*> shown;
    for (const TravelPoint* p : sorted) {
        bool keep = inTab(p);
        if (keep && activatedOnly && !StatusOf(*p).activated) keep = false;
        if (keep) shown.push_back(p);
    }

    // Places are picked on the map (mouse, or A + D-pad / stick crosshair); the list of names under it was removed at
    // the user's request ("kind of useless now that the map is here").
    MiniMap(selected, shown, tab == 1 ? 2 : tab == 2 ? 1 : 0);  // sky shrines: the sky map; lightroots: the Depths map
    if (selected) {
        PointStatus s = StatusOf(*selected);
        ImGui::TextColored(s.color, "[%s]", T(s.label));
        ImGui::SameLine();
        PointHint(*selected);  // name, layer, nearest place, distance and direction
    } else {
        ImGui::TextColored(kMuted, T("%d places here. Pick one on the map."), (int)shown.size());
    }
    ImGui::Spacing();

    if (!selected) return;
    if (ImGui::Button(TId("Teleport there", "tp_there").c_str())) TeleportTo(selected->x, selected->y + 0.5f, selected->z);
    if (selected->kind != kShrine) return;
    ImGui::SameLine();
    std::string key = std::string("DungeonState.") + selected->id;
    uint32_t st = 0;
    if (!GameData::GetEnum(key.c_str(), st)) return;
    bool pending = std::any_of(g_unlocked.begin(), g_unlocked.end(), [&](const TempUnlock& u) { return u.id == selected->id; });
    if (StatusOf(*selected).activated) ImGui::TextColored(kMuted, T("%s is already a travel point."), selected->name);
    else if (st == hidden) ImGui::TextColored(kMuted, T("%s hasn't risen from the ground yet, so it can't be unlocked."), selected->name);
    else if (!pending && ImGui::Button(TId("Unlock for travel", "unlock_travel").c_str())) {
        // A shrine you've never been near only shows on the map once it's also marked visited.
        std::string visitKey = std::string("IsVisitLocation.") + selected->id;
        bool visited = true;
        GameData::GetBool(visitKey.c_str(), visited);
        if (GameData::SetEnum(key.c_str(), openState) && (visited || GameData::SetBool(visitKey.c_str(), true))) {
            g_unlocked.push_back({selected->id, selected->name, st, visited});
            Log("travel: %s unlocked", selected->name);
        }
    }
}

// ---------- Items ----------
struct CatalogItem { const char* id; const char* name; const char* pouch; };
static const Table<CatalogItem> kItems{L"items.tsv", 3, [](const Row& f) { return CatalogItem{Keep(f[0]), Keep(f[1]), Keep(f[2])}; }};
static const int kMaxStack = 999;
// Set by the Items page after its own writes, so the item multiplier (Buffs page) takes a fresh snapshot instead of
// multiplying what the menu added.
static std::atomic<bool> g_itemMultResnap{true};

// Adds `amount` of an item: tops up its stack if you have it, otherwise fills the first empty slot of its pouch.
static bool AddItem(const CatalogItem& item, int amount, char* result, size_t resultSize) {
    std::vector<GameData::PouchItem> have;
    int capacity = 0;
    if (!GameData::PouchList(item.pouch, "StockNum", have, &capacity)) { snprintf(result, resultSize, "Inventory not found yet"); return false; }
    for (const GameData::PouchItem& it : have)
        if (!strcmp(it.name, item.id)) {
            int n = std::min(kMaxStack, std::max(0, it.value) + amount);
            bool ok = GameData::SetPouchInt(item.pouch, "StockNum", it.slot, n);
            g_itemMultResnap = true;
            snprintf(result, resultSize, ok ? "%s: now %d" : "%s: couldn't write", item.name, n);
            return ok;
        }
    int slot = (int)have.size();
    if (slot >= capacity) { snprintf(result, resultSize, "That pouch is full"); return false; }
    // Amount first, then the name, so the game never sees the new item with the empty slot's -1.
    bool ok = GameData::SetPouchInt(item.pouch, "StockNum", slot, std::min(kMaxStack, amount)) && GameData::SetPouchName(item.pouch, slot, item.id);
    if (ok) snprintf(result, resultSize, "Added %d %s", std::min(kMaxStack, amount), item.name);
    else snprintf(result, resultSize, "%s: couldn't write", item.name);
    if (ok) Log("items: added %d %s to %s slot %d", std::min(kMaxStack, amount), item.id, item.pouch, slot);
    g_itemMultResnap = true;
    return ok;
}

// Removing from the live pouch (2026-11-08, built, untested). Part of a stack: StockNum goes down. The whole stack:
// like the save editor, every later slot moves up one (name, StockNum and the pouch's unnamed per-slot columns, all -1
// in every save seen: Material 0xb532a540 / 0xe50dcb79, SpecialParts 0x3bdba89c), the last used slot is emptied (name
// "" first, then StockNum -1, the reverse of adding), and Pouch.<cat>.EquipIndex[0] is fixed (-1 if it was this slot,
// one lower if it was after it). Only Material and SpecialParts, the pouches the Items page adds to.
static bool RemoveItem(const char* pouch, const char* id, int count, char* result, size_t resultSize) {
    std::vector<GameData::PouchItem> have;
    int capacity = 0;
    if (!GameData::PouchList(pouch, "StockNum", have, &capacity)) { snprintf(result, resultSize, "Inventory not found yet"); return false; }
    int slot = -1;
    for (size_t i = 0; i < have.size(); i++) {
        if (have[i].slot != (int)i) { snprintf(result, resultSize, "Pouch slots aren't in order; nothing changed"); return false; }
        if (!strcmp(have[i].name, id)) slot = (int)i;
    }
    if (slot < 0) { snprintf(result, resultSize, "You don't have that any more"); return false; }
    int left = have[slot].value - count;
    if (count > 0 && left > 0) {
        bool ok = GameData::SetPouchInt(pouch, "StockNum", slot, left);
        snprintf(result, resultSize, ok ? "Now %d" : "Couldn't write", left);
        if (ok) Log("items: %s in %s slot %d: %d -> %d", id, pouch, slot, have[slot].value, left);
        return ok;
    }
    static const uint32_t kMaterialCols[] = {0xb532a540, 0xe50dcb79}, kPartsCols[] = {0x3bdba89c};
    bool material = !strcmp(pouch, "Material");
    const uint32_t* cols = material ? kMaterialCols : kPartsCols;
    int ncols = material ? 2 : 1;
    char stockKey[64], equipKey[64];
    snprintf(stockKey, sizeof stockKey, "Pouch.%s.Content.StockNum", pouch);
    snprintf(equipKey, sizeof equipKey, "Pouch.%s.EquipIndex", pouch);
    int last = (int)have.size() - 1;
    bool ok = true;
    for (int s = slot; s < last && ok; s++) {
        const GameData::PouchItem& next = have[s + 1];
        ok = GameData::SetPouchInt(pouch, "StockNum", s, next.value) && GameData::SetPouchName(pouch, s, next.name);
        for (int c = 0; c < ncols && ok; c++) {
            int32_t v = -1;
            ok = GameData::GetIntArray(nullptr, cols[c], s + 1, v) && GameData::SetIntArray(nullptr, cols[c], s, v);
        }
    }
    if (ok) ok = GameData::SetPouchName(pouch, last, "") && GameData::SetPouchInt(pouch, "StockNum", last, -1);
    for (int c = 0; c < ncols && ok; c++) GameData::SetIntArray(nullptr, cols[c], last, -1);
    int32_t equip = -1;
    if (ok && GameData::GetIntArray(equipKey, 0, 0, equip) && equip >= slot)
        GameData::SetIntArray(equipKey, 0, 0, equip == slot ? -1 : equip - 1);
    snprintf(result, resultSize, ok ? "Removed" : "Couldn't write (check the inventory)");
    Log("items: removed %s (%d) from %s slot %d of %d, equip %d: %s", id, have[slot].value, pouch, slot, last + 1, equip,
        ok ? "ok" : "FAILED part way");
    return ok;
}

static void RemoveItemsPanel() {
    static char filter[32], result[96];
    static std::string selPouch, selId;
    static int amount = 1;
    static std::unordered_map<std::string, const char*> names;
    if (names.empty()) for (const CatalogItem& it : kItems) names[it.id] = it.name;
    struct Row { const char* pouch; std::string id, name; int count; };
    std::vector<Row> rows;
    for (const char* pouch : {"Material", "SpecialParts"}) {
        std::vector<GameData::PouchItem> have;
        int capacity = 0;
        if (!GameData::PouchList(pouch, "StockNum", have, &capacity)) continue;
        for (const GameData::PouchItem& it : have) {
            auto n = names.find(it.name);
            rows.push_back({pouch, it.name, n != names.end() ? n->second : it.name, it.value});
        }
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.name < b.name; });

    Section(T("Remove materials and Zonai devices"));
    if (rows.empty()) { ImGui::TextColored(kWarn, "%s", T("Looking for your inventory (load a save and play for a moment)...")); return; }
    float sc = ImGui::GetStyle().FontScaleMain;
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##removefilter", T("Search your items"), filter, sizeof filter);
    std::string f = filter;
    for (char& c : f) c = (char)tolower((unsigned char)c);
    const Row* selected = nullptr;
    ImGui::BeginChild("removeitems", ImVec2(0, 220 * sc), ImGuiChildFlags_Borders);
    for (const Row& r : rows) {
        bool isSel = r.pouch == selPouch && r.id == selId;
        if (isSel) selected = &r;
        std::string n = r.name;
        for (char& c : n) c = (char)tolower((unsigned char)c);
        if (!f.empty() && n.find(f) == std::string::npos) continue;
        char text[128];
        snprintf(text, sizeof text, "%s##rm%s", r.name.c_str(), r.id.c_str());
        if (ImGui::Selectable(text, isSel, ImGuiSelectableFlags_AllowOverlap)) { selPouch = r.pouch; selId = r.id; selected = &r; }
        ImGui::SameLine(300 * sc);
        ImGui::TextColored(kMuted, "x%d", r.count);
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(160 * sc);
    ImGui::InputInt("Amount##remove", &amount, 1, 10);
    amount = std::clamp(amount, 1, kMaxStack);
    ImGui::BeginDisabled(!selected);
    char label[128];
    snprintf(label, sizeof label, "Remove %d##rmn", amount);
    if (ImGui::Button(label)) RemoveItem(selected->pouch, selected->id.c_str(), amount, result, sizeof result);
    ImGui::SameLine();
    if (ImGui::Button(TId("Remove all", "rma").c_str())) RemoveItem(selected->pouch, selected->id.c_str(), 0, result, sizeof result);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%s", result);
}

static void ItemsPanel() {
    static std::vector<const CatalogItem*> sorted;
    if (sorted.empty()) {
        for (const CatalogItem& it : kItems) sorted.push_back(&it);
        std::sort(sorted.begin(), sorted.end(), [](const CatalogItem* a, const CatalogItem* b) { return strcmp(a->name, b->name) < 0; });
    }
    static const CatalogItem* selected;
    static char filter[32], result[96];
    static int amount = 10;

    Section(T("Add materials and Zonai devices"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Pick an item and an amount. If you have it, the stack goes up (max 999); if not, it goes into a free slot."));
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(220 * ImGui::GetStyle().FontScaleMain);
    ImGui::InputTextWithHint("##itemfilter", T("Search items"), filter, sizeof filter);
    std::string f = filter;
    for (char& c : f) c = (char)tolower((unsigned char)c);

    // Fixed height, so the Remove section fits below.
    ImGui::BeginChild("items", ImVec2(0, 240 * ImGui::GetStyle().FontScaleMain), ImGuiChildFlags_Borders);
    for (const CatalogItem* it : sorted) {
        std::string n = it->name;
        for (char& c : n) c = (char)tolower((unsigned char)c);
        if (!f.empty() && n.find(f) == std::string::npos) continue;
        char text[96];
        snprintf(text, sizeof text, "%s##%s", it->name, it->id);
        if (ImGui::Selectable(text, selected == it, ImGuiSelectableFlags_AllowOverlap)) selected = it;
        ImGui::SameLine(300 * ImGui::GetStyle().FontScaleMain);
        ImGui::TextColored(kMuted, "%s", strcmp(it->pouch, "SpecialParts") ? T("material") : T("Zonai device"));
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(160 * ImGui::GetStyle().FontScaleMain);
    ImGui::InputInt("Amount", &amount, 1, 10);
    amount = std::clamp(amount, 1, kMaxStack);
    ImGui::BeginDisabled(!selected);
    if (ImGui::Button(selected ? (std::string(T("Add ")) + selected->name + "###add_item").c_str() : TId("Add", "add_item").c_str())) AddItem(*selected, amount, result, sizeof result);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%s", result);

    ImGui::Spacing();
    RemoveItemsPanel();
}

// ---------- Buffs page: meal creator, item multiplier ----------
// Meal creator (2026-11-08, built, untested): writes a cooked dish into the first free Food pouch slot with your own
// numbers. Food pouch columns (Pouch.Food.Content.*, 120 slots): Name, StockNum, Price, Effect.Type (EnumArray,
// murmur3 of the effect name), Effect.Level, Effect.Time (seconds), LifeRecover (quarter hearts), MaterialName (5 per
// meal, Str64Array of 600). The one meal in any save so far: Item_Cook_C_17 x1, price 8, StaminaRecover level 2,
// time 0, life 0, five ingredient names. Effects offered = the 20 CureEffectType values PouchActorInfo uses (the enum
// also allows every armor effect, but those have no cooking text; missing text locked the pause menu once before).
struct MealDish { const char* id; const char* name; };
static const Table<MealDish> kMeals{L"meals.tsv", 2, [](const Row& f) { return MealDish{Keep(f[0]), Keep(f[1])}; }};
struct MealEffect { const char* id; const char* name; bool timed; int maxLevel; const char* levelHint; };
static const MealEffect kMealEffects[] = {
    {"None", "No buff", false, 0, ""},
    {"LifeMaxUp", "Hearty (extra hearts)", false, 120, "extra hearts, in quarter hearts (a raw Hearty Salmon is 8)"},
    {"StaminaRecover", "Energizing (refills stamina)", false, 30, "stamina refilled (an Energizing Elixir from 2 bugs is 2)"},
    {"ExStaminaMaxUp", "Enduring (extra stamina)", false, 30, "extra stamina"},
    {"LifeRepair", "Sunny (heals gloom damage)", false, 30, "gloom-damaged hearts healed"},
    {"AttackUp", "Mighty (attack up)", true, 3, "1 low, 2 mid, 3 high"},
    {"DefenseUp", "Tough (defense up)", true, 3, "1 low, 2 mid, 3 high"},
    {"QuietnessUp", "Sneaky (stealth up)", true, 3, "1 low, 2 mid, 3 high"},
    {"AllSpeed", "Hasty (speed up)", true, 3, "1 low, 2 mid, 3 high"},
    {"ResistHot", "Chilly (heat resistance)", true, 2, "1 low, 2 high"},
    {"ResistCold", "Spicy (cold resistance)", true, 2, "1 low, 2 high"},
    {"ResistElectric", "Electro (shock resistance)", true, 3, "1 low, 2 mid, 3 high"},
    {"ResistBurn", "Fireproof (no burning)", true, 2, "1 low, 2 high"},
    {"LightEmission", "Bright (Link glows)", true, 3, "1 low, 2 mid, 3 high"},
    {"NotSlippy", "Sticky (no slipping in rain)", true, 3, "1 low, 2 mid, 3 high"},
    {"SwimSpeedUp", "Swim speed up", true, 3, "1 low, 2 mid, 3 high"},
    {"MiasmaGuard", "Gloom resistance", true, 3, "1 low, 2 mid, 3 high"},
    {"AttackUpCold", "Attack up in the cold", true, 3, "1 low, 2 mid, 3 high"},
    {"AttackUpHot", "Attack up in the heat", true, 3, "1 low, 2 mid, 3 high"},
    {"AttackUpThunderstorm", "Attack up in thunderstorms", true, 3, "1 low, 2 mid, 3 high"},
};

static bool CreateMeal(const MealDish& dish, const MealEffect& fx, int quarterHearts, int level, int seconds, int count,
                       char* result, size_t resultSize) {
    std::vector<GameData::PouchItem> have;
    int capacity = 0;
    if (!GameData::PouchList("Food", "StockNum", have, &capacity)) { snprintf(result, resultSize, "Inventory not found yet"); return false; }
    int slot = (int)have.size();
    if (slot >= capacity) { snprintf(result, resultSize, "The food pouch is full"); return false; }
    bool timed = fx.timed;
    // Everything before the name, so the game never sees the new meal with an empty slot's -1s.
    bool ok = GameData::SetPouchInt("Food", "StockNum", slot, count) &&
              GameData::SetPouchInt("Food", "Price", slot, 10) &&
              GameData::SetPouchInt("Food", "LifeRecover", slot, quarterHearts) &&
              GameData::SetPouchInt("Food", "Effect.Level", slot, fx.maxLevel ? level : 0) &&
              GameData::SetPouchInt("Food", "Effect.Time", slot, timed ? seconds : 0) &&
              GameData::SetEnumArray("Pouch.Food.Content.Effect.Type", slot, GameData::Hash(fx.id));
    for (int k = 0; k < 5 && ok; k++) ok = GameData::SetStrArray("Pouch.Food.Content.MaterialName", slot * 5 + k, "");
    if (ok) ok = GameData::SetPouchName("Food", slot, dish.id);
    snprintf(result, resultSize, ok ? "Added %d %s" : "Couldn't write the meal", count, dish.name);
    Log("meals: %s %s x%d into food slot %d: %d quarter hearts, %s level %d, %d s", ok ? "added" : "FAILED", dish.id, count,
        slot, quarterHearts, fx.id, level, timed ? seconds : 0);
    return ok;
}

static void MealCreatorPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    static std::vector<const MealDish*> sorted;
    if (sorted.empty()) {
        for (const MealDish& m : kMeals) sorted.push_back(&m);
        std::sort(sorted.begin(), sorted.end(), [](const MealDish* a, const MealDish* b) { return strcmp(a->name, b->name) < 0; });
    }
    static const MealDish* dish;
    static char filter[32], result[96];
    static int effect = 5, level = 3, minutes = 30, hearts = 20, count = 1;
    Section(T("Meal creator"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Pick a dish, then choose what it does. It goes into your food pouch; eat it to get the buff."));
    ImGui::PopStyleColor();
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##mealfilter", T("Search dishes"), filter, sizeof filter);
    std::string f = filter;
    for (char& c : f) c = (char)tolower((unsigned char)c);
    ImGui::BeginChild("meals", ImVec2(0, 260 * sc), ImGuiChildFlags_Borders);  // its own tab now: room for more
    for (const MealDish* m : sorted) {
        std::string n = m->name;
        for (char& c : n) c = (char)tolower((unsigned char)c);
        if (!f.empty() && n.find(f) == std::string::npos) continue;
        char text[96];
        snprintf(text, sizeof text, "%s##%s", m->name, m->id);
        if (ImGui::Selectable(text, dish == m)) dish = m;
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(260 * sc);
    ImGui::SliderInt(TId("Hearts restored", "meal_hearts").c_str(), &hearts, 0, 40, hearts ? T("%d hearts") : T("none"));
    ImGui::SetNextItemWidth(260 * sc);
    if (ImGui::BeginCombo(TId("Buff", "meal_buff").c_str(), T(kMealEffects[effect].name))) {
        for (int i = 0; i < (int)(sizeof kMealEffects / sizeof kMealEffects[0]); i++)
            if (ImGui::Selectable(T(kMealEffects[i].name), i == effect)) effect = i;
        ImGui::EndCombo();
    }
    const MealEffect& fx = kMealEffects[effect];
    if (fx.maxLevel) {
        level = std::clamp(level, 1, fx.maxLevel);
        ImGui::SetNextItemWidth(260 * sc);
        ImGui::SliderInt(TId("Level", "meal_level").c_str(), &level, 1, fx.maxLevel);
        ImGui::TextDisabled(T("Level: %s"), T(fx.levelHint));
    }
    if (fx.timed) {
        ImGui::SetNextItemWidth(260 * sc);
        ImGui::SliderInt(TId("Lasts", "meal_lasts").c_str(), &minutes, 1, 60, T("%d min"));
    }
    ImGui::SetNextItemWidth(160 * sc);
    ImGui::InputInt(TId("How many", "meal_count").c_str(), &count, 1, 5);
    count = std::clamp(count, 1, 99);
    ImGui::BeginDisabled(!dish);
    if (ImGui::Button(dish ? (std::string(T("Add ")) + dish->name + "###add_dish").c_str() : TId("Pick a dish", "add_dish").c_str()))
        CreateMeal(*dish, fx, hearts * 4, level, minutes * 60, count, result, sizeof result);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%s", result);
}

// Item multiplier (2026-11-08, built, untested): every 0.1 s the stacks in the Material, Zonai device (SpecialParts)
// and Arrow pouches, plus Poes (KeyItem MinusRupee_00; Large / Grand Poes add 5 / 20 of it), are summed by name;
// when one goes up (a pickup, a drop, a chest, a shop), the increase is added (multiplier - 1) more times, capped at
// 999. Weapons, bows, shields, armor, food and other key items are left alone. A fresh snapshot is taken (nothing
// multiplied) after the Items page writes, when Link's actor changes (a save was loaded), when more than 8 names go
// up at once (a reload), and while the game is paused (menus, loading).
static bool g_itemMultOn;
static int g_itemMult = 2;

static void TickItemMultiplier() {
    static double next;
    static std::map<std::string, int> last;  // "pouch/name" -> count
    static uintptr_t lastProc;
    double now = GetTickCount64() / 1000.0;
    if (now < next) return;
    next = now + 0.1;
    if (!g_itemMultOn || g_itemMult < 2) { last.clear(); return; }
    uintptr_t proc = GameData::LinkProc();
    if (!proc) { last.clear(); return; }
    if (proc != lastProc) { lastProc = proc; last.clear(); }
    struct Hit { const char* pouch; int slot; std::string key; int was, now; };
    std::map<std::string, int> cur;
    std::vector<Hit> ups;
    static const char* const pouches[] = {"Material", "SpecialParts", "Arrow", "KeyItem"};
    for (const char* pouch : pouches) {
        std::vector<GameData::PouchItem> have;
        int capacity = 0;
        if (!GameData::PouchList(pouch, "StockNum", have, &capacity)) return;  // half a snapshot would look like gains
        for (const GameData::PouchItem& it : have) {
            if (!strcmp(pouch, "KeyItem") && strcmp(it.name, "MinusRupee_00")) continue;  // Poes only
            if (it.value < 0) continue;
            std::string key = std::string(pouch) + "/" + it.name;
            cur[key] += it.value;
            auto old = last.find(key);
            int was = old == last.end() ? 0 : old->second;
            if (it.value > was && !last.empty()) ups.push_back({pouch, it.slot, key, was, it.value});
        }
    }
    bool resnap = g_itemMultResnap.exchange(false) || last.empty() || ups.size() > 8 || GameData::PauseActive(0);
    if (!resnap) {
        for (const Hit& h : ups) {
            int gain = h.now - h.was;
            int target = std::min(kMaxStack, h.now + gain * (g_itemMult - 1));
            if (target > h.now && GameData::SetPouchInt(h.pouch, "StockNum", h.slot, target)) {
                cur[h.key] += target - h.now;
                Log("multiplier: %s +%d -> %d (x%d)", h.key.c_str(), gain, target, g_itemMult);
            }
        }
    }
    last.swap(cur);
}

static void ItemMultiplierPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    Section(T("Item multiplier"));
    ImGui::Checkbox(TId("Multiply pickups", "mult_pickups").c_str(), &g_itemMultOn);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::SliderInt("##itemmult", &g_itemMult, 2, 10, "x%d");
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Whatever you pick up (materials, Zonai devices, arrows and Poes) arrives that many times over, up "
                       "to 999 a stack. Weapons, shields, bows, armor, meals and key items stay as they are. Shop "
                       "purchases count as pickups too."));
    ImGui::PopStyleColor();
}

// Active buff (2026-11-08): Link's live meal buff is GameData::CookBuff() (his buff component, found by its key list):
// type = position in the game's cook-effect enum (its text in main's data at Ghidra 0x710364ec00: "None, ResistHot,
// ResistBurn, ..."; confirmed: a Mighty meal read 14 = AttackUp), level, and time left in frames (30 a second).
// Game data PlayerStatus.CookBuff / CookBuffLv / CookBuffTime are only copies of it: the first build wrote those, they
// held but nothing happened (user: "give buff didn't work"), and a write to CookBuffTime was put back at once.
static const char* const kCookEnum[] = {
    "None", "ResistHot", "ResistBurn", "ResistCold", "ResistElectric", "ResitLightning", "ResistFreeze", "ResistAncient",
    "SwimSpeedUp", "DecreaseSwimStamina", "SpinAttack", "ClimbWaterfall", "ClimbSpeedUp", "ClimbSpeedUpOnlyHorizontaly",
    "AttackUp", "AttackUpCold", "AttackUpHot", "AttackUpThunderstorm", "AttackUpDark", "AttackUpBone", "QuietnessUp",
    "SandMoveUp", "SnowMoveUp", "WakeWind", "TwiceJump", "EmergencyAvoid", "DefenseUp", "AllSpeed", "MiasmaGuard",
    "MaskBokoblin", "MaskMoriblin", "MaskLizalfos", "MaskLynel", "YigaDisguise", "StalDisguise", "LifeRecover",
    "LifeMaxUp", "StaminaRecover", "ExStaminaMaxUp", "LifeRepair", "DivingMobilityUp", "NotSlippy", "Moisturizing",
    "LightEmission", "RupeeGuard", "FallResist", "SwordBeamUp", "VisualizeLife", "NightMoveSpeedUp", "NightGlow",
    "DecreaseWallJumpStamina", "DecreaseChargeAttackStamina", "EmitTerror", "NoBurning", "NoFallDamage", "NoSlip",
    "RupeeGuardRate", "MaskAll", "DecreaseZonauEnergy", "ZonauEnergyHealUp", "MaskHorablin", "MiasmaDefenseUp",
    "ChargePowerUpCold", "ChargePowerUpHot", "ChargePowerUpThunderstorm", "LightFootprint", "SoulPowerUpLightning",
    "SoulPowerUpWater", "SoulPowerUpWind", "SoulPowerUpFire", "SoulPowerUpSpirit", "EnableUseSwordBeam"};
static const int kCookEnumCount = sizeof kCookEnum / sizeof kCookEnum[0];
static const float kBuffFps = 30.0f;  // the buff timer counts frames

static int CookEnumIndex(const char* id) {
    for (int i = 0; i < kCookEnumCount; i++) if (!strcmp(kCookEnum[i], id)) return i;
    return -1;
}

static const char* CookBuffName(int32_t v) { return v >= 0 && v < kCookEnumCount ? kCookEnum[v] : "?"; }

static bool g_buffHold;
static int g_buffHoldType, g_buffHoldLv;
static float g_buffHoldFrames;

// Writes the live buff the way eating sets it: level and time first, then the type; the "last meal" block gets the
// same values (it holds the full time, so the game has a sane total).
static bool ApplyBuff(int type, int lv, float frames) {
    GameData::CookBuffState* last = nullptr;
    GameData::CookBuffState* s = GameData::CookBuff(&last);
    if (!s) return false;
    s->level = lv;
    s->frames = s->frames2 = frames;
    s->type = type;
    if (type > 0 && last) { last->level = lv; last->frames = frames; last->type = type; }
    return true;
}

// Every second: log changes and, with "Keep it running", put the chosen buff back at full time.
static void TickBuff() {
    static double next;
    static int32_t lastB = -1, lastL = -1;
    double now = GetTickCount64() / 1000.0;
    if (now < next) return;
    next = now + 1.0;
    GameData::CookBuffState* s = GameData::CookBuff();
    if (!s) return;
    if (s->type != lastB || s->level != lastL) {
        Log("buff: %d (%s), level %d, %.0f s left", s->type, CookBuffName(s->type), s->level, s->frames / kBuffFps);
        lastB = s->type; lastL = s->level;
    }
    if (g_buffHold && (s->type != g_buffHoldType || s->level != g_buffHoldLv || s->frames < g_buffHoldFrames - 2 * kBuffFps)) {
        ApplyBuff(g_buffHoldType, g_buffHoldLv, g_buffHoldFrames);
        lastB = g_buffHoldType; lastL = g_buffHoldLv;
    }
}

static void ActiveBuffPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    static int effect = 5, level = 3, minutes = 30;
    static char result[96];
    Section(T("Active buff"));
    GameData::CookBuffState* s = GameData::CookBuff();
    if (!s) { ImGui::TextColored(kWarn, "%s", T("Looking for Link's buffs (play for a moment)...")); return; }
    ImGui::TextUnformatted(T("Now"));
    ImGui::SameLine();
    int secs = (int)(s->frames / kBuffFps);
    if (s->type == 0) ImGui::TextColored(kMuted, "%s", T("no buff"));
    else ImGui::TextColored(kAccent, T("%s, level %d, %d:%02d left"), T(CookBuffName(s->type)), s->level, secs / 60, secs % 60);

    ImGui::SetNextItemWidth(260 * sc);
    if (ImGui::BeginCombo(TId("Buff", "active_buff").c_str(), T(kMealEffects[effect].name))) {
        for (int i = 0; i < (int)(sizeof kMealEffects / sizeof kMealEffects[0]); i++)
            if (kMealEffects[i].timed && ImGui::Selectable(T(kMealEffects[i].name), i == effect)) effect = i;
        ImGui::EndCombo();
    }
    const MealEffect& fx = kMealEffects[effect];
    level = std::clamp(level, 1, fx.maxLevel);
    ImGui::SetNextItemWidth(260 * sc);
    ImGui::SliderInt(TId("Level", "active_level").c_str(), &level, 1, fx.maxLevel);
    ImGui::SetNextItemWidth(260 * sc);
    ImGui::SliderInt(TId("Lasts", "active_lasts").c_str(), &minutes, 1, 60, T("%d min"));
    int type = CookEnumIndex(fx.id);
    float frames = minutes * 60 * kBuffFps;
    if (ImGui::Button(TId("Give me this buff", "give_buff").c_str())) {
        bool ok = type > 0 && ApplyBuff(type, level, frames);
        snprintf(result, sizeof result, ok ? "Applied" : "Couldn't write it");
        Log("buff: gave %s (%d) level %d for %d min: %s", fx.id, type, level, minutes, ok ? "ok" : "FAILED");
        if (g_buffHold) { g_buffHoldType = type; g_buffHoldLv = level; g_buffHoldFrames = frames; }
    }
    ImGui::SameLine();
    if (ImGui::Button(TId("Clear buff", "clear_buff").c_str())) {
        g_buffHold = false;
        ApplyBuff(0, 0, 0.0f);
        snprintf(result, sizeof result, "Cleared");
    }
    ImGui::SameLine();
    if (ImGui::Checkbox(TId("Keep it running", "keep_buff").c_str(), &g_buffHold) && g_buffHold) {
        g_buffHoldType = type; g_buffHoldLv = level; g_buffHoldFrames = frames;
        ApplyBuff(type, level, frames);
    }
    if (result[0]) { ImGui::SameLine(); ImGui::TextColored(kAccent, "%s", T(result)); }
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Sets the meal buff Link has right now, as if he'd eaten it (replaces the one he has). Keep it "
                       "running holds it at full time."));
    ImGui::PopStyleColor();
}

// Weapon perks (2026-11-09, built, untested in-game): special properties some weapons carry (WeaponParam SubType),
// added to whatever melee weapon Link holds via GameData::HeldWeaponPerks (the weapon actor's 128-bit set; bit =
// position in the game's enum). Writes to the set held when made from outside (a Strong Zonaite Longsword took
// ChargeSpeedUp + DecreaseChargeAttackStamina); whether the game reads them for every effect is untested. The
// weapon's own bits are remembered and put back when a perk is unticked or Link switches weapons.
struct WeaponPerk { int bit; const char* label; const char* from; };
static const WeaponPerk kWeaponPerks[] = {
    {53, "Quicker charged attacks", "Soldier's sword / spear"},
    {49, "Charged attacks use less stamina", "Soldier's Claymore"},
    {55, "Powerful attacks on your last heart", "Knight's weapons"},
    {56, "Stronger flurry rush", "Royal weapons"},
    {46, "Stronger sneakstrikes", "Eightfold Blade"},
    {67, "Massive damage just before it breaks", "Royal Guard's weapons"},
    {59, "Fused materials hit much harder", "Gerudo weapons"},
    {60, "Stronger when wet", "Zora weapons"},
    {73, "Stronger with a Zonai device fused", "Zonaite weapons"},
    {48, "Fused Zonai devices use less energy", "Zonaite weapons"},
    {74, "Swings make a strong wind", "Feathered Spear"},
    {64, "Fused bursting materials can be reused", "Forest Dweller's weapons"},
    {47, "Breaks rocks more easily", "Cobble Crusher, Boulder Breaker"},
    {76, "High durability", "Sturdy sticks"},
};
static const int kWeaponPerkCount = sizeof kWeaponPerks / sizeof kWeaponPerks[0];
static bool g_perkOn[kWeaponPerkCount];

static void PerkMask(uint64_t m[2]) {
    m[0] = m[1] = 0;
    for (int i = 0; i < kWeaponPerkCount; i++)
        if (g_perkOn[i]) m[kWeaponPerks[i].bit / 64] |= 1ull << (kWeaponPerks[i].bit % 64);
}

// Every 0.25 s: the held weapon gets its own bits | the ticked perks. On a weapon change the previous one gets its own
// bits back (only if it still holds exactly what we wrote, so a reused block is never touched).
static uint64_t* g_perkBits;
static uint64_t g_perkOrig[2], g_perkWritten[2];
static void TickWeaponPerks() {
    static double next;
    double now = GetTickCount64() / 1000.0;
    if (now < next) return;
    next = now + 0.25;
    uint64_t mask[2];
    PerkMask(mask);
    bool any = mask[0] || mask[1];
    char name[64] = {};
    uint64_t* bits = (any || g_perkBits) ? GameData::HeldWeaponPerks(name, sizeof name) : nullptr;
    if (g_perkBits && bits != g_perkBits) {  // switched weapons (or it's gone): undo ours on the old one
        uint64_t cur[2];
        if (GameData::ReadMem((uintptr_t)g_perkBits, cur, 16) && cur[0] == g_perkWritten[0] && cur[1] == g_perkWritten[1])
            GameData::WriteMem((uintptr_t)g_perkBits, g_perkOrig, 16);
        g_perkBits = nullptr;
    }
    if (!bits) return;
    if (!g_perkBits) {
        g_perkBits = bits;
        g_perkOrig[0] = bits[0];
        g_perkOrig[1] = bits[1];
        if (any) Log("perks: %s has %016llx %016llx of its own", name, (unsigned long long)bits[1], (unsigned long long)bits[0]);
    }
    uint64_t want[2] = {g_perkOrig[0] | mask[0], g_perkOrig[1] | mask[1]};
    if (bits[0] != want[0] || bits[1] != want[1]) {
        bits[0] = want[0];
        bits[1] = want[1];
        Log("perks: %s now %016llx %016llx", name, (unsigned long long)want[1], (unsigned long long)want[0]);
    }
    g_perkWritten[0] = want[0];
    g_perkWritten[1] = want[1];
    if (!any) g_perkBits = nullptr;  // all unticked: the weapon has its own bits back, stop following it
}

static void WeaponPerksPanel() {
    Section(T("Weapon perks"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Special abilities some weapons have, added to whatever weapon Link is holding (swords, "
                       "claymores, spears). Untick to put the weapon back the way it was."));
    ImGui::PopStyleColor();
    char name[64] = {};
    uint64_t* bits = GameData::HeldWeaponPerks(name, sizeof name);
    if (bits) {
        ImGui::TextUnformatted(T("Holding"));
        ImGui::SameLine();
        ImGui::TextColored(kAccent, "%s", GearName(name));
        uint64_t own[2] = {g_perkBits == bits ? g_perkOrig[0] : bits[0], g_perkBits == bits ? g_perkOrig[1] : bits[1]};
        std::string has;
        for (const WeaponPerk& p : kWeaponPerks)
            if (own[p.bit / 64] >> (p.bit % 64) & 1) has += (has.empty() ? "" : ", ") + std::string(T(p.label));
        if (!has.empty()) ImGui::TextDisabled(T("Built in: %s"), has.c_str());
    } else {
        ImGui::TextDisabled("%s", T("Equip a sword, claymore or spear (looking for it...)"));
    }
    for (int i = 0; i < kWeaponPerkCount; i++) {
        ImGui::Checkbox(TId(kWeaponPerks[i].label, kWeaponPerks[i].label).c_str(), &g_perkOn[i]);
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", T(kWeaponPerks[i].from));
    }
    if (ImGui::Button(TId("All perks", "all_perks").c_str())) for (bool& b : g_perkOn) b = true;
    ImGui::SameLine();
    if (ImGui::Button(TId("No perks", "no_perks").c_str())) for (bool& b : g_perkOn) b = false;
}

// Buffs page (2026-11-09: sub-tabs instead of four sections stacked in one long scroll; user: "make the buffs tab
// easier to navigate"). "(on)" marks a tab with something switched on; "###" keeps each button's ID fixed. The item
// multiplier moved to the Cheats page (user, 2026-11-09).
static void BuffsPage() {
    static int tab;
    bool perks = false;
    for (bool b : g_perkOn) perks |= b;
    char t0[64], t1[64], t2[64];
    snprintf(t0, sizeof t0, "%s%s###buff", T("Active buff"), g_buffHold ? T(" (on)") : "");
    snprintf(t1, sizeof t1, "%s###meal", T("Meal creator"));
    snprintf(t2, sizeof t2, "%s%s###perks", T("Weapon perks"), perks ? T(" (on)") : "");
    const char* tabs[] = {t0, t1, t2};
    SubTabs("bufftabs", tabs, 3, tab);
    switch (tab) {
    case 0: ActiveBuffPanel(); break;
    case 1: MealCreatorPanel(); break;
    default: WeaponPerksPanel(); break;
    }
}

// ---------- Armory: add weapons, bows, shields and armor ----------
// A new gear row is written the way the game writes a fresh, unfused item (checked against a save): Life = full,
// ExtraLife 0, Effect.Value 0 and (weapons) 0x6796852b 0; RecordExtraLife, the shield's 0x7a20968b, the attachment
// names and Effect.Type ("None") already hold the empty slot's values. The name goes in last, so the game never sees
// the item with the empty slot's -1 durability. Armor is only a name. Usable gear slots are Pouch.<cat>.ValidNum[0].
struct GearEntry { const char* id; const char* name; int kind; int maxLife; int power; int stars; int part; };
static const Table<GearEntry> kGear{L"gear.tsv", 7, [](const Row& f) {
    return GearEntry{Keep(f[0]), Keep(f[1]), ToInt(f[2]), ToInt(f[3]), ToInt(f[4]), ToInt(f[5]), ToInt(f[6])};
}};
static const char* const kGearCat[4] = {"Weapon", "Bow", "Shield", "Armor"};

// Pristine vs decayed: the two versions of a weapon share a name; the decayed one (an ID in the 1xx range, e.g.
// Weapon_Sword_124 vs the pristine Weapon_Sword_024 Royal Broadsword, attack 10 vs 24) hits weaker. So within one
// kind, an item is pristine if a same-named one has lower attack, decayed if one has higher. 1 / -1 / 0.
static int GearCondition(const GearEntry& g) {
    static std::unordered_map<const GearEntry*, int> cond;
    if (cond.empty()) {
        std::map<std::pair<int, std::string>, std::pair<int, int>> range;  // (kind, name) -> lowest, highest attack
        for (const GearEntry& e : kGear) {
            auto key = std::make_pair(e.kind, std::string(e.name));
            auto it = range.find(key);
            if (it == range.end()) range[key] = {e.power, e.power};
            else { it->second.first = std::min(it->second.first, e.power); it->second.second = std::max(it->second.second, e.power); }
        }
        for (const GearEntry& e : kGear) {
            auto& r = range[{e.kind, e.name}];
            cond[&e] = e.kind == 3 || r.first == r.second ? 0 : e.power == r.second ? 1 : e.power == r.first ? -1 : 0;
        }
    }
    auto it = cond.find(&g);
    return it == cond.end() ? 0 : it->second;
}

static const GearEntry* FindGear(const char* id) {
    static std::unordered_map<std::string, const GearEntry*> byId;
    if (byId.empty()) for (const GearEntry& e : kGear) byId[e.id] = &e;
    auto it = byId.find(id);
    return it == byId.end() ? nullptr : it->second;
}

// "pristine" / "decayed" tag after a name, on the same line.
static void ConditionTag(const GearEntry* g) {
    int c = g ? GearCondition(*g) : 0;
    if (!c) return;
    ImGui::SameLine();
    ImGui::TextColored(c > 0 ? kPristine : kDecayed, c > 0 ? "pristine" : "decayed");
}
static const int kGearSlotMax[3] = {20, 14, 20};  // the most Hestu gives

static bool AddGear(const GearEntry& g, char* result, size_t size) {
    const char* cat = kGearCat[g.kind];
    std::vector<std::string> have;
    int capacity = 0;
    if (!GameData::PouchNames(cat, have, &capacity)) { snprintf(result, size, "Inventory not found yet"); return false; }
    int slot = (int)have.size(), usable = capacity;
    if (g.kind < 3) GameData::GetIntArray((std::string("Pouch.") + cat + ".ValidNum").c_str(), 0, 0, usable);
    else if (std::find(have.begin(), have.end(), std::string(g.id)) != have.end()) {
        snprintf(result, size, "You already have %s", g.name);
        return false;
    }
    if (slot >= usable || slot >= capacity) {
        snprintf(result, size, "No free %s slots (%d / %d). Add slots above.", g.kind == 3 ? "armor" : cat, slot, usable);
        return false;
    }
    bool ok = true;
    if (g.kind < 3) {
        ok = GameData::SetPouchInt(cat, "Life", slot, g.maxLife > 0 ? g.maxLife : 10) && GameData::SetPouchInt(cat, "Effect.Value", slot, 0);
        if (ok && g.kind != 1) ok = GameData::SetPouchInt(cat, "ExtraLife", slot, 0);
        if (ok && g.kind == 0) ok = GameData::SetIntArray(nullptr, 0x6796852b, slot, 0);
    }
    ok = ok && GameData::SetPouchName(cat, slot, g.id);
    snprintf(result, size, ok ? "Added %s" : "Couldn't add %s", g.name);
    Log("armory: %s %s to %s slot %d", ok ? "added" : "FAILED to add", g.id, cat, slot);
    return ok;
}

// "Slots: 9 used of 9  [-] [+]" for a gear pouch (usable slots = ValidNum[0]).
static void GearSlots(int kind, int used) {
    std::string key = std::string("Pouch.") + kGearCat[kind] + ".ValidNum";
    int32_t valid = 0;
    if (!GameData::GetIntArray(key.c_str(), 0, 0, valid)) return;
    ImGui::TextColored(used >= valid ? kWarn : kMuted, "%d of %d slots used", used, valid);
    ImGui::SameLine();
    ImGui::BeginDisabled(valid <= std::max(used, 1));
    if (ImGui::SmallButton(" - ")) GameData::SetIntArray(key.c_str(), 0, 0, valid - 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(valid >= kGearSlotMax[kind]);
    if (ImGui::SmallButton(" + ")) GameData::SetIntArray(key.c_str(), 0, 0, valid + 1);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(kMuted, "(max %d)", kGearSlotMax[kind]);
}

// Bonuses (Effect.Type = murmur3 of the internal name, Effect.Value = amount). Any of them can go on any item here,
// whatever SharpInfo allows the game to roll; one that doesn't fit (Quick shot on a sword) may simply do nothing.
struct Bonus { const char* id; const char* label; int defaultValue; };
static const Bonus kBonuses[] = {
    {"None", "No bonus", 0},
    {"AttackUp", "Attack up", 5},
    {"AttackUpPlus", "Attack up+ (yellow)", 10},
    {"DurabilityUp", "Durability up", 5},
    {"DurabilityUpPlus", "Durability up+ (yellow)", 10},
    {"GuardUp", "Guard up", 5},
    {"GuardUpPlus", "Guard up+ (yellow)", 10},
    {"FinishBlow", "Critical hit", 1},
    {"LongThrow", "Long throw", 1},
    {"RapidFire", "Quick shot", 1},
    {"FiveWay", "5-shot spread", 5},
    {"ThreeWayZoom", "Zoom", 1},
};
static const int kBonusCount = sizeof kBonuses / sizeof kBonuses[0];

static int BonusIndex(uint32_t type) {
    for (int i = 0; i < kBonusCount; i++) if (GameData::Hash(kBonuses[i].id) == type) return i;
    return -1;
}

// Armory -> "Your gear": your weapons, bows and shields with durability, bonus and (weapons) fuse durability to edit.
// Writes go to the pouch lists (data and copy). An equipped item's durability also lives on its loaded copy, which the
// game copies back, so durability is written to loaded copies of the same item too (as Repair does); a bonus change on
// the equipped item shows once it's re-equipped.
static void YourGearPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    static int cat = 0, selSlot = -1;
    static std::string selId;
    static const char* const cats[] = {"Weapons", "Bows", "Shields"};
    for (int i = 0; i < 3; i++) {
        if (i) ImGui::SameLine();
        if (ImGui::RadioButton(cats[i], cat == i)) { cat = i; selSlot = -1; }
    }
    const char* c = kGearCat[cat];
    std::string pre = std::string("Pouch.") + c + ".Content.";
    // The item in hand: the game copies its bonus and fuse back from the held actor every frame (tested: a bonus written
    // to the equipped slot was undone at once, its fuse value within 0.5 s; stored items keep what's written).
    int32_t equipped = -1;
    GameData::GetIntArray((std::string("Pouch.") + c + ".EquipIndex").c_str(), 0, 0, equipped);
    std::vector<GameData::PouchItem> items;
    if (!GameData::PouchGear(c, items)) { ImGui::TextColored(kWarn, "Looking for your inventory (play for a moment)..."); return; }
    if (items.empty()) { ImGui::TextColored(kMuted, "You don't have any %s.", cats[cat]); return; }

    // The list.
    float cardH = ImGui::GetFrameHeightWithSpacing() * 5 + ImGui::GetTextLineHeightWithSpacing() * 4 + 24 * sc;
    float listH = std::max(160 * sc, ImGui::GetContentRegionAvail().y - cardH);
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("yourgear", 3, tf, ImVec2(0, listH))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.5f);
        ImGui::TableSetupColumn("Durability", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("Bonus", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableHeadersRow();
        for (const GameData::PouchItem& it : items) {
            const GearEntry* g = FindGear(it.name);
            uint32_t type = 0;
            int32_t value = 0;
            GameData::GetEnumArray((pre + "Effect.Type").c_str(), it.slot, type);
            GameData::GetIntArray((pre + "Effect.Value").c_str(), 0, it.slot, value);
            int b = BonusIndex(type);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char label[112];
            snprintf(label, sizeof label, "%s##slot%d", g ? g->name : it.name, it.slot);
            if (ImGui::Selectable(label, selSlot == it.slot, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
                selSlot = it.slot;
                selId = it.name;
            }
            ConditionTag(g);
            if (it.slot == equipped) { ImGui::SameLine(); ImGui::TextColored(kAccent, "equipped"); }
            ImGui::TableNextColumn();
            int full = g ? g->maxLife : 0;
            ImGui::TextColored(full && it.value < full ? kWarn : kText, full ? "%d / %d" : "%d", it.value, full);
            ImGui::TableNextColumn();
            if (b > 0) ImGui::TextColored(kAccent, "%s +%d", kBonuses[b].label, value);
            else ImGui::TextColored(kMuted, b == 0 ? "-" : "?");
        }
        ImGui::EndTable();
    }

    // The editor for the selected item (only while that slot still holds the same item).
    ImGui::Spacing();
    ImGui::BeginChild("gearedit", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const GameData::PouchItem* sel = nullptr;
    for (const GameData::PouchItem& it : items) if (it.slot == selSlot && selId == it.name) sel = &it;
    if (!sel) { ImGui::TextColored(kMuted, "Pick an item to edit it."); ImGui::EndChild(); return; }
    const GearEntry* g = FindGear(sel->name);
    int full = g ? g->maxLife : 0;
    if (g_fontBold) ImGui::PushFont(g_fontBold);
    ImGui::TextColored(kText, "%s", g ? g->name : sel->name);
    if (g_fontBold) ImGui::PopFont();
    ConditionTag(g);
    if (g) { ImGui::SameLine(); ImGui::TextColored(kMuted, "  %s %d, full durability %d", cat == 2 ? "guard" : "attack", g->power, full); }

    float w = 240 * sc;
    // Durability.
    int life = sel->value;
    ImGui::SetNextItemWidth(w);
    if (ImGui::SliderInt("Durability", &life, 1, std::max(500, full * 4), "%d", ImGuiSliderFlags_Logarithmic) && life >= 1) {
        GameData::SetPouchLife(c, sel->slot, life);
        for (const GameData::Gear& lg : GameData::GearList())
            if (!strcmp(lg.name, sel->name)) GameData::SetGearLife(lg, life, lg.extraLife);
    }
    if (full) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Full")) {
            GameData::SetPouchLife(c, sel->slot, full);
            for (const GameData::Gear& lg : GameData::GearList())
                if (!strcmp(lg.name, sel->name)) GameData::SetGearLife(lg, full, lg.extraLife);
        }
    }

    // Bonus (not on the item in hand: the game would put its own back at once).
    bool inHand = sel->slot == equipped;
    uint32_t type = 0;
    int32_t value = 0;
    GameData::GetEnumArray((pre + "Effect.Type").c_str(), sel->slot, type);
    GameData::GetIntArray((pre + "Effect.Value").c_str(), 0, sel->slot, value);
    int b = std::max(0, BonusIndex(type));
    ImGui::BeginDisabled(inHand);
    ImGui::SetNextItemWidth(w);
    if (ImGui::BeginCombo("Bonus", kBonuses[b].label)) {
        for (int i = 0; i < kBonusCount; i++) {
            if (ImGui::Selectable(kBonuses[i].label, i == b)) {
                GameData::SetEnumArray((pre + "Effect.Type").c_str(), sel->slot, GameData::Hash(kBonuses[i].id));
                if (i == 0) GameData::SetIntArray((pre + "Effect.Value").c_str(), 0, sel->slot, 0);
                else if (b == 0 || value <= 0) GameData::SetIntArray((pre + "Effect.Value").c_str(), 0, sel->slot, kBonuses[i].defaultValue);
                b = i;
            }
            if (i == b) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::BeginDisabled(b == 0);
    int amount = std::max(0, value);
    ImGui::SetNextItemWidth(w);
    if (ImGui::SliderInt("Bonus amount", &amount, 0, 120)) GameData::SetIntArray((pre + "Effect.Value").c_str(), 0, sel->slot, amount);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (inHand) {
        GameData::GearList();  // keeps the loaded-copy list fresh for the fuse slider below
        ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
        ImGui::TextWrapped("You're holding this one, and the game keeps its bonus on the item in hand. Switch to another one, change the bonus, then equip it again.");
        ImGui::PopStyleColor();
    }

    // Fuse durability (weapons that have something fused: RecordExtraLife >= 0). The held weapon's fuse lives on its
    // loaded copy (the life holder's third value; a live write there survived saving), so that's written too.
    if (cat == 0) {
        int32_t extra = 0, record = -1;
        GameData::GetIntArray((pre + "RecordExtraLife").c_str(), 0, sel->slot, record);
        GameData::GetIntArray((pre + "ExtraLife").c_str(), 0, sel->slot, extra);
        if (record >= 0) {
            int e = std::max(0, extra);
            ImGui::SetNextItemWidth(w);
            if (ImGui::SliderInt("Fuse durability", &e, 0, std::max(100, record))) {
                if (e > record) GameData::SetPouchInt(c, "RecordExtraLife", sel->slot, e);
                GameData::SetPouchInt(c, "ExtraLife", sel->slot, e);
                if (inHand)
                    for (const GameData::Gear& lg : GameData::GearList())
                        if (!strcmp(lg.name, sel->name)) GameData::SetGearLife(lg, lg.life, e);
            }
        } else ImGui::TextColored(kMuted, "Nothing fused.");
    }
    ImGui::TextColored(kMuted, "Attack up adds its amount to the attack.");
    ImGui::EndChild();
}

static void ArmoryPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    static int tab = 0, part = 0;
    static const GearEntry* selected;
    static char filter[32], result[96];
    static std::vector<const GearEntry*> sorted[4];
    if (sorted[0].empty()) {
        for (const GearEntry& g : kGear) sorted[g.kind].push_back(&g);
        for (auto& v : sorted)
            std::sort(v.begin(), v.end(), [](const GearEntry* a, const GearEntry* b) {
                int c = strcmp(a->name, b->name);
                return c ? c < 0 : a->part != b->part ? a->part < b->part : a->stars < b->stars;
            });
    }

    Section(T("Armory"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Add weapons, bows, shields and armor straight to your inventory. Gear arrives at full durability."));
    ImGui::PopStyleColor();

    const char* tabs[] = {T("Weapons"), T("Bows"), T("Shields"), T("Armor"), T("Your gear")};
    if (SubTabs("armorytabs", tabs, 5, tab)) { selected = nullptr; result[0] = 0; }
    if (tab == 4) { YourGearPanel(); return; }

    std::vector<std::string> have;
    int capacity = 0;
    bool haveInv = GameData::PouchNames(kGearCat[tab], have, &capacity);
    if (!haveInv) ImGui::TextColored(kWarn, "%s", T("Looking for your inventory (play for a moment)..."));
    else if (tab < 3) GearSlots(tab, (int)have.size());
    else ImGui::TextColored(kMuted, T("%d armor pieces owned"), (int)have.size());

    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##gearfilter", T("Search"), filter, sizeof filter);
    if (tab == 3) {
        const char* parts[] = {T("All"), T("Head"), T("Body"), T("Legs")};
        for (int i = 0; i < 4; i++) { ImGui::SameLine(); if (ImGui::RadioButton(parts[i], part == i)) part = i; }
    }
    std::string f = filter;
    for (char& c : f) c = (char)tolower((unsigned char)c);

    // Sort: by name (as before), or strongest / longest-lasting first (armor: defense). Ties fall back to name order.
    static int sortBy[4];  // per tab: 0 name, 1 attack/guard/defense, 2 durability
    const char* statWord = tab == 2 ? "Guard" : tab == 3 ? "Defense" : "Attack";
    ImGui::TextColored(kMuted, "%s", T("Sort by"));
    ImGui::SameLine();
    if (ImGui::RadioButton(TId("Name", "sort_name").c_str(), sortBy[tab] == 0)) sortBy[tab] = 0;
    ImGui::SameLine();
    if (ImGui::RadioButton(TId(statWord, "sort_stat").c_str(), sortBy[tab] == 1)) sortBy[tab] = 1;
    if (tab < 3) { ImGui::SameLine(); if (ImGui::RadioButton(TId("Durability", "sort_dur").c_str(), sortBy[tab] == 2)) sortBy[tab] = 2; }
    std::vector<const GearEntry*> order = sorted[tab];
    if (sortBy[tab])
        std::stable_sort(order.begin(), order.end(), [&](const GearEntry* a, const GearEntry* b) {
            return sortBy[tab] == 1 ? a->power > b->power : a->maxLife > b->maxLife;
        });

    // List (name, stat, durability or stars, owned) filling the panel above the selected-item card.
    float below = ImGui::GetFrameHeightWithSpacing() * 3 + ImGui::GetTextLineHeightWithSpacing() * 2 + 24 * sc;  // the card
    float listH = std::max(200 * sc, ImGui::GetContentRegionAvail().y - below);
    const char* stat = tab == 0 ? "Attack" : tab == 1 ? "Attack" : tab == 2 ? "Guard" : "Defense";
    ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("gearlist", 4, tf, ImVec2(0, listH))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(T("Name"), ImGuiTableColumnFlags_WidthStretch, 4.0f);
        ImGui::TableSetupColumn(T(stat), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tab == 3 ? T("Upgrade") : T("Durability"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("##owned", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (const GearEntry* g : order) {
            if (tab == 3 && part && g->part != part) continue;
            std::string n = g->name;
            for (char& c : n) c = (char)tolower((unsigned char)c);
            if (!f.empty() && n.find(f) == std::string::npos) continue;
            int owned = (int)std::count(have.begin(), have.end(), std::string(g->id));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char label[112];
            snprintf(label, sizeof label, "%s##%s", g->name, g->id);
            if (ImGui::Selectable(label, selected == g, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
                selected = g;
                result[0] = 0;
            }
            ConditionTag(g);
            ImGui::TableNextColumn();
            ImGui::TextColored(kText, "%d", g->power);
            ImGui::TableNextColumn();
            if (tab == 3) {
                if (g->stars) ImGui::TextColored(kAccent, "%.*s", g->stars * 2, "* * * * * ");
                else ImGui::TextColored(kMuted, "%s", T("base"));
            } else ImGui::TextColored(kMuted, "%d", g->maxLife);
            ImGui::TableNextColumn();
            if (owned) ImGui::TextColored(kAccent, owned > 1 ? T("owned x%d") : T("owned"), owned);
        }
        ImGui::EndTable();
    }

    // The selected item, and the Add button.
    ImGui::Spacing();
    ImGui::BeginChild("gearcard", ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 2 + ImGui::GetTextLineHeightWithSpacing() + 16 * sc),
                      ImGuiChildFlags_Borders);
    if (!selected) ImGui::TextColored(kMuted, "%s", T("Pick something from the list."));
    else {
        if (g_fontBold) ImGui::PushFont(g_fontBold);
        ImGui::TextColored(kText, "%s", selected->name);
        if (g_fontBold) ImGui::PopFont();
        ConditionTag(selected);
        ImGui::SameLine();
        static const char* const partNames[] = {"", "head", "body", "legs"};
        if (tab == 3)
            ImGui::TextColored(kMuted, "  %s, defense %d, %d-star upgrade", partNames[selected->part], selected->power, selected->stars);
        else
            ImGui::TextColored(kMuted, "  %s %d, durability %d", stat, selected->power, selected->maxLife);
        ImGui::BeginDisabled(!haveInv);
        if (ImGui::Button(TId("Add to inventory", "armory_add").c_str())) AddGear(*selected, result, sizeof result);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextColored(strncmp(result, "Added", 5) ? kWarn : kAccent, "%s", result);
    }
    ImGui::EndChild();
}

// ---------- Spawning ----------
// Creates actors with the engine's create-actor function, guest 0x7000aae1f8 (Ghidra 0x7100aae1f8), called the way
// FUN_7100d20394 does:
//   x0 actor manager = *(*(0x700395e008)), x1 factory = *(0x7003965180), x2 0, x3 &name pointer, x4 &create args,
//   x5 0, x6 1, x7 0; stack: 0, 0, callback = *(0x7003965188), 0, &result code, 0, label, &link block, 8.
// Create args (0x98 bytes): position +0x00, 3x3 rotation +0x0C, scale +0x30, default string +0x40 (read
// unconditionally: the GOT slot 0x700395db78's value; null crashed in f_7000cc0440), byte 1 at +0x48 when the rotation
// is set, flags at +0x90 (4 | 1 position | 2 rotation). The link block's byte at +0x14 = 0 makes the factory's
// "connect to the creator" step a no-op. Everything lives in GameCall::Scratch below the paused thread's stack, and
// it must run on the game's main thread (from a worker it crashed).
//
// The call returns the actor's proc (state u32 +0x24, request flags u32 +0x28), created but parked at state 3. The
// proc state machine (FUN_710054cb00, run by FUN_710054c6c0 for procs queued in the proc manager's lists at
// mgr+0x3c0) only moves a state-3 proc on when a request bit is set (0x400000 = wake), and only queued procs:
// FUN_71003d45e0(mgr, proc) queues one, mgr = *(0x7003ad6d80). Woken this way, Bomb Flowers and Bokoblins appeared.
//
// Enemies only carry the gear their placement parameters name (map files: Dynamic.EquipmentUser_Weapon / _Bow /
// _Shield), so spawns pass the same parameters through the create args' list at +0x58, which FUN_710059ec50 copies:
// header {u32 capacity +0, entries* +8, i32 count +0x10}; entries 200 bytes {u32 type +0, char* name +8, i32 name
// buffer size +0x10, value +0x98}; types 1 string (value = char*), 2 s32, 3 4-byte, 4 bool, 5 vec3. Each mob's usual
// gear (most common in the map files) comes from extracted\enemy_equipment.tsv (tools\build_enemy_equipment.ps1).
struct MobInfo { const char* id; const char* name; int group; const char* weapon; const char* bow; const char* shield; };
static const Table<MobInfo> kMobs{L"mobs.tsv", 6, [](const Row& f) {
    return MobInfo{Keep(f[0]), Keep(f[1]), ToInt(f[2]), Keep(f[3]), Keep(f[4]), Keep(f[5])};
}};

struct SpawnRequest { char name[64]; int count; float distance; char gear[3][64]; };  // gear: weapon, bow, shield ("" = none)
static const char* const kGearParams[3] = {"EquipmentUser_Weapon", "EquipmentUser_Bow", "EquipmentUser_Shield"};
static SpawnRequest g_spawnReq;  // read by SpawnJob on the main thread; written only while no job is queued
static std::atomic<bool> g_spawnBusy;
static char g_spawnStatus[160] = "";

static uint64_t ReadGuest64(uint64_t a) {
    uint64_t v = 0;
    SIZE_T got = 0;
    ReadProcessMemory(GetCurrentProcess(), (void*)a, &v, 8, &got);
    return v;
}

// Creates one actor at pos facing yaw (radians about +y), with string parameters (gear[i] for kGearParams[i], empty
// ones skipped), and wakes it. Returns its proc, 0 on failure.
static uint64_t SpawnActor(void* cpu, const char* name, const float pos[3], float yaw, const char (*gear)[64], int* resultOut) {
    uint64_t s = GameCall::Scratch(cpu);
    memset((void*)s, 0, 0x600);
    strncpy((char*)s, name, 63);                          // +0x000 name
    *(uint64_t*)(s + 0x40) = s;                           // +0x040 pointer to the name (what x3 points at)
    uint8_t* args = (uint8_t*)(s + 0x80);                 // +0x080 create args
    memcpy(args, pos, 12);
    float* rot = (float*)(args + 0x0c);                   // rotation about y, row-major
    rot[0] = cosf(yaw); rot[2] = sinf(yaw); rot[4] = 1.0f; rot[6] = -sinf(yaw); rot[8] = cosf(yaw);
    float* scale = (float*)(args + 0x30);
    scale[0] = scale[1] = scale[2] = 1.0f;
    *(uint64_t*)(args + 0x40) = ReadGuest64(0x700395db78);
    args[0x48] = 1;
    *(uint32_t*)(args + 0x90) = 7;
    // +0x200 parameter list header, +0x220 three 200-byte entries, +0x480 their values (64 bytes each).
    uint8_t* list = (uint8_t*)(s + 0x200);
    *(uint32_t*)list = 3;
    *(uint64_t*)(list + 8) = s + 0x220;
    int n = 0;
    for (int i = 0; i < 3; i++) {
        if (!gear[i][0]) continue;
        uint8_t* e = (uint8_t*)(s + 0x220 + n * 200);
        char* value = (char*)(s + 0x480 + n * 64);
        snprintf(value, 64, "%s", gear[i]);
        *(uint32_t*)e = 1;                                // string
        *(uint64_t*)(e + 8) = (uint64_t)(e + 0x14);       // name, kept in the entry's own buffer
        *(int32_t*)(e + 0x10) = 0x80;
        snprintf((char*)(e + 0x14), 0x80, "%s", kGearParams[i]);
        *(uint64_t*)(e + 0x98) = (uint64_t)value;
        n++;
    }
    *(int32_t*)(list + 0x10) = n;
    if (n) *(uint64_t*)(args + 0x58) = s + 0x200;
    uint64_t linkBlock = s + 0x140;                       // +0x140 empty link (byte +0x14 = 0)
    int32_t* result = (int32_t*)(s + 0x1c0);              // +0x1c0 result code
    *result = -1;

    uint64_t mgr = ReadGuest64(ReadGuest64(0x700395e008));
    uint64_t factory = ReadGuest64(0x7003965180), callback = ReadGuest64(0x7003965188);
    uint64_t procMgr = ReadGuest64(0x7003ad6d80);
    if (!mgr || !factory || !callback || !procMgr || !*(uint64_t*)(args + 0x40)) {
        Log("spawn: missing pointers: manager %llx factory %llx callback %llx proc manager %llx", (unsigned long long)mgr,
            (unsigned long long)factory, (unsigned long long)callback, (unsigned long long)procMgr);
        *resultOut = -2;
        return 0;
    }
    uint64_t regs[8] = {mgr, factory, 0, s + 0x40, s + 0x80, 0, 1, 0};
    uint64_t stack[9] = {0, 0, callback, 0, (uint64_t)result, 0, 0x7002cc16a3 /* "createActorAndConnectSync" */, linkBlock, 8};
    uint64_t proc = GameCall::CallStack(cpu, 0x7000aae1f8, regs, stack, 9);
    *resultOut = *result;
    if (!proc) return 0;
    reinterpret_cast<std::atomic<uint32_t>*>(proc + 0x28)->fetch_or(0x400000);
    uint64_t a[2] = {procMgr, proc};
    GameCall::Call(cpu, 0x70003d45e0, 2, a);
    return proc;
}

// Spawns the request's actors in front of Link (the camera sits behind him, so camera -> Link is where he's looking),
// several in a small ring, each turned to face him.
static void SpawnJob(void* cpu) {
    const SpawnRequest& r = g_spawnReq;
    float link[3], cam[3];
    if (!GameData::LinkPos(link)) { strcpy(g_spawnStatus, "Couldn't find Link"); g_spawnBusy = false; return; }
    float dx = 0, dz = 1;
    if (GameData::CameraPos(cam)) {
        float fx = link[0] - cam[0], fz = link[2] - cam[2], len = sqrtf(fx * fx + fz * fz);
        if (len > 0.1f) { dx = fx / len; dz = fz / len; }
    }
    float centre[3] = {link[0] + dx * r.distance, link[1] + 1.0f, link[2] + dz * r.distance};
    int made = 0, lastResult = 0;
    // Groups go in rings about 2.5 m apart, each ring as full as 2.5 m spacing allows, so big groups don't pile up.
    int ring = 0, inRing = 0, ringSize = r.count > 1 ? std::min(r.count, 6) : 1;
    for (int i = 0; i < r.count; i++) {
        float p[3] = {centre[0], centre[1], centre[2]};
        if (r.count > 1) {
            if (inRing == ringSize) {
                ring++;
                inRing = 0;
                ringSize = std::min(r.count - i, (int)(6.2831853f * (2.0f + 2.5f * ring) / 2.5f));
            }
            float a = 6.2831853f * inRing / ringSize + ring * 0.5f, radius = 2.0f + 2.5f * ring;
            p[0] += cosf(a) * radius; p[2] += sinf(a) * radius;
            inRing++;
        }
        float yaw = atan2f(link[0] - p[0], link[2] - p[2]);  // +z forward turned toward Link
        if (SpawnActor(cpu, r.name, p, yaw, r.gear, &lastResult)) made++;
    }
    if (made) snprintf(g_spawnStatus, sizeof g_spawnStatus, "Spawned %d x %s", made, r.name);
    else snprintf(g_spawnStatus, sizeof g_spawnStatus, "Couldn't spawn %s (code %d)", r.name, lastResult);
    Log("spawn: %s, %.0f m ahead (%.1f, %.1f, %.1f)", g_spawnStatus, r.distance, centre[0], centre[1], centre[2]);
    g_spawnBusy = false;
}


// ---------- Carpet bombing (fly mode) ----------
// While flying, the attack button drops a Bomb Flower under Link (one per kBombEvery while held) that goes off when it
// lands. Spawned bombs never go off by themselves (launch tests: a Bomb Flower dropped from 3 m and a Time Bomb both
// just sat there), so each one is watched: once its proc is live (state +0x24 == 4) and its height (+0x2b8 of the
// position vec3 at +0x2b4, what the game's AI code reads) has stopped changing for kBombStill, it's detonated the way
// the AI node OneShotChemicalRequestDetonate does (execute FUN_710250c7c4): chemistry component =
// *(*(proc + 0x228) + 0x180), then guest 0x7001b34b0c(chem, 1, -1 = every element, &NaN position). Spawns and
// detonations share one main-thread job (actor creation needs the main thread, and it has one job slot).
static const char* const kBombActor = "BombFruit";
static const double kBombEvery = 0.2, kBombStill = 0.25, kBombMinAge = 0.5, kBombMaxAge = 10.0, kBombBossDelay = 0.4;
// Spawned g_bombDropBelow metres below Link's body (Cheats -> Movement slider, default 16): the Bomb Flower's blast is
// its chemistry's ExplodeElement BombFruit_ExplodeBlast -> DefaultExplodeBlast {ElementType Blast, AffectType
// Explosion, FireLevel StrongFire, Size 15}, and its material explodes when burned or blasted (IsBurnedExplosion,
// IsExplode), hence the chain reactions. At 1.5 m and then 5 m the blasts still reached him (user reports), so the
// default clears Size 15 even read as a radius in metres. Several bombs in one drop sit on a ring of kBombRing.
static const float kBombRing = 2.5f;
struct LiveBomb { uint64_t proc; double born, stillSince; float lastY; bool detonate; bool now; };  // now: set off as soon as live
static std::mutex g_bombLock;
static std::vector<LiveBomb> g_bombs;
static int g_bombSpawnsWanted;
static std::atomic<bool> g_bombJobQueued;
static double g_bombJobQueuedAt, g_bombLastDrop;

static void BombJob(void* cpu) {
    int spawns;
    std::vector<uint64_t> fire;
    {
        std::lock_guard<std::mutex> lk(g_bombLock);
        spawns = g_bombSpawnsWanted;
        g_bombSpawnsWanted = 0;
        for (LiveBomb& b : g_bombs)
            if (b.detonate) { fire.push_back(b.proc); b.proc = 0; }
        g_bombs.erase(std::remove_if(g_bombs.begin(), g_bombs.end(), [](const LiveBomb& b) { return !b.proc; }), g_bombs.end());
    }
    for (uint64_t proc : fire) {
        // Re-checked here on the main thread, right before the call: a crash (2026-11-05, access violation in
        // f_70008b53b0 under the actor update) most likely came from detonating a bomb a neighbouring blast had
        // already set off (Bomb Flowers chain-react), i.e. touching an actor on its way out. So: still a live
        // BombFruit proc (state 4) and not marked for deletion (request flags +0x28 bit 0x20000).
        char name[16] = {};
        SIZE_T got = 0;
        uint64_t namePtr = ReadGuest64(proc + 0x18);
        uint32_t state = ReadGuest32(proc + 0x24), flags = ReadGuest32(proc + 0x28);
        bool live = ReadGuest64(proc) == 0x7003633078 && namePtr &&
                    ReadProcessMemory(GetCurrentProcess(), (void*)namePtr, name, sizeof name - 1, &got) && !strcmp(name, kBombActor) &&
                    state == 4 && !(flags & 0x20000);
        uint64_t comps = live ? ReadGuest64(proc + 0x228) : 0, chem = comps ? ReadGuest64(comps + 0x180) : 0;
        if (!chem) { Log("bombs: %llx skipped (state %u, flags %x)", (unsigned long long)proc, state, flags); continue; }
        Log("bombs: detonating %llx", (unsigned long long)proc);
        uint64_t nanPos = GameCall::Scratch(cpu) + 0x700;
        float nan3[3] = {NAN, NAN, NAN};
        memcpy((void*)nanPos, nan3, sizeof nan3);
        uint64_t args[4] = {chem, 1, 0xffffffff, nanPos};
        GameCall::Call(cpu, 0x7001b34b0c, 4, args);
    }
    float link[3];
    if (spawns > 0 && GameData::LinkPos(link)) {
        static const char kNoGear[3][64] = {};
        float turn = (rand() / (float)RAND_MAX) * 6.2831853f;  // a random start angle so drops don't all line up
        for (int i = 0; i < spawns; i++) {
            float a = turn + 6.2831853f * i / spawns, r = spawns > 1 ? kBombRing : 0.0f;
            float p[3] = {link[0] + cosf(a) * r, link[1] - g_bombDropBelow, link[2] + sinf(a) * r};
            int result = 0;
            uint64_t proc = SpawnActor(cpu, kBombActor, p, 0.0f, kNoGear, &result);
            if (!proc) { Log("bombs: spawn failed (code %d)", result); continue; }
            Log("bombs: dropped %llx at (%.1f, %.1f, %.1f)", (unsigned long long)proc, p[0], p[1], p[2]);
            std::lock_guard<std::mutex> lk(g_bombLock);
            if (g_bombs.size() < 48) g_bombs.push_back({proc, NowSeconds(), 0, p[1], false});
        }
    }
    g_bombJobQueued = false;
}

static void TickBombs() {
    double now = NowSeconds();
    bool want = false;
    {
        std::lock_guard<std::mutex> lk(g_bombLock);
        // Carpet bomb (Cheats -> Movement, off by default): a drop of g_bombsPerDrop bombs every kBombEvery while flying
        // with the attack button held.
        if (g_carpetBomb && g_flyOn && InputAttackHeld() && now - g_bombLastDrop >= kBombEvery) {
            g_bombLastDrop = now;
            g_bombSpawnsWanted += std::clamp(g_bombsPerDrop, 1, 10);
        }
        // Landed (height steady for kBombStill once live), or too old: set it off.
        for (LiveBomb& b : g_bombs) {
            if (b.detonate) continue;
            uint32_t state = 0;
            float y = 0;
            SIZE_T got = 0;
            // Still our bomb? Its memory can be reused by another actor once it's gone, so check the proc type and
            // name too before ever detonating it.
            char name[16] = {};
            uint64_t namePtr = ReadGuest64(b.proc + 0x18);
            bool ours = ReadGuest64(b.proc) == 0x7003633078 && namePtr &&
                        ReadProcessMemory(GetCurrentProcess(), (void*)namePtr, name, sizeof name - 1, &got) && !strcmp(name, kBombActor);
            if (ours && (ReadGuest32(b.proc + 0x28) & 0x20000)) ours = false;  // being deleted (e.g. a neighbour's blast)
            if (!ours || !ReadProcessMemory(GetCurrentProcess(), (void*)(b.proc + 0x24), &state, 4, &got) ||
                !ReadProcessMemory(GetCurrentProcess(), (void*)(b.proc + 0x2b8), &y, 4, &got) || state > 6) {
                b.proc = 0;  // gone (picked up, already exploded, despawned)
                continue;
            }
            double age = now - b.born;
            // A bomb placed on a boss (KillJob): no falling to wait for, but set off ~10 ms after spawning it didn't hurt
            // Phantom Ganon (final fight; health stayed 1 of 450), so give it a moment to be in the world first.
            if (b.now && state == 4 && age > kBombBossDelay) b.detonate = true;
            if (state == 4 && age > kBombMinAge) {
                if (fabsf(y - b.lastY) < 0.02f) { if (!b.stillSince) b.stillSince = now; }
                else b.stillSince = 0;
                if (b.stillSince && now - b.stillSince >= kBombStill) b.detonate = true;
            }
            if (age > kBombMaxAge) b.detonate = true;
            b.lastY = y;
        }
        g_bombs.erase(std::remove_if(g_bombs.begin(), g_bombs.end(), [](const LiveBomb& b) { return !b.proc; }), g_bombs.end());
        for (const LiveBomb& b : g_bombs) want |= b.detonate;
        want |= g_bombSpawnsWanted > 0;
    }
    if (g_bombJobQueued && now - g_bombJobQueuedAt > 1.0) g_bombJobQueued = false;  // lost in the shared job slot
    if (want && !g_bombJobQueued.exchange(true)) {
        g_bombJobQueuedAt = now;
        GameCall::RunOnMainThread(BombJob);
    }
}

// ---------- Kill nearby enemies ----------
// The way the AI node OneShotDeathRequestDeath does it (execute FUN_710251722c): death component =
// *(*(actor + 0x228) + 0x1c8) (FUN_71004f8e20), then FUN_7101b4b738(death, reason, 0, 0) -> guest 0x7001b4b738.
// The reason is an index into the name table at 0x710366f8b0: 0 AI, 1 AttachmentUseEffect, 2 AncientWeapon,
// 3/4 ChemicalCriticalHitFire/Ice, 5 Drowned, 6 Eaten, 7 PickedUp, 8 Exploded, 9 Burned, 10 Frozen, 11 Electrified,
// 12 Unequiped, 13 FallIntoAbyss, 14 Boiled, 15 PhysicsKinematicCollision, 16 LifeDepleted, 17 LifeCondition,
// 18 Melt, 19 Crushed, 20 ImaginaryAutoBuildedActorDeath. LifeDepleted (16) is an ordinary "out of health" death,
// so the actor's death procedure (effects, drops) runs as usual. Enemies are found on a background thread
// (GameData::EnemiesNear walks the actor ring); the requests run in one main-thread job.
static const uint64_t kRequestDeath = 0x7001b4b738;
static const uint32_t kDeathLifeDepleted = 16;
static float g_killRadius = 40.0f;
static std::atomic<bool> g_killBusy;
static double g_killStarted, g_killDone;
static char g_killStatus[96] = "";
static std::mutex g_killLock;
static std::vector<uintptr_t> g_killList;

static void KillJob(void* cpu) {
    std::vector<uintptr_t> list;
    { std::lock_guard<std::mutex> lk(g_killLock); list.swap(g_killList); }
    // Bosses: the Spawn page's boss list (mobs.inc group 1) or anything named *DungeonBoss*.
    static std::unordered_set<std::string> bossIds;
    if (bossIds.empty()) for (const MobInfo& m : kMobs) if (m.group == 1) bossIds.insert(m.id);
    int killed = 0, hit = 0;
    for (uintptr_t proc : list) {
        // Re-checked on the main thread: still a live proc (it may have died or been unloaded since the walk).
        uint32_t state = ReadGuest32(proc + 0x24);
        if (ReadGuest64(proc) != 0x7003633078 || state < 4 || state > 6) continue;
        char name[64] = {};
        SIZE_T got = 0;
        uint64_t namePtr = ReadGuest64(proc + 0x18);
        if (namePtr) ReadProcessMemory(GetCurrentProcess(), (void*)namePtr, name, sizeof name - 1, &got);
        uint64_t comps = ReadGuest64(proc + 0x228);
        // Fight controllers, not enemies, so never sent the death request. The final fight's
        // Enemy_Army_Manager_005_Uncleared holds the Phantom Ganon army's shared health bar (4500 = 10 x 450); its
        // Phantom Ganons only drain it by the damage they take, so killing them at 1 health left the bar up. Its
        // health written to 0 from outside held, and the fight moved on (user confirmed 2026-11-05).
        if (strstr(name, "Manager")) {
            uint64_t life = comps ? ReadGuest64(comps + 0x2f8) : 0, cur = life ? ReadGuest64(life + 0x1830) : 0;
            if (cur && *(int32_t*)(cur + 8) > 0) {
                Log("kill: %s health %d -> 0 (shared boss bar)", name, *(int32_t*)(cur + 8));
                *(int32_t*)(cur + 8) = 0;
                hit++;
            }
            continue;
        }
        bool boss = bossIds.count(name) || strstr(name, "DungeonBoss");
        if (!boss) {
            uint64_t death = comps ? ReadGuest64(comps + 0x1c8) : 0;
            uint64_t args[4] = {death, kDeathLifeDepleted, 0, 0};
            bool ok = death && (GameCall::Call(cpu, kRequestDeath, 4, args) & 1);
            if (ok) killed++;
            Log("kill: %s %s", name, ok ? "defeated" : "refused");
            continue;
        }
        // Bosses accept or refuse the request but don't die either way (their DeathReasonProcedures:
        // DungeonBossCommon ignores most reasons, the Rito boss all), and a health of 0 written from outside left the
        // boss standing and stuck before its next phase (user report): their phases and defeat run when they take a
        // hit. So: health to 1 through the QueryLifeGetLifeByActor chain (life = *(components + 0x2f8), current =
        // *(*(life + 0x1830) + 8)), then a Bomb Flower placed on it and set off as soon as it's live (TickBombs), a
        // real hit that the boss's own logic turns into its next phase or its defeat. Press again for each phase.
        uint64_t life = comps ? ReadGuest64(comps + 0x2f8) : 0, cur = life ? ReadGuest64(life + 0x1830) : 0;
        if (cur) *(int32_t*)(cur + 8) = 1;
        float p[3];
        if (!ReadProcessMemory(GetCurrentProcess(), (void*)(proc + 0x2b4), p, sizeof p, &got)) continue;
        p[1] += 1.0f;
        static const char kNoGear[3][64] = {};
        int result = 0;
        uint64_t bomb = SpawnActor(cpu, kBombActor, p, 0.0f, kNoGear, &result);
        if (bomb) {
            std::lock_guard<std::mutex> lk(g_bombLock);
            g_bombs.push_back({bomb, NowSeconds(), 0, p[1], false, true});
            hit++;
        }
        Log("kill: boss %s -> health 1 + bomb %s (code %d)", name, bomb ? "placed" : "failed", result);
    }
    if (hit) snprintf(g_killStatus, sizeof g_killStatus, "Defeated %d; %d boss%s / boss bar%s hit (press again for each phase)", killed, hit, hit > 1 ? "es" : "", hit > 1 ? "s" : "");
    else snprintf(g_killStatus, sizeof g_killStatus, "Defeated %d of %d", killed, (int)list.size());
    Log("kill: %d of %d enemies within %.0f m defeated, %d bosses hit", killed, (int)list.size(), g_killRadius, hit);
    g_killDone = NowSeconds();
    g_killBusy = false;
}

static void KillNearbyEnemies() {
    // Holding A repeated the button: five presses in half a second each put five more bombs on the bosses.
    if (NowSeconds() - g_killDone < 1.5) return;
    if (g_killBusy.exchange(true)) return;
    float link[3];
    if (!GameData::LinkPos(link)) { strcpy(g_killStatus, "Couldn't find Link"); g_killBusy = false; return; }
    g_killStarted = NowSeconds();
    strcpy(g_killStatus, "Looking for enemies...");
    float radius = g_killRadius;
    std::thread([link0 = link[0], link1 = link[1], link2 = link[2], radius] {
        float pos[3] = {link0, link1, link2};
        std::vector<uintptr_t> found = GameData::EnemiesNear(pos, radius);
        if (found.empty()) {
            snprintf(g_killStatus, sizeof g_killStatus, "No enemies within %.0f m", radius);
            g_killBusy = false;
            return;
        }
        { std::lock_guard<std::mutex> lk(g_killLock); g_killList = std::move(found); }
        GameCall::RunOnMainThread(KillJob);
    }).detach();
}

static void EnemiesPanel() {
    Section(T("Enemies"));
    // A request lost in the shared main-thread job slot would leave this busy for good.
    if (g_killBusy && NowSeconds() - g_killStarted > 5.0) { g_killBusy = false; strcpy(g_killStatus, "That didn't go through, try again"); }
    if (ImGui::Button(TId("Defeat nearby enemies", "kill_nearby").c_str())) KillNearbyEnemies();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180 * ImGui::GetStyle().FontScaleMain);
    ImGui::SliderFloat(TId("Within", "kill_within").c_str(), &g_killRadius, 5.0f, 200.0f, T("%.0f m"));
    if (g_killStatus[0]) {
        ImGui::SameLine();
        ImGui::TextColored(kAccent, "%s", g_killStatus);
    }
}

static void RequestSpawn(const char* name, int count, float distance, const char* const gear[3]) {
    if (g_spawnBusy.exchange(true)) return;
    snprintf(g_spawnReq.name, sizeof g_spawnReq.name, "%s", name);
    for (int i = 0; i < 3; i++) snprintf(g_spawnReq.gear[i], 64, "%s", gear && gear[i] ? gear[i] : "");
    g_spawnReq.count = count;
    g_spawnReq.distance = distance;
    strcpy(g_spawnStatus, "Spawning...");
    GameCall::RunOnMainThread(SpawnJob);
}

// Dragons (2026-11-09; user: "spawning the dragons dont seem to work"). A spawned dragon is created fine (state 4) but
// at once moves to its own flight route, kilometres away: read live after spawning, Light Dragon at (-1821, 800, 1782),
// Farosh (-2488, -62, 3082), Dinraal (1850, -404, -3438). The map places each with a rail (Banc/MainField/DeepHole/
// Set_DragonRail_Static: Enemy_Dragon_Fire / Ice / Electric / Light_001, each with Rails -> its route; the final
// battle's Light_002 / Darkness in LargeDungeon/Set_DragonBattleAndZeldaCatch). Holding one in place would fight its
// route every frame, so instead this lists every loaded dragon (spawned or the world's own) with "Go to it": Link is
// teleported a few metres above it. The list comes from a background walk of the actor ring every 2 s.
struct DragonSeen { uintptr_t proc; std::string id; };
static std::mutex g_dragonLock;
static std::vector<DragonSeen> g_dragons;
static std::atomic<bool> g_dragonBusy{false};

static void DragonsPanel() {
    static double nextScan;
    double now = GetTickCount64() / 1000.0;
    float link[3];
    bool havePos = GameData::LinkPos(link);
    if (havePos && now >= nextScan && !g_dragonBusy) {
        nextScan = now + 2.0;
        g_dragonBusy = true;
        std::thread([l0 = link[0], l1 = link[1], l2 = link[2]] {
            float p[3] = {l0, l1, l2};
            std::vector<DragonSeen> found;
            for (uintptr_t proc : GameData::EnemiesNear(p, 1e6f)) {
                uintptr_t name = 0;
                char n[48] = {};
                if (GameData::ReadMem(proc + 0x18, &name, 8) && name && GameData::ReadMem(name, n, sizeof n - 1) &&
                    !strncmp(n, "Enemy_Dragon_", 13))
                    found.push_back({proc, n});
            }
            std::lock_guard<std::mutex> lk(g_dragonLock);
            g_dragons = std::move(found);
            g_dragonBusy = false;
        }).detach();
    }
    Section(T("Dragons in the world"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Dragons always fly their own route across the sky (or the Depths), so a spawned one flies off to it "
                       "straight away. Go to it puts Link just above it."));
    ImGui::PopStyleColor();
    std::vector<DragonSeen> list;
    { std::lock_guard<std::mutex> lk(g_dragonLock); list = g_dragons; }
    if (list.empty()) { ImGui::TextDisabled("%s", g_dragonBusy ? T("Looking for dragons...") : T("No dragon is loaded right now.")); return; }
    for (size_t i = 0; i < list.size(); i++) {
        float p[3];
        uint32_t state = 0;
        if (!GameData::ReadMem(list[i].proc + 0x24, &state, 4) || state < 4 || state > 6 || !GameData::ReadMem(list[i].proc + 0x2b4, p, sizeof p))
            continue;
        const char* name = list[i].id.c_str();
        for (const MobInfo& m : kMobs) if (list[i].id == m.id) { name = m.name; break; }
        ImGui::PushID((int)i);
        if (ImGui::Button(TId("Go to it", "dragon_go").c_str())) TeleportTo(p[0], p[1] + 6.0f, p[2]);
        ImGui::PopID();
        ImGui::SameLine();
        float dx = p[0] - link[0], dy = p[1] - link[1], dz = p[2] - link[2];
        ImGui::Text("%s", name);
        ImGui::SameLine();
        if (havePos) ImGui::TextColored(kMuted, T("%.0f m away, %s"), std::sqrt(dx * dx + dy * dy + dz * dz),
                                        p[1] < -100 ? T("in the Depths") : p[1] > 1000 ? T("in the sky") : T("over the surface"));
    }
}

static void SpawnPanel() {
    float sc = ImGui::GetStyle().FontScaleMain;
    static int tab = 0, count = 1;
    static float distance = 6.0f;
    static const MobInfo* selected;
    static char filter[32], custom[64] = "";

    Section(T("Spawn monsters, creatures, weapons, items and objects"));
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("Spawns in front of Link, facing him. Bosses may act strangely (or crash the game) outside their own arenas."));
    ImGui::PopStyleColor();

    // Lists built here rather than in mobs.inc, each spawned as a pickup lying on the ground:
    //   group 6 Weapons: every weapon, bow and shield from the Armory list;
    //   group 7 Materials: the Items page's materials (items.inc, pouch Material);
    //   group 8 Other items: Zonai device capsules (items.inc, pouch SpecialParts), armor (gear.inc kind 3; each upgrade
    //           level is its own actor, so the stars are shown) and roasted / frozen food (spawn_food.inc).
    struct FoodName { const char* id; const char* name; };
    static const Table<FoodName> kFood{L"spawn_food.tsv", 2, [](const Row& f) { return FoodName{Keep(f[0]), Keep(f[1])}; }};
    static std::vector<MobInfo> extra[3];        // groups 6, 7, 8
    static std::vector<std::string> extraLabel[3];  // the right-hand column
    if (extra[0].empty()) {
        struct Row { MobInfo m; std::string label; };
        std::vector<Row> rows[3];
        static const char* const kinds[] = {"weapon", "bow", "shield"};
        for (const GearEntry& g : kGear) {
            if (g.kind < 3) rows[0].push_back({{g.id, g.name, 6, "", "", ""}, kinds[g.kind]});
            else rows[2].push_back({{g.id, g.name, 8, "", "", ""}, g.stars > 0 ? "armor, " + std::to_string(g.stars) + " star" + (g.stars > 1 ? "s" : "") : "armor"});
        }
        for (const CatalogItem& it : kItems) {
            if (!strcmp(it.pouch, "Material")) rows[1].push_back({{it.id, it.name, 7, "", "", ""}, "material"});
            else rows[2].push_back({{it.id, it.name, 8, "", "", ""}, "Zonai capsule"});
        }
        for (const FoodName& f : kFood) rows[2].push_back({{f.id, f.name, 8, "", "", ""}, "food"});
        for (int k = 0; k < 3; k++) {
            std::stable_sort(rows[k].begin(), rows[k].end(), [](const Row& a, const Row& b) { return strcmp(a.m.name, b.m.name) < 0; });
            for (Row& r : rows[k]) { extra[k].push_back(r.m); extraLabel[k].push_back(r.label); }
        }
    }
    const char* tabs[] = {T("Monsters"), T("Bosses"), T("Creatures"), T("Weapons"), T("Materials"), T("Other items"),
                          T("Zonai devices"), T("Objects"), T("Shrine objects")};
    static const int tabGroup[] = {0, 1, 2, 6, 7, 8, 3, 4, 5};  // tab -> group (0-5 from mobs.inc, 6-8 built above)
    static const int kTabs = sizeof tabs / sizeof tabs[0];
    if (SubTabs("spawntabs", tabs, kTabs, tab)) selected = nullptr;
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##mobfilter", T("Search"), filter, sizeof filter);
    std::string f = filter;
    for (char& c : f) c = (char)tolower((unsigned char)c);

    float below = ImGui::GetFrameHeightWithSpacing() * 6 + ImGui::GetStyle().ItemSpacing.y * 4;
    float listH = std::max(200 * sc, ImGui::GetContentRegionAvail().y - below);
    ImGui::BeginChild("mobs", ImVec2(0, listH), ImGuiChildFlags_Borders);
    int group = tabGroup[tab];
    bool built = group >= 6;
    const MobInfo* list = built ? extra[group - 6].data() : kMobs.data();
    size_t listN = built ? extra[group - 6].size() : kMobs.size();
    for (size_t i = 0; i < listN; i++) {
        const MobInfo& m = list[i];
        if (m.group != group) continue;
        std::string n = m.name;
        for (char& c : n) c = (char)tolower((unsigned char)c);
        if (!f.empty() && n.find(f) == std::string::npos) continue;
        char text[128];
        snprintf(text, sizeof text, "%s##%s", m.name, m.id);
        if (ImGui::Selectable(text, selected == &m, ImGuiSelectableFlags_AllowOverlap)) selected = &m;
        // Some objects share a name (two Columns, two Batteries...) and shrine objects only have made-up ones, so both
        // show their actor ID too.
        if (m.group == 4 || m.group == 5) { ImGui::SameLine(300 * sc); ImGui::TextColored(kMuted, "%s", m.id); }
        if (built) {
            ImGui::SameLine(300 * sc);
            ImGui::TextColored(kMuted, "%s", extraLabel[group - 6][i].c_str());
        }
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(160 * sc);
    ImGui::SliderInt(TId("How many", "spawn_count").c_str(), &count, 1, 50);
    if (count > 20) { ImGui::SameLine(); ImGui::TextColored(kWarn, "Big groups can stutter or crash"); }
    ImGui::SetNextItemWidth(160 * sc);
    ImGui::SliderFloat(TId("Distance (m)", "spawn_dist").c_str(), &distance, 3.0f, 30.0f, "%.0f");
    // The selected monster's usual gear, as the map places it.
    static bool armed = true;
    const char* gear[3] = {};
    if (selected) {
        const char* ids[3] = {selected->weapon, selected->bow, selected->shield};
        std::string names;
        for (int i = 0; i < 3; i++)
            if (ids[i][0]) { if (!names.empty()) names += ", "; names += GearName(ids[i]); }
        if (!names.empty()) {
            ImGui::Checkbox(TId("Give its usual gear", "spawn_armed").c_str(), &armed);
            ImGui::SameLine();
            ImGui::TextColored(kMuted, "%s", names.c_str());
            if (armed) for (int i = 0; i < 3; i++) gear[i] = ids[i];
        }
    }
    bool busy = g_spawnBusy;
    ImGui::BeginDisabled(!selected || busy);
    if (ImGui::Button(selected ? (std::string(T("Spawn ")) + selected->name + "###spawn_btn").c_str() : TId("Spawn", "spawn_btn").c_str())) RequestSpawn(selected->id, count, distance, gear);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextColored(kAccent, "%s", g_spawnStatus);

    // Any actor by its internal name (e.g. BombFruit, Item_Fruit_A).
    ImGui::SetNextItemWidth(220 * sc);
    ImGui::InputTextWithHint("##customactor", T("Other actor (internal name)"), custom, sizeof custom);
    ImGui::SameLine();
    ImGui::BeginDisabled(!custom[0] || busy);
    if (ImGui::Button(TId("Spawn it", "spawn_custom").c_str())) RequestSpawn(custom, count, distance, nullptr);
    ImGui::EndDisabled();
    if (group == 1 || (selected && !strncmp(selected->id, "Enemy_Dragon_", 13))) DragonsPanel();
}

static void InfoPanel(float seconds, unsigned width, unsigned height) {
    Section(T("Display"));
    ImGui::Text(T("Frame rate: %.0f fps"), ImGui::GetIO().Framerate);
    ImGui::Text(T("Resolution: %u x %u"), width, height);
    ImGui::Text(T("Running for: %.0f s"), seconds);
    Section(T("Game data"));
    ImGui::TextColored(kMuted, "%s", GameData::Status());
    Section(T("Position"));
    float pos[3];
    if (GameData::LinkPos(pos)) ImGui::Text(T("Link: %.2f, %.2f, %.2f (height %.0f m)"), pos[0], pos[1], pos[2], pos[1]);
    else ImGui::TextColored(kWarn, "%s", T("Looking for Link's position..."));
    Section(T("Game code"));
    ImGui::TextColored(kMuted, "%s", GameCall::Status());
}

// ---------- Cheat memory (2026-11-09, built, untested in-game) ----------
// User: "i want the menu to remember what i had selected and then have a notification next time i log in of what
// cheats are activated". Every ongoing cheat (all are checked each tick, so switching one on is enough) and its
// numbers are written to Mod Menu\cheats.ini when they change (checked once a second). At the next start they're
// switched back on only once Link is in the world (LinkPos works), not on the title screen or while loading (a held
// "stop time" would freeze those), and a notification lists what's on. One-off actions (ragdoll, launch, teleport,
// spawns, writes like hearts or items) aren't remembered.
struct Remembered { const char* key; char type; void* ptr; };  // type 'b' bool, 'i' int, 'f' float
static const Remembered kRemembered[] = {
    {"infinite_health", 'b', &g_infiniteHealth}, {"god_mode", 'b', &g_godMode},
    {"infinite_stamina", 'b', &g_infiniteStamina}, {"hold_max_stamina", 'b', &g_holdMaxStamina}, {"max_stamina", 'f', &g_maxStamina},
    {"infinite_battery", 'b', &g_infiniteBattery},
    {"lock_rupees", 'b', &g_lockRupees}, {"locked_rupees", 'i', &g_lockedRupees},
    {"ultrahand_range", 'b', &g_uhInfinite}, {"unbreakable", 'b', &g_unbreakable},
    {"durability_overlay", 'b', &g_hudDurability}, {"durability_overlay_side", 'i', &g_hudDurabilitySide},
    {"kill_radius", 'f', &g_killRadius},
    {"link_speed", 'f', &g_linkSpeedMult}, {"jump_height", 'f', &g_jumpMult},
    {"moon_jump", 'b', &g_moonJump}, {"moon_power", 'f', &g_moonPower},
    {"fly", 'b', &g_fly}, {"noclip", 'b', &g_noclip}, {"fly_speed", 'f', &g_flySpeed},
    {"carpet_bomb", 'b', &g_carpetBomb}, {"bombs_per_drop", 'i', &g_bombsPerDrop}, {"bomb_drop_below", 'f', &g_bombDropBelow},
    {"custom_gravity", 'b', &g_gravityOn}, {"gravity", 'f', &g_gravityScale},
    {"world_speed_on", 'b', &g_timeOn}, {"world_speed", 'f', &g_timeScale},
    {"link_normal_speed", 'b', &g_linkFullSpeed}, {"link_stick_mode", 'b', &g_linkStickMode},
    {"link_run_speed", 'f', &g_linkRunSpeed}, {"link_boost", 'f', &g_linkBoost},
    {"launch_power", 'f', &g_rdPower}, {"whistle_ragdoll", 'b', &g_ragdollWhistle},
    {"recall_hotkey", 'b', &g_rwHotkey}, {"recall_seconds", 'f', &g_rwSeconds}, {"recall_speed", 'f', &g_rwSpeed},
    {"item_multiplier", 'b', &g_itemMultOn}, {"item_multiplier_x", 'i', &g_itemMult},
    {"keep_buff", 'b', &g_buffHold}, {"keep_buff_type", 'i', &g_buffHoldType}, {"keep_buff_level", 'i', &g_buffHoldLv},
    {"keep_buff_frames", 'f', &g_buffHoldFrames},
};

static std::string CheatState() {
    std::string s;
    char line[96];
    for (const Remembered& r : kRemembered) {
        if (r.type == 'b') snprintf(line, sizeof line, "%s=%d\n", r.key, *(bool*)r.ptr ? 1 : 0);
        else if (r.type == 'i') snprintf(line, sizeof line, "%s=%d\n", r.key, *(int*)r.ptr);
        else snprintf(line, sizeof line, "%s=%g\n", r.key, *(float*)r.ptr);
        s += line;
    }
    s += "weapon_perks=";
    for (int i = 0; i < kWeaponPerkCount; i++) if (g_perkOn[i]) { snprintf(line, sizeof line, "%d,", kWeaponPerks[i].bit); s += line; }
    s += "\n";
    return s;
}

static void ApplyCheatLine(const char* key, const char* val) {
    if (!strcmp(key, "weapon_perks")) {
        for (bool& b : g_perkOn) b = false;
        for (const char* p = val; *p >= '0' && *p <= '9';) {
            int bit = atoi(p);
            for (int i = 0; i < kWeaponPerkCount; i++) if (kWeaponPerks[i].bit == bit) g_perkOn[i] = true;
            while (*p && *p != ',') p++;
            if (*p == ',') p++;
        }
        return;
    }
    for (const Remembered& r : kRemembered) {
        if (strcmp(r.key, key)) continue;
        float v = (float)atof(val);
        if (!std::isfinite(v)) return;
        if (r.type == 'b') *(bool*)r.ptr = v != 0;
        else if (r.type == 'i') *(int*)r.ptr = (int)v;
        else *(float*)r.ptr = v;
        return;
    }
}

// The notification: what's on, in words.
static std::vector<std::string> ActiveCheats() {
    std::vector<std::string> on;
    char t[96];
    if (g_godMode) on.push_back("God mode");
    if (g_infiniteHealth) on.push_back("Infinite health");
    if (g_infiniteStamina) on.push_back("Infinite stamina");
    if (g_holdMaxStamina) { snprintf(t, sizeof t, "Max stamina %.1f wheels", g_maxStamina / 1000.0f); on.push_back(t); }
    if (g_infiniteBattery) on.push_back("Infinite battery");
    if (g_lockRupees) { snprintf(t, sizeof t, "Rupees locked at %d", g_lockedRupees); on.push_back(t); }
    if (g_uhInfinite) on.push_back("Infinite Ultrahand range");
    if (g_unbreakable) on.push_back("Unbreakable gear");
    if (g_fly) { snprintf(t, sizeof t, "Fly%s (%.0f m/s)", g_noclip ? " + noclip" : "", g_flySpeed); on.push_back(t); }
    if (g_carpetBomb) on.push_back("Carpet bomb");
    if (std::fabs(g_linkSpeedMult - 1.0f) > 0.01f) { snprintf(t, sizeof t, "Link speed x%.1f", g_linkSpeedMult); on.push_back(t); }
    if (std::fabs(g_jumpMult - 1.0f) > 0.01f) { snprintf(t, sizeof t, "Jump height x%.1f", g_jumpMult); on.push_back(t); }
    if (g_moonJump) on.push_back("Moon jump");
    if (g_gravityOn) { snprintf(t, sizeof t, "Gravity x%.2f", g_gravityScale); on.push_back(t); }
    if (g_timeOn) { snprintf(t, sizeof t, "World speed %.0f%%%s", g_timeScale * 100, g_linkFullSpeed ? " (Link at normal speed)" : ""); on.push_back(t); }
    if (g_itemMultOn) { snprintf(t, sizeof t, "Item multiplier x%d", g_itemMult); on.push_back(t); }
    if (g_buffHold) { snprintf(t, sizeof t, "Keeping buff %s level %d", CookBuffName(g_buffHoldType), g_buffHoldLv); on.push_back(t); }
    int perks = 0;
    for (bool b : g_perkOn) perks += b;
    if (perks) { snprintf(t, sizeof t, "%d weapon perk%s", perks, perks == 1 ? "" : "s"); on.push_back(t); }
    if (g_ragdollWhistle) on.push_back("Whistle ragdolls Link");
    if (g_hudDurability) on.push_back("Durability overlay");
    return on;
}

static bool g_cheatsArmed;          // the saved state was applied (or there was none): changes get saved from now on
static double g_restoredAt = -1;    // when the notification started
static std::vector<std::string> g_restoredList;
static std::string g_cheatsSaved;

static void TickCheatMemory() {
    static double next;
    double now = GetTickCount64() / 1000.0;
    if (now < next) return;
    next = now + 1.0;
    if (!g_cheatsArmed) {
        next = now + 0.25;
        if (!GameSettled()) return;  // title screen / still loading
        g_cheatsArmed = true;
        if (FILE* f = _wfopen((ModDir() + L"cheats.ini").c_str(), L"r")) {
            char line[512];
            while (fgets(line, sizeof line, f)) {
                char* eq = strchr(line, '=');
                if (!eq) continue;
                *eq = 0;
                char* val = eq + 1;
                val[strcspn(val, "\r\n")] = 0;
                ApplyCheatLine(line, val);
            }
            fclose(f);
            g_restoredList = ActiveCheats();
            if (!g_restoredList.empty()) g_restoredAt = now;
            std::string joined;
            for (const std::string& s : g_restoredList) joined += (joined.empty() ? "" : ", ") + s;
            Log("cheats: restored from last time: %s", joined.empty() ? "nothing on" : joined.c_str());
        }
        g_cheatsSaved = CheatState();
        return;
    }
    std::string s = CheatState();
    if (s == g_cheatsSaved) return;
    if (FILE* f = _wfopen((ModDir() + L"cheats.ini").c_str(), L"w")) {
        fputs(s.c_str(), f);
        fclose(f);
        g_cheatsSaved = s;
    }
}

static void TurnOffAllCheats() {
    g_godMode = g_infiniteHealth = g_infiniteStamina = g_holdMaxStamina = g_infiniteBattery = g_lockRupees = false;
    g_uhInfinite = g_unbreakable = g_fly = g_noclip = g_carpetBomb = g_moonJump = g_gravityOn = g_timeOn = false;
    g_linkFullSpeed = g_itemMultOn = g_buffHold = g_ragdollWhistle = false;
    g_linkSpeedMult = g_jumpMult = 1.0f;
    for (bool& b : g_perkOn) b = false;
    if (float* s = GameData::WorldSpeed()) s[0] = s[1] = 1.0f;  // the time hold only writes while on
    g_restoredAt = -1;
}

static const double kRestoredShow = 12.0;  // seconds the notification stays up (it fades over the last 2)
static bool RestoredToastUp() { return g_restoredAt >= 0 && GetTickCount64() / 1000.0 - g_restoredAt < kRestoredShow; }

static void RestoredToast(unsigned width) {
    if (!RestoredToastUp()) return;
    double t = GetTickCount64() / 1000.0 - g_restoredAt;
    float alpha = t < kRestoredShow - 2 ? 1.0f : (float)((kRestoredShow - t) / 2.0);
    float sc = ImGui::GetStyle().FontScaleMain;
    ImGui::SetNextWindowBgAlpha(0.92f * alpha);
    ImGui::SetNextWindowPos(ImVec2(width - 24 * sc, 24 * sc), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::Begin("##restoredtoast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                 ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Indent(14 * sc);
    if (g_fontBold) ImGui::PushFont(g_fontBold);
    ImGui::TextColored(kAccent, "%s", T("Cheats still on from last time"));
    if (g_fontBold) ImGui::PopFont();
    for (const std::string& s : g_restoredList) ImGui::Text("%s", s.c_str());
    ImGui::TextColored(kMuted, "%s", T("Settings > Controls turns them all off"));
    ImGui::Unindent(14 * sc);
    AccentBar(p, ImGui::GetCursorScreenPos().y - p.y - ImGui::GetStyle().ItemSpacing.y);
    ImGui::End();
    ImGui::PopStyleVar();
}

// Settings page (2026-11-09, replaces the Info page; user: "add a settings tab that allows you to change various
// settings of the mod menu"). Sub-tabs Look / Controls / Info; every change is saved to settings.ini at once. Style
// changes are applied at the start of the next frame (g_styleDirty); the size only when its slider is let go, so the
// panel doesn't resize under the slider while dragging.
static void SettingsPage(float seconds, unsigned width, unsigned height) {
    static int tab;
    const char* tabs[] = {T("Look"), T("Controls"), T("Info")};
    SubTabs("settingstabs", tabs, 3, tab);
    float sc = ImGui::GetStyle().FontScaleMain;
    bool changed = false;
    if (tab == 0) {
        Section(T("Language"));
        const auto& langs = I18nLanguages();
        int langIdx = I18nCurrentIndex();
        const char* curLangName = (langIdx >= 0 && langIdx < (int)langs.size()) ? langs[langIdx].name.c_str() : "English";
        ImGui::SetNextItemWidth(260 * sc);
        if (ImGui::BeginCombo(TId("Language", "lang").c_str(), curLangName)) {
            for (int i = 0; i < (int)langs.size(); i++) {
                bool sel = (i == langIdx);
                if (ImGui::Selectable(langs[i].name.c_str(), sel)) {
                    I18nSetLanguage(langs[i].code);
                    g_set.lang = langs[i].code;
                    SaveSettings();
                }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        Section(T("Menu"));
        static float size;
        static bool dragging;
        if (!dragging) size = g_set.size;  // follows the setting (e.g. after Reset) except while being dragged
        ImGui::SetNextItemWidth(260 * sc);
        ImGui::SliderFloat(TId("Size", "menu_size").c_str(), &size, 0.75f, 1.5f, "%.2fx");
        dragging = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) { g_set.size = size; g_styleDirty = changed = true; }
        ImGui::SameLine();
        if (ImGui::Button("100%")) { size = g_set.size = 1.0f; g_styleDirty = changed = true; }
        ImGui::TextDisabled("%s", T("The size changes when you let go of the slider."));
        ImGui::SetNextItemWidth(260 * sc);
        changed |= ImGui::SliderInt(TId("Width", "menu_width").c_str(), &g_set.width, 480, 1000, "%d px");
        ImGui::TextUnformatted(T("Side of the screen"));
        ImGui::SameLine();
        changed |= ImGui::RadioButton(TId("Left", "side_left").c_str(), &g_set.side, 0);
        ImGui::SameLine();
        changed |= ImGui::RadioButton(TId("Right", "side_right").c_str(), &g_set.side, 1);
        int opacity = (int)std::lround(g_set.opacity * 100);
        ImGui::SetNextItemWidth(260 * sc);
        if (ImGui::SliderInt(TId("Background", "menu_bg").c_str(), &opacity, 50, 100, "%d%%")) { g_set.opacity = opacity / 100.0f; g_styleDirty = changed = true; }
        Section(T("Accent color"));
        for (int i = 0; i < kAccentCount; i++) {
            ImVec4 col = Rgb(kAccents[i].rgb);
            ImGui::PushID(i);
            ImGui::PushStyleColor(ImGuiCol_Button, col);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
            ImGui::PushStyleColor(ImGuiCol_Text, Rgb(0x06120e));
            if (ImGui::Button(g_set.accent == i ? TId("  On  ", "accent_on").c_str() : "      ")) { g_set.accent = i; g_styleDirty = changed = true; }
            ImGui::PopStyleColor(4);
            ImGui::PopID();
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) ImGui::SetTooltip("%s", T(kAccents[i].name));
            if (i + 1 < kAccentCount) ImGui::SameLine();
        }
        ImGui::TextDisabled(T("Now: %s"), T(kAccents[g_set.accent].name));
    } else if (tab == 1) {
        Section(T("Opening and closing"));
        float hold = g_set.holdMs / 1000.0f;
        ImGui::SetNextItemWidth(260 * sc);
        if (ImGui::SliderFloat(TId("Hold crouch to open", "hold_crouch").c_str(), &hold, 0.2f, 3.0f, "%.1f s")) {
            g_set.holdMs = (int)std::lround(hold * 10) * 100;
            InputSetHoldMs(g_set.holdMs);
            changed = true;
        }
        ImGui::TextDisabled("%s", T("A shorter hold opens faster, but crouching may open the menu by accident."));
        Section(T("Buttons"));
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::TextWrapped("%s", T("Controller: hold crouch (left stick click) to open; a tap still crouches. Press it once to close. "
                           "L1 / R1 switch pages, L2 / R2 switch tabs inside a page. D-pad or left stick to move, right stick to "
                           "scroll, A to press, left / right to change a slider, B to back out."));
        ImGui::TextWrapped("%s", T("Keyboard: Insert or Home to open or close; arrow keys, Space, Escape."));
        ImGui::TextWrapped("%s", T("While the menu is open the game gets no controller, keyboard or mouse input."));
        ImGui::PopStyleColor();
        Section(T("Cheats"));
        std::vector<std::string> on = ActiveCheats();
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::TextWrapped("%s", T("Cheats you leave on are remembered and switched back on next time, once you've loaded in."));
        ImGui::PopStyleColor();
        if (on.empty()) ImGui::TextDisabled("%s", T("Nothing is on right now."));
        else {
            std::string joined;
            for (const std::string& s : on) joined += (joined.empty() ? "" : ", ") + std::string(T(s.c_str()));
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kAccent, T("On: %s"), joined.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::BeginDisabled(on.empty());
        if (ImGui::Button(TId("Turn off every cheat", "turn_off_cheats").c_str())) TurnOffAllCheats();
        ImGui::EndDisabled();
        Section(T("Reset"));
        if (ImGui::Button(TId("Reset all menu settings", "reset_menu_settings").c_str())) {
            int page = g_set.page;
            g_set = MenuSettings();
            g_set.page = page;
            g_styleDirty = changed = true;
        }
    } else {
        InfoPanel(seconds, width, height);
    }
    if (changed) SaveSettings();
}

// ---------- Overlays (drawn with the menu closed) ----------
// Weapon durability: the game's inventory is its own UI, so the numbers go in a panel beside it, shown while the
// PauseMgr has a "GamePause" request (the pause menu; see GameData::PauseActive). Slots are listed in pouch order, five
// to a row like the game's grid.
static const uint32_t kGamePause = 0xba597383;  // murmur3("GamePause")

bool MenuWantsHud() {
    return RestoredToastUp() || (g_menuLastOpen >= 0 && NowSec() - g_menuLastOpen < kMenuSlideOut) ||  // sliding out
           (g_hudDurability && GameData::PauseActive(kGamePause));
}
bool MenuWantsScreenProbe() { return g_hudDurability && g_hudDurabilitySide == 0 && GameData::PauseActive(kGamePause); }
static std::atomic<int> g_inventoryTab{-1};
void MenuSetInventoryTab(int tab) { g_inventoryTab = tab; }

static void HudBar(ImDrawList* dl, ImVec2 a, ImVec2 b, float frac, ImVec4 col) {
    float r = (b.y - a.y) * 0.5f;
    dl->AddRectFilled(a, b, U32(Rgb(0x000000), 0.55f), r);
    frac = std::clamp(frac, 0.0f, 1.0f);
    if (frac > 0) dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * frac, b.y), U32(col), r);
}

static const ImGuiWindowFlags kHudFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                          ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;

// Durability on the game's own slots, next to each attack/guard badge. The grid (measured at 1920x1080 on the weapons
// tab): slots 144 px square, 158 px apart, five to a row, the first at (134, 167); the badge covers the bottom right
// from slot x + 60, y + 110..144. Which tab is open comes from the layer's screen probe (MenuSetInventoryTab).
static void DurabilityOnSlots(unsigned width, unsigned height, const char* category) {
    std::vector<GameData::PouchItem> items;
    if (!GameData::PouchGear(category, items)) return;
    float sx = width / 1920.0f, sy = height / 1080.0f;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* font = g_fontBold ? g_fontBold : ImGui::GetFont();
    float size = 21 * sy;
    for (const GameData::PouchItem& it : items) {
        if (it.slot < 0 || it.slot >= 20) continue;
        GearInfo info = GearLookup(it.name);
        float x = (134 + (it.slot % 5) * 158) * sx, y = (167 + (it.slot / 5) * 158) * sy;
        char t[24];
        if (info.maxLife > 0) snprintf(t, sizeof t, "%d/%d", it.value, info.maxLife);
        else snprintf(t, sizeof t, "%d", it.value);
        float right = x + 57 * sx, top = y + 113 * sy, bottom = y + 141 * sy, padX = 5 * sx;
        // Long values ("907/800") shrink so the pill doesn't hang off the slot's left edge (it may cover the border).
        float textSize = size;
        ImVec2 ts = font->CalcTextSizeA(textSize, FLT_MAX, 0, t);
        float room = right - (x - 2 * sx) - 2 * padX;
        if (ts.x > room) { textSize *= room / ts.x; ts = font->CalcTextSizeA(textSize, FLT_MAX, 0, t); }
        ImVec2 a(right - ts.x - 2 * padX, top), b(right, bottom);
        bool low = info.maxLife > 0 && it.value * 4 <= info.maxLife;
        bool over = info.maxLife > 0 && it.value > info.maxLife;
        ImVec4 col = low ? kOrange : over ? kPristine : kText;
        dl->AddRectFilled(a, b, U32(Rgb(0x101418), 0.88f), 5 * sy);
        dl->AddText(font, textSize, ImVec2(a.x + padX, top + (bottom - top - ts.y) * 0.5f - 1 * sy), U32(col), t);
        if (info.maxLife > 0) {
            float frac = std::clamp((float)it.value / info.maxLife, 0.0f, 1.0f);
            ImVec2 ba(a.x + 3 * sx, bottom - 3 * sy), bb(b.x - 3 * sx, bottom - 1 * sy);
            dl->AddRectFilled(ba, bb, U32(Rgb(0x000000), 0.6f));
            dl->AddRectFilled(ba, ImVec2(ba.x + (bb.x - ba.x) * frac, bb.y), U32(low ? kOrange : over ? kPristine : kAccent));
        }
    }
}

static void DurabilityHud(unsigned width, unsigned height) {
    if (g_hudDurabilitySide == 0) {
        int tab = g_inventoryTab;
        if (tab == 1) DurabilityOnSlots(width, height, "Bow");
        else if (tab == 2) DurabilityOnSlots(width, height, "Shield");
        else if (tab == 3) DurabilityOnSlots(width, height, "Weapon");
        if (tab != -2) return;  // -2: the screen can't be read, so fall back to the panel
    }
    float sc = ImGui::GetStyle().FontScaleMain;
    float cellW = 132 * sc, cellH = 40 * sc, gap = 6 * sc;
    bool right = g_hudDurabilitySide == 2;
    ImVec2 pos = right ? ImVec2(width - 20 * sc, height * 0.22f) : ImVec2(20 * sc, height - 20 * sc);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, right ? ImVec2(1, 0) : ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.72f);
    ImGui::Begin("##durabilityhud", nullptr, kHudFlags);
    for (auto& p : kGearPouches) {
        std::vector<GameData::PouchItem> items;
        if (!GameData::PouchGear(p[0], items) || items.empty()) continue;
        if (g_fontBold) ImGui::PushFont(g_fontBold);
        ImGui::TextColored(kAccent, "%s", p[1]);
        if (g_fontBold) ImGui::PopFont();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetCursorScreenPos();
        int i = 0;
        for (const GameData::PouchItem& it : items) {
            GearInfo info = GearLookup(it.name);
            ImVec2 a(o.x + (i % 5) * (cellW + gap), o.y + (i / 5) * (cellH + gap)), b(a.x + cellW, a.y + cellH);
            dl->AddRectFilled(a, b, U32(kRaised, 0.9f), 6 * sc);
            // Short name (clipped to the cell), then "cur / full" and a bar.
            ImGui::PushClipRect(a, ImVec2(b.x - 4 * sc, b.y), true);
            dl->AddText(ImVec2(a.x + 6 * sc, a.y + 3 * sc), U32(kMuted), info.name);
            ImGui::PopClipRect();
            char t[24];
            bool low = info.maxLife > 0 && it.value * 4 <= info.maxLife;
            if (info.maxLife > 0) snprintf(t, sizeof t, "%d / %d", it.value, info.maxLife);
            else snprintf(t, sizeof t, "%d", it.value);
            dl->AddText(ImVec2(a.x + 6 * sc, a.y + cellH * 0.45f), U32(low ? kOrange : kText), t);
            if (info.maxLife > 0)
                HudBar(dl, ImVec2(a.x + 6 * sc, b.y - 6 * sc), ImVec2(b.x - 6 * sc, b.y - 3 * sc), (float)it.value / info.maxLife,
                       low ? kOrange : it.value > info.maxLife ? kPristine : kAccent);
            i++;
        }
        int rows = (i + 4) / 5;
        ImGui::Dummy(ImVec2(std::min(i, 5) * (cellW + gap) - gap, rows * (cellH + gap) - gap));
        ImGui::Spacing();
    }
    ImGui::End();
}

static void DrawHud(unsigned width, unsigned height) {
    if (g_hudDurability && GameData::PauseActive(kGamePause)) DurabilityHud(width, height);
}

static void OverlaysPanel() {
    Section(T("Overlays"));
    ImGui::Checkbox(TId("Show weapon durability in the pause menu", "hud_dur").c_str(), &g_hudDurability);
    if (g_hudDurability) {
        ImGui::Indent();
        ImGui::RadioButton(TId("On the items", "hud_dur_0").c_str(), &g_hudDurabilitySide, 0);
        ImGui::SameLine();
        ImGui::RadioButton(TId("Panel, bottom left", "hud_dur_1").c_str(), &g_hudDurabilitySide, 1);
        ImGui::SameLine();
        ImGui::RadioButton(TId("Panel, right", "hud_dur_2").c_str(), &g_hudDurabilitySide, 2);
        ImGui::Unindent();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextWrapped("%s", T("\"On the items\" puts current / full durability next to each attack or guard number on the "
                       "Weapons, Bows and Shields tabs; the panels list everything while the game is paused."));
    ImGui::PopStyleColor();
}

static const char* const kPages[] = {"Cheats", "Movement", "Buffs", "Gear", "Armory", "Items", "Spawn", "Travel", "Physics", "Settings"};
static const int kPageCount = sizeof kPages / sizeof kPages[0];

// The page buttons: pills, the current one filled with the accent color.
static void PageBar(int& page) {
    ImGuiStyle& st = ImGui::GetStyle();
    if (g_menuLive && ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) page = (page + kPageCount - 1) % kPageCount;
    if (g_menuLive && ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) page = (page + 1) % kPageCount;
    if (g_fontBold) ImGui::PushFont(g_fontBold);
    // Side padding shrinks so all the pills fit on one row (ten pages: Movement and Buffs have their own).
    float gap = 4 * st.FontScaleMain, text = 0;
    for (int i = 0; i < kPageCount; i++) text += ImGui::CalcTextSize(T(kPages[i])).x;
    float padX = (ImGui::GetContentRegionAvail().x - text - gap * (kPageCount - 1)) / (2.0f * kPageCount) - 0.5f;
    padX = std::clamp(padX, 4 * st.FontScaleMain, 16 * st.FontScaleMain);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 999.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padX, 7 * st.FontScaleMain));
    // The accent pill glides between pages (see "Tab animations"): buttons on channel 1, the pill under them on 0.
    static SlidingPill pill;
    pill.lastMin.resize(kPageCount); pill.lastMax.resize(kPageCount);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImDrawListSplitter split;
    split.Split(dl, 2);
    split.SetCurrentChannel(dl, 1);
    ImVec2 onMin, onMax;
    for (int i = 0; i < kPageCount; i++) {
        bool on = i == page;
        float cover = pill.init ? pill.Cover(i) : (on ? 1.0f : 0.0f);
        ImVec4 clear(0, 0, 0, 0);
        ImGui::PushStyleColor(ImGuiCol_Button, clear);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? clear : kHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, on ? clear : kSel);
        ImGui::PushStyleColor(ImGuiCol_Text, Lerp4(kMuted, Rgb(0x06120e), cover));
        if (ImGui::Button(TId(kPages[i], kPages[i]).c_str())) page = i;
        ImGui::PopStyleColor(4);
        pill.lastMin[i] = ImGui::GetItemRectMin();
        pill.lastMax[i] = ImGui::GetItemRectMax();
        if (on) { onMin = pill.lastMin[i]; onMax = pill.lastMax[i]; }
        if (i + 1 < kPageCount) ImGui::SameLine(0, 4 * st.FontScaleMain);
    }
    split.SetCurrentChannel(dl, 0);
    pill.Draw(dl, onMin, onMax, (onMax.y - onMin.y) * 0.5f);
    split.Merge(dl);
    if (g_fontBold) ImGui::PopFont();
    ImGui::PopStyleVar(2);
}

// B closes the menu when you're at its top level (user, 2026-11-08): not inside a list or other child panel, not
// dragging a slider or typing (ActiveId), no popup, and not using the map crosshair; there B keeps backing out as
// before. Worked out at the end of each frame, because ImGui handles this frame's B (leaving a child panel) before
// the menu is drawn. The layer closes the menu and keeps that B from the game until it's let go.
static bool g_navAtTop, g_closeRequest;
bool MenuTakeCloseRequest() { bool r = g_closeRequest; g_closeRequest = false; return r; }

static bool NavAtTopLevel() {
    ImGuiContext& g = *GImGui;
    if (g_mapCursor || g.ActiveId != 0 || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return false;
    ImGuiWindow* w = g.NavWindow;
    return w && (w->RootWindow == w || (w->ChildFlags & ImGuiChildFlags_NavFlattened));
}

// The panel itself. e = how far it's slid in (0 off-screen at its own edge, 1 in place). live = false while it slides
// out after closing: nothing in it reacts to input then (BeginDisabled, no window inputs, g_menuLive off for the
// L1 / R1 / L2 / R2 page and tab shortcuts), because the game has the controller again.
static void DrawMenuPanel(float e, bool live, float seconds, unsigned width, unsigned height) {
    float sc = ImGui::GetStyle().FontScaleMain, margin = 20 * sc;
    // A panel docked to one edge (Settings: left or right, width), full height, so the game stays visible beside it.
    float panelW = std::min(g_set.width * sc, width - 2 * margin);
    float slide = (1.0f - e) * (panelW + margin) * (g_set.side ? 1.0f : -1.0f);
    ImGui::SetNextWindowPos(ImVec2((g_set.side ? width - margin - panelW : margin) + slide, margin), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelW, height - 2 * margin), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.35f + 0.65f * e);
    g_menuLive = live;
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    if (!live) flags |= ImGuiWindowFlags_NoInputs;
    ImGui::Begin("TotK Mod Menu", nullptr, flags);
    if (!live) {
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);  // look the same as when it was open
        ImGui::BeginDisabled(true);
    }

    // Header: a soft accent glow behind the title.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    float headerH = 96 * sc;
    dl->AddRectFilledMultiColor(wp, ImVec2(wp.x + ws.x, wp.y + headerH), U32(kAccent, 0.22f), U32(kAccent, 0.04f), U32(kAccent, 0.0f),
                                U32(kAccent, 0.0f));
    dl->AddLine(ImVec2(wp.x + 20 * sc, wp.y + headerH), ImVec2(wp.x + ws.x - 20 * sc, wp.y + headerH), U32(kLine));
    if (g_fontTitle) ImGui::PushFont(g_fontTitle);
    ImGui::TextColored(kText, "TotK Mod Menu");
    if (g_fontTitle) ImGui::PopFont();
    ImGui::TextColored(kMuted, "%s", T("B, crouch or Insert to close  |  L1 / R1 pages  |  L2 / R2 tabs"));
    // After a port or game update: say plainly when the menu has switched game calls off (see gamecall.cpp).
    if (const char* problem = GameCall::Problem()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kWarn, T("Game calls are off: %s. Teleport, spawning, fly, ragdoll and the like won't work."), problem);
        ImGui::PopTextWrapPos();
    }
    if (MenuDataMissing()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kWarn, "%s", T("Game data not found: run setup.bat in the game folder once. Until then the item, gear, "
                           "monster and travel lists are empty."));
        ImGui::PopTextWrapPos();
    }
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, wp.y + headerH + 14 * sc));

    static int page = std::clamp(g_set.page, 0, kPageCount - 1);
    PageBar(page);
    if (page != g_set.page) { g_set.page = page; SaveSettings(); }
    // The new page fades in and slides in from the side you moved toward (wrapping with L1 / R1 counts as that way).
    static int lastPage = page;
    static ContentAnim pageAnim;
    if (page != lastPage) {
        bool forward = (page - lastPage + kPageCount) % kPageCount <= kPageCount / 2;
        pageAnim.start = ImGui::GetTime();
        pageAnim.dir = forward ? 1.0f : -1.0f;
        lastPage = page;
    }
    ImGui::Spacing();
    ImGui::BeginChild("page", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
    BeginContentAnim(pageAnim, 28 * sc);
    switch (page) {
        // Cheats: Link's stats first (hearts, stamina, battery), then rupees, abilities, enemies, display.
        case 0: HeartsPanel(); StaminaPanel(); BatteryPanel(); RupeesPanel(); ItemMultiplierPanel(); UltrahandPanel(); EnemiesPanel(); OverlaysPanel(); break;
        case 1: MovementPanel(); break;
        case 2: BuffsPage(); break;
        case 3: GearPanel(); break;
        case 4: ArmoryPanel(); break;
        case 5: ItemsPanel(); break;
        case 6: SpawnPanel(); break;
        case 7: TeleportPanel(); TravelPanel(); break;
        case 8:  // both panels have a "Normal" button: separate ID scopes so one press doesn't hit both
            ImGui::PushID("gravity"); PhysicsPanel(); ImGui::PopID();
            ImGui::PushID("time"); TimePanel(); ImGui::PopID();
            ImGui::PushID("launch"); LaunchPanel(); ImGui::PopID();
            ImGui::PushID("recall"); RecallPanel(); ImGui::PopID();
            break;
        default: SettingsPage(seconds, width, height); break;
    }
    EndContentAnims();  // the page's and any sub-tab row's fade / slide
    ImGui::EndChild();
    if (!live) {
        ImGui::EndDisabled();
        ImGui::PopStyleVar();
    }
    ImGui::End();
    ImGui::PopStyleVar();  // the slide's fade
    g_menuLive = false;
}

void MenuDraw(bool open, bool toast, float seconds, unsigned width, unsigned height) {
    if (g_styleDirty) { g_styleDirty = false; ApplyStyle(); }
    RestoredToast(width);  // "cheats still on from last time", open or closed
    if (!open) {
        g_navAtTop = false;
        g_mapCursor = false;  // a map crosshair left on would keep claiming the D-pad
        if (toast) Toast(seconds);
        DrawHud(width, height);
        // Closing animation (2026-11-09; user: "Add slide-out"): for kMenuSlideOut after the last open frame the panel
        // slides back out to its edge, ease-in, fading (MenuWantsHud keeps the layer drawing meanwhile).
        float t = (float)((NowSec() - g_menuLastOpen) / kMenuSlideOut);
        if (g_menuLastOpen >= 0 && t < 1.0f) DrawMenuPanel(1.0f - t * t, false, seconds, width, height);
        return;
    }
    if (g_navAtTop && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) g_closeRequest = true;
    // Focus the menu when it opens, so the controller and arrow keys work right away. A gap in open frames means it
    // was just opened (the slide-out frames don't count).
    static int lastFrame = -10;
    static double openedAt = -1;
    bool reopened = ImGui::GetFrameCount() != lastFrame + 1;
    if (reopened) {
        ImGui::SetNextWindowFocus();
        // Opening animation (2026-11-09; user: "a fast animation like sliding in from the side of the screen its placed
        // on"): the panel slides in from its own edge (left or right, Settings > Look) over kMenuSlideIn, ease-out,
        // fading up. Reopened while still sliding out, it carries on from where it is instead of jumping off-screen.
        float out = (float)((NowSec() - g_menuLastOpen) / kMenuSlideOut);
        float shown = g_menuLastOpen >= 0 && out < 1.0f ? 1.0f - out * out : 0.0f;  // how far in it still is
        float tIn = shown > 0 ? 1.0f - cbrtf(1.0f - shown) : 0.0f;                  // EaseOut(tIn) == shown
        openedAt = ImGui::GetTime() - tIn * kMenuSlideIn;
    }
    lastFrame = ImGui::GetFrameCount();
    g_menuLastOpen = NowSec();
    DrawMenuPanel(EaseOut((float)((ImGui::GetTime() - openedAt) / kMenuSlideIn)), true, seconds, width, height);
    // Remember the selected button (2026-11-09; user: "make the selection remember what button its on so its on the
    // same button when reopening the menu"). A reappearing root window makes ImGui start a nav "init" (Begin ->
    // FocusWindow + NavInitWindow: root windows always re-init) that puts the cursor on the first item. So the
    // selection (nav window, id, layer, focus scope, item rect) is saved at the end of every open frame, and on the
    // frame it reopens it's put back and the pending init is cancelled (its result would apply next frame).
    struct SavedNav { ImGuiWindow* window = nullptr; ImGuiID id = 0; ImGuiNavLayer layer = ImGuiNavLayer_Main; ImGuiID scope = 0; ImRect rect; };
    static SavedNav saved;
    ImGuiContext& g = *GImGui;
    ImGuiWindow* root = ImGui::FindWindowByName("TotK Mod Menu");
    if (reopened) {
        if (saved.id && saved.window && root && saved.window->RootWindow == root) {
            ImGui::SetNavWindow(saved.window);
            ImGui::SetNavID(saved.id, saved.layer, saved.scope, saved.rect);
            g.NavInitRequest = false;
            g.NavInitRequestFromMove = false;
            g.NavInitResult.ID = 0;
            g.NavCursorVisible = true;
            g.NavHighlightItemUnderNav = true;
        }
    } else if (g.NavWindow && g.NavId && root && g.NavWindow->RootWindow == root) {
        saved.window = g.NavWindow;
        saved.id = g.NavId;
        saved.layer = g.NavLayer;
        saved.scope = g.NavFocusScopeId;
        saved.rect = g.NavWindow->NavRectRel[g.NavLayer];
    }
    g_navAtTop = NavAtTopLevel();
}
