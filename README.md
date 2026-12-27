# Whalyn

在**有道词典笔 A7S** 上跑的 AI 聊天小程序（Falcon miniapp 容器，QuickJS，屏幕 640×172 横屏）。

- 笔自己直连 OpenAI 兼容接口（默认 DeepSeek），不需要电脑转发
- 聊天记录、收藏、用量、日志都存在笔上
- 支持 markdown 渲染（标题、粗体、列表、表格、代码块、LaTeX 公式等）
- 支持联网搜索（`search_web` + `read_url` 两个工具，模型自己决定要不要搜）
- 单文件 `src/app.js`，用 `qjsc` 编成 QuickJS 字节码
- 当前版本：0.1.0-beta
- 源码：https://github.com/Tyenlzv/Whalyn

> 个人项目，非官方，与有道无关。构建时要自己指定 appid（`APPID` 环境变量），仓库不自带；请使用你有权使用的 appid。

## 仓库里有什么

```
src/app.js        主程序（单文件）
build.py          构建 + 打包
jsapi/            自编 libjsapi_bridge.so 的 C 源码（Fetch.fetch / FetchStream）
assets/           图标源图（自绘：搜索/思考/侧栏/收藏星标）
LICENSES/         第三方许可全文（Apache-2.0）
```

下面这些**不在仓库里**，是笔上的原文件，请从自己的设备上取；本仓库也不提供成品 `.amr`：

| 需要的文件 | 从哪来 |
|---|---|
| `libs/libjsapi_bridge.so` | 用 `cd jsapi && sh build.sh` 编出来（需要 arm-linux-gnueabihf-gcc），拷进 `libs/` |
| `libs/libjsapi_lookup_*.so`、`libs/libbusiness_lookup_*.so` | 你设备上自带的词典/业务库（路径以你的设备为准） |
| `prebuilt/base-ead3b900.bin`、`base-ead3b900.js.bin`、`base-page-df31b632.bin`、`base-page-df31b632.js.bin` | 笔上自带的页面文件，原样拷进 `prebuilt/` |
| `tools/qjsc` | QuickJS 2020-07-05 的编译器（**关闭 bignum**），用 `QJSC=路径` 指定 |

## 前提

- 有道词典笔 A7S（`miniapp` 容器：glibc 2.33、ARMv7、QuickJS 2020-07-05、JS 字节码版本 0x01）；其它型号没试过
- 已开启 adb（笔上是 Linux）
- 构建需要：Python 3、`qjsc`（QuickJS 2020-07-05，**关闭 bignum** 编译，不然字节码版本是 2）

## 构建

```sh
export APPID=你的16位appid   # 必须；仓库不再内置 appid
python3 build.py            # qjsc 默认找 ../tools/qjsc，也可以 QJSC=路径 指定
```

- `build.py` 用 `qjsc -m -c` 把 `src/app.js` 编成 `app.js.bin`，再打成 `<appid>.amr`
- 版本号改 `build.py` 里的 `VERSION`，会归档到 `releases/whalyn-v<版本>.amr`
- `libs/` 里的 so 和 `prebuilt/` 里的基础页面 bin 会原样打进包

## 安装

```sh
export APPID=你的16位appid
P=/userdisk/secondary/miniapp/data/mini_app/pkg/$APPID
adb push whalyn-v0.1.0-beta.amr /tmp/whalyn.amr
adb shell "unzip -o /tmp/whalyn.amr -d $P/a"     # 必须解到 a/，容器读的是 a/
adb shell "md5sum $P/a/app.js.bin"              # 和 release 里写的 md5 对上再启动
adb shell "miniapp_cli start $APPID main"
```

注意：

- **别用 `miniapp_cli install`**（它会删 `b/`、只解一部分）
- `start` 只是切前台：换了包要杀掉 `miniapp` 进程（`kill -9 $(pidof miniapp)`，守护进程约 9 秒拉起）再 `start`，否则内存里还是旧字节码
- `b/` 是可选的副本（同步一份也行，容器只看 `a/`）

## 依赖与许可证

- 本项目代码：MIT（见 `LICENSE`）
- `jsapi/`（`libjsapi_bridge.so` 的源码）：MIT
- 第三方：QuickJS（MIT）、libcurl（curl）、Feather Icons（MIT）、Material Icons（Apache-2.0，见 `LICENSES/Apache-2.0.txt`）；其余内嵌图标自绘；每日一句走 hitokoto 的公开 API（不打包句子数据）——详见 `THIRD_PARTY_NOTICES.md`
- 不带任何有道的专有数据（字典词库等）

## 参考与致谢

- 交互上的参考：RikkaHub（搜索工具的流程、余额缓存的做法等）、小P老师（笔上 richtext 的调法）
- 图标：Feather Icons（MIT，消息操作、输入页开关图标）；Material Icons（Apache-2.0，聊天建议灯泡）；其余（搜索、思考、侧栏、收藏星标等）自绘
- 每日一句：hitokoto API（https://hitokoto.cn）
- 运行时：QuickJS（MIT）、libcurl

## License

本项目代码以 MIT 许可发布，见 `LICENSE`。第三方组件和图标许可见 `THIRD_PARTY_NOTICES.md`，Apache-2.0 全文在 `LICENSES/Apache-2.0.txt`。

## 其它文件

- `CHANGELOG.md` 版本记录
- `CONTRIBUTING.md` 参与贡献
- `CODE_OF_CONDUCT.md` 行为准则
- `SECURITY.md` 安全问题的报告方式
- `THIRD_PARTY_NOTICES.md` 第三方许可声明

## 已知限制

- 不能用 `h('text')` 嵌套 `h('text')`（Falcon 会黑屏）
- 长句 `text` 不自己折行，纯文本气泡靠 `wrapText()` 手折；markdown 走原生 `richtext`，自己折行
- 图片（`![alt](url)`）目前不加载，统一显示成灰字占位 `[图: alt]`（避免大图把界面卡死；异步抓图还没做）
- 链接只显示成蓝字，不能点
- `setTimeout` 在这个容器里不稳，轮询用 `setInterval`
- `Object.assign` 在笔上不可用，兼容写法用逐字段赋值
