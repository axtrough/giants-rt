#pragma once
// Stand-in for the SDK's log: standard output.
#include <cstdio>
#include <format>
#define REXLOG_INFO(...) std::puts(std::format(__VA_ARGS__).c_str())
#define REXLOG_WARN(...) std::puts(("WARNING " + std::format(__VA_ARGS__)).c_str())
#define REXLOG_ERROR(...) std::puts(("ERROR " + std::format(__VA_ARGS__)).c_str())
