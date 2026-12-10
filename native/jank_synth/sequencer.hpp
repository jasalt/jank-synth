// Step sequencer on the sample clock, shared by the live engine and
// exported plugins (so a plugin plays a pattern exactly as the engine does).
#pragma once

#include "jank_synth/patch.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace jsynth
{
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

    // Jump to a song position (host transport), in beats from the start.
    // The step containing it starts playing at the next begin(): its notes
    // trigger even when the position falls mid-step, as a host playing from
    // the middle of a bar would expect. Call while playing is set.
    void locate(double beats, float sr)
    {
      int const n = std::clamp(steps.load(std::memory_order_relaxed), 1, seq_steps);
      int const pb = std::max(1, per_beat.load(std::memory_order_relaxed));
      // Swing keeps a pair of steps at two unswung steps' length, so count
      // whole pairs, then place the remainder in the pair's first or second
      // step. (Odd step counts break pairs at the wrap; close enough.)
      double const unit = sr * 60.0 / std::max(1.0f, bpm.load(std::memory_order_relaxed)) / pb;
      double const in_steps = std::max(0.0, beats) * pb;
      long long const pairs = (long long)(in_steps / 2.0);
      double samples_in = (in_steps - 2.0 * double(pairs)) * unit;
      int s = int((pairs * 2) % n);
      if(samples_in >= step_len(sr, s))
      {
        samples_in -= step_len(sr, s);
        s = (s + 1) % n;
      }
      // begin() advances from step-1 when pos reaches its length.
      step = (s + n - 1) % n;
      pos = step_len(sr, step) + samples_in;
      gate_open = false;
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
    // knob(slot): the unlocked value of a slot.
    template <typename Knob>
    void apply(float *pv, Knob const &knob)
    {
      // Unlock what the previous sub-block locked; the step may have changed.
      for(int &sl : locked)
        if(sl >= 0)
        {
          pv[sl] = knob(sl);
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

}
