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

#include "playtime_rules.h"
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <charconv>

namespace alefbet::pctrl::core {

    std::string formatTimeInMinutes(u16 minutesSinceMidnight) {
        const u16 hours = minutesSinceMidnight / 60;
        const u16 minutes = minutesSinceMidnight % 60;

        char buffer[12] = {0};
        std::snprintf(buffer, sizeof(buffer), "%02d:%02d", hours, minutes);

        return std::string(buffer);
    }

    AdjustedTimeResult computeAdjustedTime(u16 currentTime, u16 lastTime, s64 elapsedMinutes, s32& offset) {
        constexpr s64 MinutesPerDay = 1440;
        s32 jump = 0;

        if(elapsedMinutes != kElapsedUnknown) {
            const s64 expectedTime = (static_cast<s64>(lastTime) + elapsedMinutes) % MinutesPerDay;

            // Difference between the current and the expected time, in (-720, 720]
            s64 diff = (static_cast<s64>(currentTime) - expectedTime) % MinutesPerDay;
            if(diff > MinutesPerDay / 2) diff -= MinutesPerDay;
            if(diff <= -MinutesPerDay / 2) diff += MinutesPerDay;

            if(std::abs(diff) > kTimeJumpThreshold) {
                jump = static_cast<s32>(diff);
                offset -= jump;
            }
        }

        const s32 adjusted = static_cast<s32>(currentTime) + offset;

        // Wrap in [0, 1440) whatever the accumulated offset
        s32 result = adjusted % static_cast<s32>(MinutesPerDay);
        if(result < 0) result += static_cast<s32>(MinutesPerDay);

        return {static_cast<u16>(result), jump};
    }

    void resetAdjustedTimeState(u16& lastTime, s32& offset) {
        lastTime = 0;
        offset = 0;
    }

    bool isInsidePlayWindow(u16 time, u16 start, u16 end) {
        if(start == 0 && end == 0) {
            return true;
        }

        if(start <= end) {
            const bool beforeStart = start > 0 && time < start;
            const bool afterEnd = end > 0 && time >= end;
            return !beforeStart && !afterEnd;
        }

        // Window crossing midnight: [start, 24:00) ∪ [00:00, end)
        return time >= start || time < end;
    }

    std::string serializeUserValues(const std::map<std::string, u16>& values) {
        std::ostringstream oss;
        bool first = true;
        for(const auto& [userId, value] : values) {
            if(!first) oss << ';';
            first = false;
            oss << userId << '=' << value;
        }
        return oss.str();
    }

    std::map<std::string, u16> deserializeUserValues(const std::string& data) {
        std::map<std::string, u16> result;
        std::istringstream stream(data);
        std::string line;
        while(std::getline(stream, line, ';')) {
            if(line.empty()) continue;
            auto eqPos = line.find('=');
            if(eqPos == std::string::npos) continue;
            std::string userId = line.substr(0, eqPos);
            u16 value = static_cast<u16>(std::stoul(line.substr(eqPos + 1)));
            result[userId] = value;
        }
        return result;
    }

    std::string serializeUserTitles(const std::map<std::string, std::vector<u64>>& titles) {
        std::ostringstream oss;
        bool firstUser = true;
        for(const auto& [userId, titleIds] : titles) {
            if(titleIds.empty()) continue;
            if(!firstUser) oss << ';';
            firstUser = false;
            oss << userId << '=';
            bool firstTitle = true;
            for(u64 titleId : titleIds) {
                if(!firstTitle) oss << ',';
                firstTitle = false;
                oss << titleId;
            }
        }
        return oss.str();
    }

    std::map<std::string, std::vector<u64>> deserializeUserTitles(const std::string& data) {
        std::map<std::string, std::vector<u64>> result;
        std::istringstream stream(data);
        std::string line;
        while(std::getline(stream, line, ';')) {
            if(line.empty()) continue;
            auto eqPos = line.find('=');
            if(eqPos == std::string::npos) continue;
            std::string userId = line.substr(0, eqPos);
            std::istringstream titleStream(line.substr(eqPos + 1));
            std::string titlePart;
            while(std::getline(titleStream, titlePart, ',')) {
                // Exceptions are disabled on the Switch: parse without std::stoull
                u64 titleId = 0;
                const auto [end, ec] = std::from_chars(titlePart.data(), titlePart.data() + titlePart.size(), titleId);
                if(ec == std::errc() && end == titlePart.data() + titlePart.size() && titleId != 0) {
                    result[userId].push_back(titleId);
                }
            }
        }
        return result;
    }

    std::string serializeUserSchedules(
        const std::map<std::string, std::map<u8, std::vector<ScheduleSlot>>>& schedules) {
        std::ostringstream oss;
        bool firstUser = true;
        for(const auto& [userId, days] : schedules) {
            bool hasSlots = false;
            for(const auto& [day, slots] : days) if(!slots.empty()) { hasSlots = true; break; }
            if(!hasSlots) continue;
            if(!firstUser) oss << ';';
            firstUser = false;
            oss << userId << '=';
            bool firstDay = true;
            for(const auto& [day, slots] : days) {
                if(slots.empty()) continue;
                if(!firstDay) oss << '+';
                firstDay = false;
                oss << static_cast<int>(day);
                for(const auto& slot : slots) {
                    oss << ':' << slot.start << '-' << slot.end;
                }
            }
        }
        return oss.str();
    }

    std::map<std::string, std::map<u8, std::vector<ScheduleSlot>>> deserializeUserSchedules(const std::string& data) {
        std::map<std::string, std::map<u8, std::vector<ScheduleSlot>>> result;
        std::istringstream stream(data);
        std::string userPart;
        while(std::getline(stream, userPart, ';')) {
            if(userPart.empty()) continue;
            auto eqPos = userPart.find('=');
            if(eqPos == std::string::npos) continue;
            const std::string userId = userPart.substr(0, eqPos);
            std::istringstream dayStream(userPart.substr(eqPos + 1));
            std::string dayPart;
            while(std::getline(dayStream, dayPart, '+')) {
                if(dayPart.empty()) continue;
                // Format: d:S-E[:S-E...]
                auto colonPos = dayPart.find(':');
                if(colonPos == std::string::npos) continue;
                u8 day = 0;
                const auto [dEnd, dEc] = std::from_chars(dayPart.data(), dayPart.data() + colonPos, day);
                if(dEc != std::errc() || dEnd != dayPart.data() + colonPos || day > 6) continue;
                std::istringstream slotStream(dayPart.substr(colonPos + 1));
                std::string slotPart;
                while(std::getline(slotStream, slotPart, ':')) {
                    auto dashPos = slotPart.find('-');
                    if(dashPos == std::string::npos) continue;
                    u16 start = 0, end = 0;
                    const auto [sEnd, sEc] = std::from_chars(slotPart.data(), slotPart.data() + dashPos, start);
                    if(sEc != std::errc()) continue;
                    const auto [eEnd, eEc] = std::from_chars(slotPart.data() + dashPos + 1, slotPart.data() + slotPart.size(), end);
                    if(eEc != std::errc() || eEnd != slotPart.data() + slotPart.size()) continue;
                    if(start > 1439 || end > 1439 || start == end) continue;
                    result[userId][day].push_back({start, end});
                }
            }
        }
        return result;
    }

    bool isInsideScheduledLock(
        const std::map<u8, std::vector<ScheduleSlot>>& schedule,
        u8 weekday, u16 time) {
        if(schedule.empty() || weekday > 6) return false;

        // Today's slots: [start, end) — start > end handled via the previous day
        auto todayIt = schedule.find(weekday);
        if(todayIt != schedule.end()) {
            for(const auto& slot : todayIt->second) {
                if(slot.start == slot.end) continue;
                if(slot.start < slot.end) {
                    if(time >= slot.start && time < slot.end) return true;
                } else {
                    // Cross-midnight: locks [start, 24:00) today
                    if(time >= slot.start) return true;
                }
            }
        }

        // Previous day's cross-midnight slots: locks [00:00, end) today
        const u8 prevDay = (weekday == 0) ? 6 : static_cast<u8>(weekday - 1);
        auto prevIt = schedule.find(prevDay);
        if(prevIt != schedule.end()) {
            for(const auto& slot : prevIt->second) {
                if(slot.start > slot.end && time < slot.end) return true;
            }
        }

        return false;
    }

    bool shouldSeedNetworkClock(bool networkValid, u64 networkTs, u64 serverTs, s64 toleranceSec) {
        if(serverTs == 0) return false;
        if(!networkValid || networkTs == 0) return true;   // never synced (offline console) — seed it
        const s64 diff = static_cast<s64>(networkTs) - static_cast<s64>(serverTs);
        return diff < 0 ? -diff > toleranceSec : diff > toleranceSec;
    }

    bool shouldSendNotification(u16 remainingTimeInMinutes) {
        // Remaining time notifications are sent every 15 minutes and every minute during the last 5 minutes
        return (remainingTimeInMinutes % 15) == 0 || remainingTimeInMinutes <= 5;
    }

    std::map<u8, u16> deserializeWeekdayLimits(const std::string& data) {
        std::map<u8, u16> result;
        std::istringstream stream(data);
        std::string part;
        while(std::getline(stream, part, ';')) {
            if(part.empty()) continue;
            auto eqPos = part.find('=');
            if(eqPos == std::string::npos) continue;
            u8 day = 0;
            const auto [dEnd, dEc] = std::from_chars(part.data(), part.data() + eqPos, day);
            if(dEc != std::errc() || dEnd != part.data() + eqPos || day > 6) continue;
            u16 minutes = 0;
            const auto [mEnd, mEc] = std::from_chars(part.data() + eqPos + 1, part.data() + part.size(), minutes);
            if(mEc != std::errc() || mEnd != part.data() + part.size()) continue;
            result[day] = minutes;
        }
        return result;
    }

    std::map<u8, std::vector<ScheduleSlot>> deserializeWeeklySchedule(const std::string& data) {
        // Web format: "d-S-E+S-E;d-S-E" — day prefix followed by slots joined with '+',
        // every '-'-separated token of the first part after the day is a slot bound.
        std::map<u8, std::vector<ScheduleSlot>> result;
        std::istringstream stream(data);
        std::string dayPart;
        while(std::getline(stream, dayPart, ';')) {
            if(dayPart.empty()) continue;

            u8 day = 0;
            size_t pos = 0;
            // Read the day prefix "d-"
            const auto dashPos = dayPart.find('-');
            if(dashPos == std::string::npos) continue;
            const auto [dEnd, dEc] = std::from_chars(dayPart.data(), dayPart.data() + dashPos, day);
            if(dEc != std::errc() || dEnd != dayPart.data() + dashPos || day > 6) continue;
            pos = dashPos + 1;

            std::istringstream slotStream(dayPart.substr(pos));
            std::string slotPart;
            while(std::getline(slotStream, slotPart, '+')) {
                if(slotPart.empty()) continue;
                auto sepPos = slotPart.find('-');
                if(sepPos == std::string::npos) continue;
                u16 start = 0, end = 0;
                const auto [sEnd, sEc] = std::from_chars(slotPart.data(), slotPart.data() + sepPos, start);
                if(sEc != std::errc()) continue;
                const auto [eEnd, eEc] = std::from_chars(slotPart.data() + sepPos + 1, slotPart.data() + slotPart.size(), end);
                if(eEc != std::errc() || eEnd != slotPart.data() + slotPart.size()) continue;
                if(start > 1439 || end > 1439 || start == end) continue;
                result[day].push_back({start, end});
            }
        }
        return result;
    }

    std::vector<std::pair<std::string, std::string>> deserializeDateRanges(const std::string& data) {
        // "Name:start~end|Name:start~end"
        std::vector<std::pair<std::string, std::string>> result;
        std::istringstream stream(data);
        std::string rangePart;
        while(std::getline(stream, rangePart, '|')) {
            if(rangePart.empty()) continue;
            auto colonPos = rangePart.find(':');
            if(colonPos == std::string::npos) continue;
            const std::string name = rangePart.substr(0, colonPos);
            const std::string dates = rangePart.substr(colonPos + 1);
            auto tildePos = dates.find('~');
            if(tildePos == std::string::npos) continue;
            const std::string start = dates.substr(0, tildePos);
            const std::string end = dates.substr(tildePos + 1);
            // Minimal shape check: YYYY-MM-DD (10 chars) and start <= end
            if(start.size() != 10 || end.size() != 10) continue;
            if(start > end) continue;
            result.push_back({start, end});
        }
        return result;
    }

    bool isDateInRange(const std::vector<std::pair<std::string, std::string>>& ranges,
                       const std::string& date) {
        for(const auto& [start, end] : ranges) {
            if(date >= start && date <= end) return true;
        }
        return false;
    }

    std::map<u16, u16> deserializeStreakBonus(const std::string& data) {
        std::map<u16, u16> result;
        std::istringstream stream(data);
        std::string part;
        while(std::getline(stream, part, ';')) {
            if(part.empty()) continue;
            auto colonPos = part.find(':');
            if(colonPos == std::string::npos) continue;
            u16 days = 0, minutes = 0;
            const auto [dEnd, dEc] = std::from_chars(part.data(), part.data() + colonPos, days);
            if(dEc != std::errc() || dEnd != part.data() + colonPos || days == 0) continue;
            const auto [mEnd, mEc] = std::from_chars(part.data() + colonPos + 1, part.data() + part.size(), minutes);
            if(mEc != std::errc() || mEnd != part.data() + part.size()) continue;
            result[days] = minutes;
        }
        return result;
    }

    PlayRuleEvaluation evaluatePlayRules(u16 dailyLimit,
                                         u16 totalDurationToday,
                                         u16 adjustedTimeMinutes,
                                         u16 gameStartTime,
                                         u16 bedtime,
                                         bool showRemainingTime,
                                         bool titleBlocked,
                                         bool scheduleLocked) {
        PlayRuleEvaluation result{};

        result.remainingTimeInMinutes = (dailyLimit > totalDurationToday) ? (dailyLimit - totalDurationToday) : 0;

        result.outsidePlayWindow = (gameStartTime > 0 || bedtime > 0) &&
                                   !isInsidePlayWindow(adjustedTimeMinutes, gameStartTime, bedtime);

        result.titleBlocked = titleBlocked;
        result.scheduleLocked = scheduleLocked;

        result.shouldBlock = titleBlocked || scheduleLocked ||
                             !(result.remainingTimeInMinutes > 0 && !result.outsidePlayWindow);

        result.shouldNotify = !result.shouldBlock &&
                              showRemainingTime &&
                              shouldSendNotification(result.remainingTimeInMinutes);

        return result;
    }

}
