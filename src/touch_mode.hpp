#pragma once
#include "terminal_modes.hpp"
#include <fcntl.h>
#include <sys/mman.h>

namespace vtepilot {
// The desktop and its PTY relay share just the current input mode. A gesture
// reads it synchronously, even when history capture is paused or disconnected.
// No terminal text or input passes through this descriptor.
struct TouchMode {
    TouchTarget target = TouchTarget::history;
    bool drag = false, release = false;
    uint32_t revision = 0;

    bool operator==(const TouchMode&) const = default;

    bool mouse() const { return target == TouchTarget::mouse || target == TouchTarget::sgr_mouse; }

    static TouchMode read(const Fd& fd) {
        TouchMode mode;
        if (fd && pread(fd.n, &mode, sizeof mode, 0) == sizeof mode)
            return mode;
        return {};
    }
};

inline constexpr int touch_mode_fd = 3;
inline constexpr int mode_seals = F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;

inline Fd create_touch_mode() {
    Fd file(memfd_create("vtepilot-touch", MFD_CLOEXEC | MFD_ALLOW_SEALING));
    if (!file || ftruncate(file.n, sizeof(TouchMode)) || fcntl(file.n, F_ADD_SEALS, mode_seals))
        return {};
    return file;
}
} // namespace vtepilot
