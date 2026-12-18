#include "toolchain_policy.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

bool write_file_atomic(const std::string& path, const std::string& content, mode_t mode) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) return false;
    }
    ::chmod(tmp.c_str(), mode);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

std::string find_repo_subdir(const std::string& workspace) {
    if (ohdev::ToolchainResolver::is_dir(workspace + "/.git")) return ".";
    DIR* d = ::opendir(workspace.c_str());
    if (!d) return ".";
    std::string found = ".";
    struct dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        std::string sub = workspace + "/" + e->d_name;
        if (ohdev::ToolchainResolver::is_dir(sub + "/.git")) {
            found = e->d_name;
            break;
        }
    }
    ::closedir(d);
    return found;
}

void usage() {
    std::fprintf(stderr,
                 "Usage: ohdev-toolchain <list|inspect|apply|set> [args...]\n"
                 "  list <toolchains_root> [zig_root]\n"
                 "  inspect <project> <workspace_dir> <toolchains_root> [zig_root] [subdir]\n"
                 "  apply <project> <project_dir> <toolchains_root> [zig_root] [subdir]\n"
                 "  set <project> <project_dir> <toolchains_root> <lang>=<version>\n");
    std::exit(2);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) usage();
    std::string cmd = argv[1];

    if (cmd == "list") {
        std::string tc_root = argv[2];
        std::string zig_root = (argc >= 4) ? argv[3] : "";
        auto installed = ohdev::ToolchainResolver::list_installed_toolchains(tc_root, zig_root);
        ohagent::Json out = ohagent::Json::object();
        out["toolchains_root"] = tc_root;
        ohagent::Json langs = ohagent::Json::object();
        for (const auto& kv : installed) {
            ohagent::Json arr = ohagent::Json::array();
            for (const auto& v : kv.second) arr.push_back(v);
            langs[kv.first] = std::move(arr);
        }
        out["installed"] = std::move(langs);
        std::cout << out.dump() << "\n";
        return 0;
    }

    if (cmd == "inspect" || cmd == "apply") {
        if (argc < 5) usage();
        std::string project = argv[2];
        std::string base_dir = argv[3];
        std::string tc_root = argv[4];
        std::string zig_root = (argc >= 6 && argv[5][0] != '\0') ? argv[5] : "";
        std::string ws_dir = (cmd == "apply") ? (base_dir + "/workspace") : base_dir;
        std::string subdir = (argc >= 7 && argv[6][0] != '\0') ? argv[6] : find_repo_subdir(ws_dir);
        std::string repo_dir = (subdir == "." || subdir.empty()) ? ws_dir : (ws_dir + "/" + subdir);

        auto prof = ohdev::ToolchainResolver::inspect(project, repo_dir, tc_root, zig_root, subdir);
        ohagent::Json j = prof.to_json();
        if (cmd == "apply") {
            if (!write_file_atomic(base_dir + "/profile.json", j.dump() + "\n", 0644) ||
                !write_file_atomic(base_dir + "/toolchain.env", prof.to_toolchain_env(), 0644)) {
                std::fprintf(stderr, "ohdev-toolchain: failed to write profile/toolchain.env in %s\n",
                             base_dir.c_str());
                return 1;
            }
        }
        std::cout << j.dump() << "\n";
        return prof.ready ? 0 : 10;
    }

    if (cmd == "set") {
        if (argc < 6) usage();
        std::string project = argv[2];
        std::string proj_dir = argv[3];
        std::string tc_root = argv[4];
        std::string spec = argv[5];
        size_t eq = spec.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= spec.size()) {
            std::fprintf(stderr, "ohdev-toolchain: expected <lang>=<version>, got '%s'\n", spec.c_str());
            return 2;
        }
        std::string lang = spec.substr(0, eq);
        std::string ver = spec.substr(eq + 1);
        auto installed = ohdev::ToolchainResolver::list_installed_toolchains(tc_root, "");
        auto it = installed.find(lang);
        if (it == installed.end() || it->second.empty()) {
            std::fprintf(stderr, "ohdev-toolchain: toolchain '%s' is not installed on device\n", lang.c_str());
            return 10;
        }
        // Explicit `set <lang>=<version>` uses exact/prefix matching (not Go's >= minimum semantics).
        std::string best = ohdev::ToolchainResolver::select_best_version(it->second, ver, "");
        if (best.empty()) {
            std::fprintf(stderr,
                         "ohdev-toolchain: no installed %s version matches '%s' (installed: %s)\n",
                         lang.c_str(), ver.c_str(),
                         ohdev::ToolchainResolver::join_vec(it->second, ", ").c_str());
            return 10;
        }

        // Re-inspect project first, then override the requested language version.
        std::string ws_dir = proj_dir + "/workspace";
        std::string subdir = find_repo_subdir(ws_dir);
        std::string repo_dir = (subdir == "." || subdir.empty()) ? ws_dir : (ws_dir + "/" + subdir);
        auto prof = ohdev::ToolchainResolver::inspect(project, repo_dir, tc_root, "", subdir);

        std::string new_bin = "/opt/toolchains/" + lang + "/" + best + "/bin";
        bool updated = false;
        for (auto& tc : prof.toolchains) {
            if (tc.lang == lang) {
                tc.spec = ver;
                tc.source_file = "project-override";
                tc.resolved = best;
                tc.bin_dir = new_bin;
                if (lang == "go") {
                    tc.goroot = "/opt/toolchains/go/" + best + "/usr/lib/go";
                }
                tc.satisfied = true;
                tc.diagnostic_zh.clear();
                updated = true;
            }
        }
        if (!updated) {
            ohdev::ToolchainRequirement req;
            req.lang = lang;
            req.spec = ver;
            req.source_file = "project-override";
            req.resolved = best;
            req.bin_dir = new_bin;
            if (lang == "go") req.goroot = "/opt/toolchains/go/" + best + "/usr/lib/go";
            req.satisfied = true;
            prof.toolchains.insert(prof.toolchains.begin(), req);
        }

        std::vector<std::string> parts;
        std::vector<std::string> lparts;
        std::set<std::string> seen;
        std::set<std::string> seen_l;
        parts.push_back(new_bin);
        seen.insert(new_bin);
        if (lang == "python") {
            std::string ul = "/opt/toolchains/python/" + best + "/usr/lib";
            lparts.push_back(ul);
            seen_l.insert(ul);
        }
        if (lang == "go") prof.goroot = "/opt/toolchains/go/" + best + "/usr/lib/go";
        if (lang == "python") prof.pythonhome = "/opt/toolchains/python/" + best + "/usr";
        for (const auto& tc : prof.toolchains) {
            if (tc.satisfied && !tc.bin_dir.empty() && seen.insert(tc.bin_dir).second) {
                parts.push_back(tc.bin_dir);
            }
            if (tc.satisfied && tc.lang == "python") {
                std::string ul = "/opt/toolchains/python/" + tc.resolved + "/usr/lib";
                if (seen_l.insert(ul).second) lparts.push_back(ul);
            }
        }
        if (ohdev::ToolchainResolver::is_dir(tc_root + "/native/bin") &&
            seen.insert("/opt/toolchains/native/bin").second) {
            parts.push_back("/opt/toolchains/native/bin");
        }
        prof.toolchain_path = ohdev::ToolchainResolver::join_vec(parts, ":");
        prof.toolchain_lib_path = ohdev::ToolchainResolver::join_vec(lparts, ":");
        prof.missing_deps.clear();
        prof.ready = true;
        for (const auto& tc : prof.toolchains) {
            if (!tc.satisfied) {
                prof.ready = false;
                prof.missing_deps.push_back(tc.diagnostic_zh + " " + tc.remediation);
            }
        }

        ohagent::Json j = prof.to_json();
        if (!write_file_atomic(proj_dir + "/profile.json", j.dump() + "\n", 0644) ||
            !write_file_atomic(proj_dir + "/toolchain.env", prof.to_toolchain_env(), 0644)) {
            return 1;
        }
        std::cout << j.dump() << "\n";
        return 0;
    }

    usage();
    return 2;
}
