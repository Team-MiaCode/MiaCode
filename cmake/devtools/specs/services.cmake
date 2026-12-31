miacode_add_dev_tool(chart_workspace_spec TEST
    SOURCES
        src/tools/services/ChartWorkspaceSpec.cpp
        src/app/services/ChartWorkspace.cpp
        src/app/services/ChartWorkspace.h
    LIBS miacode_chart Qt6::Core
    INCLUDES src
)

miacode_add_dev_tool(chart_workspace_file_service_spec TEST
    SOURCES
        src/tools/services/ChartWorkspaceFileServiceSpec.cpp
        src/app/services/ChartWorkspace.cpp
        src/app/services/ChartWorkspace.h
        src/app/services/ChartWorkspaceFileService.cpp
        src/app/services/ChartWorkspaceFileService.h
    LIBS miacode_chart Qt6::Core Qt6::Gui
    INCLUDES src
)

set(visual_controller_spec_sources
    src/app/ui/editor/VisualChartEditorController.cpp
    src/app/ui/editor/VisualChartEditorController.Selection.cpp
    src/app/services/ChartWorkspace.cpp
    src/app/services/AnalysisService.cpp
)
miacode_add_dev_tool(visual_chart_editor_controller_spec TEST
    SOURCES src/tools/editor/VisualChartEditorControllerSpec.cpp ${visual_controller_spec_sources}
    LIBS miacode_editor_core miacode_scene miacode_analysis Qt6::Quick Qt6::Test
    INCLUDES src
)
miacode_add_dev_tool(visual_chart_precision_spec TEST
    SOURCES src/tools/editor/VisualChartPrecisionSpec.cpp ${visual_controller_spec_sources}
    LIBS miacode_editor_core miacode_scene miacode_analysis Qt6::Quick Qt6::Test
    INCLUDES src
)
miacode_add_dev_tool(visual_chart_placement_spec TEST
    SOURCES src/tools/editor/VisualChartPlacementSpec.cpp ${visual_controller_spec_sources}
    LIBS miacode_editor_core miacode_scene miacode_analysis Qt6::Quick Qt6::Test
    INCLUDES src
)
set_tests_properties(visual_chart_editor_controller_spec visual_chart_precision_spec visual_chart_placement_spec PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(visual_chart_editor_controller_spec PRIVATE
    "MIACODE_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
