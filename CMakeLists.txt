cmake_minimum_required(VERSION 3.24)
project(Venn VERSION 1.0.0 LANGUAGES CXX)
option(VIGILIA_DEVELOPMENT "Habilitar o canal local de controle da engine" OFF)

find_package(SDL3 3.4 CONFIG REQUIRED)
find_package(Vulkan 1.3 REQUIRED)
find_program(SLANGC_EXECUTABLE NAMES slangc REQUIRED)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
find_path(GLM_INCLUDE_DIR glm/glm.hpp REQUIRED)
find_path(VMA_INCLUDE_DIR vk_mem_alloc.h REQUIRED)
find_path(EMBREE_INCLUDE_DIR embree4/rtcore.h REQUIRED)
find_library(EMBREE_LIBRARY embree4 REQUIRED)
find_package(OpenMP REQUIRED COMPONENTS CXX)

include(FetchContent)
FetchContent_Declare(imgui
    URL https://codeload.github.com/ocornut/imgui/tar.gz/refs/tags/v1.91.9b
    URL_HASH SHA256=8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb)
FetchContent_MakeAvailable(imgui)
FetchContent_Declare(json
    URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
    URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187)
FetchContent_MakeAvailable(json)
add_library(venn_support STATIC
    venn/allocator.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(venn_support SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${VMA_INCLUDE_DIR} ${GLM_INCLUDE_DIR})
target_link_libraries(venn_support PUBLIC Vulkan::Vulkan SDL3::SDL3)

set(scene "${CMAKE_CURRENT_SOURCE_DIR}/scene")
add_library(daylight SHARED scene/daylight.cpp)
target_compile_features(daylight PRIVATE cxx_std_23)
target_include_directories(daylight SYSTEM PRIVATE ${GLM_INCLUDE_DIR} ${EMBREE_INCLUDE_DIR})
target_link_libraries(daylight PRIVATE ${EMBREE_LIBRARY} OpenMP::OpenMP_CXX)
set(inputs "${scene}/bake.py" "${scene}/engraving.py" "${scene}/scene.json"
           "${scene}/architecture.py" "${scene}/drapery.py" "${scene}/valley.py" "${scene}/grain.py"
           "${scene}/upholstery.py" "${scene}/evidence.py" "${scene}/house.py"
           "${scene}/partitions.py" "${scene}/damage.py"
           "${scene}/structure.py" "${scene}/grounds.py" "${scene}/case_pickup.py" "${scene}/plan.json")
file(GLOB models CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../game/Furniture/*/*.glb"
     "${CMAKE_CURRENT_SOURCE_DIR}/../game/Props/Service/*.glb")
list(APPEND inputs ${models} "${CMAKE_CURRENT_SOURCE_DIR}/../game/Props/Miscellaneous/workbench.glb")
# A luz de um cômodo também grava o pacote e o índice, mas não consome
# alterações de outros ambientes. Só o preparo integral atualiza esta data.
add_custom_command(OUTPUT casa.full.stamp casa.vig casa.edit.json
    COMMAND Python3::Interpreter "${scene}/bake.py" $<TARGET_FILE:daylight> "${CMAKE_CURRENT_BINARY_DIR}/casa.vig"
    COMMAND ${CMAKE_COMMAND} -E touch casa.full.stamp
    DEPENDS daylight ${inputs} VERBATIM)
add_custom_command(OUTPUT casa.studio
    COMMAND Python3::Interpreter "${scene}/stage.py" "${scene}/plan.json" "${CMAKE_CURRENT_BINARY_DIR}/casa.studio"
    DEPENDS casa.edit.json ${inputs} "${scene}/stage.py" "${scene}/studio.py" "${scene}/models.py" "${scene}/editing.py" "${scene}/library.py"
            "${scene}/blueprint.py" venn/blueprint.inc VERBATIM)
foreach(shader IN ITEMS room.vert room.frag probe.vert probe.frag shadow.vert screen.vert lighting.frag
                        glass.vert glass.frag dust.vert dust.frag meter.comp resolve.frag)
    set(source "${shader}.slang")
    set(defines)
    set(extra venn/light.slang scene/daylight.slang)
    if(shader MATCHES "^probe\\.")
        string(REPLACE "probe." "room." source "${source}")
        set(defines -DPROBE)
    endif()
    if(source MATCHES "^(glass|dust)\\.")
        list(APPEND extra venn/geometry.slang)
    endif()
    if(source STREQUAL "room.frag.slang")
        list(APPEND extra venn/room.slang venn/grain.slang venn/penumbra.slang)
    elseif(source STREQUAL "glass.frag.slang")
        list(APPEND extra venn/rain.slang)
    elseif(source STREQUAL "room.vert.slang")
        list(APPEND extra venn/room.slang venn/wind.slang)
    elseif(source STREQUAL "shadow.vert.slang" OR source STREQUAL "glass.vert.slang")
        list(APPEND extra venn/wind.slang)
    elseif(source STREQUAL "screen.vert.slang")
        set(extra)
    endif()
    list(APPEND shaders "${shader}.spv")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND "${SLANGC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/venn/${source}" ${defines}
                -entry main -target spirv -emit-spirv-directly -profile spirv_1_5+spvImageQuery
                -matrix-layout-column-major -O2 -o ${shader}.spv.tmp
        COMMAND ${CMAKE_COMMAND} -E rename ${shader}.spv.tmp ${shader}.spv
        DEPENDS "${SLANGC_EXECUTABLE}" venn/${source} ${extra} VERBATIM)
endforeach()
add_custom_target(shaders DEPENDS ${shaders})
add_custom_target(residence DEPENDS casa.vig casa.edit.json casa.studio)
set(characters "${CMAKE_CURRENT_SOURCE_DIR}/../game/Characters")
add_custom_command(OUTPUT elenco.vig
    COMMAND Python3::Interpreter "${scene}/actors.py" "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig"
    DEPENDS "${scene}/actors.py" "${scene}/bake.py" "${characters}/Vig001/parasite.glb"
            "${characters}/Venn/Mara.glb" "${characters}/Venn/Daren.glb"
            "${characters}/Venn/Lia.glb" "${characters}/Venn/Nilo.glb" VERBATIM)
add_executable(vigilia-engine venn/main.cpp venn/editor.cpp venn/exploration.cpp venn/audio.cpp venn/renderer.cpp
                              venn/camera.cpp venn/replay.cpp venn/profile.cpp venn/studio.cpp
                              venn/library_panel.cpp venn/graph_editor.cpp venn/floorplan.cpp
                              venn/actors.cpp venn/behavior.cpp venn/case.cpp venn/case_ui.cpp venn/case_save.cpp
                              venn/incident.cpp venn/pilot.cpp venn/finishes.cpp elenco.vig
                              casa.studio casa.vig casa.edit.json ${shaders})
if(VIGILIA_DEVELOPMENT)
    target_compile_definitions(vigilia-engine PRIVATE VIGILIA_DEVELOPMENT)
    target_sources(vigilia-engine PRIVATE venn/live.cpp)
    # Contar apenas as chamadas de new do próprio executável no perfil Linux.
    target_link_options(vigilia-engine PRIVATE -Wl,--wrap=_Znwm,--wrap=_Znam)
endif()
target_compile_features(vigilia-engine PRIVATE cxx_std_23)
target_compile_definitions(vigilia-engine PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
                                                 VIGILIA_VERSION="${PROJECT_VERSION}")
target_compile_options(vigilia-engine PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(vigilia-engine PRIVATE venn_support nlohmann_json::nlohmann_json)
include(physics.cmake)
include(voices.cmake)
