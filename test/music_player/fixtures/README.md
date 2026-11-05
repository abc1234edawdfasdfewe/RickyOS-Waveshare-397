# MP3 decoder test fixtures

These five clips are generated 0.35-second, 440 Hz sine waves, amplitude 5000
in signed 16-bit PCM. They contain no recorded speech or commercial music.
The generated audio is dedicated to the public domain (CC0 1.0).

Sample rates/channels: 8000/1, 16000/1, 32000/2, 44100/2, 48000/2.
Each WAV was encoded with LAME 3.100:

```sh
lame --silent -b 64 --resample RATE_IN_KHZ sine.wav sine-RATE-CHANNELSch.mp3
```

PCM samples were produced as `int(5000*sin(2*pi*440*i/sample_rate))`, duplicated
to both channels for stereo. Checked-in fixtures keep decoder tests independent
of local encoder installations. The production decoder itself is unmodified,
pinned minimp3; its CC0 license is in `lib/MusicPlayer/third_party`.
