/*
 * SPDX-FileCopyrightText: 2026 kio-chomikuj contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QUrl>

#include <functional>

namespace Chomikuj
{

struct HttpRequest
{
    QByteArray method;
    QUrl url;
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
    int timeoutMs = 30000;
    std::function<bool()> cancelled;
};

struct HttpResponse
{
    int status = 0;
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
    QString errorString;
    // True when the complete request body was handed to the transport even if
    // no response was received (for example during final upload-finalization
    // timeouts).
    bool requestBodySent = false;

    QByteArray header(const QByteArray &name) const;
    bool isNetworkError() const
    {
        // A timeout or connection failure after the response headers were
        // parsed still leaves a non-zero status behind.  Treat it as a
        // transport failure rather than as a complete response.
        return status == 0 || !errorString.isEmpty();
    }
};

using DataCallback = std::function<bool(const QByteArray &)>;
using ProgressCallback = std::function<void(qint64 current, qint64 total)>;

class HttpTransport
{
public:
    virtual ~HttpTransport();

    virtual HttpResponse send(const HttpRequest &request) = 0;
    virtual HttpResponse sendStreaming(const HttpRequest &request,
                                       const DataCallback &onData,
                                       const ProgressCallback &onProgress) = 0;
};

} // namespace Chomikuj
