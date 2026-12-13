#!/usr/bin/env python3
"""Hook the recomp probe into a title made by PS5_VulkanTemplate's new-title.py.

    patch_title.py TITLE_DIR

Two edits, each applied once and checked against the text it expects, so a change in
the template stops here with a clear message instead of building something half-patched:

  ps5/CMakeLists.txt  compiles src/recomp_probe.cpp and src/log_sink.cpp into the title
  ps5/src/main.cpp    runs the probe once Vulkan's commands are loaded, before the program
"""
import sys
from pathlib import Path

title = Path(sys.argv[1])
MARK = "kar-ps5 probe"


def patch(path, anchor, replacement):
    text = path.read_text()
    if MARK in text:
        print(f"  {path.relative_to(title)}: already patched")
        return
    if text.count(anchor) != 1:
        sys.exit(f"{path}: expected exactly one of {anchor!r}; the template changed, "
                 "so this patch needs updating")
    path.write_text(text.replace(anchor, replacement))
    print(f"  {path.relative_to(title)}: patched")


patch(title / "ps5/CMakeLists.txt",
      "\tsrc/main.cpp\n",
      "\tsrc/main.cpp\n"
      f"\t# {MARK}\n"
      "\tsrc/recomp_probe.cpp\n"
      "\tsrc/log_sink.cpp\n")

main = title / "ps5/src/main.cpp"
patch(main,
      "\tvolkInitializeCustom(vk_icdGetInstanceProcAddr);\n#endif\n",
      "\tvolkInitializeCustom(vk_icdGetInstanceProcAddr);\n#endif\n"
      f"\t// {MARK}: check what the recomp runtime needs, then draw as usual\n"
      "\trecomp_probe_run();\n")
text = main.read_text()
if '#include "recomp_probe.h"' not in text:
    first = text.index("#include")
    main.write_text(text[:first] + '#include "recomp_probe.h"\n' + text[first:])
