#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../Guest/agent/agent_service.h"
#include "../../Guest/agent/selection_handoff.h"

namespace {

std::string read_file_text(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_file_text(const std::string& path, const std::string& content, mode_t mode = 0644) {
    size_t slash = path.rfind('/');
    if (slash != std::string::npos) {
        ohagent::ensure_dir_recursive(path.substr(0, slash), 0755);
    }
    std::ofstream out(path);
    assert(out.good());
    out << content;
    out.close();
    ::chmod(path.c_str(), mode);
}

int run_cmd(const std::string& cmd) {
    int rc = std::system(cmd.c_str());
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
}

void write_controls_fixture(const std::string& path, bool landscape, const std::string& rel_id,
                            const std::string& align_str) {
    std::ostringstream oss;
    if (landscape) {
        oss << "{\n"
            << "  \"schema\": 1,\n"
            << "  \"title\": \"FOCUS TIMER\",\n"
            << "  \"release_id\": \"" << rel_id << "\",\n"
            << "  \"role\": \"stable\",\n"
            << "  \"primary_align\": \"" << align_str << "\",\n"
            << "  \"theme\": \"light\",\n"
            << "  \"timer_status\": \"running\",\n"
            << "  \"clock\": \"24:51\",\n"
            << "  \"viewport\": {\"width\": 960, \"height\": 540, \"orientation\": \"landscape\"},\n"
            << "  \"controls\": [\n"
            << "    {\"id\": \"theme_toggle\", \"label\": \"DARK\", \"action\": \"toggle_theme\", \"rect\": {\"x\": 836, \"y\": 18, \"w\": 104, \"h\": 36}, \"source_file\": \"src/ui.zig\", \"source_line\": 166},\n"
            << "    {\"id\": \"primary_action\", \"label\": \"PAUSE\", \"action\": \"toggle_run\", \"rect\": {\"x\": 510, \"y\": 286, \"w\": 220, \"h\": 54}, \"source_file\": \"src/ui.zig\", \"source_line\": 26},\n"
            << "    {\"id\": \"reset_action\", \"label\": \"RESET\", \"action\": \"reset\", \"rect\": {\"x\": 742, \"y\": 286, \"w\": 120, \"h\": 54}, \"source_file\": \"src/ui.zig\", \"source_line\": 25}\n"
            << "  ]\n"
            << "}\n";
    } else {
        oss << "{\n"
            << "  \"schema\": 1,\n"
            << "  \"title\": \"FOCUS TIMER\",\n"
            << "  \"release_id\": \"" << rel_id << "\",\n"
            << "  \"role\": \"stable\",\n"
            << "  \"primary_align\": \"" << align_str << "\",\n"
            << "  \"theme\": \"light\",\n"
            << "  \"timer_status\": \"running\",\n"
            << "  \"clock\": \"24:51\",\n"
            << "  \"viewport\": {\"width\": 540, \"height\": 960, \"orientation\": \"portrait\"},\n"
            << "  \"controls\": [\n"
            << "    {\"id\": \"theme_toggle\", \"label\": \"DARK\", \"action\": \"toggle_theme\", \"rect\": {\"x\": 412, \"y\": 18, \"w\": 104, \"h\": 36}, \"source_file\": \"src/ui.zig\", \"source_line\": 166},\n"
            << "    {\"id\": \"primary_action\", \"label\": \"PAUSE\", \"action\": \"toggle_run\", \"rect\": {\"x\": 150, \"y\": 446, \"w\": 240, \"h\": 56}, \"source_file\": \"src/ui.zig\", \"source_line\": 26},\n"
            << "    {\"id\": \"reset_action\", \"label\": \"RESET\", \"action\": \"reset\", \"rect\": {\"x\": 207, \"y\": 516, \"w\": 126, \"h\": 46}, \"source_file\": \"src/ui.zig\", \"source_line\": 25}\n"
            << "  ]\n"
            << "}\n";
    }
    write_file_text(path, oss.str());
}

void write_scene_and_current(const std::string& app_dir,
                             const std::string& active_role,
                             const std::string& stable_rel,
                             const std::string& cand_rel,
                             const std::string& sha) {
    std::string active_rel = (active_role == "candidate" && !cand_rel.empty()) ? cand_rel : stable_rel;
    std::ostringstream cur;
    cur << "{\n"
        << "  \"schema\": 1,\n"
        << "  \"project\": \"focus-timer\",\n"
        << "  \"repo\": \"/workspace/focus-timer\",\n"
        << "  \"active\": \"" << active_role << "\",\n"
        << "  \"active_release\": \"" << active_rel << "\",\n"
        << "  \"active_sha256\": \"" << sha << "\",\n"
        << "  \"stable\": \"" << stable_rel << "\",\n"
        << "  \"candidate\": \"" << cand_rel << "\",\n"
        << "  \"previous_stable\": \"\",\n"
        << "  \"last_error\": \"\",\n"
        << "  \"next_seq\": 2\n"
        << "}\n";
    write_file_text(app_dir + "/current.json", cur.str());

    std::ostringstream sc;
    sc << "{\n"
       << "  \"schema\": 1,\n"
       << "  \"project\": \"focus-timer\",\n"
       << "  \"project_uid\": 50002,\n"
       << "  \"repo_path\": \"/workspace/focus-timer\",\n"
       << "  \"bundle\": \"com.sunfmin.preview\",\n"
       << "  \"ability\": \"EntryAbility\",\n"
       << "  \"surface\": \"local-rfb\",\n"
       << "  \"active_role\": \"" << active_role << "\",\n"
       << "  \"active_release\": \"" << active_rel << "\",\n"
       << "  \"stable_release\": \"" << stable_rel << "\",\n"
       << "  \"candidate_release\": \"" << cand_rel << "\",\n"
       << "  \"previous_stable\": \"\",\n"
       << "  \"artifact_sha256\": \"" << sha << "\",\n"
       << "  \"git_head\": \"abc1234\",\n"
       << "  \"git_dirty\": false\n"
       << "}\n";
    write_file_text(app_dir + "/scene.json", sc.str());
}

// Test-only engine adapter so offline unit tests can exercise real file edits, test failures,
// network disconnects, and mid-flight stale version races without modifying the truefit codex stand-in.
class HarnessEngine : public ohagent::EngineAdapter {
public:
    std::atomic<int> call_count{0};
    std::function<ohagent::EngineTurnResult(const ohagent::EngineTurnRequest&)> handler;

    std::string engine_name() const override { return "codex"; }

    ohagent::AuthStatus check_auth(const std::string& auth_dir, bool) const override {
        ohagent::AuthStatus st;
        st.engine = "codex";
        st.version = "codex-cli 0.177.4";
        struct stat sb {};
        if (::stat((auth_dir + "/auth.json").c_str(), &sb) == 0) {
            st.configured = true;
            st.method = "api_key";
            st.summary = "已授权";
        } else {
            st.configured = false;
            st.method = "none";
            st.summary = "未授权";
        }
        return st;
    }

    ohagent::EngineTurnResult run_turn(const ohagent::EngineTurnRequest& req,
                                       std::atomic<pid_t>&,
                                       std::atomic<bool>&,
                                       const std::function<void(const ohagent::EngineEvent&)>& on_event) const override {
        const_cast<HarnessEngine*>(this)->call_count.fetch_add(1);
        if (on_event) {
            ohagent::EngineEvent ev;
            ev.type = "status";
            ev.title = "模型开始推理";
            ev.text = "分析选区证据";
            on_event(ev);
        }
        if (handler) return handler(req);
        ohagent::EngineTurnResult r;
        r.ok = true;
        r.exit_code = 0;
        r.assistant_text = "ok";
        return r;
    }
};

void write_test_ohapp_script(const std::string& path) {
    std::string script = R"SH(#!/bin/sh
set -eu
DEV_ROOT="${OHDEV_ROOT:?}"
sub="$1"
proj="${2:-focus-timer}"
app_dir="$DEV_ROOT/projects/$proj/app"
ws_dir="$DEV_ROOT/projects/$proj/workspace/focus-timer"
seq_file="$app_dir/seq.num"
[ -f "$seq_file" ] || echo 2 > "$seq_file"

read_field() {
  python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); print(d.get(sys.argv[2],""))' "$app_dir/current.json" "$1"
}

write_meta() {
  active="$1"; stable="$2"; cand="$3"; sha="$4"
  active_rel="$stable"
  [ "$active" = "candidate" ] && [ -n "$cand" ] && active_rel="$cand"
  cat > "$app_dir/current.json" <<EOF
{
  "schema": 1,
  "project": "$proj",
  "repo": "/workspace/focus-timer",
  "active": "$active",
  "active_release": "$active_rel",
  "active_sha256": "$sha",
  "stable": "$stable",
  "candidate": "$cand",
  "previous_stable": "",
  "last_error": "",
  "next_seq": 3
}
EOF
  cat > "$app_dir/scene.json" <<EOF
{
  "schema": 1,
  "project": "$proj",
  "project_uid": 50002,
  "repo_path": "/workspace/focus-timer",
  "bundle": "com.sunfmin.preview",
  "ability": "EntryAbility",
  "surface": "local-rfb",
  "active_role": "$active",
  "active_release": "$active_rel",
  "stable_release": "$stable",
  "candidate_release": "$cand",
  "previous_stable": "",
  "artifact_sha256": "$sha",
  "git_head": "abc1234",
  "git_dirty": true
}
EOF
}

case "$sub" in
  try)
    (cd "$ws_dir" && sh ./test.sh)
    seq=$(cat "$seq_file")
    echo $((seq + 1)) > "$seq_file"
    stable=$(read_field stable)
    cand=$(printf 'rel-%04d-cand000000%02d' "$seq" "$seq")
    sha=$(printf '22222222222222222222222222222222222222222222222222222222222222%02d' "$seq")
    write_meta "candidate" "$stable" "$cand" "$sha"
    printf 'release=%s active=candidate\n' "$cand"
    ;;
  keep)
    cand=$(read_field candidate)
    [ -n "$cand" ] || { echo "no candidate" >&2; exit 1; }
    sha=$(read_field active_sha256)
    write_meta "stable" "$cand" "" "$sha"
    printf 'kept=%s\n' "$cand"
    ;;
  rollback)
    stable=$(read_field stable)
    sha="1111111111111111111111111111111111111111111111111111111111111111"
    write_meta "stable" "$stable" "" "$sha"
    printf 'rolled_back=%s\n' "$stable"
    ;;
  recover)
    rm -f "$app_dir/tx.state"
    printf 'clean\n'
    ;;
  *)
    echo "unknown ohapp sub: $sub" >&2
    exit 2
    ;;
esac
)SH";
    write_file_text(path, script, 0755);
}

void test_portrait_and_landscape_same_control() {
    ohagent::Json portrait_ctrl, landscape_ctrl;
    std::string p_json = R"JSON({
      "viewport": {"width": 540, "height": 960, "orientation": "portrait"},
      "controls": [
        {"id": "theme_toggle", "label": "DARK", "action": "toggle_theme", "rect": {"x": 412, "y": 18, "w": 104, "h": 36}, "source_file": "src/ui.zig", "source_line": 166},
        {"id": "primary_action", "label": "PAUSE", "action": "toggle_run", "rect": {"x": 150, "y": 446, "w": 240, "h": 56}, "source_file": "src/ui.zig", "source_line": 26},
        {"id": "reset_action", "label": "RESET", "action": "reset", "rect": {"x": 207, "y": 516, "w": 126, "h": 46}, "source_file": "src/ui.zig", "source_line": 25}
      ]
    })JSON";
    std::string l_json = R"JSON({
      "viewport": {"width": 960, "height": 540, "orientation": "landscape"},
      "controls": [
        {"id": "theme_toggle", "label": "DARK", "action": "toggle_theme", "rect": {"x": 836, "y": 18, "w": 104, "h": 36}, "source_file": "src/ui.zig", "source_line": 166},
        {"id": "primary_action", "label": "PAUSE", "action": "toggle_run", "rect": {"x": 510, "y": 286, "w": 220, "h": 54}, "source_file": "src/ui.zig", "source_line": 26},
        {"id": "reset_action", "label": "RESET", "action": "reset", "rect": {"x": 742, "y": 286, "w": 120, "h": 54}, "source_file": "src/ui.zig", "source_line": 25}
      ]
    })JSON";
    assert(ohagent::Json::parse(p_json, portrait_ctrl));
    assert(ohagent::Json::parse(l_json, landscape_ctrl));

    // Scaled 2x portrait viewport drag (also reversed right-to-left drag) over primary_action.
    ohagent::RectI mapped_p;
    ohagent::ControlMatch match_p;
    std::vector<std::string> ov_p;
    bool ok_p = ohagent::SelectionHandoff::resolve_selection_against_controls(
        ohagent::RectI{760, 1000, -440, -100}, 1080, 1920, portrait_ctrl, mapped_p, match_p, ov_p);
    assert(ok_p);
    assert(match_p.id == "primary_action");
    assert(match_p.source_file == "src/ui.zig");
    assert(match_p.source_line == 26);

    // Scaled 2x landscape viewport circle over primary_action.
    ohagent::RectI mapped_l;
    ohagent::ControlMatch match_l;
    std::vector<std::string> ov_l;
    bool ok_l = ohagent::SelectionHandoff::resolve_selection_against_controls(
        ohagent::RectI{1000, 560, 460, 130}, 1920, 1080, landscape_ctrl, mapped_l, match_l, ov_l);
    assert(ok_l);
    assert(match_l.id == match_p.id);
    assert(match_l.action == match_p.action);
    assert(match_l.source_file == match_p.source_file);
    assert(match_l.source_line == match_p.source_line);

    // Path traversal blocked by extract_safe_source_snippet.
    assert(ohagent::SelectionHandoff::extract_safe_source_snippet("/tmp", "../etc/passwd", 1).empty());
}

void test_end_to_end_selection_handoff_matrix() {
    char tmpl[] = "/tmp/ohagent-sel-XXXXXX";
    char* tmpdir = ::mkdtemp(tmpl);
    assert(tmpdir != nullptr);
    std::string root(tmpdir);

    std::string dev_root = root + "/dev";
    std::string proj_dir = dev_root + "/projects/focus-timer";
    std::string ws_dir = proj_dir + "/workspace";
    std::string repo_dir = ws_dir + "/focus-timer";
    std::string app_dir = proj_dir + "/app";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";
    std::string ohapp_bin = dev_root + "/runtime/bin/ohapp";

    ohagent::ensure_dir_recursive(repo_dir + "/src", 0755);
    ohagent::ensure_dir_recursive(app_dir + "/preview", 0755);
    ohagent::ensure_dir_recursive(app_dir + "/state", 0755);
    write_file_text(proj_dir + "/meta", "name=focus-timer\nuid=50002\ngid=50002\n");
    write_file_text(dev_root + "/runtime/active-preview", "focus-timer\n");
    write_file_text(app_dir + "/state/state.json", "{\"status\":\"running\",\"remaining_ms\":1491000}\n");

    // Create sample repo with real git history + test script + pre-existing uncommitted user file!
    write_file_text(repo_dir + "/src/ui.zig",
                    "pub const TITLE_TEXT = \"FOCUS TIMER\";\n"
                    "pub const RESET_LABEL = \"RESET\";\n"
                    "pub const PRIMARY_BUTTON_ALIGN = .center;\n");
    write_file_text(repo_dir + "/test.sh",
                    "#!/bin/sh\ngrep -q 'PRIMARY_BUTTON_ALIGN = .' src/ui.zig || exit 1\n"
                    "grep -q 'BROKEN_SYNTAX' src/ui.zig && exit 1\necho 'ALL TESTS PASSED'\n",
                    0755);
    assert(run_cmd("git -C '" + repo_dir + "' init -b main >/dev/null 2>&1") == 0);
    assert(run_cmd("git -C '" + repo_dir + "' config user.name Dev && git -C '" + repo_dir + "' config user.email dev@local") == 0);
    assert(run_cmd("git -C '" + repo_dir + "' add . && git -C '" + repo_dir + "' commit -m init >/dev/null 2>&1") == 0);

    // Pre-existing uncommitted user edit that MUST survive all trials and rollbacks!
    write_file_text(repo_dir + "/user_notes.txt", "keep-my-uncommitted-note\n");

    const std::string sha1 = "1111111111111111111111111111111111111111111111111111111111111111";
    write_scene_and_current(app_dir, "stable", "rel-0001-111111111111", "", sha1);
    write_controls_fixture(app_dir + "/preview/controls.json", false, "rel-0001-111111111111", "center");
    write_test_ohapp_script(ohapp_bin);
    write_file_text(auth_dir + "/auth.json", "{\"auth_mode\":\"apikey\",\"OPENAI_API_KEY\":\"sk-test-local-12345678\"}\n", 0600);

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.ohapp_bin = ohapp_bin;
    cfg.direct_exec = true;

    auto engine_owned = std::make_unique<HarnessEngine>();
    HarnessEngine* engine = engine_owned.get();

    {
        ohagent::AgentService svc(cfg, std::move(engine_owned));

        // 1. Prepare selection in portrait -> cancel -> ZERO model invocations!
        ohagent::Json prep = ohagent::Json::object();
        prep["op"] = "prepare_selection";
        prep["x"] = 140;
        prep["y"] = 440;
        prep["w"] = 260;
        prep["h"] = 70;
        prep["viewport_w"] = 540;
        prep["viewport_h"] = 960;
        auto prep_r = svc.handle_request(prep);
        assert(prep_r.get_bool("ok"));
        assert(!prep_r.get_bool("model_invoked", true));
        std::string draft1 = prep_r.get("draft")->get_string("draft_id");
        assert(prep_r.get("draft")->get("matched_control")->get_string("id") == "primary_action");
        assert(engine->call_count.load() == 0);

        ohagent::Json cancel = ohagent::Json::object();
        cancel["op"] = "cancel_selection";
        cancel["draft_id"] = draft1;
        auto cancel_r = svc.handle_request(cancel);
        assert(cancel_r.get_bool("ok"));
        assert(!cancel_r.get_bool("model_invoked", true));
        assert(engine->call_count.load() == 0);

        // Submitting a cancelled draft must fail and never call the model.
        ohagent::Json bad_sub = ohagent::Json::object();
        bad_sub["op"] = "submit_selection_fix";
        bad_sub["draft_id"] = draft1;
        bad_sub["instruction"] = "把这个按钮移到左边，计时别停";
        auto bad_sub_r = svc.handle_request(bad_sub);
        assert(!bad_sub_r.get_bool("ok"));
        assert(bad_sub_r.get_string("error_code") == "draft_not_found");
        assert(engine->call_count.load() == 0);

        // 2. Round 1: prepare in landscape -> verify SAME control -> submit -> AI edits align=.left -> keep!
        write_controls_fixture(app_dir + "/preview/controls.json", true, "rel-0001-111111111111", "center");
        ohagent::Json prep_l = ohagent::Json::object();
        prep_l["op"] = "prepare_selection";
        prep_l["x"] = 500;
        prep_l["y"] = 280;
        prep_l["w"] = 240;
        prep_l["h"] = 66;
        prep_l["viewport_w"] = 960;
        prep_l["viewport_h"] = 540;
        auto prep_lr = svc.handle_request(prep_l);
        assert(prep_lr.get_bool("ok"));
        assert(prep_lr.get("draft")->get("matched_control")->get_string("id") == "primary_action");
        std::string draft2 = prep_lr.get("draft")->get_string("draft_id");

        engine->handler = [&](const ohagent::EngineTurnRequest& req) {
            assert(req.prompt.find("把这个按钮移到左边，计时别停") != std::string::npos);
            assert(req.prompt.find("primary_action") != std::string::npos);
            std::string ui = read_file_text(repo_dir + "/src/ui.zig");
            size_t pos = ui.find(".center");
            assert(pos != std::string::npos);
            ui.replace(pos, 7, ".left");
            write_file_text(repo_dir + "/src/ui.zig", ui);
            ohagent::EngineTurnResult r;
            r.ok = true;
            r.exit_code = 0;
            r.assistant_text = "已将主按钮左移并保持计时状态。";
            return r;
        };

        ohagent::Json sub1 = ohagent::Json::object();
        sub1["op"] = "submit_selection_fix";
        sub1["draft_id"] = draft2;
        sub1["instruction"] = "把这个按钮移到左边，计时别停";
        sub1["idempotency_key"] = "sel-round-1";
        auto sub1_r = svc.handle_request(sub1);
        assert(sub1_r.get_bool("ok"));
        svc.wait_idle();
        assert(engine->call_count.load() == 1);

        auto st1 = svc.handle_request(ohagent::Json::object());
        (void)st1;
        ohagent::Json prev_req = ohagent::Json::object();
        prev_req["op"] = "get_preview_status";
        auto ps1 = svc.handle_request(prev_req);
        assert(ps1.get("current")->get_string("active") == "candidate");
        std::string cand1 = ps1.get("current")->get_string("candidate");
        assert(!cand1.empty());
        assert(ps1.get("task")->get("active_handoff")->get_string("trial_status") == "candidate_ready");
        assert(ps1.get("task")->get("evidence")->get_string("git_diff").find("+.left") != std::string::npos ||
               ps1.get("task")->get("evidence")->get_string("git_diff").find(".left") != std::string::npos);

        // Keep Round 1 candidate -> becomes new stable!
        ohagent::Json keep1 = ohagent::Json::object();
        keep1["op"] = "keep_candidate";
        keep1["expected_candidate"] = cand1;
        auto keep1_r = svc.handle_request(keep1);
        assert(keep1_r.get_bool("ok"));
        assert(keep1_r.get_string("kept_release") == cand1);
        assert(read_file_text(app_dir + "/state/state.json").find("1491000") != std::string::npos);
        assert(read_file_text(repo_dir + "/user_notes.txt") == "keep-my-uncommitted-note\n");

        // 3. Round 2: Different instruction -> candidate built -> ROLLBACK -> Round 1 kept edit + user_notes + timer state ALL intact!
        write_controls_fixture(app_dir + "/preview/controls.json", true, cand1, "left");
        ohagent::Json prep3 = ohagent::Json::object();
        prep3["op"] = "prepare_selection";
        prep3["x"] = 740;
        prep3["y"] = 280;
        prep3["w"] = 130;
        prep3["h"] = 60;
        prep3["viewport_w"] = 960;
        prep3["viewport_h"] = 540;
        auto prep3_r = svc.handle_request(prep3);
        assert(prep3_r.get_bool("ok"));
        assert(prep3_r.get("draft")->get("matched_control")->get_string("id") == "reset_action");
        std::string draft3 = prep3_r.get("draft")->get_string("draft_id");

        engine->handler = [&](const ohagent::EngineTurnRequest&) {
            std::string ui = read_file_text(repo_dir + "/src/ui.zig");
            size_t pos = ui.find("\"RESET\"");
            assert(pos != std::string::npos);
            ui.replace(pos, 7, "\"CLEAR\"");
            write_file_text(repo_dir + "/src/ui.zig", ui);
            ohagent::EngineTurnResult r;
            r.ok = true;
            r.exit_code = 0;
            r.assistant_text = "已将重置按钮改为 CLEAR。";
            return r;
        };

        ohagent::Json sub2 = ohagent::Json::object();
        sub2["op"] = "submit_selection_fix";
        sub2["draft_id"] = draft3;
        sub2["instruction"] = "把重置按钮文字改成 CLEAR，计时别停";
        sub2["idempotency_key"] = "sel-round-2";
        assert(svc.handle_request(sub2).get_bool("ok"));
        svc.wait_idle();
        assert(engine->call_count.load() == 2);
        assert(read_file_text(repo_dir + "/src/ui.zig").find("\"CLEAR\"") != std::string::npos);

        auto ps2 = svc.handle_request(prev_req);
        std::string cand2 = ps2.get("current")->get_string("candidate");
        assert(cand2 != cand1 && !cand2.empty());

        ohagent::Json rb2 = ohagent::Json::object();
        rb2["op"] = "rollback_candidate";
        rb2["expected_candidate"] = cand2;
        auto rb2_r = svc.handle_request(rb2);
        assert(rb2_r.get_bool("ok"));
        assert(rb2_r.get_string("stable_release") == cand1);
        // Round 2 edit rolled back, while Round 1 kept edit, user_notes.txt, and timer state are ALL preserved!
        std::string ui_after_rb = read_file_text(repo_dir + "/src/ui.zig");
        assert(ui_after_rb.find(".left") != std::string::npos);
        assert(ui_after_rb.find("\"RESET\"") != std::string::npos);
        assert(ui_after_rb.find("\"CLEAR\"") == std::string::npos);
        assert(read_file_text(repo_dir + "/user_notes.txt") == "keep-my-uncommitted-note\n");
        assert(read_file_text(app_dir + "/state/state.json").find("1491000") != std::string::npos);

        // 4. Stale version protection: prepare draft on cand1, mutate live scene to another release -> submit MUST fail with stale_version!
        auto prep_stale = svc.handle_request(prep3);
        std::string stale_draft = prep_stale.get("draft")->get_string("draft_id");
        write_scene_and_current(app_dir, "stable", "rel-0099-999999999999", "", sha1);
        ohagent::Json sub_stale = ohagent::Json::object();
        sub_stale["op"] = "submit_selection_fix";
        sub_stale["draft_id"] = stale_draft;
        sub_stale["instruction"] = "过期版本测试";
        auto stale_r = svc.handle_request(sub_stale);
        assert(!stale_r.get_bool("ok"));
        assert(stale_r.get_string("error_code") == "stale_version");
        assert(engine->call_count.load() == 2); // Model NEVER called!

        // Restore live scene to cand1 for next failure checks.
        write_scene_and_current(app_dir, "stable", cand1, "", sha1);

        // 5. Test failure protection: AI introduces syntax error -> test.sh fails -> stable NOT replaced!
        auto prep_fail = svc.handle_request(prep3);
        std::string fail_draft = prep_fail.get("draft")->get_string("draft_id");
        engine->handler = [&](const ohagent::EngineTurnRequest&) {
            write_file_text(repo_dir + "/src/ui.zig", "BROKEN_SYNTAX\n");
            ohagent::EngineTurnResult r;
            r.ok = true;
            r.exit_code = 0;
            return r;
        };
        ohagent::Json sub_fail = ohagent::Json::object();
        sub_fail["op"] = "submit_selection_fix";
        sub_fail["draft_id"] = fail_draft;
        sub_fail["instruction"] = "触发测试失败保护";
        assert(svc.handle_request(sub_fail).get_bool("ok"));
        svc.wait_idle();
        auto ps_fail = svc.handle_request(prev_req);
        assert(ps_fail.get("current")->get_string("active") == "stable");
        assert(ps_fail.get("current")->get_string("stable") == cand1);
        assert(ps_fail.get("task")->get("active_handoff")->get_string("trial_status") == "failed");
        // Restore valid src/ui.zig after negative test.
        write_file_text(repo_dir + "/src/ui.zig", ui_after_rb);

        // 6. Network disconnect protection -> stable NOT replaced!
        auto prep_disc = svc.handle_request(prep3);
        std::string disc_draft = prep_disc.get("draft")->get_string("draft_id");
        engine->handler = [&](const ohagent::EngineTurnRequest&) {
            ohagent::EngineTurnResult r;
            r.ok = false;
            r.disconnected = true;
            r.exit_code = 1;
            r.raw_error = "stream disconnected (network_drop)";
            return r;
        };
        ohagent::Json sub_disc = ohagent::Json::object();
        sub_disc["op"] = "submit_selection_fix";
        sub_disc["draft_id"] = disc_draft;
        sub_disc["instruction"] = "断网测试";
        assert(svc.handle_request(sub_disc).get_bool("ok"));
        svc.wait_idle();
        auto ps_disc = svc.handle_request(prev_req);
        assert(ps_disc.get("current")->get_string("active") == "stable");
        assert(ps_disc.get("current")->get_string("stable") == cand1);
        assert(ps_disc.get("task")->get("active_handoff")->get_string("trial_status") == "disconnected");

        // 7. Interrupted trial -> simulate uncommitted candidate + tx.state -> restart daemon -> recover_preview!
        write_scene_and_current(app_dir, "candidate", cand1, "rel-0088-interrupted", sha1);
        write_file_text(app_dir + "/tx.state", "op=try\nphase=switching\n");
    }

    // Reload service after simulated crash/restart.
    {
        auto engine2_owned = std::make_unique<HarnessEngine>();
        HarnessEngine* engine2 = engine2_owned.get();
        ohagent::AgentService svc2(cfg, std::move(engine2_owned));

        ohagent::Json rec = ohagent::Json::object();
        rec["op"] = "recover_preview";
        rec["abort_trial"] = true;
        auto rec_r = svc2.handle_request(rec);
        assert(rec_r.get_bool("ok"));
        assert(rec_r.get_bool("aborted_uncommitted_trial"));
        assert(!rec_r.get_bool("replayed_modifications", true));
        assert(rec_r.get("current")->get_string("active") == "stable");
        assert(engine2->call_count.load() == 0);

        // Re-submitting already-completed idempotency_key "sel-round-1" after recovery MUST NOT replay!
        ohagent::Json prep_rep = ohagent::Json::object();
        prep_rep["op"] = "prepare_selection";
        prep_rep["x"] = 500;
        prep_rep["y"] = 280;
        prep_rep["w"] = 240;
        prep_rep["h"] = 66;
        prep_rep["viewport_w"] = 960;
        prep_rep["viewport_h"] = 540;
        auto pr = svc2.handle_request(prep_rep);
        assert(pr.get_bool("ok"));
        ohagent::Json sub_rep = ohagent::Json::object();
        sub_rep["op"] = "submit_selection_fix";
        sub_rep["draft_id"] = pr.get("draft")->get_string("draft_id");
        sub_rep["instruction"] = "把这个按钮移到左边，计时别停";
        sub_rep["idempotency_key"] = "sel-round-1";
        auto rep_r = svc2.handle_request(sub_rep);
        assert(rep_r.get_bool("ok"));
        assert(rep_r.get_bool("skipped_duplicate"));
        assert(engine2->call_count.load() == 0);

        // 8. Undo: disable selection handoff -> prepare_selection refused, standalone chat still works!
        ohagent::Json dis = ohagent::Json::object();
        dis["op"] = "set_handoff_enabled";
        dis["enabled"] = false;
        auto dis_r = svc2.handle_request(dis);
        assert(dis_r.get_bool("ok"));
        assert(!dis_r.get_bool("handoff_enabled", true));

        auto blocked_sel = svc2.handle_request(prep_rep);
        assert(!blocked_sel.get_bool("ok"));
        assert(blocked_sel.get_string("error_code") == "handoff_disabled");

        // Standalone chat overview & send_prompt remain functional!
        ohagent::Json ov_req = ohagent::Json::object();
        ov_req["op"] = "get_overview";
        assert(svc2.handle_request(ov_req).get_bool("ok"));
    }

    run_cmd("rm -rf '" + root + "'");
}

}  // namespace

int main() {
    test_portrait_and_landscape_same_control();
    test_end_to_end_selection_handoff_matrix();
    std::puts("guest selection handoff, portrait/landscape, rollback, failure-protection, and undo tests passed");
    return 0;
}
