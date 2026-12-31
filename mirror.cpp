// Top screen -> web browser (MJPEG on port 8080). Bottom screen stays on the Switch.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <turbojpeg.h>
#include <unistd.h>
#include "common/settings.h"
#include "core/core.h"
#include "core/frontend/framebuffer_layout.h"
#include "video_core/gpu.h"
#include "video_core/renderer_base.h"

namespace Mirror {
bool ToggleButtonsDown(); // in mirror_pad.cpp
namespace {
constexpr int W = 800, H = 480; // twice the 3DS top screen
std::vector<unsigned char> shot(W * H * 4), latest(W * H * 4);
std::mutex frame_mutex;
std::atomic<unsigned> sequence{0};
std::atomic<bool> running{false}, watching{false};
std::thread server;

bool SendAll(int fd, const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size > 0 && running) {
        const auto n = send(fd, p, size, 0);
        if (n <= 0) return false;
        p += n;
        size -= n;
    }
    return size == 0;
}
bool SendText(int fd, const std::string& s) { return SendAll(fd, s.data(), s.size()); }

void Stream(int fd) {
    if (!SendText(fd, "HTTP/1.1 200 OK\r\nCache-Control: no-store\r\n"
                      "Content-Type: multipart/x-mixed-replace; boundary=f\r\n\r\n")) return;
    tjhandle jpeg = tjInitCompress();
    std::vector<unsigned char> pixels(W * H * 4), out(tjBufSize(W, H, TJSAMP_444));
    unsigned seen = 0;
    watching = true;
    while (running) {
        if (sequence == seen) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            // Stop if the browser went away while the game is paused
            pollfd p{fd, POLLIN, 0};
            char c;
            if (poll(&p, 1, 0) > 0 && recv(fd, &c, 1, 0) <= 0) break;
            continue;
        }
        {
            std::lock_guard lock{frame_mutex};
            pixels = latest;
            seen = sequence;
        }
        unsigned char* dst = out.data();
        unsigned long length = out.size();
        if (tjCompress2(jpeg, pixels.data(), W, 0, H, TJPF_BGRA, &dst, &length, TJSAMP_444, 92,
                        TJFLAG_NOREALLOC | TJFLAG_FASTDCT) != 0) break;
        if (!SendText(fd, "--f\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                              std::to_string(length) + "\r\n\r\n") ||
            !SendAll(fd, out.data(), length) || !SendText(fd, "\r\n")) break;
    }
    watching = false;
    tjDestroy(jpeg);
}

void Serve() {
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    const int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8080);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listener, 4) != 0) {
        std::printf("Mirror: could not open port 8080\n");
        close(listener);
        return;
    }
    while (running) {
        pollfd p{listener, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        const int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        timeval timeout{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        char request[1024]{};
        if (recv(fd, request, sizeof(request) - 1, 0) > 0) {
            if (std::string(request).rfind("GET /stream", 0) == 0) {
                Stream(fd);
            } else {
                SendText(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                             "<!doctype html><title>3DS top screen</title>"
                             "<body style='margin:0;background:#000'>"
                             "<img src='/stream' style='width:100vw;height:100vh;object-fit:contain'>");
            }
        }
        close(fd);
    }
    close(listener);
}
} // namespace

// Called on the emulation thread, once per run-loop pass
void Tick(Core::System& system) {
    if (!running.exchange(true)) server = std::thread(Serve);
    // Toggle: hold Minus and click the left stick
    static bool was_down = false, enabled = true;
    static auto original = Settings::values.layout_option.GetValue();
    const bool down = ToggleButtonsDown();
    if (down && !was_down) enabled = !enabled;
    was_down = down;

    auto wanted = Settings::LayoutOption::BottomScreenOnly;
    if (!enabled) {
        // A saved bottom-only layout would hide the top screen, so fall back to the default
        wanted = original == wanted ? Settings::LayoutOption::Default : original;
    }
    if (Settings::values.layout_option.GetValue() != wanted) {
        Settings::values.layout_option = wanted;
        system.GPU().UpdateCurrentFramebufferLayout();
    }
    if (!enabled) return;
    static auto next = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    auto& renderer = system.GPU().Renderer();
    if (!watching || now < next || renderer.IsScreenshotPending()) return;
    next = now + std::chrono::milliseconds(66); // about 15 fps
    renderer.RequestScreenshot(
        shot.data(),
        [](bool) {
            std::lock_guard lock{frame_mutex};
            latest = shot;
            ++sequence;
        },
        Layout::SingleFrameLayout(W, H, false, false));
}

void Stop() {
    running = false;
    if (server.joinable()) server.join();
}
} // namespace Mirror
