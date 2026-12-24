// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "card.h"
#include <memory>
#include <utility>

namespace vmu_editor
{
class Stage
{
public:
	virtual ~Stage() = default;
	// Return only after the new name has been committed and synced. A
	// failure may be reported after a rename, so callers must recheck state.
	virtual void publish(bool replace) = 0;
};

class Store
{
public:
	virtual ~Store() = default;
	virtual bool busy() = 0;
	virtual bool exists(const std::string& path) = 0;
	virtual bool same(const std::string& a, const std::string& b) = 0;
	virtual Bytes read(const std::string& path, std::size_t limit) = 0;
	// Must stage, sync, close and verify a sibling file without changing destination.
	virtual std::unique_ptr<Stage> stage(const std::string& path, const Bytes& data) = 0;
	virtual bool remove(const std::string& path) = 0;
};

struct Change
{
	std::string path;
	Bytes before, after;
};

struct Snapshot
{
	std::string path;
	Bytes bytes;
};

enum class AutoBackup { Off, On };

// Order matters: first destination, second (move only) source removal.
// A copy supplies an unchanged source snapshot. With backups off a successful
// edit returns an empty list. Staging, validation and move rollback still apply.
std::vector<std::string> commit(Store&, const Change& first, AutoBackup backup, const Change* second = nullptr,
                                const Snapshot* witness = nullptr);
// Manual copies have their own names and never replace an earlier backup.
std::string backupCard(Store&, const std::string& path, const Bytes& image);
// Recognize only the backup filenames created for VMU images.
bool isBackupName(const std::string& name);
// Copy a backup to a new image, including damaged but complete cards.
void restoreBackup(Store&, const std::string& backup, const std::string& destination);
void createNew(Store&, const std::string& path, const Bytes& bytes);
void createPair(Store&, const std::string& descriptor, const Bytes& vmi, const std::string& payload,
                const Bytes& vms);
} // namespace vmu_editor
