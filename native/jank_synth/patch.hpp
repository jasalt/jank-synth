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
  // Performance controllers shared by all voices, after the two param banks
  // (64..507): pitch bend in semitones and mod wheel 0..1.
  constexpr int ctl_bend = 508;
  constexpr int ctl_wheel = 509;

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
  // Linear resampling, from rate -> to rate.
  std::vector<float> resample(std::vector<float> v, double from, double to);
  // Write a sample's values as a C++ initializer list (plugin export).
  bool sample_export(char const *name, char const *path);
  // Newline-separated names of regular files in dir ("" if missing). For
  // jank, which has no file-seq.
  char const *list_dir(char const *dir);
  bool make_dirs(char const *dir);
  char const *cwd();
  int run_command(char const *cmd); // std::system, for export builds/tests

  // ---- granular player -------------------------------------------------------
  // DaisySP's GranularPlayer (MIT, Vinícius Fernandes) with safe indexing.
  // The original reads sample_[(uint32_t)(idxSpeed + idxTransp)] wrapped
  // once, upward: a negative sum (speed above the transposition ratio, so
  // the transposition phasor runs backwards) wraps to ~4e9 and crashes,
  // which clap-validator's param-fuzz-bounds found. Here the index wraps
  // modulo size both ways; everything else, including the envelope phasor
  // being advanced twice per sample, is unchanged so the sound matches.
  struct granular_player
  {
    float const *sample_{ nullptr };
    int size_{ 1 };
    float sr_{ 48000.0f };
    float sample_frequency_{ 1.0f };
    daisysp::Phasor phs_, phs2_, phsImp_, phsImp2_;
    float cosEnv_[256]{};

    void Init(float const *sample, int size, float sample_rate)
    {
      sample_ = sample;
      size_ = size > 0 ? size : 1;
      sr_ = sample_rate;
      phs_.Init(sr_, 0, 0);
      phsImp_.Init(sr_, 0, 0);
      phs2_.Init(sr_, 0, 0.5f);
      phsImp2_.Init(sr_, 0, 0);
      sample_frequency_ = sr_ / size_;
      for(int i = 0; i < 256; i++) cosEnv_[i] = sinf((i / 256.0f) * float(M_PI));
    }

    static float invert(daisysp::Phasor &p, float f) { return f > 0 ? p.Process() : ((p.Process() * -1) + 1); }

    long wrap(float x) const
    {
      long i = long(x);
      i %= size_;
      return i < 0 ? i + size_ : i;
    }

    float env(daisysp::Phasor &p)
    {
      int i = int(p.Process() * 256);
      return cosEnv_[i < 0 ? 0 : (i > 255 ? 255 : i)];
    }

    float Process(float speed, float transposition, float grain_size)
    {
      if(grain_size < 1.0f) grain_size = 1.0f;
      float const speed_hz = speed * sample_frequency_;
      float const transp = (powf(2.0f, transposition / 1200.0f) - speed) * (1000 / grain_size);
      phs_.SetFreq(fabsf(speed_hz / 2));
      phs2_.SetFreq(fabsf(speed_hz / 2));
      phsImp_.SetFreq(fabsf(transp));
      phsImp2_.SetFreq(fabsf(transp));
      float const grain = grain_size * 0.001f * sr_;
      float const i1 = invert(phs_, speed_hz) * size_ + invert(phsImp_, transp) * grain;
      float const i2 = invert(phs2_, speed_hz) * size_ + invert(phsImp2_, transp) * grain;
      float const a = sample_[wrap(i1)] * env(phs_);
      float const b = sample_[wrap(i2)] * env(phs2_);
      return (a + b) / 2;
    }
  };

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
