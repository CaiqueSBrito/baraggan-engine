#pragma once

#include "../audio/acoustics.hpp"
#include "housing.hpp"
#include "room.hpp"
#include "vg10.hpp"
#include "sectors.hpp"
#include <bitset>
#include <span>
#include <stdexcept>
#include <string>

namespace venn {
// Caixa do bairro como em Neighborhood.volumes(): coordenadas do pacote e tamanho inteiro.
struct ExteriorBox {
    glm::vec3 center, size;
    glm::vec2 axis;
    uint8_t sound;
};
// Os corpos do bairro fecham a tabela do VG10; `first` é o número de corpos das casas.
struct ExteriorBodies {
    uint32_t first;
    std::span<const ExteriorBox> boxes;
};
// Mudança aplicada à cena aberta, sem recarregar o pacote. Ver Renderer::apply.
struct WorldDelta {
    std::span<const std::byte> sectors{};   // sectors.write com tamanho 0.
    std::span<const SectorKey> removed{};
    std::span<const HeightRect> heights{};
    const std::vector<HeightGrid::Strip>* roads{};  // Nulo mantém.
    const std::vector<HeightGrid::Strip>* waters{};
    std::optional<ExteriorBodies> exterior{};
    const Housing* housing{}; // Nulo mantém as casas; presente, `exterior` traz o bairro inteiro.
    std::span<const std::byte> textures{};
    std::optional<HeightGrid::Layout> layout{};
    const std::vector<TerrainMaterial>* palette{};
};

inline void checkBoxes(std::span<const ExteriorBox> boxes) {
    for (const auto& box : boxes)
        if (!std::isfinite(glm::dot(box.center,box.center)+glm::dot(box.size,box.size)+glm::dot(box.axis,box.axis)) ||
            box.sound >= std::size(soundMaterials)) throw std::invalid_argument("Corpo do bairro inválido");
}

inline void checkExterior(const Room& room, size_t baseBodies, const ExteriorBodies& next) {
    if (next.first > baseBodies || baseBodies > room.bodies.size())
        throw std::invalid_argument("Corpos do bairro incompatíveis com a cena");
    checkBoxes(next.boxes);
}

// Troca os corpos [first,baseBodies); os que o Studio pôs depois ficam, com os donos renumerados.
inline void applyExterior(Room& room, size_t& baseBodies, const ExteriorBodies& next) {
    checkExterior(room,baseBodies,next);
    const size_t end = next.first+next.boxes.size();
    const auto replace = [&](auto& list, const auto& fill) {
        list.erase(list.begin()+std::ptrdiff_t(next.first),list.begin()+std::ptrdiff_t(baseBodies));
        list.insert(list.begin()+std::ptrdiff_t(next.first),next.boxes.size(),{});
        for (size_t i = 0; i < next.boxes.size(); ++i) list[next.first+i] = fill(next.boxes[i]);
    };
    // Vazios ou curtos antes de Studio::update, que os preenche.
    if (room.soundMaterials.size() >= baseBodies) replace(room.soundMaterials,[](const ExteriorBox& box) { return box.sound; });
    if (room.removed.size() >= baseBodies) replace(room.removed,[](const ExteriorBox&) { return uint8_t(0); });
    const glm::vec3 origin(room.frame.global());
    replace(room.bodies,[&](const ExteriorBox& box) {
        const glm::vec3 half = box.size*.5f;
        return Body{{box.center.x-origin.x,box.center.z-origin.z},{half.x,half.z},box.axis,
                    box.center.y-half.y,box.center.y+half.y};
    });
    for (auto& thing : room.things)
        if (thing.body >= 0 && size_t(thing.body) >= baseBodies) thing.body += int(end)-int(baseBodies);
    room.houseBodies = int(next.first);
    baseBodies = end;
}

// Quantos corpos do bairro fecham a tabela: a cena sabe depois do primeiro delta; antes dele, vale o `tail`.
inline int exteriorTail(const Room& room, size_t baseBodies, const Housing& next) {
    return room.houseBodies >= 0 ? int(baseBodies)-room.houseBodies : next.tail;
}

// Recusa antes de qualquer escrita o que o carregamento de casa.vig também recusaria.
inline void checkHousing(const Room& room, size_t baseBodies, const Housing& next,
                         const std::optional<ExteriorBodies>& exterior) {
    const auto require = [](bool valid, const char* what) {
        if (!valid) throw std::invalid_argument(std::string("Casas inválidas: ")+what);
    };
    const auto finite = [](auto value) { return std::isfinite(glm::dot(value,value)); };
    const auto level = [](float floor, float top) { return floor >= 0 && floor <= top && std::fmod(floor,3.f) == 0; };
    require(next.doors >= 0 && next.doors <= Room::maxDoors,"número de portas");
    const size_t doors = size_t(next.doors);
    const int tail = exterior ? int(exterior->boxes.size()) : exteriorTail(room,baseBodies,next);
    require(exterior || (tail >= 0 && size_t(tail) <= baseBodies && baseBodies <= room.bodies.size()),
            "sem os corpos do bairro nem como preservar os da cena");
    require(next.bodies.size() >= doors+4 &&
            next.bodies.size()+size_t(tail) <= 8192,"número de colisores");
    if (exterior) {
        require(exterior->first == next.bodies.size(),"o bairro não começa depois dos corpos das casas");
        checkBoxes(exterior->boxes);
    }
    for (const auto& b : next.bodies)
        require(finite(b.center) && finite(b.half) && finite(b.axis) && finite(glm::vec2(b.bottom,b.top)) &&
                b.half.x >= 0 && b.half.y >= 0 && b.top >= b.bottom,"colisor");
    require(next.latchLeft.size() == doors,"lado dos trincos");
    require(next.motion.size() == doors+2 && next.motion[doors] == 121 && next.motion[doors+1] == 122,"slots de movimento");
    std::bitset<Room::maxDoors+1> used;
    for (size_t i = 0; i < doors; ++i) {
        const size_t slot = next.motion[i];
        require(slot >= 1 && slot <= Room::maxDoors && !used[slot],"slot de porta");
        used.set(slot);
    }
    require(next.zones.size() <= 1024,"número de ambientes");
    for (const auto& z : next.zones)
        require(!z.name[47] && finite(z.low) && finite(z.high) && z.high.x > z.low.x && z.high.y > z.low.y &&
                level(z.floor,12),"ambiente");
    require(next.slabs.size() <= 16384,"número de lajes");
    for (const auto& s : next.slabs)
        require(finite(s.low) && finite(s.high) && finite(glm::vec2(s.bottom,s.top)) && s.low.x < s.high.x &&
                s.low.y < s.high.y && s.bottom < s.top,"laje");
    const auto flight = [&](glm::vec4 r) {
        return finite(r) && r.y-r.x >= .65f-1e-5f && r.w-r.z >= 3.f-1e-5f;
    };
    require(next.flights.size() <= 64,"número de lances");
    bool initial = next.stairs == glm::vec4(0);
    require(initial || flight(next.stairs),"lance inicial");
    for (size_t i = 0; i < next.flights.size(); ++i) {
        const auto& f = next.flights[i];
        require(flight(f.rect) && level(f.floor,9),"lance");
        for (size_t j = 0; j < i; ++j) {
            const auto& o = next.flights[j];
            require(o.floor != f.floor || o.rect.x >= f.rect.y || f.rect.x >= o.rect.y || o.rect.z >= f.rect.w ||
                    f.rect.z >= o.rect.w,"lances sobrepostos");
        }
        initial = initial || (f.floor == 0 && f.rect == next.stairs);
    }
    require(initial,"o lance inicial não está entre os lances");
    if (next.clues) for (const auto& point : *next.clues) require(finite(point),"pista");
    require(!next.volumes.empty() && next.volumes.size() <= volumeLimit,"número de volumes de luz");
    for (const auto& v : next.volumes) require(finite(v.origin) && v.width >= 2 && v.depth >= 2,"volume de luz");
    for (const auto& field : next.fields)
        require(field.volume < next.volumes.size() && !field.texels.empty() &&
                field.texels.size() % (size_t(next.volumes[field.volume].width)*next.volumes[field.volume].depth*24*4) == 0,
                "texels de luz");
}

// Troca as tabelas das casas e o bairro que vem depois delas; Studio::update repõe o que a cena acrescenta.
inline void applyHousing(Room& room, size_t& baseBodies, const Housing& next, const std::optional<ExteriorBodies>& exterior) {
    checkHousing(room,baseBodies,next,exterior);
    // O fim preservado já está nas coordenadas da vista.
    std::vector<Body> kept;
    std::vector<uint8_t> keptSounds;
    if (!exterior) {
        const size_t first = baseBodies-size_t(exteriorTail(room,baseBodies,next));
        kept.assign(room.bodies.begin()+std::ptrdiff_t(first),room.bodies.begin()+std::ptrdiff_t(baseBodies));
        if (room.soundMaterials.size() >= baseBodies)
            keptSounds.assign(room.soundMaterials.begin()+std::ptrdiff_t(first),
                              room.soundMaterials.begin()+std::ptrdiff_t(baseBodies));
    }
    const glm::vec3 origin(room.frame.global());
    const glm::vec2 flat{origin.x,origin.z};
    const glm::vec4 rect{origin.x,origin.x,origin.z,origin.z};
    // Gatilhos, peças e pegas apontam para os índices antigos.
    room.triggers.clear();
    room.things.clear();
    room.grips.clear();
    room.doors = next.doors;
    room.latchLeft = next.latchLeft;
    room.motionSlots = next.motion;
    room.housePieces = next.pieces;
    room.zones = next.zones;
    for (auto& zone : room.zones) zone.low -= flat, zone.high -= flat;
    room.slabs = next.slabs;
    for (auto& slab : room.slabs) slab.low -= flat, slab.high -= flat;
    room.flights = next.flights;
    for (auto& flight : room.flights) flight.rect -= rect;
    room.stairs = next.stairs == glm::vec4(0) ? next.stairs : next.stairs-rect;
    room.clues.clear();
    if (next.clues) {
        auto points = *next.clues;
        for (auto& point : points) point.x -= origin.x, point.z -= origin.z;
        vg10::readClues(room,points);
    }
    room.bodies = next.bodies;
    for (auto& body : room.bodies) body.center -= flat;
    baseBodies = room.bodies.size();
    room.removed.assign(baseBodies,0);
    room.soundMaterials.assign(baseBodies,0);
    if (exterior) applyExterior(room,baseBodies,*exterior);
    else {
        room.bodies.insert(room.bodies.end(),kept.begin(),kept.end());
        keptSounds.resize(kept.size());
        room.soundMaterials.insert(room.soundMaterials.end(),keptSounds.begin(),keptSounds.end());
        room.removed.resize(room.bodies.size());
        baseBodies = room.bodies.size();
    }
    room.houseBodies = int(next.bodies.size());
    room.floorMaterials.assign(room.zones.size(),0);
    room.floorSlips.clear();
    ++room.shifted;
    room.reindex();
}

// As duas formas de mudar os colisores de um delta, conferidas e aplicadas por quem tem a cena aberta.
inline void checkRoom(const Room& room, size_t baseBodies, const WorldDelta& delta) {
    if (delta.housing) checkHousing(room,baseBodies,*delta.housing,delta.exterior);
    else if (delta.exterior) checkExterior(room,baseBodies,*delta.exterior);
}
inline void applyRoom(Room& room, size_t& baseBodies, const WorldDelta& delta) {
    if (delta.housing) applyHousing(room,baseBodies,*delta.housing,delta.exterior);
    else if (delta.exterior) applyExterior(room,baseBodies,*delta.exterior);
}
}
