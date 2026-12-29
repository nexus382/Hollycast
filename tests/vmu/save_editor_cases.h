// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "ui/vmu_editor/formats.h"
#include "ui/vmu_editor/transaction.h"
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <string>

namespace vmu_editor_test
{
using namespace vmu_editor;
using namespace vmu_editor::detail;

inline void check(bool v, const char* why)
{
	if (!v)
		throw std::runtime_error(why);
}

template <class F> void rejects(F f)
{
	try {
		f();
	} catch (const Error&) {
		return;
	}
	throw std::runtime_error("Expected rejection");
}

inline Bytes blank()
{
	Bytes b(CardBytes);
	const unsigned root = 255 * 512, fat = 254 * 512;
	std::fill_n(b.begin() + root, 16, 0x55);
	put16(&b[root + 0x46], 254);
	put16(&b[root + 0x48], 1);
	put16(&b[root + 0x4a], 253);
	put16(&b[root + 0x4c], 13);
	put16(&b[root + 0x50], 200);
	for (unsigned i = 0; i < 256; ++i)
		put16(&b[fat + i * 2], i < 200 ? 0xfffc : 0xfffa);
	for (unsigned i = 253; i > 241; --i)
		put16(&b[fat + i * 2], i - 1);
	return b;
}

inline File data(const std::string& name = "SAVEDATA", unsigned n = 1)
{
	File f;
	f.record[0] = DataFile;
	std::copy(name.begin(), name.end(), f.record.begin() + 4);
	f.record[16] = 0x20;
	f.record[17] = 0x26;
	f.record[18] = 0x12;
	f.record[19] = 0x21;
	f.record[23] = 0; // 2026-12-21 was Monday (VMU value 0).
	f.record[31] = 0xa7;
	put16(f.record.data() + 24, n);
	f.bytes.resize(n * 512);
	f.bytes[0] = 'H';
	f.bytes[16] = 'L';
	f.bytes[48] = 'A';
	put32(&f.bytes[72], n * 512 - 128);
	f.bytes.back() = 0x7d;
	return f;
}

inline void allocation()
{
	const auto a = blank();
	check(inspect(a).editable() && inspect(a).freeBlocks == 200, "blank metadata");
	const auto f = data("SAVE", 2);
	const auto b = insert(a, f);
	const auto i = inspect(b);
	check(i.editable() && i.freeBlocks == 198 && i.entries.size() == 1, "allocation count");
	const auto& e = i.entries[0];
	check(e.chain == std::vector<unsigned>({199, 198}), "data allocation direction");
	check(e.timestamp == "2026-12-21 00:00:00", "BCD timestamp");
	auto g = extract(b, e.offset);
	check(g.bytes == f.bytes && g.record[31] == 0xa7, "allocated bytes and reserved metadata");
	check(preview(g).title == "H" && preview(g).icon.empty(), "icon-free save is listed");
	check(inspect(erase(b, e.offset)).freeBlocks == 200 && a == blank(), "erase leaves caller snapshot unchanged");
	rejects([&] { insert(b, data("save")); });
	rejects([&] { copyTo(b, e.offset, b); });
	const auto full = insert(a, data("FULL", 200));
	rejects([&] { insert(full, data("EXTRA")); });
	auto pg = data("MINIGAME", 2);
	pg.record[0] = GameFile;
	put16(pg.record.data() + 26, 1);
	auto bb = insert(a, pg);
	check(inspect(bb).entries[0].chain == std::vector<unsigned>({0, 1}), "game extent starts at zero");
	auto p2 = pg;
	p2.record[4] = 'X';
	rejects([&] { insert(bb, p2); });
	pg.record[1] = 0xff;
	const auto game = insert(a, pg);
	const auto gamePos = inspect(game).entries.front().offset;
	check(copyTo(game, gamePos, b) == insert(b, pg), "protected mini-game keeps its flag and extent");
	rejects([&] { copyTo(game, gamePos, insert(a, p2)); });

	auto prot = data("LOCKED", 2);
	prot.record[1] = 0xff;
	prot.bytes[BlockSize + 7] = 0x5a;
	const auto locked = insert(a, prot);
	const auto pos = inspect(locked).entries.front().offset;
	const auto copied = copyTo(locked, pos, b);
	const auto dest = inspect(copied);
	check(dest.editable() && dest.entries.size() == 2 && dest.freeBlocks == 196, "protected copy allocation");
	const auto& added = dest.entries.back();
	auto expected = prot.record;
	put16(expected.data() + 2, 197); // SAVE already occupies blocks 199 and 198.
	check(added.copyProtected() && added.record == expected && extract(copied, added.offset).bytes == prot.bytes,
	      "protected copy retains the flag, directory metadata and all data blocks");
	check(extract(copied, e.offset).bytes == f.bytes, "protected copy preserves existing destination save");
	const auto moved = inspect(erase(locked, pos));
	check(moved.editable() && moved.entries.empty() && moved.freeBlocks == 200, "protected move frees source");
	rejects([&] { copyTo(locked, pos, copied); });
	rejects([&] { copyTo(locked, pos, full); });
	check(locked == insert(a, prot) && b == insert(a, f), "protected transfers keep original snapshots intact");
	auto malformed = locked;
	malformed[pos + 1] = 0x01;
	check(!inspect(malformed).editable(), "unknown protection flag disables edits");
	rejects([&] { copyTo(malformed, pos, a); });
	rejects([&] { copyTo(b, e.offset, malformed); });
	rejects([&] { vmu_editor::erase(malformed, pos); });
	rejects([&] { writeDci(prot); });
	rejects([&] { writePair(prot, "R"); });
	prot.record[1] = 0x01;
	rejects([&] { insert(a, prot); });
}

inline void damaged()
{
	auto good = insert(blank(), data("ENTRY", 2));
	auto row = inspect(good).entries.front();
	auto cycle = good;
	put16(&cycle[254 * 512 + 199 * 2], 199);
	check(!inspect(cycle).editable() && inspect(cycle).entries.size() == 1, "cycle visible, not writable");
	rejects([&] { extract(cycle, row.offset); });
	rejects([&] { vmu_editor::erase(cycle, row.offset); });
	auto badDir = good;
	put16(&badDir[254 * 512 + 253 * 2], 253);
	check(!inspect(badDir).editable(), "system directory cycle");
	auto orphan = good;
	put16(&orphan[254 * 512 + 12 * 2], 0xfffa);
	check(!inspect(orphan).editable(), "orphaned allocation");
	auto alias = insert(good, data("OTHER"));
	const auto ix = inspect(alias);
	put16(&alias[ix.entries[1].offset + 2], ix.entries[0].chain.back());
	const auto overlaps = listCard(alias);
	check(!overlaps.editable() && !overlaps.entries[0].issue.empty() && !overlaps.entries[1].issue.empty(),
	      "both overlapping entries marked");
	check(overlaps.entries[0].details.title.empty() && overlaps.entries[1].details.title.empty(),
	      "a later cross-link suppresses both previews");
	auto unknown = good;
	unknown[row.offset] = 0x99;
	check(!inspect(unknown).editable() && inspect(unknown).entries[0].record[0] == 0x99, "unknown retained");
	auto overrun = good;
	put16(&overrun[row.offset + 24], 65535);
	check(!inspect(overrun).editable(), "unbounded entry");
	auto badIcon = good;
	put16(&badIcon[row.chain[0] * 512 + 64], 0xffff);
	const auto bi = listCard(badIcon);
	check(bi.editable() && bi.entries.size() == 1 && bi.entries[0].details.icon.empty(),
	      "bad graphics do not hide a valid directory entry");
	auto d = writeDci(extract(badIcon, bi.entries[0].offset));
	check(readDci(d).bytes == extract(badIcon, row.offset).bytes, "lossless bad-icon DCI");
	check(!inspect(Bytes(128)).editable() && !inspect(Bytes(CardBytes + 1)).editable(), "fixed card size");
	auto ext = good;
	put16(&ext[255 * 512 + 0x50], 240);
	check(!inspect(ext).editable(), "expanded layout refused");
	auto reserved = good;
	put16(&reserved[254 * 512 + 199 * 2], 200);
	check(!inspect(reserved).editable(), "chain into reserved blocks");
	auto duplicate = insert(good, data("OTHER"));
	std::copy_n(duplicate.begin() + row.offset + 4, 12, duplicate.begin() + row.offset + 32 + 4);
	check(!inspect(duplicate).editable(), "duplicate directory names disable writes");
	auto packed = good;
	const auto fat = 254 * 512;
	put16(&packed[255 * 512 + 0x4a], 241); // A valid non-descending system chain must not lose its rows.
	for (unsigned k = 241; k <= 253; ++k)
		put16(&packed[fat + k * 2], k == 253 ? 0xfffa : k + 1);
	check(inspect(packed).editable() && inspect(packed).entries.size() == 1,
	      "directory FAT traversal is not hard-coded");
}

inline void packages()
{
	auto f = data("VMUTEST", 2);
	f.bytes[1] = 0x80;
	const auto dc = writeDci(f);
	check(dc[32] == f.bytes[3] && dc[34] == f.bytes[1] && dc[35] == f.bytes[0], "DCI word order");
	auto rr = readDci(dc);
	check(rr.record == f.record && rr.bytes == f.bytes, "DCI exact round trip");
	auto shortDc = dc;
	shortDc.pop_back();
	rejects([&] { readDci(shortDc); });
	auto malformed = dc;
	put16(&malformed[24], 3);
	rejects([&] { readDci(malformed); });
	auto pair = writePair(f, "RACER01");
	auto desc = readVmi(pair.vmi);
	auto vf = readPair(desc, pair.vms);
	check(desc.resource == "RACER01" && vf.bytes == f.bytes && nameKey(vf.record) == "VMUTEST",
	      "VMI+VMS round trip");
	check(timestamp(vf.record.data() + 16) == timestamp(f.record.data() + 16) && pair.vmi[75] == 1 &&
	              vf.record[23] == 0,
	      "VMI/VMU date and weekday round trip");
	auto sequence = pair.vmi;
	put16(&sequence[78], 3);
	check(readVmi(sequence).resource == "RACER01", "sequence number is not a file count");
	auto shortBody = pair.vms;
	shortBody.pop_back();
	rejects([&] { readPair(desc, shortBody); });
	auto bad = pair.vmi;
	bad[80] = '.';
	bad[81] = '.';
	bad[82] = '/';
	rejects([&] { readVmi(bad); });
	bad = pair.vmi;
	bad[0] ^= 1;
	rejects([&] { readVmi(bad); });
	bad = pair.vmi;
	bad[71] = 32;
	rejects([&] { readVmi(bad); });
	bad = pair.vmi;
	bad[100] = 1;
	check(readPair(readVmi(bad), pair.vms).record[1] == 0xff, "protection preserved on restore");
	rejects([&] { writePair(f, "CON"); });
	rejects([&] { writePair(f, "../../A"); });
	auto goodCrc = f.bytes;
	unsigned crc = 0;
	for (Byte byte : goodCrc)
		for (int bit = 7; bit >= 0; --bit) {
			const bool top = ((crc >> 15) ^ ((byte >> bit) & 1)) & 1;
			crc = ((crc << 1) & 0xffff) ^ (top ? 0x1021 : 0);
		}
	put16(&goodCrc[70], crc);
	check(readVms(goodCrc, "CHECK", false).bytes == goodCrc, "positive VMS CRC vector");
	auto raw = f.bytes;
	put32(&raw[72], 0xffffffff);
	rejects([&] { readVms(raw, "OK", false); });
	raw = goodCrc;
	raw.back() ^= 1; // keep stored CRC; alter data, not directory metadata
	check(crc != 0, "CRC fixture must exercise the non-zero verification path");
	rejects([&] { readVms(raw, "OK", false); });
	raw = f.bytes;
	put16(&raw[68], 7);
	rejects([&] { readVms(raw, "OK", false); });
	raw = Bytes(141);
	put32(&raw[72], 13);
	auto shortF = readVms(raw, "ABC", false);
	const auto img = insert(blank(), shortF);
	auto from = extract(img, inspect(img).entries[0].offset);
	check(writePair(from, "ABC").vms == raw, "VMS export trims only block padding");
	rejects([&] { readVms(raw, "", false); });
	auto opaque = from;
	opaque.bytes.back() = 0x73;
	rejects([&] { writePair(opaque, "ABC"); });
	check(readDci(writeDci(opaque)).bytes == opaque.bytes, "DCI keeps ambiguous trailing bytes");
	auto art = data("ICON", 2);
	put16(&art.bytes[64], 1);
	put32(&art.bytes[72], 384);
	put16(&art.bytes[96 + 2], 0xff00);
	art.bytes[128] = 0x10;
	auto pr = preview(art);
	check(pr.icon.size() == 1024 && pr.icon[0] == 0xff0000ffu && pr.icon[1] == 0, "ARGB4444 and nibble order");
	auto animated = data("FRAMES", 4);
	put16(&animated.bytes[64], 3);
	put16(&animated.bytes[66], 15);
	put32(&animated.bytes[72], 384);
	for (unsigned i = 1; i <= 3; ++i) {
		put16(&animated.bytes[96 + i * 2], 0xf000 | i);
		animated.bytes[128 + (i - 1) * 512] = Byte(i << 4);
	}
	auto frames = preview(animated);
	check(frames.icon.size() == 3 * Preview::FramePixels && frames.frameAt(0)[0] == 0xff110000u &&
	              frames.frameAt(0.51)[0] == 0xff220000u && frames.frameAt(1.1)[0] == 0xff330000u &&
	              frames.frameAt(1.51)[0] == frames.frameAt(0)[0],
	      "animation follows header timing and loops");
	animated.record[1] = 0xff;
	const auto rows = listCard(insert(insert(blank(), animated), data("OPTIONS")));
	check(rows.editable() && rows.entries.size() == 2 && rows.entries[0].copyProtected() &&
	              rows.entries[0].details.icon == frames.icon && rows.entries[0].details.animationSpeed == 15 &&
	              rows.entries[1].name == "OPTIONS" && rows.entries[1].details.title == "H" &&
	              rows.entries[1].details.icon.empty(),
	      "card list includes protected animations and iconless saves");
	frames.animationSpeed = 0;
	check(frames.frameAt(0.46)[0] == 0xff220000u, "zero-speed preview cadence");
	animated.bytes.resize(128 + 3 * 512 - 1);
	check(preview(animated).frameAt(0) == nullptr, "truncated animation hidden");
	auto special = data("ICONDATA_VMS", 2);
	std::fill(special.bytes.begin(), special.bytes.end(), 0);
	put32(&special.bytes[16], 32);
	special.bytes[32] = 0x80;
	check(preview(special).icon.at(0) == 0xff000000u && preview(special).icon.at(1) == 0xffffffffu,
	      "mono icon MSB orientation");
	put32(&special.bytes[16], 0xffffffff);
	put32(&special.bytes[20], 0xfffffff0);
	check(preview(special).icon.empty(), "overflow-safe special icon offsets");
}

class MemoryStore final : public Store
{
	struct Pending final : Stage
	{
		MemoryStore& s;
		std::string path;
		Bytes data;

		Pending(MemoryStore& s, std::string p, Bytes d) : s(s), path(std::move(p)), data(std::move(d)) {}

		void publish(bool replace) override
		{
			if (s.beforePublish)
				s.beforePublish(path, replace);
			if (!replace && s.exists(path))
				throw Error("occupied");
			s.files[path] = data;
			if (s.afterPublish)
				s.afterPublish(path, replace);
		}
	};

public:
	std::map<std::string, Bytes> files;
	bool live = false;
	std::function<void(const std::string&)> afterStage;
	std::function<void(const std::string&, bool)> beforePublish, afterPublish;

	bool busy() override { return live; }

	bool exists(const std::string& p) override { return files.count(p) != 0; }

	bool same(const std::string& a, const std::string& b) override { return a == b; }

	Bytes read(const std::string& p, std::size_t limit) override
	{
		auto f = files.find(p);
		if (f == files.end() || f->second.size() > limit)
			throw Error("missing or too large");
		return f->second;
	}

	std::unique_ptr<Stage> stage(const std::string& p, const Bytes& b) override
	{
		auto pending = std::make_unique<Pending>(*this, p, b);
		if (afterStage)
			afterStage(p);
		return pending;
	}

	bool remove(const std::string& p) override { return files.erase(p) == 1; }
};

inline void manualBackups()
{
	const auto original = insert(blank(), data());
	MemoryStore s;
	s.files["A"] = original;
	rejects([&] { backupCard(s, "A", Bytes(32)); });
	rejects([&] { backupCard(s, "A", blank()); });
	s.afterStage = [&](const std::string&) { s.live = true; };
	rejects([&] { backupCard(s, "A", original); });
	s.live = false;
	s.afterStage = [&](const std::string&) { s.files["A"][0] ^= 1; };
	rejects([&] { backupCard(s, "A", original); });
	check(s.files.size() == 1 && s.files.at("A") != original, "recheck mount and source after staging");
	s.files["A"] = original;
	s.afterStage = {};
	s.beforePublish = [&](const std::string& path, bool replace) {
		check(!replace, "backups must be exclusive");
		s.files[path] = Bytes{42};
	};
	rejects([&] { backupCard(s, "A", original); });
	check(s.files.at("A.bak") == Bytes{42}, "a competing backup is preserved");
	s.beforePublish = {};
	s.afterPublish = [&](const std::string& path, bool) { s.files[path][0] ^= 1; };
	rejects([&] { backupCard(s, "A", original); });
	check(s.files.at("A") == original && s.files.at("A.bak.1") != original, "verify published backup bytes");
}

inline void restoreBackups()
{
	for (const auto* name : {"card.bin.bak", "CARD.VMU.AUTO.BAK", "game.bin.bak.1", "card.vmu.bak.999"})
		check(isBackupName(name), "recognized backup name");
	for (const auto* name : {"card.bin", "card.txt.bak", ".bin.bak", "card.bin.bak.0", "card.bin.bak.01",
	                         "card.bin.bak.1000", "card.bin.bak.bak", "card.bin.bak.x"})
		check(!isBackupName(name), "unrelated file excluded from backup list");
	MemoryStore s;
	const auto original = insert(blank(), data());
	auto damaged = original;
	damaged[255 * BlockSize] = 0;
	s.files = {{"backup", damaged}, {"card", original}};
	restoreBackup(s, "backup", "restored");
	check(s.files.at("restored") == damaged && s.files.at("card") == original && s.files.at("backup") == damaged,
	      "restore preserves complete damaged images and both originals");
	rejects([&] { restoreBackup(s, "backup", "card"); });
	rejects([&] { restoreBackup(s, "backup", "backup"); });
	check(s.files.at("card") == original && s.files.at("backup") == damaged, "never overwrite an existing file");
	s.files["short"] = Bytes(32);
	rejects([&] { restoreBackup(s, "short", "new"); });
	check(!s.exists("new"), "short backup rejected without output");
	s.live = true;
	rejects([&] { restoreBackup(s, "backup", "new"); });
	s.live = false;
	s.afterStage = [&](const std::string& path) {
		if (path == "new")
			s.files["backup"][0] ^= 1;
	};
	rejects([&] { restoreBackup(s, "backup", "new"); });
	check(!s.exists("new"), "changed backup rejected before publication");
}

inline void automaticBackups()
{
	const auto empty = blank();
	const auto first = insert(empty, data("FIRST"));
	const auto second = insert(first, data("SECOND"));
	const Change add{"A", empty, first}, append{"A", first, second}, undo{"A", second, first};
	MemoryStore s;
	s.files["A"] = empty;
	const auto manual = backupCard(s, "A", empty);
	const auto paths = commit(s, add, AutoBackup::On);
	check(paths.size() == 1 && paths[0] == "A.auto.bak" && s.files.at(paths[0]) == empty,
	      "first automatic backup preserves pre-edit contents");
	check(commit(s, append, AutoBackup::On) == paths && s.files.at(paths[0]) == first &&
	              s.files.at(manual) == empty && s.files.size() == 3,
	      "second edit replaces only the automatic backup");
	check(commit(s, undo, AutoBackup::Off).empty() && s.files.at("A") == first && s.files.at(paths[0]) == first &&
	              s.files.size() == 3,
	      "turning backups off preserves previous copies");
	commit(s, append, AutoBackup::Off);
	check(commit(s, undo, AutoBackup::On) == paths && s.files.at(paths[0]) == second,
	      "re-enabling backs up the current image");

	s.files[paths[0]] = Bytes{42};
	rejects([&] { commit(s, append, AutoBackup::On); });
	check(s.files.at("A") == first && s.files.at(paths[0]) == Bytes{42}, "unrecognized file preserved");
	s.files[paths[0]] = empty;
	// Change the previous backup only after it was read for replacement.
	s.afterStage = [&](const std::string& p) {
		if (p == paths[0])
			s.files[paths[0]] = second;
	};
	rejects([&] { commit(s, append, AutoBackup::On); });
	check(s.files.at("A") == first && s.files.at(paths[0]) == second, "competing replacement preserved");
	s.afterStage = {};
	s.beforePublish = [](const std::string& p, bool replace) {
		if (p == "A.auto.bak" && replace)
			throw Error("cannot replace");
	};
	rejects([&] { commit(s, append, AutoBackup::On); });
	check(s.files.at("A") == first && s.files.at(paths[0]) == second, "failed replacement preserves both");
	s.beforePublish = {};
	s.afterPublish = [&](const std::string& p, bool) {
		if (p == "A.auto.bak")
			s.files[p][0] ^= 1;
	};
	rejects([&] { commit(s, append, AutoBackup::On); });
	check(s.files.at("A") == first, "unverified automatic backup blocks card edit");
}

inline void transactions()
{
	auto protectedSave = data();
	protectedSave.record[1] = 0xff;
	const auto src = insert(blank(), protectedSave), dst = blank();
	const auto pos = inspect(src).entries[0].offset;
	const Change a{"B", dst, copyTo(src, pos, dst)}, b{"A", src, erase(src, pos)};
	auto init = [&] {
		MemoryStore s;
		s.files = {{"A", src}, {"B", dst}, {"B.bak", Bytes{7}}};
		return s;
	};
	auto s = init();
	auto bk = commit(s, a, AutoBackup::On, &b);
	check(bk.size() == 2 && s.files.at("B.bak") == Bytes{7} && s.files.at("B.auto.bak") == dst &&
	              s.files.at("A.auto.bak") == src,
	      "a move backs up both cards and preserves unrelated files");
	check(s.files.at("A") == b.after && s.files.at("B") == a.after, "move persisted both images");
	s = init();
	s.live = true;
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.size() == 3, "active card: zero writes");
	s = init();
	s.files["B"][0] ^= 1;
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.size() == 3, "stale destination");
	s = init();
	s.files["A"][0] ^= 1;
	Snapshot witness{"A", src};
	rejects([&] { commit(s, a, AutoBackup::On, nullptr, &witness); });
	check(s.files.size() == 3, "stale copy source");
	for (const auto mode : {AutoBackup::On, AutoBackup::Off}) {
		s = init();
		s.beforePublish = [](const std::string& p, bool replace) {
			if (replace && p == "A")
				throw Error("source write failure");
		};
		rejects([&] { commit(s, a, mode, &b); });
		check(s.files.at("B") == dst && s.files.at("A") == src, "safe move rollback");
		if (mode == AutoBackup::Off)
			check(s.files == init().files, "no backups created during rollback");
	}
	s = init();
	s.files["B.auto.bak"] = src;
	s.files["A.auto.bak"] = Bytes{7};
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.at("B.auto.bak") == src && s.files.at("A") == src && s.files.at("B") == dst,
	      "prepare both backups before replacing either");
	for (const std::string target : {"B.auto.bak", "A.auto.bak", "B"}) {
		s = init();
		s.afterPublish = [&](const std::string& p, bool) {
			if (p == target)
				throw Error("directory sync failed");
		};
		rejects([&] { commit(s, a, AutoBackup::On, &b); });
		check(s.files.at("A") == src, "late sync failure must leave the source intact");
		check(s.files.at("B") == (target == "B" ? a.after : dst), "publish order on directory sync failure");
	}
	s = init();
	s.afterPublish = [&](const std::string& p, bool replace) {
		if (replace && p == "B")
			s.files["A"][0] ^= 1;
	};
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.at("B") == a.after && s.files.at("A") != src && s.files.at("A.auto.bak") == src,
	      "never delete confirmed destination on ambiguous move");
	s = init();
	s.afterPublish = [](const std::string& p, bool rep) {
		if (p == "A" && rep)
			throw Error("late failure");
	};
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.at("A") == b.after && s.files.at("B") == a.after, "late error cannot discard only copy");
	s = init();
	s.afterPublish = [&](const std::string& p, bool) {
		if (p == "A.auto.bak")
			s.live = true;
	};
	rejects([&] { commit(s, a, AutoBackup::On, &b); });
	check(s.files.at("B") == dst && s.files.at("A") == src, "idle recheck after backups");
	s = init();
	rejects([&] { createNew(s, "A", Bytes{3}); });
	check(s.files.at("A") == src, "exclusive create");
}

inline void pairedPublication()
{
	MemoryStore s;
	Bytes d{1, 2}, p{3, 4};
	createPair(s, "X.vmi", d, "X.vms", p);
	check(s.files.size() == 2, "complete pair");
	rejects([&] { createPair(s, "X.vmi", d, "X.vms", p); });
	s = {};
	s.beforePublish = [](const auto& path, bool) {
		if (path == "X.vmi")
			throw Error("no space");
	};
	rejects([&] { createPair(s, "X.vmi", d, "X.vms", p); });
	check(s.files.empty(), "remove only first exclusive output after descriptor failure");
	s = {};
	s.beforePublish = [&](const auto& path, bool) {
		if (path == "X.vmi") {
			s.files["X.vmi"] = {9};
			throw Error("new competing descriptor");
		}
	};
	rejects([&] { createPair(s, "X.vmi", d, "X.vms", p); });
	check(s.files.at("X.vmi") == Bytes{9} && s.files.at("X.vms") == p,
	      "competing file is not overwritten or removed");
	s = {};
	s.beforePublish = [&](const auto& path, bool) {
		if (path == "X.vmi") {
			s.files["X.vms"] = {8};
			throw Error("changed payload");
		}
	};
	rejects([&] { createPair(s, "X.vmi", d, "X.vms", p); });
	check(s.files.at("X.vms") == Bytes{8}, "changed output retained");
}
} // namespace vmu_editor_test
