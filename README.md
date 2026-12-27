# ffmpeg-truehd
This filter decodes Dolby TrueHD and MLP, raw or from a demultiplexer, up to 7.1 channels, using a reduced FFmpeg build carrying these decoders only. The objects of Dolby Atmos are ignored: the channels they are carried in are played.

## How to use it

| Source | `with` | Solver |
|---|---|---|
| `.thd`, `.truehd`, `.mlp` | `ffmpeg-truehd_1` | full or minimal |
| MP4 | `isobmff_1;ffmpeg-truehd_1` | full |
| Transport stream, Blu-ray | `mpegdmx_1;ffmpeg-truehd_1` | full |

## What is read

- TrueHD, the lossless sound of Blu-ray discs, and MLP, that of DVD-Audio, at every
  sampling rate up to 192 kHz.
- The version with the most channels, 7.1 at most. The fourth substream, that holds the
  objects of Dolby Atmos, is ignored.
- Raw files made from discs, where an AC-3 version of the sound lies between the units: it
  is passed over.
- The sound comes out in 16 bits, the high ones of the 24, the channels in the order of a
  WAV file.

Dolby, Dolby TrueHD and Dolby Atmos are trademarks of Dolby Laboratories.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute ffmpeg-truehd_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
