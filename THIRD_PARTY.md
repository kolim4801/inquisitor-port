# Third-party notices

## Hyllian's xBR-lv2-noblend shader

The shader in `shaders/xbr/xbr-lv2-noblend.glsl`, also embedded in `src/render/xbr_shader_src.h`, is distributed under the MIT License. Its original notice follows:

```text
   Hyllian's xBR-lv2-noblend Shader
   
   Copyright (C) 2011-2016 Hyllian - sergiogdb@gmail.com

   Permission is hereby granted, free of charge, to any person obtaining a copy
   of this software and associated documentation files (the "Software"), to deal
   in the Software without restriction, including without limitation the rights
   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
   copies of the Software, and to permit persons to whom the Software is
   furnished to do so, subject to the following conditions:

   The above copyright notice and this permission notice shall be included in
   all copies or substantial portions of the Software.

   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
   THE SOFTWARE.

   Incorporates some of the ideas from SABR shader. Thanks to Joshua Street.
```

## SDL2

SDL2 is distributed under the zlib license.

## Ogg, Vorbis, and Vorbisfile

Ogg, Vorbis, and Vorbisfile libraries are distributed under the BSD 3-Clause license. The Windows package links libogg 1.3.6 and libvorbis 1.3.7 statically. The macOS package uses shared libraries. Both packages include their notices.

## FFmpeg

FFmpeg libraries `libavformat`, `libavcodec`, `libswscale`, `libswresample`, and `libavutil` are used under LGPL-2.1-or-later and linked dynamically when `INQ_STATIC_LINK=OFF`. The Windows and macOS packages include replaceable shared libraries built from unmodified FFmpeg 8.1.4 with only the required ASF/WMV/WMA playback support enabled. The [v1.0.5 release](https://github.com/kolim4801/inquisitor-port/releases/tag/v1.0.5) provides the matching source archives and `scripts/release-codecs.sh` supplies the exact build configuration.
