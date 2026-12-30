#pragma once

#include "world_delta.hpp"
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace venn {
// Os spans só vivem durante a aplicação. A janela e a partida leem o mesmo diretório.
struct RegionPacket {
    std::vector<SectorKey> removed;
    std::vector<HeightRect> heights;
    std::vector<ExteriorBox> boxes;
    std::vector<HeightGrid::Strip> roads, waters;
    std::optional<Housing> housing;
    std::optional<std::vector<TerrainMaterial>> palette;
    WorldDelta delta{};

    RegionPacket(const nlohmann::json& meta, std::span<const std::byte> bytes) {
        const auto block = [&](size_t at, uint64_t count, size_t stride) {
            if (at > bytes.size() || count > (bytes.size()-at)/stride)
                throw std::runtime_error("Bloco regional truncado");
            return bytes.subspan(at,size_t(count)*stride);
        };
        delta.sectors = block(0,meta.at("sectors").get<size_t>(),1);
        size_t prefix = delta.sectors.size();
        if (const auto it = meta.find("textures"); it != meta.end()) {
            const size_t at = it->at("offset").get<size_t>();
            const auto count = it->at("bytes").get<size_t>();
            if (at < prefix || at%16 || !count) throw std::runtime_error("Texturas regionais inválidas");
            delta.textures = block(at,count,1);
            prefix = at+count;
        }
        if (const auto it = meta.find("layout"); it != meta.end()) {
            const auto [x,z] = it->at("origin").get<std::array<double,2>>();
            const auto [di,dj] = it->at("shift").get<std::array<int64_t,2>>();
            delta.layout = HeightGrid::Layout{{x,z},it->at("nx").get<uint32_t>(),it->at("nz").get<uint32_t>(),di,dj};
        }
        if (const auto it = meta.find("palette"); it != meta.end()) {
            palette = decodePalette(*it);
            delta.palette = &*palette;
        }
        for (const auto& key : meta.at("removed"))
            removed.push_back({key.at(0).get<int32_t>(),key.at(1).get<int32_t>(),key.at(2).get<uint32_t>()});
        delta.removed = removed;
        for (const auto& rect : meta.at("terrain")) {
            const auto [x,z,i,j] = rect.at("bounds").get<std::array<uint32_t,4>>();
            if (i < x || j < z || i-x == UINT32_MAX || j-z == UINT32_MAX)
                throw std::runtime_error("Retângulo de relevo inválido");
            const uint32_t width = i-x+1, depth = j-z+1;
            const auto count = uint64_t(width)*depth;
            const auto field = [&](const char* key, size_t stride) {
                const auto& offset = rect.at(key);
                if (offset.is_null()) return std::span<const std::byte>{};
                const auto at = offset.get<size_t>();
                if (at < prefix) throw std::runtime_error("Grade sobre o diretório regional");
                return block(at,count,stride);
            };
            heights.push_back({x,z,width,depth,field("offset",4),field("weights",12)});
        }
        delta.heights = heights;
        if (const auto outside = meta.find("exterior"); outside != meta.end()) {
            for (const auto& item : outside->at("boxes")) {
                const auto [x,y,z] = item.at("center").get<std::array<float,3>>();
                const auto [w,h,d] = item.at("size").get<std::array<float,3>>();
                const auto [u,v] = item.at("axis").get<std::array<float,2>>();
                boxes.push_back({{x,y,z},{w,h,d},{u,v},item.at("sound").get<uint8_t>()});
            }
            delta.exterior = ExteriorBodies{outside->at("first").get<uint32_t>(),boxes};
        }
        if (const auto homes = meta.find("housing"); homes != meta.end()) {
            housing = decodeHousing(*homes,bytes,delta.sectors.size());
            delta.housing = &*housing;
        }
        if (const auto strips = meta.find("strips"); strips != meta.end()) {
            decodeStrips(*strips,roads,waters);
            delta.roads = &roads;
            delta.waters = &waters;
        }
    }
    // `bytes` é o bloco regional inteiro; os texels de luz vêm depois dos `sectors` primeiros.
    static Housing decodeHousing(const nlohmann::json& meta, std::span<const std::byte> bytes, size_t sectors);
    static std::vector<TerrainMaterial> decodePalette(const nlohmann::json& meta);
    static void decodeStrips(const nlohmann::json& meta, std::vector<HeightGrid::Strip>& roads,
                             std::vector<HeightGrid::Strip>& waters);
};
} // namespace venn
