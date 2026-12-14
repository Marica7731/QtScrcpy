#include "videoframedecoder.h"

#include <QtGlobal>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QtMath>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <wrl/client.h>
#include <climits>
#include <cstring>
#include <string>
#else
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libswscale/swscale.h>
}
#endif

namespace
{
const qint64 MAX_VIDEO_PIXELS = 32LL * 1024LL * 1024LL;
const int MAX_PACKETS_PER_FRAME = 50000;

#ifdef Q_OS_WIN
QString mediaFoundationError(HRESULT error)
{
    return QStringLiteral("0x%1").arg(static_cast<quint32>(error), 8, 16, QLatin1Char('0'));
}
#else
QString ffmpegError(int error)
{
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromLocal8Bit(buffer);
}
#endif

QString videoFormText(const char *source)
{
    return QCoreApplication::translate("VideoForm", source);
}
} // namespace

struct VideoFrameDecoder::State
{
#ifdef Q_OS_WIN
    Microsoft::WRL::ComPtr<IMFSourceReader> reader;
    UINT32 width = 0;
    UINT32 height = 0;
    LONG stride = 0;
    int intervalMs = 100;
    bool mediaFoundationStarted = false;
    bool comInitialized = false;

    ~State()
    {
        reader.Reset();
        if (mediaFoundationStarted) {
            MFShutdown();
        }
        if (comInitialized) {
            CoUninitialize();
        }
    }
#else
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
#endif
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
#ifdef Q_OS_WIN
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (comResult == S_OK || comResult == S_FALSE) {
        state->comInitialized = true;
    } else if (comResult != RPC_E_CHANGED_MODE) {
        delete state;
        emit frameReady(QImage(), 0,
                        videoFormText("Could not start the video decoder: %1")
                            .arg(mediaFoundationError(comResult)));
        return;
    }

    HRESULT result = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(result)) {
        delete state;
        emit frameReady(QImage(), 0,
                        videoFormText("Could not start the video decoder: %1")
                            .arg(mediaFoundationError(result)));
        return;
    }
    state->mediaFoundationStarted = true;

    Microsoft::WRL::ComPtr<IMFAttributes> readerAttributes;
    result = MFCreateAttributes(&readerAttributes, 1);
    if (SUCCEEDED(result)) {
        result = readerAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    const std::wstring nativePath = path.toStdWString();
    if (SUCCEEDED(result)) {
        result = MFCreateSourceReaderFromURL(nativePath.c_str(), readerAttributes.Get(), &state->reader);
    }
    if (FAILED(result)) {
        delete state;
        emit frameReady(QImage(), 0,
                        videoFormText("Could not open the video file: %1")
                            .arg(mediaFoundationError(result)));
        return;
    }

    result = state->reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(result)) {
        result = state->reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    }

    Microsoft::WRL::ComPtr<IMFMediaType> requestedType;
    if (SUCCEEDED(result)) {
        result = MFCreateMediaType(&requestedType);
    }
    if (SUCCEEDED(result)) {
        result = requestedType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    }
    if (SUCCEEDED(result)) {
        result = requestedType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    }
    if (SUCCEEDED(result)) {
        result = state->reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                     nullptr,
                                                     requestedType.Get());
    }
    if (FAILED(result)) {
        delete state;
        emit frameReady(QImage(), 0,
                        videoFormText("Could not start the video decoder: %1")
                            .arg(mediaFoundationError(result)));
        return;
    }

    Microsoft::WRL::ComPtr<IMFMediaType> currentType;
    result = state->reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &currentType);
    UINT64 frameSize = 0;
    if (SUCCEEDED(result)) {
        result = currentType->GetUINT64(MF_MT_FRAME_SIZE, &frameSize);
    }
    if (SUCCEEDED(result)) {
        state->width = static_cast<UINT32>(frameSize >> 32);
        state->height = static_cast<UINT32>(frameSize & 0xffffffffu);
        if (state->width == 0 || state->height == 0 ||
            static_cast<qint64>(state->width) * state->height > MAX_VIDEO_PIXELS ||
            state->width > static_cast<UINT32>(LONG_MAX / 4)) {
            result = E_INVALIDARG;
        }
    }
    if (FAILED(result)) {
        delete state;
        emit frameReady(QImage(), 0,
                        videoFormText("Could not read video stream information: %1")
                            .arg(mediaFoundationError(result)));
        return;
    }

    UINT32 stride = 0;
    if (SUCCEEDED(currentType->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) {
        state->stride = static_cast<LONG>(stride);
    } else {
        state->stride = static_cast<LONG>(state->width * 4);
    }

    UINT32 frameRateNumerator = 0;
    UINT32 frameRateDenominator = 0;
    if (SUCCEEDED(MFGetAttributeRatio(currentType.Get(), MF_MT_FRAME_RATE,
                                     &frameRateNumerator, &frameRateDenominator)) &&
        frameRateNumerator > 0 && frameRateDenominator > 0) {
        const double framesPerSecond = static_cast<double>(frameRateNumerator) / frameRateDenominator;
        if (framesPerSecond > 0.1 && framesPerSecond <= 240.0) {
            state->intervalMs = qBound(34, qRound(1000.0 / framesPerSecond), 1000);
        }
    }

    m_state = state;
    decodeNextFrame();
#else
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

    state->streamIndex = av_find_best_stream(state->format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVCodec *decoder = state->streamIndex < 0 ? nullptr :
        avcodec_find_decoder(state->format->streams[state->streamIndex]->codecpar->codec_id);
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
#endif
}

void VideoFrameDecoder::decodeNextFrame()
{
#ifdef Q_OS_WIN
    if (!m_state || !m_state->reader) {
        emit frameReady(QImage(), 0, videoFormText("No video is open"));
        return;
    }

    for (int attempts = 0; attempts < MAX_PACKETS_PER_FRAME; ++attempts) {
        DWORD streamIndex = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        HRESULT result = m_state->reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                      0,
                                                      &streamIndex,
                                                      &flags,
                                                      &timestamp,
                                                      &sample);
        Q_UNUSED(streamIndex);
        Q_UNUSED(timestamp);
        if (FAILED(result)) {
            emit frameReady(QImage(), 0,
                            videoFormText("Could not read the video stream: %1")
                                .arg(mediaFoundationError(result)));
            close();
            return;
        }

        if (sample) {
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
            result = sample->ConvertToContiguousBuffer(&buffer);
            if (FAILED(result)) {
                emit frameReady(QImage(), 0,
                                videoFormText("Could not decode the video frame: %1")
                                    .arg(mediaFoundationError(result)));
                close();
                return;
            }

            BYTE *source = nullptr;
            DWORD maximumLength = 0;
            DWORD currentLength = 0;
            result = buffer->Lock(&source, &maximumLength, &currentLength);
            Q_UNUSED(maximumLength);
            if (FAILED(result)) {
                emit frameReady(QImage(), 0,
                                videoFormText("Could not decode the video frame: %1")
                                    .arg(mediaFoundationError(result)));
                close();
                return;
            }

            const qint64 rowBytes = static_cast<qint64>(m_state->width) * 4;
            const qint64 sourceStride = m_state->stride;
            const qint64 absoluteStride = sourceStride < 0 ? -sourceStride : sourceStride;
            const qint64 requiredBytes = absoluteStride * (m_state->height - 1) + rowBytes;
            if (!source || absoluteStride < rowBytes || requiredBytes > currentLength) {
                buffer->Unlock();
                emit frameReady(QImage(), 0,
                                videoFormText("Could not convert the complete video frame"));
                close();
                return;
            }

            QImage image(m_state->width, m_state->height, QImage::Format_RGB32);
            if (image.isNull()) {
                buffer->Unlock();
                emit frameReady(QImage(), 0, videoFormText("Could not allocate a video frame image"));
                close();
                return;
            }
            for (UINT32 y = 0; y < m_state->height; ++y) {
                const UINT32 sourceY = sourceStride < 0 ? m_state->height - 1 - y : y;
                std::memcpy(image.scanLine(static_cast<int>(y)),
                            source + absoluteStride * sourceY,
                            static_cast<size_t>(rowBytes));
            }
            buffer->Unlock();
            emit frameReady(image, m_state->intervalMs, QString());
            return;
        }

        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            PROPVARIANT position;
            PropVariantInit(&position);
            position.vt = VT_I8;
            position.hVal.QuadPart = 0;
            result = m_state->reader->SetCurrentPosition(GUID_NULL, position);
            PropVariantClear(&position);
            if (FAILED(result)) {
                emit frameReady(QImage(), 0,
                                videoFormText("Could not restart the video: %1")
                                    .arg(mediaFoundationError(result)));
                close();
                return;
            }
        }
    }

    emit frameReady(QImage(), 0, videoFormText("The video decoder did not produce a frame"));
    close();
#else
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
            int destinationLinesize[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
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
#endif
}

void VideoFrameDecoder::close()
{
    delete m_state;
    m_state = nullptr;
}
