#include "common.h"
#include "share/dcfilelist.h"

static size_t walk(Share::RemoteDir* dir)
{
	size_t n = strlen(dir->getName());
	for (size_t i = 0; i < dir->countEntries(); i++)
	{
		const auto* file = dir->getEntry(i);
		n += strlen(file->getName());
		if (file->getTTH()) n += strlen(file->getTTH());
	}
	for (size_t i = 0; i < dir->countSubdirs(); i++) n += walk(dir->getSubdir(i));
	return n;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	Samurai::IO::Buffer buffer;
	buffer.append(reinterpret_cast<const char*>(d), n);
	Share::RemoteDir root("/", nullptr);
	Share::XMLFileListHandler handler(&root, &buffer);
	handler.parse();
	walk(&root);
	return 0;
}
