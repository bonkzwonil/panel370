Prebuilt `panel370.so` for Raspberry Pi OS (bullseye or later), real
PiDP-8/I GPIO.

| file | for |
|---|---|
| `*-hercules-4.3.9999-tk5-armhf.so` | Hercules that ships with TK5, 32-bit Pi OS |
| `*-hercules-4.3.9999-tk5-arm64.so` | Hercules 4.3.9999 (g3df3b2f), 64-bit Pi OS |
| `*-hercules-4.9.1-armhf.so` | SDL-Hercules 4.9.1 built with default `./configure`, 32-bit |
| `*-hercules-4.9.1-arm64.so` | SDL-Hercules 4.9.1 built with default `./configure`, 64-bit |

Rename the file to `panel370.so`, then in Hercules: `ldmod /full/path/panel370.so`
and `panel370 start`. If `ldmod` reports a version or size mismatch, your
Hercules was built differently; build the module yourself (see README).

Stop the PiDP-8/I simulator first: only one program may drive the panel.
