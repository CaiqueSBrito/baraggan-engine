#include "devices.hpp"
#include "audio.hpp"
#include "exploration.hpp"
#include "occurrence.hpp"
#include "renderer.hpp"

#include <SDL3/SDL_scancode.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace venn {
namespace {
constexpr double saveBudgetBytes = 3100000.0;
constexpr const char* defaultTvId = "__tv_default__";
constexpr const char* defaultAmpId = "__amp_default__";
constexpr const char* portableRecorderId = "__gravador_portatil__";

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

DeviceKind parseKind(std::string_view key) {
    if (key == "tv") return DeviceKind::Television;
    if (key == "amplificador") return DeviceKind::Amplifier;
    if (key == "gravador") return DeviceKind::Recorder;
    throw std::runtime_error("aparelhos: tipo de aparelho inválido");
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
    if (portable || id == portableRecorderId) return "Gravador portátil";
    if (id == defaultTvId) return "TV";
    if (id == defaultAmpId) return "Amplificador";
    return id;
}

// Interseção segmento/caixa orientada no plano XZ, com intervalo vertical.
bool segmentHitsBody(const Body& body, glm::vec3 a, glm::vec3 b) {
    const glm::vec2 perp{-body.axis.y, body.axis.x};
    const glm::vec2 la{glm::dot(glm::vec2(a.x, a.z) - body.center, body.axis),
                       glm::dot(glm::vec2(a.x, a.z) - body.center, perp)};
    const glm::vec2 lb{glm::dot(glm::vec2(b.x, b.z) - body.center, body.axis),
                       glm::dot(glm::vec2(b.x, b.z) - body.center, perp)};
    const glm::vec3 start{la.x, a.y, la.y};
    const glm::vec3 end{lb.x, b.y, lb.y};
    const glm::vec3 dir = end - start;
    const glm::vec3 half{body.half.x, (body.top - body.bottom) * .5f, body.half.y};
    const glm::vec3 center{0.f, (body.top + body.bottom) * .5f, 0.f};
    float tmin = 0.f, tmax = 1.f;
    for (int axis = 0; axis < 3; ++axis) {
        const float o = start[axis] - center[axis];
        const float d = dir[axis];
        if (std::abs(d) < 1e-6f) {
            if (o < -half[axis] || o > half[axis]) return false;
            continue;
        }
        float t1 = (-half[axis] - o) / d;
        float t2 = (half[axis] - o) / d;
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax) return false;
    }
    return tmax > .02f && tmin < .98f;
}

bool occluded(const Room& room, glm::vec3 a, glm::vec3 b) {
    for (int i = 0; i < int(room.bodies.size()); ++i) {
        if (i == room.rug() || !room.collides(i)) continue;
        const auto& body = room.bodies[i];
        if (body.top - body.bottom < .08f) continue;
        if (segmentHitsBody(body, a, b)) return true;
    }
    return false;
}

float cueRange(Devices::CueKind kind) {
    using K = Devices::CueKind;
    switch (kind) {
    case K::Footstep: return 8.f;
    case K::Breath: return 4.5f;
    case K::Parasite: return 10.f;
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
    case K::Parasite: return "Parasita";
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
    case K::Parasite: return 2;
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
    case K::Parasite: return "breath_creature";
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

const Devices::Tape emptyTape{};
const std::vector<Devices::Tape> emptyArchive{};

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
    float recordedFeedback = 0.f;
    bool recordedFeedbackActive = false;
    std::size_t playbackCursor = 0;
    double playbackFiredTime = -1.0;
    glm::vec3 lastPlayerPos{};
    bool hasLastPlayer = false;
};

struct Item {
    std::string id;
    DeviceKind kind = DeviceKind::Television;
    glm::vec3 position{};
    float yaw = 0.f;
    glm::vec3 scale{1.f};
    bool portable = false;
    TvData tv;
    AmpData amp;
    RecorderData recorder;

    DevicePlacement placement() const {
        return {id, kind, position, yaw, scale};
    }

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

glm::vec3 readPosition(const nlohmann::json& j, const char* key) {
    require(j.contains(key) && j.at(key).is_array() && j.at(key).size() == 3, "aparelhos: posição inválida");
    const auto& a = j.at(key);
    require(a[0].is_number() && a[1].is_number() && a[2].is_number(), "aparelhos: posição não numérica");
    const glm::vec3 p{a[0].get<float>(), a[1].get<float>(), a[2].get<float>()};
    require(finite3(p) && std::abs(p.x) <= 1000.f && std::abs(p.y) <= 1000.f && std::abs(p.z) <= 1000.f,
            "aparelhos: posição fora dos limites");
    return p;
}

glm::vec3 readScale(const nlohmann::json& j, const char* key) {
    require(j.contains(key), "aparelhos: escala ausente");
    const auto& v = j.at(key);
    glm::vec3 s{};
    if (v.is_number()) {
        const float f = v.get<float>();
        s = {f, f, f};
    } else if (v.is_array() && v.size() == 3 &&
               v[0].is_number() && v[1].is_number() && v[2].is_number()) {
        s = {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
    } else {
        throw std::runtime_error("aparelhos: escala inválida");
    }
    require(positiveScale3(s) && s.x <= 1000.f && s.y <= 1000.f && s.z <= 1000.f,
            "aparelhos: escala fora dos limites");
    return s;
}

Devices::Tape readTape(const nlohmann::json& j) {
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
        cue.position = readPosition(c, "posicao");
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

nlohmann::json writeTape(const Devices::Tape& tape) {
    nlohmann::json j;
    j["duracao"] = tape.duration;
    j["registro"] = tape.recordedAt;
    auto cues = nlohmann::json::array();
    for (const auto& cue : tape.cues) {
        nlohmann::json c;
        c["tempo"] = cue.time;
        c["tipo"] = int(cue.kind);
        c["posicao"] = {cue.position.x, cue.position.y, cue.position.z};
        c["forca"] = cue.strength;
        c["rotulo"] = cue.label.substr(0, 48);
        cues.push_back(std::move(c));
    }
    j["sons"] = std::move(cues);
    return j;
}

nlohmann::json writePosition(glm::vec3 p) {
    return nlohmann::json::array({p.x, p.y, p.z});
}

nlohmann::json writeScale(glm::vec3 s) {
    return nlohmann::json::array({s.x, s.y, s.z});
}

void loadTvFields(const nlohmann::json& tv, Item& item) {
    item.position = readPosition(tv, "posicao");
    item.tv.on = readBool(tv, "ligada");
    item.tv.plugged = readBool(tv, "tomada");
    item.tv.channel = readInt(tv, "canal", 0, Devices::channelCount - 1);
    item.tv.volume = readInt(tv, "volume", 0, 100);
    item.tv.whistle = readInt(tv, "apito", 0, 100);
}

void loadAmpFields(const nlohmann::json& amp, Item& item) {
    item.position = readPosition(amp, "posicao");
    item.amp.on = readBool(amp, "ligada");
    item.amp.plugged = readBool(amp, "tomada");
    item.amp.carried = readBool(amp, "emMaos");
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

void loadRecorderFields(const nlohmann::json& rec, Item& item) {
    item.recorder.carried = readBool(rec, "emMaos");
    item.position = readPosition(rec, "posicao");
    item.recorder.recording = readBool(rec, "gravando");
    item.recorder.playing = readBool(rec, "reproduzindo");
    require(!(item.recorder.recording && item.recorder.playing), "aparelhos: transporte incompatível");
    item.recorder.looping = readBool(rec, "repetindo");
    item.recorder.rateIndex = readInt(rec, "velocidade", 0, 3);
    item.recorder.tapeTime = readNumber(rec, "tempo", 0.0, Devices::maxTapeSeconds);
    item.recorder.recordedAt = readNumber(rec, "registro", 0.0, 1.0e9);
    require(rec.contains("fita"), "aparelhos: fita ausente");
    item.recorder.tape = readTape(rec.at("fita"));
    require(rec.contains("arquivo") && rec.at("arquivo").is_array() &&
            rec.at("arquivo").size() <= std::size_t(Devices::maxArchive), "aparelhos: arquivo inválido");
    item.recorder.archive.clear();
    for (const auto& entry : rec.at("arquivo")) item.recorder.archive.push_back(readTape(entry));
    item.recorder.selectedArchive = readInt(rec, "selecionada", -1, int(item.recorder.archive.size()) - 1);
    require(!item.recorder.recording || item.recorder.tapeTime <= item.recorder.tape.duration + 1e-6,
            "aparelhos: gravação inconsistente");
    require(!item.recorder.playing || !item.recorder.tape.cues.empty(), "aparelhos: reprodução sem fita");
}

nlohmann::json saveItem(const Item& item) {
    nlohmann::json j;
    j["id"] = item.id;
    j["tipo"] = kindKey(item.kind);
    j["posicao"] = writePosition(item.position);
    j["yaw"] = item.yaw;
    j["escala"] = writeScale(item.scale);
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
        j["fita"] = writeTape(item.recorder.tape);
        {
            auto archive = nlohmann::json::array();
            for (const auto& tape : item.recorder.archive) archive.push_back(writeTape(tape));
            j["arquivo"] = std::move(archive);
        }
        break;
    }
    return j;
}
} // namespace

struct Devices::State {
    std::vector<Item> items;
    std::vector<int> orphanLoops;
    bool mains = true;

    std::string selectedTvId;
    std::string selectedAmpId;
    std::string selectedRecorderId;

    bool panelOpen = false;
    int tab = 0;
    const Room* room = nullptr;
    bool inCab = true;
    bool notebook = false;
    bool help = false;
    double uiTime = 0.0;
    std::string pendingUi;
    float pendingUiLevel = .3f;
    std::string message;
    double messageHold = 0.0;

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
    const Item* first(DeviceKind kind) const {
        for (const auto& item : items) if (item.kind == kind) return &item;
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
    const std::string& selectionRef(DeviceKind kind) const {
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
    bool recordOn(Item& item, CueKind kind, glm::vec3 position, float strength, const char* label) {
        auto& rec = item.recorder;
        if (!rec.recording || rec.tape.cues.size() >= std::size_t(maxTapeCues)) return false;
        if (!finite3(position) || !std::isfinite(strength) || strength <= 0.f) return false;
        const float distance = glm::length(position - item.position);
        if (distance > cueRange(kind)) return false;
        const float path = room && occluded(*room, item.position, position) ? .35f : 1.f;
        const float attenuated = clamp01(strength) * path / (1.f + .18f * distance);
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

void Devices::reset() {
    auto fresh = std::make_unique<State>();
    state_ = std::move(fresh);
}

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

void Devices::setDevices(const std::vector<DevicePlacement>& placements, bool includePortableRecorder) {
    std::unordered_set<std::string> seen;
    seen.reserve(placements.size() + 1);
    for (const auto& p : placements) {
        if (p.id.empty()) throw std::invalid_argument("aparelhos: identificador vazio");
        if (!seen.insert(p.id).second)
            throw std::invalid_argument("aparelhos: identificador duplicado: " + p.id);
        if (!finite3(p.position) || std::abs(p.position.x) > 1000.f ||
            std::abs(p.position.y) > 1000.f || std::abs(p.position.z) > 1000.f)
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
            item.portable = (p.id == portableRecorderId && p.kind == DeviceKind::Recorder);
            item.recorder.carried = item.portable;
        }
        item.position = p.position;
        item.yaw = p.yaw;
        item.scale = p.scale;
        next.push_back(std::move(item));
    }

    if (includePortableRecorder && !seen.contains(portableRecorderId)) {
        Item rec;
        if (Item* existing = state_->find(portableRecorderId, DeviceKind::Recorder)) {
            rec = std::move(*existing);
            reused.insert(portableRecorderId);
        } else {
            rec.id = portableRecorderId;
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

bool Devices::setDeviceTransform(std::string_view id, glm::vec3 position, float yaw, glm::vec3 scale) {
    if (!finite3(position) || !std::isfinite(yaw) || !positiveScale3(scale)) return false;
    Item* item = state_->find(id);
    if (!item) return false;
    item->position = position;
    item->yaw = yaw;
    item->scale = scale;
    return true;
}

std::size_t Devices::deviceCount() const { return state_->items.size(); }

std::size_t Devices::deviceCount(DeviceKind kind) const {
    return std::size_t(std::count_if(state_->items.begin(), state_->items.end(),
        [kind](const Item& item) { return item.kind == kind; }));
}

std::vector<DevicePlacement> Devices::devices() const {
    std::vector<DevicePlacement> result;
    result.reserve(state_->items.size());
    for (const auto& item : state_->items) result.push_back(item.placement());
    return result;
}

std::optional<DevicePlacement> Devices::device(std::string_view id) const {
    const Item* item = state_->find(id);
    if (!item) return std::nullopt;
    return item->placement();
}

std::string Devices::nearestDevice(DeviceKind kind, glm::vec3 position, float maxDistance) const {
    if (!finite3(position) || !(maxDistance >= 0.f) || !std::isfinite(maxDistance)) return {};
    float bestSq = maxDistance * maxDistance;
    std::string bestId;
    for (const auto& item : state_->items) {
        if (item.kind != kind) continue;
        if (kind == DeviceKind::Amplifier && item.amp.carried) continue;
        if (kind == DeviceKind::Recorder && item.recorder.carried) continue;
        const glm::vec3 delta = item.position - position;
        const float distSq = glm::dot(delta, delta);
        if (distSq <= bestSq) {
            bestSq = distSq;
            bestId = item.id;
        }
    }
    return bestId;
}

void Devices::openPanelFor(std::string_view id) {
    Item* item = state_->find(id);
    if (!item) return;
    state_->selectionRef(item->kind) = item->id;
    state_->tab = tabForKind(item->kind);
    state_->panelOpen = true;
}

// Ponte da Etapa A: mantém os chamadores singulares funcionando sobre o primeiro item.
void Devices::setFixtures(glm::vec3 television, glm::vec3 amplifier) {
    if (!finite3(television) || !finite3(amplifier)) return;
    if (Item* tv = state_->first(DeviceKind::Television)) {
        tv->position = television;
        tv->yaw = 90.f;
        tv->scale = glm::vec3{1.f};
    } else {
        Item tvItem;
        tvItem.id = defaultTvId;
        tvItem.kind = DeviceKind::Television;
        tvItem.position = television;
        tvItem.yaw = 90.f;
        tvItem.scale = glm::vec3{1.f};
        state_->items.push_back(std::move(tvItem));
    }
    if (Item* amp = state_->first(DeviceKind::Amplifier)) {
        amp->position = amplifier;
    } else {
        Item ampItem;
        ampItem.id = defaultAmpId;
        ampItem.kind = DeviceKind::Amplifier;
        ampItem.position = amplifier;
        state_->items.push_back(std::move(ampItem));
    }
    if (!state_->first(DeviceKind::Recorder)) {
        Item recItem;
        recItem.id = portableRecorderId;
        recItem.kind = DeviceKind::Recorder;
        recItem.portable = true;
        recItem.recorder.carried = true;
        state_->items.push_back(std::move(recItem));
    }
    state_->ensureSelections();
}

glm::vec3 Devices::televisionPosition() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->position : glm::vec3{};
}
glm::vec3 Devices::amplifierPosition() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->position : glm::vec3{};
}
void Devices::setAmplifierPosition(glm::vec3 position) {
    if (!finite3(position)) return;
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->position = position;
}

void Devices::setMains(bool powered) { state_->mains = powered; }
bool Devices::mains() const { return state_->mains; }

// TV por id.
bool Devices::tvPowered(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Television);
    return item ? state_->tvPowered(*item) : false;
}
int Devices::tvChannel(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Television);
    return item ? item->tv.channel : (channelCount - 1);
}
int Devices::tvVolume(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Television);
    return item ? item->tv.volume : 0;
}
bool Devices::tvProgramAudible(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Television);
    return item && state_->tvPowered(*item) && item->tv.volume > 0 && channels[item->tv.channel].program;
}
bool Devices::setTvOn(std::string_view id, bool on) {
    Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return false;
    item->tv.on = on;
    return true;
}
bool Devices::setTvPlugged(std::string_view id, bool plugged) {
    Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return false;
    item->tv.plugged = plugged;
    return true;
}
bool Devices::setTvChannel(std::string_view id, int channel) {
    Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return false;
    item->tv.channel = std::clamp(channel, 0, channelCount - 1);
    return true;
}
bool Devices::setTvVolume(std::string_view id, int volume) {
    Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return false;
    item->tv.volume = std::clamp(volume, 0, 100);
    return true;
}
bool Devices::setTvWhistle(std::string_view id, int whistle) {
    Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return false;
    item->tv.whistle = std::clamp(whistle, 0, 100);
    return true;
}
std::optional<tv::Screen> Devices::televisionScreen(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Television);
    if (!item) return std::nullopt;
    return tv::screen(item->position, item->yaw, item->scale, item->tv.channel, state_->tvPowered(*item));
}
std::vector<tv::Screen> Devices::televisionScreens() const {
    std::vector<tv::Screen> result;
    for (const auto& item : state_->items) {
        if (item.kind != DeviceKind::Television) continue;
        result.push_back(tv::screen(item.position, item.yaw, item.scale,
                                    item.tv.channel, state_->tvPowered(item)));
    }
    return result;
}

// TV (ponte).
bool Devices::tvOn() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->tv.on : false;
}
bool Devices::tvPlugged() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->tv.plugged : false;
}
bool Devices::tvPowered() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? state_->tvPowered(*item) : false;
}
int Devices::tvChannel() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->tv.channel : (channelCount - 1);
}
int Devices::tvVolume() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->tv.volume : 0;
}
int Devices::tvWhistle() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item ? item->tv.whistle : 0;
}
void Devices::setTvOn(bool on) {
    if (Item* item = state_->first(DeviceKind::Television)) item->tv.on = on;
}
void Devices::setTvPlugged(bool plugged) {
    if (Item* item = state_->first(DeviceKind::Television)) item->tv.plugged = plugged;
}
void Devices::setTvChannel(int channel) {
    if (Item* item = state_->first(DeviceKind::Television))
        item->tv.channel = std::clamp(channel, 0, channelCount - 1);
}
void Devices::setTvVolume(int volume) {
    if (Item* item = state_->first(DeviceKind::Television))
        item->tv.volume = std::clamp(volume, 0, 100);
}
void Devices::setTvWhistle(int whistle) {
    if (Item* item = state_->first(DeviceKind::Television))
        item->tv.whistle = std::clamp(whistle, 0, 100);
}
void Devices::tvNextChannel() {
    if (Item* item = state_->first(DeviceKind::Television))
        item->tv.channel = (item->tv.channel + 1) % channelCount;
}
const Devices::ChannelInfo& Devices::channelInfo() const {
    const Item* item = state_->first(DeviceKind::Television);
    return channels[item ? item->tv.channel : (channelCount - 1)];
}
bool Devices::tvProgramAudible() const {
    const Item* item = state_->first(DeviceKind::Television);
    return item && state_->tvPowered(*item) && item->tv.volume > 0 && channels[item->tv.channel].program;
}

// Amplificador por id.
bool Devices::ampOn(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.on : false;
}
bool Devices::ampPlugged(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.plugged : false;
}
bool Devices::ampCarried(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.carried : false;
}
bool Devices::ampPowered(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? state_->ampPowered(*item) : false;
}
float Devices::ampFeedback(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.feedback : 0.f;
}
bool Devices::ampFeedbackActive(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Amplifier);
    return item ? item->amp.feedbackActive : false;
}
bool Devices::setAmpOn(std::string_view id, bool on) {
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->amp.on = on;
    return true;
}
bool Devices::setAmpPlugged(std::string_view id, bool plugged) {
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->amp.plugged = plugged;
    return true;
}
bool Devices::setAmpCarried(std::string_view id, bool carried) {
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->amp.carried = carried;
    return true;
}
bool Devices::setAmpPosition(std::string_view id, glm::vec3 position) {
    if (!finite3(position)) return false;
    Item* item = state_->find(id, DeviceKind::Amplifier);
    if (!item) return false;
    item->position = position;
    return true;
}

// Amplificador (ponte).
bool Devices::ampOn() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.on : false;
}
bool Devices::ampPlugged() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.plugged : false;
}
bool Devices::ampCarried() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.carried : false;
}
bool Devices::ampMic() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.mic : false;
}
int Devices::ampDistanceCm() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.distanceCm : 135;
}
int Devices::ampDial(int index) const {
    if (index < 0 || index >= dialCount) return 0;
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.dials[std::size_t(index)] : 0;
}
bool Devices::ampPowered() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? state_->ampPowered(*item) : false;
}
float Devices::ampFeedback() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.feedback : 0.f;
}
bool Devices::ampFeedbackActive() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item ? item->amp.feedbackActive : false;
}
void Devices::setAmpOn(bool on) {
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->amp.on = on;
}
void Devices::setAmpPlugged(bool plugged) {
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->amp.plugged = plugged;
}
void Devices::setAmpCarried(bool carried) {
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->amp.carried = carried;
}
void Devices::setAmpMic(bool mic) {
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->amp.mic = mic;
}
void Devices::setAmpDistanceCm(int cm) {
    if (Item* item = state_->first(DeviceKind::Amplifier)) item->amp.distanceCm = std::clamp(cm, 6, 150);
}
void Devices::setAmpDial(int index, int value) {
    if (index < 0 || index >= dialCount) return;
    if (Item* item = state_->first(DeviceKind::Amplifier))
        item->amp.dials[std::size_t(index)] = std::clamp(value, 0, 100);
}
bool Devices::ampPoweredForCase() const {
    const Item* item = state_->first(DeviceKind::Amplifier);
    return item && state_->ampPowered(*item) && !item->amp.carried;
}

// Gravador por id.
bool Devices::recorderCarried(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Recorder);
    return item ? item->recorder.carried : false;
}
bool Devices::recorderPlaced(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Recorder);
    return item ? !item->recorder.carried : false;
}
glm::vec3 Devices::recorderPosition(std::string_view id) const {
    const Item* item = state_->find(id, DeviceKind::Recorder);
    return item ? item->position : glm::vec3{};
}
bool Devices::placeRecorder(std::string_view id, glm::vec3 position) {
    if (!finite3(position)) return false;
    if (std::abs(position.x) > 1000.f || std::abs(position.y) > 1000.f || std::abs(position.z) > 1000.f) return false;
    Item* item = state_->find(id, DeviceKind::Recorder);
    if (!item) return false;
    item->position = position;
    item->recorder.carried = false;
    return true;
}
bool Devices::recoverRecorder(std::string_view id) {
    Item* item = state_->find(id, DeviceKind::Recorder);
    if (!item) return false;
    item->recorder.carried = true;
    item->position = {};
    return true;
}

// Gravador e fitas (ponte sobre o gravador selecionado ou primeiro).
bool Devices::recorderCarried() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.carried : false;
}
bool Devices::recorderPlaced() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? !item->recorder.carried : false;
}
glm::vec3 Devices::recorderPosition() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->position : glm::vec3{};
}
void Devices::setRecorderCarried(bool carried) {
    if (Item* item = state_->first(DeviceKind::Recorder)) {
        item->recorder.carried = carried;
        if (carried) item->position = {};
    }
}
void Devices::setRecorderPosition(glm::vec3 position) {
    if (!finite3(position)) return;
    if (Item* item = state_->first(DeviceKind::Recorder)) {
        item->position = position;
        item->recorder.carried = false;
    }
}
bool Devices::placeRecorder(glm::vec3 position) {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? placeRecorder(item->id, position) : false;
}
bool Devices::recoverRecorder() {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? recoverRecorder(item->id) : false;
}
bool Devices::recording() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.recording : false;
}
bool Devices::playing() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.playing : false;
}
bool Devices::looping() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.looping : false;
}
int Devices::transportRate() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return transportRates[item ? item->recorder.rateIndex : 0];
}
double Devices::tapeTime() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.tapeTime : 0.0;
}
const Devices::Tape& Devices::tape() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.tape : emptyTape;
}
const std::vector<Devices::Tape>& Devices::archive() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.archive : emptyArchive;
}
int Devices::selectedArchive() const {
    const Item* item = state_->first(DeviceKind::Recorder);
    return item ? item->recorder.selectedArchive : -1;
}
void Devices::selectArchive(int index) {
    Item* item = state_->first(DeviceKind::Recorder);
    if (item && index >= -1 && index < int(item->recorder.archive.size()))
        item->recorder.selectedArchive = index;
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
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.recordedFeedback = 0.f;
    rec.recordedFeedbackActive = false;
    state_->setMessage("Fita do arquivo carregada para escuta.", 2.5);
    return true;
}

bool Devices::eraseCurrentTape() {
    Item* item = state_->selected(DeviceKind::Recorder);
    if (!item || item->recorder.tape.cues.empty()) return false;
    auto& rec = item->recorder;
    rec.recording = false;
    rec.playing = false;
    rec.tape = Tape{};
    rec.tapeTime = 0.0;
    rec.playbackCursor = 0;
    rec.recordedFeedback = 0.f;
    rec.recordedFeedbackActive = false;
    return true;
}

bool Devices::recordEvent(CueKind kind, glm::vec3 position, float strength, const char* label) {
    bool recorded = false;
    for (auto& item : state_->items) {
        if (item.kind != DeviceKind::Recorder) continue;
        if (state_->recordOn(item, kind, position, strength, label)) recorded = true;
    }
    return recorded;
}

float Devices::recordedFeedback() const {
    float peak = 0.f;
    for (const auto& item : state_->items)
        if (item.kind == DeviceKind::Recorder) peak = std::max(peak, item.recorder.recordedFeedback);
    return peak;
}

bool Devices::recordedFeedbackActive() const {
    for (const auto& item : state_->items)
        if (item.kind == DeviceKind::Recorder && item.recorder.recordedFeedbackActive) return true;
    return false;
}

void Devices::advance(const Room& room, const View& view, GameState& state, Audio& audio, float dt, bool mains) {
    if (!(dt > 0.f) || !std::isfinite(dt)) dt = 0.f;
    dt = std::min(dt, .25f);
    state_->mains = mains;
    state_->room = &room;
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
                const bool program = channels[item.tv.channel].program;
                const float whistle = .16f * float(item.tv.whistle) / 100.f;
                syncLoop(item.tv.whineLoop, "tv_static_whine", whistle, item.position);
                if (program) {
                    const float pitch = item.tv.channel == 0 ? 1.f : 1.24f;
                    syncLoop(item.tv.programLoop, "radio_static",
                             .54f * float(item.tv.volume) / 100.f, item.position, pitch);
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
            if (state_->ampPowered(item) && !item.amp.carried && item.amp.mic) {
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
            if (state_->ampPowered(item) && !item.amp.carried && item.amp.mic && item.amp.feedbackActive) {
                syncLoop(item.amp.feedbackLoop, "feedback_squeal", .24f, item.position);
            } else {
                stopLoop(item.amp.feedbackLoop);
            }
            continue;
        }

        // Gravador.
        auto& rec = item.recorder;
        rec.recordedAt = state.elapsed;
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
                const glm::vec3 source = item.position;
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
            state.feedback = std::max(state.feedback, rec.recordedFeedback);
        }
    }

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
void Devices::openPanel() { state_->panelOpen = true; }
void Devices::openPanel(int tab) {
    state_->tab = std::clamp(tab, 0, 2);
    state_->ensureSelections();
    state_->panelOpen = true;
}
void Devices::closePanel() { state_->panelOpen = false; }

const char* Devices::prompt() const {
    if (state_->panelOpen) return "Painel de aparelhos aberto · Esc fecha · F3 alterna";
    return "F3 Aparelhos · F4 TV · F6 Amplificador · F7 Gravador";
}

const char* Devices::controlsHelp() const {
    return "F3 Aparelhos · F4 TV · F6 Amplificador · F7 Gravador\n"
           "No gravador: 1 Gravar · 2 Reproduzir · 3 Repetir · 4 Parar · 5 Arquivar\n"
           "Fita: arquivo preserva cópia independente; Esq./Dir. seleciona o arquivo.";
}

bool Devices::key(int scancode) {
    const auto key = SDL_Scancode(scancode);
    if (key == SDL_SCANCODE_F3) {
        state_->panelOpen = !state_->panelOpen;
        return true;
    }
    if (key == SDL_SCANCODE_F4) {
        state_->panelOpen = true;
        state_->tab = 0;
        return true;
    }
    if (key == SDL_SCANCODE_F6) {
        state_->panelOpen = true;
        state_->tab = 1;
        return true;
    }
    if (key == SDL_SCANCODE_F7) {
        state_->panelOpen = true;
        state_->tab = 2;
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

void Devices::draw() {
    if (!state_->panelOpen) return;
    state_->ensureSelections();
    ImGui::SetNextWindowSize(ImVec2(820.f, 660.f), ImGuiCond_FirstUseEver);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
    if (!ImGui::Begin("Aparelhos###venn_devices", &state_->panelOpen, flags)) {
        ImGui::End();
        return;
    }

    const ImVec4 muted{.73f, .75f, .71f, 1.f};
    const ImVec4 amber{.96f, .76f, .48f, 1.f};
    ImGui::TextColored(amber, "SALA / APARELHOS");
    ImGui::SameLine();
    if (ImGui::Button("Fechar [Esc]")) state_->panelOpen = false;
    ImGui::Separator();

    if (ImGui::Button("TV [F4]")) state_->tab = 0;
    ImGui::SameLine();
    if (ImGui::Button("Amplificador [F6]")) state_->tab = 1;
    ImGui::SameLine();
    if (ImGui::Button("Gravador [F7]")) state_->tab = 2;
    ImGui::SameLine();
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

    if (count > 1) {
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

    if (state_->tab == 0) {
        ImGui::SeparatorText("Televisor");
        const bool powered = state_->tvPowered(*active);
        const char* power = !active->tv.plugged ? "Sem tomada" : !state_->mains ? "Sem energia" :
                            active->tv.on ? "Ligado" : "Desligado";
        ImGui::Text("Estado: %s", power);
        bool on = active->tv.on;
        if (ImGui::Checkbox("Televisor ligado", &on)) active->tv.on = on;
        bool plugged = active->tv.plugged;
        if (ImGui::Checkbox("Tomada da TV", &plugged)) active->tv.plugged = plugged;
        ImGui::SameLine();
        ImGui::TextColored(muted, "Desligar não equivale a puxar a tomada.");
        int volume = active->tv.volume;
        if (ImGui::SliderInt("Volume do programa", &volume, 0, 100, "%d%%")) active->tv.volume = volume;
        int whistle = active->tv.whistle;
        if (ImGui::SliderInt("Apito residual", &whistle, 0, 100, "%d%%")) active->tv.whistle = whistle;
        ImGui::TextColored(muted, "Programa e apito são níveis independentes.");
        ImGui::SeparatorText("Canais");
        for (int i = 0; i < channelCount; ++i) {
            if (i) ImGui::SameLine();
            if (ImGui::RadioButton(channels[i].label, active->tv.channel == i)) active->tv.channel = i;
        }
        ImGui::Text("Sinal: %s", channels[active->tv.channel].signal);
        if (channels[active->tv.channel].caption[0])
            ImGui::TextWrapped("%s", channels[active->tv.channel].caption);

        const float w = 500.f, h = 280.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(w, h));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(12, 15, 16, 255));
        if (powered) {
            if (channels[active->tv.channel].program) {
                const float shift = float(std::fmod(state_->uiTime * .35, 1.0));
                for (int bar = 0; bar < 8; ++bar) {
                    const float x0 = p.x + 8.f + bar * (w - 16.f) / 8.f;
                    const float x1 = p.x + 8.f + (bar + 1) * (w - 16.f) / 8.f;
                    const int phase = (bar + int(shift * 8.f)) % 8;
                    const ImU32 colors[8] = {IM_COL32(220, 215, 190, 255), IM_COL32(215, 180, 55, 255),
                        IM_COL32(65, 175, 165, 255), IM_COL32(65, 160, 70, 255),
                        IM_COL32(185, 65, 150, 255), IM_COL32(190, 65, 60, 255),
                        IM_COL32(55, 70, 180, 255), IM_COL32(40, 42, 46, 255)};
                    dl->AddRectFilled(ImVec2(x0, p.y + 18.f), ImVec2(x1, p.y + h - 18.f), colors[phase]);
                }
                const float sweep = p.x + 8.f + float(std::fmod(state_->uiTime * 90.0, double(w - 16.f)));
                dl->AddRectFilled(ImVec2(sweep, p.y + 18.f), ImVec2(sweep + 4.f, p.y + h - 18.f), IM_COL32(255, 250, 230, 45));
            } else {
                for (int line = 0; line < 70; ++line) {
                    const float y = p.y + 8.f + line * (h - 16.f) / 70.f;
                    const float noise = std::sin(float(state_->uiTime * 37.0 + line * 1.7)) * 22.f;
                    dl->AddLine(ImVec2(p.x + 8.f, y + noise), ImVec2(p.x + w - 8.f, y - noise),
                                IM_COL32(195, 205, 200, 42 + (line % 5) * 10), 1.f);
                }
                dl->AddText(ImVec2(p.x + 18.f, p.y + 20.f), IM_COL32(240, 235, 220, 230), "SEM SINAL");
            }
        } else {
            dl->AddText(ImVec2(p.x + 18.f, p.y + 20.f), IM_COL32(120, 125, 122, 220), "TV DESLIGADA");
        }
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(90, 95, 90, 255), 8.f, 0, 2.f);
        dl->AddText(ImVec2(p.x + 18.f, p.y + h - 32.f), IM_COL32(245, 240, 225, 235),
                    channels[active->tv.channel].signal);
        char volumeText[64];
        std::snprintf(volumeText, sizeof(volumeText), "VOL %02d%%", active->tv.volume);
        dl->AddText(ImVec2(p.x + w - 100.f, p.y + h - 32.f), IM_COL32(245, 240, 225, 235), volumeText);
    } else if (state_->tab == 1) {
        ImGui::SeparatorText("Amplificador");
        const char* status = !active->amp.plugged ? "Sem tomada" : !state_->mains ? "Sem energia" :
                             active->amp.carried ? "Em mãos" : active->amp.on ? "Caixa ligada" : "Caixa desligada";
        ImGui::Text("Estado: %s", status);
        bool on = active->amp.on;
        if (ImGui::Checkbox("Caixa ligada", &on)) active->amp.on = on;
        bool plugged = active->amp.plugged;
        if (ImGui::Checkbox("Tomada do amplificador", &plugged)) active->amp.plugged = plugged;
        bool carried = active->amp.carried;
        if (ImGui::Checkbox("Amplificador em mãos", &carried)) active->amp.carried = carried;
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
        ImGui::SeparatorText("Saída / microfonia");
        const bool powered = state_->ampPowered(*active) && !active->amp.carried;
        const float level = !powered ? 0.f : active->amp.feedbackActive ? 1.f : active->amp.dials[4] / 100.f;
        const float w = 480.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(w, 28.f));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + 24.f), IM_COL32(24, 30, 32, 255));
        dl->AddRectFilled(p, ImVec2(p.x + w * level, p.y + 24.f),
                          active->amp.feedbackActive ? IM_COL32(230, 95, 65, 255) : IM_COL32(90, 170, 140, 255));
        dl->AddRect(p, ImVec2(p.x + w, p.y + 24.f), IM_COL32(110, 115, 110, 255));
        ImGui::TextColored(active->amp.feedbackActive ? amber : muted, "Nível: %03d%% · %s",
                           int(std::round(level * 100.f)),
                           !powered ? "sem saída" :
                           active->amp.feedbackActive ? "MICROFONIA" : "estável");
        ImGui::TextColored(muted, "Histerese: entra em 100%%, permanece até cair abaixo de 86%%.");
    } else {
        auto& rec = active->recorder;
        ImGui::SeparatorText("Gravador de campo");
        ImGui::Text("Aparelho: %s", rec.carried ? "em mãos" : "apoiado no mundo");
        if (rec.carried) {
            if (ImGui::Button("Apoiar no chão")) rec.carried = false;
        } else {
            if (ImGui::Button("Recolher gravador")) recoverRecorder(active->id);
        }
        if (ImGui::Button("1 Gravar")) startRecording();
        ImGui::SameLine();
        if (ImGui::Button("2 Reproduzir")) startPlayback(false);
        ImGui::SameLine();
        if (ImGui::Button("3 Repetir")) toggleRepeat();
        ImGui::SameLine();
        if (ImGui::Button("4 Parar")) stopTransport();
        ImGui::SameLine();
        if (ImGui::Button("5 Arquivar")) archiveCurrentTape();
        bool loop = rec.looping;
        if (ImGui::Checkbox("Repetição contínua", &loop)) rec.looping = loop;
        for (int i = 0; i < 4; ++i) {
            if (i) ImGui::SameLine();
            char label[16];
            std::snprintf(label, sizeof(label), "%d ×", transportRates[i]);
            if (ImGui::RadioButton(label, rec.rateIndex == i)) rec.rateIndex = i;
        }
        const char* mode = rec.recording ? "GRAVANDO" : rec.playing ? (rec.looping ? "REPETINDO" : "REPRODUZINDO") : "PARADO";
        const double total = std::max(rec.tape.duration, minTapeSeconds);
        ImGui::TextColored(amber, "%s · %.1f s / %.1f s · %zu sons", mode, rec.tapeTime,
                           rec.tape.duration, rec.tape.cues.size());
        const float w = 500.f, h = 110.f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(w, h));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(18, 22, 24, 255));
        const float baseline = p.y + h * .5f;
        dl->AddLine(ImVec2(p.x + 10.f, baseline), ImVec2(p.x + w - 10.f, baseline), IM_COL32(120, 125, 120, 255), 1.f);
        for (const auto& cue : rec.tape.cues) {
            const float x = p.x + 10.f + float(std::clamp(cue.time / total, 0.0, 1.0)) * (w - 20.f);
            const float height = 8.f + std::min(std::abs(cue.strength), 1.f) * 40.f;
            dl->AddRectFilled(ImVec2(x - 2.f, baseline - height * .5f), ImVec2(x + 2.f, baseline + height * .5f),
                              IM_COL32(245, 190, 120, 235));
        }
        if (rec.recording || rec.playing) {
            const float x = p.x + 10.f + float(std::clamp(rec.tapeTime / total, 0.0, 1.0)) * (w - 20.f);
            dl->AddLine(ImVec2(x, p.y + 10.f), ImVec2(x, p.y + h - 10.f), IM_COL32(240, 235, 220, 240), 2.f);
        }
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(90, 95, 90, 255));
        ImGui::SeparatorText("Arquivo de fitas");
        ImGui::BeginChild("arquivo_fitas", ImVec2(0.f, 120.f), ImGuiChildFlags_Borders);
        for (int i = 0; i < int(rec.archive.size()); ++i) {
            const auto& entry = rec.archive[std::size_t(i)];
            char label[96];
            std::snprintf(label, sizeof(label), "Fita %02d · %.1f s · %zu sons##arq%d", i + 1,
                          entry.duration, entry.cues.size(), i);
            if (ImGui::Selectable(label, rec.selectedArchive == i)) rec.selectedArchive = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clique para selecionar; Enter ou Escutar carrega.");
        }
        if (rec.archive.empty()) ImGui::TextColored(muted, "Nenhuma fita arquivada.");
        ImGui::EndChild();
        if (ImGui::Button("Escutar selecionada") && rec.selectedArchive >= 0) {
            if (loadArchiveTape(rec.selectedArchive)) startPlayback(false);
        }
        ImGui::SameLine();
        ImGui::TextColored(muted, "Arquivo não se perde ao gravar de novo.");
    }

    if (!state_->message.empty()) ImGui::TextColored(amber, "%s", state_->message.c_str());
    ImGui::TextColored(muted, "Rede, tomadas e desligamento são estados distintos; gravações filtram alcance e oclusão.");
    ImGui::End();
}

nlohmann::json Devices::save() const {
    nlohmann::json root;
    root["versao"] = 2;
    root["rede"] = state_->mains;
    auto itens = nlohmann::json::array();
    for (const auto& item : state_->items) itens.push_back(saveItem(item));
    root["itens"] = std::move(itens);
    if (root.dump().size() > std::size_t(saveBudgetBytes))
        throw std::runtime_error("aparelhos: estado excede o orçamento do save");
    return root;
}

void Devices::load(const nlohmann::json& data) {
    require(data.is_object(), "aparelhos: objeto esperado");
    const int version = readInt(data, "versao", 1, 2);
    Devices staged;
    auto& s = *staged.state_;
    s.mains = readBool(data, "rede");

    if (version == 1) {
        // Save antigo: um único aparelho de cada tipo. Reaproveita id/yaw/escala atuais quando existem.
        require(data.contains("tv") && data.at("tv").is_object(), "aparelhos: TV ausente");
        Item tvItem;
        if (const Item* current = state_->first(DeviceKind::Television)) {
            tvItem.id = current->id;
            tvItem.yaw = current->yaw;
            tvItem.scale = current->scale;
        } else {
            tvItem.id = defaultTvId;
            tvItem.yaw = 90.f;
            tvItem.scale = glm::vec3{1.f};
        }
        tvItem.kind = DeviceKind::Television;
        loadTvFields(data.at("tv"), tvItem);
        s.items.push_back(std::move(tvItem));

        require(data.contains("amplificador") && data.at("amplificador").is_object(), "aparelhos: amplificador ausente");
        Item ampItem;
        if (const Item* current = state_->first(DeviceKind::Amplifier)) {
            ampItem.id = current->id;
            ampItem.yaw = current->yaw;
            ampItem.scale = current->scale;
        } else {
            ampItem.id = defaultAmpId;
            ampItem.yaw = 0.f;
            ampItem.scale = glm::vec3{1.f};
        }
        ampItem.kind = DeviceKind::Amplifier;
        loadAmpFields(data.at("amplificador"), ampItem);
        s.items.push_back(std::move(ampItem));

        require(data.contains("gravador") && data.at("gravador").is_object(), "aparelhos: gravador ausente");
        Item recItem;
        if (const Item* current = state_->first(DeviceKind::Recorder)) {
            recItem.id = current->id;
            recItem.yaw = current->yaw;
            recItem.scale = current->scale;
            recItem.portable = current->portable;
        } else {
            recItem.id = portableRecorderId;
            recItem.yaw = 0.f;
            recItem.scale = glm::vec3{1.f};
            recItem.portable = true;
        }
        recItem.kind = DeviceKind::Recorder;
        loadRecorderFields(data.at("gravador"), recItem);
        s.items.push_back(std::move(recItem));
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
            const DeviceKind kind = parseKind(entry.at("tipo").get<std::string>());

            Item item;
            item.id = id;
            item.kind = kind;
            item.yaw = float(readNumber(entry, "yaw", -360000.0, 360000.0));
            item.scale = readScale(entry, "escala");
            switch (kind) {
            case DeviceKind::Television:
                loadTvFields(entry, item);
                break;
            case DeviceKind::Amplifier:
                loadAmpFields(entry, item);
                break;
            case DeviceKind::Recorder:
                item.portable = entry.contains("portatil") ? readBool(entry, "portatil") : (id == portableRecorderId);
                loadRecorderFields(entry, item);
                break;
            }
            s.items.push_back(std::move(item));
        }
    }

    s.ensureSelections();
    s.panelOpen = false;
    s.room = nullptr;
    s.inCab = false;
    adopt(std::move(staged));
}

void Devices::adopt(Devices&& staged) {
    if (!staged.state_) throw std::runtime_error("aparelhos: estado vazio");
    state_ = std::move(staged.state_);
    state_->panelOpen = false;
    state_->orphanLoops.clear();
    for (auto& item : state_->items) {
        item.tv.whineLoop = 0;
        item.tv.programLoop = 0;
        item.amp.feedbackLoop = 0;
    }
    state_->pendingUi.clear();
    state_->pendingUiLevel = .3f;
    state_->ensureSelections();
}

} // namespace venn
