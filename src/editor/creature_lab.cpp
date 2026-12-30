#include "../world/vg10.hpp"
#include "creature_lab.hpp"
#include "../audio/audio.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace venn {
namespace {
using Json = nlohmann::json;
using Stopwatch = std::chrono::steady_clock;
using glm::vec2;
using glm::vec3;
using Kind = CreatureLab::Entry::Kind;
constexpr int firstMorsel = 100;
constexpr size_t remembered = 240; // Linhas da linha do tempo.
constexpr size_t mostTreads = 4;   // Passos de um quadro; pular o tempo não vira uma rajada.
constexpr float stride = 1.4f;     // m/s do visitante.
constexpr float doorAngle = 1.5f;
constexpr vec3 start{-3.2f,0,0};
constexpr Traveler person{CreatureLab::visitorRadius,CreatureLab::visitorHeight};
// Volta do visitante pelos dois ambientes.
constexpr vec3 stops[] = {{-1.6f,0,-1.7f},{-1.6f,0,1.8f},{.1f,0,0},{3,0,0},{2.8f,0,1.8f},{3,0,0},{.1f,0,0}};

Room makeRoom() {
    Room room;
    const auto box = [&](vec2 low, vec2 high, float bottom, float top, SoundMaterialId material = SoundMaterialId::Masonry) {
        room.bodies.push_back({(low+high)*.5f,(high-low)*.5f,{1,0},bottom,top});
        room.removed.push_back(0);
        room.soundMaterials.push_back(uint8_t(material));
    };
    constexpr vec2 low = CreatureLab::low, high = CreatureLab::high;
    constexpr float top = CreatureLab::height;
    constexpr auto timber = SoundMaterialId::Timber;
    // Só folha de porta deixa passar por baixo quem se espreme: a segunda é fixa e fecha a fresta até 12 cm do chão.
    room.doors = 2;
    room.bodies.push_back({{1,0},{.45f,.02f},{0,1},.02f,2.1f});
    room.removed.push_back(0);
    room.soundMaterials.push_back(uint8_t(timber));
    box({.95f,1.6f},{1.05f,2.4f},.12f,top);
    // O laboratório simula o mesmo prefixo de corpos de um pacote, com dois slots vazios.
    vg10::layout(room);
    box({-2.4f,-3},{-1.2f,-2.45f},0,1.15f,timber);
    box({4,2},{4.4f,2.4f},0,.5f,timber);
    box({-2.6f,.4f},{-1,1.4f},0,.01f,SoundMaterialId::Cloth);
    box({4,2.5f},{4.4f,2.9f},0,.5f,timber);
    room.removed[size_t(room.movingEnd()-1)] = room.removed[size_t(room.fixedBegin()-1)] = 1;
    // Divisória, com a verga da porta.
    box({.95f,low.y},{1.05f,-.45f},0,top);
    box({.95f,.45f},{1.05f,1.6f},0,top);
    box({.95f,2.4f},{1.05f,high.y},0,top);
    box({.95f,-.45f},{1.05f,.45f},2.1f,top);
    constexpr float thick = .2f;
    box(low-thick,{low.x,high.y+thick},0,top);
    box({high.x,low.y-thick},high+thick,0,top);
    box({low.x,low.y-thick},{high.x,low.y},0,top);
    box({low.x,high.y},{high.x,high.y+thick},0,top);

    // O patamar: a laje dá o apoio, e o corpo dentro dela tapa luz e som.
    constexpr float ledge = CreatureLab::ledge;
    box(CreatureLab::ledgeLow,CreatureLab::ledgeHigh,ledge-.1f,ledge-.01f,timber);
    room.hasNavigation = true;
    room.slabs = {{low-thick,high+thick,-.12f,0},{low-thick,high+thick,top,top+.1f},
                  {CreatureLab::ledgeLow,CreatureLab::ledgeHigh,ledge-.1f,ledge}};
    room.zones.push_back({low,high,0,"sala"});
    for (const float x : {-2.f,3.f}) {
        room.lights.push_back({x,2.6f,0,5});
        room.lightRadii.push_back(.1f);
        room.lightBounce.push_back(1);
        room.lightColors.push_back({1,.8f,.6f,9});
        room.lightCones.push_back({0,-1,0,-2});
        room.lightPublic.push_back(0);
        room.lightIds.push_back(x < 0 ? "oeste" : "leste");
    }
    return room;
}

std::string decimal(double value, int digits = 1) {
    char text[32];
    std::snprintf(text,sizeof(text),"%.*f",digits,value);
    std::ranges::replace(text,'.',',');
    return text;
}
template<class T> const std::string& called(const T& item) { return item.name.empty() ? item.id : item.name; }

bool sameChoice(const Decision& a, const Decision& b) { return a.act == b.act && a.conduct == b.conduct; }
} // namespace

const char* label(Agent agent) {
    static constexpr std::array names{"Tiro", "Luz", "Sol", "Fogo", "Som", "Frio", "Escuro"};
    static_assert(names.size() == size_t(Agent::Count));
    return names[size_t(agent)];
}

float CreatureLab::Window::sun(vec3 p) const {
    if (view.daylight.x < .5f || p.y >= height) return 0;
    const vec3 glass = p+noon*(height-.01f-p.y);
    return inside(xz(glass),skyLow,skyHigh) && visible(room,view,p,glass) ? 1.f : 0.f;
}

CreatureLab::CreatureLab(const Json& sheet)
    : species_(std::make_shared<const Species>(Species::parse(sheet))), room_(makeRoom()), view_{{0,1.6f,0},{0,0,1}},
      acoustics_(room_), ambient_(room_,view_), paths_({low-1.f,high+1.f},low,high) {
    const auto use = [&](Agent agent) {
        if (std::ranges::find(agents_,agent) == agents_.end()) agents_.push_back(agent);
    };
    if (species_->bodiless) for (const auto& stage : species_->stages) std::ranges::for_each(stage.harms,use);
    for (const auto& mutation : species_->mutations) {
        if (mutation.cause == Species::Cause::Exposure && mutation.agent) use(*mutation.agent);
        if (mutation.cause == Species::Cause::Feeding && !mutation.food.empty() &&
            std::ranges::find(foods_,mutation.food) == foods_.end()) foods_.push_back(mutation.food);
    }
    forages_ = std::ranges::contains(species_->routine,Species::Chore::Feed,&Species::Task::chore);
    if (forages_ && foods_.empty()) foods_.push_back("alimento");
    paths_.rebuild(room_);
    light(light_);
    door(open_);
    restart();
}

Habitat::Member CreatureLab::member() const {
    Individual who;
    who.id = "exemplar";
    who.position = start;
    who.yaw = 1.5707963f;
    return {species_,std::move(who)};
}

void CreatureLab::restart() {
    const auto one = member();
    habitat_ = Habitat({&one,1});
    muted_ = {};
    noises_.clear();
    treads_.clear();
    morsels_.clear();
    timeline_.clear();
    noticed_.reset();
    steps_ = pending_ = 0;
    debt_ = 0;
    last_ = {};
    note(Kind::Author,"Solta na sala");
}

void CreatureLab::note(Entry::Kind kind, std::string text) {
    if (!timeline_.empty() && timeline_.back().text == text) {
        ++timeline_.back().count;
        return;
    }
    if (timeline_.size() == remembered) timeline_.pop_front();
    timeline_.push_back({kind,time(),std::move(text)});
}

void CreatureLab::update(float elapsed, double budget) {
    if (pending_) {
        const auto until = Stopwatch::now()+std::chrono::duration<double,std::milli>(budget);
        do {
            advance();
            --pending_;
        } while (pending_ && Stopwatch::now() < until);
        debt_ = 0;
        return;
    }
    // Um quadro lento não vira uma rajada de passos.
    debt_ = playing ? std::min(debt_+elapsed,3.5f*step) : 0;
    for (; debt_ >= step; debt_ -= step) advance();
}

void CreatureLab::sound(Audio& audio, bool muted) {
    acoustics_.update(view_);
    const vec3 ear = visit_ == Visit::Absent ? view_.eye : visitor_+vec3(0,visitorHeight-.1f,0);
    audio.update(ear,{std::sin(heading_),0,std::cos(heading_)},0,muted);
    audio.setPaused(!playing);
    for (const auto& step : treads_) audio.tread(step.point,step.up,step.amount,species_->model.height);
    treads_.clear();
}

void CreatureLab::stroll() {
    pace_ = 0;
    if (visit_ != Visit::Walking) return;
    wait_ = std::max(0.f,wait_-step);
    if (wait_ > 0) return;
    const vec3 goal = stops[stop_];
    const auto moved = paths_.follow(route_,visitor_,heading_,goal,step,stride,person,.1f);
    pace_ = moved.traveled/step;
    if (!moved.arrived && !route_.points.empty()) return;
    // Porta fechada no caminho: segue para o ponto seguinte.
    if (!moved.arrived) wait_ = .5f;
    stop_ = (stop_+1)%std::size(stops);
    route_.clear();
}

void CreatureLab::advance() {
    stroll();
    people_.clear();
    if (visit_ != Visit::Absent)
        people_.push_back({.id = visitor,.name = "visitante",.feet = visitor_,.height = visitorHeight,.radius = visitorRadius,
                           .speed = pace_,.effort = pace_/stride*.4f});
    for (const auto& morsel : morsels_)
        people_.push_back({.id = morsel.id,.name = {},.feet = morsel.point,.height = .15f,.radius = .1f,.alive = false,.food = morsel.food});
    habitat_.advance({room_,view_,&acoustics_,ambient_,people_,noises_},step);
    noises_.clear();
    ++steps_;

    const auto& c = creature();
    const Percept* strongest = nullptr;
    for (const auto& p : c.percepts()) if (!strongest || p.strength > strongest->strength) strongest = &p;
    if (strongest) noticed_ = {*strongest,time()};
    for (const auto& [who,event] : habitat_.events()) report(event);
    const auto& now = c.decision();
    if (!sameChoice(now,last_) || now.when != last_.when || now.prompted != last_.prompted ||
        now.remembered != last_.remembered || now.sense != last_.sense)
        note(Kind::Decision,std::string(venn::label(now))+": "+reason(now));
    last_ = now;
}

void CreatureLab::report(const CreatureEvent& e) {
    using Event = CreatureEvent::Kind;
    const auto& s = *species_;
    const auto say = [&](std::string text) { note(Kind::Event,std::move(text)); };
    switch (e.kind) {
    case Event::Warning: say("Prepara "+called(s.skills[size_t(e.skill)])); break;
    case Event::Contact:
        say(e.presence < 0 ? "Bate no cenário" : "Acerta o visitante, dano "+decimal(e.amount,2));
        break;
    case Event::Trace: say(e.skill < 0 ? "Deixa um vestígio" : "Deixa um vestígio de "+called(s.skills[size_t(e.skill)])); break;
    case Event::Stage: say((e.amount > 0 ? "Surge o estágio " : "Termina o estágio ")+called(s.stages[size_t(e.stage)])); break;
    case Event::Mutation: say((e.amount > 0 ? "Termina a mutação " : "Começa a mutação ")+called(s.mutations[size_t(e.mutation)])); break;
    case Event::Lost: say("Perde "+(e.part >= 0 ? called(s.parts[size_t(e.part)]) : "o estágio "+called(s.stages[size_t(e.stage)]))); break;
    case Event::Noise:
        if (e.amount >= Creature::loud) say("Faz ruído forte"); // Passos não são notícia.
        if (e.up != vec3(0) && !s.bodiless && treads_.size() < mostTreads) treads_.push_back(e);
        break;
    case Event::Feed: {
        const auto meal = std::ranges::find(morsels_,e.presence,&Morsel::id);
        if (meal == morsels_.end()) break;
        say("Come "+meal->food);
        habitat_.creature(0).feed(meal->food,1);
        morsels_.erase(meal);
        break;
    }
    case Event::Death: say("Morre"); break;
    default: break;
    }
}

void CreatureLab::visit(Visit visit) {
    if (visit == visit_) return;
    visit_ = visit;
    route_.clear();
    wait_ = 0;
    static constexpr const char* texts[] = {"Visitante sai","Visitante parado","Visitante anda"};
    note(Kind::Author,texts[size_t(visit)]);
}
bool CreatureLab::moveVisitor(vec3 feet) {
    feet = {std::clamp(feet.x,low.x+visitorRadius,high.x-visitorRadius),0,std::clamp(feet.z,low.y+visitorRadius,high.y-visitorRadius)};
    if (!paths_.walk(feet,feet,person)) return false;
    visitor_ = feet;
    route_.clear();
    return true;
}
void CreatureLab::light(Light light) {
    const bool changed = light != light_;
    light_ = light;
    view_.mains = light == Light::On;
    view_.daylight = light == Light::Sun ? vec3(1,0,0) : vec3(0,0,1);
    static constexpr const char* texts[] = {"Luz apagada","Luz acesa","Sol pela claraboia"};
    if (changed) note(Kind::Author,texts[size_t(light)]);
}
void CreatureLab::door(bool open) {
    const bool changed = open != open_;
    open_ = open;
    view_.motion[0] = room_.swung(0,open ? doorAngle : 0);
    paths_.updateGeometry(view_);
    acoustics_.update(view_);
    route_.clear();
    if (changed) note(Kind::Author,open ? "Porta aberta" : "Porta fechada");
}
void CreatureLab::noise(vec3 point, float loudness) {
    noises_.push_back({point,loudness});
    note(Kind::Author,"Ruído na sala");
}
bool CreatureLab::climbs() const {
    using Gait = Species::Gait;
    return std::ranges::any_of(std::array{Gait::Wall,Gait::Ceiling,Gait::Flight},
                               [&](Gait gait) { return species_->speeds[size_t(gait)].has_value(); });
}
void CreatureLab::wound(int part, bool whole) {
    auto& c = habitat_.creature(0);
    const auto& limb = species_->parts[size_t(part)];
    note(Kind::Author,(whole ? "Você destrói " : "Você fere ")+called(limb));
    const float left = limb.resistance-c.wounds().wound(part);
    c.hit(part,std::max(1e-3f,whole ? left+1e-3f : limb.resistance*.25f),Agent::Shot);
}
void CreatureLab::graze(Agent agent) {
    note(Kind::Author,"Ferimento leve");
    habitat_.creature(0).hit(-1,species_->life*.05f,agent);
}
bool CreatureLab::endStage() {
    auto& c = habitat_.creature(0);
    if (c.stage() < 0 || species_->stages[size_t(c.stage())].harms.empty()) return false;
    const auto& stage = species_->stages[size_t(c.stage())];
    note(Kind::Author,"Você interrompe "+called(stage));
    c.hit(-1,std::max(0.f,stage.resistance-inner().stageWound)+1e-3f,stage.harms.front());
    return true;
}
void CreatureLab::expose(Agent agent) {
    auto& c = habitat_.creature(0);
    note(Kind::Author,agent == Agent::Shot ? "Você atira" : std::string("Exposta por 1 s: ")+venn::label(agent));
    // Um segundo de exposição e um tiro de dano 1 valem o mesmo; o tiro ainda conta como golpe.
    if (agent == Agent::Shot) c.hit(-1,1,agent);
    else c.expose(agent,1);
}
void CreatureLab::feed(const std::string& food) {
    note(Kind::Author,"Você alimenta com "+food);
    habitat_.creature(0).feed(food,1);
}
void CreatureLab::serve(const std::string& food) {
    note(Kind::Author,"Você põe "+food+" no chão");
    morsels_.push_back({firstMorsel+served_++,food,visitor_});
}
void CreatureLab::mute(Sense sense, bool muted) {
    muted_[size_t(sense)] = muted;
    habitat_.creature(0).mute(sense,muted);
    note(Kind::Author,(muted ? "Sem " : "De volta: ")+std::string(venn::label(sense)));
}
void CreatureLab::hostDies() {
    note(Kind::Author,"O hospedeiro morre");
    habitat_.creature(0).hostDied();
}

CreatureLab::Inner CreatureLab::inner() const {
    Json state;
    creature().save(state,{});
    Inner inner;
    for (const auto& mutation : species_->mutations) inner.mutations.push_back(state.at("mutacoes").at(mutation.id));
    inner.stageSeconds = state.at("estagio_tempo");
    if (const int stage = creature().stage(); stage >= 0)
        inner.stageWound = state.at("estagios_dano").at(species_->stages[size_t(stage)].id);
    return inner;
}

// Prova de coerência.
namespace {
using Visit = CreatureLab::Visit;
using Light = CreatureLab::Light;
struct Beat { float at; void (*act)(CreatureLab&); };
// Cada fonte aparece no escuro, na luz e no sol, parada e andando, com e sem ruído, e some para testar a memória.
constexpr Beat script[] = {
    {0,[](CreatureLab& l) { l.visit(Visit::Absent); l.light(Light::Off); l.door(true); }},
    {7,[](CreatureLab& l) { l.moveVisitor({-1.6f,0,-1.7f}); l.visit(Visit::Walking); }},
    {17,[](CreatureLab& l) { l.moveVisitor({-1.8f,0,.4f}); l.visit(Visit::Still); }},
    {22,[](CreatureLab& l) { l.visit(Visit::Absent); }},
    {24,[](CreatureLab& l) { l.noise({3,1,1.5f},CreatureLab::shout); }},
    {28,[](CreatureLab& l) { l.noise({-.6f,.5f,1.8f},.45f); }},
    {32,[](CreatureLab& l) { l.light(Light::On); l.visit(Visit::Walking); }},
    {46,[](CreatureLab& l) { l.moveVisitor({-1.4f,0,-1}); l.visit(Visit::Still); }},
    {50,[](CreatureLab& l) {
        // Um ferimento leve, no corpo ou no que fere o estágio atual.
        const auto& s = l.species();
        if (!s.bodiless) return l.graze(Agent::Shot);
        if (const int stage = l.creature().stage(); stage >= 0 && !s.stages[size_t(stage)].harms.empty())
            l.graze(s.stages[size_t(stage)].harms.front());
    }},
    {58,[](CreatureLab& l) { l.visit(Visit::Absent); }},
    {60,[](CreatureLab& l) {
        l.light(Light::Sun);
        l.moveVisitor({-1.5f,0,1.8f});
        if (l.forages()) for (const auto& food : l.foods()) l.serve(food);
    }},
    {68,[](CreatureLab& l) { l.visit(Visit::Walking); }},
    {76,[](CreatureLab& l) { l.light(Light::Off); }},
    {82,[](CreatureLab& l) { l.visit(Visit::Absent); l.noise({3,1,-1.5f},CreatureLab::shout); }},
};
constexpr float scriptSeconds = 90;
constexpr int scriptSteps = int(scriptSeconds/CreatureLab::step+.5f);
} // namespace

struct CoherenceProof::Trace {
    struct Seen { Sense sense; int presence; };
    struct Step { Decision decision; vec3 feet; int stage, form; size_t first, count; };
    std::vector<Step> steps;
    std::vector<Seen> seen;

    void record(const Creature& c) {
        const size_t first = seen.size();
        for (const auto& p : c.percepts()) seen.push_back({p.sense,p.presence});
        steps.push_back({c.decision(),c.feet(),c.stage(),c.form(),first,seen.size()-first});
    }
    std::span<const Seen> at(size_t step) const { return std::span(seen).subspan(steps[step].first,steps[step].count); }
};

CoherenceProof::CoherenceProof(const Json& sheet) : sheet_(std::make_unique<Json>(sheet)) {
    begin();
    for (const auto& organ : lab_->species().senses) senses_.push_back(organ.sense);
}
CoherenceProof::~CoherenceProof() = default;
float CoherenceProof::seconds() { return scriptSeconds; }

void CoherenceProof::begin() {
    lab_ = std::make_unique<CreatureLab>(*sheet_);
    trial_ = std::make_unique<Trace>();
    trial_->steps.reserve(size_t(scriptSteps));
    step_ = 0;
    if (run_ > 0) lab_->mute(senses_[size_t(run_-1)],true);
}

float CoherenceProof::progress() const {
    return (float(run_)+float(step_)/float(scriptSteps))/float(senses_.size()+1);
}

bool CoherenceProof::advance(double budget) {
    const auto until = Stopwatch::now()+std::chrono::duration<double,std::milli>(budget);
    if (!lab_ && run_ <= int(senses_.size())) begin();
    while (lab_) {
        for (const auto& beat : script) if (int(beat.at/CreatureLab::step+.5f) == step_) beat.act(*lab_);
        lab_->advance();
        trial_->record(lab_->creature());
        if (++step_ == scriptSteps) finish();
        if (Stopwatch::now() >= until) break;
    }
    return run_ > int(senses_.size());
}

void CoherenceProof::finish() {
    if (run_ == 0) whole_ = std::move(trial_);
    else results_.push_back(judge(senses_[size_t(run_-1)]));
    ++run_;
    lab_.reset(); // Montar a sala de novo fica para a próxima chamada.
}

CoherenceProof::Result CoherenceProof::judge(Sense sense) const {
    const auto &all = whole_->steps, &cut = trial_->steps;
    const std::string name = venn::label(sense);
    if (std::ranges::none_of(whole_->seen,[&](const auto& s) { return s.sense == sense; }))
        return {sense,Outcome::Unheard,"Nenhum estímulo de "+name+" chegou à criatura no roteiro. Não dá para provar."};
    const auto when = [](size_t i) { return "Aos "+decimal(double(i)*CreatureLab::step)+" s"; };

    // Por quanto tempo uma percepção ainda justifica o que ela faz: a memória ou o golpe já começado.
    const auto& s = lab_->species();
    float lasting = .5f+s.memorySeconds;
    for (const auto& skill : s.skills) if (skill.kind == Species::SkillKind::Attack)
        lasting = std::max(lasting,.5f+std::max(Strike::leastWindup,skill.windup)+skill.lunge+skill.recoil+s.memorySeconds);
    const size_t window = size_t(lasting/CreatureLab::step);
    struct Known { Sense sense; int presence; size_t step; };
    std::vector<Known> known;
    std::array<size_t,size_t(Sense::Count)> supplied{};
    size_t first = cut.size(), chosen = cut.size();
    bool reacted = false, supported = true;
    for (size_t i = 0; i < cut.size(); ++i) {
        for (const auto& seen : trial_->at(i)) if (seen.sense != sense) {
            const auto old = std::ranges::find_if(known,[&](const Known& k) { return k.sense == seen.sense && k.presence == seen.presence; });
            if (old != known.end()) old->step = i;
            else known.push_back({seen.sense,seen.presence,i});
        }
        const auto fresh = [&](const Known& k) { return i-k.step <= window; };
        const auto &with = all[i].decision, &without = cut[i].decision;
        if (without.prompted && std::ranges::none_of(known,[&](const Known& k) {
            return k.sense == without.sense && k.presence == without.presence && fresh(k);
        })) return {sense,Outcome::Same,when(i)+", sem "+name+", decide \""+venn::label(without)+"\" por algo que nenhum sentido lhe trouxe."};
        if (!sameChoice(with,without)) chosen = std::min(chosen,i);
        if (!sameChoice(with,without) || with.presence != without.presence || all[i].stage != cut[i].stage || all[i].form != cut[i].form ||
            glm::distance(all[i].feet,cut[i].feet) > .001f) first = std::min(first,i);
        const bool led = with.prompted && with.sense == sense;
        bool covered = false;
        for (const auto& k : known) if (fresh(k) && (led ? k.presence == with.presence :
            std::ranges::any_of(whole_->at(i),[&](const auto& p) { return p.sense == sense && p.presence == k.presence; }))) {
            covered = true;
            ++supplied[size_t(k.sense)];
        }
        reacted |= led;
        supported &= covered || !led;
    }
    if (first < cut.size()) {
        if (chosen == cut.size()) return {sense,Outcome::Changes,when(first)+", sem "+name+", toma outro caminho."};
        return {sense,Outcome::Changes,when(chosen)+", com "+name+": "+venn::label(all[chosen].decision)+
                                       "; sem: "+venn::label(cut[chosen].decision)+"."};
    }
    const auto most = std::ranges::max_element(supplied);
    if (*most && supported)
        return {sense,Outcome::Explained,"Age igual porque "+std::string(venn::label(Sense(most-supplied.begin())))+" lhe trouxe o mesmo."};
    return {sense,Outcome::Same,reacted ? "Age igual sem "+name+", e nenhum outro sentido explica." :
                                          "Percebe por "+name+", mas nada na ficha reage a isso."};
}
} // namespace venn
