// jank-synth patch interface: what generated patch C++ includes.
// Kept free of PortAudio so runtime compiles need only DaisySP and this dir.
#pragma once

// Runtime compiles in an AOT binary see none of the build's -I flags; `run`
// exports CPATH=native:vendor/DaisySP/Source so these resolve there too.
#include <daisysp.h>

namespace jsynth
{
  constexpr int max_params = 256;
  constexpr int max_block = 256;     // internal processing chunk
  constexpr int scope_size = 1 << 14; // power of two

  struct patch
  {
    virtual ~patch() = default;
    virtual void init(float sr) = 0;
    virtual void process(float const *params, float *out, int n) = 0;
  };

  // ---- registry -------------------------------------------------------------
  // Defined once in target/libjanksynth.so (registry.cpp), not inline: an AOT
  // binary's runtime JIT would otherwise get its own copy of an inline
  // registry, and patches compiled at runtime would be invisible to the
  // engine.

  using factory = patch *(*)();

  // Called from generated code's static initialisers; returns true so it can
  // initialise a static bool.
  bool register_patch(char const *name, factory f);
  bool has_patch(char const *name);
  patch *make_patch(char const *name);

  template <typename T>
  patch *construct()
  {
    return new T;
  }

  // Generated code: static bool r = jsynth::register_type<patch_v3>("patch_v3");
  template <typename T>
  bool register_type(char const *name)
  {
    return register_patch(name, &construct<T>);
  }
}
