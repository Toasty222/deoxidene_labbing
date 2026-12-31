add_library(deoxidene_reload STATIC reload.cpp)
add_library(deoxidene_runtime STATIC runtime.cpp)
target_link_libraries(deoxidene_runtime PUBLIC deoxidene_reload)
target_link_libraries(deoxidene_reload PUBLIC deoxidene::deoxidene PRIVATE ${CMAKE_DL_LIBS})
target_include_directories(deoxidene_reload PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(deoxidene_reload PRIVATE
    DEOX_CMAKE="${CMAKE_COMMAND}" DEOX_BUILD="${CMAKE_BINARY_DIR}" DEOX_CONFIG="$<CONFIG>")

# Build the module separately so a broken edit never prevents host startup.
function(deoxidene_watch_plugin executable plugin source)
    add_library(${plugin} MODULE EXCLUDE_FROM_ALL "${source}")
    target_include_directories(${plugin} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_link_libraries(${plugin} PRIVATE deoxidene::deoxidene)
    target_link_libraries(${executable} PRIVATE deoxidene_runtime)
    target_compile_definitions(${executable} PRIVATE
        DEOX_SOURCE="${source}" DEOX_TARGET="${plugin}" DEOX_MODULE="$<TARGET_FILE:${plugin}>")
endfunction()

add_executable(deoxidene_host main.cpp)
deoxidene_watch_plugin(deoxidene_host deoxidene_counter "${PROJECT_SOURCE_DIR}/plugins/counter.cpp")

if(DEOXIDENE_ENABLE_WEBGPU)
    find_package(SDL3 3.2 CONFIG REQUIRED GLOBAL)
    include("${PROJECT_SOURCE_DIR}/cmake/wgpu.cmake")
    include("${PROJECT_SOURCE_DIR}/cmake/imgui.cmake")
    add_library(deoxidene_graphics STATIC graphics.cpp gpu.cpp)
    target_include_directories(deoxidene_graphics PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(deoxidene_graphics PRIVATE
        DEOX_SHADER="${PROJECT_SOURCE_DIR}/shaders/triangle.wgsl"
        DEOX_COMPUTE_SHADER="${PROJECT_SOURCE_DIR}/shaders/compute.wgsl")
    target_link_libraries(deoxidene_graphics PUBLIC deoxidene::deoxidene wgpu_native PRIVATE SDL3::SDL3 deoxidene_imgui)
    target_link_libraries(deoxidene_runtime PUBLIC deoxidene_graphics)
    target_compile_definitions(deoxidene_runtime PUBLIC DEOX_HAS_WEBGPU)
    deoxidene_copy_graphics_dlls(deoxidene_host)
endif()

if(DEOXIDENE_ENABLE_QUICKJS)
    include(FetchContent)
    FetchContent_Declare(quickjs_ng SYSTEM
        URL https://codeload.github.com/quickjs-ng/quickjs/tar.gz/refs/tags/v0.19.0
        URL_HASH SHA256=99e20b45dc75293abad3a795957de1a5302e16bdbc707c93550aaf20c9891baf)
    FetchContent_MakeAvailable(quickjs_ng)
    # CMake 3.25 lacks FetchContent's EXCLUDE_FROM_ALL argument.
    set_property(DIRECTORY "${quickjs_ng_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)

    add_library(deoxidene_script STATIC script.cpp)
    target_link_libraries(deoxidene_script PUBLIC deoxidene::deoxidene PRIVATE qjs)
    target_include_directories(deoxidene_script PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(deoxidene_runtime PUBLIC deoxidene_script)
    target_compile_definitions(deoxidene_runtime PUBLIC DEOX_HAS_QUICKJS)
    target_compile_definitions(deoxidene_host PRIVATE DEOX_SCRIPT="${PROJECT_SOURCE_DIR}/scripts/js/counter.js")
endif()
