# QcomIris

[English](README.md) | 中文

> [!CAUTION]
> **分发声明：请勿将本项目及其发布文件发布或转载至酷安，严禁使用任何中国的网盘进行分发。**

高通 SM8550 Iris v3 硬件视频编解码内核驱动（`QcomIris.sys`）与 Media Foundation Transform（`WinQcomIrisMft.dll` / `_x86.dll`）。

## 主要功能

- 支持 `H.264`、`HEVC`、`VP9`、`AV1` 硬件解码与 10-bit `HEVC` 硬件编码
- 与 `Adreno740` 对接内核态零拷贝 DMA-BUF，用于 D3D11VA 播放

作为子模块集成于 [SharkyWoA-sheng](https://github.com/SharkyWoA/SharkyWoA-sheng)。

## 许可证

本项目采用 **GNU Affero General Public License v3.0 或更高版本（`AGPL-3.0-or-later`）** 开源，详见 [LICENSE](LICENSE)。
