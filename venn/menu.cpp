#include "text_input.hpp"
#include "theme.hpp"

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
    ImFont* body = nullptr;
    ImFont* title = nullptr;
    ImFont* small = nullptr;
    ImFont* initials = nullptr;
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
        std::unordered_set<std::string> active;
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
            if (!needle.empty()) {
                const bool match = foldForSearch(p.name).find(needle) != std::string::npos ||
                                   foldForSearch(p.description).find(needle) != std::string::npos ||
                                   foldForSearch(p.folder).find(needle) != std::string::npos;
                if (!match) continue;
            }
            list.push_back(&p);
        }
        std::stable_sort(list.begin(), list.end(), [this](const Project* a, const Project* b) {
            if (a->favorite != b->favorite) return a->favorite;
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
    static constexpr ImWchar ranges[] = {0x20, 0xff, 0x2013, 0x2014, 0x2018, 0x201d, 0x2022, 0x2022, 0x2026, 0x2026, 0};
    const char* basePath = SDL_GetBasePath();
    std::string fontFile;
    if (basePath) fontFile = (std::filesystem::path(basePath) / "../assets/Fonts/NotoSans-Regular.ttf").string();
    const float factor = uiScale * density;
    auto add = [&](float baseSize) -> ImFont* {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        if (!fontFile.empty() && std::filesystem::exists(fontFile)) {
            if (ImFont* f = io.Fonts->AddFontFromFileTTF(fontFile.c_str(), std::round(baseSize * factor), &cfg, ranges))
                return f;
        }
        cfg.SizePixels = std::round(baseSize * factor);
        return io.Fonts->AddFontDefault(&cfg);
    };
    app.fonts.body = add(15.f);
    app.fonts.title = add(20.f);
    app.fonts.small = add(13.f);
    app.fonts.initials = add(28.f);
    app.fonts.uiScale = uiScale;
    app.fonts.density = density;
    io.FontDefault = app.fonts.body;
    io.FontGlobalScale = 1.f / density;

    auto& style = ImGui::GetStyle();
    theme::applyMenu(style);
    style.WindowPadding = {std::round(16.f * uiScale), std::round(12.f * uiScale)};
    style.ItemSpacing = {std::round(8.f * uiScale), std::round(5.f * uiScale)};
    style.FramePadding = {std::round(10.f * uiScale), std::round(7.f * uiScale)};
    style.FrameRounding = std::round(4.f * uiScale);
    style.ChildRounding = std::round(6.f * uiScale);
    style.PopupRounding = std::round(6.f * uiScale);
    return io.Fonts->Build();
}

// ---------------- Componentes de desenho ----------------

ImU32 toU32(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

bool amberButton(const char* label, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, theme::amber);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::amberHovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::amberActive);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::amberInk);
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

bool sidebarNavButton(const char* label, bool selected, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, selected ? theme::frameActive : theme::surface);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::frameHovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::frameActive);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::text);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::border);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
    const bool clicked = ImGui::Button(label, size);
    if (selected) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRectFilled(min, {min.x + 3.f, max.y}, toU32(theme::amber), 2.f);
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    return clicked;
}

bool sortTabButton(const char* label, bool active, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, active ? theme::frameActive : theme::surface);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::frameHovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::frameActive);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::border);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
    const bool clicked = ImGui::Button(label, size);
    if (active) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRectFilled({min.x, max.y - 2.f}, max, toU32(theme::amber));
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    return clicked;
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
                              rounding, ImDrawFlags_RoundCornersTop);
    } else {
        draw->AddRectFilled(min, max, toU32({.10f, .15f, .19f, 1.f}), rounding, ImDrawFlags_RoundCornersTop);
        const float pad = app.px(10.f);
        draw->AddRect({min.x + pad, min.y + pad}, {max.x - pad, max.y - pad}, toU32(theme::border), app.px(4.f), 0, 1.f);
        const std::string initials = utf8Initials(title);
        const float initSize = app.px(28.f);
        const ImVec2 tsz = app.fonts.initials->CalcTextSizeA(initSize, FLT_MAX, 0.f, initials.c_str());
        const ImVec2 pos{std::round(min.x + (max.x - min.x - tsz.x) * 0.5f),
                         std::round(min.y + (max.y - min.y - tsz.y) * 0.5f)};
        draw->AddText(app.fonts.initials, initSize, pos, toU32(theme::textMuted), initials.c_str());
    }
    // Linha sutil separando a capa do corpo do card (1 px sólido para nitidez no software renderer).
    const float lineY = std::round(max.y);
    draw->AddRectFilled({std::round(min.x), lineY}, {std::round(max.x), lineY + 1.f}, toU32(theme::border));
}

void drawBadge(ImDrawList* draw, MenuApp& app, const char* label, const ImVec2& pos,
               const ImVec4& bg, const ImVec4& borderColor, const ImVec4& textColor) {
    const float fontSize = app.px(12.f);
    const ImVec2 tsz = app.fonts.small->CalcTextSizeA(fontSize, FLT_MAX, 0.f, label);
    const float padX = app.px(8.f);
    const float padY = app.px(3.f);
    const ImVec2 max{pos.x + tsz.x + padX * 2.f, pos.y + tsz.y + padY * 2.f};
    draw->AddRectFilled(pos, max, toU32(bg), app.px(4.f));
    draw->AddRect(pos, max, toU32(borderColor), app.px(4.f), 0, 1.f);
    draw->AddText(app.fonts.small, fontSize, {pos.x + padX, pos.y + padY}, toU32(textColor), label);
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
    draw->AddRectFilled(min, max, toU32(theme::warningBg), app.px(5.f));
    draw->AddRectFilled(min, {min.x + app.px(3.f), max.y}, toU32(theme::warning), app.px(2.f));
    draw->AddRect(min, max, toU32({theme::warning.x, theme::warning.y, theme::warning.z, 0.45f}), app.px(5.f), 0, 1.f);
    draw->AddText(app.fonts.body, fontSize, {min.x + pad, min.y + (bannerH - textSz.y) * 0.5f},
                  toU32(theme::warning), message.c_str(), nullptr, textW);

    if (dismissible) {
        ImGui::SetCursorScreenPos({max.x - btnW - app.px(8.f), min.y + (bannerH - app.px(32.f)) * 0.5f});
        ImGui::PushStyleColor(ImGuiCol_Button, theme::surface);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::frameHovered);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::text);
        if (ImGui::Button("Fechar##err_close", {btnW, app.px(32.f)})) app.error.reset();
        ImGui::PopStyleColor(3);
    }
    ImGui::SetCursorScreenPos({min.x, max.y + app.px(12.f)});
}

// ---------------- Faixa lateral ----------------

void renderSidebar(MenuApp& app, float sideW) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::sidebar);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {app.px(16.f), app.px(18.f)});
    ImGui::BeginChild("##sidebar", {sideW, 0.f}, ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const float borderX = std::round(winPos.x + winSize.x - 1.f);
    draw->AddRectFilled({borderX, std::round(winPos.y)}, {borderX + 1.f, std::round(winPos.y + winSize.y)},
                        toU32(theme::border));

    // Identidade
    ImGui::PushFont(app.fonts.title);
    ImGui::TextColored(theme::text, "UmbraCore");
    ImGui::PopFont();
    ImGui::PushFont(app.fonts.small);
    ImGui::TextColored(theme::textMuted, "Engine %s", VIGILIA_VERSION);
    ImGui::PopFont();

    ImGui::Dummy({0.f, app.px(10.f)});
    ImGui::Separator();
    ImGui::Dummy({0.f, app.px(12.f)});

    const float btnW = ImGui::GetContentRegionAvail().x;
    const float btnH = app.px(38.f);
    ImGui::BeginDisabled(app.busy());
    if (app.screen == Screen::Projects) {
        if (amberButton("Novo projeto", {btnW, btnH})) app.goToNewScreen();
    } else {
        if (sidebarNavButton("Novo projeto", true, {btnW, btnH})) app.focusNewName = true;
    }
    ImGui::Dummy({0.f, app.px(4.f)});
    if (sidebarNavButton("Abrir pasta...", false, {btnW, btnH})) app.openFolderDialog(DialogKind::AddFolder);
    if (app.screen == Screen::New) {
        ImGui::Dummy({0.f, app.px(4.f)});
        if (sidebarNavButton("Voltar aos projetos", false, {btnW, btnH})) {
            app.screen = Screen::Projects;
            app.error.reset();
        }
    }
    ImGui::EndDisabled();

    // Rodapé ancorado embaixo com alvo >= 32 px sem cortar o rótulo em 960x580.
    const float footerH = app.px(56.f);
    const float targetY = winSize.y - footerH - app.px(14.f);
    if (ImGui::GetCursorPosY() < targetY) ImGui::SetCursorPosY(targetY);
    ImGui::Separator();
    ImGui::Dummy({0.f, app.px(6.f)});

    ImGui::BeginDisabled(app.busy());
    const ImVec2 checkOrigin = ImGui::GetCursorScreenPos();
    const float checkH = app.px(40.f);
    ImGui::SetNextItemAllowOverlap();
    const bool toggled = ImGui::InvisibleButton("##open_last_pref", {btnW, checkH});
    const bool hovered = ImGui::IsItemHovered();
    const float boxSz = app.px(18.f);
    const ImVec2 boxMin{checkOrigin.x, checkOrigin.y + (checkH - boxSz) * 0.5f};
    const ImVec2 boxMax{boxMin.x + boxSz, boxMin.y + boxSz};
    draw->AddRectFilled(boxMin, boxMax, toU32(hovered ? theme::frameHovered : theme::frame), app.px(3.f));
    draw->AddRect(boxMin, boxMax, toU32(app.openLast ? theme::amber : theme::border), app.px(3.f), 0, 1.f);
    if (app.openLast) {
        const float m = app.px(4.f);
        draw->AddLine({boxMin.x + m, boxMin.y + boxSz * 0.52f}, {boxMin.x + boxSz * 0.43f, boxMax.y - m},
                      toU32(theme::amber), 2.f);
        draw->AddLine({boxMin.x + boxSz * 0.43f, boxMax.y - m}, {boxMax.x - m, boxMin.y + m},
                      toU32(theme::amber), 2.f);
    }
    const char* labelText = "Abrir o último projeto\nao iniciar";
    const float smallSz = app.px(13.f);
    const ImVec2 lblSz = app.fonts.small->CalcTextSizeA(smallSz, FLT_MAX, 0.f, labelText);
    draw->AddText(app.fonts.small, smallSz, {boxMax.x + app.px(10.f), checkOrigin.y + (checkH - lblSz.y) * 0.5f},
                  toU32(hovered ? theme::text : theme::textMuted), labelText);
    if (toggled) {
        app.openLast = !app.openLast;
        app.client.send({{"op", "preferencia"}, {"abrir_ultimo", app.openLast}});
    }
    ImGui::EndDisabled();

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

// ---------------- Tela de projetos ----------------

void drawProjectCard(MenuApp& app, const Project& p, float cardW, float coverH, float cardH) {
    ImGui::PushID(p.id.c_str());
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max{min.x + cardW, min.y + cardH};
    const float rounding = app.px(6.f);
    const bool ok = (p.state == "ok");
    const bool selected = (p.id == app.selectedId);
    auto* draw = ImGui::GetWindowDrawList();

    // Área clicável principal (permite botões sobrepostos por cima).
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##card_hit", {cardW, cardH});
    const bool cardHovered = ImGui::IsItemHovered();
    const bool cardClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool cardDoubleClicked = cardHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    if (cardClicked) app.selectedId = p.id;
    if (cardDoubleClicked && ok && !app.busy()) {
        app.selectedId = p.id;
        app.waitingForOpen = true;
        app.client.send({{"op", "abrir"}, {"id", p.id}});
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        app.selectedId = p.id;
        ImGui::OpenPopup("##card_menu");
    }

    const ImVec4 bgColor = ok ? theme::surface : theme::surfaceMuted;
    draw->AddRectFilled(min, max, toU32(bgColor), rounding);

    // Capa 16:9 (imagem com center-crop ou placeholder sóbrio com iniciais).
    drawCoverBox(draw, app, p.cover, p.name, min, {max.x, min.y + coverH}, rounding, !ok);

    // Selos sobre a capa.
    float badgeY = min.y + app.px(8.f);
    if (p.favorite) {
        drawBadge(draw, app, "Favorito", {min.x + app.px(8.f), badgeY},
                  {.03f, .06f, .09f, .86f}, theme::amber, theme::amber);
    }
    if (!ok) {
        const char* statusText = (p.state == "sumido") ? "Sumido" : "Inválido";
        const float fontSize = app.px(12.f);
        const ImVec2 tsz = app.fonts.small->CalcTextSizeA(fontSize, FLT_MAX, 0.f, statusText);
        const float bw = tsz.x + app.px(16.f);
        drawBadge(draw, app, statusText, {max.x - bw - app.px(8.f), badgeY},
                  theme::warningBg, theme::warning, theme::warning);
    }

    // Corpo do card.
    const float pad = app.px(12.f);
    const float innerW = cardW - pad * 2.f;
    float y = min.y + coverH + pad;
    const float moreSz = app.px(32.f);

    // Linha 1: nome truncado + botão "..." (32 x 32 px).
    const float titleMaxW = innerW - moreSz - app.px(6.f);
    const float titleFontSize = app.px(17.f);
    const std::string displayTitle = truncateEnd(app.fonts.title, titleFontSize, p.name, titleMaxW);
    const ImVec2 titleSz = app.fonts.title->CalcTextSizeA(titleFontSize, FLT_MAX, 0.f, displayTitle.c_str());
    const ImVec2 titlePos{min.x + pad, y + (moreSz - titleSz.y) * 0.5f};
    draw->AddText(app.fonts.title, titleFontSize, titlePos, toU32(ok ? theme::text : theme::textMuted),
                  displayTitle.c_str());
    if (displayTitle != p.name && ImGui::IsMouseHoveringRect({titlePos.x, y}, {titlePos.x + titleMaxW, y + moreSz})) {
        ImGui::SetTooltip("%s", p.name.c_str());
    }

    ImGui::SetCursorScreenPos({max.x - pad - moreSz, y});
    ImGui::PushStyleColor(ImGuiCol_Button, theme::surface);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::frameHovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::frameActive);
    ImGui::PushStyleColor(ImGuiCol_Border, theme::border);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
    if (ImGui::Button("...##more", {moreSz, moreSz})) {
        app.selectedId = p.id;
        ImGui::OpenPopup("##card_menu");
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);

    y += moreSz + app.px(4.f);

    if (ok) {
        const float bodyFontSize = app.px(14.f);
        const float smallFontSize = app.px(12.5f);

        // Descrição (1 linha fixa para manter alinhamento entre cards).
        if (!p.description.empty()) {
            const std::string desc = truncateEnd(app.fonts.body, bodyFontSize, p.description, innerW);
            draw->AddText(app.fonts.body, bodyFontSize, {min.x + pad, y}, toU32(theme::text), desc.c_str());
            if (desc != p.description && ImGui::IsMouseHoveringRect({min.x + pad, y}, {max.x - pad, y + app.px(19.f)})) {
                ImGui::SetTooltip("%s", p.description.c_str());
            }
        }
        y += app.px(21.f) + app.px(3.f);

        // Pasta encurtada no meio em fronteira UTF-8.
        const std::string shortPath = truncateMiddle(app.fonts.small, smallFontSize, p.folder, innerW);
        draw->AddText(app.fonts.small, smallFontSize, {min.x + pad, y}, toU32(theme::textMuted), shortPath.c_str());
        if (ImGui::IsMouseHoveringRect({min.x + pad, y}, {max.x - pad, y + app.px(17.f)})) {
            ImGui::SetTooltip("%s", p.folder.c_str());
        }
        y += app.px(18.f) + app.px(10.f);

        // Divisor e rodapé em duas linhas limpas (nunca sobrepõem).
        const float divY = std::round(y);
        draw->AddRectFilled({std::round(min.x + pad), divY}, {std::round(max.x - pad), divY + 1.f},
                            toU32(theme::border));
        y += app.px(8.f);

        const std::string counts = truncateEnd(app.fonts.small, smallFontSize, formatCounts(p), innerW);
        draw->AddText(app.fonts.small, smallFontSize, {min.x + pad, y}, toU32(theme::textMuted), counts.c_str());
        y += app.px(18.f);

        const std::string opened = truncateEnd(app.fonts.small, smallFontSize, p.lastOpenedText, innerW);
        draw->AddText(app.fonts.small, smallFontSize, {min.x + pad, y}, toU32(theme::text), opened.c_str());
    } else {
        const float smallFontSize = app.px(12.5f);
        const std::string reason = p.reason.empty()
                                       ? (p.state == "sumido" ? "Pasta não encontrada no disco." : "Projeto incompatível.")
                                       : p.reason;
        const float reasonH = app.px(36.f);
        draw->PushClipRect({min.x + pad, y}, {max.x - pad, y + reasonH}, true);
        draw->AddText(app.fonts.small, smallFontSize, {min.x + pad, y}, toU32(theme::warning),
                      reason.c_str(), nullptr, innerW);
        draw->PopClipRect();
        const ImVec2 fullReasonSz = app.fonts.small->CalcTextSizeA(smallFontSize, FLT_MAX, innerW, reason.c_str());
        if (fullReasonSz.y > reasonH && ImGui::IsMouseHoveringRect({min.x + pad, y}, {max.x - pad, y + reasonH})) {
            ImGui::SetTooltip("%s", reason.c_str());
        }
        y += reasonH + app.px(5.f);

        const std::string shortPath = truncateMiddle(app.fonts.small, smallFontSize, p.folder, innerW);
        draw->AddText(app.fonts.small, smallFontSize, {min.x + pad, y}, toU32(theme::textMuted), shortPath.c_str());
        if (ImGui::IsMouseHoveringRect({min.x + pad, y}, {max.x - pad, y + app.px(17.f)})) {
            ImGui::SetTooltip("%s", p.folder.c_str());
        }

        // Botões sempre no rodapé alinhado do card, com altura >= 32 px.
        const float actionH = app.px(32.f);
        const float actionY = max.y - pad - actionH;
        const float gap = app.px(8.f);
        const float btnW = (innerW - gap) * 0.5f;
        ImGui::BeginDisabled(app.busy());
        ImGui::SetCursorScreenPos({min.x + pad, actionY});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
        if (ImGui::Button("Localizar...", {btnW, actionH}))
            app.openFolderDialog(DialogKind::LocateProject, p.id);
        ImGui::SetCursorScreenPos({min.x + pad + btnW + gap, actionY});
        if (ImGui::Button("Tirar da lista", {btnW, actionH})) {
            app.pendingForgetId = p.id;
            app.pendingForgetName = p.name;
            app.openForgetModal = true;
        }
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
    }

    // Borda externa (2 px âmbar quando selecionado; 1 px sutil nos demais).
    const ImVec4 borderColor = selected ? theme::amber : (cardHovered ? theme::frameHovered : theme::border);
    draw->AddRect(min, max, toU32(borderColor), rounding, 0, selected ? 2.f : 1.f);

    // Menu de contexto compartilhado pelo botão "..." e clique direito.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {app.px(10.f), app.px(8.f)});
    if (ImGui::BeginPopup("##card_menu")) {
        ImGui::BeginDisabled(app.busy());
        if (ok) {
            if (ImGui::MenuItem("Abrir")) {
                app.waitingForOpen = true;
                app.client.send({{"op", "abrir"}, {"id", p.id}});
            }
            if (ImGui::MenuItem("Mostrar na pasta")) {
                const std::string uri = "file://" + urlEncodePath(p.folder);
                SDL_OpenURL(uri.c_str());
            }
        } else {
            if (ImGui::MenuItem("Localizar..."))
                app.openFolderDialog(DialogKind::LocateProject, p.id);
        }
        if (ImGui::MenuItem(p.favorite ? "Remover favorito" : "Favoritar")) {
            app.client.send({{"op", "favorito"}, {"id", p.id}, {"valor", !p.favorite}});
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Tirar da lista")) {
            app.pendingForgetId = p.id;
            app.pendingForgetName = p.name;
            app.openForgetModal = true;
        }
        ImGui::PushFont(app.fonts.small);
        ImGui::TextColored(theme::textMuted, "Os arquivos continuam na pasta.");
        ImGui::PopFont();
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    ImGui::SetCursorScreenPos(min);
    ImGui::Dummy({cardW, cardH});
    ImGui::PopID();
}

void renderProjectsScreen(MenuApp& app) {
    const float availW = ImGui::GetContentRegionAvail().x;
    const auto list = app.filteredProjects();

    // Cabeçalho: título + contagem à esquerda; estado de espera discreto à direita.
    ImGui::PushFont(app.fonts.title);
    ImGui::TextColored(theme::text, "Projetos");
    ImGui::PopFont();
    ImGui::SameLine(0.f, app.px(10.f));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + app.px(4.f));
    ImGui::PushFont(app.fonts.small);
    if (app.projects.size() == 1) ImGui::TextColored(theme::textMuted, "1 projeto");
    else ImGui::TextColored(theme::textMuted, "%zu projetos", app.projects.size());
    if (app.busy()) {
        ImGui::SameLine(0.f, app.px(12.f));
        ImGui::TextColored(theme::amber, app.waitingForOpen ? "Abrindo projeto..." : "Carregando...");
    }
    ImGui::PopFont();

    ImGui::Dummy({0.f, app.px(8.f)});

    // Barra de busca e seletor de ordem (altura 34 px).
    const float barH = app.px(34.f);
    const float sortBtnW = app.px(92.f);
    const float clearBtnW = app.search.empty() ? 0.f : app.px(74.f) + app.px(6.f);
    const float searchW = std::max(app.px(160.f), availW - sortBtnW * 2.f - app.px(18.f) - clearBtnW);
    const float rowStartX = ImGui::GetCursorPosX();

    if (app.focusSearch) {
        ImGui::SetKeyboardFocusHere();
        app.focusSearch = false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {app.px(10.f), (barH - app.px(15.f)) * 0.5f});
    inputText("##search_projects", "Buscar projetos...", app.search, searchW);
    ImGui::PopStyleVar();

    if (!app.search.empty()) {
        ImGui::SameLine(0.f, app.px(6.f));
        if (ImGui::Button("Limpar##clear_search", {app.px(74.f), barH})) app.search.clear();
    }

    ImGui::SameLine(rowStartX + availW - sortBtnW * 2.f - app.px(4.f));
    if (sortTabButton("Recentes", app.sortMode == SortMode::Recent, {sortBtnW, barH}))
        app.sortMode = SortMode::Recent;
    ImGui::SameLine(0.f, app.px(4.f));
    if (sortTabButton("Nome", app.sortMode == SortMode::Name, {sortBtnW, barH}))
        app.sortMode = SortMode::Name;

    ImGui::Dummy({0.f, app.px(12.f)});

    if (app.error) drawErrorBanner(app, *app.error, true, availW);

    // Estado vazio da lista inteira.
    if (app.projects.empty()) {
        const float boxH = app.px(220.f);
        const float topOffset = std::max(app.px(24.f), (ImGui::GetContentRegionAvail().y - boxH) * 0.38f);
        ImGui::Dummy({0.f, topOffset});
        const char* heading = "Nenhum projeto na lista";
        const char* subtitle = "Crie um projeto novo ou abra uma pasta existente para começar.";
        const float hW = textWidth(app.fonts.title, app.px(20.f), heading);
        const float sW = textWidth(app.fonts.body, app.px(15.f), subtitle);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (availW - hW) * 0.5f));
        ImGui::PushFont(app.fonts.title);
        ImGui::TextColored(theme::text, "%s", heading);
        ImGui::PopFont();
        ImGui::Dummy({0.f, app.px(6.f)});
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (availW - sW) * 0.5f));
        ImGui::TextColored(theme::textMuted, "%s", subtitle);
        ImGui::Dummy({0.f, app.px(18.f)});
        const float bw = app.px(150.f);
        const float bh = app.px(36.f);
        const float gap = app.px(10.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (availW - (bw * 2.f + gap)) * 0.5f));
        ImGui::BeginDisabled(app.busy());
        if (ImGui::Button("Novo projeto##empty_new", {bw, bh})) app.goToNewScreen();
        ImGui::SameLine(0.f, gap);
        if (ImGui::Button("Abrir pasta...##empty_open", {bw, bh})) app.openFolderDialog(DialogKind::AddFolder);
        ImGui::EndDisabled();
        return;
    }

    // Busca sem resultado.
    if (list.empty()) {
        ImGui::Dummy({0.f, app.px(36.f)});
        const std::string msg = "Nenhum projeto encontrado para \"" + trim(app.search) + "\".";
        const float msgW = textWidth(app.fonts.body, app.px(15.f), msg);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (availW - msgW) * 0.5f));
        ImGui::TextColored(theme::textMuted, "%s", msg.c_str());
        ImGui::Dummy({0.f, app.px(14.f)});
        const float bw = app.px(146.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (availW - bw) * 0.5f));
        if (ImGui::Button("Limpar busca", {bw, app.px(36.f)})) app.search.clear();
        return;
    }

    // Grade responsiva de cards (3 col >= 900 px, 2 col >= 560 px, senão 1).
    const int cols = availW >= app.px(900.f) ? 3 : (availW >= app.px(560.f) ? 2 : 1);
    const float gap = app.px(16.f);
    const float cardW = std::floor((availW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
    const float coverH = std::round(cardW * 9.f / 16.f);
    const float bodyH = app.px(160.f);
    const float cardH = coverH + bodyH;

    // Navegação por setas e Enter fora dos campos de texto.
    if (!ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        int idx = -1;
        for (int i = 0; i < static_cast<int>(list.size()); ++i) {
            if (list[i]->id == app.selectedId) {
                idx = i;
                break;
            }
        }
        int nextIdx = idx;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) nextIdx = (idx < 0 ? 0 : std::min(idx + 1, static_cast<int>(list.size()) - 1));
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) nextIdx = (idx < 0 ? 0 : std::max(idx - 1, 0));
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) nextIdx = (idx < 0 ? 0 : std::min(idx + cols, static_cast<int>(list.size()) - 1));
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) nextIdx = (idx < 0 ? 0 : std::max(idx - cols, 0));
        if (nextIdx != idx && nextIdx >= 0) app.selectedId = list[static_cast<std::size_t>(nextIdx)]->id;

        if (ImGui::IsKeyPressed(ImGuiKey_Enter) && idx >= 0 && !app.busy()) {
            const Project* sel = list[static_cast<std::size_t>(idx)];
            if (sel->state == "ok") {
                app.waitingForOpen = true;
                app.client.send({{"op", "abrir"}, {"id", sel->id}});
            }
        }
    }

    const float startX = ImGui::GetCursorPosX();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const int col = static_cast<int>(i % static_cast<std::size_t>(cols));
        if (col == 0) {
            if (i > 0) ImGui::Dummy({0.f, gap});
            ImGui::SetCursorPosX(startX);
        } else {
            ImGui::SameLine(0.f, gap);
        }
        drawProjectCard(app, *list[i], cardW, coverH, cardH);
    }
    ImGui::Dummy({0.f, app.px(12.f)});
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
    ImGui::TextColored(theme::warning, "%s", msg.c_str());
    ImGui::PopFont();
    ImGui::PopTextWrapPos();
}

void renderNewScreen(MenuApp& app) {
    const float availW = ImGui::GetContentRegionAvail().x;
    const float availH = ImGui::GetWindowHeight();
    const float formW = std::min(availW, app.px(680.f));
    const bool compact = availH < app.px(650.f);

    ImGui::PushFont(app.fonts.title);
    ImGui::TextColored(theme::text, "Novo projeto");
    ImGui::PopFont();
    if (app.busy()) {
        ImGui::SameLine(0.f, app.px(12.f));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + app.px(4.f));
        ImGui::PushFont(app.fonts.small);
        ImGui::TextColored(theme::amber, "Processando...");
        ImGui::PopFont();
    }
    ImGui::PushFont(app.fonts.small);
    ImGui::TextColored(theme::textMuted, "Escolha um modelo, dê um nome e defina onde salvar.");
    ImGui::PopFont();
    ImGui::Dummy({0.f, app.px(compact ? 8.f : 14.f)});

    // Modelos lado a lado (2 colunas). Em janelas baixas, reduz mantendo 16:9 para caber sem rolagem.
    ImGui::TextColored(theme::text, "Modelo");
    ImGui::Dummy({0.f, app.px(4.f)});

    const int tplCount = static_cast<int>(app.templates.size());
    if (!ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() && tplCount > 1) {
        int idx = 0;
        for (int i = 0; i < tplCount; ++i) {
            if (app.templates[static_cast<std::size_t>(i)].id == app.selectedTemplateId) idx = i;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) idx = std::min(idx + 1, tplCount - 1);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) idx = std::max(idx - 1, 0);
        app.selectedTemplateId = app.templates[static_cast<std::size_t>(idx)].id;
    }

    const int cols = 2;
    const float gap = app.px(16.f);
    float cardW = std::floor((formW - gap) / static_cast<float>(cols));
    if (compact) {
        const float maxCoverH = std::max(app.px(108.f), availH - app.px(465.f));
        const float maxCardW = std::floor(maxCoverH * 16.f / 9.f);
        cardW = std::min(cardW, maxCardW);
    }
    const float coverH = std::round(cardW * 9.f / 16.f);
    const float cardH = coverH + app.px(compact ? 68.f : 74.f);
    const float rounding = app.px(6.f);
    auto* draw = ImGui::GetWindowDrawList();
    const float startX = ImGui::GetCursorPosX();

    for (std::size_t i = 0; i < app.templates.size(); ++i) {
        const auto& tpl = app.templates[i];
        const bool selected = (tpl.id == app.selectedTemplateId);
        if ((i % 2) == 0) {
            if (i > 0) ImGui::Dummy({0.f, gap});
            ImGui::SetCursorPosX(startX);
        } else {
            ImGui::SameLine(0.f, gap);
        }
        ImGui::PushID(tpl.id.c_str());
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const ImVec2 max{min.x + cardW, min.y + cardH};
        if (ImGui::InvisibleButton("##tpl_card", {cardW, cardH})) {
            app.selectedTemplateId = tpl.id;
            if (app.error && app.error->field == "modelo") app.error.reset();
        }
        const bool hovered = ImGui::IsItemHovered();
        draw->AddRectFilled(min, max, toU32(theme::surface), rounding);
        drawCoverBox(draw, app, tpl.cover, tpl.name, min, {max.x, min.y + coverH}, rounding);
        const float pad = app.px(10.f);
        const float innerW = cardW - pad * 2.f;
        const std::string tName = truncateEnd(app.fonts.body, app.px(15.f), tpl.name, innerW);
        draw->AddText(app.fonts.body, app.px(15.f), {min.x + pad, min.y + coverH + pad}, toU32(theme::text), tName.c_str());
        const float descY = min.y + coverH + pad + app.px(21.f);
        const float descH = app.px(36.f);
        draw->PushClipRect({min.x + pad, descY}, {max.x - pad, descY + descH}, true);
        draw->AddText(app.fonts.small, app.px(12.5f), {min.x + pad, descY}, toU32(theme::textMuted),
                      tpl.description.c_str(), nullptr, innerW);
        draw->PopClipRect();
        const ImVec4 borderCol = selected ? theme::amber : (hovered ? theme::frameHovered : theme::border);
        draw->AddRect(min, max, toU32(borderCol), rounding, 0, selected ? 2.f : 1.f);
        ImGui::PopID();
    }

    if (app.error && app.error->field == "modelo") {
        ImGui::Dummy({0.f, app.px(4.f)});
        drawFieldError(app, *app.error, formW);
    }

    ImGui::Dummy({0.f, app.px(compact ? 8.f : 14.f)});

    // Campo Nome.
    const float fieldH = app.px(34.f);
    const bool nameErr = (app.error && app.error->field == "nome");
    ImGui::TextColored(theme::text, "Nome");
    if (app.focusNewName) {
        ImGui::SetKeyboardFocusHere();
        app.focusNewName = false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {app.px(10.f), (fieldH - app.px(15.f)) * 0.5f});
    if (nameErr) {
        ImGui::PushStyleColor(ImGuiCol_Border, theme::warning);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.5f);
    }
    const std::string prevName = app.newName;
    const bool enterName = inputText("##new_name", "Ex.: Casa da Colina", app.newName, formW,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
    if (app.newName != prevName && app.error && app.error->field == "nome") app.error.reset();
    if (nameErr) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (app.error && app.error->field == "nome") {
            ImGui::Dummy({0.f, app.px(2.f)});
            drawFieldError(app, *app.error, formW);
        }
    }
    ImGui::PopStyleVar();

    ImGui::Dummy({0.f, app.px(10.f)});

    // Campo Pasta + Escolher...
    const bool folderErr = (app.error && app.error->field == "pasta");
    ImGui::TextColored(theme::text, "Pasta");
    const float chooseW = app.px(112.f);
    const float folderW = std::max(app.px(140.f), formW - chooseW - app.px(8.f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {app.px(10.f), (fieldH - app.px(15.f)) * 0.5f});
    if (folderErr) {
        ImGui::PushStyleColor(ImGuiCol_Border, theme::warning);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.5f);
    }
    const std::string prevBase = app.newBaseDir;
    const bool enterFolder = inputText("##new_folder", "Pasta onde o projeto será criado", app.newBaseDir, folderW,
                                       ImGuiInputTextFlags_EnterReturnsTrue);
    if (app.newBaseDir != prevBase && app.error && app.error->field == "pasta") app.error.reset();
    if (folderErr) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
    ImGui::PopStyleVar();

    ImGui::SameLine(0.f, app.px(8.f));
    ImGui::BeginDisabled(app.busy());
    if (ImGui::Button("Escolher...", {chooseW, fieldH})) app.openFolderDialog(DialogKind::PickNewBase);
    ImGui::EndDisabled();

    // Caminho final calculado.
    const std::string finalPath = computeFinalPath(app.newBaseDir, app.newName);
    const std::string finalLabel = finalPath.empty() ? "Caminho final: (defina uma pasta)" : ("Caminho final: " + finalPath);
    const std::string shownFinal = truncateMiddle(app.fonts.small, app.px(13.f), finalLabel, formW);
    ImGui::PushFont(app.fonts.small);
    ImGui::TextColored(theme::textMuted, "%s", shownFinal.c_str());
    if (!finalPath.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", finalPath.c_str());
    ImGui::PopFont();

    if (folderErr && app.error && app.error->field == "pasta") {
        ImGui::Dummy({0.f, app.px(2.f)});
        drawFieldError(app, *app.error, formW);
    }

    // Erro sem campo específico.
    if (app.error && app.error->field != "modelo" && app.error->field != "nome" && app.error->field != "pasta") {
        ImGui::Dummy({0.f, app.px(10.f)});
        drawErrorBanner(app, *app.error, false, formW);
    }

    ImGui::Dummy({0.f, app.px(compact ? 10.f : 16.f)});

    // Botões finais (único âmbar cheio da tela: Criar e abrir).
    const float btnH = app.px(38.f);
    const float cancelW = app.px(116.f);
    const float createW = app.px(148.f);
    ImGui::SetCursorPosX(startX + std::max(0.f, formW - cancelW - createW - app.px(10.f)));
    ImGui::BeginDisabled(app.busy());
    if (ImGui::Button("Cancelar", {cancelW, btnH})) {
        app.screen = Screen::Projects;
        app.error.reset();
    }
    ImGui::SameLine(0.f, app.px(10.f));
    if (amberButton("Criar e abrir", {createW, btnH}) || enterName || enterFolder)
        app.submitCreate();
    ImGui::EndDisabled();
    ImGui::Dummy({0.f, app.px(12.f)});
}

// ---------------- Tela Preparando ----------------

void renderPreparingScreen(MenuApp& app) {
    if (!app.preparing) return;
    const Preparing& p = *app.preparing;
    const float availW = ImGui::GetContentRegionAvail().x;
    const float availH = ImGui::GetContentRegionAvail().y;
    const float cardW = std::min(std::max(app.px(280.f), availW - app.px(24.f)), app.px(540.f));
    const float pad = app.px(24.f);
    const float innerW = cardW - pad * 2.f;

    const std::string heading = "Preparando " + (p.name.empty() ? std::string("projeto") : p.name);
    const std::string stage = p.stage.empty() ? "Verificando pacotes..." : p.stage;
    const std::string note = "Os pacotes ficam em .umbra/ dentro do projeto. Fechar a janela cancela sem deixar arquivos pela metade.";

    const float cardH = app.px(236.f);
    const float topOffset = std::max(app.px(20.f), (availH - cardH) * 0.40f);
    const float leftOffset = std::max(0.f, (availW - cardW) * 0.5f);
    ImGui::Dummy({0.f, topOffset});
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + leftOffset);

    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max{min.x + cardW, min.y + cardH};
    const float rounding = app.px(6.f);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, toU32(theme::surface), rounding);
    draw->AddRect(min, max, toU32(theme::border), rounding, 0, 1.f);

    float y = min.y + pad;
    const float x = min.x + pad;

    const float titleSize = app.px(20.f);
    const std::string shownTitle = truncateEnd(app.fonts.title, titleSize, heading, innerW);
    draw->AddText(app.fonts.title, titleSize, {x, y}, toU32(theme::text), shownTitle.c_str());
    y += app.px(30.f);

    const float bodySize = app.px(15.f);
    const std::string shownStage = truncateEnd(app.fonts.body, bodySize, stage, innerW);
    draw->AddText(app.fonts.body, bodySize, {x, y}, toU32(theme::textMuted), shownStage.c_str());
    y += app.px(28.f);

    // Barra de progresso ou indicador animado indeterminado.
    const float barH = app.px(8.f);
    const bool determinate = (p.progress >= 0.f);
    const float pctW = determinate ? app.px(44.f) : 0.f;
    const float barW = std::max(app.px(120.f), innerW - pctW);
    const ImVec2 barMin{x, y + app.px(4.f)};
    const ImVec2 barMax{x + barW, barMin.y + barH};
    draw->AddRectFilled(barMin, barMax, toU32(theme::frame), barH * 0.5f);
    draw->AddRect(barMin, barMax, toU32(theme::border), barH * 0.5f, 0, 1.f);
    if (determinate) {
        const float fillW = std::round(barW * p.progress);
        if (fillW > 0.f)
            draw->AddRectFilled(barMin, {barMin.x + fillW, barMax.y}, toU32(theme::amber), barH * 0.5f);
        char pctBuf[16];
        std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", static_cast<int>(std::round(p.progress * 100.f)));
        const float smallSize = app.px(13.f);
        const ImVec2 pctSz = app.fonts.small->CalcTextSizeA(smallSize, FLT_MAX, 0.f, pctBuf);
        draw->AddText(app.fonts.small, smallSize,
                      {x + innerW - pctSz.x, barMin.y + (barH - pctSz.y) * 0.5f},
                      toU32(theme::textMuted), pctBuf);
    } else {
        const float segW = std::max(app.px(48.f), barW * 0.28f);
        const float phase = static_cast<float>(std::fmod(ImGui::GetTime() * 0.65, 1.0));
        const float slide = 0.5f - 0.5f * std::cos(phase * 6.2831853f);
        const float segX = barMin.x + slide * (barW - segW);
        draw->AddRectFilled({segX, barMin.y}, {segX + segW, barMax.y}, toU32(theme::amber), barH * 0.5f);
    }
    y += app.px(24.f);

    if (!p.folder.empty()) {
        const float smallSize = app.px(13.f);
        const std::string shortPath = truncateMiddle(app.fonts.small, smallSize, p.folder, innerW);
        draw->AddText(app.fonts.small, smallSize, {x, y}, toU32(theme::textMuted), shortPath.c_str());
        if (ImGui::IsMouseHoveringRect({x, y}, {x + innerW, y + app.px(18.f)}))
            ImGui::SetTooltip("%s", p.folder.c_str());
    }
    y += app.px(26.f);

    const float noteSize = app.px(12.5f);
    draw->AddText(app.fonts.small, noteSize, {x, y}, toU32(theme::textMuted), note.c_str(), nullptr, innerW);

    const float btnW = app.px(116.f);
    const float btnH = app.px(34.f);
    ImGui::SetCursorScreenPos({max.x - pad - btnW, max.y - pad - btnH});
    ImGui::BeginDisabled(app.client.waiting());
    if (ImGui::Button("Cancelar##preparing_cancel", {btnW, btnH}))
        app.client.send({{"op", "cancelar"}});
    ImGui::EndDisabled();

    ImGui::SetCursorScreenPos(min);
    ImGui::Dummy({cardW, cardH});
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
    if (app.openForgetModal) {
        ImGui::OpenPopup("Tirar da lista?##confirm_forget");
        app.openForgetModal = false;
    }
    ImGui::SetNextWindowSize({app.px(420.f), 0.f}, ImGuiCond_Always);
    if (ImGui::BeginPopupModal("Tirar da lista?##confirm_forget", nullptr,
                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        ImGui::TextColored(theme::text, "Tirar \"%s\" da lista de projetos?", app.pendingForgetName.c_str());
        ImGui::Dummy({0.f, app.px(4.f)});
        ImGui::TextColored(theme::textMuted, "Os arquivos continuam na pasta.");
        ImGui::PopTextWrapPos();
        ImGui::Dummy({0.f, app.px(14.f)});
        const float btnW = app.px(124.f);
        const float btnH = app.px(34.f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - btnW * 2.f - app.px(8.f));
        if (ImGui::Button("Cancelar##forget_cancel", {btnW, btnH})) ImGui::CloseCurrentPopup();
        ImGui::SameLine(0.f, app.px(8.f));
        ImGui::PushStyleColor(ImGuiCol_Button, theme::warningBg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.28f, .13f, .13f, 1.f});
        ImGui::PushStyleColor(ImGuiCol_Text, theme::warning);
        ImGui::PushStyleColor(ImGuiCol_Border, theme::warning);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
        if (ImGui::Button("Tirar da lista##forget_confirm", {btnW, btnH})) {
            app.client.send({{"op", "esquecer"}, {"id", app.pendingForgetId}});
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        ImGui::EndPopup();
    }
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
    ImGui::Begin("##menu_root", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(2);

    const float sideW = std::clamp(std::round(viewport.x * 0.21f), app.px(216.f), app.px(252.f));
    renderSidebar(app, sideW);

    ImGui::SameLine(0.f, 0.f);
    const float padX = viewport.x < app.px(1100.f) ? app.px(20.f) : app.px(24.f);
    const float padY = viewport.y < app.px(650.f) ? app.px(16.f) : app.px(20.f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::background);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {padX, padY});
    ImGui::BeginChild("##content", {0.f, 0.f}, ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {app.px(8.f), app.px(5.f)});
    if (app.preparing.has_value()) renderPreparingScreen(app);
    else if (app.screen == Screen::Projects) renderProjectsScreen(app);
    else renderNewScreen(app);
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    renderForgetModal(app);
    ImGui::End();

    ImGui::Render();
    SDL_SetRenderDrawColorFloat(app.renderer, theme::background.x, theme::background.y, theme::background.z, 1.f);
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
            window = SDL_CreateWindow("UmbraCore Engine " VIGILIA_VERSION " | Projetos",
                                      opts.width, opts.height, SDL_WINDOW_BORDERLESS);
        } else {
            window = SDL_CreateWindow("UmbraCore Engine " VIGILIA_VERSION " | Projetos",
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
        std::fprintf(stderr, "UmbraCore Menu: %s\n", err.what());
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
