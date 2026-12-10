// jank-synth audio engine. Fixed C++; jank never runs on the audio thread.
//
// - patch: base class of generated patches. process() reads a plain float
//   param array (snapshotted from atomics once per block), writes mono out.
// - registry (patch.hpp, registry.cpp): generated code registers a factory
//   from a static initialiser; jank looks patches up by name afterwards.
// - engine: current patch, pending patch (atomic exchange), crossfade on swap,
//   retired patches freed by the control thread (collect()), never on audio.
// - drivers: PortAudio, a real-time null driver (a thread pacing blocks
//   like a sound card, for machines without audio), and offline render.
#pragma once

#include "jank_synth/patch.hpp"

#include <portaudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <string>
#include <thread>
#include <vector>

namespace jsynth
{
  // ---- lock-free pieces -----------------------------------------------------

  // Single producer (audio), single consumer (control) queue of retired patches.
  struct retire_queue
  {
    static constexpr int size = 64;
    patch *items[size]{}; // not `slots`: Qt #defines it (Qt headers may come first)
    std::atomic<unsigned> head{ 0 }, tail{ 0 };

    bool push(patch *p) // audio thread
    {
      auto const h = head.load(std::memory_order_relaxed);
      if(h - tail.load(std::memory_order_acquire) == size) return false;
      items[h % size] = p;
      head.store(h + 1, std::memory_order_release);
      return true;
    }

    patch *pop() // control thread
    {
      auto const t = tail.load(std::memory_order_relaxed);
      if(t == head.load(std::memory_order_acquire)) return nullptr;
      patch *p = items[t % size];
      tail.store(t + 1, std::memory_order_release);
      return p;
    }
  };

  // ---- sequencer ------------------------------------------------------------

  // Step sequencer on the sample clock. The pattern is atomics written by the
  // control thread (a torn edit mid-pattern is harmless); playback state is
  // audio-thread only. Each track plays one voice: after the per-block param
  // snapshot, the sequencer overwrites that voice's note slots, so the patch
  // can't tell sequenced notes from played ones.
  constexpr int seq_tracks = 8;
  constexpr int seq_steps = 64;
  constexpr int seq_locks = 4; // parameter locks per step

  struct sequencer
  {
    std::atomic<bool> playing{ false };
    std::atomic<float> bpm{ 120.0f }, gate{ 0.5f };
    // Swing: even steps last (1 + swing) steps, odd ones (1 - swing), so
    // pairs keep the tempo and off-beats land late.
    std::atomic<float> swing{ 0.0f };
    std::atomic<int> steps{ 16 }, per_beat{ 4 };
    std::atomic<int> voice[seq_tracks];         // -1: track off
    std::atomic<float> note[seq_tracks][seq_steps]; // MIDI note, < 0 rest
    std::atomic<float> vel[seq_tracks][seq_steps];
    // Parameter locks: on a step with locks, slot lock_slot[s][j] reads
    // lock_val[s][j] instead of its knob for the length of that step.
    // Slot -1: unused. Whole-patch (live params are shared by all voices).
    std::atomic<int> lock_slot[seq_steps][seq_locks];
    std::atomic<float> lock_val[seq_steps][seq_locks];
    std::atomic<int> current{ -1 };              // step now playing, for UIs
    std::atomic<long long> steps_played{ 0 };

    // audio thread
    double pos{ 0 };   // samples since the current step started
    int step{ -1 };
    bool gate_open{ false };
    float st_pitch[seq_tracks]{}, st_gate[seq_tracks]{}, st_vel[seq_tracks]{}, st_count[seq_tracks]{};

    sequencer()
    {
      for(auto &v : voice) v.store(-1);
      for(auto &t : note) for(auto &x : t) x.store(-1.0f);
      for(auto &t : vel) for(auto &x : t) x.store(1.0f);
      for(auto &t : lock_slot) for(auto &x : t) x.store(-1);
      for(auto &t : lock_val) for(auto &x : t) x.store(0.0f);
    }

    // Length of step s (its parity decides the swing).
    double step_len(float sr, int s) const
    {
      double const b = std::max(1.0f, bpm.load(std::memory_order_relaxed));
      double const sw = std::clamp(swing.load(std::memory_order_relaxed), 0.0f, 0.75f);
      return sr * 60.0 / b / std::max(1, per_beat.load(std::memory_order_relaxed)) * (s % 2 == 0 ? 1.0 + sw : 1.0 - sw);
    }

    // Apply events due at this sample: a new step or the gate closing.
    void begin(float sr)
    {
      if(!playing.load(std::memory_order_relaxed))
      {
        if(step >= 0)
        {
          for(auto &g : st_gate) g = 0.0f;
          step = -1;
          pos = 0;
          gate_open = false;
          current.store(-1, std::memory_order_relaxed);
        }
        return;
      }
      if(step < 0 || pos >= step_len(sr, step))
      {
        int const n = std::clamp(steps.load(std::memory_order_relaxed), 1, seq_steps);
        // Keep the fractional remainder so tempo doesn't drift.
        pos = step < 0 ? 0.0 : pos - step_len(sr, step);
        step = (step + 1) % n;
        for(int t = 0; t < seq_tracks; ++t)
        {
          float const m = note[t][step].load(std::memory_order_relaxed);
          if(m < 0.0f) continue;
          st_pitch[t] = 440.0f * std::pow(2.0f, (m - 69.0f) / 12.0f);
          st_vel[t] = vel[t][step].load(std::memory_order_relaxed);
          st_gate[t] = 1.0f;
          st_count[t] += 1.0f;
        }
        gate_open = true;
        current.store(step, std::memory_order_relaxed);
        steps_played.fetch_add(1, std::memory_order_relaxed);
      }
      if(gate_open && pos >= step_len(sr, step) * gate.load(std::memory_order_relaxed))
      {
        for(auto &g : st_gate) g = 0.0f;
        gate_open = false;
      }
    }

    // Samples until the next event, at most m (at least 1).
    int until_event(int m, float sr) const
    {
      if(!playing.load(std::memory_order_relaxed) || step < 0) return m;
      double const len = step_len(sr, step);
      double next = len - pos;
      if(gate_open) next = std::min(next, len * gate.load(std::memory_order_relaxed) - pos);
      return std::clamp(int(std::ceil(next)), 1, m);
    }

    void advance(int m)
    {
      if(step >= 0) pos += m;
    }

    // Overwrite the note slots of voices owned by tracks. Stopped, the
    // sequencer leaves voices to the keyboard (begin() already closed its
    // gates, so a playing note was released before ownership ends).
    bool owns{ false };
    int locked[seq_locks]{ -1, -1, -1, -1 }; // slots overridden last call
    void apply(float *pv, std::atomic<float> const *params)
    {
      // Unlock what the previous sub-block locked; the step may have changed.
      for(int &sl : locked)
        if(sl >= 0)
        {
          pv[sl] = params[sl].load(std::memory_order_relaxed);
          sl = -1;
        }
      if(step < 0)
      {
        // Hand back once: one more block with the gates closed.
        if(!owns) return;
        owns = false;
      }
      else owns = true;
      if(step >= 0)
        for(int j = 0; j < seq_locks; ++j)
        {
          int const sl = lock_slot[step][j].load(std::memory_order_relaxed);
          if(sl >= note_stride * max_voices && sl < max_params)
          {
            pv[sl] = lock_val[step][j].load(std::memory_order_relaxed);
            locked[j] = sl;
          }
        }
      for(int t = 0; t < seq_tracks; ++t)
      {
        int const v = voice[t].load(std::memory_order_relaxed);
        if(v < 0 || v >= max_voices) continue;
        float *s = pv + note_stride * v;
        s[0] = st_pitch[t] > 0.0f ? st_pitch[t] : 440.0f;
        s[1] = st_gate[t];
        s[2] = st_vel[t];
        // Offset so a track's counter never equals a value the keyboard
        // wrote, which would hide a retrigger.
        s[3] = 1.0e6f + st_count[t];
      }
    }
  };

  // ---- engine ---------------------------------------------------------------

  struct stats
  {
    std::atomic<long long> blocks{ 0 }, frames{ 0 }, xruns{ 0 }, swaps{ 0 };
    std::atomic<long long> max_block_ns{ 0 }, last_block_ns{ 0 };
  };

  struct engine
  {
    float sr{ 48000.0f };
    std::atomic<float> params[max_params]{};
    std::atomic<float> gain{ 0.5f };
    std::atomic<int> fade_samples{ 480 }; // ~10 ms at 48 kHz

    std::atomic<patch *> pending{ nullptr };
    patch *current{ nullptr }; // audio thread only (or offline, while stopped)
    patch *fading{ nullptr };  // old patch during crossfade, audio thread only
    int fade_pos{ 0 }, fade_len{ 0 };
    patch *stuck{ nullptr };   // retire queue was full; retry next block
    retire_queue retired;

    float scope[scope_size]{};
    std::atomic<unsigned> scope_head{ 0 };

    stats st;
    sequencer seq;

    float pv[max_params]{};
    float a[max_block]{}, b[max_block]{};

    // Audio thread: render n mono samples into out.
    void render(float *out, int n)
    {
      auto const t0 = std::chrono::steady_clock::now();
      for(int i = 0; i < max_params; ++i) pv[i] = params[i].load(std::memory_order_relaxed);
      if(stuck && retired.push(stuck)) stuck = nullptr;
      if(patch *p = pending.exchange(nullptr, std::memory_order_acq_rel))
      {
        if(fading) retire(fading); // a swap during a fade drops the oldest
        fading = current;
        current = p;
        fade_pos = 0;
        fade_len = std::max(1, fade_samples.load(std::memory_order_relaxed));
        if(!fading) fade_len = 0; // first patch: no fade from silence needed
        st.swaps.fetch_add(1, std::memory_order_relaxed);
      }
      float const g = gain.load(std::memory_order_relaxed);
      for(int off = 0; off < n;)
      {
        // Split at sequencer events so notes start on their exact sample.
        seq.begin(sr);
        int const m = seq.until_event(std::min(max_block, n - off), sr);
        seq.apply(pv, params);
        float *o = out + off;
        if(current) current->process(pv, a, m);
        else std::fill(a, a + m, 0.0f);
        if(fading)
        {
          fading->process(pv, b, m);
          for(int i = 0; i < m; ++i)
          {
            float const x = fade_pos < fade_len ? float(fade_pos) / float(fade_len) : 1.0f;
            o[i] = g * (a[i] * x + b[i] * (1.0f - x));
            ++fade_pos;
          }
          if(fade_pos >= fade_len)
          {
            retire(fading);
            fading = nullptr;
          }
        }
        else
        {
          for(int i = 0; i < m; ++i) o[i] = g * a[i];
        }
        unsigned h = scope_head.load(std::memory_order_relaxed);
        for(int i = 0; i < m; ++i) scope[(h + i) & (scope_size - 1)] = o[i];
        scope_head.store(h + m, std::memory_order_release);
        seq.advance(m);
        off += m;
      }
      auto const ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0).count();
      st.last_block_ns.store(ns, std::memory_order_relaxed);
      if(ns > st.max_block_ns.load(std::memory_order_relaxed))
        st.max_block_ns.store(ns, std::memory_order_relaxed);
      st.blocks.fetch_add(1, std::memory_order_relaxed);
      st.frames.fetch_add(n, std::memory_order_relaxed);
    }

    void retire(patch *p)
    {
      if(p && !retired.push(p))
      {
        // Keep it alive; never free on the audio thread.
        if(!stuck) stuck = p;
      }
    }
  };

  inline engine eng;

  // ---- control-thread API ---------------------------------------------------

  // Free patches the audio thread has finished with. Returns how many.
  inline int collect()
  {
    int n = 0;
    while(patch *p = eng.retired.pop())
    {
      delete p;
      ++n;
    }
    return n;
  }

  // Create, init and queue the named patch. Returns false if unknown.
  inline bool load(char const *name)
  {
    patch *p = make_patch(name);
    if(!p) return false;
    p->init(eng.sr);
    // A pending patch the audio thread never took is ours to free.
    delete eng.pending.exchange(p, std::memory_order_acq_rel);
    collect();
    return true;
  }

  inline void set_param(int i, double v)
  {
    if(i >= 0 && i < max_params) eng.params[i].store(float(v), std::memory_order_relaxed);
  }
  inline double get_param(int i)
  {
    return i >= 0 && i < max_params ? eng.params[i].load(std::memory_order_relaxed) : 0.0;
  }
  inline void set_gain(double g) { eng.gain.store(float(g), std::memory_order_relaxed); }
  inline double get_gain() { return eng.gain.load(std::memory_order_relaxed); }
  inline void set_fade_ms(double ms)
  {
    eng.fade_samples.store(std::max(1, int(ms * 0.001 * eng.sr)), std::memory_order_relaxed);
  }

  // Sequencer control (any thread).
  inline void seq_play(bool on) { eng.seq.playing.store(on, std::memory_order_relaxed); }
  inline bool seq_playing() { return eng.seq.playing.load(std::memory_order_relaxed); }
  inline void seq_set(int track, int step, double note, double vel)
  {
    if(track < 0 || track >= seq_tracks || step < 0 || step >= seq_steps) return;
    eng.seq.note[track][step].store(float(note), std::memory_order_relaxed);
    eng.seq.vel[track][step].store(float(vel), std::memory_order_relaxed);
  }
  inline void seq_voice(int track, int v)
  {
    if(track >= 0 && track < seq_tracks) eng.seq.voice[track].store(v, std::memory_order_relaxed);
  }
  inline void seq_lock(int step, int j, int slot, double v)
  {
    if(step < 0 || step >= seq_steps || j < 0 || j >= seq_locks) return;
    eng.seq.lock_val[step][j].store(float(v), std::memory_order_relaxed);
    eng.seq.lock_slot[step][j].store(slot, std::memory_order_relaxed);
  }
  inline void seq_swing(double s) { eng.seq.swing.store(float(s), std::memory_order_relaxed); }
  inline void seq_timing(double bpm, int steps, int per_beat, double gate)
  {
    eng.seq.bpm.store(float(bpm), std::memory_order_relaxed);
    eng.seq.steps.store(steps, std::memory_order_relaxed);
    eng.seq.per_beat.store(per_beat, std::memory_order_relaxed);
    eng.seq.gate.store(float(gate), std::memory_order_relaxed);
  }
  inline int seq_current() { return eng.seq.current.load(std::memory_order_relaxed); }
  inline long long seq_steps_played() { return eng.seq.steps_played.load(std::memory_order_relaxed); }

  inline long long blocks() { return eng.st.blocks.load(); }
  inline long long frames() { return eng.st.frames.load(); }
  inline long long xruns() { return eng.st.xruns.load(); }
  inline long long swaps() { return eng.st.swaps.load(); }
  inline long long max_block_ns() { return eng.st.max_block_ns.load(); }
  inline long long last_block_ns() { return eng.st.last_block_ns.load(); }
  inline void reset_stats()
  {
    for(auto *c : { &eng.st.blocks, &eng.st.frames, &eng.st.xruns, &eng.st.swaps,
                    &eng.st.max_block_ns, &eng.st.last_block_ns })
      c->store(0);
  }

  // Scope: copy the latest n samples (n <= scope_size) into a control-side
  // buffer, then read them one by one with scope_at. Avoids passing float*
  // through jank.
  inline std::vector<float> scope_snap;
  inline int scope_snapshot(int n)
  {
    n = std::clamp(n, 0, scope_size);
    scope_snap.resize(n);
    unsigned const h = eng.scope_head.load(std::memory_order_acquire);
    for(int i = 0; i < n; ++i) scope_snap[i] = eng.scope[(h - n + i) & (scope_size - 1)];
    return n;
  }
  inline double scope_at(int i)
  {
    return i >= 0 && i < int(scope_snap.size()) ? scope_snap[i] : 0.0;
  }

  // Spectrum of the latest fft_size output samples (Hann window, radix-2
  // FFT), as `bands` log-spaced bands from 20 Hz to 20 kHz in dB (peak bin
  // per band; a full-scale sine reads about 0 dB). Control thread only.
  constexpr int fft_size = 2048;
  inline std::vector<float> spectrum_db;
  inline int spectrum(int bands)
  {
    int const n = fft_size;
    std::vector<std::complex<float>> x(n);
    unsigned const h = eng.scope_head.load(std::memory_order_acquire);
    for(int i = 0; i < n; ++i)
    {
      float const w = 0.5f - 0.5f * std::cos(2.0f * float(M_PI) * i / (n - 1));
      x[i] = eng.scope[(h - n + i) & (scope_size - 1)] * w;
    }
    for(int i = 1, j = 0; i < n; ++i)
    {
      int bit = n >> 1;
      for(; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if(i < j) std::swap(x[i], x[j]);
    }
    for(int len = 2; len <= n; len <<= 1)
    {
      std::complex<float> const wl = std::polar(1.0f, -2.0f * float(M_PI) / len);
      for(int i = 0; i < n; i += len)
      {
        std::complex<float> w{ 1.0f, 0.0f };
        for(int k = 0; k < len / 2; ++k)
        {
          auto const u = x[i + k], v = x[i + k + len / 2] * w;
          x[i + k] = u + v;
          x[i + k + len / 2] = u - v;
          w *= wl;
        }
      }
    }
    float const sr = eng.sr > 0 ? eng.sr : 48000.0f;
    bands = std::clamp(bands, 1, 1024);
    spectrum_db.assign(bands, -120.0f);
    for(int b = 0; b < bands; ++b)
    {
      float const f0 = 20.0f * std::pow(1000.0f, float(b) / bands);
      float const f1 = 20.0f * std::pow(1000.0f, float(b + 1) / bands);
      int k0 = int(f0 * n / sr), k1 = std::max(k0 + 1, int(std::ceil(f1 * n / sr)));
      k1 = std::min(k1, n / 2);
      float m = 0.0f;
      for(int k = k0; k < k1; ++k) m = std::max(m, std::abs(x[k]));
      // Hann's coherent gain is 0.5: a sine of amplitude a peaks at a*n/4.
      spectrum_db[b] = 20.0f * std::log10(std::max(m * 4.0f / n, 1e-6f));
    }
    return bands;
  }
  inline double spectrum_at(int i)
  {
    return i >= 0 && i < int(spectrum_db.size()) ? spectrum_db[i] : -120.0;
  }

  // ---- drivers --------------------------------------------------------------

  enum class driver_kind { none, portaudio, null };
  inline driver_kind driver{ driver_kind::none };
  inline std::string last_error;

  inline char const *error() { return last_error.c_str(); }
  inline bool running() { return driver != driver_kind::none; }

  inline void set_sample_rate(double sr)
  {
    // Only while stopped; patches loaded afterwards init at this rate.
    if(!running()) eng.sr = float(sr);
  }
  inline double sample_rate() { return eng.sr; }

  // PortAudio
  inline PaStream *pa_stream{ nullptr };
  inline bool pa_initialised{ false };

  inline int pa_callback(void const *, void *output, unsigned long frames,
                         PaStreamCallbackTimeInfo const *, PaStreamCallbackFlags flags, void *)
  {
    if(flags & (paOutputUnderflow | paOutputOverflow | paPrimingOutput))
      eng.st.xruns.fetch_add(1, std::memory_order_relaxed);
    float *out = static_cast<float *>(output);
    // Render mono in place at the start of the buffer, then spread to stereo
    // from the back so nothing is overwritten before it is read.
    int const n = int(frames);
    eng.render(out, n);
    for(int i = n - 1; i >= 0; --i) out[2 * i] = out[2 * i + 1] = out[i];
    return paContinue;
  }

  inline bool start_portaudio(double sr, int frames)
  {
    if(running()) { last_error = "already running"; return false; }
    if(!pa_initialised)
    {
      if(PaError e = Pa_Initialize(); e != paNoError) { last_error = Pa_GetErrorText(e); return false; }
      pa_initialised = true;
    }
    eng.sr = float(sr);
    PaError e = Pa_OpenDefaultStream(&pa_stream, 0, 2, paFloat32, sr, frames, pa_callback, nullptr);
    if(e == paNoError) e = Pa_StartStream(pa_stream);
    if(e != paNoError)
    {
      last_error = Pa_GetErrorText(e);
      if(pa_stream) Pa_CloseStream(pa_stream);
      pa_stream = nullptr;
      return false;
    }
    driver = driver_kind::portaudio;
    return true;
  }

  // Null driver: renders blocks on its own thread at real-time pace.
  inline std::thread null_thread;
  inline std::atomic<bool> null_run{ false };

  inline bool start_null(double sr, int frames)
  {
    if(running()) { last_error = "already running"; return false; }
    eng.sr = float(sr);
    null_run = true;
    null_thread = std::thread{ [frames] {
      std::vector<float> buf(frames);
      auto const period = std::chrono::nanoseconds(static_cast<long long>(1e9 * frames / eng.sr));
      auto next = std::chrono::steady_clock::now();
      while(null_run.load(std::memory_order_relaxed))
      {
        eng.render(buf.data(), frames);
        next += period;
        auto const now = std::chrono::steady_clock::now();
        if(now > next + period)
        {
          eng.st.xruns.fetch_add(1, std::memory_order_relaxed);
          next = now;
        }
        std::this_thread::sleep_until(next);
      }
    } };
    driver = driver_kind::null;
    return true;
  }

  inline void stop()
  {
    if(driver == driver_kind::portaudio && pa_stream)
    {
      Pa_StopStream(pa_stream);
      Pa_CloseStream(pa_stream);
      pa_stream = nullptr;
    }
    if(driver == driver_kind::null)
    {
      null_run = false;
      if(null_thread.joinable()) null_thread.join();
    }
    driver = driver_kind::none;
    collect();
  }

  inline char const *driver_name()
  {
    switch(driver)
    {
      case driver_kind::portaudio: return "portaudio";
      case driver_kind::null: return "null";
      default: return "none";
    }
  }

  // Offline render: only while stopped, on the calling thread. Results are
  // read with offline_at and summarised by offline_peak/rms/finite.
  inline std::vector<float> offline;
  inline bool render_offline(int n)
  {
    if(running()) { last_error = "render_offline: engine is running"; return false; }
    offline.assign(std::max(0, n), 0.0f);
    for(int off = 0; off < n; off += max_block)
      eng.render(offline.data() + off, std::min(max_block, n - off));
    collect();
    return true;
  }
  inline double offline_at(int i)
  {
    return i >= 0 && i < int(offline.size()) ? offline[i] : 0.0;
  }
  inline double offline_peak()
  {
    float p = 0;
    for(float x : offline) p = std::max(p, std::fabs(x));
    return p;
  }
  inline double offline_rms()
  {
    if(offline.empty()) return 0;
    double s = 0;
    for(float x : offline) s += double(x) * x;
    return std::sqrt(s / offline.size());
  }
  inline bool offline_finite()
  {
    return std::all_of(offline.begin(), offline.end(), [](float x) { return std::isfinite(x); });
  }
}
