#pragma once

#include "../case/content.hpp"
#include "baraggan_build.hpp" // Gerado: o resumo dos cabeçalhos e do compilador.
#include <cstring>
#include <filesystem>

#ifdef _WIN32
#define BARAGGAN_EXPORT __declspec(dllexport)
#else
#define BARAGGAN_EXPORT __attribute__((visibility("default")))
#endif

namespace venn {
// O módulo herda classes do motor: só serve se os dois viram os mesmos cabeçalhos e o mesmo compilador.
inline bool sameBuild(const char* build) { return std::strcmp(build,BARAGGAN_BUILD) == 0; }

// `extern "C" const CaseContent* baraggan_modulo(const char* build)`, exportada pelo módulo.
using ModuleEntry = const CaseContent* (*)(const char* build);

// Abre o módulo nativo do projeto e liga o elenco dele em `caseContent`. Fica aberto até o fim do processo: as partidas
// guardam código dele. Lança com a causa se o arquivo não existe, não abre ou é de outra compilação.
void openModule(const std::filesystem::path& path);
} // namespace venn
