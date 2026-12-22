cmake_minimum_required(VERSION 3.22)
project(jetson_imx296 VERSION 1.0.0 LANGUAGES C CXX)
include(GNUInstallDirs)
# Every header is included with its project prefix, e.g.
# "jetson_imx296/core/clock_sync.h" (Google C++ style: no relative paths), so a
# project that also uses another library with a core/ directory gets the right one.
set(GS_INCLUDE_INSTALL_DIR ${CMAKE_INSTALL_INCLUDEDIR}/jetson_imx296)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-Wall> $<$<COMPILE_LANGUAGE:C,CXX>:-Wextra>)

find_package(Threads REQUIRED)

# Tests, tools and examples are for working on this repo. A project that pulls it
# in with add_subdirectory() gets only the libraries, so generic target names
# such as allan_test cannot clash with its own.
option(GS_BUILD_TESTS "Build the jetson_imx296 tests" ${PROJECT_IS_TOP_LEVEL})
option(GS_BUILD_TOOLS "Build the jetson_imx296 tools and examples" ${PROJECT_IS_TOP_LEVEL})
if(GS_BUILD_TESTS)
  enable_testing()
endif()

# ---------------------------------------------------------------------------
# CUDA-free libraries. DESIGN INVARIANT (see README "Design invariants"):
# everything listed in GS_CUDA_FREE_LIBRARIES must build, link and run with no
# CUDA toolkit or NVIDIA driver present. Add every new library to the list.
# ---------------------------------------------------------------------------
add_library(gs_core STATIC src/jetson_imx296/core/buffer_allocator.cc
                           src/jetson_imx296/core/clock_sync.cc
                           src/jetson_imx296/core/realtime.cc
                           src/jetson_imx296/core/allan.cc)
target_link_libraries(gs_core PUBLIC Threads::Threads)
target_include_directories(gs_core PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
                                          $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# Sensor timing math shared by the kernel driver and userspace (header-only C).
# It lives in kernel/ for the module build; userspace includes it as
# "jetson_imx296/imx296_timing.h", from a copy in the build tree. CMake
# re-copies it whenever kernel/imx296_timing.h changes.
set(GS_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/include)
configure_file(kernel/imx296_timing.h
               ${GS_GENERATED_INCLUDE_DIR}/jetson_imx296/imx296_timing.h COPYONLY)
add_library(imx296_math INTERFACE)
target_include_directories(imx296_math INTERFACE $<BUILD_INTERFACE:${GS_GENERATED_INCLUDE_DIR}>
                                              $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# libimx296: discovery, V4L2 capture and controls, pixel layout helpers.
add_library(imx296 STATIC src/jetson_imx296/imx296/discovery.cc
                          src/jetson_imx296/imx296/camera.cc
                          src/jetson_imx296/imx296/pixel.cc
                          src/jetson_imx296/imx296/pair.cc)
target_link_libraries(imx296 PUBLIC gs_core PRIVATE imx296_math)
# Pixel loops: at the default -O2 they are not vectorised and a pass over a
# frame takes ~3 ms instead of ~0.4 ms (measured on the Orin Nano).
set_source_files_properties(src/jetson_imx296/imx296/pixel.cc PROPERTIES COMPILE_OPTIONS -O3)

set(GS_CUDA_FREE_LIBRARIES gs_core imx296)
# The names other projects use, in-tree (add_subdirectory) and installed.
add_library(jetson_imx296::gs_core ALIAS gs_core)
add_library(jetson_imx296::imx296 ALIAS imx296)

if(GS_BUILD_TESTS)
  add_executable(clock_sync_test tests/clock_sync_test.cc)
  target_link_libraries(clock_sync_test PRIVATE gs_core)
  add_test(NAME clock_sync_test COMMAND clock_sync_test)
  add_executable(allan_test tests/allan_test.cc)
  target_link_libraries(allan_test PRIVATE gs_core)
  add_test(NAME allan_test COMMAND allan_test)
  add_executable(imx296_timing_test tests/imx296_timing_test.cc)
  target_link_libraries(imx296_timing_test PRIVATE imx296_math)
  add_test(NAME imx296_timing_test COMMAND imx296_timing_test)
  add_executable(imx296_pixel_test tests/imx296_pixel_test.cc)
  target_link_libraries(imx296_pixel_test PRIVATE imx296)
  add_test(NAME imx296_pixel_test COMMAND imx296_pixel_test)
  add_executable(imx296_pair_test tests/imx296_pair_test.cc)
  target_link_libraries(imx296_pair_test PRIVATE imx296)
  add_test(NAME imx296_pair_test COMMAND imx296_pair_test)
  add_executable(imx296_discovery_test tests/imx296_discovery_test.cc)
  target_link_libraries(imx296_discovery_test PRIVATE imx296)
  add_test(NAME imx296_discovery_test COMMAND imx296_discovery_test)

  # Hardware smoke test: run with `ctest -L hw`. Skipped (exit 77) when no
  # camera is present; excluded from the default run with `-LE hw`.
  add_executable(imx296_hw_test tests/imx296_hw_test.cc)
  target_link_libraries(imx296_hw_test PRIVATE imx296)
  add_test(NAME imx296_hw_test COMMAND imx296_hw_test)
  set_tests_properties(imx296_hw_test PROPERTIES LABELS hw SKIP_RETURN_CODE 77
                                                 TIMEOUT 60)

  # The device model must stay valid TOML (python3 >= 3.11 for tomllib).
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND AND Python3_VERSION VERSION_GREATER_EQUAL 3.11)
    add_test(NAME imx296_model_toml
             COMMAND ${Python3_EXECUTABLE} -I -c
                     "import sys,tomllib; tomllib.load(open(sys.argv[1],'rb'))"
                     ${PROJECT_SOURCE_DIR}/data/imx296/imx296_model.toml)
  endif()
endif()

# ---------------------------------------------------------------------------
# Optional CUDA module. Depends on gs_core only; nothing in
# GS_CUDA_FREE_LIBRARIES may depend on it.
# ---------------------------------------------------------------------------
option(GS_WITH_CUDA "Build the optional gs_cuda module if a CUDA compiler is found" ON)
set(GS_HAVE_CUDA OFF)
if(GS_WITH_CUDA)
  include(CheckLanguage)
  check_language(CUDA)
  if(CMAKE_CUDA_COMPILER)
    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
      if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
        set(CMAKE_CUDA_ARCHITECTURES native)
      else()
        set(CMAKE_CUDA_ARCHITECTURES 87)  # Jetson Orin
      endif()
    endif()
    enable_language(CUDA)
    find_package(CUDAToolkit REQUIRED)
    add_library(gs_cuda STATIC src/jetson_imx296/gpu/pinned_allocator.cc
                               src/jetson_imx296/gpu/frame_stats.cu)
    target_link_libraries(gs_cuda PUBLIC gs_core CUDA::cudart)
    add_library(jetson_imx296::gs_cuda ALIAS gs_cuda)
    set(GS_HAVE_CUDA ON)

    if(GS_BUILD_TESTS)
      add_executable(gs_cuda_selftest tests/cuda_selftest.cc)
      target_link_libraries(gs_cuda_selftest PRIVATE gs_cuda)
      add_test(NAME gs_cuda_selftest COMMAND gs_cuda_selftest)
      set_tests_properties(gs_cuda_selftest PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    message(STATUS "gs_cuda: enabled (CUDA ${CUDAToolkit_VERSION}, "
                   "architectures ${CMAKE_CUDA_ARCHITECTURES})")
  else()
    message(STATUS "gs_cuda: no CUDA compiler found, skipping")
  endif()
endif()

# Configure-time enforcement: walk each CUDA-free library's link graph and
# fail if anything CUDA appears, directly or transitively.
function(gs_assert_cuda_free root)
  set(stack ${root})
  set(seen "")
  while(stack)
    list(POP_FRONT stack item)
    if(item IN_LIST seen)
      continue()
    endif()
    list(APPEND seen ${item})
    string(TOLOWER "${item}" lower)
    if(lower MATCHES "cuda|cudart|nvrtc|cublas|npp")
      message(FATAL_ERROR "Design invariant violated: CUDA-free library "
                          "'${root}' depends on '${item}'. See README "
                          "\"Design invariants\".")
    endif()
    if(TARGET ${item})
      get_target_property(sources ${item} SOURCES)
      foreach(src IN LISTS sources)
        if(src MATCHES "\\.cu$")
          message(FATAL_ERROR "Design invariant violated: '${item}' "
                              "compiles CUDA source '${src}'.")
        endif()
      endforeach()
      foreach(prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(deps ${item} ${prop})
        if(deps)
          list(APPEND stack ${deps})
        endif()
      endforeach()
    endif()
  endwhile()
endfunction()
foreach(lib IN LISTS GS_CUDA_FREE_LIBRARIES)
  gs_assert_cuda_free(${lib})
endforeach()

# Test-time enforcement: sources and compiled symbols.
if(GS_BUILD_TESTS)
  set(cuda_free_files "")
  foreach(lib IN LISTS GS_CUDA_FREE_LIBRARIES)
    list(APPEND cuda_free_files $<TARGET_FILE:${lib}>)
  endforeach()
  add_test(NAME invariant_cuda_free_libraries
           COMMAND ${PROJECT_SOURCE_DIR}/tests/check_cuda_free.sh
                   ${PROJECT_SOURCE_DIR} ${cuda_free_files})
endif()

# ---------------------------------------------------------------------------
# Tools.
# ---------------------------------------------------------------------------
if(GS_BUILD_TOOLS)
  add_library(gs_loadgen STATIC tools/load_generator.cc)
  target_link_libraries(gs_loadgen PUBLIC gs_core)
  target_include_directories(gs_loadgen PUBLIC tools)
  add_executable(gs_load tools/gs_load.cc)
  target_link_libraries(gs_load PRIVATE gs_loadgen)

  add_executable(imx296_info tools/imx296_info.cc)
  target_link_libraries(imx296_info PRIVATE imx296)
  add_executable(imx296_pair tools/imx296_pair.cc)
  target_link_libraries(imx296_pair PRIVATE imx296)
  add_executable(imx296_steer tools/imx296_steer.cc)
  target_link_libraries(imx296_steer PRIVATE imx296 imx296_math)
  add_executable(imx296_expgain tools/imx296_expgain.cc)
  target_link_libraries(imx296_expgain PRIVATE imx296 imx296_math)
  add_executable(imx296_dark tools/imx296_dark.cc)
  target_link_libraries(imx296_dark PRIVATE imx296 imx296_math)
  add_executable(imx296_stream tools/imx296_stream.cc)
  target_link_libraries(imx296_stream PRIVATE imx296 gs_loadgen)
  if(GS_HAVE_CUDA)
    target_link_libraries(imx296_stream PRIVATE gs_cuda)
    target_compile_definitions(imx296_stream PRIVATE GS_HAVE_CUDA=1)
  endif()

  # ---------------------------------------------------------------------------
  # Examples (also buildable on their own against the installed package).
  # ---------------------------------------------------------------------------
  add_subdirectory(examples)
endif()

# ---------------------------------------------------------------------------
# Install and package export: `cmake --install build` puts the libraries,
# headers and tools under CMAKE_INSTALL_PREFIX, and other projects use
# find_package(jetson_imx296) with targets jetson_imx296::imx296 (and
# ::gs_core, ::gs_cuda when built). The kernel module and overlay are
# installed by setup/install.sh, not here.
# ---------------------------------------------------------------------------
set(gs_install_targets gs_core imx296_math imx296)
if(GS_HAVE_CUDA)
  list(APPEND gs_install_targets gs_cuda)
  install(FILES src/jetson_imx296/gpu/pinned_allocator.h src/jetson_imx296/gpu/frame_stats.h
          DESTINATION ${GS_INCLUDE_INSTALL_DIR}/gpu)
endif()
install(TARGETS ${gs_install_targets} EXPORT jetson_imx296Targets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY src/jetson_imx296/core/ DESTINATION ${GS_INCLUDE_INSTALL_DIR}/core
        FILES_MATCHING PATTERN "*.h")
install(DIRECTORY src/jetson_imx296/imx296/ DESTINATION ${GS_INCLUDE_INSTALL_DIR}/imx296
        FILES_MATCHING PATTERN "*.h")
install(FILES kernel/imx296_timing.h DESTINATION ${GS_INCLUDE_INSTALL_DIR})
if(GS_BUILD_TOOLS)
  install(TARGETS imx296_info imx296_stream imx296_pair imx296_steer
                  imx296_expgain imx296_dark gs_load
          RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(EXPORT jetson_imx296Targets NAMESPACE jetson_imx296::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/jetson_imx296)
include(CMakePackageConfigHelpers)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296Config.cmake.in [=[
@PACKAGE_INIT@
include(CMakeFindDependencyMacro)
find_dependency(Threads)
if(@GS_HAVE_CUDA@)
  find_dependency(CUDAToolkit)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/jetson_imx296Targets.cmake")
]=])
configure_package_config_file(${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296Config.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296Config.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/jetson_imx296)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296ConfigVersion.cmake
  COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296Config.cmake
              ${CMAKE_CURRENT_BINARY_DIR}/jetson_imx296ConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/jetson_imx296)
