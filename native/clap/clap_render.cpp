// Minimal CLAP host for tests and offline renders of exported plugins:
//   clap_render plugin.clap script.txt out.f32 [sample-rate]
// script lines (block sizes match the engine's render! calls):
//   render N           process N frames
//   on KEY VEL         note on (velocity 0..1) at the next render
//   off KEY            note off
//   param ID VALUE     set CLAP param
//   midi B0 B1 B2      raw MIDI message (decimal bytes)
//   transport BPM BEAT start the host transport at song position BEAT
//                      (it then advances with each render)
//   transport stop     stop it
// Writes the left channel as raw 32-bit floats. Prints the plugin's id and
// param list to stdout.
#include <clap/clap.h>

#include <dlfcn.h>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
  std::vector<clap_event_header_t const *> pending;
  uint32_t ev_size(clap_input_events_t const *) { return uint32_t(pending.size()); }
  clap_event_header_t const *ev_get(clap_input_events_t const *, uint32_t i) { return pending[i]; }
  bool out_push(clap_output_events_t const *, clap_event_header_t const *) { return true; }
  void const *host_ext(clap_host_t const *, char const *) { return nullptr; }
  void host_noop(clap_host_t const *) {}

  clap_host_t const host = { CLAP_VERSION_INIT, nullptr, "jank-synth clap_render", "jank-synth", "", "0.1",
                             host_ext, host_noop, host_noop, host_noop };
}

int main(int argc, char **argv)
{
  if(argc < 4)
  {
    std::fprintf(stderr, "usage: %s plugin.clap script out.f32 [sr]\n", argv[0]);
    return 2;
  }
  double const sr = argc > 4 ? std::atof(argv[4]) : 48000.0;
  void *so = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if(!so) { std::fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }
  auto const *entry = static_cast<clap_plugin_entry_t const *>(dlsym(so, "clap_entry"));
  if(!entry || !entry->init(argv[1])) { std::fprintf(stderr, "no clap_entry\n"); return 1; }
  auto const *fac = static_cast<clap_plugin_factory_t const *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
  if(!fac || fac->get_plugin_count(fac) < 1) { std::fprintf(stderr, "no plugins\n"); return 1; }
  auto const *desc = fac->get_plugin_descriptor(fac, 0);
  std::printf("id %s\nname %s\n", desc->id, desc->name);
  clap_plugin_t const *pl = fac->create_plugin(fac, &host, desc->id);
  if(!pl || !pl->init(pl)) { std::fprintf(stderr, "create failed\n"); return 1; }
  auto const *params = static_cast<clap_plugin_params_t const *>(pl->get_extension(pl, CLAP_EXT_PARAMS));
  auto const *ports = static_cast<clap_plugin_audio_ports_t const *>(pl->get_extension(pl, CLAP_EXT_AUDIO_PORTS));
  auto const *notes = static_cast<clap_plugin_note_ports_t const *>(pl->get_extension(pl, CLAP_EXT_NOTE_PORTS));
  auto const *state = static_cast<clap_plugin_state_t const *>(pl->get_extension(pl, CLAP_EXT_STATE));
  std::printf("extensions params %d audio-ports %d note-ports %d state %d\n", params != nullptr,
              ports != nullptr, notes != nullptr, state != nullptr);
  if(params)
    for(uint32_t i = 0; i < params->count(pl); ++i)
    {
      clap_param_info_t info;
      double v = 0;
      params->get_info(pl, i, &info);
      params->get_value(pl, info.id, &v);
      std::printf("param %u %s [%g %g] %g\n", info.id, info.name, info.min_value, info.max_value, v);
    }
  if(!pl->activate(pl, sr, 1, 4096)) { std::fprintf(stderr, "activate failed\n"); return 1; }
  pl->start_processing(pl);

  std::ifstream script(argv[2]);
  std::ofstream out(argv[3], std::ios::binary);
  std::vector<clap_event_note_t> notes_ev;
  std::vector<clap_event_param_value_t> params_ev;
  std::vector<clap_event_midi_t> midi_ev;
  notes_ev.reserve(1024);
  params_ev.reserve(1024);
  midi_ev.reserve(1024);
  clap_input_events_t const in = { nullptr, ev_size, ev_get };
  clap_output_events_t const outev = { nullptr, out_push };
  std::string line;
  long long total = 0;
  bool playing = false;
  double tempo = 120.0, beat = 0.0;
  while(std::getline(script, line))
  {
    std::istringstream ls(line);
    std::string cmd;
    ls >> cmd;
    if(cmd == "on" || cmd == "off")
    {
      int key = 0;
      double vel = 0;
      ls >> key >> vel;
      clap_event_note_t e{};
      e.header = { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID,
                   uint16_t(cmd == "on" ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0 };
      e.note_id = -1; e.port_index = 0; e.channel = 0; e.key = int16_t(key); e.velocity = vel;
      notes_ev.push_back(e);
      pending.push_back(&notes_ev.back().header);
    }
    else if(cmd == "midi")
    {
      int b0 = 0, b1 = 0, b2 = 0;
      ls >> b0 >> b1 >> b2;
      clap_event_midi_t e{};
      e.header = { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0 };
      e.port_index = 0;
      e.data[0] = uint8_t(b0); e.data[1] = uint8_t(b1); e.data[2] = uint8_t(b2);
      midi_ev.push_back(e);
      pending.push_back(&midi_ev.back().header);
    }
    else if(cmd == "param")
    {
      unsigned id = 0;
      double v = 0;
      ls >> id >> v;
      clap_event_param_value_t e{};
      e.header = { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
      e.param_id = id; e.cookie = nullptr; e.note_id = -1; e.port_index = -1; e.channel = -1; e.key = -1;
      e.value = v;
      params_ev.push_back(e);
      pending.push_back(&params_ev.back().header);
    }
    else if(cmd == "transport")
    {
      std::string a;
      ls >> a;
      if(a == "stop") playing = false;
      else
      {
        tempo = std::atof(a.c_str());
        ls >> beat;
        playing = true;
      }
    }
    else if(cmd == "render")
    {
      uint32_t n = 0;
      ls >> n;
      clap_event_transport_t tr{};
      tr.header = { sizeof tr, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0 };
      tr.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE
                 | (playing ? CLAP_TRANSPORT_IS_PLAYING : 0);
      tr.tempo = tempo;
      tr.song_pos_beats = clap_beattime(std::llround(beat * double(CLAP_BEATTIME_FACTOR)));
      std::vector<float> l(n), r(n);
      float *chans[2] = { l.data(), r.data() };
      clap_audio_buffer_t ob{};
      ob.data32 = chans;
      ob.channel_count = 2;
      clap_process_t pr{};
      pr.steady_time = total;
      pr.frames_count = n;
      pr.audio_outputs = &ob;
      pr.audio_outputs_count = 1;
      pr.in_events = &in;
      pr.out_events = &outev;
      pr.transport = &tr;
      pl->process(pl, &pr);
      if(playing) beat += double(n) / sr * tempo / 60.0;
      pending.clear();
      out.write(reinterpret_cast<char const *>(l.data()), std::streamsize(n * sizeof(float)));
      total += n;
    }
  }
  pl->stop_processing(pl);
  pl->deactivate(pl);
  pl->destroy(pl);
  entry->deinit();
  std::printf("rendered %lld\n", total);
  return 0;
}
