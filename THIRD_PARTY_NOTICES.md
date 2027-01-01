# Third-party software

The repository contains no third-party source code. A VPK that you build is statically linked with the libraries below.

| Library | Used for | Licence | Version used |
|---|---|---|---|
| [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) | compiling shaders on the Vita | LGPL-3.0 | commit `df24065e65098b2d1ac533760109ad4367573f28` |
| [SceShaccCgExt](https://github.com/Rinnegatamante/SceShaccCgExt) | extensions for the Vita's shader compiler, needed by vitaShaRK | GPL-3.0 | commit `102192366c25fe7b8fec073d665494b6172605c3` |
| newlib, libstdc++, libgcc (VitaSDK) | C/C++ runtime | their own permissive licences / GCC Runtime Library Exception | VitaSDK |
| vita-headers stubs, taiHEN stubs | system calls | MIT | VitaSDK |

Because SceShaccCgExt is GPL-3.0, a VPK that links it falls under the GPL-3.0 as a whole.

The shader compiler itself (`libshacccg.suprx`) is Sony's. It isn't included: each user extracts it on their own Vita.
