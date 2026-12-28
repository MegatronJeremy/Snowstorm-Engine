cmake_minimum_required(VERSION 3.16)
project(Snowstorm LANGUAGES CXX)

# Where THIS engine lives, which is not CMAKE_SOURCE_DIR whenever Snowstorm is consumed as a
# subdirectory by a game in its own repository: there CMAKE_SOURCE_DIR is the GAME's root, and every
# path built from it points at files that do not exist. Use this for anything inside the engine.
set(SS_ENGINE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL "Snowstorm engine source root")

# Global settings
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# MSVC compiles the TUs of a single target serially by default; /MP fans them across cores. Our
# targets glob dozens-to-hundreds of .cpp, so this is the single biggest clean-build speedup. Applied
# globally (all targets) and only for MSVC. Combined with the precompiled header wired on Snowstorm-Core.
if(MSVC)
    add_compile_options(/MP)
endif()

add_subdirectory(Snowstorm-Core)

# Games built on the engine. Not part of it: the engine has no knowledge of anything under Games/, and
# a host opts in by linking the game and calling its one registration function.
add_subdirectory(Games/Pong)
add_subdirectory(Snowstorm-Editor)
add_subdirectory(Snowstorm-Runtime)

# ---------------------------------------------------------------------------------------------------
# Staging: a directory a game runs out of with no engine tree present.
#
# Deliberately NOT part of the default build. Packaging is a step you ask for, the way Unreal stages on
# package rather than on compile: the payload is ~69 MB, and copying it on every incremental build would
# tax the common case to serve the rare one. It also leaves every existing path alone, so the smoke,
# perf and quality harnesses keep finding executables where they always have.
#
#     cmake --build build --config Debug --target stage
#     cd build/stage/Debug && ./Snowstorm-Pong.exe
#
# What makes the result self-contained is GetEngineRoot's rule 2: it walks up from the executable
# looking for Engine/Shaders, finds it in the stage dir, and never consults the source tree. That is why
# the layout mirrors the repo rather than flattening it, and it is what retires rule 3 (the baked
# configure-time path) for a shipped build.
#
# Engine/cache IS staged, so a package starts warm rather than cooking on its first launch. Shaders, meshes
# and textures of each staged project's StartScene are cooked by the stage itself (AssetCook), on top of
# whatever a previous run warmed. The stage dir stays writable either way, so anything still cold (IBL,
# assets only other scenes reach) is cooked in place on first run.
#
# CACHE INTERNAL, not a plain set(), because a game consuming this engine via add_subdirectory needs to
# see it: variables set here live in the engine's directory scope and do not reach the consumer's.
set(SS_STAGE_DIR "${CMAKE_BINARY_DIR}/stage/$<CONFIG>" CACHE INTERNAL "Snowstorm stage output directory")

# The ENGINE half of the payload: what every game needs regardless of which game it is.
# Inside the stage dir, not beside it: a stamp describes what is in that directory, so deleting the
# directory has to invalidate it too. With the stamps one level up, deleting build/stage/<config> left
# them claiming the content was still there and the next build produced a silently EMPTY package.
set(SS_STAGE_STAMP "${SS_STAGE_DIR}/.stamp-engine")

# CONFIGURE_DEPENDS so adding a shader re-runs the glob instead of silently staging a stale set. The
# stamp gives the copy a real output for CMake to track: a POST_BUILD copy would only fire when an
# executable RELINKS, so editing content and rebuilding would stage the old copy.
# Engine/cache is deliberately NOT in this glob: it changes on every run, so tracking it would make the
# stamp perpetually out of date. The copy still runs whenever the stamp rebuilds, and a cold entry costs
# nothing anyway since the stage cooks it in place.
file(GLOB_RECURSE SS_STAGE_INPUTS CONFIGURE_DEPENDS
    "${SS_ENGINE_SOURCE_DIR}/Engine/Shaders/*"
    "${SS_ENGINE_SOURCE_DIR}/Engine/Fonts/*"
    "${SS_ENGINE_SOURCE_DIR}/Engine/Icons/*"
    "${SS_ENGINE_SOURCE_DIR}/Engine/cooked/*"
)

add_custom_command(
    OUTPUT "${SS_STAGE_STAMP}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/Shaders" "${SS_STAGE_DIR}/Engine/Shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/Fonts" "${SS_STAGE_DIR}/Engine/Fonts"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/Icons" "${SS_STAGE_DIR}/Engine/Icons"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/cooked" "${SS_STAGE_DIR}/Engine/cooked"
    # dxc is needed only to COMPILE a shader, so a stage shipping a warm cache does not need it. Staged
    # anyway because the shader cache is keyed on source content, and a stage built here may still meet
    # a cold shader elsewhere.
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Tools/dxc" "${SS_STAGE_DIR}/Tools/dxc"
    # Only the artifact kinds a RUN consumes. Copying Engine/cache wholesale also staged the RGA gate's
    # offline shaders-cook, profiler captures and shader-stats dumps: development output with no business
    # in a package.
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/cache/shaders" "${SS_STAGE_DIR}/Engine/cache/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/cache/mesh" "${SS_STAGE_DIR}/Engine/cache/mesh"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/cache/texture" "${SS_STAGE_DIR}/Engine/cache/texture"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${SS_ENGINE_SOURCE_DIR}/Engine/cache/ibl" "${SS_STAGE_DIR}/Engine/cache/ibl"
    COMMAND ${CMAKE_COMMAND} -E touch "${SS_STAGE_STAMP}"
    DEPENDS ${SS_STAGE_INPUTS}
    COMMENT "Staging engine content"
    VERBATIM
)

# copy_directory fails on a missing source, and the store exists only after cook-shaders.py --store.
file(MAKE_DIRECTORY "${SS_ENGINE_SOURCE_DIR}/Engine/cooked/shaders")
foreach(SS_CACHE_KIND shaders mesh texture ibl)
    file(MAKE_DIRECTORY "${SS_ENGINE_SOURCE_DIR}/Engine/cache/${SS_CACHE_KIND}")
endforeach()

add_custom_target(stage-content DEPENDS "${SS_STAGE_STAMP}")
add_custom_target(stage)
add_dependencies(stage stage-content)

# Fails when a staged package would still cook something the cook plans. Not part of `stage`: it
# checks the cook, and CI runs it as a test.
add_custom_target(stage-verify)
add_dependencies(stage-verify stage)

# Cooks a staged project's shaders, meshes and textures into the stage's cache, with the stage as the engine
# root: the sources, headers and dxc that key the SPIR-V are then the ones the package ships. Cooks are
# chained because they write the same cache directory.
function(snowstorm_stage_cook SS_PROJECT_NAME SS_SSPROJ_NAME)
    set(SS_COOK $<TARGET_FILE:AssetCook>
        --engine-root "${SS_STAGE_DIR}"
        --permutations "${SS_ENGINE_SOURCE_DIR}/Scripts/shader-permutations.txt"
        --out "${SS_STAGE_DIR}/Engine/cache"
        --project "${SS_STAGE_DIR}/Projects/${SS_PROJECT_NAME}/${SS_SSPROJ_NAME}")

    add_custom_target(stage-cook-${SS_PROJECT_NAME}
        COMMAND ${SS_COOK}
        COMMENT "Cooking ${SS_PROJECT_NAME} into the stage"
        VERBATIM
    )
    add_dependencies(stage-cook-${SS_PROJECT_NAME} AssetCook stage-content stage-project-${SS_PROJECT_NAME})
    get_property(SS_PREVIOUS_COOK GLOBAL PROPERTY SS_STAGE_LAST_COOK)
    if(SS_PREVIOUS_COOK)
        add_dependencies(stage-cook-${SS_PROJECT_NAME} ${SS_PREVIOUS_COOK})
    endif()
    set_property(GLOBAL PROPERTY SS_STAGE_LAST_COOK stage-cook-${SS_PROJECT_NAME})
    add_dependencies(stage stage-cook-${SS_PROJECT_NAME})

    add_custom_target(stage-verify-${SS_PROJECT_NAME}
        COMMAND ${SS_COOK} --require-warm
        COMMENT "Verifying the staged cook of ${SS_PROJECT_NAME}"
        VERBATIM
    )
    add_dependencies(stage-verify-${SS_PROJECT_NAME} stage)
    add_dependencies(stage-verify stage-verify-${SS_PROJECT_NAME})
endfunction()

# What a GAME adds to the stage. Functions rather than a list the engine reads, because a consuming
# game's executable and project only exist AFTER add_subdirectory(Snowstorm-Engine) has run, so nothing
# the engine evaluates at that point could name them. Each contributes its own target that `stage`
# depends on, which also keeps it legal across directories: add_custom_command(TARGET) may not be used
# on a target defined in another directory, but add_dependencies may.
#
#     snowstorm_stage_executable(Snowstorm-Doom)
#     snowstorm_stage_project("${CMAKE_CURRENT_SOURCE_DIR}/Projects/Doom")

# The built artifacts. The executable's whole output DIRECTORY is copied, rather than the exe plus
# $<TARGET_RUNTIME_DLLS>, because that generator expression names only DLLs of directly linked imported
# targets: it misses assimp's transitive dependencies (minizip, pugixml, poly2tri, zlib), which vcpkg's
# applocal deployment is what actually puts next to the exe. Staging 7 of 18 DLLs produced a stage whose
# executables would not start.
function(snowstorm_stage_executable SS_TARGET)
    add_custom_target(stage-exe-${SS_TARGET}
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "$<TARGET_FILE_DIR:${SS_TARGET}>" "${SS_STAGE_DIR}"
        COMMENT "Staging ${SS_TARGET}"
        VERBATIM
    )
    add_dependencies(stage-exe-${SS_TARGET} ${SS_TARGET})
    add_dependencies(stage stage-exe-${SS_TARGET})
endfunction()

# A project directory (the one holding assets/ and the .ssproj). Staged under Projects/<name>/ so the
# relative paths a game passes on the command line resolve from the stage root exactly as they do from
# the repo root.
function(snowstorm_stage_project SS_PROJECT_DIR)
    get_filename_component(SS_PROJECT_NAME "${SS_PROJECT_DIR}" NAME)
    set(SS_PROJECT_STAMP "${SS_STAGE_DIR}/.stamp-project-${SS_PROJECT_NAME}")

    file(GLOB_RECURSE SS_PROJECT_INPUTS CONFIGURE_DEPENDS "${SS_PROJECT_DIR}/*")

    add_custom_command(
        OUTPUT "${SS_PROJECT_STAMP}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
                "${SS_PROJECT_DIR}" "${SS_STAGE_DIR}/Projects/${SS_PROJECT_NAME}"
        COMMAND ${CMAKE_COMMAND} -E touch "${SS_PROJECT_STAMP}"
        DEPENDS ${SS_PROJECT_INPUTS}
        COMMENT "Staging project ${SS_PROJECT_NAME}"
        VERBATIM
    )
    add_custom_target(stage-project-${SS_PROJECT_NAME} DEPENDS "${SS_PROJECT_STAMP}")
    add_dependencies(stage stage-project-${SS_PROJECT_NAME})

    file(GLOB SS_SSPROJ RELATIVE "${SS_PROJECT_DIR}" "${SS_PROJECT_DIR}/*.ssproj")
    list(LENGTH SS_SSPROJ SS_SSPROJ_COUNT)
    if(SS_SSPROJ_COUNT EQUAL 1)
        snowstorm_stage_cook(${SS_PROJECT_NAME} ${SS_SSPROJ})
    else()
        message(WARNING "${SS_PROJECT_DIR} has ${SS_SSPROJ_COUNT} .ssproj files: its stage cooks nothing")
    endif()
endfunction()

# This repository's own contributions: the editor, the generic player, the example game, and the sample
# project they all load.
#
# Only when the engine IS the build, never when a game is consuming it. A game packaging itself should
# not find the engine's editor, its Pong and its 54 MB sample project in the result; before this guard,
# staging Snowstorm-Doom produced exactly that.
if(CMAKE_SOURCE_DIR STREQUAL SS_ENGINE_SOURCE_DIR)
    snowstorm_stage_executable(Snowstorm-Editor)
    snowstorm_stage_executable(Snowstorm-Runtime)
    snowstorm_stage_executable(Snowstorm-Pong)
    snowstorm_stage_project("${SS_ENGINE_SOURCE_DIR}/Projects/Sandbox")
    snowstorm_stage_project("${SS_ENGINE_SOURCE_DIR}/Projects/Pong")
endif()

enable_testing()
add_subdirectory(Snowstorm-Tests)
add_subdirectory(Tools/AssetCook)

# The package check as a test, on CI only: it copies the whole stage and cooks its assets, which a local
# ctest run should not pay. It builds in this tree, so it runs after the build, never during it.
if(DEFINED ENV{CI} AND CMAKE_SOURCE_DIR STREQUAL SS_ENGINE_SOURCE_DIR)
    add_test(NAME stage_ships_cooked_assets
        COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --config $<CONFIG> --target stage-verify)
    # Uncompressed textures: block compression in Debug costs tens of minutes, and TextureCookTests covers it.
    set_tests_properties(stage_ships_cooked_assets PROPERTIES FIXTURES_SETUP staged TIMEOUT 3600
        ENVIRONMENT "SS_COOK_TEXTURES_COMPRESS=0")
    # The source index is keyed by this machine's paths, so a package holds none: reading one must fail.
    add_test(NAME stage_ships_no_source_index
        COMMAND ${CMAKE_COMMAND} -E cat "${SS_STAGE_DIR}/Engine/cache/source-index.json")
    set_tests_properties(stage_ships_no_source_index PROPERTIES WILL_FAIL TRUE FIXTURES_REQUIRED staged)
endif()

# 2. Set the default startup project for Visual Studio/Rider
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT "Snowstorm-Editor")

# 3. Set working directory for the executable targets
set_property(TARGET Snowstorm-Editor PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_property(TARGET Snowstorm-Runtime PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

set(VCPKG_LAYER_PATH "${CMAKE_SOURCE_DIR}/vcpkg/installed/${VCPKG_TARGET_TRIPLET}/bin")

# Set Vulkan validation layer path environment variable
set(VK_ENV "VK_ADD_LAYER_PATH=${VCPKG_LAYER_PATH}")

set_target_properties(Snowstorm-Editor PROPERTIES VS_DEBUGGER_ENVIRONMENT "${VK_ENV}")
set_target_properties(Snowstorm-Runtime PROPERTIES VS_DEBUGGER_ENVIRONMENT "${VK_ENV}")

# The VS_DEBUGGER_ENVIRONMENT above is Visual-Studio-only: Rider / a bare exe / the terminal don't get it,
# so validation silently fails to load there ("layers requested but not available"). Also bake the absolute
# layer path in as a Debug-only compile definition so EntryPoint can set VK_ADD_LAYER_PATH itself before
# Vulkan init — making validation work regardless of how the app is launched. Debug only (validation is a
# dev tool). Backslashes in the Windows path would break the C string literal, so normalize to forward
# slashes (the Vulkan loader accepts them).
string(REPLACE "\\" "/" VCPKG_LAYER_PATH_FWD "${VCPKG_LAYER_PATH}")
target_compile_definitions(Snowstorm-Core PUBLIC $<$<CONFIG:Debug>:SS_VULKAN_LAYER_PATH="${VCPKG_LAYER_PATH_FWD}">)

# 4. Browsable Shaders target: surfaces Engine/Shaders/*.hlsl(i) in the IDE so they can be viewed and
# edited alongside the C++, instead of only reachable by opening the files externally. IDE-only
# container (add_custom_target ... SOURCES) -- nothing is compiled or linked here; shaders are still
# compiled at runtime by DXC (hash-cached). Attached to no binary because they're shared engine assets.
file(GLOB SHADER_FILES
    "${SS_ENGINE_SOURCE_DIR}/Engine/Shaders/*.hlsl"
    "${SS_ENGINE_SOURCE_DIR}/Engine/Shaders/Include/*.hlsli"
)
add_custom_target(Shaders SOURCES ${SHADER_FILES})
# Mirror the on-disk layout in the IDE tree (Shaders/ + Shaders/Include/).
source_group(TREE "${SS_ENGINE_SOURCE_DIR}/Engine/Shaders" PREFIX "Shaders" FILES ${SHADER_FILES})

