# NodeMCU PC 範例韌體

這些 `.fw.js` 檔可透過模擬器 `simulator.html` 的「韌體上傳 / 燒錄」面板
（拖放、選擇檔案，或範例下拉選單）即時燒錄到模擬的 ESP8266 執行。

## 韌體 API

上傳的韌體是一段 JavaScript，載入時會被呼叫並傳入一個 `api` 物件。
韌體可設定下列（全部選用）函式：

| 函式 | 時機 |
|------|------|
| `api.onReset()` | 韌體剛燒錄完成時呼叫一次 |
| `api.onKey(ev)` | 收到 PS/2 按鍵事件時呼叫 |
| `api.onFrame(t)` | 每個畫面更新時呼叫（動畫用，`t` 為模擬毫秒） |

`ev` 欄位：`make`（true=按下, false=放開）、`ch`（字元，可能為 `"\n"` `"\b"` `"\t"` 或 `null`）、
`code`（Set-2 位元組）、`key`（原始鍵物件）、`shift`、`caps`、`ext`。

## 畫面 API（`api`）

| 方法 | 說明 |
|------|------|
| `api.cols` / `api.rows` | 文字欄列數（40 / 15） |
| `api.sw` / `api.sh` | 像素尺寸（320 / 240） |
| `api.fb` | 整張畫面的像素緩衝（`Uint8Array`，長度 `sw*sh`，索引 `y*sw+x`，值為顏色 0-7）。直接寫入可做高解析繪圖。 |
| `api.setColor(c)` | 設定終端顏色 0-7 |
| `api.cls()` | 清除終端文字緩衝 |
| `api.print(s)` / `api.println(s)` | 輸出文字（`println` 會換行，自動折行） |
| `api.text(x,y,s,c)` | 在像素座標 (x,y) 畫字（8x16 點陣） |
| `api.pixel(x,y,c)` | 畫單點 |
| `api.rect(x,y,w,h,c)` | 填色矩形 |
| `api.line(x0,y0,x1,y1,c)` | 畫線 |
| `api.fill(c)` | 整畫面填色（圖形模式用） |
| `api.millis()` | 模擬毫秒 |

## 顏色（3-bit DAC：R | G<<1 | B<<2）

`0` 黑、`1` 紅、`2` 綠、`3` 黃、`4` 藍、`5` 洋紅、`6` 青、`7` 白。

## 範例

- `hello.fw.js` — 開機問候，並把每個按鍵的掃描碼印出來。
- `colorbars.fw.js` — 8 色條測試圖 + 掃描光棒。
- `typewriter.fw.js` — 終端打字機（含 Shift/Caps 大小寫、Backspace、Enter）。
- `bounce.fw.js` — 彈跳動畫，按鍵換色。
- `ddfighter.fw.js` — **DDFIGHTER 1**（雙截龍對決）格鬥遊戲原生移植版（見下方）。

## DDFIGHTER 1（`ddfighter.fw.js`）

將 YuLiangSun 的 NES 遊戲 **DDFIGHTER1**（GPL-3.0）**原生移植**到本硬體——不是模擬器疊模擬器，
而是把原作的 CHR 圖像、nametable、metasprite 與 6502 遊戲邏輯改寫為 JavaScript，
直接寫入 `api.fb` 以 320×240 / 8 色繪製。

- 4 名角色（BILLY / JIMMY / WILLIAMS / ROWPER）× 4 張場地，3 種模式（1P vs CPU / 1P vs 2P / CPU vs CPU）。
- 完整招式：輕拳、重拳、下段、刺拳、掃腿、氣功波、突進、摔技、跳躍攻擊、氣滿大絕；
  上/下段防禦、格擋、擊倒、氣條、KO、回合與勝場判定。

操作（PS/2 鍵盤）：

| 玩家 | 方向 | A | B | START | SELECT |
|------|------|---|---|-------|--------|
| 1P | 方向鍵 | `Z` | `X` | `Enter` | `Shift` |
| 2P | `W A S D` | `U` | `O` | `P` | `H` |
