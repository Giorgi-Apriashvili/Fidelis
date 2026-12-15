add_executable(test_core test_core.cpp)
target_link_libraries(test_core PRIVATE fidelis-core)
add_test(NAME test_core COMMAND test_core)

add_executable(test_color test_color.cpp)
target_link_libraries(test_color PRIVATE fidelis-color)
add_test(NAME test_color COMMAND test_color)

add_executable(test_io_avs test_io_avs.cpp)
target_link_libraries(test_io_avs PRIVATE fidelis-io)
add_test(NAME test_io_avs COMMAND test_io_avs)

add_executable(test_preflight test_preflight_and_containers.cpp)
target_link_libraries(test_preflight PRIVATE fidelis-io)
add_test(NAME test_preflight COMMAND test_preflight)
