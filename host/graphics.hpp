#pragma once

#include <cstdint>
#include <optional>
#include "deoxidene/ownership.hpp"

namespace deoxidene::host {

enum class Present { shown, skipped, failed };

// The window, presentation surface and device all live on the host thread.
class Graphics {
  public:
    Graphics();
    ~Graphics();
    Graphics(const Graphics&) = delete;
    Graphics(Graphics&&) = delete;
    auto operator=(const Graphics&) -> Graphics& = delete;
    auto operator=(Graphics&&) -> Graphics& = delete;

    [[nodiscard]] auto initialize() -> bool;
    [[nodiscard]] auto poll_close() const -> bool;
    void set_status(unsigned native_gen, std::optional<unsigned> script_gen);
    [[nodiscard]] auto present(std::int64_t total) -> Present;

  private:
    struct Window;
    Box<Window> window_;
};

}  // namespace deoxidene::host
