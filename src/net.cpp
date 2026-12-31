#include "net.h"

#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>
#include <mbedtls/x509.h>
#include <string.h>

#include <algorithm>
#include <atomic>

#include "update_key.h"

// 接続先が本物かを確かめるためのルート証明書の一覧。
// Arduinoコアに内蔵されているMozillaの一覧（約70KB）をそのまま使う。
extern const uint8_t kCaBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t kCaBundleEnd[] asm("_binary_x509_crt_bundle_end");

namespace {
// 証明書を検証する設定にする。検証できない相手とは接続しない。
void useCaBundle(WiFiClientSecure& client) {
  client.setCACertBundle(kCaBundleStart, static_cast<size_t>(kCaBundleEnd - kCaBundleStart));
}

// 直前の接続失敗が、証明書を検証できなかったためか。
// 一覧に無い発行元のときは FATAL_ERROR、名前の不一致などは CERT_VERIFY_FAILED になる。
bool certRejected(WiFiClientSecure& client) {
  char msg[8];
  const int e = client.lastError(msg, sizeof(msg));
  return e == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || e == MBEDTLS_ERR_X509_FATAL_ERROR;
}

// 応答の本体を受け取る先。HTTPClient::writeToStream に渡すと、分割転送の組み立てや、
// データが届くまでの待ちを HTTPClient 側でやってくれる。
// （getStream() から直接読むと、まだ届いていない分を「終わり」と誤って扱い、大きな応答が途中で切れる）
class Sink : public Stream {
 public:
  using Print::write;
  size_t write(uint8_t c) override { return write(&c, 1); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
};

std::atomic<bool> gAbort{false};

// メモリにためる。max を超えたら受け取りをやめる。打ち切りの指示が出ていたら、そこでやめる。
class BufferSink : public Sink {
 public:
  BufferSink(std::vector<uint8_t>& out, size_t max) : out_(out), max_(max) {}
  size_t write(const uint8_t* data, size_t len) override {
    if (gAbort) return 0;
    if (out_.size() + len > max_) {
      over_ = true;
      return 0;
    }
    out_.insert(out_.end(), data, data + len);
    return len;
  }
  bool over() const { return over_; }

 private:
  std::vector<uint8_t>& out_;
  size_t max_;
  bool over_ = false;
};

void setupHttp(HTTPClient& http) {
  http.setConnectTimeout(10000);
  http.setTimeout(15000);
  http.setUserAgent("pl-tab5/1.0");
}

// 案内（リダイレクト）は自前でたどる。HTTPClient に任せると、別のサーバーへ接続し直すときに
// 証明書の一覧が外れて接続できない。案内先は https のみ、最大 kMaxHops 回
const char* kLocation[] = {"Location"};
constexpr int kMaxHops = 5;
bool isRedirect(int code) { return code == 301 || code == 302 || code == 303 || code == 307 || code == 308; }

constexpr size_t kMaxJsonBytes = 6 * 1024 * 1024;  // 応答の上限（いちばん大きいFPLの一覧で約2MB）
}  // namespace

void netAbort(bool on) { gAbort = on; }

pl::Status fetchJson(const String& url, const char* headerName, const char* headerValue,
                     void (*filter)(JsonDocument&), JsonDocument& doc, int& httpCode) {
  httpCode = 0;
  doc.clear();
  if (gAbort || WiFi.status() != WL_CONNECTED) return pl::Status::NetworkError;

  WiFiClientSecure client;
  useCaBundle(client);
  HTTPClient http;
  setupHttp(http);
  // 置き場所が別のサーバーへ案内することがある（GitHubのリリースなど）。
  // APIキーを付ける通信では従わない: 案内先にキーを送ってしまわないため
  const bool withKey = headerName && headerValue && *headerValue;
  String cur = url;
  int hops = 0;
  const uint32_t t0 = millis();
  int code = 0;
  // 接続に失敗することがたまにあるので、1回だけすぐにやり直す（証明書を確認できないときはやり直さない）
  for (int attempt = 0; attempt < 2; ++attempt) {
    useCaBundle(client);  // 接続し直すたびに付け直す（切断すると外れるため）
    if (!http.begin(client, cur)) return pl::Status::NetworkError;
    http.collectHeaders(kLocation, 1);
    if (withKey) http.addHeader(headerName, headerValue);
    code = http.GET();
    httpCode = code;
    if (!withKey && isRedirect(code)) {
      const String next = http.header("Location");
      http.end();
      client.stop();
      if (++hops > kMaxHops || !next.startsWith("https://")) return pl::Status::HttpError;
      cur = next;
      attempt = -1;
      continue;
    }
    if (code > 0) break;
    const bool cert = certRejected(client);
    char msg[80] = "";
    const int tls = client.lastError(msg, sizeof(msg));
    log_w("GET %s -> %d (TLS %d %s) %d回目", url.substring(0, 70).c_str(), code, tls, msg, attempt + 1);
    http.end();
    if (cert) {
      httpCode = pl::kHttpCertError;
      return pl::Status::NetworkError;
    }
    if (attempt == 0) delay(500);
  }
  if (code <= 0) return pl::Status::NetworkError;
  if (code != HTTP_CODE_OK) {
    // 断られた理由が本文に書いてあることが多いので、先頭だけ記録に残す
    std::vector<uint8_t> why;
    BufferSink ws(why, 300);
    http.writeToStream(&ws);
    why.push_back(0);
    log_w("GET %s -> HTTP %d %s", url.substring(0, 70).c_str(), code, reinterpret_cast<const char*>(why.data()));
    http.end();
    return pl::Status::HttpError;
  }

  // 本体をすべて受け取ってから読む（32MBのPSRAMがあるので、数MBの応答でも収まる）
  std::vector<uint8_t> body;
  const int len = http.getSize();
  if (len > 0 && static_cast<size_t>(len) <= kMaxJsonBytes) body.reserve(len);
  BufferSink sink(body, kMaxJsonBytes);
  const int got = http.writeToStream(&sink);
  http.end();
  if (gAbort) return pl::Status::NetworkError;  // 打ち切られた
  if (got < 0 && !sink.over()) {  // 受け取りの途中で通信が切れた
    log_w("GET %s: 本体の受信に失敗 (%d, %u バイトまで)", url.substring(0, 70).c_str(), got, static_cast<unsigned>(body.size()));
    return pl::Status::NetworkError;
  }

  JsonDocument f;
  filter(f);
  DeserializationError err = sink.over() ? DeserializationError(DeserializationError::NoMemory)
                                         : deserializeJson(doc, body.data(), body.size(), DeserializationOption::Filter(f),
                                                           DeserializationOption::NestingLimit(20));
  log_i("GET %s: %u バイト, %lu ms, JSON %s", url.substring(0, 70).c_str(), static_cast<unsigned>(body.size()),
        static_cast<unsigned long>(millis() - t0), err.c_str());
  // JSONとして壊れている、大きすぎる、メモリ不足のいずれも「形式エラー」として扱う
  if (err || doc.overflowed()) {
    doc.clear();
    return pl::Status::FormatError;
  }
  return pl::Status::Ok;
}

bool fetchBytes(const String& url, std::vector<uint8_t>& out, size_t maxLen) {
  out.clear();
  if (gAbort || WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  useCaBundle(client);
  HTTPClient http;
  setupHttp(http);
  if (!http.begin(client, url)) return false;
  bool ok = false;
  if (http.GET() == HTTP_CODE_OK) {
    BufferSink sink(out, maxLen);
    ok = http.writeToStream(&sink) > 0 && !sink.over();
  }
  http.end();
  if (!ok) out.clear();
  return ok;
}

namespace {
// ファームウェアをメモリにためながら、SHA-256を計算する（書き込みは、全体を照合してから）。
class FirmwareSink : public Sink {
 public:
  FirmwareSink(uint8_t* buf, size_t size, void (*progress)(int)) : buf_(buf), size_(size), progress_(progress) {
    mbedtls_sha256_init(&sha_);
    mbedtls_sha256_starts(&sha_, 0);
  }
  ~FirmwareSink() { mbedtls_sha256_free(&sha_); }
  size_t write(const uint8_t* data, size_t len) override {
    if (failed_ || done_ + len > size_) {  // 更新情報より大きいものは受け取らない
      failed_ = true;
      return 0;
    }
    memcpy(buf_ + done_, data, len);
    mbedtls_sha256_update(&sha_, data, len);
    done_ += len;
    const int pct = static_cast<int>(done_ * 100ULL / size_);
    if (pct != lastPct_ && progress_) progress_(lastPct_ = pct);
    return len;
  }
  size_t done() const { return done_; }
  bool failed() const { return failed_; }
  void finish(uint8_t out[32]) { mbedtls_sha256_finish(&sha_, out); }

 private:
  mbedtls_sha256_context sha_;
  uint8_t* buf_;
  size_t size_, done_ = 0;
  void (*progress_)(int);
  int lastPct_ = -1;
  bool failed_ = false;
};
}  // namespace

bool verifyUpdateSig(const pl::UpdateManifest& m) {
  const std::string msg = pl::updateSigMessage(m);
  uint8_t hash[32];
  if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(msg.data()), msg.size(), hash, 0) != 0) return false;
  mbedtls_ecp_group grp;
  mbedtls_ecp_point q;
  mbedtls_mpi r, s;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&q);
  mbedtls_mpi_init(&r);
  mbedtls_mpi_init(&s);
  // 公開鍵が曲線上の点であることも確かめる（check_pubkey）
  const bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
                  mbedtls_ecp_point_read_binary(&grp, &q, cfg::kUpdateKey, sizeof(cfg::kUpdateKey)) == 0 &&
                  mbedtls_ecp_check_pubkey(&grp, &q) == 0 && mbedtls_mpi_read_binary(&r, m.sig, 32) == 0 &&
                  mbedtls_mpi_read_binary(&s, m.sig + 32, 32) == 0 &&
                  mbedtls_ecdsa_verify(&grp, hash, sizeof(hash), &q, &r, &s) == 0;
  mbedtls_mpi_free(&s);
  mbedtls_mpi_free(&r);
  mbedtls_ecp_point_free(&q);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

bool fetchFirmware(const String& url, size_t size, const uint8_t sha256[32], void (*progress)(int percent),
                   void (*beforeWrite)(), const char*& err) {
  err = "通信エラー";
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!url.startsWith("https://")) {
    err = "置き場所が https ではない";
    return false;
  }
  WiFiClientSecure client;
  HTTPClient http;
  setupHttp(http);
  // 置き場所が別のサーバーへ案内することがある（GitHubなど）。案内先も https で、証明書を検証する
  String cur = url;
  int code = 0;
  for (int hops = 0;; ++hops) {
    useCaBundle(client);
    if (!http.begin(client, cur)) return false;
    http.collectHeaders(kLocation, 1);
    code = http.GET();
    if (!isRedirect(code)) break;
    const String next = http.header("Location");
    http.end();
    client.stop();
    if (hops >= kMaxHops || !next.startsWith("https://")) {
      err = "置き場所にファイルが無い";
      return false;
    }
    cur = next;
  }
  if (code != HTTP_CODE_OK) {
    if (code <= 0 && certRejected(client)) err = "接続先の証明書を確認できない";
    else if (code > 0) err = "置き場所にファイルが無い";
    http.end();
    return false;
  }
  const int len = http.getSize();
  if (len > 0 && static_cast<size_t>(len) != size) {
    err = "大きさが更新情報と違う";
    http.end();
    return false;
  }
  // 全体をいったん外付けメモリに受信する。受信しながら書き込むと、更新のあいだずっと画面がちらつく
  uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM));
  if (!buf) {
    err = "メモリが足りない";
    http.end();
    return false;
  }
  struct Free {
    uint8_t* p;
    ~Free() { heap_caps_free(p); }
  } freeBuf{buf};

  FirmwareSink sink(buf, size, progress);
  const int got = http.writeToStream(&sink);
  http.end();
  client.stop();
  uint8_t hash[32] = {};
  sink.finish(hash);
  if (sink.failed()) {
    err = "大きさが更新情報と違う";
    return false;
  }
  if (got < 0 || sink.done() != size) {
    err = "ダウンロードが途中で止まった";
    return false;
  }
  if (memcmp(hash, sha256, 32) != 0) {
    err = "中身が更新情報と一致しない";
    return false;
  }
  // ここまでは本体に何も書いていない。照合できたものだけを書き込む
  if (beforeWrite) beforeWrite();
  const uint32_t t0 = millis();
  if (!Update.begin(size, U_FLASH)) {
    err = "書き込みを始められない";
    return false;
  }
  constexpr size_t kChunk = 64 * 1024;
  for (size_t off = 0; off < size; off += kChunk) {
    const size_t n = std::min(kChunk, size - off);
    if (Update.write(buf + off, n) != n) {
      err = "書き込みに失敗した";
      Update.abort();  // 起動先は今の版のまま
      return false;
    }
    delay(1);  // ほかの処理に順番を回す
  }
  // ここで初めて、次回の起動先を新しい版に切り替える（中身がこの機種用でなければ失敗する）
  if (!Update.end(true)) {
    err = "この本体用のファームウェアではない";
    return false;
  }
  log_i("firmware written: %u bytes, %u ms", static_cast<unsigned>(size), static_cast<unsigned>(millis() - t0));
  err = "";
  return true;
}
