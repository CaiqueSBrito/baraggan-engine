// Banco de prova dos prontos que cruzam domínios: todos os de domains/all.hpp abertos juntos, na ordem do jogo, com a
// demolição, o Jolt e as criaturas de verdade, na sala de targets_probe.cpp e sem GPU. Os passos são os de itens_probe.cpp
// mais os daqui. Compilado e conferido por test_dominios.py.
#define VENN_ITEMS_BENCH_ONLY
#include "itens_probe.cpp"
#include "../../src/render/dust.hpp"
#include "../../src/actors/habitat.hpp"
#include "../../src/blueprint/nodes/casa.hpp"
#include "../../src/blueprint/nodes/caso.hpp"
#include "../../src/blueprint/nodes/criaturas.hpp"
#include "../../src/blueprint/nodes/pessoas.hpp"
#include "../../src/gameplay/session.hpp"
#include <SDL3/SDL_surface.h>
#include <imgui_internal.h>
#include <cmath>
#include <cstring>
#include <fstream>

// Fotografias sem PNG: largura, altura e os pontos.
static SDL_Surface* picture(int width, int height, const void* pixels) {
    auto* made = new SDL_Surface{};
    made->w = width, made->h = height, made->pitch = width*4;
    made->pixels = std::malloc(std::size_t(height)*std::size_t(made->pitch));
    if (pixels) std::memcpy(made->pixels,pixels,std::size_t(height)*std::size_t(made->pitch));
    return made;
}
extern "C" SDL_Surface* SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat, void* pixels, int) { return picture(width,height,pixels); }
extern "C" SDL_Surface* SDL_ConvertSurface(SDL_Surface* from, SDL_PixelFormat) { return picture(from->w,from->h,from->pixels); }
extern "C" void SDL_DestroySurface(SDL_Surface* one) { std::free(one->pixels), delete one; }
extern "C" bool SDL_SavePNG(SDL_Surface* one, const char* path) {
    std::ofstream out(path,std::ios::binary);
    out.write(reinterpret_cast<const char*>(&one->w),4).write(reinterpret_cast<const char*>(&one->h),4);
    return bool(out.write(static_cast<const char*>(one->pixels),std::streamsize(one->h)*one->pitch));
}
extern "C" SDL_Surface* SDL_LoadPNG(const char* path) {
    std::ifstream in(path,std::ios::binary);
    int size[2]{};
    if (!in.read(reinterpret_cast<char*>(size),8)) return nullptr;
    SDL_Surface* made = picture(size[0],size[1],nullptr);
    in.read(static_cast<char*>(made->pixels),std::streamsize(made->h)*made->pitch);
    return made;
}
extern "C" const char* SDL_GetError() { return ""; }

namespace venn { const char* padGuide() { return nullptr; } }

namespace {
struct SceneBench final : ItemsBench, Session {
    bool pay(std::string_view id, std::string_view receipt, double value) override { return payReceipt(path,id,receipt,value); }
    double fact(std::string_view) const override { return 0; }
    explicit SceneBench(const Json& plan)
        : ItemsBench(plan), path(plan.value("arquivo",std::string())), package(plan.at("pacote").get<std::string>()) {
        canvas.room = &room;
        canvas.drawn = &drawn;
        keys.adopt(room.blueprints.get());
        scene.session = this;
        if (const auto folder = plan.find("diretorio_inteligencia"); folder != plan.end() && folder->is_string())
            player->bindCognition(folder->get_ref<const std::string&>());
        open(domainOpeners,&dust,&package);
        targets.add([this](std::vector<Being>& out) { scene.people->beings(out); });
        targets.add([this](std::vector<Being>& out) { beastsBeings(*scene.beasts,out); });
        std::vector<Habitat::PartBox> boxes; // `caixas`: as partes da criatura, que no jogo vêm do modelo.
        for (const Json& one : plan.value("caixas",Json::array())) boxes.push_back({one[0],spot(one[1]),spot(one[2])});
        beastsHabitat(*scene.beasts)->shape("fera-teste",boxes);
    }
    void hurry(double speed, double target) override { times = speed; until = target; }
    void skip(double seconds) override {
        place.seconds += seconds;
        if (place.seconds >= until) hurry(1,never);
    }
    void sky(int) override {}
    void store(const Ticket& ticket, bool saving) override { asked.emplace_back(ticket,saving); }
    std::filesystem::path file() const override { return path; }

    void pass(int count) override {
        for (int i = 0; i < count; ++i) {
            ItemsBench::pass(1);
            place.seconds += 12.*dt*(times-1);
            if (place.seconds >= until) {
                place.seconds = until;
                hurry(1,never);
            }
            for (const auto& [ticket, saving] : std::exchange(asked,{})) {
                const std::string problem = saving ? saveSession(path,{*player,view,nullptr}) : loadSession(path,{*player,view,nullptr});
                if (!saving && problem.empty()) break;
                std::array<Value,2> out;
                out[saving].text = problem;
                player->resume(ticket,saving && !problem.empty(),std::span(out).first(saving ? 2 : 1));
            }
        }
    }
    // Como main.cpp: o painel aberto, as regras acima de 100, o uso da casa e as outras regras.
    std::string request(const CaseAction& one) {
        for (const auto& domain : opened) {
            if (domain->cover() < Cover::Finder) continue;
            if (domain->key(one.key) || domain->cover() >= Cover::Panel) return "painel";
        }
        const ActionId action = PlayerActions::idOf(one.key,one.shift);
        if (player->request(action,true)) return "regra";
        if (one.key == SDL_SCANCODE_E && !one.shift && player->usable()) return player->interact(), "casa";
        return player->request(action,false) ? "regra" : "";
    }
    Json story(const char* part) const {
        Json all;
        for (const auto& one : opened) if (one->key() == "caso") one->save(all);
        return all.is_object() ? all.value(part,Json::object()) : Json::object(); // Vazio: a parte está como nasceu.
    }
    Json play(const std::string& verb, const Json& with) override {
        if (verb == "apertar" || verb == "segurar") { // Segurada até `soltar`.
            targets.frame(view);
            const CaseAction& action = *keys.named(with.get<std::string>());
            if (verb == "segurar") keys.press(action.key);
            Json out = request(action);
            pass(1);
            return out;
        }
        if (verb == "soltar") return keys.clear(), pass(1), Json();
        if (verb == "tecla") {
            for (const auto& one : opened) if (one->cover() >= Cover::Finder && one->key(with)) return pass(1), true;
            return false;
        }
        if (verb == "painel") {
            for (const auto& one : opened)
                for (const char* name : {"inventario","aparelho","monitor","caderno","guia","relatorio","saude","conversa"}) if (one->shows(name)) return name;
            return std::ranges::any_of(opened,[](const auto& one) { return one->cover() == Cover::Finder; }) ? "visor" : "";
        }
        if (verb == "avisar") { // Um evento com nome, como o de outra regra: [nome, alvo, valor].
            Signal signal{eventNamed("evento.recebido"),{},with[0].get_ref<const std::string&>(),the(with[1])};
            signal.out[0].target = the(with[1]);
            signal.out[1].number = with.size() > 2 ? with[2].get<double>() : 0;
            scene.signals.push(signal);
            return pass(3), Json();
        }
        if (verb == "relogio") return place.seconds += with.get<double>(), pass(3), Json();
        if (verb == "hora") return std::fmod(place.now(),86400)/3600;
        if (verb == "campo") return story(with.get_ref<const std::string&>().c_str());
        if (verb == "respirar") {
            for (int n = with.get<int>(); n > 0; --n) {
                bool sprint = true;
                scene.items->breathe(sprint);
                pass(1);
            }
            return scene.items->holdingBreath;
        }
        if (verb == "entrevista") {
            ImGuiContext* gui = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = {1280, 720};
            unsigned char* pixels;
            int width, height;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            ImGui::NewFrame();
            ImGui::LogToClipboard();
            for (const auto& one : opened) if (one->shows("conversa")) one->draw(view);
            std::string text = gui->LogBuffer.c_str();
            ImGui::LogFinish();
            ImGui::EndFrame();
            ImGui::DestroyContext(gui);
            return text;
        }
        if (verb == "fotos") return story("caderno").value("fotos",Json::array()).size();
        if (verb == "pessoa") {
            const auto now = scene.people->state(the(with));
            Json out{{"estado",nameOf(now->condition)},{"causa",nameOf(now->harm)},{"soterrada",now->buried},{"lugar",list(*targets.at(the(with)))}};
            for (const auto& npc : player->blueprintMachine()->npcs())
                if (npc.id == with.get_ref<const std::string&>()) out.update({{"giro",npc.yaw},{"fala",npc.speechRemaining > 0 ? npc.speech.value_or("") : ""}});
            return out;
        }
        if (verb == "mudar") {
            scene.people->change(the(with[0]),*conditionNamed(with[1].get<std::string>()),*harmNamed(with[2].get<std::string>()));
            return pass(2), Json();
        }
        if (verb == "soterrar") return scene.people->bury(the(with[0]),with[1]), pass(1), Json();
        if (verb == "cansar") return scene.people->heal(0,-1,false), Json();
        if (verb == "ferir") return scene.people->wound({.loss = with[0],.severity = with[1],.bleeding = with[2]}), pass(2), Json();
        if (verb == "saude") {
            const auto now = scene.health->state();
            return {{"vida",now.life},{"folego",now.breath},{"feridas",now.wounds},{"sangramento",now.bleeding},{"preso",scene.people->pinned()}};
        }
        if (verb == "jogador") {
            const auto feet = player->feet();
            return {{"pes",{feet.x,feet.y,feet.z}},{"olho",{view.eye.x,view.eye.y,view.eye.z}},{"sentado",player->seated()}};
        }
        if (verb == "porta") {
            const auto door = scene.house->door(the(with));
            return {{"aberta",door.open},{"encostada",door.shut},{"trancada",door.locked},{"vedada",door.sealed}};
        }
        if (verb == "vedar") return scene.house->seal(the(with[0]),with[1]), Json();
        if (verb == "casa") { // O que os golpes fizeram; `with`: o corpo da parede.
            const auto poses = canvas.rubble ? canvas.rubble->snapshot().poses : std::vector<Rubble::Pose>{};
            return {{"pedras",poses.size()},{"paradas",std::ranges::count(poses,false,&Rubble::Pose::active)},
                    {"parede",bool(room.removed[with.get<std::size_t>()])},{"primeira",poses.empty() ? Json() : list(poses[0].position)}};
        }
        if (verb == "golpear") return scene.house->strike(the(with[0]),with[1],with[2],targets.player()), pass(2), Json();
        if (verb == "criatura") {
            const Habitat& all = *beastsHabitat(*scene.beasts);
            for (std::size_t i = 0; i < all.size(); ++i) {
                if (all.id(i) != with.get_ref<const std::string&>()) continue;
                const Creature& one = all.creature(i);
                Json lost = Json::array();
                for (std::size_t p = 0; p < one.species().parts.size(); ++p) if (one.wounds().lost(int(p))) lost.push_back(one.species().parts[p].id);
                return {{"viva",one.alive()},{"visivel",one.manifested()},{"vida",one.wounds().life()},{"pes",list(one.feet())},{"perdidas",lost},
                        {"exposta",one.exposedPart() >= 0 ? one.species().parts[std::size_t(one.exposedPart())].id : ""},{"hospedada",one.hosted()}};
            }
            throw std::runtime_error("criatura inexistente");
        }
        if (verb == "propriedade") return player->blueprintMachine()->property(with[0].get<std::string>(),with[1].get<std::string>());
        return ItemsBench::play(verb,with);
    }

    DustEffects dust;
    std::filesystem::path path, package;
    double times = 1, until = Session::never;
    std::vector<std::pair<Ticket,bool>> asked;
};
} // namespace

int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    SceneBench bench(plan);
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
