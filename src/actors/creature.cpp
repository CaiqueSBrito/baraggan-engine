#include "creature.hpp"
#include "../render/renderer.hpp"
#include "../world/weather.hpp"
#include "../world/weather_exposure.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <type_traits>

namespace venn {
template<> struct Catalog<Strike::Phase> { static constexpr std::array ids{"nenhuma", "preparo", "bote", "recuo"}; };
template<> struct Catalog<Decision::Act> { static constexpr std::array ids{"conduta", "ataque", "mutacao", "exposta",
    "queda", "morta"}; };
template<> struct Catalog<Medium> { static constexpr std::array ids{"chao", "parede", "teto", "ar"}; };
template<> struct Catalog<Hold::Link> { static constexpr std::array ids{"rente", "canto", "vao", "voo"}; };
template<> struct Catalog<CreatureEvent::Kind> { static constexpr std::array ids{"anuncio", "contato", "vestigio",
    "estagio", "mutacao", "perda", "ruido", "alimento", "morte"}; };
template<> struct Catalog<Creature::OrderKind> { static constexpr std::array ids{"nenhuma", "fugir", "investigar",
    "voltar", "lançar"}; };

namespace {
using Json = nlohmann::json;
using glm::ivec3;
using glm::vec2;
using glm::vec3;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float fading = .19f;      // Quanto um estímulo perde por metro.
constexpr float listenEvery = .25f; // O campo de som é caro: sons contínuos são escutados a este passo.
constexpr float silence = 6;        // Segundos sem som para dizer que há silêncio.
constexpr float deafSeconds = 1.5f; // Por quanto tempo um ruído forte encobre os outros.
constexpr float trailEvery = 4;     // Metros entre vestígios do trajeto.
constexpr float reachable = .35f;   // Chegou perto o bastante de alguém.
constexpr float habitSide = 2;      // Lado do lugar que conta como um só hábito.
constexpr size_t memoryLimit = 32, habitLimit = 96, passageLimit = 192, trackLimit = 16;
constexpr int planClues = 3;
constexpr float leaning = 8;        // Radianos por segundo ao trocar de superfície.
constexpr vec3 upward{0,1,0};

using Conduct = Species::Conduct;

bool contains(const auto& list, const auto& value) { return std::ranges::find(list,value) != list.end(); }
// Sentidos que ouvem pelo ar; a vibração corre pela estrutura.
bool airborne(Sense s) { return s == Sense::Hearing || s == Sense::Breathing || s == Sense::Heartbeat; }
bool sound(Sense s) { return airborne(s) || s == Sense::Vibration; }
// Condutas em que ela quer alcançar quem percebeu, e não só se defender.
bool hunting(Conduct c) {
    return c == Conduct::Approach || c == Conduct::Retaliate || c == Conduct::Trap || c == Conduct::Hunt ||
           c == Conduct::Plan || c == Conduct::PreparePlan;
}
void drain(float& timer, float dt) { timer = std::max(0.f,timer-dt); }

[[noreturn]] void broken(const std::string& reason) { throw std::runtime_error("estado da criatura: "+reason); }

// Gravação e leitura percorrem os mesmos campos, na mesma ordem (Creature::fields).
ivec3 habitCell(vec3 at, const OriginFrame& frame) {
    return ivec3(glm::floor(frame.toGlobal(LocalPoint{at}).value/glm::dvec3(habitSide,3,habitSide)));
}

Json globalPosition(vec3 local, const OriginFrame& frame) {
    const auto p = frame.toGlobal(LocalPoint{local}).value;
    return {p.x,p.y,p.z};
}

class Writer {
public:
    explicit Writer(Json& out) : out(out) {}
    void position(const char* key, vec3 local, const OriginFrame& frame) { out[key] = globalPosition(local,frame); }
    template<class T> void field(const char* key, const T& value) { out[key] = encode(value); }
    template<class T, class F> void object(const char* key, const T& value, F&& each) {
        Json child = Json::object();
        Writer writer(child);
        each(writer,value);
        out[key] = std::move(child);
    }
    template<class T, class F> void list(const char* key, const std::vector<T>& values, F&& each) {
        Json all = Json::array();
        for (const auto& value : values) {
            Json child = Json::object();
            Writer writer(child);
            each(writer,value);
            all.push_back(std::move(child));
        }
        out[key] = std::move(all);
    }
    template<class T, class Item>
    void keyed(const char* key, const std::vector<T>& values, const std::vector<Item>& items, const char*) {
        Json all = Json::object();
        for (size_t i = 0; i < items.size(); ++i) all[items[i].id] = values[i];
        out[key] = std::move(all);
    }
    template<class Item> void index(const char* key, int value, const std::vector<Item>& items, const char*) {
        out[key] = value < 0 ? Json(nullptr) : Json(items[value].id);
    }

private:
    template<class T> static Json encode(const T& value) {
        if constexpr (std::is_enum_v<T>) return idOf(value);
        else if constexpr (std::is_same_v<T,vec3> || std::is_same_v<T,ivec3>) return {value.x,value.y,value.z};
        else if constexpr (std::is_same_v<T,glm::quat>) return {value.x,value.y,value.z,value.w};
        else return value;
    }
    Json& out;
};

class Reader {
public:
    explicit Reader(const Json& in) : in(in) {
        if (!in.is_object()) broken("esperava um objeto");
    }
    void position(const char* key, vec3& local, const OriginFrame& frame) {
        glm::dvec3 p;
        decode(key,at(key),p);
        try { local = frame.toLocal(GlobalPoint{p}).value; }
        catch (const std::out_of_range&) { broken(std::string(key)+" fora dos limites"); }
    }
    template<class T> void field(const char* key, T& value) { decode(key,at(key),value); }
    template<class T, class F> void object(const char* key, T& value, F&& each) {
        Reader reader(at(key));
        each(reader,value);
    }
    template<class T, class F> void list(const char* key, std::vector<T>& values, F&& each) {
        const Json& all = at(key);
        if (!all.is_array()) broken(std::string(key)+" deve ser lista");
        values.clear();
        for (const Json& item : all) {
            Reader reader(item);
            each(reader,values.emplace_back());
        }
    }
    template<class T, class Item>
    void keyed(const char* key, std::vector<T>& values, const std::vector<Item>& items, const char* noun) {
        const Json& all = at(key);
        if (!all.is_object()) broken(std::string(key)+" deve ser objeto");
        for (const auto& [id,value] : all.items()) decode(key,value,values[find(id,items,noun)]);
        for (const auto& item : items)
            if (!all.contains(item.id)) broken(std::string(key)+" não traz "+noun+" \""+item.id+"\"");
    }
    template<class Item> void index(const char* key, int& value, const std::vector<Item>& items, const char* noun) {
        const Json& id = at(key);
        if (!id.is_null() && !id.is_string()) broken(std::string(key)+" deve ser texto ou nulo");
        value = id.is_null() ? -1 : int(find(id.get<std::string>(),items,noun));
    }

private:
    const Json& at(const char* key) const {
        const auto found = in.find(key);
        if (found == in.end()) broken(std::string("falta ")+key);
        return *found;
    }
    template<class Item> static size_t find(const std::string& id, const std::vector<Item>& items, const char* noun) {
        const auto found = std::ranges::find(items,id,&Item::id);
        if (found == items.end()) broken(std::string("a espécie não tem ")+noun+" \""+id+"\"");
        return size_t(found-items.begin());
    }
    template<class T> static void decode(const char* key, const Json& from, T& value) {
        if constexpr (std::is_enum_v<T>) {
            const auto found = from.is_string() ? fromId<T>(from.get<std::string>()) : std::nullopt;
            if (!found) broken(std::string(key)+" tem valor desconhecido: "+from.dump());
            value = *found;
        } else if constexpr (std::is_same_v<T,vec3> || std::is_same_v<T,ivec3> || std::is_same_v<T,glm::dvec3>) {
            if (!from.is_array() || from.size() != 3) broken(std::string(key)+" deve ter três números");
            for (int i = 0; i < 3; ++i) decode(key,from[i],value[i]);
        } else if constexpr (std::is_same_v<T,glm::quat>) {
            if (!from.is_array() || from.size() != 4) broken(std::string(key)+" deve ter quatro números");
            decode(key,from[0],value.x);
            decode(key,from[1],value.y);
            decode(key,from[2],value.z);
            decode(key,from[3],value.w);
        } else if constexpr (std::is_arithmetic_v<T>) {
            if (std::is_same_v<T,bool> ? !from.is_boolean() : !from.is_number())
                broken(std::string(key)+" tem valor inválido: "+from.dump());
            value = from.get<T>();
        } else {
            if (!from.is_array() || from.size() != value.size()) broken(std::string(key)+" tem tamanho inesperado");
            for (size_t i = 0; i < value.size(); ++i) decode(key,from[i],value[i]);
        }
    }
    const Json& in;
};
} // namespace

bool visible(const Room& room, const View& view, vec3 from, vec3 to) {
    if (norm2(from-to) < 1e-10f) return true;
    if (room.slabsAlong(xz(from),xz(to),0,[&](int i) {
        const auto& slab = room.slabs[i];
        return segmentBox(from,to,point(slab.low,slab.bottom),point(slab.high,slab.top),1e-4f,.9999f);
    })) return false;
    const auto hides = [&](int i) {
        if (!active(room,i)) return false;
        const auto b = posed(room,view,i);
        return segmentBox({local(b,from),from.y},{local(b,to),to.y},{-b.half,b.bottom},{b.half,b.top},1e-4f,.9999f);
    };
    for (int i = 0; i < std::min(room.movingEnd(),int(room.bodies.size())); ++i) if (hides(i)) return false;
    if (room.bodiesAlong(xz(from),xz(to),0,hides)) return false;
    // Sem lajes no pacote, o piso de cada cômodo é o que separa os andares.
    if (!room.hasNavigation && from.y != to.y) for (const auto& zone : room.zones) {
        const float t = (zone.floor-from.y)/(to.y-from.y);
        if (t <= 1e-4f || t >= .9999f) continue;
        const vec2 p = xz(from+(to-from)*t);
        if (inside(p,zone.low,zone.high) && std::ranges::none_of(room.flights,[&](const auto& f) {
            return zone.floor == f.floor+3.f && onFlight(f,p);
        })) return false;
    }
    return true;
}

float Ear::gain(const Acoustics& acoustics, vec3 ear, vec3 source, float range) {
    if (!ready || range > reach) {
        acoustics.start(field,ear,range);
        acoustics.expand(field,std::numeric_limits<int>::max());
        reach = range;
        ready = true;
    }
    return acoustics.hear(field,ear,source).gain;
}

float sensed(const Room& room, const View& view, const Acoustics* acoustics, Ear& ear, const Species::Organ& organ,
             vec3 at, float yaw, vec3 source, float strength, const WeatherConditions* weather) {
    const vec3 way = source-at;
    const float distance = glm::length(way);
    float range = organ.range;
    strength /= 1+fading*distance;
    if (weather) {
        if (organ.sense == Sense::Sight) {
            const bool listenerExposed = weatherExposed(room,at);
            const bool sourceExposed = weatherExposed(room,source);
            if (listenerExposed || sourceExposed) {
                const float exposure = listenerExposed && sourceExposed ? 1.f : .55f;
                range = std::min(range,weather->visibility/exposure);
                strength *= 1-.66f*std::clamp(distance*exposure/weather->visibility,0.f,1.f);
            }
        } else if (airborne(organ.sense) && weather->precipitation > 0) {
            const bool listenerExposed = weatherExposed(room,at);
            const bool sourceExposed = weatherExposed(room,source);
            strength *= 1-.65f*weather->precipitation*(.7f*listenerExposed+.3f*sourceExposed);
        } else if (organ.sense == Sense::Smell) {
            const vec2 wind{weather->windX,weather->windZ};
            const vec2 direction{at.x-source.x,at.z-source.z};
            const float speed = glm::length(wind), separation = glm::length(direction);
            if (speed > .1f && separation > .1f && weatherExposed(room,at) && weatherExposed(room,source)) {
                const float amount = std::clamp(speed/8.f,0.f,1.f);
                const float alignment = glm::dot(wind/speed,direction/separation);
                const float along = std::max(0.f,alignment);
                range *= std::lerp(1.f,.65f+.85f*along,amount);
                strength *= std::lerp(1.f,.30f+2.20f*along*along,amount);
            }
        } else if (organ.sense == Sense::Temperature &&
                   (weatherExposed(room,at) || weatherExposed(room,source))) {
            strength *= std::clamp((36.f-weather->temperature)/22.f,.25f,1.35f);
        }
    }
    if (distance >= range || !(strength > organ.threshold)) return 0;
    if (organ.angle < 360) {
        const float flat = glm::length(xz(way));
        if (flat > .001f && way.x*std::sin(yaw)+way.z*std::cos(yaw) < std::cos(organ.angle*pi/360)*flat) return 0;
    }
    if (!organ.through) return visible(room,view,at,source) ? strength : 0;
    if (acoustics && airborne(organ.sense)) strength *= ear.gain(*acoustics,at,source,range);
    return strength > organ.threshold ? strength : 0;
}

int Percept::source() const { return sound(sense) ? -1 : token; }

Wounds::Wounds(const Species& s) : species(&s), parts(s.parts.size()), life_(s.life) {}

Wounds::Result Wounds::hit(int part, float amount) {
    constexpr float rounding = 1e-5f; // Os chumbos de um tiro somam o dano dele com resto.
    Result result;
    life_ -= part < 0 ? amount : amount*species->parts[part].vital;
    if (part >= 0 && !parts[part].lost) {
        auto& p = parts[part];
        p.wound += amount;
        result.lost = p.lost = p.wound >= species->parts[part].resistance*(1-rounding);
        result.dead = p.lost && species->parts[part].lethal;
        p.dropped = p.lost && species->parts[part].detaches;
    }
    result.dead |= life_ <= species->life*rounding;
    return result;
}
void Wounds::mark(int part, float share) {
    parts[part].wound = share*species->parts[part].resistance;
    parts[part].lost = share >= 1;
}
void Wounds::heal(int part) {
    parts[part].wound = 0;
    parts[part].lost = parts[part].dropped = false;
}
void Wounds::revive() { life_ = species->life; }
bool Wounds::hurt() const {
    return life_ < species->life || std::ranges::any_of(parts,[](const Part& p) { return p.wound > 0 || p.lost; });
}
bool Wounds::attached(int part) const {
    return parts[part].there && !(parts[part].lost && species->parts[part].detaches);
}
float Wounds::share(int part) const {
    return parts[part].lost ? 1.f : std::clamp(parts[part].wound/species->parts[part].resistance,0.f,1.f);
}
MarkList Wounds::marks() const {
    MarkList out;
    constexpr float whole = .55f; // Com esta força a ferida já cobre a parte inteira.
    for (int i = 0; i < int(parts.size()); ++i) {
        const Mark mark{.kind = MarkKind::Wound,.species = species->parts[i].id,.amount = whole*share(i)};
        if (mark.amount <= 0 || !attached(i)) continue;
        if (out.size() < MaxMarks) { out.add(mark); continue; }
        // Além do limite, ficam as partes mais feridas.
        size_t least = 0;
        for (size_t k = 1; k < MaxMarks; ++k) if (out[k].amount < out[least].amount) least = k;
        if (out[least].amount < mark.amount) out[least] = mark;
    }
    return out;
}
float Wounds::gain(Species::Need need, int index) const {
    float gain = 1;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (usable(int(i))) continue;
        for (const auto& d : species->parts[i].dependents) if (d.need == need && d.index == index) gain *= d.gain;
    }
    return gain;
}
void Wounds::save(Json& out) const {
    out = {{"vida",life_},{"vida_cheia",species->life},{"partes",Json::object()}};
    for (size_t i = 0; i < parts.size(); ++i) {
        auto& part = out["partes"][species->parts[i].id] = {{"dano",parts[i].wound},{"perdida",parts[i].lost}};
        if (parts[i].dropped) part["caida"] = true;
    }
}
void Wounds::restore(const Json& in) {
    auto next = parts;
    float life = 0;
    Reader reader(in);
    reader.field("vida",life);
    const auto found = in.find("partes");
    if (found == in.end() || !found->is_object()) broken("falta partes");
    for (const auto& [id,value] : found->items()) {
        const auto part = std::ranges::find(species->parts,id,&Species::Part::id);
        if (part == species->parts.end()) broken("a espécie não tem a parte \""+id+"\"");
        Reader item(value);
        auto& p = next[part-species->parts.begin()];
        item.field("dano",p.wound);
        item.field("perdida",p.lost);
        p.dropped = false;
        if (value.contains("caida")) item.field("caida",p.dropped);
    }
    for (const auto& part : species->parts)
        if (!found->contains(part.id)) broken("não traz a parte \""+part.id+"\"");
    parts = std::move(next);
    life_ = life;
}

float Strike::duration(const Species::Skill& skill, Phase phase) {
    switch (phase) {
    case Phase::Windup: return std::max(leastWindup,skill.windup);
    case Phase::Lunge: return skill.lunge;
    case Phase::Recoil: return skill.recoil;
    default: return std::numeric_limits<float>::infinity();
    }
}
bool Strike::advance(const Species::Skill& skill, float dt) {
    time += dt;
    if (time < duration(skill,phase)) return false;
    enter(phase == Phase::Windup ? Phase::Lunge : phase == Phase::Lunge ? Phase::Recoil : Phase::Idle);
    return true;
}
vec3 Strike::path(vec3 origin, vec3 end, float arc, float t) {
    return glm::mix(origin,end,t)+vec3(0,arc*t*(1-t),0);
}
std::optional<float> Strike::touches(vec3 from, vec3 to, vec3 target, float radius) {
    const vec3 way = to-from;
    const float length = norm2(way);
    const float t = length > 1e-8f ? std::clamp(glm::dot(target-from,way)/length,0.f,1.f) : 1.f;
    if (norm2(from+way*t-target) > radius*radius) return std::nullopt;
    return t;
}

const char* label(Sense sense) {
    static constexpr std::array names{"visão", "audição", "olfato", "vibração", "temperatura", "campo elétrico",
        "respiração", "batimentos", "ar", "água", "memórias", "emoções", "pensamentos"};
    static_assert(names.size() == size_t(Sense::Count));
    return names[size_t(sense)];
}
const char* label(const Decision& d) {
    static constexpr std::array conducts{"Seguir a rotina", "Investigar o som", "Aproximar-se", "Afastar-se",
        "Fugir ferida", "Revidar", "Reconhecer ameaça", "Esconder-se", "Aprender hábitos", "Armar armadilha", "Caçar",
        "Planejar", "Investigar pistas", "Provocar um teste", "Preparar um plano"};
    static_assert(conducts.size() == size_t(Conduct::Count));
    static constexpr std::array acts{"", "Atacar", "Mudar", "Ficar exposta", "Cair", "Morta"};
    static_assert(acts.size() == size_t(Decision::Act::Count));
    return d.act == Decision::Act::Conduct ? conducts[size_t(d.conduct)] : acts[size_t(d.act)];
}
std::string reason(const Decision& d) {
    using Act = Decision::Act;
    using When = Species::When;
    std::string text;
    switch (d.act) {
    case Act::Attack: text = "alvo ao alcance"; break;
    case Act::Mutate: return "mutação em curso";
    case Act::Exposed: return "não consegue reagir";
    case Act::Fall: return "sem apoio";
    case Act::Dead: return "morreu";
    default:
        switch (d.when) {
        case When::Sound: text = "som"; break;
        case When::Sight: text = "alguém à vista"; break;
        case When::Presence: text = "presença"; break;
        case When::Wound: text = "ferimento"; break;
        case When::Threat: text = "ameaça"; break;
        case When::Light: text = "luz"; break;
        case When::Silence: text = "silêncio"; break;
        default: text = "nada mais urgente"; break;
        }
    }
    if (d.prompted) text += std::string(d.remembered ? "; lembra por " : "; percebe por ")+label(d.sense);
    return text;
}

Creature::Creature(const Species& species, const Individual& who)
    : species_(&species), id_(who.id), home_(who.territory ? who.territory->center : who.position),
      roam_(who.territory ? who.territory->radius : 4.f), wary_(!who.traumas.empty()), adaptation_(who.adaptation),
      feet_(who.position), yaw_(who.yaw), wounds_(species), rng_(2166136261u) {
    const auto fail = [&](const std::string& reason) { throw std::runtime_error("criatura \""+id_+"\": "+reason); };
    for (const auto& trauma : who.traumas)
        if (!contains(species.counters,trauma)) fail("a espécie não tem a contramedida \""+trauma+"\"");
    for (const unsigned char c : id_) rng_ = (rng_^c)*16777619u;
    rng_ |= 1;
    grown_.assign(species.parts.size(),1);
    stageGrown_.assign(species.stages.size(),1);
    stageLost_.assign(species.stages.size(),0);
    stageWound_.assign(species.stages.size(),0);
    // O que uma mutação acrescenta ainda não existe, a não ser que outra antes dela o tenha retirado.
    std::vector<uint8_t> seen(species.parts.size()), stageSeen(species.stages.size());
    for (const auto& m : species.mutations) {
        for (const int part : m.parts) seen[part] = 1;
        for (const auto [stage,index] : m.removes) (stage ? stageSeen : seen)[index] = 1;
        for (const auto [stage,index] : m.adds) {
            auto& known = (stage ? stageSeen : seen)[index];
            if (!known) (stage ? stageGrown_ : grown_)[index] = 0;
            known = 1;
        }
    }
    for (const auto& skill : species.skills) freed_.push_back(skill.free);
    cooldown_.assign(species.skills.size(),0);
    regrow_.assign(species.skills.size(),-1);
    progress_.assign(species.mutations.size(),0);
    refreshBody();
    events_.reserve(32);
    percepts_.reserve(32);
    memory_.reserve(memoryLimit);
    habits_.reserve(habitLimit);
    passages_.reserve(passageLimit);
    tracks_.reserve(trackLimit);
    for (const auto& [id,share] : who.wounds) {
        const auto part = std::ranges::find(species.parts,id,&Species::Part::id);
        const auto stage = std::ranges::find(species.stages,id,&Species::Stage::id);
        if (part != species.parts.end()) {
            const int i = int(part-species.parts.begin());
            wounds_.mark(i,share);
            if (wounds_.lost(i)) lose(i,-1);
            alive_ = alive_ && !(wounds_.lost(i) && part->lethal);
        } else if (stage != species.stages.end()) {
            const int i = int(stage-species.stages.begin());
            stageWound_[i] = share*stage->resistance;
            if (share >= 1) stageLost_[i] = 1, lose(-1,i);
        } else fail("a espécie não tem a parte \""+id+"\"");
    }
    events_.clear(); // Nasceu assim: não é notícia.
    for (const auto& m : who.memory) {
        const auto keep = sound(m.sense) ? Keep::Sound : Keep::Position;
        if (species.keeps[size_t(keep)] && memory_.size() < memoryLimit)
            memory_.push_back({keep,m.sense,-1,m.point,species.memorySeconds,false});
    }
}

float Creature::random() {
    rng_ ^= rng_<<13;
    rng_ ^= rng_>>17;
    rng_ ^= rng_<<5;
    return float(rng_>>8)*0x1p-24f;
}
Creature::Event& Creature::emit(Event::Kind kind) {
    auto& event = events_.emplace_back(Event{kind});
    event.point = feet_;
    return event;
}
void Creature::refreshBody() {
    for (size_t i = 0; i < grown_.size(); ++i)
        wounds_.present(int(i),grown_[i] && (form_ < 0 || contains(species_->forms[form_].parts,int(i))));
}

// Corpo.
void Creature::die() {
    alive_ = false;
    mutation_ = -1;
    attack_ = {};
    order_ = {};
    exposedPart_ = -1;
    exposedPartTime_ = 0;
    hosted_ = false;
    percepts_.clear();
    std::ranges::fill(regrow_,-1.f);
    emit(Event::Kind::Death);
    decision_ = {Decision::Act::Dead};
    pose_ = Species::Clip::Death;
}
void Creature::hurt() {
    hurt_ = painSeconds;
    auto& strike = attack_.strike;
    if (strike.phase == Strike::Phase::Windup || strike.phase == Strike::Phase::Lunge) strike.enter(Strike::Phase::Recoil);
}
void Creature::lose(int part, int stage) {
    auto& event = emit(Event::Kind::Lost);
    event.part = part;
    event.stage = stage;
    progress(Species::Cause::Loss,1,[&](const auto& m) { return m.parts.empty() || contains(m.parts,part); });
}
void Creature::enterStage(int stage) {
    auto& event = emit(Event::Kind::Stage);
    event.stage = stage >= 0 ? stage : stage_;
    event.amount = stage >= 0;
    if (stage < 0) lastStage_ = stage_;
    stage_ = stage;
    stageTime_ = stageHurt_ = 0;
}
void Creature::strikeStage(float amount) {
    const int stage = stage_;
    stageWound_[stage] += amount;
    stageHurt_ += amount;
    bool dead = wounds_.hit(-1,amount).dead;
    if (stageWound_[stage] >= species_->stages[stage].resistance) {
        stageLost_[stage] = 1;
        lose(-1,stage);
        enterStage(-1);
        bool left = false;
        for (size_t i = 0; i < stageLost_.size(); ++i) left |= stageGrown_[i] && !stageLost_[i];
        dead |= !left;
    }
    if (dead) die();
    else hurt();
}
void Creature::hit(int part, float amount, Agent agent) {
    float factor = adaptation_[size_t(agent)];
    if (part >= 0 && part == exposedPart()) factor = 2.f*std::max(1.f,factor);
    amount *= factor;
    if (!alive_ || !(amount > 0)) return;
    if (species_->bodiless) {
        if (stage_ >= 0 && contains(species_->stages[stage_].harms,agent)) strikeStage(amount);
        return;
    }
    const auto result = wounds_.hit(part,amount);
    if (result.lost) lose(part,-1);
    if (result.dead) die();
    else hurt();
}
void Creature::expose(Agent agent, float seconds) {
    seconds *= adaptation_[size_t(agent)];
    if (!alive_ || !(seconds > 0)) return;
    progress(Species::Cause::Exposure,seconds,[&](const auto& m) { return m.agent == agent; });
    if (species_->bodiless && stage_ >= 0 && contains(species_->stages[stage_].harms,agent)) strikeStage(seconds);
}
void Creature::feed(std::string_view food, float amount) {
    if (alive_ && amount > 0) progress(Species::Cause::Feeding,amount,[&](const auto& m) { return m.food == food; });
}
void Creature::hold(float seconds) {
    if (seconds <= 0) {
        exposed_ = 0;
        return;
    }
    if (!alive_) return;
    attack_ = {};
    exposed_ = std::max(exposed_,seconds);
}
void Creature::exposePart(int part, float seconds) {
    if (!alive_ || part < 0 || part >= int(species_->parts.size())) return;
    if (seconds <= 0) {
        exposedPart_ = -1;
        exposedPartTime_ = 0;
        return;
    }
    exposedPart_ = part;
    exposedPartTime_ = seconds;
}
void Creature::order(OrderKind kind, vec3 point, float seconds) {
    if (!alive_ || kind == OrderKind::None) {
        order_ = {};
        return;
    }
    attack_ = {};
    if (kind == OrderKind::Launch) {
        vec2 away = xz(feet_-point);
        const float dist = glm::length(away);
        away = dist < 1e-4f ? vec2(-std::sin(yaw_),-std::cos(yaw_)) : away/dist;
        order_ = {OrderKind::Launch,point,feet_,feet_+vec3(away.x,0,away.y)*1.8f,.42f,.42f};
        return;
    }
    const float duration = seconds > 0 ? seconds : 12.f;
    order_ = {kind,point,feet_,point,duration,duration};
    route_.clear();
    trek_.clear();
}
void Creature::setHosted(bool hosted, vec3 at) {
    hosted_ = hosted;
    feet_ = at;
    slip_ = {};
    up_ = upward;
    upright_ = true;
    fallSpeed_ = 0;
    if (hosted) {
        attack_ = {};
        order_ = {};
        speed_ = 0;
        pose_ = Species::Clip::Withdraw;
    }
}
void Creature::setHidden(bool hidden) {
    hidden_ = hidden;
    if (hidden) {
        attack_ = {};
        speed_ = 0;
    }
}
const char* Creature::activity() const {
    if (!alive_) return "morta";
    if (hosted_) return "hospedada";
    if (exposed_ > 0) return "presa";
    if (order_.kind != OrderKind::None) return idOf(order_.kind);
    if (decision_.act == Decision::Act::Mutate) return "mutacao";
    if (decision_.act == Decision::Act::Attack) return "ataque";
    if (decision_.act == Decision::Act::Fall) return "queda";
    return idOf(decision_.conduct);
}
void Creature::hostDied() {
    if (alive_ && species_->diesWithHost) die();
}

// Uma mutação só conta e só acontece se ainda tiver o que mudar; por isso duas opostas podem se alternar.
bool Creature::changes(const Species::Mutation& m) const {
    if (m.cause == Species::Cause::Time && m.state == Species::Vitality::Dead) return !alive_;
    const auto whole = [&](const Species::Limb& limb) {
        return limb.stage ? stageGrown_[limb.index] && !stageLost_[limb.index]
                          : grown_[limb.index] && !wounds_.lost(limb.index);
    };
    return (m.form >= 0 && m.form != form_) ||
        std::ranges::any_of(m.removes,[&](const auto& l) { return (l.stage ? stageGrown_ : grown_)[l.index] != 0; }) ||
        !std::ranges::all_of(m.adds,whole) ||
        std::ranges::any_of(m.frees,[&](int skill) { return !freed_[skill]; });
}
void Creature::progress(Species::Cause cause, float amount, auto&& matches) {
    for (size_t i = 0; i < progress_.size(); ++i) {
        const auto& m = species_->mutations[i];
        if (m.cause == cause && int(i) != mutation_ && matches(m) && changes(m)) progress_[i] += amount;
    }
}
bool Creature::mutationStep(float dt) {
    using Vitality = Species::Vitality;
    if (mutation_ >= 0) mutationTime_ += dt;
    else {
        progress(Species::Cause::Time,dt,[&](const auto& m) {
            return m.state && (*m.state == Vitality::Dead ? !alive_ : alive_ && (*m.state == Vitality::Alive || wounds_.hurt()));
        });
        for (size_t i = 0; i < progress_.size() && mutation_ < 0; ++i) {
            const auto& m = species_->mutations[i];
            const bool posthumous = m.cause == Species::Cause::Time && m.state == Vitality::Dead;
            if (posthumous == alive_ || !(m.amount > 0) || progress_[i] < m.amount || !changes(m)) continue;
            mutation_ = int(i);
            mutationTime_ = progress_[i] = 0;
            attack_ = {};
            emit(Event::Kind::Mutation).mutation = mutation_;
        }
    }
    if (mutation_ < 0) return false;
    const auto& m = species_->mutations[mutation_];
    if (mutationTime_ < m.transition) return true;
    auto& event = emit(Event::Kind::Mutation);
    event.mutation = mutation_;
    event.amount = 1;
    for (const auto [stage,index] : m.removes) {
        (stage ? stageGrown_ : grown_)[index] = 0;
        if (stage && stage_ == index) enterStage(-1);
    }
    for (const auto [stage,index] : m.adds) {
        (stage ? stageGrown_ : grown_)[index] = 1;
        if (stage) stageLost_[index] = 0, stageWound_[index] = 0;
        else wounds_.heal(index);
    }
    if (m.form >= 0) form_ = m.form;
    for (const int skill : m.frees) freed_[skill] = 1;
    refreshBody();
    if (!alive_) alive_ = true, wounds_.revive();
    mutation_ = -1;
    return true;
}
float Creature::mutationProgress() const {
    if (mutation_ < 0) return 0;
    const float transition = species_->mutations[mutation_].transition;
    return transition > 0 ? std::min(1.f,mutationTime_/transition) : 1;
}
void Creature::regrowthStep(float dt) {
    for (size_t i = 0; i < regrow_.size(); ++i) {
        const auto& skill = species_->skills[i];
        if (skill.kind != Species::SkillKind::Regrowth || skill.regrows < 0) continue;
        const bool missing = grown_[skill.regrows] && wounds_.lost(skill.regrows);
        if (regrow_[i] < 0) {
            if (!missing || cooldown_[i] > 0 || power(int(i)) <= 0 || wounds_.life() <= skill.regrowLife) continue;
            wounds_.spend(skill.regrowLife);
            regrow_[i] = 0;
            if (skill.noisy) emit(Event::Kind::Noise).amount = loud;
            continue;
        }
        if (missing && (regrow_[i] += dt*power(int(i))) < skill.regrowSeconds) continue;
        regrow_[i] = -1;
        if (!missing) continue;
        wounds_.heal(skill.regrows);
        cooldown_[i] = skill.recharge;
        if (skill.leavesTrace) emit(Event::Kind::Trace).skill = int(i);
    }
}
float Creature::regrowth(int part) const {
    for (size_t i = 0; i < regrow_.size(); ++i)
        if (regrow_[i] >= 0 && species_->skills[i].regrows == part)
            return std::min(1.f,regrow_[i]/std::max(.001f,species_->skills[i].regrowSeconds));
    return -1;
}

bool Creature::met(const Species::Moment& moment, float seconds, float wound) const {
    using Condition = Species::Condition;
    const float v = moment.value;
    switch (moment.condition) {
    case Condition::Always: return true;
    case Condition::Time: return seconds >= v;
    case Condition::Dark: return light_ <= v;
    case Condition::Light: return light_ >= v;
    case Condition::Presence: return std::ranges::any_of(percepts_,[&](const Percept& p) {
        return p.source() >= 0 && !p.food && (v <= 0 || p.distance <= v);
    });
    case Condition::Wound: return wound > 0 && wound >= v;
    case Condition::Silence: return hears() && quiet_ >= v;
    case Condition::Noise: return std::ranges::any_of(percepts_,[&](const Percept& p) {
        return sound(p.sense) && p.strength >= v;
    });
    default: return false;
    }
}
void Creature::stageStep(float dt) {
    if (!species_->bodiless) return;
    stageTime_ += dt;
    if (stage_ >= 0 && met(species_->stages[stage_].ends,stageTime_,stageHurt_)) enterStage(-1);
    const int count = int(species_->stages.size());
    for (int k = 1; k <= count && stage_ < 0; ++k) {
        const int i = (lastStage_+k)%count;
        if (stageGrown_[i] && !stageLost_[i] && met(species_->stages[i].begins,stageTime_,species_->life-wounds_.life()))
            enterStage(i);
    }
}

namespace {
// O autor já escolheu em dependem o que perdê-la faz a need/index?
bool declares(const Species& species, int part, Species::Need need, int index) {
    return std::ranges::any_of(species.parts[size_t(part)].dependents,[&](const Species::Dependency& d) {
        return d.need == need && d.index == index;
    });
}
} // namespace

// Sentidos e memória.
float Creature::acuity(Sense sense) const {
    const auto organ = std::ranges::find(species_->senses,sense,&Species::Organ::sense);
    if (organ == species_->senses.end() || !alive_ || muted_[size_t(sense)]) return 0;
    using Source = Species::Organ::Source;
    if (organ->source == Source::Body && !manifested()) return 0;
    // Sem dependência declarada, perder o meio para o sentido por inteiro.
    if (organ->source == Source::Part && (!wounds_.there(organ->index) ||
        (!wounds_.usable(organ->index) &&
         !declares(*species_,organ->index,Species::Need::Sense,int(sense))))) return 0;
    if (organ->source == Source::Stage && stage_ != organ->index) return 0;
    return wounds_.gain(Species::Need::Sense,int(sense));
}
bool Creature::hears() const {
    return std::ranges::any_of(species_->senses,[&](const auto& o) { return sound(o.sense) && acuity(o.sense) > 0; });
}
float Creature::power(int index) const {
    const auto& skill = species_->skills[index];
    if (!alive_ || !freed_[index] || mutation_ >= 0) return 0;
    if (species_->bodiless) {
        if (stage_ < 0) return 0;
        // Sem estágio marcado em lugar nenhum, vale em todos.
        const bool limited = !skill.stages.empty() ||
            std::ranges::any_of(species_->stages,[&](const auto& s) { return contains(s.skills,index); });
        if (limited && !contains(skill.stages,stage_) && !contains(species_->stages[stage_].skills,index)) return 0;
    // Parte perdida sem dependência declarada já não sustenta a habilidade.
    } else if (!skill.parts.empty() && std::ranges::none_of(skill.parts,[&](int p) {
        return wounds_.usable(p) || declares(*species_,p,Species::Need::Skill,index);
    })) return 0;
    if ((skill.deafened && deafened_ > 0) || (skill.dazzled && light_ >= bright)) return 0;
    return wounds_.gain(Species::Need::Skill,index);
}
bool Creature::feared(int presence) const {
    return hurt_ > 0 || wary_ || std::ranges::any_of(memory_,[&](const Memory& m) {
        return m.keep == Keep::Threat && m.token == presence;
    });
}
void Creature::perceive(const World& world, float dt) {
    drain(listen_,dt);
    const bool listening = listen_ == 0;
    if (listening) listen_ = listenEvery;
    // Entre duas escutas, os sons contínuos valem como foram ouvidos.
    std::erase_if(percepts_,[&](const Percept& p) {
        return listening || p.presence < 0 || !airborne(p.sense) || acuity(p.sense) <= 0 ||
            std::ranges::find(world.presences,p.presence,&Presence::id) == world.presences.end();
    });
    ear_.reset();
    const vec3 at = organ();
    bool heard = std::ranges::any_of(percepts_,[](const Percept& p) { return sound(p.sense); });
    for (const auto& organ : species_->senses) {
        const float gain = acuity(organ.sense);
        if (gain <= 0) continue;
        const auto notice = [&](int presence, vec3 source, float strength, bool food, std::size_t helpPulse = 0, int token = -1) {
            strength = sensed(world.room,world.view,world.acoustics,ear_,organ,at,yaw_,source,strength*gain,world.weather);
            if (strength <= 0) return;
            percepts_.push_back({presence,organ.sense,strength,glm::distance(at,source),source,false,food,helpPulse});
            percepts_.back().token = sound(organ.sense) ? -1 : token;
            heard |= sound(organ.sense);
            if (sound(organ.sense) && strength >= loud) deafened_ = deafSeconds;
        };
        if (listening || !airborne(organ.sense)) for (const auto& presence : world.presences)
            for (const auto& emission : presence.emits) if (emission.sense == organ.sense)
                notice(presence.id,presence.point,emission.strength,!presence.food.empty(),0,presence.token);
        if (organ.sense == Sense::Hearing || organ.sense == Sense::Vibration)
            for (const auto& noise : world.noises)
                notice(-1,noise.point,noise.loudness,false,organ.sense == Sense::Hearing ? noise.helpPulse : 0);
    }
    quiet_ = heard ? 0 : quiet_+dt;

    std::erase_if(memory_,[&](Memory& m) { return m.keep != Keep::Place && (m.left -= dt) <= 0; });
    for (auto& p : percepts_) {
        const int source = p.source();
        p.threat = source >= 0 && !p.food && feared(source);
        if (p.food && source >= 0) { remember(Keep::Place,p); continue; }
        if (sound(p.sense)) remember(Keep::Sound,p);
        if (source >= 0) remember(Keep::Position,p);
        if (p.threat) remember(Keep::Threat,p);
    }
}
void Creature::remember(Keep keep, const Percept& p) {
    if (!species_->keeps[size_t(keep)]) return;
    const int source = p.source();
    auto known = std::ranges::find_if(memory_,[&](const Memory& m) {
        return m.keep == keep && m.token == source;
    });
    if (known == memory_.end()) {
        if (memory_.size() == memoryLimit) memory_.erase(std::ranges::min_element(memory_,{},&Memory::left));
        memory_.push_back({keep,p.sense,source < 0 ? -1 : p.presence,p.point,species_->memorySeconds,false,source});
        return;
    }
    if (norm2(known->point-p.point) > 1) known->examined = false;
    known->sense = p.sense;
    known->presence = source < 0 ? -1 : p.presence;
    known->point = p.point;
    known->left = species_->memorySeconds;
}
int Creature::habit(vec3 at, ivec3 cell) {
    if (!species_->keeps[size_t(Keep::Habit)]) return -1;
    auto known = std::ranges::find(habits_,cell,&Habit::cell);
    if (known == habits_.end()) {
        if (habits_.size() == habitLimit) return -1;
        known = habits_.insert(habits_.end(),{cell,0,at});
    }
    ++known->count;
    return int(known-habits_.begin());
}
void Creature::learn(const OriginFrame& frame) {
    const Percept* strongest = nullptr;
    for (const auto& p : percepts_) {
        if (p.source() < 0 || p.food) continue;
        if (!strongest || p.strength > strongest->strength) strongest = &p;
        auto track = std::ranges::find(tracks_,p.source(),&Track::token);
        if (track != tracks_.end()) track->presence = p.presence;
        const ivec3 cell = habitCell(p.point,frame);
        if (track != tracks_.end() && habits_[track->habit].cell == cell) continue;
        const int now = habit(p.point,cell);
        if (now < 0) continue;
        if (track == tracks_.end()) {
            if (tracks_.size() == trackLimit) tracks_.erase(tracks_.begin());
            tracks_.push_back({p.presence,now,p.source()});
            continue;
        }
        const int from = std::exchange(track->habit,now);
        const auto passage = std::ranges::find_if(passages_,[&](const Passage& s) { return s.from == from && s.to == now; });
        if (passage != passages_.end()) ++passage->count;
        else if (passages_.size() < passageLimit) passages_.push_back({from,now,1});
    }
    if (strongest) {
        prey_ = strongest->presence;
        preyToken_ = strongest->source();
    }
}
int Creature::frequented() const {
    const auto best = std::ranges::max_element(habits_,{},&Habit::count);
    return best == habits_.end() ? -1 : int(best-habits_.begin());
}
int Creature::expected() const {
    const auto track = preyToken_ < 0 ? tracks_.end() : std::ranges::find(tracks_,preyToken_,&Track::token);
    const int from = track == tracks_.end() ? -1 : track->habit;
    int best = -1, most = 0;
    for (const auto& p : passages_) if (p.from == from && p.count > most) best = p.to, most = p.count;
    if (best >= 0) return best;
    for (size_t i = 0; i < habits_.size(); ++i)
        if (int(i) != from && habits_[i].count > most) best = int(i), most = habits_[i].count;
    return best;
}
Creature::Cue Creature::cue(When when) const {
    const Percept* strongest = nullptr;
    for (const auto& p : percepts_) {
        const bool fits = when == When::Sound ? sound(p.sense)
            : when == When::Sight ? p.sense == Sense::Sight && p.source() >= 0
            : when == When::Threat || when == When::Wound ? p.threat
            : when == When::Presence ? p.source() >= 0 : true;
        if (fits && !p.food && (!strongest || p.strength > strongest->strength)) strongest = &p;
    }
    if (strongest) return {true,false,strongest->source() < 0 ? -1 : strongest->presence,
                           strongest->sense,strongest->point,strongest->source()};
    const Memory* latest = nullptr;
    for (const auto& m : memory_) {
        // Um save anterior pode ter confundido uma emissão ordinária com uma fonte conhecida.
        if ((sound(m.sense) && m.keep != Keep::Sound) || (m.keep == Keep::Threat && m.token < 0)) continue;
        const bool fits = when == When::Sound ? m.keep == Keep::Sound
            : when == When::Sight ? m.keep == Keep::Position && m.sense == Sense::Sight
            : when == When::Threat || when == When::Wound ? m.keep == Keep::Threat
            : when == When::Presence ? m.keep == Keep::Position
            : m.keep == Keep::Sound || m.keep == Keep::Position || m.keep == Keep::Threat;
        if (fits && (!latest || m.left > latest->left)) latest = &m;
    }
    if (latest) return {true,true,latest->token < 0 ? -1 : latest->presence,latest->sense,latest->point,latest->token};
    return {};
}
bool Creature::holds(When when) const {
    switch (when) {
    case When::Always: return true;
    case When::Wound: return hurt_ > 0;
    case When::Light: return light_ >= bright;
    case When::Silence: return hears() && quiet_ >= silence;
    default: return cue(when).found;
    }
}

// Deslocamento.
std::optional<Creature::Locomotion> Creature::locomotion() const {
    using Gait = Species::Gait;
    const auto speed = [&](Gait gait) {
        const auto& own = species_->speeds[size_t(gait)];
        return own ? *own*wounds_.gain(Species::Need::Gait,int(gait)) : 0.f;
    };
    const float floor = speed(Gait::Floor), gap = speed(Gait::Gap);
    Locomotion way{traveler(),floor > 0 ? floor : gap,{},false};
    if (gap > 0) {
        way.traveler.doorClearance = species_->clearance;
        way.traveler.climbs = true;
    }
    if (climber()) {
        way.climber = {way.traveler,{way.speed,speed(Gait::Wall),speed(Gait::Ceiling),speed(Gait::Flight)}};
        way.climbs = std::ranges::any_of(way.climber.speeds.begin()+1,way.climber.speeds.end(),[](float s) { return s > 0; });
    }
    if (way.speed <= 0 && !way.climbs) return std::nullopt;
    return way;
}
Creature::Walk Creature::walk(const World& world, vec3 goal, float pace, float dt) {
    aim_ = goal;
    const auto way = locomotion();
    if (!way) return Walk::Blocked;
    const float redirect = std::max(.05f,species_->model.radius);
    // Quanto do passo o chão deixa dar; no ar, na parede e sem corpo, o pedido inteiro.
    const auto grip = [&](float asked, vec3 next) {
        return up_ != upward || species_->bodiless ? asked
            : footing_.along(world.room,world.view.wetness,feet_,next,asked,way->speed,speed_,species_->model.radius,dt);
    };
    Navigator::Progress step;
    if (way->climbs) {
        const vec3 before = up_;
        // Espera o corpo dobrar a quina; sem isso ele giraria por dentro de uma parede fina.
        const float bent = upright_ ? 1 : std::clamp(.35f+glm::dot(axis(),up_),0.f,1.f);
        float ease = 1;
        if (trek_.next < trek_.points.size() && trek_.points[trek_.next].link != Hold::Link::Fly && way->speed*pace > 0) {
            const float asked = way->speed*pace;
            ease = grip(asked,trek_.points[trek_.next].p)/asked;
        }
        const auto moved = world.navigation.follow(trek_,feet_,up_,goal,dt,pace*bent*ease,way->climber,redirect);
        if (up_ != before) lean();
        if (up_ != upward) wish_ = moved.heading;
        else if (const vec2 ahead = xz(moved.heading); norm2(ahead) > .01f) turn(yaw_,std::atan2(ahead.x,ahead.y),dt);
        // No ar não há passo nem rastro.
        const bool flying = trek_.next < trek_.points.size() && trek_.points[trek_.next].link == Hold::Link::Fly;
        step = {moved.arrived,flying ? 0 : moved.traveled};
    } else {
        const float asked = way->speed*pace;
        const float given = route_.next < route_.points.size() ? grip(asked,route_.points[route_.next].p) : asked;
        step = world.navigation.follow(route_,feet_,yaw_,goal,dt,given,way->traveler,redirect);
    }
    stride_ += step.traveled;
    trail_ += step.traveled;
    if (species_->stride > 0 && stride_ >= species_->stride) {
        stride_ = std::fmod(stride_,species_->stride);
        auto& step = emit(Event::Kind::Noise);
        step.amount = std::clamp(.12f*height()*pace,0.f,1.f);
        step.up = up_;
    }
    if (trail_ >= trailEvery) {
        trail_ = std::fmod(trail_,trailEvery);
        if (species_->leavesTrail) emit(Event::Kind::Trace);
    }
    const bool lost = way->climbs ? trek_.points.empty() : route_.points.empty();
    return step.arrived ? Walk::Arrived : lost ? Walk::Blocked : Walk::Moving;
}
vec3 Creature::ground(const World& world, vec3 p) const {
    const float y = support(world.room,xz(p),p.y+.1f,world.terrain);
    return {p.x,std::isfinite(y) ? y : feet_.y,p.z};
}
void Creature::look(vec3 at, float dt) {
    if (up_ == upward) face(feet_,yaw_,at,dt);
    else wish_ = at-feet_;
}
void Creature::lean() {
    if (upright_) stance_ = glm::angleAxis(yaw_,upward);
    upright_ = false;
}
// Solta da superfície: fica de pé no ar com o centro no mesmo lugar, e o corpo gira aos poucos.
void Creature::release(const World& world) {
    if (up_ == upward) return;
    const float tall = height(), radius = species_->model.radius;
    const vec3 middle = center(), before = feet_;
    feet_ = middle-upward*(tall*.5f)+point(xz(up_)*std::max(0.f,radius-tall*.5f),0);
    const float floor = world.navigation.landing({feet_.x,middle.y,feet_.z});
    feet_.y = std::max(feet_.y,floor);
    // Num canto, de pé ela bate no teto ou na outra parede: vai para o lugar livre mais próximo.
    float shortest = std::numeric_limits<float>::max();
    vec3 spot = feet_;
    for (int k = 0; k < 85; ++k) {
        const int around = k%17, down = k/17;
        const float reach = around ? around > 8 ? radius : radius*.5f : 0;
        const vec3 p = feet_+vec3(std::sin(around*pi/4)*reach,-tall*.25f*down,std::cos(around*pi/4)*reach);
        if (const float d = norm2(p-feet_); d < shortest && p.y >= floor && world.navigation.clear(p,p,traveler())) shortest = d, spot = p;
    }
    feet_ = spot;
    slip_ += before-feet_;
    up_ = upward;
    trek_.clear();
}
void Creature::settle(float dt) {
    if (upright_) return;
    glm::quat target = glm::angleAxis(yaw_,upward);
    const bool level = up_ == upward;
    if (!level) {
        const auto along = [&](vec3 v) { return v-up_*glm::dot(v,up_); };
        vec3 ahead = along(wish_);
        if (norm2(ahead) < 1e-4f) ahead = along(stance_*vec3(0,0,1));
        if (norm2(ahead) < 1e-4f) ahead = along(stance_*upward); // Ia de frente para a parede: sobe.
        ahead = glm::normalize(ahead);
        target = glm::quat_cast(glm::mat3(glm::cross(up_,ahead),up_,ahead));
    }
    const float angle = 2*std::acos(std::min(1.f,std::abs(glm::dot(stance_,target))));
    const float part = angle > leaning*dt ? leaning*dt/angle : 1;
    stance_ = glm::normalize(glm::slerp(stance_,target,part));
    slip_ *= 1-part;
    if (level) upright_ = part == 1;
    // Na parede a frente pode ser vertical; o lado de fora dela completa o rumo.
    else if (const vec2 ahead = xz(stance_*vec3(0,.5f,1)); norm2(ahead) > 1e-4f) yaw_ = std::atan2(ahead.x,ahead.y);
}
// Queda de quem tem parede, teto ou voo.
bool Creature::sink(const World& world, float dt) {
    using Link = Hold::Link;
    auto& navigation = world.navigation;
    const auto way = alive_ ? locomotion() : std::nullopt;
    if (way && way->climbs) {
        const float flight = way->climber.speed(Medium::Air);
        bool held = false;
        if (trek_.next < trek_.points.size() && trek_.points[trek_.next].link != Link::Along) {
            // Entre duas superfícies vale o apoio aonde vai.
            const Hold& next = trek_.points[trek_.next];
            held = next.link == Link::Drop || (next.link == Link::Fly ? flight > 0
                : navigation.grip(next.p,next.up,way->climber).has_value());
        } else if (fallSpeed_ == 0) if (const auto hold = navigation.grip(feet_,up_,way->climber)) {
            held = true;
            if (hold->up != up_) lean();
            feet_ = hold->p;
            up_ = hold->up;
        }
        if (held || flight > 0) {
            if (!held) release(world);
            // Sem rota e presa num sólido, nem quem voa sai dali sozinha: cai até caber.
            if (up_ != upward || !trek_.points.empty() || navigation.clear(feet_,feet_,way->traveler)) {
                fallSpeed_ = 0;
                return false;
            }
        }
    } else if (way && up_ == upward && route_.next < route_.points.size() && route_.points[route_.next].climb) return false;
    release(world);
    const Traveler body = way ? way->traveler : traveler();
    const float floor = navigation.landing(feet_);
    const bool landed = floor >= feet_.y-.045f, wedged = !navigation.clear(feet_,feet_,body);
    // Sem poder descer pela lateral, quem só anda escorrega de cima do móvel.
    const bool perched = landed && way && (wedged || (!way->climbs &&
        floor > std::max(-.12f,support(world.room,xz(feet_),feet_.y+.025f,world.terrain))+.045f));
    trek_.clear();
    if (landed && !perched) { fallSpeed_ = 0; return false; }
    const auto side = wedged && !landed ? std::nullopt : navigation.aside(feet_,body);
    if (!landed) {
        const vec3 p{feet_.x,std::max(floor,feet_.y-(fallSpeed_+4.9f*dt)*dt),feet_.z};
        // Presa entre móveis, desce mesmo assim; quem a solta é o deslize, já no chão.
        if (!side || navigation.clear(feet_,p,body)) {
            fallSpeed_ += 9.8f*dt;
            feet_ = p;
            route_.clear();
            return true;
        }
    }
    fallSpeed_ = 0;
    if (!side) return false;
    const vec3 push = *side-feet_;
    const float length = glm::length(push);
    if (length > .001f) feet_ += push*(std::min(length,1.5f*dt)/length);
    route_.clear();
    return true;
}
void Creature::lay(vec3 feet) {
    if (alive_) return;
    feet_ = feet;
    slip_ = {};
    up_ = upward;
    fallSpeed_ = 0;
    laid_ = true;
}
bool Creature::fall(const World& world, float dt) {
    if (laid_) return false;
    if (climber()) return sink(world,dt);
    if (route_.next < route_.points.size() && route_.points[route_.next].climb) return false;
    const float floor = support(world.room,xz(feet_),feet_.y+.025f,world.terrain);
    if (!std::isfinite(floor) || floor >= feet_.y-.045f) { fallSpeed_ = 0; return false; }
    const auto way = locomotion();
    const Traveler body = way ? way->traveler : traveler();
    const vec3 p{feet_.x,std::max(floor,feet_.y-(fallSpeed_+4.9f*dt)*dt),feet_.z};
    fallSpeed_ += 9.8f*dt;
    if (world.navigation.clear(feet_,p,body)) feet_ = p;
    else {
        // Um bote pode acabar sobre um móvel: escorrega para o lado de onde veio. Fora dele, para o mais livre.
        fallSpeed_ = 0;
        const auto side = attack_.strike.phase == Strike::Phase::Idle ? world.navigation.aside(feet_,body) : std::nullopt;
        const vec2 back = xz(side.value_or(attack_.origin)-feet_);
        const float length = glm::length(back);
        const vec3 q = length > .001f ? feet_+point(back*(std::min(length,1.5f*dt)/length),0) : feet_;
        if (world.navigation.clear(feet_,q,body)) feet_ = q;
    }
    route_.clear();
    return true;
}

// Ataque.
bool Creature::beginAttack(const World& world) {
    const vec3 at = organ();
    for (size_t i = 0; i < species_->skills.size(); ++i) {
        const auto& skill = species_->skills[i];
        if (skill.kind != Species::SkillKind::Attack || cooldown_[i] > 0 || power(int(i)) <= 0) continue;
        const Percept* target = nullptr;
        float nearest = skill.range;
        for (const auto& p : percepts_) {
            if (p.food || (skill.sense && *skill.sense != p.sense)) continue;
            // A defesa prevista por um órgão pode mirar o ponto do corpo ouvido, sem identificar a vítima.
            if (p.source() < 0) {
                if (p.presence < 0 || hurt_ <= 0 || skill.sense != p.sense) continue;
            } else if (!(p.threat || hunting(decision_.conduct))) continue;
            const float distance = glm::distance(at,p.point);
            if (distance > nearest || !visible(world.room,world.view,at,p.point)) continue;
            nearest = distance;
            target = &p;
        }
        if (!target) continue;
        const int source = target->source();
        const int physical = source < 0 ? -1 : target->presence;
        attack_ = {{Strike::Phase::Windup},int(i),physical,target->point,feet_,feet_,source};
        decision_ = {Decision::Act::Attack,decision_.conduct,decision_.when,true,false,physical,target->sense,target->point,source};
        auto& event = emit(Event::Kind::Warning);
        event.skill = int(i);
        event.presence = physical;
        event.point = target->point;
        if (skill.noisy) emit(Event::Kind::Noise).amount = loud;
        return true;
    }
    return false;
}
bool Creature::attackStep(const World& world, float dt) {
    using Phase = Strike::Phase;
    auto& strike = attack_.strike;
    if (strike.phase == Phase::Idle) return exposed_ <= 0 && beginAttack(world);
    const auto& skill = species_->skills[attack_.skill];
    if (strike.phase == Phase::Windup) {
        // Mira onde percebe o alvo; se o perde, no último ponto percebido.
        if (attack_.token >= 0)
            for (const auto& p : percepts_) if (p.source() == attack_.token && (!skill.sense || *skill.sense == p.sense))
                attack_.point = p.point;
        decision_.point = attack_.point;
        look(attack_.point,dt);
        const vec3 at = organ();
        if (power(attack_.skill) <= 0 || glm::distance(at,attack_.point) > skill.range ||
            !visible(world.room,world.view,at,attack_.point)) strike.enter(Phase::Recoil);
        else if (strike.advance(skill,dt)) {
            release(world);
            attack_.origin = feet_;
            vec3 end = attack_.point-vec3(0,height()*.5f,0);
            const float floor = support(world.room,xz(end),feet_.y+.1f,world.terrain);
            if (std::isfinite(floor)) end.y = std::max(end.y,floor);
            attack_.end = end;
        }
    } else if (strike.phase == Phase::Lunge) {
        const bool over = strike.advance(skill,dt);
        const float t = over ? 1 : strike.time/Strike::duration(skill,Phase::Lunge);
        const vec3 next = Strike::path(attack_.origin,attack_.end,skill.arc,t), from = center();
        const auto way = locomotion();
        const auto contact = [&](int presence, vec3 at) {
            auto& event = emit(Event::Kind::Contact);
            event.skill = attack_.skill;
            event.presence = presence;
            event.destruction = skill.destruction;
            event.point = at;
            event.amount = skill.damage*power(attack_.skill);
            strike.enter(Phase::Recoil);
        };
        if (!world.navigation.clear(feet_,next,way ? way->traveler : traveler())) {
            contact(-1,from+glm::normalize(attack_.end-attack_.origin+vec3(0,1e-4f,0))*species_->model.radius);
            return true;
        }
        const Presence* victim = nullptr;
        float first = 2;
        const vec3 to = next+vec3(0,height()*.5f,0);
        for (const auto& p : world.presences) if (p.food.empty())
            if (const auto s = Strike::touches(from,to,p.point,p.radius+species_->model.radius); s && *s < first) {
                first = *s;
                victim = &p;
            }
        feet_ = next;
        if (victim) {
            const vec3 at = from+(to-from)*first;
            contact(victim->id,at+(victim->point-at)*.5f);
        }
    } else {
        fall(world,dt);
        if (!strike.advance(skill,dt)) return true;
        cooldown_[attack_.skill] = skill.recharge;
        if (skill.leavesTrace) emit(Event::Kind::Trace).skill = attack_.skill;
    }
    return true;
}

// Condutas. Cada uma devolve falso quando não tem o que fazer, e a próxima da lista é tentada.
void Creature::wander(const World& world, float pace, float dt) {
    drain(task_.timer,dt);
    if (task_.timer > 0) return;
    if (!task_.set) {
        const auto way = locomotion();
        for (int i = 0; way && i < 6 && !task_.set; ++i) {
            const float angle = random()*2*pi, reach = roam_*std::sqrt(random());
            vec3 p = home_+vec3(std::sin(angle),0,std::cos(angle))*reach;
            // Ao ar livre, a ronda acompanha a encosta; num cômodo, não muda de andar.
            const auto* grid = world.room.zone(home_+vec3(0,.1f,0)) ? nullptr : world.room.heightGrid.get();
            const auto slope = grid ? grid->sample(world.room.terrainXZ(xz(p))) : std::nullopt;
            const float y = support(world.room,xz(p),(slope ? slope->height : home_.y)+.1f,world.terrain);
            if (!(std::abs(y-home_.y) < (slope ? std::max(.5f,reach) : .5f))) continue;
            p.y = y;
            task_.set = world.navigation.walk(p,p,way->traveler);
            task_.goal = p;
        }
        if (!task_.set) { task_.timer = 1; return; }
    }
    const auto step = walk(world,task_.goal,pace,dt);
    if (step == Walk::Moving) return;
    task_.set = false;
    task_.timer = step == Walk::Arrived ? 1.5f : .85f;
}
void Creature::routine(const World& world, float pace, float dt) {
    if (species_->routine.empty()) return;
    choreTime_ += dt;
    if (choreTime_ >= species_->routine[chore_].seconds) {
        chore_ = (chore_+1)%int(species_->routine.size());
        choreTime_ = 0;
        task_ = {feet_};
    }
    switch (species_->routine[chore_].chore) {
    case Species::Chore::Patrol: wander(world,pace,dt); break;
    case Species::Chore::Return: walk(world,ground(world,home_),pace,dt); break;
    case Species::Chore::Feed: {
        const Percept* meal = nullptr;
        for (const auto& p : percepts_) if (p.source() >= 0 && p.food && (!meal || p.strength > meal->strength)) meal = &p;
        if (meal) {
            const bool there = glm::distance(xz(meal->point),xz(feet_)) <= species_->model.radius+reachable &&
                std::abs(meal->point.y-feet_.y) < 1.5f;
            if (there && task_.feedToken != meal->source()) {
                task_.step = meal->presence+1;
                task_.feedToken = meal->source();
                auto& event = emit(Event::Kind::Feed);
                event.presence = meal->presence;
                event.point = meal->point;
            }
            if (there) look(meal->point,dt);
            else walk(world,ground(world,meal->point),pace,dt);
            break;
        }
        const auto place = std::ranges::find_if(memory_,[](const Memory& m) { return m.keep == Keep::Place && m.presence >= 0; });
        if (place == memory_.end()) wander(world,pace,dt);
        else if (walk(world,ground(world,place->point),pace,dt) != Walk::Moving) memory_.erase(place);
        break;
    }
    default: break;
    }
}
bool Creature::chase(const World& world, const Cue& cue, float pace, float dt) {
    if (!cue.found) return false;
    const bool near = glm::distance(xz(cue.point),xz(feet_)) <= species_->model.radius+reachable &&
        std::abs(cue.point.y-feet_.y) < 1.5f;
    const auto step = near ? Walk::Arrived : walk(world,ground(world,cue.point),pace,dt);
    aim_ = cue.point;
    if (step != Walk::Moving) look(cue.point,dt);
    // Chegou aonde lembrava e não há ninguém: aquela pista acabou.
    if (step == Walk::Arrived && cue.remembered)
        std::erase_if(memory_,[&](const Memory& m) {
            if (m.keep != Keep::Position && m.keep != Keep::Threat) return false;
            if (cue.token >= 0) return m.token == cue.token;
            return m.token < 0 && m.sense == cue.sense && m.point == cue.point;
        });
    return true;
}
bool Creature::findShelter(const World& world, Shelter shelter, vec3 danger) {
    const auto way = locomotion();
    if (!way) return false;
    struct Option { float score; vec3 p; };
    std::array<Option,48> options;
    size_t count = 0;
    // O abrigo é um ponto do chão, mesmo para quem está na parede.
    const vec3 raised = feet_+vec3(0,height()*.65f,0)-feet_, base = climber() ? ground(world,feet_) : feet_;
    const float here = glm::distance(feet_,danger);
    const auto consider = [&](vec3 p) {
        const float y = support(world.room,xz(p),p.y+.1f,world.terrain);
        if (count == options.size() || !(std::abs(y-p.y) < .5f)) return;
        p.y = y;
        if (!world.navigation.walk(p,p,way->traveler)) return;
        const float away = glm::distance(p,danger);
        float score = std::min(away,8.f);
        if (shelter == Shelter::Dark) {
            const float level = std::max(world.ambient.light(p+raised),world.ambient.sun(p+raised));
            if (level >= bright || level >= light_) return;
            score = -8*level;
        } else if (shelter == Shelter::Hidden ? visible(world.room,world.view,danger,p+raised) : away <= here) return;
        score -= .35f*glm::distance(p,feet_);
        size_t slot = count++;
        for (; slot && options[slot-1].score < score; --slot) options[slot] = options[slot-1];
        options[slot] = {score,p};
    };
    consider(base);
    consider(home_);
    for (const auto& m : memory_) if (m.keep == Keep::Place) consider(m.point);
    for (const float reach : {1.5f,3.5f,6.f})
        for (int i = 0; i < 12; ++i) consider(base+vec3(std::sin(i*pi/6),0,std::cos(i*pi/6))*reach);
    // Planejar é caro: só os melhores, até achar um alcançável.
    int effort = Navigator::planEffort;
    for (size_t i = 0; i < std::min<size_t>(count,5); ++i) {
        if (way->climbs) {
            effort = world.navigation.plan(probeTrek_,feet_,up_,options[i].p,way->climber,effort);
            if (probeTrek_.points.empty() || probeTrek_.partial) continue;
            std::swap(trek_,probeTrek_);
            trek_.assigned = true;
            trek_.goal = task_.goal = options[i].p;
            trek_.retry = .25f;
            return true;
        }
        world.navigation.plan(probe_,feet_,options[i].p,way->traveler);
        if (probe_.points.empty()) continue;
        std::swap(route_,probe_);
        route_.assigned = true;
        route_.goal = task_.goal = options[i].p;
        route_.retry = .85f;
        return true;
    }
    return false;
}
bool Creature::escape(const World& world, Conduct conduct, Shelter shelter, vec3 danger, float pace, float dt) {
    enum { Going, Stuck, Safe };
    const vec3 raised = feet_+vec3(0,height()*.65f,0)-feet_, there = task_.goal+raised;
    // Ferida de novo onde se julgava a salvo, procura outro lugar.
    if (task_.step == Safe && hurt_ > painSeconds-.4f) task_.step = Stuck;
    const bool stale = !task_.set || task_.step == Stuck ||
        (shelter == Shelter::Hidden ? visible(world.room,world.view,danger,there)
         : shelter == Shelter::Dark ? std::max(world.ambient.light(there),world.ambient.sun(there)) >= bright
                                    : glm::distance(task_.goal,danger) < 3);
    if (float& rest = searchRest_[size_t(conduct)]; stale && rest == 0) {
        rest = 1;
        if (findShelter(world,shelter,danger)) task_.set = true, task_.step = Going;
        else if (shelter == Shelter::Hidden) task_.set = false;
    }
    if (!task_.set) return false;
    const auto step = walk(world,task_.goal,pace,dt);
    if (step == Walk::Blocked) task_.step = Stuck;
    if (step != Walk::Arrived) return true;
    look(danger,dt);
    if (task_.step == Going && shelter == Shelter::Hidden) remember(Keep::Place,{.point = feet_});
    task_.step = Safe;
    return true;
}
bool Creature::scheme(const World& world, float pace, float dt) {
    if (!scheme_.active) {
        const int next = expected();
        if (clues_ < planClues || next < 0) return false;
        scheme_ = {true,false,habits_[next].point,12};
        clues_ = 0;
    }
    const auto step = walk(world,ground(world,scheme_.point),pace,dt);
    if (step == Walk::Arrived && !scheme_.ready) {
        scheme_.ready = true;
        emit(Event::Kind::Trace); // O preparativo mostra o que ela espera.
    }
    if (scheme_.ready && std::ranges::any_of(percepts_,[&](const Percept& p) {
        return p.source() >= 0 && !p.food && glm::distance(p.point,scheme_.point) < 3;
    })) scheme_.active = false;
    else if (step != Walk::Moving && (scheme_.left -= dt) <= 0) {
        scheme_.active = false;
        exposed_ = 8;
    }
    return true;
}
bool Creature::perform(const World& world, const Species::Behaviour& b, Cue& cue, float dt) {
    switch (b.conduct) {
    case Conduct::Routine:
        cue = {};
        routine(world,b.pace,dt);
        return true;
    case Conduct::InvestigateSound:
        cue = this->cue(When::Sound);
        if (!cue.found) return false;
        aim_ = cue.point;
        if (const auto result = walk(world,ground(world,cue.point),b.pace,dt); result != Walk::Moving) {
            look(cue.point,dt);
            if (result == Walk::Arrived && cue.remembered)
                std::erase_if(memory_,[&](const Memory& m) { return m.keep == Keep::Sound && m.point == cue.point; });
        }
        return true;
    case Conduct::Approach: return chase(world,cue,b.pace,dt);
    case Conduct::Avoid:
        if (b.when == When::Light) {
            cue = {};
            return escape(world,b.conduct,Shelter::Dark,feet_,b.pace,dt);
        }
        return cue.found && escape(world,b.conduct,Shelter::Far,cue.point,b.pace,dt);
    case Conduct::FleeWound:
        // Sem saber de onde veio o golpe, afasta-se de onde estava.
        return escape(world,b.conduct,Shelter::Far,cue.found ? cue.point : task_.from,b.pace,dt);
    case Conduct::Retaliate: {
        bool armed = false;
        for (size_t i = 0; i < species_->skills.size(); ++i)
            armed |= species_->skills[i].kind == Species::SkillKind::Attack && power(int(i)) > 0;
        return armed && chase(world,cue,b.pace,dt);
    }
    case Conduct::RecognizeThreat:
        cue = this->cue(When::Threat);
        if (!cue.found) return false;
        aim_ = cue.point;
        look(cue.point,dt);
        return true;
    case Conduct::Hide:
        if (const auto threat = this->cue(When::Threat); threat.found) cue = threat;
        return cue.found && escape(world,b.conduct,Shelter::Hidden,cue.point,b.pace,dt);
    case Conduct::Trap: {
        const int place = frequented();
        if (place < 0) return false;
        if (walk(world,ground(world,habits_[place].point),b.pace,dt) != Walk::Moving && cue.found) look(cue.point,dt);
        return true;
    }
    case Conduct::Hunt:
        cue = this->cue(When::Presence);
        return chase(world,cue,b.pace,dt);
    case Conduct::Plan: {
        if (planRest_ > 0) return false;
        if (!task_.set) {
            const int next = expected();
            if (next < 0) return false;
            task_.goal = habits_[next].point;
            task_.set = true;
            task_.timer = 10;
        }
        if (walk(world,ground(world,task_.goal),b.pace,dt) == Walk::Moving) return true;
        drain(task_.timer,dt);
        if (task_.timer == 0) planRest_ = 8;
        return task_.timer > 0;
    }
    case Conduct::InvestigateClues: {
        Memory* clue = nullptr;
        for (auto& m : memory_)
            if (!m.examined && (m.keep == Keep::Sound || m.keep == Keep::Position) && (!clue || m.left > clue->left)) clue = &m;
        if (!clue) return false;
        cue = {true,true,clue->token < 0 ? -1 : clue->presence,clue->sense,clue->point,clue->token};
        const auto step = walk(world,ground(world,clue->point),b.pace,dt);
        if (step == Walk::Moving) return true;
        clue->examined = true;
        if (step == Walk::Arrived) ++clues_, habit(clue->point,habitCell(clue->point,world.view.origin));
        return true;
    }
    case Conduct::ProvokeTest: {
        if (testRest_ > 0) return false;
        if (task_.step == 0) {
            emit(Event::Kind::Noise).amount = .6f;
            task_.step = 1;
            task_.timer = 4;
        }
        drain(task_.timer,dt);
        const auto answer = this->cue(When::Presence);
        if (answer.found && !answer.remembered) {
            cue = answer;
            look(answer.point,dt);
            clues_ += 2;
            testRest_ = 20;
        } else if (task_.timer == 0) testRest_ = 20;
        return true;
    }
    case Conduct::PreparePlan: return scheme(world,b.pace,dt);
    default: return false;
    }
}
bool Creature::run(const World& world, const Species::Behaviour& b, float dt) {
    const Task before = task_;
    if (decision_.act != Decision::Act::Conduct || decision_.conduct != b.conduct) task_ = {feet_};
    Cue found = cue(b.when);
    if (!found.found) found = cue(When::Always);
    aim_ = feet_;
    if (!perform(world,b,found,dt)) {
        task_ = before;
        return false;
    }
    decision_ = {Decision::Act::Conduct,b.conduct,b.when,found.found,found.remembered,found.presence,found.sense,aim_,found.token};
    return true;
}
void Creature::decide(const World& world, float dt) {
    // Reconhecer e aprender mudam o que ela sabe antes de escolher o que fazer.
    bool reacts = false;
    for (const auto& b : species_->behaviours) {
        reacts |= b.when == When::Threat;
        if (!holds(b.when)) continue;
        if (b.conduct == Conduct::LearnHabits) learn(world.view.origin);
        if (b.conduct == Conduct::RecognizeThreat) for (auto& p : percepts_) if (p.source() >= 0 && !p.food) {
            p.threat = true;
            remember(Keep::Threat,p);
        }
    }
    for (const auto& b : species_->behaviours) {
        // Com uma reação própria para ameaça na ficha, reconhecer só abre caminho para ela.
        if (b.conduct == Conduct::LearnHabits || (b.conduct == Conduct::RecognizeThreat && reacts) || !holds(b.when)) continue;
        if (run(world,b,dt)) return;
    }
    run(world,{When::Always,Conduct::Routine,1},dt);
}

bool Creature::orderStep(const World& world, float dt) {
    if (order_.kind == OrderKind::None) return false;
    if (order_.kind == OrderKind::Launch) {
        release(world);
        order_.left -= dt;
        const float t = std::clamp(1.f-order_.left/std::max(1e-4f,order_.duration),0.f,1.f);
        const vec3 next = Strike::path(order_.origin,order_.end,.35f,t);
        const auto way = locomotion();
        const bool blocked = !world.navigation.clear(feet_,next,way ? way->traveler : traveler());
        if (!blocked) feet_ = next;
        if (blocked || order_.left <= 0) {
            order_ = {};
            fall(world,dt);
        }
        pose_ = Species::Clip::Recoil;
        return true;
    }
    if (fall(world,dt)) {
        decision_ = {Decision::Act::Fall};
        pose_ = Species::Clip::Recoil;
        return true;
    }
    order_.left -= dt;
    const float pace = order_.kind == OrderKind::Flee ? 1.25f : 1.0f;
    const auto step = walk(world,ground(world,order_.point),pace,dt);
    if (step == Walk::Arrived && order_.kind == OrderKind::Investigate) look(order_.point,dt);
    pose_ = order_.kind == OrderKind::Flee ? Species::Clip::Flee : Species::Clip::Walk;
    if (step == Walk::Arrived || step == Walk::Blocked || order_.left <= 0) order_ = {};
    return true;
}

void Creature::advance(const World& world, float dt) {
    if (!(dt > 0) || !std::isfinite(dt)) return;
    using Act = Decision::Act;
    using Clip = Species::Clip;
    if (alive_) {
        drain(exposedPartTime_,dt);
        if (exposedPartTime_ <= 0) exposedPart_ = -1;
    }
    if (hosted_ || hidden_) {
        if (alive_) {
            for (float* timer : {&hurt_,&deafened_,&exposed_,&testRest_,&planRest_}) drain(*timer,dt);
            for (float& timer : cooldown_) drain(timer,dt);
            for (float& timer : searchRest_) drain(timer,dt);
            if (!hosted_) mutationStep(dt);
        }
        speed_ = 0;
        return;
    }
    const vec3 before = feet(), middle = center();
    wish_ = {};
    if (alive_) {
        const float light = world.ambient.light(organ()), sun = world.ambient.sun(organ());
        light_ = std::max(light,sun);
        for (float* timer : {&hurt_,&deafened_,&exposed_,&testRest_,&planRest_}) drain(*timer,dt);
        for (float& timer : cooldown_) drain(timer,dt);
        for (float& timer : searchRest_) drain(timer,dt);
        if (light >= bright) expose(Agent::Light,dt);
        if (sun >= bright) expose(Agent::Sun,dt);
        if (light_ <= dark) expose(Agent::Dark,dt);
    }
    if (alive_) {
        perceive(world,dt);
        stageStep(dt);
    }
    if (mutationStep(dt)) {
        fall(world,dt);
        decision_ = {Act::Mutate};
        pose_ = Clip::Mutation;
    } else if (!alive_) {
        fall(world,dt);
        decision_ = {Act::Dead};
        pose_ = Clip::Death;
    } else {
        regrowthStep(dt);
        if (exposed_ > 0) {
            decision_ = {Act::Exposed};
            pose_ = Clip::Recoil;
        } else if (orderStep(world,dt)) {
            // Ordem externa conduz pose e movimento neste quadro.
        } else if (attackStep(world,dt)) {
            const auto phase = attack_.strike.phase;
            pose_ = phase == Strike::Phase::Windup ? Clip::Alert : phase == Strike::Phase::Lunge ? Clip::Attack : Clip::Recoil;
        } else if (fall(world,dt)) {
            decision_ = {Act::Fall};
            pose_ = Clip::Recoil;
        } else {
            decide(world,dt);
            // Fugir, ou encolher-se quando algo a faz parar, usa as condutas de fuga.
            const bool fleeing = decision_.act == Decision::Act::Conduct &&
                (decision_.conduct == Species::Conduct::Avoid || decision_.conduct == Species::Conduct::FleeWound ||
                 decision_.conduct == Species::Conduct::Hide);
            const bool moved = norm2(feet()-before) > 1e-8f;
            pose_ = hurt_ > painSeconds-.4f ? Clip::Pain
                : moved && fleeing ? Clip::Flee
                : !moved && fleeing && decision_.prompted ? Clip::Withdraw
                : moved ? Clip::Walk
                : decision_.prompted ? Clip::Alert : Clip::Idle;
        }
    }
    settle(dt);
    // Ao girar, os pés descrevem um arco; quem anda é o centro.
    speed_ = (upright_ ? glm::distance(feet(),before) : glm::distance(center(),middle))/dt;
}

template<class Self, class Archive> void Creature::fields(Self& self, Archive& a, const OriginFrame& frame) {
    const auto& s = *self.species_;
    a.position("pes",self.feet_,frame);
    a.field("direcao",self.yaw_);
    a.field("velocidade",self.speed_);
    a.field("queda",self.fallSpeed_);
    a.field("apoio",self.up_);
    a.field("ereta",self.upright_);
    a.field("giro",self.stance_);
    a.field("deslize",self.slip_);
    a.field("passada",self.stride_);
    a.field("trajeto",self.trail_);
    a.field("viva",self.alive_);
    a.keyed("partes_presentes",self.grown_,s.parts,"a parte");
    a.keyed("estagios_presentes",self.stageGrown_,s.stages,"o estágio");
    a.keyed("estagios_perdidos",self.stageLost_,s.stages,"o estágio");
    a.keyed("estagios_dano",self.stageWound_,s.stages,"o estágio");
    a.keyed("liberadas",self.freed_,s.skills,"a habilidade");
    a.keyed("recargas",self.cooldown_,s.skills,"a habilidade");
    a.keyed("regeneracao",self.regrow_,s.skills,"a habilidade");
    a.keyed("mutacoes",self.progress_,s.mutations,"a mutação");
    a.field("sentidos_retirados",self.muted_);
    a.index("estagio",self.stage_,s.stages,"o estágio");
    a.index("estagio_anterior",self.lastStage_,s.stages,"o estágio");
    a.index("forma",self.form_,s.forms,"a forma");
    a.index("mutacao",self.mutation_,s.mutations,"a mutação");
    a.field("estagio_tempo",self.stageTime_);
    a.field("estagio_ferida",self.stageHurt_);
    a.field("mutacao_tempo",self.mutationTime_);
    a.field("ferida",self.hurt_);
    a.field("ensurdecida",self.deafened_);
    a.field("silencio",self.quiet_);
    a.field("escuta",self.listen_);
    a.field("exposta",self.exposed_);
    a.field("descanso_teste",self.testRest_);
    a.field("descanso_plano",self.planRest_);
    a.field("descanso_busca",self.searchRest_);
    a.field("rotina",self.chore_);
    a.field("rotina_tempo",self.choreTime_);
    a.field("pistas",self.clues_);
    a.field("presa",self.prey_);
    a.field("sorte",self.rng_);
    a.object("rota",self.route_,[&](auto& o, auto& route) {
        o.list("pontos",route.points,[&](auto& i, auto& w) {
            i.position("ponto",w.p,frame);
            i.field("sobe",w.climb);
        });
        o.position("destino",route.goal,frame);
        o.field("proximo",route.next);
        o.field("espera",route.retry);
        o.field("definida",route.assigned);
    });
    a.object("escalada",self.trek_,[&](auto& o, auto& trek) {
        o.list("pontos",trek.points,[&](auto& i, auto& h) {
            i.position("ponto",h.p,frame);
            i.field("apoio",h.up);
            i.field("meio",h.medium);
            i.field("ligacao",h.link);
        });
        o.position("destino",trek.goal,frame);
        o.field("proximo",trek.next);
        o.field("espera",trek.retry);
        o.field("definida",trek.assigned);
        o.field("parcial",trek.partial);
    });
    a.object("ataque",self.attack_,[&](auto& o, auto& attack) {
        o.field("fase",attack.strike.phase);
        o.field("tempo",attack.strike.time);
        o.index("habilidade",attack.skill,s.skills,"a habilidade");
        o.field("alvo",attack.target);
        o.position("ponto",attack.point,frame);
        o.position("origem",attack.origin,frame);
        o.position("fim",attack.end,frame);
    });
    a.object("tarefa",self.task_,[&](auto& o, auto& task) {
        o.position("inicio",task.from,frame);
        o.position("destino",task.goal,frame);
        o.field("definida",task.set);
        o.field("passo",task.step);
        o.field("tempo",task.timer);
    });
    a.object("plano",self.scheme_,[&](auto& o, auto& plan) {
        o.field("ativo",plan.active);
        o.field("pronto",plan.ready);
        o.position("ponto",plan.point,frame);
        o.field("resta",plan.left);
    });
    a.list("percepcoes",self.percepts_,[&](auto& o, auto& p) {
        o.field("presenca",p.presence);
        o.field("sentido",p.sense);
        o.field("forca",p.strength);
        o.field("distancia",p.distance);
        o.position("ponto",p.point,frame);
        o.field("ameaca",p.threat);
        o.field("alimento",p.food);
    });
    a.list("memoria",self.memory_,[&](auto& o, auto& m) {
        o.field("guarda",m.keep);
        o.field("sentido",m.sense);
        o.field("presenca",m.presence);
        o.position("ponto",m.point,frame);
        o.field("resta",m.left);
        o.field("examinada",m.examined);
    });
    a.list("habitos",self.habits_,[&](auto& o, auto& h) {
        o.field("celula",h.cell);
        o.field("vezes",h.count);
        o.position("ponto",h.point,frame);
    });
    a.list("passagens",self.passages_,[](auto& o, auto& p) {
        o.field("de",p.from);
        o.field("para",p.to);
        o.field("vezes",p.count);
    });
    a.list("trajetos",self.tracks_,[](auto& o, auto& t) {
        o.field("presenca",t.presence);
        o.field("habito",t.habit);
    });
    a.list("eventos",self.events_,[&](auto& o, auto& e) {
        o.field("tipo",e.kind);
        o.index("habilidade",e.skill,s.skills,"a habilidade");
        o.field("presenca",e.presence);
        o.index("parte",e.part,s.parts,"a parte");
        o.index("estagio",e.stage,s.stages,"o estágio");
        o.index("mutacao",e.mutation,s.mutations,"a mutação");
        o.field("pd",e.destruction);
        o.position("ponto",e.point,frame);
        o.field("intensidade",e.amount);
    });
    a.object("decisao",self.decision_,[&](auto& o, auto& d) {
        o.field("ato",d.act);
        o.field("fazer",d.conduct);
        o.field("quando",d.when);
        o.field("motivada",d.prompted);
        o.field("lembrada",d.remembered);
        o.field("presenca",d.presence);
        o.field("sentido",d.sense);
        o.position("ponto",d.point,frame);
    });
    a.field("pose",self.pose_);
}
template<class Self, class F>
void Creature::eachSource(Self& self, F visit) {
    visit(self.preyToken_);
    visit(self.attack_.token);
    visit(self.decision_.token);
    visit(self.task_.feedToken);
    for (auto& p : self.percepts_) visit(p.token);
    for (auto& m : self.memory_) visit(m.token);
    for (auto& t : self.tracks_) visit(t.token);
}
void Creature::perceivedSources(std::vector<int>& out) const {
    out.clear();
    out.reserve(4 + percepts_.size() + memory_.size() + tracks_.size());
    eachSource(*this,[&](int token) { out.push_back(token); });
}
void Creature::restorePerceivedSources(std::span<const int> values) {
    if (values.empty()) {
        eachSource(*this,[](int& token) { token = -1; });
        return;
    }
    if (values.size() != 4 + percepts_.size() + memory_.size() + tracks_.size() ||
        std::ranges::any_of(values,[](int token) { return token < -1; })) broken("fontes percebidas incompatíveis");
    std::size_t i = 4;
    for (const auto& p : percepts_)
        if (const int token = values[i++]; token >= 0 && (p.presence < 0 || sound(p.sense)))
            broken("ruído não tem fonte reconhecida");
    for (const auto& m : memory_)
        if (const int token = values[i++]; token >= 0 && (m.presence < 0 || m.keep == Keep::Sound || sound(m.sense)))
            broken("lembrança anônima não tem fonte reconhecida");
    i = 0;
    eachSource(*this,[&](int& token) { token = values[i++]; });
}
void Creature::save(Json& out, const OriginFrame& frame) const {
    out = Json::object();
    out["especie"] = species_->id;
    out["individuo"] = id_;
    wounds_.save(out["corpo"]);
    Writer writer(out);
    fields(*this,writer,frame);
    // Campos novos só entram quando ativos, para manter saves antigos inalterados.
    if (order_.kind != OrderKind::None) {
        out["ordem"] = {
            {"modo",idOf(order_.kind)},
            {"ponto",globalPosition(order_.point,frame)},
            {"origem",globalPosition(order_.origin,frame)},
            {"fim",globalPosition(order_.end,frame)},
            {"resta",order_.left},
            {"duracao",order_.duration},
        };
    }
    if (exposedPartTime_ > 0 && exposedPart_ >= 0) {
        out["parte_exposta"] = {
            {"parte",species_->parts[exposedPart_].id},
            {"tempo",exposedPartTime_},
        };
    }
    if (hosted_) out["hospedada"] = true;
    if (hidden_) out["escondida"] = true;
}
Json Creature::revised(Json saved) const {
    Json now;
    save(now,{});
    const auto keep = [](Json& old, Json fresh) {
        for (auto& [id,value] : fresh.items()) if (const auto found = old.find(id); found != old.end()) value = *found;
        old = std::move(fresh);
    };
    for (const char* key : {"partes_presentes","estagios_presentes","estagios_perdidos","estagios_dano","liberadas",
                            "recargas","regeneracao","mutacoes"}) keep(saved.at(key),now.at(key));
    Json& body = saved.at("corpo");
    // Salvamento sem a vida cheia vem de quando todo dano numa parte saía inteiro da vida.
    double full = body.at("vida");
    for (const Json& part : body.at("partes")) full += part.at("dano").get<double>();
    full = body.value("vida_cheia",full);
    if (const double life = body.at("vida"); life > 0) body["vida"] = life/full*species_->life;
    keep(body.at("partes"),now.at("corpo").at("partes"));
    return saved;
}
void Creature::restore(const Json& in, const OriginFrame& frame) {
    Creature next(*this);
    Reader reader(in);
    const auto text = [&](const char* key) {
        const auto found = in.find(key);
        if (found == in.end() || !found->is_string()) broken(std::string("falta ")+key);
        return found->get<std::string>();
    };
    const auto readFinite = [&](const Json& obj, const char* key) {
        const auto found = obj.find(key);
        if (found == obj.end() || !found->is_number() || !std::isfinite(found->get<float>()))
            broken(std::string(key)+" deve ser número finito");
        return found->get<float>();
    };
    if (const auto species = text("especie"); species != species_->id)
        broken("é da espécie \""+species+"\", e não de \""+species_->id+"\"");
    if (const auto who = text("individuo"); who != id_) broken("é da criatura \""+who+"\", e não de \""+id_+"\"");
    const auto body = in.find("corpo");
    if (body == in.end()) broken("falta corpo");
    next.wounds_.restore(*body);
    next.footing_ = {};
    next.laid_ = false;
    next.order_ = {};
    next.exposedPart_ = -1;
    next.exposedPartTime_ = 0;
    next.hosted_ = false;
    next.hidden_ = false;
    fields(next,reader,frame);
    next.restorePerceivedSources({});
    for (auto& percept : next.percepts_) percept.helpPulse = 0;
    if (const auto found = in.find("ordem"); found != in.end()) {
        if (!found->is_object()) broken("ordem deve ser objeto");
        const auto modeIt = found->find("modo");
        if (modeIt == found->end() || !modeIt->is_string()) broken("ordem.modo deve ser texto");
        const auto kind = fromId<OrderKind>(modeIt->get<std::string>());
        if (!kind || *kind == OrderKind::None) broken("ordem.modo tem valor desconhecido: "+modeIt->dump());
        Reader order(*found);
        vec3 point, origin, end;
        order.position("ponto",point,frame);
        order.position("origem",origin,frame);
        order.position("fim",end,frame);
        const float left = readFinite(*found,"resta");
        const float duration = readFinite(*found,"duracao");
        if (left < 0) broken("ordem.resta deve ser maior ou igual a zero");
        if (!(duration > 0)) broken("ordem.duracao deve ser maior que zero");
        next.order_ = {*kind,point,origin,end,left,duration};
    }
    if (const auto found = in.find("parte_exposta"); found != in.end()) {
        if (!found->is_object()) broken("parte_exposta deve ser objeto");
        const auto partIt = found->find("parte");
        if (partIt == found->end() || !partIt->is_string()) broken("parte_exposta.parte deve ser texto");
        const std::string partId = partIt->get<std::string>();
        const auto part = std::ranges::find(species_->parts,partId,&Species::Part::id);
        if (part == species_->parts.end()) broken("a espécie não tem a parte \""+partId+"\"");
        const float time = readFinite(*found,"tempo");
        if (!(time > 0)) broken("parte_exposta.tempo deve ser maior que zero");
        next.exposedPart_ = int(part-species_->parts.begin());
        next.exposedPartTime_ = time;
    }
    if (const auto found = in.find("hospedada"); found != in.end()) {
        if (!found->is_boolean()) broken("hospedada deve ser verdadeiro ou falso");
        next.hosted_ = found->get<bool>();
    }
    if (const auto found = in.find("escondida"); found != in.end()) {
        if (!found->is_boolean()) broken("escondida deve ser verdadeiro ou falso");
        next.hidden_ = found->get<bool>();
    }
    const auto known = [&](int habit) { return habit >= 0 && habit < int(next.habits_.size()); };
    if (!std::ranges::all_of(next.passages_,[&](const Passage& p) { return known(p.from) && known(p.to); }) ||
        !std::ranges::all_of(next.tracks_,[&](const Track& t) { return known(t.habit); })) broken("hábito inexistente");
    if (next.route_.next > next.route_.points.size() || next.trek_.next > next.trek_.points.size()) broken("rota além do fim");
    if (std::abs(norm2(next.up_)-1) > .01f || std::abs(glm::dot(next.stance_,next.stance_)-1) > .01f) broken("apoio sem direção");
    if (next.chore_ < 0 || next.chore_ >= std::max<int>(1,int(species_->routine.size()))) broken("rotina inexistente");
    if (next.attack_.strike.phase != Strike::Phase::Idle && next.attack_.skill < 0) broken("ataque sem habilidade");
    next.refreshBody();
    *this = std::move(next);
}
} // namespace venn
