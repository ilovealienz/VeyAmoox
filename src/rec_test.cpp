// Recording test: veyamoox-rec-test <work dir>
//   1. a recording with game sound and the microphone ends as an ordinary MP4 (index first) with both in its sound
//   2. with no game sound at all, the microphone alone is the sound track
//   3. a fragmented recording cut off in the middle is repaired into an ordinary MP4
//   4. RNNoise takes a fan's rumble out
// The CPU encoder is used (VEYAMOOX_REC_SOFTWARE), so it runs anywhere. REC_SIZES=1 prints the file's size every second
// while recording (its fragments should reach the disk as they are made); REC_LONG=1 makes test 2 last 14 s.
#include "Recorder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include "rnnoise.h"
}

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace veyamoox;
using Clock = std::chrono::steady_clock;
static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok  " : "  FAIL", what);
    if (!ok) ++failures;
}

// the top-level boxes of an MP4, in order
static std::vector<std::string> boxes(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream f(path, std::ios::binary);
    for (uint64_t at = 0;;) {
        unsigned char h[16];
        f.seekg(int64_t(at));
        if (!f.read(reinterpret_cast<char*>(h), 8)) break;
        uint64_t size = uint64_t(h[0]) << 24 | uint64_t(h[1]) << 16 | uint64_t(h[2]) << 8 | h[3];
        if (size == 1) { if (!f.read(reinterpret_cast<char*>(h + 8), 8)) break; size = 0; for (int i = 8; i < 16; ++i) size = size << 8 | h[i]; }
        if (size < 8) break;
        out.emplace_back(reinterpret_cast<char*>(h + 4), 4);
        at += size;
    }
    return out;
}
static int indexOf(const std::vector<std::string>& v, const char* s) {
    for (size_t i = 0; i < v.size(); ++i) if (v[i] == s) return int(i);
    return -1;
}

// seconds of video, and the RMS of the decoded sound (0 when there is none)
static void probe(const std::string& path, double& seconds, double& rms) {
    seconds = 0; rms = 0;
    AVFormatContext* in = nullptr;
    if (avformat_open_input(&in, path.c_str(), nullptr, nullptr) < 0) return;
    avformat_find_stream_info(in, nullptr);
    if (in->duration > 0) seconds = in->duration / double(AV_TIME_BASE);
    const int ai = av_find_best_stream(in, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (ai >= 0) {
        const AVCodec* dec = avcodec_find_decoder(in->streams[ai]->codecpar->codec_id);
        AVCodecContext* c = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(c, in->streams[ai]->codecpar);
        avcodec_open2(c, dec, nullptr);
        AVPacket* p = av_packet_alloc();
        AVFrame* fr = av_frame_alloc();
        double sum = 0; int64_t n = 0;
        while (av_read_frame(in, p) >= 0) {
            if (p->stream_index == ai && avcodec_send_packet(c, p) >= 0)
                while (avcodec_receive_frame(c, fr) >= 0)
                    if (fr->format == AV_SAMPLE_FMT_FLTP)
                        for (int i = 0; i < fr->nb_samples; ++i) { const float v = reinterpret_cast<float*>(fr->data[0])[i]; sum += v * v; ++n; }
            av_packet_unref(p);
        }
        av_frame_free(&fr); av_packet_free(&p); avcodec_free_context(&c);
        if (n) rms = std::sqrt(sum / double(n));
    }
    avformat_close_input(&in);
}

// a recording of `seconds` at 30 fps 320x240; game sound (silence) unless noGame; the microphone a 440 Hz tone
static bool record(Recorder& r, const std::string& path, double seconds, bool noGame, std::atomic<int>& saved,
                   const std::string& copyMidway = "") {
    saved = 0;
    r.startRecording(path);
    const auto t0 = Clock::now();
    std::vector<int16_t> silence(480 * 2, 0);
    std::vector<float> tone(480);
    int64_t micAt = 0;
    for (int f = 0; f < int(seconds * 100); ++f) {   // every 10 ms: sound; every 3rd: a picture
        const auto t = t0 + std::chrono::milliseconds(f * 10);
        std::this_thread::sleep_until(t);
        if (f % 3 == 0) {
            std::vector<uint8_t> nv12(320 * 240 * 3 / 2, 128);
            for (int y = 0; y < 240; ++y) for (int x = 0; x < 320; ++x) nv12[size_t(y) * 320 + x] = uint8_t((x + y + f) & 255);
            r.pushVideo(std::move(nv12), 320, 240, t);
        }
        if (!noGame) r.pushAudio(silence.data(), 480, t);
        for (int i = 0; i < 480; ++i, ++micAt) tone[size_t(i)] = 0.3f * std::sin(2 * M_PI * 440.0 * double(micAt) / 48000.0);
        r.pushMic(tone.data(), 480, t);
        if (f % 100 == 0 && std::getenv("REC_SIZES")) { std::error_code ec; std::printf("     t=%d s: %lld bytes\n", f / 100, (long long)std::filesystem::file_size(path, ec)); }
        if (!copyMidway.empty() && f == int(seconds * 80)) std::filesystem::copy_file(path, copyMidway, std::filesystem::copy_options::overwrite_existing);
    }
    r.stopRecording();
    for (int i = 0; i < 300 && !saved.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return saved.load() == 1;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: veyamoox-rec-test <work dir>\n"); return 2; }
    setenv("VEYAMOOX_REC_SOFTWARE", "1", 1);
    const std::filesystem::path dir = argv[1];
    std::filesystem::create_directories(dir);
    Recorder r;
    std::atomic<int> saved{0};
    std::mutex mm;
    std::vector<std::string> msgs;
    r.onMessage = [&](const std::string& m, bool error) {
        { std::lock_guard l(mm); msgs.push_back(m); }
        if (m == "recording-saved") saved = 1;
        if (error) { std::printf("     message: %s\n", m.c_str()); saved = -1; }
    };

    std::printf("1. game sound + microphone\n");
    const std::string a = (dir / "a.mp4").string(), cut = (dir / "cut.mp4").string();
    check(record(r, a, 6.0, false, saved, cut), "the recording is saved");
    auto bx = boxes(a);
    std::string list; for (auto& b : bx) list += b + " ";
    std::printf("     boxes: %s\n", list.c_str());
    check(indexOf(bx, "moov") >= 0 && indexOf(bx, "mdat") > indexOf(bx, "moov") && indexOf(bx, "moof") < 0,
          "an ordinary MP4: the index (moov) before the data, no fragments");
    double sec = 0, rms = 0;
    probe(a, sec, rms);
    std::printf("     %.2f s, sound RMS %.3f (the tone alone: %.3f)\n", sec, rms, 0.3 / std::sqrt(2.0));
    check(sec > 5.0 && sec < 7.0, "its length");
    check(rms > 0.1, "the microphone is in the sound");

    std::printf("2. no game sound: the microphone alone\n");
    const std::string b = (dir / "b.mp4").string();
    check(record(r, b, std::getenv("REC_LONG") ? 14.0 : 2.0, true, saved), "the recording is saved");
    probe(b, sec, rms);
    std::printf("     %.2f s, sound RMS %.3f\n", sec, rms);
    check(rms > 0.1, "the microphone is the sound track");

    std::printf("3. a recording cut off in the middle\n");
    check(indexOf(boxes(cut), "moof") >= 0, "the copy taken while recording is fragmented");
    {   // cut it off inside its last fragment, as a crash would
        const auto size = std::filesystem::file_size(cut);
        std::filesystem::resize_file(cut, size - size / 10);
    }
    std::string err;
    const bool repaired = Recorder::remuxToIndexed(cut, err);
    if (!repaired) std::printf("     %s\n", err.c_str());
    check(repaired, "repaired");
    bx = boxes(cut);
    check(indexOf(bx, "moov") >= 0 && indexOf(bx, "mdat") > indexOf(bx, "moov") && indexOf(bx, "moof") < 0, "an ordinary MP4 now");
    probe(cut, sec, rms);
    std::printf("     %.2f s\n", sec);
    check(sec > 1.0, "what was written before the cut is there");

    std::printf("4. RNNoise\n");
    DenoiseState* st = rnnoise_create(nullptr);
    std::mt19937 rng(1);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    std::vector<float> in(480), out(480);
    double ein = 0, eout = 0, lp = 0;
    for (int k = 0; k < 300; ++k) {   // a fan's rumble: low-passed noise (RNNoise leaves plain white noise mostly alone)
        for (float& v : in) { lp = 0.97 * lp + 0.03 * noise(rng) * 8.0; v = float(lp * 500.0); }
        rnnoise_process_frame(st, out.data(), in.data());
        if (k >= 100) for (int i = 0; i < 480; ++i) { ein += double(in[size_t(i)]) * in[size_t(i)]; eout += double(out[size_t(i)]) * out[size_t(i)]; }
    }
    rnnoise_destroy(st);
    std::printf("     fan-like noise: %.1f dB quieter\n", 10 * std::log10(ein / std::max(eout, 1.0)));
    check(eout < ein * 0.01, "fan-like noise at least 20 dB quieter");

    std::printf(failures ? "%d failed\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
