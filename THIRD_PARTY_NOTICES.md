# Third-party notices

See the [dependency versions and license texts](notices/README.md).

BeFM uses [LeviLamina 26.60.13](https://github.com/LiteLDev/LeviLamina) under the [GNU LGPL v3](notices/LeviLamina.txt). The [GNU GPL v3](notices/LeviLamina-GPL.txt) is included. LeviLamina is installed separately. With the game or server stopped, you can replace it with a compatible build.

## OpenAL Soft

The client uses [OpenAL Soft 1.24.3](https://github.com/kcat/openal-soft/tree/1.24.3) under the [GNU Library GPL](notices/openal-soft.txt). The [release](https://github.com/liNoyn/BeFM/releases/tag/v0.1.0) includes the source archive `openal-soft-1.24.3.tar.gz`. To build a replacement, extract the archive and run these commands from its root in an x64 Visual Studio developer shell.

```powershell
cmake -S . -B build -A x64 -DBUILD_SHARED_LIBS=ON -DLIBTYPE=SHARED -DALSOFT_EXAMPLES=OFF -DALSOFT_UTILS=OFF
cmake --build build --config Release
```

Close Minecraft and replace `mods/BeFM/OpenAL32.dll` with the compatible x64 DLL. Keep the original filename. The client loads the DLL at runtime.
