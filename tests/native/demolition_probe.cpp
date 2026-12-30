#include "../../src/physics/demolition.hpp"

#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace {

using Json = nlohmann::json;

std::string toHex(const void* data, size_t bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    const auto* p = static_cast<const uint8_t*>(data);
    std::string out;
    out.resize(bytes * 2);
    for (size_t i = 0; i < bytes; ++i) {
        out[i * 2] = digits[p[i] >> 4];
        out[i * 2 + 1] = digits[p[i] & 0xf];
    }
    return out;
}

} // namespace

int main() {
    std::optional<venn::Demolition> demolition;
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty()) continue;
        Json req;
        try {
            req = Json::parse(line);
        } catch (const std::exception& exc) {
            std::cout << Json{{"ok", false}, {"error", exc.what()}}.dump() << '\n' << std::flush;
            continue;
        }
        const std::string op = req.value("op", "");
        if (op == "quit") break;
        if (op == "load") {
            const std::string structure = req.at("structure").get<std::string>();
            const std::string package = req.value("package", std::string{});
            try {
                const auto t0 = std::chrono::steady_clock::now();
                demolition.emplace(venn::Demolition::load(structure, package));
                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - t0)
                                      .count();
                std::cout << Json{{"ok", true}, {"ms", ms}}.dump() << '\n' << std::flush;
            } catch (const std::exception& exc) {
                demolition.reset();
                std::cout << Json{{"ok", false}, {"error", exc.what()}}.dump() << '\n' << std::flush;
            }
            continue;
        }
        if (op == "rebuild") {
            if (!demolition) {
                std::cout << Json{{"ok", false}, {"error", "estrutura não carregada"}}.dump() << '\n' << std::flush;
                continue;
            }
            try {
                std::vector<venn::Demolition::Impact> impacts;
                for (const auto& row : req.at("impacts")) {
                    impacts.push_back({
                        {row.at(0).get<float>(), row.at(1).get<float>(), row.at(2).get<float>()},
                        row.at(3).get<uint32_t>(),
                        row.at(4).get<uint32_t>(),
                        row.at(5).get<uint32_t>(),
                    });
                }
                const size_t applied = req.value("applied", size_t{0});
                const auto res = demolition->rebuild(impacts, applied);
                Json bodies = Json::array();
                for (const auto& b : res.bodies)
                    bodies.push_back({b.center.x, b.center.y, b.center.z, b.size.x, b.size.y, b.size.z});
                Json fragments = Json::array();
                for (const auto& f : res.fragments) {
                    Json boxes = Json::array();
                    for (const auto& b : f.boxes) {
                        boxes.push_back({
                            {"center", {b.center.x, b.center.y, b.center.z}},
                            {"size", {b.size.x, b.size.y, b.size.z}},
                            {"layer", b.layer},
                        });
                    }
                    fragments.push_back({
                        {"velocity", {f.velocity.x, f.velocity.y, f.velocity.z}},
                        {"boxes", std::move(boxes)},
                    });
                }
                Json slabs = Json::array();
                for (const auto& s : res.slabs) slabs.push_back({s.x0, s.z0, s.x1, s.z1, s.bottom, s.top});
                Json flights = Json::array();
                for (const auto& f : res.flights) flights.push_back({f.x0, f.x1, f.z0, f.z1, f.floor});
                Json resp{
                    {"ok", true},
                    {"changed", res.changed},
                    {"ms", res.ms},
                    {"hidden", res.hidden},
                    {"removed", res.removed},
                    {"layers", res.layers},
                    {"broken_panes", res.brokenPanes},
                    {"inert", res.inert},
                    {"bodies", std::move(bodies)},
                    {"fragments", std::move(fragments)},
                    {"slabs", std::move(slabs)},
                    {"flights", std::move(flights)},
                    {"vertices", toHex(res.vertices.data(), res.vertices.size() * sizeof(venn::Vertex))},
                    {"indices", toHex(res.indices.data(), res.indices.size() * sizeof(uint32_t))},
                };
                std::cout << resp.dump() << '\n' << std::flush;
            } catch (const std::exception& exc) {
                std::cout << Json{{"ok", false}, {"error", exc.what()}}.dump() << '\n' << std::flush;
            }
            continue;
        }
        std::cout << Json{{"ok", false}, {"error", "operação desconhecida"}}.dump() << '\n' << std::flush;
    }
    return 0;
}
