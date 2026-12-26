#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ranq {

enum class Band : std::uint8_t { Off = 0, Good = 1, Best = 2 };

enum class Status : std::uint8_t {
    Disabled = 0,
    NoSong,
    DoublePlay,
    CatalogLoading,
    NotInRanq,
    ChartLoading,
    FetchError,
    Ready,
};

struct RecommendedBoard {
    wchar_t laneText[8]{};
    wchar_t scratchKeys[4]{};
    int rank = 0;
    int value = 0;
    Band band = Band::Off;
    bool overallBest = false;
};

struct BoardEval {
    bool valid = false;
    int rank = 0;
    int value = 0;
    double topPercent = 0.0;
    Band band = Band::Off;
};

struct ChartView {
    Status status = Status::NoSong;
    bool negligible = false;
    bool fromCache = false;
    DWORD fetchMs = 0;
    int musicId = -1;
    int difficulty = 0;
    int level = 0;
    int side = 0;
    Band regularBand = Band::Off;
    Band mirrorBand = Band::Off;
    int rRandomBestCount = 0;
    int rRandomGoodPlusCount = 0;
    int randomBestCount = 0;
    int randomGoodPlusCount = 0;
    int ceiling = 0;
    int recCount = 0;
    std::array<RecommendedBoard, 4> recs{};
};

struct CatalogSong {
    std::string tag;
    std::wstring title;
    std::wstring titleNormalized;
    std::wstring foldPrimary;
    std::wstring foldNorm;
    std::wstring foldZeroPrimary;
    std::wstring foldZeroNorm;
    int version = 0;
    std::uint8_t chartMask = 0;  // bit 0..4 = spb, spn, sph, spa, spl
};

struct ChartBlob {
    bool negligible = false;
    bool fromCache = false;
    DWORD fetchMs = 0;
    std::array<std::uint16_t, 5040> benefit{};
};

namespace detail {

inline constexpr int kFact[8] = {1, 1, 2, 6, 24, 120, 720, 5040};

inline constexpr const char* kDiffNames[5] = {"spb", "spn", "sph", "spa", "spl"};

inline int parseDifficultyName(std::string_view s) {
    for (int i = 0; i < 5; ++i) {
        if (s == kDiffNames[i]) return i;
    }
    return -1;
}

inline int permIdFromDigits(const int p[7]) {
    int id = 0;
    for (int r = 0; r < 7; ++r) {
        int smaller = 0;
        for (int t = r + 1; t < 7; ++t) {
            if (p[t] < p[r]) ++smaller;
        }
        id += smaller * kFact[6 - r];
    }
    return id;
}

inline int permIdForSide(const wchar_t* laneText7, int side) {
    if (!laneText7) return -1;
    int p[7]{};
    unsigned seen = 0;
    for (int i = 0; i < 7; ++i) {
        const wchar_t ch = laneText7[side == 1 ? (6 - i) : i];
        if (ch < L'1' || ch > L'7') return -1;
        const int d = ch - L'1';
        if (seen & (1u << d)) return -1;
        seen |= (1u << d);
        p[i] = d;
    }
    return permIdFromDigits(p);
}

inline Band classifyBand(int ceiling, int value) {
    const int diff = ceiling - value;
    if (diff <= 100) return Band::Best;
    if (diff <= 400) return Band::Good;
    return Band::Off;
}

struct PermEntry {
    wchar_t text[8]{};
    wchar_t scratch1P[4]{};
    wchar_t scratch2P[4]{};
    int revId = 0;
    std::uint8_t group1P = 0;
    std::uint8_t group2P = 0;
};

struct PermTable {
    std::array<PermEntry, 5040> entries{};
    std::array<int, 12> rRandomIds1P{};
    std::array<int, 12> rRandomIds2P{};
    int regularId1P = 0;
    int mirrorId1P = 0;
    int regularId2P = 0;
    int mirrorId2P = 0;

    PermTable() {
        // Map 3-combination (0 <= a < b < c < 7) -> 0..34
        int combIndex[7][7][7]{};
        int cid = 0;
        for (int a = 0; a < 7; ++a) {
            for (int b = a + 1; b < 7; ++b) {
                for (int c = b + 1; c < 7; ++c) {
                    combIndex[a][b][c] = cid++;
                }
            }
        }

        int p[7] = {0, 1, 2, 3, 4, 5, 6};
        do {
            const int id = permIdFromDigits(p);
            auto& e = entries[id];
            for (int i = 0; i < 7; ++i) e.text[i] = static_cast<wchar_t>(L'1' + p[i]);
            e.text[7] = L'\0';

            int rev[7]{};
            for (int i = 0; i < 7; ++i) rev[i] = p[6 - i];
            e.revId = permIdFromDigits(rev);

            int s1[3] = {p[0], p[1], p[2]};
            std::sort(s1, s1 + 3);
            e.group1P = static_cast<std::uint8_t>(combIndex[s1[0]][s1[1]][s1[2]]);
            e.scratch1P[0] = static_cast<wchar_t>(L'1' + s1[0]);
            e.scratch1P[1] = static_cast<wchar_t>(L'1' + s1[1]);
            e.scratch1P[2] = static_cast<wchar_t>(L'1' + s1[2]);
            e.scratch1P[3] = L'\0';

            int s2[3] = {p[4], p[5], p[6]};
            std::sort(s2, s2 + 3);
            e.group2P = static_cast<std::uint8_t>(combIndex[s2[0]][s2[1]][s2[2]]);
            e.scratch2P[0] = static_cast<wchar_t>(L'1' + s2[0]);
            e.scratch2P[1] = static_cast<wchar_t>(L'1' + s2[1]);
            e.scratch2P[2] = static_cast<wchar_t>(L'1' + s2[2]);
            e.scratch2P[3] = L'\0';
        } while (std::next_permutation(p, p + 7));

        regularId1P = permIdForSide(L"1234567", 0);
        mirrorId1P = permIdForSide(L"7654321", 0);
        regularId2P = permIdForSide(L"1234567", 1);
        mirrorId2P = permIdForSide(L"7654321", 1);

        const wchar_t* kRRan[12] = {
            L"2345671", L"3456712", L"4567123", L"5671234", L"6712345", L"7123456",
            L"6543217", L"5432176", L"4321765", L"3217654", L"2176543", L"1765432",
        };
        for (int i = 0; i < 12; ++i) {
            rRandomIds1P[i] = permIdForSide(kRRan[i], 0);
            rRandomIds2P[i] = permIdForSide(kRRan[i], 1);
        }
    }
};

inline const PermTable& permTable() {
    static const PermTable table{};
    return table;
}

inline std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string wideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::wstring sjisToWide(const char* sjis, std::size_t maxBytes = 64) {
    if (!sjis) return {};
    std::size_t len = 0;
    while (len < maxBytes && sjis[len] != '\0') ++len;
    if (len == 0) return {};
    const int needed = MultiByteToWideChar(932, 0, sjis, static_cast<int>(len), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(932, 0, sjis, static_cast<int>(len), out.data(), needed);
    return out;
}

inline bool iequalsAscii(std::wstring_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        wchar_t ca = a[i];
        if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca + 32);
        char cb = b[i];
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + 32);
        if (ca != static_cast<unsigned char>(cb)) return false;
    }
    return true;
}

// Unescape HTML entities used in KONAMI music_data.bin UTF-16 titles (e.g. &ecirc;, &#9825;).
inline std::wstring unescapeHtmlEntities(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'&') {
            const auto semi = s.find(L';', i + 1);
            if (semi != std::wstring_view::npos && semi - i <= 12) {
                const auto ent = s.substr(i + 1, semi - i - 1);
                if (ent.size() >= 2 && ent[0] == L'#') {
                    unsigned code = 0;
                    bool ok = true;
                    if (ent[1] == L'x' || ent[1] == L'X') {
                        for (std::size_t k = 2; k < ent.size(); ++k) {
                            const wchar_t c = ent[k];
                            if (c >= L'0' && c <= L'9') code = code * 16 + (c - L'0');
                            else if (c >= L'a' && c <= L'f') code = code * 16 + (c - L'a' + 10);
                            else if (c >= L'A' && c <= L'F') code = code * 16 + (c - L'A' + 10);
                            else { ok = false; break; }
                        }
                    } else {
                        for (std::size_t k = 1; k < ent.size(); ++k) {
                            if (ent[k] >= L'0' && ent[k] <= L'9') code = code * 10 + (ent[k] - L'0');
                            else { ok = false; break; }
                        }
                    }
                    if (ok && code > 0 && code <= 0xFFFF) {
                        out.push_back(static_cast<wchar_t>(code));
                        i = semi;
                        continue;
                    }
                } else if (iequalsAscii(ent, "amp")) {
                    out.push_back(L'&'); i = semi; continue;
                } else if (iequalsAscii(ent, "aelig")) {
                    out.append(L"ae"); i = semi; continue;
                } else if (iequalsAscii(ent, "oelig")) {
                    out.append(L"oe"); i = semi; continue;
                } else if (iequalsAscii(ent, "szlig")) {
                    out.append(L"ss"); i = semi; continue;
                } else if (iequalsAscii(ent, "hearts")) {
                    out.push_back(L'\u2665'); i = semi; continue;
                } else if (iequalsAscii(ent, "dagger")) {
                    out.push_back(L'\u2020'); i = semi; continue;
                } else if (iequalsAscii(ent, "ddagger")) {
                    out.push_back(L'\u2021'); i = semi; continue;
                } else if (iequalsAscii(ent, "ecirc")) {
                    out.push_back(L'\u00EA'); i = semi; continue;
                } else if (iequalsAscii(ent, "eacute")) {
                    out.push_back(L'\u00E9'); i = semi; continue;
                } else if (iequalsAscii(ent, "egrave")) {
                    out.push_back(L'\u00E8'); i = semi; continue;
                } else if (iequalsAscii(ent, "auml")) {
                    out.push_back(L'\u00E4'); i = semi; continue;
                } else if (iequalsAscii(ent, "ouml")) {
                    out.push_back(L'\u00F6'); i = semi; continue;
                } else if (iequalsAscii(ent, "uuml")) {
                    out.push_back(L'\u00FC'); i = semi; continue;
                } else if (ent.size() >= 4 &&
                           ((ent[0] >= L'a' && ent[0] <= L'z') || (ent[0] >= L'A' && ent[0] <= L'Z'))) {
                    const auto suffix = ent.substr(1);
                    if (iequalsAscii(suffix, "acute") || iequalsAscii(suffix, "grave") ||
                        iequalsAscii(suffix, "circ") || iequalsAscii(suffix, "uml") ||
                        iequalsAscii(suffix, "tilde") || iequalsAscii(suffix, "ring") ||
                        iequalsAscii(suffix, "slash") || iequalsAscii(suffix, "cedil") ||
                        iequalsAscii(suffix, "macr") || iequalsAscii(suffix, "breve")) {
                        out.push_back(ent[0]);
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

// Deterministic Unicode title folding verified 656/656 against music_omni.bin & IIDX RANQ.
inline std::wstring foldTitle(std::wstring_view raw, bool zeroAsO = false) {
    const std::wstring s = unescapeHtmlEntities(raw);
    std::wstring out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        std::uint32_t cp = s[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size() &&
            s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | (s[i + 1] - 0xDC00));
            ++i;
        }
        if (cp >= 0xFF01 && cp <= 0xFF5E) cp -= 0xFEE0;
        if (cp >= 0x41 && cp <= 0x5A) cp += 0x20;
        if (cp == 0x00D8 || cp == 0x00F8 || cp == 0x014C || cp == 0x014D) { out.push_back(L'o'); continue; }
        if (cp == 0x00C6 || cp == 0x00E6) { out.append(L"ae"); continue; }
        if (cp == 0x0152 || cp == 0x0153) { out.append(L"oe"); continue; }
        if (cp == 0x00DF) { out.append(L"ss"); continue; }
        if ((cp >= 0x00C0 && cp <= 0x00C5) || (cp >= 0x00E0 && cp <= 0x00E5)) { out.push_back(L'a'); continue; }
        if (cp == 0x00C7 || cp == 0x00E7) { out.push_back(L'c'); continue; }
        if ((cp >= 0x00C8 && cp <= 0x00CB) || (cp >= 0x00E8 && cp <= 0x00EB)) { out.push_back(L'e'); continue; }
        if ((cp >= 0x00CC && cp <= 0x00CF) || (cp >= 0x00EC && cp <= 0x00EF)) { out.push_back(L'i'); continue; }
        if (cp == 0x00D1 || cp == 0x00F1) { out.push_back(L'n'); continue; }
        if ((cp >= 0x00D2 && cp <= 0x00D6) || (cp >= 0x00F2 && cp <= 0x00F6)) { out.push_back(L'o'); continue; }
        if ((cp >= 0x00D9 && cp <= 0x00DC) || (cp >= 0x00F9 && cp <= 0x00FC)) { out.push_back(L'u'); continue; }
        if (cp == 0x00DD || cp == 0x00FD || cp == 0x00FF) { out.push_back(L'y'); continue; }
        if (zeroAsO && cp == L'0') { out.push_back(L'o'); continue; }

        const bool keep =
            (cp >= 0x30 && cp <= 0x39) ||
            (cp >= 0x61 && cp <= 0x7A) ||
            (cp >= 0x3005 && cp <= 0x3007) ||
            (cp >= 0x3041 && cp <= 0x3096) ||
            (cp >= 0x30A1 && cp <= 0x30FA) ||
            (cp >= 0x4E00 && cp <= 0x9FFF) ||
            (cp >= 0x0391 && cp <= 0x03C9) ||
            (cp >= 0x0410 && cp <= 0x044F) ||
            cp == 0x2200 || cp == 0x2261 || cp == 0x221E || cp == 0x25 || cp == 0x2661 || cp == 0x2665;
        if (keep && cp <= 0xFFFF) {
            out.push_back(static_cast<wchar_t>(cp));
        }
    }
    return out;
}

inline void appendUtf8CodePoint(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

inline int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Parse a JSON string literal starting at `pos` (where `src[pos] == '"'`), advancing `pos` past closing `"`.
inline bool parseJsonString(std::string_view src, std::size_t& pos, std::string& out) {
    if (pos >= src.size() || src[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < src.size()) {
        const char c = src[pos++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= src.size()) return false;
        const char esc = src[pos++];
        switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (pos + 4 > src.size()) return false;
                int u = 0;
                for (int k = 0; k < 4; ++k) {
                    const int h = hexDigit(src[pos + k]);
                    if (h < 0) return false;
                    u = (u << 4) | h;
                }
                pos += 4;
                std::uint32_t cp = static_cast<std::uint32_t>(u);
                if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= src.size() &&
                    src[pos] == '\\' && src[pos + 1] == 'u') {
                    int u2 = 0;
                    bool ok2 = true;
                    for (int k = 0; k < 4; ++k) {
                        const int h = hexDigit(src[pos + 2 + k]);
                        if (h < 0) { ok2 = false; break; }
                        u2 = (u2 << 4) | h;
                    }
                    if (ok2 && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (static_cast<std::uint32_t>(u2) - 0xDC00));
                        pos += 6;
                    }
                }
                appendUtf8CodePoint(out, cp);
                break;
            }
            default:
                out.push_back(esc);
                break;
        }
    }
    return false;
}

// Concatenate all `self.__next_f.push([1,"..."])` chunks from a Next.js App Router HTML page.
inline std::string extractRscStream(std::string_view html) {
    std::string stream;
    stream.reserve(html.size() / 2);
    constexpr std::string_view kMarker = "self.__next_f.push([1,";
    std::size_t searchFrom = 0;
    std::string chunk;
    while (true) {
        const auto hit = html.find(kMarker, searchFrom);
        if (hit == std::string_view::npos) break;
        std::size_t pos = hit + kMarker.size();
        while (pos < html.size() && (html[pos] == ' ' || html[pos] == '\t' || html[pos] == '\n' || html[pos] == '\r')) {
            ++pos;
        }
        if (pos < html.size() && html[pos] == '"' && parseJsonString(html, pos, chunk)) {
            stream.append(chunk);
            searchFrom = pos;
        } else {
            searchFrom = hit + kMarker.size();
        }
    }
    return stream;
}

// Find balanced `[...]` or `{...}` starting at `openPos`, respecting JSON string quotes.
inline std::string_view extractBalancedJson(std::string_view src, std::size_t openPos) {
    if (openPos >= src.size()) return {};
    const char openCh = src[openPos];
    const char closeCh = (openCh == '[') ? ']' : (openCh == '{' ? '}' : '\0');
    if (!closeCh) return {};
    int depth = 0;
    bool inStr = false;
    for (std::size_t i = openPos; i < src.size(); ++i) {
        const char c = src[i];
        if (inStr) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                inStr = false;
            }
            continue;
        }
        if (c == '"') {
            inStr = true;
        } else if (c == openCh) {
            ++depth;
        } else if (c == closeCh) {
            --depth;
            if (depth == 0) return src.substr(openPos, i - openPos + 1);
        }
    }
    return {};
}

// Extract top-level objects `{...}` inside a JSON array `[ {...}, {...} ]`.
inline std::vector<std::string_view> splitJsonArrayObjects(std::string_view arr) {
    std::vector<std::string_view> items;
    if (arr.size() < 2 || arr.front() != '[') return items;
    std::size_t pos = 1;
    while (pos < arr.size()) {
        while (pos < arr.size() && arr[pos] != '{' && arr[pos] != ']') {
            if (arr[pos] == '"') {
                std::string dummy;
                if (!parseJsonString(arr, pos, dummy)) return items;
            } else {
                ++pos;
            }
        }
        if (pos >= arr.size() || arr[pos] == ']') break;
        const auto obj = extractBalancedJson(arr, pos);
        if (obj.empty()) break;
        items.push_back(obj);
        pos += obj.size();
    }
    return items;
}

// Find `"key":` at top level of a JSON object `{...}` (depth == 1) and return position of value.
inline std::size_t findObjectField(std::string_view obj, std::string_view key) {
    if (obj.size() < 2 || obj.front() != '{') return std::string_view::npos;
    int depth = 0;
    std::string strVal;
    for (std::size_t i = 0; i < obj.size(); ++i) {
        const char c = obj[i];
        if (c == '"') {
            const bool atTopKey = (depth == 1);
            if (!parseJsonString(obj, i, strVal)) return std::string_view::npos;
            --i;  // compensate for loop ++i
            if (atTopKey) {
                std::size_t p = i + 1;
                while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t' || obj[p] == '\r' || obj[p] == '\n')) ++p;
                if (p < obj.size() && obj[p] == ':') {
                    ++p;
                    while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t' || obj[p] == '\r' || obj[p] == '\n')) ++p;
                    if (strVal == key) return p;
                }
            }
            continue;
        }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') --depth;
    }
    return std::string_view::npos;
}

inline bool readObjectString(std::string_view obj, std::string_view key, std::string& out) {
    auto pos = findObjectField(obj, key);
    if (pos == std::string_view::npos || pos >= obj.size() || obj[pos] != '"') return false;
    return parseJsonString(obj, pos, out);
}

inline bool readObjectInt(std::string_view obj, std::string_view key, int& out) {
    auto pos = findObjectField(obj, key);
    if (pos == std::string_view::npos || pos >= obj.size()) return false;
    bool neg = false;
    if (obj[pos] == '-') { neg = true; ++pos; }
    if (pos >= obj.size() || obj[pos] < '0' || obj[pos] > '9') return false;
    int val = 0;
    while (pos < obj.size() && obj[pos] >= '0' && obj[pos] <= '9') {
        val = val * 10 + (obj[pos++] - '0');
    }
    out = neg ? -val : val;
    return true;
}

inline bool readObjectBool(std::string_view obj, std::string_view key, bool& out) {
    auto pos = findObjectField(obj, key);
    if (pos == std::string_view::npos) return false;
    if (obj.substr(pos, 4) == "true") { out = true; return true; }
    if (obj.substr(pos, 5) == "false") { out = false; return true; }
    return false;
}

inline bool decodeBenefitBase64(std::string_view b64, std::array<std::uint16_t, 5040>& out) {
    static constexpr std::int8_t kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };
    if (b64.size() != 13440) return false;
    auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
    std::size_t o = 0;
    for (std::size_t i = 0; i < 13440; i += 4) {
        const int a = kDec[static_cast<unsigned char>(b64[i])];
        const int b = kDec[static_cast<unsigned char>(b64[i + 1])];
        const int c = kDec[static_cast<unsigned char>(b64[i + 2])];
        const int d = kDec[static_cast<unsigned char>(b64[i + 3])];
        if (a < 0 || b < 0 || c == -1 || d == -1) return false;
        const std::uint32_t triple = (static_cast<std::uint32_t>(a) << 18) |
                                     (static_cast<std::uint32_t>(b) << 12) |
                                     (static_cast<std::uint32_t>(c > 0 ? c : 0) << 6) |
                                     static_cast<std::uint32_t>(d > 0 ? d : 0);
        if (o < 10080) bytes[o++] = static_cast<std::uint8_t>((triple >> 16) & 0xFF);
        if (c != -2 && o < 10080) bytes[o++] = static_cast<std::uint8_t>((triple >> 8) & 0xFF);
        if (d != -2 && o < 10080) bytes[o++] = static_cast<std::uint8_t>(triple & 0xFF);
    }
    return o == 10080;
}

inline void populateFoldFields(CatalogSong& song) {
    song.foldPrimary = foldTitle(song.title, false);
    song.foldNorm = foldTitle(song.titleNormalized, false);
    song.foldZeroPrimary = foldTitle(song.title, true);
    song.foldZeroNorm = foldTitle(song.titleNormalized, true);
}

inline bool parseCatalogHtml(std::string_view html, std::vector<CatalogSong>& outSongs) {
    const std::string rsc = extractRscStream(html);
    const auto keyPos = rsc.find("\"songs\":[{");
    if (keyPos == std::string::npos) return false;
    const auto arrView = extractBalancedJson(rsc, keyPos + 8);
    if (arrView.empty()) return false;
    const auto objs = splitJsonArrayObjects(arrView);
    if (objs.empty()) return false;

    std::vector<CatalogSong> parsed;
    parsed.reserve(objs.size());
    for (const auto obj : objs) {
        CatalogSong s{};
        std::string titleU8, normU8;
        if (!readObjectString(obj, "textageTag", s.tag) || s.tag.empty()) continue;
        if (!readObjectString(obj, "title", titleU8)) continue;
        if (!readObjectString(obj, "titleNormalized", normU8)) normU8 = titleU8;
        readObjectInt(obj, "version", s.version);
        const auto chartsPos = findObjectField(obj, "charts");
        if (chartsPos != std::string_view::npos && chartsPos < obj.size() && obj[chartsPos] == '[') {
            const auto chartsArr = extractBalancedJson(obj, chartsPos);
            std::size_t p = 1;
            std::string diffStr;
            while (p < chartsArr.size()) {
                if (chartsArr[p] == '"' && parseJsonString(chartsArr, p, diffStr)) {
                    const int d = parseDifficultyName(diffStr);
                    if (d >= 0) s.chartMask |= static_cast<std::uint8_t>(1u << d);
                } else if (chartsArr[p] == '{') {
                    const auto cObj = extractBalancedJson(chartsArr, p);
                    if (cObj.empty()) break;
                    if (readObjectString(cObj, "difficulty", diffStr)) {
                        const int d = parseDifficultyName(diffStr);
                        if (d >= 0) s.chartMask |= static_cast<std::uint8_t>(1u << d);
                    }
                    p += cObj.size();
                } else {
                    ++p;
                }
            }
        }
        s.title = utf8ToWide(titleU8);
        s.titleNormalized = utf8ToWide(normU8);
        populateFoldFields(s);
        parsed.push_back(std::move(s));
    }
    if (parsed.empty()) return false;
    outSongs = std::move(parsed);
    return true;
}

// Walk React Flight RSC stream row-by-row (handling length-prefixed `T<hex_len>,` rows with no trailing newline!)
// and parse all charts on a `/songs/<tag>` page.
inline bool parseSongHtml(std::string_view html, std::array<bool, 5>& hasDiff,
                          std::array<ChartBlob, 5>& outCharts) {
    hasDiff.fill(false);
    const std::string rsc = extractRscStream(html);
    if (rsc.empty()) return false;

    std::unordered_map<std::string, std::string_view> textChunks;
    std::size_t pos = 0;
    while (pos < rsc.size()) {
        if (rsc[pos] == '\n' || rsc[pos] == '\r') { ++pos; continue; }
        std::size_t idEnd = pos;
        while (idEnd < rsc.size() && hexDigit(rsc[idEnd]) >= 0) ++idEnd;
        if (idEnd > pos && idEnd + 2 < rsc.size() && rsc[idEnd] == ':' && rsc[idEnd + 1] == 'T') {
            std::size_t lenEnd = idEnd + 2;
            std::size_t byteLen = 0;
            while (lenEnd < rsc.size() && hexDigit(rsc[lenEnd]) >= 0) {
                byteLen = (byteLen << 4) | static_cast<std::size_t>(hexDigit(rsc[lenEnd]));
                ++lenEnd;
            }
            if (lenEnd > idEnd + 2 && lenEnd < rsc.size() && rsc[lenEnd] == ',' &&
                lenEnd + 1 + byteLen <= rsc.size()) {
                const std::string rowId(rsc.substr(pos, idEnd - pos));
                textChunks[rowId] = std::string_view(rsc).substr(lenEnd + 1, byteLen);
                pos = lenEnd + 1 + byteLen;
                continue;
            }
        }
        const auto nl = rsc.find('\n', pos);
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }

    const auto chartsKey = rsc.find("\"charts\":[{");
    if (chartsKey == std::string::npos) return false;
    const auto chartsArr = extractBalancedJson(rsc, chartsKey + 9);
    if (chartsArr.empty()) return false;

    bool any = false;
    for (const auto cObj : splitJsonArrayObjects(chartsArr)) {
        std::string diffName;
        if (!readObjectString(cObj, "difficulty", diffName)) continue;
        const int d = parseDifficultyName(diffName);
        if (d < 0 || d >= 5) continue;
        const auto sumPos = findObjectField(cObj, "summary");
        if (sumPos == std::string_view::npos || sumPos >= cObj.size() || cObj[sumPos] != '{') continue;
        const auto sumObj = extractBalancedJson(cObj, sumPos);
        if (sumObj.empty()) continue;

        ChartBlob blob{};
        readObjectBool(sumObj, "negligible", blob.negligible);
        std::string refOrB64;
        if (!readObjectString(sumObj, "rankByPermIdB64", refOrB64) || refOrB64.empty()) continue;
        std::string_view b64View = refOrB64;
        if (refOrB64[0] == '$') {
            const auto it = textChunks.find(refOrB64.substr(1));
            if (it == textChunks.end()) continue;
            b64View = it->second;
        }
        if (!decodeBenefitBase64(b64View, blob.benefit)) continue;
        hasDiff[d] = true;
        outCharts[d] = blob;
        any = true;
    }
    return any;
}

inline ChartView analyzeChart(const ChartBlob& blob, int musicId, int difficulty, int level, int side) {
    const auto& pt = permTable();
    ChartView view{};
    view.status = Status::Ready;
    view.negligible = blob.negligible;
    view.fromCache = blob.fromCache;
    view.fetchMs = blob.fetchMs;
    view.musicId = musicId;
    view.difficulty = difficulty;
    view.level = level;
    view.side = side;

    int ceiling = 0;
    for (int i = 0; i < 5040; ++i) {
        if (blob.benefit[i] > ceiling) ceiling = blob.benefit[i];
    }
    view.ceiling = ceiling;

    // Count exact frequency histogram of benefit[0..10000] so exact 1..5040 ranks take O(1)!
    std::array<std::uint16_t, 10001> greaterCount{};
    std::array<std::uint16_t, 10001> freq{};
    int bestCnt = 0;
    int goodPlusCnt = 0;
    for (int i = 0; i < 5040; ++i) {
        const int v = blob.benefit[i];
        if (v >= 0 && v <= 10000) ++freq[v];
        if (ceiling - v <= 100) ++bestCnt;
        if (ceiling - v <= 400) ++goodPlusCnt;
    }
    int running = 0;
    for (int v = 10000; v >= 0; --v) {
        greaterCount[v] = static_cast<std::uint16_t>(running);
        running += freq[v];
    }

    view.randomBestCount = bestCnt;
    view.randomGoodPlusCount = goodPlusCnt;
    view.regularBand = classifyBand(ceiling, blob.benefit[side == 1 ? pt.regularId2P : pt.regularId1P]);
    view.mirrorBand = classifyBand(ceiling, blob.benefit[side == 1 ? pt.mirrorId2P : pt.mirrorId1P]);

    const auto& rIds = (side == 1) ? pt.rRandomIds2P : pt.rRandomIds1P;
    for (int id : rIds) {
        const Band b = classifyBand(ceiling, blob.benefit[id]);
        if (b == Band::Best) ++view.rRandomBestCount;
        if (b == Band::Best || b == Band::Good) ++view.rRandomGoodPlusCount;
    }

    if (blob.negligible) return view;

    // Find top 5% benefit threshold (252nd highest out of 5040).
    int top5Threshold = 0;
    for (int v = 10000; v >= 0; --v) {
        if (greaterCount[v] + freq[v] >= 252) {
            top5Threshold = v;
            break;
        }
    }

    // Group all 5040 side-local boards by their 35 scratch-side 3-key combinations.
    struct GroupBest {
        int group = -1;
        int bestSidePermId = -1;
        int bestVal = -1;
        int secondSidePermId = -1;
        int secondVal = -1;
    };
    std::array<GroupBest, 35> groups{};
    for (int g = 0; g < 35; ++g) groups[g].group = g;

    for (int sidePermId = 0; sidePermId < 5040; ++sidePermId) {
        const auto& pe = pt.entries[sidePermId];
        const int normId = (side == 1) ? pe.revId : sidePermId;
        const int v = blob.benefit[normId];
        const int g = (side == 1) ? pe.group2P : pe.group1P;
        auto& gb = groups[g];
        if (v > gb.bestVal) {
            gb.secondVal = gb.bestVal;
            gb.secondSidePermId = gb.bestSidePermId;
            gb.bestVal = v;
            gb.bestSidePermId = sidePermId;
        } else if (v > gb.secondVal && pe.text[3] != pt.entries[gb.bestSidePermId].text[3]) {
            // Distinct center key so fallback variation from same scratch group still feels meaningfully different.
            gb.secondVal = v;
            gb.secondSidePermId = sidePermId;
        }
    }

    std::sort(groups.begin(), groups.end(), [](const GroupBest& a, const GroupBest& b) {
        if (a.bestVal != b.bestVal) return a.bestVal > b.bestVal;
        return a.bestSidePermId < b.bestSidePermId;
    });

    const auto addRec = [&](int sidePermId, int val, bool isOverallBest) {
        if (sidePermId < 0 || view.recCount >= 4) return;
        for (int i = 0; i < view.recCount; ++i) {
            if (std::wcscmp(view.recs[i].laneText, pt.entries[sidePermId].text) == 0) return;
        }
        auto& r = view.recs[view.recCount++];
        std::memcpy(r.laneText, pt.entries[sidePermId].text, sizeof(r.laneText));
        std::memcpy(r.scratchKeys,
                    (side == 1) ? pt.entries[sidePermId].scratch2P : pt.entries[sidePermId].scratch1P,
                    sizeof(r.scratchKeys));
        r.value = val;
        r.rank = 1 + greaterCount[val];
        r.band = classifyBand(ceiling, val);
        r.overallBest = isOverallBest;
    };

    // Always add overall #1 first, then distinct scratch-side groups that are Good+ or within top 5%.
    const int minQualifying = std::min(top5Threshold, std::max(0, ceiling - 400));
    for (int g = 0; g < 35 && view.recCount < 4; ++g) {
        if (g == 0 || groups[g].bestVal >= minQualifying) {
            addRec(groups[g].bestSidePermId, groups[g].bestVal, g == 0);
        }
    }
    // If fewer than 4 scratch groups qualified, fill with strong 2nd representatives from qualifying groups.
    for (int g = 0; g < 35 && view.recCount < 4; ++g) {
        if (groups[g].secondSidePermId >= 0 && groups[g].secondVal >= minQualifying) {
            addRec(groups[g].secondSidePermId, groups[g].secondVal, false);
        }
    }
    return view;
}

inline BoardEval evaluateBoardBlob(const ChartBlob& blob, int side, const wchar_t* laneText7) {
    BoardEval ev{};
    const int normId = permIdForSide(laneText7, side);
    if (normId < 0 || normId >= 5040) return ev;
    int ceiling = 0;
    for (int i = 0; i < 5040; ++i) {
        if (blob.benefit[i] > ceiling) ceiling = blob.benefit[i];
    }
    const int v = blob.benefit[normId];
    int greater = 0;
    for (int i = 0; i < 5040; ++i) {
        if (blob.benefit[i] > v) ++greater;
    }
    ev.valid = true;
    ev.value = v;
    ev.rank = 1 + greater;
    ev.topPercent = 100.0 * static_cast<double>(greater) / 5039.0;
    ev.band = classifyBand(ceiling, v);
    return ev;
}

}  // namespace detail

class Client {
public:
    void start(const std::wstring& pluginDir, bool enabled, int debounceMs,
               std::function<void()> onUpdate, std::function<void(const char*)> logger) {
        enabled_ = enabled;
        debounceMs_ = std::clamp(debounceMs, 0, 2000);
        onUpdate_ = std::move(onUpdate);
        logger_ = std::move(logger);
        if (!enabled_) return;

        (void)detail::permTable();
        cacheDir_ = pluginDir + L"\\ranq_cache";
        CreateDirectoryW(cacheDir_.c_str(), nullptr);
        loadCatalogDisk();

        worker_ = std::thread([this]() { workerLoop(); });
        worker_.detach();
    }

    bool isEnabled() const { return enabled_; }
    std::uint64_t epoch() const { return epoch_.load(std::memory_order_acquire); }

    // Deterministically match a bm2dx MusicEntry to our catalog index (-1 if not in RANQ).
    int matchSongIndexLocked(int musicId, const wchar_t* titleUtf16, const char* titleSjis) {
        if (catalog_.empty()) return -1;
        if (musicId >= 0) {
            const auto it = idToCatalog_.find(musicId);
            if (it != idToCatalog_.end()) return it->second;
        }

        const std::wstring u16 = titleUtf16 ? std::wstring(titleUtf16, wcsnlen(titleUtf16, 64)) : std::wstring{};
        const std::wstring sjis = detail::sjisToWide(titleSjis, 64);

        const std::wstring f1 = detail::foldTitle(u16, false);
        const std::wstring f2 = detail::foldTitle(sjis, false);
        const std::wstring z1 = detail::foldTitle(u16, true);
        const std::wstring z2 = detail::foldTitle(sjis, true);

        std::vector<int> candidates;
        const auto collect = [&](const std::wstring& key, bool zeroFold) {
            if (key.empty()) return;
            for (int idx = 0; idx < static_cast<int>(catalog_.size()); ++idx) {
                const auto& cs = catalog_[idx];
                const bool hit = zeroFold ? (cs.foldZeroPrimary == key || cs.foldZeroNorm == key)
                                          : (cs.foldPrimary == key || cs.foldNorm == key);
                if (hit && std::find(candidates.begin(), candidates.end(), idx) == candidates.end()) {
                    candidates.push_back(idx);
                }
            }
        };

        collect(f1, false);
        if (candidates.empty()) collect(f2, false);
        if (candidates.empty()) collect(z1, true);
        if (candidates.empty()) collect(z2, true);

        if (candidates.size() > 1 && musicId >= 0) {
            const int gameVer = musicId / 1000;
            std::vector<int> verFiltered;
            for (int idx : candidates) {
                const int rv = catalog_[idx].version;
                if (rv == gameVer || (rv <= 1 && musicId < 2000)) verFiltered.push_back(idx);
            }
            if (!verFiltered.empty()) candidates = std::move(verFiltered);
        }

        const int result = candidates.empty() ? -1 : candidates.front();
        if (musicId >= 0) idToCatalog_[musicId] = result;
        return result;
    }

    ChartView queryChart(int musicId, const wchar_t* titleUtf16, const char* titleSjis,
                         int difficulty, int level, int side, bool isDp, bool hasSong) {
        ChartView view{};
        view.musicId = musicId;
        view.difficulty = difficulty;
        view.level = level;
        view.side = side;

        if (!enabled_) { view.status = Status::Disabled; return view; }
        if (!hasSong) { view.status = Status::NoSong; return view; }
        if (isDp) { view.status = Status::DoublePlay; return view; }
        if (difficulty < 0 || difficulty >= 5) { view.status = Status::NotInRanq; return view; }

        std::string tag;
        ChartBlob blob{};
        bool haveBlob = false;
        {
            std::lock_guard lock(mutex_);
            if (catalog_.empty()) {
                view.status = catalogFailed_ ? Status::FetchError : Status::CatalogLoading;
                return view;
            }
            const int idx = matchSongIndexLocked(musicId, titleUtf16, titleSjis);
            if (idx < 0 || !(catalog_[idx].chartMask & (1u << difficulty))) {
                view.status = Status::NotInRanq;
                return view;
            }
            tag = catalog_[idx].tag;
            const std::string key = makeChartKey(tag, difficulty);
            const auto it = charts_.find(key);
            if (it != charts_.end()) {
                blob = it->second;
                haveBlob = true;
            } else if (loadChartDiskLocked(tag, difficulty, blob)) {
                charts_[key] = blob;
                haveBlob = true;
            } else {
                const auto failIt = failedTags_.find(tag);
                if (failIt != failedTags_.end() && failIt->second == activeSelectSeq_) {
                    view.status = Status::FetchError;
                    return view;
                }
                // Queue debounced network fetch!
                if (pendingTag_ != tag) {
                    pendingTag_ = tag;
                    pendingSeq_ = ++activeSelectSeq_;
                    pendingDue_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(debounceMs_);
                    cv_.notify_one();
                }
                view.status = Status::ChartLoading;
                return view;
            }
        }
        if (haveBlob) {
            return detail::analyzeChart(blob, musicId, difficulty, level, side);
        }
        view.status = Status::ChartLoading;
        return view;
    }

    BoardEval evaluateBoard(int musicId, const wchar_t* titleUtf16, const char* titleSjis,
                            int difficulty, int side, const wchar_t* laneText7) {
        BoardEval ev{};
        if (!enabled_ || !laneText7 || difficulty < 0 || difficulty >= 5) return ev;
        ChartBlob blob{};
        {
            std::lock_guard lock(mutex_);
            const int idx = matchSongIndexLocked(musicId, titleUtf16, titleSjis);
            if (idx < 0 || !(catalog_[idx].chartMask & (1u << difficulty))) return ev;
            const std::string& tag = catalog_[idx].tag;
            const std::string key = makeChartKey(tag, difficulty);
            const auto it = charts_.find(key);
            if (it != charts_.end()) {
                blob = it->second;
            } else if (loadChartDiskLocked(tag, difficulty, blob)) {
                charts_[key] = blob;
            } else {
                if (pendingTag_ != tag) {
                    pendingTag_ = tag;
                    pendingSeq_ = ++activeSelectSeq_;
                    pendingDue_ = std::chrono::steady_clock::now();
                    cv_.notify_one();
                }
                return ev;
            }
        }
        return detail::evaluateBoardBlob(blob, side, laneText7);
    }

    // Direct HTTPS GET helper with automatic keep-alive stale-socket retry.
    static bool httpsGet(HINTERNET connect, const wchar_t* path, std::string& bodyOut, DWORD& elapsedMsOut) {
        const ULONGLONG t0 = GetTickCount64();
        for (int attempt = 0; attempt < 2; ++attempt) {
            bodyOut.clear();
            HINTERNET req = WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
            if (!req) continue;
            bool ok = false;
            if (WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(req, nullptr)) {
                DWORD statusCode = 0;
                DWORD statusSize = sizeof(statusCode);
                if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
                                        WINHTTP_NO_HEADER_INDEX)) {
                    if (statusCode == 200) {
                        char buf[16384];
                        DWORD avail = 0;
                        ok = true;
                        while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                            const DWORD toRead = avail < sizeof(buf) ? avail : static_cast<DWORD>(sizeof(buf));
                            DWORD read = 0;
                            if (!WinHttpReadData(req, buf, toRead, &read)) { ok = false; break; }
                            if (read == 0) break;
                            bodyOut.append(buf, read);
                        }
                    } else if (statusCode >= 400 && statusCode < 500) {
                        WinHttpCloseHandle(req);
                        elapsedMsOut = static_cast<DWORD>(GetTickCount64() - t0);
                        return false;
                    }
                }
            }
            WinHttpCloseHandle(req);
            if (ok && !bodyOut.empty()) {
                elapsedMsOut = static_cast<DWORD>(GetTickCount64() - t0);
                return true;
            }
        }
        elapsedMsOut = static_cast<DWORD>(GetTickCount64() - t0);
        return false;
    }

private:
    static std::string makeChartKey(const std::string& tag, int diff) {
        return tag + ":" + detail::kDiffNames[diff];
    }

    std::wstring chartCachePath(const std::string& tag, int diff) const {
        std::wstring wtag = detail::utf8ToWide(tag);
        for (wchar_t& c : wtag) {
            if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                  (c >= L'0' && c <= L'9') || c == L'_' || c == L'-')) {
                c = L'_';
            }
        }
        const std::wstring wdiff = detail::utf8ToWide(detail::kDiffNames[diff]);
        return cacheDir_ + L"\\song_" + wtag + L"_" + wdiff + L".bin";
    }

    struct DiskHeader {
        char magic[4];
        std::uint8_t version;
        std::uint8_t difficulty;
        std::uint8_t negligible;
        std::uint8_t reserved;
    };

    bool loadChartDiskLocked(const std::string& tag, int diff, ChartBlob& out) const {
        if (cacheDir_.empty()) return false;
        const auto path = chartCachePath(tag, diff);
        const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DiskHeader hdr{};
        DWORD r1 = 0, r2 = 0;
        const bool ok = ReadFile(f, &hdr, sizeof(hdr), &r1, nullptr) && r1 == sizeof(hdr) &&
                        std::memcmp(hdr.magic, "RAN1", 4) == 0 && hdr.version == 1 &&
                        hdr.difficulty == static_cast<std::uint8_t>(diff) &&
                        ReadFile(f, out.benefit.data(), 10080, &r2, nullptr) && r2 == 10080;
        CloseHandle(f);
        if (!ok) return false;
        out.negligible = (hdr.negligible != 0);
        out.fromCache = true;
        out.fetchMs = 0;
        return true;
    }

    void saveChartDisk(const std::string& tag, int diff, const ChartBlob& blob) const {
        if (cacheDir_.empty()) return;
        const auto path = chartCachePath(tag, diff);
        const auto tmp = path + L".tmp";
        const HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DiskHeader hdr{{'R', 'A', 'N', '1'}, 1, static_cast<std::uint8_t>(diff),
                       static_cast<std::uint8_t>(blob.negligible ? 1 : 0), 0};
        DWORD w1 = 0, w2 = 0;
        const bool ok = WriteFile(f, &hdr, sizeof(hdr), &w1, nullptr) && w1 == sizeof(hdr) &&
                        WriteFile(f, blob.benefit.data(), 10080, &w2, nullptr) && w2 == 10080;
        CloseHandle(f);
        if (ok) {
            MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        } else {
            DeleteFileW(tmp.c_str());
        }
    }

    void loadCatalogDisk() {
        if (cacheDir_.empty()) return;
        const auto path = cacheDir_ + L"\\catalog.tsv";
        const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 4 * 1024 * 1024) {
            CloseHandle(f);
            return;
        }
        std::string text(static_cast<std::size_t>(sz.QuadPart), '\0');
        DWORD read = 0;
        const bool ok = ReadFile(f, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) &&
                        read == text.size();
        CloseHandle(f);
        if (!ok) return;

        std::vector<CatalogSong> loaded;
        std::size_t start = 0;
        while (start < text.size()) {
            auto end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            std::string_view line(text.data() + start, end - start);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            start = end + 1;
            if (line.empty()) continue;

            // Format: tag \t version \t chartMask \t title \t titleNormalized
            const auto t1 = line.find('\t');
            if (t1 == std::string_view::npos) continue;
            const auto t2 = line.find('\t', t1 + 1);
            if (t2 == std::string_view::npos) continue;
            const auto t3 = line.find('\t', t2 + 1);
            if (t3 == std::string_view::npos) continue;
            const auto t4 = line.find('\t', t3 + 1);
            if (t4 == std::string_view::npos) continue;

            CatalogSong s{};
            s.tag = std::string(line.substr(0, t1));
            s.version = std::atoi(std::string(line.substr(t1 + 1, t2 - t1 - 1)).c_str());
            s.chartMask = static_cast<std::uint8_t>(
                std::atoi(std::string(line.substr(t2 + 1, t3 - t2 - 1)).c_str()));
            s.title = detail::utf8ToWide(line.substr(t3 + 1, t4 - t3 - 1));
            s.titleNormalized = detail::utf8ToWide(line.substr(t4 + 1));
            if (s.tag.empty() || s.title.empty() || s.chartMask == 0) continue;
            detail::populateFoldFields(s);
            loaded.push_back(std::move(s));
        }
        if (!loaded.empty()) {
            std::lock_guard lock(mutex_);
            catalog_ = std::move(loaded);
            idToCatalog_.clear();
            epoch_.fetch_add(1, std::memory_order_release);
        }
    }

    void saveCatalogDisk(const std::vector<CatalogSong>& songs) const {
        if (cacheDir_.empty() || songs.empty()) return;
        std::string out;
        out.reserve(songs.size() * 80);
        const auto sanitize = [](std::string s) {
            for (char& c : s) {
                if (c == '\t' || c == '\r' || c == '\n') c = ' ';
            }
            return s;
        };
        for (const auto& s : songs) {
            char nums[32]{};
            std::snprintf(nums, sizeof(nums), "\t%d\t%u\t", s.version, static_cast<unsigned>(s.chartMask));
            out.append(sanitize(s.tag));
            out.append(nums);
            out.append(sanitize(detail::wideToUtf8(s.title)));
            out.push_back('\t');
            out.append(sanitize(detail::wideToUtf8(s.titleNormalized)));
            out.push_back('\n');
        }
        const auto path = cacheDir_ + L"\\catalog.tsv";
        const auto tmp = path + L".tmp";
        const HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        const bool ok = WriteFile(f, out.data(), static_cast<DWORD>(out.size()), &written, nullptr) &&
                        written == out.size();
        CloseHandle(f);
        if (ok) {
            MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        } else {
            DeleteFileW(tmp.c_str());
        }
    }

    void logMsg(const char* text) const {
        if (logger_) logger_(text);
    }

    void notifyUi() const {
        epoch_.fetch_add(1, std::memory_order_release);
        if (onUpdate_) onUpdate_();
    }

    void workerLoop() {
        HINTERNET session = WinHttpOpen(L"IIDXRandomPractice-RANQ/1.0",
                                        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) {
            logMsg("RANQ: WinHttpOpen failed.");
            std::lock_guard lock(mutex_);
            catalogFailed_ = catalog_.empty();
            notifyUi();
            return;
        }
        WinHttpSetTimeouts(session, 4000, 4000, 5000, 5000);
        constexpr DWORD kOptDecompression = 118;  // WINHTTP_OPTION_DECOMPRESSION
        DWORD decompFlags = 0x00000003;           // GZIP | DEFLATE
        WinHttpSetOption(session, kOptDecompression, &decompFlags, sizeof(decompFlags));
        HINTERNET connect = WinHttpConnect(session, L"iidx-ranq.pages.dev", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!connect) {
            logMsg("RANQ: WinHttpConnect failed.");
            WinHttpCloseHandle(session);
            std::lock_guard lock(mutex_);
            catalogFailed_ = catalog_.empty();
            notifyUi();
            return;
        }

        // 1. Refresh /songs catalog asynchronously at startup.
        {
            std::string html;
            DWORD ms = 0;
            std::vector<CatalogSong> fresh;
            if (httpsGet(connect, L"/songs", html, ms) && detail::parseCatalogHtml(html, fresh)) {
                saveCatalogDisk(fresh);
                {
                    std::lock_guard lock(mutex_);
                    catalog_ = std::move(fresh);
                    idToCatalog_.clear();
                    catalogFailed_ = false;
                }
                char msg[128]{};
                std::snprintf(msg, sizeof(msg), "RANQ: synced %u catalog songs in %lu ms.",
                              static_cast<unsigned>(catalog_.size()), static_cast<unsigned long>(ms));
                logMsg(msg);
                notifyUi();
            } else {
                std::lock_guard lock(mutex_);
                if (catalog_.empty()) {
                    catalogFailed_ = true;
                    logMsg("RANQ: could not fetch /songs and no local catalog cache.");
                } else {
                    logMsg("RANQ: offline; using local cached catalog.");
                }
                notifyUi();
            }
        }

        // 2. Serve debounced per-song fetches over persistent keep-alive TLS connection.
        while (true) {
            std::string tagToFetch;
            std::uint64_t seqToFetch = 0;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this]() { return !pendingTag_.empty(); });
                while (!pendingTag_.empty()) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now >= pendingDue_) break;
                    cv_.wait_until(lock, pendingDue_);
                }
                tagToFetch = std::move(pendingTag_);
                pendingTag_.clear();
                seqToFetch = pendingSeq_;
            }
            if (tagToFetch.empty()) continue;

            const std::wstring wpath = L"/songs/" + detail::utf8ToWide(tagToFetch);
            std::string html;
            DWORD ms = 0;
            std::array<bool, 5> hasDiff{};
            std::array<ChartBlob, 5> parsed{};
            if (httpsGet(connect, wpath.c_str(), html, ms) && detail::parseSongHtml(html, hasDiff, parsed)) {
                for (int d = 0; d < 5; ++d) {
                    if (!hasDiff[d]) continue;
                    parsed[d].fromCache = false;
                    parsed[d].fetchMs = ms;
                    saveChartDisk(tagToFetch, d, parsed[d]);
                }
                {
                    std::lock_guard lock(mutex_);
                    for (int d = 0; d < 5; ++d) {
                        if (hasDiff[d]) charts_[makeChartKey(tagToFetch, d)] = parsed[d];
                    }
                    failedTags_.erase(tagToFetch);
                }
                char msg[128]{};
                std::snprintf(msg, sizeof(msg), "RANQ: fetched /songs/%s in %lu ms.",
                              tagToFetch.c_str(), static_cast<unsigned long>(ms));
                logMsg(msg);
                notifyUi();
            } else {
                {
                    std::lock_guard lock(mutex_);
                    failedTags_[tagToFetch] = seqToFetch;
                }
                char msg[128]{};
                std::snprintf(msg, sizeof(msg), "RANQ: failed to fetch /songs/%s.", tagToFetch.c_str());
                logMsg(msg);
                notifyUi();
            }
        }
    }

    bool enabled_ = true;
    int debounceMs_ = 120;
    std::wstring cacheDir_;
    std::function<void()> onUpdate_;
    std::function<void(const char*)> logger_;
    mutable std::atomic<std::uint64_t> epoch_{1};

    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<CatalogSong> catalog_;
    std::unordered_map<int, int> idToCatalog_;
    std::unordered_map<std::string, ChartBlob> charts_;
    std::unordered_map<std::string, std::uint64_t> failedTags_;
    bool catalogFailed_ = false;
    std::string pendingTag_;
    std::uint64_t activeSelectSeq_ = 0;
    std::uint64_t pendingSeq_ = 0;
    std::chrono::steady_clock::time_point pendingDue_{};
    std::thread worker_;
};

}  // namespace ranq
