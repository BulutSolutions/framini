#pragma once

// POD policy. Firmware must hold its operation mutex around every access.
struct SystemTransitionGuard {
    bool transitioning = false;
    bool http_active = false;

    bool begin(bool background_busy) {
        if (transitioning || http_active || background_busy) return false;
        transitioning = true;
        return true;
    }
    void end() { transitioning = false; }
    bool enter_http() {
        if (transitioning || http_active) return false;
        http_active = true;
        return true;
    }
    void leave_http() { http_active = false; }
};
