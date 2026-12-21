#include "audio.hpp"

#include <SDL3/SDL.h>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <new>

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

} // namespace

struct Audio::State {
    // Só a caixa de entrada é compartilhada; a síntese pertence à thread SDL.
    std::mutex inbox;
    Listener listener;
    std::array<Event, 16> events{};
    std::size_t count = 0;
    std::uint64_t generation = 0;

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

void Audio::update(glm::vec3 eye, glm::vec3 forward, float rain, bool strike, bool muted)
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
    }
    s.listener.muted = muted;
    if (strike && !muted && s.count < s.events.size()) {
        s.events[s.count++] = {thunderPosition, 1.f, false, true};
    }
}

std::size_t Audio::ownedBytes() const {
    return sizeof(*this) + (state_ ? sizeof(State) : 0);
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
}

} // namespace venn
