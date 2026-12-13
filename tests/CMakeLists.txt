# Unit tests compile only the sources they exercise and run with ctest.
enable_testing()
set(input_sources game_actions.cpp keymap.cpp keymap_file.cpp resolver.cpp input_events.cpp)
list(TRANSFORM input_sources PREPEND "${PROJECT_SOURCE_DIR}/src/target-client/input/")
add_executable(input_test input_test.cpp ${input_sources})
target_include_directories(input_test PRIVATE "${PROJECT_SOURCE_DIR}/src/target-client" "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(input_test PRIVATE glm::glm fmt::fmt glfw)
add_test(NAME input COMMAND input_test)
