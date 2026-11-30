Import("env")

import subprocess
import os
from os.path import join

def get_git_rev():
    git_rev = subprocess.check_output(["git", "rev-parse", "--short", "HEAD"]).decode().strip()
    git_status = subprocess.check_output(["git", "status", "-s", "--untracked-files=no"]).decode()
    suffix = "dirty" if git_status else ""

    return git_rev + suffix

def get_version():
    with open("src/OC_version.h") as file:
        last_line = file.readlines()[-1].strip().replace('"', '')

    return last_line 

git_rev = get_git_rev()
env.Append(BUILD_FLAGS=[ f'-DOC_BUILD_TAG=\\"{git_rev}\\"' ])

def after_build(source, target, env):
    git_rev = get_git_rev()
    version = get_version()
    build_flags = env.ParseFlags(env['BUILD_FLAGS'])
    defines = build_flags.get("CPPDEFINES")
    for item in defines:
        if item[0] == 'OC_VERSION_EXTRA':
            version += item[1].strip('"')
    env.Replace(PROGNAME=f"o_C-phazerville-{version}-{git_rev}")

    # slot 0: T41_audio (boot menu "A", includes the boot menu)
    # slot 1: T41       (boot menu "B")
    # slot 2: T41_TAPE  (boot menu "X")
    # slot 3: unused    (boot menu "Y" = HW debug screen inside slot 0)
    slots = [
        env.subst(".pio/build/T41_audio/firmware.hex"),
        env.subst(".pio/build/T41/firmware.hex"),
        env.subst(".pio/build/T41_TAPE/firmware.hex"),
    ]

    missing = [s for s in slots if not os.path.isfile(s)]
    if missing:
        # A hex without slot 0 leaves the module with a blank screen,
        # so never write a partial image.
        print("assemble-multiboot: MISSING " + ", ".join(missing))
        print("assemble-multiboot: build with  pio run -e T41 -e T41_audio -e T41_TAPE")
        env.Exit(1)

    out = env.subst("${PROGNAME}.hex")

    platform = env.PioPlatform()
    args = [join(platform.get_package_dir("tool-sreccat") or "", "srec_cat")]
    for s in slots:
        args += [s, "-Intel"]
    args += ["-o", out, "-Intel"]
    subprocess.check_call(args)

    # sanity check: report which 1MB slots the combined image contains
    sizes = {}
    base = 0
    with open(out) as f:
        for line in f:
            n = int(line[1:3], 16); addr = int(line[3:7], 16); t = int(line[7:9], 16)
            if t == 4:
                base = int(line[9:13], 16) << 16
            elif t == 0:
                slot = (base + addr - 0x60000000) >> 20
                sizes[slot] = sizes.get(slot, 0) + n
    print("assemble-multiboot: wrote " + out)
    for slot in sorted(sizes):
        print("  slot%d: %d bytes" % (slot, sizes[slot]))
    if sorted(sizes) != [0, 1, 2]:
        print("assemble-multiboot: ERROR: expected slots 0, 1 and 2")
        env.Exit(1)

env.AddPostAction("buildprog", after_build)
