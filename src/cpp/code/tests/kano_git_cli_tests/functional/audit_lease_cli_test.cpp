#include "functional_test_support.hpp"
#include "operation_audit.hpp"

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <format>
#include <fstream>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace kano::git::tests::functional {
namespace {

auto RepositoryDigest(const std::filesystem::path& common) -> std::string {
#if defined(_WIN32)
    const auto dir = CreateFileW(common.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    REQUIRE(dir != INVALID_HANDLE_VALUE);
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(dir, &info) != 0;
    CloseHandle(dir);
    REQUIRE(ok);
    const auto index = (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow;
    const auto key = std::format("win-{:08x}-{:016x}", info.dwVolumeSerialNumber, index);
#else
    struct stat info{};
    REQUIRE(::stat(common.c_str(), &info) == 0);
    const auto key = std::format("posix-{:x}-{:x}", static_cast<std::uintmax_t>(info.st_dev),
                                 static_cast<std::uintmax_t>(info.st_ino));
#endif
    return audit::Sha256Hex("kog.repositoryIdentity.v1\n" + key);
}

} // namespace

TEST_CASE("audit lease recovery requires exclusive ownership and exact reviewed metadata",
          "[functional][audit][lease][KOA-BUG-0218]") {
    using namespace commands;
    using Json = nlohmann::json;
    const auto sandbox = CreateSandboxWorkspace("audit-lease");
    const auto& root = sandbox.root;
    REQUIRE(RunGit({"init"}, root).exitCode == 0);
    const auto common = root / ".git";
    const auto path = common / "kog" / "repository-execution-leases" / "lease.lock";
    REQUIRE(std::filesystem::create_directories(path.parent_path()));
    const Json owner = {
        {"schemaName", "kog.repositoryExecutionLease"}, {"schemaVersion", 1},
        {"repositoryIdentitySha256", RepositoryDigest(common)},
        {"ownerInstanceId", "owner-" + std::string(40, 'a')}, {"runId", "lost-run"},
        {"workOrderId", ""}, {"attempt", 1}, {"state", "held"},
        {"acquiredAtUtc", "2026-12-01T00:00:00Z"}, {"updatedAtUtc", "2026-12-01T00:00:00Z"},
        {"recoveryState", "none"}, {"priorOwnerSha256", nullptr},
    };
    const auto original = owner.dump() + '\n';
    const auto digest = audit::Sha256Hex(original);
    std::ofstream(path, std::ios::binary) << original;
    const auto inspect = RunKog({"audit", "lease", "inspect", "--json"}, root);
    INFO(inspect.stdoutText);
    REQUIRE(inspect.exitCode == 0);
    REQUIRE(Json::parse(inspect.stdoutText).at("evidence").at(0).at("metadataSha256") == digest);
    auto recover = [&](const std::string& expected) {
        return RunKog({"audit", "lease", "recover", "--json", "--confirm",
                       "--expected-metadata-sha256", expected}, root);
    };
    REQUIRE(RunKog({"audit", "lease", "recover", "--json",
                    "--expected-metadata-sha256", digest}, root).exitCode != 0);
    auto mismatch = recover(std::string(64, '0'));
    REQUIRE(mismatch.exitCode != 0);
    REQUIRE(Json::parse(mismatch.stdoutText).at("outcomeCode") == "lease-recovery-mismatch");

#if defined(_WIN32)
    const auto live = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    OVERLAPPED offset{};
    offset.Offset = 1U << 20;
    REQUIRE(LockFileEx(live, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                       0, 1, 0, &offset));
    const auto blocked = recover(digest);
    CloseHandle(live);
#else
    const int live = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    REQUIRE(::flock(live, LOCK_EX | LOCK_NB) == 0);
    const auto blocked = recover(digest);
    ::close(live);
#endif
    REQUIRE(blocked.exitCode != 0);
    REQUIRE(Json::parse(blocked.stdoutText).at("outcomeCode") == "lease-contended");
    std::string error;
    REQUIRE(ReadBoundedAuditInput(path, 16384, &error) == original);
    const auto recovered = recover(digest);
    INFO(recovered.stdoutText);
    INFO(recovered.stderrText);
    REQUIRE(recovered.exitCode == 0);
    const auto result = Json::parse(recovered.stdoutText);
    REQUIRE(result.at("outcomeCode") == "lease-recovered");
    const auto bytes = ReadBoundedAuditInput(path, 16384, &error);
    REQUIRE(bytes);
    const auto settled = Json::parse(*bytes);
    REQUIRE(settled.at("state") == "released");
    REQUIRE(settled.at("priorOwnerSha256") == digest);
    REQUIRE(settled.at("runId") == result.at("runId"));
    REQUIRE(recover(audit::Sha256Hex(*bytes)).exitCode != 0);
    REQUIRE(ReadBoundedAuditInput(path, 16384, &error) == bytes);

    OperationAuditSpec spec;
    spec.workspaceRoot = root;
    spec.route = "audit.lease.recover";
    spec.inputKind = "operation-descriptor";
    spec.frozenFileName = "frozen-operation.json";
    spec.correlation.runId = result.at("runId").get<std::string>();
    const auto options = Json{{"confirm", true}, {"expectedMetadataSha256", digest}}.dump();
    spec.planId = "lease-recovery-" + audit::Sha256Hex(options).substr(0, 40);
    const auto descriptor = BuildOperationDescriptor(spec.route, options, spec.correlation, &error);
    REQUIRE(descriptor);
    spec.sourceBytes = spec.frozenBytes = *descriptor;
    spec.inputIdentity = "operation-" + audit::Sha256Hex(*descriptor);
    bool valid = false;
    const auto proof = VerifyOperationAuditJson(spec, spec.correlation.runId, 1, &valid, &error);
    INFO(error);
    REQUIRE(proof);
    REQUIRE(valid);
    REQUIRE(Json::parse(*proof).at("terminalOutcome").at("status") == "succeeded");
    RemoveSandboxWorkspace(sandbox);
}

} // namespace kano::git::tests::functional
