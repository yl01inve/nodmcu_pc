// typewriter.fw.js — 終端打字機
// 示範文字模式輸入：字元即時列印、Backspace、Enter 換行、Shift/Caps 大小寫。
api.onReset = function () {
  api.cls();
  api.setColor(6);
  api.println("=== NODMCU TYPEWRITER ===");
  api.setColor(7);
  api.println("start typing (Enter = newline, Backspace):");
  api.println("");
};

api.onKey = function (ev) {
  if (!ev.make || !ev.ch) return;
  api.setColor(2);
  if (ev.ch === "\n") api.println("");
  else if (ev.ch === "\b") api.println("[BS]");
  else api.print(ev.ch);
};
