/*
 * Copyright (C) 2026 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/* What is left of a name somebody else chose before a file is saved under it. */

#include "quickdc.h"
#include "api/filename.h"

#include <string>

using QuickDC::safeFileName;

EXO_TEST(filename_an_ordinary_name_is_left_as_it_is,
{
	for (const char* name : {"film.mkv", "A name with spaces (1).pdf", "Ærlig talt.txt", "写真.jpg", "a..b", "x.tar.gz", "~x", "Conrad.txt", "com10.txt"})
		EXO_ASSERT(safeFileName(name) == name);
	return 1;
});

EXO_TEST(filename_a_name_is_never_a_path,
{
	EXO_ASSERT(safeFileName("../../.config/autostart/x.desktop") == "x.desktop");
	EXO_ASSERT(safeFileName("..\\..\\x.exe") == "x.exe");
	EXO_ASSERT(safeFileName("/etc/passwd") == "passwd");
	EXO_ASSERT(safeFileName("C:\\x") == "x");
	EXO_ASSERT(safeFileName("C:x") == "C_x");
	for (const char* name : {"", ".", "..", "...", "a/", "a/..", "a\\..", " . "})
		EXO_ASSERT(safeFileName(name).empty());
	return 1;
});

EXO_TEST(filename_nothing_in_a_name_is_read_as_something_else,
{
	EXO_ASSERT(safeFileName("photo.jpg:evil.exe") == "photo.jpg_evil.exe");
	EXO_ASSERT(safeFileName("a<b>c\"d|e?f*g") == "a_b_c_d_e_f_g");
	EXO_ASSERT(safeFileName(std::string_view("a.exe\0.jpg", 10)) == "a.exe .jpg");
	EXO_ASSERT(safeFileName("a\n[Downloads]\r\nb\x7f") == "a [Downloads]  b");
	EXO_ASSERT(safeFileName(".bashrc") == "bashrc");
	EXO_ASSERT(safeFileName("evil.exe. .") == "evil.exe");
	EXO_ASSERT(safeFileName("photo\xE2\x80\xAEgpj.exe") == "photo_gpj.exe");
	return 1;
});

EXO_TEST(filename_a_device_is_not_a_file,
{
	for (const char* name : {"CON", "nul.txt", "com1.tar.gz", "Lpt9", "aux .txt", "CONIN$"})
		EXO_ASSERT(safeFileName(name) == std::string("_") + name);
	return 1;
});

EXO_TEST(filename_a_long_name_is_cut_and_keeps_its_type,
{
	const std::string cut = safeFileName(std::string(5000, 'a') + ".mkv");
	EXO_ASSERT(cut.size() == QuickDC::SAFE_NAME_MAX);
	EXO_ASSERT(cut.substr(cut.size() - 5) == "a.mkv");

	/* Never inside a character. */
	std::string wide;
	for (int n = 0; n < 200; ++n) wide += "é";
	const std::string half = safeFileName("a" + wide);
	EXO_ASSERT(half.size() == QuickDC::SAFE_NAME_MAX - 1);
	EXO_ASSERT(half.substr(half.size() - 2) == "é");
	return 1;
});

EXO_TEST(filename_a_picture_is_known_by_its_name,
{
	for (const char* name : {"a.png", "a.JPG", "a.b.jpeg", "a.gif", "a.webp"}) EXO_ASSERT(QuickDC::isPictureName(name));
	for (const char* name : {"png", "a.svg", "a.png.exe", "a.desktop", "a.", ""}) EXO_ASSERT(!QuickDC::isPictureName(name));
	return 1;
});
