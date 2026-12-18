#ifndef OHAGENT_SYSTEM_CAPTURE_H
#define OHAGENT_SYSTEM_CAPTURE_H

#include "json.h"
#include "project_policy_store.h"
#include "redactor.h"
#include "selection_handoff.h"
#include "task_store.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct WindowContext {
    std::string bundle_name;
    std::string ability_name = "EntryAbility";
    std::string window_name;
    std::string window_id;
    int window_pid = 0;
    std::string app_name;
    std::string app_version;
    int display_w = 0;
    int display_h = 0;
    std::string orientation = "portrait";
    bool is_privacy_mode = false;
    bool is_protected = false;
    bool is_terminal = false;
    bool capture_permission_denied = false;
    std::string trigger_source = "shortcut";  // touch | pen | shortcut | launcher

    Json to_json() const {
        Json j = Json::object();
        j["bundle_name"] = bundle_name;
        j["ability_name"] = ability_name;
        j["window_name"] = Redactor::redact(window_name);
        j["window_id"] = window_id;
        j["app_name"] = app_name;
        j["app_version"] = app_version;
        j["display_w"] = display_w;
        j["display_h"] = display_h;
        j["orientation"] = orientation;
        j["is_privacy_mode"] = is_privacy_mode;
        j["is_protected"] = is_protected;
        j["is_terminal"] = is_terminal;
        j["capture_permission_denied"] = capture_permission_denied;
        j["trigger_source"] = trigger_source;
        return j;
    }

    static WindowContext from_json(const Json& j) {
        WindowContext w;
        w.bundle_name = j.get_string("bundle_name");
        w.ability_name = j.get_string("ability_name", "EntryAbility");
        w.window_name = j.get_string("window_name");
        w.window_id = j.get_string("window_id");
        w.app_name = j.get_string("app_name");
        w.app_version = j.get_string("app_version");
        w.display_w = static_cast<int>(j.get_int("display_w", 0));
        w.display_h = static_cast<int>(j.get_int("display_h", 0));
        w.orientation = j.get_string("orientation", (w.display_w > w.display_h) ? "landscape" : "portrait");
        w.is_privacy_mode = j.get_bool("is_privacy_mode", false);
        w.is_protected = j.get_bool("is_protected", false);
        w.is_terminal = j.get_bool("is_terminal", false);
        w.capture_permission_denied = j.get_bool("capture_permission_denied", false);
        w.trigger_source = j.get_string("trigger_source", "shortcut");
        return w;
    }
};

struct PrivacyDecision {
    bool allowed = true;
    std::string error_code;
    std::string reason_zh;

    Json to_json() const {
        Json j = Json::object();
        j["allowed"] = allowed;
        j["error_code"] = error_code;
        j["reason_zh"] = reason_zh;
        return j;
    }
};

struct ProjectBindingCandidate {
    std::string project;
    std::string project_identity;
    std::string repo_path;
    std::string branch;
    std::string matched_bundle;
    std::string match_reason;

    Json to_json() const {
        Json j = Json::object();
        j["project"] = project;
        j["project_identity"] = project_identity;
        j["repo_path"] = repo_path;
        j["branch"] = branch;
        j["matched_bundle"] = matched_bundle;
        j["match_reason"] = match_reason;
        return j;
    }
};

struct ProjectRoutingResult {
    std::string status = "unmapped";  // matched | ambiguous | unmapped
    std::string recommended_project;
    std::string recommended_mode = "ask_only";  // project | ask_only
    std::string summary_zh;
    std::vector<ProjectBindingCandidate> candidates;
    std::vector<ProjectBindingCandidate> all_projects;

    Json to_json() const {
        Json j = Json::object();
        j["status"] = status;
        j["recommended_project"] = recommended_project;
        j["recommended_mode"] = recommended_mode;
        j["summary_zh"] = summary_zh;
        Json cands = Json::array();
        for (const auto& c : candidates) cands.push_back(c.to_json());
        j["candidates"] = std::move(cands);
        Json all = Json::array();
        for (const auto& p : all_projects) all.push_back(p.to_json());
        j["all_projects"] = std::move(all);
        return j;
    }
};

struct RecentActionEntry {
    std::string id;
    std::string bundle_name;
    std::string description;
    int64_t timestamp_ms = 0;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = id;
        j["bundle_name"] = bundle_name;
        j["description"] = Redactor::redact(description);
        j["timestamp_ms"] = timestamp_ms;
        return j;
    }
};

struct RegionNodeSummary {
    std::string id;
    std::string type;
    std::string text;
    RectI bounds;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = id;
        j["type"] = type;
        j["text"] = Redactor::redact(text);
        j["bounds"] = bounds.to_json();
        return j;
    }
};

struct SystemCaptureSession {
    std::string session_id;
    std::string state = "selecting";  // selecting | ready | blocked | submitted | cancelled
    WindowContext source;
    PrivacyDecision privacy;
    std::string snapshot_path;       // temporary local-only full frame, deleted immediately after crop/cancel
    bool full_snapshot_deleted = false;
    std::string cropped_image_path;  // ONLY the explicitly selected sub-region PNG
    int crop_width = 0;
    int crop_height = 0;
    RectI viewport_rect;
    int viewport_w = 0;
    int viewport_h = 0;
    RectI screen_crop_rect;
    std::string input_modality = "touch";  // touch | pen | shortcut
    std::vector<RegionNodeSummary> region_nodes;
    bool terminal_history_excluded = false;
    bool has_control_match = false;
    ControlMatch matched_control;
    std::string source_snippet;
    std::string base_release;
    std::string base_stable;
    std::vector<RecentActionEntry> available_recent_actions;
    std::vector<std::string> confirmed_recent_actions;
    ProjectRoutingResult routing;
    std::string voice_transcript;
    std::string instruction;
    std::string selected_mode;     // project | ask_only
    std::string selected_project;
    std::string evidence_summary_zh;
    std::string submitted_task_id;
    int64_t created_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["session_id"] = session_id;
        j["state"] = state;
        j["source"] = source.to_json();
        j["privacy"] = privacy.to_json();
        j["snapshot_path"] = full_snapshot_deleted ? "" : snapshot_path;
        j["full_snapshot_deleted"] = full_snapshot_deleted;
        j["cropped_image_path"] = cropped_image_path;
        j["crop_width"] = crop_width;
        j["crop_height"] = crop_height;
        j["viewport_rect"] = viewport_rect.to_json();
        j["viewport_w"] = viewport_w;
        j["viewport_h"] = viewport_h;
        j["screen_crop_rect"] = screen_crop_rect.to_json();
        j["input_modality"] = input_modality;
        j["terminal_history_excluded"] = terminal_history_excluded;
        j["has_control_match"] = has_control_match;
        if (has_control_match) j["matched_control"] = matched_control.to_json();
        j["source_snippet"] = Redactor::redact(source_snippet);
        j["base_release"] = base_release;
        j["base_stable"] = base_stable;
        Json rnodes = Json::array();
        for (const auto& n : region_nodes) rnodes.push_back(n.to_json());
        j["region_nodes"] = std::move(rnodes);
        Json avail = Json::array();
        for (const auto& a : available_recent_actions) avail.push_back(a.to_json());
        j["available_recent_actions"] = std::move(avail);
        Json conf = Json::array();
        for (const auto& a : confirmed_recent_actions) conf.push_back(Redactor::redact(a));
        j["confirmed_recent_actions"] = std::move(conf);
        j["routing"] = routing.to_json();
        j["voice_transcript"] = Redactor::redact(voice_transcript);
        j["instruction"] = Redactor::redact(instruction);
        j["selected_mode"] = selected_mode;
        j["selected_project"] = selected_project;
        j["evidence_summary_zh"] = Redactor::redact(evidence_summary_zh);
        j["submitted_task_id"] = submitted_task_id;
        j["created_at"] = created_at;
        return j;
    }
};

class SystemCaptureEngine {
public:
    static std::string to_lower(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    static bool is_terminal_bundle(const std::string& bundle) {
        std::string b = to_lower(bundle);
        return b == "com.sunfmin.ghostty" || b.find("terminal") != std::string::npos ||
               b.find("ghostty") != std::string::npos || b.find("shell") != std::string::npos;
    }

    static bool is_sensitive_bundle_or_window(const std::string& bundle, const std::string& win_name) {
        std::string b = to_lower(bundle);
        std::string w = to_lower(win_name);
        static const char* const kSensitiveTokens[] = {
            "screenlock", "keyguard", "authwidget", "useriam", "certmanager",
            "password", "passwd", "credential", "keystore", "wallet",
            "vault", "incognito", "private_mode", "privacymode", "biometric",
            "pinentry", "secret", "secure_window"
        };
        for (const char* tok : kSensitiveTokens) {
            if (b.find(tok) != std::string::npos || w.find(tok) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    // Evaluate whether system capture is permitted on this foreground window.
    // Never bypasses OS privacy flags, sensitive windows, disabled switches, or missing permission.
    static PrivacyDecision evaluate_privacy(const WindowContext& ctx, bool system_entry_enabled) {
        PrivacyDecision d;
        if (!system_entry_enabled) {
            d.allowed = false;
            d.error_code = "system_entry_disabled";
            d.reason_zh = "全局跨应用圈选与语音入口已停用（应用内圈选与独立文本对话仍可正常使用）。";
            return d;
        }
        if (ctx.capture_permission_denied) {
            d.allowed = false;
            d.error_code = "capture_permission_denied";
            d.reason_zh = "缺少系统截屏/窗口采集权限，已拒绝捕获，系统不会绕过权限限制。";
            return d;
        }
        if (ctx.is_privacy_mode || ctx.is_protected) {
            d.allowed = false;
            d.error_code = "protected_window";
            d.reason_zh = "当前窗口已启用隐私保护（PrivacyMode / 受保护界面），系统已拒绝截屏与界面读取，不绕过限制。";
            return d;
        }
        if (is_sensitive_bundle_or_window(ctx.bundle_name, ctx.window_name)) {
            d.allowed = false;
            d.error_code = "sensitive_window";
            d.reason_zh = "当前为敏感窗口（锁屏、认证、密码或凭据界面），系统已禁止采集画面与文本。";
            return d;
        }
        d.allowed = true;
        return d;
    }

    // Parse OpenHarmony `hidumper -s WindowManagerService -a '-a'` output for focus window,
    // privacy flags, and display geometry.
    static void parse_wms_dump(const std::string& dump, WindowContext& ctx) {
        std::istringstream iss(dump);
        std::string line;
        std::string focus_id;
        while (std::getline(iss, line)) {
            if (line.find("Focus window:") != std::string::npos) {
                size_t p = line.find("Focus window:");
                std::string tail = line.substr(p + 13);
                size_t a = 0;
                while (a < tail.size() && std::isspace(static_cast<unsigned char>(tail[a]))) ++a;
                size_t b = a;
                while (b < tail.size() && std::isdigit(static_cast<unsigned char>(tail[b]))) ++b;
                if (b > a) focus_id = tail.substr(a, b - a);
            }
        }

        // Second pass: inspect table rows and detail lines for the focus window (or topmost app window).
        std::istringstream iss2(dump);
        std::string candidate_name;
        bool matched_focus_row = false;
        while (std::getline(iss2, line)) {
            if (!focus_id.empty()) {
                // Match WMS table row: WindowName DisplayId Pid WinId Type Mode Flag ZOrd Orientation [ x y w h ]
                std::istringstream ls(line);
                std::vector<std::string> toks;
                std::string t;
                while (ls >> t) toks.push_back(t);
                if (toks.size() >= 9 && toks[3] == focus_id &&
                    toks[0] != "Highlighted" && toks[0] != "DisplayId:" && toks[0] != "Focus") {
                    matched_focus_row = true;
                    ctx.window_id = focus_id;
                    ctx.window_name = toks[0];
                    ctx.window_pid = std::atoi(toks[2].c_str());
                    if (ctx.bundle_name.empty()) {
                        std::string bn = toks[0];
                        while (!bn.empty() && std::isdigit(static_cast<unsigned char>(bn.back()))) bn.pop_back();
                        if (bn.find('.') != std::string::npos) ctx.bundle_name = bn;
                    }
                    std::string low = to_lower(line);
                    if (low.find("privacy") != std::string::npos || low.find("flag_secure") != std::string::npos) {
                        ctx.is_privacy_mode = true;
                    }
                    size_t lb = line.find('[');
                    size_t rb = (lb != std::string::npos) ? line.find(']', lb) : std::string::npos;
                    if (lb != std::string::npos && rb != std::string::npos) {
                        int rx = 0, ry = 0, rw = 0, rh = 0;
                        if (std::sscanf(line.substr(lb + 1, rb - lb - 1).c_str(), "%d %d %d %d", &rx, &ry, &rw, &rh) == 4) {
                            if (rw > 0 && rh > 0 && ctx.display_w == 0) {
                                ctx.display_w = rw;
                                ctx.display_h = rh;
                            }
                        }
                    }
                }
            }
            // Parse detailed `hidumper -s WindowManagerService -a '-w <id>'` lines.
            if (line.rfind("WindowName:", 0) == 0 && ctx.window_name.empty()) {
                std::string wn = line.substr(11);
                size_t a = 0;
                while (a < wn.size() && std::isspace(static_cast<unsigned char>(wn[a]))) ++a;
                ctx.window_name = wn.substr(a);
            }
            if (line.rfind("Pid:", 0) == 0 && ctx.window_pid == 0) {
                ctx.window_pid = std::atoi(line.c_str() + 4);
            }
            if (line.rfind("WindowRect:", 0) == 0) {
                size_t lb = line.find('[');
                size_t rb = (lb != std::string::npos) ? line.find(']', lb) : std::string::npos;
                if (lb != std::string::npos && rb != std::string::npos) {
                    int rx = 0, ry = 0, rw = 0, rh = 0;
                    if (std::sscanf(line.substr(lb + 1, rb - lb - 1).c_str(), "%d, %d, %d, %d", &rx, &ry, &rw, &rh) == 4 ||
                        std::sscanf(line.substr(lb + 1, rb - lb - 1).c_str(), "%d %d %d %d", &rx, &ry, &rw, &rh) == 4) {
                        if (rw > 0 && rh > 0) {
                            ctx.display_w = rw;
                            ctx.display_h = rh;
                        }
                    }
                }
            }
            std::string low = to_lower(line);
            if (low.find("isprivacymode: 1") != std::string::npos ||
                low.find("isprivacymode: true") != std::string::npos ||
                low.find("privacymode: 1") != std::string::npos ||
                low.find("privacymode: true") != std::string::npos ||
                low.find("isprivacy: 1") != std::string::npos ||
                low.find("isprivacy: true") != std::string::npos ||
                low.find("systemprivacymode: 1") != std::string::npos ||
                low.find("systemprivacymode: true") != std::string::npos) {
                ctx.is_privacy_mode = true;
            }
            if (!matched_focus_row && candidate_name.empty() && line.find("com.") != std::string::npos) {
                std::istringstream ls(line);
                std::string first;
                if (ls >> first && first.rfind("com.", 0) == 0 &&
                    first.find("sceneboard") == std::string::npos &&
                    first.find("systemui") == std::string::npos &&
                    first.find("com.sunfmin.capture") == std::string::npos) {
                    candidate_name = first;
                }
            }
        }
        if (ctx.window_name.empty() && !candidate_name.empty()) {
            ctx.window_name = candidate_name;
            if (ctx.bundle_name.empty()) {
                std::string bn = candidate_name;
                while (!bn.empty() && std::isdigit(static_cast<unsigned char>(bn.back()))) bn.pop_back();
                ctx.bundle_name = bn;
            }
        }
        if (ctx.display_w > 0 && ctx.display_h > 0) {
            ctx.orientation = (ctx.display_w > ctx.display_h) ? "landscape" : "portrait";
        }
        ctx.is_terminal = ctx.is_terminal || is_terminal_bundle(ctx.bundle_name);
    }

    // Parse OpenHarmony `aa dump -a` output to extract foreground bundle & ability name.
    static void parse_aa_dump(const std::string& dump, WindowContext& ctx) {
        std::istringstream iss(dump);
        std::string line;
        std::string cur_bundle;
        std::string cur_ability;
        std::string cur_state;
        auto commit_block = [&]() {
            if (cur_bundle.empty()) return;
            if (cur_bundle == "com.sunfmin.capture" || cur_bundle == "com.ohos.sceneboard" ||
                cur_bundle == "com.ohos.systemui") {
                return;
            }
            if (cur_state == "FOREGROUND" || cur_state == "ACTIVE") {
                ctx.bundle_name = cur_bundle;
                if (!cur_ability.empty()) ctx.ability_name = cur_ability;
            }
        };
        while (std::getline(iss, line)) {
            if (line.find("Mission ID #") != std::string::npos || line.find("AbilityRecord ID #") != std::string::npos) {
                commit_block();
                cur_bundle.clear();
                cur_ability.clear();
                cur_state.clear();
            }
            auto extract_bracket = [&](const std::string& key) -> std::string {
                size_t p = line.find(key);
                if (p == std::string::npos) return "";
                size_t lb = line.find('[', p + key.size());
                size_t rb = (lb != std::string::npos) ? line.find(']', lb + 1) : std::string::npos;
                if (lb != std::string::npos && rb != std::string::npos) {
                    return line.substr(lb + 1, rb - lb - 1);
                }
                return "";
            };
            std::string bn = extract_bracket("bundle name");
            if (!bn.empty()) cur_bundle = bn;
            std::string mn = extract_bracket("main name");
            if (!mn.empty()) cur_ability = mn;
            std::string ab = extract_bracket("ability name");
            if (!ab.empty() && cur_ability.empty()) cur_ability = ab;
            std::string st = extract_bracket("state");
            if (!st.empty()) cur_state = st;
        }
        commit_block();
        ctx.is_terminal = ctx.is_terminal || is_terminal_bundle(ctx.bundle_name);
    }

    // Parse OpenHarmony `bm dump -n <bundle>` JSON output for versionName/versionCode.
    static std::string parse_bm_version(const std::string& dump) {
        size_t idx = dump.find('{');
        if (idx == std::string::npos) return "";
        Json j;
        if (!Json::parse(dump.substr(idx), j) || !j.is_object()) return "";
        std::string vname = j.get_string("versionName");
        int64_t vcode = j.get_int("versionCode", 0);
        if (vname.empty()) {
            if (const Json* ai = j.get("applicationInfo")) {
                vname = ai->get_string("versionName");
                if (vcode == 0) vcode = ai->get_int("versionCode", 0);
            }
        }
        if (vname.empty()) return "";
        if (vcode > 0) return vname + " (" + std::to_string(vcode) + ")";
        return vname;
    }

    static bool parse_bounds_str(const std::string& s, RectI& out) {
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        if (std::sscanf(s.c_str(), "[%d,%d][%d,%d]", &x1, &y1, &x2, &y2) != 4) return false;
        if (x2 <= x1 || y2 <= y1) return false;
        out = RectI{x1, y1, x2 - x1, y2 - y1};
        return true;
    }

    // Validate and map a user-drawn selection rectangle from overlay viewport coordinates
    // to display pixel coordinates. Rejects empty selections and accidental full-screen captures.
    static bool map_and_validate_crop(const RectI& raw_vp_rect,
                                      int vp_w,
                                      int vp_h,
                                      int screen_w,
                                      int screen_h,
                                      RectI& screen_crop_out,
                                      std::string& error_code_out,
                                      std::string& error_msg_out,
                                      bool allow_large_explicit = false) {
        error_code_out.clear();
        error_msg_out.clear();
        RectI norm = SelectionHandoff::normalize_rect(raw_vp_rect);
        if (norm.w < 8 || norm.h < 8) {
            error_code_out = "missing_selection";
            error_msg_out = "请用触控或手写笔明确圈选需要关注的局部区域（不会默认上传全屏）。";
            return false;
        }
        if (screen_w <= 0 || screen_h <= 0) {
            screen_w = std::max(1, vp_w);
            screen_h = std::max(1, vp_h);
        }
        screen_crop_out = SelectionHandoff::map_viewport_to_controls(norm, vp_w, vp_h, screen_w, screen_h);
        if (screen_crop_out.w < 12 || screen_crop_out.h < 12) {
            error_code_out = "selection_too_small";
            error_msg_out = "所选区域过小，请重新圈选明确区域。";
            return false;
        }
        int64_t screen_area = static_cast<int64_t>(screen_w) * static_cast<int64_t>(screen_h);
        int64_t crop_area = screen_crop_out.area();
        if (!allow_large_explicit && screen_area > 0 &&
            static_cast<double>(crop_area) / static_cast<double>(screen_area) >= 0.92) {
            error_code_out = "fullscreen_disallowed";
            error_msg_out = "默认不允许上传全屏，请仅圈选需要 AI 查看的局部区域。";
            return false;
        }
        return true;
    }

    // Extract ONLY UI nodes strictly inside `crop_rect` from an OpenHarmony `uitest dumpLayout` tree.
    // Guarantees:
    //  1. Nodes outside `crop_rect` (out-of-region private text) are NEVER included.
    //  2. Password / masked inputs are NEVER included.
    //  3. For terminal windows (e.g. Ghostty), layout text/history is NEVER extracted.
    //  4. All extracted strings are passed through Redactor::redact().
    static void extract_region_nodes(const Json& layout_tree,
                                     const RectI& crop_rect,
                                     bool is_terminal,
                                     std::vector<RegionNodeSummary>& out) {
        out.clear();
        if (is_terminal || !layout_tree.is_object()) return;
        walk_layout_node(layout_tree, crop_rect, out, 0);
    }

    // Minimal self-contained uncompressed/stored or standard-check PNG/PPM/BMP-free crop helper
    // for RGBA raw buffers AND a pure-C++ PNG encoder (CRC32 + Adler32 + uncompressed zlib blocks)
    // so offline tests and on-device fallback can write real, valid PNG files with zero dependencies!
    static uint32_t crc32_compute(const uint8_t* data, size_t len) {
        uint32_t crc = 0xffffffffu;
        for (size_t i = 0; i < len; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 1u) ? ((crc >> 1) ^ 0xedb88320u) : (crc >> 1);
            }
        }
        return crc ^ 0xffffffffu;
    }

    static uint32_t adler32_compute(const uint8_t* data, size_t len) {
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < len; ++i) {
            a = (a + data[i]) % 65521u;
            b = (b + a) % 65521u;
        }
        return (b << 16) | a;
    }

    static void push_be32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>(v & 0xffu));
    }

    static void append_png_chunk(std::vector<uint8_t>& png, const char type[4], const std::vector<uint8_t>& payload) {
        push_be32(png, static_cast<uint32_t>(payload.size()));
        size_t start = png.size();
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), payload.begin(), payload.end());
        uint32_t crc = crc32_compute(png.data() + start, 4 + payload.size());
        push_be32(png, crc);
    }

    static bool write_rgba_png(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba) {
        if (w <= 0 || h <= 0 || rgba.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return false;
        std::vector<uint8_t> raw;
        size_t stride = static_cast<size_t>(w) * 4;
        raw.reserve(static_cast<size_t>(h) * (stride + 1));
        for (int y = 0; y < h; ++y) {
            raw.push_back(0);  // filter type None
            const uint8_t* row = rgba.data() + static_cast<size_t>(y) * stride;
            raw.insert(raw.end(), row, row + stride);
        }

        // Valid RFC 1950 zlib stream using stored deflate blocks (max 65535 bytes per block).
        std::vector<uint8_t> zstream;
        zstream.push_back(0x78);
        zstream.push_back(0x01);
        size_t off = 0;
        while (off < raw.size()) {
            size_t chunk = std::min<size_t>(65535, raw.size() - off);
            bool final_blk = (off + chunk == raw.size());
            zstream.push_back(final_blk ? 0x01 : 0x00);
            uint16_t len16 = static_cast<uint16_t>(chunk);
            uint16_t nlen16 = static_cast<uint16_t>(~len16);
            zstream.push_back(static_cast<uint8_t>(len16 & 0xffu));
            zstream.push_back(static_cast<uint8_t>((len16 >> 8) & 0xffu));
            zstream.push_back(static_cast<uint8_t>(nlen16 & 0xffu));
            zstream.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xffu));
            zstream.insert(zstream.end(), raw.begin() + static_cast<std::ptrdiff_t>(off),
                           raw.begin() + static_cast<std::ptrdiff_t>(off + chunk));
            off += chunk;
        }
        push_be32(zstream, adler32_compute(raw.data(), raw.size()));

        std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
        std::vector<uint8_t> ihdr;
        push_be32(ihdr, static_cast<uint32_t>(w));
        push_be32(ihdr, static_cast<uint32_t>(h));
        ihdr.push_back(8);  // bit depth
        ihdr.push_back(6);  // RGBA
        ihdr.push_back(0);
        ihdr.push_back(0);
        ihdr.push_back(0);
        append_png_chunk(png, "IHDR", ihdr);
        append_png_chunk(png, "IDAT", zstream);
        append_png_chunk(png, "IEND", {});

        std::string bytes(reinterpret_cast<const char*>(png.data()), png.size());
        return atomic_write_file(path, bytes, 0600);
    }

    // Read PNG dimensions from IHDR header (returns true iff valid PNG).
    static bool read_png_dimensions(const std::string& path, int& w_out, int& h_out) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        uint8_t hdr[24];
        in.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        if (in.gcount() < 24) return false;
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
        if (std::memcmp(hdr, sig, 8) != 0 || std::memcmp(hdr + 12, "IHDR", 4) != 0) return false;
        w_out = static_cast<int>((uint32_t(hdr[16]) << 24) | (uint32_t(hdr[17]) << 16) |
                                 (uint32_t(hdr[18]) << 8) | uint32_t(hdr[19]));
        h_out = static_cast<int>((uint32_t(hdr[20]) << 24) | (uint32_t(hdr[21]) << 16) |
                                 (uint32_t(hdr[22]) << 8) | uint32_t(hdr[23]));
        return w_out > 0 && h_out > 0;
    }

    // Crop a stored-PNG (or raw RGBA buffer) strictly to `crop` rectangle.
    static bool crop_rgba_buffer(const std::vector<uint8_t>& src_rgba,
                                 int src_w,
                                 int src_h,
                                 const RectI& crop,
                                 std::vector<uint8_t>& dst_rgba,
                                 int& dst_w,
                                 int& dst_h) {
        if (src_w <= 0 || src_h <= 0) return false;
        int x1 = std::max(0, std::min(src_w, crop.x));
        int y1 = std::max(0, std::min(src_h, crop.y));
        int x2 = std::max(x1, std::min(src_w, crop.x2()));
        int y2 = std::max(y1, std::min(src_h, crop.y2()));
        dst_w = x2 - x1;
        dst_h = y2 - y1;
        if (dst_w <= 0 || dst_h <= 0) return false;
        dst_rgba.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4);
        for (int y = 0; y < dst_h; ++y) {
            const uint8_t* src_row = src_rgba.data() +
                                     (static_cast<size_t>(y1 + y) * static_cast<size_t>(src_w) + static_cast<size_t>(x1)) * 4;
            uint8_t* dst_row = dst_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(dst_w) * 4;
            std::memcpy(dst_row, src_row, static_cast<size_t>(dst_w) * 4);
        }
        return true;
    }

    // Parse bundleName from an OpenHarmony AppScope/app.json5 file (tolerant of JSON5 comments/trailing commas).
    static std::string extract_bundle_from_app_json5(const std::string& path) {
        std::ifstream in(path);
        if (!in) return "";
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        size_t pos = content.find("\"bundleName\"");
        if (pos == std::string::npos) pos = content.find("bundleName");
        if (pos == std::string::npos) return "";
        size_t colon = content.find(':', pos);
        if (colon == std::string::npos) return "";
        size_t q1 = content.find_first_of("\"'", colon + 1);
        if (q1 == std::string::npos) return "";
        char q = content[q1];
        size_t q2 = content.find(q, q1 + 1);
        if (q2 == std::string::npos || q2 <= q1 + 1) return "";
        return content.substr(q1 + 1, q2 - q1 - 1);
    }

    // Parse `.ohdev/app.json` (optional project->bundle binding metadata).
    static std::vector<std::string> extract_bundles_from_ohdev_app(const std::string& path) {
        std::vector<std::string> out;
        std::ifstream in(path);
        if (!in) return out;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json j;
        if (!Json::parse(ss.str(), j) || !j.is_object()) return out;
        std::string primary = j.get_string("bundle");
        if (!primary.empty()) out.push_back(primary);
        std::string bn = j.get_string("bundleName");
        if (!bn.empty() && bn != primary) out.push_back(bn);
        if (const Json* arr = j.get("bundles")) {
            for (const auto& item : arr->as_array()) {
                std::string s = item.as_string();
                if (!s.empty()) out.push_back(s);
            }
        }
        return out;
    }

    // Route a foreground OpenHarmony app to local source projects cleanly:
    //  - Unique match -> status = "matched"
    //  - 2+ matches   -> status = "ambiguous" (must ask user explicitly!)
    //  - 0 matches    -> status = "unmapped" (let user explicitly pick project OR ask_only)
    static ProjectRoutingResult route_project(const WindowContext& ctx,
                                              const std::vector<ProjectBindingCandidate>& all_projects,
                                              const std::map<std::string, std::vector<std::string>>& project_bundles,
                                              const std::string& active_preview_project) {
        ProjectRoutingResult res;
        res.all_projects = all_projects;

        std::vector<ProjectBindingCandidate> matches;
        for (const auto& p : all_projects) {
            auto it = project_bundles.find(p.project);
            bool direct_bundle_hit = false;
            if (it != project_bundles.end()) {
                for (const auto& b : it->second) {
                    if (!ctx.bundle_name.empty() && b == ctx.bundle_name) {
                        direct_bundle_hit = true;
                        break;
                    }
                }
            }
            if (direct_bundle_hit) {
                ProjectBindingCandidate c = p;
                c.matched_bundle = ctx.bundle_name;
                c.match_reason = "应用包名 " + ctx.bundle_name + " 匹配项目 " + p.project;
                matches.push_back(std::move(c));
            }
        }

        // For `com.sunfmin.preview`, if exactly one project is bound or one matches active_preview_project
        // while no other project explicitly claims the same bundle, disambiguate only if unique.
        if (matches.empty() && ctx.bundle_name == "com.sunfmin.preview" && !active_preview_project.empty()) {
            for (const auto& p : all_projects) {
                if (p.project == active_preview_project) {
                    ProjectBindingCandidate c = p;
                    c.matched_bundle = ctx.bundle_name;
                    c.match_reason = "当前预览宿主正在运行项目 " + p.project;
                    matches.push_back(std::move(c));
                }
            }
        }

        res.candidates = matches;
        if (matches.size() == 1) {
            res.status = "matched";
            res.recommended_project = matches[0].project;
            res.recommended_mode = "project";
            res.summary_zh = "已匹配本地项目「" + matches[0].project + "」（分支 " + matches[0].branch +
                             "），发送前可切换项目或改用「只提问」。";
        } else if (matches.size() > 1) {
            res.status = "ambiguous";
            res.recommended_project.clear();
            res.recommended_mode.clear();
            res.summary_zh = "检测到 " + std::to_string(matches.size()) +
                             " 个候选项目同时匹配 " + ctx.bundle_name +
                             "，存在跨项目歧义，请明确选择收件项目或选择「只提问」。";
        } else {
            res.status = "unmapped";
            res.recommended_project.clear();
            res.recommended_mode = "ask_only";
            res.summary_zh = "当前应用（" +
                             (ctx.bundle_name.empty() ? "未知应用" : ctx.bundle_name) +
                             "）未找到对应本地源码项目，可明确指定收件项目或选择「只提问（不修改代码）」。";
        }
        return res;
    }

    static std::string build_system_capture_prompt(const SystemCaptureSession& sess,
                                                   const std::string& mode,
                                                   const std::string& target_project,
                                                   const std::string& instruction) {
        std::ostringstream oss;
        if (mode == "ask_only") {
            oss << "用户通过 OpenHarmony 系统级圈选与语音入口，对运行中的应用局部区域提出问题（仅提问模式）。\n\n";
        } else {
            oss << "用户通过 OpenHarmony 系统级圈选与语音入口，指出了运行中的应用局部问题并确认交接给项目「"
                << target_project << "」。\n\n";
        }
        oss << "【用户问题描述】\n" << Redactor::redact(instruction) << "\n\n";
        oss << "【经用户确认的局部证据（仅含裁剪选区，不含全屏与终端历史）】\n"
            << "- 来源应用: " << (sess.source.app_name.empty() ? sess.source.bundle_name : sess.source.app_name)
            << " (" << sess.source.bundle_name << " / " << sess.source.ability_name << ")\n";
        if (!sess.source.app_version.empty()) {
            oss << "- 应用版本: " << sess.source.app_version << "\n";
        }
        if (!sess.base_release.empty()) {
            oss << "- 预览发布版本: " << sess.base_release << "（稳定版 " << sess.base_stable << "）\n";
        }
        oss << "- 输入方式: " << sess.input_modality
            << " · 屏幕方向与尺寸: " << sess.source.orientation << " "
            << sess.source.display_w << "x" << sess.source.display_h << "\n"
            << "- 裁剪选区矩形: x=" << sess.screen_crop_rect.x << ", y=" << sess.screen_crop_rect.y
            << ", w=" << sess.screen_crop_rect.w << ", h=" << sess.screen_crop_rect.h << "\n";
        if (sess.terminal_history_excluded) {
            oss << "- 隐私边界: 来源为终端窗口，已严格排除终端历史、滚动缓冲与输入法上下文。\n";
        }
        if (sess.has_control_match) {
            oss << "- 命中控件: id=" << sess.matched_control.id
                << ", label=\"" << Redactor::redact(sess.matched_control.label) << "\""
                << ", source=" << sess.matched_control.source_file << ":" << sess.matched_control.source_line << "\n";
        }
        if (!sess.region_nodes.empty()) {
            oss << "- 选区内可见元素（已剔除区域外内容）:\n";
            size_t limit = std::min<size_t>(sess.region_nodes.size(), 12);
            for (size_t i = 0; i < limit; ++i) {
                const auto& n = sess.region_nodes[i];
                oss << "  * [" << n.type << (n.id.empty() ? "" : (" #" + n.id)) << "] \""
                    << Redactor::redact(n.text) << "\" (" << n.bounds.x << "," << n.bounds.y
                    << " " << n.bounds.w << "x" << n.bounds.h << ")\n";
            }
        }
        if (!sess.confirmed_recent_actions.empty()) {
            oss << "- 经用户确认附带的最近操作:\n";
            for (const auto& act : sess.confirmed_recent_actions) {
                oss << "  * " << Redactor::redact(act) << "\n";
            }
        }
        if (!sess.source_snippet.empty() && mode != "ask_only") {
            oss << "\n【相关源码片段】\n" << Redactor::redact(sess.source_snippet) << "\n";
        }
        if (mode == "ask_only") {
            oss << "\n【执行要求】\n"
                << "1. 本次为「只提问」模式，严禁修改任何文件、严禁执行写入或网络外发命令。\n"
                << "2. 仅依据裁剪选区图片与上述经确认证据，用简洁中文直接回答用户问题或给出排查建议。\n";
        } else {
            oss << "\n【执行要求】\n"
                << "1. 仅在项目「" << target_project << "」的当前非特权工作区内分析或做最小真实修复。\n"
                << "2. 不要执行 git commit 或 git push，不要越权访问其他项目。\n"
                << "3. 完成后用简洁中文总结定位结论、改动与真实测试结果。\n";
        }
        return oss.str();
    }

private:
    static void walk_layout_node(const Json& node,
                                 const RectI& crop_rect,
                                 std::vector<RegionNodeSummary>& out,
                                 int depth) {
        if (depth > 32 || out.size() >= 32) return;
        const Json* attrs = node.get("attributes");
        const Json* children = node.get("children");
        bool has_children = (children && children->is_array() && !children->as_array().empty());

        if (attrs && attrs->is_object()) {
            std::string bstr = attrs->get_string("bounds");
            std::string text = attrs->get_string("text");
            std::string type = attrs->get_string("type");
            std::string id = attrs->get_string("id");
            std::string pwd = to_lower(attrs->get_string("password"));
            std::string input_type = to_lower(attrs->get_string("inputType"));
            bool is_password = (pwd == "true" || input_type.find("password") != std::string::npos);

            RectI nb;
            if (!is_password && !text.empty() && parse_bounds_str(bstr, nb)) {
                int64_t inter = crop_rect.intersection_area(nb);
                if (inter > 0) {
                    bool center_inside = crop_rect.contains_point(nb.cx(), nb.cy());
                    double frac_node = static_cast<double>(inter) /
                                       static_cast<double>(std::max<int64_t>(1, nb.area()));
                    // Strict inclusion: node center must lie inside crop OR >= 35% of node inside crop.
                    // Prevents parent containers or adjacent out-of-region private text from leaking!
                    if (center_inside || frac_node >= 0.35) {
                        RegionNodeSummary s;
                        s.id = id;
                        s.type = type;
                        s.text = Redactor::redact(text);
                        s.bounds = nb;
                        out.push_back(std::move(s));
                    }
                }
            }
        }
        if (has_children) {
            for (const auto& ch : children->as_array()) {
                if (ch.is_object()) walk_layout_node(ch, crop_rect, out, depth + 1);
            }
        }
    }
};

}  // namespace ohagent

#endif
