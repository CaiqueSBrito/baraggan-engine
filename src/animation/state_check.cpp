// Conferência e ensaio de controladores para o terminal e o editor, com o mesmo código do jogo.
// Entrada (stdin): {clips, controllers, models?, instances?} e, para ensaiar, "id" e "script": lista de
// {"set":{nome:valor}}, {"fire":nome}, {"step":segundos}, {"request":estado} ou {"request":{state, duration?, curve?}},
// {"weight":{camada:peso ou null}}, {"save":true} (o quadro leva "saved") ou {"restore":salvo}, que retoma noutro
// processo. Cada quadro retira os fatos pendentes em "events". Código 0: válido; o ensaio sai no
// stdout como {"frames":[...]}. Código 1: motivo no stderr.
#include "state_machine.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

using nlohmann::json;
using namespace venn::animation;

namespace {
// Uma entrada por camada; a de uma árvore traz as amostras que pesam, com pesos que somam 1.
json frame(Instance& instance) {
    json sources = json::array();
    const auto all = instance.sources();
    for (size_t first = 0, last = 0; first < all.size(); first = last) {
        for (last = first + 1; last < all.size() && all[last].blend; ++last) {}
        const Source& head = all[first];
        if (head.phase < 0.f) {
            sources.push_back({{"clip", head.clip}, {"seconds", head.seconds}, {"alpha", head.alpha}});
            continue;
        }
        // Os pesos saem de trás para a frente dos alfas sucessivos.
        json samples = json::array();
        float left = 1.f;
        for (size_t i = last; i-- > first;) {
            const float weight = i == first ? left : left * all[i].alpha;
            left -= weight;
            samples.insert(samples.begin(), json{{"clip", all[i].clip}, {"seconds", all[i].seconds},
                                                 {"weight", weight}, {"index", all[i].sample}});
        }
        sources.push_back({{"clip", ""}, {"alpha", head.alpha}, {"phase", head.phase}, {"samples", std::move(samples)}});
    }
    json layers = json::array();
    for (const BoneLayerState& layer : instance.boneLayers()) {
        json entry = {{"id", layer.spec->id}, {"clip", layer.spec->clip},
                      {"mode", layer.spec->mode == LayerMode::Additive ? "additive" : "override"},
                      {"weight", layer.weight}, {"seconds", layer.seconds}};
        if (layer.spec->adjustments) {
            json adjustments = json::object();
            for (size_t i = 0; i < AdjustmentCount; ++i) {
                const float delta = (*layer.spec->adjustments)[i];
                if (delta != 0.f) adjustments[AdjustmentChannels[i].id] = delta * layer.weight;
            }
            entry["adjustments"] = std::move(adjustments);
        }
        layers.push_back(std::move(entry));
    }
    json events = json::array();
    for (const Event& event : instance.take()) events.push_back(describe(event));
    return {{"state", instance.state()}, {"execution", instance.execution()}, {"sources", std::move(sources)},
            {"layers", std::move(layers)}, {"events", std::move(events)}};
}

json rehearse(const Catalog& catalog, const json& request) {
    const std::string id = request.at("id").get<std::string>();
    const auto found = catalog.controllers.find(id);
    if (found == catalog.controllers.end()) throw std::runtime_error("o controlador '" + id + "' não existe");
    Instance instance{found->second};
    json frames = json::array({frame(instance)});
    for (const json& item : request.at("script")) {
        if (!item.is_object() || item.size() != 1) throw std::runtime_error("cada passo do ensaio tem uma só ação");
        if (item.contains("step")) {
            instance.step(item.at("step").get<float>());
            frames.push_back(frame(instance));
        } else if (item.contains("save")) {
            json shot = frame(instance); // Retira antes: o que o quadro entrega não volta ao retomar.
            shot["saved"] = instance.save();
            frames.push_back(std::move(shot));
        } else if (item.contains("restore")) {
            instance = Instance::restore(found->second, item.at("restore"));
            frames.push_back(frame(instance));
        } else if (item.contains("request")) {
            const json& asked = item.at("request");
            const bool plain = asked.is_string();
            const std::string name = (plain ? asked : asked.at("state")).get<std::string>();
            const std::string curve = plain ? "smooth" : asked.value("curve", std::string{"smooth"});
            if (curve != "linear" && curve != "smooth") throw std::runtime_error("curva desconhecida: " + curve);
            if (!instance.request(name, plain ? 0.f : asked.value("duration", 0.f),
                                  curve == "linear" ? Curve::Linear : Curve::Smooth))
                throw std::runtime_error("estado recusado: " + name);
        } else if (item.contains("weight")) {
            for (const auto& [name, value] : item.at("weight").items())
                if (!instance.setWeight(name, value.is_null() ? std::nullopt : std::optional{value.get<float>()}))
                    throw std::runtime_error("peso recusado: " + name);
        } else if (item.contains("fire")) {
            const std::string name = item.at("fire").get<std::string>();
            if (!instance.fire(name)) throw std::runtime_error("gatilho recusado: " + name);
        } else {
            for (const auto& [name, value] : item.at("set").items()) {
                const float number = value.is_boolean() ? float(value.get<bool>()) : value.get<float>();
                if (!instance.set(name, number)) throw std::runtime_error("parâmetro recusado: " + name);
            }
        }
    }
    return frames;
}
} // namespace

int main() {
    try {
        json request = json::parse(std::cin);
        if (!request.contains("format")) request["format"] = 1;
        const Catalog catalog = load(request);
        if (request.contains("script")) std::cout << json{{"frames", rehearse(catalog, request)}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
