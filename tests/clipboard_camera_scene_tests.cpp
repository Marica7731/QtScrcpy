#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <iostream>

#include "../QtScrcpy/ui/clipboardcamerasceneaction.h"
#include "../QtScrcpy/ui/clipboardvideopath.h"

namespace
{
int assertionCount = 0;

struct ActionResult
{
    bool completed = false;
    bool success = false;
    QString message;
};

bool require(bool condition, const char *message)
{
    ++assertionCount;
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
    }
    return condition;
}

QImage makePatternImage()
{
    QImage image(160, 120, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            image.setPixel(x, y, ((x / 10 + y / 10) % 2) ? qRgb(0, 0, 0) : qRgb(255, 255, 255));
        }
    }
    return image;
}

QByteArray pngBytes(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (buffer.open(QIODevice::WriteOnly)) {
        image.save(&buffer, "PNG");
    }
    return bytes;
}

ActionResult runAction(ClipboardCameraSceneAction &action, const QImage &image, const QString &serial)
{
    ActionResult result;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&action, &ClipboardCameraSceneAction::finished, &loop,
                     [&result, &loop](bool success, const QString &message) {
        result.completed = true;
        result.success = success;
        result.message = message;
        loop.quit();
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    action.setCameraSceneImage(image, serial);
    if (!result.completed) {
        timeout.start(60000);
        loop.exec();
    }
    return result;
}

QList<QJsonObject> readCalls(const QString &path)
{
    QList<QJsonObject> calls;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return calls;
    }
    while (!file.atEnd()) {
        const QJsonDocument document = QJsonDocument::fromJson(file.readLine());
        if (document.isObject()) {
            calls.append(document.object());
        }
    }
    return calls;
}

int fakeAdbMain(QCoreApplication &app)
{
    const QStringList arguments = app.arguments().mid(1);
    const QString logPath = QString::fromLocal8Bit(qgetenv("QT_SCRCPY_FAKE_ADB_LOG"));
    if (arguments.size() != 6 || arguments.at(0) != QStringLiteral("-s") ||
        arguments.at(2) != QStringLiteral("emu")) {
        std::cerr << "unexpected fake adb arguments" << std::endl;
        return 2;
    }

    QJsonArray jsonArguments;
    for (const QString &argument : arguments) {
        jsonArguments.append(argument);
    }
    QJsonObject call;
    call.insert(QStringLiteral("arguments"), jsonArguments);
    QString errorMessage;
    if (arguments.at(3) == QStringLiteral("virtualscene-image") && arguments.at(4) == QStringLiteral("wall")) {
        QFile imageFile(arguments.last());
        if (!imageFile.open(QIODevice::ReadOnly)) {
            std::cerr << "camera scene image is missing" << std::endl;
            return 2;
        }
        const QByteArray imageBytes = imageFile.readAll();
        QImage decodedImage;
        const bool imageDecoded = decodedImage.loadFromData(imageBytes, "PNG");
        call.insert(QStringLiteral("image_sha256"), QString::fromLatin1(QCryptographicHash::hash(imageBytes, QCryptographicHash::Sha256).toHex()));
        call.insert(QStringLiteral("image_decoded"), imageDecoded);
        if (!imageDecoded) {
            errorMessage = QStringLiteral("camera scene image is not a readable PNG");
        } else if (qgetenv("QT_SCRCPY_FAKE_ADB_MODE") == "reject-scene") {
            errorMessage = QStringLiteral("KO: virtualscene-image is unavailable");
        }
    } else if (arguments.at(3) == QStringLiteral("automation") && arguments.at(4) == QStringLiteral("play")) {
        call.insert(QStringLiteral("command"), QStringLiteral("position-camera"));
        if (qgetenv("QT_SCRCPY_FAKE_ADB_MODE") == "reject-position") {
            errorMessage = QStringLiteral("KO: camera positioning macro failed");
        }
    } else {
        std::cerr << "unexpected fake adb command" << std::endl;
        return 2;
    }
    QFile log(logPath);
    if (!log.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        std::cerr << "could not write fake adb log" << std::endl;
        return 2;
    }
    log.write(QJsonDocument(call).toJson(QJsonDocument::Compact));
    log.write("\n");
    log.close();

    if (qgetenv("QT_SCRCPY_FAKE_ADB_MODE") == "delay-scene" &&
        arguments.at(3) == QStringLiteral("virtualscene-image")) {
        QThread::msleep(2000);
    }

    if (!errorMessage.isEmpty()) {
        std::cerr << errorMessage.toUtf8().constData() << std::endl;
        return 1;
    }
    std::cout << "OK" << std::endl;
    return 0;
}

int runTests()
{
    bool ok = true;
    const QImage image = makePatternImage();
    const QByteArray expectedPng = pngBytes(image);
    QTemporaryDir temporaryDirectory;
    ok &= require(temporaryDirectory.isValid(), "creates the fake adb test directory");
    if (!temporaryDirectory.isValid()) {
        return 1;
    }

    const QString sdkRoot = temporaryDirectory.filePath(QStringLiteral("fake-sdk"));
    const QString macroPath = QDir(sdkRoot).filePath(
        QStringLiteral("emulator/resources/macros/Walk_to_image_room"));
    QDir().mkpath(QFileInfo(macroPath).absolutePath());
    QFile macro(macroPath);
    if (!macro.open(QIODevice::WriteOnly) || macro.write("test-macro", 10) != 10) {
        std::cerr << "could not create fake emulator camera macro" << std::endl;
        return 1;
    }
    macro.close();
    qputenv("ANDROID_SDK_ROOT", sdkRoot.toLocal8Bit());

    const QString fakeAdbLog = temporaryDirectory.filePath(QStringLiteral("fake-adb.jsonl"));
    qputenv("QT_SCRCPY_FAKE_ADB", "1");
    qputenv("QT_SCRCPY_FAKE_ADB_LOG", fakeAdbLog.toLocal8Bit());
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "accept");

    ClipboardCameraSceneAction emulatorAction(QCoreApplication::applicationFilePath());
    const ActionResult emulatorResult = runAction(emulatorAction, image, QStringLiteral("emulator-5554"));
    const QList<QJsonObject> emulatorCalls = readCalls(fakeAdbLog);
    ok &= require(emulatorResult.completed && emulatorResult.success,
                  "places a clipboard image into the emulator virtual camera scene");
    ok &= require(emulatorResult.message.contains(QStringLiteral("Emulator camera scene")),
                  "reports the actual destination instead of claiming a QR scan");
    ok &= require(emulatorCalls.size() == 2,
                  "updates the scene and positions the virtual camera for an image");
    if (!emulatorCalls.isEmpty()) {
        const QJsonArray arguments = emulatorCalls.first().value(QStringLiteral("arguments")).toArray();
        ok &= require(arguments.size() == 6 && arguments.at(0).toString() == QStringLiteral("-s") &&
                          arguments.at(1).toString() == QStringLiteral("emulator-5554") &&
                          arguments.at(2).toString() == QStringLiteral("emu") &&
                          arguments.at(3).toString() == QStringLiteral("virtualscene-image") &&
                          arguments.at(4).toString() == QStringLiteral("wall"),
                      "uses the emulator virtual scene API for the selected serial");
        ok &= require(emulatorCalls.first().value(QStringLiteral("image_decoded")).toBool() &&
                          emulatorCalls.first().value(QStringLiteral("image_sha256")).toString() ==
                              QString::fromLatin1(QCryptographicHash::hash(expectedPng, QCryptographicHash::Sha256).toHex()),
                      "passes the original clipboard image bytes through a temporary PNG");
        bool hasForbiddenAction = false;
        for (const QJsonValue &argument : arguments) {
            const QString value = argument.toString();
            hasForbiddenAction = hasForbiddenAction || value.contains(QStringLiteral("am start"), Qt::CaseInsensitive) ||
                                 value.contains(QStringLiteral("Pictures"), Qt::CaseInsensitive) ||
                                 value.contains(QStringLiteral("/sdcard"), Qt::CaseInsensitive);
        }
        ok &= require(!hasForbiddenAction,
                      "does not launch the QR payload or save it to the phone gallery");
        const QJsonArray positionArguments = emulatorCalls.last().value(QStringLiteral("arguments")).toArray();
        ok &= require(emulatorCalls.last().value(QStringLiteral("command")).toString() == QStringLiteral("position-camera") &&
                          positionArguments.size() == 6 && positionArguments.at(3).toString() == QStringLiteral("automation") &&
                          positionArguments.at(4).toString() == QStringLiteral("play") &&
                          positionArguments.at(5).toString() == macroPath,
                      "moves the emulator camera to the image wall through the installed SDK macro");
    }

    QFile::remove(fakeAdbLog);
    const QString videoFixture = QString::fromLocal8Bit(QT_SCRCPY_TEST_VIDEO_FIXTURE_PATH);
    ok &= require(QFileInfo(videoFixture).isFile(), "loads the small local video playback fixture");
    QMimeData clipboardVideo;
    clipboardVideo.setUrls(QList<QUrl>() << QUrl::fromLocalFile(videoFixture));
    ok &= require(localVideoPathFromClipboard(&clipboardVideo) == QFileInfo(videoFixture).absoluteFilePath(),
                  "recognizes a copied local video file from clipboard URLs");
    QMimeData clipboardWebUrl;
    clipboardWebUrl.setUrls(QList<QUrl>() << QUrl(QStringLiteral("https://example.invalid/video.mp4")));
    ok &= require(localVideoPathFromClipboard(&clipboardWebUrl).isEmpty(),
                  "does not fetch or treat a remote URL as a local clipboard video");
    const QString plainTextPath = temporaryDirectory.filePath(QStringLiteral("not-a-video.txt"));
    QFile plainText(plainTextPath);
    ok &= require(plainText.open(QIODevice::WriteOnly | QIODevice::Text),
                  "creates the ordinary text file used by clipboard routing");
    if (plainText.isOpen()) {
        ok &= require(plainText.write("not a video") == 11,
                      "writes the ordinary text file used by clipboard routing");
        plainText.close();
    }
    QMimeData clipboardTextFile;
    clipboardTextFile.setUrls(QList<QUrl>() << QUrl::fromLocalFile(plainTextPath));
    ok &= require(localVideoPathFromClipboard(&clipboardTextFile).isEmpty(),
                  "does not route an ordinary copied text file into video playback");
    if (QFileInfo(videoFixture).isFile()) {
        ActionResult videoResult;
        QList<QJsonObject> videoCalls;
        {
        ClipboardCameraSceneAction videoAction(QCoreApplication::applicationFilePath());
        QEventLoop videoLoop;
        QTimer videoStopTimer;
        videoStopTimer.setInterval(100);
        QObject::connect(&videoAction, &ClipboardCameraSceneAction::finished, &videoLoop,
                         [&videoResult, &videoLoop](bool success, const QString &message) {
            videoResult.completed = true;
            videoResult.success = success;
            videoResult.message = message;
            videoLoop.quit();
        });
        QObject::connect(&videoStopTimer, &QTimer::timeout, &videoAction,
                         [&videoAction, &videoFixture, &videoStopTimer, &fakeAdbLog]() {
            int sceneCalls = 0;
            for (const QJsonObject &call : readCalls(fakeAdbLog)) {
                const QJsonArray arguments = call.value(QStringLiteral("arguments")).toArray();
                if (arguments.size() == 6 && arguments.at(3).toString() == QStringLiteral("virtualscene-image")) {
                    ++sceneCalls;
                }
            }
            if (sceneCalls >= 8) {
                videoStopTimer.stop();
                videoAction.setCameraSceneVideo(videoFixture, QStringLiteral("emulator-5554"));
            }
        });
        videoAction.setCameraSceneVideo(videoFixture, QStringLiteral("emulator-5554"));
        if (!videoResult.completed) {
            videoStopTimer.start();
            QTimer::singleShot(30000, &videoLoop, &QEventLoop::quit);
            videoLoop.exec();
        }

        videoCalls = readCalls(fakeAdbLog);
        int retainedForRenderer = 0;
        for (const QJsonObject &call : videoCalls) {
            const QJsonArray arguments = call.value(QStringLiteral("arguments")).toArray();
            if (arguments.size() == 6 && arguments.at(3).toString() == QStringLiteral("virtualscene-image")) {
                retainedForRenderer += QFileInfo(arguments.last().toString()).isFile() ? 1 : 0;
            }
        }
        ok &= require(retainedForRenderer >= 1, "keeps submitted PNGs available after the console acknowledges them");
        } // The action owns and removes retained files on destruction.
        if (!videoResult.completed || !videoResult.success || videoCalls.isEmpty()) {
            std::cerr << "Video playback diagnostic: completed=" << videoResult.completed
                      << ", success=" << videoResult.success
                      << ", message=" << videoResult.message.toUtf8().constData()
                      << ", fake adb calls=" << videoCalls.size() << std::endl;
        }
        int videoSceneCalls = 0;
        int videoPositionCalls = 0;
        QSet<QString> frameHashes;
        QSet<QString> framePaths;
        bool temporaryFramesRemoved = true;
        for (const QJsonObject &call : videoCalls) {
            const QJsonArray arguments = call.value(QStringLiteral("arguments")).toArray();
            if (arguments.size() < 5) {
                continue;
            }
            if (arguments.at(3).toString() == QStringLiteral("virtualscene-image")) {
                ++videoSceneCalls;
                frameHashes.insert(call.value(QStringLiteral("image_sha256")).toString());
                framePaths.insert(arguments.last().toString());
                temporaryFramesRemoved &= !QFileInfo(arguments.last().toString()).exists();
            } else if (call.value(QStringLiteral("command")).toString() == QStringLiteral("position-camera")) {
                ++videoPositionCalls;
            }
        }
        ok &= require(videoResult.completed && videoResult.success &&
                          videoResult.message.contains(QStringLiteral("stopped"), Qt::CaseInsensitive),
                      "loops clipboard video frames until playback is stopped");
        ok &= require(videoSceneCalls >= 4 && frameHashes.size() >= 2,
                      "decodes and applies multiple distinct frames instead of a still image");
        ok &= require(framePaths.size() == videoSceneCalls,
                      "uses a unique filename for every frame so emulator texture caches cannot freeze playback");
        ok &= require(videoPositionCalls == 1,
                      "positions the emulator camera once and leaves it in place during playback");
        ok &= require(temporaryFramesRemoved,
                      "removes retained frame images when the action is destroyed");
    }

    if (QFileInfo(videoFixture).isFile()) {
        QFile::remove(fakeAdbLog);
        qputenv("QT_SCRCPY_FAKE_ADB_MODE", "delay-scene");
        QString inFlightPath;
        {
            ClipboardCameraSceneAction action(QCoreApplication::applicationFilePath());
            QEventLoop loop;
            QTimer poll;
            QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
                for (const QJsonObject &call : readCalls(fakeAdbLog)) {
                    const QJsonArray args = call.value(QStringLiteral("arguments")).toArray();
                    if (args.size() == 6 && args.at(3).toString() == QStringLiteral("virtualscene-image")) {
                        inFlightPath = args.last().toString();
                        action.stopVideoPlayback(false);
                        loop.quit();
                        break;
                    }
                }
            });
            action.setCameraSceneVideo(videoFixture, QStringLiteral("emulator-5554"));
            poll.start(50);
            QTimer::singleShot(30000, &loop, &QEventLoop::quit);
            loop.exec();
            ok &= require(!inFlightPath.isEmpty() && QFileInfo(inFlightPath).isFile(),
                          "keeps an in-flight scene PNG after playback is stopped");
        }
        ok &= require(!inFlightPath.isEmpty() && !QFileInfo(inFlightPath).exists(),
                      "cleans up the in-flight PNG when the action is destroyed");
        qputenv("QT_SCRCPY_FAKE_ADB_MODE", "accept");
    }

    const int callsBeforePhysicalDevice = readCalls(fakeAdbLog).size();
    ClipboardCameraSceneAction physicalAction(QCoreApplication::applicationFilePath());
    const ActionResult physicalResult = runAction(physicalAction, image, QStringLiteral("HA2LZ1VA"));
    ok &= require(physicalResult.completed && !physicalResult.success &&
                      physicalResult.message.contains(QStringLiteral("Android Emulator"), Qt::CaseInsensitive),
                  "reports that clipboard camera scene playback is emulator-only");
    ok &= require(readCalls(fakeAdbLog).size() == callsBeforePhysicalDevice,
                  "does not issue camera or gallery commands to a physical device");

    ClipboardCameraSceneAction physicalVideoAction(QCoreApplication::applicationFilePath());
    ActionResult physicalVideoResult;
    QEventLoop physicalVideoLoop;
    QObject::connect(&physicalVideoAction, &ClipboardCameraSceneAction::finished, &physicalVideoLoop,
                     [&physicalVideoResult, &physicalVideoLoop](bool success, const QString &message) {
        physicalVideoResult.completed = true;
        physicalVideoResult.success = success;
        physicalVideoResult.message = message;
        physicalVideoLoop.quit();
    });
    physicalVideoAction.setCameraSceneVideo(videoFixture, QStringLiteral("HA2LZ1VA"));
    ok &= require(physicalVideoResult.completed && !physicalVideoResult.success &&
                      physicalVideoResult.message.contains(QStringLiteral("Android Emulator"), Qt::CaseInsensitive),
                  "rejects physical camera injection before starting video decode or ADB");
    ok &= require(readCalls(fakeAdbLog).size() == callsBeforePhysicalDevice,
                  "does not send video frames or gallery commands to a physical device");

    QFile::remove(fakeAdbLog);
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "reject-scene");
    ClipboardCameraSceneAction rejectedEmulatorAction(QCoreApplication::applicationFilePath());
    const ActionResult rejectedResult = runAction(rejectedEmulatorAction, image, QStringLiteral("emulator-5554"));
    const QList<QJsonObject> rejectedCalls = readCalls(fakeAdbLog);
    ok &= require(rejectedResult.completed && !rejectedResult.success,
                  "reports an emulator that does not support virtual scene updates");
    ok &= require(rejectedCalls.size() == 1,
                  "does not fall back to launching a URL or opening Gallery after emulator rejection");

    QFile::remove(fakeAdbLog);
    qputenv("QT_SCRCPY_FAKE_ADB_MODE", "reject-position");
    ClipboardCameraSceneAction rejectedPositionAction(QCoreApplication::applicationFilePath());
    const ActionResult rejectedPositionResult = runAction(rejectedPositionAction, image, QStringLiteral("emulator-5554"));
    const QList<QJsonObject> rejectedPositionCalls = readCalls(fakeAdbLog);
    ok &= require(rejectedPositionResult.completed && !rejectedPositionResult.success &&
                      rejectedPositionResult.message.contains(QStringLiteral("scene was updated"), Qt::CaseInsensitive),
                  "distinguishes a camera-positioning failure after the scene image was applied");
    ok &= require(rejectedPositionCalls.size() == 2,
                  "does not hide or retry a failed camera positioning command");

    QFile::remove(fakeAdbLog);
    qunsetenv("ANDROID_SDK_ROOT");
    qunsetenv("ANDROID_HOME");
    ClipboardCameraSceneAction missingMacroAction(QCoreApplication::applicationFilePath());
    const ActionResult missingMacroResult = runAction(missingMacroAction, image, QStringLiteral("emulator-5554"));
    ok &= require(missingMacroResult.completed && !missingMacroResult.success &&
                      missingMacroResult.message.contains(QStringLiteral("Walk_to_image_room")),
                  "reports a missing emulator positioning macro before changing the scene");
    ok &= require(readCalls(fakeAdbLog).isEmpty(),
                  "does not partially update the camera scene when its positioning macro is unavailable");

    ClipboardCameraSceneAction missingAdbAction{QString()};
    const ActionResult missingAdbResult = runAction(missingAdbAction, image, QStringLiteral("emulator-5554"));
    ok &= require(missingAdbResult.completed && !missingAdbResult.success &&
                      missingAdbResult.message.contains(QStringLiteral("ADB executable path")),
                  "reports a missing ADB executable before starting a process");

    ClipboardCameraSceneAction invalidImageAction(QCoreApplication::applicationFilePath());
    const ActionResult invalidImageResult = runAction(invalidImageAction, QImage(), QStringLiteral("emulator-5554"));
    ok &= require(invalidImageResult.completed && !invalidImageResult.success &&
                      invalidImageResult.message.contains(QStringLiteral("Clipboard image")),
                  "rejects an invalid image before starting a process");

    qunsetenv("QT_SCRCPY_FAKE_ADB");
    qunsetenv("QT_SCRCPY_FAKE_ADB_LOG");
    qunsetenv("QT_SCRCPY_FAKE_ADB_MODE");
    if (ok) {
        std::cout << "QtScrcpy camera scene tests passed (" << assertionCount << " assertions).\n";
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
        ClipboardCameraSceneAction action(adbPath);
        const ActionResult result = runAction(action, makePatternImage(), serial);
        std::cout << result.message.toUtf8().constData() << std::endl;
        return result.completed && result.success ? 0 : 1;
    }

    return runTests();
}
