# Third-party notices

gitk-ng itself is released under the [MIT License](LICENSE). The binary packages also contain:

## Qt 6

- Copyright (C) The Qt Company Ltd. and other contributors
- License: GNU Lesser General Public License v3 (LGPL-3.0-only), full text in
  [licenses/Qt-LGPL-3.0.txt](licenses/Qt-LGPL-3.0.txt)
- Source code: <https://download.qt.io/archive/qt/6.5/6.5.3/single/>
- Website: <https://www.qt.io/>

Qt is linked dynamically: the `Qt6*.dll` files and the `platforms/` plugin folder next to
`gg.exe` are unmodified Qt 6.5.3 binaries and can be replaced with your own build of the same
Qt version.

## Microsoft Visual C++ runtime

`vcruntime140*.dll` and `msvcp140*.dll` next to `gg.exe` are the Microsoft Visual C++
2015-2022 runtime, deployed app-locally as permitted by the Visual Studio redistribution terms
(they are the files of the
[Microsoft Visual C++ Redistributable](https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist)).
