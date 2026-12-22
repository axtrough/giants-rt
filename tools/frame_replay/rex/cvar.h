#pragma once
// Stand-in for the SDK's settings: plain variables.
#include <cstdint>
#include <string>
namespace rex::cvar {
enum class Lifecycle { kHotReload };
struct Entry {
  Entry lifecycle(Lifecycle) { return *this; }
};
}  // namespace rex::cvar
#define REPLAY_CVAR(type, name, value) \
  type FLAG_##name = value;            \
  static rex::cvar::Entry entry_##name = rex::cvar::Entry()
#define REXCVAR_DEFINE_BOOL(name, value, group, text) REPLAY_CVAR(bool, name, value)
#define REXCVAR_DEFINE_INT32(name, value, group, text) REPLAY_CVAR(int32_t, name, value)
#define REXCVAR_DEFINE_DOUBLE(name, value, group, text) REPLAY_CVAR(double, name, value)
#define REXCVAR_DEFINE_STRING(name, value, group, text) REPLAY_CVAR(std::string, name, value)
#define REXCVAR_GET(name) FLAG_##name
