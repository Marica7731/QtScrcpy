#include "videoframedecoder.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libswscale/swscale.h>
}

#include <QtGlobal>
#include <QCoreApplication>
#include <QFile>

namespace
{
const qint64 MAX_VIDEO_PIXELS = 32LL * 1024LL * 1024LL;
const int MAX_PACKETS_PER_FRAME = 50000;

QString ffmpegError(int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromLocal8Bit(buffer);
}

QString videoFormText(const char *source)
{
    return QCoreApplication::translate("VideoForm", source);
}
} // namespace

struct VideoFrameDecoder::State
{
    AVFormatContext *format = nullptr;
    AVCodecContext *codec = nullptr;
    AVFrame *frame = nullptr;
    AVPacket *packet = nullptr;
    SwsContext *scaler = nullptr;
    int streamIndex = -1;
    int intervalMs = 100;
    bool flushSent = false;

    ~State()
    {
        sws_freeContext(scaler);
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&codec);
        avformat_close_input(&format);
    }
};

VideoFrameDecoder::VideoFrameDecoder(QObject *parent) : QObject(parent)
{
}

VideoFrameDecoder::~VideoFrameDecoder()
{
    close();
}

void VideoFrameDecoder::openVideo(const QString &path)
{
    close();
    State *state = new State;
    const QByteArray localPath = QFile::encodeName(path);
    int result = avformat_open_input(&state->format, localPath.constData(), nullptr, nullptr);
    if (result < 0) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("Could not open the video file: %1").arg(ffmpegError(result)));
        return;
    }

    result = avformat_find_stream_info(state->format, nullptr);
    if (result < 0) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("Could not read video stream information: %1").arg(ffmpegError(result)));
        return;
    }

    AVCodec *decoder = nullptr;
    state->streamIndex = av_find_best_stream(state->format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (state->streamIndex < 0 || !decoder) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("The selected file has no decodable video stream"));
        return;
    }

    AVStream *stream = state->format->streams[state->streamIndex];
    state->codec = avcodec_alloc_context3(decoder);
    if (!state->codec) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("Could not allocate the video decoder"));
        return;
    }
    result = avcodec_parameters_to_context(state->codec, stream->codecpar);
    if (result >= 0) {
        result = avcodec_open2(state->codec, decoder, nullptr);
    }
    if (result < 0) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("Could not start the video decoder: %1").arg(ffmpegError(result)));
        return;
    }

    const AVRational frameRate = av_guess_frame_rate(state->format, stream, nullptr);
    const double framesPerSecond = av_q2d(frameRate);
    if (framesPerSecond > 0.1 && framesPerSecond <= 240.0) {
        state->intervalMs = qBound(34, qRound(1000.0 / framesPerSecond), 1000);
    }

    state->frame = av_frame_alloc();
    state->packet = av_packet_alloc();
    if (!state->frame || !state->packet) {
        delete state;
        emit frameReady(QImage(), 0, videoFormText("Could not allocate video frame buffers"));
        return;
    }

    m_state = state;
    decodeNextFrame();
}

void VideoFrameDecoder::decodeNextFrame()
{
    if (!m_state) {
        emit frameReady(QImage(), 0, videoFormText("No video is open"));
        return;
    }

    int packetsRead = 0;
    int rewindsWithoutFrame = 0;
    while (packetsRead < MAX_PACKETS_PER_FRAME) {
        int result = avcodec_receive_frame(m_state->codec, m_state->frame);
        if (result == 0) {
            const int width = m_state->frame->width;
            const int height = m_state->frame->height;
            if (width <= 0 || height <= 0 || static_cast<qint64>(width) * height > MAX_VIDEO_PIXELS) {
                av_frame_unref(m_state->frame);
                emit frameReady(QImage(), 0, videoFormText("Video frame dimensions exceed the 32-megapixel limit"));
                close();
                return;
            }

            QImage image(width, height, QImage::Format_RGB888);
            if (image.isNull()) {
                av_frame_unref(m_state->frame);
                emit frameReady(QImage(), 0, videoFormText("Could not allocate a video frame image"));
                close();
                return;
            }

            m_state->scaler = sws_getCachedContext(m_state->scaler,
                                                   width,
                                                   height,
                                                   static_cast<AVPixelFormat>(m_state->frame->format),
                                                   width,
                                                   height,
                                                   AV_PIX_FMT_RGB24,
                                                   SWS_BILINEAR,
                                                   nullptr,
                                                   nullptr,
                                                   nullptr);
            if (!m_state->scaler) {
                av_frame_unref(m_state->frame);
                emit frameReady(QImage(), 0, videoFormText("Could not convert the decoded video frame"));
                close();
                return;
            }

            uint8_t *destinationData[4] = {image.bits(), nullptr, nullptr, nullptr};
            int destinationLinesize[4] = {image.bytesPerLine(), 0, 0, 0};
            const int rows = sws_scale(m_state->scaler,
                                       m_state->frame->data,
                                       m_state->frame->linesize,
                                       0,
                                       height,
                                       destinationData,
                                       destinationLinesize);
            av_frame_unref(m_state->frame);
            if (rows != height) {
                emit frameReady(QImage(), 0, videoFormText("Could not convert the complete video frame"));
                close();
                return;
            }

            emit frameReady(image, m_state->intervalMs, QString());
            return;
        }

        if (result == AVERROR_EOF) {
            result = av_seek_frame(m_state->format, m_state->streamIndex, 0, AVSEEK_FLAG_BACKWARD);
            if (result < 0) {
                emit frameReady(QImage(), 0, videoFormText("Could not restart the video: %1").arg(ffmpegError(result)));
                close();
                return;
            }
            avcodec_flush_buffers(m_state->codec);
            m_state->flushSent = false;
            if (++rewindsWithoutFrame > 1) {
                emit frameReady(QImage(), 0, videoFormText("The video contains no decodable frames"));
                close();
                return;
            }
            continue;
        }

        if (result != AVERROR(EAGAIN)) {
            emit frameReady(QImage(), 0, videoFormText("Could not decode the video frame: %1").arg(ffmpegError(result)));
            close();
            return;
        }

        if (m_state->flushSent) {
            result = av_seek_frame(m_state->format, m_state->streamIndex, 0, AVSEEK_FLAG_BACKWARD);
            if (result < 0) {
                emit frameReady(QImage(), 0, videoFormText("Could not restart the video: %1").arg(ffmpegError(result)));
                close();
                return;
            }
            avcodec_flush_buffers(m_state->codec);
            m_state->flushSent = false;
            if (++rewindsWithoutFrame > 1) {
                emit frameReady(QImage(), 0, videoFormText("The video contains no decodable frames"));
                close();
                return;
            }
            continue;
        }

        result = av_read_frame(m_state->format, m_state->packet);
        if (result == AVERROR_EOF) {
            result = avcodec_send_packet(m_state->codec, nullptr);
            if (result < 0 && result != AVERROR_EOF) {
                emit frameReady(QImage(), 0, videoFormText("Could not finish the video stream: %1").arg(ffmpegError(result)));
                close();
                return;
            }
            m_state->flushSent = true;
            continue;
        }
        if (result < 0) {
            emit frameReady(QImage(), 0, videoFormText("Could not read the video stream: %1").arg(ffmpegError(result)));
            close();
            return;
        }

        if (m_state->packet->stream_index == m_state->streamIndex) {
            result = avcodec_send_packet(m_state->codec, m_state->packet);
            av_packet_unref(m_state->packet);
            if (result < 0 && result != AVERROR(EAGAIN)) {
                emit frameReady(QImage(), 0, videoFormText("Could not submit a video packet: %1").arg(ffmpegError(result)));
                close();
                return;
            }
        } else {
            av_packet_unref(m_state->packet);
        }
        ++packetsRead;
    }

    emit frameReady(QImage(), 0, videoFormText("The video decoder did not produce a frame"));
    close();
}

void VideoFrameDecoder::close()
{
    delete m_state;
    m_state = nullptr;
}
