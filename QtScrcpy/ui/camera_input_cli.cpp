#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QTimer>

#include "clipboardcamerasceneaction.h"

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("QtScrcpyCameraInput"));
#ifdef Q_OS_MACOS
    QCoreApplication::addLibraryPath(QDir::cleanPath(
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("../PlugIns"))));
#endif

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "Play a local video file in an Android Emulator virtual camera scene."));
    parser.addHelpOption();

    QCommandLineOption serialOption(QStringList() << QStringLiteral("s") << QStringLiteral("serial"),
                                    QStringLiteral("Emulator serial, for example emulator-5554."),
                                    QStringLiteral("serial"));
    QCommandLineOption videoOption(QStringList() << QStringLiteral("v") << QStringLiteral("video"),
                                   QStringLiteral("Local video file to play in a loop."),
                                   QStringLiteral("path"));
    QCommandLineOption adbOption(QStringList() << QStringLiteral("adb"),
                                 QStringLiteral("ADB executable path. Defaults to adb beside this tool."),
                                 QStringLiteral("path"));
    QCommandLineOption sdkRootOption(QStringList() << QStringLiteral("sdk-root"),
                                     QStringLiteral("Android SDK root containing emulator/resources/macros."),
                                     QStringLiteral("path"));
    QCommandLineOption durationOption(QStringList() << QStringLiteral("duration-ms"),
                                      QStringLiteral("Playback duration before stopping (1..600000 ms)."),
                                      QStringLiteral("ms"),
                                      QStringLiteral("10000"));
    parser.addOption(serialOption);
    parser.addOption(videoOption);
    parser.addOption(adbOption);
    parser.addOption(sdkRootOption);
    parser.addOption(durationOption);
    parser.process(app);

    if (!parser.isSet(serialOption) || !parser.isSet(videoOption)) {
        QTextStream(stderr) << "Both --serial and --video are required.\n";
        parser.showHelp(2);
    }

    bool durationOk = false;
    const int durationMs = parser.value(durationOption).toInt(&durationOk);
    if (!durationOk || durationMs < 1 || durationMs > 600000) {
        QTextStream(stderr) << "--duration-ms must be between 1 and 600000.\n";
        return 2;
    }

    QString adbPath = parser.value(adbOption).trimmed();
    if (adbPath.isEmpty()) {
#ifdef Q_OS_WIN
        adbPath = QCoreApplication::applicationDirPath() + QStringLiteral("/adb.exe");
#else
        adbPath = QCoreApplication::applicationDirPath() + QStringLiteral("/adb");
#endif
    }
    if (!QFileInfo(adbPath).isFile()) {
        QTextStream(stderr) << "ADB executable was not found: " << adbPath << '\n';
        return 2;
    }
    const QString sdkRoot = parser.value(sdkRootOption).trimmed();
    if (!sdkRoot.isEmpty()) {
        qputenv("ANDROID_SDK_ROOT", QFile::encodeName(sdkRoot));
    }

    ClipboardCameraSceneAction action(adbPath);
    bool completed = false;
    int exitCode = 1;
    QObject::connect(&action, &ClipboardCameraSceneAction::statusChanged, &app,
                     [](const QString &message) { QTextStream(stdout) << message << '\n'; });
    QObject::connect(&action, &ClipboardCameraSceneAction::finished, &app,
                     [&app, &completed, &exitCode](bool success, const QString &message) {
        QTextStream(success ? stdout : stderr) << message << '\n';
        completed = true;
        exitCode = success ? 0 : 1;
        if (success) {
            // Let the emulator's asynchronous renderer consume the last submitted PNGs.
            QTimer::singleShot(4200, &app, [&app, exitCode]() { app.exit(exitCode); });
        } else {
            app.exit(exitCode);
        }
    });

    action.setCameraSceneVideo(parser.value(videoOption), parser.value(serialOption));
    if (completed) {
        return exitCode;
    }

    QTimer::singleShot(durationMs, &action, [&action]() { action.stopVideoPlayback(true); });
    return app.exec();
}
