#pragma once

#include <span>

#include "node.hpp"

namespace venn {

// Energia do lugar: luzes e tomadas. A cena implementa e liga em Systems::power.
struct Power {
    virtual ~Power() = default;
    virtual bool on() const = 0;
    virtual void set(bool on) = 0;
};

std::span<const NodeEntry> powerNodes();

}  // namespace venn
