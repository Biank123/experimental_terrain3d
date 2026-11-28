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
if env["platform"] == "macos":
    library = env.SharedLibrary(
        "{}{}.{}.{}.framework/{}{}.{}.{}".format(out_dir, lib_name, env["platform"], env["target"], lib_name, "", env["platform"], env["target"]),
        source=sources)
else:
    library = env.SharedLibrary(
        "{}{}{}{}".format(out_dir, lib_name, env["suffix"], env["SHLIBSUFFIX"]),
        source=sources)

Default(library)
