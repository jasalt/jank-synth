// The patch registry, built into target/libjanksynth.so (scripts/env.sh) so
// the AOT binary and its runtime JIT share one instance.
#include "jank_synth/patch.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

namespace jsynth
{
  namespace
  {
    std::mutex registry_mutex;
    std::unordered_map<std::string, factory> &registry()
    {
      static std::unordered_map<std::string, factory> r;
      return r;
    }
  }

  bool register_patch(char const *name, factory f)
  {
    std::lock_guard<std::mutex> l{ registry_mutex };
    registry()[name] = f;
    return true;
  }

  bool has_patch(char const *name)
  {
    std::lock_guard<std::mutex> l{ registry_mutex };
    return registry().count(name) > 0;
  }

  patch *make_patch(char const *name)
  {
    std::lock_guard<std::mutex> l{ registry_mutex };
    auto it = registry().find(name);
    return it == registry().end() ? nullptr : it->second();
  }
}
