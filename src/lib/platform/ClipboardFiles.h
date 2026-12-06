/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QStringList>

#include <functional>
#include <string>
#include <string_view>

class QIODevice;

namespace deskflow::clipboardFiles {

// Called with the number of file bytes copied by each chunk. Return false to cancel.
using ChunkCallback = std::function<bool(qint64)>;

// Writes to an open, empty, seekable device. Discard the output on failure.
bool writeBundle(const QStringList &paths, QIODevice &output, const ChunkCallback &onChunk = {});
// Reads a complete bundle from an open, seekable device. On success the caller
// owns the staging directory containing the returned paths. Failure removes it.
QStringList extractBundle(QIODevice &input, const QString &destination, const ChunkCallback &onChunk = {});

std::string pack(const QStringList &paths);
QStringList stage(std::string_view data);
std::string fromUriList(std::string_view data, bool gnome = false);
std::string toUriList(std::string_view data, bool gnome = false);

} // namespace deskflow::clipboardFiles
