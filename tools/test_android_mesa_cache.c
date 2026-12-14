// Where vk_android_load points Mesa's shader cache before a custom driver loads (runtime/nvn/vulkan/android_driver.c):
// the app cache path from SDL, unless a cache path is already set, a custom driver is not selected or the path is empty.
// SDL and adrenotools are replaced here. Build on Android/ARM64 with the runtime's flags, linking android_driver.c and
// volk.c, e.g.: clang -std=gnu11 -DVK_NO_PROTOTYPES -DVK_USE_PLATFORM_ANDROID_KHR -I<headers> -Iruntime -Iruntime/nvn
// -Iruntime/nvn/vulkan tools/test_android_mesa_cache.c runtime/nvn/vulkan/android_driver.c <headers>/volk.c -ldl
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <volk.h>
#include <adrenotools/driver.h>
#include <SDL3/SDL_system.h>

void vk_android_load(void);

static const char *path;
static const char *want;
static unsigned calls;

const char *SDL_GetAndroidCachePath(void) {
    calls++;
    return path;
}

void rt_fatal_message(const char *format, ...) {
    fprintf(stderr, "%s\n", format);
    abort();
}

static void verify(void) {
    const char *got = getenv("MESA_SHADER_CACHE_DIR");
    assert((!got && !want) || (got && want && !strcmp(got, want)));
}

// The variable is already set when the driver is opened.
void *adrenotools_open_libvulkan(int mode, int flags, const char *tmp, const char *hooks, const char *dir,
                                 const char *name, const char *redirect, void **mapping) {
    (void)mode, (void)flags, (void)tmp, (void)hooks, (void)dir, (void)name, (void)redirect, (void)mapping;
    verify();
    return NULL;
}

static void scenario(const char *label, const char *driver, const char *hooks, const char *cache, const char *var,
                     const char *custom, const char *expected, unsigned count) {
    static const char *vars[] = {"MESA_SHADER_CACHE_DIR", "MESA_GLSL_CACHE_DIR", "XDG_CACHE_HOME",
                                 "LARECOMP_NATIVE_LIB_DIR", "LARECOMP_VK_DRIVER"};
    for (unsigned i = 0; i < sizeof vars / sizeof vars[0]; i++) unsetenv(vars[i]);
    if (driver) setenv("LARECOMP_VK_DRIVER", driver, 1);
    if (hooks) setenv("LARECOMP_NATIVE_LIB_DIR", hooks, 1);
    if (var) setenv(var, custom, 1);
    path = cache;
    calls = 0;
    want = expected;
    vk_android_load();
    verify();
    assert(calls == count);
    if (var) assert(!strcmp(getenv(var), custom));
    printf("PASS %s\n", label);
}

int main(void) {
    const char *d = "/driver/libvulkan_radeon.so", *h = "/hooks", *p = "/app/cache";
    scenario("custom default", d, h, p, NULL, NULL, p, 1);
    scenario("system default", "", h, p, NULL, NULL, NULL, 0);
    scenario("driver unset", NULL, h, p, NULL, NULL, NULL, 0);
    scenario("hooks unavailable", d, NULL, p, NULL, NULL, NULL, 0);
    scenario("cache unavailable", d, h, NULL, NULL, NULL, NULL, 1);
    scenario("empty path", d, h, "", NULL, NULL, NULL, 1);
    scenario("Mesa override", d, h, p, "MESA_SHADER_CACHE_DIR", "/my/mesa", "/my/mesa", 0);
    scenario("legacy override", d, h, p, "MESA_GLSL_CACHE_DIR", "/my/glsl", NULL, 0);
    scenario("XDG override", d, h, p, "XDG_CACHE_HOME", "/my/xdg", NULL, 0);
    return 0;
}
