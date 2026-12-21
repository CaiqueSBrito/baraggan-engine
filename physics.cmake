include(FetchContent)

function(venn_fetch_jolt)
    # Opções locais ao FetchContent: não alteram o cache nem os alvos da engine.
    foreach(option IN ITEMS OVERRIDE_CXX_FLAGS GENERATE_DEBUG_SYMBOLS INTERPROCEDURAL_OPTIMIZATION
                            CROSS_COMPILE_ARM BUILD_SHARED_LIBS DOUBLE_PRECISION
                            USE_STATIC_MSVC_RUNTIME_LIBRARY FLOATING_POINT_EXCEPTIONS_ENABLED
                            ENABLE_ALL_WARNINGS ENABLE_INSTALL ENABLE_OBJECT_STREAM JPH_ENABLE_VULKAN
                            DEBUG_RENDERER_IN_DEBUG_AND_RELEASE DEBUG_RENDERER_IN_DISTRIBUTION
                            PROFILER_IN_DEBUG_AND_RELEASE PROFILER_IN_DISTRIBUTION
                            USE_SSE4_1 USE_SSE4_2 USE_AVX USE_AVX2 USE_AVX512 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
        set(${option} OFF)
    endforeach()
    set(CPP_EXCEPTIONS_ENABLED ON)
    set(CPP_RTTI_ENABLED ON)
    FetchContent_Declare(jolt
        URL https://codeload.github.com/jrouwe/JoltPhysics/tar.gz/refs/tags/v5.4.0
        URL_HASH SHA256=1d2fdc33ef9a2da69efd704adc0a97da7c6ed698c2bded04b0c36f31207b0829
        SOURCE_SUBDIR Build)
    FetchContent_MakeAvailable(jolt)
endfunction()
venn_fetch_jolt()

# Os requisitos de compilação do Jolt (inclusive SIMD) só chegam à ponte.
add_library(venn_rubble STATIC "${CMAKE_CURRENT_LIST_DIR}/venn/rubble.cpp")
target_compile_features(venn_rubble PRIVATE cxx_std_23)
target_compile_definitions(venn_rubble PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE)
target_include_directories(venn_rubble SYSTEM PRIVATE ${GLM_INCLUDE_DIR})
target_link_libraries(venn_rubble PRIVATE Jolt::Jolt nlohmann_json::nlohmann_json)
target_link_libraries(vigilia-engine PRIVATE venn_rubble)
