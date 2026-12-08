#include "update_updater.h"

#include "update_manifest.h"
#include "update_package.h"
#include "update_source.h"

#include <windows.h>
#include <objbase.h>

#include <filesystem>
#include <sstream>
#include <utility>

namespace lis_update {
namespace {

struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

UpdaterCheck failure(bool can_repair, std::string error, std::string diagnostic) {
    return {false, can_repair, std::move(error), std::move(diagnostic)};
}

UpdaterCheck launch_failure(DWORD code) {
    const std::string details = "create_process win32=" + std::to_string(code);
    switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return failure(true, "未找到 Updater.exe。请用完整安装包覆盖升级。", details);
    case ERROR_BAD_EXE_FORMAT:
    case ERROR_EXE_MACHINE_TYPE_MISMATCH:
        return failure(true, "Windows 无法加载 Updater.exe，文件可能损坏或与系统不兼容。请用完整安装包覆盖升级。", details);
    case ERROR_ELEVATION_REQUIRED:
        return failure(true, "Windows 要求提升权限才能启动本机 Updater.exe（错误 740）。请用完整安装包覆盖升级。", details);
    case ERROR_ACCESS_DENIED:
    case ERROR_ACCESS_DISABLED_BY_POLICY:
    case ERROR_VIRUS_INFECTED:
    case ERROR_VIRUS_DELETED:
        return failure(false, "Windows 拒绝启动 Updater.exe。请核对安装目录权限或终端安全软件记录。", details);
    default:
        return failure(false, "无法启动 Updater.exe（Windows 错误 " + std::to_string(code) + "）。", details);
    }
}

UpdaterCheck process_exit(DWORD code) {
    if (code == kUpdaterProtocolAccepted) return {true, false, {}, {}};

    std::ostringstream hex;
    hex << "0x" << std::hex << code;
    const std::string details = "probe_exit code=" + hex.str();
    switch (code) {
    case 1: // A legacy updater rejects the read-only protocol command.
        return failure(true, "本机更新器不支持当前协议。请用完整安装包覆盖升级。", details);
    case 0xc0000135: // STATUS_DLL_NOT_FOUND
    case 0xc0000139: // STATUS_ENTRYPOINT_NOT_FOUND
    case 0xc000007b: // STATUS_INVALID_IMAGE_FORMAT
    case 0xc0000142: // STATUS_DLL_INIT_FAILED
        return failure(true, "Updater.exe 的依赖缺失、版本不匹配或初始化失败（" + hex.str() +
                             "）。请用完整安装包覆盖升级。", details);
    default:
        return failure(false, "Updater.exe 探测进程异常退出（" + hex.str() + "）。", details);
    }
}

}

UpdaterCheck probe_updater(const std::wstring& app_dir, const std::wstring& path, unsigned timeout_ms) {
    const std::string version(kUpdaterProtocolVersion);
    std::wstring command = L"\"" + path + L"\" --check-protocol " +
        std::wstring(version.begin(), version.end());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, app_dir.c_str(), &startup, &process)) {
        return launch_failure(GetLastError());
    }
    const Handle thread{process.hThread};
    const Handle child{process.hProcess};
    const DWORD waited = WaitForSingleObject(child.value, timeout_ms);
    if (waited == WAIT_TIMEOUT) {
        if (TerminateProcess(child.value, 1)) WaitForSingleObject(child.value, 1000);
        return failure(false, "Updater.exe 响应超时。请稍后重试，或核对终端安全软件记录。",
                       "probe_timeout ms=" + std::to_string(timeout_ms));
    }
    if (waited != WAIT_OBJECT_0) {
        return failure(false, "无法等待 Updater.exe 完成检查。",
                       "probe_wait win32=" + std::to_string(GetLastError()));
    }
    DWORD code = 0;
    if (!GetExitCodeProcess(child.value, &code)) {
        return failure(false, "无法读取 Updater.exe 检查结果。",
                       "probe_exit_query win32=" + std::to_string(GetLastError()));
    }
    return process_exit(code);
}

UpdaterCheck prepare_lis_updater(const std::wstring& app_dir, const std::wstring& package_path,
                                const UpdateManifest& manifest, const std::atomic<bool>& cancelled) {
    const auto updater = join_update_path(app_dir, kUpdaterExeName);
    auto installed = probe_updater(app_dir, updater);
    if (!installed.can_repair || cancelled.load()) return installed;

    const auto repair_failed = [&](const std::string& detail) {
        return failure(false, "无法从本次 LIS 更新包修复 Updater.exe。" + installed.error,
                       installed.diagnostic + " repair_failed " + detail);
    };
    // Deny writes and deletion through verification and extraction.
    const Handle package{CreateFileW(package_path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (package.value == INVALID_HANDLE_VALUE) {
        return repair_failed("open_zip win32=" + std::to_string(GetLastError()));
    }
    std::string error;
    if (!verify_update_package(package_path, manifest, error)) {
        return repair_failed("verify_zip: " + error);
    }

    // Stage on the installation volume so activation is a single rename.
    GUID guid{};
    wchar_t name[40]{};
    const auto hr = CoCreateGuid(&guid);
    if (FAILED(hr) || !StringFromGUID2(guid, name, 40)) {
        return repair_failed("create staging identity");
    }
    const auto directory = join_update_path(app_dir, name);
    if (!extract_update_updater(package_path, directory, error)) {
        return repair_failed("extract_updater: " + error);
    }
    struct Staging {
        const std::wstring& path;
        ~Staging() {
            // Windows may briefly keep the probed image mapped after process exit.
            for (int attempt = 0; attempt < 20; ++attempt) {
                std::error_code error;
                std::filesystem::remove_all(std::filesystem::path(path), error);
                if (!error) return;
                Sleep(100);
            }
        }
    } staging{directory};

    const auto replacement = join_update_path(directory, kUpdaterExeName);
    if (cancelled.load()) return installed;
    const auto candidate = probe_updater(app_dir, replacement);
    if (!candidate.ready) return repair_failed("candidate " + candidate.diagnostic);
    if (cancelled.load()) return installed;
    if (!MoveFileExW(replacement.c_str(), updater.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return repair_failed("activate_updater win32=" + std::to_string(GetLastError()));
    }
    return {true, false, {}, installed.diagnostic + " repair_succeeded"};
}

}
