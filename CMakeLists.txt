cmake_minimum_required(VERSION "3.10")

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

# define source directories
set(ART_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

#--------------------------------------------------------------------------------------#
# Configure garbage collector
#--------------------------------------------------------------------------------------#
# add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/memory-manager")

#--------------------------------------------------------------------------------------#
# Configure ART
#--------------------------------------------------------------------------------------#

# check this machine can use SSE2 instructions
cmake_host_system_information(RESULT ART_HAS_SSE2 QUERY HAS_SSE2)

#--------------------------------------------------------------------------------------#
# Build targets
#--------------------------------------------------------------------------------------#

if(NOT TARGET art::art)
  add_library(art INTERFACE)
  target_compile_features(art INTERFACE
    "cxx_std_17"
  )
  target_compile_definitions(art INTERFACE
    $<$<BOOL:${ART_HAS_SSE2}>:ART_HAS_SSE2>
  )
  target_include_directories(art INTERFACE
    "${ART_SOURCE_DIR}/include"
  )
  # target_link_libraries(art INTERFACE
  #   memory_manager::memory_manager
  # )
endif()

#--------------------------------------------------------------------------------------#
# Build unit tests if required
#--------------------------------------------------------------------------------------#

option(ART_BUILD_TESTS, "Building unit tests for this library if ON." OFF)
if(${ART_BUILD_TESTS})
  # enable CTest
  enable_testing()
  # include unit tests
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/test")
endif()
