cmake_minimum_required(VERSION 3.21)
project(LoomAiUi VERSION 0.14.6 LANGUAGES CXX)
if(MSVC AND PLUGIN_RUNTIME_MSVC_SHOWINCLUDES_PREFIX)
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${PLUGIN_RUNTIME_MSVC_SHOWINCLUDES_PREFIX}")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(PluginRuntime 1.0.0 EXACT CONFIG REQUIRED COMPONENTS QtUiPluginSdk)
find_package(LoomAiContracts 3.2.0 EXACT CONFIG REQUIRED)
find_package(Qt5 5.15.2 EXACT CONFIG REQUIRED COMPONENTS Widgets)
add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>" "$<$<CXX_COMPILER_ID:MSVC>:/permissive->")

add_library(loom_conversation STATIC
    src/workbench.cpp src/presentation.cpp src/transcript.cpp src/turn_activity.cpp src/model_settings.cpp src/sidebar.cpp
    src/materials.cpp src/usage_meter.cpp src/composer_controls.cpp
    src/summary.cpp src/files.cpp src/attachments.cpp src/session_catalog_projection.cpp
    src/local_markdown_browser.cpp src/report.cpp src/report_pdf.cpp
    src/search.cpp src/workspace_search_view.cpp src/composer_menu.cpp src/commands.cpp
    src/directory_references.cpp src/material_preview.cpp
    src/workspace_reviews.cpp src/workspace_review_dialog.cpp
    src/plan_checklist.cpp src/user_question_card.cpp src/questions.cpp src/documents.cpp
    src/catalog_order.cpp src/catalog_settings.cpp src/conversation_diagnostics_dialog.cpp
    src/history_search.cpp src/retry.cpp
    src/details.cpp src/conversation_results.cpp src/workflows.cpp src/goals.cpp src/title_settings.cpp src/auto_compaction.cpp
    src/reminders.cpp src/reminder_dialog.cpp src/reminder_schedule_editor.cpp
    src/scheduled_workflow_dialog.cpp src/schedules.cpp src/read_artifacts.cpp)
target_sources(loom_conversation PRIVATE src/plan_review.cpp)
set_target_properties(loom_conversation PROPERTIES AUTOMOC ON)
target_link_libraries(loom_conversation PUBLIC Qt5::Widgets PluginRuntime::Qt LoomAi::Contracts)
target_include_directories(loom_conversation PUBLIC src)

plugin_runtime_add_qt_ui_plugin(loom_ai_ui SOURCE src/plugin.cpp
    MODULE_ID org.loom.ai.ui PLUGIN_ID loom.ai.ui MODULE_VERSION ${PROJECT_VERSION} DATA_UNINSTALL)
target_link_libraries(loom_ai_ui PRIVATE loom_conversation)
plugin_runtime_add_extension_package(loom_ai_ui RELEASE PACKAGE_JSON package.json README README.md CHANGELOG CHANGELOG.md)

include(CTest)
if(BUILD_TESTING)
    find_package(Qt5 5.15.2 EXACT CONFIG REQUIRED COMPONENTS Test)
    add_executable(loom_ai_history_search_tests tests/history_search.cpp)
    target_link_libraries(loom_ai_history_search_tests PRIVATE loom_conversation Qt5::Test)
    add_test(NAME ui.history_search COMMAND loom_ai_history_search_tests)
    set_tests_properties(ui.history_search PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 25)
    add_executable(loom_ai_ui_tests tests/conversation.cpp)
    target_link_libraries(loom_ai_ui_tests PRIVATE loom_conversation Qt5::Test)
    foreach(group IN ITEMS overview start_conversation activity session_history materials history_consent agent workflows reminders schedules read_artifacts plan_review retry auto_compaction search_skill directory_references material_preview workspace_review conversation_results text_skills)
        add_test(NAME ui.${group} COMMAND loom_ai_ui_tests ${group})
        set_tests_properties(ui.${group} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 25)
    endforeach()
endif()
