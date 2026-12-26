#pragma once

#include <glm/glm.hpp>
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
        Archive nested{child(name)};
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
                Archive nested{data[index++]};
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

inline bool worldPoint(glm::vec3 point) {
    return glm::all(glm::lessThanEqual(glm::abs(point), glm::vec3(10000.f)));
}

bool unit(auto value) { return std::abs(glm::dot(value, value) - 1.f) <= .02f; }
} // namespace snapshot

// O jogador na casa, os blueprints, os domínios da cena (em `mundo`) e a câmera no arquivo. Carregar lê para cópias,
// confere tudo e só então `adopt`.
struct Snapshot {
    static void save(nlohmann::json& document, const Exploration& player, const View& view);
    // Cópia de `now` com o que o arquivo guarda e a máquina no começo da partida.
    static Exploration player(nlohmann::json& document, const Exploration& now);
    // Põe em `restored` o estado dos blueprints e confere o dos domínios. std::invalid_argument, com a causa, se um deles
    // não serve para esta casa.
    static void world(const nlohmann::json& document, Exploration& restored);
    // Preserva de `now` as opções de depuração e o overlay emprestado pelo loop.
    static View view(nlohmann::json& document, const View& now);
    static void check(const Exploration& now, Exploration& restored, const View& camera);
    static void adopt(const nlohmann::json& document, Exploration& player, Exploration& restored, View& view, const View& camera);

private:
    template<class Archive, class Player>
    static void fields(Archive&, Player&);
};
} // namespace venn
