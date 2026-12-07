# ==============================================================================
# Oracle of Secrets Hack-Specific Modules (src/hacks/oracle)
#
# Isolates Oracle-of-Secrets-specific progression, apothecary index, menu
# registry, Abyss GBC style tables, and Oracle ROM safety preflight rules from
# generic vanilla ALTTP / expanded special-overworld core libraries.
# ==============================================================================

# Base types/tables referenced by generic core/zelda3 models without creating
# a reverse cycle back into yaze_core_lib or yaze_zelda3.
add_library(yaze_hack_oracle_base STATIC
  oracle_progression.cc
  abyss_gbc_style.cc
)

target_compile_features(yaze_hack_oracle_base PUBLIC cxx_std_20)

target_include_directories(yaze_hack_oracle_base PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_hack_oracle_base PUBLIC
  yaze_util
  yaze_gfx
  ${ABSL_TARGETS}
)

if(TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(yaze_hack_oracle_base PUBLIC nlohmann_json::nlohmann_json)
endif()

set_target_properties(yaze_hack_oracle_base PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Full Oracle-of-Secrets hack services (progression loader, menu registry,
# apothecary index, ROM safety preflight).
add_library(yaze_hack_oracle STATIC
  oracle_apothecary_index.cc
  oracle_menu_registry.cc
  oracle_progression_loader.cc
  oracle_rom_safety_preflight.cc
)

target_compile_features(yaze_hack_oracle PUBLIC cxx_std_20)

target_include_directories(yaze_hack_oracle PUBLIC
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/inc
  ${PROJECT_BINARY_DIR}
)

target_link_libraries(yaze_hack_oracle PUBLIC
  yaze_hack_oracle_base
  yaze_core_lib
  yaze_zelda3
  yaze_rom
  yaze_gfx
  yaze_util
  ${ABSL_TARGETS}
)

if(TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(yaze_hack_oracle PUBLIC nlohmann_json::nlohmann_json)
endif()

set_target_properties(yaze_hack_oracle PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

message(STATUS "✓ yaze_hack_oracle library configured")
