#include "trace.hpp"
#include <cstdio>

namespace venn {
namespace {
constexpr const char* names[] = {
    "estrutura", "colisores", "jolt", "navegacao", "comportamento", "deformacao", "geometria", "texturas",
    "comandos", "envio", "cerca", "aquisicao", "ociosa", "apresentacao", "cameras", "captura_png", "audio",
    "interface", "ocorrencia", "blueprints", "roteiro", "outros"
};
static_assert(std::size(names) == size_t(Slice::Count));
}

FrameTrace::FrameTrace(std::filesystem::path file) : path(std::move(file)), mark(SDL_GetTicksNS()) {
    rows.reserve(65536);
    active = this;
}

void FrameTrace::finish(uint64_t now, double ms, bool captured, bool measured, const Metrics& m) {
    spent[size_t(slice)] += now-mark;
    mark = now;
    // Os tempos de GPU lidos agora são de um quadro já apresentado.
    for (size_t i = rows.size(); i-- > 0 && rows[i].frame >= m.gpuFrame;) {
        if (rows[i].frame != m.gpuFrame) continue;
        rows[i].gpu = {float(m.gpuMs),float(m.shadowsMs),float(m.surfacesMs),float(m.lightingMs),float(m.resolveMs)};
        rows[i].timed = true;
    }
    rows.push_back({spent,ms,cutMs,{},m.frame,m.uploads-uploads,m.visibleTriangles,captured,measured,false});
    uploads = m.uploads;
    spent = {};
    cutMs = 0;
}

FrameTrace::~FrameTrace() {
    active = nullptr;
#ifdef _WIN32
    auto* out = _wfopen(path.c_str(),L"w");
#else
    auto* out = std::fopen(path.c_str(),"w");
#endif
    if (!out) {
        std::perror(path.string().c_str());
        return;
    }
    std::fputs("quadro,medido,captura,quadro_ms",out);
    for (const auto* name : names) std::fprintf(out,",%s_ms",name);
    std::fputs(",recorte_ms,gpu_ms,gpu_sombras_ms,gpu_superficies_ms,gpu_iluminacao_ms,gpu_resolucao_ms,"
               "blocos_textura,triangulos\n",out);
    for (const auto& r : rows) {
        std::fprintf(out,"%u,%d,%d,%.4f",r.frame,r.measured,r.captured,r.ms);
        for (const auto ns : r.spent) std::fprintf(out,",%.4f",ns*1e-6);
        std::fprintf(out,",%.4f",r.cutMs);
        for (const auto v : r.gpu) r.timed ? std::fprintf(out,",%.4f",v) : std::fputs(",",out);
        std::fprintf(out,",%u,%u\n",r.uploads,r.triangles);
    }
    if (std::fclose(out)) std::perror(path.string().c_str());
}
}
