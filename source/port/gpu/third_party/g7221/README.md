Decoder for Namco's Siren14 / G.722.1 Annex C sounds ("BNSF", IS14), from vgmstream
(https://github.com/vgmstream/vgmstream, src/coding/libs, commit cd98dc3337de202a7bf641a3e6e718546f1ecb99).
Licence: COPYING (ISC). Changed here: byte shifts are unsigned, the AES decryption is removed (Eyes of Heaven does not use it) and the
header can be included from C++. Used by shim/spartanport_menu_sound.cpp.
