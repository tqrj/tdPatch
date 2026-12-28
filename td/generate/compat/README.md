# Layer 237 普通云消息接收兼容

`history.tl` 保存 118 个接收候选和一个在两个父字段中复用的行声明。每组列出固定提交、源文件路径及 SHA-256，每条声明标注上游行号和观测层号。Android 的两条过渡声明按所列版本的 Java `readParams` 转写，注释中的 237 表示读取器版本。该表不包含请求方法、只用于请求的旧编号或客户端本地缓存。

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

Desktop 同层发行差异、移动端源码补充及早期按钮以表中每组链接为准。同一编号仅新增 `true` 位不增加字节，沿用现版读取。旧行 `77608b83` 在普通键盘中依然是普通行，在内联键盘中读取内联按钮。缺少 flags 的旧键盘按原顺序读取。不能用统一的编号替换解决这两种差异。

## 生成和验证

在仓库根运行以下命令。原生 CMake 目标也会自动执行生成器。交叉构建沿用主机构建的 `prepare_cross_compiling`。历史声明已随源码固定，构建和运行均无需下载。

```sh
python3 td/generate/compat/generate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target tl_generate_common
cmake --build build --target tdjson test-patches --parallel 3
ctest --test-dir build -R '^test-patches$' --output-on-failure
```

可用 `--out 目录` 再生成一次并与 `td/generate/auto/td/telegram/telegram_api_legacy.*` 逐字节比较。只提交声明、转换规则和独立样本。生成器把现行表与历史字段按名字和类型匹配，按旧表顺序逐一读取字段，保持旧存在位条件和向量元素类型，再为当前模型设置对应的存在位。只在预期类型的现版分派未命中时处理旧编号。协议错误仍交给原解析器，整包边界由调用方的 `fetch_end` 检查。

每个业务文件用独立的 `*.json` 选择历史编号。八位小写十六进制键对应现行 TL 构造器名，按钮可另指定 `action`。同一旧编号按不同父类型转换时可以写规则数组。未匹配的旧字段或缺少必填字段会使生成失败，需要通过 `convert` 指定同目录的 C++ 片段明确处理。片段在读完整个旧对象之后运行。已匹配的字段移到 `res->字段_` 或 `action->字段_`，其他字段保存在 `old.字段_`。特殊语义应根据旧格式实际提供的证据处理，不能用缺失字段推断成功。

原生样本放在 `test/compat/*.cpp`，新增文件后重新运行 CMake 配置。使用独立编排的字节和现有 RPC 读取器，核对字段、后续对象和整包结尾。键盘样本同时覆盖 223 的无样式网址按钮、228 的可选样式、Android 过渡布局、错位行、畸形向量、截断和多余尾部。
