# VMRP test runtime

This directory is the shared Mythroad runtime used by `tests/libretro_harness`:

```text
cfunction.ext
mythroad/system/gb12.uc2
mythroad/system/gb16.uc2
mythroad/plugins/...
mythroad/disk/
mythroad/gsidbak/
```

Build the harness:

```sh
gcc -O2 -o tests/libretro_harness tests/libretro_harness.c \
    -I vmrp-miyooflip/frontends/libretro -ldl
```

Run a game JAR/MRP:

```sh
./tests/libretro_harness build/libretro-linux/vmrp_libretro.so \
    tests/runtime /tmp/vmrp-save /path/to/gxcb_n.mrp 900 /tmp/frame.ppm
```

The game file is not checked in. Put `gxcb_n.mrp` here or pass its path
directly. The core copies it into its writable runtime directory when loading.
