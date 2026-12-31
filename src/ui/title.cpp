#include "title.hpp"
#include "../app/packages.hpp"
#include "../audio/audio.hpp"
#include "../render/renderer.hpp"
#include "../gameplay/session.hpp"
#include "../platform/gamepad.hpp"
#include "theme.hpp"
#include "game_art.hpp"
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <system_error>

namespace venn {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::uintmax_t maxGameFileSize = 4 * 1024 * 1024;
constexpr std::uintmax_t maxCreditsFileSize = 2 * 1024 * 1024;
constexpr int maxJsonDepth = 16;

constexpr std::array<int, 6> fpsPresets{0, 60, 90, 120, 144, 200};
constexpr std::array<int, 3> subtitleScales{100, 125, 150};

struct VehicleAxisOption {
    std::string_view id;
    const char* label;
    VehiclePedal VehicleAxes::*pedal;
    std::span<const std::string_view> keys() const {
        return pedal ? std::span<const std::string_view>(vehiclePedalKeys) : std::span<const std::string_view>(vehicleSteerKeys);
    }
    std::span<const char* const> names() const {
        static constexpr const char* pedalNames[]{"Padrão", "Gatilho esquerdo", "Gatilho direito", "Analógico esq. ↑", "Analógico esq. ↓"};
        static constexpr const char* steerNames[]{"Analógico esquerdo", "Analógico direito"};
        return pedal ? std::span<const char* const>(pedalNames) : std::span<const char* const>(steerNames);
    }
    int value(const VehicleAxes& axes) const { return pedal ? int(axes.*pedal) : int(axes.steer); }
    void assign(VehicleAxes& axes, int index) const {
        if (pedal) axes.*pedal = VehiclePedal(index);
        else axes.steer = VehicleSteer(index);
    }
};
constexpr VehicleAxisOption vehicleAxisOptions[]{
    {"controls.vehicle_steer", "Volante", nullptr},
    {"controls.vehicle_throttle", "Acelerador", &VehicleAxes::throttle},
    {"controls.vehicle_brake", "Freio / ré", &VehicleAxes::brake},
};
const VehicleAxisOption* vehicleAxis(std::string_view id) {
    const auto entry = std::ranges::find(vehicleAxisOptions,id,&VehicleAxisOption::id);
    return entry == std::end(vehicleAxisOptions) ? nullptr : entry;
}

constexpr ImVec4 toneInk{.91f, .88f, .79f, 1.f};
constexpr ImVec4 toneMuted{.73f, .74f, .68f, 1.f};
constexpr ImVec4 toneAmber{.95f, .74f, .47f, 1.f};
constexpr ImVec4 toneDim{.55f, .57f, .55f, .80f};
constexpr ImU32 colorAmberBar = IM_COL32(242, 189, 120, 255);
constexpr ImU32 colorFocusBg = IM_COL32(102, 69, 48, 125);
constexpr ImU32 colorHoverBg = IM_COL32(69, 92, 97, 85);

[[noreturn]] void fail(std::string_view field, std::string_view cause, std::string_view fix) {
    throw std::runtime_error("Campo '" + std::string(field) + "': " + std::string(cause) +
                             ". Correção: " + std::string(fix));
}

void rejectUnknownKeys(const Json& obj, const std::vector<std::string_view>& allowed, std::string_view prefix) {
    for (const auto& [key, val] : obj.items()) {
        (void)val;
        if (!std::ranges::contains(allowed, std::string_view(key))) {
            const std::string field = prefix.empty() ? key : std::string(prefix) + "." + key;
            std::string list;
            for (std::size_t i = 0; i < allowed.size(); ++i) {
                if (i > 0) list += ", ";
                list += allowed[i];
            }
            fail(field, "chave desconhecida", "remova a chave ou use apenas: " + list + ".");
        }
    }
}

std::string requireText(const Json& obj, const char* key, std::string_view field) {
    const auto it = obj.find(key);
    if (it == obj.end()) fail(field, "campo obrigatório ausente", "informe um texto não vazio.");
    if (!it->is_string()) fail(field, "tipo inválido (esperado texto)", "informe uma string.");
    std::string text = it->get<std::string>();
    if (text.empty()) fail(field, "texto vazio", "informe um texto com pelo menos um caractere.");
    return text;
}

std::string optionalText(const Json& obj, const char* key, std::string_view field) {
    const auto it = obj.find(key);
    if (it == obj.end()) return {};
    if (!it->is_string()) fail(field, "tipo inválido (esperado texto)", "informe uma string.");
    return it->get<std::string>();
}

glm::vec3 requireVec3(const Json& obj, const char* key, std::string_view field) {
    const auto it = obj.find(key);
    if (it == obj.end()) fail(field, "campo obrigatório ausente", "informe uma lista com 3 números finitos.");
    if (!it->is_array() || it->size() != 3) fail(field, "formato inválido", "informe uma lista com exatamente 3 números.");
    glm::vec3 out{};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& elem = (*it)[i];
        if (!elem.is_number() || elem.is_boolean())
            fail(field, "coordenada inválida", "informe 3 números finitos [x, y, z].");
        const double raw = elem.get<double>();
        const float value = static_cast<float>(raw);
        if (!std::isfinite(raw) || !std::isfinite(value))
            fail(field, "valor não finito", "informe 3 números finitos [x, y, z].");
        out[static_cast<int>(i)] = value;
    }
    return out;
}

fs::path resolveExisting(const fs::path& baseDir, std::string_view rel, std::string_view field) {
    const fs::path target = (baseDir / fs::path(rel)).lexically_normal();
    std::error_code ec;
    const auto st = fs::status(target, ec);
    if (ec || !fs::is_regular_file(st))
        fail(field, "arquivo não encontrado: " + target.string(), "ajuste o caminho relativo ao arquivo do jogo.");
    return target;
}

std::string readOptionalFile(const fs::path& path) {
    std::error_code ec;
    const auto st = fs::status(path, ec);
    if (ec || !fs::is_regular_file(st)) return {};
    const auto size = fs::file_size(path, ec);
    if (ec || size == 0 || size > maxCreditsFileSize) return {};
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!file.read(text.data(), static_cast<std::streamsize>(size))) return {};
    return text;
}

int parsePeriod(const std::string& text, std::string_view field) {
    if (text == "day") return 0;
    if (text == "dusk") return 1;
    if (text == "night") return 2;
    fail(field, "valor inválido '" + text + "'", "use 'day', 'dusk' ou 'night'.");
}

int parseWeather(const std::string& text, std::string_view field) {
    if (text == "dry") return 0;
    if (text == "rain") return 1;
    if (text == "storm") return 2;
    fail(field, "valor inválido '" + text + "'", "use 'dry', 'rain' ou 'storm'.");
}

const char* screenKey(TitleMenu::Screen screen) {
    switch (screen) {
    case TitleMenu::Screen::Title: return "title";
    case TitleMenu::Screen::Occurrences: return "occurrences";
    case TitleMenu::Screen::Credits: return "credits";
    case TitleMenu::Screen::Pause: return "pause";
    case TitleMenu::Screen::Options: return "options";
    case TitleMenu::Screen::Confirm: return "confirm";
    case TitleMenu::Screen::Loading: return "loading";
    case TitleMenu::Screen::None: return "none";
    }
    return "none";
}

const char* tabKey(TitleMenu::OptionsTab tab) {
    switch (tab) {
    case TitleMenu::OptionsTab::Video: return "video";
    case TitleMenu::OptionsTab::Audio: return "audio";
    case TitleMenu::OptionsTab::Controls: return "controls";
    case TitleMenu::OptionsTab::Comfort: return "comfort";
    }
    return "video";
}

bool parseBool(std::string_view raw, bool& out) {
    if (raw == "true" || raw == "1" || raw == "on" || raw == "sim") {
        out = true;
        return true;
    }
    if (raw == "false" || raw == "0" || raw == "off" || raw == "nao") {
        out = false;
        return true;
    }
    return false;
}

bool parseIntExact(std::string_view raw, int& out) {
    if (raw.empty()) return false;
    int value = 0;
    const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (ec != std::errc{} || ptr != raw.data() + raw.size()) return false;
    out = value;
    return true;
}

bool parseFloatExact(std::string_view raw, float& out) {
    if (raw.empty()) return false;
    float value = 0.f;
    const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (ec != std::errc{} || ptr != raw.data() + raw.size() || !std::isfinite(value)) return false;
    out = value;
    return true;
}

std::string formatLocalTime(std::time_t stamp) {
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &stamp)) return {};
#else
    if (!localtime_r(&stamp, &local)) return {};
#endif
    char buf[64];
    std::snprintf(buf, sizeof buf, "%02d/%02d/%04d %02d:%02d",
                  local.tm_mday, local.tm_mon + 1, local.tm_year + 1900,
                  local.tm_hour, local.tm_min);
    return buf;
}

} // namespace

GameSpec GameSpec::load(const fs::path& path) {
    std::error_code ec;
    const auto st = fs::status(path, ec);
    if (ec || !fs::is_regular_file(st))
        fail("arquivo", "não encontrado ou não é arquivo regular: " + path.string(),
             "informe um arquivo JSON existente em --jogo.");
    const auto size = fs::file_size(path, ec);
    if (ec || size == 0 || size > maxGameFileSize)
        fail("arquivo", "tamanho inválido (precisa ser > 0 e <= 4 MiB)",
             "gere o arquivo novamente ou reduza seu tamanho.");

    std::ifstream file(path, std::ios::binary);
    if (!file) fail("arquivo", "falha ao abrir para leitura: " + path.string(), "verifique as permissões.");
    std::string data(static_cast<std::size_t>(size), '\0');
    if (!file.read(data.data(), static_cast<std::streamsize>(size)))
        fail("arquivo", "falha ao ler conteúdo", "verifique se o arquivo não foi alterado durante a leitura.");

    Json doc;
    try {
        doc = Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
            if (depth > maxJsonDepth) fail("arquivo", "profundidade JSON excede 16", "simplifique a estrutura.");
            return true;
        });
    } catch (const Json::exception& err) {
        fail("arquivo", std::string("JSON inválido: ") + err.what(), "corrija a sintaxe JSON do arquivo.");
    }
    if (!doc.is_object()) fail("raiz", "esperado objeto JSON", "envolva os campos em '{ ... }'.");

    rejectUnknownKeys(doc, {"formato", "nome", "subtitulo", "creditos", "fundo", "ocorrencias"}, "");

    const auto fmt = doc.find("formato");
    if (fmt == doc.end()) fail("formato", "campo obrigatório ausente", "defina '\"formato\": 1'.");
    if (!fmt->is_number_integer() || fmt->get<std::int64_t>() != 1)
        fail("formato", "versão não suportada", "defina '\"formato\": 1'.");

    GameSpec spec{};
    const fs::path baseDir = fs::absolute(path).parent_path();
    spec.name = requireText(doc, "nome", "nome");
    spec.subtitle = optionalText(doc, "subtitulo", "subtitulo");

    if (const auto cred = doc.find("creditos"); cred != doc.end()) {
        if (!cred->is_string() || cred->get_ref<const std::string&>().empty())
            fail("creditos", "esperado caminho de texto não vazio", "informe um caminho relativo ou remova o campo.");
        const fs::path credPath = (baseDir / fs::path(cred->get<std::string>())).lexically_normal();
        spec.credits = readOptionalFile(credPath);
    }

    const auto bgIt = doc.find("fundo");
    if (bgIt == doc.end()) fail("fundo", "campo obrigatório ausente", "informe o objeto 'fundo' com pacote, olho, alvo, periodo e clima.");
    if (!bgIt->is_object()) fail("fundo", "tipo inválido (esperado objeto)", "defina 'fundo' como objeto JSON.");
    rejectUnknownKeys(*bgIt, {"pacote", "olho", "alvo", "periodo", "clima"}, "fundo");

    const std::string bgPkg = requireText(*bgIt, "pacote", "fundo.pacote");
    spec.bgPackage = resolveExisting(baseDir, bgPkg, "fundo.pacote");
    spec.campaign = fs::exists(spec.bgPackage.parent_path() / "campanha.json", ec);
    spec.bgEye = requireVec3(*bgIt, "olho", "fundo.olho");
    const glm::vec3 bgTarget = requireVec3(*bgIt, "alvo", "fundo.alvo");
    const glm::vec3 delta = bgTarget - spec.bgEye;
    if (glm::dot(delta, delta) < 1e-6f)
        fail("fundo.alvo", "coincide com fundo.olho", "informe um alvo distinto da posição da câmera.");
    spec.bgForward = lookPose(spec.bgEye, bgTarget).forward;
    spec.bgPeriod = parsePeriod(requireText(*bgIt, "periodo", "fundo.periodo"), "fundo.periodo");
    spec.bgWeather = parseWeather(requireText(*bgIt, "clima", "fundo.clima"), "fundo.clima");

    if (const auto occIt = doc.find("ocorrencias"); occIt != doc.end()) {
        if (!occIt->is_array()) fail("ocorrencias", "tipo inválido (esperado lista)", "defina 'ocorrencias' como array JSON.");
        std::set<std::string> seenIds;
        for (std::size_t i = 0; i < occIt->size(); ++i) {
            const std::string prefix = "ocorrencias[" + std::to_string(i) + "]";
            const auto& entry = (*occIt)[i];
            if (!entry.is_object()) fail(prefix, "tipo inválido (esperado objeto)", "cadastre cada ocorrência como objeto.");
            rejectUnknownKeys(entry, {"id", "titulo", "descricao", "manifesto", "pacote"}, prefix);

            GameOccurrence occ{};
            occ.id = requireText(entry, "id", prefix + ".id");
            if (!seenIds.insert(occ.id).second)
                fail(prefix + ".id", "identificador duplicado '" + occ.id + "'", "use um id único para cada ocorrência.");
            occ.title = requireText(entry, "titulo", prefix + ".titulo");
            occ.description = optionalText(entry, "descricao", prefix + ".descricao");
            const std::string manifestRel = requireText(entry, "manifesto", prefix + ".manifesto");
            occ.manifest = resolveExisting(baseDir, manifestRel, prefix + ".manifesto");
            const std::string pkgRel = requireText(entry, "pacote", prefix + ".pacote");
            occ.package = resolveExisting(baseDir, pkgRel, prefix + ".pacote");
            spec.occurrences.push_back(std::move(occ));
        }
    }
    return spec;
}

void TitleMenu::attachSpec(const GameSpec* spec) {
    spec_ = spec;
}

void TitleMenu::refreshSaves(const fs::path& prefDir) {
    latestSave_.reset();
    if (!spec_ || prefDir.empty()) return;
    std::time_t bestTime = 0;
    const auto offer = [&](const std::string& file, int index, const std::string& title) {
#ifdef _WIN32
        struct _stat64 info{};
        if (_wstat64((prefDir / file).c_str(), &info) != 0 || !(info.st_mode & _S_IFREG)) return;
#else
        struct stat info{};
        if (::stat((prefDir / file).c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return;
#endif
        if (latestSave_ && info.st_mtime <= bestTime) return;
        bestTime = info.st_mtime;
        latestSave_ = LatestSave{.occurrenceIndex = index, .title = title, .when = formatLocalTime(bestTime)};
    };
    if (spec_->campaign) {
        // Os saves de antes da campanha, por ocorrência e da partida livre, entram nela ao continuar.
        offer(publishedSession, -1, "Campanha");
        for (const auto& occurrence : spec_->occurrences) offer("case-" + occurrence.id + ".json", -1, "Campanha");
        return offer(publishedJourney, -1, "Campanha");
    }
    for (std::size_t i = 0; i < spec_->occurrences.size(); ++i)
        offer("case-" + spec_->occurrences[i].id + ".json", static_cast<int>(i), spec_->occurrences[i].title);
    offer(publishedSession, -1, "Partida livre");
}

void TitleMenu::openTitle(const fs::path& prefDir) {
    refreshSaves(prefDir);
    screen_ = Screen::Title;
    optionsReturn_ = Screen::Title;
    confirmReturn_ = Screen::Title;
    confirmTarget_ = ConfirmTarget::None;
    pendingLoad_ = {};
    focus_ = 0;
    focusPending_ = true;
}

void TitleMenu::openPause() {
    screen_ = Screen::Pause;
    optionsReturn_ = Screen::Pause;
    confirmReturn_ = Screen::Pause;
    confirmTarget_ = ConfirmTarget::None;
    notice_.clear();
    focus_ = 0;
    focusPending_ = true;
}

void TitleMenu::confirmQuit() {
    if (screen_ == Screen::Confirm && confirmTarget_ == ConfirmTarget::Quit) return;
    confirmReturn_ = screen_ == Screen::None ? Screen::None : Screen::Pause;
    screen_ = Screen::Confirm;
    confirmTarget_ = ConfirmTarget::Quit;
    notice_.clear();
    focus_ = 1;
    focusPending_ = true;
}

void TitleMenu::close() {
    screen_ = Screen::None;
    confirmTarget_ = ConfirmTarget::None;
    pendingLoad_ = {};
    notice_.clear();
}

TitleMenu::MenuAction TitleMenu::takeAction() {
    MenuAction out = action_;
    action_ = {};
    return out;
}

TitleMenu::MenuAction TitleMenu::takePendingLoad() {
    MenuAction out = pendingLoad_;
    pendingLoad_ = {};
    return out;
}

void TitleMenu::emit(MenuAction action) {
    action_ = action;
}

void TitleMenu::beginLoad(MenuAction action) {
    pendingLoad_ = action;
    screen_ = Screen::Loading;
    notice_.clear();
}

void TitleMenu::playMove() {
    if (audio_) audio_->ui("ui_move", .25f);
}

void TitleMenu::playConfirm() {
    if (audio_) audio_->ui("ui_confirm", .3f);
}

std::vector<TitleMenu::MenuItem> TitleMenu::buildItems(const Settings& settings, const MenuCaps& caps) const {
    std::vector<MenuItem> items;
    if (screen_ == Screen::None) {
        if (caps.pauseAllowed)
            items.push_back({"pause", "Pausa", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Title) {
        if (latestSave_) {
            std::string detail = latestSave_->title;
            if (!latestSave_->when.empty()) detail += " · " + latestSave_->when;
            items.push_back({"continue", "Continuar", detail, true, ItemKind::Action, detail});
        }
        items.push_back({"new_game", "Novo jogo", {}, true, ItemKind::Action, nullptr});
        items.push_back({"options", "Opções", {}, true, ItemKind::Action, nullptr});
        if (spec_ && !spec_->credits.empty())
            items.push_back({"credits", "Créditos", {}, true, ItemKind::Action, nullptr});
        items.push_back({"quit", "Sair", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Occurrences) {
        if (spec_) {
            for (const auto& occ : spec_->occurrences) {
                items.push_back({"occurrence:" + occ.id, occ.title, occ.description, true, ItemKind::Action, occ.id});
            }
        }
        items.push_back({"back", "Voltar", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Credits) {
        items.push_back({"back", "Voltar", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Pause) {
        items.push_back({"resume", "Continuar", {}, true, ItemKind::Action, nullptr});
        items.push_back({"save", "Salvar", caps.preparingWorld ? "Disponível quando o mundo terminar de preparar" : "", caps.canSave, ItemKind::Action, nullptr});
        items.push_back({"load", "Carregar", caps.preparingWorld ? "Disponível quando o mundo terminar de preparar" : "", caps.canSave, ItemKind::Action, nullptr});
        if (caps.retryWorld)
            items.push_back({"retry_world", "Tentar novamente", "F10", true, ItemKind::Action, nullptr});
        items.push_back({"options", "Configurações", {}, true, ItemKind::Action, nullptr});
        if (caps.hasCampaign)
            items.push_back({"contracts", "Contratos", {}, true, ItemKind::Action, nullptr});
        if (caps.hasOccurrence) {
            items.push_back({"notebook", "Caderno", {}, true, ItemKind::Action, nullptr});
            items.push_back({"surveillance", "Vigilância", {}, true, ItemKind::Action, nullptr});
            items.push_back({"guide", "Guia de campo", {}, true, ItemKind::Action, nullptr});
        }
        if (caps.hasGameSpec)
            items.push_back({"to_title", "Voltar ao título", {}, true, ItemKind::Action, nullptr});
        items.push_back({"quit", "Sair do jogo", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Confirm) {
        items.push_back({"confirm_yes", "Confirmar", {}, true, ItemKind::Action, nullptr});
        items.push_back({"confirm_no", "Cancelar", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    if (screen_ == Screen::Options) {
        items.push_back({"tab:video", "Vídeo", {}, true, ItemKind::Tab, tab_ == OptionsTab::Video});
        items.push_back({"tab:audio", "Som", {}, true, ItemKind::Tab, tab_ == OptionsTab::Audio});
        items.push_back({"tab:controls", "Controles", {}, true, ItemKind::Tab, tab_ == OptionsTab::Controls});
        items.push_back({"tab:comfort", "Conforto", {}, true, ItemKind::Tab, tab_ == OptionsTab::Comfort});

        if (tab_ == OptionsTab::Video) {
            items.push_back({"video.fullscreen", "Tela cheia", {}, true, ItemKind::Toggle, settings.fullscreen});
            const std::string vsyncDetail = caps.unlockedMode ? "" : "FIFO obrigatório";
            items.push_back({"video.vsync", "Sincronia vertical", vsyncDetail, caps.unlockedMode != nullptr, ItemKind::Toggle, settings.vsync});
            items.push_back({"video.fps_limit", "Limite de FPS", {}, true, ItemKind::IntRange, settings.fpsLimit});
            if (caps.dlssAvailable) {
                const auto idx = std::min<std::size_t>(static_cast<std::size_t>(settings.dlss), upscaleKeys.size() - 1);
                items.push_back({"video.dlss", "DLSS", upscaleCredit, true, ItemKind::Choice, upscaleKeys[idx]});
            }
            const bool raysOk = caps.raysReason.empty();
            items.push_back({"video.rays", "Reflexos por raios", raysOk ? "" : caps.raysReason, raysOk, ItemKind::Toggle, settings.rays && raysOk});
            items.push_back({"video.brightness", "Brilho", {}, true, ItemKind::FloatRange, settings.brightness});
        } else if (tab_ == OptionsTab::Audio) {
            items.push_back({"audio.master", "Volume geral", {}, true, ItemKind::IntRange, settings.masterVolume});
            items.push_back({"audio.voice", "Vozes", {}, true, ItemKind::IntRange, settings.voiceVolume});
            items.push_back({"audio.effects", "Efeitos", {}, true, ItemKind::IntRange, settings.effectsVolume});
            items.push_back({"audio.ambient", "Ambiente", {}, true, ItemKind::IntRange, settings.ambientVolume});
        } else if (tab_ == OptionsTab::Controls) {
            items.push_back({"controls.mouse_sensitivity", "Sensibilidade do mouse", {}, true, ItemKind::FloatRange, settings.mouseSensitivity});
            items.push_back({"controls.pad_sensitivity", "Sensibilidade do controle", {}, true, ItemKind::FloatRange, settings.padSensitivity});
            items.push_back({"controls.invert_y", "Inverter eixo vertical", {}, true, ItemKind::Toggle, settings.invertY});
            items.push_back({"controls.vibration", "Vibração", {}, true, ItemKind::Toggle, settings.vibration});
            items.push_back({"controls.vehicle_sway", "Balanço na cabine", {}, true, ItemKind::FloatRange, settings.vehicleSway});
            for (const auto& option : vehicleAxisOptions)
                items.push_back({std::string(option.id), option.label, {}, true, ItemKind::Choice,
                                 option.keys()[option.value(settings.vehicleAxes)]});
            items.push_back({"controls.vehicle_steer_invert", "Inverter volante", {}, true, ItemKind::Toggle, settings.vehicleAxes.invertSteer});
        } else {
            items.push_back({"comfort.subtitle_scale", "Tamanho da legenda", {}, true, ItemKind::Choice, settings.subtitleScale});
            items.push_back({"comfort.prompts", "Indicações de interação", {}, true, ItemKind::Toggle, settings.showPrompts});
            items.push_back({"comfort.notices", "Avisos de campo", {}, true, ItemKind::Toggle, settings.showNotices});
            items.push_back({"comfort.tutorial", "Instruções", {}, true, ItemKind::Toggle, settings.showTutorial});
        }
        items.push_back({"reset_tab", "Restaurar padrão", {}, true, ItemKind::Action, nullptr});
        items.push_back({"back", "Voltar", {}, true, ItemKind::Action, nullptr});
        return items;
    }
    return items;
}

void TitleMenu::setFocus(int index) {
    focus_ = std::max(0, index);
}

void TitleMenu::moveFocus(int delta, const std::vector<MenuItem>& items) {
    if (items.empty()) return;
    const int count = static_cast<int>(items.size());
    int current = std::clamp(focus_, 0, count - 1);
    for (int step = 0; step < count; ++step) {
        current = (current + delta + count) % count;
        if (items[static_cast<std::size_t>(current)].active) {
            if (current != focus_) playMove();
            focus_ = current;
            focusPending_ = true;
            return;
        }
    }
}

void TitleMenu::switchTab(int delta) {
    if (screen_ != Screen::Options) return;
    const int next = (static_cast<int>(tab_) + delta + 4) % 4;
    tab_ = static_cast<OptionsTab>(next);
    focus_ = 4;
    focusPending_ = true;
    playMove();
}

void TitleMenu::leaveOptions() {
    screen_ = optionsReturn_;
    focus_ = 0;
    focusPending_ = true;
    emit({MenuAction::Kind::SettingsClosed});
}

void TitleMenu::activate(std::string_view id, Settings& settings, const MenuCaps& caps) {
    if (screen_ == Screen::None && id == "pause") {
        if (!caps.pauseAllowed) throw std::runtime_error("A pausa não está disponível neste modo.");
        openPause();
        playConfirm();
        return;
    }
    if (screen_ == Screen::Title) {
        if (id == "continue") {
            if (!latestSave_) throw std::runtime_error("Nenhuma partida salva disponível para continuar.");
            playConfirm();
            beginLoad({latestSave_->occurrenceIndex < 0 ? MenuAction::Kind::ContinueFree : MenuAction::Kind::ContinueOccurrence,
                       latestSave_->occurrenceIndex});
            return;
        }
        if (id == "new_game") {
            playConfirm();
            if (!spec_ || spec_->campaign || spec_->occurrences.empty()) {
                beginLoad({MenuAction::Kind::StartFree, -1});
            } else if (spec_->occurrences.size() == 1) {
                beginLoad({MenuAction::Kind::StartOccurrence, 0});
            } else {
                screen_ = Screen::Occurrences;
                notice_.clear();
                focus_ = 0;
                focusPending_ = true;
            }
            return;
        }
        if (id == "options") {
            playConfirm();
            optionsReturn_ = Screen::Title;
            screen_ = Screen::Options;
            notice_.clear();
            focus_ = 4;
            focusPending_ = true;
            return;
        }
        if (id == "credits") {
            if (!spec_ || spec_->credits.empty()) throw std::runtime_error("Créditos indisponíveis.");
            playConfirm();
            screen_ = Screen::Credits;
            notice_.clear();
            focus_ = 0;
            focusPending_ = true;
            return;
        }
        if (id == "quit") {
            playConfirm();
            emit({MenuAction::Kind::Quit});
            return;
        }
    }
    if (screen_ == Screen::Occurrences) {
        if (id == "back") {
            playMove();
            screen_ = Screen::Title;
            focus_ = 0;
            focusPending_ = true;
            return;
        }
        if (id.starts_with("occurrence:") && spec_) {
            const std::string_view wanted = id.substr(11);
            for (std::size_t i = 0; i < spec_->occurrences.size(); ++i) {
                if (spec_->occurrences[i].id == wanted) {
                    playConfirm();
                    beginLoad({MenuAction::Kind::StartOccurrence, static_cast<int>(i)});
                    return;
                }
            }
        }
    }
    if (screen_ == Screen::Credits && id == "back") {
        playMove();
        screen_ = Screen::Title;
        focus_ = 0;
        focusPending_ = true;
        return;
    }
    if (screen_ == Screen::Pause) {
        if (id == "retry_world" && caps.retryWorld) {
            playConfirm();
            emit({MenuAction::Kind::RetryWorld});
            return;
        }
        if (id == "resume") {
            playConfirm();
            close();
            emit({MenuAction::Kind::Resume});
            return;
        }
        if (id == "save") {
            if (!caps.canSave) throw std::runtime_error("Não há partida aberta. Entre numa antes de salvar.");
            playConfirm();
            emit({MenuAction::Kind::Save});
            return;
        }
        if (id == "load") {
            if (!caps.canSave) throw std::runtime_error("Não há partida aberta. Entre numa antes de carregar.");
            playConfirm();
            confirmReturn_ = Screen::Pause;
            confirmTarget_ = ConfirmTarget::Load;
            screen_ = Screen::Confirm;
            notice_.clear();
            focus_ = 1;
            focusPending_ = true;
            return;
        }
        if (id == "options") {
            playConfirm();
            optionsReturn_ = Screen::Pause;
            screen_ = Screen::Options;
            notice_.clear();
            focus_ = 4;
            focusPending_ = true;
            return;
        }
        if (id == "contracts") {
            if (!caps.hasCampaign) throw std::runtime_error("Este lugar não tem campanha.");
            playConfirm();
            close();
            emit({MenuAction::Kind::OpenContracts});
            return;
        }
        if (id == "notebook" || id == "surveillance" || id == "guide") {
            if (!caps.hasOccurrence) throw std::runtime_error("Disponível apenas em uma ocorrência.");
            const auto action = id == "notebook" ? MenuAction::Kind::OpenNotebook :
                                id == "surveillance" ? MenuAction::Kind::OpenSurveillance : MenuAction::Kind::OpenGuide;
            playConfirm();
            close();
            emit({action});
            return;
        }
        if (id == "to_title") {
            if (!caps.hasGameSpec) throw std::runtime_error("Voltar ao título não está disponível sem arquivo de jogo.");
            playConfirm();
            if (caps.unsaved) {
                confirmReturn_ = Screen::Pause;
                confirmTarget_ = ConfirmTarget::ReturnTitle;
                screen_ = Screen::Confirm;
                notice_.clear();
                focus_ = 1;
                focusPending_ = true;
            } else {
                beginLoad({MenuAction::Kind::ReturnTitle});
            }
            return;
        }
        if (id == "quit") {
            playConfirm();
            if (caps.unsaved) {
                confirmQuit();
            } else {
                emit({MenuAction::Kind::Quit});
            }
            return;
        }
    }
    if (screen_ == Screen::Confirm) {
        if (id == "confirm_yes") {
            playConfirm();
            const ConfirmTarget target = confirmTarget_;
            confirmTarget_ = ConfirmTarget::None;
            if (target == ConfirmTarget::ReturnTitle) {
                beginLoad({MenuAction::Kind::ReturnTitle});
            } else if (target == ConfirmTarget::Quit) {
                emit({MenuAction::Kind::Quit});
            } else if (target == ConfirmTarget::Load) {
                screen_ = Screen::Pause;
                focus_ = 0;
                focusPending_ = true;
                emit({MenuAction::Kind::Load});
            }
            return;
        }
        if (id == "confirm_no") {
            playMove();
            confirmTarget_ = ConfirmTarget::None;
            screen_ = confirmReturn_;
            focus_ = 0;
            focusPending_ = true;
            return;
        }
    }
    if (screen_ == Screen::Options) {
        if (id == "tab:video") { tab_ = OptionsTab::Video; playMove(); return; }
        if (id == "tab:audio") { tab_ = OptionsTab::Audio; playMove(); return; }
        if (id == "tab:controls") { tab_ = OptionsTab::Controls; playMove(); return; }
        if (id == "tab:comfort") { tab_ = OptionsTab::Comfort; playMove(); return; }
        if (id == "reset_tab") {
            if (tab_ == OptionsTab::Video) resetVideo(settings);
            else if (tab_ == OptionsTab::Audio) resetAudio(settings);
            else if (tab_ == OptionsTab::Controls) resetControls(settings);
            else resetComfort(settings);
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "back") {
            playMove();
            leaveOptions();
            return;
        }
        if (id == "comfort.prompts" || id == "comfort.notices" || id == "comfort.tutorial") {
            stepValue(id, 1, settings, caps);
            return;
        }
        if (id == "video.fullscreen") {
            settings.fullscreen = !settings.fullscreen;
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "video.vsync") {
            if (!caps.unlockedMode) throw std::runtime_error("VSync obrigatório nesta superfície (FIFO).");
            settings.vsync = !settings.vsync;
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "video.rays") {
            if (!caps.raysReason.empty()) throw std::runtime_error(caps.raysReason);
            settings.rays = !settings.rays;
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "controls.invert_y") {
            settings.invertY = !settings.invertY;
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "controls.vibration") {
            settings.vibration = !settings.vibration;
            playConfirm();
            emit({MenuAction::Kind::SettingsChanged});
            return;
        }
        if (id == "video.fps_limit" || id == "video.dlss" || id == "video.brightness" ||
            id == "audio.master" || id == "audio.voice" || id == "audio.effects" || id == "audio.ambient" ||
            id == "controls.mouse_sensitivity" || id == "controls.pad_sensitivity" || id == "comfort.subtitle_scale" ||
            id == "controls.vehicle_sway" || id == "controls.vehicle_steer_invert" || vehicleAxis(id)) {
            stepValue(id, 1, settings, caps);
            return;
        }
    }
    throw std::runtime_error("Item de menu inexistente na tela atual: " + std::string(id));
}

void TitleMenu::stepValue(std::string_view id, int direction, Settings& settings, const MenuCaps& caps) {
    bool changed = false;
    if (id == "video.fullscreen") {
        settings.fullscreen = !settings.fullscreen;
        changed = true;
    } else if (id == "video.vsync" && caps.unlockedMode) {
        settings.vsync = !settings.vsync;
        changed = true;
    } else if (id == "video.rays" && caps.raysReason.empty()) {
        settings.rays = !settings.rays;
        changed = true;
    } else if (id == "video.fps_limit") {
        const auto it = std::ranges::find(fpsPresets, settings.fpsLimit);
        int idx = it == fpsPresets.end() ? 0 : static_cast<int>(it - fpsPresets.begin());
        idx = (idx + direction + static_cast<int>(fpsPresets.size())) % static_cast<int>(fpsPresets.size());
        settings.fpsLimit = fpsPresets[static_cast<std::size_t>(idx)];
        changed = true;
    } else if (id == "video.dlss" && caps.dlssAvailable) {
        const int count = static_cast<int>(upscaleKeys.size());
        const int idx = (static_cast<int>(settings.dlss) + direction + count) % count;
        settings.dlss = static_cast<Upscale>(idx);
        changed = true;
    } else if (id == "video.brightness") {
        settings.brightness = std::clamp(settings.brightness + 0.1f * static_cast<float>(direction), 0.15f, 3.0f);
        changed = true;
    } else if (id == "audio.master") {
        settings.masterVolume = std::clamp(settings.masterVolume + 5 * direction, 0, 100);
        changed = true;
    } else if (id == "audio.voice") {
        settings.voiceVolume = std::clamp(settings.voiceVolume + 5 * direction, 0, 100);
        changed = true;
    } else if (id == "audio.effects") {
        settings.effectsVolume = std::clamp(settings.effectsVolume + 5 * direction, 0, 100);
        changed = true;
    } else if (id == "audio.ambient") {
        settings.ambientVolume = std::clamp(settings.ambientVolume + 5 * direction, 0, 100);
        changed = true;
    } else if (id == "controls.mouse_sensitivity") {
        settings.mouseSensitivity = std::clamp(settings.mouseSensitivity + 0.1f * static_cast<float>(direction), 0.2f, 3.0f);
        changed = true;
    } else if (id == "controls.pad_sensitivity") {
        settings.padSensitivity = std::clamp(settings.padSensitivity + 0.1f * static_cast<float>(direction), 0.2f, 3.0f);
        changed = true;
    } else if (const auto* option = vehicleAxis(id)) {
        const int size = int(option->keys().size());
        option->assign(settings.vehicleAxes,(option->value(settings.vehicleAxes)+direction+size)%size);
        changed = true;
    } else if (id == "controls.vehicle_steer_invert") {
        settings.vehicleAxes.invertSteer = !settings.vehicleAxes.invertSteer;
        changed = true;
    } else if (id == "controls.vehicle_sway") {
        settings.vehicleSway = std::clamp(settings.vehicleSway + 0.1f * static_cast<float>(direction), 0.0f, 1.0f);
        changed = true;
    } else if (id == "controls.invert_y") {
        settings.invertY = !settings.invertY;
        changed = true;
    } else if (id == "controls.vibration") {
        settings.vibration = !settings.vibration;
        changed = true;
    } else if (id == "comfort.prompts" || id == "comfort.notices" || id == "comfort.tutorial") {
        bool& value = id == "comfort.prompts" ? settings.showPrompts :
                      id == "comfort.notices" ? settings.showNotices : settings.showTutorial;
        value = !value;
        changed = true;
    } else if (id == "comfort.subtitle_scale") {
        const auto it = std::ranges::find(subtitleScales, settings.subtitleScale);
        int idx = it == subtitleScales.end() ? 0 : static_cast<int>(it - subtitleScales.begin());
        idx = (idx + direction + static_cast<int>(subtitleScales.size())) % static_cast<int>(subtitleScales.size());
        settings.subtitleScale = subtitleScales[static_cast<std::size_t>(idx)];
        changed = true;
    }
    if (changed) {
        playMove();
        emit({MenuAction::Kind::SettingsChanged});
    }
}

void TitleMenu::handleKey(SDL_Scancode key, Settings& settings, const MenuCaps& caps) {
    if (screen_ == Screen::None || screen_ == Screen::Loading) return;
    if (key == SDL_SCANCODE_ESCAPE) {
        if (screen_ == Screen::Confirm) {
            confirmTarget_ = ConfirmTarget::None;
            screen_ = confirmReturn_;
            focus_ = 0;
            focusPending_ = true;
            playMove();
        } else if (screen_ == Screen::Options) {
            leaveOptions();
            playMove();
        } else if (screen_ == Screen::Occurrences || screen_ == Screen::Credits) {
            screen_ = Screen::Title;
            focus_ = 0;
            focusPending_ = true;
            playMove();
        } else if (screen_ == Screen::Pause) {
            close();
            emit({MenuAction::Kind::Resume});
            playMove();
        }
        return;
    }
    if (key == SDL_SCANCODE_PAUSE) {
        if (screen_ == Screen::Pause) {
            close();
            emit({MenuAction::Kind::Resume});
            playMove();
        } else if (screen_ == Screen::Options && optionsReturn_ == Screen::Pause) {
            leaveOptions();
            close();
            emit({MenuAction::Kind::Resume});
        } else if (screen_ == Screen::Confirm && confirmReturn_ == Screen::Pause) {
            confirmTarget_ = ConfirmTarget::None;
            close();
            emit({MenuAction::Kind::Resume});
        }
        return;
    }
    const auto items = buildItems(settings, caps);
    if (screen_ == Screen::Credits && (key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN)) {
        scrollDelta_ += key == SDL_SCANCODE_DOWN ? 48.f : -48.f;
        return;
    }
    if (key == SDL_SCANCODE_UP) {
        moveFocus(-1, items);
        return;
    }
    if (key == SDL_SCANCODE_DOWN) {
        moveFocus(1, items);
        return;
    }
    if (screen_ == Screen::Options && key == SDL_SCANCODE_TAB) {
        switchTab(1);
        return;
    }
    if (key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT) {
        const int dir = key == SDL_SCANCODE_RIGHT ? 1 : -1;
        if (screen_ == Screen::Options) {
            const int idx = std::clamp(focus_, 0, static_cast<int>(items.size()) - 1);
            const auto& item = items[static_cast<std::size_t>(idx)];
            if (item.kind == ItemKind::Tab) switchTab(dir);
            else if (item.kind != ItemKind::Action) stepValue(item.id, dir, settings, caps);
            else switchTab(dir);
        }
        return;
    }
    if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER || key == SDL_SCANCODE_SPACE) {
        if (items.empty()) return;
        const int idx = std::clamp(focus_, 0, static_cast<int>(items.size()) - 1);
        const auto& item = items[static_cast<std::size_t>(idx)];
        if (item.active) activate(item.id, settings, caps);
    }
}

nlohmann::json TitleMenu::describe(const Settings& settings, const MenuCaps& caps) const {
    const auto items = buildItems(settings, caps);
    Json jsonItems = Json::array();
    for (const auto& item : items) {
        jsonItems.push_back({
            {"id", item.id},
            {"text", item.text},
            {"active", item.active},
            {"value", item.value},
        });
    }
    Json out{
        {"screen", screenKey(screen_)},
        {"items", std::move(jsonItems)},
    };
    if (screen_ == Screen::Options) out["tab"] = tabKey(tab_);
    if (!notice_.empty()) out["notice"] = notice_;
    return out;
}

void TitleMenu::choose(std::string_view id, Settings& settings, const MenuCaps& caps) {
    const auto items = buildItems(settings, caps);
    const auto found = std::ranges::find(items, id, &MenuItem::id);
    if (found == items.end())
        throw std::runtime_error("Item não disponível nesta tela: " + std::string(id));
    if (!found->active)
        throw std::runtime_error("Item desabilitado nesta tela: " + std::string(id));
    focus_ = static_cast<int>(found - items.begin());
    activate(id, settings, caps);
}

void TitleMenu::set(std::string_view id, std::string_view value, Settings& settings, const MenuCaps& caps) {
    if (screen_ != Screen::Options)
        throw std::runtime_error("Opções fechadas. Abra a tela de opções antes de alterar valores.");

    auto ensureActiveTab = [&](OptionsTab needed) {
        if (tab_ != needed) tab_ = needed;
    };

    if (id == "video.fullscreen") {
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido para video.fullscreen (use true ou false).");
        ensureActiveTab(OptionsTab::Video);
        settings.fullscreen = v;
    } else if (id == "video.vsync") {
        if (!caps.unlockedMode) throw std::runtime_error("VSync obrigatório nesta superfície (FIFO).");
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido para video.vsync (use true ou false).");
        ensureActiveTab(OptionsTab::Video);
        settings.vsync = v;
    } else if (id == "video.fps_limit") {
        int v = 0;
        if (!parseIntExact(value, v) || (v != 0 && (v < 10 || v > 1000)))
            throw std::runtime_error("Valor inválido para video.fps_limit (use 0 ou 10..1000).");
        ensureActiveTab(OptionsTab::Video);
        settings.fpsLimit = v;
    } else if (id == "video.dlss") {
        if (!caps.dlssAvailable) throw std::runtime_error("DLSS indisponível nesta plataforma.");
        const auto found = std::ranges::find(upscaleKeys, value);
        if (found == upscaleKeys.end())
            throw std::runtime_error("Valor inválido para video.dlss (use off, native, quality, balanced ou performance).");
        ensureActiveTab(OptionsTab::Video);
        settings.dlss = static_cast<Upscale>(found - upscaleKeys.begin());
    } else if (id == "video.rays") {
        if (!caps.raysReason.empty()) throw std::runtime_error(caps.raysReason);
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido para video.rays (use true ou false).");
        ensureActiveTab(OptionsTab::Video);
        settings.rays = v;
    } else if (id == "video.brightness") {
        float v = 0.f;
        if (!parseFloatExact(value, v) || v < 0.15f || v > 3.0f)
            throw std::runtime_error("Valor inválido para video.brightness (use 0.15..3.0).");
        ensureActiveTab(OptionsTab::Video);
        settings.brightness = v;
    } else if (id == "audio.master" || id == "audio.voice" || id == "audio.effects" || id == "audio.ambient") {
        int v = 0;
        if (!parseIntExact(value, v) || v < 0 || v > 100)
            throw std::runtime_error("Valor inválido para volume (use 0..100).");
        ensureActiveTab(OptionsTab::Audio);
        if (id == "audio.master") settings.masterVolume = v;
        else if (id == "audio.voice") settings.voiceVolume = v;
        else if (id == "audio.effects") settings.effectsVolume = v;
        else settings.ambientVolume = v;
    } else if (id == "controls.mouse_sensitivity" || id == "controls.pad_sensitivity") {
        float v = 0.f;
        if (!parseFloatExact(value, v) || v < 0.2f || v > 3.0f)
            throw std::runtime_error("Valor inválido para sensibilidade (use 0.2..3.0).");
        ensureActiveTab(OptionsTab::Controls);
        if (id == "controls.mouse_sensitivity") settings.mouseSensitivity = v;
        else settings.padSensitivity = v;
    } else if (const auto* option = vehicleAxis(id)) {
        const auto keys = option->keys();
        const auto found = std::ranges::find(keys,value);
        if (found == keys.end()) {
            std::string allowed;
            for (const auto key : keys) {
                if (!allowed.empty()) allowed += ", ";
                allowed += key;
            }
            throw std::runtime_error("Eixo inválido para " + std::string(id) + " (use " + allowed + ").");
        }
        ensureActiveTab(OptionsTab::Controls);
        option->assign(settings.vehicleAxes,int(found-keys.begin()));
    } else if (id == "controls.vehicle_steer_invert") {
        bool v = false;
        if (!parseBool(value,v)) throw std::runtime_error("Valor inválido para controls.vehicle_steer_invert (use true ou false).");
        ensureActiveTab(OptionsTab::Controls);
        settings.vehicleAxes.invertSteer = v;
    } else if (id == "controls.vehicle_sway") {
        float v = 0.f;
        if (!parseFloatExact(value, v) || v < 0.0f || v > 1.0f)
            throw std::runtime_error("Valor inválido para controls.vehicle_sway (use 0..1).");
        ensureActiveTab(OptionsTab::Controls);
        settings.vehicleSway = v;
    } else if (id == "controls.invert_y") {
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido para controls.invert_y (use true ou false).");
        ensureActiveTab(OptionsTab::Controls);
        settings.invertY = v;
    } else if (id == "controls.vibration") {
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido para controls.vibration (use true ou false).");
        ensureActiveTab(OptionsTab::Controls);
        settings.vibration = v;
    } else if (id == "comfort.prompts" || id == "comfort.notices" || id == "comfort.tutorial") {
        bool v = false;
        if (!parseBool(value, v)) throw std::runtime_error("Valor inválido (use true ou false).");
        ensureActiveTab(OptionsTab::Comfort);
        if (id == "comfort.prompts") settings.showPrompts = v;
        else if (id == "comfort.notices") settings.showNotices = v;
        else settings.showTutorial = v;
    } else if (id == "comfort.subtitle_scale") {
        int v = 0;
        if (!parseIntExact(value, v) || (v != 100 && v != 125 && v != 150))
            throw std::runtime_error("Valor inválido para comfort.subtitle_scale (use 100, 125 ou 150).");
        ensureActiveTab(OptionsTab::Comfort);
        settings.subtitleScale = v;
    } else {
        throw std::runtime_error("Opção desconhecida: " + std::string(id));
    }
    emit({MenuAction::Kind::SettingsChanged});
}

void TitleMenu::draw(Settings& settings, const MenuCaps& caps) {
    if (screen_ == Screen::None) return;
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 pos = viewport->WorkPos;
    const ImVec2 work = viewport->WorkSize;

    // Medidas desenhadas em 1280x720; `k` as leva ao tamanho da janela.
    const float k = std::max(.75f, std::min(work.x / 1280.f, work.y / 720.f));
    const bool paused = inPause();
    const bool illustratedTitle = screen_ == Screen::Title && art::available();
    const float marginX = (paused ? 112.f : illustratedTitle ? 154.f : 64.f) * k;
    const float marginY = 48.f * k;
    const float columnW = (screen_ == Screen::Options ? 1056.f : illustratedTitle ? 300.f : 500.f) * k;
    const float columnH = work.y - marginY * 2.f;

    // Fundo escuro atrás da coluna e degradê até a cena: o texto não depende do que há nela.
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    if (illustratedTitle) {
        const ImU32 night = IM_COL32(7,12,17,255), transparent = IM_COL32(7,12,17,0);
        bg->AddRectFilled(pos, {pos.x+work.x,pos.y+work.y}, night);
        const float left = pos.x + 291.f*k, top = pos.y+29.f*k;
        const float right = pos.x+work.x, bottom = pos.y+work.y-29.f*k;
        if (art::cover && right > left && bottom > top) {
            const float w = right-left, h = bottom-top;
            const float imageAspect = 1920.f/1080.f, frameAspect = w/h;
            const float uvW = std::min(1.f,frameAspect/imageAspect);
            const float uvH = std::min(1.f,imageAspect/frameAspect);
            bg->AddImage(art::cover,{left,top},{right,bottom},{0.f,(1.f-uvH)*.5f},{uvW,(1.f+uvH)*.5f});
        }
        bg->AddRectFilledMultiColor({left,pos.y},{left+304.f*k,pos.y+work.y},night,transparent,transparent,night);
        bg->AddRectFilledMultiColor({pos.x,top},{right,top+101.f*k},night,night,transparent,transparent);
        bg->AddRectFilledMultiColor({pos.x,bottom-101.f*k},{right,bottom},transparent,transparent,night,night);
        bg->AddLine({pos.x+77.f*k,pos.y},{pos.x+77.f*k,pos.y+work.y},theme::hairline);
        if (art::logo) bg->AddImage(art::logo,{pos.x+102.f*k,pos.y+198.f*k},
                                    {pos.x+460.f*k,pos.y+(198.f+119.4f)*k});
    }
    const ImU32 dark = paused ? IM_COL32(8,16,23,246) : IM_COL32(7,10,12,232);
    const ImU32 fade = paused ? IM_COL32(8,16,23,168) : IM_COL32(7,10,12,190);
    const ImU32 clear = paused ? IM_COL32(8,16,23,0) : IM_COL32(7,10,12,0);
    if (paused) bg->AddRectFilledMultiColor(pos,{pos.x+work.x,pos.y+work.y},
        IM_COL32(8,16,23,60),IM_COL32(8,16,23,60),IM_COL32(8,16,23,187),IM_COL32(8,16,23,187));
    const float stop1 = pos.x + marginX + columnW;
    const float stop2 = stop1 + 300.f * k;
    if (!illustratedTitle) {
        bg->AddRectFilledMultiColor(pos, {stop1, pos.y + work.y}, dark, fade, fade, dark);
        bg->AddRectFilledMultiColor({stop1, pos.y}, {stop2, pos.y + work.y}, fade, clear, clear, fade);
    }

    const float bodySize = 19.f * k;
    ImFont* body = fonts_.body.back();
    for (ImFont* font : fonts_.body)
        if (font->FontSize >= bodySize) { body = font; break; }
    body->Scale = bodySize / body->FontSize;
    ImGui::PushFont(body);

    ImGui::SetNextWindowPos({pos.x + marginX, pos.y + marginY}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({columnW, columnH}, ImGuiCond_Always);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNavInputs;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8.f * k, 3.f * k});
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10.f * k);
    ImGui::Begin("##menu_principal", nullptr, flags);
    const auto finish = [] {
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopFont();
    };

    auto drawHeader = [&](const char* heading, const char* sub) {
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        const float titleSize = (paused ? 53.f : 40.f) * k;
        list->AddText(paused && theme::display ? theme::display : fonts_.heading,
                      titleSize,cursor,ImGui::GetColorU32(toneInk),heading);
        ImGui::Dummy({columnW, titleSize + 8.f * k});
        if (sub && sub[0]) {
            ImGui::TextColored(toneMuted, "%s", sub);
        }
        const ImVec2 linePos = ImGui::GetCursorScreenPos();
        list->AddLine({linePos.x, linePos.y + 6.f * k}, {linePos.x + 260.f * k, linePos.y + 6.f * k},
                      IM_COL32(242, 189, 120, 140), 1.5f * k);
        ImGui::Dummy({columnW, 20.f * k});
    };

    if (screen_ == Screen::Loading) {
        ImGui::Dummy({columnW, columnH * 0.35f});
        drawHeader("Carregando", "Preparando a cena.");
        finish();
        return;
    }

    const auto items = buildItems(settings, caps);
    if (!items.empty()) {
        focus_ = std::clamp(focus_, 0, static_cast<int>(items.size()) - 1);
    }

    // Alturas em medidas de 720 linhas.
    auto drawMenuRow = [&](int idx, const MenuItem& item, float height) {
        const float rowHeight = height * k;
        const bool focused = idx == focus_;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float rowW = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(item.id.c_str());
        ImGui::InvisibleButton("##row", {rowW, rowHeight});
        const bool hovered = ImGui::IsItemHovered();
        const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        if (hovered && item.active && idx != focus_) {
            focus_ = idx;
            playMove();
        }
        if (focusPending_ && focused) {
            ImGui::SetScrollHereY(0.5f);
            focusPending_ = false;
        }
        ImDrawList* list = ImGui::GetWindowDrawList();
        if (!illustratedTitle && focused && item.active)
            list->AddRectFilled(start, {start.x + rowW, start.y + rowHeight}, colorFocusBg, paused ? 0.f : 2.f);
        else if (!illustratedTitle && hovered && item.active)
            list->AddRectFilled(start, {start.x + rowW, start.y + rowHeight}, colorHoverBg, paused ? 0.f : 2.f);
        if (focused && item.active && !paused)
            list->AddRectFilled({start.x,start.y+5.f*k}, {start.x + 2.f * k, start.y + rowHeight-5.f*k}, colorAmberBar);
        if (paused)
            list->AddLine({start.x+14.f*k,start.y+rowHeight},{start.x+rowW,start.y+rowHeight},
                          focused && item.active ? theme::amberInk : theme::hairline);

        const ImU32 textCol = !item.active ? ImGui::GetColorU32(toneDim)
                              : focused ? ImGui::GetColorU32(toneAmber)
                              : ImGui::GetColorU32(toneInk);
        const float textX = start.x + 14.f * k;
        const float fontSize = illustratedTitle ? 18.f*k : ImGui::GetFontSize();
        if (item.detail.empty()) {
            const float y = start.y + (rowHeight - fontSize) * 0.5f;
            list->AddText((paused || illustratedTitle) && theme::mono ? theme::mono : ImGui::GetFont(),
                          fontSize,{textX,y},illustratedTitle && focused ? theme::ivoryInk : textCol,item.text.c_str());
        } else {
            const float y = start.y + 6.f * k;
            list->AddText({textX, y}, textCol, item.text.c_str());
            list->AddText(ImGui::GetFont(), fontSize * 0.85f, {textX, y + fontSize + 2.f * k},
                          ImGui::GetColorU32(toneMuted), item.detail.c_str(), nullptr, rowW - 24.f * k);
        }
        ImGui::PopID();
        if (clicked && item.active) activate(item.id, settings, caps);
    };

    if (screen_ == Screen::Title) {
        if (illustratedTitle && art::logo) {
            ImGui::Dummy({columnW, 294.f*k});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f,0.f});
        } else {
            ImGui::Dummy({columnW, columnH * 0.14f});
            drawHeader(spec_ ? spec_->name.c_str() : "Menu", spec_ ? spec_->subtitle.c_str() : nullptr);
        }
        for (std::size_t i = 0; i < items.size(); ++i) {
            const bool tall = !items[i].detail.empty();
            drawMenuRow(static_cast<int>(i), items[i], illustratedTitle ? 33.f : tall ? 58.f : 42.f);
            ImGui::Dummy({0.f, illustratedTitle ? 1.f*k : 4.f*k});
        }
        if (illustratedTitle && art::logo) ImGui::PopStyleVar();
        if (illustratedTitle && !items.empty()) {
            const auto& id = items[focus_].id;
            const char* help = id == "new_game" ? "Escolher uma ocorrência." :
                               id == "options" ? "Ajustar o jogo." :
                               id == "credits" ? "Consultar os créditos." :
                               id == "quit" ? "Fechar o jogo." : "Retomar a investigação.";
            theme::ink(*bg,theme::display,16.f*k,{pos.x+marginX,pos.y+work.y-82.f*k},theme::ivoryInk,help);
        }
        if (!notice_.empty()) {
            ImGui::Dummy({0.f, 12.f * k});
            ImGui::PushTextWrapPos(columnW);
            ImGui::TextColored(toneAmber, "%s", notice_.c_str());
            ImGui::PopTextWrapPos();
        }
    } else if (screen_ == Screen::Occurrences) {
        drawHeader("Ocorrências", "Escolha uma ocorrência para iniciar.");
        const float listH = ImGui::GetContentRegionAvail().y - 68.f * k;
        if (ImGui::BeginChild("##lista_ocorrencias", {columnW, listH}, ImGuiChildFlags_None)) {
            for (std::size_t i = 0; i + 1 < items.size(); ++i) {
                const float rowH = items[i].detail.empty() ? 46.f : 78.f;
                drawMenuRow(static_cast<int>(i), items[i], rowH);
                ImGui::Dummy({0.f, 6.f * k});
            }
        }
        ImGui::EndChild();
        ImGui::Dummy({0.f, 10.f * k});
        if (!items.empty()) drawMenuRow(static_cast<int>(items.size() - 1), items.back(), 40.f);
    } else if (screen_ == Screen::Credits) {
        drawHeader("Créditos", nullptr);
        const float bodyH = ImGui::GetContentRegionAvail().y - 68.f * k;
        if (ImGui::BeginChild("##texto_creditos", {columnW, bodyH}, ImGuiChildFlags_None)) {
            if (scrollDelta_ != 0.f) {
                ImGui::SetScrollY(std::max(0.f, ImGui::GetScrollY() + scrollDelta_));
                scrollDelta_ = 0.f;
            }
            if (spec_ && !spec_->credits.empty())
                ImGui::TextWrapped("%s", spec_->credits.c_str());
        }
        ImGui::EndChild();
        ImGui::Dummy({0.f, 10.f * k});
        if (!items.empty()) drawMenuRow(0, items[0], 40.f);
    } else if (screen_ == Screen::Pause) {
        ImGui::Dummy({columnW, columnH * 0.14f});
        drawHeader("Pausa", nullptr);
        for (std::size_t i = 0; i < items.size(); ++i)
            drawMenuRow(static_cast<int>(i), items[i], 39.f);
        if (!notice_.empty()) {
            ImGui::Dummy({0.f, 12.f * k});
            ImGui::PushTextWrapPos(columnW);
            ImGui::TextColored(toneAmber, "%s", notice_.c_str());
            ImGui::PopTextWrapPos();
        }
    } else if (screen_ == Screen::Confirm) {
        ImGui::Dummy({columnW, columnH * 0.14f});
        const char* prompt = confirmTarget_ == ConfirmTarget::Load
            ? "O progresso desde o último salvamento será perdido."
            : confirmTarget_ == ConfirmTarget::ReturnTitle
                ? "Há progresso não salvo. Deseja voltar ao título?"
                : "Há progresso não salvo. Deseja sair do jogo?";
        drawHeader(confirmTarget_ == ConfirmTarget::Load ? "Retomar partida salva?" : "Confirmar", prompt);
        for (std::size_t i = 0; i < items.size(); ++i) {
            drawMenuRow(static_cast<int>(i), items[i], 42.f);
            ImGui::Dummy({0.f, 4.f * k});
        }
    } else if (screen_ == Screen::Options) {
        drawHeader("Configurações", "SISTEMA / PREFERÊNCIAS");
        const float tabH = 36.f * k;

        // Barra horizontal de abas (índices 0..3 em buildItems).
        const float tabW = (columnW - 18.f * k) * 0.25f;
        for (int t = 0; t < 4 && t < static_cast<int>(items.size()); ++t) {
            if (t > 0) ImGui::SameLine(0.f, 6.f * k);
            const auto& item = items[static_cast<std::size_t>(t)];
            const bool selected = static_cast<int>(tab_) == t;
            const bool focused = focus_ == t;
            const ImVec2 start = ImGui::GetCursorScreenPos();
            ImGui::PushID(item.id.c_str());
            ImGui::InvisibleButton("##tab", {tabW, tabH});
            const bool hovered = ImGui::IsItemHovered();
            const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            ImGui::PopID();
            if (hovered && focus_ != t) { focus_ = t; playMove(); }
            ImDrawList* list = ImGui::GetWindowDrawList();
            if (selected || focused)
                list->AddRectFilled(start, {start.x + tabW, start.y + tabH}, colorFocusBg, 2.f);
            else if (hovered)
                list->AddRectFilled(start, {start.x + tabW, start.y + tabH}, colorHoverBg, 2.f);
            if (selected)
                list->AddRectFilled({start.x, start.y + tabH - 3.f * k}, {start.x + tabW, start.y + tabH}, colorAmberBar);
            const ImVec2 labelSize = ImGui::CalcTextSize(item.text.c_str());
            list->AddText({start.x + (tabW - labelSize.x) * 0.5f, start.y + (tabH - labelSize.y) * 0.5f},
                          (selected || focused) ? ImGui::GetColorU32(toneAmber) : ImGui::GetColorU32(toneInk),
                          item.text.c_str());
            if (clicked) activate(item.id, settings, caps);
        }
        ImGui::Dummy({0.f, 12.f * k});

        const float bodyH = ImGui::GetContentRegionAvail().y - 116.f * k;
        if (ImGui::BeginChild("##opcoes_conteudo", {columnW, bodyH}, ImGuiChildFlags_None)) {
            const float fullWidth = ImGui::GetContentRegionAvail().x;
            const float avail = (fullWidth - 36.f*k)*.5f;
            const float controlW = 160.f * k;
            const ImVec2 bodyStart = ImGui::GetCursorScreenPos();
            const std::size_t count = items.size() - 6;
            const std::size_t split = (count + 1) / 2;
            float leftBottom = bodyStart.y;
            for (std::size_t i = 4; i + 2 < items.size(); ++i) {
                if (i == 4 + split) {
                    leftBottom = ImGui::GetCursorScreenPos().y;
                    ImGui::SetCursorScreenPos({bodyStart.x+avail+36.f*k, bodyStart.y});
                }
                const auto& item = items[i];
                const int idx = static_cast<int>(i);
                const bool focused = idx == focus_;
                const ImVec2 rowStart{bodyStart.x + (i >= 4 + split ? avail + 36.f*k : 0.f),
                                      ImGui::GetCursorScreenPos().y};
                ImGui::SetCursorScreenPos(rowStart);
                const float wrap = avail - controlW - 34.f*k;
                const float rowH = item.detail.empty() ? 38.f*k :
                    38.f*k + ImGui::CalcTextSize(item.detail.c_str(),nullptr,false,wrap).y;
                ImDrawList* list = ImGui::GetWindowDrawList();
                if (focused && item.active) {
                    list->AddRectFilled(rowStart, {rowStart.x + avail, rowStart.y + rowH}, colorFocusBg, 2.f);
                    list->AddRectFilled(rowStart, {rowStart.x + 3.f * k, rowStart.y + rowH}, colorAmberBar);
                }
                if (focusPending_ && focused) {
                    ImGui::SetScrollHereY(0.5f);
                    focusPending_ = false;
                }
                ImGui::PushID(item.id.c_str());
                ImGui::SetCursorScreenPos({rowStart.x + 14.f * k, rowStart.y + 8.f * k});
                ImGui::TextColored(!item.active ? toneDim : focused ? toneAmber : toneInk, "%s", item.text.c_str());
                if (!item.detail.empty()) {
                    ImGui::SetCursorScreenPos({rowStart.x + 14.f * k, rowStart.y + 31.f * k});
                    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
                    ImGui::TextColored(toneMuted, "%s", item.detail.c_str());
                    ImGui::PopTextWrapPos();
                }

                ImGui::SetCursorScreenPos({rowStart.x + avail - controlW - 8.f * k, rowStart.y + 6.f * k});
                ImGui::SetNextItemWidth(controlW);
                ImGui::BeginDisabled(!item.active);
                if (item.id == "video.fullscreen") {
                    bool v = settings.fullscreen;
                    if (ImGui::Checkbox("##v", &v)) { settings.fullscreen = v; emit({MenuAction::Kind::SettingsChanged}); }
                } else if (item.id == "video.vsync") {
                    bool v = settings.vsync;
                    if (ImGui::Checkbox("##v", &v)) { settings.vsync = v; emit({MenuAction::Kind::SettingsChanged}); }
                } else if (item.id == "video.rays") {
                    bool v = settings.rays && caps.raysReason.empty();
                    if (ImGui::Checkbox("##v", &v)) { settings.rays = v; emit({MenuAction::Kind::SettingsChanged}); }
                } else if (item.id == "video.fps_limit") {
                    static constexpr const char* labels[] = {
                        "Sem limite", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "200 FPS", "Personalizado"
                    };
                    const auto it = std::ranges::find(fpsPresets, settings.fpsLimit);
                    int choice = it == fpsPresets.end() ? 6 : static_cast<int>(it - fpsPresets.begin());
                    if (ImGui::Combo("##v", &choice, labels, IM_ARRAYSIZE(labels))) {
                        settings.fpsLimit = choice < 6 ? fpsPresets[static_cast<std::size_t>(choice)]
                                                       : (settings.fpsLimit > 0 ? settings.fpsLimit : 165);
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "video.dlss") {
                    int mode = static_cast<int>(settings.dlss);
                    if (ImGui::Combo("##v", &mode, upscaleNames.data(), static_cast<int>(upscaleNames.size()))) {
                        settings.dlss = static_cast<Upscale>(mode);
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "video.brightness") {
                    float v = settings.brightness;
                    if (ImGui::SliderFloat("##v", &v, 0.15f, 3.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.brightness = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "audio.master") {
                    int v = settings.masterVolume;
                    if (ImGui::SliderInt("##v", &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.masterVolume = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "audio.voice") {
                    int v = settings.voiceVolume;
                    if (ImGui::SliderInt("##v", &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.voiceVolume = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "audio.effects") {
                    int v = settings.effectsVolume;
                    if (ImGui::SliderInt("##v", &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.effectsVolume = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "audio.ambient") {
                    int v = settings.ambientVolume;
                    if (ImGui::SliderInt("##v", &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.ambientVolume = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "controls.mouse_sensitivity") {
                    float v = settings.mouseSensitivity;
                    if (ImGui::SliderFloat("##v", &v, 0.2f, 3.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.mouseSensitivity = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "controls.pad_sensitivity") {
                    float v = settings.padSensitivity;
                    if (ImGui::SliderFloat("##v", &v, 0.2f, 3.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.padSensitivity = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (const auto* option = vehicleAxis(item.id)) {
                    int value = option->value(settings.vehicleAxes);
                    const auto names = option->names();
                    if (ImGui::Combo("##v",&value,names.data(),int(names.size()))) {
                        option->assign(settings.vehicleAxes,value);
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "controls.vehicle_steer_invert") {
                    if (ImGui::Checkbox("##v",&settings.vehicleAxes.invertSteer)) emit({MenuAction::Kind::SettingsChanged});
                } else if (item.id == "controls.vehicle_sway") {
                    float v = settings.vehicleSway;
                    if (ImGui::SliderFloat("##v", &v, 0.0f, 1.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
                        settings.vehicleSway = v;
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                } else if (item.id == "controls.invert_y") {
                    bool v = settings.invertY;
                    if (ImGui::Checkbox("##v", &v)) { settings.invertY = v; emit({MenuAction::Kind::SettingsChanged}); }
                } else if (item.id == "controls.vibration") {
                    bool v = settings.vibration;
                    if (ImGui::Checkbox("##v", &v)) { settings.vibration = v; emit({MenuAction::Kind::SettingsChanged}); }
                } else if (item.id == "comfort.prompts" || item.id == "comfort.notices" || item.id == "comfort.tutorial") {
                    bool* v = item.id == "comfort.prompts" ? &settings.showPrompts :
                              item.id == "comfort.notices" ? &settings.showNotices : &settings.showTutorial;
                    if (ImGui::Checkbox("##v", v)) emit({MenuAction::Kind::SettingsChanged});
                } else if (item.id == "comfort.subtitle_scale") {
                    static constexpr const char* labels[] = {"100%", "125%", "150%"};
                    const auto it = std::ranges::find(subtitleScales, settings.subtitleScale);
                    int choice = it == subtitleScales.end() ? 0 : static_cast<int>(it - subtitleScales.begin());
                    if (ImGui::Combo("##v", &choice, labels, IM_ARRAYSIZE(labels))) {
                        settings.subtitleScale = subtitleScales[static_cast<std::size_t>(choice)];
                        emit({MenuAction::Kind::SettingsChanged});
                    }
                }
                ImGui::EndDisabled();
                if (ImGui::IsMouseHoveringRect(rowStart, {rowStart.x + avail, rowStart.y + rowH}) && item.active && focus_ != idx) {
                    focus_ = idx;
                }
                ImGui::PopID();
                ImGui::SetCursorScreenPos({rowStart.x, rowStart.y + rowH + 4.f * k});
                ImGui::Dummy({avail, 0.f});
            }

            ImGui::SetCursorScreenPos({bodyStart.x, std::max(leftBottom, ImGui::GetCursorScreenPos().y)});
            if (tab_ == OptionsTab::Controls && !caps.controlsText.empty()) {
                ImGui::Dummy({0.f, 10.f * k});
                ImGui::SeparatorText("Comandos");
                ImGui::TextWrapped("%s", caps.controlsText.c_str());
            }
            if (tab_ == OptionsTab::Video && settings.fpsLimit != 0 && !std::ranges::contains(fpsPresets, settings.fpsLimit)) {
                ImGui::Dummy({0.f, 6.f * k});
                int customFps = settings.fpsLimit;
                ImGui::SetNextItemWidth(controlW);
                if (ImGui::InputInt("FPS personalizado (10 a 1000)", &customFps, 1, 10)) {
                    settings.fpsLimit = std::clamp(customFps, 10, 1000);
                    emit({MenuAction::Kind::SettingsChanged});
                }
            }
            if (tab_ == OptionsTab::Comfort) {
                ImGui::Dummy({0.f, 10.f * k});
                const char* preview = settings.showPrompts ? "E    Examinar rastro" : "Indicações ocultas";
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float fontSize = ImGui::GetFontSize() * (static_cast<float>(settings.subtitleScale) / 100.f);
                draw->AddRectFilled({p.x,p.y},{p.x+avail,p.y+fontSize+35.f*k},theme::graphite);
                draw->AddText(ImGui::GetFont(), 13.f*k, {p.x+12.f*k,p.y+5.f*k},theme::amberInk,"PRÉVIA / INTERFACE");
                draw->AddText(ImGui::GetFont(), fontSize, {p.x+12.f*k,p.y+23.f*k}, ImGui::GetColorU32(toneInk), preview);
                ImGui::Dummy({avail, fontSize + 40.f*k});
            }
        }
        ImGui::EndChild();

        ImGui::Dummy({0.f, 10.f * k});
        if (items.size() >= 2) {
            drawMenuRow(static_cast<int>(items.size() - 2), items[items.size() - 2], 38.f);
            ImGui::Dummy({0.f, 4.f * k});
            drawMenuRow(static_cast<int>(items.size() - 1), items.back(), 38.f);
        }
    }
    finish();
    if (paused || illustratedTitle) {
        const float x = pos.x+marginX, y = pos.y+work.y-(illustratedTitle ? 54.f : 38.f)*k;
        auto* keys = theme::mono ? theme::mono : ImGui::GetFont();
        std::string_view hint = illustratedTitle ? padHint("[Enter] Confirmar","[{A}] Confirmar")
                                                 : padHint("[Esc] Voltar","[{B}] Voltar");
        const auto key = theme::splitKey(hint);
        const float w = theme::measure(keys,15.f*k,key).x+12.f*k;
        if (!key.empty()) {
            bg->AddRect({x,y-3.f*k},{x+w,y+18.f*k},theme::hairline);
            theme::ink(*bg,keys,15.f*k,{x+6.f*k,y},theme::amberInk,key);
        }
        theme::ink(*bg,keys,15.f*k,{x+(key.empty() ? 0.f : w+9.f*k),y},theme::ivoryInk,hint);
    }
}

} // namespace venn
