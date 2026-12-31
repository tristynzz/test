import pathlib, shutil, sys
root = pathlib.Path(sys.argv[1])
app = root / "src/citra_switch"
shutil.copy(pathlib.Path(__file__).with_name("mirror.cpp"), app / "mirror.cpp")

def edit(name, old, new):
    f = app / name
    text = f.read_text()
    if old not in text:
        sys.exit(f"{name}: could not find {old!r}")
    f.write_text(text.replace(old, new, 1))

edit("emulation.cpp", "namespace SwitchFrontend {",
     "namespace Mirror { void Tick(Core::System&); }\n\nnamespace SwitchFrontend {")
edit("emulation.cpp", "const Core::System::ResultStatus result = system.RunLoop();",
     "Mirror::Tick(system);\n            const Core::System::ResultStatus result = system.RunLoop();")
edit("citra_switch.cpp", "int main(int argc", "namespace Mirror { void Stop(); }\n\nint main(int argc")
edit("citra_switch.cpp", "SwitchFrontend::ShutdownInput();", "Mirror::Stop();\n    SwitchFrontend::ShutdownInput();")
edit("CMakeLists.txt", "    citra_switch.cpp\n", "    citra_switch.cpp\n    mirror.cpp\n")
edit("CMakeLists.txt", "citra_core citra_common inih)", "citra_core citra_common inih turbojpeg)")

# The project forgot to publish this debug-logging header, so supply one that does nothing
(root / "src/common/gpu_frame_log.h").write_text("""#pragma once
namespace Common::GpuFrameLog {
inline unsigned long long CurrentFrame() { return 0; }
template <class... A> void LogFrame(A&&...) {}
template <class... A> void LogStall(A&&...) {}
template <class... A> void LogShaderEvent(A&&...) {}
template <class... A> void LogPipelineEvent(A&&...) {}
template <class... A> void RecordInterpreterFallback(A&&...) {}
} // namespace Common::GpuFrameLog
""")

# Keep compiling after an error, so one run reports every problem
script = root / "tools/build_switch_linux.sh"
text = script.read_text()
if r"-j\$(nproc)" not in text:
    sys.exit("build script: could not find the compile command")
script.write_text(text.replace(r"-j\$(nproc)", r"-j\$(nproc) -- -k 0"))

# The project also links to an image library (stb_image) that it never adds, so add it
import urllib.request
stb = root / "externals/stb"
stb.mkdir(exist_ok=True)
urllib.request.urlretrieve("https://raw.githubusercontent.com/nothings/stb/master/stb_image.h", stb / "stb_image.h")
with (root / "externals/CMakeLists.txt").open("a") as f:
    f.write("\nadd_library(stb_image INTERFACE)\ntarget_include_directories(stb_image INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/stb)\n")

# Button reading lives in its own file because the Switch and emulator headers clash
(app / "mirror_pad.cpp").write_text("""#include <switch.h>
namespace Mirror {
bool ToggleButtonsDown() {
    static PadState pad;
    static bool ready = false;
    if (!ready) {
        padInitializeDefault(&pad);
        ready = true;
    }
    padUpdate(&pad);
    constexpr u64 combo = HidNpadButton_Minus | HidNpadButton_StickL;
    return (padGetButtons(&pad) & combo) == combo;
}
} // namespace Mirror
""")
edit("CMakeLists.txt", "    mirror.cpp\n", "    mirror.cpp\n    mirror_pad.cpp\n")
