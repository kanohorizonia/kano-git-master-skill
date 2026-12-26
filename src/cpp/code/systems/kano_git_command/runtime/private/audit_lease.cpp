#include "audit_lease.hpp"

#include "operation_audit.hpp"
#include "runtime_path_layout.hpp"
#include "shell_executor.hpp"

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace kano::git::commands {
namespace {

using Json = nlohmann::json;
using namespace std::chrono_literals;
constexpr std::size_t kMetadataLimit = 16 * 1024;

auto UtcNow() -> std::string {
    return std::format("{:%FT%TZ}", std::chrono::floor<std::chrono::seconds>(
        std::chrono::system_clock::now()));
}

auto IsHex(std::string_view value, std::size_t size) -> bool {
    return value.size() == size &&
        value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// Open only an existing lease in the common Git directory. Keep the same
// native file open across digest comparison, metadata flush and finalization.
class LeaseFile {
public:
    LeaseFile() = default;
    LeaseFile(const LeaseFile&) = delete;
    auto operator=(const LeaseFile&) -> LeaseFile& = delete;
    ~LeaseFile() {
#if defined(_WIN32)
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        for (auto dir : directories)
            if (dir != INVALID_HANDLE_VALUE) CloseHandle(dir);
#else
        if (file >= 0) ::close(file);
        if (directory >= 0) ::close(directory);
#endif
    }

    auto Open(const std::filesystem::path& common, bool writable) -> bool {
        std::string identity;
#if defined(_WIN32)
        auto path = common;
        for (std::size_t i = 0; i < directories.size(); ++i) {
            if (i == 1) path /= "kog";
            if (i == 2) path /= "repository-execution-leases";
            directories[i] = CreateFileW(runtime_path::NativeIoPath(path).c_str(),
                FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(directories[i], &info) ||
                !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
            if (i == 0) {
                const auto index = (std::uint64_t{info.nFileIndexHigh} << 32) | info.nFileIndexLow;
                identity = std::format("win-{:08x}-{:016x}", info.dwVolumeSerialNumber, index);
            }
        }
        file = CreateFileW(runtime_path::NativeIoPath(path / "lease.lock").c_str(),
            GENERIC_READ | (writable ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, nullptr);
#else
        constexpr int flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
        directory = ::open(common.c_str(), flags);
        struct stat info{};
        if (directory < 0 || ::fstat(directory, &info) != 0) return false;
        identity = std::format("posix-{:x}-{:x}", static_cast<std::uintmax_t>(info.st_dev),
                               static_cast<std::uintmax_t>(info.st_ino));
        for (const auto* name : {"kog", "repository-execution-leases"}) {
            const int child = ::openat(directory, name, flags);
            if (child < 0) return false;
            ::close(directory);
            directory = child;
        }
        file = ::openat(directory, "lease.lock", (writable ? O_RDWR : O_RDONLY) |
                        O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
#endif
        repository = audit::Sha256Hex("kog.repositoryIdentity.v1\n" + identity);
        return Regular();
    }

    auto Lock(int timeoutMs) -> std::string {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
#if defined(_WIN32)
            OVERLAPPED position{};
            position.Offset = 1U << 20; // v1 ownership byte, outside the metadata
            if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY,
                           0, 1, 0, &position)) return {};
            if (GetLastError() != ERROR_LOCK_VIOLATION) return "lease-ownership-unavailable";
#else
            if (::flock(file, LOCK_EX | LOCK_NB) == 0) return {};
            if (errno != EAGAIN && errno != EWOULDBLOCK) return "lease-ownership-unavailable";
#endif
            if (!timeoutMs) return "lease-contended";
            if (std::chrono::steady_clock::now() >= end) return "lease-timed-out";
            std::this_thread::sleep_for(10ms);
        }
    }

    auto Read() const -> std::string {
        std::string bytes(kMetadataLimit + 1, '\0');
#if defined(_WIN32)
        DWORD count = 0;
        if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) ||
            !ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr))
            return {};
#else
        const auto count = ::pread(file, bytes.data(), bytes.size(), 0);
        if (count < 0) return {};
#endif
        if (!count || static_cast<std::size_t>(count) > kMetadataLimit) return {};
        bytes.resize(static_cast<std::size_t>(count));
        return bytes;
    }

    auto Replace(std::string_view reviewed, const std::string& bytes) const -> bool {
        if (bytes.size() > kMetadataLimit || !Regular() || Read() != reviewed) return false;
#if defined(_WIN32)
        DWORD count = 0;
        if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) ||
            !WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
            count != bytes.size() || !SetEndOfFile(file) || !FlushFileBuffers(file)) return false;
#else
        if (::pwrite(file, bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size()) ||
            ::ftruncate(file, static_cast<off_t>(bytes.size())) != 0 || ::fsync(file) != 0)
            return false;
#endif
        return Regular() && Read() == bytes;
    }

    std::string repository;

private:
    auto Regular() const -> bool {
#if defined(_WIN32)
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
            info.nNumberOfLinks == 1 &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
#else
        struct stat info{}, named{};
        return ::fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_nlink == 1 &&
            ::fstatat(directory, "lease.lock", &named, AT_SYMLINK_NOFOLLOW) == 0 &&
            info.st_dev == named.st_dev && info.st_ino == named.st_ino;
#endif
    }
#if defined(_WIN32)
    HANDLE file = INVALID_HANDLE_VALUE;
    std::array<HANDLE, 3> directories{INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
#else
    int file = -1;
    int directory = -1;
#endif
};

auto ValidMetadata(const Json& doc, const std::string& repository) -> bool {
    if (!doc.is_object() || doc.size() != 12) return false;
    const auto utc = [](const std::string& value) {
        if (value.size() != 20) return false;
        for (std::size_t i = 0; i < value.size(); ++i) {
            const char expected = "0000-00-00T00:00:00Z"[i];
            if (expected == '0' ? (value[i] < '0' || value[i] > '9') : value[i] != expected)
                return false;
        }
        return true;
    };
    try {
        const auto& owner = doc.at("ownerInstanceId").get_ref<const std::string&>();
        const auto& work = doc.at("workOrderId").get_ref<const std::string&>();
        const auto& prior = doc.at("priorOwnerSha256");
        const auto& attempt = doc.at("attempt");
        return doc.at("schemaName") == "kog.repositoryExecutionLease" &&
            doc.at("schemaVersion").is_number_unsigned() && doc.at("schemaVersion") == 1 &&
            doc.at("repositoryIdentitySha256") == repository &&
            owner.starts_with("owner-") && IsHex(std::string_view(owner).substr(6), 40) &&
            audit::IsStableAuditId(doc.at("runId").get_ref<const std::string&>()) &&
            (work.empty() || audit::IsStableAuditId(work)) &&
            attempt.is_number_unsigned() && attempt > 0 && attempt <= UINT32_MAX &&
            utc(doc.at("acquiredAtUtc").get_ref<const std::string&>()) &&
            utc(doc.at("updatedAtUtc").get_ref<const std::string&>()) &&
            (doc.at("state") == "held" || doc.at("state") == "release-prepared" ||
             doc.at("state") == "released") &&
            (doc.at("recoveryState") == "none" || doc.at("recoveryState") == "reviewed") &&
            (prior.is_null() || IsHex(prior.get_ref<const std::string&>(), 64));
    } catch (const Json::exception&) {
        return false;
    }
}

struct Request {
    bool confirm = false;
    bool json = false;
    int timeoutMs = 0;
    std::string digest;
    std::string correlationFile;
};

auto Reserve(const Request& request, const std::filesystem::path& repo)
    -> std::unique_ptr<OperationAuditContext> {
    if (!request.confirm || !IsHex(request.digest, 64)) return nullptr;
    OperationAuditSpec spec;
    std::string error;
    if (!request.correlationFile.empty()) {
        const auto input = ReadBoundedAuditInput(request.correlationFile, 64 * 1024, &error);
        if (!input) return nullptr;
        const auto parsed = ParseOperationCorrelationEnvelope(*input, &error);
        if (!parsed) return nullptr;
        spec.correlation = *parsed;
    }
    const auto options = Json{{"expectedMetadataSha256", request.digest},
                              {"confirm", request.confirm}}.dump();
    const auto hash = audit::Sha256Hex(options);
    spec.planId = "lease-recovery-" + hash.substr(0, 40);
    spec.correlation = ResolveStandaloneCorrelation(spec.correlation, spec.planId, hash);
    spec.route = kLeaseRecoveryRoute;
    const auto descriptor = BuildOperationDescriptor(spec.route, options, spec.correlation, &error);
    if (!descriptor) return nullptr;
    spec.inputKind = "operation-descriptor";
    spec.workspaceRoot = repo;
    spec.inputIdentity = "operation-" + audit::Sha256Hex(*descriptor);
    spec.frozenFileName = "frozen-operation.json";
    spec.frozenBytes = spec.sourceBytes = *descriptor;
    return OperationAuditContext::Reserve(std::move(spec), &error);
}

auto ProcessLease(LeaseFile& file, const Request& request, const std::filesystem::path& repo,
                  OperationAuditContext* context, Json& evidence) -> std::string {
    const auto git = shell::ExecuteCommand("git", {"rev-parse", "--path-format=absolute",
        "--git-common-dir"}, shell::ExecMode::Capture, repo, {}, 5000, {32768, 4096});
    auto common = git.stdoutStr;
    while (!common.empty() && (common.back() == '\r' || common.back() == '\n'))
        common.pop_back();
    if (git.exitCode != 0 || git.stdoutTruncated || !std::filesystem::path(common).is_absolute() ||
        !file.Open(common, context != nullptr)) return "lease-unsafe-identity";
    if (context) {
        auto failure = file.Lock(request.timeoutMs);
        if (!failure.empty()) return failure;
    }
    const auto bytes = file.Read();
    if (bytes.empty() || bytes != file.Read()) return "lease-unknown-owner";
    const auto digest = audit::Sha256Hex(bytes);
    if (context && request.digest != digest) return "lease-recovery-mismatch";
    auto metadata = Json::parse(bytes, nullptr, false);
    // The v1 writer emits canonical JSON with one newline. Reject ambiguity,
    // including duplicate fields, before rewriting the reviewed record.
    if (!ValidMetadata(metadata, file.repository) || metadata.dump() + '\n' != bytes)
        return "lease-unknown-owner";
    evidence.push_back({{"repositoryIdentitySha256", file.repository},
                        {"metadataSha256", digest}, {"ownerInstanceId", metadata.at("ownerInstanceId")}});
    if (metadata.at("state") == "released")
        return context ? "lease-recovery-mismatch" : "lease-released";
    if (!context) return "lease-recovery-required";

    // Recovery only settles the orphan. It grants no right to mutate Git.
    // Keep native exclusion until the receipt has reached its commit point.
    const auto now = UtcNow();
    metadata["ownerInstanceId"] = "owner-" + audit::Sha256Hex(
        context->RunId() + "\n" + digest).substr(0, 40);
    metadata["runId"] = context->RunId();
    metadata["workOrderId"] = context->Correlation().workOrderId;
    metadata["attempt"] = context->Attempt();
    metadata["acquiredAtUtc"] = metadata["updatedAtUtc"] = now;
    metadata["recoveryState"] = "reviewed";
    metadata["priorOwnerSha256"] = digest;
    metadata["state"] = "released";
    const auto settled = metadata.dump() + '\n';
    if (!file.Replace(bytes, settled)) return "lease-write-failure";
    evidence.front()["priorOwnerSha256"] = digest;
    evidence.front()["metadataSha256"] = audit::Sha256Hex(settled);
    evidence.front()["ownerInstanceId"] = metadata.at("ownerInstanceId");
    return "lease-recovered";
}

auto Run(const Request& request, bool recover) -> int {
    shell::ScopedConsoleWriteSuppression quiet;
    const auto repo = std::filesystem::current_path();
    LeaseFile file;
    auto context = recover ? Reserve(request, repo) : nullptr;
    Json result{{"schemaName", "kog.repositoryExecutionLeaseResult"}, {"schemaVersion", 1},
                {"runId", nullptr}, {"attempt", nullptr}, {"evidence", Json::array()}};
    std::string outcome;
    if (context) {
        result["runId"] = context->RunId();
        result["attempt"] = context->Attempt();
        const auto before = context->Capture(repo);
        const auto started = UtcNow();
        outcome = ProcessLease(file, request, repo, context.get(), result["evidence"]);
        const int code = outcome == "lease-recovered" ? 0 : 2;
        std::string error;
        const bool recorded = context->Append("audit.lease.recover." + outcome, repo,
                                              before, started, code, &error);
        if (!context->Finalize(recorded ? code : 2, &error) || !recorded)
            outcome = "lease-write-failure";
    } else {
        outcome = recover ? "lease-recovery-required" :
            ProcessLease(file, request, repo, nullptr, result["evidence"]);
    }
    result["outcomeCode"] = outcome;
    std::cout << result.dump() << '\n';
    return outcome == "lease-recovered" ||
        (!recover && (outcome == "lease-released" || outcome == "lease-recovery-required")) ? 0 : 2;
}

} // namespace

void RegisterAuditLease(CLI::App& InAudit) {
    auto* lease = InAudit.add_subcommand("lease", "Inspect or settle a repository execution lease");
    lease->require_subcommand(1, 1);
    auto* inspect = lease->add_subcommand("inspect", "Read existing ownership metadata");
    auto* recover = lease->add_subcommand("recover", "Settle a reviewed orphan under native exclusion");
    for (auto* sub : {inspect, recover}) {
        auto request = std::make_shared<Request>();
        sub->add_flag("--json", request->json, "Emit JSON")->required();
        if (sub == recover) {
            sub->add_flag("--confirm", request->confirm, "Confirm reviewed recovery")->required();
            sub->add_option("--expected-metadata-sha256", request->digest,
                            "Exact inspected metadata digest")->required();
            sub->add_option("--correlation-file", request->correlationFile, "Correlation envelope");
            sub->add_option("--timeout-ms", request->timeoutMs, "Maximum ownership wait")
                ->check(CLI::Range(0, 30000));
        }
        sub->callback([request, mutate = sub == recover] {
            if (Run(*request, mutate) != 0) std::exit(2);
        });
    }
}

} // namespace kano::git::commands
