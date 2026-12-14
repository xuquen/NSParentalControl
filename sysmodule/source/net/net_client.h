/*
 * NS Parental Control - remote control extension
 * Copyright (C) 2025 Tristan Israël
 * Modifications Copyright (C) 2026 remote-control contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <string>
#include <map>
#include <switch.h>

namespace alefbet::pctrl::net {

    struct RemoteResult {
        bool ok = false;        ///< Operation succeeded (HTTP 2xx and valid payload).
        bool offline = false;   ///< Could not reach the server (network failure / timeout).
        std::string detail;     ///< Human readable detail for the log.
    };

    /*! @brief One-time initialization of the socket services. Safe to call twice. */
    void init();

    /*! @brief Frees the socket services. */
    void exit();

    /*! @brief Returns the device id stored in the settings, creating a random one if missing. */
    std::string ensureDeviceId();

    /*! @brief Computes HMAC-SHA256(key, data) as lowercase hex (empty string on failure). */
    std::string hmacSha256Hex(const std::string& key, const std::string& data);

    /*! @brief Downloads and applies the remote configuration.
     *
     *  Protocol: GET <server>/v1/config?device=<id>&ver=<lastKnownVer>
     *  Answer body is a K=V line protocol ("key=value" per line), HMAC-signed:
     *  the last line is "sig=<hmac_sha256_hex(secret, body_without_last_line)>".
     *  Recognized keys are applied to the settings database and the local
     *  "remote_config_ver" is updated. Nothing is written when the remote
     *  version is not greater than the local one or when a check fails.
     *
     *  @return The result of the operation (ok=true only when a new config was applied).
     */
    RemoteResult syncConfig();

    /*! @brief Asks the remote server to validate an unlock (PIN was locally correct).
     *
     *  Protocol: POST <server>/v1/verify with the K=V body
     *  "device=<id>&challenge=<sha256(pin|ts)>&ts=<unix>" signed like the config.
     *  The server answers "ok=1" (or "ok=0") + "reason=<text>" + "sig=...".
     *
     *  @param pin The local admin PIN digits as "d,d,d,d" (never sent in clear).
     *  @return ok=true only when the server approved; offline=true when unreachable,
     *          in which case the caller decides using the offline policy.
     */
    RemoteResult verifyRemoteUnlock(const std::string& pin);

    /*! @brief Forces the next syncConfig() to run on the next call, bypassing the rate limit. */
    void forceSync();

    /*! @brief Internal: server URL and secret read from the settings. Empty host = disabled. */
    struct RemoteSettings {
        std::string server;         ///< e.g. "http://192.168.1.10:8787" (empty = disabled).
        std::string secret;         ///< Shared HMAC secret (empty = signature skipped, not recommended).
        bool verifyEnabled = false; ///< Whether unlocks must be validated by the server.
        u16 offlinePolicy = 0;      ///< 0 = refuse unlock when offline, 1 = grace (allow offline unlock).
        u32 knownVer = 0;
    };

    /*! @brief Reads the remote-control settings from the settings database. */
    RemoteSettings loadRemoteSettings();

    /*! @brief True when the settings define a reachable-looking server URL. */
    bool isEnabled();

}
