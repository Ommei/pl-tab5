// PC上で動かすテスト。実機と同じ手順（フィルター付きで読み込み → 検証しながら解釈）を通す。
//   1. 保存してある実データが正しく読めること
//   2. 壊れたデータを渡しても落ちず、失敗として扱われること
#include <cstdio>
#include <fstream>
#include <functional>
#include <random>
#include <sstream>
#include <string>

#include "pl_parse.h"

using namespace pl;

static int gFail = 0, gCheck = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    ++gCheck;                                                       \
    if (!(c)) {                                                     \
      ++gFail;                                                      \
      std::printf("  NG %s:%d  %s\n", __FILE__, __LINE__, #c);      \
    }                                                               \
  } while (0)

static std::string gDir = "fixtures/";

static std::string readFile(const std::string& name) {
  std::ifstream in(gDir + name, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// 実機の取得処理と同じ判定: 読み込みに失敗したら FormatError。
static Status load(const std::string& text, void (*filter)(JsonDocument&), JsonDocument& doc) {
  JsonDocument f;
  filter(f);
  DeserializationError e = deserializeJson(doc, text, DeserializationOption::Filter(f),
                                           DeserializationOption::NestingLimit(20));
  if (e || doc.overflowed()) return Status::FormatError;
  return Status::Ok;
}

// ---- 実データ ----
static void testRealEspn() {
  std::printf("[ESPN 実データ]\n");
  JsonDocument d;

  std::vector<EspnTeam> teams;
  CHECK(load(readFile("teams.json"), filterEspnTeams, d) == Status::Ok);
  CHECK(parseEspnTeams(d, teams) == Status::Ok);
  CHECK(teams.size() == 20);
  bool ars = false;
  for (auto& t : teams) ars |= (t.id == "359" && t.name == "Arsenal" && t.abbr == "ARS");
  CHECK(ars);

  std::vector<Player> roster;
  CHECK(load(readFile("roster.json"), filterEspnRoster, d) == Status::Ok);
  CHECK(parseEspnRoster(d, roster) == Status::Ok);
  CHECK(roster.size() == 33);
  CHECK(roster[0].name.ok && roster[0].name.v == "Kepa Arrizabalaga");
  CHECK(roster[0].jersey.ok && roster[0].jersey.v == "13");
  CHECK(roster[0].pos.ok && roster[0].pos.v == "GK");
  CHECK(roster[0].age.ok && roster[0].age.v == 32);
  CHECK(roster[0].nation.ok && roster[0].nation.v == "Spain");
  // 選手の詳細: 身長（74インチ）と体重（183ポンド）はセンチとキロに直す
  CHECK(roster[0].heightCm.ok && roster[0].heightCm.v == 188);
  CHECK(roster[0].weightKg.ok && roster[0].weightKg.v == 83);
  CHECK(roster[0].apps.ok && roster[0].goals.ok && roster[0].saves.ok && roster[0].yellow.ok);
  {
    int withH = 0;
    for (auto& p : roster) withH += p.heightCm.ok;
    CHECK(withH >= 20);  // 身長が入っていない選手もいる
    for (auto& p : roster)
      if (p.heightCm.ok) CHECK(p.heightCm.v >= 150 && p.heightCm.v <= 215);
  }

  // 所属歴
  PlayerBio bio;
  CHECK(load(readFile("bio.json"), filterEspnBio, d) == Status::Ok);
  CHECK(parseEspnBio(d, bio) == Status::Ok);
  CHECK(bio.history.size() == 5);
  CHECK(bio.history[0].team == "Arsenal" && bio.history[0].seasons == "2020〜現在" && bio.history[0].current && !bio.history[0].national);
  CHECK(bio.history[1].team == "Brazil" && bio.history[1].national);
  CHECK(bio.history[2].team == "Lille" && bio.history[2].seasons == "2016〜2017, 2018〜2020" && !bio.history[2].current);
  CHECK(bio.history[4].seasons == "2016");
  CHECK(fmtSeasons("") == "" && fmtSeasons("2019") == "2019" && fmtSeasons("2019-2020,2022-CURRENT") == "2019〜2020, 2022〜現在");
  CHECK(load("{}", filterEspnBio, d) == Status::Ok && parseEspnBio(d, bio) == Status::Ok && bio.history.empty());
  // 代表チームの見分け: 国の記号だけか、年代別（u21 など）。名前の長いクラブ（Bチームなど）は代表にしない
  CHECK(load("{\"teamHistory\":[{\"displayName\":\"Real Sociedad II\",\"slug\":\"real_sociedad_de_ftbol_ii\",\"seasons\":\"2025-2027\"},"
             "{\"displayName\":\"Spain U21\",\"slug\":\"esp.u21\"},{\"displayName\":\"Spain\",\"slug\":\"esp\"},"
             "{\"displayName\":\"Real Madrid\",\"slug\":\"esp.real_madrid\"},{\"displayName\":\"X\"},{\"slug\":\"esp\"}]}",
             filterEspnBio, d) == Status::Ok);
  CHECK(parseEspnBio(d, bio) == Status::Ok && bio.history.size() == 5);  // 名前の無いものは入れない
  CHECK(!bio.history[0].national && bio.history[1].national && bio.history[2].national && !bio.history[3].national && !bio.history[4].national);
  CHECK(bio.history[1].seasons.empty() && !bio.history[1].current);
  // 形が違うもの（絞り込みを通さずに渡した場合）は失敗にする
  CHECK(!deserializeJson(d, "{\"teamHistory\":5}") && parseEspnBio(d, bio) == Status::FormatError);
  CHECK(!deserializeJson(d, "[1]") && parseEspnBio(d, bio) == Status::FormatError);
  CHECK(espnBioUrl("eng.1", "236322") == "https://site.web.api.espn.com/apis/common/v3/sports/soccer/eng.1/athletes/236322/bio");

  std::string last;
  CHECK(load(readFile("schedule.json"), filterEspnSchedule, d) == Status::Ok);
  CHECK(parseEspnLastFinished(d, last) == Status::Ok);
  CHECK(last == "401878735");  // 12/27 クリスタル・パレス対アーセナル

  MatchStats st;
  CHECK(load(readFile("summary.json"), filterEspnSummary, d) == Status::Ok);
  CHECK(parseEspnSummary(d, st) == Status::Ok);
  CHECK(st.home.ok && st.home.v == "Crystal Palace");
  CHECK(st.away.ok && st.away.v == "Arsenal");
  CHECK(st.hs.ok && st.hs.v == 1 && st.as.ok && st.as.v == 1);
  CHECK(st.utc.ok && fmtJst(st.utc.v, 0) == "12/28(月) 04:00");
  for (int i = 0; i < kStatCount; ++i) CHECK(st.homeStat[i].ok && st.awayStat[i].ok);
  CHECK(st.homeStat[0].v == "33.5" && st.awayStat[0].v == "66.5");  // 支配率
  CHECK(st.homeStat[1].v == "6" && st.awayStat[2].v == "7");        // シュート、枠内シュート
  bool havertz = false;
  for (auto& e : st.events) havertz |= (e.who.ok && e.who.v == "Kai Havertz" && e.side == 1 && e.clock.v == "71'");
  CHECK(havertz);
  CHECK(st.events.size() == 2);

  std::vector<LiveMatch> live;
  CHECK(load(readFile("scoreboard.json"), filterEspnScoreboard, d) == Status::Ok);
  CHECK(parseEspnScoreboard(d, live) == Status::Ok);
  CHECK(live.size() == 3);
  CHECK(live[0].home.ok && live[0].away.ok && live[0].hs.ok && live[0].as.ok);
  CHECK(live[0].hs.v + live[0].as.v == 4);  // コヴェントリー対チェルシーは合計4点
  CHECK(live[0].state.ok && live[0].state.v == "post");
  CHECK(live[0].homeAbbr.ok && live[0].homeAbbr.v == "COV" && live[0].awayAbbr.v == "CHE");
  CHECK(live[0].events.size() >= 4);
  CHECK(foldLatin(live[0].events[0].who.v) == "Joao Pedro");
}

// football-data.org は公式ドキュメントの形式に沿って作ったサンプルで確認する（実データは要APIキー）。
static void testFd() {
  std::printf("[football-data.org サンプル]\n");
  JsonDocument d;
  Standings s;
  CHECK(load(readFile("fd_standings.json"), filterFdStandings, d) == Status::Ok);
  CHECK(parseFdStandings(d, s) == Status::Ok);
  CHECK(s.rows.size() == 3 && s.matchday.ok && s.matchday.v == 18);
  CHECK(s.rows[0].team.v == "Arsenal" && s.rows[0].pts.v == 38 && s.rows[0].gd.v == 14);
  CHECK(s.rows[0].teamId == 57);
  CHECK(!s.rows[2].pts.ok && s.rows[2].team.ok);  // 3行目は勝ち点を欠落させてある

  std::vector<Match> m;
  CHECK(load(readFile("fd_matches.json"), filterFdMatches, d) == Status::Ok);
  CHECK(parseFdMatches(d, m) == Status::Ok);
  CHECK(m.size() == 2);
  CHECK(m[0].status.v == "FINISHED" && m[0].hs.v == 1 && m[0].as.v == 1);
  CHECK(m[1].status.v == "TIMED" && !m[1].hs.ok && !m[1].as.ok);  // 未実施の試合はスコア無し
  CHECK(m[1].utc.ok && fmtJst(m[1].utc.v, 0) == "12/31(木) 04:30");

  std::vector<Team> t;
  CHECK(load(readFile("fd_teams.json"), filterFdTeams, d) == Status::Ok);
  CHECK(parseFdTeams(d, t) == Status::Ok);
  CHECK(t.size() == 20);

  // ESPNの実データのチームと名前で対応づけられること
  std::vector<EspnTeam> e;
  CHECK(load(readFile("teams.json"), filterEspnTeams, d) == Status::Ok);
  CHECK(parseEspnTeams(d, e) == Status::Ok);
  CHECK(mapEspnIds(t, e) == 20);
  for (auto& x : t) {
    if (x.tla == "ARS") CHECK(x.espnId == "359");
    if (x.tla == "MCI") CHECK(x.espnId == "382");
    if (x.tla == "MUN") CHECK(x.espnId == "360");
    if (x.tla == "BHA") CHECK(x.espnId == "331");
  }
}

static void testHelpers() {
  std::printf("[補助関数]\n");
  int64_t t;
  CHECK(parseIsoUtc("1970-01-01T00:00Z", t) == false);  // 2000年より前は不正扱い
  CHECK(parseIsoUtc("2026-12-27T19:00Z", t) && t == 1798398000);
  CHECK(parseIsoUtc("2026-12-27T19:00:30Z", t) && t == 1798398030);
  CHECK(!parseIsoUtc("2026-13-27T19:00Z", t));
  CHECK(!parseIsoUtc("garbage", t));
  CHECK(!parseIsoUtc("", t));
  CHECK(!parseIsoUtc(nullptr, t));
  CHECK(fmtJst(1798398000, 1) == "04:00");
  CHECK(fmtJst(1798398000, 2) == "12/28(月)");
  CHECK(foldLatin("Martin Ødegaard") == "Martin Odegaard");
  CHECK(foldLatin("Gabriel Magalhães") == "Gabriel Magalhaes");
  CHECK(foldLatin("Viktor Gyökeres") == "Viktor Gyokeres");
  CHECK(foldLatin("日本語 abc") == "日本語 abc");
  CHECK(normName("Brighton & Hove Albion FC") == normName("Brighton and Hove Albion"));
  CHECK(normName("AFC Bournemouth") == "bournemouth");
  int y, m, d, wd;
  jstYmd(1798398000, y, m, d, wd);  // UTC 12/27 19:00 = 日本時間 12/28(月) 04:00
  CHECK(y == 2026 && m == 12 && d == 28 && wd == 1);
  CHECK(jstDayIndex(2026, 12, 28) == jstDayOf(1798398000));
  CHECK(jstDayIndex(2026, 13, 1) == jstDayIndex(2027, 1, 1));
  CHECK(jstDayIndex(2027, 0, 1) == jstDayIndex(2026, 12, 1));
  CHECK(daysInMonth(2028, 2) == 29 && daysInMonth(2027, 2) == 28 && daysInMonth(2026, 12) == 31);
  jstYmd(jstDayIndex(2027, 3, 1) * 86400 - 9 * 3600, y, m, d, wd);
  CHECK(y == 2027 && m == 3 && d == 1 && wd == 1);
}

// FD（サンプル）とESPN（実データ）からチーム一覧を作る。予備データ元のテストで共通に使う。
static std::vector<Team> loadTeams() {
  JsonDocument d;
  std::vector<Team> t;
  std::vector<EspnTeam> e;
  load(readFile("fd_teams.json"), filterFdTeams, d);
  parseFdTeams(d, t);
  load(readFile("teams.json"), filterEspnTeams, d);
  parseEspnTeams(d, e);
  mapEspnIds(t, e);
  return t;
}

static void testDetailPos() {
  std::printf("[細かいポジション]\n");
  CHECK(detailPos("CD-L") == "CB" && detailPos("LF") == "LW" && detailPos("F") == "ST" && detailPos("G") == "GK");
  CHECK(detailPos("SUB").empty() && detailPos("").empty() && detailPos(nullptr).empty());
  CHECK(posGroup("CB") == 1 && posGroup("AM") == 2 && posGroup("ST") == 3 && posGroup("GK") == 0 && posGroup("x") == -1);

  JsonDocument d;
  std::vector<std::string> ids;
  CHECK(load(readFile("schedule.json"), filterEspnSchedule, d) == Status::Ok);
  CHECK(parseEspnFinishedIds(d, 5, ids) == Status::Ok);
  CHECK(ids.size() == 5 && ids[0] == "401878735");

  std::vector<std::pair<std::string, std::string>> starts;
  CHECK(load(readFile("summary.json"), filterEspnLineup, d) == Status::Ok);
  CHECK(parseEspnLineup(d, "359", starts) == Status::Ok);
  CHECK(starts.size() == 11);  // アーセナルの先発11人
  auto posOf = [&](const char* id) {
    for (auto& s : starts)
      if (s.first == id) return s.second;
    return std::string();
  };
  CHECK(posOf("236322") == "CB" && posOf("298329") == "LB" && posOf("241077") == "RB");
  CHECK(posOf("238262") == "CM" && posOf("231182") == "ST" && posOf("303793") == "LW" && posOf("397263") == "RW");
  CHECK(parseEspnLineup(d, "99999", starts) == Status::FormatError);  // 出場していないチーム

  std::vector<Player> roster;
  CHECK(load(readFile("roster.json"), filterEspnRoster, d) == Status::Ok);
  CHECK(parseEspnRoster(d, roster) == Status::Ok);
  applyDetailPos(roster, starts);
  int detailed = 0;
  for (auto& p : roster) {
    if (p.name.v == "Gabriel Magalhães") CHECK(p.pos.v == "CB");
    if (p.name.v == "Kai Havertz") CHECK(p.pos.v == "ST");
    if (p.name.v == "David Raya") CHECK(p.pos.v == "GK");
    if (p.name.v == "Kepa Arrizabalaga") CHECK(p.pos.v == "GK");  // 控えは大きな括りのまま
    if (p.name.v == "Jurriën Timber") CHECK(p.pos.v == "DF");
    if (p.pos.ok && p.pos.v != "GK" && p.pos.v != "DF" && p.pos.v != "MF" && p.pos.v != "FW") ++detailed;
  }
  CHECK(detailed == 10);  // GK以外の先発10人が細かい表記になる
  // 2試合分を集計: 多い方のポジションが選ばれる。名簿の括りと食い違う記録は無視される
  std::vector<std::pair<std::string, std::string>> multi = {{"236322", "LB"}, {"236322", "CB"}, {"236322", "CB"}, {"196176", "ST"}};
  CHECK(load(readFile("roster.json"), filterEspnRoster, d) == Status::Ok);
  parseEspnRoster(d, roster);
  applyDetailPos(roster, multi);
  for (auto& p : roster) {
    if (p.id == "236322") CHECK(p.pos.v == "CB");
    if (p.id == "196176") CHECK(p.pos.v == "GK");
  }
}

static void testBackups() {
  std::printf("[予備のデータ元]\n");
  const std::vector<Team> teams = loadTeams();
  CHECK(teams.size() == 20);
  CHECK(teams[0].crest == "https://crests.football-data.org/57.png" && teams[0].espnAbbr == "ARS");
  const int64_t today = jstDayIndex(2026, 12, 28);
  JsonDocument d;

  int age;
  CHECK(ageFromBirth("1995-09-15", today, age) && age == 31);
  CHECK(ageFromBirth("1995-12-28", today, age) && age == 31);
  CHECK(ageFromBirth("1995-12-29", today, age) && age == 30);
  CHECK(!ageFromBirth("x", today, age) && !ageFromBirth(nullptr, today, age) && !ageFromBirth("1995-09-15", -1, age));

  // 順位表: ESPN
  Standings st;
  CHECK(load(readFile("standings.json"), filterEspnStandings, d) == Status::Ok);
  CHECK(parseEspnStandings(d, teams, st) == Status::Ok);
  CHECK(st.rows.size() == 20);
  CHECK(st.rows[0].teamId == 57 && st.rows[0].team.v == "Arsenal" && st.rows[0].pos.v == 1);
  CHECK(st.rows[0].pts.v == 38 && st.rows[0].gd.v == 14 && st.rows[0].played.v == 17 && st.rows[0].won.v == 11);
  for (size_t i = 0; i < st.rows.size(); ++i) CHECK(st.rows[i].teamId != 0 && st.rows[i].pos.ok && st.rows[i].pos.v == (int)i + 1);

  // 選手: football-data.org
  std::vector<Player> sq;
  CHECK(load(readFile("fd_team.json"), filterFdTeam, d) == Status::Ok);
  CHECK(parseFdSquad(d, today, sq) == Status::Ok);
  CHECK(sq.size() == 5);
  CHECK(sq[0].pos.v == "GK" && sq[1].pos.v == "CB" && sq[2].pos.v == "AM" && sq[3].pos.v == "RW");
  CHECK(sq[0].age.v == 31 && sq[0].nation.v == "Spain" && !sq[0].jersey.ok);
  CHECK(!sq[4].name.ok && !sq[4].pos.ok && !sq[4].age.ok);

  // FPL: チームの対応づけ、選手、日程、直近の試合
  std::vector<FplTeam> fpl;
  CHECK(load(readFile("fpl_bootstrap.json"), filterFplBootstrap, d) == Status::Ok);
  CHECK(parseFplTeams(d, teams, fpl) == Status::Ok);
  CHECK(fpl.size() == 20);
  for (auto& f : fpl) CHECK(f.teamId != 0);  // スパーズ、マンU、フォレストなどの呼び方の違いも対応づく
  auto fplOf = [&](const char* sn) {
    for (auto& f : fpl)
      if (f.shortName == sn) return f.teamId;
    return 0;
  };
  CHECK(fplOf("ARS") == 57 && fplOf("TOT") == 73 && fplOf("MUN") == 66 && fplOf("MCI") == 65 && fplOf("NFO") == 351);
  std::vector<Player> fr;
  CHECK(parseFplRoster(d, 1, today, fr) == Status::Ok);
  CHECK(fr.size() >= 20 && fr.size() <= 60);
  bool raya = false;
  for (auto& p : fr) raya |= (p.name.ok && p.name.v == "David Raya Martín" && p.pos.v == "GK" && p.age.v == 31);
  CHECK(raya);
  CHECK(fr.front().pos.v == "GK" && fr.back().pos.v == "FW");
  CHECK(parseFplRoster(d, 0, today, fr) == Status::FormatError);

  std::vector<Match> ms;
  CHECK(load(readFile("fpl_fixtures.json"), filterFplFixtures, d) == Status::Ok);
  CHECK(parseFplFixtures(d, fpl, teams, ms) == Status::Ok);
  CHECK(ms.size() == 380);
  int fin = 0, timed = 0, ars = 0;
  for (auto& m : ms) {
    CHECK(m.homeId != 0 && m.awayId != 0 && m.home.ok && m.away.ok);
    fin += m.status.ok && m.status.v == "FINISHED";
    timed += m.status.ok && m.status.v == "TIMED";
    ars += m.homeId == 57 || m.awayId == 57;
    if (m.status.ok && m.status.v == "FINISHED") CHECK(m.hs.ok && m.as.ok);
  }
  CHECK(fin > 150 && timed > 150 && ars == 38);
  for (size_t i = 1; i < ms.size(); ++i)
    if (ms[i].utc.ok && ms[i - 1].utc.ok) CHECK(ms[i - 1].utc.v <= ms[i].utc.v);

  MatchStats lm;
  CHECK(parseFplLastMatch(d, fpl, teams, 57, lm) == Status::Ok);
  CHECK(lm.home.v == "Crystal Palace" && lm.away.v == "Arsenal" && lm.hs.v == 1 && lm.as.v == 1);
  CHECK(lm.utc.ok && fmtJst(lm.utc.v, 0) == "12/28(月) 04:00");
  CHECK(lm.homeEspnId == "384" && lm.awayEspnId == "359");
  for (int i = 0; i < kStatCount; ++i) {
    const std::string k = kStatDefs[i].key;
    const bool has = k == "yellowCards" || k == "redCards" || k == "saves";
    CHECK(lm.homeStat[i].ok == has && lm.awayStat[i].ok == has);  // FPLにある3項目だけ埋まる
    if (k == "yellowCards") CHECK(lm.homeStat[i].v == "2" && lm.awayStat[i].v == "3");  // ESPNの値と一致
    if (k == "saves") CHECK(lm.homeStat[i].v == "6" && lm.awayStat[i].v == "0");
  }
  CHECK(parseFplLastMatch(d, fpl, teams, 0, lm) == Status::FormatError);

  // ライブの予備: 日程データから、その時点の試合を取り出す
  std::vector<LiveMatch> lv;
  liveFromMatches(ms, teams, 1798398000 + 1800, lv);  // 日本時間 12/28 04:30
  bool found = false;
  for (auto& l : lv) found |= (l.homeAbbr.v == "CRY" && l.awayAbbr.v == "ARS" && l.homeEspnId == "384" && l.state.ok);
  CHECK(found && !lv.empty() && lv.size() <= 20);
  liveFromMatches(ms, teams, 0, lv);
  CHECK(lv.empty());  // 時刻が分からなければ出さない
}

static void testCsv() {
  std::printf("[選手データの保存（CSV）]\n");
  JsonDocument d;
  std::vector<Player> roster, back;
  CHECK(load(readFile("roster.json"), filterEspnRoster, d) == Status::Ok);
  CHECK(parseEspnRoster(d, roster) == Status::Ok);
  CHECK(roster[0].birth.ok && roster[0].birth.v == "1994-10-03");  // ケパ
  std::vector<std::pair<std::string, std::string>> starts;
  load(readFile("summary.json"), filterEspnLineup, d);
  parseEspnLineup(d, "359", starts);
  applyDetailPos(roster, starts);
  roster[3].name.set("O'Neil, \"Jack\" Jr");  // カンマと引用符を含む名前でも往復できること

  const int64_t day = jstDayIndex(2026, 12, 28);
  const std::string csv = rosterToCsv(roster, "359", day);
  int64_t savedDay = 0;
  CHECK(rosterFromCsv(csv, "359", back, savedDay) == Status::Ok);
  CHECK(savedDay == day && back.size() == roster.size());
  for (size_t i = 0; i < roster.size() && i < back.size(); ++i) {
    CHECK(back[i].id == roster[i].id);
    CHECK(back[i].name.ok == roster[i].name.ok && back[i].name.v == roster[i].name.v);
    CHECK(back[i].jersey.v == roster[i].jersey.v && back[i].pos.v == roster[i].pos.v);
    CHECK(back[i].nation.v == roster[i].nation.v && back[i].birth.v == roster[i].birth.v);
    CHECK(!back[i].age.ok);  // 年齢は保存しない
  }
  // 年齢は生年月日から計算し直す。誕生日をまたぐと1つ増える
  refreshAges(back, day);
  CHECK(back[0].age.ok && back[0].age.v == 32);
  refreshAges(back, jstDayIndex(2027, 10, 3));
  CHECK(back[0].age.v == 33);
  CHECK(rosterToCsv(back, "359", day) == csv);  // 読んで書き直しても同じ内容（無駄な書き込みを避ける判定に使う）

  // 使ってはいけないファイル
  CHECK(rosterFromCsv(csv, "360", back, savedDay) == Status::FormatError);  // 別チーム
  CHECK(rosterFromCsv("", "359", back, savedDay) == Status::FormatError);
  CHECK(rosterFromCsv("#pl-tab5-roster,2,359,20815\nid,name,jersey,pos,nation,birth\n1,A,1,GK,X,1990-01-01\n", "359", back, savedDay) == Status::FormatError);  // 版が違う
  CHECK(rosterFromCsv(csv.substr(0, csv.size() / 2) + "\"", "359", back, savedDay) == Status::FormatError);  // 途中で切れて引用符が閉じていない
  // 値がおかしい行は、その項目だけ空になる
  CHECK(rosterFromCsv("#pl-tab5-roster,1,359,20815\nid,name,jersey,pos,nation,birth\nabc,Name,1234,XX,,1990-13-01\n", "359", back, savedDay) == Status::Ok);
  CHECK(back.size() == 1 && back[0].id.empty() && back[0].name.ok && !back[0].jersey.ok && !back[0].pos.ok && !back[0].nation.ok && !back[0].birth.ok);
  // 壊れた内容を大量に与えても落ちない
  std::mt19937 rng(7);
  for (int i = 0; i < 3000; ++i) {
    std::string bad = csv;
    const int k = 1 + rng() % 8;
    for (int j = 0; j < k; ++j) bad[rng() % bad.size()] = static_cast<char>(rng() % 256);
    if (i % 3 == 0) bad.resize(rng() % bad.size());
    Status s = rosterFromCsv(bad, "359", back, savedDay);
    CHECK(s == Status::Ok || s == Status::FormatError);
  }

  // 統合: 新しい名簿に無い項目は保存済みから補い、細かいポジションは残す
  std::vector<Player> saved = roster, fresh;
  load(readFile("roster.json"), filterEspnRoster, d);
  parseEspnRoster(d, fresh);        // 細かいポジション無し
  fresh[1].jersey = OStr{};         // 背番号が取れなかった
  fresh[2].nation = OStr{};
  fresh.pop_back();                 // 1人退団
  const size_t n = fresh.size();
  mergeRoster(fresh, saved);
  CHECK(fresh.size() == n);         // 退団した選手は戻さない
  CHECK(fresh[1].jersey.ok && fresh[1].jersey.v == saved[1].jersey.v);
  CHECK(fresh[2].nation.ok);
  for (auto& p : fresh) {
    if (p.id == "236322") CHECK(p.pos.v == "CB");  // 保存済みの細かいポジションを残す
    if (p.id == "282716") CHECK(p.pos.v == "DF");  // もともと細かい情報が無い選手はそのまま
  }
}

// ---- 壊れたデータ ----
static std::vector<Team> gTeams;
static std::vector<FplTeam> gFpl;

struct Target {
  const char* file;
  void (*filter)(JsonDocument&);
  std::function<Status(JsonVariantConst)> parse;
};

static std::vector<Target> targets() {
  return {
      {"jma_forecast.json", filterJmaForecast, [](JsonVariantConst r) { std::vector<DayWeather> o; return parseJmaForecast(r, 0, o); }},
      {"leaders.json", filterEspnLeaders, [](JsonVariantConst r) { Leaders o; return parseEspnLeaders(r, o); }},
      {"weather.json", filterWeather, [](JsonVariantConst r) { Weather o; return parseWeather(r, o); }},
      {"teams.json", filterEspnTeams, [](JsonVariantConst r) { std::vector<EspnTeam> o; return parseEspnTeams(r, o); }},
      {"roster.json", filterEspnRoster, [](JsonVariantConst r) { std::vector<Player> o; return parseEspnRoster(r, o); }},
      {"schedule.json", filterEspnSchedule, [](JsonVariantConst r) { std::string o; return parseEspnLastFinished(r, o); }},
      {"summary.json", filterEspnSummary, [](JsonVariantConst r) { MatchStats o; return parseEspnSummary(r, o); }},
      {"scoreboard.json", filterEspnScoreboard, [](JsonVariantConst r) { std::vector<LiveMatch> o; return parseEspnScoreboard(r, o); }},
      {"fd_standings.json", filterFdStandings, [](JsonVariantConst r) { Standings o; return parseFdStandings(r, o); }},
      {"fd_matches.json", filterFdMatches, [](JsonVariantConst r) { std::vector<Match> o; return parseFdMatches(r, o); }},
      {"fd_teams.json", filterFdTeams, [](JsonVariantConst r) { std::vector<Team> o; return parseFdTeams(r, o); }},
      {"fd_team.json", filterFdTeam, [](JsonVariantConst r) { std::vector<Player> o; return parseFdSquad(r, 20000, o); }},
      {"standings.json", filterEspnStandings, [](JsonVariantConst r) { Standings o; return parseEspnStandings(r, gTeams, o); }},
      {"summary.json", filterEspnLineup, [](JsonVariantConst r) {
         std::vector<std::pair<std::string, std::string>> o;
         Status s = parseEspnLineup(r, "359", o);
         std::vector<Player> ro(3);
         ro[0].id = "236322";
         applyDetailPos(ro, o);
         return s;
       }},
      {"schedule.json", filterEspnSchedule, [](JsonVariantConst r) { std::vector<std::string> o; return parseEspnFinishedIds(r, 5, o); }},
      {"fpl_fixtures.json", filterFplFixtures, [](JsonVariantConst r) {
         std::vector<Match> o;
         MatchStats m;
         std::vector<LiveMatch> l;
         Status s = parseFplFixtures(r, gFpl, gTeams, o);
         parseFplLastMatch(r, gFpl, gTeams, 57, m);
         liveFromMatches(o, gTeams, 1798398000, l);
         return s;
       }},
      {"fpl_bootstrap.json", filterFplBootstrap, [](JsonVariantConst r) {
         std::vector<FplTeam> t;
         std::vector<Player> p;
         Status s = parseFplTeams(r, gTeams, t);
         parseFplRoster(r, 1, 20000, p);
         return s;
       }},
  };
}

static void junk(JsonVariant v, std::mt19937& rng) {
  switch (rng() % 9) {
    case 0: v.set(nullptr); break;
    case 1: v.set("x"); break;
    case 2: v.set(""); break;
    case 3: v.set(-1); break;
    case 4: v.set(123456789012345.0); break;
    case 5: v.set(true); break;
    case 6: v.to<JsonArray>(); break;
    case 7: v.to<JsonObject>(); break;
    default: v.set(std::string(500, 'A')); break;
  }
}

// 木をたどり、一定の確率で値を別の型に差し替える。
static void mutate(JsonVariant v, std::mt19937& rng, int permille) {
  if (v.is<JsonObject>()) {
    for (JsonPair kv : v.as<JsonObject>()) {
      JsonVariant c = kv.value();
      if (static_cast<int>(rng() % 1000) < permille)
        junk(c, rng);
      else
        mutate(c, rng, permille);
    }
  } else if (v.is<JsonArray>()) {
    for (JsonVariant c : v.as<JsonArray>()) {
      if (static_cast<int>(rng() % 1000) < permille)
        junk(c, rng);
      else
        mutate(c, rng, permille);
    }
  }
}

static void testBroken() {
  std::printf("[壊れたデータ]\n");
  std::mt19937 rng(20261228);
  gTeams = loadTeams();
  {
    JsonDocument d;
    load(readFile("fpl_bootstrap.json"), filterFplBootstrap, d);
    parseFplTeams(d, gTeams, gFpl);
  }
  const char* roots[] = {"null", "[]", "{}", "\"text\"", "12", "true", "[1,2,3]",
                         "{\"events\":\"x\"}", "{\"events\":[1,\"a\",null,{},[]]}",
                         "{\"athletes\":[null,5,{}]}", "{\"matches\":{}}", "{\"standings\":[{}]}",
                         "{\"standings\":[{\"table\":[1,2]}]}", "{\"teams\":[{\"id\":\"abc\"}]}",
                         "{\"header\":{\"competitions\":[{\"competitors\":[{},{\"homeAway\":3}]}]}}",
                         "{\"sports\":[{\"leagues\":[{\"teams\":[{\"team\":null}]}]}]}"};
  long runs = 0, okCount = 0, failCount = 0;
  for (auto& t : targets()) {
    const std::string text = readFile(t.file);
    CHECK(!text.empty());

    // (a) 想定外の形の応答
    for (const char* r : roots) {
      JsonDocument d;
      Status ls = load(r, t.filter, d);
      Status ps = ls == Status::Ok ? t.parse(d) : ls;
      CHECK(ps == Status::Ok || ps == Status::FormatError);
      ++runs;
    }
    // (b) 通信が途中で切れた応答（任意の位置で打ち切り）
    const int big = text.size() > 300000 ? 8 : 1;  // 大きいファイルは回数を減らして時間を抑える
    for (int i = 0; i < 200 / big; ++i) {
      JsonDocument d;
      std::string cut = text.substr(0, rng() % text.size());
      Status ls = load(cut, t.filter, d);
      CHECK(ls == Status::FormatError);  // 途中で切れたJSONは必ず失敗として検出される
      if (ls == Status::Ok) t.parse(d);
      ++runs;
    }
    // (c) 文字化け（任意の位置の数バイトを書き換え）
    for (int i = 0; i < 200 / big; ++i) {
      JsonDocument d;
      std::string bad = text;
      for (int k = 0; k < 5; ++k) bad[rng() % bad.size()] = static_cast<char>(rng() % 256);
      Status ls = load(bad, t.filter, d);
      Status ps = ls == Status::Ok ? t.parse(d) : ls;
      CHECK(ps == Status::Ok || ps == Status::FormatError);
      ++runs;
    }
    // (d) 項目の型や値がESPN側の変更で変わった場合（値をランダムに別の型へ差し替え）
    for (int i = 0; i < 400 / big; ++i) {
      JsonDocument d;
      CHECK(load(text, t.filter, d) == Status::Ok);
      mutate(d.as<JsonVariant>(), rng, 5 + (i % 8) * 30);
      Status ps = t.parse(d);
      CHECK(ps == Status::Ok || ps == Status::FormatError);
      (ps == Status::Ok ? okCount : failCount)++;
      ++runs;
    }
  }
  std::printf("  %ld 通りを実行（型の差し替え: 正常扱い %ld / 失敗扱い %ld）\n", runs, okCount, failCount);
}

// 一部の項目だけ欠けた場合、その項目だけが取得失敗になり、他は表示できること。
static void testPartial() {
  std::printf("[一部の項目だけ欠けた場合]\n");
  JsonDocument d;
  CHECK(load(readFile("summary.json"), filterEspnSummary, d) == Status::Ok);
  // ホーム側の支配率を消し、アウェー側のシュート数を文字列にし、ホームのスコアを消す
  for (JsonObject b : d["boxscore"]["teams"].as<JsonArray>()) {
    bool home = std::string(b["homeAway"] | "") == "home";
    for (JsonObject s : b["statistics"].as<JsonArray>()) {
      std::string n = s["name"] | "";
      if (home && n == "possessionPct") s.remove("displayValue");
      if (!home && n == "totalShots") s["displayValue"] = "N/A";
    }
  }
  for (JsonObject c : d["header"]["competitions"][0]["competitors"].as<JsonArray>())
    if (std::string(c["homeAway"] | "") == "home") c["score"] = nullptr;
  MatchStats st;
  CHECK(parseEspnSummary(d, st) == Status::Ok);
  CHECK(!st.homeStat[0].ok && st.awayStat[0].ok);  // 支配率: ホームだけ失敗
  CHECK(st.homeStat[1].ok && !st.awayStat[1].ok);  // シュート: アウェーだけ失敗
  CHECK(!st.hs.ok && st.as.ok && st.as.v == 1);    // スコア: ホームだけ失敗
  CHECK(st.home.ok && st.away.ok);
  for (int i = 2; i < kStatCount; ++i) CHECK(st.homeStat[i].ok && st.awayStat[i].ok);

  // boxscore が丸ごと消えても、スコアとチーム名は表示できる
  CHECK(load(readFile("summary.json"), filterEspnSummary, d) == Status::Ok);
  d.remove("boxscore");
  CHECK(parseEspnSummary(d, st) == Status::Ok);
  CHECK(st.home.ok && st.hs.ok);
  for (int i = 0; i < kStatCount; ++i) CHECK(!st.homeStat[i].ok && !st.awayStat[i].ok);

  // 選手の年齢が異常値、名前が欠落
  CHECK(load(readFile("roster.json"), filterEspnRoster, d) == Status::Ok);
  d["athletes"][0]["age"] = 999;
  d["athletes"][1].remove("displayName");
  std::vector<Player> r;
  CHECK(parseEspnRoster(d, r) == Status::Ok);
  CHECK(r.size() == 33);
  CHECK(!r[0].age.ok && r[0].name.ok);
  CHECK(!r[1].name.ok && r[1].jersey.ok);
  CHECK(r[2].name.ok && r[2].age.ok);
}

// 5大リーグ: ESPNの実データ（4リーグ分）が読めること、football-data.org 側のチーム名と対応づけられること。
// football-data.org 側のチーム名は実データを取れない（要APIキー）ため、同サイトの表記にならって書いたもの。
struct FdName {
  const char* name;
  const char* shortName;
  const char* tla;
  const char* espnId;
};
static void testLeagues() {
  std::printf("[5大リーグ]\n");
  CHECK(kLeagueCount == 5 && std::string(kLeagues[0].fd) == "PL" && kLeagues[2].teams == 18);
  static const FdName kPd[] = {
      {"Deportivo Alavés", "Alavés", "ALA", "96"}, {"Athletic Club", "Athletic", "ATH", "93"},
      {"Club Atlético de Madrid", "Atleti", "ATL", "1068"}, {"FC Barcelona", "Barça", "FCB", "83"},
      {"RC Celta de Vigo", "Celta", "CEL", "85"}, {"RC Deportivo La Coruña", "La Coruña", "DEP", "90"},
      {"Elche CF", "Elche", "ELC", "3751"}, {"RCD Espanyol de Barcelona", "Espanyol", "ESP", "88"},
      {"Getafe CF", "Getafe", "GET", "2922"}, {"Levante UD", "Levante", "LEV", "1538"},
      {"Málaga CF", "Málaga", "MAL", "99"}, {"CA Osasuna", "Osasuna", "OSA", "97"},
      {"Real Racing Club de Santander", "Racing", "RAC", "87"}, {"Rayo Vallecano de Madrid", "Rayo Vallecano", "RAY", "101"},
      {"Real Betis Balompié", "Real Betis", "BET", "244"}, {"Real Madrid CF", "Real Madrid", "RMA", "86"},
      {"Real Sociedad de Fútbol", "Real Sociedad", "RSO", "89"}, {"Sevilla FC", "Sevilla FC", "SEV", "243"},
      {"Valencia CF", "Valencia", "VAL", "94"}, {"Villarreal CF", "Villarreal", "VIL", "102"}};
  static const FdName kBl1[] = {
      {"1. FC Union Berlin", "Union Berlin", "UNB", "598"}, {"Bayer 04 Leverkusen", "Leverkusen", "B04", "131"},
      {"FC Bayern München", "Bayern", "FCB", "132"}, {"Borussia Dortmund", "Dortmund", "BVB", "124"},
      {"Borussia Mönchengladbach", "M'gladbach", "BMG", "268"}, {"Eintracht Frankfurt", "Frankfurt", "SGE", "125"},
      {"FC Augsburg", "Augsburg", "FCA", "3841"}, {"1. FC Köln", "1. FC Köln", "KOE", "122"},
      {"Hamburger SV", "HSV", "HSV", "127"}, {"1. FSV Mainz 05", "Mainz", "M05", "2950"},
      {"RB Leipzig", "RB Leipzig", "RBL", "11420"}, {"SC Freiburg", "Freiburg", "SCF", "126"},
      {"SC Paderborn 07", "Paderborn", "SCP", "3307"}, {"SV 07 Elversberg", "Elversberg", "ELV", "10388"},
      {"FC Schalke 04", "Schalke", "S04", "133"}, {"TSG 1899 Hoffenheim", "Hoffenheim", "TSG", "7911"},
      {"VfB Stuttgart", "Stuttgart", "VFB", "134"}, {"SV Werder Bremen", "Bremen", "SVW", "137"}};
  static const FdName kSa[] = {
      {"AC Milan", "Milan", "MIL", "103"}, {"AS Roma", "Roma", "ROM", "104"}, {"Atalanta BC", "Atalanta", "ATA", "105"},
      {"Bologna FC 1909", "Bologna", "BOL", "107"}, {"Cagliari Calcio", "Cagliari", "CAG", "2925"},
      {"Como 1907", "Como 1907", "COM", "2572"}, {"ACF Fiorentina", "Fiorentina", "FIO", "109"},
      {"Frosinone Calcio", "Frosinone", "FRO", "4057"}, {"Genoa CFC", "Genoa", "GEN", "3263"},
      {"FC Internazionale Milano", "Inter", "INT", "110"}, {"Juventus FC", "Juventus", "JUV", "111"},
      {"SS Lazio", "Lazio", "LAZ", "112"}, {"US Lecce", "Lecce", "USL", "113"}, {"AC Monza", "Monza", "MON", "4007"},
      {"SSC Napoli", "Napoli", "NAP", "114"}, {"Parma Calcio 1913", "Parma", "PAR", "115"},
      {"US Sassuolo Calcio", "Sassuolo", "SAS", "3997"}, {"Torino FC", "Torino", "TOR", "239"},
      {"Udinese Calcio", "Udinese", "UDI", "118"}, {"Venezia FC", "Venezia", "VEN", "17530"}};
  static const FdName kFl1[] = {
      {"AJ Auxerre", "Auxerre", "AJA", "172"}, {"AS Monaco FC", "Monaco", "ASM", "174"},
      {"Angers SCO", "Angers SCO", "ANG", "7868"}, {"Stade Brestois 29", "Brest", "BRE", "6997"},
      {"Le Havre AC", "Le Havre", "HAC", "3236"}, {"Le Mans FC", "Le Mans", "LMF", "2697"},
      {"Racing Club de Lens", "RC Lens", "RCL", "175"}, {"Lille OSC", "Lille", "LIL", "166"},
      {"FC Lorient", "Lorient", "FCL", "273"}, {"Olympique Lyonnais", "Olympique Lyon", "OL", "167"},
      {"Olympique de Marseille", "Marseille", "OM", "176"}, {"OGC Nice", "Nice", "NIC", "2502"},
      {"Paris FC", "Paris FC", "PFC", "6851"}, {"Paris Saint-Germain FC", "PSG", "PSG", "160"},
      {"Stade Rennais FC 1901", "Stade Rennais", "REN", "169"}, {"RC Strasbourg Alsace", "Strasbourg", "RCS", "180"},
      {"Toulouse FC", "Toulouse", "TFC", "179"}, {"ES Troyes AC", "Troyes", "TRO", "170"}};
  struct L {
    const char* code;
    const FdName* names;
    size_t n;
    const char* espnId;  // 名簿とスタッツを保存してあるチーム
    const char* teamName;
  };
  const L leagues[] = {{"pd", kPd, 20, "86", "Real Madrid"}, {"bl1", kBl1, 18, "132", "Bayern Munich"},
                       {"sa", kSa, 20, "110", "Internazionale"}, {"fl1", kFl1, 18, "160", "Paris Saint-Germain"}};
  for (const L& lg : leagues) {
    const std::string c = lg.code;
    JsonDocument d;
    std::vector<EspnTeam> e;
    CHECK(load(readFile(c + "_teams.json"), filterEspnTeams, d) == Status::Ok);
    CHECK(parseEspnTeams(d, e) == Status::Ok);
    CHECK(e.size() == lg.n);

    // チーム名の対応づけ（順番を逆にしても同じ結果になること）
    for (int rev = 0; rev < 2; ++rev) {
      std::vector<Team> t;
      for (size_t i = 0; i < lg.n; ++i) {
        const FdName& f = lg.names[rev ? lg.n - 1 - i : i];
        Team x;
        x.id = static_cast<int>(i) + 1;
        x.name = f.name;
        x.shortName = f.shortName;
        x.tla = f.tla;
        t.push_back(x);
      }
      CHECK(mapEspnIds(t, e) == static_cast<int>(lg.n));
      for (size_t i = 0; i < lg.n; ++i) {
        const FdName& f = lg.names[rev ? lg.n - 1 - i : i];
        if (t[i].espnId != f.espnId) std::printf("  対応違い: %s -> %s (正: %s)\n", f.name, t[i].espnId.c_str(), f.espnId);
        CHECK(t[i].espnId == f.espnId);
      }
    }

    // football-data.org が使えないときと同じく、ESPNのチーム一覧だけで順位表を読む
    std::vector<Team> t;
    for (const EspnTeam& x : e) {
      Team y;
      y.id = 100000 + std::atoi(x.id.c_str());
      y.name = x.name;
      y.espnId = x.id;
      t.push_back(y);
    }
    Standings s;
    CHECK(load(readFile(c + "_standings.json"), filterEspnStandings, d) == Status::Ok);
    CHECK(parseEspnStandings(d, t, s) == Status::Ok);
    CHECK(s.rows.size() == lg.n);
    int okRows = 0;
    for (const StandingRow& r : s.rows)
      if (r.teamId && r.team.ok && r.pos.ok && r.played.ok && r.pts.ok && r.gd.ok) ++okRows;
    CHECK(okRows == static_cast<int>(lg.n));
    CHECK(s.rows[0].pos.v == 1 && s.rows[0].pts.v >= s.rows[1].pts.v);

    std::vector<LiveMatch> live;
    CHECK(load(readFile(c + "_scoreboard.json"), filterEspnScoreboard, d) == Status::Ok);
    CHECK(parseEspnScoreboard(d, live) == Status::Ok);
    CHECK(!live.empty());
    for (const LiveMatch& m : live) CHECK(m.home.ok && m.away.ok && m.state.ok && m.utc.ok && !m.homeEspnId.empty());

    std::vector<Player> r;
    CHECK(load(readFile(c + "_roster.json"), filterEspnRoster, d) == Status::Ok);
    CHECK(parseEspnRoster(d, r) == Status::Ok);
    CHECK(r.size() >= 18);
    int named = 0, withPos = 0;
    for (const Player& p : r) {
      named += p.name.ok;
      withPos += p.pos.ok;
    }
    CHECK(named == static_cast<int>(r.size()) && withPos >= static_cast<int>(r.size()) - 2);

    std::string ev;
    std::vector<std::string> ids;
    CHECK(load(readFile(c + "_schedule.json"), filterEspnSchedule, d) == Status::Ok);
    CHECK(parseEspnLastFinished(d, ev) == Status::Ok && !ev.empty());
    CHECK(parseEspnFinishedIds(d, 5, ids) == Status::Ok && ids.size() == 5 && ids[0] == ev);

    MatchStats ms;
    CHECK(load(readFile(c + "_summary.json"), filterEspnSummary, d) == Status::Ok);
    CHECK(parseEspnSummary(d, ms) == Status::Ok);
    CHECK(ms.home.ok && ms.away.ok && ms.hs.ok && ms.as.ok && ms.utc.ok);
    CHECK(ms.home.v == lg.teamName || ms.away.v == lg.teamName);
    int stats = 0;
    for (int i = 0; i < kStatCount; ++i) stats += ms.homeStat[i].ok && ms.awayStat[i].ok;
    if (stats != kStatCount) std::printf("  %s: スタッツ %d / %d 項目\n", lg.code, stats, kStatCount);
    CHECK(stats >= kStatCount - 1);

    std::vector<std::pair<std::string, std::string>> starts;
    CHECK(load(readFile(c + "_summary.json"), filterEspnLineup, d) == Status::Ok);
    CHECK(parseEspnLineup(d, lg.espnId, starts) == Status::Ok);
    CHECK(starts.size() == 11);
  }
}

// 祝日と曜日
static void testHolidays() {
  std::printf("[祝日]\n");
  auto is = [](int y, int m, int d, const char* name) {
    const char* h = jpHoliday(y, m, d);
    return name ? (h && std::string(h) == name) : h == nullptr;
  };
  CHECK(weekdayOf(jstDayIndex(2026, 12, 28)) == 1);  // 月曜
  CHECK(weekdayOf(jstDayIndex(2027, 1, 16)) == 6);   // 土曜
  CHECK(is(2027, 1, 1, "元日") && is(2027, 1, 2, nullptr));
  CHECK(is(2027, 1, 11, "成人の日") && is(2027, 1, 4, nullptr) && is(2027, 1, 18, nullptr));
  CHECK(is(2027, 2, 11, "建国記念の日") && is(2027, 2, 23, "天皇誕生日"));
  CHECK(is(2026, 3, 20, "春分の日") && is(2027, 3, 21, "春分の日") && is(2027, 3, 22, "振替休日"));
  CHECK(is(2028, 3, 20, "春分の日") && is(2027, 3, 20, nullptr));
  CHECK(is(2026, 5, 3, "憲法記念日") && is(2026, 5, 6, "振替休日") && is(2026, 5, 7, nullptr));
  CHECK(is(2027, 5, 5, "こどもの日") && is(2027, 5, 6, nullptr));
  CHECK(is(2027, 7, 19, "海の日") && is(2027, 8, 11, "山の日"));
  CHECK(is(2026, 9, 21, "敬老の日") && is(2026, 9, 22, "国民の休日") && is(2026, 9, 23, "秋分の日"));
  CHECK(is(2027, 9, 20, "敬老の日") && is(2027, 9, 23, "秋分の日") && is(2027, 9, 21, nullptr));
  CHECK(is(2027, 10, 11, "スポーツの日") && is(2026, 11, 3, "文化の日") && is(2026, 11, 23, "勤労感謝の日"));
  CHECK(is(2025, 2, 23, "天皇誕生日") && is(2025, 2, 24, "振替休日"));
  CHECK(is(2025, 11, 23, "勤労感謝の日") && is(2025, 11, 24, "振替休日"));
  CHECK(is(2027, 2, 30, nullptr) && is(1990, 1, 1, nullptr) && is(2027, 13, 1, nullptr));
}

static void testWeather() {
  std::printf("[天気]\n");
  JsonDocument d;
  Weather w;
  CHECK(load(readFile("weather.json"), filterWeather, d) == Status::Ok);
  CHECK(parseWeather(d, w) == Status::Ok);
  CHECK(w.tempX10.ok && w.tempX10.v == 69);
  CHECK(w.humidity.ok && w.humidity.v == 54);
  CHECK(w.code.ok && w.code.v == 0 && w.night);
  CHECK(w.days.size() == 7);
  CHECK(w.days[0].day == jstDayIndex(2026, 12, 28) && w.days[6].day == jstDayIndex(2027, 1, 3));
  CHECK(w.days[0].tmaxX10.ok && w.days[0].tmaxX10.v == 96);
  CHECK(w.days[0].tminX10.ok && w.days[0].tminX10.v == -5);   // -0.5℃
  CHECK(w.days[5].tminX10.ok && w.days[5].tminX10.v == -18);  // -1.8℃
  CHECK(w.days[3].code.ok && w.days[3].code.v == 81 && w.days[3].pop.ok && w.days[3].pop.v == 93);

  auto parse = [](const std::string& text, Weather& o) {
    JsonDocument x;
    Status st = load(text, filterWeather, x);
    return st == Status::Ok ? parseWeather(x, o) : st;
  };
  // 項目が欠けても、ほかの項目は使う
  CHECK(parse("{\"current\":{\"temperature_2m\":\"x\",\"relative_humidity_2m\":140,\"weather_code\":3},"
              "\"daily\":{\"time\":[\"2026-12-28\",\"bad\",\"2026-12-30\"],\"weather_code\":[61,1,null],"
              "\"temperature_2m_max\":[999,1,5.25]}}", w) == Status::Ok);
  CHECK(!w.tempX10.ok && !w.humidity.ok && w.code.ok && w.code.v == 3 && !w.night);
  CHECK(w.days.size() == 2);  // 日付が読めない日は使わない
  CHECK(w.days[0].code.ok && w.days[0].code.v == 61 && !w.days[0].tmaxX10.ok && !w.days[0].tminX10.ok && !w.days[0].pop.ok);
  CHECK(w.days[1].day == jstDayIndex(2026, 12, 30) && !w.days[1].code.ok && w.days[1].tmaxX10.ok && w.days[1].tmaxX10.v == 53);
  // 枠が無いものは形式エラー
  for (const char* bad : {"{}", "[]", "null", "{\"current\":{}}", "{\"daily\":{\"time\":[\"2026-12-28\"]}}",
                          "{\"current\":{},\"daily\":{}}", "{\"current\":{},\"daily\":{\"time\":[]}}",
                          "{\"current\":{},\"daily\":{\"time\":[1,2]}}", "{\"current\":3,\"daily\":{\"time\":\"x\"}}",
                          "{\"current\":{},\"daily\":{\"time\":[\"2026-02-30\"]}}"}) {
    Weather x;
    x.days.resize(2);
    CHECK(parse(bad, x) == Status::FormatError);
    CHECK(x.days.empty() && !x.tempX10.ok);
  }
  // 日が多すぎても8日まで
  std::string many = "{\"current\":{},\"daily\":{\"time\":[";
  for (int i = 1; i <= 20; ++i) many += std::string(i > 1 ? "," : "") + "\"2027-01-" + (i < 10 ? "0" : "") + std::to_string(i) + "\"";
  CHECK(parse(many + "]}}", w) == Status::Ok && w.days.size() == 8);

  CHECK(skyOf(0) == Sky::Clear && skyOf(2) == Sky::Partly && skyOf(3) == Sky::Cloudy && skyOf(48) == Sky::Fog);
  CHECK(skyOf(51) == Sky::Rain && skyOf(65) == Sky::Rain && skyOf(81) == Sky::Rain);
  CHECK(skyOf(73) == Sky::Snow && skyOf(86) == Sky::Snow && skyOf(95) == Sky::Thunder && skyOf(99) == Sky::Thunder);
  CHECK(skyOf(4) == Sky::Unknown && skyOf(-1) == Sky::Unknown && skyOf(500) == Sky::Unknown);
  CHECK(std::string(skyName(Sky::Rain)) == "雨");

  // 取得先のアドレス。地域の番号がおかしければ東京にする
  CHECK(std::string(kCities[kDefaultCity].name) == "東京");
  CHECK(weatherUrl(kDefaultCity).find("latitude=35.69&longitude=139.69&") != std::string::npos);
  CHECK(weatherUrl(-1) == weatherUrl(kDefaultCity) && weatherUrl(47) == weatherUrl(kDefaultCity));
  CHECK(weatherUrl(46).find("latitude=26.21&longitude=127.68&") != std::string::npos);
  CHECK(weatherUrl(0).compare(0, 8, "https://") == 0 && weatherUrl(0).find(' ') == std::string::npos);
  for (int i = 0; i < kCityCount; ++i) {  // 日本の範囲に入っているか
    CHECK(kCities[i].lat > 24 && kCities[i].lat < 46 && kCities[i].lon > 122 && kCities[i].lon < 146);
    CHECK(kCities[i].name && kCities[i].name[0]);
  }
}

static void testEventNear() {
  std::printf("[日程から試合を探す]\n");
  JsonDocument d;
  CHECK(load(readFile("schedule.json"), filterEspnSchedule, d) == Status::Ok);
  std::vector<std::string> ids;
  CHECK(parseEspnFinishedIds(d, 1, ids) == Status::Ok);
  // 終わった試合のうち最新のものを、開始時刻から探し当てられるか
  int64_t when = 0;
  for (JsonVariantConst e : d["events"].as<JsonArrayConst>())
    if (std::string(e["id"] | "") == ids[0]) parseIsoUtc(e["date"] | "", when);
  CHECK(when > 0);
  std::string id;
  CHECK(parseEspnEventNear(d, when, id) == Status::Ok && id == ids[0]);
  CHECK(parseEspnEventNear(d, when + 3 * 3600, id) == Status::Ok && id == ids[0]);  // 開始時刻が少しずれていても
  CHECK(parseEspnEventNear(d, when - 20 * 86400 * 365LL, id) == Status::FormatError && id.empty());  // 近い試合が無い
  JsonDocument bad;
  CHECK(load("{}", filterEspnSchedule, bad) == Status::Ok);
  CHECK(parseEspnEventNear(bad, when, id) == Status::FormatError);
  CHECK(load("{\"events\":[1,null,{\"id\":\"5\"},{\"date\":\"x\"}]}", filterEspnSchedule, bad) == Status::Ok);
  CHECK(parseEspnEventNear(bad, when, id) == Status::FormatError && id.empty());
}

static void testLeaders() {
  std::printf("[選手の成績ランキング]\n");
  JsonDocument d;
  Leaders l;
  CHECK(load(readFile("leaders.json"), filterEspnLeaders, d) == Status::Ok);
  CHECK(parseEspnLeaders(d, l) == Status::Ok);
  CHECK(l.goals.size() == 50 && l.assists.size() == 50);
  CHECK(l.goals[0].name.ok && l.goals[0].name.v == "Erling Haaland");
  CHECK(l.goals[0].value.ok && l.goals[0].value.v == 16 && l.goals[0].teamEspnId == "382");
  CHECK(l.goals[0].teamAbbr.ok && l.goals[0].teamAbbr.v == "MNC");
  CHECK(l.goals[0].played.ok && l.goals[0].played.v == 17 && l.goals[0].goals.v == 16 && l.goals[0].assists.v == 1);
  CHECK(l.assists[0].value.ok && l.assists[0].value.v == 8 && l.assists[0].goals.ok && l.assists[0].goals.v == 3);
  for (size_t i = 1; i < l.goals.size(); ++i) CHECK(l.goals[i].value.v <= l.goals[i - 1].value.v);  // 多い順に並んでいる

  auto parse = [](const std::string& text, Leaders& o) {
    JsonDocument x;
    Status st = load(text, filterEspnLeaders, x);
    return st == Status::Ok ? parseEspnLeaders(x, o) : st;
  };
  // 項目が欠けても、ほかの項目は使う。名前の無い行は飛ばす
  CHECK(parse("{\"stats\":[{\"name\":\"goalsLeaders\",\"leaders\":[{\"value\":\"x\",\"athlete\":{\"displayName\":\"A\"}},"
              "{\"value\":3,\"athlete\":{}},{\"value\":2.0,\"athlete\":{\"displayName\":\"B\",\"team\":{\"id\":\"9\"},"
              "\"statistics\":[{\"name\":\"appearances\",\"value\":-4},{\"name\":\"goalAssists\",\"value\":1}]}}]}]}", l) == Status::Ok);
  CHECK(l.goals.size() == 2 && l.assists.empty());
  CHECK(!l.goals[0].value.ok && l.goals[0].teamEspnId.empty() && !l.goals[0].played.ok);
  CHECK(l.goals[1].value.ok && l.goals[1].value.v == 2 && l.goals[1].teamEspnId == "9" && !l.goals[1].played.ok && l.goals[1].assists.v == 1);
  for (const char* bad : {"{}", "[]", "null", "{\"stats\":{}}", "{\"stats\":[]}", "{\"stats\":[{\"name\":\"goalsLeaders\"}]}",
                          "{\"stats\":[{\"name\":\"x\",\"leaders\":[{\"athlete\":{\"displayName\":\"A\"}}]}]}",
                          "{\"stats\":[{\"name\":\"goalsLeaders\",\"leaders\":[1,null,{}]}]}"}) {
    Leaders x;
    x.goals.resize(1);
    CHECK(parse(bad, x) == Status::FormatError && x.goals.empty());
  }
}

static void testJma() {
  std::printf("[天気（気象庁）]\n");
  JsonDocument d;
  std::vector<DayWeather> days;
  CHECK(load(readFile("jma_forecast.json"), filterJmaForecast, d) == Status::Ok);
  CHECK(parseJmaForecast(d, 0, days) == Status::Ok);  // 新潟（下越）
  CHECK(days.size() == 8);
  CHECK(days[0].day == jstDayIndex(2026, 12, 30) && days[7].day == jstDayIndex(2027, 1, 6));
  CHECK(days[0].code.ok && days[0].code.v == 3);   // 200 くもり
  CHECK(days[0].pop.ok && days[0].pop.v == 20);    // 12時 20%、18時 10% の高い方
  CHECK(days[0].tmaxX10.ok && days[0].tmaxX10.v == 50 && !days[0].tminX10.ok);  // 当日の最低は最高と同じ値なので不明にする
  CHECK(days[1].code.v == 3 && days[1].pop.v == 60 && days[1].tminX10.v == 10 && days[1].tmaxX10.v == 100);  // 212 曇後一時雨
  CHECK(days[2].code.v == 71 && days[2].pop.v == 90 && days[2].tminX10.v == -10 && days[2].tmaxX10.v == 90);   // 407 雪。週間予報から
  CHECK(days[4].code.v == 3 && days[4].pop.v == 80 && days[4].tmaxX10.v == 40);  // 205

  // 都市が2番目の地域に入る県（さいたま = 南部）
  CHECK(load(readFile("jma_forecast_saitama.json"), filterJmaForecast, d) == Status::Ok);
  CHECK(parseJmaForecast(d, 1, days) == Status::Ok);
  CHECK(days[0].code.v == 2 && days[0].tmaxX10.v == 100);  // 111 晴後曇、さいたまの最高 10℃
  CHECK(days[1].tminX10.v == 20 && days[1].tmaxX10.v == 90 && days[1].pop.v == 70);
  CHECK(parseJmaForecast(d, 9, days) == Status::FormatError && days.empty());

  {  // 当日の欠けた最高・最低を、予備の値で埋める
    auto mk = [](int64_t day, int mx, int mn) {
      DayWeather w;
      w.day = day;
      if (mx != 999) w.tmaxX10.set(mx);
      if (mn != 999) w.tminX10.set(mn);
      return w;
    };
    const std::vector<DayWeather> bk = {mk(10, 83, 12), mk(11, 95, 20)};
    std::vector<DayWeather> v = {mk(10, 999, 999), mk(11, 100, 30), mk(12, 999, 999)};
    fillDayTemps(v, bk);
    CHECK(v[0].tmaxX10.ok && v[0].tmaxX10.v == 83 && v[0].tminX10.ok && v[0].tminX10.v == 12);  // 夕方: 両方とも埋まる
    CHECK(v[1].tmaxX10.v == 100 && v[1].tminX10.v == 30);  // すでにある値は変えない
    CHECK(!v[2].tmaxX10.ok && !v[2].tminX10.ok);           // 予備に無い日はそのまま
    v = {mk(10, 50, 999)};
    fillDayTemps(v, bk);
    CHECK(v[0].tmaxX10.v == 50 && v[0].tminX10.ok && v[0].tminX10.v == 12);  // 昼: 最低だけ埋まる
    v = {mk(10, 10, 999)};
    fillDayTemps(v, bk);
    CHECK(!v[0].tminX10.ok);  // 最高より高い最低は入れない
    v = {mk(10, 999, 90)};
    fillDayTemps(v, bk);
    CHECK(!v[0].tmaxX10.ok);  // 最低より低い最高は入れない
    fillDayTemps(v, {});
  }

  CHECK(jmaToWmo(100) == 0 && jmaToWmo(101) == 2 && jmaToWmo(111) == 2 && jmaToWmo(200) == 3 && jmaToWmo(212) == 3);
  CHECK(jmaToWmo(209) == 45 && jmaToWmo(300) == 61 && jmaToWmo(313) == 61 && jmaToWmo(400) == 71 && jmaToWmo(407) == 71);
  CHECK(jmaToWmo(350) == 95 && jmaToWmo(450) == 95 && jmaToWmo(99) == -1 && jmaToWmo(500) == -1 && jmaToWmo(0) == -1);
  for (int c : {0, 2, 3, 45, 61, 71, 95}) CHECK(skyOf(c) != Sky::Unknown);  // 直した番号は、どれも絵がある

  auto parse = [](const std::string& text, std::vector<DayWeather>& o) {
    JsonDocument x;
    Status st = load(text, filterJmaForecast, x);
    return st == Status::Ok ? parseJmaForecast(x, 0, o) : st;
  };
  for (const char* bad : {"{}", "[]", "null", "[1,2]", "[{\"timeSeries\":5}]", "[{\"timeSeries\":[{\"timeDefines\":[\"x\"],\"areas\":[{\"weatherCodes\":[\"100\"]}]}]}]",
                          "[{\"timeSeries\":[{\"timeDefines\":[\"2026-12-30T11:00:00+09:00\"],\"areas\":[{\"weatherCodes\":[\"abc\"]}]}]}]",
                          "[{\"timeSeries\":[{\"timeDefines\":[\"2026-12-30T11:00:00+09:00\"],\"areas\":[]}]}]"}) {
    std::vector<DayWeather> x(2);
    CHECK(parse(bad, x) == Status::FormatError && x.empty());
  }
  // 天気だけ読めれば、ほかが欠けていても使う
  CHECK(parse("[{\"timeSeries\":[{\"timeDefines\":[\"2026-12-30T11:00:00+09:00\"],\"areas\":[{\"weatherCodes\":[\"300\"]}]}]}]", days) == Status::Ok);
  CHECK(days.size() == 1 && days[0].code.v == 61 && !days[0].pop.ok && !days[0].tmaxX10.ok);

  CHECK(jmaForecastUrl(14) == "https://www.jma.go.jp/bosai/forecast/data/forecast/150000.json");  // 新潟
  CHECK(jmaForecastUrl(-1) == jmaForecastUrl(kDefaultCity) && jmaForecastUrl(kDefaultCity).find("130000") != std::string::npos);
  CHECK(std::string(kCities[10].name) == "さいたま" && kCities[10].area == 1 && std::string(kCities[34].name) == "山口" && kCities[34].area == 1);
  for (int i = 0; i < kCityCount; ++i) CHECK(std::strlen(kCities[i].jma) == 6 && kCities[i].area >= 0 && kCities[i].area <= 1);
}

static void testUpdateManifest() {
  std::printf("[更新情報]\n");
  const std::string sha = "00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF";
  std::string sig = sha + sha;  // 形式だけ確かめる（本物かどうかは本体が確かめる）
  auto make = [&](const std::string& version, const std::string& name, const std::string& url, const std::string& size,
                  const std::string& hash) {
    return "{\"version\":" + version + ",\"name\":" + name + ",\"url\":" + url + ",\"size\":" + size +
           ",\"sha256\":" + hash + ",\"sig\":\"" + sig + "\",\"extra\":[1,2,3]}";
  };
  const std::string okUrl = "\"https://example.com/fw/firmware.bin\"";
  auto parse = [&](const std::string& text, UpdateManifest& m) {
    JsonDocument d;
    Status st = load(text, filterUpdateManifest, d);
    return st == Status::Ok ? parseUpdateManifest(d, m) : st;
  };
  UpdateManifest m;
  CHECK(parse(make("2", "\"1.1.0\"", okUrl, "3265077", "\"" + sha + "\""), m) == Status::Ok);
  CHECK(m.version == 2 && m.name == "1.1.0" && m.size == 3265077);
  CHECK(m.url == "https://example.com/fw/firmware.bin");
  CHECK(m.sha256[0] == 0x00 && m.sha256[1] == 0x11 && m.sha256[15] == 0xff && m.sha256[31] == 0xff);
  // 1項目でもおかしければ、その更新は使わない
  const std::string h = "\"" + sha + "\"";
  const std::string bad[] = {
      make("0", "\"1.1.0\"", okUrl, "3265077", h),                               // 版の番号が0
      make("-3", "\"1.1.0\"", okUrl, "3265077", h),
      make("\"2\"", "\"1.1.0\"", okUrl, "3265077", h),                           // 数値でない
      make("2.5", "\"1.1.0\"", okUrl, "3265077", h),
      make("2", "110", okUrl, "3265077", h),                                       // 名前が文字列でない
      make("2", "\"\"", okUrl, "3265077", h),
      make("2", "\"1.1.0\"", "\"http://example.com/fw/firmware.bin\"", "3265077", h),  // https でない
      make("2", "\"1.1.0\"", "\"https://example.com/a b.bin\"", "3265077", h),         // 空白を含む
      make("2", "\"1.1.0\"", "\"ftp://example.com/firmware.bin\"", "3265077", h),
      make("2", "\"1.1.0\"", "null", "3265077", h),
      make("2", "\"1.1.0\"", okUrl, "1000", h),                                  // 小さすぎる
      make("2", "\"1.1.0\"", okUrl, "6553601", h),                               // 書き込み先に入らない
      make("2", "\"1.1.0\"", okUrl, "-1", h),
      make("2", "\"1.1.0\"", okUrl, "\"3265077\"", h),
      make("2", "\"1.1.0\"", okUrl, "3265077", "\"" + sha.substr(1) + "\""),       // 短い
      make("2", "\"1.1.0\"", okUrl, "3265077", "\"" + sha + "00\""),               // 長い
      make("2", "\"1.1.0\"", okUrl, "3265077", "\"g" + sha.substr(1) + "\""),      // 16進数でない
      make("2", "\"1.1.0\"", okUrl, "3265077", "null"),
      "[]", "null", "\"firmware\"", "{}", "{\"version\":2}", "{\"version\":2,\"name\":\"1.1.0\"",
  };
  for (const std::string& b : bad) {
    UpdateManifest x;
    CHECK(parse(b, x) == Status::FormatError);
    CHECK(x.version == 0 && x.url.empty());  // 失敗したら中身を残さない
  }
  // 署名が無い・短い・16進数でないものは使わない
  for (const std::string& badSig : {std::string(), sha, sha + sha + "00", "zz" + (sha + sha).substr(2)}) {
    sig = badSig;
    UpdateManifest x;
    CHECK(parse(make("2", "\"1.1.0\"", okUrl, "3265077", h), x) == Status::FormatError);
  }
  {
    UpdateManifest x;
    CHECK(parse("{\"version\":2,\"name\":\"1.1.0\",\"url\":" + okUrl + ",\"size\":3265077,\"sha256\":" + h + "}", x) ==
          Status::FormatError);
  }
  sig = sha + sha;
  CHECK(parse(make("2", "\"1.1.0\"", okUrl, "3265077", h), m) == Status::Ok);
  CHECK(m.sig[0] == 0x00 && m.sig[1] == 0x11 && m.sig[32] == 0x00 && m.sig[63] == 0xff);
  // 署名の対象: 版の番号・名前・大きさ・SHA-256（小文字）。置き場所は含めない
  CHECK(updateSigMessage(m) ==
        "pl-tab5-update-v1\n2\n1.1.0\n3265077\n00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n");
  CHECK(parse(make("2", "\"1.1.0\"", okUrl, "6553600", h), m) == Status::Ok);  // 上限ちょうど
  CHECK(parse(make("2", "\"1.1.0\"", okUrl, "262144", h), m) == Status::Ok);   // 下限ちょうど
}


// チームの画面: 先発の並び、直接対決、順位の推移、強さの棒
static void testTeamView() {
  JsonDocument d;
  TeamSheet sh;
  // アーセナル（4-3-3）: GK / LB CB CB RB / LM CM RM / LF F RF
  CHECK(load(readFile("summary.json"), filterEspnSheet, d) == Status::Ok);
  CHECK(parseEspnSheet(d, "359", sh) == Status::Ok);
  CHECK(sh.teamEspnId == "359" && sh.formation.ok && sh.formation.v == "4-3-3" && sh.players.size() == 11);
  CHECK(sh.opp.ok && sh.opp.v == "CRY" && sh.utc.ok);
  CHECK((sh.rows == std::vector<int>{1, 4, 3, 3}));
  auto at = [&](int row, int col) -> std::string {
    for (const SheetPlayer& p : sh.players)
      if (p.row == row && p.col == col) return p.name.ok ? p.name.v : std::string("?");
    return "";
  };
  CHECK(at(0, 0) == "Raya");
  CHECK(at(1, 0) == "Calafiori" && at(1, 1) == "Magalhães" && at(1, 2) == "Saliba" && at(1, 3) == "White");
  CHECK(at(2, 0) == "Merino" && at(2, 1) == "Rice" && at(2, 2) == "Ødegaard");
  CHECK(at(3, 0) == "Tzolis" && at(3, 1) == "Havertz" && at(3, 2) == "Dowman");
  CHECK(sh.players[0].jersey.ok && sh.players[0].jersey.v == "1" && !sh.players[0].id.empty());
  // クリスタル・パレス（3-4-2-1）: 2列目の4人、その前に2人、最前線に1人
  CHECK(parseEspnSheet(d, "384", sh) == Status::Ok);
  CHECK((sh.rows == std::vector<int>{1, 3, 4, 2, 1}));
  CHECK(at(1, 0) == "Canvot" && at(1, 1) == "Disasi" && at(1, 2) == "Richards");
  CHECK(at(2, 0) == "Mitchell" && at(2, 1) == "Kamada" && at(2, 2) == "Wharton" && at(2, 3) == "Khalaili");
  CHECK(at(3, 0) == "Pino" && at(3, 1) == "Osorio" && at(4, 0) == "Nketiah");
  CHECK(sh.opp.v == "ARS");
  // ほかのリーグの形
  CHECK(load(readFile("sa_summary.json"), filterEspnSheet, d) == Status::Ok && parseEspnSheet(d, "110", sh) == Status::Ok);
  CHECK((sh.rows == std::vector<int>{1, 3, 5, 2}));  // 3-5-2
  CHECK(at(2, 0) == "Dimarco" && at(2, 2) == "Çalhanoglu" && at(2, 4) == "Diouf");
  CHECK(load(readFile("fl1_summary.json"), filterEspnSheet, d) == Status::Ok && parseEspnSheet(d, "169", sh) == Status::Ok);
  CHECK((sh.rows == std::vector<int>{1, 4, 1, 4, 1}));  // 4-1-4-1
  CHECK(at(2, 0) == "Rongier" && at(4, 0) == "Lepaul");
  CHECK(parseEspnSheet(d, "160", sh) == Status::Ok && sh.players.size() == 11);  // 姓が無い選手は短い表記で補う
  for (const SheetPlayer& p : sh.players) CHECK(p.name.ok);
  CHECK(load(readFile("bl1_summary.json"), filterEspnSheet, d) == Status::Ok && parseEspnSheet(d, "132", sh) == Status::Ok);
  CHECK((sh.rows == std::vector<int>{1, 4, 2, 3, 1}));  // 4-2-3-1
  CHECK(at(2, 0) == "Pavlovic" && at(2, 1) == "Kimmich" && at(3, 1) == "Brown" && at(4, 0) == "Kane");
  CHECK(load(readFile("pd_summary.json"), filterEspnSheet, d) == Status::Ok && parseEspnSheet(d, "88", sh) == Status::Ok);
  CHECK((sh.rows == std::vector<int>{1, 4, 4, 2}));
  // 対象のチームがいない、枠が無い
  CHECK(parseEspnSheet(d, "999999", sh) == Status::FormatError && sh.players.empty());
  CHECK(parseEspnSheet(d, "", sh) == Status::FormatError);
  CHECK(load("{}", filterEspnSheet, d) == Status::Ok && parseEspnSheet(d, "88", sh) == Status::FormatError);
  CHECK(load("{\"rosters\":[{\"team\":{\"id\":\"88\"},\"roster\":[{\"starter\":false,\"jersey\":\"1\"}]}]}", filterEspnSheet, d) == Status::Ok &&
        parseEspnSheet(d, "88", sh) == Status::FormatError);
  // フォーメーションの数字と人数が合わないとき: ポジションの括りで列を作る
  {
    TeamSheet s;
    s.formation.set("4-4-2");
    const char* pos[] = {"G", "CD-L", "CD-R", "LB", "RB", "CM", "AM", "F"};  // 退場などで8人しか読めなかった場合
    for (const char* p : pos) {
      SheetPlayer sp;
      sp.pos = p;
      sp.name.set(p);
      s.players.push_back(sp);
    }
    layoutSheet(s);
    CHECK((s.rows == std::vector<int>{1, 4, 1, 1, 1}));
    s.formation.set("x-4-2");
    layoutSheet(s);
    CHECK((s.rows == std::vector<int>{1, 4, 1, 1, 1}));
    // GKがいない
    s.players.erase(s.players.begin());
    layoutSheet(s);
    CHECK((s.rows == std::vector<int>{0, 4, 1, 1, 1}) && s.players[0].row == 1);
    s.players.clear();
    layoutSheet(s);
    CHECK(s.rows.empty());
  }

  // 直接対決（アーセナルから見たクリスタル・パレス）
  HeadToHead h;
  CHECK(load(readFile("summary.json"), filterEspnH2H, d) == Status::Ok);
  CHECK(parseEspnH2H(d, "359", h) == Status::Ok);
  CHECK(h.oppEspnId == "384" && h.opp.ok && h.opp.v == "C Palace" && !h.nextHome && h.nextUtc.ok);
  CHECK(h.games.size() == 5);
  CHECK(h.games[0].home.v == "CRY" && h.games[0].hs.v == 1 && h.games[0].as.v == 2 && h.games[0].winner == 2);
  CHECK(h.games[0].utc.v > h.games[4].utc.v);
  CHECK(h.won == 4 && h.drawn == 1 && h.lost == 0);  // 1-1 からPK戦で勝った試合は勝ちに数える
  CHECK(parseEspnH2H(d, "384", h) == Status::Ok && h.oppEspnId == "359" && h.nextHome && h.won == 0 && h.drawn == 1 && h.lost == 4);
  CHECK(parseEspnH2H(d, "86", h) == Status::FormatError && h.games.empty());  // この試合に出ていないチーム
  CHECK(load("{}", filterEspnH2H, d) == Status::Ok && parseEspnH2H(d, "359", h) == Status::FormatError);
  // 過去の対戦が付いていない（初対戦）: 成功で0件
  const char* hdr = "{\"header\":{\"competitions\":[{\"date\":\"2027-01-02T17:30Z\",\"competitors\":["
                    "{\"homeAway\":\"home\",\"team\":{\"id\":\"89\",\"displayName\":\"Real Sociedad\"}},"
                    "{\"homeAway\":\"away\",\"team\":{\"id\":\"97\",\"displayName\":\"Osasuna\"}}]}]}";
  CHECK(load(std::string(hdr) + "}", filterEspnH2H, d) == Status::Ok && parseEspnH2H(d, "89", h) == Status::Ok);
  CHECK(h.games.empty() && h.nextHome && h.opp.v == "Osasuna" && h.won + h.drawn + h.lost == 0);
  // 別のチームどうしの試合や、得点の無い試合が混じっていても落ちない
  CHECK(load(std::string(hdr) + ",\"seasonseries\":[{\"type\":\"head-to-head\",\"events\":["
             "{\"date\":\"2026-05-01T17:00Z\",\"competitors\":[{\"homeAway\":\"home\",\"score\":\"2\",\"team\":{\"id\":\"97\",\"abbreviation\":\"OSA\"}},"
             "{\"homeAway\":\"away\",\"score\":\"0\",\"team\":{\"id\":\"89\",\"abbreviation\":\"RSO\"}}]},"
             "{\"date\":\"2026-04-01T17:00Z\",\"competitors\":[{\"homeAway\":\"home\",\"score\":\"2\",\"team\":{\"id\":\"1\"}},"
             "{\"homeAway\":\"away\",\"score\":\"0\",\"team\":{\"id\":\"89\"}}]},"
             "{\"date\":\"2026-03-01T17:00Z\",\"competitors\":[{\"homeAway\":\"home\",\"team\":{\"id\":\"89\"}},"
             "{\"homeAway\":\"away\",\"score\":\"x\",\"team\":{\"id\":\"97\"}}]},"
             "{\"competitors\":5},7]}]}", filterEspnH2H, d) == Status::Ok);
  CHECK(parseEspnH2H(d, "89", h) == Status::Ok && h.games.size() == 2 && h.lost == 1 && h.won == 0 && h.drawn == 0);
  CHECK(!h.games[1].hs.ok);

  // 次の試合のID
  std::string id;
  CHECK(!deserializeJson(d, "{\"events\":[{\"id\":\"3\",\"date\":\"2027-01-16T15:15Z\",\"competitions\":[{\"status\":{\"type\":{\"state\":\"pre\"}}}]},"
                            "{\"id\":\"1\",\"date\":\"2027-01-02T17:30Z\",\"competitions\":[{\"status\":{\"type\":{\"state\":\"pre\"}}}]},"
                            "{\"id\":\"9\",\"date\":\"2027-01-01T17:30Z\",\"competitions\":[{\"status\":{\"type\":{\"state\":\"post\"}}}]},"
                            "{\"id\":\"2\",\"date\":\"2027-01-10T13:00Z\"},{\"date\":\"2027-01-01T00:00Z\"},5]}"));
  int64_t t0 = 0;
  parseIsoUtc("2027-01-01T00:00Z", t0);
  CHECK(parseEspnNextId(d, t0, id) == Status::Ok && id == "1");
  CHECK(parseEspnNextId(d, t0 + 5 * 86400, id) == Status::Ok && id == "2");  // 過ぎた試合は飛ばす
  CHECK(parseEspnNextId(d, t0 + 30 * 86400, id) == Status::FormatError && id.empty());
  CHECK(!deserializeJson(d, "{}") && parseEspnNextId(d, t0, id) == Status::FormatError);

  // 順位の推移: 4チーム、3節
  auto mk = [](int md, int h, int a, int hs, int as, const char* st = "FINISHED") {
    Match m;
    m.matchday.set(md);
    m.homeId = h;
    m.awayId = a;
    m.status.set(st);
    if (hs >= 0) {
      m.hs.set(hs);
      m.as.set(as);
    }
    return m;
  };
  std::vector<Match> ms = {mk(1, 1, 2, 2, 0), mk(1, 3, 4, 1, 1), mk(2, 2, 3, 3, 0), mk(2, 4, 1, 1, 0),
                           mk(3, 1, 3, 0, 0), mk(3, 2, 4, -1, -1, "TIMED"), mk(4, 1, 2, -1, -1, "TIMED"), mk(4, 3, 4, -1, -1, "TIMED")};
  RankTrend tr;
  calcRankTrend(ms, tr);
  CHECK(tr.rounds == 3 && tr.teamIds.size() == 4);  // 第3節は半分終わっているので数える。第4節は数えない
  CHECK(tr.of(1) && (*tr.of(1) == std::vector<uint8_t>{1, 3, 1}));   // 勝ち点 3 → 3（得点2で3位）→ 4
  CHECK(tr.of(2) && (*tr.of(2) == std::vector<uint8_t>{4, 2, 3}));   // 0 → 3（得失点差は同じ+1、得点3で2位）→ 3
  CHECK(tr.of(4) && (*tr.of(4) == std::vector<uint8_t>{3, 1, 2}));   // 1 → 4 → 4（得失点差+1、得点2）
  CHECK(tr.of(3) && (*tr.of(3) == std::vector<uint8_t>{2, 4, 4}));
  CHECK(!tr.of(9));
  // 節の番号が無い、試合が無い
  for (Match& m : ms) m.matchday = OInt{};
  calcRankTrend(ms, tr);
  CHECK(tr.rounds == 0 && tr.teamIds.empty());
  calcRankTrend({}, tr);
  CHECK(tr.rounds == 0);
  // 実際の日程でも落ちず、順位が1〜チーム数に収まる
  std::vector<Match> real;
  CHECK(load(readFile("fd_matches.json"), filterFdMatches, d) == Status::Ok && parseFdMatches(d, real) == Status::Ok);
  calcRankTrend(real, tr);
  for (const auto& v : tr.pos)
    for (uint8_t x : v) CHECK(x >= 1 && x <= tr.teamIds.size());

  // 得点力と守備力
  Standings st;
  auto row = [&](int id, int played, int gf, int ga) {
    StandingRow r;
    r.teamId = id;
    r.played.set(played);
    r.gf.set(gf);
    r.ga.set(ga);
    st.rows.push_back(r);
  };
  row(1, 10, 30, 5);
  row(2, 10, 10, 25);
  row(3, 10, 20, 15);
  row(4, 0, 0, 0);
  TeamGauge g1 = calcGauge(st, 1), g2 = calcGauge(st, 2), g3 = calcGauge(st, 3);
  CHECK(g1.ok && g1.attack == 100 && g1.defense == 80 && g1.gfX10 == 30 && g1.gaX10 == 5);  // 失点は最多（2.5）の2割
  CHECK(g2.ok && g2.attack == 33 && g2.defense == 0 && g2.gfX10 == 10 && g2.gaX10 == 25);
  CHECK(g3.ok && g3.attack == 66 && g3.defense == 40);
  CHECK(!calcGauge(st, 4).ok && !calcGauge(st, 99).ok && !calcGauge(Standings{}, 1).ok);
}

// 試合のリプレイ: 位置つきの出来事
static void testCorner() {
  std::printf("[コーナーキックからのシュート]\n");
  const char* js = "{\"header\":{\"competitions\":[{\"competitors\":["
                   "{\"homeAway\":\"home\",\"score\":\"0\",\"team\":{\"id\":\"1\",\"displayName\":\"A\",\"abbreviation\":\"AAA\"}},"
                   "{\"homeAway\":\"away\",\"score\":\"0\",\"team\":{\"id\":\"2\",\"displayName\":\"B\",\"abbreviation\":\"BBB\"}}]}]},"
                   "\"commentary\":["
                   "{\"play\":{\"id\":\"1\",\"type\":{\"text\":\"Corner Awarded\"},\"text\":\"Corner, A. Conceded by X.\",\"clock\":{\"value\":600},"
                   "\"team\":{\"displayName\":\"A\"},\"fieldPositionX\":100.0,\"fieldPositionY\":31.5}},"
                   "{\"play\":{\"id\":\"2\",\"type\":{\"text\":\"Shot Off Target\"},\"clock\":{\"value\":630},\"team\":{\"displayName\":\"A\"},"
                   "\"text\":\"Attempt missed. P Q (A) header from the centre of the box is too high. Assisted by K L with a cross following a corner.\","
                   "\"participants\":[{\"athlete\":{\"displayName\":\"P Q\"}}],"
                   "\"fieldPositionX\":92.0,\"fieldPositionY\":48.0,\"fieldPosition2X\":100.0,\"fieldPosition2Y\":40.0}},"
                   "{\"play\":{\"id\":\"3\",\"type\":{\"text\":\"Shot Off Target\"},\"clock\":{\"value\":900},\"team\":{\"displayName\":\"B\"},"
                   "\"text\":\"Attempt missed. R S (B) right footed shot from outside the box. Assisted by T U.\","
                   "\"fieldPositionX\":75.0,\"fieldPositionY\":48.0,\"fieldPosition2X\":100.0,\"fieldPosition2Y\":40.0}}]}";
  JsonDocument d;
  MatchReplay r;
  CHECK(load(js, filterEspnRecap, d) == Status::Ok && parseEspnReplay(d, "1", r) == Status::Ok && r.plays.size() == 3);
  if (r.plays.size() == 3) {
    CHECK(r.plays[0].kind == PlayKind::Corner && r.plays[0].hasPos && r.plays[0].y == 315 && !r.plays[0].corner);
    CHECK(r.plays[1].corner && r.plays[1].who == "P Q" && r.plays[1].who2 == "K L");  // キッカーは説明文から
    CHECK(!r.plays[2].corner && r.plays[2].who2.empty());  // コーナーからでないシュートには付けない
  }
}

static void testSnaps() {
  std::printf("[試合中のスタッツの記録]\n");
  CHECK(clockSec("67'") == 67 * 60 && clockSec("45'+2'") == 47 * 60 && clockSec("0'") == 0);
  CHECK(clockSec("") == -1 && clockSec("HT") == -1 && clockSec("999'") == -1 && clockSec("-3'") == -1);
  MatchStats s;
  CHECK(snapLine(600, s).empty());  // 値が無ければ記録しない
  s.homeStat[0].set("58.9");
  s.awayStat[0].set("41.1");
  s.homeStat[4].set("120");
  s.awayStat[4].set("80");
  s.homeStat[5].set("100");
  s.awayStat[5].set("60");
  const std::string line = snapLine(600, s);
  CHECK(line == "600 589 411 120 80 100 60\n");
  CHECK(snapLine(-1, s).empty());
  StatSnap x;
  CHECK(parseSnapLine(line.c_str(), x) && x.t == 600 && x.possH == 589 && x.possA == 411 && x.passH == 120 && x.accA == 60);
  // 壊れた行は受け付けない
  CHECK(!parseSnapLine("", x) && !parseSnapLine(nullptr, x) && !parseSnapLine("600 589 411 120", x));
  CHECK(!parseSnapLine("600 5890 411 120 80 100 60", x) && !parseSnapLine("600 589 411 120 80 200 60", x));
  CHECK(!parseSnapLine("-5 589 411 120 80 100 60", x) && !parseSnapLine("abc", x));
}

static void testReplay() {
  JsonDocument d;
  MatchReplay r;
  CHECK(load(readFile("summary.json"), filterEspnRecap, d) == Status::Ok);
  CHECK(parseEspnReplay(d, "359", r) == Status::Ok);
  // 試合全体のスタッツ（支配率、パス、セーブ）も同じ通信から読める
  CHECK(r.homeStat[0].ok && r.awayStat[0].ok && r.homeStat[4].ok && r.awayStat[10].ok);
  CHECK(r.homeEspnId == "384" && r.awayEspnId == "359" && r.home.v == "CRY" && r.away.v == "ARS" && r.hs.v == 1 && r.as.v == 1);
  CHECK(r.plays.size() == 70);  // 72件のうち、キックオフとパスの2件は出さない（重複は1つにまとめる）
  int goals = 0, prev = -1, kinds[11] = {};
  for (const Play& p : r.plays) {
    CHECK(p.t > prev);  // 時刻は必ず前から順に増える
    prev = p.t;
    CHECK(p.side <= 1);
    kinds[static_cast<int>(p.kind)]++;
    if (p.hasPos) CHECK(p.x >= 0 && p.x <= 1000 && p.y >= 0 && p.y <= 1000);
    if (p.hasEnd) CHECK(p.hasPos && p.x2 >= 0 && p.x2 <= 1000);
    if (p.kind == PlayKind::Yellow || p.kind == PlayKind::Sub) CHECK(!p.hasPos);  // カードと交代に位置は無い
    if (p.kind == PlayKind::Goal) ++goals;
  }
  CHECK(goals == 2 && kinds[static_cast<int>(PlayKind::Foul)] == 26 && kinds[static_cast<int>(PlayKind::Corner)] == 10);
  CHECK(kinds[static_cast<int>(PlayKind::ShotOn)] == 6 && kinds[static_cast<int>(PlayKind::ShotOff)] == 3 &&
        kinds[static_cast<int>(PlayKind::ShotBlocked)] == 4 && kinds[static_cast<int>(PlayKind::Sub)] == 9);
  const Play* g1 = nullptr;
  const Play* g2 = nullptr;
  for (const Play& p : r.plays)
    if (p.kind == PlayKind::Goal) (g1 ? g2 : g1) = &p;
  CHECK(g1 && g1->side == 1 && g1->clock == "71'" && g1->who == "Kai Havertz" && g1->who2 == "Martin Ødegaard");
  CHECK(g1 && g1->hasEnd && g1->x == 879 && g1->y == 500 && g1->x2 == 1000 && g1->y2 == 460 && g1->goalY == 460 && g1->height == 0);
  CHECK(g1 && !g1->header && !g1->penalty && !g1->ownGoal);
  CHECK(g2 && g2->side == 0 && g2->clock == "80'" && g2->who == "Axel Disasi" && g2->header && g2->height == 2 && g2->t > g1->t);
  CHECK(r.half >= 2700 && r.half < 2800 && r.total > 5400 && r.total == prev + 60);
  // 両チームの先発と控え。交代の記録の名前と突き合わせられる
  CHECK(r.sheets[0].players.size() == 11 && r.sheets[1].players.size() == 11 && r.sheets[0].teamEspnId == "384" && r.sheets[1].teamEspnId == "359");
  CHECK(r.sheets[1].bench.size() >= 7 && r.sheets[1].rows.size() == 4);
  {
    int subs = 0, matched = 0;
    for (const Play& p : r.plays) {
      if (p.kind != PlayKind::Sub) continue;
      ++subs;
      bool in = false, outp = false;
      for (const SheetPlayer& b : r.sheets[p.side].bench) in = in || b.full == p.who;
      for (const SheetPlayer& s : r.sheets[p.side].players) outp = outp || s.full == p.who2;
      for (const SheetPlayer& b : r.sheets[p.side].bench) outp = outp || b.full == p.who2;  // 途中から入った選手がまた下がることもある
      if (in && outp) ++matched;
    }
    CHECK(subs == 9 && matched == 9);
    // 得点者も、その時点でピッチにいる選手の中に見つかる
    bool found = false;
    for (const SheetPlayer& s : r.sheets[1].players) found = found || s.full == "Kai Havertz";
    CHECK(found);
  }
  // 追加時間の出来事は値が止まるが、順番は保たれる
  CHECK(r.plays.back().clock.find("90'+") == 0 && r.plays.back().t > 5400);
  // 先発の並びも同じ絞り込みから読める（1回の通信で両方を作るため）
  TeamSheet sh;
  CHECK(parseEspnSheet(d, "359", sh) == Status::Ok && sh.players.size() == 11 && sh.rows.size() == 4);
  // ほかのリーグでも読める
  for (const char* f : {"pd_summary.json", "sa_summary.json", "bl1_summary.json", "fl1_summary.json"}) {
    CHECK(load(readFile(f), filterEspnRecap, d) == Status::Ok);
    const std::string hid = std::to_string(d["header"]["competitions"][0]["competitors"][0]["team"]["id"].as<long>());
    const std::string hid2 = d["header"]["competitions"][0]["competitors"][0]["team"]["id"] | "";
    CHECK(parseEspnReplay(d, hid2.empty() ? hid : hid2, r) == Status::Ok && r.plays.size() > 30);
    for (const Play& p : r.plays)
      if (p.kind == PlayKind::Goal || p.kind == PlayKind::ShotOn) CHECK(p.hasPos && p.hasEnd && p.x >= 500);  // シュートは必ず相手陣内
  }
  // この試合に出ていないチーム、枠が無い
  CHECK(parseEspnReplay(d, "999999", r) == Status::FormatError && r.plays.empty());
  CHECK(parseEspnReplay(d, "", r) == Status::FormatError);
  CHECK(load("{}", filterEspnRecap, d) == Status::Ok && parseEspnReplay(d, "1", r) == Status::FormatError);
  // 壊れた出来事が混じっていても、読めるものだけ残す
  const char* js = "{\"header\":{\"competitions\":[{\"competitors\":["
                   "{\"homeAway\":\"home\",\"score\":\"1\",\"team\":{\"id\":\"1\",\"displayName\":\"A\",\"abbreviation\":\"AAA\"}},"
                   "{\"homeAway\":\"away\",\"score\":\"0\",\"team\":{\"id\":\"2\",\"displayName\":\"B\",\"abbreviation\":\"BBB\"}}]}]},"
                   "\"commentary\":[5,{\"play\":7},{\"play\":{\"id\":\"x\"}},"
                   "{\"play\":{\"id\":\"10\",\"type\":{\"text\":\"Own Goal\"},\"clock\":{\"value\":600,\"displayValue\":\"10'\"},\"period\":{\"number\":1},"
                   "\"team\":{\"displayName\":\"A\"},\"participants\":[{\"athlete\":{\"displayName\":\"Z\"}}],"
                   "\"fieldPositionX\":90.0,\"fieldPositionY\":50.0,\"fieldPosition2X\":100.0,\"fieldPosition2Y\":51.0,\"goalPositionY\":51.0}},"
                   "{\"play\":{\"id\":\"10\",\"type\":{\"text\":\"Own Goal\"},\"clock\":{\"value\":600},\"team\":{\"displayName\":\"A\"}}},"  // 重複
                   "{\"play\":{\"id\":\"11\",\"type\":{\"text\":\"Shot On Target\"},\"clock\":{\"value\":700},\"team\":{\"displayName\":\"B\"},"
                   "\"fieldPositionX\":190.0,\"fieldPositionY\":50.0,\"fieldPosition2X\":100.0,\"fieldPosition2Y\":51.0}},"  // 範囲外
                   "{\"play\":{\"id\":\"12\",\"type\":{\"text\":\"Foul\"},\"clock\":{\"value\":650},\"team\":{\"displayName\":\"C\"}}},"  // 知らないチーム
                   "{\"play\":{\"id\":\"13\",\"type\":{\"text\":\"Foul\"},\"team\":{\"displayName\":\"B\"}}},"  // 時刻なし
                   "{\"play\":{\"id\":\"14\",\"type\":{\"text\":\"Penalty - Scored\"},\"clock\":{\"value\":650},\"period\":{\"number\":2},\"team\":{\"displayName\":\"B\"},"
                   "\"fieldPositionX\":\"88.5\",\"fieldPositionY\":50.0}}]}";
  CHECK(load(js, filterEspnRecap, d) == Status::Ok && parseEspnReplay(d, "2", r) == Status::Ok);
  CHECK(r.plays.size() == 3);
  CHECK(r.plays[0].kind == PlayKind::Goal && r.plays[0].ownGoal && r.plays[0].side == 0 && r.plays[0].who == "Z" && r.plays[0].hasEnd);
  CHECK(r.plays[1].kind == PlayKind::ShotOn && !r.plays[1].hasPos && !r.plays[1].hasEnd && r.plays[1].t == 700);
  CHECK(r.plays[2].kind == PlayKind::Goal && r.plays[2].penalty && !r.plays[2].hasPos && r.plays[2].t == 720);  // 文字列の座標は読まない。時刻が戻っても順番は保つ
  CHECK(r.half == 720 && r.total == 780);
}

int main(int argc, char** argv) {
  if (argc > 1) gDir = std::string(argv[1]) + "/";
  testHelpers();
  testRealEspn();
  testFd();
  testLeagues();
  testHolidays();
  testUpdateManifest();
  testJma();
  testLeaders();
  testEventNear();
  testWeather();
  testPartial();
  testDetailPos();
  testBackups();
  testCsv();
  testBroken();
  testTeamView();
  testReplay();
  testSnaps();
  testCorner();
  std::printf("\n%d 件の確認のうち %d 件が失敗\n", gCheck, gFail);
  return gFail ? 1 : 0;
}
