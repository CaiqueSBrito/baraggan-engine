cmake_minimum_required(VERSION 3.24)
project(Venn VERSION 0.2 LANGUAGES CXX)

find_package(SDL3 3.4 CONFIG REQUIRED)
find_package(Vulkan 1.3 REQUIRED COMPONENTS glslangValidator)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
find_path(GLM_INCLUDE_DIR glm/glm.hpp REQUIRED)
find_path(VMA_INCLUDE_DIR vk_mem_alloc.h REQUIRED)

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
set(inputs "${scene}/bake.py" "${scene}/engraving.py" "${scene}/scene.json")
foreach(model IN ITEMS sofa kilim armchair coffee lamp library regulator)
    list(APPEND inputs "${CMAKE_CURRENT_SOURCE_DIR}/../game/Furniture/LivingRoom/${model}.glb")
endforeach()
add_custom_command(OUTPUT sala.vig
    COMMAND Python3::Interpreter "${scene}/bake.py" "${CMAKE_CURRENT_BINARY_DIR}/sala.vig"
    DEPENDS ${inputs} VERBATIM)
foreach(shader IN ITEMS room.vert room.frag shadow.vert screen.vert lighting.frag resolve.frag)
    list(APPEND shaders "${shader}.spv")
    add_custom_command(OUTPUT ${shader}.spv
        COMMAND Vulkan::glslangValidator -V --target-env vulkan1.3 -o ${shader}.spv "${CMAKE_CURRENT_SOURCE_DIR}/venn/${shader}"
        DEPENDS venn/${shader} venn/light.glsl VERBATIM)
endforeach()
add_executable(vigilia-engine venn/main.cpp venn/renderer.cpp sala.vig ${shaders})
target_compile_features(vigilia-engine PRIVATE cxx_std_23)
target_compile_definitions(vigilia-engine PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE VULKAN_HPP_NO_STRUCT_CONSTRUCTORS)
target_compile_options(vigilia-engine PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wno-missing-field-initializers>)
target_link_libraries(vigilia-engine PRIVATE venn_support)
