// Linked into exported plugins so they load with an older glibc than the
// build machine's (Flatpak hosts, other distros).
//
// With glibc >= 2.38 headers and _GNU_SOURCE (always on in g++/clang++),
// sscanf, strtol and friends are redirected to new __isoc23_* symbols
// (C23 0b prefixes), which older glibc lacks: the plugin then fails to
// dlopen. The VST3 SDK calls sscanf. Defining the __isoc23_* names here,
// hidden, resolves those references inside the plugin, on top of the old
// functions; binary-prefix parsing is the only difference, and nothing
// here needs it.
#undef _GNU_SOURCE
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#define JSYNTH_HIDDEN extern "C" __attribute__((visibility("hidden")))

JSYNTH_HIDDEN int __isoc23_vsscanf(char const *s, char const *fmt, va_list ap)
{
  return std::vsscanf(s, fmt, ap);
}

JSYNTH_HIDDEN int __isoc23_sscanf(char const *s, char const *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  int const r = std::vsscanf(s, fmt, ap);
  va_end(ap);
  return r;
}

JSYNTH_HIDDEN long __isoc23_strtol(char const *s, char **e, int b) { return std::strtol(s, e, b); }
JSYNTH_HIDDEN unsigned long __isoc23_strtoul(char const *s, char **e, int b) { return std::strtoul(s, e, b); }
JSYNTH_HIDDEN long long __isoc23_strtoll(char const *s, char **e, int b) { return std::strtoll(s, e, b); }
JSYNTH_HIDDEN unsigned long long __isoc23_strtoull(char const *s, char **e, int b)
{
  return std::strtoull(s, e, b);
}
