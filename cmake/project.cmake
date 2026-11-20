# CMake watches the input trees; project.py owns discovery, tags, profiles, and content identity.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
file(GLOB_RECURSE project_inputs CONFIGURE_DEPENDS LIST_DIRECTORIES false
  "${PROJECT_SOURCE_DIR}/src/*" "${PROJECT_SOURCE_DIR}/tests/*"
  "${PROJECT_SOURCE_DIR}/tools/build/*.py" "${PROJECT_SOURCE_DIR}/cmake/*")
# Python discovery rules are configuration inputs; ordinary source contents are build inputs.
file(GLOB_RECURSE project_build_scripts CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tools/build/*.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${project_build_scripts})
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build/project.py"
    --root "${PROJECT_SOURCE_DIR}" --output "${PROJECT_BINARY_DIR}/generated"
    --system "${CMAKE_SYSTEM_NAME}" --configurations "${CMAKE_CONFIGURATION_TYPES}"
    --build-type "${CMAKE_BUILD_TYPE}"
    --obsolete-chunk-cells "${RETRODRIVE_TERRAIN_CHUNK_CELLS}"
  COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE project_description OUTPUT_STRIP_TRAILING_WHITESPACE)
unset(RETRODRIVE_TERRAIN_CHUNK_CELLS CACHE)
message(STATUS "${project_description}")
include("${PROJECT_BINARY_DIR}/generated/sources.cmake")

# Hash before compilation, including explicit target builds. Unchanged outputs keep their timestamps.
add_custom_target(retrodrive_build_identity ALL
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build/project.py"
    --root "${PROJECT_SOURCE_DIR}" --output "${PROJECT_BINARY_DIR}/generated" --identity-only
  BYPRODUCTS "${PROJECT_BINARY_DIR}/generated/build_identity.hpp" "${PROJECT_BINARY_DIR}/generated/identity.json"
  VERBATIM)
