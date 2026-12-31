// HTTPSでJSONを取得する。
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

#include "pl_models.h"

// url を取得し、filter で必要な項目だけを doc に読み込む。
// 失敗の種類は戻り値で返し、例外は投げない。
pl::Status fetchJson(const String& url, const char* headerName, const char* headerValue,
                     void (*filter)(JsonDocument&), JsonDocument& doc, int& httpCode);

// url の中身をそのまま out に読み込む（画像用）。maxLen を超える応答は失敗にする。
bool fetchBytes(const String& url, std::vector<uint8_t>& out, size_t maxLen);

// 更新情報の署名が、内蔵の公開鍵（src/update_key.h）で確かめられるか。
// 版の番号・名前・大きさ・SHA-256 のどれかが書き換えられていれば false になる。
bool verifyUpdateSig(const pl::UpdateManifest& m);

// ファームウェアをダウンロードして、もう一方の領域に書き込む。
// 大きさとSHA-256が一致したときだけ、次回の起動先を新しい版に切り替える。
// 失敗したときは今の版のまま（起動先は変えない）で、理由を err に入れる。
bool fetchFirmware(const String& url, size_t size, const uint8_t sha256[32], void (*progress)(int percent),
                   const char*& err);

// 進行中のJSONの受信を打ち切らせる（true の間、受信はすぐ失敗して戻る）。
// リーグを切り替えたときに、前のリーグの時間のかかる受信を待たずに済ませるために使う。
void netAbort(bool on);
