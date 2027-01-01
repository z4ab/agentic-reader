find_package(doctest CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# Later test targets also link the reader_core static library (tasks/VERIFY.md).

# The app's manifest, in every program of this folder, so that the tests run with the app's code
# page. Runs at the end of the folder, for the programs added below too.
function(add_manifests)
    get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            target_sources(${target} PRIVATE ${PROJECT_SOURCE_DIR}/app/windows/agentic-reader.manifest)
        endif()
    endforeach()
endfunction()
if(WIN32)
    cmake_language(DEFER CALL add_manifests)
endif()

# A bash script that greps the source tree (needs python3 for the sidecar part).
if(NOT WIN32)
    add_test(NAME branding COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_branding.sh ${PROJECT_SOURCE_DIR})
endif()

add_executable(test_chat_list test_chat_list.cpp)
target_link_libraries(test_chat_list PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME chat_list COMMAND test_chat_list)

add_executable(test_chat_list_attach test_chat_list_attach.cpp)
target_link_libraries(test_chat_list_attach PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME chat_list_attach COMMAND test_chat_list_attach)

add_executable(test_chat_list_stopped test_chat_list_stopped.cpp)
target_link_libraries(test_chat_list_stopped PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME chat_list_stopped COMMAND test_chat_list_stopped)

add_executable(test_citations test_citations.cpp)
target_link_libraries(test_citations PRIVATE doctest::doctest reader_core)
add_test(NAME citations COMMAND test_citations)

add_executable(test_citations_replies test_citations_replies.cpp)
target_link_libraries(test_citations_replies PRIVATE doctest::doctest reader_core)
add_test(NAME citations_replies COMMAND test_citations_replies)

add_executable(test_error_ux test_error_ux.cpp)
target_compile_definitions(test_error_ux PRIVATE PROTOCOL_MD_PATH="${PROJECT_SOURCE_DIR}/sidecar/PROTOCOL.md")
target_link_libraries(test_error_ux PRIVATE doctest::doctest reader_core)
add_test(NAME error_ux COMMAND test_error_ux)

# The programs that must embed the manifest: the app and every program of this folder. Written at
# the end of the folder, so that it has the programs added below too.
function(list_programs)
    get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    set(programs "$<TARGET_FILE:agentic-reader>\n")
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            string(APPEND programs "$<TARGET_FILE:${target}>\n")
        endif()
    endforeach()
    file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/programs-$<CONFIG>.txt CONTENT "${programs}")
endfunction()
cmake_language(DEFER CALL list_programs)

add_executable(test_file_names test_file_names.cpp)
target_compile_definitions(test_file_names PRIVATE
    APP_MANIFEST_PATH="${PROJECT_SOURCE_DIR}/app/windows/agentic-reader.manifest"
    EXECUTABLES_LIST="${CMAKE_CURRENT_BINARY_DIR}/programs-$<CONFIG>.txt"
    TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_file_names PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME file_names COMMAND test_file_names)

# Not on macOS, whose file system refuses names that are not valid text.
if(NOT APPLE)
    add_executable(test_file_names_invalid test_file_names_invalid.cpp)
    target_compile_definitions(test_file_names_invalid PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    target_link_libraries(test_file_names_invalid PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
    add_test(NAME file_names_invalid COMMAND test_file_names_invalid)
endif()

add_executable(test_find test_find.cpp)
target_compile_definitions(test_find PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_find PRIVATE doctest::doctest reader_core)
add_test(NAME find COMMAND test_find)

# Checks the files in packaging/linux (needs python3 with PyYAML: apt install python3-yaml).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME flatpak COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/test_flatpak.py ${PROJECT_SOURCE_DIR})
endif()

add_executable(test_highlight_shape test_highlight_shape.cpp)
target_compile_definitions(test_highlight_shape PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_highlight_shape PRIVATE doctest::doctest reader_core)
add_test(NAME highlight_shape COMMAND test_highlight_shape)

add_executable(test_highlights test_highlights.cpp)
target_compile_definitions(test_highlights PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_highlights PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME highlights COMMAND test_highlights)

add_executable(test_highlights_edge test_highlights_edge.cpp)
target_link_libraries(test_highlights_edge PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME highlights_edge COMMAND test_highlights_edge)

add_executable(test_instructions test_instructions.cpp)
target_link_libraries(test_instructions PRIVATE doctest::doctest reader_core)
add_test(NAME instructions COMMAND test_instructions)

add_executable(test_instructions_save test_instructions_save.cpp)
target_link_libraries(test_instructions_save PRIVATE doctest::doctest reader_core)
add_test(NAME instructions_save COMMAND test_instructions_save)

add_executable(test_layout_detect test_layout_detect.cpp)
target_link_libraries(test_layout_detect PRIVATE doctest::doctest reader_core)
add_test(NAME layout_detect COMMAND test_layout_detect)

add_executable(test_link_download test_link_download.cpp)
target_compile_definitions(test_link_download PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_link_download PRIVATE doctest::doctest reader_core)
add_test(NAME link_download COMMAND test_link_download)

add_executable(test_markdown test_markdown.cpp)
target_link_libraries(test_markdown PRIVATE doctest::doctest reader_core)
add_test(NAME markdown COMMAND test_markdown)

add_executable(test_open_files test_open_files.cpp)
target_compile_definitions(test_open_files PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_open_files PRIVATE doctest::doctest reader_core)
add_test(NAME open_files COMMAND test_open_files)

add_executable(test_page_cache test_page_cache.cpp)
target_link_libraries(test_page_cache PRIVATE doctest::doctest reader_core)
add_test(NAME page_cache COMMAND test_page_cache)

add_executable(test_page_layout test_page_layout.cpp)
target_link_libraries(test_page_layout PRIVATE doctest::doctest reader_core)
add_test(NAME page_layout COMMAND test_page_layout)

add_executable(test_pdf_document test_pdf_document.cpp)
target_compile_definitions(test_pdf_document PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_pdf_document PRIVATE doctest::doctest reader_core)
add_test(NAME pdf_document COMMAND test_pdf_document)

add_executable(test_pdf_links test_pdf_links.cpp)
target_compile_definitions(test_pdf_links PRIVATE APP_SRC_DIR="${PROJECT_SOURCE_DIR}/app/src" TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_pdf_links PRIVATE doctest::doctest reader_core)
add_test(NAME pdf_links COMMAND test_pdf_links)

add_executable(test_pdf_links_hostile test_pdf_links_hostile.cpp)
target_link_libraries(test_pdf_links_hostile PRIVATE doctest::doctest reader_core)
add_test(NAME pdf_links_hostile COMMAND test_pdf_links_hostile)

add_executable(test_pdf_tools_notice test_pdf_tools_notice.cpp)
target_link_libraries(test_pdf_tools_notice PRIVATE doctest::doctest reader_core)
add_test(NAME pdf_tools_notice COMMAND test_pdf_tools_notice)

add_executable(test_pdf_view_nav test_pdf_view_nav.cpp)
target_link_libraries(test_pdf_view_nav PRIVATE doctest::doctest reader_core)
add_test(NAME pdf_view_nav COMMAND test_pdf_view_nav)

add_executable(test_poppler test_poppler.cpp)
target_compile_definitions(test_poppler PRIVATE SAMPLE_PDF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/data/sample.pdf")
target_link_libraries(test_poppler PRIVATE doctest::doctest reader_core)
add_test(NAME poppler COMMAND test_poppler)

add_executable(test_project test_project.cpp)
target_link_libraries(test_project PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME project COMMAND test_project)

add_executable(test_project_panel test_project_panel.cpp)
target_link_libraries(test_project_panel PRIVATE doctest::doctest reader_core)
add_test(NAME project_panel COMMAND test_project_panel)

add_executable(test_project_transcript test_project_transcript.cpp)
target_link_libraries(test_project_transcript PRIVATE doctest::doctest reader_core)
add_test(NAME project_transcript COMMAND test_project_transcript)

add_executable(test_protocol_cpp test_protocol_cpp.cpp)
target_compile_definitions(test_protocol_cpp PRIVATE PROTOCOL_MD_PATH="${PROJECT_SOURCE_DIR}/sidecar/PROTOCOL.md")
target_link_libraries(test_protocol_cpp PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME protocol_cpp COMMAND test_protocol_cpp)

add_executable(test_reader_context test_reader_context.cpp)
target_compile_definitions(test_reader_context PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_reader_context PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME reader_context COMMAND test_reader_context)

add_executable(test_reader_links test_reader_links.cpp)
target_link_libraries(test_reader_links PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME reader_links COMMAND test_reader_links)
# A test that blocks on a FIFO ends its own child. This is the backstop.
set_tests_properties(reader_links PROPERTIES TIMEOUT 300)

add_executable(test_reading_position test_reading_position.cpp)
target_link_libraries(test_reading_position PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME reading_position COMMAND test_reading_position)

add_executable(test_safe_file test_safe_file.cpp)
target_link_libraries(test_safe_file PRIVATE doctest::doctest reader_core)
add_test(NAME safe_file COMMAND test_safe_file)

add_executable(test_search_open test_search_open.cpp)
target_compile_definitions(test_search_open PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_search_open PRIVATE doctest::doctest reader_core)
add_test(NAME search_open COMMAND test_search_open)

add_executable(test_selection test_selection.cpp)
target_compile_definitions(test_selection PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_selection PRIVATE doctest::doctest reader_core)
add_test(NAME selection COMMAND test_selection)

add_executable(test_settings test_settings.cpp)
target_link_libraries(test_settings PRIVATE doctest::doctest reader_core)
add_test(NAME settings COMMAND test_settings)

# The packaged sidecar folder. Linux has its own layout.
if(WIN32 OR APPLE)
    add_executable(test_sidecar_beside test_sidecar_beside.cpp)
    target_link_libraries(test_sidecar_beside PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_beside COMMAND test_sidecar_beside)
endif()

# The fake sidecar is a POSIX shell script.
if(NOT WIN32)
    add_executable(test_sidecar_client test_sidecar_client.cpp)
    target_link_libraries(test_sidecar_client PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_client COMMAND test_sidecar_client)
endif()

add_executable(test_sidecar_env test_sidecar_env.cpp)
target_link_libraries(test_sidecar_env PRIVATE doctest::doctest reader_core)
add_test(NAME sidecar_env COMMAND test_sidecar_env)

# The packaged folder layout of the Flatpak.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_sidecar_packaged test_sidecar_packaged.cpp)
    target_link_libraries(test_sidecar_packaged PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_packaged COMMAND test_sidecar_packaged)
endif()

if(NOT WIN32)
    add_executable(test_sidecar_log test_sidecar_log.cpp)
    target_link_libraries(test_sidecar_log PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_log COMMAND test_sidecar_log)
endif()

if(NOT WIN32)
    add_executable(test_sidecar_restart test_sidecar_restart.cpp)
    target_link_libraries(test_sidecar_restart PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_restart COMMAND test_sidecar_restart)
endif()

if(NOT WIN32)
    add_executable(test_sidecar_shutdown test_sidecar_shutdown.cpp)
    target_link_libraries(test_sidecar_shutdown PRIVATE doctest::doctest reader_core)
    add_test(NAME sidecar_shutdown COMMAND test_sidecar_shutdown)
endif()

add_executable(test_smoke test_smoke.cpp)
target_compile_features(test_smoke PRIVATE cxx_std_20)
target_link_libraries(test_smoke PRIVATE doctest::doctest)
add_test(NAME smoke COMMAND test_smoke)

add_executable(test_text_layer test_text_layer.cpp)
target_compile_definitions(test_text_layer PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_text_layer PRIVATE doctest::doctest reader_core)
add_test(NAME text_layer COMMAND test_text_layer)

add_executable(test_text_requests test_text_requests.cpp)
target_compile_definitions(test_text_requests PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_text_requests PRIVATE doctest::doctest nlohmann_json::nlohmann_json reader_core)
add_test(NAME text_requests COMMAND test_text_requests)

add_executable(test_text_requests_view test_text_requests_view.cpp)
target_compile_definitions(test_text_requests_view PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_link_libraries(test_text_requests_view PRIVATE doctest::doctest reader_core)
add_test(NAME text_requests_view COMMAND test_text_requests_view)

add_executable(test_tool_format test_tool_format.cpp)
target_link_libraries(test_tool_format PRIVATE doctest::doctest reader_core)
add_test(NAME tool_format COMMAND test_tool_format)

add_executable(test_usage_format test_usage_format.cpp)
target_link_libraries(test_usage_format PRIVATE doctest::doctest reader_core)
add_test(NAME usage_format COMMAND test_usage_format)
