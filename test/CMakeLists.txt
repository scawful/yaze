# This file defines the yaze test suites and configures test discovery with labels.

if(YAZE_BUILD_TESTS)
  # TEST_FILTER keeps phased source acceptance out of ROM-free test discovery.
  # Application-only builds retain the project's existing CMake minimum.
  if(CMAKE_VERSION VERSION_LESS "3.22")
    message(FATAL_ERROR "Yaze tests require CMake 3.22 or newer for filtered discovery")
  endif()

  # Checkout paths reach tests through this generated header, never through a
  # compile definition: a path in a definition differs per worktree and stops
  # ccache from sharing every object of the target.
  set(YAZE_TEST_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/yaze_test_paths.h.in
                 ${YAZE_TEST_GENERATED_DIR}/yaze_test_paths.h @ONLY)

  # --- CTest registration: shards (default) or one entry per gtest case ---
  #
  # Starting a test process costs about 0.3 s, and most cases do under 1 ms of
  # work. One ctest entry per case (gtest_discover_tests) spent about 92% of the
  # local -j4 wall time on process startup, so the suites listed below are
  # registered as a few shard entries, <suite>_shard_<i>, instead. Each shard
  # runs the same binary with --shard=<i>/<N>, keeps the suite's labels, and
  # names every failing case in its output ("[  FAILED  ] Suite.Case").
  # test/yaze_test.cc gives each shard whole fixtures, not every Nth case like
  # GTEST_TOTAL_SHARDS: sibling cases that share a fixed temp or settings path
  # then run one after another in one process, never in two concurrent shards.
  #
  # Run one case by name with the binary itself:
  #   build/presets/mac-ai/bin/Debug/yaze_test_unit --gtest_filter='Suite.Case'
  # Re-run one shard exactly as ctest does (same cases, same order):
  #   build/presets/mac-ai/bin/Debug/yaze_test_unit --shard=3/10
  # YAZE_TEST_PER_CASE=ON restores one ctest entry per case (ctest -R Suite.Case)
  # for isolation checks. Suites not listed here (GUI, quick, ROM, experimental,
  # benchmark) always use per-case discovery.
  option(YAZE_TEST_PER_CASE
    "Register one ctest entry per gtest case instead of per-suite shards" OFF)
  # Quick binaries recompile sources that are already linked into the stable
  # suites. CI presets turn this off; build a quick target by name locally.
  option(YAZE_BUILD_QUICK_TESTS
    "Build quick test binaries that duplicate stable suite sources" ON)
  # Layered unit binaries split the 301 MB monolith into headless CORE/CLI
  # targets plus the editor/GUI unit target; all three share the `unit` label.
  set(YAZE_TEST_SHARDS_yaze_test_core 4)
  set(YAZE_TEST_SHARDS_yaze_test_cli 2)
  set(YAZE_TEST_SHARDS_yaze_test_unit 6)
  set(YAZE_TEST_SHARDS_yaze_test_integration 1)
  # A shard runs hundreds of cases. Under `taskpolicy -b` (efficiency cores,
  # about 5x slower) the heaviest unit shard takes about 180 s, so allow 600 s.
  # CI's `--timeout 300` applies only to entries without their own TIMEOUT.
  # Sanitizer builds run several times slower and raise this from the command
  # line.
  set(YAZE_TEST_SHARD_TIMEOUT 600 CACHE STRING
    "Timeout in seconds for one ctest shard entry")
  # A unit shard prints about 300 KB. ctest stores at most 300 KB of a failed
  # test's output (JUnit XML, LastTest.log) and keeps the head, which would
  # drop gtest's closing "[  FAILED  ]" summary. --output-on-failure on the
  # console is not truncated either way.
  file(WRITE "${CMAKE_BINARY_DIR}/CTestCustom.cmake"
    "set(CTEST_CUSTOM_MAXIMUM_FAILED_TEST_OUTPUT_SIZE 8388608)\n")

  # Registers <suite_name>_shard_0..N-1. The entries are written to a
  # per-configuration CTest include file (like gtest_discover_tests), so they
  # resolve without `-C <config>`, falling back to the default build config.
  function(yaze_add_test_shards suite_name label shard_count gtest_filter)
    set(_content "")
    math(EXPR _last_shard "${shard_count} - 1")
    foreach(_shard RANGE 0 ${_last_shard})
      set(_test "${suite_name}_shard_${_shard}")
      string(APPEND _content
        "add_test([==[${_test}]==] [==[$<TARGET_FILE:${suite_name}>]==]"
        " [==[--shard=${_shard}/${shard_count}]==]"
        " [==[--gtest_filter=${gtest_filter}]==])\n"
        "set_tests_properties([==[${_test}]==] PROPERTIES\n"
        "  LABELS [==[${label}]==]\n"
        "  WORKING_DIRECTORY [==[${CMAKE_BINARY_DIR}]==]\n"
        "  TIMEOUT ${YAZE_TEST_SHARD_TIMEOUT})\n")
    endforeach()

    set(_base "${CMAKE_CURRENT_BINARY_DIR}/${suite_name}_shards")
    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_multi_config)
      file(GENERATE OUTPUT "${_base}-$<CONFIG>.cmake" CONTENT "${_content}")
      if(CMAKE_DEFAULT_BUILD_TYPE)
        set(_default_config "${CMAKE_DEFAULT_BUILD_TYPE}")
      else()
        list(GET CMAKE_CONFIGURATION_TYPES 0 _default_config)
      endif()
      set(_include "string(TOLOWER \"\${CTEST_CONFIGURATION_TYPE}\" _yaze_config)\n")
      string(APPEND _include
        "if(_yaze_config STREQUAL \"\")\n"
        "  include([==[${_base}-${_default_config}.cmake]==])\n")
      foreach(_config IN LISTS CMAKE_CONFIGURATION_TYPES)
        string(TOLOWER "${_config}" _config_lower)
        string(APPEND _include
          "elseif(_yaze_config STREQUAL [==[${_config_lower}]==])\n"
          "  include([==[${_base}-${_config}.cmake]==])\n")
      endforeach()
      string(APPEND _include "endif()\n")
      file(WRITE "${_base}_include.cmake" "${_include}")
    else()
      file(GENERATE OUTPUT "${_base}_include.cmake" CONTENT "${_content}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
      "${_base}_include.cmake")
  endfunction()

  # Adds a test executable with the shared entry point, include paths and
  # link rules. It registers nothing with CTest; see yaze_add_test_suite.
  function(yaze_add_test_executable suite_name is_gui_test)
    set(sources ${ARGN})
    
    # GUI tests need application.cc + controller.cc (full app context).
    # Non-GUI tests use a minimal Application::Instance() stub (app_instance_stub.cc)
    # to satisfy editor-library references without pulling in controller.cc, which
    # has circular dependencies that break non-GUI test link.
    if(is_gui_test)
      add_executable(${suite_name} yaze_test.cc ../src/app/application.cc ../src/app/controller.cc ${sources})
    else()
      add_executable(${suite_name} yaze_test.cc app_instance_stub.cc ${sources})
    endif()

    target_precompile_headers(${suite_name} PRIVATE
      "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
      <gtest/gtest.h>
      <gmock/gmock.h>
    )

    target_include_directories(${suite_name} PUBLIC
      ${YAZE_TEST_GENERATED_DIR}
      ${CMAKE_SOURCE_DIR}/src
      ${CMAKE_SOURCE_DIR}/inc
      ${CMAKE_SOURCE_DIR}/test
      ${CMAKE_SOURCE_DIR}/test/framework
      ${CMAKE_SOURCE_DIR}/ext
      ${CMAKE_SOURCE_DIR}/ext/imgui
      ${CMAKE_SOURCE_DIR}/ext/imgui/backends
      ${CMAKE_SOURCE_DIR}/ext/imgui_test_engine
      ${CMAKE_SOURCE_DIR}/ext/SDL/include
      ${CMAKE_BINARY_DIR}/ext/SDL/include
      ${PROJECT_BINARY_DIR}
    )

    set(_yaze_test_core_libs
      yaze_test_support
      yaze_editor
      yaze_emulator
      yaze_emulator_ui
      yaze_core_lib
    )

    # Linux static linking needs a rescan to resolve yaze_test_support/editor
    # and emulator/emulator_ui circular dependencies.
    if(UNIX AND NOT APPLE)
      # Ensure transitive shared libs (absl flags/hash) stay linked on Linux.
      target_link_options(${suite_name} PRIVATE -Wl,--no-as-needed)
      target_link_libraries(${suite_name} PRIVATE
        -Wl,--start-group
        ${_yaze_test_core_libs}
        -Wl,--end-group
        gmock_main
        gtest_main
        absl::failure_signal_handler
        absl::flags
        absl::flags_parse
        absl::hash
        ImGui
        ${YAZE_SDL2_TARGETS}
      )
    else()
      target_link_libraries(${suite_name} PRIVATE
        ${_yaze_test_core_libs}
        gmock_main
        gtest_main
        absl::failure_signal_handler
        absl::flags
        absl::flags_parse
        absl::hash
        ImGui
        ${YAZE_SDL2_TARGETS}
      )
    endif()

    if(YAZE_ENABLE_JSON AND TARGET nlohmann_json::nlohmann_json)
      target_link_libraries(${suite_name} PRIVATE nlohmann_json::nlohmann_json)
    endif()
    if(TARGET httplib::httplib)
      target_link_libraries(${suite_name} PRIVATE httplib::httplib)
    endif()
    if(TARGET yaze_cli_core)
      target_link_libraries(${suite_name} PRIVATE yaze_cli_core)
    endif()
    if(YAZE_ENABLE_Z3DK AND YAZE_Z3DK_FOUND AND TARGET yaze::z3dk)
      target_link_libraries(${suite_name} PRIVATE yaze::z3dk)
      target_compile_definitions(${suite_name} PRIVATE YAZE_WITH_Z3DK=1)
    endif()

    # Link ImGui Test Engine for GUI tests (always available when tests are built)
    if(is_gui_test AND TARGET ImGuiTestEngine)
      target_link_libraries(${suite_name} PRIVATE ImGuiTestEngine)
      target_compile_definitions(${suite_name} PRIVATE 
        IMGUI_ENABLE_TEST_ENGINE=1 
        IMGUI_TEST_ENGINE_ENABLE_COROUTINE_STDTHREAD_IMPL=1
        YAZE_GUI_TEST_TARGET=1)  # Mark this as a GUI test target
    endif()

    # Link protobuf with /WHOLEARCHIVE on Windows (instead of via libraries)
    if(WIN32 AND MSVC AND YAZE_WITH_GRPC AND YAZE_PROTOBUF_WHOLEARCHIVE_TARGETS)
      foreach(_yaze_proto_target IN LISTS YAZE_PROTOBUF_WHOLEARCHIVE_TARGETS)
        if(TARGET ${_yaze_proto_target})
          get_target_property(_target_type ${_yaze_proto_target} TYPE)
          if(_target_type MATCHES ".*_LIBRARY")
            target_link_options(${suite_name} PRIVATE /WHOLEARCHIVE:$<TARGET_FILE:${_yaze_proto_target}>)
          endif()
        endif()
      endforeach()
    endif()

    if(WIN32)
      message(STATUS "Configuring Windows stack size for ${suite_name} to 16MB")
      if(MSVC)
        target_link_options(${suite_name} PRIVATE /STACK:16777216)
      else()
        target_link_options(${suite_name} PRIVATE -Wl,--stack,16777216)
      endif()
    endif()
  endfunction()

  # Adds a headless test executable (CORE or CLI layer) using the minimal
  # yaze_headless_main.cc entry point with zero yaze_editor / yaze_test_support
  # / ImGuiTestEngine link dependencies.
  function(yaze_add_headless_test_executable suite_name layer)
    set(sources ${ARGN})
    add_executable(${suite_name} yaze_headless_main.cc ${sources})

    target_precompile_headers(${suite_name} PRIVATE
      "$<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/src/yaze_pch.h>"
      <gtest/gtest.h>
      <gmock/gmock.h>
    )

    target_include_directories(${suite_name} PUBLIC
      ${YAZE_TEST_GENERATED_DIR}
      ${CMAKE_SOURCE_DIR}/src
      ${CMAKE_SOURCE_DIR}/inc
      ${CMAKE_SOURCE_DIR}/test
      ${CMAKE_SOURCE_DIR}/test/framework
      ${CMAKE_SOURCE_DIR}/ext
      ${PROJECT_BINARY_DIR}
    )

    set(_headless_libs
      yaze_core_lib
      yaze_zelda3
      yaze_rom
      yaze_gfx
      yaze_util
    )
    if(APPLE AND TARGET yaze_app_core_lib)
      # macOS provides FileDialogWrapper and GetBundleResourcePath via
      # file_dialog.mm inside yaze_app_core_lib (non-Apple builds use
      # file_dialog_nfd.cc inside yaze_gui_core).
      list(APPEND _headless_libs yaze_app_core_lib)
    endif()
    if(layer STREQUAL "CLI")
      if(TARGET yaze_agent)
        list(PREPEND _headless_libs yaze_agent)
      endif()
      if(TARGET yaze_cli_core)
        list(PREPEND _headless_libs yaze_cli_core)
      endif()
    elseif(NOT layer STREQUAL "CORE")
      message(FATAL_ERROR "Unknown headless test layer '${layer}' for ${suite_name}")
    endif()

    if(UNIX AND NOT APPLE)
      target_link_options(${suite_name} PRIVATE -Wl,--no-as-needed)
      target_link_libraries(${suite_name} PRIVATE
        -Wl,--start-group
        ${_headless_libs}
        -Wl,--end-group
        gmock_main
        gtest_main
        absl::failure_signal_handler
        absl::flags
        absl::flags_parse
        absl::hash
      )
    else()
      target_link_libraries(${suite_name} PRIVATE
        ${_headless_libs}
        gmock_main
        gtest_main
        absl::failure_signal_handler
        absl::flags
        absl::flags_parse
        absl::hash
      )
    endif()

    if(YAZE_ENABLE_JSON AND TARGET nlohmann_json::nlohmann_json)
      target_link_libraries(${suite_name} PRIVATE nlohmann_json::nlohmann_json)
    endif()
    if(layer STREQUAL "CLI" AND TARGET httplib::httplib)
      target_link_libraries(${suite_name} PRIVATE httplib::httplib)
    endif()
    if(YAZE_ENABLE_Z3DK AND YAZE_Z3DK_FOUND AND TARGET yaze::z3dk)
      target_link_libraries(${suite_name} PRIVATE yaze::z3dk)
      target_compile_definitions(${suite_name} PRIVATE YAZE_WITH_Z3DK=1)
    endif()

    if(layer STREQUAL "CLI" AND WIN32 AND MSVC AND YAZE_WITH_GRPC AND YAZE_PROTOBUF_WHOLEARCHIVE_TARGETS)
      foreach(_yaze_proto_target IN LISTS YAZE_PROTOBUF_WHOLEARCHIVE_TARGETS)
        if(TARGET ${_yaze_proto_target})
          get_target_property(_target_type ${_yaze_proto_target} TYPE)
          if(_target_type MATCHES ".*_LIBRARY")
            target_link_options(${suite_name} PRIVATE /WHOLEARCHIVE:$<TARGET_FILE:${_yaze_proto_target}>)
          endif()
        endif()
      endforeach()
    endif()

    if(WIN32)
      if(MSVC)
        target_link_options(${suite_name} PRIVATE /STACK:16777216)
      else()
        target_link_options(${suite_name} PRIVATE -Wl,--stack,16777216)
      endif()
    endif()
  endfunction()

  function(yaze_add_headless_test_suite suite_name label layer)
    yaze_add_headless_test_executable(${suite_name} ${layer} ${ARGN})
    if(NOT YAZE_TEST_PER_CASE AND DEFINED YAZE_TEST_SHARDS_${suite_name})
      yaze_add_test_shards(${suite_name} "${label}"
        ${YAZE_TEST_SHARDS_${suite_name}} "*")
      return()
    endif()
    include(GoogleTest)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.4")
      string(REPLACE ";" "\\;" _suite_labels "${label}")
    else()
      string(REPLACE ";" "\\\\;" _suite_labels "${label}")
    endif()
    set(_gtest_discover_args
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
      PROPERTIES LABELS "${_suite_labels}"
    )
    if(WIN32)
      list(APPEND _gtest_discover_args DISCOVERY_TIMEOUT 60)
    endif()
    gtest_discover_tests(${suite_name} ${_gtest_discover_args})
  endfunction()

  # Helper function to create and configure a test executable for a suite of tests.
  # This function adds the executable, links common dependencies, and registers
  # the tests with CTest (shards or per-case discovery, see above) under the
  # given labels.
  function(yaze_add_test_suite suite_name label is_gui_test)
    yaze_add_test_executable(${suite_name} ${is_gui_test} ${ARGN})

    set(_default_gtest_filter "*")
    if(suite_name STREQUAL "yaze_test_unit" OR
       suite_name STREQUAL "yaze_test_quick_unit_editor")
      # These two cases publish into an isolated Oracle source copy, require
      # an intervening build, and then reopen that build. They remain compiled
      # and directly runnable, but are not ROM-free stable or quick tests.
      set(_default_gtest_filter "*-OracleExpandedSourceAcceptance.*")
    endif()
    if(suite_name STREQUAL "yaze_test_unit")
      # Run these phases separately with YAZE_ORACLE_ACCEPTANCE_ROOT set:
      # 1. ctest -L oracle_source_publish --output-on-failure
      # 2. Build Roms/oos168x.sfc in that isolated Oracle source copy.
      # 3. ctest -L oracle_source_reopen --output-on-failure
      # The combined acceptance label alone does not perform step 2 and is
      # not an automated end-to-end run.
      foreach(_phase_case IN ITEMS
          "publish|ChangedPublishWritesOnlyTheEditedLine"
          "reopen|ReopenedBuiltBankContainsTheEditedLine")
        string(REPLACE "|" ";" _phase_case_parts "${_phase_case}")
        list(GET _phase_case_parts 0 _phase)
        list(GET _phase_case_parts 1 _case)
        set(_test "OracleExpandedSourceAcceptance.${_case}")
        add_test(NAME "${_test}" COMMAND $<TARGET_FILE:${suite_name}>
          "--gtest_filter=${_test}")
        set_tests_properties("${_test}" PROPERTIES
          LABELS "oracle_source_acceptance;oracle_source_${_phase};rom_dependent"
          WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
      endforeach()
    endif()

    if(NOT is_gui_test AND NOT YAZE_TEST_PER_CASE
       AND DEFINED YAZE_TEST_SHARDS_${suite_name})
      yaze_add_test_shards(${suite_name} "${label}"
        ${YAZE_TEST_SHARDS_${suite_name}} "${_default_gtest_filter}")
      return()
    endif()

    include(GoogleTest)
    # gtest_discover_tests forwards PROPERTIES through a post-build discovery
    # script as a semicolon-delimited list of tokens (prop/value pairs). If the
    # LABELS value contains semicolons (multiple labels), it must be escaped so
    # it stays a single token when forwarded, otherwise it turns into two extra
    # tokens and breaks the prop/value pairing (and ctest won't be able to
    # filter by the missing labels).
    #
    # CMake 4.4 bracket-quotes each PROPERTIES argument before generating the
    # discovery script, removing one of the list-expansion boundaries present
    # in older GoogleTest.cmake versions. Older versions therefore need two
    # escape levels while 4.4+ needs one. In both cases the generated test must
    # receive LABELS "stable;unit", not separate property tokens or one literal
    # "stable\;unit" label.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.4")
      string(REPLACE ";" "\\;" _suite_labels "${label}")
    else()
      string(REPLACE ";" "\\\\;" _suite_labels "${label}")
    endif()
    # Avoid duplicate CTest names across multiple suites that compile the same
    # gtest sources (e.g. quick vs stable). Only the quick suites need a prefix.
    set(_test_prefix "")
    if(label MATCHES "(^|;)quick(;|$)")
      set(_test_prefix "${suite_name}::")
    endif()
    if(WIN32)
      set(_gtest_discover_args
        TEST_FILTER "${_default_gtest_filter}"
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        DISCOVERY_TIMEOUT 60
        PROPERTIES LABELS "${_suite_labels}"
      )
      if(NOT "${_test_prefix}" STREQUAL "")
        list(APPEND _gtest_discover_args TEST_PREFIX "${_test_prefix}")
      endif()
      gtest_discover_tests(${suite_name} ${_gtest_discover_args})
    else()
      set(_gtest_discover_args
        TEST_FILTER "${_default_gtest_filter}"
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        PROPERTIES LABELS "${_suite_labels}"
      )
      if(NOT "${_test_prefix}" STREQUAL "")
        list(APPEND _gtest_discover_args TEST_PREFIX "${_test_prefix}")
      endif()
      gtest_discover_tests(${suite_name} ${_gtest_discover_args})
    endif()
  endfunction()

  # Shared quick subsets are declared once and reused by the stable suites.
  # Keep the conditional Asar extension beside the quick registrations below;
  # stable owns its Asar sources through its existing conditional block.
  set(QUICK_UNIT_CORE_TEST_SOURCES
    unit/core/hack_manifest_test.cc
    unit/core/manifest_write_policy_test.cc
    unit/core/compiled_build_receipt_test.cc
    unit/core/custom_gfx_manifest_test.cc
    unit/core/custom_gfx_wall_kit_test.cc
    unit/core/trade_chain_manifest_test.cc
    unit/core/gfx_sheet_policy_adapter_test.cc
    unit/core/gfx_sheet_source_test.cc
    unit/core/oracle_progression_test.cc
    unit/core/oracle_progression_loader_test.cc
    unit/core/oracle_apothecary_index_test.cc
    unit/core/story_event_graph_test.cc
    unit/core/project_bundle_test.cc
    unit/core/project_native_import_test.cc
    unit/core/terrain_catalog_test.cc
    unit/core/lyra_terrain_document_test.cc
    unit/editor/lyra_terrain_canvas_test.cc
    unit/core/palette_catalog_test.cc
    unit/core/sheet_associations_test.cc
    unit/core/project_paths_test.cc
    unit/core/project_bundle_path_test.cc
    unit/core/source_artifact_publisher_test.cc
    unit/core/native_save_receipt_test.cc
    unit/core/proposal_queue_test.cc
    unit/core/proposal_workspace_test.cc
    unit/core/canvas_annotation_test.cc
    unit/core/build_run_acceptance_admission_test.cc
    unit/editor/proposal_workspace_save_test.cc
    unit/rom/private_rom_diff_test.cc
    unit/rom/rom_diff_test.cc
    unit/rom/write_fence_test.cc
    unit/rom/planned_writes_test.cc
    unit/rom/private_lyra_reservation_test.cc
    unit/emu/emulator_test.cc
    unit/emu/cpu_flags_test.cc
    unit/emu/underworld_tile_type_replay_test.cc
    unit/emu/snes_io_reset_test.cc
    unit/emu/mesen_socket_client_test.cc
    unit/gfx/sheet_role_palette_table_test.cc
    unit/gfx/arena_retirement_test.cc
    unit/gfx/bitmap_color_test.cc
    unit/gui/canvas_context_menu_role_test.cc
    unit/gui/item_context_menu_test.cc
    unit/zelda3/resource_labels_test.cc
    unit/zelda3/entrance_names_issue_305_test.cc
    unit/zelda3/sprite_render_preview_test.cc
    unit/zelda3/sprite_preview_export_test.cc
    unit/zelda3/sprite_catalog_test.cc
    unit/zelda3/sprite_directory_test.cc
    unit/zelda3/sprite_tier123a_test.cc
    unit/zelda3/dungeon/dungeon_stream_allocator_test.cc
    unit/zelda3/dungeon/room_header_allocator_test.cc
    unit/zelda3/dungeon/dungeon_room_layout_test.cc
    unit/cli/dungeon_spawn_report_commands_test.cc
    unit/cli/dungeon_stream_plan_commands_test.cc
    unit/cli/message_commands_policy_test.cc
    unit/cli/message_doctor_width_test.cc
    unit/cli/oracle_doctor_test.cc
  )
  set(QUICK_UNIT_EDITOR_TEST_SOURCES
    unit/editor/dungeon_editor_v2_rom_safety_test.cc
    unit/editor/assembly_editor_symbol_jump_test.cc
    unit/editor/sprite_directory_view_test.cc
    unit/editor/editor_activator_test.cc
    unit/editor/story_event_graph_navigation_test.cc
    unit/editor/message/message_charmap_test.cc
    unit/editor/message/message_comparison_test.cc
    unit/editor/message/message_list_query_test.cc
    unit/editor/message/message_review_test.cc
    unit/editor/message/message_editor_clipboard_test.cc
    unit/editor/message/message_context_index_test.cc
    unit/editor/message/message_expanded_write_test.cc
    unit/editor/message/message_source_publish_guard_test.cc
    unit/editor/message/message_source_sync_test.cc
    unit/editor/undo_manager_test.cc
    unit/editor/background_command_task_test.cc
    unit/editor/content_registry_workflow_history_test.cc
    unit/editor/command_palette_workflow_test.cc
    unit/editor/command_palette_search_test.cc
    unit/editor/dungeon_undo_actions_test.cc
    unit/editor/dungeon_room_edit_test.cc
    unit/editor/dungeon_selection_edit_test.cc
    unit/editor/dungeon_connection_edit_test.cc
    unit/editor/dungeon_room_transfer_test.cc
    unit/editor/dungeon_selection_edits_lifecycle_test.cc
    unit/editor/dungeon_connection_edits_lifecycle_test.cc
    unit/editor/dungeon_room_transfer_lifecycle_test.cc
    unit/editor/dungeon_room_metadata_ui_test.cc
    unit/editor/dungeon_room_edits_lifecycle_test.cc
    unit/editor/dungeon_chest_editor_test.cc
    unit/editor/dungeon_connection_editor_test.cc
    unit/editor/dungeon_room_document_file_test.cc
    unit/editor/dungeon_room_transfer_editor_test.cc
    unit/editor/dungeon_wall_kit_studio_panel_test.cc
    unit/editor/editor_registry_test.cc
    unit/editor/sidebar_sort_test.cc
    unit/editor/activity_bar_actions_registry_test.cc
    unit/editor/theme_persistence_test.cc
    unit/editor/settings_panel_test.cc
    unit/editor/shortcut_arbitration_test.cc
    unit/editor/theme_style_snapshot_test.cc
    unit/editor/ui_snapshot_plan_test.cc
    unit/editor/theme_generator_test.cc
    unit/editor/overworld_entity_marker_color_test.cc
    unit/editor/tail_map_entity_status_test.cc
    unit/zelda3/dungeon/room_mechanic_read_test.cc
    unit/editor/overworld_entity_renderer_test.cc
    unit/editor/overworld_flight_path_editor_test.cc
    unit/editor/fly_location_layer_test.cc
    unit/editor/panel_admission_test.cc
    unit/editor/editor_manager_test.cc
    unit/editor/session_restore_test.cc
    unit/editor/ui_coordinator_workflow_test.cc
    unit/editor/welcome_screen_test.cc
    unit/editor/proposal_preview_test.cc
    unit/editor/editor_manager_project_actions_test.cc
    unit/editor/build_log_view_model_test.cc
    unit/editor/project_build_workflow_state_test.cc
    unit/editor/project_playtest_preset_test.cc
    unit/editor/popup_manager_test.cc
    unit/editor/project_open_resilience_test.cc
    unit/editor/cutscene_camera_panel_test.cc
    unit/editor/collision_source_pairing_test.cc
    unit/editor/editor_manager_rom_write_policy_test.cc
    unit/editor/menu_orchestrator_helpers_test.cc
    unit/editor/editor_manager_write_conflict_test.cc
    unit/editor/editor_manager_oracle_rom_safety_test.cc
    unit/editor/editor_set_test.cc
    unit/editor/paint_util_test.cc
    unit/editor/dungeon_layout_defaults_test.cc
    unit/editor/dungeon_selection_snapshot_test.cc
    unit/editor/dungeon_render_context_camera_test.cc
    unit/editor/room_matrix_playtest_test.cc
    unit/editor/dungeon_canvas_viewer_navigation_test.cc
    unit/editor/dungeon_editor_palette_refresh_test.cc
    unit/editor/dungeon_palette_source_test.cc
    unit/editor/dungeon_object_selector_palette_test.cc
    unit/editor/room_graphics_content_test.cc
    unit/editor/dungeon_workbench_toolbar_test.cc
    unit/editor/dungeon_workbench_content_test.cc
    unit/editor/editor_frame_test.cc
    unit/editor/room_matrix_content_test.cc
    unit/editor/object_tile_editor_panel_test.cc
    unit/editor/object_coverage_panel_test.cc
    unit/editor/dungeon_proposal_overlay_test.cc
    unit/editor/dungeon_proposal_markup_test.cc
    unit/editor/room_state_preview_test.cc
    unit/editor/minecart_track_source_test.cc
    unit/editor/minecart_track_editor_panel_test.cc
    unit/editor/minecart_collision_tool_test.cc
    unit/editor/minecart_node_placement_test.cc
    unit/editor/minecart_rail_editing_test.cc
    unit/editor/minecart_palette_workflow_test.cc
    unit/editor/project_manager_validator_test.cc
    unit/editor/tile_painting_manager_test.cc
    unit/editor/live_proposal_test.cc
    unit/editor/play_session_test.cc
    unit/editor/play_catalog_test.cc
    unit/editor/review_board_test.cc
    unit/editor/oracle_planning_board_test.cc
    unit/zelda3/overworld_graphics_preview_test.cc
    unit/editor/project_graphics_source_test.cc
    unit/editor/project_graphics_import_test.cc
    unit/editor/project_graphics_import_command_test.cc
    unit/editor/project_graphics_import_save_test.cc
    unit/editor/project_graphics_import_workflow_test.cc
    unit/editor/overworld_undo_actions_test.cc
    unit/editor/tile16_document_history_test.cc
    unit/editor/tile16_slot_index_test.cc
    unit/editor/tile16_editor_shortcuts_test.cc
    unit/editor/overworld_canvas_layout_test.cc
    unit/editor/canvas_navigation_manager_test.cc
    unit/editor/map_refresh_coordinator_test.cc
    unit/editor/overworld_sheet_preview_test.cc
    unit/editor/overworld_map_metadata_test.cc
    unit/editor/overworld_sprite_table_test.cc
    unit/editor/overworld_property_edit_test.cc
    unit/editor/gfx_group_editor_render_test.cc
    unit/editor/sheet_png_transfer_test.cc
    unit/editor/sheet_image_import_test.cc
    unit/editor/art_stamp_slicer_test.cc
    unit/editor/palette_preset_library_test.cc
    unit/editor/pixel_clipboard_test.cc
    unit/editor/graphics_sheet_sync_test.cc
    unit/editor/catalog_tile_transfer_test.cc
    unit/editor/catalog_palette_preview_test.cc
    unit/editor/catalog_tile_browser_test.cc
    unit/editor/catalog_object_transfer_test.cc
    unit/editor/catalog_bundled_assets_test.cc
    unit/editor/catalog_gbc_collection_test.cc
    unit/editor/pixel_index_command_test.cc
    unit/editor/color_id_permutation_test.cc
    unit/editor/graphics_scratch_asset_test.cc
    unit/editor/scratch_bin_roundtrip_test.cc
    unit/editor/scratch_sprite_preview_test.cc
    unit/editor/scratch_workspace_test.cc
    unit/editor/shape_presets_test.cc
    unit/editor/graphics_usage_preview_test.cc
    unit/editor/trade_chain_panel_test.cc
    unit/editor/overworld_graphics_context_test.cc
    unit/editor/sprite_graphics_context_test.cc
    unit/editor/screen_graphics_context_test.cc
    unit/editor/palette_controls_panel_layout_test.cc
    unit/editor/palette_catalog_session_test.cc
    unit/editor/sprite_editor_preview_test.cc
    unit/editor/memory_editor_compare_test.cc
    unit/editor/sprite_authoring_test.cc
    unit/editor/sprite_behavior_test.cc
    unit/editor/sprite_catalog_session_test.cc
    unit/gui/property_inspector_test.cc
    unit/gui/empty_state_test.cc
    unit/gui/resize_handles_test.cc
    unit/gui/font_picker_test.cc
    unit/gui/font_roles_test.cc
    unit/gui/theme_contrast_test.cc
    unit/gui/icon_browser_test.cc
    unit/gui/style_guard_scopes_test.cc
    unit/gui/centered_icon_button_test.cc
    unit/gui/draw_sampling_test.cc
    unit/editor/layout/dock_tree_test.cc
    unit/editor/layout/dock_tree_json_test.cc
    unit/editor/layout/dock_tree_renderer_test.cc
    unit/editor/layout/dock_tree_hit_test_test.cc
    unit/editor/layout/drop_zone_suggester_test.cc
    unit/editor/layout/layout_manager_dock_tree_test.cc
    unit/editor/layout/layout_manager_b2_test.cc
    unit/editor/layout/panel_palette_test.cc
    unit/editor/layout/tree_undo_stack_test.cc
    unit/editor/layout/layout_designer_panel_replace_tree_test.cc
    unit/editor/user_settings_named_layouts_test.cc
    unit/editor/user_settings_test_isolation_test.cc
    unit/editor/user_settings_load_validation_test.cc
    unit/editor/user_settings_layout_defaults_test.cc
    unit/editor/emulator_runtime_policy_test.cc
    unit/editor/overworld_map_status_test.cc
    unit/cli/dungeon_object_validate_test.cc
    unit/cli/dungeon_collision_json_commands_test.cc
    unit/cli/dungeon_render_commands_test.cc
    unit/cli/annotation_commands_test.cc
    unit/cli/dungeon_wall_profile_commands_test.cc
    unit/cli/dungeon_door_stamp_audit_commands_test.cc
    unit/cli/dungeon_edit_commands_test.cc
    unit/cli/dungeon_track_collision_commands_test.cc
    unit/cli/editor_completion_command_handlers_test.cc
    unit/zelda3/dungeon/room_state_manifest_test.cc
    unit/zelda3/dungeon/water_fill_zone_test.cc
    unit/zelda3/dungeon/custom_collision_reserved_region_test.cc
    unit/zelda3/dungeon/custom_collision_json_test.cc
    unit/zelda3/dungeon/oracle_rom_safety_preflight_test.cc
    unit/zelda3/dungeon/save_all_collision_rom_presence_test.cc
    unit/zelda3/dungeon/room_water_fill_state_test.cc
    unit/zelda3/dungeon/dungeon_rom_addresses_guardrail_test.cc
    unit/zelda3/dungeon/chest_edit_test.cc
    unit/zelda3/dungeon/room_object_set_id_test.cc
    unit/zelda3/dungeon/dungeon_limits_test.cc
    unit/zelda3/dungeon/dungeon_block_codec_test.cc
    unit/zelda3/dungeon/dungeon_torch_codec_test.cc
    unit/zelda3/dungeon/dungeon_validator_test.cc
    unit/zelda3/dungeon/dungeon_object_editor_dirty_test.cc
    unit/zelda3/dungeon/object_layer_semantics_test.cc
    unit/zelda3/dungeon/draw_routine_bothbg_metadata_test.cc
    unit/zelda3/dungeon/room_graphics_palette_test.cc
    unit/zelda3/dungeon/room_graphics_sheet_override_test.cc
    unit/zelda3/dungeon/room_header_palette_test.cc
  )
  set(QUICK_INTEGRATION_TEST_SOURCES
    integration/zelda3/dungeon_save_region_test.cc
  )

  # --- Stable Test Suites (Valid Contracts) ---
  # Note: stable tests are split into unit + integration so you can run:
  #   ctest --test-dir build/presets/mac-ai-fast -L unit
  #   ctest --test-dir build/presets/mac-ai-fast -L integration
  # without running everything (still included in `-L stable`).
  set(STABLE_UNIT_TEST_SOURCES
    # Unit Tests
    unit/core/hex_test.cc
    unit/core/graphics_sheet_labels_test.cc
    unit/core/oracle_menu_registry_test.cc
    unit/core/story_event_graph_query_test.cc
    unit/core/rom_hash_test.cc
    unit/rom/lyra_layout_descriptor_test.cc
    unit/rom/lyra_old_table_audit_test.cc
    unit/rom/native_overworld_authoring_metadata_test.cc
    unit/rom/native_overworld_endpoint_save_test.cc
    unit/rom/native_overworld_endpoint_session_test.cc
    unit/rom/native_overworld_placement_save_test.cc
    unit/core/oracle_rom_fixture_test.cc
    unit/core/project_file_passthrough_test.cc
    unit/core/project_editor_lock_test.cc
    unit/core/project_workspace_test.cc
    unit/service/project_asset_watcher_test.cc
    unit/core/local_update_channel_test.cc
    unit/core/project_atlas_settings_test.cc
    unit/core/planning_ops_index_test.cc
    unit/core/project_plan_test.cc
    unit/core/project_plan_agent_test.cc
    unit/editor/planning_editor_test.cc
    unit/editor/planning_popout_parity_test.cc
    unit/editor/agent_desk_panel_test.cc
    unit/util/lru_cache_test.cc
    unit/util/bps_test.cc
    unit/util/indexed_png_test.cc
    unit/util/i18n_test.cc
    unit/util/file_util_test.cc
    unit/util/hex_test.cc
    unit/util/log_test.cc
    unit/util/crash_handler_test.cc
    unit/util/ui_thread_queue_test.cc
    unit/util/flag_test.cc
    unit/deps/dependency_smoke_test.cc
    unit/cli/resource_catalog_test.cc
    unit/cli/tile16_proposal_generator_test.cc
    unit/cli/command_registry_test.cc
    unit/cli/cli_test.cc
    unit/cli/global_flags_test.cc
    unit/cli/subcommand_routes_test.cc
    unit/cli/usage_schema_test.cc
    unit/cli/rom_doctor_water_fill_test.cc
    unit/cli/overworld_doctor_tile16_test.cc
    unit/cli/overworld_allocation_commands_test.cc
    unit/cli/overworld_exit_camera_audit_test.cc
    unit/cli/overworld_grouping_preflight_commands_test.cc
    unit/cli/graphics_doctor_test.cc
    unit/cli/rom_header_size_test.cc
    unit/cli/overworld_agent_commands_test.cc
    unit/cli/overworld_preview_pack_commands_test.cc
    unit/cli/kit_page_import_commands_test.cc
    unit/cli/overworld_tile_commands_test.cc
    unit/cli/overworld_tile16_catalog_commands_test.cc
    unit/cli/overworld_tile16_refs_test.cc
    unit/cli/overworld_tile16_inventory_commands_test.cc
    unit/cli/overworld_tile16_reuse_audit_test.cc
    unit/cli/overworld_structure_audits_test.cc
    unit/cli/dungeon_sprite_audits_test.cc
    unit/cli/sprite_render_commands_test.cc
    unit/cli/overworld_copy_writer_commands_test.cc
    unit/cli/overworld_walk_commands_test.cc
    unit/cli/overworld_board_commands_test.cc
    unit/cli/terrain_catalog_command_test.cc
    unit/cli/rom_write_commands_test.cc
    unit/cli/dungeon_room_destination_high_byte_test.cc
    unit/cli/dungeon_find_commands_test.cc
    unit/cli/dungeon_room_diff_commands_test.cc
    unit/cli/overworld_map_diff_commands_test.cc
    unit/cli/progression_commands_test.cc
    unit/cli/dungeon_room_census_commands_test.cc
    unit/cli/dungeon_graph_links_test.cc
    unit/cli/atlas_render_commands_test.cc
    unit/cli/playtest_report_commands_test.cc
    unit/cli/dungeon_expanded_commands_test.cc
    unit/cli/dungeon_minecart_audit_test.cc
    unit/cli/dungeon_oracle_preflight_test.cc
    unit/cli/dungeon_map_commands_test.cc
    unit/cli/oracle_smoke_check_test.cc
    unit/cli/oracle_alloc_commands_test.cc
    unit/cli/oracle_menu_commands_test.cc
    unit/cli/palette_commands_test.cc
    unit/cli/project_bundle_verify_test.cc
    unit/cli/project_plan_commands_test.cc
    unit/cli/planning_review_commands_test.cc
    unit/cli/project_bundle_archive_test.cc
    unit/rom/rom_test.cc
    unit/rom/rom_copier_header_test.cc
    unit/rom/fresh_rom_fixture_output_test.cc
    unit/emu/input_backend_test.cc
    unit/emu/step_controller_test.cc
    unit/emu/spc700_reset_test.cc
    unit/emu/apu_dsp_test.cc
    unit/emu/apu_ipl_handshake_test.cc
    unit/emu/disassembler_test.cc
    unit/emu/memory_rom_mapping_test.cc
    unit/diggable_tiles_test.cc
    unit/core/asm_patch_test.cc
    unit/core/tail_expansion_guard_test.cc
    unit/gfx/snes_tile_test.cc
    unit/gfx/compression_test.cc
    unit/gfx/hyrule_magic_compress_test.cc
    unit/gfx/snes_palette_test.cc
    unit/gfx/usdasm_palette_loading_test.cc
    unit/gfx/bpp_conversion_test.cc
    unit/gfx/zspr_loader_test.cc
    unit/cli/graphics_context_command_test.cc
    unit/palette_json_test.cc
    unit/snes_color_test.cc
    unit/gui/tile_selector_widget_test.cc
    unit/gui/widget_registry_test.cc
    unit/gui/canvas_automation_api_test.cc
    unit/gui/canvas_coordinate_sync_test.cc
    unit/gui/canvas_zoom_anchor_test.cc
    unit/gui/window_clamp_test.cc
    unit/gui/table_helpers_test.cc
    unit/gui/viewport_layout_state_test.cc
    unit/gui/panel_window_test.cc
    unit/gui/animator_test.cc
    unit/gui/imgui_diagnostics_test.cc
    unit/editor/message/message_data_test.cc
    unit/editor/message/message_id_resolver_test.cc
    unit/editor/oracle_validation_view_model_test.cc
    unit/editor/hack_workflow_backend_factory_test.cc
    unit/editor/rom_file_manager_test.cc
    unit/editor/panel_system_test.cc
    unit/editor/workspace_window_manager_policy_test.cc
    unit/editor/workspace_floating_window_test.cc
    unit/editor/workflow_activity_widgets_test.cc
    unit/editor/layout_manager_persistence_test.cc
    unit/editor/chrome_layout_solver_test.cc
    unit/editor/right_drawer_manager_test.cc
    unit/editor/status_bar_context_test.cc
    unit/editor/ui_area_annotator_test.cc
    unit/editor/sprite_editor_undo_test.cc
    unit/editor/sprite_spriteset_preview_test.cc
    unit/zelda3/dungeon_map_serialization_test.cc
    unit/zelda3/dungeon_map_labels_test.cc
    unit/editor/screen_editor_undo_test.cc
    unit/editor/dashboard_panel_test.cc
    unit/editor/authoring_save_workflow_test.cc
    unit/editor/oracle_chest_recovery_save_test.cc
    unit/editor/oracle_hack_workflow_backend_test.cc
    unit/editor/dungeon_canvas_transform_test.cc
    unit/editor/map_properties_context_menu_test.cc
    unit/editor/overworld_tile16_reference_sidebar_test.cc
    unit/editor/overworld_diagnostics_test.cc
    unit/editor/overworld_ui_ux_test.cc
    unit/editor/layout_presets_test.cc
    unit/editor/graphics_editor_window_ids_test.cc
    unit/editor/graphics_editor_safety_test.cc
    unit/editor/editor_control_schema_test.cc
    unit/editor/sprite_editor_safety_test.cc
    unit/editor/graphics_usage_palette_test.cc
    unit/editor/graphics_workspace_layout_test.cc
    unit/editor/gfx_group_workspace_state_test.cc
    unit/editor/shortcut_manager_test.cc
    unit/editor/shortcut_group_test.cc
    unit/editor/shortcut_configurator_test.cc
    unit/editor/window_sidebar_test.cc
    unit/editor/dungeon_issue_report_storage_test.cc
    unit/editor/ui_friction_report_test.cc
    unit/editor/object_coverage_model_test.cc
    unit/editor/dungeon_usage_tracker_test.cc
    unit/editor/dungeon_entrance_edit_policy_test.cc
    unit/editor/zscream_parity_test.cc
    unit/editor/crumble_floor_test.cc
    unit/editor/canvas_annotation_tool_test.cc
    unit/editor/dungeon_overlay_controls_test.cc
    unit/editor/toast_dedup_test.cc
    unit/editor/feature_hint_manager_test.cc
    unit/editor/tile16_editor_action_state_test.cc
    unit/editor/tile8_source_interaction_test.cc
    unit/editor/overworld_item_operations_test.cc
    unit/editor/overworld_editor_state_test.cc
    unit/editor/project_management_panel_capabilities_test.cc
    unit/zelda3/overworld_sprite_io_test.cc
    unit/zelda3/overworld_terrain_io_test.cc
    unit/zelda3/overworld_collision_audit_test.cc
    unit/zelda3/project_graphics_asset_catalog_test.cc
    unit/core/project_capability_profile_test.cc
    unit/zelda3/overworld_flight_path_test.cc
    unit/zelda3/attract_scene_edit_test.cc
    unit/zelda3/attract_scene_test.cc
    unit/zelda3/cutscene_shot_test.cc
    unit/zelda3/gfx_group_persistence_test.cc
    unit/zelda3/gfx_sheet_inventory_test.cc
    unit/zelda3/menu_tilemap_test.cc
    unit/zelda3/gfx_sheet_png_test.cc
    unit/zelda3/gfx_sheet_storage_test.cc
    unit/zelda3/graphics_sheet_store_test.cc
    unit/zelda3/oracle_gfx_sheet_table_test.cc
    unit/zelda3/graphics_sheet_revision_refresh_test.cc
    unit/zelda3/sprite_sheet_slots_test.cc
    unit/zelda3/overworld_test.cc
    unit/zelda3/overworld_event_overlay_test.cc
    unit/zelda3/fly_locations_test.cc
    unit/zelda3/overworld_regression_test.cc
    unit/zelda3/overworld_build_rom_test.cc
    unit/zelda3/overworld_area_render_test.cc
    unit/zelda3/overworld_default_gfx_group_test.cc
    unit/zelda3/overworld_version_helper_test.cc
    unit/zelda3/overworld_layout_test.cc
    unit/zelda3/expanded_tables_layout_test.cc
    unit/zelda3/zscream_custom_layout_test.cc
    unit/zelda3/overworld_allocation_test.cc
    unit/zelda3/overworld_grouping_preflight_test.cc
    unit/zelda3/special_entrance_inspector_test.cc
    unit/zelda3/zelda3_version_test.cc
    unit/zelda3/overworld_tile16_bank_and_inventory_test.cc
    unit/zelda3/tile16_metadata_test.cc
    unit/zelda3/tile16_stamp_test.cc
    unit/zelda3/tile16_renderer_test.cc
    unit/zelda3/tile16_usage_index_test.cc
    unit/zelda3/tile16_reuse_analyzer_test.cc
    unit/zelda3/tile_abstraction_catalog_test.cc
    unit/zelda3/tile_connection_graph_test.cc
    unit/zelda3/object_parser_test.cc
    unit/zelda3/object_parser_structs_test.cc
    unit/zelda3/sprite_builder_test.cc
    unit/zelda3/sprite_value_init_test.cc
    unit/zelda3/music_parser_test.cc
    unit/zelda3/dungeon_component_unit_test.cc
    unit/zelda3/dungeon/draw_routine_symbology_test.cc
    unit/zelda3/dungeon/draw_routine_registry_ids_test.cc
    unit/zelda3/dungeon/game_tilemap_comparison_test.cc
    unit/zelda3/dungeon/room_default_entrance_test.cc
    unit/zelda3/dungeon/abyss_gbc_style_test.cc
    unit/zelda3/dungeon/room_collision_test.cc
    unit/zelda3/dungeon/room_layer_registers_test.cc
    unit/zelda3/dungeon/room_limit_regression_test.cc
    unit/zelda3/dungeon/door_position_test.cc
    unit/zelda3/dungeon/expanded_entity_catalog_test.cc
    unit/zelda3/dungeon/room_object_encoding_test.cc
    unit/zelda3/custom_object_test.cc
    unit/zelda3/custom_object_authoring_test.cc
    unit/zelda3/dungeon/dungeon_room_diagnostics_test.cc
    unit/zelda3/dungeon/dungeon_wall_kit_gallery_test.cc
    unit/zelda3/dungeon/wall_composer_test.cc
    unit/zelda3/dungeon/pit_platform_test.cc
    unit/zelda3/dungeon/dungeon_wall_kit_metadata_test.cc
    unit/zelda3/dungeon/project_wall_kit_resolver_test.cc
    unit/zelda3/graphics_kit_index_test.cc
    unit/zelda3/dungeon_wall_profile_test.cc
    unit/zelda3/dungeon/dungeon_tile_patterns_test.cc
    unit/zelda3/dungeon/room_manipulation_test.cc
    unit/zelda3/dungeon/pot_item_position_test.cc
    unit/zelda3/dungeon/dungeon_save_test.cc
    unit/zelda3/dungeon/dungeon_editor_system_test.cc
    unit/zelda3/dungeon_stream_auto_relocation_test.cc
    unit/zelda3/dungeon/room_census_test.cc
    unit/zelda3/atlas/atlas_annotations_test.cc
    unit/zelda3/atlas/dungeon_atlas_synthetic_test.cc
    unit/zelda3/playtest/playtest_report_test.cc
    unit/zelda3/atlas/dungeon_atlas_oracle_golden_test.cc
    unit/zelda3/dungeon/room_census_oracle_rom_test.cc
    unit/zelda3/dungeon/sprite_relocation_test.cc
    unit/zelda3/dungeon/bpp_conversion_test.cc
    unit/zelda3/dungeon/dimension_cross_validation_test.cc
    unit/zelda3/dungeon/dimension_service_test.cc
    unit/zelda3/dungeon/object_dimensions_test.cc
    unit/zelda3/dungeon/object_geometry_test.cc
    unit/zelda3/dungeon/dungeon_design_audit_test.cc
    unit/zelda3/dungeon_fun_metrics_test.cc
    unit/zelda3/dungeon/dungeon_path_audit_test.cc
    unit/zelda3/dungeon/minecart_audit_test.cc
    unit/zelda3/dungeon/minecart_route_model_test.cc
    unit/zelda3/dungeon/custom_collision_bank_compaction_test.cc
    unit/zelda3/dungeon/track_collision_generator_test.cc
    unit/zelda3/dungeon/room_layer_manager_test.cc
    unit/zelda3/dungeon/draw_routine_mapping_test.cc
    unit/zelda3/dungeon/object_drawing_comprehensive_test.cc
    unit/zelda3/dungeon/object_tile_editor_test.cc
    unit/zelda3/dungeon/object_drawer_registry_replay_test.cc
    unit/zelda3/dungeon/object_draw_code_test.cc
    unit/zelda3/dungeon/game_parity_gate_test.cc
    unit/zelda3/dungeon/custom_object_room_render_test.cc
    unit/zelda3/dungeon/room_object_rom_parity_test.cc
    unit/dungeon_object_drawer_test.cc
    unit/object_selection_test.cc
    unit/editor/tile_object_handler_test.cc
    unit/editor/sprite_door_handler_test.cc
    unit/editor/interaction_coordinator_test.cc
    unit/zelda3/overworld_entrance_door_test.cc
    # Platform Tests
    platform/sdl3_audio_backend_test.cc
    platform/window_backend_test.cc
    platform/wasm_async_guard_test.cc
    platform/native_menu_bridge_test.cc
    ../src/app/platform/native_menu_bridge.cc
    ../src/cli/service/resources/resource_catalog.cc
    cli/service/resources/command_context_test.cc
    cli/service/resources/command_handler_test.cc
  )
  set(STABLE_INTEGRATION_TEST_SOURCES
    # Integration Tests
    integration/asar_integration_test.cc
    integration/dungeon_editor_test.cc
    integration/dungeon_editor_v2_test.cc
    integration/overworld_editor_test.cc
    integration/editor/tile16_editor_test.cc
    integration/zelda3/overworld_integration_test.cc
    integration/zelda3/dungeon_editor_system_integration_test.cc
    integration/zelda3/room_integration_test.cc
    integration/zelda3/dungeon_object_inventory_rom_test.cc
    integration/zelda3/dungeon_game_tilemap_parity_test.cc
    integration/zelda3/dungeon_game_state_parity_test.cc
    integration/zelda3/room_default_entrance_rom_test.cc
    integration/zelda3/object_draw_code_rom_test.cc
    integration/zelda3/dungeon_edit_save_fixture_test.cc
    integration/zelda3/dungeon/pit_damage_table_test.cc
    integration/zelda3/dungeon_pot_repack_oos_integration_test.cc
    integration/zelda3/dungeon_object_rendering_tests.cc
    # NOTE: dungeon_object_rom_validation_test.cc is intentionally NOT listed
    # here. It is registered exclusively into yaze_test_rom_dependent below
    # because every test in the file gates on TestRomManager::GetTestRomPath()
    # in SetUp() and skips without a vanilla ROM. Linking it into
    # yaze_test_integration as well caused two specific tests
    # (DrawRoutineMapping_AllType1ObjectsHaveRoutines, ObjectDimensions_
    # MatchesROMTileCount) to segfault/abort under that binary's static-init
    # order while passing cleanly from yaze_test_rom_dependent. Single
    # registration keeps the ROM-backed signal trustworthy.
    integration/zelda3/dungeon_room_render_parity_test.cc
    integration/zelda3/dungeon_room_regression_fixtures_test.cc
    integration/zelda3/dungeon_palette_test.cc
    integration/zelda3/dungeon_staircase_slot_parity_test.cc
    integration/zelda3/minecart_audit_integration_test.cc
    integration/zelda3/oracle_workflow_integration_test.cc
    integration/zelda3/oracle_smoke_check_integration_test.cc
    integration/zelda3/message_test.cc
    integration/palette_manager_test.cc
    integration/object_selection_integration_test.cc
    integration/interaction_delegation_test.cc
  )
  # The emulator screenshot test pulls in app/service/emulator_service_impl.h,
  # which needs the gRPC headers. Registering it unconditionally breaks
  # presets built without them.
  if(YAZE_ENABLE_REMOTE_AUTOMATION AND YAZE_ENABLE_GRPC)
    list(APPEND STABLE_UNIT_TEST_SOURCES
      unit/emu/emulator_service_screenshot_test.cc
    )
  endif()

  if(YAZE_ENABLE_AGENT_CLI OR YAZE_BUILD_TESTS)
    list(APPEND STABLE_UNIT_TEST_SOURCES
      unit/cli/cli_harness_service_test.cc
      unit/cli/openai_compatible_client_test.cc
      unit/cli/agent_backend_registry_test.cc
      unit/cli/http_api_handlers_test.cc
      unit/cli/api_handlers_test.cc
      unit/tools/project_graph_tool_test.cc
    )
  else()
    message(STATUS "Skipping agent CLI/tool tests (YAZE_ENABLE_AGENT_CLI=OFF)")
  endif()

  if(YAZE_ENABLE_ASAR)
    list(APPEND STABLE_UNIT_TEST_SOURCES
      unit/core/asar_wrapper_test.cc
      unit/core/asar_compiler_test.cc
    )
  else()
    message(STATUS "Skipping Asar-dependent tests (YAZE_ENABLE_ASAR=OFF)")
  endif()

  if(YAZE_ENABLE_Z3DK AND YAZE_Z3DK_FOUND)
    list(APPEND STABLE_UNIT_TEST_SOURCES
      unit/core/z3dk_smoke_test.cc
      unit/core/z3dk_wrapper_test.cc
      unit/core/z3dk_lint_test.cc
    )
    list(APPEND STABLE_INTEGRATION_TEST_SOURCES
      integration/z3dk_patch_manager_integration_test.cc
    )

    # Regression: cmake/dependencies/z3dk.cmake must FATAL_ERROR when
    # YAZE_ENABLE_Z3DK=ON and no z3dk source tree is reachable. If that
    # guard gets weakened to a warning, mac-ai-z3dk builds would silently
    # ship with no assembler backend. This test spawns a child cmake
    # configure against a fixture project with Z3DK_SRC_DIR pointed at a
    # non-existent path and asserts both non-zero exit and the expected
    # error message.
    # Use the legacy (positional) add_test form: it does not emit the
    # Ninja Multi-Config if(CTEST_CONFIGURATION_TYPE ...) guard that the
    # NAME form does. This test invokes a config-independent cmake -P
    # script, so we want it to show up in `ctest --preset mac-ai-z3dk-unit`
    # without needing -C Debug on every invocation.
    add_test(Z3dkMissingCheckoutFailsFast
      "${CMAKE_COMMAND}"
      "-DYAZE_ROOT=${CMAKE_SOURCE_DIR}"
      "-DFIXTURE_BIN_DIR=${CMAKE_BINARY_DIR}/_z3dk_missing_checkout_fixture"
      -P "${CMAKE_SOURCE_DIR}/test/cmake/z3dk_missing_checkout_driver.cmake"
    )
    set_tests_properties(Z3dkMissingCheckoutFailsFast PROPERTIES
      LABELS "stable;unit;cmake"
    )
  endif()

  if(YAZE_ENABLE_GRPC)
    list(APPEND STABLE_INTEGRATION_TEST_SOURCES
      integration/grpc_server_smoke_test.cc
      integration/imgui_test_harness_logic_test.cc
      integration/screenshot_utils_test.cc
    )
  else()
    message(STATUS "Skipping gRPC integration tests (YAZE_ENABLE_GRPC=OFF)")
  endif()

  list(APPEND STABLE_UNIT_TEST_SOURCES
    ${QUICK_UNIT_CORE_TEST_SOURCES}
    ${QUICK_UNIT_EDITOR_TEST_SOURCES}
  )
  list(APPEND STABLE_INTEGRATION_TEST_SOURCES ${QUICK_INTEGRATION_TEST_SOURCES})

  if(YAZE_PLATFORM_MACOS)
    list(APPEND STABLE_UNIT_TEST_SOURCES
      platform/mac_document_delegate_test.mm
      ../src/app/platform/mac_document_delegate.mm
    )
  endif()

  # Partition STABLE_UNIT_TEST_SOURCES across layered binaries so headless
  # core and CLI tests compile/link without yaze_editor, yaze_test_support, or
  # ImGuiTestEngine. yaze_test_unit keeps editor/GUI/emulator/platform tests
  # and depends on yaze_test_core + yaze_test_cli so `--target yaze_test_unit`
  # and `ctest -L ^unit$` continue to build and run 100% of unit tests.
  set(_YAZE_UNIT_EDITOR_LAYER_OVERRIDES
    unit/cli/dungeon_room_diff_commands_test.cc
    unit/cli/graphics_context_command_test.cc
    unit/core/project_capability_profile_test.cc
    unit/gfx/arena_retirement_test.cc
    unit/object_selection_test.cc
    unit/palette_json_test.cc
    unit/rom/lyra_layout_descriptor_test.cc
    unit/rom/native_overworld_endpoint_session_test.cc
    unit/rom/native_overworld_placement_save_test.cc
    unit/rom/private_lyra_reservation_test.cc
    unit/service/project_asset_watcher_test.cc
    unit/snes_color_test.cc
    unit/zelda3/dungeon/room_graphics_palette_test.cc
    unit/zelda3/dungeon_component_unit_test.cc
    unit/zelda3/dungeon_stream_auto_relocation_test.cc
    unit/zelda3/overworld_entrance_door_test.cc
    unit/zelda3/overworld_event_overlay_test.cc
    unit/zelda3/overworld_graphics_preview_test.cc
    unit/zelda3/overworld_sprite_io_test.cc
    unit/zelda3/sprite_tier123a_test.cc
  )
  set(_YAZE_UNIT_CLI_LAYER_OVERRIDES
    unit/core/tail_expansion_guard_test.cc
    unit/deps/dependency_smoke_test.cc
    unit/rom/lyra_old_table_audit_test.cc
    unit/tools/project_graph_tool_test.cc
    unit/zelda3/dungeon/custom_collision_bank_compaction_test.cc
    unit/zelda3/dungeon/dungeon_path_audit_test.cc
    unit/zelda3/dungeon/dungeon_room_layout_test.cc
    unit/zelda3/dungeon/oracle_rom_safety_preflight_test.cc
    unit/zelda3/dungeon/room_header_allocator_test.cc
    unit/zelda3/gfx_sheet_inventory_test.cc
    unit/zelda3/gfx_sheet_png_test.cc
    unit/zelda3/menu_tilemap_test.cc
  )

  set(STABLE_UNIT_CORE_TEST_SOURCES)
  set(STABLE_UNIT_CLI_TEST_SOURCES)
  set(STABLE_UNIT_EDITOR_TEST_SOURCES)
  foreach(_src IN LISTS STABLE_UNIT_TEST_SOURCES)
    if(_src IN_LIST _YAZE_UNIT_EDITOR_LAYER_OVERRIDES
       OR _src MATCHES "^(unit/editor/|unit/gui/|unit/emu/|platform/|\\.\\./src/)")
      list(APPEND STABLE_UNIT_EDITOR_TEST_SOURCES "${_src}")
    elseif(TARGET yaze_cli_core
           AND (_src IN_LIST _YAZE_UNIT_CLI_LAYER_OVERRIDES
                OR _src MATCHES "^(unit/cli/|cli/)"))
      list(APPEND STABLE_UNIT_CLI_TEST_SOURCES "${_src}")
    elseif(_src MATCHES "^(unit/util/|unit/rom/|unit/core/|unit/zelda3/|unit/gfx/|unit/diggable_tiles_test\\.cc$|unit/dungeon_object_drawer_test\\.cc$)")
      list(APPEND STABLE_UNIT_CORE_TEST_SOURCES "${_src}")
    else()
      list(APPEND STABLE_UNIT_EDITOR_TEST_SOURCES "${_src}")
    endif()
  endforeach()

  list(LENGTH STABLE_UNIT_TEST_SOURCES _total_unit_srcs)
  list(LENGTH STABLE_UNIT_CORE_TEST_SOURCES _core_unit_srcs)
  list(LENGTH STABLE_UNIT_CLI_TEST_SOURCES _cli_unit_srcs)
  list(LENGTH STABLE_UNIT_EDITOR_TEST_SOURCES _editor_unit_srcs)
  math(EXPR _partitioned_unit_srcs "${_core_unit_srcs} + ${_cli_unit_srcs} + ${_editor_unit_srcs}")
  if(NOT _partitioned_unit_srcs EQUAL _total_unit_srcs)
    message(FATAL_ERROR
      "Unit test layer partition mismatch: ${_partitioned_unit_srcs} != ${_total_unit_srcs}")
  endif()
  message(STATUS "Unit test layers: yaze_test_core=${_core_unit_srcs}, yaze_test_cli=${_cli_unit_srcs}, yaze_test_unit=${_editor_unit_srcs} (total=${_total_unit_srcs})")

  yaze_add_headless_test_suite(yaze_test_core "stable;unit;unit_core" CORE ${STABLE_UNIT_CORE_TEST_SOURCES})
  if(STABLE_UNIT_CLI_TEST_SOURCES)
    yaze_add_headless_test_suite(yaze_test_cli "stable;unit;unit_cli" CLI ${STABLE_UNIT_CLI_TEST_SOURCES})
  endif()
  yaze_add_test_suite(yaze_test_unit "stable;unit;unit_editor" OFF ${STABLE_UNIT_EDITOR_TEST_SOURCES})
  add_dependencies(yaze_test_unit yaze_test_core)
  if(TARGET yaze_test_cli)
    add_dependencies(yaze_test_unit yaze_test_cli)
  endif()
  add_test(
    NAME TestRunnerDiscoveryContract
    COMMAND ${CMAKE_COMMAND}
      "-DTEST_EXECUTABLE=$<TARGET_FILE:yaze_test_unit>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/test_runner_discovery.cmake"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(TestRunnerDiscoveryContract PROPERTIES
    LABELS "stable;unit"
    TIMEOUT 45
  )

  # --- Focused Test Targets (build by name; not part of `all`) ---
  # Each compiles a few yaze_test_unit sources against the same libraries, so
  # one area can be checked without compiling every unit test source:
  #   scripts/agent_build.sh yaze_test_focus_lyra_authoring
  #   build/presets/mac-ai/bin/Debug/yaze_test_focus_lyra_authoring
  # Their cases reach CTest and CI only through yaze_test_unit; focused targets
  # register no CTest entries. Every focused source must stay in
  # STABLE_UNIT_TEST_SOURCES, verified during configuration.
  function(yaze_add_focused_test_target target_name)
    set(_sources ${ARGN})
    if(NOT _sources)
      message(FATAL_ERROR "${target_name} has no sources")
    endif()
    set(_unique_sources ${_sources})
    list(REMOVE_DUPLICATES _unique_sources)
    list(LENGTH _sources _source_count)
    list(LENGTH _unique_sources _unique_count)
    if(NOT _source_count EQUAL _unique_count)
      message(FATAL_ERROR "${target_name} lists a source more than once")
    endif()
    foreach(_source IN LISTS _sources)
      if(NOT _source IN_LIST STABLE_UNIT_TEST_SOURCES)
        message(FATAL_ERROR
          "${target_name}: ${_source} is not compiled into yaze_test_unit")
      endif()
    endforeach()
    yaze_add_test_executable(${target_name} OFF ${_sources})
    set_target_properties(${target_name} PROPERTIES EXCLUDE_FROM_ALL TRUE)
  endfunction()

  if(YAZE_ENABLE_JSON)
    yaze_add_focused_test_target(yaze_test_save_receipt
      unit/editor/editor_manager_rom_write_policy_test.cc
      unit/editor/oracle_chest_recovery_save_test.cc)
  endif()

  yaze_add_focused_test_target(yaze_test_focus_project_graphics
    unit/editor/project_graphics_source_test.cc
    unit/editor/project_graphics_import_test.cc
    unit/editor/project_graphics_import_command_test.cc
    unit/editor/project_graphics_import_save_test.cc
    unit/editor/project_graphics_import_workflow_test.cc
    unit/zelda3/overworld_build_rom_test.cc
    unit/editor/tile16_document_history_test.cc
    unit/zelda3/overworld_graphics_preview_test.cc)

  # Overworld graphics-preview packs: the loader and the z3ed pack ops.
  yaze_add_focused_test_target(yaze_test_focus_preview_pack
    unit/cli/overworld_preview_pack_commands_test.cc
    unit/cli/kit_page_import_commands_test.cc
    unit/zelda3/overworld_graphics_preview_test.cc)

  # Lyra terrain documents and canvas, project file paths, and project
  # Create/Open/reopen lifecycle through EditorManager.
  set(FOCUS_LYRA_AUTHORING_TEST_SOURCES
    unit/core/lyra_terrain_document_test.cc
    unit/core/project_paths_test.cc
    unit/editor/lyra_terrain_canvas_test.cc
    unit/editor/editor_manager_project_actions_test.cc
  )
  yaze_add_focused_test_target(yaze_test_focus_lyra_authoring
    ${FOCUS_LYRA_AUTHORING_TEST_SOURCES})

  yaze_add_focused_test_target(yaze_test_focus_private_lyra
    unit/rom/private_lyra_reservation_test.cc)

  # Command-line flag parsing: unknown-flag policy for GUI and scripted runs.
  yaze_add_focused_test_target(yaze_test_focus_flags
    unit/util/flag_test.cc)

  yaze_add_focused_test_target(yaze_test_focus_proposal_drawer
    unit/editor/right_drawer_manager_test.cc)

  yaze_add_focused_test_target(yaze_test_focus_wall_profile
    unit/editor/dungeon_wall_kit_studio_panel_test.cc
    unit/zelda3/dungeon/dungeon_room_diagnostics_test.cc
    unit/zelda3/dungeon/dungeon_wall_kit_gallery_test.cc
    unit/zelda3/dungeon/wall_composer_test.cc
    unit/zelda3/dungeon/dungeon_wall_kit_metadata_test.cc
    unit/zelda3/dungeon/project_wall_kit_resolver_test.cc
    unit/zelda3/graphics_kit_index_test.cc
    unit/core/custom_gfx_wall_kit_test.cc
    unit/zelda3/dungeon_wall_profile_test.cc
    unit/cli/dungeon_wall_profile_commands_test.cc
    unit/cli/dungeon_door_stamp_audit_commands_test.cc)

  # Room graphics, palette overrides, tile-pattern overlay and object drawing.
  yaze_add_focused_test_target(yaze_test_focus_room_render
    unit/zelda3/dungeon/room_graphics_palette_test.cc
    unit/zelda3/dungeon/room_graphics_sheet_override_test.cc
    unit/zelda3/dungeon/dungeon_tile_patterns_test.cc
    unit/zelda3/dungeon/object_drawer_registry_replay_test.cc
    unit/zelda3/dungeon/object_drawing_comprehensive_test.cc
    unit/zelda3/dungeon/expanded_entity_catalog_test.cc
    unit/zelda3/dungeon/custom_object_room_render_test.cc
    unit/dungeon_object_drawer_test.cc)

  yaze_add_focused_test_target(yaze_test_focus_graphics_art
    unit/editor/catalog_tile_transfer_test.cc
    unit/editor/catalog_palette_preview_test.cc
    unit/editor/catalog_tile_browser_test.cc
    unit/editor/catalog_object_transfer_test.cc
    unit/editor/catalog_bundled_assets_test.cc
    unit/editor/catalog_gbc_collection_test.cc
    unit/editor/pixel_index_command_test.cc
    unit/editor/color_id_permutation_test.cc
    unit/editor/sheet_png_transfer_test.cc
    unit/editor/graphics_sheet_sync_test.cc
    unit/editor/dungeon_palette_source_test.cc
    unit/editor/authoring_save_workflow_test.cc)

  # Planning model, ops index, agent status, editor lifecycle, CLI and shared publisher.
  set(FOCUS_PLANNING_TEST_SOURCES
    unit/core/oracle_apothecary_index_test.cc
    unit/core/planning_ops_index_test.cc
    unit/core/project_plan_test.cc
    unit/core/project_plan_agent_test.cc
    unit/core/source_artifact_publisher_test.cc
    unit/editor/oracle_planning_board_test.cc
    unit/editor/planning_editor_test.cc
    unit/editor/planning_popout_parity_test.cc
    unit/editor/agent_desk_panel_test.cc
    unit/cli/project_plan_commands_test.cc
    unit/cli/planning_review_commands_test.cc
  )
  yaze_add_focused_test_target(yaze_test_focus_planning
    ${FOCUS_PLANNING_TEST_SOURCES})

  yaze_add_focused_test_target(yaze_test_focus_dev_ux
    unit/core/local_update_channel_test.cc
    unit/editor/planning_popout_parity_test.cc
    unit/editor/window_sidebar_test.cc
    unit/editor/dungeon_workbench_content_test.cc)

  yaze_add_focused_test_target(yaze_test_focus_overworld_ux
    unit/editor/canvas_navigation_manager_test.cc
    unit/editor/editor_manager_rom_write_policy_test.cc
    unit/editor/overworld_editor_state_test.cc
    unit/editor/overworld_ui_ux_test.cc
    unit/editor/tile16_slot_index_test.cc
    unit/editor/tile_painting_manager_test.cc
    unit/zelda3/overworld_graphics_preview_test.cc)

  yaze_add_focused_test_target(yaze_test_focus_overworld_cli
    unit/cli/overworld_structure_audits_test.cc
    unit/cli/overworld_board_commands_test.cc
    unit/cli/overworld_tile16_catalog_commands_test.cc
    unit/cli/overworld_tile_commands_test.cc)

  yaze_add_test_suite(yaze_test_integration "stable;integration" OFF ${STABLE_INTEGRATION_TEST_SOURCES})
  if(TARGET yaze_screenshot_support)
    # Match the encoder's compiled capability, not sibling-directory visibility
    # of the imported PNG target. Find it locally only when the encoder uses it.
    get_target_property(_YAZE_SCREENSHOT_ENCODER_DEFINITIONS
      yaze_screenshot_support COMPILE_DEFINITIONS)
    if("YAZE_SCREENSHOT_HAS_PNG=1" IN_LIST _YAZE_SCREENSHOT_ENCODER_DEFINITIONS)
      if(NOT TARGET PNG::PNG)
        find_package(PNG QUIET)
      endif()
      if(NOT TARGET PNG::PNG)
        message(FATAL_ERROR "PNG-enabled screenshot tests require PNG::PNG")
      endif()
      target_link_libraries(yaze_test_integration PRIVATE PNG::PNG)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_SCREENSHOT_TEST_HAS_PNG=1
      )
    endif()
  endif()
  if(YAZE_ENABLE_ROM_TESTS)
    target_compile_definitions(yaze_test_integration PRIVATE
      YAZE_ENABLE_ROM_TESTS=1
    )
    if(YAZE_TEST_ROM_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_PATH="${YAZE_TEST_ROM_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_VANILLA_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_VANILLA_PATH="${YAZE_TEST_ROM_VANILLA_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_US_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_US_PATH="${YAZE_TEST_ROM_US_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_JP_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_JP_PATH="${YAZE_TEST_ROM_JP_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_EU_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_EU_PATH="${YAZE_TEST_ROM_EU_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_EXPANDED_PATH)
      target_compile_definitions(yaze_test_integration PRIVATE
        YAZE_TEST_ROM_EXPANDED_PATH="${YAZE_TEST_ROM_EXPANDED_PATH}"
      )
    endif()
  endif()

  # --- Quick Test Suites (Fast Iteration) ---
  # These binaries reuse the subsets declared above. They are intentionally
  # not labeled "stable": `ctest -L stable` excludes the quick copies.
  # Keep per-case discovery and prefixed names for isolated quick filtering.
  # CI leaves them unconfigured (YAZE_BUILD_QUICK_TESTS=OFF) because the
  # stable binaries already compile these sources.
  if(YAZE_BUILD_QUICK_TESTS)
    if(YAZE_ENABLE_ASAR)
      list(APPEND QUICK_UNIT_CORE_TEST_SOURCES
        unit/core/asar_wrapper_test.cc
      )
    endif()
    yaze_add_test_suite(yaze_test_quick_unit_core "quick;fast_unit;fast_unit_core" OFF ${QUICK_UNIT_CORE_TEST_SOURCES})
    yaze_add_test_suite(yaze_test_quick_unit_editor "quick;fast_unit;fast_unit_editor" OFF ${QUICK_UNIT_EDITOR_TEST_SOURCES})
    target_compile_definitions(yaze_test_quick_unit_editor PRIVATE
      YAZE_TEST_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures"
    )
    yaze_add_test_suite(yaze_test_quick_integration "quick;fast_integration" OFF ${QUICK_INTEGRATION_TEST_SOURCES})
  else()
    message(STATUS "Skipping quick test binaries (YAZE_BUILD_QUICK_TESTS=OFF)")
  endif()

  # --- ROM Dependent Test Suite ---
  if(YAZE_ENABLE_ROM_TESTS)
    set(ROM_DEPENDENT_TEST_SOURCES
        e2e/rom_dependent/save_trust_resources_test.cc
        e2e/rom_dependent/save_trust_dungeon_test.cc
        e2e/rom_dependent/save_trust_tile16_test.cc
        e2e/rom_dependent/save_trust_tile32_test.cc
        e2e/rom_dependent/save_trust_entrances_test.cc
      integration/asar_rom_test.cc
      integration/zelda3/dungeon_graphics_transparency_test.cc
      integration/zelda3/dungeon_object_rom_validation_test.cc
      integration/zelda3/music_integration_test.cc
      integration/emulator_object_preview_test.cc
      integration/emulator_render_service_test.cc
      integration/save_state_generation_test.cc
      # Audio timing and debugging tests
      integration/audio/audio_timing_test.cc
      integration/audio/music_player_headless_test.cc
      integration/audio/headless_audio_debug_test.cc
      # E2E ROM-dependent editor save tests
      e2e/rom_dependent/e2e_rom_test.cc
      e2e/rom_dependent/graphics_editor_save_test.cc
      e2e/rom_dependent/tile16_editor_save_test.cc
      e2e/rom_dependent/dungeon_editor_save_test.cc
      e2e/rom_dependent/palette_editor_save_test.cc
      e2e/rom_dependent/screen_editor_save_test.cc
      e2e/rom_dependent/rom_version_test.cc
      e2e/rom_dependent/zscustomoverworld_save_test.cc
      e2e/rom_dependent/cross_editor_integrity_test.cc
      # Overworld E2E tests
      e2e/overworld/overworld_e2e_test.cc
      e2e/zscustomoverworld/zscustomoverworld_upgrade_test.cc
    )
    yaze_add_test_suite(yaze_test_rom_dependent "rom_dependent" OFF ${ROM_DEPENDENT_TEST_SOURCES})
    if(TARGET overworld_golden_data_extractor)
      add_dependencies(yaze_test_rom_dependent overworld_golden_data_extractor)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_OVERWORLD_GOLDEN_DATA_EXTRACTOR_PATH="$<TARGET_FILE:overworld_golden_data_extractor>"
      )
    endif()
    target_compile_definitions(yaze_test_rom_dependent PRIVATE
      YAZE_ENABLE_ROM_TESTS=1
    )
    if(YAZE_TEST_ROM_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_PATH="${YAZE_TEST_ROM_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_VANILLA_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_VANILLA_PATH="${YAZE_TEST_ROM_VANILLA_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_US_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_US_PATH="${YAZE_TEST_ROM_US_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_JP_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_JP_PATH="${YAZE_TEST_ROM_JP_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_EU_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_EU_PATH="${YAZE_TEST_ROM_EU_PATH}"
      )
    endif()
    if(YAZE_TEST_ROM_EXPANDED_PATH)
      target_compile_definitions(yaze_test_rom_dependent PRIVATE
        YAZE_TEST_ROM_EXPANDED_PATH="${YAZE_TEST_ROM_EXPANDED_PATH}"
      )
    endif()
  endif()

  # Experimental & GUI Test Suites ---
  # GUI tests always available when tests are built (uses ImGui Test Engine)
  set(GUI_TEST_SOURCES
    gui_test_utils.cc
    e2e/framework_smoke_test.cc
    e2e/controller_window_close_test.cc
    e2e/dead_click_regression_test.cc
    e2e/settings_drawer_test.cc
    e2e/menu_tilemap_editor_test.cc
    e2e/planning_roundtrip_test.cc
    e2e/room_matrix_census_test.cc
    e2e/dungeon_editor_smoke_test.cc
    e2e/canvas_selection_test.cc
    e2e/dungeon_e2e_tests.cc
    e2e/dungeon_object_drawing_test.cc
    e2e/dungeon_canvas_interaction_test.cc
    e2e/dungeon_layer_rendering_test.cc
    e2e/editor_smoke_tests.cc
    e2e/workflow_activity_widgets_test.cc
    e2e/ai_multimodal_test.cc
    e2e/emulator_stepping_test.cc
  )

  yaze_add_test_suite(yaze_test_gui "gui;experimental" ON ${GUI_TEST_SOURCES})
  # REGISTER_PANEL objects (overworld canvas, map properties, ...) live in
  # TUs nothing references; without whole-archive the GUI suite runs editors
  # with no panels. Same as the yaze app target (src/app/app.cmake).
  if(APPLE)
    target_link_options(yaze_test_gui PRIVATE
      "-Wl,-force_load,$<TARGET_LINKER_FILE:yaze_editor>")
  elseif(UNIX)
    target_link_options(yaze_test_gui PRIVATE
      "-Wl,--whole-archive" "$<TARGET_LINKER_FILE:yaze_editor>"
      "-Wl,--no-whole-archive")
  endif()

  # Run the two native-close routing cases through the null window backend.
  add_test(
      NAME headless_gui_suite
      COMMAND $<TARGET_FILE:yaze_test_gui>
              --gtest_filter=NativeCloseEvents/ControllerWindowCloseTest.RoutesNativeCloseThroughEditorQuit/*
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(headless_gui_suite PROPERTIES
    LABELS "headless_gui;experimental"
    FAIL_REGULAR_EXPRESSION "Running 0 tests"
  )

  # Mouse-release regressions (menu item, overworld right-click popup, panel
  # close X) driven through ImGuiTestEngine against the full Controller UI.
  # Needs a display (xvfb on Linux); overworld cases need a test ROM
  # (YAZE_TEST_ROM_VANILLA) and are skipped without one.
  add_test(
      NAME gui_dead_click_smoke
      COMMAND $<TARGET_FILE:yaze_test_gui> --ui --fast DeadClickSmoke
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(gui_dead_click_smoke PROPERTIES
    LABELS "gui_smoke;gui"
    TIMEOUT 300
  )

  # Every Settings entry point (File menu, drawers button, Ctrl/Cmd+, and the
  # command palette) must open the right Settings drawer with its content.
  add_test(
      NAME gui_settings_drawer_smoke
      COMMAND $<TARGET_FILE:yaze_test_gui> --ui --fast SettingsDrawerSmoke
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(gui_settings_drawer_smoke PROPERTIES
    LABELS "gui_smoke;gui"
    TIMEOUT 300
  )

  # Menu Tilemap (2bpp) panel: load a synthetic tilemap, real-click-paint a
  # cell, undo, save via Ctrl/Cmd+S, verify the saved bytes match the
  # pristine original. Needs a test ROM (YAZE_TEST_ROM_VANILLA) to open the
  # Screen editor; skipped without one.
  add_test(
      NAME gui_menu_tilemap_editor_smoke
      COMMAND $<TARGET_FILE:yaze_test_gui> --ui --fast MenuTilemapEditorSmoke
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(gui_menu_tilemap_editor_smoke PROPERTIES
    LABELS "gui_smoke;gui"
    TIMEOUT 300
  )


  # --- Benchmark Test Suite ---
  set(BENCHMARK_TEST_SOURCES
    benchmarks/gfx_optimization_benchmarks.cc
  )
  yaze_add_test_suite(yaze_test_benchmark "benchmark" OFF ${BENCHMARK_TEST_SOURCES})

  # --- Script Contracts and z3ed CLI Smoke Tests ---
  if(UNIX)
    add_test(
      NAME DungeonVisualParityAuditContract
      COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/agents/test-dungeon-visual-parity-audit.sh
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
    set_tests_properties(DungeonVisualParityAuditContract PROPERTIES
      LABELS "stable;unit;scripts"
      TIMEOUT 60
    )

    add_test(
      NAME QualityToolingContract
      COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/tests/quality_tooling_test.sh
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
    set_tests_properties(QualityToolingContract PROPERTIES
      LABELS "stable;unit;scripts"
      TIMEOUT 60
    )

    add_test(
      NAME oracle_smoke_script_test
      COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/dev/test-oracle-smoke.sh
      WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
    set_tests_properties(oracle_smoke_script_test PROPERTIES
      LABELS "stable;cli;oracle"
      TIMEOUT 30
    )
  endif()

  # Add z3ed self-test as a ctest entry if z3ed target exists
  if(TARGET z3ed)
    add_test(
      NAME z3ed_self_test
      COMMAND $<TARGET_FILE:z3ed> --self-test
      WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(z3ed_self_test PROPERTIES 
      LABELS "stable;cli;z3ed"
      TIMEOUT 30
    )
  endif()

endif()
