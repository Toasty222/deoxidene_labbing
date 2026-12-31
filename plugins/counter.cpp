#include "plugin_api.hpp"

namespace {

// Change this value and save while the host runs.
constexpr int kStep = 1;

void update(DeoxState* state) noexcept {
    state->total += kStep;
}

constexpr DeoxPluginApi api{.abi = kDeoxAbi, .update = update};

}  // namespace

DEOX_EXPORT const DeoxPluginApi* deox_plugin_api() noexcept {
    return &api;
}
