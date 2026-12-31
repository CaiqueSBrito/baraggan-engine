#include "intelligence.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_set>

namespace venn::intelligence {
namespace {
using Json = nlohmann::json;
[[noreturn]] void fail(const std::string& reason) { throw std::runtime_error("inteligencia.vig: " + reason); }
void row(const Json& value, size_t count) {
    if (!value.is_array() || value.size() != count) fail("linha inválida");
}
size_t index(const Json& value, size_t limit) {
    if (!value.is_number_integer()) fail("índice inválido");
    if (value.is_number_unsigned()) {
        const auto n = value.get<uint64_t>();
        if (n >= limit) fail("índice fora da tabela");
        return size_t(n);
    }
    const auto n = value.get<int64_t>();
    if (n < 0 || uint64_t(n) >= limit) fail("índice fora da tabela");
    return size_t(n);
}
size_t natural(const Json& value) {
    if (!value.is_number_integer()) fail("intervalo inválido");
    if (value.is_number_unsigned()) {
        const auto n = value.get<uint64_t>();
        if (n > std::numeric_limits<size_t>::max()) fail("intervalo inválido");
        return size_t(n);
    }
    const auto n = value.get<int64_t>();
    if (n < 0 || uint64_t(n) > std::numeric_limits<size_t>::max()) fail("intervalo inválido");
    return size_t(n);
}
int priority(const Json& value) {
    if (!value.is_number_integer()) fail("prioridade inválida");
    if (value.is_number_unsigned()) {
        const auto n = value.get<uint64_t>();
        if (n > 32767) fail("prioridade fora da faixa");
        return int(n);
    }
    const auto n = value.get<int64_t>();
    if (n < -32768 || n > 32767) fail("prioridade fora da faixa");
    return int(n);
}
double number(const Json& value, double low, double high) {
    if (!value.is_number()) fail("número inválido");
    double n = value.get<double>();
    if (!std::isfinite(n) || n < low || n > high) fail("número fora da faixa");
    return n;
}
bool whitespace(uint32_t c) {
    return (c >= 9 && c <= 13) || c == 32 || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}
void identifier(const std::string& text, bool compound) {
    if (text.empty()) fail("identificador vazio");
    size_t begin = 0;
    while (begin < text.size()) {
        const auto end = text.find('/', begin);
        const auto stop = end == std::string::npos ? text.size() : end;
        if ((!compound && end != std::string::npos) || stop == begin || text.substr(begin, stop - begin) == "." || text.substr(begin, stop - begin) == "..") fail("segmento de identificador inválido");
        uint32_t first = 0, last = 0;
        for (size_t i = begin; i < stop;) {
            unsigned char c = static_cast<unsigned char>(text[i++]);
            uint32_t cp = c;
            if (c >= 0x80) {
                int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
                cp = c & (extra == 3 ? 7 : extra == 2 ? 15 : 31);
                while (extra--) cp = (cp << 6) | (static_cast<unsigned char>(text[i++]) & 63);
            }
            if (!first) first = cp;
            last = cp;
            if (cp < 32 || cp == 127 || cp == '\\') fail("controle ou barra invertida em identificador");
        }
        if (whitespace(first) || whitespace(last)) fail("espaço nas pontas do identificador");
        if (end == std::string::npos) break;
        begin = end + 1;
        if (begin == text.size()) fail("segmento vazio");
    }
}
bool revisionId(std::string_view id) {
    return id.size() == 64 && std::ranges::all_of(id, [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

template<class Live>
auto aliases(const Json& values, bool compound, Live exists) {
    if (!values.is_object()) fail("mapa de migração de IDs inválido");
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(values.size());
    std::set<std::string_view> targets;
    for (const auto& [old, value] : values.items()) {
        identifier(old, compound);
        if (!value.is_string()) fail("destino de migração inválido");
        const auto& current = value.get_ref<const std::string&>();
        identifier(current, compound);
        if (exists(old) || !exists(current) || !targets.insert(current).second)
            fail("ID de migração anterior ativo, destino inexistente ou repetido: " + old);
        result.emplace_back(old, current);
    }
    return result;
}

std::string_view migrateId(std::span<const std::pair<std::string, std::string>> map, std::string_view id) {
    const auto it = std::ranges::lower_bound(map, id, std::less<>{},
        [](const auto& entry) { return std::string_view(entry.first); });
    return it != map.end() && it->first == id ? std::string_view(it->second) : id;
}

Slice slice(const Json& start, const Json& count, size_t length, size_t expected) {
    Slice result{natural(start), natural(count)};
    if (result.start != expected || result.start > length || result.count > length - result.start) fail("intervalo não contíguo ou fora da tabela");
    return result;
}
Action action(const std::string& s) {
    if (s == "npc.andar") return Action::Walk;
    if (s == "npc.falar") return Action::Speak;
    fail("ação desconhecida: " + s);
}
Condition condition(const std::string& s) {
    if (s == "npc.andando") return Condition::Walking;
    if (s == "pessoa.estado") return Condition::OwnState;
    if (s == "relogio.entre") return Condition::ClockBetween;
    fail("condição desconhecida: " + s);
}
Effect effect(const std::string& s) {
    if (s == "npc.expressao") return Effect::Mood;
    if (s == "animacao.parametro") return Effect::AnimationParameter;
    fail("efeito desconhecido: " + s);
}
bool mood(const std::string& s) {
#define VENN_MOOD(name, value) if (s == name) return true;
#include "../catalog/moods.inc"
#undef VENN_MOOD
    return false;
}
}

Package Package::load(const std::filesystem::path& path) {
    try {
        std::ifstream file(path, std::ios::binary);
        if (!file) fail("não foi possível abrir o pacote");
        std::vector<std::unordered_set<std::string>> keys;
        auto callback = [&keys](int, Json::parse_event_t event, Json& parsed) {
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            else if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get<std::string>()).second) fail("chave JSON duplicada");
            else if (event == Json::parse_event_t::object_end) keys.pop_back();
            return true;
        };
        const Json data = Json::parse(file, callback);
        if (file.bad()) fail("erro de leitura");
        if (!data.is_object() || !data.contains("formato") || !data.contains("ids") || !data.contains("perfis") || !data.contains("individuos")) fail("campos inválidos");
        const Json& version = data["formato"];
        if (!version.is_number_integer()) fail("versão inválida; recompile");
        if (version != 3 && version != 4 && version != 5) fail("versão " + version.dump() + "; recompile");
        if (data.size() != static_cast<std::size_t>(version.get<int>() + 1) ||
            (version >= 4 && !data.contains("memoria")) || (version == 5 && !data.contains("migracoes"))) fail("campos inválidos");
        const Json& ids = data["ids"]; const Json& rows = data["perfis"]; const Json& subjects = data["individuos"];
        if (!ids.is_array() || !rows.is_array() || !subjects.is_array()) fail("tabelas inválidas");
        std::unordered_set<std::string> allIds;
        for (const auto& id : ids) {
            if (!id.is_string()) fail("ID não é texto");
            const auto& s = id.get_ref<const std::string&>(); identifier(s, true);
            if (!allIds.insert(s).second) fail("ID global duplicado");
        }
        auto ident = [&](const Json& value) -> const std::string& { return ids[index(value, ids.size())].get_ref<const std::string&>(); };
        Package result;
        std::set<std::pair<std::string, std::string>> identities;
        for (const auto& record : rows) {
            row(record, 8);
            Profile p; p.id = ident(record[0]); identifier(p.id, false);
            if (!record[1].is_string()) fail("revisão inválida");
            p.revision = record[1].get<std::string>();
            if (p.revision.size() != 64 || !std::all_of(p.revision.begin(), p.revision.end(), [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); })) fail("revisão inválida");
            if (!identities.emplace(p.id, p.revision).second) fail("identidade de perfil duplicada");
            for (size_t i = 2; i < 8; ++i) if (!record[i].is_array()) fail("tabela de perfil inválida");
            std::unordered_set<std::string> names;
            for (const auto& t : record[2]) {
                row(t, 2); const auto& name = ident(t[0]); identifier(name, false);
                if (!names.insert(name).second) fail("traço duplicado");
                p.traits.push_back(number(t[1], -1, 1));
            }
            names.clear();
            for (const auto& o : record[3]) {
                row(o, 2); const auto& name = ident(o[0]); identifier(name, false);
                if (!names.insert(name).second) fail("objetivo duplicado");
                p.objectives.push_back(priority(o[1]));
            }
            for (const auto& c : record[5]) p.conditions.push_back(condition(ident(c)));
            for (const auto& e : record[6]) p.effects.push_back(effect(ident(e)));
            for (const auto& f : record[7]) {
                row(f, 3); size_t trait = index(f[0], p.traits.size()); double weight = number(f[1], -1, 1);
                size_t curve = index(f[2], 2); p.factors.push_back({trait, weight, curve ? Curve::Quadratic : Curve::Linear});
            }
            names.clear(); size_t cs = 0, es = 0, fs = 0;
            for (const auto& r : record[4]) {
                row(r, 11); Rule rule; rule.id = ident(r[0]); identifier(rule.id, false);
                if (!names.insert(rule.id).second) fail("regra duplicada");
                rule.action = action(ident(r[1])); rule.objective = index(r[2], p.objectives.size()); rule.priority = priority(r[3]);
                rule.conditions = slice(r[4], r[5], p.conditions.size(), cs); cs += rule.conditions.count;
                rule.effects = slice(r[6], r[7], p.effects.size(), es); es += rule.effects.count;
                rule.factors = slice(r[8], r[9], p.factors.size(), fs); fs += rule.factors.count;
                std::set<Condition> seenConditions; std::set<Effect> seenEffects; std::set<size_t> seenTraits;
                for (size_t i = rule.conditions.start; i < cs; ++i) if (!seenConditions.insert(p.conditions[i]).second) fail("condição duplicada");
                for (size_t i = rule.effects.start; i < es; ++i) if (!seenEffects.insert(p.effects[i]).second) fail("efeito duplicado");
                for (size_t i = rule.factors.start; i < fs; ++i) if (!seenTraits.insert(p.factors[i].trait).second) fail("fator duplicado");
                if (!r[10].is_null()) {
                    if (!r[10].is_array() || (r[10].size() != 3 && r[10].size() != 5)) fail("linha inválida");
                    Binding binding;
                    if (r[10].size() == 5 && !r[10][3].is_null()) {
                        row(r[10][3], 2);
                        if (!seenConditions.contains(Condition::ClockBetween)) fail("horário sem condição");
                        binding.hours = {int(index(r[10][3][0], 24 * 60)), int(index(r[10][3][1], 24 * 60))};
                    }
                    if (r[10].size() == 5 && !r[10][4].is_null()) {
                        if (rule.action != Action::Walk) fail("fala não admite permanência");
                        binding.stay = number(r[10][4], .25, 720);
                    }
                    if (r[10][0].is_array()) {
                        if (rule.action != Action::Walk) fail("fala não admite destino perceptivo");
                        row(r[10][0], 2);
                        index(r[10][0][0], 1);
                        binding.helpValidity = number(r[10][0][1], .25, 30);
                    } else {
                        binding.target = ident(r[10][0]);
                        identifier(binding.target, rule.action == Action::Walk);
                    }
                    if (rule.action == Action::Walk) binding.pace = float(number(r[10][1], .25, 3));
                    else if (!r[10][1].is_null()) fail("fala não admite ritmo");
                    if (r[10][2].is_null()) {
                        if (rule.effects.count != 0) fail("efeitos sem expressão");
                    } else {
                        binding.mood = ident(r[10][2]);
                        if (!mood(binding.mood) || rule.effects.count != 1 || p.effects[rule.effects.start] != Effect::Mood) fail("expressão ou efeito incompatível");
                    }
                    rule.binding = std::move(binding);
                }
                p.rules.push_back(std::move(rule));
            }
            if (cs != p.conditions.size() || es != p.effects.size() || fs != p.factors.size()) fail("tabela excedente");
            result.profiles_.push_back(std::move(p));
        }
        std::vector<bool> used(result.profiles_.size());
        for (const auto& s : subjects) {
            row(s, 4); Subject subject; subject.id = ident(s[0]); identifier(subject.id, true);
            if (!result.subjects_.empty() && result.subjects_.back().id >= subject.id) fail("indivíduos duplicados ou fora de ordem");
            subject.profile = index(s[1], result.profiles_.size()); used[subject.profile] = true;
            if (!s[2].is_array()) fail("fatos inválidos");
            std::unordered_set<std::string> facts;
            for (const auto& f : s[2]) {
                const auto& fact = ident(f); identifier(fact, false);
                if (!facts.insert(fact).second) fail("fato duplicado");
                subject.facts.push_back(fact);
            }
            if (!s[3].is_array()) fail("vozes inválidas");
            for (const auto& v : s[3]) {
                const auto& voice = ident(v); identifier(voice, true);
                if (voice == subject.id || (!subject.voices.empty() && subject.voices.back() >= voice))
                    fail("vozes inválidas, duplicadas ou fora de ordem");
                subject.voices.push_back(voice);
            }
            result.subjects_.push_back(std::move(subject));
        }
        if (std::find(used.begin(), used.end(), false) != used.end()) fail("perfil sem indivíduo");
        if (version >= 4) {
            const auto& memory = data["memoria"];
            if (!memory.is_array() || memory.empty()) fail("memória inválida");
            for (const auto& entry : memory) {
                row(entry, 5);
                MemoryFact fact;
                fact.id = ident(entry[0]); identifier(fact.id, false);
                fact.subject = ident(entry[1]); identifier(fact.subject, true);
                if (!result.memoryFacts_.empty() && result.memoryFacts_.back().id >= fact.id) fail("fatos de memória duplicados ou fora de ordem");
                fact.validity = number(entry[2], .25, 3600);
                fact.importance = number(entry[3], 0, 1);
                if (!entry[4].is_array()) fail("rotas de relato inválidas");
                for (const auto& route : entry[4]) {
                    row(route, 2);
                    std::pair<std::string, std::string> report{ident(route[0]), ident(route[1])};
                    if (report.first == report.second || !result.subject(report.first) || !result.subject(report.second) ||
                        (!fact.reports.empty() && fact.reports.back() >= report)) fail("rota de relato inválida");
                    fact.reports.push_back(std::move(report));
                }
                const bool witness = std::ranges::any_of(result.subjects_, [&](const Subject& subject) {
                    return std::ranges::find(subject.facts, fact.id) != subject.facts.end() &&
                           std::binary_search(subject.voices.begin(), subject.voices.end(), fact.subject);
                });
                if (!witness) fail("fato de memória sem testemunha");
                result.memoryFacts_.push_back(std::move(fact));
            }
        }
        if (version == 5) {
            const auto& migration = data["migracoes"];
            if (!migration.is_object() || migration.size() != 3 || !migration.contains("individuos") ||
                !migration.contains("fatos") || !migration.contains("perfis") || !migration.at("perfis").is_array())
                fail("mapa de migração inválido");
            result.memorySubjectAliases_ = aliases(migration.at("individuos"), true,
                [&](std::string_view id) { return result.subject(id); });
            result.memoryFactAliases_ = aliases(migration.at("fatos"), false,
                [&](std::string_view id) { return result.memoryFact(id); });
            for (const auto& entry : migration.at("perfis")) {
                row(entry, 5);
                const auto& owner = entry[0].get_ref<const std::string&>();
                const auto& old = entry[1].get_ref<const std::string&>();
                const auto& before = entry[2].get_ref<const std::string&>();
                const auto& current = entry[3].get_ref<const std::string&>();
                const auto& after = entry[4].get_ref<const std::string&>();
                identifier(owner, true); identifier(old, false); identifier(current, false);
                const auto* profile = result.profile(owner);
                if (!revisionId(before) || !revisionId(after) || !profile || current != profile->id ||
                    after != profile->revision || (old == current && before == after)) fail("migração de perfil incompatível: " + owner);
                std::array key{owner, old, before};
                if (!result.memoryProfileMigrations_.empty() && result.memoryProfileMigrations_.back() >= key)
                    fail("migrações de perfil duplicadas ou fora de ordem");
                result.memoryProfileMigrations_.push_back(std::move(key));
            }
            if (result.memorySubjectAliases_.empty() && result.memoryFactAliases_.empty() && result.memoryProfileMigrations_.empty())
                fail("mapa de migração vazio");
        }
        return result;
    } catch (const Json::exception& e) { fail(std::string("JSON inválido: ") + e.what()); }
}
const Subject* Package::subject(std::string_view id) const {
    auto it = std::lower_bound(subjects_.begin(), subjects_.end(), id, [](const Subject& s, std::string_view key) { return s.id < key; });
    return it != subjects_.end() && it->id == id ? &*it : nullptr;
}
const Profile* Package::profile(std::string_view id) const {
    const Subject* s = subject(id); return s ? &profiles_[s->profile] : nullptr;
}
std::span<const Profile> Package::profiles() const { return profiles_; }
const MemoryFact* Package::memoryFact(std::string_view id) const {
    auto it = std::lower_bound(memoryFacts_.begin(), memoryFacts_.end(), id, [](const MemoryFact& fact, std::string_view key) { return fact.id < key; });
    return it != memoryFacts_.end() && it->id == id ? &*it : nullptr;
}
std::span<const MemoryFact> Package::memoryFacts() const { return memoryFacts_; }
std::string_view Package::memorySubjectId(std::string_view id) const { return migrateId(memorySubjectAliases_, id); }
std::string_view Package::memoryFactId(std::string_view id) const { return migrateId(memoryFactAliases_, id); }
bool Package::memoryProfileMigration(std::string_view owner, std::string_view profile, std::string_view revision) const {
    return std::ranges::binary_search(memoryProfileMigrations_, std::array{owner, profile, revision}, std::less<>{},
        [](const auto& key) { return std::array<std::string_view, 3>{key[0], key[1], key[2]}; });
}

} // namespace venn::intelligence
