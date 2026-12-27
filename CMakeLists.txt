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
FetchContent_Declare(meshoptimizer
    URL https://codeload.github.com/zeux/meshoptimizer/tar.gz/refs/tags/v1.3
    URL_HASH SHA256=ca4f47d451201593904b9e3067fa54b65db94bc34ab5173864950862b748a145)
set(MESHOPT_INSTALL OFF)
FetchContent_MakeAvailable(meshoptimizer)
add_library(venn_support STATIC
    venn/allocator.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(venn_support SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${VMA_INCLUDE_DIR} ${GLM_INCLUDE_DIR})
target_link_libraries(venn_support PUBLIC Vulkan::Vulkan SDL3::SDL3)

set(scene "${CMAKE_CURRENT_SOURCE_DIR}/scene")
# A luz usa os raios da placa de vídeo; sem eles, o Embree calcula na CPU.
add_custom_command(OUTPUT daylight.comp.h
    COMMAND "${SLANGC_EXECUTABLE}" "${scene}/daylight.comp.slang" -target spirv -emit-spirv-directly -O2
            -profile spirv_1_5+spvRayQueryKHR -fvk-use-scalar-layout -fvk-use-entrypoint-name -matrix-layout-column-major
            -entry direct -stage compute -entry bounce -stage compute -entry receive -stage compute -entry cell -stage compute
            -source-embed-style u32 -source-embed-name daylightCode -o daylight.comp.h
    DEPENDS "${SLANGC_EXECUTABLE}" "${scene}/daylight.comp.slang" "${scene}/daylight.slang" VERBATIM)
add_library(daylight SHARED scene/daylight.cpp scene/daylight_gpu.cpp scene/blocks.cpp daylight.comp.h)
target_compile_features(daylight PRIVATE cxx_std_23)
target_include_directories(daylight PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_include_directories(daylight SYSTEM PRIVATE ${GLM_INCLUDE_DIR} ${EMBREE_INCLUDE_DIR})
target_link_libraries(daylight PRIVATE ${EMBREE_LIBRARY} OpenMP::OpenMP_CXX Vulkan::Vulkan)
foreach(shader IN ITEMS room.vert room.frag probe.vert probe.frag actor.vert actor.frag probe_actor.vert probe_actor.frag mirror.frag shadow.vert shadow_cutout.vert shadow_cutout.frag
                        screen.vert lighting.frag blend.frag glass.vert glass.frag dust.vert dust.frag meter.comp
                        resolve.frag bloom.frag defocus.frag gather.frag deform.comp fog.comp
                        motion.frag moving.vert moving_actor.vert moving.frag reconstructed.frag rays.comp lighting_rays.frag)
    set(source "${shader}.slang")
    set(defines)
    set(profile spirv_1_5+spvImageQuery)
    if(shader STREQUAL "rays.comp")
        set(profile spirv_1_5+spvImageQuery+spvRayQueryKHR)
    endif()
    set(extra venn/light.slang scene/daylight.slang)
    if(shader MATCHES "^(probe_)?actor\\.(vert|frag)$")
        set(source "room.${CMAKE_MATCH_2}.slang")
        set(defines -DACTOR)
        if(CMAKE_MATCH_1)
            list(APPEND defines -DPROBE)
        endif()
    elseif(shader STREQUAL "mirror.frag")
        set(source room.frag.slang)
        set(defines -DACTOR -DPROBE -DMIRROR)
    elseif(shader MATCHES "^probe\\.")
        string(REPLACE "probe." "room." source "${source}")
        set(defines -DPROBE)
    elseif(shader STREQUAL "moving_actor.vert")
        set(source moving.vert.slang)
        set(defines -DACTOR)
    elseif(shader STREQUAL "reconstructed.frag")
        set(source resolve.frag.slang)
        set(defines -DRECONSTRUCTED)
    elseif(shader STREQUAL "lighting_rays.frag")
        set(source lighting.frag.slang)
        set(defines -DRAYS)
    elseif(shader STREQUAL "gather.frag")
        set(source defocus.frag.slang)
        set(defines -DGATHER)
    endif()
    if(source MATCHES "^(glass|dust)\\.")
        list(APPEND extra venn/geometry.slang)
    endif()
    if(source MATCHES "^((room|blend)\\.frag|fog\\.comp)")
        list(APPEND extra venn/sun.slang)
    endif()
    if(source MATCHES "^((lighting|dust)\\.frag|fog\\.comp)")
        list(APPEND extra venn/fog.slang)
    endif()
    if(source MATCHES "^(room|blend|lighting)\\.frag")
        list(APPEND extra venn/valley.slang)
    endif()
    if(source STREQUAL "room.frag.slang" OR source STREQUAL "blend.frag.slang")
        list(APPEND extra venn/lights.slang venn/room.slang venn/grain.slang venn/penumbra.slang venn/runoff.slang venn/rain.slang
                          venn/flesh.slang venn/shading.slang)
        if(source STREQUAL "blend.frag.slang")
            list(APPEND extra venn/room.frag.slang)
        endif()
    elseif(source STREQUAL "fog.comp.slang")
        list(APPEND extra venn/lights.slang)
    elseif(source STREQUAL "rays.comp.slang")
        list(APPEND extra venn/lights.slang venn/sun.slang venn/penumbra.slang venn/valley.slang venn/indirect.slang venn/shading.slang)
    elseif(source STREQUAL "glass.frag.slang")
        list(APPEND extra venn/rain.slang)
    elseif(source STREQUAL "room.vert.slang")
        list(APPEND extra venn/room.slang venn/wind.slang venn/indirect.slang)
    elseif(source MATCHES "^(shadow|shadow_cutout|glass|moving)\\.vert")
        list(APPEND extra venn/wind.slang)
    elseif(source MATCHES "^(screen\\.vert|shadow_cutout\\.frag|defocus\\.frag|deform\\.comp)")
        set(extra)
    endif()
    list(APPEND shaders "${shader}.spv")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND "${SLANGC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/venn/${source}" ${defines}
                -entry main -target spirv -emit-spirv-directly -profile ${profile}
                -matrix-layout-column-major -O2 -o ${shader}.spv.tmp
        COMMAND ${CMAKE_COMMAND} -E rename ${shader}.spv.tmp ${shader}.spv
        DEPENDS "${SLANGC_EXECUTABLE}" venn/${source} ${extra} VERBATIM)
endforeach()
# tv_program.slang tem dois estágios no mesmo arquivo; cada SPIR-V usa sua entrada.
foreach(stage IN ITEMS vertex fragment)
    set(shader "tv_program.${stage}")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND "${SLANGC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/venn/tv_program.slang"
                -entry ${stage}Main -stage ${stage} -target spirv -emit-spirv-directly
                -profile spirv_1_5+spvImageQuery -matrix-layout-column-major -O2 -o ${shader}.spv.tmp
        COMMAND ${CMAKE_COMMAND} -E rename ${shader}.spv.tmp ${shader}.spv
        DEPENDS "${SLANGC_EXECUTABLE}" venn/tv_program.slang venn/light.slang scene/daylight.slang VERBATIM)
    list(APPEND shaders ${shader}.spv)
endforeach()
add_custom_target(shaders DEPENDS ${shaders})
set(assets "${CMAKE_CURRENT_SOURCE_DIR}/assets")
set(livre "${CMAKE_CURRENT_BINARY_DIR}/livre")
file(MAKE_DIRECTORY "${livre}")
file(GLOB_RECURSE elenco_assets CONFIGURE_DEPENDS "${assets}/Elenco/*")
file(GLOB sons CONFIGURE_DEPENDS "${assets}/Sounds/*")
# Pacotes livres, sem Blender e sem projeto/: o que a engine abre quando o projeto
# não traz os seus. Cada um roda sem UMBRA_PROJECT para não ler o projeto.
add_custom_command(OUTPUT "${livre}/elenco.vig" BYPRODUCTS "${livre}/elenco_creditos.txt"
    COMMAND ${CMAKE_COMMAND} -E env --unset=UMBRA_PROJECT "UMBRA_CACHE=${CMAKE_CURRENT_BINARY_DIR}/dev"
            "${Python3_EXECUTABLE}" "${scene}/actors.py" "${livre}/elenco.vig"
            --catalog "${assets}/Elenco/elenco.json" --library "$<TARGET_FILE:daylight>"
            --depfile "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPENDS daylight "${scene}/actors.py" "${scene}/actor_motion.py" "${scene}/bake.py"
            "${scene}/face_relief.py" "${scene}/mouth_inside.py"
            "${scene}/species_mesh.py" "${scene}/species_schema.py"
            "${scene}/cast.py" "${scene}/project.py" "${scene}/acoustics.py" "${scene}/structure.py"
            "${assets}/Elenco/elenco.json" ${elenco_assets} VERBATIM)
add_custom_command(OUTPUT "${livre}/movimento.vig"
    COMMAND ${CMAKE_COMMAND} -E env --unset=UMBRA_PROJECT
            "${Python3_EXECUTABLE}" "${scene}/motion_base.py" pack "${livre}/movimento.vig"
            --catalog "${assets}/Elenco/elenco.json"
    DEPENDS "${scene}/motion_base.py" "${scene}/actor_motion.py" "${scene}/cast.py"
            "${scene}/project.py" "${scene}/structure.py" "${assets}/Elenco/elenco.json"
            "${assets}/Motion/locomocao.vmot.xz" "${assets}/Motion/locomocao.json" VERBATIM)
add_custom_command(OUTPUT "${livre}/audio.pack" BYPRODUCTS "${livre}/audio_credits.txt"
    COMMAND ${CMAKE_COMMAND} -E env --unset=UMBRA_PROJECT
            "${Python3_EXECUTABLE}" "${scene}/voices.py" "${livre}/audio.pack"
            --sounds "${assets}/Sounds/sons.json"
    DEPENDS "${scene}/voices.py" "${scene}/speech.py" "${scene}/acoustics.py"
            "${scene}/project.py" "${scene}/structure.py" ${sons} VERBATIM)
# Nós de blueprint e os sistemas que eles usam: um arquivo por domínio.
file(GLOB domains CONFIGURE_DEPENDS venn/nodes/*.cpp venn/domains/*.cpp)
# Quem testa os domínios com __has_include não depende de um arquivo que ainda não existe: sem isto, um domínio novo
# não recompilaria os dois.
file(GLOB node_headers CONFIGURE_DEPENDS venn/nodes/*.inc venn/nodes/*.hpp)
file(GLOB domain_headers CONFIGURE_DEPENDS venn/domains/*.hpp)
set_source_files_properties(venn/blueprint_program.cpp PROPERTIES OBJECT_DEPENDS "${node_headers}")
set_source_files_properties(venn/main.cpp PROPERTIES OBJECT_DEPENDS "${domain_headers}")
add_executable(vigilia-engine venn/main.cpp venn/editor.cpp venn/editor_frame.cpp venn/editor_scene.cpp venn/editor_handles.cpp venn/editor_surface.cpp
                              venn/editor_inspector.cpp venn/editor_outline.cpp venn/editor_session.cpp venn/editor_drawer.cpp venn/editor_blueprint.cpp venn/editor_creatures.cpp venn/editor_cast.cpp venn/editor_tools.cpp venn/editor_stages.cpp venn/palette.cpp venn/workspace.cpp venn/exploration.cpp venn/scene_targets.cpp venn/player_actions.cpp venn/playable.cpp venn/footing.cpp venn/devices.cpp
                              venn/devices_camera.cpp venn/audio.cpp venn/weather.cpp venn/dust.cpp venn/city.cpp venn/traffic.cpp venn/passersby.cpp venn/population.cpp venn/life_panel.cpp venn/treatments_panel.cpp venn/actions_panel.cpp
                              venn/bloom.cpp venn/defocus.cpp venn/bounce.cpp venn/deform.cpp venn/fog.cpp venn/rays.cpp venn/acoustics.cpp venn/renderer.cpp venn/upscale.cpp venn/memory.cpp venn/trace.cpp
                              venn/camera.cpp venn/replay.cpp venn/profile.cpp venn/studio.cpp venn/simplify.cpp venn/sectors.cpp venn/screen_lights.cpp
                              venn/library_panel.cpp venn/cast_panel.cpp venn/movement_panel.cpp venn/graph_editor.cpp venn/floorplan.cpp venn/district_panel.cpp venn/occurrence_panel.cpp venn/creature_panel.cpp venn/creatures_panel.cpp venn/creature_view.cpp venn/creature_lab.cpp venn/blueprint_program.cpp venn/blueprint_machine.cpp venn/blueprint_world.cpp venn/blueprint_save.cpp ${domains} venn/mark.cpp
                              venn/actors.cpp venn/gesture.cpp venn/fallen.cpp venn/avatar.cpp venn/hands.cpp venn/behavior.cpp venn/navigation.cpp venn/creature.cpp venn/creature_species.cpp venn/habitat.cpp venn/case.cpp venn/case_ui.cpp venn/snapshot.cpp venn/session.cpp venn/case_save.cpp venn/case_field.cpp venn/case_creatures.cpp
                              venn/clinic.cpp venn/gamepad.cpp venn/tutorial.cpp venn/occurrence_spec.cpp venn/dialogue.cpp
                              venn/dialogue_panel.cpp venn/notebook.cpp venn/items_panel.cpp venn/consequences.cpp
                              venn/demolition.cpp venn/ruins.cpp venn/incident.cpp venn/pilot.cpp venn/finishes.cpp venn/motion.cpp
                              venn/settings.cpp venn/title.cpp "${livre}/elenco.vig" "${livre}/movimento.vig"
                              "${livre}/audio.pack" ${shaders})
if(VIGILIA_DEVELOPMENT)
    target_compile_definitions(vigilia-engine PRIVATE VIGILIA_DEVELOPMENT)
    target_sources(vigilia-engine PRIVATE venn/live.cpp venn/case_control.cpp)
    # Contar apenas as chamadas de new do próprio executável no perfil Linux.
    target_link_options(vigilia-engine PRIVATE -Wl,--wrap=_Znwm,--wrap=_Znam)
endif()
target_compile_features(vigilia-engine PRIVATE cxx_std_23)
target_compile_definitions(vigilia-engine PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
                                                 VIGILIA_VERSION="${PROJECT_VERSION}")
target_compile_options(vigilia-engine PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(vigilia-engine PRIVATE venn_support nlohmann_json::nlohmann_json meshoptimizer)
include(physics.cmake)
include(upscale.cmake)

# Executável leve de seleção de projetos (sem Vulkan, VMA, GLM nem meshoptimizer).
add_library(umbra_menu_support STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(umbra_menu_support SYSTEM PUBLIC ${imgui_SOURCE_DIR})
target_link_libraries(umbra_menu_support PUBLIC SDL3::SDL3)

add_executable(umbra-menu venn/menu.cpp)
target_compile_features(umbra-menu PRIVATE cxx_std_23)
target_compile_definitions(umbra-menu PRIVATE VIGILIA_VERSION="${PROJECT_VERSION}")
target_compile_options(umbra-menu PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(umbra-menu PRIVATE umbra_menu_support nlohmann_json::nlohmann_json)

# `cmake --install engine/build --component jogo --prefix PASTA` separa o que o
# jogo abre ao rodar. engine/run e scene/ esperam encontrar build/ ao lado.
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME jogo)
install(PROGRAMS run DESTINATION engine)
install(TARGETS vigilia-engine umbra-menu RUNTIME DESTINATION engine/build)
list(TRANSFORM shaders PREPEND "${CMAKE_CURRENT_BINARY_DIR}/")
install(FILES ${shaders} DESTINATION engine/build)
install(DIRECTORY "${livre}/" DESTINATION engine/build/livre)
install(DIRECTORY "${assets}/Elenco" "${assets}/Sounds" "${assets}/Motion" DESTINATION engine/assets)
install(FILES "${assets}/Motion/Creditos-Movimento.txt" DESTINATION engine/build)
install(FILES "${assets}/Fonts/NotoSans-Regular.ttf" "${assets}/Fonts/OFL.txt" DESTINATION engine/assets/Fonts)
# Identidade do editor e do lançador; o jogo exportado (scene/export.py) não a leva.
foreach(font IBMPlexSans-Regular.ttf IBMPlexSans-SemiBold.ttf IBMPlexMono-Regular.ttf Oxanium-Bold.ttf Icones.ttf IBMPlex.txt Oxanium.txt Lucide.txt)
    install(FILES "${assets}/Fonts/${font}" DESTINATION engine/assets/Fonts)
endforeach()
install(FILES "${assets}/Marca/eclipse.png" DESTINATION engine/assets/Marca)
install(DIRECTORY scene/ DESTINATION engine/scene
    FILES_MATCHING PATTERN "*.py" PATTERN "*.json" PATTERN "test_*" EXCLUDE
    PATTERN "__pycache__" EXCLUDE)
