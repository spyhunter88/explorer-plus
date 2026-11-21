#include "MacAppHost.h"

#include <dispatch/dispatch.h>

MacAppHost::MacAppHost(std::function<void()> render) : state_(std::make_shared<State>()) {
    state_->render = std::move(render);
}

MacAppHost::~MacAppHost() { Detach(); }

void MacAppHost::Detach() {
    state_->attached = false;
    state_->render = nullptr;
}

void MacAppHost::PostToUI(std::function<void()> task) {
    std::shared_ptr<State> state = state_;
    // Block giữ bản sao của std::function (__block để chuyển vào, không copy hai lần).
    __block std::function<void()> fn = std::move(task);
    dispatch_async(dispatch_get_main_queue(), ^{
        if (state->attached) fn();
    });
}

void MacAppHost::RequestRender() {
    if (state_->renderPending.exchange(true)) return;
    std::shared_ptr<State> state = state_;
    dispatch_async(dispatch_get_main_queue(), ^{
        state->renderPending = false;
        if (state->attached && state->render) state->render();
    });
}
