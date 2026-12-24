// A snapshot of the whole running game: a save that brings everything back.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace giantsrecomp {

struct State;  // about 500 MB

// The game's main thread, at the start of the script system's update (where_hook.cpp), once a frame. Both return nothing when
// it is done, otherwise why not and nothing has changed; "busy..." says that one of the next frames may do.
std::string TakeState(uint8_t* base, std::shared_ptr<const State>& taken);
std::string RestoreState(uint8_t* base, const State& state);

// On any other thread. False or nothing if it fails; an older file stays then.
bool WriteState(const State& state, const std::filesystem::path& path);
std::shared_ptr<const State> ReadState(const std::filesystem::path& path);

}  // namespace giantsrecomp
