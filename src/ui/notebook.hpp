#pragma once

#include <SDL3/SDL_scancode.h>
#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace venn {
class Audio;
class Renderer;

// Foto RGBA8 para o álbum e a capa. Lados de 1 a 2048 px; pixels = largura * altura * 4.
struct Photo {
    std::string caption;
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> pixels;

    bool empty() const { return width == 0 || height == 0; }
};

// Caderno de papel. Abrir ou consultar o caderno não pausa o relógio; só o menu de sistema pausa.
// Não conhece atores, falas nem nomes de casos: recebe textos e dados prontos da Case.
class Notebook {
public:
    // Categorias de registro. Cada uma tem a sua aba.
    enum class Kind : std::uint8_t { Evidence, Testimony, Sample };

    // Linha da planta já projetada, em unidades da planta (x à direita, y para baixo).
    struct PlanLine {
        glm::vec2 a{}, b{};
        bool detail = false; // Detalhe fino quando verdadeiro; parede ou contorno grosso quando falso.
    };
    struct PlanFloor {
        std::string title;
        float scale = 1.f; // Pixels por unidade da planta.
        std::vector<PlanLine> lines;
    };
    struct TapeInfo {
        std::string title;
        double duration = 0.0; // Segundos.
    };

    // Dados que a Case preenche a cada quadro. O caderno só lê estes campos.
    struct Sources {
        std::string contract;   // Etiqueta grande acima do título da ocorrência.
        std::string title;      // Título da ocorrência.
        std::string heading;    // Cabeçalho das abas de registro, ex.: "ID   /   TÍTULO".
        std::string brief;      // Resumo da ocorrência.
        std::string clock;      // Relógio do rodapé, já formatado.
        std::vector<PlanFloor> floors;
        Photo cover;            // Vazia quando a ocorrência não tem capa.
        std::vector<TapeInfo> tapes; // Fitas arquivadas pelo gravador.
        int playingTape = -1;   // Índice em tapes; -1 quando nada toca.
        double tapeTime = 0.0;  // Posição da reprodução, em segundos.
        // Toca a fita pelo índice. Índice negativo para o transporte.
        std::function<void(int)> playTape;
    };

    void reset();   // Nova ocorrência: fecha o caderno e apaga o conteúdo.
    void open();
    void close();
    void toggle();
    bool visible() const { return visible_; }
    // Campo de texto ativo. A Case não deve tratar as teclas como comandos enquanto for verdadeiro.
    bool editing() const { return editing_; }

    // Devolve true quando o caderno consumiu a tecla. N alterna; Esc fecha; setas e 1-8 trocam de aba.
    bool key(SDL_Scancode scancode);
    void draw(const Sources& sources, Renderer& renderer, Audio& audio);

    // Registra uma descoberta. No modo de registro manual ela fica pendente até ser arquivada.
    void record(Kind kind, const std::string& text);
    bool recorded(Kind kind, const std::string& text) const;
    void note(const std::string& text);
    // Adiciona ao álbum e prepara a mensagem "Fotografia no álbum".
    void addPhoto(Photo photo);
    size_t photoCount() const { return photos_.size(); }
    std::optional<std::string> takeNotice();

    // Preenche o objeto recebido. As fotos vão para directory/caderno-foto-N.png.
    void save(nlohmann::json& json, const std::string& directory) const;
    // Dados ausentes ficam vazios; fotos cujo PNG falta são ignoradas.
    void load(const nlohmann::json& json, const std::string& directory);

private:
    struct Context;
    struct Card {
        glm::vec2 at{}; // Posição na folha do quadro, sem a escala de exibição.
        std::string text;
    };
    // Marca do jogador na planta, em unidades da planta relativas ao centro do andar.
    struct Pin {
        glm::vec2 at{};
        std::string text;
        int floor = 0;
    };
    struct Discovery {
        Kind kind = Kind::Evidence;
        std::string text;
    };

    static constexpr int noKey = -2;    // Textura de álbum sem foto.
    static constexpr int coverKey = -1; // Textura com a capa.

    void clearContent();
    void setTab(int tab);
    void syncCards();
    void archive(std::size_t index);
    void setExpertMode(const Context& context, bool expert);
    std::vector<std::string>& journal(Kind kind);
    const std::vector<std::string>& journal(Kind kind) const;
    std::uint64_t showPhoto(const Context& context, const Photo& photo, int key);
    void mountPhoto(const Context& context, const Photo& photo, int key);

    bool newNote(const Context& context, float y, float width, const char* action);
    void caseNotes(const Context& context);
    void entries(const Context& context, Kind kind);
    void reviewDiscoveries(const Context& context, Kind kind, bool fresh);
    void album(const Context& context);
    void board(const Context& context);
    void map(const Context& context);
    void recordings(const Context& context);

    std::string hypothesis_, draft_, annotation_;
    std::vector<std::string> evidence_, testimonies_, samples_, notes_;
    std::vector<Discovery> discoveries_;
    std::vector<Card> cards_;
    std::vector<glm::ivec2> links_; // Pares de índices em cards_, sempre com x < y.
    std::vector<Pin> pins_;
    std::vector<Photo> photos_;
    std::optional<std::string> notice_;

    bool visible_{}, editing_{}, reviewing_{}, expertMode_{}, turned_{}, boardScroll_{};
    int tab_{}, entry_{}, album_{}, selectedCard_ = -1, movingCard_ = -1;
    glm::vec2 dragOffset_{};
    std::uint64_t shownTexture_{};
    int shownKey_ = noKey;
};
} // namespace venn
