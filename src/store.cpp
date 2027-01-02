#include "store.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <M5Unified.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <string.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>

#include "config.h"
#include "net.h"
#include "pl_parse.h"
#include "secrets.h"

using pl::Src;
using pl::Status;

// データ元の割り当て（主 → 予備）
//   チーム一覧 : football-data.org → ESPN
//   順位表     : football-data.org → ESPN
//   日程       : football-data.org → FPL
//   ライブ     : ESPN → 日程データから組み立て（得点者なし）
//   選手       : ESPN → 本体に保存したCSV → football-data.org → FPL
//                変わりにくい項目は本体内蔵のCSVファイルに保存し、起動直後はそこから表示する
//   スタッツ   : ESPN → FPL（スコア・カード・セーブのみ）
//   アイコン   : football-data.org → ESPN
// 対応するのは5大リーグ。取得するのは表示中のリーグだけで、切り替えたら全部取り直す。
// FPLはプレミアリーグ専用なので、ほかの4リーグでは日程とスタッツの予備が無い。

namespace {

std::mutex gMu;
AppData gData;
std::string gFavEspn;  // お気に入りチームのESPN側ID（gMuで保護）
std::atomic<uint32_t> gVersion{1};
std::atomic<int> gFav{0};
std::atomic<int> gLeague{0};  // 表示中のリーグ
bool gWarm = false;        // 保存データだけを使って読み込み中か（取得タスクだけが使う）
int64_t gWarmTime = 0;     // 読み出した保存データのうち、いちばん古いものの時刻
std::atomic<uint32_t> gLastTouch{0};
std::atomic<bool> gDetailReq{false};
std::atomic<bool> gBioReq{false};
std::atomic<bool> gReplayReq{false}, gReplayOn{false};
// 裏での更新（別のリーグの保存、全選手の所属歴、全チームのリプレイ用の試合）の最中か。
// その間に画面から依頼（試合の詳細、選手、リプレイのチーム）が来たら、進行中の受信を打ち切って先に応じる
std::atomic<bool> gBgWork{false}, gBgAbort{false};
void urgent() {
  if (!gBgWork) return;
  gBgAbort = true;
  netAbort(true);
}
std::string gReplayRef;  // リプレイを見たいチームのESPN側ID（gMuで保護）
uint32_t gReplayAt = 0;  // そのチームのリプレイを最後に取った時刻（millis）
std::string gBioRef;  // 所属歴を見たい選手のID（gMuで保護）
store::PlayerSync gSync;  // 全選手の所属歴の集まり具合（gMuで保護）
store::MatchRef gDetailRef;  // gMuで保護  // 最後に画面を操作した時刻（millis）
std::atomic<int> gCity{pl::kDefaultCity};  // 天気を表示する地域
std::atomic<bool> gCityChanged{false};
std::atomic<bool> gFlipped{false};  // 画面を180度回転させるか
int gCur = 0;                 // 取得タスクが今扱っているリーグ（取得タスクだけが書く）
Preferences gPrefs;

// 次に取得する時刻の管理
struct Due {
  uint32_t next = 0;
  bool due() const { return static_cast<int32_t>(millis() - next) >= 0; }
  void in(unsigned sec) { next = millis() + sec * 1000UL; }
};
Due dTeams, dStand, dMatches, dLive, dRoster, dStats, dLogoRetry, dUpdate, dWeather, dPrefetch, dLeaders, dMatchesFull, dTeamView;
uint32_t gFullMatchesAt[pl::kLeagueCount] = {};  // 裏での更新で、そのリーグのシーズン全体の日程を最後に取った時刻（millis。0 はまだ）
int gPrefetchNext = 0;  // 次に裏で更新するリーグ
int gRosterFav = -1, gStatsFav = -1, gViewFav = -1;
uint32_t gSnapNext = 0;  // 試合中のスタッツを、次に記録する時刻（millis）
uint32_t gViewTry = 0;  // 試合直後のリプレイを、次に取りに行ってよい時刻（millis）
std::vector<pl::FplTeam> gFplTeams;  // 取得タスクだけが使う

// ---- Wi-Fi ----（Wi-Fiの操作はすべて取得タスクが行い、画面側は依頼を出すだけにする）
std::string gSsid, gPass;                 // 保存してある接続先（gMuで保護）
std::string gReqSsid, gReqPass;           // 接続の依頼（gMuで保護）
std::vector<store::WifiNet> gNets;        // スキャン結果（gMuで保護）
uint32_t gScanSeq = 0;                    // gMuで保護
std::atomic<bool> gScanReq{false}, gConnReq{false}, gConnFailed{false};
std::atomic<uint8_t> gWifiBusy{0};        // 0=なし, 1=スキャン中, 2=接続中

// アイコンの保管場所。一度入れたものは書き換えないので、画面側は写しを取らずに読める。
struct LogoSlot {
  std::string key;
  std::vector<uint8_t> png;
  uint8_t tries = 0;
  bool ready = false;
};
constexpr size_t kMaxLogos = 128;  // 5大リーグの全チーム（98）が入る数
LogoSlot gLogos[kMaxLogos];
size_t gLogoCount = 0;  // gMuで保護

int64_t nowEpoch() {
  time_t t = time(nullptr);
  return t > 1700000000 ? static_cast<int64_t>(t) : 0;
}
int64_t todayJst() {
  const int64_t n = nowEpoch();
  return n ? pl::jstDayOf(n) : -1;
}

// football-data.org のAPIキー（gMuで保護）。画面で入力したもの → 無ければ secrets.h の初期値
std::string gFdKey;
std::atomic<bool> gKeyChanged{false};
std::atomic<bool> gResetReq{false};

// ---- ファームウェアの更新 ----（状態は gMu で保護。確認と書き込みは取得タスクが行う）
store::UpdateInfo gUpd;
pl::UpdateManifest gUpdManifest;  // 見つけた新しい版
std::atomic<bool> gUpdCheckReq{false}, gUpdStartReq{false};
std::string fdKey() {
  std::lock_guard<std::mutex> lk(gMu);
  return gFdKey;
}

// ---- SDカード ----（入っていれば使う。無くても動く）
// エンブレムの画像を保存しておき、次の起動からはネットに取りに行かずに済ませる。
// 取り外せるものなので、Wi-FiのパスワードやAPIキーは置かない。
bool gSdOk = false;
std::atomic<int> gSdLogos{0};  // SDカードに保存してあるエンブレムの数
const char* const kSdDir = "/pl-tab5";
const char* const kSdLogoDir = "/pl-tab5/logos";

// フォルダの中身をすべて消す。self が true なら、そのフォルダ自体も消す。
void removeTree(const String& path, bool self) {
  File dir = SD.open(path);
  if (!dir) return;
  if (!dir.isDirectory()) {
    dir.close();
    SD.remove(path);
    return;
  }
  std::vector<String> dirs, files;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    const String full = path + (path.endsWith("/") ? "" : "/") + f.name();
    (f.isDirectory() ? dirs : files).push_back(full);
  }
  dir.close();
  for (const String& f : files) SD.remove(f);
  for (const String& d : dirs) removeTree(d, true);
  if (self) SD.rmdir(path);
}

bool sdKeyOk(const std::string& key) {
  if (key.empty() || key.size() > 24) return false;
  for (char c : key)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) return false;
  return true;
}
String sdLogoPath(const std::string& key) { return String(kSdLogoDir) + "/" + key.c_str() + ".png"; }

bool sdReadLogo(const std::string& key, std::vector<uint8_t>& out) {
  out.clear();
  if (!gSdOk || !sdKeyOk(key)) return false;
  File f = SD.open(sdLogoPath(key), FILE_READ);
  if (!f) return false;
  const size_t n = f.size();
  bool ok = false;
  if (n > 24 && n <= 120000) {
    out.resize(n);
    ok = f.read(out.data(), n) == n;
  }
  f.close();
  if (!ok) out.clear();
  return ok;
}

// いったん別の名前で書いてから置き換える（書いている途中で電源が切れても、壊れた画像を残さない）
void sdWriteLogo(const std::string& key, const std::vector<uint8_t>& png) {
  if (!gSdOk || !sdKeyOk(key)) return;
  const String path = sdLogoPath(key), tmp = path + ".tmp";
  File f = SD.open(tmp, FILE_WRITE);
  if (!f) return;
  const bool ok = f.write(png.data(), png.size()) == png.size();
  f.close();
  if (!ok) {
    SD.remove(tmp);
    return;
  }
  const bool existed = SD.exists(path);
  if (existed) SD.remove(path);
  if (SD.rename(tmp, path) && !existed) gSdLogos++;
}

bool sdBegin() {
  const int sck = M5.getPin(m5::pin_name_t::sd_spi_sclk), miso = M5.getPin(m5::pin_name_t::sd_spi_miso),
            mosi = M5.getPin(m5::pin_name_t::sd_spi_mosi), cs = M5.getPin(m5::pin_name_t::sd_spi_cs);
  if (sck < 0 || miso < 0 || mosi < 0 || cs < 0) return false;
  SPI.begin(sck, miso, mosi, cs);
  gSdOk = SD.begin(cs, SPI, 25000000);
  int n = 0;
  if (gSdOk) {
    SD.mkdir(kSdDir);
    SD.mkdir(kSdLogoDir);
    File dir = SD.open(kSdLogoDir);
    for (File f = dir ? dir.openNextFile() : File(); f; f = dir.openNextFile()) {
      const String name = f.name();
      if (name.endsWith(".tmp")) SD.remove(String(kSdLogoDir) + "/" + name);  // 書きかけの残り
      else if (name.endsWith(".png")) ++n;
    }
  }
  gSdLogos = n;
  log_i("SD: %s, エンブレム %d 枚", gSdOk ? "あり" : "なし", n);
  return gSdOk;
}

// ---- 選手データの保存（本体内蔵フラッシュのCSVファイル）----
bool gFsOk = false;

String rosterPath(const std::string& teamKey) { return String("/roster_") + teamKey.c_str() + ".csv"; }

std::string readTextFile(const String& path) {
  std::string out;
  if (!gFsOk) return out;
  File f = LittleFS.open(path, "r");
  if (!f) return out;
  const size_t n = f.size();
  if (n > 0 && n < 64000) {
    out.resize(n);
    if (f.read(reinterpret_cast<uint8_t*>(&out[0]), n) != n) out.clear();
  }
  f.close();
  return out;
}

// 保存済みの名簿を読む。無い、または壊れていれば false。
bool loadSavedRoster(const std::string& teamKey, std::vector<pl::Player>& out) {
  int64_t savedDay = -1;
  if (teamKey.empty()) return false;
  if (pl::rosterFromCsv(readTextFile(rosterPath(teamKey)), teamKey, out, savedDay) != Status::Ok) return false;
  return true;
}

// 名簿を保存する。内容が前回と同じなら書き込まない（フラッシュの書き換え回数を抑える）。
void saveRoster(const std::string& teamKey, const std::vector<pl::Player>& roster, int64_t today) {
  if (!gFsOk || teamKey.empty() || today < 0) return;
  const std::string csv = pl::rosterToCsv(roster, teamKey, today);
  const std::string old = readTextFile(rosterPath(teamKey));
  auto body = [](const std::string& s) {
    const size_t nl = s.find('\n');
    return nl == std::string::npos ? std::string() : s.substr(nl + 1);
  };
  if (!old.empty() && body(old) == body(csv)) return;
  // いったん別名で書いてから置き換える（書き込み中に電源が切れても、前の内容が残る）
  const String tmp = rosterPath(teamKey) + ".tmp";
  File f = LittleFS.open(tmp, "w");
  if (!f) return;
  const bool ok = f.write(reinterpret_cast<const uint8_t*>(csv.data()), csv.size()) == csv.size();
  f.close();
  if (ok) {
    LittleFS.remove(rosterPath(teamKey));
    LittleFS.rename(tmp, rosterPath(teamKey));
  } else {
    LittleFS.remove(tmp);
  }
}

// お気に入りチームの保存用の名前（Team::logoKey と同じ）
std::string favKey() {
  std::lock_guard<std::mutex> lk(gMu);
  const int fav = gFav;
  for (const pl::Team& t : gData.teams.data)
    if (t.id == fav) return t.logoKey();
  return gFavEspn;
}

std::vector<pl::Team> teamsCopy() {
  std::lock_guard<std::mutex> lk(gMu);
  return gData.teams.data;
}

// 取得結果を保管する。
//   成功           → 新しい値に置き換える
//   形式エラー     → 値を捨てる（画面は枠を残して「データ取得失敗」になる）
//   通信エラーなど → 前回の値を残す。ただし maxAgeSec より古ければ捨てる
template <class T>
void commit(pl::Result<T> AppData::*member, Status st, int http, T&& value, Src src, bool backup,
            unsigned maxAgeSec = 0) {
  std::lock_guard<std::mutex> lk(gMu);
  if (gCur != gLeague) return;  // 取得中にリーグが切り替わった。前のリーグの結果は捨てる
  if (gWarm && st != Status::Ok) return;  // 保存データに無かっただけ。「読み込み中」のままにして通信を待つ
  pl::Result<T>& r = gData.*member;
  r.last = st;
  r.http = http;
  if (st == Status::Ok) {
    r.st = st;
    r.src = src;
    r.backup = backup;
    r.data = std::move(value);
    r.updated = gWarm ? gWarmTime : nowEpoch();
  } else {
    bool keep = r.st == Status::Ok && st != Status::FormatError;
    if (keep && maxAgeSec) {
      int64_t n = nowEpoch();
      if (!n || !r.updated || n - r.updated > static_cast<int64_t>(maxAgeSec)) keep = false;
    }
    if (!keep) {
      r.st = st;
      r.src = Src::None;
      r.backup = false;
      r.data = T{};
    }
  }
  gVersion++;
}

// ---- 取得したデータの保存（SDカード）----
// ネットから取れた応答（必要な項目だけに絞ったもの）を、アドレスごとにSDカードへ保存する。
// 起動直後やリーグを切り替えた直後は、まず保存してあるものを表示し、そのあと通信で新しくする。
const char* const kSdCacheDir = "/pl-tab5/cache";

String cachePath(const String& url, void (*filter)(JsonDocument&)) {
  // 同じアドレスでも読む項目が違えば別物なので、項目の指定も含めて名前を決める
  JsonDocument f;
  filter(f);
  String sig;
  serializeJson(f, sig);
  uint64_t h = 1469598103934665603ULL;
  auto mix = [&](const String& t) {
    for (size_t i = 0; i < t.length(); ++i) h = (h ^ static_cast<uint8_t>(t[i])) * 1099511628211ULL;
  };
  mix(url);
  mix("|");
  mix(sig);
  char name[40];
  snprintf(name, sizeof name, "/%02x/%016llx.json", static_cast<unsigned>(h & 0xFF), static_cast<unsigned long long>(h));
  return String(kSdCacheDir) + name;
}

bool cacheRead(const String& path, JsonDocument& doc, int64_t& when) {
  if (!gSdOk) return false;
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  const size_t n = f.size();
  log_d("保存分を読む: %s %u バイト", path.c_str(), static_cast<unsigned>(n));
  std::vector<uint8_t> buf;
  bool ok = n > 12 && n < 8 * 1024 * 1024;
  if (ok) {
    buf.resize(n);
    ok = f.read(buf.data(), n) == n;
  }
  f.close();
  if (!ok) return false;
  // 1行目が保存した時刻（数字だけ）、2行目以降がJSON
  size_t nl = 0;
  while (nl < n && nl < 20 && buf[nl] >= '0' && buf[nl] <= '9') ++nl;
  if (nl == 0 || nl >= 20 || nl >= n || buf[nl] != '\n') return false;
  when = strtoll(std::string(buf.begin(), buf.begin() + nl).c_str(), nullptr, 10);
  DeserializationError err = deserializeJson(doc, buf.data() + nl + 1, n - nl - 1, DeserializationOption::NestingLimit(20));
  if (err || doc.overflowed()) {
    doc.clear();
    return false;
  }
  return true;
}

void cacheWrite(const String& path, const JsonDocument& doc) {
  if (!gSdOk) return;
  // serializeJson は渡した文字列を空にしてから書くので、時刻の行は後から前に付ける
  std::string json;
  serializeJson(doc, json);
  const std::string body = std::to_string(static_cast<long long>(nowEpoch())) + "\n" + json;
  const int slash = path.lastIndexOf('/');
  SD.mkdir(kSdCacheDir);
  SD.mkdir(path.substring(0, slash));
  const String tmp = path + ".tmp";
  File f = SD.open(tmp, FILE_WRITE);
  if (!f) return;
  const bool ok = f.write(reinterpret_cast<const uint8_t*>(body.data()), body.size()) == body.size();
  f.close();
  if (!ok) {
    SD.remove(tmp);
    return;
  }
  if (SD.exists(path)) SD.remove(path);
  SD.rename(tmp, path);
}

// 保存してあるものが maxAgeSec より新しければそれを返し、通信しない。無いか古ければ取りに行って保存する。
// fromNet には、通信したかどうかが入る
Status cachedGet(const String& url, void (*filter)(JsonDocument&), JsonDocument& doc, int& http, unsigned maxAgeSec,
                 bool& fromNet) {
  fromNet = false;
  http = 0;
  const String path = gSdOk ? cachePath(url, filter) : String();
  int64_t when = 0;
  const int64_t now = nowEpoch();
  if (gSdOk && cacheRead(path, doc, when) && now && when && now - when < static_cast<int64_t>(maxAgeSec)) {
    http = 200;
    return Status::Ok;
  }
  if (WiFi.status() != WL_CONNECTED) return Status::NetworkError;
  fromNet = true;
  const Status st = fetchJson(url, nullptr, nullptr, filter, doc, http);
  if (st == Status::Ok) cacheWrite(path, doc);
  return st;
}

// 保存してあるものの時刻だけを読む（無ければ0）
int64_t cacheWhen(const String& path) {
  if (!gSdOk) return 0;
  File f = SD.open(path, FILE_READ);
  if (!f) return 0;
  char buf[24] = {};
  const int n = f.read(reinterpret_cast<uint8_t*>(buf), sizeof buf - 1);
  f.close();
  if (n <= 0) return 0;
  return strtoll(buf, nullptr, 10);
}

// 保存つきの取得。gWarm の間は通信せず、保存してあるものだけを返す。
Status getJson(const String& url, const char* headerName, const char* headerValue, void (*filter)(JsonDocument&),
               JsonDocument& doc, int& http) {
  const String path = gSdOk ? cachePath(url, filter) : String();
  if (gWarm) {
    http = 0;
    int64_t when = 0;
    if (!cacheRead(path, doc, when)) {
      log_d("保存分なし: %s (%s)", url.substring(0, 80).c_str(), path.c_str());
      return Status::NetworkError;
    }
    if (when && (!gWarmTime || when < gWarmTime)) gWarmTime = when;
    http = 200;
    return Status::Ok;
  }
  const Status st = fetchJson(url, headerName, headerValue, filter, doc, http);
  if (st == Status::Ok) cacheWrite(path, doc);
  return st;
}

// save が false のものはSDカードに保存しない（日付入りのアドレスなど、毎回変わるもの）
Status fdGet(const String& url, void (*filter)(JsonDocument&), JsonDocument& doc, int& http, bool save = true) {
  http = 0;
  const std::string key = fdKey();
  if (key.empty()) return Status::HttpError;  // APIキー未設定
  if (!save) {
    if (gWarm) return Status::NetworkError;
    Status st = fetchJson(url, "X-Auth-Token", key.c_str(), filter, doc, http);
    for (int i = 0; i < 2 && st == Status::HttpError && http == 400; ++i) {
      vTaskDelay(pdMS_TO_TICKS(1500));
      st = fetchJson(url, "X-Auth-Token", key.c_str(), filter, doc, http);
    }
    return st;
  }
  Status st = getJson(url, "X-Auth-Token", key.c_str(), filter, doc, http);
  // football-data.org は、正しいキーでも時々「トークンが無効」（HTTP 400）と返すことがある（実機で確認。数秒後には通る）。
  // その場で2回までやり直す
  for (int i = 0; i < 2 && !gWarm && st == Status::HttpError && http == 400; ++i) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    st = getJson(url, "X-Auth-Token", key.c_str(), filter, doc, http);
  }
  return st;
}
Status fdLeague(const char* path, void (*filter)(JsonDocument&), JsonDocument& doc, int& http) {
  return fdGet(String(cfg::kFdBase) + pl::kLeagues[gCur].fd + path, filter, doc, http);
}
// save が false のものは保存しない（試合中のスコアなど、古いものを出すと困るもの）
Status espnGet(const String& path, void (*filter)(JsonDocument&), JsonDocument& doc, int& http, bool save = true) {
  const String url = String(cfg::kEspnBase) + pl::kLeagues[gCur].espn + path;
  if (!save) return gWarm ? Status::NetworkError : fetchJson(url, nullptr, nullptr, filter, doc, http);
  return getJson(url, nullptr, nullptr, filter, doc, http);
}
Status fplGet(const char* path, void (*filter)(JsonDocument&), JsonDocument& doc) {
  int http = 0;
  return getJson(String(cfg::kFplBase) + path, nullptr, nullptr, filter, doc, http);
}

// FPLのチーム一覧（FPL独自のチーム番号との対応）を用意する。doc には選手も入った状態で返る。
Status loadFplBootstrap(JsonDocument& doc, const std::vector<pl::Team>& teams) {
  Status st = fplGet("/bootstrap-static/", pl::filterFplBootstrap, doc);
  if (st == Status::Ok) st = pl::parseFplTeams(doc, teams, gFplTeams);
  return st;
}

// お気に入りチームのESPN側ID。対応が無ければ空。
std::string favEspnId() {
  std::lock_guard<std::mutex> lk(gMu);
  int fav = gFav;
  for (const pl::Team& t : gData.teams.data)
    if (t.id == fav) return t.espnId;
  return gFavEspn;
}

// お気に入りはリーグごとに保存する
void saveFavorite(int id, const std::string& espnId) {
  const String n(static_cast<int>(gLeague));
  gPrefs.putInt((String("fav") + n).c_str(), id);
  gPrefs.putString((String("favE") + n).c_str(), espnId.c_str());
}
void loadFavorite() {
  const String n(static_cast<int>(gLeague));
  gFav = gPrefs.getInt((String("fav") + n).c_str(), 0);
  gFavEspn = gPrefs.getString((String("favE") + n).c_str(), "").c_str();
}

// ---------------------------------------------------------------- チーム一覧
bool fetchTeams() {
  JsonDocument doc;
  int ehttp = 0, fhttp = 0;
  std::vector<pl::EspnTeam> espn;
  std::vector<pl::Team> teams;

  Status es = espnGet("/teams", pl::filterEspnTeams, doc, ehttp);
  if (es == Status::Ok) es = pl::parseEspnTeams(doc, espn);
  Status fs = fdLeague("/teams", pl::filterFdTeams, doc, fhttp);
  if (fs == Status::Ok) fs = pl::parseFdTeams(doc, teams);

  int mapped = 0;
  bool backup = false;
  if (fs == Status::Ok) {
    if (es == Status::Ok) mapped = pl::mapEspnIds(teams, espn);
  } else if (es == Status::Ok) {
    // football-data.org が使えない間は、ESPNのチーム一覧で代用する
    backup = true;
    for (const pl::EspnTeam& e : espn) {
      pl::Team t;
      t.id = 100000 + atoi(e.id.c_str());
      t.name = e.name;
      t.shortName = e.shortName.empty() ? e.name : e.shortName;
      t.tla = e.abbr;
      t.espnId = e.id;
      t.espnAbbr = e.abbr;
      teams.push_back(t);
    }
    mapped = static_cast<int>(teams.size());
  }
  bool have = !teams.empty();

  std::lock_guard<std::mutex> lk(gMu);
  if (gCur != gLeague) return false;
  if (gWarm && !have) return false;  // 保存データに無かっただけ
  // football-data.org の一覧をすでに持っているのに、今回だけ取れなかったとき: ESPNの一覧に差し替えない。
  // 差し替えるとチームのIDが変わり、順位表や日程と一時的に食い違う
  if (backup && gData.teams.st == Status::Ok && !gData.teams.backup && !gData.teams.data.empty()) {
    gData.teams.last = fs;
    gData.teams.http = fhttp;
    gVersion++;
    return false;
  }
  if (have) {
    // 一覧の出どころが変わるとIDも変わるので、ESPN側IDを手がかりにお気に入りを引き継ぐ
    int fav = gFav;
    bool found = false;
    for (const pl::Team& t : teams) {
      if (t.id == fav) {
        found = true;
        if (!t.espnId.empty() && t.espnId != gFavEspn) {
          gFavEspn = t.espnId;
          saveFavorite(fav, gFavEspn);
        }
      }
    }
    if (fav && !found && !gFavEspn.empty()) {
      for (const pl::Team& t : teams) {
        if (t.espnId == gFavEspn) {
          gFav = t.id;
          saveFavorite(t.id, gFavEspn);
          break;
        }
      }
    }
    gData.teams.st = Status::Ok;
    gData.teams.src = backup ? Src::Espn : Src::Fd;
    gData.teams.backup = backup;
    gData.teams.data = std::move(teams);
    gData.teams.updated = gWarm ? gWarmTime : nowEpoch();
    gData.espnMapped = mapped;
    gFplTeams.clear();  // チームのIDが変わりうるので、FPLとの対応は作り直す
  } else if (gData.teams.st != Status::Ok) {
    gData.teams.st = fs;
  }
  gData.teams.last = have ? Status::Ok : fs;
  gData.teams.http = fhttp;
  gVersion++;
  return have && fs == Status::Ok;
}

// シーズン全体の日程は大きく、football-data.org からの受信に20秒以上かかる（その間ほかの更新が待たされる）。
// 変わるのは直近の試合の結果や時刻だけなので、ふだんは「3日前〜10日後」だけを取って、手持ちの一覧に上書きする。
bool fetchMatchesWindow() {
  const int64_t now = nowEpoch();
  if (!now) return false;
  {
    std::lock_guard<std::mutex> lk(gMu);
    if (gData.matches.st != Status::Ok || gData.matches.src != Src::Fd || gData.matches.data.empty()) return false;
  }
  char path[80];
  int y0, m0, d0, y1, m1, d1, wd;
  pl::jstYmd(now - 3 * 86400, y0, m0, d0, wd);
  pl::jstYmd(now + 10 * 86400, y1, m1, d1, wd);
  snprintf(path, sizeof path, "/matches?dateFrom=%04d-%02d-%02d&dateTo=%04d-%02d-%02d", y0, m0, d0, y1, m1, d1);
  JsonDocument doc;
  int http = 0;
  std::vector<pl::Match> win;
  Status st = fdGet(String(cfg::kFdBase) + pl::kLeagues[gCur].fd + path, pl::filterFdMatches, doc, http, false);
  if (st == Status::Ok) st = pl::parseFdMatches(doc, win);
  std::lock_guard<std::mutex> lk(gMu);
  if (gCur != gLeague) return false;
  pl::Result<std::vector<pl::Match>>& r = gData.matches;
  r.last = st;
  r.http = http;
  if (st == Status::Ok && r.st == Status::Ok && r.src == Src::Fd) {
    bool added = false;
    for (const pl::Match& m : win) {
      bool found = false;
      for (pl::Match& old : r.data) {
        if (old.id == m.id && m.id) {
          old = m;
          found = true;
          break;
        }
      }
      if (!found) {
        r.data.push_back(m);
        added = true;
      }
    }
    if (added)
      std::stable_sort(r.data.begin(), r.data.end(), [](const pl::Match& a, const pl::Match& b) {
        return (a.utc.ok ? a.utc.v : INT64_MAX) < (b.utc.ok ? b.utc.v : INT64_MAX);
      });
    r.updated = now;
  }
  gVersion++;
  return st == Status::Ok;
}

// ---------------------------------------------------------------- 順位表
bool fetchStandings() {
  JsonDocument doc;
  int http = 0;
  pl::Standings s;
  Status st = fdLeague("/standings", pl::filterFdStandings, doc, http);
  if (st == Status::Ok) st = pl::parseFdStandings(doc, s);
  if (st == Status::Ok) {
    commit(&AppData::standings, st, http, std::move(s), Src::Fd, false);
    return true;
  }
  // 予備: ESPN
  int h2 = 0;
  Status bs = getJson(String(cfg::kEspnStandingsBase) + pl::kLeagues[gCur].espn + "/standings", nullptr, nullptr,
                        pl::filterEspnStandings, doc, h2);
  if (bs == Status::Ok) bs = pl::parseEspnStandings(doc, teamsCopy(), s);
  if (bs == Status::Ok) {
    commit(&AppData::standings, bs, h2, std::move(s), Src::Espn, true);
    return false;  // 主のデータ元は失敗しているので、短い間隔で取り直す
  }
  commit(&AppData::standings, st, http, std::move(s), Src::None, false);
  return false;
}

// ---------------------------------------------------------------- 日程
bool fetchMatches() {
  JsonDocument doc;
  int http = 0;
  std::vector<pl::Match> m;
  Status st = fdLeague("/matches", pl::filterFdMatches, doc, http);
  if (st == Status::Ok) st = pl::parseFdMatches(doc, m);
  if (st == Status::Ok) {
    commit(&AppData::matches, st, http, std::move(m), Src::Fd, false);
    return true;
  }
  // 予備: FPL（プレミアリーグのみ）
  const std::vector<pl::Team> teams = teamsCopy();
  Status bs = !pl::kLeagues[gCur].fpl ? Status::HttpError : gFplTeams.empty() ? loadFplBootstrap(doc, teams) : Status::Ok;
  if (bs == Status::Ok) bs = fplGet("/fixtures/", pl::filterFplFixtures, doc);
  if (bs == Status::Ok) bs = pl::parseFplFixtures(doc, gFplTeams, teams, m);
  if (bs == Status::Ok) {
    commit(&AppData::matches, bs, 200, std::move(m), Src::Fpl, true);
    return false;
  }
  commit(&AppData::matches, st, http, std::move(m), Src::None, false);
  return false;
}

// ---------------------------------------------------------------- ライブ
bool fetchLive() {
  JsonDocument doc;
  int http = 0;
  std::vector<pl::LiveMatch> live;
  Status st = espnGet("/scoreboard", pl::filterEspnScoreboard, doc, http, false);
  if (st == Status::Ok) st = pl::parseEspnScoreboard(doc, live);

  if (st == Status::Ok) {
    commit(&AppData::live, st, http, std::move(live), Src::Espn, false, cfg::kLiveStaleSec);
    return true;
  }
  // 予備: 取得済みの日程データから、今日の試合を組み立てる（得点者と経過時間は無い）
  std::vector<pl::Match> matches;
  bool haveMatches = false;
  {
    std::lock_guard<std::mutex> lk(gMu);
    haveMatches = gData.matches.st == Status::Ok;
    if (haveMatches) matches = gData.matches.data;
  }
  const int64_t now = nowEpoch();
  if (haveMatches && now) {
    pl::liveFromMatches(matches, teamsCopy(), now, live);
    commit(&AppData::live, Status::Ok, http, std::move(live), Src::Schedule, true);
    return false;
  }
  commit(&AppData::live, st, http, std::move(live), Src::None, false, cfg::kLiveStaleSec);
  return false;
}

// ---------------------------------------------------------------- 選手
bool fetchRoster(int fav, const std::string& espnId) {
  JsonDocument doc;
  int http = 0;
  std::vector<pl::Player> r;
  Status st = Status::FormatError;  // ESPN側のチームが特定できない場合も失敗として扱い、予備へ進む
  if (!espnId.empty()) {
    st = espnGet(String("/teams/") + espnId.c_str() + "/roster", pl::filterEspnRoster, doc, http);
    if (st == Status::Ok) st = pl::parseEspnRoster(doc, r);
  }
  if (st == Status::Ok) {
    // 細かいポジション: 直近5試合の先発から集計する。ここが失敗しても名簿は大きな括りのまま表示できる。
    std::vector<std::string> ids;
    std::vector<std::pair<std::string, std::string>> starts;
    int h = 0;
    if (espnGet(String("/teams/") + espnId.c_str() + "/schedule", pl::filterEspnSchedule, doc, h) == Status::Ok &&
        pl::parseEspnFinishedIds(doc, 5, ids) == Status::Ok) {
      for (const std::string& id : ids)
        if (espnGet(String("/summary?event=") + id.c_str(), pl::filterEspnLineup, doc, h) == Status::Ok)
          pl::parseEspnLineup(doc, espnId, starts);
      pl::applyDetailPos(r, starts);
    }
    if (gCur != gLeague) return false;  // 取得中にリーグが切り替わった。別のチームとして保存しないよう、ここでやめる
    // 保存済みの内容と統合して保存し直す（足りない項目を補い、細かいポジションを残す）
    const std::string key = favKey();
    std::vector<pl::Player> saved;
    if (loadSavedRoster(key, saved)) pl::mergeRoster(r, saved);
    pl::refreshAges(r, todayJst());
    saveRoster(key, r, todayJst());
    commit(&AppData::roster, st, http, std::move(r), Src::Espn, false);
    return true;
  }
  // 予備0: 本体に保存したCSV
  if (loadSavedRoster(favKey(), r)) {
    pl::refreshAges(r, todayJst());
    commit(&AppData::roster, Status::Ok, http, std::move(r), Src::Saved, true);
    return false;
  }
  // 予備1: football-data.org（背番号なし）
  if (fav > 0 && fav < 100000) {
    int h = 0;
    Status bs = fdGet(String("https://api.football-data.org/v4/teams/") + fav, pl::filterFdTeam, doc, h);
    if (bs == Status::Ok) bs = pl::parseFdSquad(doc, todayJst(), r);
    if (bs == Status::Ok) {
      commit(&AppData::roster, bs, h, std::move(r), Src::Fd, true);
      return false;
    }
  }
  // 予備2: FPL（国籍なし、プレミアリーグのみ）
  if (pl::kLeagues[gCur].fpl) {
    const std::vector<pl::Team> teams = teamsCopy();
    Status bs = loadFplBootstrap(doc, teams);
    int fplId = 0;
    for (const pl::FplTeam& t : gFplTeams)
      if (t.teamId == fav) fplId = t.id;
    if (bs == Status::Ok) bs = pl::parseFplRoster(doc, fplId, todayJst(), r);
    if (bs == Status::Ok) {
      commit(&AppData::roster, bs, 200, std::move(r), Src::Fpl, true);
      return false;
    }
  }
  commit(&AppData::roster, st, http, std::move(r), Src::None, false);
  return false;
}

// ---------------------------------------------------------------- スタッツ
bool fetchStats(int fav, const std::string& espnId) {
  JsonDocument doc;
  int http = 0;
  pl::MatchStats s;
  Status st = Status::FormatError;
  if (!espnId.empty()) {
    std::string eventId;
    st = espnGet(String("/teams/") + espnId.c_str() + "/schedule", pl::filterEspnSchedule, doc, http);
    if (st == Status::Ok) st = pl::parseEspnLastFinished(doc, eventId);
    if (st == Status::Ok) {
      st = espnGet(String("/summary?event=") + eventId.c_str(), pl::filterEspnSummary, doc, http);
      if (st == Status::Ok) st = pl::parseEspnSummary(doc, s);
    }
  }
  if (st == Status::Ok) {
    commit(&AppData::stats, st, http, std::move(s), Src::Espn, false);
    return true;
  }
  // 予備: FPL（スコア、カード、セーブのみ。残りの項目は「データ取得失敗」のまま）
  const std::vector<pl::Team> teams = teamsCopy();
  Status bs = !pl::kLeagues[gCur].fpl ? Status::HttpError : gFplTeams.empty() ? loadFplBootstrap(doc, teams) : Status::Ok;
  if (bs == Status::Ok) bs = fplGet("/fixtures/", pl::filterFplFixtures, doc);
  if (bs == Status::Ok) bs = pl::parseFplLastMatch(doc, gFplTeams, teams, fav, s);
  if (bs == Status::Ok) {
    commit(&AppData::stats, bs, 200, std::move(s), Src::Fpl, true);
    return false;
  }
  commit(&AppData::stats, st, http, std::move(s), Src::None, false);
  return false;
}

// ---------------------------------------------------------------- チームの画面
// 試合の詳細を、保存分が新しければ通信せずに使う（終わった試合の先発や、過去の対戦は変わらないため）
Status summaryGet(const std::string& eventId, void (*filter)(JsonDocument&), JsonDocument& doc, int& http, unsigned maxAgeSec) {
  const String url = String(cfg::kEspnBase) + pl::kLeagues[gCur].espn + "/summary?event=" + eventId.c_str();
  if (gWarm) return getJson(url, nullptr, nullptr, filter, doc, http);
  bool fromNet = false;
  return cachedGet(url, filter, doc, http, maxAgeSec, fromNet);
}

void loadSnaps(const std::string& eventId, std::vector<pl::StatSnap>& out);

// あるチームの直近の試合のリプレイ（新しい順に最大3試合）。sheet を渡すと、いちばん新しい試合の先発の並びも読む。
// 戻り値はリプレイの成否。sheetSt には先発の並びの成否が入る
// each: 1試合読めるたびに呼ぶ（そこまでの分を先に画面へ出すのに使う）
Status fetchReplays(const std::string& espnId, JsonDocument& doc, int& http, std::vector<pl::MatchReplay>& replays, pl::TeamSheet* sheet,
                    Status& sheetSt, const std::function<void(const std::vector<pl::MatchReplay>&)>& each = nullptr) {
  replays.clear();
  std::vector<std::string> ids;
  Status st = espnGet(String("/teams/") + espnId.c_str() + "/schedule", pl::filterEspnSchedule, doc, http);
  if (st == Status::Ok) st = pl::parseEspnFinishedIds(doc, pl::kMaxReplays, ids);
  Status rs = st;
  sheetSt = st;
  for (size_t i = 0; st == Status::Ok && i < ids.size(); ++i) {
    // 先発の並びとリプレイは、同じ試合の詳細から作る（通信は1試合につき1回。終わった試合は保存分を使う）
    pl::MatchReplay r;
    Status s = summaryGet(ids[i], pl::filterEspnRecap, doc, http, cfg::kSheetKeepSec);
    Status ps = s == Status::Ok ? pl::parseEspnReplay(doc, espnId, r) : s;
    // 終わった直後は出来事がまだ出そろっていないことがある。始まってから6時間以内の試合は、保存分が10分より古ければ取り直す
    const int64_t now = nowEpoch();
    if (!gWarm && i == 0 && ps == Status::Ok && now && r.utc.ok && now - r.utc.v < 6 * 3600) {
      s = summaryGet(ids[i], pl::filterEspnRecap, doc, http, cfg::kRecapFreshSec);
      ps = s == Status::Ok ? pl::parseEspnReplay(doc, espnId, r) : s;
    }
    if (i == 0) {
      if (sheet) sheetSt = s == Status::Ok ? pl::parseEspnSheet(doc, espnId, *sheet) : s;
      rs = ps;
      if (s != Status::Ok) break;  // いちばん新しい試合が取れないなら、古い試合だけを出さない
    }
    if (ps == Status::Ok) {
      loadSnaps(ids[i], r.snaps);  // 試合中に記録しておいた、支配率とパスの途中経過
      replays.push_back(std::move(r));
      if (each && i + 1 < ids.size()) each(replays);
    }
  }
  return replays.empty() ? rs : Status::Ok;
}

// リプレイのタブで選んだ、お気に入り以外のチームのリプレイを取る
void fetchOtherReplays() {
  std::string espnId;
  {
    std::lock_guard<std::mutex> lk(gMu);
    espnId = gReplayRef;
  }
  if (espnId.empty()) return;
  // 届いた分から画面に出す（1試合目が読めたら、残りを待たずに見られる）
  auto publish = [&](Status rs, int http, const std::vector<pl::MatchReplay>& v, bool final) {
    std::lock_guard<std::mutex> lk(gMu);
    if (gData.otherReplayTeam != espnId) return;  // 待っている間に別のチームが選ばれた
    if (rs != Status::Ok && gData.otherReplays.st == Status::Ok) return;  // 取り直しの失敗では、出ている内容を消さない
    // 途中の分は、まだ何も出ていないときだけ出す（3試合出ているものを、いったん1試合に減らさない）
    if (!final && gData.otherReplays.st == Status::Ok && gData.otherReplays.data.size() >= v.size()) return;
    gData.otherReplays = {};
    gData.otherReplays.st = gData.otherReplays.last = rs;
    gData.otherReplays.http = http;
    if (rs == Status::Ok) {
      gData.otherReplays.src = Src::Espn;
      gData.otherReplays.data = v;
      gData.otherReplays.updated = nowEpoch();
    }
    gVersion++;
  };
  JsonDocument doc;
  int http = 0;
  std::vector<pl::MatchReplay> replays;
  Status dummy = Status::FormatError;
  // まず保存分だけで出す（通信を待たない）。そのあと通信して、新しい試合があれば入れ替える
  if (gSdOk) {
    gWarm = true;
    const Status ws = fetchReplays(espnId, doc, http, replays, nullptr, dummy, [&](const std::vector<pl::MatchReplay>& v) { publish(Status::Ok, 200, v, false); });
    gWarm = false;
    if (ws == Status::Ok) publish(ws, http, replays, true);
  }
  const Status rs = fetchReplays(espnId, doc, http, replays, nullptr, dummy, [&](const std::vector<pl::MatchReplay>& v) { publish(Status::Ok, 200, v, false); });
  publish(rs, http, replays, true);
}

// 表示中のリーグの全チームについて、直近の試合の詳細を手の空いているときに取って保存しておく。
// こうしておくと、リプレイでどのチームを選んでも、保存分からすぐ出せる。1回の呼び出しで通信するのは1件まで
struct ReplayPre {
  int league = -1;
  size_t team = 0;
  uint32_t doneAt = 0;
  bool done = false;
};
ReplayPre gReplayPre;
Due dReplayPre;
void replayPrefetchStep() {
  ReplayPre& c = gReplayPre;
  if (c.league != gCur) c = ReplayPre{gCur, 0, 0, false};
  if (c.done) {
    if (millis() - c.doneAt < cfg::kReplayPreSec * 1000UL) return;
    c = ReplayPre{gCur, 0, 0, false};
  }
  if (!nowEpoch() || WiFi.status() != WL_CONNECTED) return;
  std::vector<std::string> teams;
  {
    std::lock_guard<std::mutex> lk(gMu);
    for (const pl::Team& t : gData.teams.data)
      if (!t.espnId.empty()) teams.push_back(t.espnId);
  }
  if (c.team >= teams.size()) {
    c.done = true;
    c.doneAt = millis();
    return;
  }
  JsonDocument doc;
  int http = 0;
  std::vector<std::string> ids;
  dReplayPre.in(2);
  if (espnGet(String("/teams/") + teams[c.team].c_str() + "/schedule", pl::filterEspnSchedule, doc, http) != Status::Ok ||
      pl::parseEspnFinishedIds(doc, pl::kMaxReplays, ids) != Status::Ok) {
    c.team++;  // このチームは飛ばす（次の一巡でまた試す）
    return;
  }
  const int64_t now = nowEpoch();
  for (const std::string& id : ids) {
    const String url = String(cfg::kEspnBase) + pl::kLeagues[gCur].espn + "/summary?event=" + id.c_str();
    const int64_t when = cacheWhen(cachePath(url, pl::filterEspnRecap));
    if (when && now - when < static_cast<int64_t>(cfg::kSheetKeepSec)) continue;  // もう保存してある
    summaryGet(id, pl::filterEspnRecap, doc, http, cfg::kSheetKeepSec);
    return;  // 1件取ったら、いったん戻る（画面からの依頼を待たせない）。残りは次の呼び出しで
  }
  c.team++;
}

// お気に入りチームの、直近の試合の先発とリプレイ（新しい順に最大3試合）、次の相手との過去の対戦
bool fetchTeamView(const std::string& espnId) {
  JsonDocument doc;
  int http = 0, hh = 0;
  pl::TeamSheet sheet;
  std::vector<pl::MatchReplay> replays;
  pl::HeadToHead h2h;
  Status st = Status::FormatError, rs = Status::FormatError, hs = Status::FormatError;  // ESPN側のチームが特定できない場合も失敗として扱う
  if (!espnId.empty()) {
    std::string id;
    // 1試合目が読めたら、残りを待たずに出す（まだ何も出ていないときだけ）
    rs = fetchReplays(espnId, doc, http, replays, &sheet, st, [&](const std::vector<pl::MatchReplay>& v) {
      std::lock_guard<std::mutex> lk(gMu);
      if (gData.replays.st == Status::Ok && !gData.replays.data.empty() && gData.replays.data[0].teamEspnId == espnId) return;
      gData.replays = {};
      gData.replays.st = gData.replays.last = Status::Ok;
      gData.replays.http = 200;
      gData.replays.src = Src::Espn;
      gData.replays.data = v;
      gData.replays.updated = nowEpoch();
      gVersion++;
    });
    hs = espnGet(String("/teams/") + espnId.c_str() + "/schedule?fixture=true", pl::filterEspnSchedule, doc, hh);
    if (hs == Status::Ok) {
      const bool listed = doc["events"].is<JsonArrayConst>();
      hs = pl::parseEspnNextId(doc, nowEpoch(), id);
      if (hs == Status::Ok) {
        hs = summaryGet(id, pl::filterEspnH2H, doc, hh, cfg::kH2HKeepSec);
        if (hs == Status::Ok) hs = pl::parseEspnH2H(doc, espnId, h2h);
      } else if (listed) {
        // 一覧は届いたが、これからの試合が無い（シーズンの終わり）。「予定なし」として扱う
        hs = Status::Ok;
        h2h.teamEspnId = espnId;
      }
    }
  }
  commit(&AppData::sheet, st, http, std::move(sheet), Src::Espn, false);
  commit(&AppData::replays, rs, http, std::move(replays), Src::Espn, false);
  commit(&AppData::h2h, hs, hh, std::move(h2h), Src::Espn, false);
  return st == Status::Ok && hs == Status::Ok;
}

// ---- 試合中のスタッツの記録 ----（支配率とパスは、データ元に途中経過が無い。試合中に数分おきに取って、SDカードに足していく）
const char* const kSdSnapDir = "/pl-tab5/snaps";
String snapPath(const std::string& eventId) { return String(kSdSnapDir) + "/" + eventId.c_str() + ".txt"; }

// 保存してある記録を読む（時刻順。無ければ空）
void loadSnaps(const std::string& eventId, std::vector<pl::StatSnap>& out) {
  out.clear();
  if (!gSdOk || eventId.empty()) return;
  if (!SD.exists(snapPath(eventId))) return;  // 記録が無い試合（本体が動いていなかった、お気に入り以外）
  File f = SD.open(snapPath(eventId), FILE_READ);
  if (!f) return;
  while (f.available() && out.size() < pl::kMaxSnaps) {
    const String line = f.readStringUntil('\n');
    pl::StatSnap x;
    if (pl::parseSnapLine(line.c_str(), x) && (out.empty() || x.t > out.back().t)) out.push_back(x);
  }
  f.close();
}

// お気に入りチームが試合中なら、いまのスタッツを1行足す
std::string gSnapId;  // 最後に記録した試合と、その時刻
int gSnapT = -1;
void recordSnap(const std::string& espnId) {
  if (!gSdOk || espnId.empty()) return;
  std::string id;
  int t = -1;
  {
    std::lock_guard<std::mutex> lk(gMu);
    for (const pl::LiveMatch& m : gData.live.data) {
      if (!m.state.ok || m.state.v != "in" || m.id.empty()) continue;
      if (m.homeEspnId != espnId && m.awayEspnId != espnId) continue;
      if (m.detail.ok && m.detail.v == "HT") continue;  // ハーフタイムは変わらないので記録しない
      id = m.id;
      t = m.clock.ok ? pl::clockSec(m.clock.v) : -1;
    }
  }
  if (id.empty() || t < 0) return;
  if (id == gSnapId && t <= gSnapT) return;  // 時計が進んでいない
  JsonDocument doc;
  int http = 0;
  pl::MatchStats s;
  if (espnGet(String("/summary?event=") + id.c_str(), pl::filterEspnSummary, doc, http, false) != Status::Ok) return;
  if (pl::parseEspnSummary(doc, s) != Status::Ok) return;
  const std::string line = pl::snapLine(t, s);
  if (line.empty()) return;
  SD.mkdir(kSdDir);
  SD.mkdir(kSdSnapDir);
  File f = SD.open(snapPath(id), FILE_APPEND);
  if (!f) return;
  f.print(line.c_str());
  f.close();
  gSnapId = id;
  gSnapT = t;
  log_i("スタッツを記録: 試合 %s %d秒", id.c_str(), t);
}

// お気に入りチームのきょうの試合が終わっているのに、リプレイがまだその試合になっていないか
bool replayBehind(const std::string& espnId) {
  if (espnId.empty()) return false;
  const int64_t now = nowEpoch();
  std::lock_guard<std::mutex> lk(gMu);
  for (const pl::LiveMatch& m : gData.live.data) {
    if (!m.state.ok || m.state.v != "post" || !m.utc.ok) continue;
    if (m.homeEspnId != espnId && m.awayEspnId != espnId) continue;
    if (!now || now - m.utc.v > 6 * 3600) continue;
    const pl::Result<std::vector<pl::MatchReplay>>& r = gData.replays;
    if (r.st != Status::Ok || r.data.empty() || !r.data[0].utc.ok || std::llabs(r.data[0].utc.v - m.utc.v) > 3600) return true;
  }
  return false;
}

// ---------------------------------------------------------------- アイコン
// まだ取得していないアイコンを1枚だけ取りに行く。取りに行ったら true。
// 1回目は football-data.org、失敗したら2回目にESPNを使う。お気に入りチームを先に取る。
// 戻り値: 0=取るものが無い、1=ネットから取った（失敗を含む）、2=SDカードから読んだ
int fetchOneLogo() {
  LogoSlot* slot = nullptr;
  std::string crest, espnId;
  uint8_t attempt = 0;
  {
    std::lock_guard<std::mutex> lk(gMu);
    const int fav = gFav;
    for (int pass = 0; pass < 2 && !slot; ++pass) {
      for (const pl::Team& t : gData.teams.data) {
        if (pass == 0 && t.id != fav) continue;
        const std::string key = t.logoKey();
        LogoSlot* found = nullptr;
        for (size_t i = 0; i < gLogoCount; ++i)
          if (gLogos[i].key == key) found = &gLogos[i];
        if (found && (found->ready || found->tries >= 2)) continue;
        if (!found) {
          if (gLogoCount >= kMaxLogos) continue;
          found = &gLogos[gLogoCount++];
          found->key = key;
        }
        slot = found;
        crest = t.crest;
        espnId = t.espnId;
        attempt = found->tries;
        break;
      }
    }
  }
  if (!slot) return 0;

  static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  auto valid = [&](const std::vector<uint8_t>& v) { return v.size() > 24 && memcmp(v.data(), kSig, 8) == 0; };
  std::vector<uint8_t> png;
  // SDカードに保存してあれば、それを使う
  if (attempt == 0 && sdReadLogo(slot->key, png) && valid(png)) {
    std::lock_guard<std::mutex> lk(gMu);
    slot->png = std::move(png);
    slot->ready = true;
    gVersion++;
    return 2;
  }

  const String espnUrl = espnId.empty() ? String()
                                         : String("https://a.espncdn.com/combiner/i?img=/i/teamlogos/soccer/500/") +
                                               espnId.c_str() + ".png&w=200&h=200";
  // 1回目: football-data.org（無ければESPN）、2回目: もう一方
  String url = attempt == 0 ? (crest.empty() ? espnUrl : String(crest.c_str())) : (crest.empty() ? String() : espnUrl);
  bool ok = url.length() && fetchBytes(url, png, 120000) && valid(png);
  // football-data.org の画像が小さすぎる（幅120px未満）ときは、ESPNの画像に差し替える
  if (ok && attempt == 0 && !crest.empty() && espnUrl.length() && ((png[18] << 8) | png[19]) < 120) {
    std::vector<uint8_t> alt;
    if (fetchBytes(espnUrl, alt, 120000) && valid(alt)) png = std::move(alt);
  }

  if (ok) sdWriteLogo(slot->key, png);
  std::lock_guard<std::mutex> lk(gMu);
  slot->tries++;
  if (ok) {
    slot->png = std::move(png);
    slot->ready = true;  // この後は書き換えない
    gVersion++;
  }
  return 1;
}

// ---------------------------------------------------------------- 定期更新
// 試合中、または試合開始が近いか。
bool liveActive() {
  int64_t now = nowEpoch();
  std::lock_guard<std::mutex> lk(gMu);
  for (const pl::LiveMatch& m : gData.live.data) {
    if (m.state.ok && m.state.v == "in") return true;
    if (now && m.state.ok && m.state.v == "pre" && m.utc.ok && m.utc.v - now < 900 && now - m.utc.v < 3 * 3600)
      return true;
  }
  if (now) {
    for (const pl::Match& m : gData.matches.data) {
      if (!m.utc.ok || !m.status.ok) continue;
      if (m.status.v == "IN_PLAY" || m.status.v == "PAUSED") return true;
      if (m.status.v == "TIMED" && m.utc.v - now < 900 && now - m.utc.v < 3 * 3600) return true;
    }
  }
  return false;
}

void beginWifi(const std::string& ssid, const std::string& pass) {
  if (pass.empty())
    WiFi.begin(ssid.c_str());
  else
    WiFi.begin(ssid.c_str(), pass.c_str());
}

void connectWifi() {
  std::string ssid, pass;
  {
    std::lock_guard<std::mutex> lk(gMu);
    ssid = gSsid;
    pass = gPass;
  }
  if (ssid.empty()) return;  // 接続先が未設定
  WiFi.disconnect();
  beginWifi(ssid, pass);
}

void doScan() {
  gWifiBusy = 1;
  gVersion++;
  if (WiFi.status() != WL_CONNECTED) WiFi.disconnect();  // 接続を試している最中はスキャンできない
  std::vector<store::WifiNet> nets;
  const int n = WiFi.scanNetworks();
  for (int i = 0; i < n; ++i) {
    store::WifiNet w;
    w.ssid = WiFi.SSID(i).c_str();
    w.rssi = WiFi.RSSI(i);
    w.secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    if (w.ssid.empty() || w.ssid.size() > 32) continue;
    bool dup = false;
    for (store::WifiNet& x : nets)
      if (x.ssid == w.ssid) {  // 同じ名前は電波の強い方を残す
        dup = true;
        if (w.rssi > x.rssi) x = w;
      }
    if (!dup) nets.push_back(w);
  }
  WiFi.scanDelete();
  std::sort(nets.begin(), nets.end(), [](const store::WifiNet& a, const store::WifiNet& b) { return a.rssi > b.rssi; });
  if (nets.size() > 24) nets.resize(24);
  {
    std::lock_guard<std::mutex> lk(gMu);
    gNets = std::move(nets);
    gScanSeq++;
  }
  gWifiBusy = 0;
  gVersion++;
  if (WiFi.status() != WL_CONNECTED) connectWifi();
}

void doConnect() {
  std::string ssid, pass;
  {
    std::lock_guard<std::mutex> lk(gMu);
    ssid = gReqSsid;
    pass = gReqPass;
    gReqPass.clear();
  }
  gWifiBusy = 2;
  gConnFailed = false;
  gVersion++;
  WiFi.disconnect();
  vTaskDelay(pdMS_TO_TICKS(300));
  beginWifi(ssid, pass);
  const uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) vTaskDelay(pdMS_TO_TICKS(200));
  if (WiFi.status() == WL_CONNECTED) {
    // つながった接続先だけを保存する
    std::lock_guard<std::mutex> lk(gMu);
    gSsid = ssid;
    gPass = pass;
    gPrefs.putString("ssid", ssid.c_str());
    gPrefs.putString("pass", pass.c_str());
    gData.wifi = true;
  } else {
    gConnFailed = true;
    connectWifi();  // 失敗したら、保存済みの接続先に戻す
  }
  gWifiBusy = 0;
  gVersion++;
}

// 保存したものをすべて消して再起動する（取得タスクで実行する。ここからは戻らない）
void doFactoryReset() {
  {
    std::lock_guard<std::mutex> lk(gMu);
    gSsid.clear();
    gPass.clear();
    gReqPass.clear();
    gFdKey.clear();
    gPrefs.clear();  // Wi-Fiの接続先、APIキー、お気に入り、リーグ
    gPrefs.end();
  }
  WiFi.disconnect(true, true);  // Wi-Fi側が覚えている接続先も消す
  if (gFsOk) LittleFS.format();  // 選手のCSV
  if (gSdOk) removeTree(kSdDir, true);  // SDカードに保存したエンブレム（このアプリのフォルダだけ）
  vTaskDelay(pdMS_TO_TICKS(800));
  ESP.restart();
}

// ---- 選手の成績ランキング ----
bool fetchLeaders() {
  JsonDocument doc;
  int http = 0;
  pl::Leaders l;
  Status st = espnGet("/statistics", pl::filterEspnLeaders, doc, http);
  if (st == Status::Ok) st = pl::parseEspnLeaders(doc, l);
  commit(&AppData::leaders, st, http, std::move(l), Src::Espn, false);
  return st == Status::Ok;
}

// ---- 天気 ----
bool fetchWeather() {
  JsonDocument doc;
  int http = 0;
  pl::Weather w;
  const int city = gCity;
  // 今の気温・湿度・天気は Open-Meteo
  Status st = fetchJson(pl::weatherUrl(city).c_str(), nullptr, nullptr, pl::filterWeather, doc, http);
  if (st == Status::Ok) st = pl::parseWeather(doc, w);
  // 日ごとの予報は気象庁の発表を使う。取れなければ、Open-Meteo の予報を予備として出す
  std::vector<pl::DayWeather> days;
  int jhttp = 0;
  Status js = fetchJson(pl::jmaForecastUrl(city).c_str(), nullptr, nullptr, pl::filterJmaForecast, doc, jhttp);
  if (js == Status::Ok) js = pl::parseJmaForecast(doc, pl::kCities[city].area, days);
  if (city != gCity) return false;  // 取得中に地域が変わった。前の地域の結果は捨てる
  if (js == Status::Ok) {
    if (st != Status::Ok) w = pl::Weather{};  // 今の気温などは「--」になるが、予報は出せる
    pl::fillDayTemps(days, w.days);  // 当日の最高・最低は、気象庁の発表から時間とともに無くなる
    w.days = std::move(days);
    commit(&AppData::weather, Status::Ok, jhttp, std::move(w), Src::Jma, false, cfg::kWeatherStaleSec);
    return st == Status::Ok;
  }
  commit(&AppData::weather, st, http, std::move(w), Src::Meteo, st == Status::Ok, cfg::kWeatherStaleSec);
  return false;
}

// ---- ファームウェアの更新 ----
void setUpdate(store::UpdatePhase ph, const std::string& error = std::string()) {
  std::lock_guard<std::mutex> lk(gMu);
  gUpd.phase = ph;
  gUpd.error = error;
  gVersion++;
}

// 新しい版があるかを確かめる。quiet のときは、失敗しても画面の状態を変えない（自動の確認用）
void doUpdateCheck(bool quiet) {
  using store::UpdatePhase;
  if (cfg::kUpdateUrl[0] == '\0') {
    setUpdate(UpdatePhase::NotConfigured);
    return;
  }
  if (!quiet) setUpdate(UpdatePhase::Checking);
  JsonDocument doc;
  int http = 0;
  pl::UpdateManifest m;
  Status st = fetchJson(cfg::kUpdateUrl, nullptr, nullptr, pl::filterUpdateManifest, doc, http);
  if (st == Status::Ok) st = pl::parseUpdateManifest(doc, m);
  if (st != Status::Ok) {
    if (quiet) return;
    setUpdate(UpdatePhase::Failed, st == Status::FormatError ? "更新情報の形式が正しくない"
                                   : http == pl::kHttpCertError ? "接続先の証明書を確認できない"
                                   : st == Status::HttpError ? "更新情報が見つからない（HTTP " + std::to_string(http) + "）"
                                   : "通信エラー");
    return;
  }
  // 新しい版として扱うのは、署名を確かめられたものだけ
  if (m.version > cfg::kFwVersion && !verifyUpdateSig(m)) {
    Serial.println("[update] signature rejected");
    if (!quiet) setUpdate(UpdatePhase::Failed, "更新の署名を確認できない");
    return;
  }
  std::lock_guard<std::mutex> lk(gMu);
  if (m.version > cfg::kFwVersion) {
    gUpdManifest = m;
    gUpd.latest = m.name;
    gUpd.phase = UpdatePhase::Available;
  } else if (!quiet || gUpd.phase == UpdatePhase::Idle) {
    gUpd.phase = UpdatePhase::UpToDate;
  }
  gUpd.error.clear();
  gVersion++;
}

void updateProgress(int percent) {
  std::lock_guard<std::mutex> lk(gMu);
  gUpd.percent = percent;
}

// 受信と照合が済み、書き込みを始める直前に呼ばれる。
// 画面に知らせを出し、画面が消えるまで待ってから戻る（書き込みの間は画面がちらつくため、消しておく）
void updateBeforeWrite() {
  setUpdate(store::UpdatePhase::Writing);
  vTaskDelay(pdMS_TO_TICKS(cfg::kUpdateNoticeMs + 800));
}

// ダウンロードして書き込み、成功したら再起動する（成功時は戻らない）
void doUpdate() {
  using store::UpdatePhase;
  pl::UpdateManifest m;
  {
    std::lock_guard<std::mutex> lk(gMu);
    if (gUpd.phase != UpdatePhase::Available) return;
    m = gUpdManifest;
    gUpd.phase = UpdatePhase::Downloading;
    gUpd.percent = 0;
    gVersion++;
  }
  const char* err = "";
  // 書き込む直前にも、番号と署名をもう一度確かめる
  if (m.version <= cfg::kFwVersion || !verifyUpdateSig(m)) {
    setUpdate(UpdatePhase::Failed, "更新の署名を確認できない");
    return;
  }
  if (!fetchFirmware(m.url.c_str(), m.size, m.sha256, updateProgress, updateBeforeWrite, err)) {
    setUpdate(UpdatePhase::Failed, err);
    return;
  }
  setUpdate(UpdatePhase::Done);
  vTaskDelay(pdMS_TO_TICKS(2500));  // 画面に結果を出す時間
  ESP.restart();
}

// SDカードに保存してあるエンブレムを、表示中のリーグの分だけまとめて読む（通信はしない）
void loadLogosFromSd() {
  if (!gSdOk) return;
  static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::string> keys;
  {
    std::lock_guard<std::mutex> lk(gMu);
    for (const pl::Team& t : gData.teams.data) keys.push_back(t.logoKey());
  }
  bool any = false;
  for (const std::string& key : keys) {
    {
      std::lock_guard<std::mutex> lk(gMu);
      bool have = false;
      for (size_t i = 0; i < gLogoCount; ++i)
        if (gLogos[i].key == key && gLogos[i].ready) have = true;
      if (have) continue;
    }
    std::vector<uint8_t> png;
    if (!sdReadLogo(key, png) || png.size() <= 24 || memcmp(png.data(), kSig, 8) != 0) continue;
    std::lock_guard<std::mutex> lk(gMu);
    LogoSlot* slot = nullptr;
    for (size_t i = 0; i < gLogoCount; ++i)
      if (gLogos[i].key == key) slot = &gLogos[i];
    if (!slot && gLogoCount < kMaxLogos) {
      slot = &gLogos[gLogoCount++];
      slot->key = key;
    }
    if (!slot || slot->ready) continue;
    slot->png = std::move(png);
    slot->ready = true;
    any = true;
  }
  if (any) {
    std::lock_guard<std::mutex> lk(gMu);
    gVersion++;
  }
}

// 選んだ試合のスタッツ。まず保存分を探し、無ければ通信する
void fetchDetail() {
  store::MatchRef ref;
  {
    std::lock_guard<std::mutex> lk(gMu);
    ref = gDetailRef;
  }
  pl::MatchStats s;
  Status st = Status::FormatError;
  int http = 0;
  pl::MatchStats old;  // 試合の途中で保存された分。取り直せなかったときだけ使う
  bool haveOld = false;
  const int64_t warmTime = gWarmTime;
  for (int pass = 0; pass < 2 && st != Status::Ok; ++pass) {
    gWarm = pass == 0;  // 1回目は保存分だけ
    if (gWarm && (!gSdOk || ref.live)) continue;  // 試合中は保存分を出さない（古い内容になる）
    if (!gWarm && WiFi.status() != WL_CONNECTED) {
      st = Status::NetworkError;
      break;
    }
    JsonDocument doc;
    std::string eventId = ref.eventId;
    st = eventId.empty() ? Status::FormatError : Status::Ok;
    if (eventId.empty() && !ref.homeEspnId.empty()) {
      st = espnGet(String("/teams/") + ref.homeEspnId.c_str() + "/schedule", pl::filterEspnSchedule, doc, http);
      if (st == Status::Ok) st = pl::parseEspnEventNear(doc, ref.utc, eventId);
    }
    if (st == Status::Ok) {
      gWarmTime = 0;
      // 試合中の内容は保存しない（終わったあとに開いたとき、途中の内容が出てしまう）
      st = espnGet(String("/summary?event=") + eventId.c_str(), pl::filterEspnSummary, doc, http, !ref.live);
      if (st == Status::Ok) st = pl::parseEspnSummary(doc, s);
      // 保存分が、試合が終わる前（開始から3時間以内）に保存されたものなら、途中の内容なので取り直す
      if (st == Status::Ok && gWarm && ref.utc && gWarmTime && gWarmTime < ref.utc + 3 * 3600) {
        old = s;
        haveOld = true;
        st = Status::NetworkError;
      }
    }
  }
  gWarm = false;
  gWarmTime = warmTime;
  if (st != Status::Ok && haveOld) {
    s = old;
    st = Status::Ok;
  }
  std::lock_guard<std::mutex> lk(gMu);
  if (gData.detailKey != ref.key) return;  // 待っている間に別の試合が選ばれた
  if (st != Status::Ok && ref.live && gData.detail.st == Status::Ok) return;  // 取り直しの失敗では、出ている内容を消さない
  gData.detail = {};
  gData.detail.st = gData.detail.last = st;
  gData.detail.http = http;
  if (st == Status::Ok) {
    gData.detail.src = Src::Espn;
    gData.detail.data = std::move(s);
    gData.detail.updated = nowEpoch();
  }
  gVersion++;
}

// ---------------------------------------------------------------- 選手の所属歴
// 選手を押したとき: 保存してあればそれを出し、無ければ（または古ければ）取りに行く
void fetchBio() {
  std::string id;
  {
    std::lock_guard<std::mutex> lk(gMu);
    id = gBioRef;
  }
  if (id.empty()) return;
  const String url = pl::espnBioUrl(pl::kLeagues[gCur].espn, id).c_str();
  JsonDocument doc;
  int http = 0;
  bool fromNet = false;
  pl::PlayerBio bio;
  Status st = cachedGet(url, pl::filterEspnBio, doc, http, cfg::kBioSec, fromNet);
  bool old = false;
  if (st != Status::Ok && gSdOk) {
    // 取りに行けなかった。古くても、保存してあるものがあれば出す
    int64_t when = 0;
    if (cacheRead(cachePath(url, pl::filterEspnBio), doc, when)) {
      st = Status::Ok;
      old = true;
    }
  }
  if (st == Status::Ok) st = pl::parseEspnBio(doc, bio);
  std::lock_guard<std::mutex> lk(gMu);
  if (gData.bioId != id) return;  // 待っている間に別の選手が選ばれた
  gData.bio = {};
  gData.bio.st = gData.bio.last = st;
  gData.bio.http = http;
  if (st == Status::Ok) {
    gData.bio.src = fromNet && !old ? Src::Espn : Src::Saved;
    gData.bio.data = std::move(bio);
    gData.bio.updated = nowEpoch();
  }
  gVersion++;
}

// 5リーグの全チーム・全選手の所属歴を、少しずつ取ってSDカードにためる。
// 1回の呼び出しで通信は1件まで。全部そろったら、kBioPassSec ごとに見直す（古くなったものだけ取り直す）。
struct Crawl {
  int league = 0;
  bool teamsLoaded = false;
  std::vector<std::string> teams;
  size_t ti = 0;
  std::vector<std::string> players;
  size_t pi = 0;
  int saved = 0, seen = 0, fails = 0;
  bool done = false;
  uint32_t doneAt = 0;
};
Crawl gCrawl;
Due dCrawl;

void crawlPublish() {
  std::lock_guard<std::mutex> lk(gMu);
  const bool changed = gSync.done != gCrawl.done || gSync.league != gCrawl.league || gSync.saved / 20 != gCrawl.saved / 20;
  gSync.saved = gCrawl.saved;
  gSync.seen = gCrawl.seen;
  gSync.league = gCrawl.league;
  gSync.done = gCrawl.done;
  if (changed) gVersion++;
}

void crawlStep() {
  Crawl& c = gCrawl;
  if (c.done) {
    if (millis() - c.doneAt < cfg::kBioPassSec * 1000UL) return;
    c = Crawl{};
  }
  if (!nowEpoch()) return;  // 時刻が合うまでは、保存分の古さを判断できない
  const char* lg = pl::kLeagues[c.league].espn;
  JsonDocument doc;
  int http = 0;
  bool fromNet = false;
  auto failed = [&](Status st) {
    // 通信の失敗は少し待ってやり直す。何度も続くものや、形式の違うものは飛ばして先へ進む
    if (st == Status::NetworkError && ++c.fails < 5) {
      dCrawl.in(cfg::kRetrySec);
      return true;
    }
    c.fails = 0;
    return false;
  };
  if (!c.teamsLoaded) {
    std::vector<pl::EspnTeam> teams;
    Status st = cachedGet(String(cfg::kEspnBase) + lg + "/teams", pl::filterEspnTeams, doc, http, cfg::kBioRosterSec, fromNet);
    if (st == Status::Ok) st = pl::parseEspnTeams(doc, teams);
    if (st != Status::Ok && failed(st)) return;
    c.fails = 0;
    for (const pl::EspnTeam& t : teams) c.teams.push_back(t.id);
    c.teamsLoaded = true;
    c.ti = 0;
    if (fromNet) dCrawl.in(1);
    return;
  }
  if (c.pi >= c.players.size()) {
    c.players.clear();
    c.pi = 0;
    if (c.ti >= c.teams.size()) {
      // このリーグは終わり。次のリーグへ
      c.teams.clear();
      c.teamsLoaded = false;
      if (++c.league >= pl::kLeagueCount) {
        c.league = 0;
        c.done = true;
        c.doneAt = millis();
        log_i("選手の所属歴: 一巡した（%d / %d 人）", c.saved, c.seen);
      }
      crawlPublish();
      return;
    }
    // 次のチームの名簿（選手のID。身長・体重や今季の成績もここに入っていて、一緒に保存される）
    std::vector<pl::Player> roster;
    Status st = cachedGet(String(cfg::kEspnBase) + lg + "/teams/" + c.teams[c.ti].c_str() + "/roster", pl::filterEspnRoster, doc,
                          http, cfg::kBioRosterSec, fromNet);
    if (st == Status::Ok) st = pl::parseEspnRoster(doc, roster);
    if (st != Status::Ok && failed(st)) return;
    c.fails = 0;
    ++c.ti;
    for (const pl::Player& p : roster)
      if (!p.id.empty()) c.players.push_back(p.id);
    c.seen += static_cast<int>(c.players.size());
    if (fromNet) dCrawl.in(1);
    return;
  }
  // 選手を1人ずつ。保存済みで新しいものは通信せずに飛ばす（1回に30人まで）
  const int64_t now = nowEpoch();
  for (int n = 0; n < 30 && c.pi < c.players.size(); ++n) {
    const String url = pl::espnBioUrl(lg, c.players[c.pi]).c_str();
    const String path = cachePath(url, pl::filterEspnBio);
    const int64_t when = cacheWhen(path);
    if (when && now - when < static_cast<int64_t>(cfg::kBioSec)) {
      ++c.pi;
      ++c.saved;
      continue;
    }
    const Status st = fetchJson(url, nullptr, nullptr, pl::filterEspnBio, doc, http);
    if (st == Status::Ok) {
      cacheWrite(path, doc);
      ++c.saved;
    } else if (failed(st)) {
      return;
    }
    c.fails = 0;
    ++c.pi;
    dCrawl.in(1);  // 相手のサーバーに続けざまに送らないよう、1件ごとに間をあける
    break;
  }
  crawlPublish();
}

// 保存してあるデータだけで、表示中のリーグの画面を埋める（通信はしない）
void warmFromSaved() {
  if (!gSdOk) return;
  const uint32_t t0 = millis();
  gWarm = true;
  gWarmTime = 0;
  fetchTeams();
  gWarmTime = 0;
  fetchStandings();
  gWarmTime = 0;
  fetchMatches();
  gWarmTime = 0;
  fetchLeaders();
  int fav;
  {
    std::lock_guard<std::mutex> lk(gMu);
    fav = gFav;
  }
  if (fav) {
    gWarmTime = 0;
    fetchRoster(fav, favEspnId());
    gWarmTime = 0;
    fetchTeamView(favEspnId());
  }
  gWarm = false;
  loadLogosFromSd();
  log_i("保存データから表示: %lu ms", static_cast<unsigned long>(millis() - t0));
}

// 表示していないリーグのデータを取り直して、SDカードの保存分を新しくする（画面には出さない）
void prefetchLeague(int league) {
  const uint32_t t0 = millis();
  const int saved = gCur;
  gCur = league;  // commit は「表示中のリーグと違う」ことを見て結果を捨てるので、保存だけが行われる
  fetchTeams();
  fetchStandings();
  fetchLeaders();
  // シーズン全体の日程は時間がかかるので、裏での更新では6時間に1回だけ
  if (!gFullMatchesAt[league] || millis() - gFullMatchesAt[league] > cfg::kMatchesFullSec * 1000UL) {
    if (fetchMatches()) gFullMatchesAt[league] = millis() | 1;
  }
  // そのリーグのお気に入りチームの名簿
  const std::string espnId = gPrefs.getString((String("favE") + league).c_str(), "").c_str();
  if (!espnId.empty()) {
    JsonDocument doc;
    int http = 0;
    espnGet(String("/teams/") + espnId.c_str() + "/roster", pl::filterEspnRoster, doc, http);
  }
  gCur = saved;
  log_i("裏で更新: %s %lu ms", pl::kLeagues[league].name, static_cast<unsigned long>(millis() - t0));
}

void worker(void*) {
  uint32_t lastWifiTry = millis();
  bool warmedOnce = false;
  bool timeConfigured = false;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(100));  // 画面からの依頼（リーグの切り替え、試合の詳細）にすぐ応じられるよう、短く回す
    if (gResetReq) doFactoryReset();
    // 起動直後と、リーグが切り替わったとき: まず保存してあるデータを表示し、そのあと通信ですべて取り直す
    if (gCur != gLeague || !warmedOnce) {
      warmedOnce = true;
      netAbort(false);
      {
        std::lock_guard<std::mutex> lk(gMu);
        gCur = gLeague;
        for (Due* x : {&dTeams, &dStand, &dMatches, &dLive, &dRoster, &dStats, &dLogoRetry, &dLeaders, &dTeamView}) x->next = millis();
        dMatchesFull.in(600);  // 切り替えた直後は保存分と直近の更新で足りる。シーズン全体はあとで取る
        gRosterFav = gStatsFav = gViewFav = -1;
        gFplTeams.clear();
      }
      warmFromSaved();
    }
    // 画面からの依頼に応じる。裏での更新を打ち切らせたあとなら、まず打ち切りを解く
    auto serve = [&]() {
      if (gBgAbort.exchange(false) && gCur == gLeague) netAbort(false);
      if (gDetailReq.exchange(false)) fetchDetail();
      if (gBioReq.exchange(false)) fetchBio();
      // 選んだチームのリプレイ: 選んだときと、そのあとは30分ごとに取り直す（新しい試合に替わるように）
      if (gReplayReq.exchange(false) || (gReplayOn && millis() - gReplayAt > cfg::kTeamViewSec * 1000UL)) {
        gReplayAt = millis();
        fetchOtherReplays();
      }
    };
    // 裏での更新を1つ行う。途中で画面から依頼が来たら受信が打ち切られるので、すぐ戻って依頼に応じる
    auto background = [&](const std::function<void()>& work) {
      gBgWork = true;
      if (!gDetailReq && !gBioReq && !gReplayReq) work();
      gBgWork = false;
      serve();
    };
    serve();
    if (gConnReq.exchange(false)) {
      doConnect();
      lastWifiTry = millis();
    }
    if (gScanReq.exchange(false)) {
      doScan();
      lastWifiTry = millis();
    }
    bool up = WiFi.status() == WL_CONNECTED;
    {
      std::lock_guard<std::mutex> lk(gMu);
      if (gData.wifi != up) {
        gData.wifi = up;
        gVersion++;
      }
    }
    if (!up) {
      // 更新の依頼は、接続していなければその場で失敗にする
      if (gUpdCheckReq.exchange(false) | gUpdStartReq.exchange(false))
        setUpdate(cfg::kUpdateUrl[0] ? store::UpdatePhase::Failed : store::UpdatePhase::NotConfigured,
                  "Wi-Fiに接続していない");
      if (millis() - lastWifiTry > 20000) {
        lastWifiTry = millis();
        connectWifi();
      }
      continue;
    }
    if (gUpdStartReq.exchange(false)) doUpdate();
    if (gUpdCheckReq.exchange(false)) {
      doUpdateCheck(false);
      dUpdate.in(cfg::kUpdateCheckSec);
    } else if (dUpdate.due()) {
      doUpdateCheck(true);
      dUpdate.in(cfg::kUpdateCheckSec);
    }
    if (!timeConfigured) {
      configTzTime("JST-9", "ntp.nict.jp", "pool.ntp.org");
      timeConfigured = true;
    }
    {
      std::lock_guard<std::mutex> lk(gMu);
      if (gCityChanged.exchange(false)) dWeather.next = millis();
      if (gKeyChanged.exchange(false))  // APIキーが変わったら、football-data.org を使うものをすぐ取り直す
        for (Due* x : {&dTeams, &dStand, &dMatches, &dRoster}) x->next = millis();
    }

    // 主のデータ元が失敗している間（予備で表示中を含む）は、短い間隔で取り直す
    bool active = liveActive();
    // 試合中のスコアは最優先で取る
    if (dLive.due()) {
      bool ok = fetchLive();
      active = liveActive();
      dLive.in(!ok ? cfg::kRetrySec : active ? cfg::kLiveActiveSec : cfg::kLiveSec);
    }
    // 天気は小さくてすぐ終わるので、時間のかかる日程などより先に取る
    if (dWeather.due()) dWeather.in(fetchWeather() ? cfg::kWeatherSec : cfg::kRetrySec);
    if (dTeams.due()) dTeams.in(fetchTeams() ? cfg::kTeamsSec : cfg::kRetrySec);
    // 順位表は小さいので、時間のかかる日程より先に取る
    if (dStand.due())
      dStand.in(!fetchStandings() ? cfg::kRetrySec * 2 : active ? cfg::kStandingsLiveSec : cfg::kStandingsSec);
    if (dLeaders.due()) dLeaders.in(fetchLeaders() ? cfg::kLeadersSec : cfg::kRetrySec * 2);
    // 日程はいちばん時間がかかる（20秒以上のことがある）ので、最後に取る
    if (dMatches.due()) {
      bool haveFd;
      {
        std::lock_guard<std::mutex> lk(gMu);
        haveFd = gData.matches.st == Status::Ok && gData.matches.src == Src::Fd && !gData.matches.data.empty();
      }
      bool ok;
      if (!haveFd || dMatchesFull.due()) {
        ok = fetchMatches();  // シーズン全体（時間がかかる）
        dMatchesFull.in(ok ? cfg::kMatchesFullSec : cfg::kRetrySec * 5);
      } else {
        ok = fetchMatchesWindow();  // 直近だけ（数秒）
      }
      dMatches.in(!ok ? cfg::kRetrySec : active ? cfg::kMatchesLiveSec : cfg::kMatchesSec);
    }

    // アイコンは1周につき1枚ずつ取り、他の更新を待たせない。失敗したものは10分後にまとめて再試行する。
    // 表示していないリーグを、1つずつ順に裏で更新する。
    // 試合中や、画面を操作している間は行わない（取得に時間がかかり、その間ほかの更新が待たされるため）
    if (gSdOk && dPrefetch.due() && !active && millis() - gLastTouch > cfg::kPrefetchIdleSec * 1000UL && gCur == gLeague) {
      if (gPrefetchNext == gLeague) gPrefetchNext = (gPrefetchNext + 1) % pl::kLeagueCount;
      background([&]() { prefetchLeague(gPrefetchNext); });
      gPrefetchNext = (gPrefetchNext + 1) % pl::kLeagueCount;
      // 最初の一巡（保存分がまだ無い）は間を詰めて、早くそろえる
      static int rounds = 0;
      dPrefetch.in(++rounds < pl::kLeagueCount ? 60 : cfg::kPrefetchSec);
    }
    // 全選手の所属歴を少しずつ集める。画面を触っている間と試合中は休む
    if (gSdOk && dCrawl.due() && !active && millis() - gLastTouch > cfg::kCrawlIdleSec * 1000UL && gCur == gLeague) background([&]() { crawlStep(); });
    // リプレイ用に、全チームの直近の試合を少しずつ取っておく（どのチームを選んでもすぐ出るように）
    if (gSdOk && dReplayPre.due() && !active && millis() - gLastTouch > cfg::kCrawlIdleSec * 1000UL && gCur == gLeague) background([&]() { replayPrefetchStep(); });
    int lr = fetchOneLogo();
    for (int n = 0; lr == 2 && n < 40; ++n) lr = fetchOneLogo();  // SDカードからは続けて読む
    if (!lr && dLogoRetry.due()) {
      dLogoRetry.in(600);
      std::lock_guard<std::mutex> lk(gMu);
      for (size_t i = 0; i < gLogoCount; ++i)
        if (!gLogos[i].ready) gLogos[i].tries = 0;
    }

    if (gCur != gLeague) continue;  // この周の途中でリーグが切り替わった。お気に入りも変わっているので次の周で扱う
    int fav = gFav;
    if (fav) {
      if (fav != gRosterFav || dRoster.due()) {
        if (fav != gRosterFav) {
          // 通信の前に、保存済みの名簿をすぐ表示する
          std::vector<pl::Player> saved;
          if (loadSavedRoster(favKey(), saved)) {
            pl::refreshAges(saved, todayJst());
            commit(&AppData::roster, Status::Ok, 0, std::move(saved), Src::Saved, false);
          }
        }
        gRosterFav = fav;
        dRoster.in(fetchRoster(fav, favEspnId()) ? cfg::kRosterSec : cfg::kRetrySec * 5);
      }
      // 直近の先発と、次の相手との過去の対戦。試合中は取らない（終わってから先発が確定する）
      if (fav != gViewFav || (dTeamView.due() && !active)) {
        gViewFav = fav;
        dTeamView.in(fetchTeamView(favEspnId()) ? cfg::kTeamViewSec : cfg::kRetrySec * 5);
      } else if (active && static_cast<int32_t>(millis() - gSnapNext) >= 0) {
        // 試合中: 約3分おきにスタッツを記録する（リプレイで、支配率とパスを再生位置に合わせて出すため）
        gSnapNext = millis() + cfg::kSnapSec * 1000UL;
        recordSnap(favEspnId());
      } else if (static_cast<int32_t>(millis() - gViewTry) >= 0 && replayBehind(favEspnId())) {
        // 試合が終わったら、30分ごとの更新を待たずにリプレイを取りに行く（新しい試合に替わるまで、2分おきに試す）
        gViewTry = millis() + 120000UL;
        fetchTeamView(favEspnId());
      }
    }
  }
}

}  // namespace

namespace store {

void begin() {
  gPrefs.begin("pl", false);
  gFsOk = LittleFS.begin(true);  // 初回は自動で初期化する
  sdBegin();
  gLeague = std::min(std::max(static_cast<int>(gPrefs.getInt("league", 0)), 0), pl::kLeagueCount - 1);
  gCur = gLeague;
  gData.league = gLeague;
  gCity = std::min(std::max(static_cast<int>(gPrefs.getInt("city", pl::kDefaultCity)), 0), pl::kCityCount - 1);
  gFlipped = gPrefs.getBool("flip", false);
  gData.city = gCity;
  loadFavorite();
  gFdKey = gPrefs.isKey("fdkey") ? std::string(gPrefs.getString("fdkey", "").c_str()) : std::string(FD_API_KEY);

#if CONFIG_IDF_TARGET_ESP32P4
  // Tab5のWi-Fiは別チップ（ESP32-C6）が担当する。M5Stack公式ドキュメントのピン割り当て。
  WiFi.setPins(GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_11, GPIO_NUM_10, GPIO_NUM_9, GPIO_NUM_8, GPIO_NUM_15);
#endif
  WiFi.mode(WIFI_STA);
  // 接続先: 本体に保存したもの → 無ければ secrets.h の初期値
  gSsid = gPrefs.getString("ssid", "").c_str();
  gPass = gPrefs.getString("pass", "").c_str();
  if (gSsid.empty() && WIFI_SSID[0] != '\0') {
    gSsid = WIFI_SSID;
    gPass = WIFI_PASS;
  }
  if (!gSsid.empty()) beginWifi(gSsid, gPass);

  xTaskCreate(worker, "plfetch", 24576, nullptr, 1, nullptr);
}

uint32_t version() { return gVersion; }

void snapshot(AppData& out) {
  std::lock_guard<std::mutex> lk(gMu);
  out = gData;
}

int league() { return gLeague; }

void setLeague(int index) {
  if (index < 0 || index >= pl::kLeagueCount) return;
  std::lock_guard<std::mutex> lk(gMu);
  if (index == gLeague) return;
  netAbort(true);  // 前のリーグの受信が進行中なら打ち切る（取得タスクが切り替えを処理するときに解除する）
  gLeague = index;
  gPrefs.putInt("league", index);
  loadFavorite();
  // 前のリーグの情報が残らないよう、すべて読み込み中の状態に戻す（アイコンは残す）
  const bool wifi = gData.wifi;
  pl::Result<pl::Weather> weather = std::move(gData.weather);  // 天気はリーグと関係ないので残す
  gData = AppData{};
  gData.wifi = wifi;
  gData.weather = std::move(weather);
  gData.city = gCity;
  gData.league = index;
  gReplayRef.clear();  // 選んでいたチームは前のリーグのものなので、やめる
  gReplayOn = false;
  gVersion++;
}

int favorite() { return gFav; }

void setFavorite(int teamId) {
  std::lock_guard<std::mutex> lk(gMu);
  gFav = teamId;
  gFavEspn.clear();
  for (const pl::Team& t : gData.teams.data)
    if (t.id == teamId) gFavEspn = t.espnId;
  saveFavorite(teamId, gFavEspn);
  // 前のチームの情報が残らないよう、読み込み中の状態に戻す
  gData.roster = {};
  gData.stats = {};
  gData.sheet = {};
  gData.replays = {};
  gData.h2h = {};
  gVersion++;
}

void touched() { gLastTouch = millis(); }

void openMatch(const MatchRef& ref) {
  std::lock_guard<std::mutex> lk(gMu);
  // 試合中の取り直しでは、届くまで前の内容を出したままにする（30秒ごとに空欄に戻さない）
  const bool refresh = ref.live && gData.detailKey == ref.key && gData.detail.st == Status::Ok;
  gDetailRef = ref;
  gData.detailKey = ref.key;
  if (!refresh) gData.detail = {};  // 読み込み中
  gDetailReq = true;
  urgent();
  gVersion++;
}

void openReplayTeam(const std::string& espnId) {
  std::lock_guard<std::mutex> lk(gMu);
  gReplayRef = espnId;
  if (gData.otherReplayTeam != espnId) gData.otherReplays = {};  // 読み込み中
  gData.otherReplayTeam = espnId;
  gReplayReq = gReplayOn = !espnId.empty();
  if (gReplayReq) urgent();
  gVersion++;
}

void openPlayer(const std::string& playerId) {
  std::lock_guard<std::mutex> lk(gMu);
  gBioRef = playerId;
  gData.bioId = playerId;
  gData.bio = {};  // 読み込み中
  gBioReq = true;
  urgent();
  gVersion++;
}

void playerSync(PlayerSync& out) {
  std::lock_guard<std::mutex> lk(gMu);
  out = gSync;
}

bool flipped() { return gFlipped; }

void setFlipped(bool on) {
  std::lock_guard<std::mutex> lk(gMu);
  gFlipped = on;
  gPrefs.putBool("flip", on);
  gVersion++;
}

int city() { return gCity; }

void setCity(int index) {
  if (index < 0 || index >= pl::kCityCount) return;
  std::lock_guard<std::mutex> lk(gMu);
  if (index == gCity) return;
  gCity = index;
  gPrefs.putInt("city", index);
  gData.city = index;
  gData.weather = {};  // 前の地域の天気が残らないよう、読み込み中の状態に戻す
  gCityChanged = true;
  gVersion++;
}

void apiKeyInfo(ApiKeyInfo& out) {
  std::lock_guard<std::mutex> lk(gMu);
  out.set = !gFdKey.empty();
  out.tail = gFdKey.size() >= 8 ? gFdKey.substr(gFdKey.size() - 4) : std::string();
}

void setApiKey(const std::string& key) {
  std::string k;
  for (char c : key)
    if (c > ' ' && c < 0x7F) k.push_back(c);  // 空白は入力の間違いとして取り除く
  if (k.size() > 64) return;
  std::lock_guard<std::mutex> lk(gMu);
  gFdKey = k;
  gPrefs.putString("fdkey", k.c_str());  // 空文字も保存する（secrets.h の初期値に戻さないため）
  gKeyChanged = true;
  gVersion++;
}

void factoryReset() { gResetReq = true; }

void sdInfo(SdInfo& out) {
  out.present = gSdOk;
  out.logos = gSdLogos;
}

void updateInfo(UpdateInfo& out) {
  std::lock_guard<std::mutex> lk(gMu);
  out = gUpd;
  out.current = cfg::kFwName;
}

void updateCheck() {
  {
    std::lock_guard<std::mutex> lk(gMu);
    if (gUpd.phase == UpdatePhase::Checking || gUpd.phase == UpdatePhase::Downloading || gUpd.phase == UpdatePhase::Done)
      return;
    gUpd.phase = cfg::kUpdateUrl[0] ? UpdatePhase::Checking : UpdatePhase::NotConfigured;
    gUpd.error.clear();
    gVersion++;
  }
  gUpdCheckReq = true;
}

void updateStart() {
  std::lock_guard<std::mutex> lk(gMu);
  if (gUpd.phase == UpdatePhase::Available) gUpdStartReq = true;
}

void updateConfirmBoot() { esp_ota_mark_app_valid_cancel_rollback(); }

#ifdef PL_DEBUG_SERIAL
namespace {
void listDir(Print& out, const String& path, int depth, int& count) {
  File dir = SD.open(path);
  if (!dir || !dir.isDirectory()) return;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    if (++count > 400) return;
    const String full = path + (path.endsWith("/") ? "" : "/") + f.name();
    if (f.isDirectory()) {
      out.printf("PLSD D %s\n", full.c_str());
      if (depth < 3) listDir(out, full, depth + 1, count);
    } else {
      out.printf("PLSD F %s %u\n", full.c_str(), static_cast<unsigned>(f.size()));
    }
  }
}
}  // namespace

// 確認用: SDカードの中身をすべて消し、このアプリ用のフォルダだけにする（元に戻せない）
void debugSdWipe(Print& out) {
  if (!gSdOk) {
    out.print("\nPLSD なし\nPLEND\n");
    return;
  }
  removeTree("/", false);
  SD.mkdir(kSdDir);
  SD.mkdir(kSdLogoDir);
  gSdLogos = 0;
  out.print("\nPLSD 消去しました\n");
  debugSd(out);
}

// 確認用: SDカードの種類と容量、入っているファイルの一覧を送る
void debugSd(Print& out) {
  if (!gSdOk) {
    out.print("\nPLSD なし\nPLEND\n");
    return;
  }
  out.printf("\nPLSD type=%d size=%lluMB used=%lluMB\n", static_cast<int>(SD.cardType()), SD.cardSize() / (1024ULL * 1024),
             SD.usedBytes() / (1024ULL * 1024));
  int count = 0;
  listDir(out, "/", 0, count);
  out.printf("PLSD 計 %d 件%s\nPLEND\n", count, count > 400 ? "（400件で打ち切り）" : "");
}
#endif

void wifiInfo(WifiInfo& out) {
  std::lock_guard<std::mutex> lk(gMu);
  out.ssid = gSsid;
  out.hasSaved = !gSsid.empty();
  out.nets = gNets;
  out.scanSeq = gScanSeq;
  const uint8_t busy = gWifiBusy;
  out.phase = busy == 1 ? WifiPhase::Scanning
              : busy == 2 ? WifiPhase::Connecting
              : gData.wifi ? WifiPhase::Connected
              : gConnFailed ? WifiPhase::Failed
                            : WifiPhase::Idle;
}

void wifiScan() { gScanReq = true; }

void wifiConnect(const std::string& ssid, const std::string& pass) {
  if (ssid.empty() || ssid.size() > 32 || pass.size() > 63) return;
  std::lock_guard<std::mutex> lk(gMu);
  gReqSsid = ssid;
  gReqPass = pass;
  gConnFailed = false;
  gConnReq = true;
}

bool logo(const std::string& key, const uint8_t*& data, size_t& len) {
  if (key.empty()) return false;
  std::lock_guard<std::mutex> lk(gMu);
  for (size_t i = 0; i < gLogoCount; ++i) {
    const LogoSlot& s = gLogos[i];
    if (s.ready && s.key == key) {
      data = s.png.data();
      len = s.png.size();
      return true;
    }
  }
  return false;
}

}  // namespace store
