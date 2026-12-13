#include "clipboardqrscanner.h"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <cstdint>

#ifndef ZX_USE_UTF8
#define ZX_USE_UTF8 1
#endif
#include <BarcodeFormat.h>
#include <DecodeHints.h>
#include <ImageView.h>
#include <ReadBarcode.h>

namespace
{
const qint64 MAX_IMAGE_PIXELS = 32LL * 1024LL * 1024LL;
const int MAX_QR_PAYLOAD_LENGTH = 4096;

bool containsUnsafeCharacter(const QString &value)
{
    for (const QChar character : value) {
        if (character.isSpace() || character.category() == QChar::Other_Control) {
            return true;
        }
    }
    return false;
}

bool isBareWebAddress(const QString &value)
{
    static const QRegularExpression expression(
        QStringLiteral("^(?:(?:[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?\\.)+[A-Za-z]{2,63}|(?:[0-9]{1,3}\\.){3}[0-9]{1,3})(?::[0-9]{1,5})?(?:[/?#][^\\s]*)?$"),
        QRegularExpression::CaseInsensitiveOption);
    return expression.match(value).hasMatch();
}
} // namespace

ClipboardQrScanner::Result ClipboardQrScanner::decode(const QImage &image)
{
    Result result;
    if (image.isNull() || image.width() <= 0 || image.height() <= 0 ||
        static_cast<qint64>(image.width()) * static_cast<qint64>(image.height()) > MAX_IMAGE_PIXELS) {
        result.status = Status::InvalidImage;
        return result;
    }

    const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
    if (rgb.isNull()) {
        result.status = Status::InvalidImage;
        return result;
    }

    ZXing::DecodeHints hints;
    hints.setFormats(ZXing::BarcodeFormat::QRCode)
        .setMaxNumberOfSymbols(10)
        .setTryHarder(true)
        .setTryRotate(true);

    const ZXing::ImageView view(reinterpret_cast<const uint8_t *>(rgb.constBits()),
                                rgb.width(), rgb.height(), ZXing::ImageFormat::RGB,
                                rgb.bytesPerLine());
    const ZXing::Results decoded = ZXing::ReadBarcodes(view, hints);
    QSet<QString> uniquePayloads;
    for (const ZXing::Result &item : decoded) {
        if (!item.isValid() || item.format() != ZXing::BarcodeFormat::QRCode) {
            continue;
        }
        const std::string text = item.text();
        uniquePayloads.insert(QString::fromUtf8(text.data(), static_cast<int>(text.size())));
    }

    if (uniquePayloads.isEmpty()) {
        result.status = Status::NotFound;
    } else if (uniquePayloads.size() > 1) {
        result.status = Status::Ambiguous;
    } else {
        result.status = Status::Found;
        result.payload = *uniquePayloads.constBegin();
    }
    return result;
}

QString ClipboardQrScanner::launchTarget(const QString &payload)
{
    QString value = payload.trimmed();
    if (value.isEmpty() || value.size() > MAX_QR_PAYLOAD_LENGTH || containsUnsafeCharacter(value)) {
        return QString();
    }

    if (value.indexOf(QStringLiteral("://")) < 0 && isBareWebAddress(value)) {
        value.prepend(QStringLiteral("https://"));
    }

    const QUrl url = QUrl::fromEncoded(value.toUtf8(), QUrl::StrictMode);
    if (!url.isValid() || url.scheme().isEmpty()) {
        return QString();
    }

    const QString scheme = url.scheme().toLower();
    if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https")) {
        if (url.host().isEmpty() || !url.userInfo().isEmpty()) {
            return QString();
        }
    } else if (scheme == QStringLiteral("file") || scheme == QStringLiteral("content") ||
               scheme == QStringLiteral("javascript") || scheme == QStringLiteral("data") ||
               scheme == QStringLiteral("intent") || scheme == QStringLiteral("about")) {
        return QString();
    }

    return url.toString(QUrl::FullyEncoded);
}

QString ClipboardQrScanner::quotePosixShell(const QString &value)
{
    QString quoted = QStringLiteral("'");
    for (const QChar character : value) {
        if (character == QLatin1Char('\'')) {
            quoted += QStringLiteral("'\\''");
        } else {
            quoted += character;
        }
    }
    quoted += QLatin1Char('\'');
    return quoted;
}
