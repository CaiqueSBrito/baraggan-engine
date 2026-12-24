#include "audio.hpp"
#include "acoustics.hpp"

#include <SDL3/SDL.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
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
constexpr float rugCutoff = 900.f;
constexpr glm::vec3 up{0, 1, 0};
constexpr float hearingRange = 16.f;    // Além disso só chega o que atravessa em linha reta.
constexpr float hearingStep = .25f;     // Quanto o ouvinte anda antes de refazer o caminho do som.
constexpr float hearingJump = 2.f;      // Daí em diante é outro lugar, não um passo.
constexpr int hearingBudget = 8192;     // Células por quadro.
constexpr float rainSpacing = 2.f;
constexpr float rainMargin = .6f;
constexpr std::size_t rainBudget = 2;   // Pontos de chuva revistos por quadro.

constexpr std::size_t shotPool = 16;
constexpr std::size_t uiPool = 8;
constexpr std::size_t loopPool = 32;
constexpr std::size_t effectPool = 12;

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

float panFactor(glm::vec3 source, glm::vec3 eye, glm::vec3 right)
{
    const auto d = source - eye;
    const float horizontal = std::sqrt(d.x * d.x + d.z * d.z);
    return .85f * std::clamp(glm::dot(d, right) / std::max(horizontal, .22f), -1.f, 1.f);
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

struct SpatialResult {
    Stereo target{};
    float cutoffTarget = 1.f;
};

SpatialResult spread(const Listener& listener, const Acoustics::Sound& sound, float gain)
{
    const Stereo panned = panGains(panFactor(sound.position, listener.eye, listener.right));
    return {{panned.left * gain, panned.right * gain}, sound.cutoff};
}

void outputCase(float* frame, int channels, float sample, Stereo& gain, Stereo target,
                float& filter, float cutoff, float dt, float slew)
{
    gain.left = follow(gain.left, target.left, slew);
    gain.right = follow(gain.right, target.right, slew);
    const float rate = (500.f + 14000.f * cutoff) * dt;
    mix(frame, channels, follow(filter, sample, std::min(1.f, rate)), gain);
}

std::uint32_t nextSerial(std::uint32_t& counter)
{
    if (++counter == 0) counter = 1;
    return counter;
}

struct PackClip {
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
    std::string name;
};

struct Pack {
    std::vector<unsigned char> bytes;
    std::vector<PackClip> clips;

    bool parse(std::vector<unsigned char>&& raw)
    {
        bytes = std::move(raw);
        const std::size_t size = bytes.size();
        if (size < 16 || std::memcmp(bytes.data(), "VAUDIO02", 8) != 0) return false;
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
            for (std::uint32_t b = 0; b < clip.blockCount; ++b) {
                const unsigned char* header = bytes.data() + clip.dataOffset + static_cast<std::size_t>(b) * blockAlign;
                if (header[2] > 88 || header[3] != 0) return false;
            }
            pos += dataBytes;
            clips.push_back(std::move(clip));
        }
        return pos == size;
    }

    const PackClip* findEffect(std::string_view name) const
    {
        for (const auto& clip : clips)
            if (clip.kind == 0 && std::string_view(clip.name) == name) return &clip;
        return nullptr;
    }

    const PackClip* findVoice(int actor, const char* text) const
    {
        if (!text) return nullptr;
        const std::string_view wanted(text);
        for (const auto& clip : clips)
            if (clip.kind == 1 && static_cast<int>(clip.actor) == actor && std::string_view(clip.name) == wanted)
                return &clip;
        return nullptr;
    }
};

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
    Stereo target{};
    float level = 0.f;
    float pitch = 1.f;
    float delay = 0.f;
    float extraCutoff = 0.f;
    float cutoffTarget = 1.f;
    bool active = false;
    std::uint32_t serial = 0;
};

struct ShotMixer {
    Resampler resampler;
    Stereo gain{};
    float delay = 0.f;
    float cutoff = 1.f;
    float filter = 0.f;
    std::uint32_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct UiInbox {
    const PackClip* clip = nullptr;
    float level = 0.f;
    bool active = false;
    std::uint32_t serial = 0;
};

struct UiMixer {
    Resampler resampler;
    std::uint32_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct LoopInbox {
    const PackClip* clip = nullptr;
    glm::vec3 position{0};
    Stereo target{};
    double startSample = 0.;
    float level = 0.f;
    float pitch = 1.f;
    float cutoffTarget = 1.f;
    float farDistance = loopFar;
    bool spatial = true;
    bool release = false;
    bool active = false;
    std::uint32_t id = 0;
};

struct LoopMixer {
    Resampler resampler;
    Stereo gain{};
    float cutoff = 1.f;
    float filter = 0.f;
    std::uint32_t id = 0;
    bool active = false;
    bool finished = false;
};

struct EffectInbox {
    glm::vec3 position{0};
    Stereo target{};
    float cutoffTarget = 1.f;
    std::uint32_t seed = 1;
    int kind = 0;
    bool active = false;
    std::uint32_t serial = 0;
};

struct EffectMixer {
    Stereo gain{};
    float cutoff = 1.f;
    float filter = 0.f;
    float age = 0.f;
    float phase = 0.f;
    float low = 0.f;
    std::uint32_t seed = 1;
    int kind = 0;
    std::uint32_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct VoiceInbox {
    const PackClip* clip = nullptr;
    double startSample = 0.;
    glm::vec3 position{0};
    Stereo target{};
    float cutoffTarget = 1.f;
    int actor = -1;
    float mouth = 0.f;
    bool playing = false;
    std::uint32_t serial = 0;
};

struct VoiceMixer {
    Resampler resampler;
    Stereo gain{};
    float cutoff = 1.f;
    float filter = 0.f;
    float mouth = 0.f;
    std::uint32_t serial = 0;
    bool active = false;
    bool finished = false;
};

struct InboxSnapshot {
    Listener listener{};
    bool paused = false;
    std::uint64_t generation = 1;
    std::array<LoopInbox, 2> rain{}; // Um por ouvido.
    std::array<LoopInbox, Room::maxSounds> environmentLoops{};
    std::array<LoopInbox, loopPool> loops{};
    std::array<ShotInbox, shotPool> shots{};
    ShotInbox thunderShot{};
    std::array<UiInbox, uiPool> uiShots{};
    std::array<EffectInbox, effectPool> effects{};
    LoopInbox feedbackLoop{};
    VoiceInbox voice{};
};

// Fonte cujo caminho é recalculado no quadro; os ponteiros são de vagas fixas da caixa de entrada.
struct Pending {
    enum class Kind : std::uint8_t { Case, Shot, Loop };
    Stereo* target = nullptr;
    float* cutoffTarget = nullptr;
    glm::vec3 position{0};
    float level = 0.f, farDistance = loopFar;
    Kind kind = Kind::Case;
    bool spatial = true;
    SpatialResult result{};
};

// O som de fora chega de todos os lados da casa: portas, janelas e rombos o deixam entrar.
struct Exterior {
    struct Point {
        glm::vec3 position;
        Acoustics::Sound sound;
    };
    std::vector<Point> points;
    std::size_t next = 0;
    SpatialResult result{{.7071f, .7071f}, 1.f};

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
            const float l = weight * heard.target.left * heard.target.left;
            const float r = weight * heard.target.right * heard.target.right;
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
    // O pack é carregado uma única vez antes de registrar o callback; depois é somente leitura.
    std::unique_ptr<Pack> pack;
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
    Exterior exterior;
    std::array<Pending, effectPool + shotPool + loopPool + Room::maxSounds + 2> pending{};
    std::size_t pendingCount = 0;

    // Caixa de entrada compartilhada sob trava curta; nunca segura trava durante oclusão ou mixagem.
    std::mutex inboxMutex;
    struct Inbox {
        InboxSnapshot data;
        std::uint32_t seed = 0x589d34e1u;
        std::uint32_t effectSeed = 0x638d153bu;
        std::uint32_t shotSerial = 0;
        std::uint32_t uiSerial = 0;
        std::uint32_t effectSerial = 0;
        std::uint32_t voiceSerial = 0;
        std::uint32_t feedbackSerial = 0;
        std::uint32_t rainSerial = 0;
        std::uint32_t envSerial = 0;
        std::uint32_t loopEpoch = 0;
    } inbox;

    // Estado exclusivo da thread de áudio (callback postmix).
    struct Mixer {
        InboxSnapshot snap;
        std::array<LoopMixer, 2> rain{};
        std::array<LoopMixer, Room::maxSounds> environmentLoops{};
        std::array<LoopMixer, loopPool> loops{};
        std::array<ShotMixer, shotPool> shots{};
        ShotMixer thunderShot{};
        std::array<UiMixer, uiPool> uiShots{};
        std::array<EffectMixer, effectPool> effects{};
        LoopMixer feedbackLoop{};
        VoiceMixer voice{};
    } mixer;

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
        const char* base = SDL_GetBasePath();
        if (!base) return;
        std::string path(base);
        path += "audio.pack";
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) return;
        const auto size = file.tellg();
        if (size < 16 || size > std::streamoff(256 * 1024 * 1024)) return;
        std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) return;
        auto loaded = std::make_unique<Pack>();
        if (!loaded->parse(std::move(bytes))) return;
        pack = std::move(loaded);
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

    SpatialResult caseSpatial(const Listener& listener, glm::vec3 position)
    {
        const auto sound = hear(position);
        const auto d = sound.position - listener.eye;
        return spread(listener, sound, sound.gain / (1.f + .20f * glm::dot(d, d)));
    }

    SpatialResult pointSpatial(const Listener& listener, glm::vec3 position, float level,
                               float nearDistance, float farDistance)
    {
        const float gain = level * logRolloff(glm::distance(position, listener.eye), nearDistance, farDistance);
        if (gain <= 0.f) return {};
        const auto sound = hear(position);
        return spread(listener, sound, gain * sound.gain);
    }

    SpatialResult shotSpatial(const Listener& listener, glm::vec3 position, float level)
    {
        return pointSpatial(listener, position, level, oneShotNear, oneShotFar);
    }

    SpatialResult loopSpatial(const Listener& listener, glm::vec3 position, float level,
                              float farDistance, bool isSpatial)
    {
        if (!isSpatial) return {{level, level}, 1.f};
        return pointSpatial(listener, position, level, loopNear, farDistance);
    }

    // O trovão vem de longe: parte sempre chega, e o resto entra pelos mesmos lugares que a chuva.
    SpatialResult thunderSpatial(float level) const
    {
        const auto& e = exterior.result;
        return {{level * (1.f - thunderBlend + thunderBlend * e.target.left),
                 level * (1.f - thunderBlend + thunderBlend * e.target.right)}, e.cutoffTarget};
    }

    void aimRainLocked()
    {
        const float level = rainVolume * inbox.data.listener.rain / rainBase;
        auto& rain = inbox.data.rain;
        rain[0].target = {level * exterior.result.target.left, 0.f};
        rain[1].target = {0.f, level * exterior.result.target.right};
        for (auto& loop : rain) loop.cutoffTarget = exterior.result.cutoffTarget;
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
                       float pitch, float delay, float extraCutoff, SpatialResult spatialResult)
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
        shot.target = spatialResult.target;
        shot.cutoffTarget = spatialResult.cutoffTarget;
    }

    ShotInbox& pickShotLocked()
    {
        for (auto& shot : inbox.data.shots)
            if (!shot.active) return shot;
        auto* oldest = &inbox.data.shots[0];
        for (auto& shot : inbox.data.shots)
            if (shot.serial < oldest->serial) oldest = &shot;
        return *oldest;
    }

    UiInbox& pickUiLocked()
    {
        for (auto& shot : inbox.data.uiShots)
            if (!shot.active) return shot;
        auto* oldest = &inbox.data.uiShots[0];
        for (auto& shot : inbox.data.uiShots)
            if (shot.serial < oldest->serial) oldest = &shot;
        return *oldest;
    }

    int newLoopIdLocked(std::size_t slot)
    {
        ++inbox.loopEpoch;
        inbox.loopEpoch &= 0x01ffffffu;
        if (inbox.loopEpoch == 0) inbox.loopEpoch = 1;
        return static_cast<int>((inbox.loopEpoch << 6) | static_cast<std::uint32_t>(slot + 1));
    }

    LoopInbox* findLoopLocked(std::uint32_t id)
    {
        if (id == 0) return nullptr;
        const std::uint32_t low = id & 63u;
        if (low == 0 || low > loopPool) return nullptr;
        auto& loop = inbox.data.loops[low - 1u];
        return loop.active && loop.id == id ? &loop : nullptr;
    }

    void clearTransientInboxLocked()
    {
        for (auto& effect : inbox.data.effects) effect = EffectInbox{};
        for (auto& shot : inbox.data.shots) shot = ShotInbox{};
        inbox.data.thunderShot = ShotInbox{};
        for (auto& shot : inbox.data.uiShots) shot = UiInbox{};
        inbox.data.voice = VoiceInbox{};
        inbox.data.feedbackLoop = LoopInbox{};
    }

    void collectLocked()
    {
        auto& data = inbox.data;
        pendingCount = 0;
        const auto add = [&](auto& slot, Pending::Kind kind) -> Pending& {
            auto& item = pending[pendingCount++];
            item = Pending{};
            item.target = &slot.target;
            item.cutoffTarget = &slot.cutoffTarget;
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
        for (std::size_t i = 0; i < pendingCount; ++i) {
            auto& item = pending[i];
            switch (item.kind) {
            case Pending::Kind::Case: item.result = caseSpatial(listener, item.position); break;
            case Pending::Kind::Shot: item.result = shotSpatial(listener, item.position, item.level); break;
            case Pending::Kind::Loop:
                item.result = loopSpatial(listener, item.position, item.level, item.farDistance, item.spatial);
                break;
            }
        }
    }

    // Só a thread principal reocupa vagas: uma que o mixer liberou no meio-tempo continua livre.
    void publishLocked()
    {
        for (std::size_t i = 0; i < pendingCount; ++i) {
            const auto& item = pending[i];
            *item.target = item.result.target;
            *item.cutoffTarget = item.result.cutoffTarget;
        }
        auto& thunder = inbox.data.thunderShot;
        const auto result = thunderSpatial(thunder.level);
        thunder.target = result.target;
        thunder.cutoffTarget = result.cutoffTarget;
        aimRainLocked();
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
            mix.resampler.init(pack.get(), in.clip, in.startSample, true);
            mix.gain = {};
            mix.cutoff = 1.f;
            mix.filter = 0.f;
            mix.id = in.id;
            mix.active = true;
            mix.finished = false;
        } else if (mix.finished && !in.release) {
            mix.gain = {};
            mix.cutoff = 1.f;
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
            mix.gain = in.target;
            mix.delay = in.delay;
            mix.cutoff = in.cutoffTarget;
            mix.filter = 0.f;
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
            mix.gain = {};
            mix.cutoff = 1.f;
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
            mix.mouth = 0.f;
            mix.finished = false;
            return;
        }
        if (in.serial != mix.serial) {
            mix.resampler.init(pack.get(), in.clip, in.startSample, false);
            mix.gain = {};
            mix.cutoff = 1.f;
            mix.filter = 0.f;
            mix.mouth = 0.f;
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
        for (std::size_t i = 0; i < mixer.loops.size(); ++i)
            syncLoopSlot(mixer.loops[i], snap.loops[i]);
        syncLoopSlot(mixer.feedbackLoop, snap.feedbackLoop);
        for (std::size_t i = 0; i < mixer.shots.size(); ++i)
            syncShotSlot(mixer.shots[i], snap.shots[i]);
        syncShotSlot(mixer.thunderShot, snap.thunderShot);
        for (std::size_t i = 0; i < mixer.uiShots.size(); ++i)
            syncUiSlot(mixer.uiShots[i], snap.uiShots[i]);
        for (std::size_t i = 0; i < mixer.effects.size(); ++i)
            syncEffectSlot(mixer.effects[i], snap.effects[i]);
        syncVoiceSlot(mixer.voice, snap.voice);
    }

    void renderLoop(LoopMixer& mixSlot, const LoopInbox& in, float* buffer, int frames, int channels,
                    float dt, float attack, float release, float invFreq)
    {
        if (!mixSlot.active || !mixSlot.resampler.clip) return;
        const double advance = static_cast<double>(mixSlot.resampler.clip->sampleRate) * invFreq * in.pitch;
        const float targetEnergy = std::abs(in.target.left) + std::abs(in.target.right);
        for (int i = 0; i < frames; ++i) {
            float sample = 0.f;
            if (!mixSlot.resampler.sample(advance, sample)) {
                mixSlot.active = false;
                mixSlot.finished = true;
                return;
            }
            const float gainEnergy = std::abs(mixSlot.gain.left) + std::abs(mixSlot.gain.right);
            const float blend = targetEnergy < gainEnergy ? attack : release;
            mixSlot.gain.left = follow(mixSlot.gain.left, in.target.left, blend);
            mixSlot.gain.right = follow(mixSlot.gain.right, in.target.right, blend);
            mixSlot.cutoff += (in.cutoffTarget - mixSlot.cutoff) * blend;
            float output = sample;
            if (mixSlot.cutoff < .999f) {
                const float coefficient = lowPassCoefficient(22000.f * mixSlot.cutoff, dt);
                mixSlot.filter = follow(mixSlot.filter, sample, coefficient);
                output = mixSlot.filter;
            } else {
                mixSlot.filter = sample;
            }
            mix(buffer + i * channels, channels, output, mixSlot.gain);
        }
        if (in.release && std::abs(mixSlot.gain.left) + std::abs(mixSlot.gain.right) < .002f) {
            mixSlot.active = false;
            mixSlot.finished = true;
            mixSlot.gain = {};
            mixSlot.cutoff = 1.f;
            mixSlot.filter = 0.f;
        }
    }

    void renderShot(ShotMixer& mixSlot, const ShotInbox& in, float* buffer, int frames, int channels,
                    float dt, float slew, float invFreq)
    {
        if (!mixSlot.active || !mixSlot.resampler.clip) return;
        const double advance = static_cast<double>(mixSlot.resampler.clip->sampleRate) * invFreq * in.pitch;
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
            mixSlot.gain.left = follow(mixSlot.gain.left, in.target.left, slew);
            mixSlot.gain.right = follow(mixSlot.gain.right, in.target.right, slew);
            mixSlot.cutoff += (in.cutoffTarget - mixSlot.cutoff) * slew;
            float cutoffHz = 22000.f * mixSlot.cutoff;
            if (in.extraCutoff > 0.f) cutoffHz = std::min(cutoffHz, in.extraCutoff);
            float output = sample;
            if (cutoffHz < 21000.f) {
                const float coefficient = lowPassCoefficient(cutoffHz, dt);
                mixSlot.filter = follow(mixSlot.filter, sample, coefficient);
                output = mixSlot.filter;
            } else {
                mixSlot.filter = sample;
            }
            mix(buffer + i * channels, channels, output, mixSlot.gain);
        }
    }

    void renderWorld(float* buffer, int frames, int channels, float dt, float slew, float invFreq)
    {
        const float attack = 1.f - std::exp(-dt / loopAttack);
        const float release = 1.f - std::exp(-dt / loopRelease);
        const auto& snap = mixer.snap;

        for (int i = 0; i < frames; ++i) {
            float* frame = buffer + i * channels;
            for (std::size_t e = 0; e < mixer.effects.size(); ++e) {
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
                outputCase(frame, channels, sample * .45f, effect.gain, snap.effects[e].target,
                           effect.filter, snap.effects[e].cutoffTarget, dt, slew);
            }
        }

        for (std::size_t i = 0; i < mixer.environmentLoops.size(); ++i)
            if (mixer.environmentLoops[i].active)
                renderLoop(mixer.environmentLoops[i], snap.environmentLoops[i], buffer, frames, channels, dt, attack, release, invFreq);
        for (std::size_t i = 0; i < mixer.loops.size(); ++i)
            if (mixer.loops[i].active)
                renderLoop(mixer.loops[i], snap.loops[i], buffer, frames, channels, dt, attack, release, invFreq);
        if (mixer.feedbackLoop.active)
            renderLoop(mixer.feedbackLoop, snap.feedbackLoop, buffer, frames, channels, dt, attack, release, invFreq);
        for (std::size_t i = 0; i < mixer.shots.size(); ++i)
            if (mixer.shots[i].active)
                renderShot(mixer.shots[i], snap.shots[i], buffer, frames, channels, dt, slew, invFreq);
        if (mixer.thunderShot.active)
            renderShot(mixer.thunderShot, snap.thunderShot, buffer, frames, channels, dt, slew, invFreq);
        for (std::size_t i = 0; i < mixer.rain.size(); ++i)
            if (mixer.rain[i].active)
                renderLoop(mixer.rain[i], snap.rain[i], buffer, frames, channels, dt, attack, release, invFreq);

        auto& voice = mixer.voice;
        if (voice.active && voice.resampler.clip) {
            const double advance = static_cast<double>(voice.resampler.clip->sampleRate) * invFreq;
            float peak = 0.f;
            bool exhausted = false;
            for (int i = 0; i < frames; ++i) {
                float sample = 0.f;
                if (!voice.resampler.sample(advance, sample)) {
                    exhausted = true;
                    break;
                }
                peak = std::max(peak, std::abs(sample));
                outputCase(buffer + i * channels, channels, sample, voice.gain, snap.voice.target,
                           voice.filter, snap.voice.cutoffTarget, dt, slew);
            }
            if (exhausted) {
                voice.active = false;
                voice.finished = true;
                voice.mouth = 0.f;
            } else {
                voice.mouth = std::clamp(peak * 2.f, 0.f, 1.f);
            }
        }
    }

    void renderUi(float* buffer, int frames, int channels, float invFreq)
    {
        for (std::size_t i = 0; i < mixer.uiShots.size(); ++i) {
            auto& shot = mixer.uiShots[i];
            if (!shot.active) continue;
            if (!shot.resampler.clip) {
                shot.active = false;
                shot.finished = true;
                continue;
            }
            const double advance = static_cast<double>(shot.resampler.clip->sampleRate) * invFreq;
            const Stereo gain{mixer.snap.uiShots[i].level, mixer.snap.uiShots[i].level};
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
        auto& s = *static_cast<State*>(userdata);
        if (!buffer || !spec || spec->freq <= 0 || spec->channels <= 0 || bytes <= 0) return;
        const int samples = bytes / static_cast<int>(sizeof(float));
        const int frames = samples / spec->channels;

        // Trava curta #1: copia apenas parâmetros e descritores de eventos.
        {
            const std::lock_guard lock(s.inboxMutex);
            s.mixer.snap.listener = s.inbox.data.listener;
            s.mixer.snap.paused = s.inbox.data.paused;
            s.mixer.snap.generation = s.inbox.data.generation;
            s.mixer.snap.rain = s.inbox.data.rain;
            s.mixer.snap.environmentLoops = s.inbox.data.environmentLoops;
            s.mixer.snap.loops = s.inbox.data.loops;
            s.mixer.snap.shots = s.inbox.data.shots;
            s.mixer.snap.thunderShot = s.inbox.data.thunderShot;
            s.mixer.snap.uiShots = s.inbox.data.uiShots;
            s.mixer.snap.effects = s.inbox.data.effects;
            s.mixer.snap.feedbackLoop = s.inbox.data.feedbackLoop;
            s.mixer.snap.voice = s.inbox.data.voice;
        }

        // O stream ligado a este dispositivo não enfileira áudio; este buffer é a saída.
        std::fill_n(buffer, samples, 0.f);
        s.applySnapshot();
        if (s.mixer.snap.listener.muted || frames <= 0) return;

        const float dt = 1.f / static_cast<float>(spec->freq);
        const float slew = std::min(1.f, 48.f * dt);
        if (!s.mixer.snap.paused) s.renderWorld(buffer, frames, spec->channels, dt, slew, dt);
        s.renderUi(buffer, frames, spec->channels, dt);
        // Limitador suave, com margem para conversão ao formato físico.
        for (int i = 0; i < samples; ++i) {
            const float x = buffer[i];
            buffer[i] = x / (1.f + 1.08f * std::abs(x));
        }

        // Trava curta #2: verifica geração/mute e devolve conclusões e amplitude da fala.
        bool discard = false;
        {
            const std::lock_guard lock(s.inboxMutex);
            discard = s.inbox.data.generation != s.mixer.snap.generation ||
                      s.inbox.data.listener.muted;
            if (!discard) {
                for (std::size_t i = 0; i < s.mixer.uiShots.size(); ++i) {
                    const auto& mixSlot = s.mixer.uiShots[i];
                    auto& in = s.inbox.data.uiShots[i];
                    if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                        in.active = false;
                }
                if (!s.mixer.snap.paused) {
                    for (std::size_t i = 0; i < s.mixer.shots.size(); ++i) {
                        const auto& mixSlot = s.mixer.shots[i];
                        auto& in = s.inbox.data.shots[i];
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            in.active = false;
                    }
                    {
                        const auto& mixSlot = s.mixer.thunderShot;
                        auto& in = s.inbox.data.thunderShot;
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            in.active = false;
                    }
                    for (std::size_t i = 0; i < s.mixer.effects.size(); ++i) {
                        const auto& mixSlot = s.mixer.effects[i];
                        auto& in = s.inbox.data.effects[i];
                        if (mixSlot.finished && in.active && in.serial == mixSlot.serial)
                            in.active = false;
                    }
                    for (std::size_t i = 0; i < s.mixer.loops.size(); ++i) {
                        const auto& mixSlot = s.mixer.loops[i];
                        auto& in = s.inbox.data.loops[i];
                        if (mixSlot.finished && in.active && in.id == mixSlot.id && in.release)
                            in.active = false;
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
                                in.mouth = 0.f;
                            } else {
                                in.mouth = mixSlot.mouth;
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
        if (!device || !SDL_SetAudioPostmixCallback(device, postmix, this)) return false;
        registered = true;
        return SDL_ResumeAudioStreamDevice(stream);
    }
};

Audio::Audio()
{
    state_ = new (std::nothrow) State;
    if (!state_) {
        SDL_LogWarn(SDL_LOG_CATEGORY_AUDIO, "Áudio Venn inativo: sem memória para o motor de áudio");
    } else if (!state_->open()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_AUDIO, "Áudio Venn inativo: %s", SDL_GetError());
        delete state_;
        state_ = nullptr;
    }
}

Audio::~Audio()
{
    delete state_;
}

void Audio::update(glm::vec3 eye, glm::vec3 forward, float rain, bool muted)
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

    {
        const std::lock_guard lock(s.inboxMutex);
        s.publishLocked();
    }
}

void Audio::thunder(float delay, float volume)
{
    if (!state_) return;
    auto& s = *state_;
    if (!s.pack || !s.thunderClip || s.thunderClip->sampleCount == 0) return;
    if (!std::isfinite(volume) || !(volume > 0.f) || !std::isfinite(delay)) return;

    const std::lock_guard lock(s.inboxMutex);
    if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
    s.fillShotInbox(s.inbox.data.thunderShot, *s.thunderClip, {}, volume, 1.f, delay, 3200.f,
                    s.thunderSpatial(volume));
}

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
    for (auto& effect : data.effects) effect = EffectInbox{};
    data.voice = VoiceInbox{};
    data.feedbackLoop = LoopInbox{};
    s.placeSoundsLocked();
}

void Audio::effect(int kind, glm::vec3 position)
{
    if (!state_ || kind < 0 || kind > 3) return;
    auto& s = *state_;
    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
    }
    const SpatialResult spatialResult = s.caseSpatial(listener, position);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        for (auto& effect : s.inbox.data.effects) {
            if (effect.active) continue;
            effect = EffectInbox{};
            effect.active = true;
            effect.kind = kind;
            effect.seed = s.inbox.effectSeed;
            noise(s.inbox.effectSeed);
            effect.position = position;
            effect.target = spatialResult.target;
            effect.cutoffTarget = spatialResult.cutoffTarget;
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
            s.inbox.data.feedbackLoop.target = {};
            s.inbox.data.feedbackLoop.cutoffTarget = 1.f;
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
    const SpatialResult spatialResult = s.loopSpatial(listener, position, level, loopFar, true);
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
        loop.target = spatialResult.target;
        loop.cutoffTarget = spatialResult.cutoffTarget;
    }
}

float Audio::voice(int actor, glm::vec3 position, const char* text, float remaining)
{
    if (!state_) return 0.f;
    auto& s = *state_;
    const PackClip* clip = nullptr;
    if (text && actor >= 0 && s.pack) {
        clip = s.pack->findVoice(actor, text);
        if (clip && clip->sampleCount == 0) clip = nullptr;
    }

    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return 0.f;
        auto& voice = s.inbox.data.voice;
        // Só reaproveita a fala se ator e clipe forem os mesmos; texto trocado reinicia.
        if (voice.actor == actor && clip != nullptr && voice.clip == clip) {
            voice.position = position;
            return voice.mouth;
        }
        if (!clip) {
            voice = VoiceInbox{};
            return 0.f;
        }
        listener = s.inbox.data.listener;
    }

    const double rem = std::isfinite(remaining) ? static_cast<double>(remaining) : 0.;
    const double start = std::clamp(
        static_cast<double>(clip->sampleCount) - rem * static_cast<double>(clip->sampleRate),
        0., static_cast<double>(clip->sampleCount));
    const SpatialResult spatialResult = s.caseSpatial(listener, position);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return 0.f;
        auto& voice = s.inbox.data.voice;
        voice = VoiceInbox{};
        voice.clip = clip;
        voice.startSample = start;
        voice.position = position;
        voice.target = spatialResult.target;
        voice.cutoffTarget = spatialResult.cutoffTarget;
        voice.actor = actor;
        voice.mouth = 0.f;
        voice.playing = true;
        voice.serial = nextSerial(s.inbox.voiceSerial);
    }
    return 0.f;
}

void Audio::step(glm::vec3 foot, bool rug, float strength)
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
        }
    }
    if (!clip || clip->sampleCount == 0) return;
    const float level = std::clamp(strength, 0.f, 1.f) * (rug ? .54f : .68f);
    const SpatialResult spatialResult = s.shotSpatial(listener, foot, level);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        s.fillShotInbox(s.pickShotLocked(), *clip, foot, level, variation, 0.f,
                        rug ? rugCutoff : 0.f, spatialResult);
    }
}

bool Audio::play(std::string_view clip, glm::vec3 position, float level, float pitch)
{
    if (!state_) return false;
    auto& s = *state_;
    if (!s.pack) return false;
    const PackClip* found = s.pack->findEffect(clip);
    if (!found || found->sampleCount == 0) return false;
    const float safeLevel = std::isfinite(level) ? std::max(0.f, level) : 0.f;
    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return false;
        listener = s.inbox.data.listener;
    }
    const SpatialResult spatialResult = s.shotSpatial(listener, position, safeLevel);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return false;
        s.fillShotInbox(s.pickShotLocked(), *found, position, safeLevel, pitch, 0.f, 0.f, spatialResult);
        return true;
    }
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
    for (std::size_t i = 0; i < s.inbox.data.loops.size(); ++i) {
        if (s.inbox.data.loops[i].active) continue;
        auto& slot = s.inbox.data.loops[i];
        slot = LoopInbox{};
        slot.clip = found;
        slot.position = position;
        slot.spatial = spatial;
        slot.active = true;
        slot.id = static_cast<std::uint32_t>(s.newLoopIdLocked(i));
        return static_cast<int>(slot.id);
    }
    return 0;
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
    const SpatialResult spatialResult = s.loopSpatial(listener, position, safeLevel, farDistance, spatial);
    {
        const std::lock_guard lock(s.inboxMutex);
        auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id));
        if (!found) return false;
        found->level = safeLevel;
        found->pitch = safePitch;
        found->position = position;
        found->target = spatialResult.target;
        found->cutoffTarget = spatialResult.cutoffTarget;
        return true;
    }
}

void Audio::stopLoop(int id)
{
    if (!state_) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inboxMutex);
    if (auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id))) *found = LoopInbox{};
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
        bytes += sizeof(Pack) + s.pack->bytes.capacity() +
                 s.pack->clips.capacity() * sizeof(PackClip);
        for (const auto& clip : s.pack->clips) bytes += clip.name.capacity() + 1;
    }
    bytes += s.exterior.points.capacity() * sizeof(Exterior::Point);
    for (const auto& field : s.fields) bytes += field.bytes();
    return bytes;
}

void Audio::reset()
{
    if (!state_) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inboxMutex);
    s.clearTransientInboxLocked();
    for (auto& loop : s.inbox.data.loops) loop = LoopInbox{};
    ++s.inbox.loopEpoch;
    ++s.inbox.data.generation;
    s.placeSoundsLocked();
    s.setupRainLocked();
}

} // namespace venn
