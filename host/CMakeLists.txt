add_library(deoxidene_reload STATIC reload.cpp)
target_link_libraries(deoxidene_reload PUBLIC deoxidene::deoxidene PRIVATE ${CMAKE_DL_LIBS})
target_include_directories(deoxidene_reload PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(deoxidene_reload PRIVATE
    DEOX_CMAKE="${CMAKE_COMMAND}" DEOX_BUILD="${CMAKE_BINARY_DIR}" DEOX_CONFIG="$<CONFIG>")

# Build the module separately so a broken edit never prevents host startup.
function(deoxidene_watch_plugin executable plugin source)
    add_library(${plugin} MODULE EXCLUDE_FROM_ALL "${source}")
    target_include_directories(${plugin} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_link_libraries(${plugin} PRIVATE deoxidene::deoxidene)
    target_link_libraries(${executable} PRIVATE deoxidene_reload)
    target_compile_definitions(${executable} PRIVATE
        DEOX_SOURCE="${source}" DEOX_TARGET="${plugin}" DEOX_MODULE="$<TARGET_FILE:${plugin}>")
endfunction()

add_executable(deoxidene_host main.cpp)
deoxidene_watch_plugin(deoxidene_host deoxidene_counter "${PROJECT_SOURCE_DIR}/plugins/counter.cpp")
