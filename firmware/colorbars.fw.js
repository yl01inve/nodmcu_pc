// colorbars.fw.js — 8 色條測試圖 + 掃描線
// 展示 3-bit 電阻 DAC 的 8 種顏色與全螢幕繪圖。
api.onFrame = function (t) {
  api.fill(0);
  // 八條色條 (R | G<<1 | B<<2)：黑 紅 綠 黃 藍 洋紅 青 白
  var w = api.sw / 8;
  for (var i = 0; i < 8; i++) {
    api.rect(i * w, 0, w, api.sh - 20, i);
  }
  // 掃描光棒
  var x = Math.floor((t / 4) % api.sw);
  api.rect(x, 0, 2, api.sh - 20, 7);
  api.rect((x + api.sw / 2) % api.sw, 0, 2, api.sh - 20, 0);
  // 標題
  api.rect(0, api.sh - 18, api.sw, 18, 0);
  api.text(2, api.sh - 16, "8-COLOR BARS  press keys", 7);
};
api.onKey = function (ev) { /* 這個範例不需要按鍵 */ };
