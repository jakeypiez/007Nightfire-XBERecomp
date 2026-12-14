#pragma once
// What the Direct3D 11 and 12 renderers share: formats and sizes, guest state read into draw constants and pipeline
// keys, target bookkeeping, the passes' constants, HDR10 detection, the perf diagnostic
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#include <d3dcommon.h>
#include <dxgi1_6.h>
#else
#include "core/win_compat.h"
#endif

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "gpu/backend.h"
#include "gpu/shaders.h"
#include "gpu/target.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "d3d/d3d8.h"
#include "d3d/pass_hlsl.h"

namespace gpu {

constexpr DXGI_FORMAT kBgra = DXGI_FORMAT_B8G8R8A8_UNORM;

// perf diagnostic: where a frame's time goes, logged once a second with diag::Perf
using PerfClock = std::chrono::steady_clock;
double PerfMs(PerfClock::time_point t);

struct Perf {
    // milliseconds
    uint64_t draw_ticks = 0;  // TickScope's
    double sig = 0;
    double texup = 0;
    double compile = 0;
    double clear = 0;
    double copy = 0;
    double present = 0;
    double wait = 0;
    double swap = 0;
    double sync = 0;
    // counts and bytes
    uint64_t draws = 0;
    uint64_t verts = 0;
    uint64_t upload = 0;
    uint64_t overflow = 0;
    uint64_t sigs = 0;
    uint64_t sig_bytes = 0;
    uint64_t texups = 0;
    uint64_t texup_bytes = 0;
    uint64_t newtex = 0;
    uint64_t targets = 0;
    uint64_t rtups = 0;
    uint64_t shrinks = 0;
    uint64_t syncs = 0;
    uint64_t psos = 0;
    uint64_t shaders = 0;
    uint64_t raw = 0;
    uint64_t lates = 0;
};
extern Perf g_perf;
struct PerfScope {
    double& acc;
    PerfClock::time_point t = PerfClock::now();
    ~PerfScope() { acc += PerfMs(t); }
};
// for timers every draw runs: a time stamp counter read costs a fraction of a clock read
struct TickScope {
    uint64_t& acc;
#ifdef _WIN32
    uint64_t t = __rdtsc();
    ~TickScope() { acc += __rdtsc() - t; }
#else
    uint64_t t = xbe_perf_ticks();
    ~TickScope() { acc += xbe_perf_ticks() - t; }
#endif
};

// Depth is reversed in a 32 bit float buffer: 1 at the near clip, 0 at the far one, where a float keeps its finest
// steps; a 24 bit buffer storing z / w lost the steps that told distant surfaces apart
constexpr DXGI_FORMAT kDepthTypeless = DXGI_FORMAT_R32G8X24_TYPELESS;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
constexpr DXGI_FORMAT kDepthRead = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
constexpr float kDepthFar = 0;

// HDR10 output: back buffers in PQ over BT.2020; SDR white and peak in nits when Windows can't tell
constexpr DXGI_FORMAT kHdr10Format = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr float kDefaultPaperNits = 200.0f;
constexpr float kDefaultPeakNits = 1000.0f;

// D3DBLEND, the console uses GL values
constexpr uint32_t kBlendDestColor = 0x306;  // D3DBLEND_DESTCOLOR

constexpr uint32_t kFillWireframe = 0x1B01;  // D3DFILL_WIREFRAME
constexpr uint32_t kZUseW = 2;               // D3DZB_USEW

struct PsoKey {
    uint64_t vs;
    uint64_t ps;
    uint32_t regs;
    uint32_t topo;
    uint32_t has_rt;
    uint32_t has_ds;
    uint32_t elements[16];  // per register: DXGI format, buffer << 8, offset << 16
    uint32_t blend;
    uint32_t src;
    uint32_t dst;
    uint32_t op;
    uint32_t wmask;
    uint32_t zen;
    uint32_t zwrite;
    uint32_t zfunc;
    uint32_t sten;
    uint32_t sfunc;
    uint32_t smask;
    uint32_t swmask;
    uint32_t sfail;
    uint32_t szfail;
    uint32_t spass;
    uint32_t cull;
    uint32_t ccw;
    uint32_t fill;
    int32_t zbias;
    float zslope;
    uint32_t rtfmt;
    uint32_t samples;  // the bound targets'
    uint32_t ao_mark;  // the stencil holds ambient occlusion's character mark, not the game's state
    uint32_t sprite;   // DrawShaders::sprite
};

// Blit's settings past the source and its rectangle
struct BlitOptions {
    bool gamma = false;       // through the gamma lookup
    bool alpha = false;       // the source's alpha, else 1
    uint32_t taps = 1;        // n x n box filter per pixel
    float mul = 1;            // colour scale
    DXGI_FORMAT rtv = kBgra;  // the target's format
    bool over = false;        // premultiplied over the target, which keeps its alpha
    uint32_t samples = 1;     // the target's
    const float* colour = nullptr;  // 3x3 colour matrix by rows, nullptr leaves colours alone
};

// the last targets EnsureTarget and FindTarget marked used, so target_used_ is written once a frame each
struct UsedTarget {
    uint32_t data = 0;
    uint64_t frame = UINT64_MAX;
};

// what a scene draw writes beside its colour for TAA
enum class SceneOutput : uint32_t {
    None,
    Motion,       // its motion, from its program run over last frame's constants too
    CoverAlpha,   // a sprite blended by its alpha: how much of the pixel it covers
    CoverColour,  // a sprite added as bright as it is
};

// a draw's shaders: what they are made from, their cache keys, the hashes Compile returned and the compiled blobs
struct DrawShaders {
    bool prog = false;  // a vertex program, else the fixed function pipeline
    bool quad = false;
    bool fixed_transform = false;  // fixed function on untransformed vertices: the shader reads matrices and lights
    bool sprite = false;           // a program's points drawn as point sprites (SpriteHlsl)
    SceneOutput output = SceneOutput::None;
    const float* last = nullptr;  // SceneOutput::Motion: last frame's vertex constants of the draw it matched
    FixedKey fk;
    uint64_t vkey = 0;
    uint64_t vh = 0;
    uint64_t pkey = 0;
    uint64_t ph = 0;
    ID3DBlob* vs_code = nullptr;
    ID3DBlob* ps_code = nullptr;
};

// the render target's console size in pixels, or the depth buffer's without one
struct GuestExtent {
    uint32_t w;
    uint32_t h;
};

// what the constants and the pixel shader read of a draw's four texture stages
struct StageInfo {
    TexInfo info[4];
    bool rt[4] = {};            // stage samples a render target
    float k[4] = {1, 1, 1, 1};  // Extension::Sample's k
    float wide[4] = {};         // host texels per console texel of a target read into a smaller one, 0 otherwise
};

// a smaller depth surface's console size, above the address bits
constexpr int kKeyWidthShift = 34;
constexpr int kKeyHeightShift = 48;

constexpr float kUpscaledMin = 1.01f;  // host texels per console texel past rounding: the target is upscaled

// a P8 texture's palette: its colours, their address (part of the texture's key) and their hash, all 0 without one
struct StagePalette {
    uint32_t colours[256] = {};
    uint32_t va = 0;
    uint64_t hash = 0;
};

// D3DTEXF: 1 point, 2 linear, 3 anisotropic
constexpr uint32_t kTexfLinear = 2;
constexpr uint32_t kTexfAnisotropic = 3;
// D3DTADDRESS values the samplers test
constexpr uint32_t kTaddressWrap = 1;
constexpr uint32_t kTaddressClamp = 3;

constexpr uint32_t kQuadVertices = 6;  // a quad drawn as two triangles

constexpr uint64_t kPixelKeySalt = 0x9E3779B97F4A7C15ull;

// stencil bit 6 marks a character for ambient occlusion; the game never uses stencil
constexpr uint32_t kAoCharacterBit = 0x40;

struct GuestRect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

struct GuestPoint {
    int32_t x;
    int32_t y;
};

// a drawn copy's rect in guest pixels: the source corners and where it lands
struct DrawnRect {
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
    float dx = 0;
    float dy = 0;
};

// a drawn copy's taps round down a ratio a hair over a whole number
constexpr float kTapsSlack = 1e-3f;

// ramp_ holds the red, green and blue ramps, 256 entries each
constexpr int kRampRed = 0;
constexpr int kRampGreen = 256;
constexpr int kRampBlue = 512;

// a draw's viewport and scissor in a target's host pixels
struct ViewRect {
    float x;
    float y;
    float w;
    float h;
    RECT scissor;
};

// a w buffer's clip range in the units of a draw's clip w
struct WRange {
    float near_w;
    float far_w;
};

// SMAA's own targets: edges, then blend weights, then the blended frame in the frame's format
constexpr DXGI_FORMAT kSmaaEdgeFormat = DXGI_FORMAT_R8G8_UNORM;
constexpr DXGI_FORMAT kSmaaWeightFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr int kSmaaEdges = 0;
constexpr int kSmaaWeights = 1;
constexpr int kSmaaBlend = 2;

// ambient occlusion's target format, and the formats its passes read at t0 to t2: depth, the pass before, stencil
constexpr DXGI_FORMAT kAoFormat = DXGI_FORMAT_R16G16_FLOAT;
constexpr DXGI_FORMAT kAoViewFormats[3] = {kDepthRead, kAoFormat, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT};
constexpr int kAoStencilView = 2;
constexpr float kAoMaxSpan = 0.15f;  // most pixels the radius may span, as a share of the viewport height
constexpr float kAoRadius = 0.8f;    // world units, the engine's are metres

// diagnostics
bool CaptureOn();  // F3 captures, debug builds only
void LogPerf();    // once a second with diag::Perf

// guest values
float Bits(uint32_t v);
void Color(uint32_t argb, float* o);
// D3DCMP_NEVER 0x200 to D3DCMP_ALWAYS 0x207 as Direct3D 11 and 12 number them, from 1
uint32_t CmpFunc(uint32_t v);
DXGI_FORMAT HostFormat(Host h);
uint8_t ShadowDepthKind(uint32_t format);
uint32_t GuestPitch(uint32_t width);
uint32_t SimpleState(const State& s, uint32_t method);
TexKind TextureKind(const TextureDesc& d);
void ReadStagePalette(const State& s, int stage, const TextureDesc& d, StagePalette& palette);

// targets
uint64_t MemSig(uint32_t data, uint32_t total);
bool Changed(const TargetBase& t);
bool LatchCpuWrite(TargetBase& t);
std::vector<uint8_t> LatchCpuChanges(TargetBase& t);
uint64_t TargetMapKey(uint32_t data, bool depth);
RECT ScaledRect(const TargetBase& t, int x0, int y0, int x1, int y1);
RECT ScaledViewportRect(const Viewport& v, const TargetBase& rt);
// a w x h target's viewport over it all, the guest viewport being in the shader, and the scissor clipping to it;
// wide: the draw sits in the largest 16:9 box of the target, at side of its spare width
ViewRect ViewportScissorRect(const State& s, uint32_t gw, float w, float h, bool wide, float side);

// shaders and pipeline keys
DrawShaders ClassifyShaders(const State& s, const Assembled& a, uint32_t count);
void EnsureProgramHash(const State& s);
uint64_t VertexKey(const State& s, const Assembled& a, const DrawShaders& sh);
std::string VertexHlsl(const State& s, const Assembled& a, const DrawShaders& sh);
// the pixel shader with what sh.output writes beside its colour, and its cache key
std::string DrawPixelHlsl(const PixelKey& pk, const DrawShaders& sh);
uint64_t PixelShaderKey(const PixelKey& pk, const DrawShaders& sh);
// every vertex shader writes its depth reversed through ReversedClip
std::string InsertReversedClip(std::string s);
std::string SpriteHlsl();
// shadow tests on reversed depth, set as g_shader_hooks before any shader is made
const ShaderHooks& ReversedShadowHooks();
void KeyBlend(const State& s, PsoKey& k);
void KeyDepthStencil(const State& s, const Assembled& a, const TargetBase* ds, PsoKey& k);
// every draw into the scene's depth writes the character mark, so last frame's marks never stay
bool MarksCharacters(const PsoKey& k, const TargetBase* ds, uint32_t guest_w, uint32_t guest_h);
void KeyCharacterMark(PsoKey& k);
void KeyRasterizer(const State& s, const Assembled& a, PsoKey& k);
bool UnitTexcoords(const Assembled& a);
bool AnyStageWraps(const State& s);
D3D_PRIMITIVE_TOPOLOGY PrimitiveTopology(const Assembled& a);
bool SpriteOnStage3(const State& s, uint32_t prim);
State SpriteStageZero(const State& s);

// draw constants
void FillSurfaceConstants(const State& s, GuestExtent size, DrawConstants& c);
void FillFogConstants(const State& s, bool vertex_program, DrawConstants& c);
void FillCombinerConstants(const State& s, DrawConstants& c);
void FillDepthConstants(const State& s, const DrawShaders& sh, const PsoKey& k, DrawConstants& c);
// target_scale: host pixels per console pixel of the bound target
float RenderTargetShift(const State& s, const DrawShaders& sh, float target_scale);
// rt_shift: RenderTargetShift, for the stages that read a target
void FillTextureConstants(const State& s, const StageInfo& stages, float rt_shift, DrawConstants& c);
void FillTransformConstants(const State& s, GuestExtent size, DrawConstants& c);
void FillLightConstants(const State& s, const FixedKey& fk, DrawConstants& c);
WRange DrawWRange(const State& s, bool program);

// CopyRects' guest lists
GuestRect ReadGuestRect(uint32_t rects, uint32_t i);
GuestPoint ReadGuestPoint(uint32_t points, uint32_t i);
DrawnRect ReadDrawnRect(uint32_t src_rects, uint32_t dst_points, uint32_t i);
UINT ScaleUnsigned(int32_t v, float sc);

#ifdef _WIN32
// HDR10 output: the output showing monitor mon, false when no adapter has it; Windows' SDR brightness there in nits
bool FindOutput(IDXGIFactory4* factory, HMONITOR mon, DXGI_OUTPUT_DESC1& desc);
float SdrWhiteNits(HMONITOR mon);
#endif

// colour blind mode 1 to 3 as the frame's colour matrix, by rows
std::array<float, 9> ColourBlindMatrix(uint32_t mode);

// one F3 frame capture: every draw in a text file, each target as the frame leaves it, the textures it read
struct CaptureLog {
    FILE* file = nullptr;
    std::filesystem::path dir;
    uint32_t i = 0;   // the next line's number
    uint32_t rt = 0;  // surface data of the target the frame is drawing to
    std::unordered_set<uint32_t> seen;     // textures saved
    std::unordered_set<uint64_t> shaders;  // shaders written
};
// a draw as its capture line has it: ds the depth surface bound, 0 without
struct DrawCall {
    uint32_t prim;
    uint32_t count;
    uint32_t ds;
};
void StartCapture(CaptureLog& cap);
// the draw's state, without its newline: the backend adds its textures, EndDrawLine ends it
void WriteDrawLine(CaptureLog& cap, const State& s, const DrawCall& d, const PsoKey& k, const DrawConstants& c);
void EndDrawLine(CaptureLog& cap, const State& s, const Assembled& a, uint32_t count, const DrawConstants& c);
void CaptureShaders(CaptureLog& cap, const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk);
// BGRA rows w x h as name.bmp
void WriteBmp(const CaptureLog& cap, const char* name, const std::vector<uint8_t>& px, uint32_t w, uint32_t h);

// TAA: the frame's scene and its views, the jitter its draws take, the motion they write beside their colour and
// the constants of the passes that resolve it
constexpr DXGI_FORMAT kMotionFormat = DXGI_FORMAT_R16G16_FLOAT;
// what the scene's draws wrote: their motion in red and green, the sprites' cover in blue
constexpr DXGI_FORMAT kDrawnMotionFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr float kNoMotion = 32768;  // the drawn motion's clear and an unmatched draw's: the depth is reprojected there
constexpr uint32_t kMotionConstants = 32;  // kMotionHlsl's, a view
constexpr uint32_t kCasConstants = 8;      // kCasPass's

// a draw's primitives as Backend::Draw takes them
struct DrawRange {
    uint32_t prim;
    uint32_t start;
    uint32_t count;
    const uint8_t* indices;
};

// the motion variant of a program's vertex shader, with last frame's constants after its own (MotionHistory)
std::string MotionVertexHlsl(std::string s);
// a pixel shader that also writes what out names at SV_Target1
std::string ScenePixelHlsl(std::string s, SceneOutput out);

// last frame's scene draws that wrote motion, to match this frame's to: of the same signature, the nearest constants
class MotionHistory {
public:
    void Begin();
    // records a draw's vertex constants; last frame's of the draw it matched, null when none
    const float* Match(uint64_t signature, const float* constants);

private:
    struct Frame {
        std::vector<float> constants;  // kVsConstantFloats a draw
        std::vector<bool> taken;
        std::unordered_map<uint64_t, std::vector<uint32_t>> by_signature;
    };
    Frame frames_[2];
    int now_ = 0;
};

// The frame's scene: the views SceneView named, from the first of a present until SceneEnd. Its draws to the back
// buffer sized single sample targets are offset by Jitter host pixels and write what Output gives beside their colour.
class TaaFrame {
public:
    // upscale: output pixels per scene pixel across, FSR's
    void View(const SceneView& v, const Viewport& viewport, uint64_t present, float upscale = 1);
    bool Close();  // false when no scene was open
    void Camera(float& near_plane, float& far_plane, float& fov_y) const;
    // after the resolve: its views are what the next scene reprojects to, or the history starts over
    void Resolved(bool ok);
    bool Open() const { return open_; }
    const float* Jitter() const { return jitter_; }
    // the history shows another view: no scene last present, or a view new to this one
    bool Reset() const;
    size_t Views() const { return views_.size(); }
    // what a draw to the scene writes beside its colour
    SceneOutput Output(const State& s, const DrawShaders& sh, const Assembled& a, const DrawRange& r);
    // last frame's vertex constants of the motion draw this one matched, null when none
    const float* Match(const State& s, const DrawRange& r);
    // view i's kMotionHlsl constants over rt; false when it can't be reprojected
    bool MotionConstants(size_t i, const TargetBase& rt, float out[kMotionConstants]) const;
    uint32_t MotionDraws() const { return motion_draws_; }
    uint32_t Matched() const { return matched_; }

private:
    struct ViewDraw {
        SceneView view;
        Viewport viewport;
    };
    void LatchDepth(const State& s, bool program);

    bool open_ = false;
    uint64_t scene_present_ = UINT64_MAX;  // the present the last scene opened in
    uint64_t resolved_present_ = UINT64_MAX;
    uint32_t phase_ = 0;
    float jitter_[2] = {};
    std::vector<ViewDraw> views_;
    std::unordered_map<uint32_t, SceneView> last_;  // the last resolved scene's views by id
    MotionHistory draws_;
    std::unordered_set<uint64_t> surfaces_;  // GeometryKey of the draws that wrote depth
    // the depth the motion pass reads, as the scene's last depth written draw stored it
    bool w_buffer_ = false;
    WRange w_range_{};
    uint32_t motion_draws_ = 0;
    uint32_t matched_ = 0;
};

// what the last scenes did, logged when it changes
void LogTaa(const char* what);

// AMD CAS: its HLSL, then its constants (CasSetup in ffx_cas.h, sharpening alone) and the alpha source's shift in uv
const char* CasHlsl();
void CasConstants(float shift_x, float shift_y, float out[kCasConstants]);

}  // namespace gpu
