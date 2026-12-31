#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace venn {

namespace detail {

// Índice fracionário de `value` em células de `spacing`, limitado a [0, count]; nullopt fora dos extremos double e float32.
// A tolerância de 4 ulps no limite absorve o arredondamento do tamanho decimal, como na grade Python.
inline std::optional<double> cellCoord(double value, double origin, double spacing, uint32_t count) {
    const double end = origin + static_cast<double>(count) * spacing;
    const double low = std::min(origin, static_cast<double>(static_cast<float>(origin)));
    const double high = std::max(end, static_cast<double>(static_cast<float>(end)));
    const double lowTol = 4.0 * (std::nextafter(std::fabs(low), INFINITY) - std::fabs(low));
    const double highTol = 4.0 * (std::nextafter(std::fabs(high), INFINITY) - std::fabs(high));
    if (value < low - lowTol || value > high + highTol) return std::nullopt;
    return std::clamp((value - origin) / spacing, 0.0, static_cast<double>(count));
}

} // namespace detail

// Material pintado no chão: `id` identifica o tipo, `step` o som de passo e `dry`/`wet` o atrito seco e molhado.
struct TerrainMaterial {
    std::string id;
    std::string step;
    float dry;
    float wet;
    std::optional<glm::vec2> rolling{}; // Resistência de rodagem: seco (x), molhado (y).
};

// Apoio colhido sobre a grade: altura, normal geométrica, inclinação em graus e material do chão.
// Com paleta, `channels[k]` (índice na paleta, crescente) pesa `weights[k]` para k < `count`; `material`, `step`,
// `dry` e `wet` seguem o maior peso.
struct GroundSample {
    float height;
    glm::vec3 normal;
    float slope;
    std::string_view material;
    std::array<double, 18> weights{}; // Três cantos de seis materiais.
    float dry{};
    float wet{};
    std::string_view step{};
    std::array<uint8_t, 18> channels{};
    uint8_t count{};
};

// Retângulo de vértices [x,x+width) × [z,z+depth) a regravar, por linha. Bytes little-endian; vazio mantém o que há.
struct HeightRect {
    uint32_t x, z, width, depth;
    std::span<const std::byte> heights; // float32 por vértice.
    std::span<const std::byte> paint;   // HeightGrid::Paint por vértice.
};

// Grade de alturas de nx por nz células. Os vértices somam (nx+1)*(nz+1) e ficam por linha, no índice
// j*(nx+1)+i, com X crescendo em i e Z crescendo em j. `origin` é o canto mínimo da grade.
// `paint` tem uma amostra por vértice, no mesmo índice das alturas; vazio quando não há paleta.
struct HeightGrid {
    // Até seis materiais por amostra: índices na paleta e pesos com soma 255; vaga sem peso tem índice 0.
    struct Paint {
        std::array<uint8_t, 6> ids{};
        std::array<uint8_t, 6> weights{255};
    };
    static_assert(sizeof(Paint) == 12);
    // Materiais que os canais da malha de uma região desenham; `freeSlot` marca vaga.
    using Slots = std::array<uint8_t, 6>;
    static constexpr uint8_t freeSlot = 255;
    static constexpr uint32_t regionSide = 64; // Regiões por eixo que a tabela distingue (terrain_weights.py).

    glm::dvec2 origin;
    double spacing;
    uint32_t nx, nz;
    std::vector<float> heights;
    std::string material;
    std::vector<TerrainMaterial> palette{};
    std::vector<Paint> paint{};

    // Faixa de perfil em XZ com cota por vértice. Via usa `reach` como alcance; rio usa `reach` como meia largura.
    // Lago é polígono fechado de cota constante; `low`/`high` delimitam a AABB do filtro, já dilatada pelo alcance.
    struct Strip {
        std::string id;
        std::vector<glm::dvec2> path;
        std::vector<double> levels;
        double reach;
        bool lake;
        glm::dvec2 low;
        glm::dvec2 high;
    };
    std::vector<Strip> roads{};
    std::vector<Strip> waters{};

    // Nova disposição sobre a mesma malha de amostras: a amostra antiga (i, j) passa a (i+di, j+dj).
    struct Layout {
        glm::dvec2 origin;
        uint32_t nx, nz;
        int64_t di, dj;
    };

    struct CorridorMeasure { uint32_t pages{}, missing{}, obsolete{}; bool queued{}; };

    // Descritor do `.studio` que contém as alturas brutas: lido linha a linha, sem reabrir o caminho do pacote.
    struct FileSource {
        static constexpr uint32_t pageSide = 128;
        static constexpr size_t capacity = 64;
        struct Page {
            uint64_t key;
            uint64_t used;
            std::vector<float> heights;
        };
        std::ifstream file;
        std::streamoff heightOffset{};
        // Cache e estatísticas sob `lock`; acessos ao stream sob `io`. Nunca se toma `io` segurando `lock`.
        std::mutex lock;
        std::mutex io;
        std::vector<Page> pages;
        uint64_t clock{}, loads{}, evictions{}, blockingMisses{}, preloads{};
        // Pedido de pré-carga: página central (pi, pj), grade (nx, nz) e número de sequência.
        struct Request {
            uint32_t pi, pj, nx, nz;
            uint64_t seq;
            size_t cursor{};
        };
        struct Corridor {
            std::array<uint64_t, capacity / 2> keys{};
            size_t count{}, cursor{};
            uint32_t nx{}, nz{};
            bool dirty{};
            uint64_t revision{};
        };
        std::condition_variable_any cv;
        std::optional<Request> pending{};
        Corridor corridor{};
        uint64_t generation{};
        double latency{};
        std::optional<std::pair<uint32_t, uint32_t>> lastCenter{};
        // Recortes regravados, sob `io`: valem sobre o arquivo, que fica intacto.
        struct Edit {
            uint32_t x, z, width, depth;
            std::vector<float> heights;
        };
        std::vector<Edit> edits;
        // Depois de um resize o arquivo segue na disposição em que foi gravado: a amostra (i, j) da grade está em
        // (i-dx, j-dz) dele e só vale dentro de [x0,x1)×[z0,z1); fora, é zero até um recorte escrever. Sob `io`.
        struct Frame {
            int64_t dx, dz, x0, x1, z0, z1, row;
        };
        std::optional<Frame> frame{};
        uint64_t submitted{};
        bool working{};
        // Worker por último: é destruído primeiro e para antes dos dados que usa.
        std::jthread worker;

        // Lê `out` do byte `at` do arquivo, com a mesma verificação de bytes e finitude para toda leitura de altura.
        void readAt(std::streamoff at, std::span<float> out) {
            file.clear();
            if (!file.seekg(at, std::ios::beg)) throw std::runtime_error("Falha posicionando alturas em casa.studio");
            if (!file.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size_bytes())))
                throw std::runtime_error("Falha lendo alturas de casa.studio");
            if constexpr (std::endian::native == std::endian::big)
                for (float& h : out) h = std::bit_cast<float>(std::byteswap(std::bit_cast<uint32_t>(h)));
            if (std::ranges::any_of(out, [](float h) { return !std::isfinite(h); }))
                throw std::runtime_error("Altura não finita em casa.studio");
        }

        // Aplica os recortes à linha `j` lida a partir da coluna `x0`; chamado sob `io`.
        void overlay(uint32_t x0, uint32_t j, std::span<float> row) const {
            for (const Edit& e : edits) {
                if (j < e.z || j - e.z >= e.depth) continue;
                const uint32_t a = std::max(x0, e.x);
                const uint32_t b = uint32_t(std::min<size_t>(size_t(x0) + row.size(), size_t(e.x) + e.width));
                if (a < b) std::copy_n(e.heights.begin() + std::ptrdiff_t(size_t(j - e.z) * e.width + (a - e.x)), b - a,
                                       row.begin() + std::ptrdiff_t(a - x0));
            }
        }

        // Linha `j` da grade atual, de `nx` células, a partir da coluna `x0`, já com os recortes; chamado sob `io`.
        void readRow(uint32_t x0, uint32_t j, uint32_t nx, std::span<float> out) {
            if (!frame) {
                readAt(heightOffset + std::streamoff((uint64_t(j) * (uint64_t(nx) + 1) + x0) * sizeof(float)), out);
            } else {
                std::ranges::fill(out, 0.f);
                const Frame& f = *frame;
                const int64_t z = int64_t(j) - f.dz;
                const int64_t a = std::max(int64_t(x0) - f.dx, f.x0);
                const int64_t b = std::min(int64_t(x0) + int64_t(out.size()) - f.dx, f.x1);
                if (z >= f.z0 && z < f.z1 && a < b)
                    readAt(heightOffset + std::streamoff((z * f.row + a) * int64_t(sizeof(float))),
                           out.subspan(size_t(a + f.dx - int64_t(x0)), size_t(b - a)));
            }
            overlay(x0, j, out);
        }

        // Passa a grade de (nx, nz) para `next` sem reescrever o arquivo nem trazê-lo para a RAM.
        void resize(const Layout& next, uint32_t nx, uint32_t nz) {
            std::lock_guard io_guard(io);
            Frame moved = frame.value_or(Frame{0, 0, 0, int64_t(nx) + 1, 0, int64_t(nz) + 1, int64_t(nx) + 1});
            moved.dx += next.di;
            moved.dz += next.dj;
            moved.x0 = std::max(moved.x0, -moved.dx);
            moved.x1 = std::min(moved.x1, int64_t(next.nx) + 1 - moved.dx);
            moved.z0 = std::max(moved.z0, -moved.dz);
            moved.z1 = std::min(moved.z1, int64_t(next.nz) + 1 - moved.dz);
            std::vector<Edit> kept;
            kept.reserve(edits.size());
            for (const Edit& e : edits) {
                const int64_t a = std::max<int64_t>(0, e.x + next.di);
                const int64_t b = std::min<int64_t>(int64_t(next.nx) + 1, int64_t(e.x) + e.width + next.di);
                const int64_t c = std::max<int64_t>(0, e.z + next.dj);
                const int64_t d = std::min<int64_t>(int64_t(next.nz) + 1, int64_t(e.z) + e.depth + next.dj);
                if (a >= b || c >= d) continue;
                Edit cut{uint32_t(a), uint32_t(c), uint32_t(b - a), uint32_t(d - c),
                         std::vector<float>(size_t(b - a) * size_t(d - c))};
                for (int64_t z = c; z < d; ++z)
                    std::copy_n(e.heights.begin() + std::ptrdiff_t((z - next.dj - e.z) * e.width + (a - next.di - e.x)),
                                b - a, cut.heights.begin() + std::ptrdiff_t((z - c) * (b - a)));
                kept.push_back(std::move(cut));
            }
            std::lock_guard guard(lock);
            edits = std::move(kept);
            frame = moved;
            pages.clear();
            pending.reset();
            corridor = {};
            lastCenter.reset();
            ++generation;
            ++submitted; // O pedido em curso mediu a grade anterior.
        }

        // Guarda o recorte, solta os que ele cobre por inteiro e descarta as páginas que ele toca.
        void edit(Edit next) {
            std::lock_guard io_guard(io);
            std::erase_if(edits, [&](const Edit& e) {
                return e.x >= next.x && e.z >= next.z && e.x + e.width <= next.x + next.width &&
                       e.z + e.depth <= next.z + next.depth;
            });
            const Edit& e = edits.emplace_back(std::move(next));
            std::lock_guard guard(lock);
            std::erase_if(pages, [&](const Page& page) {
                const uint64_t x0 = uint64_t(uint32_t(page.key)) * pageSide, z0 = (page.key >> 32) * pageSide;
                return x0 < uint64_t(e.x) + e.width && e.x < x0 + pageSide && z0 < uint64_t(e.z) + e.depth && e.z < z0 + pageSide;
            });
            for (size_t k = 0; k < corridor.count; ++k) {
                const uint64_t x0 = uint64_t(uint32_t(corridor.keys[k])) * pageSide;
                const uint64_t z0 = (corridor.keys[k] >> 32) * pageSide;
                if (x0 < uint64_t(e.x) + e.width && e.x < x0 + pageSide &&
                    z0 < uint64_t(e.z) + e.depth && e.z < z0 + pageSide) {
                    corridor.dirty = true;
                    break;
                }
            }
            lastCenter.reset();
        }

        // Chave da página (pi, pj) de blocos de `pageSide` vértices.
        static uint64_t keyOf(uint32_t pi, uint32_t pj) { return (uint64_t(pj) << 32) | pi; }

        static float pageValue(const Page& page, uint32_t i, uint32_t j, uint32_t nx) {
            const uint32_t x0 = (i / pageSide) * pageSide;
            const uint32_t w = std::min(pageSide, nx + 1 - x0);
            return page.heights[size_t(j % pageSide) * w + i % pageSide];
        }

        static bool adjacent(uint32_t a, uint32_t b) { return a + 1 >= b && b + 1 >= a; }

        // Página de cache para `key` com LRU atualizado; chamado sob `lock`.
        Page* touch(uint64_t key) {
            ++clock;
            for (Page& page : pages) {
                if (page.key != key) continue;
                page.used = clock;
                return &page;
            }
            return nullptr;
        }

        // Presença de `key` no cache sem promover; chamado sob `lock`.
        bool contains(uint64_t key) const {
            return std::ranges::any_of(pages, [key](const Page& page) { return page.key == key; });
        }

        // Insere a página, descartando a de menor uso quando cheio; chamado sob `lock`. Descartar vizinho do último centro libera novo pedido.
        void publish(Page&& page) {
            page.used = clock;
            ++loads;
            if (pages.size() < capacity) {
                pages.push_back(std::move(page));
                return;
            }
            auto victim = std::ranges::min_element(pages, {}, &Page::used);
            if (lastCenter) {
                const uint32_t vi = uint32_t(victim->key), vj = uint32_t(victim->key >> 32);
                const auto [ci, cj] = *lastCenter;
                if (adjacent(vi, ci) && adjacent(vj, cj)) lastCenter.reset();
            }
            for (size_t k = 0; k < corridor.count; ++k)
                if (corridor.keys[k] == victim->key) corridor.dirty = true;
            *victim = std::move(page);
            ++evictions;
        }

        // Lê do arquivo a página (pi, pj) sem tocar no cache; chamado sob `io`.
        Page loadPage(uint32_t pi, uint32_t pj, uint32_t nx, uint32_t nz) {
            const uint32_t x0 = pi * pageSide, z0 = pj * pageSide;
            const uint32_t w = std::min(pageSide, nx + 1 - x0), h = std::min(pageSide, nz + 1 - z0);
            Page page{keyOf(pi, pj), 0, std::vector<float>(size_t(w) * h)};
            for (uint32_t row = 0; row < h; ++row) {
                readRow(x0, z0 + row, nx, std::span(page.heights).subspan(size_t(row) * w, w));
            }
            return page;
        }

        // Altura do vértice (i, j): hit sob `lock`; miss segura `io` para reconferir, ler sem `lock` e publicar.
        float height(uint32_t i, uint32_t j, uint32_t nx, uint32_t nz) {
            const uint64_t key = keyOf(i / pageSide, j / pageSide);
            {
                std::lock_guard guard(lock);
                if (const Page* page = touch(key)) return pageValue(*page, i, j, nx);
                ++blockingMisses;
            }
            // O worker publica segurando `io`: quem espera nele reencontra a página já no cache.
            std::lock_guard io_guard(io);
            {
                std::lock_guard guard(lock);
                if (const Page* page = touch(key)) return pageValue(*page, i, j, nx);
            }
            Page page = loadPage(i / pageSide, j / pageSide, nx, nz);
            const float value = pageValue(page, i, j, nx);
            std::lock_guard guard(lock);
            publish(std::move(page));
            return value;
        }

        // Escolhe uma página por vez; corredor tem prioridade sem cancelar os vizinhos do ponto.
        void run(std::stop_token st) {
            static constexpr std::array<std::pair<int, int>, 9> offsets{{{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}}};
            for (;;) {
                uint64_t key{}, gen{}, revision{};
                uint32_t nx{}, nz{};
                bool priority = false, selected = false;
                {
                    std::unique_lock guard(lock);
                    cv.wait(guard, st, [this] { return corridor.cursor < corridor.count || pending.has_value(); });
                    if (st.stop_requested()) return;
                    while (corridor.cursor < corridor.count && !selected) {
                        key = corridor.keys[corridor.cursor++];
                        if (!contains(key)) {
                            nx = corridor.nx; nz = corridor.nz;
                            revision = corridor.revision;
                            priority = selected = true;
                        }
                    }
                    while (!selected && pending) {
                        Request& req = *pending;
                        if (req.cursor == offsets.size()) { pending.reset(); break; }
                        const auto [di, dj] = offsets[req.cursor++];
                        const int64_t x = int64_t(req.pi) + di, z = int64_t(req.pj) + dj;
                        if (x < 0 || z < 0 || uint64_t(x) * pageSide > req.nx || uint64_t(z) * pageSide > req.nz)
                            continue;
                        key = keyOf(uint32_t(x), uint32_t(z));
                        if (contains(key)) continue;
                        nx = req.nx; nz = req.nz;
                        revision = req.seq;
                        selected = true;
                    }
                    if (!selected) continue;
                    gen = generation;
                    working = true;
                }
                {
                    std::lock_guard io_guard(io);
                    bool valid;
                    {
                        std::lock_guard guard(lock);
                        valid = generation == gen && !contains(key) &&
                            (priority ? corridor.revision == revision : pending && pending->seq == revision);
                        if (valid && !priority && corridor.cursor < corridor.count) {
                            --pending->cursor;
                            valid = false;
                        }
                    }
                    if (valid && !st.stop_requested()) {
                        const auto start = std::chrono::steady_clock::now();
                        std::optional<Page> page;
                        try {
                            page = loadPage(uint32_t(key), uint32_t(key >> 32), nx, nz);
                        } catch (const std::exception&) {
                            // Falha especulativa não bloqueia as páginas seguintes.
                        }
                        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                        if (page) {
                            std::lock_guard guard(lock);
                            publish(std::move(*page));
                            ++preloads;
                            if (priority) latency = std::max(elapsed, latency * .95);
                        } else if (priority) {
                            std::lock_guard guard(lock);
                            if (corridor.revision == revision) corridor.dirty = true;
                        }
                    }
                }
                std::lock_guard guard(lock);
                working = false;
            }
        }

        // Troca somente listas efetivamente diferentes ou invalidadas por edição/evicção.
        void queueCorridor(const Corridor& next, CorridorMeasure* measured) {
            std::lock_guard guard(lock);
            if (measured) {
                measured->pages = uint32_t(next.count);
                for (size_t i = 0; i < next.count; ++i) measured->missing += !contains(next.keys[i]);
            }
            if (!corridor.dirty && corridor.nx == next.nx && corridor.nz == next.nz &&
                corridor.count == next.count &&
                std::equal(corridor.keys.begin(), corridor.keys.begin() + corridor.count, next.keys.begin())) return;
            if (measured) {
                measured->queued = true;
                for (size_t i = corridor.cursor; i < corridor.count; ++i) {
                    const auto key = corridor.keys[i];
                    measured->obsolete += !contains(key) &&
                        std::find(next.keys.begin(),next.keys.begin()+next.count,key) == next.keys.begin()+next.count;
                }
            }
            const uint64_t revision = corridor.revision + 1;
            corridor = next;
            corridor.revision = revision;
            if (!worker.joinable()) worker = std::jthread([this](std::stop_token st) { run(st); });
            cv.notify_one();
        }

        // Pede pré-carga da página central (i, j) sem I/O na chamadora; repetir o mesmo centro é ignorado.
        void prefetch(uint32_t i, uint32_t j, uint32_t nx, uint32_t nz) {
            std::lock_guard guard(lock);
            const uint32_t pi = i / pageSide, pj = j / pageSide;
            if (lastCenter && *lastCenter == std::pair(pi, pj)) return;
            lastCenter = std::pair(pi, pj);
            pending = Request{pi, pj, nx, nz, ++submitted};
            if (!worker.joinable()) worker = std::jthread([this](std::stop_token st) { run(st); });
            cv.notify_one();
        }

        // Instantâneo das estatísticas; `busy` vale com pedido pendente ou worker ocupado.
        struct Stats {
            uint64_t pages, loads, evictions, blockingMisses, preloads;
            bool busy;
        };
        Stats stats() {
            std::lock_guard guard(lock);
            return {static_cast<uint64_t>(pages.size()), loads, evictions, blockingMisses, preloads,
                    pending.has_value() || corridor.cursor < corridor.count || working};
        }
    };
    std::shared_ptr<FileSource> fileSource{};
    uint32_t region = 0; // Células por lado de região.
    std::vector<Slots> slots{}; // Linha de cada região, por `regionRow`.

    // Pede pré-carga da página do ponto `xz` sem I/O; ignora coordenadas inválidas, grades em RAM e grades sem fonte.
    void prefetch(glm::dvec2 xz) const {
        if (!heights.empty() || !fileSource || !std::isfinite(xz.x) || !std::isfinite(xz.y)) return;
        const auto cx = detail::cellCoord(xz.x, origin.x, spacing, nx);
        const auto cz = detail::cellCoord(xz.y, origin.y, spacing, nz);
        if (!cx || !cz) return;
        const auto centre = [](uint32_t v, uint32_t count) {
            return std::min((v / FileSource::pageSide) * FileSource::pageSide + FileSource::pageSide / 2, count);
        };
        fileSource->prefetch(centre(uint32_t(*cx), nx), centre(uint32_t(*cz), nz), nx, nz);
    }

    enum class Availability { Ready, Pending, Failed };

    // A polilinha global prioriza as páginas de apoio antes dos vizinhos especulativos.
    void prefetchCorridor(std::span<const glm::dvec2> xz, double halfWidth, CorridorMeasure* measured = nullptr) const {
        if (!heights.empty() || !fileSource || xz.empty() || !std::isfinite(halfWidth) || halfWidth < 0 ||
            !std::isfinite(spacing) || spacing <= 0 || !std::isfinite(origin.x) || !std::isfinite(origin.y)) return;
        for (const auto& p : xz)
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) return;
        const auto cx = detail::cellCoord(xz.front().x, origin.x, spacing, nx);
        const auto cz = detail::cellCoord(xz.front().y, origin.y, spacing, nz);
        if (!cx || !cz) return;

        constexpr double side = FileSource::pageSide;
        FileSource::Corridor next{};
        next.nx = nx; next.nz = nz;
        const double margin = halfWidth / spacing + 1.0;
        const auto add = [&](int64_t x, int64_t z) {
            if (x < 0 || z < 0 || uint64_t(x) > nx / FileSource::pageSide ||
                uint64_t(z) > nz / FileSource::pageSide) return;
            const uint64_t key = FileSource::keyOf(uint32_t(x), uint32_t(z));
            if (std::find(next.keys.begin(), next.keys.begin() + next.count, key) ==
                next.keys.begin() + next.count && next.count < next.keys.size())
                next.keys[next.count++] = key;
        };
        const auto scan = [&](glm::dvec2 a, glm::dvec2 b) {
            const auto page = [&](double v, uint32_t limit) {
                return int64_t(std::clamp(v, 0.0, double(limit)) / side);
            };
            const int64_t cx = page(a.x, nx), cz = page(a.y, nz);
            const int64_t xmin = page(std::min(a.x, b.x) - margin, nx);
            const int64_t xmax = page(std::max(a.x, b.x) + margin, nx);
            const int64_t zmin = page(std::min(a.y, b.y) - margin, nz);
            const int64_t zmax = page(std::max(a.y, b.y) + margin, nz);
            add(cx, cz);
            // Anéis limitados pelo orçamento mesmo quando a largura cobre o mundo inteiro.
            for (int64_t r = 1; r <= int64_t(next.keys.size()) && next.count < next.keys.size(); ++r) {
                for (int64_t dz = -r; dz <= r && next.count < next.keys.size(); ++dz)
                    for (int64_t dx = -r; dx <= r && next.count < next.keys.size(); ++dx) {
                        if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                        const int64_t x = cx + dx, z = cz + dz;
                        if (x >= xmin && x <= xmax && z >= zmin && z <= zmax) add(x, z);
                    }
                if (cx - r <= xmin && cx + r >= xmax && cz - r <= zmin && cz + r >= zmax) break;
            }
        };
        glm::dvec2 a{*cx, *cz};
        scan(a, a);
        double remaining = side * double(FileSource::capacity / 2);
        for (size_t k = 1; k < xz.size() && remaining > 0 && next.count < next.keys.size(); ++k) {
            const glm::dvec2 target = (xz[k] - origin) / spacing;
            if (!std::isfinite(target.x) || !std::isfinite(target.y)) break;
            double edge = 1.;
            for (int axis = 0; axis < 2; ++axis) {
                const double limit = axis == 0 ? double(nx) : double(nz);
                if (target[axis] < 0.) edge = std::min(edge, (0. - a[axis]) / (target[axis] - a[axis]));
                else if (target[axis] > limit) edge = std::min(edge, (limit - a[axis]) / (target[axis] - a[axis]));
            }
            const glm::dvec2 delta = (target - a) * edge;
            const double length = std::hypot(delta.x, delta.y);
            if (length == 0) {
                if (edge < 1.) break;
                continue;
            }
            const double travel = std::min(length, remaining);
            const size_t steps = size_t(std::ceil(travel / (side * .5)));
            const glm::dvec2 start = a;
            for (size_t s = 1; s <= steps && next.count < next.keys.size(); ++s) {
                const glm::dvec2 b = start + delta * ((travel * double(s) / double(steps)) / length);
                scan(a, b);
                a = b;
            }
            remaining -= travel;
            if (edge < 1.) break;
        }
        if (next.count) fileSource->queueCorridor(next,measured);
    }

    double prefetchLatencySeconds() const {
        if (!heights.empty() || !fileSource) return 0.0;
        std::lock_guard guard(fileSource->lock);
        return fileSource->latency;
    }

    // Depois de prefetch: só aguarda as páginas dos quatro vértices que sample() vai ler.
    // Fora da grade não há E/S; cabe à consulta de apoio decidir se existe piso construído.
    Availability availability(glm::dvec2 xz) const {
        if (!heights.empty() || !fileSource) return Availability::Ready;
        const auto cx = detail::cellCoord(xz.x, origin.x, spacing, nx);
        const auto cz = detail::cellCoord(xz.y, origin.y, spacing, nz);
        if (!cx || !cz) return Availability::Ready;
        const auto i = std::min(uint32_t(*cx), nx - 1);
        const auto j = std::min(uint32_t(*cz), nz - 1);
        constexpr auto side = FileSource::pageSide;
        auto& source = *fileSource;
        std::lock_guard lock(source.lock);
        for (uint32_t x = i / side; x <= (i + 1) / side; ++x)
            for (uint32_t z = j / side; z <= (j + 1) / side; ++z)
                if (!source.touch(FileSource::keyOf(x,z)))
                    return source.pending || source.corridor.cursor < source.corridor.count || source.working
                        ? Availability::Pending : Availability::Failed;
        return Availability::Ready;
    }

    // Profundidade da água acima de `floor` em `xz`; zero fora de rios e lagos.
    double waterDepth(glm::dvec2 xz, double floor) const {
        double depth = 0.0;
        for (const Strip& w : waters) {
            if (xz.x < w.low.x || xz.x > w.high.x || xz.y < w.low.y || xz.y > w.high.y) continue;
            double level;
            if (w.lake) {
                if (!insidePolygon(w.path, xz)) continue;
                level = w.levels.front();
            } else {
                const Hit hit = nearestOnPath(w, xz);
                if (hit.dist2 > w.reach * w.reach) continue;
                level = hit.level;
            }
            depth = std::max(depth, level - floor);
        }
        return depth;
    }

    // Altura bruta do vértice (i, j): da RAM, ou do descritor do pacote quando a RAM foi liberada.
    float rawHeight(uint32_t i, uint32_t j) const {
        if (heights.empty() && fileSource) return fileSource->height(i, j, nx, nz);
        return heights[size_t(j) * (size_t(nx) + 1) + i];
    }

    // Índices de vértice válidos incluem a borda terminal da grade.
    glm::dvec3 vertex(uint32_t i, uint32_t j) const {
        return {origin.x + double(i) * spacing, rawHeight(i, j), origin.y + double(j) * spacing};
    }

    // Lê em `out` as alturas brutas da linha `j` a partir do vértice `i`: do descritor do pacote quando houver, senão da RAM.
    void readHeightRow(uint32_t i, uint32_t j, std::span<float> out) const {
        if (out.empty()) throw std::invalid_argument("Leitura de altura sem saída");
        if (i > nx || j > nz || out.size() > size_t(nx) + 1 - i)
            throw std::out_of_range("Leitura de altura fora da linha da grade");
        if (!fileSource) {
            const size_t start = size_t(j) * (size_t(nx) + 1) + i;
            std::copy_n(heights.begin() + std::ptrdiff_t(start), out.size(), out.begin());
            return;
        }
        FileSource& source = *fileSource;
        std::lock_guard guard(source.io);
        source.readRow(i, j, nx, out);
    }

    // Recusa a disposição antes de qualquer escrita.
    void check(const Layout& next) const {
        const auto fail = [](const char* why) { throw std::invalid_argument(std::string("Grade de terreno nova ") + why); };
        constexpr auto limit = std::numeric_limits<uint32_t>::max();
        if (!next.nx || !next.nz || next.nx == limit || next.nz == limit) fail("sem extensão representável");
        const auto representable = [](double v) { return std::fabs(v) <= double(std::numeric_limits<float>::max()); };
        for (const double v : {next.origin.x, next.origin.y, next.origin.x + double(next.nx) * spacing,
                               next.origin.y + double(next.nz) * spacing})
            if (!representable(v)) fail("com extremos fora de float32");
        const glm::dvec2 moved = (origin - next.origin) / spacing;
        if (!(std::fabs(moved.x - double(next.di)) <= 1e-6 && std::fabs(moved.y - double(next.dj)) <= 1e-6))
            fail("fora da malha de amostras");
    }

    // Leva alturas e pintura para a disposição nova sem trazer o terreno do pacote para a RAM. Amostra inédita nasce
    // neutra: aplique em seguida os recortes das regiões novas. Chame na linha que consulta a grade.
    void resize(const Layout& next) {
        check(next);
        const size_t cols = size_t(next.nx) + 1;
        const int64_t i0 = std::max<int64_t>(0, next.di), i1 = std::min<int64_t>(int64_t(cols), int64_t(nx) + 1 + next.di);
        const int64_t j0 = std::max<int64_t>(0, next.dj);
        const int64_t j1 = std::min<int64_t>(int64_t(next.nz) + 1, int64_t(nz) + 1 + next.dj);
        const auto shifted = [&](const auto& values) {
            std::remove_cvref_t<decltype(values)> out;
            if (values.empty()) return out;
            out.resize(cols * (size_t(next.nz) + 1));
            for (int64_t j = j0; j < j1 && i0 < i1; ++j)
                std::copy_n(values.begin() + std::ptrdiff_t((j - next.dj) * (int64_t(nx) + 1) + i0 - next.di), i1 - i0,
                            out.begin() + std::ptrdiff_t(j * int64_t(cols) + i0));
            return out;
        };
        auto movedPaint = shifted(paint);
        auto movedHeights = shifted(heights);
        if (heights.empty() && fileSource) fileSource->resize(next, nx, nz);
        paint = std::move(movedPaint);
        heights = std::move(movedHeights);
        origin = next.origin;
        nx = next.nx;
        nz = next.nz;
        ++geometryRevision_;
        reslot();
    }

    // Recusa o recorte antes de qualquer escrita; com `next`, contra a disposição que `resize` ainda vai aplicar.
    // `materials` é o tamanho da paleta que `repalette` ainda vai aplicar.
    void check(const HeightRect& r, const Layout* next = nullptr, std::optional<size_t> materials = {}) const {
        const uint32_t nx = next ? next->nx : this->nx, nz = next ? next->nz : this->nz;
        const auto fail = [](const char* why) { throw std::invalid_argument(std::string("Recorte de terreno ") + why); };
        if (!r.width || !r.depth || r.x > nx || r.width > nx + 1 - r.x || r.z > nz || r.depth > nz + 1 - r.z)
            fail("fora da grade");
        const size_t count = size_t(r.width) * r.depth;
        if (!r.heights.empty()) {
            if (r.heights.size() != count * sizeof(float)) fail("com quantidade de alturas diferente");
            for (size_t i = 0; i < count; ++i)
                if (!std::isfinite(decoded(r.heights, i))) fail("com altura não finita");
        }
        if (r.paint.empty()) return;
        const size_t limit = materials.value_or(palette.size());
        if (!limit || (!materials && paint.empty()) || r.paint.size() != count * sizeof(Paint))
            fail("com pintura incompatível");
        for (size_t i = 0; i < count; ++i) {
            Paint sample;
            std::memcpy(&sample, r.paint.data() + i * sizeof(Paint), sizeof(Paint));
            unsigned total = 0;
            for (size_t k = 0; k < sample.ids.size(); ++k) {
                if (sample.weights[k] && sample.ids[k] >= limit) fail("com peso em material ausente");
                total += sample.weights[k];
            }
            if (total != 255) fail("com pesos diferentes de 255");
        }
    }

    // Troca o catálogo antes dos recortes que o usam: vazio apaga a pintura, e a primeira paleta a cria neutra.
    void repalette(std::vector<TerrainMaterial> next) {
        const bool fresh = paint.empty();
        palette = std::move(next);
        if (palette.empty()) paint = {};
        else if (fresh) paint.assign((size_t(nx) + 1) * (size_t(nz) + 1), Paint{});
        if (fresh || palette.empty()) reslot();
    }

    // Linha da região (rx, rz) na tabela do motor: contada no mundo, não na origem (terrain_grid.region_key).
    uint32_t regionRow(uint32_t rx, uint32_t rz) const {
        const double stride = double(region) * spacing;
        const int64_t x = int64_t(rx) + int64_t(std::floor(origin.x / stride + 1e-6));
        const int64_t z = int64_t(rz) + int64_t(std::floor(origin.y / stride + 1e-6));
        return uint32_t(z & (regionSide - 1)) * regionSide + uint32_t(x & (regionSide - 1));
    }

    // Recalcula as linhas pela pintura; falso quando alguma região passa de seis materiais.
    bool reslot() {
        slots.clear();
        if (paint.empty() || !region) return true;
        bool fits = true;
        for (uint32_t rz = 0; rz <= (nz - 1) / region; ++rz)
            for (uint32_t rx = 0; rx <= (nx - 1) / region; ++rx) fits &= canonicalSlots(rx, rz);
        return fits;
    }

    // Tabela do sombreador: x leva os materiais dos canais 0 a 3, um por byte, e y os dos canais 4 e 5.
    std::vector<glm::ivec4> soilRows() const {
        std::vector<glm::ivec4> rows(slots.size(), glm::ivec4(0));
        for (size_t i = 0; i < slots.size(); ++i) {
            const Slots& s = slots[i];
            rows[i].x = int(uint32_t(s[0]) | uint32_t(s[1]) << 8 | uint32_t(s[2]) << 16 | uint32_t(s[3]) << 24);
            rows[i].y = int(uint32_t(s[4]) | uint32_t(s[5]) << 8);
        }
        return rows;
    }

    // Regrava o recorte na fonte que colisão e consulta leem. Chame na linha que consulta a grade.
    void patch(const HeightRect& r) {
        check(r);
        const size_t row = size_t(nx) + 1;
        if (!r.paint.empty()) {
            for (uint32_t z = 0; z < r.depth; ++z)
                std::memcpy(&paint[size_t(r.z + z) * row + r.x], r.paint.data() + size_t(z) * r.width * sizeof(Paint),
                            size_t(r.width) * sizeof(Paint));
            updateSlots(r);
        }
        if (r.heights.empty()) return;
        std::vector<float> values(size_t(r.width) * r.depth);
        for (size_t i = 0; i < values.size(); ++i) values[i] = decoded(r.heights, i);
        if (heights.empty() && fileSource) fileSource->edit({r.x, r.z, r.width, r.depth, std::move(values)});
        else for (uint32_t z = 0; z < r.depth; ++z)
            std::copy_n(values.begin() + std::ptrdiff_t(size_t(z) * r.width), r.width,
                        heights.begin() + std::ptrdiff_t(size_t(r.z + z) * row + r.x));
        ++geometryRevision_;
    }

    void replaceRoads(const std::vector<Strip>& next) {
        roads = next;
        ++geometryRevision_;
    }

    // Só para a linha que publica/consulta a grade. O worker recebe um instantâneo, não lê a revisão diretamente.
    uint64_t geometryRevision() const noexcept { return geometryRevision_; }

    // Vértice com a altura bruta já lida; o perfil de via é aplicado sobre ela.
    glm::dvec3 supportVertex(uint32_t i, uint32_t j, float rawHeight) const {
        double y = rawHeight;
        const glm::dvec2 xz{origin.x + double(i) * spacing, origin.y + double(j) * spacing};
        if (!roads.empty()) {
            double dhdx = 0.0, dhdz = 0.0;
            applyRoad(xz, y, dhdx, dhdz);
        }
        return {xz.x, y, xz.y};
    }

    glm::dvec3 supportVertex(uint32_t i, uint32_t j) const {
        return supportVertex(i, j, float(vertex(i, j).y));
    }

    // Mesmo perfil de apoio, sem abrir a página em caso de falta.
    std::optional<glm::dvec3> supportVertexResident(uint32_t i, uint32_t j) const {
        if (!heights.empty() || !fileSource) return supportVertex(i,j);
        float raw;
        {
            auto& source = *fileSource;
            constexpr auto side = FileSource::pageSide;
            std::lock_guard guard(source.lock);
            const auto* page = source.touch(FileSource::keyOf(i/side,j/side));
            if (!page) return std::nullopt;
            raw = FileSource::pageValue(*page,i,j,nx);
        }
        return supportVertex(i,j,raw);
    }

    // Apoio sob `xz`, ou nullopt fora da grade e para coordenadas não finitas. Na borda máxima vale a última célula.
    std::optional<GroundSample> sample(glm::dvec2 xz) const { return sampleImpl(xz, false); }

    // Uma coleta dos quatro vértices sob o lock do cache; falta uma página => não toca o arquivo.
    std::optional<GroundSample> sampleResident(glm::dvec2 xz) const { return sampleImpl(xz, true); }

    uint64_t geometryRevision_ = 0;

private:
    std::optional<GroundSample> sampleImpl(glm::dvec2 xz, bool residentOnly) const {
        if (!std::isfinite(xz.x) || !std::isfinite(xz.y)) return std::nullopt;
        const auto cx = detail::cellCoord(xz.x, origin.x, spacing, nx);
        const auto cz = detail::cellCoord(xz.y, origin.y, spacing, nz);
        if (!cx || !cz) return std::nullopt;
        const double fx = *cx;
        const double fz = *cz;

        const size_t i = std::min(static_cast<size_t>(std::floor(fx)), static_cast<size_t>(nx) - 1);
        const size_t j = std::min(static_cast<size_t>(std::floor(fz)), static_cast<size_t>(nz) - 1);
        const double u = fx - static_cast<double>(i);
        const double v = fz - static_cast<double>(j);

        const size_t row = static_cast<size_t>(nx) + 1;
        const size_t a = j * row + i, b = a + 1, c = (j + 1) * row + i, d = c + 1;
        std::array<double, 4> heightsAtCorner;
        if (residentOnly && heights.empty() && fileSource) {
            auto& source = *fileSource;
            constexpr auto side = FileSource::pageSide;
            std::lock_guard guard(source.lock);
            uint64_t last = std::numeric_limits<uint64_t>::max();
            const FileSource::Page* page = nullptr;
            for (uint32_t k = 0; k < heightsAtCorner.size(); ++k) {
                const uint32_t x = uint32_t(i) + (k & 1), z = uint32_t(j) + (k >> 1);
                const uint64_t key = FileSource::keyOf(x / side, z / side);
                if (key != last) {
                    page = source.touch(key);
                    if (!page) return std::nullopt;
                    last = key;
                }
                heightsAtCorner[k] = FileSource::pageValue(*page, x, z, nx);
            }
        } else {
            for (uint32_t k = 0; k < heightsAtCorner.size(); ++k)
                heightsAtCorner[k] = rawHeight(uint32_t(i) + (k & 1), uint32_t(j) + (k >> 1));
        }
        const auto [A, B, C, D] = heightsAtCorner;

        // Vértices do triângulo e pesos baricêntricos correspondentes, na mesma ordem.
        std::array<size_t, 3> corner;
        std::array<double, 3> coef;
        double h;
        double dhdx, dhdz;
        if (u + v <= 1.0) {
            h = A + u * (B - A) + v * (C - A);
            dhdx = (B - A) / spacing;
            dhdz = (C - A) / spacing;
            corner = {a, b, c};
            coef = {1.0 - u - v, u, v};
        } else {
            h = D + (1.0 - u) * (C - D) + (1.0 - v) * (B - D);
            dhdx = (D - C) / spacing;
            dhdz = (D - B) / spacing;
            corner = {d, c, b};
            coef = {u + v - 1.0, 1.0 - u, 1.0 - v};
        }

        // Via sobre o solo: a faixa mais próxima dentro do alcance substitui altura e gradiente.
        if (!roads.empty()) applyRoad(xz, h, dhdx, dhdz);

        // Normaliza em double: a norma em float pode estourar para gradientes grandes e zerar o vetor.
        const glm::vec3 normal(glm::normalize(glm::dvec3(-dhdx, 1.0, -dhdz)));
        const float slope = glm::degrees(std::acos(std::clamp(normal.y, -1.f, 1.f)));
        GroundSample out{static_cast<float>(h), normal, slope, std::string_view(material)};
        if (palette.empty()) return out;

        for (size_t n = 0; n < 3; ++n) {
            const Paint& p = paint[corner[n]];
            for (size_t s = 0; s < p.ids.size(); ++s) {
                if (!p.weights[s]) continue;
                size_t k = 0;
                while (k < out.count && out.channels[k] < p.ids[s]) ++k;
                if (k == out.count || out.channels[k] != p.ids[s]) {
                    for (size_t m = out.count++; m > k; --m) {
                        out.channels[m] = out.channels[m - 1];
                        out.weights[m] = out.weights[m - 1];
                    }
                    out.channels[k] = p.ids[s];
                    out.weights[k] = 0.0;
                }
                out.weights[k] += coef[n] * p.weights[s] / 255.0;
            }
        }
        double dry = 0.0, wet = 0.0, most = -1.0;
        size_t best = 0;
        for (size_t k = 0; k < out.count; ++k) {
            const size_t at = out.channels[k];
            const double w = out.weights[k];
            dry += w * palette[at].dry;
            wet += w * palette[at].wet;
            if (w > most || (w == most && palette[at].id < palette[best].id)) {
                most = w;
                best = at;
            }
        }
        out.material = palette[best].id;
        out.step = palette[best].step;
        out.dry = static_cast<float>(dry);
        out.wet = static_cast<float>(wet);
        return out;
    }

private:
    // Materiais com peso nos vértices fechados da região, bordas inclusive.
    std::array<bool, 256> present(uint32_t rx, uint32_t rz) const {
        std::array<bool, 256> found{};
        const size_t row = size_t(nx) + 1;
        const uint32_t x1 = std::min(rx * region + region, nx), z1 = std::min(rz * region + region, nz);
        for (uint32_t z = rz * region; z <= z1; ++z)
            for (uint32_t x = rx * region; x <= x1; ++x) {
                const Paint& p = paint[size_t(z) * row + x];
                for (size_t k = 0; k < p.ids.size(); ++k)
                    if (p.weights[k]) found[p.ids[k]] = true;
            }
        return found;
    }

    Slots& slotsAt(uint32_t rx, uint32_t rz) {
        const uint32_t at = regionRow(rx, rz);
        if (at >= slots.size()) slots.resize(at + 1, Slots{0, 1, 2, 3, 4, 5});
        return slots[at];
    }

    // A linha de terrain_weights.region_slots: identidade abaixo do sexto material, senão os presentes em ordem.
    // Com mais de seis, mantém os seis primeiros e devolve falso.
    bool canonicalSlots(uint32_t rx, uint32_t rz) {
        const auto found = present(rx, rz);
        Slots next;
        next.fill(freeSlot);
        size_t used = 0, total = 0, last = 0;
        for (size_t k = 0; k < found.size(); ++k) {
            if (!found[k]) continue;
            last = k;
            ++total;
            if (used < next.size()) next[used++] = uint8_t(k);
        }
        if (last < next.size()) next = {0, 1, 2, 3, 4, 5};
        slotsAt(rx, rz) = next;
        return total <= next.size();
    }

    // Região coberta pelo recorte, como a publicação a manda, ganha a linha canônica: é a da malha nova. Num
    // recorte parcial (pincel), os canais já desenhados ficam e o material novo toma uma vaga ou o canal de um
    // que sumiu da região; o sétimo não se desenha, e a gravação o recusa.
    void updateSlots(const HeightRect& r) {
        if (!region) return;
        const size_t row = size_t(nx) + 1;
        const auto last = [this](uint32_t v, uint32_t count) { return std::min(v / region, (count - 1) / region); };
        const auto first = [this](uint32_t v) { return v ? (v - 1) / region : 0u; };
        for (uint32_t rz = first(r.z); rz <= last(r.z + r.depth - 1, nz); ++rz)
            for (uint32_t rx = first(r.x); rx <= last(r.x + r.width - 1, nx); ++rx) {
                const uint32_t x0 = rx * region, z0 = rz * region;
                const uint32_t x1 = std::min(x0 + region, nx), z1 = std::min(z0 + region, nz);
                if (r.x <= x0 && r.z <= z0 && r.x + r.width > x1 && r.z + r.depth > z1) {
                    canonicalSlots(rx, rz);
                    continue;
                }
                Slots& drawn = slotsAt(rx, rz);
                std::optional<std::array<bool, 256>> found;
                for (uint32_t z = std::max(z0, r.z); z <= std::min(z1, r.z + r.depth - 1); ++z)
                    for (uint32_t x = std::max(x0, r.x); x <= std::min(x1, r.x + r.width - 1); ++x) {
                        const Paint& p = paint[size_t(z) * row + x];
                        for (size_t k = 0; k < p.ids.size(); ++k) {
                            if (!p.weights[k] || std::ranges::find(drawn, p.ids[k]) != drawn.end()) continue;
                            auto slot = std::ranges::find(drawn, freeSlot);
                            if (slot == drawn.end()) {
                                if (!found) found = present(rx, rz);
                                slot = std::ranges::find_if(drawn, [&](uint8_t id) { return !(*found)[id]; });
                            }
                            if (slot != drawn.end()) *slot = p.ids[k];
                        }
                    }
            }
    }

    static float decoded(std::span<const std::byte> bytes, size_t index) {
        uint32_t raw;
        std::memcpy(&raw, bytes.data() + index * sizeof(raw), sizeof(raw));
        if constexpr (std::endian::native == std::endian::big) raw = std::byteswap(raw);
        return std::bit_cast<float>(raw);
    }

    // Projeção no segmento mais próximo de `s`; no empate vence o primeiro segmento.
    struct Hit {
        double dist2 = std::numeric_limits<double>::infinity();
        double level = 0.0;
        double dhds = 0.0;
        glm::dvec2 dir{};
    };

    static Hit nearestOnPath(const Strip& s, glm::dvec2 p) {
        Hit best;
        for (size_t k = 0; k + 1 < s.path.size(); ++k) {
            const glm::dvec2 a = s.path[k];
            const glm::dvec2 e = s.path[k + 1] - a;
            const double len2 = glm::dot(e, e);
            const double t = std::clamp(glm::dot(p - a, e) / len2, 0.0, 1.0);
            const glm::dvec2 q = a + t * e;
            const double d2 = glm::dot(p - q, p - q);
            if (d2 < best.dist2) {
                const double len = std::sqrt(len2);
                const double dz = s.levels[k + 1] - s.levels[k];
                best.dist2 = d2;
                best.level = s.levels[k] + t * dz;
                best.dhds = dz / len;
                best.dir = e / len;
            }
        }
        return best;
    }

    // Ponto dentro do polígono pela paridade de cruzamentos; o fechamento é o par último-primeiro.
    static bool insidePolygon(const std::vector<glm::dvec2>& poly, glm::dvec2 p) {
        bool in = false;
        for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
            const glm::dvec2 a = poly[i], b = poly[j];
            if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
        }
        return in;
    }

    // Substitui altura e gradiente pela faixa de via mais próxima dentro do alcance; empate vence o menor ID.
    void applyRoad(glm::dvec2 xz, double& h, double& dhdx, double& dhdz) const {
        const Strip* best = nullptr;
        Hit bestHit;
        for (const Strip& r : roads) {
            if (xz.x < r.low.x || xz.x > r.high.x || xz.y < r.low.y || xz.y > r.high.y) continue;
            const Hit hit = nearestOnPath(r, xz);
            if (hit.dist2 > r.reach * r.reach) continue;
            if (!best || hit.dist2 < bestHit.dist2 || (hit.dist2 == bestHit.dist2 && r.id < best->id)) {
                best = &r;
                bestHit = hit;
            }
        }
        if (!best) return;
        h = bestHit.level;
        dhdx = bestHit.dhds * bestHit.dir.x;
        dhdz = bestHit.dhds * bestHit.dir.y;
    }
};

} // namespace venn
