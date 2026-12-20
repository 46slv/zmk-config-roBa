# Public headers for this module live in ../include (e.g.
# <zmk/roba_pointer_runtime.h>) and are shared by the processor, the HID
# tuning transport and host tests.
zephyr_include_directories(${CMAKE_CURRENT_LIST_DIR}/../include)

if(CONFIG_ROBA_STATUS)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/roba_status.c)
endif()

if(CONFIG_ROBA_POINTER)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/input_processor_roba_pointer.c)
endif()

if(CONFIG_ROBA_ENCODER_SCROLL)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/behavior_roba_encoder_scroll.c)
endif()

if(CONFIG_ROBA_BOOTLOADER_1200)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/roba_bootloader_1200.c)
endif()

if(CONFIG_ROBA_TUNE_HID)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/roba_tune_hid.c)
endif()

# Build pairing is opt-in locally and always present in the normal CI workflow.
# The build ID names a particular pair; it is not an attestation of the UF2 bytes.
if(CONFIG_SHIELD_ROBA_R OR CONFIG_SHIELD_ROBA_L)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/roba_build_identity.c)
  if(CONFIG_SHIELD_ROBA_R)
    set(roba_side R)
  else()
    set(roba_side L)
  endif()

  set(roba_build_set "$ENV{ROBA_BUILD_SET}")
  if("$ENV{GITHUB_ACTIONS}" STREQUAL "true" AND NOT roba_build_set)
    set(roba_build_set "gha-$ENV{GITHUB_RUN_ID}-$ENV{GITHUB_RUN_ATTEMPT}")
  endif()
  if(NOT roba_build_set STREQUAL "")
    if(NOT roba_build_set MATCHES "^[A-Za-z0-9_.-]+$")
      message(FATAL_ERROR "Invalid ROBA_BUILD_SET")
    endif()
    get_filename_component(roba_root "${CMAKE_CURRENT_LIST_DIR}/.." REALPATH)
    set(roba_git git)
    if("$ENV{GITHUB_ACTIONS}" STREQUAL "true")
      get_filename_component(roba_checkout "$ENV{GITHUB_WORKSPACE}" REALPATH)
      if(NOT roba_root STREQUAL roba_checkout)
        message(FATAL_ERROR "The roBa module does not point to the Actions checkout")
      endif()
      # The official builder runs in a container with a distinct uid and HOME.
      # Trust only its checked-out repository, for these read-only Git commands.
      list(APPEND roba_git -c "safe.directory=${roba_checkout}")
    endif()
    execute_process(COMMAND ${roba_git} rev-parse --verify HEAD
      WORKING_DIRECTORY "${roba_root}"
      RESULT_VARIABLE roba_git_error OUTPUT_VARIABLE roba_commit
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(LENGTH "${roba_commit}" roba_commit_size)
    if(NOT roba_git_error EQUAL 0 OR NOT roba_commit_size EQUAL 40
        OR NOT roba_commit MATCHES "^[a-f0-9]+$")
      message(FATAL_ERROR "A checked-out Git commit is required for a tagged roBa build")
    endif()
    if("$ENV{GITHUB_ACTIONS}" STREQUAL "true" AND NOT roba_commit STREQUAL "$ENV{GITHUB_SHA}")
      message(FATAL_ERROR "The roBa checkout does not match the Actions commit")
    endif()
    execute_process(COMMAND ${roba_git} diff --quiet HEAD --
      WORKING_DIRECTORY "${roba_root}" RESULT_VARIABLE roba_dirty)
    if(NOT roba_dirty EQUAL 0)
      message(FATAL_ERROR "Do not tag a roBa build from modified tracked files")
    endif()
    string(SHA256 roba_build_hash "roba-build-v1:${roba_commit}:${roba_build_set}")
    string(SUBSTRING "${roba_build_hash}" 0 16 roba_short_id)
    target_compile_definitions(app PRIVATE
      ROBA_BUILD_ID="${roba_short_id}"
      ROBA_BUILD_COMMIT="${roba_commit}"
      ROBA_BUILD_SIDE="${roba_side}")
  endif()
endif()
