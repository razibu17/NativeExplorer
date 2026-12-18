# Third-party notices

Native Explorer itself is released under the MIT License (`LICENSE`). It also contains the following code.

## bit7z 4.1.0

- Copyright (c) Riccardo Ostani (rikyoz)
- https://github.com/rikyoz/bit7z
- License: Mozilla Public License 2.0, https://www.mozilla.org/MPL/2.0/

bit7z is compiled into `NativeExplorer.exe` without any change. Its source code, with the full text of
the license, is in the `third_party/bit7z` folder of the Native Explorer source code, and at the address above
(tag `v4.1.0`).

## 7-Zip 26.06, interface headers only

- Copyright (C) 1999-2026 Igor Pavlov
- https://www.7-zip.org
- License: GNU LGPL 2.1 or later; some files are in the public domain

bit7z uses header files of 7-Zip that declare the interfaces of `7z.dll`. They are in `third_party/7zip`, with
the license texts. Native Explorer contains and distributes no other part of 7-Zip: it loads the `7z.dll` of
the 7-Zip installed on the computer, if there is one.

---

7-Zip, WinRAR and Notepad++ are separate programs that Native Explorer can start when they are installed. They are
not distributed with it. Their names belong to their respective owners.
