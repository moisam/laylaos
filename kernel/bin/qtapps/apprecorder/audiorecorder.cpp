#include "audiorecorder.h"
#include <QAudioFormat>
#include <QDebug>

AudioRecorder::AudioRecorder(QObject *parent)
    : QObject(parent), m_isRecording(false), m_isPlaying(false), m_file(nullptr)
{
}

AudioRecorder::~AudioRecorder()
{
    stopRecording();
    stopPlayback();
}

void AudioRecorder::setVolumeLevelCallback(std::function<void(double)> callback)
{
    m_volumeCallback = callback;
}

void AudioRecorder::setPlaybackFinishedCallback(std::function<void()> callback)
{
    m_playbackFinishedCallback = callback;
}

bool AudioRecorder::startRecording(const QString &fileName)
{
    if(m_isRecording || m_isPlaying)
    {
        qWarning() << "cannot record: already recording/playing";
        return false;
    }

    m_audioSink.reset();
    m_file = new QFile(fileName);

    if(m_file == nullptr || !m_file->open(QIODevice::ReadWrite | QIODevice::Truncate))
    {
        qWarning() << "Failed to open output file:" << fileName;
        m_file = nullptr;
        return false;
    }

    // Reserve 44 bytes at the beginning for .WAV header
    WavHeader dummyHeader;
    m_file->write(reinterpret_cast<const char*>(&dummyHeader), sizeof(WavHeader));
    m_file->flush();

    QAudioFormat format;
    format.setSampleRate(48000);
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Int16);

    m_audioSource.reset(new QAudioSource(format, this));
    m_vuMeterDevice.reset(new AudioVUMeterIO(m_file, m_volumeCallback, this));

    if(!m_vuMeterDevice->openDevice())
    {
        qDebug() << "Failed to open VU meter.";
        m_file->close();
        m_file = nullptr;
        return false;
    }

    m_audioSource->start(m_vuMeterDevice.data());
    m_isRecording = true;

    //qDebug() << "Recording started.";

    return true;
}

void AudioRecorder::stopRecording()
{
    if(!m_isRecording) return;

    if(m_audioSource) m_audioSource->stop();
    if(m_vuMeterDevice) m_vuMeterDevice->close();

    if(m_file != nullptr)
    {
        m_file->flush();

        if(m_file->seek(0))
        {
            qint64 totalFileBytes = m_file->size();

            WavHeader finalHeader;
            finalHeader.fileSize = static_cast<uint32_t>(totalFileBytes - 8);
            finalHeader.dataSize = static_cast<uint32_t>(totalFileBytes - sizeof(WavHeader));

            // Write the valid metadata right over the top of the reserved 44 bytes
            m_file->write(reinterpret_cast<const char*>(&finalHeader), sizeof(WavHeader));
            m_file->flush();
        }
        else
        {
            qWarning() << "Failed to seek and write WAV header details.";
        }

        m_file->close();
        m_file = nullptr;
    }

    m_audioSource.reset();
    m_vuMeterDevice.reset();
    m_isRecording = false;

    //qDebug() << "Recording stopped.";
}

bool AudioRecorder::startPlayback(const QString &fileName)
{
    if(m_isRecording || m_isPlaying)
    {
        qWarning() << "cannot play: already recording/playing";
        return false;
    }

    m_audioSource.reset();
    m_vuMeterDevice.reset();

    if(m_file != nullptr && m_file->isOpen()) m_file->close();

    m_file = new QFile(fileName);
    if(!m_file->open(QIODevice::ReadOnly))
    {
        qWarning() << "Failed to open sound file:" << fileName;
        return false;
    }

    // Parse the incoming WAV file metadata
    WavHeader header;
    if(m_file->read(reinterpret_cast<char*>(&header), sizeof(WavHeader)) != sizeof(WavHeader))
    {
        qWarning() << "Failed to read WAV header:" << fileName;
        m_file->close();
        m_file = nullptr;
        return false;
    }

    // Quick verification check to ensure it's a real valid RIFF file
    if(std::strncmp(header.riffId, "RIFF", 4) != 0 || std::strncmp(header.waveId, "WAVE", 4) != 0)
    {
        qWarning() << "Selected file is not a standard WAV file.";
        m_file->close();
        m_file = nullptr;
        return false;
    }

    QAudioFormat format;
    format.setSampleRate(header.sampleRate);
    format.setChannelCount(header.numChannels);
    format.setSampleFormat(header.bitsPerSample == 16 ? QAudioFormat::Int16 : QAudioFormat::UInt8);

    m_audioSink.reset(new QAudioSink(format, this));

    connect(m_audioSink.data(), &QAudioSink::stateChanged, [this](QAudio::State newState)
    {
        QAudio::State sinkState = m_audioSink->state();
        QAudio::Error sinkError = m_audioSink->error();

        if(sinkError != QAudio::NoError)
            qDebug() << "Audio sink went from " << sinkState << " to " << newState << "(" << sinkError << ")";

        if(newState == QAudio::IdleState || newState == QAudio::StoppedState)
        {
            QMetaObject::invokeMethod(this, [this]()
            {
                this->stopPlayback();

                if(this->m_playbackFinishedCallback)
                {
                    this->m_playbackFinishedCallback();
                }
            }, Qt::QueuedConnection);
        }
    });

    m_file->seek(0);

    if(m_file->skip(44))
    {
        m_audioSink->start(m_file);

        if(m_audioSink->error() != QAudio::NoError)
        {
            qDebug() << "Error opening stream:" << m_audioSink->error();
        }
        else
        {
            m_isPlaying = true;
        }
    }
    else
    {
        qDebug() << "Failed to change file position";
    }

    //qDebug() << "Playback started.";

    return true;
}

void AudioRecorder::stopPlayback()
{
    if(!m_isPlaying) return;

    if(m_audioSink) m_audioSink->stop();

    if(m_file != nullptr)
    {
        m_file->close();
        m_file = nullptr;
    }

    m_audioSink.reset();
    m_isPlaying = false;

    if(m_volumeCallback)
    {
        m_volumeCallback(0.0);
    }

    //qDebug() << "Playback stopped.";
}

bool AudioRecorder::isRecording() const
{
    return m_isRecording;
}

bool AudioRecorder::isPlaying() const
{
    return m_isPlaying;
}

