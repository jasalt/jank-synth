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
      for(int off = 0; off < n; off += max_block)
      {
        int const m = std::min(max_block, n - off);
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
  inline void set_fade_ms(double ms)
  {
    eng.fade_samples.store(std::max(1, int(ms * 0.001 * eng.sr)), std::memory_order_relaxed);
  }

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
