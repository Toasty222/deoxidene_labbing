#pragma once

#include <cstdint>

#ifdef _WIN32
#define DEOX_EXPORT extern "C" __declspec(dllexport)
#else
#define DEOX_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Bump the ABI for any change to the state layout or update signature.
inline constexpr std::uint32_t kDeoxAbi = 1;

struct DeoxState {
    std::uint64_t frames;
    std::int64_t total;
};

struct DeoxPluginApi {
    std::uint32_t abi;
    void (*update)(DeoxState*) noexcept;
};

using DeoxPluginEntry = const DeoxPluginApi* (*)() noexcept;
