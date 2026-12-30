#pragma once

#include "room_geometry.hpp"
#include "room_lights.hpp"
#include "room_sound.hpp"
#include "room_bindings.hpp"
#include "room_contents.hpp"

namespace venn {
// Só a sala reúne domínios: tropeços distinguem escombros pelo fim dos materiais;
// uma atualização de planta copia vínculos e refaz o índice espacial.
struct Room : RoomGeometry, RoomLights, RoomSound, RoomBindings, RoomContents {
    // Algo baixo e solto à frente do pé, que faz tropeçar.
    bool snag(glm::vec3 feet, glm::vec2 way, float width) const;
    // Traz de `now`, a mesma casa mais tarde, as peças que uma regra moveu ou escondeu.
    void follow(const Room& now);
    // Desloca a casa inteira em `d`: a geometria e o que ela põe na cena. Não toca luzes, frame nem blueprints.
    void translate(glm::vec3 d) {
        translateGeometry(d);
        for (Thing& thing : things) {
            thing.at += d;
            if (thing.rest) thing.rest->at += d;
            if (thing.box) thing.box->center += glm::vec2(d.x, d.z);
        }
        for (Trigger& trigger : triggers) {
            if (trigger.grip) *trigger.grip += d;
            trigger.volume.center += glm::vec2(d.x, d.z);
        }
        for (auto& entry : grips) entry.second += d;
        for (SoundSource& sound : sounds) sound.position += d;
        for (PlacedActor& npc : npcs) {
            npc.feet += d;
            if (npc.reach) npc.reach->point += d;
            if (npc.seat) npc.seat->at += d;
        }
        if (start) start->eye += d;
        for (DevicePlacement& device : devices) device.position += d;
    }
};
} // namespace venn
