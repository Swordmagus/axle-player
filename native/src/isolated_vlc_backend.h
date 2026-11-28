#pragma once
#include "backend.h"
#include <cstdint>

namespace media {
// A separate opt-in route. The ordinary makeVlc factory and adapter are unchanged.
std::unique_ptr<Backend> makeIsolatedVlc(const std::filesystem::path& runtime,
    const std::filesystem::path& workerExecutable);

enum class WorkerRetirement { useShutdown, pending, overdue };
// Signal an isolated worker to close and observe its existing transport thread.
// useShutdown means ordinary shutdown can finalize it, or this is another backend.
WorkerRetirement retireIsolatedVlc(Backend&) noexcept;

struct IsolatedVlcAcknowledgement {
    std::uint64_t request{};
    std::uint32_t command{};
    std::int32_t result{};
};
struct IsolatedVlcUnknownOperation {
    std::uint64_t request{};
    std::uint32_t command{};
    bool acknowledged{}, workerExited{};
    std::int32_t result{}; // Meaningful only when acknowledged is true.
};
struct IsolatedVlcDiagnostics {
    DWORD processId{}, processExitCode{};
    bool connected{}, closing{}, exitConfirmed{}, forcedTermination{};
    std::uint64_t submitted{}, dispatched{}, acknowledged{}, rejected{}, protocolRejected{}, operationTimeouts{};
    std::uint64_t notificationAttempts{}, notificationsDelivered{}, uiWakeups{};
    std::uint64_t sessionA{}, sessionB{};
    std::size_t queued{}, outstanding{};
    // Ordinary void acknowledgements mean the unchanged adapter was invoked.
    // Boolean operations preserve its actual return; timing preserves Outcome.
    std::vector<IsolatedVlcAcknowledgement> recentAcknowledgements;
    // Timeout is not cancellation. An unresolved operation blocks another
    // request of that optional command until its actual ack or worker exit.
    std::vector<IsolatedVlcUnknownOperation> outcomeUnknown;
};
// No native query or IPC is performed by this read-only diagnostic accessor.
bool isolatedVlcDiagnostics(const Backend&, IsolatedVlcDiagnostics&);
}
