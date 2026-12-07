#include "wifi_provisioning.h"

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

// secrets.h giờ không bắt buộc: chỉ dùng làm WiFi mặc định khi flash chưa lưu gì
#if __has_include("secrets.h")
#include "secrets.h"
#endif

/* ===================== LƯU WIFI VÀO FLASH (NVS) ===================== */

static const char *NVS_NAMESPACE = "wifi";

static String savedSsid;
static String savedPass;

static void loadCredentials()
{
    Preferences prefs;
    prefs.begin(NVS_NAMESPACE, true);          // true = chỉ đọc
    bool everSaved = prefs.isKey("ssid");      // đã từng lưu/xoá qua trang cấu hình chưa
    savedSsid = prefs.getString("ssid", "");
    savedPass = prefs.getString("pass", "");
    prefs.end();

#ifdef WIFI_SSID
    // Chỉ dùng secrets.h khi flash chưa từng được cấu hình (xoá bằng nút BOOT thì không dùng lại)
    if (!everSaved) {
        savedSsid = WIFI_SSID;
        savedPass = WIFI_PASS;
        Serial.println("[WiFi] Flash chua co WiFi, dung WiFi mac dinh trong secrets.h");
        return;
    }
#endif

    if (savedSsid.isEmpty()) {
        Serial.println("[WiFi] Flash chua co WiFi");
    } else {
        Serial.printf("[WiFi] Doc tu flash: SSID \"%s\"\n", savedSsid.c_str());
    }
}

static void saveCredentials(const String &ssid, const String &pass)
{
    Preferences prefs;
    prefs.begin(NVS_NAMESPACE, false);
    prefs.putString("ssid", ssid);
    prefs.putString("pass", pass);
    prefs.end();
    Serial.printf("[WiFi] Da luu SSID \"%s\" vao flash\n", ssid.c_str());
}

static void clearCredentials()
{
    Preferences prefs;
    prefs.begin(NVS_NAMESPACE, false);
    prefs.clear();
    prefs.putString("ssid", "");   // đánh dấu "đã xoá" để không quay lại WiFi trong secrets.h
    prefs.end();
    Serial.println("[WiFi] Da xoa WiFi trong flash");
}

/* ===================== TRẠNG THÁI KẾT NỐI ===================== */

static String deviceName;

// WiFi người dùng vừa nhập trên trang cấu hình, chỉ lưu vào flash khi kết nối được
static bool   hasPending = false;
static String pendingSsid;
static String pendingPass;

static bool          attempting = false;
static unsigned long attemptStart = 0;
static unsigned long nextAttemptAt = 0;
static unsigned long retryDelay = WIFI_RETRY_MIN_MS;
static unsigned long disconnectedSince = 0;
static bool          wasConnected = false;

static String statusMsg = "Chua ket noi";

/* ===================== TRANG CẤU HÌNH (SOFT AP) ===================== */

static WebServer  web(80);
static DNSServer  dns;
static bool       portalOn = false;
static unsigned long closePortalAt = 0;

static bool   scanning = false;
static String scanHtml;   // danh sách WiFi quét được, đã render sẵn thành HTML

static String htmlEscape(const String &in)
{
    String out;
    out.reserve(in.length());
    for (size_t i = 0; i < in.length(); i++) {
        char c = in[i]; 
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&#39;";  break;
            default:   out += c;
        }
    }
    return out;
}

static void startScan()
{
    if (scanning || attempting) {
        return;     // đang thử kết nối thì không quét, tránh 2 việc giành nhau
    }
    if (WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) {
        return;
    }
    scanning = true;
}

static void pollScan()
{
    if (!scanning) {
        return;
    }
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        return;
    }
    scanning = false;
    if (n < 0) {
        return;
    }

    scanHtml = "";
    for (int i = 0; i < n; i++) {
        String ssid = WiFi.SSID(i);
        if (ssid.isEmpty() || scanHtml.indexOf(">" + htmlEscape(ssid) + "<") >= 0) {
            continue;   // bỏ WiFi ẩn và WiFi trùng tên
        }
        String safe = htmlEscape(ssid);
        scanHtml += "<button type=button class=net onclick=\"pick(this)\" data-s=\"" + safe + "\">"
                    "<span>" + safe + "</span><small>" + String(WiFi.RSSI(i)) + " dBm" +
                    (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? " &middot; mo" : "") +
                    "</small></button>";
    }
    WiFi.scanDelete();
}

static const char PAGE_HEAD[] = R"rawliteral(<!DOCTYPE html><html><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Cai dat WiFi</title><style>
body{font-family:system-ui,sans-serif;max-width:420px;margin:0 auto;padding:16px;background:#f4f6f8;color:#222}
h1{font-size:20px}.card{background:#fff;border-radius:12px;padding:16px;margin-bottom:12px;box-shadow:0 1px 3px #0002}
.net{display:flex;justify-content:space-between;width:100%;padding:10px;margin:4px 0;border:1px solid #ddd;border-radius:8px;background:#fff;font-size:15px;text-align:left}
.net small{color:#888}input{width:100%;box-sizing:border-box;padding:10px;margin:6px 0 12px;border:1px solid #ccc;border-radius:8px;font-size:15px}
.go{width:100%;padding:12px;border:0;border-radius:8px;background:#1a7f37;color:#fff;font-size:16px}
.st{font-size:14px;color:#555}a{color:#0969da}
</style></head><body>)rawliteral";

static void sendPage(const String &body, int refreshSec = 0)
{
    String html = PAGE_HEAD;
    if (refreshSec > 0) {
        html.replace("<title>", "<meta http-equiv=refresh content=\"" + String(refreshSec) + ";url=/\"><title>");
    }
    html += body;
    html += "</body></html>";
    web.send(200, "text/html; charset=utf-8", html);
}

static void handleRoot()
{
    if (scanHtml.isEmpty()) {
        startScan();
    }

    String body = "<h1>" + htmlEscape(deviceName) + " &middot; Cai dat WiFi</h1>";
    body += "<div class=card><div class=st>Trang thai: <b>" + htmlEscape(statusMsg) + "</b></div></div>";
    body += "<div class=card><b>WiFi xung quanh</b> &middot; <a href=/scan>Quet lai</a>";
    body += scanHtml.isEmpty() ? String("<p class=st>Dang quet... tai lai trang sau vai giay.</p>") : scanHtml;
    body += "</div><div class=card><form method=POST action=/save>"
            "<label>Ten WiFi (SSID)</label><input id=s name=ssid maxlength=32 required>"
            "<label>Mat khau</label><input name=pass type=password maxlength=64>"
            "<button class=go>Ket noi</button></form></div>"
            "<script>function pick(b){document.getElementById('s').value=b.dataset.s}</script>";
    sendPage(body, hasPending ? 3 : 0);
}

static void handleScan()
{
    scanHtml = "";
    startScan();
    web.sendHeader("Location", "/");
    web.send(302, "text/plain", "");
}

static void handleSave()
{
    String ssid = web.arg("ssid");
    String pass = web.arg("pass");
    ssid.trim();

    if (ssid.isEmpty() || ssid.length() > 32 ||
        (pass.length() > 0 && pass.length() < 8) || pass.length() > 63) {
        sendPage("<div class=card>SSID tu 1-32 ky tu, mat khau de trong hoac 8-63 ky tu. "
                 "<a href=/>Quay lai</a></div>");
        return;
    }

    pendingSsid = ssid;
    pendingPass = pass;
    hasPending = true;
    attempting = false;           // bỏ lần thử cũ (nếu có), thử WiFi mới ngay
    nextAttemptAt = millis();
    retryDelay = WIFI_RETRY_MIN_MS;
    statusMsg = "Dang ket noi toi \"" + ssid + "\"...";
    Serial.printf("[WiFi] Nhan WiFi moi tu trang cau hinh: \"%s\"\n", ssid.c_str());

    sendPage("<div class=card>Dang ket noi toi <b>" + htmlEscape(ssid) + "</b>...<br>"
             "<span class=st>Neu thanh cong, WiFi cai dat nay se tu tat.</span></div>", 3);
}

static void handleNotFound()
{
    // Captive portal: mọi đường dẫn lạ (điện thoại kiểm tra internet) đều chuyển về trang cấu hình
    web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
    web.send(302, "text/plain", "");
}

static void startPortal()
{
    if (portalOn) {
        return;
    }
    String apName = deviceName + "-Setup";

    WiFi.mode(WIFI_AP_STA);
    if (!WiFi.softAP(apName.c_str(), strlen(PROV_AP_PASS) >= 8 ? PROV_AP_PASS : nullptr)) {
        Serial.printf("[WiFi] Loi: khong mo duoc SoftAP \"%s\"\n", apName.c_str());
        return;
    }
    delay(100);

    dns.setErrorReplyCode(DNSReplyCode::NoError);
    dns.start(53, "*", WiFi.softAPIP());

    static bool routesAdded = false;
    if (!routesAdded) {
        web.on("/", HTTP_GET, handleRoot);
        web.on("/scan", HTTP_GET, handleScan);
        web.on("/save", HTTP_POST, handleSave);
        web.onNotFound(handleNotFound);
        routesAdded = true;
    }
    web.begin();

    portalOn = true;
    closePortalAt = 0;
    scanHtml = "";
    startScan();

    Serial.printf("[WiFi] Mo trang cau hinh: ket noi WiFi \"%s\" (pass: %s), vao http://%s\n",
                  apName.c_str(), PROV_AP_PASS, WiFi.softAPIP().toString().c_str());
}

static void stopPortal()
{
    if (!portalOn) {
        return;
    }
    web.stop();
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    portalOn = false;
    closePortalAt = 0;
    Serial.println("[WiFi] Dong trang cau hinh");
}

/* ===================== KẾT NỐI LẠI ===================== */

static void startAttempt()
{
    const String &ssid = hasPending ? pendingSsid : savedSsid;
    const String &pass = hasPending ? pendingPass : savedPass;

    if (scanning) {
        WiFi.scanDelete();
        scanning = false;
    }

    Serial.printf("[WiFi] Dang ket noi \"%s\"...\n", ssid.c_str());
    WiFi.disconnect(false, false);
    WiFi.begin(ssid.c_str(), pass.c_str());
    attempting = true;
    attemptStart = millis();
}

static void onConnected()
{
    attempting = false;
    retryDelay = WIFI_RETRY_MIN_MS;
    disconnectedSince = 0;

    if (hasPending) {
        saveCredentials(pendingSsid, pendingPass);
        savedSsid = pendingSsid;
        savedPass = pendingPass;
        hasPending = false;
    }

    statusMsg = "Da ket noi \"" + savedSsid + "\", IP " + WiFi.localIP().toString();
    Serial.printf("[WiFi] %s\n", statusMsg.c_str());
}

static void handleDisconnected(unsigned long now)
{
    if (wasConnected || disconnectedSince == 0) {
        disconnectedSince = now;
        if (wasConnected) {
            Serial.println("[WiFi] Mat ket noi WiFi, se tu ket noi lai");
            statusMsg = "Mat ket noi, dang thu lai...";
        }
    }

    // Lần thử hiện tại quá thời gian -> coi như thất bại, nghỉ rồi thử lại (nghỉ lâu dần)
    if (attempting && now - attemptStart >= WIFI_CONNECT_TIMEOUT_MS) {
        attempting = false;
        WiFi.disconnect(false, false);

        if (hasPending) {
            statusMsg = "Khong ket noi duoc \"" + pendingSsid + "\" (sai mat khau hoac khong thay WiFi)";
            hasPending = false;   // quay lại dùng WiFi đã lưu
        } else {
            statusMsg = "Chua ket noi duoc, thu lai sau " + String(retryDelay / 1000) + "s";
        }
        Serial.printf("[WiFi] %s\n", statusMsg.c_str());

        nextAttemptAt = now + retryDelay;
        retryDelay = min(retryDelay * 2, WIFI_RETRY_MAX_MS);
    }

    bool haveCreds = hasPending || !savedSsid.isEmpty();

    if (!attempting && haveCreds && (long)(now - nextAttemptAt) >= 0) {
        // Đang có người dùng điện thoại vào trang cấu hình: đừng thử WiFi cũ,
        // vì lúc thử ESP32 phải đổi kênh làm điện thoại bị rớt khỏi trang.
        if (portalOn && !hasPending && WiFi.softAPgetStationNum() > 0) {
            nextAttemptAt = now + WIFI_RETRY_MIN_MS;
        } else {
            startAttempt();
        }
    }

    // Chưa có WiFi nào, hoặc mất WiFi quá lâu -> mở trang cấu hình
    if (!portalOn && (!haveCreds || now - disconnectedSince >= PROV_PORTAL_AFTER_MS)) {
        startPortal();
    }
}

/* ===================== NÚT BOOT: XOÁ WIFI ===================== */

static void checkResetButton(unsigned long now)
{
    static unsigned long pressedSince = 0;
    static bool fired = false;

    if (digitalRead(PROV_RESET_PIN) == LOW) {
        if (pressedSince == 0) {
            pressedSince = now;
        }
        if (!fired && now - pressedSince >= PROV_RESET_HOLD_MS) {
            fired = true;
            wifi_prov_reset();
        }
    } else {
        pressedSince = 0;
        fired = false;
    }
}

/* ===================== API ===================== */

void wifi_prov_begin(const char *device_name)
{
    deviceName = device_name;
    pinMode(PROV_RESET_PIN, INPUT_PULLUP);

    // Tự quản lý việc lưu WiFi và kết nối lại, không để thư viện WiFi tự làm
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setHostname(device_name);
    WiFi.mode(WIFI_STA);

    loadCredentials();

    disconnectedSince = millis();
    nextAttemptAt = millis();
}

void wifi_prov_loop()
{
    unsigned long now = millis();

    checkResetButton(now);

    if (portalOn) {
        dns.processNextRequest();
        web.handleClient();
        pollScan();
    }

    bool connected = (WiFi.status() == WL_CONNECTED);

    if (connected) {
        if (!wasConnected) {
            onConnected();
        }
        // Có WiFi rồi thì đóng trang cấu hình sau 5s (để trang kịp báo "đã kết nối")
        if (portalOn) {
            if (closePortalAt == 0) {
                closePortalAt = now + 5000;
            } else if ((long)(now - closePortalAt) >= 0) {
                stopPortal();
            }
        }
    } else {
        closePortalAt = 0;
        handleDisconnected(now);
    }

    wasConnected = connected;
}

bool wifi_prov_connected()
{
    return WiFi.status() == WL_CONNECTED;
}

bool wifi_prov_portal_active()
{
    return portalOn;
}

void wifi_prov_reset()
{
    Serial.println("[WiFi] Xoa WiFi da luu, mo lai trang cau hinh");
    clearCredentials();
    savedSsid = "";
    savedPass = "";
    hasPending = false;
    attempting = false;
    wasConnected = false;
    disconnectedSince = millis();
    WiFi.disconnect(false, true);
    statusMsg = "Chua co WiFi, hay chon WiFi ben duoi";
    startPortal();
}
