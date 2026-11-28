#include "../src/timing_commands.h"
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace media::timing;
int main() {
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const* label) {
        std::cout << (condition ? "PASS " : "FAIL ") << label << '\n';
        condition ? ++passed : ++failed;
    };
    std::int32_t parsed = 123;
    check(!parseMilliseconds(L"", parsed) && parsed == 123,
          "SYNC-001-blank-is-not-an-implicit-zero");
    check(!parseMilliseconds(L" \t\r\n", parsed) && parsed == 123,
          "SYNC-002-whitespace-only-is-not-a-request");
    check(parseMilliseconds(L"0", parsed) && parsed == 0,
          "SYNC-003-explicit-zero-is-a-valid-reset-request");
    check(parseMilliseconds(L" \t-150\r\n", parsed) && parsed == -150,
          "SYNC-004-signed-milliseconds-and-surrounding-space");
    check(parseMilliseconds(L"+250", parsed) && parsed == 250,
          "SYNC-005-explicit-positive-milliseconds");
    bool badText = true;
    for (auto text : {L"-", L"+", L"1.5", L"1e3", L"1 2", L"1ms", L"--1"}) {
        badText = badText && !parseMilliseconds(text, parsed);
    }
    check(badText && !parseMilliseconds(std::wstring_view(L"1\0junk", 6), parsed),
          "SYNC-006-partial-decimal-exponent-and-junk-input-never-truncate");
    check(parseMilliseconds(L"-2147483648", parsed) && parsed == std::numeric_limits<std::int32_t>::min(),
          "SYNC-007-minimum-common-api-milliseconds");
    check(parseMilliseconds(L"2147483647", parsed) && parsed == std::numeric_limits<std::int32_t>::max(),
          "SYNC-008-maximum-common-api-milliseconds");
    check(!parseMilliseconds(L"2147483648", parsed) && !parseMilliseconds(L"-2147483649", parsed) &&
          !parseMilliseconds(L"999999999999999999999999999999", parsed),
          "SYNC-009-overflow-is-rejected-before-integer-conversion");

    Context context{false, true, true, true, false, 7};
    unsigned calls{};
    Target target{};
    std::int64_t microseconds{};
    Outcome backend = Outcome::accepted;
    auto apply = [&](Target t, std::int64_t us) {
        ++calls; target = t; microseconds = us; return backend;
    };
    check(dispatch({Target::audio, -150., 7}, context, apply) == Outcome::accepted &&
          calls == 1 && target == Target::audio && microseconds == -150000,
          "SYNC-010-audio-request-reaches-setter-once-with-exact-units");
    check(dispatch({Target::subtitles, 250., 7}, context, apply) == Outcome::accepted &&
          calls == 2 && target == Target::subtitles && microseconds == 250000,
          "SYNC-011-subtitle-target-is-independent");
    dispatch({Target::audio, 500., 7}, context, apply);
    dispatch({Target::audio, 500., 7}, context, apply);
    check(microseconds == 500000 && calls == 4,
          "SYNC-012-repeated-absolute-request-does-not-accumulate");
    const auto before = calls;
    check(dispatch({Target::audio, 1., 6}, context, apply) == Outcome::staleGeneration && calls == before,
          "SYNC-013-old-dialog-cannot-change-replacement-session");
    context.blocked = true;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::unavailable && calls == before,
          "SYNC-014-closing-or-changing-session-is-blocked");
    context.blocked = false; context.restoring = true;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::unavailable && calls == before,
          "SYNC-015-request-is-not-queued-during-engine-restore");
    context.restoring = false; context.steadyPlayback = false;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::unavailable && calls == before,
          "SYNC-016-opening-stopped-ended-or-failed-input-is-unavailable");
    context.steadyPlayback = true; context.hasBackend = false;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::unavailable && calls == before,
          "SYNC-017-idle-request-cannot-initialize-an-engine");
    context.hasBackend = true; context.supported = false;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::unsupported && calls == before,
          "SYNC-018-unsupported-adapter-has-no-setter-call");
    context.supported = true;
    bool invalid = true;
    for (double value : {std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(), 1.25, 2147483648., -2147483649.})
        invalid = invalid && dispatch({Target::audio, value, 7}, context, apply) == Outcome::invalidArgument;
    check(invalid && calls == before, "SYNC-019-invalid-numeric-values-never-reach-backend");
    check(dispatch({static_cast<Target>(99), 1., 7}, context, apply) == Outcome::unknownCommand && calls == before,
          "SYNC-020-invalid-target-does-not-fall-through-to-subtitles");
    dispatch({Target::audio, -2147483648., 7}, context, apply);
    check(microseconds == -2147483648000ll, "SYNC-021-minimum-conversion-does-not-overflow");
    dispatch({Target::subtitles, 2147483647., 7}, context, apply);
    check(microseconds == 2147483647000ll, "SYNC-022-maximum-conversion-does-not-overflow");
    check(validMicroseconds(-2147483648000ll) && validMicroseconds(2147483647000ll) &&
          !validMicroseconds(-2147483648001ll) && !validMicroseconds(2147483648000ll) &&
          !validMicroseconds(1501), "SYNC-023-backend-contract-rejects-truncation-and-overflow");
    backend = Outcome::busy;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::busy,
          "SYNC-024-contention-is-reported-without-fake-success");
    backend = Outcome::submitted;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::submitted,
          "SYNC-025-ipc-delivery-is-distinct-from-setter-acceptance");
    backend = Outcome::failed;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::failed,
          "SYNC-026-native-rejection-is-preserved");
    backend = Outcome::ready;
    check(dispatch({Target::audio, 1., 7}, context, apply) == Outcome::failed,
          "SYNC-027-unexecuted-plan-is-never-reported-as-success");
    std::cout << "SUMMARY " << passed << " passed " << failed << " failed\n";
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
