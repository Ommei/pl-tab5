// PC上のウィンドウでTab5と同じ画面を表示する。
//   pl_sim.exe [プロジェクトのフォルダ] [シナリオ]      … ウィンドウで操作（マウスがタッチの代わり）
//   pl_sim.exe [プロジェクトのフォルダ] --shots [出力先] … 全シナリオ・全タブの画像を保存して終了
#include <M5Unified.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "sim_store.h"
#include "store.h"
#include "ui.h"

#if defined(SDL_h_)

static std::string gRoot = ".", gScenario = "live", gShots;

static void saveBmp(const std::string& path) {
  const int w = M5.Display.width(), h = M5.Display.height();
  std::vector<lgfx::rgb888_t> px(static_cast<size_t>(w) * h);
  M5.Display.readRect(0, 0, w, h, px.data());
  const int rowBytes = (w * 3 + 3) & ~3;
  const uint32_t size = 54 + rowBytes * h;
  uint8_t hd[54] = {'B', 'M'};
  auto u32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) hd[o + i] = (v >> (8 * i)) & 0xFF; };
  u32(2, size); u32(10, 54); u32(14, 40); u32(18, w); u32(22, h);
  hd[26] = 1; hd[28] = 24; u32(34, rowBytes * h);
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return;
  fwrite(hd, 1, 54, f);
  std::vector<uint8_t> row(rowBytes);
  for (int y = h - 1; y >= 0; --y) {
    for (int x = 0; x < w; ++x) {
      const lgfx::rgb888_t& p = px[static_cast<size_t>(y) * w + x];
      row[x * 3] = p.b; row[x * 3 + 1] = p.g; row[x * 3 + 2] = p.r;
    }
    fwrite(row.data(), 1, rowBytes, f);
  }
  fclose(f);
}

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  simLoad(gScenario, gRoot);
  ui::begin();
}

void loop() {
  if (!gShots.empty()) {
    static const char* tabs[] = {"home", "team", "table", "calendar", "replay", "settings"};
    static const char* scenarios[] = {"live", "ok", "partial", "fail", "allfail", "loading", "nofav", "nomatch", "backup"};
    for (const char* sc : scenarios) {
      simLoad(sc, gRoot);
      for (int t = 0; t < 6; ++t) {
        ui::setTab(t);
        ui::loop();
        saveBmp(gShots + "/" + sc + "_" + tabs[t] + ".bmp");
      }
    }
    // ほかの4リーグ: 設定画面でリーグのボタンを押して切り替える
    static const char* leagues[] = {"pl", "laliga", "bundesliga", "seriea", "ligue1"};
    simLoad("ok", gRoot);
    for (int l = 1; l < 5; ++l) {
      ui::setTab(5);
      ui::loop();
      ui::tap(24 + l * 248 + 120, 105);
      ui::loop();
      for (int t = 0; t < 6; ++t) {
        ui::setTab(t);
        ui::loop();
        saveBmp(gShots + "/league_" + leagues[l] + "_" + tabs[t] + ".bmp");
      }
    }
    ui::setTab(5);
    ui::loop();
    ui::tap(24 + 120, 105);  // プレミアリーグに戻す
    ui::loop();
    // 試合が無い日のカレンダー
    for (const char* sc : {"desk", "desk_nofav", "desk_fail"}) {
      simLoad(sc, gRoot);
      ui::setTab(0);
      ui::loop();
      saveBmp(gShots + "/" + sc + ".bmp");
    }


    // Wi-Fi設定: 実際の操作と同じ順にタッチして、各段階を保存する
    auto settle = [](int ms) {
      for (int t = 0; t < ms; t += 350) {
        lgfx::delay(350);
        ui::loop();
      }
    };
    auto shot = [&](const char* name) {
      ui::loop();
      saveBmp(gShots + "/wifi_" + name + ".bmp");
    };
    // キーボードのキーの位置（ui.cpp の配置と同じ計算）
    auto key = [&](int row, int col, int n) {
      const int kw = 116, kh = 74, gap = 8, ky0 = 720 - 16 - (5 * kh + 4 * gap);
      const int x0 = 24 + (1232 - (n * kw + (n - 1) * gap)) / 2;
      ui::tap(x0 + col * (kw + gap) + kw / 2, ky0 + row * (kh + gap) + kh / 2);
      ui::loop();
    };
    // APIキーの設定: 保存済みのキーを消し、入力し直す
    simLoad("ok", gRoot);
    ui::setTab(5);
    ui::loop();
    saveBmp(gShots + "/apikey_1_settings.bmp");
    ui::tap(640, 550);  // 設定画面の「APIキー設定」
    ui::loop();
    saveBmp(gShots + "/apikey_2_replace.bmp");
    ui::tap(974, 38);   // キーを消す
    ui::loop();
    saveBmp(gShots + "/apikey_3_cleared.bmp");
    ui::tap(640, 550);
    ui::loop();
    for (int k = 0; k < 3; ++k)
      for (int c : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}) key(k == 1 ? 1 : 0, c, 10);
    key(2, 0, 9);  // a
    key(2, 2, 9);  // d
    saveBmp(gShots + "/apikey_4_typing.bmp");
    ui::tap(974, 38);   // 保存
    ui::loop();
    saveBmp(gShots + "/apikey_5_saved.bmp");

    // 順位表の切り替え: 得点ランキングとアシストランキング
    simLoad("ok", gRoot);
    ui::setTab(2);
    ui::loop();
    ui::tap(640, 106);
    ui::loop();
    saveBmp(gShots + "/table_goals.bmp");
    ui::scroll(400);  // 一覧を下へ進める
    ui::loop();
    saveBmp(gShots + "/table_goals_scrolled.bmp");
    ui::setTab(2);    // 全体を描き直しても同じ位置のまま
    ui::loop();
    saveBmp(gShots + "/table_goals_scrolled_redraw.bmp");
    ui::tap(1053, 106);
    ui::loop();
    saveBmp(gShots + "/table_assists.bmp");
    simLoad("fail", gRoot);
    ui::loop();
    saveBmp(gShots + "/table_assists_fail.bmp");
    simLoad("ok", gRoot);
    ui::tap(226, 106);
    ui::loop();

    // 試合の詳細: 日程で日を選び、試合を押す。データの状態の画面も撮る
    simLoad("ok", gRoot);
    ui::setTab(3);
    ui::loop();
    ui::tap(190, 540);   // 試合のある日（21日）
    ui::loop();
    ui::tap(1040, 181);  // 右の一覧の1試合目
    ui::loop();
    saveBmp(gShots + "/match_1_detail.bmp");
    ui::tap(1181, 38);  // 閉じる
    ui::loop();
    // 選手の詳細: チームの画面で選手を押す
    ui::setTab(1);
    ui::loop();
    ui::tap(332, 270);  // 「選手」に切り替える
    ui::loop();
    saveBmp(gShots + "/team_squad.bmp");
    ui::tap(400, 579);  // 一覧の6人目
    ui::loop();
    saveBmp(gShots + "/player_detail.bmp");
    ui::tap(1181, 38);  // 閉じる
    ui::loop();
    ui::tap(124, 270);  // 「概要」に戻す
    ui::loop();
    // リプレイ: 途中、得点の場面（ボールが飛んでいるところ、入ったあと）、最後
    ui::setTab(4);
    ui::loop();
    struct RpShot {
      const char* name;
      int sec, scene;
    };
    for (const RpShot& rs : {RpShot{"replay_1_shot_move", 959, 300}, RpShot{"replay_2_shot_fly", 959, 800}, RpShot{"replay_3_quiet", 3400, -1},
                             RpShot{"replay_4_goal_fly", 4217, 800}, RpShot{"replay_4b_goal_slide", 4217, 1250}, RpShot{"replay_5_goal_in", 4217, 2600}, RpShot{"replay_6_goal2", 4768, 2600},
                             RpShot{"replay_7_end", 6000, -1}, RpShot{"replay_a_card", 492, 900}, RpShot{"replay_b_sub_out", 3970, 350},
                             RpShot{"replay_c_sub_in", 3970, 1100}}) {
      ui::replaySeek(rs.sec, rs.scene);
      ui::loop();
      ui::loop();
      saveBmp(gShots + "/" + rs.name + ".bmp");
    }
    // 環境変数 PL_SIM_SEEK（試合内の秒）で、その時刻の場面を追加で撮る（別の試合に差し替えたときの確認用）
    if (const char* sk = getenv("PL_SIM_SEEK")) {
      for (int ms : {300, 800, 1400, 2600}) {
        ui::replaySeek(atoi(sk), ms);
        ui::loop();
        ui::loop();
        saveBmp(gShots + "/replay_x_seek_" + std::to_string(ms) + ".bmp");
      }
    }
    // チームを選ぶ画面と、別のチームを選んだあと
    ui::replaySeek(-1, -1);
    ui::loop();
    ui::tap(68, 122);
    ui::loop();
    saveBmp(gShots + "/replay_8_team.bmp");
    ui::tap(384, 142);
    ui::loop();
    ui::loop();
    saveBmp(gShots + "/replay_9_other.bmp");
    ui::setTab(5);
    ui::loop();
    ui::tap(640, 656);  // データの状態
    ui::loop();
    saveBmp(gShots + "/status_1.bmp");
    ui::tap(1181, 38);
    ui::loop();
    simLoad("backup", gRoot);
    ui::setTab(5);
    ui::loop();
    ui::tap(640, 656);
    ui::loop();
    saveBmp(gShots + "/status_2_backup.bmp");
    ui::tap(1181, 38);
    ui::loop();

    // 天気の地域: 一覧を開いて、大阪を選ぶ
    simLoad("ok", gRoot);
    ui::setTab(5);
    ui::loop();
    ui::tap(1054, 550);  // 設定画面の「天気の地域」
    ui::loop();
    saveBmp(gShots + "/city_1_list.bmp");
    ui::tap(24 + 2 * 155 + 70, 92 + 3 * 90 + 40);  // 4段目の3番目 = 大阪
    ui::loop();
    saveBmp(gShots + "/city_2_selected.bmp");
    simLoad("desk", gRoot);
    ui::setTab(0);
    ui::loop();
    saveBmp(gShots + "/city_3_desk_osaka.bmp");
    ui::setTab(5);
    ui::loop();
    ui::tap(1054, 550);
    ui::loop();
    ui::tap(24 + 4 * 155 + 70, 92 + 1 * 90 + 40);  // 2段目の5番目 = 東京（元に戻す）
    ui::loop();

    // 更新: 最新・失敗・未設定の表示と、新しい版を見つけて書き込むまでの流れ
    {
      auto openUpd = [&](const char* mode) {
        simSetUpdate(mode);
        simLoad("ok", gRoot);
        ui::setTab(5);
        ui::loop();
        ui::tap(226, 656);  // 設定画面の「更新」
        ui::loop();
      };
      auto closeUpd = [&]() {
        ui::tap(1181, 38);  // 閉じる
        ui::loop();
      };
      auto upShot = [&](const char* name) {
        ui::loop();
        saveBmp(gShots + "/update_" + name + ".bmp");
      };
      openUpd("latest");
      upShot("1_checking");
      settle(1000);
      upShot("2_uptodate");
      closeUpd();
      openUpd("fail");
      settle(1000);
      upShot("3_failed");
      closeUpd();
      openUpd("notset");
      upShot("4_notset");
      closeUpd();
      openUpd("new");
      settle(1000);
      upShot("5_available");
      closeUpd();
      upShot("6_settings_badge");
      ui::tap(226, 656);
      ui::loop();
      ui::tap(640 + 40 + 150, 122 + 368 + 34);  // 更新する
      settle(1800);
      upShot("7_downloading");
      settle(2800);
      upShot("8_done");
      settle(3000);  // PC版では、再起動の代わりに「最新の版」に戻る
      closeUpd();
    }

    // 初期化: 確認の画面でキャンセルし、もう一度開いて実行する（後の場面に影響するので、いちばん最後に撮る）
    auto resetShots = [&]() {
      simLoad("ok", gRoot);
      ui::setTab(5);
      ui::loop();
      ui::tap(1054, 656);  // 設定画面の「初期化」
      ui::loop();
      saveBmp(gShots + "/reset_1_confirm.bmp");
      ui::tap(640 - 40 - 150, 122 + 368 + 34);  // キャンセル
      ui::loop();
      saveBmp(gShots + "/reset_2_cancelled.bmp");
      ui::tap(1054, 656);
      ui::loop();
      ui::tap(640 + 40 + 150, 122 + 368 + 34);  // 初期化する
      ui::loop();
      saveBmp(gShots + "/reset_3_running.bmp");
    };

    simLoad("nowifi", gRoot);
    ui::setTab(5);
    ui::loop();
    ui::tap(226, 550);  // 設定画面の「Wi-Fi設定」
    shot("1_scanning");
    settle(1600);
    shot("2_list");
    ui::tap(600, 160);   // 1番目のネットワーク
    shot("3_keys_empty");
    for (int i = 0; i < 8; ++i) key(3, 2, 10);  // x を8回（4段目は大文字キーの分だけ右にずれるので下で直接指定）
    for (int i = 0; i < 8; ++i) {
      ui::tap(24 + 178 + 8 + 1 * 124 + 58, 720 - 16 - 402 + 3 * 82 + 37);  // 4段目の2番目 = x
      ui::loop();
    }
    shot("4_keys_masked");
    ui::tap(974, 38);    // 接続
    shot("5_connecting");
    settle(2200);
    shot("6_failed");
    for (int i = 0; i < 8; ++i) {
      ui::tap(1280 - 24 - 89, 720 - 16 - 402 + 3 * 82 + 37);  // 1文字消す
      ui::loop();
    }
    ui::tap(24 + 89, 720 - 16 - 402 + 3 * 82 + 37);  // 大文字
    ui::loop();
    key(1, 4, 10);                                   // T
    for (int c : {8, 9, 4, 3}) key(1, c, 10);        // o p t r
    ui::tap(24 + 120, 720 - 16 - 402 + 4 * 82 + 37); // 記号
    ui::loop();
    shot("7_symbols");
    key(1, 1, 10);                                   // @
    key(0, 1, 10);                                   // 2
    key(0, 6, 10);                                   // 7
    ui::tap(1280 - 24 - 116, 720 - 16 - 402 + 4 * 82 + 37);  // 文字を表示
    shot("8_keys_shown");
    ui::tap(974, 38);    // 接続
    settle(2200);
    shot("9_connected");
    resetShots();
    fflush(nullptr);
    _Exit(0);
  }
  M5.update();
  if (getenv("PL_SIM_DEBUG")) {
    auto t = M5.Touch.getDetail();
    if (t.isPressed() || t.wasReleased()) { printf("touch x=%d y=%d pressed=%d clicked=%d\n", t.x, t.y, t.isPressed(), t.wasClicked()); fflush(stdout); }
  }
  ui::loop();
  lgfx::delay(10);
}

static int userFunc(bool* running) {
  setup();
  do {
    loop();
  } while (*running);
  return 0;
}

int main(int argc, char** argv) {
  if (argc > 1) gRoot = argv[1];
  if (argc > 3 && std::string(argv[2]) == "--shots")
    gShots = argv[3];
  else if (argc > 2)
    gScenario = argv[2];
  return lgfx::Panel_sdl::main(userFunc, 128);
}

#endif
