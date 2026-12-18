#ifndef OHAGENT_VOICE_ASR_H
#define OHAGENT_VOICE_ASR_H

#include "json.h"
#include "redactor.h"
#include "task_store.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace ohagent {

struct AudioAnalysis {
    bool valid_wav = false;
    int sample_rate = 0;
    int channels = 0;
    int bits_per_sample = 0;
    size_t sample_count = 0;
    int64_t duration_ms = 0;
    int max_abs = 0;
    double rms = 0.0;
    bool is_silent = true;
    std::string error;

    Json to_json() const {
        Json j = Json::object();
        j["valid_wav"] = valid_wav;
        j["sample_rate"] = sample_rate;
        j["channels"] = channels;
        j["bits_per_sample"] = bits_per_sample;
        j["duration_ms"] = duration_ms;
        j["max_abs"] = max_abs;
        j["rms"] = rms;
        j["is_silent"] = is_silent;
        if (!error.empty()) j["error"] = error;
        return j;
    }
};

struct VoiceTranscriptionResult {
    bool ok = false;
    bool cancelled = false;
    bool fallback_to_text = true;
    bool audio_deleted = false;
    std::string error_code;  // mic_silent | permission_denied | voice_disabled | too_short | asr_unavailable | asr_failed | empty_transcript | cancelled
    std::string error;
    std::string transcript;
    std::string engine;
    int64_t duration_ms = 0;
    int64_t elapsed_ms = 0;
    AudioAnalysis audio;

    Json to_json() const {
        Json j = Json::object();
        j["ok"] = ok;
        j["cancelled"] = cancelled;
        j["fallback_to_text"] = fallback_to_text;
        j["audio_deleted"] = audio_deleted;
        j["error_code"] = error_code;
        j["error"] = Redactor::redact(error);
        j["transcript"] = Redactor::redact(transcript);
        j["engine"] = engine;
        j["duration_ms"] = duration_ms;
        j["elapsed_ms"] = elapsed_ms;
        j["audio"] = audio.to_json();
        return j;
    }
};

class VoiceAsr {
public:
    static uint16_t read_le16(const uint8_t* p) {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }

    static uint32_t read_le32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }

    static void write_le16(std::vector<uint8_t>& out, uint16_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
    }

    static void write_le32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
    }

    // Write 16-bit signed PCM mono WAV file (0600).
    static bool write_pcm16_wav(const std::string& path,
                                const std::vector<int16_t>& samples,
                                int sample_rate = 16000,
                                int channels = 1) {
        if (sample_rate <= 0 || channels <= 0 || channels > 2) return false;
        uint32_t data_bytes = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
        std::vector<uint8_t> buf;
        buf.reserve(44 + data_bytes);
        const char riff[4] = {'R', 'I', 'F', 'F'};
        const char wave[4] = {'W', 'A', 'V', 'E'};
        const char fmt[4] = {'f', 'm', 't', ' '};
        const char data[4] = {'d', 'a', 't', 'a'};
        buf.insert(buf.end(), riff, riff + 4);
        write_le32(buf, 36 + data_bytes);
        buf.insert(buf.end(), wave, wave + 4);
        buf.insert(buf.end(), fmt, fmt + 4);
        write_le32(buf, 16);
        write_le16(buf, 1);  // PCM
        write_le16(buf, static_cast<uint16_t>(channels));
        write_le32(buf, static_cast<uint32_t>(sample_rate));
        write_le32(buf, static_cast<uint32_t>(sample_rate * channels * 2));
        write_le16(buf, static_cast<uint16_t>(channels * 2));
        write_le16(buf, 16);
        buf.insert(buf.end(), data, data + 4);
        write_le32(buf, data_bytes);
        for (int16_t s : samples) {
            write_le16(buf, static_cast<uint16_t>(s));
        }
        std::string raw(reinterpret_cast<const char*>(buf.data()), buf.size());
        return atomic_write_file(path, raw, 0600);
    }

    // Parse a PCM16 WAV file, extract samples, and detect digital silence (e.g. Mac mic switch OFF).
    static AudioAnalysis analyze_wav(const std::string& path,
                                     std::vector<int16_t>* mono_samples_out = nullptr) {
        AudioAnalysis a;
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            a.error = "无法读取录音临时文件";
            return a;
        }
        std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.size() < 44) {
            a.error = "录音数据不完整";
            return a;
        }
        const auto* bytes = reinterpret_cast<const uint8_t*>(raw.data());
        if (std::memcmp(bytes, "RIFF", 4) != 0 || std::memcmp(bytes + 8, "WAVE", 4) != 0) {
            a.error = "非标准 WAV 音频格式";
            return a;
        }

        size_t pos = 12;
        bool have_fmt = false;
        bool have_data = false;
        uint16_t audio_fmt = 0;
        size_t data_offset = 0;
        size_t data_size = 0;
        while (pos + 8 <= raw.size()) {
            const uint8_t* hdr = bytes + pos;
            uint32_t chunk_sz = read_le32(hdr + 4);
            pos += 8;
            if (pos + chunk_sz > raw.size()) chunk_sz = static_cast<uint32_t>(raw.size() - pos);
            if (std::memcmp(hdr, "fmt ", 4) == 0 && chunk_sz >= 16) {
                audio_fmt = read_le16(bytes + pos);
                a.channels = static_cast<int>(read_le16(bytes + pos + 2));
                a.sample_rate = static_cast<int>(read_le32(bytes + pos + 4));
                a.bits_per_sample = static_cast<int>(read_le16(bytes + pos + 14));
                have_fmt = true;
            } else if (std::memcmp(hdr, "data", 4) == 0) {
                data_offset = pos;
                data_size = chunk_sz;
                have_data = true;
            }
            pos += chunk_sz + (chunk_sz & 1u);
        }

        if (!have_fmt || !have_data || audio_fmt != 1 || a.bits_per_sample != 16 ||
            a.sample_rate <= 0 || a.channels <= 0 || a.channels > 2) {
            a.error = "仅支持 16-bit PCM WAV 录音";
            return a;
        }

        size_t frame_bytes = static_cast<size_t>(a.channels) * 2;
        size_t frames = data_size / frame_bytes;
        a.valid_wav = true;
        a.sample_count = frames;
        a.duration_ms = static_cast<int64_t>((static_cast<double>(frames) * 1000.0) / a.sample_rate);

        if (mono_samples_out) {
            mono_samples_out->clear();
            mono_samples_out->reserve(frames);
        }

        double sum_sq = 0.0;
        int peak = 0;
        const uint8_t* p = bytes + data_offset;
        for (size_t i = 0; i < frames; ++i) {
            int32_t acc = 0;
            for (int c = 0; c < a.channels; ++c) {
                int16_t s = static_cast<int16_t>(read_le16(p));
                p += 2;
                acc += s;
            }
            int16_t mono = static_cast<int16_t>(acc / a.channels);
            if (mono_samples_out) mono_samples_out->push_back(mono);
            int mag = std::abs(static_cast<int>(mono));
            if (mag > peak) peak = mag;
            sum_sq += static_cast<double>(mono) * static_cast<double>(mono);
        }
        a.max_abs = peak;
        a.rms = (frames > 0) ? std::sqrt(sum_sq / static_cast<double>(frames)) : 0.0;
        // Digital silence (exact zeros from closed Mac mic switch) or negligible noise floor.
        a.is_silent = (frames == 0 || a.max_abs <= 16 || a.rms < 4.0);
        return a;
    }

    // Resample mono PCM16 to 16000 Hz mono for whisper.cpp (linear interpolation).
    static std::vector<int16_t> resample_to_16k(const std::vector<int16_t>& in, int src_rate) {
        if (in.empty() || src_rate <= 0 || src_rate == 16000) return in;
        double ratio = 16000.0 / static_cast<double>(src_rate);
        size_t out_len = std::max<size_t>(1, static_cast<size_t>(std::llround(static_cast<double>(in.size()) * ratio)));
        std::vector<int16_t> out(out_len, 0);
        for (size_t i = 0; i < out_len; ++i) {
            double src_pos = static_cast<double>(i) / ratio;
            size_t idx = static_cast<size_t>(src_pos);
            double frac = src_pos - static_cast<double>(idx);
            if (idx + 1 < in.size()) {
                double v = static_cast<double>(in[idx]) * (1.0 - frac) + static_cast<double>(in[idx + 1]) * frac;
                long clamped = std::max(-32768L, std::min(32767L, std::lround(v)));
                out[i] = static_cast<int16_t>(clamped);
            } else {
                out[i] = in.back();
            }
        }
        return out;
    }

    static std::string clean_transcript(const std::string& raw) {
        std::istringstream iss(raw);
        std::string line;
        std::string out;
        while (std::getline(iss, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                line.pop_back();
            }
            size_t start = 0;
            while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) ++start;
            if (start >= line.size()) continue;
            std::string trimmed = line.substr(start);
            // Strip whisper timestamp prefix if present: [00:00:00.000 --> 00:00:02.000]
            if (trimmed.size() > 30 && trimmed[0] == '[') {
                size_t close = trimmed.find(']');
                if (close != std::string::npos && trimmed.find("-->") < close) {
                    trimmed = trimmed.substr(close + 1);
                    size_t s2 = 0;
                    while (s2 < trimmed.size() && (trimmed[s2] == ' ' || trimmed[s2] == '\t')) ++s2;
                    trimmed = trimmed.substr(s2);
                }
            }
            // Skip whisper noise tags like [BLANK_AUDIO], (music), [静音]
            if (trimmed == "[BLANK_AUDIO]" || trimmed == "(BLANK_AUDIO)" ||
                trimmed == "[SILENCE]" || trimmed == "[MUSIC]" || trimmed == "(音乐)") {
                continue;
            }
            if (trimmed.empty()) continue;
            if (!out.empty()) out.push_back(' ');
            out += trimmed;
        }
        return Redactor::redact(out);
    }

    static VoiceTranscriptionResult transcribe_wav_file(const std::string& wav_path,
                                                        const std::string& whisper_bin,
                                                        const std::string& model_path,
                                                        bool delete_after,
                                                        std::atomic<bool>* cancel_flag = nullptr,
                                                        int timeout_ms = 25000) {
        auto t0 = std::chrono::steady_clock::now();
        VoiceTranscriptionResult res;
        res.engine = whisper_bin.empty() ? "none" : "whisper.cpp";

        auto cleanup = [&](const std::string& extra_tmp) {
            if (!extra_tmp.empty()) ::unlink(extra_tmp.c_str());
            if (delete_after && !wav_path.empty()) {
                ::unlink(wav_path.c_str());
                res.audio_deleted = true;
            }
        };

        std::vector<int16_t> mono;
        res.audio = analyze_wav(wav_path, &mono);
        res.duration_ms = res.audio.duration_ms;

        if (!res.audio.valid_wav) {
            cleanup("");
            res.error_code = "asr_failed";
            res.error = res.audio.error.empty() ? "录音文件无效，请直接输入文字" : (res.audio.error + "，请直接输入文字");
            return res;
        }
        if (res.audio.duration_ms < 150) {
            cleanup("");
            res.error_code = "too_short";
            res.error = "按住时间太短，请按住说中文或直接输入文字";
            return res;
        }
        if (res.audio.is_silent) {
            cleanup("");
            res.error_code = "mic_silent";
            res.error = "未检测到声音（麦克风可能处于关闭或静音状态，请在宿主启用麦克风并授予录音权限，或直接输入文字）";
            return res;
        }

        if (whisper_bin.empty() || ::access(whisper_bin.c_str(), X_OK) != 0) {
            cleanup("");
            res.error_code = "asr_unavailable";
            res.error = "设备端语音识别引擎未就绪，请直接输入中文描述";
            return res;
        }
        if (model_path.empty() || ::access(model_path.c_str(), R_OK) != 0) {
            cleanup("");
            res.error_code = "asr_unavailable";
            res.error = "设备端中文语音模型未安装，请直接输入中文描述";
            return res;
        }

        std::string input_wav = wav_path;
        std::string resampled_tmp;
        if (res.audio.sample_rate != 16000 || res.audio.channels != 1) {
            resampled_tmp = wav_path + ".16k.wav";
            auto pcm16k = resample_to_16k(mono, res.audio.sample_rate);
            if (write_pcm16_wav(resampled_tmp, pcm16k, 16000, 1)) {
                input_wav = resampled_tmp;
            }
        }

        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            cleanup(resampled_tmp);
            res.error_code = "asr_failed";
            res.error = "无法启动语音识别进程，请直接输入文字";
            return res;
        }

        std::vector<std::string> argv = {
            whisper_bin,
            "-m", model_path,
            "-l", "zh",
            "-nt",
            "-t", "4",
            "--prompt", "以下是简体中文软件界面问题与修改指令。",
            "-f", input_wav,
        };

        pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            cleanup(resampled_tmp);
            res.error_code = "asr_failed";
            res.error = "无法派生语音识别进程，请直接输入文字";
            return res;
        }
        if (pid == 0) {
            ::setpgid(0, 0);
            int devnull = ::open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                if (devnull > 2) ::close(devnull);
            }
            ::dup2(pipefd[1], STDOUT_FILENO);
            int errnull = ::open("/dev/null", O_WRONLY);
            if (errnull >= 0) {
                ::dup2(errnull, STDERR_FILENO);
                if (errnull > 2) ::close(errnull);
            }
            ::close(pipefd[0]);
            ::close(pipefd[1]);
            std::vector<char*> cargv;
            for (auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            ::execvp(cargv[0], cargv.data());
            _exit(127);
        }

        ::setpgid(pid, pid);
        ::close(pipefd[1]);

        std::string stdout_buf;
        char chunk[2048];
        bool timed_out = false;
        bool was_cancelled = false;
        for (;;) {
            if (cancel_flag && cancel_flag->load()) {
                was_cancelled = true;
                ::kill(-pid, SIGTERM);
                break;
            }
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
            if (elapsed > timeout_ms) {
                timed_out = true;
                ::kill(-pid, SIGTERM);
                break;
            }
            pollfd pfd{pipefd[0], POLLIN, 0};
            int prc = ::poll(&pfd, 1, 100);
            if (prc > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
                ssize_t n = ::read(pipefd[0], chunk, sizeof(chunk));
                if (n > 0) {
                    if (stdout_buf.size() < 65536) stdout_buf.append(chunk, static_cast<size_t>(n));
                } else if (n == 0) {
                    break;
                }
            }
        }
        ::close(pipefd[0]);
        int st = 0;
        for (int i = 0; i < 20; ++i) {
            pid_t w = ::waitpid(pid, &st, WNOHANG);
            if (w == pid || w < 0) break;
            ::usleep(50000);
            if (i == 10 && (was_cancelled || timed_out)) ::kill(-pid, SIGKILL);
        }
        if (::waitpid(pid, &st, WNOHANG) == 0) {
            ::kill(-pid, SIGKILL);
            ::waitpid(pid, &st, 0);
        }

        cleanup(resampled_tmp);
        res.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();

        if (was_cancelled) {
            res.cancelled = true;
            res.error_code = "cancelled";
            res.error = "已取消语音录音与识别，临时音频已删除";
            return res;
        }
        if (timed_out) {
            res.error_code = "asr_failed";
            res.error = "语音识别超时，可重试或直接输入中文文字";
            return res;
        }
        int exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (exit_code != 0) {
            res.error_code = "asr_failed";
            res.error = "语音识别失败（退出码 " + std::to_string(exit_code) + "），可直接输入文字替代";
            return res;
        }

        std::string text = clean_transcript(stdout_buf);
        if (text.empty()) {
            res.error_code = "empty_transcript";
            res.error = "未识别出有效中文内容，请重试或直接输入文字";
            return res;
        }

        res.ok = true;
        res.transcript = text;
        return res;
    }
};

}  // namespace ohagent

#endif
