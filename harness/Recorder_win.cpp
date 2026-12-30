// pluminate-voice on Windows: records the default microphone, so voice input needs no SoX.
//
//   pluminate-voice record   raw 16 kHz mono s16le on stdout until it is ended
#include <windows.h>
#include <mmsystem.h>

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <io.h>

int main(int argc, char **argv) {
    if (argc != 2 || std::strcmp(argv[1], "record") != 0) {
        std::fputs("usage: pluminate-voice record\n", stderr);
        return 2;
    }
    _setmode(_fileno(stdout), _O_BINARY);

    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 1;
    format.nSamplesPerSec = 16000;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 2;
    format.nAvgBytesPerSec = 32000;

    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEIN in = nullptr;
    if (waveInOpen(&in, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(ready), 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        std::fputs("No microphone could be opened.\n", stderr);
        return 1;
    }
    // A tenth of a second each: the chat ends this program to stop, and little must be lost.
    static char data[4][3200];
    WAVEHDR buffers[4]{};
    for (int i = 0; i < 4; ++i) {
        buffers[i].lpData = data[i];
        buffers[i].dwBufferLength = sizeof data[i];
        waveInPrepareHeader(in, &buffers[i], sizeof(WAVEHDR));
        waveInAddBuffer(in, &buffers[i], sizeof(WAVEHDR));
    }
    waveInStart(in);
    for (int next = 0; WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0;) {
        for (; buffers[next].dwFlags & WHDR_DONE; next = (next + 1) % 4) {
            const size_t size = buffers[next].dwBytesRecorded;
            if (std::fwrite(buffers[next].lpData, 1, size, stdout) != size || std::fflush(stdout) != 0)
                return 1; // nobody is listening any more
            buffers[next].dwFlags &= ~WHDR_DONE;
            waveInAddBuffer(in, &buffers[next], sizeof(WAVEHDR));
        }
    }
    std::fputs("The microphone stopped delivering audio.\n", stderr);
    return 1;
}
