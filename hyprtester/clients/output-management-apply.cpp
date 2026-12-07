#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include <poll.h>

#include <wayland-client.h>
#include <wayland.hpp>
#include <wlr-output-management-unstable-v1.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

struct SHead {
    CSharedPointer<CCZwlrOutputHeadV1> resource;
    std::string                        name;
    bool                               enabled = false;
};

struct SState {
    wl_display*                                     display = nullptr;
    CSharedPointer<CCWlRegistry>                    registry;
    CSharedPointer<CCZwlrOutputManagerV1>           manager;
    std::vector<CSharedPointer<SHead>>              heads;
    std::vector<CSharedPointer<CCZwlrOutputModeV1>> modes;
    uint32_t                                        serial = 0;
    bool                                            done   = false;
};

enum eOutcome : uint8_t {
    OUTCOME_PENDING,
    OUTCOME_SUCCEEDED,
    OUTCOME_FAILED,
    OUTCOME_CANCELLED,
};

static bool bindManager(SState& state) {
    state.registry = makeShared<CCWlRegistry>(rc<wl_proxy*>(wl_display_get_registry(state.display)));
    state.registry->setGlobal([&state](CCWlRegistry* registry, uint32_t name, const char* interface, uint32_t version) {
        if (std::string_view{interface} != "zwlr_output_manager_v1")
            return;

        state.manager = makeShared<CCZwlrOutputManagerV1>(
            rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), name, &zwlr_output_manager_v1_interface, std::min(version, 2U))));
        state.manager->setHead([&state](CCZwlrOutputManagerV1*, wl_proxy* resource) {
            const auto HEAD = makeShared<SHead>();
            HEAD->resource  = makeShared<CCZwlrOutputHeadV1>(resource);
            auto* head      = HEAD.get();

            HEAD->resource->setName([head](CCZwlrOutputHeadV1*, const char* name) { head->name = name; });
            HEAD->resource->setEnabled([head](CCZwlrOutputHeadV1*, int32_t enabled) { head->enabled = enabled; });
            HEAD->resource->setMode([&state](CCZwlrOutputHeadV1*, wl_proxy* mode) { state.modes.emplace_back(makeShared<CCZwlrOutputModeV1>(mode)); });
            state.heads.emplace_back(HEAD);
        });
        state.manager->setDone([&state](CCZwlrOutputManagerV1*, uint32_t serial) {
            state.serial = serial;
            state.done   = true;
        });
        state.manager->setFinished([](CCZwlrOutputManagerV1*) {});
    });
    state.registry->setGlobalRemove([](CCWlRegistry*, uint32_t) {});

    for (size_t i = 0; i < 3 && !state.done; ++i) {
        if (wl_display_roundtrip(state.display) < 0)
            return false;
    }

    return state.manager && state.done;
}

// Applies a position and transform to one output and waits for the result without
// any rendering on the client side, the way a settings watchdog does.
int main(int argc, char** argv) {
    if (argc != 6) {
        std::println(stderr, "usage: output-management-apply OUTPUT X Y TRANSFORM TIMEOUT_MS");
        return 1;
    }

    const std::string_view OUTPUT    = argv[1];
    const int              X         = std::atoi(argv[2]);
    const int              Y         = std::atoi(argv[3]);
    const int              TRANSFORM = std::atoi(argv[4]);
    const int              TIMEOUT   = std::atoi(argv[5]);

    SState                 state;
    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        std::println(stderr, "failed to connect to Wayland display");
        return 1;
    }

    if (!bindManager(state)) {
        std::println(stderr, "output manager is unavailable");
        return 1;
    }

    const auto TARGET = std::ranges::find_if(state.heads, [&](const auto& head) { return head->name == OUTPUT && head->enabled; });
    if (TARGET == state.heads.end()) {
        std::println(stderr, "no enabled output named {}", OUTPUT);
        return 1;
    }

    auto configuration = makeShared<CCZwlrOutputConfigurationV1>(state.manager->sendCreateConfiguration(state.serial));
    auto outcome       = OUTCOME_PENDING;
    configuration->setSucceeded([&outcome](CCZwlrOutputConfigurationV1*) { outcome = OUTCOME_SUCCEEDED; });
    configuration->setFailed([&outcome](CCZwlrOutputConfigurationV1*) { outcome = OUTCOME_FAILED; });
    configuration->setCancelled([&outcome](CCZwlrOutputConfigurationV1*) { outcome = OUTCOME_CANCELLED; });

    std::vector<CSharedPointer<CCZwlrOutputConfigurationHeadV1>> configHeads;
    for (const auto& head : state.heads) {
        if (!head->enabled) {
            configuration->sendDisableHead(head->resource.get());
            continue;
        }

        auto configHead = makeShared<CCZwlrOutputConfigurationHeadV1>(configuration->sendEnableHead(head->resource.get()));
        if (head == *TARGET) {
            configHead->sendSetPosition(X, Y);
            configHead->sendSetTransform(TRANSFORM);
        }
        configHeads.emplace_back(configHead);
    }

    const auto START = std::chrono::steady_clock::now();
    configuration->sendApply();

    while (outcome == OUTCOME_PENDING) {
        const auto ELAPSED = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - START).count();
        if (ELAPSED >= TIMEOUT)
            break;

        while (wl_display_prepare_read(state.display) != 0)
            wl_display_dispatch_pending(state.display);
        wl_display_flush(state.display);

        pollfd fd = {.fd = wl_display_get_fd(state.display), .events = POLLIN};
        if (poll(&fd, 1, TIMEOUT - ELAPSED) > 0) {
            if (wl_display_read_events(state.display) < 0)
                return 1;
        } else
            wl_display_cancel_read(state.display);

        if (wl_display_dispatch_pending(state.display) < 0)
            return 1;
    }

    const auto ELAPSED = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - START).count();
    configuration->sendDestroy();
    wl_display_roundtrip(state.display);

    switch (outcome) {
        case OUTCOME_SUCCEEDED: std::println("succeeded after {} ms", ELAPSED); return 0;
        case OUTCOME_FAILED: std::println("failed after {} ms", ELAPSED); return 2;
        case OUTCOME_CANCELLED: std::println("cancelled after {} ms", ELAPSED); return 2;
        default: std::println("no result after {} ms", ELAPSED); return 3;
    }
}
