# Java ME core search for BlackBerry 10

Date: 2026-12-03

Goal: find an existing open-source Java ME / J2ME libretro core that is usable
on BB10/QNX ARMv7 today.  If none, pick the best candidate to port.

## Candidates

| Project | Type | Runs `.jar`? | Fits BB10? | Verdict |
|---|---|---|---|---|
| SquirrelJME / NanoCoat | native C JVM + libretro | No, in the current snapshot `nanocoat/src/romSuiteZip.c` returns `SJME_ERROR_NOT_IMPLEMENTED` for standalone JAR boot | Cross-builds, but cannot start a normal MIDlet | Not usable for games yet |
| FreeJ2ME | libretro C shim + external Java process (`freej2me-lr.jar`) | Yes, on desktop with a JRE | BB10 has no Java SE runtime; the core calls `java -jar` | Not usable without porting a JVM |
| FreeJ2ME-Plus | same architecture as FreeJ2ME | Yes, on desktop with a JRE | Same JRE problem | Not usable without porting a JVM |
| J2ME Loader / JL-Mod | Android app | Yes | BB10 Android runtime is Android 4.2.2; newer builds require Android 5+ | Not a libretro core |
| phoneME Feature/Advanced | C/C++ Java ME stack | Yes | No QNX/libretro port; large porting project | Too large for this pass |
| MicroEmulator / KEmulator | Java/desktop | Yes | Needs a host JVM; Windows/desktop oriented | Not suitable |
| **nano_j2me** | **portable C99 JVM + libretro** | **Yes, embedded runtime, no JVM** | **Small `nj_port`; POSIX; QNX build succeeds** | **Selected and ported** |

References:

- Libretro docs: <https://docs.libretro.com/library/squirreljme/>,
  <https://docs.libretro.com/library/freej2me/>,
  <https://docs.libretro.com/library/freej2me_plus/>
- SquirrelJME: <https://github.com/SquirrelJME/SquirrelJME>
- FreeJ2ME: <https://github.com/hex007/freej2me>
- FreeJ2ME-Plus: <https://github.com/TASEmulators/freej2me-plus>
- J2ME Loader: <https://github.com/nikita36078/J2ME-Loader>
- phoneME: <https://phonej2me.github.io/>
- nano_j2me: <https://github.com/lucinhu/nano_j2me>

## Why nano_j2me

- MIT, portable C99, no C++/JVM/zlib/libpng dependencies.
- Embeds CLDC 1.1 / MIDP 2.0, RMS, JSR 75, media, M3G, Mascot Micro3D,
  MIDI, WAV/AMR/MP3 and video decoders.
- Ships a libretro core; no BIOS or class-library JAR.
- Upstream reports 400 of 404 in-repo corpus titles running and 208 passing
  tests.
- Platform surface is one `nj_port` struct; the libretro port already uses
  POSIX threads, `clock_gettime`, `dirent` and `mmap`, all available on QNX.

## Port result

The QNX build needed only one source-tree change:

```cmake
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  target_link_libraries(nano_j2me_libretro PRIVATE socket)
endif()
```

QNX keeps `socket`, `connect`, `sendto`, `getaddrinfo`, etc. in
`libsocket.so.3`, not `libc.so.3`.  The resulting core depends on:

```text
libsocket.so.3
libm.so.2
libc.so.3
```

All non-weak undefined symbols are provided by those libraries.

See `NANO_J2ME_PORT.md` for build and install details.
