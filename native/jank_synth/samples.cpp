// Named sample buffers for patches (granular player), in libjanksynth.so so
// the AOT binary and runtime-compiled patches share them. See patch.hpp.
#include "jank_synth/patch.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

namespace jsynth
{
  namespace
  {
    std::mutex mu;
    std::map<std::string, sample_ref> &table()
    {
      static std::map<std::string, sample_ref> t;
      return t;
    }
    std::string err, names;

    sample_ref finish(std::vector<float> v)
    {
      if(v.empty()) v.push_back(0.0f);
      return std::make_shared<std::vector<float>>(std::move(v));
    }

    template <typename T>
    T read_le(unsigned char const *p)
    {
      T x;
      std::memcpy(&x, p, sizeof x);
      return x;
    }
  }

  char const *list_dir(char const *dir)
  {
    thread_local std::string out;
    out.clear();
    std::error_code ec;
    for(auto const &e : std::filesystem::directory_iterator(dir, ec))
      if(e.is_regular_file(ec)) { out += e.path().filename().string(); out += '\n'; }
    return out.c_str();
  }

  bool make_dirs(char const *dir)
  {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return std::filesystem::is_directory(dir, ec);
  }

  char const *cwd()
  {
    thread_local std::string out;
    std::error_code ec;
    out = std::filesystem::current_path(ec).string();
    return out.c_str();
  }

  int run_command(char const *cmd) { return std::system(cmd); }

  sample_ref sample_get(char const *name)
  {
    std::lock_guard<std::mutex> l{ mu };
    auto it = table().find(name);
    if(it != table().end()) return it->second;
    static sample_ref const silent = finish({ 0.0f, 0.0f });
    return silent;
  }

  int sample_length(sample_ref const &s) { return int(s->size()); }

  bool sample_known(char const *name)
  {
    std::lock_guard<std::mutex> l{ mu };
    return table().count(name) != 0;
  }

  char const *sample_names()
  {
    std::lock_guard<std::mutex> l{ mu };
    names.clear();
    for(auto const &[k, _] : table()) names += k + "\n";
    return names.c_str();
  }

  char const *sample_error() { return err.c_str(); }

  void sample_put(char const *name, std::vector<float> data)
  {
    auto ref = finish(std::move(data));
    std::lock_guard<std::mutex> l{ mu };
    // Patches hold their own reference, so replacing frees nothing in use.
    table()[name] = std::move(ref);
  }

  std::vector<float> resample(std::vector<float> v, double from, double to)
  {
    if(to <= 0 || from <= 0 || std::fabs(to - from) <= 0.5 || v.size() < 2) return v;
    size_t const frames = v.size();
    std::vector<float> out(std::max<size_t>(size_t(double(frames) * to / from), 1));
    for(size_t i = 0; i < out.size(); ++i)
    {
      double const t = double(i) * from / to;
      size_t const k = std::min(size_t(t), frames - 2);
      double const a = std::min(1.0, t - double(k));
      out[i] = float(v[k] * (1 - a) + v[k + 1] * a);
    }
    return out;
  }

  bool sample_export(char const *name, char const *path)
  {
    sample_ref s = sample_get(name);
    int const n = sample_length(s);
    std::ofstream f(path);
    if(!f) { err = std::string("can't write ") + path; return false; }
    char buf[32];
    for(int i = 0; i < n; ++i)
    {
      std::snprintf(buf, sizeof buf, "%af,%s", double((*s)[i]), (i % 8 == 7) ? "\n" : " ");
      f << buf;
    }
    return bool(f);
  }

  bool sample_tone(char const *name, double hz, double seconds, double sr)
  {
    int const n = std::max(1, int(seconds * sr));
    std::vector<float> v(n);
    for(int i = 0; i < n; ++i) v[i] = float(0.5 * std::sin(2.0 * M_PI * hz * i / sr));
    sample_put(name, std::move(v));
    return true;
  }

  bool sample_load_wav(char const *name, char const *path, double target_sr)
  {
    std::ifstream f(path, std::ios::binary);
    if(!f) { err = std::string("can't open ") + path; return false; }
    std::vector<unsigned char> b((std::istreambuf_iterator<char>(f)), {});
    if(b.size() < 12 || std::memcmp(b.data(), "RIFF", 4) || std::memcmp(b.data() + 8, "WAVE", 4))
    {
      err = std::string(path) + ": not a RIFF/WAVE file";
      return false;
    }
    int fmt = 0, channels = 0, bits = 0;
    double sr = 0;
    unsigned char const *data = nullptr;
    size_t data_len = 0;
    for(size_t pos = 12; pos + 8 <= b.size();)
    {
      auto const len = read_le<uint32_t>(&b[pos + 4]);
      unsigned char const *body = &b[pos + 8];
      size_t const avail = std::min<size_t>(len, b.size() - pos - 8);
      if(!std::memcmp(&b[pos], "fmt ", 4) && avail >= 16)
      {
        fmt = read_le<uint16_t>(body);
        channels = read_le<uint16_t>(body + 2);
        sr = read_le<uint32_t>(body + 4);
        bits = read_le<uint16_t>(body + 14);
        if(fmt == 0xFFFE && avail >= 26) fmt = read_le<uint16_t>(body + 24); // extensible
      }
      else if(!std::memcmp(&b[pos], "data", 4))
      {
        data = body;
        data_len = avail;
      }
      pos += 8 + len + (len & 1);
    }
    bool const ok_fmt = (fmt == 1 && (bits == 16 || bits == 24 || bits == 32)) || (fmt == 3 && bits == 32);
    if(!data || !ok_fmt || channels < 1 || sr <= 0)
    {
      err = std::string(path) + ": need PCM 16/24/32-bit or float32 WAV (fmt " + std::to_string(fmt)
            + ", " + std::to_string(bits) + " bits)";
      return false;
    }
    int const bps = bits / 8;
    size_t const frames = data_len / (size_t(bps) * channels);
    std::vector<float> mono(frames);
    for(size_t i = 0; i < frames; ++i)
    {
      double sum = 0;
      for(int c = 0; c < channels; ++c)
      {
        unsigned char const *p = data + (i * channels + c) * bps;
        double x = 0;
        if(fmt == 3) x = read_le<float>(p);
        else if(bits == 16) x = read_le<int16_t>(p) / 32768.0;
        else if(bits == 24) x = int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) / 2147483648.0;
        else x = read_le<int32_t>(p) / 2147483648.0;
        sum += x;
      }
      mono[i] = float(sum / channels);
    }
    // Resample to the engine rate so speed 1 plays at original pitch.
    if(target_sr > 0) mono = resample(std::move(mono), sr, target_sr);
    sample_put(name, std::move(mono));
    return true;
  }

  bool sample_save_wav(char const *name, char const *path, double sr)
  {
    sample_ref s = sample_get(name);
    int const n = sample_length(s);
    std::ofstream f(path, std::ios::binary);
    if(!f) { err = std::string("can't write ") + path; return false; }
    auto u32 = [&](uint32_t x) { f.write(reinterpret_cast<char const *>(&x), 4); };
    auto u16 = [&](uint16_t x) { f.write(reinterpret_cast<char const *>(&x), 2); };
    f.write("RIFF", 4); u32(36 + 2 * n); f.write("WAVE", 4);
    f.write("fmt ", 4); u32(16); u16(1); u16(1); u32(uint32_t(sr)); u32(uint32_t(sr) * 2); u16(2); u16(16);
    f.write("data", 4); u32(2 * n);
    for(int i = 0; i < n; ++i)
      u16(uint16_t(int16_t(std::clamp((*s)[i], -1.0f, 1.0f) * 32767.0f)));
    return bool(f);
  }
}
