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
#include "common/horizon_thread.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/frontend/framebuffer_layout.h"
#include "video_core/gpu.h"
#include "video_core/renderer_base.h"

namespace Mirror {
bool ToggleButtonsDown(); // in mirror_pad.cpp
namespace {
constexpr int MaxW = 600, MaxH = 360; // 1.5x the 3DS top screen
std::vector<unsigned char> shot(MaxW * MaxH * 4), latest(MaxW * MaxH * 4);
std::mutex frame_mutex;
int latest_w = 0, latest_h = 0, shot_w = 0, shot_h = 0;
std::atomic<unsigned> sequence{0};
std::atomic<int> scale{100};
std::atomic<long long> last_request{0};
std::atomic<bool> running{false};
std::thread server;

long long Now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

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

const char* const Page =
    "<!doctype html><meta name=viewport content='width=device-width'><title>3DS top screen</title>"
    "<style>body{margin:0;background:#000;font:16px sans-serif}a{color:#8cf;padding:8px;"
    "display:inline-block}img{display:block;width:100vw;height:calc(100vh - 40px);object-fit:contain}</style>"
    "<a href='?s=100'>1x</a><a href='?s=125'>1.25x</a><a href='?s=150'>1.5x</a><img id=v>"
    "<script>const q=location.search||'?s=100';(async()=>{for(;;){try{"
    "const r=await fetch('/frame'+q,{cache:'no-store',signal:AbortSignal.timeout(3000)});"
    "if(r.status==200){const u=URL.createObjectURL(await r.blob());v.src=u;"
    "await v.decode();URL.revokeObjectURL(u)}"
    "}catch(e){await new Promise(f=>setTimeout(f,500))}}})()</script>";

// Answers one viewer's requests until it goes away. The page asks for one frame at a time,
// so it picks up again by itself after any interruption.
void Client(int fd) {
    tjhandle jpeg = tjInitCompress();
    std::vector<unsigned char> pixels(MaxW * MaxH * 4), out(tjBufSize(MaxW, MaxH, TJSAMP_444));
    unsigned seen = 0;
    char request[2048];
    while (running) {
        const auto got = recv(fd, request, sizeof(request) - 1, 0);
        if (got <= 0) break;
        const std::string line(request, got);
        const auto first = line.substr(0, line.find('\r'));
        if (first.rfind("GET /frame", 0) != 0) {
            SendText(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n"
                         "Content-Length: " + std::to_string(std::string(Page).size()) +
                             "\r\n\r\n" + Page);
            break;
        }
        scale = first.find("s=150") != std::string::npos   ? 150
                : first.find("s=125") != std::string::npos ? 125
                                                           : 100;
        last_request = Now();
        // Wait up to a second for a new picture
        for (int i = 0; i < 200 && sequence == seen && running; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (sequence == seen) {
            if (!SendText(fd, "HTTP/1.1 204 No Content\r\n\r\n")) break;
            continue;
        }
        int w, h;
        {
            std::lock_guard lock{frame_mutex};
            pixels = latest;
            w = latest_w;
            h = latest_h;
            seen = sequence;
        }
        unsigned char* dst = out.data();
        unsigned long length = out.size();
        if (tjCompress2(jpeg, pixels.data(), w, 0, h, TJPF_BGRA, &dst, &length, TJSAMP_444, 90,
                        TJFLAG_NOREALLOC | TJFLAG_FASTDCT) != 0) break;
        if (!SendText(fd, "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nCache-Control: no-store\r\n"
                          "Content-Length: " + std::to_string(length) + "\r\n\r\n") ||
            !SendAll(fd, out.data(), length)) break;
    }
    tjDestroy(jpeg);
}

int Listen() {
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    const int yes = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8080);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listener, 4) != 0) {
        close(listener);
        return -1;
    }
    return listener;
}

void Serve() {
    // Stay off core 2, where the game runs (new threads would otherwise start there)
    Common::Horizon::PinCurrentThreadAffinity(0, 0b1011);
    int listener = -1;
    while (running) {
        if (listener < 0 && (listener = Listen()) < 0) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        pollfd p{listener, POLLIN, 0};
        const int ready = poll(&p, 1, 200);
        if (ready == 0) continue;
        const int fd = ready > 0 && (p.revents & POLLIN) ? accept(listener, nullptr, nullptr) : -1;
        if (fd < 0) { // broken, for example after sleep mode: open a new one
            close(listener);
            listener = -1;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        timeval timeout{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        Client(fd);
        close(fd);
    }
    if (listener >= 0) close(listener);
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
    if (Now() - last_request > 2000 || now < next || renderer.IsScreenshotPending()) return;
    next = now + std::chrono::milliseconds(66); // about 15 fps
    shot_w = 4 * scale.load();
    shot_h = shot_w * 3 / 5;
    renderer.RequestScreenshot(
        shot.data(),
        [](bool) {
            std::lock_guard lock{frame_mutex};
            latest = shot;
            latest_w = shot_w;
            latest_h = shot_h;
            ++sequence;
        },
        Layout::SingleFrameLayout(shot_w, shot_h, false, false));
}

void Stop() {
    running = false;
    if (server.joinable()) server.join();
}
} // namespace Mirror
