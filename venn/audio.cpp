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
#include <vector>

namespace venn {
namespace {

constexpr int sampleRate = 48000;
constexpr float thunderDelay = .80f;
constexpr glm::vec3 up{0, 1, 0};
constexpr glm::vec3 thunderPosition{-8.f, 3.5f, -12.f};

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

struct Listener {
    glm::vec3 eye{0};
    glm::vec3 right{1, 0, 0};
    float rain = 0;
    bool muted = true;
};

struct Event {
    glm::vec3 position;
    float strength;
    bool rug;
    bool thunder;
};

struct RainSource {
    glm::vec3 position;
    std::uint32_t seed;
    float tone;
    float low = 0;
    float high = 0;
    float drop = 0;
    Stereo gain;

    void render(float* buffer, int frames, int channels, float dt, const Listener& listener, float slew)
    {
        auto target = spatial(position, listener.eye, listener.right, .45f);
        target.left *= listener.rain;
        target.right *= listener.rain;
        if (target.left == 0.f && target.right == 0.f && gain.left == 0.f && gain.right == 0.f) return;
        const float slow = std::min(1.f, tone * dt);
        const float fast = std::min(1.f, 5200.f * dt);
        const float decay = 1.f - std::min(1.f, 260.f * dt);
        const float dropThreshold = 1.f - 2.f * (14.f + 95.f * listener.rain) * dt;
        for (int i = 0; i < frames; ++i, buffer += channels) {
            const float n = noise(seed);
            const float band = follow(high, n, fast) - follow(low, n, slow);
            drop *= decay;
            if (n > dropThreshold) drop = .45f + .45f * static_cast<float>(seed & 255u) / 255.f;
            gain.left = follow(gain.left, target.left, slew);
            gain.right = follow(gain.right, target.right, slew);
            mix(buffer, channels, .048f * band + .042f * drop * (n - low), gain);
        }
        if (listener.rain == 0.f && gain.left + gain.right < 1e-6f) gain = {};
    }
};

struct Voice {
    Event event{};
    std::uint32_t seed = 1;
    float age = 0;
    float body = 0;
    float detail = 0;
    float phase = 0;
    float variation = 1;
    Stereo gain;
    bool active = false;

    void render(float* buffer, int frames, int channels, float dt, const Listener& listener, float slew)
    {
        if (!active) return;
        const auto target = spatial(event.position, listener.eye, listener.right, event.thunder ? .001f : .24f);
        const float duration = event.thunder ? 3.2f : event.rug ? .145f : .22f;
        const float lowRate = std::min(1.f, (event.thunder ? 165.f : event.rug ? 720.f : 1050.f) * dt);
        const float highRate = std::min(1.f, (event.thunder ? 470.f : event.rug ? 2300.f : 7800.f) * dt);
        for (int i = 0; i < frames; ++i, buffer += channels) {
            const float t = age;
            age += dt;
            if (t < 0.f) continue;
            if (t >= duration) {
                active = false;
                break;
            }
            const float n = noise(seed);
            const float low = follow(body, n, lowRate);
            const float band = follow(detail, n, highRate) - low;
            float sample;
            if (event.thunder) {
                const float front = pulse(t, .095f, 1.45f);
                const float roll = pulse(t - .40f, .28f, 2.80f);
                const float echo = pulse(t - 1.25f, .24f, 1.68f);
                sample = (.22f * low + .085f * band) * (front * front + .52f * roll * roll + .25f * echo * echo);
            } else {
                const float heel = pulse(t, .005f, event.rug ? .079f : .106f);
                const float toe = pulse(t - .046f * variation, .009f, event.rug ? .083f : .127f);
                const float envelope = heel * heel + .45f * toe * toe;
                if (event.rug) {
                    sample = (.38f * low + .12f * band) * envelope;
                } else {
                    const float tap = pulse(t, .002f, .038f);
                    const float board = pulse(t, .006f, duration);
                    sample = (.30f * low + .22f * band) * envelope + .10f * n * tap * tap
                           + .048f * std::sin(phase) * board * board;
                    phase += 6.2831853f * (113.f * variation - 82.f * t) * dt;
                }
                sample *= event.strength * (event.rug ? .54f : .68f);
            }
            gain.left = follow(gain.left, target.left, slew);
            gain.right = follow(gain.right, target.right, slew);
            mix(buffer, channels, sample, gain);
        }
    }
};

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

struct CaseSource {
    glm::vec3 position{};
    Stereo target{}, gain{};
    float cutoff = 1.f, filter = 0.f;
    void locate(const Room& room, const View* view, const Listener& listener, float falloff) {
        const float walls = obstruction(room, view, position, listener.eye);
        target = spatial(position, listener.eye, listener.right, falloff);
        const float transmission = std::pow(.57f, walls);
        target.left *= transmission;
        target.right *= transmission;
        cutoff = std::pow(.52f, walls);
    }
    void output(float* frame, int channels, float sample, float dt, float slew) {
        gain.left = follow(gain.left, target.left, slew);
        gain.right = follow(gain.right, target.right, slew);
        const float rate = (500.f + 14000.f * cutoff) * dt;
        mix(frame, channels, follow(filter, sample, std::min(1.f, rate)), gain);
    }
};

struct Clip {
    int actor;
    std::string text;
    std::vector<std::int16_t> samples;
    std::uint32_t rate;
};

struct CaseEffect {
    CaseSource source;
    float age = 0, phase = 0, low = 0;
    std::uint32_t seed = 1;
    int kind = 0;
    bool active = false;
};

struct CaseAudio {
    const Room* room;
    std::vector<Clip> clips;
    std::array<CaseEffect, 12> effects{};
    CaseSource feedback, voice;
    float feedbackTarget = 0, feedbackLevel = 0, feedbackPhase = 0;
    float mouth = 0;
    const Clip* playing = nullptr;
    double cursor = 0;
    int actor = -1;
    std::uint32_t seed = 0x638d153bu;

    explicit CaseAudio(const Room& value) : room(&value) {}

    void load() {
        const char* base = SDL_GetBasePath();
        if (!base) return;
        std::ifstream file(std::string(base) + "voices.pack", std::ios::binary | std::ios::ate);
        if (!file) return;
        const auto size = file.tellg();
        if (size < 12 || size > std::streamoff(256 * 1024 * 1024)) return;
        std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), size) || std::memcmp(bytes.data(), "VVOICE01", 8)) return;
        std::size_t pos = 8;
        const auto u32 = [&](std::uint32_t& value) {
            if (bytes.size()-pos < 4) return false;
            value = std::uint32_t(bytes[pos]) | (std::uint32_t(bytes[pos+1]) << 8) |
                    (std::uint32_t(bytes[pos+2]) << 16) | (std::uint32_t(bytes[pos+3]) << 24);
            pos += 4;
            return true;
        };
        std::uint32_t count;
        if (!u32(count) || count > (bytes.size()-pos)/16) return;
        std::vector<Clip> loaded;
        loaded.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t actor, textSize, sampleCount, rate;
            if (!u32(actor) || !u32(textSize) || !u32(sampleCount) || !u32(rate) ||
                actor > 3 || !rate || rate > 384000 || textSize > bytes.size()-pos) return;
            Clip clip{static_cast<int>(actor), {}, {}, rate};
            clip.text.assign(reinterpret_cast<const char*>(bytes.data()+pos), textSize);
            pos += textSize;
            if (sampleCount > (bytes.size()-pos)/2) return;
            clip.samples.resize(sampleCount);
            for (auto& sample : clip.samples) {
                const unsigned value = unsigned(bytes[pos]) | (unsigned(bytes[pos+1]) << 8);
                sample = static_cast<std::int16_t>(value < 32768 ? int(value) : int(value)-65536);
                pos += 2;
            }
            loaded.push_back(std::move(clip));
        }
        if (pos == bytes.size()) clips = std::move(loaded);
    }

    void clear() {
        for (auto& e : effects) e.active = false;
        feedbackTarget = feedbackLevel = feedbackPhase = mouth = 0;
        feedback = {};
        voice = {};
        playing = nullptr;
        actor = -1;
        cursor = 0;
    }

    void locate(const Listener& listener, const View* view) {
        for (auto& e : effects) if (e.active) e.source.locate(*room, view, listener, .20f);
        feedback.locate(*room, view, listener, .16f);
        if (playing) voice.locate(*room, view, listener, .20f);
    }

    void render(float* buffer, int frames, int channels, float dt, float slew) {
        float peak = 0.f;
        for (int i = 0; i < frames; ++i) {
            float* frame = buffer + i * channels;
            for (auto& e : effects) {
                if (!e.active) continue;
                const float duration = e.kind == 0 ? .30f : e.kind == 1 ? .75f : e.kind == 2 ? 2.4f : .65f;
                const float t = e.age;
                e.age += dt;
                if (t >= duration) { e.active = false; continue; }
                const float n = noise(e.seed);
                const float low = follow(e.low, n, std::min(1.f, (e.kind == 2 ? 180.f : 900.f)*dt));
                const float env = pulse(t, .003f, duration);
                e.phase += 6.2831853f * (e.kind == 3 ? 710.f : 90.f) * dt;
                float sample;
                if (e.kind == 0) sample = (.65f*low + .22f*n) * env*env;
                else if (e.kind == 1) sample = (.65f*n*std::exp(-35.f*t) + .65f*low*env*env);
                else if (e.kind == 2) sample = (.9f*low + .12f*n) * env * (.7f + .3f*std::sin(13.f*t));
                else sample = (.35f*n + .25f*std::sin(e.phase)) * env*env;
                e.source.output(frame, channels, sample*.45f, dt, slew);
            }
            const float rate = feedbackTarget > feedbackLevel ? 14.f : 5.f;
            follow(feedbackLevel, feedbackTarget, std::min(1.f, rate*dt));
            feedbackPhase += 6.2831853f * 1730.f * dt;
            if (feedbackPhase > 6.2831853f) feedbackPhase -= 6.2831853f;
            feedback.output(frame, channels, .12f*feedbackLevel*(std::sin(feedbackPhase)+.22f*std::sin(feedbackPhase*2.f)), dt, slew);
            if (playing) {
                const auto index = static_cast<std::size_t>(cursor);
                if (index >= playing->samples.size()) {
                    playing = nullptr;
                    // Não repetir a cauda se o mixer terminar antes da legenda.
                    mouth = 0;
                } else {
                    const auto next = std::min(index+1, playing->samples.size()-1);
                    const float fraction = static_cast<float>(cursor-index);
                    const float sample = (playing->samples[index]*(1.f-fraction)+playing->samples[next]*fraction) / 32768.f;
                    peak = std::max(peak, std::abs(sample));
                    voice.output(frame, channels, sample, dt, slew);
                    cursor += static_cast<double>(playing->rate)*dt;
                }
            }
        }
        mouth = playing ? std::clamp(peak * 2.f, 0.f, 1.f) : 0.f;
    }
};

} // namespace

struct Audio::State {
    // Só a caixa de entrada é compartilhada; a síntese pertence à thread SDL.
    std::mutex inbox;
    Listener listener;
    std::array<Event, 16> events{};
    std::size_t count = 0;
    std::uint64_t generation = 0;
    std::unique_ptr<CaseAudio> occurrence;

    std::uint64_t renderedGeneration = 0;
    std::uint32_t seed = 0x589d34e1u;
    std::array<Voice, 8> footsteps{};
    std::array<Voice, 4> thunder{};
    std::array<RainSource, 2> rain{{
        {{ .14f, 1.9f, -.68f}, 0x8fd5c297u, 710.f, 0.f, 0.f, 0.f, {}},
        {{-2.44f, 1.9f, 1.42f}, 0xcf3186bdu, 440.f, 0.f, 0.f, 0.f, {}},
    }};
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

    template<std::size_t N>
    void start(std::array<Voice, N>& voices, Event event, const Listener& current)
    {
        for (auto& v : voices) {
            if (v.active) continue;
            const float variation = 1.f + .15f * noise(seed);
            v = {};
            v.event = event;
            v.seed = seed;
            v.variation = variation;
            v.age = event.thunder ? -thunderDelay : 0.f;
            v.gain = spatial(event.position, current.eye, current.right, event.thunder ? .001f : .24f);
            v.active = true;
            return;
        }
    }

    static void SDLCALL postmix(void* userdata, const SDL_AudioSpec* spec, float* buffer, int bytes)
    {
        auto& s = *static_cast<State*>(userdata);
        if (spec->freq <= 0 || spec->channels <= 0) return;
        const int samples = bytes / static_cast<int>(sizeof(float));
        const int frames = samples / spec->channels;
        // O stream ligado a este dispositivo não enfileira áudio; este buffer é a saída.
        std::fill_n(buffer, samples, 0.f);
        Listener current;
        std::array<Event, 16> pending;
        std::size_t pendingCount;
        std::uint64_t currentGeneration;
        {
            const std::lock_guard lock(s.inbox);
            current = s.listener;
            pendingCount = s.count;
            std::copy_n(s.events.begin(), pendingCount, pending.begin());
            s.count = 0;
            currentGeneration = s.generation;
        }
        if (currentGeneration != s.renderedGeneration) {
            for (auto& v : s.footsteps) v.active = false;
            for (auto& v : s.thunder) v.active = false;
            for (auto& r : s.rain) r.gain = {};
            s.renderedGeneration = currentGeneration;
        }
        if (current.muted) return;
        for (std::size_t i = 0; i < pendingCount; ++i) {
            const auto& e = pending[i];
            if (e.thunder) s.start(s.thunder, e, current);
            else s.start(s.footsteps, e, current);
        }
        const float dt = 1.f / static_cast<float>(spec->freq);
        const float slew = std::min(1.f, 48.f * dt);
        for (auto& r : s.rain) r.render(buffer, frames, spec->channels, dt, current, slew);
        for (auto& v : s.footsteps) v.render(buffer, frames, spec->channels, dt, current, slew);
        for (auto& v : s.thunder) v.render(buffer, frames, spec->channels, dt, current, slew);
        {
            const std::lock_guard lock(s.inbox);
            if (s.occurrence && s.generation == currentGeneration && !s.listener.muted)
                s.occurrence->render(buffer, frames, spec->channels, dt, slew);
        }
        // Limitador suave, com margem para conversão ao formato físico.
        for (int i = 0; i < samples; ++i) {
            const float x = buffer[i];
            buffer[i] = x / (1.f + 1.08f * std::abs(x));
        }
        // Se mute/reset chegou durante a síntese, nem este bloco deve sair.
        bool discard;
        {
            const std::lock_guard lock(s.inbox);
            discard = s.generation != currentGeneration || s.listener.muted;
        }
        if (discard) std::fill_n(buffer, samples, 0.f);
    }

    bool open()
    {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
        initialized = true;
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
        SDL_LogWarn(SDL_LOG_CATEGORY_AUDIO, "Áudio Venn inativo: sem memória para o sintetizador");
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

void Audio::update(glm::vec3 eye, glm::vec3 forward, float rain, bool strike, bool muted, const View* view)
{
    if (!state_) return;
    auto& s = *state_;
    const auto right = glm::cross(forward, up);
    const float length2 = glm::dot(right, right);
    const std::lock_guard lock(s.inbox);
    s.listener.eye = eye;
    if (length2 > 1e-8f) s.listener.right = right / std::sqrt(length2);
    s.listener.rain = std::clamp(rain, 0.f, 1.f);
    if (muted && !s.listener.muted) {
        ++s.generation;
        s.count = 0;
        if (s.occurrence) s.occurrence->clear();
    }
    s.listener.muted = muted;
    if (s.occurrence && !muted) s.occurrence->locate(s.listener, view);
    if (strike && !muted && s.count < s.events.size()) {
        s.events[s.count++] = {thunderPosition, 1.f, false, true};
    }
}

void Audio::setRoom(const Room& room)
{
    if (!state_) return;
    auto occurrence = std::make_unique<CaseAudio>(room);
    occurrence->load();
    const std::lock_guard lock(state_->inbox);
    state_->occurrence = std::move(occurrence);
}

void Audio::effect(int kind, glm::vec3 position)
{
    if (!state_ || kind < 0 || kind > 3) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inbox);
    if (!s.occurrence || s.listener.muted) return;
    auto& c = *s.occurrence;
    for (auto& e : c.effects) {
        if (e.active) continue;
        e = {};
        e.active = true;
        e.kind = kind;
        e.seed = c.seed;
        noise(c.seed);
        e.source.position = position;
        e.source.locate(*c.room, nullptr, s.listener, .20f);
        return;
    }
}

void Audio::feedback(glm::vec3 position, float strength)
{
    if (!state_) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inbox);
    if (!s.occurrence || s.listener.muted) return;
    s.occurrence->feedback.position = position;
    s.occurrence->feedbackTarget = std::clamp(strength, 0.f, 1.f);
}

float Audio::voice(int actor, glm::vec3 position, const char* text, float remaining)
{
    if (!state_) return 0.f;
    auto& s = *state_;
    const std::lock_guard lock(s.inbox);
    if (!s.occurrence || s.listener.muted) return 0.f;
    auto& c = *s.occurrence;
    if (c.actor == actor) {
        c.voice.position = position;
        return c.mouth;
    }
    c.playing = nullptr;
    c.actor = -1;
    c.cursor = 0;
    c.mouth = 0;
    c.voice = {};
    if (!text || actor < 0 || actor > 3) return 0.f;
    for (const auto& clip : c.clips) {
        if (clip.actor != actor || clip.text != text || clip.samples.empty()) continue;
        c.actor = actor;
        c.playing = &clip;
        // O caderno, a perda de foco e F9 limpam o mixer, não o relógio da fala.
        c.cursor = std::max(0., double(clip.samples.size()) - double(remaining)*clip.rate);
        c.voice.position = position;
        break;
    }
    return 0.f;
}

std::size_t Audio::ownedBytes() const {
    if (!state_) return sizeof(*this);
    const std::lock_guard lock(state_->inbox);
    std::size_t bytes = sizeof(*this) + sizeof(State);
    if (const auto* c = state_->occurrence.get()) {
        bytes += sizeof(CaseAudio) + c->clips.capacity() * sizeof(Clip);
        for (const auto& clip : c->clips)
            bytes += clip.text.capacity() + 1 + clip.samples.capacity() * sizeof(std::int16_t);
    }
    return bytes;
}

void Audio::step(glm::vec3 foot, bool rug, float strength)
{
    if (!state_ || strength <= 0.f) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inbox);
    // Reserva uma entrada para o pulso de relâmpago do próximo update.
    if (!s.listener.muted && s.count < s.events.size() - 1) {
        s.events[s.count++] = {foot, std::min(strength, 1.f), rug, false};
    }
}

void Audio::reset()
{
    if (!state_) return;
    auto& s = *state_;
    const std::lock_guard lock(s.inbox);
    ++s.generation;
    s.count = 0;
    if (s.occurrence) s.occurrence->clear();
}

} // namespace venn
