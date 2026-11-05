# Foreground MP3 playback

Enabled only with `CROSSPOINT_CAP_MEDIA_AUDIO=1`. The normal C3 firmware has no
decoder, audio task, playlist allocation or MP3 symbols.

- Store MP3 files directly in `/music/` on the SD card. Files are never modified.
- A fixed snapshot holds at most 64 names, each shorter than 128 UTF-8 bytes.
  Scanning stops after 2048 directory entries; nested folders are not traversed.
  The page shows a limit notice when scanning or track capacity is reached.
- MP3 Layer III, 8–48 kHz, mono/stereo; stereo is mixed to mono for the single
  onboard speaker. Files above 512 MiB or malformed/oversize ID3 tags are rejected.
- Left/Right selects the previous/next song and changes the song when already
  playing. Confirm starts, pauses or resumes. Up/Down adjusts volume in 5% steps.
  The Waveshare rocker emits Up/Down on a long gesture. Back exits and stops.
- End-of-file drains the output queue, then stops; it does not automatically
  advance. There is no background playback. Entering standby calls the activity's
  `prepareForSleep()` and stops playback; returning does not automatically resume.
- E-paper redraws at state changes and at most once per five seconds while
  playing. The elapsed time counts PCM samples consumed by audio output, not
  file byte estimates (which are inaccurate for VBR files).

`HalFile` serializes individual reads of at most 2048 bytes. Decode and I2S calls
never run under the SD or render mutex. `HalAudioSession` owns the codec and
speaker exclusively, so button cues cannot corrupt a media stream.

The minimp3 workspace is 23,592 bytes in PSRAM. Scalar minimp3 has 16,608 bytes
of fixed stack in `mp3dec_decode_frame` in an Xtensa `-O2 -fstack-usage` check;
the task receives 24 KiB of internal stack. These allocations exist only during
playback and fail to an error state. The activity owns its fixed name table
(8192 bytes). A completion semaphore acknowledges file/audio/workspace cleanup;
only then may the activity delete the suspended task and release its own memory.
Stopping a paused task does not require a resume gesture. I2S stalls are bounded
to five 100 ms attempts; stop is checked between writes and SD reads.

The decoder is pinned, unmodified minimp3 (CC0); provenance and license are in
`third_party/`. Host tests compile the production decoder and player, using five
small generated sine fixtures rather than commercial music:

```sh
python3 -m unittest discover -s scripts/tests -p 'test_music*.py' -v
```

Host tests do not establish speaker loudness, codec clock behavior or underrun
performance on actual hardware. Test long playback, rapid track changes, volume,
pause/resume, exit and standby on the Waveshare board before release.
