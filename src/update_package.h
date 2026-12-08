#pragma once
#include <cstdint>
#include <string>
namespace lis_update {
struct UpdateZipInfo {
    std::uint64_t files = 0;
    std::uint64_t expanded_bytes = 0;
};
bool validate_update_zip(const std::wstring& path, UpdateZipInfo& info, std::string& error);
// The output directory must not exist. Partial output is removed on failure.
bool extract_update_zip(const std::wstring& path, const std::wstring& target, std::string& error);
bool extract_update_updater(const std::wstring& path, const std::wstring& target, std::string& error);
std::string serialize_update_manifest(const struct UpdateManifest& manifest);
}
