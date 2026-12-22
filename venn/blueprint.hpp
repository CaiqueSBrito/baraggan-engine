#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
// Tipos de valor e de pino do catálogo; `variavel` assume o tipo da variável escolhida no nó.
enum class PinType : std::uint8_t { Exec, Number, Bool, Text, Variable, Light, Asset };

enum class LightAction : std::uint8_t { Off, On, Toggle };

// Ações do jogo chamadas pela máquina; o chamador decide como aplicar luz e ligação.
struct Host {
    virtual void light(std::uint32_t light, LightAction action) = 0;
    virtual void connect(std::uint32_t target) = 0;
    virtual ~Host() = default;
};

// Máquina de blueprints no formato 2: uma instância por vínculo, estado salvo por objeto.
class Machine {
public:
    static constexpr std::uint32_t kMaxSteps = 4096;
    static constexpr std::uint32_t kNoInstance = ~std::uint32_t{0};

    Machine();
    Machine(const nlohmann::json& data, std::span<const std::string> lights);
    ~Machine();
    Machine(Machine&&) noexcept;
    Machine& operator=(Machine&&) noexcept;
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    bool empty() const;
    std::size_t size() const;
    std::uint32_t find(std::string_view object) const;
    std::string_view object(std::uint32_t instance) const;
    bool playable(std::uint32_t instance) const;
    bool playable(std::string_view object) const;
    std::uint32_t controlled() const;

    // Avança um quadro (tempo do jogo) e devolve o primeiro erro; a instância que falhou para.
    std::optional<std::string> advance(double gameSeconds, Host& host);
    std::optional<std::string> trigger(std::uint32_t instance, Host& host);
    std::optional<std::string> trigger(std::string_view object, Host& host);

    void save(nlohmann::json& out) const;
    void restore(const nlohmann::json& in);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace venn
