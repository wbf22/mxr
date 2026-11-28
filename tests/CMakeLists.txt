add_executable(mxr_tests test_core.cpp)
target_link_libraries(mxr_tests PRIVATE mxr_core doctest::doctest)

add_test(NAME mxr_tests COMMAND mxr_tests)
