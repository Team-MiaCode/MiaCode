miacode_add_dev_tool(playback_shortcut_scope_spec TEST
    SOURCES
        src/tools/ui/PlaybackShortcutScopeSpec.cpp
        src/app/ui/chrome/EditorInputContext.cpp
        src/app/ui/chrome/EditorInputContext.h
        src/app/services/ShortcutRegistry.cpp
        src/app/ui/chrome/ShortcutModel.cpp
    LIBS miacode_base Qt6::Quick Qt6::Qml Qt6::Test
    INCLUDES src
)
qt_add_resources(playback_shortcut_scope_spec "playback_shortcut_scope"
    PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/shortcuts.json")
set_tests_properties(playback_shortcut_scope_spec PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(playback_shortcut_scope_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

miacode_add_dev_tool(appearance_translations_spec TEST
    SOURCES
        src/tools/ui/AppearanceTranslationsSpec.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        resources/fonts.qrc
    LIBS miacode_base Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
qt_add_resources(appearance_translations_spec "appearance_translations_i18n"
    PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}"
    FILES ${MIACODE_TRANSLATION_QM_FILES})
add_dependencies(appearance_translations_spec miacode_lrelease)
target_compile_definitions(appearance_translations_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\""
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")
set_tests_properties(appearance_translations_spec PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(MSVC)
    target_compile_options(appearance_translations_spec PRIVATE /utf-8)
endif()
if(APPLE)
    target_sources(appearance_translations_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(appearance_translations_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(appearance_preferences_spec TEST
    SOURCES
        src/tools/ui/AppearancePreferencesSpec.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/ui/theme/UiTheme.cpp
        src/app/ui/theme/ThemeVariantResolver.cpp
        resources/app_icons.qrc
        resources/fonts.qrc
    LIBS miacode_base Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
target_compile_definitions(appearance_preferences_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")
qt_add_resources(appearance_preferences_spec "appearance_preferences_i18n"
    PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}"
    FILES ${MIACODE_TRANSLATION_QM_FILES})
add_dependencies(appearance_preferences_spec miacode_lrelease)
set_tests_properties(appearance_preferences_spec PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
if(MSVC)
    target_compile_options(appearance_preferences_spec PRIVATE /utf-8)
endif()

miacode_add_dev_tool(qml_scintilla_editor_spec TEST
    SOURCES
        src/tools/ui/QmlScintillaEditorSpec.cpp
        src/app/ui/editor/ScintillaDocumentAdapter.cpp
        src/app/ui/editor/ScintillaDslStyler.cpp
    LIBS miacode_editor_core ScintillaQuick::ScintillaQuick Qt6::Quick
    INCLUDES src
        third_party/ScintillaQuick/tests/support
        third_party/ScintillaQuick/src/core
        third_party/ScintillaQuick/src/platform
        third_party/ScintillaQuick/src/render
)
set_tests_properties(qml_scintilla_editor_spec PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(qml_scintilla_editor_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\""
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

miacode_add_dev_tool(qml_app_background_model_spec TEST
    SOURCES
        src/tools/ui/QmlAppBackgroundModelSpec.cpp
        src/app/ui/preferences/AppBackgroundModel.h
        src/app/ui/preferences/AppBackgroundModel.cpp
        src/app/ui/preferences/AppBackgroundSettings.h
        src/app/ui/preferences/AppBackgroundSettings.cpp
        src/app/services/PreferenceDocument.h
        src/app/services/PreferenceDocument.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        src/app/services/UiRequestService.h
        src/app/services/UiRequestService.cpp
    LIBS miacode_base Qt6::Core Qt6::Gui Qt6::Qml
    INCLUDES src
)
if(APPLE)
    target_sources(qml_app_background_model_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(qml_app_background_model_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(qml_chart_drop_bridge_spec TEST
    SOURCES
        src/tools/ui/QmlChartDropBridgeSpec.cpp
        src/app/ui/drop/ChartDropBridge.h
        src/app/ui/drop/ChartDropBridge.cpp
    LIBS Qt6::Core Qt6::Gui Qt6::Quick
    INCLUDES src
)

set(MIACODE_DOCUMENT_SPEC_SOURCES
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
)
if(APPLE)
    list(APPEND MIACODE_DOCUMENT_SPEC_SOURCES src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
endif()

miacode_add_dev_tool(document_model_save_spec TEST
    SOURCES src/tools/ui/DocumentModelSaveSpec.cpp ${MIACODE_DOCUMENT_SPEC_SOURCES}
    LIBS miacode_analysis miacode_audio miacode_editor_core Qt6::Core Qt6::Gui Qt6::Qml
    INCLUDES src
)

miacode_add_dev_tool(visual_chart_workspace_spec TEST
    SOURCES
        src/tools/editor/VisualChartWorkspaceSpec.cpp
        src/app/ui/preview/NoteImageProvider.cpp
        ${MIACODE_DOCUMENT_SPEC_SOURCES}
        src/app/services/AnalysisProjection.cpp
        src/app/services/EditorSyncController.cpp
        src/app/ui/document/AnalysisModel.cpp
        src/app/ui/editor/EditorController.cpp
        src/app/ui/editor/ScintillaDocumentAdapter.cpp
        src/app/ui/editor/ScintillaDslStyler.cpp
        src/app/ui/editor/ScintillaEditorBridge.cpp
        src/app/ui/editor/VisualChartEditorController.cpp
        src/app/ui/editor/VisualChartEditorController.Selection.cpp
    LIBS miacode_analysis miacode_audio miacode_editor_core miacode_scene miacode_timeline_quick
        ScintillaQuick::ScintillaQuick Qt6::Quick Qt6::Test
    INCLUDES src
)
target_compile_definitions(visual_chart_workspace_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\""
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
set_tests_properties(visual_chart_workspace_spec PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_CONTROLS_STYLE=Basic")
if(APPLE)
    target_link_libraries(document_model_save_spec PRIVATE "-framework AppKit")
    target_link_libraries(visual_chart_workspace_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(qml_document_projection_spec TEST
    SOURCES
        src/tools/ui/QmlDocumentProjectionSpec.cpp
        src/app/services/ChartWorkspace.cpp
        src/app/services/ChartWorkspace.h
        src/app/services/DocumentProjection.cpp
        src/app/services/DocumentProjection.h
    LIBS miacode_chart Qt6::Core
    INCLUDES src
)

miacode_add_dev_tool(qml_analysis_model_spec TEST
    SOURCES
        src/tools/ui/QmlAnalysisModelSpec.cpp
        src/app/services/AnalysisProjection.cpp
        src/app/services/AnalysisProjection.h
        src/app/services/DocumentProjection.h
    LIBS Qt6::Core
    INCLUDES src
)

miacode_add_dev_tool(qml_shortcut_binding_spec TEST
    SOURCES
        src/tools/ui/QmlShortcutBindingSpec.cpp
        src/app/ui/chrome/EditorInputContext.cpp
        src/app/ui/chrome/EditorInputContext.h
        src/app/ui/chrome/ShortcutModel.cpp
        src/app/ui/chrome/ShortcutModel.h
        src/app/ui/chrome/ShortcutCommands.h
        src/app/ui/document/ChartTransformCommands.h
        src/app/services/ShortcutRegistry.cpp
        src/app/services/ShortcutRegistry.h
        resources/app_icons.qrc
    LIBS miacode_chart Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
target_compile_definitions(qml_shortcut_binding_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

# The timeline half of the same push: the QSG surface has to tell the window
# it is writable before playback may move the playhead. Links the real
# TimelineModel so the readiness report is exercised through the contract
# rather than described.
miacode_add_dev_tool(timeline_surface_ready_spec TEST
    SOURCES
        src/tools/ui/TimelineSurfaceReadySpec.cpp
        src/app/ui/timeline/TimelineModel.cpp
        src/app/ui/timeline/TimelineModel.h
        src/app/services/ShellNotifications.cpp
        src/app/services/ShellNotifications.h
        src/app/services/TimelineSurface.h
        src/app/services/PreferenceDocument.cpp
        src/app/services/PreferenceDocument.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
    LIBS miacode_base Qt6::Core Qt6::Qml
    INCLUDES src
)
if(APPLE)
    target_sources(timeline_surface_ready_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(timeline_surface_ready_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(qml_ui_bootstrap_lifecycle_spec TEST
    SOURCES
        src/tools/ui/QmlUiBootstrapLifecycleSpec.cpp
        src/app/ui/shell/RootLifecycle.h
    LIBS Qt6::Core
    INCLUDES src
)

miacode_add_dev_tool(cover_export_session_spec TEST
    SOURCES
        src/tools/ui/CoverExportSessionSpec.cpp
        src/app/ui/export/CoverExportSession.cpp
        src/app/ui/export/CoverExportSession.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/services/ProjectPreferences.cpp
        src/app/services/UiRequestService.cpp
        src/app/services/UiRequestService.h
    LIBS miacode_export miacode_preview_quickplugin Qt6::Quick
    INCLUDES src
)
target_compile_definitions(cover_export_session_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
if(APPLE)
    target_sources(cover_export_session_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(cover_export_session_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(qml_export_video_page_spec TEST
    SOURCES
        src/tools/ui/QmlExportVideoPageSpec.cpp
    LIBS Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
target_compile_definitions(qml_export_video_page_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")

miacode_add_dev_tool(export_file_picker_spec TEST
    SOURCES
        src/tools/ui/ExportFilePickerSpec.cpp
        src/app/ui/preview/PreviewSettingsModel.cpp
        src/app/ui/preview/PreviewSettingsModel.h
        src/app/ui/media/MediaToolsModel.cpp
        src/app/ui/media/MediaToolsModel.h
        src/app/ui/export/ExportSession.cpp
        src/app/ui/export/ExportSession.h
        src/app/ui/export/CoverExportSession.cpp
        src/app/ui/export/CoverExportSession.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/services/ProjectPreferences.cpp
        src/app/services/UiRequestService.cpp
        src/app/services/UiRequestService.h
        src/app/services/ShellNotifications.cpp
        src/app/services/ShellNotifications.h
        src/app/services/JobProgressService.cpp
        src/app/services/JobProgressService.h
        src/app/services/PreviewAppearanceState.cpp
        src/app/services/PreviewAppearanceState.h
    LIBS miacode_export miacode_media_tools Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
target_compile_definitions(export_file_picker_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")
miacode_enable_native_file_dialogs(export_file_picker_spec)
if(APPLE)
    target_sources(export_file_picker_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(export_file_picker_spec PRIVATE "-framework AppKit")
    set_target_properties(export_file_picker_spec PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.fanfaredash.MiaCodeFilePickerSpec"
        MACOSX_BUNDLE_BUNDLE_NAME "MiaCode File Picker Spec")
endif()
qt_add_resources(export_file_picker_spec "file_picker_spec_i18n"
    PREFIX "/i18n"
    BASE "${CMAKE_CURRENT_BINARY_DIR}"
    FILES ${MIACODE_TRANSLATION_QM_FILES})
add_dependencies(export_file_picker_spec miacode_lrelease)

miacode_add_dev_tool(qml_preview_rate_spec TEST
    SOURCES
        src/tools/ui/QmlPreviewRateSpec.cpp
    LIBS Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2
    INCLUDES src
)
target_compile_definitions(qml_preview_rate_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")

miacode_add_dev_tool(qml_ui_scale_spec TEST
    SOURCES src/tools/ui/QmlUiScaleSpec.cpp
    LIBS Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Test
    INCLUDES src
)
target_compile_definitions(qml_ui_scale_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")

miacode_add_dev_tool(qml_preview_rate_feedback_spec TEST
    SOURCES
        src/tools/ui/QmlPreviewRateFeedbackSpec.cpp
        src/app/ui/preview/PreviewModel.cpp
        src/app/ui/preview/PreviewModel.h
        src/app/ui/preferences/LocaleService.cpp
        src/app/ui/preferences/LocaleService.h
        src/app/ui/preferences/ApplicationMenuTranslation.cpp
        src/app/services/PreferenceDocument.cpp
        src/app/services/PreferenceDocument.h
        src/app/services/ShellNotifications.cpp
        src/app/services/ShellNotifications.h
        src/app/services/PlaybackControl.h
        src/app/services/PreviewSurface.h
    LIBS miacode_base Qt6::Core Qt6::Gui Qt6::Qml Qt6::Test
    INCLUDES src
)
if(APPLE)
    target_sources(qml_preview_rate_feedback_spec PRIVATE src/app/ui/preferences/ApplicationMenuTranslationMac.mm)
    target_link_libraries(qml_preview_rate_feedback_spec PRIVATE "-framework AppKit")
endif()

miacode_add_dev_tool(qml_net_page_compile_spec TEST
    SOURCES src/tools/ui/QmlNetPageCompileSpec.cpp
    LIBS Qt6::Core Qt6::Qml
    INCLUDES src
)
target_compile_definitions(qml_net_page_compile_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")

miacode_add_dev_tool(qml_net_tabs_spec TEST
    SOURCES src/tools/ui/QmlNetTabsSpec.cpp
    LIBS Qt6::Core Qt6::Qml
    INCLUDES src
)
target_compile_definitions(qml_net_tabs_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

miacode_add_dev_tool(qml_document_replacement_sequence_spec TEST
    SOURCES
        src/tools/ui/QmlDocumentReplacementSequenceSpec.cpp
    LIBS Qt6::Core Qt6::Qml Qt6::Quick
    INCLUDES src
)
target_compile_definitions(qml_document_replacement_sequence_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

miacode_add_dev_tool(latency_model_spec TEST
    SOURCES
        src/tools/ui/LatencyModelSpec.cpp
        src/app/ui/latency/LatencyModel.cpp
        src/app/ui/latency/LatencyModel.h
        src/app/runtime/latency/LatencySandboxController.h
    LIBS Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2
    INCLUDES src
)
set_tests_properties(latency_model_spec PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(latency_model_spec PRIVATE
    "MIACODE_QML_SPEC_IMPORT_ROOT=\"${MIACODE_QML_SPEC_IMPORT_ROOT}\"")
