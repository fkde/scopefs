## ScopeFS typefaces

Static instances of [Manrope](https://github.com/google/fonts/tree/main/ofl/manrope)
4.505 and [Space Grotesk](https://github.com/google/fonts/tree/main/ofl/spacegrotesk)
2.000, under the SIL Open Font License 1.1. See the accompanying OFL files.
The build embeds them as Qt resources. The application registers them privately
under the ScopeFS prefix to avoid conflicting with installed versions.

The inputs from google/fonts were `ofl/manrope/Manrope[wght].ttf`
(SHA-256 `3ae11c49db0455a3cc33e37d380f20fdb8c7f8b41dc07625c177e3d87a9d6ae6`)
and `ofl/spacegrotesk/SpaceGrotesk[wght].ttf`
(SHA-256 `acad6de1fc93436f5c0f1f4137751ef04f1aea3063e7036535970ffcfbd79f72`).
FontTools 4.60.2 instantiated the named weights 400, 500, 600, 700 for Manrope
and 700 for Space Grotesk with updateFontNames enabled for Qt 6.4.
Name IDs 1, 3, 4 and 16 use the prefix "ScopeFS " and IDs 6 and 25 use "ScopeFS".
