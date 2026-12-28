# The Fcitx5 input method: an addon that drives the shared engine
# (core/engine) and shows its candidates in its own window (Sources/Panel.cpp), on
# X11 or as a Wayland input method popup, and the settings windows (Settings/).
# build.sh fetches McBopomofo (MIT) into build/mcbopomofo and points MCBOPOMOFO here.
cmake_minimum_required(VERSION 3.16)
project(fcitx5-projectkey VERSION 0.21.6 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Fcitx5Core REQUIRED)
find_package(Fcitx5Utils REQUIRED)
find_package(Fcitx5ModuleDBus REQUIRED)
find_package(Fcitx5ModuleWayland REQUIRED)
find_package(Fcitx5ModuleNotifications REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PANEL REQUIRED IMPORTED_TARGET xcb xcb-xkb cairo cairo-xcb pangocairo wayland-client gio-2.0)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
include(GNUInstallDirs)

# The KDE settings window in the Qt that KDE's own look (the Breeze style and KDE's platform
# theme) is installed for: Qt 6 on Plasma 6, Qt 5 on Plasma 5 (Ubuntu 24.04), where a Qt 6
# window would fall back to Fusion. Distributions keep Qt's plugins in <libdir>/qt5|qt6/plugins, the
# libdir Fcitx5 is in (installed elsewhere, as by Homebrew, the install prefix's is not it).
set(PROJECTKEY_QT "" CACHE STRING "Qt for the KDE settings window: 5 or 6 (default: the one KDE's look is installed for)")
if(NOT PROJECTKEY_QT)
  set(PROJECTKEY_QT 6)
  get_filename_component(THEMES "${Fcitx5Core_DIR}/../.." ABSOLUTE)
  if(EXISTS "${THEMES}/qt5/plugins/platformthemes/KDEPlasmaPlatformTheme.so" AND
     NOT EXISTS "${THEMES}/qt6/plugins/platformthemes/KDEPlasmaPlatformTheme6.so")
    set(PROJECTKEY_QT 5)
  endif()
endif()
find_package(Qt${PROJECTKEY_QT} REQUIRED COMPONENTS Widgets DBus Network)
message(STATUS "KDE settings window: Qt ${PROJECTKEY_QT}")

# For machines without the internet: the addon and the settings windows never ask GitHub for updates or models.
option(PROJECTKEY_OFFLINE "Build without update checks and model downloads" ON)
if(PROJECTKEY_OFFLINE)
  add_compile_definitions(PROJECTKEY_OFFLINE)
endif()

set(MCBOPOMOFO "" CACHE PATH "McBopomofo checkout")
set(CORE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/engine")
add_subdirectory("${MCBOPOMOFO}/Source/Engine" mcbopomofo EXCLUDE_FROM_ALL)
# Workaround on McBopomofoLMLib over libcxx
# See: https://github.com/openvanilla/McBopomofo/pull/932
target_compile_options(McBopomofoLMLib PRIVATE "SHELL:-include iterator")

# What it learns, which the settings windows also list and delete (core/engine/model/LearningRecords.h).
pkg_check_modules(STORAGE REQUIRED IMPORTED_TARGET libsecret-1 libcrypto)
set(LEARNING_SOURCES "${CORE}/model/PersonalModel.cpp" "${CORE}/model/UserChoices.cpp" "${CORE}/model/LearningRecords.cpp")
add_library(learning STATIC Sources/Storage.cpp ${LEARNING_SOURCES})
target_link_libraries(learning PRIVATE PkgConfig::STORAGE)
target_include_directories(learning PUBLIC "${CORE}" PRIVATE "${MCBOPOMOFO}/Source/Engine")  # CharModel.h includes MemoryMappedFile.h
# The engine shared with macOS, Windows and iOS.
file(GLOB_RECURSE ENGINE_SOURCES CONFIGURE_DEPENDS "${CORE}/common/*.cpp" "${CORE}/controller/*.cpp" "${CORE}/engines/*.cpp" "${CORE}/model/*.cpp" "${CORE}/ocr/*.cpp")
file(GLOB QUIRC_SOURCES CONFIGURE_DEPENDS "${CORE}/ocr/third_party/quirc/*.c")
list(REMOVE_ITEM ENGINE_SOURCES ${LEARNING_SOURCES})
add_library(engine STATIC ${ENGINE_SOURCES} ${QUIRC_SOURCES})
target_include_directories(engine PUBLIC "${CORE}" "${MCBOPOMOFO}/Source/Engine")
find_package(Threads REQUIRED)  # SentenceModel's matrix products
target_link_libraries(engine PUBLIC learning McBopomofoLMLib MandarinLib gramambular2_lib Threads::Threads)
# The advanced model the settings windows download (core/engine/AdvancedModel.h) runs on llama.cpp
# (MIT), built in from a checkout when one is given; without it the addon never asks for one.
set(PROJECTKEY_LLAMA "" CACHE PATH "llama.cpp checkout, for the advanced model (optional)")
if(PROJECTKEY_LLAMA)
  set(BUILD_SHARED_LIBS OFF)
  # One static CPU backend for x86-64-v3 (AVX2 and FMA, since 2013 and 2015), not the build machine's own.
  foreach(option GGML_NATIVE GGML_OPENMP LLAMA_BUILD_TESTS LLAMA_BUILD_EXAMPLES LLAMA_BUILD_TOOLS LLAMA_BUILD_SERVER LLAMA_CURL MTMD_VIDEO)
    set(${option} OFF CACHE BOOL "" FORCE)
  endforeach()
  # mtmd, llama.cpp's audio input, for the speech model (core/engine/speech/SpeechModel.h).
  set(LLAMA_BUILD_MTMD ON CACHE BOOL "" FORCE)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    foreach(option GGML_AVX GGML_AVX2 GGML_FMA GGML_F16C GGML_BMI2)
      set(${option} ON CACHE BOOL "" FORCE)
    endforeach()
  endif()
  add_subdirectory("${PROJECTKEY_LLAMA}" llama EXCLUDE_FROM_ALL)
  target_sources(engine PRIVATE "${CORE}/speech/Microphone.cpp")
  target_compile_definitions(engine PUBLIC PROJECTKEY_ADVANCED_MODEL)
  target_link_libraries(engine PUBLIC llama PRIVATE vendor::miniaudio ${CMAKE_DL_LIBS})
  # The speech model runs in a program of its own, as on macOS (core/engine/speech/SpeechHelper.cpp): its
  # gigabyte is never in Fcitx5's memory, and goes back to the system when dictation is turned off.
  add_executable(projectkey-speech "${CORE}/speech/SpeechHelper.cpp" "${CORE}/speech/SpeechModel.cpp" "${CORE}/speech/BlackBear.cpp")
  target_include_directories(projectkey-speech PRIVATE "${CORE}")
  target_link_libraries(projectkey-speech PRIVATE llama mtmd)
endif()

foreach(test ComposerTest ControllerTest GermanKeyboardTest JapaneseEval RefineReplay)
  add_executable(${test} "${CORE}/Tests/${test}.cpp")
  target_link_libraries(${test} engine)
endforeach()
add_executable(OcrTest "${CORE}/Tests/OcrTest.cpp" "${CORE}/ocr/OcrPostProcess.cpp" "${CORE}/ocr/QrDecoder.cpp" ${QUIRC_SOURCES})
target_include_directories(OcrTest PRIVATE "${CORE}")
add_executable(PoolStressTest "${CORE}/Tests/PoolStressTest.cpp")
target_include_directories(PoolStressTest PRIVATE "${CORE}")
target_link_libraries(PoolStressTest engine Threads::Threads)

set(DATA_DIR "${CMAKE_INSTALL_FULL_DATADIR}/fcitx5/projectkey")
add_executable(CommitBatchTest Sources/CommitBatchTest.cpp)
add_executable(DictationShortcutTest Sources/DictationShortcutTest.cpp)
target_link_libraries(DictationShortcutTest PRIVATE Fcitx5::Utils)
add_executable(RowsTest Settings/RowsTest.cpp)
target_include_directories(RowsTest PRIVATE "${CORE}")
target_compile_definitions(RowsTest PRIVATE PROJECTKEY_DATA_DIR="${DATA_DIR}" PROJECTKEY_VERSION="${PROJECT_VERSION}")

# On Wayland: the input method popups the candidate window goes into (wlroots' protocol, as Fcitx5
# uses) or, under KWin's input method (v1), its input panel surfaces, the blur behind them where the compositor offers it (wayland-protocols' staging, newer than
# the distributions') with the alpha that fades it along, and the fractional scale (125%, 150%) they
# are drawn at.
set(WAYLAND_PROTOCOLS input-method-unstable-v2 input-method-unstable-v1 ext-background-effect-v1 alpha-modifier-v1 fractional-scale-v1 viewporter)
set(WAYLAND_PROTOCOL_SOURCES)
foreach(protocol ${WAYLAND_PROTOCOLS})
  set(xml "${CMAKE_CURRENT_SOURCE_DIR}/protocols/${protocol}.xml")
  add_custom_command(
    OUTPUT ${protocol}-client-protocol.h ${protocol}-protocol.c
    COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" ${protocol}-client-protocol.h
    COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" ${protocol}-protocol.c
    DEPENDS "${xml}")
  list(APPEND WAYLAND_PROTOCOL_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
endforeach()
add_library(projectkey MODULE Sources/ProjectKey.cpp Sources/Panel.cpp Sources/X11Screen.cpp Sources/GnomeScreen.cpp Sources/WaylandScreen.cpp
  ${WAYLAND_PROTOCOL_SOURCES})
target_include_directories(projectkey PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
# A setting Config lacks stops the build: ConfigSettings::stored has a case for each.
set_source_files_properties(Sources/ProjectKey.cpp PROPERTIES COMPILE_OPTIONS -Werror=switch)
target_link_libraries(projectkey PRIVATE engine Fcitx5::Core Fcitx5::Utils Fcitx5::Module::DBus Fcitx5::Module::Wayland Fcitx5::Module::Notifications
  PkgConfig::PANEL)
if(Fcitx5Core_VERSION VERSION_GREATER_EQUAL 5.1.11)
  target_compile_definitions(projectkey PRIVATE PROJECTKEY_CUSTOM_INFO)
endif()
target_compile_definitions(projectkey PRIVATE PROJECTKEY_DATA_DIR="${DATA_DIR}" PROJECTKEY_VERSION="${PROJECT_VERSION}" FCITX_GETTEXT_DOMAIN="fcitx5-projectkey"
  PROJECTKEY_SETTINGS="${CMAKE_INSTALL_FULL_BINDIR}/projectkey-settings"
  PROJECTKEY_OCR_HELPER="${CMAKE_INSTALL_FULL_BINDIR}/projectkey-ocr")
set_target_properties(projectkey PROPERTIES PREFIX "")

# On-demand Shottr-style screen OCR helper (X11/Portal capture, overlay, optional model / native tesseract + quirc QR).
add_executable(projectkey-ocr Sources/OcrHelper.cpp "${CORE}/common/Settings.cpp" "${CORE}/ocr/OcrPostProcess.cpp" "${CORE}/ocr/QrDecoder.cpp" ${QUIRC_SOURCES})
target_include_directories(projectkey-ocr PRIVATE "${CORE}")
target_link_libraries(projectkey-ocr PRIVATE Qt${PROJECTKEY_QT}::Widgets PkgConfig::PANEL)
install(TARGETS projectkey-ocr DESTINATION "${CMAKE_INSTALL_BINDIR}")

# The settings window, opened from the Fcitx5 menu or the app launcher through the
# projectkey-settings script: Qt on KDE, GTK (libadwaita) on GNOME when it is built.
file(GLOB SETTINGS_QT CONFIGURE_DEPENDS Settings/Qt*.cpp)
add_executable(projectkey-settings-qt ${SETTINGS_QT} "${CORE}/common/SymbolKeyboard.cpp")
# Fcitx5's key names, for the key the 語音輸入鍵 row records.
target_link_libraries(projectkey-settings-qt PRIVATE learning Qt${PROJECTKEY_QT}::Widgets Qt${PROJECTKEY_QT}::DBus Qt${PROJECTKEY_QT}::Network Fcitx5::Utils)
target_include_directories(projectkey-settings-qt PRIVATE "${CORE}")  # Models.h
target_compile_definitions(projectkey-settings-qt PRIVATE PROJECTKEY_VERSION="${PROJECT_VERSION}" PROJECTKEY_DATA_DIR="${DATA_DIR}")
# libadwaita 1.5 for its dialogs; older ones (Ubuntu 22.04's 1.1) get the Qt window.
pkg_check_modules(ADWAITA IMPORTED_TARGET libadwaita-1>=1.5 libsoup-3.0 json-glib-1.0)
if(ADWAITA_FOUND)
  file(GLOB SETTINGS_GTK CONFIGURE_DEPENDS Settings/Gtk*.cpp)
  add_executable(projectkey-settings-gtk ${SETTINGS_GTK} "${CORE}/common/SymbolKeyboard.cpp")
  target_link_libraries(projectkey-settings-gtk PRIVATE learning PkgConfig::ADWAITA)
  target_include_directories(projectkey-settings-gtk PRIVATE "${CORE}")  # Models.h
  target_compile_definitions(projectkey-settings-gtk PRIVATE PROJECTKEY_VERSION="${PROJECT_VERSION}" PROJECTKEY_DATA_DIR="${DATA_DIR}")
  install(TARGETS projectkey-settings-gtk DESTINATION "${CMAKE_INSTALL_BINDIR}")
else()
  message(STATUS "libadwaita 1.5, libsoup 3 or json-glib missing: building only the Qt settings window")
endif()
# The 進階模型 row, only where the addon can use what it downloads.
# And the 麥克風 row, which lists the microphones as the addon's recording finds them.
if(PROJECTKEY_LLAMA)
  set(SETTINGS_WINDOWS projectkey-settings-qt)
  if(ADWAITA_FOUND)
    list(APPEND SETTINGS_WINDOWS projectkey-settings-gtk)
  endif()
  foreach(window ${SETTINGS_WINDOWS})
    target_compile_definitions(${window} PRIVATE PROJECTKEY_ADVANCED_MODEL)
    target_sources(${window} PRIVATE "${CORE}/speech/Microphone.cpp")
    target_link_libraries(${window} PRIVATE vendor::miniaudio ${CMAKE_DL_LIBS})
  endforeach()
endif()

install(TARGETS projectkey DESTINATION "${FCITX_INSTALL_LIBDIR}/fcitx5")
if(PROJECTKEY_LLAMA)  # beside the addon, which starts it by this path
  target_compile_definitions(projectkey PRIVATE PROJECTKEY_SPEECH_HELPER="${FCITX_INSTALL_ADDONDIR}/projectkey-speech")
  install(TARGETS projectkey-speech DESTINATION "${FCITX_INSTALL_LIBDIR}/fcitx5")
endif()
install(TARGETS projectkey-settings-qt DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(PROGRAMS projectkey-settings DESTINATION "${CMAKE_INSTALL_BINDIR}")
# By full path: a session's PATH may not have the install prefix's bin (Homebrew's).
configure_file(projectkey-settings.desktop.in projectkey-settings.desktop @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/projectkey-settings.desktop" DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
# The icon (tools/icon/make-icons.ps1), for the input method and the settings launcher. Desktops read
# icons through hicolor's cache, so refresh it as a package's trigger would.
install(FILES fcitx-projectkey.svg fcitx-projectkey-symbolic.svg DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
# The GNOME Shell extension that shows Project Key's windows on GNOME (Sources/GnomeScreen.cpp),
# where Mutter lets no input method place them; it is turned on in GNOME's Extensions app.
# GNOME 45 made extensions ES modules, which GNOME 42 to 44 (Ubuntu 22.04) cannot load: for those it
# is rewritten in their form here. GNOME and GLib come together, GNOME 45 with GLib 2.78.
# shortcut: told apart by the GLib built against, wrong for a GLib other than the desktop's (Homebrew's).
set(EXTENSION project-key@koukeneko.github.io)
if(PANEL_gio-2.0_VERSION AND PANEL_gio-2.0_VERSION VERSION_LESS 2.78)
  file(READ gnome-shell/${EXTENSION}/extension.js js)
  string(REGEX REPLACE "import ([A-Za-z]+) from 'gi://[A-Za-z]+';" "const \\1 = imports.gi.\\1;" js "${js}")
  string(REPLACE "import * as Main from 'resource:///org/gnome/shell/ui/main.js';" "const Main = imports.ui.main;" js "${js}")
  string(REPLACE "import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';\n" "" js "${js}")
  string(REPLACE "export default class ProjectKeyExtension extends Extension {" "class ProjectKeyExtension {" js "${js}")
  if(js MATCHES "import |export ")
    message(FATAL_ERROR "gnome-shell/${EXTENSION}/extension.js: an import or export the GNOME 42 form does not rewrite")
  endif()
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${EXTENSION}/extension.js" "${js}\nfunction init() {\n    return new ProjectKeyExtension();\n}\n")
  file(READ gnome-shell/${EXTENSION}/metadata.json metadata)
  string(REGEX REPLACE "\"shell-version\": \\[[^\n]*\\]" "\"shell-version\": [\"42\", \"43\", \"44\"]" metadata "${metadata}")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${EXTENSION}/metadata.json" "${metadata}")
  install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${EXTENSION}" DESTINATION "${CMAKE_INSTALL_DATADIR}/gnome-shell/extensions")
else()
  install(DIRECTORY gnome-shell/${EXTENSION} DESTINATION "${CMAKE_INSTALL_DATADIR}/gnome-shell/extensions")
endif()
# The Fcitx5 theme in the candidate window's look, for Fcitx5's own panel (Wayland, other input methods).
install(DIRECTORY theme/ DESTINATION "${FCITX_INSTALL_PKGDATADIR}/themes/projectkey")
install(CODE "execute_process(COMMAND gtk-update-icon-cache -q -t -f \"\$ENV{DESTDIR}${CMAKE_INSTALL_FULL_DATADIR}/icons/hicolor\" ERROR_QUIET)")
# Fcitx5 finds an addon's library in its own addon directory; installed under another prefix
# (Homebrew's), the conf names it by full path.
if(FCITX_INSTALL_USE_FCITX_SYS_PATHS)
  set(LIBRARY projectkey)
else()
  set(LIBRARY "${FCITX_INSTALL_ADDONDIR}/projectkey")
endif()
configure_file(projectkey-addon.conf.in projectkey-addon.conf @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/projectkey-addon.conf" RENAME projectkey.conf DESTINATION "${FCITX_INSTALL_PKGDATADIR}/addon")
install(FILES projectkey.conf DESTINATION "${FCITX_INSTALL_PKGDATADIR}/inputmethod")
install(FILES "${MCBOPOMOFO}/Source/Data/data.txt" DESTINATION "${DATA_DIR}")
install(FILES "${MCBOPOMOFO}/LICENSE.txt" RENAME McBopomofo-LICENSE.txt DESTINATION "${DATA_DIR}")
# The notices of what is linked in, as their licenses ask.
install(FILES ../../THIRD_PARTY_NOTICES.md DESTINATION "${DATA_DIR}")
# The emoji, and the license of their annotations (tools/emoji/build-emoji.py).
install(FILES ../../core/data/emoji.txt ../../core/data/EMOJI-NOTICE.txt DESTINATION "${DATA_DIR}")
# The English words typed among Zhuyin, and their license (tools/english-words/build-english-words.py).
install(FILES ../../core/data/english-words.txt ../../core/data/SCOWL-LICENSE.txt DESTINATION "${DATA_DIR}")
# OpenCC's table for 簡體中文, and its license.
install(DIRECTORY DESTINATION "${DATA_DIR}/contributors")
install(DIRECTORY ../../core/data/contributors DESTINATION "${DATA_DIR}" OPTIONAL)
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../core/data/contributors")
  message("no core/data/contributors: building without the contributor list (run tools/fetch-contributors.py)")
endif()
install(DIRECTORY ../../core/data/mixed-words DESTINATION "${DATA_DIR}")
install(FILES ../../core/data/TSCharacters.txt ../../core/data/OPENCC-LICENSE.txt ../../core/data/changelog.json ../../core/data/licenses.json DESTINATION "${DATA_DIR}")
# From tools/bigram-trainer when it was run: the dictionary with the words McBopomofo
# lacks (it replaces McBopomofo's) and the context ranking models.
# REQUIRE_MODELS stops the build without them, as releases need them; models-version.txt is
# what the settings windows show.
set(TRAINED "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/bigram-trainer/.cache")
option(REQUIRE_MODELS "Fail without the trained models (tools/bigram-trainer/fetch-models.sh)" OFF)
foreach(file data.txt bigram.bin chars.bin models-version.txt)
  if(REQUIRE_MODELS AND NOT EXISTS "${TRAINED}/${file}")
    message(FATAL_ERROR "no ${TRAINED}/${file}: run tools/bigram-trainer/fetch-models.sh")
  endif()
  if(EXISTS "${TRAINED}/${file}")
    install(FILES "${TRAINED}/${file}" DESTINATION "${DATA_DIR}")
  endif()
endforeach()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(LEXICON_SOURCE "${MCBOPOMOFO}/Source/Data/data.txt")
if(EXISTS "${TRAINED}/data.txt")
  set(LEXICON_SOURCE "${TRAINED}/data.txt")
endif()
set(LEXICON_COMPILER "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/compile-lexicon.py")
set(FLAT_LEXICON "${CMAKE_CURRENT_BINARY_DIR}/data.txt.pklx")
add_custom_command(OUTPUT "${FLAT_LEXICON}"
  COMMAND Python3::Interpreter "${LEXICON_COMPILER}" "${LEXICON_SOURCE}" "${FLAT_LEXICON}"
  DEPENDS "${LEXICON_COMPILER}" "${LEXICON_SOURCE}" VERBATIM)
add_custom_target(flat-lexicon ALL DEPENDS "${FLAT_LEXICON}")
add_executable(FlatLexiconTest "${CORE}/Tests/FlatLexiconTest.cpp")
target_link_libraries(FlatLexiconTest engine)
add_dependencies(FlatLexiconTest flat-lexicon)
install(FILES "${FLAT_LEXICON}" DESTINATION "${DATA_DIR}")
if(EXISTS "${TRAINED}/japanese.txt")  # optional: 日's lexicon and its notices (tools/bigram-trainer/japanese.py)
  install(FILES ../../core/data/japanese-context.bin ../../core/data/japanese-sentence.bin ../../core/data/JAPANESE-SENTENCE-NOTICE.txt ../../core/data/japanese-postal.txt ../../core/data/jmnedict.tsv ../../core/data/JMNEDICT-NOTICE.txt "${TRAINED}/japanese.txt" "${TRAINED}/japanese-bigram.bin" "${TRAINED}/japanese-readings.tsv" "${TRAINED}/JAPANESE-NOTICE.txt" DESTINATION "${DATA_DIR}")
endif()
if(EXISTS "${TRAINED}/sentence.bin")  # optional: tools/lm-trainer
  install(FILES "${TRAINED}/sentence.bin" DESTINATION "${DATA_DIR}")
endif()
if(EXISTS "${TRAINED}/bidir.bin")  # optional: PKBM0001 bidirectional MLM
  install(FILES "${TRAINED}/bidir.bin" DESTINATION "${DATA_DIR}")
endif()
# Their licenses and sources go with them.
if(EXISTS "${TRAINED}/data.txt" OR EXISTS "${TRAINED}/bigram.bin")
  install(FILES ../../tools/bigram-trainer/MODELS-NOTICE.txt ../../tools/bigram-trainer/LICENSE-LGPL-2.1.txt DESTINATION "${DATA_DIR}")
endif()
