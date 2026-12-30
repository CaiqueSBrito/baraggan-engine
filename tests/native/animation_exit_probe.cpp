// Saídas e histórico do editor com a cena e um controlador de animação alterados, sem janela nem GPU: os diálogos e os
// atalhos são os do editor e a sessão de autoria é um servidor falso, que fala o protocolo de Editor::request e
// registra a ordem dos pedidos. Compilada e ligada aos objetos do jogo por test_animation_exit.py.
#include <bits/stdc++.h>
#include <SDL3/SDL.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

// Só as classes da engine: os cabeçalhos de fora já entraram acima.
#define private public
#include "../../src/editor/editor.hpp"
#include "../../src/render/view.hpp"
#include "../../src/ui/editor_ui.hpp"
#undef private

namespace {
using namespace venn;
using Json = nlohmann::json;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr const char *leaving = "Sair do editor?", *switchingPlace = "Alterações não salvas";
const std::string apply = "animation/controller-apply", scene = "apply";
using Names = std::vector<std::string>;

// A sessão de autoria: guarda a cena e o controlador, e recusa o que o roteiro mandar.
class Server {
public:
    struct Request { std::string name; Json body; };

    Server() {
        int ends[2];
        if (::socketpair(AF_UNIX,SOCK_STREAM,0,ends)) throw std::runtime_error("socketpair falhou");
        own = ends[0];
        window = ipc::Socket(ends[1]);
        window.nonblocking(); // Como main.cpp a entrega ao editor.
        thread = std::jthread([this] { serve(); });
    }
    // O editor já fechou a ponta dele, e a leitura do laço terminou.
    ~Server() {
        window.reset();
        thread.join();
        ::close(own);
    }

    ipc::Socket window;

    // Pedidos desde a última chamada, sem as consultas periódicas da lista de ocorrências.
    std::vector<Request> take() {
        const std::scoped_lock guard(lock);
        return std::exchange(log,{});
    }
    void refuse(const std::string& name) { const std::scoped_lock guard(lock); refused = name; }
    void accept() { refuse({}); }
    void revise(std::string next) { const std::scoped_lock guard(lock); revision = std::move(next); }
    void define(Json next) { const std::scoped_lock guard(lock); controller = std::move(next); }
    Json storedController() { const std::scoped_lock guard(lock); return controller; }
    Json storedScene() { const std::scoped_lock guard(lock); return studio; }

private:
    int own = -1;
    std::mutex lock;
    std::vector<Request> log;
    std::string refused, revision = "r1", input;
    Json studio{{"graphs",Json::object()},{"bindings",Json::object()},{"rules",Json::object()},
                {"instances",Json::object()},{"npcs",Json::object()}};
    Json controller{{"name","Sentar"},{"entry","parado"},{"parameters",Json::object()},
                    {"states",{{"parado",{{"type","auto"},{"name","Parado"}}}}},{"transitions",Json::array()}};
    std::jthread thread; // Por último: usa os demais.

    static void put(std::string& out, uint32_t value) { out.append(reinterpret_cast<const char*>(&value),sizeof(value)); }
    static void put(std::string& out, const std::string& text) {
        put(out,static_cast<uint32_t>(text.size()));
        out += text;
    }
    bool line(std::string& out) {
        for (;;) {
            if (const auto end = input.find('\n'); end != input.npos) {
                out = input.substr(0,end);
                input.erase(0,end+1);
                return true;
            }
            char bytes[4096];
            const auto count = ::recv(own,bytes,sizeof(bytes),0);
            if (count <= 0) return false;
            input.append(bytes,static_cast<size_t>(count));
        }
    }
    void send(std::string_view bytes) {
        while (!bytes.empty()) {
            const auto count = ::send(own,bytes.data(),bytes.size(),MSG_NOSIGNAL);
            if (count <= 0) throw std::runtime_error("o editor fechou o canal no meio da resposta");
            bytes.remove_prefix(static_cast<size_t>(count));
        }
    }

    // O que Editor::resources lê: um bairro inteiro sem peças, cômodos nem luzes, e um pacote de modelos vazio.
    static void resources(std::string& out, const Json& shown) {
        const Json none = Json::array(), empty = Json::object();
        put(out,Json{{"pending",false},{"sheet",nullptr},{"layers",none},{"clips",none},{"rooms",none},
                     {"district",{{"world",false}}},{"source","prova.json"},{"origin",{0,0,0}},{"entities",empty},
                     {"studio",shown},{"movements",empty},{"removed",none},{"lamps",none},{"root","casa"},{"playable",false},
                     {"sound",{{"layers",none},{"bodies",none},{"floors",none},{"panes",none}}}}.dump());
        put(out,0u);
    }
    void snapshot(std::string& out) const {
        for (const uint32_t value : {1u,0u,0u,1u}) put(out,value); // Bairro inteiro, sem histórico gravado, com uma casa.
        put(out,std::string("casa"));
        resources(out,studio);
    }
    Json animation(const Json& job) const {
        const auto& op = job.at("op").get_ref<const std::string&>();
        const Json users{{"controllers",Json::array()},{"models",Json::array({"modelo"})},{"instances",Json::array()}};
        if (op == "controller-list")
            return {{"ok",true},{"revision",revision},{"can_undo",true},{"bindings",Json::object()},
                    {"controllers",Json::array({Json{{"id","sentar"},{"name",controller.at("name")},{"used_by",users}}})}};
        if (op == "controller-show" || op == "controller-apply")
            return {{"ok",true},{"id","sentar"},{"definition",controller},{"revision",revision},{"used_by",users},{"can_undo",true}};
        return {{"ok",true},{"clips",Json::array()},{"profiles",Json::array()},{"can_undo",true}}; // A biblioteca.
    }

    std::string answer(const std::string& command, const std::string& name, const Json& body) {
        std::string out;
        const auto refusal = [&](const std::string& status, const std::string& fix) {
            put(out,status);
            put(out,fix);
            return out;
        };
        if (name == refused) return refusal("recusado pelo roteiro.","Corrija e tente de novo.");
        if (name == apply) {
            if (body.at("revision") != revision) return refusal("a biblioteca mudou desde a última leitura.","Reabra o controlador.");
            controller = body.at("definition");
            revision += '+';
        }
        put(out,std::string());
        if (command == "animation") put(out,animation(body).dump());
        else if (command == "occurrence")
            put(out,Json{{"items",Json::array()},{"places",Json::array()},{"errors",Json::array()},{"jobs",Json::object()},
                         {"saved",nullptr}}.dump());
        else if (command == "apply") {
            studio = body.at("studio");
            snapshot(out);
        } else if (command == "restore") resources(out,body.at("studio"));
        else if (command != "stay") throw std::runtime_error("pedido fora do roteiro: "+name);
        return out;
    }

    void serve() try {
        std::string out;
        {
            const std::scoped_lock guard(lock);
            snapshot(out);
        }
        send(out);
        for (std::string head; line(head);) {
            std::istringstream words(head);
            std::string command, last;
            uint32_t house;
            int count;
            if (!(words >> command >> house >> count)) throw std::runtime_error("cabeçalho inválido: "+head);
            while (count-- > 0) if (!line(last)) return;
            const Json body = last.empty() ? Json{} : Json::parse(last);
            const std::string name = body.contains("op") ? command+'/'+body.at("op").get<std::string>() : command;
            {
                const std::scoped_lock guard(lock);
                if (command != "occurrence") log.push_back({name,body});
                out = answer(command,name,body);
            }
            send(out);
        }
    } catch (const std::exception& failure) {
        std::cerr << "sessão falsa: " << failure.what() << '\n';
        ::shutdown(own,SHUT_RDWR); // Solta o editor, que espera a resposta.
    }
};

struct Context {
    Context() {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1280,720};
        unsigned char* pixels;
        int width, height;
        io.Fonts->GetTexDataAsAlpha8(&pixels,&width,&height);
        io.Fonts->SetTexID(1);
        ImFont* font = io.Fonts->Fonts[0];
        ui::type = {font,font,font,font,{font,font,font}};
    }
    ~Context() { ImGui::DestroyContext(); }
};

// O editor no bairro inteiro, com o controlador `sentar` lido do projeto.
struct Desk {
    Context context;
    Server server;
    Room room;
    Studio studio;
    View view{};
    std::unique_ptr<Editor> editor;
    AnimationGraph* graph{};

    Desk() {
        view.forward = {0,0,-1};
        editor = std::make_unique<Editor>(std::move(server.window));
        editor->mesh.room = &room;
        editor->mesh.studio = &studio;
        editor->types = Json::object();
        editor->ready = Json::object();
        editor->snapshot(true);
        graph = &editor->animationGraph;
        editor->animating = true;
        editor->workspace.space = Space::Blueprint;
        graph->open("sentar");
        check(editor->syncAnimationGraph() && !graph->draft.is_null(),"o controlador não foi lido");
        frames(3);
        check(!editor->unsaved(),"o lugar abriu com alterações");
        server.take();
    }

    // Um passo na cena e um no controlador, cada um no próprio histórico.
    void dirty() {
        editor->draft["npcs"]["casa/npc/ana"] = {{"name","Ana"}};
        check(editor->recordStudio() && editor->dirty(),"a cena não ficou alterada");
        rename("Sentar devagar");
        check(graph->dirty(),"o controlador não ficou alterado");
    }
    void rename(const char* name) {
        graph->draft["name"] = name;
        graph->touch();
        graph->commit();
    }

    // A parte de Editor::draw que decide saídas e atalhos; o resto pede a imagem da cena.
    void frames(int count) {
        while (count--) {
            ImGui::NewFrame();
            editor->shortcuts(view);
            editor->switching(view);
            editor->dialogs();
            ImGui::Render();
        }
    }
    std::string dialog() const {
        const auto& open = ImGui::GetCurrentContext()->OpenPopupStack;
        return open.empty() || !open.back().Window ? std::string{} : open.back().Window->Name;
    }
    void press(const char* window, const char* button) {
        check(dialog() == window,std::string("esperava o diálogo ")+window+" e há "+(dialog().empty() ? "nenhum" : dialog()));
        ImGui::ActivateItemByID(ImHashStr(button,0,ImHashStr(window)));
        frames(6);
    }
    void chord(ImGuiKey key) {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl,true);
        frames(1);
        io.AddKeyEvent(key,true);
        frames(1);
        io.AddKeyEvent(key,false);
        io.AddKeyEvent(ImGuiMod_Ctrl,false);
        frames(2);
    }
    std::vector<Server::Request> expect(const Names& names, const std::string& when) {
        auto asked = server.take();
        std::string text;
        for (const auto& request : asked) text += ' '+request.name;
        check(std::ranges::equal(asked,names,{},&Server::Request::name),when+": pedidos inesperados:"+(text.empty() ? " nenhum" : text));
        return asked;
    }
};

// As duas saídas usam a mesma pergunta; mudam o título, o botão e como se sabe que o editor saiu.
struct Exit {
    const char *title, *save;
    bool projects;
    void ask(Desk& desk) const {
        if (projects) desk.editor->visit({{"op","projects"}});
        else desk.editor->closing = true;
        desk.frames(3);
        check(desk.dialog() == title,std::string("a pergunta não abriu: ")+title);
        desk.expect({},"só perguntar");
    }
    bool left(const Desk& desk) const { return desk.editor->quit && desk.editor->reopenProjects == projects; }
    void stayed(const Desk& desk, const std::string& when) const {
        check(!desk.editor->quit && !desk.editor->reopenProjects,when+": saiu do editor");
    }
};
constexpr Exit outs[] = {{leaving,"Salvar e sair",false},{switchingPlace,"Salvar",true}};

void cancelled(const Exit& out) {
    Desk desk;
    desk.dirty();
    const Json draft = desk.graph->draft, studio = desk.editor->draft;
    out.ask(desk);
    desk.press(out.title,"Cancelar");
    desk.expect({},"cancelar");
    out.stayed(desk,"cancelar");
    check(desk.dialog().empty() && desk.editor->destination.is_null() && !desk.editor->closing,"cancelar deixou a saída em curso");
    check(desk.graph->dirty() && desk.graph->draft == draft && desk.editor->dirty() && desk.editor->draft == studio,
          "cancelar mexeu nos rascunhos");
}

void discarded(const Exit& out) {
    Desk desk;
    const Json controller = desk.server.storedController(), studio = desk.server.storedScene();
    desk.dirty();
    out.ask(desk);
    desk.press(out.title,"Descartar");
    desk.expect({},"descartar");
    check(out.left(desk),"descartar não saiu");
    check(desk.server.storedController() == controller && desk.server.storedScene() == studio,"descartar gravou");
}

void saved(const Exit& out) {
    Desk desk;
    desk.dirty();
    const Json draft = desk.graph->draft, studio = desk.editor->draft;
    out.ask(desk);
    desk.press(out.title,out.save);
    desk.expect({apply,scene},"salvar");
    check(out.left(desk),"salvar não saiu");
    check(!desk.editor->unsaved(),"saiu com algo por salvar");
    check(desk.server.storedController() == draft && desk.server.storedScene() == studio,"salvar gravou outro conteúdo");
}

void controllerRefused(const Exit& out) {
    Desk desk;
    desk.dirty();
    const Json draft = desk.graph->draft, studio = desk.editor->draft, before = desk.server.storedScene();
    desk.server.refuse(apply);
    out.ask(desk);
    desk.press(out.title,out.save);
    desk.expect({apply},"controlador recusado");
    out.stayed(desk,"controlador recusado");
    check(desk.dialog() == out.title,"a pergunta fechou com a recusa");
    check(desk.editor->leaveNote.contains("nada mais foi salvo") && desk.editor->leaveNote.contains("recusado pelo roteiro"),
          "a pergunta não traz o motivo: "+desk.editor->leaveNote);
    check(desk.graph->dirty() && desk.graph->draft == draft && desk.graph->refusal().contains("recusado pelo roteiro"),
          "o rascunho ou o motivo da recusa se perdeu");
    check(desk.editor->dirty() && desk.editor->draft == studio && desk.server.storedScene() == before,"a cena foi gravada");
    desk.press(out.title,"Cancelar");
    desk.expect({},"cancelar depois da recusa");
    out.stayed(desk,"cancelar depois da recusa");
    check(desk.graph->draft == draft,"cancelar perdeu o rascunho recusado");
}

void sceneRefused(const Exit& out) {
    Desk desk;
    desk.dirty();
    desk.server.refuse(scene);
    out.ask(desk);
    desk.press(out.title,out.save);
    desk.expect({apply,scene},"cena recusada");
    out.stayed(desk,"cena recusada");
    check(desk.dialog() == out.title && desk.editor->leaveNote.contains("Ainda falta salvar"),"a pergunta não diz o que falta");
    check(!desk.graph->dirty() && desk.editor->dirty(),"o que falta não é só a cena");
    check(std::ranges::any_of(desk.editor->problems.all(),[](const auto& entry) {
        return entry.source == "cena/salvar" && entry.text.contains("recusado pelo roteiro");
    }),"o motivo não está em Problemas");
    // Resolvido o motivo, a mesma pergunta salva só o que faltava.
    desk.server.accept();
    desk.press(out.title,out.save);
    desk.expect({scene},"salvar o que faltava");
    check(out.left(desk),"não saiu depois de salvar o que faltava");
}

const Names reading{"animation/list","animation/controller-list","animation/controller-show"};

Names with(Names names, std::initializer_list<std::string> more) {
    names.insert(names.end(),more);
    return names;
}

// Um clipe alterado na Biblioteca muda a revisão do catálogo com o quadro de animação fora da tela.
void changeLibrary(Desk& desk) {
    desk.editor->workspace.space = Space::Scene;
    desk.server.revise("r2");
    check(desk.editor->request("animation",desk.editor->house,{{"op","set"}}),"a Biblioteca foi recusada");
    desk.server.take();
}

void revised(const Exit& out) {
    Desk desk;
    desk.dirty();
    const Json draft = desk.graph->draft;
    changeLibrary(desk);
    out.ask(desk);
    desk.press(out.title,out.save);
    const auto asked = desk.expect(with(reading,{apply,scene}),"revisão nova");
    check(asked[3].body.at("revision") == "r2" && asked[3].body.at("definition") == draft,"aplicou com a revisão velha ou outro rascunho");
    check(out.left(desk),"não saiu com a revisão relida");
}

void conflicting(const Exit& out) {
    Desk desk;
    desk.dirty();
    const Json draft = desk.graph->draft;
    auto other = desk.server.storedController();
    other["name"] = "De outra janela";
    desk.server.define(other);
    changeLibrary(desk);
    out.ask(desk);
    desk.press(out.title,out.save);
    desk.expect(with(reading,{apply}),"conflito");
    out.stayed(desk,"conflito");
    check(desk.server.storedController() == other,"a versão da outra janela foi sobrescrita");
    check(desk.graph->draft == draft && desk.graph->dirty() && desk.editor->dirty(),"o conflito perdeu um rascunho");
}

void unread(const Exit& out) {
    Desk desk;
    desk.dirty();
    changeLibrary(desk);
    desk.server.refuse("animation/controller-list");
    out.ask(desk);
    desk.press(out.title,out.save);
    desk.expect({"animation/list","animation/controller-list"},"leitura recusada");
    out.stayed(desk,"leitura recusada");
    check(desk.editor->leaveNote.contains("recusado pelo roteiro") && desk.graph->dirty() && desk.editor->dirty(),
          "a leitura recusada não aparece ou perdeu um rascunho");
}

// Ctrl+Z e Ctrl+Y agem só no histórico do que está à vista.
void histories() {
    Desk desk;
    auto &editor = *desk.editor;
    auto &graph = *desk.graph;
    const Json oldScene = editor.draft, oldGraph = graph.draft;
    desk.dirty();
    const Json newScene = editor.draft, newGraph = graph.draft;
    const auto sceneKept = [&](const std::string& when) {
        check(editor.draft == newScene && editor.edits.size() == 1 && editor.cursor == 1,when+" mexeu na cena");
        desk.expect({},when);
    };
    check(editor.canUndo() && !editor.canRedo(),"modo Animação: histórico inicial errado");
    desk.chord(ImGuiKey_Z);
    check(graph.draft == oldGraph && !graph.dirty(),"Ctrl+Z não desfez no controlador");
    sceneKept("Ctrl+Z na Animação");
    check(!editor.canUndo() && editor.canRedo(),"o histórico da cena apareceu na Animação");
    desk.chord(ImGuiKey_Z);
    sceneKept("Ctrl+Z sem passos na Animação");
    desk.chord(ImGuiKey_Y);
    check(graph.draft == newGraph && graph.dirty() && !editor.canRedo(),"Ctrl+Y não refez no controlador");
    sceneKept("Ctrl+Y na Animação");

    // Na Cena e no modo Gameplay do Blueprint vale o da cena, e o rascunho do controlador fica.
    const auto graphKept = [&](const std::string& when) {
        check(graph.draft == newGraph && graph.dirty() && graph.undos.size() == 1 && graph.redos.empty(),when+" mexeu no controlador");
    };
    for (const auto& [space,animating,name] : {std::tuple{Space::Scene,true,"Cena"},{Space::Blueprint,false,"Gameplay"}}) {
        editor.workspace.space = space;
        editor.animating = animating;
        const std::string place = std::string(" em ")+name;
        check(editor.canUndo() && !editor.canRedo(),"histórico da cena errado"+place);
        desk.chord(ImGuiKey_Z);
        check(editor.draft == oldScene && !editor.dirty() && editor.cursor == 0,"Ctrl+Z não desfez a cena"+place);
        desk.expect({"restore"},"Ctrl+Z"+place);
        graphKept("Ctrl+Z"+place);
        check(!editor.canUndo() && editor.canRedo(),"o histórico do controlador apareceu"+place);
        desk.chord(ImGuiKey_Y);
        check(editor.draft == newScene && editor.dirty() && editor.cursor == 1,"Ctrl+Y não refez a cena"+place);
        desk.expect({"restore"},"Ctrl+Y"+place);
        graphKept("Ctrl+Y"+place);
    }
    // De volta à Animação, os passos dela continuam lá.
    editor.workspace.space = Space::Blueprint;
    editor.animating = true;
    desk.chord(ImGuiKey_Z);
    check(graph.draft == oldGraph,"a volta à Animação perdeu os passos");
    sceneKept("Ctrl+Z na volta à Animação");
}
} // namespace

int main() {
    int failures = 0;
    const auto run = [&](const std::string& name, auto&& body) {
        try {
            body();
            std::cout << "ok: " << name << '\n';
        } catch (const std::exception& failure) {
            ++failures;
            std::cerr << "FALHOU: " << name << ": " << failure.what() << '\n';
        }
    };
    constexpr std::pair<const char*,void(*)(const Exit&)> cases[] = {
        {"cancelar",cancelled},{"descartar",discarded},{"salvar",saved},{"controlador recusado",controllerRefused},
        {"cena recusada",sceneRefused},{"revisão relida",revised},{"conflito",conflicting},{"leitura recusada",unread}};
    for (const auto& out : outs)
        for (const auto& [name,body] : cases)
            run(std::string(out.projects ? "Projetos: " : "Sair: ")+name,[&] { body(out); });
    run("histórico por modo",histories);
    return failures != 0;
}
