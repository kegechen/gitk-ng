# Third-party notices

gitk-ng itself is released under the [MIT License](LICENSE). The binary packages also contain:

## Qt 6

- Copyright (C) The Qt Company Ltd. and other contributors
- License: GNU Lesser General Public License v3 (LGPL-3.0-only), full text in
  [licenses/Qt-LGPL-3.0.txt](licenses/Qt-LGPL-3.0.txt)
- Source code: <https://download.qt.io/archive/qt/6.5/6.5.3/single/>
- Website: <https://www.qt.io/>

Qt is linked dynamically: the `Qt6*.dll` files and the `platforms/` and `imageformats/` plugin
folders next to `gg.exe` are unmodified Qt 6.5.3 binaries and can be replaced with your own build
of the same Qt version.

The image plugins shipped in `imageformats/` are `qgif`, `qico`, `qjpeg` and `qsvg` (PNG and BMP
are built into Qt). The JPEG plugin (`qjpeg.dll`) contains libjpeg-turbo (IJG License, BSD-3-Clause,
zlib License; the license text is in [licenses/libjpeg-turbo.txt](licenses/libjpeg-turbo.txt),
the IJG license in its README.ijg at <https://github.com/libjpeg-turbo/libjpeg-turbo>):
this software is based in part on the work of the Independent JPEG Group.

## Microsoft Visual C++ runtime

`vcruntime140*.dll` and `msvcp140*.dll` next to `gg.exe` are the Microsoft Visual C++
2015-2022 runtime, deployed app-locally as permitted by the Visual Studio redistribution terms
(they are the files of the
[Microsoft Visual C++ Redistributable](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)).
