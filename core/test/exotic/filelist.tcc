/*
 * Copyright (C) 2001-2010 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * Drives Share::XMLFileListHandler over file lists as they arrive from other
 * clients and checks the tree that comes out.
 *
 * This is attacker-controlled input: the list is whatever a remote peer chose
 * to send. So the malformed cases matter as much as the well formed ones, and
 * what they have to do is refuse the entry, not walk off the tree.
 */

#include "quickdc.h"
#include "share/dcfilelist.h"

#include <samurai/io/buffer.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

/*
 * A RemoteFile is handed to its parent and never referred to again, so whether
 * the tree took ownership of it is only visible by counting.
 */
static size_t live = 0;

void* operator new(size_t n)
{
	void* p = malloc(n ? n : 1);
	if (!p) throw std::bad_alloc();
	live++;
	return p;
}

void operator delete(void* p) noexcept
{
	if (!p) return;
	live--;
	free(p);
}

void* operator new[](size_t n) { return operator new(n); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }

/*
 * Renders the decoded tree as text so a whole list can be asserted in one go,
 * including the entries that should not be there.
 */
static void render(const Share::RemoteDir* dir, std::string& out)
{
	for (size_t n = 0; n < dir->countSubdirs(); n++)
	{
		const Share::RemoteDir* sub = dir->getSubdir(n);
		out += "[";
		out += sub->getName();
		render(sub, out);
		out += "]";
	}

	for (size_t n = 0; n < dir->countEntries(); n++)
	{
		const Share::RemoteFile* file = dir->getEntry(n);
		out += "(";
		out += file->getName();
		out += ",";
		out += std::to_string(file->getSize());
		out += ",";
		out += file->getTTH() ? file->getTTH() : "-";
		out += ")";
	}
}

static Share::RemoteDir* decode(const char* xml, bool& ok)
{
	Samurai::IO::Buffer buffer;
	buffer.append(xml, strlen(xml));

	Share::RemoteDir* root = new Share::RemoteDir("", 0);
	Share::XMLFileListHandler handler(root, &buffer);
	ok = handler.parse();
	return root;
}

static bool check(const char* label, const char* xml, const char* expect)
{
	bool ok = false;
	Share::RemoteDir* root = decode(xml, ok);

	std::string out;
	render(root, out);

	const bool matched = (out == expect);
	if (!matched)
		printf("    %s\n      input:    %s\n      expected: %s\n      actual:   %s\n",
			label, xml, expect, out.c_str());

	delete root;
	return matched;
}

#define LIST(body) "<FileListing Version=\"1\" Base=\"/\">" body "</FileListing>"

/* Sizes aggregate up the tree. */
EXO_TEST(filelist_sizes_aggregate_up_the_tree,
{
		bool ok = false;
		Share::RemoteDir* root = decode(
			LIST("<Directory Name=\"a\">"
			     "<File Name=\"x\" Size=\"100\" TTH=\"T\"/>"
			     "<Directory Name=\"b\">"
			     "<File Name=\"y\" Size=\"20\" TTH=\"U\"/>"
			     "</Directory>"
			     "</Directory>"), ok);

		EXO_ASSERT(root->getSize() == 120);
		EXO_ASSERT(root->getFiles() == 2);

		const Share::RemoteDir* a = root->getSubdir(0);
		EXO_ASSERT(a != 0);
		if (a)
		{
			EXO_ASSERT(a->getSize() == 120);
			EXO_ASSERT(a->getFiles() == 2);

			const Share::RemoteDir* b = a->getSubdir(0);
			EXO_ASSERT(b != 0);
			if (b)
			{
				EXO_ASSERT(b->getSize() == 20);
				EXO_ASSERT(b->getFiles() == 1);
			}
		}
		delete root;
	
	return 1;
});

/* Deleting the root has to account for every file and directory in it. */
EXO_TEST(filelist_decoding_and_deleting_balances,
{
	/* TCCIFY: reports failure or a skip its own way. Convert by hand
	   to EXO_FAIL(msg) / EXO_SKIP(reason) - this test cannot fail
	   as it stands. */

		const char* xml =
			LIST("<Directory Name=\"a\">"
			     "<File Name=\"x\" Size=\"1\" TTH=\"T\"/>"
			     "<File Name=\"y\" Size=\"2\" TTH=\"U\"/>"
			     "<Directory Name=\"b\">"
			     "<File Name=\"z\" Size=\"3\" TTH=\"V\"/>"
			     "</Directory>"
			     "</Directory>");

		/* Warm up whatever the first parse allocates once and keeps. */
		{
			bool ok = false;
			delete decode(xml, ok);
		}

		const size_t before = live;
		for (int n = 0; n < 20; n++)
		{
			bool ok = false;
			Share::RemoteDir* root = decode(xml, ok);
			EXO_ASSERT(root->getFiles() == 3);
			delete root;
		}

		if (live != before)
		{
			const std::string why = "decoding leaks: "
				+ std::to_string(live - before) + " allocations over 20 lists";
			EXO_FAIL(why.c_str());
		}
	
	return 1;
});

/*
	 * Nesting. A list arrives bzip2 compressed, so a few kilobytes of it is as
	 * many levels as the peer cared to write, and a level is a directory that is
	 * held on to and later walked.
	 *
	 * Ordinary depth is followed as before.
	 */
EXO_TEST(filelist_a_list_nested_deep_is_followed_all_the_way_down,
{
		const int depth = 100;

		std::string xml = "<FileListing Version=\"1\" Base=\"/\">";
		for (int n = 0; n < depth; n++) xml += "<Directory Name=\"d\">";
		xml += "<File Name=\"bottom\" Size=\"5\" TTH=\"T\"/>";
		for (int n = 0; n < depth; n++) xml += "</Directory>";
		xml += "</FileListing>";

		bool ok = false;
		Share::RemoteDir* root = decode(xml.c_str(), ok);

		EXO_ASSERT(ok);
		EXO_ASSERT(root->getSize() == 5);

		size_t levels = 0;
		for (const Share::RemoteDir* dir = root; dir; dir = dir->countSubdirs() ? dir->getSubdir(0) : 0)
			levels++;
		EXO_ASSERT(levels == (size_t) depth + 1);

		delete root;
	
	return 1;
});

/*
	 * Deeper than that is not a collection, and the list is refused rather than
	 * followed. Both the reader and the handler stop at 128, so the assertion is
	 * on the bound and not on which of the two got there first.
	 */
EXO_TEST(filelist_a_list_nested_deep_is_refused_and_followed_u_levels,
{
		const int depth = 4000;

		std::string xml = "<FileListing Version=\"1\" Base=\"/\">";
		for (int n = 0; n < depth; n++) xml += "<Directory Name=\"d\">";
		xml += "<File Name=\"bottom\" Size=\"5\" TTH=\"T\"/>";
		for (int n = 0; n < depth; n++) xml += "</Directory>";
		xml += "</FileListing>";

		bool ok = true;
		Share::RemoteDir* root = decode(xml.c_str(), ok);

		EXO_ASSERT(!ok);

		size_t levels = 0;
		for (const Share::RemoteDir* dir = root; dir; dir = dir->countSubdirs() ? dir->getSubdir(0) : 0)
			levels++;
		EXO_ASSERT(levels <= 128);

		/* Nothing inside the part that was refused, either. */
		EXO_ASSERT(root->getSize() == 0);
		EXO_ASSERT(root->getFiles() == 0);

		delete root;
	
	return 1;
});

/*
	 * And the tree itself, built by hand as deep as a list without a cap could
	 * have made it. Carrying a file's size up to the root and taking the tree
	 * apart again both used to recurse once per level.
	 */
EXO_TEST(filelist_a_u_level_tree_carries_a_size_to_the_root_and,
{
		const size_t depth = 400000;

		Share::RemoteDir* root = new Share::RemoteDir("", 0);
		Share::RemoteDir* leaf = root;
		for (size_t n = 0; n < depth; n++)
			leaf = new Share::RemoteDir("d", leaf);

		new Share::RemoteFile("bottom", 7, "T", leaf);

		EXO_ASSERT(leaf->getSize() == 7);
		EXO_ASSERT(root->getSize() == 7);
		EXO_ASSERT(root->getFiles() == 1);

		delete root;
	
	return 1;
});

EXO_TEST(filelist_empty_list,
{
	EXO_ASSERT(check("empty list", LIST(""), ""));
	return 1;
});

EXO_TEST(filelist_one_file,
{
	EXO_ASSERT(check("one file",
			LIST("<File Name=\"a.mp3\" Size=\"123\" TTH=\"ROOT\"/>"),
			"(a.mp3,123,ROOT)"));
	return 1;
});

EXO_TEST(filelist_one_directory,
{
	EXO_ASSERT(check("one directory",
			LIST("<Directory Name=\"music\"></Directory>"),
			"[music]"));
	return 1;
});

EXO_TEST(filelist_file_inside_a_directory,
{
	EXO_ASSERT(check("file inside a directory",
			LIST("<Directory Name=\"music\">"
			     "<File Name=\"a.mp3\" Size=\"123\" TTH=\"ROOT\"/>"
			     "</Directory>"),
			"[music(a.mp3,123,ROOT)]"));
	return 1;
});

EXO_TEST(filelist_nested_directories,
{
	EXO_ASSERT(check("nested directories",
			LIST("<Directory Name=\"a\">"
			     "<Directory Name=\"b\">"
			     "<File Name=\"deep\" Size=\"1\" TTH=\"T\"/>"
			     "</Directory>"
			     "</Directory>"),
			"[a[b(deep,1,T)]]"));
	return 1;
});

/*
	 * Siblings only stay siblings if the self-closing directory pops. It used
	 * to be that no end tag was reported for one at all.
	 */
EXO_TEST(filelist_self_closing_directory_is_not_left_open,
{
	EXO_ASSERT(check("self-closing directory is not left open",
			LIST("<Directory Name=\"empty\"/>"
			     "<Directory Name=\"next\"/>"),
			"[empty][next]"));
	return 1;
});

EXO_TEST(filelist_sibling_directories,
{
	EXO_ASSERT(check("sibling directories",
			LIST("<Directory Name=\"a\"><File Name=\"x\" Size=\"1\" TTH=\"T\"/></Directory>"
			     "<Directory Name=\"b\"><File Name=\"y\" Size=\"2\" TTH=\"U\"/></Directory>"),
			"[a(x,1,T)][b(y,2,U)]"));
	return 1;
});

/* The form other clients write: no space before the slash. */
EXO_TEST(filelist_no_space_before_the_slash,
{
	EXO_ASSERT(check("no space before the slash",
			LIST("<File Name=\"a.mp3\" Size=\"123\" TTH=\"ROOT\"/>"),
			"(a.mp3,123,ROOT)"));
	return 1;
});

EXO_TEST(filelist_space_before_the_slash,
{
	EXO_ASSERT(check("space before the slash",
			LIST("<File Name=\"a.mp3\" Size=\"123\" TTH=\"ROOT\" />"),
			"(a.mp3,123,ROOT)"));
	return 1;
});

/* Attribute order is not fixed by the schema. */
EXO_TEST(filelist_attributes_in_another_order,
{
	EXO_ASSERT(check("attributes in another order",
			LIST("<File TTH=\"ROOT\" Name=\"a.mp3\" Size=\"123\"/>"),
			"(a.mp3,123,ROOT)"));
	return 1;
});

EXO_TEST(filelist_element_names_are_matched_without_case,
{
	EXO_ASSERT(check("element names are matched without case",
			LIST("<directory NAME=\"music\"><file name=\"a\" size=\"5\" tth=\"T\"/></directory>"),
			"[music(a,5,T)]"));
	return 1;
});

/* Names carry entities, and a file list is where the interesting ones are. */
EXO_TEST(filelist_escaped_name,
{
	EXO_ASSERT(check("escaped name",
			LIST("<File Name=\"a &amp; b &lt;c&gt;\" Size=\"1\" TTH=\"T\"/>"),
			"(a & b <c>,1,T)"));
	return 1;
});

EXO_TEST(filelist_name_that_is_literally_an_entity,
{
	EXO_ASSERT(check("name that is literally an entity",
			LIST("<File Name=\"a&amp;lt;b\" Size=\"1\" TTH=\"T\"/>"),
			"(a&lt;b,1,T)"));
	return 1;
});

EXO_TEST(filelist_numeric_reference_in_a_name,
{
	EXO_ASSERT(check("numeric reference in a name",
			LIST("<File Name=\"caf&#233;\" Size=\"1\" TTH=\"T\"/>"),
			"(caf\xc3\xa9,1,T)"));
	return 1;
});

EXO_TEST(filelist_utf_8_name,
{
	EXO_ASSERT(check("utf-8 name",
			LIST("<Directory Name=\"Bj\xc3\xb8rn\"/>"),
			"[Bj\xc3\xb8rn]"));
	return 1;
});

/* Incomplete entries are refused rather than half built. */
EXO_TEST(filelist_file_with_no_tth,
{
	EXO_ASSERT(check("file with no tth",
			LIST("<File Name=\"a.mp3\" Size=\"123\"/>"),
			""));
	return 1;
});

EXO_TEST(filelist_file_with_no_name,
{
	EXO_ASSERT(check("file with no name",
			LIST("<File Size=\"123\" TTH=\"ROOT\"/>"),
			""));
	return 1;
});

EXO_TEST(filelist_file_with_an_empty_name,
{
	EXO_ASSERT(check("file with an empty name",
			LIST("<File Name=\"\" Size=\"123\" TTH=\"ROOT\"/>"),
			""));
	return 1;
});

EXO_TEST(filelist_file_with_an_empty_tth,
{
	EXO_ASSERT(check("file with an empty tth",
			LIST("<File Name=\"a.mp3\" Size=\"123\" TTH=\"\"/>"),
			""));
	return 1;
});

EXO_TEST(filelist_directory_with_no_name,
{
	EXO_ASSERT(check("directory with no name",
			LIST("<Directory><File Name=\"a\" Size=\"1\" TTH=\"T\"/></Directory>"),
			"(a,1,T)"));
	return 1;
});

EXO_TEST(filelist_directory_with_an_empty_name,
{
	EXO_ASSERT(check("directory with an empty name",
			LIST("<Directory Name=\"\"/>"),
			""));
	return 1;
});

/* Its end tag closes it and not the directory around it. */
EXO_TEST(filelist_a_directory_with_no_name_closes_only_itself,
{
	EXO_ASSERT(check("nameless directory inside another",
			LIST("<Directory Name=\"a\"><Directory/><Directory Name=\"\"></Directory>"
			     "<File Name=\"x\" Size=\"1\" TTH=\"T\"/></Directory>"
			     "<File Name=\"y\" Size=\"2\" TTH=\"U\"/>"),
			"[a(x,1,T)](y,2,U)"));

	bool ok = false;
	delete decode(LIST("<Directory/><File Name=\"x\" Size=\"1\" TTH=\"T\"/>"), ok);
	EXO_ASSERT(ok);
	return 1;
});

/* Sizes are the peer's word, and enough of them would come round to a small share. */
EXO_TEST(filelist_sizes_past_what_can_be_counted_stay_at_the_most,
{
	bool ok = false;
	Share::RemoteDir* root = decode(LIST("<File Name=\"a\" Size=\"18446744073709551615\" TTH=\"T\"/>"
		"<File Name=\"b\" Size=\"5\" TTH=\"U\"/>"), ok);
	const bool most = root->getSize() == UINT64_MAX;
	delete root;
	EXO_ASSERT(most);
	return 1;
});

/* ADC 4.1: a list with one of these in it is ignored, not mended. */
EXO_TEST(filelist_a_name_that_is_a_path_refuses_the_list,
{
	for (const char* name : {".", "..", "../x", "/etc/x", "a/b", "&#47;x"})
	{
		const std::string file = std::string("<FileListing Version=\"1\" Base=\"/\"><File Name=\"")
			+ name + "\" Size=\"1\" TTH=\"T\"/></FileListing>";
		const std::string dir = std::string("<FileListing Version=\"1\" Base=\"/\"><Directory Name=\"")
			+ name + "\"/></FileListing>";

		bool ok = true;
		delete decode(file.c_str(), ok);
		EXO_ASSERT(!ok);
		ok = true;
		delete decode(dir.c_str(), ok);
		EXO_ASSERT(!ok);
	}

	for (const char* name : {"...", "..a", "a..", ".hidden", "a\\b"})
	{
		const std::string file = std::string("<FileListing Version=\"1\" Base=\"/\"><File Name=\"")
			+ name + "\" Size=\"1\" TTH=\"T\"/></FileListing>";
		bool ok = false;
		delete decode(file.c_str(), ok);
		EXO_ASSERT(ok);
	}
	return 1;
});

/* A missing size is not a reason to drop the file. */
EXO_TEST(filelist_file_with_no_size,
{
	EXO_ASSERT(check("file with no size",
			LIST("<File Name=\"a.mp3\" TTH=\"ROOT\"/>"),
			"(a.mp3,0,ROOT)"));
	return 1;
});

EXO_TEST(filelist_file_with_a_junk_size,
{
	EXO_ASSERT(check("file with a junk size",
			LIST("<File Name=\"a.mp3\" Size=\"abc\" TTH=\"ROOT\"/>"),
			"(a.mp3,0,ROOT)"));
	return 1;
});

/*
	 * Nothing here may reach through a null currentDir, whatever the list says.
	 * The tree is empty in each case; that it returns at all is the assertion.
	 */
EXO_TEST(filelist_file_outside_any_listing,
{
	EXO_ASSERT(check("file outside any listing",
			"<File Name=\"a\" Size=\"1\" TTH=\"T\"/>",
			""));
	return 1;
});

EXO_TEST(filelist_directory_outside_any_listing,
{
	EXO_ASSERT(check("directory outside any listing",
			"<Directory Name=\"a\"/>",
			""));
	return 1;
});

EXO_TEST(filelist_end_tag_with_nothing_open,
{
	EXO_ASSERT(check("end tag with nothing open",
			"</Directory><File Name=\"a\" Size=\"1\" TTH=\"T\"/>",
			""));
	return 1;
});

EXO_TEST(filelist_more_end_tags_than_start_tags,
{
	EXO_ASSERT(check("more end tags than start tags",
			LIST("<Directory Name=\"a\"></Directory></Directory></Directory>"
			     "<File Name=\"x\" Size=\"1\" TTH=\"T\"/>"),
			"[a]"));
	return 1;
});

EXO_TEST(filelist_unclosed_directory,
{
	EXO_ASSERT(check("unclosed directory",
			LIST("<Directory Name=\"a\"><File Name=\"x\" Size=\"1\" TTH=\"T\"/>"),
			"[a(x,1,T)]"));
	return 1;
});

EXO_TEST(filelist_nested_listings,
{
	EXO_ASSERT(check("nested listings",
			LIST(LIST("<File Name=\"a\" Size=\"1\" TTH=\"T\"/>")),
			"(a,1,T)"));
	return 1;
});

EXO_TEST(filelist_junk_instead_of_a_listing,
{
	EXO_ASSERT(check("junk instead of a listing", "not xml at all", ""));
	return 1;
});

EXO_TEST(filelist_empty_document,
{
	EXO_ASSERT(check("empty document", "", ""));
	return 1;
});

EXO_TEST(filelist_unknown_elements_are_ignored,
{
	EXO_ASSERT(check("unknown elements are ignored",
			LIST("<Nonsense Name=\"x\"/>"
			     "<File Name=\"a\" Size=\"1\" TTH=\"T\"/>"),
			"(a,1,T)"));
	return 1;
});
