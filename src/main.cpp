// サッカー応援ディスプレイ（M5Stack Tab5）
#include <M5Unified.h>

#include "net.h"
#include "pl_parse.h"
#include "store.h"
#include "ui.h"

// 更新した直後の版は「仮の状態」で起動する。正常に動いたことを確かめてから確定するので、
// 起動時の自動確定は止める（確定の前に再起動すると、ブートローダーが前の版に戻す）。
extern "C" bool verifyRollbackLater() { return true; }

void setup() {
  auto cfg = M5.config();
  // 表示用の画面を2枚持つ。見えていない方に描いてから切り替えるので、描きかけの絵が見えない（Tab5で有効）
  M5.Display.setBufferCount(2);
  M5.begin(cfg);
#ifdef PL_DEBUG_SERIAL
  Serial.begin(115200);
#endif
  M5.Speaker.setVolume(140);
  store::begin();  // 設定の読み込み、Wi-Fi接続、定期更新の開始
  ui::begin();
}

#ifdef PL_DEBUG_SERIAL
// 確認用（tab5-debug でビルドしたときだけ入る）: USBのシリアルから画面の取り込みとタッチの代行ができる。
//   S        … 画面の大きさを送る
//   R y0 y1  … 表示中の画面の y0〜y1 行を送る
//   T x y    … その位置をタッチしたことにする
//   D dy     … 表示中の一覧を dy ピクセル進め、描画にかかった時間を送る
//   P        … 直近の描画にかかった時間を送る
//   B        … 電池の残量・充電・電圧・電流を送る
//   A        … 傾きセンサー（加速度）の値を送る
//   L        … SDカードの中身の一覧を送る
//   WIPE-SD  … SDカードの中身をすべて消す（元に戻せない）
void debugSerial() {
  static String line;
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c != '\n') {
      if (line.length() < 260) line += c;
      continue;
    }
    line.trim();
    int x = 0, y = 0;
    int y0 = 0, y1 = 0;
    if (line == "PPA") {
      ui::debugPpa(Serial);
    } else if (line == "A") {
      float ax = 0, ay = 0, az = 0;
      const bool ok = M5.Imu.update() && M5.Imu.getAccel(&ax, &ay, &az);
      Serial.printf("\nPLACC %d %.2f %.2f %.2f flip=%d\n", ok ? 1 : 0, ax, ay, az, store::flipped() ? 1 : 0);
    } else if (line == "WIPE-SD") {
      store::debugSdWipe(Serial);
    } else if (line == "L") {
      store::debugSd(Serial);
    } else if (line == "S") {
      ui::debugShot(Serial, -1, -1);
    } else if (sscanf(line.c_str(), "R %d %d", &y0, &y1) == 2) {
      ui::debugShot(Serial, y0, y1);
    } else if (sscanf(line.c_str(), "D %d", &x) == 1) {
      ui::scroll(x);
      ui::loop();
      Serial.printf("\nPLDRAW %u %u\n", ui::lastDrawMs(), ui::lastPushMs());
    } else if (line.startsWith("V ")) {
      // 署名の確認を試す: V <署名128桁> <SHA-256 64桁> <番号> <大きさ> <名前>
      char sig[129] = "", sha[65] = "", name[25] = "";
      int ver = 0;
      unsigned size = 0;
      int res = -1;
      if (sscanf(line.c_str(), "V %128s %64s %d %u %24s", sig, sha, &ver, &size, name) == 5) {
        JsonDocument d;
        d["version"] = ver;
        d["name"] = name;
        d["url"] = "https://example.com/firmware.bin";
        d["size"] = size;
        d["sha256"] = sha;
        d["sig"] = sig;
        pl::UpdateManifest m;
        res = pl::parseUpdateManifest(d, m) == pl::Status::Ok ? (verifyUpdateSig(m) ? 1 : 0) : -1;
      }
      Serial.printf("\nPLSIG %d\n", res);
    } else if (line == "B") {
      ui::debugBattery(Serial);
    } else if (line == "P") {
      Serial.printf("\nPLDRAW %u %u\n", ui::lastDrawMs(), ui::lastPushMs());
    } else if (sscanf(line.c_str(), "T %d %d", &x, &y) == 2) {
      ui::tap(x, y);
      Serial.printf("\nPLTAP %d %d\n", x, y);
    }
    line = "";
  }
}
#endif

void loop() {
  M5.update();
#ifdef PL_DEBUG_SERIAL
  debugSerial();
#endif
  ui::loop();
  // 画面と取得タスクが15秒動き続けたら、この版で確定する
  static bool confirmed = false;
  if (!confirmed && millis() > 15000) {
    confirmed = true;
    store::updateConfirmBoot();
  }
  // 画面が動いている間（スクロール、リプレイの再生）は待ちを短くして、コマ数を稼ぐ。止まっている間は休む
  delay(ui::busy() ? 1 : 10);
}
