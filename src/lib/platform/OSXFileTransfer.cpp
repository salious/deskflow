/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH OpenSSL-Exception
 */

#include "platform/OSXFileTransfer.h"

#include "base/Log.h"
#include "platform/ClipboardFiles.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QUuid>

#include <atomic>
#include <memory>

namespace deskflow::osxFileTransfer {
namespace {

constexpr std::string_view kOfferPrefix = "Deskflow-SFTP-1:";
const auto kRemoteDirectory = QStringLiteral(".ssh/tian2-transfer/");
const auto kSpoolDirectory = QStringLiteral(".deskflow-file-transfer/");
const auto kPeer = QStringLiteral("deskflow-file-peer");

QString directory()
{
  return QDir::home().filePath(kRemoteDirectory);
}

QString config()
{
  return QDir(directory()).filePath(QStringLiteral("ssh_config"));
}

class Progress
{
public:
  Progress(const QString &label, const std::atomic_bool &stop) : m_state(std::make_shared<State>()), m_stop(stop)
  {
    QMetaObject::invokeMethod(qApp, [state = m_state, label] {
      auto *dialog = new QProgressDialog(label, QObject::tr("Cancel"), 0, 0);
      dialog->setWindowTitle(QObject::tr("Deskflow file transfer"));
      dialog->setAutoClose(false);
      dialog->setAttribute(Qt::WA_ShowWithoutActivating);
      QObject::connect(dialog, &QProgressDialog::canceled, dialog, [state] { state->canceled = true; });
      state->dialog = dialog;
      dialog->show();
    });
  }

  ~Progress()
  {
    QMetaObject::invokeMethod(qApp, [state = m_state] { delete state->dialog; });
  }

  bool update(qint64 done, qint64 total)
  {
    if (m_stop.load() || m_state->canceled)
      return false;
    if (m_timer.isValid() && m_timer.elapsed() < 150)
      return true;
    m_timer.start();
    QMetaObject::invokeMethod(qApp, [state = m_state, done, total] {
      if (!state->dialog)
        return;
      const auto count = QObject::tr("%1 MiB").arg(done / (1024.0 * 1024), 0, 'f', 1);
      if (total > 0) {
        state->dialog->setRange(0, 1000);
        state->dialog->setValue(int(1000.0 * qMin(done, total) / total));
        state->dialog->setLabelText(QObject::tr("Receiving %1").arg(count));
      } else {
        state->dialog->setLabelText(QObject::tr("Preparing %1").arg(count));
      }
    });
    return !m_state->canceled;
  }

private:
  struct State
  {
    std::atomic_bool canceled = false;
    QProgressDialog *dialog = nullptr;
  };

  std::shared_ptr<State> m_state;
  QElapsedTimer m_timer;
  const std::atomic_bool &m_stop;
};

struct OutgoingBundles
{
  QStringList paths;

  ~OutgoingBundles()
  {
    for (const auto &path : paths)
      QFile::remove(path);
  }
};

} // namespace

bool configured()
{
  return QFileInfo(config()).isFile();
}

bool isOffer(std::string_view data)
{
  return data.starts_with(kOfferPrefix);
}

std::string offer(const QStringList &paths, const std::atomic_bool &stop)
{
  if (stop.load() || !configured() || paths.isEmpty())
    return {};

  static OutgoingBundles outgoing;
  const auto name = QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".dff");
  const auto spool = QDir::home().filePath(kSpoolDirectory);
  if (!QDir().mkpath(spool) ||
      !QFile::setPermissions(spool, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner))
    return {};
  QSaveFile archive(QDir(spool).filePath(name));
  if (!archive.open(QIODevice::WriteOnly) || !archive.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    return {};

  Progress progress(QObject::tr("Preparing files for the other Mac"), stop);
  qint64 prepared = 0;
  if (!clipboardFiles::writeBundle(paths, archive, [&](qint64 bytes) {
        prepared += bytes;
        return progress.update(prepared, 0);
      })) {
    LOG_WARN("unable to prepare the outgoing file clipboard");
    return {};
  }

  const auto size = archive.pos();
  if (!archive.commit())
    return {};

  outgoing.paths.append(archive.fileName());
  if (outgoing.paths.size() > 4)
    QFile::remove(outgoing.paths.takeFirst());

  QFile ready(archive.fileName());
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!ready.open(QIODevice::ReadOnly)) {
    LOG_WARN("unable to open the outgoing file clipboard for verification");
    return {};
  }
  while (!ready.atEnd()) {
    const auto chunk = ready.read(512 * 1024);
    if (chunk.isEmpty() || !progress.update(prepared, 0))
      return {};
    hash.addData(chunk);
  }
  LOG_INFO("Deskflow prepared a file clipboard for SFTP (%lld bytes)", static_cast<long long>(size));
  return std::string(kOfferPrefix) + name.toStdString() + ':' + std::to_string(size) + ':' +
         hash.result().toHex().toStdString();
}

QStringList receive(std::string_view data, const std::atomic_bool &stop)
{
  if (stop.load() || !configured() || !isOffer(data) || data.size() > 160)
    return {};

  static const QRegularExpression pattern(QStringLiteral(
      R"(\A([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\.dff):([0-9]{1,19}):([0-9a-f]{64})\z)"
  ));
  const auto manifest =
      pattern.match(QString::fromUtf8(data.data() + kOfferPrefix.size(), data.size() - kOfferPrefix.size()));
  bool sizeOk = false;
  const auto bytes = manifest.captured(2).toLongLong(&sizeOk);
  if (!manifest.hasMatch() || !sizeOk || bytes < 5)
    return {};

  static QTemporaryDir staging(QDir::temp().filePath(QStringLiteral("deskflow-sftp-XXXXXX")));
  if (!staging.isValid())
    return {};
  QTemporaryDir download(staging.filePath(QStringLiteral("download-XXXXXX")));
  if (!download.isValid() || bytes > QStorageInfo(download.path()).bytesAvailable() / 2)
    return {};

  Progress progress(QObject::tr("Connecting to the other Mac"), stop);
  QProcess sftp;
  sftp.setWorkingDirectory(download.path());
  sftp.start(
      QStringLiteral("/usr/bin/sftp"),
      {QStringLiteral("-F"), config(), QStringLiteral("-oBatchMode=yes"), QStringLiteral("-oStrictHostKeyChecking=yes"),
       QStringLiteral("-oConnectTimeout=8"), QStringLiteral("-b"), QStringLiteral("-"), kPeer}
  );
  if (!sftp.waitForStarted(8000))
    return {};
  const auto batch = QStringLiteral("get %1%2 archive.dff\n").arg(kSpoolDirectory, manifest.captured(1));
  sftp.write(batch.toUtf8());
  sftp.closeWriteChannel();

  const auto localPath = download.filePath(QStringLiteral("archive.dff"));
  QElapsedTimer stall;
  stall.start();
  qint64 lastSize = 0;
  while (!sftp.waitForFinished(100) && sftp.state() != QProcess::NotRunning) {
    const auto received = QFileInfo(localPath).size();
    if (received != lastSize) {
      lastSize = received;
      stall.restart();
    }
    if (received > bytes || stall.elapsed() > 30000 || !progress.update(received, bytes)) {
      sftp.kill();
      sftp.waitForFinished(2000);
      return {};
    }
  }

  QFile archive(localPath);
  if (sftp.exitStatus() != QProcess::NormalExit || sftp.exitCode() != 0 || archive.size() != bytes ||
      !archive.open(QIODevice::ReadOnly)) {
    LOG_WARN("Deskflow could not fetch the file clipboard over SFTP");
    return {};
  }

  QCryptographicHash hash(QCryptographicHash::Sha256);
  while (!archive.atEnd()) {
    const auto chunk = archive.read(512 * 1024);
    if (chunk.isEmpty() || !progress.update(bytes, bytes))
      return {};
    hash.addData(chunk);
  }
  if (hash.result().toHex() != manifest.captured(3).toLatin1() || !archive.seek(0)) {
    LOG_WARN("Deskflow received a file clipboard with an invalid SHA-256");
    return {};
  }

  const auto paths =
      clipboardFiles::extractBundle(archive, staging.path(), [&](qint64) { return progress.update(bytes, bytes); });
  if (!paths.isEmpty())
    LOG_INFO("Deskflow received a file clipboard over SFTP (%lld bytes)", static_cast<long long>(bytes));
  return paths;
}

void removeStaged(const QStringList &paths)
{
  if (!paths.isEmpty())
    QFileInfo(paths.first()).dir().removeRecursively();
}

} // namespace deskflow::osxFileTransfer
