# Snowstorm-Tests CMake Configuration
cmake_minimum_required(VERSION 3.15)
project(Snowstorm-Tests VERSION 1.0 LANGUAGES CXX)

add_executable(Snowstorm-Tests)

set_target_properties(Snowstorm-Tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

file(GLOB_RECURSE TEST_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Source/*.hpp"
)

# The editor's undo/redo system (EditorHistorySingleton + the EditorCommand hierarchy) now lives in
# Snowstorm-Editor, not Core (#162). EditorCommandsTests exercises that pure logic directly, so compile
# just those two TUs into the test binary — the alternative (linking the whole Editor executable) would
# drag in ImGui/Vulkan and is wrong for a headless logic test.
set(EDITOR_UNDO_SOURCES
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source/Singletons/EditorCommands.cpp
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source/Singletons/EditorHistorySingleton.cpp
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source/Singletons/StandalonePlay.cpp
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source/Singletons/ShortcutTable.cpp
)
# Sandbox's Startup.world holds the Editor's Mandelbrot example component, so SandboxContentTests needs its
# registration.
set(EDITOR_COMPONENT_SOURCES
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source/Examples/MandelbrotSet/MandelbrotControllerComponent.cpp
)
target_sources(Snowstorm-Tests PRIVATE ${TEST_SOURCES} ${EDITOR_UNDO_SOURCES} ${EDITOR_COMPONENT_SOURCES})

target_include_directories(Snowstorm-Tests PRIVATE
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Core/Source
    ${SS_ENGINE_SOURCE_DIR}/Snowstorm-Editor/Source
)

# Absolute repo root, so a test that reads a committed data file (e.g. the benchmark camera route) does not
# depend on ctest's working directory.
target_compile_definitions(Snowstorm-Tests PRIVATE SS_REPO_ROOT="${SS_ENGINE_SOURCE_DIR}")

find_package(Catch2 CONFIG REQUIRED)

# Link Core for the code under test (e.g. UUID); Catch2WithMain provides main(). WHOLE_ARCHIVE so the
# component self-registration static initializers run (SceneSerializer round-trip needs the reflection).
target_link_libraries(Snowstorm-Tests PRIVATE
    $<LINK_LIBRARY:WHOLE_ARCHIVE,Snowstorm-Core>
    # A game, WHOLE_ARCHIVE for the reason the hosts link it that way: a game's component registration
    # lives in a TU nothing references, so a plain link drops it and the failure is silent. Linked here
    # so GameRegistrationTests can assert that it did not.
    $<LINK_LIBRARY:WHOLE_ARCHIVE,PongGame>
    Catch2::Catch2WithMain
)

# Copy dependent runtime DLLs next to the test exe (Core drags in TracyClient.dll; see
# Snowstorm-Editor/CMakeLists.txt for the rationale).
add_custom_command(TARGET Snowstorm-Tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:Snowstorm-Tests> $<TARGET_FILE_DIR:Snowstorm-Tests>
    COMMAND_EXPAND_LISTS
)

# Run the whole suite as one CTest entry (Catch2 returns non-zero on any failure). The suite takes under a
# minute, so the timeout turns a hung test into a failure instead of a CI job that runs into its own limit.
# CTest holds a test's output until the test ends, so only its own timeout prints what a hung run wrote. The
# durations list each finished test case, which bounds where a hang sits in that output.
add_test(NAME unit COMMAND Snowstorm-Tests --durations yes)
set_tests_properties(unit PROPERTIES TIMEOUT 600)
