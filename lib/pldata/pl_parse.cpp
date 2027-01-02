#include "pl_parse.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace pl {

const StatDef kStatDefs[kStatCount] = {
    {"possessionPct", "支配率", "%"},
    {"totalShots", "シュート", ""},
    {"shotsOnTarget", "枠内シュート", ""},
    {"wonCorners", "コーナーキック", ""},
    {"totalPasses", "パス", ""},
    {"accuratePasses", "成功パス", ""},
    {"foulsCommitted", "ファウル", ""},
    {"offsides", "オフサイド", ""},
    {"yellowCards", "イエローカード", ""},
    {"redCards", "レッドカード", ""},
    {"saves", "セーブ", ""},
};

namespace {

const size_t kMaxStr = 64;
const size_t kMaxRows = 30;
const size_t kMaxMatches = 500;
const size_t kMaxPlayers = 60;
const size_t kMaxLive = 20;
const size_t kMaxEvents = 30;

// 長すぎる文字列を切る。UTF-8の文字の途中で切らない。
void clip(std::string& t) {
  if (t.size() <= kMaxStr) return;
  t.resize(kMaxStr);
  while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80) t.pop_back();
  if (!t.empty() && static_cast<unsigned char>(t.back()) >= 0xC0) t.pop_back();
}

void getStr(JsonVariantConst v, OStr& o) {
  if (!v.is<const char*>()) return;
  const char* s = v.as<const char*>();
  if (!s || !*s) return;
  std::string t(s);
  clip(t);
  if (!t.empty()) o.set(t);
}

// 数値、または数字だけの文字列を整数として読む。
bool toLong(JsonVariantConst v, long& out) {
  if (v.is<const char*>()) {
    const char* s = v.as<const char*>();
    if (!s || !*s || std::strlen(s) > 9) return false;
    char* e = nullptr;
    long x = std::strtol(s, &e, 10);
    if (!e || *e) return false;
    out = x;
    return true;
  }
  if (v.is<bool>()) return false;
  if (v.is<double>()) {
    double d = v.as<double>();
    if (!(d > -1e9 && d < 1e9)) return false;
    long x = static_cast<long>(d);
    if (static_cast<double>(x) != d) return false;
    out = x;
    return true;
  }
  return false;
}

void getInt(JsonVariantConst v, OInt& o, long lo, long hi) {
  long x;
  if (toLong(v, x) && x >= lo && x <= hi) o.set(static_cast<int>(x));
}

int getId(JsonVariantConst v) {
  long x;
  return (toLong(v, x) && x > 0 && x < 100000000) ? static_cast<int>(x) : 0;
}

// IDは数値のことも文字列のこともあるので、文字列にそろえる。
std::string getIdStr(JsonVariantConst v) {
  long x;
  if (toLong(v, x) && x > 0) return std::to_string(x);
  return std::string();
}

void getTime(JsonVariantConst v, OTime& o) {
  if (!v.is<const char*>()) return;
  int64_t t;
  if (parseIsoUtc(v.as<const char*>(), t)) o.set(t);
}

bool strEq(JsonVariantConst v, const char* s) {
  return v.is<const char*>() && v.as<const char*>() && !std::strcmp(v.as<const char*>(), s);
}

// 名前は短い表記を優先し、無ければ他の表記にフォールバックする。
void getName(JsonVariantConst team, OStr& o, const char* k1, const char* k2, const char* k3) {
  getStr(team[k1], o);
  if (!o.ok && k2) getStr(team[k2], o);
  if (!o.ok && k3) getStr(team[k3], o);
}

int64_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void parseEventList(JsonArrayConst arr, bool keyEvents, const std::string& homeId,
                    const std::string& awayId, std::vector<Event>& out) {
  if (arr.isNull()) return;
  for (JsonVariantConst d : arr) {
    if (out.size() >= kMaxEvents) break;
    const char* type = d["type"]["text"] | "";
    bool goal = d["scoringPlay"] | false;
    bool red = (d["redCard"] | false) || std::strstr(type, "Red Card") != nullptr;
    if (!goal && !red) continue;
    Event e;
    getStr(d["clock"]["displayValue"], e.clock);
    getStr(d["type"]["text"], e.type);
    if (keyEvents)
      getStr(d["participants"][0]["athlete"]["displayName"], e.who);
    else
      getStr(d["athletesInvolved"][0]["displayName"], e.who);
    std::string tid = getIdStr(d["team"]["id"]);
    if (!tid.empty()) {
      if (tid == homeId)
        e.side = 0;
      else if (tid == awayId)
        e.side = 1;
    }
    out.push_back(e);
  }
}

}  // namespace

// ---------------------------------------------------------------- 補助

bool parseIsoUtc(const char* s, int64_t& out) {
  if (!s) return false;
  int y, mo, d, h, mi, sec = 0;
  int n = 0;
  if (std::sscanf(s, "%4d-%2d-%2dT%2d:%2d%n", &y, &mo, &d, &h, &mi, &n) != 5 || n < 16) return false;
  if (s[n] == ':') {
    if (std::sscanf(s + n + 1, "%2d", &sec) != 1) return false;
  }
  if (y < 2000 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 ||
      mi > 59 || sec < 0 || sec > 60)
    return false;
  out = daysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec;
  return true;
}

std::string foldLatin(const std::string& s) {
  // U+00C0..U+00FF
  static const char kA[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTs"
                           "aaaaaaaceeeeiiiidnooooo/ouuuuyty";
  // U+0100..U+017F
  static const char kB[] = "AaAaAa" "CcCcCcCc" "DdDd" "EeEeEeEeEe" "GgGgGgGg" "HhHh" "IiIiIiIiIi"
                           "Ii" "Jj" "Kkk" "LlLlLlLlLl" "NnNnNnnNn" "OoOoOo" "Oo" "RrRrRr" "SsSsSsSs"
                           "TtTtTt" "UuUuUuUuUuUu" "Ww" "YyY" "ZzZzZz" "s";
  static_assert(sizeof(kA) == 65, "kA");
  static_assert(sizeof(kB) == 129, "kB");
  std::string o;
  o.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
      unsigned char c2 = static_cast<unsigned char>(s[i + 1]);
      if ((c2 & 0xC0) == 0x80) {
        unsigned cp = ((c & 0x1Fu) << 6) | (c2 & 0x3Fu);
        if (cp >= 0xC0 && cp <= 0xFF) {
          o.push_back(kA[cp - 0xC0]);
          ++i;
          continue;
        }
        if (cp >= 0x100 && cp <= 0x17F) {
          o.push_back(kB[cp - 0x100]);
          ++i;
          continue;
        }
      }
    }
    o.push_back(static_cast<char>(c));
  }
  return o;
}

std::string normName(const std::string& in) {
  std::string s = foldLatin(in);
  std::string out, tok;
  auto flush = [&]() {
    if (!tok.empty() && tok != "fc" && tok != "afc" && tok != "and") out += tok;
    tok.clear();
  };
  for (char ch : s) {
    unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x80 && std::isalnum(c))
      tok.push_back(static_cast<char>(std::tolower(c)));
    else
      flush();
  }
  flush();
  return out;
}

std::string fmtJst(int64_t epoch, int kind) {
  static const char* kWd[7] = {"日", "月", "火", "水", "木", "金", "土"};
  int64_t t = epoch + 9 * 3600;
  int64_t days = t / 86400;
  int rem = static_cast<int>(t % 86400);
  if (rem < 0) {
    rem += 86400;
    --days;
  }
  int wd = static_cast<int>(((days % 7) + 11) % 7);  // 1970-01-01は木曜
  // 日数から年月日へ
  int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  char buf[48];
  int hh = rem / 3600, mm = (rem % 3600) / 60;
  if (kind == 1)
    std::snprintf(buf, sizeof buf, "%02d:%02d", hh, mm);
  else if (kind == 2)
    std::snprintf(buf, sizeof buf, "%u/%u(%s)", m, d, kWd[wd]);
  else
    std::snprintf(buf, sizeof buf, "%u/%u(%s) %02d:%02d", m, d, kWd[wd], hh, mm);
  return buf;
}

void jstYmd(int64_t epoch, int& y, int& m, int& d, int& wd) {
  int64_t days = jstDayOf(epoch);
  wd = static_cast<int>(((days % 7) + 11) % 7);
  int64_t z = days + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
  m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
  y = static_cast<int>(static_cast<int64_t>(yoe) + era * 400 + (m <= 2 ? 1 : 0));
}

int64_t jstDayOf(int64_t epoch) {
  int64_t t = epoch + 9 * 3600;
  int64_t days = t / 86400;
  if (t % 86400 < 0) --days;
  return days;
}

int daysInMonth(int y, int m) {
  static const int k[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
  return (m >= 1 && m <= 12) ? k[m - 1] : 30;
}

int64_t jstDayIndex(int y, int m, int d) {
  while (m < 1) { m += 12; --y; }
  while (m > 12) { m -= 12; ++y; }
  return daysFromCivil(y, m, 1) + (d - 1);
}

// チーム名を比較用の単語に分ける。クラブの種別を表す語（FC, CF, Calcio など）と数字は捨て、
// 言語による表記の違い（Köln / Cologne など）はそろえる。
static std::vector<std::string> nameTokens(const std::string& in) {
  static const char* const kStop[] = {"fc",  "afc", "cf",  "ac",  "as",  "sc",    "ss",  "ssc", "us",    "ud",  "cd",
                                      "ca",  "rc",  "rcd", "sv",  "fsv", "tsg",   "vfl", "vfb", "bc",    "cfc", "acf",
                                      "aj",  "es",  "ogc", "osc", "sco", "calcio", "club", "de",  "del",  "la",  "and"};
  static const char* const kAlias[][2] = {{"koln", "cologne"},   {"munchen", "munich"}, {"hamburger", "hamburg"},
                                          {"lyonnais", "lyon"},  {"brestois", "brest"}, {"atleti", "atletico"},
                                          {"inter", "internazionale"}};
  const std::string s = foldLatin(in);
  std::vector<std::string> out;
  std::string tok;
  auto flush = [&]() {
    bool keep = !tok.empty();
    bool digits = keep;
    for (char c : tok)
      if (!std::isdigit(static_cast<unsigned char>(c))) digits = false;
    if (digits) keep = false;
    for (const char* st : kStop)
      if (tok == st) keep = false;
    if (keep) {
      for (const auto& a : kAlias)
        if (tok == a[0]) tok = a[1];
      bool dup = false;
      for (const std::string& o : out)
        if (o == tok) dup = true;
      if (!dup) out.push_back(tok);
    }
    tok.clear();
  };
  for (char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x80 && std::isalnum(c))
      tok.push_back(static_cast<char>(std::tolower(c)));
    else
      flush();
  }
  flush();
  std::sort(out.begin(), out.end());
  return out;
}
// a の単語がすべて b に含まれるか（どちらも並べ替え済み）
static bool tokensWithin(const std::vector<std::string>& a, const std::vector<std::string>& b) {
  return !a.empty() && std::includes(b.begin(), b.end(), a.begin(), a.end());
}

int mapEspnIds(std::vector<Team>& teams, const std::vector<EspnTeam>& espn) {
  int n = 0;
  std::vector<bool> used(espn.size(), false);
  auto take = [&](Team& t, size_t i) {
    t.espnId = espn[i].id;
    t.espnAbbr = espn[i].abbr;
    used[i] = true;
    ++n;
  };
  for (Team& t : teams) {
    t.espnId.clear();
    t.espnAbbr.clear();
  }
  // 1巡目: 名前がそのまま一致（FC・記号の違いは無視）
  for (Team& t : teams) {
    const std::string a = normName(t.name), b = normName(t.shortName);
    for (size_t i = 0; i < espn.size(); ++i) {
      if (used[i]) continue;
      const std::string c = normName(espn[i].name), d = normName(espn[i].shortName);
      if ((!a.empty() && (a == c || a == d)) || (!b.empty() && (b == c || b == d))) {
        take(t, i);
        break;
      }
    }
  }
  // 2巡目: 単語の組が一致（"Club Atlético de Madrid" と "Atlético Madrid" など）
  for (Team& t : teams) {
    if (!t.espnId.empty()) continue;
    const auto a = nameTokens(t.name), b = nameTokens(t.shortName);
    for (size_t i = 0; i < espn.size(); ++i) {
      if (used[i]) continue;
      const auto c = nameTokens(espn[i].name), d = nameTokens(espn[i].shortName);
      if ((!a.empty() && (a == c || a == d)) || (!b.empty() && (b == c || b == d))) {
        take(t, i);
        break;
      }
    }
  }
  // 3巡目: 一方の単語がもう一方に含まれ、候補が1つだけ（"Real Betis Balompié" と "Real Betis" など）
  for (Team& t : teams) {
    if (!t.espnId.empty()) continue;
    const auto a = nameTokens(t.name), b = nameTokens(t.shortName);
    int hit = -1, hits = 0;
    for (size_t i = 0; i < espn.size(); ++i) {
      if (used[i]) continue;
      const auto c = nameTokens(espn[i].name), d = nameTokens(espn[i].shortName);
      if (tokensWithin(c, a) || tokensWithin(a, c) || tokensWithin(d, a) || tokensWithin(b, c) || tokensWithin(c, b)) {
        hit = static_cast<int>(i);
        ++hits;
      }
    }
    if (hits == 1) take(t, static_cast<size_t>(hit));
  }
  // 4巡目: 3文字の略称が一致
  for (Team& t : teams) {
    if (!t.espnId.empty() || t.tla.empty()) continue;
    for (size_t i = 0; i < espn.size(); ++i)
      if (!used[i] && espn[i].abbr == t.tla) {
        take(t, i);
        break;
      }
  }
  return n;
}

// ---------------------------------------------------------------- リーグと暦
// 順位表の色分けは標準的な出場枠。フランスの4位はチャンピオンズリーグ予選。
const League kLeagues[kLeagueCount] = {
    {"PL", "eng.1", "プレミアリーグ", "プレミア", 20, 4, 5, 0, 0, 18, true},
    {"PD", "esp.1", "ラ・リーガ", "ラ・リーガ", 20, 4, 5, 6, 0, 18, false},
    {"BL1", "ger.1", "ブンデスリーガ", "ブンデス", 18, 4, 5, 6, 16, 17, false},
    {"SA", "ita.1", "セリエA", "セリエA", 20, 4, 5, 6, 0, 18, false},
    {"FL1", "fra.1", "リーグ・アン", "リーグ・アン", 18, 4, 5, 6, 16, 17, false},
};

int weekdayOf(int64_t dayIndex) { return static_cast<int>(((dayIndex % 7) + 11) % 7); }  // 1970-01-01は木曜

// 振替休日と国民の休日を除いた祝日
static const char* baseHoliday(int y, int m, int d) {
  auto nthMonday = [&](int n) {  // その月の第n月曜日か
    return weekdayOf(jstDayIndex(y, m, d)) == 1 && (d - 1) / 7 == n - 1;
  };
  const int k = y - 1980;
  const int spring = static_cast<int>(20.8431 + 0.242194 * k) - k / 4;
  const int autumn = static_cast<int>(23.2488 + 0.242194 * k) - k / 4;
  switch (m) {
    case 1:
      if (d == 1) return "元日";
      if (nthMonday(2)) return "成人の日";
      break;
    case 2:
      if (d == 11) return "建国記念の日";
      if (d == 23) return "天皇誕生日";
      break;
    case 3:
      if (d == spring) return "春分の日";
      break;
    case 4:
      if (d == 29) return "昭和の日";
      break;
    case 5:
      if (d == 3) return "憲法記念日";
      if (d == 4) return "みどりの日";
      if (d == 5) return "こどもの日";
      break;
    case 7:
      if (nthMonday(3)) return "海の日";
      break;
    case 8:
      if (d == 11) return "山の日";
      break;
    case 9:
      if (nthMonday(3)) return "敬老の日";
      if (d == autumn) return "秋分の日";
      break;
    case 10:
      if (nthMonday(2)) return "スポーツの日";
      break;
    case 11:
      if (d == 3) return "文化の日";
      if (d == 23) return "勤労感謝の日";
      break;
  }
  return nullptr;
}

const char* jpHoliday(int y, int m, int d) {
  if (y < 2000 || y > 2099 || m < 1 || m > 12 || d < 1 || d > daysInMonth(y, m)) return nullptr;
  if (const char* h = baseHoliday(y, m, d)) return h;
  auto baseAt = [](int64_t day) {
    int yy, mm, dd, wd;
    jstYmd(day * 86400 - 9 * 3600, yy, mm, dd, wd);
    return baseHoliday(yy, mm, dd) != nullptr;
  };
  const int64_t day = jstDayIndex(y, m, d);
  // 振替休日: 祝日が日曜なら、その後の最初の「祝日でない日」が休みになる
  for (int64_t p = day - 1; p >= day - 6 && baseAt(p); --p)
    if (weekdayOf(p) == 0) return "振替休日";
  // 国民の休日: 前日と翌日が祝日の平日
  if (weekdayOf(day) != 0 && baseAt(day - 1) && baseAt(day + 1)) return "国民の休日";
  return nullptr;
}

// ---------------------------------------------------------------- フィルター

void filterFdStandings(JsonDocument& f) {
  f["season"]["currentMatchday"] = true;
  JsonObject s = f["standings"][0].to<JsonObject>();
  s["type"] = true;
  JsonObject r = s["table"][0].to<JsonObject>();
  for (const char* k : {"position", "playedGames", "won", "draw", "lost", "points", "goalsFor",
                        "goalsAgainst", "goalDifference"})
    r[k] = true;
  for (const char* k : {"id", "name", "shortName"}) r["team"][k] = true;
}

void filterFdMatches(JsonDocument& f) {
  JsonObject m = f["matches"][0].to<JsonObject>();
  for (const char* k : {"id", "utcDate", "status", "matchday"}) m[k] = true;
  for (const char* side : {"homeTeam", "awayTeam"})
    for (const char* k : {"id", "name", "shortName"}) m[side][k] = true;
  m["score"]["fullTime"] = true;
}

void filterFdTeams(JsonDocument& f) {
  JsonObject t = f["teams"][0].to<JsonObject>();
  for (const char* k : {"id", "name", "shortName", "tla", "crest"}) t[k] = true;
}

void filterEspnTeams(JsonDocument& f) {
  JsonObject t = f["sports"][0]["leagues"][0]["teams"][0]["team"].to<JsonObject>();
  for (const char* k : {"id", "displayName", "shortDisplayName", "abbreviation"}) t[k] = true;
}

void filterEspnRoster(JsonDocument& f) {
  JsonObject a = f["athletes"][0].to<JsonObject>();
  for (const char* k : {"id", "displayName", "jersey", "age", "citizenship", "dateOfBirth"}) a[k] = true;
  a["position"]["abbreviation"] = true;
  a["position"]["displayName"] = true;
  a["height"] = true;  // インチ
  a["weight"] = true;  // ポンド
  JsonObject st = a["statistics"]["splits"]["categories"][0]["stats"][0].to<JsonObject>();
  st["name"] = true;
  st["value"] = true;
}

void filterEspnBio(JsonDocument& f) {
  JsonObject t = f["teamHistory"][0].to<JsonObject>();
  for (const char* k : {"displayName", "seasons", "slug"}) t[k] = true;
}

void filterEspnSchedule(JsonDocument& f) {
  JsonObject e = f["events"][0].to<JsonObject>();
  e["id"] = true;
  e["date"] = true;
  e["competitions"][0]["status"]["type"]["state"] = true;
}

void filterEspnSummary(JsonDocument& f) {
  JsonObject c = f["header"]["competitions"][0].to<JsonObject>();
  c["date"] = true;
  JsonObject t = c["competitors"][0].to<JsonObject>();
  t["homeAway"] = true;
  t["score"] = true;
  for (const char* k : {"id", "displayName", "shortDisplayName", "abbreviation"}) t["team"][k] = true;
  JsonObject b = f["boxscore"]["teams"][0].to<JsonObject>();
  b["homeAway"] = true;
  b["team"]["id"] = true;
  b["statistics"][0]["name"] = true;
  b["statistics"][0]["displayValue"] = true;
  JsonObject k = f["keyEvents"][0].to<JsonObject>();
  k["type"]["text"] = true;
  k["clock"]["displayValue"] = true;
  k["scoringPlay"] = true;
  k["team"]["id"] = true;
  k["participants"][0]["athlete"]["displayName"] = true;
}

void filterEspnScoreboard(JsonDocument& f) {
  JsonObject e = f["events"][0].to<JsonObject>();
  e["id"] = true;
  e["date"] = true;
  e["status"]["displayClock"] = true;
  e["status"]["type"]["state"] = true;
  e["status"]["type"]["shortDetail"] = true;
  JsonObject c = e["competitions"][0].to<JsonObject>();
  JsonObject t = c["competitors"][0].to<JsonObject>();
  t["homeAway"] = true;
  t["score"] = true;
  for (const char* k : {"id", "displayName", "shortDisplayName", "abbreviation"}) t["team"][k] = true;
  JsonObject d = c["details"][0].to<JsonObject>();
  d["type"]["text"] = true;
  d["clock"]["displayValue"] = true;
  d["team"]["id"] = true;
  d["scoringPlay"] = true;
  d["redCard"] = true;
  d["athletesInvolved"][0]["displayName"] = true;
}

// ---------------------------------------------------------------- football-data.org

Status parseFdStandings(JsonVariantConst root, Standings& out) {
  out = Standings{};
  JsonArrayConst sts = root["standings"].as<JsonArrayConst>();
  if (sts.isNull()) return Status::FormatError;
  JsonArrayConst table;
  for (JsonVariantConst s : sts) {
    JsonArrayConst tb = s["table"].as<JsonArrayConst>();
    if (tb.isNull()) continue;
    bool total = strEq(s["type"], "TOTAL");
    if (total || table.isNull()) table = tb;
    if (total) break;
  }
  if (table.isNull() || table.size() == 0) return Status::FormatError;
  getInt(root["season"]["currentMatchday"], out.matchday, 1, 60);
  for (JsonVariantConst r : table) {
    if (out.rows.size() >= kMaxRows) break;
    if (!r.is<JsonObjectConst>()) continue;
    StandingRow x;
    x.teamId = getId(r["team"]["id"]);
    getName(r["team"], x.team, "shortName", "name", nullptr);
    getInt(r["position"], x.pos, 1, 40);
    getInt(r["playedGames"], x.played, 0, 99);
    getInt(r["won"], x.won, 0, 99);
    getInt(r["draw"], x.draw, 0, 99);
    getInt(r["lost"], x.lost, 0, 99);
    getInt(r["goalsFor"], x.gf, 0, 999);
    getInt(r["goalsAgainst"], x.ga, 0, 999);
    getInt(r["goalDifference"], x.gd, -999, 999);
    getInt(r["points"], x.pts, -99, 200);
    out.rows.push_back(x);
  }
  return out.rows.empty() ? Status::FormatError : Status::Ok;
}

Status parseFdMatches(JsonVariantConst root, std::vector<Match>& out) {
  out.clear();
  JsonArrayConst arr = root["matches"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  for (JsonVariantConst m : arr) {
    if (out.size() >= kMaxMatches) break;
    if (!m.is<JsonObjectConst>()) continue;
    Match x;
    x.id = getId(m["id"]);
    getInt(m["matchday"], x.matchday, 1, 60);
    getTime(m["utcDate"], x.utc);
    getStr(m["status"], x.status);
    x.homeId = getId(m["homeTeam"]["id"]);
    x.awayId = getId(m["awayTeam"]["id"]);
    getName(m["homeTeam"], x.home, "shortName", "name", nullptr);
    getName(m["awayTeam"], x.away, "shortName", "name", nullptr);
    getInt(m["score"]["fullTime"]["home"], x.hs, 0, 99);
    getInt(m["score"]["fullTime"]["away"], x.as, 0, 99);
    out.push_back(x);
  }
  return Status::Ok;
}

Status parseFdTeams(JsonVariantConst root, std::vector<Team>& out) {
  out.clear();
  JsonArrayConst arr = root["teams"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  for (JsonVariantConst t : arr) {
    if (out.size() >= kMaxRows) break;
    Team x;
    x.id = getId(t["id"]);
    OStr name, shortName, tla;
    getStr(t["name"], name);
    getStr(t["shortName"], shortName);
    getStr(t["tla"], tla);
    if (!x.id || (!name.ok && !shortName.ok)) continue;  // 識別できないチームは一覧に出さない
    x.name = name.ok ? name.v : shortName.v;
    x.shortName = shortName.ok ? shortName.v : name.v;
    x.tla = tla.v;
    // アイコンはPNGのみ扱える（SVGは描画できない）
    OStr crest;
    getStr(t["crest"], crest);
    if (crest.ok && crest.v.size() > 12 && crest.v.compare(0, 8, "https://") == 0 &&
        crest.v.compare(crest.v.size() - 4, 4, ".png") == 0)
      x.crest = crest.v;
    out.push_back(x);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

// ---------------------------------------------------------------- ESPN

Status parseEspnTeams(JsonVariantConst root, std::vector<EspnTeam>& out) {
  out.clear();
  JsonArrayConst arr = root["sports"][0]["leagues"][0]["teams"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  for (JsonVariantConst w : arr) {
    if (out.size() >= kMaxRows) break;
    JsonVariantConst t = w["team"];
    EspnTeam x;
    x.id = getIdStr(t["id"]);
    OStr name, shortName, abbr;
    getStr(t["displayName"], name);
    getStr(t["shortDisplayName"], shortName);
    getStr(t["abbreviation"], abbr);
    if (x.id.empty() || !name.ok) continue;
    x.name = name.v;
    x.shortName = shortName.v;
    x.abbr = abbr.v;
    out.push_back(x);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

Status parseEspnRoster(JsonVariantConst root, std::vector<Player>& out) {
  out.clear();
  JsonArrayConst arr = root["athletes"].as<JsonArrayConst>();
  if (arr.isNull() || arr.size() == 0) return Status::FormatError;
  for (JsonVariantConst a : arr) {
    if (out.size() >= kMaxPlayers) break;
    if (!a.is<JsonObjectConst>()) continue;
    Player p;
    p.id = getIdStr(a["id"]);
    getStr(a["displayName"], p.name);
    getStr(a["jersey"], p.jersey);
    getStr(a["citizenship"], p.nation);
    getInt(a["age"], p.age, 14, 60);
    // 生年月日は "1994-10-03T07:00Z" の形で届くので、日付の部分だけ使う
    if (a["dateOfBirth"].is<const char*>()) {
      const std::string b = std::string(a["dateOfBirth"].as<const char*>()).substr(0, 10);
      int tmp;
      if (ageFromBirth(b.c_str(), 30000, tmp) || b.size() == 10) {
        int y, mo, dd;
        if (std::sscanf(b.c_str(), "%4d-%2d-%2d", &y, &mo, &dd) == 3 && y >= 1950 && y <= 2100 && mo >= 1 && mo <= 12 &&
            dd >= 1 && dd <= 31 && b[4] == '-' && b[7] == '-')
          p.birth.set(b);
      }
    }
    const char* ab = a["position"]["abbreviation"] | "";
    if (!std::strcmp(ab, "G"))
      p.pos.set("GK");
    else if (!std::strcmp(ab, "D"))
      p.pos.set("DF");
    else if (!std::strcmp(ab, "M"))
      p.pos.set("MF");
    else if (!std::strcmp(ab, "F"))
      p.pos.set("FW");
    else
      getStr(a["position"]["displayName"], p.pos);
    // 身長はインチ、体重はポンドで届く。四捨五入してセンチとキロにする
    if (a["height"].is<double>()) {
      const double in = a["height"].as<double>();
      if (in >= 55 && in <= 90) p.heightCm.set(static_cast<int>(in * 2.54 + 0.5));
    }
    if (a["weight"].is<double>()) {
      const double lb = a["weight"].as<double>();
      if (lb >= 90 && lb <= 290) p.weightKg.set(static_cast<int>(lb * 0.45359237 + 0.5));
    }
    for (JsonVariantConst c : a["statistics"]["splits"]["categories"].as<JsonArrayConst>())
      for (JsonVariantConst s : c["stats"].as<JsonArrayConst>()) {
        const char* n = s["name"] | "";
        OInt* dst = !std::strcmp(n, "appearances") ? &p.apps
                    : !std::strcmp(n, "subIns") ? &p.subIns
                    : !std::strcmp(n, "totalGoals") ? &p.goals
                    : !std::strcmp(n, "goalAssists") ? &p.assists
                    : !std::strcmp(n, "totalShots") ? &p.shots
                    : !std::strcmp(n, "shotsOnTarget") ? &p.shotsOn
                    : !std::strcmp(n, "yellowCards") ? &p.yellow
                    : !std::strcmp(n, "redCards") ? &p.red
                    : !std::strcmp(n, "saves") ? &p.saves
                    : !std::strcmp(n, "goalsConceded") ? &p.conceded
                    : nullptr;
        if (dst) getInt(s["value"], *dst, 0, 999);
      }
    out.push_back(p);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

std::string fmtSeasons(const std::string& s) {
  // "2016-2017, 2018-2020" → "2016〜2017, 2018〜2020"、"2020-CURRENT" → "2020〜現在"、"2016-2016" → "2016"
  std::string out;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t end = s.find(',', pos);
    if (end == std::string::npos) end = s.size();
    std::string part = s.substr(pos, end - pos);
    while (!part.empty() && part.front() == ' ') part.erase(part.begin());
    while (!part.empty() && part.back() == ' ') part.pop_back();
    pos = end + 1;
    if (part.empty()) continue;
    const size_t dash = part.find('-');
    std::string a = part.substr(0, dash), b = dash == std::string::npos ? std::string() : part.substr(dash + 1);
    if (b == "CURRENT") b = "現在";
    if (!out.empty()) out += ", ";
    out += (b.empty() || a == b) ? a : a + "〜" + b;
  }
  return out;
}

std::string espnBioUrl(const char* league, const std::string& playerId) {
  return std::string("https://site.web.api.espn.com/apis/common/v3/sports/soccer/") + league + "/athletes/" + playerId + "/bio";
}

Status parseEspnBio(JsonVariantConst root, PlayerBio& out) {
  out.history.clear();
  if (!root.is<JsonObjectConst>()) return Status::FormatError;
  if (root["teamHistory"].isNull()) return Status::Ok;  // 所属歴の記録が無い選手
  JsonArrayConst arr = root["teamHistory"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  for (JsonVariantConst t : arr) {
    if (out.history.size() >= kMaxStints) break;
    OStr name, seasons;
    getStr(t["displayName"], name);
    getStr(t["seasons"], seasons);
    if (!name.ok) continue;
    Stint st;
    st.team = name.v;
    if (seasons.ok) {
      st.current = seasons.v.find("CURRENT") != std::string::npos;
      st.seasons = fmtSeasons(seasons.v);
    }
    // 代表チームの slug は国の記号だけ（"bra"）か、年代別なら "esp.u21" の形。
    // クラブは "eng.arsenal" や "real_sociedad_de_ftbol_ii" のように、それより長い名前が入る
    const std::string slug = t["slug"] | "";
    const size_t dot = slug.find('.');
    const std::string head = slug.substr(0, dot), tail = dot == std::string::npos ? std::string() : slug.substr(dot + 1);
    bool code = head.size() >= 2 && head.size() <= 4;
    for (char ch : head) code = code && ch >= 'a' && ch <= 'z';
    bool youth = tail.size() >= 2 && tail.size() <= 3 && tail[0] == 'u';
    for (size_t i = 1; i < tail.size(); ++i) youth = youth && std::isdigit(static_cast<unsigned char>(tail[i]));
    st.national = code && (dot == std::string::npos || youth);
    out.history.push_back(st);
  }
  return Status::Ok;
}

Status parseEspnFinishedIds(JsonVariantConst root, size_t n, std::vector<std::string>& ids) {
  ids.clear();
  JsonArrayConst arr = root["events"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  std::vector<std::pair<int64_t, std::string>> done;
  for (JsonVariantConst e : arr) {
    if (done.size() >= kMaxMatches) break;
    if (!strEq(e["competitions"][0]["status"]["type"]["state"], "post")) continue;
    std::string id = getIdStr(e["id"]);
    OTime t;
    getTime(e["date"], t);
    if (id.empty() || !t.ok) continue;
    done.emplace_back(t.v, id);
  }
  std::sort(done.begin(), done.end(), [](const std::pair<int64_t, std::string>& a, const std::pair<int64_t, std::string>& b) {
    return a.first > b.first;
  });
  for (size_t i = 0; i < done.size() && i < n; ++i) ids.push_back(done[i].second);
  return ids.empty() ? Status::FormatError : Status::Ok;
}

Status parseEspnLastFinished(JsonVariantConst root, std::string& eventId) {
  eventId.clear();
  std::vector<std::string> ids;
  Status st = parseEspnFinishedIds(root, 1, ids);
  if (st == Status::Ok) eventId = ids[0];
  return st;
}

namespace {
// 両チームのスタッツ（boxscore）を読む。取れなかった項目は ok=false のまま
void parseBoxStats(JsonArrayConst box, const std::string& homeId, const std::string& awayId, OStr* homeStat, OStr* awayStat) {
  if (!box.isNull()) {
    for (JsonVariantConst b : box) {
      int side = -1;
      if (strEq(b["homeAway"], "home"))
        side = 0;
      else if (strEq(b["homeAway"], "away"))
        side = 1;
      else {
        std::string id = getIdStr(b["team"]["id"]);
        if (!id.empty() && id == homeId)
          side = 0;
        else if (!id.empty() && id == awayId)
          side = 1;
      }
      if (side < 0) continue;
      JsonArrayConst st = b["statistics"].as<JsonArrayConst>();
      if (st.isNull()) continue;
      OStr* dst = side == 0 ? homeStat : awayStat;
      for (JsonVariantConst s : st) {
        const char* name = s["name"] | "";
        for (int i = 0; i < kStatCount; ++i) {
          if (std::strcmp(name, kStatDefs[i].key)) continue;
          // 数値か、数字と小数点だけの文字列のみ受け付ける
          JsonVariantConst dv = s["displayValue"];
          if (dv.is<const char*>()) {
            const char* p = dv.as<const char*>();
            bool good = p && *p && std::strlen(p) <= 8;
            for (const char* q = p; good && *q; ++q)
              if (!std::isdigit(static_cast<unsigned char>(*q)) && *q != '.') good = false;
            if (good) dst[i].set(p);
          } else {
            long x;
            if (toLong(dv, x) && x >= 0) dst[i].set(std::to_string(x));
          }
          break;
        }
      }
    }
  }
}
}  // namespace

Status parseEspnSummary(JsonVariantConst root, MatchStats& out) {
  out = MatchStats{};
  JsonVariantConst comp = root["header"]["competitions"][0];
  JsonArrayConst cs = comp["competitors"].as<JsonArrayConst>();
  JsonArrayConst box = root["boxscore"]["teams"].as<JsonArrayConst>();
  if (cs.isNull() && box.isNull()) return Status::FormatError;

  getTime(comp["date"], out.utc);
  if (!cs.isNull()) {
    for (JsonVariantConst c : cs) {
      bool home = strEq(c["homeAway"], "home"), away = strEq(c["homeAway"], "away");
      if (!home && !away) continue;
      std::string id = getIdStr(c["team"]["id"]);
      OStr& name = home ? out.home : out.away;
      getName(c["team"], name, "displayName", "shortDisplayName", "abbreviation");
      getInt(c["score"], home ? out.hs : out.as, 0, 99);
      (home ? out.homeEspnId : out.awayEspnId) = id;
    }
  }
  parseBoxStats(box, out.homeEspnId, out.awayEspnId, out.homeStat, out.awayStat);
  parseEventList(root["keyEvents"].as<JsonArrayConst>(), true, out.homeEspnId, out.awayEspnId,
                 out.events);
  return Status::Ok;
}

Status parseEspnScoreboard(JsonVariantConst root, std::vector<LiveMatch>& out) {
  out.clear();
  JsonArrayConst arr = root["events"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;  // 試合が無い日は空の配列が返るので、それは正常
  for (JsonVariantConst e : arr) {
    if (out.size() >= kMaxLive) break;
    if (!e.is<JsonObjectConst>()) continue;
    LiveMatch m;
    m.id = getIdStr(e["id"]);
    getTime(e["date"], m.utc);
    const char* st = e["status"]["type"]["state"] | "";
    if (!std::strcmp(st, "pre") || !std::strcmp(st, "in") || !std::strcmp(st, "post")) m.state.set(st);
    getStr(e["status"]["displayClock"], m.clock);
    getStr(e["status"]["type"]["shortDetail"], m.detail);
    JsonVariantConst comp = e["competitions"][0];
    JsonArrayConst cs = comp["competitors"].as<JsonArrayConst>();
    if (!cs.isNull()) {
      for (JsonVariantConst c : cs) {
        bool home = strEq(c["homeAway"], "home"), away = strEq(c["homeAway"], "away");
        if (!home && !away) continue;
        getName(c["team"], home ? m.home : m.away, "displayName", "shortDisplayName", "abbreviation");
        getStr(c["team"]["abbreviation"], home ? m.homeAbbr : m.awayAbbr);
        getInt(c["score"], home ? m.hs : m.as, 0, 99);
        (home ? m.homeEspnId : m.awayEspnId) = getIdStr(c["team"]["id"]);
      }
    }
    parseEventList(comp["details"].as<JsonArrayConst>(), false, m.homeEspnId, m.awayEspnId, m.events);
    out.push_back(m);
  }
  return Status::Ok;
}

}  // namespace pl

// ================================================================ 細かいポジション
namespace pl {

std::string detailPos(const char* a) {
  if (!a) return "";
  struct M {
    const char* from;
    const char* to;
  };
  static const M k[] = {{"G", "GK"},     {"CD", "CB"},   {"CD-L", "CB"}, {"CD-R", "CB"}, {"LB", "LB"},   {"RB", "RB"},
                        {"SW", "CB"},    {"DM", "DM"},   {"DM-L", "DM"}, {"DM-R", "DM"}, {"CM", "CM"},   {"CM-L", "CM"},
                        {"CM-R", "CM"},  {"LM", "LM"},   {"RM", "RM"},   {"AM", "AM"},   {"AM-L", "AM"}, {"AM-R", "AM"},
                        {"LF", "LW"},    {"RF", "RW"},   {"F", "ST"},    {"CF", "ST"},   {"CF-L", "CF"}, {"CF-R", "CF"},
                        {"LWB", "LWB"},  {"RWB", "RWB"}};
  for (const M& m : k)
    if (!std::strcmp(a, m.from)) return m.to;
  return "";
}

int posGroup(const std::string& p) {
  if (p == "GK") return 0;
  if (p == "DF" || p == "CB" || p == "LB" || p == "RB" || p == "LWB" || p == "RWB") return 1;
  if (p == "MF" || p == "DM" || p == "CM" || p == "AM" || p == "LM" || p == "RM") return 2;
  if (p == "FW" || p == "ST" || p == "CF" || p == "LW" || p == "RW") return 3;
  return -1;
}

void filterEspnLineup(JsonDocument& f) {
  JsonObject r = f["rosters"][0].to<JsonObject>();
  r["team"]["id"] = true;
  JsonObject p = r["roster"][0].to<JsonObject>();
  p["starter"] = true;
  p["athlete"]["id"] = true;
  p["position"]["abbreviation"] = true;
}

Status parseEspnLineup(JsonVariantConst root, const std::string& teamEspnId,
                       std::vector<std::pair<std::string, std::string>>& out) {
  JsonArrayConst rs = root["rosters"].as<JsonArrayConst>();
  if (rs.isNull()) return Status::FormatError;
  for (JsonVariantConst r : rs) {
    if (getIdStr(r["team"]["id"]) != teamEspnId) continue;
    JsonArrayConst ps = r["roster"].as<JsonArrayConst>();
    if (ps.isNull()) return Status::FormatError;
    size_t n = 0;
    for (JsonVariantConst p : ps) {
      if (++n > 40) break;
      if (!(p["starter"] | false)) continue;
      const std::string id = getIdStr(p["athlete"]["id"]);
      const std::string pos = detailPos(p["position"]["abbreviation"] | "");
      if (!id.empty() && !pos.empty() && out.size() < 400) out.emplace_back(id, pos);
    }
    return Status::Ok;
  }
  return Status::FormatError;
}

void applyDetailPos(std::vector<Player>& roster, const std::vector<std::pair<std::string, std::string>>& starts) {
  // 選手ごとに、最も多く先発したポジションを選ぶ（同数なら新しい試合を優先 = 先に出てきた方）
  std::map<std::string, std::vector<std::pair<std::string, int>>> tally;
  for (const auto& s : starts) {
    auto& v = tally[s.first];
    bool hit = false;
    for (auto& e : v)
      if (e.first == s.second) {
        e.second++;
        hit = true;
      }
    if (!hit) v.emplace_back(s.second, 1);
  }
  for (Player& p : roster) {
    auto it = tally.find(p.id);
    if (p.id.empty() || it == tally.end()) continue;
    const std::pair<std::string, int>* best = nullptr;
    for (const auto& e : it->second)
      if (!best || e.second > best->second) best = &e;
    if (!best) continue;
    // 名簿の括りと食い違う場合（例: 名簿はDFなのに先発はGK）は、名簿を優先して変えない
    if (p.pos.ok && posGroup(p.pos.v) >= 0 && posGroup(best->first) != posGroup(p.pos.v)) continue;
    p.pos.set(best->first);
  }
}

// ================================================================ 予備のデータ元

bool ageFromBirth(const char* s, int64_t today, int& age) {
  if (!s || today < 0) return false;
  int y, m, d;
  if (std::sscanf(s, "%4d-%2d-%2d", &y, &m, &d) != 3) return false;
  if (y < 1950 || y > 2100 || m < 1 || m > 12 || d < 1 || d > 31) return false;
  int ty, tm, td, wd;
  jstYmd(today * 86400 - 9 * 3600, ty, tm, td, wd);
  age = ty - y - ((tm < m || (tm == m && td < d)) ? 1 : 0);
  return age >= 14 && age <= 60;
}

void filterFdTeam(JsonDocument& f) {
  JsonObject p = f["squad"][0].to<JsonObject>();
  for (const char* k : {"name", "position", "dateOfBirth", "nationality"}) p[k] = true;
}

Status parseFdSquad(JsonVariantConst root, int64_t today, std::vector<Player>& out) {
  out.clear();
  JsonArrayConst arr = root["squad"].as<JsonArrayConst>();
  if (arr.isNull() || arr.size() == 0) return Status::FormatError;
  for (JsonVariantConst a : arr) {
    if (out.size() >= kMaxPlayers) break;
    if (!a.is<JsonObjectConst>()) continue;
    Player p;
    getStr(a["name"], p.name);
    getStr(a["nationality"], p.nation);
    int age;
    if (a["dateOfBirth"].is<const char*>()) {
      const char* b = a["dateOfBirth"].as<const char*>();
      if (ageFromBirth(b, 30000, age)) p.birth.set(std::string(b).substr(0, 10));
      if (ageFromBirth(b, today, age)) p.age.set(age);
    }
    const char* ps = a["position"] | "";
    struct M {
      const char* key;
      const char* to;
    };
    static const M k[] = {{"Goalkeeper", "GK"},        {"Centre-Back", "CB"},       {"Left-Back", "LB"},
                          {"Right-Back", "RB"},        {"Defensive Midfield", "DM"}, {"Central Midfield", "CM"},
                          {"Attacking Midfield", "AM"}, {"Left Midfield", "LM"},     {"Right Midfield", "RM"},
                          {"Left Winger", "LW"},       {"Right Winger", "RW"},      {"Centre-Forward", "ST"},
                          {"Defence", "DF"},           {"Midfield", "MF"},          {"Offence", "FW"}};
    for (const M& m : k)
      if (!std::strcmp(ps, m.key)) {
        p.pos.set(m.to);
        break;
      }
    out.push_back(p);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

void filterEspnStandings(JsonDocument& f) {
  JsonObject e = f["children"][0]["standings"]["entries"][0].to<JsonObject>();
  e["team"]["id"] = true;
  e["team"]["displayName"] = true;
  e["team"]["shortDisplayName"] = true;
  e["stats"][0]["name"] = true;
  e["stats"][0]["value"] = true;
}

Status parseEspnStandings(JsonVariantConst root, const std::vector<Team>& teams, Standings& out) {
  out = Standings{};
  JsonArrayConst arr = root["children"][0]["standings"]["entries"].as<JsonArrayConst>();
  if (arr.isNull() || arr.size() == 0) return Status::FormatError;
  for (JsonVariantConst e : arr) {
    if (out.rows.size() >= kMaxRows) break;
    if (!e.is<JsonObjectConst>()) continue;
    StandingRow r;
    const std::string eid = getIdStr(e["team"]["id"]);
    for (const Team& t : teams)
      if (!eid.empty() && t.espnId == eid) {
        r.teamId = t.id;
        r.team.set(t.shortName);
      }
    if (!r.team.ok) getName(e["team"], r.team, "shortDisplayName", "displayName", nullptr);
    JsonArrayConst st = e["stats"].as<JsonArrayConst>();
    if (!st.isNull()) {
      for (JsonVariantConst s : st) {
        const char* n = s["name"] | "";
        JsonVariantConst v = s["value"];
        if (!std::strcmp(n, "rank")) getInt(v, r.pos, 1, 40);
        else if (!std::strcmp(n, "gamesPlayed")) getInt(v, r.played, 0, 99);
        else if (!std::strcmp(n, "wins")) getInt(v, r.won, 0, 99);
        else if (!std::strcmp(n, "ties")) getInt(v, r.draw, 0, 99);
        else if (!std::strcmp(n, "losses")) getInt(v, r.lost, 0, 99);
        else if (!std::strcmp(n, "pointsFor")) getInt(v, r.gf, 0, 999);
        else if (!std::strcmp(n, "pointsAgainst")) getInt(v, r.ga, 0, 999);
        else if (!std::strcmp(n, "pointDifferential")) getInt(v, r.gd, -999, 999);
        else if (!std::strcmp(n, "points")) getInt(v, r.pts, -99, 200);
      }
    }
    out.rows.push_back(r);
  }
  // 順位の順に並べる（順位が読めない行は後ろへ）
  std::stable_sort(out.rows.begin(), out.rows.end(), [](const StandingRow& a, const StandingRow& b) {
    return (a.pos.ok ? a.pos.v : 999) < (b.pos.ok ? b.pos.v : 999);
  });
  return out.rows.empty() ? Status::FormatError : Status::Ok;
}

void filterFplBootstrap(JsonDocument& f) {
  JsonObject t = f["teams"][0].to<JsonObject>();
  for (const char* k : {"id", "name", "short_name"}) t[k] = true;
  JsonObject e = f["elements"][0].to<JsonObject>();
  for (const char* k : {"first_name", "second_name", "team", "element_type", "squad_number", "birth_date"}) e[k] = true;
}

Status parseFplTeams(JsonVariantConst root, const std::vector<Team>& teams, std::vector<FplTeam>& out) {
  out.clear();
  JsonArrayConst arr = root["teams"].as<JsonArrayConst>();
  if (arr.isNull() || arr.size() == 0) return Status::FormatError;
  // FPL独自の呼び方と正式名の対応
  struct Alias {
    const char* fpl;
    const char* full;
  };
  static const Alias kAlias[] = {{"spurs", "tottenham"}, {"manutd", "manchesterunited"}, {"mancity", "manchestercity"},
                                 {"nottmforest", "nottinghamforest"}, {"wolves", "wolverhampton"}};
  for (JsonVariantConst t : arr) {
    if (out.size() >= kMaxRows) break;
    FplTeam x;
    x.id = getId(t["id"]);
    OStr name, sn;
    getStr(t["name"], name);
    getStr(t["short_name"], sn);
    if (!x.id || !name.ok) continue;
    x.name = name.v;
    x.shortName = sn.v;
    std::string key = normName(x.name);
    for (const Alias& a : kAlias)
      if (key == a.fpl) key = a.full;
    // 略称が一致 → 名前が一致 → 名前の前方一致 の順で探す
    for (int pass = 0; pass < 3 && !x.teamId; ++pass) {
      for (const Team& tm : teams) {
        const std::string a = normName(tm.name), b = normName(tm.shortName);
        bool hit = false;
        if (pass == 0) hit = !x.shortName.empty() && (x.shortName == tm.tla || x.shortName == tm.espnAbbr);
        if (pass == 1) hit = key == a || key == b;
        if (pass == 2) hit = key.size() >= 4 && (a.compare(0, key.size(), key) == 0 || b.compare(0, key.size(), key) == 0);
        if (hit) {
          x.teamId = tm.id;
          break;
        }
      }
    }
    out.push_back(x);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

Status parseFplRoster(JsonVariantConst root, int fplTeamId, int64_t today, std::vector<Player>& out) {
  out.clear();
  JsonArrayConst arr = root["elements"].as<JsonArrayConst>();
  if (arr.isNull() || !fplTeamId) return Status::FormatError;
  static const char* kPos[5] = {"", "GK", "DF", "MF", "FW"};
  for (JsonVariantConst e : arr) {
    if (out.size() >= kMaxPlayers) break;
    if (getId(e["team"]) != fplTeamId) continue;
    Player p;
    OStr first, second;
    getStr(e["first_name"], first);
    getStr(e["second_name"], second);
    if (first.ok && second.ok)
      p.name.set(first.v + " " + second.v);
    else if (second.ok)
      p.name = second;
    OInt num, type;
    getInt(e["squad_number"], num, 1, 99);
    if (num.ok) p.jersey.set(std::to_string(num.v));
    getInt(e["element_type"], type, 1, 4);
    if (type.ok) p.pos.set(kPos[type.v]);
    int age;
    if (e["birth_date"].is<const char*>()) {
      const char* b = e["birth_date"].as<const char*>();
      if (ageFromBirth(b, 30000, age)) p.birth.set(std::string(b).substr(0, 10));
      if (ageFromBirth(b, today, age)) p.age.set(age);
    }
    out.push_back(p);
  }
  // FPLの並びは登録順なので、ポジション順に並べ直す
  auto rank = [](const Player& p) {
    const int g = posGroup(p.pos.ok ? p.pos.v : "");
    return g < 0 ? 9 : g;
  };
  std::stable_sort(out.begin(), out.end(), [&](const Player& a, const Player& b) { return rank(a) < rank(b); });
  return out.empty() ? Status::FormatError : Status::Ok;
}

void filterFplFixtures(JsonDocument& f) {
  JsonObject x = f[0].to<JsonObject>();
  for (const char* k : {"id", "event", "kickoff_time", "team_h", "team_a", "team_h_score", "team_a_score", "finished",
                        "finished_provisional", "started"})
    x[k] = true;
  JsonObject s = x["stats"][0].to<JsonObject>();
  s["identifier"] = true;
  s["h"][0]["value"] = true;
  s["a"][0]["value"] = true;
}

namespace {
const FplTeam* fplById(const std::vector<FplTeam>& v, int id) {
  for (const FplTeam& t : v)
    if (t.id == id) return &t;
  return nullptr;
}
const Team* teamById(const std::vector<Team>& v, int id) {
  for (const Team& t : v)
    if (id && t.id == id) return &t;
  return nullptr;
}
void fplSide(const std::vector<FplTeam>& fpl, const std::vector<Team>& teams, int fplId, int& teamId, OStr& name) {
  const FplTeam* ft = fplById(fpl, fplId);
  if (!ft) return;
  teamId = ft->teamId;
  const Team* t = teamById(teams, ft->teamId);
  name.set(t ? t->shortName : ft->name);
}
}  // namespace

Status parseFplFixtures(JsonVariantConst root, const std::vector<FplTeam>& fpl, const std::vector<Team>& teams,
                        std::vector<Match>& out) {
  out.clear();
  JsonArrayConst arr = root.as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  for (JsonVariantConst x : arr) {
    if (out.size() >= kMaxMatches) break;
    if (!x.is<JsonObjectConst>()) continue;
    Match m;
    m.id = getId(x["id"]);
    getInt(x["event"], m.matchday, 1, 60);
    getTime(x["kickoff_time"], m.utc);
    fplSide(fpl, teams, getId(x["team_h"]), m.homeId, m.home);
    fplSide(fpl, teams, getId(x["team_a"]), m.awayId, m.away);
    getInt(x["team_h_score"], m.hs, 0, 99);
    getInt(x["team_a_score"], m.as, 0, 99);
    if (x["finished"].is<bool>() && x["started"].is<bool>()) {
      // 「finished」は集計の確定後に付くので、試合終了は「finished_provisional」でも判定する
      const bool fin = x["finished"].as<bool>() || (x["finished_provisional"] | false), st = x["started"].as<bool>();
      m.status.set(fin ? "FINISHED" : st ? "IN_PLAY" : m.utc.ok ? "TIMED" : "POSTPONED");
    }
    out.push_back(m);
  }
  if (out.empty()) return Status::FormatError;
  std::stable_sort(out.begin(), out.end(), [](const Match& a, const Match& b) {
    return (a.utc.ok ? a.utc.v : INT64_MAX) < (b.utc.ok ? b.utc.v : INT64_MAX);
  });
  return Status::Ok;
}

Status parseFplLastMatch(JsonVariantConst root, const std::vector<FplTeam>& fpl, const std::vector<Team>& teams,
                         int teamId, MatchStats& out) {
  out = MatchStats{};
  JsonArrayConst arr = root.as<JsonArrayConst>();
  if (arr.isNull() || !teamId) return Status::FormatError;
  JsonVariantConst best;
  int64_t bestT = INT64_MIN;
  int bh = 0, ba = 0;
  for (JsonVariantConst x : arr) {
    if (!(x["finished"] | false) && !(x["finished_provisional"] | false)) continue;
    int h = 0, a = 0;
    OStr hn, an;
    fplSide(fpl, teams, getId(x["team_h"]), h, hn);
    fplSide(fpl, teams, getId(x["team_a"]), a, an);
    if (h != teamId && a != teamId) continue;
    OTime t;
    getTime(x["kickoff_time"], t);
    if (t.ok && t.v > bestT) {
      bestT = t.v;
      best = x;
      bh = h;
      ba = a;
    }
  }
  if (best.isNull()) return Status::FormatError;
  out.utc.set(bestT);
  int tmp;
  fplSide(fpl, teams, getId(best["team_h"]), tmp, out.home);
  fplSide(fpl, teams, getId(best["team_a"]), tmp, out.away);
  if (const Team* t = teamById(teams, bh)) out.homeEspnId = t->logoKey();
  if (const Team* t = teamById(teams, ba)) out.awayEspnId = t->logoKey();
  getInt(best["team_h_score"], out.hs, 0, 99);
  getInt(best["team_a_score"], out.as, 0, 99);
  // 選手ごとの記録を合計して、チームの値にする（FPLにある項目のみ）
  JsonArrayConst st = best["stats"].as<JsonArrayConst>();
  if (!st.isNull()) {
    for (JsonVariantConst s : st) {
      const char* id = s["identifier"] | "";
      const char* key = !std::strcmp(id, "yellow_cards") ? "yellowCards"
                        : !std::strcmp(id, "red_cards") ? "redCards"
                        : !std::strcmp(id, "saves")     ? "saves"
                                                        : nullptr;
      if (!key) continue;
      for (int i = 0; i < kStatCount; ++i) {
        if (std::strcmp(kStatDefs[i].key, key)) continue;
        for (int side = 0; side < 2; ++side) {
          JsonArrayConst v = s[side == 0 ? "h" : "a"].as<JsonArrayConst>();
          if (v.isNull()) continue;
          long sum = 0;
          bool good = true;
          for (JsonVariantConst e : v) {
            long n;
            if (toLong(e["value"], n) && n >= 0 && n < 100) sum += n; else good = false;
          }
          if (good) (side == 0 ? out.homeStat : out.awayStat)[i].set(std::to_string(sum));
        }
      }
    }
  }
  return Status::Ok;
}

void liveFromMatches(const std::vector<Match>& matches, const std::vector<Team>& teams, int64_t now,
                     std::vector<LiveMatch>& out) {
  out.clear();
  if (!now) return;
  // 日本時間で「今日」に始まる試合と、開始から3時間以内の試合を対象にする
  const int64_t today = jstDayOf(now);
  for (const Match& m : matches) {
    if (out.size() >= kMaxLive) break;
    if (!m.utc.ok) continue;
    const bool recent = now >= m.utc.v && now - m.utc.v < 3 * 3600;
    if (jstDayOf(m.utc.v) != today && !recent) continue;
    LiveMatch l;
    l.id = std::to_string(m.id);
    l.utc = m.utc;
    l.home = m.home;
    l.away = m.away;
    l.hs = m.hs;
    l.as = m.as;
    if (const Team* t = teamById(teams, m.homeId)) {
      l.homeEspnId = t->logoKey();
      if (!t->tla.empty()) l.homeAbbr.set(t->tla);
    }
    if (const Team* t = teamById(teams, m.awayId)) {
      l.awayEspnId = t->logoKey();
      if (!t->tla.empty()) l.awayAbbr.set(t->tla);
    }
    if (m.status.ok) {
      const std::string& s = m.status.v;
      if (s == "FINISHED" || s == "AWARDED") {
        l.state.set("post");
      } else if (s == "IN_PLAY" || s == "LIVE" || s == "PAUSED") {
        l.state.set("in");
        if (s == "PAUSED") l.detail.set("HT");
      } else if (s == "TIMED" || s == "SCHEDULED") {
        l.state.set("pre");
      }
    }
    out.push_back(l);
  }
}

}  // namespace pl

// ================================================================ 選手データの保存（CSV）
namespace pl {
namespace {

const char* const kCsvMagic = "#pl-tab5-roster";
const char* const kCsvVersion = "1";

// 値にカンマ・引用符・改行があれば引用符で囲む
void csvField(std::string& out, const std::string& v) {
  if (v.find_first_of(",\"\r\n") == std::string::npos) {
    out += v;
    return;
  }
  out += '"';
  for (char c : v) {
    if (c == '"') out += '"';
    if (c != '\r' && c != '\n') out += c;
  }
  out += '"';
}

// 1行をカンマで分ける（引用符に対応）。形式が壊れていれば false。
bool csvSplit(const std::string& line, std::vector<std::string>& cols) {
  cols.clear();
  std::string cur;
  bool quoted = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quoted) {
      if (c == '"') {
        if (i + 1 < line.size() && line[i + 1] == '"') {
          cur += '"';
          ++i;
        } else {
          quoted = false;
        }
      } else {
        cur += c;
      }
    } else if (c == '"' && cur.empty()) {
      quoted = true;
    } else if (c == ',') {
      cols.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (quoted) return false;
  cols.push_back(cur);
  return true;
}

bool isDetailed(const std::string& p) { return posGroup(p) >= 0 && p != "GK" && p != "DF" && p != "MF" && p != "FW"; }

void setIf(OStr& o, std::string v) {
  clip(v);
  if (!v.empty()) o.set(v);
}

}  // namespace

std::string rosterToCsv(const std::vector<Player>& roster, const std::string& teamKey, int64_t savedDay) {
  std::string out = std::string(kCsvMagic) + "," + kCsvVersion + ",";
  csvField(out, teamKey);
  out += "," + std::to_string(savedDay) + "\n";
  out += "id,name,jersey,pos,nation,birth\n";
  for (const Player& p : roster) {
    csvField(out, p.id);
    out += ',';
    csvField(out, p.name.ok ? p.name.v : "");
    out += ',';
    csvField(out, p.jersey.ok ? p.jersey.v : "");
    out += ',';
    csvField(out, p.pos.ok ? p.pos.v : "");
    out += ',';
    csvField(out, p.nation.ok ? p.nation.v : "");
    out += ',';
    csvField(out, p.birth.ok ? p.birth.v : "");
    out += '\n';
  }
  return out;
}

Status rosterFromCsv(const std::string& csv, const std::string& teamKey, std::vector<Player>& out, int64_t& savedDay) {
  out.clear();
  savedDay = -1;
  if (csv.size() < 20 || csv.size() > 64000) return Status::FormatError;
  std::vector<std::string> cols;
  size_t pos = 0;
  int lineNo = 0;
  while (pos < csv.size()) {
    size_t end = csv.find('\n', pos);
    if (end == std::string::npos) end = csv.size();
    std::string line = csv.substr(pos, end - pos);
    pos = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    ++lineNo;
    if (lineNo == 1) {
      if (!csvSplit(line, cols) || cols.size() != 4 || cols[0] != kCsvMagic || cols[1] != kCsvVersion || cols[2] != teamKey)
        return Status::FormatError;
      char* e = nullptr;
      const long day = std::strtol(cols[3].c_str(), &e, 10);
      if (cols[3].empty() || !e || *e || day < 10000 || day > 60000) return Status::FormatError;
      savedDay = day;
      continue;
    }
    if (lineNo == 2) {
      if (line != "id,name,jersey,pos,nation,birth") return Status::FormatError;
      continue;
    }
    if (line.empty()) continue;
    if (out.size() >= kMaxPlayers) break;
    if (!csvSplit(line, cols) || cols.size() != 6) return Status::FormatError;  // 1行でも壊れていたら全体を使わない
    Player p;
    bool digits = !cols[0].empty() && cols[0].size() <= 9;
    for (char c : cols[0]) digits = digits && std::isdigit(static_cast<unsigned char>(c));
    if (digits) p.id = cols[0];
    setIf(p.name, cols[1]);
    bool num = !cols[2].empty() && cols[2].size() <= 3;
    for (char c : cols[2]) num = num && std::isdigit(static_cast<unsigned char>(c));
    if (num) p.jersey.set(cols[2]);
    if (posGroup(cols[3]) >= 0) p.pos.set(cols[3]);
    setIf(p.nation, cols[4]);
    int age;
    if (cols[5].size() == 10 && ageFromBirth(cols[5].c_str(), 30000, age)) p.birth.set(cols[5]);
    out.push_back(p);
  }
  return (lineNo >= 2 && !out.empty()) ? Status::Ok : Status::FormatError;
}

void mergeRoster(std::vector<Player>& fresh, const std::vector<Player>& saved) {
  for (Player& f : fresh) {
    const Player* s = nullptr;
    for (const Player& x : saved) {
      if (!f.id.empty() && f.id == x.id) s = &x;
      if (!s && f.id.empty() && f.name.ok && x.name.ok && f.name.v == x.name.v) s = &x;
      if (s) break;
    }
    if (!s) continue;
    if (f.id.empty()) f.id = s->id;
    if (!f.name.ok) f.name = s->name;
    if (!f.jersey.ok) f.jersey = s->jersey;
    if (!f.nation.ok) f.nation = s->nation;
    if (!f.birth.ok) f.birth = s->birth;
    if (!f.pos.ok)
      f.pos = s->pos;
    else if (!isDetailed(f.pos.v) && s->pos.ok && isDetailed(s->pos.v) && posGroup(s->pos.v) == posGroup(f.pos.v))
      f.pos = s->pos;
  }
}

void refreshAges(std::vector<Player>& roster, int64_t today) {
  for (Player& p : roster) {
    int age;
    if (p.birth.ok && ageFromBirth(p.birth.v.c_str(), today, age)) p.age.set(age);
  }
}

}  // namespace pl

// ---- ファームウェアの更新 ----
namespace pl {

void filterUpdateManifest(JsonDocument& f) {
  f["version"] = true;
  f["name"] = true;
  f["url"] = true;
  f["size"] = true;
  f["sha256"] = true;
  f["sig"] = true;
}

namespace {
// 16進数の文字列を n バイトに直す。長さや文字がおかしければ false
bool hexBytes(const std::string& hex, uint8_t* out, int n) {
  if (hex.size() != static_cast<size_t>(n) * 2) return false;
  for (int i = 0; i < n; ++i) {
    int b = 0;
    for (int k = 0; k < 2; ++k) {
      const char c = hex[i * 2 + k];
      const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (d < 0) return false;
      b = b * 16 + d;
    }
    out[i] = static_cast<uint8_t>(b);
  }
  return true;
}
}  // namespace

std::string updateSigMessage(const UpdateManifest& m) {
  static const char* kHex = "0123456789abcdef";
  std::string s = "pl-tab5-update-v1\n" + std::to_string(m.version) + "\n" + m.name + "\n" + std::to_string(m.size) + "\n";
  for (uint8_t b : m.sha256) {
    s += kHex[b >> 4];
    s += kHex[b & 15];
  }
  s += "\n";
  return s;
}

Status parseUpdateManifest(JsonVariantConst root, UpdateManifest& out) {
  out = UpdateManifest{};
  if (!root.is<JsonObjectConst>()) return Status::FormatError;
  JsonVariantConst v = root["version"], n = root["name"], u = root["url"], z = root["size"], h = root["sha256"],
                   g = root["sig"];
  if (!v.is<int>() || !n.is<const char*>() || !u.is<const char*>() || !z.is<uint32_t>() || !h.is<const char*>() ||
      !g.is<const char*>())
    return Status::FormatError;
  UpdateManifest m;
  m.version = v.as<int>();
  m.name = n.as<const char*>();
  m.url = u.as<const char*>();
  m.size = z.as<uint32_t>();
  const std::string hex = h.as<const char*>();
  if (m.version <= 0 || m.name.empty() || m.name.size() > 24) return Status::FormatError;
  for (unsigned char c : m.name)
    if (c < 0x20 || c > 0x7E) return Status::FormatError;
  // 置き場所は https のみ。空白や制御文字を含むものは受け付けない
  if (m.url.size() < 12 || m.url.size() > 300 || m.url.compare(0, 8, "https://") != 0) return Status::FormatError;
  for (unsigned char c : m.url)
    if (c <= 0x20 || c > 0x7E) return Status::FormatError;
  if (m.size < kFwMinSize || m.size > kFwMaxSize) return Status::FormatError;
  if (!hexBytes(hex, m.sha256, 32)) return Status::FormatError;
  // 署名の無い更新情報は受け付けない
  if (!hexBytes(g.as<const char*>(), m.sig, 64)) return Status::FormatError;
  out = m;
  return Status::Ok;
}

}  // namespace pl

// ---- 天気（Open-Meteo）----
namespace pl {

// 都道府県庁のある都市（北から南へ）。緯度と経度は市の中心付近。
const City kCities[kCityCount] = {
    {"札幌", 43.06f, 141.35f, "016000", 0},   {"青森", 40.82f, 140.74f, "020000", 0}, {"盛岡", 39.70f, 141.15f, "030000", 0},   {"仙台", 38.27f, 140.87f, "040000", 0},
    {"秋田", 39.72f, 140.10f, "050000", 0},   {"山形", 38.24f, 140.36f, "060000", 0}, {"福島", 37.75f, 140.47f, "070000", 0},   {"水戸", 36.34f, 140.45f, "080000", 0},
    {"宇都宮", 36.57f, 139.88f, "090000", 0}, {"前橋", 36.39f, 139.06f, "100000", 0}, {"さいたま", 35.86f, 139.65f, "110000", 1}, {"千葉", 35.61f, 140.12f, "120000", 0},
    {"東京", 35.69f, 139.69f, "130000", 0},   {"横浜", 35.45f, 139.64f, "140000", 0}, {"新潟", 37.90f, 139.02f, "150000", 0},   {"富山", 36.70f, 137.21f, "160000", 0},
    {"金沢", 36.59f, 136.63f, "170000", 0},   {"福井", 36.07f, 136.22f, "180000", 0}, {"甲府", 35.66f, 138.57f, "190000", 0},   {"長野", 36.65f, 138.18f, "200000", 0},
    {"岐阜", 35.39f, 136.72f, "210000", 0},   {"静岡", 34.98f, 138.38f, "220000", 0}, {"名古屋", 35.18f, 136.91f, "230000", 0}, {"津", 34.73f, 136.51f, "240000", 0},
    {"大津", 35.00f, 135.87f, "250000", 0},   {"京都", 35.02f, 135.76f, "260000", 0}, {"大阪", 34.69f, 135.52f, "270000", 0},   {"神戸", 34.69f, 135.20f, "280000", 0},
    {"奈良", 34.69f, 135.83f, "290000", 0},   {"和歌山", 34.23f, 135.17f, "300000", 0}, {"鳥取", 35.50f, 134.24f, "310000", 0}, {"松江", 35.47f, 133.05f, "320000", 0},
    {"岡山", 34.66f, 133.93f, "330000", 0},   {"広島", 34.40f, 132.46f, "340000", 0}, {"山口", 34.19f, 131.47f, "350000", 1},   {"徳島", 34.07f, 134.56f, "360000", 0},
    {"高松", 34.34f, 134.04f, "370000", 0},   {"松山", 33.84f, 132.77f, "380000", 0}, {"高知", 33.56f, 133.53f, "390000", 0},   {"福岡", 33.61f, 130.42f, "400000", 0},
    {"佐賀", 33.25f, 130.30f, "410000", 0},   {"長崎", 32.74f, 129.87f, "420000", 0}, {"熊本", 32.79f, 130.74f, "430000", 0},   {"大分", 33.24f, 131.61f, "440000", 0},
    {"宮崎", 31.91f, 131.42f, "450000", 0},   {"鹿児島", 31.56f, 130.56f, "460100", 0}, {"那覇", 26.21f, 127.68f, "471000", 0},
};

std::string weatherUrl(int city) {
  if (city < 0 || city >= kCityCount) city = kDefaultCity;
  char buf[320];
  std::snprintf(buf, sizeof buf,
                "https://api.open-meteo.com/v1/forecast?latitude=%.2f&longitude=%.2f"
                "&current=temperature_2m,relative_humidity_2m,weather_code,is_day"
                "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
                "&timezone=Asia%%2FTokyo&forecast_days=8",
                static_cast<double>(kCities[city].lat), static_cast<double>(kCities[city].lon));
  return buf;
}

void filterWeather(JsonDocument& f) {
  JsonObject c = f["current"].to<JsonObject>();
  c["temperature_2m"] = true;
  c["relative_humidity_2m"] = true;
  c["weather_code"] = true;
  c["is_day"] = true;
  JsonObject d = f["daily"].to<JsonObject>();
  d["time"] = true;
  d["weather_code"] = true;
  d["temperature_2m_max"] = true;
  d["temperature_2m_min"] = true;
  d["precipitation_probability_max"] = true;
}

namespace {
// 気温（小数）を 0.1℃単位の整数にする。地上で起こりうる範囲の外は読まない。
void getTempX10(JsonVariantConst v, OInt& o) {
  if (v.is<bool>() || !v.is<double>()) return;
  const double t = v.as<double>();
  if (!(t >= -90.0 && t <= 60.0)) return;
  o.set(static_cast<int>(t * 10.0 + (t < 0 ? -0.5 : 0.5)));
}

// "2026-12-28" を日本時間の通算日にする。
bool parseYmd(JsonVariantConst v, int64_t& day) {
  if (!v.is<const char*>()) return false;
  const char* s = v.as<const char*>();
  if (!s || std::strlen(s) != 10 || s[4] != '-' || s[7] != '-') return false;
  for (int i : {0, 1, 2, 3, 5, 6, 8, 9})
    if (s[i] < '0' || s[i] > '9') return false;
  const int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
  const int m = (s[5] - '0') * 10 + (s[6] - '0'), d = (s[8] - '0') * 10 + (s[9] - '0');
  if (y < 2020 || y > 2100 || m < 1 || m > 12 || d < 1 || d > daysInMonth(y, m)) return false;
  day = jstDayIndex(y, m, d);
  return true;
}
}  // namespace

Status parseWeather(JsonVariantConst root, Weather& out) {
  out = Weather{};
  JsonObjectConst cur = root["current"];
  JsonObjectConst daily = root["daily"];
  JsonArrayConst times = daily["time"];
  if (cur.isNull() || daily.isNull() || times.isNull() || times.size() == 0) return Status::FormatError;

  Weather w;
  getTempX10(cur["temperature_2m"], w.tempX10);
  getInt(cur["relative_humidity_2m"], w.humidity, 0, 100);
  getInt(cur["weather_code"], w.code, 0, 99);
  OInt isDay;
  getInt(cur["is_day"], isDay, 0, 1);
  w.night = isDay.ok && isDay.v == 0;

  JsonArrayConst codes = daily["weather_code"], tmax = daily["temperature_2m_max"], tmin = daily["temperature_2m_min"],
                 pop = daily["precipitation_probability_max"];
  size_t i = 0;
  for (JsonVariantConst t : times) {
    const size_t idx = i++;
    if (w.days.size() >= 8) break;
    DayWeather dw;
    if (!parseYmd(t, dw.day)) continue;  // 日付が読めない日は使わない
    if (!w.days.empty() && dw.day <= w.days.back().day) continue;  // 日付は増えていくはず
    getInt(codes[idx], dw.code, 0, 99);
    getTempX10(tmax[idx], dw.tmaxX10);
    getTempX10(tmin[idx], dw.tminX10);
    getInt(pop[idx], dw.pop, 0, 100);
    w.days.push_back(dw);
  }
  if (w.days.empty()) return Status::FormatError;
  out = std::move(w);
  return Status::Ok;
}

Sky skyOf(int c) {
  if (c == 0) return Sky::Clear;
  if (c == 1 || c == 2) return Sky::Partly;
  if (c == 3) return Sky::Cloudy;
  if (c == 45 || c == 48) return Sky::Fog;
  if ((c >= 51 && c <= 67) || (c >= 80 && c <= 82)) return Sky::Rain;
  if ((c >= 71 && c <= 77) || c == 85 || c == 86) return Sky::Snow;
  if (c >= 95 && c <= 99) return Sky::Thunder;
  return Sky::Unknown;
}

const char* skyName(Sky s) {
  switch (s) {
    case Sky::Clear: return "晴れ";
    case Sky::Partly: return "晴れ時々くもり";
    case Sky::Cloudy: return "くもり";
    case Sky::Fog: return "霧";
    case Sky::Rain: return "雨";
    case Sky::Snow: return "雪";
    case Sky::Thunder: return "雷雨";
    default: return "不明";
  }
}

}  // namespace pl

namespace pl {
Status parseEspnEventNear(JsonVariantConst root, int64_t utc, std::string& id) {
  id.clear();
  JsonArrayConst arr = root["events"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  int64_t best = 36 * 3600;
  size_t n = 0;
  for (JsonVariantConst e : arr) {
    if (++n > kMaxMatches) break;
    const std::string eid = getIdStr(e["id"]);
    OTime t;
    getTime(e["date"], t);
    if (eid.empty() || !t.ok) continue;
    const int64_t diff = t.v > utc ? t.v - utc : utc - t.v;
    if (diff < best) {
      best = diff;
      id = eid;
    }
  }
  return id.empty() ? Status::FormatError : Status::Ok;
}
}  // namespace pl

// ---- 選手の成績ランキング（ESPN）----
namespace pl {

void filterEspnLeaders(JsonDocument& f) {
  JsonObject s = f["stats"][0].to<JsonObject>();
  s["name"] = true;
  JsonObject l = s["leaders"][0].to<JsonObject>();
  l["value"] = true;
  JsonObject a = l["athlete"].to<JsonObject>();
  a["displayName"] = true;
  a["team"]["id"] = true;
  a["team"]["abbreviation"] = true;
  a["statistics"][0]["name"] = true;
  a["statistics"][0]["value"] = true;
}

namespace {
void readLeaders(JsonVariantConst list, std::vector<Leader>& out) {
  JsonArrayConst arr = list.as<JsonArrayConst>();
  if (arr.isNull()) return;
  for (JsonVariantConst e : arr) {
    if (out.size() >= kMaxLeaders) break;
    JsonVariantConst a = e["athlete"];
    Leader x;
    getStr(a["displayName"], x.name);
    if (!x.name.ok) continue;  // 名前が無い行は出しようがない
    x.teamEspnId = getIdStr(a["team"]["id"]);
    getStr(a["team"]["abbreviation"], x.teamAbbr);
    getInt(e["value"], x.value, 0, 999);
    JsonArrayConst st = a["statistics"].as<JsonArrayConst>();
    if (!st.isNull()) {
      size_t n = 0;
      for (JsonVariantConst s : st) {
        if (++n > 12) break;
        if (strEq(s["name"], "appearances")) getInt(s["value"], x.played, 0, 999);
        else if (strEq(s["name"], "totalGoals")) getInt(s["value"], x.goals, 0, 999);
        else if (strEq(s["name"], "goalAssists")) getInt(s["value"], x.assists, 0, 999);
      }
    }
    out.push_back(x);
  }
}
}  // namespace

Status parseEspnLeaders(JsonVariantConst root, Leaders& out) {
  out = Leaders{};
  JsonArrayConst stats = root["stats"].as<JsonArrayConst>();
  if (stats.isNull()) return Status::FormatError;
  Leaders l;
  size_t n = 0;
  for (JsonVariantConst s : stats) {
    if (++n > 8) break;
    if (strEq(s["name"], "goalsLeaders")) readLeaders(s["leaders"], l.goals);
    else if (strEq(s["name"], "assistsLeaders")) readLeaders(s["leaders"], l.assists);
  }
  if (l.goals.empty() && l.assists.empty()) return Status::FormatError;
  out = std::move(l);
  return Status::Ok;
}

}  // namespace pl

// ---- 天気（気象庁の予報）----
namespace pl {

std::string jmaForecastUrl(int city) {
  if (city < 0 || city >= kCityCount) city = kDefaultCity;
  return std::string("https://www.jma.go.jp/bosai/forecast/data/forecast/") + kCities[city].jma + ".json";
}

void filterJmaForecast(JsonDocument& f) {
  JsonObject ts = f[0]["timeSeries"][0].to<JsonObject>();
  ts["timeDefines"] = true;
  JsonObject a = ts["areas"][0].to<JsonObject>();
  a["weatherCodes"] = true;
  a["pops"] = true;
  a["temps"] = true;
  a["tempsMin"] = true;
  a["tempsMax"] = true;
}

int jmaToWmo(int c) {
  if (c == 350 || c == 450) return 95;  // 雷を伴う
  if (c == 100) return 0;               // 晴れ
  if (c > 100 && c < 200) return 2;     // 晴れ時々くもり など（晴れが主）
  if (c == 209) return 45;              // 霧
  if (c >= 200 && c < 300) return 3;    // くもり（一時雨などを含む。降りやすさは降水確率で示す）
  if (c >= 300 && c < 400) return 61;   // 雨
  if (c >= 400 && c < 500) return 71;   // 雪
  return -1;
}

namespace {
// "2026-12-30T11:00:00+09:00" から、日本時間の通算日と時刻（時）を読む
bool parseJmaTime(JsonVariantConst v, int64_t& day, int& hour) {
  if (!v.is<const char*>()) return false;
  const char* s = v.as<const char*>();
  if (!s || std::strlen(s) < 13 || s[4] != '-' || s[7] != '-' || s[10] != 'T') return false;
  for (int i : {0, 1, 2, 3, 5, 6, 8, 9, 11, 12})
    if (s[i] < '0' || s[i] > '9') return false;
  const int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
  const int m = (s[5] - '0') * 10 + (s[6] - '0'), d = (s[8] - '0') * 10 + (s[9] - '0');
  hour = (s[11] - '0') * 10 + (s[12] - '0');
  if (y < 2020 || y > 2100 || m < 1 || m > 12 || d < 1 || d > daysInMonth(y, m) || hour > 23) return false;
  day = jstDayIndex(y, m, d);
  return true;
}

DayWeather* dayOf(std::vector<DayWeather>& v, int64_t day) {
  for (DayWeather& d : v)
    if (d.day == day) return &d;
  if (v.size() >= 12) return nullptr;
  DayWeather d;
  d.day = day;
  v.push_back(d);
  return &v.back();
}

// 気温は整数の文字列で入っている。0.1℃単位にして入れる
void setTemp(JsonVariantConst v, OInt& o) {
  OInt t;
  getInt(v, t, -60, 60);
  if (t.ok && !o.ok) o.set(t.v * 10);
}
}  // namespace

Status parseJmaForecast(JsonVariantConst root, int area, std::vector<DayWeather>& out) {
  out.clear();
  JsonArrayConst top = root.as<JsonArrayConst>();
  if (top.isNull() || area < 0 || area > 8) return Status::FormatError;
  std::vector<DayWeather> days;

  // (1) 今日から3日分: 天気、6時間ごとの降水確率、朝の最低・日中の最高
  JsonArrayConst ts = top[0]["timeSeries"].as<JsonArrayConst>();
  if (!ts.isNull()) {
    size_t i = 0;
    for (JsonVariantConst t : ts[0]["timeDefines"].as<JsonArrayConst>()) {
      const size_t idx = i++;
      int64_t day;
      int hour;
      if (idx >= 8 || !parseJmaTime(t, day, hour)) continue;
      OInt code;
      getInt(ts[0]["areas"][area]["weatherCodes"][idx], code, 100, 499);
      if (!code.ok || jmaToWmo(code.v) < 0) continue;
      if (DayWeather* d = dayOf(days, day))
        if (!d->code.ok) d->code.set(jmaToWmo(code.v));
    }
    i = 0;
    for (JsonVariantConst t : ts[1]["timeDefines"].as<JsonArrayConst>()) {
      const size_t idx = i++;
      int64_t day;
      int hour;
      if (idx >= 16 || !parseJmaTime(t, day, hour)) continue;
      OInt pop;
      getInt(ts[1]["areas"][area]["pops"][idx], pop, 0, 100);
      if (!pop.ok) continue;
      if (DayWeather* d = dayOf(days, day))
        if (!d->pop.ok || pop.v > d->pop.v) d->pop.set(pop.v);  // その日のいちばん高い値
    }
    i = 0;
    for (JsonVariantConst t : ts[2]["timeDefines"].as<JsonArrayConst>()) {
      const size_t idx = i++;
      int64_t day;
      int hour;
      if (idx >= 8 || !parseJmaTime(t, day, hour)) continue;
      DayWeather* d = dayOf(days, day);
      if (!d) continue;
      JsonVariantConst v = ts[2]["areas"][area]["temps"][idx];
      if (hour < 6) setTemp(v, d->tminX10);  // 0時の欄が朝の最低、9時の欄が日中の最高
      else setTemp(v, d->tmaxX10);
    }
  }
  // (2) 週間予報（地域は府県の代表）: 上で読めなかった項目だけ埋める
  JsonArrayConst ws = top[1]["timeSeries"].as<JsonArrayConst>();
  if (!ws.isNull()) {
    size_t i = 0;
    for (JsonVariantConst t : ws[0]["timeDefines"].as<JsonArrayConst>()) {
      const size_t idx = i++;
      int64_t day;
      int hour;
      if (idx >= 10 || !parseJmaTime(t, day, hour)) continue;
      DayWeather* d = dayOf(days, day);
      if (!d) continue;
      OInt code, pop;
      getInt(ws[0]["areas"][0]["weatherCodes"][idx], code, 100, 499);
      if (code.ok && jmaToWmo(code.v) >= 0 && !d->code.ok) d->code.set(jmaToWmo(code.v));
      getInt(ws[0]["areas"][0]["pops"][idx], pop, 0, 100);
      if (pop.ok && !d->pop.ok) d->pop.set(pop.v);
    }
    i = 0;
    for (JsonVariantConst t : ws[1]["timeDefines"].as<JsonArrayConst>()) {
      const size_t idx = i++;
      int64_t day;
      int hour;
      if (idx >= 10 || !parseJmaTime(t, day, hour)) continue;
      DayWeather* d = dayOf(days, day);
      if (!d) continue;
      setTemp(ws[1]["areas"][0]["tempsMin"][idx], d->tminX10);
      setTemp(ws[1]["areas"][0]["tempsMax"][idx], d->tmaxX10);
    }
  }
  std::sort(days.begin(), days.end(), [](const DayWeather& a, const DayWeather& b) { return a.day < b.day; });
  for (DayWeather& d : days) {
    if (!d.code.ok) continue;  // 天気が分からない日は出さない
    // 当日の最低気温は、朝を過ぎると最高と同じ値が入る。その場合は最低を「不明」にする
    if (d.tminX10.ok && d.tmaxX10.ok && d.tminX10.v >= d.tmaxX10.v) d.tminX10 = OInt{};
    if (out.size() < 8) out.push_back(d);
  }
  return out.empty() ? Status::FormatError : Status::Ok;
}

void fillDayTemps(std::vector<DayWeather>& days, const std::vector<DayWeather>& backup) {
  for (DayWeather& d : days) {
    for (const DayWeather& b : backup) {
      if (b.day != d.day) continue;
      // 別の出どころの値なので、上下が逆になる組み合わせは入れない
      if (!d.tmaxX10.ok && b.tmaxX10.ok && (!d.tminX10.ok || b.tmaxX10.v > d.tminX10.v)) d.tmaxX10 = b.tmaxX10;
      if (!d.tminX10.ok && b.tminX10.ok && (!d.tmaxX10.ok || b.tminX10.v < d.tmaxX10.v)) d.tminX10 = b.tminX10;
      break;
    }
  }
}

}  // namespace pl

// ================================================================ チームの画面
namespace pl {
namespace {

// ポジション表記から、後ろからの深さ（GK=0、大きいほど前）を決める
int sheetDepth(const std::string& p) {
  if (p == "G") return 0;
  if (p == "SW") return 8;
  if (p == "LWB" || p == "RWB") return 15;
  if (p.rfind("CD", 0) == 0 || p == "LB" || p == "RB") return 10;
  if (p.rfind("DM", 0) == 0) return 20;
  if (p.rfind("CM", 0) == 0 || p == "LM" || p == "RM") return 25;
  if (p.rfind("AM", 0) == 0) return 30;
  if (p == "LF" || p == "RF" || p == "CF-L" || p == "CF-R") return 35;
  if (p == "CF") return 38;
  if (p == "F") return 40;
  return 27;  // 知らない表記は中盤の扱い
}
// 左右の位置（左が負）
int sheetSide(const std::string& p) {
  const size_t n = p.size();
  if (n >= 2 && p[n - 2] == '-') return p[n - 1] == 'L' ? -1 : p[n - 1] == 'R' ? 1 : 0;
  if (p == "LB" || p == "LM" || p == "LF" || p == "LWB") return -2;
  if (p == "RB" || p == "RM" || p == "RF" || p == "RWB") return 2;
  return 0;
}
// "4-2-3-1" を列ごとの人数にする。形が違えば空
std::vector<int> formationRows(const std::string& s) {
  std::vector<int> rows;
  int cur = 0;
  bool have = false;
  for (size_t i = 0; i <= s.size(); ++i) {
    const char c = i < s.size() ? s[i] : '-';
    if (c >= '0' && c <= '9') {
      cur = cur * 10 + (c - '0');
      have = true;
      if (cur > 10) return {};
    } else if (c == '-') {
      if (!have || cur < 1) return {};
      rows.push_back(cur);
      cur = 0;
      have = false;
    } else {
      return {};
    }
  }
  return rows.size() >= 2 && rows.size() <= 6 ? rows : std::vector<int>();
}

}  // namespace

void layoutSheet(TeamSheet& s) {
  s.rows.clear();
  std::vector<SheetPlayer>& ps = s.players;
  if (ps.empty()) return;
  std::stable_sort(ps.begin(), ps.end(),
                   [](const SheetPlayer& a, const SheetPlayer& b) { return sheetDepth(a.pos) < sheetDepth(b.pos); });
  const bool gk = sheetDepth(ps[0].pos) == 0 && (ps.size() < 2 || sheetDepth(ps[1].pos) != 0);
  const size_t field = ps.size() - (gk ? 1 : 0);
  std::vector<int> rows;
  if (s.formation.ok) rows = formationRows(s.formation.v);
  size_t sum = 0;
  for (int r : rows) sum += static_cast<size_t>(r);
  if (sum != field) {
    // フォーメーションと人数が合わないとき: ポジションの大きな括り（DF・MF・攻撃的MF・FW）で列を作る
    rows.clear();
    int band = -1;
    for (size_t i = gk ? 1 : 0; i < ps.size(); ++i) {
      const int d = sheetDepth(ps[i].pos);
      const int b = d < 20 ? 0 : d < 30 ? 1 : d < 35 ? 2 : 3;
      if (b != band) {
        rows.push_back(0);
        band = b;
      }
      rows.back()++;
    }
  }
  if (gk) rows.insert(rows.begin(), 1);
  size_t at = 0;
  for (size_t r = 0; r < rows.size(); ++r) {
    const size_t n = static_cast<size_t>(rows[r]);
    std::stable_sort(ps.begin() + at, ps.begin() + at + n,
                     [](const SheetPlayer& a, const SheetPlayer& b) { return sheetSide(a.pos) < sheetSide(b.pos); });
    for (size_t i = 0; i < n; ++i) {
      ps[at + i].row = static_cast<int>(r) + (gk ? 0 : 1);
      ps[at + i].col = static_cast<int>(i);
    }
    at += n;
  }
  if (!gk) rows.insert(rows.begin(), 0);  // rows[0] は常にGKの列
  s.rows = rows;
}

void filterEspnSheet(JsonDocument& f) {
  JsonObject c = f["header"]["competitions"][0].to<JsonObject>();
  c["date"] = true;
  c["competitors"][0]["team"]["id"] = true;
  c["competitors"][0]["team"]["abbreviation"] = true;
  JsonObject r = f["rosters"][0].to<JsonObject>();
  r["team"]["id"] = true;
  r["formation"] = true;
  JsonObject p = r["roster"][0].to<JsonObject>();
  p["starter"] = true;
  p["jersey"] = true;
  p["position"]["abbreviation"] = true;
  for (const char* k : {"id", "lastName", "shortName", "displayName"}) p["athlete"][k] = true;
}

Status parseEspnSheet(JsonVariantConst root, const std::string& teamEspnId, TeamSheet& out) {
  out = TeamSheet{};
  JsonArrayConst rs = root["rosters"].as<JsonArrayConst>();
  if (rs.isNull() || teamEspnId.empty()) return Status::FormatError;
  size_t seen = 0;
  for (JsonVariantConst r : rs) {
    if (++seen > 4) break;
    if (getIdStr(r["team"]["id"]) != teamEspnId) continue;
    JsonArrayConst ps = r["roster"].as<JsonArrayConst>();
    if (ps.isNull()) return Status::FormatError;
    getStr(r["formation"], out.formation);
    size_t n = 0;
    for (JsonVariantConst p : ps) {
      if (++n > 40) break;
      const bool starter = p["starter"] | false;
      if (starter ? out.players.size() >= 11 : out.bench.size() >= 16) continue;
      SheetPlayer sp;
      sp.id = getIdStr(p["athlete"]["id"]);
      getName(p["athlete"], sp.name, "lastName", "shortName", "displayName");
      if (p["jersey"].is<const char*>()) getStr(p["jersey"], sp.jersey);
      else {
        OInt j;
        getInt(p["jersey"], j, 0, 999);
        if (j.ok) sp.jersey.set(std::to_string(j.v));
      }
      sp.pos = p["position"]["abbreviation"] | "";
      if (sp.pos.size() > 6) sp.pos.clear();
      sp.full = p["athlete"]["displayName"] | "";
      if (!sp.name.ok && !sp.jersey.ok) continue;
      (starter ? out.players : out.bench).push_back(sp);
    }
    if (out.players.empty()) return Status::FormatError;
    out.teamEspnId = teamEspnId;
    JsonVariantConst comp = root["header"]["competitions"][0];
    getTime(comp["date"], out.utc);
    JsonArrayConst cs = comp["competitors"].as<JsonArrayConst>();
    size_t k = 0;
    if (!cs.isNull())
      for (JsonVariantConst c : cs) {
        if (++k > 2) break;
        if (getIdStr(c["team"]["id"]) != teamEspnId) getStr(c["team"]["abbreviation"], out.opp);
      }
    layoutSheet(out);
    return Status::Ok;
  }
  return Status::FormatError;
}

Status parseEspnNextId(JsonVariantConst root, int64_t now, std::string& eventId) {
  eventId.clear();
  JsonArrayConst arr = root["events"].as<JsonArrayConst>();
  if (arr.isNull()) return Status::FormatError;
  int64_t best = 0;
  size_t n = 0;
  for (JsonVariantConst e : arr) {
    if (++n > kMaxMatches) break;
    if (strEq(e["competitions"][0]["status"]["type"]["state"], "post")) continue;
    const std::string id = getIdStr(e["id"]);
    OTime t;
    getTime(e["date"], t);
    if (id.empty() || !t.ok || t.v < now - 3 * 3600) continue;
    if (eventId.empty() || t.v < best) {
      best = t.v;
      eventId = id;
    }
  }
  return eventId.empty() ? Status::FormatError : Status::Ok;
}

void filterEspnH2H(JsonDocument& f) {
  JsonObject c = f["header"]["competitions"][0].to<JsonObject>();
  c["date"] = true;
  JsonObject t = c["competitors"][0].to<JsonObject>();
  t["homeAway"] = true;
  for (const char* k : {"id", "displayName", "shortDisplayName", "abbreviation"}) t["team"][k] = true;
  JsonObject s = f["seasonseries"][0].to<JsonObject>();
  s["type"] = true;
  JsonObject e = s["events"][0].to<JsonObject>();
  e["date"] = true;
  e["statusType"]["completed"] = true;
  JsonObject ec = e["competitors"][0].to<JsonObject>();
  ec["homeAway"] = true;
  ec["score"] = true;
  ec["winner"] = true;
  ec["team"]["id"] = true;
  ec["team"]["abbreviation"] = true;
}

Status parseEspnH2H(JsonVariantConst root, const std::string& teamEspnId, HeadToHead& out) {
  out = HeadToHead{};
  JsonVariantConst comp = root["header"]["competitions"][0];
  JsonArrayConst cs = comp["competitors"].as<JsonArrayConst>();
  if (cs.isNull() || teamEspnId.empty()) return Status::FormatError;
  bool mine = false;
  size_t k = 0;
  for (JsonVariantConst c : cs) {
    if (++k > 2) break;
    const std::string id = getIdStr(c["team"]["id"]);
    if (id.empty()) continue;
    if (id == teamEspnId) {
      mine = true;
      out.nextHome = strEq(c["homeAway"], "home");
    } else {
      out.oppEspnId = id;
      getName(c["team"], out.opp, "shortDisplayName", "displayName", "abbreviation");
    }
  }
  if (!mine || out.oppEspnId.empty()) return Status::FormatError;
  out.teamEspnId = teamEspnId;
  getTime(comp["date"], out.nextUtc);

  JsonArrayConst series = root["seasonseries"].as<JsonArrayConst>();
  if (series.isNull()) return Status::Ok;  // 過去の対戦の記録が付かない試合もある
  size_t sn = 0;
  for (JsonVariantConst s : series) {
    if (++sn > 4) break;
    if (s["type"].is<const char*>() && !strEq(s["type"], "head-to-head")) continue;
    JsonArrayConst evs = s["events"].as<JsonArrayConst>();
    if (evs.isNull()) continue;
    size_t en = 0;
    for (JsonVariantConst e : evs) {
      if (++en > 20 || out.games.size() >= kMaxH2H) break;
      if (e["statusType"]["completed"].is<bool>() && !e["statusType"]["completed"].as<bool>()) continue;
      H2HGame g;
      getTime(e["date"], g.utc);
      JsonArrayConst ecs = e["competitors"].as<JsonArrayConst>();
      if (ecs.isNull()) continue;
      size_t cn = 0;
      for (JsonVariantConst c : ecs) {
        if (++cn > 2) break;
        const bool home = strEq(c["homeAway"], "home");
        (home ? g.homeEspnId : g.awayEspnId) = getIdStr(c["team"]["id"]);
        getStr(c["team"]["abbreviation"], home ? g.home : g.away);
        getInt(c["score"], home ? g.hs : g.as, 0, 99);
        if (c["winner"] | false) g.winner = home ? 1 : 2;
      }
      // この2チームの試合でなければ入れない
      const bool pair = (g.homeEspnId == teamEspnId && g.awayEspnId == out.oppEspnId) ||
                        (g.awayEspnId == teamEspnId && g.homeEspnId == out.oppEspnId);
      if (!pair || !g.utc.ok) continue;
      out.games.push_back(g);
    }
    break;
  }
  std::stable_sort(out.games.begin(), out.games.end(), [](const H2HGame& a, const H2HGame& b) { return a.utc.v > b.utc.v; });
  for (const H2HGame& g : out.games) {
    if (!g.hs.ok || !g.as.ok) continue;
    const bool home = g.homeEspnId == teamEspnId;
    // 勝者の印があればそれを使う（同点からのPK戦の勝ちを数えるため）。無ければ得点で決める
    const int me = home ? g.hs.v : g.as.v, op = home ? g.as.v : g.hs.v;
    const int w = g.winner ? g.winner : me == op ? 0 : (g.hs.v > g.as.v ? 1 : 2);
    (w == 0 ? out.drawn : (w == 1) == home ? out.won : out.lost)++;
  }
  return Status::Ok;
}

void calcRankTrend(const std::vector<Match>& matches, RankTrend& out) {
  out = RankTrend{};
  constexpr int kMaxRound = 60;
  constexpr size_t kMaxTeams = 30;
  int total[kMaxRound + 1] = {}, fin[kMaxRound + 1] = {};
  std::vector<int> ids;
  auto indexOf = [&](int id) -> int {
    for (size_t i = 0; i < ids.size(); ++i)
      if (ids[i] == id) return static_cast<int>(i);
    if (!id || ids.size() >= kMaxTeams) return -1;
    ids.push_back(id);
    return static_cast<int>(ids.size()) - 1;
  };
  auto finished = [](const Match& m) { return m.status.ok && m.status.v == "FINISHED" && m.hs.ok && m.as.ok; };
  for (const Match& m : matches) {
    if (!m.matchday.ok || m.matchday.v < 1 || m.matchday.v > kMaxRound) continue;
    if (indexOf(m.homeId) < 0 || indexOf(m.awayId) < 0) continue;
    total[m.matchday.v]++;
    if (finished(m)) fin[m.matchday.v]++;
  }
  int rounds = 0;
  for (int r = 1; r <= kMaxRound; ++r)
    if (fin[r] > 0 && fin[r] * 2 >= total[r]) rounds = r;
  if (!rounds || ids.size() < 2) return;

  const size_t n = ids.size();
  std::vector<int> pts(n, 0), gd(n, 0), gf(n, 0), order(n);
  out.teamIds = ids;
  out.pos.assign(n, std::vector<uint8_t>(static_cast<size_t>(rounds), 0));
  for (int r = 1; r <= rounds; ++r) {
    for (const Match& m : matches) {
      if (!m.matchday.ok || m.matchday.v != r || !finished(m)) continue;
      const int h = indexOf(m.homeId), a = indexOf(m.awayId);
      if (h < 0 || a < 0) continue;
      gf[h] += m.hs.v;
      gf[a] += m.as.v;
      gd[h] += m.hs.v - m.as.v;
      gd[a] += m.as.v - m.hs.v;
      if (m.hs.v > m.as.v) pts[h] += 3;
      else if (m.hs.v < m.as.v) pts[a] += 3;
      else {
        pts[h]++;
        pts[a]++;
      }
    }
    for (size_t i = 0; i < n; ++i) order[i] = static_cast<int>(i);
    std::stable_sort(order.begin(), order.end(), [&](int x, int y) {
      if (pts[x] != pts[y]) return pts[x] > pts[y];
      if (gd[x] != gd[y]) return gd[x] > gd[y];
      return gf[x] > gf[y];
    });
    for (size_t i = 0; i < n; ++i) out.pos[static_cast<size_t>(order[i])][static_cast<size_t>(r - 1)] = static_cast<uint8_t>(i + 1);
  }
  out.rounds = rounds;
}

TeamGauge calcGauge(const Standings& st, int teamId) {
  TeamGauge g;
  const StandingRow* mine = nullptr;
  int gfMax = 0, gaMax = 0;
  // 1試合あたりの値を1000倍の整数で比べる
  for (const StandingRow& r : st.rows) {
    if (!r.played.ok || r.played.v <= 0 || !r.gf.ok || !r.ga.ok || r.gf.v < 0 || r.ga.v < 0) continue;
    gfMax = std::max(gfMax, r.gf.v * 1000 / r.played.v);
    gaMax = std::max(gaMax, r.ga.v * 1000 / r.played.v);
    if (r.teamId == teamId) mine = &r;
  }
  if (!mine || !teamId) return g;
  const int f = mine->gf.v * 1000 / mine->played.v, a = mine->ga.v * 1000 / mine->played.v;
  g.attack = gfMax ? f * 100 / gfMax : 0;
  g.defense = gaMax ? (gaMax - a) * 100 / gaMax : 100;
  g.gfX10 = (f + 50) / 100;
  g.gaX10 = (a + 50) / 100;
  g.ok = true;
  return g;
}

}  // namespace pl

// ================================================================ 試合のリプレイ
namespace pl {

void filterEspnRecap(JsonDocument& f) {
  filterEspnSheet(f);
  JsonObject c = f["header"]["competitions"][0];
  JsonObject t = c["competitors"][0];
  t["homeAway"] = true;
  t["score"] = true;
  t["team"]["displayName"] = true;
  JsonObject b = f["boxscore"]["teams"][0].to<JsonObject>();
  b["homeAway"] = true;
  b["team"]["id"] = true;
  b["statistics"][0]["name"] = true;
  b["statistics"][0]["displayValue"] = true;
  JsonObject p = f["commentary"][0]["play"].to<JsonObject>();
  p["id"] = true;
  p["type"]["text"] = true;
  p["text"] = true;
  p["period"]["number"] = true;
  p["clock"]["value"] = true;
  p["clock"]["displayValue"] = true;
  p["team"]["displayName"] = true;
  p["participants"][0]["athlete"]["displayName"] = true;
  for (const char* k : {"fieldPositionX", "fieldPositionY", "fieldPosition2X", "fieldPosition2Y", "goalPositionY"}) p[k] = true;
}

namespace {
// 0〜100 の小数を 0〜1000 の整数にする。範囲外や数値でないものは false
bool pos1000(JsonVariantConst v, int& out) {
  if (!v.is<double>()) return false;
  const double d = v.as<double>();
  if (!(d >= 0.0 && d <= 100.0)) return false;
  out = static_cast<int>(d * 10.0 + 0.5);
  return true;
}
bool startsWith(const char* s, const char* pre) { return std::strncmp(s, pre, std::strlen(pre)) == 0; }
}  // namespace

Status parseEspnReplay(JsonVariantConst root, const std::string& teamEspnId, MatchReplay& out) {
  out = MatchReplay{};
  JsonVariantConst comp = root["header"]["competitions"][0];
  JsonArrayConst cs = comp["competitors"].as<JsonArrayConst>();
  JsonArrayConst cm = root["commentary"].as<JsonArrayConst>();
  if (cs.isNull() || cm.isNull() || teamEspnId.empty()) return Status::FormatError;
  std::string names[2];
  size_t k = 0;
  bool mine = false;
  for (JsonVariantConst c : cs) {
    if (++k > 2) break;
    const bool home = strEq(c["homeAway"], "home");
    const std::string id = getIdStr(c["team"]["id"]);
    (home ? out.homeEspnId : out.awayEspnId) = id;
    getStr(c["team"]["abbreviation"], home ? out.home : out.away);
    getInt(c["score"], home ? out.hs : out.as, 0, 99);
    names[home ? 0 : 1] = c["team"]["displayName"] | "";
    if (id == teamEspnId) mine = true;
  }
  if (!mine || names[0].empty() || names[1].empty() || names[0] == names[1]) {
    out = MatchReplay{};
    return Status::FormatError;
  }
  getTime(comp["date"], out.utc);
  parseBoxStats(root["boxscore"]["teams"].as<JsonArrayConst>(), out.homeEspnId, out.awayEspnId, out.homeStat, out.awayStat);

  std::vector<long> seen;
  int prev = 0, lastPeriod = 1;
  size_t n = 0;
  for (JsonVariantConst c : cm) {
    if (++n > 600 || out.plays.size() >= kMaxPlays) break;
    JsonVariantConst p = c["play"];
    if (p.isNull()) continue;
    long id = 0;
    if (!toLong(p["id"], id) || id <= 0) continue;
    if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
    seen.push_back(id);
    const char* type = p["type"]["text"] | "";
    const char* text = p["text"] | "";
    Play pl;
    bool shot = false;
    if (startsWith(type, "Goal") || !std::strcmp(type, "Penalty - Scored") || !std::strcmp(type, "Own Goal")) {
      pl.kind = PlayKind::Goal;
      shot = true;
      pl.penalty = startsWith(type, "Penalty");
      pl.ownGoal = !std::strcmp(type, "Own Goal");
      pl.header = std::strstr(type, "Header") != nullptr;
      pl.freeKick = std::strstr(type, "Free-kick") != nullptr;
    } else if (!std::strcmp(type, "Shot On Target") || !std::strcmp(type, "Penalty - Saved")) {
      pl.kind = PlayKind::ShotOn;
      shot = true;
      pl.penalty = startsWith(type, "Penalty");
    } else if (!std::strcmp(type, "Shot Off Target") || !std::strcmp(type, "Penalty - Missed")) {
      pl.kind = PlayKind::ShotOff;
      shot = true;
      pl.penalty = startsWith(type, "Penalty");
    } else if (!std::strcmp(type, "Shot Blocked")) {
      pl.kind = PlayKind::ShotBlocked;
      shot = true;
    } else if (!std::strcmp(type, "Shot Hit Woodwork")) {
      pl.kind = PlayKind::Woodwork;
      shot = true;
    } else if (!std::strcmp(type, "Corner Awarded")) {
      pl.kind = PlayKind::Corner;
    } else if (!std::strcmp(type, "Foul") || !std::strcmp(type, "Handball")) {
      pl.kind = PlayKind::Foul;
    } else if (!std::strcmp(type, "Offside")) {
      pl.kind = PlayKind::Offside;
    } else if (!std::strcmp(type, "Yellow Card")) {
      pl.kind = PlayKind::Yellow;
    } else if (startsWith(type, "Red Card") || startsWith(type, "Second Yellow")) {
      pl.kind = PlayKind::Red;
    } else if (!std::strcmp(type, "Substitution")) {
      pl.kind = PlayKind::Sub;
    } else {
      continue;  // キックオフや中断など、画面に出さないもの
    }
    const std::string team = p["team"]["displayName"] | "";
    if (team == names[0]) pl.side = 0;
    else if (team == names[1]) pl.side = 1;
    else continue;  // どちらのチームか分からない出来事は出さない

    // 時刻: 追加時間の間は値が進まない（45分・90分で止まる）ので、前の出来事より後ろへずらして順番を保つ
    OInt sec, period;
    getInt(p["clock"]["value"], sec, 0, 4 * 3600);
    getInt(p["period"]["number"], period, 1, 9);
    if (!sec.ok) continue;
    if (period.ok && period.v != lastPeriod) {
      if (lastPeriod == 1 && !out.half) out.half = prev + 20;
      lastPeriod = period.v;
    }
    pl.t = sec.v > prev ? sec.v : prev + 20;
    prev = pl.t;
    OStr ck;
    getStr(p["clock"]["displayValue"], ck);
    if (ck.ok && ck.v.size() <= 10) pl.clock = ck.v;

    pl.hasPos = pos1000(p["fieldPositionX"], pl.x) && pos1000(p["fieldPositionY"], pl.y);
    if (shot && pl.hasPos) pl.hasEnd = pos1000(p["fieldPosition2X"], pl.x2) && pos1000(p["fieldPosition2Y"], pl.y2);
    int gy = 0;
    if (shot && pos1000(p["goalPositionY"], gy)) pl.goalY = gy;
    if (shot) {
      // 高さは数字が無いので、説明文の言い回しから読む
      if (std::strstr(text, " top ") || std::strstr(text, "high centre") || std::strstr(text, "too high") || std::strstr(text, "crossbar"))
        pl.height = 2;
      else if (std::strstr(text, " bottom ")) pl.height = 0;
      pl.corner = std::strstr(text, "following a corner") != nullptr;
      // コーナーキックのキッカー: 説明文の「Assisted by 名前 with a cross following a corner」から読む
      if (pl.corner)
        if (const char* as = std::strstr(text, "Assisted by ")) {
          as += 12;
          const char* e1 = std::strstr(as, " with a ");
          const char* e2 = std::strstr(as, " following ");
          const char* e = e1 && (!e2 || e1 < e2) ? e1 : e2;
          if (e && e > as && e - as <= 48) pl.who2.assign(as, static_cast<size_t>(e - as));
        }
    }
    JsonArrayConst parts = p["participants"].as<JsonArrayConst>();
    size_t pn = 0;
    if (!parts.isNull())
      for (JsonVariantConst a : parts) {
        OStr nm;
        getStr(a["athlete"]["displayName"], nm);
        if (pn == 0 && nm.ok) pl.who = nm.v;
        if (pn == 1 && nm.ok && (pl.kind == PlayKind::Goal || pl.kind == PlayKind::Sub)) pl.who2 = nm.v;
        if (++pn >= 2) break;
      }
    out.plays.push_back(pl);
  }
  if (out.plays.empty()) {
    out = MatchReplay{};
    return Status::FormatError;
  }
  if (!out.half) out.half = std::min(prev, 45 * 60);
  out.total = prev + 60;
  out.teamEspnId = teamEspnId;
  // 両チームの先発（ピッチに並べるのに使う）。読めなくても、出来事の再生はできる
  if (parseEspnSheet(root, out.homeEspnId, out.sheets[0]) != Status::Ok) out.sheets[0] = TeamSheet{};
  if (parseEspnSheet(root, out.awayEspnId, out.sheets[1]) != Status::Ok) out.sheets[1] = TeamSheet{};
  return Status::Ok;
}

}  // namespace pl

// ================================================================ 試合中のスタッツの記録
namespace pl {

int clockSec(const std::string& c) {
  int base = 0, add = 0;
  const int n = std::sscanf(c.c_str(), "%3d'+%2d", &base, &add);
  if (n < 1 || base < 0 || base > 130 || add < 0 || add > 30) return -1;
  if (n < 2) add = 0;
  return (base + add) * 60;
}

std::string snapLine(int t, const MatchStats& s) {
  const OStr *ph = &s.homeStat[0], *pa = &s.awayStat[0], *nh = &s.homeStat[4], *na = &s.awayStat[4], *ah = &s.homeStat[5], *aa = &s.awayStat[5];
  if (t < 0 || !ph->ok || !pa->ok || !nh->ok || !na->ok || !ah->ok || !aa->ok) return "";
  char b[96];
  std::snprintf(b, sizeof b, "%d %d %d %d %d %d %d\n", t, static_cast<int>(std::atof(ph->v.c_str()) * 10 + 0.5),
                static_cast<int>(std::atof(pa->v.c_str()) * 10 + 0.5), std::atoi(nh->v.c_str()), std::atoi(na->v.c_str()),
                std::atoi(ah->v.c_str()), std::atoi(aa->v.c_str()));
  return b;
}

bool parseSnapLine(const char* line, StatSnap& o) {
  if (!line) return false;
  StatSnap x;
  if (std::sscanf(line, "%d %d %d %d %d %d %d", &x.t, &x.possH, &x.possA, &x.passH, &x.passA, &x.accH, &x.accA) != 7) return false;
  if (x.t < 0 || x.t > 4 * 3600 || x.possH < 0 || x.possH > 1000 || x.possA < 0 || x.possA > 1000) return false;
  if (x.passH < 0 || x.passH > 5000 || x.passA < 0 || x.passA > 5000 || x.accH < 0 || x.accH > x.passH || x.accA < 0 || x.accA > x.passA) return false;
  o = x;
  return true;
}

}  // namespace pl
