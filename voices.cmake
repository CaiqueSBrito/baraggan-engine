set(voices_directory "${CMAKE_CURRENT_LIST_DIR}/../unity/Dublagem")
file(GLOB voices_audio CONFIGURE_DEPENDS "${voices_directory}/fala_*.mp3"
     "${CMAKE_CURRENT_LIST_DIR}/voices/fala_*.ogg")
file(GLOB sound_effects CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_LIST_DIR}/../unity/Assets/SoundEffects/*.mp3"
     "${CMAKE_CURRENT_LIST_DIR}/../unity/Assets/SoundEffects/P04/*.wav"
     "${CMAKE_CURRENT_LIST_DIR}/../unity/Assets/Source/*.wav"
     "${CMAKE_CURRENT_LIST_DIR}/../unity/Assets/Source/*.mp3")
add_custom_command(OUTPUT audio.pack dialogue.inc audio_credits.txt
    COMMAND Python3::Interpreter "${scene}/voices.py" "${scene}/plan.json"
            "${voices_directory}" "${CMAKE_CURRENT_BINARY_DIR}/audio.pack"
    DEPENDS "${scene}/voices.py" "${scene}/plan.json" "${scene}/sounds.json"
            ${voices_audio} ${sound_effects}
    VERBATIM)
target_sources(vigilia-engine PRIVATE audio.pack dialogue.inc audio_credits.txt)
set_property(SOURCE venn/case.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
