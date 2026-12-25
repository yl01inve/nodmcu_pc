// hello.fw.js — NodeMCU PC 範例韌體
// 執行於模擬的 ESP8266，透過 api 物件控制 VGA 畫面與接收 PS/2 按鍵。
// api.onReset / api.onKey / api.onFrame 皆為選用。
api.onReset = function () {
  api.setColor(3);            // 顏色 0-7 (黃)
  api.println("*******************************");
  api.println("*  HELLO FROM UPLOADED FW     *");
  api.println("*******************************");
  api.setColor(7);
  api.println("Running on simulated ESP8266.");
  api.println("VGA 40x15 text / 8-color DAC.");
  api.println("");
  api.setColor(6);
  api.println("Type any key to see it decoded:");
  api.setColor(7);
};

api.onKey = function (ev) {
  if (!ev.make) return;       // 只處理按下
  if (ev.ch === "\n") { api.println(""); return; }
  if (ev.ch === "\b") { api.println("[BACKSPACE]"); return; }
  if (ev.ch && ev.ch.length === 1) {
    api.setColor((api.millis() / 4 | 0) & 7);
    api.println("KEY '" + ev.ch + "'  code=$" + ev.code.toString(16).toUpperCase());
  } else {
    api.println("KEY " + ev.key.d + "  code=$" + ev.code.toString(16).toUpperCase());
  }
};
