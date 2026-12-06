/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH OpenSSL-Exception
 */
#pragma once

#include <QStringList>

#include <atomic>
#include <string>
#include <string_view>

namespace deskflow::osxFileTransfer {

bool configured();
std::string offer(const QStringList &paths, const std::atomic_bool &stop);
bool isOffer(std::string_view data);
QStringList receive(std::string_view data, const std::atomic_bool &stop);
void removeStaged(const QStringList &paths);

} // namespace deskflow::osxFileTransfer
