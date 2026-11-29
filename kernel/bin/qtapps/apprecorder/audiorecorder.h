#ifndef AUDIO_RECORDER_H
#define AUDIO_RECORDER_H

#include <QObject>
#include <QAudioSource>
#include <QAudioSink>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QFile>
#include <QScopedPointer>
#include <QIODevice>
#include <QTimer>
#include <functional>

/*
 * 44-byte .WAV file header
 */
struct WavHeader
{
    char     riffId[4]      = {'R', 'I', 'F', 'F'}; // Marks file as RIFF
    uint32_t fileSize       = 0;                   // Overall file size minus 8 bytes
    char     waveId[4]      = {'W', 'A', 'V', 'E'};// Formatted type identifier
    char     fmtId[4]       = {'f', 'm', 't', ' '};// Sub-chunk marker
    uint32_t fmtSize        = 16;                  // Size of format descriptors (16 for PCM)
    uint16_t audioFormat    = 1;                   // 1 = Uncompressed linear PCM format
    uint16_t numChannels    = 2;                   // 2 Channels for Stereo
    uint32_t sampleRate     = 48000;               // 48 kHz standard frequency clock
    uint32_t byteRate       = 48000 * 2 * 2;       // sampleRate * numChannels * (bitsPerSample/8)
    uint16_t blockAlign     = 2 * 2;               // numChannels * (bitsPerSample/8)
    uint16_t bitsPerSample  = 16;                  // 16-bit precision mapping limits
    char     dataId[4]      = {'d', 'a', 't', 'a'};// Raw data sub-chunk marker
    uint32_t dataSize       = 0;                   // Actual byte length of audio samples
} __attribute__((packed));

class AudioVUMeterIO : public QIODevice
{
public:
    explicit AudioVUMeterIO(QFile *targetFile, std::function<void(double)> levelCallback, 
                            QObject *parent = nullptr)
        : QIODevice(parent), m_file(targetFile), m_callback(levelCallback) {}

    bool openDevice() { return open(QIODevice::WriteOnly); }

protected:
    qint64 readData(char *data, qint64 maxlen) override
    {
        Q_UNUSED(data);
        Q_UNUSED(maxlen);
        return 0;
    }
    
    qint64 writeData(const char *data, qint64 len) override
    {
        if(m_file && m_file->isOpen())
        {
            m_file->write(data, len);
        }

        // Compute Root Mean Square volume level from 16-bit signed stereo frames
        int sampleCount = len / sizeof(qint16);
        if(sampleCount > 0)
        {
            double sumOfSquares = 0.0;
            const qint16 *samples = reinterpret_cast<const qint16*>(data);

            for(int i = 0; i < sampleCount; ++i)
            {
                double sampleNormalized = samples[i] / 32768.0; // scale -1.0 to 1.0
                sumOfSquares += sampleNormalized * sampleNormalized;
            }

            double rms = std::sqrt(sumOfSquares / sampleCount);

            if(m_callback)
            {
                m_callback(rms);
            }
        }

        return len;
    }

private:
    QFile *m_file;
    std::function<void(double)> m_callback;
};

class AudioRecorder : public QObject
{
public:
    explicit AudioRecorder(QObject *parent = nullptr);
    ~AudioRecorder();

    void setVolumeLevelCallback(std::function<void(double)> callback);
    void setPlaybackFinishedCallback(std::function<void()> callback);

    bool startRecording(const QString &fileName);
    void stopRecording();
    bool isRecording() const;

    bool startPlayback(const QString &fileName);
    void stopPlayback();
    bool isPlaying() const;

private:
    bool m_isRecording;
    bool m_isPlaying;
    QFile *m_file;

    std::function<void(double)> m_volumeCallback;
    std::function<void()> m_playbackFinishedCallback;

    QScopedPointer<QAudioSource> m_audioSource;
    QScopedPointer<AudioVUMeterIO> m_vuMeterDevice;
    QScopedPointer<QAudioSink> m_audioSink;
};

#endif      /* AUDIO_RECORDER_H */
