/* ntvk: Vulkan through NOT (ticket 0169), for tools/notgpu-vk-check.sh. The Khronos loader (vulkan-1.dll)
   finds Mesa's venus (vulkan_virtio.dll) through the registry's HKLM\SOFTWARE\Khronos\Vulkan\Drivers; venus
   speaks to not-gpu over \\.\NotGpu, and not-gpu's virglrenderer runs it on the host's Vulkan. It names the
   device, then has the GPU fill a buffer (vkCmdFillBuffer: a command buffer, a submit, a fence) and reads it back
   from mapped host-visible memory: the ring, a blob's mapping and a wait, each once.
   Lines: "ntvk: instance 1.x.y", "ntvk: device NAME (Vulkan 1.x.y)", "ntvk: fill ok", "ntvk: ok".
   "ntvk debug": venus's own diagnostics first (VN_DEBUG=init,result,vtest; on its stderr, the app's); "dxgi": a dxgi.dll beside it loaded first; "nofb": fences
   asked for over the ring instead of read from their feedback slots (VN_PERF=no_fence_feedback).
   Built with mingw against the pinned Vulkan-Headers (VK_NO_PROTOTYPES: all through vkGetInstanceProcAddr). */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetInstanceProcAddr gipa;
#define V(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("ntvk: %s: %d\n", #x, r_); return 1; } } while (0)
#define I(name) PFN_##name name = (PFN_##name)gipa(inst, #name); if (!name) { printf("ntvk: no %s\n", #name); return 1; }

static void ver(char *b, uint32_t v)
{
    sprintf(b, "%u.%u.%u", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 1; i < argc; i++) {             /* (the driver's msvcrt is ours: it sees these) */
        if (!strcmp(argv[i], "debug")) _putenv("VN_DEBUG=init,result,vtest");
        if (!strcmp(argv[i], "nofb")) _putenv("VN_PERF=no_fence_feedback");   /* (fences asked for, not read from feedback) */
        if (!strcmp(argv[i], "dxgi")) {   /* (a dxgi.dll beside the program loaded first, as DXVK's d3d11 has it; then the
                                             loader's own load, of system32's by its full path: a different DLL or none) */
            HMODULE here = LoadLibraryA("dxgi.dll"), sys = LoadLibraryW(L"C:\\ReactOS\\system32\\dxgi.dll");
            printf("ntvk: dxgi.dll %p, system32's %p%s\n", (void *)here, (void *)sys, here && sys == here ? " (the same one)" : "");
            fflush(stdout);
        }
    }
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    if (!vk) { printf("ntvk: no vulkan-1.dll (%lu)\n", GetLastError()); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk, "vkGetInstanceProcAddr");
    if (!gipa) { printf("ntvk: no vkGetInstanceProcAddr\n"); return 1; }
    VkInstance inst = VK_NULL_HANDLE;
    char b[32];
    uint32_t iv = VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion eiv = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    if (eiv) eiv(&iv);
    ver(b, iv);
    printf("ntvk: instance %s\n", b);
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "ntvk", 1, "ntvk", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    V(vkCreateInstance(&ici, NULL, &inst));
    I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties) I(vkGetPhysicalDeviceQueueFamilyProperties)
    I(vkGetPhysicalDeviceMemoryProperties) I(vkCreateDevice) I(vkGetDeviceProcAddr) I(vkDestroyInstance)
    uint32_t n = 0;
    V(vkEnumeratePhysicalDevices(inst, &n, NULL));
    if (!n) { printf("ntvk: no physical device\n"); return 1; }
    VkPhysicalDevice pds[8];
    if (n > 8) n = 8;
    V(vkEnumeratePhysicalDevices(inst, &n, pds));
    VkPhysicalDevice pd = pds[0];
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(pd, &pp);
    ver(b, pp.apiVersion);
    printf("ntvk: device %s (Vulkan %s)\n", pp.deviceName, b);

    uint32_t nq = 0, qf = UINT32_MAX;
    VkQueueFamilyProperties qp[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (uint32_t i = 0; i < nq && qf == UINT32_MAX; i++)    /* (transfer is implied by graphics or compute) */
        if (qp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) qf = i;
    if (qf == UINT32_MAX) { printf("ntvk: no queue for transfers\n"); return 1; }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qf, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev;
    V(vkCreateDevice(pd, &dci, NULL, &dev));
#define D(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name); if (!name) { printf("ntvk: no %s\n", #name); return 1; }
    D(vkGetDeviceQueue) D(vkCreateBuffer) D(vkGetBufferMemoryRequirements) D(vkAllocateMemory) D(vkBindBufferMemory)
    D(vkMapMemory) D(vkUnmapMemory) D(vkCreateCommandPool) D(vkAllocateCommandBuffers) D(vkBeginCommandBuffer)
    D(vkCmdFillBuffer) D(vkEndCommandBuffer) D(vkCreateFence) D(vkQueueSubmit) D(vkWaitForFences)
    D(vkDestroyFence) D(vkDestroyCommandPool) D(vkFreeMemory) D(vkDestroyBuffer) D(vkDestroyDevice)
    D(vkInvalidateMappedMemoryRanges)
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);

    const VkDeviceSize size = 1 << 16;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer buf;
    V(vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t mt = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && mt == UINT32_MAX; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            mt = i;
    if (mt == UINT32_MAX) { printf("ntvk: no host-visible memory\n"); return 1; }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem;
    V(vkAllocateMemory(dev, &mai, NULL, &mem));
    V(vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t *p;
    V(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&p));
    memset(p, 0, size);

    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, qf };
    VkCommandPool pool;
    V(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb;
    V(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                     VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    V(vkBeginCommandBuffer(cb, &cbi));
    vkCmdFillBuffer(cb, buf, 0, VK_WHOLE_SIZE, 0x0b5e55edu);
    V(vkEndCommandBuffer(cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence;
    V(vkCreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    V(vkQueueSubmit(q, 1, &si, fence));
    V(vkWaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000 * 1000 * 1000));
    VkMappedMemoryRange rng = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, mem, 0, VK_WHOLE_SIZE };
    V(vkInvalidateMappedMemoryRanges(dev, 1, &rng));
    uint32_t bad = 0;
    for (uint32_t i = 0; i < size / 4; i++)
        if (p[i] != 0x0b5e55edu) bad++;
    if (bad) printf("ntvk: fill: %u of %u words wrong (first %#x)\n", bad, (unsigned)(size / 4), p[0]);
    else printf("ntvk: fill ok\n");
    vkUnmapMemory(dev, mem);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    if (bad) return 1;
    printf("ntvk: ok\n");
    return 0;
}
