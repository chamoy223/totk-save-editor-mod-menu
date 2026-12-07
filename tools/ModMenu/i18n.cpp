#include "i18n.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <unordered_map>

namespace {
std::vector<LangEntry> g_langs;
std::unordered_map<std::string, std::string> g_map;
std::string g_code = "en";
int g_index = 0;

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            if (s[i + 1] == 'n') { out.push_back('\n'); i++; continue; }
            if (s[i + 1] == '\\') { out.push_back('\\'); i++; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string Trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

void ParseFile(const std::wstring& path, std::string* metaName, std::unordered_map<std::string, std::string>* outMap) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return;
    char buf[8192];
    bool first = true;
    while (fgets(buf, sizeof buf, f)) {
        std::string line(buf);
        if (first) {
            first = false;
            if (line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
                line.erase(0, 3);
        }
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string k = Unescape(line.substr(0, eq));
        std::string v = Unescape(line.substr(eq + 1));
        if (k == "_name") {
            if (metaName && !Trim(v).empty()) *metaName = Trim(v);
            continue;
        }
        if (!k.empty() && k[0] == '_') continue;
        if (outMap && !v.empty()) (*outMap)[k] = v;
    }
    fclose(f);
}
}  // namespace

void I18nInit(const std::wstring& modDir, const std::string& langCode) {
    g_langs.clear();
    g_langs.push_back({"en", "English", L""});
    std::wstring pattern = modDir + L"lang\\*.ini";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        std::vector<LangEntry> found;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring fname(fd.cFileName);
            size_t dot = fname.rfind(L'.');
            if (dot == std::wstring::npos || dot == 0) continue;
            std::string code = WideToUtf8(fname.substr(0, dot));
            if (code == "en") continue;
            std::wstring full = modDir + L"lang\\" + fname;
            std::string name = code;
            ParseFile(full, &name, nullptr);
            found.push_back({code, name, full});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(found.begin(), found.end(), [](const LangEntry& a, const LangEntry& b) { return a.code < b.code; });
        g_langs.insert(g_langs.end(), found.begin(), found.end());
    }
    I18nSetLanguage(langCode);
}

const std::vector<LangEntry>& I18nLanguages() { return g_langs; }
int I18nCurrentIndex() { return g_index; }
const std::string& I18nCurrentCode() { return g_code; }

void I18nSetLanguage(const std::string& code) {
    g_map.clear();
    g_code = "en";
    g_index = 0;
    for (int i = 1; i < (int)g_langs.size(); i++) {
        if (g_langs[i].code == code) {
            ParseFile(g_langs[i].path, nullptr, &g_map);
            g_code = g_langs[i].code;
            g_index = i;
            break;
        }
    }
}

const char* T(const char* en) {
    if (!en || g_map.empty()) return en;
    auto it = g_map.find(en);
    return it != g_map.end() ? it->second.c_str() : en;
}

std::string TId(const char* en, const char* id) {
    return std::string(T(en)) + "###" + id;
}
