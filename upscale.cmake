# A licença do SDK só permite distribuir as bibliotecas dentro do aplicativo e pede
# atribuição à NVIDIA; por isso nada dele entra no repositório e a opção nasce desligada.
option(VIGILIA_DLSS "Baixar o SDK DLSS da NVIDIA e oferecer a reconstrução opcional" OFF)
if(VIGILIA_DLSS)
    set(dlss "${CMAKE_CURRENT_BINARY_DIR}/dlss")
    set(dlss_library lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16)
    foreach(entry IN ITEMS
            LICENSE.txt=d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0
            include/nvsdk_ngx_defs.h=ea23f33497cd274860d1c25a97644fce807dcb0037c594547203343103fad03e
            include/nvsdk_ngx_defs_vk.h=0a24d0861ace7d6b9362a67b7f08bea1b33ea123c5ce730b19133de8a891d031
            include/nvsdk_ngx_helpers_vk.h=c192bff72138f12f770db48e12c1d8f712dfc81ea0e8e055ebb27d8dd1b31623
            include/nvsdk_ngx_params.h=943bc8cc5cdae03b6303016fbad3183636f2335ae27a2d18776798c3b4efabbc
            include/nvsdk_ngx_vk.h=2d364ce7132881eb669e9498fd570d74cba563b1fbebc82c235f8e1ad2dd8b6d
            lib/Linux_x86_64/libnvsdk_ngx.a=d3c50bb0d9624fc35e502a8e929b8fc1e2b505017ebdb84c0d5b627e11a235df
            ${dlss_library}=30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6)
        string(REPLACE "=" ";" entry "${entry}")
        list(GET entry 0 path)
        list(GET entry 1 hash)
        # Com o hash certo no disco, o CMake não volta a baixar.
        file(DOWNLOAD "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/${path}" "${dlss}/${path}"
             EXPECTED_HASH SHA256=${hash})
    endforeach()
    target_compile_definitions(vigilia-engine PRIVATE VIGILIA_DLSS)
    target_include_directories(vigilia-engine SYSTEM PRIVATE "${dlss}/include")
    target_link_libraries(vigilia-engine PRIVATE "${dlss}/lib/Linux_x86_64/libnvsdk_ngx.a" ${CMAKE_DL_LIBS})
    # O NGX procura o modelo ao lado do executável.
    file(COPY "${dlss}/${dlss_library}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
    install(FILES "${dlss}/${dlss_library}" DESTINATION engine/build)
    install(FILES "${dlss}/LICENSE.txt" DESTINATION engine/build RENAME NVIDIA_DLSS_LICENSE.txt)
endif()
