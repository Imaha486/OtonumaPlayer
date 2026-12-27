// playlist.cpp - プレイリストファイルの読み取り
//   M3U / M3U8  : 1 行に 1 曲。#EXTINF:秒,曲名 が前の行にあれば曲名に使う
//   PLS         : INI 形式。FileN= / TitleN=
//   WPL / ZPL   : Windows Media Player / Zune の XML。<media src="...">
//   XSPF        : XML。<track><location>file:///...</location><title>...</title></track>
//   ASX / WAX   : Windows Media の XML。<entry><title>...</title><ref href="..."/></entry>
#include "playlist.h"
#include <windows.h>
#include <algorithm>
#include <map>

namespace {

bool ext_is(const std::wstring& p, const wchar_t* ext) {
    size_t d = p.find_last_of(L'.');
    size_t s = p.find_last_of(L"\\/");
    if (d == std::wstring::npos || (s != std::wstring::npos && d < s)) return false;
    return _wcsicmp(p.c_str() + d, ext) == 0;
}

bool read_all(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 32 * 1024 * 1024) { CloseHandle(h); return false; }   // 32 MB を超えるものはプレイリストではない
    out.resize((size_t)sz.QuadPart);
    size_t got = 0;
    while (got < out.size()) {
        DWORD n = 0;
        if (!ReadFile(h, &out[got], (DWORD)std::min<size_t>(out.size() - got, 1 << 20), &n, nullptr) || n == 0) break;
        got += n;
    }
    CloseHandle(h);
    out.resize(got);
    return true;
}

std::wstring from_cp(const char* p, size_t n, UINT cp, DWORD flags = 0) {
    if (n == 0) return std::wstring();
    int len = MultiByteToWideChar(cp, flags, p, (int)n, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(cp, flags, p, (int)n, &w[0], len);
    return w;
}

// 文字コードを見分けて UTF-16 にする。BOM があればそれに従い、無ければ「UTF-8 として正しければ UTF-8、
// そうでなければ Windows の既定の文字コード (日本語環境ならシフト JIS)」。M3U8 は決まりどおり UTF-8。
std::wstring decode_text(const std::string& b, bool preferUtf8) {
    const unsigned char* u = (const unsigned char*)b.data();
    size_t n = b.size();
    if (n >= 2 && u[0] == 0xFF && u[1] == 0xFE) return std::wstring((const wchar_t*)(b.data() + 2), (n - 2) / 2);
    if (n >= 2 && u[0] == 0xFE && u[1] == 0xFF) {
        std::wstring w((n - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); i++) w[i] = (wchar_t)((u[2 + i * 2] << 8) | u[3 + i * 2]);
        return w;
    }
    if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) return from_cp(b.data() + 3, n - 3, CP_UTF8);
    if (n == 0) return std::wstring();
    const bool validUtf8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b.data(), (int)n, nullptr, 0) > 0;
    if (validUtf8 || preferUtf8) return from_cp(b.data(), n, CP_UTF8);
    return from_cp(b.data(), n, CP_ACP);
}

std::wstring trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' || s[a] == 0xFEFF)) a++;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) b--;
    return s.substr(a, b - a);
}

std::vector<std::wstring> split_lines(const std::wstring& t) {
    std::vector<std::wstring> v;
    size_t i = 0;
    while (i <= t.size()) {
        size_t j = t.find_first_of(L"\r\n", i);
        if (j == std::wstring::npos) j = t.size();
        v.push_back(t.substr(i, j - i));
        if (j >= t.size()) break;
        i = (t[j] == L'\r' && j + 1 < t.size() && t[j + 1] == L'\n') ? j + 2 : j + 1;
    }
    return v;
}

bool starts_with_i(const std::wstring& s, const wchar_t* pre) {
    size_t n = wcslen(pre);
    return s.size() >= n && _wcsnicmp(s.c_str(), pre, n) == 0;
}

// %E3%81%82 のような表記を元の文字に戻す (file:// の中身は UTF-8 を % で書いたもの)
std::wstring percent_decode(const std::wstring& s) {
    if (s.find(L'%') == std::wstring::npos) return s;
    auto hex = [](wchar_t c) { return c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1; };
    std::string bytes;
    {
        int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
        bytes.resize((size_t)len);
        if (len > 0) WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &bytes[0], len, nullptr, nullptr);
    }
    std::string out;
    for (size_t i = 0; i < bytes.size(); i++) {
        if (bytes[i] == '%' && i + 2 < bytes.size() + 0 && hex((wchar_t)(unsigned char)bytes[i + 1]) >= 0 && hex((wchar_t)(unsigned char)bytes[i + 2]) >= 0) {
            out.push_back((char)(hex((wchar_t)(unsigned char)bytes[i + 1]) * 16 + hex((wchar_t)(unsigned char)bytes[i + 2])));
            i += 2;
        } else out.push_back(bytes[i]);
    }
    std::wstring w = from_cp(out.data(), out.size(), CP_UTF8, MB_ERR_INVALID_CHARS);
    return w.empty() ? from_cp(out.data(), out.size(), CP_ACP) : w;
}

// &amp; などの XML の表記を元の文字に戻す
std::wstring xml_unescape(const std::wstring& s) {
    if (s.find(L'&') == std::wstring::npos) return s;
    std::wstring o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != L'&') { o.push_back(s[i]); continue; }
        size_t e = s.find(L';', i);
        if (e == std::wstring::npos || e - i > 10) { o.push_back(s[i]); continue; }
        std::wstring name = s.substr(i + 1, e - i - 1);
        unsigned long cp = 0; bool ok = true;
        if (name == L"amp") cp = L'&';
        else if (name == L"lt") cp = L'<';
        else if (name == L"gt") cp = L'>';
        else if (name == L"quot") cp = L'"';
        else if (name == L"apos") cp = L'\'';
        else if (name.size() > 1 && name[0] == L'#') {
            wchar_t* end = nullptr;
            cp = (name[1] == L'x' || name[1] == L'X') ? wcstoul(name.c_str() + 2, &end, 16) : wcstoul(name.c_str() + 1, &end, 10);
            ok = end && *end == 0 && cp > 0 && cp <= 0x10FFFF;
        } else ok = false;
        if (!ok) { o.push_back(s[i]); continue; }
        if (cp >= 0x10000) { cp -= 0x10000; o.push_back((wchar_t)(0xD800 + (cp >> 10))); o.push_back((wchar_t)(0xDC00 + (cp & 0x3FF))); }
        else o.push_back((wchar_t)cp);
        i = e;
    }
    return o;
}

// ---- ごく小さな XML 読み (プレイリストに必要な分だけ) ----
struct XmlTag {
    std::wstring name;                          // 小文字。名前空間の接頭辞は外す
    std::map<std::wstring, std::wstring> attr;  // 属性名は小文字
    bool closing = false, selfClose = false;
};

// i は '<' の位置。タグを読んで、'>' の次の位置を返す。コメントや <?xml ?> は name が空になる。
size_t xml_read_tag(const std::wstring& t, size_t i, XmlTag& tag) {
    tag = XmlTag();
    if (t.compare(i, 4, L"<!--") == 0) { size_t e = t.find(L"-->", i + 4); return e == std::wstring::npos ? t.size() : e + 3; }
    if (t.compare(i, 9, L"<![CDATA[") == 0) return i + 9;   // 中身は文字としてそのまま拾う (終わりの ]]> は呼び出し側で落とす)
    size_t p = i + 1;
    if (p < t.size() && (t[p] == L'?' || t[p] == L'!')) { size_t e = t.find(L'>', p); return e == std::wstring::npos ? t.size() : e + 1; }
    if (p < t.size() && t[p] == L'/') { tag.closing = true; p++; }
    size_t s = p;
    while (p < t.size() && !iswspace(t[p]) && t[p] != L'>' && t[p] != L'/') p++;
    tag.name = t.substr(s, p - s);
    size_t colon = tag.name.find(L':');
    if (colon != std::wstring::npos) tag.name = tag.name.substr(colon + 1);
    if (!tag.name.empty()) CharLowerBuffW(&tag.name[0], (DWORD)tag.name.size());
    while (p < t.size() && t[p] != L'>') {
        while (p < t.size() && (iswspace(t[p]) || t[p] == L'/')) { if (t[p] == L'/') tag.selfClose = true; p++; }
        if (p >= t.size() || t[p] == L'>') break;
        size_t ks = p;
        while (p < t.size() && !iswspace(t[p]) && t[p] != L'=' && t[p] != L'>' && t[p] != L'/') p++;
        std::wstring key = t.substr(ks, p - ks);
        if (!key.empty()) CharLowerBuffW(&key[0], (DWORD)key.size());
        while (p < t.size() && iswspace(t[p])) p++;
        std::wstring val;
        if (p < t.size() && t[p] == L'=') {
            p++;
            while (p < t.size() && iswspace(t[p])) p++;
            if (p < t.size() && (t[p] == L'"' || t[p] == L'\'')) {
                wchar_t q = t[p++];
                size_t e = t.find(q, p);
                if (e == std::wstring::npos) e = t.size();
                val = t.substr(p, e - p);
                p = e < t.size() ? e + 1 : e;
            } else {
                size_t vs = p;
                while (p < t.size() && !iswspace(t[p]) && t[p] != L'>') p++;
                val = t.substr(vs, p - vs);
            }
        }
        if (!key.empty()) tag.attr[key] = xml_unescape(val);
    }
    return p < t.size() ? p + 1 : p;
}

std::wstring clean_text(std::wstring s) {
    size_t c;
    while ((c = s.find(L"]]>")) != std::wstring::npos) s.erase(c, 3);
    return trim(xml_unescape(s));
}

struct Raw { std::wstring loc, title; };

void parse_m3u(const std::wstring& text, std::vector<Raw>& out) {
    std::wstring pending;
    for (auto& raw : split_lines(text)) {
        std::wstring l = trim(raw);
        if (l.empty()) continue;
        if (l[0] == L'#') {
            if (starts_with_i(l, L"#EXTINF:")) {
                size_t c = l.find(L',');
                pending = c == std::wstring::npos ? std::wstring() : trim(l.substr(c + 1));
            }
            continue;   // #EXTM3U、#EXTALB などその他の行は使わない
        }
        out.push_back({ l, pending });
        pending.clear();
    }
}

void parse_pls(const std::wstring& text, std::vector<Raw>& out) {
    std::map<int, Raw> m;
    for (auto& raw : split_lines(text)) {
        std::wstring l = trim(raw);
        size_t eq = l.find(L'=');
        if (l.empty() || l[0] == L'[' || l[0] == L';' || eq == std::wstring::npos) continue;
        std::wstring key = trim(l.substr(0, eq)), val = trim(l.substr(eq + 1));
        if (val.size() >= 2 && val.front() == L'"' && val.back() == L'"') val = val.substr(1, val.size() - 2);
        if (starts_with_i(key, L"File")) m[_wtoi(key.c_str() + 4)].loc = val;
        else if (starts_with_i(key, L"Title")) m[_wtoi(key.c_str() + 5)].title = val;
    }
    for (auto& kv : m) if (!kv.second.loc.empty()) out.push_back(kv.second);
}

// WPL / ZPL / XSPF / ASX をまとめて読む。拾う場所は
//   <media src="...">           (WPL / ZPL。曲名は trackTitle 属性があれば使う)
//   <track>…<location>…</location><title>…</title>…</track>   (XSPF)
//   <entry>…<ref href="..."/><title>…</title>…</entry>         (ASX / WAX)
void parse_xml(const std::wstring& t, std::vector<Raw>& out) {
    Raw cur; bool inItem = false;
    std::wstring textTag;   // いま文字を集めているタグ
    size_t textStart = 0;
    size_t i = 0;
    while (i < t.size()) {
        size_t lt = t.find(L'<', i);
        if (lt == std::wstring::npos) break;
        XmlTag tag;
        size_t next = xml_read_tag(t, lt, tag);
        if (tag.name.empty()) { i = next; continue; }
        if (!tag.closing) {
            if (tag.name == L"media") {
                auto s = tag.attr.find(L"src");
                if (s != tag.attr.end() && !s->second.empty()) {
                    Raw r; r.loc = s->second;
                    auto tt = tag.attr.find(L"tracktitle");
                    if (tt != tag.attr.end()) r.title = tt->second;
                    out.push_back(r);
                }
            } else if (tag.name == L"track" || tag.name == L"entry") {
                cur = Raw(); inItem = !tag.selfClose;
            } else if (tag.name == L"ref" && inItem) {
                auto h = tag.attr.find(L"href");
                if (h != tag.attr.end() && cur.loc.empty()) cur.loc = h->second;   // 同じ曲の予備の場所が続くことがあるので最初のものを使う
            } else if (inItem && !tag.selfClose && (tag.name == L"location" || tag.name == L"title")) {
                textTag = tag.name; textStart = next;
            }
        } else {
            if (!textTag.empty() && tag.name == textTag) {
                std::wstring v = clean_text(t.substr(textStart, lt - textStart));
                if (textTag == L"location") { if (cur.loc.empty()) cur.loc = v; }
                else if (cur.title.empty()) cur.title = v;
                textTag.clear();
            } else if (tag.name == L"track" || tag.name == L"entry") {
                if (inItem && !cur.loc.empty()) out.push_back(cur);
                inItem = false; cur = Raw(); textTag.clear();
            }
        }
        i = next;
    }
}

std::wstring dir_of(const std::wstring& p) { size_t i = p.find_last_of(L"\\/"); return i == std::wstring::npos ? std::wstring() : p.substr(0, i); }

std::wstring full_path(const std::wstring& p) {
    wchar_t full[MAX_PATH * 4];
    DWORD n = GetFullPathNameW(p.c_str(), (DWORD)(sizeof full / sizeof full[0]), full, nullptr);
    return n && n < sizeof full / sizeof full[0] ? std::wstring(full) : p;
}

// プレイリストに書かれた場所を Windows の絶対パスにする。ネット上の場所なら空を返して *url を立てる。
std::wstring resolve(std::wstring loc, const std::wstring& base, bool* url) {
    *url = false;
    loc = trim(loc);
    if (loc.size() >= 2 && loc.front() == L'"' && loc.back() == L'"') loc = loc.substr(1, loc.size() - 2);
    if (loc.empty()) return std::wstring();
    if (starts_with_i(loc, L"file:")) {
        std::wstring r = loc.substr(5);
        if (starts_with_i(r, L"///")) r = r.substr(3);                       // file:///C:/music/a.flac
        else if (starts_with_i(r, L"//localhost/")) r = r.substr(12);        // file://localhost/C:/music/a.flac
        else if (starts_with_i(r, L"//")) r = L"\\\\" + r.substr(2);         // file://server/share/a.flac
        else if (starts_with_i(r, L"/") && r.size() > 2 && r[2] == L':') r = r.substr(1);
        loc = percent_decode(r);
    } else {
        // 「何か://」で始まるものは http などネット上の場所。ドライブ名 (C:) と見分けるため :// で判定する。
        size_t c = loc.find(L"://");
        if (c != std::wstring::npos && c >= 2 && c <= 10) {
            bool scheme = true;
            for (size_t k = 0; k < c; k++) if (!iswalnum(loc[k]) && loc[k] != L'+' && loc[k] != L'-' && loc[k] != L'.') scheme = false;
            if (scheme) { *url = true; return std::wstring(); }
        }
        // 書き出したソフトによっては、ファイル名でも % 表記にしていることがある (XSPF の相対パスなど) ので、
        // そのままでは見つからず、戻したら見つかる場合だけ戻す。
    }
    std::replace(loc.begin(), loc.end(), L'/', L'\\');
    const bool hasDrive = loc.size() >= 2 && loc[1] == L':';
    const bool unc = loc.size() >= 2 && loc[0] == L'\\' && loc[1] == L'\\';
    std::wstring p;
    if (hasDrive || unc) p = loc;
    else if (!loc.empty() && loc[0] == L'\\') p = (base.size() >= 2 && base[1] == L':' ? base.substr(0, 2) : std::wstring()) + loc;   // ドライブ名なしの「\music\a.flac」は同じドライブ
    else p = base + L"\\" + loc;
    p = full_path(p);
    if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES && p.find(L'%') != std::wstring::npos) {
        std::wstring q = percent_decode(p);
        if (GetFileAttributesW(q.c_str()) != INVALID_FILE_ATTRIBUTES) p = q;
    }
    return p;
}

}  // namespace

bool op_is_playlist_ext(const std::wstring& path) {
    static const wchar_t* k[] = { L".m3u", L".m3u8", L".pls", L".wpl", L".zpl", L".xspf", L".asx", L".wax" };
    for (auto e : k) if (ext_is(path, e)) return true;
    return false;
}

bool op_read_playlist(const std::wstring& path, std::vector<PlaylistEntry>& out, int* skippedUrl) {
    if (skippedUrl) *skippedUrl = 0;
    std::string bytes;
    if (!read_all(path, bytes)) return false;
    std::wstring text = decode_text(bytes, ext_is(path, L".m3u8"));
    std::vector<Raw> raw;
    if (ext_is(path, L".pls")) parse_pls(text, raw);
    else if (ext_is(path, L".m3u") || ext_is(path, L".m3u8")) parse_m3u(text, raw);
    else parse_xml(text, raw);
    const std::wstring base = dir_of(full_path(path));
    for (auto& r : raw) {
        bool url = false;
        std::wstring p = resolve(r.loc, base, &url);
        if (url) { if (skippedUrl) (*skippedUrl)++; continue; }
        if (p.empty()) continue;
        out.push_back({ p, r.title });
    }
    return true;
}
