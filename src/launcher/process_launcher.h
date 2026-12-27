#pragma once

#include "common/pe_utils.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gmml {

struct LaunchResult {
    bool        ok = false;
    uint32_t    pid = 0;
    PeArch      arch = PeArch::Unknown;
    std::string error;
};

// Launch target GameMaker executable suspended and inject matching gmml_core_{x86,x64}.dll.
LaunchResult launch_and_inject_game(const std::wstring& exe_path,
                                    const std::wstring& bin_dir,
                                    const std::wstring& mods_dir,
                                    const std::wstring& data_dir,
                                    const std::vector<std::string>& enabled_mods,
                                    const std::wstring& extra_args = L"");

} // namespace gmml
