##
## This file is part of scribbler: a decoder for libsigrokdecode (PulseView, sigrok-cli).
##
## This program is free software; you can redistribute it and/or modify
## it under the terms of the GNU General Public License as published by
## the Free Software Foundation; either version 2 of the License, or
## (at your option) any later version.
##

'''
Klipper's protocol between its host program and a microcontroller: message
blocks (length, sequence, messages, CRC-16, sync 0x7E) on a UART, and the
messages in them, decoded with the microcontroller's data dictionary.

Stack it on the UART decoder at the line's baud rate (8 data bits, no
parity, one stop bit). The dictionary is learnt from the microcontroller's
answers to "identify" when the capture has them (a capture from the start of
Klipper's connection); otherwise give the dictionary file (scribbler writes
one beside each capture: <chip>.dict.json; Klipper's own "klippy.dict" files
are the same JSON).
'''

from .pd import Decoder
