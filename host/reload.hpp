#pragma once

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "deoxidene/ownership.hpp"
#include "plugin_api.hpp"

namespace deoxidene::host {

struct PluginBuild {
    std::filesystem::path source;
    std::string target;
    std::filesystem::path module;
};

enum class Change { none, activated, source_missing, build_failed, load_failed, missing_entry, invalid_api };

class Reload {
  public:
    explicit Reload(PluginBuild build);
    ~Reload();

    // Single frame thread. The callback must finish all plugin work before returning.
    [[nodiscard]] auto poll() -> Change;
    void update(DeoxState& state) const;

  private:
    struct Module;
    void watch(const PluginBuild& build);

    Box<Module> active_;
    std::mutex mutex_;
    Change change_ = Change::none;
    Box<Module> exchange_;
    std::atomic_bool stop_{false};
    std::thread worker_;  // Join before destroying modules or the mutex.
};

}  // namespace deoxidene::host
