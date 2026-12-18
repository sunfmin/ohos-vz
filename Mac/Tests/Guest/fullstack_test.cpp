#include "../../Guest/devspace/service_policy.h"
#include "../../Guest/devspace/toolchain_policy.h"
#include "../../Guest/agent/agent_service.h"

#include <arpa/inet.h>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

void mkdir_p(const std::string& p) {
    std::string cur;
    for (size_t i = 0; i < p.size(); ++i) {
        cur.push_back(p[i]);
        if (p[i] == '/' && cur.size() > 1) {
            (void)::mkdir(cur.c_str(), 0755);
        }
    }
    (void)::mkdir(p.c_str(), 0755);
}

void write_text(const std::string& p, const std::string& content) {
    size_t slash = p.rfind('/');
    if (slash != std::string::npos) mkdir_p(p.substr(0, slash));
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out << content;
}

std::string read_text(const std::string& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void test_toolchain_version_matching_and_inspection() {
    char tmpl[] = "/tmp/ohos-fullstack-tc-XXXXXX";
    char* root_c = ::mkdtemp(tmpl);
    assert(root_c != nullptr);
    std::string root(root_c);

    // Populate simulated installed ARM64 toolchains: Node 22.24.0 + 26.15.0, Go 1.24.13 + 1.27.5, Python 3.12.16, native.
    std::string tc = root + "/toolchains";
    mkdir_p(tc + "/node/22.24.0/bin");
    mkdir_p(tc + "/node/26.15.0/bin");
    mkdir_p(tc + "/go/1.24.13/bin");
    mkdir_p(tc + "/go/1.24.13/usr/lib/go");
    mkdir_p(tc + "/go/1.27.5/bin");
    mkdir_p(tc + "/go/1.27.5/usr/lib/go");
    mkdir_p(tc + "/python/3.12.16/bin");
    mkdir_p(tc + "/native/bin");

    // 1. Version constraint matching.
    std::vector<std::string> node_vers = {"22.24.0", "26.15.0"};
    assert(ohdev::ToolchainResolver::select_best_version(node_vers, "22", "node") == "22.24.0");
    assert(ohdev::ToolchainResolver::select_best_version(node_vers, "^22.0.0", "node") == "22.24.0");
    assert(ohdev::ToolchainResolver::select_best_version(node_vers, ">=20", "node") == "26.15.0");
    assert(ohdev::ToolchainResolver::select_best_version(node_vers, "18", "node").empty());

    std::vector<std::string> go_vers = {"1.24.13", "1.27.5"};
    assert(ohdev::ToolchainResolver::select_best_version(go_vers, "1.23.0", "go") == "1.27.5");
    assert(ohdev::ToolchainResolver::select_best_version(go_vers, "1.24.13", "") == "1.24.13");
    assert(ohdev::ToolchainResolver::select_best_version(go_vers, "1.24", "") == "1.24.13");
    assert(ohdev::ToolchainResolver::select_best_version(go_vers, "1.28.0", "go").empty());

    // 2. Full-stack Node repo (modeled on docker/getting-started-todo-app layout).
    std::string web_repo = root + "/todo-web";
    write_text(web_repo + "/Dockerfile", "FROM node:22 AS base\nEXPOSE 3000\n");
    write_text(web_repo + "/.npmrc", "ignore-scripts=true\n");
    write_text(web_repo + "/client/package.json",
               "{\"name\":\"client\",\"scripts\":{\"build\":\"vite build\"}}\n");
    write_text(web_repo + "/client/package-lock.json", "{}\n");
    write_text(web_repo + "/backend/package.json",
               "{\"name\":\"backend\",\"main\":\"src/index.js\",\"scripts\":{\"test\":\"jest\"},"
               "\"dependencies\":{\"express\":\"^5.1.0\",\"sqlite3\":\"^5.1.7\"}}\n");
    write_text(web_repo + "/backend/package-lock.json", "{}\n");
    write_text(web_repo + "/backend/src/index.js", "app.listen(3000);\n");
    write_text(web_repo + "/backend/src/persistence/sqlite.js",
               "const location = process.env.SQLITE_DB_LOCATION || '/etc/todos/todo.db';\n");

    auto web_prof = ohdev::ToolchainResolver::inspect("todo-web", web_repo, tc);
    assert(web_prof.ready);
    assert(web_prof.kind == "fullstack_web");
    assert(web_prof.has_web_service);
    assert(web_prof.default_port == 3000);
    assert(web_prof.needs_native_build);
    assert(web_prof.data_env_key == "SQLITE_DB_LOCATION");
    assert(web_prof.data_default_path == "/app/state/todo.db");
    assert(web_prof.toolchain_path.find("/opt/toolchains/node/22.24.0/bin") != std::string::npos);
    assert(web_prof.toolchain_path.find("/opt/toolchains/python/3.12.16/bin") != std::string::npos);
    assert(web_prof.toolchain_path.find("/opt/toolchains/native/bin") != std::string::npos);
    assert(web_prof.test_command == "(cd backend && SQLITE_DB_LOCATION=/tmp/test-todo.db npm test)");
    assert(web_prof.lockfiles.size() == 2);

    // 3. Go CLI repo (modeled on junegunn/fzf layout).
    std::string go_repo = root + "/fzf";
    write_text(go_repo + "/go.mod", "module github.com/junegunn/fzf\n\ngo 1.23.0\n");
    write_text(go_repo + "/go.sum", "golang.org/x/sys v0.35.0 h1:abc\n");
    write_text(go_repo + "/main.go", "package main\nfunc main(){}\n");

    auto go_prof = ohdev::ToolchainResolver::inspect("fzf-cli", go_repo, tc);
    assert(go_prof.ready);
    assert(go_prof.kind == "go_cli");
    assert(!go_prof.has_web_service);
    assert(go_prof.build_command == "go build .");
    assert(go_prof.test_command == "go test ./...");
    assert(go_prof.goroot.find("/opt/toolchains/go/") == 0);

    // 4. Missing version produces clear diagnostic (never silent failure).
    std::string legacy_repo = root + "/legacy-node18";
    write_text(legacy_repo + "/.nvmrc", "18\n");
    write_text(legacy_repo + "/package.json", "{\"name\":\"legacy\",\"scripts\":{\"test\":\"node test.js\"}}\n");
    auto miss_prof = ohdev::ToolchainResolver::inspect("legacy", legacy_repo, tc);
    assert(!miss_prof.ready);
    assert(!miss_prof.missing_deps.empty());
    assert(miss_prof.missing_deps[0].find("18") != std::string::npos);
    assert(miss_prof.missing_deps[0].find("22.24.0") != std::string::npos);

    // 5. Missing rust toolchain produces clear diagnostic.
    std::string rust_repo = root + "/rust-sample";
    write_text(rust_repo + "/Cargo.toml", "[package]\nname = \"demo\"\nversion = \"0.1.0\"\n");
    write_text(rust_repo + "/Cargo.lock", "version = 3\n");
    auto rust_prof = ohdev::ToolchainResolver::inspect("rust-sample", rust_repo, tc);
    assert(!rust_prof.ready);
    assert(!rust_prof.missing_deps.empty());
    assert(rust_prof.missing_deps[0].find("rust") != std::string::npos);

    std::string rm = "rm -rf '" + root + "'";
    (void)std::system(rm.c_str());
}

void test_service_loopback_and_port_conflict() {
    assert(ohsvc_is_loopback_host("127.0.0.1"));
    assert(ohsvc_is_loopback_host("::1"));
    assert(ohsvc_is_loopback_host("localhost"));
    assert(!ohsvc_is_loopback_host("0.0.0.0"));
    assert(!ohsvc_is_loopback_host("::"));
    assert(!ohsvc_is_loopback_host("192.168.64.2"));
    assert(!ohsvc_valid_port(80));
    assert(ohsvc_valid_port(3000));

    // Bind a real loopback port to verify automatic conflict avoidance!
    int holder = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(holder >= 0);
    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(0);
    assert(::bind(holder, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0);
    assert(::listen(holder, 4) == 0);
    socklen_t alen = sizeof(addr);
    assert(::getsockname(holder, reinterpret_cast<struct sockaddr*>(&addr), &alen) == 0);
    int held_port = ntohs(addr.sin_port);

    bool conflict = false;
    int assigned = ohsvc_pick_free_loopback_port(held_port, 50, nullptr, 0, &conflict);
    assert(assigned > held_port);
    assert(conflict);
    ::close(holder);

    // Also test explicit reserved-port list skipping.
    int reserved[] = {43110, 43111};
    bool conflict2 = false;
    int assigned2 = ohsvc_pick_free_loopback_port(43110, 50, reserved, 2, &conflict2);
    assert(assigned2 >= 43112);
    assert(conflict2);

    // Test Linux /proc/net/tcp & tcp6 parsing and external exposure detection.
    const char* proc_tcp_lo =
        "  sl  local_address rem_address   st tx_queue rx_queue\n"
        "   0: 0100007F:0BB8 00000000:0000 0A 00000000:00000000\n";
    assert(ohsvc_parse_proc_net_tcp_listening_port(proc_tcp_lo, 3000) == 3000);
    assert(!ohsvc_port_exposed_externally(proc_tcp_lo, 3000));

    const char* proc_tcp_wild =
        "  sl  local_address rem_address   st tx_queue rx_queue\n"
        "   0: 00000000:0BB8 00000000:0000 0A 00000000:00000000\n";
    assert(ohsvc_parse_proc_net_tcp_listening_port(proc_tcp_wild, 3000) == 3000);
    assert(ohsvc_port_exposed_externally(proc_tcp_wild, 3000));

    const char* proc_tcp6_wild =
        "  sl  local_address                         remote_address                        st\n"
        "   0: 00000000000000000000000000000000:0BB8 00000000000000000000000000000000:0000 0A\n";
    assert(ohsvc_parse_proc_net_tcp_listening_port(proc_tcp6_wild, 3000) == 3000);
    assert(ohsvc_port_exposed_externally(proc_tcp6_wild, 3000));
}

void test_web_dom_source_matching_and_rollback(const std::string& standin_bin,
                                               const std::string& guard_bin) {
    char tmpl[] = "/tmp/ohos-fullstack-web-XXXXXX";
    char* root_c = ::mkdtemp(tmpl);
    assert(root_c != nullptr);
    std::string root(root_c);

    std::string dev_root = root + "/dev";
    std::string proj_dir = dev_root + "/projects/todo-web";
    std::string repo_dir = proj_dir + "/workspace/todo-web";
    mkdir_p(proj_dir + "/app/state");
    mkdir_p(proj_dir + "/app/service");
    write_text(proj_dir + "/meta", "name=todo-web\nuid=50002\ngid=50002\n");
    write_text(proj_dir + "/app/state/todo.db", "SQLITE-PERSISTED-DATA-ROW-1\n");
    write_text(proj_dir + "/profile.json",
               "{\"project\":\"todo-web\",\"repo_subdir\":\"todo-web\",\"kind\":\"fullstack_web\","
               "\"has_web_service\":true,\"test_command\":\"true\",\"build_command\":\"\","
               "\"default_port\":3000}\n");
    write_text(proj_dir + "/app/service/state.json",
               "{\"project\":\"todo-web\",\"status\":\"running\",\"url\":\"http://127.0.0.1:3000\","
               "\"bind_host\":\"127.0.0.1\",\"exposed_externally\":false,\"preferred_port\":3000,"
               "\"assigned_port\":3000,\"port_conflict_resolved\":false}\n");
    write_text(proj_dir + "/app/service/service.log", "Listening on port 3000\nGET /api/items 200\n");

    // Create minimal git repo with frontend + backend files and a node_modules trap that must be ignored.
    write_text(repo_dir + "/backend/src/routes/getGreeting.js",
               "const GREETING = 'Hello world!';\nmodule.exports = async (req, res) => res.send({ greeting: GREETING });\n");
    write_text(repo_dir + "/client/src/components/Greeting.jsx",
               "export function Greeting() { return <h1 className=\"hero-greeting\">Hello world!</h1>; }\n");
    write_text(repo_dir + "/node_modules/fake/index.js", "const x = 'Hello world!';\n");
    write_text(repo_dir + "/user-notes.txt", "keep-my-uncommitted-note\n");

    std::string git_init = "cd '" + repo_dir + "' && git init -b main >/dev/null 2>&1 && "
                           "git config user.name Dev && git config user.email dev@local && "
                           "git add backend client && git commit -m init >/dev/null 2>&1";
    assert(std::system(git_init.c_str()) == 0);

    // 1. DOM-to-source matching finds real source file and ignores node_modules!
    ohagent::WebDomTarget dom;
    dom.url = "http://127.0.0.1:3000/";
    dom.page_title = "Todo App";
    dom.tag = "h1";
    dom.class_name = "hero-greeting";
    dom.text = "Hello world!";
    auto m = ohagent::WebServiceHelper::locate_dom_source(repo_dir, dom);
    assert(m.found);
    assert(m.rel_file.find("node_modules") == std::string::npos);
    assert(m.rel_file == "backend/src/routes/getGreeting.js" ||
           m.rel_file == "client/src/components/Greeting.jsx");
    assert(m.line == 1);
    assert(m.snippet.find("Hello world!") != std::string::npos);

    // 2. Stub ohsvc script for offline direct_exec test.
    std::string fake_ohsvc = root + "/fake-ohsvc";
    write_text(fake_ohsvc, "#!/bin/sh\necho \"restarted $2\"\nexit 0\n");
    ::chmod(fake_ohsvc.c_str(), 0755);

    ohagent::ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = root + "/agent";
    cfg.auth_dir = root + "/auth";
    cfg.ohsvc_bin = fake_ohsvc;
    cfg.ohdev_guard_bin = guard_bin;
    cfg.codex_bin = standin_bin;
    cfg.direct_exec = true;

    ohagent::AgentService svc(cfg);

    // Check get_web_service returns service state, profile, and redacted logs.
    ohagent::Json gs_req = ohagent::Json::object();
    gs_req["op"] = "get_web_service";
    gs_req["project"] = "todo-web";
    ohagent::Json gs_resp = svc.handle_request(gs_req);
    assert(gs_resp.get_bool("ok", false));
    assert(gs_resp.get("service")->get_string("url") == "http://127.0.0.1:3000");
    assert(gs_resp.get_string("logs_tail").find("Listening on port 3000") != std::string::npos);

    // Prepare web selection: MUST NOT invoke model!
    ohagent::Json prep_req = ohagent::Json::object();
    prep_req["op"] = "prepare_web_selection";
    prep_req["project"] = "todo-web";
    prep_req["url"] = "http://127.0.0.1:3000/";
    prep_req["page_title"] = "Todo App";
    prep_req["element_tag"] = "h1";
    prep_req["element_text"] = "Hello world!";
    prep_req["viewport_w"] = 1280;
    prep_req["viewport_h"] = 800;
    ohagent::Json prep_resp = svc.handle_request(prep_req);
    assert(prep_resp.get_bool("ok", false));
    assert(!prep_resp.get_bool("model_invoked", true));
    assert(prep_resp.get("draft")->get_bool("has_match", false));

    // Verify WorkspaceSnapshot + rollback_web_fix preserves SQLite data and user-notes.txt!
    std::string snap = root + "/snap-1";
    assert(ohagent::WorkspaceSnapshot::capture_pre_turn(repo_dir, snap));
    write_text(repo_dir + "/backend/src/routes/getGreeting.js",
               "const GREETING = '本地全栈服务运行中';\nmodule.exports = async (req, res) => res.send({ greeting: GREETING });\n");
    assert(ohagent::WorkspaceSnapshot::finalize_post_turn(repo_dir, snap));

    std::vector<std::string> restored, manual;
    assert(ohagent::WorkspaceSnapshot::rollback_turn_safely(repo_dir, snap, restored, manual));
    assert(restored.size() == 1);
    assert(read_text(repo_dir + "/backend/src/routes/getGreeting.js").find("Hello world!") != std::string::npos);
    assert(read_text(repo_dir + "/user-notes.txt") == "keep-my-uncommitted-note\n");
    assert(read_text(proj_dir + "/app/state/todo.db") == "SQLITE-PERSISTED-DATA-ROW-1\n");

    std::string rm = "rm -rf '" + root + "'";
    (void)std::system(rm.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    assert(argc >= 3);
    test_toolchain_version_matching_and_inspection();
    test_service_loopback_and_port_conflict();
    test_web_dom_source_matching_and_rollback(argv[1], argv[2]);
    std::puts("guest full-stack toolchain, service port-conflict, and web handoff tests passed");
    return 0;
}
