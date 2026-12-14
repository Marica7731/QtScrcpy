#include "clipboardcamerasceneaction.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QMetaObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>

#include "videoframedecoder.h"

namespace
{
const qint64 MAX_IMAGE_PIXELS = 32LL * 1024LL * 1024LL;
const qint64 MAX_IMAGE_BYTES = 20LL * 1024LL * 1024LL;
const qint64 MAX_RETAINED_SCENE_BYTES = 128LL * 1024LL * 1024LL;
const int MAX_RETAINED_SCENE_FILES = 64;
// The emulator acknowledges the console command before its renderer opens the PNG.
const int SCENE_FILE_LIFETIME_MS = 4000;

QString videoFormText(const char *source)
{
    return QCoreApplication::translate("VideoForm", source);
}

bool isAndroidEmulator(const QString &serial)
{
    static const QRegularExpression emulatorSerial(QStringLiteral("^emulator-[0-9]+$"),
                                                    QRegularExpression::CaseInsensitiveOption);
    return emulatorSerial.match(serial.trimmed()).hasMatch();
}
} // namespace

ClipboardCameraSceneAction::ClipboardCameraSceneAction(const QString &adbPath, QObject *parent)
    : QObject(parent), m_adbPath(adbPath), m_sceneCleanup(this), m_timeout(this), m_nextVideoFrame(this)
{
    m_sceneClock.start();
    m_sceneCleanup.setSingleShot(true);
    connect(&m_sceneCleanup, &QTimer::timeout, this, &ClipboardCameraSceneAction::cleanupSceneFiles);
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ClipboardCameraSceneAction::onProcessFinished);
    connect(&m_process, &QProcess::errorOccurred, this, &ClipboardCameraSceneAction::onProcessError);
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, &ClipboardCameraSceneAction::onTimeout);
    m_nextVideoFrame.setSingleShot(true);
    connect(&m_nextVideoFrame, &QTimer::timeout, this, &ClipboardCameraSceneAction::requestNextVideoFrame);

    m_videoFrameDecoder = new VideoFrameDecoder;
    m_videoFrameDecoder->moveToThread(&m_decoderThread);
    connect(&m_decoderThread, &QThread::finished, m_videoFrameDecoder, &QObject::deleteLater);
    connect(m_videoFrameDecoder, &VideoFrameDecoder::frameReady,
            this, &ClipboardCameraSceneAction::onVideoFrameReady, Qt::QueuedConnection);
    m_decoderThread.start();
}

ClipboardCameraSceneAction::~ClipboardCameraSceneAction()
{
    stopVideoPlayback(false);
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
    if (m_decoderThread.isRunning()) {
        QMetaObject::invokeMethod(m_videoFrameDecoder, "close", Qt::BlockingQueuedConnection);
        m_decoderThread.quit();
        m_decoderThread.wait();
    }
    for (const SceneFile &file : m_sceneFiles) {
        QFile::remove(file.path);
    }
}

void ClipboardCameraSceneAction::setCameraSceneImage(const QImage &image, const QString &serial)
{
    if (m_videoPlayback) {
        stopVideoPlayback(false);
    }
    if (m_busy) {
        emit finished(false, videoFormText("A clipboard camera scene update is already in progress"));
        return;
    }
    const QString deviceSerial = serial.trimmed();
    if (deviceSerial.isEmpty()) {
        emit finished(false, videoFormText("No connected device is available"));
        return;
    }
    if (!isAndroidEmulator(deviceSerial)) {
        emit finished(false, videoFormText(
            "Clipboard camera scene playback is supported only by Android Emulator virtual devices"));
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

    if (!saveSceneImage(image, false)) {
        return;
    }
    const QString imagePath = m_imageFile->fileName();
    m_imageFile->close();

    m_serial = deviceSerial;
    m_busy = true;
    m_timedOut = false;
    QStringList arguments;
    arguments << QStringLiteral("-s") << m_serial
              << QStringLiteral("emu")
              << QStringLiteral("virtualscene-image")
              << QStringLiteral("wall")
              << imagePath;
    startAdbCommand(Stage::SetScene, arguments);
}

void ClipboardCameraSceneAction::setCameraSceneVideo(const QString &path, const QString &serial)
{
    const QString absolutePath = QFileInfo(path).absoluteFilePath();
    const QString deviceSerial = serial.trimmed();
    if (m_videoPlayback && m_videoPath == absolutePath && m_serial == deviceSerial) {
        stopVideoPlayback(true);
        return;
    }
    if (m_videoPlayback) {
        stopVideoPlayback(false);
    }
    if (m_busy) {
        emit finished(false, videoFormText("A clipboard camera scene update is already in progress"));
        return;
    }
    if (deviceSerial.isEmpty()) {
        emit finished(false, videoFormText("No connected device is available"));
        return;
    }
    if (!isAndroidEmulator(deviceSerial)) {
        emit finished(false, videoFormText(
            "Clipboard camera scene playback is supported only by Android Emulator virtual devices"));
        return;
    }
    if (m_adbPath.trimmed().isEmpty()) {
        emit finished(false, videoFormText("ADB executable path is not configured"));
        return;
    }
    if (!QFileInfo(absolutePath).isFile()) {
        emit finished(false, videoFormText("The clipboard video file could not be found"));
        return;
    }

    m_cameraPositionMacro = cameraPositionMacroPath();
    if (m_cameraPositionMacro.isEmpty()) {
        emit finished(false, videoFormText(
            "Android Emulator SDK macro Walk_to_image_room was not found; set ANDROID_SDK_ROOT or ANDROID_HOME"));
        return;
    }

    m_serial = deviceSerial;
    m_videoPath = absolutePath;
    m_busy = true;
    m_videoPlayback = true;
    m_cameraPositioned = false;
    m_timedOut = false;
    m_videoFrameIntervalMs = 100;
    emit statusChanged(videoFormText("Preparing clipboard video for the Android Emulator camera"));
    if (!QMetaObject::invokeMethod(m_videoFrameDecoder, "openVideo", Qt::QueuedConnection,
                                   Q_ARG(QString, m_videoPath))) {
        complete(false, videoFormText("Could not start the video decoder"));
    }
}

void ClipboardCameraSceneAction::stopVideoPlayback(bool notify)
{
    if (!m_videoPlayback) {
        return;
    }
    m_videoPlayback = false;
    m_busy = false;
    m_timedOut = false;
    m_cameraPositioned = false;
    m_timeout.stop();
    m_nextVideoFrame.stop();
    if (m_videoFrameDecoder && m_decoderThread.isRunning()) {
        QMetaObject::invokeMethod(m_videoFrameDecoder, "close", Qt::QueuedConnection);
    }
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
    // A command may already have reached the emulator when playback is stopped.
    // Keep its file alive even if the adb process has not returned yet.
    retainSceneImage();
    if (notify) {
        emit finished(true, videoFormText("Clipboard video playback stopped"));
    }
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
#ifdef Q_OS_WIN
    const QString localAppData = QString::fromLocal8Bit(qgetenv("LOCALAPPDATA")).trimmed();
    if (!localAppData.isEmpty()) {
        sdkRoots.append(QDir(localAppData).filePath(QStringLiteral("Android/Sdk")));
    }
#elif defined(Q_OS_MACOS)
    sdkRoots.append(QDir::home().filePath(QStringLiteral("Library/Android/sdk")));
#else
    sdkRoots.append(QDir::home().filePath(QStringLiteral("Android/Sdk")));
#endif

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

bool ClipboardCameraSceneAction::saveSceneImage(const QImage &image, bool videoFrame)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0 ||
        static_cast<qint64>(image.width()) * image.height() > MAX_IMAGE_PIXELS) {
        complete(false, videoFormText(videoFrame ? "The video frame is too large or cannot be read"
                                                : "Clipboard image is too large or cannot be read"));
        return false;
    }

    QImage output = image;
    if (videoFrame && (output.width() > 1920 || output.height() > 1080)) {
        output = output.scaled(1920, 1080, Qt::KeepAspectRatio, Qt::FastTransformation);
    }

    removeSceneImage();
    const QString tempTemplate = QDir::tempPath() + QStringLiteral("/QtScrcpy-camera-scene-XXXXXX.png");
    // The emulator caches scene textures by filename. A fresh QTemporaryFile
    // gives every frame a new name; reopening the same object reuses its name.
    m_imageFile.reset(new QTemporaryFile(tempTemplate));
    m_imageFile->setAutoRemove(true);
    if (!m_imageFile->open()) {
        complete(false, videoFormText("Could not create a temporary camera scene image"));
        return false;
    }

    bool encoded = false;
    if (videoFrame) {
        QImageWriter writer(m_imageFile.get(), "PNG");
        writer.setCompression(1);
        encoded = writer.write(output);
    } else {
        encoded = output.save(m_imageFile.get(), "PNG");
    }
    if (!encoded) {
        complete(false, videoFormText("Could not encode the clipboard image as PNG"));
        return false;
    }
    if (m_imageFile->size() <= 0 || m_imageFile->size() > MAX_IMAGE_BYTES) {
        complete(false, videoFormText("Camera scene image exceeds the 20 MiB limit"));
        return false;
    }
    m_imageFile->close();
    return true;
}

void ClipboardCameraSceneAction::removeSceneImage()
{
    m_imageFile.reset();
}

void ClipboardCameraSceneAction::retainSceneImage()
{
    if (!m_imageFile) {
        return;
    }
    const SceneFile file{m_imageFile->fileName(), m_sceneClock.elapsed() + SCENE_FILE_LIFETIME_MS,
                         m_imageFile->size()};
    m_imageFile->setAutoRemove(false);
    m_imageFile.reset();
    m_sceneFiles.append(file);
    m_sceneBytes += file.bytes;
    cleanupSceneFiles();
}

void ClipboardCameraSceneAction::cleanupSceneFiles()
{
    const qint64 now = m_sceneClock.elapsed();
    for (int i = 0; i < m_sceneFiles.size();) {
        const SceneFile &file = m_sceneFiles.at(i);
        if (file.expiresAt <= now && (!QFileInfo::exists(file.path) || QFile::remove(file.path))) {
            m_sceneBytes -= file.bytes;
            m_sceneFiles.removeAt(i);
        } else {
            ++i;
        }
    }
    if (m_sceneFiles.isEmpty()) {
        m_sceneCleanup.stop();
    } else {
        const int delay = static_cast<int>(qBound<qint64>(qint64(100), m_sceneFiles.first().expiresAt - now,
                                                          qint64(SCENE_FILE_LIFETIME_MS)));
        m_sceneCleanup.start(delay);
    }
}

void ClipboardCameraSceneAction::scheduleNextVideoFrame()
{
    if (!m_videoPlayback) {
        return;
    }
    cleanupSceneFiles();
    int remainingMs = qMax(0, m_videoFrameIntervalMs - static_cast<int>(m_frameTimer.elapsed()));
    // Keep files available to the asynchronous renderer without growing disk usage indefinitely.
    if (!m_sceneFiles.isEmpty() && (m_sceneFiles.size() >= MAX_RETAINED_SCENE_FILES ||
        m_sceneBytes >= MAX_RETAINED_SCENE_BYTES - MAX_IMAGE_BYTES)) {
        remainingMs = qMax(remainingMs, static_cast<int>(qMax<qint64>(qint64(100), m_sceneFiles.first().expiresAt - m_sceneClock.elapsed())));
    }
    m_nextVideoFrame.start(remainingMs);
}

void ClipboardCameraSceneAction::requestNextVideoFrame()
{
    if (!m_videoPlayback || !m_videoFrameDecoder) {
        return;
    }
    cleanupSceneFiles();
    if (!m_sceneFiles.isEmpty() && (m_sceneFiles.size() >= MAX_RETAINED_SCENE_FILES ||
        m_sceneBytes >= MAX_RETAINED_SCENE_BYTES - MAX_IMAGE_BYTES)) {
        m_nextVideoFrame.start(100);
        return;
    }
    if (!QMetaObject::invokeMethod(m_videoFrameDecoder, "decodeNextFrame", Qt::QueuedConnection)) {
        complete(false, videoFormText("Could not continue decoding the clipboard video"));
    }
}

void ClipboardCameraSceneAction::onVideoFrameReady(const QImage &frame, int intervalMs, const QString &error)
{
    if (!m_videoPlayback || !m_busy) {
        return;
    }
    if (!error.isEmpty()) {
        complete(false, error);
        return;
    }
    if (!saveSceneImage(frame, true)) {
        return;
    }

    m_videoFrameIntervalMs = qBound(34, intervalMs, 1000);
    m_frameTimer.restart();
    QStringList arguments;
    arguments << QStringLiteral("-s") << m_serial
              << QStringLiteral("emu")
              << QStringLiteral("virtualscene-image")
              << QStringLiteral("wall")
              << m_imageFile->fileName();
    startAdbCommand(Stage::SetScene, arguments);
}

void ClipboardCameraSceneAction::complete(bool success, const QString &message)
{
    const bool wasVideoPlayback = m_videoPlayback;
    m_videoPlayback = false;
    m_cameraPositioned = false;
    m_timeout.stop();
    m_nextVideoFrame.stop();
    m_busy = false;
    m_timedOut = false;
    if (wasVideoPlayback && m_videoFrameDecoder && m_decoderThread.isRunning()) {
        QMetaObject::invokeMethod(m_videoFrameDecoder, "close", Qt::QueuedConnection);
    }
    if (m_stage == Stage::SetScene) {
        retainSceneImage();
    } else {
        removeSceneImage();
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
            retainSceneImage();
            if (m_videoPlayback && m_cameraPositioned) {
                scheduleNextVideoFrame();
                return;
            }
            QStringList arguments;
            arguments << QStringLiteral("-s") << m_serial
                      << QStringLiteral("emu")
                      << QStringLiteral("automation")
                      << QStringLiteral("play")
                      << m_cameraPositionMacro;
            startAdbCommand(Stage::PositionCamera, arguments);
        } else {
            if (m_videoPlayback) {
                m_cameraPositioned = true;
                emit statusChanged(videoFormText("Playing clipboard video in the Android Emulator camera scene; paste the same file again to stop"));
                scheduleNextVideoFrame();
            } else {
                complete(true, videoFormText("Clipboard image placed in the Android Emulator camera scene"));
            }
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
