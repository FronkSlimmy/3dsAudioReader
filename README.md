# 3dsAudioReader

An EPUB and CBZ reader for Nintendo 3DS that plays your MP3s while you read. Hold the console sideways, like a book.

## Features
- CBZ: zoomed page on the top screen, full page with a position box on the bottom
- EPUB: two pages at once
- Cover library, saved place in each book
- MP3 playback with shuffle and 15-second skips
- Color themes, fonts and button remapping

## Install
You need a 3DS with custom firmware (Luma3DS) and FBI.
1. Download `reader.cia` from Releases and copy it to your SD card.
2. Install it with FBI.
3. Put `.epub`, `.cbz` and `.mp3` files in `/reader` or route your own directory on the SD card.

No sound? Dump your DSP firmware (Luma's Rosalina menu, or DSP1).

## Limits
- MP3 only. Audio position is not saved after exiting.
- No DRM books, EPUB images or chapter menu. Some EPUB chapters may be out of order.
- Very large comic pages may not load on older models.

## Credits
libctru, mpg123, miniz, stb_image, DejaVu fonts, GNU FreeFont.

## AI disclosure
The app's code and this documentation were written with an AI (Claude).

## Prompter
FronkSlimmy

Feel free to edit and remix "my" code! Open Source!
