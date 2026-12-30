#include "fog.hpp"
#include "renderer.hpp"
#include "../world/scene.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace venn {
namespace {
constexpr auto fogFormat = Format::eR16G16B16A16Sfloat;
constexpr float drift = 8; // m que a vista anda antes de recentrar o mapa

// Mesma disposição de Constants em fog.comp.slang.
struct Constants {
    glm::mat4 previous;
    glm::vec4 keep, offset;
};
static_assert(sizeof(Constants) == 96);

template<class T> bool same(std::span<const T> a, const std::vector<T>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(),b.data(),a.size_bytes()) == 0);
}

// O segmento a-b, na planta, toca o corpo?
bool crosses(const Body& body, glm::vec2 a, glm::vec2 b) {
    const glm::vec2 side(-body.axis.y,body.axis.x), from = a-body.center, step = b-a;
    const glm::vec2 start(glm::dot(from,body.axis),glm::dot(from,side)), travel(glm::dot(step,body.axis),glm::dot(step,side));
    float enter = 0, leave = 1;
    for (int k = 0; k < 2; ++k) {
        if (std::abs(travel[k]) < 1e-6f) {
            if (std::abs(start[k]) > body.half[k]) return false;
            continue;
        }
        const float p = (-body.half[k]-start[k])/travel[k], q = (body.half[k]-start[k])/travel[k];
        enter = std::max(enter,std::min(p,q));
        leave = std::min(leave,std::max(p,q));
    }
    return enter <= leave;
}
}

void mapFog(const RoomGeometry& room, std::span<const RoomAir> ambients, std::span<const glm::vec4> motion,
            glm::vec2 center, RoomFog& out) {
    constexpr int side = RoomFog::side, area = side*side;
    constexpr float cell = RoomFog::cell;
    const auto global = room.frame.toGlobal(LocalXZ{center}).value;
    const auto snapped = (glm::floor(global/double(cell))-double(side)*.5)*double(cell);
    out.origin = room.frame.toLocal(GlobalXZ{snapped}).value;
    const auto middle = [&](int i) { return out.origin+(glm::vec2(i%side,i%area/side)+.5f)*cell; };
    // Células de centro dentro do retângulo; a borda do mapa fica livre e vale para tudo além dela.
    const auto cover = [&](glm::vec2 low, glm::vec2 high, int level, auto&& visit) {
        const auto from = glm::max(glm::ivec2(glm::ceil((low-out.origin)/cell-.5f)),glm::ivec2(1));
        const auto to = glm::min(glm::ivec2(glm::ceil((high-out.origin)/cell-.5f)),glm::ivec2(side-1));
        for (int z = from.y; z < to.y; ++z)
            for (int x = from.x; x < to.x; ++x) visit(level*area+z*side+x);
    };
    std::vector<int16_t> owner(size_t(area)*RoomFog::storeys,-1);
    for (size_t i = 0; i < room.zones.size(); ++i) {
        const auto& zone = room.zones[i];
        const int level = int(std::lround(zone.floor/RoomFog::storey));
        if (level < RoomFog::storeys) cover(zone.low,zone.high,level,[&](int c) { owner[c] = int16_t(i); });
    }
    std::vector<uint8_t> open(owner.size());
    for (size_t c = 0; c+area < owner.size(); ++c) open[c] = owner[c] >= 0 && owner[c+area] >= 0;
    for (const auto& slab : room.slabs) {
        const int level = int(std::lround(slab.top/RoomFog::storey))-1;
        if (level >= 0 && level < RoomFog::storeys) cover(slab.low,slab.high,level,[&](int c) { open[c] = 0; });
    }

    const auto air = [&](int c) {
        const int zone = owner[c];
        return zone >= 0 && size_t(zone) < ambients.size() ? glm::vec2(ambients[zone].fog,ambients[zone].low) : glm::vec2(1,0);
    };
    std::vector<glm::vec2> value(owner.size());
    for (size_t c = 0; c < value.size(); ++c) value[c] = air(int(c));

    if (std::ranges::any_of(ambients,[](const RoomAir& a) { return a.fog != 1 || a.low != 0; })) {
        std::vector<Body> leaves;
        for (int i = 0; i < room.movingEnd(); ++i) {
            if (!room.collides(i)) continue;
            auto body = room.bodies[i];
            const auto pose = motion[i];
            const glm::mat2 rotation(pose.x,pose.y,-pose.y,pose.x);
            body.center = rotation*body.center+glm::vec2(pose.z,pose.w);
            body.axis = rotation*body.axis;
            leaves.push_back(body);
        }
        const auto free = [&](int c, int d) {
            const auto a = middle(c), b = middle(d);
            const float height = float(c/area)*RoomFog::storey+.5f;
            const auto covers = [&](const Body& body) {
                return body.bottom <= height && body.top >= height && crosses(body,a,b);
            };
            return std::ranges::none_of(leaves,covers) && !room.bodiesAlong(a,b,0,[&](int i) {
                return i >= room.movingEnd() && room.collides(i) && covers(room.bodies[i]);
            });
        };
        // Bit 0 e 1: ligação com o vizinho em +X e +Z já examinada; 2 e 3: aberta.
        std::vector<uint8_t> links(owner.size());
        const auto linked = [&](int c, int d) {
            if (owner[c] == owner[d]) return true;
            const int first = std::min(c,d), axis = std::abs(d-c) == 1 ? 0 : 1;
            auto& bits = links[first];
            if (!(bits & (1 << axis))) bits |= uint8_t(1 << axis | (free(first,std::max(c,d)) ? 4 << axis : 0));
            return (bits & (4 << axis)) != 0;
        };
        constexpr std::array steps{1,-1,side,-side};
        const auto border = [&](int c) {
            const int x = c%side, z = c%area/side;
            return x == 0 || z == 0 || x == side-1 || z == side-1;
        };
        // Só as células a até 2,5 m de uma passagem entre valores diferentes mudam.
        constexpr int range = int(2.5f/cell);
        std::vector<uint8_t> away(owner.size(),0);
        std::vector<int> active;
        for (int c = 0; c < int(owner.size()); ++c) {
            if (border(c)) continue;
            for (const int step : steps)
                if (value[c] != value[c+step] && !border(c+step) && linked(c,c+step)) {
                    away[c] = 1;
                    active.push_back(c);
                    break;
                }
        }
        for (size_t k = 0; k < active.size(); ++k) {
            const int c = active[k];
            if (away[c] > range) continue;
            for (const int step : steps) {
                const int d = c+step;
                if (away[d] || border(d) || !linked(c,d)) continue;
                away[d] = uint8_t(away[c]+1);
                active.push_back(d);
            }
        }
        for (int pass = 0; pass < 256; ++pass) {
            float change = 0;
            for (const int c : active) {
                glm::vec2 sum(0);
                float count = 0;
                for (const int step : steps)
                    if (!border(c+step) && linked(c,c+step)) {
                        sum += value[c+step];
                        ++count;
                    }
                const auto next = (air(c)+4.f*sum)/(1+4*count);
                const auto delta = glm::abs(next-value[c]);
                change = std::max({change,delta.x,delta.y});
                value[c] = next;
            }
            if (change < 1e-3f) break;
        }
    }

    out.texels.resize(owner.size());
    for (size_t c = 0; c < owner.size(); ++c) {
        // Canal B: zero fora de cômodo; dentro, (1 + luz das janelas)/5 do cômodo dono, sem passar pelas passagens.
        const int zone = owner[c];
        const float window = zone >= 0 && size_t(zone) < ambients.size() ? ambients[zone].window : 1.f;
        const auto inside = uint8_t(std::lround(std::clamp((1+window)*51.f,0.f,255.f)));
        out.texels[c] = {uint8_t(std::lround(std::clamp(value[c].x*50,0.f,255.f))),
                         uint8_t(std::lround(std::clamp(value[c].y*255,0.f,255.f))),
                         zone >= 0 ? inside : uint8_t(0), uint8_t(open[c] ? 255 : 0)};
    }
}

Fog::Fog(const GPU& gpu, vk::DescriptorSetLayout scene) {
    constexpr auto compute = vk::ShaderStageFlagBits::eCompute;
    const vk::DescriptorSetLayoutBinding bindings[] = {
        {0, vk::DescriptorType::eStorageImage, 1, compute}, {1, vk::DescriptorType::eStorageImage, 1, compute},
        {2, vk::DescriptorType::eCombinedImageSampler, 1, compute}, {3, vk::DescriptorType::eCombinedImageSampler, 1, compute}};
    sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
    const vk::DescriptorSetLayout both[] = {scene,*sets};
    const vk::PushConstantRange range{compute, 0, sizeof(Constants)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 2, .pSetLayouts = both,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    constexpr auto edge = vk::SamplerAddressMode::eClampToEdge;
    sampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = edge, .addressModeV = edge, .addressModeW = edge});
    reload(gpu);
}

void Fog::reload(const GPU& gpu) {
    const auto shader = loadShader(gpu,"fog.comp.spv");
    const vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
        .module = *shader, .pName = "main"}, .layout = *layout};
    pipeline = gpu.device->createComputePipelineUnique({},info).value;
}

void Fog::resize(const GPU& gpu, Target& target, vk::Extent2D extent) const {
    target.grid = vk::Extent2D{(extent.width+column-1)/column,(extent.height+column-1)/column};
    for (auto* image : {&target.light,&target.air})
        image->create(gpu,target.grid,fogFormat,Usage::eStorage | Usage::eSampled,1,1,false,slices);
    target.opaque.create(gpu,extent,depthFormat,Usage::eTransferDst | Usage::eSampled);
    target.written = UINT32_MAX;
    target.fresh = true;
    if (target.pool) return;
    // O mapa dos cômodos não depende do tamanho da vista.
    target.rooms.create(gpu,{RoomFog::side,RoomFog::side},Format::eR8G8B8A8Unorm,
                        Usage::eTransferDst | Usage::eSampled,1,RoomFog::storeys);
    target.texels.create(gpu,RoomFog::bytes,vk::BufferUsageFlagBits::eTransferSrc,
                         VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    const vk::DescriptorPoolSize sizes[] = {{vk::DescriptorType::eStorageImage,2},{vk::DescriptorType::eCombinedImageSampler,2}};
    target.pool = gpu.device->createDescriptorPoolUnique({.maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes});
    target.set = gpu.device->allocateDescriptorSets({.descriptorPool = *target.pool,
        .descriptorSetCount = 1, .pSetLayouts = &*sets}).front();
}

void Fog::describe(const GPU& gpu, const Target& target, const Target& history) const {
    const vk::DescriptorImageInfo images[] = {
        {{}, *target.light.view, Layout::eGeneral}, {{}, *target.air.view, Layout::eGeneral},
        {*sampler, *history.light.view, Layout::eGeneral}, {*sampler, *target.rooms.view, Layout::eShaderReadOnlyOptimal}};
    const vk::WriteDescriptorSet writes[] = {
        {.dstSet = target.set, .descriptorCount = 2, .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = images},
        {.dstSet = target.set, .dstBinding = 2, .descriptorCount = 2,
         .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = images+2}};
    gpu.device->updateDescriptorSets(writes,{});
}

void Fog::prepare(vk::CommandBuffer cmd, Target& target) const {
    if (!target.fresh) return;
    target.fresh = false;
    for (const auto* image : {&target.light,&target.air})
        transition(cmd,image->handle,image->range,Layout::eUndefined,Layout::eGeneral,Stage::eNone,{},
                   Stage::eComputeShader | Stage::eFragmentShader,Access::eShaderStorageWrite | Access::eShaderSampledRead);
    transition(cmd,target.opaque.handle,target.opaque.range,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,Stage::eNone,{},
               Stage::eComputeShader | Stage::eFragmentShader,Access::eShaderSampledRead);
}

void Fog::keepOpaque(vk::CommandBuffer cmd, const Image& depth, const Target& target, vk::Extent2D extent) const {
    transition(cmd,depth.handle,depth.range,Layout::eDepthStencilAttachmentOptimal,Layout::eTransferSrcOptimal,
               depthStages,Access::eDepthStencilAttachmentWrite,Stage::eTransfer,Access::eTransferRead);
    transition(cmd,target.opaque.handle,target.opaque.range,Layout::eUndefined,Layout::eTransferDstOptimal,
               Stage::eComputeShader | Stage::eFragmentShader,{},Stage::eTransfer,Access::eTransferWrite);
    const vk::ImageCopy region{.srcSubresource = {Aspect::eDepth,0,0,1}, .dstSubresource = {Aspect::eDepth,0,0,1},
                               .extent = {extent.width,extent.height,1}};
    cmd.copyImage(depth.handle,Layout::eTransferSrcOptimal,target.opaque.handle,Layout::eTransferDstOptimal,region);
    transition(cmd,depth.handle,depth.range,Layout::eTransferSrcOptimal,Layout::eDepthStencilAttachmentOptimal,
               Stage::eTransfer,{},depthStages,Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite);
    transition(cmd,target.opaque.handle,target.opaque.range,Layout::eTransferDstOptimal,Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer,Access::eTransferWrite,Stage::eComputeShader | Stage::eFragmentShader,Access::eShaderSampledRead);
}

void Fog::survey(const RoomGeometry& room, std::span<const RoomAir> ambients, std::span<const glm::vec4> motion,
                 glm::vec3 eye, bool feed) {
    auto& s = surveys[feed];
    const glm::vec2 here(eye.x,eye.z);
    const auto gone = glm::abs(here-s.center);
    const bool moved = !s.version || std::max(gone.x,gone.y) > drift;
    const auto leaves = motion.first(size_t(room.movingEnd()));
    // Com o ar igual em toda parte, só os limites dos cômodos contam.
    const bool uneven = std::ranges::any_of(ambients,[](const RoomAir& a) { return a.fog != 1 || a.low != 0; });
    if (!moved && same(std::span<const Zone>(room.zones),s.zones) && std::ranges::equal(ambients,s.ambients) &&
        (!uneven || (same(std::span<const Body>(room.bodies),s.bodies) && room.removed == s.removed && room.slabs == s.slabs &&
                     same(leaves,s.motion)))) return;
    if (moved) s.center = here;
    s.zones = room.zones;
    s.ambients.assign(ambients.begin(),ambients.end());
    s.bodies = room.bodies;
    s.removed = room.removed;
    s.slabs = room.slabs;
    s.motion.assign(leaves.begin(),leaves.end());
    mapFog(room,ambients,motion,s.center,s.next);
    s.next.origin = glm::vec2(room.frame.toGlobal(LocalXZ{s.next.origin}).value);
    // Uma folha que gira sem abrir nem fechar a passagem não muda o mapa.
    if (s.version && s.next.origin == s.map.origin && s.next.texels == s.map.texels) return;
    std::swap(s.map,s.next);
    ++s.version;
}

void Fog::record(vk::CommandBuffer cmd, vk::DescriptorSet scene, const Uniforms& data, Target& target,
                 const Target* previous, uint32_t serial, bool glass, bool feed) {
    const auto& rooms = surveys[feed];
    if (target.map != rooms.version) {
        std::memcpy(target.texels.mapped,rooms.map.texels.data(),RoomFog::bytes);
        check(vmaFlushAllocation(target.texels.allocator,target.texels.memory,0,RoomFog::bytes));
        const auto& image = target.rooms;
        transition(cmd,image.handle,image.range,Layout::eUndefined,Layout::eTransferDstOptimal,
                   Stage::eComputeShader,{},Stage::eTransfer,Access::eTransferWrite);
        cmd.copyBufferToImage(target.texels.handle,image.handle,Layout::eTransferDstOptimal,vk::BufferImageCopy{
            .imageSubresource = {Aspect::eColor,0,0,RoomFog::storeys}, .imageExtent = {RoomFog::side,RoomFog::side,1}});
        transition(cmd,image.handle,image.range,Layout::eTransferDstOptimal,Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer,Access::eTransferWrite,Stage::eComputeShader,Access::eShaderSampledRead);
        target.map = rooms.version;
    }

    // Tirar o deslocamento subpixel deixa a grade parada enquanto a vista está parada.
    target.viewProjection = data.viewProjection;
    for (int c = 0; c < 4; ++c)
        for (int axis = 0; axis < 2; ++axis)
            target.viewProjection[c][axis] += 2*data.output[2+axis]/data.screen[axis]*target.viewProjection[c][3];
    target.from = glm::vec3(data.beam);
    target.toward = glm::vec3(data.flashVP[0][3],data.flashVP[1][3],data.flashVP[2][3]);
    target.written = serial;

    Constants constants{.keep = {0,0,rooms.map.origin}, .offset = {0,0,.5f,float(glass)}};
    if (previous && previous->written+1 == serial && previous->grid == target.grid) {
        constants.previous = previous->viewProjection;
        // O clarão muda a luz inteira de um quadro para o outro.
        constants.keep.x = .92f*(1-std::min(1.f,8*data.weather.w));
        constants.keep.x = std::max(constants.keep.x,.01f); // Zero quer dizer sem histórico.
        // Quanto mais rápido a lanterna gira ou anda, menos do facho anterior fica no ar.
        const float swing = glm::distance(target.toward,previous->toward)/.02f+glm::distance(target.from,previous->from)/.05f;
        constants.keep.y = glm::mix(.92f,.6f,std::min(1.f,swing));
        // Halton (2,3) nas colunas; na profundidade, os oitavos em ordem de bits invertidos.
        constexpr std::array<glm::vec3,8> phases{{{0,-1.f/6,.0625f}, {-.25f,1.f/6,.5625f}, {.25f,-7.f/18,.3125f},
            {-.375f,-1.f/18,.8125f}, {.125f,5.f/18,.1875f}, {-.125f,-5.f/18,.6875f}, {.375f,1.f/18,.4375f},
            {-.4375f,7.f/18,.9375f}}};
        const auto phase = phases[serial%phases.size()];
        constants.offset = {phase,float(glass)};
    }

    // As sombras e a profundidade saem dos passes delas para o fragmento; daqui seguem para a computação.
    const vk::MemoryBarrier2 enter{
        .srcStageMask = depthStages | Stage::eVertexShader | Stage::eFragmentShader | Stage::eComputeShader | Stage::eTransfer,
        .srcAccessMask = Access::eDepthStencilAttachmentWrite | Access::eShaderStorageWrite | Access::eTransferWrite,
        .dstStageMask = Stage::eComputeShader,
        .dstAccessMask = Access::eShaderSampledRead | Access::eShaderStorageRead | Access::eShaderStorageWrite};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &enter});
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute,*pipeline);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,*layout,0,{scene,target.set},{});
    cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eCompute,0,sizeof(constants),&constants);
    cmd.dispatch((target.grid.width+7)/8,(target.grid.height+7)/8,1);
    // O vértice entra porque o próximo envio da luz indireta espera só por ele.
    const vk::MemoryBarrier2 leave{.srcStageMask = Stage::eComputeShader, .srcAccessMask = Access::eShaderStorageWrite,
        .dstStageMask = Stage::eVertexShader | Stage::eFragmentShader, .dstAccessMask = Access::eShaderSampledRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &leave});
}
}
