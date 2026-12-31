#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

// Leitura do JSON do serviço, frases e campos comuns às partes de IntelligencePanel.
namespace venn::mind {
using Json = nlohmann::json;

const Json& member(const Json& object, const char* key);
const std::string& text(const Json& value);
inline const std::string& text(const Json& object, const char* key) { return text(member(object,key)); }
inline Json subject(const std::string& id) { return id.empty() ? Json(nullptr) : Json(id); }
inline bool includes(const Json& list, const Json& item) {
    return list.is_array() && std::ranges::find(list,item) != list.end();
}
void toggle(Json& list, const Json& item);
inline bool startsWith(const Json& path, const Json& head) {
    return !head.empty() && path.size() >= head.size() && std::equal(head.begin(),head.end(),path.begin());
}

// Partes de uma regra que o cadeado e a geração tratam em separado.
inline constexpr std::pair<const char*,const char*> ruleParts[] = {
    {"execucao","o que faz"},{"fatores","pesos dos traços"},{"acao","ação"},{"objetivo","objetivo"},
    {"prioridade","prioridade"},{"condicoes","quando vale"},{"efeitos","efeitos"}};
inline bool aimless(const Json& rule) { return member(member(rule,"execucao"),"alvo").is_null(); } // Sem destino nem fala.

// Nomes na tela para os IDs do serviço; vazio se o ID é desconhecido.
const char* capabilityName(std::string_view id);
const char* actionName(std::string_view op);
const char* recognized(std::string_view code); // Frase de um código que dispensa a causa; vazia nos outros.
const char* recovery(std::string_view code, std::string_view op = {});
std::string sentence(std::string_view cause, std::string_view fix);
std::string shortId(std::string_view id);    // "A/room/casal/asset/bed" vira "casal/bed".
std::string counted(size_t count, const char* one, const char* many);
const char* jobState(std::string_view state);
bool trialOperation(std::string_view op);
std::string amount(double value);            // Número com vírgula, sem zeros à direita.
std::string decimal(double value, int places);
std::string dollars(const Json& microUsd);
bool clockTime(std::string_view typed, std::string& result); // Aceita H:MM e devolve HH:MM.
std::string trimmed(std::string_view value);
bool matches(std::string_view value, std::string_view query); // Busca sem diferenciar maiúsculas ASCII.

// Peças de interface.
void wrap(const std::string& line);
void soft(const std::string& line);
void warn(const std::string& line);
void cell(const std::string& value, float width, const std::string& hint = {}); // Uma linha; o resto fica na dica.
void field(const char* label);               // O próximo item fica à direita do rótulo.
bool decimalField(const char* id, double& value, double low, double high, int places, float width); // Aceita vírgula ou ponto.
bool button(const char* title, bool available = true, bool main = false);
bool tick(const std::string& label, bool on, const std::string& hint = {}); // Verdadeiro quando muda.
bool tick(const std::string& label, Json& list, const Json& item, const std::string& hint = {});
bool option(const std::string& label, const std::string& id, bool selected);
bool searchField(std::string& query);
bool advanced(const char* id);
void valueTree(const char* label, const Json& value);
void namedValue(const Json& object, const char* key, const char* label);
} // namespace venn::mind
