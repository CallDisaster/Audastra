# 声明

Required Notice: Copyright (c) 2026 CallDisaster. Audastra.

本项目依据 PolyForm Noncommercial License 1.0.0 以 source-available 形式提供，不采用 OSI 批准的开源许可证。

## 用本软件制作的地图（附加许可）

以下英文为正式文本，中文为说明。

> Additional Permission for Works Made With the Software
>
> In addition to the permissions granted by the PolyForm Noncommercial License
> 1.0.0, the licensor grants you permission to use the software, modified or
> unmodified, for any purpose, including commercial purposes, to create, edit,
> test, and save Warcraft III maps, campaigns, AI scripts, and related content
> ("your works"), and to publish, distribute, and sell your works and earn
> revenue from them. Code or data that the software writes into your works
> (such as generated or compiled scripts) may be distributed as part of your
> works under the same permission. The licensor claims no rights in your works
> merely because they were made with the software.
>
> This permission does not allow you to sell, rent, sublicense for a fee, or
> otherwise commercially distribute the software itself or any modified
> version of it, to offer it or its features as a paid service, or to include
> it in a commercial product. Those uses require a separate written license
> from the licensor.

说明：

- 用 Audastra 做地图、改地图、存地图，地图怎么发布、是否收费、是否在平台上售卖道具，都由地图作者决定，不需要另外授权；编辑器生成或编译进地图的脚本也随地图一起使用。
- 不允许在未经作者许可的情况下出售或出租编辑器本身（含修改版）、把编辑器或它的功能做成收费服务、或者打包进商业产品。这些用途请按 [COMMERCIAL-LICENSE.md](COMMERCIAL-LICENSE.md) 联系作者。
- 编辑器本身的源码、修改和再分发仍按 PolyForm Noncommercial 1.0.0 执行。

编辑器编译时包含同一作者的共享渲染核心 War3RenderCore。核心单独以 GNU GPL v3 提供，并附依 GPLv3 第 7 条给出的附加许可：允许把核心与 Audastra（含修改版）组合后分发，分发组合程序时须同时提供核心与所用 Audastra 部分的源码。核心部分仍适用 GPLv3，Audastra 其余部分仍适用本仓库协议。条款原文见核心仓库的 `COPYRIGHT.md`。

运行库与编辑器渲染部分（如 `src/Render/WarVKLighting/` 的光照核心）中标明来自 WarVK 的代码取自同一作者的 WarVK 项目。WarVK 以 GNU GPL v3 提供，作者以版权人身份另行授权 Audastra 在本仓库协议下使用其持有版权的部分（条款原文见 WarVK 仓库的 `LICENSE-AUDASTRA.md`）；WarVK 中的第三方组件不在此列，仍按各自原许可。这些文件在文件头注明来源。

Warcraft、Warcraft III、World Editor 及相关名称和资源归其各自权利人所有。本项目是独立开发的兼容性工具，未获得 Blizzard Entertainment 的认可或背书。

本仓库不得包含 Warcraft III 游戏数据、私有地图、YDWE 二进制文件、加密密钥或其他专有资源。
