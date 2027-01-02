// Draws on the graphics card with Vulkan 1.3. No window: pictures are read back or, later, shown by whoever owns one.
//
// Work is collected in a batch and handed over at the end of a frame, when a buffer is full or when somebody needs the
// result here. Only the last one waits for the card. Vertices, uniforms and indices of every draw are copied into one large
// buffer, because the game reuses its memory as soon as a command is written down. Each batch has its own part of it, and
// the last part keeps streamed vertices, which never leave the card. Shaders find everything through a small table: see
// latte_spirv.h.
//
// Games draw a picture and then use its memory in another form: as a texture of another shape or for the next picture. For
// that the card has a copy of those parts of the chip's memory. retile_spirv.h moves pictures into it and out again.
// SPDX-License-Identifier: GPL-3.0-or-later
#define VK_NO_PROTOTYPES
#include "../../third_party/vulkan/vulkan_core.h"
#include "vulkan_draw.h"
#include "pipeline_file.h"
#include "pixel_upload.h"
#include "latte_raster.h"
#include "latte_spirv.h"
#include "lines.h"
#include "retile_spirv.h"
#include <chrono>
#if defined(__AVX2__)
#include <immintrin.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <span>
#include <tuple>
#include <unordered_map>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
#include "attachment_trace.h"
#endif
namespace gfx {
namespace {
// Only the result of vkQueuePresentKHR counts, never acquisition or swapchain repair.
constexpr bool accepted(VkResult r) { return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR; }
static_assert(accepted(VK_SUCCESS) && accepted(VK_SUBOPTIMAL_KHR) &&
              !accepted(VK_ERROR_OUT_OF_DATE_KHR) && !accepted(VK_ERROR_DEVICE_LOST));

#define S4_VK_INSTANCE(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures2) \
  X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define S4_VK_DEVICE(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) \
  X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
  X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
  X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
  X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
  X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreatePipelineCache) X(vkDestroyPipelineCache) X(vkGetPipelineCacheData) X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCmdDispatch) X(vkCmdCopyImage) X(vkCmdCopyBuffer) X(vkCmdFillBuffer) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdBlitImage) X(vkCreateSemaphore) X(vkDestroySemaphore) \
  X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) \
  X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) \
  X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference) X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetDepthBias) \
  X(vkCmdBindIndexBuffer) X(vkCmdDrawIndexed) X(vkCmdDraw)
// Only for a window
#define S4_VK_SURFACE(X) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define S4_VK_SHOW(X) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)
#ifdef _WIN32
// From vulkan_win32.h, the only thing we need of it
struct Win32Surface { VkStructureType type; const void* next; VkFlags flags; HINSTANCE instance; HWND window; };
constexpr auto WIN32_SURFACE = VkStructureType(1000009000);
using CreateWin32Surface = VkResult(VKAPI_PTR*)(VkInstance, const Win32Surface*, const VkAllocationCallbacks*, VkSurfaceKHR*);
#endif

uint64_t mix(uint64_t h, const void* data, size_t n) {
  const auto* p = static_cast<const uint8_t*>(data);
  if (n >= 256) {                                // four sums side by side for textures
    uint64_t s[4] = {h, h + 1, h + 2, h + 3};
    for (; n >= 32; p += 32, n -= 32) for (int i = 0; i < 4; ++i) { uint64_t v; std::memcpy(&v, p + 8 * i, 8); s[i] = (s[i] ^ v) * 0x9E3779B97F4A7C15ull; s[i] ^= s[i] >> 32; }
    h = mix(s[0], s + 1, 24);
  }
  for (; n >= 8; p += 8, n -= 8) { uint64_t v; std::memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
  for (; n; ++p, --n) h = (h ^ *p) * 0x100000001B3ull;
  return h;
}
}  // namespace

class VulkanDraw final : public Card {
public:
  bool check_shaders = false, for_window = false;
  explicit VulkanDraw(bool fixed) : fixed_coverage_(fixed) {}
  const bool fixed_coverage_;
  // Experimental until repeated trials establish an end-to-end gain.
  const bool stream_fences_ = [] {
    const char* mode = std::getenv("S4_STREAM_FENCES");
    return mode && !std::strcmp(mode, "1");
  }();
  const bool wide_blend_ = [] {
    const char* value = std::getenv("S4_WIDE_BLEND");
    return value && std::strcmp(value, "1") == 0;
  }();
  // Keep guest addresses and pitch intact. Only 1080p passes with the
  // eight padding rows use a smaller active region.
  const uint32_t divisor_ = wide_blend_ ? [] {
    const auto enabled = [](const char* name) {
      const char* value = std::getenv(name);
      return value && std::strcmp(value, "1") == 0;
    };
    return enabled("S4_THIRD_SCENE") ? 3u : enabled("S4_HALF_SCENE") ? 2u : 1u;
  }() : 1u;
  uint32_t scaled(uint32_t pixels) const { return (pixels + divisor_ - 1) / divisor_; }
  bool reduced(uint32_t w, uint32_t h) const { return divisor_ > 1 && w == 1920 && h == 1088; }
  PipelineFile window_cache;
  ~VulkanDraw() override {
    if (for_window && device_ && !pipelines_.empty()) window_cache.save(*this);
    close();
    for (const auto& [key, total] : pass_times_)
      std::fprintf(stderr, "GPU PASS %ux%u format %u: %llu passes %.3f ms total\n",
                   key[0], key[1], key[2], total.count, total.ms);
    if (profile_tiles_) {
      static constexpr const char* names[] = {"TO", "TO_DEPTH_STENCIL", "TO_DEPTH_STENCIL_FROM_FLOAT", "TO_FLOAT_STENCIL",
          "TO_FROM_SNORM", "TO_FROM_HALF", "TO_THIRD", "TO_EXPANDED", "FROM", "FROM_DEPTH_FLOAT", "FROM_DEPTH_STENCIL_AS_FLOAT", "FROM_STENCIL",
          "FROM_FIRST_FLOAT", "FROM_SECOND_STENCIL", "FROM_TO_SNORM", "FROM_TO_HALF", "ROUND_SNORM", "ROUND_IMAGE", "FROM_D24S8"};
      static_assert(std::size(names) == retile::KINDS);
      for (unsigned i = 0; i < retile::KINDS; ++i) if (tile_counts_[i])
        std::fprintf(stderr, "TILE %s: %llu moves, %.3f ms total\n", names[i], tile_counts_[i], tile_ms_[i]);
    }
  }

  bool open(std::string& why) {
    if (!load(why)) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
#ifdef _WIN32
    const char* extras[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
#else
    const char* extras[] = {"VK_KHR_surface", "VK_EXT_headless_surface"};
#endif
    if (for_window) { info.enabledExtensionCount = 2; info.ppEnabledExtensionNames = extras; }
    if (create_instance_(&info, nullptr, &instance_) != VK_SUCCESS) { why = "Vulkan 1.3 could not be started"; return false; }
#define X(name) if (!(name = (PFN_##name)get_instance_(instance_, #name))) { why = "missing " #name; return false; }
    S4_VK_INSTANCE(X)
    if (for_window) { S4_VK_SURFACE(X) }
#undef X
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> cards(n);
    vkEnumeratePhysicalDevices(instance_, &n, cards.data());
    int best = -1;
    for (const auto c : cards) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(c, &p);
      const int score = p.apiVersion < VK_API_VERSION_1_3 ? -1 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
      if (score > best) { best = score; physical_ = c; limits_ = p.limits; name_ = p.deviceName; }
    }
    if (best < 0) { why = "no graphics card with Vulkan 1.3"; return false; }
    VkPhysicalDeviceVulkan13Features have13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &have13};
    VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have12};
    vkGetPhysicalDeviceFeatures2(physical_, &have);
    if (!have13.dynamicRendering || !have.features.textureCompressionBC || !have.features.depthClamp || !have.features.independentBlend) { why = "the graphics card lacks a needed feature"; return false; }
    VkPhysicalDeviceVulkan13Features want13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    want13.dynamicRendering = VK_TRUE;
    want13.robustImageAccess = have13.robustImageAccess;                // texels by number may be outside
    VkPhysicalDeviceVulkan12Features want12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &want13};
    want12.samplerMirrorClampToEdge = have12.samplerMirrorClampToEdge;
    VkPhysicalDeviceFeatures2 want{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &want12};
    want.features.textureCompressionBC = want.features.depthClamp = want.features.independentBlend = VK_TRUE;
    want.features.robustBufferAccess = have.features.robustBufferAccess;
    want.features.samplerAnisotropy = anisotropy_ = have.features.samplerAnisotropy;
    want.features.depthBiasClamp = limits_offset_ = have.features.depthBiasClamp;
    want.features.largePoints = have.features.largePoints; thick_[0] = have.features.largePoints;
    want.features.wideLines = have.features.wideLines; thick_[1] = have.features.wideLines;
    mirror_once_ = have12.samplerMirrorClampToEdge;
    std::vector<const char*> extensions;
    if (for_window) extensions.push_back("VK_KHR_swapchain");
    VkPhysicalDeviceLineRasterizationFeaturesEXT lines{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> known(n);
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, known.data());
    if (std::any_of(known.begin(), known.end(), [](const auto& e) { return !std::strcmp(e.extensionName, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME); })) {
      VkPhysicalDeviceFeatures2 ask{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &lines};
      vkGetPhysicalDeviceFeatures2(physical_, &ask);
      plain_lines_ = lines.bresenhamLines;                             // whether they are right is asked later: see line_mode
      lines = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
      lines.bresenhamLines = VK_TRUE;
      if (plain_lines_) { extensions.push_back(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME); want13.pNext = &lines; }
    }

    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n, nullptr);
    std::vector<VkQueueFamilyProperties> families(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &n, families.data());
    family_ = 0;
    while (family_ < n && !(families[family_].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family_;
    if (family_ == n) { why = "the graphics card cannot draw"; return false; }
    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family_; queue.queueCount = 1; queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want};
    device.queueCreateInfoCount = 1; device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = (uint32_t)extensions.size(); device.ppEnabledExtensionNames = extensions.data();
    if (vkCreateDevice(physical_, &device, nullptr, &device_) != VK_SUCCESS) { why = "the graphics card could not be opened"; return false; }
#define X(name) if (!(name = (PFN_##name)vkGetDeviceProcAddr(device_, #name))) { why = "missing " #name; return false; }
    S4_VK_DEVICE(X)
    if (for_window) { S4_VK_SHOW(X) }
#undef X
    vkGetDeviceQueue(device_, family_, 0, &queue_);
    if (const VkPipelineCacheCreateInfo empty{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO}; vkCreatePipelineCache(device_, &empty, nullptr, &compiled_)) compiled_ = VK_NULL_HANDLE;
    vkGetPhysicalDeviceMemoryProperties(physical_, &memory_);
    d24_ = usable(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    // For tests: S4_D24=0 is a card without depth in 24 bits, as many are.
    if (const char* deep = check_shaders ? std::getenv("S4_D24") : nullptr; deep && *deep == '0') d24_ = false;
    streams_ = families[family_].queueFlags & VK_QUEUE_COMPUTE_BIT;
    // For tests: S4_SIGNED=0 is a card without formats for numbers with a sign, 1 uses them even if it says it cannot blend.
    const char* signed_ones = check_shaders ? std::getenv("S4_SIGNED") : nullptr;
    no_signed_ = signed_ones && *signed_ones == '0'; all_signed_ = signed_ones && *signed_ones == '1';
    if (families[family_].timestampValidBits) {
      VkQueryPoolCreateInfo clock{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      clock.queryType = VK_QUERY_TYPE_TIMESTAMP; clock.queryCount = uint32_t(times_each * batches_.size());
      if (vkCreateQueryPool(device_, &clock, nullptr, &clock_)) clock_ = VK_NULL_HANDLE;
      clock_mask_ = families[family_].timestampValidBits >= 64 ? ~0ull : (1ull << families[family_].timestampValidBits) - 1;
    }
    wide_ = usable(VK_FORMAT_R16G16B16A16_SNORM, drawable & ~(all_signed_ ? VkFormatFeatureFlags(VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) : 0u)) ? VK_FORMAT_R16G16B16A16_SNORM : VK_FORMAT_R16G16B16A16_SFLOAT;

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = family_;
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    std::vector<VkDescriptorSetLayoutBinding> bindings(1 + latte::Translation::most_uses);
    for (uint32_t i = 0; i < bindings.size(); ++i)
      bindings[i] = {i, i ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, i ? VkShaderStageFlags(VK_SHADER_STAGE_FRAGMENT_BIT) : VkShaderStageFlags(stages), nullptr};
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.bindingCount = (uint32_t)bindings.size(); layout.pBindings = bindings.data();
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sets * 3}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sets * latte::Translation::most_uses}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets}};
    VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptors.maxSets = sets; descriptors.poolSizeCount = 3; descriptors.pPoolSizes = sizes;
    // Parts of the large buffer: one for each batch, then the streamed vertices. All of it is one binding, so its size has a limit.
    segment_ = std::min<uint64_t>(256u << 20, limits_.maxStorageBufferRange) / 4 & ~uint64_t(255);
    ring_size_ = segment_ * 4;
    for (unsigned i = 0; i < batches_.size(); ++i) {
      auto& k = batches_[i];
      k.begin = segment_ * i;
      if (vkCreateCommandPool(device_, &pool, nullptr, &k.commands) || vkCreateFence(device_, &fence, nullptr, &k.fence) || vkCreateDescriptorPool(device_, &descriptors, nullptr, &k.descriptors)) { why = "Vulkan ran out of memory"; return false; }
      VkCommandBufferAllocateInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      buffer.commandPool = k.commands; buffer.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; buffer.commandBufferCount = 1;
      if (vkAllocateCommandBuffers(device_, &buffer, &k.command)) { why = "Vulkan ran out of memory"; return false; }
    }
    if (vkCreateDescriptorSetLayout(device_, &layout, nullptr, &set_layout_)) { why = "Vulkan ran out of memory"; return false; }
    // The textures of vertex programs, in a set of their own: few draws have any
    for (auto& i : bindings) i.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    layout.bindingCount = latte::Translation::most_uses; layout.pBindings = bindings.data() + 1;
    if (vkCreateDescriptorSetLayout(device_, &layout, nullptr, &vertex_layout_)) { why = "Vulkan ran out of memory"; return false; }
    const VkDescriptorSetLayout both[] = {set_layout_, vertex_layout_};
    const VkPushConstantRange push{stages, 0, 4};
    VkPipelineLayoutCreateInfo pipe{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipe.setLayoutCount = 2; pipe.pSetLayouts = both; pipe.pushConstantRangeCount = 1; pipe.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device_, &pipe, nullptr, &layout_) || !make_buffer(ring_, ring_size_, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) { why = "Vulkan ran out of memory"; return false; }
    VkDescriptorSetLayoutBinding tile_bindings[4];
    for (uint32_t i = 0; i < 3; ++i) tile_bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    tile_bindings[3] = {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    layout.bindingCount = 4; layout.pBindings = tile_bindings;
    const VkPushConstantRange numbers{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(retile::Push)};
    if (vkCreateDescriptorSetLayout(device_, &layout, nullptr, &tile_sets_)) { why = "Vulkan ran out of memory"; return false; }
    pipe.setLayoutCount = 1; pipe.pSetLayouts = &tile_sets_; pipe.pPushConstantRanges = &numbers;
    if (vkCreatePipelineLayout(device_, &pipe, nullptr, &tile_layout_)) { why = "Vulkan ran out of memory"; return false; }
    // For comparing: S4_TILES=0 leaves all of that to the processor. Then the report has no pictures into the card's memory.
    const char* tiles = std::getenv("S4_TILES");
    tiles_ = streams_ && !(tiles && *tiles == '0');
    // For finding pictures that differ from run to run: S4_FILL=0 to 255 puts this in all memory that nobody has written yet.
    // Two runs with different numbers must be the same.
    if (const char* fill = std::getenv("S4_FILL"); fill && *fill) { fill_ = uint8_t(std::atoi(fill)) * 0x01010101u; fills_ = true; }
    // Pixels for textures the shader names but the game never set would be a mistake: there is no stand-in picture.
    fault_ = name_.c_str();
    return begin(0) || (why = "Vulkan could not start recording", false);
  }

  const char* fault() const override { return fault_; }

  bool draw(const DrawPacket& packet, const CardDraw& to) override {
    const auto& b = packet.bindings;
    const auto& d = packet.draw;
    const Phases::In timing(&phases, Phases::Shaders);
    if (b.mode > 1 || b.special) return fail("unsupported raster state");
    ++serial_; approximate = false;
    if (b.inherited) for (unsigned op : {ALPHA_TEST, ALPHA_TO_MASK, DEPTH_STENCIL, POLYGON, CHANNEL_MASKS, CLIP}) if (!b.written[op]) return fail("state left from another context");
    if (b.polygon >> 3 & 3) return fail("polygons drawn as points or lines");
    const unsigned corners = Primitives::corners(d.shape);
    if (!corners) return fail(latte::primitive(d.shape));
    if (!wide_enough(packet, corners, to.depth)) return false;
    float bias[2][3]{};
    unsigned passes = 1;                                               // 2: the front of all triangles, then the back
    if (!Primitives::upright(d.shape) && !offset(packet, to.depth, bias, passes)) return false;
    assume_ = to.assume;

    // Shaders
    latte::PixelInputs inputs;
    if (!link(packet, inputs)) return false;
    unsigned wanted = 0;
    for (unsigned i = 0; i < 8; ++i) if (to.color[i]) wanted |= 1u << i;
    if ((b.color_control & 2) && wanted & ~1u) return fail("one shader color for several targets");
    if (wanted && (b.color_control >> 16 & 255) != 0xCC) return fail("unsupported logic operation");
    const unsigned alpha = b.alpha_test & 8 ? b.alpha_test & 7 : 8;
    // Targets with signs in ten bits get a wider format. Without blending the program rounds to what they can hold.
    // Strict draws round before another blend reads destination alpha.
    // Wide blending keeps the intermediate value until the surface is sampled
    // or packed. A blend chain can see fractional alpha, so this is opt-in.
    coarse_ = inverse_alpha_ = 0;
    for (unsigned i = 0; i < 8; ++i) if (to.color[i] && to.sign[i] && to.color[i]->s.format == color::RGB10A2) {
      if (!(b.color_control >> (8 + i) & 1)) coarse_ |= 1u << i;
      // RGB = src + dst * (1 - src.a). Match Raster::merged's normalized
      // factor limit only when alpha is neither stored nor used for coverage.
      else if (!b.alpha_to_mask && !(b.channel_masks >> (4 * i) & 8) && (b.blend[i] & 0x1FFF) == 0x0501)
        inverse_alpha_ |= 1u << i;
    }
    const Shader *vertex = by_pixel_ ? ready_corners(inputs.count) : shader(packet, 0, inputs, 0, 8), *pixel = vertex ? shader(packet, 1, inputs, wanted, alpha) : nullptr;
    if (!vertex || !pixel) return false;
    // Anything the game can see that is still on the card comes back now, because that ends the batch.
    // Streamed vertices this draw takes whole stay there.

    // Indices, always as separate triangles, lines or points with the first corner first
    phases.enter(Phases::Corners);
    pixels_.clear();
    // Native lists and CPU-expanded lines already have consecutive
    // vertex IDs. Only indexed or converted primitives need a table.
    indices_.clear();
    uint32_t direct_count = 0;
    if (!by_pixel_) {
      if (!list_corners(packet, corners, direct_count)) return false;
      if (!direct_count && indices_.empty()) return true;
    }
    uint32_t low = direct_count ? d.first : ~0u;
    for (const uint32_t i : indices_) low = std::min(low, i);
    phases.enter(Phases::Data);
    VertexSpans spans;
    if (!ready(packet, *vertex, pixel, *to.memory, low, spans)) return false;

    // Textures. The samplers check views and layouts the same way as for drawing on the CPU.
    // The vertex program's come last. By pixel the processor has run it, and its textures' bytes are in memory: see expose.
    constexpr unsigned each = latte::Translation::most_uses;
    std::array<VkDescriptorImageInfo, 2 * each> views{};
    std::array<Image*, 2 * each> sampled{};
    phases.enter(Phases::Textures);
    for (unsigned i = 0; i < pixel->from.uses.size(); ++i) if (!texture(packet, 1, pixel->from.uses[i], to, views[i], sampled[i])) return false;
    for (unsigned i = 0; i < vertex->from.uses.size(); ++i) if (!texture(packet, 0, vertex->from.uses[i], to, views[each + i], sampled[each + i])) return false;

    // Targets
    std::array<Image*, 8> color{};
    Image* depth = nullptr;
    uint32_t width = ~0u, height = ~0u;
    phases.enter(Phases::Targets);
    for (unsigned i = 0; i < 8; ++i) if (to.color[i]) {
      if (!(color[i] = target(*to.color[i], to.sign[i]))) return false;
      if (!wide_blend_ && color[i]->rough && (b.color_control >> (8 + i) & 1) && reads_alpha(b.blend[i]) && !smooth(*to.color[i], *color[i])) return false;
      width = std::min(width, color[i]->width); height = std::min(height, color[i]->height);
    }
    // ALWAYS with depth writes and stencil disabled cannot observe the
    // attachment. Keep a pending restore lazy in case a clear replaces it.
    // Color must already bound the render area without the depth surface.
    const bool unused_depth = to.depth && (b.depth_control & 0x77u) == 0x72u &&
                              width <= to.depth->pixels.width && height <= to.depth->pixels.height;
    if (to.depth && !unused_depth) {
      if ((b.depth_control & 1) && !to.depth->pixels.has_stencil()) return fail("no stencil in the depth target");
      if (!(depth = target(*to.depth))) return false;
      width = std::min(width, depth->width); height = std::min(height, depth->height);
    }
    // Lines pixel by pixel: the processor says where they go and what comes in, and the card does the rest. The view
    // is a little more than the picture and a power of two, so every place is a whole number of eighths of a pixel there.
    const uint32_t view_side = std::bit_ceil(std::max(width, height) + 2);
    if (by_pixel_) {
      phases.enter(Phases::Corners);
      // The vertex program's textures: only whether one of them is being drawn. Their bytes are in memory.
      const auto& s = packet.draw.shaders[0];
      for (uint32_t i = 0; i < s.sampler_count && i < DrawPacket::sampler_slots; ++i) if (const auto* p = ppc::span(s.samplers + i * 12 + 8, 4, false)) {
        latte::Sampler one;
        one.later = true;
        if (!one.prepare(b.stages[0], word(p), word(p), *to.textures, to.memory)) return fail(one.fault);
      }
      const size_t corner = 4 + 4 * inputs.count, most = segment_ / 8 / (3 * corner) * (3 * corner);
      pixels_.assign(part_.begin(), part_.end());
      if (part_.empty()) {
        latte::Raster lines(packet);
        if (!lines.pixels(width, height, view_side, to.depth ? to.depth->pixels.kind : 0, to.memory, to.assume, pixels_)) return fail(lines.fault);
        if (pixels_.size() > most) {                                   // half of a batch and more: this draw in several parts
          const auto all = std::move(pixels_);
          bool ok = true;
          for (size_t i = 0; ok && i < all.size(); i += most) { part_ = std::span(all).subspan(i, std::min(most, all.size() - i)); ok = draw(packet, to); }
          part_ = {};
          return ok;
        }
      }
      direct_count = uint32_t(pixels_.size() / corner);
      if (!direct_count) return true;
    }
    // Data. After the pictures, because sending those can empty the buffer.
    phases.enter(Phases::Data);
    if (!room(need(packet, *vertex, pixel, spans) + pixels_.size() * 4, "a draw with too much data") || (sets_used_ + 2 > sets && !flush())) return false;
    uint32_t base = 0;
    std::array<uint32_t, latte::TABLE_WORDS> table{};
    bool from_card = false;
    if (!upload(packet, *vertex, pixel, *to.memory, spans, table, from_card)) return false;
    if (by_pixel_) table[latte::VERTEX_BUFFERS] = place(pixels_.data(), pixels_.size() * 4) / 4;
    base = place(table.data(), sizeof table) / 4;
    const uint32_t first = direct_count ? 0 : place(indices_.data(), indices_.size() * 4);

    phases.enter(Phases::Shaders);
    VkPipeline pipeline[2]{};
    for (unsigned i = 0; i < passes; ++i) if (!(pipeline[i] = make_pipeline(packet, *vertex, *pixel, to, color, depth, passes == 1 ? 0 : i ? 1 : 2))) return false;

    phases.enter(Phases::Recording);
    // Pictures drawn and vertices streamed since the last barrier are finished before they are read
    bool wait = from_card && streaming_, looks = false;
    for (auto* s : sampled) if (s && s->drawn) wait = true;
    for (auto* s : sampled) if (s && s == depth) looks = true;          // the depth buffer in use as a texture: nothing writes to it
    std::array<VkImageView, 8> view{};
    for (unsigned i = 0; i < 8; ++i) if (color[i]) view[i] = to.srgb[i] ? color[i]->srgb : to.sign[i] && !color[i]->stand_in ? color[i]->sign : color[i]->view;
    const bool same = drawing_ && !wait && !stale_ && view == attached_ && depth == attached_depth_ && looks == attached_looks_;
    if (!same) {
      end_drawing();
      barrier();
      VkRenderingAttachmentInfo at[8], z{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      uint32_t count = 0;
      for (unsigned i = 0; i < 8; ++i) {
        at[i] = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (!color[i]) continue;
        at[i].imageView = view[i]; at[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL; at[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; at[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        count = i + 1;
      }
      VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
      r.renderArea.extent = reduced(width, height) ? VkExtent2D{scaled(width), scaled(height)} : VkExtent2D{width, height};
      r.layerCount = 1; r.colorAttachmentCount = count; r.pColorAttachments = at;
      if (depth) {
        z.imageView = depth->view; z.imageLayout = VK_IMAGE_LAYOUT_GENERAL; z.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; z.storeOp = looks ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        r.pDepthAttachment = &z;
        if (to.depth->pixels.has_stencil()) r.pStencilAttachment = &z;
      }
      if (profile_passes_ && clock_) {
        auto& keys = batches_[now_].pass_keys;
        if (keys.size() < max_passes) {
          pass_end_ = now_ * times_each + pass_start + uint32_t(keys.size()) * 2 + 1;
          keys.push_back({width, height, color[0] ? uint32_t(color[0]->format) : 0u});
          vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clock_, pass_end_ - 1);
        }
      }
      vkCmdBeginRendering(command_, &r);
      drawing_ = true; attached_ = view; attached_depth_ = depth; attached_looks_ = looks;
    }

    VkDescriptorSet set;
    if (!describe(set_layout_, unsigned(pixel->from.uses.size()), views.data(), set)) return false;
    vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    if (!vertex->from.uses.empty()) {
      if (!describe(vertex_layout_, unsigned(vertex->from.uses.size()), views.data() + each, set)) return false;
      vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &set, 0, nullptr);
    }
    vkCmdPushConstants(command_, layout_, stages, 0, 4, &base);
    if (!dynamic(packet, width, height)) return true;                 // nothing inside the scissor
    if (by_pixel_) {
      const float side = float(view_side) * (reduced(width, height) ? 1.f / divisor_ : 1.f);
      const VkViewport all{0, 0, side, side, 0, 1};
      vkCmdSetViewport(command_, 0, 1, &all);
    }
    if (!direct_count) vkCmdBindIndexBuffer(command_, ring_.buffer, first, VK_INDEX_TYPE_UINT32);
    for (unsigned i = 0; i < passes; ++i) {
      bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline[i]);
      vkCmdSetDepthBias(command_, bias[i][0], bias[i][1], bias[i][2]);
      if (direct_count) vkCmdDraw(command_, direct_count, by_pixel_ ? 1 : d.instances, by_pixel_ ? 0 : d.first, 0);
      else vkCmdDrawIndexed(command_, uint32_t(indices_.size()), d.instances, 0, 0, 0);
    }
    for (unsigned i = 0; i < 8; ++i) if (auto* c = color[i]) {
      c->reduced_scene = reduced(width, height);
      c->drawn = true; c->version = ++versions_;
      if (c->stand_in && to.color[i]->s.format == color::RGB10A2 && (b.color_control >> (8 + i) & 1) && (b.channel_masks >> (4 * i) & 8)) c->rough = true;
    }
    if (depth && !looks) { depth->reduced_scene = reduced(width, height); depth->drawn = true; if ((b.depth_control & 6) == 6 || (b.depth_control & 1)) depth->version = ++versions_; }
    ++draws_;
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    if (attachment_trace::out) {
      ++attachment_trace::draw;
      for (unsigned slot = 0; slot < 8; ++slot) if (color[slot])
        trace_color("draw", slot, *to.color[slot], *color[slot],
                    reduced(width, height) ? scaled(width) : width,
                    reduced(width, height) ? scaled(height) : height);
    }
#endif
    return true;
  }

  // The vertex program as a compute shader. Its results stay in the last part of the large buffer.
  bool stream(const DrawPacket& packet, GpuMemory& memory, const std::array<StreamTarget, 4>& to, const std::vector<uint32_t>& corners, bool assume, unsigned& written) override {
    assume_ = assume;
    if (!streams_) return fail("no compute on this graphics card");
    std::array<uint32_t, 4> strides{};
    for (unsigned i = 0; i < 4; ++i) strides[i] = to[i].stride;
    const Shader* s = shader(packet, 0, {}, 0, 8, &strides);
    if (!s) return false;
    if (!s->from.uses.empty()) return fail("textures in a program that streams vertices");      // the processor does it then
    const auto& d = packet.draw;
    const uint32_t total = d.count * d.instances;
    if ((total + latte::STREAM_GROUP - 1) / latte::STREAM_GROUP > limits_.maxComputeWorkGroupCount[0]) return fail("too many streamed vertices");
    std::array<uint32_t, 4> at{};
    uint64_t bytes = 0;
    for (unsigned i = 0; i < 4; ++i) if (s->from.streams >> i & 1) {
      if (!to[i].ready || to[i].address & 3) return fail("stream buffer or its position never set");
      bytes += uint64_t(total) * to[i].stride + 64;
    }
    if (bytes > segment_) return fail("too many streamed vertices");
    uint32_t low = corners.empty() ? d.first : ~0u;
    for (const uint32_t i : corners) low = std::min(low, i);
    VertexSpans spans;
    if (!ready(packet, *s, nullptr, memory, low, spans)) return false;
    // A place for the results. Whatever is still wanted there goes to memory first.
    if (heap_ + bytes > segment_) heap_ = 0;
    const uint32_t start = uint32_t(segment_ * batches_.size() + heap_);
    if (!memory.vacate(start, (uint32_t)bytes)) return fail("the graphics card stopped answering");
    // Words the program leaves out keep what memory has, so those bytes go along.
    std::array<bool, 4> whole{};
    size_t kept = 0;
    for (unsigned i = 0; i < 4; ++i) if (s->from.streams >> i & 1) {
      whole[i] = s->from.stream_words[i].count() == to[i].stride / 4;
      if (whole[i]) continue;
      if (!memory.settle(to[i].address, total * to[i].stride)) return fail("stream buffer memory");
      kept += size_t(total) * to[i].stride;
    }
    indices_.assign(corners.begin(), corners.end());
    if (!room(need(packet, *s, nullptr, spans) + kept, "a draw with too much data") || (sets_used_ == sets && !flush())) return false;
    std::array<uint32_t, latte::TABLE_WORDS> table{};
    bool from_card = false;
    if (!upload(packet, *s, nullptr, memory, spans, table, from_card)) return false;
    uint32_t next = start;
    for (unsigned i = 0; i < 4; ++i) if (s->from.streams >> i & 1) {
      at[i] = next;
      table[latte::STREAM_BUFFERS + i] = next / 4;
      next += (total * to[i].stride + 63) & ~63u;
    }
    table[latte::STREAM_CORNERS] = indices_.empty() ? 0 : place(indices_.data(), indices_.size() * 4) / 4;
    table[latte::STREAM_FIRST] = d.first; table[latte::STREAM_COUNT] = d.count; table[latte::STREAM_TOTAL] = total;
    const uint32_t base = place(table.data(), sizeof table) / 4;
    end_drawing();
    // Not between streams, unless one reads another: they never write to the same place
    if (!streaming_ || from_card || start < last_heap_) barrier();
    last_heap_ = start;
    bool copied = false;
    for (unsigned i = 0; i < 4; ++i) if ((s->from.streams >> i & 1) && !whole[i]) {
      const auto* old = memory.read(to[i].address, total * to[i].stride, scratch_);
      if (!old) return fail("stream buffer memory");
      const VkBufferCopy c{place(old, size_t(total) * to[i].stride), at[i], VkDeviceSize(total) * to[i].stride};
      if (!copied) barrier();
      vkCmdCopyBuffer(command_, ring_.buffer, ring_.buffer, 1, &c);
      copied = true;
    }
    if (copied) barrier();
    auto& pipeline = pipelines_[mix(6, &s->id, sizeof s->id)];
    if (!pipeline) {
      VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, s->module, "main", nullptr};
      info.layout = layout_;
      if (vkCreateComputePipelines(device_, compiled_, 1, &info, nullptr, &pipeline)) { pipeline = VK_NULL_HANDLE; return fail("the graphics driver refused a pipeline"); }
    }
    VkDescriptorSet set;
    if (!describe(set_layout_, 0, nullptr, set)) return false;
    bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(command_, layout_, stages, 0, 4, &base);
    vkCmdDispatch(command_, (total + latte::STREAM_GROUP - 1) / latte::STREAM_GROUP, 1, 1);
    streaming_ = true;
    if (stream_fences_) batches_[now_].note_stream(start, next);
    heap_ = next - segment_ * batches_.size();
    for (unsigned i = 0; i < 4; ++i) if ((s->from.streams >> i & 1) && !memory.hold(to[i].address, total * to[i].stride, at[i])) return fail("stream buffer memory");
    written = s->from.streams;
    ++count_.streams;
    return true;
  }
  bool fetch(uint32_t offset, uint32_t bytes, uint8_t* to) override {
    // The last segment of the coherent ring holds stream output. Submit
    // only if the open batch may write these bytes. Earlier producers
    // already have a host barrier at submission. Leave fence reset,
    // timestamp collection and screen delivery in normal batch order.
    if (!stream_fences_) {
      if (!flush(true)) return false;
    } else {
      if (batches_[now_].writes_stream(offset, bytes) && !flush()) return false;
      for (auto& b : batches_) if (b.busy && b.writes_stream(offset, bytes)) {
        if (!wait_for_batch(b)) return false;
        b.stream_end = 0;
      }
    }
    std::memcpy(to, ring_.data + offset, bytes);
    return true;
  }

  bool read(ColorSurface& c) override {
    auto* image = find(c.card.id);
    if (!image) return fail("a picture is no longer on the graphics card");
    const unsigned each = image->stand_in ? 8 : color::bytes(c.s.format);
    const uint8_t* p = fetch(*image, VK_IMAGE_ASPECT_COLOR_BIT, each);
    if (!p) return false;
    c.pixels.resize(c.size());
    if (image->stand_in) {
      for (size_t i = 0; i < c.pixels.size(); ++i) { uint64_t v; std::memcpy(&v, p + i * 8, 8); c.pixels[i] = from_stand_in(c.s.format, v); }
      return true;
    }
    for (size_t i = 0; i < c.pixels.size(); ++i) { uint64_t v = 0; std::memcpy(&v, p + i * each, each); c.pixels[i] = v; }
    return true;
  }
  bool read(DepthSurface& d) override {
    auto* image = find(d.card.id);
    if (!image) return fail("a depth buffer is no longer on the graphics card");
    auto& to = d.pixels;
    const size_t n = size_t(to.width) * to.height;
    const uint8_t* p = fetch(*image, VK_IMAGE_ASPECT_DEPTH_BIT, to.kind == 1 ? 2 : 4);
    if (!p) return false;
    to.depth.resize(n);
    for (size_t i = 0; i < n; ++i) {
      uint32_t v = 0;
      std::memcpy(&v, p + i * (to.kind == 1 ? 2 : 4), to.kind == 1 ? 2 : 4);
      if (to.kind == 3 && d24_) v &= 0xFFFFFF;
      else if (to.kind >= 2 && to.kind <= 5) v = to.encode(std::bit_cast<float>(v));
      to.depth[i] = v;
    }
    if (to.has_stencil()) {
      to.stencil.resize(n);
      if (!(p = fetch(*image, VK_IMAGE_ASPECT_STENCIL_BIT, 1))) return false;
      std::memcpy(to.stencil.data(), p, n);
    }
    return true;
  }
  void drop(uint64_t id) override {
    const auto it = targets_.find(id);
    if (it == targets_.end()) return;
    leave(it->second);
    targets_.erase(it);
  }

  // ---- surfaces in the card's copy of memory ----
  bool put(ColorSurface& c, bool going) override {
    Image* i = find(c.card.id);
    if (!i || !tiles_ || (i->stand_in && c.s.format != color::RGB10A2)) return false;
    const auto kind = !i->stand_in ? retile::TO : wide_ == VK_FORMAT_R16G16B16A16_SNORM ? retile::TO_FROM_SNORM : retile::TO_FROM_HALF;
    return put(c.card.id, {{}, c.s.slice(), kind, c.s.address, c.s.bytes(), uint32_t(c.size() * (i->stand_in ? 8 : color::bytes(c.s.format))), 0}, going);
  }
  bool put(DepthSurface& d, bool going) override {
    const unsigned kind = d.pixels.kind;
    if (!find(d.card.id) || !tiles_ || !tiled(kind)) return false;
    const uint32_t n = d.pixels.width * d.pixels.height, marks = d.pixels.has_stencil() ? n * 4 : 0;
    const aperture::Slice slice{d.pixels.width, d.pixels.height, latte::DepthTarget::bytes(kind), d.mode, 0, d.swizzle, 1, 0};
    return put(d.card.id, {{}, slice, kind == 7 ? retile::TO_FLOAT_STENCIL : marks ? (d24_ ? retile::TO_DEPTH_STENCIL : retile::TO_DEPTH_STENCIL_FROM_FLOAT) : retile::TO, d.address, d.bytes, uint32_t(slice.size()) + (marks ? n : 0), marks}, going);
  }
  bool can_take(const ColorSurface& c) override {
    return tiles_ && c.s.slice().valid() && GpuMemory::ownable(c.s.address, c.s.bytes()) && area(c.s.address, c.s.bytes());
  }
  bool fill(ColorSurface& c, uint32_t width, uint32_t height) override {
    Image* i = find(c.card.id);
    if (!i || !can_take(c) || (i->stand_in && c.s.format != color::RGB10A2)) return false;
    Area* a = there(c.s.address, c.s.bytes());
    const uint32_t each = i->stand_in ? 8 : color::bytes(c.s.format);
    if (!a || !rows(c.size() * each)) return false;
    const auto kind = !i->stand_in ? retile::FROM : wide_ == VK_FORMAT_R16G16B16A16_SNORM ? retile::FROM_TO_SNORM : retile::FROM_TO_HALF;
    if (!arrange(kind, c.s.slice(), c.s.rows, a->buffer, c.s.address - a->start)) return false;
    end_drawing();
    barrier();
    VkBufferImageCopy parts[2]{};
    uint32_t n = 0;
    auto part = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
      if (!w || !h) return;
      auto& p = parts[n++];
      p.bufferOffset = (VkDeviceSize(y) * c.s.pitch + x) * each; p.bufferRowLength = c.s.pitch; p.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      p.imageOffset = {int32_t(x), int32_t(y), 0}; p.imageExtent = {w, h, 1};
    };
    part(width, 0, c.s.pitch - width, height); part(0, height, c.s.pitch, c.s.rows - height);
    if (n) vkCmdCopyBufferToImage(command_, rows_.buffer, i->image, VK_IMAGE_LAYOUT_GENERAL, n, parts);
    stale_ = true; i->version = ++versions_; ++count_.taken;
    return true;
  }
  bool can_take(const DepthSurface& d) override { return tiles_ && tiled(d.pixels.kind) && GpuMemory::ownable(d.address, d.bytes) && area(d.address, d.bytes); }
  bool fetch_copy(uint32_t at, uint32_t bytes, uint8_t* to) override {
    if (!lay_out(at, bytes) || !big_enough(back_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    end_drawing();
    barrier();
    for (uint32_t done = 0; done < bytes;) {                           // one stretch may end in the middle
      const auto a = std::find_if(areas_.begin(), areas_.end(), [&](const Area& a) { return at + done >= a.start && at + done - a.start < a.buffer.size; });
      if (a == areas_.end()) return fail("a piece of memory is no longer on the graphics card");
      const VkBufferCopy c{at + done - a->start, done, std::min<uint64_t>(bytes - done, a->buffer.size - (at + done - a->start))};
      vkCmdCopyBuffer(command_, a->buffer.buffer, back_.buffer, 1, &c);
      done += uint32_t(c.size);
    }
    ++count_.back; count_.back_bytes += bytes;
    if (!flush(true)) return false;
    std::memcpy(to, back_.data, bytes);
    return true;
  }
  bool can_sample(const DepthSurface& d) const override {
    return usable(depth_format(d.pixels.kind), VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
  }
  void clear_scene(const auto& i, VkImageAspectFlags aspects, VkClearValue value) {
    VkRenderingAttachmentInfo target{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    target.imageView = i.view;
    target.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    target.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    target.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    target.clearValue = value;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent = {scaled(i.width), scaled(i.height)};
    info.layerCount = 1;
    if (aspects & VK_IMAGE_ASPECT_COLOR_BIT) { info.colorAttachmentCount = 1; info.pColorAttachments = &target; }
    if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) info.pDepthAttachment = &target;
    if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) info.pStencilAttachment = &target;
    vkCmdBeginRendering(command_, &info);
    vkCmdEndRendering(command_);
  }
  bool clear(ColorSurface& c, uint64_t bits, bool sign) override {
    Image* i = target(c, sign, true);
    if (!i) return false;
    const auto v = color::unpack(c.s.format, bits, i->stand_in);
    VkClearColorValue value;
    std::copy_n(v.begin(), 4, value.float32);
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    end_drawing();
    barrier();
    if (divisor_ == 3 && reduced(i->width, i->height)) {
      VkClearValue clear{};
      clear.color = value;
      clear_scene(*i, all.aspectMask, clear);
      i->reduced_scene = true;
    } else vkCmdClearColorImage(command_, i->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &all);
    i->drawn = true; i->rough = false; i->version = ++versions_;
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    if (attachment_trace::out) {
      const bool small_area = divisor_ == 3 && reduced(i->width, i->height);
      trace_color("clear", 0, c, *i, small_area ? scaled(i->width) : i->width,
                  small_area ? scaled(i->height) : i->height);
    }
#endif
    return true;
  }
  // which: 1 depth, 2 stencil. Clearing one of them needs a buffer that has the other.
  bool clear(DepthSurface& d, uint32_t which, float z, uint8_t stencil) override {
    const bool marks = d.pixels.has_stencil(), whole = (which & 1) && ((which & 2) || !marks);
    Image* i = target(d, whole);
    if (!i) return false;
    VkClearDepthStencilValue value{std::clamp(z, 0.f, 1.f), stencil};
    if (d.pixels.kind == 4 || d.pixels.kind == 5) value.depth = color::widen_depth(d.pixels.encode(z));
    const VkImageSubresourceRange all{(which & 1 ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : 0u) | ((which & 2) && marks ? VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u), 0, 1, 0, 1};
    if (!all.aspectMask) return true;
    end_drawing();
    barrier();
    if (divisor_ == 3 && reduced(i->width, i->height)) {
      VkClearValue clear{};
      clear.depthStencil = value;
      clear_scene(*i, all.aspectMask, clear);
      i->reduced_scene = true;
    } else vkCmdClearDepthStencilImage(command_, i->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &all);
    i->drawn = true; i->version = ++versions_;
    return true;
  }
  bool copy(ColorSurface& from, ColorSurface& to, uint32_t width, uint32_t height) override {
    Image *a = target(from, false), *b = a ? target(to, false) : nullptr;
    // The second may have moved the first: ask again
    if (!b || !(a = find(from.card.id)) || a->format != b->format) return false;
    between(*a, VK_IMAGE_ASPECT_COLOR_BIT, *b, width, height);
    b->drawn = true; b->version = ++versions_; b->rough |= a->rough;
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    if (attachment_trace::out) trace_color("copy", 0, to, *b, width, height);
#endif
    return true;
  }
  bool copy(DepthSurface& from, ColorSurface& to, uint32_t width, uint32_t height) override {
    if (from.pixels.kind != 1 && from.pixels.kind != 6) return fail("depth copy of this format");
    Image *a = target(from), *b = a ? target(to, false) : nullptr;
    if (!b || !(a = find(from.card.id))) return false;
    if (!through(*a, VK_IMAGE_ASPECT_DEPTH_BIT, *b, VK_IMAGE_ASPECT_COLOR_BIT, width, height, from.pixels.kind == 1 ? 2 : 4)) return false;
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    if (attachment_trace::out) trace_color("depth_copy", 0, to, *b, width, height);
#endif
    b->drawn = true; b->version = ++versions_;
    return true;
  }
  uint64_t keep_screen(ColorSurface& c, uint32_t width, uint32_t height) override {
    Image* from = target(c, false);
    if (!from || from->stand_in || width > from->width || height > from->height) return 0;
    uint64_t id = 0;
    // Window presentation and thumbnail generation already scale their input.
    // Keep a compact screen and expand only on explicit full-size readback.
    const bool compact = from->reduced_scene && width == 1920 && height == 1080 && from->format == VK_FORMAT_R8G8B8A8_UNORM;
    if (compact) { width = scaled(width); height = scaled(height); }
    for (auto& [k, s] : screens_) if (!s.taken && s.image.width == width && s.image.height == height && s.image.format == from->format) id = k;
    if (!id) {
      id = next_id_++;
      if (!make_image(screens_[id].image, width, height, 1, from->format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) { screens_.erase(id); return 0; }
      from = find(c.card.id);
    }
    auto& s = screens_[id];
    s.taken = true;
    s.image.reduced_scene = compact;
    if (from->reduced_scene && !compact) expand_screen(*from, s.image);
    else between(*from, VK_IMAGE_ASPECT_COLOR_BIT, s.image, width, height);
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    if (attachment_trace::out) {
      const bool expanded = from->reduced_scene && !compact;
      trace_color("screen", 0, c, *from, expanded ? scaled(width) : width, expanded ? scaled(height) : height, id);
    }
#endif
    return id;
  }
  bool read_screen(uint64_t id, std::vector<uint32_t>& rgba) override {
    const auto it = screens_.find(id);
    if (it == screens_.end()) return fail("a picture is no longer on the graphics card");
    Image* source = &it->second.image;
    if (source->reduced_scene) {
      if (!expanded_.image && !make_image(expanded_, 1920, 1080, 1, source->format,
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return false;
      expand_screen(*source, expanded_);
      source = &expanded_;
    }
    const uint8_t* p = fetch(*source, VK_IMAGE_ASPECT_COLOR_BIT, 4);
    if (!p) return false;
    rgba.resize(size_t(source->width) * source->height);
    for (size_t i = 0; i < rgba.size(); ++i) { uint32_t v; std::memcpy(&v, p + i * 4, 4); rgba[i] = ppc::swapped(v); }
    return true;
  }
  bool put_back(uint64_t id, ColorSurface& c) override {
    const auto it = screens_.find(id);
    Image* to = it == screens_.end() ? nullptr : target(c, false, true);
    if (!to || to->stand_in) return false;
    const auto factor = it->second.image.reduced_scene ? divisor_ : 1u;
    if (to->format != it->second.image.format || to->width != factor * it->second.image.width || to->height != factor * it->second.image.height) return false;
    between(it->second.image, VK_IMAGE_ASPECT_COLOR_BIT, *to, it->second.image.width, it->second.image.height);
    to->reduced_scene = it->second.image.reduced_scene;
    to->drawn = true; to->version = ++versions_;
    return true;
  }
  bool window(void* program, void* handle, uint32_t width, uint32_t height) override {
    if (!for_window) return fail("opened without a window");
    if (surface_) return fail("there is a window already");
#ifdef _WIN32
    const auto create = (CreateWin32Surface)(void*)get_instance_(instance_, "vkCreateWin32SurfaceKHR");
    const Win32Surface info{WIN32_SURFACE, nullptr, 0, (HINSTANCE)program, (HWND)handle};
#else
    (void)program; (void)handle;                                       // for tests: a window nobody sees
    const auto create = (PFN_vkCreateHeadlessSurfaceEXT)get_instance_(instance_, "vkCreateHeadlessSurfaceEXT");
    const VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT, nullptr, 0};
#endif
    VkBool32 fits = VK_FALSE;
    if (!create || create(instance_, &info, nullptr, &surface_) || vkGetPhysicalDeviceSurfaceSupportKHR(physical_, family_, surface_, &fits) || !fits) return fail("the graphics card cannot draw in a window");
    VkSemaphoreCreateInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& b : batches_) if (!b.arrived && vkCreateSemaphore(device_, &signal, nullptr, &b.arrived)) return fail("the graphics card is out of memory");
    return resize(width, height);
  }
  // Pictures for the window, as many as the card wants to have at once. Called again when the window changes.
  bool resize(uint32_t width, uint32_t height) override {
    if (!surface_) return fail("no window");
    wanted_width_ = width; wanted_height_ = height;
    if (!width || !height) { out_width_ = out_height_ = 0; return true; }        // hidden: the old pictures stay until there is a size
    VkSurfaceCapabilitiesKHR can;
    if (!flush(true) || vkDeviceWaitIdle(device_) || vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &can)) return fail("the window is gone");
    if (can.currentExtent.width != 0xFFFFFFFF) { width = can.currentExtent.width; height = can.currentExtent.height; }
    else { width = std::clamp(width, can.minImageExtent.width, can.maxImageExtent.width); height = std::clamp(height, can.minImageExtent.height, can.maxImageExtent.height); }
    out_width_ = width; out_height_ = height;
    if (!width || !height) return true;                                // minimized: nothing to show until it comes back
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, formats.data());
    const VkSurfaceFormatKHR* chosen = nullptr;                        // the game's colors are finished: no other conversion
    for (const auto& f : formats) if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) { chosen = &f; break; }
    if (!chosen || !(can.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return fail("the window has no usable format");
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, modes.data());
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = surface_; info.minImageCount = std::max(can.minImageCount + 1, 3u);
    if (can.maxImageCount) info.minImageCount = std::min(info.minImageCount, can.maxImageCount);
    info.imageFormat = chosen->format; info.imageColorSpace = chosen->colorSpace; info.imageExtent = {width, height}; info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT; info.preTransform = can.currentTransform;
    info.compositeAlpha = can.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    // Mailbox never makes the game wait for the screen and never tears. Every card has the other one.
    info.presentMode = std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end() ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    info.clipped = VK_TRUE; info.oldSwapchain = chain_;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    const bool ok = !vkCreateSwapchainKHR(device_, &info, nullptr, &made);
    vkDestroySwapchainKHR(device_, chain_, nullptr);
    for (auto s : shown_) vkDestroySemaphore(device_, s, nullptr);
    shown_.clear(); outs_.clear();
    chain_ = made;
    if (!ok) return fail("the window has no pictures");
    vkGetSwapchainImagesKHR(device_, chain_, &n, nullptr);
    outs_.resize(n); shown_.resize(n);
    vkGetSwapchainImagesKHR(device_, chain_, &n, outs_.data());
    VkSemaphoreCreateInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : shown_) if (vkCreateSemaphore(device_, &signal, nullptr, &s)) return fail("the graphics card is out of memory");
    return true;
  }
  void close_window() override {
    if (!surface_) return;
    if (command_) flush(true);
    vkDeviceWaitIdle(device_);
    for (auto& s : shown_) vkDestroySemaphore(device_, s, nullptr);
    vkDestroySwapchainKHR(device_, chain_, nullptr);
    vkDestroySurfaceKHR(instance_, surface_, nullptr);
    shown_.clear(); outs_.clear(); chain_ = VK_NULL_HANDLE; surface_ = VK_NULL_HANDLE; out_width_ = out_height_ = 0;
  }
  void pretend(int acquire, int present) override { pretend_acquire_ = VkResult(acquire); pretend_present_ = VkResult(present); }
  const PresentLog& presents() const override { return log_; }
  Spent spent() const override { return {count_.waited, count_.back_time}; }
  const std::vector<float>& card_times() const override { return card_times_; }
  // Puts a kept screen in the window, as large as it fits, with black around it.
  bool present(uint64_t id, uint64_t number) override {
    using Clock = PresentLog::Clock;
    const auto it = screens_.find(id);
    if (!surface_ || it == screens_.end()) return fail("no picture for the window");
    if (log_.any() && number < log_.last()) { log_.add(number, PresentLog::Backwards, {}); return true; }
    if (!out_width_ || !out_height_) {                                 // look whether it is back without stopping the card
      VkSurfaceCapabilitiesKHR can;
      if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &can)) { log_.add(number, PresentLog::Failed, {}); return fail("the window is gone"); }
      if (!wanted_width_ || !wanted_height_ || !can.currentExtent.width || !can.currentExtent.height) { log_.add(number, PresentLog::Hidden, {}); return true; }
      if (!resize(wanted_width_, wanted_height_)) { log_.add(number, PresentLog::Failed, {}); return false; }
      if (!out_width_ || !out_height_) { log_.add(number, PresentLog::Hidden, {}); return true; }
    }
    uint32_t which = 0;
    const auto start = Clock::now();
    VkResult got = pretend_acquire_ ? std::exchange(pretend_acquire_, VK_SUCCESS) : vkAcquireNextImageKHR(device_, chain_, 1000000000ull, batches_[now_].arrived, VK_NULL_HANDLE, &which);
    const auto acquired = Clock::now();
    if (got == VK_ERROR_OUT_OF_DATE_KHR) { log_.add(number, PresentLog::Out_of_date, {}); return resize(wanted_width_, wanted_height_); }      // this one is lost, the next one fits
    if (got == VK_TIMEOUT || got == VK_NOT_READY) { log_.add(number, PresentLog::Busy, {}); return true; }
    if (got != VK_SUCCESS && got != VK_SUBOPTIMAL_KHR) { log_.add(number, PresentLog::Failed, {}); return fail(got == VK_ERROR_DEVICE_LOST ? "the graphics card stopped answering" : "the window is gone"); }
    const Image& from = it->second.image;
    end_drawing();
    barrier();
    auto turn = [&](VkImageLayout a, VkImageLayout b, VkAccessFlags before, VkAccessFlags after) {
      VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      m.srcAccessMask = before; m.dstAccessMask = after; m.oldLayout = a; m.newLayout = b; m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      m.image = outs_[which]; m.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
    };
    turn(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    const VkClearColorValue black{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(command_, outs_[which], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    turn(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    const double size = std::min(double(out_width_) / from.width, double(out_height_) / from.height);
    const int32_t w = std::max(1, int32_t(from.width * size + .5)), h = std::max(1, int32_t(from.height * size + .5)), x = (int32_t(out_width_) - w) / 2, y = (int32_t(out_height_) - h) / 2;
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[1] = {int32_t(from.width), int32_t(from.height), 1};
    b.dstOffsets[0] = {x, y, 0}; b.dstOffsets[1] = {x + w, y + h, 1};
    vkCmdBlitImage(command_, from.image, VK_IMAGE_LAYOUT_GENERAL, outs_[which], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    turn(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
    if (!flush(false, batches_[now_].arrived, shown_[which])) { log_.add(number, PresentLog::Failed, {}); return false; }
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1; info.pWaitSemaphores = &shown_[which]; info.swapchainCount = 1; info.pSwapchains = &chain_; info.pImageIndices = &which;
    const auto ready = Clock::now();
    got = vkQueuePresentKHR(queue_, &info);
    if (pretend_present_) got = std::exchange(pretend_present_, VK_SUCCESS);
    const auto done = Clock::now();
    if (got == VK_ERROR_OUT_OF_DATE_KHR) { log_.add(number, PresentLog::Out_of_date, {}); return resize(wanted_width_, wanted_height_); }
    if (!accepted(got)) { log_.add(number, PresentLog::Failed, {}); return fail(got == VK_ERROR_DEVICE_LOST ? "the graphics card stopped answering" : "the window is gone"); }
    auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    log_.add(number, log_.any() && number == log_.last() ? PresentLog::Again : PresentLog::Shown, done, ms(acquired - start), ms(done - ready));
    if (got == VK_SUBOPTIMAL_KHR) {                                    // still shown. New pictures only if the size is another one, not every time
      VkSurfaceCapabilitiesKHR can;
      if (!vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &can) && can.currentExtent.width != 0xFFFFFFFF && (can.currentExtent.width != out_width_ || can.currentExtent.height != out_height_)) return resize(wanted_width_, wanted_height_);
    }
    return true;
  }
  // A small copy of a kept screen, on its way back with this batch. Read when the card is done with it anyway.
  bool watch(uint64_t id, uint64_t tag) override {
    const auto it = screens_.find(id);
    if (it == screens_.end()) return false;
    if (!looks_.buffer && !make_buffer(looks_, look_bytes * looks_each * batches_.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    if (!small_.image && !make_image(small_, look_width, look_height, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return false;
    if (batches_[now_].watching == looks_each && !flush()) return false;
    const unsigned slot = batches_[now_].watching;
    end_drawing();
    barrier();
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[1] = {int32_t(it->second.image.width), int32_t(it->second.image.height), 1};
    b.dstOffsets[1] = {int32_t(look_width), int32_t(look_height), 1};
    vkCmdBlitImage(command_, it->second.image.image, VK_IMAGE_LAYOUT_GENERAL, small_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    barrier();
    VkBufferImageCopy c{};
    c.bufferOffset = (now_ * looks_each + slot) * look_bytes; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {look_width, look_height, 1};
    vkCmdCopyImageToBuffer(command_, small_.image, VK_IMAGE_LAYOUT_GENERAL, looks_.buffer, 1, &c);
    batches_[now_].tags[slot] = tag; ++batches_[now_].watching;
    return true;
  }
  std::vector<Look> watched(bool all) override {
    if (all) flush(true);
    return std::exchange(seen_, {});
  }
  uint64_t texture_bytes() const override { return texture_bytes_; }
  void drop_screen(uint64_t id) override { if (const auto it = screens_.find(id); it != screens_.end()) it->second.taken = false; }
  // Keep the existing rolling texture checks for GPU-wide cache flushes.
  // A CPU flush, surface write, stream write or restore invalidates as usual.
  bool reuse_on_global_texture_flush() const override { return divisor_ == 3; }
  void touched(uint32_t at, uint32_t bytes) override {
    const uint32_t last = uint32_t((std::min<uint64_t>(uint64_t(at) + std::max(bytes, 1u), 1ull << 32) - 1) >> 20);
    for (uint32_t part = at >> 20; part <= last; ++part) for (Known* k : known_at_[part]) for (unsigned i = 0; i < k->count && k->sure; ++i)
      if (uint64_t(at) + bytes > k->at[i] && at < uint64_t(k->at[i]) + k->bytes[i]) k->sure = false;
  }
  void next_frame() override {
    const Phases::In timing(&phases, Phases::Handing);
    ++frame_;
    flush();
    // Pictures nobody used lately. The more there are, the sooner they go. Too many: those that waited longest, until there is
    // room again. If all of them went, the next frames would send most of them once more.
    const uint64_t patience = texture_bytes_ > (256ull << 20) ? 60 : 600;
    std::erase_if(textures_, [&](auto& t) { if (t.second.used + patience >= frame_) return false; retire(t.second); return true; });
    if (texture_bytes_ > most_textures) {
      std::vector<std::pair<uint64_t, uint64_t>> old;                  // when, and which
      for (const auto& [key, t] : textures_) if (t.used + 2 < frame_) old.push_back({t.used, key});
      std::sort(old.begin(), old.end());
      for (const auto& [when, key] : old) {
        if (texture_bytes_ <= most_textures / 8 * 7) break;
        const auto it = textures_.find(key);
        retire(it->second);
        textures_.erase(it);
      }
    }
    std::erase_if(known_, [&](auto& k) { if (k.second.used + 600 >= frame_) return false; list(k.second, false); return true; });
    std::erase_if(spare_, [&](auto& i) { if (i.used + 30 >= frame_) return false; retire(i); return true; });
    while (parked_.size() > 16) if (!lay_out(parked_.front().at, parked_.front().bytes)) break;
  }
  // Eight bytes of ours, how many come from the driver, their sum, and those. The driver's own start names the card.
  static constexpr uint64_t compiled_mark = 0x31454E4950495034ull;     // 4PIPINE1
  std::vector<uint8_t> compiled() override {
    size_t n = 0;
    if (!compiled_ || vkGetPipelineCacheData(device_, compiled_, &n, nullptr) || !n) return {};
    if (n > PipelineFile::limit - 24) return {};
    std::vector<uint8_t> out(24 + n);
    if (vkGetPipelineCacheData(device_, compiled_, &n, out.data() + 24)) return {};
    if (n < sizeof(VkPipelineCacheHeaderVersionOne)) {               // llvmpipe has nothing to keep and cuts its own start short
      VkPhysicalDeviceProperties now;
      vkGetPhysicalDeviceProperties(physical_, &now);
      VkPipelineCacheHeaderVersionOne start{sizeof start, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, now.vendorID, now.deviceID, {}};
      std::memcpy(start.pipelineCacheUUID, now.pipelineCacheUUID, sizeof now.pipelineCacheUUID);
      out.resize(24 + (n = sizeof start));
      std::memcpy(out.data() + 24, &start, sizeof start);
    }
    out.resize(24 + n);
    const uint64_t head[] = {compiled_mark, n, mix(11, out.data() + 24, n)};
    std::memcpy(out.data(), head, sizeof head);
    return out;
  }
  bool use_compiled(const uint8_t* bytes, size_t count) override {
    uint64_t head[3];
    VkPipelineCacheHeaderVersionOne from;
    if (!pipelines_.empty() || count < sizeof head + sizeof from) return false;
    std::memcpy(head, bytes, sizeof head);
    std::memcpy(&from, bytes + sizeof head, sizeof from);
    if (head[0] != compiled_mark || head[1] != count - sizeof head || head[2] != mix(11, bytes + sizeof head, count - sizeof head)) return false;
    VkPhysicalDeviceProperties now;
    vkGetPhysicalDeviceProperties(physical_, &now);
    if (from.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || from.vendorID != now.vendorID || from.deviceID != now.deviceID || std::memcmp(from.pipelineCacheUUID, now.pipelineCacheUUID, sizeof now.pipelineCacheUUID)) return false;
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = count - sizeof head; info.pInitialData = bytes + sizeof head;
    VkPipelineCache with = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device_, &info, nullptr, &with)) return false;
    if (compiled_) vkDestroyPipelineCache(device_, compiled_, nullptr);
    compiled_ = with;
    return true;
  }
  std::string report() const override {
    char text[700];
    const double each = frame_ > 1 ? double(frame_ - 1) : 1;
    std::snprintf(text, sizeof text, "CARD per frame: %.2f batches, %.2f waits (%.2f ms), %.2f pictures back (%.2f MB), %.2f textures sent (%.2f MB), %.1f MB looked at, %.1f MB of data, %.2f streams, %.2f copies, %.2f pictures into its memory (%.2f more were for nothing), %.2f out of it, %.2f ms for tiles, %.2f new pictures. %zu shaders, %zu pipelines, %.0f MB of textures\n"
                  "COMPILED %zu pipelines in %.1f ms, %.1f ms at most for one, %llu of them known from before",
                  double(count_.batches) / each, double(count_.waits) / each, count_.waited * 1e3 / each, double(count_.back) / each, double(count_.back_bytes) / 1e6 / each, double(count_.sent) / each, double(count_.sent_bytes) / 1e6 / each,
                  double(count_.looked + (chip ? chip->guest.looked : 0)) / 1e6 / each, double(count_.data) / 1e6 / each, double(count_.streams) / each, double(count_.copies) / each, double(count_.laid) / each, double(count_.spared) / each, double(count_.taken) / each, count_.moving * 1e3 / each, double(count_.made) / each, shaders_.size(), pipelines_.size(), double(texture_bytes_) / 1e6,
                  pipelines_.size(), count_.compiling * 1e3, count_.longest * 1e3, (unsigned long long)count_.known);
    char more[200];
    std::snprintf(more, sizeof more, "\nTIME inside our side, for each frame of %.0f: ", each);
    std::string out = std::string(text) + more + Phases::text(phases.milliseconds(), each) + " ms";
    std::snprintf(more, sizeof more, ". %.0f commands, %.0f changes told, %zu textures known, %.2f textures sent into an old one", double(phases.commands) / each, double(phases.changes) / each, known_.size(), double(count_.again) / each);
    return out + more + lines_text_;
  }

private:
  static constexpr uint32_t sets = 2048;
  static constexpr uint64_t most_textures = 512ull << 20;
  static constexpr VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
  static constexpr VkFormatFeatureFlags drawable = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
#define X(name) PFN_##name name = nullptr;
  S4_VK_INSTANCE(X) S4_VK_DEVICE(X) S4_VK_SURFACE(X) S4_VK_SHOW(X)
#undef X
  struct Buffer { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; uint8_t* data = nullptr; uint64_t size = 0; };
  struct Image {
    VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE, srgb = VK_NULL_HANDLE, sign = VK_NULL_HANDLE, storage = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED; VkImageAspectFlags aspects = 0;
    uint32_t width = 0, height = 0, levels = 1, layers = 1, depth = 1;   // depth: slices of a texture in three dimensions
    latte::Sampler::Kind kind = latte::Sampler::FLAT;
    bool drawn = false;                          // drawn to since the last barrier
    bool reduced_scene = false;                  // smaller active region in a guest-sized target
    bool rough = false;                          // a stand-in whose alpha was blended to something its two bits cannot hold
    bool stand_in = false;                       // numbers with a sign in a wider format, because the card cannot draw the real one
    uint64_t serial = 0;                         // the draw that used it last
    std::pair<uint64_t, uint64_t> checked{};     // GpuMemory::changes when its bytes were compared last
    uint64_t checked_in = 0;                     // and which memory that was
    uint64_t used = 0, version = 1, copied = 0, bytes = 0;            // version: changes with the contents. copied: the version this one was made from
    std::map<uint32_t, VkImageView> views;       // other channel orders
  };
  struct Screen { Image image; bool taken = false; };
  // What a texture's bytes were the last time somebody looked. After the game says it changed them, all of it is looked
  // at again. Games have to say so. In case one does not, a sixteenth of the lines is checked in every frame it is used in.
  // `listed`: known_at_ has it, so that a change finds it. before: which pictures it was, the last one first.
  struct Known { uint64_t key = 0, frame = 0, used = 0; bool sure = false, listed = false; unsigned count = 0; std::array<uint64_t, 4> before{}; std::array<uint32_t, 14> at{}, bytes{}; std::array<uint64_t, 16> parts{}; };
  // A sum of every sixteenth piece of 256 bytes, from the given one on. Each piece is on a page of its own, where no
  // processor fetches ahead by itself: asking for them early takes a quarter of the time, or less when others use memory
  // too. Each has its own sum, so that the next one does not wait for it.
  static uint64_t part_of(uint64_t h, const uint8_t* p, uint32_t n, unsigned which) {
    constexpr uint64_t ahead = 8 * 4096;
    auto ask = [&](uint64_t at) { if (at + 256 <= n) for (unsigned line = 0; line < 256; line += 64) __builtin_prefetch(p + at + line); };
    for (uint64_t at = which * 256u; at < ahead; at += 4096) ask(at);
    for (uint64_t at = which * 256u; at < n; at += 4096) {
      ask(at + ahead);
      h = (h ^ mix(at, p + at, std::min<uint64_t>(256, n - at))) * 0x9E3779B97F4A7C15ull; h ^= h >> 32;
    }
    return h;
  }
  // Those that have bytes in each megabyte of the chip's addresses. A game tells hundreds of changes in a frame, one for each
  // block of constants, and knows hundreds of textures.
  std::array<std::vector<Known*>, 4096> known_at_;
  void list(Known& k, bool in) {
    if (k.listed == in) return;
    k.listed = in;
    for (unsigned i = 0; i < k.count; ++i) for (uint64_t part = k.at[i] >> 20, end = uint64_t(k.at[i]) + k.bytes[i]; part < 4096 && part << 20 < end; ++part) {
      auto& there = known_at_[part];
      const auto it = std::find(there.begin(), there.end(), &k);
      if (in && it == there.end()) there.push_back(&k);
      else if (!in && it != there.end()) { *it = there.back(); there.pop_back(); }
    }
  }
  static constexpr unsigned looks_each = 2;      // for the TV and the GamePad
  using PassKey = std::array<uint32_t, 3>;
  struct PassTime { unsigned long long count = 0; double ms = 0; };
  std::map<PassKey, PassTime> pass_times_;
  uint32_t pass_end_ = 0;
  struct Batch {
    std::vector<PassKey> pass_keys;
    VkCommandPool commands = VK_NULL_HANDLE; VkCommandBuffer command = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkSemaphore arrived = VK_NULL_HANDLE;        // the window has a free picture
    uint64_t begin = 0;                          // its part of the large buffer
    bool busy = false;
    // Bounds of the stream outputs written by this batch. On wrap this
    // may include a gap, which only causes an extra wait.
    uint32_t stream_begin = UINT32_MAX, stream_end = 0;
    void note_stream(uint32_t from, uint32_t end) {
      stream_begin = std::min(stream_begin, from);
      stream_end = std::max(stream_end, end);
    }
    bool writes_stream(uint32_t at, uint32_t bytes) const {
      return at < stream_end && uint64_t(at) + bytes > stream_begin;
    }
    uint64_t frame = 0;                          // the one it was begun in
    uint32_t moves = 0;                          // so many times pictures were rearranged
    retile::Kind kinds[64]{};
    unsigned watching = 0;                       // so many small copies of screens come back with it
    std::array<uint64_t, looks_each> tags{};
    std::vector<Image> retired;                  // pictures that go when the card is done with this batch
    std::vector<Buffer> emptied;                 // and buffers
  };
  // A stretch of the chip's memory as the card has it. Which bytes there are the newest is noted in gpu_memory.h.
  struct Area { Buffer buffer; uint32_t start = 0; };
  // A picture that belongs into it but has not been laid out in tiles yet
  struct Parked { Image image; aperture::Slice slice; retile::Kind kind; uint32_t at, bytes, rows, marks; };
  struct Lists { retile::Order order; uint32_t table = 0, pattern = 0; };
  struct Shader { latte::Translation from; VkShaderModule module = VK_NULL_HANDLE; uint64_t id = 0; };

  void* library_ = nullptr;
  PFN_vkGetInstanceProcAddr get_instance_ = nullptr;
  PFN_vkCreateInstance create_instance_ = nullptr;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkPhysicalDeviceLimits limits_{};
  VkPhysicalDeviceMemoryProperties memory_{};
  uint32_t family_ = 0;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkSwapchainKHR chain_ = VK_NULL_HANDLE;
  std::vector<VkImage> outs_;                    // the window's pictures
  std::vector<VkSemaphore> shown_;               // for each of them: ready to be shown
  uint32_t out_width_ = 0, out_height_ = 0, wanted_width_ = 0, wanted_height_ = 0;
  PresentLog log_;
  VkResult pretend_acquire_ = VK_SUCCESS, pretend_present_ = VK_SUCCESS;
  static constexpr uint32_t pass_start = 2 + 2 * 64, max_passes = 96;
  const bool profile_passes_ = std::getenv("S4_GPU_PASSES") != nullptr;
  const uint32_t times_each = pass_start + (profile_passes_ ? 2 * max_passes : 0);
  const bool profile_tiles_ = std::getenv("S4_FRAME_PHASES") != nullptr;
  unsigned long long tile_counts_[retile::KINDS]{};
  double tile_ms_[retile::KINDS]{};
  VkQueryPool clock_ = VK_NULL_HANDLE;           // when the card began and ended each batch, and each time it rearranged a picture
  uint64_t clock_mask_ = 0, card_end_ = 0, card_frame_ = 0;
  double card_frame_ms_ = 0;
  std::vector<float> card_times_;
  static constexpr uint32_t look_width = 320, look_height = 180, look_bytes = look_width * look_height * 4;
  Buffer looks_;                                 // small copies of screens, some for each batch
  Image small_, expanded_;
  std::vector<Look> seen_;
  std::array<Batch, 3> batches_;
  unsigned now_ = 0;                             // the batch being written
  VkCommandBuffer command_ = VK_NULL_HANDLE;
  // Graphics and compute bindings survive render pass changes independently.
  // Never carry either binding into the next command buffer.
  VkPipeline graphics_binding_ = VK_NULL_HANDLE, compute_binding_ = VK_NULL_HANDLE;
  void bind_pipeline(VkPipelineBindPoint point, VkPipeline pipeline) {
    auto& current = point == VK_PIPELINE_BIND_POINT_GRAPHICS ? graphics_binding_ : compute_binding_;
    if (current == pipeline) return;
    vkCmdBindPipeline(command_, point, pipeline);
    current = pipeline;
  }
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE, vertex_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  unsigned inverse_alpha_ = 0;
  unsigned coarse_ = 0;                          // for the shader being looked up: Translator::coarse
  bool assume_ = false, limits_offset_ = false, plain_lines_ = false;
  bool thick_[2]{};                              // points and lines wider than one pixel
  float size_ = 1;                               // of the points or lines of this draw
  enum { BY_PIXEL = -1, REFUSED = -2 };
  std::map<float, int> line_modes_;              // for each width in use the VkLineRasterizationModeEXT that is right, or one of these
  bool by_pixel_ = false;                        // the lines of this draw
  std::vector<float> pixels_;                    // and their pixels, see latte::Raster::pixels
  std::span<const float> part_;                  // those that are drawn now, if they are too many for one go
  std::string lines_text_;                       // the same for the report
  bool anisotropy_ = false, mirror_once_ = false, d24_ = false, streams_ = false, no_signed_ = false, all_signed_ = false;
  VkFormat wide_ = VK_FORMAT_UNDEFINED;          // the wider format for numbers with a sign
  std::string name_, text_;
  const char* fault_ = "";
  struct LastBlock { uint32_t address, bytes, there, offset; };
  LastBlock last_block_[2][16]{};
  Buffer ring_, back_;                           // back: pictures on their way from the card
  uint64_t ring_size_ = 0, segment_ = 0, used_ = 0, next_id_ = 1, frame_ = 1, draws_ = 0, heap_ = 0, texture_bytes_ = 0;
  uint32_t last_heap_ = 0;
  uint64_t serial_ = 0;
  bool streaming_ = false;                       // vertices were streamed since the last barrier
  struct { uint64_t batches, waits, back, back_bytes, sent, sent_bytes, looked, data, streams, copies, laid, taken, made, spared; double waited, back_time, moving, compiling, longest; uint64_t known, again; } count_{};
  bool fills_ = false;
  uint32_t fill_ = 0;
  bool tiles_ = false;                           // pictures can be rearranged on the card
  VkDescriptorSetLayout tile_sets_ = VK_NULL_HANDLE;
  VkPipelineLayout tile_layout_ = VK_NULL_HANDLE;
  std::array<VkPipeline, retile::KINDS> tile_programs_{};
  Buffer rows_, turned_, table_, snorm_;         // rows, temporary tiles, address lists and signed rounding table
  uint64_t table_used_ = 0, versions_ = 1, met_ = 0;
  std::vector<Area> areas_;
  std::map<std::array<uint32_t, 7>, Lists> lists_;
  std::vector<Image> spare_;                     // targets nobody has now
  std::vector<Parked> parked_;                   // no two in the same place
  uint64_t parked_for_ = 0;                      // whose memory they belong to
  uint32_t sets_used_ = 0;
  bool drawing_ = false, stale_ = false;          // stale: something was copied into a picture since rendering began
  std::array<VkImageView, 8> attached_{};
  Image* attached_depth_ = nullptr;
  bool attached_looks_ = false;
  // Every draw looks up some twenty things. What is in a table stays where it is.
  struct Same { size_t operator()(uint64_t key) const { return size_t(key); } };             // the keys are numbers one after another or good sums already
  template <typename T> using Table = std::unordered_map<uint64_t, T, Same>;
  Table<Image> targets_, textures_;
  Table<Known> known_;
  Table<Screen> screens_;
  Table<Shader> shaders_;
  Table<VkPipeline> pipelines_;
  Table<VkSampler> samplers_;
  VkPipelineCache compiled_ = VK_NULL_HANDLE;
  std::vector<uint32_t> indices_;
  std::vector<uint8_t> scratch_;
  std::vector<uint64_t> widened_;                // for a texture in a format that the card does not have
  std::bitset<65536> worked_out_;

  bool fail(const char* why) { fault_ = why; return false; }

  bool load(std::string& why) {
#ifdef _WIN32
    library_ = (void*)LoadLibraryA("vulkan-1.dll");
    if (library_) get_instance_ = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress((HMODULE)library_, "vkGetInstanceProcAddr");
#else
    for (const char* name : {"libvulkan.so.1", "libvulkan.so", "libvulkan.1.dylib", "libMoltenVK.dylib"}) if (!library_) library_ = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (library_) get_instance_ = (PFN_vkGetInstanceProcAddr)dlsym(library_, "vkGetInstanceProcAddr");
#endif
    if (get_instance_) create_instance_ = (PFN_vkCreateInstance)get_instance_(nullptr, "vkCreateInstance");
    if (!create_instance_) why = "Vulkan is not installed";
    return create_instance_ != nullptr;
  }
  bool usable(VkFormat f, VkFormatFeatureFlags what) const {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(physical_, f, &p);
    return (p.optimalTilingFeatures & what) == what;
  }
  void close() {
    if (device_) {
      vkDeviceWaitIdle(device_);
      if (clock_) vkDestroyQueryPool(device_, clock_, nullptr);
      for (auto& [id, i] : targets_) destroy(i);
      for (auto& [id, i] : textures_) destroy(i);
      for (auto& [id, s] : screens_) destroy(s.image);
      destroy(small_); destroy(expanded_);
      vkDestroyBuffer(device_, looks_.buffer, nullptr); vkFreeMemory(device_, looks_.memory, nullptr);
      for (auto& b : batches_) for (auto& i : b.retired) destroy(i);
      for (auto& b : batches_) for (auto& i : b.emptied) destroy(i);
      for (auto& i : spare_) destroy(i);
      for (auto& p : parked_) destroy(p.image);
      for (auto& a : areas_) destroy(a.buffer);
      for (auto* b : {&rows_, &turned_, &table_, &snorm_}) destroy(*b);
      for (auto p : tile_programs_) vkDestroyPipeline(device_, p, nullptr);
      vkDestroyPipelineLayout(device_, tile_layout_, nullptr); vkDestroyDescriptorSetLayout(device_, tile_sets_, nullptr);
      for (auto& [id, s] : shaders_) vkDestroyShaderModule(device_, s.module, nullptr);
      for (auto& [id, p] : pipelines_) vkDestroyPipeline(device_, p, nullptr);
      for (auto& [id, s] : samplers_) vkDestroySampler(device_, s, nullptr);
      for (auto* b : {&ring_, &back_}) { vkDestroyBuffer(device_, b->buffer, nullptr); vkFreeMemory(device_, b->memory, nullptr); }
      vkDestroyPipelineLayout(device_, layout_, nullptr); vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr); vkDestroyDescriptorSetLayout(device_, vertex_layout_, nullptr);
      for (auto& b : batches_) { vkDestroyDescriptorPool(device_, b.descriptors, nullptr); vkDestroyFence(device_, b.fence, nullptr); vkDestroyCommandPool(device_, b.commands, nullptr); }
      for (auto& b : batches_) vkDestroySemaphore(device_, b.arrived, nullptr);
      for (auto s : shown_) vkDestroySemaphore(device_, s, nullptr);
      if (chain_) vkDestroySwapchainKHR(device_, chain_, nullptr);
      if (compiled_) vkDestroyPipelineCache(device_, compiled_, nullptr);
      compiled_ = VK_NULL_HANDLE;
      vkDestroyDevice(device_, nullptr);
      device_ = VK_NULL_HANDLE;
    }
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    if (instance_ && vkDestroyInstance) vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;
  }

  // ---- memory and commands ----
  bool allocate(const VkMemoryRequirements& r, VkMemoryPropertyFlags must, VkMemoryPropertyFlags better, VkDeviceMemory& out) {
    for (const auto flags : {must | better, must}) for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
      if (!(r.memoryTypeBits >> i & 1) || (memory_.memoryTypes[i].propertyFlags & flags) != flags) continue;
      VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      a.allocationSize = r.size; a.memoryTypeIndex = i;
      if (vkAllocateMemory(device_, &a, nullptr, &out) == VK_SUCCESS) return true;
    }
    return fail("the graphics card is out of memory");
  }
  // here: this side can write to it or read it. Otherwise it is only the card's.
  bool make_buffer(Buffer& b, uint64_t size, VkBufferUsageFlags usage, bool here = true) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size; info.usage = usage;
    if (vkCreateBuffer(device_, &info, nullptr, &b.buffer)) return fail("the graphics card is out of memory");
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(device_, b.buffer, &r);
    b.size = size;
    if (!here) {
      if (!allocate(r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, b.memory) || vkBindBufferMemory(device_, b.buffer, b.memory, 0)) return false;
      if (fills_) { end_drawing(); barrier(); vkCmdFillBuffer(command_, b.buffer, 0, VK_WHOLE_SIZE, fill_); }
      return true;
    }
    return allocate(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, b.memory) &&
           !vkBindBufferMemory(device_, b.buffer, b.memory, 0) && !vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, (void**)&b.data);
  }
  bool begin(unsigned batch) {
    now_ = batch;
    command_ = batches_[now_].command;
    graphics_binding_ = compute_binding_ = VK_NULL_HANDLE;
    used_ = batches_[now_].begin; sets_used_ = 0;
    for (auto& stage : last_block_) for (auto& block : stage) block = {};
    batches_[now_].frame = frame_;
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(command_, &info)) return false;
    batches_[now_].moves = 0;
    batches_[now_].stream_begin = UINT32_MAX;
    batches_[now_].stream_end = 0;
    batches_[now_].pass_keys.clear();
    if (fills_) std::memset(ring_.data + batches_[now_].begin, int(fill_ & 255), segment_);
    if (clock_) { vkCmdResetQueryPool(command_, clock_, now_ * times_each, times_each); vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, clock_, now_ * times_each); }
    return true;
  }
  // Everything written before is finished and visible to everything after. Pictures always stay in the general layout.
  void barrier() {
    VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    m.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; m.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
    for (auto& [id, i] : targets_) i.drawn = false;
    stale_ = false; streaming_ = false;
  }
  void end_drawing() {
    if (!drawing_) return;
    vkCmdEndRendering(command_);
    drawing_ = false;
    if (pass_end_) {
      vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clock_, pass_end_);
      pass_end_ = 0;
    }
  }
  void destroy(Buffer& b) { vkDestroyBuffer(device_, b.buffer, nullptr); vkFreeMemory(device_, b.memory, nullptr); b = {}; }
  void retire(Buffer& b) { if (b.buffer) batches_[now_].emptied.push_back(b); b = {}; }
  void retire(Image& i) { texture_bytes_ -= i.bytes; i.bytes = 0; batches_[now_].retired.push_back(std::move(i)); i = {}; }   // the card may still be using it
  bool wait_for_batch(Batch& b) {
    const auto start = std::chrono::steady_clock::now();
    { const Phases::In timing(&phases, Phases::Waiting); if (vkWaitForFences(device_, 1, &b.fence, VK_TRUE, UINT64_MAX)) return fail("the graphics card stopped answering"); }
    count_.waited += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); ++count_.waits;
    return true;
  }
  bool finished(Batch& b) {
    if (!b.busy) return true;
    if (!wait_for_batch(b)) return false;
    vkResetFences(device_, 1, &b.fence);
    vkResetCommandPool(device_, b.commands, 0);
    vkResetDescriptorPool(device_, b.descriptors, 0);
    for (auto& i : b.retired) destroy(i);
    for (auto& i : b.emptied) destroy(i);
    b.retired.clear(); b.emptied.clear();
    uint64_t at[pass_start];
    const uint32_t first_time = uint32_t(&b - batches_.data()) * times_each;
    if (!b.pass_keys.empty()) {
      uint64_t ticks[2 * max_passes];
      if (vkGetQueryPoolResults(device_, clock_, first_time + pass_start, uint32_t(b.pass_keys.size()) * 2,
                                sizeof ticks, ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        for (size_t k = 0; k < b.pass_keys.size(); ++k) {
          auto& total = pass_times_[b.pass_keys[k]];
          ++total.count;
          total.ms += double((ticks[2*k+1] - ticks[2*k]) & clock_mask_) * limits_.timestampPeriod / 1e6;
        }
      }
    }
    // The fence has signalled. Batch and move timestamps occupy one
    // contiguous prefix. Skip unused slots and the separate pass range.
    const uint32_t used_queries = 2 + 2 * b.moves;
    if (clock_ && vkGetQueryPoolResults(device_, clock_, first_time, used_queries, sizeof at, at,
                                        sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
      for (uint32_t k = 0; k < b.moves; ++k) {
        const auto* t = at + 2 + 2 * k;
        if (const uint64_t took = (t[1] & clock_mask_) - (t[0] & clock_mask_); took < 1ull << 40) {
          const double seconds = double(took) * limits_.timestampPeriod / 1e9;
          count_.moving += seconds;
          if (profile_tiles_) { ++tile_counts_[b.kinds[k]]; tile_ms_[b.kinds[k]] += seconds * 1000; }
        }
      }
      if (b.frame != card_frame_) { if (card_frame_ && card_times_.size() < 1 << 20) card_times_.push_back((float)card_frame_ms_); card_frame_ = b.frame; card_frame_ms_ = 0; }
      at[0] &= clock_mask_; at[1] &= clock_mask_;
      const uint64_t from = std::max(at[0], card_end_);                // it may begin one before the last is done
      if (at[1] > from && at[1] - from < 1ull << 40) card_frame_ms_ += double(at[1] - from) * limits_.timestampPeriod / 1e6;
      card_end_ = at[1];
    }
    for (unsigned i = 0; i < b.watching; ++i) {
      std::vector<uint32_t> cells(look_width * look_height);
      std::memcpy(cells.data(), looks_.data + (size_t(&b - batches_.data()) * looks_each + i) * look_bytes, look_bytes);
      for (auto& v : cells) v = ppc::swapped(v);
      seen_.push_back(Look::of(b.tags[i], cells.data(), cells.size()));
    }
    b.watching = 0;
    b.busy = false;
    return true;
  }
  // Hands over what was collected. wait: until the card has done it, because its results are wanted here.
  bool flush(bool wait = false, VkSemaphore after = VK_NULL_HANDLE, VkSemaphore then = VK_NULL_HANDLE) {
    const Phases::In timing(&phases, Phases::Handing);
    end_drawing();
    barrier();
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1; info.pCommandBuffers = &command_;
    const VkPipelineStageFlags at = VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (after) { info.waitSemaphoreCount = 1; info.pWaitSemaphores = &after; info.pWaitDstStageMask = &at; }
    if (then) { info.signalSemaphoreCount = 1; info.pSignalSemaphores = &then; }
    if (clock_) vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clock_, now_ * times_each + 1);
    if (vkEndCommandBuffer(command_) || vkQueueSubmit(queue_, 1, &info, batches_[now_].fence)) return fail("the graphics card stopped answering");
    count_.data += used_ - batches_[now_].begin; ++count_.batches;
    batches_[now_].busy = true;
    if (wait) for (auto& b : batches_) if (!finished(b)) return false;
    const unsigned next = (now_ + 1) % batches_.size();
    return finished(batches_[next]) && (begin(next) || fail("the graphics card stopped answering"));
  }
  uint64_t limit() const { return batches_[now_].begin + segment_; }
  uint32_t place(const void* data, size_t bytes, size_t align = 4) {
    used_ = (used_ + align - 1) / align * align;
    const uint32_t at = (uint32_t)used_;
    std::memcpy(ring_.data + at, data, bytes);
    used_ += bytes;
    return at;
  }

  // ---- pictures ----
  void destroy(Image& i) {
    for (auto& [order, v] : i.views) vkDestroyImageView(device_, v, nullptr);
    vkDestroyImageView(device_, i.storage, nullptr);
    vkDestroyImageView(device_, i.srgb, nullptr); vkDestroyImageView(device_, i.sign, nullptr); vkDestroyImageView(device_, i.view, nullptr);
    vkDestroyImage(device_, i.image, nullptr); vkFreeMemory(device_, i.memory, nullptr);
    i = {};
  }
  // first: slices that the view leaves out at the start
  VkImageView view_of(const Image& i, VkFormat format, VkImageAspectFlags aspects, VkComponentMapping order = {}, uint32_t first = 0) {
    static constexpr VkImageViewType kinds[] = {VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D};
    VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    v.image = i.image; v.viewType = kinds[i.kind]; v.format = format; v.components = order; v.subresourceRange = {aspects, 0, i.levels, first, i.layers - first};
    VkImageView out = VK_NULL_HANDLE;
    vkCreateImageView(device_, &v, nullptr, &out);
    return out;
  }
  static VkFormat format_of(unsigned f) {
    switch (f) {
      case color::R8: return VK_FORMAT_R8_UNORM;
      case color::R16: return VK_FORMAT_R16_UNORM;
      case color::R16F: return VK_FORMAT_R16_SFLOAT;
      case color::RG8: return VK_FORMAT_R8G8_UNORM;
      case color::R32F: return VK_FORMAT_R32_SFLOAT;
      case color::RG16: return VK_FORMAT_R16G16_UNORM;
      case color::RG16F: return VK_FORMAT_R16G16_SFLOAT;
      case color::R11G11B10F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
      case color::RGB10A2: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      case color::RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
      case color::RG32F: return VK_FORMAT_R32G32_SFLOAT;
      case color::RGBA16: return VK_FORMAT_R16G16B16A16_UNORM;
      case color::RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
      case 0x31: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
      case 0x32: return VK_FORMAT_BC2_UNORM_BLOCK;
      case 0x33: return VK_FORMAT_BC3_UNORM_BLOCK;
      case 0x34: return VK_FORMAT_BC4_UNORM_BLOCK;
      case 0x35: return VK_FORMAT_BC5_UNORM_BLOCK;
      case color::RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
      default: return VK_FORMAT_UNDEFINED;
    }
  }
  static VkFormat signed_of(VkFormat f) {
    switch (f) {
      case VK_FORMAT_R8_UNORM: return VK_FORMAT_R8_SNORM;
      case VK_FORMAT_R8G8_UNORM: return VK_FORMAT_R8G8_SNORM;
      case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SNORM;
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
      case VK_FORMAT_R16_UNORM: return VK_FORMAT_R16_SNORM;
      case VK_FORMAT_R16G16_UNORM: return VK_FORMAT_R16G16_SNORM;
      case VK_FORMAT_R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_SNORM;
      case VK_FORMAT_BC4_UNORM_BLOCK: return VK_FORMAT_BC4_SNORM_BLOCK;
      case VK_FORMAT_BC5_UNORM_BLOCK: return VK_FORMAT_BC5_SNORM_BLOCK;
      default: return VK_FORMAT_UNDEFINED;
    }
  }
  // Whether the card can read or draw a format with signs as it is. What it asks: see `drawable`.
  bool signs(VkFormat f, bool draw) const {
    const VkFormat s = signed_of(f);
    // Ten bits with signs always get the stand-in for drawing: few cards have them, and llvmpipe loses their two bits of alpha
    if (draw && f == VK_FORMAT_A2B10G10R10_UNORM_PACK32) return false;
    return s && !no_signed_ && usable(s, draw ? drawable & ~(all_signed_ ? VkFormatFeatureFlags(VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) : 0u) : VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
  }
  unsigned wide() const { return wide_ == VK_FORMAT_R16G16B16A16_SNORM ? color::RGBA16 : color::RGBA16F; }
  // A pixel with signs in the wider format and back. The lowest code means -1 like the one above it. Where the wider format
  // has two codes for that too, a pixel nobody draws on keeps its bits. retile_spirv.h does the same on the card.
  uint64_t to_stand_in(unsigned format, uint64_t v) const {
    uint64_t w = color::pack(wide(), color::unpack(format, v, true), true);
    if (wide() == color::RGBA16 && format == color::RGB10A2) for (unsigned k = 0; k < 4; ++k) if ((v >> 10 * k & (k == 3 ? 3 : 1023)) == (k == 3 ? 2 : 512)) w = (w & ~(65535ull << 16 * k)) | 32768ull << 16 * k;
    return w;
  }
  uint64_t from_stand_in(unsigned format, uint64_t w) const {
    uint64_t v = color::pack(format, color::unpack(wide(), w, true), true);
    if (wide() == color::RGBA16 && format == color::RGB10A2) for (unsigned k = 0; k < 4; ++k) if ((w >> 16 * k & 65535) == 32768) v = (v & ~((k == 3 ? 3ull : 1023ull) << 10 * k)) | (k == 3 ? 2ull : 512ull) << 10 * k;
    return v;
  }
  VkFormat depth_format(unsigned kind) const {
    return kind == 1 ? VK_FORMAT_D16_UNORM : kind == 2 || kind == 4 || kind == 6 ? VK_FORMAT_D32_SFLOAT : kind == 3 && d24_ ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
  }
  static VkFormat srgb_of(VkFormat f) {
    switch (f) {
      case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
      case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
      case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK;
      case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK;
      default: return VK_FORMAT_UNDEFINED;
    }
  }
  bool make_image(Image& i, uint32_t width, uint32_t height, uint32_t levels, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspects, latte::Sampler::Kind kind = latte::Sampler::FLAT, uint32_t slices = 1) {
    const bool volume = kind == latte::Sampler::VOLUME;
    const uint32_t most = volume ? limits_.maxImageDimension3D : limits_.maxImageDimension2D, layers = volume ? 1 : slices, depth = volume ? slices : 1;
    if (width > most || height > most || depth > most || layers > limits_.maxImageArrayLayers) return fail("a picture too large for the graphics card");
    const VkFormat other = aspects == VK_IMAGE_ASPECT_COLOR_BIT ? srgb_of(format) : VK_FORMAT_UNDEFINED;
    const bool sign = aspects == VK_IMAGE_ASPECT_COLOR_BIT && signs(format, usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.flags = (other || sign ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0) | (kind == latte::Sampler::CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0);
    info.imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D; info.format = format; info.extent = {width, height, depth}; info.mipLevels = levels; info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT; info.tiling = VK_IMAGE_TILING_OPTIMAL; info.usage = usage; info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // Which other formats it is seen in. Without this list many cards keep the picture uncompressed.
    VkFormat seen[4]{format};
    uint32_t kinds = 1;
    if (other) seen[kinds++] = other;
    if (sign) seen[kinds++] = signed_of(format);
    // Round a wide blend target without copying its full contents out and back.
    VkImageFormatProperties limits{};
    const bool direct = wide_blend_ && format == VK_FORMAT_R16G16B16A16_SNORM &&
        kind == latte::Sampler::FLAT && levels == 1 && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) &&
        usable(VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) &&
        !vkGetPhysicalDeviceImageFormatProperties(physical_, format, info.imageType, info.tiling,
            usage | VK_IMAGE_USAGE_STORAGE_BIT, info.flags | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, &limits) &&
        width <= limits.maxExtent.width && height <= limits.maxExtent.height;
    if (direct) {
      info.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
      info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
      seen[kinds++] = VK_FORMAT_R16G16B16A16_UINT;
    }
    VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    list.viewFormatCount = kinds; list.pViewFormats = seen;
    if (kinds > 1) info.pNext = &list;
    if (volume)                                                        // compressed pictures in three dimensions are up to the card
      if (VkImageFormatProperties fits; vkGetPhysicalDeviceImageFormatProperties(physical_, format, info.imageType, info.tiling, usage, info.flags, &fits) || fits.maxMipLevels < levels)
        return fail("a texture in three dimensions with a format this graphics card cannot have there");
    if (vkCreateImage(device_, &info, nullptr, &i.image)) return fail("the graphics card is out of memory");
    ++count_.made; i.version = ++versions_;
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(device_, i.image, &r);
    if (!allocate(r, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, i.memory) || vkBindImageMemory(device_, i.image, i.memory, 0)) return fail("the graphics card is out of memory");
    i.format = format; i.aspects = aspects; i.width = width; i.height = height; i.levels = levels; i.layers = layers; i.depth = depth; i.kind = kind;
    // A view of a depth buffer for drawing has both parts, one for reading only the depth
    i.view = view_of(i, format, aspects);
    if (direct) {
      VkImageViewUsageCreateInfo storage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
      storage.usage = VK_IMAGE_USAGE_STORAGE_BIT;
      VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      v.pNext = &storage; v.image = i.image; v.viewType = VK_IMAGE_VIEW_TYPE_2D;
      v.format = VK_FORMAT_R16G16B16A16_UINT; v.subresourceRange = {aspects, 0, 1, 0, 1};
      if (vkCreateImageView(device_, &v, nullptr, &i.storage)) i.storage = VK_NULL_HANDLE;
    }
    if (other) i.srgb = view_of(i, other, aspects);
    if (sign) i.sign = view_of(i, signed_of(format), aspects);
    if (!i.view || (other && !i.srgb) || (sign && !i.sign)) return fail("the graphics card is out of memory");
    end_drawing();
    VkImageMemoryBarrier m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    m.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    m.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; m.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; m.image = i.image; m.subresourceRange = {aspects, 0, levels, 0, layers};
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &m);
    if (fills_) blot(i);
    return true;
  }
  // For S4_FILL: something nobody asked for in every pixel
  void blot(const Image& i) {
    end_drawing();
    barrier();
    const VkImageSubresourceRange all{i.aspects, 0, i.levels, 0, i.layers};
    const float v = float(fill_ & 255) / 255;
    if (i.aspects != VK_IMAGE_ASPECT_COLOR_BIT) {
      const VkClearDepthStencilValue z{v, fill_ & 255};
      vkCmdClearDepthStencilImage(command_, i.image, VK_IMAGE_LAYOUT_GENERAL, &z, 1, &all);
    } else if (i.format < VK_FORMAT_BC1_RGB_UNORM_BLOCK || i.format > VK_FORMAT_BC7_SRGB_BLOCK) {
      const VkClearColorValue c{{v, 1 - v, v, 1 - v}};
      vkCmdClearColorImage(command_, i.image, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &all);
    }
    stale_ = true;
  }
  // Rows of pixels or blocks into one level or aspect. The bytes go through the large buffer.
  uint8_t* into(size_t bytes, uint32_t& at) {
    used_ = (used_ + 15) & ~uint64_t(15);
    if (used_ + bytes > limit()) return nullptr;
    at = (uint32_t)used_;
    used_ += bytes;
    return ring_.data + at;
  }
  bool room(size_t bytes, const char* why = "a picture too large to send") { return bytes + 64 > segment_ ? fail(why) : used_ + bytes + 64 <= limit() || flush(); }
  void expand_screen(const Image& from, Image& to) {
    end_drawing();
    barrier();
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[1] = {int32_t(scaled(to.width)), int32_t(scaled(to.height)), 1};
    b.dstOffsets[1] = {int32_t(to.width), int32_t(to.height), 1};
    vkCmdBlitImage(command_, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    stale_ = true; ++count_.copies;
  }
  // Whole pictures from one image to another of the same format
  void between(Image& from, VkImageAspectFlags aspect, Image& to, uint32_t width, uint32_t height) {
    end_drawing();
    barrier();
    VkImageCopy c{};
    c.srcSubresource = c.dstSubresource = {aspect, 0, 0, 1}; c.extent = {width, height, 1};
    vkCmdCopyImage(command_, from.image, VK_IMAGE_LAYOUT_GENERAL, to.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    stale_ = true; ++count_.copies;
  }
  // The same between a depth buffer and a color picture with the same bytes: through the large buffer, all on the card
  bool through(Image& from, VkImageAspectFlags a, Image& to, VkImageAspectFlags b, uint32_t width, uint32_t height, unsigned each) {
    uint32_t at = 0;
    if (!room(size_t(width) * height * each) || !into(size_t(width) * height * each, at)) return fail("a picture too large to send");
    end_drawing();
    barrier();
    VkBufferImageCopy copy{};
    copy.bufferOffset = at; copy.imageSubresource = {a, 0, 0, 1}; copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(command_, from.image, VK_IMAGE_LAYOUT_GENERAL, ring_.buffer, 1, &copy);
    copy_in(to, at, 0, 0, b, width, height);
    ++count_.copies;
    return true;
  }
  static void slice_of(const Image& i, uint32_t slice, VkBufferImageCopy& c) {
    if (i.kind == latte::Sampler::VOLUME) c.imageOffset.z = int32_t(slice); else c.imageSubresource.baseArrayLayer = slice;
  }
  void copy_in(Image& i, uint32_t at, uint32_t row, uint32_t level, VkImageAspectFlags aspect, uint32_t width, uint32_t height, uint32_t slice = 0) {
    end_drawing();
    barrier();
    VkBufferImageCopy c{};
    c.bufferOffset = at; c.bufferRowLength = row; c.imageSubresource = {aspect, level, 0, 1}; c.imageExtent = {width, height, 1};
    slice_of(i, slice, c);
    vkCmdCopyBufferToImage(command_, ring_.buffer, i.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    stale_ = true;
  }
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
  // The renderer's current physical image, before shader interpretation,
  // display scaling or conversion from a wide signed stand-in.
  void trace_color(const char* kind, unsigned slot, const ColorSurface& c, Image& image,
                   uint32_t width, uint32_t height, uint64_t screen = 0) {
    if (!attachment_trace::out || attachment_trace::failed) return;
    const uint32_t ordinal = ++attachment_trace::event;
    const uint32_t each = image.stand_in ? 8u : color::bytes(c.s.format);
    if (!each || !width || !height || width > image.width || height > image.height ||
        width > UINT32_MAX / each || image.depth != 1 || image.layers != 1 ||
        !(image.aspects & VK_IMAGE_ASPECT_COLOR_BIT)) {
      attachment_trace::failed = true;
      return;
    }
    const uint32_t key[] = {c.s.address, c.s.pitch, c.s.rows, c.s.mode, c.s.swizzle, c.s.format};
    char identity[65]{}, values[65] = "-";
    if (!attachment_trace::digest(reinterpret_cast<const uint8_t*>(key), sizeof key, sizeof key, 1, identity)) {
      attachment_trace::failed = true;
      return;
    }
    if (!attachment_trace::select_one || attachment_trace::select_one == ordinal) {
      const auto* bytes = fetch(image, VK_IMAGE_ASPECT_COLOR_BIT, each);
      if (!attachment_trace::digest(bytes, size_t(image.width) * each, width * each, height, values)) {
        attachment_trace::failed = true;
        return;
      }
    }
    if (std::fprintf(attachment_trace::out, "E %u %s %u %u %u %u %u %u %u %u %u %llu %s %s\n",
          ordinal, kind, attachment_trace::draw, slot, c.s.format, unsigned(image.format), image.width, image.height,
          width, height, each, (unsigned long long)screen, identity, values) < 0) attachment_trace::failed = true;
  }
#endif
  const uint8_t* fetch(Image& i, VkImageAspectFlags aspect, unsigned each) {
    const uint64_t bytes = uint64_t(i.width) * i.height * each;
    if (!big_enough(back_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return nullptr;
    end_drawing();
    barrier();
    VkBufferImageCopy c{};
    c.imageSubresource = {aspect, 0, 0, 1}; c.imageExtent = {i.width, i.height, 1};
    vkCmdCopyImageToBuffer(command_, i.image, VK_IMAGE_LAYOUT_GENERAL, back_.buffer, 1, &c);
    ++count_.back; count_.back_bytes += bytes;
    const auto start = std::chrono::steady_clock::now();
    const double waited = count_.waited;
    const bool ok = flush(true);
    count_.back_time += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() - (count_.waited - waited);
    return ok ? back_.data : nullptr;
  }
  // ---- the card's copy of the chip's memory ----
  bool big_enough(Buffer& b, uint64_t bytes, VkBufferUsageFlags usage, bool here = true) {
    if (b.size >= bytes) return true;
    retire(b);
    return make_buffer(b, (bytes + 0xFFFFF) & ~0xFFFFFull, usage, here);
  }
  static constexpr VkBufferUsageFlags any_use = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  bool rows(uint64_t bytes) { return big_enough(rows_, bytes, any_use, false); }
  // Depth buffers that the card can arrange as the chip's memory has them
  static bool tiled(unsigned kind) { return kind == 1 || kind == 3 || kind == 6 || kind == 7; }
  // The stretch that has all of these bytes. Nothing uses a stretch across the end of another: they are put together.
  Area* area(uint32_t at, uint32_t bytes) {
    for (auto& a : areas_) if (at >= a.start && uint64_t(at) + bytes <= a.start + a.buffer.size) return &a;
    uint64_t from = at & ~0xFFFFFull, to = (uint64_t(at) + bytes + 0xFFFFF) & ~0xFFFFFull, all = 0;
    if (from >= 0xF4000000 && to <= 0xF6000000) { from = 0xF4000000; to = 0xF6000000; }       // the chip's own fast memory
    auto meets = [&](const Area& a) { return a.start < to && from < a.start + a.buffer.size; };
    for (bool more = true; std::exchange(more, false);) for (const auto& a : areas_) if (meets(a) && (a.start < from || a.start + a.buffer.size > to)) {
      from = std::min<uint64_t>(from, a.start); to = std::max(to, a.start + a.buffer.size); more = true;
    }
    for (const auto& a : areas_) if (!meets(a)) all += a.buffer.size;
    if (to - from > limits_.maxStorageBufferRange || all + (to - from) > 384ull << 20) return nullptr;
    Area made{{}, uint32_t(from)};
    if (!make_buffer(made.buffer, to - from, any_use, false)) return nullptr;
    end_drawing();
    barrier();
    std::erase_if(areas_, [&](Area& a) {
      if (!meets(a)) return false;
      const VkBufferCopy c{0, a.start - from, a.buffer.size};
      vkCmdCopyBuffer(command_, a.buffer.buffer, made.buffer.buffer, 1, &c);
      retire(a.buffer);
      return true;
    });
    areas_.push_back(made);
    return &areas_.back();
  }
  // Depth words start at zero. Stencil bytes, if present, follow them.
  static std::array<VkBufferImageCopy, 2> copy_regions(const Image& i, uint32_t marks) {
    std::array<VkBufferImageCopy, 2> parts{};
    const VkImageAspectFlags first = i.aspects & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    parts[0].imageSubresource = {first, 0, 0, 1};
    parts[1].imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
    parts[1].bufferOffset = marks;
    parts[0].imageExtent = parts[1].imageExtent = {i.width, i.height, 1};
    return parts;
  }
  void out_of(const Image& i, uint32_t marks = 0, bool compact = false) {
    end_drawing();
    barrier();
    auto parts = copy_regions(i, marks);
    if (compact) parts[0].imageExtent = {scaled(i.width), scaled(i.height), 1};
    vkCmdCopyImageToBuffer(command_, i.image, VK_IMAGE_LAYOUT_GENERAL, rows_.buffer, marks ? 2 : 1, parts.data());
  }
  // From the rows to tiles or back. place: where the tiles begin, in bytes. other: where the rows of stencil begin
  bool arrange(retile::Kind kind, const aperture::Slice& slice, uint32_t height, const Buffer& tiles, uint32_t place_at, uint32_t other = 0, VkImageView storage = VK_NULL_HANDLE) {
    const std::array<uint32_t, 7> key{slice.pitch, slice.rows, slice.bytes, slice.mode, slice.layer, slice.swizzle, slice.depth};
    auto it = lists_.find(key);
    if (it == lists_.end()) {
      Lists l;
      if (!l.order.make(slice)) return fail("a picture in tiles that the graphics card cannot follow");
      const size_t words = l.order.table.size() + l.order.pattern.size();
      if (!table_.buffer && !make_buffer(table_, 16u << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
      if (words * 4 > table_.size) return fail("a picture in tiles that the graphics card cannot follow");
      if (table_used_ + words * 4 > table_.size) {                     // start over once nothing on the way needs the old ones
        if (!flush(true)) return false;
        lists_.clear(); table_used_ = 0;
      }
      l.table = uint32_t(table_used_ / 4); l.pattern = l.table + uint32_t(l.order.table.size());
      std::memcpy(table_.data + l.table * size_t(4), l.order.table.data(), l.order.table.size() * 4);
      std::memcpy(table_.data + l.pattern * size_t(4), l.order.pattern.data(), l.order.pattern.size() * 4);
      table_used_ += words * 4;
      l.order.table = {}; l.order.pattern = {};
      it = lists_.emplace(key, std::move(l)).first;
    }
    auto& program = tile_programs_[kind];
    if (!program) {
      const auto code = retile::Writer::program(kind);
      if (check_shaders) write_down(code, "tiles" + std::to_string(kind));
      VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      m.codeSize = code.size() * 4; m.pCode = code.data();
      VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
      info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", nullptr};
      info.layout = tile_layout_;
      const bool ok = !vkCreateShaderModule(device_, &m, nullptr, &info.stage.module) && !vkCreateComputePipelines(device_, compiled_, 1, &info, nullptr, &program);
      vkDestroyShaderModule(device_, info.stage.module, nullptr);
      if (!ok) { program = VK_NULL_HANDLE; tiles_ = false; return fail("the graphics driver refused a program for tiles"); }
    }
    if (sets_used_ == sets && !flush()) return false;
    VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    a.descriptorPool = batches_[now_].descriptors; a.descriptorSetCount = 1; a.pSetLayouts = &tile_sets_;
    VkDescriptorSet set;
    if (vkAllocateDescriptorSets(device_, &a, &set)) return fail("too many draws in one go");
    ++sets_used_;
    const VkDescriptorBufferInfo buffers[] = {{rows_.buffer, 0, VK_WHOLE_SIZE}, {tiles.buffer, 0, VK_WHOLE_SIZE}, {table_.buffer, 0, VK_WHOLE_SIZE}};
    const VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, buffers, nullptr};
    vkUpdateDescriptorSets(device_, 1, &w, 0, nullptr);
    if (storage) {
      const VkDescriptorImageInfo target{VK_NULL_HANDLE, storage, VK_IMAGE_LAYOUT_GENERAL};
      const VkWriteDescriptorSet image{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &target, nullptr, nullptr};
      vkUpdateDescriptorSets(device_, 1, &image, 0, nullptr);
    }
    const auto& o = it->second.order;
    const bool small = storage && reduced(o.width, height);
    const auto width = small ? scaled(o.width) : o.width;
    if (small) height = scaled(height);
    const retile::Push push{0, place_at / 4, it->second.table, it->second.pattern, width, height, o.across, o.wide, o.tall, other / 4};
    end_drawing();
    barrier();
    auto& batch = batches_[now_];
    const uint32_t time = clock_ && batch.moves < 64 ? now_ * times_each + 2 + 2 * batch.moves++ : 0;
    if (time && profile_tiles_) batch.kinds[batch.moves - 1] = kind;
    if (time) vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, clock_, time);
    bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, program);
    vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_COMPUTE, tile_layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(command_, tile_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    vkCmdDispatch(command_, (width / retile::step(kind) + 7) / 8, (height + 7) / 8, 1);
    if (time) vkCmdWriteTimestamp(command_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, clock_, time + 1);
    return true;
  }
  // The rows into one level of a picture. row: pixels from one row to the next
  void rows_into(Image& i, VkImageAspectFlags aspect, uint32_t at, uint32_t row, uint32_t width, uint32_t height, uint32_t level = 0, uint32_t slice = 0) {
    end_drawing();
    barrier();
    VkBufferImageCopy c{};
    c.bufferOffset = at; c.bufferRowLength = row; c.imageSubresource = {aspect, level, 0, 1}; c.imageExtent = {width, height, 1};
    slice_of(i, slice, c);
    vkCmdCopyBufferToImage(command_, rows_.buffer, i.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    stale_ = true;
  }
  // The next surface of this shape takes a picture over. Making them is slow.
  void leave(Image& i) {
    i.used = frame_;
    if (spare_.size() < 48) spare_.push_back(std::move(i)); else retire(i);
    i = {};
  }
  bool put(uint64_t id, Parked p, bool going) {
    if (!chip) return false;
    if (parked_for_ != chip->id) { for (auto& old : parked_) leave(old.image); parked_.clear(); parked_for_ = chip->id; }
    // What is covered as a whole was for nothing. What is covered in part has to be there first.
    std::erase_if(parked_, [&](Parked& old) { if (old.at < p.at || uint64_t(old.at) + old.bytes > uint64_t(p.at) + p.bytes) return false; leave(old.image); ++count_.spared; return true; });
    if (!lay_out(p.at, p.bytes) || !area(p.at, p.bytes)) return false;
    auto* i = find(id);
    if (!going) return lay_out(p, *i);
    p.image = std::move(*i);
    targets_.erase(id);
    parked_.push_back(std::move(p));
    return true;
  }
  bool lay_out(const Parked& p, const Image& i) {
    Area* a = area(p.at, p.bytes);
    if (!a || !rows(p.rows)) return false;
    // Expand RGBA8 texels into guest pixels during the tile
    // conversion rather than reading untouched parts of the backing image.
    const bool expand = i.reduced_scene && i.format == VK_FORMAT_R8G8B8A8_UNORM && p.kind == retile::TO;
    out_of(i, p.marks, expand);
    const auto kind = divisor_ == 3 ? retile::TO_THIRD : retile::TO_EXPANDED;
    if (!arrange(expand ? kind : p.kind, p.slice, p.slice.rows, a->buffer, p.at - a->start, p.marks)) return false;
    ++count_.laid;
    return true;
  }
  // Whatever waits for this part of memory
  bool lay_out(uint32_t at, uint32_t bytes) {
    for (size_t k = 0; k < parked_.size();) {
      if (at >= uint64_t(parked_[k].at) + parked_[k].bytes || parked_[k].at >= uint64_t(at) + bytes) { ++k; continue; }
      Parked p = std::move(parked_[k]);
      parked_.erase(parked_.begin() + ptrdiff_t(k));
      // Nobody wants what has been written over since, by the game or by the processor's side of the chip
      const bool ok = !chip || chip->id != parked_for_ || !chip->owns(p.at, p.bytes) || lay_out(p, p.image);
      leave(p.image);
      if (!ok) return false;
    }
    return true;
  }
  // Makes sure that the card's copy of memory has all of this range, and says where.
  Area* there(uint32_t at, uint32_t bytes) {
    if (!lay_out(at, bytes)) return nullptr;
    Area* a = area(at, bytes);
    if (!a || !chip) return nullptr;
    const bool ok = chip->complete(at, bytes, [&](uint32_t from, const uint8_t* p, uint32_t n) {
      if (!room(n)) return false;
      const VkBufferCopy c{place(p, n), from - a->start, n};
      end_drawing();
      barrier();
      vkCmdCopyBuffer(command_, ring_.buffer, a->buffer.buffer, 1, &c);
      count_.sent_bytes += n;
      return true;
    });
    return ok ? a : nullptr;
  }
  // A surface as the chip's memory has it
  bool take(ColorSurface& c, Image& i) {
    Area* a = there(c.s.address, c.s.bytes());
    const unsigned each = i.stand_in ? 8 : color::bytes(c.s.format);
    if (!a || !rows(c.size() * each)) return false;
    const auto kind = !i.stand_in ? retile::FROM : wide_ == VK_FORMAT_R16G16B16A16_SNORM ? retile::FROM_TO_SNORM : retile::FROM_TO_HALF;
    if (!arrange(kind, c.s.slice(), c.s.rows, a->buffer, c.s.address - a->start)) return false;
    rows_into(i, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, i.width, i.height);
    ++count_.taken;
    return true;
  }
  bool take(DepthSurface& d, Image& i) {
    Area* a = there(d.address, d.bytes);
    const unsigned kind = d.pixels.kind;
    const aperture::Slice slice{d.pixels.width, d.pixels.height, latte::DepthTarget::bytes(kind), d.mode, 0, d.swizzle, 1, 0};
    const uint32_t n = d.pixels.width * d.pixels.height, marks = d.pixels.has_stencil() ? n * 4 : 0;
    if (!a || !rows(slice.size() + (marks ? n : 0))) return false;
    if (kind == 3 && d24_ && !(slice.pitch % 4)) {
      // Both aspects use one source word per texel. Keep their destinations
      // disjoint in the staging buffer, then copy both with one barrier.
      if (!arrange(retile::FROM_D24S8, slice, slice.rows, a->buffer, d.address - a->start, marks)) return false;
      barrier();
      const auto parts = copy_regions(i, marks);
      vkCmdCopyBufferToImage(command_, rows_.buffer, i.image, VK_IMAGE_LAYOUT_GENERAL, 2, parts.data());
      stale_ = true;
      ++count_.taken;
      return true;
    }
    if (!arrange(kind == 7 ? retile::FROM_FIRST_FLOAT : kind == 6 ? retile::FROM_DEPTH_FLOAT : kind == 3 && !d24_ ? retile::FROM_DEPTH_STENCIL_AS_FLOAT : retile::FROM, slice, slice.rows, a->buffer, d.address - a->start)) return false;
    if (marks && !arrange(kind == 7 ? retile::FROM_SECOND_STENCIL : retile::FROM_STENCIL, slice, slice.rows, a->buffer, d.address - a->start, marks)) return false;
    rows_into(i, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, i.width, i.height);
    if (marks) rows_into(i, VK_IMAGE_ASPECT_STENCIL_BIT, marks, 0, i.width, i.height);
    ++count_.taken;
    return true;
  }
  // From a picture to the one that stands in for it, or back
  bool turn(const ColorSurface& c, const Image& from, Image& to) {
    if (!tiles_ || c.s.format != color::RGB10A2 || !c.s.slice().valid() || !rows(c.size() * 8)) return false;
    const bool fixed = wide_ == VK_FORMAT_R16G16B16A16_SNORM;
    const bool rounding = fixed && from.stand_in && to.stand_in;
    if (rounding && !snorm_.buffer) {
      Buffer lookup{};
      if (!make_buffer(lookup, 65536 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) { destroy(lookup); return false; }
      for (uint32_t k = 0; k < 65536; ++k) {
        const auto word = retile::rounded_snorm(uint16_t(k));
        std::memcpy(lookup.data + k * 4, &word, 4);
      }
      snorm_ = lookup;
    }
    if (rounding && &from == &to && to.storage && c.s.pitch == to.width && c.s.rows == to.height) {
      if (!arrange(retile::ROUND_IMAGE, c.s.slice(), c.s.rows, snorm_, 0, 0, to.storage)) return false;
      stale_ = true;
      return true;
    }
    if (!rounding && !big_enough(turned_, c.s.bytes(), any_use, false)) return false;
    out_of(from);
    if (rounding) {
      if (!arrange(retile::ROUND_SNORM, c.s.slice(), c.s.rows, snorm_, 0)) return false;
    } else if (!arrange(!from.stand_in ? retile::TO : fixed ? retile::TO_FROM_SNORM : retile::TO_FROM_HALF, c.s.slice(), c.s.rows, turned_, 0) ||
        !arrange(!to.stand_in ? retile::FROM : fixed ? retile::FROM_TO_SNORM : retile::FROM_TO_HALF, c.s.slice(), c.s.rows, turned_, 0)) return false;
    rows_into(to, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, to.width, to.height);
    ++count_.copies;
    return true;
  }
  // The blend equation of a target looks at the alpha that is there: factors 6, 7 and 10
  static bool reads_alpha(uint32_t w) {
    for (unsigned at : {0u, 8u, 16u, 24u}) if (const unsigned f = w >> at & 31; f == 6 || f == 7 || f == 10) return true;
    return w >> 29 & 1 ? w >> 24 & 31 : w >> 8 & 31;                   // the alpha itself, unless it is multiplied by zero
  }
  // Rounds a stand-in to what the real format holds
  bool smooth(ColorSurface& c, Image& i) {
    i.rough = false;
    if (turn(c, i, i)) { i.version = ++versions_; return true; }
    if (!read(c)) return false;                                        // our pixels are the real format
    c.card.newer = false; c.card.stale = true;
    return target(c, true);
  }
  // A target that nobody has now, or a new one
  bool target_image(Image& i, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspects) {
    for (auto it = spare_.begin(); it != spare_.end(); ++it) if (it->width == width && it->height == height && it->format == format && it->aspects == aspects) {
      i = std::move(*it);
      spare_.erase(it);
      i.version = ++versions_; i.serial = 0; i.reduced_scene = i.drawn = i.rough = false;
      if (fills_) blot(i);
      return true;
    }
    return make_image(i, width, height, 1, format, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspects);
  }
  Image* find(uint64_t id) { const auto it = targets_.find(id); return it == targets_.end() ? nullptr : &it->second; }
  // sign: this use needs numbers with a sign. Then a card that cannot draw them so gets a wider picture that stands in.
  // fresh: everything in it is about to be replaced, so nothing has to be sent.
  Image* target(ColorSurface& c, bool sign, bool fresh = false) {
    const bool stand_in = sign && !signs(format_of(c.s.format), true);
    // Only ten bits with signs come out of memory in the wider format. Others come as they are and change below.
    if (stand_in && c.card.waiting && !fresh && c.s.format != color::RGB10A2) {
      if (Image* plain = target(c, false)) plain->serial = 0; else return nullptr;
    }
    auto* i = find(c.card.id);
    if (i && i->stand_in != stand_in) {                                // from one to the other through our pixels
      if (i->serial == serial_) { fail("one surface with and without a sign in the same draw"); return nullptr; }
      const uint64_t old = c.card.id;
      if (c.card.newer && !fresh) {
        const uint64_t id = next_id_++;
        Image& other = targets_[id];
        if (!target_image(other, c.s.pitch, c.s.rows, stand_in ? wide_ : format_of(c.s.format), VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) { targets_.erase(id); return nullptr; }
        other.stand_in = stand_in;
        if (turn(c, *i, other)) c.card.id = id;
        else { drop(id); if (!read(c)) return nullptr; }
      }
      if (c.card.id == old) c.card = {.waiting = c.card.waiting};
      drop(old);
      i = find(c.card.id);
    }
    if (!i) {
      const VkFormat format = stand_in ? wide_ : format_of(c.s.format);
      if (!usable(format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) { fail("color format this graphics card cannot draw to"); return nullptr; }
      c.card.id = next_id_++; c.card.stale = true;
      i = &targets_[c.card.id];
      if (!target_image(*i, c.s.pitch, c.s.rows, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return nullptr;
      i->stand_in = stand_in;
    }
    if (fresh) c.card.stale = c.card.waiting = false;
    if (c.card.waiting) {
      if (!take(c, *i)) { fail("a picture did not come out of the graphics card's memory"); return nullptr; }
      c.card.waiting = c.card.stale = false; c.card.newer = true;
      i->version = ++versions_;
    }
    if (c.card.stale && !c.card.newer && c.pixels.empty()) {           // nobody has drawn on it yet
      const VkClearColorValue zero{};
      const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      end_drawing();
      barrier();
      vkCmdClearColorImage(command_, i->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
      stale_ = true; i->rough = false; i->version = ++versions_;
      c.card.stale = false; c.card.newer = true;
    }
    if (c.card.stale && !c.card.newer) {
      if (c.pixels.size() != c.size()) c.pixels.assign(c.size(), 0);
      const unsigned each = stand_in ? 8 : color::bytes(c.s.format);
      uint32_t at = 0;
      if (!room(c.pixels.size() * each)) return nullptr;
      auto* p = into(c.pixels.size() * each, at);
      if (stand_in) for (size_t k = 0; k < c.pixels.size(); ++k) { const uint64_t v = to_stand_in(c.s.format, c.pixels[k]); std::memcpy(p + k * 8, &v, 8); }
      else pack_color_upload(p, c.pixels.data(), c.pixels.size(), each);
      copy_in(*i, at, 0, 0, VK_IMAGE_ASPECT_COLOR_BIT, i->width, i->height);
      // A screen reused after a reduced scene now holds the full movie.
      if (c.movie) i->reduced_scene = false;
      i->rough = false;
      ++count_.sent; count_.sent_bytes += c.pixels.size() * each;
      c.card.stale = false; i->version = ++versions_;
    }
    i->serial = serial_;
    return i;
  }
  Image* target(DepthSurface& d, bool fresh = false) {
    auto& from = d.pixels;
    auto* i = find(d.card.id);
    if (!fresh && !d.card.waiting && !(i && d.card.newer) && from.depth.size() != size_t(from.width) * from.height) { fail("no matching depth target"); return nullptr; }
    const bool stencil = from.has_stencil();
    if (!i) {
      const VkFormat format = depth_format(from.kind);
      d.card.id = next_id_++; d.card.stale = true;
      i = &targets_[d.card.id];
      if (!target_image(*i, from.width, from.height, format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (can_sample(d) ? VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT) : 0u),
                      VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u))) return nullptr;
    }
    if (fresh) d.card.stale = d.card.waiting = false;
    if (d.card.waiting) {
      if (!take(d, *i)) { fail("a depth buffer did not come out of the graphics card's memory"); return nullptr; }
      d.card.waiting = d.card.stale = false; d.card.newer = true;
      i->version = ++versions_;
    }
    if (d.card.stale && !d.card.newer) {
      const size_t n = from.depth.size(), each = from.kind == 1 ? 2 : 4;
      uint32_t at = 0, marks = 0;
      if (!room(n * each + n + 64)) return nullptr;
      auto* p = into(n * each, at);
      for (size_t k = 0; k < n; ++k) {
        uint32_t v = from.depth[k];
        if (from.kind == 2 || (from.kind == 3 && !d24_)) v = std::bit_cast<uint32_t>(float(v / 16777215.0));
        else if (from.kind == 4 || from.kind == 5) v = std::bit_cast<uint32_t>(color::widen_depth(v));
        std::memcpy(p + k * each, &v, each);
      }
      copy_in(*i, at, 0, 0, VK_IMAGE_ASPECT_DEPTH_BIT, i->width, i->height);
      if (stencil && !from.stencil.empty()) { std::memcpy(into(n, marks), from.stencil.data(), n); copy_in(*i, marks, 0, 0, VK_IMAGE_ASPECT_STENCIL_BIT, i->width, i->height); }
      ++count_.sent; count_.sent_bytes += n * each;
      d.card.stale = false; i->version = ++versions_;
    }
    return i;
  }

  bool texture(const DrawPacket& packet, unsigned stage, const latte::Translation::Use& use, const CardDraw& to, VkDescriptorImageInfo& out, Image*& drawn) {
    const bool compared = use.compared;
    latte::Sampler s;
    s.later = true;                                                    // the bytes only when they are needed
    const auto& words = packet.bindings.stages[stage].textures[use.image];
    if (!s.prepare(packet.bindings.stages[stage], use.image, use.sampler, *to.textures, to.memory)) return fail(s.fault);
    if (s.needs_screen(use.screen)) return fail("a level from the screen in a vertex program");
    if (const char* why = beyond(s)) return fail(why);
    if (use.four && s.exchanged()) { s.channels_ = {0, 1, 2, 3}; approximate = true; }      // FETCH4 takes the channels as they are stored
    const auto& top = s.levels_[0];
    // What the picture on the card has to be. Formats it does not have become wider ones.
    VkFormat format = format_of(s.format_);
    bool wider = false;
    if (compared) {
      if (s.format_ != color::R32F && s.format_ != color::R16 && s.format_ != color::D24S8 && s.format_ != color::D32FS8) return fail("depth comparison with this format");
      wider = s.format_ == color::D24S8 || s.format_ == color::D32FS8;
      format = s.format_ == color::R16 ? VK_FORMAT_D16_UNORM : VK_FORMAT_D32_SFLOAT;
    } else if (s.format_ == color::D24S8 || s.format_ == color::D32FS8) { wider = true; format = VK_FORMAT_R32_SFLOAT; }
    else if (!format) { wider = true; format = VK_FORMAT_R16G16B16A16_UNORM; }
    else if (s.sign_ && !signs(format, false)) { wider = true; format = wide_; }
    const VkImageAspectFlags aspect = compared ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    Image* image = nullptr;
    bool wide_sign = wider;                                            // its plain view already has the sign
    if (s.count_ == 1 && top.id > to.surfaces->size()) {
      // The depth buffer itself. Its picture has the padding of its rows, so it only fits when there is none.
      auto& d = (*to.depths)[top.id - to.surfaces->size() - 1];
      Image* from = target(d);
      if (!from) return false;
      if (!from->reduced_scene && from->width == top.width && from->height == top.height) { image = from; drawn = from; }
      else if (!crop(shape_of(d), from->format, from->aspects, top.width, top.height, [&]() -> Image* { return target(d); }, 0, image)) return false;
    } else if (s.count_ == 1 && top.id) {
      auto& c = (*to.surfaces)[top.id - 1];
      if (!target(c, s.sign_)) return false;
      Image* from = find(c.card.id);
      if (from->rough && !smooth(c, *from)) return false;
      wide_sign = from->stand_in;
      auto again = [&]() -> Image* { return target(c, s.sign_); };
      if (compared) {
        if (wider) return fail("depth comparison with this format");
        if (!crop(shape_of(c), format, VK_IMAGE_ASPECT_DEPTH_BIT, top.width, top.height, again, color::bytes(c.s.format), image)) return false;
      } else if (!from->reduced_scene && c.s.pitch == top.width && c.s.rows == top.height) { image = from; drawn = from; }
      else if (!crop(shape_of(c), from->format, VK_IMAGE_ASPECT_COLOR_BIT, top.width, top.height, again, 0, image)) return false;
    } else {
      // The first of several mipmaps may be a surface. expose() in scanout.h has put it in memory with the others.
      if (!upload_texture(s, words, to.memory, format, wider, aspect, image)) return false;
    }
    image->used = frame_;
    out.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    out.sampler = sampler_of(s, compared);
    const bool sign = s.sign_ && !wide_sign, deep = image->aspects & VK_IMAGE_ASPECT_DEPTH_BIT;
    const uint32_t order = (compared ? 5u << 2 | 4u << 5 | 4u << 8 | 4u << 11 : s.channels_[0] << 2 | s.channels_[1] << 5 | s.channels_[2] << 8 | s.channels_[3] << 11) | (s.srgb_ ? 1u : sign ? 2u : 0u), left_out = s.kind_ == latte::Sampler::STACK ? s.first_ - top.from : 0;
    auto& view = image->views[order | left_out << 14];
    if (!view) {
      static constexpr VkComponentSwizzle names[] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
      // Channels that the format does not have. The picture may have them, when it has another format or is a depth buffer.
      auto name = [&](unsigned k) { const unsigned c = s.channels_[k]; return names[c < 4 && c >= color::parts(s.format_) ? (c == 3 ? 5 : 4) : c]; };
      const VkComponentMapping as_is{};
      view = view_of(*image, s.srgb_ ? srgb_of(image->format) : sign ? signed_of(image->format) : image->format, deep ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                     compared ? as_is : VkComponentMapping{name(0), name(1), name(2), name(3)}, left_out);
    }
    out.imageView = view;
    return (view && out.sampler) || fail("the graphics card is out of memory");
  }
  // Filters between slices that Vulkan cannot say. The shader takes the middle of a slice where only those in it are mixed.
  static const char* beyond(const latte::Sampler& s) {
    if (s.kind_ != latte::Sampler::VOLUME || !s.between_ || (s.mag_ == s.min_ && s.between_ == 1 + s.mag_)) return nullptr;
    return s.between_ == 1 && s.mag_ && s.min_ && s.count_ == 1 ? nullptr : "a filter between slices unlike the one within them";
  }
  static uint64_t shape_of(const ColorSurface& c) { return mix(8, &c.s, sizeof c.s); }
  static uint64_t shape_of(const DepthSurface& d) { const uint32_t s[] = {d.address, d.size, d.mode, d.pixels.kind}; return mix(9, s, sizeof s); }
  // The visible part of a surface as a picture of its own, made again only when the surface changed. through: bytes of a
  // pixel when the copy has another kind of format.
  template <typename F> bool crop(uint64_t id, VkFormat format, VkImageAspectFlags aspects, uint32_t width, uint32_t height, F surface, unsigned through_bytes, Image*& image) {
    if (divisor_ > 1) {
      auto* source = surface();
      if (!source) return false;
      if (source->reduced_scene) { width = scaled(width); height = scaled(height); }
    }
    const uint64_t size[] = {id, width, height, uint64_t(format)};
    image = &textures_[mix(1, size, sizeof size)];
    if (!image->image) {
      if (!make_image(*image, width, height, 1, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspects)) return false;
      image->bytes = size_t(width) * height * 4; texture_bytes_ += image->bytes;
    }
    Image* from = surface();
    if (!from) return false;
    if (image->copied == from->version) return true;
    if (through_bytes) {
      if (!room(size_t(width) * height * through_bytes) || !(from = surface()) || !through(*from, VK_IMAGE_ASPECT_COLOR_BIT, *image, VK_IMAGE_ASPECT_DEPTH_BIT, width, height, through_bytes)) return false;
    } else between(*from, aspects, *image, width, height);
    image->copied = from->version;
    return true;
  }
  // A texture whose bytes are in the card's copy of memory, because a surface was there. done: it was one.
  bool texture_there(const latte::Sampler& s, uint64_t name, VkFormat format, bool wider, VkImageAspectFlags aspect, Image*& image, bool& done) {
    done = false;
    if (!tiles_ || !chip) return true;
    if (const auto it = textures_.find(mix(7, &name, sizeof name)); it != textures_.end() && it->second.image && it->second.checked_in == chip->id && it->second.checked == chip->changes()) {
      image = &it->second;
      return done = true;
    }
    const uint32_t levels = std::min<uint32_t>(s.count_, (uint32_t)std::bit_width(std::max(s.levels_[0].width, s.levels_[0].height)));
    auto whole = [&](unsigned m) { return (uint32_t(s.levels_[m].whole()) + GpuMemory::piece - 1) & ~(GpuMemory::piece - 1); };
    bool any = false;
    for (unsigned m = 0; m < levels; ++m) any |= chip->owns(s.levels_[m].at, whole(m));
    if (!any) return true;
    retile::Kind kind = retile::FROM;
    unsigned each = s.levels_[0].slice.bytes;                          // of a pixel or a block in the rows
    const char* not_here = nullptr;
    if (wider) {
      if (s.format_ == color::D24S8 && !s.packed_) kind = retile::FROM_DEPTH_STENCIL_AS_FLOAT;
      else if (s.format_ == color::D32FS8) { kind = retile::FROM_FIRST_FLOAT; each = 4; }
      else if (s.format_ == color::RGB10A2 && s.sign_) { kind = wide_ == VK_FORMAT_R16G16B16A16_SNORM ? retile::FROM_TO_SNORM : retile::FROM_TO_HALF; each = 8; }
      else not_here = other_form(s.format_);
    } else if (format == VK_FORMAT_D32_SFLOAT) kind = retile::FROM_DEPTH_FLOAT;
    for (unsigned m = 0; m < levels; ++m) if (!GpuMemory::ownable(s.levels_[m].at, whole(m)) || s.levels_[m].slice.pitch * s.levels_[m].slice.bytes % 4 || s.levels_[m].slice.thickness() != 1 || !area(s.levels_[m].at, whole(m))) not_here = "a texture between two pieces of memory";
    for (unsigned m = 0; m < levels; ++m) if (s.levels_[m].slice.thickness() != 1) not_here = "a texture with thick tiles";
    if (not_here) { chip->reason = not_here; return true; }
    done = true;
    uint64_t now = 0;
    for (unsigned m = 0; m < levels; ++m) now = now * 0x9E3779B97F4A7C15ull + chip->stamp(s.levels_[m].at, whole(m));
    auto& t = textures_[mix(7, &name, sizeof name)];
    image = &t;
    const uint32_t width = s.levels_[0].width, height = s.levels_[0].height;
    if (t.image && t.copied == now) { t.checked = chip->changes(); t.checked_in = chip->id; return true; }
    if (!usable(format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return fail("texture format this graphics card cannot read");
    if (!t.image) {
      if (!make_image(t, width, height, levels, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspect, s.kind_, s.levels_[0].planes)) return false;
      for (unsigned m = 0; m < levels; ++m) t.bytes += whole(m);
      texture_bytes_ += t.bytes;
    }
    const unsigned block = surface::compressed(s.format_) ? 4 : 1;
    for (unsigned m = 0; m < levels; ++m) {
      const auto& l = s.levels_[m];
      Area* a = there(l.at, whole(m));
      if (!a || !rows(uint64_t(l.slice.pitch) * l.slice.rows * each)) return fail("texture bytes not available");
      for (unsigned face = 0; face < l.planes; ++face) {
        auto slice = l.slice;
        slice.layer = l.from + face;
        if (!arrange(kind, slice, (l.height + block - 1) / block, a->buffer, l.at - a->start + face * uint32_t(l.slice.size()))) return false;
        rows_into(t, aspect, 0, l.slice.pitch * block, std::max(width >> m, 1u), std::max(height >> m, 1u), m, face);
      }
    }
    ++count_.taken;
    t.copied = now; t.checked = chip->changes(); t.checked_in = chip->id;
    return true;
  }
  // Names a texture form that arrange() does not know, for the report. The text outlives everybody who has it.
  static const char* other_form(unsigned format) {
    static const auto names = [] {
      std::array<std::array<char, 40>, 64> t{};
      for (unsigned i = 0; i < 64; ++i) std::snprintf(t[i].data(), t[i].size(), "a texture of format %u", i);
      return t;
    }();
    return names[format & 63].data();
  }
  bool upload_texture(latte::Sampler& s, const std::array<uint32_t, 7>& words, const GpuMemory* memory, VkFormat format, bool wider, VkImageAspectFlags aspect, Image*& image) {
    // Its registers say where it is and how it is laid out. The sum of its bytes says which picture that is.
    const uint32_t how[] = {uint32_t(format), wider, aspect};
    if (chip && chip->id != met_) {                                    // another renderer: what was known is about the memory of the last one
      for (auto& [key, k] : known_) k.sure = false;
      met_ = chip->id;
    }
    const uint64_t name = mix(mix(mix(2, words.data(), sizeof words), how, sizeof how), &s.count_, sizeof s.count_);
    bool done = false;
    if (!texture_there(s, name, format, wider, aspect, image, done)) return false;
    if (done) return true;
    const Phases::In timing(&phases, Phases::Looking);
    struct Quiet { VulkanDraw& v; ~Quiet() { if (v.chip) v.chip->reason = nullptr; } } quiet{*this};
    auto& known = known_[name];
    known.used = frame_;
    // A single 256-byte tile fits entirely in part zero. The other 15
    // checks read nothing, and a guest store can happen between two draws
    // without an invalidate or a swap. Check that tile on every reuse.
    const bool one_tile = known.count == 1 && known.bytes[0] <= 256;
    if (known.sure && (one_tile || known.frame != frame_)) {
      const unsigned which = one_tile ? 0 : frame_ & 15;
      uint64_t part = which;
      for (unsigned m = 0; m < s.count_; ++m) {
        if (!s.fetch(m, memory)) return fail(s.fault);
        part = part_of(part, s.levels_[m].bytes, known.bytes[m], which);
        count_.looked += one_tile ? known.bytes[m] : known.bytes[m] / 16;
      }
      known.sure = part == known.parts[which];
      known.frame = frame_;
    }
    uint64_t gone = 0;
    if (!known.sure) {
      uint64_t key = mix(mix(3, how, sizeof how), &s.sign_, 1);
      for (unsigned i = 0; i < 16; ++i) known.parts[i] = i;
      list(known, false);
      known.count = s.count_;
      for (unsigned m = 0; m < s.count_; ++m) {
        auto& l = s.levels_[m];
        const uint32_t bytes = uint32_t(l.whole());
        if (!s.fetch(m, memory)) return fail(s.fault);
        const uint32_t shape[] = {l.width, l.height, l.slice.pitch, l.slice.rows, l.slice.mode, l.slice.swizzle, l.slice.depth, s.format_, s.packed_, uint32_t(s.kind_), l.from, l.planes};
        key = mix(key, shape, sizeof shape);
        // Visit full textures in linear address order. Each accumulator
        // still sees exactly the same pieces in the same order as part_of.
        for (uint64_t at = 0; at < bytes; at += 256) {
          auto& h = known.parts[(at >> 8) & 15];
          h = (h ^ mix(at, l.bytes + at, std::min<uint64_t>(256, bytes - at))) * 0x9E3779B97F4A7C15ull;
          h ^= h >> 32;
        }
        known.at[m] = l.at; known.bytes[m] = bytes;
        count_.looked += bytes;
      }
      key = mix(key, known.parts.data(), sizeof known.parts);
      if (known.key && known.key != key) {                             // `gone` is what it was four changes ago
        for (auto& k : known.before) if (k == key) k = 0;
        gone = known.before.back();
        std::copy_backward(known.before.begin(), known.before.end() - 1, known.before.end());
        known.before.front() = known.key;
      }
      known.key = key; known.frame = frame_; known.sure = true;
      list(known, true);
    }
    auto& t = textures_[known.key];
    image = &t;
    if (t.image) return true;
    phases.enter(Phases::Sending);
    size_t total = 0;
    const bool blocks = surface::compressed(s.format_) && !wider;
    const unsigned out_bytes = !wider ? 0 : format == VK_FORMAT_R32_SFLOAT || format == VK_FORMAT_D32_SFLOAT ? 4 : 8;
    for (unsigned m = 0; m < s.count_; ++m) {
      const auto& l = s.levels_[m];
      if (!l.bytes && !s.fetch(m, memory)) return fail(s.fault);
      total += ((wider ? size_t(l.width) * l.height * out_bytes : size_t(l.slice.size())) + 16) * l.planes;
    }
    const uint32_t width = s.levels_[0].width, height = s.levels_[0].height;
    if (!usable(format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) return fail("texture format this graphics card cannot read");
    // The number of levels must fit the size. The game may name more than that; the rest repeat the smallest.
    const uint32_t levels = std::min<uint32_t>(s.count_, (uint32_t)std::bit_width(std::max(width, height)));
    if (!room(total)) return false;
    // A game that writes a texture in every frame would leave hundreds of old ones here, and making them is slow. The one
    // from four changes ago takes the new bytes, unless somebody still used it.
    if (const auto old = gone ? textures_.find(gone) : textures_.end(); old != textures_.end() && old->second.image && old->second.used + 2 < frame_ && old->second.format == format && old->second.aspects == aspect && old->second.levels == levels &&
        old->second.width == width && old->second.height == height && old->second.kind == s.kind_ && std::max(old->second.layers, old->second.depth) == std::max(s.levels_[0].planes, 1u)) {
      texture_bytes_ -= old->second.bytes;
      t = std::move(old->second);
      textures_.erase(old);
      t.version = ++versions_; ++count_.again;
    } else if (!make_image(t, width, height, levels, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspect, s.kind_, s.levels_[0].planes)) return false;
    t.bytes = total; texture_bytes_ += total;
    ++count_.sent; count_.sent_bytes += total;
    for (unsigned m = 0; m < levels; ++m) for (unsigned face = 0; face < s.levels_[m].planes; ++face) {
      const auto& l = s.levels_[m];
      const unsigned block = blocks ? 4 : 1, columns = (l.width + block - 1) / block, rows = (l.height + block - 1) / block, each = wider ? out_bytes : l.slice.bytes;
      uint32_t at = 0;
      auto* p = into(size_t(columns) * rows * each, at);
      if (!p) return fail("a picture too large to send");
      if (wider) {
        auto widen = [&](unsigned x, unsigned y, uint64_t& w) {
          std::array<float, 4> v;
          if (!s.raw(m, face, x, y, v)) return false;
          if (each == 4) w = std::bit_cast<uint32_t>(aspect == VK_IMAGE_ASPECT_DEPTH_BIT ? std::clamp(v[0], 0.f, 1.f) : v[0]);
          else w = s.sign_ ? color::pack(wide(), v, true) : color::pack(color::RGBA16, v);
          return true;
        };
        // What two bytes or one become only depends on them, and is slow to work out
        const bool few = l.slice.bytes <= 2 && !surface::compressed(s.format_) && !l.owned;
        const auto layout = s.plane(l, face);
        if (few && !m && !face) { widened_.resize(65536); worked_out_.reset(); }
        for (unsigned y = 0; y < rows; ++y) for (unsigned x = 0; x < columns; ++x) {
          uint64_t w = 0;
          if (const uint32_t from = few ? layout.offset(x, y) : 0; few && uint64_t(from) + l.slice.bytes <= l.slice.size() * l.slice.thickness()) {
            uint16_t texel = 0;
            std::memcpy(&texel, l.bytes + s.start_ + from, l.slice.bytes);
            if (!worked_out_[texel]) { if (!widen(x, y, widened_[texel])) return fail("texture layout"); worked_out_.set(texel); }
            w = widened_[texel];
          } else if (!widen(x, y, w)) return fail("texture layout");
          std::memcpy(p + (size_t(y) * columns + x) * each, &w, each);
        }
      } else {
        const auto layout = s.plane(l, face);
        const auto* bytes = l.bytes + s.start_;
        auto copy = [&]<size_t N>(std::integral_constant<size_t, N>) { layout.blocks(columns, rows, [&](size_t n, uint32_t at) { std::memcpy(p + n * N, bytes + at, N); }); };
        if (l.slice.mode < 2) for (unsigned y = 0; y < rows; ++y) std::memcpy(p + size_t(y) * columns * each, bytes + layout.offset(0, y), size_t(columns) * each);
        else if (each == 1) copy(std::integral_constant<size_t, 1>()); else if (each == 2) copy(std::integral_constant<size_t, 2>()); else if (each == 4) copy(std::integral_constant<size_t, 4>());
        else if (each == 8) copy(std::integral_constant<size_t, 8>()); else copy(std::integral_constant<size_t, 16>());
      }
      copy_in(t, at, 0, m, aspect, std::max(width >> m, 1u), std::max(height >> m, 1u), face);
    }
    return true;
  }
  VkSampler sampler_of(const latte::Sampler& s, bool compared) {
    const uint32_t ratio = s.approximate && anisotropy_ ? 1u << std::min(s.ratio_, 4u) : 0;
    const uint32_t key[] = {s.wrap_x_, s.wrap_y_, s.wrap_z_, s.border_, s.mag_, s.min_, s.mips_, compared ? 1 + s.compare_ : 0, std::bit_cast<uint32_t>(s.lowest_), std::bit_cast<uint32_t>(s.highest_), std::bit_cast<uint32_t>(s.bias_), s.count_, ratio};
    auto& out = samplers_[mix(3, key, sizeof key)];
    if (out) return out;
    static constexpr VkSamplerAddressMode wraps[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
                                                     VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    if ((s.wrap_x_ == 3 || s.wrap_y_ == 3 || s.wrap_z_ == 3) && !mirror_once_) { fail("texture edge mode this graphics card lacks"); return VK_NULL_HANDLE; }
    VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    i.magFilter = s.mag_ ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; i.minFilter = s.min_ ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    i.mipmapMode = s.mips_ == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    i.addressModeU = wraps[s.wrap_x_]; i.addressModeV = wraps[s.wrap_y_]; i.addressModeW = wraps[s.wrap_z_];
    i.mipLodBias = std::clamp(s.bias_, -limits_.maxSamplerLodBias, limits_.maxSamplerLodBias);
    i.anisotropyEnable = ratio > 1; i.maxAnisotropy = std::min(float(ratio), limits_.maxSamplerAnisotropy);
    i.compareEnable = compared; i.compareOp = VkCompareOp(s.compare_);
    i.minLod = s.mips_ ? s.lowest_ : std::min(s.lowest_, .25f); i.maxLod = s.mips_ ? std::max(s.lowest_, s.highest_) : std::min(std::max(s.lowest_, s.highest_), .25f);
    i.borderColor = s.border_ == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : s.border_ == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    if (vkCreateSampler(device_, &i, nullptr, &out)) fail("the graphics card is out of memory");
    return out;
  }

  // ---- shaders and pipelines ----
  static uint32_t word(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return ppc::swapped(v); }
  bool link(const DrawPacket& packet, latte::PixelInputs& to) {
    const auto& s = packet.draw.shaders;
    const auto *v = ppc::span(s[0].descriptor, 0x134, false), *p = ppc::span(s[1].descriptor, 0xE8, false);
    if (!v || !p) return fail("invalid shader descriptor");
    to.count = word(p + 0x10);
    const unsigned outputs = word(v + 0x0C);
    if (to.count > to.parameter.size() || outputs > 10 || (word(p + 0x08) & 0x78100) || (word(p + 0x0C) & 0x1000101)) return fail("unsupported pixel input configuration");
    for (unsigned i = 0; i < to.count; ++i) {
      const uint32_t input = word(p + 0x14 + i * 4);
      if (input & ~0x1FFFu) return fail("unsupported interpolation mode");
      to.how[i] = input >> 10 & 1 ? 1 : input >> 12 & 1 ? 2 : 0;
      if (to.how[i] == 1 && !Primitives::flat(packet.draw.shape)) return fail("flat color of four corners or more");
      bool matched = false;
      for (unsigned j = 0; j < std::min(16u, outputs * 4) && !matched; ++j)
        if ((input & 255) == (word(v + 0x10 + (j / 4) * 4) >> ((j & 3) * 8) & 255)) { to.parameter[i] = uint8_t(j); matched = true; }
      if (!matched) return fail("unmatched pixel semantic");
    }
    return true;
  }
  // strides: the vertex program that only streams, with these bytes for each vertex in the four buffers
  const Shader* shader(const DrawPacket& packet, unsigned stage, const latte::PixelInputs& inputs, unsigned wanted, unsigned alpha, const std::array<uint32_t, 4>* strides = nullptr) {
    const auto& program = packet.draw.shaders[stage].program;
    const auto* bytes = ppc::span(program.address, program.bytes, false);
    if (!bytes) { fail("unmapped shader program"); return nullptr; }
    uint64_t key = mix(mix(4 + stage, bytes, program.bytes), &inputs, sizeof inputs);
    const bool half = packet.bindings.clip >> 19 & 1;
    if (const auto* d = ppc::span(packet.bindings.stages[stage].descriptor, 4, false)) key = mix(key, d, 4);      // how many registers it has
    if (const auto* d = ppc::span(packet.bindings.stages[stage].descriptor + (stage ? 0xC8 : 0xF4), 8, false))            // and the turns of its loops
      if (const uint32_t loops = word(d); loops && loops <= 32) if (const auto* all = ppc::span(word(d + 4), loops * 8, false)) key = mix(key, all, loops * 8);
    if (strides) key = mix(key, strides->data(), sizeof *strides);
    uint64_t kinds = 5;                                                // the instructions depend on the kind of a texture and on its filter
    {
      const auto& s = packet.draw.shaders[stage];
      const auto& bound = packet.bindings.stages[stage];
      for (uint32_t i = 0; i < s.sampler_count && i < DrawPacket::sampler_slots; ++i)
        if (const auto* p = ppc::span(s.samplers + i * 12 + 8, 4, false)) if (const uint32_t slot = word(p); slot < DrawPacket::sampler_slots) {
          const auto& t = bound.textures[slot];
          kinds = kinds * 0x9E3779B97F4A7C15ull + (t[0] & 7);
          if (latte::Sampler::kind_of(t) == latte::Sampler::VOLUME) for (unsigned f = 0; f < DrawPacket::sampler_slots; ++f) kinds = kinds * 3 + latte::Sampler::one_slice(bound.samplers[f]);
          if (latte::Sampler::kind_of(t) == latte::Sampler::STACK) kinds = kinds * 3 + (!(t[5] >> 4 & 0x1FFF) && (t[5] >> 17 & 0x1FFF) == (t[1] >> 13 & 0x1FFF));
        }
    }
    const auto coverage = latte::Translator::coverage(packet.bindings.alpha_to_mask, fixed_coverage_);
    if (stage) {
      const char* why;
      const uint32_t more[] = {wanted, alpha, uint32_t(coverage), uint32_t(kinds), uint32_t(kinds >> 32), latte::sets_depth(packet, why), why != nullptr, coarse_, inverse_alpha_};
      key = mix(key, more, sizeof more);
    }
    else {
      const auto* d = ppc::span(packet.bindings.stages[0].descriptor, 0x134, false);
      if (!d) { fail("unmapped vertex shader descriptor"); return nullptr; }
      const uint8_t how[] = {half, uint8_t(packet.draw.unbound && assume_), uint8_t(packet.draw.shape == POINTS)};
      key = mix(mix(mix(mix(key, &kinds, sizeof kinds), d + 0x40, 0x84), d + 0x38, 4), how, sizeof how);
      for (const auto& a : packet.draw.inputs) if (a.bytes) { key = mix(key, &a, sizeof a); key = mix(key, &packet.bindings.buffers[a.slot].stride, 4); }
    }
    auto& s = shaders_[key];
    if (!s.id) {
      s.id = next_id_++;
      latte::Translator t(packet, stage);
      t.assume = assume_; t.coarse = coarse_; t.inverse_alpha = inverse_alpha_; t.points = !stage && !strides && packet.draw.shape == POINTS;
      if (strides) s.from = t.stream(*strides);
      else if (stage) s.from = t.pixel(inputs, wanted, alpha, coverage);
      else { t.join(inputs); s.from = t.vertex(half); }
      compile(s);
    }
    if (s.from.fault) { fail(s.from.fault); return nullptr; }
    return &s;
  }
  void compile(Shader& s) {
    if (s.from.fault) return;
    if (check_shaders) write_down(s.from.code, std::to_string(s.id));
    VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    m.codeSize = s.from.code.size() * 4; m.pCode = s.from.code.data();
    if (vkCreateShaderModule(device_, &m, nullptr, &s.module)) s.from.fault = "the graphics driver refused a shader";
  }
  // The vertex program for corners that the processor made, with so many inputs of the pixel program
  const Shader* ready_corners(unsigned inputs) {
    auto& s = shaders_[mix(7, &inputs, sizeof inputs)];
    if (!s.id) { s.id = next_id_++; s.from = latte::Translator({}, 0).ready(inputs); compile(s); }
    if (s.from.fault) { fail(s.from.fault); return nullptr; }
    return &s;
  }
  // For tests: S4_SHADER_DUMP names a folder that gets every translated shader.
  static void write_down(const std::vector<uint32_t>& code, const std::string& name) {
    const char* folder = std::getenv("S4_SHADER_DUMP");
    if (!folder) return;
    if (FILE* f = std::fopen((std::string(folder) + "/" + name + ".spv").c_str(), "wb")) { std::fwrite(code.data(), 4, code.size(), f); std::fclose(f); }
  }
  static VkBlendFactor factor(unsigned f) {
    static constexpr VkBlendFactor all[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
    if (f <= 10) return all[f];
    return f == 13 ? VK_BLEND_FACTOR_CONSTANT_COLOR : f == 14 ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR : f == 19 ? VK_BLEND_FACTOR_CONSTANT_ALPHA : f == 20 ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_MAX_ENUM;
  }
  // hide: sides that this pass leaves out, besides those the game does not want
  VkPipeline make_pipeline(const DrawPacket& packet, const Shader& vertex, const Shader& pixel, const CardDraw& to, const std::array<Image*, 8>& color, const Image* depth, uint32_t hide) {
    const auto& b = packet.bindings;
    struct Key {
      uint64_t vertex, pixel;
      uint32_t formats[8], depth, control, polygon, clamp, coverage, blend[8], masks, offset, corners, width;
    } key;
    std::memset(static_cast<void*>(&key), 0, sizeof key);
    key.vertex = vertex.id; key.pixel = pixel.id;
    for (unsigned i = 0; i < 8; ++i) if (color[i]) {
      key.formats[i] = to.srgb[i] ? srgb_of(color[i]->format) : to.sign[i] && !color[i]->stand_in ? signed_of(color[i]->format) : color[i]->format;
      if (b.color_control >> (8 + i) & 1) {
        const uint32_t w = b.blend[i];
        key.blend[i] = w >> 29 & 1 ? w | 1u << 31 : (w & 0xFFFF) | (w & 0xFFFF) << 16 | 1u << 31;
        for (unsigned at : {0u, 16u}) {
          const unsigned src = key.blend[i] >> at & 31, how = key.blend[i] >> (at + 5) & 7, dst = key.blend[i] >> (at + 8) & 31;
          if (how > 4 || factor(src) == VK_BLEND_FACTOR_MAX_ENUM || factor(dst) == VK_BLEND_FACTOR_MAX_ENUM) { fail("unsupported blend equation"); return VK_NULL_HANDLE; }
          if ((how == 2 || how == 3) && (src != 1 || dst != 1)) { fail("minimum or maximum blend with factors"); return VK_NULL_HANDLE; }
          if ((src >= 13 || dst >= 13) && !b.blend_color_set) { fail("blend color never set"); return VK_NULL_HANDLE; }
        }
      }
    }
    if (b.depth_control & 1 && !b.stencil_masks_set) { fail("stencil masks never set"); return VK_NULL_HANDLE; }
    // CB_SHADER_MASK: a target that the program has no color for keeps what it has
    key.masks = b.channel_masks;
    for (unsigned i = 0; i < 8; ++i) if (!(pixel.from.exported >> i & 1)) key.masks &= ~(15u << 4 * i);
    key.corners = by_pixel_ ? 3 : Primitives::corners(packet.draw.shape);   // lines have no back, and those triangles show their front
    if (key.corners == 3 && !by_pixel_) { key.offset = b.polygon >> 11 & 3 ? 1 : 0; key.polygon = (b.polygon & 7) | hide; }
    if (key.corners == 2) key.width = std::bit_cast<uint32_t>(size_);
    if (!by_pixel_ && (b.clip >> 26 & 1) != (b.clip >> 27 & 1)) { fail("only one depth limit switched off"); return VK_NULL_HANDLE; }
    key.coverage = b.alpha_to_mask && !fixed_coverage_;
    key.clamp = by_pixel_ || (b.clip >> 26 & 1);
    if (depth) { key.depth = depth->format; key.control = b.depth_control; }
    auto& out = pipelines_[mix(5, &key, sizeof key)];
    if (out) return out;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex.module, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, pixel.module, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = key.corners == 1 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : key.corners == 2 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    view.viewportCount = view.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.depthClampEnable = key.clamp; raster.lineWidth = key.corners == 2 ? size_ : 1; raster.depthBiasEnable = key.offset;
    raster.cullMode = (key.polygon & 1 ? VK_CULL_MODE_FRONT_BIT : 0u) | (key.polygon & 2 ? VK_CULL_MODE_BACK_BIT : 0u);
    raster.frontFace = key.polygon & 4 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPipelineRasterizationLineStateCreateInfoEXT lines{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
    if (key.corners == 2) lines.lineRasterizationMode = VkLineRasterizationModeEXT(line_modes_[size_]);
    if (lines.lineRasterizationMode) raster.pNext = &lines;           // the default one also exists without the extension
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.alphaToCoverageEnable = key.coverage;
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo tests{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    const uint32_t c = key.control;
    static constexpr VkStencilOp ops[] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
    auto side = [&](unsigned at) { VkStencilOpState s{}; s.compareOp = VkCompareOp(c >> at & 7); s.failOp = ops[c >> (at + 3) & 7]; s.passOp = ops[c >> (at + 6) & 7]; s.depthFailOp = ops[c >> (at + 9) & 7]; return s; };
    tests.depthTestEnable = c >> 1 & 1; tests.depthWriteEnable = (c & 6) == 6; tests.depthCompareOp = VkCompareOp(c >> 4 & 7);
    tests.stencilTestEnable = c & 1; tests.front = side(8); tests.back = side(c >> 7 & 1 ? 20 : 8);
    VkPipelineColorBlendAttachmentState blends[8]{};
    VkFormat formats[8]{};
    uint32_t count = 0;
    for (unsigned i = 0; i < 8; ++i) if (color[i]) {
      static constexpr VkBlendOp how[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_REVERSE_SUBTRACT};
      const uint32_t w = key.blend[i];
      formats[i] = VkFormat(key.formats[i]);
      blends[i].blendEnable = w >> 31;
      blends[i].srcColorBlendFactor = factor(w & 31); blends[i].colorBlendOp = how[w >> 5 & 7]; blends[i].dstColorBlendFactor = factor(w >> 8 & 31);
      blends[i].srcAlphaBlendFactor = factor(w >> 16 & 31); blends[i].alphaBlendOp = how[w >> 21 & 7]; blends[i].dstAlphaBlendFactor = factor(w >> 24 & 31);
      blends[i].colorWriteMask = key.masks >> (4 * i) & 15;
      if (w >> 31 && !all_signed_ && !usable(formats[i], VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) { fail("blending this format on this graphics card"); return VK_NULL_HANDLE; }
      count = i + 1;
    }
    VkPipelineColorBlendStateCreateInfo merge{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    merge.attachmentCount = count; merge.pAttachments = blends;
    const VkDynamicState changing[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_DEPTH_BIAS};
    VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamics.dynamicStateCount = (uint32_t)std::size(changing); dynamics.pDynamicStates = changing;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = count; rendering.pColorAttachmentFormats = formats;
    if (depth) { rendering.depthAttachmentFormat = depth->format; if (depth->aspects & VK_IMAGE_ASPECT_STENCIL_BIT) rendering.stencilAttachmentFormat = depth->format; }
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    info.stageCount = 2; info.pStages = stages; info.pVertexInputState = &input; info.pInputAssemblyState = &assembly; info.pViewportState = &view; info.pRasterizationState = &raster;
    info.pMultisampleState = &samples; info.pDepthStencilState = &tests; info.pColorBlendState = &merge; info.pDynamicState = &dynamics; info.layout = layout_;
    // Whether it was in what use_compiled got, and how long it took: the usual reason for one slow frame
    VkPipelineCreationFeedback told{}, each[2]{};
    VkPipelineCreationFeedbackCreateInfo tell{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, &rendering, &told, 2, each};
    info.pNext = &tell;
    const auto start = std::chrono::steady_clock::now();
    const VkResult made = vkCreateGraphicsPipelines(device_, compiled_, 1, &info, nullptr, &out);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    count_.compiling += took; count_.longest = std::max(count_.longest, took);
    count_.known += (told.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT) && (told.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT);
    if (made) { out = VK_NULL_HANDLE; fail("the graphics driver refused a pipeline"); }
    return out;
  }
  // The large buffer, except for the set of a vertex program's textures, and so many textures
  bool describe(const VkDescriptorSetLayout& how, unsigned textures, const VkDescriptorImageInfo* views, VkDescriptorSet& set) {
    VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    a.descriptorPool = batches_[now_].descriptors; a.descriptorSetCount = 1; a.pSetLayouts = &how;
    if (vkAllocateDescriptorSets(device_, &a, &set)) return fail("too many draws in one go");
    ++sets_used_;
    const VkDescriptorBufferInfo ring{ring_.buffer, 0, ring_size_};
    std::array<VkWriteDescriptorSet, 1 + latte::Translation::most_uses> w;
    uint32_t n = 0;
    if (how == set_layout_) w[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ring, nullptr};
    for (unsigned i = 0; i < textures; ++i) w[n++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, i + 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &views[i], nullptr, nullptr};
    vkUpdateDescriptorSets(device_, n, w.data(), 0, nullptr);
    return true;
  }

  // ---- one draw's data ----
  bool list_corners(const DrawPacket& packet, unsigned each, uint32_t& direct_count) {
    const auto& d = packet.draw;
    const auto& b = packet.bindings;
    const unsigned group = Primitives::group(d.shape);
    if (d.count < Primitives::least(d.shape) || (group && d.count % group) || d.count > 4194304) return fail("invalid or oversized primitive batch");
    const unsigned width = d.index_format & 1 ? 4 : 2;
    const uint8_t* p = nullptr;
    if (d.indexed && !(p = ppc::span(d.indices, d.count * width, false))) return fail("unmapped index");
    if (group == each) {                                               // the list as it is
      if (!d.indexed) { direct_count = d.count; return true; }
      indices_.resize(d.count);
      const bool turned = d.index_format > 1;
      if (width == 4 ? turned ? take_list<uint32_t, true>(packet, p) : take_list<uint32_t, false>(packet, p) : turned ? take_list<uint16_t, true>(packet, p) : take_list<uint16_t, false>(packet, p)) return fail("restart inside primitive list");
      return true;
    }
    indices_.resize(size_t(d.count) * 3 + 2);                        // no shape makes more
    uint32_t* out = indices_.data();
    const bool turned = d.index_format > 1;                            // the game's own byte order
    auto index_at = [&](uint32_t i) -> uint32_t {
      if (width == 4) { uint32_t v; std::memcpy(&v, p + size_t(i) * 4, 4); return turned ? ppc::swapped(v) : v; }
      const uint8_t* q = p + size_t(i) * 2;
      return turned ? q[0] << 8 | q[1] : q[1] << 8 | q[0];
    };
    Primitives shape(d.shape);
    auto put = [&](uint32_t i, uint32_t j, uint32_t k) {
      out[0] = i;
      if (each > 1) out[1] = j;
      if (each > 2) out[2] = k;
      out += each;
      return true;
    };
    for (uint32_t i = 0; i < d.count; ++i) {
      uint32_t id = d.first + i;
      if (d.indexed) {
        const uint32_t index = index_at(i);
        if (packet.restarts(index)) {
          if (group) return fail("restart inside primitive list");
          shape.end(put);
          continue;
        }
        id = index + d.first;
      }
      shape.add(id, put);
    }
    shape.end(put);
    indices_.resize(size_t(out - indices_.data()));
    return true;
  }
  // Indices as they are, many at once. True: there is a restart among them.
  template <typename T, bool Swap> bool take_list(const DrawPacket& packet, const uint8_t* p) {
    uint32_t* out = indices_.data();
    const uint32_t n = packet.draw.count, first = packet.draw.first, one = packet.bindings.restart;
    const bool either = packet.bindings.restart_set, other = either && packet.draw.short_restart;
    uint32_t found = 0;
    for (uint32_t i = 0; i < n; ++i) {
      T v;
      std::memcpy(&v, p + size_t(i) * sizeof(T), sizeof(T));
      if constexpr (Swap) v = ppc::swapped(v);
      const uint32_t index = v;
      found |= uint32_t(either & (index == one)) | uint32_t(other & (index == 0xFFFF));
      out[i] = index + first;
    }
    return found;
  }
  // How much of a uniform block a shader can reach
  // What it needs and what is there
  static uint32_t block_bytes(const DrawPacket::Buffer& b, const latte::Translation& s, unsigned i) { return std::max(s.indexed[i] ? std::min(b.bytes & ~3u, 65536u) : 0u, s.block_words[i] * 4); }
  static uint32_t block_there(const DrawPacket::Buffer& b, const latte::Translation& s, unsigned i) { return std::min(b.bytes & ~3u, block_bytes(b, s, i)); }
  // A draw uses the same aligned byte ranges for synchronization, ring
  // reservation and upload. Do not reserve the entire guest allocation.
  struct VertexSpan { uint64_t from, to; };
  using VertexSpans = std::array<VertexSpan, 16>;
  size_t need(const DrawPacket& packet, const Shader& vertex, const Shader* pixel, const VertexSpans& spans) const {
    size_t n = latte::TABLE_WORDS * 4 + indices_.size() * 4 + 256;
    for (const Shader* s : {&vertex, pixel}) if (s && s->from.end_register)
      n += (s->from.end_register - s->from.first_register) * 4;
    for (unsigned i = 0; i < 16; ++i) {
      if (vertex.from.buffers[i]) n += spans[i].to - spans[i].from + 16;
      if (vertex.from.blocks[i]) n += block_bytes(packet.bindings.stages[0].blocks[i], vertex.from, i) + 32;
      if (pixel && pixel->from.blocks[i]) n += block_bytes(packet.bindings.stages[1].blocks[i], pixel->from, i) + 32;
    }
    return n;
  }
  // Where the last vertex of a buffer ends. It may be past the end of the buffer.
  static uint64_t end_of(const DrawPacket& packet, const DrawPacket::Attribute& a) {
    return uint64_t(a.divisor ? (packet.draw.instances - 1) / a.divisor : packet.draw.max_vertex) * packet.bindings.buffers[a.slot].stride + a.offset + a.bytes;
  }
  // ---- lines ----
  // Draws the known lines on a black square and gives back which pixels they got. It is part of the batch being written, like
  // any picture that is wanted back. The driver may refuse a mode: then there are none.
  bool trace(const std::vector<lines::Line>& all, float width, VkLineRasterizationModeEXT mode, std::vector<bool>& got) {
    constexpr uint32_t side = lines::SIDE;
    got.assign(size_t(side) * side, false);
    VkPipelineShaderStageCreateInfo stage[2]{};
    bool ok = true;
    for (unsigned i = 0; i < 2; ++i) {
      const auto code = i ? lines::Writer::white() : lines::Writer::places(all, side);
      if (check_shaders) write_down(code, i ? "lines_white" : "lines_places");
      VkShaderModuleCreateInfo m{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      m.codeSize = code.size() * 4; m.pCode = code.data();
      stage[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, VK_NULL_HANDLE, "main", nullptr};
      ok = ok && !vkCreateShaderModule(device_, &m, nullptr, &stage[i].module);
    }
    const VkViewport square{0, 0, float(side), float(side), 0, 1};
    const VkRect2D whole{{0, 0}, {side, side}};
    const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    const VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_FALSE};
    const VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &square, 1, &whole};
    const VkPipelineRasterizationLineStateCreateInfoEXT how{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT, nullptr, mode};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, mode ? &how : nullptr};
    raster.lineWidth = width;
    const VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, nullptr, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState all_of_it{};
    all_of_it.colorWriteMask = 15;
    const VkPipelineColorBlendStateCreateInfo merge{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_LOGIC_OP_CLEAR, 1, &all_of_it};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1; rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    info.stageCount = 2; info.pStages = stage; info.pVertexInputState = &input; info.pInputAssemblyState = &assembly; info.pViewportState = &view; info.pRasterizationState = &raster;
    info.pMultisampleState = &samples; info.pColorBlendState = &merge; info.layout = layout_;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (ok && vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline)) pipeline = VK_NULL_HANDLE;
    for (const auto& s : stage) vkDestroyShaderModule(device_, s.module, nullptr);
    if (!pipeline) return true;
    Image picture;
    const uint8_t* p = nullptr;
    if (make_image(picture, side, side, 1, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) {
      end_drawing();
      barrier();
      VkRenderingAttachmentInfo at{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      at.imageView = picture.view; at.imageLayout = VK_IMAGE_LAYOUT_GENERAL; at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
      r.renderArea = whole; r.layerCount = 1; r.colorAttachmentCount = 1; r.pColorAttachments = &at;
      vkCmdBeginRendering(command_, &r);
      bind_pipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vkCmdDraw(command_, uint32_t(all.size() * 2), 1, 0, 0);
      vkCmdEndRendering(command_);
      p = fetch(picture, VK_IMAGE_ASPECT_COLOR_BIT, 4);                // and waits, so nothing uses the pipeline afterwards
    }
    if (graphics_binding_ == pipeline) graphics_binding_ = VK_NULL_HANDLE;
    vkDestroyPipeline(device_, pipeline, nullptr);
    for (size_t i = 0; p && i < got.size(); ++i) got[i] = p[4 * i];
    retire(picture);
    return p;
  }
  // How lines of this width are drawn here. Cards and even versions of a driver differ in the ends of a line, so the card
  // draws some whose pixels are known, once for each width and never in a game without lines. When no mode of its own gives
  // them the console's pixels, or it has no lines of this width, each pixel is drawn by itself: see latte::Raster::pixels.
  bool line_mode(float width, int& mode) {
    if (const auto it = line_modes_.find(width); it != line_modes_.end()) { mode = it->second; return true; }
    const auto all = lines::known();
    const auto want = lines::picture(all, width, lines::SIDE);
    const float* range = limits_.lineWidthRange;
    const bool has = width == 1 || (thick_[1] && width >= range[0] && width <= range[1]);
    // For tests: S4_LINES names the only mode that seems right, bresenham or default. With exact none does, and with none
    // lines are refused.
    const char* only = check_shaders ? std::getenv("S4_LINES") : nullptr;
    if (only && !*only) only = nullptr;
    mode = only && !std::strcmp(only, "none") ? REFUSED : BY_PIXEL;
    const char* name = nullptr;
    for (const auto& [setting, called, way] : {std::tuple{"bresenham", "Bresenham mode", VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT}, std::tuple{"default", "default mode", VK_LINE_RASTERIZATION_MODE_DEFAULT_EXT}}) {
      if (!has || (way && !plain_lines_) || (only && std::strcmp(only, setting))) continue;
      std::vector<bool> got;
      if (!trace(all, width, way, got)) return false;
      if (got == want) mode = way; else if (!only) continue;           // a setting cannot make it right
      name = called;
      break;
    }
    line_modes_[width] = mode;
    char text[160];
    std::snprintf(text, sizeof text, "\nLINES %g wide: %s%s", width, name ? name : mode == REFUSED ? "refused" : "pixel by pixel",
                  mode >= 0 ? "" : name ? " (only as a setting: pixel by pixel)" : only ? ", as a setting says" : has ? ", this card gives them other pixels than the console" : ", this card has none of this width");
    lines_text_ += text;
    return true;
  }
  // Points and lines have a width instead of sides.
  // Rectangles by three corners go the processor's way too, since the card has none. So does what a card has no offset for.
  bool wide_enough(const DrawPacket& packet, unsigned corners, const DepthSurface* depth) {
    size_ = 1;
    float height = 1;
    by_pixel_ = Primitives::upright(packet.draw.shape) && ((moves(packet.bindings) && depth) || corners == 3);
    if (corners == 3) return true;
    if (const char* why = thickness(packet, corners, size_, height)) return fail(why);
    if (corners == 1) { by_pixel_ |= size_ != height || (size_ != 1 && !(thick_[0] && size_ >= limits_.pointSizeRange[0] && size_ <= limits_.pointSizeRange[1])); return true; }
    int mode;
    if (!line_mode(size_, mode)) return false;
    if (mode == REFUSED) return fail("lines on this graphics card differ from the console's");
    // Vulkan has no alpha to mask for Bresenham lines, and its near and far limits are only switched off together.
    const auto& b = packet.bindings;
    by_pixel_ |= mode < 0 || (mode && b.alpha_to_mask) || (b.clip >> 26 & 1) != (b.clip >> 27 & 1);
    return true;
  }
  // Depth moved a little, so that marks on a wall are not hidden by it. The chip has numbers for each side of a triangle,
  // Vulkan one for both: when they differ, first all of the front and then all of the back is drawn. That is the same
  // picture as long as the nearest triangle wins and nothing shines through.
  bool offset(const DrawPacket& packet, const DepthSurface* depth, float (&bias)[2][3], unsigned& passes) {
    const auto& b = packet.bindings;
    const uint32_t on = b.polygon >> 11 & 3, hidden = b.polygon & 3;
    if (!on || !depth || !(b.depth_control & 2)) return true;
    const uint32_t seen = 3 & ~hidden;
    if (!seen) return true;
    if (!b.written[POLYGON_OFFSET]) return fail("polygon offset never set");
    auto side = [&](unsigned k) { return on >> k & 1 ? std::array<uint32_t, 2>{b.polygon_offset[2 * k], b.polygon_offset[2 * k + 1]} : std::array<uint32_t, 2>{}; };
    if (seen == 3 && side(0) != side(1)) {
      const uint32_t how = b.depth_control >> 4 & 7;
      if ((b.depth_control & 7) != 6 || !(how == 1 || how == 3 || how == 4 || how == 6) || (b.color_control >> 8 & 255)) return fail("polygon offset that is not the same on both sides");
      passes = 2;
    }
    for (unsigned i = 0; i < passes; ++i) {
      const auto s = side(passes == 2 ? i : seen & 1 ? 0 : 1);
      // PA_SU_POLY_OFFSET: slopes in sixteenths of a pixel, constants in steps of the depth buffer
      bias[i][0] = std::bit_cast<float>(s[1]); bias[i][1] = std::bit_cast<float>(b.polygon_offset[4]); bias[i][2] = std::bit_cast<float>(s[0]) / 16;
      if (bias[i][1] != 0 && !limits_offset_) return fail("a limit for polygon offset on this graphics card");
      for (const float v : bias[i]) if (!std::isfinite(v)) return fail("invalid polygon offset");
    }
    return true;
  }
  // Only the vertices the draw uses, from the first to the last
  bool span_of(const DrawPacket& packet, unsigned slot, uint32_t low, uint64_t& from, uint64_t& to) {
    const auto& v = packet.bindings.buffers[slot];
    from = v.bytes; to = 0;
    for (const auto& a : packet.draw.inputs) if (a.bytes && a.slot == slot) {
      const uint64_t first = a.divisor ? 0 : low;
      from = std::min(from, first * v.stride + a.offset); to = std::max(to, end_of(packet, a));
    }
    if (to > v.bytes + uint64_t(DrawPacket::beyond)) return fail("vertices far past the end of their buffer");
    if (from >= to) return fail("attribute outside vertex buffer");
    from &= ~uint64_t(3);
    return true;
  }
  bool ready(const DrawPacket& packet, const Shader& vertex, const Shader* pixel, const GpuMemory& memory, uint32_t low, VertexSpans& spans) {
    uint32_t at;
    for (unsigned i = 0; i < 16; ++i) {
      if (vertex.from.buffers[i]) {
        auto& [from, to] = spans[i];
        if (!span_of(packet, i, low, from, to)) return false;
        const auto& v = packet.bindings.buffers[i];
        const uint32_t start = v.address + (uint32_t)from;
        if (to > v.bytes) { if (!memory.settle(v.address, v.bytes)) return fail("streamed vertices did not come back"); }
        else if (!memory.on_card(start, uint32_t(to - from), at) && !memory.settle(start, uint32_t(to - from))) return fail("streamed vertices did not come back");
      }
      for (const Shader* s : {&vertex, pixel}) if (s && s->from.blocks[i]) {
        const auto& b = packet.bindings.stages[s == pixel].blocks[i];
        if (!memory.settle(b.address, block_there(b, s->from, i))) return fail("streamed vertices did not come back");
      }
    }
    return true;
  }
  // Equality only: combine four comparisons before checking for differences.
  static bool same_block(const uint8_t* a, const uint8_t* b, size_t bytes) {
#if defined(__AVX2__)
    while (bytes >= 128) {
      __m256i different = _mm256_setzero_si256();
      for (unsigned i = 0; i < 128; i += 32) {
        const auto lhs = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + i));
        const auto rhs = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i));
        different = _mm256_or_si256(different, _mm256_xor_si256(lhs, rhs));
      }
      if (!_mm256_testz_si256(different, different)) return false;
      a += 128; b += 128; bytes -= 128;
    }
#endif
    return !bytes || !std::memcmp(a, b, bytes);
  }
  uint32_t place_vertices(const uint8_t* p, size_t bytes) {
#if defined(__AVX2__)
    // Stream whole cache lines without reading them first. Stay inside
    // the original reservation even when the ring starts unaligned.
    if (bytes >= 65536) {
      used_ = (used_ + 3) & ~uint64_t(3);
      const auto at = uint32_t(used_);
      auto* out = ring_.data + at;
      const size_t head = (64 - (uintptr_t(out) & 63)) & 63;
      std::memcpy(out, p, head);
      size_t i = head;
      for (; i + 64 <= bytes; i += 64) {
        if (i + 512 < bytes) _mm_prefetch(reinterpret_cast<const char*>(p + i + 512), _MM_HINT_T0);
        for (unsigned k : {0u, 32u}) {
          const auto v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + i + k));
          _mm256_stream_si256(reinterpret_cast<__m256i*>(out + i + k), v);
        }
      }
      _mm_sfence();
      std::memcpy(out + i, p + i, bytes - i);
      used_ += bytes;
      return at;
    }
#endif
    return place(p, bytes);
  }
  bool upload(const DrawPacket& packet, const Shader& vertex, const Shader* pixel, const GpuMemory& memory, const VertexSpans& spans, std::array<uint32_t, latte::TABLE_WORDS>& table, bool& from_card) {
    const auto& b = packet.bindings;
    for (unsigned i = 0; i < 16; ++i) if (vertex.from.buffers[i]) {
      const auto& v = b.buffers[i];
      const auto [from, to] = spans[i];
      uint32_t at;
      if (to > v.bytes) {                                              // past the end it reads zero, and an element that does not fit is past the end
        used_ = (used_ + 3) & ~uint64_t(3);
        table[latte::VERTEX_BUFFERS + i] = (uint32_t)used_ - (uint32_t)from;
        auto* out = ring_.data + used_;
        used_ += to - from;
        const uint32_t there = from < v.bytes ? uint32_t(v.bytes - from) : 0;
        const auto* p = there ? memory.read(v.address + (uint32_t)from, there, scratch_) : out;
        if (!p) return fail("unmapped vertex element");
        if (there) std::memcpy(out, p, there);
        // Only the unread tail needs padding. Clear split attributes below.
        std::memset(out + there, 0, to - from - there);
        for (const auto& a : packet.draw.inputs) if (a.bytes && a.slot == i && v.stride >= a.bytes)
          for (uint64_t k = uint64_t(a.offset) + a.bytes > v.bytes ? a.offset : (v.bytes - a.offset - a.bytes) / v.stride * v.stride + v.stride + a.offset; k < v.bytes; k += v.stride)
            if (k + a.bytes > from) std::memset(out + (std::max(k, from) - from), 0, v.bytes - std::max(k, from));
        continue;
      }
      if (memory.on_card(v.address + (uint32_t)from, uint32_t(to - from), at, true) && !(at & 3)) { table[latte::VERTEX_BUFFERS + i] = at - (uint32_t)from; from_card = true; continue; }
      const auto* p = memory.read(v.address + (uint32_t)from, uint32_t(to - from), scratch_);
      if (!p) return fail("unmapped vertex element");
      table[latte::VERTEX_BUFFERS + i] = place_vertices(p, to - from) - (uint32_t)from;      // may wrap below zero: the shader adds it back
    }
    for (unsigned stage = 0; stage < (pixel ? 2u : 1u); ++stage) {
      const auto& s = (stage ? *pixel : vertex).from;
      const auto& from = b.stages[stage];
      for (unsigned i = 0; i < 16; ++i) if (s.blocks[i]) {
        const uint32_t bytes = block_bytes(from.blocks[i], s, i), there = block_there(from.blocks[i], s, i);
        const auto* p = there ? memory.read(from.blocks[i].address, there, scratch_) : nullptr;
        if ((there && !p) || (there < bytes && !assume_)) return fail("uniform block missing or too short");
        // The current batch owns its ring range until submission. A guest
        // address alone cannot identify a block: games update it in place.
        auto& last = last_block_[stage][i];
        auto& index = table[(stage ? latte::PIXEL_BLOCKS : latte::VERTEX_BLOCKS) + i];
        if (last.offset && last.address == from.blocks[i].address && last.bytes == bytes &&
            last.there == there && (!there || same_block(p, ring_.data + last.offset, there))) {
          index = last.offset / 4;
          continue;
        }
        const uint32_t before[] = {0, bytes / 4};
        place(before, sizeof before, 16);
        last = {from.blocks[i].address, bytes, there, uint32_t(used_)};
        index = last.offset / 4;
        if (there) std::memcpy(ring_.data + used_, p, there);
        std::memset(ring_.data + used_ + there, 0, bytes - there);
        used_ += bytes;
      }
      if (s.end_register) {
        if (!s.registers.all() && (s.registers & ~from.register_set).any()) return fail("uniform register never set");
        // The shader still adds the original word number to this base.
        const auto offset = place(from.registers.data() + s.first_register, (s.end_register - s.first_register) * 4);
        table[stage ? latte::PIXEL_REGISTERS : latte::VERTEX_REGISTERS] = offset / 4 - s.first_register;
      }
    }
    table[latte::ALPHA_REFERENCE] = b.alpha_reference;
    table[latte::POINT_SIZE] = std::bit_cast<uint32_t>(size_);
    return true;
  }
  bool dynamic(const DrawPacket& packet, uint32_t width, uint32_t height) {
    const auto& b = packet.bindings;
    auto real = [](uint32_t v) { return std::bit_cast<float>(v); };
    const float sx = real(b.viewport[0]), x = real(b.viewport[1]), sy = real(b.viewport[2]), y = real(b.viewport[3]), sz = real(b.viewport[4]), z = real(b.viewport[5]);
    VkViewport v{x - sx, y - sy, 2 * sx, 2 * sy, 0, 1};
    if (b.clip >> 19 & 1) { v.minDepth = z; v.maxDepth = z + sz; } else { v.minDepth = z - sz; v.maxDepth = z + sz; }
    v.minDepth = std::clamp(v.minDepth, 0.f, 1.f); v.maxDepth = std::clamp(v.maxDepth, 0.f, 1.f);
    if (!(sx > 0) || sy == 0 || !(b.scissor[0] >> 31)) return false;
    const bool compact = reduced(width, height);
    if (compact) { v.x /= divisor_; v.y /= divisor_; v.width /= divisor_; v.height /= divisor_; }
    vkCmdSetViewport(command_, 0, 1, &v);
    const uint32_t left = std::min(width, b.scissor[0] & 32767), top = std::min(height, b.scissor[0] >> 16 & 32767), right = std::min(width, b.scissor[1] & 32767), bottom = std::min(height, b.scissor[1] >> 16 & 32767);
    if (right <= left || bottom <= top) return false;
    VkRect2D s{{(int32_t)left, (int32_t)top}, {right - left, bottom - top}};
    if (compact) s = {{int32_t(left / divisor_), int32_t(top / divisor_)}, {scaled(right) - left / divisor_, scaled(bottom) - top / divisor_}};
    vkCmdSetScissor(command_, 0, 1, &s);
    float fixed[4];
    for (int i = 0; i < 4; ++i) fixed[i] = real(b.blend_color[i]);
    vkCmdSetBlendConstants(command_, fixed);
    const VkStencilFaceFlags faces[] = {VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_FACE_BACK_BIT};
    for (int i = 0; i < 2; ++i) {
      const uint32_t m = b.stencil_masks[i && (b.depth_control & 128)];
      vkCmdSetStencilReference(command_, faces[i], m & 255); vkCmdSetStencilCompareMask(command_, faces[i], m >> 8 & 255); vkCmdSetStencilWriteMask(command_, faces[i], m >> 16 & 255);
    }
    return true;
  }
};

static Card* make_vulkan(std::string& why, bool check_shaders, bool for_window, bool fixed) {
  auto* v = new VulkanDraw(fixed);
  v->check_shaders = check_shaders; v->for_window = for_window;
  if (v->open(why)) {
    if (for_window && !check_shaders) v->window_cache.load(*v);
    return v;
  }
  delete v;
  return nullptr;
}
Card* open_vulkan(std::string& why, bool check_shaders, bool for_window) {
  return make_vulkan(why, check_shaders, for_window, latte::fixed_coverage());
}
Card* open_coverage_probe(std::string& why, bool fixed) {
  return make_vulkan(why, false, false, fixed);
}
}  // namespace gfx
