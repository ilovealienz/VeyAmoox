// VeyAmoox for Linux - GPU enhancement chain built from the original Veyra (Windows) HLSL shaders (compiled to SPIR-V).
//   RGBA8 -> RgbToLinear -> [AaLuma+AaFxaa] -> [SGSR, NIS, AMD FSR 3.1 or AMD FSR 4 upscale] -> [Sharpen/Grade] -> ScaleBlit(sRGB encode) -> RGBA8
#pragma once
#include <chrono>
#include <atomic>
#include <memory>
#include <mutex>
#include "FsrUpscaler.h"
#include "Fsr4Upscaler.h"
#include "FsrFrameGen.h"
#include "MotionEstimator.h"
#include "GpuTimer.h"
#include <array>
#include "VkContext.h"
#include <map>
#include <string>
#include <vector>

namespace veyamoox {

// Frame generation modes. Both are applied by the separately installed lsfg-vk Vulkan layer (Lossless Scaling) on
// VeyAmoox's window after VeyAmoox has shown its frame, so the chain itself does nothing for them. Values 1 and 4 were
// in-app frame generation (AMD FSR 3.1, later RIFE) and are read as LsfgFixed.
// Lossless Scaling 2x / 3x (lsfg-vk), or AMD FSR 3.1 frame generation inside VeyAmoox (free, live capture only)
enum class FrameGenMode { Off = 0, LsfgFixed = 2, LsfgFixed3 = 3, FsrFree = 5, VeyAmoox = 7 };   // 7: VeyAmoox's own (2x-4x)
// Denoisers (run first, on the source-size linear image, before FXAA/upscaling/sharpening).
enum class Denoise { Off = 0, Spatial = 1, Temporal = 2, Both = 3 };
// Upscaling method used when scale > 1. AmdFsr3 falls back to SGSR if FidelityFX cannot run.
// The numbers are saved in settings and profiles. 2 was AMD FSR 1 (removed in 1.9.x debug); it now means SGSR.
// NIS = NVIDIA Image Scaling (spatial, any GPU); FSR 4 = AMD's ML upscaler (add-on)
enum class Upscaler { Sgsr = 0, AmdFsr3 = 1, Nis = 3, AmdFsr4 = 4 };
inline Upscaler upscalerFromSetting(int v) { return v == 1 || v == 3 || v == 4 ? Upscaler(v) : Upscaler::Sgsr; }
inline const char* upscalerName(Upscaler u) {
    switch (u) { case Upscaler::AmdFsr3: return "FSR 3.1"; case Upscaler::Nis: return "NIS"; case Upscaler::AmdFsr4: return "FSR 4"; default: return "SGSR"; }
}

struct EnhanceSettings {
    bool enabled = true;
    float scale = 1.0f;       // output scale factor (>=1)
    Upscaler upscaler = Upscaler::Sgsr;
    bool fxaa = false;
    bool fsr4Int8 = false;    // FSR 4 on the INT8 network even where the FP8 one (matrix units) can run (tests)
    bool deflicker = false;   // anti-flicker: calms pixels that flicker between frames (LxDeflicker)
    // FSR 3.1 at the native size (scale 1): AMD's "native AA", i.e. temporal anti-aliasing
    bool fsrNativeAa() const { return enabled && (upscaler == Upscaler::AmdFsr3 || upscaler == Upscaler::AmdFsr4) && scale <= 1.001f && !retroTv && !pixelPerfect; }
    Denoise denoise = Denoise::Off;
    int denoiseStrength = 1;  // 0 light, 1 medium, 2 strong
    float hdrPeak = 1000.0f;  // HDR capture (P010): brightest level of the source in nits, tone-mapped to SDR white
    bool hdrOut = false;      // HDR display output (scRGB swapchain): out8_ holds PQ-coded light instead of sRGB
    float displayPeak = 1000.0f;   // HDR output: brightest level of the display in nits (HDR sources are mapped to it)
    bool vrr = false;         // live: show the game's own pictures at an even pace (for VRR displays; frame generation off)
    bool pacingRepair = false;
    // live: the exact pixel size the picture covers in the window (0 = unknown / pixel-perfect): the finished picture is
    // resampled to it (LxFit, Catmull-Rom) so Qt draws it 1:1 instead of stretching it bilinearly
    int fitW = 0, fitH = 0;
    bool hudLock = false;     // FSR frame generation: still HUD pixels in generated frames come from the real frame   // live with frame generation: re-time a locked game's unevenly shown pictures (MediaEngine)
    int fxaaQuality = 1;      // 0 medium, 1 high, 2 ultra (VeyAmoox AaFxaa3/4/5; SMAA medium / high / ultra)
    bool smaa = false;        // anti-aliasing with SMAA 1x instead of FXAA (when fxaa is on)
    // Colour effects (Veyra's ColorDetail): fine texture, midtone clarity, dehaze; -1..1, 0 = off
    float texture = 0.0f, clarity = 0.0f, dehaze = 0.0f;
    bool detailActive() const { return texture != 0.0f || clarity != 0.0f || dehaze != 0.0f; }
    float sharpen = 0.0f;     // 0..1
    float exposure = 0.0f;    // EV
    float contrast = 1.0f;
    float saturation = 1.0f;
    FrameGenMode frameGen = FrameGenMode::Off;
    // The in-between frames of FSR frame generation (FsrFrameGen::Interp): 0 FSR 3.1.6, 1 afmf-linux's interpolation,
    // 2 VeyAmoox's own (debug builds)
    int fgInterp = 0;
    int fgMult = 2;
    int fgNeural = 1;   // VeyAmoox's own: 0 alone, 1 with MihawkGen's network beside it, 2 MihawkGen's network alone (default 1 since 2.5.1)   // frames shown per real one with VeyAmoox's own interpolation: 2, 3, 4 (test builds)
    // "Retro TV": CRT-Geom (curved CRT, scanlines, aperture grille) as the last picture stage, at the output size.
    // Like frame generation it does not depend on the "Enhance" switch. retroLines: simulated lines (0 = the source's).
    bool retroTv = false;
    // Retro TV's look: 0 CRT-Geom, 1 CRT-Lottes, 2 CRT-Easymode, 3 zfast-CRT, 4 LCD (zfast-LCD, for handhelds)
    int retroLook = 0;
    int retroLines = 240;
    // Pixel-perfect: no smoothing upscaler; the picture is sent at its pixel grid and the display enlarges it by a whole
    // number with sharp pixels. pixelGrid 0 = the signal's own pixels, 1 = the measured game resolution (gridW x gridH,
    // set by the player from the content measurement; 0 = unknown). Retro TV comes first when both are on.
    bool pixelPerfect = false;
    int pixelGrid = 0;
    int gridW = 0, gridH = 0;
    bool pixelActive() const { return pixelPerfect && !retroTv; }
    // Frame generation is independent of the "Enhance" switch (that one only covers upscale/AA/sharpen/grade).
    bool lsfgFg() const { return frameGen == FrameGenMode::LsfgFixed || frameGen == FrameGenMode::LsfgFixed3; }
    bool fgPaused = false;    // ~120 Hz capture: no generated frames
    // frame generation inside VeyAmoox (FSR 3.1.6's, or VeyAmoox's own: the same path, another interpolation)
    bool fsrFg() const { return (frameGen == FrameGenMode::FsrFree || frameGen == FrameGenMode::VeyAmoox) && !fgPaused; }
    // frames shown per real one by it (VeyAmoox's own: 2-4)
    int inAppMult() const { return frameGen == FrameGenMode::VeyAmoox ? fgMult : 2; }

    bool isIdentity() const {
        return !retroTv && !pixelPerfect && (!enabled || (scale <= 1.001f && !fxaa && !deflicker && upscaler != Upscaler::AmdFsr3 &&
                            denoise == Denoise::Off && sharpen <= 0.001f && exposure == 0.0f &&
                            contrast == 1.0f && saturation == 1.0f && !detailActive()));
    }
};

// A raw frame handed to the zero-copy live path (everything after the upload happens on the GPU).
struct LiveInput {
    enum Format { RGBA, YUYV, UYVY, NV12, P010 } fmt = RGBA;   // P010: HDR (PQ, BT.2020), tone-mapped to SDR
    std::chrono::steady_clock::time_point time{};               // capture time (recording timestamps)
    const uint8_t* data = nullptr;
    size_t size = 0;
    int w = 0, h = 0, stride = 0;     // stride in bytes (Y-plane stride for NV12)
    bool fullRange = false;
    bool reuse = false;   // a redraw: the last uploaded picture is still on the GPU (no data; the capture buffer is back)
};

class EnhanceChain {
public:
    EnhanceChain(VkContext& ctx, std::string shaderDir);
    ~EnhanceChain();

    bool init(std::string& error);
    // Runs the chain on a tightly- or loosely-packed RGBA8 frame. Output is tightly packed RGBA8.
    // frameMs: time since the previous source frame (for the temporal passes).
    bool process(const uint8_t* rgba, int w, int h, int strideBytes, const EnhanceSettings& s,
                 std::vector<uint8_t>& out, int& outW, int& outH, std::string& error, float frameMs = 1000.0f / 30.0f,
                 int hdr = 0);   // hdr: 0 RGBA8; 1 PQ / 2 HLG = RGBA64 (16-bit R'G'B', BT.2020), tone-mapped to SDR
    // Zero-copy live path: records upload + conversion + enhancement into a command buffer that belongs to the
    // caller (Qt's frame). No submit, no fence, no readback: the result is liveOutput(), an RGBA8 GENERAL image.
    bool recordLive(VkCommandBuffer cb, int slot, const LiveInput& in, const EnhanceSettings& s, std::string& error,
                    float frameMs = 1000.0f / 60.0f);
    const ImageRes& liveOutput() const { return out8_; }
    // The image Qt shows: out8_, or with FSR frame generation a separate image that gets the generated frame first
    // and the real one half a frame later (recordShowReal).
    const ImageRes& liveDisplay() const { return fgActive_ ? disp_ : out8_; }
    bool fgShowRealPending() const { return fgActive_ && fgRealPending_; }
    // frames shown per real one now (2 = one generated; 3, 4 with VeyAmoox's own); the caller spaces them evenly and
    // calls recordShowReal() for each after the first, the last being the real frame
    int fgFramesPerReal() const { return fgActive_ ? 2 + fgExtraN_ : 2; }
    // at most this many frames per real one (the display's refresh over the source's frame rate)
    void setFgMultLimit(int n) { fgMultLimit_ = n; }
    void recordShowReal(VkCommandBuffer cb);   // (3x / 4x: the next in-between frame, then the real one)
    const std::string& fgError() const { return fgError_; }
    // Measured GPU time (Vulkan timestamps), smoothed: total and per stage; -1 when not available.
    float gpuMs() const { return timer_.totalMs(); }
    std::array<float, GpuTimer::kStages> gpuStageMs() const { return timer_.stageMs(); }
    GpuTimer::Sums gpuSums() const { return timer_.sums(); }
    void resetGpuSums() { timer_.resetSums(); if (fg_) fg_->resetPartSums(); }
    // frame generation's parts (optical flow, motion, interpolation), ms per frame since resetGpuSums()
    FsrFrameGen::Parts fgParts() const { return fg_ ? fg_->partSums() : FsrFrameGen::Parts{}; }
    std::string upError() const { return upError_; }
    FsrUpscaler* upscaler() { return fsrUp_.get(); }   // test hook
    // AMD FSR 4: the add-on's folder (empty = not installed); whether this GPU can run it
    void setFsr4Dir(const std::string& dir) { std::lock_guard l(fsr4M_); fsr4Dir_ = dir; }
    bool fsr4Supported(std::string* why = nullptr) const { return Fsr4Upscaler::supported(ctx_, why); }
    bool fsr4Fp8Supported(std::string* why = nullptr) const { return Fsr4Upscaler::fp8Supported(ctx_, why); }
    // "FP8" / "INT8" while FSR 4 runs (else empty), and why it is not FP8
    std::string fsr4Path() const { std::lock_guard l(fsr4M_); return fsr4Path_; }
    std::string fsr4Fp8Why() const { std::lock_guard l(fsr4M_); return fsr4Fp8Why_; }
    uint64_t liveGeneration() const { return liveGen_; }
    // a jump in the timeline (seek, new source): no temporal pass may blend across it, frame generation included
    void resetHistory() { upHistory_ = false; nrHistory_ = false; dfHistory_ = false; mvPrev_ = false; fgReset_ = true; hudReset_ = true; }
    static void outputSize(int w, int h, const EnhanceSettings& s, int& ow, int& oh);

    // OBS stream (live path): when maxHeight >= 0, every displayed image is downscaled to fit
    // maxHeight (0 = original size) and copied to host memory inside the live command buffer. pollStream() (any
    // thread) returns the copies the GPU has finished, oldest first.
    struct StreamFrame { std::vector<uint8_t> rgba; int w = 0, h = 0; int delayMs = 0; };
    void setStreamMaxHeight(int h) { streamMaxH_ = h; }
    void pollStream(std::vector<StreamFrame>& out);

    // Recording (live path): when maxHeight >= 0 every displayed image is converted to NV12 at that height
    // (0 = original size) and copied to host memory, like the OBS stream. pollRecord() returns the finished copies.
    // nv12 (tightly packed), or GPU-direct: 'map' points at the NV12 picture in GPU memory (rows 'pitch' bytes apart, the
    // UV plane at pitch*h) that is also the DMA-BUF 'fd'; it stays valid while 'hold' lives (the encoder reads it there)
    struct RecFrame {
        std::vector<uint8_t> nv12; int w = 0, h = 0; std::chrono::steady_clock::time_point t{};
        uint8_t* map = nullptr; int pitch = 0; int fd = -1; size_t size = 0; std::shared_ptr<void> hold;
    };
    void setRecordDmabuf(bool on) { recDmabuf_ = on; }
    bool recordDmabufPossible() const { return ctx_.caps().dmabufExport; }
    void setRecordMaxHeight(int h) { recMaxH_ = h; }
    // the recording (and the replay) also gets frame generation's in-between frames, at their own times between the
    // real ones, so it is as smooth as the screen (VeyAmoox's own interpolation)
    void setRecordFg(bool on) { recFg_ = on; }
    void pollRecord(std::vector<RecFrame>& out);
    // Screenshot (live path): the next displayed image is copied at full size; pollScreenshot() returns it once.
    void requestScreenshot() { shotWanted_ = true; }
    bool pollScreenshot(StreamFrame& out);

private:
    struct StreamSlot {
        ImageRes img; BufferRes buf; VkEvent ev = VK_NULL_HANDLE;
        bool pending = false; uint64_t seq = 0; int delayMs = 0;
    };
    static constexpr int kStreamSlots = 6;
    StreamSlot stream_[kStreamSlots];
    std::mutex streamM_;
    std::atomic<int> streamMaxH_{-1};
    uint64_t streamSeq_ = 0;
    void recordStream(VkCommandBuffer cb, const ImageRes& src, int delayMs);
    void releaseStream();
    struct RecSlot {
        ImageRes y, uv; BufferRes buf; VkEvent ev = VK_NULL_HANDLE;
        bool pending = false; uint64_t seq = 0; std::chrono::steady_clock::time_point t{};
        // GPU-direct: buf is a DMA-BUF (fd), rows 'pitch' apart; 'held' while the encoder still reads it
        int fd = -1; uint32_t pitch = 0; std::shared_ptr<std::atomic<bool>> held;
        bool direct = false;   // made for GPU-direct (even if the driver then refused the memory)
        bool busy() const { return pending || (held && held->load()); }
    };
    static constexpr int kRecSlots = 12;   // (with frame generation up to 4 frames per real one)
    RecSlot rec_[kRecSlots];
    std::atomic<int> recMaxH_{-1};
    std::atomic<bool> recFg_{true};
    std::atomic<bool> recDmabuf_{false};
    bool recDmabufWarned_ = false;
    const ImageRes* fgShownRec_ = nullptr;   // the last in-between frame shown (fgOut_ or its HUD-locked copy)
    std::chrono::steady_clock::time_point recRealT_{};   // the last real frame given to the recording
    uint64_t recSeq_ = 0;
    void recordRec(VkCommandBuffer cb, const ImageRes& src, std::chrono::steady_clock::time_point t, bool keepSize = false);
    StreamSlot shot_;
    std::atomic<bool> shotWanted_{false};
    void recordShot(VkCommandBuffer cb, const ImageRes& src);
    void run(const char* k, std::initializer_list<const ImageRes*> in, std::initializer_list<const ImageRes*> outs,
             const void* ubo, uint32_t uboSize, int dw, int dh, int g);
    void recordPost(const ImageRes* start, const EnhanceSettings& s);
    // HDR sources: the level the source is tone-mapped to (1.0 in the working image): SDR white, or the display's peak
    static float hdrTarget(const EnhanceSettings& s) {
        return s.hdrOut ? std::clamp(std::min(s.displayPeak, s.hdrPeak), 203.0f, 10000.0f) : 203.0f;
    }
    float frameNits_ = 203.0f;
    bool frame2020_ = false;   // HDR output: the working image holds BT.2020 (HDR source) instead of BT.709
    std::atomic<bool> outPq_{false};
    uint32_t pqFrame_ = 0;
    void retire(ImageRes& img);
    void collectRetired();
    bool ensureLive(int w, int h, int ow, int oh, std::string& error, int dw = 0, int dh = 0, size_t inputBytes = 0);
    bool loadKernel(const std::string& name, std::string& error);
    bool ensureResources(int w, int h, int ow, int oh, std::string& error, int dw = 0, int dh = 0);
    int dw_ = 0, dh_ = 0;   // out8_'s size: the window fit (LxFit) or ow x oh
    ImageRes pre8_;         // the finished picture at ow x oh before LxFit (only when dw/dh differ)
    void releaseResources();
    VkPipeline kernel(const char* name) const;

    VkContext& ctx_;
    std::string dir_;
    std::map<std::string, VkPipeline> kernels_;

    int w_ = 0, h_ = 0, ow_ = 0, oh_ = 0;
    ImageRes src_, lin_, linB_, luma_, up_, fin_, out8_;
    std::unique_ptr<FsrUpscaler> fsrUp_;
    std::unique_ptr<Fsr4Upscaler> fsr4Up_;
    std::string fsr4Dir_;
    std::string fsr4Path_, fsr4Fp8Why_;
    mutable std::mutex fsr4M_;   // fsr4Dir_ is set from the UI thread, fsr4Path_ read from it
    std::unique_ptr<FsrFrameGen> fg_;
    uint32_t crtFrame_ = 0;          // Retro TV interlace field
    ImageRes nisScale_, nisUsm_;     // NIS filter coefficient tables (2 x 64 RGBA32F each)
    // SMAA 1x: edges, blending weights (source size) and the two lookup tables
    ImageRes smaaEdges_, smaaWeights_, smaaArea_, smaaSearch_;
    bool ensureSmaa(int w, int h);
    // colour effects: the low-resolution base (ping-pong) and the result at the output size
    ImageRes detLow_[2], detOut_;
    const ImageRes* recordDetail(const ImageRes* in, const EnhanceSettings& s, int ow, int oh);
    BufferRes nisStaging_;
    bool recordNis(const ImageRes& src, int w, int h, int ow, int oh);
    ImageRes fgOut_, disp_;
    ImageRes fgExtra_[2];   // 3x / 4x: the later in-between frames
    int fgNeural_ = 1;
    int fgExtraN_ = 0, fgNextExtra_ = 0, fgMult_ = 2, fgMultLimit_ = 4;
    // HUD lock (LxHudUpdate / LxHudCompose): per-pixel state, the previous real frame (ping-pong), the composed frame
    ImageRes hudState_, hudPrev_[2], hudOut_;
    int hudCur_ = 0;
    bool hudLock_ = false, hudReset_ = true;
    int fgInterp_ = 0;
    bool fgActive_ = false, fgRealPending_ = false, fgReset_ = true;
    std::string fgError_;
    const ImageRes& hudFor(const ImageRes& gen);
    bool recordFg(VkCommandBuffer cb);
    void copyToDisplay(VkCommandBuffer cb, const ImageRes& src);
    // denoisers
    std::unique_ptr<MotionEstimator> nrMotion_;
    GpuTimer timer_;
    ImageRes nrOut_, nrHist_[2];
    int nrCur_ = 0;
    bool nrHistory_ = false;          // the temporal denoiser has a previous result of this sequence
    const ImageRes* recordDenoise(const ImageRes* in, const EnhanceSettings& s, const ImageRes* mv);
    // the motion of this frame (one estimate shared by anti-flicker and the temporal denoiser); null on a reset
    const ImageRes* recordMotion(const ImageRes* in);
    ImageRes dfOut_, dfPrev_[2], dfAl_[2], dfPrev2_[2];
    int dfCur_ = 0;
    bool dfHistory_ = false;
    bool mvPrev_ = false;
    bool uploadValid_ = false;   // the raw upload images hold the last live picture (LiveInput::reuse)
    int upW_ = 0, upH_ = 0, upFmt_ = -1;   // the shared motion estimator saw the previous frame (else its next field starts over)
    const ImageRes* recordDeflicker(const ImageRes* in, const ImageRes* mv);
    bool upHistory_ = false;          // FSR upscaling has seen the previous frame of this sequence
    std::string upError_;
    uint64_t upFailedKey_ = 0;        // sizes at which FSR upscaling failed to start (0 = none)
    float frameMs_ = 1000.0f / 30.0f; // time since the previous source frame (for the temporal passes)
    BufferRes staging_, readback_;
    // live path
    ImageRes rawPacked_, rawY_, rawUV_, rawY16_, rawUV16_, src16_;   // src16_: HDR video (RGBA64)
    BufferRes staging16_;   // the 16-bit planes only exist for P010 (HDR)
    BufferRes liveStaging_[VkContext::kSlots];
    VkDeviceSize liveStagingSize_ = 0;
    int liveW_ = 0, liveH_ = 0;
    uint64_t liveGen_ = 0;
    bool liveMode_ = false;
    struct Retired { ImageRes img; int framesLeft; };
    std::vector<Retired> retired_;   // old output images stay alive until Qt has dropped its texture wrapper
};

} // namespace veyamoox
