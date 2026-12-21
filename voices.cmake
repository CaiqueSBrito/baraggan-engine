set(voices_directory "${CMAKE_CURRENT_LIST_DIR}/../unity/Dublagem")
file(GLOB voices_audio CONFIGURE_DEPENDS "${voices_directory}/fala_*.mp3"
     "${CMAKE_CURRENT_LIST_DIR}/voices/fala_*.ogg")
add_custom_command(OUTPUT voices.pack dialogue.inc
    COMMAND Python3::Interpreter "${scene}/voices.py" "${scene}/interviews.json"
            "${voices_directory}" "${CMAKE_CURRENT_BINARY_DIR}/voices.pack"
    DEPENDS "${scene}/voices.py" "${scene}/interviews.json" ${voices_audio}
    VERBATIM)
target_sources(vigilia-engine PRIVATE voices.pack dialogue.inc)
set_property(SOURCE venn/case.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
