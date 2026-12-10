// jank-synth patch interface: what generated patch C++ includes.
// Kept free of PortAudio so runtime compiles need only DaisySP and this dir.
#pragma once

// Runtime compiles in an AOT binary see none of the build's -I flags; `run`
// exports CPATH=native:vendor/DaisySP/Source so these resolve there too.
#include <daisysp.h>

#include <memory>
#include <vector>

namespace jsynth
{
  constexpr int max_params = 512;
  constexpr int max_block = 256;     // internal processing chunk
  constexpr int scope_size = 1 << 14; // power of two
  // Note state: params[note_stride * v + 0..3] = pitch, gate, velocity, note
  // counter of voice v (see src/jank_synth/compile.jank).
  constexpr int max_voices = 16;
  constexpr int note_stride = 4;

  // Modulation (generated code): move v by d (-1..1 per modulator, summed)
  // of the param's range, in the same linear or log space as its slider.
  inline float mod_lin(float v, float lo, float hi, float d)
  {
    v += d * (hi - lo);
    return v < lo ? lo : (v > hi ? hi : v);
  }
  inline float mod_log(float v, float lo, float hi, float d)
  {
    v *= powf(hi / lo, d);
    return v < lo ? lo : (v > hi ? hi : v);
  }
  // Generated code renders in sub-blocks of this many samples; modulators
  // and per-block setters update once per sub-block.
  constexpr int mod_block = 32;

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

  // `new T()`, not `new T`: several DaisySP classes have empty constructors
  // and an Init() that leaves members unset (StringVoice's trig_), so
  // default-initialised patches started with garbage (a string playing
  // before any note). Generated patches declare no constructor, so value
  // initialisation zeroes the whole object, members included, first.
  // ---- samples (samples.cpp) -------------------------------------------------
  // Named mono buffers at the engine rate. A generated patch keeps a
  // sample_ref member, so a sample replaced or reloaded while a patch plays
  // stays alive until that patch is freed (on the control thread).
  // Buffers carry a padding tail (samples.cpp); sample_length excludes it.
  using sample_ref = std::shared_ptr<std::vector<float>>;
  sample_ref sample_get(char const *name); // unknown name: a silent buffer
  int sample_length(sample_ref const &s);
  bool sample_known(char const *name);
  char const *sample_names(); // "\n"-separated
  char const *sample_error();
  void sample_put(char const *name, std::vector<float> data);
  bool sample_tone(char const *name, double hz, double seconds, double sr);
  bool sample_load_wav(char const *name, char const *path, double target_sr);
  bool sample_save_wav(char const *name, char const *path, double sr);
  // Newline-separated names of regular files in dir ("" if missing). For
  // jank, which has no file-seq.
  char const *list_dir(char const *dir);

  template <typename T>
  patch *construct()
  {
    return new T();
  }

  // Generated code: static bool r = jsynth::register_type<patch_v3>("patch_v3");
  template <typename T>
  bool register_type(char const *name)
  {
    return register_patch(name, &construct<T>);
  }
}
