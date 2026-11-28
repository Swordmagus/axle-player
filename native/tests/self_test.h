#pragma once
#include <filesystem>
namespace media {
// Runs sequential native integration tests, writes schemaVersion 1 JSON,
// and returns 0 only when every executed check passed. No display settings change.
int runSelfTests(const std::filesystem::path& root, const std::filesystem::path& reportPath);
}
