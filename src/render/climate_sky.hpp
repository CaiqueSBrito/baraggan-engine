#pragma once

#include "climate_catalog.hpp"
#include "gpu.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {

struct ClimateSky {
    ClimateCatalog catalog;
    Image sky{MemoryKind::SceneTextures}, hdr{MemoryKind::SceneTextures};
    vk::UniqueSampler sampler;

    struct Sample {
        glm::vec4 state{};
        std::array<glm::vec4, 2> slots{};
        glm::vec4 light{};
    };

    uint32_t uploads{};
    double readMs{};

    ClimateSky(const GPU& gpu, ClimateCatalog source)
        : catalog(std::move(source)), failed_(catalog.entries.size(), false) {
        constexpr auto features = vk::FormatFeatureFlagBits::eSampledImage |
                                  vk::FormatFeatureFlagBits::eSampledImageFilterLinear |
                                  vk::FormatFeatureFlagBits::eTransferDst;
        constexpr auto skyFormat = Format::eBc7SrgbBlock;
        constexpr auto hdrFormat = Format::eE5B9G9R9UfloatPack32;
        for (auto format : {skyFormat, hdrFormat}) {
            if ((gpu.physical.getFormatProperties(format).optimalTilingFeatures & features) != features)
                throw std::runtime_error("formato de céu não suporta amostragem linear e transferência");
        }
        constexpr auto usage = Usage::eTransferDst | Usage::eSampled;
        sky.create(gpu, {4096, 2048}, skyFormat, usage, 13, 2);
        hdr.create(gpu, {2048, 1024}, hdrFormat, usage, 12, 2);
        sampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear,
            .minFilter = vk::Filter::eLinear, .mipmapMode = vk::SamplerMipmapMode::eLinear,
            .addressModeU = vk::SamplerAddressMode::eRepeat,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge, .maxLod = 12.f});
        staging_.create(gpu, skyBytes + radianceBytes, vk::BufferUsageFlagBits::eTransferSrc,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
    ClimateSky(const ClimateSky&) = delete;
    ClimateSky& operator=(const ClimateSky&) = delete;

    const ClimateCatalog::Entry* from() const noexcept {
        return a_ < 0 ? nullptr : &catalog.entries[resident_[a_]];
    }
    const ClimateCatalog::Entry* to() const noexcept {
        return b_ < 0 ? nullptr : &catalog.entries[resident_[b_]];
    }
    float blend() const noexcept {
        return t_ * t_ * (3.f - 2.f * t_);
    }
    uint64_t residentBytes() const noexcept { return sky.charge.bytes + hdr.charge.bytes; }
    std::array<std::string_view, 2> residentIds() const noexcept {
        return {resident_[0] < 0 ? std::string_view{} : std::string_view{catalog.entries[resident_[0]].id},
                resident_[1] < 0 ? std::string_view{} : std::string_view{catalog.entries[resident_[1]].id}};
    }

    Sample sample() const noexcept {
        Sample result;
        if (a_ < 0) return result;
        for (int i = 0; i < 2; ++i) {
            if (resident_[i] < 0) continue;
            const auto& entry = catalog.entries[resident_[i]];
            result.slots[i] = {entry.yaw, entry.horizon, entry.gainSky, entry.gainHdr};
        }
        const float weight = blend();
        result.state = {float(a_), float(b_), weight, 1.f};
        const auto& first = *from();
        const auto& second = *to();
        result.light = glm::vec4(glm::mix(first.diffuse * first.gainHdr,
                                         second.diffuse * second.gainHdr, weight), 0.f);
        return result;
    }

    void record(const GPU& gpu, vk::CommandBuffer cmd, const View& view, float dt,
                uint32_t serial, uint32_t inFlight) {
        constexpr auto shaders = Stage::eFragmentShader | Stage::eComputeShader;
        if (!initialized_) {
            for (Image* image : {&sky, &hdr})
                transition(cmd, image->handle, image->range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
                           Stage::eTopOfPipe, {}, shaders, Access::eShaderSampledRead);
            initialized_ = true;
        }
        const int desired = catalog.choose(view);
        if (a_ >= 0 && a_ != b_) {
            if (desired == resident_[a_]) {
                std::swap(a_, b_);
                t_ = 1.f - t_;
            }
            t_ = std::min(1.f, t_ + std::max(0.f, dt) / 1.8f);
            if (t_ >= 1.f) a_ = b_;
        }

        if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto result = pending_.get();
            readMs = result.ms;
            if (!result.error.empty()) {
                failed_[reading_] = true;
                std::cerr << "céu " << catalog.entries[reading_].id << ": " << result.error << '\n';
                reading_ = -1;
            } else {
                ready_ = reading_;
                reading_ = -1;
            }
        }

        if (ready_ >= 0 && ready_ != desired) ready_ = -1;
        if (ready_ >= 0 && (a_ < 0 || a_ == b_)) {
            const int slot = a_ < 0 ? 0 : 1 - a_;
            check(vmaFlushAllocation(staging_.allocator, staging_.memory, 0, skyBytes + radianceBytes));
            copy(cmd, sky, slot, 4096, 2048, 13, 0, true);
            copy(cmd, hdr, slot, 2048, 1024, 12, skyBytes, false);
            resident_[slot] = ready_;
            ready_ = -1;
            ++uploads;
            lastSerial_ = serial;
            stagingInFlight_ = true;
            if (a_ < 0) { a_ = b_ = slot; t_ = 0.f; }
        }

        if (a_ >= 0 && a_ == b_ && desired >= 0 && desired != resident_[a_]) {
            const int other = 1 - a_;
            if (resident_[other] == desired) {
                b_ = other;
                t_ = 0.f;
            }
        }

        const bool stagingFree = !stagingInFlight_ || uint32_t(serial - lastSerial_) >= inFlight;
        if (desired >= 0 && !failed_[desired] && !pending_.valid() && ready_ < 0 && stagingFree &&
            (a_ < 0 || (a_ == b_ && desired != resident_[a_] && desired != resident_[1 - a_]))) {
            stagingInFlight_ = false;
            reading_ = desired;
            auto path = catalog.entries[desired].payload;
            auto* destination = static_cast<char*>(staging_.mapped);
            pending_ = std::async(std::launch::async, [path = std::move(path), destination] {
                const auto start = std::chrono::steady_clock::now();
                ReadResult result;
                std::ifstream input(path, std::ios::binary);
                if (!input || !input.read(destination, skyBytes + radianceBytes) ||
                    input.peek() != std::char_traits<char>::eof() || input.bad())
                    result.error = "falha ao ler payload completo: " + path.string();
                result.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                return result;
            });
        }
    }

private:
    struct ReadResult { double ms{}; std::string error; };
    Buffer staging_{MemoryKind::Upload};
    // A future é destruída antes do staging, aguardando a leitura ainda em curso.
    std::future<ReadResult> pending_;
    std::vector<bool> failed_;
    std::array<int, 2> resident_{{-1, -1}};
    int a_{-1}, b_{-1}, reading_{-1}, ready_{-1};
    float t_{};
    uint32_t lastSerial_{};
    bool initialized_{}, stagingInFlight_{};

    void copy(vk::CommandBuffer cmd, const Image& image, uint32_t slot, uint32_t width,
              uint32_t height, uint32_t levels, uint64_t offset, bool blocks) {
        constexpr auto shaders = Stage::eFragmentShader | Stage::eComputeShader;
        vk::ImageSubresourceRange range{Aspect::eColor, 0, levels, slot, 1};
        transition(cmd, image.handle, range, Layout::eShaderReadOnlyOptimal, Layout::eTransferDstOptimal,
                   shaders, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
        std::array<vk::BufferImageCopy, 13> regions{};
        for (uint32_t mip = 0; mip < levels; ++mip) {
            regions[mip] = vk::BufferImageCopy{.bufferOffset = offset,
                .imageSubresource = {Aspect::eColor, mip, slot, 1}, .imageExtent = {width, height, 1}};
            offset += blocks ? uint64_t((width + 3) / 4) * ((height + 3) / 4) * 16 :
                               uint64_t(width) * height * 4;
            width = std::max(1u, width / 2);
            height = std::max(1u, height / 2);
        }
        cmd.copyBufferToImage(staging_.handle, image.handle, Layout::eTransferDstOptimal,
                              levels, regions.data());
        transition(cmd, image.handle, range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer, Access::eTransferWrite, shaders, Access::eShaderSampledRead);
    }
};

} // namespace venn
