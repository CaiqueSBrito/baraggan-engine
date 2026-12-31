cmake_minimum_required(VERSION 3.24)
project(Baraggan VERSION 0.1.0 LANGUAGES CXX)
set(BARAGGAN_VERSION "${PROJECT_VERSION}-pre-alpha")
if(WIN32)
    enable_language(RC)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
endif()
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
set_target_properties(meshoptimizer PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(venn_support STATIC
    src/render/allocator.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_include_directories(venn_support SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${VMA_INCLUDE_DIR} ${GLM_INCLUDE_DIR})
target_link_libraries(venn_support PUBLIC Vulkan::Vulkan SDL3::SDL3)

add_executable(animation-check src/animation/state_check.cpp src/animation/state_machine.cpp)
target_compile_features(animation-check PRIVATE cxx_std_23)
target_link_libraries(animation-check PRIVATE nlohmann_json::nlohmann_json)

set(scene "${CMAKE_CURRENT_SOURCE_DIR}/scene")
# A luz usa os raios da placa de vídeo; sem eles, o Embree calcula na CPU.
add_custom_command(OUTPUT daylight.comp.h
    COMMAND "${SLANGC_EXECUTABLE}" "${scene}/daylight.comp.slang" -target spirv -emit-spirv-directly -O2
            -profile spirv_1_5+spvRayQueryKHR -fvk-use-scalar-layout -fvk-use-entrypoint-name -matrix-layout-column-major
            -entry direct -stage compute -entry bounce -stage compute -entry receive -stage compute -entry cell -stage compute
            -source-embed-style u32 -source-embed-name daylightCode -o daylight.comp.h
    DEPENDS "${SLANGC_EXECUTABLE}" "${scene}/daylight.comp.slang" "${scene}/daylight.slang" VERBATIM)
add_library(daylight SHARED scene/daylight.cpp scene/daylight_gpu.cpp scene/blocks.cpp scene/atlas_writer.cpp daylight.comp.h)
target_compile_features(daylight PRIVATE cxx_std_23)
target_include_directories(daylight PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_include_directories(daylight SYSTEM PRIVATE ${GLM_INCLUDE_DIR} ${EMBREE_INCLUDE_DIR})
target_link_libraries(daylight PRIVATE ${EMBREE_LIBRARY} OpenMP::OpenMP_CXX Vulkan::Vulkan meshoptimizer)
if(WIN32)
    set_target_properties(daylight PROPERTIES PREFIX "" WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()
foreach(shader IN ITEMS room.vert room.frag probe.vert probe.frag actor.vert actor.frag probe_actor.vert probe_actor.frag mirror.frag shadow.vert depth.vert shadow.frag depth.frag shadow_cutout.vert shadow_cutout.frag
                        screen.vert lighting.frag blend.frag glass.vert glass.frag dust.vert dust.frag meter.comp
                        resolve.frag bloom.frag defocus.frag gather.frag deform.comp fog.comp
                        motion.frag moving.vert moving_actor.vert moving.frag reconstructed.frag rays.comp lighting_rays.frag
                        opaque_atlas.frag opaque_model.frag opaque_sector.frag)
    set(source "${shader}.slang")
    set(defines)
    set(profile spirv_1_5+spvImageQuery)
    if(shader STREQUAL "rays.comp")
        set(profile spirv_1_5+spvImageQuery+spvRayQueryKHR)
    endif()
    set(extra shaders/light.slang scene/daylight.slang src/world/weather_cover.inc)
    if(shader MATCHES "^(probe_)?actor\\.(vert|frag)$")
        set(source "room.${CMAKE_MATCH_2}.slang")
        set(defines -DACTOR)
        if(CMAKE_MATCH_1)
            list(APPEND defines -DPROBE)
        endif()
    elseif(shader MATCHES "^opaque_(atlas|model|sector)\\.frag$")
        set(source room.frag.slang)
        string(TOUPPER "${CMAKE_MATCH_1}" family)
        set(defines -DOPAQUE_${family})
    elseif(shader STREQUAL "mirror.frag")
        set(source room.frag.slang)
        set(defines -DACTOR -DPROBE -DMIRROR)
    elseif(shader MATCHES "^probe\\.")
        string(REPLACE "probe." "room." source "${source}")
        set(defines -DPROBE)
    elseif(shader MATCHES "^depth\\.(vert|frag)$")
        set(source "shadow.${CMAKE_MATCH_1}.slang")
        set(defines -DDEPTH_PREPASS)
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
        list(APPEND extra shaders/geometry.slang)
    endif()
    if(source MATCHES "^dust\\.")
        list(APPEND extra src/render/dust.hpp)
    endif()
    if(source MATCHES "^((room|blend)\\.frag|fog\\.comp)")
        list(APPEND extra shaders/sun.slang)
    endif()
    if(source MATCHES "^((lighting|dust)\\.frag|fog\\.comp)")
        list(APPEND extra shaders/fog.slang)
    endif()
    if(source MATCHES "^(room|blend|lighting)\\.frag")
        list(APPEND extra shaders/valley.slang)
    endif()
    if(source MATCHES "^((shadow|room|blend)\\.frag|(shadow|room)\\.vert|rays\\.comp)")
        list(APPEND extra shaders/surface_families.slang)
    endif()
    if(source STREQUAL "room.frag.slang" OR source STREQUAL "blend.frag.slang")
        list(APPEND extra shaders/lights.slang shaders/room.slang shaders/grain.slang shaders/penumbra.slang shaders/runoff.slang shaders/rain.slang
                          shaders/flesh.slang shaders/shading.slang)
        if(source STREQUAL "blend.frag.slang")
            list(APPEND extra shaders/room.frag.slang)
        endif()
    elseif(source STREQUAL "fog.comp.slang")
        list(APPEND extra shaders/lights.slang)
    elseif(source STREQUAL "rays.comp.slang")
        list(APPEND extra shaders/lights.slang shaders/sun.slang shaders/penumbra.slang shaders/valley.slang shaders/indirect.slang shaders/shading.slang
                          shaders/runoff.slang shaders/rain.slang)
    elseif(source STREQUAL "glass.frag.slang")
        list(APPEND extra shaders/rain.slang)
    elseif(source STREQUAL "room.vert.slang")
        list(APPEND extra shaders/room.slang shaders/wind.slang shaders/indirect.slang)
    elseif(source MATCHES "^(shadow|shadow_cutout|glass|moving)\\.vert")
        list(APPEND extra shaders/wind.slang)
    elseif(source MATCHES "^(screen\\.vert|shadow_cutout\\.frag|defocus\\.frag|deform\\.comp)")
        set(extra)
    endif()
    list(APPEND shaders "${shader}.spv")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND "${SLANGC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}" ${defines}
                -entry main -target spirv -emit-spirv-directly -profile ${profile}
                -matrix-layout-column-major -O2 -o ${shader}.spv.tmp
        COMMAND ${CMAKE_COMMAND} -E rename ${shader}.spv.tmp ${shader}.spv
        DEPENDS "${SLANGC_EXECUTABLE}" shaders/${source} ${extra} VERBATIM)
endforeach()
# tv_program.slang tem dois estágios no mesmo arquivo; cada SPIR-V usa sua entrada.
foreach(stage IN ITEMS vertex fragment)
    set(shader "tv_program.${stage}")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND "${SLANGC_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/tv_program.slang"
                -entry ${stage}Main -stage ${stage} -target spirv -emit-spirv-directly
                -profile spirv_1_5+spvImageQuery -matrix-layout-column-major -O2 -o ${shader}.spv.tmp
        COMMAND ${CMAKE_COMMAND} -E rename ${shader}.spv.tmp ${shader}.spv
        DEPENDS "${SLANGC_EXECUTABLE}" shaders/tv_program.slang shaders/light.slang scene/daylight.slang VERBATIM)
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
if(CMAKE_CROSSCOMPILING)
    # Os pacotes são dados portáveis. A máquina de compilação não pode carregar a DLL de destino.
    set(BARAGGAN_HOST_PACKAGES "" CACHE PATH "Pasta livre da compilação nativa")
    foreach(asset elenco.vig elenco_creditos.txt movimento.vig audio.pack audio_credits.txt materiais.pack)
        configure_file("${BARAGGAN_HOST_PACKAGES}/${asset}" "${livre}/${asset}" COPYONLY)
    endforeach()
else()
file(GLOB material_sources CONFIGURE_DEPENDS "${assets}/Source/*.png" "${assets}/Source/Superficies/*" "${assets}/Fonts/*")
add_custom_command(OUTPUT "${livre}/materiais.pack"
    COMMAND ${CMAKE_COMMAND} -E env --unset=UMBRA_PROJECT "UMBRA_CACHE=${CMAKE_CURRENT_BINARY_DIR}/dev"
            OMP_NUM_THREADS=4 OPENBLAS_NUM_THREADS=1
            "${Python3_EXECUTABLE}" "${scene}/material_bank.py" "$<TARGET_FILE:daylight>" "${livre}/materiais.pack"
    DEPENDS daylight "${scene}/material_bank.py" "${scene}/bake.py" "${scene}/scene.json"
            "${scene}/unity_finishes.py" "${scene}/scans.py" "${scene}/valley.py" "${scene}/grain.py"
            "${scene}/drapery.py" "${scene}/evidence.py" "${scene}/engraving.py" "${scene}/architecture.py"
            "${scene}/grounds.py" "${scene}/case_pickup.py" "${scene}/scenery.py" "${scene}/streets.py"
            ${material_sources} VERBATIM)
add_custom_command(OUTPUT "${livre}/elenco.vig" BYPRODUCTS "${livre}/elenco_creditos.txt"
    COMMAND ${CMAKE_COMMAND} -E env --unset=UMBRA_PROJECT "UMBRA_CACHE=${CMAKE_CURRENT_BINARY_DIR}/dev"
            "${Python3_EXECUTABLE}" "${scene}/actors.py" "${livre}/elenco.vig"
            --catalog "${assets}/Elenco/elenco.json" --library "$<TARGET_FILE:daylight>"
            --depfile "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPFILE "${CMAKE_CURRENT_BINARY_DIR}/elenco.vig.d"
    DEPENDS daylight "${scene}/actors.py" "${scene}/actor_motion.py" "${scene}/bake.py"
            "${scene}/stage_store.py"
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
endif()
# Nós de blueprint e os sistemas que eles usam: um arquivo por domínio.
file(GLOB domains CONFIGURE_DEPENDS src/blueprint/nodes/*.cpp src/blueprint/domains/*.cpp)
# Quem testa os domínios com __has_include não depende de um arquivo que ainda não existe: sem isto, um domínio novo
# não recompilaria os dois.
file(GLOB node_headers CONFIGURE_DEPENDS src/blueprint/nodes/*.inc src/blueprint/nodes/*.hpp)
file(GLOB domain_headers CONFIGURE_DEPENDS src/blueprint/domains/*.hpp)
set_source_files_properties(src/blueprint/blueprint_program.cpp PROPERTIES OBJECT_DEPENDS "${node_headers}")
set_source_files_properties(src/app/main.cpp PROPERTIES OBJECT_DEPENDS "${domain_headers}")
# O módulo nativo do projeto herda classes do motor; este resumo recusa um que veio de outros cabeçalhos.
file(GLOB_RECURSE engine_headers CONFIGURE_DEPENDS src/*.hpp src/*.inc)
set(build_stamp "${CMAKE_CURRENT_BINARY_DIR}/gerado/baraggan_build.hpp")
add_custom_command(OUTPUT "${build_stamp}"
    COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/src" "-DOUTPUT=${build_stamp}"
            "-DCOMPILER=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/build_stamp.cmake"
    DEPENDS ${engine_headers} build_stamp.cmake VERBATIM)
add_custom_target(build-stamp DEPENDS "${build_stamp}")
add_executable(vigilia-engine
    "${build_stamp}"
    src/actors/actors.cpp
    src/actors/creature.cpp
    src/actors/creature_species.cpp
    src/actors/fallen.cpp
    src/actors/habitat.cpp
    src/animation/avatar.cpp
    src/animation/gesture.cpp
    src/animation/hands.cpp
    src/animation/motion.cpp
    src/animation/state_machine.cpp
    src/animation/state_poses.cpp
    src/app/boot.cpp
    src/app/contracts.cpp
    src/app/main.cpp
    src/app/module.cpp
    src/app/settings.cpp
    src/audio/acoustics.cpp
    src/audio/audio.cpp
    src/blueprint/blueprint_intelligence.cpp
    src/blueprint/blueprint_machine.cpp
    src/blueprint/blueprint_program.cpp
    src/blueprint/blueprint_save.cpp
    src/blueprint/blueprint_world.cpp
    src/intelligence/decision.cpp
    src/intelligence/package.cpp
    src/case/case.cpp
    src/case/case_creatures.cpp
    src/case/case_field.cpp
    src/case/case_save.cpp
    src/case/case_ui.cpp
    src/case/dialogue.cpp
    src/case/incident.cpp
    src/case/journey_scene.cpp
    src/case/journey_world.cpp
    src/case/journey.cpp
    src/case/occurrence_spec.cpp
    src/case/pilot.cpp
    src/diagnostics/profile.cpp
    src/diagnostics/replay.cpp
    src/diagnostics/trace.cpp
    src/editor/actions_panel.cpp
    src/editor/cast_panel.cpp
    src/editor/creature_lab.cpp
    src/editor/creature_panel.cpp
    src/editor/creature_view.cpp
    src/editor/creatures_panel.cpp
    src/editor/dialogue_panel.cpp
    src/editor/district_panel.cpp
    src/editor/editor.cpp
    src/editor/editor_blueprint.cpp
    src/editor/editor_cast.cpp
    src/editor/editor_creatures.cpp
    src/editor/editor_drawer.cpp
    src/editor/editor_frame.cpp
    src/editor/editor_handles.cpp
    src/editor/editor_help.cpp
    src/editor/editor_inspector.cpp
    src/editor/editor_outline.cpp
    src/editor/editor_scene.cpp
    src/editor/editor_session.cpp
    src/editor/editor_stages.cpp
    src/editor/editor_surface.cpp
    src/editor/editor_world.cpp
    src/editor/editor_tools.cpp
    src/editor/floorplan.cpp
    src/editor/graph_editor.cpp
    src/editor/items_panel.cpp
    src/editor/animation_graph.cpp
    src/editor/animation_panel.cpp
    src/editor/animation_retarget_panel.cpp
    src/editor/intelligence_panel.cpp
    src/editor/intelligence_panel_profile.cpp
    src/editor/intelligence_panel_tasks.cpp
    src/editor/intelligence_panel_trial.cpp
    src/editor/intelligence_text.cpp
    src/editor/library_panel.cpp
    src/editor/life_panel.cpp
    src/editor/movement_panel.cpp
    src/editor/occurrence_panel.cpp
    src/editor/palette.cpp
    src/editor/treatments_panel.cpp
    src/gameplay/clinic.cpp
    src/gameplay/devices.cpp
    src/gameplay/devices_camera.cpp
    src/gameplay/exploration.cpp
    src/gameplay/exploration_animation.cpp
    src/gameplay/footing.cpp
    src/gameplay/driving.cpp
    src/gameplay/mark.cpp
    src/gameplay/playable.cpp
    src/gameplay/player_actions.cpp
    src/gameplay/scene_targets.cpp
    src/gameplay/session.cpp
    src/gameplay/snapshot.cpp
    src/physics/demolition.cpp
    src/physics/ruins.cpp
    src/platform/gamepad.cpp
    src/render/bloom.cpp
    src/render/bounce.cpp
    src/render/camera.cpp
    src/render/defocus.cpp
    src/render/deform.cpp
    src/render/dust.cpp
    src/render/fog.cpp
    src/render/memory.cpp
    src/render/rays.cpp
    src/render/renderer.cpp
    src/render/screen_lights.cpp
    src/render/simplify.cpp
    src/render/upscale.cpp
    src/ui/notebook.cpp
    src/ui/title.cpp
    src/ui/tutorial.cpp
    src/ui/workspace.cpp
    src/world/city.cpp
    src/world/finishes.cpp
    src/world/navigation.cpp
    src/world/passersby.cpp
    src/world/population.cpp
    src/world/sectors.cpp
    src/world/studio.cpp
    src/world/traffic.cpp
    src/world/weather.cpp
    ${domains}
    "${livre}/elenco.vig" "${livre}/movimento.vig" "${livre}/audio.pack" "${livre}/materiais.pack" ${shaders})
if(VIGILIA_DEVELOPMENT)
    target_compile_definitions(vigilia-engine PRIVATE VIGILIA_DEVELOPMENT)
    target_sources(vigilia-engine PRIVATE src/diagnostics/live.cpp src/case/case_control.cpp
        src/diagnostics/intelligence.cpp src/diagnostics/intelligence_tool.cpp
        src/diagnostics/intelligence_stage.cpp src/diagnostics/intelligence_metrics.cpp
        src/diagnostics/intelligence_bench.cpp)
    # Contar apenas as chamadas de new do próprio executável no perfil Linux.
    if(NOT WIN32)
        target_link_options(vigilia-engine PRIVATE -Wl,--wrap=_Znwm,--wrap=_Znam)
    endif()
endif()
target_compile_features(vigilia-engine PRIVATE cxx_std_23)
target_include_directories(vigilia-engine PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gerado")
add_dependencies(vigilia-engine build-stamp animation-check)
# O módulo do projeto usa os símbolos do executável.
if(WIN32)
    set_target_properties(vigilia-engine PROPERTIES ENABLE_EXPORTS ON)
    if(MINGW)
        target_link_options(vigilia-engine PRIVATE -Wl,--export-all-symbols)
    endif()
else()
    target_link_options(vigilia-engine PRIVATE "-Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/module.map")
    set_target_properties(vigilia-engine PROPERTIES LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/module.map")
endif()
target_compile_definitions(vigilia-engine PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
                                                 VIGILIA_VERSION="${BARAGGAN_VERSION}")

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

add_executable(umbra-menu src/app/menu.cpp)
target_compile_features(umbra-menu PRIVATE cxx_std_23)
target_compile_definitions(umbra-menu PRIVATE VIGILIA_VERSION="${BARAGGAN_VERSION}")
target_compile_options(umbra-menu PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(umbra-menu PRIVATE umbra_menu_support nlohmann_json::nlohmann_json)

if(WIN32)
    foreach(target vigilia-engine umbra-menu)
        target_sources(${target} PRIVATE src/platform/windows.rc)
        target_link_libraries(${target} PRIVATE ws2_32)
    endforeach()
    target_link_libraries(vigilia-engine PRIVATE psapi)
    add_executable(baraggan-game WIN32 src/platform/windows_game.cpp src/platform/windows.rc)
    target_compile_features(baraggan-game PRIVATE cxx_std_23)
    if(MINGW)
        target_link_options(baraggan-game PRIVATE -municode -static)
        target_precompile_headers(vigilia-engine PRIVATE <nlohmann/json.hpp> <glm/glm.hpp>)
    endif()
    add_dependencies(vigilia-engine baraggan-game)
endif()

option(VIGILIA_ASAN_UBSAN "Diagnosticar memória e comportamento indefinido" OFF)
option(VIGILIA_TSAN "Diagnosticar corridas entre threads" OFF)
if(VIGILIA_ASAN_UBSAN AND VIGILIA_TSAN)
    message(FATAL_ERROR "ASan e TSan exigem builds separados")
endif()
if(VIGILIA_ASAN_UBSAN OR VIGILIA_TSAN)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "Sanitizers requerem GCC ou Clang")
    endif()
    if(VIGILIA_ASAN_UBSAN)
        set(sanitizer -fsanitize=address,undefined)
    else()
        set(sanitizer -fsanitize=thread)
    endif()
    foreach(target vigilia-engine venn_support venn_rubble umbra-menu umbra_menu_support)
        target_compile_options(${target} PRIVATE ${sanitizer} -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE ${sanitizer})
    endforeach()
endif()

# Pasta com o CMakeLists.txt do módulo nativo de um projeto; vazia, só a engine. A saída vai para o .umbra/ do projeto.
set(BARAGGAN_MODULO "" CACHE PATH "Pasta do módulo nativo do projeto")
# baraggan_module(nome fontes...): chamada pelo CMakeLists.txt do módulo.
function(baraggan_module name)
    add_library(${name} MODULE ${ARGN})
    set_target_properties(${name} PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${BARAGGAN_MODULO}/../.umbra/modulos")
    target_compile_features(${name} PRIVATE cxx_std_23)
    target_compile_definitions(${name} PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS)
    target_compile_options(${name} PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/gerado")
    # Só os cabeçalhos: o código das bibliotecas embutidas já está no executável.
    target_include_directories(${name} SYSTEM PRIVATE ${imgui_SOURCE_DIR} ${VMA_INCLUDE_DIR} ${GLM_INCLUDE_DIR} ${Vulkan_INCLUDE_DIRS})
    target_link_libraries(${name} PRIVATE SDL3::SDL3 nlohmann_json::nlohmann_json)
    if(WIN32)
        target_link_libraries(${name} PRIVATE vigilia-engine)
    endif()
    if(sanitizer)
        target_compile_options(${name} PRIVATE ${sanitizer} -fno-omit-frame-pointer)
        target_link_options(${name} PRIVATE ${sanitizer})
    endif()
    add_dependencies(${name} build-stamp vigilia-engine)
    add_dependencies(modulo ${name})
endfunction()
if(BARAGGAN_MODULO)
    add_custom_target(modulo)
    add_subdirectory("${BARAGGAN_MODULO}" "${CMAKE_CURRENT_BINARY_DIR}/modulo")
endif()

# `cmake --install engine/build --component jogo --prefix PASTA` separa o que o
# jogo abre ao rodar. engine/run e scene/ esperam encontrar build/ ao lado.
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME jogo)
if(WIN32)
    install(TARGETS baraggan-game daylight RUNTIME DESTINATION engine/build)
else()
    install(TARGETS daylight LIBRARY DESTINATION engine/build)
    install(PROGRAMS run DESTINATION engine)
endif()
install(FILES GUIA.md README.md PADRAO.md LICENSE TERCEIROS.md CMakeLists.txt DESTINATION engine)
install(DIRECTORY templates blueprints licencas DESTINATION engine)
install(DIRECTORY tests/scenarios DESTINATION engine/tests)
install(TARGETS vigilia-engine umbra-menu RUNTIME DESTINATION engine/build)
list(TRANSFORM shaders PREPEND "${CMAKE_CURRENT_BINARY_DIR}/")
install(FILES ${shaders} DESTINATION engine/build)
install(DIRECTORY "${livre}/" DESTINATION engine/build/livre)
install(DIRECTORY "${assets}/" DESTINATION engine/assets)
install(FILES "${assets}/Motion/Creditos-Movimento.txt" DESTINATION engine/build)
install(DIRECTORY src/ DESTINATION engine/src
    FILES_MATCHING PATTERN "*.inc" PATTERN "case_actions.hpp")
install(DIRECTORY scene/ DESTINATION engine/scene
    FILES_MATCHING PATTERN "*.py" PATTERN "*.json" PATTERN "*.glb" PATTERN "blocks.cpp" PATTERN "test_*" EXCLUDE
    PATTERN "__pycache__" EXCLUDE)
