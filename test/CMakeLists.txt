#--------------------------------------------------------------------------------------#
# Configure GoogleTest
#--------------------------------------------------------------------------------------#

configure_file(CMakeLists-googletest.txt.in googletest-download/CMakeLists.txt)
execute_process(COMMAND ${CMAKE_COMMAND} -G "${CMAKE_GENERATOR}" .
  RESULT_VARIABLE result
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/googletest-download )
if(result)
  message(FATAL_ERROR "CMake step for googletest failed: ${result}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build .
  RESULT_VARIABLE result
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/googletest-download )
if(result)
  message(FATAL_ERROR "Build step for googletest failed: ${result}")
endif()

# Prevent overriding the parent project's compiler/linker
# settings on Windows
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

# Add googletest directly to our build. This defines
# the gtest and gtest_main targets.
add_subdirectory(${CMAKE_CURRENT_BINARY_DIR}/googletest-src
                 ${CMAKE_CURRENT_BINARY_DIR}/googletest-build
                 EXCLUDE_FROM_ALL)

#--------------------------------------------------------------------------------------#
# Configurations for testing
#--------------------------------------------------------------------------------------#

set(ART_TEST_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
set(ART_TEST_THREAD_NUM "8" CACHE STRING "The number of worker threads for testing.")
set(ART_TEST_RANDOM_SEED "10" CACHE STRING "A fixed seed value to reproduce unit tests.")
set(ART_TEST_EXEC_NUM "1E5" CACHE STRING "The number of executions per a thread.")
option(ART_TEST_BUILD_MULTI_THREAD_TESTS "Building multi-threading tests if ON." ON)
option(ART_TEST_OVERRIDE_MIMALLOC "Override entire memory allocation with mimalloc" OFF)

#--------------------------------------------------------------------------------------#
# Build Unit Tests
#--------------------------------------------------------------------------------------#

if(${ART_TEST_OVERRIDE_MIMALLOC})
  find_package(mimalloc 1.7 REQUIRED)
endif()

# define function to add unit tests in the same format
function(ADD_ART_TEST ART_TEST_TARGET)
  add_executable(${ART_TEST_TARGET}
    "${CMAKE_CURRENT_SOURCE_DIR}/${ART_TEST_TARGET}.cpp"
  )
  target_compile_features(${ART_TEST_TARGET} PRIVATE
    "cxx_std_17"
  )
  target_compile_definitions(${ART_TEST_TARGET} PRIVATE
    ART_TEST_THREAD_NUM=${ART_TEST_THREAD_NUM}
    ART_TEST_RANDOM_SEED=${ART_TEST_RANDOM_SEED}
    ART_TEST_EXEC_NUM=${ART_TEST_EXEC_NUM}
    INDEX_FIXTURE_THREAD_NUM=${ART_TEST_THREAD_NUM}
    INDEX_FIXTURE_RANDOM_SEED=${ART_TEST_RANDOM_SEED}
    INDEX_FIXTURE_EXEC_NUM_PER_THREAD=${ART_TEST_EXEC_NUM}
  )
  target_compile_options(${ART_TEST_TARGET} PRIVATE
    -Wall
    -Wextra
    $<$<STREQUAL:${CMAKE_BUILD_TYPE},"Release">:"-O2 -march=native">
    $<$<STREQUAL:${CMAKE_BUILD_TYPE},"RelWithDebInfo">:"-g3 -Og -pg">
    $<$<STREQUAL:${CMAKE_BUILD_TYPE},"Debug">:"-g3 -O0 -pg">
  )
  target_link_libraries(${ART_TEST_TARGET} PRIVATE
    art
    gtest_main
    $<$<BOOL:${ART_TEST_OVERRIDE_MIMALLOC}>:mimalloc-static>
  )
  add_test(NAME ${ART_TEST_TARGET} COMMAND $<TARGET_FILE:${ART_TEST_TARGET}>)
endfunction()

# add unit tests to build targets
ADD_ART_TEST("payload_container_test")
ADD_ART_TEST("node_header_test")
ADD_ART_TEST("node_test")
ADD_ART_TEST("art_test")
