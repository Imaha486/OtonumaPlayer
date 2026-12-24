// lang.h - 画面に出す文字列の言語切り替え (日本語 / English)
//
// ソースには日本語で書き、TR(L"…") で包む。英語が選ばれているときは lang.cpp の対応表で英語に置き換わる。
// 対応表に無い文字列はそのまま (日本語のまま) 返す。
#pragma once

enum { OP_LANG_JA = 0, OP_LANG_EN = 1 };

void op_set_lang(int lang);
int op_lang();
const wchar_t* op_tr(const wchar_t* ja);

#define TR(s) op_tr(s)
