# Project code is compiled directly into executables; these tags select source sets, not libraries.
function(retrodrive_tag_sources)
  cmake_parse_arguments(ARG "" "" "TAGS;FILES" ${ARGN})
  foreach(path IN LISTS ARG_FILES)
    set(path "${PROJECT_SOURCE_DIR}/${path}")
    set_property(SOURCE "${path}" PROPERTY RETRODRIVE_TAGS "${ARG_TAGS}")
    set_property(GLOBAL APPEND PROPERTY RETRODRIVE_SOURCES "${path}")
  endforeach()
endfunction()

retrodrive_tag_sources(TAGS shared FILES
  src/core/thread_pool.cpp src/core/task_group.cpp
  src/gameplay/game_state.cpp src/gameplay/terrain.cpp src/gameplay/terrain_cover.cpp
  src/log/log_sink.cpp src/perf/capture.cpp src/utils/platform_specific.cpp
  src/network/tcp.cpp src/network/protocol.cpp src/network/session.cpp
  src/runtime/launch.cpp src/runtime/headless.cpp)

retrodrive_tag_sources(TAGS client FILES
  src/app.cpp src/gameplay/client_state.cpp
  src/graphics/cpu/gltf.cpp src/graphics/cpu/image.cpp src/graphics/cpu/mesh.cpp
  src/graphics/cpu/procedural_normal_map.cpp src/graphics/cpu/text.cpp
  src/graphics/graphics_asset_manager.cpp src/graphics/shader_manager.cpp
  src/graphics/terrain_mesh.cpp src/graphics/terrain_render_manager.cpp
  src/input/input_events.cpp src/input/input_state.cpp src/input/ui_action_map.cpp
  src/perf/gpu_timestamps.cpp src/perf/timeline.cpp)
retrodrive_tag_sources(TAGS entry shared FILES src/main.cpp)
retrodrive_tag_sources(TAGS entry test FILES tests/test_main.cpp)
retrodrive_tag_sources(TAGS shared test FILES src/perf/capture_self_check.cpp tests/session_self_check.cpp tests/launch_self_check.cpp tests/network_self_check.cpp)
retrodrive_tag_sources(TAGS client test FILES src/perf/timeline_self_check.cpp src/graphics/terrain_mesh_benchmark.cpp)

function(retrodrive_add_executable target)
  cmake_parse_arguments(ARG "TESTS" "ENTRY" "TAGS" ${ARGN})
  add_executable(${target} "${PROJECT_SOURCE_DIR}/${ARG_ENTRY}")
  get_property(sources GLOBAL PROPERTY RETRODRIVE_SOURCES)
  foreach(path IN LISTS sources)
    get_source_file_property(tags "${path}" RETRODRIVE_TAGS)
    if("entry" IN_LIST tags)
      continue()
    endif()
    if("test" IN_LIST tags AND NOT ARG_TESTS)
      continue()
    endif()
    if("client" IN_LIST tags AND NOT "client" IN_LIST ARG_TAGS)
      continue()
    endif()
    if("server" IN_LIST tags AND NOT "server" IN_LIST ARG_TAGS)
      continue()
    endif()
    target_sources(${target} PRIVATE "${path}")
  endforeach()
  if("client" IN_LIST ARG_TAGS)
    set(has_client 1)
  else()
    set(has_client 0)
  endif()
  if(ARG_TESTS)
    set(has_tests 1)
  else()
    set(has_tests 0)
  endif()
  target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/generated" "${PROJECT_SOURCE_DIR}/tests")
  target_compile_definitions(${target} PRIVATE
    RETRODRIVE_CLIENT=${has_client} RETRODRIVE_INCLUDE_TESTS=${has_tests}
    GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS)
  target_precompile_headers(${target} PRIVATE "${PROJECT_SOURCE_DIR}/src/pch.hpp")
  target_link_libraries(${target} PRIVATE glm::glm fmt::fmt cpptrace::cpptrace Jolt Threads::Threads)
  if(WIN32)
    target_link_libraries(${target} PRIVATE ws2_32)
  endif()
  if(has_client)
    target_link_libraries(${target} PRIVATE Vulkan::Vulkan glfw stb_headers cgltf_headers "${DXC_LIBRARY}")
    target_include_directories(${target} PRIVATE "${DXC_INCLUDE_DIR}")
    foreach(runtime IN ITEMS "${DXC_RUNTIME_SHARED}" "${DXIL_RUNTIME_SHARED}")
      if(runtime)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${runtime}" "$<TARGET_FILE_DIR:${target}>")
      endif()
    endforeach()
  endif()
endfunction()
