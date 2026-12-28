# Layer 237 普通云消息接收兼容

`history.tl` 保存 118 个接收候选和一个在两个父字段中复用的行声明。19 份来源各自列出固定提交、源文件路径及 SHA-256，每条声明标注上游行号和观测层号。Android 的两条过渡声明按所列版本的 Java `readParams` 转写，注释中的 237 表示读取器版本。该表不包含请求方法、只用于请求的旧编号或客户端本地缓存。

| 对照层 | 协议来源及提交 |
|---|---|
| 223、224、225 | tdlib/td 的 8b005a6ec7、6f8eb8e899、7e3361e5a4 |
| 226 | telegramdesktop/tdesktop 的 5c5bacaf41 |
| 227、228、229、230 | tdlib/td 的 5aec5b120e、b768eb2911、98e8620823、105481a3da |
| 231 | telegramdesktop/tdesktop 的 91ed9dbf2004ed5531a94ecc4fe5751e008dc8ed |
| 232、233、234 | tdlib/td 的 d077469f854d315339a7f4fc9576fc1793eeb1c9、562a82abf9、5d2c992b04 |
| 235 | telegramdesktop/tdesktop 的 38dc2f5bb8ddbf4ff94bbbab86147df1b642a581 |
| 236 | tdlib/td 的 c6174a257e |
| 237 | 本仓库 `td/generate/scheme/telegram_api.tl`，与 Desktop 0828b3c12177 核对 |

Desktop 同层发行差异、移动端源码补充及早期按钮以表中每组链接为准。现行表中仍存在的编号仅新增 `true` 位时沿用现版读取。对已移除的编号，选取同号历史声明中有依据的完整 `true` 位集合。新增的位不占字节，未置位时保持为假，未声明的位不转移。下列各组除所列位外，字段名称、顺序及类型完全相同。

| 旧编号 | 较早的声明 | 采用的同号声明 | 新增的 true 位 |
|---|---|---|---|
| `58747131` | TDLib 8b005a6ec7 L1252 | Desktop 9f57a82c75 L1229，与 Android 4a0740dc2a TLRPC.java L34834–34855 一致 | flags.6–9，开放答案、禁改投、随机排序、截止前隐藏结果。没有 hash |
| `85f0a9cd` | TDLib 562a82abf9 L2027 | iOS df323318d4 L2008 | flags.17，链上出售。该布局没有最低金额 |
| `d49f34c6` | TDLib 105481a3da L130 | iOS d058343559 L104 | flags2.21，in_news。该布局没有置顶消息编号 |

旧行 `77608b83` 在普通键盘中依然是普通行，在内联键盘中读取内联按钮。缺少 flags 的旧键盘按原顺序读取。普通行的向量中若遇到历史表中类型为 `KeyboardButton`、只有内联转换的 22 个动作，按登记的布局完整读取并校验，再仅移除无法表示的按钮。普通行不接收现版或过渡版 `KeyboardInlineButton`。独立返回按钮的 RPC 仍须返回可表示的普通按钮。

## 生成和验证

生成器需要构建主机提供 Python 3.6 或更高的 3.x 版本。CMake 配置时校验解释器，可传 `-DTD_COMPAT_PYTHON=/path/to/python3` 指定。请在仓库根运行以下命令。原生 CMake 目标也会自动执行生成器。交叉构建沿用主机构建的 `prepare_cross_compiling`。历史声明已随源码固定，构建和运行均无需下载。

```sh
python3 td/generate/compat/generate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target tl_generate_common
cmake --build build --target tdjson test-patches --parallel 3
ctest --test-dir build -R '^test-patches$' --output-on-failure
```

可用 `--out 目录` 再生成一次并与 `td/generate/auto/td/telegram/telegram_api_legacy.*` 逐字节比较。只提交声明、转换规则和独立样本。生成器把现行表与历史字段按名字和类型匹配，按旧表顺序逐一读取字段，保持旧存在位条件和向量元素类型，再为当前模型设置对应的存在位。只在预期类型的现版分派未命中时处理旧编号。协议错误仍交给原解析器，整包边界由调用方的 `fetch_end` 检查。

每个业务文件用独立的 `*.json` 选择历史编号。八位小写十六进制键对应现行 TL 构造器名，按钮可另指定 `action`。同一旧编号按不同父类型转换时可以写规则数组。未匹配的旧字段或缺少必填字段会使生成失败，需要通过 `convert` 指定同目录的 C++ 片段明确处理。仅在转换到 `inlineButtonTypeDisabled` 且没有 `convert` 时可用 `discard` 逐个列出读完后不保留的动作参数。投票忽略 `quiz`，选择对象忽略 `button_id`、`peer_type` 和 `max_quantity`，输入型选择还忽略三个资料请求位，小程序忽略 `url`。未列出的旧字段仍须匹配。片段在读完整个旧对象之后运行。已匹配的字段移到 `res->字段_` 或 `action->字段_`，其他字段保存在 `old.字段_`。特殊语义应根据旧格式实际提供的证据处理，不能用缺失字段推断成功。

原生样本放在 `test/compat/*.cpp`，新增文件后重新运行 CMake 配置。使用独立编排的字节和现有 RPC 读取器，核对字段、后续对象和整包结尾。键盘样本同时覆盖 223 的无样式网址按钮、228 的可选样式、Android 过渡布局、错位行、畸形向量、截断和多余尾部。
