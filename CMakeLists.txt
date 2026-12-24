# giantsrecomp - ReXGlue Recompiled Project
#
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
project(giantsrecomp LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build the SDK from the pinned submodule when present; otherwise generated/rexglue.cmake falls back
# to an installed SDK found through find_package. Pass -DREXSDK_DIR=<path> to use another checkout.
if(NOT REXSDK_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue-sdk/CMakeLists.txt")
    set(REXSDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/rexglue-sdk" CACHE PATH
        "Path to the rexglue-sdk source tree" FORCE)
endif()

# Vulkan next to D3D12 (the SDK leaves it off on Windows): gpu_backend = "vulkan" picks it; D3D12
# stays the default (as in SwapForceRecomp, where both ran about equally fast).
set(REXGLUE_USE_VULKAN ON CACHE BOOL "Enable Vulkan graphics backend")
# The SDK's native Vulkan renderer (rexgpu-native.dll, from rexglue-sdk PR #4) next to the Xenos one, picked with
# gpu_backend = "native" (F4 > Frame rate > Graphics interface). A normal variable, not the cache: the SDK's
# option() keeps it (CMP0077), so an older build folder's cached OFF doesn't win.
set(REXGLUE_BUILD_NATIVE_GPU ON)

# Builds keep no path of the machine they were made on: the source folder is mapped away in
# __FILE__ (the logs' source locations) and the debug info, for every target here and in the SDK and
# the library. The setups on GitHub Releases are passed on (checked: no user folder left in the exe
# and its DLLs).
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=>")

# Profile-guided optimization, off unless asked for (thirdparty/skylanders-portal/cmake/pgo.cmake:
# SKYLANDERS_PGO=generate for training runs, SKYLANDERS_PGO_PROFILE=<profile> for the optimized
# build); before the SDK, so its targets get it too.
include(thirdparty/skylanders-portal/cmake/pgo.cmake)

include(generated/rexglue.cmake)

# Portal of Power support (thirdparty/skylanders-portal, shared with other Skylanders recomps).
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/skylanders-portal/CMakeLists.txt")
    message(FATAL_ERROR "thirdparty/skylanders-portal is missing. Run: git submodule update --init --recursive")
endif()
add_subdirectory(thirdparty/skylanders-portal)
# Its menus with this game's own look: src/menu has two of its files and their header changed.
get_target_property(_portal_sources skylanders_portal_rex SOURCES)
list(REMOVE_ITEM _portal_sources src/portal_rex/menu_draw.cpp src/portal_rex/settings_menu.cpp
    src/portal_rex/portal_menu.cpp)
set_property(TARGET skylanders_portal_rex PROPERTY SOURCES ${_portal_sources})
target_sources(skylanders_portal_rex PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/menu_draw.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/settings_menu.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/look.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/menu/pad_picture.cpp")
target_include_directories(skylanders_portal_rex BEFORE PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/menu")
# Its Portal of Power menu with the favourites as the first tab, the one it opens on: some lines changed in a copy, as the
# file is long and nothing else in it differs. Without favourites there is no such tab and Recent comes first, as before.
set(_portal_menu "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/skylanders-portal/src/portal_rex/portal_menu.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_portal_menu}")
file(READ "${_portal_menu}" _portal_menu_text)
function(portal_menu_change from to)
    string(FIND "${_portal_menu_text}" "${from}" _at)
    if(_at EQUAL -1)
        message(FATAL_ERROR "portal_menu.cpp of skylanders-portal no longer has: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" _text "${_portal_menu_text}")
    set(_portal_menu_text "${_text}" PARENT_SCOPE)
endfunction()
portal_menu_change("tabs_.insert(tabs_.begin() + 1, std::move(sorted));" "tabs_.insert(tabs_.begin(), std::move(sorted));")
# A favourite is one version, not the whole character: Series 2 Chop Chop in Giants without the Series 1 of Spyro's
# Adventure. The file keeps the plain name for the version of the first game, as Core of Light writes it, and name, tab
# character, game for the others. In the Favourites tab each has a copy of its character that knows its game.
portal_menu_change("  const std::string& FavouriteKey() const { return favourite.empty() ? name : favourite; }"
[==[  std::string from_game;  // of a copy for the Favourites tab: the game whose version it is
  std::string FavouriteKey(std::string_view game) const {
    if (!from_game.empty()) game = from_game;
    const std::string& key = favourite.empty() ? name : favourite;
    return game.empty() || versions.empty() || versions.front().sky->game == game ? key : key + "\t" + std::string(game);
  }]==])
portal_menu_change("    for (const Character& character : characters_) character_names.push_back(character.FavouriteKey());"
[==[    const size_t originals = characters_.size();
    for (size_t i = 0; i < originals; ++i) {
      std::vector<std::string> from;
      if (!characters_[i].item) {
        for (const Version& v : characters_[i].versions) {
          if (std::find(from.begin(), from.end(), v.sky->game) == from.end()) from.emplace_back(v.sky->game);
        }
      }
      for (std::string& game : from) {
        if (!portal::HasFavourite(favourites_, characters_[i].FavouriteKey(game))) continue;
        Character copy = characters_[i];
        copy.from_game = std::move(game);
        characters_.push_back(std::move(copy));
      }
    }
    for (const Character& character : characters_) {
      character_names.push_back(character.from_game.empty() ? std::string() : character.FavouriteKey({}));
    }]==])
portal_menu_change("characters_[i].item || !characters_[i].HasVersionFrom(game)"
    "characters_[i].item || !characters_[i].from_game.empty() || !characters_[i].HasVersionFrom(game)")
portal_menu_change("if (!character.sidekick || character.versions.empty()) continue;"
    "if (!character.sidekick || character.versions.empty() || !character.from_game.empty()) continue;")
portal_menu_change("if (!c.swapper) continue;" "if (!c.swapper || !c.from_game.empty()) continue;")
portal_menu_change("const std::string& game = CurrentTab().game;"
    "const std::string& game = character.from_game.empty() ? CurrentTab().game : character.from_game;")
portal_menu_change("character->FavouriteKey()" "character->FavouriteKey(CurrentTab().game)")
portal_menu_change("character.FavouriteKey()" "character.FavouriteKey(CurrentTab().game)")
# Then the menu stays on that version's card. It went to the first version's, in the tab of another game.
portal_menu_change("const SkylanderInfo* sky = character->versions.empty() ? nullptr : character->versions.front().sky;"
    "const SkylanderInfo* sky = character->versions.empty() ? nullptr : ShownVersion(*character).sky;")
# A co-op guest's own tab stays right after Recent.
portal_menu_change("tabs_.begin() + std::min<size_t>(1, tabs_.size())"
    "std::find_if(tabs_.begin(), tabs_.end(), [](const Tab& t) { return !t.favourites && !t.recent; })")
portal_menu_change("if (!library_.recent().empty()) selected_ = extras_.size();"
    "if (library_.tabs().front().favourites) return; if (!library_.recent().empty()) selected_ = extras_.size();")
file(WRITE "${CMAKE_BINARY_DIR}/portal_menu/portal_menu.cpp.new" "${_portal_menu_text}")
file(COPY_FILE "${CMAKE_BINARY_DIR}/portal_menu/portal_menu.cpp.new" "${CMAKE_BINARY_DIR}/portal_menu/portal_menu.cpp"
    ONLY_IF_DIFFERENT)
target_sources(skylanders_portal_rex PRIVATE "${CMAKE_BINARY_DIR}/portal_menu/portal_menu.cpp")

# Recompiled code is generated from the user's own default.xex and is not in the repository.
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/default/sources.cmake")
    message(WARNING
        "No recompiled code yet (generated/default/sources.cmake is missing).\n"
        "  1. Put your extracted game disc in rom/ (rom/default.xex must exist).\n"
        "  2. Run:  cmake --build --preset <preset> --target giantsrecomp_codegen\n"
        "  3. Re-run:  cmake --preset <preset>\n"
        "  4. Build:  cmake --build --preset <preset>\n"
        "See README.md.")
endif()

# Sources
set(GIANTSRECOMP_SOURCES
    src/main.cpp
    src/game/controller_picture.cpp
    src/game/game_fonts.cpp
    src/game/game_text.cpp
    src/game/kernel_stubs.cpp
    src/game/portal_prompt_watch.cpp
    src/game/toy_hats.cpp
    src/game/toy_portraits.cpp
    src/game/toy_upgrades.cpp
    src/hdr_calibration.cpp
    src/saves.cpp
    src/render_numbers.cpp
    src/localization.cpp
    src/settings_pages.cpp
    src/hooks/attribute_cheats_hook.cpp
    src/hooks/figure_intro_hook.cpp
    src/hooks/game_clock_hook.cpp
    src/hooks/health_hook.cpp
    src/hooks/intro_skip_hook.cpp
    src/hooks/level_finish_hook.cpp
    src/hooks/nightmare_hook.cpp
    src/hooks/post_effects_hook.cpp
    src/hooks/native_draw_probe.cpp
    src/hooks/native_frame_capture.cpp
    src/hooks/native_renderer.cpp
    src/hooks/native_shadows.cpp
    src/hooks/native_upscaler.cpp
    src/hooks/native_ngx.cpp
    src/hooks/shader_translator.cpp
    src/hooks/rt_camera_hook.cpp
    src/hooks/language_region_hook.cpp
    src/hooks/multiplier_cheats_hook.cpp
    src/hooks/scene_size_hook.cpp
    src/hooks/semaphore_hook.cpp
    src/hooks/ground_hook.cpp
    src/hooks/soul_gem_hook.cpp
    src/hooks/spin_hook.cpp
    src/hooks/ultrawide_hook.cpp
    src/hooks/save_state.cpp
    src/hooks/where_hook.cpp
    src/hooks/world_query_hook.cpp
)

if(WIN32)
    enable_language(RC)
    add_executable(giantsrecompiled WIN32 ${GIANTSRECOMP_SOURCES} src/giants_rt.rc)
else()
    add_executable(giantsrecompiled ${GIANTSRECOMP_SOURCES})
endif()

rexglue_setup_target(giantsrecompiled GPU_PLUGINS xenos native)

# The developer kit (a separate private repository, tsapZ/SkylandersDevKit): level loading and
# level sweeps for test runs. Built only into a developer build folder (a local
# CMakeUserPresets.json preset), never into a release. Off unless SKYLANDERS_DEVKIT_DIR points at
# a checkout of it.
set(SKYLANDERS_DEVKIT_DIR "" CACHE PATH "A checkout of SkylandersDevKit to build in (empty: none)")
if(SKYLANDERS_DEVKIT_DIR)
    include("${SKYLANDERS_DEVKIT_DIR}/games/giants/devkit.cmake")
    skylanders_devkit_add(giantsrecompiled)
endif()

if(REXSDK_DIR)
    # An installed SDK ships imgui's headers next to its own; an in-tree build must point at them.
    target_include_directories(giantsrecompiled PRIVATE "${REXSDK_DIR}/thirdparty/imgui")
endif()

# Seed a fresh build dir with the settings-file template. Never overwrites an existing one: the
# in-game F4 Settings overlay saves the user's own changes to this exact file.
if(NOT EXISTS "${CMAKE_BINARY_DIR}/giantsrecomp.toml")
    file(COPY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/giantsrecomp.toml.example" "${CMAKE_BINARY_DIR}/giantsrecomp.toml")
endif()

target_link_libraries(giantsrecompiled PRIVATE skylanders_portal_rex skylanders_alchemy)
if(WIN32)
    # src/hooks/native_renderer.cpp; cabinet: src/hooks/save_state.cpp
    target_link_libraries(giantsrecompiled PRIVATE d3d12 dxgi d3dcompiler cabinet)
endif()
# The exe's icon is this project's own logo (.github/images/logo.svg), not the disc's: see src/giants_rt.rc above.

# --- Pinned game executable -------------------------------------------------
# The disc check (skylanders-portal src/xex, cmake/game_xex.cmake): the supported discs' SHA-256
# from docs/game/default.xex.sha256 in the game and in giantsrecomp_xexcheck, the installer's check,
# with their tests.
skylanders_game_xex(TARGET giantsrecompiled PREFIX giantsrecomp TITLE "Skylanders: Giants"
                    HASH_FILE "${CMAKE_CURRENT_SOURCE_DIR}/docs/game/default.xex.sha256")

# AMD's FSR libraries for the new renderer (src/hooks/native_upscaler.cpp), if they are in thirdparty/fidelityfx/bin
# (signedbin of the FidelityFX SDK 2.4; not in git).
if(WIN32)
    file(GLOB FIDELITYFX_LIBRARIES "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/fidelityfx/bin/*.dll")
    if(FIDELITYFX_LIBRARIES)
        add_custom_command(TARGET giantsrecompiled POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FIDELITYFX_LIBRARIES} "$<TARGET_FILE_DIR:giantsrecompiled>"
            VERBATIM)
    endif()
    # NVIDIA's the same way (src/hooks/native_ngx.cpp): include, lib and bin of the DLSS SDK 310.9, and NVAPI (not in git).
    file(GLOB NGX_LIBRARIES "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/ngx/bin/*.dll")
    if(NGX_LIBRARIES)
        target_link_libraries(giantsrecompiled PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/ngx/lib/nvsdk_ngx_d.lib")
        add_custom_command(TARGET giantsrecompiled POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NGX_LIBRARIES} "$<TARGET_FILE_DIR:giantsrecompiled>"
            VERBATIM)
    endif()
endif()
