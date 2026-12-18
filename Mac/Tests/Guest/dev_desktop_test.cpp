#include "../../Guest/agent/agent_service.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace ohagent;

namespace {

std::string make_temp_dir() {
    std::string tmpl = "/tmp/ohdev-desktop-test-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* res = ::mkdtemp(buf.data());
    assert(res != nullptr);
    return std::string(res);
}

void write_text(const std::string& path, const std::string& text) {
    size_t slash = path.rfind('/');
    if (slash != std::string::npos) {
        ensure_dir_recursive(path.substr(0, slash), 0755);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out << text;
}

std::string read_text(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void run_sh(const std::string& cmd) {
    int rc = std::system(cmd.c_str());
    assert(rc == 0);
}

Json parse_req(const std::string& raw) {
    Json j;
    std::string err;
    bool ok = Json::parse(raw, j, &err);
    assert(ok);
    return j;
}

void setup_project(const std::string& dev_root,
                   const std::string& name,
                   int uid,
                   const std::string& math_src) {
    std::string pdir = dev_root + "/projects/" + name;
    std::string repo = pdir + "/workspace/" + name;
    ensure_dir_recursive(repo + "/src", 0755);
    write_text(pdir + "/meta", "uid=" + std::to_string(uid) + "\n");
    write_text(repo + "/README.md", "# " + name + "\n");
    write_text(repo + "/src/math.zig", math_src);
    run_sh("cd '" + repo + "' && git init -q -b main && "
           "git config user.name test && git config user.email test@local && "
           "git add . && git commit -q -m init");
}

void test_hardware_keyboard_parser(const std::string& tmp) {
    std::string touch_only = tmp + "/proc_touch";
    write_text(touch_only,
        "I: Bus=0003 Vendor=1af4 Product=1052 Version=0001\n"
        "N: Name=\"OHVZ Touchscreen\"\n"
        "B: EV=b\n"
        "B: KEY=400 0 0 0 0 0\n\n");
    assert(!DesktopEnvironment::detect_linux_hardware_keyboard(touch_only));

    std::string usb_kbd = tmp + "/proc_kbd";
    write_text(usb_kbd,
        "I: Bus=0003 Vendor=046d Product=c52b Version=0111\n"
        "N: Name=\"USB Keyboard\"\n"
        "B: EV=120013\n"
        "B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n\n");
    assert(DesktopEnvironment::detect_linux_hardware_keyboard(usb_kbd));
}

void test_dev_desktop_lifecycle(const std::string& tmp, const std::string& guard_bin) {
    std::string dev_root = tmp + "/dev";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";
    setup_project(dev_root, "zig-math", 50001, "pub fn add(a: i32, b: i32) i32 { return a - b; }\n");
    setup_project(dev_root, "focus-timer", 50002, "pub fn tick(s: i32) i32 { return s + 1; }\n");

    ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.ohdev_guard_bin = guard_bin;
    cfg.direct_exec = true;

    ::setenv("OHAGENT_BOOT_ID", "boot-alpha-1", 1);

    std::string task_a;
    std::string task_b;
    {
        AgentService svc(cfg);

        // 1. Cold boot enters Coordinator conversation with tiling OFF (conversation-only home).
        Json ds = svc.handle_request(parse_req("{\"op\":\"get_desktop_state\",\"ack_cold_boot\":true}"));
        assert(ds.get_bool("ok"));
        assert(ds.get_bool("cold_boot"));
        assert(ds.get_string("entry_view_mode") == "coordinator");
        assert(ds.get_bool("dev_desktop_enabled"));
        assert(!ds["desktop"].get_bool("tiled_mode"));
        assert(read_text(state_dir + "/dev-desktop.mode") == "dev\n");

        // Create two tasks on separate projects to test workspace switching & input isolation.
        Json ca = svc.handle_request(parse_req("{\"op\":\"create_task\",\"project\":\"zig-math\",\"run_baseline\":false}"));
        assert(ca.get_bool("ok"));
        task_a = ca["task"].get_string("task_id");

        Json cb = svc.handle_request(parse_req("{\"op\":\"create_task\",\"project\":\"focus-timer\",\"run_baseline\":false}"));
        assert(cb.get_bool("ok"));
        task_b = cb["task"].get_string("task_id");

        // Save Task A draft & cursor while pure touch (no keyboard, no tiling).
        Json req_save = Json::object();
        req_save["op"] = "save_desktop_state";
        req_save["last_view_mode"] = "task";
        req_save["active_task_id"] = task_a;
        req_save["tiled_mode"] = false;
        Json ts = Json::object();
        ts["task_id"] = task_a;
        ts["draft_text"] = "修复加法并返回正数";
        ts["draft_cursor"] = 6;
        ts["editor_file"] = "src/math.zig";
        ts["editor_cursor"] = 18;
        req_save["task_session"] = std::move(ts);
        Json save_a = svc.handle_request(req_save);
        assert(save_a.get_bool("ok"));

        // 2. Attach keyboard: MUST NOT auto-jump or auto-tile!
        Json kbd_on = svc.handle_request(parse_req("{\"op\":\"set_keyboard_state\",\"state\":\"connected\"}"));
        assert(kbd_on.get_bool("ok"));
        assert(kbd_on.get_bool("keyboard_connected"));
        assert(!kbd_on["desktop"].get_bool("tiled_mode"));
        assert(kbd_on["desktop"].get_string("last_view_mode") == "task");
        assert(kbd_on["desktop"].get_string("active_task_id") == task_a);

        // 3. Explicitly trigger tiling for all 4 tools on Task A.
        Json tile_on = svc.handle_request(parse_req(
            "{\"op\":\"toggle_tiling\",\"enabled\":true,\"panes\":[\"terminal\",\"editor\",\"diff\",\"preview\"]}"));
        assert(tile_on.get_bool("ok"));
        assert(tile_on["desktop"].get_bool("tiled_mode"));
        assert(tile_on["desktop"]["open_panes"].as_array().size() == 4);

        // 4. Real file editor: list, reject traversal/policy, edit 1 line, verify real git diff!
        Json fl_req = Json::object();
        fl_req["op"] = "task_list_files";
        fl_req["task_id"] = task_a;
        Json fl = svc.handle_request(fl_req);
        assert(fl.get_bool("ok"));
        bool found_math = false;
        for (const auto& f : fl["files"].as_array()) {
            if (f.get_string("path") == "src/math.zig") found_math = true;
        }
        assert(found_math);

        Json bad_r = Json::object();
        bad_r["op"] = "task_read_file";
        bad_r["task_id"] = task_a;
        bad_r["path"] = "../meta";
        Json bad_read = svc.handle_request(bad_r);
        assert(!bad_read.get_bool("ok"));
        assert(bad_read.get_string("error_code") == "policy_blocked");

        Json bad_w = Json::object();
        bad_w["op"] = "task_write_file";
        bad_w["task_id"] = task_a;
        bad_w["path"] = ".ohdev/policy.json";
        bad_w["content"] = "{}";
        Json bad_write = svc.handle_request(bad_w);
        assert(!bad_write.get_bool("ok"));
        assert(bad_write.get_string("error_code") == "policy_blocked");

        Json rd_req = Json::object();
        rd_req["op"] = "task_read_file";
        rd_req["task_id"] = task_a;
        rd_req["path"] = "src/math.zig";
        Json rd = svc.handle_request(rd_req);
        assert(rd.get_bool("ok"));
        assert(rd.get_string("content").find("return a - b;") != std::string::npos);

        Json wr_req = Json::object();
        wr_req["op"] = "task_write_file";
        wr_req["task_id"] = task_a;
        wr_req["path"] = "src/math.zig";
        wr_req["content"] = "pub fn add(a: i32, b: i32) i32 { return a + b; }\n";
        Json wr = svc.handle_request(wr_req);
        assert(wr.get_bool("ok"));
        assert(wr.get_string("git_diff").find("-pub fn add(a: i32, b: i32) i32 { return a - b; }") != std::string::npos);
        assert(wr.get_string("git_diff").find("+pub fn add(a: i32, b: i32) i32 { return a + b; }") != std::string::npos);

        // 5. Persistent per-task PTY terminal + Workspace switching input isolation!
        Json po_a = Json::object();
        po_a["op"] = "task_pty_open";
        po_a["task_id"] = task_a;
        Json pty_a = svc.handle_request(po_a);
        assert(pty_a.get_bool("ok"));
        assert(pty_a.get_bool("alive"));
        int64_t pid_a = pty_a.get_int("pid", -1);
        assert(pid_a > 0);

        Json ex_a1_req = Json::object();
        ex_a1_req["op"] = "task_pty_exec";
        ex_a1_req["task_id"] = task_a;
        ex_a1_req["command"] = "export DEV_DESK_VAR=alpha_42 && echo $DEV_DESK_VAR";
        Json ex_a1 = svc.handle_request(ex_a1_req);
        assert(ex_a1.get_bool("ok"));
        assert(ex_a1.get_int("exit_code", -1) == 0);
        assert(ex_a1.get_int("pid", -1) == pid_a);
        assert(ex_a1.get_string("command_output").find("alpha_42") != std::string::npos);

        // Policy guard still blocks external push & asks for commit inside persistent PTY.
        Json blk_req = Json::object();
        blk_req["op"] = "task_pty_exec";
        blk_req["task_id"] = task_a;
        blk_req["command"] = "git push origin main";
        Json blk = svc.handle_request(blk_req);
        assert(!blk.get_bool("ok"));
        assert(blk.get_string("error_code") == "policy_blocked");

        Json ask_req = Json::object();
        ask_req["op"] = "task_pty_exec";
        ask_req["task_id"] = task_a;
        ask_req["command"] = "git commit -m 'fix add'";
        Json ask = svc.handle_request(ask_req);
        assert(!ask.get_bool("ok"));
        assert(ask.get_string("error_code") == "needs_confirmation");

        // Switch to Task B, open its own PTY, send distinct input, verify zero cross-talk into Task A!
        Json po_b = Json::object();
        po_b["op"] = "task_pty_open";
        po_b["task_id"] = task_b;
        Json pty_b = svc.handle_request(po_b);
        assert(pty_b.get_bool("ok"));
        int64_t pid_b = pty_b.get_int("pid", -1);
        assert(pid_b > 0 && pid_b != pid_a);

        Json ex_b_req = Json::object();
        ex_b_req["op"] = "task_pty_exec";
        ex_b_req["task_id"] = task_b;
        ex_b_req["command"] = "export DEV_DESK_VAR=beta_99 && echo $DEV_DESK_VAR";
        Json ex_b = svc.handle_request(ex_b_req);
        assert(ex_b.get_bool("ok"));
        assert(ex_b.get_string("command_output").find("beta_99") != std::string::npos);

        // Verify Task A's PTY STILL has alpha_42 and the EXACT SAME pid_a!
        Json ex_a2_req = Json::object();
        ex_a2_req["op"] = "task_pty_exec";
        ex_a2_req["task_id"] = task_a;
        ex_a2_req["command"] = "echo $DEV_DESK_VAR";
        Json ex_a2 = svc.handle_request(ex_a2_req);
        assert(ex_a2.get_bool("ok"));
        assert(ex_a2.get_int("pid", -1) == pid_a);
        assert(ex_a2.get_string("command_output").find("alpha_42") != std::string::npos);
        assert(ex_a2.get_string("command_output").find("beta_99") == std::string::npos);

        // 6. Detach keyboard: collapses visual tiling to conversation-only home, preserves saved_panes,
        //    draft, cursor, active task, AND persistent PTY PID!
        Json kbd_off = svc.handle_request(parse_req("{\"op\":\"set_keyboard_state\",\"state\":\"disconnected\"}"));
        assert(kbd_off.get_bool("ok"));
        assert(!kbd_off.get_bool("keyboard_connected"));
        assert(!kbd_off["desktop"].get_bool("tiled_mode"));
        assert(kbd_off["desktop"]["saved_panes"].as_array().size() == 4);
        assert(kbd_off["desktop"].get_string("active_task_id") == task_a);

        Json st_a = Json::object();
        st_a["op"] = "task_pty_status";
        st_a["task_id"] = task_a;
        Json pty_a_after = svc.handle_request(st_a);
        assert(pty_a_after.get_bool("alive"));
        assert(pty_a_after.get_int("pid", -1) == pid_a);

        // 7. Offline mode & Undo (disable dev desktop) preserve tasks & files!
        Json off = svc.handle_request(parse_req("{\"op\":\"set_network_offline\",\"offline\":true}"));
        assert(off.get_bool("ok") && off.get_bool("network_offline"));

        Json undo = svc.handle_request(parse_req("{\"op\":\"set_dev_desktop_mode\",\"enabled\":false}"));
        assert(undo.get_bool("ok") && !undo.get_bool("dev_desktop_enabled"));
        assert(read_text(state_dir + "/dev-desktop.mode") == "classic\n");
        struct stat st {};
        assert(::stat((state_dir + "/dev-desktop.disabled").c_str(), &st) == 0);

        Json reenable = svc.handle_request(parse_req("{\"op\":\"set_dev_desktop_mode\",\"enabled\":true}"));
        assert(reenable.get_bool("ok") && reenable.get_bool("dev_desktop_enabled"));
        assert(read_text(state_dir + "/dev-desktop.mode") == "dev\n");
    }

    // 8. Same boot_id restart (simulates screen unlock / daemon failure recovery):
    //    MUST return to last conversation (task_a) with draft & cursor intact!
    {
        AgentService svc(cfg);
        Json ds = svc.handle_request(parse_req("{\"op\":\"get_desktop_state\"}"));
        assert(ds.get_bool("ok"));
        assert(!ds.get_bool("cold_boot"));
        assert(ds.get_string("entry_view_mode") == "task");
        assert(ds["desktop"].get_string("active_task_id") == task_a);
        const Json& sess_a = ds["desktop"]["task_sessions"][task_a];
        assert(sess_a.get_string("draft_text") == "修复加法并返回正数");
        assert(sess_a.get_int("draft_cursor", -1) == 6);
        assert(sess_a.get_string("editor_file") == "src/math.zig");
        assert(sess_a.get_int("editor_cursor", -1) == 18);
    }

    // 9. New boot_id (simulates cold boot): MUST enter Coordinator conversation with tiling OFF!
    ::setenv("OHAGENT_BOOT_ID", "boot-beta-2", 1);
    {
        AgentService svc(cfg);
        Json ds = svc.handle_request(parse_req("{\"op\":\"get_desktop_state\",\"ack_cold_boot\":true}"));
        assert(ds.get_bool("ok"));
        assert(ds.get_bool("cold_boot"));
        assert(ds.get_string("entry_view_mode") == "coordinator");
        assert(!ds["desktop"].get_bool("tiled_mode"));
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string guard_bin = (argc >= 2) ? argv[1] : "";
    std::string tmp = make_temp_dir();
    test_hardware_keyboard_parser(tmp);
    test_dev_desktop_lifecycle(tmp, guard_bin);
    run_sh("rm -rf '" + tmp + "'");
    std::cout << "dev_desktop_test passed (cold_boot, unlock, kbd_hotplug, explicit_tiling, "
                 "real_editor_diff, persistent_pty_isolation, offline, undo)" << std::endl;
    return 0;
}
