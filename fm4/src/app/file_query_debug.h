#pragma once

namespace rex::filesystem {
class VirtualFileSystem;
}

namespace fm4::file_query_debug {

// Development build only: the SDK's file-attribute cache (NtQueryFullAttributesFile,
// SDK patch 92) switched off or into its verify mode, and a trace of every query. Does nothing in
// the end-user build. Call before the guest runs.
void Install(rex::filesystem::VirtualFileSystem* vfs);

}  // namespace fm4::file_query_debug
