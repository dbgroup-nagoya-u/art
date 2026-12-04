cmake_minimum_required(VERSION "3.11")

# decline in-source build
if("${CMAKE_SOURCE_DIR}" STREQUAL "${CMAKE_BINARY_DIR}")
  message(FATAL_ERROR "In-source builds are not allowed.")
endif()

# project information
project(
  art
  VERSION "0.1.0"
  DESCRIPTION "An open-source ART implementation."
  LANGUAGES "CXX"
)

if(NOT TARGET dbgroup::${PROJECT_NAME})
  # enable features
  include(FetchContent)

  #----------------------------------------------------------------------------#
  # Build parameters
  #----------------------------------------------------------------------------#

  option(
    ART_USE_SIMD_IF_POSSIBLE
    "Use SSE2 instructions if possible."
    ON
  )

  set(
    ART_MAX_VARLEN_KEY_SIZE
    "256" CACHE STRING
    "The expected maximum size of a variable-length key."
  )

  set(
    ART_MAX_VARLEN_PAYLOAD_SIZE
    "256" CACHE STRING
    "The expected maximum size of a variable-length payload."
  )

  #----------------------------------------------------------------------------#
  # Configurations
  #----------------------------------------------------------------------------#

  # check this machine can use SSE2 instructions
  cmake_host_system_information(RESULT ART_HAS_SSE2 QUERY HAS_SSE2)

  # use our C++ utilities
  FetchContent_Declare(
    cpp-utility
    GIT_REPOSITORY "https://github.com/dbgroup-nagoya-u/cpp-utility"
    GIT_TAG "develop" # use the development branch until the next release
  )
  FetchContent_MakeAvailable(cpp-utility)

  # use our local GC
  FetchContent_Declare(
    memory-manager
    GIT_REPOSITORY "https://github.com/dbgroup-nagoya-u/memory-manager"
    GIT_TAG "a448a50ea17cb9d9324dcf641e1e2ac4ae123604" # v0.8.0
  )
  FetchContent_MakeAvailable(memory-manager)

  #----------------------------------------------------------------------------#
  # Build targets
  #----------------------------------------------------------------------------#

  add_library(${PROJECT_NAME} INTERFACE)
  add_library(dbgroup::${PROJECT_NAME} ALIAS ${PROJECT_NAME})
  target_compile_features(${PROJECT_NAME} INTERFACE
    "cxx_std_20"
  )
  target_compile_definitions(${PROJECT_NAME} INTERFACE
    ART_MAX_VARLEN_KEY_SIZE=${ART_MAX_VARLEN_KEY_SIZE}
    ART_MAX_VARLEN_PAYLOAD_SIZE=${ART_MAX_VARLEN_PAYLOAD_SIZE}
    $<$<AND:$<BOOL:${ART_USE_SIMD_IF_POSSIBLE}>,$<BOOL:${ART_HAS_SSE2}>>:ART_USE_SSE2>
  )
  target_include_directories(${PROJECT_NAME} INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_link_libraries(${PROJECT_NAME} INTERFACE
    dbgroup::cpp_utility
    dbgroup::memory_manager
  )

  #----------------------------------------------------------------------------#
  # Build unit tests if required
  #----------------------------------------------------------------------------#

  option(ART_BUILD_TESTS "Building unit tests for this library if ON." OFF)
  if(${ART_BUILD_TESTS})
    # enable CTest
    enable_testing()
    # include unit tests
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/test")
  endif()
endif()
