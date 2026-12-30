add_executable(cadence_tests test_core.cpp)
target_link_libraries(cadence_tests PRIVATE cadence_core)
target_include_directories(cadence_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME core COMMAND cadence_tests)

# Tests that touch the real OS (timer precision, displays, shared memory). Results depend on
# the machine; thresholds are loose and the measured numbers are printed.
add_executable(cadence_hwtests test_win.cpp)
target_link_libraries(cadence_hwtests PRIVATE cadence_win cadence_core)
target_include_directories(cadence_hwtests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME hw COMMAND cadence_hwtests)
