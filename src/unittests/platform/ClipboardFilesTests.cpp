/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "base/Log.h"
#include "deskflow/Clipboard.h"
#include "platform/ClipboardFiles.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

using namespace deskflow::clipboardFiles;

class ClipboardFilesTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void roundTrip()
  {
    QTemporaryDir source;
    QVERIFY(source.isValid());
    QVERIFY(QDir(source.path()).mkpath("Folder/Empty"));
    const QByteArray contents("a\0b", 3);
    QFile file(source.filePath("Folder/文件.bin"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(contents), contents.size());
    file.close();

    const auto folder = source.filePath("Folder");
    const auto urls = QUrl::fromLocalFile(folder).toEncoded() + "\r\n";
    const auto archive = fromUriList(urls.toStdString());
    QVERIFY(!archive.empty());
    Clipboard outgoing;
    QVERIFY(outgoing.open(1));
    outgoing.add(IClipboard::Format::Files, archive);
    outgoing.add(IClipboard::Format::Text, "clipboard text");
    outgoing.close();

    Clipboard incoming;
    incoming.unmarshall(outgoing.marshall(), 2);
    QVERIFY(incoming.open(2));
    QCOMPARE(incoming.get(IClipboard::Format::Text), "clipboard text");
    const auto paths = stage(incoming.get(IClipboard::Format::Files));
    incoming.close();
    QCOMPARE(paths.size(), 1);
    QCOMPARE(QFileInfo(paths.first()).fileName(), QStringLiteral("Folder"));
    QVERIFY(QFileInfo(paths.first() + "/Empty").isDir());

    QFile copy(paths.first() + "/文件.bin");
    QVERIFY(copy.open(QIODevice::ReadOnly));
    QCOMPARE(copy.readAll(), contents);
    QCOMPARE(stage(archive), paths);
    QVERIFY(toUriList(archive, true).starts_with("copy\nfile:"));
  }

  void streamsLargeFileAndRemovesIncompleteOutput()
  {
    QTemporaryDir source;
    QTemporaryDir destination;
    QVERIFY(source.isValid());
    QVERIFY(destination.isValid());
    constexpr qint64 size = 65 * 1024 * 1024;
    QFile file(source.filePath("large.bin"));
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.resize(size - 1));
    QVERIFY(file.seek(size - 1));
    QCOMPARE(file.write("x"), 1);
    QVERIFY(file.flush());

    QFile bundle(source.filePath("bundle"));
    QVERIFY(bundle.open(QIODevice::ReadWrite));
    qint64 written = 0;
    QVERIFY(writeBundle({file.fileName()}, bundle, [&written](qint64 bytes) {
      written += bytes;
      return true;
    }));
    QCOMPARE(written, size);
    QVERIFY(bundle.flush());
    QVERIFY(bundle.seek(0));
    QVERIFY(extractBundle(bundle, destination.path(), [](qint64) { return false; }).isEmpty());
    const QDir dir(destination.path());
    QVERIFY(dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());

    QVERIFY(bundle.seek(0));
    qint64 received = 0;
    const auto paths = extractBundle(bundle, destination.path(), [&received](qint64 bytes) {
      received += bytes;
      return true;
    });
    QCOMPARE(received, size);
    QCOMPARE(paths.size(), 1);
    QFile copy(paths.first());
    QVERIFY(copy.open(QIODevice::ReadOnly));
    QCOMPARE(copy.size(), size);
    QVERIFY(file.seek(0));
    QCryptographicHash expected(QCryptographicHash::Sha256);
    QCryptographicHash actual(QCryptographicHash::Sha256);
    QVERIFY(expected.addData(&file));
    QVERIFY(actual.addData(&copy));
    QCOMPARE(actual.result(), expected.result());

    QVERIFY(bundle.resize(bundle.size() - 1));
    QVERIFY(bundle.seek(0));
    QVERIFY(extractBundle(bundle, destination.path()).isEmpty());
    QCOMPARE(dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
  }

  void rejectsMalformedBundles()
  {
    QTemporaryDir source;
    QVERIFY(source.isValid());
    QFile file(source.filePath("abcd"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("text"), 4);
    file.close();

    auto archive = pack({file.fileName()});
    QVERIFY(!archive.empty());
    auto traversal = archive;
    const auto offset = traversal.find("abcd");
    QVERIFY(offset != std::string::npos);
    traversal.replace(offset, 4, "../x");
    QVERIFY(stage(traversal).isEmpty());
    archive.pop_back();
    QVERIFY(stage(archive).isEmpty());
    QVERIFY(fromUriList("file://remote.example/path\r\n").empty());
  }

private:
  Log m_log;
};

QTEST_GUILESS_MAIN(ClipboardFilesTests)
#include "ClipboardFilesTests.moc"
