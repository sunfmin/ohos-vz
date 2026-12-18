#ifndef OHDEV_TOOLCHAIN_POLICY_H
#define OHDEV_TOOLCHAIN_POLICY_H

#include "../agent/json.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace ohdev {

using ohagent::Json;

struct Semver {
    int major = 0;
    int minor = 0;
    int patch = 0;
    int parts = 0;
    std::string raw;

    bool valid() const { return parts > 0; }

    static Semver parse(const std::string& input) {
        Semver v;
        v.raw = input;
        size_t i = 0;
        while (i < input.size() && !std::isdigit(static_cast<unsigned char>(input[i]))) {
            ++i;
        }
        if (i >= input.size()) return v;
        int nums[3] = {0, 0, 0};
        int count = 0;
        while (i < input.size() && count < 3) {
            if (!std::isdigit(static_cast<unsigned char>(input[i]))) break;
            int val = 0;
            while (i < input.size() && std::isdigit(static_cast<unsigned char>(input[i]))) {
                val = val * 10 + (input[i] - '0');
                ++i;
            }
            nums[count++] = val;
            if (i < input.size() && input[i] == '.') {
                ++i;
            } else {
                break;
            }
        }
        v.major = nums[0];
        v.minor = nums[1];
        v.patch = nums[2];
        v.parts = count;
        return v;
    }

    int compare(const Semver& o) const {
        if (major != o.major) return major < o.major ? -1 : 1;
        if (minor != o.minor) return minor < o.minor ? -1 : 1;
        if (patch != o.patch) return patch < o.patch ? -1 : 1;
        return 0;
    }
};

struct ToolchainRequirement {
    std::string lang;         // node | go | python | rust | zig | native
    std::string spec;         // e.g. "22", ">=1.23.0", "3.12", "any"
    std::string source_file;  // e.g. "Dockerfile", ".nvmrc", "go.mod", "package.json"
    std::string resolved;     // selected installed version, empty if missing
    std::string bin_dir;      // sandbox path inside /opt/toolchains/...
    std::string goroot;       // sandbox GOROOT if lang == "go"
    bool satisfied = false;
    std::string diagnostic_zh;
    std::string remediation;

    Json to_json() const {
        Json j = Json::object();
        j["lang"] = lang;
        j["spec"] = spec;
        j["source_file"] = source_file;
        j["resolved"] = resolved;
        j["bin_dir"] = bin_dir;
        if (!goroot.empty()) j["goroot"] = goroot;
        j["satisfied"] = satisfied;
        if (!diagnostic_zh.empty()) j["diagnostic_zh"] = diagnostic_zh;
        if (!remediation.empty()) j["remediation"] = remediation;
        return j;
    }
};

struct ProjectProfile {
    std::string project_name;
    std::string repo_dir;
    std::string repo_subdir = ".";
    std::string kind = "generic";  // fullstack_web | web_service | go_cli | node_cli | python_app | rust_app | zig_app | generic
    std::string stack_summary;
    std::string backend_dir;
    std::string client_dir;
    std::string package_manager;
    std::vector<std::string> lockfiles;
    std::vector<ToolchainRequirement> toolchains;
    std::vector<std::string> missing_deps;
    std::vector<std::string> prepare_commands;
    std::string build_command;
    std::string test_command;
    std::string start_command;
    std::string data_env_key;
    std::string data_default_path;
    int default_port = 0;
    bool has_web_service = false;
    bool needs_native_build = false;
    bool ready = true;
    std::string toolchain_path;
    std::string toolchain_lib_path;
    std::string goroot;
    std::string pythonhome;

    Json to_json() const {
        Json j = Json::object();
        j["project"] = project_name;
        j["repo_subdir"] = repo_subdir;
        j["kind"] = kind;
        j["stack_summary"] = stack_summary;
        j["backend_dir"] = backend_dir;
        j["client_dir"] = client_dir;
        j["package_manager"] = package_manager;
        Json lfs = Json::array();
        for (const auto& l : lockfiles) lfs.push_back(l);
        j["lockfiles"] = std::move(lfs);
        Json tcs = Json::array();
        for (const auto& t : toolchains) tcs.push_back(t.to_json());
        j["toolchains"] = std::move(tcs);
        Json miss = Json::array();
        for (const auto& m : missing_deps) miss.push_back(m);
        j["missing_deps"] = std::move(miss);
        Json preps = Json::array();
        for (const auto& p : prepare_commands) preps.push_back(p);
        j["prepare_commands"] = std::move(preps);
        j["build_command"] = build_command;
        j["test_command"] = test_command;
        j["start_command"] = start_command;
        j["data_env_key"] = data_env_key;
        j["data_default_path"] = data_default_path;
        j["default_port"] = default_port;
        j["has_web_service"] = has_web_service;
        j["needs_native_build"] = needs_native_build;
        j["ready"] = ready;
        j["toolchain_path"] = toolchain_path;
        j["goroot"] = goroot;
        return j;
    }

    std::string to_toolchain_env() const {
        std::ostringstream oss;
        if (!toolchain_path.empty()) {
            oss << "TOOLCHAIN_PATH=" << toolchain_path << "\n";
        }
        if (!toolchain_lib_path.empty()) {
            oss << "TOOLCHAIN_LIB_PATH=" << toolchain_lib_path << "\n";
        }
        if (!goroot.empty()) {
            oss << "GOROOT=" << goroot << "\n";
        }
        if (!pythonhome.empty()) {
            oss << "PYTHONHOME=" << pythonhome << "\n";
        }
        oss << "PROJECT_KIND=" << kind << "\n";
        return oss.str();
    }
};

class ToolchainResolver {
public:
    static std::string trim(const std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        return s.substr(a, b - a);
    }

    static bool is_file(const std::string& p) {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }

    static bool is_dir(const std::string& p) {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    }

    static std::string read_text(const std::string& p, size_t max_bytes = 262144) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return "";
        std::string out;
        out.resize(max_bytes);
        in.read(&out[0], static_cast<std::streamsize>(max_bytes));
        out.resize(static_cast<size_t>(in.gcount()));
        return out;
    }

    static bool version_satisfies_atom(const Semver& candidate, const std::string& atom_raw) {
        std::string a = trim(atom_raw);
        if (a.empty() || a == "*" || a == "any" || a == "latest") return true;

        std::string op = "=";
        std::string ver_str = a;
        if (a.rfind(">=", 0) == 0 || a.rfind("<=", 0) == 0) {
            op = a.substr(0, 2);
            ver_str = trim(a.substr(2));
        } else if (a[0] == '>' || a[0] == '<' || a[0] == '^' || a[0] == '~' || a[0] == '=') {
            op = a.substr(0, 1);
            ver_str = trim(a.substr(1));
        }
        Semver req = Semver::parse(ver_str);
        if (!req.valid()) return true;

        int cmp = candidate.compare(req);
        if (op == ">=") return cmp >= 0;
        if (op == ">") return cmp > 0;
        if (op == "<=") return cmp <= 0;
        if (op == "<") return cmp < 0;
        if (op == "^") {
            if (req.major > 0) return candidate.major == req.major && cmp >= 0;
            return candidate.major == 0 && candidate.minor == req.minor && cmp >= 0;
        }
        if (op == "~") {
            return candidate.major == req.major && candidate.minor == req.minor && cmp >= 0;
        }
        // Prefix equality: "22" matches 22.x.y; "22.24" matches 22.24.y; "22.24.0" matches exact.
        if (req.parts == 1) return candidate.major == req.major;
        if (req.parts == 2) return candidate.major == req.major && candidate.minor == req.minor;
        return cmp == 0;
    }

    static bool version_satisfies(const std::string& candidate_str,
                                  const std::string& spec_raw,
                                  const std::string& lang = "") {
        Semver cand = Semver::parse(candidate_str);
        if (!cand.valid()) return false;
        std::string spec = trim(spec_raw);
        if (spec.empty() || spec == "*" || spec == "any") return true;

        // Go's `go 1.23.0` directive means minimum Go version (>=1.23.0), while explicit
        // `toolchain go1.27.0` or Node/Python pinned major uses prefix or range matching.
        if (lang == "go" && spec[0] != '>' && spec[0] != '<' && spec[0] != '=' &&
            spec[0] != '^' && spec[0] != '~' && spec.find(' ') == std::string::npos &&
            spec.find('|') == std::string::npos) {
            return version_satisfies_atom(cand, ">=" + spec);
        }

        // Split OR clauses on "||"
        size_t pos = 0;
        while (pos <= spec.size()) {
            size_t bar = spec.find("||", pos);
            std::string clause = (bar == std::string::npos) ? spec.substr(pos) : spec.substr(pos, bar - pos);
            clause = trim(clause);
            if (!clause.empty()) {
                // Split AND atoms on whitespace or comma.
                std::vector<std::string> atoms;
                std::string cur;
                for (char ch : clause) {
                    if (ch == ',' || std::isspace(static_cast<unsigned char>(ch))) {
                        if (!cur.empty()) {
                            atoms.push_back(cur);
                            cur.clear();
                        }
                    } else {
                        cur.push_back(ch);
                    }
                }
                if (!cur.empty()) atoms.push_back(cur);

                // Merge lone operator tokens like ">= 20.0.0" -> ">=20.0.0"
                std::vector<std::string> merged;
                for (size_t i = 0; i < atoms.size(); ++i) {
                    if ((atoms[i] == ">=" || atoms[i] == "<=" || atoms[i] == ">" ||
                         atoms[i] == "<" || atoms[i] == "=") && i + 1 < atoms.size()) {
                        merged.push_back(atoms[i] + atoms[i + 1]);
                        ++i;
                    } else {
                        merged.push_back(atoms[i]);
                    }
                }
                bool clause_ok = !merged.empty();
                for (const auto& atom : merged) {
                    if (!version_satisfies_atom(cand, atom)) {
                        clause_ok = false;
                        break;
                    }
                }
                if (clause_ok) return true;
            }
            if (bar == std::string::npos) break;
            pos = bar + 2;
        }
        return false;
    }

    static std::map<std::string, std::vector<std::string>> list_installed_toolchains(
        const std::string& toolchains_root,
        const std::string& zig_root = "") {
        std::map<std::string, std::vector<std::string>> found;
        static const char* const kLangs[] = {"node", "go", "python", "rust"};
        for (const char* lang : kLangs) {
            std::string ldir = toolchains_root + "/" + lang;
            DIR* d = ::opendir(ldir.c_str());
            if (!d) continue;
            struct dirent* e;
            while ((e = ::readdir(d)) != nullptr) {
                if (e->d_name[0] == '.') continue;
                std::string vdir = ldir + "/" + e->d_name;
                if (is_dir(vdir + "/bin") || is_dir(vdir)) {
                    found[lang].push_back(e->d_name);
                }
            }
            ::closedir(d);
            std::sort(found[lang].begin(), found[lang].end(),
                      [](const std::string& a, const std::string& b) {
                          return Semver::parse(a).compare(Semver::parse(b)) > 0;
                      });
        }
        if (is_dir(toolchains_root + "/native/bin")) {
            found["native"].push_back("system");
        }
        if (!zig_root.empty() && is_file(zig_root + "/zig")) {
            found["zig"].push_back("0.16.0");
        } else if (is_dir(toolchains_root + "/zig")) {
            DIR* d = ::opendir((toolchains_root + "/zig").c_str());
            if (d) {
                struct dirent* e;
                while ((e = ::readdir(d)) != nullptr) {
                    if (e->d_name[0] == '.') continue;
                    found["zig"].push_back(e->d_name);
                }
                ::closedir(d);
            }
        }
        return found;
    }

    static std::string select_best_version(const std::vector<std::string>& installed,
                                           const std::string& spec,
                                           const std::string& lang = "") {
        std::vector<std::string> sorted = installed;
        std::sort(sorted.begin(), sorted.end(), [](const std::string& a, const std::string& b) {
            return Semver::parse(a).compare(Semver::parse(b)) > 0;
        });
        for (const auto& v : sorted) {
            if (version_satisfies(v, spec, lang)) return v;
        }
        return "";
    }

    static std::string join_vec(const std::vector<std::string>& items, const std::string& sep) {
        std::string out;
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out += sep;
            out += items[i];
        }
        return out;
    }

    static bool extract_dockerfile_from_version(const std::string& dockerfile_text,
                                                const std::string& image_prefix,
                                                std::string& version_out) {
        std::istringstream in(dockerfile_text);
        std::string line;
        while (std::getline(in, line)) {
            std::string t = trim(line);
            if (t.size() < 6) continue;
            std::string upper = t.substr(0, 5);
            for (auto& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (upper != "FROM ") continue;
            std::string rest = trim(t.substr(5));
            // Skip optional --platform=...
            if (rest.rfind("--platform=", 0) == 0) {
                size_t sp = rest.find(' ');
                if (sp == std::string::npos) continue;
                rest = trim(rest.substr(sp + 1));
            }
            size_t sp = rest.find_first_of(" \t");
            std::string img = (sp == std::string::npos) ? rest : rest.substr(0, sp);
            size_t slash = img.rfind('/');
            if (slash != std::string::npos) img = img.substr(slash + 1);
            std::string needle = image_prefix + ":";
            if (img.rfind(needle, 0) == 0) {
                std::string tag = img.substr(needle.size());
                // Extract leading numeric version (e.g. "22-alpine" -> "22", "22.14-slim" -> "22.14")
                std::string num;
                for (char c : tag) {
                    if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
                        num.push_back(c);
                    } else {
                        break;
                    }
                }
                while (!num.empty() && num.back() == '.') num.pop_back();
                if (!num.empty()) {
                    version_out = num;
                    return true;
                }
            }
        }
        return false;
    }

    static int extract_dockerfile_expose_port(const std::string& dockerfile_text) {
        std::istringstream in(dockerfile_text);
        std::string line;
        while (std::getline(in, line)) {
            std::string t = trim(line);
            if (t.size() < 8) continue;
            std::string upper = t.substr(0, 7);
            for (auto& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (upper == "EXPOSE ") {
                int p = std::atoi(trim(t.substr(7)).c_str());
                if (p >= 1024 && p <= 65535) return p;
            }
        }
        return 0;
    }

    static bool extract_tool_versions_lang(const std::string& text,
                                           const std::string& key,
                                           std::string& version_out) {
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            std::string t = trim(line);
            if (t.empty() || t[0] == '#') continue;
            std::istringstream ls(t);
            std::string k, v;
            if ((ls >> k >> v) && k == key && !v.empty()) {
                version_out = v;
                return true;
            }
        }
        return false;
    }

    static bool has_native_node_dep(const Json& pkg_json) {
        static const char* const kNative[] = {
            "sqlite3", "better-sqlite3", "bcrypt", "sharp", "canvas", "node-gyp", "ffi-napi"
        };
        const char* sections[] = {"dependencies", "devDependencies", "optionalDependencies"};
        for (const char* sec : sections) {
            const Json* obj = pkg_json.get(sec);
            if (!obj || !obj->is_object()) continue;
            for (const char* dep : kNative) {
                if (obj->get(dep) != nullptr) return true;
            }
        }
        return false;
    }

    static void resolve_requirement(ToolchainRequirement& req,
                                    const std::map<std::string, std::vector<std::string>>& installed,
                                    const std::string& toolchains_root) {
        auto it = installed.find(req.lang);
        if (it == installed.end() || it->second.empty()) {
            req.satisfied = false;
            req.diagnostic_zh = "缺少 " + req.lang + " 工具链（项目 " + req.source_file +
                                " 要求 " + req.spec + "），当前设备未安装该工具链。";
            req.remediation = "运行 ohdev toolchains 查看已安装工具链，或导入/安装对应 ARM64 musl 工具链包。";
            return;
        }
        if (req.lang == "native") {
            req.resolved = "system";
            req.bin_dir = "/opt/toolchains/native/bin";
            req.satisfied = true;
            return;
        }
        if (req.lang == "zig") {
            req.resolved = it->second.front();
            req.bin_dir = "/opt/zig";
            req.satisfied = true;
            return;
        }
        std::string best = select_best_version(it->second, req.spec, req.lang);
        if (best.empty()) {
            req.satisfied = false;
            req.diagnostic_zh = "工具链版本不满足：" + req.source_file + " 要求 " + req.lang + " " +
                                req.spec + "，当前设备仅安装 [" + join_vec(it->second, ", ") + "]。";
            req.remediation = "请安装匹配 " + req.lang + " " + req.spec +
                              " 的 ARM64 musl 工具链，或使用 `ohdev toolchain <项目> set " + req.lang +
                              "=<版本>` 显式切换。";
            return;
        }
        req.resolved = best;
        req.bin_dir = "/opt/toolchains/" + req.lang + "/" + best + "/bin";
        if (req.lang == "go") {
            std::string cand_goroot = toolchains_root + "/go/" + best + "/usr/lib/go";
            if (is_dir(cand_goroot)) {
                req.goroot = "/opt/toolchains/go/" + best + "/usr/lib/go";
            } else {
                req.goroot = "/opt/toolchains/go/" + best;
            }
        }
        req.satisfied = true;
    }

    static ProjectProfile inspect(const std::string& project_name,
                                  const std::string& repo_dir,
                                  const std::string& toolchains_root,
                                  const std::string& zig_root = "",
                                  const std::string& repo_subdir = ".") {
        ProjectProfile prof;
        prof.project_name = project_name;
        prof.repo_dir = repo_dir;
        prof.repo_subdir = repo_subdir;

        auto installed = list_installed_toolchains(toolchains_root, zig_root);
        std::string dockerfile_txt = read_text(repo_dir + "/Dockerfile");
        std::string tool_versions_txt = read_text(repo_dir + "/.tool-versions");
        std::string npmrc_txt = read_text(repo_dir + "/.npmrc");
        bool ignore_scripts = npmrc_txt.find("ignore-scripts=true") != std::string::npos;

        // Detect Node.js (single-package OR full-stack backend/ + client/)
        bool has_root_pkg = is_file(repo_dir + "/package.json");
        bool has_backend_pkg = is_file(repo_dir + "/backend/package.json");
        bool has_client_pkg = is_file(repo_dir + "/client/package.json");
        bool has_server_pkg = !has_backend_pkg && is_file(repo_dir + "/server/package.json");
        bool has_frontend_pkg = !has_client_pkg && is_file(repo_dir + "/frontend/package.json");

        if (has_backend_pkg || has_client_pkg || has_server_pkg || has_frontend_pkg || has_root_pkg) {
            std::string bdir = has_backend_pkg ? "backend" : (has_server_pkg ? "server" : "");
            std::string cdir = has_client_pkg ? "client" : (has_frontend_pkg ? "frontend" : "");
            prof.backend_dir = bdir;
            prof.client_dir = cdir;

            std::string node_spec = "any";
            std::string node_src = "package.json";
            if (is_file(repo_dir + "/.nvmrc")) {
                std::string s = trim(read_text(repo_dir + "/.nvmrc", 256));
                if (!s.empty()) { node_spec = s; node_src = ".nvmrc"; }
            } else if (is_file(repo_dir + "/.node-version")) {
                std::string s = trim(read_text(repo_dir + "/.node-version", 256));
                if (!s.empty()) { node_spec = s; node_src = ".node-version"; }
            } else if (extract_tool_versions_lang(tool_versions_txt, "nodejs", node_spec)) {
                node_src = ".tool-versions";
            } else if (extract_dockerfile_from_version(dockerfile_txt, "node", node_spec)) {
                node_src = "Dockerfile";
            }

            auto parse_pkg = [&](const std::string& rel) -> Json {
                Json j;
                std::string path = rel.empty() ? (repo_dir + "/package.json") : (repo_dir + "/" + rel + "/package.json");
                Json::parse(read_text(path), j);
                return j;
            };

            Json root_pkg = has_root_pkg ? parse_pkg("") : Json::object();
            Json back_pkg = !bdir.empty() ? parse_pkg(bdir) : Json::object();
            Json cli_pkg = !cdir.empty() ? parse_pkg(cdir) : Json::object();

            if (node_spec == "any") {
                for (const Json* pj : {&root_pkg, &back_pkg, &cli_pkg}) {
                    if (const Json* eng = pj->get("engines")) {
                        std::string ns = eng->get_string("node");
                        if (!ns.empty()) {
                            node_spec = ns;
                            node_src = "package.json engines.node";
                            break;
                        }
                    }
                }
            }

            // Lockfile & package manager detection
            auto check_lock = [&](const std::string& rel) -> std::string {
                std::string base = rel.empty() ? repo_dir : (repo_dir + "/" + rel);
                std::string pfx = rel.empty() ? "" : (rel + "/");
                if (is_file(base + "/package-lock.json")) {
                    prof.lockfiles.push_back(pfx + "package-lock.json");
                    return "npm";
                }
                if (is_file(base + "/pnpm-lock.yaml")) {
                    prof.lockfiles.push_back(pfx + "pnpm-lock.yaml");
                    return "pnpm";
                }
                if (is_file(base + "/yarn.lock")) {
                    prof.lockfiles.push_back(pfx + "yarn.lock");
                    return "yarn";
                }
                return "npm";
            };

            std::string pm = "npm";
            if (!bdir.empty()) pm = check_lock(bdir);
            if (!cdir.empty()) pm = check_lock(cdir);
            if (has_root_pkg) pm = check_lock("");
            prof.package_manager = pm;

            bool needs_native = has_native_node_dep(root_pkg) ||
                                has_native_node_dep(back_pkg) ||
                                has_native_node_dep(cli_pkg);
            prof.needs_native_build = needs_native;

            ToolchainRequirement node_req;
            node_req.lang = "node";
            node_req.spec = node_spec;
            node_req.source_file = node_src;
            resolve_requirement(node_req, installed, toolchains_root);
            prof.toolchains.push_back(node_req);

            if (needs_native) {
                ToolchainRequirement py_req;
                py_req.lang = "python";
                py_req.spec = "any";
                py_req.source_file = "node-gyp (native addon)";
                resolve_requirement(py_req, installed, toolchains_root);
                prof.toolchains.push_back(py_req);

                ToolchainRequirement nat_req;
                nat_req.lang = "native";
                nat_req.spec = "gcc/g++/make";
                nat_req.source_file = "node-gyp (native addon)";
                resolve_requirement(nat_req, installed, toolchains_root);
                prof.toolchains.push_back(nat_req);
            }

            auto install_cmd = [&](const std::string& rel, bool has_lock) -> std::string {
                std::string cmd;
                if (pm == "pnpm") cmd = has_lock ? "pnpm install --frozen-lockfile" : "pnpm install";
                else if (pm == "yarn") cmd = has_lock ? "yarn install --frozen-lockfile" : "yarn install";
                else cmd = has_lock ? "npm ci" : "npm install";
                return rel.empty() ? cmd : ("(cd " + rel + " && " + cmd + ")");
            };

            if (!bdir.empty() && !cdir.empty()) {
                prof.kind = "fullstack_web";
                prof.has_web_service = true;
                prof.stack_summary = "Node.js 全栈 Web (" + cdir + " + " + bdir + ")";
                bool has_cli_lock = is_file(repo_dir + "/" + cdir + "/package-lock.json") ||
                                    is_file(repo_dir + "/" + cdir + "/pnpm-lock.yaml") ||
                                    is_file(repo_dir + "/" + cdir + "/yarn.lock");
                bool has_back_lock = is_file(repo_dir + "/" + bdir + "/package-lock.json") ||
                                     is_file(repo_dir + "/" + bdir + "/pnpm-lock.yaml") ||
                                     is_file(repo_dir + "/" + bdir + "/yarn.lock");
                prof.prepare_commands.push_back(install_cmd(cdir, has_cli_lock));
                prof.prepare_commands.push_back(install_cmd(bdir, has_back_lock));
                if (needs_native && ignore_scripts) {
                    prof.prepare_commands.push_back(
                        "(cd " + bdir + "/node_modules/sqlite3 && ../.bin/node-gyp rebuild)");
                }
                std::string build_client = "(cd " + cdir + " && npm run build)";
                if (is_dir(repo_dir + "/" + bdir + "/src")) {
                    build_client += " && mkdir -p " + bdir + "/src/static && cp -r " + cdir + "/dist/* " + bdir + "/src/static/";
                }
                prof.build_command = build_client;
                if (const Json* scripts = back_pkg.get("scripts")) {
                    if (!scripts->get_string("test").empty()) {
                        prof.test_command = "(cd " + bdir + " && npm test)";
                    }
                }
                std::string main_entry = back_pkg.get_string("main", "src/index.js");
                if (is_file(repo_dir + "/" + bdir + "/src/index.js")) main_entry = "src/index.js";
                prof.start_command = "cd " + bdir + " && exec node " + main_entry;
                prof.default_port = extract_dockerfile_expose_port(dockerfile_txt);
                if (prof.default_port <= 0) prof.default_port = 3000;
                std::string sqlite_js = read_text(repo_dir + "/" + bdir + "/src/persistence/sqlite.js", 4096);
                if (sqlite_js.find("SQLITE_DB_LOCATION") != std::string::npos) {
                    prof.data_env_key = "SQLITE_DB_LOCATION";
                    prof.data_default_path = "/app/state/todo.db";
                    if (!prof.test_command.empty()) {
                        prof.test_command = "(cd " + bdir + " && SQLITE_DB_LOCATION=/tmp/test-todo.db npm test)";
                    }
                }
            } else {
                const Json& active_pkg = !bdir.empty() ? back_pkg : root_pkg;
                std::string sub = bdir;
                bool has_lock = !prof.lockfiles.empty();
                prof.prepare_commands.push_back(install_cmd(sub, has_lock));
                if (needs_native && ignore_scripts) {
                    std::string pfx = sub.empty() ? "" : (sub + "/");
                    prof.prepare_commands.push_back(
                        "(cd " + pfx + "node_modules/sqlite3 && ../.bin/node-gyp rebuild)");
                }
                const Json* scripts = active_pkg.get("scripts");
                if (scripts && !scripts->get_string("build").empty()) {
                    prof.build_command = sub.empty() ? "npm run build" : ("(cd " + sub + " && npm run build)");
                }
                if (scripts && !scripts->get_string("test").empty()) {
                    prof.test_command = sub.empty() ? "npm test" : ("(cd " + sub + " && npm test)");
                }
                const Json* deps = active_pkg.get("dependencies");
                bool is_web = (deps && (deps->get("express") != nullptr || deps->get("fastify") != nullptr ||
                                        deps->get("koa") != nullptr || deps->get("hono") != nullptr ||
                                        deps->get("next") != nullptr)) ||
                              (scripts && (!scripts->get_string("start").empty() || !scripts->get_string("dev").empty()));
                if (is_web) {
                    prof.kind = "web_service";
                    prof.has_web_service = true;
                    prof.stack_summary = "Node.js Web 服务";
                    if (scripts && !scripts->get_string("start").empty()) {
                        prof.start_command = sub.empty() ? "npm start" : ("cd " + sub + " && npm start");
                    } else if (is_file(repo_dir + "/src/index.js")) {
                        prof.start_command = "exec node src/index.js";
                    } else if (scripts && !scripts->get_string("dev").empty()) {
                        prof.start_command = sub.empty() ? "npm run dev" : ("cd " + sub + " && npm run dev");
                    }
                    prof.default_port = extract_dockerfile_expose_port(dockerfile_txt);
                    if (prof.default_port <= 0) prof.default_port = 3000;
                    std::string sqlite_js = read_text(repo_dir + "/src/persistence/sqlite.js", 4096);
                    if (sqlite_js.find("SQLITE_DB_LOCATION") != std::string::npos) {
                        prof.data_env_key = "SQLITE_DB_LOCATION";
                        prof.data_default_path = "/app/state/todo.db";
                    }
                } else {
                    prof.kind = "node_cli";
                    prof.stack_summary = "Node.js CLI/库";
                }
            }
        } else if (is_file(repo_dir + "/go.mod")) {
            prof.kind = "go_cli";
            prof.stack_summary = "Go CLI / 后端项目";
            std::string gomod = read_text(repo_dir + "/go.mod", 32768);
            std::string go_spec = "any";
            std::string go_src = "go.mod";
            std::istringstream in(gomod);
            std::string line;
            while (std::getline(in, line)) {
                std::string t = trim(line);
                if (t.rfind("go ", 0) == 0 && go_spec == "any") {
                    go_spec = trim(t.substr(3));
                    go_src = "go.mod (go " + go_spec + ")";
                } else if (t.rfind("toolchain ", 0) == 0) {
                    std::string tc = trim(t.substr(10));
                    if (tc.rfind("go", 0) == 0) tc = tc.substr(2);
                    if (!tc.empty()) {
                        go_spec = ">=" + tc;
                        go_src = "go.mod (toolchain)";
                    }
                }
            }
            if (is_file(repo_dir + "/go.sum")) {
                prof.lockfiles.push_back("go.sum");
            }
            prof.package_manager = "go";
            ToolchainRequirement go_req;
            go_req.lang = "go";
            go_req.spec = go_spec;
            go_req.source_file = go_src;
            resolve_requirement(go_req, installed, toolchains_root);
            prof.toolchains.push_back(go_req);

            prof.prepare_commands.push_back("go mod download");
            prof.build_command = is_file(repo_dir + "/main.go") ? "go build ." : "go build ./...";
            prof.test_command = "go test ./...";
        } else if (is_file(repo_dir + "/pyproject.toml") || is_file(repo_dir + "/requirements.txt")) {
            prof.kind = "python_app";
            prof.stack_summary = "Python 项目";
            std::string py_spec = "any";
            std::string py_src = "pyproject.toml";
            if (is_file(repo_dir + "/.python-version")) {
                std::string s = trim(read_text(repo_dir + "/.python-version", 128));
                if (!s.empty()) { py_spec = s; py_src = ".python-version"; }
            } else {
                std::string pyp = read_text(repo_dir + "/pyproject.toml", 32768);
                size_t p = pyp.find("requires-python");
                if (p != std::string::npos) {
                    size_t q1 = pyp.find('"', p);
                    size_t q2 = (q1 != std::string::npos) ? pyp.find('"', q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        py_spec = pyp.substr(q1 + 1, q2 - q1 - 1);
                        py_src = "pyproject.toml requires-python";
                    }
                }
            }
            if (is_file(repo_dir + "/requirements.txt")) prof.lockfiles.push_back("requirements.txt");
            if (is_file(repo_dir + "/uv.lock")) prof.lockfiles.push_back("uv.lock");
            if (is_file(repo_dir + "/poetry.lock")) prof.lockfiles.push_back("poetry.lock");
            prof.package_manager = "pip";
            ToolchainRequirement py_req;
            py_req.lang = "python";
            py_req.spec = py_spec;
            py_req.source_file = py_src;
            resolve_requirement(py_req, installed, toolchains_root);
            prof.toolchains.push_back(py_req);

            if (is_file(repo_dir + "/requirements.txt")) {
                prof.prepare_commands.push_back("python3 -m pip install -r requirements.txt");
            }
            prof.test_command = "python3 -m unittest discover";
        } else if (is_file(repo_dir + "/Cargo.toml")) {
            prof.kind = "rust_app";
            prof.stack_summary = "Rust / Cargo 项目";
            std::string rs_spec = "any";
            std::string rs_src = "Cargo.toml";
            if (is_file(repo_dir + "/rust-toolchain.toml")) {
                std::string rt = read_text(repo_dir + "/rust-toolchain.toml", 4096);
                size_t p = rt.find("channel");
                if (p != std::string::npos) {
                    size_t q1 = rt.find('"', p);
                    size_t q2 = (q1 != std::string::npos) ? rt.find('"', q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        rs_spec = rt.substr(q1 + 1, q2 - q1 - 1);
                        rs_src = "rust-toolchain.toml";
                    }
                }
            }
            if (is_file(repo_dir + "/Cargo.lock")) prof.lockfiles.push_back("Cargo.lock");
            prof.package_manager = "cargo";
            ToolchainRequirement rs_req;
            rs_req.lang = "rust";
            rs_req.spec = rs_spec;
            rs_req.source_file = rs_src;
            resolve_requirement(rs_req, installed, toolchains_root);
            prof.toolchains.push_back(rs_req);
            prof.build_command = "cargo build";
            prof.test_command = "cargo test";
        } else if (is_file(repo_dir + "/build.zig")) {
            prof.kind = "zig_app";
            prof.stack_summary = "Zig 项目";
            if (is_file(repo_dir + "/build.zig.zon")) prof.lockfiles.push_back("build.zig.zon");
            ToolchainRequirement zig_req;
            zig_req.lang = "zig";
            zig_req.spec = "0.16.0";
            zig_req.source_file = "build.zig";
            resolve_requirement(zig_req, installed, toolchains_root);
            prof.toolchains.push_back(zig_req);
            prof.build_command = "zig build";
            prof.test_command = "zig build test";
        }

        // Compose PATH, LD_LIBRARY_PATH, and collect missing dependency diagnostics.
        std::vector<std::string> path_parts;
        std::vector<std::string> lib_parts;
        std::set<std::string> seen_paths;
        std::set<std::string> seen_libs;
        prof.ready = true;
        for (const auto& tc : prof.toolchains) {
            if (!tc.satisfied) {
                prof.ready = false;
                prof.missing_deps.push_back(tc.diagnostic_zh + " " + tc.remediation);
            } else {
                if (!tc.bin_dir.empty() && seen_paths.insert(tc.bin_dir).second) {
                    path_parts.push_back(tc.bin_dir);
                }
                if (tc.lang == "go" && !tc.goroot.empty()) {
                    prof.goroot = tc.goroot;
                }
                if (tc.lang == "python" && !tc.resolved.empty()) {
                    prof.pythonhome = "/opt/toolchains/python/" + tc.resolved + "/usr";
                    std::string ul = "/opt/toolchains/python/" + tc.resolved + "/usr/lib";
                    if (seen_libs.insert(ul).second) lib_parts.push_back(ul);
                }
            }
        }
        // Check missing package manager if pnpm/yarn requested.
        if (prof.package_manager == "pnpm" || prof.package_manager == "yarn") {
            bool found_pm = false;
            for (const auto& tc : prof.toolchains) {
                if (tc.lang == "node" && tc.satisfied) {
                    std::string host_bin = toolchains_root + "/node/" + tc.resolved + "/bin/" + prof.package_manager;
                    if (is_file(host_bin)) found_pm = true;
                }
            }
            if (!found_pm) {
                prof.ready = false;
                prof.missing_deps.push_back(
                    "锁文件要求包管理器 " + prof.package_manager +
                    "，但当前工具链未包含它。请安装对应包管理器或使用 npm 锁文件。");
            }
        }
        // Include native tools dir if installed even for non-native projects (curl, jq, make).
        if (is_dir(toolchains_root + "/native/bin") &&
            seen_paths.insert("/opt/toolchains/native/bin").second) {
            path_parts.push_back("/opt/toolchains/native/bin");
        }
        prof.toolchain_path = join_vec(path_parts, ":");
        prof.toolchain_lib_path = join_vec(lib_parts, ":");
        return prof;
    }
};

}  // namespace ohdev

#endif
