#pragma once

#include <atomic>
#include <string>

namespace lis_update {

struct UpdateManifest;
inline constexpr wchar_t kUpdaterExeName[] = L"Updater.exe";
inline constexpr unsigned kUpdaterProtocolAccepted = 0x4c4953;

struct UpdaterCheck {
    bool ready = false;
    bool can_repair = false;
    std::string error;
    std::string diagnostic;
};

UpdaterCheck probe_updater(const std::wstring& app_dir, const std::wstring& path,
                           unsigned timeout_ms = 10000);
UpdaterCheck prepare_lis_updater(const std::wstring& app_dir, const std::wstring& package_path,
                                const UpdateManifest& manifest, const std::atomic<bool>& cancelled);

}
