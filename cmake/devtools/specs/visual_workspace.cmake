# Mirror the product QML module for specs that instantiate its components.
set(MIACODE_QML_SPEC_IMPORT_ROOT "${CMAKE_CURRENT_BINARY_DIR}/qml_spec_imports")
set(_miacode_qml_spec_module_dir "${MIACODE_QML_SPEC_IMPORT_ROOT}/MiaCode/UI")
set(_miacode_qml_spec_qmldir "module MiaCode.UI\n")
foreach(qml_file IN LISTS MIACODE_UI_QML_FILES)
    get_filename_component(_qml_name "${qml_file}" NAME)
    get_filename_component(_qml_type "${qml_file}" NAME_WE)
    if (_qml_name STREQUAL "Theme.qml")
        string(APPEND _miacode_qml_spec_qmldir "singleton ${_qml_type} 1.0 ${_qml_name}\n")
    else()
        string(APPEND _miacode_qml_spec_qmldir "${_qml_type} 1.0 ${_qml_name}\n")
    endif()
    configure_file("${qml_file}" "${_miacode_qml_spec_module_dir}/${_qml_name}" COPYONLY)
endforeach()
foreach(icon_file IN LISTS MIACODE_UI_ICON_FILES)
    get_filename_component(_icon_name "${icon_file}" NAME)
    configure_file("${icon_file}" "${_miacode_qml_spec_module_dir}/icons/${_icon_name}" COPYONLY)
endforeach()
file(WRITE "${_miacode_qml_spec_module_dir}/qmldir" "${_miacode_qml_spec_qmldir}")
configure_file(src/app/ui/editor/VisualChartCommands.js "${_miacode_qml_spec_module_dir}/VisualChartCommands.js" COPYONLY)
configure_file("${MIACODE_THEME_PALETTE_SCRIPT}" "${_miacode_qml_spec_module_dir}/ThemePalettes.js" COPYONLY)

miacode_add_dev_tool(visual_chart_workspace_spec TEST
    SOURCES
        src/tools/editor/VisualChartWorkspaceSpec.cpp
        resources/app_icons.qrc
        src/app/ui/preview/NoteImageProvider.cpp
        src/app/ui/drop/ChartDropBridge.cpp
        src/app/ui/document/DocumentModel.cpp
        src/app/ui/document/DocumentModel.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/services/ChartWorkspace.cpp
        src/app/services/ChartWorkspace.h
        src/app/services/ChartWorkspaceFileService.cpp
        src/app/services/DocumentProjection.cpp
        src/app/services/AnalysisService.cpp
        src/app/services/AnalysisService.h
        src/app/services/ShellNotifications.cpp
        src/app/services/ShellNotifications.h
        src/app/services/UiRequestService.cpp
        src/app/services/UiRequestService.h
        src/app/services/ChartMediaService.cpp
        src/app/services/ChartMediaImport.cpp
        src/app/services/Id3TagReader.cpp
        src/app/services/ProjectPreferences.cpp
        src/app/services/AnalysisProjection.cpp
        src/app/services/EditorSyncController.cpp
        src/app/ui/document/AnalysisModel.cpp
        src/app/ui/editor/EditorKeyInput.cpp
        src/app/ui/editor/EditorController.cpp
        src/app/ui/editor/ScintillaDocumentAdapter.cpp
        src/app/ui/editor/ScintillaDslStyler.cpp
        src/app/ui/editor/ScintillaEditorBridge.cpp
        src/app/ui/editor/VisualChartEditorController.cpp
        src/app/ui/editor/VisualChartEditorController.Selection.cpp
    LIBS miacode_analysis miacode_audio miacode_editor_core miacode_scene miacode_timeline_view
        ScintillaQuick::ScintillaQuick Qt6::Quick Qt6::Test
    INCLUDES src
)
target_compile_definitions(visual_chart_workspace_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\""
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
add_dependencies(visual_chart_workspace_spec miacode_lrelease)
set_tests_properties(visual_chart_workspace_spec PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_CONTROLS_STYLE=Basic")
if(WIN32 AND IS_DIRECTORY "$ENV{SystemRoot}/Fonts")
    file(TO_CMAKE_PATH "$ENV{SystemRoot}/Fonts" _visual_font_dir)
    set_property(TEST visual_chart_workspace_spec APPEND PROPERTY ENVIRONMENT
        "QT_QPA_FONTDIR=${_visual_font_dir}")
endif()
if(APPLE)
    target_sources(visual_chart_workspace_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(visual_chart_workspace_spec PRIVATE "-framework AppKit")
endif()
