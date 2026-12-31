// 画面の描画とタッチ操作。
// 構成: 上部に横並びのタブ、その下にカード型の内容。
// どの画面も「枠と見出しは常に描き、値が無い所には代わりの文字を入れる」方針で作ってある。
//   読み込み前     → 「読み込み中」
//   取得・検証失敗 → 「データ取得失敗」（幅の狭い欄は「取得失敗」）
#include "ui.h"

#include <M5Unified.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifdef ESP_PLATFORM
#include <lgfx/v1/platforms/esp32p4/Panel_DSI.hpp>
#include <driver/ppa.h>
#include <esp_heap_caps.h>
#endif

#include "config.h"
#include "pl_parse.h"
#include "store.h"

namespace {

using pl::OInt;
using pl::OStr;
using pl::Status;
using Datum = lgfx::textdatum_t;
using Font = const lgfx::IFont*;

// ---- 配置 ----
constexpr int W = 1280, H = 720;
constexpr int TOP = 76;         // 上部タブの高さ
constexpr int MX = 24;          // 左右の余白
constexpr int CY = TOP + 16;    // 内容の上端
constexpr int CW = W - MX * 2;  // 内容の幅
constexpr int CB = H - 16;      // 内容の下端
constexpr int CM = W / 2;

// ---- 色 ----
constexpr uint16_t rgb(int r, int g, int b) { return lgfx::color565(r, g, b); }
uint16_t mix(uint16_t a, uint16_t b, int pct) {  // a に b を pct% 混ぜる
  auto ch = [&](int sh, int mask) {
    int x = (a >> sh) & mask, y = (b >> sh) & mask;
    return ((x * (100 - pct) + y * pct) / 100) & mask;
  };
  return static_cast<uint16_t>((ch(11, 31) << 11) | (ch(5, 63) << 5) | ch(0, 31));
}
const uint16_t C_BAR = rgb(20, 12, 36);
const uint16_t C_CARD = rgb(36, 26, 60);
const uint16_t C_CARD2 = rgb(52, 40, 84);
const uint16_t C_LINE = rgb(74, 60, 110);
const uint16_t C_ACCENT = rgb(0, 230, 130);
const uint16_t C_ACCENT2 = rgb(170, 140, 255);
const uint16_t C_TEXT = rgb(245, 245, 250);
const uint16_t C_DIM = rgb(165, 158, 185);
const uint16_t C_FAIL = rgb(255, 120, 90);
const uint16_t C_WIN = rgb(0, 200, 110);
const uint16_t C_DRAW = rgb(150, 150, 165);
const uint16_t C_LOSS = rgb(235, 70, 80);
const uint16_t C_BLUE = rgb(70, 140, 255);
const uint16_t C_DARK = rgb(12, 9, 22);
const uint16_t C_BADGE = rgb(236, 236, 244);
const uint16_t C_WARN = rgb(255, 200, 70);
// 背景は1色。16ビット色ではなだらかな変化が帯になり、帯ごとに色味（紫と青）がずれて見えるため、やめた
constexpr int kBgTop[3] = {19, 13, 35}, kBgBottom[3] = {19, 13, 35};
uint16_t bgAt(int y) {
  y = std::min(std::max(y, 0), H);
  auto c = [&](int i) { return kBgTop[i] + (kBgBottom[i] - kBgTop[i]) * y / H; };
  return rgb(c(0), c(1), c(2));
}

// ---- 書体 ----（英数字は太字、日本語はゴシック）
const Font J20 = &fonts::lgfxJapanGothicP_20;
const Font J24 = &fonts::lgfxJapanGothicP_24;
const Font J28 = &fonts::lgfxJapanGothicP_28;
const Font J32 = &fonts::lgfxJapanGothicP_32;
const Font J40 = &fonts::lgfxJapanGothicP_40;
const Font B9 = &fonts::FreeSansBold9pt7b;
const Font B12 = &fonts::FreeSansBold12pt7b;
const Font B18 = &fonts::FreeSansBold18pt7b;
const Font B24 = &fonts::FreeSansBold24pt7b;
const Font N56 = &fonts::DejaVu56;
const Font N72 = &fonts::DejaVu72;
const Font kLatin[4] = {B9, B12, B18, B24};
const Font kJp[4] = {J20, J24, J32, J40};

enum Tab { T_HOME, T_TEAM, T_TABLE, T_CAL, T_REPLAY, T_SET, T_N };
const char* const kTabName[T_N] = {"ホーム", "チーム", "順位表", "日程", "リプレイ", "設定"};

// ---- 状態 ----
M5Canvas gCanvas(&M5.Display);
int gPushRot = -1;  // 転送のときだけ使う画面の向き（-1 なら切り替えない）
uint16_t* gFb = nullptr;  // パネルの表示用メモリ（Tab5で、直接書き込めるときだけ）。gFbs[0] と同じ
uint16_t* gFbs[2] = {nullptr, nullptr};
int gFbCount = 0;         // 表示用メモリの枚数。2枚なら、見えていない方に描いてから切り替える（描きかけが見えない）
int gFbVisible = 0;       // いま表示している方
bool gPanelStale = false; // 見えていない方の内容が、1つ前の画面のままになっているか
int gFbStride = 0;        // 1行あたりの画素数
bool gFlip = false;       // 画面を180度回転させているか
int gRot = 3;             // 画面の向き（ライブラリの回転の番号。3 が標準、1 が180度回転）

// これから描き込む先（2枚あれば見えていない方、1枚ならその1枚）
uint16_t* panelBack() { return gFbCount == 2 ? gFbs[1 - gFbVisible] : gFbs[0]; }

// 描き込んだ方を表示に切り替える。パネルの1画面分の表示が終わるのを待って切り替わるので、絵が途中で混ざらない
void panelPresent() {
#ifdef ESP_PLATFORM
  if (gFbCount != 2) return;
  M5.Display.setVisibleBufferIndex(1 - gFbVisible);
  gFbVisible = 1 - gFbVisible;
#endif
}

// 裏の画面（横長）の一部を、パネル（縦長）の表示用メモリへ90度回して写す。
// 汎用の転送は1画素ごとに関数を呼ぶので遅い（全画面で約0.7秒）。ここでは小さな升目に区切って写し、
// 読む側も書く側もメモリの近い場所を続けて触るようにしている。
void blitToPanel(uint16_t* dst, const uint16_t* src, int x, int y, int w, int h) {
  if (!dst || w <= 0 || h <= 0) return;
  constexpr int kTile = 32;
  for (int by = y; by < y + h; by += kTile) {
    const int ye = std::min(by + kTile, y + h);
    for (int bx = x; bx < x + w; bx += kTile) {
      const int xe = std::min(bx + kTile, x + w);
      for (int yy = by; yy < ye; ++yy) {
        const uint16_t* sp = src + yy * W + bx;
        // 画面の (x, y) は、パネルの (y, W-1-x) にあたる。180度回転のときは (H-1-y, x)
        if (!gFlip) {
          uint16_t* dp = dst + (W - 1 - bx) * gFbStride + yy;
          for (int xx = bx; xx < xe; ++xx) {
            *dp = *sp++;
            dp -= gFbStride;
          }
        } else {
          uint16_t* dp = dst + bx * gFbStride + (H - 1 - yy);
          for (int xx = bx; xx < xe; ++xx) {
            *dp = *sp++;
            dp += gFbStride;
          }
        }
      }
    }
  }
}

#ifdef ESP_PLATFORM
ppa_client_handle_t gPpa = nullptr;  // 画像を回転させる専用回路（使えるときだけ）
#endif

// 裏の画面の全体を、専用回路で90度回して表示用メモリへ写す。自前の転送（約74ミリ秒）より速い（約44ミリ秒）。
// 結果が自前の転送と1画素も違わないことは、実機で確かめてある。使えなければ false。
bool ppaBlitFull(uint16_t* dst) {
#ifdef ESP_PLATFORM
  if (!gPpa || !dst) return false;
  ppa_srm_oper_config_t op = {};
  op.in.buffer = gCanvas.getBuffer();
  op.in.pic_w = W;
  op.in.pic_h = H;
  op.in.block_w = W;
  op.in.block_h = H;
  op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.out.buffer = dst;
  op.out.buffer_size = static_cast<uint32_t>(W) * H * 2;
  op.out.pic_w = H;
  op.out.pic_h = W;
  op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
  op.rotation_angle = gFlip ? PPA_SRM_ROTATION_ANGLE_270 : PPA_SRM_ROTATION_ANGLE_90;
  op.scale_x = 1.0f;
  op.scale_y = 1.0f;
  op.mode = PPA_TRANS_MODE_BLOCKING;
  return ppa_do_scale_rotate_mirror(gPpa, &op) == ESP_OK;
#else
  (void)dst;
  return false;
#endif
}

// 表示用メモリの一部を1色で塗る
void fillPanel(uint16_t* dst, int x, int y, int w, int h, uint16_t color) {
  if (!dst) return;
  const int y0 = std::max(0, y), y1 = std::min(H, y + h);
  for (int xx = std::max(0, x); xx < std::min(W, x + w); ++xx) {
    uint16_t* dp = gFlip ? dst + xx * gFbStride + (H - y1) : dst + (W - 1 - xx) * gFbStride + y0;
    for (int yy = y0; yy < y1; ++yy) *dp++ = color;
  }
}
lgfx::LovyanGFX* g = nullptr;
bool gUseCanvas = false;
AppData d;
bool gDirty = true;
int gTab = T_HOME;
int gCalY = 0, gCalM = 0;  // 表示中の年月（0は自動）
int64_t gSelDay = -1;      // 選択中の日（日本時間の通算日、-1は自動）
int gSquadPage = 0;  // 選手の一覧をどこまで進めたか（ピクセル）
int gLastMinute = -1;

struct Btn {
  int x, y, w, h;
  std::function<void()> fn;
};
std::vector<Btn> gBtns;

// ---- 描いてよい範囲 ----
// スクロールする一覧の中や、一覧だけを描き直すときは、この範囲の外に描かないようにする。
struct Rect {
  int x, y, w, h;
};
Rect gBase{0, 0, W, H};
Rect intersect(const Rect& a, const Rect& b) {
  const int x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
  const int x1 = std::min(a.x + a.w, b.x + b.w), y1 = std::min(a.y + a.h, b.y + b.h);
  return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}
void clipTo(int x, int y, int w, int h) {
  const Rect r = intersect(gBase, {x, y, w, h});
  g->setClipRect(r.x, r.y, r.w, r.h);
}
void clipReset() { g->setClipRect(gBase.x, gBase.y, gBase.w, gBase.h); }

// ---- スクロールする一覧 ----（指でなぞって上下に動かす）
struct ScrollArea {
  bool on = false;
  int x = 0, y = 0, w = 0, h = 0;
  int* pos = nullptr;  // 上から何ピクセル進んだか
  int content = 0;     // 中身の高さ
  int rh = 0;          // 1行の高さ
};
std::function<void(int)> gRowTap;  // 一覧の行を押したときに呼ぶ（行の番号を渡す）。画面を描くたびに登録し直す
ScrollArea gScroll;   // いま画面にある、スクロールできる範囲（1画面に1つ）
Rect gScrollSaved{0, 0, W, H};

void listDraw(int x, int y, int w, int h, int& pos, int rows, int rh, uint32_t id, std::function<void(int, int)> drawRow);

// 値が無いときに入れる文字
struct Ph {
  const char* wide;
  const char* narrow;
  uint16_t color;
};
Ph phFor(Status st) {
  if (st == Status::NotLoaded) return {"読み込み中", "...", C_DIM};
  return {"データ取得失敗", "取得失敗", C_FAIL};
}

int64_t nowEpoch() {
  time_t t = time(nullptr);
  return t > 1700000000 ? static_cast<int64_t>(t) : 0;
}

const pl::Team* teamByFd(int id) {
  if (!id) return nullptr;
  for (const pl::Team& t : d.teams.data)
    if (t.id == id) return &t;
  return nullptr;
}
const pl::Team* favTeam() { return teamByFd(store::favorite()); }
const pl::League& league() { return pl::kLeagues[store::league()]; }
std::string espnOf(int fdId) {  // チームIDからアイコンの名前へ
  const pl::Team* t = teamByFd(fdId);
  return t ? t->logoKey() : std::string();
}

bool isAscii(const std::string& s) {
  for (unsigned char c : s)
    if (c >= 0x80) return false;
  return true;
}
std::string upper(std::string s) {
  for (char& c : s)
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
  return s;
}

// ---- 描画の部品 ----
int textW(const std::string& s, Font f) {
  g->setFont(f);
  return g->textWidth(s.c_str());
}

void text(const std::string& s, int x, int y, Font f, uint16_t col, Datum datum = Datum::middle_left) {
  g->setFont(f);
  g->setTextColor(col);
  g->setTextDatum(datum);
  g->drawString(s.c_str(), x, y);
}

// 欄からはみ出さないように文字を描く。align: 0=左, 1=中央, 2=右
// 見出し用の太字。日本語の書体は細いものしか無く、太い英数字と並ぶと弱く見えるので、1ピクセルずらして重ねる
void textB(const std::string& s, int x, int y, Font f, uint16_t col, Datum datum = Datum::middle_left) {
  text(s, x, y, f, col, datum);
  text(s, x + 1, y, f, col, datum);
}

void cell(const std::string& s, int x, int y, int w, int h, Font f, uint16_t col, int align) {
  clipTo(x, y, w, h);
  if (align == 0)
    text(s, x + 6, y + h / 2, f, col, Datum::middle_left);
  else if (align == 1)
    text(s, x + w / 2, y + h / 2, f, col, Datum::middle_center);
  else
    text(s, x + w - 6, y + h / 2, f, col, Datum::middle_right);
  clipReset();
}

// 代わりの文字を、欄の幅に入る形で描く
void phCell(const Ph& ph, int x, int y, int w, int h, int align) {
  if (textW(ph.wide, J24) <= w - 12)
    cell(ph.wide, x, y, w, h, J24, ph.color, align);
  else if (textW(ph.wide, J20) <= w - 12)
    cell(ph.wide, x, y, w, h, J20, ph.color, align);
  else
    cell(ph.narrow, x, y, w, h, J20, ph.color, align);
}

// 名前などの文字列。cls: 0=小 … 3=特大。幅に入らなければ1段ずつ小さくする。
void strCell(const OStr& o, const Ph& ph, int x, int y, int w, int h, int cls, uint16_t col, int align,
             bool caps = false) {
  if (!o.ok) {
    phCell(ph, x, y, w, h, align);
    return;
  }
  std::string s = pl::foldLatin(o.v);
  if (caps) s = upper(s);
  const Font* table = isAscii(s) ? kLatin : kJp;
  while (cls > 0 && textW(s, table[cls]) > w - 12) --cls;
  cell(s, x, y, w, h, table[cls], col, align);
}

void intCell(const OInt& o, const Ph& ph, int x, int y, int w, int h, Font f, uint16_t col, int align,
             bool sign = false) {
  if (!o.ok) {
    phCell(ph, x, y, w, h, align);
    return;
  }
  std::string s = std::to_string(o.v);
  if (sign && o.v > 0) s = "+" + s;
  cell(s, x, y, w, h, f, col, align);
}

// ---- チームのアイコン ----
// 元の画像（200px前後のPNG）を、使う大きさごとに一度だけ縮小して保管する。
// 紺や黒のアイコンが暗い背景に沈まないよう、明るい円の上に載せた形で持つ。
struct LogoSprite {
  M5Canvas* cv = nullptr;
  int r = 0;
};
std::map<std::string, LogoSprite> gLogoCache;
const uint16_t C_KEY = 0x0821;  // 透明として扱う色

int logoRadius(int size) { return size >= 100 ? size / 2 + 12 : size / 2 + (size >= 40 ? 3 : 0); }

// 直前に展開した元画像を1枚だけ取っておく。同じチームを別の大きさで続けて作るとき、PNGの展開（約25ms）を繰り返さない
M5Canvas gLogoSrc;
std::string gLogoSrcKey;

LogoSprite* makeLogo(const std::string& key, int size) {
  const std::string ck = key + ":" + std::to_string(size);
  auto it = gLogoCache.find(ck);
  if (it != gLogoCache.end()) return &it->second;
  if (gLogoCache.size() >= 400) return nullptr;
  if (gLogoSrcKey != key || !gLogoSrc.getBuffer()) {
    const uint8_t* p = nullptr;
    size_t n = 0;
    if (!store::logo(key, p, n) || n < 24) return nullptr;
    // PNGの先頭から画像の大きさを読む
    const int pw = (p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
    const int ph = (p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];
    if (pw < 8 || ph < 8 || pw > 600 || ph > 600) return nullptr;
    gLogoSrcKey.clear();
    gLogoSrc.deleteSprite();
    gLogoSrc.setPsram(true);
    gLogoSrc.setColorDepth(16);
    if (!gLogoSrc.createSprite(pw, ph)) return nullptr;
    gLogoSrc.fillSprite(C_BADGE);
    gLogoSrc.drawPng(p, n, 0, 0);
    gLogoSrcKey = key;
  }
  const int w = gLogoSrc.width(), h = gLogoSrc.height();
  const uint16_t* sbuf = static_cast<const uint16_t*>(gLogoSrc.getBuffer());  // 上位バイトが先の16ビット色

  LogoSprite ls;
  ls.r = logoRadius(size);
  const int dim = ls.r * 2 + 1, off = ls.r - size / 2;
  ls.cv = new M5Canvas();
  ls.cv->setPsram(true);
  ls.cv->setColorDepth(16);
  if (!ls.cv->createSprite(dim, dim)) {
    delete ls.cv;
    return nullptr;
  }
  ls.cv->fillSprite(C_KEY);
  ls.cv->fillSmoothCircle(ls.r, ls.r, ls.r, C_BADGE);
  // 縮小: 元画像の対応する範囲の平均色を使う（細部がつぶれにくい）
  const int br = (C_BADGE >> 11) & 31, bg = (C_BADGE >> 5) & 63, bb = C_BADGE & 31;
  for (int ty = 0; ty < size; ++ty) {
    const int y0 = ty * h / size, y1 = std::max(y0 + 1, (ty + 1) * h / size);
    for (int tx = 0; tx < size; ++tx) {
      const int x0 = tx * w / size, x1 = std::max(x0 + 1, (tx + 1) * w / size);
      int sr = 0, sg = 0, sb = 0, cnt = 0;
      for (int y = y0; y < y1 && y < h; ++y)
        for (int x = x0; x < x1 && x < w; ++x) {
          const uint16_t raw = sbuf[y * w + x];
          const uint16_t c = static_cast<uint16_t>((raw >> 8) | (raw << 8));
          sr += (c >> 11) & 31;
          sg += (c >> 5) & 63;
          sb += c & 31;
          ++cnt;
        }
      if (!cnt) continue;
      const int r = sr / cnt, gg = sg / cnt, b = sb / cnt;
      if (r == br && gg == bg && b == bb) continue;  // 透明だった部分は下地のまま
      ls.cv->drawPixel(off + tx, off + ty, static_cast<uint16_t>((r << 11) | (gg << 5) | b));
    }
  }
  return &gLogoCache.emplace(ck, ls).first->second;
}

// 手が空いている間に、一覧で使う大きさのアイコンを先に作っておく（順位表・日程・設定を初めて開くときに待たせない）。
// 1回に1枚だけ作り、作ったら true。すべてそろっていれば false
bool gLogoWarm = true;  // まだ作っていないものがあるかもしれない
bool logoWarmStep() {
  if (!gLogoWarm) return false;
  static const int kSizes[] = {34, 44, 26, 30, 24};  // 順位表、設定と日程、日程とリプレイ、ホーム、チーム
  for (const pl::Team& t : d.teams.data) {
    const std::string key = t.logoKey();
    for (int size : kSizes) {
      if (gLogoCache.count(key + ":" + std::to_string(size))) continue;
      if (makeLogo(key, size)) return true;
      break;  // このチームの画像はまだ届いていない
    }
  }
  gLogoWarm = false;  // ひととおり済んだ。データが変わったら、もう一度確かめる
  return false;
}

// 縮小済みのアイコンをすべて捨てる（リーグを切り替えたとき。使うチームが入れ替わるため）
void clearLogoCache() {
  for (auto& kv : gLogoCache) delete kv.second.cv;
  gLogoCache.clear();
  gLogoSrcKey.clear();
  gLogoWarm = true;
}

// アイコンを描く。まだ取得できていなければ丸だけを描く。
void logo(const std::string& key, int size, int x, int y) {
  if (LogoSprite* ls = makeLogo(key, size)) {
    ls->cv->pushSprite(g, x + size / 2 - ls->r, y + size / 2 - ls->r, C_KEY);
    return;
  }
  g->fillSmoothCircle(x + size / 2, y + size / 2, logoRadius(size), C_CARD2);
}

// カード: 右上の角を斜めに落とした四角
void card(int x, int y, int w, int h, uint16_t col = C_CARD, int cut = 18) {
  g->fillRect(x, y, w, h, col);
  if (cut > 0) g->fillTriangle(x + w - cut, y, x + w, y, x + w, y + cut, bgAt(y + cut / 2));
}

// 斜めの端を持つ帯
void slant(int x, int y, int w, int h, uint16_t col, int skew = 10) {
  g->fillTriangle(x + skew, y, x + w + skew, y, x, y + h, col);
  g->fillTriangle(x + w + skew, y, x + w, y + h, x, y + h, col);
}

// 小見出し: 左に斜めの印
void label(const std::string& s, int x, int y, uint16_t col = C_DIM) {
  slant(x, y - 9, 6, 18, C_ACCENT, 6);
  text(s, x + 22, y, J20, col);
}

void pill(const std::string& s, int cx, int y, int h, uint16_t bg, uint16_t fg, Font f = J20) {
  const int w = textW(s, f) + 36;
  slant(cx - w / 2 - 5, y, w, h, bg, 10);
  text(s, cx, y + h / 2, f, fg, Datum::middle_center);
}

void button(int x, int y, int w, int h, const std::string& s, bool active, std::function<void()> fn, Font f = J24) {
  g->fillRect(x, y, w, h, active ? C_ACCENT : C_CARD2);
  if (!s.empty()) {
    cell(s, x, y, w, h, f, active ? C_DARK : C_TEXT, 1);
    cell(s, x + 1, y, w, h, f, active ? C_DARK : C_TEXT, 1);  // 太字
  }
  gBtns.push_back({x, y, w, h, std::move(fn)});
}

void arrowButton(int x, int y, int w, int h, bool right, std::function<void()> fn) {
  button(x, y, w, h, "", false, std::move(fn));
  const int cx = x + w / 2, cy = y + h / 2, s = h / 4;
  if (right)
    g->fillTriangle(cx - s / 2, cy - s, cx - s / 2, cy + s, cx + s, cy, C_TEXT);
  else
    g->fillTriangle(cx + s / 2, cy - s, cx + s / 2, cy + s, cx - s, cy, C_TEXT);
}

void message(const std::string& s, uint16_t col = C_DIM) {
  text(s, CM, (CY + CB) / 2, J32, col, Datum::middle_center);
}

bool hasScore(const std::string& s) {
  return s == "FINISHED" || s == "AWARDED" || s == "IN_PLAY" || s == "LIVE" || s == "PAUSED";
}

// 日程の試合（football-data.org）に対応する、ESPN側のきょうの試合。両チームと開始時刻で突き合わせる。
// 日程のスコアは反映が数分遅れるので、試合中と終わった直後はこちらを優先して出す
const pl::LiveMatch* liveFor(const pl::Match& m) {
  if (!d.live.ok() || !m.utc.ok) return nullptr;
  const std::string h = espnOf(m.homeId), a = espnOf(m.awayId);
  if (h.empty() || a.empty()) return nullptr;
  for (const pl::LiveMatch& l : d.live.data)
    if (l.homeEspnId == h && l.awayEspnId == a && l.utc.ok && std::llabs(l.utc.v - m.utc.v) < 36 * 3600) return &l;
  return nullptr;
}
// いま出すべきスコア。試合中か終了で、両方の点が分かっていれば ok
struct NowScore {
  bool ok = false, playing = false;
  int hs = 0, as = 0;
};
NowScore nowScore(const pl::Match& m) {
  NowScore s;
  const pl::LiveMatch* l = liveFor(m);
  if (l && l->state.ok && l->state.v != "pre" && l->hs.ok && l->as.ok) {
    s.ok = true;
    s.playing = l->state.v == "in";
    s.hs = l->hs.v;
    s.as = l->as.v;
  } else if (m.status.ok && hasScore(m.status.v) && m.hs.ok && m.as.ok) {
    s.ok = true;
    s.playing = m.status.v != "FINISHED" && m.status.v != "AWARDED";
    s.hs = m.hs.v;
    s.as = m.as.v;
  }
  return s;
}

const char* srcName(pl::Src s) {
  switch (s) {
    case pl::Src::Fd: return "football-data.org";
    case pl::Src::Espn: return "ESPN";
    case pl::Src::Fpl: return "FPL";
    case pl::Src::Schedule: return "日程データ";
    case pl::Src::Saved: return "本体の保存データ";
    case pl::Src::Meteo: return "Open-Meteo";
    case pl::Src::Jma: return "気象庁（今の気温は Open-Meteo）";
    default: return "";
  }
}

// 上部に出す注記。問題が無ければ空。
template <class T>
std::string noteOf(const pl::Result<T>& r) {
  if (r.st != Status::Ok) return "";
  if (r.backup) return std::string("予備を表示中（") + srcName(r.src) + "）";
  if (r.last != Status::Ok && r.last != Status::NotLoaded) return "更新失敗（前回の値）";
  return "";
}

// ---- 背景と上部タブ ----
// ---- バッテリー ----（背面に付けた電池の残量と、充電中かどうか）
struct Batt {
  bool have = false;      // 電池が付いている
  bool charging = false;
  bool plugged = false;   // 外からの電源で動いている（電池からほとんど電流が出ていない）。充電中とは限らない
  int level = -1;         // 画面に出している残量（%）
  float avg = -1;         // ならした残量（電圧から求めた値は細かく揺れるので）
  int mv = 0, ma = 0;     // 電圧と電流（確認用）
};
Batt gBatt;
uint32_t gBattAt = 0;
// 5秒ごとに読む。表示が変わるときだけ、画面を描き直す
void pollBattery(uint32_t nowMs) {
  if (gBattAt && nowMs - gBattAt < 5000) return;
  gBattAt = nowMs | 1;
  Batt b = gBatt;
#ifdef ESP_PLATFORM
  b.mv = M5.Power.getBatteryVoltage();
  b.ma = M5.Power.getBatteryCurrent();
  const int lv = M5.Power.getBatteryLevel();
  // 電池は2本直列（6.0〜8.4V）。それより大きく外れた電圧なら、付いていないものとして扱う
  b.have = b.mv >= 5000 && b.mv <= 9000 && lv >= 0;
  // 充電中: 本体の判定に加えて、電池へ電流が流れ込んでいれば充電中とみなす
  b.charging = b.have && (M5.Power.isCharging() || b.ma > 30);
  // 電池だけで動いているときは数百mAが出ていく。ほとんど出ていなければ、外からの電源で動いている
  b.plugged = b.have && (b.charging || b.ma > -50);
  if (b.have) {
    const float x = static_cast<float>(std::min(100, std::max(0, lv)));
    b.avg = b.avg < 0 || !gBatt.have ? x : b.avg + (x - b.avg) * 0.25f;
    // 1%の行き来で描き直しが続かないよう、2%以上動いたときだけ表示を変える
    const int shown = static_cast<int>(b.avg + 0.5f);
    if (b.level < 0 || std::abs(shown - b.level) >= 2 || shown == 0 || shown == 100) b.level = shown;
  } else {
    b.avg = -1;
    b.level = -1;
  }
#else
  // PC版: 見た目の確認用に、決まった値を出す（環境変数 PL_SIM_BATT=残量,充電中 で変えられる。-1 で電池なし）
  int lv = 76, ch = 0;
  if (const char* e = getenv("PL_SIM_BATT")) sscanf(e, "%d,%d", &lv, &ch);
  b.have = lv >= 0;
  b.level = lv;
  b.charging = ch == 1;
  b.plugged = ch != 0;  // 2 なら、外からの電源で動いているが充電はしていない
#endif
  if (b.have != gBatt.have || b.level != gBatt.level || b.charging != gBatt.charging || b.plugged != gBatt.plugged) gDirty = true;
  gBatt = b;
}
// 電池の印と残量。x は左端、cy は縦の中央
void drawBattery(int x, int cy) {
  if (!gBatt.have) return;
  const int w = 36, h = 18, y = cy - h / 2, lv = std::min(100, std::max(0, gBatt.level));
  const uint16_t col = gBatt.charging ? C_ACCENT : lv <= 15 ? C_LOSS : lv <= 35 ? C_WARN : C_TEXT;
  g->drawRect(x, y, w, h, C_DIM);
  g->drawRect(x + 1, y + 1, w - 2, h - 2, C_DIM);
  g->fillRect(x + w, y + 5, 3, h - 10, C_DIM);  // 端子
  const int fw = (w - 6) * lv / 100;
  if (fw > 0) g->fillRect(x + 3, y + 3, std::max(2, fw), h - 6, col);
  if (gBatt.charging) {
    // 充電中: 緑の残量に、白い稲妻の印を重ねる
    const int cx = x + w / 2;
    g->fillTriangle(cx + 3, y - 3, cx - 7, cy + 1, cx, cy + 1, C_DARK);
    g->fillTriangle(cx - 3, y + h + 3, cx + 7, cy - 1, cx, cy - 1, C_DARK);
    g->fillTriangle(cx + 2, y, cx - 5, cy + 1, cx, cy + 1, C_TEXT);
    g->fillTriangle(cx - 2, y + h, cx + 5, cy - 1, cx, cy - 1, C_TEXT);
  } else if (gBatt.plugged) {
    // 外からの電源で動いているが、充電はしていない: 暗い色の小さな稲妻だけ
    const int cx = x + w / 2;
    g->fillTriangle(cx + 2, y + 2, cx - 4, cy + 1, cx, cy + 1, C_DARK);
    g->fillTriangle(cx - 2, y + h - 2, cx + 4, cy - 1, cx, cy - 1, C_DARK);
  }
  text(std::to_string(lv) + "%", x + w + 9, cy + 1, B9, lv <= 15 && !gBatt.charging ? C_LOSS : C_TEXT);
}

void drawChrome(const std::string& noteText) {
  // 上の帯の部分はすぐあとで塗るので、その下だけ塗る（外付けメモリへの書き込みは遅く、全面だと約30msかかる）
  g->fillRect(0, TOP, W, H - TOP, bgAt(0));
  // 右側に斜めの帯を2本、うっすらと入れる
  auto band = [&](int x0, int w, int pct) {
    const int x1 = x0 - 260;
    for (int y = TOP; y < H; y += 4) {
      const int x = x0 + (x1 - x0) * (y - TOP) / (H - TOP);
      g->fillRect(x, y, w, 4, mix(bgAt(y), C_ACCENT2, pct));
    }
  };
  band(1130, 90, 5);
  band(1250, 40, 8);

  g->fillRect(0, 0, W, TOP, C_BAR);
  g->fillRect(0, TOP - 2, W, 2, C_LINE);
  slant(18, 22, 12, 32, C_ACCENT, 12);
  slant(36, 22, 5, 32, C_ACCENT2, 12);
  const int tx0 = 68, tw = 124;
  for (int i = 0; i < T_N; ++i) {
    const bool sel = i == gTab;
    const int x = tx0 + i * tw;
    if (sel)
      textB(kTabName[i], x + tw / 2, TOP / 2 - 2, J28, C_TEXT, Datum::middle_center);
    else
      text(kTabName[i], x + tw / 2, TOP / 2 - 2, J28, C_DIM, Datum::middle_center);
    if (sel) slant(x + 14, TOP - 8, tw - 34, 8, C_ACCENT, 6);
    gBtns.push_back({x, 0, tw, TOP, [i]() { gTab = i; }});
  }
  // 表示中のリーグ。押すと設定（リーグの切り替え）を開く
  {
    const int lx = tx0 + T_N * tw + 8, lw = 132;
    slant(lx, 12, lw, 32, C_CARD2, 10);
    cell(league().shortName, lx + 4, 12, lw, 32, J20, C_ACCENT, 1);
    gBtns.push_back({lx, 0, lw + 10, TOP, []() { gTab = T_SET; }});
    drawBattery(lx + lw + 22, TOP / 2 - 2);
  }
  const int64_t now = nowEpoch();
  const bool note = !d.wifi || !noteText.empty();
  if (now) text(pl::fmtJst(now, 0), W - MX, note ? 26 : TOP / 2 - 2, J24, C_TEXT, Datum::middle_right);
  if (!d.wifi)
    text("Wi-Fi未接続", W - MX, now ? 54 : TOP / 2, J20, C_FAIL, Datum::middle_right);
  else if (!noteText.empty())
    text(noteText, W - MX, now ? 54 : TOP / 2, J20, C_WARN, Datum::middle_right);
}

// ---- 得点経過 ----
// 得点者と退場者を全員出す。同じ選手の得点は1つにまとめ（例: Haaland 12' 45'）、1行に入るだけ横に並べる。
// ホームは中央から左へ、アウェーは中央から右へ。rows 行に入りきらない分は「ほか◯件」とする
void drawEvents(const std::vector<pl::Event>& ev, int y, int rows, int gap) {
  struct Item {
    bool red;
    std::string who, clocks;
    int w;
  };
  std::vector<Item> items[2];
  for (const pl::Event& e : ev) {
    if (e.side != 0 && e.side != 1) continue;
    const bool red = e.type.ok && e.type.v.find("Red") != std::string::npos;
    std::string clock = e.clock.ok ? e.clock.v : std::string("?");
    if (!red && e.type.ok && e.type.v.find("Own") != std::string::npos) clock += "(OG)";
    else if (!red && e.type.ok && e.type.v.find("Penalty") != std::string::npos) clock += "(PK)";
    const std::string who = e.who.ok ? pl::foldLatin(e.who.v) : std::string("?");
    Item* same = nullptr;
    if (e.who.ok)
      for (Item& it : items[e.side])
        if (it.red == red && it.who == who) same = &it;
    if (same) same->clocks += " " + clock;
    else items[e.side].push_back({red, who, clock, 0});
  }
  const int maxW = CM - gap - (MX + 10), sp = 22;
  for (int side = 0; side < 2; ++side) {
    std::vector<Item>& v = items[side];
    for (Item& it : v) it.w = 18 + textW(it.who, B9) + 8 + textW(it.clocks, B9);
    size_t i = 0;
    for (int r = 0; r < rows && i < v.size(); ++r) {
      // この行に入るだけ取る。最後の行は、残りがあれば「ほか◯件」の分を空けておく
      const bool last = r == rows - 1;
      size_t j = i;
      int w = 0;
      while (j < v.size()) {
        const int add = (j > i ? sp : 0) + v[j].w;
        const int reserve = last && j + 1 < v.size() ? sp + 90 : 0;
        if (j > i && w + add + reserve > maxW) break;
        w += add;
        ++j;
      }
      const std::string more = last && j < v.size() ? "ほか" + std::to_string(v.size() - j) + "件" : std::string();
      if (!more.empty()) w += sp + textW(more, J20);
      const int yy = y + r * 26 + 13;
      int x = side == 0 ? CM - gap - std::min(w, maxW) : CM + gap;
      clipTo(side == 0 ? MX + 10 : CM + gap, yy - 13, maxW, 26);
      for (size_t k = i; k < j; ++k) {
        const Item& it = v[k];
        if (it.red) g->fillRect(x + 2, yy - 8, 10, 15, C_LOSS);
        else g->fillSmoothCircle(x + 6, yy, 5, C_ACCENT);
        text(it.who, x + 18, yy, B9, C_TEXT);
        text(it.clocks, x + 18 + textW(it.who, B9) + 8, yy, B9, C_DIM);
        x += it.w + sp;
      }
      if (!more.empty()) text(more, x, yy, J20, C_DIM);
      clipReset();
      i = j;
    }
  }
}

// アイコン・チーム名・スコアを横に並べた大きな見出し
struct Hero {
  std::string homeEspn, awayEspn;
  const OStr* home;
  const OStr* away;
  const OInt* hs;
  const OInt* as;
  bool showScore;
};
void drawHero(const Hero& hr, const Ph& ph, int x, int w, int logoY, Font scoreFont) {
  const int lx = x + 30, rx = x + w - 30 - 120;
  logo(hr.homeEspn, 120, lx, logoY);
  logo(hr.awayEspn, 120, rx, logoY);
  const int ny = logoY + 20, nh = 80, sw = 230;
  // 両チームの名前は、長い方が収まる大きさにそろえる
  const int nw = CM - sw / 2 - (lx + 132);
  int cls = 3;
  for (const OStr* o : {hr.home, hr.away}) {
    if (!o->ok) continue;
    const std::string s = upper(pl::foldLatin(o->v));
    const Font* table = isAscii(s) ? kLatin : kJp;
    while (cls > 0 && textW(s, table[cls]) > nw - 12) --cls;
  }
  strCell(*hr.home, ph, lx + 132, ny, nw, nh, cls, C_TEXT, 2, true);
  strCell(*hr.away, ph, CM + sw / 2, ny, nw, nh, cls, C_TEXT, 0, true);
  if (!hr.showScore) {
    text("VS", CM, ny + nh / 2, B24, C_DIM, Datum::middle_center);
  } else if (hr.hs->ok && hr.as->ok) {
    text(std::to_string(hr.hs->v), CM - 34, ny + nh / 2, scoreFont, C_TEXT, Datum::middle_right);
    text(std::to_string(hr.as->v), CM + 34, ny + nh / 2, scoreFont, C_TEXT, Datum::middle_left);
    g->fillRect(CM - 14, ny + nh / 2 - 3, 28, 7, C_ACCENT);
  } else {
    phCell(ph, CM - sw / 2, ny, sw, nh, 1);
  }
}

// 日程の1試合を小さなカードに描く（日時、両チームのアイコンと略称）
void matchTile(const pl::Match& m, const Ph& mph, int x, int y, int tw, int th, int fav, bool daysLeft) {
  card(x, y, tw, th, daysLeft ? C_CARD2 : C_CARD, 14);  // 卓上カレンダーではカードの上に載るので、1段明るくする
  if (m.utc.ok) {
    std::string when = pl::fmtJst(m.utc.v, 0);
    const int64_t now = nowEpoch();
    if (daysLeft && now) {
      const int64_t days = pl::jstDayOf(m.utc.v) - pl::jstDayOf(now);
      when += days == 0 ? "  今日" : days == 1 ? "  明日" : days > 1 ? "  あと" + std::to_string(days) + "日" : "";
    }
    cell(when, x + 10, y + 4, tw - 30, 24, J20, C_DIM, 0);
  } else {
    cell(mph.narrow, x + 10, y + 4, tw - 30, 24, J20, mph.color, 0);
  }
  const int ry = y + 30, rh = 48, sw = 96, nw = (tw - 2 * 62 - sw) / 2;
  const pl::Team* ht = teamByFd(m.homeId);
  const pl::Team* at = teamByFd(m.awayId);
  logo(ht ? ht->logoKey() : std::string(), 44, x + 12, ry + 2);
  logo(at ? at->logoKey() : std::string(), 44, x + tw - 12 - 44, ry + 2);
  OStr hn = m.home, an = m.away;
  if (ht && !ht->tla.empty()) hn.set(ht->tla);
  if (at && !at->tla.empty()) an.set(at->tla);
  strCell(hn, mph, x + 62, ry, nw, rh, 1, fav && m.homeId == fav ? C_ACCENT : C_TEXT, 2);
  strCell(an, mph, x + 62 + nw + sw, ry, nw, rh, 1, fav && m.awayId == fav ? C_ACCENT : C_TEXT, 0);
  cell("VS", x + 62 + nw, ry, sw, rh, B12, C_DIM, 1);
}


// ---- 天気の絵 ----（図形だけで描く。cx, cy は中心、s は全体の大きさ、bg は下地の色）
void wxIcon(pl::Sky sky, bool night, int cx, int cy, int s, uint16_t bg) {
  const uint16_t SUN = rgb(255, 196, 60), MOON = rgb(238, 226, 160), CLD = rgb(206, 210, 226), DRK = rgb(138, 144, 170);
  const float u = s / 2.0f;
  const int lw = std::max(1, s / 22);
  auto sun = [&](float x, float y, float r) {
    if (night) {
      g->fillSmoothCircle(x, y, r * 0.8f, MOON);
      g->fillSmoothCircle(x + r * 0.42f, y - r * 0.28f, r * 0.7f, bg);
      return;
    }
    g->fillSmoothCircle(x, y, r * 0.56f, SUN);
    for (int k = 0; k < 8; ++k) {
      const float a = k * 0.7853982f, c = cosf(a), sn = sinf(a);
      g->drawWideLine(x + c * r * 0.74f, y + sn * r * 0.74f, x + c * r, y + sn * r, lw, SUN);
    }
  };
  auto cloud = [&](float x, float y, float w, uint16_t c) {
    const float h = w * 0.34f;
    g->fillSmoothRoundRect(x - w / 2, y, w, h, h / 2, c);
    g->fillSmoothCircle(x - w * 0.18f, y + h * 0.1f, w * 0.2f, c);
    g->fillSmoothCircle(x + w * 0.1f, y - w * 0.06f, w * 0.27f, c);
  };
  switch (sky) {
    case pl::Sky::Clear:
      sun(cx, cy, u * 0.95f);
      break;
    case pl::Sky::Partly:
      sun(cx - u * 0.3f, cy - u * 0.3f, u * 0.62f);
      cloud(cx + u * 0.12f, cy + u * 0.05f, s * 0.78f, CLD);
      break;
    case pl::Sky::Cloudy:
      cloud(cx + u * 0.3f, cy - u * 0.3f, s * 0.56f, DRK);
      cloud(cx - u * 0.06f, cy, s * 0.84f, CLD);
      break;
    case pl::Sky::Fog:
      for (int k = -1; k <= 1; ++k)
        g->drawWideLine(cx - u * (k ? 0.75f : 0.55f), cy + k * u * 0.45f, cx + u * (k ? 0.55f : 0.8f), cy + k * u * 0.45f, lw + 1, DRK);
      break;
    case pl::Sky::Rain:
      cloud(cx, cy - u * 0.3f, s * 0.86f, CLD);
      for (int k = -1; k <= 1; ++k)
        g->drawWideLine(cx + k * u * 0.45f + u * 0.08f, cy + u * 0.38f, cx + k * u * 0.45f - u * 0.12f, cy + u * 0.86f, lw, C_BLUE);
      break;
    case pl::Sky::Snow:
      cloud(cx, cy - u * 0.3f, s * 0.86f, CLD);
      for (int k = -1; k <= 1; ++k)
        g->fillSmoothCircle(cx + k * u * 0.45f, cy + u * (k ? 0.52f : 0.78f), std::max(1.5f, u * 0.11f), C_TEXT);
      break;
    case pl::Sky::Thunder:
      cloud(cx, cy - u * 0.3f, s * 0.86f, DRK);
      g->fillTriangle(cx + u * 0.12f, cy + u * 0.2f, cx - u * 0.3f, cy + u * 0.62f, cx + u * 0.04f, cy + u * 0.62f, SUN);
      g->fillTriangle(cx - u * 0.04f, cy + u * 0.5f, cx + u * 0.3f, cy + u * 0.5f, cx - u * 0.14f, cy + u * 0.98f, SUN);
      break;
    default:
      g->drawWideLine(cx - u * 0.3f, cy, cx + u * 0.3f, cy, lw, DRK);
      break;
  }
}

// 0.1℃単位の気温を文字にする。digits が 0 なら四捨五入して整数にする
std::string tempText(const OInt& t, int digits) {
  if (!t.ok) return "--";
  char b[16];
  if (digits)
    snprintf(b, sizeof b, "%s%d.%d", t.v < 0 ? "-" : "", abs(t.v) / 10, abs(t.v) % 10);
  else
    snprintf(b, sizeof b, "%d", (t.v + (t.v < 0 ? -5 : 5)) / 10);
  return b;
}

// 一覧の各行は、描くのに時間がかかる（1行あたり約10ミリ秒。ほとんどが文字）。
// そこで行を一度だけ別の画面に描いて取っておき、スクロール中はそれを写すだけにする。
struct ListCache {
  M5Canvas spr;
  uint32_t key = 0;
  int rows = 0, rh = 0;
  bool ok = false;
  std::vector<uint8_t> done;           // その行をもう描いたか
  std::function<void(int, int)> fn;    // i 行目を、上端 y の位置に描く。あとからも呼ぶので、必要なデータは中に写しで持つこと
  uint16_t bg = 0;
  bool flip = false;                   // 180度回転の向きで持っているか
  bool rot = false;                    // パネルと同じ向き（縦長）で持っているか。この向きなら、表示用メモリへは行ごとのコピーで写せる
};
ListCache gList;
uint32_t gFrame = 0;  // 裏の画面を書き換えるたびに増える（確認用の取り込みが、途中で画面が変わったことに気づけるように）
uint32_t gSeenVer = 0;

// first〜last 行のうち、まだ描いていないものを描く。描いた行の数を返す。limit はその上限。
int listRender(int first, int last, int limit) {
  if (!gList.ok || !gList.fn) return 0;
  lgfx::LovyanGFX* const screen = g;
  const Rect saved = gBase;
  int n = 0;
  for (int i = std::max(0, first); i <= last && i < gList.rows && n < limit; ++i) {
    if (gList.done[i]) continue;
    g = &gList.spr;
    gBase = {0, i * gList.rh, W, gList.rh};
    clipReset();
    g->fillRect(0, i * gList.rh, W, gList.rh, gList.bg);
    gList.fn(i, i * gList.rh);
    gList.done[i] = 1;
    ++n;
  }
  g = screen;
  gBase = saved;
  clipReset();
  return n;
}

// 取っておいた行のうち、いま見える範囲を、裏の画面へ写す
void listToCanvas() {
  if (!gList.ok || !gScroll.on || !gScroll.pos) return;
  const int pos = *gScroll.pos;
  const Rect r = intersect(gBase, {gScroll.x, gScroll.y, gScroll.w, std::min(gScroll.h, gScroll.content - pos)});
  if (r.w <= 0 || r.h <= 0) return;
  if (gList.rot && gUseCanvas) {
    // 一覧は縦長で持っているので、横長に回しながら写す（確認用の画面取り込みのときだけ使う）
    const uint16_t* src = static_cast<const uint16_t*>(gList.spr.getBuffer());
    uint16_t* dst = static_cast<uint16_t*>(gCanvas.getBuffer());
    const int stride = gScroll.content;
    for (int yy = r.y; yy < r.y + r.h; ++yy) {
      uint16_t* dp = dst + yy * W + r.x;
      const int ly = yy - gScroll.y + pos;
      if (!gList.flip) {
        const uint16_t* sp = src + (W - 1 - r.x) * stride + ly;
        for (int xx = 0; xx < r.w; ++xx) {
          *dp++ = *sp;
          sp -= stride;
        }
      } else {
        const uint16_t* sp = src + r.x * stride + (stride - 1 - ly);
        for (int xx = 0; xx < r.w; ++xx) {
          *dp++ = *sp;
          sp += stride;
        }
      }
    }
  } else if (gUseCanvas && g == &gCanvas) {
    const uint8_t* src = static_cast<const uint8_t*>(gList.spr.getBuffer());
    uint8_t* dst = static_cast<uint8_t*>(gCanvas.getBuffer());
    for (int yy = r.y; yy < r.y + r.h; ++yy)
      memcpy(dst + (static_cast<size_t>(yy) * W + r.x) * 2, src + (static_cast<size_t>(yy - gScroll.y + pos) * W + r.x) * 2,
             static_cast<size_t>(r.w) * 2);
  } else {
    clipTo(r.x, r.y, r.w, r.h);
    gList.spr.pushSprite(g, 0, gScroll.y - pos);
    clipReset();
  }
  ++gFrame;
}

struct ListBar {
  int x, y, h;
};
bool listBar(ListBar& b) {  // 右端の、いまどのあたりを見ているかを示す細い棒
  if (!gScroll.on || !gScroll.pos || gScroll.content <= gScroll.h) return false;
  b.h = std::max(40, gScroll.h * gScroll.h / gScroll.content);
  b.x = gScroll.x + gScroll.w - 5;
  b.y = gScroll.y + (gScroll.h - b.h) * *gScroll.pos / (gScroll.content - gScroll.h);
  return true;
}

// 一覧の見える範囲と右端の棒を、表示用メモリへ写す。一覧が縦長（パネルと同じ向き）なので、行ごとのコピーで済む
void listToPanel(uint16_t* dst) {
  if (!dst || !gList.ok || !gList.rot || !gScroll.on || !gScroll.pos) return;
  const int pos = *gScroll.pos, vis = std::min(gScroll.h, gScroll.content - pos), stride = gScroll.content;
  if (vis <= 0) return;
  const uint16_t* src = static_cast<const uint16_t*>(gList.spr.getBuffer());
  if (!gList.flip) {
    for (int xx = gScroll.x; xx < gScroll.x + gScroll.w; ++xx)
      memcpy(dst + (W - 1 - xx) * gFbStride + gScroll.y, src + (W - 1 - xx) * stride + pos, static_cast<size_t>(vis) * 2);
  } else {
    // 180度回転: 一覧もその向きで持っているので、同じく行ごとのコピーで済む（並びが逆になるだけ）
    for (int xx = gScroll.x; xx < gScroll.x + gScroll.w; ++xx)
      memcpy(dst + xx * gFbStride + (H - gScroll.y - vis), src + xx * stride + (stride - pos - vis), static_cast<size_t>(vis) * 2);
  }
  ListBar b;
  if (listBar(b)) fillPanel(dst, b.x, b.y, 4, b.h, C_LINE);
}

// 画面全体を表示用メモリへ写す。一覧があるところは、裏の画面からではなく、取っておいた行から直接写す
void composeToPanel(uint16_t* dst) {
  const uint16_t* cv = static_cast<const uint16_t*>(gCanvas.getBuffer());
  if (!(gScroll.on && gScroll.pos && gList.ok && gList.rot)) {
    if (!ppaBlitFull(dst)) blitToPanel(dst, cv, 0, 0, W, H);
    return;
  }
  const int vis = std::max(0, std::min(gScroll.h, gScroll.content - *gScroll.pos));
  blitToPanel(dst, cv, 0, 0, W, gScroll.y);                                                   // 一覧より上
  blitToPanel(dst, cv, 0, gScroll.y + vis, W, H - gScroll.y - vis);                           // 一覧より下
  blitToPanel(dst, cv, 0, gScroll.y, gScroll.x, vis);                                         // 左の余白
  blitToPanel(dst, cv, gScroll.x + gScroll.w, gScroll.y, W - gScroll.x - gScroll.w, vis);     // 右の余白
  listToPanel(dst);
}

// x, y, w, h: 一覧を見せる範囲。pos: 上から何ピクセル進んだか。rows × rh: 中身の大きさ。id: 一覧の種類ごとの番号。
// drawRow(i, y): i 行目を、上端 y の位置に描く。スクロール中にも呼ぶので、使うデータは写し（値の取り込み）で持たせること。
void listDraw(int x, int y, int w, int h, int& pos, int rows, int rh, uint32_t id, std::function<void(int, int)> drawRow) {
  const int content = rows * rh;
  pos = std::min(std::max(pos, 0), std::max(0, content - h));
  gScroll = {true, x, y, w, h, &pos, content, rh};
  if (rows <= 0) return;

  // データが変わったら（取得のたびに版が上がる）、取っておいた行は捨てて描き直す
  const uint32_t key = (gSeenVer << 4) ^ id;
  if (gList.key != key || gList.rows != rows || gList.rh != rh || !gList.ok || gList.flip != gFlip) {
    if (!gList.ok || gList.spr.width() != W || gList.spr.height() != content || gList.flip != gFlip) {
      gList.spr.deleteSprite();
      gList.spr.setPsram(true);
      gList.spr.setColorDepth(gUseCanvas ? gCanvas.getColorDepth() : lgfx::rgb565_2Byte);
      gList.rot = gFb != nullptr;
      if (gList.rot) {
        // パネルと同じ縦長の並びで持ち、描くときに回転させる
        gList.spr.setRotation(0);
        gList.ok = gList.spr.createSprite(content, W) != nullptr;
        gList.spr.setRotation(gFlip ? 1 : 3);
        gList.flip = gFlip;
      } else {
        gList.ok = gList.spr.createSprite(W, content) != nullptr;
      }
    }
    gList.key = key;
    gList.rows = rows;
    gList.rh = rh;
    gList.done.assign(rows, 0);
  }
  gList.fn = std::move(drawRow);
  gList.bg = bgAt(y + h / 2);

  if (!gList.ok) {
    // 別の画面を確保できなかったときは、毎回じかに描く
    const Rect saved = gBase;
    gBase = intersect(gBase, {x, y, w, h});
    clipReset();
    for (int i = 0; i < rows; ++i) {
      const int ry = y - pos + i * rh;
      if (ry + rh > y && ry < y + h) gList.fn(i, ry);
    }
    gBase = saved;
    clipReset();
  } else {
    listRender(pos / rh, (pos + h - 1) / rh, rows);
    if (gList.rot) return;  // 表示用メモリへは、あとで取っておいた行から直接写す
    listToCanvas();
  }
  ListBar b;
  if (listBar(b)) g->fillRect(b.x, b.y, 4, b.h, C_LINE);
}

// ---- 試合の詳細 ----（日程やライブで試合を押すと開く）
void openMatchModal();
struct MatchView {
  int key = 0;
  std::string homeKey, awayKey;  // アイコンの名前
  OStr home, away;
  OInt hs, as;
  pl::OTime utc;
  bool played = false;  // スコアがある（試合中か終了）
  pl::Match fd;         // 元になった日程の試合（試合中のスコアと突き合わせるのに使う）
  store::MatchRef ref;  // スタッツを取り直すときに使う
  uint32_t askedMs = 0; // 最後にスタッツを取りに行った時刻
};
MatchView gMx;

// 開いている試合の、いまの状態（試合中かどうか、経過時間）。きょうの試合でなければ nullptr
const pl::LiveMatch* matchLive() { return gMx.fd.utc.ok ? liveFor(gMx.fd) : nullptr; }
bool matchPlaying() {
  const pl::LiveMatch* l = matchLive();
  if (l && l->state.ok) return l->state.v == "in";
  return gMx.fd.status.ok && hasScore(gMx.fd.status.v) && gMx.fd.status.v != "FINISHED" && gMx.fd.status.v != "AWARDED";
}
void askMatch() {
  const pl::LiveMatch* l = matchLive();
  if (l && !l->id.empty()) gMx.ref.eventId = l->id;
  gMx.ref.live = matchPlaying();
  gMx.askedMs = lgfx::millis();
  store::openMatch(gMx.ref);
}

void openMatchFd(const pl::Match& m) {
  const pl::Team* ht = teamByFd(m.homeId);
  gMx = MatchView{};
  gMx.fd = m;
  gMx.key = m.id ? m.id : 1;
  gMx.homeKey = espnOf(m.homeId);
  gMx.awayKey = espnOf(m.awayId);
  gMx.home = m.home;
  gMx.away = m.away;
  if (ht) gMx.home.set(ht->name);
  if (const pl::Team* at = teamByFd(m.awayId)) gMx.away.set(at->name);
  gMx.utc = m.utc;
  const NowScore ns = nowScore(m);
  if (ns.ok) {
    gMx.hs.set(ns.hs);
    gMx.as.set(ns.as);
  }
  gMx.played = ns.ok || (m.status.ok && hasScore(m.status.v));
  if (gMx.played) {
    gMx.ref.key = gMx.key;
    gMx.ref.homeEspnId = ht ? ht->espnId : std::string();
    gMx.ref.utc = m.utc.ok ? m.utc.v : 0;
    askMatch();
  }
  openMatchModal();
}

// 大きな時計。いちばん大きい書体（72ピクセル）を2倍にして使う。そのまま2倍にすると縁が階段状になるので、
// なめらかに拡大したものを作って取っておく（作り直すのは、時刻の表示が変わったときだけ）
M5Canvas gClock;
std::string gClockText;
void drawClock(const std::string& s, int cx, int cy, uint16_t bg) {
  if (s != gClockText || !gClock.getBuffer()) {
    M5Canvas small;
    small.setColorDepth(16);
    small.setFont(N72);
    const int w1 = small.textWidth(s.c_str()) + 12, h1 = 84;
    gClock.deleteSprite();
    gClock.setPsram(true);
    gClock.setColorDepth(16);
    if (small.createSprite(w1, h1) && gClock.createSprite(w1 * 2, h1 * 2)) {
      small.fillSprite(bg);
      small.setFont(N72);
      small.setTextColor(C_TEXT);
      small.setTextDatum(Datum::middle_center);
      small.drawString(s.c_str(), w1 / 2, h1 / 2);
      small.setPivot(w1 / 2.0f, h1 / 2.0f);
      gClock.fillSprite(bg);
      small.pushRotateZoomWithAA(&gClock, w1, h1, 0.0f, 2.0f, 2.0f);
      gClockText = s;
    } else {
      gClock.deleteSprite();
      gClockText.clear();
    }
  }
  if (gClock.getBuffer()) {
    gClock.pushSprite(g, cx - gClock.width() / 2, cy - gClock.height() / 2);
  } else {  // 作れなかったときは、これまでどおりそのまま2倍にする
    g->setTextSize(2);
    text(s, cx, cy, N72, C_TEXT, Datum::middle_center);
    g->setTextSize(1);
  }
}

extern int gTableMode;
// ---- ホームの中身 ----（左に日付・時計・天気・次の試合、右にこれからの1週間と、順位表・得点ランキングの抜粋）
void drawDesk(int64_t now) {
  const int fav = store::favorite();
  const int64_t today = pl::jstDayOf(now);
  int ty, tm, td, twd;
  pl::jstYmd(now, ty, tm, td, twd);
  static const char* kWd[7] = {"日", "月", "火", "水", "木", "金", "土"};

  // 左: 日付と時計
  const int lw = 520, lh = CB - CY;
  card(MX, CY, lw, lh, C_CARD, 28);
  g->fillRect(MX, CY, 6, lh, C_ACCENT);
  const int lc = MX + lw / 2;
  char buf[48];
  snprintf(buf, sizeof buf, "%d年%d月%d日", ty, tm, td);
  const char* hol = pl::jpHoliday(ty, tm, td);
  const uint16_t dayCol = (twd == 0 || hol) ? C_LOSS : twd == 6 ? C_BLUE : C_TEXT;
  const int dw = textW(buf, J40), ww = textW(std::string(kWd[twd]) + "曜日", J28);
  textB(buf, lc - (dw + 16 + ww) / 2, CY + 48, J40, C_TEXT);
  text(std::string(kWd[twd]) + "曜日", lc - (dw + 16 + ww) / 2 + dw + 16, CY + 52, J28, dayCol);
  if (hol) text(hol, lc, CY + 94, J24, C_LOSS, Datum::middle_center);
  drawClock(pl::fmtJst(now, 1), lc, CY + 196, C_CARD);
  g->fillRect(MX + 28, CY + 290, lw - 56, 2, C_LINE);

  // 左中: 外の天気（選んだ地域のもの）
  {
    const int city = std::max(0, std::min(pl::kCityCount - 1, d.city));
    label(std::string(pl::kCities[city].name) + "の天気", MX + 24, CY + 306);
    // 出典の表示
    text(d.weather.src == pl::Src::Jma ? "気象庁 / Open-Meteo" : "Open-Meteo.com", MX + lw - 24, CY + 306, J20, C_LINE, Datum::middle_right);
    if (!d.weather.ok()) {
      const Ph wph = phFor(d.weather.st);
      text(wph.wide, lc, CY + 356, J24, wph.color, Datum::middle_center);
    } else {
      const pl::Weather& w = d.weather.data;
      const pl::Sky sky = w.code.ok ? pl::skyOf(w.code.v) : pl::Sky::Unknown;
      wxIcon(sky, w.night, MX + 68, CY + 358, 68, C_CARD);
      const std::string tv = tempText(w.tempX10, 1);
      text(tv, MX + 118, CY + 360, N56, C_TEXT);
      text("℃", MX + 122 + textW(tv, N56), CY + 372, J28, C_DIM);
      const int ix = MX + 318;
      text(w.code.ok ? pl::skyName(sky) : "--", ix, CY + 332, J24, C_TEXT);
      text("湿度 " + (w.humidity.ok ? std::to_string(w.humidity.v) : std::string("--")) + "%", ix, CY + 360, J20, C_DIM);
      // 今日の最高・最低と降水確率（一覧の先頭が今日でなければ出さない）
      const pl::DayWeather* td0 = !w.days.empty() && w.days[0].day == today ? &w.days[0] : nullptr;
      if (td0) {
        text(tempText(td0->tmaxX10, 0), ix, CY + 386, B12, C_LOSS);
        const int x1 = ix + textW(tempText(td0->tmaxX10, 0), B12);
        text(" / ", x1, CY + 386, B12, C_DIM);
        const int x2 = x1 + textW(" / ", B12);
        text(tempText(td0->tminX10, 0), x2, CY + 386, B12, C_BLUE);
        const int x3 = x2 + textW(tempText(td0->tminX10, 0), B12);
        text("℃  降水 " + (td0->pop.ok ? std::to_string(td0->pop.v) : std::string("--")) + "%", x3 + 2, CY + 386, J20, C_DIM);
      }
    }
    g->fillRect(MX + 28, CY + 404, lw - 56, 2, C_LINE);
  }

  // 左下: お気に入りチームの次の試合
  const int tx = MX + 20, tw = lw - 40, th = 80;
  label(std::string("次の試合"), MX + 24, CY + 422);
  text(league().name, MX + lw - 24, CY + 422, J20, C_DIM, Datum::middle_right);
  if (!fav) {
    text("「設定」でお気に入りチームを", lc, CY + 500, J24, C_DIM, Datum::middle_center);
    text("選んでください", lc, CY + 536, J24, C_DIM, Datum::middle_center);
  } else {
    const Ph mph = phFor(d.matches.st);
    std::vector<pl::Match> up;
    for (const pl::Match& m : d.matches.data) {
      if (up.size() >= 2) break;
      if ((m.homeId == fav || m.awayId == fav) && m.status.ok && (m.status.v == "TIMED" || m.status.v == "SCHEDULED"))
        up.push_back(m);
    }
    if (!d.matches.ok()) up.assign(2, pl::Match{});  // 失敗時も枠を残す
    if (up.empty()) text("予定されている試合はありません", lc, CY + 516, J24, C_DIM, Datum::middle_center);
    for (size_t i = 0; i < up.size(); ++i)
      matchTile(up[i], mph, tx, CY + 438 + static_cast<int>(i) * (th + 8), tw, th, fav, true);
  }

  // 右上: これからの1週間（今日から7日。天気の予報と、お気に入りチームの試合）
  const int rx = MX + lw + 16, rw = W - MX - rx;
  const int wh = 262;
  card(rx, CY, rw, wh, C_CARD, 28);
  textB("これからの1週間", rx + 22, CY + 30, J28, C_TEXT);
  const Ph cph = phFor(d.matches.st);
  if (!d.matches.ok()) text(std::string("試合の日程: ") + cph.wide, rx + rw - 40, CY + 30, J20, cph.color, Datum::middle_right);

  struct Day {
    int count = 0;
    const pl::Match* favMatch = nullptr;
  };
  std::map<int64_t, Day> days;
  for (const pl::Match& m : d.matches.data) {
    if (!m.utc.ok) continue;
    const int64_t md = pl::jstDayOf(m.utc.v);
    if (md < today || md >= today + 7) continue;
    Day& dy = days[md];
    dy.count++;
    if (fav && (m.homeId == fav || m.awayId == fav)) dy.favMatch = &m;
  }
  const int gx = rx + 12, cwid = (rw - 24) / 7, gy = CY + 54, chh = wh - 54 - 12;
  for (int i = 0; i < 7; ++i) {
    const int64_t day = today + i;
    const int x = gx + i * cwid, cx = x + cwid / 2;
    int yy, mm, dd, wd;
    pl::jstYmd(day * 86400 - 9 * 3600, yy, mm, dd, wd);
    const char* hn = pl::jpHoliday(yy, mm, dd);
    auto it = days.find(day);
    const pl::Match* fmch = it != days.end() ? it->second.favMatch : nullptr;
    const uint16_t bg = i == 0 ? mix(C_CARD2, C_ACCENT, 22) : C_CARD2;
    g->fillRect(x + 2, gy, cwid - 4, chh, bg);
    if (i == 0) g->fillRect(x + 2, gy, cwid - 4, 4, C_ACCENT);
    const uint16_t dcol = (wd == 0 || hn) ? C_LOSS : wd == 6 ? C_BLUE : C_TEXT;
    // 日付と曜日
    const std::string ds = std::to_string(dd);
    const int dwid = textW(ds, B18), wwid = textW(kWd[wd], J20);
    text(ds, cx - (dwid + 4 + wwid) / 2, gy + 28, B18, dcol);
    text(kWd[wd], cx - (dwid + 4 + wwid) / 2 + dwid + 4, gy + 30, J20, dcol == C_TEXT ? C_DIM : dcol);
    // 天気と気温、降水確率
    const pl::DayWeather* dw = nullptr;
    if (d.weather.ok())
      for (const pl::DayWeather& w : d.weather.data.days)
        if (w.day == day) dw = &w;
    if (dw && dw->code.ok) wxIcon(pl::skyOf(dw->code.v), false, cx, gy + 70, 40, bg);
    else text("--", cx, gy + 70, J20, C_LINE, Datum::middle_center);
    if (dw && (dw->tmaxX10.ok || dw->tminX10.ok)) {
      const std::string hi = tempText(dw->tmaxX10, 0), lo = tempText(dw->tminX10, 0);
      const int hw = textW(hi, B9), sw = textW("/", B9) + 4, lw2 = textW(lo, B9);
      const int tx0 = cx - (hw + sw + lw2) / 2;
      text(hi, tx0, gy + 106, B9, C_LOSS);
      text("/", tx0 + hw + 2, gy + 106, B9, C_DIM);
      text(lo, tx0 + hw + sw, gy + 106, B9, C_BLUE);
    }
    if (dw && dw->pop.ok) text(std::to_string(dw->pop.v) + "%", cx, gy + 128, B9, C_DIM, Datum::middle_center);
    // お気に入りチームの試合（相手のアイコンと、開始時刻か結果）。無ければリーグの試合数
    g->fillRect(x + 10, gy + 144, cwid - 20, 1, C_LINE);
    if (fmch) {
      const bool home = fmch->homeId == fav;
      logo(espnOf(home ? fmch->awayId : fmch->homeId), 26, x + 8, gy + 156);
      const NowScore ns = nowScore(*fmch);
      if (ns.ok) {
        const int mine = home ? ns.hs : ns.as, opp = home ? ns.as : ns.hs;
        snprintf(buf, sizeof buf, "%d-%d", mine, opp);
        text(buf, x + cwid - 8, gy + 170, B9, ns.playing ? C_ACCENT : mine > opp ? C_WIN : mine < opp ? C_LOSS : C_TEXT, Datum::middle_right);
      } else if (fmch->utc.ok) {
        text(pl::fmtJst(fmch->utc.v, 1), x + cwid - 8, gy + 170, B9, C_TEXT, Datum::middle_right);
      }
    } else if (it != days.end()) {
      text(std::to_string(it->second.count) + "試合", cx, gy + 169, J20, C_DIM, Datum::middle_center);
    }
    // 日を押すと、日程タブでその日の試合を開く
    gBtns.push_back({x, gy, cwid, chh, [day, yy, mm]() {
                       gTab = T_CAL;
                       gCalY = yy;
                       gCalM = mm;
                       gSelDay = day;
                     }});
  }

  // 右下: 順位表の抜粋と、得点ランキングの上位（押すと順位表タブへ）
  const int by = CY + wh + 12, bh = CB - by, pw = (rw - 12) / 2;
  const int rh = 50, ry0 = by + 48;
  {
    card(rx, by, pw, bh, C_CARD, 24);
    label(std::string("順位表"), rx + 20, by + 26);
    text(fav ? "お気に入りの前後" : "上位", rx + pw - 26, by + 26, J20, C_LINE, Datum::middle_right);
    const std::vector<pl::StandingRow>& rows = d.standings.data.rows;
    const int n = static_cast<int>(rows.size());
    if (!d.standings.ok() || n == 0) {
      const Ph ph = phFor(d.standings.st);
      text(ph.wide, rx + pw / 2, by + bh / 2, J24, ph.color, Datum::middle_center);
    } else {
      // お気に入りチームが真ん中に来るように5チームを選ぶ
      int at = 0;
      for (int i = 0; i < n; ++i)
        if (fav && rows[i].teamId == fav) at = i;
      const int from = std::max(0, std::min(n - 5, at - 2));
      for (int i = from; i < std::min(n, from + 5); ++i) {
        const pl::StandingRow& r = rows[i];
        const int y = ry0 + (i - from) * rh;
        const bool mine = fav && r.teamId == fav;
        g->fillRect(rx + 12, y, pw - 24, rh - 4, mine ? mix(C_CARD2, C_ACCENT, 22) : C_CARD2);
        if (mine) g->fillRect(rx + 12, y, 4, rh - 4, C_ACCENT);
        if (r.pos.ok) text(std::to_string(r.pos.v), rx + 40, y + 23, B12, mine ? C_ACCENT : C_TEXT, Datum::middle_center);
        const pl::Team* t = teamByFd(r.teamId);
        logo(t ? t->logoKey() : std::string(), 30, rx + 64, y + 8);
        OStr nm = r.team;
        if (t && !t->shortName.empty()) nm.set(t->shortName);
        strCell(nm, Ph{"--", "--", C_DIM}, rx + 98, y, pw - 98 - 84, rh - 4, 1, C_TEXT, 0);
        if (r.pts.ok) text(std::to_string(r.pts.v), rx + pw - 26, y + 23, B12, C_TEXT, Datum::middle_right);
      }
    }
    gBtns.push_back({rx, by, pw, bh, []() {
                       gTab = T_TABLE;
                       gTableMode = 0;
                     }});
  }
  {
    const int x0 = rx + pw + 12;
    card(x0, by, pw, bh, C_CARD, 24);
    label(std::string("得点ランキング"), x0 + 20, by + 26);
    const std::vector<pl::Leader>& ls = d.leaders.data.goals;
    if (!d.leaders.ok() || ls.empty()) {
      const Ph ph = phFor(d.leaders.st);
      text(d.leaders.ok() ? "まだ記録がありません" : ph.wide, x0 + pw / 2, by + bh / 2, J24, d.leaders.ok() ? C_DIM : ph.color,
           Datum::middle_center);
    } else {
      for (int i = 0; i < std::min<int>(5, ls.size()); ++i) {
        const pl::Leader& l = ls[i];
        const int y = ry0 + i * rh;
        g->fillRect(x0 + 12, y, pw - 24, rh - 4, C_CARD2);
        text(std::to_string(i + 1), x0 + 36, y + 23, B12, i == 0 ? C_ACCENT : C_DIM, Datum::middle_center);
        logo(l.teamEspnId, 30, x0 + 58, y + 8);
        strCell(l.name, Ph{"--", "--", C_DIM}, x0 + 92, y, pw - 92 - 70, rh - 4, 1, C_TEXT, 0);
        if (l.value.ok) text(std::to_string(l.value.v), x0 + pw - 26, y + 23, B12, C_ACCENT, Datum::middle_right);
      }
    }
    gBtns.push_back({x0, by, pw, bh, []() {
                       gTab = T_TABLE;
                       gTableMode = 1;
                     }});
  }
}

// ---- ホーム ----（時計・天気・カレンダー。サッカーの試合が無い時期も、卓上カレンダーとして使える）
void drawHome() {
  drawChrome("");
  const int64_t now = nowEpoch();
  if (!now) {
    message("時刻を合わせています…");
    return;
  }
  drawDesk(now);
}

// ---- 順位表 ----
int gTableMode = 0;            // 0=チームの順位、1=得点ランキング、2=アシストランキング
int gTableScroll[3] = {0, 0, 0};

// 選手の成績ランキング（得点・アシスト）
void drawLeaders(int top, bool assists) {
  const Ph ph = phFor(d.leaders.st);
  std::vector<pl::Leader> rows = assists ? d.leaders.data.assists : d.leaders.data.goals;
  if (!d.leaders.ok()) rows.assign(10, pl::Leader{});  // 失敗時も枠を残す
  struct Col {
    const char* head;
    int w;
    int align;
  };
  // 文字の大きさ・行の高さ・左端の位置は、チームの順位の表と同じにする
  const Col cols[] = {{"順位", 86, 1}, {"選手", 436, 0}, {"チーム", 240, 0}, {"試合", 140, 1}, {"得点", 160, 1}, {"アシスト", 160, 1}};
  const int x0 = MX + 10, hh = 28, rh = 46;
  int x = x0;
  for (const Col& c : cols) {
    cell(c.head, x, top, c.w, hh, J20, C_DIM, c.align);
    x += c.w;
  }
  if (d.leaders.ok() && rows.empty()) {
    text("まだ記録がありません", CM, top + 160, J28, C_DIM, Datum::middle_center);
    return;
  }
  const pl::Team* ft = favTeam();
  const std::string favKey = ft ? ft->logoKey() : std::string();
  const int ay = top + hh + 2, ah = CB - ay;
  // 同じ数字の選手は同じ順位にする
  std::vector<int> ranks(rows.size(), 0);
  for (size_t i = 0; i < rows.size(); ++i)
    ranks[i] = (i == 0 || !rows[i].value.ok || !rows[i - 1].value.ok || rows[i].value.v != rows[i - 1].value.v) ? static_cast<int>(i) + 1
                                                                                                             : ranks[i - 1];
  const bool lok = d.leaders.ok();
  listDraw(MX, ay, CW, ah, gTableScroll[assists ? 2 : 1], static_cast<int>(rows.size()), rh, assists ? 3 : 2, [=](int i, int y) {
    const pl::Leader& r = rows[i];
    const int rank = ranks[i];
    int x = x0;
    const bool mine = !favKey.empty() && r.teamEspnId == favKey;
    g->fillRect(MX, y, CW, rh - 3, mine ? mix(C_CARD2, C_ACCENT, 22) : (i % 2 ? C_CARD : mix(C_CARD, C_DARK, 35)));
    g->fillRect(MX, y, 6, rh - 3, rank <= 3 && lok ? C_ACCENT : C_LINE);
    OInt rk;
    if (lok) rk.set(rank);
    intCell(rk, ph, x, y, 86, rh - 3, B18, C_TEXT, 1);
    x += 86;
    strCell(r.name, ph, x, y, 436, rh - 3, 2, mine ? C_ACCENT : C_TEXT, 0);
    x += 436;
    logo(r.teamEspnId, 34, x + 2, y + 4);
    strCell(r.teamAbbr, ph, x + 46, y, 190, rh - 3, 1, C_DIM, 0);
    x += 240;
    intCell(r.played, ph, x, y, 140, rh - 3, B12, C_DIM, 1);
    x += 140;
    intCell(r.goals, ph, x, y, 160, rh - 3, assists ? B12 : B18, assists ? C_DIM : C_TEXT, 1);
    x += 160;
    intCell(r.assists, ph, x, y, 160, rh - 3, assists ? B18 : B12, assists ? C_TEXT : C_DIM, 1);
  });
}

void drawTable() {
  drawChrome(gTableMode == 0 ? noteOf(d.standings) : noteOf(d.leaders));
  // 上: 表の切り替え
  {
    static const char* const kModes[3] = {"チームの順位", "得点ランキング", "アシストランキング"};
    const int g2 = 8, w = (CW - g2 * 2) / 3;
    for (int i = 0; i < 3; ++i)
      button(MX + i * (w + g2), CY - 6, w, 40, kModes[i], i == gTableMode, [i]() { gTableMode = i; }, J24);
  }
  const int top = CY + 42;
  if (gTableMode != 0) {
    drawLeaders(top, gTableMode == 2);
    return;
  }
  const Ph ph = phFor(d.standings.st);
  std::vector<pl::StandingRow> rows = d.standings.data.rows;
  const pl::League& lg = league();
  if (!d.standings.ok()) rows.assign(lg.teams, pl::StandingRow{});  // 失敗時もチーム数分の枠を残す
  if (rows.size() > 24) rows.resize(24);

  struct Col {
    const char* head;
    int w;
  };
  static const Col cols[] = {{"順位", 86}, {"チーム", 400}, {"試合", 90}, {"勝", 90},  {"分", 90},
                             {"負", 90},   {"得点", 90},    {"失点", 90}, {"得失", 98}, {"勝点", 98}};
  const int x0 = MX + 10, hh = 28, rh = 46;
  int x = x0;
  for (const Col& c : cols) {
    cell(c.head, x, top, c.w, hh, J20, C_DIM, c.w > 200 ? 0 : 1);
    x += c.w;
  }
  // 凡例（いちばん下に固定）
  const int ly = CB - 12;
  {
    int lx = MX + 10;
    auto legend = [&](uint16_t c, const char* t) {
      g->fillRect(lx, ly - 7, 14, 14, c);
      text(t, lx + 22, ly, J20, C_DIM);
      lx += 22 + textW(t, J20) + 28;
    };
    legend(C_ACCENT, "チャンピオンズリーグ圏");
    legend(C_BLUE, "ヨーロッパリーグ圏");
    if (lg.eclPos) legend(C_ACCENT2, "カンファレンスリーグ圏");
    if (lg.playoffPos) legend(C_WARN, "入れ替え戦");
    legend(C_LOSS, "降格圏");
  }
  const int fav = store::favorite();
  const int ay = top + hh + 2, ah = ly - 16 - ay;
  const pl::League lgc = lg;  // 行を描く処理に、写しで持たせる
  listDraw(MX, ay, CW, ah, gTableScroll[0], static_cast<int>(rows.size()), rh, 1, [=](int i, int y) {
    const pl::League& lg = lgc;
    const pl::StandingRow& r = rows[i];
    int x = x0;
    const bool isFav = fav && r.teamId == fav;
    g->fillRect(MX, y, CW, rh - 3, isFav ? mix(C_CARD2, C_ACCENT, 22) : (i % 2 ? C_CARD : mix(C_CARD, C_DARK, 35)));
    // 左端の色: 欧州カップ圏と降格圏
    if (r.pos.ok) {
      const int p = r.pos.v;
      const uint16_t zone = p <= lg.clTo ? C_ACCENT
                            : p == lg.elPos ? C_BLUE
                            : p == lg.eclPos ? C_ACCENT2
                            : p >= lg.relFrom ? C_LOSS
                            : p == lg.playoffPos ? C_WARN
                                                 : C_LINE;
      g->fillRect(MX, y, 6, rh - 3, zone);
    }
    x = x0;
    intCell(r.pos, ph, x, y, 86, rh - 3, B18, C_TEXT, 1);
    x += 86;
    logo(espnOf(r.teamId), 34, x + 2, y + 4);
    strCell(r.team, ph, x + 46, y, 354, rh - 3, 2, isFav ? C_ACCENT : C_TEXT, 0);
    x += 400;
    const OInt* vals[] = {&r.played, &r.won, &r.draw, &r.lost, &r.gf, &r.ga, &r.gd, &r.pts};
    const int ws[] = {90, 90, 90, 90, 90, 90, 98, 98};
    for (int k = 0; k < 8; ++k) {
      intCell(*vals[k], ph, x, y, ws[k], rh - 3, k == 7 ? B18 : B12, k == 7 ? C_TEXT : C_DIM, 1, k == 6);
      x += ws[k];
    }
  });
}


// ---- 日程（月間カレンダー）----
void drawCalendar() {
  drawChrome(noteOf(d.matches));
  const Ph ph = phFor(d.matches.st);
  const int fav = store::favorite();
  const int64_t now = nowEpoch();
  const int64_t today = now ? pl::jstDayOf(now) : -1;

  // 表示する月が未定なら、今日（時刻が未取得なら次の試合）の月にする
  if (!gCalY) {
    int64_t base = now;
    if (!base) {
      for (const pl::Match& m : d.matches.data)
        if (m.utc.ok && (!m.status.ok || m.status.v != "FINISHED")) {
          base = m.utc.v;
          break;
        }
    }
    if (base) {
      int dd, wd;
      pl::jstYmd(base, gCalY, gCalM, dd, wd);
    } else {
      gCalY = 2027;
      gCalM = 1;
    }
  }
  const int64_t first = pl::jstDayIndex(gCalY, gCalM, 1);
  const int dim = pl::daysInMonth(gCalY, gCalM);
  int fy, fm, fd, firstWd;
  pl::jstYmd(first * 86400 - 9 * 3600, fy, fm, fd, firstWd);

  // 日ごとの試合を集める
  struct Day {
    int count = 0;
    const pl::Match* favMatch = nullptr;
  };
  std::map<int64_t, Day> days;
  for (const pl::Match& m : d.matches.data) {
    if (!m.utc.ok) continue;
    Day& dy = days[pl::jstDayOf(m.utc.v)];
    dy.count++;
    if (fav && (m.homeId == fav || m.awayId == fav)) dy.favMatch = &m;
  }
  if (gSelDay < first || gSelDay >= first + dim) {
    // 選択日がこの月に無ければ、今日 → お気に入りの試合日 → 最初の試合日 → 1日 の順で選ぶ
    gSelDay = first;
    bool chosen = false;
    if (today >= first && today < first + dim) {
      gSelDay = today;
      chosen = true;
    }
    for (int i = 0; i < dim && !chosen; ++i) {
      auto it = days.find(first + i);
      if (it != days.end() && it->second.favMatch) {
        gSelDay = first + i;
        chosen = true;
      }
    }
    for (int i = 0; i < dim && !chosen; ++i)
      if (days.count(first + i)) {
        gSelDay = first + i;
        chosen = true;
      }
  }

  // 月の見出しと操作
  const int gx = MX, gw = 784, cwid = gw / 7;
  arrowButton(gx, CY, 56, 44, false, []() {
    if (--gCalM < 1) {
      gCalM = 12;
      --gCalY;
    }
    gSelDay = -1;
  });
  char title[32];
  snprintf(title, sizeof title, "%d年%d月", gCalY, gCalM);
  textB(title, gx + 180, CY + 22, J32, C_TEXT, Datum::middle_center);
  arrowButton(gx + 304, CY, 56, 44, true, []() {
    if (++gCalM > 12) {
      gCalM = 1;
      ++gCalY;
    }
    gSelDay = -1;
  });
  button(gx + 380, CY, 100, 44, "今日", false, []() {
    gCalY = 0;
    gSelDay = -1;
  });
  if (!d.matches.ok()) text(ph.wide, gx + gw - 4, CY + 22, J24, ph.color, Datum::middle_right);

  // 曜日
  static const char* kWd[7] = {"日", "月", "火", "水", "木", "金", "土"};
  const int wy = CY + 52;
  for (int i = 0; i < 7; ++i)
    cell(kWd[i], gx + i * cwid, wy, cwid, 26, J20, i == 0 ? C_LOSS : i == 6 ? C_BLUE : C_DIM, 1);

  // マス目（その月に必要な週の数だけ。5週で足りる月は、1マスが大きくなる）
  const int weeks = (firstWd + dim + 6) / 7;
  const int gy = wy + 28, chh = (CB - gy) / weeks;
  for (int i = 0; i < weeks * 7; ++i) {
    const int64_t day = first - firstWd + i;
    const bool inMonth = day >= first && day < first + dim;
    const int x = gx + (i % 7) * cwid, y = gy + (i / 7) * chh;
    int yy, mm, dd, wd;
    pl::jstYmd(day * 86400 - 9 * 3600, yy, mm, dd, wd);
    auto it = days.find(day);
    const pl::Match* fmch = it != days.end() ? it->second.favMatch : nullptr;

    // お気に入りチームの試合がある日は、結果で色を付ける
    uint16_t bg = inMonth ? C_CARD : mix(C_CARD, C_DARK, 60);
    uint16_t resCol = C_ACCENT2;
    bool done = false;
    int myGoals = 0, opGoals = 0;
    const NowScore ns = fmch ? nowScore(*fmch) : NowScore{};
    if (ns.ok) {
      done = true;
      const bool home = fmch->homeId == fav;
      myGoals = home ? ns.hs : ns.as;
      opGoals = home ? ns.as : ns.hs;
      resCol = myGoals > opGoals ? C_WIN : myGoals < opGoals ? C_LOSS : C_DRAW;
    }
    if (fmch && inMonth) bg = mix(C_CARD, resCol, 26);
    g->fillRect(x + 2, y + 2, cwid - 4, chh - 4, bg);
    if (fmch && inMonth) g->fillRect(x + 2, y + 2, cwid - 4, 4, resCol);
    if (day == today) g->drawRect(x + 2, y + 2, cwid - 4, chh - 4, C_TEXT);
    if (day == gSelDay) {
      g->drawRect(x + 1, y + 1, cwid - 2, chh - 2, C_ACCENT);
      g->drawRect(x + 2, y + 2, cwid - 4, chh - 4, C_ACCENT);
    }
    const bool hol = pl::jpHoliday(yy, mm, dd) != nullptr;
    const uint16_t numCol = !inMonth ? C_LINE : (wd == 0 || hol) ? C_LOSS : wd == 6 ? C_BLUE : C_TEXT;
    text(std::to_string(dd), x + 10, y + 20, B9, numCol);

    if (inMonth && fmch) {
      const bool home = fmch->homeId == fav;
      logo(espnOf(home ? fmch->awayId : fmch->homeId), 44, x + 7, y + chh - 50);
      text(home ? "H" : "A", x + cwid - 12, y + 20, B9, C_DIM, Datum::middle_right);
      if (done) {
        char sc[16];
        snprintf(sc, sizeof sc, "%d-%d", myGoals, opGoals);
        text(sc, x + cwid - 10, y + chh - 28, B12, C_TEXT, Datum::middle_right);
      } else if (fmch->utc.ok) {
        text(pl::fmtJst(fmch->utc.v, 1), x + cwid - 5, y + chh - 28, B9, C_TEXT, Datum::middle_right);
      }
    } else if (inMonth && it != days.end()) {
      text(std::to_string(it->second.count) + "試合", x + cwid - 10, y + chh - 20, J20, C_DIM, Datum::middle_right);
    }
    if (inMonth) gBtns.push_back({x, y, cwid, chh, [day]() { gSelDay = day; }});
  }

  // 右: 選んだ日の試合
  const int px = gx + gw + 16, pw = W - MX - px;
  card(px, CY, pw, CB - CY, C_CARD, 22);
  g->fillRect(px, CY, pw - 22, 4, C_ACCENT);
  text(pl::fmtJst(gSelDay * 86400 - 9 * 3600, 2), px + 18, CY + 32, J28, C_TEXT);
  std::vector<pl::Match> list;
  bool upcoming = false;  // 選んだ日の試合ではなく、そのあとの試合を出しているか
  for (const pl::Match& m : d.matches.data)
    if (m.utc.ok && pl::jstDayOf(m.utc.v) == gSelDay && list.size() < 10) list.push_back(m);
  if (!d.matches.ok()) list.assign(5, pl::Match{});  // 失敗時も枠を残す
  if (d.matches.ok()) text(std::to_string(list.size()) + "試合", px + pw - 30, CY + 32, J20, C_DIM, Datum::middle_right);
  if (d.matches.ok() && list.empty()) {
    // この日は試合が無い。空のままにせず、この日より後の試合を近い順に出す
    text("この日は試合がありません", px + 18, CY + 74, J20, C_DIM);
    for (const pl::Match& m : d.matches.data)
      if (m.utc.ok && pl::jstDayOf(m.utc.v) > gSelDay && list.size() < 8) list.push_back(m);
    if (list.empty()) return;
    label("このあとの試合", px + 14, CY + 112);
    upcoming = true;
  }
  const int ry0 = upcoming ? CY + 132 : CY + 62, rh = 54;
  for (size_t i = 0; i < list.size(); ++i) {
    const pl::Match& m = list[i];
    const int y = ry0 + static_cast<int>(i) * rh;
    const pl::LiveMatch* lv = liveFor(m);
    const NowScore ns = nowScore(m);
    const bool playing = lv && lv->state.ok && lv->state.v == "in";
    if (d.matches.ok()) gBtns.push_back({px + 8, y, pw - 16, rh - 4, [m]() { openMatchFd(m); }});
    const bool mine = fav && (m.homeId == fav || m.awayId == fav);
    g->fillRect(px + 8, y, pw - 16, rh - 4, mine ? mix(C_CARD2, C_ACCENT, 18) : C_CARD2);
    if (playing) g->fillRect(px + 8, y, 4, rh - 4, C_ACCENT);
    const pl::Team* ht = teamByFd(m.homeId);
    const pl::Team* at = teamByFd(m.awayId);
    const int cx = px + pw / 2, sw = 112, nw = pw / 2 - sw / 2 - 50;
    logo(ht ? ht->logoKey() : std::string(), 26, px + 16, y + 12);
    logo(at ? at->logoKey() : std::string(), 26, px + pw - 16 - 26, y + 12);
    // チーム名は3文字の略称。略称が無ければ名前、それも無ければ代わりの文字。
    OStr hn = m.home, an = m.away;
    if (ht && !ht->tla.empty()) hn.set(ht->tla);
    if (at && !at->tla.empty()) an.set(at->tla);
    strCell(hn, ph, px + 46, y, nw, rh - 4, 1, C_TEXT, 2);
    strCell(an, ph, cx + sw / 2 + 4, y, nw, rh - 4, 1, C_TEXT, 0);
    if (playing && lv->hs.ok && lv->as.ok) {
      // 試合中: いまのスコアと、その下に経過時間
      char sc[16];
      snprintf(sc, sizeof sc, "%d - %d", lv->hs.v, lv->as.v);
      text(sc, cx, y + 18, B12, C_ACCENT, Datum::middle_center);
      const std::string ck = lv->detail.ok && lv->detail.v == "HT" ? lv->detail.v
                             : lv->clock.ok ? lv->clock.v : lv->detail.ok ? lv->detail.v : std::string("LIVE");
      text(isAscii(ck) ? ck : std::string("LIVE"), cx, y + 39, B9, C_ACCENT, Datum::middle_center);
    } else if (!m.status.ok) {
      phCell(ph, cx - sw / 2, y, sw, rh - 4, 1);
    } else if (ns.ok || hasScore(m.status.v)) {
      if (ns.ok) {
        char sc[16];
        snprintf(sc, sizeof sc, "%d - %d", ns.hs, ns.as);
        cell(sc, cx - sw / 2, y, sw, rh - 4, B12, ns.playing ? C_ACCENT : C_TEXT, 1);
      } else {
        phCell(ph, cx - sw / 2, y, sw, rh - 4, 1);
      }
    } else if (m.status.v == "POSTPONED" || m.status.v == "CANCELLED" || m.status.v == "SUSPENDED") {
      cell(m.status.v == "POSTPONED" ? "延期" : m.status.v == "CANCELLED" ? "中止" : "中断", cx - sw / 2, y, sw, rh - 4,
           J20, C_FAIL, 1);
    } else if (m.utc.ok) {
      // このあとの試合は日付も出す（例: 1/3 02:30）
      cell(upcoming ? pl::fmtJst(m.utc.v, 0).substr(0, pl::fmtJst(m.utc.v, 0).find('(')) + " " + pl::fmtJst(m.utc.v, 1) : pl::fmtJst(m.utc.v, 1),
           cx - sw / 2, y, sw, rh - 4, B9, C_DIM, 1);
    }
  }
}

// ---- 選手 ----
uint16_t posColor(const std::string& p) {  // CB・LBなどの細かい表記も、GK/DF/MF/FWの色に分ける
  switch (pl::posGroup(p)) {
    case 0: return rgb(240, 170, 40);
    case 1: return C_BLUE;
    case 2: return C_WIN;
    case 3: return C_LOSS;
    default: return C_LINE;
  }
}

pl::Player gPx;       // 詳細を開いている選手
int gBioScroll = 0;   // 所属チームの一覧をどこまで進めたか
void openPlayerModal();
void openPlayer(const pl::Player& p) {
  gPx = p;
  gBioScroll = 0;
  if (!p.id.empty()) store::openPlayer(p.id);
  openPlayerModal();
}

int gTeamMode = 0;  // 0=概要（順位の推移・先発・次の相手）、1=選手の一覧

// チームの画面の部品: 節ごとの順位の折れ線。fav を太く、opp（次の相手。0なら無し）を細く描く
void drawTrend(int x, int y, int w, int h, int fav, int opp) {
  card(x, y, w, h, C_CARD, 24);
  label("順位の推移", x + 20, y + 24);
  if (!d.matches.ok()) {
    const Ph ph = phFor(d.matches.st);
    text(ph.wide, x + w / 2, y + h / 2, J24, ph.color, Datum::middle_center);
    return;
  }
  pl::RankTrend tr;
  pl::calcRankTrend(d.matches.data, tr);
  const std::vector<uint8_t>* mine = tr.of(fav);
  if (!tr.rounds || !mine) {
    text("まだ記録がありません", x + w / 2, y + h / 2, J24, C_DIM, Datum::middle_center);
    return;
  }
  const std::vector<uint8_t>* other = opp ? tr.of(opp) : nullptr;
  const pl::Team* ot = teamByFd(opp);
  const int n = std::max<int>(2, static_cast<int>(tr.teamIds.size()));
  const int span = std::max(tr.rounds, 8) - 1;  // 序盤は横に間延びしないよう、8節ぶんの幅を取る
  const int gx = x + 46, gy = y + 60, gw = w - 46 - 34, gh = h - 60 - 44;
  auto py = [&](int rank) { return gy + (rank - 1) * gh / (n - 1); };
  auto px = [&](int round) { return gx + (round - 1) * gw / span; };
  // 凡例
  if (other && ot) {
    const int lx = x + w - 20;
    text(ot->tla, lx, y + 24, B9, C_DIM, Datum::middle_right);
    g->fillRect(lx - textW(ot->tla, B9) - 30, y + 23, 22, 3, C_ACCENT2);
    text("次の相手", lx - textW(ot->tla, B9) - 38, y + 24, J20, C_DIM, Datum::middle_right);
  }
  // 出場圏と降格圏を薄く塗る
  const pl::League& lg = league();
  const int half = gh / (n - 1) / 2;
  if (lg.clTo >= 1 && lg.clTo < n) g->fillRect(gx - 6, py(1) - half, gw + 12, py(lg.clTo) - py(1) + half * 2, mix(C_CARD, C_BLUE, 14));
  if (lg.relFrom > 1 && lg.relFrom <= n) g->fillRect(gx - 6, py(lg.relFrom) - half, gw + 12, py(n) - py(lg.relFrom) + half * 2, mix(C_CARD, C_LOSS, 14));
  // 目盛り
  const uint16_t grid = mix(C_CARD, C_LINE, 55);
  for (int r : {1, 5, 10, 15, n}) {
    if (r > n || (r != n && n - r < 3 && r != 1)) continue;
    g->drawFastHLine(gx - 6, py(r), gw + 12, grid);
    text(std::to_string(r), gx - 14, py(r), B9, C_DIM, Datum::middle_right);
  }
  for (int r = 1; r <= tr.rounds; ++r)
    if (r == 1 || r % 5 == 0) text(std::to_string(r), px(r), gy + gh + 22, B9, C_DIM, Datum::middle_center);
  text("節", gx - 14, gy + gh + 22, J20, C_DIM, Datum::middle_right);
  // 折れ線
  auto line = [&](const std::vector<uint8_t>& v, uint16_t col, float thick) {
    for (int r = 2; r <= tr.rounds; ++r) g->drawWideLine(px(r - 1), py(v[r - 2]), px(r), py(v[r - 1]), thick, col);
  };
  if (other) line(*other, C_ACCENT2, 1.2f);
  line(*mine, C_ACCENT, 2.4f);
  if (tr.rounds <= 24)
    for (int r = 1; r < tr.rounds; ++r) g->fillSmoothCircle(px(r), py((*mine)[r - 1]), 3, C_ACCENT);
  // いまの順位
  const int cur = (*mine)[tr.rounds - 1], ex = px(tr.rounds), ey = py(cur);
  if (other) g->fillSmoothCircle(ex, py((*other)[tr.rounds - 1]), 4, C_ACCENT2);
  g->fillSmoothCircle(ex, ey, 8, C_ACCENT);
  g->fillSmoothCircle(ex, ey, 4, C_CARD);
  const bool below = ey - gy < 40;  // 上のほうにいるときは、点の下に書く
  {
    // 線と重なっても読めるよう、下地を敷く
    const std::string s = std::to_string(cur) + "位";
    const int tw = textW(s, J24), tx = std::min(ex + 14, x + w - 12), ty = ey + (below ? 28 : -28);
    g->fillRect(tx - tw - 6, ty - 14, tw + 12, 28, mix(C_CARD, C_DARK, 45));
    text(s, tx, ty, J24, C_TEXT, Datum::middle_right);
  }
}

// チームの画面の部品: 直近の試合の先発を、ピッチの上に並べる。選手を押すと詳細を開く
void drawPitch(int x, int y, int w, int h, const std::string& teamEspnId, const std::vector<pl::Player>& roster) {
  card(x, y, w, h, C_CARD, 24);
  label("先発", x + 20, y + 24);
  const bool mine = d.sheet.ok() && d.sheet.data.teamEspnId == teamEspnId && !teamEspnId.empty();
  if (!mine) {
    // 別のチームのものが残っている間は、読み込み中として扱う
    const Ph ph = phFor(d.sheet.ok() ? Status::NotLoaded : d.sheet.st);
    text(ph.wide, x + w / 2, y + h / 2, J24, ph.color, Datum::middle_center);
    return;
  }
  const pl::TeamSheet& sh = d.sheet.data;
  {
    std::string sub = sh.utc.ok ? pl::fmtJst(sh.utc.v, 2) : std::string();
    if (sh.opp.ok) sub += " " + pl::foldLatin(sh.opp.v) + "戦";
    text(sub, x + w - 30, y + 24, J20, C_DIM, Datum::middle_right);
    if (sh.formation.ok && isAscii(sh.formation.v)) text(sh.formation.v, x + 96, y + 25, B12, C_ACCENT);
  }
  // ピッチ（自陣が下）
  const int fx = x + 14, fy = y + 46, fw = w - 28, fh = h - 46 - 14;
  const uint16_t grass = mix(C_CARD2, rgb(0, 150, 90), 30), grass2 = mix(C_CARD2, rgb(0, 150, 90), 38);
  const uint16_t chalk = mix(grass, C_TEXT, 30);
  const int bands = 6;
  for (int i = 0; i < bands; ++i) g->fillRect(fx, fy + i * fh / bands, fw, (i + 1) * fh / bands - i * fh / bands, i % 2 ? grass2 : grass);
  clipTo(fx, fy, fw, fh);
  g->drawRect(fx, fy, fw, fh, chalk);
  g->drawCircle(fx + fw / 2, fy, fw * 16 / 100, chalk);                                   // センターサークル（上の辺がハーフウェーライン）
  g->drawRect(fx + fw * 22 / 100, fy + fh - fh * 20 / 100, fw * 56 / 100, fh * 20 / 100 + 1, chalk);  // ペナルティエリア
  g->drawRect(fx + fw * 37 / 100, fy + fh - fh * 8 / 100, fw * 26 / 100, fh * 8 / 100 + 1, chalk);    // ゴールエリア
  clipReset();
  const int rows = static_cast<int>(sh.rows.size());
  if (rows < 2) return;
  const int bottom = fy + fh - 34, top = fy + 30, step = (bottom - top) / (rows - 1);
  for (const pl::SheetPlayer& p : sh.players) {
    if (p.row < 0 || p.row >= rows) continue;
    const int n = std::max(1, sh.rows[p.row]);
    const int slot = n >= 4 ? fw / n : fw / (n + 1);
    const int cx = n >= 4 ? fx + slot * p.col + slot / 2 : fx + slot * (p.col + 1);
    const int cy = bottom - p.row * step - 8;
    g->fillSmoothCircle(cx, cy, 16, C_DARK);
    g->fillSmoothCircle(cx, cy, 14, p.row == 0 ? C_WARN : C_ACCENT);
    if (p.jersey.ok && isAscii(p.jersey.v)) text(p.jersey.v, cx, cy + 1, B9, C_DARK, Datum::middle_center);
    if (p.name.ok) {
      const std::string nm = pl::foldLatin(p.name.v);
      const int lim = std::min(slot, 110);
      clipTo(cx - lim / 2, cy + 16, lim, 20);
      // 長い名前は細い書体に落とす。それでも入りきらなければ左から詰めて、後ろを切る
      const Font f = !isAscii(nm) ? J20 : textW(nm, B9) > lim ? static_cast<Font>(&fonts::Font2) : B9;
      if (textW(nm, f) > lim) text(nm, cx - lim / 2, cy + 26, f, C_TEXT, Datum::middle_left);
      else text(nm, cx, cy + 26, f, C_TEXT, Datum::middle_center);
      clipReset();
    }
    for (const pl::Player& rp : roster)
      if (!p.id.empty() && rp.id == p.id) {
        gBtns.push_back({cx - 30, cy - 22, 60, 60, [rp]() { openPlayer(rp); }});
        break;
      }
  }
}

// チームの画面の部品: 次の試合と、その相手との過去の対戦
void drawRival(int x, int y, int w, int h, const std::string& teamEspnId, const pl::Match* next, int fav) {
  card(x, y, w, h, C_CARD, 24);
  label("次の試合", x + 20, y + 24);
  const bool mine = d.h2h.ok() && d.h2h.data.teamEspnId == teamEspnId && !teamEspnId.empty();
  const pl::HeadToHead blank;
  const pl::HeadToHead& hd = mine ? d.h2h.data : blank;
  // 相手と日時。直接対決のデータが無いときは、日程から出す
  std::string oppKey, when;
  OStr oppName;
  if (mine && !hd.oppEspnId.empty()) {
    oppKey = hd.oppEspnId;
    oppName = hd.opp;
    if (hd.nextUtc.ok) when = pl::fmtJst(hd.nextUtc.v, 0) + (hd.nextHome ? "  ホーム" : "  アウェー");
  } else if (next) {
    const bool home = next->homeId == fav;
    const pl::Team* ot = teamByFd(home ? next->awayId : next->homeId);
    oppKey = espnOf(home ? next->awayId : next->homeId);
    if (ot) oppName.set(ot->shortName.empty() ? ot->name : ot->shortName);
    if (next->utc.ok) when = pl::fmtJst(next->utc.v, 0) + (home ? "  ホーム" : "  アウェー");
  }
  if (oppKey.empty() && !oppName.ok) {
    const bool wait = !mine && !d.matches.ok();
    const Ph ph = phFor(d.matches.st);
    text(wait ? ph.wide : "予定なし", x + w / 2, y + h / 2, J24, wait ? ph.color : C_DIM, Datum::middle_center);
    return;
  }
  logo(oppKey, 48, x + 24, y + 48);
  strCell(oppName, Ph{"--", "--", C_DIM}, x + 84, y + 44, w - 100, 34, 2, C_TEXT, 0);
  text(when.empty() ? "--" : when, x + 90, y + 92, J20, C_DIM);

  const int n = static_cast<int>(hd.games.size());
  label(n ? "これまでの対戦（直近" + std::to_string(n) + "試合）" : std::string("これまでの対戦"), x + 20, y + 132);
  if (!mine) {
    const Ph ph = phFor(d.h2h.ok() ? Status::NotLoaded : d.h2h.st);
    text(ph.wide, x + w / 2, y + 132 + (h - 132) / 2, J24, ph.color, Datum::middle_center);
    return;
  }
  if (!n) {
    text("記録がありません", x + w / 2, y + 132 + (h - 132) / 2, J24, C_DIM, Datum::middle_center);
    return;
  }
  // 勝ち・分け・負けの数と、その割合の帯
  const int bx = x + 20, bw = w - 40, total = std::max(1, hd.won + hd.drawn + hd.lost);
  struct Seg {
    int v;
    const char* unit;
    uint16_t col;
  };
  const Seg segs[3] = {{hd.won, "勝", C_WIN}, {hd.drawn, "分", C_DRAW}, {hd.lost, "敗", C_LOSS}};
  int sx = bx;
  for (int i = 0; i < 3; ++i) {
    const int tx = bx + (i == 0 ? 0 : i == 1 ? bw / 2 : bw);
    const Datum dm = i == 0 ? Datum::middle_left : i == 1 ? Datum::middle_center : Datum::middle_right;
    textB(std::to_string(segs[i].v) + segs[i].unit, tx, y + 164, J24, segs[i].col, dm);
    const int sw = i == 2 ? bx + bw - sx : bw * segs[i].v / total;
    if (segs[i].v > 0) g->fillRect(sx, y + 182, sw, 6, segs[i].col);
    sx += bw * segs[i].v / total;
  }
  // 試合ごとの結果（新しい順）
  const int rh = 40, ry = y + 198, cx = x + w / 2 + 34;
  for (int i = 0; i < n && ry + (i + 1) * rh <= y + h - 4; ++i) {
    const pl::H2HGame& gm = hd.games[i];
    const int yy = ry + i * rh;
    const bool home = gm.homeEspnId == teamEspnId, scored = gm.hs.ok && gm.as.ok;
    int res = -1;  // 0=勝ち、1=分け、2=負け
    if (scored) {
      const int wn = gm.winner ? gm.winner : gm.hs.v == gm.as.v ? 0 : gm.hs.v > gm.as.v ? 1 : 2;
      res = wn == 0 ? 1 : (wn == 1) == home ? 0 : 2;
    }
    const uint16_t col = res == 0 ? C_WIN : res == 2 ? C_LOSS : C_DRAW;
    g->fillRect(x + 14, yy, w - 28, rh - 4, C_CARD2);
    g->fillRect(x + 14, yy, 4, rh - 4, col);
    int yr, mo, dy, wd;
    pl::jstYmd(gm.utc.v, yr, mo, dy, wd);
    char b[24];
    snprintf(b, sizeof b, "%04d/%02d/%02d", yr, mo, dy);
    text(b, x + 28, yy + (rh - 4) / 2, B9, C_DIM);
    const int my = yy + (rh - 4) / 2;
    if (gm.home.ok) text(pl::foldLatin(gm.home.v), cx - 38, my, B12, home ? C_TEXT : C_DIM, Datum::middle_right);
    if (gm.away.ok) text(pl::foldLatin(gm.away.v), cx + 38, my, B12, home ? C_DIM : C_TEXT, Datum::middle_left);
    if (scored) {
      snprintf(b, sizeof b, "%d - %d", gm.hs.v, gm.as.v);
      text(b, cx, my, B12, C_TEXT, Datum::middle_center);
      // 同点からPK戦で決まった試合
      if (gm.winner && gm.hs.v == gm.as.v) text("PK", x + w - 24, my, B9, col, Datum::middle_right);
    } else {
      text("--", cx, my, B12, C_LINE, Datum::middle_center);
    }
  }
}

void drawTeam() {
  drawChrome(noteOf(d.roster));
  const pl::Team* ft = favTeam();
  const int fav = store::favorite();
  if (!fav) {
    message("「設定」でお気に入りチームを選んでください");
    return;
  }
  const Ph ph = phFor(d.roster.st);
  std::vector<pl::Player> all = d.roster.data;
  if (!d.roster.ok()) all.assign(9, pl::Player{});  // 失敗時も枠を残す

  // 上: チームの成績のまとめ（順位表と日程から作る）
  const int hh = 150;
  card(MX, CY, CW, hh, C_CARD, 24);
  g->fillRect(MX, CY, 6, hh, C_ACCENT);
  logo(ft ? ft->logoKey() : std::string(), 100, MX + 34, CY + 25);
  OStr tn;
  if (ft) tn.set(ft->name);
  strCell(tn, ph, MX + 166, CY + 16, 330, 44, 2, C_TEXT, 0, true);

  const Ph sph = phFor(d.standings.st);
  const pl::StandingRow* row = nullptr;
  for (const pl::StandingRow& r : d.standings.data.rows)
    if (r.teamId == fav) row = &r;
  pl::StandingRow none;
  const pl::StandingRow& r = row ? *row : none;
  {
    // 勝・分・負、得点・失点
    char b[64];
    if (r.won.ok && r.draw.ok && r.lost.ok) {
      snprintf(b, sizeof b, "%d勝 %d分 %d敗", r.won.v, r.draw.v, r.lost.v);
      text(b, MX + 172, CY + 86, J24, C_TEXT);
    } else {
      phCell(sph, MX + 166, CY + 70, 240, 32, 0);
    }
    if (r.gf.ok && r.ga.ok) {
      snprintf(b, sizeof b, "得点 %d  失点 %d", r.gf.v, r.ga.v);
      text(b, MX + 172, CY + 120, J20, C_DIM);
    }
  }
  // 順位と勝ち点、試合数
  const int sx = MX + 500;
  struct Big {
    const char* head;
    const OInt* v;
    const char* unit;
  };
  const Big bigs[] = {{"順位", &r.pos, "位"}, {"勝ち点", &r.pts, ""}, {"試合", &r.played, ""}};
  for (int i = 0; i < 3; ++i) {
    const int x = sx + i * 112;
    text(bigs[i].head, x + 50, CY + 30, J20, C_DIM, Datum::middle_center);
    if (bigs[i].v->ok) {
      const std::string v = std::to_string(bigs[i].v->v);
      const int vw = textW(v, N56), uw = *bigs[i].unit ? textW(bigs[i].unit, J24) + 4 : 0;
      text(v, x + 50 - (vw + uw) / 2, CY + 88, N56, i == 0 ? C_ACCENT : C_TEXT);
      if (uw) text(bigs[i].unit, x + 50 - (vw + uw) / 2 + vw + 4, CY + 102, J24, C_DIM);
    } else {
      phCell(sph, x, CY + 62, 100, 52, 1);
    }
  }

  // 直近5試合と、次の試合
  const Ph mph = phFor(d.matches.st);
  std::vector<const pl::Match*> done;
  const pl::Match* next = nullptr;
  for (const pl::Match& m : d.matches.data) {
    if (m.homeId != fav && m.awayId != fav) continue;
    if (m.status.ok && m.status.v == "FINISHED" && m.hs.ok && m.as.ok) done.push_back(&m);
    else if (!next && m.status.ok && (m.status.v == "TIMED" || m.status.v == "SCHEDULED")) next = &m;
  }
  const int fx = MX + 852;
  text("直近5試合", fx, CY + 22, J20, C_DIM);
  if (!d.matches.ok()) {
    phCell(mph, fx, CY + 38, 300, 44, 0);
  } else {
    const int n = static_cast<int>(done.size()), from = std::max(0, n - 5);
    for (int i = from; i < n; ++i) {
      const pl::Match& m = *done[i];
      const bool home = m.homeId == fav;
      const int mine = home ? m.hs.v : m.as.v, opp = home ? m.as.v : m.hs.v;
      const uint16_t col = mine > opp ? C_WIN : mine < opp ? C_LOSS : C_DRAW;
      const int x = fx + (i - from) * 73;
      g->fillRect(x, CY + 38, 68, 46, mix(C_CARD2, col, 40));
      g->fillRect(x, CY + 80, 68, 4, col);
      logo(espnOf(home ? m.awayId : m.homeId), 24, x + 4, CY + 47);
      char sc[16];
      snprintf(sc, sizeof sc, "%d-%d", mine, opp);
      text(sc, x + 65, CY + 59, B9, C_TEXT, Datum::middle_right);
      gBtns.push_back({x, CY + 38, 68, 46, [m]() { openMatchFd(m); }});
    }
    if (done.empty()) text("まだ試合がありません", fx, CY + 60, J20, C_DIM);
  }
  // 得点力と守備力（2本の棒）
  {
    const pl::TeamGauge gg = d.standings.ok() ? pl::calcGauge(d.standings.data, fav) : pl::TeamGauge{};
    char v0[16] = "", v1[16] = "";
    if (gg.ok) {
      snprintf(v0, sizeof v0, "%d.%d", gg.gfX10 / 10, gg.gfX10 % 10);
      snprintf(v1, sizeof v1, "%d.%d", gg.gaX10 / 10, gg.gaX10 % 10);
    }
    struct Bar {
      const char* head;
      int pct;
      const char* value;
      uint16_t col;
    };
    // 得点力は1試合あたりの得点、守備力は1試合あたりの失点で表す。棒は、得点が多いほど・失点が少ないほど長い（リーグでいちばん多いチームの値を端とした割合）
    const Bar bars[2] = {{"平均得点", gg.attack, v0, C_ACCENT}, {"平均失点", gg.defense, v1, C_BLUE}};
    for (int i = 0; i < 2; ++i) {
      const int x = fx + i * 184, bw = 176;
      text(bars[i].head, x, CY + 108, J20, C_DIM);
      if (gg.ok) {
        text(bars[i].value, x + bw, CY + 107, B12, C_TEXT, Datum::middle_right);
      }
      g->fillRect(x, CY + 126, bw, 8, C_CARD2);
      if (gg.ok) g->fillRect(x, CY + 126, std::max(3, bw * bars[i].pct / 100), 8, bars[i].col);
    }
  }

  // 表示の切り替え
  const int ty = CY + hh + 8;
  {
    static const char* const kModes[2] = {"概要", "選手"};
    for (int i = 0; i < 2; ++i)
      button(MX + i * 208, ty, 200, 40, kModes[i], i == gTeamMode, [i]() { gTeamMode = i; }, J24);
  }
  const int py = ty + 48, phh = CB - py;
  if (gTeamMode == 0) {
    // 概要: 順位の推移、直近の先発、次の相手
    const std::string eid = ft ? ft->espnId : std::string();
    const int w1 = 400, w2 = 400, gap = 12, w3 = CW - w1 - w2 - gap * 2;
    const int opp = next ? (next->homeId == fav ? next->awayId : next->homeId) : 0;
    drawTrend(MX, py, w1, phh, fav, opp);
    drawPitch(MX + w1 + gap, py, w2, phh, eid, d.roster.ok() ? d.roster.data : std::vector<pl::Player>());
    drawRival(MX + w1 + w2 + gap * 2, py, w3, phh, eid, next, fav);
    return;
  }

  // 選手の一覧
  if (d.roster.ok()) text(std::to_string(all.size()) + "人", W - MX - 12, ty + 20, J20, C_DIM, Datum::middle_right);
  struct Col {
    const char* head;
    int w;
    int align;
  };
  static const Col cols[] = {{"背番号", 130, 1}, {"名前", 480, 0}, {"ポジション", 180, 1}, {"年齢", 150, 1}, {"国籍", 250, 0}};
  const int hy = py - 2, hdr = 28, rh = 46;
  int x = MX;
  for (const Col& c : cols) {
    cell(c.head, x, hy, c.w, hdr, J20, C_DIM, c.align);
    x += c.w;
  }
  const int ay = hy + hdr + 2, ah = CB - ay;
  listDraw(MX, ay, CW, ah, gSquadPage, static_cast<int>(all.size()), rh, 4, [=](int i, int y) {
    const pl::Player& p = all[i];
    int x = MX;
    g->fillRect(MX, y, CW, rh - 3, i % 2 ? C_CARD : mix(C_CARD, C_DARK, 35));
    x = MX;
    strCell(p.jersey, ph, x, y, 130, rh - 3, 2, C_ACCENT, 1);
    x += 130;
    strCell(p.name, ph, x, y, 480, rh - 3, 2, C_TEXT, 0);
    x += 480;
    if (p.pos.ok) {
      slant(x + 54, y + 7, 62, rh - 17, posColor(p.pos.v), 8);
      cell(pl::foldLatin(p.pos.v), x, y, 180, rh - 3, B9, C_DARK, 1);
    } else {
      phCell(ph, x, y, 180, rh - 3, 1);
    }
    x += 180;
    intCell(p.age, ph, x, y, 150, rh - 3, B18, C_TEXT, 1);
    x += 150;
    strCell(p.nation, ph, x, y, 250, rh - 3, 1, C_DIM, 0);
    g->fillTriangle(MX + CW - 26, y + rh / 2 - 9, MX + CW - 26, y + rh / 2 + 5, MX + CW - 18, y + rh / 2 - 2, C_LINE);  // 押せる印
  });
  if (d.roster.ok())
    gRowTap = [all](int i) {
      if (i < static_cast<int>(all.size())) openPlayer(all[i]);
    };
}

// ---- 選手の詳細の画面 ----（チームの画面で選手を押すと開く）
void drawModalHeader(const std::string& title);
void gModeNormal();
void drawPlayer() {
  drawModalHeader("選手の詳細");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gModeNormal(); });
  const pl::Player& p = gPx;
  const Ph none{"--", "--", C_DIM};
  const pl::Team* ft = favTeam();

  // 上: 背番号・名前・ポジション
  const int hh = 132;
  card(MX, CY, CW, hh, C_CARD, 24);
  g->fillRect(MX, CY, 6, hh, C_ACCENT);
  if (p.jersey.ok) text(p.jersey.v, MX + 86, CY + hh / 2 + 2, N56, C_ACCENT, Datum::middle_center);
  else text("--", MX + 86, CY + hh / 2, J32, C_DIM, Datum::middle_center);
  g->fillRect(MX + 160, CY + 24, 2, hh - 48, C_LINE);
  strCell(p.name, none, MX + 176, CY + 18, 760, 56, 3, C_TEXT, 0);
  int px = MX + 188;
  if (p.pos.ok) {
    slant(px, CY + 86, 70, 30, posColor(p.pos.v), 8);
    cell(pl::foldLatin(p.pos.v), px - 6, CY + 86, 82, 30, B12, C_DARK, 1);
    px += 96;
  }
  if (ft) {
    logo(ft->logoKey(), 34, px, CY + 84);
    text(ft->name, px + 44, CY + 101, J24, C_DIM);
  }
  logo(ft ? ft->logoKey() : std::string(), 100, W - MX - 130, CY + 16);

  // 左下: プロフィールと今季の成績
  const int by = CY + hh + 12, bh = CB - by, lw = 620;
  card(MX, by, lw, bh, C_CARD, 24);
  label("プロフィール", MX + 24, by + 26);
  struct Item {
    const char* head;
    std::string value;
    bool ok;
  };
  std::string birth = "--";
  if (p.birth.ok && p.birth.v.size() == 10)
    birth = p.birth.v.substr(0, 4) + "年" + std::to_string(atoi(p.birth.v.substr(5, 2).c_str())) + "月" +
            std::to_string(atoi(p.birth.v.substr(8, 2).c_str())) + "日";
  const Item items[] = {
      {"年齢", p.age.ok ? std::to_string(p.age.v) + "歳" : std::string("--"), p.age.ok},
      {"生年月日", birth, p.birth.ok},
      {"身長", p.heightCm.ok ? std::to_string(p.heightCm.v) + " cm" : std::string("--"), p.heightCm.ok},
      {"体重", p.weightKg.ok ? std::to_string(p.weightKg.v) + " kg" : std::string("--"), p.weightKg.ok},
      {"国籍", p.nation.ok ? pl::foldLatin(p.nation.v) : std::string("--"), p.nation.ok},
  };
  // 2列で並べ、最後の国籍は横いっぱいに使う（長い国名が入るように）
  for (int i = 0; i < 5; ++i) {
    const bool wide = i == 4;
    const int x = MX + 24 + (wide ? 0 : (i % 2) * 292), y = by + 50 + (i / 2) * 60, w = wide ? 572 : 280;
    g->fillRect(x, y, w, 52, C_CARD2);
    text(items[i].head, x + 14, y + 26, J20, C_DIM);
    const std::string& v = items[i].value;
    const Font f = isAscii(v) ? B18 : J24;
    clipTo(x + 104, y, w - 110, 52);
    text(v, x + w - 12, y + 26, textW(v, f) > w - 120 ? J20 : f, items[i].ok ? C_TEXT : C_LINE, Datum::middle_right);
    clipReset();
  }
  const int sy = by + 50 + 3 * 60 + 14;
  label(std::string("今季の成績（") + league().name + "）", MX + 24, sy + 6);
  const bool gk = p.pos.ok && p.pos.v == "GK";
  struct Stat {
    const char* head;
    const OInt* v;
  };
  const Stat stats[] = {{"出場", &p.apps},
                        {gk ? "セーブ" : "得点", gk ? &p.saves : &p.goals},
                        {gk ? "失点" : "アシスト", gk ? &p.conceded : &p.assists},
                        {gk ? "途中出場" : "シュート", gk ? &p.subIns : &p.shots},
                        {"警告", &p.yellow},
                        {"退場", &p.red}};
  const int sw = (lw - 48 - 5 * 8) / 6, sh = bh - (sy + 26 - by) - 18;
  // 今季まだ出場していない選手は、成績そのものが届かない
  const bool noStats = !p.apps.ok && !p.goals.ok && !p.yellow.ok;
  if (noStats) {
    g->fillRect(MX + 24, sy + 26, lw - 48, sh, C_CARD2);
    text(p.id.empty() ? "成績は取得できません" : "今季の出場記録はありません", MX + lw / 2, sy + 26 + sh / 2, J24, C_DIM, Datum::middle_center);
  }
  for (int i = 0; i < 6 && !noStats; ++i) {
    const int x = MX + 24 + i * (sw + 8), y = sy + 26;
    g->fillRect(x, y, sw, sh, C_CARD2);
    text(stats[i].head, x + sw / 2, y + 22, J20, C_DIM, Datum::middle_center);
    if (stats[i].v->ok)
      text(std::to_string(stats[i].v->v), x + sw / 2, y + 22 + (sh - 22) / 2, B24, i == 1 && !gk ? C_ACCENT : C_TEXT, Datum::middle_center);
    else
      text("--", x + sw / 2, y + 22 + (sh - 22) / 2, J24, C_LINE, Datum::middle_center);
  }

  // 右下: これまでの所属チーム
  const int rx = MX + lw + 12, rw = W - MX - rx;
  card(rx, by, rw, bh, C_CARD, 24);
  label("これまでの所属チーム", rx + 24, by + 26);
  const bool mine = d.bioId == p.id && !p.id.empty();
  const pl::Result<pl::PlayerBio> blank;
  const pl::Result<pl::PlayerBio>& res = mine ? d.bio : blank;
  if (p.id.empty()) {
    text("この選手の所属歴は取得できません", rx + rw / 2, by + bh / 2, J24, C_DIM, Datum::middle_center);
  } else if (!res.ok()) {
    const Ph ph = phFor(res.st);
    text(ph.wide, rx + rw / 2, by + bh / 2, J24, ph.color, Datum::middle_center);
  } else if (res.data.history.empty()) {
    text("記録がありません", rx + rw / 2, by + bh / 2, J24, C_DIM, Datum::middle_center);
  } else {
    const std::vector<pl::Stint> hist = res.data.history;
    const int ly = by + 46, lh = bh - 46 - 12, rh = 52;
    listDraw(rx + 12, ly, rw - 24, lh, gBioScroll, static_cast<int>(hist.size()), rh, 6, [=](int i, int y) {
      const pl::Stint& t = hist[i];
      const int x = rx + 12, w = rw - 24;
      g->fillRect(x, y, w, rh - 4, t.current ? mix(C_CARD2, C_ACCENT, 16) : C_CARD2);
      g->fillRect(x, y, 4, rh - 4, t.national ? C_ACCENT2 : t.current ? C_ACCENT : C_LINE);
      OStr nm;
      nm.set(t.team);
      int nx = x + 16;
      if (t.national) {
        slant(nx, y + 12, 52, 24, C_ACCENT2, 6);
        cell("代表", nx - 4, y + 12, 60, 24, J20, C_DARK, 1);
        nx += 66;
      }
      const Font sf = isAscii(t.seasons) ? B9 : J20;
      const int tw = std::min(textW(t.seasons, sf) + 28, 360);
      strCell(nm, Ph{"--", "--", C_DIM}, nx - 6, y, x + w - tw - nx, rh - 4, 1, C_TEXT, 0);
      clipTo(x + w - tw, y, tw - 8, rh - 4);
      text(t.seasons, x + w - 12, y + (rh - 4) / 2, sf, C_DIM, Datum::middle_right);
      clipReset();
    });
  }
}

// ---- 試合の詳細の画面 ----
void drawMatch() {
  drawModalHeader("試合の詳細");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gModeNormal(); });
  const bool mine = d.detailKey == gMx.key;
  const pl::Result<pl::MatchStats> blank;
  const pl::Result<pl::MatchStats>& res = gMx.played && mine ? d.detail : blank;
  const Ph ph = phFor(res.st);
  const pl::MatchStats& s = res.data;

  // スコアは開いたときのままにせず、いま分かっているいちばん新しいものを出す
  const pl::LiveMatch* lv = matchLive();
  const bool playing = matchPlaying();
  {
    const NowScore ns = nowScore(gMx.fd);
    if (ns.ok) {
      gMx.hs.set(ns.hs);
      gMx.as.set(ns.as);
    }
    // 試合中に取ったスタッツの方が点が多ければ、そちらが新しい
    if (playing && res.ok() && s.hs.ok && s.as.ok && gMx.hs.ok && gMx.as.ok && s.hs.v + s.as.v > gMx.hs.v + gMx.as.v) {
      gMx.hs = s.hs;
      gMx.as = s.as;
    }
  }

  const int hh = 176;
  card(MX, CY, CW, hh, C_CARD, 24);
  g->fillRect(MX, CY, 6, hh, C_ACCENT);
  if (playing) {
    std::string ck = lv && lv->detail.ok && lv->detail.v == "HT" ? std::string("HT") : lv && lv->clock.ok ? lv->clock.v : std::string();
    if (!isAscii(ck)) ck.clear();
    pill("試合中" + (ck.empty() ? std::string() : " " + ck), CM, CY + 8, 30, C_ACCENT, C_DARK, J20);
  } else {
    pill(gMx.utc.ok ? pl::fmtJst(gMx.utc.v, 0) : std::string("--"), CM, CY + 8, 30, C_CARD2, C_TEXT, J20);
  }
  const Ph hph{"--", "--", C_DIM};
  drawHero({gMx.homeKey, gMx.awayKey, &gMx.home, &gMx.away, &gMx.hs, &gMx.as, gMx.played}, hph, MX, CW, CY + (hh - 120) / 2, N56);
  if (!gMx.played) {
    text("まだ始まっていない試合です", CM, CY + hh + 120, J32, C_DIM, Datum::middle_center);
    text("スタッツは、試合が終わると見られます。", CM, CY + hh + 170, J24, C_DIM, Datum::middle_center);
    return;
  }

  // 左右に伸びる比較バー
  const int y0 = CY + hh + 8, rh = 31, barW = 330, labW = 230, valW = 96;
  const int lx = CM - labW / 2, rx = CM + labW / 2;
  for (int i = 0; i < pl::kStatCount; ++i) {
    const int y = y0 + i * rh, cy = y + rh / 2;
    cell(pl::kStatDefs[i].label, lx, y, labW, rh, J20, C_DIM, 1);
    const OStr& hv = s.homeStat[i];
    const OStr& av = s.awayStat[i];
    const double h = hv.ok ? atof(hv.v.c_str()) : 0, a = av.ok ? atof(av.v.c_str()) : 0;
    const double sum = h + a;
    // ホーム（中央から左へ）
    if (hv.ok) {
      g->fillRect(lx - barW, cy - 5, barW, 10, C_CARD2);
      const int w = sum > 0 && av.ok ? static_cast<int>(barW * h / sum) : 0;
      g->fillRect(lx - w, cy - 5, w, 10, h >= a ? C_ACCENT : C_ACCENT2);
      cell(hv.v + pl::kStatDefs[i].unit, lx - barW - valW, y, valW, rh, B12, C_TEXT, 2);
    } else {
      phCell(ph, lx - barW - valW, y, barW + valW, rh, 2);
    }
    // アウェー（中央から右へ）
    if (av.ok) {
      g->fillRect(rx, cy - 5, barW, 10, C_CARD2);
      const int w = sum > 0 && hv.ok ? static_cast<int>(barW * a / sum) : 0;
      g->fillRect(rx, cy - 5, w, 10, a >= h ? C_ACCENT : C_ACCENT2);
      cell(av.v + pl::kStatDefs[i].unit, rx + barW, y, valW, rh, B12, C_TEXT, 0);
    } else {
      phCell(ph, rx, y, barW + valW, rh, 0);
    }
  }
  drawEvents(s.events, y0 + pl::kStatCount * rh + 4, 3, 30);
}

void openWifi();
void openApiKey();
void openReset();
void openUpdate();
void openCity();
void openStatus();
void gModeNormal();
extern store::WifiInfo gWifi;
template <class T>
std::string sourceText(const pl::Result<T>& r, bool fd, uint16_t& col) {
  col = C_FAIL;
  switch (r.last) {
    case Status::Ok: {
      col = r.backup ? C_WARN : C_ACCENT;
      const std::string when = r.updated ? " " + pl::fmtJst(r.updated, 1) + " 更新" : std::string();
      return std::string(r.backup ? "予備: " : "正常: ") + srcName(r.src) + when;
    }
    case Status::NotLoaded:
      col = C_DIM;
      return "読み込み中";
    case Status::NetworkError:
      if (r.http == pl::kHttpCertError) return "データ取得失敗（接続先の証明書を確認できない）";
      return "データ取得失敗（通信エラー）";
    case Status::HttpError:
      if (fd && r.http == 0) return "データ取得失敗（APIキー未設定）";
      if (fd && (r.http == 400 || r.http == 401 || r.http == 403))
        return "APIキーが無効か、プランの対象外（HTTP " + std::to_string(r.http) + "）";
      return "データ取得失敗（HTTP " + std::to_string(r.http) + "）";
    default:
      return "データ取得失敗（形式エラー）";
  }
}

void drawSettings() {
  drawChrome("");
  // リーグの切り替え
  {
    const int n = pl::kLeagueCount, g2 = 8, w = (CW - g2 * (n - 1)) / n;
    for (int i = 0; i < n; ++i)
      button(MX + i * (w + g2), CY - 6, w, 38, pl::kLeagues[i].name, i == store::league(), [i]() {
        if (i == store::league()) return;
        store::setLeague(i);
        gSquadPage = 0;
        gSelDay = -1;
        gCalY = 0;
      });
  }
  label("お気に入りチーム", MX + 4, CY + 48);
  const int gap = 8, cols = 4, bw = (CW - gap * (cols - 1)) / cols, bh = 54, y0 = CY + 62;
  const int fav = store::favorite();
  if (d.teams.ok()) {
    for (size_t i = 0; i < d.teams.data.size() && i < 20; ++i) {
      const pl::Team& t = d.teams.data[i];
      const int x = MX + static_cast<int>(i % cols) * (bw + gap), y = y0 + static_cast<int>(i / cols) * (bh + gap);
      const int id = t.id;
      const bool sel = id == fav;
      card(x, y, bw, bh, sel ? mix(C_CARD2, C_ACCENT, 30) : C_CARD, 14);
      if (sel) g->fillRect(x, y, 6, bh, C_ACCENT);
      logo(t.logoKey(), 44, x + 16, y + 5);
      OStr nm;
      nm.set(t.shortName);
      strCell(nm, Ph{"", "", C_DIM}, x + 72, y, bw - 80, bh, 1, C_TEXT, 0);
      gBtns.push_back({x, y, bw, bh, [id]() {
                         store::setFavorite(id);
                         gSquadPage = 0;
                         gSelDay = -1;
                       }});
    }
  } else {
    const Ph ph = phFor(d.teams.st);
    text(ph.wide, CM, y0 + 140, J32, ph.color, Datum::middle_center);
  }

  // 下: 設定の項目。それぞれ、今の状態を一言で出す。押すと、その項目の画面が開く
  const int sy = y0 + 5 * (bh + gap) + 8;
  label("設定", MX + 4, sy + 14);
  store::wifiInfo(gWifi);
  store::ApiKeyInfo ak;
  store::apiKeyInfo(ak);
  store::UpdateInfo up;
  store::updateInfo(up);
  const bool avail = up.phase == store::UpdatePhase::Available;
  int bad = 0;  // 予備で表示中か、取得に失敗している項目の数
  for (pl::Status st : {d.standings.st, d.live.st, d.matches.st, d.weather.st})
    if (st != Status::Ok && st != Status::NotLoaded) ++bad;
  if (store::favorite() && d.roster.st != Status::Ok && d.roster.st != Status::NotLoaded) ++bad;
  const int backups = (d.standings.backup ? 1 : 0) + (d.matches.backup ? 1 : 0) + (d.roster.backup ? 1 : 0);
  const int city = std::max(0, std::min(pl::kCityCount - 1, d.city));
  struct Tile {
    const char* title;
    std::string value;
    uint16_t color;
    std::function<void()> fn;
  };
  const Tile tiles[6] = {
      {"Wi-Fi", d.wifi ? gWifi.ssid + " に接続中" : gWifi.hasSaved ? gWifi.ssid + " に未接続" : std::string("未設定"),
       d.wifi ? C_ACCENT : C_FAIL, []() { openWifi(); }},
      {"APIキー", ak.set ? "設定済み" + (ak.tail.empty() ? std::string() : "（末尾 " + ak.tail + "）") : std::string("未設定（予備のデータで表示）"),
       ak.set ? C_ACCENT : C_WARN, []() { openApiKey(); }},
      {"天気の地域", pl::kCities[city].name, C_TEXT, []() { openCity(); }},
      {"ソフトウェアの更新", avail ? "新しい版 " + up.latest + " があります" : "今の版 " + up.current, avail ? C_ACCENT : C_DIM,
       []() { openUpdate(); }},
      {"データの状態", bad ? std::to_string(bad) + " 件が取得失敗" : backups ? std::to_string(backups) + " 件を予備で表示中" : std::string("すべて正常"),
       bad ? C_FAIL : backups ? C_WARN : C_ACCENT, []() { openStatus(); }},
      {"初期化", "保存した内容をすべて消す", C_DIM, []() { openReset(); }},
  };
  const int tg = 10, tw3 = (CW - tg * 2) / 3, th3 = (CB - (sy + 30) - tg) / 2;
  for (int i = 0; i < 6; ++i) {
    const int x = MX + (i % 3) * (tw3 + tg), y = sy + 30 + (i / 3) * (th3 + tg);
    card(x, y, tw3, th3, C_CARD, 16);
    g->fillRect(x, y, 5, th3, i == 3 && avail ? C_ACCENT : C_ACCENT2);
    textB(tiles[i].title, x + 22, y + 30, J28, C_TEXT);
    clipTo(x + 22, y + th3 / 2, tw3 - 60, th3 / 2);
    text(tiles[i].value, x + 22, y + th3 - 26, J20, tiles[i].color);
    clipReset();
    text(">", x + tw3 - 24, y + th3 / 2, B18, C_LINE, Datum::middle_center);
    gBtns.push_back({x, y, tw3, th3, tiles[i].fn});
  }
}

// ---- データの状態 ----（どのデータを、どこから、いつ取ったか）
void drawModalHeader(const std::string& title);
void drawStatus() {
  drawModalHeader("データの状態");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gModeNormal(); });
  card(MX, CY, CW, CB - CY, C_CARD, 24);
  int y = CY + 44;
  auto line = [&](const std::string& name, const std::string& value, uint16_t c) {
    text(name, MX + 40, y, J24, C_DIM);
    text(value, MX + 320, y, J24, c);
    g->fillRect(MX + 28, y + 28, CW - 56, 1, C_LINE);
    y += 58;
  };
  uint16_t c;
  std::string s;
  store::wifiInfo(gWifi);
  line("Wi-Fi", d.wifi ? gWifi.ssid + " に接続中" : gWifi.hasSaved ? gWifi.ssid + " に未接続" : std::string("未設定"),
       d.wifi ? C_ACCENT : C_FAIL);
  s = sourceText(d.standings, true, c);
  line("順位表", s, c);
  s = sourceText(d.matches, true, c);
  line("日程", s, c);
  s = sourceText(d.live, false, c);
  line("ライブ", s, c);
  if (store::favorite()) {
    s = sourceText(d.roster, false, c);
    line("選手", s, c);
  }
  line("チームの対応づけ", std::to_string(d.espnMapped) + " / " + std::to_string(d.teams.data.size()) + "（football-data.org と ESPN）",
       d.teams.ok() && d.espnMapped == static_cast<int>(d.teams.data.size()) ? C_ACCENT : C_FAIL);
  s = sourceText(d.weather, false, c);
  line(std::string("天気（") + pl::kCities[std::max(0, std::min(pl::kCityCount - 1, d.city))].name + "）", s, c);
  store::SdInfo sd;
  store::sdInfo(sd);
  if (sd.present) {
    store::PlayerSync ps;
    store::playerSync(ps);
    const std::string n = std::to_string(ps.saved) + "人ぶんを保存";
    line("選手の所属歴", ps.done ? n + "（5リーグすべて）" : n + "（" + pl::kLeagues[std::max(0, std::min(pl::kLeagueCount - 1, ps.league))].name + "を収集中）",
         ps.done ? C_ACCENT : C_TEXT);
  }
  line("SDカード", sd.present ? "使用中（エンブレム " + std::to_string(sd.logos) + " 枚と、取得したデータを保存）" : std::string("なし（毎回ネットから取得）"),
       sd.present ? C_ACCENT : C_DIM);
}

// ---- Wi-Fi設定 ----
// 一覧（スキャン結果）→ キーボードでパスワード入力 → 接続、の順に進む全画面の設定。
enum Mode { M_NORMAL, M_WIFI, M_KEYS, M_RESET, M_UPDATE, M_CITY, M_MATCH, M_STATUS, M_PLAYER, M_RPTEAM };
bool gResetting = false;      // 初期化を実行中か（このあと再起動する）
int gMode = M_NORMAL;
store::WifiInfo gWifi;
int gWifiPage = 0;
std::string gWifiMsg;         // 一覧画面に出す結果の文
std::string gKbSsid, gKbText, gKbMsg;
int gKbLayer = 0;             // 0=小文字, 1=大文字, 2=記号
bool gKbShow = false;         // 入力した文字をそのまま表示するか
bool gKbForSsid = false;      // ネットワーク名を入力中か（false ならパスワード）
bool gKbForKey = false;       // football-data.org のAPIキーを入力中か
bool gConnWaiting = false, gConnSeenBusy = false;
uint32_t gConnT0 = 0, gWifiPollAt = 0;

void openWifi() {
  gMode = M_WIFI;
  gWifiPage = 0;
  gWifiMsg.clear();
  store::wifiInfo(gWifi);
  if (gWifi.nets.empty() && gWifi.phase != store::WifiPhase::Scanning) store::wifiScan();
  gDirty = true;
}

void openKeys(const std::string& ssid, bool forSsid) {
  gMode = M_KEYS;
  gKbSsid = ssid;
  gKbForSsid = forSsid;
  gKbForKey = false;
  gKbText.clear();
  gKbMsg.clear();
  gKbLayer = 0;
  gKbShow = forSsid;  // ネットワーク名は隠す必要が無い
}

// ---- 初期化 ----（確認の画面を挟む。押し間違いで消えないよう、実行のボタンは色を変えて離して置く）
void drawModalHeader(const std::string& title);
void openReset() {
  gMode = M_RESET;
  gDirty = true;
}

void drawReset() {
  drawModalHeader("初期化");
  const int cx = MX + 120, cw = CW - 240, cy = CY + 30, ch = 470;
  card(cx, cy, cw, ch, C_CARD, 28);
  g->fillRect(cx, cy, 6, ch, C_LOSS);
  if (gResetting) {
    text("初期化しています…", CM, cy + ch / 2 - 24, J40, C_TEXT, Datum::middle_center);
    text("終わると自動で再起動します。電源を切らないでください。", CM, cy + ch / 2 + 36, J24, C_DIM, Datum::middle_center);
    return;
  }
  text("本体に保存した内容をすべて消します", CM, cy + 56, J32, C_TEXT, Datum::middle_center);
  static const char* const kItems[] = {"Wi-Fiの接続先とパスワード", "football-data.org のAPIキー", "お気に入りチームと、表示中のリーグ",
                                       "保存した選手データ"};
  for (int i = 0; i < 4; ++i) {
    g->fillSmoothCircle(cx + 250, cy + 128 + i * 44, 5, C_LOSS);
    text(kItems[i], cx + 274, cy + 128 + i * 44, J24, C_TEXT);
  }
  text("元には戻せません。人に譲るときや、手放すときに使います。", CM, cy + 318, J24, C_WARN, Datum::middle_center);
  const int by = cy + 368, bw = 300, bh = 68;
  button(CM - 40 - bw, by, bw, bh, "キャンセル", false, []() { gMode = M_NORMAL; }, J28);
  g->fillRect(CM + 40, by, bw, bh, C_LOSS);
  cell("初期化する", CM + 40, by, bw, bh, J28, C_TEXT, 1);
  gBtns.push_back({CM + 40, by, bw, bh, []() {
                     gResetting = true;
                     gKbText.clear();
                     store::factoryReset();
                   }});
}

void gModeNormal() { gMode = M_NORMAL; }

// 画面の向きを決める（flip が true なら180度回転）。次の起動のために保存もする
void setFlip(bool flip) {
  if (flip == gFlip) return;
  gFlip = flip;
  gRot = gFlip ? 1 : 3;
  store::setFlipped(gFlip);
  M5.Display.setRotation(gRot);
  if (gUseCanvas && gPushRot >= 0) gCanvas.setRotation(gRot);
  gDirty = true;
}
void openStatus() {
  gMode = M_STATUS;
  gDirty = true;
}
void openMatchModal() {
  gMode = M_MATCH;
  gDirty = true;
}
void openPlayerModal() {
  gMode = M_PLAYER;
  gDirty = true;
}

// ---- 天気の地域 ----（都道府県庁のある都市から選ぶ）
void openCity() {
  gMode = M_CITY;
  gDirty = true;
}

void drawCity() {
  drawModalHeader("天気の地域");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gMode = M_NORMAL; });
  const int cols = 8, gap = 8, bw = (CW - gap * (cols - 1)) / cols, bh = 82, cur = store::city();
  for (int i = 0; i < pl::kCityCount; ++i)
    button(MX + (i % cols) * (bw + gap), CY + (i / cols) * (bh + gap), bw, bh, pl::kCities[i].name, i == cur,
           [i]() {
             store::setCity(i);
             gMode = M_NORMAL;
           },
           J28);
  text("予報は気象庁、今の気温と湿度は Open-Meteo.com のデータです（編集・加工して表示しています）。", CM, CB - 24, J20, C_DIM,
       Datum::middle_center);
}

// ---- ファームウェアの更新 ----（開くと新しい版があるかを確かめる。書き込みはボタンを押したときだけ）
store::UpdateInfo gUpd;
uint32_t gUpdPollAt = 0;

void openUpdate() {
  gMode = M_UPDATE;
  gDirty = true;
  store::updateInfo(gUpd);
  using store::UpdatePhase;
  if (gUpd.phase != UpdatePhase::Available && gUpd.phase != UpdatePhase::Downloading && gUpd.phase != UpdatePhase::Writing &&
      gUpd.phase != UpdatePhase::Done)
    store::updateCheck();
  store::updateInfo(gUpd);
}

void drawUpdate() {
  using store::UpdatePhase;
  drawModalHeader("ソフトウェアの更新");
  store::updateInfo(gUpd);
  const UpdatePhase ph = gUpd.phase;
  const bool busy = ph == UpdatePhase::Downloading || ph == UpdatePhase::Writing || ph == UpdatePhase::Done;
  if (!busy) button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gMode = M_NORMAL; });

  const int cx = MX + 120, cw = CW - 240, cy = CY + 30, ch = 470;
  card(cx, cy, cw, ch, C_CARD, 28);
  g->fillRect(cx, cy, 6, ch, ph == UpdatePhase::Failed ? C_LOSS : C_ACCENT);
  text("今の版", CM - 16, cy + 56, J24, C_DIM, Datum::middle_right);
  text(gUpd.current, CM + 16, cy + 56, J32, C_TEXT);
  g->fillRect(cx + 60, cy + 96, cw - 120, 2, C_LINE);

  const int my = cy + 170;      // 主な文
  const int ny = cy + 236;      // 補足の文
  const int by = cy + 368, bw = 300, bh = 68;
  auto retry = [&](const char* s) { button(CM - bw / 2, by, bw, bh, s, false, []() { store::updateCheck(); }, J28); };
  switch (ph) {
    case UpdatePhase::NotConfigured:
      text("更新の置き場所が設定されていません", CM, my, J32, C_DIM, Datum::middle_center);
      text("この本体は、Wi-Fi経由の更新を受け取らない設定です。", CM, ny, J24, C_DIM, Datum::middle_center);
      break;
    case UpdatePhase::Idle:
    case UpdatePhase::Checking:
      text("新しい版があるか確かめています…", CM, my, J32, C_TEXT, Datum::middle_center);
      break;
    case UpdatePhase::UpToDate:
      text("最新の版です", CM, my, J40, C_ACCENT, Datum::middle_center);
      retry("もう一度確かめる");
      break;
    case UpdatePhase::Available:
      text("新しい版 " + gUpd.latest + " があります", CM, my, J40, C_ACCENT, Datum::middle_center);
      text("1〜2分かかります。途中で20秒ほど画面が消え、終わると自動で再起動します。", CM, ny, J24, C_TEXT, Datum::middle_center);
      text("Wi-Fiの設定、APIキー、お気に入りはそのまま残ります。", CM, ny + 40, J24, C_DIM, Datum::middle_center);
      button(CM - 40 - bw, by, bw, bh, "あとで", false, []() { gMode = M_NORMAL; }, J28);
      button(CM + 40, by, bw, bh, "更新する", true, []() { store::updateStart(); }, J28);
      break;
    case UpdatePhase::Downloading: {
      text("新しい版 " + gUpd.latest + " を受信しています", CM, my, J32, C_TEXT, Datum::middle_center);
      const int bx = cx + 120, pw = cw - 240, py = ny + 4, pct = std::max(0, std::min(100, gUpd.percent));
      g->fillRect(bx, py, pw, 22, C_CARD2);
      g->fillRect(bx, py, pw * pct / 100, 22, C_ACCENT);
      text(std::to_string(pct) + "%", CM, py + 60, B24, C_TEXT, Datum::middle_center);
      text("電源を切らないでください。", CM, by + 34, J24, C_WARN, Datum::middle_center);
      break;
    }
    case UpdatePhase::Writing:
      text("本体に書き込みます", CM, my, J40, C_ACCENT, Datum::middle_center);
      text("書き込みの間、20秒ほど画面が消えます。故障ではありません。", CM, ny, J24, C_TEXT, Datum::middle_center);
      text("終わると画面が戻り、自動で再起動します。", CM, ny + 40, J24, C_DIM, Datum::middle_center);
      text("電源を切らないでください。", CM, by + 34, J24, C_WARN, Datum::middle_center);
      break;
    case UpdatePhase::Done:
      text("更新が終わりました", CM, my, J40, C_ACCENT, Datum::middle_center);
      text("再起動します…", CM, ny, J24, C_TEXT, Datum::middle_center);
      break;
    case UpdatePhase::Failed:
      text("更新できませんでした", CM, my, J32, C_TEXT, Datum::middle_center);
      text(gUpd.error.empty() ? std::string("原因不明") : gUpd.error, CM, ny, J24, C_FAIL, Datum::middle_center);
      text("今の版のまま使えます。", CM, ny + 40, J24, C_DIM, Datum::middle_center);
      retry("もう一度確かめる");
      break;
  }
}

// 書き込みの間は画面を消す（内蔵フラッシュへの書き込み中は、画面への絵の送り出しが途切れてちらつくため）
bool gUpdDark = false;
uint32_t gUpdWriteAt = 0;  // 書き込みの知らせを出した時刻（0 は書き込み中でない）
void applyBrightness() {
  const int64_t now = nowEpoch();
  const int hour = now ? static_cast<int>(((now + 9 * 3600) / 3600) % 24) : 12;
  const bool night = hour >= cfg::kNightFromHour && hour < cfg::kNightToHour;
  M5.Display.setBrightness(gUpdDark ? 0 : night ? cfg::kBrightNight : cfg::kBrightDay);
}
void updateScreenPower(store::UpdatePhase ph) {
  const uint32_t now = lgfx::millis();
  if (ph == store::UpdatePhase::Writing) {
    if (!gUpdWriteAt) gUpdWriteAt = now | 1;
    if (!gUpdDark && now - gUpdWriteAt >= cfg::kUpdateNoticeMs) {
      gUpdDark = true;
      applyBrightness();
    }
  } else {
    gUpdWriteAt = 0;
    if (gUpdDark) {
      gUpdDark = false;
      applyBrightness();
    }
  }
}

// 更新画面を開いている間、進み具合を画面に反映する
void pollUpdate() {
  if (gMode != M_UPDATE) {
    if (gUpdDark || gUpdWriteAt) updateScreenPower(store::UpdatePhase::Idle);
    return;
  }
  const uint32_t now = lgfx::millis();
  if (static_cast<int32_t>(now - gUpdPollAt) < 0) return;
  gUpdPollAt = now + 300;
  store::UpdateInfo u;
  store::updateInfo(u);
  if (u.phase != gUpd.phase || u.percent != gUpd.percent) gDirty = true;
  updateScreenPower(u.phase);
}

// APIキーの入力。Wi-Fiのパスワードと同じキーボードを使う。
void openApiKey() {
  gMode = M_KEYS;
  gKbForKey = true;
  gKbForSsid = false;
  gKbSsid.clear();
  gKbText.clear();
  gKbMsg.clear();
  gKbLayer = 0;
  gKbShow = true;  // 長い文字列を見ながら打てるよう、初めは表示しておく
  gDirty = true;
}

void startConnect(const std::string& ssid, const std::string& pass) {
  gKbSsid = ssid;
  gConnWaiting = true;
  gConnSeenBusy = false;
  gConnT0 = lgfx::millis();
  gKbMsg.clear();
  gWifiMsg.clear();
  store::wifiConnect(ssid, pass);
}

// 電波の強さを4本の棒で描く
void drawSignal(int x, int y, int rssi) {
  const int level = rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -78 ? 2 : 1;
  for (int i = 0; i < 4; ++i) {
    const int h = 8 + i * 7;
    g->fillRect(x + i * 11, y + 30 - h, 7, h, i < level ? C_ACCENT : C_LINE);
  }
}

// 鍵の印（パスワードが必要なネットワーク）
void drawLock(int x, int y, uint16_t col) {
  g->drawRoundRect(x + 3, y, 12, 14, 5, col);
  g->drawRoundRect(x + 4, y + 1, 10, 12, 4, col);
  g->fillRect(x, y + 8, 18, 13, col);
}

void drawModalHeader(const std::string& title) {
  g->fillRect(0, 0, W, H, bgAt(0));
  g->fillRect(0, 0, W, TOP, C_BAR);
  g->fillRect(0, TOP - 2, W, 2, C_LINE);
  slant(18, 22, 12, 32, C_ACCENT, 12);
  slant(36, 22, 5, 32, C_ACCENT2, 12);
  clipTo(72, 0, W - 72 - 420, TOP);
  textB(title, 72, TOP / 2 - 2, J32, C_TEXT);
  clipReset();
}

void drawWifi() {
  using store::WifiPhase;
  drawModalHeader("Wi-Fi設定");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gMode = M_NORMAL; });
  button(W - MX - 150 - 12 - 200, 14, 200, 48, "再スキャン", false, []() {
    gWifiMsg.clear();
    store::wifiScan();
  });

  // 現在の状態
  std::string st;
  uint16_t stCol = C_DIM;
  if (gConnWaiting || gWifi.phase == WifiPhase::Connecting) {
    st = "「" + gKbSsid + "」に接続しています…";
    stCol = C_ACCENT;
  } else if (!gWifiMsg.empty()) {
    st = gWifiMsg;
    stCol = C_FAIL;
  } else if (gWifi.phase == WifiPhase::Scanning) {
    st = "ネットワークを探しています…";
    stCol = C_ACCENT;
  } else if (d.wifi && gWifi.hasSaved) {
    st = "「" + gWifi.ssid + "」に接続中";
    stCol = C_ACCENT;
  } else if (gWifi.hasSaved) {
    st = "「" + gWifi.ssid + "」に接続できていません";
    stCol = C_FAIL;
  } else {
    st = "接続するネットワークを選んでください";
  }
  cell(st, MX, CY - 6, CW, 40, J24, stCol, 0);

  // 一覧
  const int rowsPerPage = 8, y0 = CY + 40, rh = 58;
  const int pages = std::max(1, static_cast<int>((gWifi.nets.size() + rowsPerPage - 1) / rowsPerPage));
  gWifiPage = std::min(std::max(gWifiPage, 0), pages - 1);
  if (gWifi.nets.empty()) {
    card(MX, y0, CW, rowsPerPage * rh - 4, C_CARD, 22);
    text(gWifi.phase == WifiPhase::Scanning ? "ネットワークを探しています…" : "ネットワークが見つかりませんでした",
         CM, y0 + rowsPerPage * rh / 2, J28, C_DIM, Datum::middle_center);
  }
  for (int i = 0; i < rowsPerPage; ++i) {
    const size_t idx = static_cast<size_t>(gWifiPage * rowsPerPage + i);
    if (idx >= gWifi.nets.size()) break;
    const store::WifiNet net = gWifi.nets[idx];
    const int y = y0 + i * rh;
    const bool cur = d.wifi && net.ssid == gWifi.ssid;
    g->fillRect(MX, y, CW, rh - 4, cur ? mix(C_CARD2, C_ACCENT, 22) : (i % 2 ? C_CARD : C_CARD2));
    if (cur) g->fillRect(MX, y, 6, rh - 4, C_ACCENT);
    drawSignal(MX + 24, y + 10, net.rssi);
    if (net.secure) drawLock(MX + 90, y + 16, C_DIM);
    const bool ascii = isAscii(net.ssid);
    cell(net.ssid, MX + 126, y, CW - 126 - 220, rh - 4, ascii ? B12 : J24, C_TEXT, 0);
    cell(cur ? "接続中" : net.secure ? "パスワードが必要" : "パスワードなし", W - MX - 220, y, 210, rh - 4, J20,
         cur ? C_ACCENT : C_DIM, 2);
    gBtns.push_back({MX, y, CW, rh - 4, [net]() {
                       if (gConnWaiting) return;
                       if (net.secure)
                         openKeys(net.ssid, false);
                       else
                         startConnect(net.ssid, "");
                     }});
  }

  // 下の操作
  const int by = y0 + rowsPerPage * rh + 8;
  arrowButton(MX, by, 64, 48, false, []() { gWifiPage = std::max(0, gWifiPage - 1); });
  char pg[32];
  snprintf(pg, sizeof pg, "%d / %d", gWifiPage + 1, pages);
  text(pg, MX + 128, by + 24, B12, C_TEXT, Datum::middle_center);
  arrowButton(MX + 192, by, 64, 48, true, []() { gWifiPage = gWifiPage + 1; });
  button(W - MX - 360, by, 360, 48, "一覧に無いネットワークを入力", false, []() {
    if (!gConnWaiting) openKeys("", true);
  });
}

// キーボードの1キー
void keyCap(int x, int y, int w, int h, const std::string& s, bool accent, std::function<void()> fn) {
  g->fillRect(x, y, w, h, accent ? C_ACCENT : C_CARD2);
  g->fillRect(x, y + h - 3, w, 3, accent ? mix(C_ACCENT, C_DARK, 35) : C_CARD);
  if (!s.empty()) cell(s, x, y, w, h - 2, isAscii(s) ? B18 : J24, accent ? C_DARK : C_TEXT, 1);
  gBtns.push_back({x, y, w, h, std::move(fn)});
}

void typeChar(char c) {
  const size_t maxLen = gKbForKey ? 64 : gKbForSsid ? 32 : 63;
  if (gKbText.size() < maxLen) gKbText.push_back(c);
  if (gKbLayer == 1) gKbLayer = 0;  // 大文字は1文字だけ
  gKbMsg.clear();
}

void drawKeys() {
  store::ApiKeyInfo ak;
  if (gKbForKey) store::apiKeyInfo(ak);
  drawModalHeader(gKbForKey ? "football-data.org のAPIキー" : gKbForSsid ? "ネットワーク名を入力" : "「" + gKbSsid + "」のパスワード");
  // APIキーは空でも押せる（空で保存すると、保存済みのキーを消す）
  const bool valid = gKbForKey ? (!gKbText.empty() || ak.set) : gKbForSsid ? !gKbText.empty() : gKbText.size() >= 8;
  button(W - MX - 170, 14, 170, 48, "キャンセル", false, []() {
    if (gConnWaiting) return;
    gKbText.clear();
    gMode = gKbForKey ? M_NORMAL : M_WIFI;
  });
  g->fillRect(W - MX - 170 - 12 - 200, 14, 200, 48, valid && !gConnWaiting ? C_ACCENT : C_CARD);
  cell(gKbForKey ? (gKbText.empty() ? "キーを消す" : "保存") : gKbForSsid ? "次へ" : "接続", W - MX - 170 - 12 - 200, 14, 200, 48,
       J24, valid && !gConnWaiting ? C_DARK : C_LINE, 1);
  if (valid && !gConnWaiting)
    gBtns.push_back({W - MX - 170 - 12 - 200, 14, 200, 48, []() {
                       if (gKbForKey) {
                         store::setApiKey(gKbText);
                         gKbText.clear();  // 入力したキーは画面側に残さない
                         gMode = M_NORMAL;
                       } else if (gKbForSsid) {
                         const std::string ssid = gKbText;
                         openKeys(ssid, false);
                       } else {
                         startConnect(gKbSsid, gKbText);
                       }
                     }});

  // 入力欄
  const int fy = CY + 4, fh = 84;
  g->fillRect(MX, fy, CW, fh, C_DARK);
  g->drawRect(MX, fy, CW, fh, C_LINE);
  g->fillRect(MX, fy + fh - 4, CW, 4, C_ACCENT);
  std::string shown;
  if (gKbShow) {
    shown = gKbText;
  } else {
    for (size_t i = 0; i < gKbText.size(); ++i) shown += "●";
  }
  const Font ff = gKbShow ? B18 : J28;
  const int tw = textW(shown, ff), maxW = CW - 180;
  clipTo(MX + 16, fy, maxW, fh);
  // 長くなったら末尾が見えるように右へ寄せる
  const int tx = tw > maxW - 20 ? MX + 16 + maxW - 20 - tw : MX + 22;
  text(shown, tx, fy + fh / 2 - 2, ff, C_TEXT);
  g->fillRect(tx + tw + 4, fy + 20, 3, fh - 44, C_ACCENT);
  clipReset();
  text(std::to_string(gKbText.size()) + "文字", W - MX - 20, fy + fh / 2 - 2, J20, C_DIM, Datum::middle_right);

  // 案内
  std::string msg;
  uint16_t msgCol = C_DIM;
  if (gConnWaiting) {
    msg = "接続しています…";
    msgCol = C_ACCENT;
  } else if (!gKbMsg.empty()) {
    msg = gKbMsg;
    msgCol = C_FAIL;
  } else if (gKbForKey) {
    msg = !gKbText.empty() ? "football-data.org から届いたキーを入力します（無料・有料とも同じ欄です）"
          : ak.set ? "新しいキーを入力すると置き換わります。空のまま「キーを消す」で、保存済みのキー（末尾 " + ak.tail + "）を消します"
                   : "football-data.org から届いたキーを入力します（無料・有料とも同じ欄です）";
  } else if (!gKbForSsid && gKbText.size() < 8) {
    msg = "パスワードは8文字以上です";
  }
  text(msg, MX + 6, fy + fh + 28, J24, msgCol);

  // キーボード
  static const char* const kLower[4] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
  static const char* const kUpper[4] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
  static const char* const kSymbol[4] = {"1234567890", "!@#$%^&*()", "-_=+[]{};:", "'\",./?\\"};
  static const char* const kSymbol3 = "|~`<>";  // 記号の残りは4段目の右側に置く
  const char* const* rows = gKbLayer == 0 ? kLower : gKbLayer == 1 ? kUpper : kSymbol;
  const int kw = 116, kh = 74, gap = 8, ky0 = H - 16 - (5 * kh + 4 * gap);
  for (int r = 0; r < 3; ++r) {
    const std::string keys = rows[r];
    const int n = static_cast<int>(keys.size());
    const int x0 = MX + (CW - (n * kw + (n - 1) * gap)) / 2;
    for (int i = 0; i < n; ++i) {
      const char c = keys[i];
      keyCap(x0 + i * (kw + gap), ky0 + r * (kh + gap), kw, kh, std::string(1, c), false, [c]() { typeChar(c); });
    }
  }
  {
    // 4段目: 大文字切り替え + 7キー + 1文字消す
    const int y = ky0 + 3 * (kh + gap), sw = 178;
    if (gKbLayer == 2) {
      // 記号のときは左端のキーも記号に使う
      const std::string keys = std::string(rows[3]);
      const std::string extra = kSymbol3;
      const int x0 = MX + sw + gap;
      for (int i = 0; i < 7; ++i) {
        const char c = keys[i];
        keyCap(x0 + i * (kw + gap), y, kw, kh, std::string(1, c), false, [c]() { typeChar(c); });
      }
      // 左端の幅を2つに分けて、残りの記号のうち2つを置く
      const int hw = (sw - gap) / 2;
      for (int i = 0; i < 2; ++i) {
        const char c = extra[i];
        keyCap(MX + i * (hw + gap), y, hw, kh, std::string(1, c), false, [c]() { typeChar(c); });
      }
    } else {
      keyCap(MX, y, sw, kh, gKbLayer == 1 ? "小文字" : "大文字", gKbLayer == 1, []() { gKbLayer = gKbLayer == 1 ? 0 : 1; });
      const std::string keys = rows[3];
      const int x0 = MX + sw + gap;
      for (int i = 0; i < 7; ++i) {
        const char c = keys[i];
        keyCap(x0 + i * (kw + gap), y, kw, kh, std::string(1, c), false, [c]() { typeChar(c); });
      }
    }
    keyCap(W - MX - sw, y, sw, kh, "1文字消す", false, []() {
      if (!gKbText.empty()) gKbText.pop_back();
      gKbMsg.clear();
    });
  }
  {
    // 5段目: 記号切り替え、（記号のときは残りの記号3つ）、空白、表示の切り替え
    const int y = ky0 + 4 * (kh + gap);
    keyCap(MX, y, 240, kh, gKbLayer == 2 ? "英字" : "記号", gKbLayer == 2, []() { gKbLayer = gKbLayer == 2 ? 0 : 2; });
    int sx = MX + 240 + gap, sw = CW - 240 - gap - gap - 232;
    if (gKbLayer == 2) {
      for (int i = 2; i < 5; ++i) {
        const char c = kSymbol3[i];
        keyCap(sx, y, kw, kh, std::string(1, c), false, [c]() { typeChar(c); });
        sx += kw + gap;
        sw -= kw + gap;
      }
    }
    keyCap(sx, y, sw, kh, "空白", false, []() { typeChar(' '); });
    if (!gKbForSsid)
      keyCap(W - MX - 232, y, 232, kh, gKbShow ? "文字を隠す" : "文字を表示", gKbShow, []() { gKbShow = !gKbShow; });
    else
      g->fillRect(W - MX - 232, y, 232, kh, C_CARD);
  }
}

// 接続の結果待ちと、設定画面を開いている間の状態の更新
void pollWifi() {
  if (gMode == M_NORMAL && !gConnWaiting) return;
  const uint32_t now = lgfx::millis();
  if (static_cast<int32_t>(now - gWifiPollAt) < 0) return;
  gWifiPollAt = now + 300;
  store::WifiInfo wi;
  store::wifiInfo(wi);
  if (wi.phase != gWifi.phase || wi.scanSeq != gWifi.scanSeq || wi.ssid != gWifi.ssid) gDirty = true;
  gWifi = wi;
  if (!gConnWaiting) return;
  if (wi.phase == store::WifiPhase::Connecting) gConnSeenBusy = true;
  const bool finished = wi.phase != store::WifiPhase::Connecting && (gConnSeenBusy || now - gConnT0 > 3000);
  if (!finished) return;
  gConnWaiting = false;
  gDirty = true;
  if (wi.phase == store::WifiPhase::Connected && wi.ssid == gKbSsid) {
    gKbText.clear();  // 入力したパスワードは画面側に残さない
    gMode = M_NORMAL;
  } else if (gMode == M_KEYS) {
    gKbMsg = "接続できませんでした。パスワードを確認してください。";
  } else {
    gWifiMsg = "「" + gKbSsid + "」に接続できませんでした";
  }
}

// ---- リプレイ ----（お気に入りチームの直近の試合を、ピッチの上で再生する）
// 両チームの先発22人をフォーメーションの持ち場に並べておき、シュートのたびに時計を止めて、
// 打った選手が実際のシュート位置へ動いてボールが飛ぶところを1つずつ見せる。
// 持ち場は試合前の配置で、試合中の実際の位置ではない（実際の位置が分かるのは、打った選手のその瞬間だけ）。
constexpr int RP_HH = 60;                    // 上の帯（スコア）の高さ
constexpr int RP_PX = MX, RP_PY = CY + RP_HH + 8, RP_PW = 716, RP_PH = 464;  // ピッチ
constexpr int RP_SX = RP_PX + RP_PW + 12, RP_SW = W - MX - RP_SX;            // 右の枠（数字とおもな出来事）
constexpr int RP_TY = RP_PY + RP_PH + 8, RP_TH = CB - RP_TY;                 // 下の「試合の流れ」
constexpr int RP_TX0 = MX + 104, RP_TX1 = W - MX - 24;                       // その左端と右端
constexpr int RP_MX = 22, RP_MY = 16;        // ピッチの絵の中の、線までの余白
constexpr int kRpSpeed = 240;                // 何も起きていない間、実時間1秒で進む試合内の秒数
constexpr uint32_t kRpShotMs = 1700;         // シュート1本を見せる時間
constexpr uint32_t kRpGoalMs = 5200;         // 得点の場面を見せる時間
constexpr uint32_t kRpMoveMs = 500;          // 選手が持ち場から打つ位置へ動く時間
constexpr uint32_t kRpFlyMs = 550;           // ボールが飛ぶ時間
constexpr uint32_t kRpCornerMs = 1100;        // コーナーキックのボールが、蹴られてから打つ選手に届くまで
constexpr uint32_t kRpCardMs = 1500;        // カード1枚を見せる時間
constexpr uint32_t kRpSubMs = 1500;         // 交代1人を見せる時間
constexpr uint32_t kRpScoreMs = 520;        // スコアの数字がめくれる時間
constexpr uint32_t kRpGlowMs = 1000;        // 得点のあと、ピッチの縁が光る時間
constexpr int kRpBin = 180;                  // 「試合の流れ」の棒1本ぶんの秒数

struct RpSlot {
  int x = 0, y = 0;  // ピッチの絵の中の位置
  std::string jersey, name, full;
  bool gk = false;
};
struct Replay {
  std::string key;       // どの試合を再生しているか
  float t = 0;           // 再生位置（試合内の秒）
  bool playing = false;  // 再生ボタンを押すまでは止めておく
  bool frozen = false;   // 確認用: 時間を進めない
  uint32_t lastMs = 0;
  int shown = 0;         // plays[0, shown) がもう起きた
  int scene = -1;        // シュートや得点の場面を見せている間は、その出来事の番号
  uint32_t sceneMs = 0;  // その場面の経過
  bool sceneScored = false;  // その場面の得点を、上のスコアに入れたか
  int actor = -1;        // その場面で動く選手（その側の並びの何番目か。見つからなければ -1）
  uint32_t endMs = 0;    // 最後まで再生し終えた時刻（0 は再生中）
  bool panelDirty = true;
  // 表示用メモリは2枚あり、1コマごとに入れ替わる。変わった範囲は、両方に行き渡るよう2コマ続けて写す
  int panelPush = 0;     // 右の枠を、あと何コマ写すか
  int pitchPush = 2;     // ピッチ全体を、あと何コマ写すか
  int tlPush = 2;        // 「試合の流れ」を、あと何コマ写すか
  int headPush = 0;      // 上の帯を、あと何コマ写すか
  bool headDirty = false;  // 上の帯（スコアとボタン）を描き直すか
  int tlHead = -1;       // 「試合の流れ」に描いてある、いまの位置の線の横位置
  M5Canvas spr;          // ピッチと選手、すでに起きたシュートの印
  bool sprOk = false, sprTried = false;
  int sprDrawn = -1;     // 印を何番目まで描いたか（-1 は芝から描き直す）
  uint32_t sprVer = 0;
  int sprState = -1;     // 絵に描いてある選手の状態（交代の数と、動いていて描いていない選手）
  uint32_t moveMs = 500;  // いまの場面で、ボールが打たれるまでの時間（コーナーキックからのときは長い）
  uint32_t scoreAt = 0;  // スコアが最後に変わった時刻（数字がめくれる動きに使う。0 は動かさない）
  int scoreSide = 0;     // そのとき点が入った側
  float bar[12][2];      // 右の枠の棒の、いま描いてある長さ（値が変わると、そこへ向かって伸び縮みする。負は未設定）
  uint32_t barMs = 0;
  bool barAnim = false;  // 棒がまだ動いている
  int barPush = 0;       // 棒の範囲を、あと何コマ写すか
  int settle = 0;        // 場面の動きが終わったあと、ピッチをあと何コマ写すか
  std::vector<RpSlot> line[2];  // いまピッチにいる選手（0=ホーム、1=アウェー）
  int lineSubs = -1;     // line に何人目の交代まで反映したか
};
Replay gRp;
bool gRpScrub = false;     // 「試合の流れ」を指でなぞっている間（再生は止めて、指の位置を追う）

int gRpSel = 0;            // 直近の試合のうち、何番目を見ているか（0 がいちばん新しい）
std::string gRpTeam;       // リプレイを見るチーム（ESPN側のID）。空ならお気に入りチーム
// いま見ているチームのID
std::string rpTeamId() {
  const pl::Team* ft = favTeam();
  if (!gRpTeam.empty()) return gRpTeam;
  return ft ? ft->espnId : std::string();
}
// そのチームのリプレイの入れ物（お気に入りは定期更新のもの、ほかは選んだときに取ったもの）
const pl::Result<std::vector<pl::MatchReplay>>& rpResult() {
  static const pl::Result<std::vector<pl::MatchReplay>> blank;
  const pl::Team* ft = favTeam();
  if (gRpTeam.empty() || (ft && ft->espnId == gRpTeam)) return d.replays;
  return d.otherReplayTeam == gRpTeam ? d.otherReplays : blank;
}
const pl::MatchReplay* rpData() {
  const std::string id = rpTeamId();
  const pl::Result<std::vector<pl::MatchReplay>>& r = rpResult();
  const std::vector<pl::MatchReplay>& v = r.data;
  if (id.empty() || !r.ok() || v.empty() || v[0].teamEspnId != id) return nullptr;
  if (gRpSel < 0 || gRpSel >= static_cast<int>(v.size())) gRpSel = 0;
  return &v[gRpSel];
}
void openRpTeam();
// チームを選ぶボタン（いま見ているチームのアイコン。押すと選ぶ画面が開く）
void rpTeamButton() {
  const int x = MX + 14, y = CY + 8, w = 62, h = RP_HH - 16;
  g->fillRect(x, y, w, h, C_CARD2);
  g->drawRect(x, y, w, h, C_LINE);
  logo(rpTeamId(), 32, x + 6, y + (h - 32) / 2);
  g->fillTriangle(x + 44, y + h / 2 - 4, x + 56, y + h / 2 - 4, x + 50, y + h / 2 + 4, C_TEXT);
  gBtns.push_back({x, y, w, h, []() { openRpTeam(); }});
}
// お気に入りチームを緑、相手を紫にする
uint16_t rpColor(const pl::MatchReplay& m, int side) {
  const bool favHome = m.homeEspnId == m.teamEspnId;
  return (side == 0) == favHome ? C_ACCENT : C_ACCENT2;
}
bool rpIsShot(pl::PlayKind k) { return k <= pl::PlayKind::Woodwork; }
// そのチームから見た位置（X=1000 が相手ゴール、Y は大きいほど左）を、ピッチの絵の中の位置にする。
// ホームが右へ攻める向きに固定し、アウェーは上下左右を反転させる
void rpMap(int side, int x, int y, int& px, int& py) {
  const int fx = side == 0 ? x : 1000 - x, fy = side == 0 ? 1000 - y : y;
  px = RP_MX + fx * (RP_PW - 2 * RP_MX) / 1000;
  py = RP_MY + fy * (RP_PH - 2 * RP_MY) / 1000;
}
void rpPoint(const pl::Play& p, bool end, int& px, int& py) { rpMap(p.side, end ? p.x2 : p.x, end ? p.y2 : p.y, px, py); }
const char* rpKindName(const pl::Play& p) {
  switch (p.kind) {
    case pl::PlayKind::Goal: return "ゴール";
    case pl::PlayKind::ShotOn: return p.penalty ? "PK（セーブ）" : "枠内シュート";
    case pl::PlayKind::ShotOff: return p.penalty ? "PK（失敗）" : "枠外シュート";
    case pl::PlayKind::ShotBlocked: return "ブロックされたシュート";
    case pl::PlayKind::Woodwork: return "ポスト直撃";
    case pl::PlayKind::Yellow: return "イエローカード";
    case pl::PlayKind::Red: return "レッドカード";
    case pl::PlayKind::Sub: return "交代";
    default: return "";
  }
}
std::string rpLastName(const std::string& full) {
  const size_t sp = full.rfind(' ');
  return sp == std::string::npos ? full : full.substr(sp + 1);
}

// いまピッチにいる22人を、持ち場に並べる（先発に、ここまでの交代を反映する）
void rpLineup(const pl::MatchReplay& m) {
  int subs = 0;
  const int n = std::min(gRp.shown, static_cast<int>(m.plays.size()));
  for (int i = 0; i < n; ++i)
    if (m.plays[i].kind == pl::PlayKind::Sub) ++subs;
  if (subs == gRp.lineSubs) return;
  gRp.lineSubs = subs;
  for (int side = 0; side < 2; ++side) {
    const pl::TeamSheet& sh = m.sheets[side];
    std::vector<RpSlot>& out = gRp.line[side];
    out.clear();
    const int rows = static_cast<int>(sh.rows.size());
    for (const pl::SheetPlayer& p : sh.players) {
      if (rows < 2 || p.row < 0 || p.row >= rows) continue;
      RpSlot s;
      // 自陣のゴール前（GK）からセンターライン手前（最前線）まで、列ごとに前へ
      const int cnt = std::max(1, sh.rows[p.row]);
      const int tx = 55 + p.row * 400 / (rows - 1), ty = 1000 - (p.col + 1) * 1000 / (cnt + 1);
      rpMap(side, tx, ty, s.x, s.y);
      s.jersey = p.jersey.ok ? p.jersey.v : std::string();
      s.name = p.name.ok ? p.name.v : std::string();
      s.full = p.full;
      s.gk = p.row == 0;
      out.push_back(s);
    }
  }
  for (int i = 0; i < n; ++i) {
    const pl::Play& p = m.plays[i];
    if (p.kind != pl::PlayKind::Sub || p.who.empty() || p.who2.empty()) continue;
    for (RpSlot& s : gRp.line[p.side]) {
      if (s.full != p.who2) continue;
      s.full = p.who;
      s.name = rpLastName(p.who);
      s.jersey.clear();
      for (const pl::SheetPlayer& b : m.sheets[p.side].bench)
        if (b.full == p.who) {
          if (b.jersey.ok) s.jersey = b.jersey.v;
          if (b.name.ok) s.name = b.name.v;
        }
      break;
    }
  }
}
int rpFindActor(const pl::Play& p) {
  const std::vector<RpSlot>& v = gRp.line[p.side];
  // オウンゴールは相手の選手が入れているので、動かす選手はいない
  if (p.ownGoal || p.who.empty()) return -1;
  for (size_t i = 0; i < v.size(); ++i)
    if (v[i].full == p.who) return static_cast<int>(i);
  return -1;
}

uint16_t rpGrass(int i) { return mix(C_CARD2, rgb(0, 150, 90), i % 2 ? 44 : 36); }
// その側の並びの中で、名前が一致する選手の番号（いなければ -1）
int rpSlotOf(int side, const std::string& full) {
  if (full.empty() || side < 0 || side > 1) return -1;
  const std::vector<RpSlot>& v = gRp.line[side];
  for (size_t i = 0; i < v.size(); ++i)
    if (v[i].full == full) return static_cast<int>(i);
  return -1;
}

bool rpIsCard(pl::PlayKind k) { return k == pl::PlayKind::Yellow || k == pl::PlayKind::Red; }
// ピッチの上で、止めて見せる出来事か（位置のあるシュート、選手の分かるカードと交代）
bool rpIsScene(const pl::Play& p) {
  if (rpIsShot(p.kind)) return p.hasPos;
  return (rpIsCard(p.kind) || p.kind == pl::PlayKind::Sub) && !p.who.empty();
}
uint32_t rpSceneLen(const pl::Play& p) {
  return p.kind == pl::PlayKind::Goal ? kRpGoalMs : rpIsCard(p.kind) ? kRpCardMs : p.kind == pl::PlayKind::Sub ? kRpSubMs : kRpShotMs;
}
bool rpCorner(const pl::MatchReplay& m, int idx, int& cx, int& cy);
// i 番目の出来事を、場面として見せ始める（その出来事の主役の選手を探す）
void rpBeginScene(const pl::MatchReplay& m, int i) {
  const pl::Play& p = m.plays[i];
  const bool sub = p.kind == pl::PlayKind::Sub;
  gRp.shown = sub ? i + 1 : i;  // 交代は、入った選手が持ち場にいる並びで探す
  rpLineup(m);
  gRp.actor = rpIsShot(p.kind) ? rpFindActor(p) : rpSlotOf(p.side, p.who);
  gRp.shown = i + 1;
  gRp.scene = i;
  gRp.sceneMs = 0;
  gRp.sceneScored = false;
  int kx, ky;
  gRp.moveMs = rpCorner(m, i, kx, ky) ? kRpCornerMs : kRpMoveMs;
}
// カードと交代を見せる位置: その選手の持ち場。選手が並びに見つからなければ、そのチームの陣地の中央
void rpEventPos(const pl::Play& p, int& x, int& y) {
  if (gRp.actor >= 0 && gRp.actor < static_cast<int>(gRp.line[p.side].size())) {
    x = RP_PX + gRp.line[p.side][gRp.actor].x;
    y = RP_PY + gRp.line[p.side][gRp.actor].y;
    return;
  }
  rpMap(p.side, 250, 500, x, y);
  x += RP_PX;
  y += RP_PY;
}
// 交代の選手が出入りする場所（下のタッチラインの、中央寄り）
void rpBenchPos(const pl::Play& p, int& x, int& y) {
  x = RP_PX + RP_PW / 2 + (p.side == 0 ? -80 : 80);
  y = RP_PY + RP_PH - RP_MY + 4;
}
// カードと交代の説明を出す枠の位置（選手の下。入らなければ上）
Rect rpEventLabelRect(const pl::Play& p, int x, int y) {
  const bool sub = p.kind == pl::PlayKind::Sub;
  const std::string head = p.clock + "  ";
  int tw = textW(head, B9) + textW(sub ? "交代" : rpKindName(p), J20);
  tw = std::max(tw, textW(pl::foldLatin(p.who), B12) + (sub ? 26 : 0));
  if (sub) tw = std::max(tw, textW(pl::foldLatin(p.who2), B9) + 26);
  tw += 28;
  const int th = sub ? 84 : 58;
  int bx = x - tw / 2, by = y + 28;
  if (by + th > RP_PY + RP_PH - 8) by = y - 50 - th;
  if (sub) {
    // 交代の選手は下のタッチラインとの間を動くので、説明は持ち場の斜め上に出す（右に入らなければ左）
    bx = x + 34;
    if (bx + tw > RP_PX + RP_PW - 8) bx = x - 34 - tw;
    by = std::max(y - th - 6, RP_PY + 8);
  }
  bx = std::min(std::max(bx, RP_PX + 8), RP_PX + RP_PW - 8 - tw);
  return {bx, by, tw, th};
}

// 芝と白線。ox, oy はピッチの左上
void rpDrawBase(const pl::MatchReplay& m, int ox, int oy) {
  const uint16_t g1 = rpGrass(0);
  const uint16_t chalk = mix(g1, C_TEXT, 46);
  // 芝: 刈り目の縞に、中央が明るく四隅が暗い照明の陰影を重ねる
  constexpr int bands = 12, cell = 8;
  for (int i = 0; i < bands; ++i) {
    const int x0 = i * RP_PW / bands, x1 = (i + 1) * RP_PW / bands;
    const float dx = ((x0 + x1) / 2 - RP_PW / 2) / (RP_PW / 2.0f);
    for (int y = 0; y < RP_PH; y += cell) {
      const float dy = (y + cell / 2 - RP_PH / 2) / (RP_PH / 2.0f);
      const int k = std::min(42, static_cast<int>((dx * dx * 0.7f + dy * dy) * 24.0f));
      g->fillRect(ox + x0, oy + y, x1 - x0, std::min(cell, RP_PH - y), mix(rpGrass(i), C_DARK, k));
    }
  }
  const int fx = ox + RP_MX, fy = oy + RP_MY, fw = RP_PW - 2 * RP_MX, fh = RP_PH - 2 * RP_MY, cx = fx + fw / 2, cy = fy + fh / 2;
  auto rect2 = [&](int x, int y, int w, int h) {  // 2ピクセルの線
    g->drawRect(x, y, w, h, chalk);
    g->drawRect(x + 1, y + 1, w - 2, h - 2, chalk);
  };
  rect2(fx, fy, fw, fh);
  g->fillRect(cx - 1, fy, 2, fh, chalk);
  const int cr = fh * 135 / 1000;
  g->drawCircle(cx, cy, cr, chalk);
  g->drawCircle(cx, cy, cr - 1, chalk);
  g->fillSmoothCircle(cx, cy, 3, chalk);
  const int bw = fw * 157 / 1000, bh = fh * 593 / 1000, sw = fw * 52 / 1000, sh = fh * 270 / 1000, gh = fh * 108 / 1000, spot = fw * 105 / 1000;
  for (int side = 0; side < 2; ++side) {
    const int x0 = side == 0 ? fx : fx + fw - bw, s0 = side == 0 ? fx : fx + fw - sw, px = side == 0 ? fx + spot : fx + fw - spot;
    rect2(x0, cy - bh / 2, bw, bh);   // ペナルティエリア
    rect2(s0, cy - sh / 2, sw, sh);   // ゴールエリア
    g->fillSmoothCircle(px, cy, 2, chalk);  // ペナルティスポット
    // ペナルティアーク（エリアの外に出ている部分だけ）
    if (side == 0) {
      g->drawArc(px, cy, cr, cr - 1, 307, 360, chalk);
      g->drawArc(px, cy, cr, cr - 1, 0, 53, chalk);
    } else {
      g->drawArc(px, cy, cr, cr - 1, 127, 233, chalk);
    }
    // ゴール: ラインの外に、網の箱
    const int gx = side == 0 ? fx - 10 : fx + fw, gy = cy - gh / 2;
    const uint16_t net = mix(g1, C_TEXT, 34);
    g->fillRect(gx, gy, 10, gh, mix(g1, C_DARK, 45));
    for (int yy = gy + 4; yy < gy + gh; yy += 5) g->drawFastHLine(gx, yy, 10, net);
    for (int xx = gx + 3; xx < gx + 10; xx += 4) g->drawFastVLine(xx, gy, gh, net);
    g->drawRect(gx, gy, 10, gh, mix(g1, C_TEXT, 80));
  }
  // コーナーアーク
  g->drawArc(fx, fy, 9, 8, 0, 90, chalk);
  g->drawArc(fx + fw - 1, fy, 9, 8, 90, 180, chalk);
  g->drawArc(fx + fw - 1, fy + fh - 1, 9, 8, 180, 270, chalk);
  g->drawArc(fx, fy + fh - 1, 9, 8, 270, 360, chalk);
  // どちらのチームがどちらへ攻めるか（ホームが右へ）
  logo(m.homeEspnId, 26, fx + 10, fy + 10);
  logo(m.awayEspnId, 26, fx + fw - 10 - 26, fy + 10);
  g->fillTriangle(fx + 46, fy + 16, fx + 46, fy + 30, fx + 56, fy + 23, rpColor(m, 0));
  g->fillTriangle(fx + fw - 46, fy + 16, fx + fw - 46, fy + 30, fx + fw - 56, fy + 23, rpColor(m, 1));
}

// 選手1人。影を落とし、縁取りを付ける。ゴールキーパーは角の丸い四角。bright: いま動いている選手（大きく、はっきり）
void rpDrawPlayer(const RpSlot& s, int x, int y, uint16_t col, bool bright) {
  const uint16_t grass = rpGrass(0);
  const int r = bright ? 15 : 12;
  const uint16_t shadow = mix(grass, C_DARK, 62), rim = bright ? C_TEXT : mix(grass, C_DARK, 55), fill = bright ? col : mix(grass, col, 64);
  if (s.gk) {
    g->fillSmoothRoundRect(x - r + 2, y - r + 4, r * 2, r * 2, 6, shadow);
    g->fillSmoothRoundRect(x - r - 1, y - r - 1, r * 2 + 2, r * 2 + 2, 7, rim);
    g->fillSmoothRoundRect(x - r + 1, y - r + 1, r * 2 - 2, r * 2 - 2, 5, fill);
  } else {
    g->fillCircle(x + 2, y + 4, r, shadow);
    g->fillSmoothCircle(x, y, r + 1, rim);
    g->fillSmoothCircle(x, y, r - 1, fill);
  }
  if (!s.jersey.empty() && isAscii(s.jersey)) text(s.jersey, x, y + 1, B9, bright ? C_DARK : mix(grass, C_TEXT, 90), Datum::middle_center);
}

// すでに起きたシュートの印（小さく残す）
void rpDrawMark(const pl::MatchReplay& m, const pl::Play& p, int ox, int oy) {
  if (rpIsCard(p.kind)) {
    // カードをもらった選手の肩に、小さな札を残す（交代で下がれば消える）
    const int i = rpSlotOf(p.side, p.who);
    if (i < 0) return;
    const int x = ox + gRp.line[p.side][i].x + 7, y = oy + gRp.line[p.side][i].y - 19;
    g->fillRect(x - 1, y - 1, 10, 13, C_DARK);
    g->fillRect(x, y, 8, 11, p.kind == pl::PlayKind::Yellow ? C_WARN : C_LOSS);
    return;
  }
  if (!p.hasPos || !rpIsShot(p.kind)) return;
  const uint16_t col = rpColor(m, p.side), grass = rpGrass(0);
  int x, y, x2 = 0, y2 = 0;
  rpPoint(p, false, x, y);
  x += ox;
  y += oy;
  if (p.kind == pl::PlayKind::Goal) {
    if (p.hasEnd) {
      rpPoint(p, true, x2, y2);
      g->drawWideLine(x, y, x2 + ox, y2 + oy, 1.6f, col);
    }
    g->fillSmoothCircle(x, y, 8, C_DARK);
    g->fillSmoothCircle(x, y, 6, C_TEXT);
    g->fillSmoothCircle(x, y, 3, col);
  } else if (p.kind == pl::PlayKind::ShotOn || p.kind == pl::PlayKind::Woodwork) {
    g->fillSmoothCircle(x, y, 5, C_DARK);
    g->fillSmoothCircle(x, y, 4, col);
  } else {
    g->fillSmoothCircle(x, y, 5, col);
    g->fillSmoothCircle(x, y, 3, grass);
  }
}

// 取っておく絵（ピッチ、持ち場の選手、ここまでのシュートの印）を、いまの状態に合わせる。中身が変わったら true。
// 絵を確保できていなければ何もしない（その場合は毎回じかに描く）
bool rpSyncSprite(const pl::MatchReplay& m) {
  rpLineup(m);
  if (!gRp.sprTried) {
    gRp.sprTried = true;
    gRp.spr.setPsram(true);
    gRp.spr.setColorDepth(gUseCanvas ? gCanvas.getColorDepth() : lgfx::rgb565_2Byte);
    gRp.sprOk = gRp.spr.createSprite(RP_PW, RP_PH) != nullptr;
  }
  if (!gRp.sprOk) return true;
  // 場面を見せている間は、その出来事の印はまだ出さず、動いている選手も持ち場には描かない
  const int upto = gRp.scene >= 0 ? gRp.scene : gRp.shown;
  const int hideSide = gRp.scene >= 0 && gRp.actor >= 0 ? m.plays[gRp.scene].side : -1;
  const int state = gRp.lineSubs * 1000 + (hideSide >= 0 ? hideSide * 100 + gRp.actor + 1 : 0);
  // データが変わった、巻き戻した、選手の顔ぶれが変わった → 芝から描き直す
  if (gRp.sprVer != gSeenVer || gRp.sprDrawn > upto || gRp.sprState != state) gRp.sprDrawn = -1;
  if (gRp.sprDrawn >= upto) return false;
  lgfx::LovyanGFX* const screen = g;
  const Rect saved = gBase;
  g = &gRp.spr;
  gBase = {0, 0, RP_PW, RP_PH};
  clipReset();
  if (gRp.sprDrawn < 0) {
    rpDrawBase(m, 0, 0);
    for (int side = 0; side < 2; ++side)
      for (size_t i = 0; i < gRp.line[side].size(); ++i) {
        if (side == hideSide && static_cast<int>(i) == gRp.actor) continue;
        const RpSlot& sl = gRp.line[side][i];
        rpDrawPlayer(sl, sl.x, sl.y, rpColor(m, side), false);
      }
    gRp.sprDrawn = 0;
    gRp.sprVer = gSeenVer;
    gRp.sprState = state;
  }
  for (int i = gRp.sprDrawn; i < upto; ++i) rpDrawMark(m, m.plays[i], 0, 0);
  gRp.sprDrawn = upto;
  g = screen;
  gBase = saved;
  clipReset();
  return true;
}

// 取っておいた絵の一部（画面上の範囲 r）を、裏の画面へ写す
void rpCopy(const pl::MatchReplay& m, Rect r) {
  r = intersect(r, {RP_PX, RP_PY, RP_PW, RP_PH});
  if (r.w <= 0 || r.h <= 0) return;
  if (!gRp.sprOk) {
    // 別の絵を確保できなかったときは、じかに描く
    clipTo(r.x, r.y, r.w, r.h);
    rpDrawBase(m, RP_PX, RP_PY);
    const int upto = gRp.scene >= 0 ? gRp.scene : gRp.shown;
    const int hideSide = gRp.scene >= 0 && gRp.actor >= 0 ? m.plays[gRp.scene].side : -1;
    for (int side = 0; side < 2; ++side)
      for (size_t i = 0; i < gRp.line[side].size(); ++i) {
        if (side == hideSide && static_cast<int>(i) == gRp.actor) continue;
        const RpSlot& sl = gRp.line[side][i];
        rpDrawPlayer(sl, RP_PX + sl.x, RP_PY + sl.y, rpColor(m, side), false);
      }
    for (int i = 0; i < upto; ++i) rpDrawMark(m, m.plays[i], RP_PX, RP_PY);
    clipReset();
    return;
  }
  bool direct = gUseCanvas && g == &gCanvas && gRp.spr.getColorDepth() == gCanvas.getColorDepth();
#ifdef ESP_PLATFORM
  direct = direct && gFb != nullptr;  // 裏の画面を横長のまま持っているときだけ
#endif
  if (direct) {
    // 同じ並びなので、行ごとにまとめて写す（汎用の転送より速い）
    const uint8_t* src = static_cast<const uint8_t*>(gRp.spr.getBuffer());
    uint8_t* dst = static_cast<uint8_t*>(gCanvas.getBuffer());
    for (int yy = r.y; yy < r.y + r.h; ++yy)
      memcpy(dst + (static_cast<size_t>(yy) * W + r.x) * 2, src + (static_cast<size_t>(yy - RP_PY) * RP_PW + (r.x - RP_PX)) * 2,
             static_cast<size_t>(r.w) * 2);
  } else {
    clipTo(r.x, r.y, r.w, r.h);
    gRp.spr.pushSprite(g, RP_PX, RP_PY);
    clipReset();
  }
}

// ピッチ全体を描く（画面全体を描き直すとき）
void rpRenderPitch(const pl::MatchReplay& m) {
  rpSyncSprite(m);
  rpCopy(m, {RP_PX, RP_PY, RP_PW, RP_PH});
}

// シュートの説明（時刻・種類・選手名）を出す枠の位置
Rect rpLabelRect(const pl::Play& p, int sx, int sy) {
  const std::string nm = pl::foldLatin(p.who), head = p.clock + "  ";
  const int tw = std::max(textW(head, B9) + textW(rpKindName(p), J20), textW(nm, B12)) + 28, th = 58;
  int bx = sx - tw / 2, by = sy - 34 - th;
  if (by < RP_PY + 8) by = sy + 30;  // 上に入らなければ下に
  bx = std::min(std::max(bx, RP_PX + 8), RP_PX + RP_PW - 8 - tw);
  return {bx, by, tw, th};
}
// 得点の説明を出す枠の位置（入ったゴールと反対側の半分）
Rect rpBannerRect(const pl::Play& p) {
  const int bw = 318, bh = 150;
  return {p.side == 0 ? RP_PX + 30 : RP_PX + RP_PW - 30 - bw, RP_PY + RP_PH - bh - 24, bw, bh};
}
// ボールの高さ（説明文から: 0=低い、1=中、2=高い）を、いちばん高い所で何ピクセル浮かせるか
int rpLift(const pl::Play& p) { return p.height == 2 ? 26 : p.height == 1 ? 12 : p.header ? 12 : 5; }
// idx 番目のシュートがコーナーキックからなら、蹴ったコーナーの位置（画面上）を返す。
// どちらのコーナーかは、直前のコーナーキックの記録（ボールがゴールラインを出た位置）から、近い側に決める
bool rpCorner(const pl::MatchReplay& m, int idx, int& cx, int& cy) {
  if (idx < 0 || idx >= static_cast<int>(m.plays.size())) return false;
  const pl::Play& p = m.plays[idx];
  if (!p.corner || !rpIsShot(p.kind) || !p.hasPos) return false;
  for (int j = idx - 1; j >= 0 && j >= idx - 12; --j) {
    const pl::Play& q = m.plays[j];
    if (p.t - q.t > 120) break;
    if (q.kind != pl::PlayKind::Corner || q.side != p.side || !q.hasPos) continue;
    rpMap(p.side, 1000, q.y < 500 ? 0 : 1000, cx, cy);
    cx += RP_PX;
    cy += RP_PY;
    return true;
  }
  return false;
}

constexpr int kRpCornerLift = 34;       // そのボールを、いちばん高い所で何ピクセル浮かせるか
// コーナーキックのそばに出す札（「CK」とキッカーの名前）の位置
Rect rpCornerTag(const pl::Play& p, int kx, int ky) {
  const std::string t = p.who2.empty() ? std::string("CK") : "CK  " + pl::foldLatin(rpLastName(p.who2));
  const int w = textW(t, B9) + 18, h = 24;
  return {kx < RP_PX + RP_PW / 2 ? kx + 14 : kx - 14 - w, ky < RP_PY + RP_PH / 2 ? ky + 8 : ky - 8 - h, w, h};
}

// いま見せている場面で、絵が変わりうる範囲（この外は描き直さなくてよい）。out に最大6つ入れて、その数を返す。
// 得点が入ったあとは、縁が光る・説明が滑り込むので範囲が増える。動きが終わったら 0（force なら、終わったあとでも返す）
int rpSceneRects(const pl::MatchReplay& m, Rect out[6], bool force = false) {
  if (gRp.scene < 0 || gRp.scene >= static_cast<int>(m.plays.size())) return 0;
  const pl::Play& p = m.plays[gRp.scene];
  if (!rpIsShot(p.kind)) {
    // カードと交代: 選手の持ち場のまわりと、説明の枠。交代は、出入りする場所までの道すじも
    int x, y;
    rpEventPos(p, x, y);
    int x0 = x - 30, y0 = y - 54, x1 = x + 40, y1 = y + 30;
    auto grow = [&](int ax, int ay, int bx, int by) {
      x0 = std::min(x0, ax);
      y0 = std::min(y0, ay);
      x1 = std::max(x1, bx);
      y1 = std::max(y1, by);
    };
    if (p.kind == pl::PlayKind::Sub) {
      int bx, by;
      rpBenchPos(p, bx, by);
      grow(bx - 30, by - 54, bx + 30, by + 30);
    }
    const Rect lr = rpEventLabelRect(p, x, y);
    grow(lr.x - 2, lr.y - 2, lr.x + lr.w + 2, lr.y + lr.h + 2);
    out[0] = intersect({x0, y0, x1 - x0, y1 - y0}, {RP_PX, RP_PY, RP_PW, RP_PH});
    return 1;
  }
  const bool goal = p.kind == pl::PlayKind::Goal, landed = gRp.sceneMs >= gRp.moveMs + kRpFlyMs;
  if (goal && landed && !force && gRp.sceneMs - gRp.moveMs - kRpFlyMs > kRpGlowMs + 60) return 0;
  const Rect pitch{RP_PX, RP_PY, RP_PW, RP_PH};
  int x0 = W, y0 = H, x1 = 0, y1 = 0;
  auto add = [&](int x, int y, int rad) {
    x0 = std::min(x0, x - rad);
    y0 = std::min(y0, y - rad);
    x1 = std::max(x1, x + rad);
    y1 = std::max(y1, y + rad);
  };
  const int lift = rpLift(p);
  int sx, sy;
  rpPoint(p, false, sx, sy);
  sx += RP_PX;
  sy += RP_PY;
  add(sx, sy, 22);
  add(sx, sy - lift, 12);
  if (p.hasEnd) {
    int ex, ey;
    rpPoint(p, true, ex, ey);
    add(ex + RP_PX, ey + RP_PY, goal ? 52 : 16);
    add(ex + RP_PX, ey + RP_PY - lift, 12);
  }
  if (gRp.actor >= 0 && gRp.actor < static_cast<int>(gRp.line[p.side].size())) {
    const RpSlot& sl = gRp.line[p.side][gRp.actor];
    add(RP_PX + sl.x, RP_PY + sl.y, 22);
  }
  int kx, ky;
  const bool ck = rpCorner(m, gRp.scene, kx, ky);
  if (ck) {
    // コーナーキック: 蹴る位置、札、弧を描いて飛ぶボール
    add(kx, ky, 14);
    add(kx, ky - kRpCornerLift, 12);
    add(sx, sy - kRpCornerLift, 12);
    const Rect t = rpCornerTag(p, kx, ky);
    add(t.x, t.y, 2);
    add(t.x + t.w, t.y + t.h, 2);
  }
  const int as = !ck && goal && !p.ownGoal ? rpSlotOf(p.side, p.who2) : -1;  // アシストの線は得点のときだけ
  if (as >= 0) add(RP_PX + gRp.line[p.side][as].x, RP_PY + gRp.line[p.side][as].y, 22);
  const Rect b = rpLabelRect(p, sx, sy);
  add(b.x, b.y, 2);
  add(b.x + b.w, b.y + b.h, 2);
  int n = 0;
  out[n++] = intersect({x0, y0, x1 - x0, y1 - y0}, pitch);
  if (goal && landed) {
    // 説明が滑り込む帯（ピッチの端から、説明の止まる位置まで）と、光る縁の4辺
    const Rect br = rpBannerRect(p);
    out[n++] = p.side == 0 ? Rect{RP_PX, br.y, br.x + br.w - RP_PX, br.h} : Rect{br.x, br.y, RP_PX + RP_PW - br.x, br.h};
    out[n++] = {RP_PX, RP_PY, RP_PW, 10};
    out[n++] = {RP_PX, RP_PY + RP_PH - 10, RP_PW, 10};
    out[n++] = {RP_PX, RP_PY, 10, RP_PH};
    out[n++] = {RP_PX + RP_PW - 10, RP_PY, 10, RP_PH};
  }
  return n;
}

// 正面から見たゴールの絵と、ボールが入った位置
void rpGoalMouth(const pl::MatchReplay& m, const pl::Play& p, int x, int y, int w, int h, bool ball) {
  const uint16_t net = mix(C_DARK, C_LINE, 70), col = rpColor(m, p.side);
  for (int i = 1; i < 8; ++i) g->drawFastVLine(x + i * w / 8, y, h, net);
  for (int i = 1; i < 3; ++i) g->drawFastHLine(x, y + i * h / 3, w, net);
  g->fillRect(x - 4, y - 4, w + 8, 4, C_TEXT);
  g->fillRect(x - 4, y - 4, 4, h + 4, C_TEXT);
  g->fillRect(x + w, y - 4, 4, h + 4, C_TEXT);
  if (!ball || p.goalY < 0) return;
  // 左右は記録の値（450〜550 が枠内。大きいほど、打つ側から見て左）。高さは説明文から
  const int gy = std::min(std::max(p.goalY, 455), 545);
  const int bx = x + (545 - gy) * w / 90, by = y + (p.height == 2 ? h * 24 / 100 : p.height == 0 ? h * 78 / 100 : h / 2);
  g->fillSmoothCircle(bx, by, 9, col);
  g->fillSmoothCircle(bx, by, 6, C_TEXT);
}

// カードと交代の場面。カード: 選手が明るくなり、札が飛び出す。交代: 下がる選手がタッチラインへ出て、入る選手が持ち場へ来る
void rpEventOverlay(const pl::MatchReplay& m, const pl::Play& p) {
  const Rect savedBase = gBase;
  gBase = intersect(gBase, {RP_PX, RP_PY, RP_PW, RP_PH});
  clipReset();
  const uint16_t col = rpColor(m, p.side), grass = rpGrass(0);
  const uint32_t e = gRp.sceneMs;
  auto ease = [](float k) {
    k = std::min(1.0f, std::max(0.0f, k));
    return k * k * (3 - 2 * k);
  };
  int x, y;
  rpEventPos(p, x, y);
  const bool have = gRp.actor >= 0 && gRp.actor < static_cast<int>(gRp.line[p.side].size());
  RpSlot anon;
  const RpSlot& who = have ? gRp.line[p.side][gRp.actor] : anon;
  const bool sub = p.kind == pl::PlayKind::Sub;
  if (!sub) {
    if (have) {
      rpDrawPlayer(who, x, y, col, true);
      clipReset();
    }
    // 札: 小さいところから少し大きくなりすぎて、落ち着く
    const float k = std::min(1.0f, static_cast<float>(e) / 380.0f);
    const float sc = k < 0.7f ? k / 0.7f * 1.2f : 1.2f - (k - 0.7f) / 0.3f * 0.2f;
    const int cw = static_cast<int>(20 * sc), ch = static_cast<int>(27 * sc), cx = x + 20, cy = y - 34;
    if (cw > 2) {
      g->fillRect(cx - cw / 2 + 2, cy - ch / 2 + 3, cw, ch, mix(grass, C_DARK, 60));
      g->fillRect(cx - cw / 2 - 1, cy - ch / 2 - 1, cw + 2, ch + 2, C_DARK);
      g->fillRect(cx - cw / 2, cy - ch / 2, cw, ch, p.kind == pl::PlayKind::Yellow ? C_WARN : C_LOSS);
    }
  } else {
    // 交代: 前半は下がる選手が出ていき、後半は入る選手が来る
    int bx, by;
    rpBenchPos(p, bx, by);
    const uint32_t half = kRpSubMs * 42 / 100;
    RpSlot out;  // 下がる選手（背番号は先発と控えの一覧から探す）
    out.gk = who.gk;
    for (const std::vector<pl::SheetPlayer>* v : {&m.sheets[p.side].players, &m.sheets[p.side].bench})
      for (const pl::SheetPlayer& sp : *v)
        if (sp.full == p.who2 && sp.jersey.ok) out.jersey = sp.jersey.v;
    auto arrow = [&](int ax, int ay, bool up) {  // 入る選手は緑の上向き、下がる選手は赤の下向き
      const uint16_t ac = up ? C_WIN : C_LOSS;
      g->fillRect(ax - 3, ay - 6, 6, 12, ac);
      if (up) g->fillTriangle(ax - 9, ay - 6, ax + 9, ay - 6, ax, ay - 16, ac);
      else g->fillTriangle(ax - 9, ay + 6, ax + 9, ay + 6, ax, ay + 16, ac);
    };
    if (e < half && have) {
      const float k = ease(static_cast<float>(e) / half);
      const int px = x + static_cast<int>((bx - x) * k), py = y + static_cast<int>((by - y) * k);
      rpDrawPlayer(out, px, py, mix(grass, col, 70), true);
      clipReset();
      arrow(px + 24, py - 26, false);
    } else {
      const float k = have ? ease(static_cast<float>(e - std::min(e, half)) / half) : 1.0f;
      const int px = bx + static_cast<int>((x - bx) * k), py = by + static_cast<int>((y - by) * k);
      if (have) {
        rpDrawPlayer(who, px, py, col, true);
        clipReset();
        arrow(px + 24, py - 26, true);
      }
    }
  }
  // 説明: 時刻と種類、選手名（交代は、入る選手と下がる選手）
  const Rect lr = rpEventLabelRect(p, x, y);
  const std::string head = p.clock + "  ";
  g->fillRect(lr.x, lr.y, lr.w, lr.h, mix(C_DARK, C_CARD, 35));
  g->fillRect(lr.x, lr.y, 4, lr.h, col);
  text(head, lr.x + 14, lr.y + 17, B9, C_DIM);
  text(sub ? "交代" : rpKindName(p), lr.x + 14 + textW(head, B9), lr.y + 17, J20, C_TEXT);
  if (sub) {
    g->fillTriangle(lr.x + 14, lr.y + 46, lr.x + 28, lr.y + 46, lr.x + 21, lr.y + 35, C_WIN);
    text(pl::foldLatin(p.who), lr.x + 40, lr.y + 41, B12, C_TEXT);
    if (!p.who2.empty()) {
      g->fillTriangle(lr.x + 14, lr.y + 61, lr.x + 28, lr.y + 61, lr.x + 21, lr.y + 72, C_LOSS);
      text(pl::foldLatin(p.who2), lr.x + 40, lr.y + 67, B9, C_DIM);
    }
  } else {
    text(pl::foldLatin(p.who), lr.x + 14, lr.y + 41, B12, col);
  }
  gBase = savedBase;
  clipReset();
}

// 動いているもの: いま見せているシュート（選手が持ち場から打つ位置へ動き、ボールが飛ぶ）と、その説明
void rpOverlay(const pl::MatchReplay& m) {
  // 操作はピッチを押すだけ（ボタンは置かない）。始める前と終わったあとは、中央に再生の印を出す
  const bool fresh = !gRp.playing && !gRp.endMs && !gRpScrub && gRp.shown == 0 && gRp.t <= 0;
  if (fresh || (gRp.endMs && !gRpScrub)) {
    const int cx = RP_PX + RP_PW / 2, cy = RP_PY + RP_PH / 2;
    const char* label = fresh ? "押すと再生します" : "押すと最初から再生します";
    const int lw = textW(label, J20) + 36;
    clipTo(RP_PX, RP_PY, RP_PW, RP_PH);
    g->fillSmoothCircle(cx, cy - 10, 50, mix(C_DARK, C_CARD, 35));
    g->fillSmoothCircle(cx, cy - 10, 44, C_ACCENT);
    clipTo(RP_PX, RP_PY, RP_PW, RP_PH);  // なめらかな丸のあとは、描ける範囲を指定し直す
    g->fillTriangle(cx - 13, cy - 32, cx - 13, cy + 12, cx + 24, cy - 10, C_DARK);
    g->fillRect(cx - lw / 2, cy + 50, lw, 34, mix(C_DARK, C_CARD, 35));
    text(label, cx, cy + 67, J20, C_TEXT, Datum::middle_center);
    clipReset();
    return;
  }
  if (!gRp.playing && !gRpScrub) {
    // 途中で止めている: ピッチの上のほうに小さく知らせる
    const int cx = RP_PX + RP_PW / 2, y = RP_PY + 14;
    const char* label = "一時停止中  押すと再開します";
    const int lw = textW(label, J20) + 36;
    clipTo(RP_PX, RP_PY, RP_PW, RP_PH);
    g->fillRect(cx - lw / 2, y, lw, 34, mix(C_DARK, C_CARD, 35));
    g->fillRect(cx - lw / 2, y, 4, 34, C_ACCENT);
    text(label, cx, y + 17, J20, C_TEXT, Datum::middle_center);
    clipReset();
  }
  if (gRp.scene < 0 || gRp.scene >= static_cast<int>(m.plays.size())) return;
  const pl::Play& p = m.plays[gRp.scene];
  if (!rpIsShot(p.kind)) {
    if (rpIsScene(p)) rpEventOverlay(m, p);
    return;
  }
  if (!p.hasPos) return;
  // 動くものは、ピッチの外にはみ出させない
  const Rect savedBase = gBase;
  gBase = intersect(gBase, {RP_PX, RP_PY, RP_PW, RP_PH});
  clipReset();
  const uint16_t col = rpColor(m, p.side), grass = rpGrass(0);
  const uint32_t e = gRp.sceneMs;
  const bool goal = p.kind == pl::PlayKind::Goal;
  const bool landed = e >= gRp.moveMs + kRpFlyMs;
  const uint32_t q = landed ? e - gRp.moveMs - kRpFlyMs : 0;  // ボールが届いてからの時間
  auto ease = [](float k) {  // 動き出しと止まり際をなめらかに
    k = std::min(1.0f, std::max(0.0f, k));
    return k * k * (3 - 2 * k);
  };
  int sx, sy, ex = 0, ey = 0;
  rpPoint(p, false, sx, sy);
  sx += RP_PX;
  sy += RP_PY;
  if (p.hasEnd) {
    rpPoint(p, true, ex, ey);
    ex += RP_PX;
    ey += RP_PY;
  }
  // 得点のあと: ピッチの縁が、入れたチームの色で光って消える
  if (goal && landed && q < kRpGlowMs) {
    const int fade = static_cast<int>(q) * 100 / static_cast<int>(kRpGlowMs);
    for (int i = 0; i < 10; ++i) {
      const int a = (100 - fade) * (10 - i) / 10;  // 内側ほど薄い
      if (a < 6) continue;
      g->drawRect(RP_PX + i, RP_PY + i, RP_PW - 2 * i, RP_PH - 2 * i, mix(grass, col, std::min(a, 100)));
    }
  }
  // 選手: 持ち場から打つ位置へ
  const float mk = ease(static_cast<float>(e) / gRp.moveMs);
  int px = sx, py = sy;
  RpSlot anon;
  const RpSlot* who = &anon;
  if (gRp.actor >= 0 && gRp.actor < static_cast<int>(gRp.line[p.side].size())) {
    who = &gRp.line[p.side][gRp.actor];
    px = RP_PX + who->x + static_cast<int>((sx - RP_PX - who->x) * mk);
    py = RP_PY + who->y + static_cast<int>((sy - RP_PY - who->y) * mk);
  }
  auto ball = [&](int bx, int by, int lift) {  // 影を地面に落とし、ボールは高さの分だけ上に描く
    g->fillCircle(bx + 1, by + 2, 4, mix(grass, C_DARK, 65));
    const int r = 5 + lift / 9;
    g->fillSmoothCircle(bx, by - lift, r + 1, C_DARK);
    g->fillSmoothCircle(bx, by - lift, r - 1, C_TEXT);
  };
  // アシスト: 出し手（持ち場の位置。実際の位置は記録が無い）から打つ位置へ、点線が伸びてボールが渡る
  // コーナーキックから: コーナーの位置からボールが弧を描いて飛び、打つ選手に届く
  int kx = 0, ky = 0;
  const bool ck = rpCorner(m, gRp.scene, kx, ky);
  if (ck) {
    const float pk = std::min(1.0f, static_cast<float>(e) / gRp.moveMs);
    const float len = std::sqrt(static_cast<float>((sx - kx) * (sx - kx) + (sy - ky) * (sy - ky)));
    const int dots = std::max(2, static_cast<int>(len / 11));
    const uint16_t dc = mix(grass, C_TEXT, landed ? 38 : 72);
    auto at = [&](float k, int& x, int& y) {  // 弧の上の点（地面の上をまっすぐ進み、高さの分だけ上へ）
      x = kx + static_cast<int>((sx - kx) * k);
      y = ky + static_cast<int>((sy - ky) * k) - static_cast<int>(kRpCornerLift * 4 * k * (1 - k));
    };
    for (int i = 1; i < dots; ++i) {
      const float k = static_cast<float>(i) / dots;
      if (k > pk) break;
      int x, y;
      at(k, x, y);
      g->fillCircle(x, y, 2, dc);
    }
    g->fillCircle(kx, ky, 5, C_TEXT);
    g->drawCircle(kx, ky, 9, mix(grass, C_TEXT, 70));
    const Rect t = rpCornerTag(p, kx, ky);
    g->fillRect(t.x, t.y, t.w, t.h, mix(C_DARK, C_CARD, 35));
    g->fillRect(t.x, t.y, 3, t.h, col);
    text(p.who2.empty() ? std::string("CK") : "CK  " + pl::foldLatin(rpLastName(p.who2)), t.x + 10, t.y + t.h / 2 + 1, B9, C_TEXT);
    if (e < gRp.moveMs) {
      const int gx = kx + static_cast<int>((sx - kx) * pk), gy = ky + static_cast<int>((sy - ky) * pk);
      ball(gx, gy, static_cast<int>(kRpCornerLift * 4 * pk * (1 - pk)));
    }
    clipReset();
  }
  const int as = !ck && goal && !p.ownGoal ? rpSlotOf(p.side, p.who2) : -1;
  if (as >= 0 && as != gRp.actor) {
    const RpSlot& a = gRp.line[p.side][as];
    const int ax = RP_PX + a.x, ay = RP_PY + a.y;
    const float len = std::sqrt(static_cast<float>((sx - ax) * (sx - ax) + (sy - ay) * (sy - ay)));
    const int dots = std::max(1, static_cast<int>(len / 11));
    const uint16_t dc = mix(grass, C_TEXT, landed ? 38 : 72);
    for (int i = 1; i < dots; ++i) {
      if (static_cast<float>(i) / dots > mk) break;
      g->fillCircle(ax + (sx - ax) * i / dots, ay + (sy - ay) * i / dots, 2, dc);
    }
    // 出し手に輪を付ける
    g->drawCircle(ax, ay, 17, mix(grass, C_TEXT, landed ? 45 : 85));
    g->drawCircle(ax, ay, 18, mix(grass, C_TEXT, landed ? 45 : 85));
    if (e < gRp.moveMs) ball(ax + static_cast<int>((sx - ax) * mk), ay + static_cast<int>((sy - ay) * mk), 0);
    clipReset();
  }
  // シュート: ボールが尾を引いて飛ぶ。高いボールは浮かせて見せる
  if (p.hasEnd && e >= gRp.moveMs) {
    const float lin = std::min(1.0f, static_cast<float>(e - gRp.moveMs) / kRpFlyMs), k = 1 - (1 - lin) * (1 - lin);
    const int liftMax = rpLift(p);
    auto at = [&](float kk, int& bx, int& by, int& lift) {
      bx = sx + static_cast<int>((ex - sx) * kk);
      by = sy + static_cast<int>((ey - sy) * kk);
      lift = static_cast<int>(liftMax * 4 * kk * (1 - kk));
    };
    int bx, by, lift;
    at(k, bx, by, lift);
    // 通った道すじ（地面の上の細い線）
    g->drawWideLine(sx, sy, bx, by, goal && landed ? 2.4f : 1.2f, goal && landed ? col : mix(grass, col, 55));
    clipReset();  // なめらかな線や丸を描く関数は、描ける範囲の指定を解いてしまうことがある。そのつど指定し直す
    if (!landed) {
      // 尾: 後ろへ行くほど細く、薄く
      for (int j = 6; j >= 1; --j) {
        const float kk = k - j * 0.045f;
        if (kk <= 0) continue;
        int tx, ty, tl;
        at(kk, tx, ty, tl);
        g->fillCircle(tx, ty - tl, std::max(1, 5 - j / 2), mix(grass, C_TEXT, 78 - j * 11));
      }
    } else if (goal) {
      // 入ったあと: ゴールの位置から輪が1回だけ広がって、薄れて消える。網は外へふくらんで戻る
      constexpr uint32_t kRing = 900, kNet = 800;
      clipReset();
      if (q < kRing) {
        const int r = 10 + static_cast<int>(q) * 34 / static_cast<int>(kRing);
        const uint16_t rc = mix(col, grass, static_cast<int>(q) * 85 / static_cast<int>(kRing));
        for (int i = 0; i < 4; ++i) g->drawCircle(ex, ey, r + i, rc);
      }
      if (q < kNet) {
        const float d = 1.0f - static_cast<float>(q) / kNet;
        const int amp = static_cast<int>(13 * d * std::fabs(std::cos(q * 0.012f)));
        const bool right = ex > RP_PX + RP_PW / 2;
        const int back = right ? RP_PX + RP_PW - RP_MX + 10 : RP_PX + RP_MX - 10, dir = right ? 1 : -1;
        const uint16_t nc = mix(grass, C_TEXT, 80);
        g->fillTriangle(back, ey - 16, back, ey + 16, back + dir * amp, ey, mix(grass, C_TEXT, 30));
        g->drawLine(back, ey - 16, back + dir * amp, ey, nc);
        g->drawLine(back, ey + 16, back + dir * amp, ey, nc);
      }
      g->fillSmoothCircle(ex, ey, 12, mix(grass, col, 60));
      clipReset();
    } else if (p.kind == pl::PlayKind::ShotBlocked || p.kind == pl::PlayKind::ShotOn) {
      // 止められた位置に、小さな×
      g->drawLine(ex - 5, ey - 5, ex + 5, ey + 5, C_TEXT);
      g->drawLine(ex - 5, ey + 5, ex + 5, ey - 5, C_TEXT);
    }
    clipReset();
    ball(bx, by, lift);
  }
  rpDrawPlayer(*who, px, py, col, true);
  clipReset();

  if (goal && landed) {
    // 得点: 入ったゴールと反対側の半分に、大きな説明が横から滑り込む（得点者、アシスト、ゴールのどこに入ったか）
    const Rect br = rpBannerRect(p);
    const int off = static_cast<int>((1.0f - ease(static_cast<float>(q) / 380.0f)) * (br.w + 40));
    const int bw = br.w, bh = br.h, bx = p.side == 0 ? br.x - off : br.x + off, by = br.y;
    g->fillRect(bx, by, bw, bh, mix(C_DARK, C_CARD, 35));
    g->fillRect(bx, by, 6, bh, col);
    g->fillRect(bx + 6, by, bw - 6, 2, mix(C_DARK, col, 60));
    text(p.clock, bx + 20, by + 24, B12, C_DIM);
    textB("GOAL", bx + 20 + textW(p.clock, B12) + 12, by + 24, B18, col);
    const std::string nm = pl::foldLatin(p.who);
    clipTo(bx + 14, by + 38, bw - 20, 62);
    text(nm, bx + 20, by + 54, textW(nm, B12) > bw - 34 ? B9 : B12, C_TEXT);
    std::string sub = p.ownGoal ? "オウンゴール" : p.penalty ? "PK" : p.header ? "ヘディング" : p.freeKick ? "直接フリーキック" : "";
    if (!p.ownGoal && !p.who2.empty()) {
      if (!sub.empty()) sub += "  ";
      sub += "アシスト ";
      text(sub, bx + 20, by + 80, J20, C_DIM);
      text(pl::foldLatin(p.who2), bx + 20 + textW(sub, J20), by + 80, B9, C_DIM);
    } else if (!sub.empty()) {
      text(sub, bx + 20, by + 80, J20, C_DIM);
    }
    clipReset();
    text("入った位置", bx + 20, by + bh - 30, J20, C_DIM);
    rpGoalMouth(m, p, bx + bw - 20 - 120, by + bh - 14 - 40, 120, 40, true);
  } else {
    // シュート: 打った位置のそばに、時刻・種類・選手名（得点も、入るまでは結果を出さない）
    const std::string nm = pl::foldLatin(p.who);
    const std::string head = p.clock + "  ";
    const Rect lr = rpLabelRect(p, sx, sy);
    const int tw = lr.w, th = lr.h, bx = lr.x, by = lr.y;
    g->fillRect(bx, by, tw, th, mix(C_DARK, C_CARD, 35));
    g->fillRect(bx, by, 4, th, col);
    text(head, bx + 14, by + 17, B9, C_DIM);
    text(goal ? (p.penalty ? "PK" : "シュート") : rpKindName(p), bx + 14 + textW(head, B9), by + 17, J20, C_TEXT);
    text(nm, bx + 14, by + 41, B12, col);
  }
  gBase = savedBase;
  clipReset();
}

// いまのスコア（再生位置までに入った得点）
void rpScore(const pl::MatchReplay& m, int& hs, int& as) {
  hs = as = 0;
  for (int i = 0; i < gRp.shown && i < static_cast<int>(m.plays.size()); ++i) {
    if (m.plays[i].kind != pl::PlayKind::Goal) continue;
    if (i == gRp.scene && !gRp.sceneScored) continue;  // ボールが入るまでは数えない
    (m.plays[i].side == 0 ? hs : as)++;
  }
}

void rpRestart(bool play = true) {
  gRp.t = 0;
  gRp.shown = 0;
  gRp.scene = -1;
  gRp.endMs = 0;
  gRp.playing = play;
  gRp.scoreAt = 0;
  gRp.panelDirty = true;
  gRp.headDirty = true;
  gRp.pitchPush = gRp.tlPush = 2;
}

// 上の帯: 両チームとスコア、再生のボタン
void rpHeader(const pl::MatchReplay& m, bool buttons) {
  const size_t btn0 = gBtns.size();
  card(MX, CY, CW, RP_HH, C_CARD, 18);
  g->fillRect(MX, CY, 6, RP_HH, C_ACCENT);
  const int my = CY + RP_HH / 2;
  // 左: 直近の試合（新しい順に最大3つ）。押すと、その試合に切り替わる（相手のアイコンと日付）
  {
    rpTeamButton();
    const std::vector<pl::MatchReplay>& v = rpResult().data;
    for (int i = 0; i < static_cast<int>(v.size()) && i < static_cast<int>(pl::kMaxReplays); ++i) {
      const pl::MatchReplay& o = v[i];
      const int x = MX + 84 + i * 90, y = CY + 8, w = 84, h = RP_HH - 16;
      const bool sel = i == gRpSel;
      g->fillRect(x, y, w, h, sel ? mix(C_CARD2, C_ACCENT, 40) : C_CARD2);
      if (sel) g->fillRect(x, y + h - 4, w, 4, C_ACCENT);
      logo(o.homeEspnId == o.teamEspnId ? o.awayEspnId : o.homeEspnId, 26, x + 4, y + (h - 26) / 2 - (sel ? 2 : 0));
      std::string day = o.utc.ok ? pl::fmtJst(o.utc.v, 0) : std::string("--");
      day = day.substr(0, day.find('('));
      text(day, x + w - 4, y + h / 2 - (sel ? 2 : 0), B9, sel ? C_TEXT : C_DIM, Datum::middle_right);
      gBtns.push_back({x, y, w, h, [i]() {
                         if (i == gRpSel) return;
                         gRpSel = i;  // 別の試合になるので、描くときに最初（止めた状態）へ戻る
                       }});
    }
  }
  int hs, as;
  rpScore(m, hs, as);
  const int cx = 804;  // 左の試合の札と右端のあいだの中央
  // スコア: 点が入った側の数字は、古い数字が上へ抜けて、新しい数字が下から入る（入れたチームの色から白へ）
  const uint32_t sa = lgfx::millis() - gRp.scoreAt;
  const bool flip = gRp.scoreAt && sa < kRpScoreMs && !gRp.frozen;
  text("-", cx, my + 1, B24, C_DIM, Datum::middle_center);
  for (int side = 0; side < 2; ++side) {
    const int v = side == 0 ? hs : as, x = cx + (side == 0 ? -34 : 34);
    if (flip && side == gRp.scoreSide && v > 0) {
      float k = static_cast<float>(sa) / kRpScoreMs;
      k = k * k * (3 - 2 * k);
      const int travel = RP_HH - 10;
      clipTo(x - 34, CY + 4, 68, RP_HH - 8);
      text(std::to_string(v - 1), x, my + 1 - static_cast<int>(k * travel), B24, C_DIM, Datum::middle_center);
      text(std::to_string(v), x, my + 1 + static_cast<int>((1 - k) * travel), B24, mix(rpColor(m, side), C_TEXT, static_cast<int>(k * 100)), Datum::middle_center);
      clipReset();
    } else {
      text(std::to_string(v), x, my + 1, B24, C_TEXT, Datum::middle_center);
    }
  }
  logo(m.homeEspnId, 40, cx - 84 - 40, CY + 10);
  logo(m.awayEspnId, 40, cx + 84, CY + 10);
  strCell(m.home, Ph{"--", "--", C_DIM}, cx - 84 - 52 - 110, CY, 110, RP_HH, 2, rpColor(m, 0), 2);
  strCell(m.away, Ph{"--", "--", C_DIM}, cx + 84 + 52, CY, 110, RP_HH, 2, rpColor(m, 1), 0);
  if (!buttons) gBtns.resize(btn0);  // 一部だけ描き直すときは、ボタンを二重に登録しない
  gRp.headDirty = false;
}

// 右の枠: 試合全体の数字（支配率など）、ここまでの数字（左右で比べる）、おもな出来事（得点・カード・交代）
// barsOnly: 棒だけを描き直す（伸び縮みの途中。文字や枠はそのまま）
constexpr int RP_BARS_Y = RP_PY + 104, RP_BARS_H = RP_PH - 108;  // 棒がある範囲
void rpPanel(const pl::MatchReplay& m, bool barsOnly = false) {
  if (!barsOnly) card(RP_SX, RP_PY, RP_SW, RP_PH, C_CARD, 22);
  const int n = static_cast<int>(m.plays.size()), now = std::min(gRp.shown, n);
  // 0=シュート、1=枠内、2=セーブ、3=コーナー、4=ファウル、5=オフサイド、6=イエロー、7=レッド
  constexpr int kN = 8;
  int cur[kN][2] = {}, fin[kN][2] = {};
  for (int i = 0; i < n; ++i) {
    const pl::Play& p = m.plays[i];
    // 見せている最中の出来事は、見せ終わってから数える
    const bool counted = i < now && !(i == gRp.scene && !gRp.sceneScored);
    auto add = [&](int k, int side) {
      fin[k][side]++;
      if (counted) cur[k][side]++;
    };
    if (rpIsShot(p.kind)) {
      add(0, p.side);
      if (p.kind == pl::PlayKind::Goal) add(1, p.side);
      else if (p.kind == pl::PlayKind::ShotOn) {
        add(1, p.side);
        add(2, 1 - p.side);  // 枠内で得点にならなかったシュートは、相手のセーブとして数える
      }
    } else if (p.kind == pl::PlayKind::Corner) add(3, p.side);
    else if (p.kind == pl::PlayKind::Foul) add(4, p.side);
    else if (p.kind == pl::PlayKind::Offside) add(5, p.side);
    else if (p.kind == pl::PlayKind::Yellow) add(6, p.side);
    else if (p.kind == pl::PlayKind::Red) add(7, p.side);
  }
  const int cx = RP_SX + RP_SW / 2, lw = 156, bwMax = RP_SW / 2 - lw / 2 - 78, rh2 = 29;
  const uint16_t track = mix(C_CARD, C_DARK, 45);
  // 棒は、値が変わるとその長さへ向かって伸び縮みする（止めている間と、なぞっている間はすぐ合わせる）
  const uint32_t barNow = lgfx::millis();
  const float barDt = std::min<uint32_t>(barNow - gRp.barMs, 100) / 1000.0f;
  gRp.barMs = barNow;
  bool barMoving = false;
  auto tween = [&](int idx, int side, float target) {
    float& c = gRp.bar[idx][side];
    if (!(c >= 0) || !gRp.playing || gRp.frozen || gRpScrub || !gUseCanvas) {
      c = target;
    } else {
      c += (target - c) * std::min(1.0f, barDt * 11.0f);
      if (std::fabs(target - c) < 0.7f) c = target;
      else barMoving = true;
    }
    return static_cast<int>(c + 0.5f);
  };
  // 1行: 見出しを中央に、両側に棒と数字（多い側の数字を明るく）。値が無い側は「--」
  auto row = [&](int idx, const char* name, int y, bool okA, bool okB, double a, double b, double top, const std::string& ta, const std::string& tb) {
    const int my = y + rh2 / 2;
    if (!barsOnly) text(name, cx, my, J20, C_DIM, Datum::middle_center);
    for (int side = 0; side < 2; ++side) {
      const bool ok = side == 0 ? okA : okB;
      const double v = side == 0 ? a : b, o = side == 0 ? b : a;
      const int bw = tween(idx, side, ok && top > 0 ? static_cast<float>(bwMax * std::min(v, top) / top) : 0.0f), bx0 = side == 0 ? cx - lw / 2 - bwMax : cx + lw / 2;
      g->fillRect(bx0, my - 5, bwMax, 10, track);
      if (bw > 0) g->fillRect(side == 0 ? cx - lw / 2 - bw : bx0, my - 5, bw, 10, rpColor(m, side));
      if (!barsOnly)
        text(ok ? (side == 0 ? ta : tb) : std::string("--"), side == 0 ? RP_SX + 44 : RP_SX + RP_SW - 44, my + 1, B12,
             !ok ? C_LINE : v >= o ? C_TEXT : C_DIM, Datum::middle_center);
    }
  };
  auto num = [](const OStr& o) { return o.ok ? atof(o.v.c_str()) : 0.0; };

  // 支配率とパス。試合中に本体が記録していれば、再生位置の時点の値を出す（最後まで行ったら最終の値）。
  // 記録が無い試合は、試合全体の値を出す
  struct Now {
    bool ok[2] = {false, false};
    double poss[2] = {0, 0}, pass[2] = {0, 0}, acc[2] = {0, 0};
  } v;
  const bool rec = !m.snaps.empty();
  const pl::StatSnap* sn = nullptr;
  if (rec && !gRp.endMs)
    for (const pl::StatSnap& x : m.snaps)
      if (static_cast<float>(x.t) <= gRp.t) sn = &x;
  double passTop = 1;
  for (int side = 0; side < 2; ++side) {
    const OStr* st = side == 0 ? m.homeStat : m.awayStat;
    passTop = std::max(passTop, num(st[4]));
  }
  if (sn) {
    v.ok[0] = v.ok[1] = true;
    v.poss[0] = sn->possH / 10.0;
    v.poss[1] = sn->possA / 10.0;
    v.pass[0] = sn->passH;
    v.pass[1] = sn->passA;
    v.acc[0] = sn->accH;
    v.acc[1] = sn->accA;
  } else if (!rec || gRp.endMs) {
    for (int side = 0; side < 2; ++side) {
      const OStr* st = side == 0 ? m.homeStat : m.awayStat;
      v.ok[side] = st[0].ok && st[4].ok && st[5].ok;
      v.poss[side] = num(st[0]);
      v.pass[side] = num(st[4]);
      v.acc[side] = num(st[5]);
    }
  }  // 記録はあるが、最初の記録より前: まだ値が無い（「--」）
  passTop = std::max(passTop, std::max(v.pass[0], v.pass[1]));
  auto pct1 = [](double x) {
    char b[16];
    snprintf(b, sizeof b, "%.1f%%", x);
    return std::string(b);
  };
  const int P = RP_PY;
  if (!barsOnly) {
    // 上: 両チーム（アイコンと略称）
    logo(m.homeEspnId, 34, RP_SX + 18, P + 10);
    logo(m.awayEspnId, 34, RP_SX + RP_SW - 18 - 34, P + 10);
    if (m.home.ok) text(m.home.v, RP_SX + 62, P + 28, B12, rpColor(m, 0));
    if (m.away.ok) text(m.away.v, RP_SX + RP_SW - 62, P + 28, B12, rpColor(m, 1), Datum::middle_right);
    text("スタッツ", cx, P + 28, J20, C_DIM, Datum::middle_center);
    // 支配率とパスの囲み。再生位置までの値か、試合全体の値かを左上に書く
    g->fillRect(RP_SX + 10, P + 54, RP_SW - 20, 146, mix(C_CARD, C_CARD2, 55));
    g->fillRect(RP_SX + 10, P + 54, 4, 146, C_ACCENT);
    text(rec ? "試合中の記録（再生位置まで）" : "試合全体", RP_SX + 24, P + 68, J20, C_DIM);
  }
  {
    // 支配率: 大きな数字と、両チームで分け合う太い棒
    const int y = P + 84, bx = RP_SX + 24, bw = RP_SW - 48;
    if (!barsOnly) {
      text("支配率", cx, y + 14, J20, C_DIM, Datum::middle_center);
      text(v.ok[0] ? pct1(v.poss[0]) : std::string("--"), bx, y + 13, B18, v.ok[0] ? C_TEXT : C_LINE);
      text(v.ok[1] ? pct1(v.poss[1]) : std::string("--"), bx + bw, y + 13, B18, v.ok[1] ? C_TEXT : C_LINE, Datum::middle_right);
    }
    g->fillRect(bx, y + 32, bw, 14, track);
    if (v.ok[0] && v.ok[1] && v.poss[0] + v.poss[1] > 0) {
      const int w = tween(0, 0, static_cast<float>(bw * v.poss[0] / (v.poss[0] + v.poss[1])));
      g->fillRect(bx, y + 32, w - 2, 14, rpColor(m, 0));
      g->fillRect(bx + w + 2, y + 32, bw - w - 2, 14, rpColor(m, 1));
    }
  }
  {
    const int y0 = P + 138;
    row(1, "パス", y0, v.ok[0], v.ok[1], v.pass[0], v.pass[1], passTop, std::to_string(static_cast<int>(v.pass[0])), std::to_string(static_cast<int>(v.pass[1])));
    // パス成功率: 成功したパス ÷ パス
    const bool okA = v.ok[0] && v.pass[0] > 0, okB = v.ok[1] && v.pass[1] > 0;
    const double ra = okA ? 100.0 * v.acc[0] / v.pass[0] : 0, rb = okB ? 100.0 * v.acc[1] / v.pass[1] : 0;
    row(2, "パス成功率", y0 + rh2, okA, okB, ra, rb, 100, std::to_string(static_cast<int>(ra + 0.5)) + "%", std::to_string(static_cast<int>(rb + 0.5)) + "%");
  }
  // ここまでの数字（再生位置までに起きた分）
  if (!barsOnly) label("ここまでの数字", RP_SX + 20, P + 212);
  static const char* const kNames[kN] = {"シュート", "枠内シュート", "セーブ", "コーナーキック", "ファウル", "オフサイド", "イエローカード", "レッドカード"};
  for (int r = 0; r < kN; ++r)
    row(3 + r, kNames[r], P + 225 + r * rh2, true, true, cur[r][0], cur[r][1], std::max(1, std::max(fin[r][0], fin[r][1])),
        std::to_string(cur[r][0]), std::to_string(cur[r][1]));
  gRp.barAnim = barMoving;
  if (!barsOnly) gRp.panelDirty = false;
}

void rpScore(const pl::MatchReplay& m, int& hs, int& as);
// 再生位置を、画面の横位置 px にあたる時刻へ動かす（「試合の流れ」を押したとき、なぞっているとき）
void rpSeekX(int px) {
  const pl::MatchReplay* m = rpData();
  if (!m) return;
  int h0, a0, h1, a1;
  rpScore(*m, h0, a0);
  const bool ended = gRp.endMs != 0;
  const int x = std::min(std::max(px, RP_TX0), RP_TX1);
  gRp.t = static_cast<float>(x - RP_TX0) * std::max(1, m->total) / (RP_TX1 - RP_TX0);
  gRp.shown = 0;
  for (const pl::Play& p : m->plays)
    if (static_cast<float>(p.t) <= gRp.t) gRp.shown++;
  gRp.scene = -1;
  gRp.actor = -1;
  gRp.endMs = 0;
  gRp.panelDirty = true;
  gRp.pitchPush = gRp.tlPush = 2;
  rpScore(*m, h1, a1);
  if (h0 != h1 || a0 != a1 || ended) gRp.headDirty = true;  // 上のスコアやボタンが変わるときだけ描き直す
}

// 下の「試合の流れ」: 3分ごとに、どちらが攻めていたかを棒で出す（上がホーム、下がアウェー）。押す・なぞると、その時刻へ動く
void rpTimeline(const pl::MatchReplay& m) {
  card(MX, RP_TY, CW, RP_TH, C_CARD, 0);
  const int my = RP_TY + RP_TH / 2, total = std::max(1, m.total);
  auto xOf = [&](float t) { return RP_TX0 + static_cast<int>(std::min(std::max(t, 0.0f), static_cast<float>(total)) * (RP_TX1 - RP_TX0) / total); };
  // いまの時刻（直近の出来事の表示を借りる。始まる前は 0'）
  std::string ck = "0'";
  if (gRp.shown > 0 && gRp.shown <= static_cast<int>(m.plays.size()) && !m.plays[gRp.shown - 1].clock.empty()) ck = m.plays[gRp.shown - 1].clock;
  if (gRp.endMs) ck = "終了";
  text(ck, MX + 52, my - 11, isAscii(ck) ? B12 : J24, C_TEXT, Datum::middle_center);
  text("試合の流れ", MX + 52, my + 15, J20, C_DIM, Datum::middle_center);
  // 攻めの量: シュートやコーナーに重みを付けて、3分ごとに足す
  constexpr int kMaxBins = 48;
  int w[kMaxBins][2] = {};
  const int nb = std::min(kMaxBins, total / kRpBin + 1);
  int top = 1;
  for (const pl::Play& p : m.plays) {
    const int b = std::min(nb - 1, p.t / kRpBin);
    const int v = p.kind == pl::PlayKind::Goal ? 5 : p.kind == pl::PlayKind::ShotOn || p.kind == pl::PlayKind::Woodwork ? 4
                : p.kind == pl::PlayKind::ShotOff || p.kind == pl::PlayKind::ShotBlocked ? 3 : p.kind == pl::PlayKind::Corner ? 2 : 0;
    w[b][p.side] += v;
    top = std::max(top, w[b][p.side]);
  }
  const int half = RP_TH / 2 - 10;
  for (int b = 0; b < nb; ++b) {
    const int x0 = xOf(static_cast<float>(b * kRpBin)) + 1, x1 = xOf(static_cast<float>((b + 1) * kRpBin)) - 1;
    const bool past = static_cast<float>(b * kRpBin) <= gRp.t;
    for (int side = 0; side < 2; ++side) {
      if (!w[b][side] || x1 <= x0) continue;
      const int h = std::max(3, half * w[b][side] / top);
      const uint16_t col = rpColor(m, side);
      g->fillRect(x0, side == 0 ? my - 1 - h : my + 2, x1 - x0, h, past ? col : mix(C_CARD, col, 30));
    }
  }
  g->fillRect(RP_TX0, my, RP_TX1 - RP_TX0, 1, C_LINE);
  g->fillRect(xOf(static_cast<float>(m.half)), RP_TY + 6, 1, RP_TH - 12, C_LINE);  // 前半の終わり
  // 得点
  for (const pl::Play& p : m.plays) {
    if (p.kind != pl::PlayKind::Goal) continue;
    const int x = xOf(static_cast<float>(p.t)), y = p.side == 0 ? RP_TY + 12 : RP_TY + RP_TH - 12;
    const bool past = static_cast<float>(p.t) <= gRp.t;
    g->fillSmoothCircle(x, y, 8, past ? C_TEXT : mix(C_CARD, C_TEXT, 35));
    g->fillSmoothCircle(x, y, 4, past ? rpColor(m, p.side) : mix(C_CARD, rpColor(m, p.side), 50));
  }
  // いまの位置
  const int hx = xOf(gRp.t);
  g->fillRect(hx - 1, RP_TY + 4, 3, RP_TH - 8, C_TEXT);
  gRp.tlHead = hx;
}

// 再生位置を進める。画面全体の描き直しが要るなら true（スコアが変わったときなど）
bool rpAdvance(const pl::MatchReplay& m, uint32_t nowMs) {
  const uint32_t dt = std::min<uint32_t>(nowMs - gRp.lastMs, 200);
  gRp.lastMs = nowMs;
  const int n = static_cast<int>(m.plays.size());
  if (!gRp.playing || gRp.frozen) return false;
  if (gRp.scene >= 0) {
    const bool goal = m.plays[gRp.scene].kind == pl::PlayKind::Goal;
    gRp.sceneMs += dt;
    if (goal && !gRp.sceneScored && gRp.sceneMs >= gRp.moveMs + kRpFlyMs) {
      gRp.sceneScored = true;
      gRp.panelDirty = true;
      gRp.scoreAt = nowMs | 1;  // 数字をめくる
      gRp.scoreSide = m.plays[gRp.scene].side;
      return true;  // スコアを書き換える
    }
    if (!goal && !gRp.sceneScored && gRp.sceneMs >= gRp.moveMs + kRpFlyMs) {
      gRp.sceneScored = true;  // 数字に入れる
      gRp.panelDirty = true;
    }
    if (gRp.sceneMs >= rpSceneLen(m.plays[gRp.scene]) + (gRp.moveMs - kRpMoveMs)) {
      gRp.scene = -1;
      gRp.actor = -1;
      gRp.panelDirty = true;
    }
    return false;
  }
  if (gRp.endMs) return false;  // 終わったら止めたままにする（ピッチを押すと最初からもう一度）
  gRp.t += static_cast<float>(dt) * kRpSpeed / 1000.0f;
  while (gRp.shown < n && static_cast<float>(m.plays[gRp.shown].t) <= gRp.t) {
    const pl::Play& p = m.plays[gRp.shown];
    gRp.panelDirty = true;
    if (rpIsScene(p)) {
      // シュート、カード、交代: 時計を止めて、1つずつ見せる
      rpBeginScene(m, gRp.shown);
      gRp.t = static_cast<float>(p.t);
      return false;
    }
    gRp.shown++;
    if (p.kind == pl::PlayKind::Goal) return true;  // 位置の無い得点は、スコアだけ進める
  }
  if (gRp.t >= static_cast<float>(m.total)) {
    gRp.endMs = nowMs | 1;
    gDirty = true;  // 中央に「最初から」の印を出す
    return true;
  }
  return false;
}

// 別の試合になったら、最初から再生する
void rpSync(const pl::MatchReplay& m) {
  const std::string key = m.homeEspnId + ":" + m.awayEspnId + ":" + std::to_string(m.utc.ok ? m.utc.v : 0);
  if (key == gRp.key && gRp.sprVer == gSeenVer) return;
  gRp.lineSubs = -1;  // データが入れ替わったら、並びは作り直す
  if (key == gRp.key) return;
  gRp.key = key;
  rpRestart(false);  // 再生ボタンを押すまでは始めない
  gRp.actor = -1;
  gRp.sprDrawn = -1;
  gRp.lastMs = lgfx::millis();
}

// ---- リプレイのチーム ----（どのチームの試合を見るかを選ぶ）
void openRpTeam() {
  gMode = M_RPTEAM;
  gDirty = true;
}
void drawRpTeam() {
  drawModalHeader("リプレイを見るチーム");
  button(W - MX - 150, 14, 150, 48, "閉じる", false, []() { gMode = M_NORMAL; });
  const pl::Team* ft = favTeam();
  const std::string cur = rpTeamId();
  const int gap = 8, cols = 4, bw = (CW - gap * (cols - 1)) / cols, n = static_cast<int>(std::min<size_t>(d.teams.data.size(), 20));
  const int rowsN = std::max(1, (n + cols - 1) / cols), bh = std::min(100, (CB - CY - 34 - gap * (rowsN - 1)) / rowsN);
  if (!d.teams.ok()) {
    const Ph ph = phFor(d.teams.st);
    message(ph.wide, ph.color);
    return;
  }
  for (int i = 0; i < n; ++i) {
    const pl::Team& t = d.teams.data[i];
    const int x = MX + (i % cols) * (bw + gap), y = CY + (i / cols) * (bh + gap);
    const bool sel = !t.espnId.empty() && t.espnId == cur, fav = ft && ft->id == t.id, can = !t.espnId.empty();
    card(x, y, bw, bh, sel ? mix(C_CARD2, C_ACCENT, 30) : C_CARD, 14);
    if (sel) g->fillRect(x, y, 6, bh, C_ACCENT);
    const int ls = std::min(56, bh - 16);
    logo(t.logoKey(), ls, x + 16, y + (bh - ls) / 2);
    OStr nm;
    nm.set(t.shortName);
    strCell(nm, Ph{"", "", C_DIM}, x + 24 + ls, y, bw - 32 - ls - (fav ? 96 : 0), bh, 1, can ? C_TEXT : C_LINE, 0);
    if (fav) text("お気に入り", x + bw - 14, y + bh / 2, J20, C_ACCENT, Datum::middle_right);
    if (!can) continue;  // データ元（ESPN）のチームと対応が取れていない
    const std::string id = t.espnId;
    gBtns.push_back({x, y, bw, bh, [id, fav]() {
                       gRpTeam = fav ? std::string() : id;
                       gRpSel = 0;
                       store::openReplayTeam(gRpTeam);  // お気に入りに戻すときは、空を渡して取り直しをやめる
                       gMode = M_NORMAL;
                     }});
  }
  text("選んだチームの直近3試合を取りに行きます。初めてのチームは、表示まで少し時間がかかります。", CM, CB - 14, J20, C_DIM, Datum::middle_center);
}

void drawReplay() {
  // 選んでいたチームがこのリーグに無くなったら（リーグを切り替えたなど）、お気に入りチームに戻す
  if (!gRpTeam.empty()) {
    bool found = false;
    for (const pl::Team& t : d.teams.data)
      if (t.espnId == gRpTeam) found = true;
    if (!found && d.teams.ok()) gRpTeam.clear();
  }
  const pl::Result<std::vector<pl::MatchReplay>>& res = rpResult();
  drawChrome(noteOf(res));
  if (rpTeamId().empty()) {
    // お気に入りが無くても、チームを選べば見られる
    card(MX, CY, CW, RP_HH, C_CARD, 18);
    button(MX + 14, CY + 8, 260, RP_HH - 16, "チームを選ぶ", false, []() { openRpTeam(); }, J24);
    message("見たいチームを選んでください");
    return;
  }
  const pl::MatchReplay* m = rpData();
  if (!m) {
    // まだ届いていない、または取れなかった。チームを選び直せるよう、上の帯とボタンは出す
    card(MX, CY, CW, RP_HH, C_CARD, 18);
    g->fillRect(MX, CY, 6, RP_HH, C_ACCENT);
    rpTeamButton();
    if (const pl::Team* t = [&]() -> const pl::Team* {
          for (const pl::Team& x : d.teams.data)
            if (x.espnId == rpTeamId()) return &x;
          return nullptr;
        }())
      text(t->name, MX + 92, CY + RP_HH / 2, J24, C_TEXT);
    const Ph ph = phFor(res.ok() ? Status::NotLoaded : res.st);
    message(ph.wide, ph.color);
    return;
  }
  rpSync(*m);
  if (gRp.shown > static_cast<int>(m->plays.size())) gRp.shown = static_cast<int>(m->plays.size());
  rpHeader(*m, true);
  rpRenderPitch(*m);
  rpOverlay(*m);
  rpPanel(*m);
  rpTimeline(*m);
  // ピッチを押すと、再生と一時停止。最後まで行ったあとは、最初からもう一度
  gBtns.push_back({RP_PX, RP_PY, RP_PW, RP_PH, []() {
                     if (gRp.endMs) rpRestart();
                     else gRp.playing = !gRp.playing;
                     gRp.panelDirty = true;
                   }});
}

uint32_t gLastDrawMs = 0, gLastPushMs = 0;  // 直近の描画と転送にかかった時間（確認用）

void draw() {
  ++gFrame;
#ifdef ESP_PLATFORM
  const uint32_t drawT0 = lgfx::millis();
#endif
  gBase = Rect{0, 0, W, H};
  gScroll.on = false;
  gRowTap = nullptr;
  clipReset();
  gBtns.clear();
  if (!gUseCanvas) M5.Display.startWrite();
  if (gMode == M_WIFI) {
    drawWifi();
  } else if (gMode == M_KEYS) {
    drawKeys();
  } else if (gMode == M_RESET) {
    drawReset();
  } else if (gMode == M_UPDATE) {
    drawUpdate();
  } else if (gMode == M_CITY) {
    drawCity();
  } else if (gMode == M_RPTEAM) {
    drawRpTeam();
  } else if (gMode == M_MATCH) {
    drawMatch();
  } else if (gMode == M_STATUS) {
    drawStatus();
  } else if (gMode == M_PLAYER) {
    drawPlayer();
  } else {
    switch (gTab) {
      case T_HOME: drawHome(); break;
      case T_TABLE: drawTable(); break;
      case T_CAL: drawCalendar(); break;
      case T_TEAM: drawTeam(); break;
      case T_REPLAY: drawReplay(); break;
      default: drawSettings(); break;
    }
  }
  gBase = Rect{0, 0, W, H};
  clipReset();
#ifdef ESP_PLATFORM
  const uint32_t drawT1 = lgfx::millis();
#endif
  if (gUseCanvas && gFb) {
    composeToPanel(panelBack());
    panelPresent();
    gPanelStale = gFbCount == 2;  // もう一方は、まだ前の画面のまま
  } else if (gUseCanvas && gPushRot >= 0) {
    // 裏の画面はパネルと同じ並びで持っているので、回転なしの向きにして行ごとにまとめて写す
    M5.Display.setRotation((gPushRot + (gFlip ? 2 : 0)) & 3);
    gCanvas.pushSprite(&M5.Display, 0, 0);
    M5.Display.setRotation(gRot);
  } else if (gUseCanvas)
    gCanvas.pushSprite(0, 0);
  else
    M5.Display.endWrite();
#ifdef ESP_PLATFORM
  gLastDrawMs = drawT1 - drawT0;
  gLastPushMs = lgfx::millis() - drawT1;
  log_d("draw tab=%d mode=%d: 描画 %lu ms + 転送 %lu ms", gTab, gMode, static_cast<unsigned long>(gLastDrawMs),
        static_cast<unsigned long>(gLastPushMs));
#endif
}

// リプレイの再生中の1コマ。変わった範囲だけを描き直して、その範囲だけを表示用メモリへ写す:
//   何も起きていない間 … 下の「試合の流れ」の、いまの位置の線だけ
//   シュートや得点を見せている間 … 選手とボールが動く範囲だけ
//   印が増えた、選手が動き始めた・戻った … ピッチ全体（その1〜2コマだけ）
void replayFrame() {
  const pl::MatchReplay* m = rpData();
  if (!m || gRp.key.empty()) return;
  const uint32_t now = lgfx::millis();
  if (gRpScrub) {
    gRp.lastMs = now;  // なぞっている間は時間を進めない
  } else if (rpAdvance(*m, now)) {
    gRp.headDirty = true;  // スコアやボタンの表示が変わる
  }
  if (!gUseCanvas) {
    // 裏の画面が無いときは、部分的な描き直しができない。変わったときだけ全体を描く
    if (gRp.headDirty || gRp.panelDirty || gRp.scene >= 0) gDirty = true;
    return;
  }
  gBase = Rect{0, 0, W, H};
  clipReset();
  const size_t btn0 = gBtns.size();
  // ピッチ
  if (rpSyncSprite(*m)) gRp.pitchPush = 2;
  const bool moving = gRp.scene >= 0 && gRp.playing && !gRp.frozen && !gRpScrub;
  Rect prs[6];  // 今回写すピッチの範囲
  int pn = 0;
  if (gRp.pitchPush > 0) {
    prs[pn++] = {RP_PX, RP_PY, RP_PW, RP_PH};
    gRp.pitchPush--;
    gRp.settle = 0;
  } else if (moving) {
    pn = rpSceneRects(*m, prs);
    if (pn > 0) {
      gRp.settle = 2;
    } else if (gRp.settle > 0) {
      // 動きが終わったあと: 表示用メモリは2枚あるので、止まった絵を両方に行き渡らせる
      pn = rpSceneRects(*m, prs, true);
      gRp.settle--;
    }
  }
  if (pn > 0) {
    for (int i = 0; i < pn; ++i) rpCopy(*m, prs[i]);
    // 動くものは、写した範囲の外にはみ出さないようにする（範囲が複数のときは、どれもその中に収まる作りにしてある）
    gBase = pn == 1 ? prs[0] : Rect{RP_PX, RP_PY, RP_PW, RP_PH};
    clipReset();
    rpOverlay(*m);
    gBase = Rect{0, 0, W, H};
    clipReset();
  }
  // 下の「試合の流れ」: いまの位置の線が動いたときだけ
  {
    const int total = std::max(1, m->total);
    const int hx = RP_TX0 + static_cast<int>(std::min(std::max(gRp.t, 0.0f), static_cast<float>(total)) * (RP_TX1 - RP_TX0) / total);
    if (hx != gRp.tlHead || gRp.panelDirty) {
      rpTimeline(*m);
      gRp.tlPush = 2;
    }
  }
  const bool tl = gRp.tlPush > 0;
  if (tl) gRp.tlPush--;
  bool bars = false;
  if (gRp.panelDirty) {
    rpPanel(*m);
    gRp.panelPush = 2;
  } else if (gRp.barAnim) {  // 棒が伸び縮みしている間は、棒だけを毎コマ描き直す
    rpPanel(*m, true);
    gRp.barPush = 2;
  }
  if (gRp.barPush > 0) {
    bars = true;
    gRp.barPush--;
  }
  // スコアの数字がめくれている間は、上の帯を毎コマ描き直す（終わったあとの1コマで、止まった表示にする）
  if (gRp.scoreAt && now - gRp.scoreAt < kRpScoreMs + 80) gRp.headDirty = true;
  const bool panel = gRp.panelPush > 0;
  if (panel) gRp.panelPush--;
  if (gRp.headDirty) {
    rpHeader(*m, false);
    gRp.headPush = 2;
  }
  const bool head = gRp.headPush > 0;
  if (head) gRp.headPush--;
  gBtns.resize(btn0);
  if (pn <= 0 && !tl && !panel && !head && !bars) return;  // 何も変わっていない
  ++gFrame;
#ifdef ESP_PLATFORM
  const uint32_t t1 = lgfx::millis();
#endif
  if (gFb) {
    uint16_t* back = panelBack();
    if (gPanelStale) {
      composeToPanel(back);  // 見えていない方が前の画面のままなら、今回だけ全体を写す
    } else {
      const uint16_t* cv = static_cast<const uint16_t*>(gCanvas.getBuffer());
      for (int i = 0; i < pn; ++i)
        if (prs[i].w > 0 && prs[i].h > 0) blitToPanel(back, cv, prs[i].x, prs[i].y, prs[i].w, prs[i].h);
      if (tl) blitToPanel(back, cv, MX, RP_TY, CW, RP_TH);
      if (panel) blitToPanel(back, cv, RP_SX, RP_PY, RP_SW, RP_PH);
      else if (bars) blitToPanel(back, cv, RP_SX, RP_BARS_Y, RP_SW, RP_BARS_H);
      if (head) blitToPanel(back, cv, MX, CY, CW, RP_HH);
    }
    panelPresent();
    gPanelStale = false;
  } else if (gPushRot >= 0) {
    M5.Display.setRotation((gPushRot + (gFlip ? 2 : 0)) & 3);
    gCanvas.pushSprite(&M5.Display, 0, 0);
    M5.Display.setRotation(gRot);
  } else {
    gCanvas.pushSprite(0, 0);
  }
#ifdef ESP_PLATFORM
  gLastDrawMs = t1 - now;
  gLastPushMs = lgfx::millis() - t1;
#endif
}

void handleTouch();
extern bool gForceData;
void onTap(int x, int y) {
  store::touched();
  // リプレイの「試合の流れ」（指で触れたときは handleTouch が先に扱う。ここは確認用の操作のため）
  if (gMode == M_NORMAL && gTab == T_REPLAY && rpData() && y >= RP_TY - 6 && x >= RP_TX0 - 24 && x <= RP_TX1 + 24) {
    rpSeekX(x);
    return;
  }
  // 描画中に登録したボタンを後ろから調べる（後から描いたものが手前）
  for (int i = static_cast<int>(gBtns.size()) - 1; i >= 0; --i) {
    const Btn& b = gBtns[i];
    if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
      auto fn = b.fn;  // 実行中にボタン一覧が作り直されても安全なように写しを取る
      fn();
      gDirty = true;
      gForceData = true;
      return;
    }
  }
  // スクロールする一覧の行
  if (gRowTap && gScroll.on && gScroll.pos && gScroll.rh > 0 && x >= gScroll.x && x < gScroll.x + gScroll.w && y >= gScroll.y &&
      y < gScroll.y + gScroll.h) {
    const int row = (y - gScroll.y + *gScroll.pos) / gScroll.rh;
    if (row >= 0 && row * gScroll.rh < gScroll.content) {
      auto fn = gRowTap;
      fn(row);
      gDirty = true;
      gForceData = true;
    }
  }
}

// スクロール中の1コマ: 一覧の範囲だけを、取っておいた行から写す（指に付いてくるよう、できるだけ速く）
void drawListFrame() {
  if (!gScroll.on || !gScroll.pos || !gList.ok) {
    draw();
    return;
  }
#ifdef ESP_PLATFORM
  const uint32_t t0 = lgfx::millis();
#endif
  const int pos = *gScroll.pos;
  listRender(pos / gList.rh, (pos + gScroll.h - 1) / gList.rh, gList.rows);
  ListBar b;
  const bool bar = listBar(b);
#ifdef ESP_PLATFORM
  const uint32_t t1 = lgfx::millis();
  if (gFb) {
    // 見えていない方に描いてから切り替える。そちらが前の画面のままなら、今回だけ全体を写す
    (void)bar;
    if (gPanelStale)
      composeToPanel(panelBack());
    else
      listToPanel(panelBack());
    panelPresent();
    gPanelStale = false;
    gLastDrawMs = t1 - t0;
    gLastPushMs = lgfx::millis() - t1;
    return;
  }
#endif
  listToCanvas();
  if (bar) g->fillRect(b.x, b.y, 4, b.h, C_LINE);
  if (gUseCanvas) gCanvas.pushSprite(0, 0);
}

// 本体の傾きを見て、画面の向きを合わせる（逆さに立てたら180度回す）。
// 平らに置いたときはどちらが上か決められないので、直前の向きのままにする。
void pollOrientation() {
#ifdef ESP_PLATFORM
  static uint32_t nextAt = 0;
  static int want = -1, count = 0;
  const uint32_t now = lgfx::millis();
  if (static_cast<int32_t>(now - nextAt) < 0) return;
  nextAt = now + 250;
  float ax = 0, ay = 0, az = 0;
  if (!M5.Imu.update() || !M5.Imu.getAccel(&ax, &ay, &az)) return;
  // 横長で立てたとき、重力は x 軸の向きに掛かる（実機で確認: 180度回転が正しい向きのとき x は約 -1）
  const int dir = ax < -0.5f ? 1 : ax > 0.5f ? 0 : -1;
  if (dir < 0 || dir == (gFlip ? 1 : 0)) {
    want = -1;
    count = 0;
    return;
  }
  // 持ち上げた拍子などで切り替わらないよう、同じ向きが約1秒続いたときだけ切り替える
  if (dir != want) {
    want = dir;
    count = 0;
  }
  if (++count >= 4) {
    setFlip(dir == 1);
    want = -1;
    count = 0;
  }
#endif
}

// 指の動きを見て、押した・なぞった・横に払ったを区別する
struct TouchState {
  bool active = false, moved = false, scrolling = false;
  bool scrub = false;  // リプレイの「試合の流れ」をなぞっているか
  int sx = 0, sy = 0, lastY = 0, startPos = 0;
  uint32_t lastMs = 0;
};
TouchState gTouch;
bool gForceData = true;   // データの変化を、まとめずにすぐ画面へ反映するか
uint32_t gLastDataMs = 0;
float gFling = 0;        // 指を離したあとの惰性（1ミリ秒あたりのピクセル）
uint32_t gFlingMs = 0;
bool gDirtyList = false;  // 一覧だけ描き直せばよい

void scrollBy(int dy) {
  if (!gScroll.on || !gScroll.pos) return;
  const int maxPos = std::max(0, gScroll.content - gScroll.h);
  const int np = std::min(std::max(*gScroll.pos + dy, 0), maxPos);
  if (np == *gScroll.pos) {
    gFling = 0;
    return;
  }
  *gScroll.pos = np;
  gDirtyList = true;
}

void handleTouch() {
  auto t = M5.Touch.getDetail();
  const uint32_t now = lgfx::millis();
  if (t.wasPressed()) {
    gTouch = TouchState{};
    gTouch.active = true;
    gTouch.sx = t.x;
    gTouch.sy = gTouch.lastY = t.y;
    gTouch.lastMs = now;
    gFling = 0;
    store::touched();
    // リプレイの「試合の流れ」に触れたら、指の位置へ再生位置を動かす（なぞっている間、付いてくる）
    if (gMode == M_NORMAL && gTab == T_REPLAY && rpData() && t.y >= RP_TY - 6 && t.x >= RP_TX0 - 24 && t.x <= RP_TX1 + 24) {
      gTouch.scrub = true;
      gRpScrub = true;
      rpSeekX(t.x);
    }
  } else if (gTouch.active && gTouch.scrub && t.isPressed()) {
    if (t.x != gTouch.lastY) {  // lastY を、直前の横位置の覚えとして使う
      gTouch.lastY = t.x;
      rpSeekX(t.x);
    }
  } else if (gTouch.active && t.isPressed()) {
    const int dx = t.x - gTouch.sx, dy = t.y - gTouch.sy;
    if (!gTouch.moved && (abs(dx) > 16 || abs(dy) > 16)) {
      gTouch.moved = true;
      // 一覧の中で縦に動かし始めたら、スクロールとして扱う
      gTouch.scrolling = gScroll.on && abs(dy) >= abs(dx) && gTouch.sx >= gScroll.x && gTouch.sx < gScroll.x + gScroll.w &&
                         gTouch.sy >= gScroll.y && gTouch.sy < gScroll.y + gScroll.h;
      gTouch.lastY = t.y;
      gTouch.lastMs = now;
    }
    if (gTouch.scrolling && t.y != gTouch.lastY) {
      const int step = gTouch.lastY - t.y;
      const uint32_t dt = std::max<uint32_t>(1, now - gTouch.lastMs);
      gFling = 0.6f * gFling + 0.4f * (static_cast<float>(step) / dt);
      gTouch.lastY = t.y;
      gTouch.lastMs = now;
      scrollBy(step);
    }
  }
  if (t.wasReleased() && gTouch.active) {
    gTouch.active = false;
    if (gTouch.scrub) {
      gRpScrub = false;  // なぞり終わり。その位置から再生が続く
    } else if (!gTouch.moved) {
      onTap(gTouch.sx, gTouch.sy);
    } else if (gTouch.scrolling) {
      if (now - gTouch.lastMs > 120) gFling = 0;  // 止めてから離したら、惰性は付けない
      gFlingMs = now;
    }
    if (!gTouch.scrolling) gFling = 0;
  }
  // 惰性で少し進んで止まる
  if (!gTouch.active && (gFling > 0.05f || gFling < -0.05f)) {
    const uint32_t dt = std::min<uint32_t>(now - gFlingMs, 100);
    if (dt >= 10) {
      gFlingMs = now;
      scrollBy(static_cast<int>(gFling * dt));
      for (uint32_t k = 0; k < dt; k += 10) gFling *= 0.95f;
    }
  }
}

}  // namespace

namespace ui {

void begin() {
  gFlip = store::flipped();
  gRot = gFlip ? 1 : 3;
  M5.Display.setRotation(gRot);  // 横長（1280×720）。タッチの位置も、この向きに合わせて返ってくる
  M5.Display.setBrightness(cfg::kBrightDay);
  M5.Display.fillScreen(C_DARK);
  gCanvas.setPsram(true);
  // 1画面分を裏で描いてから一度に転送する（ちらつき防止）。確保できなければ直接描く。
#ifdef ESP_PLATFORM
  // Tab5のパネルは縦長（720×1280）で、横長の表示は回転で作っている。
  // いちばん速いのは、裏の画面を横長で持ち（塗りつぶしが速い）、パネルの表示用メモリへ自前で回して写す方法。
  if (M5.getBoard() == m5::board_t::board_M5Tab5) {
    auto* dsi = static_cast<lgfx::Panel_DSI*>(M5.Display.getPanel());
    const auto& pc = dsi->config();
    const size_t nfb = dsi->getBufferCount();
    void* fb = (nfb == 1 || nfb == 2) ? dsi->getBuffer(0) : nullptr;
    if (fb && pc.panel_width == H && pc.panel_height == W && pc.memory_width == pc.panel_width && (pc.offset_rotation & 7) == 0 &&
        M5.Display.getColorDepth() == lgfx::rgb565_nonswapped) {
      gCanvas.setColorDepth(M5.Display.getColorDepth());
      if (gCanvas.createSprite(W, H) != nullptr) {
        gUseCanvas = true;
        gFb = gFbs[0] = static_cast<uint16_t*>(fb);
        gFbs[1] = nfb == 2 ? static_cast<uint16_t*>(dsi->getBuffer(1)) : nullptr;
        gFbCount = gFbs[1] ? 2 : 1;
        const size_t vis = M5.Display.getVisibleBufferIndex();
        gFbVisible = vis == 1 ? 1 : 0;
        gFbStride = pc.panel_width;
      }
    }
    if (gFb && gFbStride == H) {
      ppa_client_config_t cc = {};
      cc.oper_type = PPA_OPERATION_SRM;
      if (ppa_register_client(&cc, &gPpa) != ESP_OK) gPpa = nullptr;
    }
    log_i("表示用メモリへの直接転送: %s（%d 枚、回転の専用回路: %s）", gFb ? "使う" : "使えない", gFbCount, gPpa ? "使う" : "使わない");
  }
  // それが使えないとき: 裏の画面をパネルと同じ縦長で持ち、描くときに回転させる（転送は速いが、描くのは遅い）
  if (!gUseCanvas) {
    const auto& pc = M5.Display.getPanel()->config();
    const int off = pc.offset_rotation & 3;
    gCanvas.setColorDepth(M5.Display.getColorDepth());
    log_i("panel %dx%d offset=%d depth=%d", pc.panel_width, pc.panel_height, off, static_cast<int>(M5.Display.getColorDepth()));
    gUseCanvas = gCanvas.createSprite(pc.panel_width, pc.panel_height) != nullptr;
    log_i("canvas %s", gUseCanvas ? "ok" : "確保できず");
    if (gUseCanvas) {
      gCanvas.setRotation((gRot + off) & 3);
      gPushRot = (4 - off) & 3;
      if (gCanvas.width() != W || gCanvas.height() != H) {  // 想定と違う大きさなら、遅くても確実な方法に戻す
        gCanvas.deleteSprite();
        gUseCanvas = false;
        gPushRot = -1;
      }
    }
  }
  if (!gUseCanvas) {
    gCanvas.setColorDepth(16);
    gUseCanvas = gCanvas.createSprite(W, H) != nullptr;
  }
#else
  gCanvas.setColorDepth(16);
  gUseCanvas = gCanvas.createSprite(W, H) != nullptr;
#endif
  g = gUseCanvas ? static_cast<lgfx::LovyanGFX*>(&gCanvas) : static_cast<lgfx::LovyanGFX*>(&M5.Display);
  if (!store::favorite()) gTab = T_SET;  // 初回はお気に入りの選択から
  // 接続先が保存されていなければ、最初にWi-Fi設定を開く
  store::WifiInfo wi;
  store::wifiInfo(wi);
  if (!wi.hasSaved) openWifi();
}

void tap(int x, int y) {
  onTap(x, y);
  gDirty = true;
}

void scroll(int dy) { scrollBy(dy); }

#if defined(PL_DEBUG_SERIAL) && defined(ESP_PLATFORM)
void debugBattery(Print& out) {
  out.printf("\nPLBATT have=%d level=%d charging=%d plugged=%d mv=%d ma=%d\n", gBatt.have ? 1 : 0, gBatt.level, gBatt.charging ? 1 : 0, gBatt.plugged ? 1 : 0, gBatt.mv, gBatt.ma);
}
// 確認用: 画像回転の専用回路（PPA）で写した結果が、今の転送と同じになるかを調べ、かかった時間を送る
void debugPpa(Print& out) {
  if (!gFb || !gUseCanvas) {
    out.print("\nPLPPA 使えない\n");
    return;
  }
  const size_t size = static_cast<size_t>(W) * H * 2;
  uint16_t* a = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM));
  uint16_t* b = static_cast<uint16_t*>(heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM));
  ppa_client_handle_t h = nullptr;
  ppa_client_config_t cc = {};
  cc.oper_type = PPA_OPERATION_SRM;
  const esp_err_t reg = ppa_register_client(&cc, &h);
  if (!a || !b || reg != ESP_OK) {
    out.printf("\nPLPPA 準備に失敗 reg=%d\n", static_cast<int>(reg));
  } else {
    const uint32_t t0 = lgfx::millis();
    blitToPanel(a, static_cast<const uint16_t*>(gCanvas.getBuffer()), 0, 0, W, H);
    const uint32_t swMs = lgfx::millis() - t0;
    for (int angle = 0; angle < 4; ++angle) {
      memset(b, 0, size);
      ppa_srm_oper_config_t op = {};
      op.in.buffer = gCanvas.getBuffer();
      op.in.pic_w = W;
      op.in.pic_h = H;
      op.in.block_w = W;
      op.in.block_h = H;
      op.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
      op.out.buffer = b;
      op.out.buffer_size = size;
      op.out.pic_w = H;
      op.out.pic_h = W;
      op.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
      op.rotation_angle = static_cast<ppa_srm_rotation_angle_t>(angle);
      op.scale_x = 1.0f;
      op.scale_y = 1.0f;
      op.mode = PPA_TRANS_MODE_BLOCKING;
      const uint32_t t1 = lgfx::millis();
      const esp_err_t err = ppa_do_scale_rotate_mirror(h, &op);
      const uint32_t ms = lgfx::millis() - t1;
      size_t diff = 0;
      for (size_t i = 0; i < size / 2; ++i) diff += a[i] != b[i];
      out.printf("\nPLPPA angle=%d err=%d %lu ms 違う画素=%u（自前の転送は %lu ms、flip=%d）\n", angle, static_cast<int>(err),
                 static_cast<unsigned long>(ms), static_cast<unsigned>(diff), static_cast<unsigned long>(swMs), gFlip ? 1 : 0);
    }
  }
  if (h) ppa_unregister_client(h);
  heap_caps_free(a);
  heap_caps_free(b);
  out.print("\nPLEND\n");
}
#endif
// 画面が動いている最中か（スクロール中、指が触れている、リプレイの再生中）。その間は、呼び出し側の待ち時間を短くする
bool busy() {
  if (gTouch.active || gFling > 0.05f || gFling < -0.05f) return true;
  return gMode == M_NORMAL && gTab == T_REPLAY && gRp.playing && !gRp.endMs && !gRp.frozen && rpData() != nullptr;
}
unsigned lastDrawMs() { return gLastDrawMs; }
unsigned lastPushMs() { return gLastPushMs; }

#ifdef PL_DEBUG_SERIAL
// 確認用: いま表示している画面を1行ずつ送る。PC側の tools/tab5_debug.py が受け取る。
// 1行は「~行番号:RGB565（上位バイトが先）をBase64にしたもの」。ログの出力と混ざって壊れた行は、PC側が取り直す。
// first が負なら大きさだけを送る。
void debugShot(Print& out, int first, int last) {
  static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (!gUseCanvas) {
    out.print("\nPLSHOT 0 0\n");
    return;
  }
  if (first < 0) {
    out.printf("\nPLSHOT %d %d\n", W, H);
    return;
  }
  if (gList.rot && gScroll.on && gList.ok && first == 0) {
    // 一覧は表示用メモリへ直接写しているので、取り込みの前に裏の画面へも写す
    const uint32_t keep = gFrame;
    listToCanvas();
    ListBar b;
    if (listBar(b)) gCanvas.fillRect(b.x, b.y, 4, b.h, C_LINE);
    gFrame = keep + 1;
  }
  std::vector<lgfx::rgb888_t> row(W);
  std::vector<uint8_t> raw(W * 2 + 2);
  std::string text;
  for (int y = std::max(0, first); y <= last && y < H; ++y) {
    gCanvas.readRect(0, y, W, 1, row.data());
    for (int x = 0; x < W; ++x) {
      const uint16_t c = static_cast<uint16_t>(((row[x].r & 0xF8) << 8) | ((row[x].g & 0xFC) << 3) | (row[x].b >> 3));
      raw[x * 2] = static_cast<uint8_t>(c >> 8);
      raw[x * 2 + 1] = static_cast<uint8_t>(c);
    }
    // 行ごとに検査用の合計を付ける（PC側で照合し、合わない行は取り直す）
    uint32_t sum = 0;
    for (int i = 0; i < W * 2; ++i) sum = (sum * 31 + raw[i]) & 0xFFFFFF;
    char head[48];
    snprintf(head, sizeof head, "\n~%d:%u:%06x:", y, static_cast<unsigned>(gFrame), static_cast<unsigned>(sum));
    text = head;
    for (int i = 0; i < W * 2; i += 3) {  // W*2 は3の倍数でないので、末尾は0で埋めて送る（PC側で切り落とす）
      const uint32_t v = (raw[i] << 16) | (raw[i + 1] << 8) | raw[i + 2];
      text += kB64[(v >> 18) & 63];
      text += kB64[(v >> 12) & 63];
      text += kB64[(v >> 6) & 63];
      text += kB64[v & 63];
    }
    text += "\n";
    size_t sent = 0;
    for (int tries = 0; sent < text.size() && tries < 2000; ++tries) {
      const size_t n = out.write(reinterpret_cast<const uint8_t*>(text.data()) + sent, text.size() - sent);
      sent += n;
      if (!n) delay(1);
    }
  }
  out.print("\nPLEND\n");
}
#endif

void setTab(int tab) {
  if (tab >= 0 && tab < T_N) gTab = tab;
  gDirty = true;
}

// 確認用: リプレイを sec 秒の位置で止める。sceneMs が0以上なら、そこまでで最後の得点の場面を、その経過で止める
void replaySeek(int sec, int sceneMs) {
  const pl::MatchReplay* m = rpData();
  if (!m) return;
  rpSync(*m);
  gRp.t = static_cast<float>(sec);
  gRp.shown = 0;
  for (const pl::Play& p : m->plays)
    if (p.t <= sec) gRp.shown++;
  gRp.scene = -1;
  gRp.actor = -1;
  gRp.endMs = 0;
  gRp.playing = true;
  gRp.frozen = sec >= 0;
  if (sceneMs >= 0)
    for (int i = gRp.shown - 1; i >= 0; --i)
      if (rpIsScene(m->plays[i])) {
        gRp.lineSubs = -1;
        rpBeginScene(*m, i);
        gRp.sceneMs = static_cast<uint32_t>(sceneMs);
        gRp.sceneScored = gRp.sceneMs >= gRp.moveMs + kRpFlyMs;
        break;
      }
  gRp.panelDirty = true;
  gDirty = true;
}

void loop() {
  handleTouch();
  // リプレイのタブへ来たときは、止めた状態から始める（いきなり動き出さない）
  static int lastTab = -1;
  if (gTab != lastTab) {
    if (gTab == T_REPLAY) gRp.playing = false;
    lastTab = gTab;
  }
  if (!gTouch.active) pollOrientation();
  if (!gTouch.active) pollBattery(lgfx::millis());

  // データが変わったら描き直す。ただし、エンブレムが1枚届くたびに描き直すと操作の邪魔になるので、
  // 0.4秒に1回までにまとめ、指が触れている間とスクロール中は後回しにする（自分で操作した直後はすぐ反映する）
  const uint32_t nowMs = lgfx::millis();
  const bool busy = gTouch.active || gFling > 0.05f || gFling < -0.05f;
  if (store::version() != gSeenVer && (gForceData || (!busy && nowMs - gLastDataMs >= 400))) {
    gForceData = false;
    gLastDataMs = nowMs;
    gSeenVer = store::version();
    const int before = d.league;
    store::snapshot(d);
    if (d.league != before) clearLogoCache();  // リーグが変わったら、縮小済みのアイコンを作り直す
    gLogoWarm = true;  // 新しく届いたアイコンがあるかもしれない
    gDirty = true;
  }
  pollWifi();
  pollUpdate();
  // 試合中の試合の詳細を開いている間は、30秒ごとにスタッツを取り直す
  if (gMode == M_MATCH && gMx.played && !busy && nowMs - gMx.askedMs >= 30000 && matchPlaying()) askMatch();

  // 1分ごとに時計を更新し、夜間は画面を暗くする
  const int64_t now = nowEpoch();
  if (now) {
    const int minute = static_cast<int>((now / 60) % 1440);
    if (minute != gLastMinute) {
      gLastMinute = minute;
      applyBrightness();
      gDirty = true;
    }
  }


  if (gDirty) {
    gDirty = gDirtyList = false;
    draw();
  } else if (gDirtyList) {
    gDirtyList = false;
    drawListFrame();
  } else if (gMode == M_NORMAL && gTab == T_REPLAY && (!gTouch.active || gTouch.scrub)) {
    replayFrame();
  } else if (!gTouch.active && gFling > -0.05f && gFling < 0.05f) {
    if (gPanelStale && gFb) {
      // 手が空いている間に、見えていない方の表示用メモリも今の画面にそろえておく（次のスクロールを待たせない）
      composeToPanel(panelBack());
      gPanelStale = false;
    } else if (gScroll.on && gList.ok && listRender(0, gList.rows - 1, 1)) {
      // まだ描いていない行を1つずつ先に描いておく（スクロールしたときに待たせない）
    } else {
      logoWarmStep();
    }
  }
}

}  // namespace ui
