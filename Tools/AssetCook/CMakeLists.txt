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

# Compiles with the bundled dxc into the build tree: no device needed.
add_test(NAME assetcook_shaders_sponza
    COMMAND AssetCook --out "${CMAKE_CURRENT_BINARY_DIR}/cook-cache" --project "${SS_ENGINE_SOURCE_DIR}/Projects/Sandbox/Sandbox.ssproj")
