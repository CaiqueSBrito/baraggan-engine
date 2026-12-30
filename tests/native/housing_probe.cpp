// Casas trocadas em `Room`: carga de casa.studio com `housing`, depois remoção e mudança de porta como no editor.
// Compilado e executado por test_housing_room.py; o argumento é uma pasta vazia.
#include "../../src/world/region_packet.hpp"
#include "../../src/world/studio.hpp"
#include "../../src/world/room.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace {
using namespace venn;
using Json = nlohmann::json;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr,"linha %d: %s\n",__LINE__,#__VA_ARGS__); std::exit(1); } } while (false)

Json box(float x, float z) { return {x,z,.45f,.05f,1.f,0.f,0.f,2.f}; }

struct House { std::string door; float x; int slot; };

// Tabelas das casas como o índice as achata: folhas, os quatro reservados e uma parede por casa.
Json housing(const std::vector<House>& houses) {
    Json out{{"doors",houses.size()},{"bodies",Json::array()},{"latch_left",Json::array()},{"motion",Json::array()},
             {"zones",Json::array()},{"slabs",Json::array()},{"flights",Json::array()},{"stairs",nullptr},
             {"clues",nullptr},{"volumes",{{0.f,0.f,0,4,4}}}};
    for (const auto& house : houses) {
        out["bodies"].push_back(box(house.x,0));
        out["latch_left"].push_back(0);
        out["motion"].push_back(house.slot);
        out["zones"].push_back({house.x-2,-2.f,house.x+2,2.f,0.f,house.door});
        out["slabs"].push_back({house.x-2,-2.f,house.x+2,2.f,-.2f,0.f});
    }
    out["motion"].push_back(121);
    out["motion"].push_back(122);
    for (int i = 0; i < 4; ++i) out["bodies"].push_back(box(0,50));
    for (const auto& house : houses) out["bodies"].push_back(box(house.x,3));
    return out;
}

// Metadados do Studio que acompanham as tabelas: `tail` colisores do bairro depois das casas.
Json metadata(const std::vector<House>& houses, size_t tail) {
    Json data{{"removed",Json::array()},{"lamps",Json::array()},{"layers",Json::array()},{"names",Json::object()},
              {"root","a"},{"playable",false},{"doors",Json::array()},{"entities",Json::object()},
              {"studio",{{"bindings",Json::object()},{"instances",Json::object()},{"graphs",Json::object()}}}};
    for (const auto& house : houses) {
        data["doors"].push_back(house.door);
        data["entities"][house.door] = {{"kind","door"},{"position",{house.x,0.f,0.f}}};
    }
    data["sound"] = {{"layers",Json::array()},{"bodies",std::vector<int>(houses.size()*2+4+tail,0)},
                     {"floors",std::vector<int>(houses.size(),0)},{"panes",Json::array()}};
    return data;
}

Json regional(Json homes) {
    return {{"sectors",0},{"removed",Json::array()},{"terrain",Json::array()},{"housing",std::move(homes)}};
}

size_t near(const Room& room, float x, float z) {
    std::vector<int> found;
    room.bodiesIn({x-.2f,z-.2f},{x+.2f,z+.2f},found);
    return size_t(std::ranges::count_if(found,[&](int i) {
        return std::abs(room.bodies[size_t(i)].center.x-x) < .5f && std::abs(room.bodies[size_t(i)].center.y-z) < .5f;
    }));
}

template<class F> bool refused(F&& f) {
    try { f(); } catch (const std::exception&) { return true; }
    return false;
}
}

int main(int, char** argv) try {
    const std::string path = std::string(argv[1])+"/casa.studio";
    // casa.vig: a casa `a` e dois colisores do bairro.
    Room room;
    vg10::layout(room);
    room.doors = 1;
    room.zones.resize(1);
    room.bodies.assign(8,Body{{0,0},{.1f,.1f},{1,0},0,1});
    room.bodies[6].center = {40,0};
    room.bodies[7].center = {41,0};

    // Carga do jogo: o casa.studio gravado depois de criar a casa `b`.
    std::vector<House> houses{{"a/door/1",0,1},{"b/door/1",10,2}};
    Json data = metadata(houses,2), homes = housing(houses);
    homes["tail"] = 2;
    data["regional"] = regional(homes);
    {
        std::ofstream out(path,std::ios::binary);
        const std::string text = data.dump();
        const uint32_t sizes[3] = {uint32_t(text.size()),0,0};
        out.write(reinterpret_cast<const char*>(&sizes[0]),4);
        out << text;
        out.write(reinterpret_cast<const char*>(&sizes[1]),8);
    }
    Studio studio;
    Sectors sectors;
    studio.load(room,{},sectors,path);
    CHECK(room.doors == 2 && room.zones.size() == 2 && room.bodies.size() == 10 && studio.baseBodies == 10);
    CHECK(room.bodies[8].center.x == 40 && room.bodies[9].center.x == 41);
    CHECK(room.motionSlots == std::vector<uint8_t>{1,2,121,122});
    CHECK(studio.volumes.size() == 1 && room.removed.size() == 10);
    CHECK(room.thing("b/door/1") && room.thing("b/door/1")->body == 1 && near(room,10,3) == 1);

    // Remover a casa `a`: a porta de `b` passa à posição 0 e guarda o slot; o `tail` velho não vale mais.
    houses = {{"b/door/1",10,2}};
    homes = housing(houses);
    homes["tail"] = 99;
    const uint32_t shifted = room.shifted;
    RegionPacket removal(regional(homes),{});
    applyRoom(room,studio.baseBodies,removal.delta);
    studio.update(room,{},metadata(houses,2));
    CHECK(room.doors == 1 && room.zones.size() == 1 && room.bodies.size() == 8 && studio.baseBodies == 8);
    CHECK(room.bodies[6].center.x == 40 && room.bodies[7].center.x == 41 && room.shifted != shifted);
    CHECK(!room.thing("a/door/1") && room.thing("b/door/1") && room.thing("b/door/1")->body == 0);
    CHECK(room.motionSlots == std::vector<uint8_t>{2,121,122});
    CHECK(!near(room,0,3) && !near(room,0,0) && near(room,10,3) == 1);
    CHECK(!room.zone({0,1,0}) && room.zone({10,1,0}));

    // Recusas não tocam na cena: slot fora das portas e bairro que não começa depois das casas.
    const auto bodies = room.bodies;
    Json wrong = housing(houses);
    wrong["motion"][0] = 121;
    CHECK(refused([&] {
        RegionPacket packet(regional(wrong),{});
        applyRoom(room,studio.baseBodies,packet.delta);
    }));
    Json outside = regional(housing(houses));
    outside["exterior"] = {{"first",5},{"boxes",Json::array()}};
    CHECK(refused([&] {
        RegionPacket packet(outside,{});
        applyRoom(room,studio.baseBodies,packet.delta);
    }));
    CHECK(room.bodies == bodies && room.doors == 1 && studio.baseBodies == 8);

    // Porta deslocada junto de um bairro novo.
    houses[0].x = 14;
    Json moved = regional(housing(houses));
    const Json block{{"center",{50.f,1.f,0.f}},{"size",{1.f,2.f,1.f}},{"axis",{1.f,0.f}},{"sound",0}};
    moved["exterior"] = {{"first",6},{"boxes",Json::array({block})}};
    RegionPacket swap(moved,{});
    applyRoom(room,studio.baseBodies,swap.delta);
    studio.update(room,{},metadata(houses,1));
    CHECK(room.bodies.size() == 7 && room.bodies[6].center.x == 50);
    CHECK(room.thing("b/door/1")->at.x == 14 && !near(room,10,0) && near(room,14,0) == 1);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
