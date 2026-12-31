// 取得したデータの保管と、裏で動く定期更新。
// 通信は専用のタスクで行うので、取得中も画面の操作は止まらない。
#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "pl_models.h"

#ifdef PL_DEBUG_SERIAL
class Print;
#endif

struct AppData {
  pl::Result<std::vector<pl::Team>> teams;       // football-data.org（失敗時はESPNで代用）
  pl::Result<pl::Standings> standings;           // football-data.org
  pl::Result<std::vector<pl::Match>> matches;    // football-data.org
  pl::Result<std::vector<pl::Player>> roster;    // ESPN
  pl::Result<pl::MatchStats> stats;              // ESPN
  pl::Result<std::vector<pl::LiveMatch>> live;   // ESPN
  pl::Result<pl::Leaders> leaders;               // ESPN。得点とアシストのランキング
  pl::Result<pl::MatchStats> detail;             // ESPN。日程やライブで選んだ1試合のスタッツ
  int detailKey = 0;                             // detail がどの試合のものか（openMatch に渡した key）
  pl::Result<pl::PlayerBio> bio;                 // ESPN。選んだ選手の所属歴
  std::string bioId;                             // bio がどの選手のものか（openPlayer に渡したID）
  pl::Result<pl::TeamSheet> sheet;               // ESPN。お気に入りチームの直近の試合の先発と並び
  pl::Result<std::vector<pl::MatchReplay>> replays;  // ESPN。お気に入りチームの直近の試合の出来事（リプレイ用。新しい順に最大3試合）
  pl::Result<std::vector<pl::MatchReplay>> otherReplays;  // ESPN。リプレイのタブで選んだ、お気に入り以外のチームのもの
  std::string otherReplayTeam;                   // otherReplays がどのチームのものか（openReplayTeam に渡したID）
  pl::Result<pl::HeadToHead> h2h;                // ESPN。お気に入りチームと次の相手の過去の対戦（相手が空なら予定なし）
  pl::Result<pl::Weather> weather;               // Open-Meteo（リーグとは関係なく、選んだ地域のもの）
  int league = 0;      // 表示中のリーグ（pl::kLeagues の番号）
  int city = pl::kDefaultCity;  // 天気を表示する地域（pl::kCities の番号）
  int espnMapped = 0;  // ESPNのIDと対応づけられたチーム数
  bool wifi = false;
};

namespace store {

void begin();                   // 定期更新のタスクを開始する
uint32_t version();             // データが変わるたびに増える
void snapshot(AppData& out);    // 現在のデータを写し取る
int league();                   // 表示中のリーグ（pl::kLeagues の番号）
void setLeague(int index);      // リーグを切り替え、すべてのデータを取り直す。お気に入りはリーグごとに覚えている
int favorite();                 // 表示中のリーグのお気に入りチームのID（未設定は0）
void setFavorite(int teamId);   // 保存し、選手とスタッツを取り直す
// 選んだ試合のスタッツを取りに行く。結果は AppData::detail に入る（一度取ったものはSDカードから出る）。
struct MatchRef {
  int key = 0;              // 呼び出し側で決める、その試合を表す番号（0以外）
  std::string eventId;      // ESPNの試合ID（分かっていれば）
  std::string homeEspnId;   // ホームチームのESPN側ID（試合IDが分からないとき、日程から探すのに使う）
  int64_t utc = 0;          // 開始時刻
  bool live = false;        // 試合中。保存分は使わず、毎回取りに行く（同じ試合の取り直しでは、前の内容を出したまま待つ）
};
void openMatch(const MatchRef& ref);
// リプレイのタブで、お気に入り以外のチームを選んだ。結果は AppData::otherReplays に入る。空を渡すと取り直しをやめる
void openReplayTeam(const std::string& espnId);
// 選んだ選手の所属歴を取りに行く。結果は AppData::bio に入る（SDカードに保存してあれば、そこから出る）。
void openPlayer(const std::string& playerId);
// 全選手の所属歴を裏で集めている、その進み具合（5リーグの全チーム。SDカードがあるときだけ行う）
struct PlayerSync {
  int saved = 0;      // 今回の見直しで、保存済みと確かめられた人数
  int seen = 0;       // 今回の見直しで、名簿に載っていた人数
  int league = 0;     // いま見ているリーグ
  bool done = false;  // 5リーグを一巡したか
};
void playerSync(PlayerSync& out);
void touched();                 // 画面を操作したことを知らせる（操作中は、裏での更新を控える）
bool flipped();                 // 画面を180度回転させるか（本体を逆向きに置くとき）
void setFlipped(bool on);       // 保存する
int city();                     // 天気を表示する地域（pl::kCities の番号）
void setCity(int index);        // 保存し、天気を取り直す

// ---- Wi-Fiの設定 ----
struct WifiNet {
  std::string ssid;
  int rssi = 0;        // 電波の強さ（dBm。0に近いほど強い）
  bool secure = true;  // パスワードが必要か
};
enum class WifiPhase : uint8_t { Idle, Scanning, Connecting, Connected, Failed };
struct WifiInfo {
  WifiPhase phase = WifiPhase::Idle;
  std::string ssid;         // 保存してある接続先
  bool hasSaved = false;    // 接続先が保存されているか
  std::vector<WifiNet> nets;  // 直近のスキャン結果（電波の強い順）
  uint32_t scanSeq = 0;     // スキャンが終わるたびに増える
};
void wifiInfo(WifiInfo& out);
void wifiScan();                                                   // 周囲のネットワークを探す
void wifiConnect(const std::string& ssid, const std::string& pass);  // 接続を試し、成功したら本体に保存する

// ---- football-data.org のAPIキー ----
// 画面から入力したキーを本体に保存する。有料プランのキーに替える場合も、ここで入れ替えるだけでよい。
struct ApiKeyInfo {
  bool set = false;   // キーが設定されているか
  std::string tail;   // 確認用に、末尾の4文字だけ
};
void apiKeyInfo(ApiKeyInfo& out);
void setApiKey(const std::string& key);  // 保存して取り直す。空文字なら保存済みのキーを消す

// ---- ファームウェアの更新（Wi-Fi経由）----
// 置き場所の更新情報を見て、新しい版があればダウンロードして書き込み、再起動する。
// 書き込みは画面のボタンを押したときだけ行う（自動では確認まで）。
enum class UpdatePhase : uint8_t {
  Idle,           // まだ確認していない
  NotConfigured,  // 置き場所が設定されていない
  Checking,
  UpToDate,
  Available,      // 新しい版がある
  Downloading,
  Writing,        // 受信と照合が済み、本体に書き込んでいる（この間、画面を消す）
  Done,           // 書き込みが終わった（このあと再起動する）
  Failed,
};
struct UpdateInfo {
  UpdatePhase phase = UpdatePhase::Idle;
  std::string current;  // 今の版の名前
  std::string latest;   // 新しい版の名前（Available 以降）
  int percent = 0;      // ダウンロードの進み具合（Downloading のとき）
  std::string error;    // Failed のときの理由
};
void updateInfo(UpdateInfo& out);
void updateCheck();   // 新しい版があるかを確かめる
void updateStart();   // Available のとき、ダウンロードと書き込みを始める
void updateConfirmBoot();  // 起動後しばらく正常に動いたら呼ぶ。呼ばれないまま再起動すると、前の版に戻る

// ---- SDカード ----
// 入っていれば、エンブレムの画像を保存しておき、次の起動からネットに取りに行かずに済ませる。無くても動く。
struct SdInfo {
  bool present = false;  // カードを使えているか
  int logos = 0;         // 保存してあるエンブレムの数
};
void sdInfo(SdInfo& out);

// ---- 初期化 ----
// 本体に保存したもの（Wi-Fiの接続先とパスワード、APIキー、お気に入り、表示中のリーグ、選手のCSV）と、
// SDカードのこのアプリ用のフォルダ（エンブレム）を
// すべて消して再起動する。譲渡や廃棄の前に使う。元には戻せない。
void factoryReset();

#ifdef PL_DEBUG_SERIAL
void debugSd(::Print& out);
void debugSdWipe(::Print& out);  // 確認用: SDカードの中身をすべて消す（元に戻せない）  // 確認用: SDカードの中身の一覧をシリアルに送る
#endif

// チームのアイコン（元の大きさのPNG）。key は Team::logoKey()。まだ取得できていなければ false。
// 返したデータは電源を切るまで有効で、書き換えられない。
bool logo(const std::string& key, const uint8_t*& data, size_t& len);

}  // namespace store
