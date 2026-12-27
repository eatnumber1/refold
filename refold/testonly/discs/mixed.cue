REM Tracks of every raw kind. Their lengths are not multiples of 4, so that a
REM CHD has frames between them that are not in the image.
TITLE "Four Kinds"
FILE "mixed.bin" BINARY
  TRACK 01 MODE1/2352
    INDEX 01 00:00:00
  TRACK 02 MODE2/2352
    PREGAP 00:02:00
    INDEX 01 00:00:33
  TRACK 03 AUDIO
    TITLE "Strings"
    INDEX 00 00:00:51
    INDEX 01 00:01:26
  TRACK 04 AUDIO
    TITLE "Noise"
    INDEX 01 00:01:67
    POSTGAP 00:00:03
