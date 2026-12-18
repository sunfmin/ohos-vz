#ifndef OHAGENT_SELECTION_HANDOFF_H
#define OHAGENT_SELECTION_HANDOFF_H

#include "json.h"
#include "redactor.h"
#include "task_store.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct RectI {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    int x2() const { return x + w; }
    int y2() const { return y + h; }
    double cx() const { return static_cast<double>(x) + static_cast<double>(w) * 0.5; }
    double cy() const { return static_cast<double>(y) + static_cast<double>(h) * 0.5; }
    int64_t area() const {
        return (w > 0 && h > 0) ? (static_cast<int64_t>(w) * static_cast<int64_t>(h)) : 0;
    }

    bool contains_point(double px, double py) const {
        return px >= x && px <= x2() && py >= y && py <= y2();
    }

    int64_t intersection_area(const RectI& o) const {
        int ix1 = std::max(x, o.x);
        int iy1 = std::max(y, o.y);
        int ix2 = std::min(x2(), o.x2());
        int iy2 = std::min(y2(), o.y2());
        if (ix2 <= ix1 || iy2 <= iy1) return 0;
        return static_cast<int64_t>(ix2 - ix1) * static_cast<int64_t>(iy2 - iy1);
    }

    double iou(const RectI& o) const {
        int64_t inter = intersection_area(o);
        if (inter <= 0) return 0.0;
        int64_t uni = area() + o.area() - inter;
        return uni > 0 ? (static_cast<double>(inter) / static_cast<double>(uni)) : 0.0;
    }

    Json to_json() const {
        Json j = Json::object();
        j["x"] = x;
        j["y"] = y;
        j["w"] = w;
        j["h"] = h;
        return j;
    }

    static RectI from_json(const Json& j) {
        RectI r;
        r.x = static_cast<int>(j.get_int("x", 0));
        r.y = static_cast<int>(j.get_int("y", 0));
        r.w = static_cast<int>(j.get_int("w", 0));
        r.h = static_cast<int>(j.get_int("h", 0));
        return r;
    }
};

struct ControlMatch {
    std::string id;
    std::string label;
    std::string action;
    std::string source_file;
    int source_line = 0;
    RectI rect;
    int64_t overlap_area = 0;
    double iou = 0.0;
    double center_dist = 0.0;

    Json to_json() const {
        Json j = Json::object();
        j["id"] = id;
        j["label"] = label;
        j["action"] = action;
        j["source_file"] = source_file;
        j["source_line"] = source_line;
        j["rect"] = rect.to_json();
        j["overlap_area"] = overlap_area;
        j["iou"] = iou;
        return j;
    }

    static ControlMatch from_json(const Json& j) {
        ControlMatch c;
        c.id = j.get_string("id");
        c.label = j.get_string("label");
        c.action = j.get_string("action");
        c.source_file = j.get_string("source_file");
        c.source_line = static_cast<int>(j.get_int("source_line", 0));
        if (const Json* r = j.get("rect")) c.rect = RectI::from_json(*r);
        c.overlap_area = j.get_int("overlap_area", 0);
        if (const Json* v = j.get("iou")) c.iou = v->as_double(0.0);
        return c;
    }
};

struct SelectionDraft {
    std::string draft_id;
    std::string project;
    std::string repo_path;
    std::string bundle;
    std::string base_release;
    std::string base_stable;
    std::string base_role;
    std::string base_artifact_sha256;
    std::string base_git_head;
    bool base_git_dirty = false;
    int viewport_w = 0;
    int viewport_h = 0;
    int controls_vw = 0;
    int controls_vh = 0;
    std::string orientation = "portrait";
    RectI viewport_rect;
    RectI control_rect;
    bool has_match = false;
    ControlMatch matched;
    std::vector<std::string> overlapping_ids;
    std::string source_snippet;
    std::string timer_status;
    std::string clock;
    std::string theme;
    std::string primary_align;
    std::string target_task_id;
    std::string evidence_summary_zh;
    int64_t created_at = 0;

    Json to_json() const {
        Json j = Json::object();
        j["draft_id"] = draft_id;
        j["project"] = project;
        j["repo_path"] = repo_path;
        j["bundle"] = bundle;
        j["base_release"] = base_release;
        j["base_stable"] = base_stable;
        j["base_role"] = base_role;
        j["base_artifact_sha256"] = base_artifact_sha256;
        j["base_git_head"] = base_git_head;
        j["base_git_dirty"] = base_git_dirty;
        j["viewport_w"] = viewport_w;
        j["viewport_h"] = viewport_h;
        j["controls_vw"] = controls_vw;
        j["controls_vh"] = controls_vh;
        j["orientation"] = orientation;
        j["viewport_rect"] = viewport_rect.to_json();
        j["control_rect"] = control_rect.to_json();
        j["has_match"] = has_match;
        if (has_match) j["matched_control"] = matched.to_json();
        Json ov = Json::array();
        for (const auto& id : overlapping_ids) ov.push_back(id);
        j["overlapping_ids"] = std::move(ov);
        j["source_snippet"] = Redactor::redact(source_snippet);
        j["timer_status"] = timer_status;
        j["clock"] = clock;
        j["theme"] = theme;
        j["primary_align"] = primary_align;
        j["target_task_id"] = target_task_id;
        j["evidence_summary_zh"] = Redactor::redact(evidence_summary_zh);
        j["created_at"] = created_at;
        return j;
    }
};

class SelectionHandoff {
public:
    static RectI normalize_rect(RectI r) {
        if (r.w < 0) {
            r.x += r.w;
            r.w = -r.w;
        }
        if (r.h < 0) {
            r.y += r.h;
            r.h = -r.h;
        }
        return r;
    }

    static RectI map_viewport_to_controls(const RectI& raw_vp, int vp_w, int vp_h, int ctrl_vw, int ctrl_vh) {
        RectI r = normalize_rect(raw_vp);
        if (ctrl_vw <= 0 || ctrl_vh <= 0) return r;
        if (vp_w <= 0 || vp_h <= 0) {
            vp_w = ctrl_vw;
            vp_h = ctrl_vh;
        }
        double sx = static_cast<double>(ctrl_vw) / static_cast<double>(vp_w);
        double sy = static_cast<double>(ctrl_vh) / static_cast<double>(vp_h);
        int x1 = static_cast<int>(std::lround(static_cast<double>(r.x) * sx));
        int y1 = static_cast<int>(std::lround(static_cast<double>(r.y) * sy));
        int x2 = static_cast<int>(std::lround(static_cast<double>(r.x + r.w) * sx));
        int y2 = static_cast<int>(std::lround(static_cast<double>(r.y + r.h) * sy));
        x1 = std::max(0, std::min(ctrl_vw, x1));
        y1 = std::max(0, std::min(ctrl_vh, y1));
        x2 = std::max(x1, std::min(ctrl_vw, x2));
        y2 = std::max(y1, std::min(ctrl_vh, y2));
        return RectI{x1, y1, std::max(1, x2 - x1), std::max(1, y2 - y1)};
    }

    static bool resolve_selection_against_controls(const RectI& vp_rect,
                                                   int vp_w,
                                                   int vp_h,
                                                   const Json& controls_json,
                                                   RectI& mapped_rect_out,
                                                   ControlMatch& best_out,
                                                   std::vector<std::string>& overlapping_ids_out) {
        overlapping_ids_out.clear();
        best_out = ControlMatch{};
        int ctrl_vw = vp_w;
        int ctrl_vh = vp_h;
        if (const Json* vp = controls_json.get("viewport")) {
            ctrl_vw = static_cast<int>(vp->get_int("width", vp_w));
            ctrl_vh = static_cast<int>(vp->get_int("height", vp_h));
        }
        mapped_rect_out = map_viewport_to_controls(vp_rect, vp_w, vp_h, ctrl_vw, ctrl_vh);

        // Expand tiny tap boxes slightly for forgiving finger hit-testing while keeping mapped_rect_out exact.
        RectI probe = mapped_rect_out;
        if (probe.w < 12) {
            int cx = probe.x + probe.w / 2;
            probe.x = std::max(0, cx - 8);
            probe.w = 16;
        }
        if (probe.h < 12) {
            int cy = probe.y + probe.h / 2;
            probe.y = std::max(0, cy - 8);
            probe.h = 16;
        }

        const Json* ctrls = controls_json.get("controls");
        if (!ctrls || !ctrls->is_array()) return false;

        std::vector<ControlMatch> candidates;
        double probe_cx = probe.cx();
        double probe_cy = probe.cy();

        for (const auto& item : ctrls->as_array()) {
            if (!item.is_object()) continue;
            ControlMatch cm = ControlMatch::from_json(item);
            if (cm.id.empty() || cm.rect.w <= 0 || cm.rect.h <= 0) continue;
            cm.overlap_area = probe.intersection_area(cm.rect);
            cm.iou = probe.iou(cm.rect);
            double dx = cm.rect.cx() - probe_cx;
            double dy = cm.rect.cy() - probe_cy;
            cm.center_dist = std::sqrt(dx * dx + dy * dy);
            if (cm.overlap_area > 0) overlapping_ids_out.push_back(cm.id);
            candidates.push_back(std::move(cm));
        }
        if (candidates.empty()) return false;

        auto score_control = [&](const ControlMatch& c) -> double {
            double score = 0.0;
            bool center_in_ctrl = c.rect.contains_point(probe_cx, probe_cy);
            bool ctrl_center_in_probe = probe.contains_point(c.rect.cx(), c.rect.cy());
            if (c.overlap_area > 0) {
                double frac_ctrl = static_cast<double>(c.overlap_area) /
                                   static_cast<double>(std::max<int64_t>(1, c.rect.area()));
                double frac_probe = static_cast<double>(c.overlap_area) /
                                    static_cast<double>(std::max<int64_t>(1, probe.area()));
                score += 1000.0 + c.iou * 500.0 + frac_ctrl * 300.0 + frac_probe * 200.0;
                if (center_in_ctrl) score += 250.0;
                if (ctrl_center_in_probe) score += 180.0;
                score -= std::min(150.0, c.center_dist * 0.5);
                return score;
            }
            // Forgiving near-miss within 36px padding around a control edge.
            int dx = 0;
            if (probe.x2() < c.rect.x) dx = c.rect.x - probe.x2();
            else if (probe.x > c.rect.x2()) dx = probe.x - c.rect.x2();
            int dy = 0;
            if (probe.y2() < c.rect.y) dy = c.rect.y - probe.y2();
            else if (probe.y > c.rect.y2()) dy = probe.y - c.rect.y2();
            double edge_dist = std::sqrt(static_cast<double>(dx * dx + dy * dy));
            if (edge_dist <= 36.0) {
                return 200.0 - edge_dist * 4.0 - c.center_dist * 0.1;
            }
            return -1.0;
        };

        double best_score = -1.0;
        const ControlMatch* best = nullptr;
        for (const auto& c : candidates) {
            double sc = score_control(c);
            if (sc > best_score) {
                best_score = sc;
                best = &c;
            }
        }
        if (!best || best_score <= 0.0) return false;
        best_out = *best;
        return true;
    }

    static std::string extract_safe_source_snippet(const std::string& repo_dir,
                                                   const std::string& rel_file,
                                                   int source_line,
                                                   int radius = 10) {
        if (repo_dir.empty() || rel_file.empty()) return "";
        if (rel_file[0] == '/' || rel_file.find("..") != std::string::npos) return "";

        char resolved_root[PATH_MAX];
        if (!::realpath(repo_dir.c_str(), resolved_root)) return "";
        std::string root_str(resolved_root);

        std::string candidate = root_str + "/" + rel_file;
        char resolved_file[PATH_MAX];
        if (!::realpath(candidate.c_str(), resolved_file)) return "";
        std::string file_str(resolved_file);
        if (file_str.size() <= root_str.size() ||
            file_str.compare(0, root_str.size(), root_str) != 0 ||
            file_str[root_str.size()] != '/') {
            return "";
        }

        std::ifstream in(file_str);
        if (!in) return "";
        int start = std::max(1, source_line - radius);
        int end = std::max(start, source_line + radius);
        std::ostringstream oss;
        std::string line;
        int cur = 0;
        while (std::getline(in, line)) {
            ++cur;
            if (cur < start) continue;
            if (cur > end) break;
            oss << cur << ": " << line << "\n";
        }
        return Redactor::redact(oss.str());
    }

    static bool check_version_freshness(const SelectionDraft& draft,
                                        const Json& live_scene,
                                        std::string& reason_out) {
        reason_out.clear();
        std::string live_proj = live_scene.get_string("project");
        std::string live_active = live_scene.get_string("active_release");
        std::string live_stable = live_scene.get_string("stable_release");
        std::string live_sha = live_scene.get_string("artifact_sha256");

        if (!live_proj.empty() && live_proj != draft.project) {
            reason_out = "当前预览应用已切换为 " + live_proj + "（选区目标为 " + draft.project +
                         "），稳定版未替换，请重新圈选。";
            return false;
        }
        if (live_active != draft.base_release) {
            reason_out = "应用版本已过期（选区基准 " + draft.base_release + "，当前运行 " +
                         (live_active.empty() ? "未知" : live_active) +
                         "），未替换稳定版，请重新圈选。";
            return false;
        }
        if (!draft.base_stable.empty() && live_stable != draft.base_stable) {
            reason_out = "稳定版已变化（选区时稳定版 " + draft.base_stable + "，当前稳定版 " +
                         live_stable + "），未替换稳定版，请重新圈选。";
            return false;
        }
        if (!draft.base_artifact_sha256.empty() && !live_sha.empty() &&
            live_sha != draft.base_artifact_sha256) {
            reason_out = "运行产物校验和已变化，未替换稳定版，请重新圈选。";
            return false;
        }
        return true;
    }

    static std::string build_selection_prompt(const SelectionDraft& draft,
                                              const std::string& instruction) {
        std::ostringstream oss;
        oss << "用户在设备上运行的 OpenHarmony 本地样例应用中圈选了一个局部界面区域，并提出修改要求。\n\n"
            << "【用户指令】\n"
            << instruction << "\n\n"
            << "【人确认的局部界面证据】\n"
            << "- 项目: " << draft.project << "（仓库路径 " << draft.repo_path << "）\n"
            << "- 当前运行版本: " << draft.base_release << "（角色 " << draft.base_role
            << "，稳定版 " << draft.base_stable << "，git HEAD=" << draft.base_git_head
            << (draft.base_git_dirty ? " dirty" : " clean") << "）\n"
            << "- 屏幕方向与尺寸: " << draft.orientation << " " << draft.controls_vw << "x"
            << draft.controls_vh << "\n"
            << "- 选区矩形: x=" << draft.control_rect.x << ", y=" << draft.control_rect.y
            << ", w=" << draft.control_rect.w << ", h=" << draft.control_rect.h << "\n";
        if (draft.has_match) {
            oss << "- 命中控件: id=" << draft.matched.id
                << ", label=\"" << draft.matched.label << "\""
                << ", action=" << draft.matched.action
                << ", rect=(" << draft.matched.rect.x << "," << draft.matched.rect.y
                << "," << draft.matched.rect.w << "," << draft.matched.rect.h << ")\n"
                << "- 源码定位: " << draft.matched.source_file << ":" << draft.matched.source_line << "\n";
        }
        if (!draft.timer_status.empty()) {
            oss << "- 当前应用状态: timer_status=" << draft.timer_status
                << ", clock=" << draft.clock
                << ", theme=" << draft.theme
                << ", primary_align=" << draft.primary_align << "\n";
        }
        if (!draft.source_snippet.empty()) {
            oss << "\n【相关源码片段】\n" << draft.source_snippet << "\n";
        }
        oss << "【执行要求】\n"
            << "1. 仅在当前项目副本内做最小、真实的源码修改以满足用户指令，不破坏计时状态持久化（/app/state/state.json）与已有未提交编辑。\n"
            << "2. 修改后在项目目录运行 `zig build test` 验证全部单元测试与布局测试通过。\n"
            << "3. 不要执行 `git commit` 或 `git push`，完成后用简洁中文总结修改内容与测试结果。\n";
        return oss.str();
    }
};

// Lightweight pre/post workspace snapshot for safe candidate rollback.
// Restores ONLY files changed by a rejected AI turn whose content still matches the AI turn's
// post-turn fingerprint, so pre-existing uncommitted edits and manual edits are never lost.
class WorkspaceSnapshot {
public:
    static std::string file_fingerprint(const std::string& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return "";
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string data = ss.str();
        // Dual 64-bit hash + byte length for collision-free change detection.
        uint64_t h1 = 14695981039346656037ULL;
        uint64_t h2 = 0xcbf29ce484222325ULL ^ 0x9e3779b97f4a7c15ULL;
        for (size_t i = 0; i < data.size(); ++i) {
            uint8_t b = static_cast<uint8_t>(data[i]);
            h1 ^= b;
            h1 *= 1099511628211ULL;
            h2 ^= (static_cast<uint64_t>(b) + (i & 0xffu));
            h2 = (h2 << 13) | (h2 >> 51);
            h2 *= 1099511628211ULL;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%zu:%016llx%016llx",
                      data.size(),
                      static_cast<unsigned long long>(h1),
                      static_cast<unsigned long long>(h2));
        return std::string(buf);
    }

    static bool copy_file_raw(const std::string& src, const std::string& dst, mode_t mode = 0644) {
        size_t slash = dst.rfind('/');
        if (slash != std::string::npos) ensure_dir_recursive(dst.substr(0, slash), 0755);
        std::ifstream in(src, std::ios::binary);
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        return atomic_write_file(dst, ss.str(), mode);
    }

    static void scan_tree(const std::string& root,
                          const std::string& rel,
                          std::map<std::string, std::string>& files_out) {
        if (files_out.size() >= 512) return;
        std::string cur = rel.empty() ? root : (root + "/" + rel);
        DIR* dir = ::opendir(cur.c_str());
        if (!dir) return;
        struct dirent* ent;
        while ((ent = ::readdir(dir)) != nullptr) {
            std::string name = ent->d_name;
            if (name == "." || name == ".." || name == ".git" ||
                name == ".zig-cache" || name == "zig-out" ||
                name == "node_modules" || name == "dist" || name == ".venv" ||
                name == "__pycache__" || name == "target") {
                continue;
            }
            std::string child_rel = rel.empty() ? name : (rel + "/" + name);
            if (child_rel == "backend/src/static" || child_rel == "server/src/static") {
                continue;
            }
            std::string child_full = root + "/" + child_rel;
            struct stat st {};
            if (::lstat(child_full.c_str(), &st) != 0) continue;
            if (S_ISLNK(st.st_mode)) continue;
            if (S_ISDIR(st.st_mode)) {
                scan_tree(root, child_rel, files_out);
            } else if (S_ISREG(st.st_mode) && st.st_size <= 2 * 1024 * 1024) {
                files_out[child_rel] = file_fingerprint(child_full);
                if (files_out.size() >= 512) break;
            }
        }
        ::closedir(dir);
    }

    static bool capture_pre_turn(const std::string& repo_dir, const std::string& snap_dir) {
        if (!ensure_dir_recursive(snap_dir + "/pre", 0755)) return false;
        std::map<std::string, std::string> files;
        scan_tree(repo_dir, "", files);
        Json manifest = Json::object();
        Json entries = Json::object();
        for (const auto& kv : files) {
            entries[kv.first] = kv.second;
            (void)copy_file_raw(repo_dir + "/" + kv.first, snap_dir + "/pre/" + kv.first, 0644);
        }
        manifest["files"] = std::move(entries);
        return atomic_write_file(snap_dir + "/pre_manifest.json", manifest.dump() + "\n", 0644);
    }

    static bool finalize_post_turn(const std::string& repo_dir, const std::string& snap_dir) {
        std::ifstream in(snap_dir + "/pre_manifest.json");
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json pre_json;
        if (!Json::parse(ss.str(), pre_json) || !pre_json.is_object()) return false;
        const Json* pre_files = pre_json.get("files");
        if (!pre_files || !pre_files->is_object()) return false;

        std::map<std::string, std::string> post_files;
        scan_tree(repo_dir, "", post_files);

        Json post_manifest = Json::object();
        Json modified = Json::object();
        Json added = Json::object();
        Json deleted = Json::array();

        for (const auto& kv : post_files) {
            const Json* prev = pre_files->get(kv.first);
            if (!prev) {
                added[kv.first] = kv.second;
            } else if (prev->as_string() != kv.second) {
                modified[kv.first] = kv.second;
            }
        }
        for (const auto& kv : pre_files->as_object()) {
            if (post_files.find(kv.first) == post_files.end()) {
                deleted.push_back(kv.first);
            }
        }
        post_manifest["modified"] = std::move(modified);
        post_manifest["added"] = std::move(added);
        post_manifest["deleted"] = std::move(deleted);
        return atomic_write_file(snap_dir + "/post_manifest.json", post_manifest.dump() + "\n", 0644);
    }

    static bool rollback_turn_safely(const std::string& repo_dir,
                                     const std::string& snap_dir,
                                     std::vector<std::string>& restored_out,
                                     std::vector<std::string>& preserved_manual_out) {
        restored_out.clear();
        preserved_manual_out.clear();

        struct stat root_st {};
        bool have_owner = (::stat(repo_dir.c_str(), &root_st) == 0);

        std::ifstream in(snap_dir + "/post_manifest.json");
        if (!in) return false;
        std::ostringstream ss;
        ss << in.rdbuf();
        Json pm;
        if (!Json::parse(ss.str(), pm) || !pm.is_object()) return false;

        if (const Json* mod = pm.get("modified")) {
            for (const auto& kv : mod->as_object()) {
                std::string target = repo_dir + "/" + kv.first;
                std::string cur_fp = file_fingerprint(target);
                if (cur_fp != kv.second.as_string()) {
                    preserved_manual_out.push_back(kv.first);
                    continue;
                }
                struct stat cur_st {};
                mode_t mode = (::stat(target.c_str(), &cur_st) == 0) ? (cur_st.st_mode & 0777) : 0644;
                uid_t uid = (::stat(target.c_str(), &cur_st) == 0) ? cur_st.st_uid : root_st.st_uid;
                gid_t gid = (::stat(target.c_str(), &cur_st) == 0) ? cur_st.st_gid : root_st.st_gid;
                if (copy_file_raw(snap_dir + "/pre/" + kv.first, target, mode)) {
                    if (have_owner) (void)::chown(target.c_str(), uid, gid);
                    restored_out.push_back(kv.first);
                }
            }
        }

        if (const Json* add = pm.get("added")) {
            for (const auto& kv : add->as_object()) {
                std::string target = repo_dir + "/" + kv.first;
                std::string cur_fp = file_fingerprint(target);
                if (cur_fp == kv.second.as_string()) {
                    ::unlink(target.c_str());
                    restored_out.push_back(kv.first);
                } else if (!cur_fp.empty()) {
                    preserved_manual_out.push_back(kv.first);
                }
            }
        }

        if (const Json* del = pm.get("deleted")) {
            for (const auto& item : del->as_array()) {
                std::string rel = item.as_string();
                if (rel.empty()) continue;
                std::string target = repo_dir + "/" + rel;
                struct stat st {};
                if (::stat(target.c_str(), &st) != 0) {
                    if (copy_file_raw(snap_dir + "/pre/" + rel, target, 0644)) {
                        if (have_owner) (void)::chown(target.c_str(), root_st.st_uid, root_st.st_gid);
                        restored_out.push_back(rel);
                    }
                } else {
                    preserved_manual_out.push_back(rel);
                }
            }
        }
        return true;
    }
};

}  // namespace ohagent

#endif
