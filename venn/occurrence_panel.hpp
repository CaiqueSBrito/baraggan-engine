#pragma once

#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <functional>
#include <string>
#include <vector>

namespace venn {
struct Overlay;

// Autoria das ocorrências da casa aberta. O rascunho fica aqui até ser salvo; o manifesto é
// validado e gravado pelo editor em Python.
class OccurrencePanel {
public:
    using Json = nlohmann::json;
    struct Camera {
        glm::vec3 &eye, &forward;
        std::function<glm::vec3()> stand; // Olhos de quem está em pé sob a câmera.
        std::function<glm::vec3()> aim;   // Superfície no centro da vista.
    };

    void receive(const Json& reply);
    void expire() { stale = true; } // A cena mudou: consultar de novo antes de mostrar.
    void reset(); // Descarta o rascunho.
    bool dirty() const { return !draft.is_null() && draft != saved; }
    Json save() const;
    // Operação pedida pelo autor ou consulta pendente; nula na maior parte dos quadros.
    Json draw(Camera camera, bool sceneDirty);
    void viewport(const Overlay& overlay, glm::vec3& eye);
    bool cancelInteraction();
    bool interacting() const { return dragging; }
    bool canUndo() const { return !dragging && cursor > 0; }
    bool canRedo() const { return !dragging && cursor+1 < steps.size(); }
    void history(bool redo);

private:
    struct Marker {
        std::string path; // Ponteiro JSON da posição no rascunho.
        std::string name;
        glm::vec3 position;
        float reach;
    };
    Json listing, jobs;
    Json draft, saved, token; // saved e token nulos numa ocorrência ainda não gravada.
    std::vector<Json> steps;
    size_t cursor = 0;
    std::string selected;
    bool stale = true, dragging = false, reveal = false;
    glm::vec3 start{}, anchor{};
    double nextCheck = 0;

    void open(const Json& manifest, const Json& disk, const Json& revision);
    void record();
    void drop(); // Esquece a seleção que o rascunho não tem mais.
    const Json* entry() const;
    std::vector<Marker> markers() const;
    glm::vec3 position(const std::string& path) const;
    void place(const std::string& path, glm::vec3 point);
    void point(const std::string& path, Camera& camera);
    bool mark(const std::string& path, const char* label);
    void contract();
    void opening(Camera& camera);
    void deposit(Camera& camera);
    void breaker(Camera& camera);
    void watch(Camera& camera);
    void traces(Camera& camera);
};
} // namespace venn
