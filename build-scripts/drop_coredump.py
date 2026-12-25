# The prebuilt SDK is configured to write coredumps to flash, and our table has no partition for
# one: unlink the component instead of letting it fail at boot and on every panic.
Import("env")  # noqa: F821

FORCE_INIT = "esp_system_include_coredump_init"


def without_force_init(flags):
    """LINKFLAGS nests the SDK's ld_flags as a sublist; drop `-u <FORCE_INIT>` from it."""
    out = []
    for flag in flags:
        if isinstance(flag, list):
            out.append(without_force_init(flag))
        elif flag == FORCE_INIT and out and out[-1] == "-u":
            out.pop()
        else:
            out.append(flag)
    return out


if env["PIOPLATFORM"] == "espressif32":  # noqa: F821
    before = list(env["LINKFLAGS"])  # noqa: F821
    linkflags = without_force_init(before)
    libs = [lib for lib in env["LIBS"] if str(lib) != "espcoredump"]  # noqa: F821
    if linkflags == before or len(libs) == len(env["LIBS"]):  # noqa: F821
        env.Exit("drop_coredump: the SDK's link flags changed; update this script")  # noqa: F821
    env.Replace(LINKFLAGS=linkflags, LIBS=libs)  # noqa: F821
