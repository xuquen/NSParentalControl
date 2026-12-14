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

#include "net_client.h"
#include "../logger.h"
#include "../database/settings.h"
#include "../database/settings_db.h"
#include "../playtime_rules.h"
#include "../time_sync.h"

#include <mbedtls/sha256.h>
#include <switch.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <cstring>
#include <sstream>
#include <ctime>
#include <cstdlib>

using namespace alefbet::pctrl::logger;
using namespace alefbet::pctrl::database::settings;

namespace alefbet::pctrl::net {

    namespace {

        constexpr int ConnectTimeoutSeconds = 4;
        constexpr int IoTimeoutSeconds = 6;
        constexpr size_t MaxBodySize = 64 * 1024;
        constexpr u64 SyncIntervalNanos = 60ULL * 1'000'000'000ULL; // One sync per minute at most

        bool g_socketReady = false;
        u64 g_lastSyncNanos = 0;
        bool g_forceSync = false;

        std::string trim(const std::string& s) {
            size_t b = s.find_first_not_of(" \t\r\n");
            if(b == std::string::npos) return "";
            size_t e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        }

        /*! Splits "http://host:port/rest" into host / port / path. Accepts host-only forms. */
        bool parseServer(const std::string& url, std::string& host, u16& port, std::string& path) {
            std::string rest = url;
            const auto schemePos = rest.find("://");
            if(schemePos != std::string::npos) {
                const std::string scheme = rest.substr(0, schemePos);
                if(scheme != "http") {
                    logError("[Net] Only http:// is supported (got %s)\n", scheme.c_str());
                    return false;
                }
                rest = rest.substr(schemePos + 3);
            }
            const auto slashPos = rest.find('/');
            std::string hostPort = (slashPos == std::string::npos) ? rest : rest.substr(0, slashPos);
            path = (slashPos == std::string::npos) ? "/" : rest.substr(slashPos);
            if(hostPort.empty()) return false;

            const auto colonPos = hostPort.rfind(':');
            if(colonPos != std::string::npos && hostPort.find(']') == std::string::npos) {
                host = hostPort.substr(0, colonPos);
                const std::string portStr = hostPort.substr(colonPos + 1);
                if(portStr.empty()) return false;
                for(char c : portStr) if(c < '0' || c > '9') return false;
                const unsigned long p = std::strtoul(portStr.c_str(), nullptr, 10);
                if(p == 0 || p > 65535) return false;
                port = static_cast<u16>(p);
            } else {
                host = hostPort;
                port = 80;
            }
            return !host.empty();
        }

        bool resolveHost(const std::string& host, sockaddr_in& addr) {
            std::memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons(0);

            // Numeric addresses first: no DNS needed on a LAN
            if(inet_pton(AF_INET, host.c_str(), &addr.sin_addr) == 1) return true;

            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            if(getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) return false;
            bool ok = false;
            for(addrinfo* it = res; it != nullptr; it = it->ai_next) {
                if(it->ai_addrlen >= sizeof(sockaddr_in)) {
                    std::memcpy(&addr, it->ai_addr, sizeof(sockaddr_in));
                    addr.sin_family = AF_INET;
                    ok = true;
                    break;
                }
            }
            freeaddrinfo(res);
            return ok;
        }

        /*! Minimal blocking HTTP/1.1 client over the sysmodule socket service. */
        bool httpRequest(const std::string& host, u16 port, const std::string& method,
                         const std::string& path, const std::string& body,
                         const std::map<std::string, std::string>& headers,
                         int& outStatus, std::string& outBody) {
            outStatus = 0;
            outBody.clear();

            sockaddr_in addr{};
            if(!resolveHost(host, addr)) {
                logError("[Net] Could not resolve %s\n", host.c_str());
                return false;
            }
            addr.sin_port = htons(port);

            const int fd = socket(AF_INET, SOCK_STREAM, 0);
            if(fd < 0) {
                logError("[Net] socket() failed\n");
                return false;
            }

            timeval tv{};
            tv.tv_sec = ConnectTimeoutSeconds;
            tv.tv_usec = 0;
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            tv.tv_sec = IoTimeoutSeconds;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            if(connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
                logError("[Net] connect to %s:%u failed\n", host.c_str(), port);
                close(fd);
                return false;
            }

            std::ostringstream req;
            req << method << " " << path << " HTTP/1.1\r\n";
            req << "Host: " << host << ":" << port << "\r\n";
            req << "Connection: close\r\n";
            req << "User-Agent: NSParentalControl/1.0\r\n";
            for(const auto& [k, v] : headers) {
                req << k << ": " << v << "\r\n";
            }
            if(method == "POST") {
                req << "Content-Type: application/x-www-form-urlencoded\r\n";
                req << "Content-Length: " << body.size() << "\r\n";
            }
            req << "\r\n" << body;

            const std::string wire = req.str();
            size_t sent = 0;
            while(sent < wire.size()) {
                const ssize_t n = send(fd, wire.data() + sent, wire.size() - sent, 0);
                if(n <= 0) {
                    logError("[Net] send failed\n");
                    close(fd);
                    return false;
                }
                sent += static_cast<size_t>(n);
            }

            // Read until EOF (Connection: close)
            std::string raw;
            char buffer[2048];
            while(raw.size() < MaxBodySize) {
                const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
                if(n <= 0) break;
                raw.append(buffer, static_cast<size_t>(n));
            }
            close(fd);

            const auto lineEnd = raw.find("\r\n");
            if(lineEnd == std::string::npos) {
                logError("[Net] Malformed HTTP answer\n");
                return false;
            }
            const std::string statusLine = raw.substr(0, lineEnd);
            // "HTTP/1.1 200 OK"
            if(statusLine.size() < 12 || statusLine.compare(0, 5, "HTTP/") != 0) {
                logError("[Net] Bad status line\n");
                return false;
            }
            outStatus = std::atoi(statusLine.c_str() + 9);

            const auto bodyPos = raw.find("\r\n\r\n");
            outBody = (bodyPos == std::string::npos) ? "" : raw.substr(bodyPos + 4);
            return true;
        }

        /*! Parses "k=v" lines into a map; the trailing "sig=..." line is removed and returned. */
        std::map<std::string, std::string> parseKvBody(std::string body, std::string& signature) {
            signature.clear();
            std::map<std::string, std::string> out;
            std::istringstream stream(body);
            std::string line;
            while(std::getline(stream, line)) {
                line = trim(line);
                if(line.empty()) continue;
                const auto eq = line.find('=');
                if(eq == std::string::npos) continue;
                const std::string k = trim(line.substr(0, eq));
                const std::string v = trim(line.substr(eq + 1));
                if(k == "sig") signature = v;
                else out[k] = v;
            }
            return out;
        }

        std::map<std::string, std::string> signedHeaders(const std::string& body) {
            std::map<std::string, std::string> headers;
            const auto rs = loadRemoteSettings();
            if(!rs.secret.empty()) {
                // Sign the body + a timestamp to block simple replay
                const std::string ts = std::to_string(static_cast<long long>(time(nullptr)));
                headers["X-Pctrl-Ts"] = ts;
                headers["X-Pctrl-Sign"] = hmacSha256Hex(rs.secret, body + ts);
            }
            return headers;
        }

        bool applySettingsFromKv(const std::map<std::string, std::string>& kv) {
            // Only a fixed allow-list of keys may be remotely applied
            static const char* allowed[] = {
                SETTING_ENABLED,
                SETTING_DAILY_LIMIT_USERS,
                SETTING_BEDTIME_USERS,
                SETTING_GAME_START_USERS,
                SETTING_SCHEDULE_USERS,
                SETTING_BLACKLIST,
                SETTING_SHOW_REMAINING_TIME,
                SETTING_REMOTE_VERIFY,
                SETTING_REMOTE_OFFLINE_POLICY,
                SETTING_REMOTE_SERVER,
                SETTING_REMOTE_SECRET,
                // Device-level scheme (Web console, one config for the whole console)
                SETTING_DAILY_LIMIT_WEEKDAYS,
                SETTING_SCHEDULE,
                SETTING_BEDTIME,
                SETTING_GAME_START,
                SETTING_HOMEWORK_GATE,
                SETTING_HOMEWORK_FREE_DAYS,
                SETTING_VACATION_DAILY_LIMIT,
                SETTING_HOMEWORK_STREAK_BONUS,
                SETTING_HOMEWORK_OK_DATE,
                // Anti-tamper guards
                SETTING_SETTINGS_LOCK,
                SETTING_TIME_GUARD,
                SETTING_NET_GUARD,
                SETTING_NET_GUARD_TIMEOUT,
            };
            bool changed = false;
            for(const char* key : allowed) {
                auto it = kv.find(key);
                if(it == kv.end()) continue;
                Setting setting;
                setting.key = key;
                const std::string& value = it->second;
                // Strings that legitimately hold digits stay strings for *_users keys,
                // integers for the scalar flags.
                const std::string k = key;
                if(k == SETTING_ENABLED || k == SETTING_SHOW_REMAINING_TIME ||
                   k == SETTING_REMOTE_VERIFY || k == SETTING_REMOTE_OFFLINE_POLICY ||
                   k == SETTING_REMOTE_CONFIG_VER) {
                    setting.type = INTEGER;
                    setting.int_value = std::strtoull(value.c_str(), nullptr, 10);
                } else {
                    setting.type = STRING;
                    setting.string_value = value;
                }
                saveSetting(setting);
                changed = true;
                logInfo("[Net] Remote config applied: %s=%s\n", key, value.c_str());
            }
            return changed;
        }

    }

    void init() {
        if(g_socketReady) return;
        Result rc = socketInitializeDefault();
        if(R_SUCCEEDED(rc)) {
            g_socketReady = true;
            logInfo("[Net] Socket service ready\n");
        } else {
            logError("[Net] Could not initialize sockets (err %x)\n", rc);
        }
    }

    void exit() {
        if(g_socketReady) {
            socketExit();
            g_socketReady = false;
        }
    }

    std::string hmacSha256Hex(const std::string& key, const std::string& data) {
        unsigned char output[32] = {0};
        mbedtls_md_context_t ctx;
        mbedtls_md_init(&ctx);
        const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        if(info == nullptr ||
           mbedtls_md_setup(&ctx, info, 1) != 0 ||
           mbedtls_md_hmac_starts(&ctx, reinterpret_cast<const unsigned char*>(key.data()), key.size()) != 0 ||
           mbedtls_md_hmac_update(&ctx, reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 0 ||
           mbedtls_md_hmac_finish(&ctx, output) != 0) {
            mbedtls_md_free(&ctx);
            return "";
        }
        mbedtls_md_free(&ctx);

        static const char* hex = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for(int i = 0; i < 32; i++) {
            result.push_back(hex[output[i] >> 4]);
            result.push_back(hex[output[i] & 0xF]);
        }
        return result;
    }

    std::string ensureDeviceId() {
        auto settings = loadSettings();
        auto it = settings.find("device_id");
        if(it != settings.end() && !it->second.string_value.empty()) {
            return it->second.string_value;
        }
        // Random-enough local identifier
        u64 tick = armGetSystemTick();
        u64 rnd = tick ^ (tick << 17) ^ (tick >> 5) ^ static_cast<u64>(time(nullptr));
        char buffer[24] = {0};
        std::snprintf(buffer, sizeof(buffer), "NS%016llX", static_cast<unsigned long long>(rnd));
        Setting setting;
        setting.key = "device_id";
        setting.type = STRING;
        setting.string_value = buffer;
        saveSetting(setting);
        return buffer;
    }

    RemoteSettings loadRemoteSettings() {
        RemoteSettings rs;
        auto settings = loadSettings();
        if(settings.contains(SETTING_REMOTE_SERVER)) rs.server = settings[SETTING_REMOTE_SERVER].string_value;
        if(settings.contains(SETTING_REMOTE_SECRET)) rs.secret = settings[SETTING_REMOTE_SECRET].string_value;
        if(settings.contains(SETTING_REMOTE_VERIFY)) rs.verifyEnabled = settings[SETTING_REMOTE_VERIFY].int_value != 0;
        if(settings.contains(SETTING_REMOTE_OFFLINE_POLICY)) rs.offlinePolicy = static_cast<u16>(settings[SETTING_REMOTE_OFFLINE_POLICY].int_value);
        if(settings.contains(SETTING_REMOTE_CONFIG_VER)) rs.knownVer = static_cast<u32>(settings[SETTING_REMOTE_CONFIG_VER].int_value);
        return rs;
    }

    bool isEnabled() {
        const auto rs = loadRemoteSettings();
        std::string host; u16 port; std::string path;
        return parseServer(rs.server, host, port, path);
    }

    RemoteResult syncConfig() {
        RemoteResult result;
        const auto rs = loadRemoteSettings();

        std::string host; u16 port; std::string path;
        if(!parseServer(rs.server, host, port, path)) {
            result.detail = "remote control disabled (no server)";
            return result; // ok=false but not offline: it is simply not configured
        }

        // Rate limit: one sync per minute unless forced
        const u64 now = armTicksToNs(armGetSystemTick());
        if(!g_forceSync && g_lastSyncNanos != 0 && now - g_lastSyncNanos < SyncIntervalNanos) {
            result.detail = "rate limited";
            return result;
        }
        g_lastSyncNanos = now;
        g_forceSync = false;

        init();

        const std::string device = ensureDeviceId();
        std::string fullPath = path;
        if(!fullPath.empty() && fullPath.back() != '/') fullPath += '/';
        fullPath += "v1/config?device=" + device + "&ver=" + std::to_string(rs.knownVer);

        int status = 0;
        std::string body;
        if(!httpRequest(host, port, "GET", fullPath, "", signedHeaders(""), status, body)) {
            result.offline = true;
            result.detail = "config fetch failed (offline)";
            return result;
        }
        if(status == 304) {
            result.ok = true;
            result.detail = "config unchanged";
            return result;
        }
        if(status != 200) {
            result.detail = "config fetch HTTP " + std::to_string(status);
            return result;
        }

        std::string signature;
        auto kv = parseKvBody(body, signature);
        if(signature.empty()) {
            result.detail = "config signature missing";
            return result;
        }
        // The signature covers the body without the sig line
        std::string bodyWithoutSig;
        {
            const auto lastSig = body.rfind("sig=");
            if(lastSig != std::string::npos) bodyWithoutSig = body.substr(0, lastSig);
            else bodyWithoutSig = body;
        }
        if(!rs.secret.empty()) {
            const auto expected = hmacSha256Hex(rs.secret, bodyWithoutSig);
            if(expected.empty() || expected != signature) {
                result.detail = "config signature mismatch";
                return result;
            }
        }

        u32 newVer = rs.knownVer;
        {
            auto it = kv.find("ver");
            if(it != kv.end()) newVer = static_cast<u32>(std::strtoul(it->second.c_str(), nullptr, 10));
        }
        if(newVer <= rs.knownVer) {
            result.ok = true;
            result.detail = "config not newer";
            return result;
        }

        applySettingsFromKv(kv);

        // Time anchoring (scheme ported from NX-Pctl-Manager clock_ops): the
        // NetworkSystemClock cannot be edited by the user, so seed it from the
        // authoritative server timestamp whenever it is invalid or drifting.
        {
            auto it = kv.find("server_time");
            if(it != kv.end()) {
                const u64 serverTs = std::strtoull(it->second.c_str(), nullptr, 10);
                if(serverTs != 0 &&
                   core::shouldSeedNetworkClock(time_sync::networkClockValid(),
                                                time_sync::trustedNow(), serverTs, 60)) {
                    time_sync::seedNetworkClock(serverTs);
                }
            }
        }

        Setting verSetting;
        verSetting.key = SETTING_REMOTE_CONFIG_VER;
        verSetting.type = INTEGER;
        verSetting.int_value = newVer;
        saveSetting(verSetting);

        result.ok = true;
        result.detail = "config v" + std::to_string(newVer) + " applied";
        return result;
    }

    RemoteResult verifyRemoteUnlock(const std::string& pin) {
        RemoteResult result;
        const auto rs = loadRemoteSettings();

        std::string host; u16 port; std::string path;
        if(!parseServer(rs.server, host, port, path)) {
            result.detail = "remote verify disabled";
            return result;
        }

        init();

        // Never send the PIN itself: send sha256(pin + ts) as a challenge
        const long long ts = static_cast<long long>(time(nullptr));
        const std::string challenge = hmacSha256Hex("", pin + "|" + std::to_string(ts));
        // sha256 fallback when HMAC not needed: compute plain sha256
        std::string challengeFinal = challenge;
        if(challengeFinal.empty()) {
            unsigned char out[32] = {0};
            mbedtls_sha256(reinterpret_cast<const unsigned char*>(pin.data()), pin.size(),
                           out, 0);
            static const char* hex = "0123456789abcdef";
            for(int i = 0; i < 32; i++) {
                challengeFinal.push_back(hex[out[i] >> 4]);
                challengeFinal.push_back(hex[out[i] & 0xF]);
            }
        }

        const std::string device = ensureDeviceId();
        std::string body = "device=" + device + "&challenge=" + challengeFinal + "&ts=" + std::to_string(ts);

        std::string fullPath = path;
        if(!fullPath.empty() && fullPath.back() != '/') fullPath += '/';
        fullPath += "v1/verify";

        int status = 0;
        std::string answer;
        if(!httpRequest(host, port, "POST", fullPath, body, signedHeaders(body), status, answer)) {
            result.offline = true;
            result.detail = "unlock verify unreachable";
            return result;
        }
        if(status != 200) {
            result.detail = "unlock verify HTTP " + std::to_string(status);
            return result;
        }

        std::string signature;
        auto kv = parseKvBody(answer, signature);
        if(!rs.secret.empty() && !signature.empty()) {
            const auto lastSig = answer.rfind("sig=");
            const auto expected = hmacSha256Hex(rs.secret, answer.substr(0, lastSig));
            if(expected.empty() || expected != signature) {
                result.detail = "verify signature mismatch";
                return result;
            }
        }

        result.ok = (kv.count("ok") && kv["ok"] == "1");
        auto reason = kv.find("reason");
        result.detail = result.ok ? "unlock approved by server"
                                  : ("unlock refused" + std::string(reason != kv.end() ? (": " + reason->second) : ""));
        return result;
    }

    void forceSync() {
        g_forceSync = true;
    }

}
