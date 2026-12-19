if(CONFIG_ROBA_STATUS)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/roba_status.c)
endif()

if(CONFIG_ROBA_ENCODER_SCROLL)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src/behavior_roba_encoder_scroll.c)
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
    execute_process(COMMAND git rev-parse --verify HEAD
      WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/.."
      RESULT_VARIABLE roba_git_error OUTPUT_VARIABLE roba_commit
      OUTPUT_STRIP_TRAILING_WHITESPACE)
    string(LENGTH "${roba_commit}" roba_commit_size)
    if(NOT roba_git_error EQUAL 0 OR NOT roba_commit_size EQUAL 40
        OR NOT roba_commit MATCHES "^[a-f0-9]+$")
      message(FATAL_ERROR "A checked-out Git commit is required for a tagged roBa build")
    endif()
    execute_process(COMMAND git diff-index --quiet HEAD --
      WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/.." RESULT_VARIABLE roba_dirty)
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
