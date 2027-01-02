// 動作を決める定数。
#pragma once

namespace cfg {

// ---- データ元 ----
// リーグごとのコード（PL, eng.1 など）は pl_models.h の kLeagues にあり、下のアドレスの後ろに付ける。
constexpr const char* kFdBase = "https://api.football-data.org/v4/competitions/";
constexpr const char* kEspnBase = "https://site.api.espn.com/apis/site/v2/sports/soccer/";
constexpr const char* kEspnStandingsBase = "https://site.api.espn.com/apis/v2/sports/soccer/";
constexpr const char* kFplBase = "https://fantasy.premierleague.com/api";  // Fantasy Premier League（予備）
// 天気は Open-Meteo（https://open-meteo.com/）。アドレスは pl::weatherUrl が組み立てる。無料の利用は非商用のみ。

// ---- 更新間隔（秒）----
constexpr unsigned kTeamsSec = 12 * 3600;
constexpr unsigned kStandingsSec = 600;
constexpr unsigned kStandingsLiveSec = 120;  // 試合中
constexpr unsigned kMatchesSec = 1800;
constexpr unsigned kMatchesLiveSec = 300;
constexpr unsigned kMatchesFullSec = 6 * 3600;  // シーズン全体の日程を取り直す間隔（ふだんは直近だけを取る）
constexpr unsigned kLiveSec = 300;
constexpr unsigned kSnapSec = 170;         // 試合中にスタッツを記録する間隔（約3分）
constexpr unsigned kReplayPreSec = 3 * 3600;  // 全チームのリプレイ用の試合を、取り直して回る間隔
constexpr unsigned kRecapFreshSec = 600;  // 終わった直後の試合の詳細を、取り直すまでの時間
constexpr unsigned kLiveActiveSec = 30;  // 試合中と試合開始の15分前から
constexpr unsigned kRosterSec = 6 * 3600;
constexpr unsigned kStatsSec = 600;
constexpr unsigned kTeamViewSec = 1800;          // チームの画面（直近の先発、次の相手との過去の対戦）を見直す間隔
constexpr unsigned kSheetKeepSec = 30 * 86400;   // 終わった試合の先発は変わらないので、保存分をこの期間そのまま使う
constexpr unsigned kH2HKeepSec = 86400;          // 過去の対戦は、次の試合が終わるまで変わらない
constexpr unsigned kPrefetchSec = 600;      // 表示していないリーグを裏で更新する間隔（1回に1リーグ。4リーグを一巡するのに40分）
constexpr unsigned kPrefetchIdleSec = 90;   // 最後に画面を操作してから、これだけ経つまで裏での更新を始めない
constexpr unsigned kBioSec = 30 * 86400;       // 選手の所属歴は、これより古くなったら取り直す（移籍のときしか変わらない）
constexpr unsigned kBioRosterSec = 7 * 86400;  // 所属歴を集めるときに使う各チームの名簿は、これより古くなったら取り直す
constexpr unsigned kBioPassSec = 86400;        // 全選手を一巡したあと、次に見直すまでの間隔
constexpr unsigned kCrawlIdleSec = 20;         // 最後に画面を操作してから、これだけ経つまで所属歴の収集を始めない
constexpr unsigned kLeadersSec = 1800;       // 選手の成績ランキング
constexpr unsigned kWeatherSec = 1800;   // 天気
constexpr unsigned kWeatherStaleSec = 3 * 3600;  // これより古い天気は、更新に失敗したら表示しない
constexpr unsigned kRetrySec = 60;       // 失敗した後の再試行
constexpr unsigned kLiveStaleSec = 180;  // これより古いライブ情報は、更新に失敗したら表示しない

// ---- ファームウェアの更新（Wi-Fi経由）----
// 版を上げるときは kFwVersion を1つ増やし、kFwName を書き換える。手順は docs/update.md。
constexpr int kFwVersion = 4;
constexpr const char* kFwName = "1.0.3";
// 更新情報（JSON）の置き場所。https のみ。空にすると更新機能は「未設定」と表示して何もしない。
// GitHub のリリースの「最新版」を指す。新しいリリースを公開すると、ここが自動でその版に切り替わる。
// 自分でビルドして配る人（フォーク）は、自分の置き場所と自分の鍵（src/update_key.h）に置き換えること。
constexpr const char* kUpdateUrl = "https://github.com/Ommei/pl-tab5/releases/latest/download/update.json";
constexpr unsigned kUpdateNoticeMs = 4000;  // 書き込みの前に「画面が消えます」と知らせておく時間
constexpr unsigned kUpdateCheckSec = 24 * 3600;  // 新しい版があるかを自動で確かめる間隔

// ---- 画面 ----
constexpr int kBrightDay = 160;    // 0〜255
constexpr int kBrightNight = 40;
constexpr int kNightFromHour = 0;  // この時刻から
constexpr int kNightToHour = 7;    // この時刻の前まで暗くする

}  // namespace cfg
