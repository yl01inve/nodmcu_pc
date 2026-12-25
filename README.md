# NodeMCU PC

以 ESP8266 **NodeMCU** 為核心，外接 **VGA (DE-15) 顯示**、**PS/2 鍵盤**、**PS/2 滑鼠** 與 **SD 卡** 的復古 PC 硬體設計。

## 線上檢視

- 入口頁：<https://yl01inve.github.io/nodmcu_pc/>
- 硬體設計（Qwen）：<https://chat.qwen.ai/s/t_de534ce5-bc5b-4996-b8c9-19c9794925f6>

## 說明

因 ESP8266 可用 GPIO 不足，VGA 走原生 GPIO（高速並列 + 電阻網路 DAC），
PS/2 兩組與 SD 卡集中到 **MCP23017 (I²C)** 擴充晶片。

| 周邊 | 介面 | 接法 |
|------|------|------|
| VGA | DE-15 | 6-bit 色 (2R/2G/2B) 電阻 DAC + HSYNC/VSYNC |
| PS/2 鍵盤 | Mini-DIN6 | MCP23017 + 4.7k 上拉 |
| PS/2 滑鼠 | Mini-DIN6 | MCP23017 + 4.7k 上拉 |
| SD 卡 | SPI (3.3V) | MCP23017 軟體 SPI |

詳細腳位、BOM、電源與注意事項請見 [硬體設計（Qwen）](https://chat.qwen.ai/s/t_de534ce5-bc5b-4996-b8c9-19c9794925f6)。

## 檔案

- [`hardwaredesign.html`](hardwaredesign.html) — 自動導向硬體設計（Qwen）
- [`index.html`](index.html) — 入口頁
