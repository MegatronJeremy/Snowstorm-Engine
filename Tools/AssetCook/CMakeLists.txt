# Built with the engine, unlike ShaderCook, because it links the engine's CPU cook paths.
add_executable(AssetCook AssetCook.cpp)
set_target_properties(AssetCook PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(AssetCook PRIVATE Snowstorm-Core)

add_custom_command(TARGET AssetCook POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:AssetCook> $<TARGET_FILE_DIR:AssetCook>
    COMMAND_EXPAND_LISTS
)

# CTest ignores the exit code once a pass expression is set, so the expression includes "unresolved 0".
add_test(NAME assetcook_list_sponza
    COMMAND AssetCook --list --project "${SS_ENGINE_SOURCE_DIR}/Projects/Sandbox/Sandbox.ssproj")
set_tests_properties(assetcook_list_sponza PROPERTIES PASS_REGULAR_EXPRESSION
    "meshes 25\r?\nmaterials 25\r?\ntextures 69\r?\naudio 0\r?\nshaders 1\r?\nunresolved 0\r?\n")

# Cooks shaders, meshes and textures into the build tree with no device, then proves a second run cooks nothing.
# Not on this repository's CI, where stage_ships_cooked_assets does both over the same project.
if(DEFINED ENV{CI} AND CMAKE_SOURCE_DIR STREQUAL SS_ENGINE_SOURCE_DIR)
    return()
endif()
set(SS_COOK_SPONZA AssetCook --out "${CMAKE_CURRENT_BINARY_DIR}/cook-cache"
    --project "${SS_ENGINE_SOURCE_DIR}/Projects/Sandbox/Sandbox.ssproj")
add_test(NAME assetcook_sponza COMMAND ${SS_COOK_SPONZA})
add_test(NAME assetcook_sponza_warm COMMAND ${SS_COOK_SPONZA} --require-warm)
set_tests_properties(assetcook_sponza PROPERTIES FIXTURES_SETUP cooked_sponza TIMEOUT 3600)
set_tests_properties(assetcook_sponza_warm PROPERTIES FIXTURES_REQUIRED cooked_sponza)
# Block compression in a Debug build costs tens of minutes, and TextureCookTests covers the encoders. Both
# runs need it, or the warm one looks for other keys.
set_tests_properties(assetcook_sponza assetcook_sponza_warm PROPERTIES ENVIRONMENT "SS_COOK_TEXTURES_COMPRESS=0")
# The cache root ships in a package, so it holds no source index: reading one must fail.
add_test(NAME assetcook_sponza_no_source_index
    COMMAND ${CMAKE_COMMAND} -E cat "${CMAKE_CURRENT_BINARY_DIR}/cook-cache/source-index.json")
set_tests_properties(assetcook_sponza_no_source_index PROPERTIES WILL_FAIL TRUE FIXTURES_REQUIRED cooked_sponza)
