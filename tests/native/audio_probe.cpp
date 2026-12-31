// Banco de prova do som: monta uma casa de um roteiro JSON, mede os cômodos e mistura sem placa de som.
// Compilado e conferido por test_acoustics.py. As funções do SDL que audio.cpp usa são as de baixo: o "dispositivo"
// é só o callback, chamado bloco a bloco por quem renderiza.
#include "../../src/world/vg10.hpp"
#include "../../src/audio/acoustics.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/render/renderer.hpp"
#include "../../src/audio/utterance.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
static size_t allocations = 0;
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) {
    ++allocations;
    return __real__Znwm(size);
}

namespace {
SDL_AudioPostmixCallback mixer = nullptr;
void* mixed = nullptr;
std::string folder;
Uint64 now = 1'000'000'000; // O relógio anda com o som misturado.
}
extern "C" {
bool SDL_InitSubSystem(SDL_InitFlags) { return true; }
void SDL_QuitSubSystem(SDL_InitFlags) {}
const char* SDL_GetBasePath() { return folder.c_str(); }
const char* SDL_GetError() { return ""; }
Uint64 SDL_GetTicksNS() { return now; }
void SDL_LogWarn(int, const char*, ...) {}
SDL_AudioStream* SDL_OpenAudioDeviceStream(SDL_AudioDeviceID, const SDL_AudioSpec*, SDL_AudioStreamCallback, void*) {
    return reinterpret_cast<SDL_AudioStream*>(&folder);
}
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream*) { return 1; }
bool SDL_SetAudioPostmixCallback(SDL_AudioDeviceID, SDL_AudioPostmixCallback callback, void* user) {
    mixer = callback;
    mixed = user;
    return true;
}
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream*) { return true; }
void SDL_DestroyAudioStream(SDL_AudioStream*) {}
}

namespace {
using namespace venn;
using Json = nlohmann::json;
using glm::vec3;

vec3 vector(const Json& j) { return {j[0].get<float>(),j[1].get<float>(),j[2].get<float>()}; }

// Corpos: x, z, meias dimensões, eixo, base e topo, como no pacote; portas, mesa, poltrona, tapete e rádio primeiro.
Room build(const Json& plan) {
    Room room;
    vg10::layout(room);
    room.doors = plan.value("portas",0);
    const auto body = [](const Json& b) { return Body{{b[0],b[1]},{b[2],b[3]},{b[4],b[5]},b[6],b[7]}; };
    for (const auto& b : plan.at("corpos")) room.bodies.push_back(body(b));
    for (const auto& b : plan.at("vidros")) room.panes.push_back(body(b));
    for (const auto& s : plan.at("lajes")) room.slabs.push_back({{s[0],s[1]},{s[2],s[3]},s[4],s[5]});
    for (const auto& z : plan.at("zonas")) room.zones.push_back({{z[0],z[1]},{z[2],z[3]},z[4],""});
    for (const auto& s : plan.value("sons",Json::array()))
        room.sounds.push_back({s[0].get<std::string>(),vector(s[1]),s[2].get<float>(),s[3].get<float>(),s[4].get<float>()});
    room.hasNavigation = true;
    room.soundMaterials = plan.at("materiais").get<std::vector<uint8_t>>();
    room.floorMaterials = plan.at("pisos").get<std::vector<uint8_t>>();
    room.removed.assign(room.bodies.size(),0);
    for (const int i : plan.value("ausentes",std::vector<int>{})) room.removed[size_t(i)] = 1;
    room.reindex();
    return room;
}

Json reported(const Acoustics& acoustics, int place) {
    const auto r = acoustics.reverb(place);
    return {{"lugar",place},{"segundos",{r.seconds.x,r.seconds.y,r.seconds.z}},{"nivel",r.level}};
}

Json run(const Json& script) {
    Room room = build(script.at("casa"));
    View view{{0,1.6f,0},{0,0,1}};
    folder = script.at("pasta");
    std::optional<Acoustics> acoustics(std::in_place,room);
    std::optional<Audio> audio(std::in_place);
    if (!mixer) throw std::runtime_error("o mixer não abriu");
    audio->setRoom(room,*acoustics);

    const int rate = script.value("taxa",48000), block = script.value("bloco",800); // 1/60 s
    const SDL_AudioSpec spec{SDL_AUDIO_F32,2,rate};
    std::vector<float> sound, buffer(size_t(block)*2);
    Json out{{"passos",Json::array()}};
    double mixing = 0, thinking = 0, slowest = 0;
    size_t blocks = 0, inside = 0;
    float rain = 0;
    bool muted = false;
    VehicleSound vehicle;
    const auto clock = [] { return std::chrono::steady_clock::now(); };
    const auto since = [&](auto start) { return std::chrono::duration<double,std::micro>(clock()-start).count(); };
    std::vector<int> loops;
    std::string speech; float remaining = 0, pace = 1; vec3 mouth{}; // Fala em curso, com o ritmo da legenda.
    for (const auto& step : script.at("passos")) {
        const std::string op = step.at("op");
        Json said = nullptr;
        if (op == "ouvinte") {
            view.eye = vector(step.at("ponto"));
            if (step.contains("frente")) view.forward = vector(step.at("frente"));
        }
        else if (op == "tocar") said = audio->play(step.at("clipe").get<std::string>(),vector(step.at("ponto")),step.value("nivel",.6f));
        else if (op == "pools") {
            const auto before = allocations;
            const auto owned = audio->ownedBytes();
            int stale = 0;
            bool valid = true;
            for (int cycle = 0; cycle < 10; ++cycle) {
                const int first = audio->loop("chiado",view.eye);
                if (!first || (stale && audio->setLoop(stale,1))) valid = false;
                if (stale) audio->stopLoop(stale);
                if (!audio->setLoop(first,1)) valid = false;
                stale = first;
                for (int i = 1; i < 64; ++i) if (!audio->loop("chiado",view.eye)) valid = false;
                if (audio->loop("chiado",view.eye)) valid = false;
                for (int i = 0; i < 49; ++i) audio->play("chiado",view.eye);
                for (int i = 0; i < 17; ++i) audio->ui("chiado");
                for (int i = 0; i < 25; ++i) audio->effect(0,view.eye);
                const auto full = audio->poolStats();
                for (auto p : {full.shots,full.ui,full.loops,full.effects})
                    if (p.active != p.limit || p.capacity != p.limit || p.expansions != 2 ||
                        p.saturated != static_cast<size_t>(cycle+1)) valid = false;
                std::fill(buffer.begin(),buffer.end(),0.f);
                mixer(mixed,&spec,buffer.data(),int(buffer.size()*sizeof(float)));
                audio->reset();
                const auto cleared = audio->poolStats();
                for (auto p : {cleared.shots,cleared.ui,cleared.loops,cleared.effects})
                    if (p.active || p.capacity != p.limit || !p.resets) valid = false;
            }
            const auto delta = allocations-before;
            const auto p = audio->poolStats();
            said = {valid,delta,audio->ownedBytes()==owned,p.loops.stale,p.loops.resets};
        }
        else if (op == "laco") {
            loops.push_back(audio->loop(step.at("clipe").get<std::string>(),vector(step.at("ponto"))));
            audio->setLoop(loops.back(),step.value("nivel",.6f),1,vector(step.at("ponto")));
        }
        else if (op == "calar") { for (const int id : loops) audio->stopLoop(id); loops.clear(); }
        else if (op == "efeito") audio->effect(step.at("tipo"),vector(step.at("ponto")));
        else if (op == "interface") said = audio->ui(step.at("clipe").get<std::string>(),step.value("nivel",.6f));
        else if (op == "passo") audio->tread(vector(step.at("ponto")),vector(step.at("apoio")),step.value("forca",.1f),step.value("altura",.8f));
        else if (op == "material") {
            const auto found = acoustics->surface(vector(step.at("ponto")),vector(step.at("apoio")));
            said = found ? int(*found) : -1;
        }
        else if (op == "porta") view.motion[step.at("porta").get<int>()] = room.swung(step.at("porta"),step.at("angulo"));
        else if (op == "romper") {
            for (const int i : step.value("corpos",std::vector<int>{})) room.removed[size_t(i)] = 1;
            for (const int i : step.value("vidros",std::vector<int>{})) room.panes[size_t(i)] = {};
            if (step.contains("laje")) room.slabs.erase(room.slabs.begin()+step["laje"].get<int>());
            room.reindex();
        }
        else if (op == "ajuste") acoustics->setReverb(step.at("zona"),step.at("vezes"));
        else if (op == "fechado") audio->setEnclosed(step.at("sim"));
        else if (op == "pausa") audio->setPaused(step.at("sim"));
        else if (op == "recomecar") audio->reset();
        else if (op == "mudo") muted = step.at("sim");
        else if (op == "chuva") rain = step.at("nivel");
        else if (op == "cabine") {
            vehicle.position = vector(step.at("fonte"));
            vehicle.opening = step.at("abertura");
            vehicle.cabin = step.at("dentro");
            vehicle.radio = step.at("radio");
        }
        else if (op == "trovao") audio->thunder(step.at("atraso"),step.at("nivel"));
        else if (op == "volume_ambiente") audio->setVolumes({.ambient = step.at("nivel")});
        else if (op == "falar") {
            speech = step.at("texto").get<std::string>();
            remaining = step.at("resta").get<float>();
            pace = step.value("ritmo",1.f);
            mouth = vector(step.at("ponto"));
        }
        else if (op == "medir") said = reported(*acoustics,acoustics->place(vector(step.at("ponto"))));
        else if (op == "zonas") {
            said = Json::array();
            for (int i = Acoustics::outside; i < int(room.zones.size()); ++i) said.push_back(reported(*acoustics,i));
        }
        else if (op == "quadros") {
            if (!speech.empty()) said = Json::array();
            for (int i = 0; i < step.at("vezes"); ++i) {
                const auto before = clock();
                acoustics->update(view);
                audio->update(view.eye,view.forward,rain,muted,vehicle);
                thinking += since(before);
                if (!speech.empty()) {
                    const auto shape = audio->voice(0,mouth,speech.c_str(),std::max(remaining,0.f));
                    said.push_back(shape.known ? shape.open : -1.f);
                    remaining -= pace*float(block)/float(rate);
                }
                const size_t made = allocations;
                const auto start = clock();
                mixer(mixed,&spec,buffer.data(),int(buffer.size()*sizeof(float)));
                const double spent = since(start);
                inside += allocations-made;
                mixing += spent;
                slowest = std::max(slowest,spent);
                ++blocks;
                now += Uint64(block)*1'000'000'000u/Uint64(rate);
                if (step.value("gravar",true)) sound.insert(sound.end(),buffer.begin(),buffer.end());
            }
        }
        else throw std::runtime_error("ação desconhecida: "+op);
        out["passos"].push_back(std::move(said));
    }
    if (script.contains("saida")) {
        std::ofstream file(script["saida"].get<std::string>(),std::ios::binary);
        file.write(reinterpret_cast<const char*>(sound.data()),std::streamsize(sound.size()*sizeof(float)));
    }
    out["alocacoes"] = inside;
    out["bloco_us"] = blocks ? mixing/double(blocks) : 0;
    out["pior_us"] = slowest;
    out["quadro_us"] = blocks ? thinking/double(blocks) : 0;
    return out;
}
} // namespace

int main() try {
    std::cout << run(Json::parse(std::cin)).dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
