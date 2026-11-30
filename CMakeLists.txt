cmake_minimum_required(VERSION 3.16)

# A macOS bundle is built by default; the deployment target has to be known
# before the first project() call to reach the toolchain.
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

project(kikgen_mpc_remote VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MPC_BUILD_TESTS "Build unit and integration tests" ON)
option(MPC_BUILD_APP "Build the viewer application" ON)


# ---------------------------------------------------------------- zstd (decoder)
file(GLOB ZSTD_COMMON_SRC third_party/zstd/lib/common/*.c)
file(GLOB ZSTD_DEC_SRC third_party/zstd/lib/decompress/*.c)
add_library(zstd_dec STATIC ${ZSTD_COMMON_SRC} ${ZSTD_DEC_SRC})
target_include_directories(zstd_dec PUBLIC
    third_party/zstd/lib third_party/zstd/lib/common third_party/zstd/lib/decompress)
target_compile_definitions(zstd_dec PUBLIC ZSTD_LEGACY_SUPPORT=0 ZSTD_MULTITHREAD=0 ZSTD_DISABLE_ASM)
set_target_properties(zstd_dec PROPERTIES C_STANDARD 99)

add_library(mpc_core STATIC
  src/core/sha256.cpp
  src/core/protocol.cpp
  src/core/client.cpp
  src/core/image.cpp
  src/core/mov_recorder.cpp
  src/core/settings.cpp
  src/core/audio_codec.cpp
  src/core/stb_impl.cpp
)
target_include_directories(mpc_core PUBLIC src third_party)
target_link_libraries(mpc_core PUBLIC zstd_dec)

if(WIN32)
  target_sources(mpc_core PRIVATE src/platform/platform_win32.cpp)
  target_link_libraries(mpc_core PUBLIC ${CMAKE_DL_LIBS} ws2_32 ole32 uuid winmm shell32 gdi32 user32)
  target_compile_definitions(mpc_core PUBLIC MPC_WITH_WIN32=1 UNICODE _UNICODE)
elseif(APPLE)
  # Cocoa window + AudioQueue output; the POSIX layer provides time, threads,
  # sockets and paths.
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 17)
  target_sources(mpc_core PRIVATE
    src/platform/platform_posix.cpp
    src/platform/platform_cocoa.mm
    src/platform/platform_coreaudio.cpp
  )
  find_package(Threads REQUIRED)
  target_link_libraries(mpc_core PUBLIC
    ${CMAKE_DL_LIBS}
    Threads::Threads
    "-framework Cocoa"
    "-framework CoreGraphics"
    "-framework Foundation"
    "-framework AudioToolbox"
    "-framework CoreAudio"
  )
  target_compile_definitions(mpc_core PUBLIC MPC_WITH_COCOA=1 MPC_WITH_COREAUDIO=1)
else()
  target_sources(mpc_core PRIVATE src/platform/platform_posix.cpp)
  find_package(Threads REQUIRED)
  find_package(X11 REQUIRED)
  target_sources(mpc_core PRIVATE src/platform/platform_x11.cpp)
  target_include_directories(mpc_core PUBLIC ${X11_INCLUDE_DIR})
  target_link_libraries(mpc_core PUBLIC ${CMAKE_DL_LIBS} ${X11_LIBRARIES} Threads::Threads)
  target_compile_definitions(mpc_core PUBLIC MPC_WITH_X11=1)
  find_package(ALSA)
  if(ALSA_FOUND)
    target_sources(mpc_core PRIVATE src/platform/platform_alsa.cpp src/platform/platform_pulse.cpp)
    target_include_directories(mpc_core PUBLIC ${ALSA_INCLUDE_DIRS})
    target_link_libraries(mpc_core PUBLIC ${CMAKE_DL_LIBS} ${ALSA_LIBRARIES})
    target_compile_definitions(mpc_core PUBLIC MPC_WITH_ALSA=1)
  endif()
endif()


if(MPC_BUILD_TESTS AND NOT WIN32)
  enable_testing()

  function(mpc_test name)
    add_executable(${name} tests/${name}.cpp)
    target_link_libraries(${name} PRIVATE mpc_core)
    target_include_directories(${name} PRIVATE tests)
    add_test(NAME ${name} COMMAND ${name})
  endfunction()

  add_library(mpc_testlib STATIC
    tests/mock_server.cpp
  )
  target_link_libraries(mpc_testlib PUBLIC mpc_core)
  target_include_directories(mpc_testlib PUBLIC tests)

  mpc_test(test_sha)
  mpc_test(test_protocol)
  mpc_test(test_resampler)
  mpc_test(test_integration)
  target_link_libraries(test_integration PRIVATE mpc_testlib)
  mpc_test(test_media)
  mpc_test(test_audio)
  mpc_test(test_settings)
  mpc_test(test_textedit)
  target_include_directories(test_textedit PRIVATE src)

endif()

if(NOT WIN32)
  add_executable(mock_server tools/mock_server_main.cpp tests/mock_server.cpp)
  target_link_libraries(mock_server PRIVATE mpc_core)
  target_include_directories(mock_server PRIVATE tests)
endif()

if(MPC_BUILD_APP AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/app/CMakeLists.txt)
  add_subdirectory(src/app)
endif()

if(MPC_BUILD_TESTS AND UNIX AND NOT APPLE AND TARGET kikgen-mpc-remote AND TARGET mock_server)
  add_test(NAME e2e
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/e2e.sh
                   $<TARGET_FILE:kikgen-mpc-remote> $<TARGET_FILE:mock_server>
                   ${CMAKE_CURRENT_BINARY_DIR}/e2e)
  set_tests_properties(e2e PROPERTIES DEPENDS "kikgen-mpc-remote;mock_server" TIMEOUT 60)
endif()

# Convenience: build the distributable directory (dist/).
add_custom_target(dist
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/package.sh
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  USES_TERMINAL
  COMMENT "Building dist/ (Linux + Windows packages)")
