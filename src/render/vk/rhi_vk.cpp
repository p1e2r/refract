// Vulkan backend of the RHI. Native Vulkan on Windows/Linux, MoltenVK on macOS. Loaded at runtime
// through volk (no link-time dependency on a Vulkan SDK). Requires Vulkan 1.1.
//
// Model: GL-like immediate state. Pipelines are created lazily per (shader, render-pass class,
// render state) and cached; descriptor sets are cached per texture/sampler combination, with the two
// uniform blocks bound as dynamic uniform buffers from a per-frame ring.
#include "render/rhi.h"
#include "render/shader_table.h"
#include "core/log.h"
#include <volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rf::rhi {

void prepareVulkanLoader() {
#ifdef __APPLE__
    // Use the Vulkan loader + MoltenVK bundled with the app (Contents/Frameworks + Contents/Resources/vulkan/icd.d,
    // or next to the binary) when present; otherwise fall back to whatever the system provides.
    const char* basePtr = SDL_GetBasePath();
    std::string base = basePtr ? basePtr : "";
    auto exists = [](const std::string& p) { SDL_PathInfo info; return SDL_GetPathInfo(p.c_str(), &info) && info.type == SDL_PATHTYPE_FILE; };
    if (!SDL_getenv("VK_ICD_FILENAMES") && !SDL_getenv("VK_DRIVER_FILES")) {
        for (std::string icd : {base + "vulkan/icd.d/MoltenVK_icd.json", base + "../Resources/vulkan/icd.d/MoltenVK_icd.json",
                                base + "MoltenVK_icd.json"}) {
            if (exists(icd)) {
                SDL_setenv_unsafe("VK_ICD_FILENAMES", icd.c_str(), 1);
                SDL_setenv_unsafe("VK_DRIVER_FILES", icd.c_str(), 1);
                RF_LOG("vulkan: using bundled ICD %s", icd.c_str());
                break;
            }
        }
    }
    if (!SDL_GetHint(SDL_HINT_VULKAN_LIBRARY)) {
        for (std::string lib : {base + "libvulkan.1.dylib", base + "../Frameworks/libvulkan.1.dylib",
                                base + "libMoltenVK.dylib", base + "../Frameworks/libMoltenVK.dylib"}) {
            if (exists(lib)) { SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, lib.c_str()); RF_LOG("vulkan: using bundled %s", lib.c_str()); break; }
        }
    }
#endif
}

namespace {

#define VKCHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { RF_LOG("vulkan: %s failed (%d) at %s:%d", #x, (int)r_, __FILE__, __LINE__); } } while (0)

constexpr int kFrames = 2;
constexpr VkDeviceSize kUboRing = 32ull << 20;     // per frame
constexpr VkDeviceSize kVtxRing = 8ull << 20;      // per frame
constexpr VkDeviceSize kUboRange = 8192;           // descriptor range for both uniform slots (>= PassUniforms; skinned models put a 128-bone palette in Draw)

struct VkTex : Texture {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    VkImageView view = VK_NULL_HANDLE;      // all mips/layers (sampling)
    VkImageView rtView = VK_NULL_HANDLE;    // level 0 (attachment)
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    int levels = 1;
};
struct VkBuf : Buffer { VkBuffer buf = VK_NULL_HANDLE; VmaAllocation alloc = nullptr; };
struct VkShaderObj : Shader { VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE; };
struct VkTarget : RenderTarget {
    int cls = 0;
    VkImage depth = VK_NULL_HANDLE; VmaAllocation depthAlloc = nullptr; VkImageView depthView = VK_NULL_HANDLE;
    VkImageLayout depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkFramebuffer fb = VK_NULL_HANDLE;
};

VkCompareOp cmpVk(Compare c) {
    static const VkCompareOp t[] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
                                    VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    return t[(int)c];
}
VkStencilOp opVk(StencilOp o) {
    static const VkStencilOp t[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE,
                                    VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP};
    return t[(int)o];
}
VkFormat fmtVk(Format f) {
    switch (f) {
        case Format::RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
        case Format::RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case Format::BC1: return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
        case Format::BC1A: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case Format::BC2: return VK_FORMAT_BC2_UNORM_BLOCK;
        case Format::BC3: return VK_FORMAT_BC3_UNORM_BLOCK;
        default: return VK_FORMAT_UNDEFINED;
    }
}
float halfToFloat(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, x;
    if (e == 0) {
        if (!m) x = s;
        else { e = 1; while (!(m & 0x400)) { m <<= 1; e--; } m &= 0x3FF; x = s | ((e + 112) << 23) | (m << 13); }
    } else if (e == 31) x = s | 0x7F800000 | (m << 13);
    else x = s | ((e + 112) << 23) | (m << 13);
    float f; std::memcpy(&f, &x, 4); return f;
}

uint32_t stateBits(const RenderState& s) {
    uint32_t b = 0;
    b |= (uint32_t)s.depthTest;
    b |= (uint32_t)s.depthWrite << 1;
    b |= (uint32_t)s.depthFunc << 2;
    b |= (uint32_t)s.stencilTest << 5;
    b |= (uint32_t)s.stencilFunc << 6;
    b |= (uint32_t)s.stencilFail << 9;
    b |= (uint32_t)s.depthFail << 12;
    b |= (uint32_t)s.stencilPass << 15;
    b |= (uint32_t)s.colorWrite << 18;
    b |= (uint32_t)s.blend << 19;
    b |= (uint32_t)s.depthBias << 21;
    return b;
}

struct DescKey {
    std::array<VkImageView, 8> views{};
    std::array<VkSampler, 8> samplers{};
    bool operator==(const DescKey& o) const { return views == o.views && samplers == o.samplers; }
};
struct DescKeyHash {
    size_t operator()(const DescKey& k) const {
        size_t h = 1469598103934665603ull;
        for (int i = 0; i < 8; i++) {
            h = (h ^ (size_t)(uintptr_t)k.views[i]) * 1099511628211ull;
            h = (h ^ (size_t)(uintptr_t)k.samplers[i]) * 1099511628211ull;
        }
        return h;
    }
};

class VkDevice_ final : public Device {
public:
    VkDevice_(SDL_Window* w, bool validate) : win_(w), validate_(validate) {}
    bool init(std::string& err);
    ~VkDevice_() override;

    Backend backend() const override { return Backend::Vulkan; }
    const char* description() const override { return desc_.c_str(); }
    bool supportsBC() const override { return bc_ && !bcDisabledByEnv(); }

    Texture* createTexture(const TextureDesc& d, const void* const* mipData, const size_t* mipSizes) override;
    void destroyTexture(Texture* t) override;
    Buffer* createBuffer(BufferKind kind, size_t bytes, const void* data) override;
    void destroyBuffer(Buffer* b) override;
    Shader* createShader(const char* vs, const char* fs, const VertexLayout& layout, const char* const samplerNames[8]) override;
    RenderTarget* createRenderTarget(Texture* color, bool depthStencil) override;
    void destroyRenderTarget(RenderTarget* rt) override;

    bool beginFrame(int w, int h) override;
    void endFrame() override;
    void setVsync(bool on) override { if (on != vsync_) { vsync_ = on; swapDirty_ = true; } }
    void requestScreenshot(const std::string& path) override { shot_ = path; }
    void waitIdle() override { if (device_) vkDeviceWaitIdle(device_); }

    void beginPass(RenderTarget* rt, const float* clearColor, bool clearDepthStencil) override;
    void endPass() override;
    void setState(const RenderState& s) override { state_ = s; }
    void setShader(Shader* s) override { shader_ = static_cast<VkShaderObj*>(s); }
    void setVertexBuffer(Buffer* b, size_t offset) override { vb_ = static_cast<VkBuf*>(b); vbOff_ = offset; }
    void setIndexBuffer(Buffer* b) override { ib_ = static_cast<VkBuf*>(b); }
    void setTexture(int slot, Texture* t, const SamplerDesc* ov) override;
    void setUniforms(int slot, const void* data, size_t bytes) override;
    void draw(int first, int count) override;
    void drawIndexed(int first, int count) override;
    void drawTransient(const void* v, size_t bytes, int count) override;
    void generateMips(Texture* t) override;
    bool updateTexture(Texture* t, int x, int y, int w, int h, const void* rgba8) override;
    bool readback1x1(RenderTarget* rt, float out[4]) override;

    void imguiInit(SDL_Window* w) override;
    void imguiNewFrame() override { ImGui_ImplVulkan_NewFrame(); }
    void imguiRender(ImDrawData* dd) override;
    void imguiShutdown() override { if (imgui_) { vkDeviceWaitIdle(device_); ImGui_ImplVulkan_Shutdown(); imgui_ = false; } }

private:
    struct Frame {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquire = VK_NULL_HANDLE;
        VkBuffer readback = VK_NULL_HANDLE; VmaAllocation readbackAlloc = nullptr; void* readbackPtr = nullptr;
        bool readbackPending = false;
    };
    struct Ring { VkBuffer buf = VK_NULL_HANDLE; VmaAllocation alloc = nullptr; uint8_t* ptr = nullptr; VkDeviceSize size = 0; };

    bool createSwapchain();
    void destroySwapchain();
    VkRenderPass renderPass(int cls, bool clearColor, bool clearDS);
    int classFor(VkFormat color, bool ds);
    VkSampler sampler(const SamplerDesc& s, bool hasMips);
    VkPipeline pipeline();
    VkDescriptorSet descriptorSet();
    bool prepareDraw();
    void transition(VkCommandBuffer cmd, VkTex* t, VkImageLayout to, int baseLevel = 0, int levels = -1, VkImageLayout from = VK_IMAGE_LAYOUT_MAX_ENUM);
    VkCommandBuffer uploadCmd();
    void flushUploads(bool wait);
    void destroyPending();
    void createRing(Ring& r, VkDeviceSize size, VkBufferUsageFlags usage);
    void destroyTextureNow(VkTex* t);
    void destroyBufferNow(VkBuf* b);
    void destroyTargetNow(VkTarget* t);

    SDL_Window* win_;
    bool validate_;
    std::string desc_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t qfam_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VmaAllocator vma_ = nullptr;
    VkFormat depthFormat_ = VK_FORMAT_UNDEFINED;
    bool bc_ = false, aniso_ = false;
    float maxAniso_ = 1.f;
    uint32_t apiVersion_ = VK_API_VERSION_1_1;

    // swapchain
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D swapExtent_{};
    std::vector<VkImage> swapImages_;
    std::vector<VkImageView> swapViews_;
    std::vector<VkFramebuffer> swapFbs_;
    std::vector<VkSemaphore> renderDone_;   // per swapchain image
    bool swapTransferSrc_ = false, vsync_ = true, swapDirty_ = false;
    uint32_t imageIndex_ = 0;
    uint32_t minImageCount_ = 2;

    Frame frames_[kFrames];
    int frame_ = 0;
    bool inFrame_ = false;
    Ring ubo_, vtx_;
    VkDeviceSize uboHead_ = 0, vtxHead_ = 0, uboAlign_ = 256;

    // pipelines / descriptors
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout_ = VK_NULL_HANDLE;
    VkPipelineCache pipeCache_ = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkRenderPass> passes_;              // (cls, clearC, clearDS)
    std::unordered_map<uint64_t, VkPipeline> pipelines_;
    std::unordered_map<uint32_t, VkSampler> samplers_;
    std::vector<VkDescriptorPool> descPools_;
    int descPoolUsed_ = 0;
    std::unordered_map<DescKey, VkDescriptorSet, DescKeyHash> descCache_;
    std::vector<std::pair<VkFormat, bool>> classes_;                 // index = class id (0 = swapchain)

    // current pass + state
    VkTarget* rt_ = nullptr;
    bool inPass_ = false, windowPass_ = false;
    int passCls_ = 0;
    VkRenderPass passRP_ = VK_NULL_HANDLE;
    RenderState state_;
    VkShaderObj* shader_ = nullptr;
    VkBuf* vb_ = nullptr; size_t vbOff_ = 0; VkBuf* ib_ = nullptr;
    VkTex* tex_[8] = {};
    SamplerDesc texSampler_[8];
    bool texOverride_[8] = {};
    uint32_t uboOff_[2] = {0, 0};
    // what is bound in the command buffer
    VkPipeline boundPipe_ = VK_NULL_HANDLE;
    VkDescriptorSet boundSet_ = VK_NULL_HANDLE;
    uint32_t boundOff_[2] = {~0u, ~0u};
    VkBuffer boundVb_ = VK_NULL_HANDLE; VkDeviceSize boundVbOff_ = ~0ull;
    VkBuffer boundIb_ = VK_NULL_HANDLE;
    int boundRef_ = -1; float boundBias_[2] = {1e30f, 1e30f};

    // uploads
    VkCommandPool uploadPool_ = VK_NULL_HANDLE;
    VkCommandBuffer uploadCmd_ = VK_NULL_HANDLE;
    VkFence uploadFence_ = VK_NULL_HANDLE;
    bool uploadOpen_ = false;
    std::vector<std::pair<VkBuffer, VmaAllocation>> staging_;
    VkDeviceSize stagedBytes_ = 0;

    // lifetime
    std::unordered_set<VkTex*> textures_;
    std::unordered_set<VkBuf*> buffers_;
    std::unordered_set<VkTarget*> targets_;
    std::vector<VkShaderObj*> shaders_;
    std::vector<VkTex*> deadTex_;
    std::vector<VkBuf*> deadBuf_;
    std::vector<VkTarget*> deadRT_;

    std::string shot_;
    bool imgui_ = false;
    VkDescriptorPool imguiPool_ = VK_NULL_HANDLE;
};

int g_validationErrors = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL debugCb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                       const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) g_validationErrors++;
        RF_LOG("vk-validation %s: %s", sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : "warning", data->pMessage);
    }
    return VK_FALSE;
}

bool hasExt(const std::vector<VkExtensionProperties>& v, const char* name) {
    for (auto& e : v) if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

bool VkDevice_::init(std::string& err) {
    auto gipa = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
    if (!gipa) { err = std::string("no Vulkan loader: ") + SDL_GetError(); return false; }
    volkInitializeCustom(gipa);
    uint32_t loaderVer = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&loaderVer);
    if (loaderVer < VK_API_VERSION_1_1) { err = "Vulkan 1.1 loader required"; return false; }

    // ---- instance
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> iexts(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, iexts.data());
    std::vector<const char*> exts;
    Uint32 sdlCount = 0;
    const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&sdlCount);
    if (!sdlExts) { err = SDL_GetError(); return false; }
    for (Uint32 i = 0; i < sdlCount; i++) exts.push_back(sdlExts[i]);
    VkInstanceCreateFlags iflags = 0;
    if (hasExt(iexts, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        iflags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    std::vector<const char*> layers;
    bool debugUtils = false;
    if (validate_) {
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> lp(n);
        vkEnumerateInstanceLayerProperties(&n, lp.data());
        bool found = false;
        for (auto& l : lp) if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) found = true;
        if (found) layers.push_back("VK_LAYER_KHRONOS_validation");
        else RF_LOG("vulkan: --vk-validate requested but VK_LAYER_KHRONOS_validation is not installed");
        if (hasExt(iexts, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) { exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME); debugUtils = true; }
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Refract"; app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName = "Refract"; app.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.flags = iflags; ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = (uint32_t)exts.size(); ici.ppEnabledExtensionNames = exts.data();
    ici.enabledLayerCount = (uint32_t)layers.size(); ici.ppEnabledLayerNames = layers.data();
    VkResult r = vkCreateInstance(&ici, nullptr, &instance_);
    if (r != VK_SUCCESS) { err = "vkCreateInstance failed (" + std::to_string((int)r) + ")"; return false; }
    volkLoadInstance(instance_);
    if (debugUtils) {
        VkDebugUtilsMessengerCreateInfoEXT dci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dci.pfnUserCallback = debugCb;
        vkCreateDebugUtilsMessengerEXT(instance_, &dci, nullptr, &messenger_);
    }
    if (!SDL_Vulkan_CreateSurface(win_, instance_, nullptr, &surface_)) { err = std::string("surface: ") + SDL_GetError(); return false; }

    // ---- physical device: graphics+present queue, swapchain, Vulkan 1.1, cube arrays; prefer discrete
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> pds(n);
    vkEnumeratePhysicalDevices(instance_, &n, pds.data());
    int bestScore = -1;
    for (VkPhysicalDevice pd : pds) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd, &p);
        VkPhysicalDeviceFeatures f; vkGetPhysicalDeviceFeatures(pd, &f);
        if (p.apiVersion < VK_API_VERSION_1_1 || !f.imageCubeArray) continue;
        uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> de(ne); vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, de.data());
        if (!hasExt(de, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
        uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq); vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf.data());
        int fam = -1;
        for (uint32_t i = 0; i < nq; i++) {
            VkBool32 present = VK_FALSE; vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface_, &present);
            if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) { fam = (int)i; break; }
        }
        if (fam < 0) continue;
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > bestScore) { bestScore = score; phys_ = pd; qfam_ = (uint32_t)fam; }
    }
    if (!phys_) { err = "no Vulkan 1.1 GPU with presentation + cube map arrays"; return false; }
    vkGetPhysicalDeviceProperties(phys_, &props_);
    VkPhysicalDeviceFeatures avail; vkGetPhysicalDeviceFeatures(phys_, &avail);
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(phys_, nullptr, &ne, nullptr);
    std::vector<VkExtensionProperties> dexts(ne); vkEnumerateDeviceExtensionProperties(phys_, nullptr, &ne, dexts.data());

    // ---- device
    float prio = 1.f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qfam_; qci.queueCount = 1; qci.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures feats{};
    feats.imageCubeArray = VK_TRUE;
    feats.textureCompressionBC = avail.textureCompressionBC;
    feats.samplerAnisotropy = avail.samplerAnisotropy;
    std::vector<const char*> dex = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    if (hasExt(dexts, "VK_KHR_portability_subset")) dex.push_back("VK_KHR_portability_subset");   // MoltenVK
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)dex.size(); dci.ppEnabledExtensionNames = dex.data();
    dci.pEnabledFeatures = &feats;
    r = vkCreateDevice(phys_, &dci, nullptr, &device_);
    if (r != VK_SUCCESS) { err = "vkCreateDevice failed (" + std::to_string((int)r) + ")"; return false; }
    volkLoadDevice(device_);
    vkGetDeviceQueue(device_, qfam_, 0, &queue_);
    aniso_ = avail.samplerAnisotropy;
    maxAniso_ = std::min(8.f, props_.limits.maxSamplerAnisotropy);
    uboAlign_ = std::max<VkDeviceSize>(16, props_.limits.minUniformBufferOffsetAlignment);

    auto fmtOk = [&](VkFormat f, VkFormatFeatureFlags need) {
        VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(phys_, f, &fp);
        return (fp.optimalTilingFeatures & need) == need;
    };
    bc_ = avail.textureCompressionBC;
    for (VkFormat f : {VK_FORMAT_BC1_RGB_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK})
        bc_ = bc_ && fmtOk(f, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    if (fmtOk(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depthFormat_ = VK_FORMAT_D24_UNORM_S8_UINT;
    else if (fmtOk(VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depthFormat_ = VK_FORMAT_D32_SFLOAT_S8_UINT;
    else { err = "no depth/stencil format"; return false; }
    if (!fmtOk(VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) {
        err = "RGBA16F render targets with blit/linear filtering are required"; return false;
    }

    VmaVulkanFunctions vf{};
    vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo aci{};
    aci.vulkanApiVersion = VK_API_VERSION_1_1;
    aci.physicalDevice = phys_; aci.device = device_; aci.instance = instance_;
    aci.pVulkanFunctions = &vf;
    if (vmaCreateAllocator(&aci, &vma_) != VK_SUCCESS) { err = "vmaCreateAllocator failed"; return false; }

    // ---- per frame
    for (auto& f : frames_) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pci.queueFamilyIndex = qfam_;
        VKCHECK(vkCreateCommandPool(device_, &pci, nullptr, &f.pool));
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = f.pool; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
        VKCHECK(vkAllocateCommandBuffers(device_, &cai, &f.cmd));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VKCHECK(vkCreateFence(device_, &fci, nullptr, &f.fence));
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VKCHECK(vkCreateSemaphore(device_, &sci, nullptr, &f.acquire));
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = 256; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO;
        ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo ai;
        VKCHECK(vmaCreateBuffer(vma_, &bci, &ac, &f.readback, &f.readbackAlloc, &ai));
        f.readbackPtr = ai.pMappedData;
    }
    createRing(ubo_, kUboRing * kFrames, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    createRing(vtx_, kVtxRing * kFrames, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex = qfam_;
        VKCHECK(vkCreateCommandPool(device_, &pci, nullptr, &uploadPool_));
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = uploadPool_; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
        VKCHECK(vkAllocateCommandBuffers(device_, &cai, &uploadCmd_));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VKCHECK(vkCreateFence(device_, &fci, nullptr, &uploadFence_));
    }

    // ---- shared layout: binding 0/1 = dynamic UBOs (Pass, Draw), 2..9 = textures
    VkDescriptorSetLayoutBinding b[10]{};
    for (int i = 0; i < 10; i++) {
        b[i].binding = (uint32_t)i; b[i].descriptorCount = 1;
        b[i].descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].stageFlags = i < 2 ? (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT) : VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 10; lci.pBindings = b;
    VKCHECK(vkCreateDescriptorSetLayout(device_, &lci, nullptr, &setLayout_));
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1; plci.pSetLayouts = &setLayout_;
    VKCHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &pipeLayout_));
    VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    vkCreatePipelineCache(device_, &pcci, nullptr, &pipeCache_);

    if (!createSwapchain()) { err = "swapchain creation failed"; return false; }
    classes_.push_back({swapFormat_, false});   // class 0 = window

    desc_ = std::string("Vulkan ") + std::to_string(VK_API_VERSION_MAJOR(props_.apiVersion)) + "." +
            std::to_string(VK_API_VERSION_MINOR(props_.apiVersion)) + "." + std::to_string(VK_API_VERSION_PATCH(props_.apiVersion)) +
            " / " + props_.deviceName;
    RF_LOG("vulkan: %s | BC %s | depth %s | aniso %s%s", desc_.c_str(), bc_ ? "yes" : "no (CPU decode)",
           depthFormat_ == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8", aniso_ ? "yes" : "no", layers.empty() ? "" : " | validation on");
    createDefaults();
    return true;
}

void VkDevice_::createRing(Ring& r, VkDeviceSize size, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = size; bci.usage = usage;
    VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo ai;
    VKCHECK(vmaCreateBuffer(vma_, &bci, &ac, &r.buf, &r.alloc, &ai));
    r.ptr = (uint8_t*)ai.pMappedData; r.size = size;
}

bool VkDevice_::createSwapchain() {
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_, surface_, &caps);
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &n, fmts.data());
    // The tonemap pass outputs gamma-encoded values: use a UNORM (non-sRGB) swapchain format.
    VkSurfaceFormatKHR chosen = fmts.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : fmts[0];
    for (auto& f : fmts)
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { chosen = f; break; }
    if (!swapImages_.empty() && chosen.format != swapFormat_) RF_LOG("vulkan: swapchain format changed");
    swapFormat_ = chosen.format;

    vkGetPhysicalDeviceSurfacePresentModesKHR(phys_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(phys_, surface_, &n, modes.data());
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync_) {
        for (auto m : modes) if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
        for (auto m : modes) if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
    }
    int w, h; SDL_GetWindowSizeInPixels(win_, &w, &h);
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
        ext.width = (uint32_t)std::clamp<int>(w, (int)caps.minImageExtent.width, (int)caps.maxImageExtent.width);
        ext.height = (uint32_t)std::clamp<int>(h, (int)caps.minImageExtent.height, (int)caps.maxImageExtent.height);
    }
    if (ext.width == 0 || ext.height == 0) return false;
    uint32_t count = std::max(2u, caps.minImageCount + 1);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    minImageCount_ = std::max(2u, caps.minImageCount);
    swapTransferSrc_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surface_; sci.minImageCount = count;
    sci.imageFormat = chosen.format; sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = ext; sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (swapTransferSrc_ ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    VkCompositeAlphaFlagBitsKHR ca = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & ca)) {
        for (VkCompositeAlphaFlagBitsKHR c : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
            if (caps.supportedCompositeAlpha & c) { ca = c; break; }
    }
    sci.compositeAlpha = ca;
    sci.presentMode = mode; sci.clipped = VK_TRUE;
    VkSwapchainKHR old = swapchain_;
    sci.oldSwapchain = old;
    VkResult r = vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_);
    if (old) {
        for (auto fb : swapFbs_) vkDestroyFramebuffer(device_, fb, nullptr);
        for (auto v : swapViews_) vkDestroyImageView(device_, v, nullptr);
        for (auto s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
        swapFbs_.clear(); swapViews_.clear(); renderDone_.clear();
        vkDestroySwapchainKHR(device_, old, nullptr);
    }
    if (r != VK_SUCCESS) { swapchain_ = VK_NULL_HANDLE; RF_LOG("vulkan: vkCreateSwapchainKHR %d", (int)r); return false; }
    swapExtent_ = ext;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swapImages_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, swapImages_.data());
    VkRenderPass rp = renderPass(0, true, false);
    for (VkImage img : swapImages_) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = img; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = swapFormat_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView v; VKCHECK(vkCreateImageView(device_, &vci, nullptr, &v));
        swapViews_.push_back(v);
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = rp; fci.attachmentCount = 1; fci.pAttachments = &v;
        fci.width = ext.width; fci.height = ext.height; fci.layers = 1;
        VkFramebuffer fb; VKCHECK(vkCreateFramebuffer(device_, &fci, nullptr, &fb));
        swapFbs_.push_back(fb);
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore s; VKCHECK(vkCreateSemaphore(device_, &sem, nullptr, &s));
        renderDone_.push_back(s);
    }
    if (imgui_) ImGui_ImplVulkan_SetMinImageCount(minImageCount_);
    swapDirty_ = false;
    return true;
}

void VkDevice_::destroySwapchain() {
    for (auto fb : swapFbs_) vkDestroyFramebuffer(device_, fb, nullptr);
    for (auto v : swapViews_) vkDestroyImageView(device_, v, nullptr);
    for (auto s : renderDone_) vkDestroySemaphore(device_, s, nullptr);
    swapFbs_.clear(); swapViews_.clear(); renderDone_.clear(); swapImages_.clear();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
}

int VkDevice_::classFor(VkFormat color, bool ds) {
    for (size_t i = 1; i < classes_.size(); i++) if (classes_[i].first == color && classes_[i].second == ds) return (int)i;
    classes_.push_back({color, ds});
    return (int)classes_.size() - 1;
}

VkRenderPass VkDevice_::renderPass(int cls, bool clearC, bool clearDS) {
    uint64_t key = (uint64_t)cls << 2 | (clearC ? 1 : 0) | (clearDS ? 2 : 0);
    auto it = passes_.find(key);
    if (it != passes_.end()) return it->second;
    bool window = cls == 0;
    VkFormat cf = window ? swapFormat_ : classes_[cls].first;
    bool ds = !window && classes_[cls].second;
    VkAttachmentDescription att[2]{};
    att[0].format = cf; att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = clearC ? VK_ATTACHMENT_LOAD_OP_CLEAR : (window ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD);
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = (clearC || window) ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    att[0].finalLayout = window ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (ds) {
        att[1].format = depthFormat_; att[1].samples = VK_SAMPLE_COUNT_1_BIT;
        att[1].loadOp = clearDS ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        att[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[1].stencilLoadOp = att[1].loadOp; att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[1].initialLayout = clearDS ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
    VkAttachmentReference cref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference dref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1; sub.pColorAttachments = &cref;
    if (ds) sub.pDepthStencilAttachment = &dref;
    const VkPipelineStageFlags allGfx = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkSubpassDependency dep[2]{};
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = allGfx | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dep[0].dstStageMask = allGfx;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask = allGfx | VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = ds ? 2 : 1; rci.pAttachments = att;
    rci.subpassCount = 1; rci.pSubpasses = &sub;
    rci.dependencyCount = 2; rci.pDependencies = dep;
    VkRenderPass rp; VKCHECK(vkCreateRenderPass(device_, &rci, nullptr, &rp));
    passes_[key] = rp;
    return rp;
}

VkSampler VkDevice_::sampler(const SamplerDesc& s, bool hasMips) {
    uint32_t key = (uint32_t)s.linear | (uint32_t)(s.mipmaps && hasMips) << 1 | (uint32_t)s.clampU << 2 | (uint32_t)s.clampV << 3 | (uint32_t)(s.aniso && aniso_) << 4;
    auto it = samplers_.find(key);
    if (it != samplers_.end()) return it->second;
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ci.magFilter = ci.minFilter = s.linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    bool mips = s.mipmaps && hasMips;
    ci.mipmapMode = s.linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = s.clampU ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    ci.addressModeV = s.clampV ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.minLod = 0; ci.maxLod = mips ? VK_LOD_CLAMP_NONE : 0.f;
    ci.anisotropyEnable = (s.aniso && aniso_) ? VK_TRUE : VK_FALSE;
    ci.maxAnisotropy = ci.anisotropyEnable ? maxAniso_ : 1.f;
    VkSampler smp; VKCHECK(vkCreateSampler(device_, &ci, nullptr, &smp));
    samplers_[key] = smp;
    return smp;
}

void VkDevice_::transition(VkCommandBuffer cmd, VkTex* t, VkImageLayout to, int baseLevel, int levels, VkImageLayout from) {
    if (levels < 0) levels = t->levels - baseLevel;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from == VK_IMAGE_LAYOUT_MAX_ENUM ? t->layout : from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t->image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)baseLevel, (uint32_t)levels, 0, VK_REMAINING_ARRAY_LAYERS};
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT |
                      VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    const VkPipelineStageFlags stages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    vkCmdPipelineBarrier(cmd, stages, stages, 0, 0, nullptr, 0, nullptr, 1, &b);
    if (baseLevel == 0 && levels == t->levels) t->layout = to;
}

VkCommandBuffer VkDevice_::uploadCmd() {
    if (!uploadOpen_) {
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkResetCommandBuffer(uploadCmd_, 0);
        vkBeginCommandBuffer(uploadCmd_, &bi);
        uploadOpen_ = true;
    }
    return uploadCmd_;
}

void VkDevice_::flushUploads(bool wait) {
    (void)wait;
    if (!uploadOpen_) return;
    vkEndCommandBuffer(uploadCmd_);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1; si.pCommandBuffers = &uploadCmd_;
    VKCHECK(vkQueueSubmit(queue_, 1, &si, uploadFence_));
    // Uploads happen at load time; waiting keeps staging lifetime trivial.
    vkWaitForFences(device_, 1, &uploadFence_, VK_TRUE, UINT64_MAX);
    vkResetFences(device_, 1, &uploadFence_);
    for (auto& [b, a] : staging_) vmaDestroyBuffer(vma_, b, a);
    staging_.clear();
    stagedBytes_ = 0;
    uploadOpen_ = false;
}

Texture* VkDevice_::createTexture(const TextureDesc& d, const void* const* data, const size_t* sizes) {
    auto* t = new VkTex; t->desc = d;
    bool cube = d.type == TexType::CubeArray;
    t->format = fmtVk(d.format);
    t->levels = d.renderTarget ? std::max(1, d.mips) : (d.genMips ? mipCount(d.width, d.height) : std::max(1, d.mips));
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = t->format;
    ci.extent = {(uint32_t)d.width, (uint32_t)d.height, 1};
    ci.mipLevels = (uint32_t)t->levels; ci.arrayLayers = (uint32_t)(cube ? d.layers : 1);
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (d.renderTarget) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(vma_, &ci, &ac, &t->image, &t->alloc, nullptr) != VK_SUCCESS) {
        RF_LOG("vulkan: image %dx%d creation failed", d.width, d.height);
        delete t; return white_;
    }
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = t->image; vci.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_2D; vci.format = t->format;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)t->levels, 0, ci.arrayLayers};
    VKCHECK(vkCreateImageView(device_, &vci, nullptr, &t->view));
    if (d.renderTarget) {
        vci.subresourceRange.levelCount = 1;
        VKCHECK(vkCreateImageView(device_, &vci, nullptr, &t->rtView));
    }
    textures_.insert(t);

    if (data && data[0]) {
        int given = cube ? 1 : std::max(1, d.mips);
        VkDeviceSize total = 0;
        std::vector<VkDeviceSize> offs(given);
        for (int l = 0; l < given; l++) {
            offs[l] = total;
            size_t sz = sizes ? sizes[l] : (size_t)std::max(1, d.width >> l) * std::max(1, d.height >> l) * (d.format == Format::RGBA16F ? 8 : 4) * (cube ? d.layers : 1);
            total += (sz + 15) & ~(VkDeviceSize)15;
        }
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = std::max<VkDeviceSize>(total, 16); bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo sac{}; sac.usage = VMA_MEMORY_USAGE_AUTO;
        sac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer sb; VmaAllocation sa; VmaAllocationInfo ai;
        VKCHECK(vmaCreateBuffer(vma_, &bci, &sac, &sb, &sa, &ai));
        std::vector<VkBufferImageCopy> regions;
        for (int l = 0; l < given; l++) {
            size_t sz = sizes ? sizes[l] : (size_t)std::max(1, d.width >> l) * std::max(1, d.height >> l) * (d.format == Format::RGBA16F ? 8 : 4) * (cube ? d.layers : 1);
            std::memcpy((uint8_t*)ai.pMappedData + offs[l], data[l], sz);
            VkBufferImageCopy r{};
            r.bufferOffset = offs[l];
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l, 0, ci.arrayLayers};
            r.imageExtent = {(uint32_t)std::max(1, d.width >> l), (uint32_t)std::max(1, d.height >> l), 1};
            regions.push_back(r);
        }
        vmaFlushAllocation(vma_, sa, 0, VK_WHOLE_SIZE);
        staging_.push_back({sb, sa});
        stagedBytes_ += total;
        VkCommandBuffer cmd = uploadCmd();
        transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(cmd, sb, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions.size(), regions.data());
        if (d.genMips && t->levels > 1 && given == 1) {
            for (int l = 1; l < t->levels; l++) {
                transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                VkImageBlit blit{};
                blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l - 1, 0, 1};
                blit.srcOffsets[1] = {std::max(1, d.width >> (l - 1)), std::max(1, d.height >> (l - 1)), 1};
                blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l, 0, 1};
                blit.dstOffsets[1] = {std::max(1, d.width >> l), std::max(1, d.height >> l), 1};
                vkCmdBlitImage(cmd, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            }
            transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, t->levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        } else transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (stagedBytes_ > (64ull << 20)) flushUploads(true);
    } else if (!d.renderTarget) {
        // no data: make it sampleable (contents undefined)
        transition(uploadCmd(), t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    return t;
}

void VkDevice_::destroyTextureNow(VkTex* t) {
    if (t->view) vkDestroyImageView(device_, t->view, nullptr);
    if (t->rtView) vkDestroyImageView(device_, t->rtView, nullptr);
    if (t->image) vmaDestroyImage(vma_, t->image, t->alloc);
    delete t;
}
void VkDevice_::destroyBufferNow(VkBuf* b) { vmaDestroyBuffer(vma_, b->buf, b->alloc); delete b; }
void VkDevice_::destroyTargetNow(VkTarget* t) {
    if (t->fb) vkDestroyFramebuffer(device_, t->fb, nullptr);
    if (t->depthView) vkDestroyImageView(device_, t->depthView, nullptr);
    if (t->depth) vmaDestroyImage(vma_, t->depth, t->depthAlloc);
    delete t;
}

void VkDevice_::destroyTexture(Texture* t) {
    auto* v = static_cast<VkTex*>(t);
    if (!t || !textures_.count(v)) return;
    textures_.erase(v);
    for (auto& s : tex_) if (s == v) s = nullptr;
    deadTex_.push_back(v);
}
void VkDevice_::destroyBuffer(Buffer* b) {
    auto* v = static_cast<VkBuf*>(b);
    if (!b || !buffers_.count(v)) return;
    buffers_.erase(v);
    if (vb_ == v) vb_ = nullptr;
    if (ib_ == v) ib_ = nullptr;
    deadBuf_.push_back(v);
}
void VkDevice_::destroyRenderTarget(RenderTarget* r) {
    auto* v = static_cast<VkTarget*>(r);
    if (!r || !targets_.count(v)) return;
    targets_.erase(v);
    deadRT_.push_back(v);
}

void VkDevice_::destroyPending() {
    if (deadTex_.empty() && deadBuf_.empty() && deadRT_.empty()) return;
    flushUploads(true);
    vkDeviceWaitIdle(device_);
    bool texGone = !deadTex_.empty();
    for (auto* t : deadRT_) destroyTargetNow(t);
    for (auto* t : deadTex_) destroyTextureNow(t);
    for (auto* b : deadBuf_) destroyBufferNow(b);
    deadRT_.clear(); deadTex_.clear(); deadBuf_.clear();
    if (texGone) {
        // descriptor sets may reference destroyed views: drop the whole cache
        for (auto p : descPools_) vkResetDescriptorPool(device_, p, 0);
        descPoolUsed_ = 0;
        descCache_.clear();
        boundSet_ = VK_NULL_HANDLE;
    }
}

Buffer* VkDevice_::createBuffer(BufferKind kind, size_t bytes, const void* data) {
    auto* b = new VkBuf; b->kind = kind; b->size = bytes;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = std::max<size_t>(bytes, 16);
    bci.usage = kind == BufferKind::Index ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo ai;
    VKCHECK(vmaCreateBuffer(vma_, &bci, &ac, &b->buf, &b->alloc, &ai));
    if (data && bytes) { std::memcpy(ai.pMappedData, data, bytes); vmaFlushAllocation(vma_, b->alloc, 0, VK_WHOLE_SIZE); }
    buffers_.insert(b);
    return b;
}

Shader* VkDevice_::createShader(const char* vs, const char* fs, const VertexLayout& layout, const char* const*) {
    auto* s = new VkShaderObj; s->layout = layout; s->name = std::string(vs) + "/" + fs;
    auto mk = [&](const std::string& name) -> VkShaderModule {
        const EmbeddedShader* e = findShader(name.c_str());
        if (!e) { RF_LOG("vulkan: shader %s not embedded", name.c_str()); return VK_NULL_HANDLE; }
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = e->spvSize; ci.pCode = (const uint32_t*)e->spv;
        VkShaderModule m = VK_NULL_HANDLE; VKCHECK(vkCreateShaderModule(device_, &ci, nullptr, &m));
        return m;
    };
    s->vs = mk(std::string(vs) + ".vert");
    s->fs = mk(std::string(fs) + ".frag");
    shaders_.push_back(s);
    return s;
}

RenderTarget* VkDevice_::createRenderTarget(Texture* color, bool ds) {
    auto* rt = new VkTarget; rt->color = color; rt->depthStencil = ds;
    auto* c = static_cast<VkTex*>(color);
    rt->width = c->desc.width; rt->height = c->desc.height;
    rt->cls = classFor(c->format, ds);
    VkImageView views[2] = {c->rtView, VK_NULL_HANDLE};
    if (ds) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D; ci.format = depthFormat_;
        ci.extent = {(uint32_t)rt->width, (uint32_t)rt->height, 1};
        ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        VKCHECK(vmaCreateImage(vma_, &ci, &ac, &rt->depth, &rt->depthAlloc, nullptr));
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = rt->depth; vci.viewType = VK_IMAGE_VIEW_TYPE_2D; vci.format = depthFormat_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        VKCHECK(vkCreateImageView(device_, &vci, nullptr, &rt->depthView));
        views[1] = rt->depthView;
    }
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = renderPass(rt->cls, true, ds);
    fci.attachmentCount = ds ? 2 : 1; fci.pAttachments = views;
    fci.width = (uint32_t)rt->width; fci.height = (uint32_t)rt->height; fci.layers = 1;
    VKCHECK(vkCreateFramebuffer(device_, &fci, nullptr, &rt->fb));
    targets_.insert(rt);
    return rt;
}

bool VkDevice_::beginFrame(int w, int h) {
    if (swapDirty_ || !swapchain_ || (uint32_t)w != swapExtent_.width || (uint32_t)h != swapExtent_.height) {
        vkDeviceWaitIdle(device_);
        if (!createSwapchain()) return false;
    }
    Frame& f = frames_[frame_];
    vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX);
    destroyPending();
    VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, f.acquire, VK_NULL_HANDLE, &imageIndex_);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { swapDirty_ = true; return false; }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { RF_LOG("vulkan: acquire failed %d", (int)r); return false; }
    if (r == VK_SUBOPTIMAL_KHR) swapDirty_ = true;
    vkResetFences(device_, 1, &f.fence);
    vkResetCommandPool(device_, f.pool, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(f.cmd, &bi);
    uboHead_ = 0; vtxHead_ = 0;
    uboOff_[0] = uboOff_[1] = (uint32_t)(kUboRing * frame_);
    boundPipe_ = VK_NULL_HANDLE; boundSet_ = VK_NULL_HANDLE; boundOff_[0] = boundOff_[1] = ~0u;
    boundVb_ = VK_NULL_HANDLE; boundIb_ = VK_NULL_HANDLE; boundRef_ = -1;
    inFrame_ = true;
    return true;
}

void VkDevice_::beginPass(RenderTarget* r, const float* clear, bool clearDS) {
    if (!inFrame_) return;
    if (inPass_) endPass();
    VkCommandBuffer cmd = frames_[frame_].cmd;
    auto* rt = static_cast<VkTarget*>(r);
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkClearValue cv[2]{};
    if (clear) std::memcpy(cv[0].color.float32, clear, 16);
    cv[1].depthStencil = {1.f, 0};
    uint32_t w, h;
    if (rt) {
        auto* c = static_cast<VkTex*>(rt->color);
        if (!clear && c->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            transition(cmd, c, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, c->layout);
        bool cds = clearDS && rt->depthStencil;
        if (rt->depthStencil && !cds && rt->depthLayout == VK_IMAGE_LAYOUT_UNDEFINED) cds = true;   // first use: clear
        passCls_ = rt->cls;
        passRP_ = renderPass(rt->cls, clear != nullptr, cds);
        bi.framebuffer = rt->fb;
        w = (uint32_t)rt->width; h = (uint32_t)rt->height;
        if (rt->depthStencil) rt->depthLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        windowPass_ = false;
    } else {
        passCls_ = 0;
        passRP_ = renderPass(0, clear != nullptr, false);
        bi.framebuffer = swapFbs_[imageIndex_];
        w = swapExtent_.width; h = swapExtent_.height;
        windowPass_ = true;
    }
    bi.renderPass = passRP_;
    bi.renderArea = {{0, 0}, {w, h}};
    bi.clearValueCount = 2; bi.pClearValues = cv;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0, 0, (float)w, (float)h, 0.f, 1.f};
    VkRect2D sc{{0, 0}, {w, h}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    boundPipe_ = VK_NULL_HANDLE; boundRef_ = -1; boundBias_[0] = boundBias_[1] = 1e30f;
    rt_ = rt;
    inPass_ = true;
}

void VkDevice_::endPass() {
    if (!inPass_) return;
    vkCmdEndRenderPass(frames_[frame_].cmd);
    if (rt_) static_cast<VkTex*>(rt_->color)->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;   // final layout (level 0)
    inPass_ = false; rt_ = nullptr;
}

void VkDevice_::setTexture(int slot, Texture* t, const SamplerDesc* ov) {
    tex_[slot] = static_cast<VkTex*>(t ? t : white_);
    texOverride_[slot] = ov != nullptr;
    if (ov) texSampler_[slot] = *ov;
}

void VkDevice_::setUniforms(int slot, const void* data, size_t bytes) {
    VkDeviceSize off = (uboHead_ + uboAlign_ - 1) / uboAlign_ * uboAlign_;
    if (off + std::max<VkDeviceSize>(bytes, kUboRange) > kUboRing) {
        static bool warned = false;
        if (!warned) { RF_LOG("vulkan: uniform ring full (%llu MB/frame)", (unsigned long long)(kUboRing >> 20)); warned = true; }
        off = 0;
    }
    VkDeviceSize abs = kUboRing * frame_ + off;
    std::memcpy(ubo_.ptr + abs, data, bytes);
    uboOff_[slot] = (uint32_t)abs;
    uboHead_ = off + bytes;
}

VkPipeline VkDevice_::pipeline() {
    uint64_t key = (uint64_t)(uintptr_t)shader_ * 0x9E3779B97F4A7C15ull ^ ((uint64_t)passCls_ << 40) ^ stateBits(state_);
    auto it = pipelines_.find(key);
    if (it != pipelines_.end()) return it->second;
    const RenderState& s = state_;
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = shader_->vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = shader_->fs; st[1].pName = "main";
    const VertexLayout& L = shader_->layout;
    VkVertexInputBindingDescription bind{0, L.stride, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[8];
    static const VkFormat af[] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
    for (int i = 0; i < L.count; i++) attrs[i] = {L.attrs[i].location, 0, af[(int)L.attrs[i].fmt], L.attrs[i].offset};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (L.count) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &bind; vi.vertexAttributeDescriptionCount = L.count; vi.pVertexAttributeDescriptions = attrs; }
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.depthBiasEnable = s.depthBias ? VK_TRUE : VK_FALSE; rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = s.depthTest; ds.depthWriteEnable = s.depthTest && s.depthWrite; ds.depthCompareOp = cmpVk(s.depthFunc);
    ds.stencilTestEnable = s.stencilTest;
    VkStencilOpState so{opVk(s.stencilFail), opVk(s.stencilPass), opVk(s.depthFail), cmpVk(s.stencilFunc), 0xFF, 0xFF, 0};
    ds.front = ds.back = so;
    ds.maxDepthBounds = 1.f;
    VkPipelineColorBlendAttachmentState ba{};
    ba.blendEnable = s.blend != Blend::Off;
    ba.srcColorBlendFactor = ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    ba.dstColorBlendFactor = ba.dstAlphaBlendFactor = s.blend == Blend::Additive ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    ba.colorBlendOp = ba.alphaBlendOp = VK_BLEND_OP_ADD;
    ba.colorWriteMask = s.colorWrite ? 0xF : 0;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &ba;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 4; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 2; pci.pStages = st;
    pci.pVertexInputState = &vi; pci.pInputAssemblyState = &ia; pci.pViewportState = &vp;
    pci.pRasterizationState = &rs; pci.pMultisampleState = &ms; pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &cb; pci.pDynamicState = &dy;
    pci.layout = pipeLayout_;
    pci.renderPass = renderPass(passCls_, true, passCls_ != 0 && classes_[passCls_].second);
    VkPipeline p = VK_NULL_HANDLE;
    VKCHECK(vkCreateGraphicsPipelines(device_, pipeCache_, 1, &pci, nullptr, &p));
    pipelines_[key] = p;
    return p;
}

VkDescriptorSet VkDevice_::descriptorSet() {
    DescKey k;
    for (int i = 0; i < 8; i++) {
        VkTex* t = tex_[i] ? tex_[i] : static_cast<VkTex*>(white_);
        k.views[i] = t->view;
        bool hasMips = t->levels > 1;
        k.samplers[i] = sampler(texOverride_[i] ? texSampler_[i] : t->desc.sampler, hasMips);
    }
    auto it = descCache_.find(k);
    if (it != descCache_.end()) return it->second;
    VkDescriptorSet set = VK_NULL_HANDLE;
    for (;;) {
        if (descPoolUsed_ >= (int)descPools_.size()) {
            VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2048}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192}};
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            ci.maxSets = 1024; ci.poolSizeCount = 2; ci.pPoolSizes = sizes;
            VkDescriptorPool p; VKCHECK(vkCreateDescriptorPool(device_, &ci, nullptr, &p));
            descPools_.push_back(p);
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descPools_[descPoolUsed_]; ai.descriptorSetCount = 1; ai.pSetLayouts = &setLayout_;
        VkResult r = vkAllocateDescriptorSets(device_, &ai, &set);
        if (r == VK_SUCCESS) break;
        descPoolUsed_++;
    }
    VkDescriptorBufferInfo bi{ubo_.buf, 0, kUboRange};
    VkDescriptorImageInfo ii[8];
    VkWriteDescriptorSet w[10]{};
    for (int i = 0; i < 10; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = set; w[i].dstBinding = (uint32_t)i; w[i].descriptorCount = 1;
        if (i < 2) { w[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[i].pBufferInfo = &bi; }
        else {
            ii[i - 2] = {k.samplers[i - 2], k.views[i - 2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[i].pImageInfo = &ii[i - 2];
        }
    }
    vkUpdateDescriptorSets(device_, 10, w, 0, nullptr);
    descCache_[k] = set;
    return set;
}

bool VkDevice_::prepareDraw() {
    if (!inPass_ || !shader_ || !shader_->vs || !shader_->fs) return false;
    VkCommandBuffer cmd = frames_[frame_].cmd;
    VkPipeline p = pipeline();
    if (!p) return false;
    if (p != boundPipe_) { vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); boundPipe_ = p; }
    VkDescriptorSet set = descriptorSet();
    if (set != boundSet_ || uboOff_[0] != boundOff_[0] || uboOff_[1] != boundOff_[1]) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeLayout_, 0, 1, &set, 2, uboOff_);
        boundSet_ = set; boundOff_[0] = uboOff_[0]; boundOff_[1] = uboOff_[1];
    }
    if (state_.stencilRef != boundRef_) { vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, state_.stencilRef); boundRef_ = state_.stencilRef; }
    if (state_.depthBias && (state_.biasConst != boundBias_[0] || state_.biasSlope != boundBias_[1])) {
        vkCmdSetDepthBias(cmd, state_.biasConst, 0.f, state_.biasSlope);
        boundBias_[0] = state_.biasConst; boundBias_[1] = state_.biasSlope;
    } else if (!state_.depthBias && boundBias_[0] > 1e29f) {
        vkCmdSetDepthBias(cmd, 0.f, 0.f, 0.f);   // must be set once per pass (dynamic state)
        boundBias_[0] = boundBias_[1] = 0.f;
    }
    return true;
}

void VkDevice_::draw(int first, int count) {
    if (count <= 0 || !prepareDraw()) return;
    VkCommandBuffer cmd = frames_[frame_].cmd;
    if (shader_->layout.count) {
        if (!vb_) return;
        if (vb_->buf != boundVb_ || vbOff_ != boundVbOff_) {
            VkDeviceSize o = vbOff_; vkCmdBindVertexBuffers(cmd, 0, 1, &vb_->buf, &o);
            boundVb_ = vb_->buf; boundVbOff_ = vbOff_;
        }
    }
    vkCmdDraw(cmd, (uint32_t)count, 1, (uint32_t)first, 0);
}

void VkDevice_::drawIndexed(int first, int count) {
    if (count <= 0 || !ib_ || !vb_ || !prepareDraw()) return;
    VkCommandBuffer cmd = frames_[frame_].cmd;
    if (vb_->buf != boundVb_ || vbOff_ != boundVbOff_) {
        VkDeviceSize o = vbOff_; vkCmdBindVertexBuffers(cmd, 0, 1, &vb_->buf, &o);
        boundVb_ = vb_->buf; boundVbOff_ = vbOff_;
    }
    if (ib_->buf != boundIb_) { vkCmdBindIndexBuffer(cmd, ib_->buf, 0, VK_INDEX_TYPE_UINT32); boundIb_ = ib_->buf; }
    vkCmdDrawIndexed(cmd, (uint32_t)count, 1, (uint32_t)first, 0, 0);
}

void VkDevice_::drawTransient(const void* v, size_t bytes, int count) {
    if (count <= 0 || !prepareDraw()) return;
    VkDeviceSize off = (vtxHead_ + 15) & ~(VkDeviceSize)15;
    if (off + bytes > kVtxRing) { RF_LOG("vulkan: transient vertex ring full"); return; }
    VkDeviceSize abs = kVtxRing * frame_ + off;
    std::memcpy(vtx_.ptr + abs, v, bytes);
    vtxHead_ = off + bytes;
    VkCommandBuffer cmd = frames_[frame_].cmd;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vtx_.buf, &abs);
    boundVb_ = vtx_.buf; boundVbOff_ = abs;
    vkCmdDraw(cmd, (uint32_t)count, 1, 0, 0);
}

bool VkDevice_::updateTexture(Texture* tt, int x, int y, int w, int h, const void* rgba8) {
    auto* t = static_cast<VkTex*>(tt);
    if (!t || !textures_.count(t) || t->desc.type != TexType::Tex2D || t->desc.format != Format::RGBA8 || w <= 0 || h <= 0) return false;
    VkDeviceSize sz = (VkDeviceSize)w * h * 4;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = sz; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo sac{}; sac.usage = VMA_MEMORY_USAGE_AUTO;
    sac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer sb; VmaAllocation sa; VmaAllocationInfo ai;
    if (vmaCreateBuffer(vma_, &bci, &sac, &sb, &sa, &ai) != VK_SUCCESS) return false;
    std::memcpy(ai.pMappedData, rgba8, (size_t)sz);
    vmaFlushAllocation(vma_, sa, 0, VK_WHOLE_SIZE);
    staging_.push_back({sb, sa});
    stagedBytes_ += sz;
    VkCommandBuffer cmd = uploadCmd();
    // the barrier also orders the copy after earlier frames' reads of this image (same queue)
    transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 1);
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageOffset = {x, y, 0};
    r.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
    vkCmdCopyBufferToImage(cmd, sb, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    return true;
}

void VkDevice_::generateMips(Texture* tt) {
    if (!inFrame_) return;
    auto* t = static_cast<VkTex*>(tt);
    if (t->levels <= 1) return;
    if (inPass_) endPass();
    VkCommandBuffer cmd = frames_[frame_].cmd;
    transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, t->layout);
    for (int l = 1; l < t->levels; l++) {
        transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, l, 1, VK_IMAGE_LAYOUT_UNDEFINED);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l - 1, 0, 1};
        blit.srcOffsets[1] = {std::max(1, t->desc.width >> (l - 1)), std::max(1, t->desc.height >> (l - 1)), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)l, 0, 1};
        blit.dstOffsets[1] = {std::max(1, t->desc.width >> l), std::max(1, t->desc.height >> l), 1};
        vkCmdBlitImage(cmd, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, l, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }
    transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, t->levels, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
}

bool VkDevice_::readback1x1(RenderTarget* r, float out[4]) {
    if (!inFrame_) return false;
    if (inPass_) endPass();
    Frame& f = frames_[frame_];
    auto* t = static_cast<VkTex*>(r->color);
    // the value copied by this frame slot two frames ago is complete (its fence was waited in beginFrame)
    bool have = f.readbackPending;
    if (have) {
        vmaInvalidateAllocation(vma_, f.readbackAlloc, 0, VK_WHOLE_SIZE);
        const uint16_t* h = (const uint16_t*)f.readbackPtr;
        for (int i = 0; i < 4; i++) out[i] = halfToFloat(h[i]);
    }
    VkCommandBuffer cmd = f.cmd;
    transition(cmd, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, t->layout);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {1, 1, 1};
    vkCmdCopyImageToBuffer(cmd, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f.readback, 1, &c);
    transition(cmd, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    f.readbackPending = true;
    return have;
}

void VkDevice_::endFrame() {
    if (!inFrame_) return;
    Frame& f = frames_[frame_];
    if (inPass_) endPass();
    VkBuffer shotBuf = VK_NULL_HANDLE; VmaAllocation shotAlloc = nullptr; void* shotPtr = nullptr;
    if (!shot_.empty()) {
        if (!swapTransferSrc_) { RF_LOG("vulkan: swapchain does not allow screenshots"); shot_.clear(); }
        else {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = (VkDeviceSize)swapExtent_.width * swapExtent_.height * 4; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VmaAllocationCreateInfo ac{}; ac.usage = VMA_MEMORY_USAGE_AUTO;
            ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            VmaAllocationInfo ai;
            VKCHECK(vmaCreateBuffer(vma_, &bci, &ac, &shotBuf, &shotAlloc, &ai));
            shotPtr = ai.pMappedData;
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = swapImages_[imageIndex_];
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy c{};
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageExtent = {swapExtent_.width, swapExtent_.height, 1};
            vkCmdCopyImageToBuffer(f.cmd, swapImages_[imageIndex_], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shotBuf, 1, &c);
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b.dstAccessMask = 0;
            vkCmdPipelineBarrier(f.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        }
    }
    vkEndCommandBuffer(f.cmd);
    flushUploads(false);   // textures created mid-frame must be uploaded before this frame executes
    vmaFlushAllocation(vma_, ubo_.alloc, kUboRing * frame_, std::max<VkDeviceSize>(uboHead_, 1));
    vmaFlushAllocation(vma_, vtx_.alloc, kVtxRing * frame_, std::max<VkDeviceSize>(vtxHead_, 1));
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &f.acquire; si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1; si.pCommandBuffers = &f.cmd;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &renderDone_[imageIndex_];
    VKCHECK(vkQueueSubmit(queue_, 1, &si, f.fence));
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &renderDone_[imageIndex_];
    pi.swapchainCount = 1; pi.pSwapchains = &swapchain_; pi.pImageIndices = &imageIndex_;
    VkResult r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) swapDirty_ = true;
    if (shotBuf) {
        vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX);
        vmaInvalidateAllocation(vma_, shotAlloc, 0, VK_WHOLE_SIZE);
        int w = (int)swapExtent_.width, h = (int)swapExtent_.height;
        std::vector<uint8_t> px((size_t)w * h * 4);
        std::memcpy(px.data(), shotPtr, px.size());
        bool bgra = swapFormat_ == VK_FORMAT_B8G8R8A8_UNORM || swapFormat_ == VK_FORMAT_B8G8R8A8_SRGB;
        for (size_t i = 0; i < px.size(); i += 4) { if (bgra) std::swap(px[i], px[i + 2]); px[i + 3] = 255; }
        writePng(shot_, px.data(), w, h);
        vmaDestroyBuffer(vma_, shotBuf, shotAlloc);
        shot_.clear();
    }
    inFrame_ = false;
    frame_ = (frame_ + 1) % kFrames;
}

void VkDevice_::imguiInit(SDL_Window* w) {
    ImGui_ImplSDL3_InitForVulkan(w);
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_1;
    ii.Instance = instance_; ii.PhysicalDevice = phys_; ii.Device = device_;
    ii.QueueFamily = qfam_; ii.Queue = queue_;
    ii.DescriptorPoolSize = 64;
    ii.MinImageCount = minImageCount_;
    ii.ImageCount = (uint32_t)std::max<size_t>(swapImages_.size(), minImageCount_);
    ii.PipelineCache = pipeCache_;
    ii.PipelineInfoMain.RenderPass = renderPass(0, true, false);
    ii.PipelineInfoMain.Subpass = 0;
    ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ImGui_ImplVulkan_Init(&ii);
    imgui_ = true;
}

void VkDevice_::imguiRender(ImDrawData* dd) {
    if (!inFrame_) return;
    if (!inPass_ || !windowPass_) beginPass(nullptr, nullptr, false);
    ImGui_ImplVulkan_RenderDrawData(dd, frames_[frame_].cmd);
    boundPipe_ = VK_NULL_HANDLE; boundSet_ = VK_NULL_HANDLE; boundVb_ = VK_NULL_HANDLE; boundIb_ = VK_NULL_HANDLE;
    boundRef_ = -1; boundBias_[0] = boundBias_[1] = 1e30f;
}

VkDevice_::~VkDevice_() {
    if (device_) {
        vkDeviceWaitIdle(device_);
        imguiShutdown();
        flushUploads(true);
        for (auto* t : targets_) deadRT_.push_back(t);
        for (auto* t : textures_) deadTex_.push_back(t);
        for (auto* b : buffers_) deadBuf_.push_back(b);
        targets_.clear(); textures_.clear(); buffers_.clear();
        destroyPending();
        for (auto* s : shaders_) {
            if (s->vs) vkDestroyShaderModule(device_, s->vs, nullptr);
            if (s->fs) vkDestroyShaderModule(device_, s->fs, nullptr);
            delete s;
        }
        for (auto& [k, p] : pipelines_) vkDestroyPipeline(device_, p, nullptr);
        for (auto& [k, s] : samplers_) vkDestroySampler(device_, s, nullptr);
        for (auto p : descPools_) vkDestroyDescriptorPool(device_, p, nullptr);
        destroySwapchain();
        for (auto& [k, rp] : passes_) vkDestroyRenderPass(device_, rp, nullptr);
        if (pipeCache_) vkDestroyPipelineCache(device_, pipeCache_, nullptr);
        if (pipeLayout_) vkDestroyPipelineLayout(device_, pipeLayout_, nullptr);
        if (setLayout_) vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        for (auto& f : frames_) {
            if (f.readback) vmaDestroyBuffer(vma_, f.readback, f.readbackAlloc);
            if (f.acquire) vkDestroySemaphore(device_, f.acquire, nullptr);
            if (f.fence) vkDestroyFence(device_, f.fence, nullptr);
            if (f.pool) vkDestroyCommandPool(device_, f.pool, nullptr);
        }
        if (ubo_.buf) vmaDestroyBuffer(vma_, ubo_.buf, ubo_.alloc);
        if (vtx_.buf) vmaDestroyBuffer(vma_, vtx_.buf, vtx_.alloc);
        if (uploadFence_) vkDestroyFence(device_, uploadFence_, nullptr);
        if (uploadPool_) vkDestroyCommandPool(device_, uploadPool_, nullptr);
        if (vma_) vmaDestroyAllocator(vma_);
        vkDestroyDevice(device_, nullptr);
    }
    if (surface_) SDL_Vulkan_DestroySurface(instance_, surface_, nullptr);
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
    if (g_validationErrors) RF_LOG("vulkan: %d validation errors", g_validationErrors);
}

} // namespace

Device* createVulkanDevice(SDL_Window* win, bool validation, std::string& err) {
    auto* d = new VkDevice_(win, validation);
    if (!d->init(err)) { delete d; return nullptr; }
    return d;
}

} // namespace rf::rhi
