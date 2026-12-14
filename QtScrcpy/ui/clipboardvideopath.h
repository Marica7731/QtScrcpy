#ifndef CLIPBOARDVIDEOPATH_H
#define CLIPBOARDVIDEOPATH_H

#include <QString>

class QMimeData;

QString localVideoPathFromClipboard(const QMimeData *mimeData);

#endif // CLIPBOARDVIDEOPATH_H
