#include "AttachmentLink.hpp"

#include <QRegularExpression>
#include <QUrl>
#include <algorithm>

namespace templar::client {

bool isValidBlobId(const std::string& blobId) {
  return blobId.size() == 32 && std::all_of(blobId.begin(), blobId.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

QString AttachmentLink::toHtml() const {
  const bool download = kind == Kind::Download;
  return QString("<a href='templar-%1:%2'>%3</a>")
      .arg(download ? "download" : "selffile",
           download ? target : QString::fromLatin1(QUrl::toPercentEncoding(target)),
           label.toHtmlEscaped());
}

std::optional<AttachmentLink> AttachmentLink::parse(const QString& html) {
  static const QRegularExpression pattern(
      QRegularExpression::anchoredPattern("<a href='templar-(download|selffile):([^'<>]*)'>"
                                          "([^<>]*)</a>"),
      QRegularExpression::DotMatchesEverythingOption);
  const QRegularExpressionMatch m = pattern.match(html);
  if (!m.hasMatch()) return std::nullopt;

  AttachmentLink link;
  if (m.captured(1) == "download") {
    if (!isValidBlobId(m.captured(2).toStdString())) return std::nullopt;
    link.kind = Kind::Download;
    link.target = m.captured(2);
  } else {
    link.kind = Kind::SelfFile;
    link.target = QUrl::fromPercentEncoding(m.captured(2).toUtf8());
  }
  link.label = m.captured(3);
  // Inverso de toHtmlEscaped(); &amp; el ultimo para no decodificar dos veces.
  link.label.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&amp;", "&");
  return link;
}

}  // namespace templar::client
