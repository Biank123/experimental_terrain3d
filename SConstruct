#!/usr/bin/env python
import os
env = SConscript("godot-cpp/SConstruct")

env.Append(CPPPATH=["src/"])
sources = Glob("src/*.cpp")

# Build stamp: the editor prints it at startup ("Terrain3D Scatter: library built ..."), so you can tell which build is
# loaded. Rewritten on every build (only this small file recompiles).
import subprocess, time
try:
    rev = subprocess.run(["git", "rev-parse", "--short", "HEAD"], capture_output=True, text=True, cwd=Dir("#").abspath).stdout.strip()
    dirty = subprocess.run(["git", "status", "--porcelain", "--untracked-files=no"], capture_output=True, text=True, cwd=Dir("#").abspath).stdout.strip()
    rev = (rev or "unknown") + (" + uncommitted changes" if dirty else "")
except Exception:
    rev = "unknown"
os.makedirs("src/gen", exist_ok=True)
# the release version: project/addons/terrain3d_scatter/VERSION (it also ships with the addon)
with open("project/addons/terrain3d_scatter/VERSION") as vf:
    version = vf.read().strip()
with open("src/gen/build_stamp.gen.cpp", "w") as f:
    f.write('const char *t3ds_build_stamp() { return "built %s, commit %s"; }\n' % (time.strftime("%Y-%m-%d %H:%M:%S"), rev))
    f.write('const char *t3ds_version() { return "%s"; }\n' % version)
sources.append("src/gen/build_stamp.gen.cpp")

if env["target"] in ["editor", "template_debug"]:
    try:
        doc_data = env.GodotCPPDocData("src/gen/doc_data.gen.cpp", source=Glob("doc_classes/*.xml"))
        sources.append(doc_data)
    except AttributeError:
        pass

lib_name = "libterrain3d_scatter"
out_dir = "project/addons/terrain3d_scatter/bin/"
# one file per platform/target/arch, named as terrain3d_scatter.gdextension expects
# (macOS: arch=universal gives libterrain3d_scatter.macos.template_debug.universal.dylib)
library = env.SharedLibrary(
    "{}{}{}{}".format(out_dir, lib_name, env["suffix"], env["SHLIBSUFFIX"]),
    source=sources)

Default(library)
