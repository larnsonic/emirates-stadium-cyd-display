// ============================================================
//  Emirates Stadium CYD  -  COMPLETE (all stages combined)
//  Board : ESP32-2432S028 "Cheap Yellow Display" (240 x 320)
//
//  What it does:
//    * Joins your WiFi and sets the clock to UK time (auto GMT/BST)
//    * Downloads Arsenal's next fixture from football-data.org
//      (refreshes every hour, remembers it if WiFi drops)
//    * Shows the green pitch with a big clock most of the time, and now and
//      then a card: NEXT MATCH, RECENT RESULTS, PL TOP 10,
//      TOP 10 SCORERS
//      (TEST_MODE swaps every 3 s)
//    * Match-day screen all day on the day of the match with a big clock,
//      turning into a MM:SS countdown for the last hour
//      (last 10 min flashes "KICK-OFF SOON!")
//    * From kick-off: live scoreboard on the pitch (checks once a
//      minute), HALF TIME, a GOAL! celebration when Arsenal score,
//      and a FULL TIME result screen, then for 3 hours it rotates:
//      result -> match summary -> league impact -> head to head
//    * Dims the screen at night (23:00 - 07:00)
//
//  Libraries needed (Arduino IDE > Tools > Manage Libraries):
//    * TFT_eSPI     (set up for the CYD - see README)
//    * ArduinoJson  by Benoit Blanchon  (version 7.x)
// ============================================================
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <TFT_eSPI.h>
#include "BigDigits.h"        // big numbers for the match-day clock / countdown
#include "ClockFonts.h"       // pitch clock digits + small capitals for the date

// ---------------- YOUR SETTINGS -----------------------------
// WiFi name/password and football-data.org token live in secrets.h
// (copy secrets.example.h to secrets.h and fill it in - never upload it)
#include "secrets.h"
// ------------------------------------------------------------

// TEST MODE: 1 = swap pitch/details every 3 s,  0 = normal timing
#define TEST_MODE 0
#if TEST_MODE
const unsigned long PITCH_MS   = 3000;
const unsigned long CARD_MS    = 3000;    // next-match card
const unsigned long LIST_MS    = 3000;    // table / scorers cards
#else
const unsigned long PITCH_MS   = 50000;   // plain pitch most of the time
const unsigned long CARD_MS    = 15000;   // next-match card
const unsigned long LIST_MS    = 15000;   // table / scorers (more to read)
#endif

// COUNTDOWN TEST: pretend kick-off is this many seconds after
// power-on (0 = off, use the real fixture). 660 = 11 minutes, so you
// see the big countdown, then "KICK-OFF SOON!" after 1 minute.
#define TEST_KICKOFF_IN_S 0

// MATCH SIMULATOR: 1 = play a fake match on your desk (about 3 min:
// Arsenal score at 23' and 67', the other team at 51', half time,
// full time + WIN celebration, then it starts again).  0 = real matches only.
#define TEST_SIM_MATCH 0
// result of the fake match: 0 = WIN 2-1, 1 = DRAW 1-1, 2 = LOSS 1-2
#define TEST_SIM_RESULT 0

// MATCH-DAY SCREEN: on the day of the match (from MATCHDAY_FROM_HOUR)
// the match details + a normal clock take over. In the last
// COUNTDOWN_MINUTES before kick-off it switches to a MM:SS countdown.
const int  MATCHDAY_FROM_HOUR = 0;      // 0 = from midnight, 8 = from 08:00 ...
const long COUNTDOWN_MINUTES  = 60;

// big clock in the middle of the plain pitch (1 = on, 0 = plain pitch)
#define PITCH_CLOCK 1

// TAP THE SCREEN (non-match days): jump to the next card
#define TOUCH_ENABLED 1
#define TOUCH_IRQ_PIN 36      // CYD touch chip "pen down" signal (LOW while touched)

// PRESS AND HOLD the screen (about 1 s) to cycle the brightness:
// FULL -> HIGH -> MEDIUM -> LOW -> FULL ...  (remembered after power cuts)
const int  BRIGHT_LEVELS[4]   = { 255, 170, 100, 45 };
const char* BRIGHT_NAMES[4]   = { "FULL", "HIGH", "MEDIUM", "LOW" };
const unsigned long LONG_PRESS_MS = 1000;

// which cards to show (1 = on, 0 = off)
#define SHOW_NEXT_MATCH 1
#define SHOW_TABLE      1
#define SHOW_SCORERS    1
#define SHOW_RESULTS    1
#define SHOW_UPCOMING   1
const int UPCOMING_DAYS = 4;              // league fixtures for the next few days
const int RESULTS_DAYS = 4;               // "past few days" of PL results

const int   TEAM_ID         = 57;        // Arsenal on football-data.org
#define     SCREEN_ROTATION 0            // change to 2 if upside down
const int   BRIGHT_DAY      = 255;       // 0-255 (first-time default; press-and-hold changes it)
const int   BRIGHT_NIGHT    = 25;
const int   NIGHT_START_H   = 23;
const int   NIGHT_END_H     = 7;
const unsigned long REFRESH_MS = 1UL * 60 * 60 * 1000;   // data refresh: every hour
const unsigned long RETRY_MS   = 5UL * 60 * 1000;        // after a failure

TFT_eSPI tft = TFT_eSPI();
TFT_eSprite bigNum = TFT_eSprite(&tft);   // off-screen buffer: no flicker
Preferences prefs;

enum View { VIEW_PITCH, VIEW_NEXT, VIEW_TABLE, VIEW_SCORERS, VIEW_RESULTS, VIEW_UPCOMING };
View view = VIEW_PITCH;
unsigned long viewSince = 0;
void showView(View v);
void drawView(View v);
View nextCard();
unsigned long viewDuration(View v);
void saveFixture();
void loadFixture();

// ---------- colours (RGB565) --------------------------------
#define GRASS_A  0x2CC5
#define GRASS_B  0x2444
#define LINE_W   TFT_WHITE
#define ARS_RED  0xE000
#define PANEL_BG 0x0841
#define GOLD     0xFEA0

// ---------- board LED (active LOW) --------------------------
#define LED_R 4
#define LED_G 16
#define LED_B 17
#define BL_PIN 21

// ---------- pitch geometry ----------------------------------
const int SCR_W = 240, SCR_H = 320;
const float PITCH_LEN_PX = 304.0;
const float S  = PITCH_LEN_PX / 105.0;
const int PW = (int)(68.0 * S + 0.5);
const int PX = (SCR_W - PW) / 2;
const int PY = (SCR_H - (int)PITCH_LEN_PX) / 2;
const int PH = (int)PITCH_LEN_PX;
const int CX = SCR_W / 2, CY = SCR_H / 2;
int m(float metres) { return (int)(metres * S + 0.5); }

// ---------- fixture data ------------------------------------
struct Fixture {
  bool   valid = false;
  long   id = 0;               // football-data.org match id
  time_t kickoff = 0;          // UTC epoch
  char   opponent[24] = "";
  char   tla[6] = "";
  bool   home = true;
  char   comp[28] = "";
  char   status[12] = "";
  char   compCode[6] = "";     // "PL", "CL", ...
} nextMatch;

// the match Arsenal played in the last few hours (so a restart still shows full time)
Fixture justPlayed;
int  jpHome = 0, jpAway = 0;
long ftShownId = 0;            // match whose full-time screens we already started

// league table (top 10) and top scorers (top 10)
struct TableRow  { int pos; char team[14]; int played; int gd; int pts; bool ars; };
struct ScorerRow { char name[18]; char tla[5]; int goals; bool ars; };
TableRow  table[10];  int tableCount = 0;
ScorerRow scorers[10]; int scorerCount = 0;
// recent Premier League results (newest first)
struct ResultRow { time_t ko; char home[5]; char away[5]; int hg; int ag; bool ars; };
// upcoming Premier League fixtures (soonest first)
struct FixRow { time_t ko; char home[5]; char away[5]; bool live; bool ars; int hg; int ag; int minute; };
FixRow upcomingRows[10]; int upcomingCount = 0;
unsigned long lastLeagueLive = 0;   // last quick refresh while other games are on
const unsigned long LEAGUE_LIVE_MS = 3UL * 60 * 1000;   // every 3 min during games
ResultRow results[10]; int resultCount = 0;
int cardIndex = 0;

// match-eve state
enum Mode { MODE_NORMAL, MODE_EVE, MODE_LIVE, MODE_FT };
Mode mode = MODE_NORMAL;

// live match state
struct Live {
  char status[12] = "";      // TIMED / IN_PLAY / PAUSED / FINISHED
  int  hg = 0, ag = 0;       // home / away goals
  int  minute = -1;          // -1 = not given by the API
  char arsScorer[24] = "";   // latest Arsenal scorer (if the API gives it)
  int  htH = -1, htA = -1;   // half-time score (-1 = unknown)
  char venue[32] = "";
  char referee[32] = "";
  char clockText[12] = "";   // real match clock from ESPN, e.g. "51'" or "45'+2'"
  // live team stats from ESPN, [0] = home, [1] = away
  bool statsOk = false;
  int  poss[2] = {0, 0}, shots[2] = {0, 0}, onTarget[2] = {0, 0}, corners[2] = {0, 0}, fouls[2] = {0, 0};
} live;

// league position (filled by fetchTable, whole table not just top 10)
int  arsPos = -1, arsPts = 0;          // Arsenal now
int  prePos = -1;                       // Arsenal before kick-off
char firstTla[5] = "", secondTla[5] = "";
int  firstPts = 0, secondPts = 0;

// head to head vs this opponent
struct H2H { bool known = false; int n = 0, w = 0, d = 0, l = 0, goals = 0; } h2h;

// full-time rotation
enum FtView { FT_RESULT, FT_MESSAGE, FT_SUMMARY, FT_LEAGUE, FT_TABLE, FT_SCORERS, FT_H2H, FT_NEXT, FT_UPCOMING, FT_COUNT };
Fixture upcoming;            // the match after this one (for "WE GO AGAIN" / next-match card)
const Fixture* cardFix = nullptr;   // next-match card: nullptr = nextMatch
int ftView = FT_RESULT;
unsigned long ftViewSince = 0;
unsigned long lastFtRefresh = 0;
const unsigned long FT_RESULT_MS = 15000;
const unsigned long FT_CARD_MS   = 15000;
int  prevArs = -1, prevOpp = -1;   // last score we showed (-1 = none yet)
unsigned long lastPoll = 0;
unsigned long ftUntil = 0;         // full-time screen stays until this millis()
unsigned long simStart = 0;
const unsigned long LIVE_POLL_MS = 30000;      // every 30 s (ESPN is near-live)
#define USE_ESPN_LIVE 1                          // 1 = live score from ESPN (fast), 0 = football-data only
const unsigned long FT_SHOW_MS   = 3UL * 3600 * 1000;
const unsigned long WIN_CELEBRATE_MS = 20000;     // at the final whistle
const unsigned long WIN_REPLAY_MS    = 15UL * 60 * 1000;  // short replay every 15 min
unsigned long lastWinReplay = 0;
long lastSecsDrawn = -1;
time_t testKickoff = 0;       // which card comes next after the pitch

unsigned long lastFetch = 0;
bool lastFetchOk = false;
int  lastMinuteDrawn = -1;
int  currentBrightness = -1;
int  brightLevel = 0;          // index into BRIGHT_LEVELS (saved)
int  touchEvent = 0;           // this loop: 0 none, 1 tap, 2 long press
int  eveCard = -1;             // match day: -1 = main match screen, else a View being shown
unsigned long eveSince = 0;
int  eveCardIndex = 0;


// ============================================================
//  DRAWING
// ============================================================
void drawStripes() {
  const int stripes = 12;
  int h = SCR_H / stripes + 1;
  for (int i = 0; i < stripes; i++)
    tft.fillRect(0, i * h, SCR_W, h, (i % 2) ? GRASS_A : GRASS_B);
}

void drawPenaltyEnd(bool top) {
  int dir = top ? 1 : -1;
  int gl  = top ? PY : PY + PH;
  int bw = m(40.32), bd = m(16.5);
  tft.drawRect(CX - bw / 2, top ? gl : gl - bd, bw, bd, LINE_W);
  int gw = m(18.32), gd = m(5.5);
  tft.drawRect(CX - gw / 2, top ? gl : gl - gd, gw, gd, LINE_W);
  int spotY = gl + dir * m(11);
  tft.fillCircle(CX, spotY, 1, LINE_W);
  int r = m(9.15), boxEdge = gl + dir * bd;
  for (int a = 0; a < 360; a += 2) {
    float rad = a * DEG_TO_RAD;
    int x = CX + (int)(r * cos(rad)), y = spotY + (int)(r * sin(rad));
    if ((top && y > boxEdge) || (!top && y < boxEdge)) tft.drawPixel(x, y, LINE_W);
  }
  int gwid = m(7.32);
  tft.drawRect(CX - gwid / 2, top ? gl - 4 : gl, gwid, 4, LINE_W);
}

void drawPitch() {
  drawStripes();
  tft.drawRect(PX, PY, PW, PH, LINE_W);
  tft.drawFastHLine(PX, CY, PW, LINE_W);
  tft.drawCircle(CX, CY, m(9.15), LINE_W);
  tft.fillCircle(CX, CY, 2, LINE_W);
  drawPenaltyEnd(true);
  drawPenaltyEnd(false);
  // corner arcs: a quarter circle INSIDE the pitch at each corner
  int c = max(4, m(1.0));
  tft.drawCircleHelper(PX,      PY,      c, 0x4, LINE_W);   // top-left
  tft.drawCircleHelper(PX + PW - 1, PY,  c, 0x8, LINE_W);   // top-right
  tft.drawCircleHelper(PX,      PY + PH - 1, c, 0x2, LINE_W);   // bottom-left
  tft.drawCircleHelper(PX + PW - 1, PY + PH - 1, c, 0x1, LINE_W);   // bottom-right
}

// ---------- card frame (shared by all cards) ----------------
const int CARD_X = 14, CARD_Y = 34, CARD_W = SCR_W - 28, CARD_H = 252;

void drawCardFrame(const char* title) {
  drawPitch();                                   // pitch stays behind the card
  tft.fillRoundRect(CARD_X, CARD_Y, CARD_W, CARD_H, 10, PANEL_BG);
  tft.drawRoundRect(CARD_X, CARD_Y, CARD_W, CARD_H, 10, ARS_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(GOLD, PANEL_BG);
  tft.drawString(title, CX, CARD_Y + 22, 2);
  tft.drawFastHLine(CARD_X + 30, CARD_Y + 36, CARD_W - 60, ARS_RED);
  // data-status dot (top-right): green = data OK, red = download failed
  tft.fillCircle(CARD_X + CARD_W - 12, CARD_Y + 12, 3, lastFetchOk ? TFT_GREEN : ARS_RED);
}

void drawWaiting() {
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("Waiting for data...", CX, CY, 2);
}

// ---------- card 1: next match ------------------------------
void drawNextCard() {
  const Fixture& f = cardFix ? *cardFix : nextMatch;   // which fixture to show
  drawCardFrame("NEXT MATCH");
  const int y = CARD_Y;
  tft.setTextDatum(MC_DATUM);
  if (!f.valid) {
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString(lastFetchOk ? "To be confirmed" : "Waiting for data...", CX, CY, 2);
    return;
  }
  const char* topTeam = f.home ? "ARSENAL" : f.opponent;
  const char* botTeam = f.home ? f.opponent : "ARSENAL";
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(topTeam, CX, y + 66, 4);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("vs", CX, y + 87, 2);      // nudged up: optically centred between the names
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(botTeam, CX, y + 114, 4);

  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString(f.home ? "Emirates Stadium (Home)" : "Away", CX, y + 148, 2);

  struct tm lt;
  localtime_r(&f.kickoff, &lt);
  char d[24], k[8];
  strftime(d, sizeof(d), "%a %e %b", &lt);
  strftime(k, sizeof(k), "%H:%M", &lt);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(d, CX, y + 186, 4);
  tft.setTextColor(GOLD, PANEL_BG);
  tft.drawString(k, CX, y + 212, 4);

  long secs = (long)(f.kickoff - time(nullptr));
  char in[24] = "";
  if (secs > 2 * 86400)      snprintf(in, sizeof(in), "in %ld days", secs / 86400);
  else if (secs > 3600)      snprintf(in, sizeof(in), "in %ld hours", secs / 3600);
  else if (secs > 0)         snprintf(in, sizeof(in), "in %ld min", secs / 60);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString(in, CX, y + 236, 2);
}

// ---------- card 2: Premier League top 10 -------------------
void drawTableCard() {
  drawCardFrame("PREMIER LEAGUE");
  if (tableCount == 0) { drawWaiting(); return; }
  const int x = CARD_X, top = CARD_Y + 44, rowH = 19;
  // column headings
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.setTextDatum(TR_DATUM);  tft.drawString("#", x + 20, top, 1);
  tft.setTextDatum(TL_DATUM);
  tft.drawString("TEAM", x + 28, top, 1);
  tft.setTextDatum(TR_DATUM);
  tft.drawString("P",   x + 140, top, 1);
  tft.drawString("GD",  x + 170, top, 1);
  tft.drawString("PTS", x + CARD_W - 8, top, 1);

  for (int i = 0; i < tableCount; i++) {
    int y = top + 12 + i * rowH;
    uint16_t bg = table[i].ars ? ARS_RED : PANEL_BG;
    if (table[i].ars) tft.fillRect(x + 3, y - 1, CARD_W - 6, rowH, ARS_RED);
    char b[8];
    tft.setTextColor(TFT_WHITE, bg);
    tft.setTextDatum(TR_DATUM);                       // numbers right-aligned in a column
    snprintf(b, sizeof(b), "%d", table[i].pos);
    tft.drawString(b, x + 20, y, 2);
    tft.setTextDatum(TL_DATUM);
    tft.drawString(table[i].team, x + 28, y, 2);
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(table[i].ars ? TFT_WHITE : TFT_LIGHTGREY, bg);
    snprintf(b, sizeof(b), "%d", table[i].played);   tft.drawString(b, x + 140, y, 2);
    snprintf(b, sizeof(b), "%+d", table[i].gd);      tft.drawString(b, x + 170, y, 2);
    tft.setTextColor(table[i].ars ? TFT_WHITE : GOLD, bg);
    snprintf(b, sizeof(b), "%d", table[i].pts);      tft.drawString(b, x + CARD_W - 8, y, 2);
  }
}

// ---------- card 3: top 10 scorers --------------------------
void drawScorersCard() {
  drawCardFrame("TOP SCORERS");
  if (scorerCount == 0) { drawWaiting(); return; }
  const int x = CARD_X, top = CARD_Y + 44, rowH = 19;
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.setTextDatum(TR_DATUM);  tft.drawString("#", x + 20, top, 1);
  tft.setTextDatum(TL_DATUM);
  tft.drawString("PLAYER", x + 28, top, 1);
  tft.setTextDatum(TR_DATUM);
  tft.setTextDatum(TL_DATUM); tft.drawString("CLUB", x + 140, top, 1);
  tft.setTextDatum(TR_DATUM);
  tft.drawString("G", x + CARD_W - 8, top, 1);

  for (int i = 0; i < scorerCount; i++) {
    int y = top + 12 + i * rowH;
    uint16_t bg = scorers[i].ars ? ARS_RED : PANEL_BG;
    if (scorers[i].ars) tft.fillRect(x + 3, y - 1, CARD_W - 6, rowH, ARS_RED);
    char b[8];
    tft.setTextColor(TFT_WHITE, bg);
    tft.setTextDatum(TR_DATUM);                       // numbers right-aligned in a column
    snprintf(b, sizeof(b), "%d", i + 1);
    tft.drawString(b, x + 20, y, 2);
    tft.setTextDatum(TL_DATUM);
    tft.drawString(scorers[i].name, x + 28, y, 2);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(scorers[i].ars ? TFT_WHITE : TFT_LIGHTGREY, bg);
    tft.drawString(scorers[i].tla, x + 140, y, 2);
    tft.setTextDatum(TR_DATUM);
    tft.setTextColor(scorers[i].ars ? TFT_WHITE : GOLD, bg);
    snprintf(b, sizeof(b), "%d", scorers[i].goals);
    tft.drawString(b, x + CARD_W - 8, y, 2);
  }
}

// ---------- card 4: recent results -------------------------
// score in fixed columns: home goals right-aligned, dash centred, away goals left-aligned
void drawScoreCols(int hg, int ag, int cx, int y, uint16_t col, uint16_t bg) {
  char a[4], b[4];
  snprintf(a, sizeof(a), "%d", hg); snprintf(b, sizeof(b), "%d", ag);
  tft.setTextColor(col, bg);
  tft.setTextDatum(TR_DATUM); tft.drawString(a, cx - 6, y, 2);
  tft.setTextDatum(TC_DATUM); tft.drawString("-", cx, y, 2);
  tft.setTextDatum(TL_DATUM); tft.drawString(b, cx + 6, y, 2);
}

// ---------- card: upcoming league fixtures ------------------
void drawUpcomingCard() {
  drawCardFrame("UPCOMING");
  if (upcomingCount == 0) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString(lastFetchOk ? "No games in the next few days" : "Waiting for data...", CX, CY, 2);
    return;
  }
  const int x = CARD_X, top = CARD_Y + 46, rowH = 20;
  char lastDay[6] = "";
  for (int i = 0; i < upcomingCount; i++) {
    int y = top + i * rowH;
    const FixRow& r = upcomingRows[i];
    uint16_t bg = r.ars ? ARS_RED : PANEL_BG;
    if (r.ars) tft.fillRect(x + 3, y - 2, CARD_W - 6, rowH, ARS_RED);
    struct tm lt; localtime_r(&r.ko, &lt);
    char day[6]; strftime(day, sizeof(day), "%a", &lt);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(r.ars ? TFT_WHITE : TFT_LIGHTGREY, bg);
    if (strcmp(day, lastDay) != 0) tft.drawString(day, x + 8, y, 2);
    strlcpy(lastDay, day, sizeof(lastDay));
    // HOME  16:30  AWAY
    tft.setTextColor(TFT_WHITE, bg);
    tft.setTextDatum(TR_DATUM); tft.drawString(r.home, x + 96, y, 2);
    tft.setTextDatum(TL_DATUM); tft.drawString(r.away, x + 150, y, 2);
    if (r.live) drawScoreCols(r.hg, r.ag, x + 123, y, r.ars ? TFT_WHITE : ARS_RED, bg);   // live score
    else {
      char k[8]; strftime(k, sizeof(k), "%H:%M", &lt);
      tft.setTextColor(r.ars ? TFT_WHITE : GOLD, bg);
      tft.setTextDatum(TC_DATUM); tft.drawString(k, x + 123, y, 2);
    }
    if (r.live) {                                                // minute / HT / LIVE, small
      char mn[8];
      if (r.minute == -2)     strlcpy(mn, "HT", sizeof(mn));
      else if (r.minute >= 0) snprintf(mn, sizeof(mn), "%d'", r.minute);
      else                    strlcpy(mn, "LIVE", sizeof(mn));
      tft.setTextDatum(TR_DATUM);
      tft.setTextColor(r.ars ? TFT_WHITE : ARS_RED, bg);
      tft.drawString(mn, x + CARD_W - 6, y + 4, 1);
    }
  }
}

void drawResultsCard() {
  drawCardFrame("RECENT RESULTS");
  if (resultCount == 0) {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString(lastFetchOk ? "No games in the last few days" : "Waiting for data...", CX, CY, 2);
    return;
  }
  const int x = CARD_X, top = CARD_Y + 46, rowH = 20;
  char lastDay[6] = "";
  for (int i = 0; i < resultCount; i++) {
    int y = top + i * rowH;
    uint16_t bg = results[i].ars ? ARS_RED : PANEL_BG;
    if (results[i].ars) tft.fillRect(x + 3, y - 2, CARD_W - 6, rowH, ARS_RED);
    // day, only when it changes ("Sat", then blank until "Sun")
    struct tm lt; localtime_r(&results[i].ko, &lt);
    char day[6]; strftime(day, sizeof(day), "%a", &lt);
    tft.setTextDatum(TL_DATUM);
    tft.setTextColor(results[i].ars ? TFT_WHITE : TFT_LIGHTGREY, bg);
    if (strcmp(day, lastDay) != 0) tft.drawString(day, x + 8, y, 2);
    strlcpy(lastDay, day, sizeof(lastDay));
    // HOME  2 - 1  AWAY
    tft.setTextColor(TFT_WHITE, bg);
    tft.setTextDatum(TR_DATUM); tft.drawString(results[i].home, x + 96, y, 2);
    tft.setTextDatum(TL_DATUM); tft.drawString(results[i].away, x + 150, y, 2);
    drawScoreCols(results[i].hg, results[i].ag, x + 123, y, results[i].ars ? TFT_WHITE : GOLD, bg);
  }
}

// ============================================================
//  MATCH-EVE COUNTDOWN SCREEN
// ============================================================
const int EVE_X = 4, EVE_Y = 22, EVE_W = SCR_W - 8, EVE_H = 278;
int lastFlash = -1;
char lastNumText[8] = "";         // big number currently on screen
uint16_t lastNumCol = 0;

void drawEveStatic(bool playing) {
  drawPitch();
  tft.fillRoundRect(EVE_X, EVE_Y, EVE_W, EVE_H, 12, PANEL_BG);
  tft.drawRoundRect(EVE_X, EVE_Y, EVE_W, EVE_H, 12, ARS_RED);
  tft.drawRoundRect(EVE_X + 1, EVE_Y + 1, EVE_W - 2, EVE_H - 2, 11, ARS_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextPadding(0);

  // title: MATCH DAY / MATCH DAY TOMORROW
  time_t now = time(nullptr);
  struct tm a, b;
  localtime_r(&now, &a);
  localtime_r(&nextMatch.kickoff, &b);
  bool today = (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year);
  tft.setTextColor(GOLD, PANEL_BG);
  tft.drawString(playing ? "MATCH DAY" : (today ? "MATCH DAY" : "MATCH DAY TOMORROW"),
                 CX, EVE_Y + 18, 2);

  const char* topTeam = nextMatch.home ? "ARSENAL" : nextMatch.opponent;
  const char* botTeam = nextMatch.home ? nextMatch.opponent : "ARSENAL";
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(topTeam, CX, EVE_Y + 50, 4);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("vs", CX, EVE_Y + 71, 2);  // nudged up: optically centred between the names
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(botTeam, CX, EVE_Y + 98, 4);

  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString(nextMatch.home ? "Emirates Stadium (Home)" : "Away", CX, EVE_Y + 130, 2);

  char k[32];
  strftime(k, sizeof(k), "Kick-off  %a %e %b  %H:%M", &b);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(k, CX, EVE_Y + 160, 2);
  tft.drawFastHLine(EVE_X + 24, EVE_Y + 174, EVE_W - 48, ARS_RED);
  lastSecsDrawn = -1;
  lastFlash = -1;
  lastNumText[0] = 0;
}

// is today (local time) the day of the next match, and past MATCHDAY_FROM_HOUR?
bool isMatchDay() {
  time_t now = time(nullptr);
  struct tm a, b;
  localtime_r(&now, &a);
  localtime_r(&nextMatch.kickoff, &b);
  return a.tm_year == b.tm_year && a.tm_yday == b.tm_yday && a.tm_hour >= MATCHDAY_FROM_HOUR;
}

// big numbers area under the red line
const int NUM_W = EVE_W - 12, NUM_H = 86;
const int NUM_X = EVE_X + 6, NUM_Y = EVE_Y + 186;

void ensureBigNum() {
  if (!bigNum.created()) {
    bigNum.setColorDepth(16);
    bigNum.createSprite(NUM_W, NUM_H);
    bigNum.loadFont(BigDigits);
  }
}

// big clock on the plain pitch: "stadium screen" panel over the centre circle
//   dark panel inside the touchlines, red strip along the top,
//   clean white digits, date in small grey capitals underneath
int lastPitchClockMin = -1;
// letter-spaced text in the loaded smooth font (no space glyph needed)
int spacedWidth(TFT_eSprite& sp, const String& txt, int gap, int spaceW) {
  int total = 0;
  for (unsigned i = 0; i < txt.length(); i++) {
    if (txt[i] == ' ') { total += spaceW; continue; }
    char c[2] = { txt[i], 0 }; total += sp.textWidth(c) + gap;
  }
  return total - gap;
}
void drawSpaced(TFT_eSprite& sp, const String& txt, int cx, int y, int gap, int spaceW) {
  int x = cx - spacedWidth(sp, txt, gap, spaceW) / 2;
  sp.setTextDatum(TL_DATUM);
  for (unsigned i = 0; i < txt.length(); i++) {
    if (txt[i] == ' ') { x += spaceW; continue; }
    char c[2] = { txt[i], 0 };
    sp.drawString(c, x, y);
    x += sp.textWidth(c) + gap;
  }
}

void drawPitchClock() {
#if PITCH_CLOCK
  struct tm t;
  if (!getLocalTime(&t, 20)) return;
  bool showNext = nextMatch.valid && nextMatch.kickoff > time(nullptr);
  const int PW_ = 156, PH_ = 80, R = 10;
  const uint16_t KEY = TFT_MAGENTA;                  // corners stay see-through
  TFT_eSprite pc = TFT_eSprite(&tft);
  pc.setColorDepth(16);
  if (!pc.createSprite(PW_, PH_)) return;
  pc.fillSprite(KEY);
  pc.fillRoundRect(0, 0, PW_, PH_, R, ARS_RED);      // red shows as a strip on top
  pc.fillRoundRect(0, 3, PW_, PH_ - 3, R, PANEL_BG);

  // time
  char hm[8]; strftime(hm, sizeof(hm), "%H:%M", &t);
  pc.loadFont(ClockDigits);
  pc.setTextColor(TFT_WHITE, PANEL_BG);
  pc.setTextDatum(TC_DATUM);
  pc.drawString(hm, PW_ / 2, 34 - CLOCK_DIGIT_H / 2);
  pc.unloadFont();

  // date: "SAT 5 DEC"
  char dt[16]; strftime(dt, sizeof(dt), "%a %e %b", &t);
  String d = String(dt); d.toUpperCase(); d.replace("  ", " ");
  pc.loadFont(SmallCaps);
  pc.setTextColor(0xAD55, PANEL_BG);                 // light grey
  drawSpaced(pc, d, PW_ / 2, 65 - SMALLCAPS_H / 2, 2, 5);
  pc.unloadFont();

  pc.pushSprite(CX - PW_ / 2, CY - PH_ / 2, KEY);
  pc.deleteSprite();

  // next match: small pill near the bottom of the screen
  //   "NEXT: TOT (A) SUN 16:30" (within a week) or "NEXT: BOU (H) 12 DEC"
  if (showNext) {
    struct tm k; localtime_r(&nextMatch.kickoff, &k);
    long days = (long)(nextMatch.kickoff - time(nullptr)) / 86400;
    char when[16];
    if (days < 6) strftime(when, sizeof(when), "%a %H:%M", &k);
    else          strftime(when, sizeof(when), "%e %b", &k);
    String opp = nextMatch.tla[0] ? String(nextMatch.tla) : String(nextMatch.opponent).substring(0, 3);
    String nx = "NEXT: " + opp + (nextMatch.home ? " (H) " : " (A) ") + String(when);
    nx.toUpperCase(); nx.replace("  ", " "); nx.trim();

    TFT_eSprite np = TFT_eSprite(&tft);
    np.setColorDepth(16);
    np.loadFont(TinyCaps);
    int tw = spacedWidth(np, nx, 1, 4);
    const int NH = 20, NW = tw + 22;
    if (np.createSprite(NW, NH)) {
      np.fillSprite(KEY);
      np.fillRoundRect(0, 0, NW, NH, 8, PANEL_BG);
      np.drawRoundRect(0, 0, NW, NH, 8, ARS_RED);
      np.setTextColor(GOLD, PANEL_BG);
      drawSpaced(np, nx, NW / 2, (NH - TINYCAPS_H) / 2, 1, 4);
      np.pushSprite(CX - NW / 2, SCR_H - 34, KEY);
      np.deleteSprite();
    }
    np.unloadFont();
  }
  lastPitchClockMin = t.tm_min;
#endif
}

void drawBigNumber(const char* txt, uint16_t col) {
  if (strcmp(txt, lastNumText) == 0 && col == lastNumCol) return;   // nothing changed
  strlcpy(lastNumText, txt, sizeof(lastNumText));
  lastNumCol = col;
  ensureBigNum();
  bigNum.fillSprite(PANEL_BG);
  bigNum.setTextColor(col, PANEL_BG);
  bigNum.setTextDatum(TC_DATUM);                     // top-centre: digits are 77 px tall
  bigNum.drawString(txt, NUM_W / 2, (NUM_H - 77) / 2);
  bigNum.pushSprite(NUM_X, NUM_Y);
}

// clock (more than an hour to go) or MM:SS countdown (last hour)
void drawEveDigits(long secs) {
  if (secs < 0) secs = 0;
  char txt[8];
  uint16_t col;
  bool soon = secs <= 600;                           // last 10 minutes
  int flash = soon ? (int)(secs % 2 == 0) : 0;

  if (secs > COUNTDOWN_MINUTES * 60) {
    struct tm t;                                     // normal clock HH:MM
    if (!getLocalTime(&t, 20)) return;
    strftime(txt, sizeof(txt), "%H:%M", &t);
    col = TFT_WHITE;
  } else {
    long mm = secs / 60, ss = secs % 60;             // countdown MM:SS
    snprintf(txt, sizeof(txt), "%02ld:%02ld", mm, ss);
    col = soon ? (flash ? ARS_RED : TFT_WHITE) : GOLD;
  }
  drawBigNumber(txt, col);

  // last 10 minutes: "KICK-OFF SOON!" flashes in place of the kick-off line
  if (flash != lastFlash) {
    if (soon) {
      tft.fillRect(EVE_X + 6, EVE_Y + 149, EVE_W - 12, 24, PANEL_BG);
      tft.setTextDatum(MC_DATUM);
      tft.setTextColor(flash ? GOLD : ARS_RED, PANEL_BG);
      tft.drawString("KICK-OFF SOON!", CX, EVE_Y + 161, 4);
    }
    lastFlash = flash;
  }
}

// ============================================================
//  LIVE SCOREBOARD / GOAL / FULL TIME
// ============================================================
const char* homeTla() { return nextMatch.home ? "ARS" : (nextMatch.tla[0] ? nextMatch.tla : "OPP"); }
const char* awayTla() { return nextMatch.home ? (nextMatch.tla[0] ? nextMatch.tla : "OPP") : "ARS"; }
int arsGoals() { return nextMatch.home ? live.hg : live.ag; }
int oppGoals() { return nextMatch.home ? live.ag : live.hg; }

// "34'", "HT", "45+'", "90+'"
// the match has started: the data says so, or kick-off time has passed
// (the free data can be a few minutes late changing to IN_PLAY)
bool matchUnderway() {
  if (strcmp(live.status, "IN_PLAY") == 0) return true;
  if (strcmp(live.status, "PAUSED") == 0 || strcmp(live.status, "FINISHED") == 0) return false;
  return time(nullptr) >= nextMatch.kickoff;
}

void minuteText(char* out, size_t n) {
  if (strcmp(live.status, "PAUSED") == 0) { strlcpy(out, "HALF TIME", n); return; }
  if (strcmp(live.status, "FINISHED") == 0) { strlcpy(out, "FULL TIME", n); return; }
  if (strcmp(live.status, "IN_PLAY") == 0 && live.clockText[0]) {   // real clock from ESPN
    strlcpy(out, live.clockText, n); return;
  }
  if (!matchUnderway()) { strlcpy(out, "KICK-OFF", n); return; }
  int m = live.minute;
  if (m < 0) {                                   // estimate from the clock
    long el = (long)(time(nullptr) - nextMatch.kickoff) / 60;   // minutes since kick-off
    // minutes played, like the TV clock (10:19 on TV -> 10')
    if (el < 45)      m = el;                    // first half
    else if (el < 48) { strlcpy(out, "45+'", n); return; }      // added time
    else if (el < 63) { strlcpy(out, "HALF TIME", n); return; } // ~15 min break
    else              m = 45 + (el - 63);        // second half
    if (el >= 63 && m < 46) m = 46;
    if (m < 1) m = 1;
  }
  if (m > 90) snprintf(out, n, "90+'");
  else        snprintf(out, n, "%d'", m);
}

// red dot + "LIVE" in the scoreboard; blinks once a second while the ball is rolling
bool liveTagOn = false;
unsigned long liveTagSince = 0;
void drawLiveTag(bool on) {
  const int x = 8, y = 8;
  tft.fillRect(x + 10, y + 46, 48, 18, PANEL_BG);
  if (on) {
    tft.fillCircle(x + 16, y + 54, 4, ARS_RED);
    tft.setTextColor(ARS_RED, PANEL_BG);
    tft.setTextDatum(ML_DATUM);
    tft.drawString("LIVE", x + 24, y + 55, 2);
    tft.setTextDatum(MC_DATUM);
  }
  liveTagOn = on;
  liveTagSince = millis();
}

void drawScoreboard(bool isLive) {
  const int x = 8, y = 8, w = SCR_W - 16, h = 70;
  tft.fillRoundRect(x, y, w, h, 10, PANEL_BG);
  tft.drawRoundRect(x, y, w, h, 10, isLive ? ARS_RED : TFT_LIGHTGREY);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(homeTla(), x + 38, y + 26, 4);
  tft.drawString(awayTla(), x + w - 38, y + 26, 4);
  char sc[12]; snprintf(sc, sizeof(sc), "%d - %d", live.hg, live.ag);
  tft.setTextColor(GOLD, PANEL_BG);
  tft.drawString(sc, CX, y + 26, 4);
  char mt[16]; minuteText(mt, sizeof(mt));
  if (isLive && matchUnderway()) drawLiveTag(true);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(mt, CX, y + 55, 2);
}

// simple live team stats on the pitch, under the scoreboard
//    58%   POSSESSION   42%      home on the left, like the scoreboard
//    [=========|======]          Arsenal's share in red
void drawLiveStats() {
  if (!live.statsOk) return;
  const int x = 16, y = 92, w = SCR_W - 32, rowH = 28, rows = 5, h = rows * rowH + 10;
  tft.fillRoundRect(x, y, w, h, 10, PANEL_BG);
  tft.drawRoundRect(x, y, w, h, 10, ARS_RED);
  const char* lbl[rows] = { "POSSESSION", "SHOTS", "ON TARGET", "CORNERS", "FOULS" };
  const int* val[rows]  = { live.poss, live.shots, live.onTarget, live.corners, live.fouls };
  bool arsHome = nextMatch.home;
  for (int i = 0; i < rows; i++) {
    int ry = y + 8 + i * rowH;
    char a[8], b[8];
    snprintf(a, sizeof(a), i == 0 ? "%d%%" : "%d", val[i][0]);
    snprintf(b, sizeof(b), i == 0 ? "%d%%" : "%d", val[i][1]);
    tft.setTextColor(TFT_WHITE, PANEL_BG);
    tft.setTextDatum(TC_DATUM);                        // each column centred: numbers line up
    tft.drawString(a, x + 30, ry, 2);
    tft.drawString(b, x + w - 30, ry, 2);
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.setTextDatum(TC_DATUM); tft.drawString(lbl[i], CX, ry, 2);
    // split bar: home share from the left, away share from the right
    int bx = x + 12, bw = w - 24, by = ry + 18;
    int tot = val[i][0] + val[i][1];
    int hw = tot > 0 ? (bw * val[i][0] + tot / 2) / tot : bw / 2;
    uint16_t hc = arsHome ? ARS_RED : TFT_LIGHTGREY, ac = arsHome ? TFT_LIGHTGREY : ARS_RED;
    tft.fillRect(bx, by, bw, 4, PANEL_BG);
    if (hw > 1)      tft.fillRect(bx, by, hw - 1, 4, hc);
    if (bw - hw > 1) tft.fillRect(bx + hw + 1, by, bw - hw - 1, 4, ac);
  }
  tft.setTextDatum(MC_DATUM);
}

void drawLive() {
  drawPitch();
  drawScoreboard(true);
  drawLiveStats();
}

void ledOff() { digitalWrite(LED_R, HIGH); digitalWrite(LED_G, HIGH); digitalWrite(LED_B, HIGH); }

void goalCelebration(unsigned long ms) {
  unsigned long start = millis();
  bool flip = false;
  const uint16_t confetti[] = { ARS_RED, TFT_WHITE, GOLD, 0x001F, TFT_WHITE, ARS_RED };
  analogWrite(BL_PIN, BRIGHT_DAY);                // full brightness for the goal
  tft.fillScreen(ARS_RED);
  while (millis() - start < ms) {
    flip = !flip;
    digitalWrite(LED_R, flip ? LOW : HIGH);       // board LED flashes red
    uint16_t bg = flip ? ARS_RED : TFT_WHITE;
    uint16_t fg = flip ? TFT_WHITE : ARS_RED;
    tft.fillRect(0, CY - 80, SCR_W, 160, bg);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(fg, bg);
    tft.setTextSize(2);
    tft.drawString("GOAL!", CX, CY - 36, 4);
    tft.setTextSize(1);
    char sc[24];
    snprintf(sc, sizeof(sc), "%s %d - %d %s", homeTla(), live.hg, live.ag, awayTla());
    tft.drawString(sc, CX, CY + 22, 4);
    if (live.arsScorer[0]) tft.drawString(live.arsScorer, CX, CY + 54, 4);
    for (int i = 0; i < 40; i++) {
      int x = random(0, SCR_W);
      int y = random(0, 2) ? random(0, CY - 82) : random(CY + 82, SCR_H);
      tft.fillRect(x, y, random(3, 7), random(3, 7), confetti[random(0, 6)]);
    }
    delay(250);
  }
  ledOff();
  analogWrite(BL_PIN, currentBrightness < 0 ? BRIGHT_DAY : currentBrightness);
}

void opponentGoal() {                              // short and quiet
  tft.fillScreen(PANEL_BG);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  char t[24]; snprintf(t, sizeof(t), "%s goal", nextMatch.home ? awayTla() : homeTla());
  tft.drawString(t, CX, CY - 16, 4);
  char sc[24]; snprintf(sc, sizeof(sc), "%s %d - %d %s", homeTla(), live.hg, live.ag, awayTla());
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(sc, CX, CY + 20, 4);
  delay(4000);
}

// big celebration at the final whistle when Arsenal win
void winCelebration(unsigned long ms) {
  unsigned long start = millis();
  int step = 0;
  const uint16_t confetti[] = { ARS_RED, TFT_WHITE, GOLD, 0x001F, TFT_WHITE, ARS_RED };
  analogWrite(BL_PIN, BRIGHT_DAY);
  tft.fillScreen(ARS_RED);
  char sc[24];
  snprintf(sc, sizeof(sc), "%s %d - %d %s", homeTla(), live.hg, live.ag, awayTla());
  while (millis() - start < ms) {
    step++;
    bool flip = step % 2;
    // board LED: red / white (all colours on) alternating
    digitalWrite(LED_R, LOW);
    digitalWrite(LED_G, flip ? HIGH : LOW);
    digitalWrite(LED_B, flip ? HIGH : LOW);
    uint16_t bg = flip ? ARS_RED : TFT_WHITE;
    uint16_t fg = flip ? TFT_WHITE : ARS_RED;
    tft.fillRect(0, CY - 90, SCR_W, 180, bg);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(flip ? GOLD : ARS_RED, bg);
    tft.drawString("FULL TIME", CX, CY - 70, 2);
    tft.setTextColor(fg, bg);
    tft.setTextSize(2);
    tft.drawString("WE WON!", CX, CY - 32, 4);
    tft.setTextSize(1);
    tft.drawString(sc, CX, CY + 22, 4);
    tft.setTextColor(flip ? GOLD : ARS_RED, bg);
    tft.drawString("COME ON YOU GUNNERS!", CX, CY + 60, 2);
    // fireworks of confetti above and below
    for (int i = 0; i < 50; i++) {
      int x = random(0, SCR_W);
      int y = random(0, 2) ? random(0, CY - 92) : random(CY + 92, SCR_H);
      tft.fillRect(x, y, random(3, 8), random(3, 8), confetti[random(0, 6)]);
    }
    delay(300);
  }
  ledOff();
}

void drawFullTime() {
  drawPitch();
  drawScoreboard(false);
  int a = arsGoals(), o = oppGoals();
  uint16_t edge = a > o ? TFT_GREEN : (a == o ? 0xFD20 : TFT_LIGHTGREY);   // green / amber / grey
  const char* msg = a > o ? "ARSENAL WIN!" : (a == o ? "DRAW" : "FULL TIME");
  tft.fillRoundRect(24, CY - 30, SCR_W - 48, 60, 10, PANEL_BG);
  tft.drawRoundRect(24, CY - 30, SCR_W - 48, 60, 10, edge);
  tft.drawRoundRect(25, CY - 29, SCR_W - 50, 58, 9, edge);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(a > o ? GOLD : TFT_WHITE, PANEL_BG);
  tft.drawString(msg, CX, CY, 4);
}

// ---------- after-match cards --------------------------------
void ordinal(int n, char* out, size_t len) {
  const char* suf = "th";
  if (n % 100 < 11 || n % 100 > 13) {
    if (n % 10 == 1) suf = "st"; else if (n % 10 == 2) suf = "nd"; else if (n % 10 == 3) suf = "rd";
  }
  snprintf(out, len, "%d%s", n, suf);
}

void drawFtSummary() {
  drawCardFrame("MATCH SUMMARY");
  const int y = CARD_Y;
  // score in fixed columns so the dash sits exactly in the middle:
  //        TOT  1  -  2  ARS
  char g[4];
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.setTextDatum(MR_DATUM); tft.drawString(homeTla(), CX - 34, y + 70, 4);
  snprintf(g, sizeof(g), "%d", live.hg); tft.drawString(g, CX - 10, y + 70, 4);
  tft.setTextDatum(MC_DATUM); tft.drawString("-", CX, y + 70, 4);
  tft.setTextDatum(ML_DATUM);
  snprintf(g, sizeof(g), "%d", live.ag); tft.drawString(g, CX + 10, y + 70, 4);
  tft.drawString(awayTla(), CX + 34, y + 70, 4);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("FULL TIME", CX, y + 96, 2);           // centred under the dash
  if (live.htH >= 0) {
    tft.drawString("HALF TIME", CX, y + 118, 2);
    tft.setTextColor(TFT_WHITE, PANEL_BG);
    tft.setTextDatum(MR_DATUM); snprintf(g, sizeof(g), "%d", live.htH); tft.drawString(g, CX - 8, y + 136, 2);
    tft.setTextDatum(MC_DATUM); tft.drawString("-", CX, y + 136, 2);
    tft.setTextDatum(ML_DATUM); snprintf(g, sizeof(g), "%d", live.htA); tft.drawString(g, CX + 8, y + 136, 2);
    tft.setTextDatum(MC_DATUM);
  }
  int a = arsGoals(), o = oppGoals();
  tft.setTextColor(a > o ? TFT_GREEN : (a == o ? 0xFD20 : TFT_LIGHTGREY), PANEL_BG);
  tft.drawString(a > o ? "WIN" : (a == o ? "DRAW" : "DEFEAT"), CX, y + 162, 4);
  tft.drawFastHLine(CARD_X + 30, y + 182, CARD_W - 60, ARS_RED);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString(live.venue[0] ? live.venue : (nextMatch.home ? "Emirates Stadium" : "Away"), CX, y + 202, 2);
  if (live.referee[0]) {
    char rf[44]; snprintf(rf, sizeof(rf), "Referee: %s", live.referee);
    tft.drawString(rf, CX, y + 224, 2);
  }
}

void drawFtLeague() {
  drawCardFrame("LEAGUE IMPACT");
  const int y = CARD_Y;
  tft.setTextDatum(MC_DATUM);
  if (arsPos < 1) {
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString("Table not updated yet", CX, CY, 2);
    return;
  }
  char o[8]; ordinal(arsPos, o, sizeof(o));
  tft.setTextColor(GOLD, PANEL_BG);
  tft.setTextSize(2);
  tft.drawString(o, CX, y + 84, 4);
  tft.setTextSize(1);
  char pts[16]; snprintf(pts, sizeof(pts), "%d pts", arsPts);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(pts, CX, y + 128, 4);

  // position change since kick-off
  if (prePos > 0) {
    char was[8]; ordinal(prePos, was, sizeof(was));
    char ln[28];
    if (arsPos < prePos)      { snprintf(ln, sizeof(ln), "UP from %s", was);   tft.setTextColor(TFT_GREEN, PANEL_BG); }
    else if (arsPos > prePos) { snprintf(ln, sizeof(ln), "DOWN from %s", was); tft.setTextColor(ARS_RED, PANEL_BG); }
    else                      { snprintf(ln, sizeof(ln), "Stays %s", was);     tft.setTextColor(TFT_LIGHTGREY, PANEL_BG); }
    tft.drawString(ln, CX, y + 168, 4);
  }
  // gap to 2nd (if top) or to the leader
  char gap[32];
  if (arsPos == 1) snprintf(gap, sizeof(gap), "%d pts clear of %s", arsPts - secondPts, secondTla);
  else             snprintf(gap, sizeof(gap), "%d pts behind %s", firstPts - arsPts, firstTla);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(gap, CX, y + 206, 2);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("Premier League", CX, y + 230, 1);
}

void drawFtH2H() {
  drawCardFrame("HEAD TO HEAD");
  const int y = CARD_Y;
  tft.setTextDatum(MC_DATUM);
  if (!h2h.known) {
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString("No data", CX, CY, 2);
    return;
  }
  char t[32]; snprintf(t, sizeof(t), "Last %d meetings", h2h.n);
  tft.setTextColor(TFT_WHITE, PANEL_BG);
  tft.drawString(t, CX, y + 62, 2);
  snprintf(t, sizeof(t), "ARS vs %s", nextMatch.home ? awayTla() : homeTla());
  tft.drawString(t, CX, y + 84, 4);

  const int cols[3] = { CARD_X + 38, CX, CARD_X + CARD_W - 38 };
  const int vals[3] = { h2h.w, h2h.d, h2h.l };
  const char* lbl[3] = { "WON", "DRAWN", "LOST" };
  const uint16_t col[3] = { TFT_GREEN, 0xFD20, ARS_RED };
  for (int i = 0; i < 3; i++) {
    char v[6]; snprintf(v, sizeof(v), "%d", vals[i]);
    tft.setTextColor(col[i], PANEL_BG);
    tft.setTextSize(2);
    tft.drawString(v, cols[i], y + 140, 4);
    tft.setTextSize(1);
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString(lbl[i], cols[i], y + 178, 2);
  }
  snprintf(t, sizeof(t), "%d goals in these games", h2h.goals);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString(t, CX, y + 220, 2);
}

// after a draw or a loss: a short message + the next match
void drawFtMessage() {
  drawPitch();
  int a = arsGoals(), o = oppGoals();
  const int x = 10, y = 70, w = SCR_W - 20, h = 180;
  tft.fillRoundRect(x, y, w, h, 12, PANEL_BG);
  tft.drawRoundRect(x, y, w, h, 12, a == o ? 0xFD20 : ARS_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(GOLD, PANEL_BG);
  if (a < o) {
    tft.drawString("WE GO", CX, y + 34, 4);
    tft.drawString("AGAIN", CX, y + 62, 4);
  } else if (nextMatch.home) {
    tft.drawString("SHARE THE", CX, y + 34, 4);
    tft.drawString("POINTS", CX, y + 62, 4);
  } else {
    tft.drawString("A POINT ON", CX, y + 34, 4);
    tft.drawString("THE ROAD", CX, y + 62, 4);
  }
  tft.drawFastHLine(x + 30, y + 88, w - 60, ARS_RED);
  if (upcoming.valid) {
    char l1[40], l2[32];
    snprintf(l1, sizeof(l1), "Next: vs %s (%s)", upcoming.opponent, upcoming.home ? "H" : "A");
    struct tm lt; localtime_r(&upcoming.kickoff, &lt);
    strftime(l2, sizeof(l2), "%a %e %b  %H:%M", &lt);
    tft.setTextColor(TFT_WHITE, PANEL_BG);
    tft.drawString(l1, CX, y + 116, 2);
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString(l2, CX, y + 142, 2);
  } else {
    tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
    tft.drawString("COME ON YOU GUNNERS", CX, y + 128, 2);
  }
}

// is this full-time card worth showing?
bool ftViewOn(int v) {
  if (v == FT_MESSAGE) return arsGoals() <= oppGoals();   // draw or loss only
  if (v == FT_NEXT)    return upcoming.valid;                               // win, draw or loss
  if (v == FT_UPCOMING) return SHOW_UPCOMING && upcomingCount > 0;          // other games (live scores)
  if (v == FT_TABLE)   return SHOW_TABLE && tableCount > 0;
  if (v == FT_SCORERS) return SHOW_SCORERS && scorerCount > 0;
  if (v == FT_LEAGUE) return strcmp(nextMatch.compCode, "PL") == 0;
  if (v == FT_H2H)    return h2h.known;
  return true;
}

void drawFtView(int v) {
  switch (v) {
    case FT_RESULT:  drawFullTime();  break;
    case FT_MESSAGE: drawFtMessage(); break;
    case FT_SUMMARY: drawFtSummary(); break;
    case FT_LEAGUE:  drawFtLeague();  break;
    case FT_H2H:     drawFtH2H();     break;
    case FT_NEXT:    cardFix = &upcoming; drawNextCard(); cardFix = nullptr; break;
    case FT_UPCOMING: drawUpcomingCard(); break;
    case FT_TABLE:   drawTableCard();   break;
    case FT_SCORERS: drawScorersCard(); break;
  }
}

void bootMessage(const char* msg) {
  tft.fillScreen(ARS_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_WHITE, ARS_RED);
  tft.drawString("EMIRATES", CX, CY - 40, 4);
  tft.drawString("STADIUM", CX, CY - 12, 4);
  tft.drawString(msg, CX, CY + 30, 2);
}

// ============================================================
//  TIME
// ============================================================
// UTC "2026-12-06T15:00:00Z" -> epoch, without touching the TZ
time_t parseUtc(const char* s) {
  int Y, Mo, D, h, mi, se = 0;
  if (sscanf(s, "%d-%d-%dT%d:%d:%d", &Y, &Mo, &D, &h, &mi, &se) < 5) return 0;
  // days from civil (Howard Hinnant)
  Y -= Mo <= 2;
  long era = (Y >= 0 ? Y : Y - 399) / 400;
  unsigned yoe = (unsigned)(Y - era * 400);
  unsigned doy = (153 * (Mo + (Mo > 2 ? -3 : 9)) + 2) / 5 + D - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097 + (long)doe - 719468;
  return (time_t)(days * 86400L + h * 3600L + mi * 60L + se);
}

bool timeIsSet() { return time(nullptr) > 1700000000; }

// ============================================================
//  NETWORK
// ============================================================
bool connectWiFi(unsigned long timeoutMs) {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) delay(250);
  Serial.printf("WiFi %s\n", WiFi.status() == WL_CONNECTED ? "connected" : "FAILED");
  return WiFi.status() == WL_CONNECTED;
}

bool fetchNextMatch() {
  if (!connectWiFi(10000) || !timeIsSet()) return false;

  time_t now = time(nullptr);
  time_t later = now + 60L * 86400;            // look 60 days ahead
  struct tm a, b;
  time_t since = now - 86400;                  // from yesterday: catch a match that just ended
  gmtime_r(&since, &a); gmtime_r(&later, &b);
  char from[12], to[12];
  strftime(from, sizeof(from), "%Y-%m-%d", &a);
  strftime(to, sizeof(to), "%Y-%m-%d", &b);

  char url[160];
  snprintf(url, sizeof(url),
           "https://api.football-data.org/v4/teams/%d/matches?dateFrom=%s&dateTo=%s",
           TEAM_ID, from, to);

  WiFiClientSecure client;
  client.setInsecure();                          // no certificate check (hobby use)
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  http.addHeader("X-Auth-Token", API_TOKEN);
  int code = http.GET();
  Serial.printf("GET %s -> %d\n", url, code);
  if (code != 200) { http.end(); return false; }
  String body = http.getString();
  http.end();

  // keep only the fields we use
  JsonDocument filter;
  JsonObject fm = filter["matches"][0].to<JsonObject>();
  fm["id"] = true;
  fm["utcDate"] = true;
  fm["status"] = true;
  fm["competition"]["name"] = true;
  fm["competition"]["code"] = true;
  fm["homeTeam"]["id"] = true;
  fm["homeTeam"]["shortName"] = true;
  fm["homeTeam"]["tla"] = true;
  fm["awayTeam"]["id"] = true;
  fm["awayTeam"]["shortName"] = true;
  fm["awayTeam"]["tla"] = true;
  fm["score"]["fullTime"]["home"] = true;
  fm["score"]["fullTime"]["away"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }

  Fixture best; time_t bestT = 0;
  Fixture jp; int jpH = 0, jpA = 0;
  for (JsonObject mt : doc["matches"].as<JsonArray>()) {
    const char* st = mt["status"] | "";
    if (strcmp(st, "FINISHED") == 0) {             // played in the last 5 hours?
      time_t ko = parseUtc(mt["utcDate"] | "");
      if (ko > 0 && now - ko < 5L * 3600 && ko > jp.kickoff) {
        jp = Fixture(); jp.valid = true; jp.kickoff = ko; jp.id = mt["id"] | 0L;
        jp.home = (mt["homeTeam"]["id"] | 0) == TEAM_ID;
        JsonObject opp = jp.home ? mt["awayTeam"].as<JsonObject>() : mt["homeTeam"].as<JsonObject>();
        String name = String((const char*)(opp["shortName"] | "TBC")); name.toUpperCase();
        strlcpy(jp.opponent, name.c_str(), sizeof(jp.opponent));
        strlcpy(jp.tla, opp["tla"] | "", sizeof(jp.tla));
        strlcpy(jp.comp, mt["competition"]["name"] | "", sizeof(jp.comp));
        strlcpy(jp.compCode, mt["competition"]["code"] | "", sizeof(jp.compCode));
        strlcpy(jp.status, st, sizeof(jp.status));
        jpH = mt["score"]["fullTime"]["home"] | 0; jpA = mt["score"]["fullTime"]["away"] | 0;
      }
      continue;
    }
    if (strcmp(st, "POSTPONED") == 0 ||
        strcmp(st, "CANCELLED") == 0 || strcmp(st, "AWARDED") == 0) continue;
    time_t ko = parseUtc(mt["utcDate"] | "");
    if (ko == 0) continue;
    if (bestT == 0 || ko < bestT) {
      bestT = ko;
      best.valid = true;
      best.kickoff = ko;
      best.id = mt["id"] | 0L;
      best.home = (mt["homeTeam"]["id"] | 0) == TEAM_ID;
      JsonObject opp = best.home ? mt["awayTeam"].as<JsonObject>()
                                 : mt["homeTeam"].as<JsonObject>();
      String name = String((const char*)(opp["shortName"] | "TBC"));
      name.toUpperCase();
      strlcpy(best.opponent, name.c_str(), sizeof(best.opponent));
      strlcpy(best.tla, opp["tla"] | "", sizeof(best.tla));
      strlcpy(best.comp, mt["competition"]["name"] | "", sizeof(best.comp));
      strlcpy(best.compCode, mt["competition"]["code"] | "", sizeof(best.compCode));
      strlcpy(best.status, st, sizeof(best.status));
    }
  }

  nextMatch = best;          // valid=false means nothing in the next 60 days
  justPlayed = jp; jpHome = jpH; jpAway = jpA;
  saveFixture();
  if (best.valid)
    Serial.printf("Next: vs %s (%s) %s, ko=%ld\n", best.opponent, best.home ? "H" : "A",
                  best.comp, (long)best.kickoff);
  else
    Serial.println("No upcoming match found");
  return true;
}

// generic GET -> filtered JSON
bool getJson(const char* url, JsonDocument& filter, JsonDocument& doc) {
  if (!connectWiFi(10000)) return false;
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  http.addHeader("X-Auth-Token", API_TOKEN);
  int code = http.GET();
  Serial.printf("GET %s -> %d\n", url, code);
  if (code != 200) { http.end(); return false; }
  String body = http.getString();
  http.end();
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (err) { Serial.printf("JSON error: %s\n", err.c_str()); return false; }
  return true;
}

bool fetchTable() {
  JsonDocument filter;
  JsonObject row = filter["standings"][0]["table"][0].to<JsonObject>();
  filter["standings"][0]["type"] = true;
  row["position"] = true;
  row["team"]["id"] = true;
  row["team"]["shortName"] = true;
  row["team"]["tla"] = true;
  row["playedGames"] = true;
  row["goalDifference"] = true;
  row["points"] = true;
  JsonDocument doc;
  if (!getJson("https://api.football-data.org/v4/competitions/PL/standings", filter, doc)) return false;

  // use the "TOTAL" table
  JsonArray rows;
  for (JsonObject st : doc["standings"].as<JsonArray>())
    if (strcmp(st["type"] | "", "TOTAL") == 0) { rows = st["table"]; break; }
  if (rows.isNull()) return false;

  int n = 0;
  for (JsonObject r : rows) {
    int pos = r["position"] | 0;
    int id  = r["team"]["id"] | 0;
    if (id == TEAM_ID) { arsPos = pos; arsPts = r["points"] | 0; }
    if (pos == 1) { strlcpy(firstTla,  r["team"]["tla"] | "", sizeof(firstTla));  firstPts  = r["points"] | 0; }
    if (pos == 2) { strlcpy(secondTla, r["team"]["tla"] | "", sizeof(secondTla)); secondPts = r["points"] | 0; }
    if (n >= 10) continue;                     // keep scanning for Arsenal
    table[n].pos    = r["position"] | (n + 1);
    strlcpy(table[n].team, r["team"]["shortName"] | "?", sizeof(table[n].team));
    table[n].played = r["playedGames"] | 0;
    table[n].gd     = r["goalDifference"] | 0;
    table[n].pts    = r["points"] | 0;
    table[n].ars    = (r["team"]["id"] | 0) == TEAM_ID;
    n++;
  }
  tableCount = n;
  Serial.printf("Table: %d rows\n", n);
  return n > 0;
}

bool fetchScorers() {
  JsonDocument filter;
  JsonObject sc = filter["scorers"][0].to<JsonObject>();
  sc["player"]["name"] = true;
  sc["team"]["id"] = true;
  sc["team"]["tla"] = true;
  sc["goals"] = true;
  JsonDocument doc;
  if (!getJson("https://api.football-data.org/v4/competitions/PL/scorers?limit=10", filter, doc)) return false;

  int n = 0;
  for (JsonObject r : doc["scorers"].as<JsonArray>()) {
    if (n >= 10) break;
    // show the surname (last word) so it fits: "Bukayo Saka" -> "Saka"
    String full = String((const char*)(r["player"]["name"] | "?"));
    int sp = full.lastIndexOf(' ');
    String shown = (sp > 0 && full.length() > 15) ? full.substring(sp + 1) : full;
    strlcpy(scorers[n].name, shown.c_str(), sizeof(scorers[n].name));
    strlcpy(scorers[n].tla, r["team"]["tla"] | "", sizeof(scorers[n].tla));
    scorers[n].goals = r["goals"] | 0;
    scorers[n].ars   = (r["team"]["id"] | 0) == TEAM_ID;
    n++;
  }
  scorerCount = n;
  Serial.printf("Scorers: %d rows\n", n);
  return n > 0;
}

bool fetchUpcoming() {
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  time_t until = now + (time_t)(UPCOMING_DAYS + 1) * 86400;   // dateTo is exclusive
  struct tm a, b; gmtime_r(&now, &a); gmtime_r(&until, &b);
  char f[12], t[12];
  strftime(f, sizeof(f), "%Y-%m-%d", &a);
  strftime(t, sizeof(t), "%Y-%m-%d", &b);
  char url[170];
  snprintf(url, sizeof(url),
    "https://api.football-data.org/v4/competitions/PL/matches?dateFrom=%s&dateTo=%s", f, t);
  JsonDocument filter;
  JsonObject fm = filter["matches"][0].to<JsonObject>();
  fm["utcDate"] = true; fm["status"] = true; fm["minute"] = true;
  fm["score"]["fullTime"]["home"] = true; fm["score"]["fullTime"]["away"] = true;
  fm["homeTeam"]["id"] = true;  fm["homeTeam"]["tla"] = true;
  fm["awayTeam"]["id"] = true;  fm["awayTeam"]["tla"] = true;
  JsonDocument doc;
  if (!getJson(url, filter, doc)) return false;

  FixRow all[40]; int n = 0;
  for (JsonObject mt : doc["matches"].as<JsonArray>()) {
    const char* st = mt["status"] | "";
    bool live = !strcmp(st, "IN_PLAY") || !strcmp(st, "PAUSED");
    if (!live && strcmp(st, "TIMED") && strcmp(st, "SCHEDULED")) continue;   // skip finished / postponed
    if (n >= 40) break;
    FixRow& r = all[n];
    r.ko = parseUtc(mt["utcDate"] | "");
    if (!live && r.ko + 2 * 3600 < now) continue;
    strlcpy(r.home, mt["homeTeam"]["tla"] | "?", sizeof(r.home));
    strlcpy(r.away, mt["awayTeam"]["tla"] | "?", sizeof(r.away));
    r.live = live;
    r.hg = mt["score"]["fullTime"]["home"] | 0;
    r.ag = mt["score"]["fullTime"]["away"] | 0;
    r.minute = mt["minute"].is<int>() ? mt["minute"].as<int>() : -1;
    if (!strcmp(st, "PAUSED")) r.minute = -2;      // half time
    r.ars = (mt["homeTeam"]["id"] | 0) == TEAM_ID || (mt["awayTeam"]["id"] | 0) == TEAM_ID;
    n++;
  }
  for (int i = 1; i < n; i++) {                 // soonest first
    FixRow k = all[i]; int j = i - 1;
    while (j >= 0 && all[j].ko > k.ko) { all[j + 1] = all[j]; j--; }
    all[j + 1] = k;
  }
  upcomingCount = n < 10 ? n : 10;
  for (int i = 0; i < upcomingCount; i++) upcomingRows[i] = all[i];
  Serial.printf("Upcoming: %d games\n", n);
  return true;
}

bool fetchResults() {
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  time_t from = now - (time_t)RESULTS_DAYS * 86400;
  time_t until = now + 86400;      // "dateTo" must be tomorrow, or today's games are left out
  struct tm a, b; gmtime_r(&from, &a); gmtime_r(&until, &b);
  char f[12], t[12];
  strftime(f, sizeof(f), "%Y-%m-%d", &a);
  strftime(t, sizeof(t), "%Y-%m-%d", &b);
  char url[170];
  snprintf(url, sizeof(url),
    "https://api.football-data.org/v4/competitions/PL/matches?status=FINISHED&dateFrom=%s&dateTo=%s", f, t);

  JsonDocument filter;
  JsonObject fm = filter["matches"][0].to<JsonObject>();
  fm["utcDate"] = true;
  fm["homeTeam"]["id"] = true;  fm["homeTeam"]["tla"] = true;
  fm["awayTeam"]["id"] = true;  fm["awayTeam"]["tla"] = true;
  fm["score"]["fullTime"]["home"] = true;
  fm["score"]["fullTime"]["away"] = true;
  JsonDocument doc;
  if (!getJson(url, filter, doc)) return false;

  // collect, then keep the 10 newest
  ResultRow all[40]; int n = 0;
  for (JsonObject mt : doc["matches"].as<JsonArray>()) {
    if (n >= 40) break;
    ResultRow& r = all[n];
    r.ko = parseUtc(mt["utcDate"] | "");
    strlcpy(r.home, mt["homeTeam"]["tla"] | "?", sizeof(r.home));
    strlcpy(r.away, mt["awayTeam"]["tla"] | "?", sizeof(r.away));
    r.hg = mt["score"]["fullTime"]["home"] | 0;
    r.ag = mt["score"]["fullTime"]["away"] | 0;
    r.ars = (mt["homeTeam"]["id"] | 0) == TEAM_ID || (mt["awayTeam"]["id"] | 0) == TEAM_ID;
    n++;
  }
  // sort newest first (simple insertion sort)
  for (int i = 1; i < n; i++) {
    ResultRow k = all[i]; int j = i - 1;
    while (j >= 0 && all[j].ko < k.ko) { all[j + 1] = all[j]; j--; }
    all[j + 1] = k;
  }
  resultCount = n < 10 ? n : 10;
  for (int i = 0; i < resultCount; i++) results[i] = all[i];
  Serial.printf("Results: %d games\n", n);
  return true;
}

// ---------- live data --------------------------------------
// ---------- ESPN live score (fast, no key needed) ------------
// unofficial public feed; if it fails we fall back to football-data.org
// reads a slow HTTPS download in blocks and waits for late data
// (without it the JSON reader gives up with "IncompleteInput")
class PatientStream : public Stream {
  WiFiClientSecure& c; uint8_t buf[512]; int len = 0, pos = 0;
  bool fill() {
    unsigned long t0 = millis();
    while (millis() - t0 < 10000) {
      int a = c.available();
      if (a > 0) { len = c.read(buf, a < (int)sizeof(buf) ? a : sizeof(buf)); pos = 0; if (len > 0) return true; }
      else if (!c.connected()) return false;
      delay(2);
    }
    return false;
  }
public:
  PatientStream(WiFiClientSecure& cl) : c(cl) {}
  int available() override { return (len - pos) + c.available(); }
  int read() override { if (pos >= len && !fill()) return -1; return buf[pos++]; }
  int peek() override { if (pos >= len && !fill()) return -1; return buf[pos]; }
  size_t readBytes(char* out, size_t n) {
    size_t k = 0; while (k < n) { int ch = read(); if (ch < 0) break; out[k++] = (char)ch; } return k;
  }
  size_t write(uint8_t) override { return 0; }
};

bool espnEverOk = false;          // ESPN has given us a score during this match

// "Magalhães" -> "MAGALHAES": the screen fonts only have plain A-Z
String plainUpper(const String& in) {
  static const char* L1 = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsAAAAAAACEEEEIIIIDNOOOOO/OUUUUYTY";
  String out;
  for (unsigned i = 0; i < in.length(); i++) {
    uint8_t c = in[i];
    if (c < 0x80) { out += (char)toupper(c); continue; }
    if (c == 0xC3 && i + 1 < in.length()) {          // Latin-1 letters (é, ã, ø ...)
      uint8_t d = in[++i];
      if (d >= 0x80 && d <= 0xBF) out += L1[d - 0x80];
      continue;
    }
    while (i + 1 < in.length() && ((uint8_t)in[i + 1] & 0xC0) == 0x80) i++;   // skip other symbols
  }
  return out;
}

bool pollLiveESPN() {
#if USE_ESPN_LIVE
  if (!connectWiFi(10000) || !timeIsSet()) return false;
  struct tm k; gmtime_r(&nextMatch.kickoff, &k);
  char d[10]; strftime(d, sizeof(d), "%Y%m%d", &k);
  const char* lg = strcmp(nextMatch.compCode, "CL") == 0 ? "uefa.champions" : "eng.1";
  char url[140];
  snprintf(url, sizeof(url), "https://site.api.espn.com/apis/site/v2/sports/soccer/%s/scoreboard?dates=%s", lg, d);

  WiFiClientSecure client; client.setInsecure();
  HTTPClient http; http.useHTTP10(true); http.setTimeout(15000);
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  Serial.printf("ESPN %s -> %d\n", url, code);
  if (code != 200) { http.end(); return false; }

  JsonDocument filter;
  JsonObject ev = filter["events"][0].to<JsonObject>();
  ev["status"]["displayClock"] = true;
  ev["status"]["type"]["state"] = true;
  ev["status"]["type"]["name"] = true;
  JsonObject cp = ev["competitions"][0].to<JsonObject>();
  JsonObject ct = cp["competitors"][0].to<JsonObject>();
  ct["homeAway"] = true; ct["score"] = true;
  ct["team"]["abbreviation"] = true; ct["team"]["id"] = true;
  ct["statistics"][0]["name"] = true; ct["statistics"][0]["displayValue"] = true;
  JsonObject dt = cp["details"][0].to<JsonObject>();
  dt["scoringPlay"] = true; dt["team"]["id"] = true;
  dt["clock"]["value"] = true;
  dt["athletesInvolved"][0]["displayName"] = true;

  JsonDocument doc;
  PatientStream ps(client);
  DeserializationError err = deserializeJson(doc, ps, DeserializationOption::Filter(filter),
                                             DeserializationOption::NestingLimit(30));   // ESPN JSON is deeply nested
  http.end();
  if (err) { Serial.printf("ESPN JSON error: %s\n", err.c_str()); return false; }

  for (JsonObject e : doc["events"].as<JsonArray>()) {
    JsonObject comp = e["competitions"][0];
    bool isOurs = false; int hs = 0, as = 0; String arsId = "";
    Live liveStats = live; liveStats.statsOk = false;   // stats of this event, kept only if it is ours
    for (JsonObject t : comp["competitors"].as<JsonArray>()) {
      int sc = t["score"].is<const char*>() ? atoi(t["score"].as<const char*>()) : (t["score"] | 0);
      int side = strcmp(t["homeAway"] | "", "home") == 0 ? 0 : 1;
      if (side == 0) hs = sc; else as = sc;
      for (JsonObject st : t["statistics"].as<JsonArray>()) {          // live team stats
        const char* n = st["name"] | "";
        float v = atof(st["displayValue"] | "0");
        if      (!strcmp(n, "possessionPct")) { liveStats.poss[side] = (int)(v + 0.5); liveStats.statsOk = true; }
        else if (!strcmp(n, "totalShots"))    liveStats.shots[side] = (int)v;
        else if (!strcmp(n, "shotsOnTarget")) liveStats.onTarget[side] = (int)v;
        else if (!strcmp(n, "wonCorners"))    liveStats.corners[side] = (int)v;
        else if (!strcmp(n, "foulsCommitted")) liveStats.fouls[side] = (int)v;
      }
      if (strcmp(t["team"]["abbreviation"] | "", "ARS") == 0) {
        isOurs = true;
        arsId = t["team"]["id"].is<const char*>() ? String(t["team"]["id"].as<const char*>()) : String((long)(t["team"]["id"] | 0));
      }
    }
    if (!isOurs) continue;
    if (liveStats.statsOk) {
      live.statsOk = true;
      memcpy(live.poss, liveStats.poss, sizeof(live.poss));
      memcpy(live.shots, liveStats.shots, sizeof(live.shots));
      memcpy(live.onTarget, liveStats.onTarget, sizeof(live.onTarget));
      memcpy(live.corners, liveStats.corners, sizeof(live.corners));
      memcpy(live.fouls, liveStats.fouls, sizeof(live.fouls));
    }

    const char* state = e["status"]["type"]["state"] | "";
    const char* name  = e["status"]["type"]["name"] | "";
    if      (!strcmp(state, "pre"))  strlcpy(live.status, "TIMED", sizeof(live.status));
    else if (!strcmp(state, "post")) strlcpy(live.status, "FINISHED", sizeof(live.status));
    else if (strstr(name, "HALFTIME")) strlcpy(live.status, "PAUSED", sizeof(live.status));
    else                             strlcpy(live.status, "IN_PLAY", sizeof(live.status));
    live.hg = hs; live.ag = as;
    strlcpy(live.clockText, e["status"]["displayClock"] | "", sizeof(live.clockText));
    live.minute = atoi(live.clockText);
    if (live.minute <= 0) live.minute = -1;

    // latest Arsenal goal scorer
    double best = -1;
    for (JsonObject g : comp["details"].as<JsonArray>()) {
      if (!(g["scoringPlay"] | false)) continue;
      String tid = g["team"]["id"].is<const char*>() ? String(g["team"]["id"].as<const char*>()) : String((long)(g["team"]["id"] | 0));
      double cv = g["clock"]["value"] | 0.0;
      if (tid == arsId && cv >= best) {
        best = cv;
        String nm = String((const char*)(g["athletesInvolved"][0]["displayName"] | ""));
        int sp = nm.lastIndexOf(' ');
        if (sp > 0) nm = nm.substring(sp + 1);
        nm = plainUpper(nm);
        strlcpy(live.arsScorer, nm.c_str(), sizeof(live.arsScorer));
      }
    }
    espnEverOk = true;
    Serial.printf("ESPN live: %s %d-%d %s\n", live.status, live.hg, live.ag, live.clockText);
    return true;
  }
  Serial.println("ESPN: Arsenal game not found");
#endif
  return false;
}

// at full time: half-time score, venue and referee from football-data,
// without letting its (late) score overwrite the ESPN one
void fdExtras() {
  Live keep = live;
  if (pollLive()) {
    keep.htH = live.htH; keep.htA = live.htA;
    strlcpy(keep.venue, live.venue, sizeof(keep.venue));
    strlcpy(keep.referee, live.referee, sizeof(keep.referee));
  }
  live = keep;
}

bool pollLive() {
  if (nextMatch.id == 0) return false;
  char url[96];
  snprintf(url, sizeof(url), "https://api.football-data.org/v4/matches/%ld", nextMatch.id);
  JsonDocument filter;
  filter["status"] = true;
  filter["minute"] = true;
  filter["score"]["fullTime"]["home"] = true;
  filter["score"]["fullTime"]["away"] = true;
  filter["score"]["halfTime"]["home"] = true;
  filter["score"]["halfTime"]["away"] = true;
  filter["venue"] = true;
  filter["referees"][0]["name"] = true;
  JsonObject g = filter["goals"][0].to<JsonObject>();
  g["minute"] = true;
  g["team"]["id"] = true;
  g["scorer"]["name"] = true;
  JsonDocument doc;
  if (!getJson(url, filter, doc)) return false;

  strlcpy(live.status, doc["status"] | "", sizeof(live.status));
  live.hg = doc["score"]["fullTime"]["home"] | 0;
  live.ag = doc["score"]["fullTime"]["away"] | 0;
  live.minute = doc["minute"].is<int>() ? doc["minute"].as<int>() : -1;
  live.htH = doc["score"]["halfTime"]["home"].is<int>() ? doc["score"]["halfTime"]["home"].as<int>() : -1;
  live.htA = doc["score"]["halfTime"]["away"].is<int>() ? doc["score"]["halfTime"]["away"].as<int>() : -1;
  strlcpy(live.venue, doc["venue"] | "", sizeof(live.venue));
  strlcpy(live.referee, doc["referees"][0]["name"] | "", sizeof(live.referee));
  // latest Arsenal scorer, if the goals list is provided
  int best = -1;
  for (JsonObject go : doc["goals"].as<JsonArray>()) {
    int m = go["minute"] | 0;
    if ((go["team"]["id"] | 0) == TEAM_ID && m >= best) {
      best = m;
      String nm = String((const char*)(go["scorer"]["name"] | ""));
      int sp = nm.lastIndexOf(' ');
      if (sp > 0) nm = nm.substring(sp + 1);       // surname
      nm = plainUpper(nm);
      strlcpy(live.arsScorer, nm.c_str(), sizeof(live.arsScorer));
    }
  }
  Serial.printf("Live: %s %d-%d min=%d\n", live.status, live.hg, live.ag, live.minute);
  return true;
}

bool fetchH2H() {
  if (nextMatch.id == 0) return false;
  char url[110];
  snprintf(url, sizeof(url), "https://api.football-data.org/v4/matches/%ld/head2head?limit=10", nextMatch.id);
  // count won / drawn / lost ourselves from the list of games
  // (the ready-made totals on the free plan don't add up)
  JsonDocument filter;
  JsonObject fm = filter["matches"][0].to<JsonObject>();
  fm["status"] = true;
  fm["homeTeam"]["id"] = true;
  fm["awayTeam"]["id"] = true;
  fm["score"]["winner"] = true;
  fm["score"]["fullTime"]["home"] = true;
  fm["score"]["fullTime"]["away"] = true;
  JsonDocument doc;
  if (!getJson(url, filter, doc)) return false;
  h2h = H2H();
  for (JsonObject mt : doc["matches"].as<JsonArray>()) {
    if (strcmp(mt["status"] | "", "FINISHED") != 0) continue;
    bool arsHome = (mt["homeTeam"]["id"] | 0) == TEAM_ID;
    const char* w = mt["score"]["winner"] | "";
    h2h.n++;
    h2h.goals += (int)(mt["score"]["fullTime"]["home"] | 0) + (int)(mt["score"]["fullTime"]["away"] | 0);
    if (!strcmp(w, "DRAW")) h2h.d++;
    else if ((!strcmp(w, "HOME_TEAM") && arsHome) || (!strcmp(w, "AWAY_TEAM") && !arsHome)) h2h.w++;
    else if (w[0]) h2h.l++;
    else h2h.n--;                                     // no result given: leave it out
  }
  h2h.known = h2h.n > 0;
  Serial.printf("H2H: %d games W%d D%d L%d, %d goals\n", h2h.n, h2h.w, h2h.d, h2h.l, h2h.goals);
  return h2h.known;
}

// simulator: made-up after-match data so every card can be seen
void simAfterMatchData() {
  live.htH = nextMatch.home ? 1 : 0;  live.htA = nextMatch.home ? 0 : 1;
  strlcpy(live.venue, "Emirates Stadium", sizeof(live.venue));
  strlcpy(live.referee, "Test Referee", sizeof(live.referee));
  strlcpy(nextMatch.compCode, "PL", sizeof(nextMatch.compCode));
  if (TEST_SIM_RESULT == 2) {                   // loss: drop to 2nd
    prePos = 1; arsPos = 2; arsPts = 34;
    strlcpy(firstTla, "MCI", sizeof(firstTla)); firstPts = 35;
  } else {
    prePos = TEST_SIM_RESULT == 0 ? 2 : 1; arsPos = 1; arsPts = TEST_SIM_RESULT == 0 ? 37 : 35;
    strlcpy(firstTla, "ARS", sizeof(firstTla)); firstPts = arsPts;
  }
  strlcpy(secondTla, "MCI", sizeof(secondTla)); secondPts = TEST_SIM_RESULT == 2 ? 34 : 31;
  h2h = H2H(); h2h.known = true; h2h.n = 10; h2h.w = 6; h2h.d = 2; h2h.l = 2; h2h.goals = 27;
}

// fake match: 2 seconds per minute, half time pause of 6 s
void simulateLive() {
  unsigned long t = (millis() - simStart) / 1000;    // seconds since sim start
  int m; const char* st;
  if (t < 90)       { m = t / 2 + 1; st = "IN_PLAY"; }           // 1'..45'
  else if (t < 96)  { m = 45;        st = "PAUSED"; }            // half time
  else if (t < 186) { m = 46 + (t - 96) / 2; st = "IN_PLAY"; }   // 46'..90'
  else              { m = 90;        st = "FINISHED"; }
  strlcpy(live.status, st, sizeof(live.status));
  live.minute = m;
  int ars = (m >= 23) + (TEST_SIM_RESULT == 0 && m >= 67);
  int opp = (m >= 51) + (TEST_SIM_RESULT == 2 && m >= 80);
  live.hg = nextMatch.home ? ars : opp;
  live.ag = nextMatch.home ? opp : ars;
  strlcpy(live.arsScorer, m >= 67 ? "SAKA" : "ODEGAARD", sizeof(live.arsScorer));
}

// show the new score; celebrate if Arsenal scored
void showLiveUpdate() {
  int a = arsGoals(), o = oppGoals();
  if (prevArs >= 0 && a > prevArs) { goalCelebration(15000); }
  else if (prevOpp >= 0 && o > prevOpp) { opponentGoal(); }
  prevArs = a; prevOpp = o;
  drawLive();
}

// countdown test: replace the kick-off time with a fake one
void applyTestKickoff() {
#if TEST_SIM_MATCH
  if (!nextMatch.valid) {
    nextMatch.valid = true; nextMatch.home = true;
    strlcpy(nextMatch.opponent, "TEST FC", sizeof(nextMatch.opponent));
    strlcpy(nextMatch.comp, "Premier League", sizeof(nextMatch.comp));
  }
  if (!nextMatch.tla[0]) strlcpy(nextMatch.tla, "OPP", sizeof(nextMatch.tla));
  return;
#endif
#if TEST_KICKOFF_IN_S > 0
  if (testKickoff == 0) testKickoff = time(nullptr) + TEST_KICKOFF_IN_S;
  if (!nextMatch.valid) {               // no real fixture? invent one
    nextMatch.valid = true;
    nextMatch.home = true;
    strlcpy(nextMatch.opponent, "TEST FC", sizeof(nextMatch.opponent));
    strlcpy(nextMatch.comp, "Premier League", sizeof(nextMatch.comp));
  }
  nextMatch.kickoff = testKickoff;
#endif
}

// fetch everything; "ok" = the next-match download worked
bool fetchAll() {
  // during a match / full time keep the current fixture on screen
  bool hold = (mode == MODE_LIVE || mode == MODE_FT);
  Fixture keep = nextMatch;
  bool ok = fetchNextMatch();
  if (hold) nextMatch = keep;
#if SHOW_TABLE
  fetchTable();
#endif
#if SHOW_SCORERS
  fetchScorers();
#endif
#if SHOW_RESULTS
  fetchResults();
#endif
#if SHOW_UPCOMING
  fetchUpcoming();
#endif
  if (timeIsSet()) applyTestKickoff();
  return ok;
}

// remember the fixture across power cuts
void saveFixture() {
  prefs.begin("stadium", false);
  prefs.putBytes("next", &nextMatch, sizeof(nextMatch));
  prefs.end();
}
void loadFixture() {
  prefs.begin("stadium", true);
  if (prefs.getBytesLength("next") == sizeof(nextMatch))
    prefs.getBytes("next", &nextMatch, sizeof(nextMatch));
  prefs.end();
}

// ============================================================
//  BRIGHTNESS
// ============================================================
void updateBrightness(const struct tm& t) {
  bool night = (t.tm_hour >= NIGHT_START_H || t.tm_hour < NIGHT_END_H);
  if (mode == MODE_LIVE || mode == MODE_FT) night = false;   // never dim during a match
  int day = BRIGHT_LEVELS[brightLevel];
  int want = night ? min(BRIGHT_NIGHT, day) : day;
  if (want != currentBrightness) {
    analogWrite(BL_PIN, want);
    currentBrightness = want;
  }
}

// ============================================================
//  SETUP / LOOP
// ============================================================
void setup() {
  Serial.begin(115200);
  pinMode(LED_R, OUTPUT); pinMode(LED_G, OUTPUT); pinMode(LED_B, OUTPUT);
  digitalWrite(LED_R, HIGH); digitalWrite(LED_G, HIGH); digitalWrite(LED_B, HIGH);

#if TOUCH_ENABLED
  pinMode(TOUCH_IRQ_PIN, INPUT);
#endif
  tft.init();
  tft.setRotation(SCREEN_ROTATION);
  tft.invertDisplay(true);
  prefs.begin("stadium", true);
  brightLevel = prefs.getInt("bright", 0);
  prefs.end();
  if (brightLevel < 0 || brightLevel > 3) brightLevel = 0;
  analogWrite(BL_PIN, BRIGHT_LEVELS[brightLevel]);
  currentBrightness = BRIGHT_LEVELS[brightLevel];

  loadFixture();
  bootMessage("Connecting to WiFi...");
  if (connectWiFi(15000)) {
    bootMessage("Setting the clock...");
    // UK time with automatic summer time
    configTzTime("GMT0BST,M3.5.0/1,M10.5.0", "pool.ntp.org", "time.google.com");
    struct tm t;
    getLocalTime(&t, 10000);
    bootMessage("Getting match data...");
    lastFetchOk = fetchAll();
  } else {
    bootMessage("No WiFi - retrying later");
    delay(1500);
  }
  lastFetch = millis();
  showView(VIEW_PITCH);
}

// ---------- touch ------------------------------------------
// short tap (released within 0.8 s) = 1, press and hold (1 s) = 2
int pollTouch() {
#if TOUCH_ENABLED
  static bool wasDown = false, longFired = false;
  static unsigned long downSince = 0;
  bool down = digitalRead(TOUCH_IRQ_PIN) == LOW;
  unsigned long now = millis();
  int ev = 0;
  if (down && !wasDown) { downSince = now; longFired = false; }
  if (down && !longFired && now - downSince >= LONG_PRESS_MS) { ev = 2; longFired = true; }
  if (!down && wasDown && !longFired) {
    unsigned long held = now - downSince;
    if (held >= 40 && held < 800) ev = 1;
  }
  wasDown = down;
  return ev;
#else
  return 0;
#endif
}
bool screenTapped() { return touchEvent == 1; }

// match day: the other cards (results, table, scorers, upcoming) now and then
bool eveAtLast = false;          // the card on screen is the last one in the list
int nextEveCard() {
  const int N = 4;
  const View order[N] = { VIEW_RESULTS, VIEW_TABLE, VIEW_SCORERS, VIEW_UPCOMING };
  const bool on[N]    = { SHOW_RESULTS, SHOW_TABLE, SHOW_SCORERS, SHOW_UPCOMING };
  for (int k = 0; k < N; k++) {
    int i = (eveCardIndex + k) % N;
    if (on[i]) {
      eveCardIndex = (i + 1) % N;
      eveAtLast = true;
      for (int j = i + 1; j < N; j++) if (on[j]) eveAtLast = false;
      return order[i];
    }
  }
  return -1;
}
void showEveMain() { eveCard = -1; eveSince = millis(); drawEveStatic(false); }
void showEveCard(int v) {
  if (v < 0) { showEveMain(); return; }
  eveCard = v; eveSince = millis(); drawView((View)v);
}

// redraw whatever should be on screen right now (after the brightness pop-up)
void redrawCurrent() {
  if (mode == MODE_EVE)       { if (eveCard < 0) drawEveStatic(false); else drawView((View)eveCard); }
  else if (mode == MODE_LIVE) { drawLive(); }
  else if (mode == MODE_FT)   { drawFtView(ftView); }
  else                        { drawView(view); }
}

// press and hold: next brightness level, show it for a moment, remember it
void cycleBrightness() {
  brightLevel = (brightLevel + 1) % 4;
  prefs.begin("stadium", false);
  prefs.putInt("bright", brightLevel);
  prefs.end();
  int lvl = BRIGHT_LEVELS[brightLevel];
  analogWrite(BL_PIN, lvl);
  currentBrightness = lvl;

  const int w = 170, h = 96, x = CX - w / 2, y = CY - h / 2;
  tft.fillRoundRect(x, y, w, h, 12, PANEL_BG);
  tft.drawRoundRect(x, y, w, h, 12, ARS_RED);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(TFT_LIGHTGREY, PANEL_BG);
  tft.drawString("BRIGHTNESS", CX, y + 18, 2);
  for (int i = 0; i < 4; i++) {                    // 4 bars, lit up to the level
    int bh = 10 + i * 8, bx = CX - 46 + i * 24, by = y + 64 - bh;
    bool on = (3 - brightLevel) >= i;
    tft.fillRoundRect(bx, by, 18, bh, 3, on ? GOLD : 0x31A6);
  }
  tft.setTextColor(GOLD, PANEL_BG);
  tft.drawString(BRIGHT_NAMES[brightLevel], CX, y + 80, 2);
  delay(1500);
  redrawCurrent();
  lastMinuteDrawn = -1;                            // re-apply night dimming next loop
}

void drawView(View v) {
  switch (v) {
    case VIEW_PITCH:   drawPitch(); drawPitchClock(); break;
    case VIEW_NEXT:    drawNextCard();    break;
    case VIEW_TABLE:   drawTableCard();   break;
    case VIEW_SCORERS: drawScorersCard(); break;
    case VIEW_RESULTS: drawResultsCard(); break;
    case VIEW_UPCOMING: drawUpcomingCard(); break;
  }
}

void showView(View v) {
  view = v;
  viewSince = millis();
  drawView(v);
}

// pick the next enabled card (next -> results -> table -> scorers -> upcoming)
bool cardAtLast = false;         // the card on screen is the last one in the list
View nextCard() {
  const int N = 5;
  const View order[N] = { VIEW_NEXT, VIEW_RESULTS, VIEW_TABLE, VIEW_SCORERS, VIEW_UPCOMING };
  const bool on[N]    = { SHOW_NEXT_MATCH, SHOW_RESULTS, SHOW_TABLE, SHOW_SCORERS, SHOW_UPCOMING };
  for (int k = 0; k < N; k++) {
    int i = (cardIndex + k) % N;
    if (on[i]) {
      cardIndex = (i + 1) % N;
      cardAtLast = true;
      for (int j = i + 1; j < N; j++) if (on[j]) cardAtLast = false;
      return order[i];
    }
  }
  return VIEW_PITCH;      // all cards switched off
}

unsigned long viewDuration(View v) {
  if (v == VIEW_PITCH) return PITCH_MS;
  if (v == VIEW_NEXT)  return CARD_MS;
  return LIST_MS;
}

void loop() {
  // touch: tap is used further down, press-and-hold changes the brightness
  touchEvent = pollTouch();
  if (touchEvent == 2) { cycleBrightness(); touchEvent = 0; }

  // refresh data in the background
  unsigned long wait = lastFetchOk ? REFRESH_MS : RETRY_MS;
  if (millis() - lastFetch > wait) {
    if (!timeIsSet() && connectWiFi(10000))
      configTzTime("GMT0BST,M3.5.0/1,M10.5.0", "pool.ntp.org", "time.google.com");
    lastFetchOk = fetchAll();
    lastFetch = millis();
    if (mode == MODE_NORMAL && view != VIEW_PITCH) drawView(view);
    if (mode == MODE_EVE) { if (eveCard < 0) drawEveStatic(false); else drawView((View)eveCard); }
  }

  // other Premier League games on right now? refresh scores every 3 minutes
#if SHOW_UPCOMING
  if (mode != MODE_LIVE && timeIsSet() && millis() - lastLeagueLive > LEAGUE_LIVE_MS) {
    time_t nowT = time(nullptr);
    bool gamesOn = false;
    for (int i = 0; i < upcomingCount; i++)
      if (upcomingRows[i].live || (upcomingRows[i].ko <= nowT && upcomingRows[i].ko > nowT - 3 * 3600)) gamesOn = true;
    if (gamesOn) {
      lastLeagueLive = millis();
      fetchUpcoming();
#if SHOW_RESULTS
      fetchResults();                     // finished games move to RECENT RESULTS
#endif
      if (mode == MODE_NORMAL && (view == VIEW_UPCOMING || view == VIEW_RESULTS)) drawView(view);
      if (mode == MODE_EVE && (eveCard == VIEW_UPCOMING || eveCard == VIEW_RESULTS)) drawView((View)eveCard);
      if (mode == MODE_FT && ftView == FT_UPCOMING) drawFtView(ftView);
    }
  }
#endif

  // which mode are we in?
  Mode want = MODE_NORMAL;
  long secs = 0;
#if !TEST_SIM_MATCH
  // restarted after the final whistle (power cut, new upload...)? show full time anyway
  if (!ftUntil && mode != MODE_LIVE && justPlayed.valid && justPlayed.id != ftShownId && timeIsSet()) {
    long ago = (long)(time(nullptr) - justPlayed.kickoff);
    long left = 5L * 3600 - ago;                     // about 2 h of match + 3 h of full time
    if (ago > 0 && left > 60) {
      nextMatch = justPlayed;
      live = Live();
      strlcpy(live.status, "FINISHED", sizeof(live.status));
      live.hg = jpHome; live.ag = jpAway;
      ftShownId = justPlayed.id;
      ftUntil = millis() + (unsigned long)left * 1000UL;
      Serial.printf("Full time after restart: %d-%d, %ld min left\n", jpHome, jpAway, left / 60);
    }
  }
#endif
  if (ftUntil && millis() < ftUntil) {
    want = MODE_FT;                                                    // full-time screen
  } else {
    if (ftUntil) {                                                     // full-time screen over
      ftUntil = 0;
#if TEST_SIM_MATCH
      simStart = millis();                                             // replay the fake match
#else
      lastFetch = 0; lastFetchOk = false;                              // fetch next fixture now
      nextMatch.valid = false;
#endif
    }
#if TEST_SIM_MATCH
    want = MODE_LIVE;
#else
    if (nextMatch.valid && timeIsSet()) {
      secs = (long)(nextMatch.kickoff - time(nullptr));
      if (secs > 0 && (isMatchDay() || secs <= COUNTDOWN_MINUTES * 60)) want = MODE_EVE;  // match-day screen
      else if (secs <= 0 && secs > -4L * 3600) want = MODE_LIVE;      // match time
    }
#endif
  }

  if (want != mode) {
    mode = want;
    if (mode == MODE_EVE)       showEveMain();
    else if (mode == MODE_LIVE) { prevArs = prevOpp = -1; lastPoll = 0;
                                  prePos = arsPos; h2h = H2H();
                                  live.htH = live.htA = -1; live.venue[0] = live.referee[0] = 0; live.clockText[0] = 0; espnEverOk = false; live.statsOk = false;
                                  strlcpy(live.status, "TIMED", sizeof(live.status));
                                  live.hg = live.ag = 0; live.minute = -1; live.arsScorer[0] = 0;
                                  drawLive(); }
    else if (mode == MODE_FT) {
#if TEST_SIM_MATCH
      simAfterMatchData();
      upcoming = Fixture(); upcoming.valid = true; upcoming.home = true;
      upcoming.kickoff = time(nullptr) + 7L * 86400;
      strlcpy(upcoming.opponent, "BOURNEMOUTH", sizeof(upcoming.opponent));
      strlcpy(upcoming.tla, "BOU", sizeof(upcoming.tla));
      strlcpy(upcoming.comp, "Premier League", sizeof(upcoming.comp));
#else
      fetchTable();                          // new league position
      fetchH2H();                            // head to head
      fdExtras();                            // half-time score, venue, referee
#if SHOW_SCORERS
      fetchScorers();                        // goals from this match
#endif
#if SHOW_UPCOMING
      fetchUpcoming();                       // other games, for the UPCOMING card
#endif
      {                                      // next fixture, keep this match on screen
        Fixture played = nextMatch;
        upcoming = Fixture();
        if (fetchNextMatch() && nextMatch.id != played.id) upcoming = nextMatch;
        nextMatch = played;
      }
      lastFtRefresh = millis();
#endif
      if (arsGoals() > oppGoals()) winCelebration(WIN_CELEBRATE_MS);
      ftView = FT_RESULT; ftViewSince = millis();
      drawFtView(ftView);
      lastWinReplay = millis();
    }
    else                        showView(VIEW_PITCH);
  }

  if (mode == MODE_LIVE) {
#if TEST_SIM_MATCH
    if (millis() - lastPoll >= 1000) {
      lastPoll = millis();
      if (simStart == 0) simStart = millis();
      char before[12]; strlcpy(before, live.status, sizeof(before));
      int bm = live.minute;
      simulateLive();
      if (live.minute != bm || strcmp(before, live.status) != 0) showLiveUpdate();
    }
#else
    if (lastPoll == 0 || millis() - lastPoll >= LIVE_POLL_MS) {
      lastPoll = millis();
      bool ok = pollLiveESPN();                          // ESPN first
      if (!ok) {                                         // football-data as backup
        int oh = live.hg, oa = live.ag;
        live.clockText[0] = 0;                           // ESPN clock is stale now: estimate instead
        ok = pollLive();
        if (ok) {                                        // its score is late: never go backwards
          live.hg = max(oh, live.hg); live.ag = max(oa, live.ag);
          live.minute = -1;
        }
      }
      if (ok) showLiveUpdate();
      else drawScoreboard(true);
    }
#endif
    // blink the red LIVE tag: on half a second, off half a second
    if (matchUnderway() && millis() - liveTagSince >= 500) drawLiveTag(!liveTagOn);
    if (strcmp(live.status, "FINISHED") == 0) {
#if TEST_SIM_MATCH
      ftUntil = millis() + 155000;              // celebration / message + one rotation
#else
      ftUntil = millis() + FT_SHOW_MS;
      ftShownId = nextMatch.id;
#endif
    }
  } else if (mode == MODE_FT) {
    // rotate: result -> summary -> league impact -> head to head
    unsigned long dur = (ftView == FT_RESULT) ? FT_RESULT_MS : FT_CARD_MS;
    if (screenTapped() || millis() - ftViewSince > dur) {     // tap = next card now
      int v = ftView;
      for (int k = 0; k < FT_COUNT; k++) { v = (v + 1) % FT_COUNT; if (ftViewOn(v)) break; }
      ftView = v; ftViewSince = millis();
      drawFtView(ftView);
    }
#if !TEST_SIM_MATCH
    // the table can take a while to update after the whistle: re-check every 10 min
    if (millis() - lastFtRefresh > 10UL * 60 * 1000) {
      lastFtRefresh = millis();
      fetchTable();
#if SHOW_SCORERS
      fetchScorers();
#endif
    }
#endif
    // after a win, replay a short celebration every 15 minutes
    if (arsGoals() > oppGoals() && millis() - lastWinReplay > WIN_REPLAY_MS) {
      winCelebration(5000);
      drawFtView(ftView);
      ftViewSince = millis();
      lastWinReplay = millis();
    }
  } else if (mode == MODE_EVE) {
    // main match screen most of the time; other cards now and then,
    // but only the main screen in the last 10 minutes
    bool cardsAllowed = secs > 600;
    if (eveCard < 0) {
      if (cardsAllowed && (screenTapped() || millis() - eveSince > PITCH_MS)) showEveCard(nextEveCard());
      else if (secs != lastSecsDrawn) { drawEveDigits(secs); lastSecsDrawn = secs; }
    } else {
      if (!cardsAllowed) showEveMain();
      else if (screenTapped()) {                     // tap: next card, after the last one back to main
        if (eveAtLast) { eveCardIndex = 0; showEveMain(); }
        else showEveCard(nextEveCard());
      }
      else if (millis() - eveSince > LIST_MS) showEveMain();
    }
  } else if (mode == MODE_NORMAL) {
    // tap: go straight to the next card (next match -> results -> table -> scorers)
    if (screenTapped()) {
      if (view != VIEW_PITCH && cardAtLast) { cardIndex = 0; showView(VIEW_PITCH); }   // after the last card: back to the clock
      else showView(nextCard());
    }
    // pitch -> card -> pitch -> next card ...
    else if (millis() - viewSince > viewDuration(view))
      showView(view == VIEW_PITCH ? nextCard() : VIEW_PITCH);
#if PITCH_CLOCK
    // keep the pitch clock up to date
    if (view == VIEW_PITCH) {
      struct tm pt;
      if (getLocalTime(&pt, 20) && pt.tm_min != lastPitchClockMin) drawPitchClock();
    }
#endif
  }

  // brightness once a minute
  struct tm t;
  if (getLocalTime(&t, 50) && t.tm_min != lastMinuteDrawn) {
    updateBrightness(t);
    lastMinuteDrawn = t.tm_min;
  }
  delay(50);
}
