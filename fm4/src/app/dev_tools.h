// Developer settings and switches (FM4EVER_DEV_TOOLS).
//
// In the development build FM4_DEV_CVAR_* defines an ordinary cvar (REXCVAR_DEFINE_*), and
// FM4_DEV_GETENV reads the environment. In the end-user build neither exists: the cvar is a constant
// at its default, under no name the config, the command line or the cvar registry can reach, and
// FM4_DEV_GETENV is null. REXCVAR_GET(name) reads either form, so code using a developer setting
// compiles in both builds; with the constant, the compiler drops the code it guards. (The SDK's
// .debug_only() only marks a cvar; it hides nothing.)
#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

#include <rex/cvar.h>

#if FM4EVER_DEV_TOOLS

#define FM4_DEV_CVAR_BOOL(name, default_val, category, desc) \
  REXCVAR_DEFINE_BOOL(name, default_val, category, desc)
#define FM4_DEV_CVAR_INT32(name, default_val, category, desc) \
  REXCVAR_DEFINE_INT32(name, default_val, category, desc)
#define FM4_DEV_CVAR_DOUBLE(name, default_val, category, desc) \
  REXCVAR_DEFINE_DOUBLE(name, default_val, category, desc)
#define FM4_DEV_CVAR_STRING(name, default_val, category, desc) \
  REXCVAR_DEFINE_STRING(name, default_val, category, desc)
#define FM4_DEV_GETENV(variable) std::getenv(variable)

#else

namespace fm4::dev_tools {
// Swallows a cvar definition's chained calls (.range(), .debug_only()) in the end-user build.
struct NoCvar {
  template <typename... T>
  constexpr const NoCvar& range(T&&...) const { return *this; }
  constexpr const NoCvar& debug_only() const { return *this; }
  template <typename T>
  constexpr const NoCvar& lifecycle(T&&) const { return *this; }
};
}  // namespace fm4::dev_tools

// nodebug: the constant's function (named after a developer setting) gets no debug information, so the name is
// not in the Linux build's line tables either (its ELF keeps them; on Windows they are in the PDB, which never ships).
#define FM4_DEV_CVAR_CONSTANT_(type, name, default_val)                                              \
  [[maybe_unused]] __attribute__((nodebug)) static constexpr type FLAGS_##name##_storage_() { \
    return type(default_val);                                                                        \
  }                                                                                                  \
  [[maybe_unused]] static constexpr ::fm4::dev_tools::NoCvar _fm4_no_cvar_##name =
#define FM4_DEV_CVAR_BOOL(name, default_val, category, desc) \
  FM4_DEV_CVAR_CONSTANT_(bool, name, default_val) ::fm4::dev_tools::NoCvar {}
#define FM4_DEV_CVAR_INT32(name, default_val, category, desc) \
  FM4_DEV_CVAR_CONSTANT_(int32_t, name, default_val) ::fm4::dev_tools::NoCvar {}
#define FM4_DEV_CVAR_DOUBLE(name, default_val, category, desc) \
  FM4_DEV_CVAR_CONSTANT_(double, name, default_val) ::fm4::dev_tools::NoCvar {}
#define FM4_DEV_CVAR_STRING(name, default_val, category, desc) \
  FM4_DEV_CVAR_CONSTANT_(std::string, name, default_val) ::fm4::dev_tools::NoCvar {}
#define FM4_DEV_GETENV(variable) (static_cast<const char*>(nullptr))

#endif
