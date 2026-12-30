#include "devices.hpp"
#include "snapshot.hpp"
#include "../platform/gamepad.hpp"
#include "../audio/acoustics.hpp"
#include "../audio/audio.hpp"
#include "exploration.hpp"
#include "occurrence.hpp"
#include "../render/renderer.hpp"
#include "../ui/theme.hpp"
#include "../ui/game_art.hpp"

#include <SDL3/SDL_scancode.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace venn {
namespace {
constexpr double saveBudgetBytes = 3100000.0;
// Ids de saves anteriores à lista de aparelhos da casa.
constexpr const char* legacyTvId = "__tv_default__";
constexpr const char* legacyAmpId = "__amp_default__";

float clamp01(float value) { return std::clamp(value, 0.f, 1.f); }

float follow(float current, float target, float rate, float dt) {
    return current + (target - current) * std::min(1.f, std::max(0.f, rate * dt));
}

bool finite3(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool positiveScale3(const glm::vec3& v) {
    return finite3(v) && v.x > 0.f && v.y > 0.f && v.z > 0.f;
}

std::string clipLabel(const char* text) {
    if (!text) return {};
    std::string value(text);
    if (value.size() > 48) value.resize(48);
    return value;
}

const char* kindKey(DeviceKind kind) {
    switch (kind) {
    case DeviceKind::Television: return "tv";
    case DeviceKind::Amplifier: return "amplificador";
    case DeviceKind::Recorder: return "gravador";
    }
    return "tv";
}

int tabForKind(DeviceKind kind) {
    switch (kind) {
    case DeviceKind::Television: return 0;
    case DeviceKind::Amplifier: return 1;
    case DeviceKind::Recorder: return 2;
    }
    return 0;
}

DeviceKind kindForTab(int tab) {
    if (tab == 1) return DeviceKind::Amplifier;
    if (tab == 2) return DeviceKind::Recorder;
    return DeviceKind::Television;
}

std::string displayLabel(const std::string& id, bool portable) {
    if (portable) return "Gravador portátil";
    return id.substr(id.rfind('/') + 1);
}

constexpr float recorderRange = 16.f; // O maior alcance de cueRange.

float cueRange(Devices::CueKind kind) {
    using K = Devices::CueKind;
    switch (kind) {
    case K::Footstep: return 8.f;
    case K::Breath: return 4.5f;
    case K::Creature: return 10.f;
    case K::Television: return 12.f;
    case K::Amplifier: return 12.f;
    case K::Microphone: return 12.f;
    case K::Voice: return 9.f;
    case K::Impact: return 16.f;
    case K::Door: return 8.f;
    }
    return 8.f;
}

const char* cueName(Devices::CueKind kind) {
    using K = Devices::CueKind;
    switch (kind) {
    case K::Footstep: return "Passos";
    case K::Breath: return "Respiração";
    case K::Creature: return "Criatura";
    case K::Television: return "TV";
    case K::Amplifier: return "Amplificador";
    case K::Microphone: return "Microfonia";
    case K::Voice: return "Voz";
    case K::Impact: return "Impacto";
    case K::Door: return "Porta";
    }
    return "Som";
}

int effectForCue(Devices::CueKind kind) {
    using K = Devices::CueKind;
    switch (kind) {
    case K::Impact: return 1;
    case K::Creature: return 2;
    case K::Television: return 3;
    case K::Amplifier: return 2;
    case K::Microphone: return 2;
    case K::Door: return 1;
    case K::Voice: return 0;
    case K::Footstep: return 1;
    case K::Breath: return 0;
    }
    return 0;
}

const char* clipForCue(Devices::CueKind kind) {
    using K = Devices::CueKind;
    switch (kind) {
    case K::Microphone: return "feedback_squeal";
    case K::Breath: return "breath_calm";
    case K::Creature: return "breath_creature";
    case K::Television: return "tv_static_whine";
    case K::Footstep: return "step_wood";
    case K::Impact: return "field_impact_wood";
    case K::Door: return "field_locked";
    case K::Amplifier: return "feedback_squeal";
    default: return nullptr;
    }
}

const std::array<Devices::ChannelInfo, Devices::channelCount> channels{{
    {"Canal 2 · Música", "CH 02", "Noite musical", true},
    {"Canal 5 · Intervalo", "CH 05", "Intervalo", true},
    {"Sem sinal", "SEM SINAL", "", false},
}};


struct TvData {
    bool on = true;
    bool plugged = true;
    int channel = 0;
    int volume = 0;
    int whistle = 0;
    int whineLoop = 0;
    int programLoop = 0;
};

struct AmpData {
    bool on = false;
    bool plugged = true;
    bool carried = false;
    bool mic = true;
    int distanceCm = 135;
    std::array<int, Devices::dialCount> dials{40, 55, 50, 50, 60};
    float feedback = 0.f;
    bool feedbackActive = false;
    int feedbackLoop = 0;
};

struct RecorderData {
    bool carried = false;
    bool recording = false;
    bool playing = false;
    bool looping = false;
    int rateIndex = 0;
    double tapeTime = 0.0;
    double recordedAt = 0.0;
    Devices::Tape tape;
    std::vector<Devices::Tape> archive;
    int selectedArchive = -1;
    int inTransport = -1; // Fita de arquivo no transporte; -1 para gravação nova.
    float recordedFeedback = 0.f;
    bool recordedFeedbackActive = false;
    std::size_t playbackCursor = 0;
    double playbackFiredTime = -1.0;
    glm::vec3 lastPlayerPos{};
    bool hasLastPlayer = false;
    Acoustics::Field field; // O que chega ao microfone.
};

struct Item : DevicePlacement {
    bool portable = false;
    bool moved = false;       // O jogador tirou do lugar; a posição passa a vir do save.
    bool legacyPlace = false; // Lido de save sem "movido".
    TvData tv;
    AmpData amp;
    RecorderData recorder;

    bool carried() const { return amp.carried || recorder.carried; }

    void collectLoops(std::vector<int>& out) {
        if (tv.whineLoop != 0) { out.push_back(tv.whineLoop); tv.whineLoop = 0; }
        if (tv.programLoop != 0) { out.push_back(tv.programLoop); tv.programLoop = 0; }
        if (amp.feedbackLoop != 0) { out.push_back(amp.feedbackLoop); amp.feedbackLoop = 0; }
    }
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool readBool(const nlohmann::json& j, const char* key) {
    require(j.contains(key) && j.at(key).is_boolean(), "aparelhos: booleano ausente");
    return j.at(key).get<bool>();
}

int readInt(const nlohmann::json& j, const char* key, int low, int high) {
    require(j.contains(key) && j.at(key).is_number_integer(), "aparelhos: inteiro ausente");
    const long long value = j.at(key).get<long long>();
    require(value >= low && value <= high, "aparelhos: inteiro fora dos limites");
    return int(value);
}

double readNumber(const nlohmann::json& j, const char* key, double low, double high) {
    require(j.contains(key) && j.at(key).is_number(), "aparelhos: número ausente");
    const double value = j.at(key).get<double>();
    require(std::isfinite(value) && value >= low && value <= high, "aparelhos: número fora dos limites");
    return value;
}

struct DeviceSpace {
    const OriginFrame& origin;
    const HeightGrid* grid;

    glm::vec3 position(const nlohmann::json& object) const {
        const auto p = object.find("posicao");
        require(p != object.end() && snapshot::savedPoint(*p,grid), "aparelhos: posição inválida");
        return snapshot::readPoint(origin,*p);
    }
};

// Saves sem "movido" guardavam o centro aproximado do aparelho e não diziam se ele saiu do lugar.
void loadPlace(const nlohmann::json& j, Item& item, bool carried, const DeviceSpace& space) {
    item.position = space.position(j);
    if (j.contains("yaw")) item.yaw = float(readNumber(j, "yaw", -360000.0, 360000.0));
    item.legacyPlace = !j.contains("movido");
    item.moved = carried || (!item.legacyPlace && readBool(j, "movido"));
}

void loadTvFields(const nlohmann::json& tv, Item& item, const DeviceSpace&) {
    item.tv.on = readBool(tv, "ligada");
    item.tv.plugged = readBool(tv, "tomada");
    item.tv.channel = readInt(tv, "canal", 0, Devices::channelCount - 1);
    item.tv.volume = readInt(tv, "volume", 0, 100);
    item.tv.whistle = readInt(tv, "apito", 0, 100);
}

void loadAmpFields(const nlohmann::json& amp, Item& item, const DeviceSpace& space) {
    item.amp.on = readBool(amp, "ligada");
    item.amp.plugged = readBool(amp, "tomada");
    item.amp.carried = readBool(amp, "emMaos");
    loadPlace(amp, item, item.amp.carried, space);
    item.amp.mic = readBool(amp, "microfone");
    item.amp.distanceCm = readInt(amp, "distanciaCm", 6, 150);
    require(amp.contains("dials") && amp.at("dials").is_array() && amp.at("dials").size() == Devices::dialCount,
            "aparelhos: dials inválidos");
    for (int i = 0; i < Devices::dialCount; ++i) {
        require(amp.at("dials")[i].is_number_integer(), "aparelhos: dial não inteiro");
        const long long value = amp.at("dials")[i].get<long long>();
        require(value >= 0 && value <= 100, "aparelhos: dial fora dos limites");
        item.amp.dials[std::size_t(i)] = int(value);
    }
    item.amp.feedback = float(readNumber(amp, "feedback", 0.0, 1.0));
    item.amp.feedbackActive = readBool(amp, "feedbackAtivo");
}

Devices::Tape readTape(const nlohmann::json& j, const DeviceSpace& space) {
    require(j.is_object(), "aparelhos: fita inválida");
    Devices::Tape tape;
    tape.duration = readNumber(j, "duracao", 0.0, Devices::maxTapeSeconds);
    tape.recordedAt = readNumber(j, "registro", 0.0, 1.0e9);
    require(j.contains("sons") && j.at("sons").is_array() && j.at("sons").size() <= std::size_t(Devices::maxTapeCues),
            "aparelhos: sons da fita fora dos limites");
    for (const auto& c : j.at("sons")) {
        require(c.is_object(), "aparelhos: som inválido");
        Devices::Cue cue;
        cue.time = readNumber(c, "tempo", 0.0, Devices::maxTapeSeconds);
        cue.kind = Devices::CueKind(readInt(c, "tipo", 0, 8));
        cue.position = space.position(c);
        cue.strength = float(readNumber(c, "forca", 0.0, 1.0));
        require(c.contains("rotulo") && c.at("rotulo").is_string() && c.at("rotulo").get_ref<const std::string&>().size() <= 48,
                "aparelhos: rótulo inválido");
        cue.label = c.at("rotulo").get<std::string>();
        tape.cues.push_back(std::move(cue));
    }
    if (!tape.cues.empty()) {
        const double last = std::max_element(tape.cues.begin(), tape.cues.end(),
            [](const Devices::Cue& a, const Devices::Cue& b) { return a.time < b.time; })->time;
        tape.duration = std::max(tape.duration, last);
    }
    return tape;
}

nlohmann::json writeTape(const Devices::Tape& tape, const OriginFrame& origin) {
    nlohmann::json j;
    j["duracao"] = tape.duration;
    j["registro"] = tape.recordedAt;
    auto cues = nlohmann::json::array();
    for (const auto& cue : tape.cues) {
        nlohmann::json c;
        c["tempo"] = cue.time;
        c["tipo"] = int(cue.kind);
        c["posicao"] = snapshot::writePoint(origin,cue.position);
        c["forca"] = cue.strength;
        c["rotulo"] = cue.label.substr(0, 48);
        cues.push_back(std::move(c));
    }
    j["sons"] = std::move(cues);
    return j;
}

void loadRecorderFields(const nlohmann::json& rec, Item& item, const DeviceSpace& space) {
    item.recorder.carried = readBool(rec, "emMaos");
    loadPlace(rec, item, item.recorder.carried, space);
    item.recorder.recording = readBool(rec, "gravando");
    item.recorder.playing = readBool(rec, "reproduzindo");
    require(!(item.recorder.recording && item.recorder.playing), "aparelhos: transporte incompatível");
    item.recorder.looping = readBool(rec, "repetindo");
    item.recorder.rateIndex = readInt(rec, "velocidade", 0, 3);
    item.recorder.tapeTime = readNumber(rec, "tempo", 0.0, Devices::maxTapeSeconds);
    item.recorder.recordedAt = readNumber(rec, "registro", 0.0, 1.0e9);
    require(rec.contains("fita"), "aparelhos: fita ausente");
    item.recorder.tape = readTape(rec.at("fita"), space);
    require(rec.contains("arquivo") && rec.at("arquivo").is_array() &&
            rec.at("arquivo").size() <= std::size_t(Devices::maxArchive), "aparelhos: arquivo inválido");
    item.recorder.archive.clear();
    for (const auto& entry : rec.at("arquivo")) item.recorder.archive.push_back(readTape(entry, space));
    item.recorder.selectedArchive = readInt(rec, "selecionada", -1, int(item.recorder.archive.size()) - 1);
    require(!item.recorder.recording || item.recorder.tapeTime <= item.recorder.tape.duration + 1e-6,
            "aparelhos: gravação inconsistente");
    require(!item.recorder.playing || !item.recorder.tape.cues.empty(), "aparelhos: reprodução sem fita");
}

nlohmann::json saveItem(const Item& item, const OriginFrame& origin) {
    nlohmann::json j;
    j["id"] = item.id;
    j["tipo"] = kindKey(item.kind);
    if (item.kind != DeviceKind::Television) {
        j["posicao"] = snapshot::writePoint(origin,item.position);
        j["yaw"] = item.yaw;
        j["movido"] = item.moved;
    }
    switch (item.kind) {
    case DeviceKind::Television:
        j["ligada"] = item.tv.on;
        j["tomada"] = item.tv.plugged;
        j["canal"] = item.tv.channel;
        j["volume"] = item.tv.volume;
        j["apito"] = item.tv.whistle;
        break;
    case DeviceKind::Amplifier:
        j["ligada"] = item.amp.on;
        j["tomada"] = item.amp.plugged;
        j["emMaos"] = item.amp.carried;
        j["microfone"] = item.amp.mic;
        j["distanciaCm"] = item.amp.distanceCm;
        j["dials"] = item.amp.dials;
        j["feedback"] = item.amp.feedback;
        j["feedbackAtivo"] = item.amp.feedbackActive;
        break;
    case DeviceKind::Recorder:
        j["portatil"] = item.portable;
        j["emMaos"] = item.recorder.carried;
        j["gravando"] = item.recorder.recording;
        j["reproduzindo"] = item.recorder.playing;
        j["repetindo"] = item.recorder.looping;
        j["velocidade"] = item.recorder.rateIndex;
        j["tempo"] = item.recorder.tapeTime;
        j["registro"] = item.recorder.recordedAt;
        j["selecionada"] = item.recorder.selectedArchive;
        j["fita"] = writeTape(item.recorder.tape, origin);
        {
            auto archive = nlohmann::json::array();
            for (const auto& tape : item.recorder.archive) archive.push_back(writeTape(tape, origin));
            j["arquivo"] = std::move(archive);
        }
        break;
    }
    return j;
}

} // namespace

DeviceKind deviceKind(std::string_view name) {
    if (name == "tv") return DeviceKind::Television;
    if (name == "amplificador") return DeviceKind::Amplifier;
    if (name == "gravador") return DeviceKind::Recorder;
    throw std::runtime_error("aparelhos: tipo de aparelho inválido");
}

struct Devices::State {
    std::vector<Item> items;
    std::vector<int> orphanLoops;
    bool mains = true;

    std::string selectedTvId;
    std::string selectedAmpId;
    std::string selectedRecorderId;

    bool panelOpen = false;
    bool alone = false; // O painel é de um aparelho só.
    int tab = 0;
    const Acoustics* acoustics = nullptr;
    bool inCab = true;
    bool notebook = false;
    bool help = false;
    double uiTime = 0.0;
    std::string pendingUi;
    float pendingUiLevel = .3f;
    std::string message;
    double messageHold = 0.0;
    float feedback = 0.f;

    Item* find(std::string_view id) {
        for (auto& item : items) if (item.id == id) return &item;
        return nullptr;
    }
    const Item* find(std::string_view id) const {
        for (const auto& item : items) if (item.id == id) return &item;
        return nullptr;
    }
    Item* find(std::string_view id, DeviceKind kind) {
        if (Item* item = find(id); item && item->kind == kind) return item;
        return nullptr;
    }
    const Item* find(std::string_view id, DeviceKind kind) const {
        if (const Item* item = find(id); item && item->kind == kind) return item;
        return nullptr;
    }
    Item* first(DeviceKind kind) {
        for (auto& item : items) if (item.kind == kind) return &item;
        return nullptr;
    }
    std::string& selectionRef(DeviceKind kind) {
        switch (kind) {
        case DeviceKind::Television: return selectedTvId;
        case DeviceKind::Amplifier: return selectedAmpId;
        case DeviceKind::Recorder: return selectedRecorderId;
        }
        return selectedTvId;
    }
    void ensureSelections() {
        for (DeviceKind kind : {DeviceKind::Television, DeviceKind::Amplifier, DeviceKind::Recorder}) {
            std::string& sel = selectionRef(kind);
            if (!sel.empty() && find(sel, kind)) continue;
            const Item* candidate = first(kind);
            sel = candidate ? candidate->id : std::string{};
        }
    }
    Item* selected(DeviceKind kind) {
        const std::string& sel = selectionRef(kind);
        if (!sel.empty()) {
            if (Item* item = find(sel, kind)) return item;
        }
        return first(kind);
    }
    bool tvPowered(const Item& item) const {
        return item.kind == DeviceKind::Television && item.tv.on && item.tv.plugged && mains;
    }
    bool ampPowered(const Item& item) const {
        return item.kind == DeviceKind::Amplifier && item.amp.on && item.amp.plugged && mains;
    }
    void setMessage(std::string text, double hold) {
        message = std::move(text);
        messageHold = hold;
    }
    void flushOrphans(Audio& audio) {
        for (int handle : orphanLoops) if (handle != 0) audio.stopLoop(handle);
        orphanLoops.clear();
    }
    // Quanto do som chega ao microfone.
    float reach(Acoustics::Field& field, glm::vec3 microphone, glm::vec3 source) const {
        if (!acoustics) return 1.f;
        if (!field.complete || field.revision != acoustics->revision() || glm::distance(field.origin, microphone) > .25f) {
            acoustics->start(field, microphone, recorderRange);
            acoustics->expand(field, std::numeric_limits<int>::max());
        }
        return acoustics->hear(field, microphone, source).gain;
    }
    bool recordOn(Item& item, CueKind kind, glm::vec3 position, float strength, const char* label) {
        auto& rec = item.recorder;
        if (!rec.recording || rec.tape.cues.size() >= std::size_t(maxTapeCues)) return false;
        if (!finite3(position) || !std::isfinite(strength) || strength <= 0.f) return false;
        const glm::vec3 microphone = centerOf(item);
        const float distance = glm::length(position - microphone);
        if (distance > cueRange(kind)) return false;
        const float attenuated = clamp01(strength) * reach(rec.field, microphone, position) / (1.f + .18f * distance);
        if (attenuated < .06f) return false;
        if (rec.tape.cues.size() >= std::size_t(maxTapeCues)) return false;
        Cue cue;
        cue.time = rec.tapeTime;
        cue.kind = kind;
        cue.position = position;
        cue.strength = attenuated;
        cue.label = clipLabel(label ? label : cueName(kind));
        rec.tape.cues.push_back(std::move(cue));
        rec.tape.duration = std::max(rec.tape.duration, rec.tapeTime);
        return true;
    }
};

Devices::Devices() : state_(std::make_unique<State>()) {}
Devices::~Devices() = default;
Devices::Devices(Devices&&) noexcept = default;
Devices& Devices::operator=(Devices&&) noexcept = default;

void Devices::queueUi(const char* clip, float level) {
    state_->pendingUi = clip ? clip : "";
    state_->pendingUiLevel = level;
}

void Devices::stopAudio(Audio& audio) {
    state_->flushOrphans(audio);
    for (auto& item : state_->items) {
        if (item.tv.whineLoop != 0) audio.stopLoop(item.tv.whineLoop);
        if (item.tv.programLoop != 0) audio.stopLoop(item.tv.programLoop);
        if (item.amp.feedbackLoop != 0) audio.stopLoop(item.amp.feedbackLoop);
        item.tv.whineLoop = 0;
        item.tv.programLoop = 0;
        item.amp.feedbackLoop = 0;
    }
}

void Devices::translate(glm::vec3 d) {
    for (auto& item : state_->items) {
        item.position += d;
        auto& rec = item.recorder;
        if (rec.hasLastPlayer) rec.lastPlayerPos += d;
        rec.field.translate(d);
        for (auto& cue : rec.tape.cues) cue.position += d;
        for (auto& tape : rec.archive)
            for (auto& cue : tape.cues) cue.position += d;
    }
}

void Devices::setDevices(const std::vector<DevicePlacement>& placements, bool includePortableRecorder, const OriginFrame& origin, const HeightGrid* grid) {
    std::unordered_set<std::string> seen;
    seen.reserve(placements.size() + 1);
    for (const auto& p : placements) {
        if (p.id.empty()) throw std::invalid_argument("aparelhos: identificador vazio");
        if (!seen.insert(p.id).second)
            throw std::invalid_argument("aparelhos: identificador duplicado: " + p.id);
        if (!snapshot::worldPoint(origin.toGlobal(LocalPoint{p.position}).value,grid))
            throw std::invalid_argument("aparelhos: posição inválida para " + p.id);
        if (!std::isfinite(p.yaw))
            throw std::invalid_argument("aparelhos: rotação inválida para " + p.id);
        if (!positiveScale3(p.scale) || p.scale.x > 1000.f || p.scale.y > 1000.f || p.scale.z > 1000.f)
            throw std::invalid_argument("aparelhos: escala inválida para " + p.id);
    }

    std::vector<Item> next;
    next.reserve(placements.size() + (includePortableRecorder ? 1 : 0));
    std::unordered_set<std::string> reused;
    reused.reserve(placements.size() + 1);

    for (const auto& p : placements) {
        Item item;
        if (Item* existing = state_->find(p.id, p.kind)) {
            item = std::move(*existing);
            reused.insert(p.id);
        } else {
            item.id = p.id;
            item.kind = p.kind;
            item.portable = (p.id == Devices::portable && p.kind == DeviceKind::Recorder);
            item.recorder.carried = item.portable;
        }
        if (!item.moved) {
            item.position = p.position;
            item.yaw = p.yaw;
        }
        item.scale = p.scale;
        next.push_back(std::move(item));
    }

    if (includePortableRecorder && !seen.contains(Devices::portable)) {
        Item rec;
        if (Item* existing = state_->find(Devices::portable, DeviceKind::Recorder)) {
            rec = std::move(*existing);
            reused.insert(Devices::portable);
        } else {
            rec.id = Devices::portable;
            rec.kind = DeviceKind::Recorder;
            rec.portable = true;
            rec.recorder.carried = true;
        }
        next.push_back(std::move(rec));
    }

    for (auto& oldItem : state_->items) {
        if (!reused.contains(oldItem.id)) oldItem.collectLoops(state_->orphanLoops);
    }
    state_->items = std::move(next);
    state_->ensureSelections();
}

std::size_t Devices::deviceCount(DeviceKind kind) const {
    return std::size_t(std::count_if(state_->items.begin(), state_->items.end(),
        [kind](const Item& item) { return item.kind == kind; }));
}

std::string_view Devices::find(DeviceKind kind, const std::function<bool(glm::vec3)>& test) const {
    for (const auto& item : state_->items)
        // Portátil sem lugar próprio está guardado com o jogador, fora do cenário.
        if (item.kind == kind && !item.carried() && (!item.portable || item.moved) && test(centerOf(item)))
            return item.id;
    return {};
}

std::string_view Devices::carried(DeviceKind kind) const {
    for (const auto& item : state_->items)
        if (item.kind == kind && item.carried()) return item.id;
    return {};
}

glm::vec3 Devices::center(std::string_view id) const {
    const Item* item = state_->find(id);
    return item ? centerOf(*item) : glm::vec3{};
}

void Devices::placed(const std::function<void(const DevicePlacement&, bool carried)>& visit) const {
    for (const auto& item : state_->items)
        if (!item.portable) visit(item, item.carried());
}

void Devices::select(std::string_view id) {
    Item* item = state_->find(id);
    if (!item) return;
    state_->selectionRef(item->kind) = item->id;
    state_->tab = tabForKind(item->kind);
}

void Devices::openPanelFor(std::string_view id, bool alone) {
    if (!state_->find(id)) return;
    select(id);
    state_->alone = alone;
    state_->panelOpen = true;
}

bool Devices::on(std::string_view id) const {
    const Item* item = state_->find(id);
    if (!item) return false;
    if (item->kind == DeviceKind::Television) return item->tv.on;
    if (item->kind == DeviceKind::Amplifier) return item->amp.on;
    return item->recorder.recording || item->recorder.playing;
}
bool Devices::plugged(std::string_view id) const {
    const Item* item = state_->find(id);
    if (!item) return false;
    return item->kind == DeviceKind::Television ? item->tv.plugged : item->kind != DeviceKind::Amplifier || item->amp.plugged;
}
bool Devices::setOn(std::string_view id, bool on) {
    Item* item = state_->find(id);
    if (!item || item->kind == DeviceKind::Recorder) return false;
    (item->kind == DeviceKind::Television ? item->tv.on : item->amp.on) = on;
    return true;
}
bool Devices::take(std::string_view id) {
    Item* item = state_->find(id);
    if (!item || item->kind == DeviceKind::Television) return false;
    if (std::ranges::any_of(state_->items, [&](const Item& one) { return &one != item && one.carried(); })) return false;
    (item->kind == DeviceKind::Amplifier ? item->amp.carried : item->recorder.carried) = true;
    item->moved = true;
    select(id);
    return true;
}
void Devices::put(std::string_view id, glm::vec3 base) {
    Item* item = state_->find(id);
    if (!item) return;
    item->position = base;
    item->moved = true;
    item->amp.carried = item->recorder.carried = false;
}
glm::vec3 Devices::base(std::string_view id) const {
    const Item* item = state_->find(id);
    return item ? item->position : glm::vec3{};
}
std::string_view Devices::tape(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Recorder);
    if (!item) return {};
    const auto& rec = item->recorder;
    return rec.recording ? "gravando" : !rec.playing ? "parada" : rec.looping ? "repetindo" : "tocando";
}
std::size_t Devices::archived(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Recorder);
    return item ? item->recorder.archive.size() : 0;
}

void Devices::setMains(bool powered) { state_->mains = powered; }

void Devices::televisionScreens(std::vector<tv::Screen>& out) const {
    out.clear();
    for (const auto& item : state_->items)
        if (item.kind == DeviceKind::Television)
            out.push_back(tv::screen(item.position, item.yaw, item.scale, item.tv.channel, state_->tvPowered(item)));
}
bool Devices::ampOn(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.on : false;
}
bool Devices::ampPlugged(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.plugged : false;
}
bool Devices::setAmpOn(std::string_view id, bool on) {
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->amp.on = on;
    return true;
}
bool Devices::setAmpCarried(std::string_view id, bool carried) {
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    if (carried) {
        const std::string_view held = this->carried(DeviceKind::Amplifier);
        if (!held.empty() && held != id) return false;
        item->moved = true;
        state_->selectedAmpId = item->id;
    }
    item->amp.carried = carried;
    return true;
}
bool Devices::placeAmplifier(std::string_view id, glm::vec3 base) {
    if (!finite3(base)) return false;
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->position = base;
    item->moved = true;
    item->amp.carried = false;
    return true;
}
void Devices::liveAmplifiers(std::vector<glm::vec3>& out) const {
    out.clear();
    for (const auto& item : state_->items)
        if (item.kind == DeviceKind::Amplifier && state_->ampPowered(item) && !item.amp.carried)
            out.push_back(centerOf(item));
}

bool Devices::recorderPlaced() const {
    const Item* item = state_->find(Devices::portable, DeviceKind::Recorder);
    return item && item->moved && !item->recorder.carried;
}
void Devices::setRecorderCarried(bool carried) {
    Item* item = state_->find(Devices::portable, DeviceKind::Recorder);
    if (!item) return;
    item->recorder.carried = carried;
    item->moved = false;
}

bool Devices::startRecording() {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return false;
    auto& rec = item->recorder;
    if (rec.tape.cues.size() >= std::size_t(maxTapeCues)) {
        queueUi("ui_denied", .3f);
        return false;
    }
    if (!rec.tape.cues.empty()) {
        if (rec.archive.size() < std::size_t(maxArchive)) {
            rec.archive.push_back(rec.tape);
        } else {
            state_->setMessage("Arquivo cheio; a fita atual não pôde ser preservada.", 4.0);
            queueUi("ui_denied", .3f);
            return false;
        }
    }
    rec.tape = Tape{};
    rec.tape.recordedAt = rec.recordedAt;
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.playing = false;
    rec.recording = true;
    rec.inTransport = -1;
    state_->setMessage("Gravando na fita.", 2.0);
    queueUi("tape_record", .55f);
    return true;
}

bool Devices::startPlayback(bool repeat) {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return false;
    auto& rec = item->recorder;
    if (rec.tape.cues.empty() || rec.tape.duration <= 0.0) {
        state_->setMessage("A fita está vazia.", 2.5);
        queueUi("ui_denied", .3f);
        return false;
    }
    rec.recording = false;
    rec.playing = true;
    rec.looping = repeat;
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.playbackFiredTime = -1.0;
    state_->setMessage(repeat ? "Repetindo a fita." : "Reproduzindo a fita.", 2.0);
    queueUi(repeat ? "tape_repeat" : "tape_play", .5f);
    return true;
}

bool Devices::toggleRepeat() {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return false;
    auto& rec = item->recorder;
    if (rec.tape.cues.empty()) {
        queueUi("ui_denied", .3f);
        return false;
    }
    if (rec.playing) {
        rec.looping = !rec.looping;
        queueUi(rec.looping ? "tape_repeat" : "tape_play", .5f);
        return true;
    }
    return startPlayback(true);
}

void Devices::stopTransport() {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return;
    auto& rec = item->recorder;
    rec.recording = false;
    rec.playing = false;
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.recordedFeedback = 0.f;
    rec.recordedFeedbackActive = false;
    state_->setMessage("Transporte parado.", 2.0);
    queueUi("tape_stop", .5f);
}

bool Devices::archiveCurrentTape() {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return false;
    auto& rec = item->recorder;
    if (rec.tape.cues.empty()) {
        state_->setMessage("Nada para arquivar: a fita está vazia.", 2.5);
        queueUi("ui_denied", .3f);
        return false;
    }
    if (rec.archive.size() >= std::size_t(maxArchive)) {
        state_->setMessage("Arquivo cheio.", 2.5);
        queueUi("ui_denied", .3f);
        return false;
    }
    rec.archive.push_back(rec.tape);
    rec.selectedArchive = int(rec.archive.size()) - 1;
    rec.inTransport = int(rec.archive.size()) - 1;
    state_->setMessage("Cópia da fita arquivada.", 2.5);
    queueUi("tape_archive", .5f);
    return true;
}

bool Devices::loadArchiveTape(int index) {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item || index < 0 || index >= int(item->recorder.archive.size())) {
        queueUi("ui_denied", .3f);
        return false;
    }
    auto& rec = item->recorder;
    rec.tape = rec.archive[std::size_t(index)];
    rec.recording = false;
    rec.playing = false;
    rec.inTransport = index;
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.recordedFeedback = 0.f;
    rec.recordedFeedbackActive = false;
    state_->setMessage("Fita do arquivo carregada para escuta.", 2.5);
    return true;
}

std::vector<Devices::ArchivedTape> Devices::archivedTapes() {
    std::vector<ArchivedTape> tapes;
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return tapes;
    tapes.reserve(item->recorder.archive.size());
    for (const auto& tape : item->recorder.archive)
        tapes.push_back({tape.duration, tape.recordedAt});
    return tapes;
}

int Devices::tapeInTransport(bool& playing, double& time) {
    playing = false;
    time = 0.0;
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item) return -2;
    playing = item->recorder.playing;
    time = item->recorder.tapeTime;
    return item->recorder.inTransport;
}

bool Devices::recordEvent(CueKind kind, glm::vec3 position, float strength, const char* label) {
    bool recorded = false;
    for (auto& item : state_->items) {
        if (item.kind != DeviceKind::Recorder) continue;
        if (state_->recordOn(item, kind, position, strength, label)) recorded = true;
    }
    return recorded;
}

float Devices::feedback() const { return state_->feedback; }

void Devices::advance(const Acoustics& acoustics, const View& view, double elapsed, Audio& audio, float dt, bool mains) {
    float& feedback = state_->feedback;
    feedback = 0.f;
    if (!(dt > 0.f) || !std::isfinite(dt)) dt = 0.f;
    dt = std::min(dt, .25f);
    state_->mains = mains;
    state_->acoustics = &acoustics;
    state_->uiTime += dt;
    if (state_->messageHold > 0.0) state_->messageHold = std::max(0.0, state_->messageHold - dt);
    state_->flushOrphans(audio);

    if (!state_->pendingUi.empty()) {
        audio.ui(state_->pendingUi, state_->pendingUiLevel);
        state_->pendingUi.clear();
        state_->pendingUiLevel = .3f;
    }

    auto syncLoop = [&](int& id, const char* clip, float level, const glm::vec3& position, float pitch = 1.f) {
        if (!(level > 0.f)) {
            if (id != 0) audio.stopLoop(id);
            id = 0;
            return false;
        }
        if (id != 0 && audio.setLoop(id, level, pitch, position)) return true;
        id = audio.loop(clip, position, true);
        if (id != 0) {
            if (audio.setLoop(id, level, pitch, position)) return true;
            audio.stopLoop(id);
            id = 0;
        }
        return false;
    };
    auto stopLoop = [&](int& id) {
        if (id != 0) audio.stopLoop(id);
        id = 0;
    };

    const glm::vec3 foot = view.eye - glm::vec3{0.f, 1.45f, 0.f};
    for (auto& item : state_->items) {
        if (item.kind == DeviceKind::Television) {
            if (state_->tvPowered(item)) {
                const glm::vec3 source = centerOf(item);
                const bool program = channels[item.tv.channel].program;
                const float whistle = .16f * float(item.tv.whistle) / 100.f;
                syncLoop(item.tv.whineLoop, "tv_static_whine", whistle, source);
                if (program) {
                    const float pitch = item.tv.channel == 0 ? 1.f : 1.24f;
                    syncLoop(item.tv.programLoop, "radio_static",
                             .54f * float(item.tv.volume) / 100.f, source, pitch);
                } else {
                    stopLoop(item.tv.programLoop);
                }
            } else {
                stopLoop(item.tv.whineLoop);
                stopLoop(item.tv.programLoop);
            }
            continue;
        }

        if (item.kind == DeviceKind::Amplifier) {
            if (item.amp.carried) {
                item.position = foot + glm::vec3{view.forward.x, 0.f, view.forward.z} * .22f;
            }
            // Sem tomada, sem rede ou nas mãos, a caixa desliga e precisa ser religada.
            if (item.amp.carried || !state_->ampPowered(item)) item.amp.on = false;
            if (item.amp.on && item.amp.mic) {
                const float gain = item.amp.dials[0] / 100.f;
                const float mic = item.amp.dials[1] / 100.f;
                const float bass = item.amp.dials[2] / 100.f;
                const float treble = item.amp.dials[3] / 100.f;
                const float master = item.amp.dials[4] / 100.f;
                const float distance = item.amp.distanceCm / 100.f;
                const float raw = 3.8f * gain * mic * master * (0.72f + 0.28f * treble) *
                                  (1.f - 0.12f * bass) / (1.f + (distance / 0.47f) * (distance / 0.47f));
                const float threshold = item.amp.feedbackActive ? 0.86f : 1.f;
                item.amp.feedbackActive = raw >= threshold;
                item.amp.feedback = follow(item.amp.feedback, item.amp.feedbackActive ? 1.f : 0.f,
                                           item.amp.feedbackActive ? 12.f : 6.f, dt);
            } else {
                item.amp.feedbackActive = false;
                item.amp.feedback = follow(item.amp.feedback, 0.f, 6.f, dt);
            }
            if (item.amp.feedbackActive) {
                syncLoop(item.amp.feedbackLoop, "feedback_squeal", .24f, centerOf(item));
            } else {
                stopLoop(item.amp.feedbackLoop);
            }
            continue;
        }

        // Gravador.
        auto& rec = item.recorder;
        rec.recordedAt = elapsed;
        if (rec.carried) {
            item.position = foot + glm::vec3{view.forward.x, 0.f, view.forward.z} * .22f;
        }
        if (rec.recording) {
            if (rec.hasLastPlayer) {
                const glm::vec3 delta = foot - rec.lastPlayerPos;
                if (glm::length(glm::vec2(delta.x, delta.z)) > .42f) {
                    state_->recordOn(item, CueKind::Footstep, foot, .55f, "Passos");
                    rec.lastPlayerPos = foot;
                }
            } else {
                rec.lastPlayerPos = foot;
                rec.hasLastPlayer = true;
            }
            rec.tapeTime += dt;
            rec.tape.duration = std::max(rec.tape.duration, rec.tapeTime);
            if (rec.tapeTime >= maxTapeSeconds || rec.tape.cues.size() >= std::size_t(maxTapeCues)) {
                rec.recording = false;
                state_->setMessage("Limite da fita atingido; gravação encerrada.", 3.0);
            }
        } else {
            rec.hasLastPlayer = false;
        }

        rec.recordedFeedback = 0.f;
        rec.recordedFeedbackActive = false;
        if (rec.playing && !rec.tape.cues.empty()) {
            const double speed = double(transportRates[rec.rateIndex]);
            rec.tapeTime += double(dt) * speed;
            const double duration = std::max(rec.tape.duration, minTapeSeconds);
            if (rec.tapeTime >= duration) {
                if (rec.looping) {
                    rec.tapeTime = std::fmod(rec.tapeTime, duration);
                    rec.playbackCursor = 0;
                } else {
                    rec.tapeTime = duration;
                    rec.playing = false;
                }
            }
            while (rec.playbackCursor < rec.tape.cues.size() &&
                   rec.tape.cues[rec.playbackCursor].time <= rec.tapeTime) {
                const Cue& cue = rec.tape.cues[rec.playbackCursor++];
                const glm::vec3 source = centerOf(item);
                const float listenDistance = glm::length(view.eye - source);
                const float attenuation = 1.f / (1.f + .18f * listenDistance);
                const float level = clamp01(cue.strength * attenuation);
                if (level > .01f) {
                    if (cue.kind == CueKind::Microphone) {
                        rec.recordedFeedback = std::max(rec.recordedFeedback, level);
                        rec.recordedFeedbackActive = true;
                    }
                    if (const char* clip = clipForCue(cue.kind)) {
                        if (!audio.play(clip, source, level, 1.f))
                            audio.effect(effectForCue(cue.kind), source);
                    } else {
                        audio.effect(effectForCue(cue.kind), source);
                    }
                }
            }
        }
        if (rec.recordedFeedbackActive) {
            feedback = std::max(feedback, rec.recordedFeedback);
        }
    }

    for (const auto& item : state_->items)
        if (state_->tvPowered(item) && item.tv.volume > 0 && channels[item.tv.channel].program)
            recordEvent(CueKind::Television, centerOf(item), .35f + .5f * float(item.tv.volume) / 100.f, "TV");

    if (state_->panelOpen && (state_->inCab || state_->notebook || state_->help)) {
        state_->panelOpen = false;
    }
    if (state_->messageHold <= 0.0) state_->message.clear();
}

void Devices::setContext(bool inCab, bool notebook, bool help) {
    state_->inCab = inCab;
    state_->notebook = notebook;
    state_->help = help;
    if (inCab || notebook || help) state_->panelOpen = false;
}

bool Devices::windowOpen() const { return state_->panelOpen; }
bool Devices::pointerOpen() const { return state_->panelOpen; }
void Devices::closePanel() { state_->panelOpen = false; }

const char* Devices::prompt() const {
    if (state_->panelOpen) return padHint("Painel de aparelhos aberto · Esc fecha · F4 alterna seção", "Painel de aparelhos aberto · {B} fecha");
    return "F3 Aparelhos · F4 alterna TV · Amplificador · Gravador";
}

const char* Devices::controlsHelp() const {
    return "F3 Aparelhos · F4 alterna TV · Amplificador · Gravador\n"
           "No gravador: 1 Gravar · 2 Reproduzir · 3 Repetir · 4 Parar · 5 Arquivar\n"
           "Fita: arquivo preserva cópia independente; Esq./Dir. seleciona o arquivo.";
}

bool Devices::key(int scancode) {
    const auto key = SDL_Scancode(scancode);
    if (state_->alone && (key == SDL_SCANCODE_F3 || key == SDL_SCANCODE_F4)) return false;
    if (key == SDL_SCANCODE_F3) {
        state_->panelOpen = !state_->panelOpen;
        return true;
    }
    if (key == SDL_SCANCODE_F4) {
        if (!state_->panelOpen) {
            state_->panelOpen = true;
            state_->tab = 0;
        } else state_->tab = (state_->tab + 1) % 3;
        return true;
    }
    if (!state_->panelOpen) return false;
    if (key == SDL_SCANCODE_ESCAPE) {
        state_->panelOpen = false;
        return true;
    }
    if (state_->tab == 2) {
        Item* item = state_->selected(DeviceKind::Recorder);
        if (!item) return false;
        auto& rec = item->recorder;
        switch (key) {
        case SDL_SCANCODE_1: startRecording(); return true;
        case SDL_SCANCODE_2: startPlayback(false); return true;
        case SDL_SCANCODE_3: toggleRepeat(); return true;
        case SDL_SCANCODE_4: stopTransport(); return true;
        case SDL_SCANCODE_5: archiveCurrentTape(); return true;
        case SDL_SCANCODE_LEFT:
            if (!rec.archive.empty()) {
                const int current = rec.selectedArchive < 0 ? int(rec.archive.size()) : rec.selectedArchive;
                rec.selectedArchive = std::max(0, current - 1);
            }
            return true;
        case SDL_SCANCODE_RIGHT:
            if (!rec.archive.empty()) {
                const int current = rec.selectedArchive < 0 ? -1 : rec.selectedArchive;
                rec.selectedArchive = std::min(int(rec.archive.size()) - 1, current + 1);
            }
            return true;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            if (rec.selectedArchive >= 0) {
                if (loadArchiveTape(rec.selectedArchive)) startPlayback(false);
            }
            return true;
        default: break;
        }
    }
    return false;
}

namespace {
// A atlas usa coordenadas em pixels a partir do canto superior esquerdo.
struct DeviceIllustration {
    ImDrawList& draw;
    ImVec2 origin;
    float scale, angle;
    ImVec2 point(float x, float y) const {
        const float c = std::cos(angle), s = std::sin(angle);
        x -= 282.f; y -= 221.f;
        return {origin.x + (282.f + x*c - y*s)*scale,
                origin.y + (221.f + x*s + y*c)*scale};
    }
    void image(float x, float y, float w, float h, float u, float v, float uw, float vh, float rotation = 0.f) const {
        const float c = std::cos(rotation), s = std::sin(rotation);
        auto corner = [&](float dx, float dy) { return point(x+w*.5f+dx*c-dy*s, y+h*.5f+dx*s+dy*c); };
        draw.AddImageQuad(art::devices, corner(-w*.5f,-h*.5f), corner(w*.5f,-h*.5f),
                          corner(w*.5f,h*.5f), corner(-w*.5f,h*.5f),
                          {u/1792.f,v/832.f}, {(u+uw)/1792.f,v/832.f},
                          {(u+uw)/1792.f,(v+vh)/832.f}, {u/1792.f,(v+vh)/832.f});
    }
    void rect(float x, float y, float w, float h, ImU32 color) const {
        draw.AddQuadFilled(point(x,y),point(x+w,y),point(x+w,y+h),point(x,y+h),color);
    }
    void text(float x, float y, float size, ImU32 color, const char* value, ImFont* font = nullptr) const {
        theme::ink(draw,font ? font : ImGui::GetFont(),size*scale,point(x,y),color,value);
    }
};
}

void Devices::draw() {
    if (!state_->panelOpen) return;
    state_->ensureSelections();
    const auto& viewport = *ImGui::GetMainViewport();
    const float k = theme::gameScale(viewport.WorkSize);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoMove;
    ImGui::SetNextWindowPos({viewport.WorkPos.x+28.f*k,viewport.WorkPos.y+24.f*k});
    ImGui::SetNextWindowSize({viewport.WorkSize.x-56.f*k,viewport.WorkSize.y-48.f*k});
    ImGui::PushStyleColor(ImGuiCol_WindowBg,ImGui::ColorConvertU32ToFloat4(IM_COL32(8,16,23,242)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{32.f*k,21.f*k});
    const bool visible = ImGui::Begin("Aparelhos###venn_devices",nullptr,flags);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (!visible) {
        ImGui::End();
        return;
    }

    constexpr ImVec4 muted = theme::textMuted, amber = theme::amber;
    constexpr const char* titles[] = {"Televisor","Amplificador","Gravador de campo"};
    theme::label(theme::mono,15.f*k,theme::amberInk,"APARELHOS   /   CAMPO");
    ImGui::SameLine(ImGui::GetWindowWidth()-150.f*k);
    if (ImGui::Button(padHint("Fechar [Esc]"))) state_->panelOpen = false;
    theme::label(theme::display,37.f*k,theme::ivoryInk,titles[state_->tab]);
    ImGui::Separator();

    if (!state_->alone) {
        if (ImGui::Button("TV")) state_->tab = 0;
        ImGui::SameLine();
        if (ImGui::Button("Amplificador")) state_->tab = 1;
        ImGui::SameLine();
        if (ImGui::Button("Gravador")) state_->tab = 2;
        ImGui::SameLine();
    }
    ImGui::TextColored(muted, "Rede: %s", state_->mains ? "ligada" : "desligada");

    const DeviceKind activeKind = kindForTab(state_->tab);
    const std::size_t count = deviceCount(activeKind);
    Item* active = state_->selected(activeKind);
    if (!active || count == 0) {
        ImGui::Separator();
        ImGui::TextColored(muted, "Nenhum aparelho deste tipo nesta casa.");
        ImGui::End();
        return;
    }

    if (count > 1 && !state_->alone) {
        std::string& sel = state_->selectionRef(activeKind);
        const std::string currentLabel = displayLabel(active->id, active->portable);
        if (ImGui::BeginCombo("Aparelho", currentLabel.c_str())) {
            for (const auto& candidate : state_->items) {
                if (candidate.kind != activeKind) continue;
                const bool chosen = candidate.id == sel;
                const std::string label = displayLabel(candidate.id, candidate.portable);
                if (ImGui::Selectable(label.c_str(), chosen)) {
                    sel = candidate.id;
                    active = state_->selected(activeKind);
                }
            }
            ImGui::EndCombo();
        }
    }

    if (!ImGui::BeginTable("##bancada",2,ImGuiTableFlags_SizingStretchSame)) {
        ImGui::End();
        return;
    }
    ImGui::TableNextColumn();
    if (state_->tab == 0) {
        const bool powered = state_->tvPowered(*active);
        const char* power = !active->tv.plugged ? "Sem tomada" : !state_->mains ? "Sem energia" :
                            active->tv.on ? "Ligado" : "Desligado";
        ImGui::Text("Estado: %s", power);
        bool on = active->tv.on;
        if (ImGui::Checkbox("Televisor ligado", &on)) active->tv.on = on;
        bool plugged = active->tv.plugged;
        if (ImGui::Checkbox("Tomada da TV", &plugged)) active->tv.plugged = plugged;
        theme::fieldHint("Desligar não equivale a puxar a tomada.");
        int volume = active->tv.volume;
        if (ImGui::SliderInt("Volume do programa", &volume, 0, 100, "%d%%")) active->tv.volume = volume;
        int whistle = active->tv.whistle;
        if (ImGui::SliderInt("Apito residual", &whistle, 0, 100, "%d%%")) active->tv.whistle = whistle;
        ImGui::TextColored(muted, "Programa e apito são níveis independentes.");
        ImGui::SeparatorText("Canais");
        for (int i = 0; i < channelCount; ++i)
            if (ImGui::RadioButton(channels[i].label, active->tv.channel == i)) active->tv.channel = i;
        ImGui::Text("Sinal: %s", channels[active->tv.channel].signal);
        if (channels[active->tv.channel].caption[0])
            ImGui::TextWrapped("%s", channels[active->tv.channel].caption);

        ImGui::TableNextColumn();
        const float w = ImGui::GetContentRegionAvail().x;
        const float scale = w / 564.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy({w, 442.f*scale});
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (art::devices) {
            DeviceIllustration a{*dl,p,scale,-2.f*3.14159265f/180.f};
            a.image(0,0,564,442,1190,35,564,442);
            a.rect(32,32,500,380,IM_COL32(8,16,23,255));
            if (powered) {
                // O sinal é gerado dinamicamente: não depende de uma textura de projeto.
                for (int line=0; line<76; ++line) {
                    const float v = std::sin(float(state_->uiTime*37.0 + line*1.7));
                    const int gray = 45 + int((v+1.f)*38.f);
                    a.rect(33,33+line*4.95f,498,2.5f,IM_COL32(gray,gray,gray,210));
                }
                char label[96];
                std::snprintf(label,sizeof(label),"%s   VOL %02d",channels[active->tv.channel].signal,active->tv.volume);
                a.text(79,69,22,theme::ivoryInk,label,theme::mono);
                if (channels[active->tv.channel].program)
                    a.text(100,317,26,theme::ivoryInk,channels[active->tv.channel].caption,theme::serif);
            }
        } else {
            dl->AddRectFilled(p,{p.x+w,p.y+442.f*scale},IM_COL32(12,15,16,255));
            dl->AddText({p.x+18.f,p.y+20.f},theme::ivoryInk,powered ? channels[active->tv.channel].signal : "TV DESLIGADA");
        }
    } else if (state_->tab == 1) {
        const char* status = !active->amp.plugged ? "Sem tomada" : !state_->mains ? "Sem energia" :
                             active->amp.carried ? "Em mãos" : active->amp.on ? "Caixa ligada" : "Caixa desligada";
        ImGui::Text("Estado: %s", status);
        bool on = active->amp.on;
        if (ImGui::Checkbox("Caixa ligada", &on)) active->amp.on = on;
        bool plugged = active->amp.plugged;
        if (ImGui::Checkbox("Tomada do amplificador", &plugged)) active->amp.plugged = plugged;
        bool carried = active->amp.carried;
        if (ImGui::Checkbox("Amplificador em mãos", &carried) && !setAmpCarried(active->id, carried))
            state_->setMessage("Apoie a outra caixa antes de pegar esta.", 2.5);
        bool mic = active->amp.mic;
        if (ImGui::Checkbox("Microfone conectado", &mic)) active->amp.mic = mic;
        int distance = active->amp.distanceCm;
        if (ImGui::SliderInt("Distância do microfone", &distance, 6, 150, "%d cm")) active->amp.distanceCm = distance;
        static constexpr const char* dialNames[dialCount] = {
            "Ganho", "Volume do microfone", "Graves", "Agudos", "Volume geral"};
        for (int i = 0; i < dialCount; ++i) {
            int value = active->amp.dials[std::size_t(i)];
            if (ImGui::SliderInt(dialNames[i], &value, 0, 100, "%d%%"))
                active->amp.dials[std::size_t(i)] = value;
        }
        ImGui::TableNextColumn();
        const bool powered = state_->ampPowered(*active) && !active->amp.carried;
        const float level = !powered ? 0.f : active->amp.feedbackActive ? 1.f : active->amp.dials[4] / 100.f;
        const float w = ImGui::GetContentRegionAvail().x, scale = w/564.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy({w, 300.f*scale});
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const char* output = !active->amp.plugged || !state_->mains ? "Sem energia" :
                             active->amp.feedbackActive && powered ? "Microfonia" :
                             powered ? "Caixa ligada" : "Caixa desligada";
        if (art::devices) {
            DeviceIllustration a{*dl,p,scale,3.f*3.14159265f/180.f};
            a.image(0,0,564,266,550,521,564,266);
            a.text(35,31,18,theme::amberInk,"SAÍDA   /   dB",theme::mono);
            a.image(35,86,494,36,28,618,494,36);
            a.rect(35+494*level,86,494*(1-level),36,IM_COL32(23,33,38,235));
            a.text(60,130,16,theme::ivoryInk,"−20        −10        −5         0        +3",theme::mono);
            a.text(35,176,23,theme::ivoryInk,output,theme::serif);
        } else {
            dl->AddRectFilled(p,{p.x+w,p.y+24.f},IM_COL32(24,30,32,255));
            dl->AddRectFilled(p,{p.x+w*level,p.y+24.f},theme::amberInk);
        }
        ImGui::TextColored(active->amp.feedbackActive && powered ? amber : muted, "Nível: %03d%% · %s", int(std::round(level*100.f)), output);
    } else {
        auto& rec = active->recorder;
        ImGui::Text("Aparelho: %s", rec.carried ? "em mãos" : "apoiado no mundo");
        if (rec.carried) {
            if (ImGui::Button("Apoiar no chão")) {
                rec.carried = false;
                active->moved = true;
            }
        } else {
            if (ImGui::Button("Recolher gravador")) {
                if (carried(DeviceKind::Recorder).empty()) rec.carried = active->moved = true;
                else state_->setMessage("Já há um gravador em mãos.", 3.0);
            }
        }
        constexpr const char* transport[] = {"1  Gravar","2  Reproduzir","3  Repetir","4  Parar","5  Arquivar"};
        for (int i = 0; i < 5; ++i) if (ImGui::Button(transport[i],{-1.f,0.f})) {
            switch (i) {
                case 0: startRecording(); break;
                case 1: startPlayback(false); break;
                case 2: toggleRepeat(); break;
                case 3: stopTransport(); break;
                case 4: archiveCurrentTape(); break;
            }
        }
        bool loop = rec.looping;
        if (ImGui::Checkbox("Repetição contínua", &loop)) rec.looping = loop;
        for (int i = 0; i < 4; ++i) {
            if (i) ImGui::SameLine();
            char label[16];
            std::snprintf(label, sizeof(label), "%d ×", transportRates[i]);
            if (ImGui::RadioButton(label, rec.rateIndex == i)) rec.rateIndex = i;
        }
        ImGui::TableNextColumn();
        const char* mode = rec.recording ? "GRAVANDO" : rec.playing ? (rec.looping ? "REPETINDO" : "REPRODUZINDO") : "PARADO";
        const double total = std::max(rec.tape.duration, minTapeSeconds);
        ImGui::TextColored(amber, "%s · %.1f s / %.1f s · %zu sons", mode, rec.tapeTime,
                           rec.tape.duration, rec.tape.cues.size());
        const float w = ImGui::GetContentRegionAvail().x, scale = w/564.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy({w, 442.f*scale});
        ImDrawList* dl = ImGui::GetWindowDrawList();
        DeviceIllustration a{*dl,p,scale,3.f*3.14159265f/180.f};
        if (art::devices) {
            a.image(0,0,564,442,550,35,564,442);
            a.text(35,31,18,theme::amberInk,"K7   /   LADO A",theme::mono);
            char time[32]; std::snprintf(time,sizeof(time),"%04.1f s",rec.tapeTime);
            a.text(365,31,18,theme::amberInk,time,theme::mono);
            const float rotation = float(std::fmod(rec.tapeTime/2.2,1.0)*6.2831853);
            a.image(79,159,80,80,40,530,80,80,rotation);
            a.image(405,159,80,80,40,530,80,80,rotation);
            a.text(159,168,18,theme::amberInk,mode,theme::mono);
        } else {
            a.rect(0,0,564,442,IM_COL32(18,22,24,255));
            a.text(35,31,18,theme::amberInk,mode,theme::mono);
        }
        a.rect(35,357,494,2,theme::hairline);
        for (const auto& cue : rec.tape.cues) {
            const float x = 35.f + float(std::clamp(cue.time/total,0.0,1.0))*494.f;
            const float height = 6.f + std::min(std::abs(cue.strength),1.f)*62.f;
            a.rect(x-2.f,358.f-height*.5f,4.f,height,theme::amberInk);
        }
        if (rec.recording || rec.playing) {
            const float x = 35.f + float(std::clamp(rec.tapeTime/total,0.0,1.0))*494.f;
            a.rect(x-1.f,336.f,2.f,44.f,theme::ivoryInk);
        }
        ImGui::SeparatorText("Arquivo de fitas");
        ImGui::BeginChild("arquivo_fitas", ImVec2(0.f, 120.f), ImGuiChildFlags_Borders);
        for (int i = 0; i < int(rec.archive.size()); ++i) {
            const auto& entry = rec.archive[std::size_t(i)];
            char label[96];
            std::snprintf(label, sizeof(label), "Fita %02d · %.1f s · %zu sons##arq%d", i + 1,
                          entry.duration, entry.cues.size(), i);
            if (ImGui::Selectable(label, rec.selectedArchive == i)) rec.selectedArchive = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", padHint("Clique para selecionar; Enter ou Escutar carrega.", "{A} seleciona; Escutar carrega."));
        }
        if (rec.archive.empty()) ImGui::TextColored(muted, "Nenhuma fita arquivada.");
        ImGui::EndChild();
        if (ImGui::Button("Escutar selecionada") && rec.selectedArchive >= 0) {
            if (loadArchiveTape(rec.selectedArchive)) startPlayback(false);
        }
        theme::fieldHint("Arquivo não se perde ao gravar de novo.");
    }
    ImGui::EndTable();

    if (!state_->message.empty()) ImGui::TextColored(amber, "%s", state_->message.c_str());
    theme::fieldHint("Rede, tomadas e desligamento são estados distintos; gravações filtram alcance e oclusão.");
    ImGui::End();
}

nlohmann::json Devices::save(const OriginFrame& origin) const {
    nlohmann::json root;
    root["versao"] = 2;
    root["rede"] = state_->mains;
    auto itens = nlohmann::json::array();
    for (const auto& item : state_->items) itens.push_back(saveItem(item, origin));
    root["itens"] = std::move(itens);
    if (root.dump().size() > std::size_t(saveBudgetBytes))
        throw std::runtime_error("aparelhos: estado excede o orçamento do save");
    return root;
}

void Devices::load(const nlohmann::json& data, const OriginFrame& origin, const HeightGrid* grid) {
    const DeviceSpace space{origin,grid};
    require(data.is_object(), "aparelhos: objeto esperado");
    const int version = readInt(data, "versao", 1, 2);
    const bool mains = readBool(data, "rede");
    std::vector<Item> saved;

    if (version == 1) {
        // Um único aparelho de cada tipo, sem id.
        auto section = [&](const char* key, const char* id, DeviceKind kind, auto read) {
            require(data.contains(key) && data.at(key).is_object(), "aparelhos: aparelho ausente");
            Item item;
            item.id = id;
            item.kind = kind;
            read(data.at(key), item, space);
            saved.push_back(std::move(item));
        };
        section("tv", legacyTvId, DeviceKind::Television, loadTvFields);
        section("amplificador", legacyAmpId, DeviceKind::Amplifier, loadAmpFields);
        section("gravador", Devices::portable, DeviceKind::Recorder, loadRecorderFields);
    } else {
        require(data.contains("itens") && data.at("itens").is_array(), "aparelhos: lista de itens ausente");
        std::unordered_set<std::string> seen;
        for (const auto& entry : data.at("itens")) {
            require(entry.is_object(), "aparelhos: item inválido");
            require(entry.contains("id") && entry.at("id").is_string(), "aparelhos: identificador ausente");
            const std::string id = entry.at("id").get<std::string>();
            require(!id.empty(), "aparelhos: identificador vazio");
            require(seen.insert(id).second, "aparelhos: identificador duplicado");
            require(entry.contains("tipo") && entry.at("tipo").is_string(), "aparelhos: tipo ausente");
            const DeviceKind kind = deviceKind(entry.at("tipo").get<std::string>());

            Item item;
            item.id = id;
            item.kind = kind;
            switch (kind) {
            case DeviceKind::Television:
                loadTvFields(entry, item, space);
                break;
            case DeviceKind::Amplifier:
                loadAmpFields(entry, item, space);
                break;
            case DeviceKind::Recorder:
                loadRecorderFields(entry, item, space);
                break;
            }
            saved.push_back(std::move(item));
        }
    }

    // Aparelho que saiu da casa é descartado; o que entrou depois do save fica com o estado inicial.
    state_->mains = mains;
    for (auto& entry : saved) {
        Item* item = state_->find(entry.id, entry.kind);
        if (!item && (entry.id == legacyTvId || entry.id == legacyAmpId)) item = state_->first(entry.kind);
        if (!item) continue;
        if (entry.legacyPlace && !entry.moved && glm::distance(entry.position, centerOf(*item)) > .35f) {
            entry.moved = true;
            // A caixa era apoiada 12 cm acima do ponto de contato; o gravador, no próprio ponto.
            if (entry.kind == DeviceKind::Amplifier) entry.position.y -= .12f;
        }
        if (entry.moved) {
            item->position = entry.position;
            item->yaw = entry.yaw;
            item->moved = true;
        }
        item->tv = entry.tv;
        item->amp = entry.amp;
        item->recorder = std::move(entry.recorder);
    }
    state_->panelOpen = false;
}

} // namespace venn
