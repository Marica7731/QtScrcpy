#include "clipboardqraction.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QImage>
#include <QRegularExpression>
#include <QUuid>

#include "clipboardqrscanner.h"
#include "../QtScrcpyCore/src/adb/adbprocessimpl.h"

namespace
{
QString videoFormText(const char *source)
{
    return QCoreApplication::translate("VideoForm", source);
}
} // namespace

ClipboardQrAction::ClipboardQrAction(QObject *parent)
    : ClipboardQrAction(QString(), parent)
{
}

ClipboardQrAction::ClipboardQrAction(const QString &adbPath, QObject *parent)
    : QObject(parent), m_adbPath(adbPath), m_timeout(this)
{
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, &QProcess::started, this, &ClipboardQrAction::onProcessStarted);
    connect(&m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ClipboardQrAction::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &ClipboardQrAction::onProcessError);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, &ClipboardQrAction::onTimeout);
}

void ClipboardQrAction::scanAndOpen(const QImage &image, const QString &serial)
{
    if (m_busy) {
        emit finished(false, videoFormText("A QR image is already being processed"));
        return;
    }

    const ClipboardQrScanner::Result decoded = ClipboardQrScanner::decode(image);
    if (decoded.status == ClipboardQrScanner::Status::InvalidImage) {
        emit finished(false, videoFormText("Clipboard image is too large or cannot be read"));
        return;
    }
    if (decoded.status == ClipboardQrScanner::Status::NotFound) {
        emit finished(false, videoFormText("No QR code found in the clipboard image"));
        return;
    }
    if (decoded.status == ClipboardQrScanner::Status::Ambiguous) {
        emit finished(false, videoFormText("More than one QR code found; use an image with one QR code"));
        return;
    }

    if (serial.trimmed().isEmpty()) {
        emit finished(false, videoFormText("No connected device is available"));
        return;
    }

    m_serial = serial;
    m_image = image;
    m_link = ClipboardQrScanner::launchTarget(decoded.payload);
    m_cleanupMessage.clear();
    if (!m_link.isEmpty()) {
        const QString command = QStringLiteral("am start -a android.intent.action.VIEW -d %1")
                                    .arg(ClipboardQrScanner::quotePosixShell(m_link));
        startAdbShell(Stage::OpenLink, command);
    } else {
        startImageFallback();
    }
}

void ClipboardQrAction::startAdbShell(Stage stage, const QString &command, const QByteArray &standardInput)
{
    m_busy = true;
    m_timedOut = false;
    m_stage = stage;
    m_standardInput = standardInput;
    m_standardOutput.clear();
    m_errorOutput.clear();

    QString adbPath = m_adbPath;
    if (adbPath.isEmpty()) {
        adbPath = AdbProcessImpl::getAdbPath();
    }
    QStringList arguments;
    arguments << QStringLiteral("-s") << m_serial << QStringLiteral("shell") << command;
    m_process.start(adbPath, arguments);
    m_timeout.start(stage == Stage::SaveImage ? 45000 : 20000);
}

void ClipboardQrAction::startImageFallback()
{
    m_png.clear();
    QBuffer buffer(&m_png);
    if (m_image.isNull() || !buffer.open(QIODevice::WriteOnly) || !m_image.save(&buffer, "PNG")) {
        complete(false, videoFormText("Could not encode the QR image for the phone"));
        return;
    }
    buffer.close();
    if (m_png.isEmpty() || m_png.size() > 20 * 1024 * 1024) {
        complete(false, videoFormText("The QR image is too large to send to the phone"));
        return;
    }

    m_expectedMd5 = QCryptographicHash::hash(m_png, QCryptographicHash::Md5).toHex();
    const QString fileName = QStringLiteral("QR-%1.png").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    m_remotePath = QStringLiteral("/sdcard/Pictures/QtScrcpy/") + fileName;
    const QString command = QStringLiteral("mkdir -p '/sdcard/Pictures/QtScrcpy' && base64 -di > %1 && md5sum %1")
                                .arg(ClipboardQrScanner::quotePosixShell(m_remotePath));
    startAdbShell(Stage::SaveImage, command, m_png.toBase64());
}

void ClipboardQrAction::removePartialImage(const QString &message)
{
    m_cleanupMessage = message;
    const QString command = QStringLiteral("rm -f %1").arg(ClipboardQrScanner::quotePosixShell(m_remotePath));
    startAdbShell(Stage::RemovePartial, command);
}

void ClipboardQrAction::complete(bool success, const QString &message)
{
    m_timeout.stop();
    m_stage = Stage::Idle;
    m_busy = false;
    m_standardInput.clear();
    m_png.clear();
    m_expectedMd5.clear();
    m_remotePath.clear();
    m_image = QImage();
    emit finished(success, message);
}

bool ClipboardQrAction::hasCommandError(const QByteArray &output) const
{
    const QByteArray lowered = output.toLower();
    return lowered.contains("error:") || lowered.contains("unable to resolve intent") ||
           lowered.contains("activity not found") || lowered.contains("permission denial");
}

void ClipboardQrAction::onProcessStarted()
{
    if (m_stage == Stage::SaveImage && !m_standardInput.isEmpty()) {
        if (m_process.write(m_standardInput) < 0) {
            m_process.kill();
            return;
        }
        m_process.closeWriteChannel();
    }
}

void ClipboardQrAction::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    m_timeout.stop();
    m_standardOutput = m_process.readAllStandardOutput();
    m_errorOutput = m_process.readAllStandardError();
    const QByteArray combinedOutput = m_standardOutput + '\n' + m_errorOutput;
    const bool processOk = !m_timedOut && exitStatus == QProcess::NormalExit && exitCode == 0 &&
                           !hasCommandError(combinedOutput);

    switch (m_stage) {
    case Stage::OpenLink:
        if (processOk) {
            QString display = m_link;
            if (display.size() > 64) {
                display = display.left(61) + QStringLiteral("...");
            }
            complete(true, videoFormText("Opened on phone: %1").arg(display));
        } else {
            startImageFallback();
        }
        return;
    case Stage::SaveImage: {
        static const QRegularExpression md5Expression(QStringLiteral("([a-fA-F0-9]{32})\\s+\\*?"));
        const QRegularExpressionMatch match = md5Expression.match(QString::fromLocal8Bit(m_standardOutput));
        if (processOk && match.hasMatch() && match.captured(1).toLatin1().toLower() == m_expectedMd5) {
            const QString command = QStringLiteral("am broadcast -a android.intent.action.MEDIA_SCANNER_SCAN_FILE -d %1")
                                        .arg(ClipboardQrScanner::quotePosixShell(QStringLiteral("file://") + m_remotePath));
            startAdbShell(Stage::ScanMedia, command);
        } else {
            removePartialImage(videoFormText("Could not verify the QR image saved on the phone"));
        }
        return;
    }
    case Stage::ScanMedia:
        if (processOk) {
            complete(true, videoFormText("QR image saved to %1; open Gallery to scan it")
                               .arg(QStringLiteral("/sdcard/Pictures/QtScrcpy")));
        } else {
            complete(true, videoFormText("QR image was saved, but the Gallery refresh did not finish"));
        }
        return;
    case Stage::RemovePartial:
        complete(false, m_cleanupMessage);
        return;
    case Stage::Idle:
        return;
    }
}

void ClipboardQrAction::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart || m_stage == Stage::Idle) {
        return;
    }
    m_timeout.stop();
    if (m_stage == Stage::OpenLink) {
        startImageFallback();
    } else if (m_stage == Stage::SaveImage) {
        removePartialImage(videoFormText("Could not save the QR image to the phone"));
    } else if (m_stage == Stage::RemovePartial) {
        complete(false, m_cleanupMessage);
    } else if (m_stage == Stage::ScanMedia) {
        complete(true, videoFormText("QR image was saved, but the Gallery refresh did not finish"));
    }
}

void ClipboardQrAction::onTimeout()
{
    m_timedOut = true;
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
    } else if (m_stage == Stage::OpenLink) {
        startImageFallback();
    } else if (m_stage == Stage::SaveImage) {
        removePartialImage(videoFormText("Saving the QR image to the phone timed out"));
    } else if (m_stage == Stage::RemovePartial) {
        complete(false, m_cleanupMessage);
    } else if (m_stage == Stage::ScanMedia) {
        complete(true, videoFormText("QR image was saved, but the Gallery refresh did not finish"));
    }
}
