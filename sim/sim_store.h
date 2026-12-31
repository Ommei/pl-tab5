// PC表示用: 保存してあるデータから store.h と同じ内容を用意する。
#pragma once
#include <string>

// scenario: ok / live / partial / fail / allfail / loading / nofav
void simLoad(const std::string& scenario, const std::string& projectRoot);

// 更新画面の確認用: new（新しい版がある）/ latest（最新）/ fail（確認に失敗）/ notset（置き場所が未設定）
void simSetUpdate(const std::string& mode);
