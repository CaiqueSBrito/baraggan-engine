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
set(inputs "${scene}/bake.py" "${scene}/engraving.py" "${scene}/scene.json"
           "${scene}/architecture.py" "${scene}/drapery.py" "${scene}/valley.py" "${scene}/grain.py"
           "${scene}/upholstery.py" "${scene}/evidence.py" "${scene}/house.py"
           "${scene}/partitions.py" "${scene}/damage.py" "${scene}/unity_finishes.py"
           "${scene}/structure.py" "${scene}/grounds.py" "${scene}/case_pickup.py" "${scene}/joinery.py"
           "${scene}/scans.py" "${scene}/plan.json")
set(assets "${CMAKE_CURRENT_SOURCE_DIR}/assets")
file(GLOB finish_textures CONFIGURE_DEPENDS
     "${assets}/Source/paredes_*.png" "${assets}/Source/reboco_*.png"
     "${assets}/Source/plaster_*.png" "${assets}/Source/verniz_*.png"
     "${assets}/Source/wood_*.png" "${assets}/Source/ladrilho_*.png"
     "${assets}/Source/granilite_*.png" "${assets}/Source/esmalte_*.png"
     "${assets}/Source/linho_*.png" "${assets}/Source/calcamento_*.png"
     "${assets}/Source/terra_*.png")
list(APPEND inputs ${finish_textures})
file(GLOB scan_textures CONFIGURE_DEPENDS "${assets}/Source/Superficies/*")
list(APPEND inputs ${scan_textures})
file(GLOB models CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../game/Furniture/*/*.glb"
     "${CMAKE_CURRENT_SOURCE_DIR}/../game/Props/*/*.glb"
     "${CMAKE_CURRENT_SOURCE_DIR}/../game/Architecture/*/*.glb")
list(APPEND inputs ${models})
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
foreach(shader IN ITEMS room.vert room.frag probe.vert probe.frag actor.vert actor.frag probe_actor.vert probe_actor.frag shadow.vert shadow_cutout.vert shadow_cutout.frag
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
add_custom_target(residence DEPENDS casa.vig casa.edit.json casa.studio)
file(GLOB animations CONFIGURE_DEPENDS "${assets}/Motion/*.anim.xz")
# O Blender do sistema (3.14, sem numpy) falha em import_scene.fbx; prefira a
# versão do usuário (numpy embutido) e isole o config sujo (~/.config/blender).
find_program(BLENDER_EXECUTABLE blender HINTS "$ENV{HOME}/.local/opt/blender-5.0.1-linux-x64"
    REQUIRED)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/blender-config"
    "${CMAKE_CURRENT_BINARY_DIR}/blender-scripts")
# O Blender traz suas próprias bibliotecas; as do SDK (engine/run) conflitam com elas.
add_custom_command(OUTPUT duster.npz
    COMMAND ${CMAKE_COMMAND} -E env --unset=LD_LIBRARY_PATH
            BLENDER_USER_CONFIG=${CMAKE_CURRENT_BINARY_DIR}/blender-config
            BLENDER_USER_SCRIPTS=${CMAKE_CURRENT_BINARY_DIR}/blender-scripts
            "${BLENDER_EXECUTABLE}" --background --factory-startup --python-exit-code 1
            --python "${scene}/actor_duster.py" -- "${assets}"
            "${CMAKE_CURRENT_BINARY_DIR}/duster.npz"
    DEPENDS "${scene}/actor_duster.py" "${assets}/Source/Bane.glb"
            "${assets}/Characters/Duster/HeroDuster.prefab"
            "${assets}/Characters/Duster/Duster.fbx" "${assets}/Characters/Duster/Duster.fbx.meta"
            "${assets}/Characters/Duster/Hat.fbx" "${assets}/Characters/Duster/Hat.fbx.meta"
    VERBATIM)
add_custom_command(OUTPUT elenco.vig
    COMMAND Python3::Interpreter "${scene}/actors.py" "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig"
            --duster "${CMAKE_CURRENT_BINARY_DIR}/duster.npz"
            --assets "${assets}" --library "$<TARGET_FILE:daylight>"
            --depfile "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPENDS duster.npz daylight "${scene}/actors.py" "${scene}/actor_motion.py" "${scene}/bake.py"
            "${scene}/face_relief.py" "${scene}/mouth_inside.py"
            "${scene}/species_mesh.py" "${scene}/species_schema.py"
            "${scene}/characters.json" "${scene}/species/vig-001.json"
            "${assets}/Source/Bane.glb" "${assets}/Source/Daren.glb"
            "${assets}/Source/Lia.glb" "${assets}/Source/Mara.glb"
            "${assets}/Source/Nilo.glb"
            "${assets}/Motion/motion.bin" ${animations} VERBATIM)
add_custom_command(OUTPUT movimento.vig
    COMMAND Python3::Interpreter "${scene}/motion_base.py" pack "${CMAKE_CURRENT_BINARY_DIR}/movimento.vig"
    DEPENDS "${scene}/motion_base.py" "${scene}/actor_motion.py" "${scene}/characters.json"
            "${assets}/Motion/locomocao.vmot.xz" "${assets}/Motion/locomocao.json" VERBATIM)
add_executable(vigilia-engine venn/main.cpp venn/editor.cpp venn/editor_frame.cpp venn/editor_scene.cpp venn/editor_handles.cpp venn/editor_surface.cpp
                              venn/editor_inspector.cpp venn/editor_outline.cpp venn/editor_session.cpp venn/editor_drawer.cpp venn/editor_blueprint.cpp venn/editor_creatures.cpp venn/editor_tools.cpp venn/palette.cpp venn/workspace.cpp venn/exploration.cpp venn/playable.cpp venn/footing.cpp venn/devices.cpp
                              venn/devices_camera.cpp venn/audio.cpp venn/weather.cpp venn/dust.cpp venn/city.cpp venn/traffic.cpp venn/passersby.cpp venn/population.cpp venn/life_panel.cpp
                              venn/bloom.cpp venn/defocus.cpp venn/bounce.cpp venn/deform.cpp venn/fog.cpp venn/rays.cpp venn/acoustics.cpp venn/renderer.cpp venn/upscale.cpp venn/memory.cpp venn/trace.cpp
                              venn/camera.cpp venn/replay.cpp venn/profile.cpp venn/studio.cpp venn/simplify.cpp venn/sectors.cpp venn/screen_lights.cpp
                              venn/library_panel.cpp venn/graph_editor.cpp venn/floorplan.cpp venn/district_panel.cpp venn/occurrence_panel.cpp venn/creature_panel.cpp venn/creature_view.cpp venn/creature_lab.cpp venn/blueprint.cpp venn/mark.cpp
                              venn/actors.cpp venn/gesture.cpp venn/fallen.cpp venn/avatar.cpp venn/hands.cpp venn/behavior.cpp venn/navigation.cpp venn/creature.cpp venn/creature_species.cpp venn/habitat.cpp venn/case.cpp venn/case_ui.cpp venn/case_save.cpp venn/case_field.cpp venn/case_creatures.cpp venn/inventory.cpp
                              venn/clinic.cpp venn/gamepad.cpp venn/tutorial.cpp venn/occurrence_spec.cpp venn/dialogue.cpp
                              venn/dialogue_panel.cpp venn/notebook.cpp venn/instruments.cpp venn/consequences.cpp
                              venn/incident.cpp venn/pilot.cpp venn/finishes.cpp venn/motion.cpp elenco.vig movimento.vig
                              casa.studio casa.vig casa.edit.json ${shaders})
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
include(voices.cmake)
include(upscale.cmake)

# `cmake --install engine/build --component jogo --prefix PASTA` separa o que o
# jogo abre ao rodar. engine/run e scene/ esperam encontrar build/ ao lado.
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME jogo)
install(PROGRAMS run DESTINATION engine)
install(TARGETS vigilia-engine RUNTIME DESTINATION engine/build)
list(TRANSFORM shaders PREPEND "${CMAKE_CURRENT_BINARY_DIR}/")
install(FILES ${shaders} DESTINATION engine/build)
foreach(file IN ITEMS casa.vig casa.edit.json casa.studio elenco.vig movimento.vig audio.pack audio_credits.txt)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/${file}" DESTINATION engine/build)
endforeach()
install(FILES "${assets}/Motion/Creditos-Movimento.txt" DESTINATION engine/build)
install(FILES "${assets}/Fonts/NotoSans-Regular.ttf" "${assets}/Fonts/OFL.txt" DESTINATION engine/assets/Fonts)
# Pacotes de ocorrências em outras casas; só existem depois de `works occurrence prepare`.
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ocorrencias" DESTINATION engine/build OPTIONAL)
# Modelos das espécies; só existem depois de publicar alguma na aba Criaturas da Biblioteca.
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/especies" DESTINATION engine/build OPTIONAL)
install(DIRECTORY scene/ DESTINATION engine/scene
    FILES_MATCHING PATTERN "*.py" PATTERN "*.json" PATTERN "test_*" EXCLUDE
    PATTERN "__pycache__" EXCLUDE PATTERN "imports" EXCLUDE)
