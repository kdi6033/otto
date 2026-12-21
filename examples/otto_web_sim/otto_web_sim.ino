// otto_web_sim.ino: 로봇 안에 Otto 시뮬레이터를 넣은 예제
//
// 로봇이 웹서버가 되어 같은 공유기의 휴대폰, PC 에서 http://otto.local/sim 을 열면
// 3D Otto 시뮬레이터가 나온다. 화면에서 먼저 미리 보고, 확인한 뒤 실제 로봇을 움직인다.
//   - 직접 움직이기: 엉덩이 2개, 발 2개를 슬라이더로 (실제 로봇도 같이 움직이기)
//   - 한 자세씩 만들기: 자세를 기억해 표로 고치고 이어서 재생, 파일(.otto.json)로 저장·열기
//   - 내 동작: 만든 동작을 로봇에 저장(8칸)하고 로봇이 스스로 재생
//   - 명령 미리보기: 걷기, 미끄러짐, 굴리기, 춤 명령을 3D 와 그래프로 먼저 보고 보내기
//   3D 그림은 브라우저가 그린다. 로봇은 화면 파일을 건네주고 모터만 움직인다.
//   3D 라이브러리(three.js)는 인터넷에서 받으므로 휴대폰, PC 에 인터넷이 있어야 그림이 나온다.
//
// [쓰는 법]
//   1. Wi-Fi: 스케치 폴더에 secrets.h 를 만들고 (키트 맨 위 secrets.example.h 복사) 공유기 이름, 비밀번호를 넣는다.
//      로봇에 standalone(otto.local) 이나 i2r.link 펌웨어로 넣어 둔 Wi-Fi 가 있으면 그것을 먼저 쓴다.
//   2. 업로드한 뒤 시리얼 모니터(115200)에 나온 주소나 http://otto.local/sim 을 연다.
//   3. 로봇은 바닥에 두고 배터리를 켠다 (USB 전원만으로는 걷다가 다시 켜질 수 있다).
//
// [다른 프로그램과 관계]
//   화면은 i2r-server 의 Otto 시뮬레이터(sim/web/otto.html)와 같은 것이다 (sim_page.h 로 넣음).
//   standalone 펌웨어(i2r-server/standalone/i2r-otto)에도 같은 화면이 들어 있다.
//   이 예제는 그중 동작만 떼어 낸 작은 프로그램이다 (AI 대화, 라디오, 음악, 조명, OLED 눈, 순찰 없음).
//   motion.h, clip.h 는 standalone 의 복사본이다. 화면을 고치면 i2r-server 에서
//   python sim/build_otto_page.py <이 폴더>/sim_page.h 로 다시 만든다.
//
// [명령] i2r-server/protocol.md 10장 Otto 명령과 같은 JSON 을 POST /cmd 로 받는다.
//   {"c":"ot","a":"wf","du":2,"sp":100}  걷기 2초       {"c":"ot","a":"stop"}  멈춤
//   {"c":"ot","a":"pose","yl":120,"yr":60,"fl":0,"fr":0}  모터 4개를 바로 (0.5초 말이 없으면 발 멈춤)
//   {"c":"om","a":"play","n":1}  내 동작 1번 재생      {"c":"oc","a":"get"}  보정값 보기
//   답과 알림은 화면이 GET /ev?s=번호 로 0.7초마다 가져간다.
//
// [안전] 화면이 3초 동안 말이 없으면(휴대폰 화면 꺼짐, Wi-Fi 끊김) 화면에서 시작한 동작을 멈춘다.
//
// [보드 설정] AGENTS.md 2장과 같음. 이 폴더의 partitions.csv(standalone 과 같은 구성: 앱 4MB + 내 동작 저장 SPIFFS)가 저절로 쓰인다.
//   보드의 USB 가 CH340(COM 포트) 이면 USB CDC On Boot 를 Disabled 로 해야 시리얼 모니터에 글자가 나온다.
//   FQBN 예: esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB
// [라이브러리] OttoI2R(1.1.1 이상), ArduinoJson 7

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "SPIFFS.h"
#include <OttoI2R.h>

#if __has_include("secrets.h")
#include "secrets.h"   // WIFI_SSID, WIFI_PASS (GitHub 에 올라가지 않음)
#else
#define WIFI_SSID "공유기이름"
#define WIFI_PASS "공유기비밀번호"
#endif

const char *VERSION = "otto_web_sim-0.1.0";
const char *HOST_NAME = "otto";                    // http://otto.local
const unsigned long WIFI_WAIT_MS = 20000;          // 공유기 접속을 기다리는 시간
const unsigned long WEB_SILENT_STOP_MS = 3000;     // 화면이 이만큼 말이 없으면 멈춤

WebServer server(80);

// ======================================================================
// motion.h, clip.h 가 쓰는 이름 (standalone 과 같은 이름으로 이어 준다)
// ======================================================================
// 로봇의 답과 알림은 wifi.publishOut(JSON) 으로 나온다. 여기 모아 두었다가 화면이 /ev 로 가져간다.
const int EV_MAX = 32;
String evList[EV_MAX];
uint32_t evNext = 0;          // 다음 알림 번호
bool serialReply = false;     // 시리얼로 받은 명령이면 답도 시리얼로

struct WifiCompat {
  String mac;  // 기기 ID (MAC 대문자)
  void publishOut(const String &json) {
    if (serialReply) {
      Serial.println(json);
      return;
    }
    evList[evNext % EV_MAX] = json;
    evNext++;
  }
} wifi;

// 이 예제에 없는 기능 (motion.h 가 부르는 이름만 둔다)
bool chatBusy() { return false; }  // AI 대화 없음
void lightDemoBegin() {}           // OTTO 데모의 LED 데모 없음
void lightDemoEnd() {}
void patrolReset() {}              // 순찰 없음: runCommand 에서 pt 를 먼저 막는다
void patrolRun();

#include "motion.h"    // Otto 동작과 보정 (otto 객체)
#include "clip.h"      // pose, 내 동작 (otto 객체를 쓰므로 motion.h 다음)
#include "sim_page.h"  // 시뮬레이터 화면 (gzip)

void patrolRun() { otto.stop(); }

// ======================================================================
// 명령
// ======================================================================
// 명령 JSON 한 줄을 처리하고 /cmd 의 답을 돌려준다. 자세한 답(ack, 내 동작 목록 등)은 /ev 로 나간다
String runJson(const String &body) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return "{\"ok\":0,\"err\":\"json\"}";
  String c = doc["c"] | "";
  if (c == "ot") {
    String a = doc["a"] | "";
    if (a == "pt") { otto.ack(a, false, "bad_action"); return "{\"ok\":0,\"err\":\"bad_action\"}"; }  // 순찰은 거리 센서가 필요해 없음
    if (a == "pose") ottoPose(doc);
    else otto.command(a, doc["du"] | OTTO_DEFAULT_SEC, doc["sp"] | OTTO_SPEED_DEFAULT);
    return "{\"ok\":1}";
  }
  if (c == "om") { clipCommand(doc); return "{\"ok\":1}"; }
  if (c == "oc") { ottoCalCommand(doc); return "{\"ok\":1}"; }
  return "{\"ok\":0,\"err\":\"unknown\"}";
}

// ======================================================================
// 웹서버
// ======================================================================
unsigned long lastWebAt = 0;  // 화면이 마지막으로 말을 건 시각
bool moveByWeb = false;       // 지금 동작을 웹에서 시작했는지 (시리얼로 시작한 동작은 멈추지 않는다)

// GET /ev?s=번호 : 번호부터의 새 알림과 지금 동작  {"s":다음번호,"a":"wf","ev":[{..},{..}]}
void sendEvents() {
  uint32_t from = server.hasArg("s") ? (uint32_t)server.arg("s").toInt() : evNext;
  if (from > evNext) from = 0;                                    // 로봇이 다시 켜진 경우
  if (evNext - from > (uint32_t)EV_MAX) from = evNext - EV_MAX;   // 너무 오래된 것은 사라졌다
  String out = "{\"s\":" + String(evNext) + ",\"a\":\"" + String(otto.current ? otto.current->code : "") + "\",\"ev\":[";
  for (uint32_t i = from; i < evNext; i++) {
    if (i > from) out += ",";
    out += evList[i % EV_MAX];
  }
  out += "]}";
  server.send(200, "application/json; charset=utf-8", out);
}

// 시뮬레이터 화면 파일 하나를 gzip 그대로 준다. 화면 내용이 같으면 브라우저가 가진 것을 쓰게 한다 (304)
void sendSimFile(const uint8_t *data, size_t len, const char *type) {
  server.sendHeader("Cache-Control", "no-cache");
  server.sendHeader("ETag", SIM_ETAG);
  if (server.header("If-None-Match") == SIM_ETAG) { server.send(304); return; }
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, type, (const char *)data, len);
}

// 첫 화면: 시뮬레이터로 가는 버튼 (시뮬레이터의 [← 로봇 화면]이 여기로 온다)
const char HOME_HTML[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="ko"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Otto 시뮬레이터 예제</title>
<style>body{font-family:system-ui,sans-serif;margin:0;background:#f5f7fb;color:#1e293b}
main{max-width:520px;margin:40px auto;padding:0 16px}a.b{display:block;text-align:center;padding:16px;margin:16px 0;
background:#2563eb;color:#fff;border-radius:10px;text-decoration:none;font-size:1.2rem}
button{padding:12px 18px;font-size:1rem;border-radius:8px;border:0;background:#dc2626;color:#fff}
p{color:#475569;line-height:1.6}</style></head><body><main>
<h1>Otto 시뮬레이터 예제</h1>
<p>로봇 안에 들어 있는 3D 시뮬레이터입니다. 먼저 화면에서 보고, 확인한 뒤 실제 로봇을 움직입니다.
3D 그림은 인터넷에서 받아 오므로 이 기기에 인터넷이 있어야 합니다.</p>
<a class="b" href="/sim">▶ 시뮬레이터 열기</a>
<button onclick="fetch('/cmd',{method:'POST',headers:{'Content-Type':'text/plain'},body:'{&quot;c&quot;:&quot;ot&quot;,&quot;a&quot;:&quot;stop&quot;}'})">● 멈춤</button>
<p id="v"></p></main>
<script>fetch('/info').then(r=>r.json()).then(j=>{document.getElementById('v').textContent='버전 '+j.ver+', 주소 '+j.ip})</script>
</body></html>)HTML";

void setupWeb() {
  server.on("/", HTTP_GET, [] {
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "text/html; charset=utf-8", HOME_HTML);
  });
  server.on(SIM_HTML_URL, HTTP_GET, [] { lastWebAt = millis(); sendSimFile(SIM_HTML, SIM_HTML_LEN, SIM_HTML_TYPE); });
  server.on(SIM_INTERP_URL, HTTP_GET, [] { sendSimFile(SIM_INTERP, SIM_INTERP_LEN, SIM_INTERP_TYPE); });
  server.on(SIM_MOTIONS_URL, HTTP_GET, [] { sendSimFile(SIM_MOTIONS, SIM_MOTIONS_LEN, SIM_MOTIONS_TYPE); });
  server.on("/info", HTTP_GET, [] {
    server.send(200, "application/json; charset=utf-8",
                "{\"m\":\"" + wifi.mac + "\",\"t\":\"i2r-otto\",\"ver\":\"" + VERSION + "\",\"ip\":\"" + WiFi.localIP().toString() + "\",\"no\":[\"pt\"]}");  // no: 이 예제에 없는 동작 (화면 목록에서 숨김)
  });
  server.on("/ev", HTTP_GET, [] {
    lastWebAt = millis();
    sendEvents();
  });
  server.on("/cmd", HTTP_POST, [] {
    lastWebAt = millis();
    String body = server.arg("plain");
    if (body.indexOf("\"pose\"") < 0) Serial.println("[웹] " + body.substring(0, 120));  // pose 는 1초에 10번쯤 와서 찍지 않는다
    String res = runJson(body);
    moveByWeb = otto.current != nullptr;  // 웹이 시작한 동작인지 기억
    server.send(200, "application/json; charset=utf-8", res);
  });
  server.onNotFound([] { server.send(404, "text/plain; charset=utf-8", "없는 주소입니다"); });
  const char *keepHeaders[] = {"If-None-Match"};
  server.collectHeaders(keepHeaders, 1);
  server.begin();
}

// 화면이 3초 넘게 말이 없으면 웹에서 시작한 동작을 멈춘다
void webWatch() {
  if (!otto.current) {
    moveByWeb = false;
    return;
  }
  if (moveByWeb && millis() - lastWebAt > WEB_SILENT_STOP_MS) {
    Serial.println("[안전] 화면이 3초 동안 말이 없어 멈춥니다");
    otto.stop();
    otto.ack("stop", true);
    moveByWeb = false;
  }
}

// ======================================================================
// Wi-Fi: 로봇에 저장된 것(standalone, i2r.link 로 넣은 것) → 없으면 secrets.h
// ======================================================================
bool connectWifi(const String &ssid, const String &pw) {
  if (ssid.isEmpty()) return false;
  Serial.printf("[Wi-Fi] \"%s\" 에 접속 중", ssid.c_str());
  WiFi.begin(ssid.c_str(), pw.c_str());
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_WAIT_MS) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

void startWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // pose 를 1초에 10번 받으므로 절전을 끈다
  Preferences p;         // I2R_IoT, standalone 과 같은 저장 자리 (읽기만 한다)
  p.begin("i2riot", true);
  String ssid = p.getString("ssid", ""), pw = p.getString("pw", "");
  p.end();
  bool ok = connectWifi(ssid, pw);
  if (!ok && String(WIFI_SSID) != "공유기이름") ok = connectWifi(WIFI_SSID, WIFI_PASS);
  if (!ok) {
    Serial.println("[Wi-Fi] 접속하지 못했습니다. secrets.h 의 공유기 이름, 비밀번호와 2.4GHz 인지 확인하세요.");
    return;
  }
  MDNS.begin(HOST_NAME);
  MDNS.addService("http", "tcp", 80);
  Serial.printf("[Wi-Fi] 연결됨 \"%s\"\n", WiFi.SSID().c_str());
  Serial.printf("  시뮬레이터: http://%s/sim\n", WiFi.localIP().toString().c_str());
  Serial.printf("  또는:       http://%s.local/sim\n", HOST_NAME);
}

// ======================================================================
// 시리얼: 같은 JSON 한 줄을 받아 처리하고 답은 시리얼로
// ======================================================================
void serialLoop() {
  static String line;
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') {
      line.trim();
      if (line.length() > 1 && line[0] == '{') {
        serialReply = true;
        String res = runJson(line);
        serialReply = false;
        Serial.println(res);
      }
      line = "";
    } else if (line.length() < 1200) {
      line += ch;
    } else {
      line = "";
    }
  }
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);
  delay(300);
  otto.setup();  // 저장된 보정값 (standalone 과 같은 자리)
  if (!SPIFFS.begin()) {  // 내 동작 저장 자리
    Serial.println("SPIFFS 를 처음 준비합니다 (포맷)...");
    if (SPIFFS.format()) {
      Serial.println("SPIFFS 포맷 완료 → 다시 시작합니다");
      delay(500);
      ESP.restart();
    } else {
      Serial.println("SPIFFS 포맷 실패 - 내 동작 저장을 쓸 수 없습니다");
    }
  }
  wifi.mac = WiFi.macAddress();
  Serial.println();
  Serial.printf("==== Otto 시뮬레이터 예제 %s ====\n", VERSION);
  startWifi();
  setupWeb();
}

void loop() {
  server.handleClient();
  serialLoop();
  webWatch();
  otto.loop();  // 동작 한 걸음
}
