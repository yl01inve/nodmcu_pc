# NodeMCU PC

以 ESP8266 **NodeMCU** 直接驅動 **VGA（8 色）** 與 **PS/2 鍵盤** 的復古 PC 硬體設計——**純硬體精修版（穩定第一・最少元件）**。

## 線上檢視（GitHub Pages）

- 入口頁：<https://yl01inve.github.io/nodmcu_pc/>
- 硬體設計書：<https://yl01inve.github.io/nodmcu_pc/hardwaredesign.html>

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

- [`hardwaredesign.html`](hardwaredesign.html) — 硬體設計書（純硬體精修版，純 HTML+JS，無圖片）
- [`index.html`](index.html) — 入口頁
