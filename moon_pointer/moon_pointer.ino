/*
  Moon Pointer — wall-mounted dial
  ESP32 Dev Module + 28BYJ-48 / ULN2003 + hall sensor + push button

  The pointer shows the moon's direction projected onto the wall:
  up = moon high, right/left = moon to the viewer's right/left,
  down = moon below the horizon. Angles are clockwise from "up" as seen
  by someone looking at the dial.

  Boot:
    - Button held at power-up, or no Wi-Fi saved  -> setup mode (Wi-Fi AP)
    - Otherwise                                    -> normal mode
  Normal mode:
    - Short press   -> re-home, then go to the moon
    - Hold 5 s      -> restart into setup mode
  Setup mode:
    - Join Wi-Fi "MoonPointer-Setup", the page opens (or browse 192.168.4.1)
    - Press the button to leave without saving

  LED (GPIO2): solid = setup mode, slow blink = waiting for Wi-Fi/time,
               fast blink = homing failed (press button to retry),
               short pulse every 3 s = moon below horizon, off = moon up.

  Libraries: all part of the ESP32 Arduino core (WiFi, WebServer, DNSServer, Preferences).
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <time.h>
#include <math.h>

// ---------------- Pins ----------------
// GPIO16/17 are fine on ESP32-WROOM dev boards. On WROVER boards (with PSRAM)
// use e.g. 25, 26, 27, 13 instead.
const int MOTOR_PINS[4] = {16, 17, 18, 19};  // ULN2003 IN1..IN4
const int HALL_PIN   = 32;  // LOW when magnet present (A3144-style, open collector)
const int BUTTON_PIN = 33;  // to GND
const int LED_PIN    = 2;   // onboard LED

// ---------------- Motor / tracking ----------------
const double   STEPS_PER_REV          = 4075.7728395;  // half-steps; true 28BYJ-48 ratio 63.684:1
const int      STEP_DELAY_MS          = 2;             // ~500 half-steps/s (~4 s per half turn)
const double   MOVE_THRESHOLD_DEG     = 0.5;           // don't move for less than this
const double   BACKLASH_OVERSHOOT_DEG = 3.0;           // final approach always clockwise
const uint32_t UPDATE_INTERVAL_MS     = 30000;
const uint32_t REHOME_INTERVAL_MS     = 24UL * 3600UL * 1000UL;
const uint32_t LONG_PRESS_MS          = 5000;

const uint8_t HALF_STEP[8][4] = {
  {1,0,0,0},{1,1,0,0},{0,1,0,0},{0,1,1,0},
  {0,0,1,0},{0,0,1,1},{0,0,0,1},{1,0,0,1}
};

// ---------------- Log time zone ----------------
// Only affects the timestamps printed to the serial monitor; pointing always uses UTC.
// POSIX TZ string, e.g. "AEST-10AEDT,M10.1.0,M4.1.0/3" for Sydney.
const char* LOG_TZ = "UTC0";

// ---------------- Settings ----------------
struct Settings {
  String ssid, pass;
  double lat, lon;     // degrees, north/east positive
  double wall;         // compass bearing the dial faces (0=N, 90=E, 180=S, 270=W)
  bool   reverse;      // motor turns the other way
  long   upOffset;     // steps from magnet centre (clockwise) to "pointer up"
  bool   calibrated;
} cfg;

Preferences prefs;

void loadSettings() {
  prefs.begin("moon", true);
  cfg.ssid       = prefs.getString("ssid", "");
  cfg.pass       = prefs.getString("pass", "");
  cfg.lat        = prefs.getDouble("lat", -33.8688);
  cfg.lon        = prefs.getDouble("lon", 151.2093);
  cfg.wall       = prefs.getDouble("wall", 0.0);
  cfg.reverse    = prefs.getBool("rev", false);
  cfg.upOffset   = prefs.getLong("up", 0);
  cfg.calibrated = prefs.getBool("cal", false);
  prefs.end();
}

void saveSettings() {
  prefs.begin("moon", false);
  prefs.putString("ssid", cfg.ssid);
  prefs.putString("pass", cfg.pass);
  prefs.putDouble("lat", cfg.lat);
  prefs.putDouble("lon", cfg.lon);
  prefs.putDouble("wall", cfg.wall);
  prefs.putBool("rev", cfg.reverse);
  prefs.putLong("up", cfg.upOffset);
  prefs.putBool("cal", cfg.calibrated);
  prefs.end();
}

// ---------------- LED ----------------
enum LedMode { LED_OFF, LED_CONFIG, LED_WAITING, LED_ERROR, LED_BELOW };
LedMode ledMode = LED_WAITING;

void updateLed() {
  uint32_t t = millis();
  bool on = false;
  switch (ledMode) {
    case LED_CONFIG:  on = true; break;
    case LED_WAITING: on = (t / 500) % 2; break;
    case LED_ERROR:   on = (t / 100) % 2; break;
    case LED_BELOW:   on = (t % 3000) < 80; break;
    default:          on = false;
  }
  digitalWrite(LED_PIN, on ? HIGH : LOW);
}

// ---------------- Angles ----------------
#define D2R (M_PI / 180.0)
#define R2D (180.0 / M_PI)

double rev360(double x) { x = fmod(x, 360.0); return x < 0 ? x + 360.0 : x; }
double wrap180(double x) { return rev360(x + 180.0) - 180.0; }

// ---------------- Stepper ----------------
int  seqIdx = 0;      // current coil phase (kept while powered down, so no jump on re-energise)
long pos = 0;         // logical steps; + = clockwise seen from the front; 0 = pointer up
bool homed = false;

void applyPhase(int idx) { for (int i = 0; i < 4; i++) digitalWrite(MOTOR_PINS[i], HALF_STEP[idx][i]); }
void motorOff()          { for (int i = 0; i < 4; i++) digitalWrite(MOTOR_PINS[i], LOW); }
void energize()          { applyPhase(seqIdx); delay(10); }

void stepOnce(int dir) {                  // dir: +1 clockwise (front view), -1 anticlockwise
  int phys = cfg.reverse ? -dir : dir;
  seqIdx = (seqIdx + phys + 8) & 7;
  applyPhase(seqIdx);
  pos += dir;
  delay(STEP_DELAY_MS);
}

void moveSteps(long n) {
  int d = n > 0 ? 1 : -1;
  for (long i = 0; i < labs(n); i++) stepOnce(d);
}

// Move by a number of steps, always finishing with a clockwise approach (removes gear backlash).
void moveRelativeSteps(long steps) {
  if (steps == 0) return;
  energize();
  if (steps > 0) {
    moveSteps(steps);
  } else {
    long over = lround(BACKLASH_OVERSHOOT_DEG * STEPS_PER_REV / 360.0);
    moveSteps(steps - over);
    moveSteps(over);
  }
  motorOff();
}

double currentAngle() { return rev360(pos * 360.0 / STEPS_PER_REV); }

void moveToAngle(double target) {
  double delta = wrap180(target - currentAngle());   // shortest way round
  moveRelativeSteps(lround(delta * STEPS_PER_REV / 360.0));
}

bool hallActive() { return digitalRead(HALL_PIN) == LOW; }

// Finds the magnet by its two edges (clockwise approach) and uses the midpoint.
// Afterwards pos is referenced so that 0 = pointer up.
bool homeMotor() {
  const long maxSteps = (long)(STEPS_PER_REV * 1.25);
  long n = 0;
  energize();

  while (hallActive()) {                             // start on the magnet? move off it
    stepOnce(+1);
    if (++n > maxSteps / 2) { motorOff(); return false; }
  }
  moveSteps(lround(10.0 * STEPS_PER_REV / 360.0));   // 10 deg clearance

  pos = 0; n = 0;
  while (!hallActive()) {                            // leading edge
    stepOnce(+1);
    if (++n > maxSteps) { motorOff(); return false; }
  }
  long edge1 = pos;
  n = 0;
  while (hallActive()) {                             // trailing edge
    stepOnce(+1);
    if (++n > maxSteps / 4) { motorOff(); return false; }
  }
  long edge2 = pos;
  motorOff();

  double centre = (edge1 + edge2) / 2.0;
  long fromCentre = lround(edge2 - centre);          // where we are, relative to magnet centre
  pos = fromCentre - cfg.upOffset;                   // so that 0 = up
  homed = true;
  Serial.printf("Homed: magnet width %ld steps (%.1f deg)\n", edge2 - edge1,
                (edge2 - edge1) * 360.0 / STEPS_PER_REV);
  return true;
}

// ---------------- Moon position ----------------
// Low-precision lunar theory (after Paul Schlyter), main perturbations included.
// Accuracy roughly 0.1-0.2 deg, far finer than the pointer's backlash.
// t = Unix time (UTC). Returns topocentric azimuth (from north, clockwise) and altitude.
void moonAzAlt(time_t t, double latDeg, double lonDeg, double &az, double &alt) {
  double d = (double)t / 86400.0 - 10956.0;          // days since 2000 Jan 0.0 UT

  double N  = rev360(125.1228 - 0.0529538083 * d);
  double i  = 5.1454;
  double w  = rev360(318.0634 + 0.1643573223 * d);
  double a  = 60.2666, e = 0.054900;
  double M  = rev360(115.3654 + 13.0649929509 * d);
  double ws = rev360(282.9404 + 4.70935e-5 * d);
  double Ms = rev360(356.0470 + 0.9856002585 * d);
  double ecl = 23.4393 - 3.563e-7 * d;

  double E = M + R2D * e * sin(M * D2R) * (1.0 + e * cos(M * D2R));
  for (int k = 0; k < 5; k++)
    E = E - (E - R2D * e * sin(E * D2R) - M) / (1.0 - e * cos(E * D2R));

  double xv = a * (cos(E * D2R) - e);
  double yv = a * sqrt(1.0 - e * e) * sin(E * D2R);
  double v  = atan2(yv, xv) * R2D;
  double r  = sqrt(xv * xv + yv * yv);

  double vw = (v + w) * D2R, Nr = N * D2R, ir = i * D2R;
  double xh = r * (cos(Nr) * cos(vw) - sin(Nr) * sin(vw) * cos(ir));
  double yh = r * (sin(Nr) * cos(vw) + cos(Nr) * sin(vw) * cos(ir));
  double zh = r * (sin(vw) * sin(ir));
  double lonEcl = atan2(yh, xh) * R2D;
  double latEcl = atan2(zh, sqrt(xh * xh + yh * yh)) * R2D;

  double Ls = rev360(Ms + ws), Lm = rev360(M + w + N);
  double D = rev360(Lm - Ls), F = rev360(Lm - N);
  auto sn = [](double x) { return sin(x * D2R); };
  auto cs = [](double x) { return cos(x * D2R); };

  lonEcl += -1.274 * sn(M - 2*D) + 0.658 * sn(2*D) - 0.186 * sn(Ms)
            -0.059 * sn(2*M - 2*D) - 0.057 * sn(M - 2*D + Ms) + 0.053 * sn(M + 2*D)
            +0.046 * sn(2*D - Ms) + 0.041 * sn(M - Ms) - 0.035 * sn(D)
            -0.031 * sn(M + Ms) - 0.015 * sn(2*F - 2*D) + 0.011 * sn(M - 4*D);
  latEcl += -0.173 * sn(F - 2*D) - 0.055 * sn(M - F - 2*D) - 0.046 * sn(M + F - 2*D)
            +0.033 * sn(F + 2*D) + 0.017 * sn(2*M + F);
  r      += -0.58 * cs(M - 2*D) - 0.46 * cs(2*D);

  // ecliptic -> equatorial
  double lo = lonEcl * D2R, la = latEcl * D2R, ob = ecl * D2R;
  double xg = cos(lo) * cos(la), yg = sin(lo) * cos(la), zg = sin(la);
  double xe = xg;
  double ye = yg * cos(ob) - zg * sin(ob);
  double ze = yg * sin(ob) + zg * cos(ob);
  double RA  = atan2(ye, xe) * R2D;
  double Dec = atan2(ze, sqrt(xe * xe + ye * ye)) * R2D;

  // equatorial -> horizontal
  double UT  = fmod((double)t / 3600.0, 24.0);
  double LST = Ls + 180.0 + UT * 15.0 + lonDeg;
  double HA  = rev360(LST - RA) * D2R;
  double de = Dec * D2R, lt = latDeg * D2R;
  double x = cos(HA) * cos(de), y = sin(HA) * cos(de), z = sin(de);
  double xhor = x * sin(lt) - z * cos(lt);
  double yhor = y;
  double zhor = x * cos(lt) + z * sin(lt);
  az  = rev360(atan2(yhor, xhor) * R2D + 180.0);
  alt = asin(zhor) * R2D;

  // topocentric correction (the moon is close enough that your position on Earth matters ~1 deg)
  double mpar = asin(1.0 / r) * R2D;
  alt -= mpar * cos(alt * D2R);
}

// Project the moon direction onto the wall plane.
// wallFacing = bearing the dial faces. Result: clockwise from up, as seen by the viewer.
double wallPointerAngle(double az, double alt, double wallFacing) {
  double right = -cos(alt * D2R) * sin((az - wallFacing) * D2R);  // + = viewer's right
  double up    =  sin(alt * D2R);
  return rev360(atan2(right, up) * R2D);
}

// ---------------- Setup mode (AP + web page) ----------------
WebServer server(80);
DNSServer dns;
bool configMode = false;
String networkOptions;

const char PAGE[] PROGMEM = R"HTML(<!DOCTYPE html><html><head>
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Moon Pointer setup</title>
<style>
body{font-family:system-ui,sans-serif;max-width:480px;margin:auto;padding:12px;background:#111;color:#eee}
h2{margin:.2em 0}h3{margin:1.2em 0 .3em;color:#cbd}
label{display:block;margin:.6em 0 .2em}
input,select{width:100%;box-sizing:border-box;padding:8px;font-size:16px;border-radius:6px;border:1px solid #555;background:#222;color:#eee}
input[type=checkbox]{width:auto}
small{color:#999}
button{padding:10px 12px;font-size:16px;border-radius:6px;border:0;background:#456;color:#fff;margin:3px 0}
.row{display:flex;gap:6px;flex-wrap:wrap}.row button{flex:1}
.save{width:100%;background:#2a6;margin-top:16px}
.warn{margin-top:6px;padding:8px;border-radius:6px;background:#532;color:#fc9}
#st{margin-top:8px;padding:8px;background:#222;border-radius:6px;min-height:1.2em}
</style></head><body>
<h2>&#127769; Moon Pointer setup</h2>
<form method="post" action="/save">
<h3>Wi-Fi</h3>
<label>Network</label><input name="ssid" list="nets" value="{{SSID}}" autocomplete="off">
<datalist id="nets">{{NETS}}</datalist>
<label>Password</label><input name="pass" type="password" placeholder="{{PASSPH}}">
<h3>Location</h3>
<label>Coordinates (latitude, longitude)</label>
<input name="coords" value="{{COORDS}}" placeholder="-33.8688, 151.2093">
<small>In Google Maps, long-press your home and copy the numbers shown.</small>
<h3>Wall</h3>
<label>Dial faces (compass bearing)</label>
<input name="wall" id="wall" type="number" step="any" min="0" max="360" value="{{WALL}}" oninput="wallWarn()">
<small>The direction at your back when you look at the dial. 0=N, 90=E, 180=S, 270=W. Use true north (a map), not a compass. Works best on a wall facing roughly north or south.</small>
<div id="ww" class="warn" style="display:none">This wall faces roughly east or west. The pointer will rock back and forth instead of turning, because the moon moves mostly towards and away from the wall. A wall facing roughly north or south works much better.</div>
<label><input type="checkbox" name="rev" id="rev" {{REV}} onchange="cmd('rev&v='+(this.checked?1:0))"> Reverse motor direction</label>
<button class="save">Save &amp; restart</button>
</form>
<h3>Calibrate pointer</h3>
<small>1. Press Home. 2. Press +10&deg;: the pointer should turn clockwise; if not, tick Reverse and Home again.
3. Jog until the pointer points straight up (use a level). 4. Press Set as UP.</small>
<div class="row"><button onclick="cmd('home')">Home</button><button onclick="cmd('goto&d=0')">Go to UP</button></div>
<div class="row">
<button onclick="cmd('jog&d=-10')">&minus;10&deg;</button><button onclick="cmd('jog&d=-1')">&minus;1&deg;</button>
<button onclick="cmd('jog&d=-0.2')">&minus;0.2&deg;</button><button onclick="cmd('jog&d=0.2')">+0.2&deg;</button>
<button onclick="cmd('jog&d=1')">+1&deg;</button><button onclick="cmd('jog&d=10')">+10&deg;</button></div>
<button style="width:100%;background:#a62" onclick="cmd('up')">Set as UP</button>
<div id="st">{{CAL}}</div>
<script>
function wallWarn(){var b=parseFloat(document.getElementById('wall').value)%180;
document.getElementById('ww').style.display=(b>45&&b<135)?'block':'none';}
wallWarn();
function cmd(q){var s=document.getElementById('st');s.textContent='Working...';
fetch('/cmd?a='+q).then(r=>r.text()).then(t=>s.textContent=t).catch(()=>s.textContent='Error');}
</script></body></html>)HTML";

String htmlEscape(const String& s) {
  String o;
  for (char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&#39;"; break;
      default: o += c;
    }
  }
  return o;
}

void handleRoot() {
  String p = FPSTR(PAGE);
  p.replace("{{SSID}}", htmlEscape(cfg.ssid));
  p.replace("{{NETS}}", networkOptions);
  p.replace("{{PASSPH}}", cfg.pass.length() ? "(unchanged)" : "");
  p.replace("{{COORDS}}", String(cfg.lat, 5) + ", " + String(cfg.lon, 5));
  p.replace("{{WALL}}", String(cfg.wall, 1));
  p.replace("{{REV}}", cfg.reverse ? "checked" : "");
  p.replace("{{CAL}}", cfg.calibrated ? "Pointer is calibrated." : "Pointer not calibrated yet.");
  server.send(200, "text/html", p);
}

bool parseCoords(String s, double &la, double &lo) {
  s.replace(",", " ");
  s.trim();
  if (sscanf(s.c_str(), "%lf %lf", &la, &lo) != 2) return false;
  return la >= -90 && la <= 90 && lo >= -180 && lo <= 180;
}

void sendMessage(const String& msg) {
  server.send(200, "text/html",
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<body style='font-family:system-ui;background:#111;color:#eee;padding:16px'>" + msg + "</body>");
}

void handleSave() {
  double la, lo;
  if (!parseCoords(server.arg("coords"), la, lo)) {
    sendMessage("Couldn't read the coordinates. Use the form <b>-33.8688, 151.2093</b>.<p><a href='/' style='color:#8cf'>Back</a>");
    return;
  }
  double wall = server.arg("wall").toDouble();
  if (wall < 0 || wall > 360) {
    sendMessage("Wall bearing must be between 0 and 360.<p><a href='/' style='color:#8cf'>Back</a>");
    return;
  }
  cfg.ssid = server.arg("ssid");
  if (server.arg("pass").length()) cfg.pass = server.arg("pass");
  cfg.lat = la; cfg.lon = lo; cfg.wall = rev360(wall);
  cfg.reverse = server.hasArg("rev");
  saveSettings();
  sendMessage("Saved. Restarting&hellip; You can close this page.");
  delay(1500);
  ESP.restart();
}

void handleCmd() {
  String a = server.arg("a");
  String msg;
  if (a == "home") {
    msg = homeMotor() ? "Homed." : "Homing failed: magnet not found. Check the sensor and magnet.";
  } else if (a == "jog") {
    double deg = server.arg("d").toDouble();
    moveRelativeSteps(lround(deg * STEPS_PER_REV / 360.0));
    msg = "Moved " + String(deg, 1) + " deg.";
  } else if (a == "goto") {
    if (!homed) msg = "Press Home first.";
    else { moveToAngle(server.arg("d").toDouble()); msg = "Done."; }
  } else if (a == "rev") {
    cfg.reverse = server.arg("v") == "1";
    homed = false;
    msg = String("Motor direction ") + (cfg.reverse ? "reversed" : "normal") + ". Press Home again.";
  } else if (a == "up") {
    if (!homed) {
      msg = "Press Home first, then jog to straight up.";
    } else {
      // pos = stepsFromMagnet - upOffset, so stepsFromMagnet = pos + upOffset
      double off = fmod((double)(pos + cfg.upOffset), STEPS_PER_REV);
      if (off < 0) off += STEPS_PER_REV;
      cfg.upOffset = lround(off);
      cfg.calibrated = true;
      pos = 0;
      prefs.begin("moon", false);
      prefs.putLong("up", cfg.upOffset);
      prefs.putBool("cal", true);
      prefs.putBool("rev", cfg.reverse);
      prefs.end();
      msg = "Saved: this is UP (" + String(cfg.upOffset * 360.0 / STEPS_PER_REV, 1) + " deg from magnet).";
    }
  } else {
    msg = "Unknown command.";
  }
  server.send(200, "text/plain", msg);
}

void startConfigMode() {
  configMode = true;
  ledMode = LED_CONFIG;
  Serial.println("Setup mode");

  WiFi.mode(WIFI_STA);                 // scan first so the page can suggest networks
  int n = WiFi.scanNetworks();
  for (int k = 0; k < n; k++)
    networkOptions += "<option value=\"" + htmlEscape(WiFi.SSID(k)) + "\">";
  WiFi.scanDelete();

  WiFi.mode(WIFI_AP);
  WiFi.softAP("MoonPointer-Setup");
  delay(200);
  dns.start(53, "*", WiFi.softAPIP());  // captive portal: every name resolves to us

  server.on("/", HTTP_GET, handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/cmd", HTTP_GET, handleCmd);
  server.onNotFound([]() {
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
  });
  server.begin();
  Serial.printf("Join Wi-Fi 'MoonPointer-Setup', then open http://%s/\n",
                WiFi.softAPIP().toString().c_str());
}

void configLoop() {
  dns.processNextRequest();
  server.handleClient();
  // Press the button (after releasing it from boot) to leave setup without saving
  static bool armed = false;
  if (digitalRead(BUTTON_PIN) == HIGH) armed = true;
  else if (armed) {
    delay(30);
    if (digitalRead(BUTTON_PIN) == LOW) {
      while (digitalRead(BUTTON_PIN) == LOW) delay(10);
      ESP.restart();
    }
  }
}

// ---------------- Normal mode ----------------
bool     rehomeRequested = false;
bool     forceUpdate = true;
uint32_t lastUpdateMs = 0;
uint32_t lastHomeMs = 0;

void doHome() {
  Serial.println("Homing...");
  homeMotor();
  lastHomeMs = millis();
  if (!homed) {
    ledMode = LED_ERROR;
    Serial.println("Homing FAILED - check hall sensor/magnet, press button to retry");
  }
}

void enterConfigOnNextBoot() {
  prefs.begin("moon", false);
  prefs.putBool("cfgNext", true);
  prefs.end();
  digitalWrite(LED_PIN, HIGH);
  while (digitalRead(BUTTON_PIN) == LOW) delay(10);  // wait for release
  ESP.restart();
}

void handleButton() {
  static bool last = HIGH;
  static uint32_t downAt = 0;
  bool b = digitalRead(BUTTON_PIN);
  if (b != last) {                      // simple debounce
    delay(25);
    b = digitalRead(BUTTON_PIN);
    if (b == last) return;
    if (b == LOW) downAt = millis();
    else if (millis() - downAt < LONG_PRESS_MS) rehomeRequested = true;  // short press on release
    last = b;
  }
  if (b == LOW && millis() - downAt >= LONG_PRESS_MS) enterConfigOnNextBoot();
}

void startNormalMode() {
  Serial.println("Normal mode");
  if (!cfg.calibrated) Serial.println("WARNING: pointer not calibrated - 'up' = magnet position");
  ledMode = LED_WAITING;

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfg.ssid.c_str(), cfg.pass.c_str());
  configTzTime(LOG_TZ, "pool.ntp.org", "time.google.com");  // SNTP resyncs hourly by itself

  doHome();                             // home while Wi-Fi connects
}

void normalLoop() {
  handleButton();

  if (rehomeRequested) {
    rehomeRequested = false;
    doHome();
    forceUpdate = true;
  }
  if (!homed) return;                   // error state, waiting for button

  if (millis() - lastHomeMs > REHOME_INTERVAL_MS) {   // daily re-home corrects any missed steps
    doHome();
    forceUpdate = true;
    if (!homed) return;
  }

  time_t now = time(nullptr);
  if (now < 1700000000) { ledMode = LED_WAITING; return; }   // no valid time yet

  if (forceUpdate || millis() - lastUpdateMs >= UPDATE_INTERVAL_MS) {
    forceUpdate = false;
    lastUpdateMs = millis();

    double az, alt;
    moonAzAlt(now, cfg.lat, cfg.lon, az, alt);
    double target = wallPointerAngle(az, alt, cfg.wall);
    double err = wrap180(target - currentAngle());
    bool moved = false;
    if (fabs(err) >= MOVE_THRESHOLD_DEG) { moveToAngle(target); moved = true; }
    //ledMode = alt < 0 ? LED_BELOW : LED_OFF; // This will flash the LED when moon is below horizon
    ledMode = LED_OFF; // Does not flash LED when moon is below horizon

    struct tm lt; char buf[32];
    localtime_r(&now, &lt);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
    Serial.printf("%s  moon az %.1f alt %.1f  pointer %.1f%s\n",
                  buf, az, alt, target, moved ? "  (moved)" : "");
  }
}

// ---------------- Arduino ----------------
void setup() {
  Serial.begin(115200);
  for (int i = 0; i < 4; i++) pinMode(MOTOR_PINS[i], OUTPUT);
  motorOff();
  pinMode(HALL_PIN, INPUT_PULLUP);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);

  loadSettings();

  prefs.begin("moon", false);
  bool force = prefs.getBool("cfgNext", false);
  if (force) prefs.putBool("cfgNext", false);
  prefs.end();

  delay(50);
  bool held = digitalRead(BUTTON_PIN) == LOW;

  if (held || force || cfg.ssid.length() == 0) startConfigMode();
  else startNormalMode();
}

void loop() {
  updateLed();
  if (configMode) configLoop();
  else normalLoop();
}
