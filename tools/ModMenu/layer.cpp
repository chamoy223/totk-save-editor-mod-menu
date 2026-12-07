// TotK mod menu: a Vulkan layer that draws a Dear ImGui menu on top of the game's frames.
//
// The game (totk.exe) renders with Vulkan through the system loader. Started with VK_ADD_LAYER_PATH pointing at this
// folder and VK_INSTANCE_LAYERS=VK_LAYER_TOTK_mod_menu, the loader puts this layer between the game and the driver.
// The layer watches instance/device/swapchain creation, and in vkQueuePresentKHR renders the menu into the swapchain
// image before passing the present on. The game window is subclassed for the toggle key and for menu input; while the
// menu is open, keyboard and mouse input don't reach the game.
#include <windows.h>
#include <imm.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "imgui_impl_win32.h"
#include "gamecall.h"
#include "input.h"
#include "menu.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#define EXPORT extern "C" __declspec(dllexport)

// ---------- Log (totk_mod_menu.log next to the DLL) ----------
static std::wstring g_dir;
static FILE* g_log;
static std::mutex g_logLock;

static void InitPaths() {
    if (!g_dir.empty()) return;
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&InitPaths, &self);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(self, path, MAX_PATH);
    g_dir = path;
    g_dir = g_dir.substr(0, g_dir.find_last_of(L"\\/") + 1);
}

std::wstring ModDir() {
    std::lock_guard<std::mutex> lk(g_logLock);
    InitPaths();
    return g_dir;
}

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lk(g_logLock);
    InitPaths();
    if (!g_log) {
        // The last session's log is kept as totk_mod_menu.prev.log: after a crash the player usually restarts before
        // anyone reads the log, which used to wipe the lines leading up to it.
        std::wstring cur = g_dir + L"totk_mod_menu.log", prev = g_dir + L"totk_mod_menu.prev.log";
        MoveFileExW(cur.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
        g_log = _wfopen(cur.c_str(), L"w");
    }
    if (!g_log) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}

// ---------- Per-instance / per-device data ----------
// Dispatchable handles start with the loader's dispatch table pointer, which is the same for an instance and its
// physical devices, and for a device and its queues and command buffers.
static void* Key(const void* handle) { return *(void* const*)handle; }

struct InstanceData {
    VkInstance instance;
    uint32_t apiVersion;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkDestroyInstance DestroyInstance;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetQueueFamilyProperties;
    PFN_vkCreateWin32SurfaceKHR CreateWin32SurfaceKHR;
};

struct DeviceData {
    VkDevice device;
    VkPhysicalDevice physical;
    InstanceData* inst;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkSetDeviceLoaderData SetLoaderData;
    std::vector<VkQueueFamilyProperties> families;
#define DEV_FN(name) PFN_vk##name name;
#define DEV_FNS \
    DEV_FN(DestroyDevice) DEV_FN(GetDeviceQueue) DEV_FN(GetDeviceQueue2) DEV_FN(CreateSwapchainKHR) DEV_FN(DestroySwapchainKHR) \
    DEV_FN(GetSwapchainImagesKHR) DEV_FN(QueuePresentKHR) DEV_FN(CreateImageView) DEV_FN(DestroyImageView) \
    DEV_FN(CreateFramebuffer) DEV_FN(DestroyFramebuffer) DEV_FN(CreateRenderPass) DEV_FN(DestroyRenderPass) \
    DEV_FN(CreateCommandPool) DEV_FN(DestroyCommandPool) DEV_FN(AllocateCommandBuffers) DEV_FN(BeginCommandBuffer) \
    DEV_FN(EndCommandBuffer) DEV_FN(ResetCommandBuffer) DEV_FN(CmdBeginRenderPass) DEV_FN(CmdEndRenderPass) \
    DEV_FN(CreateFence) DEV_FN(DestroyFence) DEV_FN(WaitForFences) DEV_FN(ResetFences) DEV_FN(CreateSemaphore) \
    DEV_FN(DestroySemaphore) DEV_FN(QueueSubmit) DEV_FN(DeviceWaitIdle)
    DEV_FNS
#undef DEV_FN
};

struct QueueInfo { DeviceData* dev; uint32_t family; };

struct SwapData {
    VkSwapchainKHR swapchain;
    DeviceData* dev;
    HWND hwnd;
    VkFormat format;
    VkExtent2D extent;
    uint32_t minImageCount;
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::vector<VkFramebuffer> framebuffers;
    std::vector<VkCommandBuffer> cmds;
    std::vector<VkFence> fences;
    std::vector<VkSemaphore> done;
    VkCommandPool pool = VK_NULL_HANDLE;
    uint32_t poolFamily = UINT32_MAX;
    // Screen probe (see ProbeInventoryTab): a strip of the presented image copied to host memory, one buffer per image.
    bool canRead = false;              // the swapchain was created with TRANSFER_SRC usage
    VkRect2D readRect{};
    std::vector<VkBuffer> readBuf;
    std::vector<VkDeviceMemory> readMem;
    std::vector<void*> readPtr;
    std::vector<bool> readValid;       // the buffer holds a copy (from the last time this image was presented)
};

static std::mutex g_mapLock;
static std::unordered_map<void*, InstanceData*> g_instances;
static std::unordered_map<void*, DeviceData*> g_devices;
static std::unordered_map<VkQueue, QueueInfo> g_queues;
static std::unordered_map<VkSurfaceKHR, HWND> g_surfaces;
static std::unordered_map<VkSwapchainKHR, SwapData*> g_swaps;

static InstanceData* GetInstance(const void* h) { std::lock_guard<std::mutex> lk(g_mapLock); auto it = g_instances.find(Key(h)); return it == g_instances.end() ? nullptr : it->second; }
static DeviceData* GetDevice(const void* h) { std::lock_guard<std::mutex> lk(g_mapLock); auto it = g_devices.find(Key(h)); return it == g_devices.end() ? nullptr : it->second; }

// ---------- Overlay state (guarded by g_ui) ----------
static std::recursive_mutex g_ui;
static bool g_ready, g_failed, g_open;
static DeviceData* g_uiDev;
static VkRenderPass g_renderPass;
static VkFormat g_renderPassFormat = VK_FORMAT_UNDEFINED;
static HWND g_hwnd;
static WNDPROC g_origWndProc;
static std::chrono::steady_clock::time_point g_start;
static VkExtent2D g_extent;

// ---------- Window hook ----------
static bool IsInputMessage(UINT m) {
    return (m >= WM_KEYFIRST && m <= WM_KEYLAST) || (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_INPUT ||
           m == WM_MOUSEHOVER || m == WM_MOUSELEAVE || m == WM_NCMOUSEMOVE;
}

static bool IsImeMessage(UINT m) {
    return (m >= WM_IME_STARTCOMPOSITION && m <= WM_IME_KEYLAST) ||
           m == WM_IME_SETCONTEXT || m == WM_IME_NOTIFY || m == WM_IME_CONTROL || m == WM_IME_COMPOSITIONFULL ||
           m == WM_IME_SELECT || m == WM_IME_CHAR || m == WM_IME_REQUEST || m == WM_IME_KEYDOWN || m == WM_IME_KEYUP;
}

static void SyncMenuIme(HWND hwnd, bool enable) {
    static bool g_imeEnabled = false;
    static HIMC g_savedImc = nullptr;
    static HIMC g_menuImc = nullptr;
    if (enable == g_imeEnabled) return;
    g_imeEnabled = enable;
    if (enable) {
        HIMC cur = ImmGetContext(hwnd);
        if (cur) { ImmReleaseContext(hwnd, cur); return; }
        if (!g_menuImc) g_menuImc = ImmCreateContext();
        if (g_menuImc) g_savedImc = ImmAssociateContext(hwnd, g_menuImc);
    } else if (g_menuImc) {
        ImmAssociateContext(hwnd, g_savedImc);
    }
}

static LRESULT CALLBACK HookWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && (wp == VK_INSERT || wp == VK_HOME) && !(lp & (1 << 30))) {
        std::lock_guard<std::recursive_mutex> lk(g_ui);
        g_open = !g_open;
        InputSetBlocked(g_open);
        SyncMenuIme(hwnd, g_open);
        if (g_open) ClipCursor(nullptr);
        Log("menu %s (keyboard)", g_open ? "opened" : "closed");
        return 0;
    }
    SyncMenuIme(hwnd, g_open);
    if (g_open && g_ready) {
        {
            std::lock_guard<std::recursive_mutex> lk(g_ui);
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
        }
        if (IsImeMessage(msg) || ((msg == WM_KEYDOWN || msg == WM_KEYUP) && wp == VK_PROCESSKEY))
            return DefWindowProcW(hwnd, msg, wp, lp);
        if (msg == WM_INPUT) return DefWindowProcW(hwnd, msg, wp, lp);
        if (IsInputMessage(msg) || msg == WM_CHAR || msg == WM_SETCURSOR) {
            if (msg == WM_SETCURSOR) return TRUE;
            return 0;
        }
    }
    return CallWindowProcW(g_origWndProc, hwnd, msg, wp, lp);
}

// The game opens its window seconds after a launcher starts it, by which time Windows' foreground lock keeps it behind
// the launcher (the user had to click it or Alt+Tab). Once, when the overlay first hooks the window: join the input
// queue of whatever is in front (which lifts the lock for us) and bring the game forward. Runs on a short-lived thread
// so the render thread never gets a message queue.
static void BringGameToFront(HWND hwnd) {
    std::thread([hwnd] {
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);  // this thread needs a message queue to attach
        HWND fg = GetForegroundWindow();
        if (fg == hwnd) return;
        DWORD me = GetCurrentThreadId(), fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        bool attached = fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE);
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        BringWindowToTop(hwnd);
        BOOL ok = SetForegroundWindow(hwnd);
        if (attached) AttachThreadInput(me, fgThread, FALSE);
        Log("bring to front: %s", ok && GetForegroundWindow() == hwnd ? "ok" : "refused by Windows");
    }).detach();
}

// Port 0.3.10 brings its window to the front at start (its #521), and since then a fullscreen = 1 game starts as a
// 1920x1061 window that only goes fullscreen when clicked or on F11 (user confirmed with plain totk.exe). Workaround:
// once at start, if the port's own setting (gfx_cfg_fullscreen) says fullscreen and the window still has a frame
// (style & 0xCF0000, the test toggle_fullscreen and apply_settings use) after being in front for 1.5 s, post the
// port's own "go fullscreen" message 0x8002 (WM_APP + 2) to it. The port's wnd_proc handles it on its own thread:
// if gfx_cfg_fullscreen() and the window has a frame, input_cursor_suspend(1) then toggle_fullscreen(hwnd), as F11
// does (saves the placement, popup style, monitor rect). Gives up after 15 s; does nothing once the window is
// fullscreen (a click got there first) or if those functions aren't in totk.exe (another port build).
static void FixStartFullscreen(HWND hwnd) {
    std::thread([hwnd] {
        static const char* const names[2] = {"gfx_cfg_fullscreen", "toggle_fullscreen"};
        void* fn[2];
        if (!GameCall::FindExeFunctions(names, fn, 2)) { Log("fullscreen fix: the port's functions aren't in this totk.exe"); return; }
        auto cfgFullscreen = (int (*)())fn[0];
        int inFront = 0;
        for (int i = 0; i < 60; i++) {
            Sleep(250);
            if (!IsWindow(hwnd)) return;
            if (!(GetWindowLongW(hwnd, GWL_STYLE) & 0xCF0000)) {
                if (i) Log("fullscreen fix: not needed, the window is fullscreen");
                return;
            }
            if (!cfgFullscreen()) return;  // windowed on purpose
            inFront = IsWindowVisible(hwnd) && GetForegroundWindow() == hwnd ? inFront + 1 : 0;
            if (inFront < 6) continue;
            PostMessageW(hwnd, 0x8002, 0, 0);
            Sleep(500);
            Log("fullscreen fix: the window started windowed although fullscreen = 1; asked the port to go fullscreen (%s)",
                GetWindowLongW(hwnd, GWL_STYLE) & 0xCF0000 ? "still windowed" : "now fullscreen");
            return;
        }
        Log("fullscreen fix: gave up (the window wasn't in front)");
    }).detach();
}

// ---------- ImGui setup ----------
static VkResult VKAPI_CALL WrappedAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* out) {
    DeviceData* d = GetDevice(device);
    VkResult r = d->AllocateCommandBuffers(device, info, out);
    // Command buffers made below the loader need its dispatch pointer set.
    if (r == VK_SUCCESS && d->SetLoaderData)
        for (uint32_t i = 0; i < info->commandBufferCount; i++) d->SetLoaderData(device, out[i]);
    return r;
}

static PFN_vkVoidFunction ImGuiLoader(const char* name, void* user) {
    auto* d = (DeviceData*)user;
    if (!strcmp(name, "vkAllocateCommandBuffers")) return (PFN_vkVoidFunction)&WrappedAllocateCommandBuffers;
    PFN_vkVoidFunction f = d->gdpa(d->device, name);
    if (!f) f = d->inst->gipa(d->inst->instance, name);
    return f;
}

static void CheckVk(VkResult r) { if (r != VK_SUCCESS) Log("vulkan error %d in ImGui backend", (int)r); }

static bool MakeRenderPass(DeviceData* d, VkFormat format) {
    if (g_renderPass && g_renderPassFormat == format) return true;
    VkAttachmentDescription att{};
    att.format = format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;          // keep the game's frame
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; // the game has already prepared the image for presenting
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 1; ci.pAttachments = &att;
    ci.subpassCount = 1; ci.pSubpasses = &sub;
    ci.dependencyCount = 1; ci.pDependencies = &dep;
    VkRenderPass rp;
    if (d->CreateRenderPass(d->device, &ci, nullptr, &rp) != VK_SUCCESS) return false;
    if (g_renderPass) {
        // Format changed: the ImGui pipeline was built for the old render pass.
        ImGui_ImplVulkan_Shutdown();
        g_ready = false;
        d->DestroyRenderPass(d->device, g_renderPass, nullptr);
    }
    g_renderPass = rp;
    g_renderPassFormat = format;
    return true;
}

// ---------- Map textures ----------
// The Travel tab's map backgrounds: Mod Menu\map_surface.bin / map_depths.bin ("TMAP", u32 w, u32 h, RGBA8), made from
// the game's own map tiles by tools\build_map_image.ps1. Loaded on first use: uploaded through a staging buffer on the
// overlay's queue (inside the present hook, where the overlay already submits its own work) and registered with ImGui.
static VkQueue g_uiQueue;
static uint32_t g_uiFamily;
struct MapTexture { bool tried; VkImage image; VkDeviceMemory memory; VkImageView view; VkDescriptorSet set; unsigned w, h; };
static MapTexture g_mapTex[3];
static VkSampler g_mapSampler;

template <class T> static T DevFn(DeviceData* d, const char* name) { return (T)d->gdpa(d->device, name); }

static uint32_t MemoryType(DeviceData* d, uint32_t bits, VkMemoryPropertyFlags want) {
    auto props = (PFN_vkGetPhysicalDeviceMemoryProperties)d->inst->gipa(d->inst->instance, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDeviceMemoryProperties mp;
    props(d->physical, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

static bool LoadMapTexture(MapTexture& t, const wchar_t* file) {
    DeviceData* d = g_uiDev;
    if (!d || !g_uiQueue) return false;
    FILE* f = _wfopen((g_dir + file).c_str(), L"rb");
    if (!f) { Log("map: %ls not found (run tools\\build_map_image.ps1)", file); return false; }
    char magic[4];
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> px;
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "TMAP", 4) && fread(&w, 4, 1, f) == 1 && fread(&h, 4, 1, f) == 1 && w && h && w <= 8192 && h <= 8192) {
        px.resize((size_t)w * h * 4);
        if (fread(px.data(), 1, px.size(), f) != px.size()) px.clear();
    }
    fclose(f);
    if (px.empty()) { Log("map: %ls is not a map image", file); return false; }

    auto CreateBuffer = DevFn<PFN_vkCreateBuffer>(d, "vkCreateBuffer");
    auto DestroyBuffer = DevFn<PFN_vkDestroyBuffer>(d, "vkDestroyBuffer");
    auto BufferReqs = DevFn<PFN_vkGetBufferMemoryRequirements>(d, "vkGetBufferMemoryRequirements");
    auto BindBuffer = DevFn<PFN_vkBindBufferMemory>(d, "vkBindBufferMemory");
    auto CreateImage = DevFn<PFN_vkCreateImage>(d, "vkCreateImage");
    auto ImageReqs = DevFn<PFN_vkGetImageMemoryRequirements>(d, "vkGetImageMemoryRequirements");
    auto BindImage = DevFn<PFN_vkBindImageMemory>(d, "vkBindImageMemory");
    auto Allocate = DevFn<PFN_vkAllocateMemory>(d, "vkAllocateMemory");
    auto Free = DevFn<PFN_vkFreeMemory>(d, "vkFreeMemory");
    auto Map = DevFn<PFN_vkMapMemory>(d, "vkMapMemory");
    auto Unmap = DevFn<PFN_vkUnmapMemory>(d, "vkUnmapMemory");
    auto Barrier = DevFn<PFN_vkCmdPipelineBarrier>(d, "vkCmdPipelineBarrier");
    auto CopyToImage = DevFn<PFN_vkCmdCopyBufferToImage>(d, "vkCmdCopyBufferToImage");
    auto CreateSampler = DevFn<PFN_vkCreateSampler>(d, "vkCreateSampler");

    // Staging buffer with the pixels.
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = px.size(); bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer staging;
    if (CreateBuffer(d->device, &bci, nullptr, &staging) != VK_SUCCESS) return false;
    VkMemoryRequirements br;
    BufferReqs(d->device, staging, &br);
    VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    bai.allocationSize = br.size;
    bai.memoryTypeIndex = MemoryType(d, br.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory stagingMem;
    if (bai.memoryTypeIndex == UINT32_MAX || Allocate(d->device, &bai, nullptr, &stagingMem) != VK_SUCCESS) { DestroyBuffer(d->device, staging, nullptr); return false; }
    BindBuffer(d->device, staging, stagingMem, 0);
    void* mapped;
    Map(d->device, stagingMem, 0, px.size(), 0, &mapped);
    memcpy(mapped, px.data(), px.size());
    Unmap(d->device, stagingMem);

    // The image, in device memory.
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = VK_FORMAT_R8G8B8A8_UNORM; ici.extent = {w, h, 1};
    ici.mipLevels = 1; ici.arrayLayers = 1; ici.samples = VK_SAMPLE_COUNT_1_BIT; ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT; ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool ok = CreateImage(d->device, &ici, nullptr, &t.image) == VK_SUCCESS;
    if (ok) {
        VkMemoryRequirements ir;
        ImageReqs(d->device, t.image, &ir);
        VkMemoryAllocateInfo iai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        iai.allocationSize = ir.size;
        iai.memoryTypeIndex = MemoryType(d, ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        ok = iai.memoryTypeIndex != UINT32_MAX && Allocate(d->device, &iai, nullptr, &t.memory) == VK_SUCCESS;
        if (ok) BindImage(d->device, t.image, t.memory, 0);
    }

    // Copy, with layout changes, in a one-off command buffer; wait for it.
    if (ok) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pci.queueFamilyIndex = g_uiFamily;
        VkCommandPool pool;
        ok = d->CreateCommandPool(d->device, &pci, nullptr, &pool) == VK_SUCCESS;
        if (ok) {
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
            VkCommandBuffer cb;
            ok = WrappedAllocateCommandBuffers(d->device, &ai, &cb) == VK_SUCCESS;
            if (ok) {
                VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                d->BeginCommandBuffer(cb, &bi);
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = t.image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.srcAccessMask = 0; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                Barrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                VkBufferImageCopy region{};
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent = {w, h, 1};
                CopyToImage(cb, staging, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                Barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
                d->EndCommandBuffer(cb);
                VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                VkFence fence;
                d->CreateFence(d->device, &fci, nullptr, &fence);
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.commandBufferCount = 1; si.pCommandBuffers = &cb;
                ok = d->QueueSubmit(g_uiQueue, 1, &si, fence) == VK_SUCCESS;
                if (ok) d->WaitForFences(d->device, 1, &fence, VK_TRUE, UINT64_MAX);
                d->DestroyFence(d->device, fence, nullptr);
            }
            d->DestroyCommandPool(d->device, pool, nullptr);
        }
    }
    DestroyBuffer(d->device, staging, nullptr);
    Free(d->device, stagingMem, nullptr);
    if (!ok) { Log("map: uploading %ls failed", file); return false; }

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = t.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (d->CreateImageView(d->device, &vi, nullptr, &t.view) != VK_SUCCESS) return false;
    if (!g_mapSampler) {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 1.0f;
        if (CreateSampler(d->device, &sci, nullptr, &g_mapSampler) != VK_SUCCESS) return false;
    }
    t.set = ImGui_ImplVulkan_AddTexture(g_mapSampler, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    t.w = w; t.h = h;
    Log("map: loaded %ls (%ux%u)", file, w, h);
    return t.set != VK_NULL_HANDLE;
}

unsigned long long MenuMapTexture(int layer, unsigned* w, unsigned* h) {
    static const wchar_t* const files[] = {L"map_surface.bin", L"map_depths.bin", L"map_sky.bin"};
    if (layer < 0 || layer > 2) return 0;
    MapTexture& t = g_mapTex[layer];
    if (!t.tried) { t.tried = true; LoadMapTexture(t, files[layer]); }
    if (!t.set) return 0;
    if (w) *w = t.w;
    if (h) *h = t.h;
    return (unsigned long long)(uintptr_t)t.set;
}

static void InstallPresentHook();

static bool InitImGui(SwapData* sw, VkQueue queue, uint32_t family) {
    DeviceData* d = sw->dev;
    g_uiQueue = queue;
    g_uiFamily = family;
    if (!MakeRenderPass(d, sw->format)) { Log("render pass failed"); return false; }
    if (!ImGui::GetCurrentContext()) {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        MenuSetupStyle(sw->extent.height);
        if (!ImGui_ImplWin32_Init(sw->hwnd)) { Log("ImGui win32 init failed"); return false; }
        g_hwnd = sw->hwnd;
        g_origWndProc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)&HookWndProc);
        Log("window hooked: %p", (void*)g_hwnd);
        BringGameToFront(g_hwnd);
        FixStartFullscreen(g_hwnd);
        InputInstall();
        InstallPresentHook();
        GameCall::Install();
    }
    if (!ImGui_ImplVulkan_LoadFunctions(d->inst->apiVersion, ImGuiLoader, d)) { Log("ImGui vulkan function load failed"); return false; }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = d->inst->apiVersion;
    ii.Instance = d->inst->instance;
    ii.PhysicalDevice = d->physical;
    ii.Device = d->device;
    ii.QueueFamily = family;
    ii.Queue = queue;
    ii.DescriptorPoolSize = 64;
    ii.MinImageCount = sw->minImageCount < 2 ? 2 : sw->minImageCount;
    ii.ImageCount = (uint32_t)sw->images.size() < ii.MinImageCount ? ii.MinImageCount : (uint32_t)sw->images.size();
    ii.PipelineInfoMain.RenderPass = g_renderPass;
    ii.PipelineInfoMain.Subpass = 0;
    ii.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    ii.CheckVkResultFn = CheckVk;
    if (!ImGui_ImplVulkan_Init(&ii)) { Log("ImGui vulkan init failed"); return false; }
    g_uiDev = d;
    g_start = std::chrono::steady_clock::now();
    Log("overlay ready: %ux%u, format %d, %zu images, queue family %u", sw->extent.width, sw->extent.height, (int)sw->format, sw->images.size(), family);
    return true;
}

// ---------- Swapchain resources ----------
static void DestroySwapResources(SwapData* sw) {
    DeviceData* d = sw->dev;
    if (!sw->fences.empty()) d->WaitForFences(d->device, (uint32_t)sw->fences.size(), sw->fences.data(), VK_TRUE, UINT64_MAX);
    for (auto f : sw->framebuffers) d->DestroyFramebuffer(d->device, f, nullptr);
    for (auto v : sw->views) d->DestroyImageView(d->device, v, nullptr);
    for (auto f : sw->fences) d->DestroyFence(d->device, f, nullptr);
    for (auto s : sw->done) d->DestroySemaphore(d->device, s, nullptr);
    if (sw->pool) d->DestroyCommandPool(d->device, sw->pool, nullptr);
    if (!sw->readBuf.empty()) {
        auto DestroyBuffer = DevFn<PFN_vkDestroyBuffer>(d, "vkDestroyBuffer");
        auto Free = DevFn<PFN_vkFreeMemory>(d, "vkFreeMemory");
        for (auto b : sw->readBuf) if (b) DestroyBuffer(d->device, b, nullptr);
        for (auto m : sw->readMem) if (m) Free(d->device, m, nullptr);  // freeing unmaps it
    }
    sw->readBuf.clear(); sw->readMem.clear(); sw->readPtr.clear(); sw->readValid.clear();
    sw->framebuffers.clear(); sw->views.clear(); sw->fences.clear(); sw->done.clear(); sw->cmds.clear();
    sw->pool = VK_NULL_HANDLE;
}

// ---------- Screen probe: which inventory tab the game shows ----------
// The pause menu's tab bar (at 1920x1080: a cream bar with nine icons at y 57..103, x = 204 + 80 * i) draws the open
// tab's icon near black and the others light grey; order armor, bows, shields, weapons, materials, food, Zonai devices,
// key items, system. Measured from a capture of the weapons tab. The strip x 160..890, y 50..112 (scaled to the
// swapchain) is copied out before the overlay draws, and read back the next time that image comes round.
static const int kProbeX0 = 160, kProbeX1 = 890, kProbeY0 = 50, kProbeY1 = 112;

static void MakeReadBuffers(SwapData* sw) {
    if (!sw->canRead || sw->extent.width < 640 || sw->extent.height < 360) return;
    if (sw->format != VK_FORMAT_B8G8R8A8_UNORM && sw->format != VK_FORMAT_B8G8R8A8_SRGB &&
        sw->format != VK_FORMAT_R8G8B8A8_UNORM && sw->format != VK_FORMAT_R8G8B8A8_SRGB) return;
    DeviceData* d = sw->dev;
    float sx = sw->extent.width / 1920.0f, sy = sw->extent.height / 1080.0f;
    sw->readRect.offset = {(int32_t)(kProbeX0 * sx), (int32_t)(kProbeY0 * sy)};
    sw->readRect.extent = {(uint32_t)((kProbeX1 - kProbeX0) * sx), (uint32_t)((kProbeY1 - kProbeY0) * sy)};
    VkDeviceSize size = (VkDeviceSize)sw->readRect.extent.width * sw->readRect.extent.height * 4;
    auto CreateBuffer = DevFn<PFN_vkCreateBuffer>(d, "vkCreateBuffer");
    auto BufferReqs = DevFn<PFN_vkGetBufferMemoryRequirements>(d, "vkGetBufferMemoryRequirements");
    auto BindBuffer = DevFn<PFN_vkBindBufferMemory>(d, "vkBindBufferMemory");
    auto Allocate = DevFn<PFN_vkAllocateMemory>(d, "vkAllocateMemory");
    auto Map = DevFn<PFN_vkMapMemory>(d, "vkMapMemory");
    size_t n = sw->images.size();
    sw->readBuf.assign(n, VK_NULL_HANDLE); sw->readMem.assign(n, VK_NULL_HANDLE);
    sw->readPtr.assign(n, nullptr); sw->readValid.assign(n, false);
    for (size_t i = 0; i < n; i++) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT; bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (CreateBuffer(d->device, &bci, nullptr, &sw->readBuf[i]) != VK_SUCCESS) { sw->readBuf[i] = VK_NULL_HANDLE; break; }
        VkMemoryRequirements r;
        BufferReqs(d->device, sw->readBuf[i], &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = r.size;
        ai.memoryTypeIndex = MemoryType(d, r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (ai.memoryTypeIndex == UINT32_MAX || Allocate(d->device, &ai, nullptr, &sw->readMem[i]) != VK_SUCCESS) { sw->readMem[i] = VK_NULL_HANDLE; break; }
        BindBuffer(d->device, sw->readBuf[i], sw->readMem[i], 0);
        if (Map(d->device, sw->readMem[i], 0, size, 0, &sw->readPtr[i]) != VK_SUCCESS) { sw->readPtr[i] = nullptr; break; }
    }
    for (void* p : sw->readPtr) if (!p) { Log("screen probe: buffers failed"); return; }
    Log("screen probe ready: %ux%u at %d,%d", sw->readRect.extent.width, sw->readRect.extent.height, sw->readRect.offset.x, sw->readRect.offset.y);
}

static bool ProbeReady(SwapData* sw) { return !sw->readPtr.empty() && sw->readPtr.back(); }

// The open inventory tab (icon index 0..8), or -1 when the strip isn't the pause menu's tab bar.
static int ProbeInventoryTab(SwapData* sw, const uint8_t* px) {
    uint32_t w = sw->readRect.extent.width, h = sw->readRect.extent.height;
    float sx = sw->extent.width / 1920.0f, sy = sw->extent.height / 1080.0f;
    bool bgr = sw->format == VK_FORMAT_B8G8R8A8_UNORM || sw->format == VK_FORMAT_B8G8R8A8_SRGB;
    auto At = [&](int x, int y, int& r, int& g, int& b) {  // x, y in 1080p screen coordinates
        int px_ = (int)(x * sx) - sw->readRect.offset.x, py = (int)(y * sy) - sw->readRect.offset.y;
        px_ = px_ < 0 ? 0 : px_ >= (int)w ? (int)w - 1 : px_;
        py = py < 0 ? 0 : py >= (int)h ? (int)h - 1 : py;
        const uint8_t* p = px + ((size_t)py * w + px_) * 4;
        r = bgr ? p[2] : p[0]; g = p[1]; b = bgr ? p[0] : p[2];
    };
    // The bar's cream (255, 253, 227) between and around the icons.
    static const int kCream[][2] = {{170, 55}, {880, 55}, {170, 110}, {880, 110}, {244, 80}, {404, 80}, {484, 80}, {563, 80}, {724, 80}, {804, 80}};
    int cream = 0;
    for (auto& c : kCream) {
        int r, g, b;
        At(c[0], c[1], r, g, b);
        if (r > 235 && g > 230 && b > 195 && b < 248 && r - b > 12) cream++;
    }
    if (cream < 8) return -1;
    // Exactly one icon box with many dark pixels.
    int found = -1;
    for (int i = 0; i < 9; i++) {
        int cx = 204 + 80 * i, dark = 0, total = 0;
        for (int y = 57; y <= 103; y += 2)
            for (int x = cx - 25; x <= cx + 25; x += 2) {
                int r, g, b;
                At(x, y, r, g, b);
                total++;
                if (r + g + b < 300) dark++;
            }
        if (dark * 10 > total) {  // the open tab's icon: ~25% of its box
            if (found >= 0) return -1;
            found = i;
        }
    }
    return found;
}

// Image views, framebuffers, command buffers, fences and semaphores for each swapchain image, on `family`.
static bool MakeSwapResources(SwapData* sw, uint32_t family) {
    DeviceData* d = sw->dev;
    size_t n = sw->images.size();
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = family;
    if (d->CreateCommandPool(d->device, &pci, nullptr, &sw->pool) != VK_SUCCESS) return false;
    sw->poolFamily = family;
    sw->cmds.resize(n);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = sw->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = (uint32_t)n;
    if (WrappedAllocateCommandBuffers(d->device, &ai, sw->cmds.data()) != VK_SUCCESS) return false;
    for (size_t i = 0; i < n; i++) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = sw->images[i]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = sw->format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageView view;
        if (d->CreateImageView(d->device, &vi, nullptr, &view) != VK_SUCCESS) return false;
        sw->views.push_back(view);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = g_renderPass; fi.attachmentCount = 1; fi.pAttachments = &view;
        fi.width = sw->extent.width; fi.height = sw->extent.height; fi.layers = 1;
        VkFramebuffer fb;
        if (d->CreateFramebuffer(d->device, &fi, nullptr, &fb) != VK_SUCCESS) return false;
        sw->framebuffers.push_back(fb);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        VkFence fence;
        d->CreateFence(d->device, &fci, nullptr, &fence);
        sw->fences.push_back(fence);
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore sem;
        d->CreateSemaphore(d->device, &sci, nullptr, &sem);
        sw->done.push_back(sem);
    }
    MakeReadBuffers(sw);
    return true;
}

// ---------- Intercepted functions ----------
static VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* alloc, VkInstance* out) {
    auto* chain = (VkLayerInstanceCreateInfo*)ci->pNext;
    while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && chain->function == VK_LAYER_LINK_INFO))
        chain = (VkLayerInstanceCreateInfo*)chain->pNext;
    if (!chain) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
    auto create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkResult r = create(ci, alloc, out);
    if (r != VK_SUCCESS) return r;
    auto* d = new InstanceData{};
    d->instance = *out;
    d->apiVersion = ci->pApplicationInfo && ci->pApplicationInfo->apiVersion ? ci->pApplicationInfo->apiVersion : VK_API_VERSION_1_0;
    d->gipa = gipa;
    d->DestroyInstance = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
    d->GetQueueFamilyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(*out, "vkGetPhysicalDeviceQueueFamilyProperties");
    d->CreateWin32SurfaceKHR = (PFN_vkCreateWin32SurfaceKHR)gipa(*out, "vkCreateWin32SurfaceKHR");
    { std::lock_guard<std::mutex> lk(g_mapLock); g_instances[Key(*out)] = d; }
    Log("instance created (api %u.%u)", VK_API_VERSION_MAJOR(d->apiVersion), VK_API_VERSION_MINOR(d->apiVersion));
    return r;
}

static VKAPI_ATTR void VKAPI_CALL Layer_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* alloc) {
    InstanceData* d = GetInstance(instance);
    if (!d) return;
    d->DestroyInstance(instance, alloc);
    std::lock_guard<std::mutex> lk(g_mapLock);
    g_instances.erase(Key(instance));
    delete d;
}

static VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateWin32SurfaceKHR(VkInstance instance, const VkWin32SurfaceCreateInfoKHR* ci, const VkAllocationCallbacks* alloc, VkSurfaceKHR* out) {
    InstanceData* d = GetInstance(instance);
    VkResult r = d->CreateWin32SurfaceKHR(instance, ci, alloc, out);
    if (r == VK_SUCCESS) { std::lock_guard<std::mutex> lk(g_mapLock); g_surfaces[*out] = ci->hwnd; }
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateDevice(VkPhysicalDevice phys, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* alloc, VkDevice* out) {
    VkLayerDeviceCreateInfo* link = nullptr;
    VkLayerDeviceCreateInfo* loaderData = nullptr;
    for (auto* p = (VkLayerDeviceCreateInfo*)ci->pNext; p; p = (VkLayerDeviceCreateInfo*)p->pNext) {
        if (p->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
        if (p->function == VK_LAYER_LINK_INFO && !link) link = p;
        if (p->function == VK_LOADER_DATA_CALLBACK && !loaderData) loaderData = p;
    }
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    InstanceData* inst = GetInstance(phys);
    auto create = (PFN_vkCreateDevice)gipa(inst ? inst->instance : VK_NULL_HANDLE, "vkCreateDevice");
    VkResult r = create(phys, ci, alloc, out);
    if (r != VK_SUCCESS) return r;
    auto* d = new DeviceData{};
    d->device = *out;
    d->physical = phys;
    d->inst = inst;
    d->gdpa = gdpa;
    d->SetLoaderData = loaderData ? loaderData->u.pfnSetDeviceLoaderData : nullptr;
#define DEV_FN(name) d->name = (PFN_vk##name)gdpa(*out, "vk" #name);
    DEV_FNS
#undef DEV_FN
    uint32_t n = 0;
    inst->GetQueueFamilyProperties(phys, &n, nullptr);
    d->families.resize(n);
    inst->GetQueueFamilyProperties(phys, &n, d->families.data());
    { std::lock_guard<std::mutex> lk(g_mapLock); g_devices[Key(*out)] = d; }
    Log("device created (%u queue families)", n);
    return r;
}

static VKAPI_ATTR void VKAPI_CALL Layer_DestroyDevice(VkDevice device, const VkAllocationCallbacks* alloc) {
    DeviceData* d = GetDevice(device);
    if (!d) return;
    {
        std::lock_guard<std::recursive_mutex> lk(g_ui);
        if (g_uiDev == d) {
            d->DeviceWaitIdle(device);
            if (g_ready) ImGui_ImplVulkan_Shutdown();
            if (g_renderPass) d->DestroyRenderPass(device, g_renderPass, nullptr);
            g_renderPass = VK_NULL_HANDLE; g_renderPassFormat = VK_FORMAT_UNDEFINED;
            g_ready = false; g_uiDev = nullptr;
        }
    }
    d->DestroyDevice(device, alloc);
    std::lock_guard<std::mutex> lk(g_mapLock);
    for (auto it = g_queues.begin(); it != g_queues.end();) it = it->second.dev == d ? g_queues.erase(it) : std::next(it);
    g_devices.erase(Key(device));
    delete d;
}

static VKAPI_ATTR void VKAPI_CALL Layer_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* out) {
    DeviceData* d = GetDevice(device);
    d->GetDeviceQueue(device, family, index, out);
    std::lock_guard<std::mutex> lk(g_mapLock);
    g_queues[*out] = {d, family};
}

static VKAPI_ATTR void VKAPI_CALL Layer_GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* out) {
    DeviceData* d = GetDevice(device);
    d->GetDeviceQueue2(device, info, out);
    std::lock_guard<std::mutex> lk(g_mapLock);
    g_queues[*out] = {d, info->queueFamilyIndex};
}

static VKAPI_ATTR VkResult VKAPI_CALL Layer_CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* ci, const VkAllocationCallbacks* alloc, VkSwapchainKHR* out) {
    DeviceData* d = GetDevice(device);
    VkSwapchainCreateInfoKHR c = *ci;
    c.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; // the menu is drawn straight into the swapchain images
    // TRANSFER_SRC for the screen probe (reading the pause menu's tab bar); without it if the driver refuses.
    // A file named "no_screen_probe" in the Mod Menu folder leaves the swapchain's usage as the game asked (the
    // durability overlay then falls back to the panel); for checking whether the extra usage costs frame rate.
    static const bool noProbe = GetFileAttributesW((ModDir() + L"no_screen_probe").c_str()) != INVALID_FILE_ATTRIBUTES;
    VkSwapchainCreateInfoKHR withRead = c;
    withRead.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    bool canRead = !noProbe;
    VkResult r = noProbe ? VK_ERROR_FEATURE_NOT_PRESENT : d->CreateSwapchainKHR(device, &withRead, alloc, out);
    if (noProbe) Log("screen probe off (no_screen_probe file)");
    if (r != VK_SUCCESS) { canRead = false; r = d->CreateSwapchainKHR(device, &c, alloc, out); }
    if (r != VK_SUCCESS) return r;
    auto* sw = new SwapData{};
    sw->canRead = canRead;
    sw->swapchain = *out;
    sw->dev = d;
    sw->format = ci->imageFormat;
    sw->extent = ci->imageExtent;
    sw->minImageCount = ci->minImageCount;
    {
        std::lock_guard<std::mutex> lk(g_mapLock);
        auto it = g_surfaces.find(ci->surface);
        sw->hwnd = it == g_surfaces.end() ? nullptr : it->second;
        g_swaps[*out] = sw;
    }
    uint32_t n = 0;
    d->GetSwapchainImagesKHR(device, *out, &n, nullptr);
    sw->images.resize(n);
    d->GetSwapchainImagesKHR(device, *out, &n, sw->images.data());
    Log("swapchain %ux%u, format %d, %u images, window %p", sw->extent.width, sw->extent.height, (int)sw->format, n, (void*)sw->hwnd);
    return r;
}

static VKAPI_ATTR void VKAPI_CALL Layer_DestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks* alloc) {
    DeviceData* d = GetDevice(device);
    SwapData* sw = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mapLock);
        auto it = g_swaps.find(swapchain);
        if (it != g_swaps.end()) { sw = it->second; g_swaps.erase(it); }
    }
    if (sw) {
        std::lock_guard<std::recursive_mutex> lk(g_ui);
        DestroySwapResources(sw);
        delete sw;
    }
    d->DestroySwapchainKHR(device, swapchain, alloc);
}

// Recording apps (2026-11-21, user: Medal clips have no menu): Medal, OBS and Steam add implicit Vulkan layers, and
// the loader puts implicit layers above layers enabled by environment (ours), so they copied each frame before the
// menu was drawn into it. totk.exe calls vulkan-1.dll's vkQueuePresentKHR from its import table, so the menu also
// takes that import (PresentHook): it draws the menu first and then presents through the whole layer chain, so
// recorders above us get the frame with the menu in it. The layer's own present then just passes the frame on
// (t_inPresentHook); if the game ever presented some other way, the layer draws the menu as before.
// A file named "no_present_hook" in the Mod Menu folder turns this off.
static thread_local bool t_inPresentHook;
static PFN_vkQueuePresentKHR g_realPresent;  // vulkan-1.dll's vkQueuePresentKHR (the top of the layer chain)
static VkResult PresentWithMenu(VkQueue queue, const VkPresentInfoKHR* info, bool fromHook);

static VKAPI_ATTR VkResult VKAPI_CALL PresentHook(VkQueue queue, const VkPresentInfoKHR* info) {
    t_inPresentHook = true;
    VkResult r = PresentWithMenu(queue, info, true);
    t_inPresentHook = false;
    return r;
}

static void InstallPresentHook() {
    if (GetFileAttributesW((ModDir() + L"no_present_hook").c_str()) != INVALID_FILE_ATTRIBUTES) {
        Log("present hook off (no_present_hook file): recorders like Medal won't see the menu");
        return;
    }
    bool ok = PatchImport("vulkan-1.dll", "vkQueuePresentKHR", (void*)&PresentHook, (void**)&g_realPresent);
    Log("present hook: %s", ok ? "on (the menu is drawn before recorders like Medal copy the frame)" : "not installed");
}

static VKAPI_ATTR VkResult VKAPI_CALL Layer_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    if (t_inPresentHook) return GetDevice(queue)->QueuePresentKHR(queue, info);  // the menu is already in the frame
    return PresentWithMenu(queue, info, false);
}

static VkResult PresentWithMenu(VkQueue queue, const VkPresentInfoKHR* info, bool fromHook) {
    QueueInfo qi{};
    SwapData* sw = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mapLock);
        auto q = g_queues.find(queue);
        if (q != g_queues.end()) qi = q->second;
        if (info->swapchainCount == 1) { auto s = g_swaps.find(info->pSwapchains[0]); if (s != g_swaps.end()) sw = s->second; }
    }
    DeviceData* d = qi.dev ? qi.dev : GetDevice(queue);
    // From the hook: present through the whole chain (recorders above us included); from the layer: the next layer.
    PFN_vkQueuePresentKHR next = fromHook ? g_realPresent : d->QueuePresentKHR;
    if (!sw || !qi.dev || g_failed || !(qi.dev->families[qi.family].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !sw->hwnd)
        return next(queue, info);

    std::lock_guard<std::recursive_mutex> lk(g_ui);
    if (!g_ready) {
        g_ready = InitImGui(sw, queue, qi.family);
        if (!g_ready) { g_failed = true; Log("overlay disabled"); return next(queue, info); }
    }
    if (sw->framebuffers.empty() || sw->poolFamily != qi.family) {
        DestroySwapResources(sw);
        if (!MakeSwapResources(sw, qi.family)) { Log("swapchain resources failed"); g_failed = true; return next(queue, info); }
    }
    g_extent = sw->extent;

    // Frame rate in the log every 30 s: average fps and the slowest frame.
    {
        static auto fpsStart = std::chrono::steady_clock::now(), fpsPrev = fpsStart;
        static int fpsFrames = 0;
        static float fpsWorst = 0;
        auto now = std::chrono::steady_clock::now();
        fpsWorst = std::max(fpsWorst, std::chrono::duration<float, std::milli>(now - fpsPrev).count());
        fpsPrev = now;
        fpsFrames++;
        float span = std::chrono::duration<float>(now - fpsStart).count();
        if (span >= 30.0f) {
            Log("fps: %.1f average over %.0f s, slowest frame %.1f ms, menu %s", fpsFrames / span, span, fpsWorst, g_open ? "open" : "closed");
            fpsStart = now; fpsFrames = 0; fpsWorst = 0;
        }
    }

    float since = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_start).count();
    bool toast = since < 10.0f;
    if (InputTakeToggle()) {  // crouch button held
        g_open = !g_open;
        if (g_open) ClipCursor(nullptr);
        Log("menu %s (controller)", g_open ? "opened" : "closed");
    }
    if (g_open && MenuTakeCloseRequest()) {  // B at the menu's top level
        g_open = false;
        InputSwallowB();
        Log("menu closed (B)");
    }
    InputSetBlocked(g_open);
    MenuTick();
    bool probe = MenuWantsScreenProbe();
    if (!probe && !sw->readValid.empty()) sw->readValid.assign(sw->readValid.size(), false);
    if (!g_open && !toast && !MenuWantsHud()) return next(queue, info);

    // This image's previous overlay work is done (so its probe copy, if any, can be read).
    uint32_t idx = info->pImageIndices[0];
    VkCommandBuffer cmd = sw->cmds[idx];
    d->WaitForFences(d->device, 1, &sw->fences[idx], VK_TRUE, UINT64_MAX);
    d->ResetFences(d->device, 1, &sw->fences[idx]);
    bool copy = probe && ProbeReady(sw);
    if (probe) {
        static int lastTab = -3;
        int tab = !ProbeReady(sw) ? -2 : sw->readValid[idx] ? ProbeInventoryTab(sw, (const uint8_t*)sw->readPtr[idx]) : lastTab;
        if (tab != lastTab) { Log("screen probe: inventory tab %d", tab); lastTab = tab; }
        MenuSetInventoryTab(tab);
    }

    // Build the menu.
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplWin32_NewFrame();
    InputFeedImGui();
    ImGui::GetIO().MouseDrawCursor = g_open;
    if (g_open) ClipCursor(nullptr); // the game confines the cursor while playing
    ImGui::NewFrame();
    MenuDraw(g_open, toast, since, sw->extent.width, sw->extent.height);
    ImGui::Render();

    // Draw it into the image being presented, after the game's work on that image.
    d->ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    d->BeginCommandBuffer(cmd, &bi);
    if (copy) {
        // The game's pixels of the tab bar strip, before the overlay draws over them.
        static auto Barrier = DevFn<PFN_vkCmdPipelineBarrier>(d, "vkCmdPipelineBarrier");
        static auto CopyToBuffer = DevFn<PFN_vkCmdCopyImageToBuffer>(d, "vkCmdCopyImageToBuffer");
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = sw->images[idx]; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        Barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {sw->readRect.offset.x, sw->readRect.offset.y, 0};
        region.imageExtent = {sw->readRect.extent.width, sw->readRect.extent.height, 1};
        CopyToBuffer(cmd, sw->images[idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sw->readBuf[idx], 1, &region);
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        Barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferMemoryBarrier hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hb.buffer = sw->readBuf[idx]; hb.size = VK_WHOLE_SIZE;
        hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        Barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb, 0, nullptr);
        sw->readValid[idx] = true;
    }
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = g_renderPass;
    rbi.framebuffer = sw->framebuffers[idx];
    rbi.renderArea.extent = sw->extent;
    d->CmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
    d->CmdEndRenderPass(cmd);
    d->EndCommandBuffer(cmd);

    // The probe's copy (transfer stage) must also wait for the game's semaphores.
    std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount, copy ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = info->waitSemaphoreCount;
    si.pWaitSemaphores = info->pWaitSemaphores;
    si.pWaitDstStageMask = stages.data();
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &sw->done[idx];
    VkResult sr = d->QueueSubmit(queue, 1, &si, sw->fences[idx]);
    if (sr != VK_SUCCESS) { Log("menu submit failed: %d", (int)sr); g_failed = true; return next(queue, info); }

    VkPresentInfoKHR p = *info;
    p.waitSemaphoreCount = 1;
    p.pWaitSemaphores = &sw->done[idx];
    return next(queue, &p);
}

// ---------- Loader interface ----------
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Layer_GetDeviceProcAddr(VkDevice device, const char* name);

static PFN_vkVoidFunction Intercept(const char* name) {
#define HOOK(fn) if (!strcmp(name, "vk" #fn)) return (PFN_vkVoidFunction)&Layer_##fn;
    HOOK(CreateInstance) HOOK(DestroyInstance) HOOK(CreateWin32SurfaceKHR) HOOK(CreateDevice) HOOK(DestroyDevice)
    HOOK(GetDeviceQueue) HOOK(GetDeviceQueue2) HOOK(CreateSwapchainKHR) HOOK(DestroySwapchainKHR) HOOK(QueuePresentKHR)
    HOOK(GetDeviceProcAddr)
#undef HOOK
    return nullptr;
}


static PFN_vkVoidFunction VKAPI_CALL Layer_GetInstanceProcAddr(VkInstance instance, const char* name) {
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)&Layer_GetInstanceProcAddr;
    if (auto f = Intercept(name)) return f;
    if (!instance) return nullptr;
    InstanceData* d = GetInstance(instance);
    return d ? d->gipa(instance, name) : nullptr;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Layer_GetDeviceProcAddr(VkDevice device, const char* name) {
    if (!strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)&Layer_GetDeviceProcAddr;
    if (!strcmp(name, "vkDestroyDevice") || !strcmp(name, "vkGetDeviceQueue") || !strcmp(name, "vkGetDeviceQueue2") ||
        !strcmp(name, "vkCreateSwapchainKHR") || !strcmp(name, "vkDestroySwapchainKHR") || !strcmp(name, "vkQueuePresentKHR"))
        return Intercept(name);
    DeviceData* d = GetDevice(device);
    return d ? d->gdpa(device, name) : nullptr;
}

EXPORT VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
    if (v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = &Layer_GetInstanceProcAddr;
    v->pfnGetDeviceProcAddr = &Layer_GetDeviceProcAddr;
    v->pfnGetPhysicalDeviceProcAddr = nullptr;
    Log("TotK mod menu layer loaded");
    return VK_SUCCESS;
}

EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name) { return Layer_GetInstanceProcAddr(instance, name); }
EXPORT PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) { return Layer_GetDeviceProcAddr(device, name); }
