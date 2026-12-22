/*
 * Copyright (C) 2001-2010 Jan Vidar Krey, janvidar@extatic.org
 * See the file "COPYING" for licensing details.
 */

/*
 * Drives QueueXMLReader over ~/.quickdc/queue.xml as QueueManager::load() does,
 * and checks the queue that comes out.
 *
 * This file is written by the last run rather than by a peer, so the danger is
 * not a hostile list so much as a truncated or half-written one: whatever
 * survived a crash still has to load into something coherent. An entry that
 * cannot be trusted has to be dropped, because a wrong size or a wrong chunk
 * map means writing into the middle of somebody's file.
 *
 * QueueManager reads and writes its own file, so each case gets a path of its
 * own - never the real ~/.quickdc/queue.xml.
 */

#include "quickdc.h"
#include "network/downloadqueue.h"
#include "network/filesource.h"

#include <samurai/io/file.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <samurai/posix.h>
#include <filesystem>
#include <fstream>

/* 39 base32 characters, which is what the reader insists on. */
#define TTH1 "MWXFLX5NO4T54FMVTGZ6UXER2QKN6J2IGGL3W7A"
#define TTH2 "AAXFLX5NO4T54FMVTGZ6UXER2QKN6J2IGGL3W7A"

/*
 * Named by process as well as by counter, because each case here runs as a
 * process of its own and a static counter starts again at zero in every one of
 * them - which under a parallel run is two cases sharing a path.
 */
static std::string queuePath()
{
	static int counter = 0;
	return "/tmp/quickdc_queue_test_" + std::to_string((int) getpid())
		+ "_" + std::to_string(counter++) + ".xml";
}

static void writeFile(const std::string& path, const char* content)
{
	FILE* fh = fopen(path.c_str(), "wb");
	if (!fh) return;
	fwrite(content, 1, strlen(content), fh);
	fclose(fh);
}

static void removeFile(const std::string& path)
{
	Samurai::IO::File(path).remove();
	Samurai::IO::File(path + ".new").remove();
}

/*
 * Renders the loaded queue so a whole file can be asserted at once, including
 * the entries that should not have survived.
 */
static std::string render(QuickDC::QueueManager& queue)
{
	std::string out;
	for (QuickDC::QueueFile* file = queue.first(); file; file = queue.next())
	{
		out += "[";
		out += file->getLocalFilename();
		out += " ";
		out += std::to_string(file->getSize());
		out += " ";
		out += file->getTTH() ? file->getTTH() : "-";
		out += " ";
		out += QuickDC::QueueFile::convertPriority(file->getPriority());
		out += " done=";
		out += std::to_string(file->getDoneBytes());

		for (size_t n = 0; n < file->countSources(); n++)
		{
			QuickDC::FileSource* source = file->getSource(n);
			out += " {";
			out += source->getHubUrl() ? source->getHubUrl() : "-";
			out += ",";
			out += source->getClientID() ? source->getClientID() : "-";
			out += "}";
		}
		out += "]";
	}
	return out;
}

static bool check(const char* label, const char* xml, const char* expect)
{
	const std::string path = queuePath();
	writeFile(path, xml);

	std::string out;
	{
		QuickDC::QueueManager queue(path.c_str());
		out = render(queue);
	}

	const bool matched = (out == expect);
	if (!matched)
		printf("    %s\n      expected: %s\n      actual:   %s\n",
			label, expect, out.c_str());

	removeFile(path);
	return matched;
}

#define QUEUE(body) \
	"<?xml version=\"1.1\" encoding=\"utf-8\" standalone=\"yes\"?>\r\n" \
	"<DownloadQueue version=\"1\" updated=\"1000\">\r\n" body "</DownloadQueue>\r\n"

#define FILE1(extra) \
	"<File name=\"/tmp/a.bin\" size=\"1000\" tth=\"" TTH1 "\" added=\"1138411637\"" extra

/* A missing or empty file leaves an empty queue, not a failure. */
EXO_TEST(queue_missing_file,
{
		const std::string path = queuePath();
		removeFile(path);
		QuickDC::QueueManager queue(path.c_str());
		EXO_ASSERT(queue.size() == 0);
		EXO_ASSERT(queue.first() == 0);
	
	return 1;
});

/* Lookups have to find what was loaded. */
EXO_TEST(queue_lookups_find_the_loaded_file,
{
		const std::string path = queuePath();
		writeFile(path,
			QUEUE("<File name=\"/tmp/a.bin\" size=\"1000\" tth=\"" TTH1 "\"/>"));
		{
			QuickDC::QueueManager queue(path.c_str());
			EXO_ASSERT(queue.size() == 1);

			QuickDC::QueueFile* byTTH = queue.getFileByTTH(TTH1);
			EXO_ASSERT(byTTH != 0);
			EXO_ASSERT(byTTH && !strcmp(byTTH->getLocalFilename(), "/tmp/a.bin"));

			QuickDC::QueueFile* byName = queue.getFileByName("/tmp/a.bin");
			EXO_ASSERT(byName == byTTH);

			EXO_ASSERT(queue.getFileByTTH(TTH2) == 0);
		}
		removeFile(path);
	
	return 1;
});

/*
	 * What save() writes, load() has to read back. This is the path the client
	 * actually takes: read at start-up, queue something, write at shutdown.
	 *
	 * Queueing the extra file is what makes this test anything at all - load()
	 * clears the dirty flag and save() returns early while it is clear, so a
	 * shutdown that changed nothing rewrites nothing.
	 */
EXO_TEST(queue_save_and_load_round_trip,
{
	/* TCCIFY: reports failure or a skip its own way. Convert by hand
	   to EXO_FAIL(msg) / EXO_SKIP(reason) - this test cannot fail
	   as it stands. */

		const std::string path = queuePath();
		writeFile(path,
			QUEUE("<File name=\"/tmp/a &amp; b\" size=\"1000\" tth=\"" TTH1 "\" priority=\"high\">"
			      "<Source url=\"adc://host:412/AAAA\"/>"
			      "<Chunk start=\"0\" end=\"400\"/>"
			      "</File>"));

		const char* expect =
			"[/tmp/a & b 1000 " TTH1 " high done=400 {adc://host:412,AAAA}]"
			"[/tmp/added 55 " TTH2 " normal done=0]";

		std::string first;
		{
			QuickDC::QueueManager queue(path.c_str());
			EXO_ASSERT(queue.add("/tmp/added", TTH2, 55) != 0);
			first = render(queue);
		}

		std::string second;
		{
			QuickDC::QueueManager queue(path.c_str());
			second = render(queue);
		}

		EXO_ASSERT(first == expect);
		if (first != second)
		{
			const std::string why = "a save/load round trip changed the queue:\n"
				"      first:  " + first + "\n      second: " + second;
			EXO_FAIL(why.c_str());
		}

		removeFile(path);
	
	return 1;
});

/* A queue nothing touched is left on disk exactly as it was found. */
EXO_TEST(queue_an_untouched_queue_is_not_rewritten,
{
		const std::string path = queuePath();
		const char* original =
			QUEUE("<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\"/>");
		writeFile(path, original);

		{
			QuickDC::QueueManager queue(path.c_str());
			EXO_ASSERT(queue.size() == 1);
		}

		FILE* fh = fopen(path.c_str(), "rb");
		std::string after;
		if (fh)
		{
			char buf[4096];
			size_t got = fread(buf, 1, sizeof(buf), fh);
			after.assign(buf, got);
			fclose(fh);
		}

		EXO_ASSERT(after == original);
		removeFile(path);
	
	return 1;
});

EXO_TEST(queue_empty_queue,
{
	EXO_ASSERT(check("empty queue", QUEUE(""), ""));
	return 1;
});

EXO_TEST(queue_one_file,
{
	EXO_ASSERT(check("one file",
			QUEUE(FILE1("></File>")),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_self_closing_file,
{
	EXO_ASSERT(check("self-closing file",
			QUEUE(FILE1("/>")),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_two_files,
{
	EXO_ASSERT(check("two files",
			QUEUE("<File name=\"/tmp/a.bin\" size=\"1000\" tth=\"" TTH1 "\"/>"
			      "<File name=\"/tmp/b.bin\" size=\"2000\" tth=\"" TTH2 "\"/>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"
			"[/tmp/b.bin 2000 " TTH2 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_every_priority,
{
	EXO_ASSERT(check("every priority",
			QUEUE("<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\" priority=\"paused\"/>"
			      "<File name=\"/tmp/b\" size=\"1\" tth=\"" TTH2 "\" priority=\"high\"/>"),
			"[/tmp/a 1 " TTH1 " paused done=0]"
			"[/tmp/b 1 " TTH2 " high done=0]"));
	return 1;
});

EXO_TEST(queue_unknown_priority_falls_back_to_normal,
{
	EXO_ASSERT(check("unknown priority falls back to normal",
			QUEUE(FILE1(" priority=\"urgent\"/>")),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_escaped_filename,
{
	EXO_ASSERT(check("escaped filename",
			QUEUE("<File name=\"/tmp/a &amp; b\" size=\"1\" tth=\"" TTH1 "\"/>"),
			"[/tmp/a & b 1 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_utf_8_filename,
{
	EXO_ASSERT(check("utf-8 filename",
			QUEUE("<File name=\"/tmp/Bj\xc3\xb8rn\" size=\"1\" tth=\"" TTH1 "\"/>"),
			"[/tmp/Bj\xc3\xb8rn 1 " TTH1 " normal done=0]"));
	return 1;
});

/* Sources hang off the file they were found for. */
EXO_TEST(queue_file_with_sources,
{
	EXO_ASSERT(check("file with sources",
			QUEUE(FILE1(">")
			      "<Source url=\"adc://host:412/AAAA\"/>"
			      "<Source url=\"adc://host:412/BBBB\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0 {adc://host:412,AAAA} {adc://host:412,BBBB}]"));
	return 1;
});

EXO_TEST(queue_the_same_source_twice_is_kept_once,
{
	EXO_ASSERT(check("the same source twice is kept once",
			QUEUE(FILE1(">")
			      "<Source url=\"adc://host:412/AAAA\"/>"
			      "<Source url=\"adc://host:412/AAAA\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0 {adc://host:412,AAAA}]"));
	return 1;
});

EXO_TEST(queue_source_with_no_url,
{
	EXO_ASSERT(check("source with no url",
			QUEUE(FILE1(">") "<Source/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_source_with_an_unusable_url,
{
	EXO_ASSERT(check("source with an unusable url",
			QUEUE(FILE1(">") "<Source url=\"not a url\"/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

/* Too many failures to be worth carrying across a restart. */
EXO_TEST(queue_source_that_has_failed_too_often,
{
	EXO_ASSERT(check("source that has failed too often",
			QUEUE(FILE1(">")
			      "<Source url=\"adc://host:412/AAAA\" retries=\"9999\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_source_not_seen_for_years,
{
	EXO_ASSERT(check("source not seen for years",
			QUEUE(FILE1(">")
			      "<Source url=\"adc://host:412/AAAA\" lastseen=\"1000\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_source_outside_any_file,
{
	EXO_ASSERT(check("source outside any file",
			QUEUE("<Source url=\"adc://host:412/AAAA\"/>"),
			""));
	return 1;
});

/* Chunks say what is already on disk, so a wrong one corrupts a file. */
EXO_TEST(queue_file_with_a_chunk,
{
	EXO_ASSERT(check("file with a chunk",
			QUEUE(FILE1(">") "<Chunk start=\"0\" end=\"400\"/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=400]"));
	return 1;
});

EXO_TEST(queue_several_chunks,
{
	EXO_ASSERT(check("several chunks",
			QUEUE(FILE1(">")
			      "<Chunk start=\"0\" end=\"100\"/>"
			      "<Chunk start=\"500\" end=\"600\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=200]"));
	return 1;
});

/* addRange() coalesces, so an overlap cannot inflate the total. */
EXO_TEST(queue_overlapping_chunks,
{
	EXO_ASSERT(check("overlapping chunks",
			QUEUE(FILE1(">")
			      "<Chunk start=\"0\" end=\"400\"/>"
			      "<Chunk start=\"200\" end=\"600\"/>"
			      "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=600]"));
	return 1;
});

EXO_TEST(queue_chunk_past_the_end_of_the_file,
{
	EXO_ASSERT(check("chunk past the end of the file",
			QUEUE(FILE1(">") "<Chunk start=\"0\" end=\"5000\"/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_chunk_that_ends_before_it_starts,
{
	EXO_ASSERT(check("chunk that ends before it starts",
			QUEUE(FILE1(">") "<Chunk start=\"400\" end=\"100\"/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_empty_chunk,
{
	EXO_ASSERT(check("empty chunk",
			QUEUE(FILE1(">") "<Chunk start=\"100\" end=\"100\"/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_chunk_with_no_bounds,
{
	EXO_ASSERT(check("chunk with no bounds",
			QUEUE(FILE1(">") "<Chunk/>" "</File>"),
			"[/tmp/a.bin 1000 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_chunk_outside_any_file,
{
	EXO_ASSERT(check("chunk outside any file",
			QUEUE("<Chunk start=\"0\" end=\"100\"/>"),
			""));
	return 1;
});

/* A file we cannot trust is dropped rather than guessed at. */
EXO_TEST(queue_file_with_no_name,
{
	EXO_ASSERT(check("file with no name",
			QUEUE("<File size=\"1000\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_no_size,
{
	EXO_ASSERT(check("file with no size",
			QUEUE("<File name=\"/tmp/a\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_a_zero_size,
{
	EXO_ASSERT(check("file with a zero size",
			QUEUE("<File name=\"/tmp/a\" size=\"0\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_an_unreadable_size,
{
	EXO_ASSERT(check("file with an unreadable size",
			QUEUE("<File name=\"/tmp/a\" size=\"lots\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_no_tth,
{
	EXO_ASSERT(check("file with no tth",
			QUEUE("<File name=\"/tmp/a\" size=\"1000\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_a_short_tth,
{
	EXO_ASSERT(check("file with a short tth",
			QUEUE("<File name=\"/tmp/a\" size=\"1000\" tth=\"TOOSHORT\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_a_long_tth,
{
	EXO_ASSERT(check("file with a long tth",
			QUEUE("<File name=\"/tmp/a\" size=\"1000\" tth=\"" TTH1 "EXTRA\"/>"),
			""));
	return 1;
});

EXO_TEST(queue_file_with_an_empty_name,
{
	EXO_ASSERT(check("file with an empty name",
			QUEUE("<File name=\"\" size=\"1000\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

/* A dropped file must not take the ones around it with it. */
EXO_TEST(queue_a_dropped_file_among_good_ones,
{
	EXO_ASSERT(check("a dropped file among good ones",
			QUEUE("<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\"/>"
			      "<File name=\"/tmp/bad\" size=\"1\" tth=\"SHORT\"/>"
			      "<File name=\"/tmp/b\" size=\"1\" tth=\"" TTH2 "\"/>"),
			"[/tmp/a 1 " TTH1 " normal done=0]"
			"[/tmp/b 1 " TTH2 " normal done=0]"));
	return 1;
});

/* Sources and chunks after a dropped file have no file to attach to. */
EXO_TEST(queue_children_of_a_dropped_file,
{
	EXO_ASSERT(check("children of a dropped file",
			QUEUE("<File name=\"/tmp/bad\" size=\"0\" tth=\"" TTH1 "\">"
			      "<Source url=\"adc://host:412/AAAA\"/>"
			      "<Chunk start=\"0\" end=\"10\"/>"
			      "</File>"
			      "<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH2 "\"/>"),
			"[/tmp/a 1 " TTH2 " normal done=0]"));
	return 1;
});

/* Malformed structure. */
EXO_TEST(queue_nested_files,
{
	EXO_ASSERT(check("nested files",
			QUEUE("<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\">"
			      "<File name=\"/tmp/b\" size=\"1\" tth=\"" TTH2 "\"/>"
			      "</File>"),
			"[/tmp/a 1 " TTH1 " normal done=0]"));
	return 1;
});

/*
 * A stray end tag stops the read where it is, so nothing after it is loaded.
 *
 * The reader used to complain and then carry on, which recovered the entry below
 * - and which meant acting on a document nobody wrote, since there is no telling
 * what else is wrong with a file that is already malformed. What survives now is
 * whatever parsed before the error, and here that is nothing: the corruption is
 * the first thing in the file.
 */
EXO_TEST(queue_end_tag_with_nothing_open,
{
	EXO_ASSERT(check("end tag with nothing open",
			QUEUE("</File><File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\"/>"),
			""));
	return 1;
});

/* And what came before it does survive, which is what makes that a stop rather
   than a refusal of the whole file. */
EXO_TEST(queue_entries_before_a_stray_end_tag_are_kept,
{
	EXO_ASSERT(check("entries before a stray end tag",
			QUEUE("<File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\"/>"
			      "</File>"
			      "<File name=\"/tmp/b\" size=\"1\" tth=\"" TTH2 "\"/>"),
			"[/tmp/a 1 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_truncated_in_the_middle_of_a_file,
{
	EXO_ASSERT(check("truncated in the middle of a file",
			"<DownloadQueue><File name=\"/tmp/a\" size=\"1000\" tth=\"" TTH1 "\">"
			"<Chunk start=\"0\" end=\"100\"/>",
			""));
	return 1;
});

EXO_TEST(queue_not_xml_at_all,
{
	EXO_ASSERT(check("not xml at all", "this is not a download queue", ""));
	return 1;
});

EXO_TEST(queue_unknown_elements_are_ignored,
{
	EXO_ASSERT(check("unknown elements are ignored",
			QUEUE("<Nonsense/><File name=\"/tmp/a\" size=\"1\" tth=\"" TTH1 "\"/>"),
			"[/tmp/a 1 " TTH1 " normal done=0]"));
	return 1;
});

EXO_TEST(queue_empty_file,
{
	EXO_ASSERT(check("empty file", "", ""));
	return 1;
});

/* A file list request is announced as it ends, while it can still be read. */
EXO_TEST(queue_a_file_list_request_is_announced_as_it_ends,
{
	class Watcher : public QuickDC::QueueListener {
		public:
			void EventFilelistFinished(const QuickDC::FilelistRequest* request) override
			{
				hub = request->getHubUrl();
				cid = request->getClientID();
				count++;
			}

			std::string hub;
			std::string cid;
			int count = 0;
	};

	const std::string path = queuePath();
	{
		QuickDC::QueueManager queue(path.c_str());
		Watcher watcher;
		QuickDC::Subscription subscription = queue.subscribe(&watcher);

		QuickDC::FilelistRequest* request =
			queue.requestFilelist("adc://hub.example.org:412", "SOMEBODYSCID");
		EXO_ASSERT(request != nullptr);
		EXO_ASSERT_EQ_INT(watcher.count, 0);

		queue.removeFilelistRequest(request);
		EXO_ASSERT_EQ_INT(watcher.count, 1);
		EXO_ASSERT(watcher.hub == "adc://hub.example.org:412");
		EXO_ASSERT(watcher.cid == "SOMEBODYSCID");
	}
	removeFile(path);
	return 1;
});

#define CID_A "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
#define CID_B "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"

/* A CID is the peer on every ADC hub, however the hub is spelled. */
EXO_TEST(queue_one_cid_on_two_adc_hubs_is_one_source,
{
	QuickDC::QueueFile file("/tmp/one-peer.bin", TTH1, 1000);
	file.addSource(new QuickDC::FileSource("adc://hub.example:412", CID_A));
	file.addSource(new QuickDC::FileSource("ADC://HUB.example:412", CID_A));
	file.addSource(new QuickDC::FileSource("adcs://other.example:1511", CID_A));
	EXO_ASSERT_EQ_UINT(file.countSources(), 1u);

	file.addSource(new QuickDC::FileSource("adc://hub.example:412", CID_B));
	EXO_ASSERT_EQ_UINT(file.countSources(), 2u);
	EXO_ASSERT(file.findSource("adcs://other.example:1511", CID_B) != 0);
	return 1;
});

/* An NMDC nickname is only somebody on the hub that has it. */
EXO_TEST(queue_one_nick_is_one_source_per_nmdc_hub,
{
	QuickDC::QueueFile file("/tmp/one-nick.bin", TTH1, 1000);
	file.addSource(new QuickDC::FileSource("dchub://hub.example:411", "alice"));
	file.addSource(new QuickDC::FileSource("dchub://HUB.EXAMPLE:411", "alice"));
	EXO_ASSERT_EQ_UINT(file.countSources(), 1u);

	file.addSource(new QuickDC::FileSource("dchub://other.example:411", "alice"));
	EXO_ASSERT_EQ_UINT(file.countSources(), 2u);
	return 1;
});

namespace {

class Scheduler : public QuickDC::QueueManager {
	public:
		using QuickDC::QueueManager::QueueManager;
		using QuickDC::QueueManager::isPeerBusyWith;
};

}

/* One request per peer and file: a second source naming the same peer is not asked as well. */
EXO_TEST(queue_a_peer_already_asked_for_a_file_is_not_asked_again,
{
	const std::string path = queuePath();
	{
		Scheduler queue(path.c_str());
		QuickDC::QueueFile* file = queue.add("/tmp/asked-once.bin", TTH1, 1000);
		EXO_ASSERT(file != 0);
		if (!file) return 0;

		QuickDC::FileSource* asked = new QuickDC::FileSource("adc://hub.example:412", CID_A);
		file->addSource(asked);
		EXO_ASSERT(queue.createRequest(file, asked) != 0);

		QuickDC::FileSource elsewhere("adcs://other.example:1511", CID_A);
		QuickDC::FileSource somebodyElse("adc://hub.example:412", CID_B);
		EXO_ASSERT(queue.isPeerBusyWith(file, &elsewhere));
		EXO_ASSERT(!queue.isPeerBusyWith(file, &somebodyElse));

		QuickDC::QueueFile* other = queue.add("/tmp/asked-once-too.bin", TTH2, 1000);
		EXO_ASSERT(other && !queue.isPeerBusyWith(other, &elsewhere));
	}
	removeFile(path);
	return 1;
});

/* ------------------------------------------------------------------------- */
/* The name a download is given                                              */
/* ------------------------------------------------------------------------- */

namespace {

/* A folder of its own to download into, gone afterwards with what is in it. */
class Folder {
	public:
		Folder()
		{
			path = queuePath() + ".d";
			std::filesystem::create_directories(path);
		}
		~Folder()
		{
			std::error_code error;
			std::filesystem::remove_all(path, error);
		}

		std::string at(const char* leaf) const { return path + "/" + leaf; }
		void put(const char* leaf, const char* content) const { writeFile(at(leaf), content); }

		std::string read(const std::string& leaf) const
		{
			std::ifstream in(path + "/" + leaf, std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}

		std::string path;
};

}

EXO_TEST(queue_a_name_on_disk_or_being_downloaded_to_is_not_given_out,
{
	Folder in;
	in.put("report.pdf", "mine");
	in.put("notes.txt.part", "half of it");
	in.put(".profile", "mine");

	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	QuickDC::QueueFile* report = queue.enqueue(in.at("report.pdf").c_str(), TTH1, 1000);
	QuickDC::QueueFile* notes = queue.enqueue(in.at("notes.txt").c_str(), TTH2, 1000);
	QuickDC::QueueFile* hidden = queue.enqueue(in.at(".profile").c_str(), 0, 1000);
	EXO_ASSERT(report && notes && hidden);
	if (!report || !notes || !hidden) return 0;

	EXO_ASSERT(report->getLocalFilename() == in.at("report (1).pdf"));
	EXO_ASSERT(notes->getLocalFilename() == in.at("notes (1).txt"));
	EXO_ASSERT(hidden->getLocalFilename() == in.at(".profile (1)"));
	EXO_ASSERT(in.read("report.pdf") == "mine");
	EXO_ASSERT(in.read("notes.txt.part") == "half of it");
	return 1;
});

EXO_TEST(queue_a_name_queued_for_something_else_is_not_joined,
{
	Folder in;
	QuickDC::QueueManager queue(in.at("queue.xml").c_str());

	QuickDC::QueueFile* hashed = queue.enqueue(in.at("report.pdf").c_str(), TTH1, 1000);
	QuickDC::QueueFile* plain = queue.enqueue(in.at("notes.txt").c_str(), 0, 1000);
	EXO_ASSERT(hashed && plain);
	if (!hashed || !plain) return 0;

	/* Another hash under a queued name, and one under a name queued with none. */
	QuickDC::QueueFile* other = queue.enqueue(in.at("report.pdf").c_str(), TTH2, 2000);
	EXO_ASSERT(other && other != hashed && other->getLocalFilename() == in.at("report (1).pdf"));
	queue.remove(other);
	other = queue.enqueue(in.at("notes.txt").c_str(), TTH2, 2000);
	EXO_ASSERT(other && other != plain && other->getLocalFilename() == in.at("notes (1).txt"));
	EXO_ASSERT(plain->getTTH() == 0);
	EXO_ASSERT_EQ_UINT(plain->getSize(), 1000u);
	EXO_ASSERT(std::string(hashed->getTTH()) == TTH1);

	/* Nor is what another entry is downloading into, nor one that would download into another's name. */
	QuickDC::QueueFile* part = queue.enqueue(in.at("report.pdf.part").c_str(), 0, 10);
	EXO_ASSERT(part && part->getLocalFilename() == in.at("report.pdf (1).part"));
	EXO_ASSERT(queue.enqueue(in.at("late.bin.part").c_str(), 0, 10) != 0);
	QuickDC::QueueFile* late = queue.enqueue(in.at("late.bin").c_str(), 0, 10);
	EXO_ASSERT(late && late->getLocalFilename() == in.at("late (1).bin"));

	/* The same hash again is the same download, whatever it is called. */
	const size_t before = queue.size();
	EXO_ASSERT(queue.enqueue(in.at("called otherwise.pdf").c_str(), TTH1, 1000) == hashed);
	EXO_ASSERT_EQ_UINT(queue.size(), before);

	/* And a name of our own making is refused rather than shared. */
	EXO_ASSERT(queue.add(in.at("report.pdf").c_str(), TTH1, 1000) == hashed);
	EXO_ASSERT(queue.add(in.at("report.pdf").c_str(), TTH2, 1000) == 0);
	EXO_ASSERT(queue.add(in.at("notes.txt").c_str(), TTH1, 1000) == 0);
	return 1;
});

EXO_TEST(queue_a_name_with_every_number_taken_is_refused,
{
	Folder in;
	in.put("a.b", "");
	for (int n = 1; n <= QUICKDC_FREE_NAME_TRIES; n++)
		in.put(("a (" + std::to_string(n) + ").b").c_str(), "");

	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	EXO_ASSERT(queue.enqueue(in.at("a.b").c_str(), TTH1, 1000) == 0);
	EXO_ASSERT_EQ_UINT(queue.size(), 0u);
	return 1;
});

/* What an entry read back from the queue had is its own, and is gone on with. */
EXO_TEST(queue_a_download_taken_up_again_keeps_its_own_part,
{
	Folder in;
	const std::string name = in.at("half.bin");
	in.put("half.bin.part", "0123456789");
	in.put("queue.xml", ("<DownloadQueue version=\"1\"><File name=\"" + name
		+ "\" size=\"20\" tth=\"" TTH1 "\"><Chunk start=\"0\" end=\"10\"/></File></DownloadQueue>").c_str());

	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	QuickDC::QueueFile* file = queue.enqueue(name.c_str(), TTH1, 20);
	EXO_ASSERT(file != 0);
	if (!file) return 0;
	EXO_ASSERT(file->getLocalFilename() == name);
	EXO_ASSERT(file->getTempFilename() == name + ".part");
	EXO_ASSERT_EQ_UINT(file->getDoneBytes(), 10u);
	EXO_ASSERT(in.read("half.bin.part") == "0123456789");
	return 1;
});

/* ------------------------------------------------------------------------- */
/* A queue file that is always readable, or else kept                        */
/* ------------------------------------------------------------------------- */

EXO_TEST(queue_what_a_source_calls_a_file_never_makes_the_queue_unreadable,
{
	Folder in;
	const std::string longName(100 * 1024, 'x');
	{
		QuickDC::QueueManager queue(in.at("queue.xml").c_str());
		QuickDC::QueueFile* file = queue.enqueue(in.at("one.bin").c_str(), TTH1, 1000);
		EXO_ASSERT(file && queue.enqueue(in.at("two.bin").c_str(), TTH2, 1000));
		file->addSource(new QuickDC::FileSource("adc://hub.example:412", CID_A, longName.c_str()));
		file->addSource(new QuickDC::FileSource("adc://hub.example:412", CID_B, "share/one.bin"));
	}

	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	EXO_ASSERT_EQ_UINT(queue.size(), 2u);
	QuickDC::QueueFile* file = queue.getFileByTTH(TTH1);
	EXO_ASSERT(file != 0);
	if (!file) return 0;
	EXO_ASSERT_EQ_UINT(file->countSources(), 2u);
	EXO_ASSERT(file->findSource("adc://hub.example:412", CID_A) != 0);
	return 1;
});

EXO_TEST(queue_a_queue_that_could_not_be_read_is_not_written_over,
{
	Folder in;
	const char* const broken = "<DownloadQueue version=\"1\"><File name=\"/tmp/a\" size=";
	in.put("queue.xml", broken);
	{
		QuickDC::QueueManager queue(in.at("queue.xml").c_str());
		EXO_ASSERT(queue.enqueue(in.at("new.bin").c_str(), TTH2, 1000) != 0);
	}

	EXO_ASSERT(in.read("queue.xml.unread.1") == broken);
	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	EXO_ASSERT_EQ_UINT(queue.size(), 1u);
	return 1;
});

EXO_TEST(queue_whose_word_a_size_is_outlives_a_restart,
{
	Folder in;
	{
		QuickDC::QueueManager queue(in.at("queue.xml").c_str());
		EXO_ASSERT(queue.enqueue(in.at("learnt.bin").c_str(), TTH1, 1000, true) != 0);
		EXO_ASSERT(queue.enqueue(in.at("given.bin").c_str(), TTH2, 1000) != 0);
	}

	QuickDC::QueueManager queue(in.at("queue.xml").c_str());
	QuickDC::QueueFile* learnt = queue.getFileByTTH(TTH1);
	QuickDC::QueueFile* given = queue.getFileByTTH(TTH2);
	EXO_ASSERT(learnt && given);
	if (!learnt || !given) return 0;
	learnt->doubtSize();
	given->doubtSize();
	EXO_ASSERT_EQ_UINT(learnt->getSize(), 0u);
	EXO_ASSERT_EQ_UINT(given->getSize(), 1000u);
	return 1;
});
