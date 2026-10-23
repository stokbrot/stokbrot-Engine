// stb_vorbis (public domain, vcpkg port stb): Ogg Vorbis decoding for decodeOgg (Task 9.3). Third-party code: compiled without warnings
// (see engine/CMakeLists.txt), only the memory decoder is used.
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_STDIO
#include <stb_vorbis.c>
