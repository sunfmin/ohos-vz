#ifndef OHAGENT_WEB_SERVICE_H
#define OHAGENT_WEB_SERVICE_H

#include "json.h"
#include "redactor.h"
#include "selection_handoff.h"

#include <algorithm>
#include <cctype>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace ohagent {

struct WebDomTarget {
    std::string url;
    std::string page_title;
    std::string tag;
    std::string dom_id;
    std::string class_name;
    std::string text;
    std::string placeholder;
    std::string selector;
    RectI rect;

    Json to_json() const {
        Json j = Json::object();
        j["url"] = Redactor::redact(url);
        j["page_title"] = Redactor::redact(page_title);
        j["tag"] = tag;
        j["id"] = dom_id;
        j["class_name"] = class_name;
        j["text"] = Redactor::redact(text);
        j["placeholder"] = Redactor::redact(placeholder);
        j["selector"] = selector;
        j["rect"] = rect.to_json();
        return j;
    }
};

struct WebSourceMatch {
    bool found = false;
    std::string rel_file;
    int line = 0;
    std::string matched_token;
    std::string snippet;
};

class WebServiceHelper {
public:
    static std::string read_log_tail(const std::string& path, size_t max_lines = 80, size_t max_bytes = 24576) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return "";
        in.seekg(0, std::ios::end);
        std::streamoff sz = in.tellg();
        if (sz <= 0) return "";
        std::streamoff start = (sz > static_cast<std::streamoff>(max_bytes))
                                   ? (sz - static_cast<std::streamoff>(max_bytes))
                                   : 0;
        in.seekg(start, std::ios::beg);
        std::string raw(static_cast<size_t>(sz - start), '\0');
        in.read(&raw[0], static_cast<std::streamsize>(raw.size()));
        if (start > 0) {
            size_t nl = raw.find('\n');
            if (nl != std::string::npos) raw.erase(0, nl + 1);
        }
        std::vector<std::string> lines;
        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line)) lines.push_back(line);
        size_t begin = (lines.size() > max_lines) ? (lines.size() - max_lines) : 0;
        std::ostringstream out;
        for (size_t i = begin; i < lines.size(); ++i) {
            out << lines[i] << "\n";
        }
        return Redactor::redact(out.str());
    }

    static bool is_searchable_source_file(const std::string& name) {
        static const char* const kExts[] = {
            ".jsx", ".tsx", ".js", ".ts", ".mjs", ".cjs",
            ".html", ".css", ".scss", ".vue", ".svelte",
            ".go", ".py", ".zig"
        };
        for (const char* ext : kExts) {
            size_t elen = std::strlen(ext);
            if (name.size() > elen && name.compare(name.size() - elen, elen, ext) == 0) {
                return true;
            }
        }
        return false;
    }

    static void collect_source_files(const std::string& root,
                                     const std::string& rel,
                                     std::vector<std::string>& out,
                                     int depth = 0) {
        if (depth > 6 || out.size() >= 256) return;
        std::string cur = rel.empty() ? root : (root + "/" + rel);
        DIR* d = ::opendir(cur.c_str());
        if (!d) return;
        struct dirent* e;
        while ((e = ::readdir(d)) != nullptr) {
            std::string name = e->d_name;
            if (name == "." || name == ".." || name == ".git" || name == "node_modules" ||
                name == "dist" || name == "build" || name == "spec" || name == "test" ||
                name == "tests" || name == ".zig-cache" || name == "zig-out") {
                continue;
            }
            std::string child_rel = rel.empty() ? name : (rel + "/" + name);
            if (child_rel == "backend/src/static" || child_rel == "server/src/static") continue;
            std::string full = root + "/" + child_rel;
            struct stat st {};
            if (::lstat(full.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) continue;
            if (S_ISDIR(st.st_mode)) {
                collect_source_files(root, child_rel, out, depth + 1);
            } else if (S_ISREG(st.st_mode) && st.st_size <= 256 * 1024 && is_searchable_source_file(name)) {
                out.push_back(child_rel);
                if (out.size() >= 256) break;
            }
        }
        ::closedir(d);
    }

    static WebSourceMatch locate_dom_source(const std::string& repo_dir, const WebDomTarget& target) {
        WebSourceMatch match;
        if (repo_dir.empty()) return match;

        std::vector<std::string> needles;
        auto push_needle = [&](const std::string& s) {
            std::string t = s;
            while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front()))) t.erase(t.begin());
            while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
            if (t.size() >= 3 && t.size() <= 96) {
                if (std::find(needles.begin(), needles.end(), t) == needles.end()) {
                    needles.push_back(t);
                }
            }
        };

        // First line of DOM text, placeholder, DOM id, and distinctive class tokens.
        if (!target.text.empty()) {
            size_t nl = target.text.find('\n');
            push_needle(nl == std::string::npos ? target.text : target.text.substr(0, nl));
        }
        push_needle(target.placeholder);
        push_needle(target.dom_id);
        if (!target.class_name.empty()) {
            std::istringstream cs(target.class_name);
            std::string tok;
            while (cs >> tok) {
                if (tok.size() >= 4 && tok != "btn" && tok != "row" && tok != "col" &&
                    tok != "container" && tok != "text-center") {
                    push_needle(tok);
                }
            }
        }

        std::vector<std::string> files;
        collect_source_files(repo_dir, "", files);
        std::sort(files.begin(), files.end());

        // Search prioritized needles across source files; prefer src/ files.
        int best_score = -1;
        for (const auto& needle : needles) {
            for (const auto& rel : files) {
                std::ifstream in(repo_dir + "/" + rel);
                if (!in) continue;
                std::string line;
                int lno = 0;
                while (std::getline(in, line)) {
                    ++lno;
                    if (line.find(needle) != std::string::npos) {
                        int score = 100;
                        if (needle == target.text || (!target.text.empty() && target.text.rfind(needle, 0) == 0)) {
                            score += 50;
                        }
                        if (needle == target.dom_id) score += 40;
                        if (rel.find("/src/") != std::string::npos || rel.rfind("src/", 0) == 0) {
                            score += 25;
                        }
                        if (score > best_score) {
                            best_score = score;
                            match.found = true;
                            match.rel_file = rel;
                            match.line = lno;
                            match.matched_token = needle;
                        }
                        break;
                    }
                }
            }
            if (match.found && best_score >= 150) break;
        }

        if (match.found) {
            match.snippet = SelectionHandoff::extract_safe_source_snippet(repo_dir, match.rel_file, match.line, 10);
        }
        return match;
    }

    static std::string build_web_selection_prompt(const std::string& project,
                                                  const std::string& repo_path,
                                                  const WebDomTarget& target,
                                                  const WebSourceMatch& match,
                                                  const std::string& test_cmd,
                                                  const std::string& build_cmd,
                                                  const std::string& instruction) {
        std::ostringstream oss;
        oss << "用户在设备内浏览器打开本地运行的全栈 Web 服务，圈选了页面上的真实 DOM 元素，并提出修改要求。\n\n"
            << "【用户指令】\n" << instruction << "\n\n"
            << "【人确认的浏览器页面证据】\n"
            << "- 项目: " << project << "（仓库路径 " << repo_path << "）\n"
            << "- 本地服务地址: " << target.url << "\n"
            << "- 页面标题: " << target.page_title << "\n"
            << "- 命中元素: <" << (target.tag.empty() ? "element" : target.tag) << ">"
            << (target.dom_id.empty() ? "" : (" id=\"" + target.dom_id + "\""))
            << (target.class_name.empty() ? "" : (" class=\"" + target.class_name + "\""))
            << (target.text.empty() ? "" : (" text=\"" + target.text + "\""))
            << (target.placeholder.empty() ? "" : (" placeholder=\"" + target.placeholder + "\"")) << "\n"
            << "- 元素矩形: x=" << target.rect.x << ", y=" << target.rect.y
            << ", w=" << target.rect.w << ", h=" << target.rect.h << "\n";
        if (match.found) {
            oss << "- 源码定位: " << match.rel_file << ":" << match.line
                << "（匹配 \"" << match.matched_token << "\"）\n";
            if (!match.snippet.empty()) {
                oss << "\n【相关源码片段】\n" << match.snippet << "\n";
            }
        }
        oss << "\n【执行要求】\n"
            << "1. 仅在当前项目副本内做最小、真实的源码修改（前端或后端 API），保持锁文件与持久化数据（如 SQLite 数据库）完整。\n"
            << "2. 如果修改了前端或后端对应接口文本/逻辑，请同步更新对应单元测试。\n";
        if (!build_cmd.empty()) {
            oss << "3. 若修改了前端源码，运行构建命令 `" << build_cmd << "` 刷新构建产物。\n";
        }
        if (!test_cmd.empty()) {
            oss << "4. 运行项目原有单测命令 `" << test_cmd << "` 并确认全部通过。\n";
        }
        oss << "5. 不要执行 `git commit` 或 `git push`，完成后用简洁中文总结修改内容与测试结果。\n";
        return oss.str();
    }
};

}  // namespace ohagent

#endif
