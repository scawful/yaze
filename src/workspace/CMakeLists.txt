cmake_minimum_required(VERSION 3.16)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(yaze_workspace LANGUAGES CXX)
  include(CTest)
endif()

find_package(SQLite3 3.24 REQUIRED)

# FindSQLite3 provides the new target name starting with CMake 4.3.
if(TARGET SQLite3::SQLite3)
  set(YAZE_WORKSPACE_SQLITE_TARGET SQLite3::SQLite3)
else()
  set(YAZE_WORKSPACE_SQLITE_TARGET SQLite::SQLite3)
endif()

add_library(yaze_workspace STATIC workspace.cc)
add_library(yaze::workspace ALIAS yaze_workspace)
target_compile_features(yaze_workspace PUBLIC cxx_std_20)
target_include_directories(yaze_workspace PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(yaze_workspace PRIVATE ${YAZE_WORKSPACE_SQLITE_TARGET})
set_target_properties(yaze_workspace PROPERTIES
  CXX_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON
)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND BUILD_TESTING)
  find_package(Threads REQUIRED)
  add_executable(yaze_workspace_test workspace_test.cc)
  target_link_libraries(yaze_workspace_test PRIVATE
    yaze::workspace ${YAZE_WORKSPACE_SQLITE_TARGET} Threads::Threads
  )
  set_target_properties(yaze_workspace_test PROPERTIES CXX_EXTENSIONS OFF)
  add_test(NAME workspace.transaction_contract COMMAND yaze_workspace_test)
  set_tests_properties(workspace.transaction_contract PROPERTIES TIMEOUT 30)
endif()
