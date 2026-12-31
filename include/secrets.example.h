// Wi-Fiの接続先は、本体の画面（設定 → Wi-Fi設定）で入力して保存できる。
// ここに書いた値は、本体に保存された接続先が無いときの初期値として使われる。空のままでよい。
// このファイルを secrets.h という名前でコピーして使う。secrets.h は .gitignore に入っているので、Gitには保存されない。
#pragma once

#define WIFI_SSID ""
#define WIFI_PASS ""

// football-data.org の無料登録で届くAPIキー（https://www.football-data.org/client/register）
#define FD_API_KEY ""
