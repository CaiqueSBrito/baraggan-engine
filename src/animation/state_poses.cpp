#include "state_poses.hpp"

#include <nlohmann/json.hpp>

#include <bit>
#include <fstream>
#include <stdexcept>

namespace venn::animation {

Bank::Use Bank::use(std::string_view object, std::string_view model) const {
    auto definition = catalog.of(object, model);
    if (!definition) return {};
    const auto refuse = [&](const std::string& why) {
        throw std::runtime_error("animação de \"" + std::string{object} + "\": " + why +
                                 ". Prepare o jogo outra vez.");
    };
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
        if (binary.empty() || binary.starts_with('.') || binary.find_first_of("/\\") != std::string::npos)
            refuse("nome de binário inválido");
        std::ifstream data(folder / binary, std::ios::binary | std::ios::ate);
        const auto size = data ? std::streamoff(data.tellg()) : std::streamoff(0);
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
                clip.frames = row.at("frames").get<uint32_t>();
                const auto offset = row.at("offset").get<uint64_t>();
                const uint64_t count = uint64_t(clip.frames) * model.parents.size() * ClipPoses::Stride;
                if (!(clip.duration > 0.f) || clip.frames < 2 || offset > uint64_t(size) ||
                    count > (uint64_t(size) - offset) / sizeof(float))
                    refuse("amostras de \"" + clipId + "\" em \"" + modelId + "\" não cabem em animacao.bin");
                clip.values.resize(count);
                data.seekg(std::streamoff(offset));
                data.read(reinterpret_cast<char*>(clip.values.data()), std::streamsize(count * sizeof(float)));
                if (!data) refuse("animacao.bin não pôde ser lido");
                if (!std::ranges::all_of(clip.values, [](float v) { return std::isfinite(v); }))
                    refuse("amostras não finitas em \"" + clipId + "\"");
            }
        }
    } catch (const nlohmann::json::exception& error) {
        refuse(std::string{"animacao.json inválido ("} + error.what() + ")");
    }
    return bank;
}

} // namespace venn::animation
