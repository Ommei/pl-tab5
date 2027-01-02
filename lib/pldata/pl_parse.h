// 取得したJSONを検証しながら pl_models.h の入れ物に詰める。
// どの関数も例外を投げず、壊れたデータを渡しても落ちない。
//   - 全体の構造が違う       → Status::FormatError を返す
//   - 個々の項目が欠けている → その項目だけ ok=false にして続ける
#pragma once
#include <ArduinoJson.h>

#include <utility>

#include "pl_models.h"

namespace pl {

// ---- 取得時に不要な項目を捨てるためのフィルター ----
void filterFdStandings(JsonDocument& f);
void filterFdMatches(JsonDocument& f);
void filterFdTeams(JsonDocument& f);
void filterEspnTeams(JsonDocument& f);
void filterEspnRoster(JsonDocument& f);
void filterEspnBio(JsonDocument& f);
void filterEspnSchedule(JsonDocument& f);
void filterEspnSummary(JsonDocument& f);
void filterEspnScoreboard(JsonDocument& f);

// ---- football-data.org ----
Status parseFdStandings(JsonVariantConst root, Standings& out);
Status parseFdMatches(JsonVariantConst root, std::vector<Match>& out);
Status parseFdTeams(JsonVariantConst root, std::vector<Team>& out);

// ---- ESPN ----
Status parseEspnTeams(JsonVariantConst root, std::vector<EspnTeam>& out);
Status parseEspnRoster(JsonVariantConst root, std::vector<Player>& out);
// 選手の所属歴。所属歴が1件も無い選手もいるので、空でも成功として扱う
Status parseEspnBio(JsonVariantConst root, PlayerBio& out);
// ESPNの在籍時期の書き方（"2016-2017, 2018-2020"、"2020-CURRENT"）を、画面用に直す
std::string fmtSeasons(const std::string& s);
// 選手ごとの所属歴のアドレス。league は kLeagues の espn（例: "eng.1"）
std::string espnBioUrl(const char* league, const std::string& playerId);
// チームの日程から、終了済みで最も新しい試合のIDを取り出す。
Status parseEspnLastFinished(JsonVariantConst root, std::string& eventId);
Status parseEspnSummary(JsonVariantConst root, MatchStats& out);
Status parseEspnScoreboard(JsonVariantConst root, std::vector<LiveMatch>& out);

// チームの日程（ESPN）から、開始時刻が utc にいちばん近い試合のIDを探す。36時間以上離れていれば見つからない扱い。
Status parseEspnEventNear(JsonVariantConst root, int64_t utc, std::string& id);

// ---- 選手の成績ランキング（ESPN）----
void filterEspnLeaders(JsonDocument& f);
// 得点とアシストの一覧。どちらも読めなければ FormatError。選手ごとの欠けた項目は、その項目だけ ok=false にする。
Status parseEspnLeaders(JsonVariantConst root, Leaders& out);

// ---- 天気（Open-Meteo）----
void filterWeather(JsonDocument& f);
// 枠（current と daily）が無ければ FormatError。項目単位の欠けは、その項目だけ ok=false にする。
Status parseWeather(JsonVariantConst root, Weather& out);
Sky skyOf(int wmoCode);          // 天気コードを、絵にする単位にまとめる
const char* skyName(Sky sky);    // 画面に出す名前（晴れ、くもり など）
std::string weatherUrl(int city);  // 取得先のアドレス（地域の番号が範囲外なら東京）

// ---- 天気（気象庁の予報）----
// 日ごとの天気・最高最低気温・降水確率は、気象庁の発表を使う（Open-Meteo の1日の天気は、その日でいちばん悪い
// 時間帯のものになり、雨寄りに出るため）。今の気温と湿度は Open-Meteo のまま。
std::string jmaForecastUrl(int city);
void filterJmaForecast(JsonDocument& f);
// area: その都市が入る地域の順番。日が1つも読めなければ FormatError。天気コードは Open-Meteo と同じ番号（WMO）に直して入れる。
Status parseJmaForecast(JsonVariantConst root, int area, std::vector<DayWeather>& out);
// 気象庁の発表は、当日の最低が朝の発表から、最高も夕方の発表から無くなる。
// 欠けている最高・最低を、同じ日の backup（Open-Meteo）の値で埋める
void fillDayTemps(std::vector<DayWeather>& days, const std::vector<DayWeather>& backup);
int jmaToWmo(int jmaCode);  // 気象庁の天気コード（100〜450）を、絵にする単位の番号に直す。分からなければ -1

// ---- ファームウェアの更新 ----
void filterUpdateManifest(JsonDocument& f);
// 更新情報を読む。1項目でも欠けていたり形式が違えば FormatError（その更新は使わない）。
Status parseUpdateManifest(JsonVariantConst root, UpdateManifest& out);

// ---- 予備のデータ元 ----
void filterFdTeam(JsonDocument& f);          // football-data.org のチーム詳細（選手名簿）
void filterEspnStandings(JsonDocument& f);
void filterFplBootstrap(JsonDocument& f);    // FPL: チームと全選手
void filterFplFixtures(JsonDocument& f);     // FPL: 全380試合

// 順位表（ESPN）。チームは teams の espnId で対応づける。
Status parseEspnStandings(JsonVariantConst root, const std::vector<Team>& teams, Standings& out);
// 選手名簿（football-data.org）。背番号は含まれない。today は年齢の計算に使う日本時間の通算日（不明なら-1）。
Status parseFdSquad(JsonVariantConst root, int64_t today, std::vector<Player>& out);
// FPLのチーム一覧を読み、名前と略称で teams に対応づける。
Status parseFplTeams(JsonVariantConst root, const std::vector<Team>& teams, std::vector<FplTeam>& out);
// FPLの選手のうち、fplTeamId のチームの選手だけを取り出す。国籍は含まれない。
Status parseFplRoster(JsonVariantConst root, int fplTeamId, int64_t today, std::vector<Player>& out);
// FPLの日程を Match に変換する。
Status parseFplFixtures(JsonVariantConst root, const std::vector<FplTeam>& fpl, const std::vector<Team>& teams,
                        std::vector<Match>& out);
// FPLの日程から、teamId のチームの直近の終了済み試合を取り出す（スコア、カード、セーブのみ）。
Status parseFplLastMatch(JsonVariantConst root, const std::vector<FplTeam>& fpl, const std::vector<Team>& teams,
                         int teamId, MatchStats& out);
// 日程のデータから、now の前後の試合をライブ表示用に取り出す（得点者は含まれない）。
void liveFromMatches(const std::vector<Match>& matches, const std::vector<Team>& teams, int64_t now,
                     std::vector<LiveMatch>& out);

// ---- 細かいポジション（ESPNの試合ごとの先発データ）----
void filterEspnLineup(JsonDocument& f);
// チームの日程から、終了済みの試合のIDを新しい順に最大 n 件取り出す。
Status parseEspnFinishedIds(JsonVariantConst root, size_t n, std::vector<std::string>& ids);
// 試合の先発選手について「選手ID → 細かいポジション」を out に追記する（teamEspnId のチームのみ）。
Status parseEspnLineup(JsonVariantConst root, const std::string& teamEspnId,
                       std::vector<std::pair<std::string, std::string>>& out);
// ESPNのポジション表記（CD-L, LF など）を、一般的な略称（CB, LW など）にする。対象外は空文字。
std::string detailPos(const char* espnAbbr);
// 集計結果を名簿に反映する。先発した試合が無い選手は、元の大きな括り（GK/DF/MF/FW）のまま。
void applyDetailPos(std::vector<Player>& roster, const std::vector<std::pair<std::string, std::string>>& starts);
// ポジションの略称を大きな括りに戻す: 0=GK, 1=DF, 2=MF, 3=FW, -1=不明
int posGroup(const std::string& pos);

// ---- チームの画面（先発の並び、直接対決、順位の推移、強さの棒）----
void filterEspnSheet(JsonDocument& f);
// 試合の詳細から、teamEspnId のチームの先発と並びを取り出す。先発が1人も読めなければ FormatError。
// 並び（rows と各選手の row/col）は、フォーメーションの数字と人数が合うときだけ作る。
Status parseEspnSheet(JsonVariantConst root, const std::string& teamEspnId, TeamSheet& out);
// 先発をフォーメーションの列に割り当てる（parseEspnSheet の中で使う。テスト用に公開）
void layoutSheet(TeamSheet& s);
// チームの日程（今後の試合）から、now 以降でいちばん早い試合のIDを取り出す。
Status parseEspnNextId(JsonVariantConst root, int64_t now, std::string& eventId);
void filterEspnH2H(JsonDocument& f);
// 試合の詳細から、teamEspnId のチームと相手の過去の対戦を取り出す。対戦が1つも無くても成功（初対戦）。
Status parseEspnH2H(JsonVariantConst root, const std::string& teamEspnId, HeadToHead& out);
// 終了した試合から、節ごとの順位を計算する（勝ち点、得失点差、得点の順。同じなら元の並び順）。
// 半分以上の試合が終わった節までを数える。節の番号が無い日程（予備のデータ）では rounds が0になる。
void calcRankTrend(const std::vector<Match>& matches, RankTrend& out);
// 順位表から、得点力（1試合あたりの得点）と守備力（1試合あたりの失点）を作る。
// 順位表にそのチームが無い、または試合数が0なら ok=false。
TeamGauge calcGauge(const Standings& st, int teamId);

// ---- 試合のリプレイ ----
// 先発の並び（filterEspnSheet）とリプレイの両方に要る項目を残す。同じ試合の詳細を1回の通信で済ませるために使う。
void filterEspnRecap(JsonDocument& f);
// 試合の詳細から、位置つきの出来事を時刻順に取り出す。両チームが読めない、または出来事が1つも無ければ FormatError。
// 同じ出来事が2回入っていることがあるので、IDで1つにまとめる。座標が範囲外の出来事は、位置なしとして扱う。
Status parseEspnReplay(JsonVariantConst root, const std::string& teamEspnId, MatchReplay& out);

// ---- 試合中のスタッツの記録 ----
// 試合中の時計の表示（例: 67'、45'+2'）を、試合内の秒にする。読めなければ -1
int clockSec(const std::string& displayClock);
// その時点のスタッツを、保存用の1行にする（改行つき）。支配率かパスが読めていなければ空
std::string snapLine(int t, const MatchStats& s);
// 保存してある1行を読む。形が違う、値が範囲外なら false
bool parseSnapLine(const char* line, StatSnap& out);

// ---- 選手データの保存（本体内蔵のCSVファイル）----
// 変わりにくい項目（ID、名前、背番号、ポジション、国籍、生年月日）をCSVにする。年齢は保存しない。
//   1行目: #pl-tab5-roster,1,<チームの名前>,<保存した日（日本時間の通算日）>
//   2行目: id,name,jersey,pos,nation,birth
std::string rosterToCsv(const std::vector<Player>& roster, const std::string& teamKey, int64_t savedDay);
// CSVを読む。壊れている、別チームのもの、形式の版が違う場合は FormatError。
Status rosterFromCsv(const std::string& csv, const std::string& teamKey, std::vector<Player>& out, int64_t& savedDay);
// 新しく取得した名簿に、保存済みの名簿から足りない項目を補う。
// 新しい方に細かいポジションが無く（DF/MF/FWのまま）、保存済みに同じ括りの細かいポジションがあれば、それを残す。
void mergeRoster(std::vector<Player>& fresh, const std::vector<Player>& saved);
// 生年月日が分かる選手の年齢を、today（日本時間の通算日）時点で計算し直す。
void refreshAges(std::vector<Player>& roster, int64_t today);

// ---- 補助 ----
// football-data.org のチームに、名前が一致するESPNのチームIDを書き込む。対応できた数を返す。
int mapEspnIds(std::vector<Team>& teams, const std::vector<EspnTeam>& espn);
// "1995-09-15" の生年月日から、today（日本時間の通算日）時点の年齢を求める。
bool ageFromBirth(const char* ymd, int64_t today, int& age);
// "2026-12-27T19:00Z" や "2026-12-27T19:00:00Z" をエポック秒にする。
bool parseIsoUtc(const char* s, int64_t& out);
// アクセント付きの文字（ã, Ø など）をASCIIに置き換える。日本語フォントに無い文字の対策。
std::string foldLatin(const std::string& s);
// チーム名の比較用に正規化する（小文字化、FC・AFC・記号の除去）。
std::string normName(const std::string& s);
// エポック秒を日本時間の文字列にする。kind: 0="12/28(月) 04:00", 1="04:00", 2="12/28(月)"
std::string fmtJst(int64_t epoch, int kind);
// エポック秒を日本時間の年月日と曜日（0=日曜）に分解する。
void jstYmd(int64_t epoch, int& y, int& m, int& d, int& wd);
// 日本時間の年月日を、1970-01-01からの通算日にする（月や日のはみ出しは繰り上げ・繰り下げされる）。
int64_t jstDayIndex(int y, int m, int d);
// エポック秒が日本時間で通算何日目か。
int64_t jstDayOf(int64_t epoch);
int daysInMonth(int y, int m);
// 通算日の曜日（0=日曜）。
int weekdayOf(int64_t dayIndex);
// 日本の祝日の名前。祝日でなければ nullptr。振替休日と国民の休日を含む（2022年以降の制度で計算）。
const char* jpHoliday(int y, int m, int d);

}  // namespace pl
