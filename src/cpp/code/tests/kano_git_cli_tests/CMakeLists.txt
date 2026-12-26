add_executable(kano_git_cli_tests
  functional/agent_mode_environment_contract_test.cpp
  functional/auth_module_boundary_test.cpp
  functional/audit_contract_test.cpp
  functional/audit_handoff_cli_test.cpp
  functional/audit_lease_cli_test.cpp
  functional/cloudflare_ssh_bootstrap_test.cpp
  functional/https_auth_bootstrap_test.cpp
  functional/functional_test_main.cpp
  functional/bdd_ai_provider_bootstrap_test.cpp
  functional/bdd_scenario_recorder_test.cpp
  functional/agent_queue_exact_commit_test.cpp
  functional/commit_module_boundary_test.cpp
  functional/commit_push_module_boundary_test.cpp
  functional/command_dependency_boundary_test.cpp
  functional/plan_module_boundary_test.cpp
  functional/preset_artifact_identity_test.cpp
  functional/converge_planner_test.cpp
  functional/clone_command_test.cpp
  functional/unknown_command_suggestions_test.cpp
  functional/version_command_surface_test.cpp
  functional/discover_inventory_test.cpp
  functional/fetch_command_test.cpp
  functional/foreach_dry_run_fixture_test.cpp
  functional/log_remote_preview_test.cpp
  functional/log_invocation_bug_condition_test.cpp
  functional/log_invocation_preservation_test.cpp
  functional/recursive_push_fixture_test.cpp
  functional/recursive_sync_fixture_test.cpp
  functional/repo_health_preflight_test.cpp
  functional/repo_operation_scheduler_test.cpp
  functional/status_recursive_test.cpp
  functional/sync_module_boundary_test.cpp
  functional/sync_upstream_test.cpp
)

target_link_libraries(kano_git_cli_tests
  PRIVATE kano_git_test_main
  PRIVATE kano_git_test_core
  PRIVATE kano_git_core
  PRIVATE kano_git_command_runtime
  PRIVATE kano::git_audit
  PRIVATE nlohmann_json::nlohmann_json
)

target_include_directories(kano_git_cli_tests
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_definitions(kano_git_cli_tests
  PRIVATE KANO_GIT_TEST_REPO_ROOT="${KOG_REPO_ROOT}"
)

catch_discover_tests(kano_git_cli_tests PROPERTIES ${KOG_TEST_PROPERTIES})
kano_infra_finalize_local_test_timeouts(300)
