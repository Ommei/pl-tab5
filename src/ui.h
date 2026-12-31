// 画面の描画とタッチ操作。
#pragma once
#ifdef PL_DEBUG_SERIAL
#include <Arduino.h>
#endif

namespace ui {
void begin();  // 画面を初期化する
void loop();   // タッチの処理と、必要なときの再描画
bool busy();   // 画面が動いている最中か（その間は、次の loop までの待ち時間を短くする）
void setTab(int tab);  // 表示するタブを切り替える（0=ホーム、1=チーム、2=順位表、3=日程、4=リプレイ、5=設定）
void replaySeek(int sec, int sceneMs);  // 確認用: リプレイを sec 秒の位置で止める（sceneMs が0以上なら得点の場面の途中で）
void tap(int x, int y);  // 画面のその位置をタッチしたことにする（確認用）
void scroll(int dy);     // 表示中の一覧を dy ピクセル進める（確認用）
unsigned lastDrawMs();   // 直近の描画にかかった時間（確認用）
unsigned lastPushMs();   // 直近の画面転送にかかった時間（確認用）
#ifdef PL_DEBUG_SERIAL
void debugBattery(::Print& out);  // 確認用: 電池の残量・充電・電圧・電流を送る
void debugPpa(::Print& out);  // 確認用: 画像回転の専用回路で写した結果を、今の転送と比べる
void debugShot(::Print& out, int first, int last);  // 確認用: 表示中の画面の first〜last 行をシリアルに送る
#endif
}  // namespace ui
