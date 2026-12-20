"""Keep machine-specific paths out of assertions and diagnostic strings."""
import os
Import("env")
for root in sorted({os.path.expanduser("~"), env.subst("$PROJECT_DIR"),
             env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PROJECT_PACKAGES_DIR"), env.subst("$BUILD_DIR")}, key=lambda item: (len(item), item)):
    if root and root != "/" and not root.startswith("$"):
        env.Append(CCFLAGS=["-ffile-prefix-map=" + root + "=."])

# The precompiled newlib archive can include its builder's absolute source
# path in two assertion messages. Keep the filenames and offsets intact.
# Only edit our linked ELF before esptool generates the image and checksum.
def normalize_newlib(source, target, env):
    from pathlib import Path
    import re
    elf = Path(str(target[0]))
    original = elf.read_bytes()
    path = rb"/(?:Users|home)/[ -~]{1,384}?/libc/stdlib/(?:mprec|dtoa)\.c(?=\x00)"
    def portable(match):
        raw = match.group()
        if b"newlib" not in raw:
            return raw
        return (b"newlib/libc/stdlib/" + raw.rsplit(b"/", 1)[1]).ljust(len(raw), b"\x00")
    result = re.sub(path, portable, original)
    if result != original:
        assert len(result) == len(original)
        elf.write_bytes(result)

env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", normalize_newlib)

env.Append(LIBPATH=[env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV/ESP32_JPEG/src/esp32s3")])
