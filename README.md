# NodeMCU PC

以 ESP8266 **NodeMCU** 直接驅動 **VGA（8 色）** 與 **PS/2 鍵盤** 的復古 PC 硬體設計——**純硬體精修版（穩定第一・最少元件）**。

## 線上檢視（GitHub Pages）

- 入口頁：<https://yl01inve.github.io/nodmcu_pc/>
- 網頁模擬器：<https://yl01inve.github.io/nodmcu_pc/simulator.html>
- 硬體設計書：<https://yl01inve.github.io/nodmcu_pc/hardwaredesign.html>

## 網頁模擬器（`simulator.html`）

純 HTML/JS、離線可行的硬體模擬器，嚴格依硬體設計書逐腳模擬：

- **螢幕**：VGA 320×240、40×15 文字模式、**8 色**（3-bit 電阻 DAC：GPIO13/14/15 = R/G/B），
  含 H/V 同步（GPIO5/4）與掃描光束視覺化。
- **虛擬鍵盤（模擬硬體 PS/2 內鍵盤）**：以真正的 **PS/2 Set-2 協定**（start / 8 data / 奇同位 / stop，
  CLK 下降緣取樣）逐位元送進 ESP8266，走 CLK=GPIO0 / DATA=GPIO2。可用滑鼠或電腦鍵盤輸入。
- **狀態面板**：即時顯示腳位準位、PS/2 匯流排 CLK/DATA、RX 狀態、最後掃描碼。
- **韌體上傳 / 燒錄**：可拖放或選擇 `.js` 韌體即時燒錄到模擬的 ESP8266 並接管畫面；
  內建範例見 [`firmware/`](firmware/)（`hello` / `colorbars` / `typewriter` / `bounce` / **`ddfighter`**）。
- **DDFIGHTER 1**：格鬥遊戲（雙截龍對決）**原生移植**版——把 NES 原作的 CHR／nametable／metasprite
  與遊戲邏輯改成 JS 直寫 `api.fb`，非模擬器疊模擬器。詳見 [`firmware/README.md`](firmware/README.md)。

驗證截圖見 [`screenshots/`](screenshots/)（Playwright 逐項上傳韌體確認功能正常）。

> 經 git 查證，本 repo 僅含硬體文件，**並無任何韌體／示範程式**；模擬器內附的文字模式 monitor
> 與內建 flash 檔案系統屬模擬器的一部分，用來驅動這套硬體。

## 說明

核心思路：把所有「會拖垮穩定度」的東西拿掉——I²C 擴充晶片、SD 卡、多餘位準轉換、會打架的開機腳——
只留「NodeMCU 直接驅動」的必要路徑；儲存改用內建 flash（硬體上＝0 元件）。

| 子系統 | 做法 | 為什麼穩 |
|--------|------|----------|
| 顯示 | 3-bit DAC（8 色）+ 獨立 H/V 同步，5 支 GPIO 直推 | 不經擴充晶片，訊號路徑最短 |
| 鍵盤 | PS/2 直連 GPIO（中斷腳），BSS138 位準轉換 | 避開 I²C 延遲，開機腳閒置即 HIGH |
| 滑鼠 | 選配（預設不裝） | 核心先求穩 |
| 儲存 | 內建 flash，不裝 SD | 少一組 SPI／位準轉換／卡座 |
| 供電 | 僅 USB 5V，板載 LDO | 單一電源、無回灌問題 |

核心 BOM 僅 7 項（約 9 個實體零件）：NodeMCU、DE-15 母座、270Ω ×3、Mini-DIN 6 母座、
4 路 BSS138 模組、470µF 電容、100nF 電容。

詳細腳位映射、BOM、接線表、電源與佈局要點請見 [硬體設計書](hardwaredesign.html)。

## 檔案

- [`simulator.html`](simulator.html) — 網頁模擬器（VGA 8 色 + PS/2 鍵盤 + 韌體上傳，純 HTML+JS，離線可用）
- [`firmware/`](firmware/) — 範例韌體與 API 說明（`*.fw.js`）
- [`screenshots/`](screenshots/) — 驗證截圖
- [`hardwaredesign.html`](hardwaredesign.html) — 硬體設計書（純硬體精修版，純 HTML+JS，無圖片）
- [`index.html`](index.html) — 入口頁
