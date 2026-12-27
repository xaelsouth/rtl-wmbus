# Viewing demodulated signal in Audacity

`demod.bin` is FM-demodulator output: the phase difference between consecutive I/Q samples,
scaled to signed 16-bit little-endian, one channel. It is not I/Q data and rtl_wmbus cannot
read it.

Files like this are written by the commented-out `demod_out` debug code in `rtl_wmbus.c`.

The screenshots show how to look at it in Audacity:

1. `1. open_demod_bin.png`: File → Import → Raw Data with signed 16-bit PCM, little-endian,
   mono, 1600000 Hz.
2. `2. demod_bin.png`: the whole file.
3. `3. zoom_into_datgram1.png`: one datagram: noise, then the 1,0,1,0 preamble, then the data.
   Bits are positive and negative frequency deviation.
