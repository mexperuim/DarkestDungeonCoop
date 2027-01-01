#pragma once

namespace ddc {

// ddcoop.ini, MADE BY THE MOD, NOT SHIPPED.
//
// The file holds more than settings: the number a host knows this player by (player_key.h) and,
// on a host, the places it keeps (player_places.h). A release zip with a ddcoop.ini in it
// replaced all of that whenever somebody updated by copying the zip's files. So the zip has
// none: a game that finds no ddcoop.ini writes a fresh one, and never touches one that exists.
//
// Owns: the text of a fresh file. tools/make_release.py reads it from settings_file.cpp and
// refuses to package a developer setting in it. Test: tools/update_test.py.
//
// Returns 0 if the file was there, 1 if it was written, or minus the Windows error.
long MakeSettingsFile();

} // namespace ddc
