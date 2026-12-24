#include "upscale.hpp"

#ifdef VIGILIA_DLSS
#include <nvsdk_ngx_helpers_vk.h>

namespace venn {
namespace {
constexpr const char* project = "6f1f3a52-5c0e-4d0b-9a57-3b8f0e6d2c41";

struct Discovery {
    std::wstring folder = std::filesystem::path(SDL_GetBasePath()).wstring();
    std::wstring data;
    const wchar_t* folders[1]{folder.c_str()};
    NVSDK_NGX_FeatureCommonInfo common{};
    NVSDK_NGX_FeatureDiscoveryInfo info{};
    Discovery() {
        std::unique_ptr<char, decltype(&SDL_free)> path(SDL_GetPrefPath("Vigilia", "Vigilia"), SDL_free);
        data = path ? std::filesystem::path(path.get()).wstring() : folder;
        common.PathListInfo = {folders, 1};
        common.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
        // Sem função própria, calar os registros faz a inicialização falhar.
        common.LoggingInfo.LoggingCallback = [](const char*, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {};
        common.LoggingInfo.DisableOtherLoggingSinks = true;
        info.SDKVersion = NVSDK_NGX_Version_API;
        info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
        info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
        info.Identifier.v.ProjectDesc = {project, NVSDK_NGX_ENGINE_TYPE_CUSTOM, VIGILIA_VERSION};
        info.ApplicationDataPath = data.c_str();
        info.FeatureInfo = &common;
    }
};
// O NGX guarda ponteiros desta estrutura enquanto estiver iniciado.
const Discovery& discovery() {
    static const Discovery value;
    return value;
}
std::vector<std::string> names(const VkExtensionProperties* found, uint32_t count) {
    std::vector<std::string> result;
    for (uint32_t i = 0; i < count; ++i) result.emplace_back(found[i].extensionName);
    return result;
}
NVSDK_NGX_Resource_VK resource(const Upscaler::Input& input, bool writes) {
    const VkImageSubresourceRange range = input.image.range;
    return NVSDK_NGX_Create_ImageView_Resource_VK(*input.image.view, input.image.handle, range,
        VkFormat(input.format), input.size.width, input.size.height, writes);
}
}

std::vector<std::string> upscaleInstanceExtensions() {
    uint32_t count = 0;
    VkExtensionProperties* found = nullptr;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&discovery().info, &count, &found)))
        return {};
    return names(found, count);
}
std::vector<std::string> upscaleDeviceExtensions(vk::Instance instance, vk::PhysicalDevice physical) {
    uint32_t count = 0;
    VkExtensionProperties* found = nullptr;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(
            instance, physical, &discovery().info, &count, &found)))
        return {};
    return names(found, count);
}

Upscaler::Upscaler(const GPU& gpu) : gpu{gpu} {
    if (!gpu.upscaling) {
        reason = "Exige uma placa NVIDIA RTX com driver compatível.";
        return;
    }
    NVSDK_NGX_FeatureRequirement need{};
    if (const auto result = NVSDK_NGX_VULKAN_GetFeatureRequirements(*gpu.instance, gpu.physical, &discovery().info, &need);
        NVSDK_NGX_FAILED(result)) fail("consulta", result);
    else if (need.FeatureSupported & NVSDK_NGX_FeatureSupportResult_DriverVersionUnsupported)
        reason = "O driver NVIDIA instalado é antigo para o DLSS.";
    else if (need.FeatureSupported)
        reason = "Esta placa ou sistema não oferece DLSS.";
}
Upscaler::~Upscaler() {
    if (!started) return;
    release();
    if (parameters) NVSDK_NGX_VULKAN_DestroyParameters(static_cast<NVSDK_NGX_Parameter*>(parameters));
    NVSDK_NGX_VULKAN_Shutdown1(*gpu.device);
}
bool Upscaler::fail(const char* step, int result) {
    const std::wstring detail = GetNGXResultAsString(NVSDK_NGX_Result(result));
    reason = std::string("O DLSS falhou (") + step + "): " + std::string(detail.begin(), detail.end());
    return false;
}
vk::Extent2D Upscaler::inner(Upscale mode, vk::Extent2D output) {
    if (mode == Upscale::Off || !reason.empty()) return {};
    if (!started) {
        const auto& d = discovery();
        if (const auto result = NVSDK_NGX_VULKAN_Init_with_ProjectID(project, NVSDK_NGX_ENGINE_TYPE_CUSTOM, VIGILIA_VERSION,
                d.data.c_str(), *gpu.instance, gpu.physical, *gpu.device, nullptr, nullptr, &d.common);
            NVSDK_NGX_FAILED(result)) return fail("início", result), vk::Extent2D{};
        started = true;
        NVSDK_NGX_Parameter* values{};
        if (const auto result = NVSDK_NGX_VULKAN_GetCapabilityParameters(&values); NVSDK_NGX_FAILED(result))
            return fail("capacidades", result), vk::Extent2D{};
        parameters = values;
        int available = 0;
        if (NVSDK_NGX_FAILED(NVSDK_NGX_Parameter_GetI(values, NVSDK_NGX_Parameter_SuperSampling_Available, &available)) || !available) {
            reason = "O DLSS não carregou o modelo desta placa.";
            return {};
        }
    }
    auto* values = static_cast<NVSDK_NGX_Parameter*>(parameters);
    quality = mode == Upscale::Native ? NVSDK_NGX_PerfQuality_Value_DLAA :
              mode == Upscale::Quality ? NVSDK_NGX_PerfQuality_Value_MaxQuality :
              mode == Upscale::Balanced ? NVSDK_NGX_PerfQuality_Value_Balanced : NVSDK_NGX_PerfQuality_Value_MaxPerf;
    if (mode == Upscale::Native) return output;
    void* callback = nullptr;
    NVSDK_NGX_Parameter_GetVoidPointer(values, NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback);
    if (!callback) {
        reason = "O DLSS não informou os tamanhos desta placa.";
        return {};
    }
    NVSDK_NGX_Parameter_SetUI(values, NVSDK_NGX_Parameter_Width, output.width);
    NVSDK_NGX_Parameter_SetUI(values, NVSDK_NGX_Parameter_Height, output.height);
    NVSDK_NGX_Parameter_SetI(values, NVSDK_NGX_Parameter_PerfQualityValue, quality);
    NVSDK_NGX_Parameter_SetI(values, NVSDK_NGX_Parameter_RTXValue, false);
    if (const auto result = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(callback)(values);
        NVSDK_NGX_FAILED(result)) return fail("tamanho", result), vk::Extent2D{};
    vk::Extent2D size;
    NVSDK_NGX_Parameter_GetUI(values, NVSDK_NGX_Parameter_OutWidth, &size.width);
    NVSDK_NGX_Parameter_GetUI(values, NVSDK_NGX_Parameter_OutHeight, &size.height);
    if (size.width && size.height) return size;
    reason = "O DLSS não oferece este modo na resolução atual.";
    return {};
}
void Upscaler::release() {
    if (feature) NVSDK_NGX_VULKAN_ReleaseFeature(static_cast<NVSDK_NGX_Handle*>(feature));
    feature = nullptr;
}
bool Upscaler::evaluate(vk::CommandBuffer cmd, const Quadro& q) {
    auto* values = static_cast<NVSDK_NGX_Parameter*>(parameters);
    if (!feature) {
        NVSDK_NGX_DLSS_Create_Params create{};
        create.Feature = {q.color.size.width, q.color.size.height, q.output.size.width, q.output.size.height,
                          NVSDK_NGX_PerfQuality_Value(quality)};
        create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                      NVSDK_NGX_DLSS_Feature_Flags_AutoExposure |
                                      NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
        NVSDK_NGX_Handle* handle{};
        if (const auto result = NGX_VULKAN_CREATE_DLSS_EXT1(*gpu.device, cmd, 1, 1, &handle, values, &create);
            NVSDK_NGX_FAILED(result)) return fail("criação", result);
        feature = handle;
    }
    auto color = resource(q.color, false), depth = resource(q.depth, false), motion = resource(q.motion, false),
         output = resource(q.output, true);
    NVSDK_NGX_VK_DLSS_Eval_Params eval{};
    eval.Feature.pInColor = &color;
    eval.Feature.pInOutput = &output;
    eval.pInDepth = &depth;
    eval.pInMotionVectors = &motion;
    eval.InJitterOffsetX = q.jitter.x;
    eval.InJitterOffsetY = q.jitter.y;
    eval.InRenderSubrectDimensions = {q.color.size.width, q.color.size.height};
    eval.InReset = q.reset;
    eval.InMVScaleX = float(q.color.size.width);
    eval.InMVScaleY = float(q.color.size.height);
    eval.InFrameTimeDeltaInMsec = q.milliseconds;
    if (const auto result = NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, static_cast<NVSDK_NGX_Handle*>(feature), values, &eval);
        NVSDK_NGX_FAILED(result)) return fail("quadro", result);
    return true;
}
}
#else
namespace venn {
std::vector<std::string> upscaleInstanceExtensions() { return {}; }
std::vector<std::string> upscaleDeviceExtensions(vk::Instance, vk::PhysicalDevice) { return {}; }
Upscaler::Upscaler(const GPU& gpu) : gpu{gpu}, reason{"Esta compilação não inclui o DLSS."} {}
Upscaler::~Upscaler() = default;
vk::Extent2D Upscaler::inner(Upscale, vk::Extent2D) { return {}; }
void Upscaler::release() {}
bool Upscaler::evaluate(vk::CommandBuffer, const Quadro&) { return false; }
}
#endif
