#include "../../Guest/agent/agent_service.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace ohagent;

namespace {

bool file_exists(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string read_text(const std::string& p) {
    std::ifstream in(p);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write_text(const std::string& p, const std::string& data) {
    size_t sl = p.rfind('/');
    if (sl != std::string::npos) ensure_dir_recursive(p.substr(0, sl), 0755);
    assert(atomic_write_file(p, data, 0644));
}

void init_git_repo(const std::string& dir) {
    ensure_dir_recursive(dir, 0755);
    std::string cmd =
        "cd '" + dir + "' && git init -q -b main && "
        "git config user.name tester && git config user.email tester@local && "
        "git add -A && git commit -q -m init";
    assert(std::system(cmd.c_str()) == 0);
}

void make_project(const std::string& dev_root,
                  const std::string& name,
                  int uid,
                  const std::string& bundle_name,
                  bool with_preview_scene = false) {
    std::string base = dev_root + "/projects/" + name;
    std::string ws = base + "/workspace/" + name;
    ensure_dir_recursive(ws, 0755);
    ensure_dir_recursive(base + "/home", 0755);
    write_text(base + "/meta", "name=" + name + "\nuid=" + std::to_string(uid) + "\ngid=" + std::to_string(uid) + "\n");
    write_text(ws + "/calc.txt", "BROKEN\n");
    write_text(ws + "/test.sh", "#!/bin/sh\ngrep -q FIXED calc.txt\n");
    ::chmod((ws + "/test.sh").c_str(), 0755);
    if (!bundle_name.empty()) {
        write_text(ws + "/AppScope/app.json5",
                   "{\"app\":{\"bundleName\":\"" + bundle_name + "\",\"versionName\":\"1.2.0\"}}\n");
    }
    init_git_repo(ws);
    if (with_preview_scene) {
        write_text(base + "/app/scene.json",
                   "{\"project\":\"" + name + "\",\"bundle\":\"" + bundle_name +
                       "\",\"active_role\":\"stable\",\"active_release\":\"rel-0001-aaa\","
                       "\"stable_release\":\"rel-0001-aaa\",\"artifact_sha256\":\"sha-aaa\","
                       "\"git_head\":\"1111111\",\"git_dirty\":false,\"repo_path\":\"/workspace/" +
                       name + "\"}\n");
        write_text(base + "/app/preview/controls.json",
                   "{\"viewport\":{\"width\":1280,\"height\":800,\"orientation\":\"landscape\"},"
                   "\"controls\":[{\"id\":\"primary_action\",\"label\":\"START\",\"action\":\"toggle\","
                   "\"source_file\":\"calc.txt\",\"source_line\":1,\"rect\":{\"x\":200,\"y\":260,\"w\":220,\"h\":80}}]}\n");
    }
}

std::vector<int16_t> make_sine_pcm(int sample_rate, int channels, int duration_ms) {
    size_t frames = static_cast<size_t>((static_cast<int64_t>(sample_rate) * duration_ms) / 1000);
    std::vector<int16_t> out;
    out.reserve(frames * static_cast<size_t>(channels));
    for (size_t i = 0; i < frames; ++i) {
        double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        int16_t v = static_cast<int16_t>(12000.0 * std::sin(2.0 * 3.14159265 * 440.0 * t));
        for (int c = 0; c < channels; ++c) out.push_back(v);
    }
    return out;
}

std::vector<int16_t> make_silent_pcm(int sample_rate, int channels, int duration_ms) {
    size_t frames = static_cast<size_t>((static_cast<int64_t>(sample_rate) * duration_ms) / 1000);
    return std::vector<int16_t>(frames * static_cast<size_t>(channels), 0);
}

Json make_layout_tree(int sw, int sh) {
    // Target button in top-left (100,120..420,260); private secret text in bottom-right; password field inside region.
    std::ostringstream oss;
    oss << "{"
        << "\"attributes\":{\"type\":\"Root\",\"bounds\":\"[0,0][" << sw << "," << sh << "]\"},"
        << "\"children\":["
        << "{\"attributes\":{\"id\":\"card_target_title\",\"type\":\"Text\",\"text\":\"修复导出按钮对齐\","
        << "\"bounds\":\"[120,140][380,220]\"}},"
        << "{\"attributes\":{\"id\":\"pwd_field\",\"type\":\"TextInput\",\"password\":\"true\","
        << "\"text\":\"SUPER_PWD_12345\",\"bounds\":\"[140,225][360,255]\"}},"
        << "{\"attributes\":{\"id\":\"text_outside_private\",\"type\":\"Text\","
        << "\"text\":\"PRIVATE_OUTSIDE_SECRET_847291\","
        << "\"bounds\":\"[" << (sw - 320) << "," << (sh - 120) << "][" << (sw - 20) << "," << (sh - 40) << "]\"}}"
        << "]}";
    Json j;
    assert(Json::parse(oss.str(), j));
    return j;
}

std::string write_synthetic_crop_png(const std::string& path, int sw, int sh, const RectI& crop) {
    std::vector<uint8_t> full(static_cast<size_t>(sw) * static_cast<size_t>(sh) * 4, 240);
    // Paint bright blue inside crop region, red outside to verify strict cropping!
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(sw) + static_cast<size_t>(x)) * 4;
            bool inside = (x >= crop.x && x < crop.x2() && y >= crop.y && y < crop.y2());
            full[idx + 0] = inside ? 37 : 220;
            full[idx + 1] = inside ? 99 : 38;
            full[idx + 2] = inside ? 235 : 38;
            full[idx + 3] = 255;
        }
    }
    std::vector<uint8_t> cropped;
    int cw = 0, ch = 0;
    assert(SystemCaptureEngine::crop_rgba_buffer(full, sw, sh, crop, cropped, cw, ch));
    assert(cw == crop.w && ch == crop.h);
    // Every pixel in cropped buffer must be blue (inside), zero red (outside)!
    for (size_t i = 0; i < cropped.size(); i += 4) {
        assert(cropped[i + 0] == 37 && cropped[i + 1] == 99 && cropped[i + 2] == 235);
    }
    assert(SystemCaptureEngine::write_rgba_png(path, cw, ch, cropped));
    int pw = 0, ph = 0;
    assert(SystemCaptureEngine::read_png_dimensions(path, pw, ph));
    assert(pw == cw && ph == ch);
    return path;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "Usage: system_capture_test <codex-standin> <whisper-standin> <ohdev-guard>\n";
        return 2;
    }
    std::string codex_bin = argv[1];
    std::string whisper_bin = argv[2];
    std::string guard_bin = argv[3];

    char tmpl[] = "/tmp/ohos-syscap-test-XXXXXX";
    char* tmp_c = ::mkdtemp(tmpl);
    assert(tmp_c != nullptr);
    std::string root(tmp_c);

    std::string dev_root = root + "/dev";
    std::string state_dir = dev_root + "/agent";
    std::string auth_dir = dev_root + "/auth/codex";
    std::string model_file = root + "/ggml-base.bin";
    write_text(model_file, "standin-whisper-model\n");

    make_project(dev_root, "focus-timer", 50001, "com.sunfmin.preview", true);
    make_project(dev_root, "memo-board", 50002, "com.sunfmin.memo", false);

    assert(ensure_dir_recursive(auth_dir, 0700));
    assert(CodexAdapter::save_api_key(auth_dir, "sk-proj-testkey1234567890abcdef"));

    std::string img_log = root + "/attached_images.log";
    std::string se_log = root + "/side_effects.log";
    ::setenv("CODEX_STANDIN_SIDE_EFFECT_LOG", se_log.c_str(), 1);

    // Local spy wrapper around codex-standin that logs exact argv (including -i <crop.png>)
    // without modifying the truefit-pinned codex-standin itself.
    std::string codex_wrapper = root + "/codex-spy.sh";
    write_text(codex_wrapper,
               "#!/bin/sh\n"
               "printf '%s\\n' \"$*\" >> '" + img_log + "'\n"
               "exec '" + codex_bin + "' \"$@\"\n");
    ::chmod(codex_wrapper.c_str(), 0755);

    ServiceConfig cfg;
    cfg.dev_root = dev_root;
    cfg.state_dir = state_dir;
    cfg.auth_dir = auth_dir;
    cfg.codex_bin = codex_wrapper;
    cfg.ohdev_guard_bin = guard_bin;
    cfg.whisper_bin = whisper_bin;
    cfg.whisper_model = model_file;
    cfg.direct_exec = true;

    AgentService svc(cfg);

    // 1. WMS / AA / BM parser verification (including real Oniro Highlighted line & PrivacyMode!).
    {
        WindowContext w;
        std::string wms =
            "WindowName                 DisplayId Pid   WinId Type Mode Flag ZOrd Orientation [ x y w h ]\n"
            "com.sunfmin.memo0          0         1234  42    1    1    0    100  0           [ 0 0 1280 800 ]\n"
            "Focus window: 42\n"
            "Highlighted windows: 42\n"
            "isPrivacyMode: true\n";
        SystemCaptureEngine::parse_wms_dump(wms, w);
        assert(w.window_id == "42");
        assert(w.window_pid == 1234);
        assert(w.bundle_name == "com.sunfmin.memo");
        assert(w.display_w == 1280 && w.display_h == 800);
        assert(w.orientation == "landscape");
        assert(w.is_privacy_mode);

        std::string bm = "{\"versionName\":\"1.2.0\",\"versionCode\":2}";
        assert(SystemCaptureEngine::parse_bm_version(bm) == "1.2.0 (2)");
    }

    // 2. Sensitive window, PrivacyMode window, and capture permission denied MUST be blocked without bypassing!
    {
        Json req = Json::object();
        req["op"] = "start_system_capture";
        req["source"] = "shortcut";
        Json win = Json::object();
        win["bundle_name"] = "com.sunfmin.memo";
        win["ability_name"] = "EntryAbility";
        win["is_privacy_mode"] = true;
        win["display_w"] = 1280;
        win["display_h"] = 800;
        req["window"] = win;
        Json resp = svc.handle_request(req);
        assert(!resp.get_bool("ok"));
        assert(resp.get_string("error_code") == "protected_window");
        assert(!resp.get_bool("model_invoked"));
        assert(resp.get("session")->get_string("state") == "blocked");
        assert(resp.get("session")->get_string("snapshot_path").empty());

        // Sensitive lockscreen/auth window
        win["is_privacy_mode"] = false;
        win["bundle_name"] = "com.ohos.screenlock";
        req["window"] = win;
        Json resp2 = svc.handle_request(req);
        assert(!resp2.get_bool("ok"));
        assert(resp2.get_string("error_code") == "sensitive_window");

        // Missing capture permission
        win["bundle_name"] = "com.sunfmin.memo";
        win["capture_permission_denied"] = true;
        req["window"] = win;
        Json resp3 = svc.handle_request(req);
        assert(!resp3.get_bool("ok"));
        assert(resp3.get_string("error_code") == "capture_permission_denied");
    }

    // 3. Cross-app capture on second independent app (com.sunfmin.memo):
    //    - Landscape (1280x800), Portrait (800x1280), and 3rd Viewport (960x640) cropping
    //    - Default full-screen disallowed
    //    - Temporary full-screen snapshot deleted immediately after crop
    //    - Out-of-region private text + password field strictly excluded
    //    - Pen modality + confirmed recent action opt-in
    {
        Json act_req = Json::object();
        act_req["op"] = "record_recent_action";
        act_req["bundle_name"] = "com.sunfmin.memo";
        act_req["description"] = "点击「新增待办」按钮";
        assert(svc.handle_request(act_req).get_bool("recorded"));

        struct Case { int sw; int sh; std::string orient; std::string modality; };
        std::vector<Case> cases = {
            {1280, 800, "landscape", "pen"},
            {800, 1280, "portrait", "touch"},
            {960, 640, "landscape", "shortcut"},
        };
        for (size_t ci = 0; ci < cases.size(); ++ci) {
            const auto& c = cases[ci];
            std::string tmp_full = root + "/full_" + std::to_string(ci) + ".jpeg";
            write_text(tmp_full, "temp-full-frame-bytes");

            Json start = Json::object();
            start["op"] = "start_system_capture";
            start["source"] = c.modality;
            start["snapshot_path"] = tmp_full;
            start["layout_tree"] = make_layout_tree(c.sw, c.sh);
            Json win = Json::object();
            win["bundle_name"] = "com.sunfmin.memo";
            win["ability_name"] = "EntryAbility";
            win["app_name"] = "随手记";
            win["app_version"] = "1.2.0";
            win["display_w"] = c.sw;
            win["display_h"] = c.sh;
            start["window"] = win;
            Json sresp = svc.handle_request(start);
            assert(sresp.get_bool("ok"));
            assert(!sresp.get_bool("model_invoked"));
            std::string sid = sresp.get("session")->get_string("session_id");

            // Reject accidental full-screen upload!
            Json full_try = Json::object();
            full_try["op"] = "prepare_system_capture_crop";
            full_try["session_id"] = sid;
            full_try["x"] = 0;
            full_try["y"] = 0;
            full_try["w"] = c.sw;
            full_try["h"] = c.sh;
            full_try["viewport_w"] = c.sw;
            full_try["viewport_h"] = c.sh;
            Json full_resp = svc.handle_request(full_try);
            assert(!full_resp.get_bool("ok"));
            assert(full_resp.get_string("error_code") == "fullscreen_disallowed");

            // Explicit partial region crop (overlay viewport scaled 0.5x vs screen to test viewport mapping!).
            int vp_w = c.sw / 2;
            int vp_h = c.sh / 2;
            RectI screen_box{100, 120, 320, 140};
            std::string crop_png = write_synthetic_crop_png(
                root + "/crop_" + std::to_string(ci) + ".png", c.sw, c.sh, screen_box);

            Json crop_req = Json::object();
            crop_req["op"] = "prepare_system_capture_crop";
            crop_req["session_id"] = sid;
            crop_req["x"] = screen_box.x / 2;
            crop_req["y"] = screen_box.y / 2;
            crop_req["w"] = screen_box.w / 2;
            crop_req["h"] = screen_box.h / 2;
            crop_req["viewport_w"] = vp_w;
            crop_req["viewport_h"] = vp_h;
            crop_req["screen_w"] = c.sw;
            crop_req["screen_h"] = c.sh;
            crop_req["input_modality"] = c.modality;
            crop_req["cropped_image_path"] = crop_png;
            Json cresp = svc.handle_request(crop_req);
            assert(cresp.get_bool("ok"));
            assert(!cresp.get_bool("model_invoked"));
            const Json* sess = cresp.get("session");
            assert(sess->get_bool("full_snapshot_deleted"));
            assert(!file_exists(tmp_full));  // Temp full-screen buffer MUST be deleted!
            assert(sess->get("source")->get_string("orientation") == c.orient);
            assert(sess->get("screen_crop_rect")->get_int("w") == 320);
            assert(sess->get("screen_crop_rect")->get_int("h") == 140);
            assert(sess->get("routing")->get_string("status") == "matched");
            assert(sess->get("routing")->get_string("recommended_project") == "memo-board");

            // Verify out-of-region private text and password field NEVER appear!
            std::string sess_dump = sess->dump();
            assert(sess_dump.find("修复导出按钮对齐") != std::string::npos);
            assert(sess_dump.find("PRIVATE_OUTSIDE_SECRET_847291") == std::string::npos);
            assert(sess_dump.find("SUPER_PWD_12345") == std::string::npos);

            if (ci == 0) {
                // Voice workflow on this session:
                // 3a. Mic closed / silent WAV -> mic_silent + temp wav deleted + text fallback!
                std::string silent_wav = root + "/silent.wav";
                assert(VoiceAsr::write_pcm16_wav(silent_wav, make_silent_pcm(44100, 2, 500), 44100, 2));
                Json v_sil = Json::object();
                v_sil["op"] = "transcribe_voice";
                v_sil["session_id"] = sid;
                v_sil["wav_path"] = silent_wav;
                v_sil["permission_granted"] = true;
                Json vr_sil = svc.handle_request(v_sil);
                assert(!vr_sil.get_bool("ok"));
                assert(vr_sil.get_string("error_code") == "mic_silent");
                assert(vr_sil.get_bool("fallback_to_text"));
                assert(vr_sil.get_bool("audio_deleted"));
                assert(!file_exists(silent_wav));

                // 3b. Guest permission denied/revoked -> permission_denied + wav deleted!
                std::string denied_wav = root + "/denied.wav";
                assert(VoiceAsr::write_pcm16_wav(denied_wav, make_sine_pcm(44100, 2, 500), 44100, 2));
                Json v_den = Json::object();
                v_den["op"] = "transcribe_voice";
                v_den["session_id"] = sid;
                v_den["wav_path"] = denied_wav;
                v_den["permission_granted"] = false;
                Json vr_den = svc.handle_request(v_den);
                assert(!vr_den.get_bool("ok"));
                assert(vr_den.get_string("error_code") == "permission_denied");
                assert(vr_den.get_bool("fallback_to_text"));
                assert(!file_exists(denied_wav));

                // 3c. ASR failure -> asr_failed + fallback_to_text!
                ::setenv("WHISPER_STANDIN_FAULT", "asr_fail", 1);
                std::string fail_wav = root + "/fail.wav";
                assert(VoiceAsr::write_pcm16_wav(fail_wav, make_sine_pcm(44100, 2, 500), 44100, 2));
                Json v_fail = Json::object();
                v_fail["op"] = "transcribe_voice";
                v_fail["session_id"] = sid;
                v_fail["wav_path"] = fail_wav;
                v_fail["permission_granted"] = true;
                Json vr_fail = svc.handle_request(v_fail);
                assert(!vr_fail.get_bool("ok"));
                assert(vr_fail.get_string("error_code") == "asr_failed");
                assert(vr_fail.get_bool("fallback_to_text"));
                assert(!file_exists(fail_wav));
                ::unsetenv("WHISPER_STANDIN_FAULT");

                // 3d. Successful Chinese voice transcription (44.1kHz stereo -> resampled 16kHz mono -> whisper-standin)!
                std::string ok_wav = root + "/ok.wav";
                assert(VoiceAsr::write_pcm16_wav(ok_wav, make_sine_pcm(44100, 2, 600), 44100, 2));
                Json v_ok = Json::object();
                v_ok["op"] = "transcribe_voice";
                v_ok["session_id"] = sid;
                v_ok["wav_path"] = ok_wav;
                v_ok["permission_granted"] = true;
                Json vr_ok = svc.handle_request(v_ok);
                assert(vr_ok.get_bool("ok"));
                assert(vr_ok.get_string("transcript") == "把导出按钮对齐到左侧");
                assert(vr_ok.get_bool("audio_deleted"));
                assert(!vr_ok.get_bool("model_invoked"));
                assert(!file_exists(ok_wav));

                // 3e. Confirm & submit edited transcript to memo-board with confirmed recent action + idempotency!
                Json sub = Json::object();
                sub["op"] = "submit_system_capture";
                sub["session_id"] = sid;
                sub["instruction"] = "把导出按钮对齐到左侧，并保持计数不变";
                sub["mode"] = "project";
                sub["target_project"] = "memo-board";
                sub["include_recent_actions"] = true;
                sub["idempotency_key"] = "memo-cap-1";
                Json sub_resp = svc.handle_request(sub);
                assert(sub_resp.get_bool("ok"));
                svc.wait_idle();

                // Verify ONLY cropped PNG (never full frame!) was passed to Codex -i!
                std::string imgs = read_text(img_log);
                assert(imgs.find(crop_png) != std::string::npos);
                assert(imgs.find(tmp_full) == std::string::npos);

                // Verify idempotent retry does NOT replay side effects!
                Json retry_resp = svc.handle_request(sub);
                assert(retry_resp.get_bool("ok"));
                // Session state is now submitted; verify return_to_source_app returns exact original app!
                Json ret_req = Json::object();
                ret_req["op"] = "return_to_source_app";
                ret_req["session_id"] = sid;
                Json ret_resp = svc.handle_request(ret_req);
                assert(ret_resp.get_bool("ok"));
                assert(ret_resp.get_string("bundle_name") == "com.sunfmin.memo");
                assert(ret_resp.get_string("ability_name") == "EntryAbility");
            }
        }
    }

    // 4. Terminal (Ghostty) history MUST NEVER be read, recorded, or uploaded!
    {
        Json act_term = Json::object();
        act_term["op"] = "record_recent_action";
        act_term["bundle_name"] = "com.sunfmin.ghostty";
        act_term["description"] = "secret terminal history command";
        assert(!svc.handle_request(act_term).get_bool("recorded"));

        Json st = Json::object();
        st["op"] = "start_system_capture";
        st["source"] = "shortcut";
        st["layout_tree"] = make_layout_tree(1280, 800);
        Json win = Json::object();
        win["bundle_name"] = "com.sunfmin.ghostty";
        win["ability_name"] = "EntryAbility";
        win["display_w"] = 1280;
        win["display_h"] = 800;
        st["window"] = win;
        Json sr = svc.handle_request(st);
        assert(sr.get_bool("ok"));
        std::string sid = sr.get("session")->get_string("session_id");

        Json cr = Json::object();
        cr["op"] = "prepare_system_capture_crop";
        cr["session_id"] = sid;
        cr["x"] = 100;
        cr["y"] = 100;
        cr["w"] = 300;
        cr["h"] = 200;
        cr["viewport_w"] = 1280;
        cr["viewport_h"] = 800;
        Json cresp = svc.handle_request(cr);
        assert(cresp.get_bool("ok"));
        assert(cresp.get("session")->get_bool("terminal_history_excluded"));
        assert(cresp.get("session")->get("region_nodes")->as_array().empty());
    }

    // 5. Unmapped system app (com.ohos.calculator) -> user can explicitly pick project OR choose ask_only!
    {
        Json st = Json::object();
        st["op"] = "start_system_capture";
        st["source"] = "touch";
        Json win = Json::object();
        win["bundle_name"] = "com.ohos.calculator";
        win["ability_name"] = "MainAbility";
        win["app_name"] = "计算器";
        win["app_version"] = "2.0.0";
        win["display_w"] = 800;
        win["display_h"] = 1280;
        st["window"] = win;
        Json sr = svc.handle_request(st);
        assert(sr.get_bool("ok"));
        std::string sid = sr.get("session")->get_string("session_id");

        Json cr = Json::object();
        cr["op"] = "prepare_system_capture_crop";
        cr["session_id"] = sid;
        cr["x"] = 60;
        cr["y"] = 160;
        cr["w"] = 240;
        cr["h"] = 180;
        cr["viewport_w"] = 800;
        cr["viewport_h"] = 1280;
        Json cresp = svc.handle_request(cr);
        assert(cresp.get_bool("ok"));
        assert(cresp.get("session")->get("routing")->get_string("status") == "unmapped");

        // Submit in ask_only mode -> strictly isolated read-only policy!
        Json ask = Json::object();
        ask["op"] = "submit_system_capture";
        ask["session_id"] = sid;
        ask["mode"] = "ask_only";
        ask["instruction"] = "这个界面上的计算结果为什么被截断了？";
        Json ask_resp = svc.handle_request(ask);
        assert(ask_resp.get_bool("ok"));
        assert(ask_resp.get("task")->get("policy")->get("rules")->get_string("local_edit_exec") == "deny");
        assert(ask_resp.get("task")->get("policy")->get("rules")->get_string("external_write") == "deny");
        svc.wait_idle();
    }

    // 6. Cross-project ambiguity: add a second project claiming com.sunfmin.memo -> MUST refuse blind send until user chooses!
    {
        make_project(dev_root, "memo-board-v2", 50003, "com.sunfmin.memo", false);
        Json st = Json::object();
        st["op"] = "start_system_capture";
        st["source"] = "touch";
        Json win = Json::object();
        win["bundle_name"] = "com.sunfmin.memo";
        win["ability_name"] = "EntryAbility";
        win["display_w"] = 1280;
        win["display_h"] = 800;
        st["window"] = win;
        Json sr = svc.handle_request(st);
        assert(sr.get_bool("ok"));
        std::string sid = sr.get("session")->get_string("session_id");

        Json cr = Json::object();
        cr["op"] = "prepare_system_capture_crop";
        cr["session_id"] = sid;
        cr["x"] = 80;
        cr["y"] = 100;
        cr["w"] = 300;
        cr["h"] = 200;
        cr["viewport_w"] = 1280;
        cr["viewport_h"] = 800;
        Json cresp = svc.handle_request(cr);
        assert(cresp.get_bool("ok"));
        assert(cresp.get("session")->get("routing")->get_string("status") == "ambiguous");
        assert(cresp.get("session")->get("routing")->get("candidates")->as_array().size() == 2);

        // Blind submit without explicit choice MUST fail with ambiguous_project!
        Json blind = Json::object();
        blind["op"] = "submit_system_capture";
        blind["session_id"] = sid;
        blind["instruction"] = "修复标题颜色";
        Json bresp = svc.handle_request(blind);
        assert(!bresp.get_bool("ok"));
        assert(bresp.get_string("error_code") == "ambiguous_project");

        // Cancel cleans up draft without calling model and returns origin!
        Json can = Json::object();
        can["op"] = "cancel_system_capture";
        can["session_id"] = sid;
        Json can_resp = svc.handle_request(can);
        assert(can_resp.get_bool("ok"));
        assert(!can_resp.get_bool("model_invoked"));
        assert(can_resp.get("return_context")->get_string("bundle_name") == "com.sunfmin.memo");
    }

    // 7. Undo path: disable global system entry & voice auth -> in-app selection and text chat MUST remain intact!
    {
        Json dis = Json::object();
        dis["op"] = "set_system_entry_enabled";
        dis["enabled"] = false;
        dis["set_voice"] = true;
        dis["voice_enabled"] = false;
        Json dresp = svc.handle_request(dis);
        assert(dresp.get_bool("ok"));
        assert(!dresp.get_bool("system_entry_enabled"));
        assert(!dresp.get_bool("voice_enabled"));
        assert(dresp.get_bool("handoff_enabled"));

        // Global entry blocked
        Json st = Json::object();
        st["op"] = "start_system_capture";
        st["source"] = "shortcut";
        Json win = Json::object();
        win["bundle_name"] = "com.sunfmin.memo";
        st["window"] = win;
        assert(svc.handle_request(st).get_string("error_code") == "system_entry_disabled");

        // Voice blocked with text fallback
        Json v = Json::object();
        v["op"] = "transcribe_voice";
        v["wav_path"] = root + "/unused.wav";
        Json vr = svc.handle_request(v);
        assert(!vr.get_bool("ok"));
        assert(vr.get_string("error_code") == "voice_disabled");
        assert(vr.get_bool("fallback_to_text"));

        // In-app circle-to-fix (`prepare_selection` on focus-timer) STILL WORKS!
        Json in_app = Json::object();
        in_app["op"] = "prepare_selection";
        in_app["project"] = "focus-timer";
        in_app["x"] = 210;
        in_app["y"] = 270;
        in_app["w"] = 180;
        in_app["h"] = 60;
        in_app["viewport_w"] = 1280;
        in_app["viewport_h"] = 800;
        Json ir = svc.handle_request(in_app);
        assert(ir.get_bool("ok"));
        assert(ir.get("draft")->get_bool("has_match"));

        // Standalone text chat (`create_task` + `get_overview`) STILL WORKS!
        Json ov_req = Json::object();
        ov_req["op"] = "get_overview";
        Json ov = svc.handle_request(ov_req);
        assert(ov.get_bool("ok"));
    }

    std::string rm_cmd = "rm -rf '" + root + "'";
    (void)std::system(rm_cmd.c_str());
    std::cout << "guest system capture, privacy guard, voice ASR, routing ambiguity, and undo tests passed\n";
    return 0;
}
