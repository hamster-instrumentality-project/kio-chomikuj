/*
 * SPDX-FileCopyrightText: 2026 kio-chomikuj contributors
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "httptransport.h"

#include <QString>

#include <functional>

namespace Chomikuj
{

class ChomikujClient;

// Largest file the Chomikuj mobile upload API can accept.
//
// The upload backend parses the `File-Range` header as signed 32-bit integers
// and answers HTTP 500 for every chunk whose start or end is >= 2^31.  With
// the protocol's fixed 512 KiB chunk size the boundary is reached after
// exactly 4096 chunks, so a file of 2^31 bytes or more can never be completed.
inline constexpr qint64 MaxUploadSize = 2147483647; // 2^31 - 1

// User-facing explanation for an upload rejected by the size guard above.
QString uploadTooLargeMessage(qint64 size);

// CRC32 of a file as a lowercase, unpadded hex string.
QString crc32Hex(const QString &path);

// Mirrors the Android client's filename escaping for multipart uploads.
QString escapeFilename(const QString &name);

void uploadFile(ChomikujClient &client,
                const QString &localPath,
                qint64 folderId,
                const QString &remoteName,
                const ProgressCallback &progress,
                const std::function<bool()> &cancelled);

} // namespace Chomikuj
