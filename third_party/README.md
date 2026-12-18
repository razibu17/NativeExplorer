# Third-party source code

| Folder | Origin | Version | License |
|---|---|---|---|
| `bit7z` | https://github.com/rikyoz/bit7z (`include`, `src`) | 4.1.0, commit `c81c6c1cbf44e148cd4b06f4bb69d7ea1e299742` | MPL-2.0 (`bit7z/LICENSE`) |
| `7zip` | https://www.7-zip.org, source archive of 7-Zip | 26.06, SHA-256 `a4e374c8f864f51df48c2cfd0e1413ec3b2ea030deae852d6a655402ebb61ac4` | LGPL-2.1-or-later, some files public domain (`7zip/DOC`) |

The files are unmodified copies. From 7-Zip, only the interface headers that bit7z includes are kept:
no 7-Zip code is compiled into Native Explorer. The program loads the `7z.dll` of an installed 7-Zip.

To update, replace the files with those of the new version and change this table and
`THIRD-PARTY-NOTICES.md`.
