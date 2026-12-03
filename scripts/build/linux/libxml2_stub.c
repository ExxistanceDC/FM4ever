/* A stand-in libxml2.so.2 for the Linux game-code kit's lld (scripts\build\linux\Build-LinuxSetup.ps1).

   LLVM's Linux lld names libxml2.so.2 among its libraries and binds every symbol at start (BIND_NOW), but only its
   Windows linker (lld-link, merging manifests) ever calls libxml2; the kit runs lld as ld.lld, the ELF linker. A
   distribution without that library (or with only libxml2 2.14's libxml2.so.16) would stop lld before it starts.
   This file defines the 16 names lld imports, under the versions it asks for (libxml2_stub.map), and traps if one
   is ever called. It sits in the kit's lib/, which lld's run path ($ORIGIN/../lib) searches first. */

#define TRAP(name) \
  void name(void) { __builtin_trap(); }

TRAP(xmlAddChild)
TRAP(xmlCopyNamespace)
TRAP(xmlDocDumpFormatMemoryEnc)
TRAP(xmlDocGetRootElement)
TRAP(xmlDocSetRootElement)
TRAP(xmlFreeDoc)
TRAP(xmlFreeNode)
TRAP(xmlFreeNs)
TRAP(xmlNewDoc)
TRAP(xmlNewNs)
TRAP(xmlNewProp)
TRAP(xmlReadMemory)
TRAP(xmlSetGenericErrorFunc)
TRAP(xmlStrdup)
TRAP(xmlUnlinkNode)

/* A variable in libxml2 (the free function's pointer), not a function. */
void* xmlFree = 0;
