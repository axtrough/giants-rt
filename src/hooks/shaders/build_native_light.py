# Builds native_light.hlsl into native_light_cs.h: one shader for each of its modes, since a shader with all of them
# in it takes the registers of the largest for every one.
#   python build_native_light.py [folder of the hlsl and the header]
import glob, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

MODES = 17
here = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(__file__))
dxc = sorted(glob.glob(r"C:\Program Files (x86)\Windows Kits\10\bin\10.*\x64\dxc.exe"))[-1]


def build(mode):
    with tempfile.TemporaryDirectory() as folder:
        out = os.path.join(folder, "shader.dxil")
        done = subprocess.run([dxc, "-T", "cs_6_5", "-E", "main", "-O3", f"-DMODE={mode}", "-Fo", out,
                               os.path.join(here, "native_light.hlsl")], capture_output=True, text=True)
        if done.returncode:
            sys.exit(done.stderr)
        with open(out, "rb") as file:
            return file.read()


with ThreadPoolExecutor() as pool:
    shaders = list(pool.map(build, range(MODES)))
lines = ["// Made by build_native_light.py."]
for mode, shader in enumerate(shaders):
    lines.append(f"static const unsigned char kNativeLight{mode}[] = {{")
    lines += [",".join(map(str, shader[i:i + 40])) + "," for i in range(0, len(shader), 40)]
    lines.append("};")
lines.append("static const D3D12_SHADER_BYTECODE kNativeLightShaders[] = {")
lines += [f"    {{kNativeLight{mode}, sizeof(kNativeLight{mode})}}," for mode in range(MODES)]
lines.append("};")
with open(os.path.join(here, "native_light_cs.h"), "w", newline="\n") as file:
    file.write("\n".join(lines) + "\n")
print(f"{MODES} shaders, {sum(map(len, shaders)) >> 10} KB")
