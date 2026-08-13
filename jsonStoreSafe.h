#pragma once

#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QDebug>

// jsonStoreSafe.h —— 关键 JSON 配置文件（如 systemParameter.json）的崩溃安全读写工具。
//
// 解决的问题：原写法 QFile::open(QIODevice::WriteOnly) 一打开就把目标文件截断为 0 字节，
// 旧内容在写入新内容前就丢失；若进程在 open() 与 write() 完成之间崩溃，文件会被清空。
//
// 设计：
//   - 写：先把当前有效内容备份到 path+".bak"，再用 QSaveFile 原子替换（写临时文件，成功后才原子覆盖目标）。
//         崩溃在写入过程中时目标文件保持原样，.bak 也保持上一份好的内容。
//   - 读：path 为空/损坏时自动从 path+".bak" 恢复（并写回 path），再失败返回空（调用方原有解析逻辑会 return -1）。
//
// header-only，无需改 CMakeLists/wafer.pro，include 即可。

// 写入（原子 + 备份）。成功返回 true。
inline bool jsonStoreSafeWrite(const QString& path, const QJsonDocument& doc)
{
    const QByteArray bytes = doc.toJson(QJsonDocument::Indented);
    const QString bak = path + ".bak";

    // 1. 仅当当前文件是有效 JSON 时才备份（避免把垃圾/空文件覆盖掉好的 .bak）
    {
        QFile cur(path);
        if (cur.exists() && cur.open(QIODevice::ReadOnly)) {
            const QByteArray curBytes = cur.readAll();
            cur.close();
            QJsonParseError pe;
            if (!curBytes.isEmpty()
                && QJsonDocument::fromJson(curBytes, &pe).error == QJsonParseError::NoError) {
                // 用 QSaveFile 原子替换 .bak：commit() 走 MoveFileEx(REPLACE_EXISTING)，
                // .bak 始终是「上一份好的」或「新一份好的」，绝不会出现丢失/半截。
                QSaveFile baksf(bak);
                if (baksf.open(QIODevice::WriteOnly)) {
                    if (baksf.write(curBytes) != curBytes.size()) {
                        baksf.cancelWriting();
                        qWarning() << "[jsonStoreSafe] backup write failed:" << bak << baksf.errorString();
                    } else if (!baksf.commit()) {
                        qWarning() << "[jsonStoreSafe] backup commit failed:" << bak << baksf.errorString();
                    }
                } else {
                    qWarning() << "[jsonStoreSafe] backup open failed:" << bak << baksf.errorString();
                }
            }
        }
    }

    // 2. 原子写：写临时文件 -> commit() 成功后才原子替换目标文件
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly)) {
        qWarning() << "[jsonStoreSafe] open failed:" << path << sf.errorString();
        return false;
    }
    if (sf.write(bytes) != bytes.size()) {
        sf.cancelWriting();
        qWarning() << "[jsonStoreSafe] write failed:" << path << sf.errorString();
        return false;
    }
    if (!sf.commit()) {
        qWarning() << "[jsonStoreSafe] commit failed:" << path << sf.errorString();
        return false;
    }
    return true;
}

// 读取（带 .bak 自愈）。返回有效 JSON 的原始字节；path 与 .bak 都无效时返回空 QByteArray。
inline QByteArray jsonStoreSafeRead(const QString& path)
{
    const QString bak = path + ".bak";

    // 读取并校验为有效 JSON。corrupted 输出：文件存在但内容为空或非有效 JSON。
    // 文件不存在时保持 corrupted=false，由调用方静默按首次运行处理。
    auto tryReadValid = [](const QString& p, bool* corrupted) -> QByteArray {
        if (corrupted) { *corrupted = false; }
        QFile f(p);
        if (!f.exists()) {
            return {};
        }
        if (!f.open(QIODevice::ReadOnly)) {
            if (corrupted) { *corrupted = true; }
            return {};
        }
        QByteArray b = f.readAll();
        f.close();
        if (b.isEmpty()) {
            if (corrupted) { *corrupted = true; }
            return {};
        }
        QJsonParseError pe;
        QJsonDocument::fromJson(b, &pe);
        if (pe.error != QJsonParseError::NoError) {
            if (corrupted) { *corrupted = true; }
            return {};
        }
        return b;
    };

    bool mainCorrupted = false;
    const QByteArray bytes = tryReadValid(path, &mainCorrupted);
    if (!bytes.isEmpty()) {
        return bytes;
    }

    // path 为空/损坏 -> 从 .bak 恢复主文件；用 QSaveFile 原子写回，.bak 保留不删
    bool bakCorrupted = false;
    const QByteArray bakBytes = tryReadValid(bak, &bakCorrupted);
    if (!bakBytes.isEmpty()) {
        if (mainCorrupted) {
            qWarning() << "[jsonStoreSafe] main file invalid, restoring from" << bak;
        }
        QSaveFile sf(path);
        if (sf.open(QIODevice::WriteOnly)) {
            if (sf.write(bakBytes) != bakBytes.size() || !sf.commit()) {
                qWarning() << "[jsonStoreSafe] restore failed:" << path << sf.errorString();
            }
        } else {
            qWarning() << "[jsonStoreSafe] restore open failed:" << path << sf.errorString();
        }
        return bakBytes;
    }

    if (mainCorrupted || bakCorrupted) {
        qWarning() << "[jsonStoreSafe] no valid config at" << path << "or" << bak;
    }
    return {};
}
