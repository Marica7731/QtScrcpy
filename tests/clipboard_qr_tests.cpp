#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <iostream>
#include <string>

#include <BarcodeFormat.h>
#include <BitMatrix.h>
#include <MultiFormatWriter.h>

#include "../QtScrcpy/ui/clipboardqraction.h"
#include "../QtScrcpy/ui/clipboardqrscanner.h"

namespace
{
struct ActionResult
{
    bool completed = false;
    bool success = false;
    QString message;
};

QImage makeQrImage(const QString &payload)
{
    const std::string text = payload.toUtf8().toStdString();
    const ZXing::BitMatrix matrix = ZXing::MultiFormatWriter(ZXing::BarcodeFormat::QRCode)
                                        .setMargin(4)
                                        .encode(text, 300, 300);
    QImage image(matrix.width(), matrix.height(), QImage::Format_RGB32);
    image.fill(Qt::white);
    for (int y = 0; y < matrix.height(); ++y) {
        for (int x = 0; x < matrix.width(); ++x) {
            if (matrix.get(x, y)) {
                image.setPixel(x, y, qRgb(0, 0, 0));
            }
        }
    }
    return image;
}

QImage twoQrImage()
{
    const QImage first = makeQrImage(QStringLiteral("https://www.bing.com"));
    const QImage second = makeQrImage(QStringLiteral("login-code-2"));
    QImage combined(first.width() + second.width() + 32, qMax(first.height(), second.height()), QImage::Format_RGB32);
    combined.fill(Qt::white);
    QPainter painter(&combined);
    painter.drawImage(0, 0, first);
    painter.drawImage(first.width() + 32, 0, second);
    return combined;
}

bool require(bool condition, const char *message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
    }
    return condition;
}

ActionResult runAction(ClipboardQrAction &action, const QImage &image, const QString &serial)
{
    ActionResult result;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&action, &ClipboardQrAction::finished, &loop,
                     [&result, &loop](bool success, const QString &message) {
        result.completed = true;
        result.success = success;
        result.message = message;
        loop.quit();
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    action.scanAndOpen(image, serial);
    if (!result.completed) {
        timeout.start(60000);
        loop.exec();
    }
    return result;
}

QStringList readLogLines(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QStringList();
    }
    QStringList lines;
    while (!file.atEnd()) {
        lines << QString::fromUtf8(file.readLine()).trimmed();
    }
    return lines;
}

int fakeAdbMain(QCoreApplication &app)
{
    const QStringList arguments = app.arguments().mid(1);
    const QString command = arguments.isEmpty() ? QString() : arguments.last();
    const QString logPath = QString::fromLocal8Bit(qgetenv("QT_SCRCPY_FAKE_ADB_LOG"));
    if (!logPath.isEmpty()) {
        QFile log(logPath);
        if (log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QJsonArray jsonArguments;
            for (const QString &argument : arguments) {
                jsonArguments.append(argument);
            }
            log.write(QJsonDocument(jsonArguments).toJson(QJsonDocument::Compact));
            log.write("\n");
        }
    }

    const QByteArray mode = qgetenv("QT_SCRCPY_FAKE_ADB_MODE");
    if (command.contains(QStringLiteral("am start"))) {
        if (mode == "open-fails") {
            std::cout << "Error: unable to resolve Intent\n";
        } else {
            std::cout << "Starting: Intent { act=android.intent.action.VIEW }\n";
        }
        return 0;
    }
    if (command.contains(QStringLiteral("base64 -di")) && command.contains(QStringLiteral("md5sum"))) {
        QFile input;
        if (!input.open(stdin, QIODevice::ReadOnly)) {
            std::cerr << "could not read stdin\n";
            return 2;
        }
        const QByteArray image = QByteArray::fromBase64(input.readAll());
        const QByteArray hash = mode == "md5-mismatch"
                                    ? QByteArray("00000000000000000000000000000000")
                                    : QCryptographicHash::hash(image, QCryptographicHash::Md5).toHex();
        std::cout << hash.constData() << "  /sdcard/Pictures/QtScrcpy/test.png\n";
        return 0;
    }
    if (command.contains(QStringLiteral("MEDIA_SCANNER_SCAN_FILE"))) {
        std::cout << "Broadcast completed: result=0\n";
        return 0;
    }
    if (command.startsWith(QStringLiteral("rm -f"))) {
        return 0;
    }
    std::cerr << "unexpected fake adb command\n";
    return 2;
}

int runTests()
{
    bool ok = true;
    const QImage urlImage = makeQrImage(QStringLiteral("https://www.bing.com"));
    const QImage textImage = makeQrImage(QStringLiteral("employee-login:abcd-1234"));

    const ClipboardQrScanner::Result urlResult = ClipboardQrScanner::decode(urlImage);
    ok &= require(urlResult.status == ClipboardQrScanner::Status::Found &&
                      urlResult.payload == QStringLiteral("https://www.bing.com"),
                  "decodes a URL QR code");
    const ClipboardQrScanner::Result textResult = ClipboardQrScanner::decode(textImage);
    ok &= require(textResult.status == ClipboardQrScanner::Status::Found &&
                      textResult.payload == QStringLiteral("employee-login:abcd-1234"),
                  "decodes a non-URL QR code");
    QImage noQrImage(400, 300, QImage::Format_RGB32);
    noQrImage.fill(Qt::white);
    ok &= require(ClipboardQrScanner::decode(noQrImage).status ==
                      ClipboardQrScanner::Status::NotFound,
                  "reports an image without a QR code");
    ok &= require(ClipboardQrScanner::decode(twoQrImage()).status == ClipboardQrScanner::Status::Ambiguous,
                  "rejects an image containing different QR codes");
    ok &= require(ClipboardQrScanner::decode(QImage()).status == ClipboardQrScanner::Status::InvalidImage,
                  "rejects a missing image");
    ok &= require(ClipboardQrScanner::launchTarget(QStringLiteral("www.bing.com")) ==
                      QStringLiteral("https://www.bing.com"),
                  "adds https to a bare web address");
    ok &= require(ClipboardQrScanner::launchTarget(QStringLiteral("weixin://login/scan")) ==
                      QStringLiteral("weixin://login/scan"),
                  "allows a custom application deep link");
    ok &= require(ClipboardQrScanner::launchTarget(QStringLiteral("javascript:alert(1)")).isEmpty(),
                  "rejects a javascript URI");
    ok &= require(ClipboardQrScanner::launchTarget(QStringLiteral("file:///sdcard/private.txt")).isEmpty(),
                  "rejects a file URI");
    ok &= require(ClipboardQrScanner::launchTarget(QStringLiteral("https://user@example.com")).isEmpty(),
                  "rejects credentials embedded in an HTTP link");
    ok &= require(ClipboardQrScanner::quotePosixShell(QStringLiteral("https://example.com/a'b; touch /tmp/x")) ==
                      QStringLiteral("'https://example.com/a'\\''b; touch /tmp/x'"),
                  "quotes shell metacharacters and apostrophes");

    ClipboardQrAction missingAdbAction{QString()};
    const ActionResult missingAdbResult = runAction(missingAdbAction, urlImage, QStringLiteral("test-device"));
    ok &= require(missingAdbResult.completed && !missingAdbResult.success &&
                      missingAdbResult.message.contains(QStringLiteral("ADB executable path")),
                  "reports a missing ADB executable before starting a process");

    QTemporaryDir temporaryDirectory;
    ok &= require(temporaryDirectory.isValid(), "creates the fake adb test directory");
    if (!temporaryDirectory.isValid()) {
        return 1;
    }

    const QString fakeAdbLog = temporaryDirectory.filePath(QStringLiteral("fake-adb.jsonl"));
    qputenv("QT_SCRCPY_FAKE_ADB", "1");
    qputenv("QT_SCRCPY_FAKE_ADB_LOG", fakeAdbLog.toLocal8Bit());
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "open-succeeds");
    ClipboardQrAction openAction(QCoreApplication::applicationFilePath());
    const ActionResult openResult = runAction(openAction, urlImage, QStringLiteral("test-device"));
    const QStringList openCalls = readLogLines(fakeAdbLog);
    ok &= require(openResult.completed && openResult.success && openResult.message.contains(QStringLiteral("Opened")),
                  "opens a URL through the normal ADB action");
    ok &= require(openCalls.size() == 1 && openCalls.first().contains(QStringLiteral("am start")),
                  "does not save an image when opening the URL succeeds");

    QFile::remove(fakeAdbLog);
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "open-fails");
    ClipboardQrAction fallbackAction(QCoreApplication::applicationFilePath());
    const ActionResult fallbackResult = runAction(fallbackAction, urlImage, QStringLiteral("test-device"));
    const QStringList fallbackCalls = readLogLines(fakeAdbLog);
    ok &= require(fallbackResult.completed && fallbackResult.success && fallbackResult.message.contains(QStringLiteral("Gallery")),
                  "saves the QR image when the phone cannot open its URL");
    ok &= require(fallbackCalls.size() == 3 && fallbackCalls.at(1).contains(QStringLiteral("base64 -di")) &&
                      fallbackCalls.at(2).contains(QStringLiteral("MEDIA_SCANNER_SCAN_FILE")),
                  "streams the image, verifies it, then asks Android to refresh the gallery");

    QFile::remove(fakeAdbLog);
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "open-succeeds");
    ClipboardQrAction nonUrlAction(QCoreApplication::applicationFilePath());
    const ActionResult nonUrlResult = runAction(nonUrlAction, textImage, QStringLiteral("test-device"));
    const QStringList nonUrlCalls = readLogLines(fakeAdbLog);
    ok &= require(nonUrlResult.completed && nonUrlResult.success && nonUrlResult.message.contains(QStringLiteral("Gallery")),
                  "saves a non-URL QR code for manual recognition");
    ok &= require(nonUrlCalls.size() == 2 && nonUrlCalls.first().contains(QStringLiteral("base64 -di")),
                  "does not try to launch a non-URL QR payload");

    QFile::remove(fakeAdbLog);
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "md5-mismatch");
    ClipboardQrAction checksumAction(QCoreApplication::applicationFilePath());
    const ActionResult checksumResult = runAction(checksumAction, textImage, QStringLiteral("test-device"));
    const QStringList checksumCalls = readLogLines(fakeAdbLog);
    ok &= require(checksumResult.completed && !checksumResult.success,
                  "fails closed when the streamed image checksum does not match");
    ok &= require(checksumCalls.size() == 2 && checksumCalls.last().contains(QStringLiteral("rm -f")),
                  "removes the partial image when checksum verification fails");

    qunsetenv("QT_SCRCPY_FAKE_ADB");
    qunsetenv("QT_SCRCPY_FAKE_ADB_LOG");
    qunsetenv("QT_SCRCPY_FAKE_ADB_MODE");
    if (ok) {
        std::cout << "QtScrcpy QR tests passed (21 assertions).\n";
        return 0;
    }
    return 1;
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (qgetenv("QT_SCRCPY_FAKE_ADB") == "1") {
        return fakeAdbMain(app);
    }

    const QStringList arguments = app.arguments();
    if (arguments.size() == 4 && arguments.at(1) == QStringLiteral("--device-smoke")) {
        const QString serial = arguments.at(2);
        const QString adbPath = arguments.at(3);
        ClipboardQrAction action(adbPath);
        const ActionResult result = runAction(action, makeQrImage(QStringLiteral("https://www.bing.com")), serial);
        std::cout << result.message.toUtf8().constData() << std::endl;
        return result.completed && result.success ? 0 : 1;
    }

    return runTests();
}
