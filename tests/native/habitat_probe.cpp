// Banco de prova do habitat: carrega um manifesto, roda um roteiro JSON numa sala sintética e devolve o que
// cada criatura fez. Compilado e conferido por test_habitat.py.
#include "../../src/world/vg10.hpp"
#include "../../src/case/occurrence_spec.hpp"
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <optional>
#include <stdexcept>

// Ligado com --wrap=_Znwm, como o perfil do jogo.
static size_t allocations = 0;
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) {
    ++allocations;
    return __real__Znwm(size);
}

namespace {
using namespace venn;
using Json = nlohmann::json;

glm::vec3 vector(const Json& j) { return {j[0].get<float>(),j[1].get<float>(),j[2].get<float>()}; }

// Uma sala fechada de 10 x 6 m. As quatro primeiras caixas ocupam os lugares dos móveis fixos de Room.
Room hall() {
    Room room;
    vg10::layout(room);
    const auto box = [&](float x0, float z0, float x1, float z1, float top) {
        room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},0,top});
    };
    box(3,-2.6f,4,-2,.8f);
    box(-4.6f,-2.6f,-4.2f,-2.2f,.5f);
    box(-1,-1,1,1,.01f);
    box(4.4f,2.4f,4.8f,2.8f,.9f);
    box(-5.2f,-3.2f,-5,3.2f,3);
    box(5,-3.2f,5.2f,3.2f,3);
    box(-5.2f,-3.2f,5.2f,-3,3);
    box(-5.2f,3,5.2f,3.2f,3);
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-5,-3},{5,3},0,"sala"});
    return room;
}

struct Even : Ambient {
    float lamp = 0;
    float light(glm::vec3) const override { return lamp; }
    float sun(glm::vec3) const override { return 0; }
};

Json report(const Habitat& habitat) {
    Json out = Json::object();
    for (size_t i = 0; i < habitat.size(); ++i) {
        const auto& c = habitat.creature(i);
        const auto& s = c.species();
        const auto& d = c.decision();
        Json one{{"especie",s.id},{"pes",{c.feet().x,c.feet().y,c.feet().z}},{"viva",c.alive()},{"vida",c.wounds().life()},
                 {"decisao",d.act == Decision::Act::Conduct ? idOf(d.conduct) : label(d)},{"pose",idOf(c.pose())},
                 {"estagio",c.stage() < 0 ? "" : s.stages[c.stage()].id},{"mutacao",c.mutationProgress()},
                 {"perdidas",Json::array()},{"percebe",Json::array()},{"eventos",Json::array()}};
        for (size_t p = 0; p < s.parts.size(); ++p) if (c.wounds().lost(int(p))) one["perdidas"].push_back(s.parts[p].id);
        for (const auto& p : c.percepts()) one["percebe"].push_back({{"sentido",idOf(p.sense)},{"presenca",p.presence},{"forca",p.strength}});
        for (const auto& [who,e] : habitat.events()) if (who == int(i)) {
            static constexpr std::array kinds{"anuncio","contato","vestigio","estagio","mutacao","perda","ruido","alimento","morte"};
            one["eventos"].push_back({{"tipo",kinds[size_t(e.kind)]},{"presenca",e.presence},{"valor",e.amount}});
        }
        out[habitat.id(i)] = std::move(one);
    }
    return out;
}

Json transport(const OccurrenceSpec& spec) {
    const auto& authored = spec.creatures.at(0);
    Habitat origin(spec.creatures), target(spec.creatures);
    const OriginFrame base, shifted = base.candidate(GlobalPoint{{110,0,-87}},10);
    origin.creature(0).hit(0,.5f,Agent::Shot);
    origin.creature(0).hold(5.f);
    const Json cargo = origin.saveMember(0,base);
    target.translate({-110,0,87});
    const size_t i = target.appendMember(authored,"origem/cao-1",cargo,shifted);
    Json loaded;
    target.save(loaded,shifted);
    const auto refuse = [&](const Habitat::Member& member, std::string id, const Json& capsule) {
        std::string reason;
        try {
            target.appendMember(member,std::move(id),capsule,shifted);
        } catch (const std::runtime_error& e) {
            reason = e.what();
        }
        Json after;
        target.save(after,shifted);
        return Json{{"motivo",std::move(reason)},{"intacto",after==loaded}};
    };
    auto changed = std::make_shared<Species>(*authored.species);
    changed->content ^= 1;
    Json stale = cargo;
    stale["estado"]["forma"] = "extinta";
    const Json refusals = Json::array({refuse({nullptr,authored.who},"ausente",cargo),
                                      refuse({changed,authored.who},"revisao",stale),
                                      refuse(authored,"origem/cao-1",cargo)});
    Habitat reopened(spec.creatures);
    reopened.translate({-110,0,87});
    reopened.appendMember(authored,"origem/cao-1",target.saveMember(i,shifted),shifted);
    reopened.restore(Json::parse(loaded.dump()),shifted);
    Json restored;
    reopened.save(restored,shifted);
    return {{"carga",cargo},{"destino",loaded},{"recusas",refusals},{"reaberto",restored}};
}

Json run(const Json& script) {
    const auto spec = OccurrenceSpec::load(script.at("manifesto").get<std::string>());
    if (script.value("transporte",false)) return transport(spec);
    const Room room = hall();
    View view{{0,1.6f,0},{0,0,1}};
    view.daylight = {0,0,1};
    Acoustics acoustics(room);
    acoustics.update(view);
    Even even;
    const RoomLight real(room,view);
    const Json none = Json::array();

    std::optional<Habitat> scene;
    const auto make = [&] {
        auto& habitat = scene.emplace(spec.creatures);
        for (const auto& [id,list] : script.value("caixas",Json::object()).items()) {
            const auto owner = std::ranges::find_if(spec.creatures,[&](const auto& m) { return m.species->id == id; });
            std::vector<Habitat::PartBox> boxes;
            for (const auto& b : list) {
                const auto& parts = owner->species->parts;
                const auto part = std::ranges::find(parts,b.at("parte").get<std::string>(),&Species::Part::id);
                boxes.push_back({int(part-parts.begin()),vector(b.at("de")),vector(b.at("ate"))});
            }
            habitat.shape(id,boxes);
        }
    };
    make();
    Habitat& habitat = *scene; // emplace() refaz no mesmo lugar.
    if (script.contains("restaurar")) habitat.restore(script["restaurar"],view.origin);
    const std::string reload = script.value("recarregar","");
    Json frames = Json::array(), shots = Json::array();
    size_t silent = 0;
    for (const auto& step : script.at("passos")) {
        even.lamp = step.value("luz",.3f);
        view.flashlight = step.contains("lanterna");
        if (view.flashlight) view.forward = glm::normalize(vector(step["lanterna"])-view.eye);
        const Json people = step.value("pessoas",none), sounds = step.value("ruidos",none);
        std::vector<std::string> names;
        for (const auto& p : people) names.push_back(p.value("nome",""));
        std::vector<Inhabitant> crowd;
        for (size_t i = 0; i < people.size(); ++i) {
            const auto& p = people[i];
            crowd.push_back({.id = int(i),.name = names[i],.feet = vector(p.at("pes")),.height = 1.7f,.radius = .25f,
                .speed = p.value("velocidade",0.f),.effort = p.value("esforco",0.f),.voice = p.value("voz",0.f),
                .blood = p.value("sangue",0.f),
                .torch = p.value("lanterna",false),.alive = p.value("viva",true)});
        }
        std::vector<Noise> noises;
        for (const auto& n : sounds) noises.push_back({vector(n.at("ponto")),n.at("forca")});
        // Corpos caídos por fora da cena: quem os deita chama lay(), como o caso faz depois da queda.
        for (const auto& l : step.value("deitar",none)) {
            const auto name = l.at("criatura").get<std::string>();
            size_t i = 0;
            while (i < habitat.size() && habitat.id(i) != name) ++i;
            if (i == habitat.size()) throw std::runtime_error("sem a criatura " + name);
            habitat.creature(i).lay(vector(l.at("pes")));
        }
        for (const auto& t : step.value("tiros",none)) {
            const auto from = vector(t.at("de"));
            const auto hit = habitat.aim(from,glm::normalize(vector(t.at("para"))-from),t.value("alcance",20.f));
            Json shot{{"criatura",""},{"parte",""},{"distancia",hit.distance}};
            if (hit.creature >= 0) {
                auto& target = habitat.creature(size_t(hit.creature));
                shot["criatura"] = habitat.id(size_t(hit.creature));
                if (hit.part >= 0) shot["parte"] = target.species().parts[size_t(hit.part)].id;
                target.hit(hit.part,t.value("dano",0.f),Agent::Shot);
            }
            shots.push_back(std::move(shot));
        }
        if (step.contains("prender")) habitat.creature(0).hold(step["prender"]);
        const Ambient& ambient = step.contains("lanterna") ? static_cast<const Ambient&>(real) : even;
        for (int i = 0; i < step.value("vezes",1); ++i) {
            const size_t before = allocations;
            habitat.advance({room,view,&acoustics,ambient,crowd,
                             i == 0 ? std::span<const Noise>(noises) : std::span<const Noise>()},step.value("dt",1/30.f));
            if (step.value("medir",false) && i > 0) silent += allocations-before;
            frames.push_back(report(habitat));
            if (reload.empty()) continue;
            Json saved;
            habitat.save(saved,view.origin);
            // Como no jogo, quem cada criatura percebeu é salvo à parte.
            std::vector<std::vector<int>> refs(habitat.size());
            for (size_t k = 0; k < refs.size(); ++k) habitat.creature(k).perceivedSources(refs[k]);
            const auto bind = [&](Habitat& h) { for (size_t k = 0; k < refs.size(); ++k) h.creature(k).restorePerceivedSources(refs[k]); };
            Habitat next(spec.creatures);
            next.restore(Json::parse(saved.dump()),view.origin);
            bind(next);
            if (reload == "adotar") {
                habitat.adopt(std::move(next));
                continue;
            }
            make();
            habitat.restore(Json::parse(saved.dump()),view.origin);
            bind(habitat);
        }
    }
    Json state;
    habitat.save(state,view.origin);
    return {{"quadros",frames},{"tiros",shots},{"estado",state},{"alocacoes",silent}};
}
} // namespace

int main() try {
    std::cout << run(Json::parse(std::cin)).dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
