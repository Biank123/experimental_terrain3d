#!/usr/bin/env python
import os
env = SConscript("godot-cpp/SConstruct")

env.Append(CPPPATH=["src/"])
sources = Glob("src/*.cpp")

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
