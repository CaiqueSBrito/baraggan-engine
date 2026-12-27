#include "text_input.hpp"
#include "editor_ui.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <mutex>
#include <optional>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace venn::menu {
namespace {

using Json = nlohmann::json;

struct Options {
    int fd = -1;
    std::string capturePath;
    int width = 1280;
    int height = 720;
};

struct Project {
    std::string id;
    std::string name;
    std::string description;
    std::string folder;
    std::string cover;
    bool favorite = false;
    std::string lastOpened;
    std::string lastOpenedText;
    std::string state; // ok | sumido | invalido
    std::string reason;
    int houses = 0;
    int districts = 0;
    int occurrences = 0;
};

struct TemplateItem {
    std::string id;
    std::string name;
    std::string description;
    std::string cover;
};

struct ErrorInfo {
    std::string field;
    std::string cause;
    std::string fix;
};

struct Preparing {
    std::string name;
    std::string folder;
    std::string stage;
    float progress = -1.f; // < 0 indica progresso indeterminado
};

struct CoverTexture {
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
};

enum class Screen { Projects, New };
enum class Tab { Recent, Favorites };
enum class SortMode { Recent, Name };
enum class DialogKind { None, AddFolder, LocateProject, PickNewBase };

struct DialogResult {
    DialogKind kind = DialogKind::None;
    std::string projectId;
    std::string path;
    bool ready = false;
};

struct DialogRequest {
    DialogKind kind = DialogKind::None;
    std::string projectId;
    std::mutex mutex;
    DialogResult result;
};

struct Fonts {
    ImFont *body = nullptr, *title = nullptr, *small = nullptr, *initials = nullptr;
    float uiScale = 1.f;
    float density = 1.f;
};

// ---------------- Utilitários de linha de comando e texto UTF-8 ----------------

bool parsePositiveInt(std::string_view text, int& out) {
    if (text.empty()) return false;
    int value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return false;
    out = value;
    return true;
}

bool parseSize(std::string_view text, int& width, int& height) {
    const auto sep = text.find('x');
    if (sep == std::string_view::npos) return false;
    int w = 0;
    int h = 0;
    if (!parsePositiveInt(text.substr(0, sep), w) || !parsePositiveInt(text.substr(sep + 1), h))
        return false;
    if (w < 320 || h < 240) return false;
    width = w;
    height = h;
    return true;
}

Options parseArgs(int argc, char** argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--fd") {
            if (i + 1 >= argc || !parsePositiveInt(argv[++i], opts.fd) || opts.fd < 0)
                throw std::runtime_error("Uso: umbra-menu --fd N [--capture ARQ.png --size LxA]");
        } else if (arg == "--capture") {
            if (i + 1 >= argc) throw std::runtime_error("--capture exige o caminho do PNG");
            opts.capturePath = argv[++i];
        } else if (arg == "--size") {
            if (i + 1 >= argc || !parseSize(argv[++i], opts.width, opts.height))
                throw std::runtime_error("--size exige LxA com L >= 320 e A >= 240");
        } else {
            throw std::runtime_error(std::string("Argumento desconhecido: ") + std::string(arg));
        }
    }
    if (opts.fd < 0) throw std::runtime_error("Argumento obrigatório ausente: --fd N");
    return opts;
}

std::string trim(std::string_view value) {
    std::size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
    std::size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return std::string(value.substr(start, end - start));
}

bool hasPathSlash(std::string_view value) {
    return value.find('/') != std::string_view::npos || value.find('\\') != std::string_view::npos;
}

std::size_t utf8CharLen(unsigned char lead) {
    if ((lead & 0x80u) == 0) return 1;
    if ((lead & 0xE0u) == 0xC0u) return 2;
    if ((lead & 0xF0u) == 0xE0u) return 3;
    if ((lead & 0xF8u) == 0xF0u) return 4;
    return 1;
}

std::size_t utf8Next(std::string_view s, std::size_t pos) {
    if (pos >= s.size()) return s.size();
    return std::min(s.size(), pos + utf8CharLen(static_cast<unsigned char>(s[pos])));
}

std::size_t utf8Prev(std::string_view s, std::size_t pos) {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) --pos;
    return pos;
}

// Normaliza ASCII e acentos Latin-1 comuns para busca e ordenação sem dependências externas.
char foldLatin1(unsigned char c2) {
    // Bloco U+00C0..U+00FF codificado em UTF-8 como 0xC3 0x80..0xBF.
    switch (c2) {
    case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5:
        return 'a';
    case 0x87: case 0xA7:
        return 'c';
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0xA8: case 0xA9: case 0xAA: case 0xAB:
        return 'e';
    case 0x8C: case 0x8D: case 0x8E: case 0x8F:
    case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        return 'i';
    case 0x91: case 0xB1:
        return 'n';
    case 0x92: case 0x93: case 0x94: case 0x95: case 0x96:
    case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6:
        return 'o';
    case 0x99: case 0x9A: case 0x9B: case 0x9C:
    case 0xB9: case 0xBA: case 0xBB: case 0xBC:
        return 'u';
    case 0x9D: case 0xBD: case 0xBF:
        return 'y';
    default:
        return '\0';
    }
}

std::string foldForSearch(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size();) {
        const auto c1 = static_cast<unsigned char>(input[i]);
        if (c1 == 0xC3 && i + 1 < input.size()) {
            const char folded = foldLatin1(static_cast<unsigned char>(input[i + 1]));
            if (folded != '\0') {
                out.push_back(folded);
                i += 2;
                continue;
            }
        }
        const std::size_t next = utf8Next(input, i);
        if (next - i == 1) out.push_back(static_cast<char>(std::tolower(c1)));
        else out.append(input.substr(i, next - i));
        i = next;
    }
    return out;
}

std::string firstUpperGlyph(std::string_view s, std::size_t pos) {
    if (pos >= s.size()) return {};
    const auto c1 = static_cast<unsigned char>(s[pos]);
    if (c1 == 0xC3 && pos + 1 < s.size()) {
        const char folded = foldLatin1(static_cast<unsigned char>(s[pos + 1]));
        if (folded != '\0') return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(folded))));
    }
    const std::size_t next = utf8Next(s, pos);
    if (next - pos == 1 && std::isalnum(c1))
        return std::string(1, static_cast<char>(std::toupper(c1)));
    return std::string(s.substr(pos, next - pos));
}

bool isWordSep(std::string_view s, std::size_t pos) {
    const auto c = static_cast<unsigned char>(s[pos]);
    return c == ' ' || c == '-' || c == '_' || c == '/' || c == '\\' || c == '.';
}

std::string utf8Initials(std::string_view name) {
    auto isConnector = [](std::string_view word) {
        const std::string f = foldForSearch(word);
        return f == "de" || f == "do" || f == "da" || f == "dos" || f == "das" || f == "e";
    };
    std::vector<std::string_view> words;
    std::size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && isWordSep(name, i)) i = utf8Next(name, i);
        const std::size_t start = i;
        while (i < name.size() && !isWordSep(name, i)) i = utf8Next(name, i);
        if (i > start) words.push_back(name.substr(start, i - start));
    }
    std::string out;
    for (std::size_t w = 0; w < words.size() && out.size() < 4; ++w) {
        if (words.size() > 1 && w > 0 && w + 1 < words.size() && isConnector(words[w])) continue;
        out += firstUpperGlyph(words[w], 0);
        int glyphs = 0;
        for (std::size_t k = 0; k < out.size(); k = utf8Next(out, k)) ++glyphs;
        if (glyphs >= 2) break;
    }
    if (out.empty()) return "?";
    return out;
}

float textWidth(ImFont* font, float size, std::string_view text) {
    if (!font || text.empty()) return 0.f;
    return font->CalcTextSizeA(size, FLT_MAX, 0.f, text.data(), text.data() + text.size()).x;
}

std::string truncateEnd(ImFont* font, float size, std::string_view text, float maxWidth) {
    if (maxWidth <= 0.f || text.empty()) return {};
    if (textWidth(font, size, text) <= maxWidth) return std::string(text);
    const std::string_view ellipsis = "...";
    if (textWidth(font, size, ellipsis) >= maxWidth) return std::string(ellipsis);
    std::size_t end = text.size();
    while (end > 0) {
        end = utf8Prev(text, end);
        std::string candidate(text.substr(0, end));
        candidate += ellipsis;
        if (textWidth(font, size, candidate) <= maxWidth) return candidate;
    }
    return std::string(ellipsis);
}

std::string truncateMiddle(ImFont* font, float size, std::string_view text, float maxWidth) {
    if (maxWidth <= 0.f || text.empty()) return {};
    if (textWidth(font, size, text) <= maxWidth) return std::string(text);
    const std::string_view ellipsis = "...";
    const float ellipsisW = textWidth(font, size, ellipsis);
    if (ellipsisW >= maxWidth) return std::string(ellipsis);

    // Separa os limites UTF-8 para montar prefixo + "..." + sufixo sem quebrar acentos.
    std::vector<std::size_t> bounds;
    bounds.reserve(text.size() + 1);
    for (std::size_t i = 0; i < text.size(); i = utf8Next(text, i)) bounds.push_back(i);
    bounds.push_back(text.size());

    const std::size_t totalGlyphs = bounds.size() - 1;
    // Prioriza manter o nome final da pasta legível (~60% para o fim, ~40% para o início).
    std::size_t lo = 0;
    std::size_t hi = totalGlyphs;
    std::string best = std::string(ellipsis);
    while (lo <= hi) {
        const std::size_t keep = lo + (hi - lo) / 2;
        if (keep >= totalGlyphs) {
            best = std::string(text);
            break;
        }
        const std::size_t head = keep * 2 / 5;
        const std::size_t tail = keep - head;
        std::string candidate;
        candidate.reserve(text.size());
        candidate.append(text.substr(0, bounds[head]));
        candidate.append(ellipsis);
        candidate.append(text.substr(bounds[totalGlyphs - tail]));
        if (textWidth(font, size, candidate) <= maxWidth) {
            best = std::move(candidate);
            lo = keep + 1;
        } else {
            if (keep == 0) break;
            hi = keep - 1;
        }
    }
    return best;
}

std::string urlEncodePath(std::string_view path) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(path.size());
    for (unsigned char c : path) {
        const bool safe = std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/';
        if (safe) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xFu]);
            out.push_back(hex[c & 0xFu]);
        }
    }
    return out;
}

std::string formatCounts(const Project& p) {
    std::string out;
    auto addPart = [&](int value, std::string_view singular, std::string_view plural) {
        if (!out.empty()) out += " \xC2\xB7 ";
        out += std::to_string(value);
        out.push_back(' ');
        out += (value == 1 ? singular : plural);
    };
    addPart(p.houses, "casa", "casas");
    if (p.districts > 0) addPart(p.districts, "bairro", "bairros");
    addPart(p.occurrences, "ocorrência", "ocorrências");
    return out;
}

std::string jsonString(const Json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || !it->is_string()) return {};
    return it->get<std::string>();
}

int jsonInt(const Json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return 0;
    return it->get<int>();
}

bool jsonBool(const Json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_boolean()) return false;
    return it->get<bool>();
}

std::string computeFinalPath(std::string_view baseDir, std::string_view name) {
    const std::string trimmedBase = trim(baseDir);
    const std::string trimmedName = trim(name);
    if (trimmedBase.empty()) return {};
    if (trimmedName.empty() || hasPathSlash(trimmedName)) return trimmedBase;
    return (std::filesystem::path(trimmedBase) / trimmedName).lexically_normal().string();
}

// ---------------- Canal JSON não bloqueante ----------------

class PipeClient {
public:
    explicit PipeClient(int fd) : fd_(fd) {
        const int flags = ::fcntl(fd_, F_GETFL, 0);
        if (flags >= 0) ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK);
    }

    void send(const Json& request) {
        writeBuf_ += request.dump();
        writeBuf_.push_back('\n');
        ++pending_;
        flushWrite();
    }

    bool waiting() const { return pending_ > 0; }
    bool closed() const { return closed_; }
    const std::string& ioError() const { return ioError_; }

    // Drena escrita/leitura e retorna todas as respostas completas recebidas.
    std::vector<Json> pollMessages(int timeoutMs) {
        std::vector<Json> out;
        if (closed_) return out;
        struct pollfd pfd{};
        pfd.fd = fd_;
        pfd.events = static_cast<short>(POLLIN | (!writeBuf_.empty() ? POLLOUT : 0));
        int rc = 0;
        do {
            rc = ::poll(&pfd, 1, timeoutMs);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0) {
            ioError_ = "Falha ao aguardar resposta do servidor.";
            closed_ = true;
            return out;
        }
        if (pfd.revents & POLLOUT) flushWrite();
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            readAvailable();
            while (true) {
                const auto nl = readBuf_.find('\n');
                if (nl == std::string::npos) break;
                const std::string line = readBuf_.substr(0, nl);
                readBuf_.erase(0, nl + 1);
                if (trim(line).empty()) continue;
                try {
                    out.push_back(Json::parse(line));
                    if (pending_ > 0) --pending_;
                } catch (const std::exception&) {
                    ioError_ = "Resposta inválida recebida do servidor.";
                }
            }
            if ((pfd.revents & (POLLHUP | POLLERR)) && out.empty()) closed_ = true;
        }
        return out;
    }

private:
    void flushWrite() {
        while (!writeBuf_.empty()) {
            const ssize_t n = ::write(fd_, writeBuf_.data(), writeBuf_.size());
            if (n > 0) {
                writeBuf_.erase(0, static_cast<std::size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                return;
            } else {
                ioError_ = "Conexão encerrada ao enviar pedido.";
                closed_ = true;
                return;
            }
        }
    }

    void readAvailable() {
        char chunk[4096];
        while (true) {
            const ssize_t n = ::read(fd_, chunk, sizeof(chunk));
            if (n > 0) {
                readBuf_.append(chunk, static_cast<std::size_t>(n));
            } else if (n == 0) {
                closed_ = true;
                return;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            } else {
                ioError_ = "Conexão encerrada ao ler resposta.";
                closed_ = true;
                return;
            }
        }
    }

    int fd_ = -1;
    std::string writeBuf_;
    std::string readBuf_;
    int pending_ = 0;
    bool closed_ = false;
    std::string ioError_;
};

// ---------------- Estado e recursos do menu ----------------

std::string brandFile(const char* name) {
    const char* base = SDL_GetBasePath();
    return (std::filesystem::path(base ? base : ".") / "../assets/Marca" / name).string();
}

// O manual que acompanha a engine; vazio quando não está ao lado desta instalação.
std::string manualFile() {
    const char* base = SDL_GetBasePath();
    std::error_code failure;
    const auto file = std::filesystem::weakly_canonical(std::filesystem::path(base ? base : ".") / "../../VIGILIA_Engine.md", failure);
    return !failure && std::filesystem::exists(file, failure) ? file.string() : std::string{};
}

struct MenuApp {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    PipeClient client;
    Fonts fonts;
    bool captureMode = false;
    bool shouldExit = false;
    bool firstStateReceived = false;

    Screen screen = Screen::Projects;
    SortMode sortMode = SortMode::Recent;
    Tab tab = Tab::Recent;
    bool openLast = false;

    std::vector<Project> projects;
    std::vector<TemplateItem> templates;
    std::unordered_set<std::string> knownProjectIds;
    std::optional<ErrorInfo> error;
    std::optional<Preparing> preparing;

    std::string search;
    std::string selectedId;
    std::string selectedTemplateId;
    std::string newName;
    std::string newBaseDir;
    std::string pendingForgetId;
    std::string pendingForgetName;
    std::string lastNotice;

    bool focusSearch = false;
    bool focusNewName = false;
    bool openForgetModal = false;
    bool openAbout = false;
    const std::string art = brandFile("eclipse.png"); // Ilustração da identidade.
    bool waitingForOpen = false;
    bool dialogInFlight = false;

    std::unordered_map<std::string, CoverTexture> covers;
    DialogRequest dialogReq;

    MenuApp(SDL_Window* win, SDL_Renderer* ren, int fd, bool capture)
        : window(win), renderer(ren), client(fd), captureMode(capture) {}

    ~MenuApp() { clearCovers(); }

    float px(float value) const { return std::round(value * fonts.uiScale); }
    bool busy() const { return client.waiting() || preparing.has_value(); }

    void clearCovers() {
        for (auto& [path, tex] : covers) {
            if (tex.texture) SDL_DestroyTexture(tex.texture);
        }
        covers.clear();
    }

    CoverTexture getCover(const std::string& path) {
        if (path.empty()) return {};
        auto it = covers.find(path);
        if (it != covers.end()) return it->second;
        CoverTexture entry{};
        SDL_Surface* surface = SDL_LoadPNG(path.c_str());
        if (surface) {
            SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer, surface);
            if (tex) {
                SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
                entry.texture = tex;
                entry.width = surface->w;
                entry.height = surface->h;
            }
            SDL_DestroySurface(surface);
        }
        covers.emplace(path, entry);
        return entry;
    }

    void pruneCovers() {
        std::unordered_set<std::string> active{art};
        for (const auto& p : projects) {
            if (!p.cover.empty()) active.insert(p.cover);
        }
        for (const auto& t : templates) {
            if (!t.cover.empty()) active.insert(t.cover);
        }
        for (auto it = covers.begin(); it != covers.end();) {
            if (!active.contains(it->first)) {
                if (it->second.texture) SDL_DestroyTexture(it->second.texture);
                it = covers.erase(it);
            } else {
                ++it;
            }
        }
    }

    void applyResponse(const Json& msg) {
        if (const std::string opened = jsonString(msg, "aberto"); !opened.empty()) {
            shouldExit = true;
            return;
        }
        if (const auto it = msg.find("preparando"); it != msg.end() && it->is_object()) {
            Preparing p;
            p.name = jsonString(*it, "nome");
            p.folder = jsonString(*it, "pasta");
            p.stage = jsonString(*it, "etapa");
            if (const auto prog = it->find("progresso"); prog != it->end() && prog->is_number())
                p.progress = std::clamp(prog->get<float>(), 0.f, 1.f);
            else
                p.progress = -1.f;
            preparing = std::move(p);
            error.reset();
            return;
        }
        preparing.reset();
        waitingForOpen = false;

        const std::unordered_set<std::string> prevIds = knownProjectIds;
        std::vector<Project> nextProjects;
        if (const auto it = msg.find("projetos"); it != msg.end() && it->is_array()) {
            nextProjects.reserve(it->size());
            for (const auto& item : *it) {
                if (!item.is_object()) continue;
                Project p;
                p.id = jsonString(item, "id");
                p.name = jsonString(item, "nome");
                p.description = jsonString(item, "descricao");
                p.folder = jsonString(item, "pasta");
                p.cover = jsonString(item, "capa");
                p.favorite = jsonBool(item, "favorito");
                p.lastOpened = jsonString(item, "ultima_abertura");
                p.lastOpenedText = jsonString(item, "ultima_abertura_texto");
                if (p.lastOpenedText.empty()) p.lastOpenedText = p.lastOpened.empty() ? "Nunca aberto" : p.lastOpened;
                p.state = jsonString(item, "estado");
                if (p.state.empty()) p.state = "ok";
                p.reason = jsonString(item, "motivo");
                p.houses = jsonInt(item, "casas");
                p.districts = jsonInt(item, "bairros");
                p.occurrences = jsonInt(item, "ocorrencias");
                nextProjects.push_back(std::move(p));
            }
        }

        std::vector<TemplateItem> nextTemplates;
        if (const auto it = msg.find("modelos"); it != msg.end() && it->is_array()) {
            nextTemplates.reserve(it->size());
            for (const auto& item : *it) {
                if (!item.is_object()) continue;
                TemplateItem t;
                t.id = jsonString(item, "id");
                t.name = jsonString(item, "nome");
                t.description = jsonString(item, "descricao");
                t.cover = jsonString(item, "capa");
                nextTemplates.push_back(std::move(t));
            }
        }

        if (const auto it = msg.find("preferencias"); it != msg.end() && it->is_object())
            openLast = jsonBool(*it, "abrir_ultimo");

        error.reset();
        if (const auto it = msg.find("erro"); it != msg.end() && it->is_object()) {
            ErrorInfo info;
            info.field = jsonString(*it, "campo");
            info.cause = jsonString(*it, "causa");
            info.fix = jsonString(*it, "correcao");
            if (!info.cause.empty() || !info.fix.empty()) error = std::move(info);
        }
        if (error.has_value() && error->field == "pacotes" && screen == Screen::New)
            screen = Screen::Projects;

        const bool isFirst = !firstStateReceived;
        if (isFirst) {
            firstStateReceived = true;
            const std::string screenName = jsonString(msg, "tela");
            screen = (screenName == "novo") ? Screen::New : Screen::Projects;
            newBaseDir = jsonString(msg, "pasta_padrao");
            if (screen == Screen::New) focusNewName = true;
        } else if (newBaseDir.empty()) {
            newBaseDir = jsonString(msg, "pasta_padrao");
        }

        projects = std::move(nextProjects);
        templates = std::move(nextTemplates);
        knownProjectIds.clear();
        std::string newlyAddedId;
        bool selectedExists = false;
        for (const auto& p : projects) {
            knownProjectIds.insert(p.id);
            if (!isFirst && !prevIds.contains(p.id) && newlyAddedId.empty()) newlyAddedId = p.id;
            if (p.id == selectedId) selectedExists = true;
        }
        if (!newlyAddedId.empty()) selectedId = newlyAddedId;
        else if (!selectedExists) selectedId.clear();
        if (selectedId.empty()) // Começa no projeto usado por último.
            if (const auto list = filteredProjects(); !list.empty()) selectedId = list.front()->id;

        bool tplExists = false;
        for (const auto& t : templates) {
            if (t.id == selectedTemplateId) tplExists = true;
        }
        if (!tplExists) selectedTemplateId = templates.empty() ? std::string{} : templates.front().id;

        pruneCovers();
    }

    void openFolderDialog(DialogKind kind, std::string projectId = {}) {
        if (dialogInFlight || captureMode) return;
        dialogReq.kind = kind;
        dialogReq.projectId = std::move(projectId);
        dialogInFlight = true;
        const char* defaultLoc = nullptr;
        if (kind == DialogKind::PickNewBase && !newBaseDir.empty()) defaultLoc = newBaseDir.c_str();
        SDL_ShowOpenFolderDialog(
            [](void* userdata, const char* const* filelist, int) {
                auto* req = static_cast<DialogRequest*>(userdata);
                std::lock_guard<std::mutex> lock(req->mutex);
                req->result.kind = req->kind;
                req->result.projectId = req->projectId;
                req->result.path = (filelist && filelist[0]) ? std::string(filelist[0]) : std::string{};
                req->result.ready = true;
            },
            &dialogReq, window, defaultLoc, false);
    }

    void consumeDialogResult() {
        DialogResult res;
        {
            std::lock_guard<std::mutex> lock(dialogReq.mutex);
            if (!dialogReq.result.ready) return;
            res = std::move(dialogReq.result);
            dialogReq.result = {};
        }
        dialogInFlight = false;
        if (res.path.empty()) return;
        if (res.kind == DialogKind::AddFolder) {
            client.send({{"op", "adicionar"}, {"pasta", res.path}});
        } else if (res.kind == DialogKind::LocateProject) {
            client.send({{"op", "localizar"}, {"id", res.projectId}, {"pasta", res.path}});
        } else if (res.kind == DialogKind::PickNewBase) {
            newBaseDir = res.path;
            if (error && error->field == "pasta") error.reset();
        }
    }

    void goToNewScreen() {
        screen = Screen::New;
        error.reset();
        focusNewName = true;
    }

    void submitCreate() {
        if (busy()) return;
        client.send({
            {"op", "criar"},
            {"nome", newName},
            {"pasta", trim(newBaseDir)},
            {"modelo", selectedTemplateId},
        });
    }

    std::vector<const Project*> filteredProjects() const {
        const std::string needle = foldForSearch(trim(search));
        std::vector<const Project*> list;
        list.reserve(projects.size());
        for (const auto& p : projects) {
            if (tab == Tab::Favorites && !p.favorite) continue;
            if (!needle.empty()) {
                const bool match = foldForSearch(p.name).find(needle) != std::string::npos ||
                                   foldForSearch(p.description).find(needle) != std::string::npos ||
                                   foldForSearch(p.folder).find(needle) != std::string::npos;
                if (!match) continue;
            }
            list.push_back(&p);
        }
        std::stable_sort(list.begin(), list.end(), [this](const Project* a, const Project* b) {
            if (sortMode == SortMode::Recent) {
                const bool aHas = !a->lastOpened.empty();
                const bool bHas = !b->lastOpened.empty();
                if (aHas != bHas) return aHas;
                if (aHas && a->lastOpened != b->lastOpened) return a->lastOpened > b->lastOpened;
            }
            const std::string fa = foldForSearch(a->name);
            const std::string fb = foldForSearch(b->name);
            if (fa != fb) return fa < fb;
            return a->id < b->id;
        });
        return list;
    }
};

// ---------------- Fontes e escala ----------------

bool loadFonts(MenuApp& app, float uiScale, float density) {
    uiScale = std::clamp(uiScale, 1.f, 3.f);
    density = std::max(1.f, density);
    auto& io = ImGui::GetIO();
    io.Fonts->Clear();
    const float factor = uiScale * density;
    ui::type = {skin::load("IBMPlexSans-Regular.ttf", 15.f * factor, true), skin::load("IBMPlexSans-SemiBold.ttf", 15.f * factor, true),
                skin::load("IBMPlexMono-Regular.ttf", 13.f * factor), skin::symbol(52.f * factor),
                skin::load("Oxanium-Bold.ttf", 44.f * factor)};
    app.fonts.body = ui::type.text;
    app.fonts.title = skin::load("IBMPlexSans-SemiBold.ttf", 27.f * factor);
    app.fonts.small = skin::load("IBMPlexSans-Regular.ttf", 13.f * factor, true);
    app.fonts.initials = app.fonts.title;
    app.fonts.uiScale = uiScale;
    app.fonts.density = density;
    io.FontDefault = app.fonts.body;
    io.FontGlobalScale = 1.f / density;
    skin::apply(ImGui::GetStyle(), uiScale);
    return io.Fonts->Build();
}

// ---------------- Componentes de desenho ----------------

ImU32 toU32(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

// Texto numa linha, cortado na largura; o texto inteiro aparece na dica.
void cutText(MenuApp& app, ImFont* font, float size, ImVec2 at, float width, const ImVec4& color, const std::string& text, bool middle = false) {
    const float real = app.px(size);
    const auto shown = middle ? truncateMiddle(font, real, text, width) : truncateEnd(font, real, text, width);
    ImGui::GetWindowDrawList()->AddText(font, real, at, toU32(color), shown.c_str());
    if (shown != text && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(at, {at.x + width, at.y + real * 1.3f}))
        ImGui::SetTooltip("%s", text.c_str());
}

void drawCoverBox(ImDrawList* draw, MenuApp& app, const std::string& coverPath, const std::string& title,
                  const ImVec2& min, const ImVec2& max, float rounding, bool muted = false) {
    const CoverTexture cover = app.getCover(coverPath);
    if (cover.texture && cover.width > 0 && cover.height > 0) {
        const float boxW = std::max(1.f, max.x - min.x);
        const float boxH = std::max(1.f, max.y - min.y);
        const float boxAspect = boxW / boxH;
        const float imgAspect = static_cast<float>(cover.width) / static_cast<float>(cover.height);
        ImVec2 uv0{0.f, 0.f};
        ImVec2 uv1{1.f, 1.f};
        if (imgAspect > boxAspect) {
            const float keep = boxAspect / imgAspect;
            uv0.x = (1.f - keep) * 0.5f;
            uv1.x = uv0.x + keep;
        } else {
            const float keep = imgAspect / boxAspect;
            uv0.y = (1.f - keep) * 0.5f;
            uv1.y = uv0.y + keep;
        }
        draw->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(cover.texture)),
                              min, max, uv0, uv1, muted ? IM_COL32(150, 150, 155, 255) : IM_COL32_WHITE,
                              rounding);
    } else {
        draw->AddRectFilled(min, max, toU32(skin::field), rounding);
        const std::string initials = utf8Initials(title);
        const float initSize = std::min(app.px(27.f), (max.y - min.y) * .5f);
        const ImVec2 tsz = app.fonts.initials->CalcTextSizeA(initSize, FLT_MAX, 0.f, initials.c_str());
        const ImVec2 pos{std::round(min.x + (max.x - min.x - tsz.x) * 0.5f),
                         std::round(min.y + (max.y - min.y - tsz.y) * 0.5f)};
        draw->AddText(app.fonts.initials, initSize, pos, toU32(skin::soft), initials.c_str());
    }
}

void drawErrorBanner(MenuApp& app, const ErrorInfo& err, bool dismissible, float width) {
    const float pad = app.px(12.f);
    const float fontSize = app.px(14.f);
    std::string message = err.cause;
    if (!err.fix.empty()) {
        if (!message.empty() && message.back() != '.') message.push_back('.');
        if (!message.empty()) message.push_back(' ');
        message += err.fix;
    }
    const float btnW = dismissible ? app.px(78.f) : 0.f;
    const float textW = std::max(app.px(120.f), width - pad * 2.f - (dismissible ? btnW + app.px(12.f) : 0.f));
    const ImVec2 textSz = app.fonts.body->CalcTextSizeA(fontSize, FLT_MAX, textW, message.c_str());
    const float minH = dismissible ? app.px(32.f) + pad * 1.4f : app.px(20.f) + pad * 1.4f;
    const float bannerH = std::max(minH, textSz.y + pad * 1.4f);

    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max{min.x + width, min.y + bannerH};
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, toU32(skin::rgb(0x33211f)), app.px(5.f));
    draw->AddRectFilled(min, {min.x + app.px(3.f), max.y}, toU32(skin::error), app.px(2.f));
    draw->AddRect(min, max, toU32({skin::error.x, skin::error.y, skin::error.z, 0.45f}), app.px(5.f), 0, 1.f);
    draw->AddText(app.fonts.body, fontSize, {min.x + pad, min.y + (bannerH - textSz.y) * 0.5f},
                  toU32(skin::error), message.c_str(), nullptr, textW);

    if (dismissible) {
        ImGui::SetCursorScreenPos({max.x - btnW - app.px(8.f), min.y + (bannerH - app.px(32.f)) * 0.5f});
        ImGui::PushStyleColor(ImGuiCol_Button, skin::button);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, skin::hover);
        ImGui::PushStyleColor(ImGuiCol_Text, skin::text);
        if (ImGui::Button("Fechar##err_close", {btnW, app.px(32.f)})) app.error.reset();
        ImGui::PopStyleColor(3);
    }
    ImGui::SetCursorScreenPos({min.x, max.y + app.px(12.f)});
}

// ---------------- Identidade e faixa lateral ----------------

constexpr ImVec4 night = skin::rgb(0x051516), ground = skin::rgb(0x1a1f23);

// A ilustração, na largura dada, com as bordas fundidas no fundo escuro.
void drawArt(MenuApp& app, ImDrawList* draw, ImVec2 at, float width, ImVec2 low, ImVec2 high, bool sideways) {
    const auto image = app.getCover(app.art);
    if (!image.texture || image.width <= 0) return;
    const float height = width * float(image.height) / float(image.width);
    // Só a parte à vista, para as faixas de sombra começarem na borda dela.
    const ImVec2 from{std::max(at.x, low.x), std::max(at.y, low.y)}, to{std::min(at.x + width, high.x), std::min(at.y + height, high.y)};
    if (from.x >= to.x || from.y >= to.y) return;
    // Em blocos: o desenho por software perde triângulos muito grandes.
    constexpr int blocks = 6;
    const auto part = [&](int i, float first, float last) { return std::round(first + (last - first) * float(i) / blocks); };
    const auto texture = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(image.texture));
    for (int row = 0; row < blocks; ++row) for (int column = 0; column < blocks; ++column) {
        const ImVec2 a{part(column, from.x, to.x), part(row, from.y, to.y)}, b{part(column + 1, from.x, to.x), part(row + 1, from.y, to.y)};
        draw->AddImage(texture, a, b, {(a.x - at.x) / width, (a.y - at.y) / height}, {(b.x - at.x) / width, (b.y - at.y) / height});
    }
    const ImU32 full = toU32(night), none = toU32({night.x, night.y, night.z, 0.f});
    const float reach = (to.y - from.y) * .3f;
    draw->AddRectFilledMultiColor(from, {to.x, from.y + reach}, full, full, none, none);
    draw->AddRectFilledMultiColor({from.x, to.y - reach}, to, none, none, full, full);
    if (sideways) draw->AddRectFilledMultiColor(from, {from.x + (to.x - from.x) * .45f, to.y}, full, none, none, full);
}

void renderSidebar(MenuApp& app, float sideW) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, night);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
    ImGui::BeginChild("##sidebar", {sideW, 0.f}, ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 low = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), high{low.x + size.x, low.y + size.y};
    const float width = std::max(sideW * 1.42f, size.y * .72f), height = width * .79f;
    drawArt(app, draw, {low.x + (sideW - width) * .45f, low.y + (size.y - height) * .51f}, width, low, high, false);
    const float inset = app.px(28.f);
    ui::signature(*draw, {low.x + inset, low.y + app.px(32.f)}, app.px(30.f));

    // Embaixo: reabrir o último, versão e ajuda.
    const float row = ImGui::GetFrameHeight();
    float y = size.y - app.px(20.f) - row;
    const auto manual = manualFile();
    ImGui::SetCursorPos({inset - app.px(8.f), y});
    if (!manual.empty()) {
        if (ui::choice(ICON_BOOK_OPEN "  Primeiros passos")) SDL_OpenURL(("file://" + urlEncodePath(manual)).c_str());
        ImGui::SameLine(0.f, app.px(4.f));
    }
    if (ui::choice(ICON_INFO "  Sobre a engine")) app.openAbout = true;
    y -= app.px(10.f);
    draw->AddRectFilled({low.x + inset, low.y + y}, {high.x - inset, low.y + y + 1.f}, toU32(skin::rgb(0x1d3b38)));
    y -= row + app.px(8.f);
    ImGui::SetCursorPos({inset, y});
    ImGui::BeginDisabled(app.busy());
    if (ui::checkbox("Reabrir o último", &app.openLast)) app.client.send({{"op", "preferencia"}, {"abrir_ultimo", app.openLast}});
    ImGui::SetItemTooltip("Abre direto no último projeto ao iniciar");
    ImGui::EndDisabled();
    const std::string version = "Versão " VIGILIA_VERSION;
    const float span = textWidth(app.fonts.small, app.px(13.f), version);
    draw->AddText(app.fonts.small, app.px(13.f), {high.x - inset - span, low.y + y + app.px(4.f)}, toU32(skin::soft), version.c_str());
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

// ---------------- Tela de projetos ----------------

void openProject(MenuApp& app, const Project& p) {
    app.selectedId = p.id;
    app.waitingForOpen = true;
    app.client.send({{"op", "abrir"}, {"id", p.id}});
}

void askForget(MenuApp& app, const Project& p) {
    app.pendingForgetId = p.id;
    app.pendingForgetName = p.name;
    app.openForgetModal = true;
}

constexpr float projectRowHeight = 68.f;

void drawProjectRow(MenuApp& app, const Project& p, float width) {
    ImGui::PushID(p.id.c_str());
    const bool ok = p.state == "ok", selected = p.id == app.selectedId;
    const ImVec2 min = ImGui::GetCursorScreenPos(), max{min.x + width, min.y + app.px(projectRowHeight)};
    auto* draw = ImGui::GetWindowDrawList();
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##linha", {width, max.y - min.y});
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) app.selectedId = p.id;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ok && !app.busy()) openProject(app, p);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        app.selectedId = p.id;
        ImGui::OpenPopup("##menu");
    }
    if (selected || hovered) draw->AddRectFilled(min, max, toU32(selected ? skin::selection : skin::panel));
    if (selected) draw->AddRectFilled(min, {min.x + app.px(2.f), max.y}, toU32(skin::accent));
    draw->AddRectFilled({min.x, max.y - 1.f}, max, toU32(skin::line));

    const float pad = app.px(10.f), coverH = app.px(48.f), coverW = app.px(82.f);
    const ImVec2 cover{min.x + pad, min.y + (max.y - min.y - coverH) * .5f};
    drawCoverBox(draw, app, p.cover, p.name, cover, {cover.x + coverW, cover.y + coverH}, 0.f, !ok);

    // Da direita para a esquerda: mais, favorito, ação e quando foi aberto.
    const float side = ImGui::GetFrameHeight(), gap = app.px(4.f), top = min.y + (max.y - min.y - side) * .5f;
    float right = max.x - pad - side;
    ImGui::SetCursorScreenPos({right, top});
    if (ui::choice(ICON_ELLIPSIS "##mais", false, {side, 0.f})) {
        app.selectedId = p.id;
        ImGui::OpenPopup("##menu");
    }
    ImGui::BeginDisabled(app.busy());
    right -= side + gap;
    ImGui::SetCursorScreenPos({right, top});
    if (ui::choice("##favorito", false, {side, 0.f})) app.client.send({{"op", "favorito"}, {"id", p.id}, {"valor", !p.favorite}});
    ImGui::SetItemTooltip("%s", p.favorite ? "Tirar dos favoritos" : "Pôr nos favoritos");
    draw->AddText({right + (side - ImGui::CalcTextSize(ICON_STAR).x) * .5f, top + ImGui::GetStyle().FramePadding.y},
                  toU32(p.favorite ? skin::notice : skin::rgb(0x5a656d)), ICON_STAR);
    const float actionW = app.px(118.f);
    right -= actionW + app.px(10.f);
    ImGui::SetCursorScreenPos({right, top});
    if (!ok) {
        if (ImGui::Button(ICON_FOLDER_SEARCH "  Localizar", {actionW, 0.f})) app.openFolderDialog(DialogKind::LocateProject, p.id);
    } else if (selected ? ui::primary(ICON_ARROW_RIGHT "  Continuar", {actionW, 0.f}) : ImGui::Button(ICON_ARROW_UP_RIGHT "  Abrir", {actionW, 0.f})) {
        openProject(app, p);
    }
    ImGui::EndDisabled();
    const float whenW = app.px(150.f), textX = cover.x + coverW + app.px(12.f);
    if (right - whenW - textX > app.px(170.f)) {
        right -= whenW;
        cutText(app, app.fonts.small, 13.f, {right, min.y + (max.y - min.y - app.px(16.f)) * .5f}, whenW - app.px(12.f), skin::soft, p.lastOpenedText);
    }
    const float space = right - textX - app.px(12.f);
    cutText(app, ui::type.bold, 15.f, {textX, min.y + app.px(14.f)}, space, ok ? selected ? skin::chosen : skin::text : skin::soft, p.name);
    const std::string reason = !p.reason.empty() ? p.reason : p.state == "sumido" ? "Pasta não encontrada" : "Projeto incompatível";
    cutText(app, app.fonts.small, 13.f, {textX, min.y + app.px(36.f)}, space, ok ? skin::soft : skin::notice, ok ? formatCounts(p) : reason);

    if (ImGui::BeginPopup("##menu")) {
        ImGui::BeginDisabled(app.busy());
        if (ok) {
            if (ImGui::MenuItem(ICON_ARROW_RIGHT "  Abrir")) openProject(app, p);
            if (ImGui::MenuItem(ICON_FOLDER_OPEN "  Mostrar na pasta")) SDL_OpenURL(("file://" + urlEncodePath(p.folder)).c_str());
        } else if (ImGui::MenuItem(ICON_FOLDER_SEARCH "  Localizar...")) app.openFolderDialog(DialogKind::LocateProject, p.id);
        if (ImGui::MenuItem(p.favorite ? ICON_STAR "  Tirar dos favoritos" : ICON_STAR "  Pôr nos favoritos"))
            app.client.send({{"op", "favorito"}, {"id", p.id}, {"valor", !p.favorite}});
        ImGui::Separator();
        if (ImGui::MenuItem(ICON_X "  Tirar da lista...")) askForget(app, p);
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ImGui::SetCursorScreenPos(min);
    ImGui::Dummy({width, max.y - min.y});
    ImGui::PopID();
}

// O projeto escolhido, com a capa inteira, a pasta e o botão de abrir.
void drawPreview(MenuApp& app, const Project& p, float width, float height) {
    const ImVec2 min = ImGui::GetCursorScreenPos(), max{min.x + width, min.y + height};
    auto* draw = ImGui::GetWindowDrawList();
    const bool ok = p.state == "ok";
    drawCoverBox(draw, app, p.cover, p.name, min, max, 0.f, !ok);
    const ImU32 none = IM_COL32(8, 14, 20, 0), shade = IM_COL32(8, 14, 20, 225);
    draw->AddRectFilledMultiColor({min.x, min.y + height * .34f}, max, none, none, shade, shade);
    const float pad = app.px(18.f), button = app.px(118.f), side = ImGui::GetFrameHeight();
    const float space = width - 3 * pad - button;
    cutText(app, app.fonts.title, 20.f, {min.x + pad, max.y - pad - app.px(62.f)}, space, skin::text, p.name);
    if (!p.description.empty()) cutText(app, app.fonts.body, 14.f, {min.x + pad, max.y - pad - app.px(36.f)}, space, skin::soft, p.description);
    cutText(app, app.fonts.small, 13.f, {min.x + pad, max.y - pad - app.px(15.f)}, space, skin::soft, p.folder, true);
    ImGui::SetCursorScreenPos({max.x - pad - button, max.y - pad - side});
    ImGui::BeginDisabled(app.busy());
    if (ok ? ImGui::Button("Abrir projeto", {button, 0.f}) : ImGui::Button("Localizar...", {button, 0.f}))
        ok ? openProject(app, p) : app.openFolderDialog(DialogKind::LocateProject, p.id);
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(min);
    ImGui::Dummy({width, height});
}

// Sem projeto na lista: criar ou abrir, sem passar por uma lista vazia.
void renderFirstProject(MenuApp& app) {
    const float width = std::min(ImGui::GetContentRegionAvail().x, app.px(420.f));
    if (app.error) drawErrorBanner(app, *app.error, true, ImGui::GetContentRegionAvail().x);
    ImGui::Dummy({0.f, std::max(app.px(20.f), ImGui::GetContentRegionAvail().y * .5f - app.px(90.f))});
    ImGui::PushFont(app.fonts.title);
    ImGui::TextUnformatted("Seu primeiro projeto");
    ImGui::PopFont();
    ImGui::Dummy({0.f, app.px(4.f)});
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    ImGui::TextColored(skin::soft, "Comece com uma investigação pronta para jogar ou abra um projeto que já existe no computador.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy({0.f, app.px(6.f)});
    ImGui::BeginDisabled(app.busy());
    if (ui::primary(ICON_PLUS "  Criar projeto")) app.goToNewScreen();
    ImGui::SameLine();
    if (ImGui::Button(ICON_FOLDER_OPEN "  Abrir pasta")) app.openFolderDialog(DialogKind::AddFolder);
    ImGui::EndDisabled();
}

void renderProjectsScreen(MenuApp& app) {
    if (app.projects.empty() && app.firstStateReceived) return renderFirstProject(app);
    const float width = ImGui::GetContentRegionAvail().x, startX = ImGui::GetCursorPosX(), gap = app.px(6.f);
    const auto list = app.filteredProjects();

    ImGui::PushFont(app.fonts.title);
    ImGui::TextUnformatted("Projetos");
    const float titleH = ImGui::GetItemRectSize().y;
    ImGui::PopFont();
    constexpr const char *folder = ICON_FOLDER_OPEN "  Abrir pasta", *fresh = ICON_PLUS "  Novo projeto";
    const float freshW = ui::buttonWidth(fresh) + app.px(8.f), folderW = ui::buttonWidth(folder);
    ImGui::SameLine(startX + width - freshW - folderW - gap);
    const float actionsY = ImGui::GetCursorPosY() + (titleH - ImGui::GetFrameHeight()) * .5f;
    ImGui::SetCursorPosY(actionsY);
    ImGui::BeginDisabled(app.busy());
    if (ui::choice(folder)) app.openFolderDialog(DialogKind::AddFolder);
    ImGui::SetItemTooltip("Ctrl+O");
    ImGui::SameLine(0.f, gap);
    ImGui::SetCursorPosY(actionsY);
    if (ui::primary(fresh, {freshW, 0.f})) app.goToNewScreen();
    ImGui::SetItemTooltip("Ctrl+N");
    ImGui::EndDisabled();
    ImGui::Dummy({0.f, app.px(14.f)});

    // Abas, busca e ordem na mesma linha, sobre o traço da lista.
    const float side = ImGui::GetFrameHeight(), rowY = ImGui::GetCursorScreenPos().y;
    auto* draw = ImGui::GetWindowDrawList();
    for (const auto [tab, name] : {std::pair{Tab::Recent, "Recentes"}, std::pair{Tab::Favorites, "Favoritos"}}) {
        const bool on = app.tab == tab;
        ImGui::PushStyleColor(ImGuiCol_Text, on ? skin::chosen : skin::soft);
        if (ImGui::InvisibleButton(name, {ui::buttonWidth(name) + app.px(6.f), side + app.px(6.f)})) app.tab = tab;
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        draw->AddText({low.x + (high.x - low.x - ImGui::CalcTextSize(name).x) * .5f, low.y + ImGui::GetStyle().FramePadding.y},
                      ImGui::GetColorU32(on || ImGui::IsItemHovered() ? skin::text : skin::soft), name);
        if (on) draw->AddRectFilled({low.x, high.y - app.px(2.f)}, high, toU32(skin::accent));
        ImGui::PopStyleColor();
        ImGui::SameLine(0.f, 0.f);
    }
    const float searchW = std::clamp(width * .36f, app.px(150.f), app.px(230.f));
    ImGui::SameLine(startX + width - searchW - side - gap);
    if (app.focusSearch) {
        ImGui::SetKeyboardFocusHere();
        app.focusSearch = false;
    }
    inputText("##search_projects", ICON_SEARCH "  Buscar projeto", app.search, searchW);
    ImGui::SetItemTooltip("Ctrl+F");
    ImGui::SameLine(0.f, gap);
    if (ui::choice(ICON_ARROW_DOWN_A_Z "##ordem", app.sortMode == SortMode::Name, {side, 0.f}))
        app.sortMode = app.sortMode == SortMode::Name ? SortMode::Recent : SortMode::Name;
    ImGui::SetItemTooltip("%s", app.sortMode == SortMode::Name ? "Em ordem de nome" : "Ordenar por nome");
    const float lineY = rowY + side + app.px(6.f), left = ImGui::GetWindowPos().x + startX;
    draw->AddRectFilled({left, lineY - 1.f}, {left + width, lineY}, toU32(skin::outline));
    ImGui::SetCursorScreenPos({left, lineY});
    if (app.busy()) {
        const float part = width * .22f, at = float(std::fmod(ImGui::GetTime() * .7, 1.)) * (width - part);
        draw->AddRectFilled({left + at, lineY - app.px(2.f)}, {left + at + part, lineY}, toU32(skin::accent));
    }
    if (app.error) {
        ImGui::Dummy({0.f, app.px(8.f)});
        drawErrorBanner(app, *app.error, true, width);
    }

    if (list.empty()) {
        ImGui::Dummy({0.f, app.px(20.f)});
        const bool searching = !trim(app.search).empty();
        ImGui::TextColored(skin::soft, "%s", searching ? ("Nenhum projeto encontrado para \"" + trim(app.search) + "\".").c_str() :
            app.firstStateReceived ? "Nenhum favorito. Marque a estrela de um projeto para achá-lo aqui." : "Lendo os projetos...");
        if (searching && ImGui::Button("Limpar busca")) app.search.clear();
        return;
    }

    // Setas e Enter fora dos campos de texto.
    if (!ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        const auto at = std::ranges::find(list, app.selectedId, [](const Project* p) -> const std::string& { return p->id; });
        const int index = at == list.end() ? -1 : int(at - list.begin()), last = int(list.size()) - 1;
        int next = index;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) next = std::min(index + 1, last);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) next = std::max(index - 1, 0);
        if (next != index) app.selectedId = list[std::size_t(next)]->id;
        else if (index >= 0 && ImGui::IsKeyPressed(ImGuiKey_Enter, false) && !app.busy() && list[std::size_t(index)]->state == "ok")
            openProject(app, *list[std::size_t(index)]);
    }

    // A capa grande só aparece quando sobra altura para pelo menos três linhas.
    const float room = ImGui::GetContentRegionAvail().y, rowH = app.px(projectRowHeight), apart = app.px(24.f);
    const float preview = std::clamp(room * .42f, app.px(150.f), app.px(260.f));
    const auto chosen = std::ranges::find(list, app.selectedId, [](const Project* p) -> const std::string& { return p->id; });
    const bool wide = chosen != list.end() && room - preview - apart >= rowH * float(std::min<std::size_t>(3, list.size()));
    const float listH = std::min(rowH * float(list.size()), wide ? room - preview - apart : room);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 0.f});
    ImGui::BeginChild("##projetos", {width, listH});
    const float rowW = ImGui::GetContentRegionAvail().x;
    for (const auto* p : list) {
        drawProjectRow(app, *p, rowW);
        if (p->id == app.selectedId && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)) &&
            !ImGui::IsItemVisible()) ImGui::SetScrollHereY();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (!wide) return;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::max(0.f, ImGui::GetContentRegionAvail().y - preview));
    drawPreview(app, **chosen, width, preview);
}

// ---------------- Tela Novo projeto ----------------

void drawFieldError(MenuApp& app, const ErrorInfo& err, float maxWidth) {
    std::string msg = err.cause;
    if (!err.fix.empty()) {
        if (!msg.empty() && msg.back() != '.') msg.push_back('.');
        if (!msg.empty()) msg.push_back(' ');
        msg += err.fix;
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + maxWidth);
    ImGui::PushFont(app.fonts.small);
    ImGui::TextColored(skin::error, "%s", msg.c_str());
    ImGui::PopFont();
    ImGui::PopTextWrapPos();
}

void renderNewScreen(MenuApp& app) {
    const float formW = std::min(ImGui::GetContentRegionAvail().x, app.px(820.f)), high = ImGui::GetWindowHeight();
    const bool compact = high < app.px(680.f);
    const float startX = ImGui::GetCursorPosX(), gap = app.px(12.f);
    const auto errorAt = [&](const char* field) { return app.error && app.error->field == field; };

    ImGui::SetCursorPosX(startX - ImGui::GetStyle().FramePadding.x);
    if (ui::choice(ICON_ARROW_LEFT "  Projetos")) {
        app.screen = Screen::Projects;
        app.error.reset();
        return;
    }
    ImGui::PushFont(app.fonts.title);
    ImGui::TextUnformatted("Novo projeto");
    ImGui::PopFont();
    ImGui::TextColored(skin::soft, "Escolha o ponto de partida. Você pode alterar a cena depois.");
    ImGui::Dummy({0.f, app.px(compact ? 4.f : 12.f)});
    ui::title("Modelo inicial");

    const int count = static_cast<int>(app.templates.size());
    if (!ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && count > 1) {
        int index = 0;
        for (int i = 0; i < count; ++i)
            if (app.templates[std::size_t(i)].id == app.selectedTemplateId) index = i;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) index = std::min(index + 1, count - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) index = std::max(index - 1, 0);
        app.selectedTemplateId = app.templates[std::size_t(index)].id;
    }
    // Uma linha com até três modelos; na janela baixa a capa encolhe para o formulário caber sem rolar.
    const int columns = std::clamp(count, 1, 3);
    const float cardW = std::floor((formW - gap * float(columns - 1)) / float(columns));
    const float coverH = std::min(std::round(cardW * 9.f / 16.f), std::max(app.px(76.f), high - app.px(520.f)));
    const float cardH = coverH + app.px(76.f);
    auto* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const auto& item = app.templates[std::size_t(i)];
        const bool selected = item.id == app.selectedTemplateId;
        if (i % columns) ImGui::SameLine(0.f, gap);
        ImGui::PushID(item.id.c_str());
        const ImVec2 min = ImGui::GetCursorScreenPos(), max{min.x + cardW, min.y + cardH};
        if (ImGui::InvisibleButton("##modelo", {cardW, cardH})) {
            app.selectedTemplateId = item.id;
            if (errorAt("modelo")) app.error.reset();
        }
        const bool hovered = ImGui::IsItemHovered();
        draw->AddRectFilled(min, max, toU32(selected ? skin::selection : hovered ? skin::strip : skin::panel));
        drawCoverBox(draw, app, item.cover, item.name, min, {max.x, min.y + coverH}, 0.f);
        const float pad = app.px(10.f), inner = cardW - 2 * pad;
        cutText(app, ui::type.bold, 14.f, {min.x + pad, min.y + coverH + app.px(9.f)}, inner, selected ? skin::chosen : skin::text, item.name);
        const ImVec4 clip{min.x, min.y, max.x, max.y};
        draw->AddText(app.fonts.small, app.px(13.f), {min.x + pad, min.y + coverH + app.px(31.f)}, toU32(skin::soft),
                      item.description.c_str(), nullptr, inner, &clip);
        if (hovered) ImGui::SetItemTooltip("%s", item.description.c_str());
        draw->AddRect(min, max, toU32(selected ? skin::accent : skin::outline), 0.f, 0, selected ? 1.5f : 1.f);
        ImGui::PopID();
    }
    if (errorAt("modelo")) drawFieldError(app, *app.error, formW);
    ImGui::Dummy({0.f, app.px(compact ? 4.f : 12.f)});

    // Campo com rótulo em cima; o erro dele fica embaixo.
    const float padY = app.px(8.f);
    const auto entry = [&](const char* title, const char* field, const char* id, const char* hint, std::string& value, float width) {
        ImGui::TextColored(skin::soft, "%s", title);
        const bool wrong = errorAt(field);
        const std::string before = value;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {app.px(10.f), padY});
        if (wrong) ImGui::PushStyleColor(ImGuiCol_Border, skin::error);
        const bool enter = inputText(id, hint, value, width, ImGuiInputTextFlags_EnterReturnsTrue);
        if (wrong) ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        if (wrong && value != before) app.error.reset();
        return enter;
    };
    if (app.focusNewName) {
        ImGui::SetKeyboardFocusHere();
        app.focusNewName = false;
    }
    bool enter = entry("Nome do projeto", "nome", "##new_name", "Ex.: Casa da Colina", app.newName, formW);
    if (errorAt("nome")) drawFieldError(app, *app.error, formW);
    ImGui::Dummy({0.f, app.px(4.f)});
    const float chooseW = app.px(126.f);
    enter |= entry("Pasta de destino", "pasta", "##new_folder", "Pasta onde o projeto será criado", app.newBaseDir, formW - chooseW - gap);
    ImGui::SameLine(0.f, gap);
    ImGui::BeginDisabled(app.busy());
    if (ImGui::Button("Escolher outra", {chooseW, ImGui::GetFontSize() + 2 * padY})) app.openFolderDialog(DialogKind::PickNewBase);
    ImGui::EndDisabled();
    if (errorAt("pasta")) drawFieldError(app, *app.error, formW);

    const std::string path = computeFinalPath(app.newBaseDir, app.newName);
    const ImVec2 note = ImGui::GetCursorScreenPos();
    const float noteH = app.px(34.f);
    draw->AddRectFilled(note, {note.x + formW, note.y + noteH}, toU32(skin::panel));
    cutText(app, app.fonts.small, 13.f, {note.x + app.px(10.f), note.y + app.px(9.f)}, formW - app.px(20.f), skin::soft,
            path.empty() ? "Escolha uma pasta de destino." : trim(app.newName).empty() ? "Dê um nome ao projeto." : "Será criada a pasta " + path, true);
    ImGui::Dummy({formW, noteH});
    if (app.error && !errorAt("modelo") && !errorAt("nome") && !errorAt("pasta")) drawErrorBanner(app, *app.error, false, formW);
    ImGui::Dummy({0.f, app.px(4.f)});

    constexpr const char *cancel = "Cancelar", *create = ICON_ARROW_RIGHT "  Criar e abrir";
    const float createW = ui::buttonWidth(create) + app.px(16.f), cancelW = ui::buttonWidth(cancel) + app.px(8.f);
    ImGui::SetCursorPosX(startX + formW - createW - cancelW - gap);
    ImGui::BeginDisabled(app.busy());
    if (ui::choice(cancel, false, {cancelW, 0.f})) {
        app.screen = Screen::Projects;
        app.error.reset();
    }
    ImGui::SameLine(0.f, gap);
    if (ui::primary(create, {createW, 0.f}) || enter) app.submitCreate();
    ImGui::EndDisabled();
}

// ---------------- Tela Preparando ----------------

void renderPreparingScreen(MenuApp& app) {
    if (!app.preparing) return;
    const Preparing& p = *app.preparing;
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 low = ImGui::GetWindowPos(), size = ImGui::GetWindowSize(), high{low.x + size.x, low.y + size.y};
    draw->AddRectFilled(low, high, toU32(night));
    const float artW = std::max(size.x * .65f, size.y * 1.27f), artH = artW * .79f;
    drawArt(app, draw, {high.x - artW, low.y + (size.y - artH) * .5f}, artW, low, high, true);
    const float left = low.x + size.x * .08f, width = std::min(size.x * .42f, app.px(520.f));
    ui::signature(*draw, {left, low.y + size.y * .43f}, app.px(size.x < app.px(1100.f) ? 40.f : 52.f));

    float y = high.y - app.px(150.f);
    const bool known = p.progress >= 0.f;
    const std::string percent = known ? std::to_string(int(std::round(p.progress * 100.f))) + " %" : "";
    cutText(app, app.fonts.body, 15.f, {left, y}, width - app.px(60.f), skin::text, "Preparando " + (p.name.empty() ? std::string("o projeto") : p.name));
    draw->AddText(ui::type.text, app.px(15.f), {left + width - textWidth(ui::type.text, app.px(15.f), percent), y}, toU32(skin::accent), percent.c_str());
    y += app.px(28.f);
    draw->AddRectFilled({left, y}, {left + width, y + app.px(2.f)}, toU32(skin::rgb(0x1d3b38)));
    if (known) draw->AddRectFilled({left, y}, {left + width * p.progress, y + app.px(2.f)}, toU32(skin::accent));
    else {
        const float part = width * .28f, at = float(.5 - .5 * std::cos(ImGui::GetTime() * 2.6)) * (width - part);
        draw->AddRectFilled({left + at, y}, {left + at + part, y + app.px(2.f)}, toU32(skin::accent));
    }
    y += app.px(16.f);
    const float button = ui::buttonWidth("Cancelar");
    cutText(app, app.fonts.small, 13.f, {left, y}, width - button - app.px(12.f), skin::soft, p.stage.empty() ? "Verificando os pacotes" : p.stage);
    cutText(app, app.fonts.small, 13.f, {left, y + app.px(22.f)}, width - button - app.px(12.f), skin::dim, p.folder, true);
    ImGui::SetCursorScreenPos({left + width - button, y - app.px(4.f)});
    ImGui::BeginDisabled(app.client.waiting());
    if (ui::choice("Cancelar")) app.client.send({{"op", "cancelar"}});
    ImGui::SetItemTooltip("Nada fica pela metade: os pacotes prontos continuam em .umbra/, dentro do projeto.");
    ImGui::EndDisabled();
}

// ---------------- Quadro completo e atalhos ----------------

void handleShortcuts(MenuApp& app) {
    if (app.preparing.has_value()) return;
    const auto& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) {
        app.goToNewScreen();
    } else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        app.openFolderDialog(DialogKind::AddFolder);
    } else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        app.screen = Screen::Projects;
        app.focusSearch = true;
    } else if (ImGui::IsKeyPressed(ImGuiKey_F5, false) && !app.busy()) {
        app.client.send({{"op", "estado"}});
    } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return;
        if (app.screen == Screen::New) {
            app.screen = Screen::Projects;
            app.error.reset();
        } else if (!app.search.empty()) {
            app.search.clear();
        }
    }
}

void renderForgetModal(MenuApp& app) {
    constexpr const char* window = "Tirar da lista?###tirar";
    if (std::exchange(app.openForgetModal, false)) ImGui::OpenPopup(window);
    const auto& screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x * .5f, screen.y * .5f}, ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize({app.px(430.f), 0.f}, ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {app.px(16.f), app.px(14.f)});
    if (ImGui::BeginPopupModal(window, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::TextWrapped("%s", app.pendingForgetName.c_str());
        ImGui::PushTextWrapPos();
        ImGui::TextColored(skin::soft, "A pasta e os arquivos ficam no disco. Para voltar a ver o projeto, use Abrir pasta.");
        ImGui::PopTextWrapPos();
        ImGui::Dummy({0.f, app.px(6.f)});
        constexpr const char *keep = "Cancelar", *drop = "Tirar da lista";
        const float gap = app.px(8.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ui::buttonWidth(keep) - ui::buttonWidth(drop) - gap);
        if (ui::choice(keep)) ImGui::CloseCurrentPopup();
        ImGui::SameLine(0.f, gap);
        ui::redButton();
        if (ImGui::Button(drop)) {
            app.client.send({{"op", "esquecer"}, {"id", app.pendingForgetId}});
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

void drawFrame(MenuApp& app) {
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImVec2 viewport = ImGui::GetIO().DisplaySize;
    handleShortcuts(app);

    ImGui::SetNextWindowPos({0.f, 0.f});
    ImGui::SetNextWindowSize(viewport);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0.f, 0.f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0.f, 0.f});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ground);
    ImGui::Begin("##menu_root", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (app.preparing.has_value()) renderPreparingScreen(app);
    else {
        renderSidebar(app, std::round(std::clamp(viewport.x * .36f, app.px(330.f), app.px(520.f))));
        ImGui::SameLine(0.f, 0.f);
        const float side = app.px(viewport.x < app.px(1100.f) ? 26.f : 44.f), top = app.px(viewport.y < app.px(700.f) ? 22.f : 42.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {side, top});
        ImGui::BeginChild("##content", {0.f, 0.f}, ImGuiChildFlags_AlwaysUseWindowPadding, 0);
        ImGui::PopStyleVar();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {app.px(8.f), app.px(6.f)});
        if (app.screen == Screen::Projects) renderProjectsScreen(app);
        else renderNewScreen(app);
        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
    renderForgetModal(app);
    ui::about(app.openAbout, VIGILIA_VERSION, SDL_GetRendererName(app.renderer));
    ImGui::End();

    ImGui::Render();
    SDL_SetRenderDrawColorFloat(app.renderer, ground.x, ground.y, ground.z, 1.f);
    SDL_RenderClear(app.renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), app.renderer);
}

bool saveCapture(SDL_Renderer* renderer, const std::string& path) {
    SDL_Surface* surface = SDL_RenderReadPixels(renderer, nullptr);
    if (!surface) return false;
    const bool ok = SDL_SavePNG(surface, path.c_str());
    SDL_DestroySurface(surface);
    return ok;
}

} // namespace
} // namespace venn::menu

int main(int argc, char** argv) {
    ::signal(SIGPIPE, SIG_IGN);
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool imguiReady = false;
    bool sdl3Backend = false;
    bool rendererBackend = false;
    int exitCode = 0;

    try {
        const auto opts = venn::menu::parseArgs(argc, argv);
        const bool capture = !opts.capturePath.empty();
        if (capture) SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE);
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());

        if (capture) {
            window = SDL_CreateWindow("Baraggan Engine " VIGILIA_VERSION " | Projetos",
                                      opts.width, opts.height, SDL_WINDOW_BORDERLESS);
        } else {
            window = SDL_CreateWindow("Baraggan Engine " VIGILIA_VERSION " | Projetos",
                                      opts.width, opts.height,
                                      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        }
        if (!window) throw std::runtime_error(SDL_GetError());
        if (!capture) SDL_SetWindowMinimumSize(window, 960, 580);

        renderer = capture ? SDL_CreateRenderer(window, SDL_SOFTWARE_RENDERER) : SDL_CreateRenderer(window, nullptr);
        if (!renderer && !capture) renderer = SDL_CreateRenderer(window, SDL_SOFTWARE_RENDERER);
        if (!renderer) throw std::runtime_error(SDL_GetError());
        if (!capture) SDL_SetRenderVSync(renderer, 1);

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        imguiReady = true;
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;

        if (!ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) throw std::runtime_error(SDL_GetError());
        sdl3Backend = true;
        if (!ImGui_ImplSDLRenderer3_Init(renderer)) throw std::runtime_error(SDL_GetError());
        rendererBackend = true;

        venn::menu::MenuApp app(window, renderer, opts.fd, capture);
        const float initialScale = capture ? 1.f : std::clamp(SDL_GetWindowDisplayScale(window), 1.f, 3.f);
        const float initialDensity = capture ? 1.f : std::max(1.f, SDL_GetWindowPixelDensity(window));
        venn::menu::loadFonts(app, initialScale, initialDensity);
        ImGui_ImplSDLRenderer3_CreateFontsTexture();

        app.client.send({{"op", "estado"}});

        if (capture) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!app.firstStateReceived && !app.client.closed() && !app.shouldExit) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) throw std::runtime_error("Tempo esgotado aguardando o estado inicial.");
                const int remainMs = static_cast<int>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                for (const auto& msg : app.client.pollMessages(std::min(remainMs, 100))) {
                    app.applyResponse(msg);
                }
            }
            if (!app.firstStateReceived && !app.shouldExit)
                throw std::runtime_error("Canal encerrado antes de receber o estado inicial.");
            if (!app.shouldExit) {
                // Carrega todas as capas antes do desenho final e assenta layout em 2 quadros.
                for (const auto& p : app.projects) app.getCover(p.cover);
                for (const auto& t : app.templates) app.getCover(t.cover);
                venn::menu::drawFrame(app);
                venn::menu::drawFrame(app);
                if (!venn::menu::saveCapture(renderer, opts.capturePath))
                    throw std::runtime_error(std::string("Falha ao salvar captura PNG: ") + SDL_GetError());
                SDL_RenderPresent(renderer);
            }
        } else {
            bool running = true;
            while (running && !app.shouldExit) {
                SDL_Event ev;
                while (SDL_PollEvent(&ev)) {
                    ImGui_ImplSDL3_ProcessEvent(&ev);
                    if (ev.type == SDL_EVENT_QUIT) running = false;
                    if (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                        ev.window.windowID == SDL_GetWindowID(window)) {
                        running = false;
                    }
                }
                const float curScale = std::clamp(SDL_GetWindowDisplayScale(window), 1.f, 3.f);
                const float curDensity = std::max(1.f, SDL_GetWindowPixelDensity(window));
                if (std::fabs(curScale - app.fonts.uiScale) > 0.01f ||
                    std::fabs(curDensity - app.fonts.density) > 0.01f) {
                    venn::menu::loadFonts(app, curScale, curDensity);
                    ImGui_ImplSDLRenderer3_DestroyFontsTexture();
                    ImGui_ImplSDLRenderer3_CreateFontsTexture();
                }
                app.consumeDialogResult();
                for (const auto& msg : app.client.pollMessages(16)) app.applyResponse(msg);
                if (app.client.closed() && !app.client.ioError().empty() && !app.error) {
                    app.error = venn::menu::ErrorInfo{"", app.client.ioError(), "Tente reabrir o menu."};
                }
                if (app.shouldExit) break;
                venn::menu::drawFrame(app);
                SDL_RenderPresent(renderer);
            }
        }
    } catch (const std::exception& err) {
        std::fprintf(stderr, "Baraggan Engine: %s\n", err.what());
        exitCode = 1;
    }

    if (rendererBackend) ImGui_ImplSDLRenderer3_Shutdown();
    if (sdl3Backend) ImGui_ImplSDL3_Shutdown();
    if (imguiReady) ImGui::DestroyContext();
    if (renderer) SDL_DestroyRenderer(renderer);
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return exitCode;
}
