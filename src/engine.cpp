#include "engine.h"
#include "font.h"
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace engine {

// ---------------------------------------------------------------- shaders
// Every shape is one instanced quad; the fragment shader computes its exact pixel coverage (anti-aliasing),
// so a whole frame is drawn with one draw call. Pixel (i, j) covers [i, i+1] x [j, j+1], like Processing/Java2D.
static const char* VS = R"(#version 330 core
layout(location=0) in vec4 iBox;  layout(location=1) in vec4 iCol; layout(location=2) in vec4 iA;
layout(location=3) in vec4 iB;    layout(location=4) in vec4 iC;   layout(location=5) in vec4 iClip;
uniform vec2 uSize;
out vec2 vP; flat out vec4 vCol, vA, vB, vC, vClip;
void main() {
  vec2 c = vec2((gl_VertexID & 1) != 0 ? iBox.z : iBox.x, (gl_VertexID & 2) != 0 ? iBox.w : iBox.y);
  vP = c; vCol = iCol; vA = iA; vB = iB; vC = iC; vClip = iClip;
  gl_Position = vec4(c.x / uSize.x * 2.0 - 1.0, 1.0 - c.y / uSize.y * 2.0, 0.0, 1.0);
})";

static const char* FS = R"(#version 330 core
in vec2 vP; flat in vec4 vCol, vA, vB, vC, vClip;
uniform sampler2DArray uAtlas;
out vec4 oColor;
float boxCov(vec2 p, vec4 r) { vec2 lo = max(p - 0.5, r.xy), hi = min(p + 0.5, r.zw); vec2 d = clamp(hi - lo, 0.0, 1.0); return d.x * d.y; }
// signed distance to a rounded corner whose curve is Processing's quadratic (control point at the corner):
// local q = distance from the corner along both edges (0..r); the curve is sqrt(qx/r) + sqrt(qy/r) = 1
float cornerSd(vec2 q, float r) {
  // nearest point on B(t) = (r t^2, r (1-t)^2) by a few Newton steps
  float t = clamp(sqrt(max(q.x, 0.0) / r) / (sqrt(max(q.x, 0.0) / r) + sqrt(max(q.y, 0.0) / r) + 1e-6), 0.0, 1.0);
  for (int i = 0; i < 6; i++) {
    vec2 b = vec2(r * t * t, r * (1.0 - t) * (1.0 - t)), d1 = vec2(2.0 * r * t, -2.0 * r * (1.0 - t)), d2 = vec2(2.0 * r, 2.0 * r);
    vec2 e = b - q;
    float f = dot(e, d1), fp = dot(d1, d1) + dot(e, d2);
    t = clamp(t - f / fp, 0.0, 1.0);
  }
  float dist = length(vec2(r * t * t, r * (1.0 - t) * (1.0 - t)) - q);
  bool inside = sqrt(max(q.x, 0.0) / r) + sqrt(max(q.y, 0.0) / r) > 1.0;
  return inside ? -dist : dist;
}
float roundRectCov(vec2 p, vec4 r, vec4 rad) {
  float cov = boxCov(p, r);
  if (cov <= 0.0) return 0.0;
  // tl, tr, br, bl
  vec2 corner[4] = vec2[4](r.xy, vec2(r.z, r.y), r.zw, vec2(r.x, r.w));
  vec2 dir[4] = vec2[4](vec2(1, 1), vec2(-1, 1), vec2(-1, -1), vec2(1, -1));
  for (int k = 0; k < 4; k++) {
    float rr = rad[k];
    if (rr <= 0.0) continue;
    vec2 q = (p - corner[k]) * dir[k];
    if (q.x < rr + 0.5 && q.y < rr + 0.5) {
      float sd = cornerSd(q, rr);
      cov = min(cov, clamp(0.5 - sd, 0.0, 1.0));
    }
  }
  return cov;
}
float segDist(vec2 p, vec2 a, vec2 b) { vec2 pa = p - a, ba = b - a; float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-9), 0.0, 1.0); return length(pa - ba * h); }
float edgeSd(vec2 p, vec2 a, vec2 b) { vec2 e = b - a; vec2 n = normalize(vec2(e.y, -e.x)); return dot(p - a, n); }
uniform vec2 uSize2;
uniform sampler2D uCanvas;
void main() {
  vec2 p = vec2(gl_FragCoord.x, uSize2.y - gl_FragCoord.y);
  if (vClip.z > vClip.x && (p.x < vClip.x || p.x > vClip.z || p.y < vClip.y || p.y > vClip.w)) discard;
  int type = int(vC.x + 0.5);
  float cov = 0.0; vec4 col = vCol;
  if (type == 0) cov = roundRectCov(p, vA, vB);                                       // filled (rounded) rect
  else if (type == 1) {                                                                // stroked (rounded) rect
    float hw = vC.y;
    cov = clamp(roundRectCov(p, vA + vec4(-hw, -hw, hw, hw), vB + hw * step(0.001, vB)) - roundRectCov(p, vA + vec4(hw, hw, -hw, -hw), max(vB - hw, 0.0)), 0.0, 1.0);
  } else if (type == 2 || type == 3) {                                                // ellipse fill / stroke
    vec2 c = vA.xy, rr = vA.zw;
    vec2 q = (p - c) / rr; float k = length(q);
    float g = length(q / rr);
    float sd = (k - 1.0) / max(g, 1e-6);
    cov = type == 2 ? clamp(0.5 - sd, 0.0, 1.0) : clamp(0.5 - (abs(sd) - vC.y), 0.0, 1.0);
  } else if (type == 4) {                                                              // line, round caps
    cov = clamp(0.5 - (segDist(p, vA.xy, vA.zw) - vC.y), 0.0, 1.0);
  } else if (type == 5) {                                                              // texture: image or glyph, 1:1 at whole pixels
    ivec2 t = ivec2(floor((p - vA.xy) / max(vC.w, 1.0))) + ivec2(vB.xy);
    col *= texelFetch(uAtlas, ivec3(t, int(vB.z)), 0); cov = 1.0;
  } else if (type == 6) {                                                              // the sketch canvas, scaled (preview)
    vec2 uv = (p - vA.xy) / (vA.zw - vA.xy);
    col *= vec4(texture(uCanvas, vec2(uv.x, 1.0 - uv.y)).rgb, 1.0); cov = 1.0;
  } else {                                                                             // triangle (vA.xy, vA.zw, vB.xy), clockwise or not
    float s1 = edgeSd(p, vA.xy, vA.zw), s2 = edgeSd(p, vA.zw, vB.xy), s3 = edgeSd(p, vB.xy, vA.xy);
    float m = vC.z > 0.0 ? max(max(-s1, -s2), -s3) : max(max(s1, s2), s3);
    cov = clamp(0.5 - m, 0.0, 1.0);
  }
  float a = col.a * cov;
  if (a <= 0.0) discard;
  oColor = vec4(col.rgb, a);
}
)";

// ---------------------------------------------------------------- state
struct Instance { float box[4], col[4], a[4], b[4], c[4], clip[4]; };

struct Slot { int layer = -1, x = 0, y = 0, w = 0, h = 0; };

struct ImageData { int w = 0, h = 0; std::vector<uint8_t> rgba; Slot slot; int scale = 1; };   // scale: pixels per sketch unit (pixelDensity)

struct FontData { Font font; };

struct GlyphKey {
  int font, glyph; uint32_t sizeBits; int phase;
  bool operator==(const GlyphKey& o) const { return font == o.font && glyph == o.glyph && sizeBits == o.sizeBits && phase == o.phase; }
};
struct GlyphKeyHash { size_t operator()(const GlyphKey& k) const { return ((size_t) k.font * 1000003u) ^ ((size_t) k.glyph * 7919u) ^ ((size_t) k.sizeBits * 31u) ^ (size_t) k.phase; } };
struct GlyphSlot { Slot slot; int ox = 0, oy = 0; bool blank = false; };

static const int ATLAS = 2048, ATLAS_LAYERS = 16, PHASES = 4;   // glyph positions are quantised to 1/4 px

static SbApi s_api;
static std::string s_sketchPath, s_errors, s_textBuf;
static void (*s_logCb)(const char*) = nullptr;
static int s_w = 1920, s_h = 1080, s_len = 600, s_frame = 0;   // s_w, s_h: canvas size in pixels
// pixelDensity: the sketch works in s_lw x s_lh units, the canvas has s_density pixels per unit.
// s_k is the scale for the current draw target (s_density on the canvas, 1 on the app window).
static int s_lw = 1920, s_lh = 1080, s_density = 1; static float s_k = 1;
static GLuint s_tfbo = 0; static int s_tw = 1920, s_th = 1080;   // current draw target (canvas or window)
static float s_fps = 60;
static LARGE_INTEGER s_t0, s_freq;

static GLuint s_prog = 0, s_vao = 0, s_vbo = 0, s_atlas = 0, s_fbo = 0, s_canvas = 0;
static GLint s_uSize = -1, s_uSize2 = -1, s_uAtlas = -1, s_uCanvas = -1;
static size_t s_vboCap = 0;
static std::vector<Instance> s_inst;

struct Shelf { int x = 0, y = 0, rowH = 0; };
static std::vector<Shelf> s_shelves;   // one per atlas layer
static int s_atlasLayersUsed = 0;

static std::vector<std::unique_ptr<ImageData>> s_images;
static std::vector<std::unique_ptr<FontData>> s_fonts;
static std::unordered_map<std::string, int> s_fontByPath;
static std::unordered_map<GlyphKey, GlyphSlot, GlyphKeyHash> s_glyphs;

struct Style {
  color fill = 0xFFFFFFFF, stroke = 0xFF000000, tint = 0xFFFFFFFF;
  bool hasFill = true, hasStroke = false, hasTint = false;
  float strokeW = 1; int rectMode = CORNER, imageMode = CORNER;
  int font = -1; float textSize = 12; int alignH = LEFT, alignV = BASELINE;
  float clip[4] = {0, 0, 0, 0};
};
static Style s_st;
static size_t s_hostImages = 0, s_hostFonts = 0;
static size_t s_hostImagesCount() { return s_hostImages; }

void log(const std::string& s) { if (s_logCb) s_logCb(s.c_str()); else fprintf(stderr, "%s\n", s.c_str()); }
void setLogCallback(void (*cb)(const char*)) { s_logCb = cb; }
static void error(const std::string& s) { s_errors += s + "\n"; log(s); }
std::string takeErrors() { std::string e; e.swap(s_errors); return e; }

// ---------------------------------------------------------------- atlas
static bool atlasAlloc(int w, int h, Slot& out) {
  if (w > ATLAS || h > ATLAS) return false;
  for (int L = 0; L < ATLAS_LAYERS; L++) {
    if (L >= (int) s_shelves.size()) s_shelves.emplace_back();
    Shelf& s = s_shelves[L];
    if (s.x + w + 1 > ATLAS) { s.x = 0; s.y += s.rowH + 1; s.rowH = 0; }
    if (s.y + h + 1 > ATLAS) continue;
    out.layer = L; out.x = s.x; out.y = s.y; out.w = w; out.h = h;
    s.x += w + 1; s.rowH = std::max(s.rowH, h);
    s_atlasLayersUsed = std::max(s_atlasLayersUsed, L + 1);
    return true;
  }
  return false;
}

static void atlasUpload(const Slot& s, const uint8_t* rgba) {
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_atlas);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, s.x, s.y, s.layer, s.w, s.h, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

static void atlasReset() {
  s_shelves.clear(); s_atlasLayersUsed = 0; s_glyphs.clear();
  for (auto& im : s_images) if (im) im->slot = Slot();
}

// ---------------------------------------------------------------- instances
static inline void unpack(color c, float* out) {
  out[0] = ((c >> 16) & 255) / 255.f; out[1] = ((c >> 8) & 255) / 255.f; out[2] = (c & 255) / 255.f; out[3] = (c >> 24) / 255.f;
}

static Instance& push(float x0, float y0, float x1, float y1, color c, float type) {
  s_inst.emplace_back();
  Instance& in = s_inst.back();
  memset(&in, 0, sizeof(in));
  in.box[0] = std::floor(x0) - 1; in.box[1] = std::floor(y0) - 1; in.box[2] = std::ceil(x1) + 1; in.box[3] = std::ceil(y1) + 1;
  if (s_st.clip[2] > s_st.clip[0]) {
    in.box[0] = std::max(in.box[0], std::floor(s_st.clip[0])); in.box[1] = std::max(in.box[1], std::floor(s_st.clip[1]));
    in.box[2] = std::min(in.box[2], std::ceil(s_st.clip[2])); in.box[3] = std::min(in.box[3], std::ceil(s_st.clip[3]));
  }
  unpack(c, in.col);
  in.c[0] = type;
  memcpy(in.clip, s_st.clip, sizeof(in.clip));
  return in;
}

static void flush() {
  if (s_inst.empty()) return;
  glBindFramebuffer(GL_FRAMEBUFFER, s_tfbo);
  glViewport(0, 0, s_tw, s_th);
  glUseProgram(s_prog);
  glUniform2f(s_uSize, (float) s_tw, (float) s_th);
  glUniform2f(s_uSize2, (float) s_tw, (float) s_th);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, s_canvas);
  glUniform1i(s_uCanvas, 1);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_atlas);
  glUniform1i(s_uAtlas, 0);
  glBindVertexArray(s_vao);
  glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
  size_t bytes = s_inst.size() * sizeof(Instance);
  if (bytes > s_vboCap) { s_vboCap = bytes * 2; glBufferData(GL_ARRAY_BUFFER, s_vboCap, nullptr, GL_STREAM_DRAW); }
  else glBufferData(GL_ARRAY_BUFFER, s_vboCap, nullptr, GL_STREAM_DRAW);   // orphan
  glBufferSubData(GL_ARRAY_BUFFER, 0, bytes, s_inst.data());
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, (GLsizei) s_inst.size());
  s_inst.clear();
}

// ---------------------------------------------------------------- images
static std::wstring widen(const std::string& s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(n ? n - 1 : 0, L'\0');
  if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
  return w;
}

static std::string narrow(const wchar_t* w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(n ? n - 1 : 0, '\0');
  if (n) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
  return s;
}

static std::string resolve(const std::string& p) {
  if (p.size() > 1 && (p[1] == ':' || p[0] == '\\' || p[0] == '/')) return p;
  std::string d = s_sketchPath + "data/" + p;   // like Processing: the sketch's data folder first
  if (GetFileAttributesW(widen(d).c_str()) != INVALID_FILE_ATTRIBUTES) return d;
  return s_sketchPath + p;
}

static IWICImagingFactory* wic() {
  static IWICImagingFactory* f = nullptr;
  if (!f) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
  }
  return f;
}

static bool decodeWith(IWICImagingFactory* f, const std::string& path, ImageData& out);
static bool decodeImage(const std::string& path, ImageData& out) { return decodeWith(wic(), path, out); }
static bool decodeWith(IWICImagingFactory* f, const std::string& path, ImageData& out) {
  if (!f) return false;
  IWICBitmapDecoder* dec = nullptr; IWICBitmapFrameDecode* fr = nullptr; IWICFormatConverter* conv = nullptr;
  bool ok = false;
  if (SUCCEEDED(f->CreateDecoderFromFilename(widen(path).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
      SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
      SUCCEEDED(conv->Initialize(fr, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
    UINT w = 0, h = 0; conv->GetSize(&w, &h);
    out.w = (int) w; out.h = (int) h; out.rgba.resize((size_t) w * h * 4);
    ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT) out.rgba.size(), out.rgba.data()));
  }
  if (conv) conv->Release(); if (fr) fr->Release(); if (dec) dec->Release();
  return ok;
}

static PImage registerImage(std::unique_ptr<ImageData> d) {
  PImage p; p.width = d->w / d->scale; p.height = d->h / d->scale; p.id = (int) s_images.size();   // sketch units
  s_images.push_back(std::move(d));
  return p;
}

// bilinear scale with pixel-centre sampling (Java2D's VALUE_INTERPOLATION_BILINEAR), edge-clamped, straight alpha
static void scaleBilinear(const ImageData& src, ImageData& dst, int w, int h) {
  dst.w = w; dst.h = h; dst.rgba.assign((size_t) w * h * 4, 0);
  float sx = (float) src.w / w, sy = (float) src.h / h;
  for (int y = 0; y < h; y++) {
    float fy = (y + 0.5f) * sy - 0.5f; int y0 = (int) std::floor(fy); float ty = fy - y0;
    int ya = std::clamp(y0, 0, src.h - 1), yb = std::clamp(y0 + 1, 0, src.h - 1);
    for (int x = 0; x < w; x++) {
      float fx = (x + 0.5f) * sx - 0.5f; int x0 = (int) std::floor(fx); float tx = fx - x0;
      int xa = std::clamp(x0, 0, src.w - 1), xb = std::clamp(x0 + 1, 0, src.w - 1);
      const uint8_t *p00 = &src.rgba[((size_t) ya * src.w + xa) * 4], *p10 = &src.rgba[((size_t) ya * src.w + xb) * 4];
      const uint8_t *p01 = &src.rgba[((size_t) yb * src.w + xa) * 4], *p11 = &src.rgba[((size_t) yb * src.w + xb) * 4];
      uint8_t* o = &dst.rgba[((size_t) y * w + x) * 4];
      for (int k = 0; k < 4; k++) {
        float v = (p00[k] * (1 - tx) + p10[k] * tx) * (1 - ty) + (p01[k] * (1 - tx) + p11[k] * tx) * ty;
        o[k] = (uint8_t) std::min(255.f, v + 0.5f);
      }
    }
  }
}

// Processing's PImage.resize(): when shrinking, halve repeatedly (smooth), then the last step to the exact size
static void resizeLikeProcessing(const ImageData& src, ImageData& out, int w, int h) {
  ImageData cur = src;
  int cw = cur.w, ch = cur.h;
  while (cw != w || ch != h) {
    int nw = cw > w ? std::max(cw / 2, w) : w, nh = ch > h ? std::max(ch / 2, h) : h;
    ImageData next; scaleBilinear(cur, next, nw, nh);
    cur.w = next.w; cur.h = next.h; cur.rgba.swap(next.rgba); cw = nw; ch = nh;
  }
  out.w = cur.w; out.h = cur.h; out.rgba.swap(cur.rgba);
}

// ---------------------------------------------------------------- fonts / text
static std::string systemFontFile(const std::string& name) {
  HKEY k;
  std::wstring found, want = widen(name);   // wide strings: font names and file names can be Japanese, Korean, ...
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &k) == ERROR_SUCCESS) {
    wchar_t valName[512], data[512];
    for (DWORD i = 0;; i++) {
      DWORD vn = 512, dn = sizeof(data), type = 0;
      if (RegEnumValueW(k, i, valName, &vn, nullptr, &type, (LPBYTE) data, &dn) != ERROR_SUCCESS) break;
      std::wstring v(valName);
      // "Nirmala UI (TrueType)" or "Nirmala UI & Nirmala UI Semilight (TrueType)"
      std::wstring first = v.substr(0, v.find(L" (")); first = first.substr(0, first.find(L" & "));
      if (_wcsicmp(first.c_str(), want.c_str()) == 0) { found = std::wstring(data, wcsnlen(data, dn / sizeof(wchar_t))); break; }
    }
    RegCloseKey(k);
  }
  if (found.empty()) return "";
  if (found.find(L':') == std::wstring::npos) {
    wchar_t win[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH);
    found = std::wstring(win) + L"\\Fonts\\" + found;
  }
  return narrow(found.c_str());
}

static Font* fontOf(int id) { return (id >= 0 && id < (int) s_fonts.size()) ? &s_fonts[id]->font : nullptr; }

// UTF-8 -> code points
static void decodeUtf8(const char* s, std::vector<uint32_t>& out) {
  out.clear();
  const unsigned char* p = (const unsigned char*) s;
  while (*p) {
    uint32_t c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = (c & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = (c & 31) << 6 | (p[0] & 63); p += 1; }
    out.push_back(c);
  }
}

// The app's own text (code, console, names) borrows characters its fonts lack from fonts that come with Windows.
// Only between saveStyle() and restoreStyle(): text drawn by a sketch uses the sketch's font and nothing else.
static bool s_drawingUi = false;
static const std::vector<std::unique_ptr<Font>>& uiFallbacks() {
  static std::vector<std::unique_ptr<Font>> fonts;
  static bool tried = false;
  if (tried) return fonts;
  tried = true;   // loaded on first use: most sketches never need them
  std::vector<const char*> names = { "Yu Gothic Medium", "Microsoft YaHei", "Microsoft JhengHei", "Malgun Gothic", "MS Gothic", "Segoe UI Symbol" };
  // the same character is drawn differently per language, so the user's own language goes first
  LANGID lang = GetUserDefaultUILanguage();
  int own = PRIMARYLANGID(lang) == LANG_KOREAN ? 3 : PRIMARYLANGID(lang) != LANG_CHINESE ? 0 :
            SUBLANGID(lang) == SUBLANG_CHINESE_SIMPLIFIED || SUBLANGID(lang) == SUBLANG_CHINESE_SINGAPORE ? 1 : 2;
  std::rotate(names.begin(), names.begin() + own, names.begin() + own + 1);
  for (const char* n : names) {
    std::string file = systemFontFile(n);
    auto f = std::make_unique<Font>();
    if (!file.empty() && f->load(file)) fonts.push_back(std::move(f));
  }
  return fonts;
}

struct Glyph { int fontId; Font* font; int index; };
static Glyph findGlyph(int fontId, Font* f, uint32_t c, bool ui) {
  int g = f->glyphIndex(c);
  if (g || !ui || c < 0x80) return { fontId, f, g };
  const auto& more = uiFallbacks();
  for (size_t i = 0; i < more.size(); i++) if (int m = more[i]->glyphIndex(c)) return { -2 - (int) i, more[i].get(), m };   // ids below -1 never clash with s_fonts
  return { fontId, f, g };
}

static float measure(Font* f, const std::vector<uint32_t>& cps, float size) {
  double w = 0;
  for (uint32_t c : cps) { Glyph g = findGlyph(s_st.font, f, c, s_drawingUi); w += g.font->advance(g.index, size); }
  return (float) w;
}

int uiCells(PFont mono, uint32_t cp) {
  Font* f = cp < 0x80 ? nullptr : fontOf(mono.id); if (!f) return 1;
  static std::unordered_map<uint64_t, int> known;
  auto at = known.emplace((uint64_t) mono.id << 32 | cp, 1);
  if (at.second) {
    Glyph g = findGlyph(mono.id, f, cp, true);
    if (g.font->advance(g.index, 100) > f->advance(f->glyphIndex('M'), 100) * 1.25f) at.first->second = 2;
  }
  return at.first->second;
}

static const GlyphSlot& glyphSlot(int fontId, Font* f, int glyph, float size, int px, int py) {
  uint32_t bits; memcpy(&bits, &size, 4);
  GlyphKey key{fontId, glyph, bits, px * PHASES + py};
  auto it = s_glyphs.find(key);
  if (it != s_glyphs.end()) return it->second;
  GlyphSlot gs;
  GlyphBitmap bm = f->raster(glyph, size, (float) px / PHASES, (float) py / PHASES);
  if (bm.w <= 0) gs.blank = true;
  else {
    std::vector<uint8_t> rgba((size_t) bm.w * bm.h * 4);
    for (size_t i = 0; i < bm.alpha.size(); i++) { rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255; rgba[i * 4 + 3] = bm.alpha[i]; }
    if (!atlasAlloc(bm.w, bm.h, gs.slot)) { flush(); atlasReset(); atlasAlloc(bm.w, bm.h, gs.slot); }
    atlasUpload(gs.slot, rgba.data());
    gs.ox = bm.x; gs.oy = bm.y;
  }
  return s_glyphs.emplace(key, gs).first->second;
}

// ---------------------------------------------------------------- API implementation
static void allocCanvas() {
  int w = s_lw * s_density, h = s_lh * s_density;
  if (w == s_w && h == s_h && s_canvas) return;
  flush();
  s_w = w; s_h = h;
  glBindTexture(GL_TEXTURE_2D, s_canvas);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
  if (s_tfbo == s_fbo) { s_tw = w; s_th = h; s_k = (float) s_density; }
}
static void a_size(int w, int h) { s_lw = std::max(1, w); s_lh = std::max(1, h); allocCanvas(); }
// Processing's pixelDensity(): keep the sketch's units, render with d pixels per unit (2 turns 1920x1080 into 3840x2160)
static void a_pixelDensity(int d) { s_density = std::max(1, std::min(d, 4)); allocCanvas(); }
static int a_getPixelDensity() { return s_density; }
static void a_setLength(int n) { s_len = std::max(1, n); }
static void a_setFrameRate(float f) { s_fps = f > 0 ? f : 60; }
static int a_frame() { return s_frame; }
static int a_width() { return (int) std::lround(s_tw / s_k); }
static int a_height() { return (int) std::lround(s_th / s_k); }
static double a_millis() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (t.QuadPart - s_t0.QuadPart) * 1000.0 / s_freq.QuadPart; }
static void a_background(color c) {
  s_inst.clear();
  glBindFramebuffer(GL_FRAMEBUFFER, s_tfbo);
  glViewport(0, 0, s_tw, s_th);
  glClearColor(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, 1.f);
  glClear(GL_COLOR_BUFFER_BIT);
}
static void a_fill(color c) { s_st.fill = c; s_st.hasFill = true; }
static void a_noFill() { s_st.hasFill = false; }
static void a_stroke(color c) { s_st.stroke = c; s_st.hasStroke = true; }
static void a_noStroke() { s_st.hasStroke = false; }
static void a_strokeWeight(float w) { s_st.strokeW = w; }
static void a_rectMode(int m) { s_st.rectMode = m; }
static void a_imageMode(int m) { s_st.imageMode = m; }
static void a_rect(float x, float y, float w, float h, float tl, float tr, float br, float bl) {
  const float k = s_k; x *= k; y *= k; w *= k; h *= k; tl *= k; tr *= k; br *= k; bl *= k;
  if (s_st.rectMode == CENTER) { x -= w / 2; y -= h / 2; }
  if (w < 0) { x += w; w = -w; }
  if (h < 0) { y += h; h = -h; }
  // Processing caps each radius at half the shorter side
  float maxR = std::min(w, h) / 2;
  float r[4] = { std::min(tl, maxR), std::min(tr, maxR), std::min(br, maxR), std::min(bl, maxR) };
  if (s_st.hasFill && (s_st.fill >> 24)) {
    Instance& in = push(x, y, x + w, y + h, s_st.fill, 0);
    in.a[0] = x; in.a[1] = y; in.a[2] = x + w; in.a[3] = y + h;
    memcpy(in.b, r, sizeof(r));
  }
  if (s_st.hasStroke && (s_st.stroke >> 24)) {
    float hw = s_st.strokeW * s_k / 2;
    Instance& in = push(x - hw, y - hw, x + w + hw, y + h + hw, s_st.stroke, 1);
    in.a[0] = x; in.a[1] = y; in.a[2] = x + w; in.a[3] = y + h;
    memcpy(in.b, r, sizeof(r)); in.c[1] = hw;
  }
}
static void a_ellipse(float x, float y, float w, float h) {
  x *= s_k; y *= s_k; w *= s_k; h *= s_k;
  float rx = std::fabs(w) / 2, ry = std::fabs(h) / 2;
  if (s_st.hasFill && (s_st.fill >> 24)) {
    Instance& in = push(x - rx, y - ry, x + rx, y + ry, s_st.fill, 2);
    in.a[0] = x; in.a[1] = y; in.a[2] = rx; in.a[3] = ry;
  }
  if (s_st.hasStroke && (s_st.stroke >> 24)) {
    float hw = s_st.strokeW * s_k / 2;
    Instance& in = push(x - rx - hw, y - ry - hw, x + rx + hw, y + ry + hw, s_st.stroke, 3);
    in.a[0] = x; in.a[1] = y; in.a[2] = rx; in.a[3] = ry; in.c[1] = hw;
  }
}
static void a_line(float x1, float y1, float x2, float y2) {
  x1 *= s_k; y1 *= s_k; x2 *= s_k; y2 *= s_k;
  if (!s_st.hasStroke || !(s_st.stroke >> 24)) return;
  float hw = s_st.strokeW * s_k / 2;
  Instance& in = push(std::min(x1, x2) - hw, std::min(y1, y2) - hw, std::max(x1, x2) + hw, std::max(y1, y2) + hw, s_st.stroke, 4);
  in.a[0] = x1; in.a[1] = y1; in.a[2] = x2; in.a[3] = y2; in.c[1] = hw;
}
static void drawImageAt(ImageData& im, int x, int y, color tint, int mag = 1) {
  if (im.slot.layer < 0) {
    if (!atlasAlloc(im.w, im.h, im.slot)) { flush(); atlasReset(); if (!atlasAlloc(im.w, im.h, im.slot)) { error("image too large for the atlas"); return; } }
    atlasUpload(im.slot, im.rgba.data());
  }
  Instance& in = push((float) x, (float) y, (float) (x + im.w * mag), (float) (y + im.h * mag), tint, 5);
  in.box[0] = (float) x; in.box[1] = (float) y; in.box[2] = (float) (x + im.w * mag); in.box[3] = (float) (y + im.h * mag);
  in.c[3] = (float) mag;
  if (s_st.clip[2] > s_st.clip[0]) {
    in.box[0] = std::max(in.box[0], std::floor(s_st.clip[0])); in.box[1] = std::max(in.box[1], std::floor(s_st.clip[1]));
    in.box[2] = std::min(in.box[2], std::ceil(s_st.clip[2])); in.box[3] = std::min(in.box[3], std::ceil(s_st.clip[3]));
  }
  in.a[0] = (float) x; in.a[1] = (float) y;
  in.b[0] = (float) im.slot.x; in.b[1] = (float) im.slot.y; in.b[2] = (float) im.slot.layer;
}
// JAVA2D placement: centre with width >> 1, then truncate to whole pixels
static void a_image(PImage img, float x, float y) {
  if (img.id < 0 || img.id >= (int) s_images.size() || !s_images[img.id]) return;
  ImageData& im = *s_images[img.id];
  int lw = im.w / im.scale, lh = im.h / im.scale;   // size in sketch units
  if (s_st.imageMode == CENTER) { x -= (float) (lw >> 1); y -= (float) (lh >> 1); }
  // whole sketch units first (Java2D truncation), then to pixels; an image with fewer pixels per unit than the target is enlarged
  int mag = std::max(1, (int) std::lround(s_k) / im.scale);
  drawImageAt(im, (int) std::lround((int) x * s_k), (int) std::lround((int) y * s_k), s_st.hasTint ? s_st.tint : 0xFFFFFFFF, mag);
}
static void a_triangle(float x1, float y1, float x2, float y2, float x3, float y3) {
  x1 *= s_k; y1 *= s_k; x2 *= s_k; y2 *= s_k; x3 *= s_k; y3 *= s_k;
  if (!s_st.hasFill || !(s_st.fill >> 24)) return;
  float cross = (x2 - x1) * (y3 - y1) - (y2 - y1) * (x3 - x1);
  Instance& in = push(std::min({x1, x2, x3}), std::min({y1, y2, y3}), std::max({x1, x2, x3}), std::max({y1, y2, y3}), s_st.fill, 7);
  in.a[0] = x1; in.a[1] = y1; in.a[2] = x2; in.a[3] = y2; in.b[0] = x3; in.b[1] = y3; in.c[2] = cross > 0 ? 0.f : 1.f;
}
static void a_textSize(float sz) { s_st.textSize = sz; }
static void a_tint(color c) { s_st.tint = c; s_st.hasTint = true; }
static void a_noTint() { s_st.hasTint = false; }
static PFont a_loadFont(const char* pathOrName) {
  std::string key = pathOrName;
  auto it = s_fontByPath.find(key);
  if (it != s_fontByPath.end()) { PFont f; f.id = it->second; return f; }
  auto fd = std::make_unique<FontData>();
  std::string file = resolve(key);
  bool ok = fd->font.load(file);
  if (!ok) { std::string sys = systemFontFile(key); if (!sys.empty()) ok = fd->font.load(sys); }
  PFont f;
  if (!ok) { error("could not load font: " + key); return f; }
  f.id = (int) s_fonts.size(); s_fonts.push_back(std::move(fd)); s_fontByPath[key] = f.id;
  return f;
}
static int a_fontHas(PFont f, uint32_t cp) { Font* ft = fontOf(f.id); return ft && ft->hasGlyph(cp) ? 1 : 0; }
static void a_textFont(PFont f, float size) { s_st.font = f.id; s_st.textSize = size; }
static void a_textAlign(int h, int v) { s_st.alignH = h; s_st.alignV = v; }
static std::vector<uint32_t> s_cps;
static float a_textWidth(const char* s) {
  Font* f = fontOf(s_st.font); if (!f) return 0;
  decodeUtf8(s, s_cps); return measure(f, s_cps, s_st.textSize);
}
static float a_textAscent() { Font* f = fontOf(s_st.font); return f ? f->ascentRatio * s_st.textSize : 0; }
static float a_textDescent() { Font* f = fontOf(s_st.font); return f ? f->descentRatio * s_st.textSize : 0; }
static void a_text(const char* s, float x, float y) {
  Font* f = fontOf(s_st.font); if (!f || !(s_st.fill >> 24)) return;
  decodeUtf8(s, s_cps);
  float size = s_st.textSize * s_k; x *= s_k; y *= s_k;
  if (s_st.alignH == CENTER) x -= measure(f, s_cps, size) / 2; else if (s_st.alignH == RIGHT) x -= measure(f, s_cps, size);
  if (s_st.alignV == CENTER) y += f->ascentRatio * size / 2; else if (s_st.alignV == TOP) y += f->ascentRatio * size;
  else if (s_st.alignV == BOTTOM) y -= f->descentRatio * size;
  double pen = 0;
  for (uint32_t c : s_cps) {
    Glyph g = findGlyph(s_st.font, f, c, s_drawingUi);
    float gx = x + (float) pen;
    pen += g.font->advance(g.index, size);
    int ex = (int) std::lround(gx * PHASES), ey = (int) std::lround(y * PHASES);
    int ix = (int) std::floor((double) ex / PHASES), iy = (int) std::floor((double) ey / PHASES);
    const GlyphSlot& gs = glyphSlot(g.fontId, g.font, g.index, size, ex - ix * PHASES, ey - iy * PHASES);
    if (gs.blank) continue;
    int X = ix + gs.ox, Y = iy + gs.oy;
    Instance& in = push((float) X, (float) Y, (float) (X + gs.slot.w), (float) (Y + gs.slot.h), s_st.fill, 5);
    in.box[0] = (float) X; in.box[1] = (float) Y; in.box[2] = (float) (X + gs.slot.w); in.box[3] = (float) (Y + gs.slot.h);
    if (s_st.clip[2] > s_st.clip[0]) {
      in.box[0] = std::max(in.box[0], std::floor(s_st.clip[0])); in.box[1] = std::max(in.box[1], std::floor(s_st.clip[1]));
      in.box[2] = std::min(in.box[2], std::ceil(s_st.clip[2])); in.box[3] = std::min(in.box[3], std::ceil(s_st.clip[3]));
    }
    in.a[0] = (float) X; in.a[1] = (float) Y;
    in.b[0] = (float) gs.slot.x; in.b[1] = (float) gs.slot.y; in.b[2] = (float) gs.slot.layer;
  }
}
static std::unordered_map<std::string, std::unique_ptr<ImageData>> s_preloaded;
static void a_preloadImages(const char* const* paths, int n) {
  std::vector<std::string> full(n);
  for (int i = 0; i < n; i++) full[i] = resolve(paths[i]);
  std::vector<std::unique_ptr<ImageData>> out(n);
  std::atomic<int> next{0};
  int threads = std::max(1u, std::thread::hardware_concurrency());
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; t++) pool.emplace_back([&] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* f = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    for (int i; (i = next++) < n;) { auto d = std::make_unique<ImageData>(); if (decodeWith(f, full[i], *d)) out[i] = std::move(d); }
    if (f) f->Release();
    CoUninitialize();
  });
  for (auto& th : pool) th.join();
  for (int i = 0; i < n; i++) if (out[i]) s_preloaded[full[i]] = std::move(out[i]);
}
static void a_freeImage(PImage img) {
  if (img.id < 0 || img.id >= (int) s_images.size() || img.id < (int) s_hostImagesCount()) return;
  s_images[img.id].reset();
}
static PImage a_loadImage(const char* path) {
  auto pre = s_preloaded.find(resolve(path));
  if (pre != s_preloaded.end()) { auto d = std::move(pre->second); s_preloaded.erase(pre); return registerImage(std::move(d)); }
  auto d = std::make_unique<ImageData>();
  if (!decodeImage(resolve(path), *d)) { error(std::string("could not load image: ") + path); return PImage(); }
  return registerImage(std::move(d));
}
static PImage a_resizeImage(PImage img, int w, int h) {
  if (img.id < 0 || img.id >= (int) s_images.size() || !s_images[img.id] || w <= 0 || h <= 0) return img;
  // under pixelDensity(d) the result keeps w x h sketch units but holds d times the pixels, so it stays sharp
  auto d = std::make_unique<ImageData>();
  resizeLikeProcessing(*s_images[img.id], *d, w * s_density, h * s_density);
  d->scale = s_density;
  return registerImage(std::move(d));
}
// rounded corners: alpha mask = the coverage of a rounded rect with Processing's quadratic corners
static PImage a_roundImage(PImage img, float r) {
  if (img.id < 0 || img.id >= (int) s_images.size() || !s_images[img.id]) return img;
  const ImageData& src = *s_images[img.id];
  auto d = std::make_unique<ImageData>(src); d->slot = Slot();
  int w = src.w, h = src.h;
  r *= src.scale;
  r = std::min(r, std::min(w, h) / 2.0f);
  Raster ras(w, h);
  ras.moveTo(r, 0); ras.lineTo(w - r, 0); ras.quadTo((float) w, 0, (float) w, r);
  ras.lineTo((float) w, h - r); ras.quadTo((float) w, (float) h, w - r, (float) h);
  ras.lineTo(r, (float) h); ras.quadTo(0, (float) h, 0, h - r);
  ras.lineTo(0, r); ras.quadTo(0, 0, r, 0); ras.close();
  std::vector<uint8_t> mask((size_t) w * h); ras.toAlpha(mask.data());
  for (size_t i = 0; i < mask.size(); i++) d->rgba[i * 4 + 3] = (uint8_t) ((d->rgba[i * 4 + 3] * mask[i] + 127) / 255);
  return registerImage(std::move(d));
}
static const char* a_loadText(const char* path, int* len) {
  FILE* f = nullptr; s_textBuf.clear();
  std::string full = resolve(path);
  if (_wfopen_s(&f, widen(full).c_str(), L"rb") != 0 || !f) { error("could not read file: " + full); if (len) *len = 0; return nullptr; }
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  s_textBuf.resize(n); size_t got = fread(&s_textBuf[0], 1, n, f); fclose(f);
  s_textBuf.resize(got);
  if (len) *len = (int) s_textBuf.size();
  return s_textBuf.c_str();
}
static const char* a_sketchPath() { return s_sketchPath.c_str(); }
static void a_println(const char* s) { log(s); }
static void a_clip(float x, float y, float w, float h) {
  if (w <= 0 || h <= 0) { s_st.clip[0] = s_st.clip[1] = s_st.clip[2] = s_st.clip[3] = 0; return; }
  s_st.clip[0] = x * s_k; s_st.clip[1] = y * s_k; s_st.clip[2] = (x + w) * s_k; s_st.clip[3] = (y + h) * s_k;
}

// ---------------------------------------------------------------- setup
static GLuint compile(GLenum type, const std::string& src) {
  GLuint s = glCreateShader(type);
  const char* p = src.c_str(); glShaderSource(s, 1, &p, nullptr); glCompileShader(s);
  GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) { char logb[4096]; glGetShaderInfoLog(s, sizeof(logb), nullptr, logb); error(std::string("shader: ") + logb); }
  return s;
}

bool init() {
  QueryPerformanceFrequency(&s_freq); QueryPerformanceCounter(&s_t0);
  s_prog = glCreateProgram();
  glAttachShader(s_prog, compile(GL_VERTEX_SHADER, VS));
  glAttachShader(s_prog, compile(GL_FRAGMENT_SHADER, FS));
  glLinkProgram(s_prog);
  GLint ok = 0; glGetProgramiv(s_prog, GL_LINK_STATUS, &ok);
  if (!ok) { char logb[4096]; glGetProgramInfoLog(s_prog, sizeof(logb), nullptr, logb); error(std::string("link: ") + logb); return false; }
  s_uSize = glGetUniformLocation(s_prog, "uSize"); s_uSize2 = glGetUniformLocation(s_prog, "uSize2"); s_uAtlas = glGetUniformLocation(s_prog, "uAtlas"); s_uCanvas = glGetUniformLocation(s_prog, "uCanvas");
  glGenVertexArrays(1, &s_vao); glBindVertexArray(s_vao);
  glGenBuffers(1, &s_vbo); glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
  s_vboCap = sizeof(Instance) * 65536; glBufferData(GL_ARRAY_BUFFER, s_vboCap, nullptr, GL_STREAM_DRAW);
  for (int i = 0; i < 6; i++) {
    glEnableVertexAttribArray(i);
    glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(Instance), (void*) (sizeof(float) * 4 * i));
    glVertexAttribDivisor(i, 1);
  }
  glGenTextures(1, &s_atlas);
  glBindTexture(GL_TEXTURE_2D_ARRAY, s_atlas);
  glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, ATLAS, ATLAS, ATLAS_LAYERS, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glGenTextures(1, &s_canvas);
  glBindTexture(GL_TEXTURE_2D, s_canvas);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s_w, s_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &s_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s_canvas, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { error("canvas framebuffer incomplete"); return false; }
  s_tfbo = s_fbo; s_tw = s_w; s_th = s_h;

  SbApi& a = s_api;
  a.version = SB_API_VERSION;
  a.size = a_size; a.setLength = a_setLength; a.setFrameRate = a_setFrameRate; a.frame = a_frame; a.width = a_width; a.height = a_height;
  a.millis = a_millis; a.background = a_background; a.fill = a_fill; a.noFill = a_noFill; a.stroke = a_stroke; a.noStroke = a_noStroke;
  a.strokeWeight = a_strokeWeight; a.rectMode = a_rectMode; a.imageMode = a_imageMode; a.rect = a_rect; a.ellipse = a_ellipse; a.line = a_line;
  a.image = a_image; a.tint = a_tint; a.noTint = a_noTint; a.loadFont = a_loadFont; a.fontHas = a_fontHas; a.textFont = a_textFont;
  a.textAlign = a_textAlign; a.text = a_text; a.textWidth = a_textWidth; a.textAscent = a_textAscent; a.textDescent = a_textDescent;
  a.loadImage = a_loadImage; a.resizeImage = a_resizeImage; a.roundImage = a_roundImage; a.loadText = a_loadText;
  a.sketchPath = a_sketchPath; a.println = a_println; a.clip = a_clip; a.triangle = a_triangle; a.textSize = a_textSize; a.freeImage = a_freeImage; a.preloadImages = a_preloadImages;
  a.pixelDensity = a_pixelDensity; a.getPixelDensity = a_getPixelDensity;
  return true;
}

SbApi* api() { return &s_api; }
void setSketchPath(const std::string& dir) { s_sketchPath = dir; }

void markHostResources() { s_hostImages = s_images.size(); s_hostFonts = s_fonts.size(); }
struct SketchState {
  std::vector<std::unique_ptr<ImageData>> images;
  std::vector<std::unique_ptr<FontData>> fonts;
  std::unordered_map<std::string, int> fontByPath;
  std::unordered_map<std::string, std::unique_ptr<ImageData>> preloaded;
  GLuint canvas, fbo;
  int w, h, lw, lh, density, len, frame; float fps;
  Style st;
  std::string path;
};
static void createCanvas() {
  glGenTextures(1, &s_canvas);
  glBindTexture(GL_TEXTURE_2D, s_canvas);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, s_w, s_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
  glGenFramebuffers(1, &s_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, s_fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s_canvas, 0);
}
SketchState* stashSketch() {
  flush();
  atlasReset();   // cached glyphs and image slots are re-uploaded when next drawn
  SketchState* k = new SketchState();
  for (size_t i = s_hostImages; i < s_images.size(); i++) k->images.push_back(std::move(s_images[i]));
  for (size_t i = s_hostFonts; i < s_fonts.size(); i++) k->fonts.push_back(std::move(s_fonts[i]));
  for (auto& kv : s_fontByPath) if (kv.second >= (int) s_hostFonts) k->fontByPath.insert(kv);
  k->preloaded.swap(s_preloaded);
  k->canvas = s_canvas; k->fbo = s_fbo; k->w = s_w; k->h = s_h; k->lw = s_lw; k->lh = s_lh; k->density = s_density;
  k->len = s_len; k->fps = s_fps; k->frame = s_frame; k->st = s_st; k->path = s_sketchPath;
  s_w = s_lw = 1920; s_h = s_lh = 1080;
  createCanvas();
  resetForSketch();
  targetCanvas();
  return k;
}
void restoreSketch(SketchState* k) {
  resetForSketch();
  glDeleteFramebuffers(1, &s_fbo); glDeleteTextures(1, &s_canvas);
  for (auto& p : k->images) s_images.push_back(std::move(p));
  for (auto& p : k->fonts) s_fonts.push_back(std::move(p));
  s_fontByPath.insert(k->fontByPath.begin(), k->fontByPath.end());
  s_preloaded.swap(k->preloaded);
  s_canvas = k->canvas; s_fbo = k->fbo; s_w = k->w; s_h = k->h; s_lw = k->lw; s_lh = k->lh; s_density = k->density;
  s_len = k->len; s_fps = k->fps; s_frame = k->frame; s_st = k->st; s_sketchPath = k->path;
  delete k;
  targetCanvas();
}
void destroySketch(SketchState* k) {
  if (!k) return;
  glDeleteFramebuffers(1, &k->fbo); glDeleteTextures(1, &k->canvas);
  delete k;
}
void resetForSketch() {
  flush();
  s_images.resize(s_hostImages); s_fonts.resize(s_hostFonts); s_preloaded.clear();
  for (auto it = s_fontByPath.begin(); it != s_fontByPath.end();) { if (it->second >= (int) s_hostFonts) it = s_fontByPath.erase(it); else ++it; }
  atlasReset(); s_inst.clear();
  s_st = Style(); s_len = 600; s_fps = 60; s_density = 1;
}
static Style s_saved;
void saveStyle() { s_saved = s_st; s_st = Style(); s_drawingUi = true; }
void restoreStyle() { s_st = s_saved; s_drawingUi = false; }
void targetCanvas() { flush(); s_tfbo = s_fbo; s_tw = s_w; s_th = s_h; s_k = (float) s_density; }
void targetWindow(int w, int h) { flush(); s_tfbo = 0; s_tw = std::max(1, w); s_th = std::max(1, h); s_k = 1; }
void drawCanvas(float x0, float y0, float x1, float y1) {
  Instance& in = push(x0, y0, x1, y1, 0xFFFFFFFF, 6);
  in.box[0] = x0; in.box[1] = y0; in.box[2] = x1; in.box[3] = y1;
  if (s_st.clip[2] > s_st.clip[0]) {   // a zoomed preview is cut off at its view
    in.box[0] = std::max(x0, std::floor(s_st.clip[0])); in.box[1] = std::max(y0, std::floor(s_st.clip[1]));
    in.box[2] = std::min(x1, std::ceil(s_st.clip[2])); in.box[3] = std::min(y1, std::ceil(s_st.clip[3]));
  }
  in.a[0] = x0; in.a[1] = y0; in.a[2] = x1; in.a[3] = y1;
}
void updateCanvasMips() { flush(); glBindTexture(GL_TEXTURE_2D, s_canvas); glGenerateMipmap(GL_TEXTURE_2D); }
void flushNow() { flush(); }

void beginFrame(int frameIndex) {
  s_frame = frameIndex;
  // like Processing, style persists between frames except the clip
  s_st.clip[0] = s_st.clip[1] = s_st.clip[2] = s_st.clip[3] = 0;
}
void endFrame() { flush(); }
int canvasWidth() { return s_w; }
int canvasHeight() { return s_h; }
int length() { return s_len; }
float frameRateValue() { return s_fps; }
GLuint canvasTexture() { return s_canvas; }
GLuint canvasFbo() { return s_fbo; }

}  // namespace engine
