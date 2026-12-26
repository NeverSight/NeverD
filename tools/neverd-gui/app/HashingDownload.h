//===- HashingDownload.h - Stream a Qt reply to disk and hash it -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Write a QNetworkReply to disk in bounded chunks and hash those bytes with
/// NeverDDigest, without buffering the whole archive in memory.
//===----------------------------------------------------------------------===//

#pragma once

#include "../ResourceLimits.h"

#include "neverd/support/Checksum.h"

#include <QByteArray>
#include <QNetworkReply>

namespace neverd::gui {

// For HTTP failures Qt's errorString() embeds the entire request URL,
// which can include a temporary download token. Keep the status code;
// a transport failure after a successful header needs its actual reason.
inline QString downloadErrorDetail(const QNetworkReply &reply) {
  const auto status =
      reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  return status && status != 200 ? QStringLiteral("HTTP %1").arg(status)
                                 : reply.errorString();
}

inline bool consumeReply(QNetworkReply *reply,
                         neverd::support::Sha256FileWriter &writer) {
  if (!reply)
    return false;
  while (reply->bytesAvailable() > 0) {
    const QByteArray chunk =
        reply->read(::neverd::limits::gui::kArchiveDownloadReadBytes);
    if (chunk.isEmpty())
      break;
    if (!writer.write(chunk.constData(),
                      static_cast<std::size_t>(chunk.size())))
      return false;
  }
  return true;
}

} // namespace neverd::gui
