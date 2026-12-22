#include <errno.h>
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef void (*BanjoVkVoidFunction)(void);

static int g_banjo_vk_reported;

static void BanjoVkReport(const char *entry, const char *name) {
  if (g_banjo_vk_reported)
    return;
  g_banjo_vk_reported = 1;
  fprintf(stderr, "[vulkan] %s(%s): this build has no Vulkan driver (REXGLUE_SWITCH_NVK OFF); use banjo_renderer = "
                  "\"renut\" with renut_gpu_backend = \"deko3d\"\n",
          entry, name ? name : "");
}

BanjoVkVoidFunction vkGetInstanceProcAddr(void *instance, const char *name) {
  (void)instance;
  BanjoVkReport("vkGetInstanceProcAddr", name);
  return NULL;
}

void vkDestroyInstance(void *instance, const void *allocator) {
  (void)instance;
  (void)allocator;
}

int32_t vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *supported_version) {
  (void)supported_version;
  BanjoVkReport("vk_icdNegotiateLoaderICDInterfaceVersion", NULL);
  return -9;
}

BanjoVkVoidFunction vk_icdGetInstanceProcAddr(void *instance, const char *name) {
  (void)instance;
  BanjoVkReport("vk_icdGetInstanceProcAddr", name);
  return NULL;
}

int posix_memalign(void **result, size_t alignment, size_t size) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment % sizeof(void *) != 0)
    return EINVAL;
  void *p = memalign(alignment, size);
  if (!p && size != 0)
    return ENOMEM;
  *result = p;
  return 0;
}
