# jsonStoreSafe — JSON 配置文件崩溃安全读写工具

关键 JSON 配置文件（如 `systemParameter.json`）的崩溃安全读写脚手架。
header-only，无需改构建脚本，include 即可用。

## 文件清单

| 文件 | 说明 |
|---|---|
| `jsonStoreSafe.h` | **Qt 版**。依赖 Qt Core（`QFile`/`QSaveFile`/`QJsonDocument`）。读写以 `QJsonDocument` 为单位。 |
| `jsonStoreSafe.hpp` | **纯 C++17 版**，无 Qt 依赖。依赖 rapidjson（header-only）。读写以 `std::string` 为单位。 |
| `rapidjson/` | rapidjson v1.1.0 源码（仅用头文件，`rapidjson/include`）。 |
| `test_jsonStoreSafe.cpp` | 纯 C++ 版功能测试，零依赖，g++ 直接编。 |

## 崩溃安全语义（两版一致）

- **写**：先把当前文件的有效内容备份到 `path + ".bak"`（原子替换），
  再写临时文件 → flush/fsync → 原子替换目标文件。
  崩溃在写入过程中时：目标文件保持原样，`.bak` 保持上一份好的内容。
- **读**：`path` 为空/损坏时自动从 `.bak` 恢复（原子写回），再失败返回空
  （Qt 版返回空 `QByteArray`，纯 C++ 版返回空串，调用方原有解析逻辑处理）。
- **备份条件**：当前文件是**任意有效 JSON**（对象/数组/标量）才备份，
  避免垃圾/空文件覆盖掉好的 `.bak`。放宽后兼容数组型配置。
- **BOM**：读入时统一剥除 UTF-8 BOM（`EF BB BF`），与 Qt `QJsonDocument` 行为一致。
- **首次运行**：文件不存在时静默返回空，不刷警告日志。
- **损坏检测**：存在但内容不是有效 JSON 时，`qWarning`/`stderr` 打印并走 `.bak` 自愈。

## Qt 版用法（jsonStoreSafe.h）

```cpp
#include "jsonStoreSafe.h"

// 写
QJsonObject obj;
obj["a"] = 1;
if (jsonStoreSafeWrite("systemParameter.json", QJsonDocument(obj))) {
    // 成功：目标文件已原子替换，.bak 为上一份
}

// 读（自动 .bak 自愈，返回有效 JSON 原始字节）
QByteArray bytes = jsonStoreSafeRead("systemParameter.json");
QJsonDocument doc = QJsonDocument::fromJson(bytes);
if (doc.isObject()) { /* ... */ }
```

## 纯 C++ 版用法（jsonStoreSafe.hpp）

编译需加 rapidjson 头文件路径：

```text
g++ ... -Irapidjson/include
# 或 CMake: target_include_directories(<tgt> PRIVATE rapidjson/include)
```

```cpp
#include "jsonStoreSafe.hpp"

// 序列化用 rapidjson（SAX 写出）
rapidjson::StringBuffer buf;
rapidjson::Writer<rapidjson::StringBuffer> w(buf);
w.StartObject();
w.Key("a"); w.Uint(1);
w.EndObject();

// 写：非法 JSON 输入会被拒写（返回 false）
if (jsonstorer::jsonStoreSafeWrite("systemParameter.json", buf.GetString())) {
    // 成功
}

// 读：失败返回空串
std::string s = jsonstorer::jsonStoreSafeRead("systemParameter.json");
rapidjson::Document doc;
if (!s.empty() && !doc.Parse(s.c_str()).HasParseError()) {
    // 解析使用
}
```

## 两版差异

| 维度 | Qt 版 `jsonStoreSafe.h` | 纯 C++ 版 `jsonStoreSafe.hpp` |
|---|---|---|
| 依赖 | Qt Core | rapidjson + C++17 `<filesystem>` |
| 数据单位 | `QJsonDocument` / `QByteArray` | `std::string`（UTF-8） |
| 序列化 | `toJson(Indented)` 人可读 | 调用方自行序列化（建议 rapidjson） |
| 输入校验 | 无（doc 必有效） | **有**：非法 JSON 拒写 |
| 校验实现 | `QJsonDocument::fromJson` 全量解析 | rapidjson **SAX** 纯语法校验，不建 DOM，低分配 |
| 原子写 | `QSaveFile` | 临时文件 + `MoveFileExW`(Win) / `rename`(POSIX) + fsync |
| 落盘刷盘 | QSaveFile 内部 | `_commit`(Win) / `fsync`(POSIX) 显式 |
| 中文路径 | Qt 内部处理 | Windows 走 `MultiByteToWideChar` 显式转 UTF-16 |
| 日志 | `qWarning()` | `stderr` |

## 测试

```text
g++ -std=c++17 -Wall -Wextra -I. -Irapidjson/include test_jsonStoreSafe.cpp -o test_jsonStoreSafe.exe
test_jsonStoreSafe.exe
```

退出码 0 = 全部通过。覆盖场景：正常写读、损坏自愈（恢复上一版）、
`.bak` 保留、非法输入拒写、数组/标量/嵌套 JSON、尾随垃圾判损坏、
UTF-8 BOM 剥除与备份、双缺失静默、空文件判损坏、`.tmp.*` 无残留、中文路径。

## 局限（已知）

- 跨进程并发写：last-writer-wins，`.bak` 与主文件间存在竞态窗口。单进程配置场景安全。
- 写失败时若 `.bak` 更新成功而主文件未更新，`.bak` 等于旧内容，语义仍一致。
- 首次写入（无旧文件）不产生 `.bak`——没有旧内容可保护，符合预期。
- 需要临时文件同目录可写（原子替换的前提）。
