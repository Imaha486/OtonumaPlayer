# CMakeLists.txt - mingw-w64 / MSVC 共通 (Visual Studio 2026 では OtonumaPlayer.sln を使ってください)
cmake_minimum_required(VERSION 3.16)
project(OtonumaPlayer CXX RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00)
if(MSVC)
  add_compile_options(/utf-8 /W3 /MP)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  add_compile_options(-Wall -Wno-unknown-pragmas -Wno-missing-field-initializers -O2)
  add_link_options(-static -static-libgcc -static-libstdc++)
endif()

add_executable(OtonumaPlayer WIN32
  src/app/main.cpp
  src/app/playlist.cpp
  src/app/settings_dlg.cpp
  src/player/player.cpp
  src/decode/source.cpp
  src/decode/dec_flac.cpp
  src/decode/dec_wav.cpp
  src/decode/dec_dsd.cpp
  src/decode/dec_cue.cpp
  src/decode/dec_dsd2pcm.cpp
  src/decode/dec_mp3.cpp
  src/decode/dec_vorbis.cpp
  src/decode/dec_mf.cpp
  src/engine/util.cpp
  src/common/lang.cpp
  src/backend/backend_common.cpp
  src/backend/be_null.cpp
  src/backend/be_wasapi.cpp
  src/backend/be_ks.cpp
  src/backend/be_asio.cpp
  res/app.rc)
target_link_libraries(OtonumaPlayer ksuser setupapi avrt ole32 oleaut32 uuid winmm shell32 shlwapi advapi32 user32 comctl32 gdi32 comdlg32 mfuuid)
if(NOT MSVC)
  target_link_options(OtonumaPlayer PRIVATE -municode)
endif()
