#include <WiFi.h>
#include <WebServer.h>
#include <SPI.h>
#include <MFRC522.h>
#include <Keypad.h>
#include <ESP32Servo.h>

// Wi-Fi Credentials
const char* ssid = "your ssid";
const char* password = "your password";

WebServer server(80);

// Hardware Pin Definitions
#define RST_PIN         22
#define SS_PIN          5
#define LED_PIN         16   
#define BUZZER_PIN      17    
#define SERVO_PIN       4

MFRC522 rfid(SS_PIN, RST_PIN);
Servo atmServo;

// 4x4 Keypad Configuration
const byte ROWS = 4;
const byte COLS = 4;
char keys[ROWS][COLS] = {
  {'1','2','3','A'},
  {'4','5','6','B'},
  {'7','8','9','C'},
  {'*','0','#','D'}
};
byte rowPins[ROWS] = {32, 33, 25, 26}; 
byte colPins[COLS] = {27, 14, 12, 13}; 
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ATM States
enum ATMState {
  STATE_IDLE,
  STATE_MENU,
  STATE_BALANCE,
  STATE_WITHDRAW_INPUT,
  STATE_PIN_INPUT_WITHDRAW,
  STATE_PIN_INPUT_BALANCE,
  STATE_VERIFYING_PIN,
  STATE_DISPENSING,       // 2-second dispensing wait screen
  STATE_SUCCESS,          // Final "Transaction Successful / Collect Cash" screen
  STATE_DENIED,
  STATE_INCORRECT_PIN,
  STATE_INSUFFICIENT_BAL,
  STATE_LOCKED
};

ATMState currentState = STATE_IDLE;
ATMState nextStateAfterPin = STATE_MENU;

// User Database Structure
struct User {
  String uid;
  String name;
  long balance;
  String pin;
};

// Database containing authorized UIDs
User users[] = {
  {"E9B442B8", "vishnu", 12500, "1605"}
};
const int totalUsers = 1;
int activeUserIndex = -1;

// Transaction & Input Buffers
String inputAmountStr = "";
String enteredPinStr = "";
int loginAttempts = 0;
const int maxAttempts = 3;
unsigned long stateTimer = 0;
unsigned long pinVerificationTimer = 0;
unsigned long dispensingTimer = 0;

// Function Prototypes
void connectWiFi();
void handleRFID();
void authenticateRFID(String uidStr);
void handleRoot();
void handleStateAPI();
void handleActionAPI();
void handleKeypadInput();
void verifyEnteredPin();
void rotateServoAndDispense();
void buzzerSuccess();
void buzzerError();
void buzzerLongError();
void logoutUser();

void setup() {
  Serial.begin(115200);
  
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);

  SPI.begin();
  rfid.PCD_Init();
  
  atmServo.attach(SERVO_PIN);
  atmServo.write(0);

  connectWiFi();

  server.on("/", handleRoot);
  server.on("/state", handleStateAPI);
  server.on("/action", handleActionAPI);
  server.begin();
  
  Serial.println("HTTP server started");
}

void loop() {
  server.handleClient();
  
  // Handle RFID Scanning only in Idle State
  if (currentState == STATE_IDLE) {
    handleRFID();
  }

  // Handle 2-second PIN verification delay
  if (currentState == STATE_VERIFYING_PIN) {
    if (millis() - pinVerificationTimer >= 2000) {
      verifyEnteredPin();
    }
  } 
  // Handle 2-second Dispensing screen before activating servo & showing success
  else if (currentState == STATE_DISPENSING) {
    if (millis() - dispensingTimer >= 2000) {
      // Rotate Servo after 2 seconds pass
      rotateServoAndDispense();

      // Show Transaction Successful / Collect Cash screen
      currentState = STATE_SUCCESS;
      stateTimer = millis();
      buzzerSuccess();
      buzzerSuccess();
    }
  } 
  else {
    // Handle Physical Keypad Inputs when not in non-blocking verification/dispensing delays
    handleKeypadInput();
  }

  // Auto-revert timers for status screens
  if ((currentState == STATE_SUCCESS || currentState == STATE_DENIED || currentState == STATE_INCORRECT_PIN || currentState == STATE_INSUFFICIENT_BAL) && millis() - stateTimer > 5000) {
    if (currentState == STATE_DENIED) {
      logoutUser();
    } else if (currentState == STATE_INCORRECT_PIN) {
      if (loginAttempts >= maxAttempts) {
        currentState = STATE_LOCKED;
      } else {
        currentState = STATE_MENU;
        enteredPinStr = "";
      }
    } else {
      logoutUser();
    }
  }
}

void connectWiFi() {
  Serial.print("Connecting to Wi-Fi");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("");
  Serial.print("Connected! IP Address: http://");
  Serial.println(WiFi.localIP());
}

void handleRFID() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    return;
  }

  String uidStr = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uidStr += "0";
    uidStr += String(rfid.uid.uidByte[i], HEX);
  }
  uidStr.toUpperCase();
  
  authenticateRFID(uidStr);
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

void authenticateRFID(String uidStr) {
  activeUserIndex = -1;
  for (int i = 0; i < totalUsers; i++) {
    if (users[i].uid == uidStr) {
      activeUserIndex = i;
      break;
    }
  }

  if (activeUserIndex != -1) {
    buzzerSuccess();
    currentState = STATE_MENU;
    loginAttempts = 0;
    inputAmountStr = "";
    enteredPinStr = "";
    Serial.println("Access Granted for: " + users[activeUserIndex].name);
  } else {
    digitalWrite(LED_PIN, HIGH);
    buzzerLongError();
    currentState = STATE_DENIED;
    stateTimer = millis();
    Serial.println("Access Denied Instantly. Unknown RFID: " + uidStr);
  }
}

void handleKeypadInput() {
  char key = keypad.getKey();
  if (!key) return;

  Serial.print("Key Pressed: ");
  Serial.println(key);

  if (currentState == STATE_MENU) {
    if (key == 'A' || key == '1') {
      currentState = STATE_PIN_INPUT_BALANCE;
      nextStateAfterPin = STATE_BALANCE;
      enteredPinStr = "";
    } else if (key == 'B' || key == '2') {
      currentState = STATE_WITHDRAW_INPUT;
      inputAmountStr = "";
    } else if (key == 'D') {
      logoutUser();
    }
  } 
  else if (currentState == STATE_BALANCE) {
    if (key == 'C' || key == '*') {
      currentState = STATE_MENU;
    } else if (key == 'D') {
      logoutUser();
    }
  } 
  else if (currentState == STATE_WITHDRAW_INPUT) {
    if (key >= '0' && key <= '9') {
      if (inputAmountStr.length() < 6) {
        inputAmountStr += key;
      }
    } else if (key == '*') {
      inputAmountStr = "";
      currentState = STATE_MENU;
    } else if (key == '#') {
      if (inputAmountStr.length() > 0 && inputAmountStr.toInt() > 0) {
        currentState = STATE_PIN_INPUT_WITHDRAW;
        nextStateAfterPin = STATE_SUCCESS;
        enteredPinStr = "";
      }
    }
  } 
  else if (currentState == STATE_PIN_INPUT_WITHDRAW || currentState == STATE_PIN_INPUT_BALANCE) {
    if (key >= '0' && key <= '9') {
      if (enteredPinStr.length() < 4) {
        enteredPinStr += key;
      }
      if (enteredPinStr.length() == 4) {
        currentState = STATE_VERIFYING_PIN;
        pinVerificationTimer = millis();
      }
    } else if (key == '*') {
      enteredPinStr = "";
      currentState = STATE_MENU;
    }
  }
  else if (currentState == STATE_LOCKED) {
    if (key == 'D' || key == '*') {
      logoutUser();
    }
  }
}

void verifyEnteredPin() {
  if (enteredPinStr == users[activeUserIndex].pin) {
    if (nextStateAfterPin == STATE_BALANCE) {
      buzzerSuccess();
      currentState = STATE_BALANCE;
    } else if (nextStateAfterPin == STATE_SUCCESS) {
      long amount = inputAmountStr.toInt();
      if (amount <= users[activeUserIndex].balance) {
        users[activeUserIndex].balance -= amount;
        
        // Transition to 2-second Dispensing screen FIRST
        currentState = STATE_DISPENSING;
        dispensingTimer = millis();
      } else {
        buzzerError();
        currentState = STATE_INSUFFICIENT_BAL;
        stateTimer = millis();
      }
    }
  } else {
    loginAttempts++;
    buzzerError();
    if (loginAttempts >= maxAttempts) {
      currentState = STATE_LOCKED;
    } else {
      currentState = STATE_INCORRECT_PIN;
      stateTimer = millis();
    }
  }
}

void handleActionAPI() {
  if (server.hasArg("action")) {
    String action = server.arg("action");
    if (action == "balance" && currentState == STATE_MENU) {
      currentState = STATE_PIN_INPUT_BALANCE;
      nextStateAfterPin = STATE_BALANCE;
      enteredPinStr = "";
    } else if (action == "withdraw" && currentState == STATE_MENU) {
      currentState = STATE_WITHDRAW_INPUT;
      inputAmountStr = "";
    } else if (action == "back") {
      currentState = STATE_MENU;
      inputAmountStr = "";
      enteredPinStr = "";
    } else if (action == "logout") {
      logoutUser();
    }
  }
  server.send(200, "text/plain", "OK");
}

void logoutUser() {
  digitalWrite(LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);
  currentState = STATE_IDLE;
  activeUserIndex = -1;
  inputAmountStr = "";
  enteredPinStr = "";
  loginAttempts = 0;
  Serial.println("User Logged Out.");
}

void rotateServoAndDispense() {
  digitalWrite(LED_PIN, HIGH);
  atmServo.write(90);
  delay(2000);
  atmServo.write(0);
  digitalWrite(LED_PIN, LOW);
}

void buzzerSuccess() {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(100);
  digitalWrite(BUZZER_PIN, LOW);
}

void buzzerError() {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(500);
  digitalWrite(BUZZER_PIN, LOW);
}

void buzzerLongError() {
  digitalWrite(BUZZER_PIN, HIGH);
  delay(3000);
  digitalWrite(BUZZER_PIN, LOW);
}

void handleStateAPI() {
  String json = "{";
  json += "\"state\":" + String(currentState) + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"uptime\":\"" + String(millis() / 1000) + "s\",";
  if (activeUserIndex != -1) {
    json += "\"username\":\"" + users[activeUserIndex].name + "\",";
    json += "\"balance\":" + String(users[activeUserIndex].balance) + ",";
  } else {
    json += "\"username\":\"\",";
    json += "\"balance\":0,";
  }
  json += "\"inputAmount\":\"" + inputAmountStr + "\",";
  
  String maskedPin = "";
  for (unsigned int i = 0; i < enteredPinStr.length(); i++) maskedPin += "*";
  json += "\"enteredPin\":\"" + maskedPin + "\"";
  json += "}";
  server.send(200, "application/json", json);
}

void handleRoot() {
  String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'><meta name='viewport' content='width=device-width, initial-scale=1.0'>";
  html += "<title>INKER ROBOTICS ATM</title>";
  html += "<style>";
  html += "* { box-sizing: border-box; margin: 0; padding: 0; }";
  
  /* Dimmed overall page background */
  html += "body { font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif; background: #e2e8f0; color: #0f172a; min-height: 100vh; padding: 30px; display: flex; flex-direction: column; justify-content: center; align-items: center; }";
  html += ".page-container { width: 100%; max-width: 800px; display: flex; flex-direction: column; gap: 20px; align-items: center; margin: 0 auto; }";
  
  /* Dimmed off-white cards with prominent high-contrast borders */
  html += ".card-box { background: #f1f5f9; border: 2px solid #94a3b8; border-radius: 16px; padding: 28px; width: 100%; box-shadow: 0 10px 25px rgba(15, 23, 42, 0.12); text-align: center; }";
  
  /* Header Card */
  html += ".header-card { display: flex; justify-content: space-between; align-items: center; border-top: 6px solid #f97316; border-left: 2px solid #94a3b8; border-right: 2px solid #94a3b8; border-bottom: 2px solid #94a3b8; }";
  html += ".brand-title { font-size: 24px; font-weight: 800; color: #1e3a8a; letter-spacing: 0.5px; }";
  html += ".brand-title span { color: #f97316; }";
  html += ".status-badge { background: #dbeafe; color: #1d4ed8; padding: 6px 16px; border-radius: 20px; font-size: 13px; font-weight: 700; border: 2px solid #3b82f6; }";
  
  /* System Metrics Grid */
  html += ".status-grid { display: grid; grid-template-columns: repeat(2, 1fr); gap: 16px; width: 100%; }";
  html += ".sub-card { background: #f8fafc; border: 2px solid #cbd5e1; border-radius: 12px; padding: 18px; text-align: center; box-shadow: 0 4px 8px rgba(0, 0, 0, 0.06); }";
  html += ".sub-card-label { font-size: 12px; text-transform: uppercase; color: #475569; font-weight: 700; letter-spacing: 0.5px; }";
  html += ".sub-card-value { font-size: 22px; font-weight: 700; color: #1e3a8a; margin-top: 6px; }";
  
  /* Terminal Interactive Area */
  html += ".terminal-card { border-top: 6px solid #2563eb; border-left: 2px solid #94a3b8; border-right: 2px solid #94a3b8; border-bottom: 2px solid #94a3b8; min-height: 280px; display: flex; flex-direction: column; justify-content: center; align-items: center; }";
  html += ".btn-group { display: flex; flex-wrap: wrap; gap: 14px; margin-top: 22px; justify-content: center; }";
  
  /* Buttons */
  html += ".btn { background: #2563eb; color: #ffffff; border: none; padding: 12px 26px; border-radius: 8px; font-size: 14px; font-weight: 700; cursor: pointer; transition: all 0.2s; box-shadow: 0 4px 10px rgba(37, 99, 235, 0.2); }";
  html += ".btn:hover { background: #1d4ed8; transform: translateY(-2px); }";
  html += ".btn-orange { background: #f97316; box-shadow: 0 4px 10px rgba(249, 115, 22, 0.2); }";
  html += ".btn-orange:hover { background: #ea580c; }";
  html += ".btn-secondary { background: #64748b; }";
  html += ".btn-secondary:hover { background: #475569; }";
  html += ".btn-danger { background: #dc2626; }";
  html += ".btn-danger:hover { background: #b91c1c; }";
  html += ".pin-mask { font-size: 34px; font-family: monospace; font-weight: bold; color: #f97316; letter-spacing: 10px; margin: 15px 0; }";
  
  html += "</style></head><body>";
  
  html += "<div class='page-container'>";
  
  // Header Card Box
  html += "  <div class='card-box header-card'>";
  html += "    <div class='brand-title'>INKER <span>ROBOTICS</span> ATM</div>";
  html += "    <div class='status-badge'>ONLINE &bull; IP: " + WiFi.localIP().toString() + "</div>";
  html += "  </div>";
  
  // Status Modules Grid
  html += "  <div class='status-grid'>";
  html += "    <div class='sub-card'><div class='sub-card-label'>Active User</div><div class='sub-card-value' id='user-val'>--</div></div>";
  html += "    <div class='sub-card'><div class='sub-card-label'>System Uptime</div><div class='sub-card-value' id='uptime-val'>--</div></div>";
  html += "  </div>";
  
  // Terminal Main Output Card
  html += "  <div class='card-box terminal-card' id='terminal-display'>";
  html += "    <h2>Loading Terminal State...</h2>";
  html += "  </div>";
  
  html += "</div>";
  
  html += "<script>";
  html += "function updateState() {";
  html += "  fetch('/state').then(r => r.json()).then(data => {";
  html += "    document.getElementById('user-val').innerText = data.username || 'None';";
  html += "    document.getElementById('uptime-val').innerText = data.uptime;";
  
  html += "    let html = '';";
  html += "    if (data.state === 0) {";
  html += "      html = '<h2 style=\"color:#1e3a8a;\">Waiting for RFID Card...</h2><p style=\"color:#475569; margin-top:8px;\">Please tap an authorized card on the RFID reader.</p>';";
  html += "    } else if (data.state === 1) {";
  html += "      html = '<h2 style=\"color:#ea580c;\">Welcome, ' + data.username + '</h2><p style=\"color:#475569; margin-top:4px;\">Select an option or use keypad</p><div class=\"btn-group\"><button class=\"btn\" onclick=\"action(\\'balance\\')\">View Balance</button><button class=\"btn btn-orange\" onclick=\"action(\\'withdraw\\')\">Withdraw Cash</button><button class=\"btn btn-danger\" onclick=\"action(\\'logout\\')\">Logout</button></div>';";
  html += "    } else if (data.state === 2) {";
  html += "      html = '<h2 style=\"color:#1e3a8a;\">Available Balance</h2><h1 style=\"color:#ea580c; margin:12px 0;\">&#8377; ' + data.balance + '</h1><div class=\"btn-group\"><button class=\"btn btn-secondary\" onclick=\"action(\\'back\\')\">Main Menu</button></div>';";
  html += "    } else if (data.state === 3) {";
  html += "      html = '<h2 style=\"color:#1e3a8a;\">Enter Withdrawal Amount</h2><h1 style=\"color:#2563eb; margin:12px 0;\">&#8377; ' + (data.inputAmount || '0') + '</h1><p style=\"color:#475569;\">Keypad: Press # to confirm | * to cancel</p>';";
  html += "    } else if (data.state === 4 || data.state === 5) {";
  html += "      html = '<h2 style=\"color:#1e3a8a;\">Enter 4-Digit Security PIN</h2><div class=\"pin-mask\">' + (data.enteredPin || '____') + '</div><p style=\"color:#475569;\">Enter PIN via physical keypad</p>';";
  html += "    } else if (data.state === 6) {";
  html += "      html = '<h2 style=\"color:#2563eb;\">Verifying PIN...</h2><p style=\"color:#475569; margin-top:8px;\">Please wait 2 seconds...</p>';";
  html += "    } else if (data.state === 7) {";
  html += "      html = '<h2 style=\"color:#ea580c;\">Dispensing Cash...</h2><p style=\"color:#475569; margin-top:8px;\">Please wait 2 seconds...</p>';";
  html += "    } else if (data.state === 8) {";
  html += "      html = '<h2 style=\"color:#16a34a;\">Transaction Successful</h2><h3 style=\"color:#2563eb; margin:10px 0;\">Withdrawn: &#8377; ' + data.inputAmount + '</h3><p style=\"color:#0f172a; font-weight:bold;\">Please Collect Your Cash</p>';";
  html += "    } else if (data.state === 9) {";
  html += "      html = '<h2 style=\"color:#dc2626;\">Access Denied</h2><p style=\"color:#475569; margin-top:8px;\">Unauthorized RFID card detected.</p>';";
  html += "    } else if (data.state === 10) {";
  html += "      html = '<h2 style=\"color:#dc2626;\">Incorrect PIN</h2><p style=\"color:#475569; margin-top:8px;\">Transaction cancelled.</p>';";
  html += "    } else if (data.state === 11) {";
  html += "      html = '<h2 style=\"color:#dc2626;\">Insufficient Balance</h2><p style=\"color:#475569; margin-top:8px;\">Requested amount exceeds account balance.</p>';";
  html += "    } else if (data.state === 12) {";
  html += "      html = '<h2 style=\"color:#dc2626;\">Account Locked</h2><p style=\"color:#475569; margin-top:8px;\">Too many invalid PIN attempts.</p>';";
  html += "    }";
  html += "    document.getElementById('terminal-display').innerHTML = html;";
  html += "  });";
  html += "}";
  html += "function action(act) { fetch('/action?action=' + act); }";
  html += "setInterval(updateState, 500);";
  html += "</script></body></html>";
  
  server.send(200, "text/html", html);
}
