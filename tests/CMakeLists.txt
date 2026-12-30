add_executable(deoxidene_tests main.cpp)
target_link_libraries(deoxidene_tests PRIVATE deoxidene::deoxidene)
add_test(NAME deoxidene_tests COMMAND deoxidene_tests)

# Keep replacement allocation functions out of the library and other tests.
add_executable(deoxidene_frame_budget frame_budget.cpp allocation_counter.cpp)
target_link_libraries(deoxidene_frame_budget PRIVATE deoxidene::deoxidene)
add_test(NAME frame_budget COMMAND deoxidene_frame_budget)
add_test(NAME frame_budget_probe COMMAND deoxidene_frame_budget --inject-allocation)
set_tests_properties(frame_budget_probe PROPERTIES PASS_REGULAR_EXPRESSION "Frame 1 exceeded budget: 1 allocation")

if(DEOXIDENE_BUILD_HOST)
    # Test edits stay in the build tree. Never overwrite the user's plugin.
    set(fixture "${CMAKE_CURRENT_BINARY_DIR}/reload_fixture.cpp")
    if(NOT EXISTS "${fixture}")
        file(WRITE "${fixture}" "// Populated by the hot reload integration test.\n")
    endif()
    add_executable(deoxidene_reload_test reload_test.cpp)
    deoxidene_watch_plugin(deoxidene_reload_test deoxidene_fixture "${fixture}")
    add_test(NAME hot_reload COMMAND deoxidene_reload_test)
    add_test(NAME host_smoke COMMAND deoxidene_host --frames 3)
    set_tests_properties(hot_reload host_smoke PROPERTIES TIMEOUT 90 RESOURCE_LOCK plugin_build)
endif()
