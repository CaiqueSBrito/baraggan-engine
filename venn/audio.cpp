#include "audio.hpp"
#include "exploration.hpp"
#include "renderer.hpp"

#include <SDL3/SDL.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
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
constexpr float rainNear = 1.2f;
constexpr float rainFar = 7.5f;
constexpr float rainBase = .55f;
constexpr float rainVolume = .11f;
constexpr float thunderBlend = .45f;
constexpr float rugCutoff = 900.f;
constexpr glm::vec3 up{0, 1, 0};
constexpr glm::vec3 thunderPosition{-8.f, 3.5f, -12.f};
const std::array<glm::vec3, 2> rainPositions{{
    {.14f, 1.9f, -.68f},
    {-2.44f, 1.9f, 1.42f},
}};

constexpr std::size_t shotPool = 16;
constexpr std::size_t uiPool = 8;
constexpr std::size_t loopPool = 32;
constexpr std::size_t effectPool = 12;

struct Stereo {
    float left = 0;
    float right = 0;
};

Stereo spatial(glm::vec3 source, glm::vec3 eye, glm::vec3 right, float falloff)
{
    const auto d = source - eye;
    const float horizontal = std::sqrt(d.x * d.x + d.z * d.z);
    const float pan = .85f * std::clamp(glm::dot(d, right) / std::max(horizontal, .22f), -1.f, 1.f);
    const float gain = 1.f / (1.f + falloff * glm::dot(d, d));
    return {gain * std::sqrt(.5f * (1.f - pan)), gain * std::sqrt(.5f * (1.f + pan))};
}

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

float linearRolloff(float distance, float nearDistance, float farDistance)
{
    if (!(distance > nearDistance)) return 1.f;
    if (distance >= farDistance) return 0.f;
    return std::clamp(1.f - (distance - nearDistance) / (farDistance - nearDistance), 0.f, 1.f);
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

// A geometria é consultada apenas na thread de jogo, nunca pelo mixer.
bool segmentBox(glm::vec3 a, glm::vec3 b, glm::vec3 half)
{
    float enter = .015f, leave = .985f;
    const auto d = b - a;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 1e-6f) {
            if (a[i] < -half[i] || a[i] > half[i]) return false;
        } else {
            const float t = (-half[i] - a[i]) / d[i];
            const float u = (half[i] - a[i]) / d[i];
            enter = std::max(enter, std::min(t, u));
            leave = std::min(leave, std::max(t, u));
            if (enter > leave) return false;
        }
    }
    return true;
}

float obstruction(const Room& room, const View* view, glm::vec3 from, glm::vec3 to)
{
    int hits = 0;
    for (std::size_t i = 0; i < room.bodies.size(); ++i) {
        if (i == static_cast<std::size_t>(room.rug()) ||
            (i < room.removed.size() && room.removed[i])) continue;
        auto body = room.bodies[i];
        if (view && i < static_cast<std::size_t>(room.rug()) && i < view->motion.size()) {
            auto m = view->motion[i];
            if (m.x == 0.f && m.y == 0.f) m.x = 1.f;
            const float length = std::sqrt(m.x*m.x + m.y*m.y);
            m.x /= length;
            m.y /= length;
            const auto rotate = [m](glm::vec2 v) { return glm::vec2(m.x*v.x-m.y*v.y, m.y*v.x+m.x*v.y); };
            body.center = rotate(body.center) + glm::vec2(m.z, m.w);
            body.axis = rotate(body.axis);
        }
        const glm::vec2 across{-body.axis.y, body.axis.x};
        const auto local = [&](glm::vec3 p) {
            const glm::vec2 d{p.x-body.center.x, p.z-body.center.y};
            return glm::vec3(glm::dot(d, body.axis), p.y-(body.bottom+body.top)*.5f, glm::dot(d, across));
        };
        if (segmentBox(local(from), local(to), {body.half.x, (body.top-body.bottom)*.5f, body.half.y})) ++hits;
        if (hits >= 6) return 6.f;
    }
    for (const auto& slab : room.slabs) {
        const glm::vec3 center{(slab.low.x+slab.high.x)*.5f, (slab.bottom+slab.top)*.5f, (slab.low.y+slab.high.y)*.5f};
        const glm::vec3 half{(slab.high.x-slab.low.x)*.5f, (slab.top-slab.bottom)*.5f, (slab.high.y-slab.low.y)*.5f};
        if (segmentBox(from-center, to-center, half) && ++hits >= 6) return 6.f;
    }
    return static_cast<float>(hits);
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

SpatialResult computeCaseSpatial(const Room* room, const View* view, const Listener& listener,
                                 glm::vec3 position, float falloff)
{
    SpatialResult result{};
    result.target = spatial(position, listener.eye, listener.right, falloff);
    if (room) {
        const float walls = obstruction(*room, view, position, listener.eye);
        const float transmission = std::pow(.57f, walls);
        result.target.left *= transmission;
        result.target.right *= transmission;
        result.cutoffTarget = std::pow(.52f, walls);
    }
    return result;
}

SpatialResult computeShotSpatial(const Room* room, const View* view, const Listener& listener,
                                 glm::vec3 position, float level, float nearDistance,
                                 float farDistance, float spatialBlend, bool linear, bool occlude)
{
    SpatialResult result{};
    const float blend = std::clamp(spatialBlend, 0.f, 1.f);
    float transmission = 1.f, cutoffFactor = 1.f;
    if (blend > 0.f && occlude && room) {
        const float walls = obstruction(*room, view, position, listener.eye);
        transmission = std::pow(.57f, walls);
        cutoffFactor = std::pow(.52f, walls);
    }
    const float distance = glm::length(position - listener.eye);
    const float rolloff = linear ? linearRolloff(distance, nearDistance, farDistance)
                                 : logRolloff(distance, nearDistance, farDistance);
    const float distanceGain = rolloff * transmission;
    const Stereo panned = panGains(panFactor(position, listener.eye, listener.right));
    if (blend >= .999f) {
        result.target.left = panned.left * distanceGain * level;
        result.target.right = panned.right * distanceGain * level;
    } else {
        result.target.left = (1.f - blend) * level + blend * panned.left * distanceGain * level;
        result.target.right = (1.f - blend) * level + blend * panned.right * distanceGain * level;
    }
    result.cutoffTarget = cutoffFactor;
    return result;
}

SpatialResult computeLoopSpatial(const Room* room, const View* view, const Listener& listener,
                                 glm::vec3 position, float level, float nearDistance,
                                 float farDistance, bool linear, bool isSpatial, bool occlude,
                                 bool active, bool release)
{
    SpatialResult result{};
    if (!active || release || level <= 0.f) return result;
    if (!isSpatial) {
        result.target = {level, level};
        return result;
    }
    const float distance = glm::length(position - listener.eye);
    float transmission = 1.f, cutoffFactor = 1.f;
    if (occlude && room) {
        const float walls = obstruction(*room, view, position, listener.eye);
        transmission = std::pow(.57f, walls);
        cutoffFactor = std::pow(.52f, walls);
    }
    const float rolloff = linear ? linearRolloff(distance, nearDistance, farDistance)
                                 : logRolloff(distance, nearDistance, farDistance);
    const float gain = level * rolloff * transmission;
    const Stereo panned = panGains(panFactor(position, listener.eye, listener.right));
    result.target.left = panned.left * gain;
    result.target.right = panned.right * gain;
    result.cutoffTarget = cutoffFactor;
    return result;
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

struct PackLoop {
    std::size_t clipIndex = 0;
    glm::vec3 position{};
    float volume = 0.f;
    std::string name;
};

struct Pack {
    std::vector<unsigned char> bytes;
    std::vector<PackClip> clips;
    std::vector<PackLoop> loops;

    bool parse(std::vector<unsigned char>&& raw)
    {
        bytes = std::move(raw);
        const std::size_t size = bytes.size();
        if (size < 16 || std::memcmp(bytes.data(), "VAUDIO01", 8) != 0) return false;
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
        const auto f32 = [&](float& value) -> bool {
            std::uint32_t rawValue = 0;
            if (!u32(rawValue)) return false;
            std::memcpy(&value, &rawValue, sizeof(value));
            return true;
        };

        std::uint32_t clipCount = 0, loopCount = 0;
        if (!u32(clipCount) || !u32(loopCount)) return false;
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
            } else if (actor > 3) {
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
        if (loopCount > (size - pos) / 18) return false;
        loops.reserve(loopCount);
        for (std::uint32_t i = 0; i < loopCount; ++i) {
            std::uint16_t nameBytes = 0;
            if (!u16(nameBytes) || nameBytes > size - pos) return false;
            std::string name;
            if (nameBytes) name.assign(reinterpret_cast<const char*>(bytes.data() + pos), nameBytes);
            pos += nameBytes;
            float x = 0, y = 0, z = 0, volume = 0;
            if (!f32(x) || !f32(y) || !f32(z) || !f32(volume)) return false;
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                !std::isfinite(volume) || volume < 0.f) return false;
            std::size_t clipIndex = clips.size();
            for (std::size_t j = 0; j < clips.size(); ++j) {
                if (clips[j].name == name) {
                    clipIndex = j;
                    break;
                }
            }
            if (clipIndex == clips.size()) return false;
            loops.push_back(PackLoop{clipIndex, {x, y, z}, volume, std::move(name)});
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
    float spatialBlend = 1.f;
    float nearDistance = oneShotNear;
    float farDistance = oneShotFar;
    float cutoffTarget = 1.f;
    bool linear = false;
    bool occlude = true;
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
    float nearDistance = loopNear;
    float farDistance = loopFar;
    bool linear = false;
    bool spatial = true;
    bool occlude = true;
    bool release = false;
    bool snapGain = false;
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
    std::array<LoopInbox, 2> rain{};
    std::vector<LoopInbox> environmentLoops;
    std::size_t environmentLoopCount = 0;
    std::array<LoopInbox, loopPool> loops{};
    std::array<ShotInbox, shotPool> shots{};
    ShotInbox thunderShot{};
    std::array<UiInbox, uiPool> uiShots{};
    std::array<EffectInbox, effectPool> effects{};
    LoopInbox feedbackLoop{};
    VoiceInbox voice{};
};

struct CaseUpdateItem {
    std::size_t slot = 0;
    std::uint32_t serial = 0;
    glm::vec3 position{0};
    SpatialResult result{};
};

struct LoopUpdateItem {
    std::size_t slot = 0;
    std::uint32_t id = 0;
    glm::vec3 position{0};
    float level = 0.f;
    float nearDistance = loopNear;
    float farDistance = loopFar;
    bool linear = false;
    bool spatial = true;
    bool occlude = true;
    bool active = false;
    bool release = false;
    SpatialResult result{};
};

struct ShotUpdateItem {
    std::size_t slot = 0;
    std::uint32_t serial = 0;
    glm::vec3 position{0};
    float level = 0.f;
    float nearDistance = oneShotNear;
    float farDistance = oneShotFar;
    float spatialBlend = 1.f;
    bool linear = false;
    bool occlude = true;
    SpatialResult result{};
};

struct UpdateScratch {
    Listener listener{};
    const Room* room = nullptr;
    std::uint64_t generation = 0;
    std::uint64_t roomEpoch = 0;

    std::array<CaseUpdateItem, effectPool> effects{};
    std::size_t effectCount = 0;

    CaseUpdateItem voice{};
    bool hasVoice = false;

    LoopUpdateItem feedbackLoop{};
    bool hasFeedback = false;

    std::array<LoopUpdateItem, loopPool> loops{};
    std::size_t loopCount = 0;

    std::vector<LoopUpdateItem> environmentLoops;
    std::size_t environmentLoopCount = 0;

    std::array<LoopUpdateItem, 2> rain{};
    std::size_t rainCount = 0;

    std::array<ShotUpdateItem, shotPool> shots{};
    std::size_t shotCount = 0;

    ShotUpdateItem thunderShot{};
    bool hasThunder = false;

    void clearCounts()
    {
        effectCount = 0;
        hasVoice = false;
        hasFeedback = false;
        loopCount = 0;
        environmentLoopCount = 0;
        rainCount = 0;
        shotCount = 0;
        hasThunder = false;
    }
};

LoopUpdateItem captureLoop(std::size_t slot, const LoopInbox& loop)
{
    return LoopUpdateItem{
        slot, loop.id, loop.position, loop.level,
        loop.nearDistance, loop.farDistance, loop.linear,
        loop.spatial, loop.occlude, loop.active, loop.release, {}
    };
}

ShotUpdateItem captureShot(std::size_t slot, const ShotInbox& shot)
{
    return ShotUpdateItem{
        slot, shot.serial, shot.position, shot.level,
        shot.nearDistance, shot.farDistance, shot.spatialBlend,
        shot.linear, shot.occlude, {}
    };
}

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

    // Caixa de entrada compartilhada sob trava curta; nunca segura trava durante oclusão ou mixagem.
    std::mutex inboxMutex;
    struct Inbox {
        InboxSnapshot data;
        const Room* room = nullptr;
        std::uint64_t roomEpoch = 1;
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
        std::vector<LoopMixer> environmentLoops;
        std::array<LoopMixer, loopPool> loops{};
        std::array<ShotMixer, shotPool> shots{};
        ShotMixer thunderShot{};
        std::array<UiMixer, uiPool> uiShots{};
        std::array<EffectMixer, effectPool> effects{};
        LoopMixer feedbackLoop{};
        VoiceMixer voice{};
    } mixer;

    // Buffers reutilizados somente na thread principal para calcular oclusão fora da trava.
    UpdateScratch updateScratch;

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
        // Pré-aloca todos os vetores antes de registrar o callback para zero alocação em postmix/update.
        const std::size_t envCount = pack->loops.size();
        inbox.data.environmentLoops.resize(envCount);
        inbox.data.environmentLoopCount = 0;
        mixer.snap.environmentLoops.resize(envCount);
        mixer.snap.environmentLoopCount = 0;
        mixer.environmentLoops.resize(envCount);
        updateScratch.environmentLoops.resize(envCount);
        setupRainLocked(std::array<SpatialResult, 2>{});
    }

    void setupRainLocked(const std::array<SpatialResult, 2>& spatials)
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
            r.position = rainPositions[i];
            r.level = rainVolume * inbox.data.listener.rain / rainBase;
            r.pitch = 1.f;
            r.spatial = true;
            r.linear = true;
            r.nearDistance = rainNear;
            r.farDistance = rainFar;
            r.occlude = true;
            r.snapGain = false;
            r.active = true;
            r.id = nextSerial(inbox.rainSerial);
            r.target = spatials[i].target;
            r.cutoffTarget = spatials[i].cutoffTarget;
        }
    }

    void fillShotInbox(ShotInbox& shot, const PackClip& clip, glm::vec3 position, float level,
                       float pitch, float spatialBlend, float delay, float extraCutoff, bool occlude,
                       float nearDistance, float farDistance, bool linear, SpatialResult spatialResult)
    {
        shot = ShotInbox{};
        shot.clip = &clip;
        shot.position = position;
        shot.level = std::max(0.f, level);
        shot.pitch = std::isfinite(pitch) && pitch > 0.f ? pitch : 1.f;
        shot.delay = std::isfinite(delay) ? std::max(0.f, delay) : 0.f;
        shot.extraCutoff = extraCutoff;
        shot.spatialBlend = spatialBlend;
        shot.nearDistance = nearDistance;
        shot.farDistance = farDistance;
        shot.linear = linear;
        shot.occlude = occlude;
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

    void computeScratchSpatial(const View* view)
    {
        auto& u = updateScratch;
        for (std::size_t i = 0; i < u.effectCount; ++i) {
            auto& item = u.effects[i];
            item.result = computeCaseSpatial(u.room, view, u.listener, item.position, .20f);
        }
        if (u.hasVoice)
            u.voice.result = computeCaseSpatial(u.room, view, u.listener, u.voice.position, .20f);
        if (u.hasFeedback) {
            const auto& f = u.feedbackLoop;
            u.feedbackLoop.result = computeLoopSpatial(u.room, view, u.listener, f.position, f.level,
                                                       f.nearDistance, f.farDistance, f.linear,
                                                       f.spatial, f.occlude, f.active, f.release);
        }
        for (std::size_t i = 0; i < u.loopCount; ++i) {
            auto& item = u.loops[i];
            item.result = computeLoopSpatial(u.room, view, u.listener, item.position, item.level,
                                             item.nearDistance, item.farDistance, item.linear,
                                             item.spatial, item.occlude, item.active, item.release);
        }
        for (std::size_t i = 0; i < u.environmentLoopCount; ++i) {
            auto& item = u.environmentLoops[i];
            item.result = computeLoopSpatial(u.room, view, u.listener, item.position, item.level,
                                             item.nearDistance, item.farDistance, item.linear,
                                             item.spatial, item.occlude, item.active, item.release);
        }
        for (std::size_t i = 0; i < u.rainCount; ++i) {
            auto& item = u.rain[i];
            item.result = computeLoopSpatial(u.room, view, u.listener, item.position, item.level,
                                             item.nearDistance, item.farDistance, item.linear,
                                             item.spatial, item.occlude, item.active, item.release);
        }
        for (std::size_t i = 0; i < u.shotCount; ++i) {
            auto& item = u.shots[i];
            item.result = computeShotSpatial(u.room, view, u.listener, item.position, item.level,
                                             item.nearDistance, item.farDistance, item.spatialBlend,
                                             item.linear, item.occlude);
        }
        if (u.hasThunder) {
            const auto& t = u.thunderShot;
            u.thunderShot.result = computeShotSpatial(u.room, view, u.listener, t.position, t.level,
                                                      t.nearDistance, t.farDistance, t.spatialBlend,
                                                      t.linear, t.occlude);
        }
    }

    void publishScratchSpatialLocked()
    {
        auto& u = updateScratch;
        if (inbox.data.generation != u.generation || inbox.data.listener.muted) return;
        for (std::size_t i = 0; i < u.effectCount; ++i) {
            const auto& item = u.effects[i];
            auto& dst = inbox.data.effects[item.slot];
            if (dst.active && dst.serial == item.serial) {
                dst.target = item.result.target;
                dst.cutoffTarget = item.result.cutoffTarget;
            }
        }
        if (u.hasVoice) {
            auto& dst = inbox.data.voice;
            if (dst.playing && dst.serial == u.voice.serial) {
                dst.target = u.voice.result.target;
                dst.cutoffTarget = u.voice.result.cutoffTarget;
            }
        }
        if (u.hasFeedback) {
            auto& dst = inbox.data.feedbackLoop;
            if (dst.active && dst.id == u.feedbackLoop.id && dst.release == u.feedbackLoop.release) {
                dst.target = u.feedbackLoop.result.target;
                dst.cutoffTarget = u.feedbackLoop.result.cutoffTarget;
            }
        }
        for (std::size_t i = 0; i < u.loopCount; ++i) {
            const auto& item = u.loops[i];
            auto& dst = inbox.data.loops[item.slot];
            if (dst.active && dst.id == item.id && dst.release == item.release) {
                dst.target = item.result.target;
                dst.cutoffTarget = item.result.cutoffTarget;
            }
        }
        if (inbox.roomEpoch == u.roomEpoch) {
            for (std::size_t i = 0; i < u.environmentLoopCount; ++i) {
                const auto& item = u.environmentLoops[i];
                if (item.slot >= inbox.data.environmentLoopCount) continue;
                auto& dst = inbox.data.environmentLoops[item.slot];
                if (dst.active && dst.id == item.id && dst.release == item.release) {
                    dst.target = item.result.target;
                    dst.cutoffTarget = item.result.cutoffTarget;
                }
            }
        }
        for (std::size_t i = 0; i < u.rainCount; ++i) {
            const auto& item = u.rain[i];
            auto& dst = inbox.data.rain[item.slot];
            if (dst.active && dst.id == item.id && dst.release == item.release) {
                dst.target = item.result.target;
                dst.cutoffTarget = item.result.cutoffTarget;
            }
        }
        for (std::size_t i = 0; i < u.shotCount; ++i) {
            const auto& item = u.shots[i];
            auto& dst = inbox.data.shots[item.slot];
            if (dst.active && dst.serial == item.serial) {
                dst.target = item.result.target;
                dst.cutoffTarget = item.result.cutoffTarget;
            }
        }
        if (u.hasThunder) {
            auto& dst = inbox.data.thunderShot;
            if (dst.active && dst.serial == u.thunderShot.serial) {
                dst.target = u.thunderShot.result.target;
                dst.cutoffTarget = u.thunderShot.result.cutoffTarget;
            }
        }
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
            mix.gain = in.snapGain ? in.target : Stereo{};
            mix.cutoff = in.snapGain ? in.cutoffTarget : 1.f;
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
        const std::size_t envCount = std::min(snap.environmentLoopCount, mixer.environmentLoops.size());
        for (std::size_t i = 0; i < envCount; ++i)
            syncLoopSlot(mixer.environmentLoops[i], snap.environmentLoops[i]);
        for (std::size_t i = envCount; i < mixer.environmentLoops.size(); ++i) {
            mixer.environmentLoops[i].active = false;
            mixer.environmentLoops[i].id = 0;
            mixer.environmentLoops[i].finished = false;
        }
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

        const std::size_t envCount = std::min(snap.environmentLoopCount, mixer.environmentLoops.size());
        for (std::size_t i = 0; i < envCount; ++i)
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
            const std::size_t count = std::min(s.inbox.data.environmentLoopCount,
                                               s.mixer.snap.environmentLoops.size());
            s.mixer.snap.environmentLoopCount = count;
            if (count > 0)
                std::copy_n(s.inbox.data.environmentLoops.data(), count,
                            s.mixer.snap.environmentLoops.data());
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

void Audio::update(glm::vec3 eye, glm::vec3 forward, float rain, bool muted, const View* view)
{
    if (!state_) return;
    auto& s = *state_;
    const auto right = glm::cross(forward, up);
    const float length2 = glm::dot(right, right);
    const bool hasRight = length2 > 1e-8f;
    const glm::vec3 rightUnit = hasRight ? right / std::sqrt(length2) : glm::vec3{1, 0, 0};
    const float clampedRain = std::isfinite(rain) ? std::clamp(rain, 0.f, 1.f) : 0.f;

    auto& u = s.updateScratch;
    u.clearCounts();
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

        for (auto& loop : data.rain) {
            if (!loop.active) continue;
            loop.level = rainVolume * data.listener.rain / rainBase;
        }

        u.listener = data.listener;
        u.room = s.inbox.room;
        u.generation = data.generation;
        u.roomEpoch = s.inbox.roomEpoch;

        for (std::size_t i = 0; i < data.effects.size(); ++i) {
            const auto& e = data.effects[i];
            if (e.active) u.effects[u.effectCount++] = CaseUpdateItem{i, e.serial, e.position, {}};
        }
        if (data.voice.playing) {
            u.voice = CaseUpdateItem{0, data.voice.serial, data.voice.position, {}};
            u.hasVoice = true;
        }
        if (data.feedbackLoop.active) {
            u.feedbackLoop = captureLoop(0, data.feedbackLoop);
            u.hasFeedback = true;
        }
        for (std::size_t i = 0; i < data.loops.size(); ++i) {
            if (data.loops[i].active)
                u.loops[u.loopCount++] = captureLoop(i, data.loops[i]);
        }
        const std::size_t envCount = std::min(data.environmentLoopCount, u.environmentLoops.size());
        for (std::size_t i = 0; i < envCount; ++i) {
            if (data.environmentLoops[i].active)
                u.environmentLoops[u.environmentLoopCount++] = captureLoop(i, data.environmentLoops[i]);
        }
        for (std::size_t i = 0; i < data.rain.size(); ++i) {
            if (data.rain[i].active)
                u.rain[u.rainCount++] = captureLoop(i, data.rain[i]);
        }
        for (std::size_t i = 0; i < data.shots.size(); ++i) {
            if (data.shots[i].active)
                u.shots[u.shotCount++] = captureShot(i, data.shots[i]);
        }
        if (data.thunderShot.active) {
            u.thunderShot = captureShot(0, data.thunderShot);
            u.hasThunder = true;
        }
    }

    // Toda a oclusão é calculada fora da trava.
    s.computeScratchSpatial(view);

    {
        const std::lock_guard lock(s.inboxMutex);
        s.publishScratchSpatialLocked();
    }
}

void Audio::thunder(float delay, float volume)
{
    if (!state_) return;
    auto& s = *state_;
    if (!s.pack || !s.thunderClip || s.thunderClip->sampleCount == 0) return;
    if (!std::isfinite(volume) || !(volume > 0.f) || !std::isfinite(delay)) return;

    Listener listener;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
    }
    const SpatialResult spatialResult = computeShotSpatial(
        nullptr, nullptr, listener, thunderPosition, std::max(0.f, volume),
        loopNear, loopFar, thunderBlend, false, false);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        s.fillShotInbox(s.inbox.data.thunderShot, *s.thunderClip, thunderPosition, volume, 1.f,
                        thunderBlend, delay, 3200.f, false, loopNear, loopFar, false, spatialResult);
    }
}

void Audio::setRoom(const Room& room)
{
    if (!state_) return;
    auto& s = *state_;
    auto& u = s.updateScratch;
    u.clearCounts();
    {
        const std::lock_guard lock(s.inboxMutex);
        auto& data = s.inbox.data;
        s.inbox.room = &room;
        ++s.inbox.roomEpoch;
        s.inbox.effectSeed = 0x638d153bu;
        for (auto& effect : data.effects) effect = EffectInbox{};
        data.voice = VoiceInbox{};
        data.feedbackLoop = LoopInbox{};
        std::size_t envCount = 0;
        if (s.pack) {
            for (const auto& definition : s.pack->loops) {
                if (envCount >= data.environmentLoops.size()) break;
                if (definition.clipIndex >= s.pack->clips.size()) continue;
                const auto& clip = s.pack->clips[definition.clipIndex];
                if (clip.sampleCount == 0) continue;
                auto& loop = data.environmentLoops[envCount];
                loop = LoopInbox{};
                loop.clip = &clip;
                loop.startSample = 0.;
                loop.position = definition.position;
                loop.level = definition.volume;
                loop.pitch = 1.f;
                loop.spatial = true;
                loop.linear = false;
                loop.nearDistance = loopNear;
                loop.farDistance = loopFar;
                loop.occlude = true;
                loop.snapGain = false;
                loop.active = true;
                loop.id = nextSerial(s.inbox.envSerial);
                ++envCount;
            }
        }
        data.environmentLoopCount = envCount;

        u.listener = data.listener;
        u.room = &room;
        u.generation = data.generation;
        u.roomEpoch = s.inbox.roomEpoch;
        for (std::size_t i = 0; i < envCount && i < u.environmentLoops.size(); ++i)
            u.environmentLoops[u.environmentLoopCount++] = captureLoop(i, data.environmentLoops[i]);
        for (std::size_t i = 0; i < data.loops.size(); ++i)
            if (data.loops[i].active)
                u.loops[u.loopCount++] = captureLoop(i, data.loops[i]);
        for (std::size_t i = 0; i < data.rain.size(); ++i)
            if (data.rain[i].active)
                u.rain[u.rainCount++] = captureLoop(i, data.rain[i]);
        for (std::size_t i = 0; i < data.shots.size(); ++i)
            if (data.shots[i].active)
                u.shots[u.shotCount++] = captureShot(i, data.shots[i]);
        if (data.thunderShot.active) {
            u.thunderShot = captureShot(0, data.thunderShot);
            u.hasThunder = true;
        }
    }

    s.computeScratchSpatial(nullptr);

    {
        const std::lock_guard lock(s.inboxMutex);
        s.publishScratchSpatialLocked();
    }
}

void Audio::effect(int kind, glm::vec3 position)
{
    if (!state_ || kind < 0 || kind > 3) return;
    auto& s = *state_;
    Listener listener;
    const Room* room = nullptr;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
        room = s.inbox.room;
    }
    const SpatialResult spatialResult = computeCaseSpatial(room, nullptr, listener, position, .20f);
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
    const Room* room = nullptr;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
        room = s.inbox.room;
    }
    const float level = std::clamp(strength, 0.f, 1.f);
    const SpatialResult spatialResult = computeLoopSpatial(
        room, nullptr, listener, position, level, loopNear, loopFar,
        false, true, true, true, false);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        LoopInbox& loop = s.inbox.data.feedbackLoop;
        if (!loop.active) {
            loop = LoopInbox{};
            loop.clip = s.feedbackClip;
            loop.startSample = 0.;
            loop.spatial = true;
            loop.linear = false;
            loop.nearDistance = loopNear;
            loop.farDistance = loopFar;
            loop.occlude = true;
            loop.snapGain = false;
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
    if (text && actor >= 0 && actor <= 3 && s.pack) {
        clip = s.pack->findVoice(actor, text);
        if (clip && clip->sampleCount == 0) clip = nullptr;
    }

    Listener listener;
    const Room* room = nullptr;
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
        room = s.inbox.room;
    }

    const double rem = std::isfinite(remaining) ? static_cast<double>(remaining) : 0.;
    const double start = std::clamp(
        static_cast<double>(clip->sampleCount) - rem * static_cast<double>(clip->sampleRate),
        0., static_cast<double>(clip->sampleCount));
    const SpatialResult spatialResult = computeCaseSpatial(room, nullptr, listener, position, .20f);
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
    const Room* room = nullptr;
    float variation = 1.f;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        listener = s.inbox.data.listener;
        room = s.inbox.room;
        variation = 1.f + .06f * noise(s.inbox.seed);
    }
    const PackClip* clip = s.stepGroundClip;
    if (room) {
        if (const Zone* zone = room->zone(foot)) {
            std::size_t length = 0;
            while (length < sizeof(zone->name) && zone->name[length] != '\0') ++length;
            const std::string_view name(zone->name, length);
            const bool tile = name.find("Cozinha") != std::string_view::npos ||
                              name.find("Lavanderia") != std::string_view::npos;
            clip = tile ? s.stepTileClip : s.stepWoodClip;
        }
    }
    if (!clip || clip->sampleCount == 0) return;
    const float level = std::clamp(strength, 0.f, 1.f) * (rug ? .54f : .68f);
    const SpatialResult spatialResult = computeShotSpatial(
        room, nullptr, listener, foot, level, oneShotNear, oneShotFar, 1.f, false, true);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return;
        s.fillShotInbox(s.pickShotLocked(), *clip, foot, level, variation, 1.f, 0.f,
                        rug ? rugCutoff : 0.f, true, oneShotNear, oneShotFar, false, spatialResult);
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
    const Room* room = nullptr;
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return false;
        listener = s.inbox.data.listener;
        room = s.inbox.room;
    }
    const SpatialResult spatialResult = computeShotSpatial(
        room, nullptr, listener, position, safeLevel, oneShotNear, oneShotFar, 1.f, false, true);
    {
        const std::lock_guard lock(s.inboxMutex);
        if (s.inbox.data.listener.muted || s.inbox.data.paused) return false;
        s.fillShotInbox(s.pickShotLocked(), *found, position, safeLevel, pitch, 1.f, 0.f, 0.f,
                        true, oneShotNear, oneShotFar, false, spatialResult);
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
        slot.startSample = 0.;
        slot.position = position;
        slot.level = 0.f;
        slot.pitch = 1.f;
        slot.spatial = spatial;
        slot.linear = false;
        slot.nearDistance = loopNear;
        slot.farDistance = loopFar;
        slot.occlude = true;
        slot.snapGain = false;
        slot.active = true;
        slot.id = static_cast<std::uint32_t>(s.newLoopIdLocked(i));
        slot.target = {};
        slot.cutoffTarget = 1.f;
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
    const Room* room = nullptr;
    LoopUpdateItem entry{};
    {
        const std::lock_guard lock(s.inboxMutex);
        auto* found = s.findLoopLocked(static_cast<std::uint32_t>(id));
        if (!found) return false;
        listener = s.inbox.data.listener;
        room = s.inbox.room;
        entry.id = found->id;
        entry.nearDistance = found->nearDistance;
        entry.farDistance = found->farDistance;
        entry.linear = found->linear;
        entry.spatial = found->spatial;
        entry.occlude = found->occlude;
        entry.active = found->active;
        entry.release = found->release;
    }
    const SpatialResult spatialResult = computeLoopSpatial(
        room, nullptr, listener, position, safeLevel, entry.nearDistance, entry.farDistance,
        entry.linear, entry.spatial, entry.occlude, entry.active, entry.release);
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
                 s.pack->clips.capacity() * sizeof(PackClip) +
                 s.pack->loops.capacity() * sizeof(PackLoop);
        for (const auto& clip : s.pack->clips) bytes += clip.name.capacity() + 1;
        for (const auto& loop : s.pack->loops) bytes += loop.name.capacity() + 1;
    }
    bytes += s.inbox.data.environmentLoops.capacity() * sizeof(LoopInbox);
    bytes += s.mixer.snap.environmentLoops.capacity() * sizeof(LoopInbox);
    bytes += s.mixer.environmentLoops.capacity() * sizeof(LoopMixer);
    bytes += s.updateScratch.environmentLoops.capacity() * sizeof(LoopUpdateItem);
    return bytes;
}

void Audio::reset()
{
    if (!state_) return;
    auto& s = *state_;
    Listener listener;
    const Room* room = nullptr;
    {
        const std::lock_guard lock(s.inboxMutex);
        listener = s.inbox.data.listener;
        room = s.inbox.room;
    }
    std::array<SpatialResult, 2> rainSpatials{};
    if (s.rainClip && s.rainClip->sampleCount > 0) {
        const float level = rainVolume * listener.rain / rainBase;
        for (std::size_t i = 0; i < rainSpatials.size(); ++i) {
            rainSpatials[i] = computeLoopSpatial(room, nullptr, listener, rainPositions[i], level,
                                                 rainNear, rainFar, true, true, true, true, false);
        }
    }
    {
        const std::lock_guard lock(s.inboxMutex);
        auto& data = s.inbox.data;
        for (auto& effect : data.effects) effect = EffectInbox{};
        for (auto& shot : data.shots) shot = ShotInbox{};
        data.thunderShot = ShotInbox{};
        for (auto& shot : data.uiShots) shot = UiInbox{};
        for (auto& loop : data.loops) loop = LoopInbox{};
        data.environmentLoopCount = 0;
        data.feedbackLoop = LoopInbox{};
        data.voice = VoiceInbox{};
        ++s.inbox.loopEpoch;
        ++s.inbox.roomEpoch;
        ++data.generation;
        s.setupRainLocked(rainSpatials);
    }
}

} // namespace venn
