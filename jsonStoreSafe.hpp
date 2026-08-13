#pragma once

// jsonStoreSafe.hpp —— 关键 JSON 配置文件的崩溃安全读写工具（纯 C++17，无 Qt 依赖）。
//
// 与 jsonStoreSafe.h（Qt 版）行为等价：
//   - 写：先把当前有效内容备份到 path+".bak"（原子替换），再原子替换目标文件。
//         崩溃在写入过程中时目标文件保持原样，.bak 也保持上一份好的内容。
//   - 读：path 为空/损坏时自动从 path+".bak" 恢复（原子写回），再失败返回空串。
//   - 校验：rapidjson SAX Reader 仅做语法校验，不构建 DOM（低分配、低开销）。
//   - BOM：读入时统一剥 UTF-8 BOM，与 Qt 版 QJsonDocument 行为一致。
//
// 依赖：rapidjson（header-only）。编译时加 -I <rapidjson根目录>/include，
//       即 `#include <rapidjson/reader.h>` 可解析。
//
// 接口（std::string，UTF-8）：
//   bool jsonStoreSafeWrite(const std::string& path, const std::string& json);
//   std::string jsonStoreSafeRead(const std::string& path);   // 失败返回空串
//
// 平台：Windows (MoveFileExW, _wfopen) / POSIX (rename, fsync)。

#include <string>
#include <cstdio>
#include <chrono>
#include <atomic>
#include <filesystem>

#include <rapidjson/reader.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#endif

namespace jsonstorer {

namespace fs = std::filesystem;

// ---------- 内部工具 ----------

// SAX 空 handler：仅消费 token 不建 DOM。BaseReaderHandler 的 Default() 恒返回 true，
// 因此只需继承即可完成纯语法校验（Reader 内部深度栈仍有少量分配）。
struct NullHandler : rapidjson::BaseReaderHandler<rapidjson::UTF8<>, NullHandler> {};

inline bool isValidJson(const std::string& s)
{
    if (s.empty()) {
        return false;
    }
    rapidjson::Reader reader;
    rapidjson::StringStream ss(s.c_str());
    NullHandler handler;
    return reader.Parse<rapidjson::kParseDefaultFlags>(ss, handler).IsError() == false;
}

#ifdef _WIN32
// UTF-8 -> UTF-16LE。失败（非法 UTF-8）返回空串，由调用方按失败处理。
inline std::wstring utf8ToWide(const std::string& s)
{
    if (s.empty()) {
        return {};
    }
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], len);
    return w;
}
#endif

inline std::string makeTempPath(const std::string& target)
{
    static std::atomic<unsigned> counter{0};
    fs::path p(target);
    const unsigned n = counter.fetch_add(1, std::memory_order_relaxed);
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    return (p.parent_path() / (p.filename().string() + ".tmp." + std::to_string(ts) + "." + std::to_string(n))).string();
}

inline void warn(const std::string& msg)
{
    std::fprintf(stderr, "[jsonStoreSafe] %s\n", msg.c_str());
}

inline bool readFile(const std::string& path, std::string& out)
{
    if (!fs::exists(path)) {
        return false;
    }
#ifdef _WIN32
    const std::wstring wpath = utf8ToWide(path);
    if (wpath.empty()) {
        return false;
    }
    FILE* f = _wfopen(wpath.c_str(), L"rb");
#else
    FILE* f = std::fopen(path.c_str(), "rb");
#endif
    if (!f) {
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long len = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    out.resize(len > 0 ? static_cast<size_t>(len) : 0);
    if (len > 0 && std::fread(&out[0], 1, static_cast<size_t>(len), f) != static_cast<size_t>(len)) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    // 剥 UTF-8 BOM（EF BB BF）：rapidjson 不跳 BOM，Qt 版 QJsonDocument 自动剥。
    // 这里统一剥，校验/自愈/返回给调用方的字节全部无 BOM。
    if (out.size() >= 3
        && static_cast<unsigned char>(out[0]) == 0xEF
        && static_cast<unsigned char>(out[1]) == 0xBB
        && static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

inline bool writeFileAndFlush(const std::string& path, const std::string& data)
{
#ifdef _WIN32
    const std::wstring wpath = utf8ToWide(path);
    if (wpath.empty()) {
        return false;
    }
    FILE* f = _wfopen(wpath.c_str(), L"wb");
#else
    FILE* f = std::fopen(path.c_str(), "wb");
#endif
    if (!f) {
        return false;
    }
    bool ok = (std::fwrite(data.data(), 1, data.size(), f) == data.size());
    if (ok && std::fflush(f) != 0) {
        ok = false;
    }
#ifdef _WIN32
    if (ok && _commit(_fileno(f)) != 0) {
        ok = false;
    }
#else
    if (ok && ::fsync(fileno(f)) != 0) {
        ok = false;
    }
#endif
    if (std::fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

inline bool atomicReplace(const std::string& from, const std::string& to)
{
#ifdef _WIN32
    const std::wstring wfrom = utf8ToWide(from);
    const std::wstring wto = utf8ToWide(to);
    if (wfrom.empty() || wto.empty()) {
        return false;
    }
    return ::MoveFileExW(wfrom.c_str(), wto.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return ::rename(from.c_str(), to.c_str()) == 0;
#endif
}

// ---------- 公开接口 ----------

// 写入（原子 + 备份）。成功返回 true。
inline bool jsonStoreSafeWrite(const std::string& path, const std::string& json)
{
    if (!isValidJson(json)) {
        warn("input is not valid JSON: " + path);
        return false;
    }
    const std::string bak = path + ".bak";

    // 1. 仅当当前文件是有效 JSON 时才备份（避免把垃圾/空文件覆盖掉好的 .bak）
    std::string cur;
    if (readFile(path, cur) && isValidJson(cur)) {
        const std::string tmp = makeTempPath(bak);
        if (writeFileAndFlush(tmp, cur)) {
            if (!atomicReplace(tmp, bak)) {
                std::remove(tmp.c_str());
                warn("backup commit failed: " + bak);
            }
        } else {
            std::remove(tmp.c_str());
            warn("backup write failed: " + bak);
        }
    }

    // 2. 原子写：写临时文件 -> flush -> 原子替换目标文件
    const std::string tmp = makeTempPath(path);
    if (!writeFileAndFlush(tmp, json)) {
        std::remove(tmp.c_str());
        warn("write failed: " + path);
        return false;
    }
    if (!atomicReplace(tmp, path)) {
        std::remove(tmp.c_str());
        warn("commit failed: " + path);
        return false;
    }
    return true;
}

// 读取（带 .bak 自愈）。返回有效 JSON 的原始字节；path 与 .bak 都无效时返回空串。
inline std::string jsonStoreSafeRead(const std::string& path)
{
    const std::string bak = path + ".bak";

    std::string cur;
    const bool curRead = readFile(path, cur);
    const bool curOk = curRead && !cur.empty() && isValidJson(cur);
    if (curOk) {
        return cur;
    }

    std::string bakBytes;
    const bool bakRead = readFile(bak, bakBytes);
    const bool bakOk = bakRead && !bakBytes.empty() && isValidJson(bakBytes);
    if (bakOk) {
        if (curRead && !curOk) {
            warn("main file invalid, restoring from " + bak);
        }
        // 原子写回恢复主文件；.bak 保留不删
        const std::string tmp = makeTempPath(path);
        if (writeFileAndFlush(tmp, bakBytes)) {
            if (!atomicReplace(tmp, path)) {
                std::remove(tmp.c_str());
                warn("restore failed: " + path);
            }
        } else {
            std::remove(tmp.c_str());
            warn("restore write failed: " + path);
        }
        return bakBytes;
    }

    if ((curRead && !curOk) || (bakRead && !bakOk)) {
        warn("no valid config at " + path + " or " + bak);
    }
    return {};
}

} // namespace jsonstorer
