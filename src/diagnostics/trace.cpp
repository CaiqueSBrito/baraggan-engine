#include "trace.hpp"
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <type_traits>

namespace venn {
namespace {
constexpr const char* names[] = {
    "estrutura", "colisores", "jolt", "navegacao", "comportamento", "deformacao", "geometria", "texturas",
    "comandos", "envio", "cerca", "aquisicao", "ociosa", "apresentacao", "cameras", "captura_png", "audio",
    "interface", "ocorrencia", "blueprints", "roteiro", "outros"
};
static_assert(std::size(names) == size_t(Slice::Count));
constexpr const char* passes[] = {"personagens", "setores", "sol", "texturas", "abajur", "luzes_fixas",
    "lanterna", "sonda", "materiais", "vidro", "nevoa", "reflexos", "luz", "poeira", "exposicao", "foco", "bloom", "saida"};
constexpr const char* maps[] = {"proximo", "medio", "distante"};
static_assert(std::size(passes) == EffectCount && std::size(maps) == ShadowTrace::maps);

constexpr const char* guardReasons[]{"free","current_page","current_collider","ahead_page","ahead_collider","water","outside"};
static_assert(std::size(guardReasons) == VehicleFrameMeasure::Count);

// Nome e valor percorrem a mesma lista, também nas linhas em que o carro não simulou.
void vehicleColumns(std::FILE* out, const VehicleFrameMeasure* m, uint64_t allocated, uint64_t usage, uint64_t budget,
                    bool driver, bool header = false) {
    const auto column = [&](const char* field, auto value) {
        if (header) std::fprintf(out,",vehicle_%s",field);
        else if (!m) std::fputc(',',out);
        else if constexpr (std::is_floating_point_v<decltype(value)>) std::fprintf(out,",%.6f",double(value));
        else if constexpr (std::is_integral_v<decltype(value)>) std::fprintf(out,",%llu",static_cast<unsigned long long>(value));
        else std::fprintf(out,",%s",value);
    };
    if (header) std::fputs(",vehicle_sample",out);
    else std::fprintf(out,",%d",m != nullptr);
    const VehicleFrameMeasure empty;
    const auto& v = m ? *m : empty;
    column("ms",v.vehicleMs); column("jolt_ms",v.joltMs);
    column("steps",v.steps); column("no_step",v.noStep);
    column("held_s",v.heldSeconds); column("discarded_s",v.discardedSeconds);
    column("before_x",v.before.x); column("before_y",v.before.y); column("before_z",v.before.z);
    column("after_x",v.after.x); column("after_y",v.after.y); column("after_z",v.after.z);
    column("vx",v.velocity.x); column("vy",v.velocity.y); column("vz",v.velocity.z);
    column("mask",v.mask); column("min_contacts",v.minContacts); column("max_zero_run",v.maxZeroRun);
    column("block_revision",v.revision); column("support_key",v.supportKey); column("gap_key",v.gapKey);
    column("published_key",v.publishedKey); column("gap_m",v.gap); column("brake_m",v.brake);
    column("guard_reason",guardReasons[v.reason]);
    for (size_t i = 0; i < v.reasons.size(); ++i) column(guardReasons[i],v.reasons[i]);
    column("corridors",v.corridors); column("pages",v.pages); column("missing_pages",v.missingPages);
    column("replaced_pages",v.replacedPages); column("obsolete_pages",v.obsoletePages);
    column("width_m",v.width); column("length_m",v.length); column("page_ms",v.pageMs);
    column("wanted",v.wanted); column("retained",v.retained); column("requests",v.requests);
    column("full",v.full); column("shared",v.shared); column("prepared",v.prepared); column("inserted",v.inserted);
    column("removed",v.removed); column("discarded",v.discarded);
    column("prepare_ms",v.prepareMs); column("publish_ms",v.publishMs);
    column("vma_bytes",allocated); column("local_use_bytes",usage); column("local_budget_bytes",budget);
    column("driver_budget",driver);
}
}

bool shadowTraceEnabled() {
    const auto* trace = std::getenv("VIGILIA_QUADROS");
    const auto* mode = std::getenv("VIGILIA_QUADROS_GPU");
    return trace && *trace && mode && std::string_view(mode) == "1";
}



FrameTrace::FrameTrace(std::filesystem::path file) : path(std::move(file)),
    vehicleDetail([] { const auto* on = std::getenv("VIGILIA_QUADROS_VEICULO"); return on && std::string_view(on) == "1"; }()),
    mark(SDL_GetTicksNS()) {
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
        if (gpuDetail) {
            for (size_t j = 0; j < EffectCount; ++j) detail[i].passes[j] = float(m.effects[j]);
            detail[i].shadows = m.shadowTrace;
        }
        rows[i].timed = true;
    }
    if (vehicleDetail && vehicle.sample) {
        vehicles.push_back({rows.size(),vehicle,m.allocated,m.localUsage,m.localBudget,m.driverBudget});
        vehicle = {};
    }
    rows.push_back({spent,ms,cutMs,{},m.frame,m.uploads-uploads,m.visibleTriangles,captured,measured,false});
    if (gpuDetail) detail.emplace_back();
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
               "blocos_textura,triangulos",out);
    if (gpuDetail) {
        for (auto* name : passes) std::fprintf(out,",gpu_passe_%s_ms",name);
        for (auto* map : maps) std::fprintf(out,",sol_%s_ms,sol_%s_texels",map,map);
        std::fputs(",sonda_atualizada,sonda_motivo",out);
    }
    if (vehicleDetail) vehicleColumns(out,nullptr,0,0,0,false,true);
    std::fputc('\n',out);
    size_t cursor = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        std::fprintf(out,"%u,%d,%d,%.4f",r.frame,r.measured,r.captured,r.ms);
        for (const auto ns : r.spent) std::fprintf(out,",%.4f",ns*1e-6);
        std::fprintf(out,",%.4f",r.cutMs);
        for (const auto v : r.gpu) r.timed ? std::fprintf(out,",%.4f",v) : std::fputs(",",out);
        std::fprintf(out,",%u,%u",r.uploads,r.triangles);
        if (gpuDetail) {
            for (const auto v : detail[i].passes) r.timed ? std::fprintf(out,",%.4f",v) : std::fputc(',',out);
            const auto& s = detail[i].shadows;
            for (size_t j = 0; j < ShadowTrace::maps; ++j)
                r.timed ? std::fprintf(out,",%.4f,%u",s.ms[j],s.pixels[j]) : std::fputs(",,",out);
            r.timed ? std::fprintf(out,",%d,%u",s.probeCause != 0,s.probeCause) : std::fputs(",,",out);
        }
        if (vehicleDetail) {
            if (cursor < vehicles.size() && vehicles[cursor].row == i) {
                const auto& v = vehicles[cursor++];
                vehicleColumns(out,&v.measure,v.allocated,v.localUsage,v.localBudget,v.driverBudget);
            } else vehicleColumns(out,nullptr,0,0,0,false);
        }
        std::fputc('\n',out);
    }
    if (std::fclose(out)) std::perror(path.string().c_str());
}
}
