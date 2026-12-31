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
