/* Stands in for `rexglue codegen <manifest>` in a cross build (the Linux build).
 *
 * fm4\generated\rexglue.cmake runs the SDK's code generator before the game code compiles. In a cross build that
 * generator is a Linux program, which cannot run here, and the generated code is the same for every target: the
 * Windows build writes it into fm4\generated. This program writes nothing; it only checks that the generated code
 * is there and newer than the manifest, and says so if it is not. Built by Build-Linux.ps1 with the host compiler.
 *
 *   fm4-codegen-check codegen <path>\fm4_manifest.toml
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char** argv) {
  if (argc != 3 || strcmp(argv[1], "codegen") != 0) {
    fprintf(stderr, "fm4-codegen-check: usage: fm4-codegen-check codegen <fm4_manifest.toml>\n");
    return 2;
  }
  const char* manifest = argv[2];
  char stamp[4096];
  const char* slash = strrchr(manifest, '/');
  const char* bslash = strrchr(manifest, '\\');
  if (bslash && (!slash || bslash > slash)) slash = bslash;
  const size_t dir = slash ? (size_t)(slash - manifest + 1) : 0;
  if (dir + 64 > sizeof(stamp)) return 2;
  memcpy(stamp, manifest, dir);
  strcpy(stamp + dir, "generated/default/codegen.build.stamp");
  struct stat m, s;
  if (stat(manifest, &m) != 0) {
    fprintf(stderr, "fm4-codegen-check: no manifest %s\n", manifest);
    return 1;
  }
  if (stat(stamp, &s) != 0 || s.st_mtime < m.st_mtime) {
    fprintf(stderr,
            "fm4-codegen-check: the generated code (%s) is missing or older than the manifest: build the Windows "
            "game (out\\fm4) first, which runs the code generator\n",
            stamp);
    return 1;
  }
  printf("fm4-codegen-check: the generated code is current (written by the Windows build)\n");
  return 0;
}
