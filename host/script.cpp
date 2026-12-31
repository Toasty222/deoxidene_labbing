#include "script.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <memory>
#include <utility>

#include <quickjs.h>

namespace deoxidene::host {
using namespace std::chrono_literals;
using Status = Result<void, std::string>;

namespace {
constexpr std::streamoff kSourceLimit = 1'048'576;
constexpr std::size_t kHeapLimit = 8'388'608;

auto timeout() -> Status {
    return Fail(std::string{"Script frame budget exhausted"});
}

auto total_bytes(DeoxState& state) noexcept -> std::uint8_t* {
    void* storage = &state.total;
    return static_cast<std::uint8_t*>(storage);
}
}  // namespace

struct CounterScript::Engine {
    Clock::time_point deadline{};
    std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)> runtime{JS_NewRuntime(), JS_FreeRuntime};
    std::unique_ptr<JSContext, decltype(&JS_FreeContext)> context{nullptr, JS_FreeContext};
    JSValue callback = JS_UNDEFINED;
    JSValue buffer = JS_UNDEFINED;
    JSValue view = JS_UNDEFINED;

    // QuickJS keeps this address as the interrupt handler's opaque argument.
    Engine() = default;
    Engine(const Engine&) = delete;
    Engine(Engine&&) = delete;
    auto operator=(const Engine&) -> Engine& = delete;
    auto operator=(Engine&&) -> Engine& = delete;

    ~Engine() {
        if (context) {
            JS_FreeValue(context.get(), view);
            JS_FreeValue(context.get(), buffer);
            JS_FreeValue(context.get(), callback);
        }
    }

    auto exception() -> Status {
        auto* ctx = context.get();
        const auto error = JS_GetException(ctx);
        const auto* message = JS_ToCString(ctx, error);
        std::string text = message ? message : "QuickJS exception";
        JS_FreeCString(ctx, message);
        JS_FreeValue(ctx, error);
        return Fail(std::move(text));
    }

    auto load(const std::filesystem::path& file, DeoxState& state, Clock::time_point until) -> Status {
        deadline = until;
        std::ifstream input(file, std::ios::binary | std::ios::ate);
        const std::streamoff size = input.tellg();
        if (size < 0 || size > kSourceLimit) {
            return Fail(std::string{"Cannot read script or source exceeds 1 MiB"});
        }
        std::string code(static_cast<std::size_t>(size), '\0');
        if (!input.seekg(0).read(code.data(), size)) {
            return Fail(std::string{"Cannot read script"});
        }
        code += "\n;typeof update === 'function' ? update : undefined;";

        if (!runtime) {
            return Fail(std::string{"Cannot create QuickJS runtime"});
        }
        JS_SetMemoryLimit(runtime.get(), kHeapLimit);
        JS_SetInterruptHandler(runtime.get(), [](JSContext*, void* opaque) -> int {
            return Clock::now() >= static_cast<Engine*>(opaque)->deadline;
        }, this);
        if (Clock::now() >= deadline) {
            return timeout();
        }
        context.reset(JS_NewContext(runtime.get()));
        auto* ctx = context.get();
        if (!ctx) {
            return Fail(std::string{"Cannot create QuickJS context"});
        }
        callback = JS_Eval(ctx, code.c_str(), code.size(), "counter.js", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
        if (JS_IsException(callback)) {
            return exception();
        }
        if (!JS_IsFunction(ctx, callback)) {
            return Fail(std::string{"Define a synchronous update(total, frame) function"});
        }

        // Null reallocator and zero max length borrow just the total, never the frame counter.
        buffer = JS_NewArrayBuffer(ctx, total_bytes(state), sizeof(state.total), 0, nullptr, nullptr, false);
        if (JS_IsException(buffer)) {
            return exception();
        }
        view = JS_NewTypedArray(ctx, 1, &buffer, JS_TYPED_ARRAY_BIG_INT64);
        if (JS_IsException(view)) {
            return exception();
        }
        return {};
    }

    auto update(DeoxState& state, Clock::time_point until) -> Status {
        deadline = until;
        if (Clock::now() >= deadline) {
            return timeout();
        }
        const auto before = state.total;
        auto* ctx = context.get();
        const auto frame = JS_NewBigUint64(ctx, state.frames);
        if (JS_IsException(frame)) {
            return exception();
        }
        std::array<JSValue, 2> args{view, frame};
        const auto result = JS_Call(ctx, callback, JS_UNDEFINED, 2, args.data());
        JS_FreeValue(ctx, frame);
        Status status{};
        std::size_t length{};
        // Leave headroom for the next native increment and signed step display.
        constexpr auto limit = INT64_MAX / 2;
        if (JS_IsException(result)) {
            status = exception();
        } else if (!JS_IsUndefined(result) || JS_IsJobPending(runtime.get())) {
            status = Fail(std::string{"update must be synchronous and return undefined"});
        } else if (JS_GetArrayBuffer(ctx, &length, buffer) != total_bytes(state) ||
                   length != sizeof(state.total) || state.total < -limit || state.total > limit) {
            status = Fail(std::string{"Invalid counter buffer or total outside the supported range"});
        }
        JS_FreeValue(ctx, result);
        // Short callbacks and native built-ins may finish without an interrupt check.
        if (Clock::now() >= deadline) {
            status = timeout();
        }
        if (!status) {
            state.total = before;
        }
        return status;
    }
};

CounterScript::CounterScript(DeoxState& state, std::filesystem::path source)
    : state_(state), source_(std::move(source)) {}

CounterScript::~CounterScript() = default;

auto CounterScript::tick(Window window) -> Status {
    const auto [now, deadline] = window;
    if (Clock::now() >= deadline) {
        return timeout();
    }
    Status edit{};
    if (now >= next_poll_) {
        next_poll_ = now + 100ms;
        std::error_code error;
        const auto modified = std::filesystem::last_write_time(source_, error);
        if (seen_ != modified) {
            seen_ = modified;
            auto candidate = make_box<Engine>();
            edit = error ? Fail(error.message()) : candidate->load(source_, state_, deadline);
            if (edit) {
                edit = candidate->update(state_, deadline);
            }
            if (edit) {
                active_ = std::move(candidate);
                ++generation_;
                return {};
            }
        }
    }
    if (Clock::now() >= deadline) {
        // Keep the previous engine available for the next frame.
        return timeout();
    }
    if (active_) {
        auto result = active_->update(state_, deadline);
        if (!result) {
            active_.reset();
            return result;
        }
    }
    return edit;
}

}  // namespace deoxidene::host
