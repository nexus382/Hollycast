// SPDX-License-Identifier: GPL-2.0-or-later
#include "transaction.h"
#include <algorithm>
#include <exception>

namespace vmu_editor
{
using detail::require;

namespace
{
void idle(Store& s)
{
	require(!s.busy(), "Close the game, unmount live VMUs and finish pending transfers before editing.");
}

void absent(Store& s, const std::string& p)
{
	require(!s.exists(p), "An output with that name already exists.");
}

void equals(Store& s, const std::string& p, const Bytes& expected)
{
	require(s.read(p, expected.size()) == expected,
	        "File contents changed or could not be verified. Reload the card before continuing.");
}

bool knownEqual(Store& s, const std::string& p, const Bytes& expected) noexcept
{
	try {
		return s.read(p, expected.size()) == expected;
	} catch (...) {
		return false;
	}
}

std::string exceptionText()
{
	try {
		throw;
	} catch (const std::exception& e) {
		return e.what();
	} catch (...) {
		return "Storage error.";
	}
}

void validChange(const Change& c)
{
	require(!c.path.empty() && c.before != c.after, "There is no card change to save.");
	for (const Bytes* b : {&c.before, &c.after}) {
		const auto i = inspect(*b);
		if (!i.editable())
			throw Error(i.issue);
	}
}

void publishNew(Store& s, const std::string& path, const Bytes& bytes, const std::string* source)
{
	idle(s);
	require(!path.empty() && !bytes.empty(), "Missing output path or data.");
	absent(s, path);
	auto stage = s.stage(path, bytes);
	idle(s);
	if (source)
		equals(s, *source, bytes);
	absent(s, path);
	stage->publish(false);
	equals(s, path, bytes);
}

// Reserve a separate name for the rolling copy. Old numbered backups may
// include manual snapshots, so they must never be rotated or overwritten.
struct PendingBackup
{
	const Change& card;
	std::string path;
	Bytes previous;
	std::unique_ptr<Stage> stage;

	PendingBackup(Store& s, const Change& change, const Snapshot* witness)
	    : card(change), path(change.path + ".auto.bak")
	{
		idle(s);
		try {
			if (s.exists(path)) {
				require(!witness || !s.same(path, witness->path), "The backup is also the copy source.");
				previous = s.read(path, CardBytes);
				require(inspect(previous).editable(), "Move the unrecognized file aside before editing.");
			}
			stage = s.stage(path, card.before);
		} catch (const std::exception& ex) {
			throw Error("Could not prepare automatic backup " + path + ". " + ex.what());
		}
	}

	void publish(Store& s)
	{
		try {
			idle(s);
			equals(s, card.path, card.before);
			if (previous.empty())
				absent(s, path);
			else
				equals(s, path, previous);
			stage->publish(!previous.empty());
			equals(s, path, card.before);
		} catch (const std::exception& ex) {
			throw Error("Could not verify automatic backup " + path + ". " + ex.what());
		}
	}
};
} // namespace

std::string backupCard(Store& s, const std::string& path, const Bytes& image)
{
	idle(s);
	require(!path.empty() && image.size() == CardBytes, "Only a complete 128 KiB VMU image can be backed up.");
	equals(s, path, image);
	for (unsigned n = 0; n < 1000; ++n) {
		const std::string p = path + ".bak" + (n ? "." + std::to_string(n) : std::string());
		if (s.exists(p))
			continue;
		try {
			publishNew(s, p, image, &path);
		} catch (const std::exception& ex) {
			throw Error("Could not verify backup " + p + ". " + ex.what());
		}
		return p;
	}
	throw Error("Too many adjacent backups. Move old backups elsewhere first.");
}

bool isBackupName(const std::string& name)
{
	std::string lower = name;
	for (char& c : lower)
		if (c >= 'A' && c <= 'Z')
			c += 'a' - 'A';
	const auto suffix = lower.rfind(".bak");
	if (suffix == std::string::npos)
		return false;
	const auto number = lower.substr(suffix + 4);
	if (!number.empty() &&
	    (number.size() < 2 || number.size() > 4 || number[0] != '.' || number[1] == '0' ||
	     !std::all_of(number.begin() + 1, number.end(), [](char c) { return c >= '0' && c <= '9'; })))
		return false;
	auto card = lower.substr(0, suffix);
	if (card.size() >= 5 && card.compare(card.size() - 5, 5, ".auto") == 0)
		card.resize(card.size() - 5);
	return card.size() > 4 &&
	       (card.compare(card.size() - 4, 4, ".bin") == 0 || card.compare(card.size() - 4, 4, ".vmu") == 0);
}

void restoreBackup(Store& s, const std::string& backup, const std::string& destination)
{
	idle(s);
	require(!s.same(backup, destination), "Choose a new card filename.");
	const auto bytes = s.read(backup, CardBytes);
	require(bytes.size() == CardBytes, "Only complete 128 KiB backups can be restored.");
	publishNew(s, destination, bytes, &backup);
}

void createNew(Store& s, const std::string& path, const Bytes& bytes)
{
	publishNew(s, path, bytes, nullptr);
}

void createPair(Store& s, const std::string& descriptor, const Bytes& vmi, const std::string& payload,
                const Bytes& vms)
{
	idle(s);
	require(!vmi.empty() && !vms.empty() && !s.same(descriptor, payload), "Invalid pair destinations.");
	absent(s, descriptor);
	absent(s, payload);
	auto body = s.stage(payload, vms);
	auto meta = s.stage(descriptor, vmi);
	idle(s);
	absent(s, descriptor);
	absent(s, payload);
	bool ourBody = false;
	try {
		body->publish(false);
		ourBody = true;
		equals(s, payload, vms);
		idle(s);
		absent(s, descriptor);
		equals(s, payload, vms);
		meta->publish(false);
		equals(s, descriptor, vmi);
		equals(s, payload, vms);
	} catch (...) {
		const auto msg = exceptionText();
		// Only clean up a file that our exclusive publish actually created.
		// Never delete a pre-existing, competing, altered or ambiguous output.
		if (ourBody) {
			bool gone = false;
			try {
				if (!s.busy() && !s.exists(descriptor) && knownEqual(s, payload, vms))
					gone = s.remove(payload) && !s.exists(payload);
			} catch (...) {
			}
			if (!gone)
				throw Error(msg +
				            " Check both outputs; retained files rather than risk deleting someone else's data: " +
				            payload + ", " + descriptor);
		} else {
			// A backend can report failure after a partial publish. Do not infer ownership.
			bool checkOutputs = true;
			try {
				checkOutputs = s.exists(payload) || s.exists(descriptor);
			} catch (...) {
			}
			if (checkOutputs)
				throw Error(msg + " Output state uncertain; inspect " + payload + " and " + descriptor +
				            " before retrying.");
		}
		throw Error(msg);
	}
}

std::vector<std::string> commit(Store& s, const Change& dst, AutoBackup backup, const Change* src,
                                const Snapshot* witness)
{
	idle(s);
	validChange(dst);
	if (src) {
		validChange(*src);
		require(!s.same(dst.path, src->path), "Select two different cards.");
	}
	if (witness)
		require(!s.same(dst.path, witness->path), "Select two different cards.");
	auto unchanged = [&]() {
		idle(s);
		equals(s, dst.path, dst.before);
		if (src)
			equals(s, src->path, src->before);
		if (witness)
			equals(s, witness->path, witness->bytes);
	};
	unchanged();
	auto dstNext = s.stage(dst.path, dst.after);
	std::unique_ptr<Stage> srcNext, restoreDst;
	if (src) {
		srcNext = s.stage(src->path, src->after);
		restoreDst = s.stage(dst.path, dst.before);
	}
	std::vector<std::string> copies;
	bool publishedDst = false;
	try {
		if (backup == AutoBackup::On) {
			// Prepare both backups before replacing either one on a move.
			std::vector<PendingBackup> pending;
			pending.emplace_back(s, dst, witness);
			if (src)
				pending.emplace_back(s, *src, nullptr);
			unchanged();
			for (auto& item : pending) {
				item.publish(s);
				copies.push_back(item.path);
			}
		}
		unchanged();
		dstNext->publish(true);
		publishedDst = true;
		equals(s, dst.path, dst.after);
		if (src) {
			idle(s);
			equals(s, src->path, src->before);
			equals(s, dst.path, dst.after);
			srcNext->publish(true);
			equals(s, src->path, src->after);
			equals(s, dst.path, dst.after);
		}
	} catch (...) {
		std::string msg = exceptionText();
		if (src && !publishedDst && !knownEqual(s, dst.path, dst.before))
			msg += " The destination may have changed. Source removal was not attempted.";
		if (src && publishedDst) {
			bool rolledBack = false;
			try {
				if (!s.busy() && knownEqual(s, src->path, src->before) && knownEqual(s, dst.path, dst.after)) {
					restoreDst->publish(true);
					rolledBack = knownEqual(s, dst.path, dst.before);
				}
			} catch (...) {
			}
			msg += rolledBack ? " Destination restored; source intact."
			                  : " Cannot safely roll back. Check both cards before retrying.";
		}
		for (const auto& p : copies)
			msg += " Backup: " + p;
		throw Error(msg);
	}
	return copies; // retain even after success
}
} // namespace vmu_editor
