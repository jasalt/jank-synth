// Fixed CLAP wrapper for an exported jank-synth patch. jank-synth.export
// writes patch.cpp (the generated patch, the same C++ the live engine
// compiles) and patch_info.hpp (ids, params, samples) next to this file.
// No jank runtime: the plugin is DaisySP + the patch + this file.
//
// Behaviour matches the live engine so renders can be compared sample for
// sample: params are a float array (note slots 0..63, live params from 64),
// process() runs in chunks of jsynth::max_block, events split the block,
// and voice allocation is a port of jank-synth.core's (same note reuses its
// voice, else least recently used free voice, else steal the oldest).
#include "jank_synth/patch.hpp"
#include "patch_info.hpp"

#include <clap/clap.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace
{
  namespace info = jsynth::exported;

  struct voice_state
  {
    int note{ -1 };
    bool on{ false };
    long long t{ -1 };
  };

  struct plugin
  {
    clap_plugin_t clap{};
    clap_host_t const *host{};
    std::unique_ptr<jsynth::patch> p;
    float params[jsynth::max_params]{};
    // Main-thread view of param values (get_value), written by process().
    std::atomic<float> shown[info::param_count > 0 ? info::param_count : 1];
    voice_state voices[jsynth::max_voices];
    std::atomic<bool> dirty{ false }; // shown[] changed off the audio thread
    long long clock{ 0 };
    float counter{ 0 };
    float buf[jsynth::max_block]{};
    // Exported pattern (info::has_pattern): plays while the host transport
    // runs. pv is params plus what the sequencer overrides (its voices'
    // note slots, locked params), so knobs and keyboard voices stay intact.
    jsynth::sequencer seq;
    float pv[jsynth::max_params]{};
    double sr{ 48000.0 };
    bool was_playing{ false };
    double next_beats{ 0 }; // where the transport should be next block

    plugin()
    {
      info::load_pattern(seq);
      for(int i = 0; i < info::param_count; ++i)
      {
        params[info::params[i].slot] = info::params[i].def;
        shown[i].store(info::params[i].def);
      }
    }

    int param_index(clap_id id) const
    {
      return id < clap_id(info::param_count) ? int(id) : -1;
    }

    void set_param(clap_id id, double v)
    {
      int const i = param_index(id);
      if(i < 0) return;
      auto const &pi = info::params[i];
      float const x = std::clamp(float(v), pi.min, pi.max);
      params[pi.slot] = x;
      shown[i].store(x, std::memory_order_relaxed);
    }

    int pick_voice(int n) const
    {
      int const k = info::voices;
      for(int v = 0; v < k; ++v)
        if(voices[v].on && voices[v].note == n) return v;
      int best = -1;
      for(int v = 0; v < k; ++v)
        if(!voices[v].on && (best < 0 || voices[v].t < voices[best].t)) best = v;
      if(best >= 0) return best;
      best = 0;
      for(int v = 1; v < k; ++v)
        if(voices[v].t < voices[best].t) best = v;
      return best;
    }

    void note_on(int n, double vel)
    {
      int const v = pick_voice(n);
      voices[v] = { n, true, clock++ };
      counter += 1.0f;
      float *s = params + jsynth::note_stride * v;
      s[0] = float(440.0 * std::pow(2.0, (n - 69) / 12.0));
      s[2] = float(vel);
      s[1] = 1.0f;
      s[3] = counter;
    }

    void note_off(int n)
    {
      for(int v = 0; v < info::voices; ++v)
        if(voices[v].on && (n < 0 || voices[v].note == n))
        {
          voices[v].on = false;
          params[jsynth::note_stride * v + 1] = 0.0f;
        }
    }

    void event(clap_event_header_t const *h)
    {
      if(h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
      switch(h->type)
      {
        case CLAP_EVENT_NOTE_ON:
        {
          auto const *e = reinterpret_cast<clap_event_note_t const *>(h);
          // Velocity 0 note-on is a note-off, as in MIDI.
          if(e->velocity <= 0.0) note_off(e->key);
          else note_on(e->key, e->velocity);
          break;
        }
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE:
          note_off(reinterpret_cast<clap_event_note_t const *>(h)->key);
          break;
        case CLAP_EVENT_MIDI:
        {
          auto const *e = reinterpret_cast<clap_event_midi_t const *>(h);
          int const st = e->data[0] & 0xF0;
          if(st == 0x90 && e->data[2] > 0) note_on(e->data[1], e->data[2] / 127.0);
          else if(st == 0x80 || st == 0x90) note_off(e->data[1]);
          else if(st == 0xB0 && e->data[1] == 123) note_off(-1);
          // Mod wheel drives :wheel modulators, as in the engine.
          else if(st == 0xB0 && e->data[1] == 1) params[jsynth::ctl_wheel] = e->data[2] / 127.0f;
          // Pitch bend, 14 bits centred on 8192: ±2 semitones.
          else if(st == 0xE0)
            params[jsynth::ctl_bend] = 2.0f * float((e->data[2] << 7 | e->data[1]) - 8192) / 8192.0f;
          break;
        }
        case CLAP_EVENT_PARAM_VALUE:
        {
          auto const *e = reinterpret_cast<clap_event_param_value_t const *>(h);
          set_param(e->param_id, e->value);
          break;
        }
        default: break;
      }
    }

    // Render n frames of mono into both outputs, in max_block chunks.
    void render(float *l, float *r, uint32_t n)
    {
      for(uint32_t off = 0; off < n;)
      {
        int m = int(std::min<uint32_t>(jsynth::max_block, n - off));
        float const *in = params;
        if(info::has_pattern)
        {
          // As engine.hpp render(): split at sequencer events.
          seq.begin(float(sr));
          m = seq.until_event(m, float(sr));
          std::copy(params, params + jsynth::max_params, pv);
          seq.apply(pv, [this](int sl) { return params[sl]; });
          in = pv;
        }
        if(p) p->process(in, buf, m);
        else std::fill(buf, buf + m, 0.0f);
        if(info::has_pattern) seq.advance(m);
        for(int i = 0; i < m; ++i)
        {
          float const x = info::gain * buf[i]; // as engine.hpp render()
          if(l) l[off + i] = x;
          if(r) r[off + i] = x;
        }
        off += uint32_t(m);
      }
    }

    void take_shown()
    {
      if(dirty.exchange(false, std::memory_order_acquire))
        for(int i = 0; i < info::param_count; ++i)
          params[info::params[i].slot] = shown[i].load(std::memory_order_relaxed);
    }

    // Follow the host transport: run while it plays, take its tempo, and
    // jump when it starts or its position jumps (loops, seeks).
    void follow(clap_event_transport_t const *t, uint32_t frames)
    {
      bool const playing = t && (t->flags & CLAP_TRANSPORT_IS_PLAYING);
      if(t && (t->flags & CLAP_TRANSPORT_HAS_TEMPO) && t->tempo > 0.0)
        seq.bpm.store(float(t->tempo), std::memory_order_relaxed);
      if(!playing)
      {
        seq.playing.store(false, std::memory_order_relaxed);
        was_playing = false;
        return;
      }
      double const beats = (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE)
                             ? double(t->song_pos_beats) / double(CLAP_BEATTIME_FACTOR)
                             : (was_playing ? next_beats : 0.0);
      seq.playing.store(true, std::memory_order_relaxed);
      if(!was_playing || std::fabs(beats - next_beats) > 0.01) seq.locate(beats, float(sr));
      was_playing = true;
      next_beats = beats + double(frames) / sr * double(seq.bpm.load(std::memory_order_relaxed)) / 60.0;
    }

    clap_process_status process(clap_process_t const *pr)
    {
      take_shown();
      if(info::has_pattern) follow(pr->transport, pr->frames_count);
      if(pr->audio_outputs_count < 1) return CLAP_PROCESS_ERROR;
      auto const &out = pr->audio_outputs[0];
      float *l = out.data32 ? out.data32[0] : nullptr;
      float *r = out.data32 && out.channel_count > 1 ? out.data32[1] : nullptr;
      uint32_t const n = pr->frames_count;
      uint32_t const count = pr->in_events ? pr->in_events->size(pr->in_events) : 0;
      uint32_t pos = 0;
      for(uint32_t k = 0; k < count; ++k)
      {
        auto const *h = pr->in_events->get(pr->in_events, k);
        uint32_t const t = std::min(h->time, n);
        if(t > pos)
        {
          render(l ? l + pos : nullptr, r ? r + pos : nullptr, t - pos);
          pos = t;
        }
        event(h);
      }
      if(pos < n) render(l ? l + pos : nullptr, r ? r + pos : nullptr, n - pos);
      return CLAP_PROCESS_CONTINUE;
    }
  };

  plugin *self(clap_plugin_t const *c) { return static_cast<plugin *>(c->plugin_data); }

  // ---- descriptor -----------------------------------------------------------

  char const *const features[] = { CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER,
                                   CLAP_PLUGIN_FEATURE_STEREO, nullptr };

  clap_plugin_descriptor_t const descriptor = {
    CLAP_VERSION_INIT,
    info::plugin_id,
    info::plugin_name,
    "jank-synth",
    "https://github.com/jasalt/jank-synth",
    "",
    "",
    "0.1.0",
    "A jank-synth patch exported as a CLAP plugin",
    features,
  };

  // ---- extensions -----------------------------------------------------------

  uint32_t audio_ports_count(clap_plugin_t const *, bool is_input) { return is_input ? 0 : 1; }
  bool audio_ports_get(clap_plugin_t const *, uint32_t index, bool is_input, clap_audio_port_info_t *i)
  {
    if(is_input || index != 0) return false;
    i->id = 0;
    std::snprintf(i->name, sizeof i->name, "out");
    i->flags = CLAP_AUDIO_PORT_IS_MAIN;
    i->channel_count = 2;
    i->port_type = CLAP_PORT_STEREO;
    i->in_place_pair = CLAP_INVALID_ID;
    return true;
  }
  clap_plugin_audio_ports_t const audio_ports = { audio_ports_count, audio_ports_get };

  uint32_t note_ports_count(clap_plugin_t const *, bool is_input) { return is_input ? 1 : 0; }
  bool note_ports_get(clap_plugin_t const *, uint32_t index, bool is_input, clap_note_port_info_t *i)
  {
    if(!is_input || index != 0) return false;
    i->id = 0;
    i->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    i->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    std::snprintf(i->name, sizeof i->name, "notes");
    return true;
  }
  clap_plugin_note_ports_t const note_ports = { note_ports_count, note_ports_get };

  uint32_t params_count(clap_plugin_t const *) { return uint32_t(info::param_count); }
  bool params_get_info(clap_plugin_t const *, uint32_t index, clap_param_info_t *i)
  {
    if(index >= uint32_t(info::param_count)) return false;
    auto const &pi = info::params[index];
    std::memset(i, 0, sizeof *i);
    i->id = index;
    i->flags = CLAP_PARAM_IS_AUTOMATABLE;
    std::snprintf(i->name, sizeof i->name, "%s %s", pi.module, pi.name);
    std::snprintf(i->module, sizeof i->module, "%s", pi.module);
    i->min_value = pi.min;
    i->max_value = pi.max;
    i->default_value = pi.def;
    return true;
  }
  bool params_get_value(clap_plugin_t const *c, clap_id id, double *v)
  {
    int const i = self(c)->param_index(id);
    if(i < 0) return false;
    *v = self(c)->shown[i].load(std::memory_order_relaxed);
    return true;
  }
  bool params_value_to_text(clap_plugin_t const *c, clap_id id, double v, char *out, uint32_t size)
  {
    int const i = self(c)->param_index(id);
    if(i < 0) return false;
    std::snprintf(out, size, "%.4g%s%s", v, info::params[i].unit[0] ? " " : "", info::params[i].unit);
    return true;
  }
  bool params_text_to_value(clap_plugin_t const *c, clap_id id, char const *text, double *v)
  {
    if(self(c)->param_index(id) < 0) return false;
    char *end = nullptr;
    *v = std::strtod(text, &end);
    return end != text;
  }
  void params_flush(clap_plugin_t const *c, clap_input_events_t const *in, clap_output_events_t const *)
  {
    uint32_t const n = in ? in->size(in) : 0;
    for(uint32_t k = 0; k < n; ++k) self(c)->event(in->get(in, k));
  }
  clap_plugin_params_t const params_ext = { params_count, params_get_info, params_get_value,
                                            params_value_to_text, params_text_to_value, params_flush };

  // State: a header line, then "index value" per param, as text. Loading
  // runs on the main thread: it sets the shown values and flags them for
  // the audio thread, which copies them in at its next process().
  char const state_magic[] = "jank-synth-state 1\n";

  bool write_all(clap_ostream_t const *s, char const *p, size_t n)
  {
    while(n > 0)
    {
      int64_t const w = s->write(s, p, n);
      if(w <= 0) return false;
      p += w;
      n -= size_t(w);
    }
    return true;
  }

  bool state_save(clap_plugin_t const *c, clap_ostream_t const *s)
  {
    std::string text = state_magic;
    char line[64];
    for(int i = 0; i < info::param_count; ++i)
    {
      std::snprintf(line, sizeof line, "%d %.9g\n", i, double(self(c)->shown[i].load()));
      text += line;
    }
    return write_all(s, text.data(), text.size());
  }

  bool state_load(clap_plugin_t const *c, clap_istream_t const *s)
  {
    std::string text;
    char chunk[512];
    for(int64_t n; (n = s->read(s, chunk, sizeof chunk)) > 0;)
    {
      text.append(chunk, size_t(n));
      if(text.size() > (1u << 20)) return false; // not ours
    }
    if(text.compare(0, sizeof state_magic - 1, state_magic) != 0) return false;
    auto *pl = self(c);
    char const *p = text.c_str() + sizeof state_magic - 1;
    // strtod only: with glibc >= 2.38 headers, sscanf and strtol bind to
    // __isoc23_* symbols that older hosts' glibc (e.g. Flatpak runtimes)
    // lacks, and the plugin then fails to load.
    for(;;)
    {
      char *e1 = nullptr, *e2 = nullptr;
      double const id = std::strtod(p, &e1);
      if(e1 == p) break;
      double const v = std::strtod(e1, &e2);
      if(e2 == e1) break;
      int const i = int(id);
      int const used = int(e2 - p);
      if(i >= 0 && i < info::param_count)
      {
        auto const &pi = info::params[i];
        pl->shown[i].store(std::clamp(float(v), pi.min, pi.max), std::memory_order_relaxed);
      }
      p += used;
    }
    pl->dirty.store(true, std::memory_order_release);
    // Tell the host the values changed (load runs on the main thread).
    if(auto const *hp = static_cast<clap_host_params_t const *>(
         pl->host->get_extension(pl->host, CLAP_EXT_PARAMS)))
      hp->rescan(pl->host, CLAP_PARAM_RESCAN_VALUES);
    return true;
  }
  clap_plugin_state_t const state_ext = { state_save, state_load };

  // ---- plugin ---------------------------------------------------------------

  bool p_init(clap_plugin_t const *) { return true; }
  void p_destroy(clap_plugin_t const *c) { delete self(c); }
  bool p_activate(clap_plugin_t const *c, double sr, uint32_t, uint32_t)
  {
    info::put_samples(sr);
    jsynth::patch *p = jsynth::make_patch(info::patch_name);
    if(!p) return false;
    p->init(float(sr));
    self(c)->sr = sr;
    self(c)->take_shown();
    // A zero-length render arms note detection (last_note_), so the first
    // note triggers like every later one.
    p->process(self(c)->params, self(c)->buf, 0);
    self(c)->p.reset(p);
    return true;
  }
  void p_deactivate(clap_plugin_t const *c) { self(c)->p.reset(); }
  bool p_start_processing(clap_plugin_t const *) { return true; }
  void p_stop_processing(clap_plugin_t const *) {}
  void p_reset(clap_plugin_t const *c) { self(c)->note_off(-1); }
  clap_process_status p_process(clap_plugin_t const *c, clap_process_t const *pr) { return self(c)->process(pr); }
  // clap-wrapper's VST3 hints (clapwrapper/vst3.h, declared here so the CLAP
  // build doesn't need the wrapper). VST3 delivers CCs and bend only as
  // parameters, which the wrapper creates per MIDI channel: 130 each. The
  // plugin ignores channels, so one is enough (130 params instead of 2080).
  struct as_vst3_t
  {
    uint32_t(CLAP_ABI *get_num_midi_channels)(clap_plugin_t const *, uint32_t);
    uint32_t(CLAP_ABI *supported_note_expressions)(clap_plugin_t const *);
  };
  as_vst3_t const as_vst3{ [](clap_plugin_t const *, uint32_t) -> uint32_t { return 1; },
                           [](clap_plugin_t const *) -> uint32_t { return 0; } };

  void const *p_get_extension(clap_plugin_t const *, char const *id)
  {
    if(!std::strcmp(id, "clap.plugin-info-as-vst3/0")) return &as_vst3;
    if(!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &audio_ports;
    if(!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &note_ports;
    if(!std::strcmp(id, CLAP_EXT_PARAMS)) return &params_ext;
    if(!std::strcmp(id, CLAP_EXT_STATE)) return &state_ext;
    return nullptr;
  }
  void p_on_main_thread(clap_plugin_t const *) {}

  // ---- factory and entry ----------------------------------------------------

  uint32_t f_count(clap_plugin_factory_t const *) { return 1; }
  clap_plugin_descriptor_t const *f_descriptor(clap_plugin_factory_t const *, uint32_t i)
  {
    return i == 0 ? &descriptor : nullptr;
  }
  clap_plugin_t const *f_create(clap_plugin_factory_t const *, clap_host_t const *host, char const *id)
  {
    if(std::strcmp(id, descriptor.id)) return nullptr;
    auto *pl = new plugin;
    pl->host = host;
    pl->clap = { &descriptor, pl, p_init, p_destroy, p_activate, p_deactivate, p_start_processing,
                 p_stop_processing, p_reset, p_process, p_get_extension, p_on_main_thread };
    return &pl->clap;
  }
  clap_plugin_factory_t const factory = { f_count, f_descriptor, f_create };

  bool e_init(char const *) { return true; }
  void e_deinit() {}
  void const *e_factory(char const *id)
  {
    return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &factory;
  }
}

extern "C" CLAP_EXPORT clap_plugin_entry_t const clap_entry = { CLAP_VERSION_INIT, e_init, e_deinit, e_factory };
