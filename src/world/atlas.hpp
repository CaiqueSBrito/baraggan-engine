#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace venn {
// IDs lógicos do atlas de casa: são eles que vértices, lotes e acabamentos guardam. A vaga na GPU é outra coisa.
// O teto é o de camadas de um array de imagens nas GPUs de mesa; light.slang repete como atlasLayers.
constexpr uint32_t atlasLayerLimit = 2048;
// Linhas livres da tabela da GPU depois das camadas, uma por região de solo pintado.
constexpr uint32_t soilRegionLimit = 4096;
constexpr uint32_t atlasSide = 1024, thumbnailSide = 256;

// Cadeia completa de mips em BC7: 16 bytes por bloco 4x4, até o nível de 1x1.
constexpr size_t chainBytes(uint32_t width, uint32_t height) {
    size_t bytes = 0;
    for (;; width /= 2, height /= 2) {
        const uint32_t w = std::max(width,1u), h = std::max(height,1u);
        bytes += size_t((w+3)/4)*((h+3)/4)*16;
        if (width <= 1 && height <= 1) return bytes;
    }
}
// Cor seguida da normal.
constexpr size_t atlasPairBytes(uint32_t side) { return 2*chainBytes(side,side); }

// Bytes de camadas em memória ou num trecho de arquivo. Vive enquanto alguma camada puder ser relida.
class AtlasSource {
public:
    explicit AtlasSource(std::vector<std::byte> bytes) : length(bytes.size()), memory(std::move(bytes)) {}
    // Assume o arquivo já aberto: o pacote pode ser trocado por rename enquanto a cena existe.
    AtlasSource(std::ifstream file, uint64_t base, uint64_t size) : base(base), length(size), file(std::move(file)) {}
    uint64_t size() const { return length; }
    bool read(uint64_t at, void* out, uint64_t bytes) {
        if (at > length || bytes > length-at) return false;
        if (!memory.empty()) {
            std::memcpy(out,memory.data()+at,bytes);
            return true;
        }
        const std::lock_guard guard(lock);
        file.clear();
        file.seekg(std::streamoff(base+at));
        return bool(file.read(static_cast<char*>(out),std::streamsize(bytes)));
    }

private:
    uint64_t base{}, length{};
    std::vector<std::byte> memory;
    std::ifstream file;
    std::mutex lock;
};

using AtlasDigest = std::array<uint8_t,16>;

// Uma camada nova ou substituída no bloco TXL1 (scene/atlas.py).
struct AtlasRow {
    uint32_t id, flags, high; // `high`: 0, 2048 ou 4096.
    uint32_t detail;          // Primeira camada auxiliar ou de aproximação | quantas << 16; zero: nenhuma.
    uint64_t offset, bytes;   // Desde o início do bloco: cor e normal 1024 e, com `high`, o par alto.
    AtlasDigest digest;
};
static_assert(sizeof(AtlasRow) == 48);

struct AtlasPatch {
    uint32_t total{}; // Camadas lógicas depois de aplicar.
    std::vector<AtlasRow> rows;
};

// `read(deslocamento, destino, bytes)` diz se havia os bytes. `known`: camadas que a cena já tem; acima delas,
// nenhuma pode faltar no bloco. Recusa por inteiro, antes de qualquer escrita.
template<class Read>
AtlasPatch parseAtlas(Read&& read, uint64_t size, uint32_t known) {
    const auto require = [](bool valid, const char* what) {
        if (!valid) throw std::invalid_argument(std::string("Texturas do atlas inválidas: ")+what);
    };
    struct { char magic[4]; uint32_t version, count, total; } head{};
    static_assert(sizeof(head) == 16);
    require(size >= sizeof(head) && read(0,&head,sizeof(head)) && !std::memcmp(head.magic,"TXL1",4) &&
            head.version == 1,"cabeçalho");
    require(head.total && head.total <= atlasLayerLimit,"camadas além do limite do atlas");
    const uint64_t table = sizeof(head) + uint64_t(head.count)*sizeof(AtlasRow);
    require(head.count <= head.total && table <= size,"diretório truncado");
    AtlasPatch patch{head.total,std::vector<AtlasRow>(head.count)};
    require(!head.count || read(sizeof(head),patch.rows.data(),table-sizeof(head)),"diretório truncado");
    const uint32_t count = std::max(known,head.total);
    uint32_t appended = 0;
    uint64_t next = 0;
    for (const auto& row : patch.rows) {
        require(row.id >= next && row.id < head.total,"camadas fora de ordem");
        next = uint64_t(row.id)+1;
        require(!row.flags && (row.high == 0 || row.high == 2048 || row.high == 4096),"variante desconhecida");
        const uint64_t expected = atlasPairBytes(atlasSide) + (row.high ? atlasPairBytes(row.high) : 0);
        require(row.offset % 16 == 0 && row.offset >= table && row.bytes == expected && row.offset <= size &&
                row.bytes <= size-row.offset,"faixa de textura");
        const uint32_t first = row.detail & 0xffffu, pages = row.detail >> 16;
        require(!row.detail || (first && pages && pages <= 12 && first+pages <= count),"páginas auxiliares");
        appended += row.id >= known;
    }
    require(head.total <= known || appended == head.total-known,"camada nova sem textura");
    return patch;
}
}
