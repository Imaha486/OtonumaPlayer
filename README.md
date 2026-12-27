# OtonumaPlayer

日本語 | [English](README_en.md)

**FLAC / DSD をダブルクリックですぐ鳴らすための、素朴な音楽プレーヤー** (Windows 10 / 11、x64)。

![OtonumaPlayer の画面。左が再生中のウインドウ、右が「出力と音質の設定」](docs/screenshot.png)

ダウンロードは [Releases](https://github.com/Imaha486/OtonumaPlayer/releases) から。

見た目は Media Player Classic のような Win32 そのままの小さなウインドウです。ライブラリ管理もアルバム画像もありません。その代わり、USB-DAC への渡し方は [OtonumaASIO](https://github.com/Imaha486/OtonumaASIO) と同じ出力部で細かく調整できます。

## 特徴

- 対応形式: FLAC / WAV / DSF / DFF (非圧縮) / MP3 / M4A (AAC・Apple Lossless) / Ogg Vorbis / CUE シート / プレイリスト (M3U・M3U8・PLS・WPL・ZPL・XSPF・ASX・WAX)
- 出力方式: WASAPI 排他 / Kernel Streaming (パケット・WaveRT) / ASIO (ネイティブ DSD・DoP)
- Bluetooth ヘッドセットなど排他で開けない機器は WASAPI 共有 (Windows のミキサー経由) で再生
- デバイスプリセット: 出力先と調整値の組を 3 つまで登録し、つながっている機器に合わせて自動で使い分け
- 音量 100% のときはビットパーフェクト (リサンプル・ディザなし)
- 受け渡し周期 (1〜1000 Hz)、駆動方式、先読みバッファ、スレッド優先度、CPU コア固定、タイマー分解能、メモリ再生などを調整可能
- フォルダや複数ファイルを開くとトラックリストを表示 (ダブルクリックで選曲)
- ギャップレス再生 (次の曲を先に開いておき、同じレートなら 1 サンプルの隙間もなくつなぐ)
- 再生終了後の処理を選択 (アルバムの最後で停止 / アルバムをループ / 1 曲をループ / 停止)。ボタン 1 つで切り替え
- CUE シート対応 (BIN+CUE、WAV/FLAC+CUE。プリギャップを再現)
- 画面は日本語と English を切り替え可能 (初回起動時に選択、あとから「設定 → 言語 / Language」で変更)
- インストール不要・単体 EXE。設定は EXE と同じフォルダの `OtonumaPlayer.ini`

## 操作

| 操作 | キー / マウス |
|---|---|
| 再生 / 一時停止 | Space、黒い欄をクリック |
| 停止 | `.` |
| 10 秒戻る / 進む | ← / → |
| 音量 | ↑ / ↓、マウスホイール |
| 前 / 次のファイル | PageUp / PageDown |
| 開く | Ctrl+O、ファイルやフォルダをドロップ |
| リストの曲を再生 | 行をダブルクリック、Enter |
| 出力と音質の設定 | O |

詳しい使い方と各設定の意味は [docs/manual.html](docs/manual.html) にあります (English: [docs/manual_en.html](docs/manual_en.html))。

## ビルド

Visual Studio 2026 (C++ によるデスクトップ開発) で `OtonumaPlayer.sln` を開き、`Release | x64` でビルドします。`bin\x64\Release\OtonumaPlayer.exe` ができます。外部ライブラリは不要です。

CMake でもビルドできます。

```
cmake -B build -A x64
cmake --build build --config Release
```

## 構成

```
src/app      ウインドウ・操作・設定ダイアログ・プレイリストファイルの読み取り
src/player   再生エンジン (デコード → リングバッファ → 出力)
src/decode   FLAC (dr_flac) / WAV / DSF / DFF / MP3 (dr_mp3) / Ogg Vorbis (stb_vorbis) / M4A (Media Foundation) / CUE の読み取り
src/backend  出力 (WASAPI 排他 / KS / ASIO)。OtonumaASIO と共通
src/engine   リングバッファ・タイマーなどの小物
```

## ライセンス

MIT License。FLAC と MP3 の読み取りには [dr_flac / dr_mp3](https://github.com/mackron/dr_libs) (David Reid、public domain / MIT-0)、Ogg Vorbis の読み取りには [stb_vorbis](https://github.com/nothings/stb) (Sean Barrett、public domain / MIT) を使っています。M4A (AAC / Apple Lossless) は、デコーダーを同梱せず Windows 標準の Media Foundation を呼び出して読みます。ASIO のインターフェース定義は Steinberg SDK を使わない自前のものです。ASIO は Steinberg Media Technologies GmbH の商標です。
