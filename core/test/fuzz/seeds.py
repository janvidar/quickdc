#!/usr/bin/env python3
"""seeds.py DIR: write what the fuzzers start from, DIR/corpus/TARGET/* and DIR/dict/TARGET.

Besides what is written out here, every string in the tests that looks like
input for a target is taken as one.
"""

import pathlib
import re
import sys

here = pathlib.Path(__file__).resolve().parent
core = here.parents[1]
out = pathlib.Path(sys.argv[1])

TTH = "MWXFLX5NO4T54FMVTGZ6UXER2QKN6J2IGGL3W7A"
CID = "2OAQNIXGXYDKKV5VMUWQJMEYEFQ64QPULDCLPTI"
MAGNET = f"magnet:?xt=urn:tree:tiger:{TTH}&dn=a%20b.png&xl=123"


def write(target, seeds, words):
    folder = out / "corpus" / target
    folder.mkdir(parents=True, exist_ok=True)
    for number, seed in enumerate(dict.fromkeys(seeds)):
        (folder / f"seed{number}").write_text(seed, encoding="utf-8", errors="replace", newline="")

    def quoted(word):
        return "".join(chr(b) if 32 <= b < 127 and b not in b'"\\' else f"\\x{b:02X}" for b in word.encode())

    (out / "dict").mkdir(parents=True, exist_ok=True)
    (out / "dict" / target).write_text("".join(f'"{quoted(w)}"\n' for w in dict.fromkeys(words)))


def strings_in_tests():
    # samurai is beside the core, in the superproject and in a standalone checkout alike.
    folders = [core / "test" / "exotic", core.parents[1] / "samurai" / "test"]
    for path in sorted(p for f in folders for p in f.rglob("*") if p.suffix in (".tcc", ".cpp")):
        for text in re.findall(r'"((?:[^"\\\n]|\\["\\nrt])*)"', path.read_text(errors="replace")):
            yield re.sub(r"\\(.)", lambda m: {"n": "\n", "r": "\r", "t": "\t"}.get(m[1], m[1]), text)


def first_words(lines):
    return [line.split(" ")[0] + " " for line in lines]


tests = list(dict.fromkeys(strings_in_tests()))
adc = sorted(s for s in tests if re.match(r"[BIHDEFUC][A-Z]{3} ", s))

write("adcparser", adc[:400] + [
    f"BINF AAAB ID{CID} NIbob I41.2.3.4 SUTCP4,UDP4", "IBBL general EN1 TS99 DEx\\sy",
    f"IBBI general {TTH} TS123 NIbob SI100 SUhello", "FSCH AAAB +TCP4-NAT0 ANfoo", "DMSG AAAB AAAC hi PMAAAB TS1",
], ["BINF ", "IBBL ", "IBBI ", "FSCH ", "+TCP4", "-NAT0", "\\s", "\\n", "\\\\", " TS", " ID", " NI", " SI", " SU",
    " EN", " RF", " PA", " RM1", TTH, CID])

lines = [
    "IBBD general DEx EN5 TS9 PM15 MX100", f"IBBL general {TTH} TS9 NIbob ID{CID} SI10 SUhey",
    f"IBBL general {TTH} RM1", "IHIS TS5", "IMSG hi TS5 RT1", f"BMSG AAAC ![a]({MAGNET}) RT1",
    "DMSG AAAC AAAB hi PMAAAC", "DTPN AAAC AAAB 11", "FTPN AAAC +TYPE 02", "ISTA 230 x TL5", "ISTA 232 x TL2147483647", "ISTA 143 x FCDCTM",
    "ISTA 246 x I41.2.3.4", "IQUI AAAC MSx RDadc://127.0.0.1:1 DI1 TL5", "IGPA MFRGG", "ISUP ADBASE RMTIGR",
    "BSCH AAAC ANfoo TOx", f"BSCH AAAC TR{TTH} TOx", f"DRES AAAC AAAB FN/a/b SI5 SL1 TR{TTH} TOx", "DPSR AAAC AAAB",
    "DCTM AAAC AAAB ADC/1.0 55 tok", "DRCM AAAC AAAB ADC/1.0 tok", "DNAT AAAC AAAB ADC/1.0 5 t",
    "DRNT AAAC AAAB ADC/1.0 5 t", "BINF AAAC DEfoo AW1 CT4 KPSHA256/ABC", "IINF NIx DEy VEz", "ISID AAAB",
    "DSTA AAAC AAAB 142 x TOt PRADC/1.0",
    "ICMD Hub/Kick CT2 TTHMSG\\s+kick\\\\s%[userNI]\\\\s%[line:Why/0/spam/a//b]\\n", "ICMD Hub/- CT3 SP1", "ICMD Hub/Kick RM1",
]
write("adc_client", [p + s for s in lines for p in "01"] + ["1" + "\n".join(lines)]
      + ["1" + s for s in adc if s[0] in "IBDEF"][:200],
      first_words(lines) + ["AAAA", "AAAB", "AAAC", "\n", "\\s", "\\n", " TS", " TL", " RD", " RT1", " ID", " KP",
                            " I4", " I6", " CT", " FC", TTH, CID, "127.0.0.1"])

lines = [
    "aBMSG AAAA hello", "aBINF AAAA DEx SS5", "aHSUP ADBBS0 RMHIS0", "aBSCH AAAA ANfoo TO1", "aFSCH AAAA +TCP4 ANx", "aFTPN AAAA +TYPE 11", "bDTPN AAAB AAAA 11",
    "bDMSG AAAB AAAA hi PMAAAB", "bEMSG AAAB AAAA hi PMAAAB", "bDCTM AAAB AAAA ADC/1.0 1234 tok",
    "bDRCM AAAB AAAA ADC/1.0 tok", "bDNAT AAAB AAAA ADC/1.0 12 t", "bDRNT AAAB AAAA ADC/1.0 12 t",
    "bDSTA AAAB AAAA 142 x TOt", "bDRES AAAB AAAA FN/x SI1 SL2 TOt", f"aHBBP general {TTH} SI100 SUhello",
    "aHBBL general TS0", "aHBBL general RT1 TS5", "aHPAS ABC", "aHDSC AAAB", "aHMSG +help",
] + ["aBMSG AAAA +" + s for s in ("help", "ban\\sbob", "kick\\sbob", "topic\\sx", "accounts", "unban\\sx",
                                  "redirect\\sbob\\sadc://x", "myip", "stats", "history\\s5", "uptime")]
write("adc_hub", [p + s for s in lines for p in "13"] + ["3" + "\n".join(lines)]
      + ["1a" + s for s in adc if s[0] in "HBDEF"][:200],
      ["AAAA", "AAAB", "AAAC", "\na", "\nb", "BMSG ", "BINF ", "HBBP general ", "HBBL general ", "HSUP AD", "RM",
       "DMSG ", "DCTM ", "HPAS ", "FSCH ", "+", "\\s", " I4127.0.0.1", " I6::1", " NI", " SU", " CT", " TS", " PM",
       TTH, CID])

lines = [
    "CSUP ADBASE ADTIGR ADZLIG", f"CINF ID{CID} TOtok", "CGET file files.xml 0 -1", "CGET list / 0 -1 RE1",
    "CGET list / 0 -1 ZL1", f"CGET tthl TTH/{TTH} 0 -1", f"CGET file TTH/{TTH} 0 10", "CGFI file files.xml",
    f"CSND file TTH/{TTH} 0 10", "CSND file files.xml.bz2 0 10", "CSTA 151 no", "CRES FN/a SI5",
]
write("adc_peer", [p + s for s in lines for p in "0123"] + ["3" + "\n".join(lines)]
      + ["1" + s for s in adc if s[0] == "C"][:100],
      first_words(lines) + ["\n", "file ", "list ", "tthl ", "files.xml", "TTH/" + TTH, " 0 -1", " ZL1", " RE1",
                            " TO", " ID", "9223372036854775807", CID])

lines = [
    "$MyNick x", "$Lock EXTENDEDPROTOCOLABC Pk=x", "$Key abc", "$Direction Upload 1", "$Error x", "$Failed x",
    "$FileLength 12", "$MaxedOut", "$GetListLen", "$Get files.xml.bz2$1", "$Get files.xml$2$3",
    "$Supports ADCGet CHUNK ", "$Send", "$GetZBlock 0 -1 x\\y", "$ADCGET file files.xml 0 -1",
    "$ADCGET list / 0 -1 ZL1", f"$ADCGET tthl TTH/{TTH} 0 -1", f"$ADCSND file TTH/{TTH} 0 100",
]
write("nmdc_client", [str(i % 4) + s for i, s in enumerate(lines)] + [
    "1" + "\n".join(lines), "3" + "\n".join(lines[8:]),
    "3$ADCGET file files.xml 0 -1\n$Send\n$ADCGET file files.xml 1 5\n$Send",
], first_words(lines) + ["\0", "$", "\n", " ZL1", "files.xml", " Pk=", "Upload", "Download", "-1",
                         "9223372036854775807", "18446744073709551615", "CHUNK "])

lines = [
    "$To: QuickDC From: bob $<bob> hi", "$Quit bob", "$Hello eve", "$UserIP bob 1.2.3.4$$eve 2.3.4.5$$",
    "$Search 1.2.3.4:412 F?T?0?1?foo$bar", f"$Search Hub:bob F?T?0?9?TTH:{TTH}",
    "$SR bob dir\\file.bin\x051234 1/2\x05Hub (1.2.3.4:411)",
    f"$SR bob d\\f\x051234 1/2\x05TTH:{TTH} (1.2.3.4:411)\x05QuickDC",
    "$MyINFO $ALL eve d<++ V:1,M:P,H:1/2/3,S:4>$ $LAN(T1)\x01$a@b$99$", "$OpList bob$$eve$$", "$HubName foo",
    "$HubTopic bar", "$GetPass", "$BadPass", "$LogedIn bob", "$NickList bob$$eve$$", "$Supports UserIP2 NoGetINFO ",
    "$ForceMove 1.2.3.4:411", "$HubIsFull", "$Lock EXTENDEDPROTOCOLABC Pk=x", "<bob> hi", "* bob waves",
    "$UserCommand 1 3 a\\b$<%[mynick]> x&#124;", "$ConnectToMe QuickDC 1.2.3.4:55", "$ConnectToMe QuickDC 1.2.3.4:55S",
    "$ValidateDenide", "$RevConnectToMe bob QuickDC",
]
write("nmdc_hub", [p + s for s in lines for p in "01"] + ["1" + "\n".join(lines)]
      + ["1" + s.rstrip("|") for s in sorted(s for s in tests if s.startswith("$"))[:200]],
      first_words(lines) + ["$ $", "$$", "\0", "\x05", "\n", "$", "<++ ", "V:", "M:", "H:", "S:", "TTH:", TTH,
                            " From: ", "bob", "QuickDC", "1.2.3.4:411", "&#124;", "&#36;", "Hub:"])

listing = (f'<?xml version="1.0" encoding="utf-8"?><FileListing Version="1" CID="{CID}" Base="/" Generator="x">'
           f'<Directory Name="a"><File Name="b" Size="1" TTH="{TTH}"/><Directory Name="c" Incomplete="1"/>'
           "</Directory></FileListing>")
nested = "<FileListing>" + '<Directory Name="a">' * 200 + "</Directory>" * 200 + "</FileListing>"
xml = [s for s in tests if "<" in s and ">" in s]
words = ["<?xml ", "?>", "<!--", "-->", "<![CDATA[", "]]>", "<!DOCTYPE", "&#x", "&#", "&amp;", "&lt;",
         "<Directory Name=", "</Directory>", "<File ", "TTH=", " Size=", " Name=", '"', "<FileListing",
         "</FileListing>", "\ufeff", TTH]
write("filelist", [listing, nested] + xml[:150], words)
write("xml", [listing, "<a>&#65;&#x41;&amp;<![CDATA[x]]><!-- c --><?pi x?></a>", "<!DOCTYPE a><a/>"] + xml[:300], words)

markdown = [
    f"![a]({MAGNET})", f'[a](<{MAGNET}> "t")', f"<{MAGNET}>",
    "[[a](b)](c) `x` ``y`` \\[ ```\ncode\n```\n    ind\n",
    "> a\n> > b\n- c\n  1. d\n\n| a | b |\n|---|:-:|\n| 1 | 2 |\n\n# h\n***x** y*\n"
    "~~s~~ https://a.b/c?d=(e) &amp; &#65; a@b.c\n---\n",
]
words = ["![", "](", ")", "> ", "- ", "1. ", "```", "~~~", "**", "__", "~~", "`", "| ", "|---|", "&amp;", "&#",
         "https://", "www.", "magnet:?xt=urn:tree:tiger:", "&dn=", "&xl=", TTH, "<", ">", "\\", "\n\n", "    ", "\t",
         "#", "===", "---", "*", "_", "[", "]", "[x] ", "mailto:", "\0", "\u00a0"]
write("chat", markdown + [MAGNET], words)
# The application's own target; its examples are CommonMark's, where they are to be had.
examples = []
for path in sorted((core.parents[1] / "tests" / "data").glob("*")):
    if path.suffix in (".txt", ".md"):
        examples += re.findall(r"`{32} example\n(.*?)\n\.\n", path.read_text(errors="replace"), re.S)
write("markdown", markdown + examples[:700], words)

write("bbspost", [f"IBB0 ID{CID}\nbody", f"IBB0 ID{CID} PA{TTH} SJa\\sb DA123 RT1 SGx\nbody\n\x01",
                  ] + [s for s in tests if s.count("\n") > 2][:200],
      ["IBB0", " ID", " PA", " SJ", " DA", " RT1", " SG", "\n", "\\s", "\\n", "\\\\", TTH, CID])

feed = ('{"format":1,"channel":"stable","platform":"linux","version":"1.2.3","url":"https://x/y","size":123,'
        '"sha256":"%s","signature":"%s"}' % ("ab" * 32, "cd" * 64))
write("json", [feed, '{"a":[1,-2.5e3,true,null,"x\\u0041\\ud83d\\ude00"]}'] + [s for s in tests if s[:1] in ("{", "[")][:200],
      ["{", "}", "[", "]", "\\u", "\\ud83d", "null", "true", "false", "1e999", "-0", '"format":1', '"channel"',
       '"platform"', '"version"', '"url"', '"size"', '"sha256"', '"signature"', '"mldsa87"', "ab" * 32])

write("http", [
    "\x10HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello",
    "\x03HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;x=y\r\nhello\r\n0\r\nA: b\r\n\r\n",
    "\x01HTTP/1.0 302 F\r\nLocation: /x\r\n\r\nabc", "\x07HTTP/1.1 100 C\r\n\r\nHTTP/1.1 204 N\r\n\r\n",
] + ["\x05" + s for s in tests if s.startswith("HTTP/")][:200],
    ["HTTP/1.1 ", "\r\n\r\n", "\r\n", "Content-Length: ", "Transfer-Encoding: chunked", "FFFFFFFFFFFFFFFF\r\n",
     "18446744073709551615", "0\r\n", "Location: ", "Connection: close"])

write("url", ["http://a:b@h.x:80/p/../q?x#f\n../z", "adcs://[fe80::1%25eth0]:411/?kp=SHA256/ABC\n//b/c",
              "dchub://1.2.3.4"] + [s for s in tests if "://" in s][:300],
      ["://", "[", "]", "%25", "@", ":", "../", "./", "//", "?", "#", "\n", "http", "adcs", "::1", "65536", "kp=SHA256/"])
