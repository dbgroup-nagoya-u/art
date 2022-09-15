cmake_minimum_required(VERSION "3.8")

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
# ART's configurations
#--------------------------------------------------------------------------------------#

set(ART_MAX_VARLEN_DATA_SIZE "128" CACHE STRING "The expected maximum size of a variable-length data.")

#--------------------------------------------------------------------------------------#
# Configure cpp-utility
#--------------------------------------------------------------------------------------#
# add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/cpp-utility")

#--------------------------------------------------------------------------------------#
# Configure garbage collector
#--------------------------------------------------------------------------------------#
# add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/memory-manager")

#--------------------------------------------------------------------------------------#
# Build targets
#--------------------------------------------------------------------------------------#

if(NOT TARGET art::art)
  add_library(art INTERFACE)
  target_compile_features(art INTERFACE
    "cxx_std_17"
  )
  target_compile_definitions(art INTERFACE
    ART_MAX_VARLEN_DATA_SIZE=${ART_MAX_VARLEN_DATA_SIZE}
  )
  target_include_directories(art INTERFACE
    "${ART_SOURCE_DIR}/include"
  )
  # target_link_libraries(art INTERFACE
  #   cpp_utility::cpp_utility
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
