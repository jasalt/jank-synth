// ALSA sequencer MIDI input; see midi.hpp.
#include "jank_synth/midi.hpp"

#include <alsa/asoundlib.h>
#include <poll.h>

#include <mutex>

namespace jsynth::midi
{
  namespace
  {
    queue q;
    event last{};
    std::mutex mu; // open/close/connect (control side only)
    snd_seq_t *seq = nullptr;
    int port = -1;
    std::thread reader;
    std::atomic<bool> run{ false };
    std::string err, src_list;

    void read_loop()
    {
      int const nfds = snd_seq_poll_descriptors_count(seq, POLLIN);
      std::vector<pollfd> fds(nfds);
      snd_seq_poll_descriptors(seq, fds.data(), nfds, POLLIN);
      while(run.load(std::memory_order_relaxed))
      {
        // Short timeout so close() can stop us promptly.
        if(::poll(fds.data(), nfds, 50) <= 0) continue;
        snd_seq_event_t *ev = nullptr;
        while(snd_seq_event_input(seq, &ev) >= 0 && ev)
        {
          switch(ev->type)
          {
            case SND_SEQ_EVENT_NOTEON:
              // Velocity 0 note-on is note-off by MIDI convention.
              inject(ev->data.note.velocity ? note_on : note_off, ev->data.note.channel,
                     ev->data.note.note, ev->data.note.velocity);
              break;
            case SND_SEQ_EVENT_NOTEOFF:
              inject(note_off, ev->data.note.channel, ev->data.note.note, ev->data.note.velocity);
              break;
            case SND_SEQ_EVENT_CONTROLLER:
              inject(cc, ev->data.control.channel, int(ev->data.control.param), ev->data.control.value);
              break;
            case SND_SEQ_EVENT_PITCHBEND:
              inject(pitch_bend, ev->data.control.channel, ev->data.control.value, 0);
              break;
            case SND_SEQ_EVENT_PGMCHANGE:
              inject(program, ev->data.control.channel, ev->data.control.value, 0);
              break;
            default: break;
          }
          if(snd_seq_event_input_pending(seq, 0) <= 0) break;
        }
      }
    }
  }

  bool open()
  {
    std::lock_guard<std::mutex> l{ mu };
    if(seq) return true;
    if(int e = snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK); e < 0)
    {
      err = std::string("snd_seq_open: ") + snd_strerror(e);
      seq = nullptr;
      return false;
    }
    snd_seq_set_client_name(seq, "jank-synth");
    port = snd_seq_create_simple_port(seq, "in", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
                                      SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if(port < 0)
    {
      err = std::string("create port: ") + snd_strerror(port);
      snd_seq_close(seq);
      seq = nullptr;
      return false;
    }
    run = true;
    reader = std::thread{ read_loop };
    return true;
  }

  void close()
  {
    std::lock_guard<std::mutex> l{ mu };
    if(!seq) return;
    run = false;
    if(reader.joinable()) reader.join();
    snd_seq_close(seq);
    seq = nullptr;
    port = -1;
  }

  bool is_open()
  {
    std::lock_guard<std::mutex> l{ mu };
    return seq != nullptr;
  }

  namespace
  {
    // Calls f(client, port, name) for each readable, subscribable port
    // other than the system clients and ourselves.
    template <typename F>
    void each_source(F f)
    {
      snd_seq_client_info_t *ci;
      snd_seq_port_info_t *pi;
      snd_seq_client_info_alloca(&ci);
      snd_seq_port_info_alloca(&pi);
      int const self = snd_seq_client_id(seq);
      snd_seq_client_info_set_client(ci, -1);
      while(snd_seq_query_next_client(seq, ci) >= 0)
      {
        int const c = snd_seq_client_info_get_client(ci);
        if(c == SND_SEQ_CLIENT_SYSTEM || c == self) continue;
        snd_seq_port_info_set_client(pi, c);
        snd_seq_port_info_set_port(pi, -1);
        while(snd_seq_query_next_port(seq, pi) >= 0)
        {
          unsigned const need = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
          if((snd_seq_port_info_get_capability(pi) & need) != need) continue;
          if(snd_seq_port_info_get_capability(pi) & SND_SEQ_PORT_CAP_NO_EXPORT) continue;
          f(c, snd_seq_port_info_get_port(pi),
            std::string(snd_seq_client_info_get_name(ci)) + ":" + snd_seq_port_info_get_name(pi));
        }
      }
    }
  }

  int connect_all()
  {
    std::lock_guard<std::mutex> l{ mu };
    if(!seq) return 0;
    int n = 0;
    each_source([&](int c, int p, std::string const &) {
      if(snd_seq_connect_from(seq, port, c, p) >= 0) ++n;
    });
    return n;
  }

  char const *sources()
  {
    std::lock_guard<std::mutex> l{ mu };
    src_list.clear();
    if(seq)
      each_source([&](int c, int p, std::string const &name) {
        src_list += std::to_string(c) + ":" + std::to_string(p) + " " + name + "\n";
      });
    return src_list.c_str();
  }

  char const *error() { return err.c_str(); }

  void inject(int kind, int channel, int a, int b) { q.push(event{ kind, channel, a, b }); }

  int poll() { return q.pop(last) ? last.kind : 0; }
  int last_channel() { return last.channel; }
  int last_a() { return last.a; }
  int last_b() { return last.b; }
  long long dropped() { return q.dropped.load(std::memory_order_relaxed); }
}
