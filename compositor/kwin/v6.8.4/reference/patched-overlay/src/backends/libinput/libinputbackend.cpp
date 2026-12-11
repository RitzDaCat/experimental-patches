/*
    SPDX-FileCopyrightText: 2021 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "libinputbackend.h"
#include "connection.h"
#include "device.h"

#include <QSocketNotifier>

namespace KWin
{

LibinputBackend::LibinputBackend(Session *session, QObject *parent)
    : InputBackend(parent)
{
    m_thread.setObjectName(QStringLiteral("libinput-connection"));
    m_thread.start();

    m_connection = LibInput::Connection::create(session);
    m_connection->moveToThread(&m_thread);

    if (m_connection->wakeFd() >= 0) {
        m_wakeNotifier = std::make_unique<QSocketNotifier>(m_connection->wakeFd(), QSocketNotifier::Read, this);
        connect(m_wakeNotifier.get(), &QSocketNotifier::activated, this, [this]() {
            m_connection->processEvents();
        });
    } else {
        connect(m_connection, &LibInput::Connection::eventsRead, this, [this]() {
            m_connection->processEvents();
        }, Qt::QueuedConnection);
    }

    connect(m_connection, &LibInput::Connection::deviceAdded,
            this, &InputBackend::deviceAdded);
    connect(m_connection, &LibInput::Connection::deviceRemoved,
            this, &InputBackend::deviceRemoved);
}

LibinputBackend::~LibinputBackend()
{
    // Notify the main thread about removed input devices. The deviceRemoved() signal cannot
    // be emitted from the connection thread otherwise it will be queued, which we don't want.
    const auto devices = m_connection->devices();
    for (const auto device : devices) {
        Q_EMIT deviceRemoved(device);
    }

    m_wakeNotifier.reset();
    m_connection->deleteLater();
    m_thread.quit();
    m_thread.wait();
}

void LibinputBackend::initialize()
{
    m_connection->setInputConfig(config());
    m_connection->setup();
}

void LibinputBackend::updateScreens()
{
    m_connection->updateScreens();
}

} // namespace KWin

#include "moc_libinputbackend.cpp"
