# A patch to AMD FidelityFX SDK 1.1.4's Vulkan backend (sdk/src/backends/vk/ffx_vk.cpp, MIT licence,
# Copyright (c) Advanced Micro Devices, Inc.; its licence header is kept in the copy), applied at
# configure time to a copy in the build tree. Tools\fidelityfx-vk stays as downloaded.
#
# The fault (FSR 3.1 on the Steam Deck): CreateBackendContextVK maps its arrays into
# the scratch memory the application gives it - the backend's own state, then the GPU jobs, resource
# views, staging ring, pipeline layouts, resources and effect contexts - each array's size rounded up
# to 4 bytes only. BackendContext_VK::EffectContext is `alignas(32)`, so the compiler writes its
# fields with aligned 16-byte stores (movdqa). Where the array lands depends on the sizes before it,
# and those hold wchar_t names (2 bytes on Windows, 4 on Linux): on Windows it happens to land
# aligned, on Linux it does not, and the first context's set-up faults (a general-protection fault,
# reported as a read of address 0).
#
# The patch: (1) ffxGetScratchMemorySizeVK asks for alignof(EffectContext) bytes more; (2) before the
# effect-context array is mapped, the running pointer is rounded up to alignof(EffectContext). Where
# the pointer was aligned already (the Windows layout), nothing moves. Every edit must match exactly
# once, or configuring stops.

# One edit: `from` must occur exactly once in the text (no list arguments: the C code holds semicolons).
function(_fm4_ffx_vk_edit text_var from to)
    set(text "${${text_var}}")
    string(FIND "${text}" "${from}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "ffx_vk.cpp: an edit of vulkan/ffx_vk_align.cmake no longer matches: ${from}")
    endif()
    string(FIND "${text}" "${from}" at_last REVERSE)
    if(NOT at EQUAL at_last)
        message(FATAL_ERROR "ffx_vk.cpp: an edit of vulkan/ffx_vk_align.cmake matches more than once: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" text "${text}")
    set(${text_var} "${text}" PARENT_SCOPE)
endfunction()

function(fm4_ffx_vk_aligned_copy source copy)
    file(READ ${source} text)
    # (1) the scratch size, with room for the alignment
    _fm4_ffx_vk_edit(text
        "    return FFX_ALIGN_UP(sizeof(BackendContext_VK) + extensionPropArraySize"
        "    return FFX_ALIGN_UP(alignof(BackendContext_VK::EffectContext) /* FM4ever: room to align the effect contexts */ + sizeof(BackendContext_VK) + extensionPropArraySize")
    # (2) the effect-context array aligned for its type
    _fm4_ffx_vk_edit(text
        "        backendContext->pEffectContexts = (BackendContext_VK::EffectContext*)pMem;"
        "        pMem = (uint8_t*)(((uintptr_t)pMem + alignof(BackendContext_VK::EffectContext) - 1) & ~(uintptr_t)(alignof(BackendContext_VK::EffectContext) - 1));  // FM4ever: aligned for its type\n        backendContext->pEffectContexts = (BackendContext_VK::EffectContext*)pMem;")
    set(old "")
    if(EXISTS ${copy})
        file(READ ${copy} old)
    endif()
    if(NOT old STREQUAL text)
        file(WRITE ${copy} "${text}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source} ${CMAKE_CURRENT_FUNCTION_LIST_FILE})
endfunction()