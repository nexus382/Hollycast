// SPDX-License-Identifier: GPL-2.0-or-later
#include "transaction.h"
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

std::string backup(Store& s, const Change& c)
{
	for (unsigned n = 0; n < 1000; ++n) {
		const std::string p = c.path + ".bak" + (n ? "." + std::to_string(n) : std::string());
		if (s.exists(p))
			continue;
		createNew(s, p, c.before);
		return p;
	}
	throw Error("Too many adjacent backups. Move old backups elsewhere first.");
}
} // namespace

void createNew(Store& s, const std::string& path, const Bytes& bytes)
{
	idle(s);
	require(!path.empty() && !bytes.empty(), "Missing output path or data.");
	absent(s, path);
	auto stage = s.stage(path, bytes);
	idle(s);
	absent(s, path);
	stage->publish(false);
	equals(s, path, bytes);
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

std::vector<std::string> commit(Store& s, const Change& dst, const Change* src, const Snapshot* witness)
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
		copies.push_back(backup(s, dst));
		if (src)
			copies.push_back(backup(s, *src));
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
