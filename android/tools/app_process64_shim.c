/*
 * WSA-Next guest ARM64 app_process64 shim.
 * Preserves native_bridge_post_init() startup while exporting FindNamespaceByClassLoader
 * via dlopen("libdl_android.so") + android_get_exported_namespace("default"), so bundled
 * arm64 WebViews (e.g. Alipay/Ant mywebview) can resolve their platform support library
 * under Berberis on Android 12+.
 */

#include <dlfcn.h>
#include <stddef.h>

typedef void* (*get_exported_ns_fn)(const char*);
extern void native_bridge_post_init(void);

__attribute__((visibility("default")))
void* FindNamespaceByClassLoader(void* env, void* class_loader) {
  (void)env;
  (void)class_loader;
  static void* cached_ns = NULL;
  if (cached_ns != NULL) {
    return cached_ns;
  }
  void* handle = dlopen("libdl_android.so", RTLD_NOW);
  if (handle == NULL) {
    return NULL;
  }
  get_exported_ns_fn fn =
      (get_exported_ns_fn)dlsym(handle, "android_get_exported_namespace");
  if (fn == NULL) {
    return NULL;
  }
  cached_ns = fn("default");
  return cached_ns;
}

int main(void) {
  native_bridge_post_init();
  return 0;
}
