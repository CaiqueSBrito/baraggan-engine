#include "caso_partida.hpp"

#include "../../ui/dossier.hpp"
#include "../../gameplay/exploration.hpp"
#include "../nodes/tela.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <random>

namespace venn {
namespace {
using Json = nlohmann::json;
constexpr double kDay = 86400;
constexpr std::size_t kAccount = 1000; // Bytes do relato de uma fala.
constexpr std::string_view kinds[]{"prova", "relato", "amostra", "nota"};
constexpr std::string_view results[]{"sucesso", "parcial", "fracasso"};
constexpr std::string_view weathers[]{"seco", "chuva", "tempestade"};

std::string newId() {
    std::random_device source;
    return std::format("{:08x}{:08x}", source(), source());
}

const NpcState* stateOf(const Exploration& player, std::string_view npc) {
    const Machine* machine = player.blueprintMachine();
    if (!machine) return nullptr;
    const auto found = std::ranges::find(machine->npcs(), npc, &NpcState::id);
    return found == machine->npcs().end() ? nullptr : &*found;
}

bool speaks(const NpcState* npc) { return npc && npc->speechRemaining > 0 && npc->speech; }

// Leitura do save: a forma errada recusa a partida inteira.
void need(bool right) {
    if (!right) throw std::invalid_argument("a parte \"caso\" do arquivo está errada");
}
const std::string& text(const Json& in, const char* name) {
    need(in.is_object() && in.contains(name) && in[name].is_string());
    return in[name].get_ref<const std::string&>();
}
const Json& part(const Json& in, const char* name, bool list) {
    static const Json none = Json::array(), nothing = Json::object();
    const auto found = in.find(name);
    if (found == in.end()) return list ? none : nothing;
    need(list ? found->is_array() : found->is_object());
    return *found;
}
}  // namespace

StoryState::StoryState(Systems& systems, Exploration& player) : systems_(systems), player_(player), id_(newId()) {}

// Relógio -------------------------------------------------------------------------------------------------------------

void StoryState::hurry(double times, std::optional<double> until, const std::optional<Ticket>& ticket) {
    if (running_) answers_.push_back({*running_, 1, 0});
    running_ = ticket;
    pace(times, until);
}

void StoryState::steer(double times, std::optional<double> until) {
    if (hurrying()) pace(times, until ? until : until_);
}

void StoryState::arrive() {
    if (running_) answers_.push_back({*running_, 0, 0});
    running_.reset();
    pace(1, {});
}

void StoryState::pace(double times, std::optional<double> until) {
    times_ = times;
    until_ = until;
    arrival_ = Session::never;
    if (until) {
        const Clock& clock = *systems_.clock;
        const double now = clock.start() + clock.now();
        double left = std::fmod(*until - std::fmod(now, kDay) + kDay, kDay);
        if (left <= 0) left = kDay;
        arrival_ = clock.now() + left;
    }
    systems_.session->hurry(times_, arrival_);
}

void StoryState::skip(double seconds) { systems_.session->skip(seconds); }

void StoryState::sky(std::string_view name) {
    systems_.session->sky(int(std::ranges::find(weathers, name) - std::begin(weathers)));
}

// Caderno -------------------------------------------------------------------------------------------------------------

bool StoryState::record(std::string_view kind, std::string_view id, std::string_view text) {
    if (recorded(id)) return false;
    records_.push_back({std::string(kind), std::string(id), std::string(text)});
    return true;
}

bool StoryState::recorded(std::string_view id) const { return std::ranges::contains(records_, id, &Record::id); }

int StoryState::records(std::string_view kind) const { return int(std::ranges::count(records_, kind, &Record::kind)); }

// Conversa ------------------------------------------------------------------------------------------------------------

std::vector<Story::Topic> StoryState::allTopics(std::string_view npc) const {
    std::vector<Topic> out;
    const auto& blueprints = player_.house().blueprints;
    if (!blueprints) return out;
    const auto all = blueprints->find("assuntos");
    if (all == blueprints->end()) return out;
    const auto own = all->find(npc);
    if (own == all->end()) return out;
    for (const auto& line : *own) {
        Json when = line.contains("when") && line.at("when").is_object() ? line.at("when") : Json::object();
        out.push_back({line.value("id", line.at("title").get<std::string>()), line.at("title"), line.at("text"),
                       line.at("category"), line.value("grants", std::string()), std::move(when)});
    }
    return out;
}

bool StoryState::topicVisible(std::string_view npcId, const Topic& one) const {
    if (const auto hidden = hidden_.find(npcId); hidden != hidden_.end() && hidden->second.contains(one.id))
        return false;
    if (dossier_) return dossier_->topicAllowed(npcId, one.when);
    if (one.when.value("requires_photo", false)) return notebook_.photoCount() > 0;
    return true;
}

std::vector<std::string> StoryState::sections() const {
    const auto all = allTopics(talking_);
    std::vector<std::string> order;
    for (const auto& one : all) {
        if (one.category.empty() || std::ranges::contains(order, one.category)) continue;
        order.push_back(one.category);
    }
    std::vector<std::string> out;
    for (const auto& category : order) {
        bool allAfter = true, anyVisible = false;
        for (const auto& one : all) {
            if (one.category != category) continue;
            if (!one.when.value("after_fall", false)) allAfter = false;
            if (topicVisible(talking_, one)) anyVisible = true;
        }
        if (allAfter && !anyVisible) continue;
        out.push_back(category);
    }
    return out;
}

const char* StoryState::emptySectionHint() const {
    bool any = false, allPhotos = true, allTraces = true;
    for (const auto& topic : allTopics(talking_)) {
        if (topic.category != section_) continue;
        any = true;
        allPhotos &= topic.when.value("requires_photo", false);
        const auto terms = topic.when.find("terms");
        allTraces &= terms != topic.when.end() && terms->is_array() && !terms->empty();
    }
    if (any && allPhotos) return "Nenhuma fotografia para mostrar.";
    if (any && allTraces) return "Nenhum vestígio ou amostra para apresentar.";
    return "Nenhuma pergunta disponível.";
}

std::vector<Story::Topic> StoryState::sectionTopics() const {
    auto out = topics();
    if (sectioned_)
        std::erase_if(out, [&](const Topic& one) { return one.category != section_; });
    return out;
}

std::string StoryState::talk(const Target& npc, bool sectioned, bool autoSpeak) {
    const auto id = systems_.targets->saved(npc);
    if (allTopics(id).empty())
        return std::format("{} não tem assuntos. Dê um título às falas que o jogador pode pedir.", systems_.targets->name(npc));
    TalkStart start;
    if (dossier_) {
        start = dossier_->talkOpened(id);
        if (!start.blocked.empty()) {
            if (systems_.screen) systems_.screen->notice(start.blocked, 6.f);
            return {};
        }
    }
    talking_ = id;
    sectioned_ = sectioned;
    answer_.clear();
    focus_ = -1;
    section_.clear();
    if (sectioned_) {
        const auto secs = sections();
        if (!start.section.empty() && std::ranges::contains(secs, start.section)) section_ = start.section;
        else if (!secs.empty()) section_ = secs.front();
    }
    const auto visible = sectionTopics();
    if (dossier_ && !start.opening.empty()) {
        answer_ = start.opening;
        focus_ = -1;
        if (systems_.screen)
            systems_.screen->notice(std::format("{} · {}\n{}", systems_.targets->name(npc), start.openingTitle, start.opening), 6.f);
    } else {
        focus_ = visible.empty() ? -1 : 0;
        if (autoSpeak && !visible.empty()) choose(visible.front());
    }
    return {};
}

void StoryState::selectSection(std::string_view name) {
    if (name == section_) return;
    speaker_.clear();
    started_ = false;
    answer_.clear();
    if (dossier_) dossier_->talkSilence();
    section_ = name;
    focus_ = sectionTopics().empty() ? -1 : 0;
}

void StoryState::hangUp() {
    if (talking_.empty()) return;
    talking_.clear();
    section_.clear();
    sectioned_ = false;
    answer_.clear();
    focus_ = -1;
    speaker_.clear();
    started_ = false;
    if (dossier_) dossier_->talkClosed();
}

std::optional<Story::FoundTopic> StoryState::findTopic(std::string_view id) const {
    const auto& blueprints = player_.house().blueprints;
    if (!blueprints) return std::nullopt;
    const auto all = blueprints->find("assuntos");
    if (all == blueprints->end()) return std::nullopt;
    for (const auto& [npcId, list] : all->items()) {
        for (const auto& line : list) {
            const std::string lineId = line.value("id", line.at("title").get<std::string>());
            if (lineId != id) continue;
            Json when = line.contains("when") && line.at("when").is_object() ? line.at("when") : Json::object();
            return FoundTopic{npcId, {lineId, line.at("title"), line.at("text"), line.at("category"),
                                      line.value("grants", std::string()), std::move(when)}};
        }
    }
    return std::nullopt;
}

bool StoryState::speak(std::string_view npcId, std::string_view lineId, std::string_view title,
                       std::string_view text, float seconds) {
    if (!dossier_) return false;
    std::string shownTitle(title), grants;
    for (const auto& one : allTopics(npcId)) {
        const bool match = !lineId.empty() ? one.id == lineId : one.text == text;
        if (!match) continue;
        if (shownTitle.empty()) shownTitle = one.title;
        grants = one.grants;
        break;
    }
    return dossier_->talkSpoke(npcId, lineId, shownTitle, text, grants, seconds);
}

std::string StoryState::release(const Target& npc, std::string_view topic, bool free, bool ifPresent) {
    const auto id = systems_.targets->saved(npc);
    if (npc.kind != Target::Kind::Npc || id.empty()) return "o alvo precisa ser um NPC da cena.";
    for (const auto& one : allTopics(id)) {
        if (one.id != topic && one.title != topic) continue;
        if (free) hidden_[id].erase(one.id);
        else hidden_[id].insert(one.id);
        return {};
    }
    if (ifPresent) return {};
    return std::format("{} não tem o assunto \"{}\". Use o ID ou o título de uma fala.", systems_.targets->name(npc), topic);
}

bool StoryState::speaking(const Target& npc) const {
    const auto id = systems_.targets->saved(npc);
    return speaks(stateOf(player_, id)) || (dossier_ && dossier_->talkSpeaking(id));
}

std::vector<Story::Topic> StoryState::topics() const {
    auto out = allTopics(talking_);
    std::erase_if(out, [&](const Topic& one) { return !topicVisible(talking_, one); });
    return out;
}

bool StoryState::heard(std::string_view topic) const {
    const auto found = heard_.find(talking_);
    return found != heard_.end() && found->second.contains(topic);
}

// O assunto escolhido, ou o fim da fala dele.
void StoryState::emit(std::string_view event, bool said) {
    const auto target = systems_.targets->named(speaker_);
    if (!target) return;
    Signal signal{.event = eventNamed(event), .out = {}, .filter = topic_, .about = *target};
    signal.out[0].target = *target;
    signal.out[1].text = topic_;
    auto account = said ? std::format("{}: {}", systems_.targets->name(*target), speech_) : std::string();
    if (account.size() > kAccount) { // O que cabe num texto de blueprint, sem partir uma letra.
        std::size_t end = kAccount;
        while ((account[end] & 0xC0) == 0x80) --end;
        account.resize(end);
        account += "…";
    }
    signal.out[2].text = account;
    systems_.signals.push(signal);
}

void StoryState::choose(const Topic& topic) {
    speaker_ = talking_;
    topic_ = topic.id;
    speech_ = topic.text;
    answer_ = topic.text;
    started_ = false;
    heard_[talking_].insert(topic.id);
    emit("conversa.escolheu", false);
}

// Tela ----------------------------------------------------------------------------------------------------------------

void StoryState::ask(std::string_view title, std::span<const std::string_view> options, const Ticket& ticket) {
    questions_.push_back({std::string(title), {options.begin(), options.end()}, ticket});
}

void StoryState::answer(int option) {
    answers_.push_back({questions_.front().ticket, option ? 0u : 1u, double(option)});
    questions_.erase(questions_.begin());
}

void StoryState::objective(std::string_view text, std::string_view action) {
    objective_ = text;
    objectiveAction_ = action;
}

void StoryState::lesson(std::string_view id, std::string_view text, std::string_view action) {
    if (learned_.contains(id)) return;
    // A mais nova aparece: o que acabou de acontecer não espera a anterior ser aprendida.
    std::erase_if(lessons_, [&](const Lesson& one) { return one.id == id; });
    lessons_.insert(lessons_.begin(), {std::string(id), std::string(text), std::string(action)});
}

void StoryState::learned(std::string_view id) {
    std::erase_if(lessons_, [&](const Lesson& one) { return one.id == id; });
    learned_.emplace(id);
}

const StoryState::Lesson* StoryState::lesson() const {
    return lessons_.empty() || difficulty() > 1 ? nullptr : &lessons_.front();
}

void StoryState::turn(std::string_view page) {
    const auto found = std::ranges::find(pages, page);
    page_ = found == std::end(pages) ? std::string_view{} : *found; // O texto de quem pede não dura.
    if (page_ == "caderno") notebook_.open();
    else notebook_.close();
}

void StoryState::report(std::string_view title, std::string_view text) {
    if (title.empty()) return; // Título vazio nos ajustes: o autor não quer a linha.
    const auto found = std::ranges::find(report_, title, &Line::title);
    if (text.empty()) {
        if (found != report_.end()) report_.erase(found);
    } else if (found != report_.end()) found->text = text;
    else report_.push_back({std::string(title), std::string(text)});
}

// Partida -------------------------------------------------------------------------------------------------------------

void StoryState::finish(std::string_view result, std::string_view reason) {
    reason_ = reason;
    if (result_ == result) return;
    result_ = result;
    Signal signal{.event = eventNamed("partida.encerrou"), .out = {}, .filter = {}, .about = {}};
    signal.out[0].text = result_;
    systems_.signals.push(signal);
}

Story::Receipt StoryState::receive(std::string_view receipt, double value) {
    if (receipts_.contains(receipt)) return Receipt::Repeated;
    if (!systems_.session->pay(id_, receipt, value)) return Receipt::Refused;
    receipts_.emplace(receipt, value);
    return Receipt::Paid;
}

double StoryState::received() const {
    double total = 0;
    for (const auto& [id, value] : receipts_) total += value;
    return total;
}

void StoryState::store(const Ticket& ticket, bool saving) { systems_.session->store(ticket, saving); }

void StoryState::advance() {
    resuming_ = false;
    if (systems_.clock->now() >= arrival_) arrive();
    if (!speaker_.empty()) {
        const NpcState* npc = stateOf(player_, speaker_);
        const bool castSpeaks = dossier_ && dossier_->talkSpeaking(speaker_);
        const bool active = speaks(npc) || castSpeaks;
        const bool now = (speaks(npc) && *npc->speech == speech_) || (castSpeaks && dossier_->talkSpeech() == speech_);
        if (started_ && !now) {
            started_ = false;
            if (!active) emit("conversa.disse", true); // Outra fala por cima: ele não terminou esta.
            speaker_.clear();
        } else started_ = now;
    }
    if (answers_.empty()) return;
    // O nó que continua pode pedir outra espera.
    std::swap(answers_, delivering_);
    for (const Answer& one : delivering_) {
        Value option;
        option.number = one.option;
        player_.resume(one.ticket, one.exit, one.option ? std::span(&option, 1) : std::span<const Value>{});
    }
    delivering_.clear();
}

// Save ----------------------------------------------------------------------------------------------------------------

void StoryState::save(Json& out) const {
    out = {{"partida", id_}};
    const auto lists = [&](const char* name, const Topics& topics) {
        for (const auto& [npc, ids] : topics) if (!ids.empty()) out[name][npc] = ids;
    };
    for (const auto& one : records_) out["registros"].push_back({{"tipo", one.kind}, {"id", one.id}, {"texto", one.text}});
    lists("escondidos", hidden_);
    lists("ouvidos", heard_);
    if (!speaker_.empty())
        out["fala"] = {{"npc", speaker_}, {"assunto", topic_}, {"texto", speech_}, {"comecou", started_}};
    if (!objective_.empty()) out["objetivo"] = {{"texto", objective_}, {"tecla", objectiveAction_}};
    for (const auto& one : lessons_) out["licoes"].push_back({{"id", one.id}, {"texto", one.text}, {"tecla", one.action}});
    if (!learned_.empty()) out["aprendidas"] = learned_;
    for (const auto& one : report_) out["relatorio"].push_back({{"titulo", one.title}, {"texto", one.text}});
    if (difficulty_) out["dificuldade"] = *difficulty_;
    if (!result_.empty()) out["resultado"] = {{"tipo", result_}, {"motivo", reason_}};
    if (!receipts_.empty()) out["recibos"] = receipts_;
}

void StoryState::check(const Json& in) const {
    need(in.is_object() && !text(in, "partida").empty());
    for (const auto& one : part(in, "registros", true))
        need(std::ranges::contains(kinds, text(one, "tipo")) && !text(one, "id").empty() && !text(one, "texto").empty());
    for (const char* name : {"escondidos", "ouvidos"})
        for (const auto& [npc, ids] : part(in, name, false).items())
            need(ids.is_array() && std::ranges::all_of(ids, [](const Json& one) { return one.is_string(); }));
    if (const auto found = in.find("fala"); found != in.end()) {
        for (const char* name : {"npc", "assunto", "texto"}) text(*found, name);
        need(found->contains("comecou") && found->at("comecou").is_boolean());
    }
    if (const auto found = in.find("objetivo"); found != in.end()) text(*found, "texto"), text(*found, "tecla");
    for (const auto& one : part(in, "licoes", true)) text(one, "id"), text(one, "texto"), text(one, "tecla");
    for (const auto& one : part(in, "aprendidas", true)) need(one.is_string());
    for (const auto& one : part(in, "relatorio", true)) text(one, "titulo"), text(one, "texto");
    if (const auto found = in.find("dificuldade"); found != in.end())
        need(found->is_number_integer() && *found >= 0 && *found <= 3);
    if (const auto found = in.find("resultado"); found != in.end()) {
        need(std::ranges::contains(results, text(*found, "tipo")));
        text(*found, "motivo");
    }
    for (const auto& [id, value] : part(in, "recibos", false).items()) need(value.is_number() && value >= 0);
}

void StoryState::clear() {
    records_.clear();
    hidden_.clear();
    heard_.clear();
    talking_.clear();
    section_.clear();
    sectioned_ = false;
    answer_.clear();
    focus_ = -1;
    speaker_.clear();
    topic_.clear();
    speech_.clear();
    started_ = false;
    objective_.clear();
    objectiveAction_.clear();
    lessons_.clear();
    learned_.clear();
    report_.clear();
    difficulty_.reset();
    result_.clear();
    reason_.clear();
    receipts_.clear();
    questions_.clear();
    answers_.clear();
    running_.reset();
    pace(1, {});
}

void StoryState::load(const Json& in) {
    clear();
    resuming_ = true;
    if (in.is_null()) {
        id_ = newId();
        return;
    }
    id_ = in.at("partida");
    for (const auto& one : part(in, "registros", true)) records_.push_back({one.at("tipo"), one.at("id"), one.at("texto")});
    const auto lists = [&](const char* name, Topics& topics) {
        for (const auto& [npc, ids] : part(in, name, false).items())
            for (const auto& id : ids) topics[npc].insert(id.get<std::string>());
    };
    lists("escondidos", hidden_);
    lists("ouvidos", heard_);
    if (const auto found = in.find("fala"); found != in.end()) {
        speaker_ = found->at("npc");
        topic_ = found->at("assunto");
        speech_ = found->at("texto");
        started_ = found->at("comecou");
    }
    if (const auto found = in.find("objetivo"); found != in.end()) {
        objective_ = found->at("texto");
        objectiveAction_ = found->at("tecla");
    }
    for (const auto& one : part(in, "licoes", true)) lessons_.push_back({one.at("id"), one.at("texto"), one.at("tecla")});
    for (const auto& one : part(in, "aprendidas", true)) learned_.insert(one.get<std::string>());
    for (const auto& one : part(in, "relatorio", true)) report_.push_back({one.at("titulo"), one.at("texto")});
    if (const auto found = in.find("dificuldade"); found != in.end()) difficulty_ = found->get<int>();
    if (const auto found = in.find("resultado"); found != in.end()) {
        result_ = found->at("tipo");
        reason_ = found->at("motivo");
    }
    for (const auto& [id, value] : part(in, "recibos", false).items()) receipts_[id] = value;
}

}  // namespace venn
