function(retrodrive_configure_audio)
  include(FetchContent)
  set(RTAUDIO_BUILD_TESTING OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF)
  set(KISSFFT_STATIC ON CACHE BOOL "" FORCE)
  set(KISSFFT_TEST OFF CACHE BOOL "" FORCE)
  set(KISSFFT_TOOLS OFF CACHE BOOL "" FORCE)
  set(KISSFFT_PKGCONFIG OFF CACHE BOOL "" FORCE)
  set(KISSFFT_DATATYPE float CACHE STRING "" FORCE)
  FetchContent_Declare(rtaudio
    GIT_REPOSITORY https://github.com/thestk/rtaudio.git
    GIT_TAG b4f04903312e0e0efffbe77655172e0f060dc085)
  FetchContent_Declare(kissfft
    GIT_REPOSITORY https://github.com/mborgerding/kissfft.git
    GIT_TAG 8f47a67f595a6641c566087bf5277034be64f24d)
  FetchContent_Declare(dr_libs
    GIT_REPOSITORY https://github.com/mackron/dr_libs.git
    GIT_TAG e381981afa52800b9a3864df548353ff67252fbc)
  FetchContent_MakeAvailable(rtaudio kissfft dr_libs)
  add_library(retrodrive_audio STATIC
    ${PROJECT_SOURCE_DIR}/src/target-client/audio/audio.cpp
    ${PROJECT_SOURCE_DIR}/src/target-client/audio/effects.cpp)
  target_compile_features(retrodrive_audio PUBLIC cxx_std_20)
  target_include_directories(retrodrive_audio PUBLIC ${PROJECT_SOURCE_DIR}/src/target-client
    PRIVATE ${dr_libs_SOURCE_DIR} ${rtaudio_SOURCE_DIR})
  target_link_libraries(retrodrive_audio PRIVATE rtaudio kissfft::kissfft)
  add_executable(audio_demo ${PROJECT_SOURCE_DIR}/tools/audio/main.cpp)
  target_link_libraries(audio_demo PRIVATE retrodrive_audio)
  include(CTest)
  if(BUILD_TESTING)
    add_executable(audio_tests ${PROJECT_SOURCE_DIR}/tools/audio/tests.cpp)
    target_link_libraries(audio_tests PRIVATE retrodrive_audio)
    add_test(NAME audio_processing COMMAND audio_tests)
  endif()
endfunction()
retrodrive_configure_audio()

