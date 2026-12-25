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

miacode_add_dev_tool(chart_drop_bridge_spec TEST
    SOURCES
        src/tools/services/ChartDropBridgeSpec.cpp
        src/app/ui/drop/ChartDropBridge.cpp
        src/app/ui/drop/ChartDropBridge.h
    LIBS miacode_chart Qt6::Quick
    INCLUDES src
)

miacode_add_dev_tool(analysis_service_spec TEST
    SOURCES
        src/tools/services/AnalysisServiceSpec.cpp
        src/app/services/ChartWorkspace.cpp
        src/app/services/ChartWorkspace.h
        src/app/services/AnalysisService.cpp
        src/app/services/AnalysisService.h
    LIBS miacode_analysis Qt6::Core Qt6::Gui
    INCLUDES src
)
