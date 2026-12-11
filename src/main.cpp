#include <Arduino.h>
#include <M5StickCPlus2.h>
#include <Preferences.h>
#include <esp_system.h>
#include <math.h>

// --- Screen & Card Geometry (Landscape 240x135) ---
constexpr int SCR_W = 240;
constexpr int SCR_H = 135;
constexpr int CARD_W = 34;
constexpr int CARD_H = 44;
constexpr int HAND_X0 = 50;
constexpr int DEALER_Y = 21;
constexpr int PLAYER_Y = 71;
constexpr float SHOE_X = 212.0f;
constexpr float SHOE_Y = 6.0f;

// --- RGB565 Palette ---
constexpr uint16_t COL_FELT       = 0x0A65; // Dark casino green
constexpr uint16_t COL_FELT_LINE  = 0x1BC7; // Light green accent
constexpr uint16_t COL_SHADOW     = 0x0162; // Card drop shadow
constexpr uint16_t COL_BAR        = 0x08A2; // Top/Bottom HUD bar
constexpr uint16_t COL_GOLD       = 0xFE86; // Gold text & trim
constexpr uint16_t COL_WHITE      = 0xFFFF;
constexpr uint16_t COL_BLACK      = 0x1082;
constexpr uint16_t COL_CARD_EDGE  = 0xB5B6;
constexpr uint16_t COL_RED        = 0xD904; // Hearts & Diamonds
constexpr uint16_t COL_BACK       = 0xA8C4; // Crimson card back
constexpr uint16_t COL_WIN        = 0x2E68; // Bright emerald
constexpr uint16_t COL_LOSE       = 0xE186; // Coral red
constexpr uint16_t COL_PUSH       = 0x5D7E; // Sky blue

// --- Game Constants ---
constexpr int MAX_HAND = 10;
constexpr int BET_STEPS[] = {10, 25, 50, 100, 250, 500};
constexpr int NUM_BET_STEPS = sizeof(BET_STEPS) / sizeof(BET_STEPS[0]);

struct Card {
  uint8_t rank; // 1=A, 2..10, 11=J, 12=Q, 13=K
  uint8_t suit; // 0=Spades, 1=Hearts, 2=Diamonds, 3=Clubs
};

struct HandCard {
  Card card;
  bool faceUp;
  float startX, startY;
  float targetX, targetY;
  float animT;     // 0..1 slide progress
  float flipT;     // 0..1 flip progress
  bool flipping;
};

struct DealItem {
  bool toDealer;
  bool faceUp;
};

struct Particle {
  float x, y, vx, vy;
  uint16_t color;
  float life;
  uint8_t size;
};

struct Note {
  uint16_t freq;
  uint16_t ms;
};

enum GameState {
  STATE_BETTING,
  STATE_DEALING,
  STATE_PLAYER_TURN,
  STATE_DEALER_REVEAL,
  STATE_DEALER_TURN,
  STATE_RESULT
};

// --- Globals ---
M5Canvas canvas(&StickCP2.Display);
Preferences prefs;

Card deck[52];
int deckIdx = 52;

HandCard dealerHand[MAX_HAND];
int dealerCount = 0;
HandCard playerHand[MAX_HAND];
int playerCount = 0;

DealItem dealQueue[8];
int dealQueueHead = 0;
int dealQueueTail = 0;
uint32_t nextDealMs = 0;

GameState state = STATE_BETTING;
int bank = 500;
int betIdx = 1; // Default $25
int currentBet = 25;
bool soundOn = true;
bool waitingCardLand = false;
bool autoStandAfterDeal = false;
bool playerNaturalBJ = false;

char resultTitle[24] = "";
char resultSub[24] = "";
uint16_t resultColor = COL_GOLD;
float bannerAnim = 0.0f;
uint32_t dealerWaitMs = 0;

constexpr int MAX_PARTICLES = 28;
Particle particles[MAX_PARTICLES];

// Non-blocking sound queue
Note sfxQueue[8];
int sfxHead = 0, sfxTail = 0;
uint32_t sfxNextMs = 0;

uint32_t lastFrameMs = 0;

// --- Non-blocking Audio ---
void queueTone(uint16_t freq, uint16_t ms) {
  if (!soundOn) return;
  int next = (sfxTail + 1) % 8;
  if (next == sfxHead) return;
  sfxQueue[sfxTail] = {freq, ms};
  sfxTail = next;
}

void updateAudio(uint32_t now) {
  if (sfxHead == sfxTail || now < sfxNextMs) return;
  Note n = sfxQueue[sfxHead];
  sfxHead = (sfxHead + 1) % 8;
  if (n.freq > 0) StickCP2.Speaker.tone(n.freq, n.ms);
  sfxNextMs = now + n.ms + 18;
}

void sfxCard()  { queueTone(1600, 18); }
void sfxFlip()  { queueTone(950, 22); queueTone(1450, 22); }
void sfxChip()  { queueTone(2400, 15); }
void sfxBust()  { queueTone(320, 80); queueTone(210, 140); }
void sfxWin()   { queueTone(523, 55); queueTone(659, 55); queueTone(784, 90); }
void sfxBJ()    { queueTone(523, 50); queueTone(659, 50); queueTone(784, 50); queueTone(1047, 130); }
void sfxPush()  { queueTone(440, 50); queueTone(440, 50); }

// --- Particles ---
void spawnConfetti(uint16_t c1, uint16_t c2) {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    float angle = ((esp_random() % 360) * 3.14159f) / 180.0f;
    float speed = 35.0f + (esp_random() % 95);
    particles[i].x = SCR_W * 0.5f;
    particles[i].y = SCR_H * 0.48f;
    particles[i].vx = cosf(angle) * speed;
    particles[i].vy = sinf(angle) * speed - 35.0f;
    particles[i].color = (i % 2 == 0) ? c1 : c2;
    particles[i].life = 0.85f + (esp_random() % 55) / 100.0f;
    particles[i].size = 2 + (esp_random() % 2);
  }
}

void updateParticles(float dt) {
  for (int i = 0; i < MAX_PARTICLES; i++) {
    if (particles[i].life <= 0.0f) continue;
    particles[i].x += particles[i].vx * dt;
    particles[i].y += particles[i].vy * dt;
    particles[i].vy += 120.0f * dt; // Gravity
    particles[i].life -= dt;
  }
}

// --- Deck & Hand Logic ---
void shuffleDeck() {
  int k = 0;
  for (uint8_t s = 0; s < 4; s++) {
    for (uint8_t r = 1; r <= 13; r++) {
      deck[k++] = {r, s};
    }
  }
  for (int i = 51; i > 0; i--) {
    int j = esp_random() % (i + 1);
    Card tmp = deck[i];
    deck[i] = deck[j];
    deck[j] = tmp;
  }
  deckIdx = 0;
}

Card drawCard() {
  if (deckIdx >= 52) shuffleDeck();
  return deck[deckIdx++];
}

int handScore(const HandCard* hand, int count, bool onlyFaceUp, bool* isSoft = nullptr) {
  int total = 0;
  int aces = 0;
  for (int i = 0; i < count; i++) {
    if (onlyFaceUp && !hand[i].faceUp) continue;
    uint8_t r = hand[i].card.rank;
    if (r == 1) {
      total += 11;
      aces++;
    } else if (r >= 10) {
      total += 10;
    } else {
      total += r;
    }
  }
  while (total > 21 && aces > 0) {
    total -= 10;
    aces--;
  }
  if (isSoft) *isSoft = (aces > 0);
  return total;
}

void recalcHandTargets(HandCard* hand, int count, int rowY) {
  if (count <= 0) return;
  int maxSpan = 184 - CARD_W;
  int step = (count <= 6) ? 26 : (maxSpan / (count - 1));
  if (step < 14) step = 14;
  for (int i = 0; i < count; i++) {
    hand[i].targetX = HAND_X0 + i * step;
    hand[i].targetY = rowY;
  }
}

void dealCardNow(bool toDealer, bool faceUp) {
  HandCard* hand = toDealer ? dealerHand : playerHand;
  int& count = toDealer ? dealerCount : playerCount;
  int rowY = toDealer ? DEALER_Y : PLAYER_Y;
  if (count >= MAX_HAND) return;

  HandCard& hc = hand[count];
  hc.card = drawCard();
  hc.faceUp = faceUp;
  hc.startX = SHOE_X;
  hc.startY = SHOE_Y;
  hc.animT = 0.0f;
  hc.flipT = 1.0f;
  hc.flipping = false;
  count++;

  recalcHandTargets(hand, count, rowY);
  sfxCard();
}

void enqueueDeal(bool toDealer, bool faceUp) {
  dealQueue[dealQueueTail++] = {toDealer, faceUp};
}

bool allAnimsDone() {
  for (int i = 0; i < dealerCount; i++) {
    if (dealerHand[i].animT < 1.0f || dealerHand[i].flipping) return false;
  }
  for (int i = 0; i < playerCount; i++) {
    if (playerHand[i].animT < 1.0f || playerHand[i].flipping) return false;
  }
  return true;
}

void saveBank() {
  prefs.putInt("bank", bank);
}

void clampBet() {
  if (bank < 10) {
    currentBet = 10;
    return;
  }
  if (betIdx >= NUM_BET_STEPS) {
    currentBet = bank; // ALL-IN
  } else {
    currentBet = BET_STEPS[betIdx];
    if (currentBet > bank) currentBet = bank;
  }
}

void startRound() {
  if (deckIdx > 38) shuffleDeck();
  clampBet();
  bank -= currentBet;
  saveBank();

  dealerCount = 0;
  playerCount = 0;
  dealQueueHead = 0;
  dealQueueTail = 0;
  waitingCardLand = false;
  autoStandAfterDeal = false;
  playerNaturalBJ = false;
  bannerAnim = 0.0f;

  enqueueDeal(false, true);  // Player 1
  enqueueDeal(true,  true);  // Dealer 1
  enqueueDeal(false, true);  // Player 2
  enqueueDeal(true,  false); // Dealer 2 (hole card)

  nextDealMs = millis();
  state = STATE_DEALING;
}

void finishRound(const char* title, const char* sub, uint16_t color, int payout, bool confetti) {
  bank += payout;
  saveBank();
  snprintf(resultTitle, sizeof(resultTitle), "%s", title);
  snprintf(resultSub, sizeof(resultSub), "%s", sub);
  resultColor = color;
  bannerAnim = 0.0f;
  state = STATE_RESULT;
  if (confetti) spawnConfetti(COL_GOLD, color);
}

void evaluateFinal() {
  int pScore = handScore(playerHand, playerCount, false);
  int dScore = handScore(dealerHand, dealerCount, false);
  bool dealerBJ = (dealerCount == 2 && dScore == 21);

  char sub[24];
  if (pScore > 21) {
    snprintf(sub, sizeof(sub), "-$%d", currentBet);
    sfxBust();
    finishRound("BUST!", sub, COL_LOSE, 0, false);
  } else if (playerNaturalBJ && !dealerBJ) {
    int winAmt = (currentBet * 3) / 2;
    snprintf(sub, sizeof(sub), "+$%d", winAmt);
    sfxBJ();
    finishRound("BLACKJACK!", sub, COL_GOLD, currentBet + winAmt, true);
  } else if (dealerBJ && !playerNaturalBJ) {
    snprintf(sub, sizeof(sub), "-$%d", currentBet);
    sfxBust();
    finishRound("DEALER BJ", sub, COL_LOSE, 0, false);
  } else if (dScore > 21) {
    snprintf(sub, sizeof(sub), "+$%d", currentBet);
    sfxWin();
    finishRound("DEALER BUST", sub, COL_WIN, currentBet * 2, true);
  } else if (pScore > dScore) {
    snprintf(sub, sizeof(sub), "+$%d", currentBet);
    sfxWin();
    finishRound("YOU WIN!", sub, COL_WIN, currentBet * 2, true);
  } else if (pScore < dScore) {
    snprintf(sub, sizeof(sub), "-$%d", currentBet);
    sfxBust();
    finishRound("DEALER WINS", sub, COL_LOSE, 0, false);
  } else {
    snprintf(sub, sizeof(sub), "PUSH ($%d)", currentBet);
    sfxPush();
    finishRound("PUSH", sub, COL_PUSH, currentBet, false);
  }
}

void beginDealerReveal() {
  state = STATE_DEALER_REVEAL;
  if (dealerCount >= 2 && !dealerHand[1].faceUp) {
    dealerHand[1].flipping = true;
    dealerHand[1].flipT = 0.0f;
    sfxFlip();
  }
}

// --- Vector Suit Drawing ---
void drawSuit(int cx, int cy, uint8_t suit, uint16_t col) {
  switch (suit) {
    case 0: // Spades
      canvas.fillTriangle(cx, cy - 6, cx - 5, cy + 1, cx + 5, cy + 1, col);
      canvas.fillCircle(cx - 2, cy + 1, 3, col);
      canvas.fillCircle(cx + 3, cy + 1, 3, col);
      canvas.fillTriangle(cx, cy + 1, cx - 3, cy + 6, cx + 3, cy + 6, col);
      break;
    case 1: // Hearts
      canvas.fillCircle(cx - 3, cy - 2, 3, col);
      canvas.fillCircle(cx + 3, cy - 2, 3, col);
      canvas.fillTriangle(cx - 6, cy - 1, cx + 6, cy - 1, cx, cy + 6, col);
      break;
    case 2: // Diamonds
      canvas.fillTriangle(cx, cy - 6, cx - 5, cy, cx + 5, cy, col);
      canvas.fillTriangle(cx, cy + 6, cx - 5, cy, cx + 5, cy, col);
      break;
    case 3: // Clubs
      canvas.fillCircle(cx, cy - 3, 3, col);
      canvas.fillCircle(cx - 3, cy + 2, 3, col);
      canvas.fillCircle(cx + 3, cy + 2, 3, col);
      canvas.fillTriangle(cx, cy + 2, cx - 3, cy + 6, cx + 3, cy + 6, col);
      break;
  }
}

void rankStr(uint8_t r, char* out) {
  if (r == 1)       strcpy(out, "A");
  else if (r == 11) strcpy(out, "J");
  else if (r == 12) strcpy(out, "Q");
  else if (r == 13) strcpy(out, "K");
  else              snprintf(out, 4, "%u", r);
}

void drawHandCard(const HandCard& hc) {
  float t = hc.animT;
  float ease = 1.0f - powf(1.0f - t, 3.0f);
  int x = (int)(hc.startX + (hc.targetX - hc.startX) * ease);
  int y = (int)(hc.startY + (hc.targetY - hc.startY) * ease);

  // Horizontal scale for 3D flip
  float scaleX = 1.0f;
  if (hc.flipping) {
    scaleX = fabsf(1.0f - hc.flipT * 2.0f);
    if (scaleX < 0.08f) scaleX = 0.08f;
  }
  int w = max(3, (int)(CARD_W * scaleX));
  int drawX = x + (CARD_W - w) / 2;

  // Drop shadow
  canvas.fillRoundRect(drawX + 2, y + 2, w, CARD_H, 4, COL_SHADOW);

  // Card body
  canvas.fillRoundRect(drawX, y, w, CARD_H, 4, COL_WHITE);
  canvas.drawRoundRect(drawX, y, w, CARD_H, 4, COL_CARD_EDGE);

  if (!hc.faceUp) {
    if (w > 8) {
      canvas.fillRoundRect(drawX + 2, y + 2, w - 4, CARD_H - 4, 3, COL_BACK);
      if (w > 16) {
        canvas.drawRoundRect(drawX + 4, y + 4, w - 8, CARD_H - 8, 2, COL_GOLD);
        int cx = drawX + w / 2;
        int cy = y + CARD_H / 2;
        canvas.fillTriangle(cx, cy - 6, cx - 5, cy, cx + 5, cy, COL_GOLD);
        canvas.fillTriangle(cx, cy + 6, cx - 5, cy, cx + 5, cy, COL_GOLD);
      }
    }
    return;
  }

  // Front face content (hide while edge-on during flip)
  if (scaleX > 0.48f) {
    uint16_t ink = (hc.card.suit == 1 || hc.card.suit == 2) ? COL_RED : COL_BLACK;
    char rBuf[4];
    rankStr(hc.card.rank, rBuf);

    canvas.setTextDatum(TL_DATUM);
    canvas.setTextColor(ink);
    canvas.setTextSize(1);
    canvas.drawString(rBuf, drawX + 4, y + 3);

    // Big center-bottom suit icon
    drawSuit(drawX + w / 2 + 1, y + 26, hc.card.suit, ink);
  }
}

void drawScorePill(int y, const char* prefix, int score, bool active) {
  uint16_t bg = active ? COL_GOLD : COL_BAR;
  uint16_t fg = active ? COL_BLACK : COL_WHITE;
  canvas.fillRoundRect(4, y + 11, 41, 22, 5, bg);
  canvas.drawRoundRect(4, y + 11, 41, 22, 5, COL_FELT_LINE);
  char buf[12];
  if (score > 0) snprintf(buf, sizeof(buf), "%s:%d", prefix, score);
  else           snprintf(buf, sizeof(buf), "%s:--", prefix);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(fg);
  canvas.setTextSize(1);
  canvas.drawString(buf, 24, y + 22);
}

void renderFrame(uint32_t now) {
  canvas.fillSprite(COL_FELT);

  // Subtle casino table frame
  canvas.drawRoundRect(2, 19, SCR_W - 4, 98, 6, COL_FELT_LINE);

  // Top HUD Bar
  canvas.fillRect(0, 0, SCR_W, 18, COL_BAR);
  canvas.setTextSize(1);

  char buf[28];
  canvas.setTextDatum(ML_DATUM);
  canvas.setTextColor(COL_GOLD);
  snprintf(buf, sizeof(buf), "BANK:$%d", bank);
  canvas.drawString(buf, 5, 9);

  // Pulsing Bet indicator during betting
  bool pulse = (state == STATE_BETTING) && (((now / 260) % 2) == 0);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(pulse ? COL_GOLD : COL_WHITE);
  if (state == STATE_BETTING && betIdx >= NUM_BET_STEPS && bank >= 10) {
    snprintf(buf, sizeof(buf), "ALL-IN:$%d", currentBet);
  } else {
    snprintf(buf, sizeof(buf), "BET:$%d", currentBet);
  }
  canvas.drawString(buf, 132, 9);

  // Mini Deck Shoe on top-right
  int leftCards = 52 - deckIdx;
  canvas.fillRoundRect(204, 2, 32, 14, 3, COL_BACK);
  canvas.drawRoundRect(204, 2, 32, 14, 3, COL_GOLD);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(COL_WHITE);
  snprintf(buf, sizeof(buf), "%d", leftCards);
  canvas.drawString(buf, 220, 9);

  // Betting welcome / table felt watermark
  if (state == STATE_BETTING && playerCount == 0) {
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextColor(COL_GOLD);
    canvas.setTextSize(2);
    canvas.drawString("BLACKJACK", SCR_W / 2, 54);
    canvas.setTextSize(1);
    canvas.setTextColor(COL_WHITE);
    canvas.drawString("PAYS 3:2  |  DEALER STANDS 17", SCR_W / 2, 78);
    snprintf(buf, sizeof(buf), "SFX: %s", soundOn ? "ON" : "OFF");
    canvas.setTextColor(COL_FELT_LINE);
    canvas.drawString(buf, SCR_W / 2, 96);
  } else {
    // Score pills
    int dScore = handScore(dealerHand, dealerCount, true);
    int pScore = handScore(playerHand, playerCount, false);
    drawScorePill(DEALER_Y, "D", dScore, state == STATE_DEALER_TURN || state == STATE_DEALER_REVEAL);
    drawScorePill(PLAYER_Y, "P", pScore, state == STATE_PLAYER_TURN);

    // Draw cards
    for (int i = 0; i < dealerCount; i++) drawHandCard(dealerHand[i]);
    for (int i = 0; i < playerCount; i++) drawHandCard(playerHand[i]);
  }

  // Confetti particles
  for (int i = 0; i < MAX_PARTICLES; i++) {
    if (particles[i].life > 0.0f) {
      canvas.fillRect((int)particles[i].x, (int)particles[i].y,
                      particles[i].size, particles[i].size, particles[i].color);
    }
  }

  // Animated Result Banner
  if (state == STATE_RESULT) {
    float ease = 1.0f - powf(1.0f - bannerAnim, 3.0f);
    int bw = (int)(172 * ease);
    int bh = (int)(44 * ease);
    if (bw > 10 && bh > 10) {
      int bx = (SCR_W - bw) / 2;
      int by = 66 - bh / 2;
      canvas.fillRoundRect(bx + 2, by + 2, bw, bh, 7, COL_SHADOW);
      canvas.fillRoundRect(bx, by, bw, bh, 7, COL_BAR);
      canvas.drawRoundRect(bx, by, bw, bh, 7, resultColor);
      if (ease > 0.72f) {
        canvas.setTextDatum(MC_DATUM);
        canvas.setTextColor(resultColor);
        canvas.setTextSize(2);
        canvas.drawString(resultTitle, SCR_W / 2, by + 15);
        canvas.setTextColor(COL_WHITE);
        canvas.setTextSize(1);
        canvas.drawString(resultSub, SCR_W / 2, by + 33);
      }
    }
  }

  // Bottom Controls Bar
  canvas.fillRect(0, 119, SCR_W, 16, COL_BAR);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(COL_WHITE);
  canvas.setTextSize(1);

  if (state == STATE_BETTING) {
    canvas.drawString("[A] DEAL   [B] BET   [PWR] SFX", SCR_W / 2, 127);
  } else if (state == STATE_PLAYER_TURN) {
    bool canDouble = (playerCount == 2 && bank >= currentBet && !waitingCardLand);
    if (canDouble) {
      canvas.drawString("[A] HIT   [B] STAND   [PWR] DBL", SCR_W / 2, 127);
    } else {
      canvas.drawString("[A] HIT       [B] STAND", SCR_W / 2, 127);
    }
  } else if (state == STATE_RESULT) {
    if (bank < 10) {
      canvas.setTextColor(COL_GOLD);
      canvas.drawString("[A] FREE REBUY $500", SCR_W / 2, 127);
    } else {
      canvas.drawString("[A] NEXT HAND   [B] CHANGE BET", SCR_W / 2, 127);
    }
  } else {
    canvas.setTextColor(COL_GOLD);
    canvas.drawString("DEALING...", SCR_W / 2, 127);
  }

  canvas.pushSprite(0, 0);
}

void updateAnimations(float dt) {
  auto stepHand = [dt](HandCard* hand, int count) {
    for (int i = 0; i < count; i++) {
      if (hand[i].animT < 1.0f) {
        hand[i].animT = min(1.0f, hand[i].animT + dt * 4.5f);
      }
      if (hand[i].flipping) {
        float prev = hand[i].flipT;
        hand[i].flipT = min(1.0f, hand[i].flipT + dt * 3.4f);
        if (prev < 0.5f && hand[i].flipT >= 0.5f) {
          hand[i].faceUp = true;
        }
        if (hand[i].flipT >= 1.0f) {
          hand[i].flipping = false;
        }
      }
    }
  };

  stepHand(dealerHand, dealerCount);
  stepHand(playerHand, playerCount);

  if (state == STATE_RESULT && bannerAnim < 1.0f) {
    bannerAnim = min(1.0f, bannerAnim + dt * 4.2f);
  }
  updateParticles(dt);
}

void setup() {
  auto cfg = M5.config();
  StickCP2.begin(cfg);
  StickCP2.Display.setRotation(1);
  StickCP2.Display.setBrightness(110);
  StickCP2.Speaker.setVolume(90);

  canvas.setColorDepth(16);
  if (!canvas.createSprite(SCR_W, SCR_H)) {
    canvas.setColorDepth(8);
    canvas.createSprite(SCR_W, SCR_H);
  }

  prefs.begin("bj_stick", false);
  bank = prefs.getInt("bank", 500);
  if (bank < 10) bank = 500;
  clampBet();
  shuffleDeck();

  lastFrameMs = millis();
  sfxWin();
}

void loop() {
  StickCP2.update();
  uint32_t now = millis();
  float dt = (now - lastFrameMs) / 1000.0f;
  if (dt > 0.05f) dt = 0.05f;
  lastFrameMs = now;

  updateAudio(now);
  updateAnimations(dt);

  bool btnA   = StickCP2.BtnA.wasPressed();
  bool btnB   = StickCP2.BtnB.wasPressed();
  bool btnPwr = StickCP2.BtnPWR.wasClicked();

  switch (state) {
    case STATE_BETTING:
      if (btnB) {
        betIdx = (betIdx + 1) % (NUM_BET_STEPS + 1); // +1 for ALL-IN
        clampBet();
        sfxChip();
      } else if (btnPwr) {
        soundOn = !soundOn;
        if (soundOn) sfxChip();
      } else if (btnA) {
        startRound();
      }
      break;

    case STATE_DEALING:
      if (dealQueueHead < dealQueueTail) {
        if (now >= nextDealMs) {
          DealItem d = dealQueue[dealQueueHead++];
          dealCardNow(d.toDealer, d.faceUp);
          nextDealMs = now + 170;
        }
      } else if (allAnimsDone()) {
        int pScore = handScore(playerHand, playerCount, false);
        if (pScore == 21) {
          playerNaturalBJ = true;
          beginDealerReveal();
        } else {
          state = STATE_PLAYER_TURN;
        }
      }
      break;

    case STATE_PLAYER_TURN:
      if (waitingCardLand) {
        if (allAnimsDone()) {
          waitingCardLand = false;
          int pScore = handScore(playerHand, playerCount, false);
          if (pScore > 21) {
            evaluateFinal();
          } else if (pScore == 21 || autoStandAfterDeal) {
            beginDealerReveal();
          }
        }
      } else if (allAnimsDone()) {
        if (btnA) {
          dealCardNow(false, true);
          waitingCardLand = true;
        } else if (btnB) {
          sfxChip();
          beginDealerReveal();
        } else if (btnPwr && playerCount == 2 && bank >= currentBet) {
          bank -= currentBet;
          currentBet *= 2;
          saveBank();
          sfxChip();
          dealCardNow(false, true);
          waitingCardLand = true;
          autoStandAfterDeal = true;
        }
      }
      break;

    case STATE_DEALER_REVEAL:
      if (allAnimsDone()) {
        state = STATE_DEALER_TURN;
        dealerWaitMs = now + 260;
      }
      break;

    case STATE_DEALER_TURN:
      if (playerNaturalBJ) {
        evaluateFinal();
      } else if (allAnimsDone() && now >= dealerWaitMs) {
        int dScore = handScore(dealerHand, dealerCount, false);
        if (dScore < 17 && dealerCount < MAX_HAND) {
          dealCardNow(true, true);
          dealerWaitMs = now + 320;
        } else {
          evaluateFinal();
        }
      }
      break;

    case STATE_RESULT:
      if (btnA) {
        if (bank < 10) {
          bank = 500;
          saveBank();
          betIdx = 1;
        }
        clampBet();
        startRound();
      } else if (btnB) {
        if (bank < 10) {
          bank = 500;
          saveBank();
        }
        dealerCount = 0;
        playerCount = 0;
        clampBet();
        sfxChip();
        state = STATE_BETTING;
      } else if (btnPwr) {
        soundOn = !soundOn;
        if (soundOn) sfxChip();
      }
      break;
  }

  renderFrame(now);
}
