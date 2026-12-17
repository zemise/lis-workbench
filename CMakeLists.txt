cmake_minimum_required(VERSION 3.20)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(lis_workbench LANGUAGES C CXX)

include(CTest)
option(LIS_REQUIRE_RELEASE_TESTS "Require the complete Windows release test gate" OFF)
if(LIS_REQUIRE_RELEASE_TESTS AND (NOT BUILD_TESTING OR NOT WIN32 OR CMAKE_CROSSCOMPILING))
    message(FATAL_ERROR "Release tests require BUILD_TESTING=ON and a native Windows build")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Enable whole-program optimization and link-time code generation for Release builds.
if(MSVC)
    set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /GL")
    set(CMAKE_SHARED_LINKER_FLAGS_RELEASE "${CMAKE_SHARED_LINKER_FLAGS_RELEASE} /LTCG")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} /LTCG")
endif()

if(MSVC AND LIS_STATIC_MSVC_RUNTIME)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# MSVC defaults to system locale (e.g. GBK/936) for source encoding.
# Force UTF-8 so Chinese string literals survive compilation.
if(MSVC)
    add_compile_options(/utf-8 /MP /W3 /wd4996)
endif()

if(WIN32)
    set(LIS_WIN7_COMPAT_DEFINITIONS
        WINVER=0x0601
        _WIN32_WINNT=0x0601
        NTDDI_VERSION=0x06010000
    )
endif()

add_library(sqlite3_amalgamation STATIC
    external/sqlite/sqlite3.c
)
target_include_directories(sqlite3_amalgamation SYSTEM PUBLIC external/sqlite)
target_compile_definitions(sqlite3_amalgamation PRIVATE
    SQLITE_DEFAULT_FOREIGN_KEYS=1
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_THREADSAFE=1
    ${LIS_WIN7_COMPAT_DEFINITIONS}
)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(sqlite3_amalgamation PRIVATE -Wno-stringop-overread)
endif()

# ── Core library ──────────────────────────────────────────────
# Shared business/query implementation. Non-Windows builds test pure logic;
# database access remains Windows-only.
add_library(search_core STATIC
    src/login_core.cpp
    src/login_source.cpp
    src/search_core.cpp
    src/regular_report_audit.cpp
    src/barcode_report_matching.cpp
    src/barcode_report_query.cpp
    src/search_app.cpp
    src/search_controller.cpp
    src/search_text.cpp
    src/app_settings.cpp
    src/trend_core.cpp
    src/log.cpp
    src/query_diagnostics.cpp
    src/tat_statistics_core.cpp
)
target_include_directories(search_core PUBLIC src)
target_compile_definitions(search_core PUBLIC UNICODE _UNICODE ${LIS_WIN7_COMPAT_DEFINITIONS})

if(WIN32)
    target_link_libraries(search_core PUBLIC odbc32)
    target_link_libraries(search_core PUBLIC bcrypt)
elseif(NOT APPLE)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    target_link_libraries(search_core PUBLIC OpenSSL::Crypto)
endif()

add_library(update_inflate STATIC
    external/miniz/miniz.c
    external/miniz/miniz_tinfl.c
)
target_include_directories(update_inflate SYSTEM PUBLIC external/miniz)
target_compile_definitions(update_inflate PUBLIC
    MINIZ_NO_ARCHIVE_APIS MINIZ_NO_DEFLATE_APIS MINIZ_NO_STDIO MINIZ_NO_ZLIB_APIS)

add_library(update_core STATIC
    src/update_manifest.cpp
    src/update_source.cpp
    src/update_database.cpp
    src/update_package.cpp
)
target_include_directories(update_core PUBLIC src)
target_compile_definitions(update_core PUBLIC UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
target_link_libraries(update_core PRIVATE update_inflate)
if(WIN32)
    target_sources(update_core PRIVATE src/update_updater.cpp)
    target_link_libraries(update_core PUBLIC advapi32 urlmon odbc32 ole32)
endif()

if(WIN32)
# ── Shared UI library ──────────────────────────────────────────
# Compiled once, linked by both result_search and main_app.
add_library(search_ui_core STATIC
    src/app_settings_io.cpp
    src/search_input_view_model.cpp
    src/search_ui_events.cpp
    src/search_ui_presenter.cpp
    src/search_settings_dialog.cpp
    src/search_ui_layout.cpp
    src/page_feedback.cpp
    src/window_task.cpp
    src/trend_window.cpp
    src/trend_chart_renderer.cpp
    src/quality_control_chart_renderer.cpp
    src/xlsx_writer.cpp
)
target_include_directories(search_ui_core PUBLIC src resource)
target_compile_definitions(search_ui_core PUBLIC UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
target_link_libraries(search_ui_core PUBLIC search_core comctl32 comdlg32 gdiplus shell32 ole32)
target_precompile_headers(search_ui_core PRIVATE
    <windows.h>
    <commctrl.h>
    <string>
    <vector>
)

set(LIS_LABELPRINT_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../020 LabelPrint/LabelPrint"
    CACHE PATH "Fallback path to the LabelPrint source project")
set(LIS_HAS_LABELPRINT OFF)
set(LIS_LABELPRINT_TARGET "")

find_package(LabelPrint 1.2 CONFIG QUIET)
if(TARGET LabelPrint::labelprint)
    set(LIS_HAS_LABELPRINT ON)
    set(LIS_LABELPRINT_TARGET LabelPrint::labelprint)
    message(STATUS "Using LabelPrint package")
elseif(EXISTS "${LIS_LABELPRINT_DIR}/CMakeLists.txt")
    set(LABELPRINT_BUILD_DEMO OFF CACHE BOOL "Build LabelPrint demo executable" FORCE)
    set(LABELPRINT_BUILD_TESTS OFF CACHE BOOL "Build LabelPrint tests" FORCE)
    if(WIN32)
        set(LABELPRINT_WIN7_COMPAT ON CACHE BOOL "Build LabelPrint with Windows 7 compatibility" FORCE)
    endif()
    if(MSVC AND LIS_STATIC_MSVC_RUNTIME)
        set(LABELPRINT_STATIC_MSVC_RUNTIME ON CACHE BOOL "Link LabelPrint static MSVC runtime" FORCE)
    endif()
    add_subdirectory("${LIS_LABELPRINT_DIR}" "${CMAKE_BINARY_DIR}/labelprint" EXCLUDE_FROM_ALL)
    if(TARGET LabelPrint::labelprint)
        set(LIS_HAS_LABELPRINT ON)
        set(LIS_LABELPRINT_TARGET LabelPrint::labelprint)
    elseif(TARGET labelprint)
        set(LIS_HAS_LABELPRINT ON)
        set(LIS_LABELPRINT_TARGET labelprint)
    endif()
    if(LIS_HAS_LABELPRINT)
        message(STATUS "Using LabelPrint source from ${LIS_LABELPRINT_DIR}")
    endif()
else()
    message(STATUS "LabelPrint package not found and fallback source not found at ${LIS_LABELPRINT_DIR}; barcode printing is disabled.")
endif()

# ── Win32 frontend ────────────────────────────────────────────
add_executable(result_search WIN32
    src/main.cpp
    resource/app.rc
)
target_include_directories(result_search PRIVATE src resource)
target_compile_definitions(result_search PRIVATE UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
target_link_libraries(result_search PRIVATE search_ui_core search_core comctl32 comdlg32 gdiplus shell32 ole32)

if(MINGW)
    target_link_options(result_search PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

add_library(login_source_runtime STATIC src/login_source_win32.cpp src/login_adoption.cpp)
target_include_directories(login_source_runtime PUBLIC src)
target_compile_definitions(login_source_runtime PRIVATE NOMINMAX)
target_link_libraries(login_source_runtime PUBLIC search_core update_core wbemuuid ole32 oleaut32 shell32 advapi32 version)

# ── Main application (Win32 MDI shell) ────────────────────────
set(LIS_REGULAR_REPORT_SOURCES
    src/blood_module.cpp  # Provides the shared LIS history window.
    src/regular_report_barcode_range.cpp
    src/regular_report_cancel_audit_dialog.cpp
    src/regular_report_comparison.cpp
    src/regular_report_manual_review.cpp
    src/regular_report_module.cpp
    src/regular_report_notification.cpp
    src/regular_report_result_editor.cpp
    src/regular_report_tracking.cpp
    src/regular_report_tracking_window.cpp
    src/regular_report_utils.cpp
    src/regular_report_picture.cpp
)

add_executable(main_app WIN32
    src/login_database.cpp
    src/login_dialog.cpp
    src/login_source_guard.cpp
    src/main_frame.cpp
    src/single_instance.cpp
    src/menu_toolbar.cpp
    src/backup_blood_statistics_module.cpp
    src/barcode_label_printing.cpp
    src/barcode_module.cpp
    src/emergency_statistics_module.cpp
    src/hiv_statistics_module.cpp
    src/immune_duplicate_statistics_module.cpp
    src/massive_transfusion_statistics_module.cpp
    src/machine_picker_popup.cpp
    src/mchc_correction_module.cpp
    src/microbiology_report_barcode_range.cpp
    src/microbiology_report_module.cpp
    src/microbiology_report_utils.cpp
    src/microbiology_report_picture.cpp
    src/outpatient_query_module.cpp
    src/phone_directory_module.cpp
    src/quality_control_module.cpp
    src/quality_control_settings_dialog.cpp
    src/quality_control_store.cpp
    src/query_module.cpp
    ${LIS_REGULAR_REPORT_SOURCES}
    src/scheduled_result_check_core.cpp
    src/scheduled_result_check_module.cpp
    src/scheduled_result_check_store.cpp
    src/specimen_sign_module.cpp
    src/settings_module.cpp
    src/tat_statistics_module.cpp
    src/transfusion_order_statistics_module.cpp
    src/search_splitter.cpp
    src/tinflate.cpp
    src/crash_handler.cpp
    resource/app.rc
)
set_target_properties(main_app PROPERTIES OUTPUT_NAME lis_workbench)
target_include_directories(main_app PRIVATE src resource)
target_compile_definitions(main_app PRIVATE UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
target_sources(main_app PRIVATE external/miniz/license.rc)
target_include_directories(main_app PRIVATE external/miniz)
target_link_libraries(main_app PRIVATE login_source_runtime search_ui_core search_core update_core sqlite3_amalgamation comctl32 comdlg32 gdiplus shell32 ole32 uxtheme iphlpapi ws2_32 winspool dbghelp shlwapi xmllite)
if(WIN32)
    target_link_libraries(main_app PRIVATE dwmapi)
endif()
if(LIS_HAS_LABELPRINT)
    target_sources(main_app PRIVATE src/microbiology_label_template.cpp src/microbiology_label_render.cpp)
    target_compile_definitions(main_app PRIVATE LIS_HAS_LABELPRINT=1)
    if(TARGET labelprint)
        target_compile_definitions(labelprint PRIVATE ${LIS_WIN7_COMPAT_DEFINITIONS})
    endif()
    target_link_libraries(main_app PRIVATE ${LIS_LABELPRINT_TARGET})
endif()

# MSVC auto-generates manifest; conflict with app.rc. Disable.
if(MSVC)
    target_link_options(main_app PRIVATE /MANIFEST:NO)
endif()

if(MINGW)
    target_link_options(main_app PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

# ── Standalone updater ────────────────────────────────────────
add_executable(updater
    src/updater_main.cpp
    resource/updater.rc
    external/miniz/license.rc
)
set_target_properties(updater PROPERTIES OUTPUT_NAME Updater)
target_include_directories(updater PRIVATE src resource external/miniz)
target_compile_definitions(updater PRIVATE UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
target_link_libraries(updater PRIVATE update_core shell32 ole32)
if(MSVC)
    target_link_options(updater PRIVATE /MANIFEST:NO)
endif()
if(MINGW)
    target_link_options(updater PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

endif() # Windows frontends, UI dependencies and updater

if(BUILD_TESTING)
    add_executable(update_database_tests tests/update_database_test.cpp)
    target_link_libraries(update_database_tests PRIVATE update_core)
    add_test(NAME update_database_tests COMMAND update_database_tests)
    add_executable(update_package_tests tests/update_package_test.cpp)
    target_link_libraries(update_package_tests PRIVATE update_core)
    find_program(DB_UPDATE_POWERSHELL_EXECUTABLE NAMES pwsh powershell)
    if(LIS_REQUIRE_RELEASE_TESTS AND NOT DB_UPDATE_POWERSHELL_EXECUTABLE)
        message(FATAL_ERROR "PowerShell is required for db_update_upload_offline_tests")
    elseif(NOT DB_UPDATE_POWERSHELL_EXECUTABLE)
        message(STATUS "Excluded db_update_upload_offline_tests: PowerShell not found")
    endif()
    if(DB_UPDATE_POWERSHELL_EXECUTABLE)
        add_test(NAME db_update_upload_offline_tests
            COMMAND ${DB_UPDATE_POWERSHELL_EXECUTABLE} -NoProfile -NonInteractive -File
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/db_update_upload_test.ps1)
    endif()
    if(LIS_REQUIRE_RELEASE_TESTS OR NOT CMAKE_CROSSCOMPILING)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
    else()
        find_package(Python3 COMPONENTS Interpreter QUIET)
    endif()
    if(NOT Python3_FOUND)
        message(STATUS "Excluded db_update_package_tests and ZIP fixtures: Python not found")
    endif()
    if(Python3_FOUND)
        add_test(NAME db_update_package_tests
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/db_update_package_test.py)
        if(NOT CMAKE_CROSSCOMPILING)
            add_test(NAME update_package_tests
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/update_package_test.py $<TARGET_FILE:update_package_tests>)
        endif()
        if(WIN32)
            add_executable(update_updater_tests tests/update_updater_test.cpp resource/updater.rc)
            target_include_directories(update_updater_tests PRIVATE resource)
            target_link_libraries(update_updater_tests PRIVATE update_core)
            if(MSVC)
                target_link_options(update_updater_tests PRIVATE /MANIFEST:NO)
            endif()
            add_dependencies(update_updater_tests updater)
            if(MINGW)
                target_link_options(update_updater_tests PRIVATE -municode -static -static-libgcc -static-libstdc++)
            endif()
            if(NOT CMAKE_CROSSCOMPILING)
                add_test(NAME update_updater_tests
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/update_updater_test.py
                        $<TARGET_FILE:update_updater_tests> $<TARGET_FILE:updater>)
            endif()
        endif()
    endif()
    add_executable(regular_report_comparison_tests
        tests/regular_report_comparison_test.cpp
        src/regular_report_comparison.cpp
    )
    target_include_directories(regular_report_comparison_tests PRIVATE src)
    add_test(NAME regular_report_comparison_tests COMMAND regular_report_comparison_tests)

    add_executable(regular_report_tracking_tests
        tests/regular_report_tracking_test.cpp
        src/regular_report_tracking.cpp
    )
    target_include_directories(regular_report_tracking_tests PRIVATE src)
    add_test(NAME regular_report_tracking_tests COMMAND regular_report_tracking_tests)

    add_executable(microbiology_quick_machine_tests
        tests/microbiology_quick_machine_test.cpp
        src/search_text.cpp
    )
    target_include_directories(microbiology_quick_machine_tests PRIVATE src)
    add_test(NAME microbiology_quick_machine_tests COMMAND microbiology_quick_machine_tests)
    if(LIS_HAS_LABELPRINT AND WIN32)
        add_executable(microbiology_label_tests
            tests/microbiology_label_test.cpp
            src/search_text.cpp
            src/microbiology_label_template.cpp
            src/microbiology_label_render.cpp
            src/microbiology_report_barcode_range.cpp
        )
        target_include_directories(microbiology_label_tests PRIVATE src)
        target_link_libraries(microbiology_label_tests PRIVATE ${LIS_LABELPRINT_TARGET})
        add_test(NAME microbiology_label_tests COMMAND microbiology_label_tests)
    endif()
    add_executable(regular_report_machine_tests
        tests/regular_report_machine_test.cpp
        src/search_text.cpp
    )
    target_include_directories(regular_report_machine_tests PRIVATE src)
    add_test(NAME regular_report_machine_tests COMMAND regular_report_machine_tests)

    add_executable(regular_report_barcode_range_tests
        tests/regular_report_barcode_range_test.cpp
        src/regular_report_barcode_range.cpp
    )
    target_include_directories(regular_report_barcode_range_tests PRIVATE src)
    add_test(NAME regular_report_barcode_range_tests COMMAND regular_report_barcode_range_tests)

    add_executable(regular_report_audit_tests
        tests/regular_report_audit_test.cpp
    )
    target_include_directories(regular_report_audit_tests PRIVATE src)
    target_link_libraries(regular_report_audit_tests PRIVATE search_core)
    add_test(NAME regular_report_audit_tests COMMAND regular_report_audit_tests)

    add_executable(scheduled_result_check_tests
        tests/scheduled_result_check_test.cpp
        src/scheduled_result_check_core.cpp
    )
    target_include_directories(scheduled_result_check_tests PRIVATE src)
    add_test(NAME scheduled_result_check_tests COMMAND scheduled_result_check_tests)

    add_executable(transfusion_order_core_tests tests/transfusion_order_statistics_test.cpp)
    target_link_libraries(transfusion_order_core_tests PRIVATE search_core)
    add_test(NAME transfusion_order_core_tests COMMAND transfusion_order_core_tests)

    add_executable(barcode_report_matching_tests tests/barcode_report_matching_test.cpp)
    target_link_libraries(barcode_report_matching_tests PRIVATE search_core)
    add_test(NAME barcode_report_matching_tests COMMAND barcode_report_matching_tests)

    add_executable(search_datetime_tests tests/search_datetime_test.cpp)
    target_link_libraries(search_datetime_tests PRIVATE search_core)
    add_test(NAME search_datetime_tests COMMAND search_datetime_tests)

    add_executable(tat_statistics_tests tests/tat_statistics_test.cpp)
    target_link_libraries(tat_statistics_tests PRIVATE search_core)
    add_test(NAME tat_statistics_tests COMMAND tat_statistics_tests)
    add_executable(tat_no_log_tests tests/tat_no_log_test.cpp)
    target_link_libraries(tat_no_log_tests PRIVATE search_core)
    add_test(NAME tat_no_log_tests COMMAND tat_no_log_tests)

    add_executable(massive_transfusion_core_tests
        tests/massive_transfusion_statistics_test.cpp
    )
    target_include_directories(massive_transfusion_core_tests PRIVATE src)
    target_link_libraries(massive_transfusion_core_tests PRIVATE search_core)
    add_test(NAME massive_transfusion_core_tests COMMAND massive_transfusion_core_tests)

    add_executable(xlsx_writer_tests
        tests/xlsx_writer_test.cpp
        src/xlsx_writer.cpp
    )
    target_include_directories(xlsx_writer_tests PRIVATE src)
    add_test(NAME xlsx_writer_tests COMMAND xlsx_writer_tests)

    if(WIN32)
        add_executable(single_instance_tests tests/single_instance_test.cpp src/single_instance.cpp)
        target_link_libraries(single_instance_tests PRIVATE search_core user32 shell32)
        add_test(NAME single_instance_tests COMMAND single_instance_tests)
        set_tests_properties(single_instance_tests PROPERTIES TIMEOUT 30)
        add_executable(login_source_runtime_tests tests/login_source_win32_test.cpp src/login_database.cpp)
        target_link_libraries(login_source_runtime_tests PRIVATE login_source_runtime search_ui_core)
        add_test(NAME login_source_runtime_tests COMMAND login_source_runtime_tests)
        add_executable(login_source_guard_tests tests/login_source_guard_test.cpp src/login_source_guard.cpp resource/app.rc)
        target_include_directories(login_source_guard_tests PRIVATE resource)
        target_link_libraries(login_source_guard_tests PRIVATE search_ui_core search_core)
        if(MSVC)
            target_link_options(login_source_guard_tests PRIVATE /MANIFEST:NO)
        endif()
        add_test(NAME login_source_guard_tests COMMAND login_source_guard_tests)
        set_tests_properties(login_source_guard_tests PROPERTIES TIMEOUT 30)
        add_executable(login_adoption_tests tests/login_adoption_test.cpp src/login_adoption.cpp)
        target_link_libraries(login_adoption_tests PRIVATE search_core)
        add_test(NAME login_adoption_tests COMMAND login_adoption_tests)
        add_executable(login_database_tests tests/login_database_test.cpp src/login_database.cpp)
        target_link_libraries(login_database_tests PRIVATE search_core)
        target_compile_definitions(login_database_tests PRIVATE NOMINMAX)
        add_test(NAME login_database_tests COMMAND login_database_tests)
        add_executable(login_dialog_tests tests/login_dialog_test.cpp src/login_dialog.cpp resource/app.rc)
        target_include_directories(login_dialog_tests PRIVATE resource)
        if(MSVC)
            target_link_options(login_dialog_tests PRIVATE /MANIFEST:NO)
        endif()
        target_link_libraries(login_dialog_tests PRIVATE search_ui_core search_core)
        add_test(NAME login_dialog_tests COMMAND login_dialog_tests)
        set_tests_properties(login_dialog_tests PROPERTIES TIMEOUT 15)
        add_executable(window_task_tests
            tests/window_task_test.cpp
            src/window_task.cpp
        )
        target_include_directories(window_task_tests PRIVATE src)
        target_compile_definitions(window_task_tests PRIVATE
            UNICODE _UNICODE NOMINMAX ${LIS_WIN7_COMPAT_DEFINITIONS})
        add_test(NAME window_task_tests COMMAND window_task_tests)
        add_test(NAME window_task_failure_probe COMMAND window_task_tests --fail-worker)
        set_tests_properties(window_task_tests window_task_failure_probe PROPERTIES TIMEOUT 30)
        set_tests_properties(window_task_failure_probe PROPERTIES WILL_FAIL TRUE)
        add_executable(regular_report_compact_tests
            tests/regular_report_compact_test.cpp
            ${LIS_REGULAR_REPORT_SOURCES}
            src/login_database.cpp
            src/barcode_label_printing.cpp
            src/search_splitter.cpp
            resource/app.rc
        )
        target_link_libraries(regular_report_compact_tests PRIVATE search_ui_core uxtheme winspool iphlpapi shlwapi xmllite)
        if(MSVC)
            target_link_options(regular_report_compact_tests PRIVATE /MANIFEST:NO)
        endif()
        add_test(NAME regular_report_compact_tests COMMAND regular_report_compact_tests)
        set_tests_properties(regular_report_compact_tests PROPERTIES TIMEOUT 30)
    endif()
    add_executable(log_tests tests/log_test.cpp)
    target_link_libraries(log_tests PRIVATE search_core)
    add_test(NAME log_tests COMMAND log_tests)
    add_executable(login_source_tests tests/login_source_test.cpp)
    target_link_libraries(login_source_tests PRIVATE search_core)
    add_test(NAME login_source_tests COMMAND login_source_tests)
    add_executable(login_core_tests tests/login_core_test.cpp)
    target_link_libraries(login_core_tests PRIVATE search_core)
    add_test(NAME login_core_tests COMMAND login_core_tests)
    if(MINGW)
        foreach(login_test barcode_report_matching_tests single_instance_tests login_source_runtime_tests login_source_guard_tests login_core_tests login_source_tests login_adoption_tests login_database_tests login_dialog_tests window_task_tests regular_report_compact_tests)
            target_link_options(${login_test} PRIVATE -static -static-libgcc -static-libstdc++)
        endforeach()
    endif()
    # One dependency target avoids CI silently forgetting newly added executables.
    get_property(lis_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    list(FILTER lis_test_targets INCLUDE REGEX "_tests$")
    add_custom_target(lis_tests DEPENDS ${lis_test_targets})

    if(LIS_REQUIRE_RELEASE_TESTS)
        set(LIS_REQUIRED_TESTS
            single_instance_tests
            login_source_tests login_adoption_tests login_source_guard_tests login_source_runtime_tests
            login_core_tests
            login_database_tests
            login_dialog_tests
            update_database_tests update_package_tests update_updater_tests db_update_upload_offline_tests
            db_update_package_tests regular_report_comparison_tests regular_report_tracking_tests
            microbiology_quick_machine_tests microbiology_label_tests regular_report_barcode_range_tests
            regular_report_audit_tests
            regular_report_machine_tests regular_report_compact_tests
            scheduled_result_check_tests transfusion_order_core_tests search_datetime_tests barcode_report_matching_tests
            tat_statistics_tests tat_no_log_tests massive_transfusion_core_tests xlsx_writer_tests
            window_task_tests window_task_failure_probe log_tests)
        foreach(test_name IN LISTS LIS_REQUIRED_TESTS)
            if(NOT TEST ${test_name})
                message(FATAL_ERROR "Required release test is not registered: ${test_name}")
            endif()
        endforeach()
        file(WRITE "${CMAKE_BINARY_DIR}/required_release_tests.cmake"
            "set(LIS_REQUIRED_TESTS ${LIS_REQUIRED_TESTS})\n")
    else()
        file(REMOVE "${CMAKE_BINARY_DIR}/required_release_tests.cmake")
    endif()
    if(NOT WIN32)
        message(STATUS "Native core tests only: Windows UI/WindowTask, ODBC connection diagnostics and LabelPrint tests excluded")
    elseif(CMAKE_CROSSCOMPILING)
        message(STATUS "Cross-built Windows tests are compile checks only; run CTest on Windows for release verification")
    endif()

endif()

# ── Qt 5.15 frontend (opt-in) ─────────────────────────────────
option(BUILD_QT_GUI "Build Qt 5.15 GUI" OFF)

if(BUILD_QT_GUI)
    find_package(Qt5 REQUIRED COMPONENTS Widgets Concurrent)

    add_executable(result_search_qt WIN32
        src_qt/main.cpp
        src_qt/main_window.cpp
        src_qt/settings_dialog.cpp
        src_qt/trend_window.cpp
        src_qt/resources.qrc
    )
    set_target_properties(result_search_qt PROPERTIES AUTOMOC ON)
    target_include_directories(result_search_qt PRIVATE src src_qt)
    target_link_libraries(result_search_qt PRIVATE search_core Qt5::Widgets Qt5::WinMain Qt5::Concurrent)
endif()
