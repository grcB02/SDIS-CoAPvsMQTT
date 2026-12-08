cmake_minimum_required(VERSION 3.20)

project(coap_sensor_server VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(COAP_SERVER_FETCH_LIBCOAP
       "Fetch and build libcoap 3 when it is not installed" ON)

# Prefer an installed libcoap 3. Otherwise build a pinned release as part of
# this project. The dependency is C, but its async server API is used from C++.
find_package(libcoap CONFIG QUIET)

if(TARGET libcoap::coap-3)
  message(STATUS "Using installed libcoap 3")
elseif(COAP_SERVER_FETCH_LIBCOAP)
  message(STATUS "libcoap 3 not found; fetching v4.3.5b")

  include(FetchContent)

  # Keep the dependency small: only UDP server support, no DTLS/OSCORE/TCP.
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(ENABLE_DTLS OFF CACHE BOOL "" FORCE)
  set(ENABLE_OSCORE OFF CACHE BOOL "" FORCE)
  set(ENABLE_CLIENT_MODE OFF CACHE BOOL "" FORCE)
  set(ENABLE_SERVER_MODE ON CACHE BOOL "" FORCE)
  set(ENABLE_PROXY_CODE OFF CACHE BOOL "" FORCE)
  set(ENABLE_TCP OFF CACHE BOOL "" FORCE)
  set(ENABLE_WS OFF CACHE BOOL "" FORCE)
  set(ENABLE_AF_UNIX OFF CACHE BOOL "" FORCE)
  set(ENABLE_Q_BLOCK OFF CACHE BOOL "" FORCE)
  set(ENABLE_ASYNC ON CACHE BOOL "" FORCE)
  set(ENABLE_IPV4 ON CACHE BOOL "" FORCE)
  set(ENABLE_IPV6 ON CACHE BOOL "" FORCE)
  set(WITH_OBSERVE_PERSIST OFF CACHE BOOL "" FORCE)
  set(ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(ENABLE_DOCS OFF CACHE BOOL "" FORCE)
  set(ENABLE_TESTS OFF CACHE BOOL "" FORCE)

  FetchContent_Declare(
    libcoap
    GIT_REPOSITORY https://github.com/obgm/libcoap.git
    GIT_TAG v4.3.5b
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE)
  FetchContent_MakeAvailable(libcoap)

  if(NOT TARGET libcoap::coap-3)
    message(FATAL_ERROR "libcoap was built but target libcoap::coap-3 is missing")
  endif()
else()
  message(FATAL_ERROR
          "libcoap 3 not found. Install it or configure with "
          "-DCOAP_SERVER_FETCH_LIBCOAP=ON.")
endif()

add_executable(coap_server
  src/config.cpp
  src/logger.cpp
  src/main.cpp
  src/sensor_store.cpp
  src/server.cpp)

target_include_directories(coap_server PRIVATE include)
target_link_libraries(coap_server PRIVATE libcoap::coap-3)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(coap_server PRIVATE
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

install(TARGETS coap_server RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME coap_server_smoke
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke_test.py
              $<TARGET_FILE:coap_server>)
    set_tests_properties(coap_server_smoke PROPERTIES TIMEOUT 30)
  else()
    message(STATUS "Python3 not found; smoke test disabled")
  endif()
endif()
