cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarness VERSION 0.1.0 LANGUAGES C CXX)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  include(CTest)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMimalloc.cmake")
endif()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Concurrent Network LinguistTools)
qt_standard_project_setup(REQUIRES 6.12)

if(NOT TARGET neverd_tools)
  add_subdirectory("../../lib/tools" nd-tools)
endif()
if(NOT TARGET neverd_tool_json)
  add_subdirectory("../common/transport" nd-transport)
endif()
if(NOT TARGET neverd_binary_queries)
  add_subdirectory("../common/binary" nd-binary-queries)
endif()

include(FetchContent)
FetchContent_Declare(neverd_answer_schema
  URL https://codeload.github.com/pboettch/json-schema-validator/tar.gz/refs/tags/2.3.0
  URL_HASH SHA256=2c00b50023c7d557cdaa71c0777f5bcff996c4efd7a539e58beaa4219fa2a5e1
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(JSON_VALIDATOR_BUILD_TESTS OFF)
set(JSON_VALIDATOR_BUILD_EXAMPLES OFF)
set(JSON_VALIDATOR_INSTALL OFF)
set(JSON_VALIDATOR_SHARED_LIBS OFF)
FetchContent_MakeAvailable(neverd_answer_schema)
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
install(FILES "${neverd_answer_schema_SOURCE_DIR}/LICENSE"
  DESTINATION share/neverd/licenses/json-schema-validator)

# Parse existing TOML before appending the shared MCP setup entry. Do not
# round-trip a user's config (including comments) through a TOML serializer.
FetchContent_Declare(neverd_harness_toml
  URL https://codeload.github.com/marzer/tomlplusplus/tar.gz/refs/tags/v3.4.0
  URL_HASH SHA256=8517f65938a4faae9ccf8ebb36631a38c1cadfb5efa85d9a72e15b9e97d25155
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(neverd_harness_toml)
install(FILES "${neverd_harness_toml_SOURCE_DIR}/LICENSE"
  DESTINATION share/neverd/licenses/tomlplusplus)

# The standalone builds do not all ship OpenSSL. Use the same authenticated
# backup format on each desktop; no new shared library to deploy.
enable_language(C)
FetchContent_Declare(neverd_monocypher
  URL https://monocypher.org/download/monocypher-4.0.3.tar.gz
  URL_HASH SHA512=40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d540251ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(neverd_monocypher)
add_library(neverd-harness-crypto STATIC "${neverd_monocypher_SOURCE_DIR}/src/monocypher.c")
target_include_directories(neverd-harness-crypto PUBLIC "${neverd_monocypher_SOURCE_DIR}/src")
install(FILES "${neverd_monocypher_SOURCE_DIR}/LICENCE.md"
  DESTINATION share/neverd/licenses/monocypher)

set(NEVERD_HARNESS_SOURCES
  gateway/ClientRegistration.cpp gateway/ClientListing.cpp gateway/GatewayProbe.cpp gateway/BackupCipher.cpp ../neverd-mcp/ClientSetup.cpp
  ToolCommands.cpp runtime/ToolCatalog.cpp runtime/ToolHub.cpp runtime/StdioMcpClient.cpp
  project/ProjectStore.cpp project/MemoryStore.cpp project/GoalState.cpp project/ConversationInput.cpp project/EvidenceStore.cpp
  project/ImageStore.cpp
  runtime/SessionUsage.cpp runtime/GoalReview.cpp runtime/Advisor.cpp runtime/EffortPolicy.cpp runtime/CountCertificate.cpp
  runtime/ReadCheck.cpp runtime/ReadRelations.cpp runtime/ReadConclusion.cpp
  runtime/HostTools.cpp runtime/ExpertTeam.cpp runtime/ExpertCheck.cpp
  runtime/BatchPlan.cpp runtime/BatchTrial.cpp runtime/ExpertBatch.cpp runtime/BatchResume.cpp
  platform/AppPaths.cpp platform/Translation.cpp platform/WorkbenchSettings.cpp
  models/ModelProfile.cpp models/Credentials.cpp models/ProviderCodec.cpp models/ModelClient.cpp
  models/ModelMetadataLookup.cpp models/SubscriptionAuth.cpp
  runtime/NphTools.cpp runtime/AnalysisSession.cpp runtime/ContextUsage.cpp runtime/HarnessLoop.cpp runtime/ResearchRuntime.cpp runtime/ProjectWork.cpp runtime/Collaboration.cpp runtime/CollaborationAgent.cpp runtime/ExecutionTrace.cpp runtime/EvidenceCapture.cpp
  runtime/ChatContinuation.cpp runtime/ChatCompaction.cpp runtime/ChatRecovery.cpp
  runtime/AnswerSchema.cpp runtime/ChatDelivery.cpp runtime/EvidenceReview.cpp runtime/LiteralCheck.cpp runtime/BuiltinActions.cpp runtime/BuiltinTools.cpp runtime/WorkerSession.cpp runtime/WorkbenchLink.cpp runtime/ChangeReview.cpp runtime/ArmFunctionModes.cpp runtime/MemoryLearner.cpp project/ResearchPlan.cpp)
set(NEVERD_HARNESS_CONTROLLERS app/ConversationTitle.cpp app/HarnessController.cpp app/HarnessModelController.cpp app/HarnessInputController.cpp app/HarnessEvidenceController.cpp app/WorkbenchHandoff.cpp app/HarnessPassageController.cpp app/HarnessContextController.cpp
  app/HarnessSessionModelController.cpp app/HarnessPromptController.cpp app/HarnessSideChatController.cpp app/HarnessGoalController.cpp app/SideChat.cpp app/HarnessReviewController.cpp app/HarnessArmModesController.cpp app/HarnessMemoryController.cpp app/HarnessWorkbenchController.cpp)
# The settings preview and CLI must use the same offline model budgets.
add_library(neverd-harness-model-defaults STATIC models/ModelDefaults.cpp)
target_compile_features(neverd-harness-model-defaults PUBLIC cxx_std_20)
target_link_libraries(neverd-harness-model-defaults PUBLIC Qt6::Core)
qt_add_resources(neverd-harness-model-defaults harness_model_defaults
  PREFIX "/harness" FILES models/models.json)

# The CLI owns the runtime. Direct unit tests reuse the private build objects.
include("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app/DesktopIpc.cmake")
add_library(neverd-harness-objects OBJECT ${NEVERD_HARNESS_CONTROLLERS} ${NEVERD_HARNESS_SOURCES})
target_compile_features(neverd-harness-objects PUBLIC cxx_std_20)
target_link_libraries(neverd-harness-objects PRIVATE tomlplusplus::tomlplusplus)
target_link_libraries(neverd-harness-objects PUBLIC neverd-harness-crypto neverd_desktop_ipc)
target_include_directories(neverd-harness-objects PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# Languages.def: the workbench's interface languages are the Harness's too.
target_include_directories(neverd-harness-objects PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
target_link_libraries(neverd-harness-objects PUBLIC neverd-harness-model-defaults Qt6::Core Qt6::Concurrent Qt6::Network neverd_tools neverd_binary_queries nlohmann_json_schema_validator::validator)
if(NOT WIN32 AND NOT APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(HARNESS_SECRET REQUIRED IMPORTED_TARGET libsecret-1)
endif()
function(harness_native_credentials target)
  if(WIN32)
    target_link_libraries(${target} PUBLIC crypt32)
  elseif(APPLE)
    target_sources(${target} PRIVATE platform/KeyringMac.cpp)
    target_link_libraries(${target} PUBLIC "-framework Security" "-framework CoreFoundation")
  else()
    target_sources(${target} PRIVATE platform/KeyringUnix.cpp)
    target_link_libraries(${target} PUBLIC PkgConfig::HARNESS_SECRET)
  endif()
endfunction()
# Keep the OS provider separate so the authorization tests can exercise the
# same controller objects without linking or invoking a desktop keyring.
set(harness_runtime neverd-harness-objects)
if(WIN32)
  harness_native_credentials(neverd-harness-objects)
else()
  add_library(neverd-harness-keyring STATIC)
  target_compile_features(neverd-harness-keyring PRIVATE cxx_std_20)
  target_link_libraries(neverd-harness-keyring PRIVATE Qt6::Core)
  harness_native_credentials(neverd-harness-keyring)
  list(APPEND harness_runtime neverd-harness-keyring)
endif()
if(MSVC)
  target_compile_options(neverd-harness-objects PRIVATE /utf-8 /W4)
endif()
qt_add_executable(neverd-harness HarnessCli.cpp bridge/HarnessWorkbench.cpp
  bridge/HarnessWorkspace.cpp platform/JsonStdio.cpp platform/SeriesSupervisor.cpp
  gateway/Gateway.cpp CollaborationCommand.cpp client/CollaborationProfile.cpp)
neverd_link_mimalloc(neverd-harness COMPONENT NeverDDesktop)
target_link_libraries(neverd-harness PRIVATE ${harness_runtime})
qt_add_resources(neverd-harness harness_client_probes
  PREFIX "/harness" FILES gateway/omp.mjs gateway/opencode.mjs gateway/gemini.mjs
  gateway/vscode.js gateway/vscode-package.json)
include(runtime/Monty.cmake)
set_target_properties(neverd-harness PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  # QtConcurrent::run uses QtCore at runtime. An unused framework linked only
  # by the external CLI is outside macdeployqt's bundle signing traversal.
  target_link_options(neverd-harness PRIVATE "LINKER:-dead_strip_dylibs")
endif()
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # A CLI-only install uses the Qt kit selected at configure time.
  set_property(TARGET neverd-harness PROPERTY INSTALL_RPATH_USE_LINK_PATH TRUE)
elseif(APPLE)
  set_property(TARGET neverd-harness PROPERTY INSTALL_RPATH
    "@loader_path/../NeverD Harness.app/Contents/Frameworks")
endif()
if(MSVC)
  target_compile_options(neverd-harness PRIVATE /utf-8 /W4)
endif()
install(TARGETS neverd-harness RUNTIME DESTINATION bin)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCommandAliases.cmake")
neverd_build_alias(neverd-harness ndh)
neverd_install_alias(neverd-harness ndh)

# The CLI and desktop clients use one catalog for each language.
add_library(neverd-harness-translations OBJECT)
target_link_libraries(neverd-harness-translations PRIVATE Qt6::Core)
file(GLOB harness_catalogs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
set(harness_gui_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness-gui")
qt_add_translations(neverd-harness-translations TS_FILES ${harness_catalogs}
  SOURCE_TARGETS neverd-harness ${harness_runtime}
  SOURCES client "${harness_gui_dir}/main.cpp" "${harness_gui_dir}/app"
    "${harness_gui_dir}/platform" "${harness_gui_dir}/ui"
  RESOURCE_PREFIX /i18n
  LUPDATE_TARGET neverd-harness_lupdate LRELEASE_TARGET neverd-harness_lrelease)
target_link_libraries(neverd-harness PRIVATE neverd-harness-translations)

# This is an independent service, not a desktop dependency or child process.
option(NEVERD_BUILD_COLLAB "Build the optional NeverD Collab server" OFF)
if(NEVERD_BUILD_COLLAB)
  find_program(NEVERD_COLLAB_CARGO cargo REQUIRED)
  set(collab_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-collab")
  set(collab_out "${CMAKE_BINARY_DIR}/cargo")
  set(collab_server "${collab_out}/release/neverd-collab${CMAKE_EXECUTABLE_SUFFIX}")
  add_custom_target(neverd-collab ALL
    COMMAND "${NEVERD_COLLAB_CARGO}" build --release --locked --target-dir "${collab_out}"
    BYPRODUCTS "${collab_server}"
    WORKING_DIRECTORY "${collab_dir}" VERBATIM)
endif()

if(BUILD_TESTING)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Gui Test)
  find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
  if(NEVERD_BUILD_COLLAB)
    add_test(NAME NeverDHarness.Collaboration
      COMMAND "${Python3_EXECUTABLE}" -IB "${collab_dir}/tests/Collab.py"
        "${collab_server}" "$<TARGET_FILE:neverd-harness>")
    add_test(NAME NeverDHarness.CollaborationAgents
      COMMAND "${Python3_EXECUTABLE}" -IB "${collab_dir}/tests/Agents.py"
        "${collab_server}" "$<TARGET_FILE:neverd-harness>")
    add_test(NAME NeverDHarness.CollaborationCommands
      COMMAND "${Python3_EXECUTABLE}" -IB "${collab_dir}/tests/Commands.py"
        "${collab_server}" "$<TARGET_FILE:neverd-harness>")
    set_tests_properties(NeverDHarness.Collaboration NeverDHarness.CollaborationAgents
      NeverDHarness.CollaborationCommands
      PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  endif()
  # Native keyring qualification is opt-in on disposable hosted runners.
  # The normal test uses a process-local double (temporary DPAPI files on
  # Windows). Neither build exposes a credential override to the CLI.
  option(NEVERD_HARNESS_NATIVE_BACKUP_TESTS "Exercise native backup credentials on hosted runners" OFF)
  add_test(NAME NeverDHarness.ImageInput COMMAND "${Python3_EXECUTABLE}" -IB
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ImageInput.py" "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ImageInput PROPERTIES TIMEOUT 90 LABELS "NeverDHarness")
  qt_add_executable(NeverDHarnessBackupTests tests/BackupTests.cpp
    gateway/ClientRegistration.cpp gateway/BackupCipher.cpp
    ../neverd-mcp/ClientSetup.cpp platform/AppPaths.cpp)
  target_include_directories(NeverDHarnessBackupTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(NeverDHarnessBackupTests PRIVATE Qt6::Test neverd_tool_json
    neverd-harness-crypto tomlplusplus::tomlplusplus)
  if(WIN32)
    target_sources(NeverDHarnessBackupTests PRIVATE models/Credentials.cpp)
  endif()
  if(WIN32 OR NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
    harness_native_credentials(NeverDHarnessBackupTests)
  endif()
  if(NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
    target_compile_definitions(NeverDHarnessBackupTests PRIVATE NEVERD_HARNESS_NATIVE_BACKUP_TESTS)
    add_test(NAME NeverDHarness.Backups COMMAND NeverDHarnessBackupTests recoverRotateAndTransfer)
  else()
    add_test(NAME NeverDHarness.Backups COMMAND NeverDHarnessBackupTests)
  endif()
  set_tests_properties(NeverDHarness.Backups PROPERTIES LABELS "NeverDHarness")
  qt_add_executable(NeverDHarnessSubscriptionTests tests/SubscriptionAuthTests.cpp)
  target_link_libraries(NeverDHarnessSubscriptionTests PRIVATE neverd-harness-objects Qt6::Test)
  if(MSVC)
    target_compile_options(NeverDHarnessSubscriptionTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDHarness.SubscriptionAuth COMMAND NeverDHarnessSubscriptionTests)
  set_tests_properties(NeverDHarness.SubscriptionAuth PROPERTIES LABELS "NeverDHarness" TIMEOUT 90)
  add_test(NAME NeverDHarness.SubscriptionLogin COMMAND "${Python3_EXECUTABLE}" -I -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/SubscriptionLogin.py" "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.SubscriptionLogin PROPERTIES LABELS "NeverDHarness" TIMEOUT 45)
  foreach(test gateway_protocol tool_hub client_registration host_access
          subagent_threads expert_team expert_questions expert_batch expert_series expert_crash fork_thread)
    add_test(NAME NeverDHarness.${test} COMMAND "${Python3_EXECUTABLE}" -I -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/${test}.py" "$<TARGET_FILE:neverd-harness>")
    set_tests_properties(NeverDHarness.${test} PROPERTIES LABELS "NeverDHarness" TIMEOUT 90)
  endforeach()
  foreach(suite ReplayWorkspace ReplayEnvelopes ReplayPreflight
                Continuity Reliability Recovery Memory Preview Integrity Evidence Resumption)
    string(TOLOWER "${suite}" selection)
    add_test(NAME NeverDHarness.Chat${suite}
      COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatReplay.py"
              "$<TARGET_FILE:neverd-harness>" --suite "${selection}")
    set_tests_properties(NeverDHarness.Chat${suite} PROPERTIES
      LABELS "NeverDHarness" TIMEOUT 360)
  endforeach()
  # Give each independent loopback phase its own deadline. Even the
  # evidence checks alone start over 500 CLI processes on Windows.
  function(add_harness_effort_test name shard)
    add_test(NAME "NeverDHarness.${name}"
      COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatEffort.py"
              "$<TARGET_FILE:neverd-harness>" --self-test --shard "${shard}")
    set_tests_properties("NeverDHarness.${name}" PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  endfunction()
  add_harness_effort_test(ChatEffort trials)
  add_harness_effort_test(ChatEffort.preflight preflight)
  add_harness_effort_test(ChatEffort.evidence claims)
  add_harness_effort_test(ChatEffort.judge judge)
  # Keep the original name for the provider grid. Each join protocol gets
  # a fresh fixture; a deadline failure must not hide results from other arms.
  foreach(shard providers context responses messages chat-completions deadlines)
    set(replay_test NeverDHarness.ChatDeepSeek)
    if(NOT shard STREQUAL "providers")
      string(APPEND replay_test ".${shard}")
    endif()
    add_test(NAME "${replay_test}"
      COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatDeepSeek.py"
              "$<TARGET_FILE:neverd-harness>" --self-test --shard "${shard}")
    set_tests_properties("${replay_test}" PROPERTIES LABELS "NeverDHarness" TIMEOUT 300)
  endforeach()
  add_test(NAME NeverDHarness.ChatJoinStudy
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatAutomatic.py"
            "$<TARGET_FILE:neverd-harness>" --self-test --include-bounded)
  set_tests_properties(NeverDHarness.ChatJoinStudy PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatPreviewPolicy
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatPreview.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatPreviewPolicy PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  add_test(NAME NeverDHarness.ChatPolicyGrid
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatAutomatic.py"
            "$<TARGET_FILE:neverd-harness>" --self-test --policy-grid)
  set_tests_properties(NeverDHarness.ChatPolicyGrid PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatDelivery
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatDelivery.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatDelivery PROPERTIES LABELS "NeverDHarness" TIMEOUT 300)
  add_test(NAME NeverDHarness.ChatEndings
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatEndings.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatEndings PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatExact
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatExact.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatExact PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatIntentReview
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatIntentReview.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatIntentReview PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatDeepSeekPolicy
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatDeepSeekPolicy.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatDeepSeekPolicy PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatJsonRestart
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatJsonRestart.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatJsonRestart PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatCsvContinuation
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatCsvContinuation.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatCsvContinuation PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatRangeEcho
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatRangeEcho.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatRangeEcho PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatSummaryTimeout
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatSummaryTimeout.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatSummaryTimeout PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  # These measure wall-clock deadlines, including a one-second preflight.
  set_tests_properties(NeverDHarness.ChatReplayWorkspace NeverDHarness.ChatReplayPreflight
    NeverDHarness.ChatDeepSeek.deadlines NeverDHarness.ChatSummaryTimeout PROPERTIES RUN_SERIAL TRUE)
  add_test(NAME NeverDHarness.ChatStudyContracts
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatStudyContracts.py"
            "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatStudyContracts PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatPanelContracts
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatPanelTests.py"
            "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatPanelContracts PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatBounded
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatBounded.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatBounded PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.SessionModels
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/SessionModels.py"
            "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.SessionModels PROPERTIES LABELS "NeverDHarness" TIMEOUT 90)
  add_test(NAME NeverDHarness.ChatReopen
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatReopen.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatReopen PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatLifecycle
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatLifecycle.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatLifecycle PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatRetention
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatRetention.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatRetention PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.HandoffStudy
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/HandoffStudy.py" --self-test)
  set_tests_properties(NeverDHarness.HandoffStudy PROPERTIES LABELS "NeverDHarness")
  add_test(NAME NeverDHarness.HandoffTrials
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/HandoffTrials.py" --self-test)
  set_tests_properties(NeverDHarness.HandoffTrials PROPERTIES LABELS "NeverDHarness")
  add_test(NAME NeverDHarness.ChatStudies
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatStudies.py"
            --self-test "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatStudies PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  # Each chat exercises all three transports in separate processes. Give
  # each its own existing deadline and account for the pool under ctest -j.
  add_test(NAME NeverDHarness.ChatDiagnostics
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatDiagnostics.py"
            "$<TARGET_FILE:neverd-harness>" --chat main)
  add_test(NAME NeverDHarness.ChatSideDiagnostics
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatDiagnostics.py"
            "$<TARGET_FILE:neverd-harness>" --chat side)
  set_tests_properties(NeverDHarness.ChatDiagnostics NeverDHarness.ChatSideDiagnostics
    PROPERTIES LABELS "NeverDHarness" PROCESSORS 3 TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatCompactionQuality
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatCompactionQualityTests.py"
            "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatCompactionQuality PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  add_test(NAME NeverDHarness.ChatAutomatic
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatAutomatic.py"
            --self-test "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatAutomatic PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  add_test(NAME NeverDHarness.ChatArena
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatArena.py"
            --self-test "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatArena PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  add_test(NAME NeverDHarness.ChatScore
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatScore.py"
            --replay "$<TARGET_FILE:neverd-harness>")
  add_test(NAME NeverDHarness.ChatScoreAccounting
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatScoreTests.py")
  add_test(NAME NeverDHarness.ChatPolicy
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatPolicy.py"
            "$<TARGET_FILE:neverd-harness>")
  set_tests_properties(NeverDHarness.ChatPolicy PROPERTIES LABELS "NeverDHarness" TIMEOUT 600)
  foreach(suite BudgetTests Release ResumeTests LongPanelTests)
    add_test(NAME NeverDHarness.Chat${suite}
      COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/Chat${suite}.py"
              "$<TARGET_FILE:neverd-harness>" --self-test)
    set_tests_properties(NeverDHarness.Chat${suite} PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  endforeach()
  add_test(NAME NeverDHarness.ChatQuality
    COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/ChatLive.py"
            "$<TARGET_FILE:neverd-harness>" --self-test)
  set_tests_properties(NeverDHarness.ChatScore NeverDHarness.ChatScoreAccounting NeverDHarness.ChatQuality
    PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  add_test(NAME NeverDHarness.CommandLine COMMAND neverd-harness --language en --help)
  set_tests_properties(NeverDHarness.CommandLine PROPERTIES
    LABELS "NeverDHarness" PASS_REGULAR_EXPRESSION "serve --stdio or run")
  qt_add_executable(NeverDHarnessFixtureMcp tests/FixtureMcp.cpp)
  target_link_libraries(NeverDHarnessFixtureMcp PRIVATE Qt6::Core)
  qt_add_executable(NeverDHarnessChangeReviewTests tests/ChangeReviewTests.cpp)
  target_link_libraries(NeverDHarnessChangeReviewTests PRIVATE ${harness_runtime} Qt6::Test)
  add_test(NAME NeverDHarness.ChangeReview COMMAND NeverDHarnessChangeReviewTests
    -o "${CMAKE_BINARY_DIR}/ChangeReview-qtest.txt,txt" -o "-,txt")
  set_tests_properties(NeverDHarness.ChangeReview PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  qt_add_executable(NeverDHarnessTests tests/ProjectStoreTests.cpp)
  target_compile_features(NeverDHarnessTests PRIVATE cxx_std_20)
  target_include_directories(NeverDHarnessTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(NeverDHarnessTests PRIVATE ${harness_runtime} Qt6::Test)
  if(WIN32)
    target_link_libraries(NeverDHarnessTests PRIVATE crypt32)
  endif()
  if(MSVC)
    target_compile_options(NeverDHarnessTests PRIVATE /utf-8)
  endif()
  add_dependencies(NeverDHarnessTests NeverDHarnessFixtureMcp)
  add_test(NAME NeverDHarness.Workspace COMMAND NeverDHarnessTests)
  set_tests_properties(NeverDHarness.Workspace PROPERTIES LABELS "NeverDHarness")
  foreach(_target NeverDHarnessModelTests NeverDHarnessInteractionTests NeverDHarnessMemoryTests NeverDHarnessLiveRunner)
    if(_target STREQUAL "NeverDHarnessModelTests")
      set(_source tests/ModelTests.cpp)
    elseif(_target STREQUAL "NeverDHarnessInteractionTests")
      set(_source tests/InteractionTests.cpp)
    elseif(_target STREQUAL "NeverDHarnessMemoryTests")
      set(_source tests/MemoryTests.cpp)
    else()
      set(_source tests/LiveRunner.cpp)
    endif()
    qt_add_executable(${_target} ${_source})
    target_compile_features(${_target} PRIVATE cxx_std_20)
    target_include_directories(${_target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${_target} PRIVATE ${harness_runtime} Qt6::Test)
    if(WIN32)
      target_link_libraries(${_target} PRIVATE crypt32)
    endif()
    if(MSVC)
      target_compile_options(${_target} PRIVATE /utf-8)
    endif()
  endforeach()
  # Both suites switch interface languages inside the test process.
  target_link_libraries(NeverDHarnessMemoryTests PRIVATE neverd-harness-translations)
  target_link_libraries(NeverDHarnessModelTests PRIVATE neverd-harness-translations)
  add_test(NAME NeverDHarness.Models COMMAND NeverDHarnessModelTests)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # On one CPU, Qt's HTTP thread nearly always waits for this thread as a
    # stream the server closes ends, so a client that then waited for the
    # HTTP thread would stall its follow-up for Qt's five-second limit.
    add_test(NAME NeverDHarness.ModelsOnOneCPU COMMAND NeverDHarnessModelTests
      closingStreamDoesNotDelayTheNextTurn closingStreamsHandOffWithoutWaiting
      streamConnectionHandoff toolTurnsPublishProgressAndOnlyPublicText)
    set_tests_properties(NeverDHarness.ModelsOnOneCPU PROPERTIES
      ENVIRONMENT NEVERD_HARNESS_TEST_ONE_CPU=1 LABELS "NeverDHarness"
      TIMEOUT 60)
  endif()
  add_dependencies(NeverDHarnessModelTests NeverDHarnessFixtureMcp neverd-harness-python-runtime)
  add_test(NAME NeverDHarness.Interactions COMMAND NeverDHarnessInteractionTests)
  add_test(NAME NeverDHarness.Memories COMMAND NeverDHarnessMemoryTests)
  set_tests_properties(NeverDHarness.Memories PROPERTIES LABELS "NeverDHarness" TIMEOUT 60)
  target_sources(NeverDHarnessInteractionTests PRIVATE
    client/HarnessProcess.cpp client/WorkspaceClient.cpp)
  target_link_libraries(NeverDHarnessInteractionTests PRIVATE Qt6::Gui)
  add_dependencies(NeverDHarnessInteractionTests NeverDHarnessFixtureMcp neverd-harness)
  set_tests_properties(NeverDHarness.Interactions PROPERTIES LABELS "NeverDHarness" TIMEOUT 60)
  set_tests_properties(NeverDHarness.Models PROPERTIES LABELS "NeverDHarness" TIMEOUT 180)
  if(APPLE)
    # The hosted macOS runner reached row 334 of 439 at 180 s. This is
    # the whole QtTest process, not a deadline for an individual request.
    set_property(TEST NeverDHarness.Models PROPERTY TIMEOUT 360)
  endif()
  if(APPLE OR WIN32)
    # The hosted Windows and macOS runners outgrew the 60 s budget for
    # the full interaction suite. Keep each operation's deadline unchanged.
    set_property(TEST NeverDHarness.Interactions PROPERTY TIMEOUT 120)
  endif()
endif()
