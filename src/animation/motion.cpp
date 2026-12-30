#include "motion.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include "../platform/mapped_file.hpp"
#include <numbers>
#include <utility>

namespace venn::motion {
namespace {
using glm::quat;
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;
constexpr float FramesPerSecond = 30.f;
constexpr float SearchEvery = .1f, SearchAtLeast = 1.f / 30.f; // Segundos entre buscas; a menor, com a intenção mudando.
constexpr float Dwell = .2f;     // Segundos num trecho antes de procurar outro sem que a intenção mude.
constexpr float Pause = .1f;     // E com ela mudando: saltos seguidos somariam os trancos.
constexpr float Advantage = .9f; // Seguir em frente ganha de quem não for ao menos este tanto melhor,
constexpr float Margin = .1f;    // e por esta diferença de custo: entre dois quase iguais não vale o tranco.
constexpr float Near = 6.f;      // Quadros: mais perto que isto é o mesmo movimento.
constexpr float Recall = 1.5f;   // Segundos em que o que acabou de tocar não serve de destino,
constexpr float Reached = 6.f;   // com esta folga em quadros de cada lado.
constexpr float Beyond = 24.f;   // Quadros que ainda se pode tocar depois do último em que se pode entrar.
// Quadros de antecedência com que o pé que vai pousar já trava: na captura ele ainda desliza rente ao chão.
constexpr float Landing = 3.f;
constexpr std::array<Label, TagCount> Tags{{
    {"idle", "Parado"}, {"walk", "Andar"}, {"run", "Correr"}, {"limp", "Mancar"}, {"crouch", "Agachado"}, {"armed", "Mirando"}
}};
constexpr std::array<Label, 5> Weights{{
    {"feet", "Posição dos pés"}, {"steps", "Ritmo dos pés"}, {"hips", "Balanço do quadril"}, {"path", "Trajeto"},
    {"facing", "Direção do corpo"}
}};
constexpr std::array<uint32_t, 6> Groups{0, 6, 12, 15, 21, 27}; // Onde começa cada peso.
static_assert(std::endian::native == std::endian::little);

class Reader {
public:
    Reader(const std::filesystem::path& path, const MappedFile& file) : path(path), rest(file.view()) {
        require(!rest.empty(), "arquivo ausente ou vazio");
    }
    void require(bool valid, std::string_view why) const {
        if (!valid) throw std::runtime_error("Base de movimento " + path.string() + ": " + std::string(why));
    }
    std::span<const uint8_t> take(size_t bytes) {
        require(bytes <= rest.size(), "arquivo truncado");
        auto part = rest.first(bytes);
        rest = rest.subspan(bytes);
        return part;
    }
    void read(void* out, size_t bytes) {
        if (bytes) std::memcpy(out, take(bytes).data(), bytes);
    }
    template<class T> T get() {
        T value;
        read(&value, sizeof value);
        return value;
    }
    template<class T> std::vector<T> block(size_t count) {
        require(count <= rest.size() / sizeof(T), "bloco fora do arquivo");
        std::vector<T> out(count);
        read(out.data(), count * sizeof(T));
        return out;
    }
    std::string text(size_t size) {
        return {reinterpret_cast<const char*>(take(size).data()), size};
    }
    size_t remaining() const { return rest.size(); }
private:
    const std::filesystem::path& path;
    std::span<const uint8_t> rest;
};

uint32_t opposite(uint32_t joint) {
    if (joint < RightCollar) return joint;
    return (joint - RightCollar) % 8 < 4 ? joint + 4 : joint - 4;
}
// Somas em faixas de 4: sem -ffast-math, o compilador não reordena uma soma corrida.
template<class Term> float total(Term term) {
    std::array<float, 4> sum{};
    for (uint32_t i = 0; i < 24; i += 4)
        for (uint32_t lane = 0; lane < 4; ++lane) sum[lane] += term(i + lane);
    return sum[0] + sum[1] + sum[2] + sum[3] + term(24) + term(25) + term(26);
}
float distance(const float* frame, const Features& query, const Features& weights) {
    return total([&](uint32_t i) {
        const float d = frame[i] - query[i];
        return weights[i] * d * d;
    });
}
Features interpolatedFeatures(const Library& library, uint32_t clip, float time) {
    const auto& [_, first, count] = library.clips()[clip];
    const float t = std::clamp(time, float(first), float(first + count - 1));
    const uint32_t a = std::min(uint32_t(t), first + count - 2), b = a + 1;
    const float amount = t - float(a);
    const auto fa = library.features(a), fb = library.features(b);
    Features out{};
    for (uint32_t i = 0; i < FeatureCount; ++i) out[i] = fa[i] + (fb[i] - fa[i]) * amount;
    return out;
}
// Trajeto e direção que a intenção traça em 0,20, 0,40 e 0,60 s, sincronizados com os quadros (6, 12, 18) da base.
// Quando há `wishVelocity` ou `wishTurn`, integra uma mola criticamente amortecida da velocidade atual à desejada;
// sem eles, segue o arco analítico constante. `tempo`: escala de tempo da captura para corpos de outro tamanho.
void aim(const Library& library, const Intent& intent, float tempo, Features& query) {
    if (intent.wishVelocity || intent.wishTurn) {
        const vec2 targetVel = intent.wishVelocity.value_or(intent.velocity);
        const float targetTurn = intent.wishTurn.value_or(intent.turn);
        const float rawHalf = std::isfinite(intent.responsiveness) ? intent.responsiveness : .22f;
        const float halfLife = std::clamp(rawHalf, .05f, 1.f);
        // Para x(t) = g + (x0 - g)(1 + y*t)e^{-y*t} com x'(0) = 0, (1 + u)e^{-u} = 0,5 em u ≈ 1,67834699.
        constexpr float HalfLifeFactor = 1.67834699f;
        const float y = HalfLifeFactor / halfLife;
        constexpr uint32_t Substeps = 36;
        constexpr uint32_t PerSample = Substeps / 3; // 12 subpassos por 0,20 s (60 Hz).
        constexpr float Dt = .6f / float(Substeps);
        vec2 pos{0.f};
        float yaw = 0.f;
        for (uint32_t s = 0; s < Substeps; ++s) {
            const float tReal = (float(s) + .5f) * Dt / tempo;
            const float u = y * tReal;
            const float blend = 1.f - (1.f + u) * std::exp(-u);
            const vec2 vel = glm::mix(intent.velocity, targetVel, blend);
            const float turn = intent.turn + (targetTurn - intent.turn) * blend;
            const float side = -vel.x * tempo, ahead = vel.y * tempo, w = turn / tempo;
            const float midYaw = yaw + .5f * w * Dt;
            const float c = std::cos(midYaw), sn = std::sin(midYaw);
            pos.x += (side * c + ahead * sn) * Dt;
            pos.y += (ahead * c - side * sn) * Dt;
            yaw += w * Dt;
            if ((s + 1) % PerSample == 0) {
                const uint32_t k = (s + 1) / PerSample - 1;
                const uint32_t p = 15 + 2 * k, f = 21 + 2 * k;
                query[p] = library.normalize(p, pos.x);
                query[p + 1] = library.normalize(p + 1, pos.y);
                query[f] = library.normalize(f, std::sin(yaw));
                query[f + 1] = library.normalize(f + 1, std::cos(yaw));
            }
        }
        return;
    }
    const float side = -intent.velocity.x * tempo, ahead = intent.velocity.y * tempo, turn = intent.turn / tempo;
    for (uint32_t k = 0; k < 3; ++k) {
        const float t = .2f * float(k + 1), angle = turn * t, s = std::sin(angle), c = std::cos(angle);
        const bool straight = std::abs(angle) < 1e-3f;
        const float along = straight ? t : s / turn, across = straight ? 0.f : (1.f - c) / turn;
        const uint32_t p = 15 + 2 * k, f = 21 + 2 * k;
        query[p] = library.normalize(p, side * along + ahead * across);
        query[p + 1] = library.normalize(p + 1, ahead * along - side * across);
        query[f] = library.normalize(f, s);
        query[f + 1] = library.normalize(f + 1, c);
    }
}
}

std::span<const Label, TagCount> tags() { return Tags; }
std::span<const Label> weights() { return Weights; }

void mirror(Features& f) {
    std::swap_ranges(f.begin(), f.begin() + 3, f.begin() + 3);
    std::swap_ranges(f.begin() + 6, f.begin() + 9, f.begin() + 9);
    for (uint32_t i = 0; i < 15; i += 3) f[i] = -f[i];
    for (uint32_t i = 15; i < FeatureCount; i += 2) f[i] = -f[i];
}

Library::Library(const std::filesystem::path& path) : file_(std::make_shared<MappedFile>(path)) {
    Reader in(path, *file_);
    const auto magic = in.get<std::array<char, 4>>();
    const auto version = in.get<uint32_t>();
    in.require(magic == std::array{'V', 'M', 'O', 'T'} && version == 2, "cabeçalho ou versão incompatível");
    const auto rate = in.get<float>();
    const auto [joints, styleCount, clipCount, frames, featureCount] = in.get<std::array<uint32_t, 5>>();
    in.require(rate == FramesPerSecond && joints == Joints && featureCount == FeatureCount && frames > 0,
               "ritmo, juntas ou características incompatíveis");
    parents_ = in.get<std::array<int32_t, Joints>>();
    offsets_ = in.get<std::array<vec3, Joints>>();
    for (uint32_t j = 0; j < Joints; ++j)
        in.require(j ? parents_[j] >= 0 && parents_[j] < int32_t(j) : parents_[j] == -1, "esqueleto fora de ordem");
    mean_ = in.get<Features>();
    deviation_ = in.get<Features>();
    in.require(std::ranges::all_of(deviation_, [](float d) { return std::isfinite(d) && d > 0.f; }), "desvio inválido");
    build_ = {glm::length(offsets_[LeftKnee]) + glm::length(offsets_[LeftAnkle]), -offsets_[LeftHip].y, in.get<float>()};
    in.require(std::isfinite(build_.ankle) && build_.ankle > 0.f, "altura do tornozelo inválida");
    for (uint32_t s = 0; s < styleCount; ++s) {
        auto& style = styles_.emplace_back();
        for (auto* text : {&style.id, &style.label, &style.description}) *text = in.text(in.get<uint16_t>());
        style.symmetric = in.get<uint8_t>() != 0;
    }
    clips_ = in.block<Clip>(clipCount);
    for (const auto& clip : clips_)
        in.require(clip.style < styleCount && clip.count > Horizon && clip.first < frames &&
                   clip.count <= frames - clip.first, "trecho inválido");
    features_ = in.block<float>(size_t(frames) * FeatureCount);
    // O texto de tamanho variável pode deixar os blocos desalinhados. Só ler a pose amostrada.
    rotations_ = in.take(size_t(frames) * Joints * 3 * sizeof(uint16_t));
    hips_ = in.take(size_t(frames) * 3 * sizeof(int16_t));
    const auto root = in.block<vec3>(frames); // x, z e giro.
    contact_ = in.take(size_t(frames) * 2);
    gait_ = in.take(frames);
    in.require(std::ranges::all_of(features_, [](float f) { return std::isfinite(f); }) &&
               std::ranges::all_of(gait_, [](uint8_t g) { return g < 3; }), "quadro inválido");
    profiles_ = Json::parse(in.text(in.get<uint32_t>()));
    in.require(in.remaining() == 0, "sobra no fim do arquivo");

    pace_.resize(frames);
    for (uint32_t c = 0; c < clipCount; ++c) {
        const auto& clip = clips_[c];
        for (uint32_t f = 0; f < clip.count; ++f) {
            constexpr uint32_t Around = 8;
            const uint32_t from = f > Around ? f - Around : 0, to = std::min(f + Around + 1, clip.count);
            vec2 sum{0.f};
            for (uint32_t k = from; k < to; ++k) sum += vec2(root[clip.first + k]);
            pace_[clip.first + f] = glm::length(sum) / float(to - from);
        }
        const auto grow = [](Box& box, uint8_t gaits, const float* low, const float* high) {
            box.gaits |= gaits;
            for (uint32_t i = 0; i < FeatureCount; ++i) {
                box.low[i] = std::min(box.low[i], low[i]);
                box.high[i] = std::max(box.high[i], high[i]);
            }
        };
        const auto empty = [](uint32_t begin, uint32_t end) {
            Box box{begin, end, 0, {}, {}};
            box.low.fill(std::numeric_limits<float>::infinity());
            box.high.fill(-std::numeric_limits<float>::infinity());
            return box;
        };
        const auto first = uint32_t(small_.size()), start = uint32_t(large_.size());
        for (uint32_t f = clip.first; f < end(c); f += 16) {
            auto& box = small_.emplace_back(empty(f, std::min(f + 16, end(c))));
            for (uint32_t k = box.begin; k < box.end; ++k)
                grow(box, uint8_t(1u << gait_[k]), features(k).data(), features(k).data());
        }
        const auto last = uint32_t(small_.size());
        for (uint32_t b = first; b < last; b += 4) {
            auto& box = large_.emplace_back(empty(b, std::min(b + 4, last)));
            for (uint32_t k = box.begin; k < box.end; ++k)
                grow(box, small_[k].gaits, small_[k].low.data(), small_[k].high.data());
        }
        boxes_.push_back({start, uint32_t(large_.size())});
    }
}

quat Library::rotation(uint32_t frame, uint32_t joint) const {
    uint16_t values[3];
    std::memcpy(values, rotations_.data() + (size_t(frame) * Joints + joint) * sizeof values, sizeof values);
    const uint16_t* packed = values;
    const uint32_t largest = uint32_t(packed[0] >> 15) | uint32_t(packed[1] >> 15) << 1;
    std::array<float, 4> q{};
    float rest = 1.f;
    for (uint32_t i = 0; i < 4; ++i) {
        if (i == largest) continue;
        q[i] = (float(*packed++ & 0x7FFF) / 32767.f - .5f) * std::numbers::sqrt2_v<float>;
        rest -= q[i] * q[i];
    }
    q[largest] = std::sqrt(std::max(0.f, rest));
    return {q[3], q[0], q[1], q[2]};
}

Match Library::search(std::span<const uint32_t> clips, uint8_t gaits, const Features& query, const Features& weights,
                      float limit, std::span<const std::array<uint32_t, 2>> skip) const {
    Match best{None, 0, limit};
    const auto worth = [&](const Box& box) {
        return (box.gaits & gaits) && total([&](uint32_t i) {
            const float d = std::max(std::max(box.low[i] - query[i], query[i] - box.high[i]), 0.f);
            return weights[i] * d * d;
        }) < best.cost;
    };
    for (uint32_t clip : clips)
        for (uint32_t l = boxes_[clip][0]; l < boxes_[clip][1]; ++l) {
            const auto& large = large_[l];
            if (!worth(large)) continue;
            for (uint32_t s = large.begin; s < large.end; ++s) {
                const auto& small = small_[s];
                if (!worth(small)) continue;
                for (uint32_t f = small.begin; f < small.end; ++f) {
                    if (!(gaits >> gait_[f] & 1)) continue;
                    if (std::ranges::any_of(skip, [&](const auto& s) { return f >= s[0] && f < s[1]; })) continue;
                    if (const float cost = distance(features(f).data(), query, weights); cost < best.cost)
                        best = {clip, f, cost};
                }
            }
        }
    return best;
}

void Library::sample(uint32_t clip, float time, bool mirrored, Pose& pose, vec3& hips) const {
    const auto& [_, first, count] = clips_[clip];
    const float t = std::clamp(time, float(first), float(first + count - 1));
    const uint32_t a = std::min(uint32_t(t), first + count - 2), b = a + 1;
    const float amount = t - float(a);
    for (uint32_t j = 0; j < Joints; ++j) {
        const uint32_t from = mirrored ? opposite(j) : j;
        const quat p = rotation(a, from);
        quat q = rotation(b, from);
        if (glm::dot(p, q) < 0.f) q = -q;
        q = glm::normalize(p + (q - p) * amount);
        pose[j] = mirrored ? quat{q.w, q.x, -q.y, -q.z} : q;
    }
    const auto at = [&](uint32_t f) {
        int16_t p[3];
        std::memcpy(p, hips_.data() + size_t(f) * sizeof p, sizeof p);
        return vec3{p[0], p[1], p[2]} * 1e-4f;
    };
    hips = glm::mix(at(a), at(b), amount);
    if (mirrored) hips.x = -hips.x;
}

vec2 Library::contact(uint32_t clip, float time, bool mirrored) const {
    const auto& [_, first, count] = clips_[clip];
    const float t = std::clamp(time, float(first), float(first + count - 1));
    const uint32_t a = std::min(uint32_t(t), first + count - 2);
    const auto at = [&](uint32_t f) { return vec2{contact_[f * 2], contact_[f * 2 + 1]} / 255.f; };
    const vec2 feet = glm::mix(at(a), at(a + 1), t - float(a));
    return mirrored ? vec2{feet.y, feet.x} : feet;
}

uint32_t Profile::findState(std::string_view name) const {
    for (uint32_t i = 0; i < states.size(); ++i)
        if (states[i].name == name) return i;
    return None;
}

namespace {
constexpr size_t StateMaxLen = 40;
constexpr std::string_view NormalState = "Normal";
constexpr std::array<std::string_view, 4> MovementProfileFields{"speeds", "rate", "depth", "weights"};
constexpr std::array<std::string_view, 6> MovementFields{"name", "states", "speeds", "rate", "depth", "weights"};
constexpr std::array<std::string_view, 3> StateFields{"name", "styles", "when"};

size_t utf8Length(std::string_view s) {
    size_t count = 0;
    for (char c : s)
        if ((uint8_t(c) & 0xC0u) != 0x80u) ++count;
    return count;
}

bool isSpace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

bool trimmed(std::string_view s) {
    if (s.empty() || s.find('\0') != std::string_view::npos) return false;
    return !isSpace(uint8_t(s.front())) && !isSpace(uint8_t(s.back()));
}

void mergeWithoutMovement(Json& dst, const Json& src) {
    Json patch = Json::object();
    for (const auto& [key, value] : src.items())
        if (key != "movement") patch[key] = value;
    dst.merge_patch(patch);
}

void applyMovementSpec(Json& dst, const Json& mov) {
    for (const auto key : MovementProfileFields) {
        const auto it = mov.find(key);
        if (it == mov.end()) continue;
        if (it->is_object() && dst.contains(key) && dst[key].is_object()) dst[key].merge_patch(*it);
        else dst[key] = *it;
    }
    const auto statesIt = mov.find("states");
    if (statesIt == mov.end() || !statesIt->is_array()) return;
    for (const auto& state : *statesIt) {
        if (!state.is_object()) continue;
        const auto whenIt = state.find("when");
        const auto stylesIt = state.find("styles");
        if (whenIt == state.end() || whenIt->is_null() || !whenIt->is_string() || stylesIt == state.end()) continue;
        dst["styles"][whenIt->get_ref<const std::string&>()] = *stylesIt;
    }
}

struct Resolved {
    Json spec;
    const Json* movement{};
};

Resolved resolveProfile(const Json& table, std::string_view instance, std::string_view model) {
    Json whole = table.at("*");
    const auto modelIt = !model.empty() ? table.find(model) : table.end();
    const auto instIt = (!instance.empty() && instance != model) ? table.find(instance) : table.end();
    if (modelIt != table.end() && modelIt->is_object()) mergeWithoutMovement(whole, *modelIt);
    std::string movId;
    const auto readMovement = [&](Json::const_iterator it) -> std::string {
        if (it == table.end() || !it->is_object()) return {};
        const auto m = it->find("movement");
        if (m == it->end() || !m->is_string()) return {};
        return m->get<std::string>();
    };
    movId = readMovement(instIt);
    if (movId.empty()) movId = readMovement(modelIt);
    const Json* mov = nullptr;
    if (!movId.empty()) {
        if (const auto at = table.find("@" + movId); at != table.end() && at->is_object()) {
            mov = &*at;
            applyMovementSpec(whole, *mov);
        }
    }
    if (instIt != table.end() && instIt->is_object()) mergeWithoutMovement(whole, *instIt);
    return {std::move(whole), mov};
}
}

Profiles::Profiles(const Library& library) : library_(library) { overlay({}); }

Json Profiles::merge(const Json& table) const {
    if (!table.is_object() && !table.is_null()) throw ProfilesError("A tabela de perfis de movimento não é um objeto.");
    Json next = library_.profiles();
    if (table.is_object()) next.merge_patch(table);
    if (!next.is_object() || !next.contains("*")) throw ProfilesError("Falta o perfil de movimento padrão, \"*\".");
    return next;
}

Json Profiles::preview(const Json& table, std::string_view instance, std::string_view model) const {
    return resolveProfile(merge(table), instance, model).spec;
}

void Profiles::overlay(const Json& table) {
    Json next = merge(table);
    if (!next.at("*").is_object()) throw ProfilesError("Perfil de movimento \"*\": o perfil não é um objeto.");
    if (next.at("*").contains("movement"))
        throw ProfilesError("Perfil de movimento \"*\": o perfil padrão \"*\" não aceita \"movement\".");
    for (const auto& [key, value] : next.items()) {
        if (!key.starts_with('@')) continue;
        try {
            if (key.size() <= 1) throw ProfilesError("identificador de movimento vazio");
            if (!value.is_object()) throw ProfilesError("a definição do movimento não é um objeto");
            for (const auto& [field, unused] : value.items()) {
                (void)unused;
                if (!std::ranges::contains(MovementFields, field))
                    throw ProfilesError("campo desconhecido \"" + field + "\"");
            }
            const auto nameIt = value.find("name");
            if (nameIt == value.end() || !nameIt->is_string() || !trimmed(nameIt->get_ref<const std::string&>()))
                throw ProfilesError("nome de movimento ausente ou inválido");
            const auto statesIt = value.find("states");
            if (statesIt == value.end() || !statesIt->is_array())
                throw ProfilesError("lista de estados ausente ou inválida");
            Json merged = next.at("*");
            applyMovementSpec(merged, value);
            build(merged, &value);
        } catch (const std::exception& e) {
            throw ProfilesError("Perfil de movimento \"" + key + "\": " + e.what() + ".");
        }
    }
    for (const auto& [key, value] : next.items()) {
        if (key.starts_with('@')) continue;
        try {
            if (!value.is_object()) throw ProfilesError("o perfil não é um objeto");
            if (const auto movIt = value.find("movement"); movIt != value.end()) {
                if (key == "*") throw ProfilesError("o perfil padrão \"*\" não aceita \"movement\"");
                if (!movIt->is_string() || movIt->get_ref<const std::string&>().empty())
                    throw ProfilesError("campo \"movement\" inválido");
                const std::string movId = movIt->get<std::string>();
                if (!next.contains("@" + movId))
                    throw ProfilesError("movimento \"" + movId + "\" não encontrado");
            }
            if (key == "*") {
                build(value, nullptr);
            } else {
                const auto resolved = resolveProfile(next, key, "");
                build(resolved.spec, resolved.movement);
            }
        } catch (const std::exception& e) {
            throw ProfilesError("Perfil de movimento \"" + key + "\": " + e.what() + ".");
        }
    }
    std::erase_if(next.get_ref<Json::object_t&>(), [](const auto& entry) { return entry.second.empty(); });
    table_ = std::move(next);
    resolved_.clear();
    ++revision_;
}

bool Profiles::owns(std::string_view instance, std::string_view model) const {
    return table_.contains(instance) || table_.contains(model);
}

const Profile& Profiles::find(std::string_view instance, std::string_view model) {
    const auto [at, added] = resolved_.try_emplace(std::string(instance) + '\n' + std::string(model));
    if (added) try {
        const auto r = resolveProfile(table_, instance, model);
        at->second = build(r.spec, r.movement);
    } catch (const ProfilesError&) {
        // Cada perfil foi conferido sobre o padrão, mas a soma dos dois pode não servir: vale só o mais próprio.
        const auto r = resolveProfile(table_, instance, instance);
        at->second = build(r.spec, r.movement);
    }
    return at->second;
}

Profile Profiles::build(const Json& spec, const Json* movement) const {
    const auto require = [](bool valid, const std::string& why) {
        if (!valid) throw ProfilesError(why);
    };
    const auto field = [&](const Json& in, std::string_view key) -> const Json& {
        const auto at = in.find(key);
        require(at != in.end(), "falta \"" + std::string(key) + "\"");
        return *at;
    };
    const auto number = [&](const Json& value, std::string_view key) {
        require(value.is_number() && std::isfinite(value.get<float>()), "\"" + std::string(key) + "\" não é um número");
        return value.get<float>();
    };
    const auto coversClips = [&](const std::vector<uint32_t>& clips, uint8_t gaits) {
        return std::ranges::any_of(clips, [&](uint32_t c) {
            for (uint32_t f = library_.clips()[c].first; f < library_.end(c); ++f)
                if (gaits >> library_.gait(f) & 1) return true;
            return false;
        });
    };
    Profile profile;
    for (const auto& [key, ids] : field(spec, "styles").items()) {
        const auto tag = std::ranges::find(Tags, key, &Label::key);
        require(tag != Tags.end(), "etiqueta desconhecida \"" + key + "\"");
        require(ids.is_array(), "\"" + key + "\" não é uma lista de estilos");
        const auto t = size_t(tag - Tags.begin());
        std::vector<bool> chosen(library_.styles().size());
        for (const auto& id : ids) {
            const auto style = std::ranges::find_if(library_.styles(), [&](const Style& s) { return id == s.id; });
            require(style != library_.styles().end(), "o estilo " + id.dump() + " não existe na base");
            chosen[size_t(style - library_.styles().begin())] = true;
        }
        for (uint32_t c = 0; c < library_.clips().size(); ++c) {
            const uint32_t style = library_.clips()[c].style;
            if (!chosen[style]) continue;
            profile.clips[t].push_back(c);
            if (library_.styles()[style].symmetric) profile.mirrored[t].push_back(c);
        }
    }
    for (size_t tag = 0; tag < TagCount; ++tag) {
        const std::string name(Tags[tag].text);
        if (tag <= size_t(Tag::Run)) require(coversClips(profile.clips[tag], uint8_t(1u << tag)), "nenhum estilo serve a \"" + name + "\"");
        else if (!profile.clips[tag].empty())
            require(coversClips(profile.clips[tag], 1) && coversClips(profile.clips[tag], 6),
                    "os estilos de \"" + name + "\" precisam ter parado e em movimento");
    }
    if (movement != nullptr) {
        const auto& stateList = field(*movement, "states");
        require(stateList.is_array(), "lista de estados ausente ou inválida");
        std::vector<std::string> seenNames;
        std::vector<size_t> seenWhen;
        for (const auto& stateJson : stateList) {
            require(stateJson.is_object(), "cada estado precisa ser um objeto");
            for (const auto& [k, unused] : stateJson.items()) {
                (void)unused;
                require(std::ranges::contains(StateFields, k), "campo desconhecido \"" + k + "\"");
            }
            const auto& nameJson = field(stateJson, "name");
            require(nameJson.is_string(), "nome de estado ausente ou inválido");
            const auto& name = nameJson.get_ref<const std::string&>();
            const size_t len = utf8Length(name);
            require(trimmed(name) && len >= 1 && len <= StateMaxLen, "nome de estado inválido");
            require(name != NormalState, "\"Normal\" é reservado e volta ao automático");
            require(!std::ranges::contains(seenNames, name), "nome de estado repetido: \"" + name + "\"");
            seenNames.push_back(name);
            const auto& ids = field(stateJson, "styles");
            require(ids.is_array() && !ids.empty(), "lista de estilos vazia ou inválida");
            std::vector<bool> chosen(library_.styles().size());
            for (const auto& id : ids) {
                require(id.is_string(), "o estilo " + id.dump() + " não existe na base");
                const auto style = std::ranges::find_if(library_.styles(), [&](const Style& s) { return id == s.id; });
                require(style != library_.styles().end(), "o estilo " + id.dump() + " não existe na base");
                chosen[size_t(style - library_.styles().begin())] = true;
            }
            std::optional<size_t> whenTag;
            if (const auto whenIt = stateJson.find("when"); whenIt != stateJson.end() && !whenIt->is_null()) {
                require(whenIt->is_string(), "etiqueta \"when\" inválida");
                const auto& w = whenIt->get_ref<const std::string&>();
                const auto tag = std::ranges::find(Tags, w, &Label::key);
                require(tag != Tags.end(), "etiqueta desconhecida \"" + w + "\"");
                const size_t t = size_t(tag - Tags.begin());
                require(!std::ranges::contains(seenWhen, t), "a etiqueta \"" + w + "\" já foi usada em outro estado");
                seenWhen.push_back(t);
                whenTag = t;
            }
            State state{name, {}, {}};
            for (uint32_t c = 0; c < library_.clips().size(); ++c) {
                const uint32_t style = library_.clips()[c].style;
                if (!chosen[style]) continue;
                state.clips.push_back(c);
                if (library_.styles()[style].symmetric) state.mirrored.push_back(c);
            }
            if (whenTag && *whenTag <= size_t(Tag::Run))
                require(coversClips(state.clips, uint8_t(1u << *whenTag)), "nenhum estilo serve a \"" + name + "\"");
            else
                require(coversClips(state.clips, 1) && coversClips(state.clips, 6),
                        "os estilos de \"" + name + "\" precisam ter parado e em movimento");
            profile.states.push_back(std::move(state));
        }
    }
    const auto& speeds = field(spec, "speeds");
    profile.walk = number(field(speeds, "walk"), "walk");
    profile.run = number(field(speeds, "run"), "run");
    require(profile.walk > 0.f && profile.run > profile.walk, "a velocidade de correr precisa ser maior que a de andar, e esta que zero");
    const auto& rate = field(spec, "rate");
    require(rate.is_array() && rate.size() == 2, "\"rate\" precisa do mínimo e do máximo");
    profile.rate = {number(rate[0], "rate"), number(rate[1], "rate")};
    require(profile.rate.x > 0.f && profile.rate.x <= 1.f && profile.rate.y >= 1.f, "o ritmo mínimo vai até 1 e o máximo começa em 1");
    if (const auto depth = spec.find("depth"); depth != spec.end()) {
        profile.depth = number(*depth, "depth");
        require(profile.depth >= 0.f && profile.depth <= .5f, "\"depth\" vai de 0 a 0,5 m");
    }
    float sum = 0.f;
    constexpr std::array<float, 3> TrajectoryDecay{1.2f, 1.f, .8f};
    for (size_t g = 0; g < Weights.size(); ++g) {
        const float weight = number(field(field(spec, "weights"), Weights[g].key), Weights[g].key);
        require(weight >= 0.f, "os pesos não podem ser negativos");
        sum += weight;
        const float each = weight / float(Groups[g + 1] - Groups[g]);
        if (g >= 3) {
            for (uint32_t k = 0; k < 3; ++k) {
                const float w = each * TrajectoryDecay[k];
                profile.weights[Groups[g] + 2 * k] = w;
                profile.weights[Groups[g] + 2 * k + 1] = w;
            }
        } else {
            std::fill(profile.weights.begin() + Groups[g], profile.weights.begin() + Groups[g + 1], each);
        }
    }
    require(sum > 0.f, "ao menos um peso precisa ser maior que zero");
    return profile;
}

bool Mover::advance(const Library& library, const Profile& profile, const Intent& intent, float scale, float dt) {
    // Como num pêndulo, a perna mais curta dá passos mais rápidos, e não só mais curtos.
    const float speed = glm::length(intent.velocity), tempo = 1.f / std::sqrt(scale);
    const float wishSpeed = intent.wishVelocity ? glm::length(*intent.wishVelocity) : speed;
    // No limiar, o corpo não fica entre dois andares.
    gait_ = speed < profile.walk * (gait_ > 0 ? .6f : 1.f) ? 0 : speed < profile.run * (gait_ > 1 ? .9f : 1.f) ? 1 : 2;
    const uint8_t wishGait = wishSpeed < profile.walk ? 0 : wishSpeed < profile.run ? 1 : 2;
    const bool free = intent.state < profile.states.size();
    const bool own = !free && intent.tag > Tag::Run && !profile.clips[size_t(intent.tag)].empty();
    uint8_t gaits = 0;
    if (!free && !own) {
        gaits = uint8_t(1u << gait_);
        if (gait_ == 0) {
            if (wishGait > 0 || speed >= profile.walk * .5f) gaits |= 2u;
        } else if (gait_ == 1) {
            if (wishGait == 0 || (speed < profile.walk * 4.f && wishGait < 2)) gaits |= 1u;
            if (wishGait == 2 || (speed >= profile.run * .75f && wishGait > 0)) gaits |= 4u;
        } else {
            if (wishGait < 2 || speed <= profile.run * 1.15f) gaits |= 2u;
        }
    } else {
        gaits = uint8_t(gait_ ? 6u : 1u);
        if (gait_ == 0 && (wishGait > 0 || speed >= profile.walk * .5f)) gaits = 7u;
        else if (gait_ == 1 && (wishGait == 0 || speed < profile.walk * 4.f)) gaits = 7u;
    }

    const auto hasClip = [&](uint32_t clip) {
        if (free) return std::ranges::binary_search(profile.states[intent.state].clips, clip);
        if (own) return std::ranges::binary_search(profile.clips[size_t(intent.tag)], clip);
        for (uint32_t t = 0; t < 3; ++t)
            if (((gaits >> t) & 1u) && std::ranges::binary_search(profile.clips[t], clip)) return true;
        return false;
    };

    sinceSearch_ += dt;
    sinceJump_ += dt;
    for (auto& played : played_) played.age += dt;
    // Fora do andar pedido, qualquer trecho que esteja nele é melhor; se o pedido acabou de mudar, já.
    const bool fits = clip_ != None && ((gaits >> library.gait(uint32_t(time_)) & 1u) != 0u);
    const bool shifted = std::exchange(gaits_, gaits) != gaits;
    const bool valid = clip_ != None && time_ < float(library.end(clip_)) + Beyond &&
                       hasClip(clip_) && (fits || !shifted);
    const bool wishVelChanged = intent.wishVelocity.has_value() != sought_.wishVelocity.has_value() ||
                                (intent.wishVelocity && glm::distance(*intent.wishVelocity, *sought_.wishVelocity) > .15f);
    const bool wishTurnChanged = intent.wishTurn.has_value() != sought_.wishTurn.has_value() ||
                                 (intent.wishTurn && std::abs(*intent.wishTurn - *sought_.wishTurn) > .4f);
    const bool changed = glm::distance(intent.velocity, sought_.velocity) > .15f ||
                         std::abs(intent.turn - sought_.turn) > .4f || intent.tag != sought_.tag ||
                         intent.state != sought_.state || wishVelChanged || wishTurnChanged;
    bool jumped = false;
    if (!valid || (changed ? sinceSearch_ >= SearchAtLeast && sinceJump_ >= Pause : sinceSearch_ >= SearchEvery && sinceJump_ >= Dwell)) {
        sinceSearch_ = 0.f;
        sought_ = intent;
        Features query{}; // Sem de onde partir, os pés e o quadril médios.
        Features currentShown{};
        if (clip_ != None) {
            currentShown = interpolatedFeatures(library, clip_, time_);
            if (mirrored_) mirror(currentShown);
            std::copy_n(currentShown.begin(), 15, query.begin());
            // Ajusta a consulta à pose real exibida: pés esticados ao longo de `heading_` e velocidades escaladas.
            for (const uint32_t base : {0u, 3u}) {
                vec2 xz{library.denormalize(base, query[base]), library.denormalize(base + 2, query[base + 2])};
                xz += heading_ * (glm::dot(xz, heading_) * (stretch_ - 1.f));
                query[base] = library.normalize(base, xz.x);
                query[base + 2] = library.normalize(base + 2, xz.y);
            }
            const float rateScale = std::clamp(rate_ / tempo, .5f, 1.8f);
            const float velScale = std::clamp((rate_ / tempo) * stretch_, .5f, 1.8f);
            for (const uint32_t base : {6u, 9u, 12u}) {
                query[base] = library.normalize(base, library.denormalize(base, query[base]) * velScale);
                query[base + 1] = library.normalize(base + 1, library.denormalize(base + 1, query[base + 1]) * rateScale);
                query[base + 2] = library.normalize(base + 2, library.denormalize(base + 2, query[base + 2]) * velScale);
            }
        }
        aim(library, intent, tempo, query);
        Features flipped = query;
        mirror(flipped);
        const float limit = valid && fits ? Advantage * distance(currentShown.data(), query, profile.weights) - Margin
                                          : std::numeric_limits<float>::infinity();
        Match best{None, 0, limit};
        bool flip = false;
        std::array<std::array<uint32_t, 2>, std::tuple_size_v<decltype(played_)>> recent{};
        for (size_t i = 0; i < played_.size(); ++i)
            if (played_[i].from >= 0.f && played_[i].age < Recall)
                recent[i] = {uint32_t(std::max(0.f, played_[i].from - Reached)), uint32_t(played_[i].to + Reached)};
        const auto tryClips = [&](std::span<const uint32_t> c, std::span<const uint32_t> mc, uint8_t mask) {
            if (const Match s = library.search(c, mask, query, profile.weights, best.cost, recent); s.clip != None) {
                best = s;
                flip = false;
            }
            if (const Match o = library.search(mc, mask, flipped, profile.weights, best.cost, recent); o.clip != None) {
                best = o;
                flip = true;
            }
        };
        if (!free && !own) {
            for (uint32_t t = 0; t < 3; ++t)
                if ((gaits >> t) & 1u) tryClips(profile.clips[t], profile.mirrored[t], uint8_t(1u << t));
        } else {
            const auto& clips = free ? profile.states[intent.state].clips : profile.clips[size_t(intent.tag)];
            const auto& mirroredClips = free ? profile.states[intent.state].mirrored : profile.mirrored[size_t(intent.tag)];
            tryClips(clips, mirroredClips, gaits);
        }
        // Voltar ao trecho que acabou de tocar o prenderia num laço curto.
        jumped = best.clip != None && !(valid && best.clip == clip_ && flip == mirrored_ &&
                                        float(best.frame) > landed_ - Near && float(best.frame) < time_ + Near);
        if (jumped) {
            if (clip_ != None) {
                std::shift_right(played_.begin(), played_.end(), 1);
                played_[0] = {landed_, time_, 0.f};
            }
            clip_ = best.clip;
            mirrored_ = flip;
            time_ = landed_ = float(best.frame);
            sinceJump_ = 0.f;
        }
        if (clip_ != None) {
            Features matched{};
            if (jumped) {
                std::ranges::copy(library.features(best.frame), matched.begin());
                if (mirrored_) mirror(matched);
            } else {
                matched = currentShown;
            }
            std::array<float, 5> costs{};
            for (size_t g = 0; g < 5; ++g) {
                float part = 0.f;
                for (uint32_t i = Groups[g]; i < Groups[g + 1]; ++i) {
                    const float d = matched[i] - query[i];
                    part += profile.weights[i] * d * d;
                }
                costs[g] = part;
            }
            trace_.costs = costs;
            trace_.poseCost = costs[0] + costs[1] + costs[2];
            trace_.cost = trace_.poseCost + costs[3] + costs[4];
            for (uint32_t k = 0; k < 3; ++k) {
                const uint32_t p = 15 + 2 * k, f = 21 + 2 * k;
                trace_.queryPath[k] = {library.denormalize(p, query[p]), library.denormalize(p + 1, query[p + 1])};
                trace_.matchedPath[k] = {library.denormalize(p, matched[p]), library.denormalize(p + 1, matched[p + 1])};
                trace_.queryFacing[k] = {library.denormalize(f, query[f]), library.denormalize(f + 1, query[f + 1])};
                trace_.matchedFacing[k] = {library.denormalize(f, matched[f]), library.denormalize(f + 1, matched[f + 1])};
            }
        }
    }
    const float wanted = speed * tempo, pace = library.pace(uint32_t(time_));
    const bool moving = gait_ > 0 && pace > .05f;
    const float hurry = moving ? std::clamp(wanted / pace, profile.rate.x, profile.rate.y) : 1.f;
    const float stretch = moving ? std::clamp(wanted / (pace * hurry), .5f, 1.45f) : 1.f;
    rate_ = hurry * tempo;
    stretch_ += (stretch - stretch_) * -std::expm1(-12.f * dt);
    if (speed > .05f) heading_ = vec2{-intent.velocity.x, intent.velocity.y} / speed;
    else if (wishSpeed > .05f && intent.wishVelocity)
        heading_ = vec2{-intent.wishVelocity->x, intent.wishVelocity->y} / wishSpeed;
    const auto& clip = library.clips()[clip_];
    time_ = std::min(time_ + dt * FramesPerSecond * rate_, float(clip.first + clip.count - 1));
    contact_ = glm::max(library.contact(clip_, time_, mirrored_), library.contact(clip_, time_ + Landing, mirrored_));
    trace_.clip = clip_;
    trace_.frame = uint32_t(time_);
    trace_.mirrored = mirrored_;
    trace_.jumped = jumped;
    trace_.gait = gait_;
    trace_.gaits = gaits_;
    trace_.rate = rate_;
    trace_.stretch = stretch_;
    return jumped;
}

void Mover::sample(const Library& library, float ago, Pose& pose, vec3& hips) const {
    library.sample(clip_, time_ - ago * FramesPerSecond * rate_, mirrored_, pose, hips);
}

Mapping::Mapping(const Library& library, std::vector<Bind> binds, std::vector<int32_t> parents,
                 std::vector<uint32_t> order, std::vector<quat> rest, const Build& build)
    : binds_(std::move(binds)), parents_(std::move(parents)), order_(std::move(order)), rest_(std::move(rest)),
      from_(library.build()), to_(build), scale_(build.leg / from_.leg) {}

Mapping::Target Mapping::apply(const Library& library, const Pose& pose, vec3 hips, float stretch, vec2 heading,
                               std::span<quat> world) const {
    // Orientation warping no espaço da raiz (+X esquerda, +Z frente): quando o corpo avança ou recua em
    // diagonal, gira o quadril e as pernas até ±0,56 rad (~32°) para o resíduo angular em relação a +Z/-Z,
    // esmaecendo até 0 perto do deslocamento lateral puro (onde entram os clipes SW/SR) e sendo exatamente 0
    // em heading = (0, 1) ou (0, -1). A coluna (Chest..Chest4) contrarrotaciona -warpYaw em 4 passos iguais,
    // mantendo Chest4, ombros, braços e cabeça apontados para o `facing`.
    const float headingLen = glm::length(heading);
    const vec2 dir = headingLen > .5f ? heading / headingLen : vec2{0.f, 1.f};
    float warpYaw = 0.f;
    if (headingLen > .5f) {
        constexpr float MaxWarp = .56f;
        if (dir.y > .25f) {
            const float fade = std::clamp((dir.y - .25f) / .30f, 0.f, 1.f);
            warpYaw = std::clamp(std::atan2(dir.x, dir.y), -MaxWarp, MaxWarp) * fade;
        } else if (dir.y < -.25f) {
            const float fade = std::clamp((-dir.y - .25f) / .30f, 0.f, 1.f);
            warpYaw = std::clamp(std::atan2(-dir.x, -dir.y), -MaxWarp, MaxWarp) * fade;
        }
    }
    const quat warp = glm::angleAxis(warpYaw, vec3{0.f, 1.f, 0.f});
    const quat counter = glm::angleAxis(-.25f * warpYaw, vec3{0.f, 1.f, 0.f});

    std::array<quat, Joints> turned;
    std::array<vec3, Joints> at;
    turned[Hips] = warp * pose[Hips];
    at[Hips] = warp * hips;
    for (uint32_t j = 1; j < Joints; ++j) {
        const auto up = uint32_t(library.parents()[j]);
        turned[j] = turned[up] * pose[j];
        if (j >= Chest && j <= Chest4) turned[j] = counter * turned[j];
        at[j] = at[up] + turned[up] * library.offsets()[j];
    }
    for (uint32_t b : order_) {
        const auto& [joint, correction] = binds_[b];
        const int32_t up = parents_[b];
        world[b] = joint != None ? turned[joint] * correction : up >= 0 ? world[size_t(up)] * rest_[b] : rest_[b];
    }
    // Perna de outro tamanho, pé de outra altura: o que se conserva é a flexão do joelho e a sola no chão.
    const auto place = [&](vec3 p) {
        return vec3{p.x * scale_, to_.ankle + (p.y - from_.ankle) * scale_, p.z * scale_};
    };
    Target target;
    target.hips = place(at[Hips] - vec3{0.f, from_.drop, 0.f}) + vec3{0.f, to_.drop, 0.f};
    if (stretch > 1.15f) target.hips.y -= (stretch - 1.15f) * .08f * to_.leg;
    for (size_t i = 0; i < 2; ++i) {
        vec3 ankle = place(at[i ? RightAnkle : LeftAnkle]);
        const vec2 longer = headingLen > .5f ? dir * (glm::dot(vec2{ankle.x, ankle.z}, dir) * (stretch - 1.f)) : vec2{0.f};
        target.ankles[i] = ankle + vec3{longer.x, 0.f, longer.y};
    }
    return target;
}
}
