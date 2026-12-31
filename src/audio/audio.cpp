#include "audio.hpp"
#include "acoustics.hpp"
#include "utterance.hpp"
#include "../app/packages.hpp"
#include "../world/height_grid.hpp"
#include "../world/navigation.hpp"

#include <SDL3/SDL.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include "../platform/mapped_file.hpp"
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
namespace {

constexpr int sampleRate = 48000;
constexpr float loopAttack = .13f;
constexpr float loopRelease = .22f;
constexpr float oneShotNear = 1.3f;
constexpr float oneShotFar = 15.f;
constexpr float loopNear = 1.f;
constexpr float loopFar = 500.f;
constexpr float rainBase = .55f;
constexpr float rainVolume = .3f;
constexpr float thunderBlend = .45f;
constexpr float softCutoff = 900.f;
constexpr glm::vec3 up{0, 1, 0};
constexpr float hearingRange = 16.f;    // Além disso só chega o que atravessa em linha reta.
constexpr float hearingStep = .25f;     // Quanto o ouvinte anda antes de refazer o caminho do som.
constexpr float hearingJump = 2.f;      // Daí em diante é outro lugar, não um passo.
constexpr int hearingBudget = 8192;     // Células por quadro.
constexpr float rainSpacing = 2.f;
constexpr float rainMargin = .6f;
constexpr std::size_t rainBudget = 2;   // Pontos de chuva revistos por quadro.

// Reserva física permanente; só a faixa aberta participa da cópia e da mistura.
constexpr std::size_t shotPool = 48, uiPool = 16, loopPool = 64, effectPool = 24;

constexpr int block = 1024;             // Quadros misturados de cada vez.
constexpr float roomLevel = .1f;        // Do campo que o cômodo sustenta para a mistura; o real cobriria a fala.
constexpr float roomLoudest = .7f;
constexpr float nearRoom = .6f, farRoom = .8f; // O som de outro cômodo se divide entre os dois, em energia.
constexpr float overhead = 1.6f;        // Reforço de agudos de quem está em cima.
constexpr float overheadCutoff = 4500.f;
constexpr float acousticCutoffHz = 22000.f;
// Vão fechado em volta da cabeça: cabine ou escombros.
constexpr Acoustics::Reverb enclosure{{.14f, .10f, .06f}, 1.2f};

// Como um corpo soa ao se apoiar em cada material: o toque e o arrasto, com o nível que iguala os clipes.
struct Touch {
    const char* clip;
    float level, pitch, cutoff; // cutoff 0: sem abafar.
    float scrape, scrapeCutoff;
};
// A ordem é a de SoundMaterialId; o último é a terra.
constexpr Touch touches[] = {
    {"step_tile", 3.2f, 1.f, 0.f, .20f, 7000.f},
    {"step_wood", 1.5f, 1.f, 0.f, .16f, 3800.f},
    {"step_tile", 2.6f, 1.7f, 0.f, .12f, 11000.f},
    {"step_ground", .5f, .9f, 900.f, .16f, 1300.f},
    {"field_impact_metal", .55f, 1.2f, 0.f, .18f, 0.f},
    {"step_ground", .7f, 1.f, 0.f, .12f, 2600.f},
};
// O que a posição muda no toque e no arrasto: na parede o corpo raspa; no teto a laje ressoa grave e range.
struct Side { float level, pitch, scrape, scrapePitch; };
constexpr Side onFloor{1.f, 1.f, 1.f, 1.f}, onWall{.65f, 1.18f, 1.9f, 1.15f}, onCeiling{.95f, .74f, 1.5f, .82f};

struct Stereo {
    float left = 0;
    float right = 0;
};

float noise(std::uint32_t& seed)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return static_cast<float>(seed >> 8) * (1.f / 8388608.f) - 1.f;
}

float follow(float& state, float target, float coefficient)
{
    state += (target - state) * coefficient;
    return state;
}

float pulse(float time, float attack, float duration)
{
    return std::max(0.f, std::min({time / attack, 1.f, (duration - time) / (duration - attack)}));
}

void mix(float* frame, int channels, float sample, Stereo gain)
{
    if (channels == 1) {
        frame[0] += .5f * sample * (gain.left + gain.right);
    } else {
        frame[0] += sample * gain.left;
        frame[1] += sample * gain.right;
    }
}

float lowPassCoefficient(float cutoffHz, float dt)
{
    const float x = 6.2831853f * std::max(0.f, cutoffHz) * dt;
    return std::clamp(x / (1.f + x), 0.f, 1.f);
}

bool within(glm::vec2 p, glm::vec2 low, glm::vec2 high)
{
    return p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y;
}

// Chão pintado sob o pé, sem laje nem escada por cima e com a grade na altura do pé.
std::optional<GroundSample> paintedGround(const Room& room, glm::vec3 foot)
{
    const HeightGrid* grid = room.heightGrid.get();
    if (!grid || grid->palette.empty()) return std::nullopt;
    const glm::vec2 at{foot.x, foot.z};
    const bool structure = std::ranges::any_of(room.flights,[&](const auto& flight) { return onFlight(flight,at); }) ||
        room.slabsAlong(at,at,0,[&](int i) { return within(at,room.slabs[i].low,room.slabs[i].high); });
    if (structure) return std::nullopt;
    const auto ground = grid->sample(room.terrainXZ(at));
    if (!ground || std::abs(ground->height-foot.y) > .15f) return std::nullopt;
    return ground;
}

float panFactor(glm::vec3 source, glm::vec3 eye, glm::vec3 right)
{
    const auto d = source - eye;
    // Quem passa por cima vai ao centro; o que está embaixo, como os próprios passos, mantém o lado.
    const float above = std::max(0.f, d.y);
    const float reach = std::sqrt(d.x * d.x + d.z * d.z + above * above);
    return .85f * std::clamp(glm::dot(d, right) / std::max(reach, .22f), -1.f, 1.f);
}

Stereo panGains(float pan)
{
    return {std::sqrt(.5f * (1.f - pan)), std::sqrt(.5f * (1.f + pan))};
}

float logRolloff(float distance, float nearDistance, float farDistance)
{
    if (!(distance > nearDistance)) return 1.f;
    if (distance >= farDistance) return 0.f;
    return std::clamp(1.f - std::log(distance / nearDistance) / std::log(farDistance / nearDistance), 0.f, 1.f);
}

bool validUtf8(const unsigned char* bytes, std::size_t size)
{
    std::size_t i = 0;
    while (i < size) {
        const unsigned char lead = bytes[i];
        if (lead < 0x80) {
            ++i;
            continue;
        }
        int extra;
        unsigned codepoint;
        if ((lead & 0xE0) == 0xC0) {
            extra = 1;
            codepoint = lead & 0x1F;
            if (codepoint < 2) return false;
        } else if ((lead & 0xF0) == 0xE0) {
            extra = 2;
            codepoint = lead & 0x0F;
        } else if ((lead & 0xF8) == 0xF0) {
            extra = 3;
            codepoint = lead & 0x07;
            if (codepoint > 4) return false;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(extra) >= size) return false;
        for (int j = 1; j <= extra; ++j) {
            const unsigned char trail = bytes[i + static_cast<std::size_t>(j)];
            if ((trail & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (trail & 0x3F);
        }
        if (extra == 2 && (codepoint < 0x800 || (codepoint >= 0xD800 && codepoint <= 0xDFFF))) return false;
        if (extra == 3 && (codepoint < 0x10000 || codepoint > 0x10FFFF)) return false;
        i += static_cast<std::size_t>(extra) + 1;
    }
    return true;
}

struct Listener {
    glm::vec3 eye{0};
    glm::vec3 right{1, 0, 0};
    float rain = 0;
    bool muted = false;
};

// Como uma fonte chega: direto a cada ouvido e quanto dela enche o cômodo do ouvinte e o dela.
struct Path {
    Stereo gain{};
    float cutoff = 1.f;
    float here = 0.f, beyond = 0.f;
    float above = 0.f; // De 0 a 1, no alto da cabeça.

    void approach(const Path& target, float blend)
    {
        gain.left = follow(gain.left, target.gain.left, blend);
        gain.right = follow(gain.right, target.gain.right, blend);
        cutoff = follow(cutoff, target.cutoff, blend);
        here = follow(here, target.here, blend);
        beyond = follow(beyond, target.beyond, blend);
    }
};

Path spread(const Listener& listener, const Acoustics::Sound& sound, float gain)
{
    const Stereo panned = panGains(panFactor(sound.position, listener.eye, listener.right));
    const auto d = sound.position - listener.eye;
    // A orelha realça os agudos do que vem de cima; exagerado, para distinguir teto de piso a alguns metros.
    const float above = std::clamp(1.6f * d.y / std::max(glm::length(d), .3f), 0.f, 1.f);
    return {{panned.left * gain, panned.right * gain}, sound.cutoff, 0.f, 0.f, above};
}

// Cauda de um cômodo: rede de oito atrasos realimentados. A cada volta o sinal perde, por faixa, o que o
// lugar absorve nesse tempo, e por isso o tempo de queda sai igual ao calculado. A energia da resposta é
// sempre 1; quem dá o volume é o nível do cômodo.
class Tail {
public:
    void aim(const Acoustics::Reverb& to, float dt)
    {
        const auto keep = [&](int i, float seconds) {
            return seconds > .02f ? std::exp(-6.9078f * static_cast<float>(lengths[i]) * dt / seconds) : 0.f;
        };
        float energy = 0.f;
        for (int i = 0; i < lines; ++i) {
            const float low = keep(i, to.seconds.x), middle = keep(i, to.seconds.y), high = keep(i, to.seconds.z);
            goal.all[i] = high;
            goal.treble[i] = middle - high;
            goal.bass[i] = low - middle;
            energy += middle * middle * (1.f / lines);
        }
        goal.wet = energy > 1e-9f ? std::min(roomLoudest, roomLevel * to.level) *
                                        std::sqrt(.5f * (1.f - energy) / energy) : 0.f;
        if (!awake) now = goal;
    }

    void clear()
    {
        if (!awake) return;
        for (auto& line : memory) line.fill(0.f);
        for (auto& line : spreading) line.fill(0.f);
        slow.fill(0.f);
        quick.fill(0.f);
        quiet = 0;
        awake = false;
    }

    void render(const float* in, float* out, int frames, int channels, float dt)
    {
        const auto loud = [](const float* from, int count) {
            float most = 0.f;
            for (int i = 0; i < count; ++i) most = std::max(most, std::abs(from[i]));
            return most > silent;
        };
        const bool fed = loud(in, frames);
        if (!awake && !fed) return;
        awake = true;
        const float blend = 1.f - std::exp(-static_cast<float>(stride) * dt / glide);
        const float bass = lowPassCoefficient(500.f, dt), treble = lowPassCoefficient(2200.f, dt);
        float heard = 0.f;
        for (int from = 0; from < frames; from += stride) {
            const int count = std::min(stride, frames - from);
            for (int i = 0; i < lines; ++i) {
                now.all[i] += (goal.all[i] - now.all[i]) * blend;
                now.treble[i] += (goal.treble[i] - now.treble[i]) * blend;
                now.bass[i] += (goal.bass[i] - now.bass[i]) * blend;
            }
            const float step = (goal.wet - now.wet) * blend / static_cast<float>(count);
            for (int f = from; f < from + count; ++f, ++head) {
                float source = in[f];
                for (std::size_t k = 0; k < spreading.size(); ++k) {
                    float& past = spreading[k][head % spreads[k]];
                    const float blurred = past - .6f * source;
                    past = source + .6f * blurred;
                    source = blurred;
                }
                std::array<float, lines> x;
                for (int i = 0; i < lines; ++i)
                    x[i] = memory[i][(head - static_cast<unsigned>(lengths[i])) & mask];
                for (int i = 0; i < lines; ++i) {
                    slow[i] += (x[i] - slow[i]) * bass;
                    quick[i] += (x[i] - quick[i]) * treble;
                    x[i] = now.all[i] * x[i] + now.treble[i] * quick[i] + now.bass[i] * slow[i];
                }
                // Cada ouvido soma as linhas com sinais próprios: as duas caudas não se parecem.
                now.wet += step;
                const float left = now.wet * (x[0] + x[1] - x[2] + x[3] + x[4] - x[5] - x[6] - x[7]);
                const float right = now.wet * (x[0] - x[1] + x[2] + x[3] - x[4] - x[5] + x[6] - x[7]);
                heard = std::max({heard, std::abs(left), std::abs(right)});
                mix(out + f * channels, channels, 1.f, {left, right});
                // Hadamard: toda linha alimenta todas, sem ganhar nem perder energia.
                for (int span = 1; span < lines; span *= 2)
                    for (int i = 0; i < lines; i += 2 * span)
                        for (int k = i; k < i + span; ++k) {
                            const float a = x[k], b = x[k + span];
                            x[k] = a + b;
                            x[k + span] = a - b;
                        }
                for (int i = 0; i < lines; ++i)
                    memory[i][head & mask] = .35355339f * (x[i] + (i & 1 ? -source : source));
            }
        }
        // Calada por mais que uma volta inteira, para de custar.
        quiet = fed || heard > silent ? 0 : quiet + frames;
        if (quiet > 2 * static_cast<int>(length)) clear();
    }

private:
    static constexpr int lines = 8, stride = 16;
    static constexpr unsigned length = 2048, mask = length - 1;
    static constexpr float glide = .12f;    // Segundos para chegar ao cômodo novo.
    static constexpr float silent = 1e-6f;
    static constexpr std::array<int, lines> lengths{487, 617, 743, 887, 1061, 1277, 1523, 1811};
    static constexpr std::array<unsigned, 2> spreads{113, 337};
    // Agudos em `all`; `treble` e `bass` somam a diferença das faixas de baixo.
    struct Decay {
        std::array<float, lines> all{}, treble{}, bass{};
        float wet = 0.f;
    } now, goal;
    std::array<std::array<float, length>, lines> memory{};
    std::array<std::array<float, 337>, 2> spreading{};
    std::array<float, lines> slow{}, quick{};
    unsigned head = 0;
    int quiet = 0;
    bool awake = false;
};

template<class T>
T nextSerial(T& counter)
{
    if (++counter == 0) counter = 1;
    return counter;
}

struct PackClip {
    mutable uint8_t checked = 0; // 0 ainda não usado, 1 válido, 2 inválido.
    std::uint8_t kind = 0;
    std::uint8_t actor = 255;
    std::uint16_t blockAlign = 0;
    std::uint16_t flags = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t sampleCount = 0;
    std::uint32_t dataBytes = 0;
    std::uint32_t samplesPerBlock = 0;
    std::uint32_t blockCount = 0;
    std::size_t dataOffset = 0;
    std::size_t mouthOffset = 0; // Só falas: quadros da boca, 4 bytes cada, a 50 por segundo.
    std::uint32_t mouthFrames = 0;
    std::string name;
};

struct Pack {
    explicit Pack(const std::filesystem::path& path) : file(path, 256 * 1024 * 1024), bytes(file.view()) {}
    MappedFile file;
    std::span<const unsigned char> bytes;
    std::vector<PackClip> clips;

    bool parse()
    {
        const std::size_t size = bytes.size();
        if (size < 16 || std::memcmp(bytes.data(), "VAUDIO03", 8) != 0) return false;
        std::size_t pos = 8;
        const auto u8 = [&](std::uint8_t& value) -> bool {
            if (pos >= size) return false;
            value = bytes[pos++];
            return true;
        };
        const auto u16 = [&](std::uint16_t& value) -> bool {
            if (size - pos < 2) return false;
            value = std::uint16_t(bytes[pos]) | (std::uint16_t(bytes[pos+1]) << 8);
            pos += 2;
            return true;
        };
        const auto u32 = [&](std::uint32_t& value) -> bool {
            if (size - pos < 4) return false;
            value = std::uint32_t(bytes[pos]) | (std::uint32_t(bytes[pos+1]) << 8) |
                    (std::uint32_t(bytes[pos+2]) << 16) | (std::uint32_t(bytes[pos+3]) << 24);
            pos += 4;
            return true;
        };

        std::uint32_t clipCount = 0;
        if (!u32(clipCount)) return false;
        if (clipCount > (size - pos) / 20) return false;
        clips.reserve(clipCount);
        for (std::uint32_t i = 0; i < clipCount; ++i) {
            std::uint8_t kind = 0, actor = 0;
            std::uint16_t nameBytes = 0, blockAlign = 0, flags = 0;
            std::uint32_t rate = 0, sampleCount = 0, dataBytes = 0;
            if (!u8(kind) || !u8(actor) || !u16(nameBytes) || !u32(rate) || !u32(sampleCount) ||
                !u16(blockAlign) || !u16(flags) || !u32(dataBytes)) return false;
            if (kind > 1) return false;
            if (kind == 0) {
                if (actor != 255) return false;
            } else if (actor == 255) {
                return false;
            }
            if (rate == 0 || rate > 384000 || (flags & ~std::uint16_t(1)) != 0) return false;
            if (blockAlign < 4) return false;
            const std::uint32_t samplesPerBlock = (std::uint32_t(blockAlign) - 4u) * 2u + 1u;
            const std::uint64_t blocks = (static_cast<std::uint64_t>(sampleCount) + samplesPerBlock - 1u) / samplesPerBlock;
            const std::uint64_t expected = blocks * static_cast<std::uint64_t>(blockAlign);
            if (expected != dataBytes || blocks > 0xFFFFFFFFull) return false;
            if (nameBytes > size - pos) return false;
            PackClip clip{};
            clip.kind = kind;
            clip.actor = actor;
            clip.blockAlign = blockAlign;
            clip.flags = flags;
            clip.sampleRate = rate;
            clip.sampleCount = sampleCount;
            clip.dataBytes = dataBytes;
            clip.samplesPerBlock = samplesPerBlock;
            clip.blockCount = static_cast<std::uint32_t>(blocks);
            if (nameBytes) clip.name.assign(reinterpret_cast<const char*>(bytes.data() + pos), nameBytes);
            pos += nameBytes;
            if (kind == 0) {
                for (unsigned char c : clip.name)
                    if (c > 0x7F) return false;
            } else if (!validUtf8(reinterpret_cast<const unsigned char*>(clip.name.data()), clip.name.size())) {
                return false;
            }
            if (dataBytes > size - pos) return false;
            clip.dataOffset = pos;
            pos += dataBytes;
            if (kind == 1) {
                const std::uint64_t frames = (std::uint64_t(clip.sampleCount) * 50 + clip.sampleRate - 1) / clip.sampleRate;
                if (frames * 4 > size - pos) return false;
                clip.mouthOffset = pos;
                clip.mouthFrames = static_cast<std::uint32_t>(frames);
                pos += frames * 4;
            }
            clips.push_back(std::move(clip));
        }
        return pos == size;
    }

    // Valida e traz as páginas do som solicitado, não as de todas as falas na abertura.
    const PackClip* validated(const PackClip& clip) const
    {
        std::atomic_ref state(clip.checked);
        auto result = state.load(std::memory_order_relaxed);
        if (!result) {
            result = 1;
            for (std::uint32_t b = 0; b < clip.blockCount; ++b) {
                const auto* header = bytes.data() + clip.dataOffset + std::size_t(b) * clip.blockAlign;
                if (header[2] > 88 || header[3] != 0) { result = 2; break; }
            }
            state.store(result, std::memory_order_relaxed);
        }
        return result == 1 ? &clip : nullptr;
    }

    const PackClip* findEffect(std::string_view name) const
    {
        for (const auto& clip : clips)
            if (clip.kind == 0 && std::string_view(clip.name) == name) return validated(clip);
        return nullptr;
    }

    const PackClip* findVoice(int actor, std::string_view wanted) const
    {
        for (const auto& clip : clips)
            if (clip.kind == 1 && static_cast<int>(clip.actor) == actor && std::string_view(clip.name) == wanted)
                return validated(clip);
        return nullptr;
    }
};

// Boca da fala no instante `seconds` do clipe: interpola os quadros, cada um com centro em (i+.5)/50 s.
Utterance mouthAt(const Pack& pack, const PackClip& clip, double seconds)
{
    Utterance out;
    out.known = true;
    const double length = static_cast<double>(clip.sampleCount) / static_cast<double>(clip.sampleRate);
    if (!(seconds >= 0.) || seconds >= length || clip.mouthFrames == 0) return out;
    const double at = seconds * 50. - .5;
    const std::size_t last = clip.mouthFrames - 1;
    const std::size_t i = at <= 0. ? 0 : std::min(last, static_cast<std::size_t>(at));
    const std::size_t j = std::min(last, i + 1);
    const float t = static_cast<float>(std::clamp(at - static_cast<double>(i), 0., 1.));
    const unsigned char* a = pack.bytes.data() + clip.mouthOffset + i * 4;
    const unsigned char* b = pack.bytes.data() + clip.mouthOffset + j * 4;
    const auto curve = [&](int k) { return (a[k] + (b[k] - a[k]) * t) / 255.f; };
    out.open = curve(0);
    out.lips = 2.f * curve(1) - 1.f;
    out.shut = curve(2);
    out.stress = curve(3);
    return out;
}

constexpr std::array<int, 89> stepTable{
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

constexpr std::array<int8_t, 16> stepIndexTable{
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

struct ImaDecoder {
    const PackClip* clip = nullptr;
    const std::uint8_t* data = nullptr;
    std::uint32_t index = 0;
    int predictor = 0;
    int stepIndex = 0;
    bool valid = false;

    void beginBlock()
    {
        const std::size_t block = static_cast<std::size_t>(index / clip->samplesPerBlock);
        const std::uint8_t* header = data + block * clip->blockAlign;
        const unsigned raw = unsigned(header[0]) | (unsigned(header[1]) << 8);
        predictor = raw < 32768 ? int(raw) : int(raw) - 65536;
        stepIndex = std::clamp(int(header[2]), 0, 88);
    }

    void begin(const Pack* pack, const PackClip* value)
    {
        clip = value;
        index = 0;
        predictor = 0;
        stepIndex = 0;
        valid = false;
        data = nullptr;
        if (!pack || !value || value->sampleCount == 0 || value->samplesPerBlock == 0 ||
            value->blockAlign < 4 || value->dataOffset > pack->bytes.size() ||
            value->dataBytes > pack->bytes.size() - value->dataOffset) return;
        data = pack->bytes.data() + value->dataOffset;
        beginBlock();
        valid = true;
    }

    std::int16_t next()
    {
        if (!valid || !clip || index >= clip->sampleCount) return 0;
        const std::uint32_t offset = index % clip->samplesPerBlock;
        if (offset == 0) {
            beginBlock();
            ++index;
            return static_cast<std::int16_t>(predictor);
        }
        const std::uint32_t nibbleIndex = offset - 1u;
        const std::uint8_t byte = data[static_cast<std::size_t>(index / clip->samplesPerBlock) * clip->blockAlign +
                                       4u + nibbleIndex / 2u];
        const int nibble = (nibbleIndex & 1u) ? (byte >> 4) : (byte & 0x0F);
        const int step = stepTable[stepIndex];
        int difference = step >> 3;
        if (nibble & 4) difference += step;
        if (nibble & 2) difference += step >> 1;
        if (nibble & 1) difference += step >> 2;
        predictor += (nibble & 8) ? -difference : difference;
        predictor = std::clamp(predictor, -32768, 32767);
        stepIndex = std::clamp(stepIndex + int(stepIndexTable[nibble]), 0, 88);
        ++index;
        return static_cast<std::int16_t>(predictor);
    }

    void seek(const Pack* pack, const PackClip* value, std::uint32_t sample)
    {
        begin(pack, value);
        if (!clip || clip->samplesPerBlock == 0) return;
        if (sample >= clip->sampleCount) {
            index = sample;
            return;
        }
        if (sample == 0) return;
        index = (sample / clip->samplesPerBlock) * clip->samplesPerBlock;
        while (index < sample) next();
    }
};

struct Reader {
    ImaDecoder decoder;
    const PackClip* clip = nullptr;
    std::uint32_t nextIndex = 0;
    bool loop = false;

    void init(const Pack* pack, const PackClip* value, bool looped)
    {
        clip = value;
        loop = looped && value != nullptr;
        nextIndex = 0;
        decoder.begin(pack, value);
    }

    void seek(const Pack* pack, const PackClip* value, std::uint32_t sample)
    {
        clip = value;
        if (!clip || clip->sampleCount == 0) {
            nextIndex = 0;
            decoder.begin(pack, nullptr);
            return;
        }
        if (sample >= clip->sampleCount) {
            if (loop) {
                sample %= clip->sampleCount;
            } else {
                nextIndex = clip->sampleCount;
                decoder.begin(pack, clip);
                return;
            }
        }
        decoder.seek(pack, clip, sample);
        nextIndex = sample;
    }

    float next(const Pack* pack)
    {
        if (!clip || clip->sampleCount == 0) return 0.f;
        const std::uint32_t index = nextIndex;
        if (!loop && index >= clip->sampleCount) return 0.f;
        if (loop) {
            nextIndex = index + 1;
            if (nextIndex >= clip->sampleCount) nextIndex = 0;
        } else {
            nextIndex = index + 1;
        }
        const float value = static_cast<float>(decoder.next());
        if (index + 1 == clip->sampleCount) decoder.seek(pack, clip, 0);
        return value * (1.f / 32768.f);
    }
};

struct Resampler {
    const Pack* pack = nullptr;
    const PackClip* clip = nullptr;
    Reader reader{};
    double cursor = 0;
    std::uint32_t cacheIndex = 0;
    float cacheA = 0, cacheB = 0;
    bool primed = false;
    bool loop = false;

    void init(const Pack* valuePack, const PackClip* valueClip, double start, bool looped)
    {
        pack = valuePack;
        clip = valueClip;
        cursor = start;
        loop = looped && valueClip != nullptr;
        reader.init(pack, clip, loop);
        cacheIndex = 0;
        cacheA = cacheB = 0;
        primed = false;
        if (loop && clip && clip->sampleCount > 0) {
            const double length = static_cast<double>(clip->sampleCount);
            cursor = std::clamp(cursor, 0., length - 1.);
        }
    }

    void seek(const Pack* valuePack, const PackClip* valueClip, std::uint32_t sample)
    {
        pack = valuePack;
        clip = valueClip;
        reader.seek(pack, clip, sample);
        cursor = static_cast<double>(sample);
        cacheIndex = sample;
        cacheA = cacheB = 0;
        primed = false;
    }

    bool sample(double advance, float& out)
    {
        if (!clip || clip->sampleCount == 0) return false;
        if (!(cursor >= 0.)) return false;
        if (!loop && cursor >= static_cast<double>(clip->sampleCount)) return false;
        const double length = static_cast<double>(clip->sampleCount);
        if (loop && cursor >= length) {
            cursor = std::fmod(cursor, length);
            if (cursor < 0.) cursor += length;
        }
        const auto index = static_cast<std::uint32_t>(cursor);
        float fraction = static_cast<float>(cursor - static_cast<double>(index));
        if (!loop && index + 1 >= clip->sampleCount) fraction = 0.f;
        if (!primed) {
            reader.seek(pack, clip, index);
            cacheA = reader.next(pack);
            cacheB = reader.next(pack);
            cacheIndex = index;
            primed = true;
        } else if (index == cacheIndex + 1) {
            cacheA = cacheB;
            cacheB = reader.next(pack);
            cacheIndex = index;
        } else if (index != cacheIndex) {
            reader.seek(pack, clip, index);
            cacheA = reader.next(pack);
            cacheB = reader.next(pack);
            cacheIndex = index;
        }
        out = cacheA + (cacheB - cacheA) * fraction;
        cursor += advance;
        return true;
    }
};

struct ShotInbox {
    const PackClip* clip = nullptr;
    glm::vec3 position{0};
    Path path{};
    float level = 0.f;
    float pitch = 1.f;
    float delay = 0.f;
    float extraCutoff = 0.f;
    bool active = false;
    std::uint64_t serial = 0;
};

struct ShotMixer {
    Resampler resampler;
    Path path{};
    float delay = 0.f;
    float filter = 0.f;
    float body = 0.f; // Sem os agudos que a altura realça.
    std::uint64_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct UiInbox {
    const PackClip* clip = nullptr;
    float level = 0.f;
    bool active = false;
    std::uint64_t serial = 0;
};

struct UiMixer {
    Resampler resampler;
    std::uint64_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct LoopInbox {
    const PackClip* clip = nullptr;
    glm::vec3 position{0};
    Path path{};
    double startSample = 0.;
    float level = 0.f;
    float pitch = 1.f;
    float farDistance = loopFar;
    float pause = 0.f; // Silêncio médio entre duas vezes, em segundos; 0 emenda.
    bool spatial = true;
    bool release = false;
    bool active = false;
    std::uint32_t id = 0;
};

struct LoopMixer {
    Resampler resampler;
    Path path{};
    float filter = 0.f;
    float wait = 0.f; // Segundos até a próxima vez.
    std::uint32_t seed = 1;
    std::uint32_t id = 0;
    bool active = false;
    bool finished = false;
};

struct EffectInbox {
    glm::vec3 position{0};
    Path path{};
    std::uint32_t seed = 1;
    int kind = 0;
    float level = 1.f;
    bool active = false;
    std::uint64_t serial = 0;
};

struct EffectMixer {
    Path path{};
    float filter = 0.f;
    float age = 0.f;
    float phase = 0.f;
    float low = 0.f;
    std::uint32_t seed = 1;
    int kind = 0;
    std::uint64_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct VoiceInbox {
    const PackClip* clip = nullptr;
    double startSample = 0.;
    glm::vec3 position{0};
    Path path{};
    int actor = -1;
    double heard = 0.; // Segundos do clipe onde começou o último bloco misturado.
    double span = 0.; // Duração desse bloco, em segundos.
    std::uint64_t stamp = 0; // SDL_GetTicksNS() quando o bloco foi misturado.
    bool playing = false;
    std::uint64_t serial = 0;
};

struct VoiceMixer {
    Resampler resampler;
    Path path{};
    float filter = 0.f;
    double heard = 0.;
    double span = 0.;
    std::uint64_t stamp = 0;
    std::uint64_t serial = 0;
    bool active = false;
    bool finished = false;
};

template<class T, std::size_t Limit>
class SoundSlots {
    std::array<T, Limit> slots{};
    PoolStats stats{0, Limit/2, Limit};
public:
    T* begin() { return slots.data(); }
    T* end() { return begin() + size(); }
    std::size_t size() const { return stats.capacity; }
    T& operator[](std::size_t i) { return slots[i]; }
    const T& operator[](std::size_t i) const { return slots[i]; }
    SoundSlots& operator=(const SoundSlots& source) {
        stats = source.stats;
        std::copy_n(source.slots.begin(), size(), begin());
        return *this;
    }
    PoolStats usage() const {
        auto out = stats;
        for (std::size_t i = 0; i < size(); ++i) out.active += slots[i].active;
        return out;
    }
    void stale() { ++stats.stale; }
    void reset(T& slot) {
        if (slot.active) ++stats.resets;
        slot = T{};
    }
    void clear() { for (auto& slot : *this) reset(slot); }
    T* acquire() {
        for (auto& slot : *this) if (!slot.active) return &slot;
        if (size() == Limit) { ++stats.saturated; return nullptr; }
        const auto first = size();
        stats.capacity = std::min(Limit, first + Limit/4);
        ++stats.expansions;
        return &slots[first];
    }
    T& acquireOrSteal() {
        if (auto* free = acquire()) return *free;
        auto& oldest = *std::min_element(begin(),end(),[](const T& a,const T& b) { return a.serial < b.serial; });
        reset(oldest);
        return oldest;
    }
};

struct InboxSnapshot {
    Listener listener{};
    bool paused = false;
    Audio::Volumes volumes{};
    std::uint64_t generation = 1;
    std::array<LoopInbox, 2> rain{}; // Um por ouvido.
    std::array<LoopInbox, Room::maxSounds> environmentLoops{};
    SoundSlots<LoopInbox, loopPool> loops{};
    SoundSlots<ShotInbox, shotPool> shots{};
    ShotInbox thunderShot{};
    SoundSlots<UiInbox, uiPool> uiShots{};
    SoundSlots<EffectInbox, effectPool> effects{};
    LoopInbox feedbackLoop{};
    VoiceInbox voice{};
    VehicleSound vehicle{};
    Stereo vehicleGain{};
    Acoustics::Reverb here{}, beyond{}; // O cômodo do ouvinte e o das fontes que estão em outros.
};

// Fonte cujo caminho é recalculado no quadro; os ponteiros são de vagas fixas da caixa de entrada.
struct Pending {
    enum class Kind : std::uint8_t { Case, Shot, Loop };
    Path* path = nullptr;
    const std::uint64_t* serial = nullptr;
    const std::uint32_t* id = nullptr;
    std::uint64_t generation{};
    glm::vec3 position{0};
    float level = 0.f, farDistance = loopFar;
    Kind kind = Kind::Case;
    bool spatial = true;
    Path result{};
};

// O som de fora chega de todos os lados da casa: portas, janelas e rombos o deixam entrar.
struct Exterior {
    struct Point {
        glm::vec3 position;
        Acoustics::Sound sound;
    };
    std::vector<Point> points;
    std::size_t next = 0;
    Path result{{.7071f, .7071f}};

    void place(const Room& room, const Acoustics::Area& area)
    {
        points.clear();
        next = 0;
        if (room.zones.empty()) return;
        glm::vec2 low = area.high, high = area.low;
        std::vector<float> floors;
        for (const auto& zone : room.zones) {
            if (glm::any(glm::lessThan(zone.low, area.low)) || glm::any(glm::greaterThan(zone.high, area.high))) continue;
            low = glm::min(low, zone.low);
            high = glm::max(high, zone.high);
            if (std::ranges::find(floors, zone.floor) == floors.end()) floors.push_back(zone.floor);
        }
        low -= rainMargin;
        high += rainMargin;
        const auto along = [&](glm::vec2 a, glm::vec2 b, float height) {
            const int count = std::max(1, static_cast<int>(glm::distance(a, b) / rainSpacing));
            for (int i = 0; i < count; ++i) {
                const glm::vec2 p = a + (b - a) * (static_cast<float>(i) / static_cast<float>(count));
                points.push_back({{p.x, height, p.y}, {}});
            }
        };
        for (const float floor : floors) {
            const float height = floor + 1.5f;
            along(low, {high.x, low.y}, height);
            along({high.x, low.y}, high, height);
            along(high, {low.x, high.y}, height);
            along({low.x, high.y}, low, height);
        }
    }

    void combine(const Listener& listener)
    {
        if (points.empty()) return;
        float left = 0.f, right = 0.f, bright = 0.f, total = 0.f;
        for (const auto& point : points) {
            const auto d = point.position - listener.eye;
            const float weight = 1.f / (1.f + glm::dot(d, d));
            const auto heard = spread(listener, point.sound, point.sound.gain);
            const float l = weight * heard.gain.left * heard.gain.left;
            const float r = weight * heard.gain.right * heard.gain.right;
            left += l;
            right += r;
            bright += (l + r) * point.sound.cutoff;
            total += weight;
        }
        const float energy = left + right;
        result = {{std::sqrt(left / total), std::sqrt(right / total)},
                  energy > 1e-9f ? bright / energy : 1.f};
    }
};

} // namespace

struct Audio::State {
#ifdef VIGILIA_DEVELOPMENT
    const bool traceThunder = Audio::thunderTraceEnabled();
#endif
    // O pack é carregado uma única vez antes de registrar o callback; depois é somente leitura.
    std::shared_ptr<const Pack> pack;
    const PackClip* rainClip = nullptr;
    const PackClip* thunderClip = nullptr;
    const PackClip* stepTileClip = nullptr;
    const PackClip* stepWoodClip = nullptr;
    const PackClip* stepGroundClip = nullptr;
    const PackClip* feedbackClip = nullptr;

    // A casa e o caminho do som pertencem à thread principal; o mixer só recebe ganhos prontos.
    const Room* room = nullptr;
    const Acoustics* acoustics = nullptr;
    std::array<Acoustics::Field, 2> fields;
    std::size_t heard = 0;   // Campo em uso; o outro é o que está em construção.
    bool building = false;
    glm::vec3 ear{0};
    int place = Acoustics::outside; // Cômodo do ouvinte.
    bool enclosed = false;
    Acoustics::Reverb beyond{};     // O último cômodo alheio vale até as caudas dele acabarem.
    Exterior exterior;
    std::array<Pending, effectPool + shotPool + loopPool + Room::maxSounds + 2> pending{};
    std::size_t pendingCount = 0;

    // Caixa de entrada compartilhada sob trava curta; nunca segura trava durante oclusão ou mixagem.
    std::mutex inboxMutex;
    struct Inbox {
        InboxSnapshot data;
        std::uint32_t seed = 0x589d34e1u;
        std::uint32_t effectSeed = 0x638d153bu;
        std::uint64_t shotSerial = 0;
        std::uint64_t uiSerial = 0;
        std::uint64_t effectSerial = 0;
        std::uint32_t voiceSerial = 0;
        std::uint32_t feedbackSerial = 0;
        std::uint32_t rainSerial = 0;
        std::uint32_t envSerial = 0;
#ifdef VIGILIA_DEVELOPMENT
        ThunderStart thunderStart{};
#endif
    } inbox;

    // Estado exclusivo da thread de áudio (callback postmix).
    struct Mixer {
        InboxSnapshot snap;
        std::array<LoopMixer, 2> rain{};
        std::array<LoopMixer, Room::maxSounds> environmentLoops{};
        std::array<LoopMixer, loopPool> loops{};
        std::array<ShotMixer, shotPool> shots{};
        ShotMixer thunderShot{};
#ifdef VIGILIA_DEVELOPMENT
        int thunderOffset = -1;
#endif
        std::array<UiMixer, uiPool> uiShots{};
        std::array<EffectMixer, effectPool> effects{};
        LoopMixer feedbackLoop{};
        VoiceMixer voice{};
        struct Car {
            float motor = 0, horn = 0, skid = 0, radio = 0, hz = 0, low = 0;
            double phase = 0, hornPhase = 0, radioPhase = 0;
            std::uint32_t seed = 0x2545f491u;
            Stereo gain{};
        } car;
        // O que cada fonte manda aos dois cômodos no bloco atual.
        std::array<float, block> toHere{}, toBeyond{};
        Tail here, beyond;
        std::uint64_t generation = 0;
    } mixer;

    // O callback pertence ao aparelho; só a troca de partida aguarda o fim de um bloco inteiro.
    struct Output {
        std::mutex gate;
        State* active{};
    };
    std::unique_ptr<Output> sink;
    SDL_AudioStream* stream = nullptr;
    SDL_AudioDeviceID device = 0;
    bool initialized = false;
    bool registered = false;

    ~State()
    {
        if (registered) SDL_SetAudioPostmixCallback(device, nullptr, nullptr);
        if (stream) SDL_DestroyAudioStream(stream);
        if (initialized) SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }

    void load()
    {
        std::filesystem::path path;
        try { path = packagesDir() / "audio.pack"; }
        catch (const std::exception&) { return; }
        load(path);
    }

    bool load(const std::filesystem::path& path)
    {
        auto loaded = std::make_shared<Pack>(path);
        if (!loaded->parse()) return false;
        bind(std::move(loaded));
        return true;
    }

    void bind(std::shared_ptr<const Pack> clips)
    {
        pack = std::move(clips);
        if (!pack) return;
        rainClip = pack->findEffect("rain_loop");
        thunderClip = pack->findEffect("thunder_distant");
        stepTileClip = pack->findEffect("step_tile");
        stepWoodClip = pack->findEffect("step_wood");
        stepGroundClip = pack->findEffect("step_ground");
        feedbackClip = pack->findEffect("feedback_squeal");
        setupRainLocked();
    }

    // Mantém o caminho do som até o ouvinte. O primeiro sai inteiro; os seguintes, aos poucos.
    void listen(const Listener& listener)
    {
        ear = listener.eye;
        if (!acoustics) return;
        place = acoustics->place(ear);
        auto& current = fields[heard];
        const float moved = glm::distance(current.origin, ear);
        // A vista chegou a outra casa: até o campo novo ficar pronto, o som só atravessa as paredes.
        const bool elsewhere = !acoustics->fits(current);
        if (!current.complete || moved > hearingJump) {
            if (elsewhere) exterior.place(*room, acoustics->area());
            building = false;
            acoustics->start(current, ear, hearingRange);
            acoustics->expand(current, std::numeric_limits<int>::max());
            for (auto& point : exterior.points) point.sound = hear(point.position);
        } else {
            auto& next = fields[1 - heard];
            if (building ? !acoustics->fits(next) : elsewhere || moved > hearingStep || current.revision != acoustics->revision()) {
                if (elsewhere) exterior.place(*room, acoustics->area());
                acoustics->start(next, ear, hearingRange);
                building = true;
            }
            if (building && acoustics->expand(next, hearingBudget)) {
                heard = 1 - heard;
                building = false;
            }
            for (std::size_t i = 0; i < std::min(rainBudget, exterior.points.size()); ++i) {
                auto& point = exterior.points[exterior.next];
                point.sound = hear(point.position);
                exterior.next = (exterior.next + 1) % exterior.points.size();
            }
        }
        exterior.combine(listener);
    }

    Acoustics::Sound hear(glm::vec3 source)
    {
        if (!acoustics || !fields[heard].complete) return {1, 1, source};
        return acoustics->hear(fields[heard], ear, source);
    }

    // `rolloff` é a queda do som direto. A do cômodo é menor: de longe sobra mais dele que da fonte.
    Path arrive(const Listener& listener, const Acoustics::Sound& sound, glm::vec3 position, float level, float rolloff) const
    {
        Path path = spread(listener, sound, level * rolloff * sound.gain);
        if (!acoustics) return path;
        const float strength = level * std::sqrt(rolloff) * sound.gain;
        // Com a cabeça num vão fechado, só o que está junto dela soa ali dentro.
        const bool same = enclosed ? glm::distance(position, listener.eye) < 1.f : acoustics->place(position) == place;
        path.here = same ? strength : nearRoom * strength;
        path.beyond = same ? 0.f : farRoom * strength;
        return path;
    }

    Path caseSpatial(const Listener& listener, glm::vec3 position)
    {
        const auto sound = hear(position);
        const auto d = sound.position - listener.eye;
        return arrive(listener, sound, position, 1.f, 1.f / (1.f + .20f * glm::dot(d, d)));
    }

    Path pointSpatial(const Listener& listener, glm::vec3 position, float level, float nearDistance, float farDistance)
    {
        const float rolloff = logRolloff(glm::distance(position, listener.eye), nearDistance, farDistance);
        if (level * rolloff <= 0.f) return {};
        return arrive(listener, hear(position), position, level, rolloff);
    }

    Path shotSpatial(const Listener& listener, glm::vec3 position, float level)
    {
        return pointSpatial(listener, position, level, oneShotNear, oneShotFar);
    }

    Path loopSpatial(const Listener& listener, glm::vec3 position, float level, float farDistance, bool isSpatial)
    {
        if (!isSpatial) return {{level, level}};
        return pointSpatial(listener, position, level, loopNear, farDistance);
    }

    // O trovão vem de longe: parte sempre chega, e o resto entra pelos mesmos lugares que a chuva.
    Path thunderSpatial(float level) const
    {
        const auto& e = exterior.result;
        return {{level * (1.f - thunderBlend + thunderBlend * e.gain.left),
                 level * (1.f - thunderBlend + thunderBlend * e.gain.right)}, e.cutoff,
                acoustics ? .5f * level * (e.gain.left + e.gain.right) : 0.f};
    }

    void aimRainLocked()
    {
        const float level = rainVolume * inbox.data.listener.rain / rainBase;
        auto& rain = inbox.data.rain;
        const auto& vehicle = inbox.data.vehicle;
        const float seal = vehicle.cabin ? 1.f-vehicle.opening : 0.f;
        const float shell = .68f*seal;
        const float cutoff = std::lerp(exterior.result.cutoff,std::min(1200.f/acousticCutoffHz,exterior.result.cutoff),seal);
        rain[0].path = {{level * exterior.result.gain.left*(1.f-shell), 0.f}, cutoff};
        rain[1].path = {{0.f, level * exterior.result.gain.right*(1.f-shell)}, cutoff};
    }

    void placeSoundsLocked()
    {
        for (auto& loop : inbox.data.environmentLoops) loop = LoopInbox{};
        if (!room || !pack) return;
        std::size_t count = 0;
        for (const auto& source : room->sounds) {
            const PackClip* clip = pack->findEffect(source.clip);
            if (!clip || clip->sampleCount == 0 || count == Room::maxSounds) continue;
            auto& loop = inbox.data.environmentLoops[count++];
            loop.clip = clip;
            loop.position = source.position;
            loop.level = source.volume;
            loop.farDistance = source.range;
            loop.pause = source.pause;
            loop.active = true;
            loop.id = nextSerial(inbox.envSerial);
        }
    }

    void setupRainLocked()
    {
        for (std::size_t i = 0; i < inbox.data.rain.size(); ++i) {
            inbox.data.rain[i] = LoopInbox{};
            if (!rainClip || rainClip->sampleCount == 0) continue;
            auto& r = inbox.data.rain[i];
            const double phase = i == 0 ? 0. : .5;
            auto start = static_cast<std::uint32_t>(phase * static_cast<double>(rainClip->sampleCount));
            if (start >= rainClip->sampleCount) start = rainClip->sampleCount - 1u;
            r.clip = rainClip;
            r.startSample = static_cast<double>(start);
            r.active = true;
            r.id = nextSerial(inbox.rainSerial);
        }
        aimRainLocked();
    }

    void fillShotInbox(ShotInbox& shot, const PackClip& clip, glm::vec3 position, float level,
                       float pitch, float delay, float extraCutoff, const Path& path)
    {
        shot = ShotInbox{};
        shot.clip = &clip;
        shot.position = position;
        shot.level = std::max(0.f, level);
        shot.pitch = std::isfinite(pitch) && pitch > 0.f ? pitch : 1.f;
        shot.delay = std::isfinite(delay) ? std::max(0.f, delay) : 0.f;
        shot.extraCutoff = extraCutoff;
        shot.active = true;
        shot.serial = nextSerial(inbox.shotSerial);
        shot.path = path;
    }

    // Verdadeiro se o efeito existe no pacote e nada o cala. `extraCutoff` 0 não abafa.
    bool fire(std::string_view name, glm::vec3 position, float level, float pitch, float extraCutoff)
    {
        const PackClip* clip = pack ? pack->findEffect(name) : nullptr;
        if (!clip || clip->sampleCount == 0) return false;
        const float safeLevel = std::isfinite(level) ? std::max(0.f, level) : 0.f;
        Listener listener;
        {
            const std::lock_guard lock(inboxMutex);
            if (inbox.data.listener.muted || inbox.data.paused) return false;
            listener = inbox.data.listener;
        }
        const Path path = shotSpatial(listener, position, safeLevel);
        const std::lock_guard lock(inboxMutex);
        if (inbox.data.listener.muted || inbox.data.paused) return false;
        fillShotInbox(pickShotLocked(), *clip, position, safeLevel, pitch, 0.f, extraCutoff, path);
        return true;
    }

    ShotInbox& pickShotLocked() { return inbox.data.shots.acquireOrSteal(); }
    UiInbox& pickUiLocked() { return inbox.data.uiShots.acquireOrSteal(); }

    LoopInbox* findLoopLocked(std::uint32_t id)
    {
        for (auto& loop : inbox.data.loops)
            if (loop.active && loop.id == id) return &loop;
        if (id) inbox.data.loops.stale();
        return nullptr;
    }

    void clearTransientInboxLocked()
    {
        inbox.data.effects.clear();
        inbox.data.shots.clear();
        inbox.data.thunderShot = ShotInbox{};
        inbox.data.uiShots.clear();
        inbox.data.voice = VoiceInbox{};
        inbox.data.feedbackLoop = LoopInbox{};
        inbox.data.vehicle = {};
    }

    void collectLocked()
    {
        auto& data = inbox.data;
        pendingCount = 0;
        const auto add = [&](auto& slot, Pending::Kind kind) -> Pending& {
            auto& item = pending[pendingCount++];
            item = Pending{};
            item.path = &slot.path;
            if constexpr (requires { slot.serial; }) {
                item.serial = &slot.serial;
                item.generation = slot.serial;
            } else {
                item.id = &slot.id;
                item.generation = slot.id;
            }
            item.position = slot.position;
            item.kind = kind;
            return item;
        };
        const auto addLoop = [&](LoopInbox& loop) {
            if (!loop.active) return;
            auto& item = add(loop, Pending::Kind::Loop);
            item.level = loop.release ? 0.f : loop.level;
            item.farDistance = loop.farDistance;
            item.spatial = loop.spatial;
        };
        for (auto& effect : data.effects)
            if (effect.active) add(effect, Pending::Kind::Case);
        if (data.voice.playing) add(data.voice, Pending::Kind::Case);
        addLoop(data.feedbackLoop);
        for (auto& loop : data.loops) addLoop(loop);
        for (auto& loop : data.environmentLoops) addLoop(loop);
        for (auto& shot : data.shots)
            if (shot.active) add(shot, Pending::Kind::Shot).level = shot.level;
    }

    void computePending(const Listener& listener)
    {
        // Fontes em vários cômodos dividem uma cauda só, com a média deles pelo que cada uma manda.
        Acoustics::Reverb sum{};
        float total = 0.f;
        for (std::size_t i = 0; i < pendingCount; ++i) {
            auto& item = pending[i];
            switch (item.kind) {
            case Pending::Kind::Case: item.result = caseSpatial(listener, item.position); break;
            case Pending::Kind::Shot: item.result = shotSpatial(listener, item.position, item.level); break;
            case Pending::Kind::Loop:
                item.result = loopSpatial(listener, item.position, item.level, item.farDistance, item.spatial);
                break;
            }
            if (const float weight = item.result.beyond * item.result.beyond; weight > 0.f) {
                const auto reverb = acoustics->reverb(acoustics->place(item.position));
                sum.seconds += weight * reverb.seconds;
                sum.level += weight * reverb.level;
                total += weight;
            }
        }
        if (total > 1e-12f) beyond = {sum.seconds / total, sum.level / total};
    }

    // Só a thread principal reocupa vagas: uma que o mixer liberou no meio-tempo continua livre.
    void publishLocked()
    {
        for (std::size_t i = 0; i < pendingCount; ++i) {
            const auto& item = pending[i];
            if ((item.serial ? *item.serial : *item.id) == item.generation) *item.path = item.result;
        }
        auto& thunder = inbox.data.thunderShot;
        thunder.path = thunderSpatial(thunder.level);
        aimRainLocked();
        if (acoustics) inbox.data.here = enclosed ? enclosure : acoustics->reverb(place);
        inbox.data.beyond = beyond;
    }

    void syncLoopSlot(LoopMixer& mix, const LoopInbox& in)
    {
        if (!in.active || !in.clip || in.clip->sampleCount == 0 || in.id == 0) {
            mix.active = false;
            mix.id = 0;
            mix.finished = false;
            return;
        }
        if (in.id != mix.id) {
            mix.resampler.init(pack.get(), in.clip, in.startSample, in.pause <= 0.f);
            mix.path = {};
            mix.filter = 0.f;
            // Cada fonte espera um tempo próprio: ao carregar, elas não começam juntas.
            mix.seed = in.id * 0x9e3779b9u | 1u;
            mix.wait = in.pause * (.5f + .5f * noise(mix.seed));
            mix.id = in.id;
            mix.active = true;
            mix.finished = false;
        } else if (mix.finished && !in.release) {
            mix.path = {};
            mix.filter = 0.f;
            mix.active = true;
            mix.finished = false;
        }
    }

    void syncShotSlot(ShotMixer& mix, const ShotInbox& in)
    {
        if (!in.active || !in.clip || in.clip->sampleCount == 0 || in.serial == 0) {
            mix.active = false;
            mix.serial = 0;
            mix.finished = false;
            return;
        }
        if (in.serial != mix.serial) {
            mix.resampler.init(pack.get(), in.clip, 0., false);
            mix.path = in.path;
            mix.delay = in.delay;
            mix.filter = 0.f;
            mix.body = 0.f;
            mix.serial = in.serial;
            mix.active = true;
            mix.finished = false;
        }
    }

    void syncUiSlot(UiMixer& mix, const UiInbox& in)
    {
        if (!in.active || !in.clip || in.clip->sampleCount == 0 || in.serial == 0) {
            mix.active = false;
            mix.serial = 0;
            mix.finished = false;
            return;
        }
        if (in.serial != mix.serial) {
            mix.resampler.init(pack.get(), in.clip, 0., false);
            mix.serial = in.serial;
            mix.active = true;
            mix.finished = false;
        }
    }

    void syncEffectSlot(EffectMixer& mix, const EffectInbox& in)
    {
        if (!in.active || in.serial == 0) {
            mix.active = false;
            mix.serial = 0;
            mix.finished = false;
            return;
        }
        if (in.serial != mix.serial) {
            mix.path = {};
            mix.filter = 0.f;
            mix.age = 0.f;
            mix.phase = 0.f;
            mix.low = 0.f;
            mix.seed = in.seed;
            mix.kind = in.kind;
            mix.serial = in.serial;
            mix.active = true;
            mix.finished = false;
        }
    }

    void syncVoiceSlot(VoiceMixer& mix, const VoiceInbox& in)
    {
        if (!in.playing || !in.clip || in.clip->sampleCount == 0 || in.serial == 0) {
            mix.active = false;
            mix.serial = 0;
            mix.heard = 0.;
            mix.span = 0.;
            mix.stamp = 0;
            mix.finished = false;
            return;
        }
        if (in.serial != mix.serial) {
            mix.resampler.init(pack.get(), in.clip, in.startSample, false);
            mix.path = {};
            mix.filter = 0.f;
            mix.heard = 0.;
            mix.span = 0.;
            mix.stamp = 0;
            mix.serial = in.serial;
            mix.active = true;
            mix.finished = false;
        }
    }

    void applySnapshot()
    {
        const auto& snap = mixer.snap;
        for (std::size_t i = 0; i < mixer.rain.size(); ++i)
            syncLoopSlot(mixer.rain[i], snap.rain[i]);
        for (std::size_t i = 0; i < mixer.environmentLoops.size(); ++i)
            syncLoopSlot(mixer.environmentLoops[i], snap.environmentLoops[i]);
        for (std::size_t i = 0; i < mixer.snap.loops.size(); ++i)
            syncLoopSlot(mixer.loops[i], snap.loops[i]);
        syncLoopSlot(mixer.feedbackLoop, snap.feedbackLoop);
        for (std::size_t i = 0; i < mixer.snap.shots.size(); ++i)
            syncShotSlot(mixer.shots[i], snap.shots[i]);
        syncShotSlot(mixer.thunderShot, snap.thunderShot);
        for (std::size_t i = 0; i < mixer.snap.uiShots.size(); ++i)
            syncUiSlot(mixer.uiShots[i], snap.uiShots[i]);
        for (std::size_t i = 0; i < mixer.snap.effects.size(); ++i)
            syncEffectSlot(mixer.effects[i], snap.effects[i]);
        syncVoiceSlot(mixer.voice, snap.voice);
    }

    // Uma amostra pronta vai aos ouvidos e aos dois cômodos.
    void output(float* buffer, int i, int channels, float sample, const Path& path)
    {
        mix(buffer + i * channels, channels, sample, path.gain);
        mixer.toHere[static_cast<std::size_t>(i)] += sample * path.here;
        mixer.toBeyond[static_cast<std::size_t>(i)] += sample * path.beyond;
    }

    void sinkCase(float* buffer, int i, int channels, float sample, Path& path, const Path& target,
                    float& filter, float dt, float slew)
    {
        path.approach(target, slew);
        const float rate = (500.f + 14000.f * target.cutoff) * dt;
        output(buffer, i, channels, follow(filter, sample, std::min(1.f, rate)), path);
    }

    void renderLoop(LoopMixer& mixSlot, const LoopInbox& in, float* buffer, int frames, int channels,
                    float dt, float attack, float release, float invFreq, float busGain)
    {
        if (!mixSlot.active || !mixSlot.resampler.clip) return;
        const double advance = static_cast<double>(mixSlot.resampler.clip->sampleRate) * invFreq * in.pitch;
        const float targetEnergy = std::abs(in.path.gain.left) + std::abs(in.path.gain.right);
        auto& path = mixSlot.path;
        for (int i = 0; i < frames; ++i) {
            float sample = 0.f;
            if (mixSlot.wait > 0.f) {
                mixSlot.wait -= dt;
            } else if (!mixSlot.resampler.sample(advance, sample)) {
                if (in.pause <= 0.f) {
                    mixSlot.active = false;
                    mixSlot.finished = true;
                    return;
                }
                mixSlot.resampler.seek(pack.get(), mixSlot.resampler.clip, 0);
                mixSlot.wait = in.pause * (1.f + .5f * noise(mixSlot.seed));
            }
            const float gainEnergy = std::abs(path.gain.left) + std::abs(path.gain.right);
            path.approach(in.path, targetEnergy < gainEnergy ? attack : release);
            if (path.cutoff < .999f) {
                const float coefficient = lowPassCoefficient(acousticCutoffHz * path.cutoff, dt);
                sample = follow(mixSlot.filter, sample, coefficient);
            } else {
                mixSlot.filter = sample;
            }
            sample *= busGain;
            output(buffer, i, channels, sample, path);
        }
        if (in.release && std::abs(path.gain.left) + std::abs(path.gain.right) < .002f) {
            mixSlot.active = false;
            mixSlot.finished = true;
            path = {};
            mixSlot.filter = 0.f;
        }
    }

    template<bool Trace = false>
    void renderShot(ShotMixer& mixSlot, const ShotInbox& in, float* buffer, int frames, int channels,
                    float dt, float slew, float invFreq, float busGain, [[maybe_unused]] int from = 0)
    {
        if (!mixSlot.active || !mixSlot.resampler.clip) return;
        const double advance = static_cast<double>(mixSlot.resampler.clip->sampleRate) * invFreq * in.pitch;
        const float lift = overhead * in.path.above, split = lowPassCoefficient(overheadCutoff, dt);
        auto& path = mixSlot.path;
        for (int i = 0; i < frames; ++i) {
            if (mixSlot.delay > 0.f) {
                mixSlot.delay -= dt;
                if (mixSlot.delay > 0.f) continue;
                mixSlot.delay = 0.f;
            }
            float sample = 0.f;
            if (!mixSlot.resampler.sample(advance, sample)) {
                mixSlot.active = false;
                mixSlot.finished = true;
                return;
            }
#ifdef VIGILIA_DEVELOPMENT
            if constexpr (Trace) {
                if (mixer.thunderOffset < 0) mixer.thunderOffset = from + i;
            }
#endif
            path.approach(in.path, slew);
            path.above = follow(path.above, lift, slew);
            float cutoffHz = acousticCutoffHz * path.cutoff;
            if (in.extraCutoff > 0.f) cutoffHz = std::min(cutoffHz, in.extraCutoff);
            if (cutoffHz < 21000.f) {
                const float coefficient = lowPassCoefficient(cutoffHz, dt);
                sample = follow(mixSlot.filter, sample, coefficient);
            } else {
                mixSlot.filter = sample;
            }
            sample += path.above * (sample - follow(mixSlot.body, sample, split));
            sample *= busGain;
            output(buffer, i, channels, sample, path);
        }
    }

    // Motor por harmônicos da frequência de rotação, buzina de dois tons, pneu e rádio por ruído.
    void renderVehicle(float* buffer, int frames, int channels, float slew, float invFreq, float volume)
    {
        const VehicleSound& in = mixer.snap.vehicle;
        auto& car = mixer.car;
        const float horn = in.horn ? 1.f : 0.f;
        if (in.motor+horn+in.skid+in.radio+car.motor+car.horn+car.skid+car.radio < 1e-3f) return;
        constexpr double turn = 6.283185307179586;
        const float open = in.cabin ? .06f : .18f;
        // Só transmissão do rádio: motor, buzina e pneu preservam suas fontes e filtros.
        const float radioShell = in.cabin ? 1.f : std::lerp(.18f,.72f,in.opening);
        for (int i = 0; i < frames; ++i) {
            follow(car.motor, in.motor, slew*.2f);
            follow(car.horn, horn, slew);
            follow(car.skid, in.skid, slew*.3f);
            follow(car.radio, in.radio*radioShell, slew*.1f);
            follow(car.hz, in.motorHz, slew*.1f);
            follow(car.gain.left, mixer.snap.vehicleGain.left, slew);
            follow(car.gain.right, mixer.snap.vehicleGain.right, slew);
            car.phase = std::fmod(car.phase + double(car.hz*invFreq), 2.0);
            car.hornPhase = std::fmod(car.hornPhase + double(in.hornHz*invFreq), 100.0);
            car.radioPhase = std::fmod(car.radioPhase + double(invFreq), 8.0);
            const float n = noise(car.seed);
            follow(car.low, n, open);
            const float p = float(car.phase*turn), h = float(car.hornPhase*turn);
            float sample = car.motor*(.26f*std::sin(p) + .16f*std::sin(2*p+.6f) + .08f*std::sin(3*p+1.9f) +
                                      .07f*std::sin(.5f*p) + .12f*car.low);
            sample += car.horn*.2f*(std::sin(h) + std::sin(1.26f*h) + .35f*std::sin(2*h));
            sample += car.skid*.18f*(n - car.low);
            const double tone = 220.0 + 27.5*(int(car.radioPhase*2)%5);
            sample += car.radio*(.03f*(n - car.low)*radioShell + .06f*std::sin(float(std::fmod(car.radioPhase*tone, 1.0)*turn)));
            mix(buffer + i*channels, channels, sample*volume, car.gain);
        }
    }

    void renderWorld(float* buffer, int frames, int channels, float dt, float slew, float invFreq, [[maybe_unused]] int from)
    {
        const float attack = 1.f - std::exp(-dt / loopAttack);
        const float release = 1.f - std::exp(-dt / loopRelease);
        const auto& snap = mixer.snap;
        const auto& vol = snap.volumes;

        for (int i = 0; i < frames; ++i) {
            for (std::size_t e = 0; e < mixer.snap.effects.size(); ++e) {
                auto& effect = mixer.effects[e];
                if (!effect.active) continue;
                const float duration = effect.kind == 0 ? .30f : effect.kind == 1 ? .75f : effect.kind == 2 ? 2.4f : .65f;
                const float t = effect.age;
                effect.age += dt;
                if (t >= duration) {
                    effect.active = false;
                    effect.finished = true;
                    continue;
                }
                const float n = noise(effect.seed);
                const float low = follow(effect.low, n, std::min(1.f, (effect.kind == 2 ? 180.f : 900.f) * dt));
                const float env = pulse(t, .003f, duration);
                effect.phase += 6.2831853f * (effect.kind == 3 ? 710.f : 90.f) * dt;
                float sample;
                if (effect.kind == 0) sample = (.65f * low + .22f * n) * env * env;
                else if (effect.kind == 1) sample = (.65f * n * std::exp(-35.f * t) + .65f * low * env * env);
                else if (effect.kind == 2) sample = (.9f * low + .12f * n) * env * (.7f + .3f * std::sin(13.f * t));
                else sample = (.35f * n + .25f * std::sin(effect.phase)) * env * env;
                sinkCase(buffer, i, channels, sample * .45f * vol.effects * snap.effects[e].level, effect.path, snap.effects[e].path,
                           effect.filter, dt, slew);
            }
        }

        for (std::size_t i = 0; i < mixer.environmentLoops.size(); ++i)
            if (mixer.environmentLoops[i].active)
                renderLoop(mixer.environmentLoops[i], snap.environmentLoops[i], buffer, frames, channels, dt, attack, release, invFreq, vol.ambient);
        for (std::size_t i = 0; i < mixer.snap.loops.size(); ++i)
            if (mixer.loops[i].active)
                renderLoop(mixer.loops[i], snap.loops[i], buffer, frames, channels, dt, attack, release, invFreq, vol.effects);
        if (mixer.feedbackLoop.active)
            renderLoop(mixer.feedbackLoop, snap.feedbackLoop, buffer, frames, channels, dt, attack, release, invFreq, vol.effects);
        for (std::size_t i = 0; i < mixer.snap.shots.size(); ++i)
            if (mixer.shots[i].active)
                renderShot(mixer.shots[i], snap.shots[i], buffer, frames, channels, dt, slew, invFreq, vol.effects);
        if (mixer.thunderShot.active) {
#ifdef VIGILIA_DEVELOPMENT
            if (traceThunder && mixer.thunderShot.resampler.cursor == 0.)
                renderShot<true>(mixer.thunderShot, snap.thunderShot, buffer, frames, channels, dt, slew, invFreq, vol.ambient, from);
            else
#endif
                renderShot(mixer.thunderShot, snap.thunderShot, buffer, frames, channels, dt, slew, invFreq, vol.ambient);
        }
        for (std::size_t i = 0; i < mixer.rain.size(); ++i)
            if (mixer.rain[i].active)
                renderLoop(mixer.rain[i], snap.rain[i], buffer, frames, channels, dt, attack, release, invFreq, vol.ambient);

        renderVehicle(buffer, frames, channels, slew, invFreq, vol.effects);

        auto& voice = mixer.voice;
        if (voice.active && voice.resampler.clip) {
            const double rate = static_cast<double>(voice.resampler.clip->sampleRate);
            const double advance = rate * invFreq;
            bool exhausted = false;
            for (int i = 0; i < frames; ++i) {
                float sample = 0.f;
                if (!voice.resampler.sample(advance, sample)) {
                    exhausted = true;
                    break;
                }
                sinkCase(buffer, i, channels, sample * vol.voice, voice.path, snap.voice.path, voice.filter, dt, slew);
            }
            if (exhausted) {
                voice.active = false;
                voice.finished = true;
            }
        }
    }

    void renderUi(float* buffer, int frames, int channels, float invFreq)
    {
        const float fx = mixer.snap.volumes.effects;
        for (std::size_t i = 0; i < mixer.snap.uiShots.size(); ++i) {
            auto& shot = mixer.uiShots[i];
            if (!shot.active) continue;
            if (!shot.resampler.clip) {
                shot.active = false;
                shot.finished = true;
                continue;
            }
            const double advance = static_cast<double>(shot.resampler.clip->sampleRate) * invFreq;
            const float level = mixer.snap.uiShots[i].level * fx;
            const Stereo gain{level, level};
            for (int f = 0; f < frames; ++f) {
                float sample = 0.f;
                if (!shot.resampler.sample(advance, sample)) {
                    shot.active = false;
                    shot.finished = true;
                    break;
                }
                mix(buffer + f * channels, channels, sample, gain);
            }
        }
    }

    static void SDLCALL postmix(void* userdata, const SDL_AudioSpec* spec, float* buffer, int bytes)
    {
        auto& sink = *static_cast<Output*>(userdata);
        const std::lock_guard blockOwner(sink.gate);
        auto& s = *sink.active;
        if (!buffer || !spec || spec->freq <= 0 || spec->channels <= 0 || bytes <= 0) return;
        const int samples = bytes / static_cast<int>(sizeof(float));
        const int frames = samples / spec->channels;

        // Trava curta #1: copia apenas parâmetros e descritores de eventos.
        {
            const std::lock_guard lock(s.inboxMutex);
            s.mixer.snap = s.inbox.data;
        }
        auto& mixer = s.mixer;
        const bool world = !mixer.snap.paused;
        // Carregar, recomeçar ou perder o foco não deixa cauda para depois.
        if (mixer.generation != mixer.snap.generation) {
            mixer.generation = mixer.snap.generation;
            mixer.here.clear();
            mixer.beyond.clear();
        }

        // O stream ligado a este dispositivo não enfileira áudio; este buffer é a saída.
        std::fill_n(buffer, samples, 0.f);
        s.applySnapshot();
        if (s.mixer.snap.listener.muted || frames <= 0) return;
#ifdef VIGILIA_DEVELOPMENT
        mixer.thunderOffset = -1;
        // Instante de observação no callback, não relógio do dispositivo.
        const auto thunderBlockNS = s.traceThunder && world && mixer.thunderShot.active &&
                                    mixer.thunderShot.resampler.cursor == 0. ? SDL_GetTicksNS() : 0;
#endif

        const float dt = 1.f / static_cast<float>(spec->freq);
        const float slew = std::min(1.f, 48.f * dt);
        mixer.here.aim(mixer.snap.here, dt);
        mixer.beyond.aim(mixer.snap.beyond, dt);
        // Onde o callback começa no clipe e quanto ele dura: a boca segue o som que sai.
        if (world && mixer.voice.active && mixer.voice.resampler.clip) {
            auto& voice = mixer.voice;
            voice.heard = voice.resampler.cursor / static_cast<double>(voice.resampler.clip->sampleRate);
            voice.span = frames * static_cast<double>(dt);
            voice.stamp = SDL_GetTicksNS();
        }
        for (int from = 0; from < frames; from += block) {
            const int count = std::min(block, frames - from);
            float* const out = buffer + from * spec->channels;
            std::fill_n(mixer.toHere.begin(), count, 0.f);
            std::fill_n(mixer.toBeyond.begin(), count, 0.f);
            if (world) {
                s.renderWorld(out, count, spec->channels, dt, slew, dt, from);
            }
            // Na pausa, as caudas já emitidas continuam decaindo sem novas fontes.
            mixer.here.render(mixer.toHere.data(), out, count, spec->channels, dt);
            mixer.beyond.render(mixer.toBeyond.data(), out, count, spec->channels, dt);
        }
        s.renderUi(buffer, frames, spec->channels, dt);
        // Limitador suave, com margem para conversão ao formato físico.
        const float master = mixer.snap.volumes.master;
        for (int i = 0; i < samples; ++i) {
            const float x = buffer[i] * master;
            buffer[i] = x / (1.f + 1.08f * std::abs(x));
        }

        // Trava curta #2: verifica geração/mute e devolve conclusões e amplitude da fala.
        bool discard = false;
        {
            const std::lock_guard lock(s.inboxMutex);
            discard = s.inbox.data.generation != s.mixer.snap.generation ||
                      s.inbox.data.listener.muted;
            if (!discard) {
                for (std::size_t i = 0; i < s.mixer.snap.uiShots.size(); ++i) {
                    const auto& mixSlot = s.mixer.uiShots[i];
                    auto& in = s.inbox.data.uiShots[i];
                    if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                        s.inbox.data.uiShots.reset(in);
                }
                if (!s.mixer.snap.paused) {
                    for (std::size_t i = 0; i < s.mixer.snap.shots.size(); ++i) {
                        const auto& mixSlot = s.mixer.shots[i];
                        auto& in = s.inbox.data.shots[i];
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            s.inbox.data.shots.reset(in);
                    }
                    {
                        const auto& mixSlot = s.mixer.thunderShot;
                        auto& in = s.inbox.data.thunderShot;
#ifdef VIGILIA_DEVELOPMENT
                        if (mixer.thunderOffset >= 0 && in.active && in.serial == mixSlot.serial)
                            s.inbox.thunderStart = {mixSlot.serial, thunderBlockNS, mixer.thunderOffset, frames, spec->freq};
#endif
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            in.active = false;
                    }
                    for (std::size_t i = 0; i < s.mixer.snap.effects.size(); ++i) {
                        const auto& mixSlot = s.mixer.effects[i];
                        auto& in = s.inbox.data.effects[i];
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            s.inbox.data.effects.reset(in);
                    }
                    for (std::size_t i = 0; i < s.mixer.snap.loops.size(); ++i) {
                        const auto& mixSlot = s.mixer.loops[i];
                        auto& in = s.inbox.data.loops[i];
                        if (mixSlot.finished && in.active && in.id == mixSlot.id && in.release)
                            s.inbox.data.loops.reset(in);
                    }
                    {
                        const auto& mixSlot = s.mixer.feedbackLoop;
                        auto& in = s.inbox.data.feedbackLoop;
                        if (mixSlot.finished && in.active && in.id == mixSlot.id && in.release)
                            in.active = false;
                    }
                    {
                        const auto& mixSlot = s.mixer.voice;
                        auto& in = s.inbox.data.voice;
                        if (mixSlot.serial != 0 && in.serial == mixSlot.serial) {
                            if (mixSlot.finished) {
                                // Mantém actor/clip para não reiniciar uma fala já concluída.
                                in.playing = false;
                            } else {
                                in.heard = mixSlot.heard;
                                in.span = mixSlot.span;
                                in.stamp = mixSlot.stamp;
                            }
                        }
                    }
                }
            }
        }
        // Se mute/reset chegou durante a mixagem, este bloco deve sair em silêncio.
        if (discard) std::fill_n(buffer, samples, 0.f);
    }

    bool open()
    {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
        initialized = true;
        load();
        const SDL_AudioSpec stereo{SDL_AUDIO_F32, 2, sampleRate};
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &stereo, nullptr, nullptr);
        if (!stream) return false;
        device = SDL_GetAudioStreamDevice(stream);
        sink.reset(new (std::nothrow) Output);
        if (!sink) return false;
        sink->active = this;
        if (!device || !SDL_SetAudioPostmixCallback(device, postmix, sink.get())) return false;
        registered = true;
        return SDL_ResumeAudioStreamDevice(stream);
    }
};

Audio::Audio()
{
    state_ = new (std::nothrow) State;
    if (!state_) {
        SDL_LogWarn(SDL_LOG_CATEGORY_AUDIO, "Áudio inativo: sem memória para o motor de áudio");
    } else if (!state_->open()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_AUDIO, "Áudio inativo: %s", SDL_GetError());
        delete state_;
        state_ = nullptr;
    }
}

Audio::Audio(WithoutDevice, const std::filesystem::path& package)
{
    if (package.empty()) return;
    auto next = std::make_unique<State>();
    if (next->load(package)) state_ = next.release();
}

Audio::Audio(Prepare, const Audio& active)
{
    if (!active.state_) return;
    auto next = std::make_unique<State>();
    next->bind(active.state_->pack);
    next->inbox.data.volumes = active.state_->inbox.data.volumes;
    next->inbox.data.paused = active.state_->inbox.data.paused;
    state_ = next.release();
}

void Audio::publishFrom(Audio& previous) noexcept
{
    if (!state_) return;
    auto& old = *previous.state_;
    const std::lock_guard lock(old.sink->gate);
    state_->sink = std::move(old.sink);
    state_->sink->active = state_;
    std::swap(state_->registered,old.registered);
    std::swap(state_->initialized,old.initialized);
    std::swap(state_->device,old.device);
    std::swap(state_->stream,old.stream);
}

Audio::~Audio()
{
    delete state_;
}

void Audio::translate(glm::vec3 d)
{
    if (!state_) return;
    auto& s = *state_;
    s.ear += d;
    for (auto& point : s.exterior.points) {
        point.position += d;
        point.sound.position += d;
    }
    for (auto& field : s.fields) field.translate(d);
    const std::lock_guard lock(s.inboxMutex);
    auto& data = s.inbox.data;
    data.listener.eye += d;
    for (auto& loop : data.environmentLoops) loop.position += d;
    for (auto& loop : data.loops) loop.position += d;
    for (auto& shot : data.shots) shot.position += d;
    for (auto& effect : data.effects) effect.position += d;
    data.feedbackLoop.position += d;
    data.voice.position += d;
}

void Audio::update(glm::vec3 eye, glm::vec3 forward, float rain, bool muted, const VehicleSound& vehicle)
{
    if (!state_) return;
    auto& s = *state_;
    const auto right = glm::cross(forward, up);
    const float length2 = glm::dot(right, right);
    const bool hasRight = length2 > 1e-8f;
    const glm::vec3 rightUnit = hasRight ? right / std::sqrt(length2) : glm::vec3{1, 0, 0};
    const float clampedRain = std::isfinite(rain) ? std::clamp(rain, 0.f, 1.f) : 0.f;

    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        auto& data = s.inbox.data;
        data.listener.eye = eye;
        if (hasRight) data.listener.right = rightUnit;
        data.listener.rain = clampedRain;
        if (muted && !data.listener.muted) {
            s.clearTransientInboxLocked();
            ++data.generation;
        }
        data.listener.muted = muted;
        if (muted) return;

        listener = data.listener;
        s.collectLocked();
    }

    // O caminho do som é calculado fora da trava.
    s.listen(listener);
    s.computePending(listener);
    const Stereo vehicleGain = vehicle.cabin ? Stereo{.8f,.8f} :
        vehicle.motor || vehicle.skid || vehicle.radio || vehicle.horn ?
            s.loopSpatial(listener,vehicle.position,1.f,loopFar,true).gain : Stereo{};

    {
        const std::lock_guard lock(s.inboxMutex);
        s.inbox.data.vehicle = vehicle;
        s.inbox.data.vehicleGain = vehicleGain;
        s.publishLocked();
    }
}

std::uint64_t Audio::thunder(float delay, float volume)
{
    if (!state_) return 0;
    auto& s = *state_;
    if (!s.pack || !s.thunderClip || s.thunderClip->sampleCount == 0) return 0;
    if (!std::isfinite(volume) || !(volume > 0.f) || !std::isfinite(delay)) return 0;

    const std::lock_guard lock(s.inboxMutex);
    if (s.inbox.data.listener.muted || s.inbox.data.paused) return 0;
    s.fillShotInbox(s.inbox.data.thunderShot, *s.thunderClip, {}, volume, 1.f, delay, 3200.f,
                    s.thunderSpatial(volume));
    return s.inbox.data.thunderShot.serial;
}

void Audio::cancelThunder()
{
    if (!state_) return;
    const std::lock_guard lock(state_->inboxMutex);
    state_->inbox.data.thunderShot = ShotInbox{};
}

#ifdef VIGILIA_DEVELOPMENT
bool Audio::thunderTraceEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("VIGILIA_TRACE_STORM");
        return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
}

Audio::ThunderStart Audio::takeThunderStart()
{
    if (!state_) return {};
    const std::lock_guard lock(state_->inboxMutex);
    const auto start = state_->inbox.thunderStart;
    state_->inbox.thunderStart = {};
    return start;
}
#endif

void Audio::setRoom(const Room& room, const Acoustics& acoustics)
{
    if (!state_) return;
    auto& s = *state_;
    s.room = &room;
    s.acoustics = &acoustics;
    s.building = false;
    for (auto& field : s.fields) field.complete = false;
    s.exterior.place(room, acoustics.area());
    const std::lock_guard lock(s.inboxMutex);
    auto& data = s.inbox.data;
    s.inbox.effectSeed = 0x638d153bu;
    data.effects.clear();
    data.voice = VoiceInbox{};
    data.feedbackLoop = LoopInbox{};
    s.placeSoundsLocked();
}

void Audio::effect(int kind, glm::vec3 position, float level)
{
    if (!state_ || kind < 0 || kind > 3) return;
    auto& s = *state_;
    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
    }
    const Path path = s.caseSpatial(listener, position);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        if (auto* free = s.inbox.data.effects.acquire()) {
            auto& effect = *free;
            effect.active = true;
            effect.kind = kind;
            effect.level = level;
            effect.seed = s.inbox.effectSeed;
            noise(s.inbox.effectSeed);
            effect.position = position;
            effect.path = path;
            effect.serial = nextSerial(s.inbox.effectSerial);
            return;
        }
    }
}

void Audio::feedback(glm::vec3 position, float strength)
{
    if (!state_) return;
    auto& s = *state_;
    if (!s.pack || !s.feedbackClip || s.feedbackClip->sampleCount == 0) return;
    if (!std::isfinite(strength)) return;
    if (strength <= 0.f) {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted) return;
        if (s.inbox.data.feedbackLoop.active) {
            s.inbox.data.feedbackLoop.release = true;
            s.inbox.data.feedbackLoop.path = {};
        }
        return;
    }
    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
    }
    const float level = std::clamp(strength, 0.f, 1.f);
    const Path path = s.loopSpatial(listener, position, level, loopFar, true);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        LoopInbox& loop = s.inbox.data.feedbackLoop;
        if (!loop.active) {
            loop = LoopInbox{};
            loop.clip = s.feedbackClip;
            loop.active = true;
            loop.id = nextSerial(s.inbox.feedbackSerial);
        }
        loop.position = position;
        loop.level = level;
        loop.pitch = 1.f;
        loop.release = false;
        loop.path = path;
    }
}

float Audio::seconds(int actor, std::string_view text) const
{
    if (!state_ || !state_->pack || actor < 0) return 0.f;
    const PackClip* clip = state_->pack->findVoice(actor, text);
    return clip ? static_cast<float>(clip->sampleCount) / static_cast<float>(clip->sampleRate) : 0.f;
}

void Audio::cutVoice(int actor) const
{
    if (!state_) return;
    const std::lock_guard lock(state_->inboxMutex);
    auto& voice = state_->inbox.data.voice;
    if (voice.actor == actor) voice = VoiceInbox{};
}

Utterance Audio::voice(int actor, glm::vec3 position, const char* text, float remaining)
{
    if (!state_) return {};
    auto& s = *state_;
    const PackClip* clip = nullptr;
    if (text && actor >= 0 && s.pack) {
        clip = s.pack->findVoice(actor, text);
        if (clip && clip->sampleCount == 0) clip = nullptr;
    }
    if (!clip) {
        const std::lock_guard lock(s.inboxMutex);
        s.inbox.data.voice = VoiceInbox{};
        return {};
    }

    const double rem = std::isfinite(remaining) ? static_cast<double>(remaining) : 0.;
    const double rate = static_cast<double>(clip->sampleRate);
    const double length = static_cast<double>(clip->sampleCount) / rate;
    const double simulated = std::clamp(length - rem, 0., length);
    // A boca se arma antes do som, e o quadro ainda leva dois para aparecer.
    constexpr double lead = .045;
    const auto mouthOf = [&](const VoiceInbox& v) {
        double when = length; // Terminou de tocar: repouso.
        if (v.playing && v.stamp == 0) {
            when = simulated;
        } else if (v.playing) {
            // Ouvido agora: o bloco misturado em `stamp` só sai depois do anterior, que começou em `heard - span`.
            const double elapsed = static_cast<double>(SDL_GetTicksNS() - v.stamp) * 1e-9;
            when = std::clamp(v.heard - v.span + elapsed, v.heard - v.span, v.heard + v.span) + lead;
        }
        return mouthAt(*s.pack, *clip, when);
    };

    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        auto& voice = s.inbox.data.voice;
        // Mudo ou pausado: não há som; a boca segue a legenda.
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return mouthAt(*s.pack, *clip, simulated);
        // Só reaproveita a fala se ator e clipe forem os mesmos; texto trocado reinicia.
        if (voice.actor == actor && voice.clip == clip) {
            voice.position = position;
            return mouthOf(voice);
        }
        listener = s.inbox.data.listener;
    }

    const double start = std::clamp(
        static_cast<double>(clip->sampleCount) - rem * rate,
        0., static_cast<double>(clip->sampleCount));
    const Path path = s.caseSpatial(listener, position);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return mouthAt(*s.pack, *clip, simulated);
        auto& voice = s.inbox.data.voice;
        voice = VoiceInbox{};
        voice.clip = clip;
        voice.startSample = start;
        voice.position = position;
        voice.path = path;
        voice.actor = actor;
        voice.playing = true;
        voice.serial = nextSerial(s.inbox.voiceSerial);
    }
    return mouthAt(*s.pack, *clip, simulated);
}

void Audio::step(glm::vec3 foot, bool soft, float strength)
{
    if (!state_ || !std::isfinite(strength) || strength <= 0.f) return;
    auto& s = *state_;
    Listener listener;
    float variation = 1.f;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
        variation = 1.f + .06f * noise(s.inbox.seed);
    }
    const PackClip* clip = s.stepGroundClip;
    if (s.room) {
        if (const Zone* zone = s.room->zone(foot)) {
            const auto floor = s.room->floorMaterials.at(static_cast<std::size_t>(zone - s.room->zones.data()));
            const bool soft = floor == static_cast<std::uint8_t>(SoundMaterialId::Timber) ||
                              floor == static_cast<std::uint8_t>(SoundMaterialId::Cloth);
            clip = soft ? s.stepWoodClip : s.stepTileClip;
        } else if (s.room->paved({foot.x, foot.z})) {
            clip = s.stepTileClip;
        } else if (s.pack) {
            if (const auto ground = paintedGround(*s.room, foot))
                if (const PackClip* painted = s.pack->findEffect(ground->step)) clip = painted;
        }
    }
    if (!clip || clip->sampleCount == 0) return;
    const float level = std::clamp(strength, 0.f, 1.f) * (soft ? .54f : .68f);
    const Path path = s.shotSpatial(listener, foot, level);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        s.fillShotInbox(s.pickShotLocked(), *clip, foot, level, variation, 0.f,
                        soft ? softCutoff : 0.f, path);
    }
}

void Audio::tread(glm::vec3 contact, glm::vec3 up, float loudness, float height)
{
    if (!state_ || !std::isfinite(loudness) || !(loudness > 0.f) || !(height > 0.f)) return;
    auto& s = *state_;
    if (!s.acoustics) return;
    auto material = s.acoustics->surface(contact, up);
    // Fora da casa o apoio é a terra; dentro, sem nada por perto, o corpo está no ar.
    if (!material && s.acoustics->place(contact) != Acoustics::outside) return;
    // Calçada ou pista sob o pé soa como alvenaria; o resto de fora é terra.
    if (!material && up.y > .7f && s.room && s.room->paved({contact.x, contact.z}))
        material = SoundMaterialId::Masonry;
    const auto& touch = touches[material ? static_cast<std::size_t>(*material) : std::size(touches) - 1];
    const auto& side = up.y > .7f ? onFloor : up.y < -.7f ? onCeiling : onWall;
    float vary, creak;
    {
        const std::lock_guard lock(s.inboxMutex);
        vary = 1.f + .07f * noise(s.inbox.seed);
        creak = noise(s.inbox.seed);
    }
    // Um corpo pequeno toca mais agudo e mais baixo.
    const float size = vary * std::clamp(std::pow(.9f / height, .22f), .8f, 1.65f);
    const float level = std::clamp(2.f * std::sqrt(loudness), .2f, .85f);
    const glm::vec3 at = contact + up * .1f; // Do lado de cá da superfície.
    s.fire(touch.clip, at, level * touch.level * side.level, size * touch.pitch * side.pitch, touch.cutoff);
    s.fire("creature_crawl", at, level * touch.scrape * side.scrape, size * side.scrapePitch, touch.scrapeCutoff);
    if (&side == &onCeiling && creak > .3f && material != SoundMaterialId::Cloth && material != SoundMaterialId::Glass)
        s.fire("floorboard_creak_slow", at, 1.6f * level, .9f * vary, 3000.f);
}

void Audio::setEnclosed(bool enclosed)
{
    if (state_) state_->enclosed = enclosed;
}

bool Audio::play(std::string_view clip, glm::vec3 position, float level, float pitch)
{
    return state_ && state_->fire(clip, position, level, pitch, 0.f);
}

bool Audio::has(std::string_view clip) const
{
    return !state_ || !state_->pack || state_->pack->findEffect(clip);
}

bool Audio::ui(std::string_view clip, float level)
{
    if (!state_) return false;
    auto& s = *state_;
    if (!s.pack) return false;
    const PackClip* found = s.pack->findEffect(clip);
    if (!found || found->sampleCount == 0) return false;
    const std::lock_guard lock(s.inboxMutex);
    if (s.inbox.data.listener.muted) return false;
    auto& shot = s.pickUiLocked();
    shot = UiInbox{};
    shot.clip = found;
    shot.level = std::isfinite(level) ? std::max(0.f, level) : 0.f;
    shot.active = true;
    shot.serial = nextSerial(s.inbox.uiSerial);
    return true;
}

int Audio::loop(std::string_view clip, glm::vec3 position, bool spatial)
{
    if (!state_) return 0;
    auto& s = *state_;
    // O laço nasce mesmo em pausa ou sem foco; o mixer decide se soa.
    if (!s.pack) return 0;
    const PackClip* found = s.pack->findEffect(clip);
    if (!found || found->sampleCount == 0) return 0;
    const std::lock_guard lock(s.inboxMutex);
    auto* slot = s.inbox.data.loops.acquire();
    if (!slot) return 0;
    // O ID público é int positivo e não se repete nem entre partidas preparadas em paralelo.
    static std::atomic<unsigned> next{1};
    unsigned id = next.load(std::memory_order_relaxed);
    do {
        if (id > unsigned(std::numeric_limits<int>::max())) return 0;
    } while (!next.compare_exchange_weak(id,id+1,std::memory_order_relaxed));
    slot->clip = found;
    slot->position = position;
    slot->spatial = spatial;
    slot->active = true;
    slot->id = id;
    return static_cast<int>(id);
}

bool Audio::setLoop(int id, float level, float pitch, glm::vec3 position)
{
    if (!state_ || !std::isfinite(level)) return false;
    auto& s = *state_;
    const float safeLevel = std::max(0.f, level);
    const float safePitch = std::isfinite(pitch) && pitch > 0.f ? pitch : 1.f;
    Listener listener;
    float farDistance = loopFar;
    bool spatial = true;
    {
        const std::lock_guard lock(s.inboxMutex);
        const auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id));
        if (!found) return false;
        listener = s.inbox.data.listener;
        farDistance = found->farDistance;
        spatial = found->spatial;
    }
    const Path path = s.loopSpatial(listener, position, safeLevel, farDistance, spatial);
    {
        const std::lock_guard lock(s.inboxMutex);
        auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id));
        if (!found) return false;
        found->level = safeLevel;
        found->pitch = safePitch;
        found->position = position;
        found->path = path;
        return true;
    }
}

void Audio::stopLoop(int id)
{
    if (!state_) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inboxMutex);
    if (auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id))) s.inbox.data.loops.reset(*found);
}

void Audio::setVolumes(Volumes v)
{
    if (!state_) return;
    auto clamp01 = [](float x) { return std::isfinite(x) ? std::clamp(x, 0.f, 1.f) : 1.f; };
    const Volumes safe{clamp01(v.master), clamp01(v.voice), clamp01(v.effects), clamp01(v.ambient)};
    const std::lock_guard lock(state_->inboxMutex);
    state_->inbox.data.volumes = safe;
}

void Audio::setPaused(bool paused)
{
    if (!state_) return;
    const std::lock_guard lock(state_->inboxMutex);
    state_->inbox.data.paused = paused;
}

std::size_t Audio::ownedBytes() const
{
    if (!state_) return sizeof(*this);
    const std::lock_guard lock(state_->inboxMutex);
    const auto& s = *state_;
    std::size_t bytes = sizeof(*this) + sizeof(State);
    if (s.pack) {
        bytes += sizeof(Pack) +
                 s.pack->clips.capacity() * sizeof(PackClip);
        for (const auto& clip : s.pack->clips) bytes += clip.name.capacity() + 1;
    }
    bytes += s.exterior.points.capacity() * sizeof(Exterior::Point);
    for (const auto& field : s.fields) bytes += field.bytes();
    return bytes;
}

Audio::Pools Audio::poolStats() const
{
    if (!state_) return {};
    const std::lock_guard lock(state_->inboxMutex);
    const auto& data = state_->inbox.data;
    return {data.shots.usage(), data.uiShots.usage(), data.loops.usage(), data.effects.usage()};
}

void Audio::reset()
{
    if (!state_) return;
    auto& s = *state_;
    s.enclosed = false;
    const std::lock_guard lock(s.inboxMutex);
    s.clearTransientInboxLocked();
    s.inbox.data.loops.clear();
    ++s.inbox.data.generation;
    s.placeSoundsLocked();
    s.setupRainLocked();
}

} // namespace venn
