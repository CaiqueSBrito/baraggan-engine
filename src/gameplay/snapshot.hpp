#pragma once

#include <glm/glm.hpp>
#include "../world/origin_frame.hpp"
#include "../world/height_grid.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace venn {
class Exploration;
struct View;

// O arquivo de uma partida: leitura e gravação do JSON e os campos que toda partida tem, com ou sem ocorrência.
namespace snapshot {
using Json = nlohmann::json;

void expect(bool condition); // Falso: std::runtime_error, o arquivo não tem a forma de uma partida salva.
// Troca o arquivo inteiro, ou devolve falso e deixa o antigo como estava.
bool replaceFile(const std::filesystem::path& path, const std::string& data);
bool writeDocument(const std::filesystem::path& path, const Json& document);
Json readDocument(std::ifstream& file); // Aberto no fim (std::ios::ate).

// Um esquema para escrever e ler: nenhum campo de sessão depende do layout binário de um tipo.
template<bool Reading>
struct Archive {
    static constexpr bool reading = Reading;
    Json& data;
    OriginFrame origin{};

    Json& child(const char* name) {
        if constexpr (Reading) {
            expect(data.is_object());
            return data.at(name);
        } else return data[name];
    }

    template<class Value>
    static void value(Json& node, Value& result) {
        using T = std::remove_const_t<Value>;
        if constexpr (std::is_enum_v<T>) {
            using Storage = std::underlying_type_t<T>;
            auto raw = static_cast<Storage>(result);
            value(node, raw);
            if constexpr (Reading) result = static_cast<T>(raw);
        } else if constexpr (std::is_same_v<T, std::string>) {
            if constexpr (Reading) {
                const auto& text = node.get_ref<const std::string&>();
                expect(text.size() <= 1024 && text.find('\0') == std::string::npos);
                result = text;
            } else node = result;
        } else if constexpr (std::is_same_v<T, bool>) {
            if constexpr (Reading) result = node.get<bool>();
            else node = result;
        } else if constexpr (std::is_integral_v<T>) {
            if constexpr (Reading) {
                expect(node.is_number_integer());
                if (node.is_number_unsigned()) {
                    const auto raw = node.get<std::uint64_t>();
                    expect(std::in_range<T>(raw));
                    result = static_cast<T>(raw);
                } else {
                    const auto raw = node.get<std::int64_t>();
                    expect(std::in_range<T>(raw));
                    result = static_cast<T>(raw);
                }
            } else node = result;
        } else if constexpr (std::is_floating_point_v<T>) {
            if constexpr (Reading) {
                expect(node.is_number());
                const double raw = node.get<double>();
                expect(std::isfinite(raw) && std::abs(raw) <= std::numeric_limits<T>::max());
                result = static_cast<T>(raw);
            } else {
                expect(std::isfinite(result));
                node = result;
            }
        } else {
            constexpr auto n = T::length();
            if constexpr (Reading) expect(node.is_array() && node.size() == std::size_t(n));
            else node = Json::array();
            for (glm::length_t i = 0; i < n; ++i) value(node[std::size_t(i)], result[i]);
        }
    }

    void field(const char* name, auto& result) { value(child(name), result); }
    void field(const char* name, auto& result, auto codec) {
        Archive nested{child(name), origin};
        codec(nested, result);
    }
    void member(const char* name, auto& object, auto fieldPtr, auto... codec) {
        field(name, object.*fieldPtr, codec...);
    }
    void optionalMember(const char* name, auto& object, auto fieldPtr, auto... codec) {
        if constexpr (Reading) {
            expect(data.is_object());
            if (!data.contains(name)) return;
        }
        member(name, object, fieldPtr, codec...);
    }

    void sequence(auto& values, std::size_t limit, auto... codec) {
        if constexpr (Reading) {
            expect(data.is_array() && data.size() <= limit);
            if constexpr (requires { values.resize(data.size()); }) values.resize(data.size());
            else expect(data.size() == values.size());
        } else {
            expect(values.size() <= limit);
            data = Json::array();
        }
        std::size_t index = 0;
        for (auto& item : values) {
            if constexpr (sizeof...(codec) == 0) value(data[index++], item);
            else {
                Archive nested{data[index++], origin};
                (codec(nested, item), ...);
            }
        }
    }
};

// O mesmo esquema, para passar os campos lidos de um objeto a outro.
template<class T>
struct Commit {
    T& source;
    void member(const char*, T& destination, auto field, auto...) const noexcept {
        destination.*field = std::move(source.*field);
    }
    void optionalMember(const char* name, T& destination, auto field, auto... codec) const noexcept {
        member(name, destination, field, codec...);
    }
};

auto arrayOf(std::size_t limit, auto... codec) {
    return [=](auto& ar, auto& values) { ar.sequence(values, limit, codec...); };
}

bool between(auto value, auto low, auto high) { return value >= low && value <= high; }

// O arquivo contém pontos globais, não deslocamentos. Subtraia a base antes de estreitar.
inline constexpr auto point = [](auto& ar, auto& local) {
    if constexpr (std::remove_cvref_t<decltype(ar)>::reading) {
        glm::dvec3 global{};
        ar.value(ar.data, global);
        local = ar.origin.toLocal(GlobalPoint{global}).value;
    } else {
        auto global = ar.origin.toGlobal(LocalPoint{local}).value;
        ar.value(ar.data, global);
    }
};
inline constexpr auto pointXZ = [](auto& ar, auto& local) {
    if constexpr (std::remove_cvref_t<decltype(ar)>::reading) {
        glm::dvec2 global{};
        ar.value(ar.data, global);
        local = ar.origin.toLocal(GlobalXZ{global}).value;
    } else {
        auto global = ar.origin.toGlobal(LocalXZ{local}).value;
        ar.value(ar.data, global);
    }
};

inline bool boundedVelocity(glm::vec3 velocity) {
    return glm::all(glm::lessThanEqual(glm::abs(velocity), glm::vec3(10000.f)));
}

// Os mapas planos antigos não descrevem o perímetro. A grade amplia o domínio horizontal
// sem autorizar valores arbitrários e sem precisar carregar uma página para validar.
inline bool worldPoint(glm::dvec3 at, const HeightGrid* grid = nullptr) {
    if (!(std::abs(at.y) <= 10000.0)) return false;
    if (std::abs(at.x) <= 10000.0 && std::abs(at.z) <= 10000.0) return true;
    return grid && std::isfinite(at.x) && std::isfinite(at.z) &&
           detail::cellCoord(at.x, grid->origin.x, grid->spacing, grid->nx) &&
           detail::cellCoord(at.z, grid->origin.y, grid->spacing, grid->nz);
}
inline Json writePoint(const OriginFrame& origin, glm::vec3 local) {
    const auto p = origin.toGlobal(LocalPoint{local}).value;
    return {p.x,p.y,p.z};
}
// Recebe uma tripla já conferida por savedPoint na validação do domínio.
inline glm::vec3 readPoint(const OriginFrame& origin, const Json& value) {
    return origin.toLocal(GlobalPoint{{value[0].get<double>(),value[1].get<double>(),value[2].get<double>()}}).value;
}
inline bool savedPoint(const Json& value, const HeightGrid* grid) {
    return value.is_array() && value.size() == 3 && value[0].is_number() && value[1].is_number() && value[2].is_number() &&
           worldPoint({value[0].get<double>(), value[1].get<double>(), value[2].get<double>()}, grid);
}

bool unit(auto value) { return std::abs(glm::dot(value, value) - 1.f) <= .02f; }
} // namespace snapshot

// O jogador na casa, os blueprints, os domínios da cena (em `mundo`) e a câmera no arquivo. Carregar lê para cópias,
// confere tudo e só então `adopt`.
struct RestorePose {
    GlobalXZ feet;
    GlobalPoint eye;
};

struct Snapshot {
    static void save(nlohmann::json& document, const Exploration& player, const View& view);
    // Cópia de `now` com o que o arquivo guarda e a máquina no começo da partida.
    static Exploration player(nlohmann::json& document, const Exploration& now, const OriginFrame& origin);
    // Põe em `restored` o estado dos blueprints e confere o dos domínios. std::invalid_argument, com a causa, se um deles
    // não serve para esta casa.
    static void world(const nlohmann::json& document, Exploration& restored, const OriginFrame& origin);
    // Preserva de `now` as opções de depuração e o overlay emprestado pelo loop.
    static View view(nlohmann::json& document, const View& now, RestorePose* pose);
    static void place(Exploration& player, View& view, RestorePose pose);
    static void check(const Exploration& now, Exploration& restored, const View& camera);
    static void adopt(const nlohmann::json& document, Exploration& player, Exploration& restored, View& view, const View& camera);

private:
    template<class Archive, class Player>
    static void fields(Archive&, Player&);
};
} // namespace venn
