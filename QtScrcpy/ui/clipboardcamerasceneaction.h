#ifndef CLIPBOARDCAMERASCENEACTION_H
#define CLIPBOARDCAMERASCENEACTION_H

#include <QImage>
#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTemporaryFile>
#include <memory>
#include <QThread>
#include <QTimer>

class ClipboardCameraSceneAction : public QObject
{
    Q_OBJECT
public:
    explicit ClipboardCameraSceneAction(const QString &adbPath, QObject *parent = nullptr);
    ~ClipboardCameraSceneAction() override;

    void setCameraSceneImage(const QImage &image, const QString &serial);
    void setCameraSceneVideo(const QString &path, const QString &serial);
    void stopVideoPlayback(bool notify = true);

signals:
    void finished(bool success, const QString &message);
    void statusChanged(const QString &message);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);
    void onTimeout();
    void onVideoFrameReady(const QImage &frame, int intervalMs, const QString &error);
    void requestNextVideoFrame();

private:
    enum class Stage
    {
        Idle,
        SetScene,
        PositionCamera
    };

    QString cameraPositionMacroPath() const;
    void startAdbCommand(Stage stage, const QStringList &arguments);
    bool saveSceneImage(const QImage &image, bool videoFrame);
    void removeSceneImage();
    void retainSceneImage();
    void cleanupSceneFiles();
    void scheduleNextVideoFrame();
    void complete(bool success, const QString &message);
    QString processFailureMessage(const QByteArray &output) const;

    QString m_adbPath;
    QString m_serial;
    QString m_cameraPositionMacro;
    QString m_videoPath;
    std::unique_ptr<QTemporaryFile> m_imageFile;
    struct SceneFile {
        QString path;
        qint64 expiresAt;
        qint64 bytes;
    };
    QList<SceneFile> m_sceneFiles;
    QElapsedTimer m_sceneClock;
    QTimer m_sceneCleanup;
    qint64 m_sceneBytes = 0;
    QProcess m_process;
    QTimer m_timeout;
    QTimer m_nextVideoFrame;
    QElapsedTimer m_frameTimer;
    QThread m_decoderThread;
    class VideoFrameDecoder *m_videoFrameDecoder = nullptr;
    Stage m_stage = Stage::Idle;
    int m_videoFrameIntervalMs = 100;
    bool m_busy = false;
    bool m_timedOut = false;
    bool m_videoPlayback = false;
    bool m_cameraPositioned = false;
};

#endif // CLIPBOARDCAMERASCENEACTION_H
