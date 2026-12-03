if(MIACODE_BUILD_APP)
miacode_add_dev_tool(bass_device_isolation_spec TEST
    SOURCES src/tools/audio/BassDeviceIsolationSpec.cpp
    LIBS miacode_audio_bass Qt6::Core
    INCLUDES src
)
endif()

if(MIACODE_BUILD_APP)
miacode_add_dev_tool(audio_pipeline_spec TEST
    SOURCES src/tools/audio/AudioPipelineSpec.cpp
    LIBS miacode_audio_bass Qt6::Core
    INCLUDES src
)
miacode_link_dev_audio(audio_pipeline_spec)
endif()
