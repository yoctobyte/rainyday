/* notvk: NOT's vulkan-1.dll (round 3, 12-16): Vulkan's loader as on a Windows machine with no Vulkan driver.
   NOT has no Vulkan (a host Vulkan through not-gpu would be its own ticket); programs that import vulkan-1.dll
   (mpv: libplacebo's Vulkan output) still load, and Vulkan, asked, says what Khronos's loader says with no
   driver: vkCreateInstance VK_ERROR_INCOMPATIBLE_DRIVER, no extensions, no layers, version 1.0. Every other
   entry point is only reachable through an instance, which there never is: those answer as for none. */
#include <stdint.h>
#include <string.h>
#include <windows.h>

typedef int32_t VkResult;
#define VK_SUCCESS 0
#define VK_ERROR_INITIALIZATION_FAILED (-3)
#define VK_ERROR_INCOMPATIBLE_DRIVER (-9)
#define VKAPI __stdcall
typedef void (VKAPI *PFN_vkVoidFunction)(void);

VkResult VKAPI vkCreateInstance(const void *info, const void *alloc, void **instance)
{
    (void)info; (void)alloc;
    if (instance)
        *instance = 0;
    return VK_ERROR_INCOMPATIBLE_DRIVER;
}
void VKAPI vkDestroyInstance(void *instance, const void *alloc) { (void)instance; (void)alloc; }
VkResult VKAPI vkEnumerateInstanceExtensionProperties(const char *layer, uint32_t *n, void *props)
{
    (void)layer; (void)props;
    if (n)
        *n = 0;
    return VK_SUCCESS;
}
VkResult VKAPI vkEnumerateInstanceLayerProperties(uint32_t *n, void *props)
{
    (void)props;
    if (n)
        *n = 0;
    return VK_SUCCESS;
}
VkResult VKAPI vkEnumerateInstanceVersion(uint32_t *v)
{
    if (v)
        *v = 1u << 22;   /* (VK_API_VERSION_1_0) */
    return VK_SUCCESS;
}

/* (through an instance only: none is ever made) */
VkResult VKAPI vkEnumeratePhysicalDevices(void *instance, uint32_t *n, void **devs)
{
    (void)instance; (void)devs;
    if (n)
        *n = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}
void VKAPI vkGetPhysicalDeviceProperties(void *dev, void *props) { (void)dev; (void)props; }
void VKAPI vkGetPhysicalDeviceProperties2(void *dev, void *props) { (void)dev; (void)props; }
VkResult VKAPI vkGetPhysicalDeviceDisplayPropertiesKHR(void *dev, uint32_t *n, void *props)
{
    (void)dev; (void)props;
    if (n)
        *n = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI vkGetPhysicalDeviceDisplayPlanePropertiesKHR(void *dev, uint32_t *n, void *props)
{
    (void)dev; (void)props;
    if (n)
        *n = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI vkGetDisplayPlaneSupportedDisplaysKHR(void *dev, uint32_t plane, uint32_t *n, void *displays)
{
    (void)dev; (void)plane; (void)displays;
    if (n)
        *n = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI vkGetDisplayModePropertiesKHR(void *dev, uint64_t display, uint32_t *n, void *props)
{
    (void)dev; (void)display; (void)props;
    if (n)
        *n = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI vkCreateDisplayPlaneSurfaceKHR(void *instance, const void *info, const void *alloc, uint64_t *surface)
{
    (void)instance; (void)info; (void)alloc;
    if (surface)
        *surface = 0;
    return VK_ERROR_INITIALIZATION_FAILED;
}

/* the global entry points, by name (instance NULL), as the loader gives them; nothing for an instance's */
PFN_vkVoidFunction VKAPI vkGetInstanceProcAddr(void *instance, const char *name)
{
    static const struct { const char *n; PFN_vkVoidFunction f; } g[] = {
        { "vkCreateInstance", (PFN_vkVoidFunction)vkCreateInstance },
        { "vkEnumerateInstanceExtensionProperties", (PFN_vkVoidFunction)vkEnumerateInstanceExtensionProperties },
        { "vkEnumerateInstanceLayerProperties", (PFN_vkVoidFunction)vkEnumerateInstanceLayerProperties },
        { "vkEnumerateInstanceVersion", (PFN_vkVoidFunction)vkEnumerateInstanceVersion },
        { "vkGetInstanceProcAddr", (PFN_vkVoidFunction)vkGetInstanceProcAddr },
    };
    if (instance || !name)
        return 0;
    for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++)
        if (!strcmp(name, g[i].n))
            return g[i].f;
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(h);
    return TRUE;
}
