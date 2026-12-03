if(MIACODE_BUILD_APP)
miacode_add_dev_tool(bass_device_isolation_spec TEST
    SOURCES src/tools/audio/BassDeviceIsolationSpec.cpp
    LIBS miacode_audio_bass Qt6::Core
    INCLUDES src
)
endif()
