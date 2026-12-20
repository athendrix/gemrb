# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# A player's own files for session-two-seats.sh: a picture larger than the game's portraits
# (DIR/my-portrait.bmp, 24-bit, 420x660) and a voice set of 12 clips (DIR/my-voice.zip,
# TWOVOXa.wav...: 8-bit mono PCM, a second each). usage: session-own-files.py DIR
import struct
import sys
import zipfile

Dir = sys.argv[1]
W, H = 420, 660
Pad = bytes ((4 - (W * 3) % 4) % 4)
Pixels = bytearray ()
for y in range (H):
	for x in range (W):
		Pixels += bytes (((x * 255) // W, (y * 255) // H, 128))
	Pixels += Pad
with open (Dir + "/my-portrait.bmp", "wb") as f:
	f.write (b"BM" + struct.pack ("<IHHI", 54 + len (Pixels), 0, 0, 54))
	f.write (struct.pack ("<IiiHHIIiiII", 40, W, H, 1, 24, 0, len (Pixels), 2835, 2835, 0, 0))
	f.write (Pixels)
with zipfile.ZipFile (Dir + "/my-voice.zip", "w") as z:
	for i, Suffix in enumerate ("abcdefghijkl"):
		Samples = bytes (((t * (3 + i)) % 64) + 96 for t in range (22050))
		Fmt = struct.pack ("<4sIHHIIHH", b"fmt ", 16, 1, 1, 22050, 22050, 1, 8)
		Data = b"data" + struct.pack ("<I", len (Samples)) + Samples
		z.writestr ("TWOVOX%s.WAV" % Suffix, b"RIFF" + struct.pack ("<I", 4 + len (Fmt) + len (Data)) + b"WAVE" + Fmt + Data)
