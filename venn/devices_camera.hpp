#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace venn {
class Renderer;
struct GameState;
struct View;

// Vigilância eletrônica opcional: prévia de instalação, monitor ao vivo das
// câmeras instaladas, arquivo de quadros reais renderizados offscreen, linha do
// tempo/comparação e exportação de quadros ao Álbum legado.
class CameraSurveillance {
public:
    // `album`: a tecla M abre o monitor, e ele manda quadros ao Álbum. Sem isso, quem abre e fecha é o jogo.
    explicit CameraSurveillance(bool album);
    // Mesma pose usada pela prévia e pela instalação física (Exploration::sweep).
    struct Placement { glm::vec3 position{}, forward{}; };

    struct Frame {
        std::uint64_t id{};      // Identidade estável do quadro.
        double elapsed{};        // Tempo de jogo da ocorrência, em segundos.
        double clockSeconds{};   // Relógio absoluto da ocorrência, em segundos.
        int subject = -1;        // Resident enquadrado, ou -1.
        std::string name;        // Quem está no quadro, fora do elenco de uma ocorrência.
        bool suspicious() const; // Criatura reconhecida no enquadramento.
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> pixels; // RGBA8 (mesma ordem para SDL/ImGui).
        bool valid() const;
    };

    struct Record {
        std::uint64_t serial{};  // ID estável da câmera (não é índice do vetor).
        bool active{};           // Ainda instalada na ocorrência.
        Placement placement;
        std::vector<Frame> frames;
    };

    // Pedido de arquivamento de um quadro; o Case converte em Sample legado.
    struct Export {
        glm::vec3 origin{}, target{};
        float elapsed{};
        int actor = -1;
    };

    // Captura do modo foto (1024x576 RGBA8) com legenda do relógio HH:MM.
    struct PhotoCapture {
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> rgba;
        std::string caption;
    };

    CameraSurveillance();
    ~CameraSurveillance();
    CameraSurveillance(CameraSurveillance&&) noexcept;
    CameraSurveillance& operator=(CameraSurveillance&&) noexcept;
    CameraSurveillance(const CameraSurveillance&) = delete;
    CameraSurveillance& operator=(const CameraSurveillance&) = delete;

    // Reconcilia as câmeras instaladas preservando ID/gravações por pose.
    void reconcile(const std::vector<Placement>& installed);
    // Prévia antes de fixar; active=false limpa a captura pendente.
    void setPreview(bool active, const Placement& placement);

    // Captura offscreen (chamado antes da interface, uma vez por tick). Grava os
    // feeds ativos até ~2 Hz; record=false pausa só a gravação (ex.: caderno).
    void capture(Renderer& renderer, View& view, const GameState& state,
                 double clockSeconds, bool record);

    // O mesmo sem ocorrência: `who` diz quem esta câmera enquadra agora, ou vazio.
    using Framed = std::function<std::string(const Placement&)>;
    void capture(Renderer& renderer, View& view, double elapsed, double clockSeconds, bool record, const Framed& who);

    // Modo foto (C): FOV vertical próprio, captura sob demanda e sons pendentes.
    bool photoMode() const;
    void togglePhoto();
    void cancelPhoto();
    void photoWheel(float steps);
    void requestPhoto();
    void applyPhotoView(Renderer& renderer, View& view) const;
    std::optional<PhotoCapture> takePhoto();
    std::string takeSound();

    // Desenha a janela de prévia e, se aberta, o monitor (ImGui já iniciado).
    void draw();
    // Teclado do monitor; devolve true quando consumiu a tecla.
    bool key(int scancode);
    bool monitorOpen() const;
    void openMonitor();
    void closeMonitor();
    // Exportação solicitada pela UI/tecla; o Case chama takeExport() após draw().
    bool takeExport(Export& out);
    void exportResult(bool ok);

    // Persistência opcional em JSON (chave "cameras" do save da ocorrência).
    // save() pode descartar os quadros mais antigos para caber no orçamento.
    nlohmann::json save() const;
    // Valida integralmente em estado temporário; em erro lança sem alterar *this.
    void load(const nlohmann::json& data);
    // Adota um estado já carregado/validado por move (commit do Case).
    void adopt(CameraSurveillance&& staged);

    std::size_t cameraCount() const;
    std::size_t frameCount(std::uint64_t serial) const;
    bool empty() const;

private:
    // Preenche quem está no quadro e para onde ele olha.
    using Subject = std::function<void(const Placement&, Frame&, glm::vec3& target)>;
    void shoot(Renderer& renderer, View& view, double elapsed, double clockSeconds, bool record, const Subject& subject);
    struct State;
    std::unique_ptr<State> state;
};

} // namespace venn
