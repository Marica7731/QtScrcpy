#include "clipboardvideopath.h"

#include <QFileInfo>
#include <QMimeData>
#include <QMimeDatabase>
#include <QUrl>

QString localVideoPathFromClipboard(const QMimeData *mimeData)
{
    if (!mimeData || !mimeData->hasUrls()) {
        return QString();
    }

    QMimeDatabase mimeDatabase;
    const QList<QUrl> urls = mimeData->urls();
    for (const QUrl &url : urls) {
        if (!url.isLocalFile()) {
            continue;
        }
        const QString path = url.toLocalFile();
        if (!QFileInfo(path).isFile()) {
            continue;
        }
        QString mimeType = mimeDatabase.mimeTypeForFile(path, QMimeDatabase::MatchContent).name();
        if (!mimeType.startsWith(QStringLiteral("video/"))) {
            mimeType = mimeDatabase.mimeTypeForFile(path, QMimeDatabase::MatchExtension).name();
        }
        if (mimeType.startsWith(QStringLiteral("video/"))) {
            return QFileInfo(path).absoluteFilePath();
        }
    }
    return QString();
}
