#ifndef VIDEOFRAMEDECODER_H
#define VIDEOFRAMEDECODER_H

#include <QImage>
#include <QObject>
#include <QString>

class VideoFrameDecoder : public QObject
{
    Q_OBJECT
public:
    explicit VideoFrameDecoder(QObject *parent = nullptr);
    ~VideoFrameDecoder() override;

public slots:
    void openVideo(const QString &path);
    void decodeNextFrame();
    void close();

signals:
    void frameReady(const QImage &frame, int intervalMs, const QString &error);

private:
    struct State;
    State *m_state = nullptr;
};

#endif // VIDEOFRAMEDECODER_H
