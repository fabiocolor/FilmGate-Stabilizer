/* Load, unload and exit, the way Resolve's plugin scanner does on Linux.
 *
 *   cc -O1 -o unload_test ofx/tests/unload_test.c -ldl
 *   ./unload_test path/to/FilmGateStabilizer.ofx    # exit code 0 expected
 *
 * A build that leaves its static destructors registered after unloading crashes here
 * (exit code 139), and Resolve then leaves the plugin out of its list.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  const char* api;
  int version;
  const char* id;
  unsigned major, minor;
  void (*setHost)(void*);
  int (*mainEntry)(const char*, const void*, void*, void*);
} Plugin;

int main(int argc, char** argv) {
  if (argc != 2) { fprintf(stderr, "usage: unload_test PLUGIN.ofx\n"); return 2; }
  void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
  int (*count)(void) = (int (*)(void))dlsym(lib, "OfxGetNumberOfPlugins");
  Plugin* (*get)(int) = (Plugin* (*)(int))dlsym(lib, "OfxGetPlugin");
  if (!count || !get || count() != 1 || !get(0)) { fprintf(stderr, "plugin entry points missing\n"); return 2; }
  printf("%s %u.%u\n", get(0)->id, get(0)->major, get(0)->minor);
  dlclose(lib);
  fflush(stdout);
  exit(0);
}
