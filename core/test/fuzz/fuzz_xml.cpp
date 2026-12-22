/* The reader and the document built on it, which have to agree on what is well formed. */
#include "common.h"
#include <samurai/io/xml.h>

struct Reads : Samurai::IO::XmlContentHandler
{
	size_t n = 0;
	void startElement(std::string_view, std::string_view e, const Attributes& a) override
	{
		n += e.size();
		for (const auto& [k, v] : a) n += k.size() + v.size();
	}
	void endElement(std::string_view, std::string_view e) override { n += e.size(); }
	void characters(std::string_view c) override { n += c.size(); }
};

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
	const Exact in(d, n);
	const std::string_view text = in.text();
	Reads reads;
	Samurai::IO::XmlDocument doc;
	const bool read = Samurai::IO::XmlReader::parse(text, reads) == Samurai::IO::XmlError::Ok;
	const bool built = doc.parse(text) == Samurai::IO::XmlError::Ok;
	assert(read == built);
	return 0;
}
