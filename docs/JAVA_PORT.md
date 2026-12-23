# SquirrelJME NanoCoat Java core on BB10/QNX

This follows the same workflow as the VMRP/MRP port:

1. Build and validate the libretro core natively.
2. Cross-compile for QNX ARMv7 with the BB10 NDK.
3. Check ELF dependencies and undefined symbols.
4. Package the core and info into the RetroArch BAR.
5. Put the class library/runtime files in RetroArch's system directory.

## Build

The QNX core and combined BAR are produced by:

```sh
cd bb10-mrp
./tools/build_java.sh
```

It runs `bb10-nanocoat/scripts/build-core.sh`, copies the result to
`dist/java/`, and repacks:

```text
dist/RetroArch-Cascades-1_0_2_10-mrp-java-unsigned.bar
```

That BAR contains both:

```text
native/lib/vmrp_libretro_qnx.so
native/info/vmrp_libretro.info
native/lib/squirreljme_libretro_qnx.so
native/info/squirreljme_libretro.info
```

The class library is not embedded in the BAR; copy it to the system directory:

```text
/accounts/1000/removable/sdcard/ROMS/system/squirreljme-0.3.1-fast.jar
```

## BB10-specific fixes

### File I/O fallback

`frontend/libretro/hooks.c` originally required
`RETRO_ENVIRONMENT_GET_VFS_INTERFACE`.  The BB10 RetroArch 1.0.2 build predates
that interface, so `sjme_libretro_fileOpen()` returned
`SJME_ERROR_NATIVE_ERROR` (-63) before the class library could be opened.

The core now falls back to `sjme_nal_default.fileOpen()` (POSIX file I/O) when
the frontend does not provide VFS.

### libsocket

QNX keeps `socket`, `connect`, `accept`, `bind`, `getaddrinfo`, and related
functions in `libsocket.so.3`, not `libc.so.3`.  The QNX libretro target now
links `socket` explicitly:

```cmake
if("${SQUIRRELJME_SYSTEM}" STREQUAL "qnx")
    target_link_libraries(squirreljme_libretro PRIVATE socket)
endif()
```

The resulting core has:

```text
NEEDED libm.so.2
NEEDED libsocket.so.3
NEEDED libc.so.3
```

### QNX identification

Earlier local changes add QNX to `system-map.cmake`, define
`SJME_CONFIG_HAS_OS_QNX`, and disable float-rounding probes that GCC 4.6.3/QNX
cannot answer.

## Verification

Linux debug build:

```sh
cd bb10-nanocoat
cmake -S ../SquirrelJME/nanocoat -B build-linux-debug -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DSQUIRRELJME_ENABLE_FRONTEND_LIBRETRO=ON \
    -DSQUIRRELJME_ENABLE_TESTING=OFF
ninja -C build-linux-debug squirreljme_libretro
```

Running it through `tests/libretro_harness` shows:

- the core loads;
- the class library is found in the system directory;
- the VM/UI initializes;
- it then stops in `sjme_nvm_rom_zipSingleSuiteInit()` with
  `SJME_ERROR_NOT_IMPLEMENTED`.

QNX checks:

```sh
export PATH="$QNX_HOST/usr/bin:$PATH"
ntoarm-readelf -d dist/java/squirreljme_libretro_qnx.so
ntoarm-nm -D -u dist/java/squirreljme_libretro_qnx.so
```

Only weak unwind symbols remain unresolved.

## Known limitation

Standalone MIDlet JAR boot is not implemented in this SquirrelJME snapshot.
`nanocoat/src/romSuiteZip.c` still returns `SJME_ERROR_NOT_IMPLEMENTED` from
`sjme_nvm_rom_zipSingleSuiteInit()`.  A normal game JAR such as
`星辰变之四九天劫.jar` therefore cannot start yet.  The QNX port and
packaging are complete; this is an upstream SquirrelJME feature gap.

If the upstream single-suite/MIDlet boot path is implemented, only the core
needs to be rebuilt; the BB10 installation layout stays the same.
