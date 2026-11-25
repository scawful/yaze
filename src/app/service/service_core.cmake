# Always-available application service primitives (independent of gRPC).
set(
  YAZE_APP_SERVICE_CORE_SRC
  app/service/project_asset_watcher.cc
)

# Standalone screenshot readback and PNG/BMP capture support (independent of gRPC).
add_library(yaze_screenshot_support STATIC
  app/service/screenshot_utils.cc
)

target_precompile_headers(yaze_screenshot_support PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
)

target_include_directories(yaze_screenshot_support PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/app
  ${CMAKE_SOURCE_DIR}/ext
  ${CMAKE_SOURCE_DIR}/ext/imgui
  ${CMAKE_SOURCE_DIR}/inc
  ${SDL2_INCLUDE_DIR}
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_screenshot_support PUBLIC
  yaze_util
  ImGui
  ${YAZE_SDL2_TARGETS}
)

if(NOT YAZE_PLATFORM_IOS)
  if(NOT TARGET PNG::PNG)
    find_package(PNG QUIET)
  endif()
  if(TARGET PNG::PNG)
    target_link_libraries(yaze_screenshot_support PRIVATE PNG::PNG)
    target_compile_definitions(yaze_screenshot_support PRIVATE YAZE_SCREENSHOT_HAS_PNG=1)
  endif()
endif()

set_target_properties(yaze_screenshot_support PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

if(UNIX AND NOT APPLE)
  target_compile_definitions(yaze_screenshot_support PRIVATE linux stricmp=strcasecmp)
elseif(YAZE_PLATFORM_MACOS)
  target_compile_definitions(yaze_screenshot_support PRIVATE MACOS)
elseif(YAZE_PLATFORM_IOS)
  target_compile_definitions(yaze_screenshot_support PRIVATE YAZE_IOS)
elseif(WIN32)
  target_compile_definitions(yaze_screenshot_support PRIVATE WINDOWS)
endif()
