#pragma once

#include "view.hpp"
#include "../world/weather.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace venn {

inline constexpr std::size_t skyBytes = 11184848, radianceBytes = 11184812;

struct ClimateCatalog {
    struct Entry {
        std::string id;
        std::filesystem::path payload;
        float yaw, horizon, gainSky, gainHdr;
        glm::vec3 diffuse;
    };

    std::vector<Entry> entries;
    std::filesystem::path source;

    static std::optional<ClimateCatalog> open(const std::filesystem::path& base) {
        namespace fs = std::filesystem;
        fs::path path = base / "clima" / "panoramas.json";
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (ec && ec != std::errc::no_such_file_or_directory)
            throw std::runtime_error(path.string() + ": " + ec.message());
        if (status.type() == fs::file_type::not_found) {
            const char* manifest = std::getenv("BARAGGAN_CLIMATE_MANIFEST");
            if (!manifest || !*manifest) return std::nullopt;
            path = manifest;
        }
        try {
            ClimateCatalog catalog;
            catalog.source = fs::absolute(path).lexically_normal();
            std::ifstream input(catalog.source);
            if (!input) throw std::runtime_error("não foi possível abrir o índice");
            const auto data = nlohmann::json::parse(input);
            if (!data.is_object() || !data.contains("formato") || !data["formato"].is_number_integer() || data["formato"] != 1)
                throw std::runtime_error("formato inválido");
            const auto& panoramas = data.at("panoramas");
            if (!panoramas.is_object() || panoramas.empty() || panoramas.size() > 128)
                throw std::runtime_error("panoramas inválidos");
            auto number = [](const nlohmann::json& value) -> float {
                if (!value.is_number()) throw std::runtime_error("valor numérico inválido");
                const double n = value.get<double>();
                if (!std::isfinite(n) || std::abs(n) > std::numeric_limits<float>::max())
                    throw std::runtime_error("valor numérico não finito ou fora do intervalo");
                return static_cast<float>(n);
            };
            for (auto it = panoramas.begin(); it != panoramas.end(); ++it) {
                if (it.key().empty() || !it.value().is_object())
                    throw std::runtime_error("panorama inválido");
                const auto& item = it.value();
                const auto name = item.at("arquivo").get<std::string>();
                if (name.size() != 68 || name.substr(64) != ".pan" ||
                    !std::all_of(name.begin(), name.begin() + 64, [](char c) {
                        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                    })) throw std::runtime_error("nome de panorama inválido: " + name);
                const auto payload = catalog.source.parent_path() / name;
                if (!fs::is_regular_file(fs::symlink_status(payload)) || fs::file_size(payload) != skyBytes + radianceBytes)
                    throw std::runtime_error("panorama ausente ou tamanho inválido: " + payload.string());
                const float yaw = number(item.at("yaw"));
                const float horizon = number(item.at("horizonte"));
                const float gainSky = number(item.at("ganhoCeu"));
                const float gainHdr = number(item.at("ganho"));
                const auto& diffuse = item.at("difusa");
                if (horizon < -90.f || horizon >= 90.f || gainSky <= 0.f || gainHdr <= 0.f ||
                    !diffuse.is_array() || diffuse.size() != 3)
                    throw std::runtime_error("calibração de panorama inválida: " + it.key());
                glm::vec3 rgb{number(diffuse[0]), number(diffuse[1]), number(diffuse[2])};
                if (rgb.x < 0.f || rgb.y < 0.f || rgb.z < 0.f)
                    throw std::runtime_error("difusa negativa: " + it.key());
                constexpr float radiansPerDegree = 0.01745329251994329577f;
                catalog.entries.push_back({it.key(), payload, std::remainder(yaw, 360.f) / 360.f,
                                           horizon * radiansPerDegree, gainSky, gainHdr, rgb});
            }
            const auto& selection = data.at("selecao");
            if (!selection.is_array() || selection.empty() || selection.size() > 256)
                throw std::runtime_error("seleção inválida");
            for (const auto& item : selection) {
                if (!item.is_object()) throw std::runtime_error("regra inválida");
                Rule rule;
                for (auto it = item.begin(); it != item.end(); ++it) {
                    const auto& key = it.key();
                    if (key == "periodos") {
                        if (!it->is_array() || it->empty()) throw std::runtime_error("períodos inválidos");
                        rule.periods = 0;
                        for (const auto& period : *it) {
                            const auto name = period.get<std::string>();
                            if (name == "madrugada") rule.periods |= 1u << 0;
                            else if (name == "amanhecer") rule.periods |= 1u << 1;
                            else if (name == "manha") rule.periods |= 1u << 2;
                            else if (name == "tarde") rule.periods |= 1u << 3;
                            else if (name == "entardecer") rule.periods |= 1u << 4;
                            else if (name == "noite") rule.periods |= 1u << 5;
                            else throw std::runtime_error("período desconhecido: " + name);
                        }
                    } else if (key == "para") {
                        const auto id = it->get<std::string>();
                        const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                                        [&](const Entry& entry) { return entry.id == id; });
                        if (found == catalog.entries.end()) throw std::runtime_error("destino desconhecido: " + id);
                        rule.target = static_cast<int>(found - catalog.entries.begin());
                    } else if (key == "temperaturaMax") {
                        rule.temperatureMax = number(*it);
                    } else if (key == "nuvensMin" || key == "chuvaMin" || key == "eletricaMin" || key == "luaMin") {
                        const float value = number(*it);
                        if (value < 0.f || value > 1.f) throw std::runtime_error("fração inválida: " + key);
                        if (key == "nuvensMin") rule.cloudMin = value;
                        else if (key == "chuvaMin") rule.rainMin = value;
                        else if (key == "eletricaMin") rule.electricalMin = value;
                        else rule.moonMin = value;
                    } else throw std::runtime_error("chave de seleção desconhecida: " + key);
                }
                if (rule.target < 0) throw std::runtime_error("regra sem destino");
                catalog.rules_.push_back(rule);
            }
            return catalog;
        } catch (const std::exception& error) {
            throw std::runtime_error(path.string() + ": " + error.what());
        }
    }

    int choose(const View& view) const noexcept {
        WeatherPeriod period;
        float cloud, electrical, moon, temperature;
        if (view.climate) {
            period = view.climate->period;
            cloud = view.climate->cloud;
            electrical = view.climate->electrical;
            moon = view.climate->moonLight;
            temperature = view.climate->temperature;
        } else {
            period = view.daylight.z >= view.daylight.x && view.daylight.z >= view.daylight.y
                ? WeatherPeriod::Night : view.daylight.y >= view.daylight.x
                ? WeatherPeriod::Dusk : WeatherPeriod::Morning;
            cloud = view.rain;
            electrical = moon = 0.f;
            temperature = 18.f;
        }
        const unsigned index = static_cast<unsigned>(period);
        if (index >= 6) return -1;
        for (const auto& rule : rules_) {
            if ((rule.periods & (1u << index)) && cloud >= rule.cloudMin && view.rain >= rule.rainMin &&
                electrical >= rule.electricalMin && moon >= rule.moonMin && temperature <= rule.temperatureMax)
                return rule.target;
        }
        return -1;
    }

private:
    struct Rule {
        unsigned periods = 0x3fu;
        float cloudMin = -std::numeric_limits<float>::infinity();
        float rainMin = -std::numeric_limits<float>::infinity();
        float electricalMin = -std::numeric_limits<float>::infinity();
        float moonMin = -std::numeric_limits<float>::infinity();
        float temperatureMax = std::numeric_limits<float>::infinity();
        int target = -1;
    };
    std::vector<Rule> rules_;
};

} // namespace venn
