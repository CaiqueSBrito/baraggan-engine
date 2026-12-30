#include "module.hpp"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_loadso.h>
#include <stdexcept>
#include <string>

namespace venn {
void openModule(const std::filesystem::path& path) {
    std::error_code error;
    const auto file = std::filesystem::absolute(path,error); // Sem barra, o sistema procuraria só nas pastas dele.
    const auto text = file.u8string();
    const std::string name(text.begin(),text.end());
    if (error || !std::filesystem::is_regular_file(file,error)) throw std::runtime_error("Módulo do projeto não encontrado: "+name);
    SDL_SharedObject* const library = SDL_LoadObject(name.c_str());
    if (!library) throw std::runtime_error("O módulo do projeto não abriu: "+std::string(SDL_GetError()));
    const auto entry = reinterpret_cast<ModuleEntry>(SDL_LoadFunction(library,"baraggan_modulo"));
    if (!entry) throw std::runtime_error("O arquivo não é um módulo da Baraggan Engine: "+name);
    caseContent = entry(BARAGGAN_BUILD);
    if (!caseContent)
        throw std::runtime_error("O módulo do projeto é de outra compilação da engine: "+name+
                                 ". Compile os dois juntos, com o alvo `modulo`.");
}
} // namespace venn
