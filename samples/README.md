WAV files here load as samples at editor start, named after the file
(`voice.wav` → `"voice"`), for nodes like `[:granular {:sample "voice"}]`.
Any rate, bit depth (16/24/32-bit PCM, float) and channel count: they are
mixed to mono and resampled to the engine rate. A sample plays at its own
pitch on C4.

`voice.wav` is synthesised (a breathy C4 harmonic tone, 1.5 s) and is
MIT-licensed with the rest of the repository.
