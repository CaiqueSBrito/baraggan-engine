file(GLOB voices_audio CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/voices/fala_*.mp3"
     "${CMAKE_CURRENT_LIST_DIR}/voices/fala_*.ogg")
file(GLOB sound_effects CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_LIST_DIR}/assets/Sounds/*.mp3"
     "${CMAKE_CURRENT_LIST_DIR}/assets/Sounds/*.wav"
     "${CMAKE_CURRENT_LIST_DIR}/assets/Sounds/P04/*.wav")
add_custom_command(OUTPUT audio.pack dialogue.inc audio_credits.txt
    COMMAND Python3::Interpreter "${scene}/voices.py" "${scene}/plan.json"
            "${CMAKE_CURRENT_BINARY_DIR}/audio.pack"
    DEPENDS "${scene}/voices.py" "${scene}/speech.py" "${scene}/plan.json" "${scene}/sounds.json"
            ${voices_audio} ${sound_effects}
    VERBATIM)
target_sources(vigilia-engine PRIVATE audio.pack dialogue.inc audio_credits.txt)
set_property(SOURCE venn/case.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
