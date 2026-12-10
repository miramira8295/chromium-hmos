#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>

static void probe_vulkan(void) {
    printf("=== VULKAN PROBE ===\n");
    void *lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        printf("dlopen(libvulkan.so) failed: %s\n", dlerror());
        return;
    }
    PFN_vkGetInstanceProcAddr getInstProc =
        (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!getInstProc) {
        printf("vkGetInstanceProcAddr missing\n");
        return;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumInstExts =
        (PFN_vkEnumerateInstanceExtensionProperties)getInstProc(
            VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    PFN_vkEnumerateInstanceLayerProperties enumLayers =
        (PFN_vkEnumerateInstanceLayerProperties)getInstProc(
            VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties");
    PFN_vkCreateInstance createInst =
        (PFN_vkCreateInstance)getInstProc(VK_NULL_HANDLE, "vkCreateInstance");

    if (enumLayers) {
        uint32_t lc = 0;
        enumLayers(&lc, NULL);
        printf("Instance layers (%u):\n", lc);
        if (lc > 0) {
            VkLayerProperties *lp = calloc(lc, sizeof(*lp));
            enumLayers(&lc, lp);
            for (uint32_t i = 0; i < lc; ++i) {
                printf("  layer: %s (%s)\n", lp[i].layerName, lp[i].description);
            }
            free(lp);
        }
    }

    uint32_t iec = 0;
    enumInstExts(NULL, &iec, NULL);
    VkExtensionProperties *iexts = calloc(iec ? iec : 1, sizeof(*iexts));
    if (iec) enumInstExts(NULL, &iec, iexts);
    printf("Instance extensions (%u):\n", iec);
    for (uint32_t i = 0; i < iec; ++i) {
        printf("  inst_ext: %s (v%u)\n", iexts[i].extensionName, iexts[i].specVersion);
    }
    free(iexts);

    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci = {0};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = createInst(&ci, NULL, &inst);
    if (r != VK_SUCCESS) {
        app.apiVersion = VK_API_VERSION_1_1;
        r = createInst(&ci, NULL, &inst);
    }
    if (r != VK_SUCCESS) {
        printf("vkCreateInstance failed: %d\n", r);
        return;
    }

    PFN_vkEnumeratePhysicalDevices enumDevs =
        (PFN_vkEnumeratePhysicalDevices)getInstProc(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties getProps =
        (PFN_vkGetPhysicalDeviceProperties)getInstProc(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkEnumerateDeviceExtensionProperties enumDevExts =
        (PFN_vkEnumerateDeviceExtensionProperties)getInstProc(
            inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkDestroyInstance destroyInst =
        (PFN_vkDestroyInstance)getInstProc(inst, "vkDestroyInstance");

    uint32_t dc = 0;
    enumDevs(inst, &dc, NULL);
    VkPhysicalDevice *devs = calloc(dc ? dc : 1, sizeof(*devs));
    if (dc) enumDevs(inst, &dc, devs);
    printf("Physical devices (%u):\n", dc);
    for (uint32_t d = 0; d < dc; ++d) {
        VkPhysicalDeviceProperties p = {0};
        getProps(devs[d], &p);
        printf("  GPU[%u]: name=\"%s\" vendor=0x%x device=0x%x api=%u.%u.%u driverRaw=0x%x (%u.%u.%u)\n",
               d, p.deviceName, p.vendorID, p.deviceID,
               VK_API_VERSION_MAJOR(p.apiVersion),
               VK_API_VERSION_MINOR(p.apiVersion),
               VK_API_VERSION_PATCH(p.apiVersion),
               p.driverVersion,
               VK_API_VERSION_MAJOR(p.driverVersion),
               VK_API_VERSION_MINOR(p.driverVersion),
               VK_API_VERSION_PATCH(p.driverVersion));
        uint32_t dec = 0;
        enumDevExts(devs[d], NULL, &dec, NULL);
        VkExtensionProperties *dexts = calloc(dec ? dec : 1, sizeof(*dexts));
        if (dec) enumDevExts(devs[d], NULL, &dec, dexts);
        printf("  Device extensions (%u):\n", dec);
        const char *interesting[] = {
            "VK_KHR_incremental_present",
            "VK_OHOS_external_memory",
            "VK_OHOS_native_buffer",
            "VK_EXT_queue_family_foreign",
            "VK_KHR_external_memory_fd",
            "VK_KHR_external_fence_fd",
            "VK_KHR_external_semaphore_fd",
            "VK_EXT_multisampled_render_to_single_sampled",
            "VK_KHR_depth_stencil_resolve",
            "VK_EXT_legacy_dithering",
            "VK_KHR_global_priority",
            "VK_EXT_global_priority_query",
            "VK_KHR_dynamic_rendering",
            "VK_KHR_dynamic_rendering_local_read",
            "VK_EXT_swapchain_maintenance1",
            "VK_KHR_swapchain_mutable_format",
            "VK_KHR_shared_presentable_image",
            "VK_EXT_image_drm_format_modifier",
            NULL
        };
        for (int k = 0; interesting[k]; ++k) {
            int found = 0;
            uint32_t ver = 0;
            for (uint32_t i = 0; i < dec; ++i) {
                if (strcmp(dexts[i].extensionName, interesting[k]) == 0) {
                    found = 1;
                    ver = dexts[i].specVersion;
                    break;
                }
            }
            printf("    check %-46s : %s", interesting[k], found ? "YES" : "no");
            if (found) printf(" (v%u)", ver);
            printf("\n");
        }
        printf("  All OHOS/swapchain/present/external/priority/dither/msrt extensions:\n");
        for (uint32_t i = 0; i < dec; ++i) {
            const char *n = dexts[i].extensionName;
            if (strstr(n, "OHOS") || strstr(n, "present") || strstr(n, "swapchain") ||
                strstr(n, "external") || strstr(n, "priority") || strstr(n, "dither") ||
                strstr(n, "multisampled") || strstr(n, "drm") || strstr(n, "sync") ||
                strstr(n, "ycbcr")) {
                printf("    ext: %s (v%u)\n", n, dexts[i].specVersion);
            }
        }
        free(dexts);
    }
    free(devs);
    destroyInst(inst, NULL);
}

static void probe_egl_gles(void) {
    printf("\n=== EGL / GLES PROBE ===\n");
    void *eglLib = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    printf("libEGL.so handle: %p\n", eglLib);
    if (eglLib) {
        const char *syms[] = {
            "eglCreateImageKHR", "eglDestroyImageKHR",
            "eglCreateSyncKHR", "eglDestroySyncKHR",
            "eglClientWaitSyncKHR", "eglWaitSyncKHR",
            "eglGetSyncAttribKHR", "eglDupNativeFenceFDANDROID",
            "eglCreateSync", "eglDestroySync",
            NULL
        };
        for (int i = 0; syms[i]; ++i) {
            printf("  dlsym(libEGL, %-28s) = %s\n", syms[i],
                   dlsym(eglLib, syms[i]) ? "EXPORTED" : "null");
        }
    }
    const char *clientExts = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    printf("EGL client extensions: %s\n", clientExts ? clientExts : "(null)");

    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        printf("eglInitialize failed: 0x%x\n", eglGetError());
        return;
    }
    printf("EGL version: %d.%d | vendor=%s | versionStr=%s\n", maj, min,
           eglQueryString(dpy, EGL_VENDOR), eglQueryString(dpy, EGL_VERSION));
    const char *dpyExts = eglQueryString(dpy, EGL_EXTENSIONS);
    printf("EGL display extensions:\n  %s\n", dpyExts ? dpyExts : "(null)");

    const char *eglChecks[] = {
        "EGL_KHR_gl_colorspace",
        "EGL_EXT_gl_colorspace_bt2020_pq",
        "EGL_EXT_gl_colorspace_bt2020_linear",
        "EGL_EXT_gl_colorspace_bt2020_hlg",
        "EGL_EXT_gl_colorspace_display_p3",
        "EGL_EXT_gl_colorspace_display_p3_passthrough",
        "EGL_EXT_gl_colorspace_scrgb",
        "EGL_KHR_image_base",
        "EGL_EXT_image_dma_buf_import",
        "EGL_EXT_image_dma_buf_import_modifiers",
        "EGL_KHR_fence_sync",
        "EGL_KHR_wait_sync",
        "EGL_ANDROID_native_fence_sync",
        "EGL_KHR_swap_buffers_with_damage",
        "EGL_KHR_partial_update",
        NULL
    };
    for (int i = 0; eglChecks[i]; ++i) {
        int found = dpyExts && strstr(dpyExts, eglChecks[i]) != NULL;
        printf("  egl_check %-44s : %s\n", eglChecks[i], found ? "YES" : "no");
    }

    EGLint cfgAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    if (eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &ncfg) && ncfg > 0) {
        EGLint pbAttribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pbAttribs);
        EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
        if (surf != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT && eglMakeCurrent(dpy, surf, surf, ctx)) {
            printf("GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n",
                   (const char *)glGetString(GL_VENDOR),
                   (const char *)glGetString(GL_RENDERER),
                   (const char *)glGetString(GL_VERSION));
            const char *glExts = (const char *)glGetString(GL_EXTENSIONS);
            const char *glChecks[] = {
                "GL_OES_EGL_image",
                "GL_OES_EGL_image_external",
                "GL_EXT_memory_object",
                "GL_EXT_memory_object_fd",
                "GL_EXT_semaphore",
                "GL_EXT_semaphore_fd",
                "GL_EXT_multisampled_render_to_texture",
                "GL_EXT_shader_framebuffer_fetch",
                "GL_ARM_shader_framebuffer_fetch",
                "GL_KHR_robust_buffer_access_behavior",
                NULL
            };
            for (int i = 0; glChecks[i]; ++i) {
                int found = glExts && strstr(glExts, glChecks[i]) != NULL;
                printf("  gl_check  %-44s : %s\n", glChecks[i], found ? "YES" : "no");
            }
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(dpy, ctx);
            eglDestroySurface(dpy, surf);
        }
    }
    eglTerminate(dpy);
}

int main(void) {
    probe_vulkan();
    probe_egl_gles();
    return 0;
}
