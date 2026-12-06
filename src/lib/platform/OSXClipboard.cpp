/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2004 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/OSXClipboard.h"

#include "arch/ArchException.h"
#include "base/Log.h"
#include "platform/ClipboardFiles.h"
#include "platform/OSXClipboardBMPConverter.h"
#include "platform/OSXClipboardHTMLConverter.h"
#include "platform/OSXClipboardTextConverter.h"
#include "platform/OSXClipboardUTF16Converter.h"
#include "platform/OSXClipboardUTF8Converter.h"
#include "platform/OSXFileTransfer.h"

#include <QUrl>

#include <chrono>
#include <cstdint>
#include <utility>

//
// OSXClipboard
//

OSXClipboard::OSXClipboard() : m_time(0), m_pboard(nullptr)
{
  m_converters.push_back(new OSXClipboardHTMLConverter);
  m_converters.push_back(new OSXClipboardBMPConverter);
  m_converters.push_back(new OSXClipboardUTF8Converter);
  m_converters.push_back(new OSXClipboardUTF16Converter);
  m_converters.push_back(new OSXClipboardTextConverter);

  OSStatus createErr = PasteboardCreate(kPasteboardClipboard, &m_pboard);
  if (createErr != noErr) {
    LOG_WARN("failed to create clipboard reference: error %i", createErr);
    LOG_ERR("unable to connect to pasteboard, clipboard sharing disabled", createErr);
    m_pboard = nullptr;
    return;
  }

  OSStatus syncErr = PasteboardSynchronize(m_pboard);
  if (syncErr != noErr) {
    LOG_WARN("failed to syncronize clipboard: error %i", syncErr);
  }
}

OSXClipboard::~OSXClipboard()
{
  m_offerStop = true;
  m_downloadStop = true;
  clearConverters();
  if (m_pboard)
    CFRelease(m_pboard);
}

bool OSXClipboard::empty()
{
  LOG_DEBUG("emptying clipboard");
  if (m_pboard == nullptr)
    return false;

  OSStatus err = PasteboardClear(m_pboard);
  if (err != noErr) {
    LOG_WARN("failed to clear clipboard: error %i", err);
    return false;
  }

  return true;
}

void OSXClipboard::invalidateOffer()
{
  m_offerStop = true;
  m_offerAttempted = false;
  m_offer.clear();
}

void OSXClipboard::setSharingEnabled(bool enabled)
{
  if (m_sharingEnabled == enabled)
    return;

  m_sharingEnabled = enabled;
  ++m_generation;
  invalidateOffer();
  m_downloadStop = true;
  m_requestedDownload.reset();
  m_nativeChanged = enabled;
}

void OSXClipboard::observeChange()
{
  if (m_pboard && (PasteboardSynchronize(m_pboard) & kPasteboardModified)) {
    ++m_generation;
    invalidateOffer();
    m_downloadStop = true;
    m_nativeChanged = true;
    m_publishedDownload.clear();
    m_requestedDownload.reset();
    m_ignoreOwnFileClipboard = false;
  }
}

bool OSXClipboard::synchronize()
{
  using namespace std::chrono_literals;
  observeChange();
  if (m_downloadTask.valid() && m_downloadTask.wait_for(0s) == std::future_status::ready) {
    auto paths = m_downloadTask.get();
    if (m_downloadGeneration == m_generation && m_requestedDownload == m_currentDownload && !paths.isEmpty()) {
      if (empty()) {
        m_publishedDownload.clear();
        if (addFiles(paths)) {
          m_publishedDownload = m_currentDownload;
          m_ignoreOwnFileClipboard = true;
          deskflow::osxFileTransfer::removeStaged(m_previousPaths);
          m_previousPaths = std::move(m_publishedPaths);
          m_publishedPaths = std::exchange(paths, {});
        } else {
          // Remove partially published URLs before deleting their staged files.
          empty();
        }
        PasteboardSynchronize(m_pboard);
        m_nativeChanged = false;
      }
    }
    deskflow::osxFileTransfer::removeStaged(paths);
    if (m_requestedDownload == m_currentDownload)
      m_requestedDownload.reset();
  }

  if (m_requestedDownload && !m_downloadTask.valid()) {
    m_currentDownload = *m_requestedDownload;
    m_downloadGeneration = m_generation;
    m_downloadStop = false;
    m_downloadTask = std::async(
        std::launch::async, deskflow::osxFileTransfer::receive, m_currentDownload, std::cref(m_downloadStop)
    );
  }

  if (m_offerTask.valid() && m_offerTask.wait_for(0s) == std::future_status::ready) {
    auto offer = m_offerTask.get();
    if (m_offerGeneration == m_generation) {
      m_offer = std::move(offer);
      if (!m_offer.empty())
        return true;
    } else if (!m_ignoreOwnFileClipboard && has(Format::Files)) {
      // The replacement clipboard may be waiting for the worker slot.
      prepareOffer();
    }
  }
  if (std::exchange(m_nativeChanged, false) && m_sharingEnabled) {
    if (deskflow::osxFileTransfer::configured() && has(Format::Files)) {
      prepareOffer();
      return false;
    }
    return true;
  }
  return false;
}

void OSXClipboard::prepareOffer()
{
  if (!m_sharingEnabled || m_offerAttempted || m_offerTask.valid() || m_requestedDownload)
    return;

  m_offerAttempted = true;
  m_offerGeneration = m_generation;
  auto paths = filePaths();
  if (!paths.isEmpty()) {
    m_offerStop = false;
    m_offerTask =
        std::async(std::launch::async, deskflow::osxFileTransfer::offer, std::move(paths), std::cref(m_offerStop));
  } else
    LOG_WARN("no usable Finder file URLs in the clipboard");
}

bool OSXClipboard::copyTo(IClipboard *destination)
{
  observeChange();
  if (!m_sharingEnabled || m_ignoreOwnFileClipboard || m_requestedDownload)
    return false;
  if (!deskflow::osxFileTransfer::configured() || !has(Format::Files))
    return IClipboard::copy(destination, this);

  prepareOffer();
  if (m_offer.empty())
    return false;

  // A file clipboard advertises the file only. Finder's auxiliary formats must
  // not consume the clipboard message budget needed by the offer.
  if (!destination->open(getTime()))
    return false;
  const bool cleared = destination->empty();
  if (cleared)
    destination->add(Format::Files, m_offer);
  destination->close();
  return cleared;
}

void OSXClipboard::copyFrom(const IClipboard *source)
{
  observeChange();
  if (!m_sharingEnabled || !source->open(source->getTime()))
    return;
  const auto files = source->has(Format::Files) ? source->get(Format::Files) : std::string{};
  source->close();
  if (deskflow::osxFileTransfer::isOffer(files)) {
    if (m_requestedDownload == files)
      return;

    ++m_generation;
    invalidateOffer();
    m_downloadStop = true;
    m_nativeChanged = false;
    if (files != m_publishedDownload)
      m_requestedDownload = files;
    else
      m_requestedDownload.reset();
    return;
  }

  ++m_generation;
  invalidateOffer();
  m_downloadStop = true;
  m_publishedDownload.clear();
  m_requestedDownload.reset();
  m_ignoreOwnFileClipboard = false;
  IClipboard::copy(this, source);
}

bool OSXClipboard::addFiles(const QStringList &paths)
{
  for (qsizetype index = 0; index < paths.size(); ++index) {
    const auto url = QUrl::fromLocalFile(paths[index]).toEncoded();
    auto bytes = CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8 *>(url.constData()), url.size());
    if (!bytes)
      return false;
    const auto item = reinterpret_cast<PasteboardItemID>(static_cast<std::uintptr_t>(index + 1));
    const auto status =
        PasteboardPutItemFlavor(m_pboard, item, CFSTR("public.file-url"), bytes, kPasteboardFlavorNoFlags);
    CFRelease(bytes);
    if (status != noErr) {
      LOG_WARN("unable to publish file URL to the macOS clipboard: %d", status);
      return false;
    }
  }
  return !paths.isEmpty();
}

void OSXClipboard::add(Format format, const std::string &data)
{
  if (m_pboard == nullptr)
    return;

  if (format == Format::Files) {
    if (!deskflow::osxFileTransfer::isOffer(data))
      addFiles(deskflow::clipboardFiles::stage(data));
    return;
  }

  LOG_DEBUG("add %d bytes to clipboard format: %d", data.size(), format);
  if (format == IClipboard::Format::Text) {
    LOG_DEBUG("format of data to be added to clipboard was kText");
  } else if (format == IClipboard::Format::Bitmap) {
    LOG_DEBUG("format of data to be added to clipboard was kBitmap");
  } else if (format == IClipboard::Format::HTML) {
    LOG_DEBUG("format of data to be added to clipboard was kHTML");
  }

  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {

    IOSXClipboardConverter *converter = *index;

    // skip converters for other formats
    if (converter->getFormat() == format) {
      std::string osXData = converter->fromIClipboard(data);
      CFStringRef flavorType = converter->getOSXFormat();
      CFDataRef dataRef = CFDataCreate(kCFAllocatorDefault, (uint8_t *)osXData.data(), osXData.size());
      PasteboardItemID itemID = 0;

      if (dataRef) {
        PasteboardPutItemFlavor(m_pboard, itemID, flavorType, dataRef, kPasteboardFlavorNoFlags);

        CFRelease(dataRef);
        LOG_DEBUG("added %d bytes to clipboard format: %d", data.size(), format);
      }
    }
  }
}

bool OSXClipboard::open(Time time) const
{
  if (m_pboard == nullptr)
    return false;

  LOG_DEBUG("opening clipboard");
  m_time = time;
  return true;
}

void OSXClipboard::close() const
{
  LOG_DEBUG("closing clipboard");
  /* not needed */
}

IClipboard::Time OSXClipboard::getTime() const
{
  return m_time;
}

bool OSXClipboard::has(Format format) const
{
  if (m_pboard == nullptr)
    return false;

  PasteboardItemID item;
  if (format == Format::Files) {
    ItemCount count = 0;
    if (PasteboardGetItemCount(m_pboard, &count) != noErr || count > 8192)
      return false;

    for (ItemCount index = 1; index <= count; ++index) {
      PasteboardFlavorFlags flags;
      if (PasteboardGetItemIdentifier(m_pboard, index, &item) == noErr &&
          PasteboardGetItemFlavorFlags(m_pboard, item, CFSTR("public.file-url"), &flags) == noErr)
        return true;
    }
    return false;
  }

  if (PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr)
    return false;

  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    IOSXClipboardConverter *converter = *index;
    if (converter->getFormat() == format) {
      PasteboardFlavorFlags flags;
      CFStringRef type = converter->getOSXFormat();

      OSStatus res;

      if ((res = PasteboardGetItemFlavorFlags(m_pboard, item, type, &flags)) == noErr) {
        return true;
      }
    }
  }

  return false;
}

QStringList OSXClipboard::filePaths() const
{
  PasteboardItemID item;
  ItemCount count = 0;
  if (PasteboardGetItemCount(m_pboard, &count) != noErr || count > 8192)
    return {};

  QStringList paths;
  for (ItemCount index = 1; index <= count; ++index) {
    CFDataRef bytes = nullptr;
    if (PasteboardGetItemIdentifier(m_pboard, index, &item) != noErr)
      return {};
    PasteboardFlavorFlags flags;
    if (PasteboardGetItemFlavorFlags(m_pboard, item, CFSTR("public.file-url"), &flags) != noErr)
      continue;
    if (PasteboardCopyItemFlavorData(m_pboard, item, CFSTR("public.file-url"), &bytes) != noErr)
      return {};
    if (CFDataGetLength(bytes) > 16384) {
      CFRelease(bytes);
      return {};
    }

    const auto url = QUrl::fromEncoded(
        QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(bytes)), CFDataGetLength(bytes)), QUrl::StrictMode
    );
    CFRelease(bytes);
    if (!url.isValid() || !url.isLocalFile() || !url.host().isEmpty())
      return {};
    paths.append(url.toLocalFile());
  }
  return paths;
}

std::string OSXClipboard::get(Format format) const
{
  CFStringRef type;
  PasteboardItemID item;
  std::string result;

  if (m_pboard == nullptr)
    return result;

  if (format == Format::Files)
    return deskflow::clipboardFiles::pack(filePaths());

  if (PasteboardGetItemIdentifier(m_pboard, 1, &item) != noErr)
    return result;

  // find the converter for the first clipboard format we can handle
  IOSXClipboardConverter *converter = nullptr;
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    converter = *index;

    PasteboardFlavorFlags flags;
    type = converter->getOSXFormat();

    if (converter->getFormat() == format && PasteboardGetItemFlavorFlags(m_pboard, item, type, &flags) == noErr) {
      break;
    }
    converter = nullptr;
  }

  // if no converter then we don't recognize any formats
  if (converter == nullptr) {
    LOG_DEBUG("unable to find converter for data");
    return result;
  }

  // get the clipboard data.
  CFDataRef buffer = nullptr;
  try {
    OSStatus err = PasteboardCopyItemFlavorData(m_pboard, item, type, &buffer);

    if (err != noErr) {
      throw err;
    }

    result = std::string((char *)CFDataGetBytePtr(buffer), CFDataGetLength(buffer));
  } catch (OSStatus err) {
    LOG_DEBUG("exception thrown in OSXClipboard::get MacError (%d)", err);
  } catch (...) {
    LOG_DEBUG("unknown exception in OSXClipboard::get");
    RETHROW_THREADEXCEPTION
  }

  if (buffer != nullptr)
    CFRelease(buffer);

  return converter->toIClipboard(result);
}

void OSXClipboard::clearConverters()
{
  if (m_pboard == nullptr)
    return;

  for (ConverterList::iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    delete *index;
  }
  m_converters.clear();
}
