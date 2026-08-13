// test_jsonStoreSafe.cpp —— jsonStoreSafe.hpp（纯 C++17 版）功能测试。
//
// 编译运行：
//   g++ -std=c++17 -Wall -Wextra -I. -Irapidjson/include test_jsonStoreSafe.cpp -o test_jsonStoreSafe.exe
//   test_jsonStoreSafe.exe
//
// 退出码：0 = 全部通过；非 0 = 存在失败（stderr/stdout 打印原因）。

#include "jsonStoreSafe.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#endif

namespace fs = std::filesystem;

static int g_failures = 0;

#define CHECK(cond, msg)                                                              \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::printf("FAIL: %s (line %d)\n", msg, __LINE__);                       \
            ++g_failures;                                                             \
        }                                                                             \
    } while (0)

// 用 ofstream(fs::path) 写原始字节：中文路径走 Windows 宽字符 API，
// 不能再用 std::fopen（ANSI 编码打不开中文目录）。
static void writeRaw(const std::string& path, const std::string& data)
{
    std::ofstream ofs(fs::path(path), std::ios::binary | std::ios::trunc);
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

static void removeAll(const std::string& path)
{
    fs::remove_all(path);
}

static void checkNoTempLeftovers(const fs::path& dir)
{
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (name.find(".tmp.") != std::string::npos) {
            std::printf("FAIL: temp leftover: %s\n", name.c_str());
            ++g_failures;
        }
    }
}

int main(int argc, char** argv)
{
#ifdef _WIN32
    // cmd 默认 GBK 码页，程序输出是 UTF-8；切到 UTF-8 避免中文乱码
    SetConsoleOutputCP(CP_UTF8);
#endif

    // 默认保留测试 json 文件；--clean 跑完清理
    const bool clean = argc > 1 && std::string(argv[1]) == "--clean";

    // 测试文件放在当前目录（exe 所在文件夹），不用系统临时目录
    const fs::path root = "jsonStoreSafe_test_测试";
    removeAll(root.string());
    fs::create_directories(root);

    const std::string path = (root / "systemParameter.json").string();
    const std::string bak = path + ".bak";

    // ---- 1. 正常写读 ----
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"a\":1,\"s\":\"中文\"}"), "write valid");
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "{\"a\":1,\"s\":\"中文\"}", "read back identical");
    // 首次写后不应有 .bak（无旧内容可备份）
    CHECK(!fs::exists(bak), "no bak after first write");

    // ---- 2. 第二次写建立 .bak；损坏主文件 -> 恢复上一版 ----
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"a\":2}"), "second write");
    CHECK(fs::exists(bak), "bak created by second write");
    writeRaw(path, "garbage");
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "{\"a\":1,\"s\":\"中文\"}", "restore prev version from bak");
    CHECK(fs::exists(bak), "bak preserved after restore");

    // ---- 3. 非法 JSON 输入 -> 拒写，磁盘内容不变 ----
    const std::string before = jsonstorer::jsonStoreSafeRead(path);
    CHECK(!jsonstorer::jsonStoreSafeWrite(path, "not json"), "reject invalid input");
    CHECK(jsonstorer::jsonStoreSafeRead(path) == before, "disk unchanged after rejected write");

    // ---- 4. 放宽类型：数组/标量/嵌套合法 JSON 均接受 ----
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "[1,2,3]"), "accept array");
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "[1,2,3]", "read array");
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "42"), "accept scalar");
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"nested\":{\"deep\":[true,null]}}"), "accept nested");

    // ---- 5. 尾随垃圾 -> 判损坏（严格模式，不设 kParseStopWhenDoneFlag） ----
    writeRaw(path, "{\"a\":1} xyz");
    // .bak 目前是步骤 4 的 "42"（4.4 写入 nested 时备份的旧内容）
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "42", "trailing garbage -> restore from bak");

    // ---- 6. UTF-8 BOM -> 自动剥除 ----
    writeRaw(path, std::string("\xEF\xBB\xBF", 3) + "{\"bom\":1}");
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "{\"bom\":1}", "BOM stripped on read");
    // 带 BOM 的文件作为"旧内容"也能被备份
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"after\":2}"), "write over BOM file");
    CHECK(fs::exists(bak) && jsonstorer::jsonStoreSafeRead(bak) == "{\"bom\":1}", "BOM file backed up");

    // ---- 7. 双缺失（首次运行）-> 空串，静默无警告 ----
    removeAll(root.string());
    fs::create_directories(root);
    CHECK(jsonstorer::jsonStoreSafeRead(path).empty(), "empty when both missing");

    // ---- 8. 空文件 = 损坏 -> 从 .bak 恢复 ----
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"x\":1}"), "write for empty-file test");
    CHECK(jsonstorer::jsonStoreSafeWrite(path, "{\"x\":2}"), "write again for bak");
    writeRaw(path, "");  // 0 字节
    CHECK(jsonstorer::jsonStoreSafeRead(path) == "{\"x\":1}", "empty file -> restore from bak");

    // ---- 9. 成功写后无 .tmp.* 残留 ----
    checkNoTempLeftovers(root);

    if (clean) {
        removeAll(root.string());
    }
    if (g_failures == 0) {
        std::printf("ALL PASS\n");
    } else {
        std::printf("%d FAILURE(S)\n", g_failures);
    }
#ifdef _WIN32
    // 双击运行时暂停看结果；stdin 被重定向（管道/CI）时自动跳过
    if (_isatty(_fileno(stdin))) {
        std::printf("Press Enter to exit...");
        std::cin.get();
    }
#endif
    return g_failures == 0 ? 0 : 1;
}
