#pragma once

#include "notebook.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct SheetLine {
    enum class Kind : std::uint8_t { Section, Text, Item, Quiet } kind;
    std::string text;
};

// O que diz o inventário além dos itens. Uma ocorrência escreve o dela; sem ela, vale este.
struct BagSheet {
    enum class Row : std::uint8_t { Counted, Apart, Hidden }; // Apart: sem quantidade, não se retira nem se guarda.
    virtual ~BagSheet() = default;
    virtual std::string bagTitle() const { return "Inventário"; }
    virtual std::vector<SheetLine> bagLines() const { return {}; } // Depois da lista.
    virtual Row bagRow(std::string_view /*item*/, int held) const { return held > 0 ? Row::Counted : Row::Hidden; } // `held`: na mão e no depósito.
};

// O que dizem as folhas e os ganchos de conversa do domínio `caso`. Uma ocorrência escreve os dela; sem ela, valem os da partida.
struct TalkStart {
    std::string blocked;      // Vazio: pode abrir; senão, aviso mostrado e a conversa não abre.
    std::string opening;      // Vazio: abertura comum; senão, resposta inicial exibida sem falar o primeiro assunto.
    std::string openingTitle; // Título da resposta inicial para o aviso.
    std::string section;      // Categoria inicial preferida (vazio: a primeira).
};

struct Dossier {
    using Line = SheetLine;
    virtual ~Dossier() = default;
    virtual std::string reportTitle() const = 0;
    virtual std::vector<Line> reportLines() const = 0;
    virtual Notebook::Sources sources() = 0;
    virtual std::string controls() const = 0;
    virtual std::string stakes() const = 0; // O que a dificuldade escolhida muda; vazio: nada a dizer.
    virtual std::string tip() const = 0;    // Mais uma tecla do guia, no teclado; vazio: nenhuma.
    // Permite vetar um registro antes de sua criação.
    virtual bool allowsRecord(std::string_view /*kind*/, std::string_view /*id*/) const { return true; }
    virtual TalkStart talkOpened(std::string_view /*npcId*/) { return {}; }
    virtual bool topicAllowed(std::string_view /*npcId*/, const nlohmann::json& /*when*/) const { return true; }
    virtual bool talkSpoke(std::string_view /*npcId*/, std::string_view /*topicId*/, std::string_view /*title*/,
                           std::string_view /*text*/, std::string_view /*grants*/, float /*seconds*/) { return false; }
    virtual void talkSilence() {}
    virtual void talkClosed() {}
    virtual bool talkSpeaking(std::string_view /*npcId*/) const { return false; }
    virtual std::string_view talkSpeech() const { return {}; }
    virtual bool talkSpokeInterview(std::string_view /*npcId*/, std::string_view /*lineId*/, std::string_view /*title*/,
                                   std::string_view /*text*/, float /*seconds*/, std::uint64_t /*serial*/) { return false; }
    virtual void talkGranted(std::string_view /*grants*/) {}
};
} // namespace venn
