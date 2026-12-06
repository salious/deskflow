/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Chris Rizzitello <sithlord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2011 Nick Bolton
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "OSXClipboardTests.h"

#include "deskflow/Clipboard.h"
#include "platform/OSXClipboard.h"
#include "platform/OSXClipboardUTF8Converter.h"

void OSXClipboardTests::open()
{
  OSXClipboard clipboard;
  QVERIFY(clipboard.open(0));
  QVERIFY(clipboard.empty());
  clipboard.close();
}

void OSXClipboardTests::singleFormat()
{
  using enum IClipboard::Format;

  OSXClipboard clipboard;
  QVERIFY(clipboard.empty());
  clipboard.add(Text, m_testString);
  QVERIFY(clipboard.has(Text));
  QCOMPARE(clipboard.get(Text), m_testString);
}

void OSXClipboardTests::formatConvert_UTF8()
{
  OSXClipboardUTF8Converter converter;
  QCOMPARE(IClipboard::Format::Text, converter.getFormat());
  QCOMPARE(converter.getOSXFormat(), CFSTR("public.utf8-plain-text"));
  QCOMPARE(converter.fromIClipboard("test data\n"), "test data\r");
  QCOMPARE(converter.toIClipboard("test data\r"), "test data\n");
}

void OSXClipboardTests::invalidFileOfferPreservesClipboard()
{
  using enum IClipboard::Format;

  OSXClipboard clipboard;
  QVERIFY(clipboard.empty());
  clipboard.add(Text, m_testString);
  clipboard.synchronize();

  clipboard.setSharingEnabled(true);
  Clipboard incoming;
  QVERIFY(incoming.open(1));
  QVERIFY(incoming.empty());
  incoming.add(Files, "Deskflow-SFTP-1:invalid");
  incoming.close();

  clipboard.copyFrom(&incoming);
  QCOMPARE(clipboard.get(Text), m_testString);
  clipboard.synchronize();
  QTest::qWait(50);
  clipboard.synchronize();
  QCOMPARE(clipboard.get(Text), m_testString);
}

void OSXClipboardTests::disabledSharingPreventsClipboardCopies()
{
  using enum IClipboard::Format;

  OSXClipboard clipboard;
  QVERIFY(clipboard.empty());
  clipboard.add(Text, m_testString);
  clipboard.setSharingEnabled(true);
  Clipboard outgoing;
  QVERIFY(clipboard.copyTo(&outgoing));

  clipboard.setSharingEnabled(false);
  QVERIFY(!clipboard.copyTo(&outgoing));
  QVERIFY(!clipboard.synchronize());

  Clipboard incoming;
  QVERIFY(incoming.open(1));
  QVERIFY(incoming.empty());
  incoming.add(Text, "remote replacement");
  incoming.close();
  clipboard.copyFrom(&incoming);
  QCOMPARE(clipboard.get(Text), m_testString);
}

QTEST_MAIN(OSXClipboardTests)
