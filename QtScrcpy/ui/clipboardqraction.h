#ifndef CLIPBOARDQRACTION_H
#define CLIPBOARDQRACTION_H

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QTimer>

class ClipboardQrAction : public QObject
{
    Q_OBJECT
public:
    explicit ClipboardQrAction(QObject *parent = nullptr);
    ClipboardQrAction(const QString &adbPath, QObject *parent = nullptr);

    void scanAndOpen(const QImage &image, const QString &serial);

signals:
    void finished(bool success, const QString &message);

private slots:
    void onProcessStarted();
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);
    void onTimeout();

private:
    enum class Stage
    {
        Idle,
        OpenLink,
        SaveImage,
        ScanMedia,
        RemovePartial
    };

    void startAdbShell(Stage stage, const QString &command, const QByteArray &standardInput = QByteArray());
    void startImageFallback();
    void removePartialImage(const QString &message);
    void complete(bool success, const QString &message);
    bool hasCommandError(const QByteArray &output) const;

    QString m_adbPath;
    QString m_serial;
    QString m_link;
    QString m_remotePath;
    QByteArray m_png;
    QByteArray m_expectedMd5;
    QByteArray m_standardInput;
    QByteArray m_standardOutput;
    QByteArray m_errorOutput;
    QString m_cleanupMessage;
    QImage m_image;
    Stage m_stage = Stage::Idle;
    QProcess m_process;
    QTimer m_timeout;
    bool m_busy = false;
    bool m_timedOut = false;
};

#endif // CLIPBOARDQRACTION_H
