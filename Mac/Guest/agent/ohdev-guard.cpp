#include "agent_policy.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

int64_t now_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

ohagent::PolicyConfig load_policy(const char* override_path = nullptr) {
    const char* path = (override_path && override_path[0]) ? override_path : std::getenv("OHDEV_POLICY");
    if (!path || !path[0]) path = "/etc/ohdev/policy.json";
    std::ifstream in(path);
    if (in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        ohagent::Json j;
        if (ohagent::Json::parse(ss.str(), j)) {
            ohagent::PolicyConfig cfg;
            if (ohagent::PolicyConfig::from_json(j, cfg)) return cfg;
        }
    }
    const char* proj = std::getenv("OHDEV_PROJECT");
    const char* task = std::getenv("OHDEV_TASK_ID");
    const char* ws = std::getenv("OHDEV_WORKSPACE");
    return ohagent::PolicyConfig::default_for(
        proj ? proj : "default",
        task ? task : "",
        ws ? ws : "/workspace",
        "main");
}

void write_audit(const ohagent::PolicyConfig& policy, const ohagent::PolicyDecision& decision) {
    const char* fd_str = std::getenv("OHDEV_AUDIT_FD");
    if (!fd_str || !fd_str[0]) return;
    int fd = std::atoi(fd_str);
    if (fd < 3) return;
    std::string line =
        decision.to_audit_json(policy.project, policy.task_id, now_ms(), policy.project_identity).dump();
    line.push_back('\n');
    const char* p = line.data();
    size_t left = line.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n <= 0) break;
        p += n;
        left -= static_cast<size_t>(n);
    }
}

std::string resolve_real_binary(const std::string& name) {
    if (name == "ohdev-sh" || name == "bash") {
        if (::access("/bin/bash", X_OK) == 0) return "/bin/bash";
        return "/bin/sh";
    }
    if (name == "sh") return "/bin/sh";
    if (name == "git") {
        if (::access("/opt/dev/bin/git", X_OK) == 0) return "/opt/dev/bin/git";
        if (::access("/usr/bin/git", X_OK) == 0) return "/usr/bin/git";
        return "/bin/git";
    }
    static const char* const kDirs[] = {"/opt/dev/bin", "/opt/zig", "/usr/bin", "/bin"};
    for (const char* dir : kDirs) {
        std::string cand = std::string(dir) + "/" + name;
        if (::access(cand.c_str(), X_OK) == 0) return cand;
    }
    return "/usr/bin/" + name;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 1) return 2;
    std::string prog = ohagent::SharedPolicyEvaluator::basename_of(argv[0]);

    int arg_start = 1;
    const char* override_policy = nullptr;
    if (prog == "ohdev-guard" && argc >= 3 && std::strcmp(argv[1], "--policy") == 0) {
        override_policy = argv[2];
        arg_start = 3;
    }

    ohagent::PolicyConfig policy = load_policy(override_policy);

    char cwd_buf[PATH_MAX];
    std::string cwd = ::getcwd(cwd_buf, sizeof(cwd_buf)) ? cwd_buf : policy.workspace_root;

    // Support direct test mode: ohdev-guard [--policy FILE] --check <command...>
    if (prog == "ohdev-guard" && argc >= arg_start + 2 && std::strcmp(argv[arg_start], "--check") == 0) {
        std::string cmd;
        for (int i = arg_start + 1; i < argc; ++i) {
            if (i > arg_start + 1) cmd.push_back(' ');
            cmd += argv[i];
        }
        auto d = ohagent::SharedPolicyEvaluator::evaluate_command(policy, cmd, cwd);
        write_audit(policy, d);
        std::printf("%s\n", d.to_audit_json(policy.project, policy.task_id, now_ms(), policy.project_identity).dump().c_str());
        return d.effect == ohagent::PolicyEffect::Allow ? 0
             : (d.effect == ohagent::PolicyEffect::Ask ? 125 : 126);
    }

    // Support guarded shell execution mode: ohdev-guard [--policy FILE] --exec <shell-command>
    if (prog == "ohdev-guard" && argc >= arg_start + 2 && std::strcmp(argv[arg_start], "--exec") == 0) {
        std::string cmd;
        for (int i = arg_start + 1; i < argc; ++i) {
            if (i > arg_start + 1) cmd.push_back(' ');
            cmd += argv[i];
        }
        auto decision = ohagent::SharedPolicyEvaluator::evaluate_command(policy, cmd, cwd);
        write_audit(policy, decision);
        if (decision.effect == ohagent::PolicyEffect::Deny) {
            std::fprintf(stderr, "POLICY_DENIED [%s]: %s\n",
                         ohagent::category_name(decision.category), decision.reason.c_str());
            return 126;
        }
        if (decision.effect == ohagent::PolicyEffect::Ask) {
            std::fprintf(stderr, "POLICY_PENDING_CONFIRMATION [%s]: %s\n",
                         ohagent::category_name(decision.category), decision.reason.c_str());
            return 125;
        }
        const char* sh_bin = "/bin/sh";
        char* exec_argv[] = {
            const_cast<char*>("sh"),
            const_cast<char*>("-c"),
            const_cast<char*>(cmd.c_str()),
            nullptr
        };
        ::execv(sh_bin, exec_argv);
        std::fprintf(stderr, "ohdev-guard: exec %s failed: %s\n", sh_bin, std::strerror(errno));
        return 127;
    }

    std::vector<std::string> tokens;
    tokens.push_back(prog);
    for (int i = 1; i < argc; ++i) {
        tokens.emplace_back(argv[i]);
    }

    auto decision = ohagent::SharedPolicyEvaluator::evaluate_argv(policy, tokens, cwd);
    write_audit(policy, decision);

    if (decision.effect == ohagent::PolicyEffect::Deny) {
        std::fprintf(stderr, "POLICY_DENIED [%s]: %s\n",
                     ohagent::category_name(decision.category), decision.reason.c_str());
        return 126;
    }
    if (decision.effect == ohagent::PolicyEffect::Ask) {
        std::fprintf(stderr, "POLICY_PENDING_CONFIRMATION [%s]: %s\n",
                     ohagent::category_name(decision.category), decision.reason.c_str());
        return 125;
    }

    std::string real_bin = resolve_real_binary(prog);
    std::vector<char*> exec_argv;
    exec_argv.reserve(static_cast<size_t>(argc) + 1);
    std::string argv0 = (prog == "ohdev-sh") ? "sh" : prog;
    exec_argv.push_back(const_cast<char*>(argv0.c_str()));
    for (int i = 1; i < argc; ++i) {
        exec_argv.push_back(argv[i]);
    }
    exec_argv.push_back(nullptr);
    ::execv(real_bin.c_str(), exec_argv.data());
    std::fprintf(stderr, "ohdev-guard: exec %s failed: %s\n",
                 real_bin.c_str(), std::strerror(errno));
    return 127;
}
