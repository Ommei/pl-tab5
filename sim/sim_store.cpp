// store.h のPC版。通信はせず、保存済みのデータを実機と同じ検証処理に通して画面に渡す。
// 主のデータ元 → 予備 の切り替えも、実機と同じ順番で再現する。
#include "sim_store.h"

#include <ArduinoJson.h>
#include <M5GFX.h>

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>

#include "pl_parse.h"
#include "store.h"

using pl::Src;
using pl::Status;

namespace {
AppData gData;
uint32_t gVersion = 1;
int gFav = 0;
bool gNoLogos = false, gEspnLogos = false;
std::string gRoot = ".", gScenario = "ok";
int gLeague = 0;
std::string gApiKey = "0123456789abcdef0123456789abcdef";
int gCity = pl::kDefaultCity;
// 更新の再現（時間の経過で状態を進める）
std::string gUpdMode = "new";
store::UpdatePhase gUpdPhase = store::UpdatePhase::Idle;
uint32_t gUpdT0 = 0;
// リーグごとのお気に入り（PC版の初期値）: アーセナル、レアル・マドリード、バイエルン、インテル、PSG
int gFavs[pl::kLeagueCount] = {57, 100086, 100132, 100110, 100160};

store::WifiPhase gWifiPhase = store::WifiPhase::Idle;
std::vector<store::WifiNet> gWifiNets;
std::string gWifiSsid, gWifiTrySsid, gWifiTryPass;
uint32_t gWifiSeq = 0, gWifiT0 = 0;
bool gWifiFailed = false;

std::string readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool load(const std::string& path, void (*filter)(JsonDocument&), JsonDocument& doc) {
  JsonDocument f;
  filter(f);
  const std::string text = readFile(path);
  return !text.empty() && !deserializeJson(doc, text, DeserializationOption::Filter(f),
                                           DeserializationOption::NestingLimit(20)) && !doc.overflowed();
}

template <class T>
void put(pl::Result<T>& r, Status st, T&& v, Src src, bool backup, int http = 200) {
  r = {};
  r.st = r.last = st;
  r.http = st == Status::Ok ? 200 : http;
  if (st == Status::Ok) {
    r.src = src;
    r.backup = backup;
    r.data = std::move(v);
    r.updated = static_cast<int64_t>(time(nullptr));
  }
}

std::string savedPath(const std::string& key) { return gRoot + "/sim/build/roster_" + key + ".csv"; }

// プレミアリーグ以外の4リーグ。チーム・順位表・ライブ・選手・スタッツはESPNの実データ、日程だけは架空の総当たり。
void loadOtherLeague(const std::string& sc, const std::string& fx) {
  static const char* const kCode[pl::kLeagueCount] = {"", "pd", "bl1", "sa", "fl1"};
  const std::string c = fx + kCode[gLeague] + "_";
  const std::string favEspn = std::to_string(gFavs[gLeague] - 100000);
  const int64_t now = static_cast<int64_t>(time(nullptr));
  JsonDocument doc;

  std::vector<pl::EspnTeam> espn;
  std::vector<pl::Team> teams;
  if (load(c + "teams.json", pl::filterEspnTeams, doc)) pl::parseEspnTeams(doc, espn);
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
  gData.espnMapped = static_cast<int>(teams.size());
  const std::vector<pl::Team> tcopy = teams;
  put(gData.teams, Status::Ok, std::move(teams), Src::Fd, false);

  pl::Standings st;
  Status s = Status::FormatError;
  if (load(c + "standings.json", pl::filterEspnStandings, doc)) s = pl::parseEspnStandings(doc, tcopy, st);
  put(gData.standings, s, std::move(st), Src::Fd, false);

  // 日程: 週1節の総当たり（2026-08-15 から）。過去の節には架空のスコアを入れる。
  std::vector<pl::Match> ms;
  const int n = static_cast<int>(tcopy.size());
  for (int r = 0; n >= 2 && r < 2 * (n - 1); ++r) {
    for (int i = 0; i < n / 2; ++i) {
      const int rr = r % (n - 1);
      int a = i == 0 ? n - 1 : (rr + i) % (n - 1), b = (rr + n - 1 - i) % (n - 1);
      if ((r >= n - 1) != ((rr + i) % 2 == 0)) std::swap(a, b);
      pl::Match m;
      m.id = 900000 + r * 100 + i;
      m.matchday.set(r + 1);
      m.utc.set(1786806000 + static_cast<int64_t>(r) * 7 * 86400 + (i % 2) * 86400 + (i % 3) * 7200);
      m.homeId = tcopy[a].id;
      m.awayId = tcopy[b].id;
      m.home.set(tcopy[a].shortName);
      m.away.set(tcopy[b].shortName);
      if (m.utc.v < now - 2 * 3600) {
        m.status.set("FINISHED");
        m.hs.set((a * 7 + r * 3 + i) % 4);
        m.as.set((b * 5 + r * 2 + i) % 3);
      } else {
        m.status.set("TIMED");
      }
      ms.push_back(m);
    }
  }
  std::sort(ms.begin(), ms.end(), [](const pl::Match& x, const pl::Match& y) { return x.utc.v < y.utc.v; });
  put(gData.matches, Status::Ok, std::move(ms), Src::Fd, false);

  std::vector<pl::Player> roster;
  s = Status::FormatError;
  if (load(c + "roster.json", pl::filterEspnRoster, doc)) s = pl::parseEspnRoster(doc, roster);
  if (s == Status::Ok) {
    std::vector<std::pair<std::string, std::string>> starts;
    if (load(c + "summary.json", pl::filterEspnLineup, doc)) pl::parseEspnLineup(doc, favEspn, starts);
    pl::applyDetailPos(roster, starts);
    pl::refreshAges(roster, pl::jstDayOf(now));
  }
  put(gData.roster, s, std::move(roster), Src::Espn, false);
  {
    pl::TeamSheet sheet;
    pl::HeadToHead h2h;
    Status a = Status::FormatError, b = Status::FormatError;
    if (load(c + "summary.json", pl::filterEspnSheet, doc)) a = pl::parseEspnSheet(doc, favEspn, sheet);
    if (load(c + "summary.json", pl::filterEspnH2H, doc)) b = pl::parseEspnH2H(doc, favEspn, h2h);
    put(gData.sheet, a, std::move(sheet), Src::Espn, false);
    put(gData.h2h, b, std::move(h2h), Src::Espn, false);
    pl::MatchReplay rp;
    Status r = Status::FormatError;
    if (load(c + "summary.json", pl::filterEspnRecap, doc)) r = pl::parseEspnReplay(doc, favEspn, rp);
    std::vector<pl::MatchReplay> rps;
    if (r == Status::Ok) rps.push_back(std::move(rp));
    put(gData.replays, r, std::move(rps), Src::Espn, false);
  }

  pl::MatchStats stats;
  s = Status::FormatError;
  if (load(c + "summary.json", pl::filterEspnSummary, doc)) s = pl::parseEspnSummary(doc, stats);
  put(gData.stats, s, std::move(stats), Src::Espn, false);

  std::vector<pl::LiveMatch> live;
  s = Status::FormatError;
  if (load(c + "scoreboard.json", pl::filterEspnScoreboard, doc)) {
    // 1試合目を試合中にして、ライブ表示を出す（そうしないと日付によって卓上カレンダーになる）
    doc["events"][0]["status"]["type"]["state"] = "in";
    doc["events"][0]["status"]["displayClock"] = "58'";
    doc["events"][0]["status"]["type"]["shortDetail"] = "58'";
    s = pl::parseEspnScoreboard(doc, live);
  }
  if (sc == "nomatch" || sc.rfind("desk", 0) == 0) live.clear();
  put(gData.live, s, std::move(live), Src::Espn, false);
}
}  // namespace

// scenario:
//   ok / live / partial / nofav / nomatch / goal … 主のデータ元が使える
//   fail     … ESPNが全滅し、予備も使えない（football-data.orgは正常）
//   allfail  … すべて使えない
//   backup   … 主のデータ元がすべて失敗し、予備（ESPN順位表、FPL、保存したCSV）で表示
//   loading  … 起動直後
//   desk / desk_nofav / desk_fail … 試合が無い日の卓上カレンダー（通常／お気に入り未設定／日程の取得失敗）
void simLoad(const std::string& sc, const std::string& root) {
  const std::string fx = root + "/test_host/fixtures/", sd = root + "/sim/data/";
  gData = AppData{};
  gRoot = root;
  gNoLogos = sc == "loading" || sc == "nowifi";
  gEspnLogos = sc == "backup";
  gScenario = sc;
  const bool desk = sc.rfind("desk", 0) == 0;
  gFav = (sc == "nofav" || sc == "desk_nofav") ? 0 : gFavs[gLeague];
  gData.league = gLeague;
  ++gVersion;
  gWifiPhase = store::WifiPhase::Idle;
  gWifiNets.clear();
  gWifiFailed = false;
  gWifiSsid = (sc == "loading" || sc == "nowifi") ? "" : "Buffalo-G-1A2B";
  if (sc == "loading" || sc == "nowifi") return;  // nowifi: 接続先が未設定の初回起動
  gData.wifi = true;
  gData.city = gCity;
  {
    // 天気: 保存してある応答を、今日から始まるように日付をずらして使う
    JsonDocument wdoc;
    pl::Weather w;
    Status ws = Status::FormatError;
    const bool wfail = sc == "fail" || sc == "allfail" || sc == "desk_fail";
    if (!wfail && load(fx + "weather.json", pl::filterWeather, wdoc)) ws = pl::parseWeather(wdoc, w);
    if (ws == Status::Ok) {
      const int64_t shift = pl::jstDayOf(static_cast<int64_t>(time(nullptr))) - w.days[0].day;
      for (pl::DayWeather& dw : w.days) dw.day += shift;
      if (sc == "desk") {  // 絵をひととおり確かめられるよう、日ごとの天気を入れ替える
        static const int kCodes[] = {2, 3, 61, 73, 95, 45, 0};
        for (size_t i = 0; i < w.days.size() && i < 7; ++i) w.days[i].code.set(kCodes[i]);
        w.code.set(2);
        w.night = false;
      }
    }
    // 日ごとの予報は気象庁（保存してある新潟の分を、今日から始まるように日付をずらして使う）
    Src wsrc = Src::Meteo;
    std::vector<pl::DayWeather> jdays;
    if (ws == Status::Ok && sc != "desk" && sc != "backup" && load(fx + "jma_forecast.json", pl::filterJmaForecast, wdoc) &&
        pl::parseJmaForecast(wdoc, 0, jdays) == Status::Ok) {
      const int64_t shift = pl::jstDayOf(static_cast<int64_t>(time(nullptr))) - jdays[0].day;
      for (pl::DayWeather& dw : jdays) dw.day += shift;
      pl::fillDayTemps(jdays, w.days);
      w.days = jdays;
      wsrc = Src::Jma;
    }
    put(gData.weather, ws, std::move(w), wsrc, wsrc == Src::Meteo && sc == "backup");
    // 選手の成績ランキング（PC版では、どのリーグでも保存してあるプレミアリーグの分を出す）
    pl::Leaders leaders;
    Status ls = Status::FormatError;
    if (!wfail && load(fx + "leaders.json", pl::filterEspnLeaders, wdoc)) ls = pl::parseEspnLeaders(wdoc, leaders);
    put(gData.leaders, ls, std::move(leaders), Src::Espn, false);
  }
  if (gLeague != 0) {
    loadOtherLeague(sc, fx);
    return;
  }

  const bool useBackup = sc == "backup";
  const bool fdFail = sc == "allfail" || useBackup;
  const bool espnFail = sc == "fail" || sc == "allfail" || useBackup;
  const bool partial = sc == "partial";
  const int64_t now = static_cast<int64_t>(time(nullptr));
  const int64_t today = pl::jstDayOf(now);
  JsonDocument doc;

  // チーム（PC版では常に両方読めたものとして対応づける）
  std::vector<pl::Team> teams;
  std::vector<pl::EspnTeam> espn;
  if (load(fx + "teams.json", pl::filterEspnTeams, doc)) pl::parseEspnTeams(doc, espn);
  if (load(fx + "fd_teams.json", pl::filterFdTeams, doc)) pl::parseFdTeams(doc, teams);
  gData.espnMapped = pl::mapEspnIds(teams, espn);
  const std::vector<pl::Team> tcopy = teams;
  put(gData.teams, Status::Ok, std::move(teams), Src::Fd, false);

  std::vector<pl::FplTeam> fpl;
  if (useBackup && load(fx + "fpl_bootstrap.json", pl::filterFplBootstrap, doc)) pl::parseFplTeams(doc, tcopy, fpl);

  // 順位表: football-data.org → ESPN
  pl::Standings st;
  Status s = fdFail ? Status::HttpError : Status::FormatError;
  if (!fdFail && load(sd + "fd_standings.json", pl::filterFdStandings, doc)) {
    if (partial) {
      doc["standings"][0]["table"][3]["team"].remove("shortName");
      doc["standings"][0]["table"][3]["team"].remove("name");
      doc["standings"][0]["table"][5].remove("points");
      doc["standings"][0]["table"][7]["goalDifference"] = "abc";
    }
    s = pl::parseFdStandings(doc, st);
    put(gData.standings, s, std::move(st), Src::Fd, false, 403);
  } else if (useBackup && load(fx + "standings.json", pl::filterEspnStandings, doc) &&
             pl::parseEspnStandings(doc, tcopy, st) == Status::Ok) {
    put(gData.standings, Status::Ok, std::move(st), Src::Espn, true);
  } else {
    put(gData.standings, s, std::move(st), Src::None, false, 403);
  }

  // 日程: football-data.org → FPL
  std::vector<pl::Match> ms;
  s = fdFail ? Status::HttpError : Status::FormatError;
  if (sc == "desk_fail") s = Status::NetworkError;
  if (!fdFail && sc != "desk_fail" && load(sd + "fd_matches.json", pl::filterFdMatches, doc)) {
    s = pl::parseFdMatches(doc, ms);
    put(gData.matches, s, std::move(ms), Src::Fd, false, 403);
  } else if (useBackup && load(fx + "fpl_fixtures.json", pl::filterFplFixtures, doc) &&
             pl::parseFplFixtures(doc, fpl, tcopy, ms) == Status::Ok) {
    put(gData.matches, Status::Ok, std::move(ms), Src::Fpl, true);
  } else {
    put(gData.matches, s, std::move(ms), Src::None, false, 403);
  }

  // 選手: ESPN → 保存したCSV → FPL
  std::vector<pl::Player> roster;
  s = Status::FormatError;
  if (!espnFail && load(fx + "roster.json", pl::filterEspnRoster, doc)) {
    if (partial) {
      doc["athletes"][1].remove("displayName");
      doc["athletes"][2]["age"] = 999;
      doc["athletes"][2].remove("dateOfBirth");
      doc["athletes"][3].remove("jersey");
      doc["athletes"][4].remove("citizenship");
      doc["athletes"][5].remove("position");
    }
    s = pl::parseEspnRoster(doc, roster);
  }
  if (s == Status::Ok) {
    std::vector<std::pair<std::string, std::string>> starts;
    if (load(fx + "summary.json", pl::filterEspnLineup, doc)) pl::parseEspnLineup(doc, "359", starts);
    pl::applyDetailPos(roster, starts);
    if (!partial) {
      // 実機と同じく、保存済みの内容と統合してCSVに保存する
      std::vector<pl::Player> saved;
      int64_t day;
      if (pl::rosterFromCsv(readFile(savedPath("359")), "359", saved, day) == Status::Ok) pl::mergeRoster(roster, saved);
      pl::refreshAges(roster, today);
      std::ofstream(savedPath("359"), std::ios::binary) << pl::rosterToCsv(roster, "359", today);
    }
    put(gData.roster, Status::Ok, std::move(roster), Src::Espn, false);
  } else {
    int64_t day;
    if (useBackup && pl::rosterFromCsv(readFile(savedPath("359")), "359", roster, day) == Status::Ok) {
      pl::refreshAges(roster, today);
      put(gData.roster, Status::Ok, std::move(roster), Src::Saved, true);
    } else if (sc == "fplroster" && load(fx + "fpl_bootstrap.json", pl::filterFplBootstrap, doc) &&
               pl::parseFplTeams(doc, tcopy, fpl) == Status::Ok && pl::parseFplRoster(doc, 1, today, roster) == Status::Ok) {
      put(gData.roster, Status::Ok, std::move(roster), Src::Fpl, true);
    } else {
      put(gData.roster, s, std::move(roster), Src::None, false);
    }
  }

  // チームの画面: 直近の先発と、次の相手との過去の対戦
  {
    pl::TeamSheet sheet;
    pl::HeadToHead h2h;
    Status a = Status::FormatError, b = Status::FormatError;
    if (!espnFail && load(fx + "summary.json", pl::filterEspnSheet, doc)) a = pl::parseEspnSheet(doc, "359", sheet);
    if (!espnFail && load(fx + "summary.json", pl::filterEspnH2H, doc)) b = pl::parseEspnH2H(doc, "359", h2h);
    put(gData.sheet, a, std::move(sheet), Src::Espn, false);
    put(gData.h2h, b, std::move(h2h), Src::Espn, false);
    pl::MatchReplay rp;
    Status r = Status::FormatError;
    // 環境変数 PL_SIM_REPLAY（ファイル）と PL_SIM_REPLAY_TEAM（チームのID）で、別の試合に差し替えられる（見た目の確認用）
    const char* altR = getenv("PL_SIM_REPLAY");
    const char* altT = getenv("PL_SIM_REPLAY_TEAM");
    const bool alt = altR && *altR && altT && *altT;
    if (!espnFail && load(alt ? std::string(altR) : fx + "summary.json", pl::filterEspnRecap, doc)) r = pl::parseEspnReplay(doc, alt ? altT : "359", rp);
    if (alt) rp.teamEspnId = "359";  // 画面側は、お気に入りチームの試合として扱う
    // PC版では同じ試合を、日付だけ変えて3試合ぶん並べる（選ぶ部分の見た目の確認用）
    std::vector<pl::MatchReplay> rps;
    for (int i = 0; r == Status::Ok && i < 3; ++i) {
      rps.push_back(rp);
      if (rps.back().utc.ok) rps.back().utc.v -= i * 7 * 86400;
      // いちばん新しい試合には、試合中の記録がある想定にする（3分おき。支配率とパスが再生位置で変わる）
      if (i == 0)
        for (int t = 180; t <= 5700; t += 180) {
          pl::StatSnap sn;
          sn.t = t;
          sn.possH = 300 + (t / 180) % 7 * 10;
          sn.possA = 1000 - sn.possH;
          sn.passH = t / 19;
          sn.passA = t / 10;
          sn.accH = sn.passH * 78 / 100;
          sn.accA = sn.passA * 86 / 100;
          rps.back().snaps.push_back(sn);
        }
    }
    put(gData.replays, r, std::move(rps), Src::Espn, false);
  }

  // スタッツ: ESPN → FPL
  pl::MatchStats stats;
  s = Status::FormatError;
  if (!espnFail && load(fx + "summary.json", pl::filterEspnSummary, doc)) {
    if (partial) {
      for (JsonObject b : doc["boxscore"]["teams"].as<JsonArray>())
        for (JsonObject x : b["statistics"].as<JsonArray>()) {
          const std::string n = x["name"] | "";
          if (n == "possessionPct" || n == "totalPasses") x.remove("displayValue");
          if (n == "saves") x["displayValue"] = "N/A";
        }
      doc["header"]["competitions"][0]["competitors"][0]["score"] = nullptr;
      doc["header"]["competitions"][0].remove("date");
    }
    s = pl::parseEspnSummary(doc, stats);
    put(gData.stats, s, std::move(stats), Src::Espn, false);
  } else if (useBackup && load(fx + "fpl_fixtures.json", pl::filterFplFixtures, doc) &&
             pl::parseFplLastMatch(doc, fpl, tcopy, 57, stats) == Status::Ok) {
    put(gData.stats, Status::Ok, std::move(stats), Src::Fpl, true);
  } else {
    put(gData.stats, s, std::move(stats), Src::None, false);
  }

  // ライブ: ESPN → 日程データから組み立て
  std::vector<pl::LiveMatch> live;
  s = Status::FormatError;
  if (!espnFail && load(fx + "scoreboard.json", pl::filterEspnScoreboard, doc)) {
    JsonArray ev = doc["events"].as<JsonArray>();
    if (sc == "live" || partial) {
      // 3試合目（クリスタル・パレス対アーセナル）を試合中にする
      ev[2]["status"]["type"]["state"] = "in";
      ev[2]["status"]["displayClock"] = "74'";
      ev[2]["status"]["type"]["shortDetail"] = "74'";
      ev[1]["status"]["type"]["state"] = "pre";
    }
    if (partial) {
      ev[2]["competitions"][0]["competitors"][0]["score"] = nullptr;
      ev[0]["competitions"][0]["competitors"][1]["team"].remove("displayName");
      ev[0]["competitions"][0]["competitors"][1]["team"].remove("shortDisplayName");
      ev[0]["competitions"][0]["competitors"][1]["team"].remove("abbreviation");
      ev[0]["status"]["type"].remove("state");
    }
    s = pl::parseEspnScoreboard(doc, live);
    if (sc == "live" && live.size() > 2 && gData.matches.ok()) {
      // 日程の画面で試合中の表示を確かめるため、試合中の1試合を、日程にあるお気に入りチームの次の試合に重ねる
      auto key = [&](int id) {
        for (const pl::Team& t : gData.teams.data)
          if (t.id == id) return t.logoKey();
        return std::string();
      };
      for (const pl::Match& m : gData.matches.data) {
        if ((m.homeId != gFav && m.awayId != gFav) || !m.status.ok || m.status.v == "FINISHED") continue;
        live[2].homeEspnId = key(m.homeId);
        live[2].awayEspnId = key(m.awayId);
        live[2].utc = m.utc;
        break;
      }
    }
    if (sc == "nomatch" || desk) live.clear();
    put(gData.live, s, std::move(live), Src::Espn, false);
  } else if (useBackup && gData.matches.ok()) {
    // 保存データの時点（日本時間 12/28 05:00、試合の直後）を「今」として組み立てる
    pl::liveFromMatches(gData.matches.data, tcopy, 1798398000 + 3600, live);
    put(gData.live, Status::Ok, std::move(live), Src::Schedule, true);
  } else {
    put(gData.live, s, std::move(live), Src::None, false);
  }
}

namespace store {
void begin() {}
uint32_t version() { return gVersion; }
void snapshot(AppData& out) { out = gData; }
int league() { return gLeague; }
void setLeague(int index) {
  if (index < 0 || index >= pl::kLeagueCount || index == gLeague) return;
  gLeague = index;
  simLoad(gScenario, gRoot);
}
int favorite() { return gFav; }
void setFavorite(int id) {
  gFav = id;
  if (id) gFavs[gLeague] = id;
  ++gVersion;
}
// アイコン: football-data.org の画像を使い、小さすぎる（120px未満）か無ければESPNの画像を使う
bool logo(const std::string& key, const uint8_t*& data, size_t& len) {
  static std::map<std::string, std::vector<uint8_t>> cache;
  if (key.empty() || gNoLogos) return false;
  const std::string ck = key + (gEspnLogos ? "e" : "f");
  auto it = cache.find(ck);
  if (it == cache.end()) {
    std::string s;
    if (!gEspnLogos) {
      for (const pl::Team& t : gData.teams.data)
        if (t.logoKey() == key) s = readFile(gRoot + "/sim/data/logos/fd_" + std::to_string(t.id) + ".png");
      if (s.size() > 24 && (static_cast<unsigned char>(s[18]) << 8 | static_cast<unsigned char>(s[19])) < 120) s.clear();
    }
    if (s.empty()) s = readFile(gRoot + "/sim/data/logos/espn_" + key + ".png");
    it = cache.emplace(ck, std::vector<uint8_t>(s.begin(), s.end())).first;
  }
  if (it->second.empty()) return false;
  data = it->second.data();
  len = it->second.size();
  return true;
}
// Wi-Fi（PC版は見た目と操作の確認用。パスワードが8文字以上なら接続成功とする）
void wifiInfo(WifiInfo& out) {
  const uint32_t now = lgfx::millis();
  if (gWifiPhase == WifiPhase::Scanning && now - gWifiT0 > 1200) {
    gWifiNets = {{"Buffalo-G-1A2B", -48, true}, {"aterm-7c9d2e-g", -57, true}, {"自宅のWi-Fi", -61, true},
                 {"TP-Link_5F30", -66, true},   {"elecom-guest", -70, false},  {"HUAWEI-B618-33A1", -74, true},
                 {"SoftBank-0001", -79, true},  {"rakuten-wifi-88", -82, true}, {"docomo-open", -85, false},
                 {"IODATA-a1b2c3-2G", -88, true}};
    gWifiSeq++;
    gWifiPhase = gData.wifi ? WifiPhase::Connected : WifiPhase::Idle;
    ++gVersion;
  }
  if (gWifiPhase == WifiPhase::Connecting && now - gWifiT0 > 1500) {
    // PC版の約束事: パスワードに x が入っていたら失敗、それ以外で8文字以上（またはパスワードなし）なら成功
    const bool ok = gWifiTryPass.find('x') == std::string::npos && (gWifiTryPass.size() >= 8 || gWifiTryPass.empty());
    if (ok) {
      gWifiSsid = gWifiTrySsid;
      gData.wifi = true;
    }
    gWifiPhase = ok ? WifiPhase::Connected : (gData.wifi ? WifiPhase::Connected : WifiPhase::Failed);
    gWifiFailed = !ok;
    ++gVersion;
  }
  out.phase = gWifiPhase == WifiPhase::Connected && gWifiFailed ? WifiPhase::Failed : gWifiPhase;
  if (out.phase == WifiPhase::Idle && gData.wifi) out.phase = WifiPhase::Connected;
  out.ssid = gWifiSsid;
  out.hasSaved = !gWifiSsid.empty();
  out.nets = gWifiNets;
  out.scanSeq = gWifiSeq;
}
void wifiScan() {
  gWifiPhase = WifiPhase::Scanning;
  gWifiT0 = lgfx::millis();
  ++gVersion;
}
void wifiConnect(const std::string& ssid, const std::string& pass) {
  gWifiTrySsid = ssid;
  gWifiTryPass = pass;
  gWifiFailed = false;
  gWifiPhase = WifiPhase::Connecting;
  gWifiT0 = lgfx::millis();
  ++gVersion;
}
void apiKeyInfo(ApiKeyInfo& out) {
  out.set = !gApiKey.empty();
  out.tail = gApiKey.size() >= 8 ? gApiKey.substr(gApiKey.size() - 4) : std::string();
}
void setApiKey(const std::string& key) {
  gApiKey = key;
  ++gVersion;
}
// PC版は再起動できないので、保存した内容を消すところまでを再現する（画面は「初期化しています」のまま）
void factoryReset() {
  gApiKey.clear();
  gLeague = 0;
  for (int& f : gFavs) f = 0;
  simLoad("nowifi", gRoot);
}
// PC版は書き込みも再起動もできないので、画面の流れだけを時間の経過で再現する
void updateInfo(UpdateInfo& out) {
  const uint32_t el = lgfx::millis() - gUpdT0;
  if (gUpdPhase == UpdatePhase::Checking && el > 600) {
    gUpdPhase = gUpdMode == "new" ? UpdatePhase::Available : gUpdMode == "latest" ? UpdatePhase::UpToDate : UpdatePhase::Failed;
    ++gVersion;
  } else if (gUpdPhase == UpdatePhase::Downloading && el > 4000) {
    gUpdPhase = UpdatePhase::Done;
    gUpdT0 = lgfx::millis();
    ++gVersion;
  } else if (gUpdPhase == UpdatePhase::Done && el > 2500) {
    gUpdMode = "latest";  // 再起動した後の状態
    gUpdPhase = UpdatePhase::UpToDate;
    ++gVersion;
  }
  out = UpdateInfo{};
  out.phase = gUpdPhase;
  out.current = gUpdMode == "latest" && gUpdPhase == UpdatePhase::UpToDate ? "1.1.0" : "1.0.0";
  out.latest = "1.1.0";
  out.percent = gUpdPhase == UpdatePhase::Downloading ? static_cast<int>((lgfx::millis() - gUpdT0) / 40) : 0;
  if (gUpdPhase == UpdatePhase::Failed) out.error = "更新情報が見つからない（HTTP 404）";
}
void updateCheck() {
  if (gUpdPhase == UpdatePhase::Checking || gUpdPhase == UpdatePhase::Downloading || gUpdPhase == UpdatePhase::Done) return;
  gUpdPhase = gUpdMode == "notset" ? UpdatePhase::NotConfigured : UpdatePhase::Checking;
  gUpdT0 = lgfx::millis();
  ++gVersion;
}
void updateStart() {
  if (gUpdPhase != UpdatePhase::Available) return;
  gUpdPhase = UpdatePhase::Downloading;
  gUpdT0 = lgfx::millis();
  ++gVersion;
}
void updateConfirmBoot() {}
void touched() {}
bool gSimFlip = false;
bool flipped() { return gSimFlip; }
void setFlipped(bool on) {
  gSimFlip = on;  // PC版では向きは変えず、設定画面の表示だけ変わる
  ++gVersion;
}
// PC版では、保存してある1試合分のスタッツをどの試合にも出す
void openMatch(const MatchRef& ref) {
  gData.detailKey = ref.key;
  JsonDocument doc;
  pl::MatchStats st;
  Status s = Status::FormatError;
  const bool fail = gScenario == "fail" || gScenario == "allfail";
  // 環境変数 PL_SIM_SUMMARY で、別の試合のファイルに差し替えられる（得点者が多い試合の見た目の確認用）
  const char* alt = getenv("PL_SIM_SUMMARY");
  const std::string path = alt && *alt ? std::string(alt) : gRoot + "/test_host/fixtures/summary.json";
  if (!fail && load(path, pl::filterEspnSummary, doc)) s = pl::parseEspnSummary(doc, st);
  put(gData.detail, s, std::move(st), Src::Espn, false);
  ++gVersion;
}
// PC版では、お気に入りチームのリプレイを、どのチームにもそのまま出す
void openReplayTeam(const std::string& espnId) {
  gData.otherReplayTeam = espnId;
  gData.otherReplays = espnId.empty() ? pl::Result<std::vector<pl::MatchReplay>>{} : gData.replays;
  for (pl::MatchReplay& r : gData.otherReplays.data) r.teamEspnId = espnId;
  ++gVersion;
}
// PC版では、保存してある1人分の所属歴をどの選手にも出す
void openPlayer(const std::string& playerId) {
  gData.bioId = playerId;
  JsonDocument doc;
  pl::PlayerBio bio;
  Status s = Status::FormatError;
  const bool fail = gScenario == "fail" || gScenario == "allfail";
  if (!fail && load(gRoot + "/test_host/fixtures/bio.json", pl::filterEspnBio, doc)) s = pl::parseEspnBio(doc, bio);
  put(gData.bio, s, std::move(bio), Src::Espn, false);
  ++gVersion;
}
void playerSync(PlayerSync& out) {
  out.saved = 1240;
  out.seen = 1310;
  out.league = 2;
  out.done = false;
}
void sdInfo(SdInfo& out) {
  out.present = true;
  out.logos = 116;
}
int city() { return gCity; }
void setCity(int index) {
  if (index < 0 || index >= pl::kCityCount) return;
  gCity = index;
  simLoad(gScenario, gRoot);
}
}  // namespace store

void simSetUpdate(const std::string& mode) {
  gUpdMode = mode;
  gUpdPhase = store::UpdatePhase::Idle;
  ++gVersion;
}
