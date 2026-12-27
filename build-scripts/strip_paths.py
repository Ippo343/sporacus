"""Keeps this computer's folders, and so the user's name, out of the firmware: __FILE__ in the core
and the libraries would otherwise carry them into the released images."""

Import("env")  # noqa: F821  (injected by PlatformIO/SCons)

for variable, name in (("$PROJECT_CORE_DIR", "platformio"), ("$PROJECT_DIR", "sporacus")):
    env.Append(CCFLAGS=["-fmacro-prefix-map=%s=%s" % (env.subst(variable), name)])  # noqa: F821
