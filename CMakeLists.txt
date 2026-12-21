cmake_minimum_required(VERSION 3.24)
project(Venn VERSION 0.9.2 LANGUAGES CXX)

find_package(SDL3 3.4 CONFIG REQUIRED)
find_package(Vulkan 1.3 REQUIRED COMPONENTS glslangValidator)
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
           "${scene}/structure.py" "${scene}/grounds.py" "${scene}/plan.json")
file(GLOB models CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../game/Furniture/*/*.glb"
     "${CMAKE_CURRENT_SOURCE_DIR}/../game/Props/Service/*.glb")
list(APPEND inputs ${models} "${CMAKE_CURRENT_SOURCE_DIR}/../game/Props/Miscellaneous/workbench.glb")
add_custom_command(OUTPUT casa.vig casa.edit.json
    COMMAND Python3::Interpreter "${scene}/bake.py" $<TARGET_FILE:daylight> "${CMAKE_CURRENT_BINARY_DIR}/casa.vig"
    DEPENDS daylight ${inputs} VERBATIM)
foreach(shader IN ITEMS room.vert room.frag probe.vert probe.frag shadow.vert screen.vert lighting.frag
                        glass.vert glass.frag dust.vert dust.frag meter.comp resolve.frag)
    set(source ${shader})
    set(defines)
    set(extra)
    if(shader MATCHES "^probe\\.")
        string(REPLACE "probe." "room." source ${shader})
        set(defines -DPROBE)
    endif()
    if(source STREQUAL "room.frag")
        set(extra venn/grain.glsl venn/penumbra.glsl)
    elseif(source STREQUAL "glass.frag")
        set(extra venn/rain.glsl)
    elseif(source STREQUAL "room.vert" OR source STREQUAL "shadow.vert")
        set(extra venn/wind.glsl)
    endif()
    list(APPEND shaders "${shader}.spv")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND Vulkan::glslangValidator -V --target-env vulkan1.3 --target-env spirv1.5
                ${defines} -o ${shader}.spv "${CMAKE_CURRENT_SOURCE_DIR}/venn/${source}"
        DEPENDS venn/${source} venn/light.glsl scene/daylight.glsl ${extra} VERBATIM)
endforeach()
add_executable(vigilia-engine venn/main.cpp venn/editor.cpp venn/exploration.cpp venn/audio.cpp venn/renderer.cpp
                              casa.vig casa.edit.json ${shaders})
target_compile_features(vigilia-engine PRIVATE cxx_std_23)
target_compile_definitions(vigilia-engine PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
                                                 VIGILIA_VERSION="${PROJECT_VERSION}")
target_compile_options(vigilia-engine PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(vigilia-engine PRIVATE venn_support)
