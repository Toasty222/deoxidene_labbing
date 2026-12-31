#include "reload.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <cerrno>
#include <dlfcn.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#endif
#endif

#include "deoxidene/result.hpp"

namespace deoxidene::host {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

// Inherit the terminal for build diagnostics. Pass paths as arguments without a shell.
auto compile(const char* target) -> bool {
#ifdef _WIN32
    const auto cmake = fs::path{DEOX_CMAKE}.wstring();
    const auto program = L"\"" + cmake + L"\"";
    const auto directory = L"\"" + fs::path{DEOX_BUILD}.wstring() + L"\"";
    const auto name = fs::path{target}.wstring();
    const auto config = fs::path{DEOX_CONFIG}.wstring();
    const auto args = std::to_array<const wchar_t*>({program.c_str(), L"--build", directory.c_str(), L"--target",
                                                      name.c_str(), L"--config", config.c_str(), nullptr});
    return _wspawnv(_P_WAIT, cmake.c_str(), args.data()) == 0;
#else
    auto values = std::to_array<std::string>(
        {DEOX_CMAKE, "--build", DEOX_BUILD, "--target", target, "--config", DEOX_CONFIG});
    std::array<char*, values.size() + 1> args{};
    std::ranges::transform(values, args.begin(), [](std::string& value) { return value.data(); });
    pid_t child{};
#ifdef __APPLE__
    char** env = *_NSGetEnviron();
#else
    char** env = environ;
#endif
    if (posix_spawn(&child, DEOX_CMAKE, nullptr, nullptr, args.data(), env) != 0) {
        return false;
    }
    int status{};
    while (waitpid(child, &status, 0) == -1) {
        if (errno != EINTR) {
            return false;
        }
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

}  // namespace

struct Reload::Module {
    fs::path path;
#ifdef _WIN32
    HMODULE handle{};
#else
    void* handle{};
#endif
    const DeoxPluginApi* api{};

    Module() = default;
    Module(const Module&) = delete;
    Module(Module&&) = delete;
    auto operator=(const Module&) -> Module& = delete;
    auto operator=(Module&&) -> Module& = delete;

    ~Module() {
        if (handle) {
#ifdef _WIN32
            FreeLibrary(handle);
#else
            dlclose(handle);
#endif
        }
        if (!path.empty()) {
            std::error_code error;
            fs::remove(path, error);
        }
    }

    auto load(const fs::path& binary, unsigned generation) -> Result<void, Change> {
#ifdef _WIN32
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        auto copy = binary;
        copy.replace_extension("." + std::to_string(pid) + ".gen" + std::to_string(generation) +
                               binary.extension().string());
        std::error_code error;
        if (!fs::copy_file(binary, copy, error)) {
            std::cerr << "Plugin copy failed: " << error.message() << '\n';
            return Fail(Change::load_failed);
        }
        path = std::move(copy);
#ifdef _WIN32
        handle = LoadLibraryW(path.c_str());
        if (!handle) {
            const auto code = GetLastError();
            std::cerr << "LoadLibrary failed: " << code << '\n';
            return Fail(Change::load_failed);
        }
        const auto symbol = GetProcAddress(handle, "deox_plugin_api");
#else
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            std::cerr << "dlopen failed: " << dlerror() << '\n';
            return Fail(Change::load_failed);
        }
        const auto symbol = dlsym(handle, "deox_plugin_api");
#endif
        if (!symbol) {
            return Fail(Change::missing_entry);
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): The OS loader returns an untyped symbol.
        const auto entry = reinterpret_cast<DeoxPluginEntry>(symbol);
        api = entry();
        if (!api || api->abi != kDeoxAbi || !api->update) {
            return Fail(Change::invalid_api);
        }
        return {};
    }
};

Reload::Reload(PluginBuild build)
    : worker_([this, build = std::move(build)] { watch(build); }) {}

Reload::~Reload() {
    stop_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void Reload::watch(const PluginBuild& build) {
    std::optional<fs::file_time_type> seen;
    unsigned generation = 0;
    for (; !stop_.load(); std::this_thread::sleep_for(100ms)) {
        Box<Module> retired;
        {
            const std::scoped_lock lock{mutex_};
            if (change_ != Change::none) {
                continue;
            }
            retired = std::move(exchange_);
        }
        retired.reset();  // Unload off the frame thread, outside the lock.

        std::error_code error;
        const auto time = fs::last_write_time(build.source, error);
        if (seen == time) {
            continue;
        }
        seen = time;
        auto candidate = make_box<Module>();
        Change result = Change::source_missing;
        if (!error) {
            if (compile(build.target.c_str())) {
                const auto loaded = candidate->load(build.module, ++generation);
                result = loaded ? Change::activated : loaded.error();
            } else {
                result = Change::build_failed;
            }
        }
        // If another edit arrived during compilation, build the latest source.
        if (stop_.load() || fs::last_write_time(build.source, error) != time) {
            continue;
        }
        const std::scoped_lock lock{mutex_};
        if (result == Change::activated) {
            exchange_ = std::move(candidate);
        }
        change_ = result;
    }
}

auto Reload::poll() -> Change {
    const std::unique_lock lock{mutex_, std::try_to_lock};
    if (!lock) {
        return Change::none;
    }
    const auto result = std::exchange(change_, Change::none);
    if (result == Change::activated) {
        active_.swap(exchange_);
    }
    return result;
}

void Reload::update(DeoxState& state) const {
    if (active_) {
        active_->api->update(&state);
    }
}

}  // namespace deoxidene::host
