#include "state_poses.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <bit>
#include <fstream>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace venn::animation {

struct PoseFile {
    std::ifstream stream;
    uint64_t size{};
    std::mutex mutex;

    explicit PoseFile(const std::filesystem::path& path) {
        stream.rdbuf()->pubsetbuf(nullptr, 0);
        stream.open(path, std::ios::binary | std::ios::ate);
        if (stream) {
            const auto end = stream.tellg();
            if (end < 0) throw std::runtime_error("animacao: tamanho do binário inválido.");
            size = uint64_t(end);
        }
    }

    void read(uint64_t offset, void* buffer, uint64_t bytes) {
        std::lock_guard lock(mutex);
        if (!stream.is_open() || offset > size || bytes > size - offset ||
            offset > uint64_t(std::numeric_limits<std::streamoff>::max()) ||
            bytes > uint64_t(std::numeric_limits<std::streamsize>::max()))
            throw std::runtime_error("animacao: faixa do binário inválida.");
        stream.clear();
        stream.seekg(std::streamoff(offset));
        stream.read(static_cast<char*>(buffer), std::streamsize(bytes));
        if (!stream) throw std::runtime_error("animacao: binário não pôde ser lido.");
    }
};

struct LazyClipPoses {
    std::shared_ptr<PoseFile> file;
    uint64_t offset{}, channels{}, count{}, payloadCount{};
    uint32_t frames{};
    bool compressed{};
    std::vector<size_t> varying;
    std::once_flag once;
    std::vector<float> values;
    std::atomic<const float*> published{nullptr};

    const float* get() {
        const float* result = published.load(std::memory_order_acquire);
        if (result) return result;
        std::call_once(once, [&] {
            std::vector<float> decoded(size_t(count), 0.f);
            if (!compressed) {
                file->read(offset, decoded.data(), count * sizeof(float));
            } else {
                std::vector<float> compact(size_t(payloadCount), 0.f);
                file->read(offset, compact.data(), payloadCount * sizeof(float));
                for (uint32_t frame = 0; frame < frames; ++frame)
                    std::copy_n(compact.data(), size_t(channels), decoded.data() + size_t(frame) * channels);
                size_t source = size_t(channels);
                for (size_t channel : varying)
                    for (uint32_t frame = 1; frame < frames; ++frame)
                        decoded[size_t(frame) * channels + channel] = compact[source++];
            }
            if (!std::ranges::all_of(decoded, [](float value) { return std::isfinite(value); }))
                throw std::runtime_error("animacao: amostras não finitas.");
            values = std::move(decoded);
            published.store(values.data(), std::memory_order_release);
        });
        return published.load(std::memory_order_acquire);
    }
};

ClipPoses::Span ClipPoses::at(float seconds, size_t joints) const {
    if (!lazy || joints != lazy->channels / Stride)
        throw std::runtime_error("animacao: juntas incompatíveis com as amostras.");
    const float* values = lazy->get();
    const auto [frame, amount] = cursor(seconds);
    const float* a = values + size_t(frame) * joints * Stride;
    return {a, a + joints * Stride, amount};
}

bool ClipPoses::posesLoaded() const {
    return lazy && lazy->published.load(std::memory_order_acquire);
}

glm::vec2 ClipPoses::rootDelta(float seconds, float advance) const {
    if (root.empty() || advance == 0.f) return {};
    const auto sample = [&](double time) {
        const double frame = std::clamp(time / double(duration), 0.0, 1.0) * double(frames - 1);
        const auto index = std::min(uint32_t(frame), frames - 2);
        const float amount = float(frame - double(index));
        return root[index] + (root[index + 1] - root[index]) * amount;
    };
    const double start = std::isfinite(seconds) ? double(seconds) : 0.0;
    const double end = start + double(advance);
    if (!loop) return sample(end) - sample(start);
    const double period = double(duration);
    const double startCycles = std::floor(start / period);
    const double endCycles = std::floor(end / period);
    return sample(end - endCycles * period) - sample(start - startCycles * period) +
           (root.back() - root.front()) * float(endCycles - startCycles);
}

Bank::Use Bank::use(std::string_view object, std::string_view model, std::string_view choice) const {
    const auto refuse = [&](const std::string& why) {
        throw std::runtime_error("animação de \"" + std::string{object} + "\": " + why +
                                 ". Prepare o jogo outra vez.");
    };
    std::shared_ptr<const Definition> definition;
    if (choice.empty()) definition = catalog.of(object, model);
    else if (const auto at = catalog.controllers.find(choice); at != catalog.controllers.end()) definition = at->second;
    else refuse("o controlador '" + std::string{choice} + "' não existe");
    if (!definition) return {};
    const auto at = models.find(model);
    const auto need = [&](const std::string& clip) {
        // Só de Automático não há o que amostrar: o estado vale e nada se desenha por cima.
        if (at == models.end()) refuse("o modelo \"" + std::string{model} + "\" não tem clipes preparados");
        if (!at->second.clips.contains(clip))
            refuse("o modelo \"" + std::string{model} + "\" não tem o clipe \"" + clip + "\"");
    };
    for (const State& state : definition->states) {
        if (!state.clip.empty()) need(state.clip);
        for (const Sample& sample : state.samples) need(sample.clip);
    }
    for (const BoneLayer& layer : definition->boneLayers) {
        need(layer.clip);
        if (layer.mode == LayerMode::Additive) need(layer.reference);
    }
    if (at == models.end()) return {std::move(definition)};
    return {std::move(definition), &at->second};
}

std::shared_ptr<const Bank> loadBank(const std::filesystem::path& folder) {
    static_assert(std::endian::native == std::endian::little, "animacao.bin é little-endian");
    std::ifstream text(folder / "animacao.json");
    if (!text) return {};
    const auto refuse = [](const std::string& why) { throw std::runtime_error("animacao: " + why + "."); };
    auto bank = std::make_shared<Bank>();
    try {
        const auto document = nlohmann::json::parse(text);
        bank->catalog = load(document);
        // O preparo pode dar ao binário um nome por revisão, sempre nesta pasta.
        const auto binary = document.value("binary", std::string{"animacao.bin"});
        if (binary.empty() || binary.starts_with('.') || binary.find_first_of("/\\:") != std::string::npos ||
            std::ranges::any_of(binary, [](unsigned char c) { return c < 32 || c == 127; }))
            refuse("nome de binário inválido");
        auto data = std::make_shared<PoseFile>(folder / binary);
        const uint64_t size = data->size;
        const auto integer = [&](const nlohmann::json& value) -> uint64_t {
            if (!value.is_number_integer()) refuse("inteiro não negativo esperado");
            if (value.is_number_unsigned()) return value.get<uint64_t>();
            const auto number = value.get<int64_t>();
            if (number < 0) refuse("inteiro não negativo esperado");
            return uint64_t(number);
        };
        const auto multiply = [&](uint64_t a, uint64_t b) -> uint64_t {
            if (b && a > std::numeric_limits<uint64_t>::max() / b) refuse("dimensões de amostras excessivas");
            return a * b;
        };
        const auto none = nlohmann::json::object(); // Sem clipes externos, o preparo não grava amostras.
        for (const auto& [modelId, entry] : (document.contains("poses") ? document.at("poses") : none).items()) {
            ModelPoses& model = bank->models[modelId];
            model.parents = entry.at("parents").get<std::vector<int32_t>>();
            if (model.parents.empty()) refuse("\"" + modelId + "\" sem juntas");
            for (const auto& [clipId, row] : entry.at("clips").items()) {
                const auto& timing = document.at("clips").at(clipId);
                ClipPoses& clip = model.clips[clipId];
                clip.duration = timing.at("duration").get<float>();
                clip.loop = timing.at("loop").get<bool>();
                const uint64_t frames = integer(row.at("frames"));
                if (!std::isfinite(clip.duration) || !(clip.duration > 0.f) ||
                    frames < 2 || frames > std::numeric_limits<uint32_t>::max())
                    refuse("duração ou quadros inválidos em \"" + clipId + "\"");
                clip.frames = uint32_t(frames);
                const auto offset = integer(row.at("offset"));
                const uint64_t channels = multiply(model.parents.size(), ClipPoses::Stride);
                const uint64_t count = multiply(frames, channels);
                auto lazy = std::make_shared<LazyClipPoses>();
                lazy->file = data;
                lazy->offset = offset;
                lazy->channels = channels;
                lazy->count = count;
                lazy->frames = clip.frames;
                lazy->compressed = row.contains("varying");
                uint64_t payloadCount = count;
                if (lazy->compressed) {
                    const auto& varying = row.at("varying");
                    if (!varying.is_array()) refuse("canais variáveis inválidos");
                    for (const auto& item : varying) {
                        const auto index = integer(item);
                        if (index >= channels || (!lazy->varying.empty() && index <= lazy->varying.back()))
                            refuse("canais variáveis inválidos");
                        lazy->varying.push_back(size_t(index));
                    }
                    const auto extra = multiply(lazy->varying.size(), frames - 1);
                    if (extra > std::numeric_limits<uint64_t>::max() - channels)
                        refuse("dimensões de amostras excessivas");
                    payloadCount = channels + extra;
                }
                const uint64_t bytes = multiply(payloadCount, sizeof(float));
                if (!data->stream.is_open() || count > std::vector<float>().max_size() ||
                    payloadCount > std::vector<float>().max_size() ||
                    bytes > uint64_t(std::numeric_limits<std::streamsize>::max()) ||
                    offset > size || bytes > size - offset)
                    refuse("amostras de \"" + clipId + "\" em \"" + modelId + "\" não cabem em animacao.bin");
                lazy->payloadCount = payloadCount;
                clip.lazy = std::move(lazy);
                static_assert(sizeof(glm::vec2) == 2 * sizeof(float));
                const auto readPairs = [&](const char* key, const char* label, std::vector<glm::vec2>& samples) {
                    const auto pairOffset = integer(row.at(key));
                    const uint64_t pairBytes = uint64_t(clip.frames) * 2 * sizeof(float);
                    if (pairOffset > uint64_t(size) || pairBytes > uint64_t(size) - pairOffset)
                        refuse(std::string{label} + " de \"" + clipId + "\" em \"" + modelId +
                               "\" não cabe em animacao.bin");
                    samples.resize(clip.frames);
                    data->read(pairOffset, samples.data(), pairBytes);
                    if (!std::ranges::all_of(samples, [](const glm::vec2& v) {
                            return std::isfinite(v.x) && std::isfinite(v.y);
                        }))
                        refuse(std::string{label} + " não finita em \"" + clipId + "\"");
                };
                if (row.contains("root_offset"))
                    readPairs("root_offset", "trajetória", clip.root);
                if (row.contains("contact_offset")) {
                    if (clip.root.empty()) refuse("contato sem trajetória em \"" + clipId + "\"");
                    readPairs("contact_offset", "contato", clip.contacts);
                    if (!std::ranges::all_of(clip.contacts, [](const glm::vec2& v) {
                            return v.x >= 0.f && v.x <= 1.f && v.y >= 0.f && v.y <= 1.f;
                        }))
                        refuse("contato fora de [0, 1] em \"" + clipId + "\"");
                }
            }
        }
    } catch (const nlohmann::json::exception& error) {
        refuse(std::string{"animacao.json inválido ("} + error.what() + ")");
    }
    return bank;
}

} // namespace venn::animation
