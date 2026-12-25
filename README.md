# NodeMCU PC

以 ESP8266 **NodeMCU** 直接驅動 **VGA（8 色）** 與 **PS/2 鍵盤** 的復古 PC 硬體設計——**純硬體精修版（穩定第一・最少元件）**。

## 線上檢視（GitHub Pages）

- 入口頁：<https://yl01inve.github.io/nodmcu_pc/>
- 硬體設計書：<https://yl01inve.github.io/nodmcu_pc/hardwaredesign.html>

（網頁模擬器請由**入口頁**開啟，該頁會讓你選擇版本；專案說明這裡就不直接連過去，避免搞混。）

## 網頁模擬器

**嚴格 CPU 層級模擬器**：內建一支 **Xtensa LX106 指令集解譯器**（真實 16/24-bit 機器碼，
無高階取巧），可直接執行**真正的 ESP8266 韌體映像**（`0xE9` 開頭），用來驗證硬體設計書所述的每一支腳。
提供 **WebAssembly 版**（預設、最快）與**離線純 JS 版**；兩者皆由 [入口頁](index.html) 開啟。

- **CPU**：Xtensa LX106 解譯器，含 DRAM/IRAM/ROM/Flash 記憶體映射與映像載入。
- **周邊**：GPIO（含 W1TS/W1TC、ENABLE、輸入）、FRC1/FRC2 計時器、UART0。
- **VGA**：由 GPIO13/14/15（3-bit DAC，**8 色**）+ GPIO5/4（HSYNC/VSYNC）**逐像素**驅動；
  解譯器依真實腳位變化掃出 320×240 畫面，含掃描光束視覺化。
- **PS/2**：虛擬鍵盤以真正的 **PS/2 Set-2 協定**（start / 8 data / 奇同位 / stop，含框間間隙）
  逐位元送進 CLK=GPIO0 / DATA=GPIO2，由**執行中的韌體**輪詢取樣解碼。可用滑鼠或電腦鍵盤輸入。
- **狀態面板**：即時顯示腳位準位（R/G/B、H/V、KB CLK/DATA）、PS/2 匯流排、RX 狀態、最後掃描碼。
- **韌體上傳 / 燒錄**：可拖放或選擇 `.bin` / `.img` **真實映像**即時「燒錄」並執行。
  內建 [`ddfighter.img`](firmware/)（**DDFIGHTER 1 格鬥遊戲**，預設）、`bios.img`（文字終端 BIOS）
  與 `bars.img`（色條）示範；原始碼與建置腳本見 [`firmware/`](firmware/)。

> **DDFIGHTER 1**：移植自 YuLiangSun 的 DDFIGHTER1（GPL-3.0）的格鬥遊戲，編譯成**真實 ESP8266 機器碼**，
> 由 CPU 逐條執行；遊戲先算進 framebuffer，再由 **FRC1 計時器中斷 ISR** 於每條掃描線即時掃出
> （有效 VGA 時序，31.25 kHz / 59.5 Hz），前景主迴圈持續執行遊戲邏輯。操控：方向鍵移動、`Z` 攻擊、
> `X` 踢、`Enter` 開始、`Shift` 選單。第二位玩家（或 `1P vs 2P` 模式）：`W/A/S/D` + `U/O/P/H`。

驗證截圖見 [`screenshots/`](screenshots/)（Playwright 載入映像並以鍵盤輸入確認功能正常）。

> 經 git 查證，本 repo 僅含硬體文件，**並無任何韌體／示範程式**；本目錄的 BIOS／色條韌體
> 與其 C 原始碼屬模擬器的一部分，用來驅動並驗證這套硬體。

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

- [`sim/xtensa.js`](sim/xtensa.js) — Xtensa LX106 指令集解譯器（純 JS 版核心）
- [`sim/esp8266.js`](sim/esp8266.js) — ESP8266 系統（純 JS 版核心）
- [`sim/sim.c`](sim/sim.c) — WebAssembly 版核心（Xtensa + ESP8266，C）
- [`firmware/`](firmware/) — 真實 ESP8266 韌體映像（`*.img`）與 C 原始碼、建置腳本
- [`screenshots/`](screenshots/) — 驗證截圖
- [`hardwaredesign.html`](hardwaredesign.html) — 硬體設計書（純硬體精修版，純 HTML+JS，無圖片）
- [`index.html`](index.html) — 入口頁
