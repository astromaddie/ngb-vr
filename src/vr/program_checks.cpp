#include "d3d/gpu/shaders.h"
#include "vr/bridge.h"
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace {
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
void source(uint32_t* w, int operand, int mux, int reg, int swizzle) {
    if (operand == 0) { w[1] |= swizzle; w[2] |= (mux << 26) | (reg << 28); }
    else if (operand == 1) w[2] |= (swizzle << 17) | (mux << 11) | (reg << 13);
    else { w[2] |= (swizzle << 2) | (reg >> 2); w[3] |= (mux << 28) | ((reg & 3) << 30); }
}
std::vector<uint32_t> program() {
    // The XDK tail from the runtime's paired-issue regression, preceded by an
    // unrelated water-style reciprocal. That reciprocal is not a capture site.
    std::vector<uint32_t> p(16);
    auto* rcp = p.data();
    rcp[1] = 2u << 25; source(rcp, 2, 2, 0, 0xff); rcp[3] |= 8u << 16;
    auto* mov = rcp + 4;
    mov[1] = 1u << 21; source(mov, 0, 2, 0, 0x1b); mov[3] = (15u << 12) | (1u << 11);
    auto* mul = mov + 4;
    mul[1] = (3u << 25) | (2u << 21) | (58u << 13);
    source(mul, 0, 1, 12, 0x1b); source(mul, 1, 3, 0, 0x1b); source(mul, 2, 1, 12, 0xff);
    mul[3] |= (7u << 20) | (8u << 16) | (14u << 12) | (1u << 11);
    auto* mad = mul + 4;
    mad[1] = (4u << 21) | (59u << 13);
    source(mad, 0, 1, 12, 0x1b); source(mad, 1, 1, 1, 0); source(mad, 2, 3, 0, 0x1b);
    mad[3] |= (14u << 12) | (1u << 11) | 1;
    return p;
}
std::array<float,4> transform(const std::array<float,4>& p, const std::array<float,16>& m) {
    std::array<float,4> out{};
    for (int c=0;c<4;++c) for (int r=0;r<4;++r) out[c] += p[r]*m[r*4+c];
    return out;
}
}
int main(int argc, char** argv) {
    if (argc > 1) {
        // Feed the token line from NGB_VR_INVENTORY_DIR through the production
        // analyzer without putting disc-derived shader programs in the tests.
        for (int i=1;i<argc;++i) {
            std::ifstream file(argv[i]); std::string line;
            std::getline(file,line); std::getline(file,line);
            std::istringstream words(line); uint32_t word;
            std::vector<uint32_t> tokens;
            while (words >> std::hex >> word) tokens.push_back(word);
            const auto info = gpu::AnalyzeVertexPosition(tokens);
            std::printf("%s capture=%d matrix=%d screen=%x offset=%d scale=%d reason=%s\n", argv[i], info.instruction,
                info.matrixConstant, info.screenOutputs,info.screenOffsetConstant,info.screenScaleConstant,info.reason);
            if (info.instruction < 0) ++failures;
        }
        return failures ? 1 : 0;
    }
    const auto p = program();
    check(gpu::AnalyzeVertexPosition(p).instruction == 2, "capture precedes paired viewport MUL/RCC, not first reciprocal");
    auto eye = gpu::VertexProgramEyeHlsl(p, 1);
    auto flat = gpu::VertexProgramHlsl(p, 1);
    check(eye.find("clipGame = oPos;") < eye.find("c[58]", eye.find("VOut main")), "capture reads complete position before viewport scale");
    check(eye.find("o.pos = clipEye;") != std::string::npos && flat.find("clipGame") == std::string::npos, "only eye translation replaces homogeneous output");
    auto interleaved = p;
    interleaved.insert(interleaved.begin()+12,{0,1u<<21,0,0});
    check(gpu::AnalyzeVertexPosition(interleaved).instruction == 2, "unrelated scheduled instruction inside viewport tail");
    auto delayed = interleaved;
    delayed[9] &= ~(7u<<25); delayed[11] &= ~(15u<<16);
    delayed[13] = 3u<<25; delayed[14] = 0; delayed[15] = (8u<<16) | (1u<<20);
    source(delayed.data()+12,2,1,12,0xff);
    check(gpu::AnalyzeVertexPosition(delayed).instruction == 2, "delayed reciprocal still captures before scale");
    delayed[13] = 2u<<25;
    check(gpu::AnalyzeVertexPosition(delayed).instruction < 0, "a non-clamped reciprocal is a different suffix");
    for (auto [word, bits] : {std::pair{9, 1u << 13}, {11, 2u}, {15, 4u}, {10, 1u << 25}, {11, 1u << 24}}) {
        auto bad = p; bad[word] ^= bits;
        check(gpu::AnalyzeVertexPosition(bad).instruction < 0, "reject changed constant, relative addressing, output selection, negation or extra write");
    }
    auto bad = p; bad[7] &= ~(1u << 12);
    check(gpu::AnalyzeVertexPosition(bad).instruction < 0, "reject position with unwritten W");
    bad = p; bad[3] |= 1;
    check(gpu::AnalyzeVertexPosition(bad).instruction < 0, "stop analysis at first FINAL");
    auto projected = p;
    projected.erase(projected.begin()+4,projected.begin()+8);
    for (int lane=3;lane>=0;--lane) {
        uint32_t dp4[4]{};
        dp4[1] = (7u<<21) | (uint32_t(96+lane)<<13);
        source(dp4,0,2,0,0x1b); source(dp4,1,3,0,0x1b);
        dp4[3] = ((8u>>lane)<<12) | (1u<<11);
        projected.insert(projected.begin()+4,dp4,dp4+4);
    }
    check(gpu::AnalyzeVertexPosition(projected).matrixConstant == 96, "four DP4 rows identify the position matrix");
    auto aliased=projected;
    for (int lane=0;lane<4;++lane) {
        auto& word=aliased[7+4*lane];
        word=(2u<<20) | ((8u>>lane)<<24);
    }
    uint32_t move[4]{};
    move[1]=1u<<25; source(move,2,1,2,0x1b);
    move[3] |= (15u<<12) | (1u<<11) | (1u<<2);
    aliased.insert(aliased.begin()+20,move,move+4);
    check(gpu::AnalyzeVertexPosition(aliased).matrixConstant == 96, "ILU MOV carries a temporary's camera provenance to oPos");
    std::vector<uint32_t> mapping(20);
    auto* op=mapping.data();
    op[1]=2u<<25; source(op,2,1,2,0xff); op[3] |= (1u<<20) | (15u<<16);
    op+=4; op[1]=2u<<21; source(op,0,1,2,0x1b); source(op,1,1,1,0x1b); op[3] |= (3u<<20) | (15u<<24);
    op+=4; op[1]=(3u<<21) | (120u<<13); source(op,0,3,0,0x1b); source(op,2,1,3,0x1b); op[3] |= (4u<<20) | (15u<<24);
    op+=4; op[1]=(2u<<21) | (121u<<13); source(op,0,1,4,0x1b); source(op,1,3,0,0x1b);
    op[3] |= (5u<<20) | (15u<<24) | (15u<<12) | (1u<<11) | (10u<<3);
    op+=4; op[1]=1u<<21; source(op,0,1,5,0x1b); op[3] |= (15u<<12) | (1u<<11) | (11u<<3);
    aliased.insert(aliased.begin()+24,mapping.begin(),mapping.end());
    const auto mapped=gpu::AnalyzeVertexPosition(aliased);
    check(mapped.matrixConstant==96 && mapped.screenOutputs==6 && mapped.screenOffsetConstant==120 && mapped.screenScaleConstant==121,
          "screen coordinate provenance follows the independent reciprocal, ADD and MUL into T1 and T2");
    auto lanes=aliased;
    lanes[27]=(lanes[27]&~(15u<<16)) | (8u<<16);
    lanes[30] &= ~(255u<<17);
    lanes[47]=(lanes[47]&~(15u<<16)) | (4u<<16);
    lanes[50] |= 0x55u<<17;
    check(gpu::AnalyzeVertexPosition(lanes).screenOutputs==6,
          "screen RCP in R1.x survives the viewport RCC in R1.y");
    aliased[34] ^= 1u<<1; // Negate ADD's C operand: this is no longer the pure screen mapping.
    check(gpu::AnalyzeVertexPosition(aliased).screenOutputs==0, "a displaced screen expression isn't treated as pure projection");
    uint32_t overwrite[4]{};
    overwrite[1] = 1u<<21; source(overwrite,0,2,0,0x1b);
    overwrite[3] = (12u<<20) | (8u<<24);
    projected.insert(projected.begin()+20,overwrite,overwrite+4);
    check(gpu::AnalyzeVertexPosition(projected).matrixConstant < 0, "a temporary alias write invalidates the position matrix");
    gpu::PixelKey pixel;
    pixel.programmable=1; pixel.tex_modes=1u | (6u<<5);
    pixel.tex[0].kind=pixel.tex[1].kind=gpu::kTex2D;
    auto screen=gpu::PixelEyeHlsl(pixel,2);
    check(screen.find("tc1.xy = i.pos.xy / eyeRaster.xy; tc1.w = 1;")!=std::string::npos &&
          screen.find("tc0.xy = i.pos.xy")==std::string::npos, "only the proven scene input gets pixel coordinates");
    check(screen.find("tc1.xy + float2(dot(bumpmat[1].xz")!=std::string::npos, "screen replacement keeps the bump displacement");
    pixel.tex[1].rect=1;
    check(gpu::PixelEyeHlsl(pixel,2).find("eyeRaster.xy * texsize[1].xy")!=std::string::npos, "rect inputs keep guest texel units");
    ngb::vr::NativeCamera native;
    native.view = {1,0,0,0, 0,1,0,0, 0,0,1,0, -3,2,7,1};
    native.projection = {1.2f,0,0,0, 0,1.8f,0,0, 0,0,1.001f,1, 0,0,-0.1f,0};
    std::array<float,16> correction;
    check(ngb::vr::makeClipCorrection(native,native,correction), "identity correction accepts native perspective");
    for (int i=0;i<16;++i) check(correction[i] == (i%5 == 0 ? 1.f : 0.f), "identity correction is exact");
    ngb::vr::Pose origin;
    for (int frame=0;frame<100;++frame) {
        ngb::vr::View view;
        view.pose.positionMeters = {frame%2 ? 0.032f : -0.032f,0.01f,0.02f};
        view.pose.orientation = {0, float(std::sin(frame*0.005)),0,float(std::cos(frame*0.005))};
        view.fov = {-0.9f+float(frame%2)*0.0002f,0.8f,0.85f,-0.8f};
        ngb::vr::NativeCamera camera;
        check(ngb::vr::makeNativeEye(native,origin,view,1,camera), "varying FOV eye camera");
        check(ngb::vr::makeClipCorrection(native,camera,correction), "varying FOV clip correction");
        for (float z : {-7.1f,-7.f,-6.99f,-6.9f,0.f,100.f}) {
            const std::array<float,4> point{3.1f,-1.9f,z,1};
            const auto got = transform(transform(transform(point,native.view),native.projection),correction);
            const auto want = transform(transform(point,camera.view),camera.projection);
            for (int k=0;k<4;++k) check(std::abs(got[k]-want[k]) < 0.0001f, "camera correction matches direct geometry across near and eye planes");
        }
    }
    native.projection.fill(0);
    check(!ngb::vr::makeClipCorrection(native,native,correction), "singular camera rejected");
    return failures ? 1 : 0;
}
