#ifndef CLIPBOARDQRSCANNER_H
#define CLIPBOARDQRSCANNER_H

#include <QImage>
#include <QString>

class ClipboardQrScanner
{
public:
    enum class Status
    {
        Found,
        NotFound,
        Ambiguous,
        InvalidImage
    };

    struct Result
    {
        Status status = Status::NotFound;
        QString payload;
    };

    static Result decode(const QImage &image);
    static QString launchTarget(const QString &payload);
    static QString quotePosixShell(const QString &value);
};

#endif // CLIPBOARDQRSCANNER_H
