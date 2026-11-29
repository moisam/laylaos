#include <QApplication>
#include <QCommandLineParser>
#include <QWidget>
#include <QMainWindow>
#include <QVBoxLayout>
#include <QPushButton>
#include <QLabel>
#include <QProgressBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QTimer>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include "audiorecorder.h"

#define ICON_PATH               "/usr/share/gui/icons"
#define APPICON_PATH            ICON_PATH "/recorder.png"


int main(int argc, char *argv[])
{
    setenv("QT_AUDIO_BACKEND", "pulseaudio", 1);
    setenv("QT_MEDIA_BACKEND", "gstreamer", 1);

    QApplication app(argc, argv);

    QMainWindow window;
    window.setWindowTitle("Voice Recorder");
    window.setWindowIcon(QIcon(APPICON_PATH));
    window.resize(300, 220);

    QWidget *centralWidget = new QWidget(&window);
    window.setCentralWidget(centralWidget);

    QVBoxLayout *layout = new QVBoxLayout(centralWidget);

    QLabel *statusLabel = new QLabel("Status: Ready", centralWidget);
    statusLabel->setAlignment(Qt::AlignCenter);
    layout->addWidget(statusLabel);

    // Live VU volume progress meter
    QProgressBar *vuMeter = new QProgressBar(centralWidget);
    vuMeter->setRange(0, 100);
    vuMeter->setValue(0);
    vuMeter->setTextVisible(false);
    layout->addWidget(vuMeter);

    QPushButton *recordButton = new QPushButton("Record New Audio", centralWidget);
    layout->addWidget(recordButton);

    QPushButton *playButton = new QPushButton("Play WAV File", centralWidget);
    layout->addWidget(playButton);

    QPushButton *stopButton = new QPushButton("Stop Current Action", centralWidget);
    stopButton->setEnabled(false);
    layout->addWidget(stopButton);

    AudioRecorder recorder(&window);

    auto resetUiState = [&]()
    {
        statusLabel->setText("Status: Ready");
        vuMeter->setValue(0);
        recordButton->setEnabled(true);
        playButton->setEnabled(true);
        stopButton->setEnabled(false);
    };

    // Connect the raw internal level data to the progress bar
    recorder.setVolumeLevelCallback([vuMeter](double rmsVolume)
    {
        // Map normal root mean square metrics (0.0 to 1.0) to 0-100
        int progressValue = static_cast<int>(rmsVolume * 200.0); // Amplified for micro input
        if(progressValue > 100) progressValue = 100;
        vuMeter->setValue(progressValue);
    });

    recorder.setPlaybackFinishedCallback([&]()
    {
        resetUiState();
    });

    auto triggerRecordAction = [&]()
    {
        if(recorder.isRecording() || recorder.isPlaying()) return;

        QString path = QFileDialog::getSaveFileName(&window, "Record Path Location", "", "Waveform Audio Files (*.wav);;All Files (*)");

        if(!path.isEmpty())
        {
            QFileInfo fileInfo(path);
            if(fileInfo.suffix().isEmpty())
            {
                path += ".wav";
            }

            if(recorder.startRecording(path))
            {
                statusLabel->setText("Status: Recording...");
                recordButton->setEnabled(false);
                playButton->setEnabled(false);
                stopButton->setEnabled(true);
            }
        }
    };

    auto triggerOpenPlaybackAction = [&](const QString &forcedPath = QString())
    {
        if(recorder.isRecording() || recorder.isPlaying()) return;

        QString path = forcedPath;

        if(path.isEmpty())
        {
            path = QFileDialog::getOpenFileName(&window, "Open Capture File", "", "Waveform Audio Files (*.wav);;All Files (*)");
        }

        if(!path.isEmpty())
        {
            if(recorder.startPlayback(path))
            {
                statusLabel->setText("Status: Playing audio...");
                recordButton->setEnabled(false);
                playButton->setEnabled(false);
                stopButton->setEnabled(true);
            }
        }
    };

    auto triggerStopAction = [&]()
    {
        if(recorder.isRecording()) recorder.stopRecording();
        if(recorder.isPlaying()) recorder.stopPlayback();
        resetUiState();
    };

    QObject::connect(recordButton, &QPushButton::clicked, triggerRecordAction);
    QObject::connect(playButton, &QPushButton::clicked, [&]() { triggerOpenPlaybackAction(QString()); });
    QObject::connect(stopButton, &QPushButton::clicked, triggerStopAction);

    QMenuBar *menuBar = window.menuBar();
    QMenu *fileMenu = menuBar->addMenu("&File");
    QMenu *helpMenu = menuBar->addMenu("&Help");

    // Open Action (Ctrl+O)
    QAction *openAction = new QAction("&Open File", &window);
    openAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_O));
    fileMenu->addAction(openAction);
    QObject::connect(openAction, &QAction::triggered, [&]() { triggerOpenPlaybackAction(QString()); });

    // Record Action (Ctrl+R)
    QAction *recordAction = new QAction("&Start Recording", &window);
    recordAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_R));
    fileMenu->addAction(recordAction);
    QObject::connect(recordAction, &QAction::triggered, triggerRecordAction);

    // Stop Action (Ctrl+S)
    QAction *stopAction = new QAction("&Stop Operation", &window);
    stopAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_S));
    fileMenu->addAction(stopAction);
    QObject::connect(stopAction, &QAction::triggered, triggerStopAction);

    fileMenu->addSeparator();

    // Quit Action (Ctrl+Q)
    QAction *quitAction = new QAction("&Quit", &window);
    quitAction->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q));
    fileMenu->addAction(quitAction);
    QObject::connect(quitAction, &QAction::triggered, [&]() { triggerStopAction(); app.quit(); });

    // Shortcuts Dialog Box
    QAction *shortcutsAction = new QAction("&Keyboard Shortcuts", &window);
    helpMenu->addAction(shortcutsAction);
    QObject::connect(shortcutsAction, &QAction::triggered, [&]()
    {
        QMessageBox msgBox(&window);
        msgBox.setWindowTitle("Keyboard Shortcuts");
        msgBox.setTextFormat(Qt::MarkdownText);

        msgBox.setText(
            "| Shortcut | Action |\n"
            "| :--- | :--- |\n"
            "| **Ctrl + O** | Open and play a .raw file |\n"
            "| **Ctrl + R** | Start voice recording |\n"
            "| **Ctrl + S** | Stop the current recording or playback activity |\n"
            "| **Ctrl + Q** | Quit program |\n"
        );

        msgBox.setIcon(QMessageBox::Information);
        msgBox.exec();
    });

    // About Dialog Box
    QAction *aboutAction = new QAction("&About", &window);
    helpMenu->addAction(aboutAction);
    QObject::connect(aboutAction, &QAction::triggered, [&]()
    {
        QMessageBox msgBox(&window);
        msgBox.setWindowTitle("About Voice Recorder");
        msgBox.setTextFormat(Qt::MarkdownText);

        msgBox.setText(
            "Voice recording and playback utility built using **Qt 6**.\n\n"
            "Tailored to run seamlessly across traditional GNU/Linux host environments, LaylaOS, and "
            "custom bare-metal hobby operating system platforms."
        );

        msgBox.setIcon(QMessageBox::Information);
        msgBox.exec();
    });
    
    window.show();

    // Command line args
    QCommandLineParser parser;
    parser.setApplicationDescription("LaylaOS Voice Recorder");
    parser.addHelpOption();
    parser.addPositionalArgument("file", "Optional raw PCM file to play.");
    parser.process(app);

    const QStringList positionalArgs = parser.positionalArguments();
    if(!positionalArgs.isEmpty())
    {
        QString inputFilePath = positionalArgs.first();

        // Delay invocation slightly to let the UI populate fully
        QMetaObject::invokeMethod(&window, [=, &triggerOpenPlaybackAction]()
        {
            triggerOpenPlaybackAction(inputFilePath);
        }, Qt::QueuedConnection);
    }

    return app.exec();
}

