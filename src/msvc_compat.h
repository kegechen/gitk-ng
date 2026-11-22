// Force-included into every translation unit by MSVC (see CMakeLists.txt).
//
// Qt 6.5's headers wrap some iterators in stdext::make_checked_array_iterator, which the
// Microsoft STL removed in Visual Studio 2026 (MSVC 14.50): qvarlengtharray.h no longer
// compiles there. Qt's own fallback for every other compiler is the plain iterator, which
// is equally correct (the checked wrapper only adds debug-build bounds checks).
#pragma once

#include <QtCore/qglobal.h>

#undef QT_MAKE_CHECKED_ARRAY_ITERATOR
#define QT_MAKE_CHECKED_ARRAY_ITERATOR(x, N) (x)
#undef QT_MAKE_UNCHECKED_ARRAY_ITERATOR
#define QT_MAKE_UNCHECKED_ARRAY_ITERATOR(x) (x)
