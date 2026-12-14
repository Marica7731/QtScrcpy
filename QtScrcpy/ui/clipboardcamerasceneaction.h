#ifndef CLIPBOARDCAMERASCENEACTION_H
#define CLIPBOARDCAMERASCENEACTION_H

#include <QImage>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTemporaryFile>
#include <QTimer>

class ClipboardCameraSceneAction : public QObject
{
    Q_OBJECT
public:
    explicit ClipboardCameraSceneAction(const QString &adbPath, QObject *parent = nullptr);

    void setCameraSceneImage(const QImage &image, const QString &serial);

signals:
    void finished(bool success, const QString &message);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);
    void onTimeout();

private:
    enum class Stage
    {
        Idle,
        SetScene,
        PositionCamera
    };

    QString cameraPositionMacroPath() const;
    void startAdbCommand(Stage stage, const QStringList &arguments);
    void complete(bool success, const QString &message);
    QString processFailureMessage(const QByteArray &output) const;

    QString m_adbPath;
    QString m_serial;
    QString m_cameraPositionMacro;
    QTemporaryFile m_imageFile;
    QProcess m_process;
    QTimer m_timeout;
    Stage m_stage = Stage::Idle;
    bool m_busy = false;
    bool m_timedOut = false;
};

#endif // CLIPBOARDCAMERASCENEACTION_H
