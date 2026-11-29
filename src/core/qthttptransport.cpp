/*
 * SPDX-FileCopyrightText: 2026 kio-chomikuj contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qthttptransport.h"

#include <QEventLoop>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

namespace Chomikuj
{

namespace
{

// Give Qt a chance to finish a response normally once Content-Length has been
// received.  Some CDN nodes delay END_STREAM for much longer; after this grace
// period the reply is aborted so the KIO job does not stall.
constexpr int s_completionGraceMs = 250;

QNetworkRequest makeRequest(const HttpRequest &request, bool streaming)
{
    QNetworkRequest networkRequest(request.url);
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                               QNetworkRequest::NoLessSafeRedirectPolicy);

    for (auto it = request.headers.cbegin(); it != request.headers.cend(); ++it) {
        networkRequest.setRawHeader(it.key(), it.value());
    }

    if (streaming && !networkRequest.hasRawHeader("Accept-Encoding")) {
        // Keep Content-Length meaningful for the download progress.
        networkRequest.setRawHeader("Accept-Encoding", "identity");
    }

    return networkRequest;
}

HttpResponse responseFromReply(QNetworkReply *reply, const QByteArray &body, const QString &errorString)
{
    HttpResponse response;
    response.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    response.body = body;
    response.errorString = errorString;

    const auto pairs = reply->rawHeaderPairs();
    for (const auto &pair : pairs) {
        response.headers.insert(pair.first, pair.second);
    }

    if (response.status == 0 && response.errorString.isEmpty() && reply->error() != QNetworkReply::NoError) {
        response.errorString = reply->errorString();
    }
    return response;
}

} // namespace

QtHttpTransport::QtHttpTransport() = default;

HttpResponse QtHttpTransport::send(const HttpRequest &request)
{
    QNetworkRequest networkRequest = makeRequest(request, false);
    QNetworkReply *reply = nullptr;
    if (request.body.isEmpty() && request.method == QByteArrayLiteral("GET")) {
        reply = m_manager.get(networkRequest);
    } else if (request.body.isEmpty() && request.method == QByteArrayLiteral("HEAD")) {
        // Qt 6.11 can keep a sendCustomRequest("HEAD") pending until timeout.
        reply = m_manager.head(networkRequest);
    } else if (request.body.isEmpty() && request.method == QByteArrayLiteral("DELETE")) {
        reply = m_manager.deleteResource(networkRequest);
    } else {
        reply = m_manager.sendCustomRequest(networkRequest, request.method, request.body);
    }

    QEventLoop loop;
    QTimer timer;
    QTimer cancelTimer;
    bool timedOut = false;
    bool cancelledByUser = false;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, reply, [&] {
        timedOut = true;
        reply->abort();
    });
    if (request.cancelled) {
        cancelTimer.setInterval(200);
        QObject::connect(&cancelTimer, &QTimer::timeout, reply, [&] {
            if (request.cancelled()) {
                cancelledByUser = true;
                reply->abort();
            }
        });
        cancelTimer.start();
    }
    if (request.timeoutMs > 0) {
        timer.start(request.timeoutMs);
    }
    loop.exec();
    cancelTimer.stop();

    const QByteArray body = reply->readAll();
    QString errorString;
    if (cancelledByUser) {
        errorString = QStringLiteral("cancelled");
    } else if (timedOut) {
        errorString = QStringLiteral("request timed out");
    } else if (reply->error() != QNetworkReply::NoError
               && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 0) {
        errorString = reply->errorString();
    }

    HttpResponse response = responseFromReply(reply, body, errorString);
    response.requestBodySent = reply->bytesToWrite() == 0;
    delete reply;
    return response;
}

HttpResponse QtHttpTransport::sendStreaming(const HttpRequest &request,
                                            const DataCallback &onData,
                                            const ProgressCallback &onProgress)
{
    QNetworkRequest networkRequest = makeRequest(request, true);
    QNetworkReply *reply = m_manager.get(networkRequest);

    QEventLoop loop;
    QTimer timer;
    QTimer cancelTimer;
    bool timedOut = false;
    bool abortedByCallback = false;
    bool cancelledByUser = false;
    bool completedByLength = false;
    qint64 expectedLength = -1;
    qint64 received = 0;

    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, reply, [&] {
        timedOut = true;
        reply->abort();
    });
    if (request.cancelled) {
        cancelTimer.setInterval(200);
        QObject::connect(&cancelTimer, &QTimer::timeout, reply, [&] {
            if (request.cancelled()) {
                cancelledByUser = true;
                reply->abort();
            }
        });
        cancelTimer.start();
    }

    auto restartTimer = [&] {
        if (request.timeoutMs > 0) {
            timer.start(request.timeoutMs);
        }
    };

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        if (completedByLength) {
            // The declared body is complete.  Ignore anything the broken
            // peer might send beyond Content-Length.
            reply->readAll();
            return;
        }
        const QByteArray data = reply->readAll();
        if (data.isEmpty()) {
            return;
        }
        received += data.size();
        if (expectedLength < 0) {
            bool ok = false;
            const qint64 parsed = reply->rawHeader("Content-Length").toLongLong(&ok);
            if (ok && parsed >= 0) {
                expectedLength = parsed;
            }
        }
        if (onData && !onData(data)) {
            abortedByCallback = true;
            reply->abort();
            return;
        }
        if (onProgress) {
            const QByteArray length = reply->rawHeader("Content-Length");
            const qint64 total = length.isEmpty() ? -1 : length.toLongLong();
            onProgress(received, total);
        }
        // The response body is complete once Content-Length bytes have been
        // received.  Leave the reply alone for a short grace period so Qt can
        // finish it normally and reuse the connection; only abort if the peer
        // keeps the stream open after that.
        if (expectedLength >= 0 && received >= expectedLength) {
            completedByLength = true;
            loop.quit();
            return;
        }
        restartTimer();
    });

    restartTimer();
    loop.exec();
    timer.stop();
    cancelTimer.stop();

    if (completedByLength && !reply->isFinished()) {
        QEventLoop graceLoop;
        QTimer graceTimer;
        graceTimer.setSingleShot(true);
        QObject::connect(reply, &QNetworkReply::finished, &graceLoop, &QEventLoop::quit);
        QObject::connect(&graceTimer, &QTimer::timeout, &graceLoop, &QEventLoop::quit);
        graceTimer.start(s_completionGraceMs);
        graceLoop.exec();
        if (!reply->isFinished()) {
            reply->abort();
        }
    }

    const QByteArray body = reply->readAll();
    if (!body.isEmpty() && !abortedByCallback && !completedByLength) {
        received += body.size();
        if (onData && !onData(body)) {
            abortedByCallback = true;
        }
        if (onProgress) {
            const QByteArray length = reply->rawHeader("Content-Length");
            const qint64 total = length.isEmpty() ? -1 : length.toLongLong();
            onProgress(received, total);
        }
    }

    if (expectedLength < 0) {
        bool ok = false;
        const qint64 parsed = reply->rawHeader("Content-Length").toLongLong(&ok);
        if (ok && parsed >= 0) {
            expectedLength = parsed;
        }
    }

    QString errorString;
    if (cancelledByUser) {
        errorString = QStringLiteral("cancelled");
    } else if (timedOut) {
        errorString = QStringLiteral("request timed out");
    } else if (abortedByCallback) {
        errorString = QStringLiteral("cancelled");
    } else if (reply->error() != QNetworkReply::NoError
               && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 0) {
        errorString = reply->errorString();
    } else if (expectedLength >= 0 && received < expectedLength) {
        // The connection ended before the advertised body length.  Do not
        // report a truncated response as a successful download.
        if (reply->error() != QNetworkReply::NoError && !reply->errorString().isEmpty()) {
            errorString = reply->errorString();
        } else {
            errorString = QStringLiteral("incomplete response: received %1 of %2 bytes")
                              .arg(received)
                              .arg(expectedLength);
        }
    }

    HttpResponse response = responseFromReply(reply, {}, errorString);
    response.requestBodySent = true;
    delete reply;
    return response;
}

} // namespace Chomikuj
