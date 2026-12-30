#pragma once

#include <imgui.h>

namespace venn::art {
// IDs pertencem ao renderizador da sessão. Projetos sem ilustrações usam a UI textual.
inline ImTextureID cover{}, logo{}, portrait{}, devices{};
inline bool available() { return cover || logo || portrait || devices; }
}
