cmake_minimum_required(VERSION 3.25)
project(mgs2coop LANGUAGES C CXX)

# Dependencies come from ../deps at pinned commits; never download at configure time.
set(DEPS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../deps)
set(FETCHCONTENT_FULLY_DISCONNECTED ON CACHE BOOL "" FORCE)
set(FETCHCONTENT_SOURCE_DIR_ZYDIS ${DEPS_DIR}/zydis CACHE PATH "" FORCE)
set(SAFETYHOOK_FETCH_ZYDIS ON CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
add_subdirectory(${DEPS_DIR}/safetyhook safetyhook EXCLUDE_FROM_ALL)

add_library(mgs2coop_probe SHARED src/probe.cpp)
set_target_properties(mgs2coop_probe PROPERTIES PREFIX "" SUFFIX ".asi")
target_compile_features(mgs2coop_probe PRIVATE cxx_std_23)
target_link_libraries(mgs2coop_probe PRIVATE safetyhook Zydis)
# No mingw runtime DLLs next to the game: link libgcc/libstdc++/winpthread statically.
target_link_options(mgs2coop_probe PRIVATE -static -static-libgcc -static-libstdc++)

# Read-only RE bridge (coop-anything tools/bridge server, MIT).
add_library(mgs2coop_re SHARED src/re_bridge.cpp src/bot_io.cpp)
set_target_properties(mgs2coop_re PROPERTIES PREFIX "" SUFFIX ".asi")
target_compile_features(mgs2coop_re PRIVATE cxx_std_23)
target_include_directories(mgs2coop_re PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../coop-anything/tools/bridge/include)
target_link_libraries(mgs2coop_re PRIVATE safetyhook Zydis ws2_32 d3d11 dxgi psapi)
target_link_options(mgs2coop_re PRIVATE -static -static-libgcc -static-libstdc++)

# The co-op mod: step-4 logger plus the second-player (P2) experiment; control through a bridge server.
add_library(mgs2coop SHARED src/coop.cpp src/lookpics_data.cpp)
set_target_properties(mgs2coop PROPERTIES PREFIX "" SUFFIX ".asi")
target_compile_features(mgs2coop PRIVATE cxx_std_23)
target_include_directories(mgs2coop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../coop-anything/tools/bridge/include)
target_link_libraries(mgs2coop PRIVATE safetyhook ws2_32)
# Stable releases: cmake -DMGS2COOP_STABLE=ON (leaves out the test-only "/warp" chat command).
option(MGS2COOP_STABLE "Build a stable release (no test-only chat commands)" OFF)
if(MGS2COOP_STABLE)
  target_compile_definitions(mgs2coop PRIVATE MGS2COOP_STABLE)
endif()
# The cutscene editor's build (local tool): plays any scene from its file for the editor.
option(MGS2COOP_STUDIO "Build with the cutscene editor's side" OFF)
if(MGS2COOP_STUDIO)
  target_compile_definitions(mgs2coop PRIVATE MGS2COOP_STUDIO)
endif()
target_link_options(mgs2coop PRIVATE -static -static-libgcc -static-libstdc++)
