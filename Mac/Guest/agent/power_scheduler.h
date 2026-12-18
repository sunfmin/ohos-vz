#ifndef OHAGENT_POWER_SCHEDULER_H
#define OHAGENT_POWER_SCHEDULER_H

#include "json.h"
#include "redactor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

inline int64_t power_epoch_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

inline std::string power_trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

inline bool power_read_line(const std::string& path, std::string& out) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    if (!std::getline(in, line)) return false;
    out = power_trim(line);
    return !out.empty();
}

inline bool power_atomic_write(const std::string& path, const std::string& content, mode_t mode = 0644) {
    std::string tmp = path + ".tmp." + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    const char* p = content.data();
    size_t left = content.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        p += n;
        left -= static_cast<size_t>(n);
    }
    ::fsync(fd);
    ::fchmod(fd, mode);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

inline std::string classify_thermal_level(double celsius, bool available) {
    if (!available) return "unknown";
    if (celsius >= 50.0) return "critical";
    if (celsius >= 45.0) return "hot";
    if (celsius >= 40.0) return "warm";
    return "normal";
}

inline bool thermal_level_blocks_execution(const std::string& level, const std::string& pause_level = "hot") {
    if (level == "critical") return true;
    if (pause_level == "warm") return level == "warm" || level == "hot";
    return level == "hot";
}

inline std::string power_source_zh(const std::string& src) {
    if (src == "ac") return "接电供电";
    if (src == "battery") return "电池供电";
    return "供电未知";
}

inline std::string thermal_level_zh(const std::string& lvl) {
    if (lvl == "normal") return "温度正常";
    if (lvl == "warm") return "温度偏高";
    if (lvl == "hot") return "设备过热（限流暂停）";
    if (lvl == "critical") return "严重过热（保护暂停）";
    return "温控未上报";
}

// Strictly real hardware telemetry probed from Linux/OpenHarmony sysfs.
// NEVER overwritten by VM simulation events.
struct RealHardwarePower {
    bool available = false;
    std::string source = "none";          // sysfs_power_supply | none
    std::string power_source = "unknown"; // ac | battery | unknown
    int battery_percent = -1;             // 0..100, or -1 if unavailable
    std::string charging_status = "unknown";
    bool thermal_available = false;
    double thermal_celsius = -1.0;
    std::string thermal_level = "unknown";
    bool suspend_supported = false;
    std::string suspend_modes;
    bool wake_lock_active = false;
    bool background_execution_guaranteed = false;
    std::string guarantee_note;
    std::vector<std::string> raw_nodes;
    int64_t probed_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["available"] = available;
        j["source"] = source;
        j["power_source"] = power_source;
        j["battery_percent"] = battery_percent;
        j["charging_status"] = charging_status;
        j["thermal_available"] = thermal_available;
        j["thermal_celsius"] = static_cast<int64_t>(std::llround(thermal_celsius * 10.0)) / 10.0;
        j["thermal_level"] = thermal_level;
        j["suspend_supported"] = suspend_supported;
        j["suspend_modes"] = suspend_modes;
        j["wake_lock_active"] = wake_lock_active;
        j["background_execution_guaranteed"] = background_execution_guaranteed;
        j["guarantee_note"] = guarantee_note;
        Json nodes = Json::array();
        for (const auto& n : raw_nodes) nodes.push_back(n);
        j["raw_nodes"] = std::move(nodes);
        j["probed_at"] = probed_at;
        return j;
    }

    static RealHardwarePower from_json(const Json& j) {
        RealHardwarePower r;
        if (!j.is_object()) return r;
        r.available = j.get_bool("available", false);
        r.source = j.get_string("source", "none");
        r.power_source = j.get_string("power_source", "unknown");
        r.battery_percent = static_cast<int>(j.get_int("battery_percent", -1));
        r.charging_status = j.get_string("charging_status", "unknown");
        r.thermal_available = j.get_bool("thermal_available", false);
        if (const Json* tc = j.get("thermal_celsius")) {
            if (tc->is_number()) r.thermal_celsius = tc->as_double();
        }
        r.thermal_level = j.get_string("thermal_level", "unknown");
        r.suspend_supported = j.get_bool("suspend_supported", false);
        r.suspend_modes = j.get_string("suspend_modes");
        r.wake_lock_active = j.get_bool("wake_lock_active", false);
        r.background_execution_guaranteed = j.get_bool("background_execution_guaranteed", false);
        r.guarantee_note = j.get_string("guarantee_note");
        if (const Json* arr = j.get("raw_nodes")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) r.raw_nodes.push_back(item.as_string());
            }
        }
        r.probed_at = j.get_int("probed_at", 0);
        return r;
    }

    static RealHardwarePower probe(const std::string& sysfs_root = "/sys") {
        RealHardwarePower hw;
        hw.probed_at = power_epoch_ms();

        // 1. Probe /sys/class/power_supply/*
        std::string ps_dir = sysfs_root + "/class/power_supply";
        DIR* dir = ::opendir(ps_dir.c_str());
        bool any_ac_online = false;
        bool has_battery = false;
        bool has_ac_node = false;
        if (dir) {
            struct dirent* ent;
            while ((ent = ::readdir(dir)) != nullptr) {
                if (ent->d_name[0] == '.') continue;
                std::string name = ent->d_name;
                std::string node = ps_dir + "/" + name;
                std::string type;
                power_read_line(node + "/type", type);
                std::string online;
                power_read_line(node + "/online", online);
                std::string status;
                power_read_line(node + "/status", status);
                std::string cap;
                power_read_line(node + "/capacity", cap);

                std::string summary = name + "(type=" + (type.empty() ? "?" : type);
                if (!online.empty()) summary += ",online=" + online;
                if (!status.empty()) summary += ",status=" + status;
                if (!cap.empty()) summary += ",cap=" + cap + "%";
                summary += ")";
                hw.raw_nodes.push_back(summary);

                if (type == "Mains" || type == "USB" || type == "USB_PD" || type == "USB_DCP" ||
                    type == "USB_CDP" || type == "Wireless") {
                    has_ac_node = true;
                    if (online == "1") any_ac_online = true;
                } else if (type == "Battery") {
                    has_battery = true;
                    if (!status.empty()) hw.charging_status = status;
                    if (!cap.empty()) {
                        int val = std::atoi(cap.c_str());
                        if (val >= 0 && val <= 100) hw.battery_percent = val;
                    }
                    if (status == "Charging" || status == "Full") {
                        any_ac_online = true;
                    }
                }
            }
            ::closedir(dir);
        }

        if (has_battery || has_ac_node) {
            hw.available = true;
            hw.source = "sysfs_power_supply";
            if (any_ac_online) {
                hw.power_source = "ac";
                if (hw.charging_status == "unknown") hw.charging_status = "Charging";
            } else if (has_battery) {
                hw.power_source = "battery";
                if (hw.charging_status == "unknown") hw.charging_status = "Discharging";
            } else {
                hw.power_source = "battery";
            }
        } else {
            hw.available = false;
            hw.source = "none";
            hw.power_source = "unknown";
        }

        // 2. Probe /sys/class/thermal/thermal_zone*/temp
        std::string th_dir = sysfs_root + "/class/thermal";
        DIR* tdir = ::opendir(th_dir.c_str());
        double max_c = -1000.0;
        bool found_temp = false;
        if (tdir) {
            struct dirent* ent;
            while ((ent = ::readdir(tdir)) != nullptr) {
                if (std::strncmp(ent->d_name, "thermal_zone", 12) != 0) continue;
                std::string zpath = th_dir + "/" + ent->d_name;
                std::string tstr;
                if (power_read_line(zpath + "/temp", tstr)) {
                    long long raw = std::atoll(tstr.c_str());
                    double c = (std::llabs(raw) > 1000) ? (static_cast<double>(raw) / 1000.0)
                                                        : static_cast<double>(raw);
                    if (c > -40.0 && c < 150.0) {
                        found_temp = true;
                        if (c > max_c) max_c = c;
                        std::string ztype;
                        power_read_line(zpath + "/type", ztype);
                        hw.raw_nodes.push_back(std::string(ent->d_name) + "(" +
                                               (ztype.empty() ? "thermal" : ztype) + "=" +
                                               std::to_string(static_cast<int>(std::llround(c))) + "C)");
                    }
                }
            }
            ::closedir(tdir);
        }
        if (found_temp) {
            hw.thermal_available = true;
            hw.thermal_celsius = max_c;
            hw.thermal_level = classify_thermal_level(max_c, true);
        }

        // 3. Probe /sys/power/state
        std::string pstate;
        if (power_read_line(sysfs_root + "/power/state", pstate)) {
            hw.suspend_supported = true;
            hw.suspend_modes = pstate;
        }

        // 4. Honest background execution guarantee assessment.
        hw.wake_lock_active = false;
        hw.background_execution_guaranteed = false;
        if (!hw.available) {
            hw.guarantee_note =
                "当前环境未检测到真实电池/供电硬件节点（/sys/class/power_supply 为空）；"
                "VM 模拟事件与真实硬件数据分列显示，且无法保证后台执行不受系统休眠或宿主回收影响。";
        } else {
            hw.guarantee_note =
                "已读取设备真实供电与温控数据，但后台任务未持有系统强制保活特权，"
                "仍严格服从系统低电量、温控与休眠限制，无法保证后台永不中断。";
        }
        return hw;
    }
};

// Strictly separated simulated event overlay (used in VM or reproducible state-sequence tests).
struct SimulatedPowerState {
    bool active = false;
    bool has_power_source = false;
    std::string power_source = "unknown"; // ac | battery | unknown
    bool has_battery_percent = false;
    int battery_percent = -1;
    bool has_low_battery_override = false;
    bool low_battery_override = false;
    bool has_thermal = false;
    std::string thermal_level = "normal"; // normal | warm | hot | critical
    double thermal_celsius = 34.0;
    bool screen_locked = false;
    bool system_suspended = false;
    std::string last_event_note;
    int64_t updated_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["active"] = active;
        j["has_power_source"] = has_power_source;
        j["power_source"] = power_source;
        j["has_battery_percent"] = has_battery_percent;
        j["battery_percent"] = battery_percent;
        j["has_low_battery_override"] = has_low_battery_override;
        j["low_battery_override"] = low_battery_override;
        j["has_thermal"] = has_thermal;
        j["thermal_level"] = thermal_level;
        j["thermal_celsius"] = static_cast<int64_t>(std::llround(thermal_celsius * 10.0)) / 10.0;
        j["screen_locked"] = screen_locked;
        j["system_suspended"] = system_suspended;
        j["last_event_note"] = Redactor::redact(last_event_note);
        j["updated_at"] = updated_at;
        return j;
    }

    static SimulatedPowerState from_json(const Json& j) {
        SimulatedPowerState s;
        if (!j.is_object()) return s;
        s.active = j.get_bool("active", false);
        s.has_power_source = j.get_bool("has_power_source", false);
        s.power_source = j.get_string("power_source", "unknown");
        s.has_battery_percent = j.get_bool("has_battery_percent", false);
        s.battery_percent = static_cast<int>(j.get_int("battery_percent", -1));
        s.has_low_battery_override = j.get_bool("has_low_battery_override", false);
        s.low_battery_override = j.get_bool("low_battery_override", false);
        s.has_thermal = j.get_bool("has_thermal", false);
        s.thermal_level = j.get_string("thermal_level", "normal");
        if (const Json* tc = j.get("thermal_celsius")) {
            if (tc->is_number()) s.thermal_celsius = tc->as_double();
        }
        s.screen_locked = j.get_bool("screen_locked", false);
        s.system_suspended = j.get_bool("system_suspended", false);
        s.last_event_note = j.get_string("last_event_note");
        s.updated_at = j.get_int("updated_at", 0);
        return s;
    }
};

struct PowerPolicyConfig {
    bool background_continue_enabled = true; // Undo: false disables background continue while preserving checkpoints & manual resume
    int low_battery_threshold = 15;
    std::string thermal_pause_level = "hot"; // hot | critical
    bool lock_screen_hide_content = true;    // default true: hide project content on lock screen

    Json to_json() const {
        Json j = Json::object();
        j["background_continue_enabled"] = background_continue_enabled;
        j["low_battery_threshold"] = low_battery_threshold;
        j["thermal_pause_level"] = thermal_pause_level;
        j["lock_screen_hide_content"] = lock_screen_hide_content;
        return j;
    }

    static PowerPolicyConfig from_json(const Json& j) {
        PowerPolicyConfig p;
        if (!j.is_object()) return p;
        p.background_continue_enabled = j.get_bool("background_continue_enabled", true);
        p.low_battery_threshold = static_cast<int>(j.get_int("low_battery_threshold", 15));
        p.thermal_pause_level = j.get_string("thermal_pause_level", "hot");
        p.lock_screen_hide_content = j.get_bool("lock_screen_hide_content", true);
        return p;
    }
};

struct EffectivePowerState {
    std::string telemetry_origin = "unavailable"; // real_hardware | vm_simulated | mixed_real_and_simulated | unavailable
    bool screen_locked = false;
    bool system_suspended = false;
    std::string power_source = "unknown";         // ac | battery | unknown
    int battery_percent = -1;
    bool low_battery = false;
    std::string thermal_level = "unknown";        // normal | warm | hot | critical | unknown
    double thermal_celsius = -1.0;
    bool thermal_limited = false;
    bool background_execution_guaranteed = false;
    std::string guarantee_note;
    std::string summary_zh;

    Json to_json() const {
        Json j = Json::object();
        j["telemetry_origin"] = telemetry_origin;
        j["screen_locked"] = screen_locked;
        j["system_suspended"] = system_suspended;
        j["power_source"] = power_source;
        j["battery_percent"] = battery_percent;
        j["low_battery"] = low_battery;
        j["thermal_level"] = thermal_level;
        j["thermal_celsius"] = static_cast<int64_t>(std::llround(thermal_celsius * 10.0)) / 10.0;
        j["thermal_limited"] = thermal_limited;
        j["background_execution_guaranteed"] = background_execution_guaranteed;
        j["guarantee_note"] = guarantee_note;
        j["summary_zh"] = summary_zh;
        return j;
    }
};

struct PowerEventRecord {
    int64_t seq = 0;
    int64_t timestamp_ms = 0;
    std::string origin = "simulated"; // real_hardware | simulated | policy
    std::string event_type;
    std::string summary;
    std::string power_source;
    int battery_percent = -1;
    std::string thermal_level;
    bool screen_locked = false;
    bool system_suspended = false;
    std::vector<std::string> affected_tasks;
    int64_t elapsed_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["seq"] = seq;
        j["timestamp_ms"] = timestamp_ms;
        j["origin"] = origin;
        j["event_type"] = event_type;
        j["summary"] = Redactor::redact(summary);
        j["power_source"] = power_source;
        j["battery_percent"] = battery_percent;
        j["thermal_level"] = thermal_level;
        j["screen_locked"] = screen_locked;
        j["system_suspended"] = system_suspended;
        Json at = Json::array();
        for (const auto& t : affected_tasks) at.push_back(t);
        j["affected_tasks"] = std::move(at);
        j["elapsed_ms"] = elapsed_ms;
        return j;
    }

    static PowerEventRecord from_json(const Json& j) {
        PowerEventRecord e;
        if (!j.is_object()) return e;
        e.seq = j.get_int("seq", 0);
        e.timestamp_ms = j.get_int("timestamp_ms", 0);
        e.origin = j.get_string("origin", "simulated");
        e.event_type = j.get_string("event_type");
        e.summary = j.get_string("summary");
        e.power_source = j.get_string("power_source");
        e.battery_percent = static_cast<int>(j.get_int("battery_percent", -1));
        e.thermal_level = j.get_string("thermal_level");
        e.screen_locked = j.get_bool("screen_locked", false);
        e.system_suspended = j.get_bool("system_suspended", false);
        if (const Json* arr = j.get("affected_tasks")) {
            for (const auto& item : arr->as_array()) {
                if (item.is_string()) e.affected_tasks.push_back(item.as_string());
            }
        }
        e.elapsed_ms = j.get_int("elapsed_ms", 0);
        return e;
    }
};

enum class ScheduleDecisionKind {
    AllowContinue,
    DrainCurrentThenPauseNext,
    PauseImmediately,
    SuspendImmediately,
};

struct ScheduleDecision {
    ScheduleDecisionKind kind = ScheduleDecisionKind::AllowContinue;
    std::string pause_reason_code;
    std::string pause_reason;
    std::string resume_hint;
    bool overridden_run_to_completion = false;
};

struct PowerRuntimeState {
    RealHardwarePower real_hardware;
    SimulatedPowerState simulated;
    PowerPolicyConfig policy;
    bool hw_screen_locked = false;
    bool hw_system_suspended = false;
    int64_t next_event_seq = 1;
    std::vector<PowerEventRecord> events;

    EffectivePowerState compute_effective() const {
        EffectivePowerState eff;
        bool used_real = false;
        bool used_sim = false;

        // Screen lock & system suspend: simulated overlay takes precedence if active, else hardware state.
        if (simulated.active) {
            eff.screen_locked = simulated.screen_locked;
            eff.system_suspended = simulated.system_suspended;
            used_sim = true;
        } else {
            eff.screen_locked = hw_screen_locked;
            eff.system_suspended = hw_system_suspended;
        }

        // Power source: simulated if explicitly set in active simulation, else real hardware.
        if (simulated.active && simulated.has_power_source) {
            eff.power_source = simulated.power_source;
            used_sim = true;
        } else if (real_hardware.available) {
            eff.power_source = real_hardware.power_source;
            used_real = true;
        } else {
            eff.power_source = "unknown";
        }

        // Battery percent
        if (simulated.active && simulated.has_battery_percent) {
            eff.battery_percent = simulated.battery_percent;
            used_sim = true;
        } else if (real_hardware.available && real_hardware.battery_percent >= 0) {
            eff.battery_percent = real_hardware.battery_percent;
            used_real = true;
        } else {
            eff.battery_percent = -1;
        }

        // Low battery
        if (simulated.active && simulated.has_low_battery_override) {
            eff.low_battery = simulated.low_battery_override && (eff.power_source != "ac");
            used_sim = true;
        } else {
            eff.low_battery = (eff.power_source != "ac") &&
                              (eff.battery_percent >= 0) &&
                              (eff.battery_percent <= policy.low_battery_threshold);
        }

        // Thermal
        if (simulated.active && simulated.has_thermal) {
            eff.thermal_level = simulated.thermal_level;
            eff.thermal_celsius = simulated.thermal_celsius;
            used_sim = true;
        } else if (real_hardware.thermal_available) {
            eff.thermal_level = real_hardware.thermal_level;
            eff.thermal_celsius = real_hardware.thermal_celsius;
            used_real = true;
        } else {
            eff.thermal_level = "unknown";
            eff.thermal_celsius = -1.0;
        }
        eff.thermal_limited = thermal_level_blocks_execution(eff.thermal_level, policy.thermal_pause_level);

        if (used_real && used_sim) {
            eff.telemetry_origin = "mixed_real_and_simulated";
        } else if (used_sim) {
            eff.telemetry_origin = "vm_simulated";
        } else if (used_real) {
            eff.telemetry_origin = "real_hardware";
        } else {
            eff.telemetry_origin = "unavailable";
        }

        eff.background_execution_guaranteed = real_hardware.background_execution_guaranteed && !used_sim;
        eff.guarantee_note = real_hardware.guarantee_note;
        if (used_sim) {
            eff.guarantee_note =
                "当前调度状态包含 VM 模拟事件（与真实硬件数据分列）；"
                "模拟验证仅检验状态机与任务检查点，不能替代真实设备后台续航，亦无法保证系统不中断后台任务。";
        }

        std::ostringstream ss;
        ss << (eff.screen_locked ? "已锁屏" : "已解锁");
        if (eff.system_suspended) ss << " · 系统休眠中";
        ss << " · " << power_source_zh(eff.power_source);
        if (eff.battery_percent >= 0) ss << " " << eff.battery_percent << "%";
        if (eff.low_battery) ss << "（低电量保护）";
        if (eff.thermal_level != "unknown" && eff.thermal_level != "normal") {
            ss << " · " << thermal_level_zh(eff.thermal_level);
        }
        if (!policy.background_continue_enabled) {
            ss << " · 后台续跑已关闭(Undo)";
        }
        eff.summary_zh = ss.str();
        return eff;
    }

    // Pure, deterministic scheduling policy evaluation for a single task.
    ScheduleDecision evaluate_task(bool task_run_to_completion, bool currently_in_build_or_test) const {
        EffectivePowerState eff = compute_effective();
        ScheduleDecision d;

        // 1. System suspend overrides EVERYTHING, including single-task run_to_completion.
        if (eff.system_suspended) {
            d.kind = ScheduleDecisionKind::SuspendImmediately;
            d.pause_reason_code = "system_suspend";
            d.pause_reason = task_run_to_completion
                                 ? "系统进入强制休眠：『跑到完成』例外已服从系统休眠限制并保存检查点，未重放旧步骤。"
                                 : "系统进入强制休眠：已保存任务检查点并暂停执行，已完成步骤不会重复提交。";
            d.resume_hint = "唤醒系统并解锁后点击「恢复任务」从检查点继续";
            d.overridden_run_to_completion = task_run_to_completion;
            return d;
        }

        // 2. Real/effective low battery overrides EVERYTHING, including run_to_completion.
        if (eff.low_battery) {
            d.kind = ScheduleDecisionKind::PauseImmediately;
            d.pause_reason_code = "low_battery";
            std::string pct = (eff.battery_percent >= 0)
                                  ? (std::to_string(eff.battery_percent) + "%")
                                  : "低电量";
            d.pause_reason = task_run_to_completion
                                 ? ("设备低电量保护（电量 " + pct + " ≤ 阈值 " +
                                    std::to_string(policy.low_battery_threshold) +
                                    "%）：『跑到完成』例外已服从硬件低电量限制并暂停。")
                                 : ("设备低电量保护（电量 " + pct + " ≤ 阈值 " +
                                    std::to_string(policy.low_battery_threshold) +
                                    "%）：已保存检查点并暂停任务。");
            d.resume_hint = "接入电源后自动续跑（或充电高于阈值后手动恢复）";
            d.overridden_run_to_completion = task_run_to_completion;
            return d;
        }

        // 3. Thermal limit overrides EVERYTHING, including run_to_completion.
        if (eff.thermal_limited) {
            d.kind = ScheduleDecisionKind::PauseImmediately;
            d.pause_reason_code = "thermal_limit";
            std::string temp_str = (eff.thermal_celsius > 0)
                                       ? (std::to_string(static_cast<int>(std::llround(eff.thermal_celsius))) + "°C")
                                       : eff.thermal_level;
            d.pause_reason = task_run_to_completion
                                 ? ("设备温控保护（" + temp_str + "）：『跑到完成』例外已服从温度限制并暂停，保护设备。")
                                 : ("设备温控保护（" + temp_str + "）：已保存检查点并暂停任务。");
            d.resume_hint = "待设备降温至正常范围后点击「恢复任务」继续";
            d.overridden_run_to_completion = task_run_to_completion;
            return d;
        }

        // 4. Undo switch: background continuation disabled on screen lock (even on AC or run_to_completion).
        if (eff.screen_locked && !policy.background_continue_enabled) {
            d.kind = currently_in_build_or_test ? ScheduleDecisionKind::DrainCurrentThenPauseNext
                                                : ScheduleDecisionKind::PauseImmediately;
            d.pause_reason_code = "background_disabled";
            d.pause_reason = "后台续跑已关闭（Undo）：锁屏时已保留检查点并暂停后台续跑，不自动提交下一轮。";
            d.resume_hint = "解锁后点击「手动恢复」从检查点继续，或重新开启后台续跑";
            d.overridden_run_to_completion = task_run_to_completion;
            return d;
        }

        // 5. Screen locked while on battery (or unknown power treated conservatively as battery unless AC):
        if (eff.screen_locked && eff.power_source != "ac") {
            if (task_run_to_completion) {
                d.kind = ScheduleDecisionKind::AllowContinue;
                return d;
            }
            d.kind = currently_in_build_or_test ? ScheduleDecisionKind::DrainCurrentThenPauseNext
                                                : ScheduleDecisionKind::PauseImmediately;
            d.pause_reason_code = "battery_screen_locked";
            d.pause_reason =
                "电池供电且已锁屏：已收尾当前编译与测试并保存检查点，暂停下一轮（单任务可单独开启『跑到完成』）。";
            d.resume_hint = "接入电源后自动续跑，或解锁后点击「恢复任务」继续下一轮";
            return d;
        }

        // 6. Unlocked (not suspended/low-battery/thermal) OR plugged into AC with background continue enabled.
        d.kind = ScheduleDecisionKind::AllowContinue;
        return d;
    }

    void append_event(const std::string& origin,
                      const std::string& event_type,
                      const std::string& summary,
                      const std::vector<std::string>& affected_tasks,
                      int64_t elapsed_ms) {
        EffectivePowerState eff = compute_effective();
        PowerEventRecord rec;
        rec.seq = next_event_seq++;
        rec.timestamp_ms = power_epoch_ms();
        rec.origin = origin;
        rec.event_type = event_type;
        rec.summary = Redactor::redact(summary);
        rec.power_source = eff.power_source;
        rec.battery_percent = eff.battery_percent;
        rec.thermal_level = eff.thermal_level;
        rec.screen_locked = eff.screen_locked;
        rec.system_suspended = eff.system_suspended;
        rec.affected_tasks = affected_tasks;
        rec.elapsed_ms = elapsed_ms;
        events.push_back(std::move(rec));
        if (events.size() > 200) {
            events.erase(events.begin());
        }
    }

    Json to_json() const {
        Json j = Json::object();
        j["real_hardware"] = real_hardware.to_json();
        j["simulated"] = simulated.to_json();
        j["effective"] = compute_effective().to_json();
        j["policy"] = policy.to_json();
        j["hw_screen_locked"] = hw_screen_locked;
        j["hw_system_suspended"] = hw_system_suspended;
        j["next_event_seq"] = next_event_seq;
        Json evs = Json::array();
        for (const auto& e : events) evs.push_back(e.to_json());
        j["events"] = std::move(evs);
        return j;
    }

    static PowerRuntimeState from_json(const Json& j) {
        PowerRuntimeState s;
        if (!j.is_object()) return s;
        if (const Json* hw = j.get("real_hardware")) s.real_hardware = RealHardwarePower::from_json(*hw);
        if (const Json* sim = j.get("simulated")) s.simulated = SimulatedPowerState::from_json(*sim);
        if (const Json* pol = j.get("policy")) s.policy = PowerPolicyConfig::from_json(*pol);
        s.hw_screen_locked = j.get_bool("hw_screen_locked", false);
        s.hw_system_suspended = j.get_bool("hw_system_suspended", false);
        s.next_event_seq = j.get_int("next_event_seq", 1);
        if (const Json* evs = j.get("events")) {
            for (const auto& item : evs->as_array()) {
                s.events.push_back(PowerEventRecord::from_json(item));
            }
        }
        return s;
    }
};

class PowerStateStore {
public:
    explicit PowerStateStore(std::string state_dir, std::string sysfs_root = "/sys")
        : state_dir_(std::move(state_dir)), sysfs_root_(std::move(sysfs_root)) {}

    std::string state_path() const { return state_dir_ + "/power_state.json"; }
    std::string disabled_flag_path() const { return state_dir_ + "/background_continue.disabled"; }
    const std::string& sysfs_root() const { return sysfs_root_; }

    bool is_background_continue_flag_enabled() const {
        struct stat st {};
        return ::stat(disabled_flag_path().c_str(), &st) != 0;
    }

    void set_background_continue_flag(bool enabled) const {
        if (enabled) {
            ::unlink(disabled_flag_path().c_str());
        } else {
            power_atomic_write(disabled_flag_path(), "disabled\n", 0644);
        }
    }

    PowerRuntimeState load() const {
        PowerRuntimeState st;
        std::ifstream in(state_path());
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            Json j;
            if (Json::parse(ss.str(), j)) {
                st = PowerRuntimeState::from_json(j);
            }
        }
        st.real_hardware = RealHardwarePower::probe(sysfs_root_);
        st.policy.background_continue_enabled = is_background_continue_flag_enabled();
        return st;
    }

    bool save(const PowerRuntimeState& st) const {
        return power_atomic_write(state_path(), st.to_json().dump() + "\n", 0644);
    }

private:
    std::string state_dir_;
    std::string sysfs_root_;
};

}  // namespace ohagent

#endif
