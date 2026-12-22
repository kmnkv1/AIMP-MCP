// Text helpers: writing JSON, UTF-8, comparing names, hiding credentials.
#pragma once

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

inline std::wstring Q(std::wstring_view text) {
    std::wstring out = L"\"";
    for (const wchar_t c : text) {
        switch (c) {
        case L'"': out += L"\\\""; break;
        case L'\\': out += L"\\\\"; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (c < 0x20) {
                out += std::format(L"\\u{:04x}", static_cast<unsigned>(c));
            } else {
                out += c;
            }
        }
    }
    return out + L"\"";
}

inline std::wstring B(bool value) { return value ? L"true" : L"false"; }

// Numbers rounded to what a person reads: 0.1 s by default; step is 1, 0.1 or 0.01.
inline std::wstring N(double value, double step = 0.1) {
    std::wstring text = std::format(L"{:.{}f}", std::isfinite(value) ? value : 0, step >= 1 ? 0 : step >= 0.1 ? 1 : 2);
    if (text.find(L'.') != std::wstring::npos) {
        text.erase(text.find_last_not_of(L'0') + 1);
        if (text.back() == L'.') {
            text.pop_back();
        }
    }
    return text == L"-0" ? L"0" : text;
}

inline std::wstring Join(const std::vector<std::wstring>& items) {
    std::wstring out = L"[";
    for (const auto& item : items) {
        out += (out.size() > 1 ? L"," : L"") + item;
    }
    return out + L"]";
}

// A JSON object built field by field; empty strings are left out to keep answers short.
class Obj {
public:
    Obj& Raw(std::wstring_view key, std::wstring_view json) {
        body_ += (body_.empty() ? L"" : L",") + Q(key) + L":" + std::wstring(json);
        return *this;
    }
    Obj& Str(std::wstring_view key, std::wstring_view value) { return value.empty() ? *this : Raw(key, Q(value)); }
    Obj& Num(std::wstring_view key, double value, double step = 0.1) { return Raw(key, N(value, step)); }
    Obj& Bool(std::wstring_view key, bool value) { return Raw(key, B(value)); }
    std::wstring Done() const { return L"{" + body_ + L"}"; }

private:
    std::wstring body_;
};

inline std::string Utf8(std::wstring_view text) {
    std::string out(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

inline std::wstring Wide(std::string_view text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()));
    return out;
}

// What search compares: lower case without accents, so "bjork" finds "Björk" and "елка" finds "Ёлка".
inline std::wstring Fold(std::wstring text) {
    if (text.empty()) {
        return text;
    }
    if (std::ranges::any_of(text, [](wchar_t c) { return c > 127; })) {
        std::wstring parts(FoldStringW(MAP_COMPOSITE, text.data(), static_cast<int>(text.size()), nullptr, 0), L'\0');
        FoldStringW(MAP_COMPOSITE, text.data(), static_cast<int>(text.size()), parts.data(), static_cast<int>(parts.size()));
        std::erase_if(parts, [](wchar_t c) { return c >= 0x300 && c <= 0x36F; }); // the accents on their own
        text = std::move(parts);
    }
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), static_cast<int>(text.size()), text.data(),
        static_cast<int>(text.size()), nullptr, nullptr, 0);
    return text;
}

inline std::vector<std::wstring> Split(const std::wstring& text, wchar_t separator) {
    std::vector<std::wstring> parts;
    for (const auto& part : std::views::split(text, separator)) {
        std::wstring_view trimmed(part.begin(), part.end());
        trimmed.remove_prefix(std::min(trimmed.find_first_not_of(L' '), trimmed.size()));
        trimmed.remove_suffix(trimmed.size() - trimmed.find_last_not_of(L' ') - 1);
        if (!trimmed.empty()) {
            parts.emplace_back(trimmed);
        }
    }
    return parts;
}

// Every word of the query, in any order, somewhere in the text.
inline bool HasWords(const std::wstring& text, const std::vector<std::wstring>& foldedWords) {
    const std::wstring folded = foldedWords.empty() ? L"" : Fold(text);
    return std::ranges::all_of(foldedWords, [&](const std::wstring& word) { return folded.find(word) != std::wstring::npos; });
}

// File names go to the agent and on to its model provider: hide credentials in stream URLs
// (Subsonic's u, t, s and p, any parameter named like a token, key or password, user:password@).
inline std::wstring HideSecrets(const std::wstring& file) {
    static const std::wregex secret(LR"(([?&](?:[tspu]|[^=&#]*(?:token|key|pass|pwd|secret|auth|sig|session|user|login)[^=&#]*)=)[^&#]*)", std::regex::icase);
    static const std::wregex login(LR"(://[^/?#]*@)");
    return std::regex_replace(std::regex_replace(file, secret, L"$1***"), login, L"://***@");
}
