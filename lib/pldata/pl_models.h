// データの入れ物。Arduinoに依存しないので、PC上でもテストできる。
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace pl {

// 接続先の証明書を検証できなかったときに、HTTPの応答コードの代わりに入れる値。
constexpr int kHttpCertError = -9984;


// 1回の取得の結果。Ok以外のとき、画面は枠を残して「データ取得失敗」を表示する。
enum class Status : uint8_t {
  NotLoaded,     // まだ取得していない
  Ok,
  NetworkError,  // Wi-Fi未接続、接続失敗、タイムアウト
  HttpError,     // 200以外の応答
  FormatError,   // JSONが壊れている、または想定した構造と違う
};

// 値1つ分。項目が欠けている、型が違う、範囲外のときは ok=false のままになる。
template <class T>
struct Opt {
  bool ok = false;
  T v{};
  void set(const T& x) {
    v = x;
    ok = true;
  }
};
using OStr = Opt<std::string>;
using OInt = Opt<int>;
using OTime = Opt<int64_t>;  // UTCのエポック秒

// データの出どころ。設定画面と、予備データを表示中の注記に使う。
enum class Src : uint8_t { None, Fd, Espn, Fpl, Schedule, Saved, Meteo, Jma };

template <class T>
struct Result {
  Src src = Src::None;              // 画面に出しているデータの出どころ
  bool backup = false;              // 予備のデータ元から取ったものか
  Status st = Status::NotLoaded;    // 画面に出すデータの状態
  Status last = Status::NotLoaded;  // 直近の取得の結果（通信エラーで前回の値を残している場合、stと異なる）
  int http = 0;          // HTTPの応答コード（取得できた場合）
  int64_t updated = 0;   // 最後に成功した時刻（エポック秒、時刻未同期なら0）
  T data{};
  bool ok() const { return st == Status::Ok; }
};

// ---- 対応するリーグ ----
struct League {
  const char* fd;         // football-data.org の大会コード
  const char* espn;       // ESPNの大会コード
  const char* name;       // 画面に出す名前
  const char* shortName;  // 上部に出す短い名前
  int teams;              // チーム数
  // 順位表の色分け（標準的な出場枠。カップ戦の結果などで年によって変わる）
  int clTo;       // この順位までチャンピオンズリーグ圏
  int elPos;      // ヨーロッパリーグ圏の順位
  int eclPos;     // カンファレンスリーグ圏の順位（無ければ0）
  int playoffPos; // 入れ替え戦に回る順位（無ければ0）
  int relFrom;    // この順位から下が降格圏
  bool fpl;       // FPL（予備のデータ元）が使えるか
};
constexpr int kLeagueCount = 5;
extern const League kLeagues[kLeagueCount];

// ---- football-data.org ----
struct Team {
  int id = 0;  // football-data.org のチームID
  std::string name, shortName, tla;
  std::string espnId;   // ESPN側のID。対応が見つからなければ空
  std::string espnAbbr; // ESPN側の略称
  std::string crest;    // アイコンのURL（football-data.org）
  // アイコンの保管に使う名前
  std::string logoKey() const { return espnId.empty() ? "fd" + std::to_string(id) : espnId; }
};

struct StandingRow {
  int teamId = 0;
  OStr team;
  OInt pos, played, won, draw, lost, gf, ga, gd, pts;
};
struct Standings {
  OInt matchday;
  std::vector<StandingRow> rows;
};

struct Match {
  int id = 0;
  OInt matchday;
  OTime utc;
  OStr status;  // SCHEDULED, TIMED, IN_PLAY, PAUSED, FINISHED, POSTPONED など
  int homeId = 0, awayId = 0;
  OStr home, away;
  OInt hs, as;
};

// ---- ESPN ----
struct EspnTeam {
  std::string id, name, shortName, abbr;
};

// ---- Fantasy Premier League（予備）----
struct FplTeam {
  int id = 0;
  std::string name, shortName;
  int teamId = 0;  // 対応する Team::id。見つからなければ0
};

struct Player {
  std::string id;  // ESPNの選手ID（ポジションの集計との突き合わせに使う）
  OStr name, jersey, pos, nation;
  OStr birth;  // 生年月日（YYYY-MM-DD）。年齢はここから計算する
  OInt age;
  // ここから下は選手の詳細の画面で使う（ESPNの名簿に入っているもの。本体のCSVには保存しない）
  OInt heightCm, weightKg;
  OInt apps, subIns, goals, assists, shots, shotsOn, yellow, red, saves, conceded;  // 今季のリーグ戦の成績
};

// 選手がこれまでに所属したチーム（ESPN）。新しい順
struct Stint {
  std::string team;     // チーム名（英語）
  std::string seasons;  // 在籍した時期。例: "2020〜現在"、"2016〜2017, 2018〜2020"
  bool national = false;  // 代表チームか
  bool current = false;   // いまも在籍しているか
};
struct PlayerBio {
  std::vector<Stint> history;
};
constexpr size_t kMaxStints = 24;

// ---- チームの画面 ----
// 直近の試合の先発と並び（ESPN）
struct SheetPlayer {
  std::string id;   // ESPNの選手ID（名簿と突き合わせて、詳細を開くのに使う）
  OStr name;        // 姓（無ければ短い表記）
  std::string full; // フルネーム（試合の出来事の記録と突き合わせるのに使う）
  OStr jersey;
  std::string pos;  // ESPNのポジション表記（G, CD-L, LM など）
  int row = 0;      // 0=GK、1から前へ
  int col = 0;      // その列の左から何番目か
};
struct TeamSheet {
  std::string teamEspnId;  // どのチームのものか
  OStr formation;          // 例: 4-2-3-1
  OTime utc;               // その試合の開始時刻
  OStr opp;                // 相手の略称
  std::vector<int> rows;   // 列ごとの人数（rows[0] はGKの1）。並びが作れなかったときは空
  std::vector<SheetPlayer> players;  // 先発（ふつう11人）
  std::vector<SheetPlayer> bench;    // 控え（交代で入った選手の背番号を出すのに使う。row と col は使わない）
};

// 次の対戦相手との過去の対戦（ESPN。大会を問わず直近5試合ほど）
struct H2HGame {
  OTime utc;
  std::string homeEspnId, awayEspnId;
  OStr home, away;  // 略称
  OInt hs, as;
  int winner = 0;   // 勝ったチーム: 1=ホーム、2=アウェー、0=引き分けか不明（同点でもPK戦の勝者が入る）
};
struct HeadToHead {
  std::string teamEspnId;  // どのチームから見たものか
  std::string oppEspnId;
  OStr opp;                // 相手の名前
  OTime nextUtc;           // 次の対戦の開始時刻
  bool nextHome = false;   // 次の対戦がホームか
  std::vector<H2HGame> games;  // 新しい順
  int won = 0, drawn = 0, lost = 0;  // games を teamEspnId から見て数えたもの
};
constexpr size_t kMaxH2H = 8;

// 節ごとの順位（日程の結果から計算する）
struct RankTrend {
  int rounds = 0;  // 何節まで数えたか
  std::vector<int> teamIds;
  std::vector<std::vector<uint8_t>> pos;  // pos[チーム][節-1] = 順位（1始まり）
  const std::vector<uint8_t>* of(int teamId) const {
    for (size_t i = 0; i < teamIds.size(); ++i)
      if (teamIds[i] == teamId) return &pos[i];
    return nullptr;
  }
};

// ---- 試合のリプレイ ----（ESPNの実況の記録。位置は、その出来事を起こしたチームが X=1000 のゴールへ攻める向き）
enum class PlayKind : uint8_t { Goal, ShotOn, ShotOff, ShotBlocked, Woodwork, Corner, Foul, Offside, Yellow, Red, Sub };
struct Play {
  PlayKind kind = PlayKind::Foul;
  uint8_t side = 0;      // 0=ホーム、1=アウェー（得点は、点が入った側）
  int t = 0;             // 再生用の時刻（秒）。前後半の追加時間も含めて、前から順に増える
  std::string clock;     // 画面に出す時刻（例: 71'、90'+4'）
  bool hasPos = false;   // 始点があるか
  bool hasEnd = false;   // 終点があるか（シュートと得点）
  int x = 0, y = 0;      // 始点（0〜1000。y は大きいほど、攻める側から見て左）
  int x2 = 0, y2 = 0;    // 終点
  int goalY = -1;        // ゴールラインを横切った左右の位置（0〜1000。450〜550 がゴールの枠内）。無ければ -1
  int height = 1;        // 説明文から読んだ高さ: 0=低い、1=中くらいか不明、2=高い
  bool header = false, penalty = false, ownGoal = false, freeKick = false;
  std::string who;       // 主な選手（得点者、シュートした選手、ファウルした選手、交代で入る選手）
  bool corner = false;   // コーナーキックからのシュート（説明文から）
  std::string who2;      // シュートと得点ならアシスト（コーナーキックならキッカー）、交代なら下がる選手
};
// スタッツ画面に出す項目。順番と数は固定で、値が取れなくても行は残す。
struct StatDef {
  const char* key;    // ESPNの項目名
  const char* label;  // 画面の見出し
  const char* unit;   // 値の後ろに付ける単位
};
constexpr int kStatCount = 11;
extern const StatDef kStatDefs[kStatCount];

// 試合中に本体が記録した、その時点のスタッツ（支配率とパス。データ元には途中経過が無いので、自分で取っておく）
struct StatSnap {
  int t = 0;                  // 試合内の秒（リプレイの再生位置と同じ目盛り）
  int possH = 0, possA = 0;   // 支配率（10倍）
  int passH = 0, passA = 0;   // パス
  int accH = 0, accA = 0;     // 成功したパス
};
constexpr size_t kMaxSnaps = 64;

struct MatchReplay {
  std::string teamEspnId;  // どのチームの直近の試合として取ったか
  std::string homeEspnId, awayEspnId;
  OStr home, away;   // 略称
  OInt hs, as;
  OTime utc;
  int total = 0;     // 再生の長さ（秒）
  int half = 0;      // 前半が終わる時刻（秒）
  std::vector<Play> plays;  // 時刻順
  TeamSheet sheets[2];      // 両チームの先発と並び（0=ホーム、1=アウェー）。読めなかった側は空
  OStr homeStat[kStatCount], awayStat[kStatCount];  // 試合全体のスタッツ（支配率、パスなど）。取れなかった項目は ok=false
  std::vector<StatSnap> snaps;  // 試合中の記録（時刻順）。本体が動いていなかった試合では空
};
constexpr size_t kMaxReplays = 3;  // リプレイで選べる試合の数（新しい順）
constexpr size_t kMaxPlays = 220;

// チームの得点力と守備力
struct TeamGauge {
  bool ok = false;
  int gfX10 = 0, gaX10 = 0;  // 1試合あたりの得点と失点（10倍）
  // 棒の長さ（0〜100）。リーグでいちばん多いチームの値を100として、得点はその割合、失点は少ないほど長い
  int attack = 0, defense = 0;
};

struct Event {
  OStr clock, type, who;
  int side = -1;  // 0=ホーム, 1=アウェー, -1=不明
};

struct MatchStats {
  OTime utc;
  std::string homeEspnId, awayEspnId;
  OStr home, away;
  OInt hs, as;
  OStr homeStat[kStatCount], awayStat[kStatCount];
  std::vector<Event> events;  // 得点と退場
};

struct LiveMatch {
  std::string id;
  OTime utc;
  OStr state;   // pre, in, post
  OStr clock;   // 例: 67'
  OStr detail;  // 例: FT, HT
  std::string homeEspnId, awayEspnId;  // アイコンの名前を兼ねる（Team::logoKey と同じ値）
  OStr home, away;
  OStr homeAbbr, awayAbbr;  // 3文字の略称（例: ARS）
  OInt hs, as;
  std::vector<Event> events;
};

// ---- 選手の成績ランキング ----（ESPN）
struct Leader {
  OStr name;
  std::string teamEspnId;  // アイコンの名前を兼ねる
  OStr teamAbbr;           // 3文字の略称
  OInt value;              // その一覧の数字（得点の一覧なら得点）
  OInt played, goals, assists;
};
struct Leaders {
  std::vector<Leader> goals;    // 得点の多い順
  std::vector<Leader> assists;  // アシストの多い順
};
constexpr size_t kMaxLeaders = 50;

// ---- 天気 ----（Open-Meteo。外の天気・気温・湿度）
enum class Sky : uint8_t { Unknown, Clear, Partly, Cloudy, Fog, Rain, Snow, Thunder };
struct DayWeather {
  int64_t day = 0;  // 日本時間の通算日（jstDayIndex と同じ数え方）
  OInt code;        // 天気コード（WMO）
  OInt tmaxX10;     // 最高気温（0.1℃単位）
  OInt tminX10;     // 最低気温（0.1℃単位）
  OInt pop;         // 降水確率（%）
};
struct Weather {
  OInt code;       // 今の天気コード（WMO）
  OInt tempX10;    // 今の気温（0.1℃単位）
  OInt humidity;   // 今の湿度（%）
  bool night = false;
  std::vector<DayWeather> days;  // 今日から最大8日分
};
// 天気を選べる地域（都道府県庁のある都市）
struct City {
  const char* name;
  float lat, lon;
  const char* jma;  // 気象庁の予報の区分（府県予報区）の番号
  int area;         // その中で、この都市が入る地域の順番（0始まり）
};
constexpr int kCityCount = 47;
constexpr int kDefaultCity = 12;  // 東京
extern const City kCities[kCityCount];

// ---- ファームウェアの更新 ----
// 更新情報（置き場所にあるJSON）の中身。
struct UpdateManifest {
  int version = 0;       // 版の通し番号。本体の番号より大きければ更新する
  std::string name;      // 画面に出す版の名前（例: 1.1.0）
  std::string url;       // ファームウェア本体の置き場所（https のみ）
  uint32_t size = 0;     // ファームウェアの大きさ（バイト）
  uint8_t sha256[32] = {};  // ファームウェアのSHA-256
  uint8_t sig[64] = {};  // 署名（ECDSA P-256 の r と s を32バイトずつ並べたもの）
};
// 署名の対象になる文字列。置き場所（url）は含めない: 中身はSHA-256で縛られるので、置き場所は移せる
std::string updateSigMessage(const UpdateManifest& m);
constexpr uint32_t kFwMinSize = 256 * 1024;    // これより小さいものは壊れているとみなす
constexpr uint32_t kFwMaxSize = 0x640000;      // 書き込み先の領域の大きさ

}  // namespace pl
