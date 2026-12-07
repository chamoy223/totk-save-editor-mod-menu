#pragma once
#include <string>
#include <vector>

struct LangEntry {
    std::string code;
    std::string name;
    std::wstring path;
};

void I18nInit(const std::wstring& modDir, const std::string& langCode);
const std::vector<LangEntry>& I18nLanguages();
int I18nCurrentIndex();
const std::string& I18nCurrentCode();
void I18nSetLanguage(const std::string& code);

const char* T(const char* en);
std::string TId(const char* en, const char* id);
