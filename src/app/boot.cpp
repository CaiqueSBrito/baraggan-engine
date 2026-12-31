#include "boot.hpp"
#include "../render/gpu.hpp"
#include "../ui/editor_ui.hpp"
#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace venn {
namespace {
constexpr ImVec4 night = skin::rgb(0x051516); // O mesmo fundo da faixa da marca na tela de projetos.
constexpr vk::ImageSubresourceRange whole{Aspect::eColor, 0, 1, 0, 1};

// Contexto só desta tela; o do editor nasce depois, com as fontes dele.
struct Interface {
    skin::Brand brand;

    explicit Interface(SDL_Window* window) {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        try {
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            io.FontDefault = ui::type.text = skin::load("IBMPlexSans-Regular.ttf",17);
            ui::type.bold = skin::load("IBMPlexSans-SemiBold.ttf",17);
            brand = skin::brand(48,12.5f);
            skin::apply(ImGui::GetStyle(),1);
            if (!ImGui_ImplSDL3_InitForVulkan(window)) throw std::runtime_error(SDL_GetError());
        } catch (...) {
            close();
            throw;
        }
    }
    Interface(const Interface&) = delete;
    ~Interface() {
        ImGui_ImplSDL3_Shutdown();
        close();
    }

private:
    static void close() {
        ui::type = {};
        ImGui::DestroyContext();
    }
};

struct Eclipse {
    Image image;
    std::optional<Buffer> staging;
    vk::UniqueSampler sampler;
    VkDescriptorSet texture{};
    vk::Extent2D size{};
    bool uploaded = false;

    explicit Eclipse(const GPU& gpu) {
        const auto path = std::filesystem::path(SDL_GetBasePath()) / "../assets/Marca/eclipse.png";
        using Surface = std::unique_ptr<SDL_Surface,decltype(&SDL_DestroySurface)>;
        Surface surface(SDL_LoadPNG(path.string().c_str()),SDL_DestroySurface);
        if (surface && surface->format != SDL_PIXELFORMAT_RGBA32)
            surface.reset(SDL_ConvertSurface(surface.get(),SDL_PIXELFORMAT_RGBA32));
        if (!surface) {
            std::fprintf(stderr,"Não foi possível carregar o eclipse: %s\n",SDL_GetError());
            return;
        }
        size = vk::Extent2D{uint32_t(surface->w),uint32_t(surface->h)};
        image.create(gpu,size,Format::eR8G8B8A8Unorm,Usage::eSampled | Usage::eTransferDst);
        const size_t row = size_t(size.width)*4;
        staging.emplace(MemoryKind::Upload);
        staging->create(gpu,row*size.height,vk::BufferUsageFlagBits::eTransferSrc,
            VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
        for (uint32_t y = 0; y < size.height; ++y)
            std::memcpy(static_cast<std::byte*>(staging->mapped)+row*y,
                        static_cast<const std::byte*>(surface->pixels)+size_t(surface->pitch)*y,row);
        vmaFlushAllocation(staging->allocator,staging->memory,0,VK_WHOLE_SIZE);
        sampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge, .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge});
        texture = ImGui_ImplVulkan_AddTexture(*sampler,*image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    ~Eclipse() {
        if (texture) ImGui_ImplVulkan_RemoveTexture(texture);
    }

    void upload(vk::CommandBuffer cmd) {
        if (!staging || uploaded) return;
        transition(cmd,image.handle,whole,Layout::eUndefined,Layout::eTransferDstOptimal,
                   Stage::eNone,{},Stage::eTransfer,Access::eTransferWrite);
        const vk::BufferImageCopy region{.imageSubresource = {Aspect::eColor,0,0,1},
                                         .imageExtent = {size.width,size.height,1}};
        cmd.copyBufferToImage(staging->handle,image.handle,Layout::eTransferDstOptimal,region);
        transition(cmd,image.handle,whole,Layout::eTransferDstOptimal,Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer,Access::eTransferWrite,Stage::eFragmentShader,Access::eShaderSampledRead);
        uploaded = true;
    }

    void draw(ImVec2 origin, ImVec2 available) const {
        if (!texture) return;
        const float aspect = float(size.width)/float(size.height);
        const float width = std::min(available.x*.65f,available.y*aspect), height = width/aspect;
        const ImVec2 low{origin.x+available.x-width,origin.y+(available.y-height)*.5f};
        const ImVec2 high{low.x+width,low.y+height};
        auto& list = *ImGui::GetBackgroundDrawList();
        list.AddImage((ImTextureID)texture,low,high);
        const ImU32 opaque = ImGui::GetColorU32(night);
        const ImU32 clear = ImGui::GetColorU32(ImVec4{night.x,night.y,night.z,0});
        list.AddRectFilledMultiColor(low,{low.x+width*.46f,high.y},opaque,clear,clear,opaque);
        list.AddRectFilledMultiColor(low,{high.x,low.y+height*.04f},opaque,opaque,clear,clear);
        list.AddRectFilledMultiColor({low.x,high.y-height*.04f},high,clear,clear,opaque,opaque);
    }
};

class Screen {
public:
    Screen(SDL_Window* target, GPU& device) : window(target), gpu(device), context(target) {
        const auto formats = gpu.physical.getSurfaceFormatsKHR(*gpu.surface);
        const auto found = std::ranges::find_if(formats,[](const auto& f) {
            return (f.format == Format::eB8G8R8A8Unorm || f.format == Format::eR8G8B8A8Unorm) &&
                   f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
        });
        if (found == formats.end()) throw std::runtime_error("Superfície sem formato RGBA/BGRA UNORM");
        format = *found;
        cmd = gpu.allocate();
        acquired = gpu.device->createSemaphoreUnique({});
        submitted = gpu.device->createFenceUnique({.flags = vk::FenceCreateFlagBits::eSignaled});
        const VkFormat color = VkFormat(format.format);
        ImGui_ImplVulkan_InitInfo init{};
        init.ApiVersion = VK_API_VERSION_1_3;
        init.Instance = *gpu.instance;
        init.PhysicalDevice = gpu.physical;
        init.Device = *gpu.device;
        init.QueueFamily = gpu.family;
        init.Queue = gpu.queue;
        init.MinImageCount = init.ImageCount = 2; // Um quadro em voo por vez, seja qual for a swapchain.
        init.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE + 1;
        init.UseDynamicRendering = true;
        init.PipelineRenderingCreateInfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                            .colorAttachmentCount = 1, .pColorAttachmentFormats = &color};
        init.CheckVkResultFn = check;
        if (!ImGui_ImplVulkan_Init(&init)) throw std::runtime_error("Falha ao iniciar ImGui/Vulkan");
    }
    Screen(const Screen&) = delete;
    ~Screen() {
        vkDeviceWaitIdle(*gpu.device);
        eclipse.reset();
        ImGui_ImplVulkan_Shutdown();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
    }

    const skin::Brand& brand() const { return context.brand; }
    // Escondida, a apresentação poderia prender o canal até a janela voltar.
    bool visible() const {
        return !(SDL_GetWindowFlags(window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED));
    }

    // Um quadro no ritmo da tela; falso quando ele não chegou a ser apresentado.
    bool present(const auto& draw) {
        if (!visible()) return false;
        int width = 0, height = 0;
        if (!SDL_GetWindowSizeInPixels(window,&width,&height)) throw std::runtime_error(SDL_GetError());
        const vk::Extent2D pixels{uint32_t(width),uint32_t(height)};
        if ((rebuild || pixels != asked) && !resize(pixels)) return false;

        const VkFence fence = *submitted;
        check(vkWaitForFences(*gpu.device,1,&fence,VK_TRUE,UINT64_MAX));
        if (!eclipse) eclipse.emplace(gpu);
        else if (eclipse->uploaded && eclipse->staging) eclipse->staging.reset();
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        const auto& viewport = *ImGui::GetMainViewport();
        eclipse->draw(viewport.Pos,viewport.Size);
        draw();
        ImGui::Render();

        uint32_t index = 0;
        constexpr uint64_t patience = 100'000'000; // 0,1 s: um compositor parado não segura cancelar nem fechar.
        const auto taken = vkAcquireNextImageKHR(*gpu.device,*chain,patience,*acquired,nullptr,&index);
        if (taken == VK_TIMEOUT || taken == VK_NOT_READY) return false;
        if (taken == VK_ERROR_OUT_OF_DATE_KHR) {
            rebuild = true;
            return false;
        }
        if (taken != VK_SUBOPTIMAL_KHR) check(taken);
        const auto& target = targets[index];
        record(target.image,*target.view);

        gpu.device->resetFences(*submitted);
        const vk::PipelineStageFlags stage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
        gpu.queue.submit(vk::SubmitInfo{.waitSemaphoreCount = 1, .pWaitSemaphores = &*acquired,
            .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &cmd,
            .signalSemaphoreCount = 1, .pSignalSemaphores = &*target.rendered},*submitted);
        const vk::PresentInfoKHR info{.waitSemaphoreCount = 1, .pWaitSemaphores = &*target.rendered,
            .swapchainCount = 1, .pSwapchains = &*chain, .pImageIndices = &index};
        const auto result = vkQueuePresentKHR(gpu.queue,&static_cast<const VkPresentInfoKHR&>(info));
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) rebuild = true;
        else check(result);
        return result != VK_ERROR_OUT_OF_DATE_KHR;
    }

private:
    struct Target {
        vk::Image image;
        vk::UniqueImageView view;
        vk::UniqueSemaphore rendered;
    };

    bool resize(vk::Extent2D pixels) {
        const auto caps = gpu.physical.getSurfaceCapabilitiesKHR(*gpu.surface);
        vk::Extent2D size = caps.currentExtent;
        if (size.width == UINT32_MAX) {
            size.width = std::clamp(pixels.width,caps.minImageExtent.width,caps.maxImageExtent.width);
            size.height = std::clamp(pixels.height,caps.minImageExtent.height,caps.maxImageExtent.height);
        }
        if (!pixels.width || !pixels.height || !size.width || !size.height) return false;
        gpu.device->waitIdle();
        uint32_t count = std::max(caps.minImageCount,3u);
        if (caps.maxImageCount) count = std::min(count,caps.maxImageCount);
        auto next = gpu.device->createSwapchainKHRUnique({.surface = *gpu.surface, .minImageCount = count,
            .imageFormat = format.format, .imageColorSpace = format.colorSpace, .imageExtent = size,
            .imageArrayLayers = 1, .imageUsage = Usage::eColorAttachment, .preTransform = caps.currentTransform,
            .compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque, .presentMode = vk::PresentModeKHR::eFifo,
            .clipped = true, .oldSwapchain = chain.get()});
        targets.clear();
        chain = std::move(next);
        for (const auto image : gpu.device->getSwapchainImagesKHR(*chain)) {
            auto view = gpu.device->createImageViewUnique({.image = image, .viewType = vk::ImageViewType::e2D,
                                                           .format = format.format, .subresourceRange = whole});
            targets.push_back({image,std::move(view),gpu.device->createSemaphoreUnique({})});
        }
        extent = size;
        asked = pixels;
        rebuild = false;
        return true;
    }

    void record(vk::Image image, vk::ImageView view) {
        constexpr auto output = Stage::eColorAttachmentOutput;
        constexpr auto write = Access::eColorAttachmentWrite;
        cmd.begin(vk::CommandBufferBeginInfo{.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        eclipse->upload(cmd);
        transition(cmd,image,whole,Layout::eUndefined,Layout::eColorAttachmentOptimal,output,{},output,write);
        const vk::RenderingAttachmentInfo color{.imageView = view, .imageLayout = Layout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearColorValue(std::array{night.x,night.y,night.z,1.f})};
        cmd.beginRendering(vk::RenderingInfo{.renderArea = vk::Rect2D{{0,0},extent}, .layerCount = 1,
                                             .colorAttachmentCount = 1, .pColorAttachments = &color});
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(),cmd);
        cmd.endRendering();
        transition(cmd,image,whole,Layout::eColorAttachmentOptimal,Layout::ePresentSrcKHR,output,write,Stage::eNone,{});
        cmd.end();
    }

    SDL_Window* window;
    GPU& gpu;
    Interface context;
    std::optional<Eclipse> eclipse;
    vk::SurfaceFormatKHR format;
    vk::Extent2D extent{}, asked{}; // Da swapchain e da janela que a pediu.
    vk::UniqueSwapchainKHR chain;
    std::vector<Target> targets;
    vk::CommandBuffer cmd;
    vk::UniqueSemaphore acquired;
    vk::UniqueFence submitted;
    bool rebuild = true;
};

// Linhas do canal, um byte por vez: o que vier depois da última já é do protocolo da edição.
class Lines {
public:
    explicit Lines(const ipc::Socket& source) : channel(source) {}
    bool closed = false;

    std::optional<std::string> next() {
        for (char byte;;) {
            const auto got = channel.receive(&byte,1);
            if (got.state == ipc::State::Interrupted) continue;
            if (got.state == ipc::State::WouldBlock) return {};
            if (got.state != ipc::State::Data) {
                closed = true;
                return {};
            }
            if (byte == '\n') return std::exchange(partial,{});
            partial += byte;
        }
    }

private:
    const ipc::Socket& channel;
    std::string partial;
};

struct Progress {
    enum class Phase { Preparing, Failed, Cancelling, Loading } phase = Phase::Preparing;
    std::string name, stage, cause, fix, package;
    float share = -1, shown = 0; // `share` negativo: sem medida. `shown` é a parte já desenhada.
    const char* order = nullptr; // Pedido que falta enviar.

    void ask(const char* what) {
        order = what;
        phase = std::string_view(what) == "tentar" ? Phase::Preparing : Phase::Cancelling;
        stage.clear();
        share = -1;
        shown = 0;
    }

    void receive(const nlohmann::json& line) {
        if (phase == Phase::Cancelling) return; // A resposta ao cancelamento é o fim do canal.
        if (const auto at = line.find("preparando"); at != line.end()) {
            phase = Phase::Preparing;
            name = at->at("nome").get<std::string>();
            stage = at->at("etapa").get<std::string>();
            const auto& part = at->at("progresso");
            share = part.is_number() ? std::clamp(part.get<float>(),0.f,1.f) : -1.f;
            shown = std::min(shown,std::max(share,0.f)); // Outro trabalho recomeça do valor dele.
        } else if (const auto failure = line.find("falha"); failure != line.end()) {
            phase = Phase::Failed;
            name = failure->at("nome").get<std::string>();
            cause = failure->at("causa").get<std::string>();
            fix = failure->at("correcao").get<std::string>();
        } else if (const auto ready = line.find("pronto"); ready != line.end()) {
            package = ready->get<std::string>();
            phase = Phase::Loading;
        }
    }

    void draw(const skin::Brand& brand) {
        const auto& viewport = *ImGui::GetMainViewport();
        const ImVec2 size = viewport.Size;
        const float side = std::round(size.x*.08f), width = std::min(560.f,size.x*.40f);
        ui::signature(*ImGui::GetBackgroundDrawList(),
                      {viewport.Pos.x+side,viewport.Pos.y+std::round(size.y*.43f)},brand);
        // A falha é outra janela para o teclado já começar em "Tentar novamente".
        const bool failed = phase == Phase::Failed;
        const float top = std::round(size.y*(failed ? .60f : .73f));
        ImGui::SetNextWindowPos({viewport.Pos.x+side,viewport.Pos.y+top});
        ImGui::SetNextWindowSize({width,std::max(0.f,size.y-16-top)});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,ImVec2(0,0));
        ImGui::Begin(failed ? "##falha" : "##espera",nullptr,ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                              ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                              ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar();
        const float available = ImGui::GetContentRegionAvail().x;
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+available);
        failed ? drawFailure() : drawWait(available);
        ImGui::PopTextWrapPos();
        ImGui::End();
    }

private:
    void heading(const std::string& text) const {
        ImGui::PushFont(ui::type.bold);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopFont();
    }

    void drawFailure() {
        heading("Não foi possível abrir "+name);
        ImGui::Dummy({0,4});
        ImGui::PushStyleColor(ImGuiCol_Text,skin::error);
        ImGui::TextUnformatted(cause.c_str());
        ImGui::PopStyleColor();
        if (!fix.empty()) ImGui::TextUnformatted(fix.c_str());
        ImGui::Dummy({0,12});
        if (ui::primary("Tentar novamente")) ask("tentar");
        ImGui::SetItemDefaultFocus();
        // Sem o cursor de navegação, Enter só funciona depois de usar as setas.
        if (ImGui::IsWindowAppearing()) ImGui::SetNavCursorVisible(true);
        ImGui::SameLine();
        if (ImGui::Button("Projetos")) ask("cancelar");
    }

    void drawWait(float width) {
        const bool loading = phase == Phase::Loading, cancelling = phase == Phase::Cancelling;
        heading(cancelling ? "Cancelando" : name.empty() ? "Abrindo o projeto" : "Abrindo "+name);
        std::string detail = cancelling ? "Voltando aos projetos" : loading ? "Carregando a cena 3D" : stage;
        const bool known = !loading && !cancelling && share >= 0;
        shown = skin::smoothProgress(shown,std::max(share,0.f),ImGui::GetIO().DeltaTime);
        if (known) {
            const std::string percent = std::to_string(int(std::round(shown*100)))+" %";
            const float percentWidth = ImGui::CalcTextSize(percent.c_str()).x;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddText({at.x+width-percentWidth,at.y},ImGui::GetColorU32(skin::accent),
                                                percent.c_str());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+std::max(1.f,width-percentWidth-8));
        }
        ImGui::PushStyleColor(ImGuiCol_Text,skin::soft);
        ImGui::TextUnformatted(detail.empty() ? " " : detail.c_str()); // Sem etapa, a barra não muda de lugar.
        ImGui::PopStyleColor();
        if (known) ImGui::PopTextWrapPos();
        ImGui::Dummy({0,4});

        const ImVec2 at = ImGui::GetCursorScreenPos();
        auto& list = *ImGui::GetWindowDrawList();
        const auto bar = [&](float from, float to, const ImVec4& color) {
            list.AddRectFilled({at.x+from,at.y},{at.x+to,at.y+3},ImGui::GetColorU32(color));
        };
        bar(0,width,skin::rgb(0x1d3b38));
        if (known) bar(0,width*shown,skin::accent);
        else { // Sem medida, um trecho vai e volta.
            const float part = width*.28f, from = float(.5-.5*std::cos(ImGui::GetTime()*2.6))*(width-part);
            bar(from,from+part,skin::accent);
        }
        ImGui::Dummy({width,16});
        if (loading || cancelling) return;
        if (ImGui::Button("Projetos")) ask("cancelar");
        ImGui::SetItemTooltip("Para o preparo e volta aos projetos (Esc). Os pacotes já prontos ficam guardados.");
    }
};
} // namespace

std::shared_ptr<GPU> openGPU(SDL_Window* window, bool validation) {
    return std::make_shared<GPU>(window,validation);
}

std::string awaitScene(SDL_Window* window, const ipc::Socket& channel, GPU& gpu) {
    using Phase = Progress::Phase;
    std::optional<Screen> screen;
    if (gpu.surface) screen.emplace(window,gpu);
    Lines lines(channel);
    Progress progress;
    const auto send = [&](const char* order) { channel.writeAll("{\"op\":\""+std::string(order)+"\"}\n"); };
    bool announced = false;
    int attempts = 0;
    for (;;) {
        for (SDL_Event event; SDL_PollEvent(&event);) {
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return {};
            if (screen) ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_ESCAPE &&
                progress.phase != Phase::Cancelling) progress.ask("cancelar");
        }
        while (progress.phase != Phase::Loading) {
            const auto line = lines.next();
            if (!line) break;
            progress.receive(nlohmann::json::parse(*line));
        }
        if (lines.closed) return {};
        const bool shown = screen && screen->present([&] { progress.draw(screen->brand()); });
        if (shown && !std::exchange(announced,true))
            std::fprintf(stderr,"[abertura] interface em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
        if (progress.order) send(std::exchange(progress.order,nullptr));
        // O aviso de carga fica na tela enquanto o renderizador nasce; sem conseguir apresentá-lo, a cena não espera.
        if (progress.phase == Phase::Loading && (shown || !screen || !screen->visible() || ++attempts == 5)) {
            send("abrir");
            std::fprintf(stderr,"[abertura] cena liberada em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
            return std::move(progress.package);
        }
        if (!shown) {
            bool readable{}, writable{};
            if (channel.wait(true,false,16,readable,writable) < 0) return {};
        }
    }
}
}
