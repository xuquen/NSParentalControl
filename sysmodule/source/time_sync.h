/*
 * NS Parental Control — network clock anchoring (anti time-tamper)
 *
 * Scheme ported from NX-Pctl-Manager (source/clock_ops.{c,h}, GPLv3):
 * the Nintendo Switch exposes three clocks. The UserSystemClock is the one
 * a child can freely change in System Settings; the NetworkSystemClock can
 * only be set through privileged `time:s` calls (normally NTP sync), so a
 * child cannot tamper with it. Anchoring every rule decision (daily limits,
 * schedules, homework date) to the NetworkSystemClock therefore makes
 * changing the date in System Settings useless.
 *
 * This module:
 *  - opens `time:s` (via libnx's TimeServiceType_System, same trick as
 *    NX-Pctl-Manager / QuickNTP) so we may write the network clock,
 *  - reads the network clock with a local fallback for offline consoles,
 *  - seeds the network clock from the trusted control server timestamp.
 *
 * Copyright (C) 2025 Tristan Israël — GPLv3-or-later.
 */
#pragma once

#include <switch.h>

namespace alefbet::pctrl::time_sync {

    /*! @brief True when the NetworkSystemClock carries a valid time.
     *
     *  A console that never reached Nintendo's time servers has an invalid
     *  network clock — NX-Pctl-Manager issue #2. Until it is seeded (by us or
     *  by a successful NTP sync) callers must fall back to the local clock.
     */
    bool networkClockValid();

    /*! @brief Current wall time, preferring the tamper-proof network clock.
     *
     *  @return Unix timestamp (seconds). Network clock when valid, otherwise
     *  the LocalSystemClock (steady, derived from the RTC — not the clock the
     *  child edits in Settings).
     */
    u64 trustedNow();

    /*! @brief Unix timestamp from the UserSystemClock (the tamperable one). */
    u64 userClockNow();

    /*! @brief Writes the NetworkSystemClock (requires time:s; CFW).
     *
     *  Port of NX-Pctl-Manager clock_seed_network_from_user, but seeded from
     *  the control server's timestamp instead of the user clock, so even a
     *  previously-tampered user clock cannot poison us.
     *
     *  @param timestamp Unix timestamp (seconds) to store.
     *  @return Result of timeSetCurrentTime.
     */
    ::Result seedNetworkClock(u64 timestamp);

    /*! @brief Deviation between the user clock and the trusted clock, minutes. */
    s64 userClockDeviationMinutes();

}
