# 第三方许可声明

Whalyn 本体按 MIT 许可发布（见 `LICENSE`）。仓库里还包含或用到下面这些第三方作品，
它们各自的许可以这里为准。

## QuickJS — `jsapi/include/quickjs/quickjs.h`

- 许可：MIT
- 版权：Copyright (c) 2017-2020 Fabrice Bellard、Charlie Gordon
- 该头文件开头带着完整的许可声明。

## Feather Icons — `src/app.js` 内嵌的部分图标

- 位置：`ICON_EDIT`（edit-2）、`ICON_DEL`（trash-2）、`ICON_MORE`（more-horizontal），以及 `ICON_BACK_ON/OFF`（chevron-left）、`ICON_UNDO_ON/OFF`（rotate-ccw）、`ICON_NET_ON/OFF`（globe）、`ICON_SCAN_ON/OFF`（maximize）、`ICON_SEND_ON/OFF`（arrow-up）
- 许可：MIT
- 版权：Copyright (c) 2013-2023 Cole Bemis
- https://github.com/feathericons/feather

## Material Icons — `src/app.js` 内嵌的聊天建议灯泡

- 位置：`ICON_IDEA_ON`、`ICON_IDEA_OFF`（lightbulb）
- 许可：Apache License 2.0（全文见 `LICENSES/Apache-2.0.txt`）
- 版权：Copyright Google LLC
- https://github.com/google/material-design-icons

## 自绘图标

`assets/` 下的源图（`ic_search.png`、`ic_think.png`、`nav/*.png`）与 `src/app.js` 里其余内嵌图标（`ICON_SEARCH`、`ICON_THINK`、`ICON_NAV_*`、`ICON_ARROW_DOWN`、`ICON_BACK`、`ICON_UNDO`、`ICON_NET`、`ICON_SCAN`、`ICON_SEND`、`ICON_STAR_*`）为项目自绘，不来自第三方图标库。

## hitokoto 语句接口 — 每日一句

- 接口：https://v1.hitokoto.cn/
- 用法：应用运行时按天请求一次（**不打包句子数据**）；按一言的说明，这种接口调用方式不受其语句库 AGPL 协议影响
- 感谢：https://hitokoto.cn

## libcurl

- 许可：curl license
- 运行时用设备系统自带的 `libcurl.so`，不在本仓库内分发。
