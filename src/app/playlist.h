// playlist.h - プレイリストファイル (M3U / M3U8 / PLS / WPL / ZPL / XSPF / ASX / WAX) の読み取り
#pragma once
#include <string>
#include <vector>

struct PlaylistEntry {
    std::wstring path;    // 絶対パスにした曲の場所 (ファイル・フォルダ・CUE・別のプレイリスト)
    std::wstring title;   // プレイリストに書かれた曲名 (無ければ空)
};

// 拡張子がプレイリストのものか
bool op_is_playlist_ext(const std::wstring& path);

// プレイリストを読んで、書かれている順に曲の場所を返す。相対パスはプレイリストのあるフォルダから解決する。
// http:// などネット上の場所は扱えないので数だけ数える (skippedUrl)。ファイルが読めなければ false。
bool op_read_playlist(const std::wstring& path, std::vector<PlaylistEntry>& out, int* skippedUrl = nullptr);
