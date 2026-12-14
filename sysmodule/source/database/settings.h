/*
 * NS Parental Control
 * Copyright (C) 2025 Tristan Israël
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <map>
#include <string>
#include <string_view>
#include <switch.h>

using SettingKey = std::string;

typedef enum {
    INTEGER = 0,
    DOUBLE = 1,
    STRING = 2
} SettingType;

struct Setting {
    SettingKey key;
    SettingType type = INTEGER;
    u64 int_value = 0;
    double double_value = 0.0;
    std::string string_value;
    bool encrypted = false;
};

typedef enum {
    WorkingModeInfo = 0,
    WorkingModeBlocking = 1
} WorkingMode;

using Settings = std::map<SettingKey, Setting>;

constexpr const char* SETTING_DAILY_LIMIT_USERS = "daily_limit_users";
constexpr const char* SETTING_ADMIN_PIN = "admin_pin";
constexpr const char* SETTING_WORKING_MODE = "working_mode";
constexpr const char* SETTING_SHOW_REMAINING_TIME = "show_remaining_time";
constexpr const char* SETTING_ENABLED = "enabled";
constexpr const char* SETTING_LOGLEVEL = "log_level";
constexpr const char* SETTING_BLACKLIST = "blacklist";
constexpr const char* SETTING_AUTHENTICATION = "authentication";
constexpr const char* SETTING_BEDTIME_USERS = "bedtime_users";
constexpr const char* SETTING_GAME_START_USERS = "game_start_users";
constexpr const char* SETTING_SCHEDULE_USERS = "schedule_users";
constexpr const char* SETTING_REMOTE_SERVER = "remote_server";
constexpr const char* SETTING_REMOTE_SECRET = "remote_secret";
constexpr const char* SETTING_REMOTE_VERIFY = "remote_verify";
constexpr const char* SETTING_REMOTE_OFFLINE_POLICY = "remote_offline_policy";
constexpr const char* SETTING_REMOTE_CONFIG_VER = "remote_config_ver";

// ---- Device-level keys (Web console scheme; take precedence over legacy per-user keys) ----
constexpr const char* SETTING_DAILY_LIMIT_WEEKDAYS = "daily_limit_weekdays"; // "d=minutes;d=..." (0=Sunday, 0 minutes = unlimited)
constexpr const char* SETTING_SCHEDULE = "schedule";                         // "d-S-E+S-E;d-S-E" (minutes, end<start = cross-midnight)
constexpr const char* SETTING_BEDTIME = "bedtime";                           // minutes since midnight
constexpr const char* SETTING_GAME_START = "game_start";                     // minutes since midnight
constexpr const char* SETTING_HOMEWORK_GATE = "homework_gate";               // 1 = homework confirmation required
constexpr const char* SETTING_HOMEWORK_FREE_DAYS = "homework_free_days";     // "Name:start~end|Name:start~end" (vacation/exempt days)
constexpr const char* SETTING_VACATION_DAILY_LIMIT = "vacation_daily_limit"; // "Name:minutes|..." (per-vacation override, informational)
constexpr const char* SETTING_HOMEWORK_STREAK_BONUS = "homework_streak_bonus"; // "days:minutes;..."
constexpr const char* SETTING_HOMEWORK_OK_DATE = "homework_ok_date";         // date "YYYY-MM-DD" of the last homework confirmation
constexpr const char* SETTING_SETTINGS_LOCK = "settings_lock";               // 1 = System Settings needs admin PIN
constexpr const char* SETTING_TIME_GUARD = "time_guard";                     // 1 = tamper-protected time (already enforced via adjusted time)
constexpr const char* SETTING_NET_GUARD = "net_guard";                       // 1 = lock when the server is unreachable for too long
constexpr const char* SETTING_NET_GUARD_TIMEOUT = "net_guard_timeout";       // seconds
