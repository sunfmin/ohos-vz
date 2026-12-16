#ifndef OHAGENT_REDACTOR_H
#define OHAGENT_REDACTOR_H

#include <cctype>
#include <string>
#include <vector>

namespace ohagent {

// Scrub secrets (API keys, OAuth/JWT bearer tokens, auth.json token fields, env secrets)
// before persisting logs, audit entries, or sending text to the UI.
class Redactor {
public:
    static std::string redact(const std::string& input) {
        if (input.empty()) return input;
        std::string s = input;
        s = redact_json_secret_fields(s);
        s = redact_env_assignments(s);
        s = redact_bearer_tokens(s);
        s = redact_jwt_tokens(s);
        s = redact_prefixed_keys(s);
        return s;
    }

private:
    static bool is_token_char(unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-' || c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
    }

    static std::string redact_prefixed_keys(const std::string& in) {
        static const char* const kPrefixes[] = {
            "sk-proj-", "sk-live-", "sk-test-", "sk-ant-", "sk-",
            "sess-", "ghp_", "gho_", "ghu_", "ghs_", "github_pat_"
        };
        std::string out;
        out.reserve(in.size());
        size_t i = 0;
        while (i < in.size()) {
            bool matched = false;
            for (const char* prefix : kPrefixes) {
                size_t plen = std::char_traits<char>::length(prefix);
                if (i + plen < in.size() && in.compare(i, plen, prefix) == 0) {
                    bool boundary = (i == 0) || !std::isalnum(static_cast<unsigned char>(in[i - 1]));
                    if (!boundary) continue;
                    size_t j = i + plen;
                    while (j < in.size() && is_token_char(static_cast<unsigned char>(in[j]))) ++j;
                    if (j - (i + plen) >= 8) {
                        out += "[REDACTED_KEY]";
                        i = j;
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) {
                out.push_back(in[i++]);
            }
        }
        return out;
    }

    static std::string redact_bearer_tokens(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        size_t i = 0;
        while (i < in.size()) {
            if (i + 7 < in.size() &&
                (in.compare(i, 7, "Bearer ") == 0 || in.compare(i, 7, "bearer ") == 0)) {
                out += "Bearer [REDACTED_TOKEN]";
                i += 7;
                while (i < in.size() && in[i] == ' ') ++i;
                while (i < in.size() && is_token_char(static_cast<unsigned char>(in[i]))) ++i;
            } else {
                out.push_back(in[i++]);
            }
        }
        return out;
    }

    static std::string redact_jwt_tokens(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        size_t i = 0;
        while (i < in.size()) {
            if (i + 12 < in.size() && in.compare(i, 3, "eyJ") == 0) {
                size_t j = i;
                int dots = 0;
                while (j < in.size() && is_token_char(static_cast<unsigned char>(in[j]))) {
                    if (in[j] == '.') ++dots;
                    ++j;
                }
                if (dots == 2 && j - i >= 24) {
                    out += "[REDACTED_JWT]";
                    i = j;
                    continue;
                }
            }
            out.push_back(in[i++]);
        }
        return out;
    }

    static std::string redact_json_secret_fields(const std::string& in) {
        static const char* const kFields[] = {
            "\"access_token\"", "\"refresh_token\"", "\"id_token\"",
            "\"OPENAI_API_KEY\"", "\"CODEX_API_KEY\"", "\"api_key\"",
            "\"client_secret\"", "\"authorization\""
        };
        std::string out;
        out.reserve(in.size());
        size_t i = 0;
        while (i < in.size()) {
            bool matched = false;
            for (const char* field : kFields) {
                size_t flen = std::char_traits<char>::length(field);
                if (i + flen < in.size() && in.compare(i, flen, field) == 0) {
                    size_t j = i + flen;
                    while (j < in.size() && (in[j] == ' ' || in[j] == '\t')) ++j;
                    if (j < in.size() && in[j] == ':') {
                        ++j;
                        while (j < in.size() && (in[j] == ' ' || in[j] == '\t')) ++j;
                        if (j < in.size() && in[j] == '"') {
                            size_t end = j + 1;
                            while (end < in.size() && in[end] != '"') {
                                if (in[end] == '\\' && end + 1 < in.size()) end += 2;
                                else ++end;
                            }
                            if (end < in.size()) {
                                out.append(in, i, j - i);
                                out += "\"[REDACTED]\"";
                                i = end + 1;
                                matched = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (!matched) out.push_back(in[i++]);
        }
        return out;
    }

    static std::string redact_env_assignments(const std::string& in) {
        static const char* const kVars[] = {
            "OPENAI_API_KEY=", "CODEX_API_KEY=", "CODEX_ACCESS_TOKEN=", "AUTHORIZATION="
        };
        std::string out;
        out.reserve(in.size());
        size_t i = 0;
        while (i < in.size()) {
            bool matched = false;
            for (const char* var : kVars) {
                size_t vlen = std::char_traits<char>::length(var);
                if (i + vlen <= in.size() && in.compare(i, vlen, var) == 0) {
                    out.append(var, vlen);
                    out += "[REDACTED]";
                    i += vlen;
                    if (i < in.size() && (in[i] == '"' || in[i] == '\'')) {
                        char q = in[i++];
                        while (i < in.size() && in[i] != q) ++i;
                        if (i < in.size()) ++i;
                    } else {
                        while (i < in.size() && !std::isspace(static_cast<unsigned char>(in[i])) &&
                               in[i] != ';' && in[i] != '&' && in[i] != '|' && in[i] != ')') {
                            ++i;
                        }
                    }
                    matched = true;
                    break;
                }
            }
            if (!matched) out.push_back(in[i++]);
        }
        return out;
    }
};

}  // namespace ohagent

#endif
