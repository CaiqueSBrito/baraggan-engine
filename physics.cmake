include(FetchContent)

function(venn_fetch_jolt)
    # Opções locais ao FetchContent: não alteram o cache nem os alvos da engine.
    foreach(option IN ITEMS OVERRIDE_CXX_FLAGS GENERATE_DEBUG_SYMBOLS INTERPROCEDURAL_OPTIMIZATION
                            CROSS_COMPILE_ARM JPH_BUILD_SHARED_LIBS DOUBLE_PRECISION
                            USE_STATIC_MSVC_RUNTIME_LIBRARY FLOATING_POINT_EXCEPTIONS_ENABLED
                            ENABLE_ALL_WARNINGS ENABLE_INSTALL ENABLE_OBJECT_STREAM
                            JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE
                            DEBUG_RENDERER_IN_DEBUG_AND_RELEASE DEBUG_RENDERER_IN_DISTRIBUTION
                            PROFILER_IN_DEBUG_AND_RELEASE PROFILER_IN_DISTRIBUTION
                            USE_SSE4_1 USE_SSE4_2 USE_AVX USE_AVX2 USE_AVX512 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
        set(${option} OFF)
    endforeach()
    set(CPP_EXCEPTIONS_ENABLED ON)
    set(CPP_RTTI_ENABLED ON)
    FetchContent_Declare(jolt
        URL https://codeload.github.com/jrouwe/JoltPhysics/tar.gz/refs/tags/v5.7.0
        URL_HASH SHA256=9a0a405f2375dc4bd9f72486c56e1cbc7794c6a62e42fc48fadea45dfc93dacc
        SOURCE_SUBDIR Build)
    FetchContent_MakeAvailable(jolt)
endfunction()
venn_fetch_jolt()

# Os requisitos de compilação do Jolt (inclusive SIMD) só chegam à ponte.
add_library(venn_rubble STATIC
    "${CMAKE_CURRENT_LIST_DIR}/src/physics/rubble.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/src/physics/solids.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/src/physics/vehicle.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/src/physics/ragdoll.cpp")
target_compile_features(venn_rubble PRIVATE cxx_std_23)
target_compile_definitions(venn_rubble PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE)
if(VIGILIA_DEVELOPMENT)
    target_compile_definitions(venn_rubble PRIVATE VIGILIA_DEVELOPMENT)
endif()
target_include_directories(venn_rubble SYSTEM PRIVATE ${GLM_INCLUDE_DIR})
target_link_libraries(venn_rubble PRIVATE Jolt::Jolt nlohmann_json::nlohmann_json)
target_link_libraries(vigilia-engine PRIVATE venn_rubble)
