#include "clipboardcamerasceneaction.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>

namespace
{
const qint64 MAX_IMAGE_PIXELS = 32LL * 1024LL * 1024LL;
const qint64 MAX_IMAGE_BYTES = 20LL * 1024LL * 1024LL;

QString videoFormText(const char *source)
{
    return QCoreApplication::translate("VideoForm", source);
}

bool isAndroidEmulator(const QString &serial)
{
    return serial.startsWith(QStringLiteral("emulator-"), Qt::CaseInsensitive);
}
} // namespace

ClipboardCameraSceneAction::ClipboardCameraSceneAction(const QString &adbPath, QObject *parent)
    : QObject(parent), m_adbPath(adbPath), m_timeout(this)
{
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ClipboardCameraSceneAction::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &ClipboardCameraSceneAction::onProcessError);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, &ClipboardCameraSceneAction::onTimeout);
}

void ClipboardCameraSceneAction::setCameraSceneImage(const QImage &image, const QString &serial)
{
    if (m_busy) {
        emit finished(false, videoFormText("A clipboard camera image is already being sent"));
        return;
    }
    if (serial.trimmed().isEmpty()) {
        emit finished(false, videoFormText("No connected device is available"));
        return;
    }
    if (!isAndroidEmulator(serial)) {
        emit finished(false, videoFormText(
            "Camera input replacement is unavailable on physical devices; Android requires a system-signed camera injector"));
        return;
    }
    if (m_adbPath.trimmed().isEmpty()) {
        emit finished(false, videoFormText("ADB executable path is not configured"));
        return;
    }
    if (image.isNull() || image.width() <= 0 || image.height() <= 0 ||
        static_cast<qint64>(image.width()) * static_cast<qint64>(image.height()) > MAX_IMAGE_PIXELS) {
        emit finished(false, videoFormText("Clipboard image is too large or cannot be read"));
        return;
    }
    m_cameraPositionMacro = cameraPositionMacroPath();
    if (m_cameraPositionMacro.isEmpty()) {
        emit finished(false, videoFormText(
            "Android Emulator SDK macro Walk_to_image_room was not found; set ANDROID_SDK_ROOT or ANDROID_HOME"));
        return;
    }

    const QString tempTemplate = QDir::tempPath() + QStringLiteral("/QtScrcpy-camera-scene-XXXXXX.png");
    m_imageFile.setFileTemplate(tempTemplate);
    m_imageFile.setAutoRemove(true);
    if (!m_imageFile.open() || !image.save(&m_imageFile, "PNG")) {
        complete(false, videoFormText("Could not encode the clipboard image as PNG"));
        return;
    }
    if (m_imageFile.size() <= 0 || m_imageFile.size() > MAX_IMAGE_BYTES) {
        m_imageFile.close();
        m_imageFile.remove();
        emit finished(false, videoFormText("Clipboard image exceeds the 20 MiB limit"));
        return;
    }
    const QString localImagePath = m_imageFile.fileName();
    m_imageFile.close();

    m_serial = serial;
    m_busy = true;
    m_timedOut = false;
    QStringList arguments;
    arguments << QStringLiteral("-s") << m_serial
              << QStringLiteral("emu")
              << QStringLiteral("virtualscene-image")
              << QStringLiteral("wall")
              << localImagePath;
    startAdbCommand(Stage::SetScene, arguments);
}

QString ClipboardCameraSceneAction::cameraPositionMacroPath() const
{
    QStringList sdkRoots;
    const QString sdkRoot = QString::fromLocal8Bit(qgetenv("ANDROID_SDK_ROOT")).trimmed();
    const QString legacySdkRoot = QString::fromLocal8Bit(qgetenv("ANDROID_HOME")).trimmed();
    if (!sdkRoot.isEmpty()) {
        sdkRoots.append(sdkRoot);
    }
    if (!legacySdkRoot.isEmpty() && legacySdkRoot != sdkRoot) {
        sdkRoots.append(legacySdkRoot);
    }

    QString adbPath = m_adbPath;
    if (QFileInfo(adbPath).isRelative()) {
        adbPath = QStandardPaths::findExecutable(adbPath);
    }
    const QFileInfo adbInfo(adbPath);
    const QDir adbDirectory = adbInfo.dir();
    if (adbDirectory.dirName().compare(QStringLiteral("platform-tools"), Qt::CaseInsensitive) == 0) {
        sdkRoots.append(adbDirectory.absoluteFilePath(QStringLiteral("..")));
    }

    for (const QString &root : sdkRoots) {
        const QString candidate = QDir(root).filePath(
            QStringLiteral("emulator/resources/macros/Walk_to_image_room"));
        if (QFileInfo(candidate).isFile()) {
            return QDir::cleanPath(candidate);
        }
    }
    return QString();
}

void ClipboardCameraSceneAction::startAdbCommand(Stage stage, const QStringList &arguments)
{
    m_stage = stage;
    m_timedOut = false;
    m_process.start(m_adbPath, arguments);
    m_timeout.start(20000);
}

void ClipboardCameraSceneAction::complete(bool success, const QString &message)
{
    m_timeout.stop();
    m_busy = false;
    m_timedOut = false;
    m_imageFile.close();
    if (!m_imageFile.fileName().isEmpty()) {
        m_imageFile.remove();
    }
    emit finished(success, message);
}

QString ClipboardCameraSceneAction::processFailureMessage(const QByteArray &output) const
{
    QString detail = QString::fromLocal8Bit(output).simplified();
    static const QRegularExpression sensitivePath(QStringLiteral("(?:[A-Za-z]:)?[/\\\\][^ ]+"));
    detail.remove(sensitivePath);
    if (detail.size() > 160) {
        detail = detail.left(157) + QStringLiteral("...");
    }
    if (detail.isEmpty()) {
        return videoFormText("Android Emulator rejected the camera command");
    }
    return videoFormText("Android Emulator rejected the camera command: %1").arg(detail);
}

void ClipboardCameraSceneAction::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (!m_busy) {
        return;
    }
    m_timeout.stop();
    const QByteArray output = m_process.readAllStandardOutput() + '\n' + m_process.readAllStandardError();
    const QByteArray lowered = output.toLower();
    const bool consoleError = lowered.contains("error:") || lowered.contains("ko:") ||
                              lowered.contains("unknown command") || lowered.contains("not supported");
    const bool processOk = !m_timedOut && exitStatus == QProcess::NormalExit && exitCode == 0 && !consoleError;
    if (processOk) {
        if (m_stage == Stage::SetScene) {
            QStringList arguments;
            arguments << QStringLiteral("-s") << m_serial
                      << QStringLiteral("emu")
                      << QStringLiteral("automation")
                      << QStringLiteral("play")
                      << m_cameraPositionMacro;
            startAdbCommand(Stage::PositionCamera, arguments);
        } else {
            complete(true, videoFormText("Clipboard image placed in the Android Emulator camera scene"));
        }
    } else if (m_timedOut) {
        complete(false, m_stage == Stage::SetScene
                            ? videoFormText("Updating the Android Emulator camera scene timed out")
                            : videoFormText("Positioning the Android Emulator camera timed out after updating the scene"));
    } else {
        const QString detail = processFailureMessage(output);
        if (m_stage == Stage::SetScene) {
            complete(false, detail);
        } else {
            complete(false, videoFormText("Camera scene was updated, but the emulator camera could not be positioned: %1")
                                  .arg(detail));
        }
    }
}

void ClipboardCameraSceneAction::onProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart || !m_busy) {
        return;
    }
    complete(false, m_stage == Stage::SetScene
                        ? videoFormText("Could not start ADB to update the emulator camera scene")
                        : videoFormText("Scene updated, but ADB could not position the emulator camera"));
}

void ClipboardCameraSceneAction::onTimeout()
{
    m_timedOut = true;
    if (m_process.state() == QProcess::NotRunning) {
        complete(false, m_stage == Stage::SetScene
                            ? videoFormText("Updating the Android Emulator camera scene timed out")
                            : videoFormText("Positioning the Android Emulator camera timed out after updating the scene"));
    } else {
        m_process.kill();
    }
}
