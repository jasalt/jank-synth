#pragma once
#include "engine.hpp"
#include "midi.hpp"

// ClojureNative control thread only. No runtime objects enter the audio engine.
namespace jsynth::control
{
  namespace rt = jank::runtime;
  using rt::object_ref;
  using rt::make_box;
  using rt::detail::native_persistent_vector;

  template<typename Read>
  object_ref samples(int first, int end, Read read)
  {
    auto out = native_persistent_vector{}.transient();
    for(int i = first; i < end; ++i) out.push_back(make_box(read(i)));
    return make_box<rt::obj::persistent_vector>(out.persistent());
  }
  inline object_ref scope_values(int n) { return samples(0, scope_snapshot(n), scope_at); }
  inline object_ref spectrum_values(int n) { return samples(0, spectrum(n), spectrum_at); }
  inline object_ref offline_values(int first, int end) { return samples(first, end, offline_at); }

  inline object_ref meters()
  {
    return make_box<rt::obj::persistent_vector>(native_persistent_vector{
      make_box(driver_name()), make_box(sample_rate()), make_box(blocks()), make_box(frames()),
      make_box(xruns()), make_box(swaps()), make_box(max_block_ns() / 1000.0), make_box(last_block_ns() / 1000.0) });
  }
  inline object_ref event()
  {
    int const kind = midi::poll();
    if(!kind) return rt::jank_nil;
    return make_box<rt::obj::persistent_vector>(native_persistent_vector{
      make_box(kind), make_box(midi::last_channel()), make_box(midi::last_a()), make_box(midi::last_b()) });
  }

  // Resolved locks: {step [[slot value] ...]}. Clear absent slots too.
  inline void locks(object_ref resolved)
  {
    for(int s = 0; s < seq_steps; ++s)
    {
      auto row = rt::get(resolved, make_box(s));
      int j = 0;
      for(auto it = rt::seq(row); it.is_some(); it = rt::next(it))
      {
        auto pair = rt::first(it);
        seq_lock(s, j++, rt::to_int(rt::first(pair)), rt::second(pair).to_real());
      }
      for(; j < seq_locks; ++j) seq_lock(s, j, -1, 0);
    }
  }

  // Normalized track rows are [voice steps]. Decode each step once, repeat
  // short tracks and overwrite all unused cells with rests as before.
  inline void pattern(double bpm, int steps, int per_beat, double gate, double swing,
                      object_ref tracks, object_ref resolved)
  {
    seq_timing(bpm, steps, per_beat, gate);
    seq_swing(swing);
    auto it = rt::seq(tracks);
    for(int t = 0; t < seq_tracks; ++t)
    {
      double notes[seq_steps], velocities[seq_steps];
      int n = 0, voice = -1;
      if(it.is_some())
      {
        auto track = rt::first(it);
        voice = rt::to_int(rt::first(track));
        for(auto st = rt::seq(rt::second(track)); st.is_some() && n < seq_steps; st = rt::next(st))
        {
          auto pair = rt::first(st);
          notes[n] = pair.is_nil() ? -1 : rt::first(pair).to_real();
          velocities[n++] = pair.is_nil() ? 0 : rt::second(pair).to_real();
        }
        it = rt::next(it);
      }
      seq_voice(t, voice);
      for(int s = 0; s < seq_steps; ++s)
        seq_set(t, s, n ? notes[s % n] : -1, n ? velocities[s % n] : 0);
    }
    locks(resolved);
  }
}
