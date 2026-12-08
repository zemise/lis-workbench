#include "update_manifest.h"
#include "update_updater.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
    if (argc == 1 && std::filesystem::exists("restart-fixture")) {
        std::ofstream started("restarted.txt");
        started << "started\n";
        return started ? 0 : 1;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--check-protocol") {
        if (GetEnvironmentVariableW(L"LIS_TEST_SLOW_UPDATER_PROBE", nullptr, 0)) Sleep(15000);
        return 1;
    }
    if (argc == 4 && std::wstring_view(argv[1]) == L"timeout") {
        SetEnvironmentVariableW(L"LIS_TEST_SLOW_UPDATER_PROBE", L"1");
        const auto probe = lis_update::probe_updater(argv[2], argv[3], 100);
        return !probe.ready && !probe.can_repair && probe.diagnostic.find("probe_timeout") == 0 ? 0 : 1;
    }
    if (argc != 6) return 2;

    const std::wstring app_dir = argv[1];
    const std::wstring package = argv[2];
    const std::wstring hash = argv[3];
    const std::wstring diagnostic = argv[4];
    const std::atomic<bool> cancelled{std::wstring_view(argv[5]) == L"cancelled"};
    lis_update::UpdateManifest manifest;
    manifest.package.size = std::filesystem::file_size(std::filesystem::path(package));
    manifest.package.sha256.assign(hash.begin(), hash.end());
    const auto check = lis_update::prepare_lis_updater(app_dir, package, manifest, cancelled);
    const std::string expected(diagnostic.begin(), diagnostic.end());
    const bool recovered = expected == "repair_succeeded";
    if (check.ready == recovered && check.diagnostic.find(expected) != std::string::npos) return 0;
    std::cerr << check.diagnostic << '\n';
    return 1;
}
