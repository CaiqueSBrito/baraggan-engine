#include "creature.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace venn {
namespace {
using Json = nlohmann::json;
constexpr float endless = std::numeric_limits<float>::max();

// Um valor da ficha e o caminho dele, para que todo erro diga onde está.
class Field {
public:
    Field(const Json& value, std::string path) : value(value), path(std::move(path)) {}

    [[noreturn]] void fail(const std::string& reason) const {
        throw std::runtime_error((path.empty() ? "/" : path)+": "+reason);
    }
    Field operator[](const char* key) const {
        if (!value.is_object()) fail("deve ser objeto");
        const auto found = value.find(key);
        if (found == value.end()) Field(value,path+"/"+key).fail("falta este campo");
        return {*found,path+"/"+key};
    }
    bool has(const char* key) const { return value.is_object() && value.contains(key); }
    bool null() const { return value.is_null(); }
    std::string text() const {
        if (!value.is_string()) fail("deve ser texto");
        return value.get<std::string>();
    }
    bool flag() const {
        if (!value.is_boolean()) fail("deve ser verdadeiro ou falso");
        return value.get<bool>();
    }
    float number(float low = 0, float high = endless) const {
        if (!value.is_number() || !std::isfinite(value.get<float>())) fail("deve ser número finito");
        const float v = value.get<float>();
        if (v < low || v > high) {
            const Json from = low, to = high;
            fail(high == endless ? "use um valor a partir de "+from.dump() : "use um valor de "+from.dump()+" a "+to.dump());
        }
        return v;
    }
    int integer(int low, int high) const {
        if (!value.is_number_integer()) fail("deve ser inteiro");
        const auto v = value.get<int64_t>();
        if (v < low || v > high) fail("use um inteiro de "+std::to_string(low)+" a "+std::to_string(high));
        return int(v);
    }
    glm::vec3 point() const {
        if (!value.is_array() || value.size() != 3) fail("deve ser [x, y, z]");
        glm::vec3 p;
        for (int i = 0; i < 3; ++i) p[i] = Field(value[i],path+"/"+std::to_string(i)).number(-endless);
        return p;
    }
    template<class F> void each(F&& read) const {
        if (!value.is_array()) fail("deve ser lista");
        for (size_t i = 0; i < value.size(); ++i) read(Field(value[i],path+"/"+std::to_string(i)));
    }
    template<class F> void items(F&& read) const {
        if (!value.is_object()) fail("deve ser objeto");
        for (const auto& [key,item] : value.items()) read(key,Field(item,path+"/"+key));
    }
    std::vector<std::string> texts() const {
        std::vector<std::string> all;
        each([&](const Field& f) { all.push_back(f.text()); });
        return all;
    }
    // Vazio é rascunho.
    template<class E> std::optional<E> choice() const {
        const auto id = text();
        if (id.empty()) return std::nullopt;
        const auto found = fromId<E>(id);
        if (!found) fail("valor fora do catálogo: \""+id+"\"");
        return found;
    }
    template<class T> int find(const std::vector<T>& list, const char* noun) const {
        const auto id = text();
        if (id.empty()) return -1;
        const auto found = std::ranges::find(list,id,&T::id);
        if (found == list.end()) fail(std::string("não existe ")+noun+" \""+id+"\"");
        return int(found-list.begin());
    }
    template<class T> std::vector<int> findAll(const std::vector<T>& list, const char* noun) const {
        std::vector<int> all;
        each([&](const Field& f) { if (const int i = f.find(list,noun); i >= 0) all.push_back(i); });
        return all;
    }

private:
    const Json& value;
    std::string path;
};

// Primeira passada: só os ids, para que as referências funcionem em qualquer ordem.
template<class T> void collect(const Field& list, std::vector<T>& into) {
    list.each([&](const Field& f) {
        T item{};
        item.id = f["id"].text();
        item.name = f["nome"].text();
        if (item.id.empty()) f["id"].fail("dê um identificador antes de simular");
        if (std::ranges::find(into,item.id,&T::id) != into.end()) f["id"].fail("identificador repetido: \""+item.id+"\"");
        into.push_back(std::move(item));
    });
}
template<class T, class F> void fill(const Field& list, std::vector<T>& into, F&& read) {
    size_t i = 0;
    list.each([&](const Field& f) { read(f,into[i++]); });
}
} // namespace

Species Species::parse(const Json& json) {
    const Field root(json,"");
    if (const int format = root["formato"].integer(0,1<<20); format != 1)
        root["formato"].fail("formato desconhecido: "+std::to_string(format));
    Species s;
    s.id = root["id"].text();
    s.name = root["nome"].text();
    s.published = root["publicada"].text();
    s.content = 14695981039346656037u; // FNV-1a.
    for (const auto& [key,value] : json.items()) if (key != "publicada" && key != "teste")
        for (const unsigned char c : key+value.dump()) s.content = (s.content^c)*1099511628211u;
    if (const auto bond = root["base"]["vinculo"]; !bond.null()) s.diesWithHost = bond["morre_junto"].flag();

    const auto body = root["corpo"], motion = root["movimento"], mind = root["mente"], world = root["mundo"];
    collect(body["partes"],s.parts);
    collect(body["estagios"],s.stages);
    collect(body["formas"],s.forms);
    collect(body["mutacoes"],s.mutations);
    collect(root["habilidades"],s.skills);

    const auto kind = body["tipo"].text();
    if (!kind.empty() && kind != "corpo" && kind != "manifestacao") body["tipo"].fail("valor fora do catálogo: \""+kind+"\"");
    s.bodiless = kind.empty() ? s.parts.empty() : kind == "manifestacao";
    if (s.bodiless && s.stages.empty()) body["estagios"].fail("crie ao menos um estágio antes de simular");
    if (!s.bodiless && s.parts.empty()) body["partes"].fail("marque ao menos uma parte antes de simular");

    const auto model = body["modelo"];
    s.model = {model["recurso"].text(),model["altura"].number(),model["raio"].number(),model["escala"].number(),
               model["eixo_z_para_cima"].flag()};
    s.life = body["vida"].number();

    motion["deslocamentos"].items([&](const std::string& id, const Field& f) {
        const auto gait = fromId<Gait>(id);
        if (!gait) f.fail("deslocamento desconhecido");
        s.speeds[size_t(*gait)] = f["velocidade"].number();
        if (*gait == Gait::Gap) s.clearance = f["folga"].number();
    });
    s.animations = motion["animacoes"].text();
    // Ficha gravada antes de um clipe novo não tem a chave: o clipe vale vazio.
    for (size_t i = 0; i < s.clips.size(); ++i) {
        const char* id = Catalog<Clip>::ids[i];
        s.clips[i] = motion["clipes"].has(id) ? motion["clipes"][id].text() : std::string{};
    }
    s.stride = motion["passada"].number();

    mind["sentidos"].each([&](const Field& f) {
        const auto sense = f["id"].choice<Sense>();
        if (!sense) return;
        if (std::ranges::find(s.senses,*sense,&Organ::sense) != s.senses.end()) f["id"].fail("sentido repetido");
        Organ organ{Organ::Source::Body,-1,*sense,f["alcance"].number(),f["limiar"].number(),
                    f["angulo"].number(0,360),f["atravessa"].flag()};
        const auto medium = f["meio"].text();
        if (medium == "ambiente") organ.source = Organ::Source::Environment;
        else if (!medium.empty() && medium != "corpo") {
            const auto part = std::ranges::find(s.parts,medium,&Part::id);
            organ.source = part != s.parts.end() ? Organ::Source::Part : Organ::Source::Stage;
            organ.index = part != s.parts.end() ? int(part-s.parts.begin()) : f["meio"].find(s.stages,"a parte ou o estágio");
        }
        s.senses.push_back(organ);
    });
    mind["memoria"]["guarda"].each([&](const Field& f) {
        if (const auto keep = f.choice<Keep>()) s.keeps[size_t(*keep)] = true;
    });
    s.memorySeconds = mind["memoria"]["segundos"].number();
    mind["rotina"].each([&](const Field& f) {
        const auto chore = f["acao"].choice<Chore>();
        const float seconds = f["segundos"].number();
        if (chore && seconds > 0) s.routine.push_back({*chore,seconds});
    });
    mind["comportamentos"].each([&](const Field& f) {
        const auto conduct = f["fazer"].text();
        if (conduct == "conversar" || conduct == "mentir" || conduct == "negociar")
            f["fazer"].fail("o motor ainda não tem conversa com criatura");
        const auto when = f["quando"].choice<When>();
        const auto what = f["fazer"].choice<Conduct>();
        const float pace = f["ritmo"].number();
        if (when && what) s.behaviours.push_back({*when,*what,pace});
    });

    fill(body["partes"],s.parts,[&](const Field& f, Part& part) {
        part.meshes = f["malhas"].texts();
        part.bones = f["ossos"].texts();
        part.resistance = f["resistencia"].number();
        if (f.has("dano_na_vida")) part.vital = f["dano_na_vida"].number();
        part.lethal = f["letal"].flag();
        part.detaches = f["arranca"].flag();
        f["dependem"].each([&](const Field& d) {
            const auto need = d["tipo"].choice<Need>();
            const auto effect = d["efeito"].text();
            const float factor = d["fator"].number(0,1);
            if (!effect.empty() && effect != "enfraquece" && effect != "para")
                d["efeito"].fail("valor fora do catálogo: \""+effect+"\"");
            const auto target = d["alvo"];
            if (!need || effect.empty() || target.text().empty()) return;
            int index = -1;
            if (*need == Need::Skill) index = target.find(s.skills,"a habilidade");
            else if (*need == Need::Sense) {
                index = int(*target.choice<Sense>());
                if (std::ranges::find(s.senses,Sense(index),&Organ::sense) == s.senses.end())
                    target.fail("a espécie não tem o sentido \""+target.text()+"\"");
            } else {
                index = int(*target.choice<Gait>());
                if (!s.speeds[index]) target.fail("a espécie não tem o deslocamento \""+target.text()+"\"");
            }
            part.dependents.push_back({*need,index,effect == "para" ? 0.f : factor});
        });
    });
    fill(body["estagios"],s.stages,[&](const Field& f, Stage& stage) {
        stage.resistance = f["resistencia"].number();
        // Sem condição escolhida, nada segura o começo nem provoca o fim.
        const auto moment = [&](const Field& m, Condition blank) {
            return Moment{m["condicao"].choice<Condition>().value_or(blank),m["valor"].number()};
        };
        stage.begins = moment(f["surge"],Condition::Always);
        stage.ends = moment(f["termina"],Condition::Never);
        f["afeta"].each([&](const Field& a) {
            if (const auto agent = a.choice<Agent>()) stage.harms.push_back(*agent);
        });
        stage.skills = f["habilidades"].findAll(s.skills,"a habilidade");
    });
    fill(body["formas"],s.forms,[&](const Field& f, Form& form) { form.parts = f["partes"].findAll(s.parts,"a parte"); });
    fill(body["mutacoes"],s.mutations,[&](const Field& f, Mutation& m) {
        m.cause = f["causa"].choice<Cause>();
        m.parts = f["partes"].findAll(s.parts,"a parte");
        const float seconds = f["segundos"].number(), quantity = f["quantidade"].number();
        const int losses = f["perdas"].integer(0,1<<20);
        m.amount = m.cause == Cause::Loss ? float(losses) : m.cause == Cause::Feeding ? quantity : seconds;
        m.state = f["estado"].choice<Vitality>();
        m.food = f["consome"].text();
        m.agent = f["agente"].choice<Agent>();
        m.transition = f["transicao"].number();
        const auto limbs = [&](const Field& list, std::vector<Limb>& into) {
            list.each([&](const Field& item) {
                const auto id = item.text();
                if (id.empty()) return;
                if (const auto stage = std::ranges::find(s.stages,id,&Stage::id); stage != s.stages.end())
                    into.push_back({true,int(stage-s.stages.begin())});
                else into.push_back({false,item.find(s.parts,"a parte ou o estágio")});
            });
        };
        limbs(f["retira"],m.removes);
        limbs(f["acrescenta"],m.adds);
        m.form = f["forma"].find(s.forms,"a forma");
        m.frees = f["libera"].findAll(s.skills,"a habilidade");
    });
    fill(root["habilidades"],s.skills,[&](const Field& f, Skill& skill) {
        skill.kind = f["tipo"].choice<SkillKind>();
        skill.exclusive = f["exclusiva"].flag();
        skill.free = f["liberada"].flag();
        skill.parts = f["partes"].findAll(s.parts,"a parte");
        skill.stages = f["estagios"].findAll(s.stages,"o estágio");
        skill.sense = f["sentido"].choice<Sense>();
        if (skill.sense && std::ranges::find(s.senses,*skill.sense,&Organ::sense) == s.senses.end())
            f["sentido"].fail("a espécie não tem o sentido \""+f["sentido"].text()+"\"");
        const auto limit = f["limitacao"]["opcao"].text();
        skill.deafened = limit == "ruido_forte";
        skill.dazzled = limit == "luz_forte";
        skill.noisy = f["custo"]["opcao"].text() == "faz_ruido";
        skill.leavesTrace = !f["evidencia"]["opcao"].text().empty() || !f["evidencia"]["nota"].text().empty();
        skill.destruction = f["pd"].integer(0,5);
        skill.range = f["alcance"].number();
        skill.windup = f["preparo"].number();
        skill.lunge = f["duracao"].number();
        skill.recoil = f["recuo"].number();
        skill.recharge = f["recarga"].number();
        skill.damage = f["dano"].number();
        skill.arc = f["arco"].number();
        skill.regrows = -1;
        if (const auto regrowth = f["regenera"]; !regrowth.null()) {
            skill.regrows = regrowth["parte"].find(s.parts,"a parte");
            skill.regrowSeconds = regrowth["segundos"].number();
            skill.regrowLife = regrowth["vida"].number();
        }
    });
    s.leavesTrail = !world["assinatura"].text().empty();
    world["contramedidas"].each([&](const Field& f) { s.counters.push_back(f["id"].text()); });
    return s;
}

Species Species::load(const std::string& path) {
    std::ifstream file(path);
    if (!file) throw std::runtime_error("espécie "+path+": não foi possível abrir o arquivo");
    try {
        return parse(Json::parse(file));
    } catch (const Json::parse_error& e) {
        throw std::runtime_error("espécie "+path+": JSON inválido no byte "+std::to_string(e.byte));
    } catch (const std::runtime_error& e) {
        throw std::runtime_error("espécie "+path+": "+e.what());
    }
}

Individual Individual::parse(const Json& json) {
    const Field root(json,"");
    Individual v;
    v.id = root["id"].text();
    if (v.id.empty()) root["id"].fail("a criatura precisa de identificador");
    v.position = root["posicao"].point();
    v.yaw = root["direcao"].number(-endless)*std::numbers::pi_v<float>/180;
    if (root.has("ferimentos"))
        root["ferimentos"].items([&](const std::string& id, const Field& f) { v.wounds.emplace_back(id,f.number(0,1)); });
    if (root.has("memoria")) root["memoria"].each([&](const Field& f) {
        const auto sense = f["sentido"].choice<Sense>();
        if (!sense) f["sentido"].fail("escolha o sentido");
        v.memory.push_back({*sense,f["posicao"].point()});
    });
    if (root.has("traumas")) v.traumas = root["traumas"].texts();
    if (root.has("adaptacoes")) root["adaptacoes"].each([&](const Field& f) {
        const auto agent = f["agente"].choice<Agent>();
        if (!agent) f["agente"].fail("escolha o agente");
        v.adaptation[size_t(*agent)] *= f["fator"].number();
    });
    if (root.has("territorio")) if (const auto land = root["territorio"]; !land.null())
        v.territory = {land["centro"].point(),land["raio"].number()};
    if (root.has("hospedeiro")) if (const auto host = root["hospedeiro"]; !host.null()) v.host = host.text();
    return v;
}
} // namespace venn
