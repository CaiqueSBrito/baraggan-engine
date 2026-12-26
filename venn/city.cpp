#include "city.hpp"
#include <nlohmann/json.hpp>
#include <glm/geometric.hpp>
#include <glm/common.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace venn {
namespace {
using Json = nlohmann::json;

glm::vec2 planar(const Json& p) { return {p.at(0).get<float>(), p.at(1).get<float>()}; }
glm::vec2 xz(const Json& o) { return {o.at("x").get<float>(), o.at("z").get<float>()}; }

std::array<float,24> hours(const Json& table) {
    if (table.size() != 24) throw std::runtime_error("a tabela de horas precisa de 24 valores");
    std::array<float,24> out{};
    for (size_t i = 0; i < 24; ++i) out[i] = table[i].get<float>();
    return out;
}

City::Flow flowOf(const std::string& flow) {
    if (flow == "auto") return City::Flow::Auto;
    if (flow == "dupla") return City::Flow::Both;
    if (flow == "ida") return City::Flow::Forward;
    if (flow == "volta") return City::Flow::Backward;
    throw std::runtime_error("sentido de via desconhecido: " + flow);
}

// Pontos repetidos seguidos viram um só; a via precisa de pelo menos um trecho.
City::Way way(const Json& w) {
    City::Way out;
    out.id = w.at("id").get<std::string>();
    out.name = w.at("name").get<std::string>();
    out.width = w.at("width").get<float>();
    out.sidewalk = w.at("sidewalk").get<float>();
    out.median = w.at("median").get<float>();
    out.people = w.at("people").get<float>();
    out.cars = w.at("cars").get<float>();
    out.flow = flowOf(w.at("flow").get<std::string>());
    for (const auto& p : w.at("line")) {
        const glm::vec2 q = planar(p);
        if (out.line.empty() || out.line.back() != q) out.line.push_back(q);
    }
    if (out.line.size() < 2) throw std::runtime_error("via sem dois pontos distintos: " + out.id);
    out.at.push_back(0);
    for (size_t i = 1; i < out.line.size(); ++i) out.at.push_back(out.at.back() + glm::distance(out.line[i-1], out.line[i]));
    return out;
}

// Trecho da linha central que contém `s` (grudado nas pontas) e a fração percorrida nele.
std::pair<size_t,float> segment(const City::Way& w, float s) {
    s = std::clamp(s, 0.f, w.length());
    size_t i = std::upper_bound(w.at.begin(), w.at.end(), s) - w.at.begin();
    i = std::clamp<size_t>(i, 1, w.line.size()-1);
    return {i-1, (s-w.at[i-1]) / (w.at[i]-w.at[i-1])};
}

City::Vehicle vehicle(const Json& v) {
    const auto& size = v.at("size");
    const auto& axles = v.at("axles");
    return {
        .half = {size.at(0).get<float>()/2, size.at(1).get<float>()/2, size.at(2).get<float>()/2},
        .front = axles.at(0).get<float>(),
        .rear = axles.at(1).get<float>(),
        .track = v.at("track").get<float>(),
        .radius = v.at("radius").get<float>(),
        .cruise = v.at("cruise").get<float>(),
        .body = v.at("body").get<int>(),
        .wheels = v.at("wheels").get<int>(),
        .lamps = v.at("lamps").get<int>(),
        .brakes = v.at("brakes").get<int>(),
    };
}

City::Range range(const Json& r) { return {r.at(0).get<int>(), r.at(1).get<int>()}; }
} // namespace

glm::vec2 City::Way::point(float s) const {
    const auto [i, t] = segment(*this, s);
    return glm::mix(line[i], line[i+1], t);
}

glm::vec2 City::Way::heading(float s) const {
    const auto [i, t] = segment(*this, s);
    return glm::normalize(line[i+1]-line[i]);
}

City cityOf(const Json& data) {
    City out;
    out.seed = data.at("seed").get<uint32_t>();
    out.people = data.at("people").get<int>();
    out.cars = data.at("cars").get<int>();
    out.open = data.at("open").get<float>();
    out.close = data.at("close").get<float>();
    const auto& table = data.at("hours");
    out.peopleHours = hours(table.at("people"));
    out.carsHours = hours(table.at("cars"));
    for (const auto& w : data.at("ways")) out.ways.push_back(way(w));
    for (const auto& n : data.at("nodes")) {
        out.nodes.push_back({xz(n), n.at("radius").get<float>(), n.at("ways").get<std::vector<int>>()});
    }
    for (const auto& c : data.at("crossings")) {
        out.crossings.push_back({c.at("way").get<int>(), xz(c), planar(c.at("along")), c.at("length").get<float>()});
    }
    out.slots = data.at("slots").get<std::vector<uint32_t>>();
    for (const auto& v : data.at("vehicles")) out.vehicles.push_back(vehicle(v));
    out.umbrellas = range(data.at("umbrellas"));
    for (const auto& s : data.at("shops")) out.shops.push_back({xz(s), planar(s.at("out"))});
    return out;
}

float hourly(const std::array<float,24>& table, float hour) {
    float h = std::fmod(hour, 24.f);
    if (h < 0) h += 24.f;
    const int i = int(h) % 24;
    return std::lerp(table[i], table[(i+1)%24], h-std::floor(h));
}

bool during(float open, float close, float hour) {
    if (open == close) return true;
    return open < close ? hour >= open && hour < close : hour >= open || hour < close;
}
} // namespace venn
