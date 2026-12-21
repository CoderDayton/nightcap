#ifndef MOCKTAIL_RUNTIME_INCOMPATIBLE_SOFTWARE_H_
#define MOCKTAIL_RUNTIME_INCOMPATIBLE_SOFTWARE_H_

#include <filesystem>
#include <string>

namespace mocktail::runtime {

// Software Nightcap doesn't run beside: one of its processes under
// `proc_root`, or its install folder under `data_home`. Empty when none is.
std::string FindIncompatibleSoftware(const std::filesystem::path& proc_root,
                                     const std::filesystem::path& data_home);

}  // namespace mocktail::runtime

#endif  // MOCKTAIL_RUNTIME_INCOMPATIBLE_SOFTWARE_H_
