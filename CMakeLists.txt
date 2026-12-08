cmake_minimum_required(VERSION 3.16)
project(taskrt VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TASKRT_BUILD_TESTS "Build the unit tests" ON)
option(TASKRT_BUILD_BENCH "Build the benchmark and example" ON)
set(TASKRT_SANITIZE "" CACHE STRING "Build with a sanitizer: address, thread, undefined, or empty")

find_package(Threads REQUIRED)

if(TASKRT_SANITIZE)
  add_compile_options(-fsanitize=${TASKRT_SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${TASKRT_SANITIZE})
endif()

add_library(taskrt src/thread_pool.cpp)
add_library(taskrt::taskrt ALIAS taskrt)
target_include_directories(taskrt PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_link_libraries(taskrt PUBLIC Threads::Threads)
target_compile_features(taskrt PUBLIC cxx_std_17)

if(MSVC)
  set(TASKRT_WARNINGS /W4 /permissive-)
else()
  set(TASKRT_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()
target_compile_options(taskrt PRIVATE ${TASKRT_WARNINGS})

if(TASKRT_BUILD_TESTS)
  enable_testing()
  add_executable(taskrt_tests tests/test_thread_pool.cpp)
  target_link_libraries(taskrt_tests PRIVATE taskrt)
  target_compile_options(taskrt_tests PRIVATE ${TASKRT_WARNINGS})
  add_test(NAME taskrt_tests COMMAND taskrt_tests)
  set_tests_properties(taskrt_tests PROPERTIES TIMEOUT 120)
endif()

if(TASKRT_BUILD_BENCH)
  add_executable(taskrt_bench bench/bench_speedup.cpp)
  target_link_libraries(taskrt_bench PRIVATE taskrt)
  add_executable(taskrt_count_primes examples/count_primes.cpp)
  target_link_libraries(taskrt_count_primes PRIVATE taskrt)
endif()

include(GNUInstallDirs)
install(TARGETS taskrt EXPORT taskrtTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT taskrtTargets NAMESPACE taskrt:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/taskrt)
