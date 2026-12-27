#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct Problem {
    enum class Level { Notice, Error } level = Level::Notice;
    std::string target;   // ID da entidade, caminho do nó ou campo; vazio se não houver aonde ir.
    std::string text;     // O que está errado.
    std::string fix;      // Como resolver; vazio quando o texto já é a instrução.
    std::string section;  // Seção do inspetor do alvo em que se resolve; vazia se for a primeira.
    bool refusal = false; // Operação recusada que não mudou nada: o autor pode dispensar o aviso.
};

// Avisos que continuam valendo até a origem deles ser conferida de novo.
class Problems {
public:
    struct Entry : Problem { std::string source; };
    // Substitui tudo que `source` havia informado. Lista vazia resolve os avisos dela.
    void report(std::string_view source, std::vector<Problem> found) {
        std::erase_if(entries,[&](const Entry& e) { return e.source == source; });
        for (auto& p : found) entries.push_back({std::move(p),std::string(source)});
    }
    // Resolve as origens que começam por `prefix`.
    void resolve(std::string_view prefix) {
        std::erase_if(entries,[&](const Entry& e) { return e.source.starts_with(prefix); });
    }
    void dismiss(std::size_t index) { entries.erase(entries.begin()+std::ptrdiff_t(index)); }
    const std::vector<Entry>& all() const { return entries; }
    bool about(std::string_view target) const {
        return std::ranges::any_of(entries,[&](const Entry& e) { return e.target == target; });
    }

private:
    std::vector<Entry> entries;
};

// Trabalho em segundo plano: luz indireta, preparo de ocorrência, importação.
struct Task {
    enum class State { Running, Done, Failed } state = State::Running;
    std::string id, title, detail;
};

class Tasks {
public:
    void update(Task task) {
        const auto at = std::ranges::find(entries,task.id,&Task::id);
        if (at == entries.end()) entries.push_back(std::move(task));
        else *at = std::move(task);
    }
    bool running(std::string_view id) const {
        return std::ranges::any_of(entries,[&](const Task& t) { return t.id == id && t.state == Task::State::Running; });
    }
    bool working() const {
        return std::ranges::any_of(entries,[](const Task& t) { return t.state == Task::State::Running; });
    }
    const std::vector<Task>& all() const { return entries; }

private:
    std::vector<Task> entries;
};
} // namespace venn
