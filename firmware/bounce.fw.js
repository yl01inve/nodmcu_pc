// bounce.fw.js — 彈跳的 NODMCU 標誌
// 示範 api.onFrame 動畫迴圈 + 按鍵改變顏色。
var x, y, dx, dy, col;
api.onReset = function () {
  x = 20; y = 40; dx = 3; dy = 2; col = 3;
  api.cls();
};
api.onKey = function (ev) {
  if (ev.make) col = (col + 1) & 7;   // 按鍵換顏色
};
api.onFrame = function () {
  api.fill(4);                        // 深藍背景
  x += dx; y += dy;
  if (x <= 0 || x >= api.sw - 48) { dx = -dx; x += dx; }
  if (y <= 0 || y >= api.sh - 16) { dy = -dy; y += dy; }
  api.text(x, y, "NODMCU", col);
  api.text(x, y + 16, "  PC", (col + 4) & 7);
  api.text(2, api.sh - 16, "press a key to change color", 7);
};
