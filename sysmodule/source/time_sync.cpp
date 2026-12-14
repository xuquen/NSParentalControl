/*
 * NS Parental Control — network clock anchoring (see time_sync.h).
 * Clock scheme ported from NX-Pctl-Manager (clock_ops.{c,h}, GPLv3).
 *
 * Copyright (C) 2025 Tristan Israël — GPLv3-or-later.
 */
#include "time_sync.h"
#include "logger.h"

// Open time:s instead of time:u at libnx startup, so timeSetCurrentTime on the
// network clock is allowed (same approach as NX-Pctl-Manager and QuickNTP).
TimeServiceType __nx_time_service_type = TimeServiceType_System;

using namespace alefbet::pctrl::logger;

namespace alefbet::pctrl::time_sync {

    namespace {
        bool g_timeReady = false;

        void ensureTime() {
            if(g_timeReady) return;
            if(R_SUCCEEDED(timeInitialize())) g_timeReady = true;
        }

        bool clockTime(TimeType type, u64& out) {
            ensureTime();
            if(!g_timeReady) return false;
            return R_SUCCEEDED(timeGetCurrentTime(type, &out));
        }
    }

    bool networkClockValid() {
        u64 ts = 0;
        return clockTime(TimeType_NetworkSystemClock, ts);
    }

    u64 trustedNow() {
        u64 ts = 0;
        if(clockTime(TimeType_NetworkSystemClock, ts)) return ts;
        if(clockTime(TimeType_LocalSystemClock, ts)) return ts;
        return 0;
    }

    u64 userClockNow() {
        u64 ts = 0;
        if(clockTime(TimeType_UserSystemClock, ts)) return ts;
        return 0;
    }

    ::Result seedNetworkClock(u64 timestamp) {
        ensureTime();
        if(!g_timeReady) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
        const auto rc = timeSetCurrentTime(TimeType_NetworkSystemClock, timestamp);
        if(R_SUCCEEDED(rc)) {
            logInfo("[TimeSync] NetworkSystemClock seeded from server (%llu)\n",
                    static_cast<unsigned long long>(timestamp));
        } else {
            logError("[TimeSync] Could not seed NetworkSystemClock (err %x)\n", rc);
        }
        return rc;
    }

    s64 userClockDeviationMinutes() {
        const u64 trusted = trustedNow();
        const u64 user = userClockNow();
        if(trusted == 0 || user == 0) return 0;
        const s64 diff = static_cast<s64>(user) - static_cast<s64>(trusted);
        return diff / 60;
    }

}
