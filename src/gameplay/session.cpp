#include "session.hpp"
#include "exploration.hpp"
#include "../actors/fallen.hpp"
#include "../app/packages.hpp"
#include "snapshot.hpp"
#include "../render/view.hpp"

#include <format>

namespace venn {
namespace {
using namespace snapshot;
bool supported(const Json& document) {
    const auto& format = document.at("versao");
    return format.is_number_integer() && (format == 1 || format == sessionVersion);
}

std::string refused(const std::string& cause) {
    return "Sessão salva recusada: " + cause + ". A partida atual foi mantida.";
}
} // namespace

std::filesystem::path sessionPath(const std::filesystem::path& package, bool published) {
    const auto dir = dataDir();
    if (dir.empty()) return {};
    if (published) return dir / publishedSession;
    std::uint32_t hash = 2166136261u; // FNV-1a: o mesmo nome em toda execução.
    for (const unsigned char c : package.string()) hash = (hash ^ c) * 16777619u;
    return dir / std::format("livre-{:08x}.json", hash);
}

std::string saveSession(const std::filesystem::path& path, const SessionScene& scene) {
    try {
        expect(!path.empty());
        Json document{{"versao", sessionVersion}, {"jogador", scene.player.who().id}};
        Snapshot::save(document, scene.player, scene.view);
        if (scene.car) document["veiculo"] = scene.car->save();
        if (scene.fallen && !scene.fallen->empty()) document["quedas"] = scene.fallen->save(scene.view.origin);
        expect(writeDocument(path, document));
        return {};
    } catch (const std::exception&) {
        return "Não foi possível salvar. O salvamento anterior não foi substituído.";
    }
}

bool payReceipt(const std::filesystem::path& path, std::string_view id, std::string_view receipt, double value) {
    try {
        std::error_code error;
        if (path.empty() || !std::filesystem::exists(path, error)) return true;
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        expect(bool(file));
        auto document = readDocument(file);
        file.close();  // O Windows não troca um arquivo aberto.
        if (!supported(document)) return false;
        const auto saved = Json::json_pointer("/mundo/caso/partida");
        if (!document.contains(saved) || document[saved] != id) return true;
        document["mundo"]["caso"]["recibos"][std::string(receipt)] = value;
        return writeDocument(path, document);
    } catch (const std::exception&) {
        return false;
    }
}

std::string applySession(nlohmann::json& document, const SessionScene& scene, RestorePose* pose) {
    try {
        if (!supported(document)) return refused("a versão do arquivo não serve para esta versão do jogo");
        const auto& who = document.at("jogador").get_ref<const std::string&>();
        if (const auto& playing = scene.player.who().id; who != playing)
            return refused("ela é do personagem \"" + who + "\", e esta partida é de \"" + playing + "\"");
        const View camera = Snapshot::view(document, scene.view, pose);
        Exploration restored = Snapshot::player(document, scene.player, camera.origin);
        Snapshot::world(document, restored, camera.origin);
        Snapshot::check(scene.player, restored, camera);
        const auto falls = document.find("quedas");
        const bool fell = scene.fallen && falls != document.end();
        if (fell) scene.fallen->check(*falls, scene.player.house(), camera);
        const auto car = document.find("veiculo");
        const bool kept = scene.car && car != document.end();
        if (kept) scene.car->check(*car);
        Snapshot::adopt(document, scene.player, restored, scene.view, camera);
        if (kept) scene.car->load(*car);
        else if (scene.car) scene.car->migrateSeat();
        if (fell) scene.fallen->load(*falls, scene.player.house(), scene.view);
        else if (scene.fallen) scene.fallen->clear();
        return {};
    } catch (const std::invalid_argument& cause) {
        return refused(cause.what());
    } catch (const std::exception&) {
        return refused("o arquivo está incompleto ou foi alterado");
    }
}

std::string loadSession(const std::filesystem::path& path, const SessionScene& scene, RestorePose* pose) {
    std::error_code error;
    const auto status = std::filesystem::status(path, error);
    if (status.type() == std::filesystem::file_type::not_found) return "Ainda não existe uma sessão salva.";
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!std::filesystem::is_regular_file(status) || !file) return "Não foi possível abrir a sessão salva.";
    try {
        auto document = readDocument(file);
        return applySession(document, scene, pose);
    } catch (const std::exception&) {
        return refused("o arquivo está incompleto ou foi alterado");
    }
}
} // namespace venn
