// MIDI input via the ALSA sequencer (PipeWire exposes it too). A reader
// thread turns events into a lock-free queue of small structs; jank drains
// the queue on its own thread (midi_poll / midi_event_*), where voice
// allocation lives. MIDI never touches the audio thread directly.
//
// The client is named "jank-synth" with one writable port "in". Connect a
// device with `aconnect <device> jank-synth`, or let midi_open connect every
// readable hardware port (midi_connect_all).
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace jsynth::midi
{
  enum kind : int
  {
    note_on = 1,  // a = note, b = velocity 1..127
    note_off = 2, // a = note, b = release velocity
    cc = 3,       // a = controller, b = value 0..127
    pitch_bend = 4, // a = -8192..8191
    program = 5,  // a = program
  };

  struct event
  {
    int kind, channel, a, b;
  };

  // Producers (reader thread, inject) take a mutex; one consumer (poll).
  // Neither side is the audio thread.
  struct queue
  {
    static constexpr unsigned size = 1024;
    event items[size]{};
    std::atomic<unsigned> head{ 0 }, tail{ 0 };
    std::atomic<long long> dropped{ 0 };
    std::mutex producer;

    bool push(event e)
    {
      std::lock_guard<std::mutex> l{ producer };
      auto const h = head.load(std::memory_order_relaxed);
      if(h - tail.load(std::memory_order_acquire) == size)
      {
        dropped.fetch_add(1, std::memory_order_relaxed);
        return false;
      }
      items[h % size] = e;
      head.store(h + 1, std::memory_order_release);
      return true;
    }

    bool pop(event &e)
    {
      auto const t = tail.load(std::memory_order_relaxed);
      if(t == head.load(std::memory_order_acquire)) return false;
      e = items[t % size];
      tail.store(t + 1, std::memory_order_release);
      return true;
    }
  };

  // Defined in midi.cpp (libjanksynth.so).
  bool open();        // create the client and start the reader; idempotent
  void close();
  bool is_open();
  int connect_all();  // subscribe to every readable non-system port; count
  char const *error();
  char const *sources(); // "client:port name\n..." of readable ports

  // Tests and other producers (the reader uses this too).
  void inject(int kind, int channel, int a, int b);

  // Consumer side, for jank: poll() pops one event into `last` and returns
  // its kind, or 0 if the queue is empty.
  int poll();
  int last_channel();
  int last_a();
  int last_b();
  long long dropped();
}
