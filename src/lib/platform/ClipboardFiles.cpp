/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/ClipboardFiles.h"

#include "base/Log.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QUrl>

#include <limits>
#include <mutex>

namespace deskflow::clipboardFiles {
namespace {

constexpr quint32 kMagic = 0x44464631;       // DFF1
constexpr quint32 kStreamMagic = 0x44464632; // DFF2, 64-bit entry sizes
constexpr quint8 kEndOfBundle = 2;
constexpr qint64 kChunkBytes = 64 * 1024;
constexpr qsizetype kMaxBytes = 64 * 1024 * 1024;
constexpr qsizetype kMaxStagedBytes = 512 * 1024 * 1024;
constexpr int kMaxEntries = 8192;
constexpr int kMaxDepth = 64;
constexpr int kMaxPathBytes = 4096;

bool validName(const QString &name)
{
  static const QRegularExpression invalid(QStringLiteral(R"([\\/:*?"<>|\x00-\x1f])"));
  static const QRegularExpression device(
      QStringLiteral(R"(^(CON|PRN|AUX|NUL|COM[0-9¹²³]|LPT[0-9¹²³])$)"), QRegularExpression::CaseInsensitiveOption
  );
  return !name.isEmpty() && name != "." && name != ".." && !name.endsWith('.') && !name.endsWith(' ') &&
         !name.contains(invalid) && !name.contains(QChar::ReplacementCharacter) &&
         !device.match(name.section('.', 0, 0).trimmed()).hasMatch();
}

QString pathKey(const QString &path)
{
  return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool appendEntry(
    const QFileInfo &info, const QString &relative, int depth, int &count, QDataStream &out, bool streaming,
    const ChunkCallback &onChunk
)
{
  const auto path = relative.toUtf8();
  if (++count > kMaxEntries || depth > kMaxDepth || path.size() > kMaxPathBytes || !validName(info.fileName()) ||
      info.isSymLink() || info.isJunction() || (!info.isDir() && !info.isFile()))
    return false;

  QFile file(info.absoluteFilePath());
  if (info.isFile() && !file.open(QIODevice::ReadOnly))
    return false;

  const qint64 size = file.isOpen() ? file.size() : 0;
  if (size < 0 || (!streaming && size > kMaxBytes - out.device()->pos() - 9 - path.size()))
    return false;

  out << quint8(info.isDir()) << quint32(path.size());
  if (streaming)
    out << quint64(size);
  else
    out << quint32(size);
  if (out.writeRawData(path.constData(), path.size()) != path.size())
    return false;

  qint64 remaining = size;
  while (remaining > 0) {
    const auto chunk = file.read(qMin(remaining, kChunkBytes));
    if (chunk.isEmpty() || out.writeRawData(chunk.constData(), chunk.size()) != chunk.size())
      return false;
    remaining -= chunk.size();
    if (onChunk && !onChunk(chunk.size()))
      return false;
  }

  if (info.isDir()) {
    if (!info.isReadable())
      return false;
    QDirIterator children(
        info.absoluteFilePath(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System
    );
    QSet<QString> names;
    while (children.hasNext()) {
      children.next();
      const auto child = children.fileInfo();
      const auto key = pathKey(child.fileName());
      if (names.contains(key) ||
          !appendEntry(child, relative + '/' + child.fileName(), depth + 1, count, out, streaming, onChunk))
        return false;
      names.insert(key);
    }
  }

  return out.status() == QDataStream::Ok;
}

QStringList extract(
    QIODevice &input, const QString &root, qint64 budget, qint64 &cost, bool streaming, const ChunkCallback &onChunk
)
{
  QDataStream in(&input);
  quint32 magic = 0;
  in >> magic;
  if (magic != (streaming ? kStreamMagic : kMagic))
    return {};

  QSet<QString> directories;
  QSet<QString> paths;
  QStringList roots;
  int count = 0;
  while (!in.atEnd()) {
    quint8 directory = 0;
    quint32 pathSize = 0;
    quint64 size = 0;
    in >> directory;
    if (streaming && directory == kEndOfBundle)
      return in.atEnd() ? roots : QStringList{};
    in >> pathSize;
    if (streaming) {
      in >> size;
    } else {
      quint32 legacySize = 0;
      in >> legacySize;
      size = legacySize;
    }
    const auto available = input.bytesAvailable();
    if (in.status() != QDataStream::Ok || directory > 1 || (directory && size != 0) || !pathSize ||
        pathSize > kMaxPathBytes || available < pathSize || size > quint64(available - pathSize) ||
        ++count > kMaxEntries)
      return {};

    QByteArray rawPath(pathSize, Qt::Uninitialized);
    if (in.readRawData(rawPath.data(), pathSize) != pathSize)
      return {};
    const auto relative = QString::fromUtf8(rawPath);
    const auto parts = relative.split('/');
    if (parts.size() > kMaxDepth || relative.toUtf8() != rawPath)
      return {};
    for (const auto &part : parts) {
      if (!validName(part))
        return {};
    }

    const auto key = pathKey(relative);
    const auto slash = relative.lastIndexOf('/');
    if (paths.contains(key) || (slash >= 0 && !directories.contains(relative.left(slash))))
      return {};
    paths.insert(key);

    constexpr qint64 entryCost = 4096;
    if (budget - cost < entryCost || size > quint64(budget - cost - entryCost))
      return {};
    cost += entryCost + qint64(size);

    const auto path = root + '/' + relative;
    if (directory) {
      if (!QDir().mkdir(path))
        return {};
      directories.insert(relative);
    } else {
      QFile file(path);
      if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return {};
      qint64 remaining = qint64(size);
      while (remaining > 0) {
        const auto chunk = input.read(qMin(remaining, kChunkBytes));
        if (chunk.isEmpty() || file.write(chunk) != chunk.size())
          return {};
        remaining -= chunk.size();
        if (onChunk && !onChunk(chunk.size()))
          return {};
      }
      if (!file.flush())
        return {};
    }

    if (slash < 0)
      roots.append(path);
  }
  return streaming ? QStringList{} : roots;
}

bool writeFiles(const QStringList &paths, QIODevice &output, bool streaming, const ChunkCallback &onChunk)
{
  if (paths.isEmpty())
    return false;

  QDataStream out(&output);
  out << (streaming ? kStreamMagic : kMagic);
  QSet<QString> names;
  int count = 0;
  for (const auto &path : paths) {
    const QFileInfo info(QDir::cleanPath(path));
    const auto name = info.fileName();
    const auto key = pathKey(name);
    if (!info.isAbsolute() || info.absoluteFilePath().startsWith("//") || names.contains(key) ||
        !appendEntry(info, name, 1, count, out, streaming, onChunk)) {
      return false;
    }
    names.insert(key);
  }
  if (streaming)
    out << kEndOfBundle;
  return out.status() == QDataStream::Ok;
}

} // namespace

bool writeBundle(const QStringList &paths, QIODevice &output, const ChunkCallback &onChunk)
{
  return output.isWritable() && !output.isSequential() && output.size() == 0 && output.pos() == 0 &&
         writeFiles(paths, output, true, onChunk);
}

QStringList extractBundle(QIODevice &input, const QString &destination, const ChunkCallback &onChunk)
{
  if (!input.isReadable() || input.isSequential())
    return {};

  QTemporaryDir transfer(QDir(destination).filePath(QStringLiteral("deskflow-files-XXXXXX")));
  if (!transfer.isValid())
    return {};

  qint64 cost = 0;
  const auto paths = extract(input, transfer.path(), std::numeric_limits<qint64>::max(), cost, true, onChunk);
  if (!paths.isEmpty())
    transfer.setAutoRemove(false);
  return paths;
}

std::string pack(const QStringList &paths)
{
  QByteArray archive;
  QBuffer output(&archive);
  if (!output.open(QIODevice::WriteOnly) || !writeFiles(paths, output, false, {})) {
    if (!paths.isEmpty())
      LOG_WARN("unable to package clipboard files");
    return {};
  }
  return archive.toStdString();
}

QStringList stage(std::string_view data)
{
  if (data.size() < sizeof(kMagic) || data.size() > kMaxBytes)
    return {};

  static QTemporaryDir storage(QDir::tempPath() + QStringLiteral("/deskflow-clipboard-XXXXXX"));
  static std::mutex mutex;
  static QHash<QByteArray, QStringList> staged;
  static qint64 usedBytes = 0;
  std::scoped_lock lock(mutex);
  if (!storage.isValid())
    return {};

  const auto archive = QByteArray::fromRawData(data.data(), data.size());
  const auto digest = QCryptographicHash::hash(archive, QCryptographicHash::Sha256);
  if (auto existing = staged.constFind(digest); existing != staged.cend())
    return existing.value();

  QTemporaryDir transfer(storage.filePath(QStringLiteral("files-XXXXXX")));
  if (!transfer.isValid())
    return {};

  QBuffer input;
  input.setData(archive);
  input.open(QIODevice::ReadOnly);
  qint64 cost = 0;
  auto paths = extract(input, transfer.path(), kMaxStagedBytes - usedBytes, cost, false, {});
  if (paths.isEmpty()) {
    LOG_WARN("unable to stage clipboard files: invalid bundle or staging limit reached");
    return {};
  }

  usedBytes += cost;
  staged.insert(digest, paths);
  transfer.setAutoRemove(false);
  return paths;
}

std::string fromUriList(std::string_view data, bool gnome)
{
  if (data.size() > kMaxBytes)
    return {};

  if (gnome) {
    const auto end = data.find('\n');
    if (end == std::string_view::npos || (data.substr(0, end) != "copy" && data.substr(0, end) != "cut"))
      return {};
    data.remove_prefix(end + 1);
  }

  QStringList paths;
  for (const auto &line : QByteArray::fromRawData(data.data(), data.size()).split('\n')) {
    const auto uri = line.trimmed();
    if (uri.isEmpty() || uri.startsWith('#'))
      continue;
    const auto url = QUrl::fromEncoded(uri, QUrl::StrictMode);
    if (paths.size() >= kMaxEntries || !url.isValid() || !url.isLocalFile() || !url.host().isEmpty())
      return {};
    paths.append(url.toLocalFile());
  }
  return pack(paths);
}

std::string toUriList(std::string_view data, bool gnome)
{
  const auto paths = stage(data);
  if (paths.isEmpty())
    return {};

  QByteArray uris = gnome ? QByteArrayLiteral("copy\n") : QByteArray();
  for (const auto &path : paths) {
    uris += QUrl::fromLocalFile(path).toEncoded();
    uris += gnome ? "\n" : "\r\n";
  }
  return uris.toStdString();
}

} // namespace deskflow::clipboardFiles
